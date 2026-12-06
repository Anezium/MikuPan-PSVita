#include "boot_presenter.h"
#include "../platform/vita_diag.h"

#include <stdint.h>
#include <string.h>

#ifdef __vita__
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>

#define FFV_DISP_W 960
#define FFV_DISP_H 544
#define FFV_DISP_STRIDE 960
#define FFV_DISP_BUFFERS 2

typedef struct {
    void *address;
} FfvDisplayData;

static SceUID g_disp_uids[FFV_DISP_BUFFERS] = {-1, -1};
static uint32_t *g_disp_ptrs[FFV_DISP_BUFFERS] = {NULL, NULL};
static SceGxmSyncObject *g_disp_syncs[FFV_DISP_BUFFERS] = {NULL, NULL};
static int g_front_idx = 0;
static int g_back_idx = 1;
static int g_gxm_initialized = 0;

static void DisplayCallback(const void *callback_data)
{
    const FfvDisplayData *dd = (const FfvDisplayData *)callback_data;
    SceDisplayFrameBuf fb;
    memset(&fb, 0, sizeof(fb));
    fb.size = sizeof(fb);
    fb.base = dd->address;
    fb.pitch = FFV_DISP_STRIDE;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = FFV_DISP_W;
    fb.height = FFV_DISP_H;
    sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
}

static uint32_t PackABGR(uint8_t r, uint8_t g, uint8_t b)
{
    return 0xFF000000U | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;
}

/* Asymmetric orientation fixture:
 *   Top-left: crimson + white corner L-mark
 *   Top-right: teal
 *   Bottom-left: amber
 *   Bottom-right: slate
 *   Animated progress bar along the top edge. */
static void FillOrientationFixture(uint32_t *dst, int frame_index)
{
    const uint32_t c_tl = PackABGR(140, 28, 36);
    const uint32_t c_tr = PackABGR(24, 110, 120);
    const uint32_t c_bl = PackABGR(160, 110, 24);
    const uint32_t c_br = PackABGR(36, 42, 58);
    const uint32_t c_white = PackABGR(240, 240, 240);
    const uint32_t c_bar = PackABGR(80, 220, 120);
    const int bar_x = (frame_index * 8) % FFV_DISP_W;

    for (int y = 0; y < FFV_DISP_H; ++y)
    {
        uint32_t *row = dst + y * FFV_DISP_STRIDE;
        const int top = (y < FFV_DISP_H / 2);
        const uint32_t left_c = top ? c_tl : c_bl;
        const uint32_t right_c = top ? c_tr : c_br;
        for (int x = 0; x < FFV_DISP_W; ++x)
        {
            uint32_t c = (x < FFV_DISP_W / 2) ? left_c : right_c;
            if ((x >= 24 && x < 96 && y >= 24 && y < 40) ||
                (x >= 24 && x < 40 && y >= 24 && y < 96))
                c = c_white;
            if (y >= 4 && y < 12 && x >= bar_x && x < bar_x + 48)
                c = c_bar;
            row[x] = c;
        }
    }
}

static size_t AlignUp(size_t v, size_t a)
{
    return (v + a - 1U) & ~(a - 1U);
}

int MikuPan_BootPresenterInit(void)
{
    MikuPan_DiagLogMemoryAndClocks("before_gxm_init");

    SceGxmInitializeParams params;
    memset(&params, 0, sizeof(params));
    params.flags = 0;
    params.displayQueueMaxPendingCount = FFV_DISP_BUFFERS - 1;
    params.displayQueueCallback = DisplayCallback;
    params.displayQueueCallbackDataSize = sizeof(FfvDisplayData);
    params.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;

    int rc = sceGxmInitialize(&params);
    if (rc != 0)
    {
        MikuPan_DiagLog("sceGxmInitialize failed: 0x%08x", (unsigned)rc);
        return 0;
    }
    g_gxm_initialized = 1;

    const size_t fb_bytes = AlignUp((size_t)FFV_DISP_STRIDE * FFV_DISP_H * 4U, 256U * 1024U);
    for (int i = 0; i < FFV_DISP_BUFFERS; ++i)
    {
        g_disp_uids[i] = sceKernelAllocMemBlock("ffv_disp", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                                                (SceSize)fb_bytes, NULL);
        if (g_disp_uids[i] < 0)
        {
            MikuPan_DiagLog("CDRAM display alloc %d failed: 0x%08x", i, (unsigned)g_disp_uids[i]);
            MikuPan_BootPresenterShutdown();
            return 0;
        }
        void *base = NULL;
        sceKernelGetMemBlockBase(g_disp_uids[i], &base);
        g_disp_ptrs[i] = (uint32_t *)base;
        rc = sceGxmMapMemory(base, fb_bytes,
                             (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE));
        if (rc != 0)
        {
            MikuPan_DiagLog("sceGxmMapMemory %d failed: 0x%08x", i, (unsigned)rc);
            MikuPan_BootPresenterShutdown();
            return 0;
        }
        rc = sceGxmSyncObjectCreate(&g_disp_syncs[i]);
        if (rc != 0)
        {
            MikuPan_DiagLog("sceGxmSyncObjectCreate %d failed: 0x%08x", i, (unsigned)rc);
            MikuPan_BootPresenterShutdown();
            return 0;
        }
        FillOrientationFixture(g_disp_ptrs[i], i);
    }

    g_front_idx = 0;
    g_back_idx = 1;
    MikuPan_DiagLogMemoryAndClocks("after_gxm_init");
    return 1;
}

int MikuPan_BootPresenterFlip(int frame_index)
{
    if (!g_gxm_initialized)
        return 0;
    FillOrientationFixture(g_disp_ptrs[g_back_idx], frame_index);
    FfvDisplayData dd;
    dd.address = g_disp_ptrs[g_back_idx];
    int rc = sceGxmDisplayQueueAddEntry(g_disp_syncs[g_front_idx], g_disp_syncs[g_back_idx], &dd);
    if (rc != 0)
    {
        MikuPan_DiagLog("sceGxmDisplayQueueAddEntry failed at frame %d: 0x%08x",
                        frame_index, (unsigned)rc);
        return 0;
    }
    int tmp = g_front_idx;
    g_front_idx = g_back_idx;
    g_back_idx = tmp;
    return 1;
}

void MikuPan_BootPresenterShutdown(void)
{
    if (g_gxm_initialized)
        sceGxmDisplayQueueFinish();

    for (int i = 0; i < FFV_DISP_BUFFERS; ++i)
    {
        if (g_disp_syncs[i])
        {
            sceGxmSyncObjectDestroy(g_disp_syncs[i]);
            g_disp_syncs[i] = NULL;
        }
        if (g_disp_ptrs[i])
        {
            sceGxmUnmapMemory(g_disp_ptrs[i]);
            g_disp_ptrs[i] = NULL;
        }
        if (g_disp_uids[i] >= 0)
        {
            sceKernelFreeMemBlock(g_disp_uids[i]);
            g_disp_uids[i] = -1;
        }
    }
    if (g_gxm_initialized)
    {
        sceGxmTerminate();
        g_gxm_initialized = 0;
    }
}
#else
int MikuPan_BootPresenterInit(void) { return 1; }
int MikuPan_BootPresenterFlip(int frame_index) { (void)frame_index; return 1; }
void MikuPan_BootPresenterShutdown(void) {}
#endif
