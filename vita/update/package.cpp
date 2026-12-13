#include "update.h"

extern "C" {
#include <libavutil/mem.h>
#include <libavutil/sha.h>
}
#include <zip.h>
#include <zlib.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <vector>
#ifdef __vita__
#include <psp2/io/fcntl.h>
#endif

namespace VitaUpdate {
namespace {
namespace fs = std::filesystem;

// Generated from exactly the same EU allowlist as the release audit. The last
// two entries are param.sfo and eboot.bin. No archive name is used as a path.
constexpr const char* kFiles[] = {
#include "update_files.inc"
};
constexpr auto kSfo = std::size(kFiles) - 2;
constexpr auto kEboot = std::size(kFiles) - 1;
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

Result stage(const Install& paths, const std::string& vpk, int version,
             std::vector<Entry>& changes, Progress& progress)
{
    std::unique_ptr<zip_t, decltype(&zip_discard)> zip(
        zip_open(vpk.c_str(), ZIP_RDONLY | ZIP_CHECKCONS, nullptr), zip_discard);
    if (!zip || zip_get_num_entries(zip.get(), 0) != std::size(kFiles))
        return Result::Invalid;
    size_t total = 0;
    Bytes buf(64 * 1024);
    for (size_t i = 0; i < std::size(kFiles); ++i) {
        const char* name = kFiles[i];
        zip_stat_t stat{};
        // Exact count + successful lookup of every distinct expected name also
        // rejects duplicate, missing, case-swapped and extra entries.
        if (zip_stat(zip.get(), name, 0, &stat) != 0 || !(stat.valid & ZIP_STAT_CRC) || !stat.size ||
            stat.size > kMaxInstalled - total || stat.encryption_method != ZIP_EM_NONE ||
            (stat.comp_method != ZIP_CM_STORE && stat.comp_method != ZIP_CM_DEFLATE))
            return Result::Invalid;
        zip_uint8_t os;
        zip_uint32_t attr;
        if (zip_file_get_external_attributes(zip.get(), stat.index, 0, &os, &attr) != 0 ||
            (os == ZIP_OPSYS_UNIX && ((attr >> 16) & 0170000) &&
             ((attr >> 16) & 0170000) != 0100000))
            return Result::Invalid;
        total += stat.size;
        Entry entry{paths.app + "/" + name, paths.scratch + "/new-" + std::to_string(i),
                    paths.scratch + "/old-" + std::to_string(i)};
        const auto result = unpack(zip.get(), stat.index, stat.size, entry.staged, buf, progress);
        if (result != Result::Success)
            return result;
        if ((i == kSfo && !validSfo(entry.staged, version)) ||
            (i == kEboot && !validSelf(entry.staged)))
            return Result::Invalid;
        const auto status = fs::symlink_status(entry.destination);
        entry.existed = fs::exists(status);
        if (entry.existed && !fs::is_regular_file(status))
            return Result::Invalid;
        if (!entry.existed && (i >= kSfo || !fs::is_directory(fs::path(entry.destination).parent_path())))
            return Result::Invalid;
        // Verify bytes read back from storage, including the ZIP CRC, before
        // releasing the running application or replacing any old file.
        const auto newHash = hashFile(entry.staged, stat.size, &stat.crc);
        if (newHash.empty())
            return Result::Storage;
        if (!entry.existed || hashFile(entry.destination, stat.size) != newHash)
            changes.push_back(std::move(entry));
        progress.percent.store(72 + unsigned(i * 23 / std::size(kFiles)));
    }
    // A version-only repack would prompt again on the very next launch.
    if (changes.empty() || !changes.back().destination.ends_with("/eboot.bin"))
        return Result::Invalid;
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
