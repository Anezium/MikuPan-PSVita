// Regression coverage for the IG2 -> IG31 shared screen-copy snapshot.
// The production planner and CPU-colour harness come from test_vita_grid.cpp.
#include <vector>
#define main vita_grid_reference_main
#include "test_vita_grid.cpp"
#undef main

using GLsizeiptr = std::ptrdiff_t;
constexpr int GL_TRIANGLES = 0x0004;
constexpr int GL_TEXTURE0 = 0x84c0;
constexpr int GL_ARRAY_BUFFER = 0x8892;
constexpr int GL_ELEMENT_ARRAY_BUFFER = 0x8893;
constexpr int GL_UNSIGNED_SHORT = 0x1403;
constexpr int UNTEXTURED_COLOURED_SPRITE_SHADER = 20;
constexpr int COLOUR4_POSITION4 = 21;
constexpr int PERF_SECT_SPRITE_RENDER = 0;
#define MIKUPAN_PERF_SCOPE(section) (void)0

typedef enum MikuPan_GPUBlendMode
{
    MIKUPAN_GPU_BLEND_NORMAL = 0,
    MIKUPAN_GPU_BLEND_ADDITIVE,
    MIKUPAN_GPU_BLEND_SUBTRACTIVE,
    MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD,
    MIKUPAN_GPU_BLEND_FIXED_ALPHA,
    MIKUPAN_GPU_BLEND_FORCE_U32 = 0x7fffffff,
} MikuPan_GPUBlendMode;

typedef enum MikuPan_ScreenCopyScreenPosMode
{
    MIKUPAN_SCREEN_COPY_SCREEN_POS_NORMAL = 0,
    MIKUPAN_SCREEN_COPY_SCREEN_POS_MODULATE = 1,
    MIKUPAN_SCREEN_COPY_SCREEN_POS_RESOLVE = 2,
} MikuPan_ScreenCopyScreenPosMode;

struct MikuPan_PipelineInfo
{
    unsigned vao = 1;
    struct BufferRef { unsigned id = 1; } buffers[1];
    unsigned ibo = 2;
};
static MikuPan_PipelineInfo g_effect_pipeline;
static MikuPan_PipelineInfo *MikuPan_GetPipelineInfo(int) { return &g_effect_pipeline; }

static struct {
    int vertex_count;
    int depth_mode;
    MikuPan_GPUBlendMode blend_mode;
    float uv_min[2], uv_max[2], ndc_min[2], ndc_max[2];
} g_screen_copy_debug;
static unsigned g_review_scene_serial;

static std::vector<float> g_last_vertex_upload;
static void MikuPan_StreamUploadFull(int target, unsigned, GLsizeiptr size, const void *data)
{
    if (target != GL_ARRAY_BUFFER)
        return;
    g_last_vertex_upload.resize((size_t)size / sizeof(float));
    std::memcpy(g_last_vertex_upload.data(), data, (size_t)size);
}

static void MikuPan_SceneDrawWrite()
{
    MarkTextureWritten(scene);
}
static void MikuPan_TimedDrawArrays(int, int, int) { MikuPan_SceneDrawWrite(); }
static void MikuPan_TimedDrawElements(int, int, int, void *) { MikuPan_SceneDrawWrite(); }
extern "C" void MikuPan_VitaGpuDrawSolidTriangles(const float *, int) { MikuPan_SceneDrawWrite(); }
static bool MikuPan_GPUPrepareIndexedStream(size_t, size_t) { return true; }
extern "C" int MikuPan_VitaGpuMatchesSpriteUpload(int, const void *, size_t) { return 0; }
extern "C" int MikuPan_VitaGpuBlackReviewDraw(unsigned int, int, int) { return 0; }
static int MikuPan_GetShaderOverride() { return g_shader_override; }

static bool MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed() { return false; }
static void MikuPan_FlushTexturedSpriteBatch() {}
static void MikuPan_SetCurrentShaderProgram(int shader) { g_current_shader = shader; }
static void MikuPan_SetUniform1iToCurrentShader(int, const char *) {}
static void MikuPan_SetUniform2fToCurrentShader(float, float, const char *) {}
static void MikuPan_BindVAO(unsigned vao) { g_bound_vao = vao; }
static void MikuPan_ActiveTextureCached(int) {}
static void MikuPan_BindTexture2DCached(unsigned texture) { g_bound_tex[0] = texture; }
static void MikuPan_ApplyHeatHazeTriangleState(int, MikuPan_GPUBlendMode) {}
static void MikuPan_RestoreParticleTriangleState() {}
static void MikuPan_NormalizeTexturedTriangleDepths(float *, int) {}
static void MikuPan_NormalizeUntexturedTriangleDepths(float *, int) {}
static void MikuPan_PerfDrawCall() {}
static bool PhotoReviewDrawMatches(const float *, int) { return false; }
static bool SkipBlackReviewDraw(const float *, int, MikuPan_GPUBlendMode, int) { return false; }

