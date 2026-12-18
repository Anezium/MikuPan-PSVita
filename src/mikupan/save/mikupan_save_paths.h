#include "mikupan/mikupan_region.h"
#ifndef MIKUPAN_SAVE_PATHS_H
#define MIKUPAN_SAVE_PATHS_H
#include <filesystem>
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdio>
#include <string>
#include <system_error>
#ifdef _WIN32
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#ifdef __vita__
#include <psp2/io/fcntl.h>
#endif

MIKUPAN_NAMESPACE_BEGIN

namespace MikuPanSave
{
// SDL and ImGui use UTF-8; filesystem paths use UTF-16 on Windows.
inline std::string PathUtf8(const std::filesystem::path &path)
{
    const auto text = path.u8string();
    return {reinterpret_cast<const char *>(text.data()), text.size()};
}
inline std::filesystem::path AppendFilenameSuffix(const std::filesystem::path &path,
                                                  const char *suffix)
{
    std::filesystem::path result = path;
    result += suffix;
    return result;
}
// A slot is rewritten through these two names, so a crash or a suspend during a
// write can never truncate the save the player still has on the card.
inline std::filesystem::path SaveTemporaryPath(const std::filesystem::path &path)
{
    return AppendFilenameSuffix(path, ".tmp");
}
inline std::filesystem::path SaveBackupPath(const std::filesystem::path &path)
{
    return AppendFilenameSuffix(path, ".bak");
}
// Best effort. Vita has no directory handle to flush, and its `fsync()` is
// `sceIoSyncByFd()`, so the whole device is synced to keep the rename that
// published a slot durable.
inline void SyncSaveDirectory(const std::filesystem::path &directory)
{
    if (directory.empty())
    {
        return;
    }
#ifdef _WIN32
    (void) directory;
#elif defined(__vita__)
    const std::string text = PathUtf8(directory);
    const auto colon = text.find(':');
    const auto slash = text.find('/');
    const std::string device =
        colon != std::string::npos && (slash == std::string::npos || colon < slash)
            ? text.substr(0, colon + 1) : "ux0:";
    sceIoSync(device.c_str(), 0);
#else
    const int descriptor = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
    if (descriptor < 0)
    {
        return;
    }
    fsync(descriptor);
    close(descriptor);
#endif
}
// Writes `size` bytes to `path` without ever leaving a partial file behind.
// The previous contents survive as `<path>.bak` until the new file is in place,
// and that backup is kept afterwards so a slot damaged by an unexpected write
// error can still be recovered.
inline bool WriteSaveFileAtomically(const std::filesystem::path &path,
                                    const void *data, size_t size,
                                    std::string &error)
{
    if (path.empty() || (size != 0 && data == nullptr))
    {
        error = "Invalid save file request.";
        return false;
    }

    const std::filesystem::path temporary = SaveTemporaryPath(path);
    const std::filesystem::path backup = SaveBackupPath(path);
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);

#ifdef _WIN32
    FILE *file = _wfopen(temporary.c_str(), L"wb");
#else
    FILE *file = std::fopen(temporary.c_str(), "wb");
#endif
    if (file == nullptr)
    {
        error = "Cannot create the save file.";
        return false;
    }

    bool written = size == 0 || std::fwrite(data, 1, size, file) == size;
    if (written && std::fflush(file) != 0)
    {
        written = false;
    }
#ifdef _WIN32
    if (written && _commit(_fileno(file)) != 0)
    {
        written = false;
    }
#else
    if (written && fsync(fileno(file)) != 0)
    {
        written = false;
    }
#endif
    if (std::fclose(file) != 0)
    {
        written = false;
    }
    if (!written)
    {
        std::filesystem::remove(temporary, ignored);
        error = "Writing the save file failed.";
        return false;
    }

    std::filesystem::path rotated;
    const bool had_slot = std::filesystem::is_regular_file(path, ignored);
    ignored.clear();
    if (had_slot)
    {
        std::filesystem::remove(backup, ignored);
        std::error_code rotate_error;
        std::filesystem::rename(path, backup, rotate_error);
        if (rotate_error)
        {
            // Some filesystems would still allow the next rename to replace
            // the live slot, leaving no copy of the previous save.
            std::filesystem::remove(temporary, ignored);
            error = "Cannot preserve the previous save file.";
            return false;
        }
        rotated = backup;
    }

    std::error_code publish_error;
    std::filesystem::rename(temporary, path, publish_error);
    if (publish_error)
    {
        // Restore the previous slot instead of leaving the player without one.
        if (!rotated.empty())
        {
            std::error_code restore_error;
            std::filesystem::rename(rotated, path, restore_error);
        }
        std::filesystem::remove(temporary, ignored);
        error = "Cannot replace the save file.";
        return false;
    }

    SyncSaveDirectory(path.parent_path());
    error.clear();
    return true;
}
inline bool IsModernSaveFilename(const std::filesystem::path& path)
{
    return PathUtf8(path.filename()).rfind("MikuPanSave", 0) == 0
           && path.extension() == ".dat";
}
inline bool IsPcSaveFilename(const std::filesystem::path& path,
                             const std::string& legacy_prefix)
{
    if (IsModernSaveFilename(path))
        return true;
    const std::string filename = PathUtf8(path.filename());
    if (legacy_prefix.empty() || filename.rfind(legacy_prefix, 0) != 0)
        return false;
    const auto suffix = filename.substr(legacy_prefix.size());
    return !suffix.empty() && std::all_of(suffix.begin(), suffix.end(),
        [](unsigned char ch) { return ch >= '0' && ch <= '9'; });
}
inline int PcSaveFileNumber(const std::filesystem::path& path,
                            const std::string& legacy_prefix)
{
    const std::string stem = PathUtf8(path.stem());
    const std::string prefix = stem.rfind("MikuPanSave", 0) == 0
                                   ? "MikuPanSave" : legacy_prefix;
    if (prefix.empty() || stem.rfind(prefix, 0) != 0 || stem.size() <= prefix.size())
        return -1;
    int number = -1;
    const char* first = stem.data() + prefix.size();
    const char* last = stem.data() + stem.size();
    const auto result = std::from_chars(first, last, number);
    return result.ec == std::errc() && result.ptr == last ? number : -1;
}
inline std::string ModernSaveFilename(int number)
{
    char name[64];
    std::snprintf(name, sizeof(name), "MikuPanSave%04d.dat", number);
    return name;
}
} // namespace MikuPanSave

MIKUPAN_NAMESPACE_END
#endif
