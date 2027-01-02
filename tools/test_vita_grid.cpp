// Compile the actual GXM copy decisions and the engine's exact-reuse logic.
// A tiny CPU colour surface per tile exposes stale or incomplete copies.
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define MIKUPAN_COPY_BOUNDS_NEON 1
#endif

#define __vita__ 1
#define MIKUPAN_VITA_GRID_TILE_COPY 1

constexpr unsigned kMaxTextures = 6, kMaxVaos = 3, kMaxBuffers = 4;
constexpr int kCopyReasonCount = 8, kRingSlots = 5, kRingSliceBytes = 8192;
constexpr unsigned scene = 1, scratch = 2, history = 3;
constexpr int HEAT_HAZE_SHADER = 9, UV4_COLOUR4_POSITION4 = 4, FS_POSTPROCESS_FAST = 12;
constexpr int MIKUPAN_GPU_TARGET_SCENE = 7;

struct Texture {
    bool used = true, is_tiled = true, repeat = false, is_depth = false, is_r8 = false;
    int width = 960, height = 544, last_nearest = 0;
    uint32_t write_serial = 0;
} g_textures[kMaxTextures];
struct Vao {
    bool used = true;
    int pipeline_type = UV4_COLOUR4_POSITION4;
    unsigned buffers[1] = {1}, ibo = 2;
} g_vaos[kMaxVaos];
struct Buffer {
    bool used = true, is_streaming = true;
    size_t size = 0;
} g_buffers[kMaxBuffers];
static unsigned char ring[kRingSlots * kRingSliceBytes];
static unsigned char *g_ring_base = ring, *g_buffer_data[kMaxBuffers];
static size_t g_ring_offset, g_frame_index;
static int g_target = MIKUPAN_GPU_TARGET_SCENE, g_current_shader = HEAT_HAZE_SHADER;
static int g_target_w = 960, g_target_h = 544, g_scene_w = 960, g_scene_h = 544;
static int g_logical_scene_w = 791, g_logical_scene_h = 448;
static int g_viewport[4] = {0, 0, 791, 448}, g_shader_override = -1;
static unsigned g_scene_color_id = scene, g_target_color_id = scene;
static unsigned g_bound_tex[1] = {scratch}, g_bound_vao = 1;
static bool g_in_scene = true, g_skip_draw, g_sampler_nearest_override;
static bool g_pending_clear_color, g_pending_clear_depth;
static int g_copy_reason;
static struct { int copy_tex_calls; } g_stats;
static struct { int copy_reasons[kCopyReasonCount], copies_skipped, copies_phase_reused; } g_perf;
struct ScopedCapture { ~ScopedCapture() {} };
#include "grid_types.inc"

static int crops, full, failures;
using Tiles = std::array<unsigned, 30 * 17>;
static Tiles colours[kMaxTextures];

static struct { bool copy, history_failed; } g_pipeline;
static unsigned planned, accepted;
static unsigned PlanGrid(unsigned dst,unsigned mode,unsigned n) {
    assert(dst==scratch);
    if (mode) assert((mode==2 || mode==6) && n>0);
    return planned=mode;
}
static void GridCopied(unsigned mode,bool ok) { accepted=ok ? mode : 0; }
static void MikuPan_VitaGridAbort(bool) { accepted=planned=0; }
static void FlushFinder() {}
static int BlitTexQuad(unsigned src, float u, float v, float r, float b, unsigned dst, int w, int h,
                       bool nearest, int shader = FS_POSTPROCESS_FAST, void *photo = nullptr,
                       const uint16_t *tiles = nullptr)
{
    assert(u == 0 && v == 0 && r == 1 && b == 1 && !nearest && !photo && shader == FS_POSTPROCESS_FAST);
    assert(src < kMaxTextures && dst == scratch && w == g_scene_w && h == g_scene_h);
    tiles ? ++crops : ++full;
    if (failures > 0) {
        --failures;
        return 0;
    }
    for (int y = 0; y < h; y += 32) {
        for (int x = 0; x < w; x += 32) {
            if (tiles) {
                bool hit = false;
                for (int i = 0; i < LastCopy::kMaxGridRects && tiles[4 * i + 2]; ++i) {
                    const uint16_t *r = tiles + 4 * i;
                    if (x >= r[0] && x <= r[2] && y >= r[1] && y <= r[3]) {
                        hit = true;
                        break;
                    }
                }
                if (!hit) continue;
            }
            const size_t tile = (y / 32) * 30 + x / 32;
            colours[dst][tile] = colours[src][tile];
        }
    }
    MarkTextureWritten(dst);
    return 1;
}
#include "grid_gpu.inc"

