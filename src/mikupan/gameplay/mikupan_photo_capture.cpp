#include "mikupan/mikupan_region.h"
#include "mikupan/gameplay/mikupan_photo_capture.h"

#include "common.h"
#include "enums.h"
#include "typedefs.h"

#include "graphics/graph2d/effect_sub.h"
#include "graphics/graph2d/tim2.h"
#include "ingame/photo/pht_make.h"
#include "main/glob.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/mikupan_config.h"
#include "mikupan/mikupan_memory.h"
#include "mikupan/mikupan_screenshot.h"
#include "mikupan/mikupan_utils.h"
#include "mikupan/rendering/mikupan_renderer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef MIKUPAN_USE_GXM_BACKEND
#include <SDL3/SDL_thread.h>
#include <errno.h>
#include <sys/stat.h>
#ifdef __vita__
#include <psp2/io/fcntl.h>
#endif
extern "C" unsigned int MikuPan_PowerGetResumeEpoch(void);
extern "C" int MikuPan_PowerIsSuspended(void);
#endif


MIKUPAN_NAMESPACE_BEGIN

static u_short MikuPan_PhotoPackRgb555(int r, int g, int b)
{
    return (u_short)(0x8000 | ((b & 0x1f) << 10) |
                     ((g & 0x1f) << 5) | (r & 0x1f));
}

enum
{
    PHOTO_CAPTURE_X = 128,
    PHOTO_CAPTURE_Y = 80,
    PHOTO_CAPTURE_FIELD_H = PHOTO_CAPTURE_H / 2,
    PHOTO_CAPTURE_PITCH = PHOTO_CAPTURE_W,
    PHOTO_NEGATIVE_PROTECT_X = PHOTO_CAPTURE_X,
    PHOTO_NEGATIVE_PROTECT_Y = PHOTO_CAPTURE_Y,
    PHOTO_NEGATIVE_PROTECT_W = PHOTO_CAPTURE_W,
    PHOTO_NEGATIVE_PROTECT_H = PHOTO_CAPTURE_H,
};

static u_short g_photo_capture_555[PHOTO_CAPTURE_PITCH * PHOTO_CAPTURE_FIELD_H];
static unsigned char *g_photo_preview_rgba = NULL;
static int g_photo_preview_w = 0;
static int g_photo_preview_h = 0;
static int g_photo_capture_valid = 0;
static unsigned int g_photo_readback_token;
static bool g_photo_compression_due;
static int g_photo_hint3d_base_valid = 0;
static int g_photo_frame_overlay_active = 0;
static int g_photo_preview_drawn_this_game_frame = 0;

static void MikuPan_ActivateResolvedPhotoNegative(void);
static void MikuPan_ClearResolvedPhotoHint3DBase(void);
static void MikuPan_StageResolvedPhotoCaptureAsHint3DBase(void);
static int MikuPan_EnsurePhotoPreviewBuffer(int width, int height)
{
#ifdef MIKUPAN_USE_GXM_BACKEND
    // A previous PNG may still be reading these pixels, even if the
    // allocation is already large enough for the next preview.
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_FINISH);
#endif
    const size_t bytes = (size_t)width * (size_t)height * 4u;

    if (width <= 0 || height <= 0)
    {
        return 0;
    }

    if (g_photo_preview_rgba != NULL &&
        g_photo_preview_w == width &&
        g_photo_preview_h == height)
    {
        return 1;
    }

    free(g_photo_preview_rgba);
    g_photo_preview_rgba = (unsigned char *)malloc(bytes);
    if (g_photo_preview_rgba == NULL)
    {
        g_photo_preview_w = 0;
        g_photo_preview_h = 0;
        return 0;
    }

    g_photo_preview_w = width;
    g_photo_preview_h = height;
    return 1;
}

