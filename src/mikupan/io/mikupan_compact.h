#pragma once

#include "mikupan/mikupan_region.h"

struct SDL_IOStream;

MIKUPAN_NAMESPACE_BEGIN
namespace MikuPanCompact
{
// Each caller owns an independent cursor, decoder and bounded cache. Close
// with SDL_CloseIO. Physical reads stay on the suspend-aware SDL backend.
bool IsArchive(const char* path);
SDL_IOStream* OpenArchive(const char* path);
// Both versions expose the original v4 address space. Only an overlay uses
// base_path. A base must be standalone, preventing reference cycles.
SDL_IOStream* OpenTexture(const char* path, const char* base_path = nullptr);
}
MIKUPAN_NAMESPACE_END