static constexpr float PS2_RESOLUTION_X_FLOAT = 640.f, PS2_CENTER_Y = 224.f;
static int g_screen_copy_w, g_screen_copy_h, mikupan_hidden_game_tick;
static unsigned g_screen_copy_texture = scratch, g_black_copy_serial, g_black_copy_texture;
static float g_screen_copy_uv_offset[2], g_screen_copy_uv_scale[2], g_screen_copy_content_uv_max[2];
static struct { struct { unsigned id; int width, height; } texture; } render_back_msaa = {{scene, 791, 448}};
enum { PHOTO_OFF, PHOTO_BASE, PHOTO_CONTRAST, PHOTO_DRAW_CONTRAST, PHOTO_DRAW_BASE, PHOTO_BLUR, PHOTO_DRAW_BLUR };
static int g_review_step;
struct sceGsTex0 { int TW = 10, TH = 8; unsigned src = scene; int TBP0 = 0x1a40; };
static sceGsTex0 tex;
static unsigned MikuPan_GetScreenCopySourceTexture(sceGsTex0 *t, bool = false) { return t->src; }
static bool MikuPan_EnsureScreenCopyTexture(int w, int h) { return w == g_scene_w && h == g_scene_h; }
static bool PhotoReviewBlackSource(sceGsTex0 *, int, const uint16_t *, MikuPan_ScreenCopySample,
                                   MikuPan_ScreenCopyReason, unsigned) { return false; }
static void MikuPan_GetPS2Viewport(int w, int h, float *x, float *y, float *vw, float *vh, float *s)
{
    *x = *y = 0;
    *vw = float(w);
    *vh = float(h);
    *s = 1;
}
#include "grid_draws.inc"

using Quad = std::array<float, 48>;
static const uint16_t indices[] = {0, 1, 2, 2, 1, 3};
static Quad quad(float x, float y, float side = .07f)
{
    Quad q{};
    for (int i = 0; i < 4; ++i) {
        float *p = q.data() + i * 12;
        p[0] = x + (i & 1) * side;
        p[1] = y + (i >> 1) * side;
        p[7] = 1;
        p[8] = 2 * p[0] - 1;
        p[9] = 1 - 2 * p[1];
        p[11] = 1;
    }
    return q;
}
static constexpr auto grid = MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM;
static constexpr auto both = MIKUPAN_SCREEN_COPY_SAMPLE_UV_AND_DST;
static int copy(const Quad &q, MikuPan_ScreenCopyReason reason = grid,
                MikuPan_ScreenCopySample sample = both, const uint16_t *idx = indices)
{
    return MikuPan_UpdateScreenCopyTextureIndexed(&tex, q.data(), 4, idx, 6, sample, reason);
}

static void reset(int w = 960, int h = 544)
{
    for (Texture &t : g_textures) {
        t = {};
        t.width = w;
        t.height = h;
    }
    g_scene_w = g_target_w = w;
    g_scene_h = g_target_h = h;
    g_last_copy = {};
    g_screen_copy_reuse = {};
    g_screen_copy_phase = {};
    g_review_step = PHOTO_OFF;
    g_stats = {};
    g_perf = {};
    g_copy_reason = 0;
    tex.src = scene;
    colours[scene].fill(1);
    colours[scratch].fill(0);
    colours[history].fill(3);
    MarkTextureWritten(scene);
    MarkTextureWritten(history);
    crops = full = failures = 0;
    g_buffers[1].size = sizeof(Quad);
    g_buffers[2].size = sizeof(indices);
    g_ring_offset = sizeof(Quad) + sizeof(indices);
    g_buffer_data[1] = ring;
    g_buffer_data[2] = ring + sizeof(Quad);
}

static void tracked(const Quad &q)
{
    const int track = MikuPan_ScreenCopyTrackBegin();
    assert(track);
    MarkTextureWritten(scene);
    const int tx = int(q[0] * g_scene_w) / 32, ty = int(q[1] * g_scene_h) / 32;
    ++colours[scene][ty * 30 + tx];
    MikuPan_ScreenCopyTrackEnd(track, q.data(), 4, 12, 8);
    if (g_screen_copy_reuse.dirty_count == 1)
        MikuPan_VitaGpuNoteGridWrite(1, 4, 6, g_screen_copy_reuse.dirty_box[0]);
}

