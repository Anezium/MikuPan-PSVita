#include "vita_diag.h"

#if defined(MIKUPAN_INSTALL_JAPANESE_TEXT) || defined(MIKUPAN_INSTALL_CHINESE_TEXT)
#include "mikupan/mikupan_japanese_text.h"
#include <zlib.h>
#include <utility>
#endif
#ifdef MIKUPAN_INSTALL_JAPANESE_TEXT
#include "private_japanese_text.inc"
#endif
#ifdef MIKUPAN_INSTALL_CHINESE_TEXT
#include "private_chinese_text.inc"
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <unistd.h>

#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#endif

namespace
{
namespace fs = std::filesystem;
constexpr std::string_view kStagePrefix = ".migration-";
constexpr const char *kStageMarker = "mikupan-stage-owner";

fs::file_status EntryStatus(const fs::path &path)
{
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
        throw fs::filesystem_error("check migration entry", path, ec);
    return status;
}

bool TryRename(const fs::path &source, const fs::path &destination)
{
#ifdef __vita__
    // Vita's libc rename removes the destination before calling sceIoRename.
    const int rc = sceIoRename(source.c_str(), destination.c_str());
#else
    const int rc = std::rename(source.c_str(), destination.c_str());
#endif
    if (rc == 0)
        return true;

    MikuPan_DiagLog("[migration] rename failed: %s -> %s (%d)",
                    source.c_str(), destination.c_str(), rc);
    return false;
}

void SyncDestination()
{
#ifdef __vita__
    if (sceIoSync("ux0:", 0) < 0)
        throw std::runtime_error("could not sync destination");
#endif
}

void CleanupInterruptedCopies(const fs::path &root)
{
    if (!fs::is_directory(EntryStatus(root)))
        return;

    std::vector<fs::path> stages;
    for (const auto &entry : fs::directory_iterator(root))
    {
        const auto name = entry.path().filename().string();
        if (name.starts_with(kStagePrefix) && name.size() == kStagePrefix.size() + 6)
            stages.push_back(entry.path());
    }
    for (const auto &stage : stages)
    {
        try
        {
            if (!fs::is_directory(EntryStatus(stage)))
                continue;
            const auto marker = stage / kStageMarker;
            if (!fs::is_regular_file(EntryStatus(marker)))
                continue;

            // Only a directory marked by an earlier migration is ours to clean.
            const auto name = stage.filename().string();
            std::array<char, 32> bytes;
            std::ifstream input(marker, std::ios::binary);
            input.read(bytes.data(), bytes.size());
            if (input.bad() || !input.eof() ||
                std::string_view(bytes.data(), input.gcount()) != name)
                continue;
            input.close();

            // The marker is written before the copy. Remove only our known files.
            const auto staged = stage / "entry";
            const auto status = EntryStatus(staged);
            if (fs::is_regular_file(status))
                fs::remove(staged);
            else if (status.type() != fs::file_type::not_found)
                continue;
            fs::remove(marker);
            if (rmdir(stage.c_str()) == 0)
                MikuPan_DiagLog("[migration] cleared interrupted copy %s", stage.c_str());
        }
        catch (const std::exception &error)
        {
            MikuPan_DiagLog("[migration] could not clear %s: %s", stage.c_str(), error.what());
        }
    }
}

struct StageDirectory
{
    explicit StageDirectory(const fs::path &root)
        : name((root / ".migration-XXXXXX").string())
    {
#ifdef __vita__
        // newlib's mkdtemp returns ENOSYS on the device. Only adopt a
        // directory created by this call, never a pre-existing path.
        const unsigned start = sceKernelGetProcessTimeLow();
        for (unsigned i = 0; i < 16; ++i)
        {
            char suffix[7];
            std::snprintf(suffix, sizeof(suffix), "%06x", (start + i) & 0xffffffu);
            name.replace(name.size() - 6, 6, suffix);
            if (sceIoMkdir(name.c_str(), 0777) == 0)
                return;
        }
        throw std::runtime_error("could not create migration staging directory");
#else
        if (!mkdtemp(name.data()))
            throw fs::filesystem_error("create migration staging directory", root,
                                       std::error_code(errno, std::generic_category()));
#endif
    }