#include "opt60_render.inc"

static void prime_ig2_deforms(const Quad &deform1, const Quad &deform2)
{
    reset();
    MikuPan_ScreenCopyPhaseBeginIg2();
    assert(copy(deform1) && full == 1 && crops == 0 && g_screen_copy_phase.valid);
    assert(g_screen_copy_phase.active_ig2 && g_screen_copy_phase.aura_bridge_valid);
    tracked(deform1);
    assert(copy(deform2) && full == 1 && crops == 0 && g_perf.copies_phase_reused == 1);
    tracked(deform2);
    MikuPan_ScreenCopyPhaseEnd();
}

using ContrastVertices = std::array<float, 6 * 12>;
static ContrastVertices contrast_vertices(float r, float g, float b, float a)
{
    static constexpr float pos[6][2] = {
        {-1.0f,  1.0f}, { 1.0f,  1.0f}, {-1.0f, -1.0f},
        {-1.0f, -1.0f}, { 1.0f,  1.0f}, { 1.0f, -1.0f},
    };
    ContrastVertices vertices{};
    for (int i = 0; i < 6; ++i)
    {
        float *v = vertices.data() + i * 12;
        v[0] = (pos[i][0] + 1.0f) * 0.5f;
        v[1] = (1.0f - pos[i][1]) * 0.5f;
        v[4] = r;
        v[5] = g;
        v[6] = b;
        v[7] = a;
        v[8] = pos[i][0];
        v[9] = pos[i][1];
        v[11] = 1.0f;
    }
    return vertices;
}

static void draw_contrast(const ContrastVertices &vertices)
{
    assert(MikuPan_TryCopyFreeScreenPosDraw(
        &tex, vertices.data(), 6, 0, MIKUPAN_GPU_BLEND_ADDITIVE,
        MIKUPAN_SCREEN_COPY_SCREEN_POS_MODULATE));
}

using AuraFan = std::array<float, 5 * 12>;
static AuraFan aura_fan(float alpha)
{
    static constexpr float xy[5][2] = {
        {0.0f, 0.0f}, {0.0f, 0.12f}, {0.12f, 0.0f}, {0.0f, -0.12f}, {-0.12f, 0.0f},
    };
    AuraFan fan{};
    for (int i = 0; i < 5; ++i)
    {
        float *v = fan.data() + i * 12;
        v[0] = 0.40f + xy[i][0] * 0.05f;
        v[1] = 0.42f + xy[i][1] * 0.05f;
        v[2] = 0.44f + xy[i][0] * 0.05f;
        v[3] = 0.46f + xy[i][1] * 0.05f;
        v[7] = i == 0 ? alpha : 0.0f;
        v[8] = xy[i][0];
        v[9] = xy[i][1];
        v[11] = 1.0f;
    }
    return fan;
}

static void draw_aura(AuraFan &fan,
                      MikuPan_GPUBlendMode blend = MIKUPAN_GPU_BLEND_ADDITIVE)
{
    static constexpr uint16_t fan_indices[12] = {
        0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 1,
    };
    g_last_vertex_upload.clear();
    MikuPan_RenderScreenCopyTriangles3DInternal(
        &tex, fan.data(), 5, 0, blend, MIKUPAN_SCREEN_COPY_REASON_AURA,
        fan_indices, 12);
    assert(g_last_vertex_upload.size() == fan.size());
}

static bool near_float(float a, float b)
{
    return std::fabs(a - b) <= 0.00001f;
}

static void assert_buffer_unmutated(const AuraFan &fan, const AuraFan &original)
{
    assert(std::memcmp(fan.data(), original.data(), fan.size() * sizeof(float)) == 0);
}

static float battle_contrast_scale()
{
    const float c = 70.0f / 128.0f;
    return 1.0f + c * c;
}