static void MikuPan_GetPhotoSourceRect(int src_w, int src_h,
                                        int *crop_x, int *crop_y,
                                        int *crop_w, int *crop_h)
{
    float viewport_x = 0.0f;
    float viewport_y = 0.0f;
    float viewport_w = 0.0f;
    float viewport_h = 0.0f;
    float viewport_scale = 1.0f;
    int x0;
    int y0;
    int x1;
    int y1;

    MikuPan_GetPS2Viewport(src_w, src_h,
                           &viewport_x, &viewport_y,
                           &viewport_w, &viewport_h,
                           &viewport_scale);

    x0 = (int)(viewport_x + (float)PHOTO_CAPTURE_X * viewport_scale + 0.5f);
    y0 = (int)(viewport_y + (float)PHOTO_CAPTURE_Y * viewport_scale + 0.5f);
    x1 = (int)(viewport_x + (float)(PHOTO_CAPTURE_X + PHOTO_CAPTURE_W) * viewport_scale + 0.5f);
    y1 = (int)(viewport_y + (float)(PHOTO_CAPTURE_Y + PHOTO_CAPTURE_H) * viewport_scale + 0.5f);

    x0 = MikuPan_ClampInt(x0, 0, src_w - 1);
    y0 = MikuPan_ClampInt(y0, 0, src_h - 1);
    x1 = MikuPan_ClampInt(x1, x0 + 1, src_w);
    y1 = MikuPan_ClampInt(y1, y0 + 1, src_h);

    *crop_x = x0;
    *crop_y = y0;
    *crop_w = x1 - x0;
    *crop_h = y1 - y0;
}

static void MikuPan_CopyPhotoSourceToPreview(const unsigned char *src_rgba,
                                             int src_w,
                                             int src_h)
{
    int crop_x = 0;
    int crop_y = 0;
    int crop_w = src_w;
    int crop_h = src_h;

    if (!MikuPan_EnsurePhotoPreviewBuffer(PHOTO_CAPTURE_W, PHOTO_CAPTURE_H))
    {
        return;
    }

    MikuPan_GetPhotoSourceRect(src_w, src_h, &crop_x, &crop_y, &crop_w, &crop_h);

    for (int y = 0; y < PHOTO_CAPTURE_H; y++)
    {
        int sy = crop_y + (int)(((long long)y * crop_h) / PHOTO_CAPTURE_H);
        if (sy < 0) sy = 0;
        if (sy >= src_h) sy = src_h - 1;

        for (int x = 0; x < PHOTO_CAPTURE_W; x++)
        {
            int sx = crop_x + (int)(((long long)x * crop_w) / PHOTO_CAPTURE_W);
            if (sx < 0) sx = 0;
            if (sx >= src_w) sx = src_w - 1;

            memcpy(g_photo_preview_rgba +
                       ((size_t)y * PHOTO_CAPTURE_W + x) * 4u,
                   src_rgba + ((size_t)sy * src_w + sx) * 4u,
                   4);
        }
    }
}

static void MikuPan_UpdatePhotoSaveBufferFromPreview(void)
{
    if (g_photo_preview_rgba == NULL ||
        g_photo_preview_w != PHOTO_CAPTURE_W ||
        g_photo_preview_h != PHOTO_CAPTURE_H)
    {
        return;
    }

    for (int y = 0; y < PHOTO_CAPTURE_FIELD_H; y++)
    {
        for (int x = 0; x < PHOTO_CAPTURE_W; x++)
        {
            const unsigned char *p = g_photo_preview_rgba +
                ((size_t)(y * 2) * PHOTO_CAPTURE_W + x) * 4u;
            g_photo_capture_555[x + y * PHOTO_CAPTURE_PITCH] =
                MikuPan_PhotoPackRgb555(p[0] >> 3, p[1] >> 3, p[2] >> 3);
        }
    }
}

// Only the game thread reads the tiled target. The compressor receives a
// private copy after that read and never touches a renderer allocation.
static bool FinishPhotoReadback(bool wait)
{
#ifdef MIKUPAN_USE_GXM_BACKEND
    if (g_photo_readback_token)
    {
        const int result = MikuPan_VitaGpuReadPhoto(g_photo_readback_token,
            PHOTO_CAPTURE_W, PHOTO_CAPTURE_H, g_photo_preview_rgba, wait);
        if (result == 0 && !wait)
            return false;
        g_photo_readback_token = 0;
        if (result <= 0)
        {
            g_photo_capture_valid = 0;
            g_photo_compression_due = false;
            return false;
        }
        MikuPan_UpdatePhotoSaveBufferFromPreview();
    }
#else
    (void)wait;
#endif
    return true;
}

