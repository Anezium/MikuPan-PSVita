// Run via test_vita_photo_fade.py. Real renderer geometry, shader predicates,
// GXM selection and draw arbitration, with a CPU rasterizer and a mock driver.
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>
#include "gxm_photo_negative.h"

namespace {
bool g_pass_failed;
void CopyToGpuMemory(void *dst, const void *src, size_t bytes) { memcpy(dst, src, bytes); }
constexpr int W = 960, H = 544, PS2_RESOLUTION_X_INT = 640, PS2_RESOLUTION_Y_INT = 448;
constexpr float PS2_RESOLUTION_X_FLOAT = 640, PS2_RESOLUTION_Y_FLOAT = 448;
enum { MIKUPAN_ASPECT_AUTO, MIKUPAN_ASPECT_4_3, MIKUPAN_ASPECT_16_9, MIKUPAN_ASPECT_ORIGINAL,
       MIKUPAN_ASPECT_16_10, MIKUPAN_ASPECT_21_9, MIKUPAN_ASPECT_CUSTOM,
       MIKUPAN_RENDER_RESOLUTION_MATCH_WINDOW, MIKUPAN_RENDER_RESOLUTION_WINDOW_SCALE,
       MIKUPAN_MAX_PS2_RESOLUTION_SCALE = 6 };
struct { struct { int aspect_mode, render_mode, render_scale_percent; float aspect_custom; } renderer; }
    mikupan_configuration;
struct { struct { int width, height; unsigned id; } texture; } render_back_msaa;
int render_resolution_width = 640, render_resolution_height = 448;
void MikuPan_GetWindowPixelSize(int *w, int *h) { *w = W; *h = H; }
struct Rect { float x, y, z, w; };
struct UV { float x, y; };

constexpr unsigned Scene = 1, Aux = 2, kMaxTextures = 3, kMaxVaos = 2, kMaxBuffers = 2;
enum { GL_TRIANGLE_STRIP, GL_TRIANGLES, GL_LINE_STRIP, SCE_GXM_PRIMITIVE_LINES,
       SCE_GXM_INDEX_FORMAT_U16, SCE_GXM_INDEX_FORMAT_U32, UV4_COLOUR4_POSITION4,
       COLOUR4_POSITION4, POSTPROCESS_SHADER, MIKUPAN_GPU_TARGET_WINDOW };
enum { SCE_GXM_COLOR_MASK_R = 2, SCE_GXM_COLOR_MASK_G = 4, SCE_GXM_COLOR_MASK_B = 8,
       SCE_GXM_COLOR_MASK_ALL = 15 };
enum GxmFsId { FS_POSTPROCESS, FS_POSTPROCESS_FAST, FS_POSTPROCESS_NEGATIVE, FS_POSTPROCESS_BAND,
               FS_POSTPROCESS_GRADE, FS_SPRITE_CUTOUT, FS_COUNT };
using GxmVsId = int;
struct VaoEntry { int pipeline_type; unsigned buffers[1]; bool used; } g_vaos[kMaxVaos];
struct { size_t size; bool used; } g_buffers[kMaxBuffers];
struct { bool used, repeat, is_depth, is_r8; } g_textures[kMaxTextures];
struct { unsigned draw_arrays_calls, total_vertices; } g_stats;
struct { int depth_test, depth_write, cull_mode, fill_line, color_mask; } g_state;
struct Uniforms {
    int uPadFlags[4], uFlags2[4];
    float uParams0[4], uParams1[4], uScreenNegative[4], uPhotoNegativeContentRect[4],
          uPhotoNegativeRect[4];
} g_uniforms, initial;
int g_current_shader, g_target, g_shader_override, g_viewport[4];
bool g_skip_draw, g_negative_ready, g_band_ready, g_grade_ready, g_scissor_enabled, g_sampler_nearest_override;
unsigned g_bound_tex[2], g_bound_vao;
void *g_buffer_data[kMaxBuffers];
uint16_t indices[24], *g_seq_indices = indices;
float uploaded[48];
alignas(16) gxm_photo::Vertex bands[gxm_photo::kMaxVertices];
enum Failure { None, Ring, Prepare, Draw, Program };
Failure failure;
int fail_at, attempts, submitted, vertex_count;
GxmFsId program;
void SelectPostprocess(GxmFsId *);
unsigned PrimFromGL(unsigned mode) { return mode; }
void *AllocRing(size_t bytes, unsigned alignment) {
    assert(!attempts && !vertex_count && alignment == 16);
    assert(bytes && bytes <= sizeof(bands) && bytes % sizeof(bands[0]) == 0);
    vertex_count = int(bytes / sizeof(bands[0]));
    return failure == Ring ? nullptr : bands;
}
bool PrepareDrawCommon(GxmVsId *vs, GxmFsId *fs, VaoEntry **vao, const float *solid, bool band) {
    ++attempts;
    assert(!solid && attempts <= 3);
    *vs = 0;
    *vao = &g_vaos[g_bound_vao];
    *fs = FS_COUNT;
    SelectPostprocess(fs);
    if (band) {
        assert(*fs == FS_POSTPROCESS_NEGATIVE && g_band_ready && g_uniforms.uFlags2[2]);
        assert(g_uniforms.uParams1[1] >= 1.f && attempts == 2);
        if (failure == Program && attempts == fail_at) {
            g_band_ready = false;
            return false;
        }
        *fs = FS_POSTPROCESS_BAND;
    }
    if (failure == Program && attempts == fail_at) {
        assert(*fs == FS_POSTPROCESS_NEGATIVE);
        g_negative_ready = false;
        *fs = FS_POSTPROCESS; // GetOrCreateFragmentProgram failed
    }
    program = *fs;
    return failure != Prepare || attempts != fail_at;
}
int DrawGxm(unsigned mode, unsigned format, const void *idx, unsigned count, GxmVsId) {
    assert(idx == indices && format == SCE_GXM_INDEX_FORMAT_U16);
    const bool full = g_uniforms.uFlags2[1] == 1;
    const bool negative = !full && attempts == 2;
    Uniforms want = initial;
    want.uFlags2[1] = full;
    if (negative) {
        std::fill_n(want.uScreenNegative, 3, 96.0f / 255.0f);
        want.uScreenNegative[3] = want.uParams1[1];
    }
    assert(std::memcmp(&g_uniforms, &want, sizeof(want)) == 0);
    assert(g_state.color_mask == (negative ? 14 : 15)); // never overwrite scene alpha
    assert(g_bound_tex[0] == (negative && want.uFlags2[2] ? Aux : Scene));
    assert(g_bound_tex[1] == Aux && g_bound_vao == 1);
    assert(g_buffer_data[1] == (negative ? bands[0] : uploaded));
    assert(mode == (negative ? GL_TRIANGLES : GL_TRIANGLE_STRIP));
    assert(count == (negative ? unsigned(vertex_count) : 4u));
    const auto effect = want.uFlags2[2] ? FS_POSTPROCESS_BAND : FS_POSTPROCESS_NEGATIVE;
    assert(program == (full || (negative && failure == Program) ? FS_POSTPROCESS :
                       negative ? effect : FS_POSTPROCESS_FAST));
    if (failure == Draw && attempts == fail_at) return -1;
    ++submitted;
    return 0;
}

int physical_w, physical_h, filled_w, filled_h;
unsigned MikuPan_GPUGetSceneWidth() { return physical_w; }
unsigned MikuPan_GPUGetSceneHeight() { return physical_h; }
bool fail_copy;
bool MikuPan_GPUCopyTexture(unsigned src, unsigned dst, int w, int h) {
    assert(src == Scene && dst == Aux);
    if (fail_copy) return false;
    // The GXM blit maps only this rectangle onto the destination surface.
    // A logical-size blit used to leave the right and bottom edges stale.
    filled_w = w;
    filled_h = h;
    return true;
}

unsigned g_pause_capture_texture_id, pause_creates, pause_prepared, pause_released;
int g_pause_capture_width, g_pause_capture_height, g_pause_capture_addr, g_pause_capture_valid;
bool deny_pause;
unsigned MikuPan_GPUCreateRenderTextureRGBA8(int w, int h) {
    assert(w == render_back_msaa.texture.width && h == render_back_msaa.texture.height);
    ++pause_creates;
    return deny_pause ? 0 : Aux;
}
void MikuPan_VitaGpuPrepareRenderTarget(unsigned id) { assert(id == Aux); ++pause_prepared; }
void MikuPan_GPUReleaseTexture(unsigned id) { assert(id == Aux); ++pause_released; }

struct SgCAMERA {} camera, *nowcamera = &camera;
struct { struct { int cam_type, camera_no, camera_btl, camera_drm, camera_door; } pr_info; } plyr_wrk;
bool mikupan_hidden_game_tick;
bool MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed() { return false; }
void MikuPan_FlushTexturedSpriteBatch() {}
unsigned g_enemy_out_capture_texture_id[3];
int g_enemy_out_capture_valid[3], g_enemy_out_capture_width[3], g_enemy_out_capture_height[3];

static void FlushFinder() {}
static bool DrawSparseHud(const VaoEntry &, GxmVsId) { assert(false); return false; }
static struct { struct { unsigned current; } hall; unsigned grain, cursor, sampled[5]; bool busy[5]; } g_pipeline{};
static unsigned g_frame_index;
static bool CanQueueFinder() { assert(false); return false; }
static bool QueueFinder(unsigned, int, const float *) { assert(false); return false; }
static bool TryHall(unsigned,int,int) { assert(false); return false; }
#include "photo_negative.inc"

void EffectCaptures() {
    render_back_msaa.texture = {W, H, Scene};
    physical_w = W;
    physical_h = H;
    assert(!MikuPan_CaptureEnemyOutScreen(3));
    assert(MikuPan_CaptureEnemyOutScreen(1));
    fail_copy = true;
    assert(!MikuPan_CaptureEnemyOutScreen(1) && !g_enemy_out_capture_valid[1]);
    assert(!MikuPan_RequestGhostFrame());
    MikuPan_CaptureGhostFrame();
    assert(!MikuPan_RequestGhostFrame());
    assert(!MikuPan_RequestPreviousBlurFrame() && !g_blur_frames[0].valid);

    fail_copy = false;
    assert(MikuPan_CaptureEnemyOutScreen(1));
    MikuPan_CaptureGhostFrame();
    assert(MikuPan_RequestGhostFrame() == Aux);
    mikupan_hidden_game_tick = true;
    MikuPan_CaptureGhostFrame();
    assert(MikuPan_RequestGhostFrame() == Aux);
    mikupan_hidden_game_tick = false;
    assert(!MikuPan_RequestPreviousBlurFrame());
    g_blur_capture_slot ^= 1;
    assert(MikuPan_RequestPreviousBlurFrame() == Aux);
    ++plyr_wrk.pr_info.camera_no;
    assert(!MikuPan_RequestPreviousBlurFrame() && !MikuPan_RequestGhostFrame());
    MikuPan_CaptureGhostFrame();
    assert(MikuPan_RequestGhostFrame() == Aux);
    MikuPan_ResetBlurFrameHistory();
    assert(!MikuPan_RequestGhostFrame() && !g_blur_frames[0].valid && !g_blur_frames[1].valid);
}

void PauseCapture() {
    int w, h;
    unsigned id;
    render_back_msaa.texture = {791, 448, Scene};
    filled_w = filled_h = 0;
    deny_pause = true;
    MikuPan_PreparePauseCapture();
    assert(pause_creates == 1 && !pause_prepared && !g_pause_capture_valid);
    assert(!MikuPan_CapturePauseScreen(1) && pause_creates == 2);
    deny_pause = false;
    assert(MikuPan_CapturePauseScreen(1) && pause_creates == 3);
    assert(filled_w == 791 && filled_h == 448);
    fail_copy = true;
    assert(!MikuPan_CapturePauseScreen(1) && !g_pause_capture_valid);
    fail_copy = false;
    MikuPan_ClearPauseScreenCapture(1);
    MikuPan_GPUReleaseTexture(g_pause_capture_texture_id);
    g_pause_capture_texture_id = 0;
    render_back_msaa.texture = {1581, 896, Scene};
    MikuPan_PreparePauseCapture();
    assert(pause_creates == 3);
    render_back_msaa.texture = {791, 448, Scene};
    MikuPan_PreparePauseCapture();
    MikuPan_PreparePauseCapture();
    assert(pause_creates == 4 && pause_prepared == 1);
    assert(!MikuPan_GetPauseScreenCaptureTexture(1, &id, &w, &h));
    assert(MikuPan_CapturePauseScreen(2) && pause_creates == 4);
    render_back_msaa.texture = {640, 448, Scene};
    MikuPan_PreparePauseCapture();
    assert(MikuPan_GetPauseScreenCaptureTexture(2, &id, &w, &h));
    assert(id == Aux && w == 791 && h == 448 && pause_released == 1);
    assert(MikuPan_CapturePauseScreen(3));
    assert(pause_creates == 5 && pause_released == 2 && filled_w == 640 && filled_h == 448);
    MikuPan_ClearPauseScreenCapture(2);
    assert(MikuPan_GetPauseScreenCaptureTexture(3, nullptr, nullptr, nullptr));
    MikuPan_ClearPauseScreenCapture(3);
    assert(!MikuPan_GetPauseScreenCaptureTexture(3, nullptr, nullptr, nullptr));
}

void SceneCopies() {
    for (auto size : {std::pair{576, 320}, std::pair{672, 384}, std::pair{W, H}})
    for (auto logical : {std::pair{791, 448}, std::pair{640, 448}, std::pair{1280, 896}}) {
        physical_w = size.first;
        physical_h = size.second;
        render_back_msaa.texture = {logical.first, logical.second, Scene};
        int valid = -1;
        for (auto flag : {&valid, static_cast<int *>(nullptr)}) {
            filled_w = filled_h = 0;
            MikuPan_CopyCurrentSceneToTexture(Aux, flag);
            assert(valid == 1 && filled_w == physical_w && filled_h == physical_h);
        }
        filled_w = filled_h = 0;
        fail_copy = true;
        MikuPan_CopyCurrentSceneToTexture(Aux, &valid);
        assert(!valid && !filled_w && !filled_h);
        fail_copy = false;
        MikuPan_CopyCurrentSceneToTexture(0, &valid);
        assert(!valid && !filled_w && !filled_h);
        render_back_msaa.texture.id = 0;
        MikuPan_CopyCurrentSceneToTexture(Aux, &valid);
        assert(!valid && !filled_w && !filled_h);
    }
}

void NativeViewport() {
    int out[4], reference[4];
    auto &config = mikupan_configuration.renderer;
    config.aspect_mode = MIKUPAN_ASPECT_AUTO;
    for (int h : {224, 448, 896, 1344, 1792, 2240, 2688, H}) {
        const int w = int(std::round(float(h * W) / H));
        MikuPan_ConvertScreenToNDCCoord(out, W, H, w, h);
        assert(!out[0] && !out[1] && out[2] == W && out[3] == H);
        // All four corners and the centre must map back to their own texels.
        for (int x : {0, W / 2, W - 1})
        for (int y : {0, H / 2, H - 1}) {
            assert((x + .5f) * W / out[2] == x + .5f);
            assert((y + .5f) * H / out[3] == y + .5f);
        }
    }
    ReducedSceneViewport(reference, W, H, 791, 448);
    assert(reference[2] == W && reference[3] == H - 1);
    for (int aspect : {MIKUPAN_ASPECT_AUTO, MIKUPAN_ASPECT_ORIGINAL, MIKUPAN_ASPECT_4_3,
                       MIKUPAN_ASPECT_16_9, MIKUPAN_ASPECT_16_10, MIKUPAN_ASPECT_21_9,
                       MIKUPAN_ASPECT_CUSTOM}) {
        config.aspect_mode = aspect;
        for (int w : {640, 790, 791, 792, 1024}) {
            if (aspect == MIKUPAN_ASPECT_AUTO && w == 791) continue;
            MikuPan_ConvertScreenToNDCCoord(out, W, H, w, 448);
            ReducedSceneViewport(reference, W, H, w, 448);
            assert(std::equal(out, out + 4, reference));
        }
    }
}

void Setup(int aspect = MIKUPAN_ASPECT_AUTO, bool auxiliary = true) {
    mikupan_configuration.renderer.aspect_mode = aspect;
    auto &texture = render_back_msaa.texture;
    MikuPan_GetRenderResolutionSize(&texture.width, &texture.height);
    MikuPan_ConvertScreenToNDCCoord(g_viewport, W, H, texture.width, texture.height);
    g_uniforms = {{}, {0, 1, auxiliary}, {0, 0, 1, 1}, {0, auxiliary ? 1.f : .375f, 1},
                  {.2f, .4f, .6f, .001f}, {}, {}};
    std::copy_n(photo_negative_content_rect, 4, g_uniforms.uPhotoNegativeContentRect);
    MikuPan_ConvertPs2RectToRenderTextureUv(g_uniforms.uPhotoNegativeRect, 128, 80, 384, 256);
    g_target = MIKUPAN_GPU_TARGET_WINDOW;
    g_current_shader = POSTPROCESS_SHADER;
    g_skip_draw = g_scissor_enabled = g_sampler_nearest_override = false;
    g_shader_override = -1;
    g_negative_ready = g_band_ready = true;
    g_grade_ready = false;
    g_state = {0, 0, 0, 0, 15};
    g_bound_tex[0] = Scene; g_bound_tex[1] = Aux;
    g_textures[Scene] = g_textures[Aux] = {true, false, false, false};
    static_assert(sizeof(quad) == sizeof(uploaded));
    std::memcpy(uploaded, quad, sizeof(quad));
    g_bound_vao = 1;
    g_vaos[1] = {UV4_COLOUR4_POSITION4, {1}, true};
    g_buffer_data[1] = uploaded;
    g_buffers[1] = {sizeof(uploaded), true};
    failure = None;
    attempts = submitted = fail_at = vertex_count = 0;
}

GxmFsId SelectedPostprocess(float brightness, float gamma, float contrast,
                            bool grade_ready, float negative_alpha = 0.f) {
    Setup();
    g_uniforms = {};
    g_uniforms.uParams0[2] = brightness;
    g_uniforms.uParams0[3] = gamma;
    g_uniforms.uParams1[2] = contrast;
    g_uniforms.uScreenNegative[3] = negative_alpha;
    g_grade_ready = grade_ready;
    GxmFsId fs = FS_COUNT;
    SelectPostprocess(&fs);
    return fs;
}

void GradeSelection() {
    assert(SelectedPostprocess(1.f, 1.f, 1.f, true) == FS_POSTPROCESS_FAST);
    assert(SelectedPostprocess(1.2f, 1.f, 1.f, true) == FS_POSTPROCESS_GRADE);
    assert(SelectedPostprocess(1.f, 2.2f, 1.f, true) == FS_POSTPROCESS_GRADE);
    assert(SelectedPostprocess(1.f, 1.f, 1.2f, true) == FS_POSTPROCESS_GRADE);
    assert(SelectedPostprocess(1.2f, 1.f, 1.f, false) == FS_POSTPROCESS);
    assert(SelectedPostprocess(1.f, 1.f, 1.f, true, .5f) == FS_POSTPROCESS_NEGATIVE);
    std::puts("postprocess grade selection OK");
}

void Dispatch(int draws) {
    initial = g_uniforms;
    const auto state = g_state;
    MikuPan_GPUDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const bool lost = failure == Prepare || failure == Draw || (failure == Program && initial.uFlags2[2]);
    assert(attempts == draws && submitted == draws - lost);
    assert(!std::memcmp(&initial, &g_uniforms, sizeof(initial)));
    assert(!std::memcmp(&state, &g_state, sizeof(state)));
    assert(g_bound_tex[0] == Scene && g_bound_tex[1] == Aux && g_target == MIKUPAN_GPU_TARGET_WINDOW);
    assert(g_bound_vao == 1 && g_buffer_data[1] == uploaded);
    assert(!std::memcmp(quad, uploaded, sizeof(quad)));
    const auto effect = initial.uFlags2[2] ? FS_POSTPROCESS_BAND : FS_POSTPROCESS_NEGATIVE;
    assert(program == (failure == None && draws == 2 ? effect : FS_POSTPROCESS));
}

// Double pixel coordinates so integer edge tests include exact diagonal ties.
struct Point { int x, y; float u, v; };
int Edge(Point a, Point b, int x, int y) {
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
}
bool Covered(Point a, Point b, int e) {
    return e > 0 || (!e && (b.y < a.y || (b.y == a.y && b.x > a.x)));
}
void Raster() {
    const int w = g_viewport[2], h = g_viewport[3];
    auto point = [=](const float *v) {
        assert(v[2] == 0 && v[3] == 0 && v[10] == 0 && v[11] == 1);
        for (int i = 4; i < 8; ++i) assert(v[i] == 1);
        const double x = (1. + v[8]) * w * .5, y = (1. - v[9]) * h * .5;
        assert(std::abs(x - round(x)) < 1e-4 && std::abs(y - round(y)) < 1e-4);
        assert(x >= 0 && x <= w && y >= 0 && y <= h);
        return Point{2 * int(round(x)), 2 * int(round(y)), v[0], v[1]};
    };
    Rect content, photo;
    std::memcpy(&content, initial.uPhotoNegativeContentRect, sizeof(content));
    std::memcpy(&photo, initial.uPhotoNegativeRect, sizeof(photo));
    const bool aux = initial.uFlags2[2];
    std::vector<uint8_t> hits(w * h);
    double max_error = 0;
    assert(vertex_count > 0 && vertex_count % 6 == 0);
    for (int i = 0; i < vertex_count; i += 3) {
        Point a = point(bands[i]), b = point(bands[i + 2]), c = point(bands[i + 1]);
        const int area = Edge(a, b, c.x, c.y);
        assert(area > 0);
        const int right = std::max({a.x, b.x, c.x}), bottom = std::max({a.y, b.y, c.y});
        for (int y = std::min({a.y, b.y, c.y}) + 1; y < bottom; y += 2)
        for (int x = std::min({a.x, b.x, c.x}) + 1; x < right; x += 2) {
            const int ab = Edge(a, b, x, y), bc = Edge(b, c, x, y), ca = Edge(c, a, x, y);
            if (!Covered(a, b, ab) || !Covered(b, c, bc) || !Covered(c, a, ca)) continue;
            auto &hit = hits[y / 2 * w + x / 2];
            assert(!hit);
            ++hit;
            // Barycentric UV at the pixel centre versus postprocess_f.cg.
            auto check = [&](double va, double vb, double vc, float uv, float lo, float hi) {
                double interpolated = (bc * va + ca * vb + ab * vc) / area;
                assert(std::abs(interpolated - uv) < 2e-7);
                if (aux) {
                    // Perform the auxiliary remap after interpolation, as in postprocess_band_f.
                    uv = std::clamp((uv - lo) / std::max(hi - lo, .0001f), 0.f, 1.f);
                    interpolated = std::clamp((interpolated - lo) / std::max(hi - lo, .0001f), 0., 1.);
                }
                double error = std::abs(interpolated - uv);
                assert(error < 5e-7);
                max_error = std::max(max_error, error);
            };
            check(a.u, b.u, c.u, x * .5f / w, content.x, content.z);
            check(a.v, b.v, c.v, y * .5f / h, content.y, content.w);
        }
    }
    int covered = 0;
    for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
        bool expected = ShaderMask({(x + .5f) / w, (y + .5f) / h}, content, photo);
        assert(hits[y * w + x] == expected);
        covered += expected;
    }
    std::printf("photo negative %dx%d %s %d/%d centres, max UV error %.3g\n",
                w, h, aux ? "aux" : "scene", covered, w * h, max_error);
}