static ContrastVertices battle_contrast_vertices()
{
    const float c = 70.0f / 128.0f;
    return contrast_vertices(c, c, c, c);
}

static ContrastVertices localized_contrast_vertices()
{
    ContrastVertices vertices = battle_contrast_vertices();
    for (int i = 0; i < 6; ++i)
    {
        float *v = vertices.data() + i * 12;
        v[8] *= 0.05f;
        v[9] *= 0.05f;
    }
    return vertices;
}

static void prime_deforms_with_uniform_contrast()
{
    prime_ig2_deforms(quad(.10f, .15f), quad(.45f, .35f));
    draw_contrast(battle_contrast_vertices());
    assert(g_screen_copy_phase.aura_bridge_valid);
    assert(near_float(g_screen_copy_phase.aura_bridge_alpha_scale,
                      battle_contrast_scale()));
    assert(g_screen_copy_phase.aura_bridge_serial == g_textures[scene].write_serial);
}

static void contrast_carrying_bridge_battle()
{
    prime_deforms_with_uniform_contrast();
    const float scale = battle_contrast_scale();

    AuraFan first = aura_fan(0.5f);
    const AuraFan first_original = first;
    MikuPan_ScreenCopyPhaseBegin();
    draw_aura(first);
    assert(full == 1 && crops == 0);
    assert(g_perf.copies_phase_reused == 2);
    assert(near_float(g_last_vertex_upload[7], 0.5f * scale));
    for (int i = 1; i < 5; ++i)
        assert(g_last_vertex_upload[i * 12 + 7] == 0.0f);
    assert_buffer_unmutated(first, first_original);

    AuraFan second = aura_fan(0.9f);
    const AuraFan second_original = second;
    draw_aura(second);
    assert(full == 1 && crops == 0);
    assert(g_perf.copies_phase_reused == 3);
    assert(g_last_vertex_upload[7] == 1.0f);
    for (int i = 1; i < 5; ++i)
        assert(g_last_vertex_upload[i * 12 + 7] == 0.0f);
    assert_buffer_unmutated(second, second_original);
    MikuPan_ScreenCopyPhaseEnd();

    assert(g_perf.copy_reasons[grid] == 1);
    assert(g_perf.copy_reasons[MIKUPAN_SCREEN_COPY_REASON_AURA] == 0);
}

static void localized_uniform_contrast_breaks_bridge()
{
    prime_ig2_deforms(quad(.10f, .15f), quad(.45f, .35f));
    draw_contrast(localized_contrast_vertices());
    assert(!g_screen_copy_phase.aura_bridge_valid);
    assert(g_screen_copy_phase.aura_bridge_alpha_scale == 1.0f);

    AuraFan fan = aura_fan(0.5f);
    MikuPan_ScreenCopyPhaseBegin();
    draw_aura(fan);
    assert(full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 1);
    assert(near_float(g_last_vertex_upload[7], 0.5f));
    MikuPan_ScreenCopyPhaseEnd();
}

static void nonuniform_contrast_breaks_bridge()
{
    prime_ig2_deforms(quad(.10f, .15f), quad(.45f, .35f));
    draw_contrast(contrast_vertices(0.3f, 0.1f, 0.2f, 1.0f));
    assert(!g_screen_copy_phase.aura_bridge_valid);
    assert(g_screen_copy_phase.aura_bridge_alpha_scale == 1.0f);

    AuraFan fan = aura_fan(0.5f);
    const AuraFan original = fan;
    MikuPan_ScreenCopyPhaseBegin();
    draw_aura(fan);
    assert(full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 1);
    assert(near_float(g_last_vertex_upload[7], 0.5f));
    assert_buffer_unmutated(fan, original);
    MikuPan_ScreenCopyPhaseEnd();
    assert(g_perf.copy_reasons[MIKUPAN_SCREEN_COPY_REASON_AURA] == 1);
}

static void normal_aura_declines_scaled_bridge()
{
    prime_deforms_with_uniform_contrast();

    AuraFan fan = aura_fan(0.5f);
    const AuraFan original = fan;
    MikuPan_ScreenCopyPhaseBegin();
    draw_aura(fan, MIKUPAN_GPU_BLEND_NORMAL);
    assert(full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 1);
    assert(near_float(g_last_vertex_upload[7], 0.5f));
    assert(g_screen_copy_phase.aura_bridge_alpha_scale == 1.0f);
    assert_buffer_unmutated(fan, original);
    MikuPan_ScreenCopyPhaseEnd();
}

