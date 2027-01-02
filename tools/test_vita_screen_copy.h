// Screen effects through the production sprite and GXM uniform paths. The
// transfer and vertex streams are in memory. No VitaSDK or game data needed.
namespace screen {
#define __vita__ 1
#define MIKUPAN_USE_GXM_BACKEND 1
#define MIKUPAN_PERF_SCOPE(x)
#define MIN(a,b) std::min<unsigned>(a,b)
struct SgCAMERA {};
#include "screen_types.inc"

constexpr float PS2_RESOLUTION_X_FLOAT = 640, PS2_RESOLUTION_Y_FLOAT = 448;
constexpr float PS2_CENTER_X = 320, PS2_CENTER_Y = 224, PI = 3.1415927f;
constexpr int MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES = 4608;
using GLenum = unsigned;
using GLsizeiptr = size_t;
enum { GL_TEXTURE0, GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER, GL_TRIANGLES, GL_UNSIGNED_SHORT };
enum { MIKUPAN_DEPTH_LEQUAL, MIKUPAN_DEPTH_ALWAYS, MIKUPAN_DEPTH_GEQUAL };
enum MikuPan_ScreenCopySample { MIKUPAN_SCREEN_COPY_SAMPLE_UV_AND_DST, MIKUPAN_SCREEN_COPY_SAMPLE_GHOST };
enum MikuPan_ScreenCopyReason { MIKUPAN_SCREEN_COPY_REASON_OTHER, MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM };
struct { int sta; struct { int cam_type, camera_no, camera_btl, camera_drm, camera_door; } pr_info; } plyr_wrk;
struct { struct { unsigned char uc8[4]; } dat; } efcnt[13];
struct { int count; } sys_wrk;
struct { struct { unsigned id; int width, height; } texture; } render_back_msaa = {{1, 791, 448}};
SgCAMERA camera, *nowcamera = &camera;
int mikupan_hidden_game_tick, g_bInterlace, eff_blur_off;
union { unsigned __int128 ul128; u_int ui32[4]; u_long ul64[2]; } pbuf[64];
int ndpkt;
void Reserve2DPacket(unsigned) { ndpkt = 0; }
unsigned __int128 u_long128_from_u64(u_long n) { return n; }
float SgSinf(float x) { return sinf(x); }
float SgCosf(float x) { return cosf(x); }
int MikuPan_GetWindowWidth() { return 960; }
int MikuPan_GetWindowHeight() { return 544; }
int MikuPan_GPUGetSceneWidth() { return g_target_w; }
int MikuPan_GPUGetSceneHeight() { return g_target_h; }
bool MikuPan_IsMoviePlaying() { return false; }
bool MikuPan_TrySkipNeutralScreenBlur(sceGsTex0 *) { return true; }
bool EffectSubIsLiveFramebufferCopyAddress(int) { return false; }
bool EffectSubIsNominalFullscreenRect(...) { return false; }
void EffectSubApplyScreenEffectPresentationFixes(...) { abort(); }
void EffectSubRenderTexturedSpriteVerticesGSAlpha(...) { abort(); }
bool MikuPan_IsPs2MainFramebufferAddress(int addr) { return addr == 0 || addr == 0x8c0; }
bool MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed() { return false; }
bool MikuPan_ScreenCopyIsAuraFanDraw(...) { return false; }
bool MikuPan_ScreenCopyAuraFansAreInvisible(...) { abort(); }
bool MikuPan_ScreenCopyDrawIsInvisible(...) { return false; }
unsigned MikuPan_GetScreenCopySourceTexture(...) { return 1; }
unsigned g_screen_copy_texture = 2, next_id, copies, releases, flushes, flush_at_copy;
bool copy_ok = true, indexed = true;
void MikuPan_GPUReleaseTexture(unsigned id) { assert(id == 3 || id == 4); ++releases; }
int g_screen_copy_w, g_screen_copy_h;
float g_screen_copy_uv_offset[2], g_screen_copy_uv_scale[2], g_screen_copy_content_uv_max[2];
bool MikuPan_EnsureScreenCopyTexture(int w, int h) { return w == g_target_w && h == g_target_h; }
unsigned MikuPan_GPUCreateRenderTextureRGBA8(int w, int h) {
    assert(MikuPan_EnsureScreenCopyTexture(w, h));
    return next_id++;
}
bool MikuPan_GPUCopyTexture(unsigned src, unsigned dst, int w, int h) {
    assert(src == 1 && dst >= 2 && dst <= 4 && MikuPan_EnsureScreenCopyTexture(w, h));
    ++copies;
    flush_at_copy = flushes;
    return copy_ok;
}
void MikuPan_RenderTexturedTriangles3DWithState(...) { abort(); }
struct MikuPan_PipelineInfo { unsigned vao = 1, ibo = 2; struct { unsigned id = 1; } buffers[1]; } pipeline;
MikuPan_PipelineInfo *MikuPan_GetPipelineInfo(int pipe) { assert(pipe == UV4_COLOUR4_POSITION4); return &pipeline; }
void MikuPan_GPUSetVec2(const char *, float, float);
void MikuPan_SetUniform1iToCurrentShader(int value, const char *name) { MikuPan_GPUSetInt(name, value); }
void MikuPan_SetUniform2fToCurrentShader(float x, float y, const char *name) { MikuPan_GPUSetVec2(name, x, y); }
void MikuPan_SetUniform1fToCurrentShader(...) { abort(); }
void MikuPan_SetRenderStateSprite3D() { MikuPan_GPUSetRenderStateSprite3D(); }
void MikuPan_BindVAO(unsigned v) { g_bound_vao = v; }
void MikuPan_ActiveTextureCached(int) {}
void MikuPan_BindTexture2DCached(unsigned id) { g_bound_tex[0] = id; }
void MikuPan_FlushTexturedSpriteBatch() { ++flushes; }
void MikuPan_RestoreParticleTriangleState() {}
void MikuPan_PerfDrawCall() {}
int MikuPan_ScreenCopyTrackBegin() { return 0; }
void MikuPan_ScreenCopyTrackEnd(...) {}
bool MikuPan_GPUPrepareIndexedStream(size_t, size_t) { return indexed; }
struct Draw { float v[6][12]; unsigned tex; int depth; };
std::vector<Draw> submitted;
float stream[16 * 16 * 6][12];
void MikuPan_StreamUploadFull(int target, unsigned, size_t size, const void *src) {
    if (target == GL_ARRAY_BUFFER) {
        assert(size <= sizeof(stream));
        memcpy(stream, src, size);
        g_buffer_data[1] = stream;
    }
}
void close(float actual, float expected) {
    if (!(fabsf(actual - expected) < 0.000002f)) {
        fprintf(stderr, "Screen copy got %.8g, expected %.8g\n", actual, expected);
        abort();
    }
}
void MikuPan_TimedDrawArrays(int, int, int count) {
    assert((count == 6 || (count == 1536 && !indexed)) && g_uniforms.uFlags2[3] == 5 && !g_uniforms.uFlags2[0]);
    assert(!g_state.depth_write && g_state.blend_enabled && g_state.blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL);
    for (int i : {0, 1}) {
        close(g_uniforms.uFramebufferUvOffset[i], 0);
        close(g_uniforms.uFramebufferUvScale[i], 1);
        close(g_uniforms.uFramebufferContentUvMax[i], 1);
    }
    verify_heat(g_heat_ready[FS_HEAT_PARTICLE_COLOR] ? "heat_particle_color_f" : "heat_haze_f");
    Draw d{};
    memcpy(d.v, stream, sizeof(d.v));
    d.tex = gpu.texture[0].id;
    d.depth = gpu.depth;
    submitted.push_back(d);
}
void MikuPan_TimedDrawElements(int mode, int count, int, void *) {
    assert(indexed && count == 16 * 16 * 6);
    MikuPan_TimedDrawArrays(mode, 0, 6);
}
int contrast_passes, contrast_rgb;
void MikuPan_ExpandScreenEffectQuadNoStretch(...) { abort(); }
void MikuPan_RenderScreenCopyTriangles3DScreenPosGSAlpha(sceGsTex0 *, float *v, int n, int, u_long blend) {
    assert(n == 6 && blend == 0x48);
    close(v[4], 70.f / 128);
    close(v[7], 140.f / 255);
    ++contrast_passes;
}
void MikuPan_RenderUntexturedTriangles3D(float *v, int n, int depth, MikuPan_GPUBlendMode mode) {
    assert(n == 6 && depth == MIKUPAN_DEPTH_ALWAYS && mode == MikuPan_GPUBlendModeFromGSAlpha(0x84));
    for (int i = 0; i < n; ++i, v += 8) {
        close(v[0], contrast_rgb / 255.f); close(v[1], v[0]); close(v[2], v[0]); close(v[3], 1);
        assert(fabsf(v[4]) == 1 && fabsf(v[5]) == 1);
    }
    ++contrast_passes;
}
// This fixture has no borrowed surface. Exercise normal history capture.
bool BlurEligible(bool) { return false; }
bool MikuPan_VitaBlurCanPublish(bool) { return true; }
bool MikuPan_VitaCaptureBlur(unsigned) { return false; }
void MikuPan_VitaResumeBlur(bool) {}
#include "screen_copy.inc"

void check_quad(const Draw &d, float rgb, float alpha, float xshift = 0) {
    int i = 0;
    for (int corner : {0, 1, 2, 2, 1, 3}) {
        const float *v = d.v[i++];
        close(v[0], corner & 1);
        close(v[1], corner >> 1);
        close(v[2], 0); close(v[3], 0);
        for (int c = 4; c <= 6; ++c) close(v[c], rgb);
        close(v[7], alpha);
        close(v[8], 2 * v[0] - 1 + xshift);
        close(v[9], 1 - 2 * v[1]);
        close(v[11], 1);
    }
}

namespace depth {
struct { unsigned depth_query_calls; } g_stats;
bool g_gxm_inited = true, g_skip_draw = false;
constexpr int MIKUPAN_FINDER_SKIP_DQ = 0;
bool MikuPan_VitaFinderDiagSkip(int) { return false; }
#include "depth_query.inc"

void test_queue() {
    dq::state = {};
    static_assert(AUTOTEST_DQ_KIND == dq::kSelftestKind);
    static_assert(dq::kSelftestKind != MIKUPAN_POINT_DEPTH_KEY_LENS_FLARE);
    auto point = [](int kind, float z) {
        float pos[] = {0, 0, z, 0};
        return MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued(
            kind, AUTOTEST_DQ_OBJECT_ID, AUTOTEST_DQ_POINT_VIS, pos, 0, 0);
    };
    assert(point(MIKUPAN_POINT_DEPTH_KEY_LENS_FLARE, 1) == MIKUPAN_GPU_DEPTH_QUERY_PENDING);
    assert(point(AUTOTEST_DQ_KIND, 2) == MIKUPAN_GPU_DEPTH_QUERY_PENDING);
    assert(point(MIKUPAN_POINT_DEPTH_KEY_LENS_FLARE, 3) == MIKUPAN_GPU_DEPTH_QUERY_PENDING);
    const auto *r = dq::g_dq->requests;
    assert(dq::g_dq->request_count == 2 && r[0].pos[2] == 3 && r[1].pos[2] == 2);
    dq::CacheSet(r[0].key, 0, 0);
    dq::CacheSet(r[1].key, 1, 0);
    assert(point(MIKUPAN_POINT_DEPTH_KEY_LENS_FLARE, 4) == 0);
    assert(point(AUTOTEST_DQ_KIND, 5) == 1);
}
} // namespace depth

namespace desktop {
#undef MIKUPAN_USE_GXM_BACKEND
#undef __vita__
int width, height;
void MikuPan_SetUniform2fToCurrentShader(float x, float y, const char *name) {
    if (!strcmp(name, "uRenderSize")) { width = int(x); height = int(y); }
}
#include "desktop_heat.inc"
void test_size() {
    const auto previous = render_back_msaa;
    g_screen_copy_w = g_screen_copy_h = 0;
    desktop::MikuPan_SetHeatCopyUniforms(5);
    assert(width == 791 && height == 448);
    render_back_msaa.texture = {};
    desktop::MikuPan_SetHeatCopyUniforms(5);
    assert(width == 1 && height == 1);
    g_screen_copy_w = 960;
    g_screen_copy_h = 544;
    desktop::MikuPan_SetHeatCopyUniforms(5);
    assert(width == 960 && height == 544);
    render_back_msaa = previous;
}
} // namespace desktop

void test_clipped_grid() {
    for (int bad : {-1, 144, 145, 161}) {
        float uv[289][2]{}, ndc[289][3]{};
        int clipped[289]{};
        for (int i = 0; i < 289; ++i) {
            uv[i][0] = (i % 17) / 16.f;
            uv[i][1] = (i / 17) / 16.f;
        }
        if (bad >= 0) {
            clipped[bad] = 1;
            uv[bad][0] = uv[bad][1] = 0;
        }
        PrepareGhostGrid(17, 289, uv, ndc, clipped);
        // Vertex 72 is safely away from the invalid projection on both axes.
        assert((uv[72][0] == .25f) == (bad == 144 || bad == 145));
        assert((uv[72][1] == .25f) == (bad == 144 || bad == 161));
        assert(fabsf(uv[72][0] - .25f) < 1.f / 32 && fabsf(uv[72][1] - .25f) < 1.f / 32);
        if (bad >= 0) assert(uv[bad][0] == 0 && uv[bad][1] == 0);
    }
}

// Evaluate the actual mode-5 Cg equations with a single sampled texel.
// Float arithmetic here tests the channel selection, not SGX half rounding.
namespace heat {
using half = float;
struct float2 {
    float x, y;
    float2(float x = 0, float y = 0) : x(x), y(y) {}
    float2 operator+(float2 v) const { return {x + v.x, y + v.y}; }
    float2 operator*(float2 v) const { return {x * v.x, y * v.y}; }
    float2 operator/(float2 v) const { return {x / v.x, y / v.y}; }
};
struct half3 {
    float r, g, b;
    half3(float r = 0, float g = 0, float b = 0) : r(r), g(g), b(b) {}
    half3 operator*(half3 v) const { return {r * v.r, g * v.g, b * v.b}; }
};
struct half4 {
    half3 rgb;
    float r, g, b, a;
    half4(half3 c, float a) : rgb(c), r(c.r), g(c.g), b(c.b), a(a) {}
};
float saturate(float x) { return std::clamp(x, 0.f, 1.f); }
float2 saturate(float2 v) { return {saturate(v.x), saturate(v.y)}; }
using std::max;
float2 max(float2 a, float2 b) { return {max(a.x, b.x), max(a.y, b.y)}; }
float2 clamp(float2 v, float2 lo, float2 hi) {
    return {std::clamp(v.x, lo.x, hi.x), std::clamp(v.y, lo.y, hi.y)};
}
half3 lerp(half3 a, half3 b, float t) {
    return {a.r + t * (b.r - a.r), a.g + t * (b.g - a.g), a.b + t * (b.b - a.b)};
}
float dot(half3 a, half3 b) { return a.r * b.r + a.g * b.g + a.b * b.b; }
struct Fragment {
    half4 uTexture, vColor;
    float2 vUV, vDstUV;
    struct { float2 xy; } vWpos{}, uRenderSize{{672, 384}}, uFramebufferUvOffset{},
        uFramebufferUvScale{{1, 1}}, uFramebufferContentUvMax{{1, 1}};
    struct { float x, w; } uFlags2{0, 5};
    half4 tex2D(half4 texel, float2 uv) {
        close(uv.x, vUV.x); close(uv.y, vUV.y);
        return texel;
    }
#define discard abort()
    half4 general()
#include "heat_haze_f.inc"
    half4 specialized()
#include "heat_particle_color_f.inc"
#undef discard
};

void check(const float *v, bool fast_shader) {
    const half3 scene(.2f, .35f, .45f);
    for (float framebuffer_alpha : {0.f, .25f, 1.f}) {
        Fragment fragment{{scene, framebuffer_alpha}, {{v[4], v[5], v[6]}, v[7]},
                          {v[0], v[1]}, {v[2], v[3]}};
        auto out = fast_shader ? fragment.specialized() : fragment.general();
        close(out.r, scene.r * v[4]); close(out.g, scene.g * v[5]); close(out.b, scene.b * v[6]);
        close(out.a, v[7]);
    }
}
} // namespace heat

void test_enemy_capture() {
    g_target_w = 672; g_target_h = 384;
    next_id = 3;
    flushes = copies = releases = 0;
    mikupan_hidden_game_tick = 1;
    assert(!MikuPan_CaptureEnemyOutScreen(0));
    mikupan_hidden_game_tick = 0;
    assert(!MikuPan_CaptureEnemyOutScreen(-1) && !MikuPan_CaptureEnemyOutScreen(3));
    assert(next_id == 3 && !flushes && !copies);
    assert(MikuPan_CaptureEnemyOutScreen(0));
    assert(flush_at_copy == 1 && copies == 1 && next_id == 4);
    unsigned id;
    int w, h;
    assert(MikuPan_GetEnemyOutScreenCaptureTexture(0, &id, &w, &h));
    assert(id == 3 && w == 672 && h == 384);
    mikupan_hidden_game_tick = 1;
    assert(!MikuPan_CaptureEnemyOutScreen(0));
    assert(copies == 1 && MikuPan_GetEnemyOutScreenCaptureTexture(0, nullptr, nullptr, nullptr));
    mikupan_hidden_game_tick = 0;
    sceGsTex0 tex{};
    float grid[289][12]{};
    const float ndc[] = {.1f, -.3f, .5f};
    for (bool fast_shader : {false, true}) {
        g_heat_ready[FS_HEAT_PARTICLE_COLOR] = fast_shader;
        for (bool fast_grid : {false, true}) {
            indexed = fast_grid;
            for (bool overlay : {false, true}) {
                for (auto &v : grid) {
                    EneWriteTexturedNdcVertex(v, .8f, .2f, ndc, 128, 128, 128, overlay ? 27 : 61);
                    if (overlay) { v[4] = 1.25f; v[5] = 1.5f; v[6] = 255.f / 128; }
                }
                submitted.clear();
                MikuPan_RenderEnemyOutGrid(0, &tex, grid, overlay);
                assert(submitted.size() == 1 && submitted.front().tex == 3);
                const auto *v = submitted.front().v[0];
                close(v[4], overlay ? 1.25f : 1);
                close(v[5], overlay ? 1.5f : 1);
                close(v[6], overlay ? 255.f / 128 : 1);
                close(v[7], (overlay ? 54.f : 122.f) / 255);
                heat::check(v, fast_shader);
            }
        }
    }
    copy_ok = false;
    assert(!MikuPan_CaptureEnemyOutScreen(0) && !MikuPan_GetEnemyOutScreenCaptureTexture(0, &id, &w, &h));
    assert(next_id == 4 && !releases);
    copy_ok = true;
    g_target_w = 960; g_target_h = 544;
    assert(MikuPan_CaptureEnemyOutScreen(0) && MikuPan_GetEnemyOutScreenCaptureTexture(0, &id, &w, &h));
    assert(id == 4 && w == 960 && h == 544 && releases == 1 && copies == 3);
    MikuPan_ReleaseEnemyOutCaptureSlot(0);
}

void test() {
    reset();
    assert(!MikuPan_InitShaders());
    setup_heat(5);
    for (int interlace : {0, 1}) {
        g_bInterlace = interlace;
        for (auto &frame : g_blur_frames) frame = {};
        next_id = 3;
        copies = 0;
        submitted.clear();
        // First draw fills history and uses a live copy. Second draw
        // samples the previous texture without refreshing the scratch map.
        for (int frame : {0, 1}) {
            g_blur_capture_slot = sys_wrk.count = frame;
            SubBlur(0, 57, 1, 180, 320, 112);
            assert(submitted.size() == unsigned(frame + 1));
            const Draw &d = submitted.back();
            assert(d.tex == unsigned(2 + frame) && d.depth == SCE_GXM_DEPTH_FUNC_ALWAYS);
            check_quad(d, 1, 57.f / 128);
            close(g_screen_copy_uv_scale[0], 1024.f / 791);
            close(g_screen_copy_uv_scale[1], 256.f / 224);
        }
        assert(copies == 3);
        SubBlur(2, 64, 1, 180, 320, 112);
        check_quad(submitted.back(), 136.f / 128, .5f);
        SubBlur(1, 64, 1, 270, 320, 112);
        const auto &rot = submitted.back();
        close(rot.v[0][8], 544.f / 960);
        close(rot.v[0][9], 960.f / 544);
        close(rot.v[0][4], 120.f / 128);
        assert(copies == 3);
    }

    submitted.clear();
    copies = 0;
    DrawDepthFocus(.25f, .75f);
    assert(copies == 1 && submitted.size() == 2);
    for (int i : {0, 1}) {
        const auto &d = submitted[i];
        assert(d.tex == 2 && d.depth == SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
        check_quad(d, 1, (i ? 80.f : 128.f) / 255, -544.f / (448 * 960));
        close(d.v[0][10], i ? .25f : .75f);
    }

    sceGsTex0 tex{};
    tex.TW = 10; tex.TH = 8; tex.TBP0 = 0x1a40;
    const auto *v = submitted[0].v[0];
    for (int mode : {6, 7}) {
        if (mode == 7) {
            g_ghost_frame = CurrentBlurCamera();
            g_ghost_frame.valid = true;
            g_ghost_frame.texture = 4;
            tex.TBP0 = 0x8c0;
            g_screen_copy_uv_scale[0] = g_screen_copy_uv_scale[1] = 99;
        }
        auto id = PrepareDeformSource(&tex, v, 6, nullptr, 0, MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM, true);
        assert(id == (mode == 6 ? 2u : 4u) && copies == 2 && g_uniforms.uFlags2[3] == mode);
        close(g_uniforms.uFramebufferUvScale[0], 1024.f / 791);
        close(g_uniforms.uFramebufferUvScale[1], 256.f / 224);
        MikuPan_BindTexture2DCached(id);
        MikuPan_ApplyHeatHazeTriangleState(MIKUPAN_DEPTH_ALWAYS, MIKUPAN_GPU_BLEND_NORMAL);
        verify_heat("heat_ghost_f");
    }

    contrast_passes = 0;
    SubContrast2(70, 70);
    assert(contrast_passes == 1 && copies == 2);
    for (int col : {0, 59, 128, 255}) {
        contrast_passes = 0;
        contrast_rgb = col;
        SubContrast3(col, 166);
        assert(contrast_passes == 2 && copies == 2);
    }
    g_heat_ready[FS_HEAT_PARTICLE_COLOR] = false;
    SubBlur(0, 57, 1, 180, 320, 112);
    check_quad(submitted.back(), 1, 57.f / 128);
    test_enemy_capture();
    test_clipped_grid();
    desktop::test_size();
    depth::test_queue();
}
#undef MIN
#undef MIKUPAN_PERF_SCOPE
#undef MIKUPAN_USE_GXM_BACKEND
#undef __vita__
} // namespace screen
