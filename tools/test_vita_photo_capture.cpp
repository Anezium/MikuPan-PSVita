// Exercise production capture, upload and overlay selection without a GPU.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <fstream>
#include <filesystem>
#include <string>
#include <thread>

#include "enums.h"
#include "ingame/photo/pht_make.h"
#include "main/glob.h"
#include "mikupan/gameplay/mikupan_photo_capture.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/mikupan_config.h"
#include "mikupan/mikupan_memory.h"
#include "mikupan/mikupan_screenshot.h"
#include "mikupan/mikupan_utils.h"
#include "mikupan/rendering/mikupan_renderer_internal.h"

PHOTO_WRK photo_wrk;
int pic_save_flag, hint_3d;
MikuPan_Config mikupan_configuration;
static const auto mainThread = std::this_thread::get_id();
static int exported, failed;
static const char *destination;
static unsigned epoch;
static bool suspended, suspendDuringWait;
extern "C" unsigned MikuPan_PowerGetResumeEpoch() { return epoch; }
extern "C" int MikuPan_PowerIsSuspended()
{
    assert(std::this_thread::get_id() == mainThread);
    if (suspendDuringWait)
    {
        suspendDuringWait = false;
        suspended = true;
        return 0;
    }
    return suspended;
}

int MikuPan_ResolveUserPath(const char *name, char *out, size_t cap)
{
    assert(std::this_thread::get_id() == mainThread);
    assert(std::string(name).starts_with("mikupan_album_photo_07_"));
    return std::snprintf(out, cap, "%s", destination) < (int)cap;
}

void info_log(const char *message, ...)
{
    assert(std::this_thread::get_id() == mainThread);
    if (std::strstr(message, "Album photo exported")) ++exported;
    if (std::strstr(message, "failed to write")) ++failed;
}

alignas(16) static unsigned char event[16 + PHOTO_CAPTURE_W * PHOTO_CAPTURE_H];
enum class Source { Deferred, Immediate, Missing };
static Source source;
static int pixel, reads, prepared, raw;
static bool loseToken, noTexture, suppressed;

int64_t MikuPan_GetHostAddress(int addr)
{
    assert(addr == EVENT_ADDRESS);
    return (int64_t)event;
}

void MikuPan_PreparePhotoCompression(const u_short *, unsigned bytes)
{
    assert(bytes == sizeof(event) - 16);
    ++prepared;
}

void TakePhotoFromScreen() { ++raw; }
void MikuPan_ClearSceneFeedbackFrameHistory() {}
void MikuPan_SuppressNextSceneFeedbackFrameCapture() {}
void MikuPan_SetPhotoCaptureScreenCopyEffectsSuppressed(int v) { suppressed = v; }
void MikuPan_CapturePhotoFramebuffer() {}
unsigned MikuPan_GetPhotoFramebufferTextureId() { return 2; }
int MikuPan_GetPhotoFramebufferWidth() { return PHOTO_CAPTURE_W; }
int MikuPan_GetPhotoFramebufferHeight() { return PHOTO_CAPTURE_H; }
int MikuPan_GetWindowWidth() { return PHOTO_CAPTURE_W; }
int MikuPan_GetWindowHeight() { return PHOTO_CAPTURE_H; }
int MikuPan_ReadPhotoCaptureRectRGBA8TopLeft(int, int, int, int, int, int, u_char *) { return 0; }
int MikuPan_ReadPhotoFramebufferRGBA8TopLeft(int, int, u_char *) { return 0; }
void MikuPan_GetPS2Viewport(int, int, float *, float *, float *, float *, float *) { assert(false); }
int MikuPan_ClampInt(int, int, int) { assert(false); return 0; }
void MikuPan_GPUReleaseTexture(unsigned) { assert(false); }
void MikuPan_GPUUploadTextureRGBA8(unsigned id, int, int, const void *, int) { assert(id > 2); }

unsigned MikuPan_GPUCreateTextureRGBA8(int, int, const void *, int, int, int)
{
    static unsigned id = 2;
    return noTexture ? 0 : ++id;
}

int MikuPan_ReadCurrentSceneCaptureRectRGBA8TopLeft(
    int, int, int, int, int w, int h, unsigned char *out, unsigned *token)
{
    *token = 0;
    if (source == Source::Missing) return 0;
    if (source == Source::Immediate)
        std::memset(out, pixel, w * h * 4);
    else
    {
        MikuPan_ReferencePhotoPreview(1, w, h);
        *token = 1;
    }
    return 1;
}

int MikuPan_VitaGpuReadPhoto(unsigned token, int w, int h, unsigned char *out, int wait)
{
    assert(token == 1);
    ++reads;
    if (loseToken) return -1;
    if (!wait) return 0;
    std::memset(out, pixel, w * h * 4);
    return 1;
}

static void reset()
{
    MikuPan_ResetPhotoFrameOverlay();
    const auto *state = MikuPan_GetPhotoDebugInfo();
    assert(!state->queued && !state->effect_overlay_active && !state->negative_overlay_active);
    assert(!suppressed && !MikuPan_UsePhotoFrameOverlay() && !MikuPan_HasPhotoCapture());
    pic_save_flag = 1;
    hint_3d = raw = prepared = reads = 0;
    source = Source::Deferred;
    noTexture = loseToken = false;
    photo_wrk.mode = PHOTO_MODE_MAKE_DISP;
    pixel = 40;
}