static void finder_declines_scaled_bridge()
{
    prime_deforms_with_uniform_contrast();

    AuraFan fan = aura_fan(0.5f);
    const Quad finder_quad = quad(0.0f, 0.0f, 1.0f);
    const auto finder = MIKUPAN_SCREEN_COPY_REASON_FINDER;

    MikuPan_ScreenCopyPhaseBegin();
    draw_aura(fan);
    assert(full == 1 && crops == 0 && g_perf.copies_phase_reused == 2);
    assert(g_screen_copy_phase.aura_bridge_alpha_scale > 1.29f);
    // Finder blur is a normal-blended fullscreen mask; it must never sample
    // the pre-contrast IG2 snapshot and darken the border around the lens.
    assert(copy(finder_quad, finder) && full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 2);
    assert(g_screen_copy_phase.aura_bridge_alpha_scale == 1.0f);
    tracked(finder_quad);
    MikuPan_ScreenCopyPhaseEnd();
    assert(g_perf.copy_reasons[finder] == 1);
}

static void fullscreen_noncontrast_breaks_scaled_bridge()
{
    prime_deforms_with_uniform_contrast();
    tracked(quad(0.0f, 0.0f, 1.0f));
    assert(!g_screen_copy_phase.aura_bridge_valid);
    assert(g_screen_copy_phase.aura_bridge_alpha_scale == 1.0f);

    AuraFan fan = aura_fan(0.5f);
    MikuPan_ScreenCopyPhaseBegin();
    draw_aura(fan);
    assert(full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 1);
    assert(near_float(g_last_vertex_upload[7], 0.5f));
    MikuPan_ScreenCopyPhaseEnd();
}

static void untracked_write_breaks_scaled_bridge()
{
    prime_deforms_with_uniform_contrast();
    MarkTextureWritten(scene);
    assert(g_screen_copy_phase.aura_bridge_valid); // detected at the IG31 boundary

    AuraFan fan = aura_fan(0.5f);
    MikuPan_ScreenCopyPhaseBegin();
    assert(!g_screen_copy_phase.valid && !g_screen_copy_phase.aura_bridge_valid);
    assert(g_screen_copy_phase.aura_bridge_alpha_scale == 1.0f);
    draw_aura(fan);
    assert(full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 1);
    assert(near_float(g_last_vertex_upload[7], 0.5f));
    MikuPan_ScreenCopyPhaseEnd();
}

static void photo_review_resets_scaled_bridge()
{
    prime_deforms_with_uniform_contrast();
    g_review_step = PHOTO_BASE;

    AuraFan fan = aura_fan(0.5f);
    MikuPan_ScreenCopyPhaseBegin();
    draw_aura(fan);
    assert(full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 1);
    assert(g_screen_copy_phase.aura_bridge_alpha_scale == 1.0f);
    assert(near_float(g_last_vertex_upload[7], 0.5f));
    MikuPan_ScreenCopyPhaseEnd();
    g_review_step = PHOTO_OFF;
}

static void ig2_ig31_coalescing()
{
    const Quad deform1 = quad(.10f, .15f);
    const Quad deform2 = quad(.45f, .35f);
    const Quad aura_quad = quad(.72f, .62f);
    const auto aura = MIKUPAN_SCREEN_COPY_REASON_AURA;

    prime_ig2_deforms(deform1, deform2);

    // Nothing but phase-owned haze writes happened between IG2 and IG31.
    // The aura must sample the original snapshot instead of forcing a third copy.
    MikuPan_ScreenCopyPhaseBegin();
    assert(copy(aura_quad, aura) && full == 1 && crops == 0 && g_perf.copies_phase_reused == 2);
    tracked(aura_quad);
    MikuPan_ScreenCopyPhaseEnd();
    assert(g_perf.copy_reasons[grid] == 1 && g_perf.copy_reasons[aura] == 0);

    // A write outside the phase breaks scene-serial continuity even when the
    // scratch texture itself is untouched. The next reader may use exact dirty-box
    // reuse, but it must never reuse the frozen phase snapshot.
    reset();
    MikuPan_ScreenCopyPhaseBegin();
    assert(copy(deform1) && full == 1 && g_screen_copy_phase.valid);
    tracked(deform1);
    MikuPan_ScreenCopyPhaseEnd();
    tracked(deform2); // Foreign scene write between IG2 and IG31.
    MikuPan_ScreenCopyPhaseBegin();
    const int reused_before = g_perf.copies_phase_reused;
    assert(copy(aura_quad, aura));
    assert(g_perf.copies_phase_reused == reused_before);
    MikuPan_ScreenCopyPhaseEnd();

    // Photo-review black/blur sources have their own copy contract. Even a
    // perfectly continuous IG2 snapshot must not bypass it in IG31.
    reset();
    MikuPan_ScreenCopyPhaseBegin();
    assert(copy(deform1) && full == 1 && g_screen_copy_phase.valid);
    tracked(deform1);
    MikuPan_ScreenCopyPhaseEnd();
    g_review_step = PHOTO_BASE;
    MikuPan_ScreenCopyPhaseBegin();
    assert(copy(aura_quad, aura));
    assert(g_perf.copies_phase_reused == 0);
    MikuPan_ScreenCopyPhaseEnd();
    g_review_step = PHOTO_OFF;
}

