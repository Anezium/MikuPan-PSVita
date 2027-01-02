// Run via test_vita_photo_fade.py. This compiles the production decision code
// and real tiled readback. The GPU driver and rendering are simulated.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include "gxm_swizzle.h"

namespace {
constexpr int W = 640, H = 224, Pitch = 1024;
constexpr unsigned Scene = 1, Preview = 2, Fade = 3, kMaxTextures = 8;
constexpr unsigned kMaxVaos = 2, kMaxBuffers = 2;
constexpr uint32_t Early = 0xff918172, Now = 0xff090507, Untouched = 0xa5a5a5a5;
enum { GL_TRIANGLE_STRIP, MIKUPAN_GPU_TARGET_SCREEN_COPY,
       GL_TRIANGLES, GL_LINE_STRIP, SCE_GXM_PRIMITIVE_LINES, SCE_GXM_INDEX_FORMAT_U16,
       SCE_GXM_INDEX_FORMAT_U32, SCE_GXM_COLOR_MASK_ALL, MIKUPAN_GPU_BLEND_NORMAL,
       MIKUPAN_GPU_TARGET_SCENE, SPRITE_SHADER, UV4_COLOUR4_POSITION4, COLOUR4_POSITION4 };
enum GxmFsId { FS_SPRITE_FAST, FS_SPRITE, FS_SPRITE_CUTOUT, FS_COUNT };
using GxmVsId = int;
struct SceGxmNotification { volatile unsigned *address; uint32_t value; };
struct VaoEntry { int pipeline_type; unsigned buffers[1]; bool used = true; };
struct Texture {
    bool used = true, is_tiled = true, is_r8 = false, is_depth = false;
    int width = Pitch, height = 256, stride_px = Pitch;
    unsigned write_serial = 1;
    void *data = nullptr;
};
Texture g_textures[kMaxTextures];
VaoEntry g_vaos[2];
struct { size_t size; bool used = true; } g_buffers[2];
struct { unsigned draw_arrays_calls, read_rgba8_calls, total_vertices; } g_stats;
struct { unsigned readbacks; } g_perf;
struct {
    int depth_test, depth_write, cull_mode, fill_line, color_mask, blend_enabled, blend_mode_low;
    float fixed_alpha = -1.f;
} g_state;
struct { int uFlags2[4]; } g_uniforms;
unsigned g_target_color_id, g_scene_color_id, g_bound_tex[1], g_bound_vao;
int g_in_scene, g_skip_draw, g_target, g_shader_override, g_current_shader;
int g_pending_clear_color, g_pending_clear_depth, g_scissor_enabled, g_sampler_nearest_override;
int g_logical_scene_w, g_logical_scene_h, g_scene_w, g_scene_h, g_viewport[4];
uint16_t indices[6] = {0, 1, 2, 3, 4, 5}, *g_seq_indices;
void *g_buffer_data[2];
float vertices[72], uploaded[72];
uint32_t image[Pitch * 256], work[W * H];
volatile unsigned completed;
int early_blits, current_blits, waits, draw_error, fail_blit, fail_read, fail_prepare;
GxmFsId shader;
namespace dq { bool g_armed; }
int g_ctx = 1;
bool fail_end;
int FlushRenderPassWithTrace(void *, const SceGxmNotification *photo = nullptr) {
    assert(!photo || !dq::g_armed);
    g_in_scene = 0;
    if (fail_end) return -1;
    if (photo) *photo->address = photo->value;
    return 0;
}
void *AllocRing(size_t, unsigned) { return nullptr; }
unsigned PrimFromGL(unsigned mode) { return mode; }
bool PrepareDrawCommon(GxmVsId *vs, GxmFsId *fs, VaoEntry **vao, const float *, bool band) {
    assert(!band);
    *vs = 0;
    *fs = shader;
    *vao = &g_vaos[g_bound_vao];
    ++g_textures[g_target == MIKUPAN_GPU_TARGET_SCREEN_COPY ? Preview : Scene].write_serial;
    return !fail_prepare;
}
int DrawGxm(unsigned, unsigned, const void *, unsigned, GxmVsId) { return draw_error; }
int BlitRegion(unsigned src, int, int, int, int, unsigned dst, int, int,
               const SceGxmNotification *notification) {
    assert(src == Scene && dst == Fade);
    if (fail_blit)
        return 0;
    g_in_scene = 0;
    if (notification) {
        ++early_blits;
        assert(notification->address == &completed && notification->value);
    } else {
        ++current_blits;
    }
    ++g_textures[dst].write_serial;
    std::fill_n(image, Pitch * 256, notification ? Early : Now);
    return 1;
}
int MikuPan_GPUReadTextureRGBA8(unsigned dst, int width, int height, unsigned char *out) {
    ++waits;
    assert(dst == Fade && width <= W && height <= H);
    if (fail_read)
        return 0;
    GxmReadTiledRgba8(reinterpret_cast<const uint8_t *>(image), Pitch, width, height, out, width);
    return 1;
}

using MikuPan_GPUBlendMode = int;
enum { PHOTO_OFF, PHOTO_BASE, PHOTO_DRAW_BASE, PHOTO_BLUR, PHOTO_DRAW_BLUR,
       PHOTO_CONTRAST, PHOTO_DRAW_CONTRAST, HEAT_HAZE_SHADER, UNTEXTURED_COLOURED_SPRITE_SHADER,
       MIKUPAN_GPU_BLEND_ADDITIVE, MIKUPAN_GPU_BLEND_FIXED_ALPHA, MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD };
struct { int valid; } g_screen_copy_reuse;
struct { int valid, aura_bridge_valid, aura_bridge_serial; float aura_bridge_alpha_scale; } g_screen_copy_phase;
bool restored;
void MikuPan_RestoreParticleTriangleState() { restored = true; }
bool g_review_rectangle_pending;
unsigned g_black_copy_texture, g_black_copy_serial, g_review_scene_serial, g_review_step;
unsigned MikuPan_VitaGpuFreshBlackSceneSerial() { return g_textures[Scene].write_serial; }
unsigned MikuPan_GPUGetBoundTexture0() { return g_bound_tex[0]; }
int MikuPan_GetShaderOverride() { return g_shader_override; }
int MikuPan_GPUGetCurrentShader() { return g_current_shader; }
unsigned MikuPan_VitaGpuTextureWriteSerial(unsigned texture) { return g_textures[texture].write_serial; }

static void FlushFinder() {}
static bool DrawSparseHud(const VaoEntry &, GxmVsId) { assert(false); return false; }
#include "photo_fade.inc"

void reset() {
    fail_end = dq::g_armed = false;
    g_preview_readback = {};
    g_fade_readback = {};
    g_composition_serial = 0;
    g_photo_notif_addr = &completed;
    g_photo_notif_serial = 0;
    completed = 0;
    early_blits = current_blits = waits = draw_error = fail_blit = fail_read = fail_prepare = 0;
    for (auto &t : g_textures)
        t = {};
    g_textures[Fade].data = image;
    g_target = MIKUPAN_GPU_TARGET_SCENE;
    g_scene_color_id = g_target_color_id = Scene;
    g_current_shader = SPRITE_SHADER;
    g_shader_override = -1;
    g_bound_tex[0] = Preview;
    g_in_scene = 1;
    g_skip_draw = g_pending_clear_color = g_pending_clear_depth = 0;
    g_scissor_enabled = g_sampler_nearest_override = 0;
    g_viewport[0] = g_viewport[1] = 0;
    g_viewport[2] = g_logical_scene_w = 791;
    g_viewport[3] = g_logical_scene_h = 448;
    g_scene_w = 672;
    g_scene_h = 384;
    g_state = {0, 0, 0, 0, SCE_GXM_COLOR_MASK_ALL, 1, MIKUPAN_GPU_BLEND_NORMAL};
    g_bound_vao = 1;
    g_vaos[1] = {UV4_COLOUR4_POSITION4, {1}};
    g_seq_indices = indices;
    for (int i = 0; i < 72; ++i)
        vertices[i] = uploaded[i] = float(i) / 128.f;
    g_buffers[1].size = sizeof(uploaded);
    g_buffers[1].used = true;
    g_buffer_data[1] = uploaded;
    shader = FS_SPRITE_FAST;
    std::fill_n(work, W * H, Untouched);
}
void capture_submission() {
    // A previous image may still exist after a failed draw. A successful
    // synchronous capture is different from a failed deferred capture.
    for (int path = 0; path < 4; ++path) {
        for (int fault = 0; fault <= 6; ++fault) {
            reset();
            g_target = MIKUPAN_GPU_TARGET_SCREEN_COPY;
            g_target_color_id = Preview;
            g_textures[Preview].data = image;
            g_bound_tex[0] = Scene;
            g_buffers[1].size = sizeof(float[4][12]);
            if (path == 1) g_photo_notif_addr = nullptr;
            dq::g_armed = path == 2;
            if (fault == 1) fail_prepare = 1;
            if (fault == 2) draw_error = 1;
            if (fault == 3) fail_end = true;
            if (fault == 4) uploaded[47] += 1.f;
            if (fault == 5) g_bound_tex[0] = Fade;
            if (fault == 6) g_skip_draw = 1;
            unsigned token = 0;
            const int ok = MikuPan_VitaGpuSubmitPhoto(
                Scene, Preview, vertices, path == 3 ? nullptr : &token);
            assert(ok == (fault == 0));
            assert(bool(token) == (ok && path == 0));
            assert(g_preview_readback.completion == token);
            if (!token) continue;
            auto *out = reinterpret_cast<unsigned char *>(work);
            assert(MikuPan_VitaGpuReadPhoto(token, 384, 256, out, 0) == 1);
            ++g_textures[Preview].write_serial;
            assert(MikuPan_VitaGpuReadPhoto(token, 384, 256, out, 0) == -1);
        }
    }
}
void preview() {
    MikuPan_VitaGpuDrawPhotoPreview(Preview, g_textures[Scene].write_serial, vertices);
}
void review_background() {
    reset();
    float rectangle[32] = {};
    for (int i = 0; i < 4; ++i)
        rectangle[i * 8 + 3] = 1.0f;
    g_vaos[1].pipeline_type = COLOUR4_POSITION4;
    g_buffers[1].size = sizeof(rectangle);
    std::memcpy(uploaded, rectangle, sizeof(rectangle));
    auto accepted = [&] {
        g_review_step = PHOTO_OFF;
        g_review_rectangle_pending = true;
        CheckPhotoReviewRectangle(rectangle);
        assert(!g_review_rectangle_pending);
        return g_review_step == PHOTO_BASE;
    };
    assert(accepted() && g_review_scene_serial == 2);
    for (int i = 0; i < 32; ++i) {
        uploaded[i] += 1.f;
        assert(!accepted());
        uploaded[i] = rectangle[i];
    }
    rectangle[0] = uploaded[0] = 0.1f;
    assert(!accepted());
    reset();
    g_current_shader = HEAT_HAZE_SHADER;
    g_black_copy_texture = Preview;
    g_black_copy_serial = g_textures[Preview].write_serial;
    assert(PhotoReviewDrawMatches(vertices, 6));
    assert(!PhotoReviewDrawMatches(vertices, 5));
    for (int i = 0; i < 72; ++i) {
        uploaded[i] += 1.f;
        assert(!PhotoReviewDrawMatches(vertices, 6));
        uploaded[i] = vertices[i];
    }
    g_bound_tex[0] = Fade;
    assert(!PhotoReviewDrawMatches(vertices, 6));
    g_bound_tex[0] = Preview;
    ++g_textures[Preview].write_serial;
    assert(!PhotoReviewDrawMatches(vertices, 6));
}
void review_identity() {
    // All three colour-only passes require the same target, a known black
    // source, verified submitted vertices and the expected hardware state.
    for (int pass = 0; pass < 3; ++pass) {
        const int mode = pass ? 4 : 0;
        const int blend = !pass ? MIKUPAN_GPU_BLEND_NORMAL :
            pass == 1 ? MIKUPAN_GPU_BLEND_FIXED_ALPHA | (77 << 8) : MIKUPAN_GPU_BLEND_ADDITIVE;
        const unsigned step = !pass ? PHOTO_DRAW_BASE :
            pass == 1 ? PHOTO_DRAW_BLUR : PHOTO_DRAW_CONTRAST;
        auto setup = [&] {
            reset();
            g_review_step = step;
            g_review_scene_serial = g_textures[Scene].write_serial;
            g_current_shader = HEAT_HAZE_SHADER;
            g_black_copy_texture = Preview;
            g_black_copy_serial = g_textures[Preview].write_serial;
            g_state.blend_mode_low = pass == 2 ? MIKUPAN_GPU_BLEND_ADDITIVE : MIKUPAN_GPU_BLEND_NORMAL;
            g_screen_copy_reuse.valid = 1;
            g_uniforms.uFlags2[3] = mode;
            restored = false;
            for (int i = 0; i < 6; ++i) {
                for (int j = 0; j < 3; ++j)
                    vertices[12 * i + 4 + j] = !pass ? 1.f : pass == 1 ? .9375f : 1.5f;
                vertices[12 * i + 7] = pass == 1 ? 77.f / 128.f : 1.f;
            }
            std::memcpy(uploaded, vertices, sizeof(uploaded));
        };
        auto reject = [&] {
            assert(!SkipBlackReviewDraw(vertices, 6, blend, mode));
            assert(g_review_step == step && !restored && g_screen_copy_reuse.valid);
        };
        setup();
        assert(SkipBlackReviewDraw(vertices, 6, blend, mode));
        assert(restored && !g_screen_copy_reuse.valid);
        assert(g_review_step == (!pass ? PHOTO_BLUR : pass == 1 ? PHOTO_CONTRAST : PHOTO_OFF));
        setup(); g_in_scene = 0; reject();
        setup(); g_state.depth_write = 1; reject();
        setup(); g_state.fixed_alpha = 1; reject();
        setup(); g_pending_clear_color = 1; reject();
        setup(); g_target_color_id = Fade; reject();
        setup(); g_state.blend_enabled = 0; reject();
        setup(); ++g_state.blend_mode_low; reject();
        setup(); ++g_uniforms.uFlags2[3]; reject();
        setup(); ++g_textures[Scene].write_serial; reject();
        setup(); ++g_textures[Preview].write_serial; reject();
        setup(); ++uploaded[30]; reject();
        setup(); uploaded[40] = vertices[40] = 3.f; reject();
        setup(); uploaded[19] = vertices[19] = -1.f; reject();
    }
    reset();
    g_current_shader = UNTEXTURED_COLOURED_SPRITE_SHADER;
    g_state.blend_mode_low = MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD;
    auto additive = [] { return MikuPan_VitaGpuBlackReviewDraw(
        g_textures[Scene].write_serial, MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD, -1); };
    assert(additive());
    g_state.depth_write = 1;
    assert(!additive());
}

int fade(bool commit, int x = 0, int y = 73, int w = 672, int h = 237, int dw = W, int dh = H) {
    return MikuPan_VitaGpuPhotoFade(Scene, x, y, w, h, Fade, dw, dh,
                                   commit ? reinterpret_cast<unsigned char *>(work) : nullptr);
}
void prefetch() {
    preview();
    assert(fade(false) && early_blits == 1 && current_blits == 0 && waits == 0);
    assert(std::all_of(work, work + W * H, [](uint32_t p) { return p == Untouched; }));
    g_in_scene = 1;
    completed = g_fade_readback.completion;
}
void expect_full(uint32_t value) {
    assert(std::all_of(work, work + W * H, [=](uint32_t p) { return p == value; }));
}

// Independent failures must stop speculative reuse. Each case starts with a
// previously valid crop, so stale certification cannot pass silently.
template<class Set>
void reject(Set change) {
    reset();
    prefetch();
    change();
    preview();
    assert(!g_composition_serial && !fade(false));
    assert(fade(true) && current_blits == 1 && waits == 1);
    expect_full(Now);
}
template<class Set>
void replace(Set change) {
    reset();
    prefetch();
    change();
    preview();
    assert(g_composition_serial && fade(true) && current_blits == 1 && waits == 1);
    expect_full(Now);
}
void invalid_cases() {
    reject([] { fail_prepare = 1; });
    reject([] { draw_error = -1; });
    reject([] { g_seq_indices = nullptr; });
    reject([] { shader = FS_SPRITE; });
    reject([] { g_current_shader = -1; });
    reject([] { g_shader_override = 0; });
    reject([] { g_bound_tex[0] = 4; });
    reject([] { g_textures[Preview].used = false; });
    reject([] { g_in_scene = 0; });
    reject([] { g_target = -1; });
    reject([] { g_target_color_id = 4; });
    reject([] { g_pending_clear_color = 1; });
    reject([] { g_pending_clear_depth = 1; });
    reject([] { g_scissor_enabled = 1; });
    reject([] { g_sampler_nearest_override = 1; });
    reject([] { g_state.depth_test = 1; });
    reject([] { g_state.depth_write = 1; });
    reject([] { g_state.cull_mode = 1; });
    reject([] { g_state.fill_line = 1; });
    reject([] { g_state.color_mask = -1; });
    reject([] { g_state.blend_enabled = 0; });
    reject([] { g_state.blend_mode_low = -1; });
    reject([] { g_vaos[1].pipeline_type = COLOUR4_POSITION4; });
    reject([] { g_vaos[1].used = false; });
    reject([] { g_buffers[1].used = false; });
    reject([] { g_vaos[1].buffers[0] = kMaxBuffers; });
    reject([] { g_vaos[1].buffers[0] = 0; });
    reject([] { g_buffer_data[1] = nullptr; });
    reject([] { --g_buffers[1].size; });
    for (int i = 0; i < 4; ++i)
        reject([i] { ++g_viewport[i]; });
    for (int i = 0; i < 72; ++i) {
        reject([i] { uploaded[i] += 1.f; });
        replace([i] { uploaded[i] = vertices[i] += 1.f; });
    }
    replace([] { ++g_textures[Preview].write_serial; });
    replace([] { ++g_textures[Fade].write_serial; });
    replace([] { ++g_scene_w; });
    replace([] { ++g_scene_h; });
    replace([] { g_viewport[2] = ++g_logical_scene_w; });
    replace([] { g_viewport[3] = ++g_logical_scene_h; });
    for (int i = 0; i < 6; ++i) {
        reset();
        prefetch();
        preview();
        assert(fade(true, i == 0, 73 + (i == 1), 672 - (i == 2), 237 - (i == 3),
                    W - (i == 4), H - (i == 5)));
        assert(work[0] == Now && current_blits == 1 && waits == 1);
    }
    reset();
    prefetch();
    preview();
    ++g_textures[Scene].write_serial; // Another draw followed the preview.
    assert(fade(true) && current_blits == 1);
    expect_full(Now);
    reset();
    prefetch();
    MikuPan_VitaGpuDrawPhotoPreview(Preview, 0, vertices);
    assert(!g_composition_serial && fade(true) && current_blits == 1);
    reset();
    prefetch();
    MikuPan_VitaGpuDrawPhotoPreview(Preview, g_textures[Scene].write_serial - 1, vertices);
    assert(!g_composition_serial && fade(true) && current_blits == 1);
}

void valid_cases() {
    for (unsigned initial : {0u, 42u, UINT32_MAX - 1, UINT32_MAX}) {
        for (int delta : {-1, 0, 1}) {
            reset();
            g_photo_notif_serial = initial;
            prefetch();
            const auto token = g_fade_readback.completion;
            assert(token != 0);
            for (int frame = 1; frame < 13; ++frame) {
                preview();
                assert(!fade(false) && early_blits == 1);
            }
            expect_full(Untouched);
            completed = token + delta;
            preview();
            assert(fade(true) && current_blits == 0 && waits == (delta < 0));
            expect_full(Early);
            assert(!g_fade_readback.completion);
            assert(fade(true) && current_blits == 1);
            expect_full(Now);
        }
    }
    reset();
    prefetch();
    ++g_textures[Preview].write_serial; // A second photo replaced the first.
    preview();
    assert(fade(false) && early_blits == 2);
    expect_full(Untouched);
    assert(g_fade_readback.completion == 2);
    g_in_scene = 1;
    preview();
    assert(fade(true) && waits == 1 && current_blits == 0);
    reset();
    preview();
    fail_blit = 1;
    assert(!fade(false) && !g_fade_readback.completion && !fade(true));
    expect_full(Untouched);
    reset();
    prefetch();
    completed = 0;
    fail_read = 1;
    preview();
    assert(!fade(true) && waits == 2 && current_blits == 1);
    expect_full(Untouched);
}
} // namespace

int main() {
    capture_submission();
    review_background();
    review_identity();
    valid_cases();
    invalid_cases();
    std::puts("Photo fade arbitration passed, including crop, vertex, texture, state and completion changes");
}
