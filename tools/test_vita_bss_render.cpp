// Host draw sink for the desktop and Vita renderer code in test_vita_bss_render.py.
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "ee/eestruct.h"
#include "graphics/graph2d/sprt.h"
#include "mikupan/mikupan_basictypes.h"
#include "mikupan/mikupan_utils.h"

// Use the host SDK typedefs above (glibc already defines u_long).
#ifdef TEST_VITA
#define __vita__ 1
#endif
using Uint64 = uint64_t;
Uint64 SDL_GetPerformanceCounter() { static Uint64 ticks; return ++ticks; }
Uint64 SDL_GetPerformanceFrequency() { return 1000; }
#include "mikupan/rendering/mikupan_profiler.h"
#include "mikupan/rendering/mikupan_shader.h"

struct Batch {
    unsigned texture;
    bool depth;
    int sprites;
    bool operator==(const Batch &) const = default;
};
static std::vector<Batch> draws;
static unsigned texture;
static bool depth, hidden;
static const void *upload;
static GLsizeiptr bytes;
static int arrays, elements, invalidations;
static unsigned short indices[3];

void MikuPan_GPUDrawElements(GLenum mode, GLsizei count, GLenum type, const void *data) {
    assert(mode == GL_TRIANGLES && count == 3 && type == GL_UNSIGNED_SHORT && data == indices);
    ++elements;
}
void MikuPan_GPUDrawArrays(GLenum mode, GLint first, GLsizei count) {
    ++arrays;
    if (!upload) {
        assert(mode == GL_LINES && first == 7 && count == 2);
        return;
    }
    assert(mode == GL_TRIANGLES && !first && count > 0 && count % 6 == 0);
    assert(bytes == GLsizeiptr(count * 12 * sizeof(float)));
    if (!hidden) {
        draws.push_back({texture, depth, count / 6});
        assert(std::fwrite(upload, 1, bytes, stdout) == size_t(bytes));
    }
    upload = nullptr;
}
void MikuPan_StreamUploadFull(GLenum target, GLuint buffer, GLsizeiptr size, const void *data) {
    assert(!upload && target == GL_ARRAY_BUFFER && buffer == 11 && data);
    upload = data;
    bytes = size;
}
void MikuPan_GPUWaitIdle() {}
int MikuPan_TexSlots_GetTexturesCreated() { return 8; }
int MikuPan_TexSlots_GetMisses() { return 3; }
unsigned shader_list[MAX_SHADER_PROGRAMS] = {23};
unsigned MikuPan_GetCurrentShaderProgram() { return 23; }
const char *MikuPan_GetShaderName(int) { return "SPRITE"; }
unsigned MikuPan_GetBoundVAO() { return 17; }
unsigned MikuPan_GetBoundTexture2D() { return texture; }
unsigned MikuPan_SetCurrentShaderProgram(int id) { assert(id == SPRITE_SHADER); return 23; }
MikuPan_PipelineInfo *MikuPan_GetPipelineInfo(int layout) {
    static MikuPan_BufferObjectInfo buffer{11};
    static MikuPan_PipelineInfo pipeline{17, 0, 1, &buffer};
    assert(layout == UV4_COLOUR4_POSITION4);
    return &pipeline;
}
void MikuPan_BindVAO(unsigned vao) { assert(vao == 17); }
void MikuPan_SetRenderState2DDepth() { depth = true; }
void MikuPan_SetRenderState2D() { depth = false; }
void MikuPan_ActiveTextureCached(unsigned slot) { assert(slot == GL_TEXTURE0); }
void MikuPan_BindTexture2DCached(unsigned id) { texture = id; }
void MikuPan_GetFrameRenderResolution(float *w, float *h) { *w = 960; *h = 544; }
int MikuPan_IsWireframeRendering() { return 0; }
int MikuPan_ScreenCopyTrackBegin() { return 0; }
void MikuPan_ScreenCopyTrackEnd(int, const float *, int, int, int) {}
void MikuPan_ScreenCopyPhaseInvalidate() { ++invalidations; }
void info_log(const char *, ...) { std::abort(); }