static void ig2_localized_particles_keep_bridge()
{
    const Quad deform1 = quad(.10f, .15f);
    const Quad deform2 = quad(.45f, .35f);
    const Quad aura_quad = quad(.72f, .62f);
    const Quad dust = quad(.28f, .70f, .025f);
    const auto aura = MIKUPAN_SCREEN_COPY_REASON_AURA;

    prime_ig2_deforms(deform1, deform2);
    tracked(dust); // EF_DUST-style late IG2 sprite: small, localized, tracked.
    assert(g_screen_copy_phase.aura_bridge_valid);
    assert(g_screen_copy_phase.aura_bridge_serial == g_textures[scene].write_serial);

    MikuPan_ScreenCopyPhaseBegin();
    assert(copy(aura_quad, aura) && full == 1 && crops == 0);
    assert(g_perf.copies_phase_reused == 2);
    tracked(aura_quad);
    MikuPan_ScreenCopyPhaseEnd();
    assert(g_perf.copy_reasons[grid] == 1 && g_perf.copy_reasons[aura] == 0);
}

static void ig2_fullscreen_write_breaks_bridge()
{
    const Quad deform1 = quad(.10f, .15f);
    const Quad deform2 = quad(.45f, .35f);
    const Quad aura_quad = quad(.72f, .62f);
    const auto aura = MIKUPAN_SCREEN_COPY_REASON_AURA;

    prime_ig2_deforms(deform1, deform2);
    tracked(quad(0.0f, 0.0f, 1.0f));
    assert(!g_screen_copy_phase.aura_bridge_valid);

    MikuPan_ScreenCopyPhaseBegin();
    assert(copy(aura_quad, aura) && full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 1); // only PARTS_DEFORM #2 reused
    tracked(aura_quad);
    MikuPan_ScreenCopyPhaseEnd();
    assert(g_perf.copy_reasons[grid] == 1 && g_perf.copy_reasons[aura] == 1);
}

static void ig2_untracked_write_breaks_bridge()
{
    const Quad deform1 = quad(.10f, .15f);
    const Quad deform2 = quad(.45f, .35f);
    const Quad aura_quad = quad(.72f, .62f);
    const auto aura = MIKUPAN_SCREEN_COPY_REASON_AURA;

    prime_ig2_deforms(deform1, deform2);
    MarkTextureWritten(scene); // mesh, clear, photo capture or new-frame write
    assert(g_screen_copy_phase.aura_bridge_valid); // detected conservatively at use time

    MikuPan_ScreenCopyPhaseBegin();
    assert(!g_screen_copy_phase.valid && !g_screen_copy_phase.aura_bridge_valid);
    assert(copy(aura_quad, aura) && full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 1);
    tracked(aura_quad);
    MikuPan_ScreenCopyPhaseEnd();
}

static void ig2_explicit_invalidation_breaks_bridge()
{
    const Quad deform1 = quad(.10f, .15f);
    const Quad deform2 = quad(.45f, .35f);
    const Quad aura_quad = quad(.72f, .62f);
    const auto aura = MIKUPAN_SCREEN_COPY_REASON_AURA;

    prime_ig2_deforms(deform1, deform2);
    MikuPan_ScreenCopyPhaseInvalidate();

    MikuPan_ScreenCopyPhaseBegin();
    assert(copy(aura_quad, aura) && full == 2 && crops == 0);
    assert(g_perf.copies_phase_reused == 1);
    tracked(aura_quad);
    MikuPan_ScreenCopyPhaseEnd();
}

