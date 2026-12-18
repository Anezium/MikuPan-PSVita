#include "update.h"

extern "C" {
#include <libavutil/mem.h>
#include <libavutil/sha.h>
}
#include <zip.h>
#include <zlib.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <set>
#include <vector>
#ifdef __vita__
#include <psp2/io/fcntl.h>
#endif

namespace VitaUpdate {
namespace {
namespace fs = std::filesystem;

constexpr char kSfo[] = "sce_sys/param.sfo";
constexpr char kEboot[] = "eboot.bin";
constexpr zip_int64_t kMaxEntries = 512;
using File = std::unique_ptr<FILE, decltype(&std::fclose)>;
using Bytes = std::vector<unsigned char>;

struct Entry {
    std::string destination, staged, backup;
    bool existed = false;
    bool saved = false;
    bool placed = false;
};

struct Scratch {
    fs::path dir;
    bool owned = false;
    ~Scratch()
    {
        std::error_code ec;
        if (owned)
            fs::remove_all(dir, ec);
    }
};

bool syncDisk()
{
#ifdef __vita__
    return sceIoSync("ux0:", 0) >= 0;
#else
    return true;
#endif
}

std::string hashFile(const std::string& path, size_t limit, const zip_uint32_t* expectedCrc = nullptr)
{
    File file(std::fopen(path.c_str(), "rb"), std::fclose);
    std::unique_ptr<AVSHA, decltype(&av_free)> md(av_sha_alloc(), av_free);
    if (!file || !md || av_sha_init(md.get(), 256) < 0)
        return {};
    Bytes buf(64 * 1024);
    size_t total = 0;
    uLong crc = crc32(0, nullptr, 0);
    while (const size_t n = std::fread(buf.data(), 1, buf.size(), file.get())) {
        if (n > limit - total)
            return {};
        if (expectedCrc)
            crc = crc32(crc, buf.data(), static_cast<unsigned>(n));
        av_sha_update(md.get(), buf.data(), n);
        total += n;
    }
    if (std::ferror(file.get()) || total != limit || (expectedCrc && crc != *expectedCrc))
        return {};
    unsigned char digest[32];
    av_sha_final(md.get(), digest);
    std::string hex;
    constexpr char alphabet[] = "0123456789abcdef";
    for (unsigned i = 0; i < sizeof(digest); ++i) {
        hex.push_back(alphabet[digest[i] >> 4]);
        hex.push_back(alphabet[digest[i] & 15]);
    }
    return hex;
}

uint32_t le16(const unsigned char* p) { return p[0] | (uint32_t(p[1]) << 8); }
uint32_t le32(const unsigned char* p) { return le16(p) | (le16(p + 2) << 16); }

bool validSfo(const std::string& path, int version)
{
    File file(std::fopen(path.c_str(), "rb"), std::fclose);
    Bytes b(16 * 1024);
    if (!file)
        return false;
    const size_t n = std::fread(b.data(), 1, b.size(), file.get());
    if (n < 20 || n == b.size() || std::ferror(file.get()) || std::memcmp(b.data(), "\0PSF", 4))
        return false;
    const size_t keys = le32(&b[8]), data = le32(&b[12]), count = le32(&b[16]);
    if (count > (n - 20) / 16 || 20 + count * 16 > keys || keys > data || data > n)
        return false;
    bool title = false, ver = false;
    for (size_t i = 0; i < count; ++i) {
        const auto* field = &b[20 + i * 16];
        const size_t pos = le16(field), length = le32(field + 4), cap = le32(field + 8);
        const size_t offset = le32(field + 12);
        if (pos >= data - keys || length > cap || offset > n - data || cap > n - data - offset)
            return false;
        const char* key = reinterpret_cast<const char*>(b.data() + keys + pos);
        if (!std::memchr(key, 0, data - keys - pos))
            return false;
        const bool id = std::strcmp(key, "TITLE_ID") == 0;
        if (!id && std::strcmp(key, "APP_VER") != 0)
            continue;
        const std::string expected = id ? kTitle : appVersion(version);
        bool& found = id ? title : ver;
        if (found || le16(field + 2) != 0x204 || length != expected.size() + 1 ||
            std::memcmp(b.data() + data + offset, expected.c_str(), length))
            return false;
        found = true;
    }
    return title && ver;
}

bool validSelf(const std::string& path)
{
    File file(std::fopen(path.c_str(), "rb"), std::fclose);
    unsigned char header[128], elf[52];
    if (!file || std::fread(header, 1, sizeof(header), file.get()) != sizeof(header) ||
        std::memcmp(header, "SCE\0", 4) || le32(header + 0x44) != 0)
        return false;
    const uint32_t offset = le32(header + 0x40);
    return offset >= sizeof(header) && offset <= 65536 && !std::fseek(file.get(), offset, SEEK_SET) &&
           std::fread(elf, 1, sizeof(elf), file.get()) == sizeof(elf) &&
           !std::memcmp(elf, "\x7f" "ELF\x01\x01", 6) && le16(elf + 18) == 40;
}

Result unpack(zip_t* zip, zip_uint64_t index, size_t length, const std::string& destination,
              Bytes& buffer, Progress& progress)
{
    std::unique_ptr<zip_file_t, decltype(&zip_fclose)> member(
        zip_fopen_index(zip, index, 0), zip_fclose);
    if (!member)
        return Result::Invalid;
    File file(std::fopen(destination.c_str(), "wb"), std::fclose);
    if (!file)
        return Result::Storage;
    while (length) {
        if (progress.cancel.load())
            return Result::Cancelled;
        const auto got = zip_fread(member.get(), buffer.data(), std::min(buffer.size(), length));
        if (got <= 0 || size_t(got) > length)
            return Result::Invalid;
        if (std::fwrite(buffer.data(), 1, got, file.get()) != size_t(got))
            return Result::Storage;
        length -= got;
    }
    if (zip_fread(member.get(), buffer.data(), 1) != 0 || zip_fclose(member.release()) != 0)
        return Result::Invalid;
    return std::fclose(file.release()) == 0 ? Result::Success : Result::Storage;
}

bool isSafePackagePath(std::string_view name)
{
    if (name.empty() || name.size() > 220 || name.find_first_of("\\:\"<>|?*") != name.npos)
        return false;
    for (unsigned char c : name)
        if (c < 0x20 || c > 0x7e)
            return false;

    // Exclude traversal, empty components and trailing dot/space aliases.
    auto rest = name;
    for (;;) {
        const auto slash = rest.find('/');
        const auto part = rest.substr(0, slash);
        if (part.empty() || part.back() == '.' || part.back() == ' ')
            return false;
        if (slash == rest.npos)
            break;
        rest.remove_prefix(slash + 1);
    }
    if (name == kEboot || name == kSfo || name == "sce_sys/icon0.png" || name.starts_with("resources/"))
        return true;
    const auto parent = name.substr(0, name.size() - rest.size());
    if (parent == "shaders/")
        return rest.size() > 4 && rest.ends_with(".gxp");
    return parent == "sce_sys/livearea/contents/" && rest.size() > 4 &&
           (rest.ends_with(".png") || rest.ends_with(".xml"));
}

struct Member {
    std::string name;
    zip_uint64_t index;
    size_t size;
    zip_uint32_t crc;