static void pixels()
{
    // Full 960x544 colour and depth. D has an invalid value everywhere
    // outside the actual planner's tiles. Cross the two triangle diagonals.
    for (int mode : {2,6}) for (float corner : {0.f,.44f,.93f}) {
        reset();
        colours[scratch].fill(~0u);
        colours[scene].fill(1);
        assert(copy(quad(corner,corner),grid,mode==6 ? MIKUPAN_SCREEN_COPY_SAMPLE_GHOST : both));
        assert(accepted==unsigned(mode) && g_last_copy.partial);
        int touched=0, poison=0;
        constexpr unsigned n=960*544;
        static std::array<unsigned,n> main, slot, previous, scratch_pixels, depth, full, expected;
        for (unsigned j=0;j<n;++j) {
            unsigned x=j%960,y=j/960;
            main[j]=~0u;
            slot[j]=full[j]=(x*31+y*47)&255;
            previous[j]=(x*5+y)%256;
            depth[j]=(x+7*y)%239;
            scratch_pixels[j]=colours[scratch][y/32*30+x/32]==1 ? slot[j] : ~0u;
        }
        for (int y=0;y<544;++y) for (int x=0;x<960;++x) {
            const unsigned z=(x+7*y)%239, c=(x*5+y)%256;
            const float u=(x+.5f)/960.f-corner, v=(y+.5f)/544.f-corner;
            const unsigned j=y*960+x;
            unsigned reference=full[j];
            poison+=colours[scratch][y/32*30+x/32]==~0u;
            if (u>=0 && v>=0 && u<.07f && v<.07f && z>10 && (x+y)%7) {
                const int dx=x+(u+v<.07f ? 1 : -1);
                const int sx=dx<0 ? 0 : dx>959 ? 959 : dx;
                assert(colours[scratch][y/32*30+sx/32]==1);
                reference=full[y*960+sx];
                if (depth[j]>10) slot[j]=scratch_pixels[y*960+sx];
                ++touched;
            }
            const unsigned s5=std::lround(255*((reference/255.f)));
            expected[j]=(s5*71+c*57+64)/128;
            main[j]=(slot[j]*71+previous[j]*57+64)/128;
            assert(s5==slot[j] && previous[j]==c && depth[j]==z);
            if (depth[j]<117) main[j]^=127;
            if (z<117) expected[j]^=127;
        }
        assert(touched && poison && main==expected);
    }
    puts("A/B/C, poisoned tiles, both diagonals, warped UV, transparent samples, Z/DQ OK");
}

static void bounds()
{
    pixels();
    std::mt19937 gen(0x439921);
    std::uniform_real_distribution<float> origin(-.12f, .98f), offset(-.23f, .23f);
    uint16_t t[4];
    int accepted = 0;
    for (auto size : {std::pair{960,544}, std::pair{672,384}, std::pair{576,320}}) {
        const auto [w, h] = size;
        reset(w, h);
        for (int n = 0; n < 8000; ++n) {
            // Independent UV and screen coordinates. Include clipped geometry,
            // off-screen samples, multiple vector loads and scalar tails.
            const float ox = origin(gen), oy = origin(gen);
            const int count = 3 + int(gen() % 287);
            float points[289 * 12] = {};
            for (int i = 0; i < count; ++i) {
                float *p = points + 12 * i;
                p[0] = ox + offset(gen);
                p[1] = oy + offset(gen);
                p[8] = 2 * (ox + offset(gen)) - 1;
                p[9] = 1 - 2 * (oy + offset(gen));
                p[11] = 1;
            }
            float box[4];
            MikuPan_ScreenCopyFootprint(points, count, both, w, h, box);
            if (!GridReadTiles(t, box, w, h)) continue;
            ++accepted;
            assert(!(t[0] % 32 || t[1] % 32 || (t[2]+1) % 32 || (t[3]+1) % 32));
            assert(t[2] < w && t[3] < h && t[0] <= t[2] && t[1] <= t[3]);
            assert(4 * (t[2]-t[0]+1) * (t[3]-t[1]+1) <= 3 * w * h);
            for (int i = 0; i < count; ++i) {
                const float *p = points + i * 12;
                for (int axis = 0; axis < 2; ++axis) {
                    const int dim = axis ? h : w;
                    const double pos = axis ? (1.0-p[9])*0.5 : (1.0+p[8])*0.5;
                    for (double v : {pos, double(p[axis])}) {
                        const int a = int(std::floor(std::clamp(v, 0., 1.) * dim - 0.5));
                        // Include the bilinear footprint and one texel of raster slack.
                        assert(t[axis] <= std::max(a - 1, 0));
                        assert(t[axis+2] >= std::min(a + 2, dim - 1));
                    }
                }
            }
        }
        const float window[] = {.25f, .125f, .3f, .25f};
        const float invalid[][4] = {{0,0,1,1}, {0,0,0,1}, {.5f,0,.4f,1}, {NAN,0,.25f,.2f},
                                    {0,0,INFINITY,.1f}, {0,0,.2f,-1}, {-2,0,.4f,.1f}};
        for (const auto &box : invalid) assert(!GridReadTiles(t, box, w, h));
        assert(!GridReadTiles(t, nullptr, w, h));
        assert(!GridReadTiles(t, window, w-1, h));
        assert(!GridReadTiles(t, window, w, h-16));
        assert(!GridReadTiles(t, window, 8192, h));
    }
    assert(accepted > 18000);
    std::printf("Bounded both sample sets in %d crops across three sizes\n", accepted);
}