    fs::path NewEntry() const
    {
        const auto stage = fs::path(name);
        std::ofstream marker(stage / kStageMarker, std::ios::binary);
        marker << stage.filename().string();
        marker.close();
        if (!marker.good())
            throw std::runtime_error("could not mark migration staging directory");
        SyncDestination();
        return stage / "entry";
    }

    ~StageDirectory()
    {
        // Only remove this run's own copy, never a path that predated it.
        std::error_code ec;
        fs::remove_all(name, ec);
        if (ec)
            MikuPan_DiagLog("[migration] could not clean %s: %s",
                            name.c_str(), ec.message().c_str());
    }

    std::string name;
};

bool CopyFile(const fs::path &source, const fs::path &staged)
{
    std::ifstream input(source, std::ios::binary);
    std::ofstream output(staged, std::ios::binary);
    std::array<char, 64 * 1024> bytes;
    while (input && output)
    {
        input.read(bytes.data(), bytes.size());
        output.write(bytes.data(), input.gcount());
    }
    output.close();
    return input.eof() && !input.bad() && output.good();
}

bool VerifyFile(const fs::path &source, const fs::path &staged)
{
    const auto expected = fs::file_size(source);
    if (fs::file_size(staged) != expected)
        return false;

    std::ifstream input(source, std::ios::binary);
    std::ifstream copy(staged, std::ios::binary);
    std::array<char, 64 * 1024> original, candidate;
    uintmax_t verified = 0;
    while (input && copy)
    {
        input.read(original.data(), original.size());
        copy.read(candidate.data(), candidate.size());
        if (input.gcount() != copy.gcount() ||
            !std::equal(original.begin(), original.begin() + input.gcount(), candidate.begin()))
            return false;
        verified += static_cast<uintmax_t>(input.gcount());
    }
    return verified == expected && input.eof() && copy.eof() && !input.bad() && !copy.bad();
}

struct Migration
{
    const fs::path root;
    unsigned moved = 0;
    unsigned conflicts = 0;
    unsigned failed = 0;

    void Conflict(const fs::path &source, const fs::path &destination)
    {
        ++conflicts;
        MikuPan_DiagLog("[migration] conflict: kept %s, left %s in place",
                        destination.c_str(), source.c_str());
    }

    void CopyMove(const fs::path &source, const fs::path &destination)
    {
        StageDirectory stage(root);
        const auto staged = stage.NewEntry();
        if (!CopyFile(source, staged) || !VerifyFile(source, staged))
            throw std::runtime_error("copy failed or did not match the source");

        // Expose only complete, verified copies. If interrupted before this
        // point, the original is intact and a later boot can retry it.
        if (EntryStatus(destination).type() != fs::file_type::not_found)
        {
            Conflict(source, destination);
            return;
        }
        if (!TryRename(staged, destination))
            throw std::runtime_error("could not publish verified copy");

        // Flush the published file and its directory entry before unlinking
        // the original. If the flush fails, keep both copies.
        SyncDestination();
        if (!fs::remove(source))
            throw std::runtime_error("could not remove source after verified copy");
        ++moved;
        MikuPan_DiagLog("[migration] moved %s -> %s (verified copy)",
                        source.c_str(), destination.c_str());
    }

    bool RemoveEmptyDirectory(const fs::path &path)
    {
        if (rmdir(path.c_str()) == 0)
        {
            MikuPan_DiagLog("[migration] removed empty directory %s", path.c_str());
            return true;
        }
        // Some filesystems report EEXIST instead of ENOTEMPTY.
        if (errno != ENOTEMPTY && errno != EEXIST && errno != ENOENT)
        {
            ++failed;
            MikuPan_DiagLog("[migration] could not remove %s (errno=%d)", path.c_str(), errno);
        }
        return false;
    }