    int order() const { return name == kEboot ? 2 : name == kSfo ? 1 : 0; }
};

Result stage(const Install& paths, const std::string& vpk, int version,
             std::vector<Entry>& changes, Progress& progress)
{
    std::unique_ptr<zip_t, decltype(&zip_discard)> zip(
        zip_open(vpk.c_str(), ZIP_RDONLY | ZIP_CHECKCONS, nullptr), zip_discard);
    const auto count = zip ? zip_get_num_entries(zip.get(), 0) : -1;
    if (count < 2 || count > kMaxEntries)
        return Result::Invalid;
    std::vector<Member> members;
    std::set<std::string> names;
    size_t total = 0;
    for (zip_int64_t i = 0; i < count; ++i) {
        const char* name = zip_get_name(zip.get(), i, ZIP_FL_ENC_RAW);
        if (!name || !isSafePackagePath(name))
            return Result::Invalid;
        std::string folded(name);
        for (char& c : folded)
            if (c >= 'A' && c <= 'Z')
                c += 'a' - 'A';
        if (!names.insert(std::move(folded)).second)
            return Result::Invalid;

        zip_stat_t stat{};
        constexpr auto required = ZIP_STAT_CRC | ZIP_STAT_SIZE | ZIP_STAT_ENCRYPTION_METHOD | ZIP_STAT_COMP_METHOD;
        if (zip_stat_index(zip.get(), i, 0, &stat) != 0 || (stat.valid & required) != required || !stat.size ||
            stat.size > kMaxInstalled - total || stat.encryption_method != ZIP_EM_NONE ||
            (stat.comp_method != ZIP_CM_STORE && stat.comp_method != ZIP_CM_DEFLATE))
            return Result::Invalid;
        zip_uint8_t os;
        zip_uint32_t attr;
        if (zip_file_get_external_attributes(zip.get(), i, 0, &os, &attr) != 0 || (attr & 0x10) ||
            (os == ZIP_OPSYS_UNIX && ((attr >> 16) & 0170000) &&
             ((attr >> 16) & 0170000) != 0100000))
            return Result::Invalid;
        total += stat.size;
        members.push_back({name, zip_uint64_t(i), size_t(stat.size), stat.crc});
    }
    if (!names.contains(kSfo) || !names.contains(kEboot))
        return Result::Invalid;
    std::sort(members.begin(), members.end(), [](const Member& a, const Member& b) {
        return a.order() != b.order() ? a.order() < b.order() : a.name < b.name;
    });

    Bytes buf(64 * 1024);
    for (size_t i = 0; i < members.size(); ++i) {
        const auto& member = members[i];
        const auto& name = member.name;
        // Never follow a symlink out of the installation or create directories
        // on the live mount. New files can only use existing directories.
        for (auto slash = name.find('/'); slash != name.npos; slash = name.find('/', slash + 1)) {
            const auto parent = paths.app + "/" + name.substr(0, slash);
            if (!fs::is_directory(fs::symlink_status(parent)))
                return Result::Invalid;
        }
        Entry entry{paths.app + "/" + name, paths.scratch + "/new-" + std::to_string(i),
                    paths.scratch + "/old-" + std::to_string(i)};
        const auto result = unpack(zip.get(), member.index, member.size, entry.staged, buf, progress);
        if (result != Result::Success)
            return result;
        if ((name == kSfo && !validSfo(entry.staged, version)) ||
            (name == kEboot && !validSelf(entry.staged)))
            return Result::Invalid;
        const auto status = fs::symlink_status(entry.destination);
        entry.existed = fs::exists(status);
        if (entry.existed && !fs::is_regular_file(status))
            return Result::Invalid;
        if (!entry.existed && (name == kSfo || name == kEboot))
            return Result::Invalid;
        // Verify bytes read back from storage, including the ZIP CRC, before
        // releasing the running application or replacing any old file.
        const auto newHash = hashFile(entry.staged, member.size, &member.crc);
        if (newHash.empty())
            return Result::Storage;
        if (!entry.existed || hashFile(entry.destination, member.size) != newHash)
            changes.push_back(std::move(entry));
        else if (name == kEboot)
            return Result::Invalid; // A version-only repack would prompt again on launch.
        progress.percent.store(72 + unsigned(i * 23 / members.size()));
    }
    return Result::Success;
}

// Every allocation, disk-space check, unzip, and metadata check finishes before
// releasing app0:. From here on only same-volume renames of known files occur.
// Retain the old files until every move and the final device flush succeeds.
Result commit(const Install& paths, std::vector<Entry>& changes, Scratch& scratch)
{
    const auto move = paths.move;
    if (!move || !paths.releaseMount || !paths.releaseMount())
        return Result::Failed;
    bool ok = true;
    for (auto& entry : changes) {
        if (entry.existed) {
            if (move(entry.destination.c_str(), entry.backup.c_str()) != 0) {
                ok = false;
                break;
            }
            entry.saved = true;
        }
        if (move(entry.staged.c_str(), entry.destination.c_str()) != 0) {
            ok = false;
            break;
        }
        entry.placed = true;
    }
    if (ok && syncDisk())
        return Result::Success;
    bool restored = true;
    for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
        if (it->placed && move(it->destination.c_str(), it->staged.c_str()) != 0) {
            restored = false;
            continue;
        }
        if (it->saved && move(it->backup.c_str(), it->destination.c_str()) != 0)
            restored = false;
    }
    if (!restored || !syncDisk()) {
        scratch.owned = false; // Preserve the backups for manual recovery.
        return Result::RecoveryRequired;
    }
    return Result::Failed;
}
} // namespace