void RejectInvalid() {
    Setup();
    assert(!TryPhotoNegativeWindow(GL_TRIANGLES, 0, 4));
    assert(!TryPhotoNegativeWindow(GL_TRIANGLE_STRIP, 1, 4));
    assert(!TryPhotoNegativeWindow(GL_TRIANGLE_STRIP, 0, 3));
    auto reject = [] {
        assert(!TryPhotoNegativeWindow(GL_TRIANGLE_STRIP, 0, 4));
        assert(!vertex_count && !attempts);
        Setup();
    };
    g_target = -1; reject();
    g_current_shader = -1; reject();
    g_skip_draw = true; reject();
    g_shader_override = 0; reject();
    g_negative_ready = false; reject();
    g_band_ready = false; reject();
    g_sampler_nearest_override = true; reject();
    g_scissor_enabled = true; reject();
    g_state.depth_test = 1; reject();
    g_state.depth_write = 1; reject();
    g_state.cull_mode = 1; reject();
    g_state.fill_line = 1; reject();
    g_state.color_mask = 14; reject();
    g_uniforms.uPadFlags[0] = 1; reject();
    g_uniforms.uFlags2[0] = 1; reject();
    g_uniforms.uFlags2[1] = 0; reject();
    g_uniforms.uFlags2[1] = 2; reject();
    g_uniforms.uScreenNegative[3] = .002f; reject();
    g_uniforms.uParams0[2] = std::nextafter(1.f, 0.f); reject();
    g_uniforms.uParams0[3] = 1.006f; reject();
    g_uniforms.uParams1[2] = .994f; reject();
    g_uniforms.uParams1[1] = NAN; reject();
    g_uniforms.uFlags2[2] = 0; g_uniforms.uParams1[1] = .001f; reject();
    for (int i = 0; i < 2; ++i) {
        g_bound_tex[i] = 0; reject();
        g_bound_tex[i] = kMaxTextures; reject();
        g_textures[i + 1].used = false; reject();
        g_uniforms.uFlags2[2] = i; g_textures[i + 1].repeat = true; reject();
        g_uniforms.uFlags2[2] = i; g_textures[i + 1].is_depth = true; reject();
        g_uniforms.uFlags2[2] = i; g_textures[i + 1].is_r8 = true; reject();
        g_viewport[i + 2] = 0; reject();
    }
    g_bound_vao = 0; reject();
    g_bound_vao = kMaxVaos; reject();
    g_vaos[1].used = false; reject();
    g_vaos[1].pipeline_type = COLOUR4_POSITION4; reject();
    g_vaos[1].buffers[0] = 0; reject();
    g_vaos[1].buffers[0] = kMaxBuffers; reject();
    g_buffers[1].used = false; reject();
    g_buffer_data[1] = nullptr; reject();
    --g_buffers[1].size; reject();
    for (float &f : uploaded) { f += .01f; reject(); }
    g_uniforms.uPhotoNegativeContentRect[0] = NAN; reject();
    g_uniforms.uPhotoNegativeContentRect[3] = 1.1f; reject();
    g_uniforms.uPhotoNegativeContentRect[0] = .5f; reject(); // photo outside content
    g_uniforms.uPhotoNegativeRect[2] = .2f; reject(); // inverted
    g_uniforms.uPhotoNegativeRect[2] = g_uniforms.uPhotoNegativeRect[0] + .00001f; reject();
}
} // namespace

