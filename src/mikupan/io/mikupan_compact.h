#pragma once

#include "mikupan/mikupan_region.h"

#include <filesystem>
#include <string>

struct SDL_IOStream;

MIKUPAN_NAMESPACE_BEGIN
namespace MikuPanCompact
{
// Match the Vita texture loader. A present root file takes precedence even
// when it fails validation, so an unrelated game/ copy cannot mask damage.
inline std::string DataPath(const std::filesystem::path& root, const char* name)
{
    std::error_code ec;
    const auto path = root / name;
    if (std::filesystem::is_regular_file(path, ec)) return path.generic_string();
    return (root / "game" / name).generic_string();
}

// Each caller owns an independent cursor, decoder and bounded cache. Close
// with SDL_CloseIO. Physical reads stay on the suspend-aware SDL backend.
// A loose PSS takes priority. HasMovie checks the container only.
bool IsMovie(const char* path);
bool HasMovie(const char* path);
SDL_IOStream* OpenMovie(const char* path);
bool CheckMovieOverlay(const char* folder);
bool IsArchive(const char* path);
SDL_IOStream* OpenArchive(const char* path);
// Both versions expose the original v4 address space. Only an overlay uses
// base_path. A base must be standalone, preventing reference cycles.
SDL_IOStream* OpenTexture(const char* path, const char* base_path = nullptr);
}
MIKUPAN_NAMESPACE_END