    void MoveDirectoryContents(const fs::path &source, const fs::path &destination)
    {
        // Snapshot names before renaming entries so the iterator cannot skip
        // entries when the source directory changes underneath it.
        std::vector<fs::path> entries;
        for (const auto &entry : fs::directory_iterator(source))
            entries.push_back(entry.path());
        for (const auto &entry : entries)
            MoveEntry(entry, destination / entry.filename());
    }

    void MoveEntry(const fs::path &source, const fs::path &destination)
    {
        try
        {
            const auto from = EntryStatus(source).type();
            const auto to = EntryStatus(destination).type();
            if (from != fs::file_type::directory && from != fs::file_type::regular)
                throw std::runtime_error("not a regular file or directory");

            if (to == fs::file_type::not_found && TryRename(source, destination))
            {
                ++moved;
                MikuPan_DiagLog("[migration] moved %s -> %s (rename)",
                                source.c_str(), destination.c_str());
                return;
            }

            if (from == fs::file_type::directory &&
                (to == fs::file_type::directory || to == fs::file_type::not_found))
            {
                if (to == fs::file_type::not_found)
                {
                    fs::create_directory(destination);
                    if (EntryStatus(destination).type() != fs::file_type::directory)
                    {
                        Conflict(source, destination);
                        return;
                    }
                }
                // Merge directory contents without replacing either folder or
                // any file. This also resumes an interrupted directory copy.
                MoveDirectoryContents(source, destination);
                if (RemoveEmptyDirectory(source))
                {
                    ++moved;
                    MikuPan_DiagLog("[migration] moved %s -> %s (directory contents)",
                                    source.c_str(), destination.c_str());
                }
            }
            else if (to == fs::file_type::not_found)
                CopyMove(source, destination);
            else
                Conflict(source, destination);
        }
        catch (const std::exception &error)
        {
            ++failed;
            MikuPan_DiagLog("[migration] left %s in place: %s", source.c_str(), error.what());
        }
    }
};
} // namespace

void MikuPan_VitaMigrateUserData(const char *old_root, const char *new_root)
{
    try
    {
        const fs::path source(old_root);
        CleanupInterruptedCopies(new_root);
        const auto status = EntryStatus(source);
        if (status.type() == fs::file_type::not_found)
        {
            // Also covers power loss between removing the two directories.
            Migration{new_root}.RemoveEmptyDirectory(source.parent_path());
            MikuPan_DiagLog("[migration] no legacy data");
            return;
        }
        if (!fs::is_directory(status))
            throw std::runtime_error("legacy data path is not a directory");

        Migration migration{new_root};
        fs::create_directories(migration.root);
        if (!fs::is_directory(EntryStatus(migration.root)))
            throw std::runtime_error("destination data path is not a directory");

        migration.MoveDirectoryContents(source, migration.root);
        const bool finished = migration.RemoveEmptyDirectory(source);
        if (finished)
            migration.RemoveEmptyDirectory(source.parent_path());
        MikuPan_DiagLog("[migration] %s: %u moved, %u conflicts, %u errors",
                        finished ? "legacy folder removed" : "legacy folder retained",
                        migration.moved, migration.conflicts, migration.failed);
    }
    catch (const std::exception &error)
    {
        MikuPan_DiagLog("[migration] could not finish: %s", error.what());
    }
}