Result install(const Install& paths, const Release& next, int installed, Progress& progress)
{
    if (!paths.fetch || next.version <= installed || next.version != parseVersion(next.tag) ||
        next.bytes < 1024 || next.bytes > kMaxVpk || next.sha256.size() != 64 ||
        !validSfo(paths.app + "/sce_sys/param.sfo", installed))
        return Result::Invalid;
    Scratch scratch{paths.scratch};
    std::error_code ec;
    // Never adopt or erase a pre-existing update folder (including a failed recovery).
    if (!fs::create_directory(scratch.dir, ec))
        return Result::Storage;
    scratch.owned = true;
    const std::string vpk = paths.scratch + "/update.vpk";
    if (!paths.fetch(next, vpk, progress))
        return progress.cancel.load() ? Result::Cancelled : Result::Download;
    if (hashFile(vpk, next.bytes) != next.sha256)
        return Result::Invalid;
    std::vector<Entry> changes;
    const Result result = stage(paths, vpk, next.version, changes, progress);
    if (result != Result::Success || progress.cancel.load())
        return progress.cancel.load() ? Result::Cancelled : result;
    if (!syncDisk())
        return Result::Storage;
    progress.percent.store(96);
    const auto applied = commit(paths, changes, scratch);
    if (applied == Result::Success)
        progress.percent.store(100);
    return applied;
}
} // namespace VitaUpdate