static void DiscardPhotoCapture()
{
    g_photo_capture_valid = 0;
    g_photo_readback_token = 0;
    g_photo_compression_due = false;
}

int MikuPan_CapturePhotoForLater(void)
{
    int source_w;
    int source_h;
    unsigned char *rgba;

    DiscardPhotoCapture();
    g_photo_frame_overlay_active = 0;

    if (MikuPan_EnsurePhotoPreviewBuffer(PHOTO_CAPTURE_W, PHOTO_CAPTURE_H) &&
        MikuPan_ReadCurrentSceneCaptureRectRGBA8TopLeft(
            PHOTO_CAPTURE_X, PHOTO_CAPTURE_Y,
            PHOTO_CAPTURE_W, PHOTO_CAPTURE_H,
            PHOTO_CAPTURE_W, PHOTO_CAPTURE_H,
            g_photo_preview_rgba, &g_photo_readback_token))
    {
        MikuPan_CapturePhotoFramebuffer();
        MikuPan_SetPhotoNegativeSourceTextureReference(
            MikuPan_GetPhotoFramebufferTextureId(),
            MikuPan_GetPhotoFramebufferWidth(),
            MikuPan_GetPhotoFramebufferHeight());
        if (!g_photo_readback_token)
        {
            MikuPan_UpdatePhotoSaveBufferFromPreview();
            MikuPan_UpdatePhotoPreviewTextureRGBA(
                g_photo_preview_w, g_photo_preview_h, g_photo_preview_rgba);
        }
        g_photo_capture_valid = 1;
        MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(0);
        return 1;
    }

    MikuPan_CapturePhotoFramebuffer();

    source_w = MikuPan_GetPhotoFramebufferWidth();
    source_h = MikuPan_GetPhotoFramebufferHeight();
    if (source_w <= 0 || source_h <= 0)
    {
        source_w = MikuPan_GetWindowWidth();
        source_h = MikuPan_GetWindowHeight();
    }

    if (source_w <= 0 || source_h <= 0)
    {
        MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(0);
        return 0;
    }

    if (MikuPan_EnsurePhotoPreviewBuffer(PHOTO_CAPTURE_W, PHOTO_CAPTURE_H) &&
        MikuPan_ReadPhotoCaptureRectRGBA8TopLeft(
            PHOTO_CAPTURE_X, PHOTO_CAPTURE_Y,
            PHOTO_CAPTURE_W, PHOTO_CAPTURE_H,
            PHOTO_CAPTURE_W, PHOTO_CAPTURE_H,
            g_photo_preview_rgba))
    {
        MikuPan_SetPhotoNegativeSourceTextureReference(
            MikuPan_GetPhotoFramebufferTextureId(),
            MikuPan_GetPhotoFramebufferWidth(),
            MikuPan_GetPhotoFramebufferHeight());
        MikuPan_UpdatePhotoSaveBufferFromPreview();
        g_photo_capture_valid = 1;
        MikuPan_UpdatePhotoPreviewTextureRGBA(
            g_photo_preview_w,
            g_photo_preview_h,
            g_photo_preview_rgba);
        MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(0);
        return 1;
    }

    rgba = (unsigned char *)malloc((size_t)source_w * (size_t)source_h * 4u);
    if (rgba == NULL)
    {
        MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(0);
        return 0;
    }

    if (!MikuPan_ReadPhotoFramebufferRGBA8TopLeft(source_w, source_h, rgba))
    {
        free(rgba);
        MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(0);
        return 0;
    }

    MikuPan_UpdatePhotoNegativeSourceTextureRGBA(source_w, source_h, rgba);

    MikuPan_CopyPhotoSourceToPreview(rgba, source_w, source_h);
    free(rgba);

    if (g_photo_preview_rgba == NULL)
    {
        MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(0);
        return 0;
    }

    MikuPan_UpdatePhotoSaveBufferFromPreview();
    g_photo_capture_valid = 1;
    MikuPan_UpdatePhotoPreviewTextureRGBA(
        g_photo_preview_w,
        g_photo_preview_h,
        g_photo_preview_rgba);
    MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(0);
    return 1;
}