#ifdef MIKUPAN_INSTALL_JAPANESE_TEXT
// Only EU transition builds contain this code. Always prefer a file
// already installed by the player, a data pack or the legacy migration.
void MikuPan_VitaInstallJapaneseText(const char *root)
{
    namespace jp = MIKUPAN_NAMESPACE::JapaneseText;
    try
    {
        if (!fs::is_directory(EntryStatus(root)))
            throw std::runtime_error("game data folder unavailable");
        const auto destination = fs::path(root) / jp::Filename;
        if (EntryStatus(destination).type() != fs::file_type::not_found)
            return;

        std::vector<uint8_t> bytes(jp::PackSize);
        uLongf length = bytes.size();
        if (uncompress(bytes.data(), &length, kJapaneseSeed + kJapaneseSeedOffset,
                       sizeof(kJapaneseSeed) - kJapaneseSeedOffset) != Z_OK || length != bytes.size())
            throw std::runtime_error("could not unpack Japanese text");

        StageDirectory stage(root);
        const auto staged = stage.NewEntry();
        std::ofstream output(staged, std::ios::binary);
        output.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        output.close();
        if (!output.good())
            throw std::runtime_error("could not write Japanese text");
        SyncDestination();

        // Validate the actual readback with the same digest and format check
        // that the game uses. A partial file must never reach the data path.
        std::ifstream input(staged, std::ios::binary);
        input.read(reinterpret_cast<char *>(bytes.data()), bytes.size());
        if (!input || input.peek() != std::char_traits<char>::eof() || input.bad() ||
            !jp::Pack{}.Load(std::move(bytes)))
            throw std::runtime_error("Japanese text readback failed");
        input.close();
        if (EntryStatus(destination).type() != fs::file_type::not_found)
            return;
        if (!TryRename(staged, destination))
            throw std::runtime_error("could not install Japanese text");
        SyncDestination();
        MikuPan_DiagLog("[migration] installed verified JapaneseText.bin");
    }
    catch (const std::exception &error)
    {
        MikuPan_DiagLog("[migration] Japanese text installation deferred: %s", error.what());
    }
}
#endif

#ifdef MIKUPAN_INSTALL_CHINESE_TEXT
// Only EU transition builds contain this code. Always prefer a file
// already installed by the player, a data pack or the legacy migration.
void MikuPan_VitaInstallChineseText(const char *root)
{
    namespace jp = MIKUPAN_NAMESPACE::JapaneseText;
    try
    {
        if (!fs::is_directory(EntryStatus(root)))
            throw std::runtime_error("game data folder unavailable");
        const auto destination = fs::path(root) / jp::ChineseFilename;
        if (EntryStatus(destination).type() != fs::file_type::not_found)
            return;

        std::vector<uint8_t> bytes(jp::ChinesePackSize);
        uLongf length = bytes.size();
        if (uncompress(bytes.data(), &length, kChineseSeed + kChineseSeedOffset,
                       sizeof(kChineseSeed) - kChineseSeedOffset) != Z_OK || length != bytes.size())
            throw std::runtime_error("could not unpack Chinese text");

        StageDirectory stage(root);
        const auto staged = stage.NewEntry();
        std::ofstream output(staged, std::ios::binary);
        output.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        output.close();
        if (!output.good())
            throw std::runtime_error("could not write Chinese text");
        SyncDestination();

        // Validate the actual readback with the same digest and format check
        // that the game uses. A partial file must never reach the data path.
        std::ifstream input(staged, std::ios::binary);
        input.read(reinterpret_cast<char *>(bytes.data()), bytes.size());
        if (!input || input.peek() != std::char_traits<char>::eof() || input.bad() ||
            !jp::Pack{}.LoadChinese(std::move(bytes)))
            throw std::runtime_error("Chinese text readback failed");
        input.close();
        if (EntryStatus(destination).type() != fs::file_type::not_found)
            return;
        if (!TryRename(staged, destination))
            throw std::runtime_error("could not install Chinese text");
        SyncDestination();
        MikuPan_DiagLog("[migration] installed verified ChineseText.bin");
    }
    catch (const std::exception &error)
    {
        MikuPan_DiagLog("[migration] Chinese text installation deferred: %s", error.what());
    }
}
#endif