static void reuse()
{
    const Quad a = quad(.10f, .15f), b = quad(.75f, .84f);
    reset();
    assert(copy(a) && crops == 1 && !full && g_last_copy.partial);
    assert(planned==2 && accepted==2 && g_pipeline.copy);
    reset();
    assert(copy(a,grid,MIKUPAN_SCREEN_COPY_SAMPLE_GHOST) && accepted==6);
    assert(!MikuPan_VitaGpuCopyIsCurrent(scene,scratch));
    assert(!MikuPan_VitaGpuCopyIsCurrent(scene, scratch));
    assert(g_perf.copy_reasons[grid] == 1 && !g_copy_reason);
    assert(colours[scene] != colours[scratch]);
    // No serial change yet. Even then an ordinary request must fetch every tile.
    assert(MikuPan_GPUCopyTexture(scene, scratch, g_scene_w, g_scene_h));
    assert(full == 1 && colours[scene] == colours[scratch] && !g_last_copy.partial);
    assert(MikuPan_VitaGpuCopyIsCurrent(scene, scratch));
    assert(MikuPan_GPUCopyTexture(scene, scratch, g_scene_w, g_scene_h));
    assert(full == 1 && g_perf.copies_skipped == 1);
    assert(!MikuPan_GPUCopyTexture(scene, scene, g_scene_w, g_scene_h));
    assert(!MikuPan_GPUCopyTexture(scene, scratch, 0, g_scene_h));
    assert(!MikuPan_GPUCopyTexture(0, scratch, g_scene_w, g_scene_h));

    reset();
    assert(copy(a));
    tracked(a);
    assert(!g_last_copy.grid_serial && g_screen_copy_reuse.dirty_count == 1);
    assert(copy(b) && crops == 1 && full == 1 && !g_screen_copy_reuse.partial);
    assert(colours[scene] == colours[scratch] && g_screen_copy_reuse.dirty_count == 1);
    tracked(b);
    assert(copy(quad(.5f, .4f)) && full == 1 && crops == 1 && g_perf.copies_skipped == 1);
    assert(copy(a) && crops == 2 && g_screen_copy_reuse.partial);
    tracked(a);
    // A changed source under the same footprint needs a new, independent crop.
    assert(copy(a) && crops == 3 && !g_last_copy.grid_serial);
    tracked(a);
    MikuPan_ScreenCopyPhaseBegin();
    const auto aura = MIKUPAN_SCREEN_COPY_REASON_AURA;
    assert(copy(b, aura) && full == 2 && !g_screen_copy_phase.valid);
    assert(colours[scene] == colours[scratch]);
    tracked(b);
    assert(copy(a, aura) && full == 3 && g_screen_copy_phase.valid);
    tracked(a);
    const Tiles snapshot = colours[scratch];
    assert(copy(a, aura) && full == 3 && g_perf.copies_phase_reused == 1);
    assert(colours[scratch] == snapshot && snapshot != colours[scene]);
    MikuPan_ScreenCopyPhaseEnd();

    reset();
    assert(copy(quad(0,0,1)) && full == 1 && !crops);
    tracked(a);
    assert(g_last_copy.grid_serial == g_textures[scene].write_serial);
    assert(copy(a) && !crops && full == 2 && !g_last_copy.grid_serial);
    assert(colours[scene] == colours[scratch]);
    reset();
    assert(copy(a));
    tracked(a);
    MarkTextureWritten(scratch);
    assert(copy(b) && crops == 2 && !full);
    MarkTextureWritten(scene);
    assert(!MikuPan_ScreenCopyTrackBegin() && !g_screen_copy_reuse.valid);
}