static void MikuPan_ClearResolvedPhotoHint3DBase(void)
{
    g_photo_hint3d_base_valid = 0;
    MikuPan_ClearPhotoBasePreviewOverlay();
}

static void MikuPan_StageResolvedPhotoCaptureAsHint3DBase(void)
{
    if (!g_photo_capture_valid || g_photo_preview_rgba == NULL || !FinishPhotoReadback(true))
    {
        return;
    }

    g_photo_hint3d_base_valid = MikuPan_UpdatePhotoBasePreviewTextureRGBA(
        g_photo_preview_w,
        g_photo_preview_h,
        g_photo_preview_rgba);
}

void MikuPan_StagePhotoCaptureForSave(void)
{
    MikuPan_ClearResolvedPhotoHint3DBase();
    MikuPan_CapturePhotoForLater();
}

int MikuPan_HasPhotoCapture(void)
{
    return g_photo_capture_valid != 0;
}

int MikuPan_ResolvePhotoCapture(void)
{
    return g_photo_capture_valid && FinishPhotoReadback(true);
}

static void MikuPan_ClearStagedPhotoCaptureForSave(void)
{
    DiscardPhotoCapture();
    MikuPan_ClearPhotoFrameOverlay();
}

void MikuPan_OnHiddenFurniturePhotoStart(void)
{
    /* The first resolved capture is the visible-furniture photo. Before the
     * hidden-furniture render runs, preserve that frame as the 3D hint base,
     * then clear it as the save target so PhotoMake() captures the hidden
     * version. Renderer history/screen-copy suppression stays in this MikuPan
     * hook instead of being spelled out in pht_main.c.
     */
    MikuPan_ClearSceneFeedbackFrameHistory();
    MikuPan_SuppressNextSceneFeedbackFrameCapture();
    MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(1);
    MikuPan_StageResolvedPhotoCaptureAsHint3DBase();
    MikuPan_ClearStagedPhotoCaptureForSave();
}

void MikuPan_TakePhotoFromResolvedScreen(void)
{
    if ((!g_photo_capture_valid && !MikuPan_CapturePhotoForLater()) ||
        !FinishPhotoReadback(true))
    {
        TakePhotoFromScreen();
        return;
    }

    g_photo_compression_due = false;
    *(int *)MikuPan_GetHostAddress(EVENT_ADDRESS) = 0x18000;
    memcpy((u_char *)MikuPan_GetHostAddress(EVENT_ADDRESS) + 16,
           g_photo_capture_555,
           sizeof(g_photo_capture_555));

#ifdef MIKUPAN_USE_GXM_BACKEND
    // Every successful capture has already supplied this exact preview.
    // Retry if the first allocation failed or the renderer was reset.
    if (MikuPan_HasPhotoPreviewTexture(g_photo_preview_w, g_photo_preview_h))
        return;
#endif
    MikuPan_UpdatePhotoPreviewTextureRGBA(
        g_photo_preview_w,
        g_photo_preview_h,
        g_photo_preview_rgba);
}

#ifdef MIKUPAN_USE_GXM_BACKEND
// The capture buffer is private to this file. From a successful
// FinishPhotoReadback(true) until the next EnsurePhotoPreviewBuffer it
// is read-only. A single export can borrow it for that interval without
// another 384 KiB allocation or a copy on the commit frame.
struct AlbumExport
{
    SDL_Thread *thread;
    const unsigned char *pixels;
    int width, height;
    unsigned int epoch;
    bool retry;
    char path[1024];
};

static AlbumExport album_export;