static void damage_grid_refresh()
{
    const Quad a = quad(.12f, .22f), b = quad(.43f, .58f), screen = quad(0, 0, 1);
    constexpr auto warp = MIKUPAN_SCREEN_COPY_REASON_DEFORM;
    auto prepare = [&] {
        reset();
        MikuPan_ScreenCopyPhaseBeginIg2();
        assert(copy(a));
        tracked(a);
        assert(copy(b));
        tracked(b);
        assert(full == 1 && crops == 0 && colours[scene] != colours[scratch]);
    };
    prepare();
    assert(copy(screen, warp) && full == 1 && crops == 1);
    assert(colours[scene] == colours[scratch]);
    assert(!g_screen_copy_phase.aura_bridge_valid && g_screen_copy_reuse.partial);
    assert(g_perf.copy_reasons[warp] == 1);

    // More writes than the box budget. Check *all* tiles after merging.
    prepare();
    for (int i = 0; i < 13; ++i)
        tracked(quad(.13f + .035f * i, .53f - .03f * i));
    assert(copy(screen, warp) && full == 1 && crops == 1);
    assert(colours[scene] == colours[scratch]);

    prepare();
    assert(copy(quad(.80f, .8f), warp) && full == 1 && !crops);
    assert(g_perf.copies_skipped == 1);
    for (int scenario = 0; scenario < 6; ++scenario)
    {
        prepare();
        switch (scenario)
        {
            case 0: tracked(screen); break;
            case 1: MarkTextureWritten(scene); break;
            case 2: MarkTextureWritten(scratch); break;
            case 3: g_review_step = PHOTO_BLUR; break;
            case 4: MikuPan_ScreenCopyPhaseEnd(); break;
            case 5: MikuPan_ScreenCopyPhaseInvalidate(); break;
        }
        assert(copy(screen, warp) && full == 2 && crops == 0);
        assert(colours[scene] == colours[scratch]);
    }
    prepare();
    failures = 1;
    assert(copy(screen, warp) && crops == 1 && full == 2);
    assert(colours[scene] == colours[scratch]);
    prepare();
    failures = 2;
    assert(!copy(screen, warp) && !g_screen_copy_reuse.valid);
    assert(!g_screen_copy_phase.valid);
}

static void parts_deform_alone_stays_partial()
{
    const Quad deform = quad(.10f, .15f);

    reset();
    assert(copy(deform) && crops == 1 && full == 0);
    assert(!g_screen_copy_phase.valid && !g_screen_copy_phase.aura_bridge_valid);
    assert(g_screen_copy_reuse.partial);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (!std::strcmp(argv[1], "ig2")) ig2_ig31_coalescing();
    else if (!std::strcmp(argv[1], "contrast")) contrast_carrying_bridge_battle();
    else if (!std::strcmp(argv[1], "localizedcontrast")) localized_uniform_contrast_breaks_bridge();
    else if (!std::strcmp(argv[1], "nonuniform")) nonuniform_contrast_breaks_bridge();
    else if (!std::strcmp(argv[1], "normalaura")) normal_aura_declines_scaled_bridge();
    else if (!std::strcmp(argv[1], "finder")) finder_declines_scaled_bridge();
    else if (!std::strcmp(argv[1], "otherfullscreen")) fullscreen_noncontrast_breaks_scaled_bridge();
    else if (!std::strcmp(argv[1], "contrastuntracked")) untracked_write_breaks_scaled_bridge();
    else if (!std::strcmp(argv[1], "photoreview")) photo_review_resets_scaled_bridge();
    else if (!std::strcmp(argv[1], "particles")) ig2_localized_particles_keep_bridge();
    else if (!std::strcmp(argv[1], "fullscreen")) ig2_fullscreen_write_breaks_bridge();
    else if (!std::strcmp(argv[1], "untracked")) ig2_untracked_write_breaks_bridge();
    else if (!std::strcmp(argv[1], "invalidate")) ig2_explicit_invalidation_breaks_bridge();
    else if (!std::strcmp(argv[1], "partial")) parts_deform_alone_stays_partial();
    else if (!std::strcmp(argv[1], "damage")) damage_grid_refresh();
    else return 1;
    return 0;
}
