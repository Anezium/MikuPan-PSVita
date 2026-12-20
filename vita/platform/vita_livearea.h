#pragma once

// Run before initializing SDL and the game. A refresh is optional.
namespace VitaLiveArea
{
#ifdef MIKUPAN_REFRESH_LIVEAREA
void Refresh();
#else
inline void Refresh() {}
#endif
}