static int SDLCALL WriteAlbumExport(void *data)
{
    auto &job = *static_cast<AlbumExport *>(data);
    // Keep an incomplete write out of the list of finished images. Never
    // reuse a name left by another capture or an interrupted export.
    struct stat st;
    char temporary[sizeof(job.path) + 6];
    const int base = (int)strlen(job.path) - 4;
    if (base < 1 || base + 8 > (int)sizeof(job.path))
        return 0;
    for (int i = 0; i <= 99; ++i)
    {
        if (i)
            snprintf(job.path + base, sizeof(job.path) - base, "-%02d.png", i);
        snprintf(temporary, sizeof(temporary), "%s.part", job.path);
        if (stat(job.path, &st) == 0)
            continue;
        if (errno != ENOENT)
            return 0;
        if (stat(temporary, &st) == 0)
            continue;
        if (errno != ENOENT)
            return 0;
#ifdef __vita__
        // Reserve the staging name before allowing the writer to truncate it.
        const SceUID fd = sceIoOpen(temporary, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_EXCL, 0666);
        if (fd < 0)
            return 0;
        const bool reserved = sceIoClose(fd) >= 0;
#else
        FILE *file = fopen(temporary, "wbx");
        if (!file)
            return 0;
        const bool reserved = fclose(file) == 0;
#endif
        if (reserved && MikuPan_ScreenshotWritePng(temporary, job.pixels, job.width, job.height))
        {
#ifdef __vita__
            // Vita libc rename removes the destination first.
            if (sceIoRename(temporary, job.path) == 0)
#else
            if (rename(temporary, job.path) == 0)
#endif
                return 1;
        }
        remove(temporary);
        return 0;
    }
    return 0;
}

static void ReportAlbumExport(int ok)
{
    if (ok)
        info_log("Album photo exported: %s (%dx%d)", album_export.path,
                 album_export.width, album_export.height);
    else
        info_log("Album photo export: failed to write %s", album_export.path);
}

void MikuPan_ServiceAlbumExport(MikuPan_AlbumExportAction action)
{
    SDL_Thread *thread = album_export.thread;
    if (!thread && !album_export.retry)
        return;
    // Power callbacks run on a different thread. Only the game thread
    // services the worker, including across a suspend with no SDL event.
    const bool finish = action == ALBUM_EXPORT_FINISH;
    if (!finish && MikuPan_PowerIsSuspended())
        return;
    if (thread && action == ALBUM_EXPORT_POLL && SDL_GetThreadState(thread) != SDL_THREAD_COMPLETE)
        return;
    int ok = 0;
    if (thread)
    {
        SDL_WaitThread(thread, &ok);
        album_export.thread = nullptr;
    }
    // The device may have suspended while SDL_WaitThread was running.
    // A replacement or quit must always end the loan of the preview.
    album_export.retry = !ok && !finish && MikuPan_PowerIsSuspended();
    if (album_export.retry)
        return;
    if (!ok && album_export.epoch != MikuPan_PowerGetResumeEpoch() && !MikuPan_PowerIsSuspended())
    {
        album_export.epoch = MikuPan_PowerGetResumeEpoch();
        if (!finish)
        {
            album_export.thread = SDL_CreateThread(WriteAlbumExport, "photo-png", &album_export);
            if (album_export.thread)
                return;
        }
        ok = WriteAlbumExport(&album_export);
    }
    ReportAlbumExport(ok);
}
#endif