static MikuPan_TextureInfo eu{256, 256, 41}, jp{512, 512, 53};
static MikuPan_TextureInfo *font;
MikuPan_TextureInfo *MikuPan_GetCurrentFontTexture() { return font; }
enum MikuPan_GPUBlendMode { MIKUPAN_GPU_BLEND_NORMAL };
void MikuPan_RenderSprite2DInternal(sceGsTex0 *, float *, int, int, unsigned, int,
                                    MikuPan_GPUBlendMode, int) { std::abort(); }
void MikuPan_RenderUntexturedSpriteDepthState(float *, int, int, unsigned) { std::abort(); }
void MikuPan_RenderUntexturedSprite(float *) { std::abort(); }
void MikuPan_Flush2DMessageQueue();
void MikuPan_FlushTexturedSpriteBatch();
#include "render.inc"

static void check_capture() {
    MikuPan_PerfDiagSetEnabled(1);
    MikuPan_PerfDiagSetLogEnabled(0);
    MikuPan_PerfBeginFrame();
    MikuPan_DrawCapEnable(1);
    MikuPan_DrawCapSetIsolate(1);
    MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_UI, 4, 5);
    MikuPan_DrawSourcePush(MIKUPAN_DRAW_SOURCE_SPRITE, 6, 7);
    MikuPan_TimedDrawArrays(GL_LINES, 7, 2);
    MikuPan_TimedDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, indices);
    MikuPan_PerfDrawCall();
    MikuPan_PerfStateChange();
    MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_SKIN_PALETTE);
    MikuPan_PerfRecordGpuUpload(11, 123, 1, 0);
    MikuPan_PerfRecordSkinPath(3, MIKUPAN_PERF_SKIN_GPU, 1, 99);
    MikuPan_DrawCapBeginFrame();
    MikuPan_DrawSourceState source;
    MikuPan_DrawSourceGetCurrent(&source);
    assert(source.kind == MIKUPAN_DRAW_SOURCE_UNKNOWN);
    assert(!MikuPan_DrawCapLastEntryAt(-1) && !MikuPan_DrawCapLastEntryAt(2048));
#ifdef __vita__
    assert(arrays == 1 && elements == 1);
    assert(!MikuPan_DrawCapEnabled() && MikuPan_DrawCapGetIsolate() == -1);
    assert(!MikuPan_DrawCapLastCount() && !MikuPan_DrawCapLastEntryAt(0));
#else
    assert(!arrays && elements == 1 && MikuPan_DrawCapEnabled());
    assert(MikuPan_DrawCapGetIsolate() == 1 && MikuPan_DrawCapLastCount() == 2);
    const auto *a = MikuPan_DrawCapLastEntryAt(0), *b = MikuPan_DrawCapLastEntryAt(1);
    assert(a && a->skipped && a->first == 7 && !a->is_elements);
    assert(b && !b->skipped && b->is_elements && b->count == 3);
    assert(b->source_kind == MIKUPAN_DRAW_SOURCE_SPRITE && b->source_parent_detail0 == 4);
    assert(!MikuPan_DrawCapLastEntryAt(2));
#endif
    MikuPan_DrawCapEnable(0);
    assert(!MikuPan_DrawCapEnabled() && MikuPan_DrawCapGetIsolate() == -1);
    assert(MikuPan_PerfGetDrawCallsCurrent() == 1 && g_perf_diag.gpu_uploads == 1);
    MikuPan_PerfResetFrame();
#ifdef __vita__
    assert(MikuPan_PerfGetSectionMs(PERF_SECT_DRAW_SUBMIT) == 0);
#else
    assert(MikuPan_PerfGetSectionMs(PERF_SECT_DRAW_SUBMIT) > 0);
#endif
    MikuPan_PerfDiagSnapshot last;
    MikuPan_PerfDiagGetLastSnapshot(&last);
    assert(last.draw_calls == 1 && last.state_changes == 1 && !last.frame);
    assert(last.tex_created == 8 && last.tex_misses == 3 && last.gpu_uploads == 1);
    assert(last.upload_bytes[MIKUPAN_PERF_UPLOAD_SKIN_PALETTE] == 123);
    assert(last.skin_vtype_path_vertices[MIKUPAN_PERF_SKIN_GPU][3] == 99);
    assert(g_perf_diag.frame == 1 && !g_perf_diag.gpu_uploads);
    MikuPan_PerfDiagSetEnabled(0);
    for (unsigned frame = 1; frame <= 3; ++frame) {
        MikuPan_PerfDrawCall();
        MikuPan_PerfResetFrame();
        MikuPan_PerfDiagGetLastSnapshot(&last);
        assert(last.frame == frame && last.draw_calls == 1 && !last.gpu_uploads);
        assert(!last.skin_vtype_path_vertices[MIKUPAN_PERF_SKIN_GPU][3]);
    }
}