int main() {
    SceneCopies();
    PauseCapture();
    EffectCaptures();
    NativeViewport();
    GradeSelection();
    RejectInvalid();
    for (int mode : {MIKUPAN_ASPECT_AUTO, MIKUPAN_ASPECT_4_3, MIKUPAN_ASPECT_16_9})
    for (bool aux : {false, true})
    for (bool inset : {false, true}) {
        Setup(mode, aux);
        // The renderer covers the whole scene. The passes take any rectangle.
        const float *content = g_uniforms.uPhotoNegativeContentRect;
        assert(content[0] == 0 && content[1] == 0 && content[2] == 1 && content[3] == 1);
        if (inset)
            MikuPan_ConvertPs2RectToRenderTextureUv(g_uniforms.uPhotoNegativeContentRect, 0, 0, 640, 448);
        if (mode == MIKUPAN_ASPECT_AUTO) assert(g_viewport[2] == 960 && g_viewport[3] == 544);
        if (mode == MIKUPAN_ASPECT_4_3) assert(g_viewport[0] == 118 && g_viewport[2] == 724);
        if (mode == MIKUPAN_ASPECT_16_9) assert(g_viewport[1] == 2 && g_viewport[3] == 540);
        Dispatch(2);
        assert(vertex_count == 24);
        Raster();
    }
    for (int shared = 1; shared <= 4; ++shared) {
        Setup();
        std::copy_n(g_uniforms.uPhotoNegativeContentRect, shared, g_uniforms.uPhotoNegativeRect);
        Dispatch(shared == 4 ? 1 : 2);
        assert(vertex_count == (4 - shared) * 6);
        if (vertex_count) Raster();
    }
    // Power-of-two dimensions put both ends of the ambiguity interval exactly on float values.
    for (int edge = 0; edge < 8; ++edge)
    for (float delta : {-.0625f, -.03125f, 0.f, .03125f, .0625f}) {
        Setup();
        g_viewport[2] = g_viewport[3] = 512;
        float &v = (edge < 4 ? g_uniforms.uPhotoNegativeContentRect :
                                 g_uniforms.uPhotoNegativeRect)[edge % 4];
        v = (std::min(511.f, std::floor(v * 512)) + .5f + delta) / 512;
        bool ambiguous = std::abs(delta) <= .03125f;
        Dispatch(ambiguous ? 1 : 2);
        assert(vertex_count == (ambiguous ? 0 : 24));
    }
    Setup();
    g_uniforms.uParams0[3] = 1.004f;
    g_uniforms.uParams1[2] = .996f;
    Dispatch(2);
    Setup();
    g_uniforms.uParams1[1] = std::nextafter(1.f, 0.f); // partial blend with auxiliary
    Dispatch(1);
    Setup();
    failure = Ring;
    Dispatch(1);
    Setup(MIKUPAN_ASPECT_AUTO, false);
    g_band_ready = false; // no auxiliary remap needed
    Dispatch(2);
    for (bool aux : {false, true})
    for (Failure fault : {Prepare, Draw, Program})
    for (int pass = fault == Program ? 2 : 1; pass <= 2; ++pass) {
        Setup(MIKUPAN_ASPECT_AUTO, aux);
        failure = fault;
        fail_at = pass;
        Dispatch(pass + 1); // last draw must overwrite the entire viewport
        if (fault == Program) {
            assert(g_band_ready == !aux && g_negative_ready == aux);
            attempts = submitted = fail_at = vertex_count = 0;
            failure = None;
            Dispatch(1);
            assert(!vertex_count);
        }
    }
    std::puts("photo negative masks, state and fallbacks OK");
}