void MikuPan_ExportAlbumPhotoPng(int slot_no)
{
    if (!mikupan_configuration.album_photo_png_export_enabled)
    {
        return;
    }

    if (!g_photo_capture_valid || g_photo_preview_rgba == NULL || !FinishPhotoReadback(true))
    {
        return;
    }

    char filename[128];
    time_t t = time(NULL);
    struct tm lt;
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    snprintf(filename, sizeof(filename),
             "mikupan_album_photo_%02d_%04d%02d%02d_%02d%02d%02d.png",
             slot_no,
             lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
             lt.tm_hour, lt.tm_min, lt.tm_sec);

    char path[1024];
    if (!MikuPan_ResolveUserPath(filename, path, sizeof(path)))
    {
        info_log("Album photo export: failed to resolve output path");
        return;
    }

#ifdef MIKUPAN_USE_GXM_BACKEND
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_FINISH);
    album_export.pixels = g_photo_preview_rgba;
    album_export.width = g_photo_preview_w;
    album_export.height = g_photo_preview_h;
    memcpy(album_export.path, path, strlen(path) + 1);
    album_export.epoch = MikuPan_PowerGetResumeEpoch();
    album_export.thread = SDL_CreateThread(WriteAlbumExport, "photo-png", &album_export);
    if (!album_export.thread)
        ReportAlbumExport(WriteAlbumExport(&album_export));
#else
    if (MikuPan_ScreenshotWritePng(path, g_photo_preview_rgba,
                                   g_photo_preview_w, g_photo_preview_h))
    {
        info_log("Album photo exported: %s (%dx%d)", path,
                 g_photo_preview_w, g_photo_preview_h);
    }
    else
    {
        info_log("Album photo export: failed to write %s", path);
    }
#endif
}

void MikuPan_QueueResolvedPhotoPreview(void)
{
    // A raw fallback writes only to the album work area. A previous
    // photo can still own the renderer texture at this point.
    if (MikuPan_UsePhotoFrameOverlay() && !g_photo_preview_drawn_this_game_frame)
    {
        MikuPan_SetPhotoPreviewOverlayActiveForFrame(
            PHOTO_CAPTURE_X, PHOTO_CAPTURE_Y,
            PHOTO_CAPTURE_W, PHOTO_CAPTURE_H,
            0x80);
        MikuPan_QueuePhotoPreviewTexture(
            PHOTO_CAPTURE_X, PHOTO_CAPTURE_Y,
            PHOTO_CAPTURE_W, PHOTO_CAPTURE_H,
            0x80);
        MikuPan_ActivateResolvedPhotoNegative();
    }
}

void MikuPan_ActivatePhotoPreviewWithAlpha(u_char alpha)
{
    if (g_photo_capture_valid)
    {
        if (hint_3d != 0 && g_photo_hint3d_base_valid)
        {
            MikuPan_SetPhotoBasePreviewOverlayActiveForFrame(
                PHOTO_CAPTURE_X, PHOTO_CAPTURE_Y,
                PHOTO_CAPTURE_W, PHOTO_CAPTURE_H,
                0x80);
        }

        MikuPan_SetPhotoPreviewOverlayActiveForFrame(
            PHOTO_CAPTURE_X, PHOTO_CAPTURE_Y,
            PHOTO_CAPTURE_W, PHOTO_CAPTURE_H,
            alpha);
    }
}

static void MikuPan_ActivateResolvedPhotoPreview(void)
{
    MikuPan_ActivatePhotoPreviewWithAlpha(0x80);
}

static void MikuPan_ActivateResolvedPhotoNegative(void)
{
    if (g_photo_capture_valid)
    {
        MikuPan_SetPhotoNegativeOverlayActiveForFrame(
            PHOTO_NEGATIVE_PROTECT_X, PHOTO_NEGATIVE_PROTECT_Y,
            PHOTO_NEGATIVE_PROTECT_W, PHOTO_NEGATIVE_PROTECT_H,
            1.0f);
    }
}

void MikuPan_ActivatePhotoFramePreview(void)
{
    if (hint_3d != 0 && g_photo_hint3d_base_valid)
    {
        MikuPan_ActivatePhotoPreviewWithAlpha(0);
    }
    else
    {
        MikuPan_ActivateResolvedPhotoPreview();
    }
}