static void fallback()
{
    const Quad a = quad(.2f, .18f), b = quad(.8f, .85f);
    reset();
    failures = 1;
    assert(copy(a) && crops == 1 && full == 1);
    assert(g_screen_copy_reuse.valid && !g_screen_copy_reuse.partial && colours[scratch] == colours[scene]);
    assert(!g_copy_reason && g_perf.copy_reasons[grid] == 1);
    reset();
    assert(copy(a));
    tracked(a);
    failures = 1;
    assert(!copy(b) && full == 1 && !g_screen_copy_reuse.valid);
    assert(copy(b) && crops == 2);
    tracked(b);
    failures = 2;
    assert(!copy(b) && !g_screen_copy_reuse.valid && !g_screen_copy_phase.valid);
    assert(!MikuPan_VitaGpuCopyIsCurrent(scene, scratch) && failures == 0);

    auto guard = [&](auto &field, auto value) {
        reset();
        auto old = field;
        field = value;
        assert(copy(a) && !crops && full == 1);
        field = old;
    };
    guard(g_skip_draw, true);
    guard(g_in_scene, false);
    guard(g_shader_override, 2);
    guard(g_sampler_nearest_override, true);
    guard(g_pending_clear_depth, true);
    guard(g_target, 3);
    guard(g_viewport[2], 640);
    guard(g_viewport[1], 12);
    guard(g_textures[scene].is_tiled, false);
    guard(g_textures[scratch].repeat, true);
    guard(g_textures[scratch].is_r8, true);
    guard(tex.src, history);
    guard(g_review_step, PHOTO_BASE);
    guard(g_screen_copy_phase.active, 1);
    reset();
    assert(copy(a, grid, both, nullptr) && !crops && full == 1);
    reset();
    assert(copy(a, grid, MIKUPAN_SCREEN_COPY_SAMPLE_ANY) && !crops && full == 1);
    reset();
    assert(copy(a, MIKUPAN_SCREEN_COPY_REASON_FINDER) && !crops && full == 1);
    reset();
    Quad near = a;
    near[11] = 0;
    assert(copy(near) && !crops && full == 1);
    reset();
    mikupan_hidden_game_tick = 1;
    assert(!copy(a) && !crops && !full);
}

// Feed the real IG31 dispatch a small ordered list. Only a terminal aura
// without a finder or an existing shared source may get a cropped copy.
constexpr int PMODE_FINDER = 1, INGAME_MODE_MENU = 2, EF_ENEFIRE = 1, EF_ENEOUT = 2;
constexpr int PL_FNDR_PK2_ADDRESS = 10, PL_LIFE_PK2_ADDRESS = 11;
static struct { int mode, hp, ap_timer; } plyr_wrk;
static struct { int plyr_hp; } info_wrk;
static struct { int movie_on; } ev_wrk;
static struct { int stts, mode; } ingame_wrk;
static struct { float red_bar; } new_inf;
static struct {
    int stts_dsp_flg, stts_fade_tmr, fndr_dsp_flg, fndr_fade_tmr, fndr_fade_alp, phot_shot;
} inf_dsp;
static int MikuPan_GetHostAddress(int a) { return a; }
static void SetSprFile(int) {}
static void SttsFade() {}
struct Effect { struct { unsigned char uc8[1]; } dat; };
static Effect ecm[4];
static int efzsort[] = {2, 0, 3, 1};
static int calls;
static void SetEneSeal(Effect *) {}
static void SetEneFire(Effect *)
{
    float fan[5 * 12] = {};
    constexpr uint16_t ib[] = {0,1,2, 0,2,3, 0,3,4, 0,4,1};
    for (int i = 0; i < 5; ++i) {
        float *p = fan + 12 * i;
        p[0] = .10f;
        p[1] = .15f;
        p[2] = .42f;
        p[3] = .41f;
        p[7] = 1.f;
        p[8] = -.45f + (i & 1) * .1f;
        p[9] = .52f + (i & 2) * .1f;
        p[11] = 1.f;
    }
    assert(MikuPan_UpdateScreenCopyTextureIndexed(&tex, fan, 5, ib, 12,
            MIKUPAN_SCREEN_COPY_SAMPLE_MAPPED_UV, MIKUPAN_SCREEN_COPY_REASON_AURA));
    for (int j : {0, 2}) {
        const int x = int((g_screen_copy_uv_offset[0] + fan[j] * g_screen_copy_uv_scale[0]) * g_scene_w);
        const int y = int((g_screen_copy_uv_offset[1] + fan[j+1] * g_screen_copy_uv_scale[1]) * g_scene_h);
        assert(colours[scratch][(y / 32) * 30 + x / 32] == 1);
    }
    const int track = MikuPan_ScreenCopyTrackBegin();
    MarkTextureWritten(scene);
    MikuPan_ScreenCopyTrackEnd(track, fan, 5, 12, 8);
    ++calls;
}
#include "grid_phase.inc"

