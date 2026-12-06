#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Standalone Spike 1 GXM boot presenter.
 * Owns sceGxmInitialize and double-buffered 960x544 CDRAM scanout independently
 * of mikupan_gpu.h, drawing a CPU-filled asymmetric orientation fixture. */
int MikuPan_BootPresenterInit(void);
int MikuPan_BootPresenterFlip(int frame_index);
void MikuPan_BootPresenterShutdown(void);

#ifdef __cplusplus
}
#endif