void MikuPan_ActivatePhotoFrameOverlays(void)
{
#ifdef MIKUPAN_USE_GXM_BACKEND
    // ReqSavePicture sets this flag once after pending hint loads. Hidden
    // furniture clears the first capture and comes back here with its replacement.
    if (photo_wrk.mode == PHOTO_MODE_MAKE_DISP && pic_save_flag == 1 && g_photo_capture_valid)
        g_photo_compression_due = true;
    if (g_photo_compression_due && FinishPhotoReadback(false))
    {
        g_photo_compression_due = false;
        MikuPan_PreparePhotoCompression(g_photo_capture_555, sizeof(g_photo_capture_555));
    }
#endif
    // The hidden-furniture reveal also needs the visible base.
    // If either upload failed, keep the game's original GS sprites.
    if (!g_photo_capture_valid ||
        !MikuPan_HasPhotoPreviewTexture(g_photo_preview_w, g_photo_preview_h) ||
        (hint_3d && !g_photo_hint3d_base_valid))
    {
        MikuPan_ClearPhotoFrameOverlay();
        return;
    }
    g_photo_preview_drawn_this_game_frame = 0;
    g_photo_frame_overlay_active = 1;

    MikuPan_ActivatePhotoFramePreview();
    MikuPan_ActivateResolvedPhotoNegative();
}

void MikuPan_ClearPhotoFrameOverlay(void)
{
    g_photo_frame_overlay_active = 0;
    g_photo_preview_drawn_this_game_frame = 0;
    MikuPan_ClearPhotoPreviewOverlay();
    MikuPan_ClearPhotoBasePreviewOverlay();
    MikuPan_ClearPhotoNegativeOverlay();
}

void MikuPan_ResetPhotoFrameOverlay(void)
{
    MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(0);
    DiscardPhotoCapture();
    MikuPan_ClearResolvedPhotoHint3DBase();
    MikuPan_ClearPhotoFrameOverlay();
}

void MikuPan_RenderPhotoPreviewInFrame(void)
{
    if (g_photo_preview_drawn_this_game_frame)
    {
        return;
    }

    DrawAll2D();

    if (MikuPan_RenderPhotoPreviewOverlayForFrame())
    {
        g_photo_preview_drawn_this_game_frame = 1;
    }
}

void MikuPan_RenderPhotoNegativeInFrame(void)
{
    DrawAll2D();
    MikuPan_RenderPhotoNegativePreviewOverlayForFrame();
}

int MikuPan_RenderPhotoFrameFade(u_char alpha)
{
    return MikuPan_RenderPhotoReviewFade(PHOTO_CAPTURE_X, PHOTO_CAPTURE_Y,
                                         PHOTO_CAPTURE_W, PHOTO_CAPTURE_H, alpha);
}

int MikuPan_UsePhotoFrameOverlay(void)
{
    return g_photo_capture_valid != 0 && g_photo_frame_overlay_active != 0;
}

void MikuPan_ActivatePhotoNegativeFromSetNegaFilter(int type, float y12,
                                                    float y22)
{
    float coverage;

    if (type == 3)
    {
        MikuPan_SetPhotoNegativeOverlayActiveForFrame(
            PHOTO_NEGATIVE_PROTECT_X, PHOTO_NEGATIVE_PROTECT_Y,
            PHOTO_NEGATIVE_PROTECT_W, PHOTO_NEGATIVE_PROTECT_H,
            1.0f);
        return;
    }

    if (type != 1 && type != 2 && type != 4 && type != 5)
    {
        MikuPan_ClearPhotoNegativeOverlay();
        return;
    }

    if (y12 < 0.0f)
    {
        y12 = -y12;
    }

    if (y22 < 0.0f)
    {
        y22 = -y22;
    }

    coverage = y12 > y22 ? y12 : y22;
    coverage /= 128.0f;

    if (coverage <= 0.0f)
    {
        MikuPan_ClearPhotoNegativeOverlay();
        return;
    }

    if (coverage > 1.0f)
    {
        coverage = 1.0f;
    }

    MikuPan_SetPhotoNegativeOverlayActiveForFrame(
        PHOTO_NEGATIVE_PROTECT_X, PHOTO_NEGATIVE_PROTECT_Y,
        PHOTO_NEGATIVE_PROTECT_W, PHOTO_NEGATIVE_PROTECT_H,
        coverage);
}

MIKUPAN_NAMESPACE_END