static void commit(bool overlay)
{
    photo_wrk.mode = PHOTO_MODE_CAP;
    pic_save_flag = 0;
    MikuPan_TakePhotoFromResolvedScreen();
    MikuPan_ActivatePhotoFrameOverlays();
    // Simulate a frame in which the preview was not already drawn.
    MikuPan_QueueResolvedPhotoPreview();
    const auto *state = MikuPan_GetPhotoDebugInfo();
    assert(bool(state->queued) == overlay);
    assert(bool(state->effect_overlay_active) == overlay);
    assert(bool(state->negative_overlay_active) == overlay);
    if (!raw)
    {
        assert(*(unsigned *)event == 0x18000);
        for (size_t j = 16; j < sizeof(event); j += 2)
            assert(*(u_short *)(event + j) == (0x8000 | (pixel >> 3) * 0x421));
    }
}

// The launcher runs in a private temporary directory. Reuse the same
// timestamp deliberately and leave a stale temporary file next to it.
static void checkExports()
{
    auto content = [](const char *name) {
        std::ifstream stream(name, std::ios::binary);
        assert(stream);
        return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    destination = "shot.png";
    std::ofstream(destination) << "previous";
    std::ofstream("shot-01.png.part") << "interrupted";
    mikupan_configuration.album_photo_png_export_enabled = 0;
    MikuPan_ExportAlbumPhotoPng(7);
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_FINISH);
    assert(!exported && !failed);
    mikupan_configuration.album_photo_png_export_enabled = 1;
    for (int i = 0; i < 16; ++i)
    {
        reset();
        pixel = 25 + i;
        source = i % 2 ? Source::Immediate : Source::Deferred;
        assert(MikuPan_CapturePhotoForLater());
        MikuPan_ExportAlbumPhotoPng(7);
        MikuPan_ServiceAlbumExport(ALBUM_EXPORT_POLL);
    }
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_FINISH);
    assert(exported == 16 && !failed);
    assert(content(destination) == "previous");
    assert(content("shot-01.png.part") == "interrupted");
    for (int i = 0; i < 16; ++i)
    {
        static unsigned char pixels[PHOTO_CAPTURE_W * PHOTO_CAPTURE_H * 4];
        std::memset(pixels, 25 + i, sizeof(pixels));
        assert(MikuPan_ScreenshotWritePng("expected.png", pixels, PHOTO_CAPTURE_W, PHOTO_CAPTURE_H));
        char path[40];
        std::snprintf(path, sizeof(path), "shot-%02d.png", i + 2);
        assert(content(path) == content("expected.png"));
        assert(!std::ifstream(std::string(path) + ".part"));
    }
    destination = "absent/shot.png";
    MikuPan_ExportAlbumPhotoPng(7);
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_FINISH);
    assert(exported == 16 && failed == 1);
    // Lose the card while the background event is draining the job.
    // Make it available again and require exactly one successful retry.
    MikuPan_ExportAlbumPhotoPng(7);
    suspendDuringWait = true;
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_BACKGROUND);
    assert(suspended && exported == 16 && failed == 1);
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_POLL);
    assert(std::filesystem::create_directory("absent"));
    ++epoch;
    suspended = false;
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_POLL);
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_FINISH);
    assert(exported == 17 && failed == 1 && content(destination) == content("expected.png"));
}

int main()
{
    // Both cancellation and save leave a renderer texture available.
    for (bool cancel : {true, false})
    {
        reset();
        MikuPan_StagePhotoCaptureForSave();
        MikuPan_ActivatePhotoFrameOverlays();
        assert(MikuPan_UsePhotoFrameOverlay() && reads == 1 && !prepared);
        if (!cancel) commit(true);

        reset();
        assert(MikuPan_HasPhotoPreviewTexture(PHOTO_CAPTURE_W, PHOTO_CAPTURE_H));
        source = Source::Missing;
        MikuPan_StagePhotoCaptureForSave();
        commit(false);
        assert(raw == 1);
    }

    // A replacement may invalidate a deferred read during review or at commit.
    for (bool poll : {true, false})
    {
        reset();
        MikuPan_StagePhotoCaptureForSave();
        MikuPan_ActivatePhotoFrameOverlays();
        loseToken = true;
        source = Source::Missing;
        if (poll) MikuPan_ActivatePhotoFrameOverlays();
        commit(false);
        assert(raw == 1 && reads == 2);
    }

    // A hidden-furniture reveal cannot start with a transparent second image alone.
    reset();
    MikuPan_StagePhotoCaptureForSave();
    hint_3d = 1;
    noTexture = true;
    MikuPan_OnHiddenFurniturePhotoStart();
    assert(suppressed && !MikuPan_HasPhotoCapture());
    pixel = 120;
    noTexture = false;
    assert(MikuPan_CapturePhotoForLater());
    MikuPan_ActivatePhotoFrameOverlays();
    assert(!MikuPan_UsePhotoFrameOverlay() && !suppressed);

    // No texture on the first attempt. Saving and compression remain independent.
    for (bool retry : {false, true})
    {
        reset();
        noTexture = true;
        source = Source::Immediate;
        MikuPan_StagePhotoCaptureForSave();
        MikuPan_ActivatePhotoFrameOverlays();
        assert(!MikuPan_UsePhotoFrameOverlay() && prepared == 1);
        noTexture = !retry;
        commit(retry);
        assert(!raw && prepared == 1);
    }
    // A subsequent successful reveal must save the second scene.
    reset();
    MikuPan_StagePhotoCaptureForSave();
    hint_3d = 1;
    MikuPan_OnHiddenFurniturePhotoStart();
    pixel = 120;
    assert(MikuPan_CapturePhotoForLater());
    MikuPan_ActivatePhotoFrameOverlays();
    assert(MikuPan_UsePhotoFrameOverlay());
    commit(true);
    assert(!raw);
    checkExports();
    std::puts("Photo capture, 16 PNG exports and retry after simulated suspend passed");
}