static void sprite(int i, MikuPan_TextureInfo &atlas) {
    MikuPan_RenderSprite({float(i % 128), 7, 12, 14}, {float(i % 600), float(i / 600), 12, 14},
                         i % 127, 31, 56, 128, &atlas);
}
static void glyph(int i, MikuPan_TextureInfo &atlas) {
    font = &atlas;
    DISP_SPRT s{};
    s.u = (i % 16) * 16;
    s.v = (i / 16 % 16) * 16;
    s.w = s.h = 16;
    s.x = i % 512;
    s.y = i / 512;
    s.z = 0x10000 + i * 32;
    s.r = s.g = s.b = 128;
    s.alpha = i % 127;
    MikuPan_Render2DMessage(&s, 1.0f);
}

static void check_batches(std::initializer_list<Batch> runs) {
    std::vector<Batch> expected;
    for (auto run : runs) {
        for (int left = run.sprites; left > 0; left -= TEXTURED_SPRITE_BATCH_MAX)
            expected.push_back({run.texture, run.depth, std::min(left, TEXTURED_SPRITE_BATCH_MAX)});
    }
    assert(draws == expected && !upload);
    assert(arrays == int(draws.size()) && MikuPan_PerfGetDrawCallsCurrent() == arrays);
    MikuPan_PerfResetFrame();
    draws.clear();
    arrays = 0;
}

static void check_sprites(int n, int expected_draws) {
    for (int i = 0; i < n; ++i) sprite(i, eu);
    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_FlushTexturedSpriteBatch();
    assert(arrays == expected_draws);
    check_batches({{eu.id, false, n}});

    // Both font pointers must survive deferral, including a change at a full batch.
    for (int i = 0; i < n; ++i) glyph(i, eu);
    for (int i = 0; i < n; ++i) glyph(i, jp);
    assert(!arrays);
    MikuPan_Flush2DMessageQueue();
    check_batches({{eu.id, true, n}, {jp.id, true, n}});

    MikuPan_BeginLate2DOverlayQueue();
    sprite(17, jp);
    MikuPan_BeginLate2DOverlayQueue();
    for (int i = 0; i < n; ++i) glyph(i, jp);
    MikuPan_EndLate2DOverlayQueue();
    sprite(19, jp);
    sprite(20, eu);
    MikuPan_EndLate2DOverlayQueue();
    assert(!arrays);
    MikuPan_FlushLate2DOverlayQueue();
    check_batches({{jp.id, false, 1}, {jp.id, true, n}, {jp.id, false, 1}, {eu.id, false, 1}});

#ifdef __vita__
    // A skipped tick can fill the CPU buffer before its pending queues are dropped.
    hidden = true;
    for (int i = 0; i < n; ++i) sprite(i, eu);
    glyph(1, eu);
    MikuPan_BeginLate2DOverlayQueue();
    glyph(2, jp);
    MikuPan_DiscardSpriteQueues();
    assert(invalidations == 1 && draws.empty() && !upload);
    assert(arrays == (n - 1) / TEXTURED_SPRITE_BATCH_MAX);
    assert(MikuPan_PerfGetDrawCallsCurrent() == arrays);
    hidden = false;
    arrays = 0;
    MikuPan_PerfResetFrame();
    MikuPan_Flush2DMessageQueue();
    MikuPan_FlushLate2DOverlayQueue();
#endif
    sprite(37, jp);
    MikuPan_FlushTexturedSpriteBatch();
    check_batches({{jp.id, false, 1}});
}

int main(int argc, char **argv) {
    if (argc == 2 && !std::strcmp(argv[1], "drawcap")) check_capture();
    else {
        assert(argc == 3);
        check_sprites(std::atoi(argv[1]), std::atoi(argv[2]));
    }
}