static void aura()
{
    int allowed = 0;
    for (int i = 0; i < 2048; ++i) {
        plyr_wrk = {i & 1, 200, i & 2};
        ingame_wrk = {i & 32, (i & 64) ? INGAME_MODE_MENU : 0};
        ev_wrk.movie_on = i & 128;
        inf_dsp = {0, 0, (i >> 2) & 3, i & 16, (i & 256) ? 5 : 100, i & 512};
        const bool shared = InformationDispMayDrawFinder();
        InformationDispModeCtrl();
        assert(!inf_dsp.fndr_dsp_flg || shared);
        if (!shared) ++allowed;
    }
    assert(allowed > 0);
    for (int mask = 0; mask < 256; ++mask) {
        reset();
        calls = 0;
        plyr_wrk = {};
        inf_dsp = {};
        int fire = 0, last = 0;
        for (int i = 0; i < 4; ++i) {
            const int type = (mask >> (i*2)) & 3;
            ecm[efzsort[i]].dat.uc8[0] = static_cast<unsigned char>(type);
            fire += type == EF_ENEFIRE;
            if (type == EF_ENEFIRE || type == EF_ENEOUT) last = type;
        }
        MikuPan_ScreenCopyPhaseBegin();
        dispatch(4);
        const bool solo = fire == 1 && last == EF_ENEFIRE;
        assert(calls == fire && crops == int(solo) && full == int(fire && !solo));
        assert(bool(g_screen_copy_phase.valid) == (fire && !solo));
        assert(!g_screen_copy_phase.final_aura);
        MikuPan_ScreenCopyPhaseEnd();
    }
    for (int i = 1; i < 32; ++i) {
        reset();
        inf_dsp = {0, 0, i & 1, i & 2, 100, i & 4};
        plyr_wrk = {(i & 8) ? PMODE_FINDER : 0, 100, i & 16};
        ecm[efzsort[0]].dat.uc8[0] = EF_ENEFIRE;
        MikuPan_ScreenCopyPhaseBegin();
        dispatch(1);
        assert(!crops && full == 1 && g_screen_copy_phase.valid);
        assert(copy(quad(0,0,1), MIKUPAN_SCREEN_COPY_REASON_FINDER, MIKUPAN_SCREEN_COPY_SAMPLE_BLUR));
        assert(full == 1 && g_perf.copies_phase_reused == 1);
        MikuPan_ScreenCopyPhaseEnd();
    }
}

#include "ghost_vertices.inc"
int main(int argc, char **argv)
{
    for (unsigned mask : {0u, 1u<<19}) for (bool clipped : {false,true}) {
        ghost_pass(true,false,false,clipped,mask);
        ghost_pass(false,false,false,clipped,mask);
        ghost_pass(true,true,false,clipped,mask);
        ghost_pass(true,false,true,clipped,mask);
    }
    assert(argc == 2);
    if (!std::strcmp(argv[1], "bounds")) bounds();
    else if (!std::strcmp(argv[1], "reuse")) reuse();
    else if (!std::strcmp(argv[1], "fallback")) fallback();
    else if (!std::strcmp(argv[1], "aura")) aura();
    else return 1;
    return 0;
}
