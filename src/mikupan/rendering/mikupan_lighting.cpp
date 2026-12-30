#include "mikupan/mikupan_region.h"
#include "mikupan_renderer_internal.h"
#include "mikupan_pipeline.h"
#include "mikupan_gpu.h"
#include "mikupan/gameplay/mikupan_graph3d_compat.h"
#include "mikupan/mikupan_types.h"
#include "graphics/graph3d/sg_dat.h"
#include <string.h>


MIKUPAN_NAMESPACE_BEGIN

extern int loadbw_flg;

#define MIKUPAN_MAX_LIGHTS 3
#define MIKUPAN_MAX_SOURCE_LIGHTS 16

// Although the transport struct is packed, its vec4 fields all start on
// 16-byte boundaries. Keep the CPU instance aligned for vector helpers.
alignas(16) static MikuPan_LightData mikupan_light_data = {0};
#ifndef MIKUPAN_USE_GXM_BACKEND
static MikuPan_MaterialData mikupan_material_data = {
    {1.0f, 1.0f, 1.0f, 1.0f},
    {1.0f, 1.0f, 1.0f, 1.0f},
    {1.0f, 1.0f, 1.0f, 1.0f},
    {0.0f, 0.0f, 0.0f, 0.0f},
};
#endif

static int   g_raw_point_count = 0;
static int   g_raw_spot_count  = 0;
static float g_raw_point_pos[MIKUPAN_MAX_SOURCE_LIGHTS][4] = {0};
static float g_raw_spot_pos[MIKUPAN_MAX_SOURCE_LIGHTS][4] = {0};
static float g_raw_spot_dir[MIKUPAN_MAX_SOURCE_LIGHTS][4] = {0};
static float g_current_material_alpha = 1.0f;

// Positions and directions in mikupan_light_data depend on the draw-time
// view and the selected light IDs. Material colour, power and intensity are
// independent of both and may change in place between draws.
struct LightSelection
{
    int count = -1;
    int ids[MIKUPAN_MAX_LIGHTS] = {};
    unsigned missing = 0;

    void checkSources(const float (*positions)[4], int sources)
    {
        missing = 0;
        for (int i = 0; i < count; ++i)
            if (ids[i] < 0 || ids[i] >= sources || positions[ids[i]][3] == 0.0f)
                missing |= 1u << i;
    }

    int clearMissing(float (*diffuse)[4], float (*specular)[4], float (*power)[4],
                     float (*intensity)[4] = nullptr) const
    {
        int slots = count;
        for (int i = count - 1; i >= 0; --i)
        {
            if (!(missing & (1u << i))) continue;
            memset(diffuse[i], 0, sizeof(vec4));
            memset(specular[i], 0, sizeof(vec4));
            power[i][0] = 0;
            if (intensity) intensity[i][0] = intensity[i][1] = 0;
            if (i + 1 == slots) --slots;
        }
        return slots;
    }

    bool changed(int slots, const int *lnum)
    {
        bool update = count != slots;
        count = slots;
        for (int i = 0; i < slots; ++i)
        {
            const int id = lnum ? lnum[i] : i;
            update |= ids[i] != id;
            ids[i] = id;
        }
        return update;
    }
};

static LightSelection g_view_points, g_view_spots;
static vec3 g_parallel_eye, g_parallel_direction[MIKUPAN_MAX_LIGHTS];
static int g_parallel_count;
static bool g_parallel_dirty;

#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
// Optional private backend entry point. Standalone lighting builds still
// submit complete blocks through the public buffer API.
extern "C" void MikuPan_GxmUpdateBakedLights(const MikuPan_LightData *data,
                                             bool lights, bool spots, bool alpha) __attribute__((weak));

// Only this file writes mikupan_light_data. Retain the last baked inputs,
// never a pointer into the scratchpad. Selection and view invalidation are
// checked separately. Compare the authored lanes only (unused W is scratch).
struct BakedLightInputs
{
    int parallel = -1;
    int monochrome;
    float ambient[4];
    struct Colors { float diffuse[3][4], specular[3][4]; } par, point, spot;
    float pointPower[3], spotPower[3], cone[3], reciprocal[3];

    static bool update(float *dst, const float *src, size_t bytes)
    {
        if (!memcmp(dst, src, bytes)) return false;
        memcpy(dst, src, bytes);
        return true;
    }

    static bool colors(Colors &dst, const float (*diffuse)[4], const float (*specular)[4],
                       int slots, bool alpha = false)
    {
        bool changed = false;
        for (int i = 0; i < slots; ++i)
        {
            if (alpha && !i)
            {
                changed |= update(dst.diffuse[i], diffuse[i], sizeof(vec4));
                changed |= update(dst.specular[i], specular[i], sizeof(vec4));
            }
            else
            {
                changed |= update(dst.diffuse[i], diffuse[i], sizeof(vec3));
                changed |= update(dst.specular[i], specular[i], sizeof(vec3));
            }
        }
        return changed;
    }
};
static BakedLightInputs g_baked;
#endif

void MikuPan_InvalidateLightView(void)
{
    g_view_points.count = g_view_spots.count = -1;
    g_parallel_dirty = true;
}

static int MikuPan_ClampLightCount(int count)
{
    if (count < 0)
    {
        return 0;
    }

    return count > MIKUPAN_MAX_LIGHTS ? MIKUPAN_MAX_LIGHTS : count;
}

static int MikuPan_ClampSourceLightCount(int count)
{
    if (count < 0)
    {
        return 0;
    }

    return count > MIKUPAN_MAX_SOURCE_LIGHTS ? MIKUPAN_MAX_SOURCE_LIGHTS : count;
}

static int MikuPan_SgLightIsEnabled(const SgLIGHT *light)
{
    return light != NULL && light->Enable == 0 && light->SEnable == 0;
}

void MikuPan_OnSgSetPointLights(SgLIGHT *lights, int num)
{
    g_view_points.count = -1;
    ++MikuPan_SgLightEpoch;
    // Both view-copy helpers check the source count. Only disabled rows
    // inside that range need clearing when the source list is replaced.
    g_raw_point_count = lights ? MikuPan_ClampSourceLightCount(num) : 0;

    if (lights == NULL || num <= 0)
    {
        return;
    }

    /* SgSetPointLights() may run before the renderer has the draw-time WorldView matrix
     * for the object/material being uploaded. Geometry is transformed when baked lighting
     * is sent to the native renderer instead!
     */
    for (int i = 0; i < g_raw_point_count; i++)
    {
        if (!MikuPan_SgLightIsEnabled(&lights[i]))
        {
            memset(g_raw_point_pos[i], 0, sizeof(g_raw_point_pos[i]));
            continue;
        }

        g_raw_point_pos[i][0] = lights[i].pos[0];
        g_raw_point_pos[i][1] = lights[i].pos[1];
        g_raw_point_pos[i][2] = lights[i].pos[2];
        g_raw_point_pos[i][3] = 1.0f;
    }
}

void MikuPan_OnSgSetSpotLights(SgLIGHT *lights, int num)
{
    g_view_spots.count = -1;
    ++MikuPan_SgLightEpoch;
    g_raw_spot_count = lights ? MikuPan_ClampSourceLightCount(num) : 0;

    if (lights == NULL || num <= 0)
    {
        return;
    }

    for (int i = 0; i < g_raw_spot_count; i++)
    {
        if (!MikuPan_SgLightIsEnabled(&lights[i]))
        {
            memset(g_raw_spot_pos[i], 0, sizeof(g_raw_spot_pos[i]));
            memset(g_raw_spot_dir[i], 0, sizeof(g_raw_spot_dir[i]));
            continue;
        }

        g_raw_spot_pos[i][0] = lights[i].pos[0];
        g_raw_spot_pos[i][1] = lights[i].pos[1];
        g_raw_spot_pos[i][2] = lights[i].pos[2];
        g_raw_spot_pos[i][3] = 1.0f;

        g_raw_spot_dir[i][0] = lights[i].direction[0];
        g_raw_spot_dir[i][1] = lights[i].direction[1];
        g_raw_spot_dir[i][2] = lights[i].direction[2];
        g_raw_spot_dir[i][3] = 0.0f;
    }
}

static float MikuPan_Ps2ColorToUnit(float color)
{
    // VU lighting is accumulated/clamped in a 0..255 color bus. The shader
    // keeps that as normalized 0..1, then applies the GS MODULATE 255/128
    // scale when combining with the texture.
    return color / 255.0f;
}

static float MikuPan_Ps2AlphaToUnit(float alpha)
{
    if (alpha <= 0.0f)
    {
        return 0.0f;
    }

    if (alpha >= 128.0f)
    {
        return 1.0f;
    }

    return alpha / 128.0f;
}

float MikuPan_GetCurrentMaterialAlpha(void)
{
    return g_current_material_alpha;
}

int MikuPan_IsCurrentMaterialFullyTransparent(void)
{
    return g_current_material_alpha <= (1.0f / 255.0f);
}

static void MikuPan_CopyVec4(float dst[4], const float src[4])
{
    dst[0] = src[0];
    dst[1] = src[1];
    dst[2] = src[2];
    dst[3] = src[3];
}

static void MikuPan_ApplyBlackWhiteColor(float color[4])
{
    if (loadbw_flg == 0)
    {
        return;
    }

    const float gray = (color[0] + color[1] + color[2]) / 3.0f;
    color[0] = gray;
    color[1] = gray;
    color[2] = gray;
}

static void MikuPan_CopyBakedColorVec4(float dst[4], const float src[4], bool has_alpha = true)
{
    dst[0] = MikuPan_Ps2ColorToUnit(src[0]);
#ifdef __vita__
    // Many materials have identical colour components. Divide once in
    // that case, preserving the original division and greyscale rounding.
    unsigned int rgb[3];
    memcpy(rgb, src, sizeof(rgb));
    if (rgb[0] == rgb[1] && rgb[0] == rgb[2])
    {
        dst[1] = dst[2] = dst[0];
    }
    else
#endif
    {
        dst[1] = MikuPan_Ps2ColorToUnit(src[1]);
        dst[2] = MikuPan_Ps2ColorToUnit(src[2]);
    }
    dst[3] = has_alpha ? MikuPan_Ps2ColorToUnit(src[3]) : 0.0f;
    MikuPan_ApplyBlackWhiteColor(dst);
}

static void MikuPan_CopyBakedColorMatrix(float dst[MIKUPAN_MAX_LIGHTS][4],
                                         const float (*src)[4],
                                         int slot_count, bool first_has_alpha = false)
{
    const int count = src ? MikuPan_ClampLightCount(slot_count) : 0;
    for (int i = 0; i < count; ++i)
#ifdef __vita__
        // SetMaterialData only writes RGB except for parallel slot zero.
        // The unused W may still contain part of an older scratchpad packet.
        MikuPan_CopyBakedColorVec4(dst[i], src[i], first_has_alpha && i == 0);
#else
        MikuPan_CopyBakedColorVec4(dst[i], src[i]);
    (void)first_has_alpha;
#endif
    if (count < MIKUPAN_MAX_LIGHTS)
        memset(dst + count, 0, sizeof(dst[0]) * (MIKUPAN_MAX_LIGHTS - count));
}

static void MikuPan_CopySelectedPositionView(float dst[MIKUPAN_MAX_LIGHTS][4],
                                             const float src[MIKUPAN_MAX_SOURCE_LIGHTS][4],
                                             int src_count,
                                             const int lnum[MIKUPAN_MAX_LIGHTS],
                                             int slot_count)
{
    memset(dst, 0, sizeof(float[MIKUPAN_MAX_LIGHTS][4]));
    slot_count = MikuPan_ClampLightCount(slot_count);

    for (int i = 0; i < slot_count; i++)
    {
        int src_idx = lnum != NULL ? lnum[i] : i;

        if (src_idx < 0 || src_idx >= src_count || src[src_idx][3] == 0.0f)
        {
            continue;
        }

        vec4 posWS = {src[src_idx][0], src[src_idx][1], src[src_idx][2], 1.0f};
        vec4 posVS;
        glm_mat4_mulv(WorldView, posWS, posVS);
        MikuPan_CopyVec4(dst[i], posVS);
        dst[i][3] = 1.0f;
    }
}

static void MikuPan_CopySelectedDirectionView(float dst[MIKUPAN_MAX_LIGHTS][4],
                                             const float src[MIKUPAN_MAX_SOURCE_LIGHTS][4],
                                             int src_count,
                                             const int lnum[MIKUPAN_MAX_LIGHTS],
                                             int slot_count)
{
    mat3 view3;

    memset(dst, 0, sizeof(float[MIKUPAN_MAX_LIGHTS][4]));
    slot_count = MikuPan_ClampLightCount(slot_count);
    if (!slot_count) return;
    glm_mat4_pick3(WorldView, view3);

    for (int i = 0; i < slot_count; i++)
    {
        int src_idx = lnum != NULL ? lnum[i] : i;

        if (src_idx < 0 || src_idx >= src_count)
        {
            continue;
        }

        vec4 dirWS = {src[src_idx][0], src[src_idx][1], src[src_idx][2], 0.0f};
        vec4 dirVS = {};
        glm_mat3_mulv(view3, dirWS, dirVS);
        glm_vec3_normalize(dirVS);
        MikuPan_CopyVec4(dst[i], dirVS);
        dst[i][3] = 0.0f;
    }
}

static void MikuPan_CopyBakedPower(float dst[MIKUPAN_MAX_LIGHTS][4],
                                   const float src[4],
                                   int slot_count)
{
    // Setup clears the entire uniform block. Only X is ever populated.
    const int count = src ? MikuPan_ClampLightCount(slot_count) : 0;
    for (int i = 0; i < MIKUPAN_MAX_LIGHTS; ++i)
        dst[i][0] = i < count ? src[i] : 0.0f;
}

static void MikuPan_CopySpotIntens(float dst[MIKUPAN_MAX_LIGHTS][4],
                                   const float intens[4],
                                   const float intens_b[4],
                                   int slot_count)
{
    const int count = intens && intens_b ? MikuPan_ClampLightCount(slot_count) : 0;
    for (int i = 0; i < MIKUPAN_MAX_LIGHTS; ++i)
    {
        dst[i][0] = i < count ? intens[i] : 0.0f;
        dst[i][1] = i < count ? intens_b[i] : 0.0f;
    }
}

static void MikuPan_UploadLightData(void)
{
    MikuPan_PipelineInfo *p = MikuPan_GetPipelineInfo(LIGHTING_DATA);
    MikuPan_GPUUpdateUniformCPUBuffer(
        p->buffers[0].id, sizeof(MikuPan_LightData), &mikupan_light_data);
}

// Furniture sets SG lights directly. Own the XYZ inputs so a later camera
// change can rebuild both vectors even after the caller's lights expire.
template <typename Light>
static void MikuPan_SetParallelSource(const float *eye, const Light *lights, int count)
{
    const int slots = lights ? MikuPan_ClampLightCount(count) : 0;
    // SetMyLight registers these same vectors immediately after scene setup.
    // A view change still forces a rebuild even for identical source data.
    if (!g_parallel_dirty && slots == g_parallel_count &&
        (!slots || !memcmp(g_parallel_eye, eye, sizeof(vec3))))
    {
        int i = 0;
        while (i < slots && !memcmp(g_parallel_direction[i], lights[i].direction, sizeof(vec3)))
            ++i;
        if (i == slots)
            return;
    }
    g_parallel_count = slots;
    if (g_parallel_count)
        memcpy(g_parallel_eye, eye, sizeof(vec3));
    for (int i = 0; i < g_parallel_count; ++i)
        memcpy(g_parallel_direction[i], lights[i].direction, sizeof(vec3));
    g_parallel_dirty = true;
}

void MikuPan_OnSgSetInfiniteLights(const float *eye, const SgLIGHT *lights, int num)
{
    MikuPan_SetParallelSource(eye, lights, num);
}

static void MikuPan_UpdateParallelView()
{
    g_parallel_dirty = false;
    if (!g_parallel_count)
    {
        memset(mikupan_light_data.uParDir, 0, sizeof(mikupan_light_data.uParDir));
        memset(mikupan_light_data.uParHalfway, 0, sizeof(mikupan_light_data.uParHalfway));
        return;
    }
    mat3 view3;
    glm_mat4_pick3(WorldView, view3);
    vec3 eye = {-g_parallel_eye[0], -g_parallel_eye[1], -g_parallel_eye[2]};
    glm_vec3_normalize(eye);
    vec3 view_eye;
    glm_mat3_mulv(view3, eye, view_eye);
    glm_vec3_normalize(view_eye);
    for (int i = 0; i < g_parallel_count; ++i)
    {
        float *dir = mikupan_light_data.uParDir[i];
        float *halfway = mikupan_light_data.uParHalfway[i];
        glm_mat3_mulv(view3, g_parallel_direction[i], dir);
        glm_vec3_normalize(dir);
        glm_vec3_add(view_eye, dir, halfway);
        glm_vec3_normalize(halfway);
        dir[3] = halfway[3] = 1.0f;
    }
    for (int i = g_parallel_count; i < MIKUPAN_MAX_LIGHTS; ++i)
    {
        memset(mikupan_light_data.uParDir[i], 0, sizeof(vec4));
        memset(mikupan_light_data.uParHalfway[i], 0, sizeof(vec4));
    }
}

void MikuPan_SetupAmbientLighting(const LIGHT_PACK *lp, float *eyevec)
{
    ++MikuPan_SgLightEpoch;
    MikuPan_InvalidateLightView();
#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
    g_baked.parallel = -1;
#endif
    memset(&mikupan_light_data, 0, sizeof(mikupan_light_data));
    g_raw_point_count = 0;
    g_raw_spot_count = 0;
    mikupan_light_data.uMaterialAlpha[0] = 1.0f;
    g_current_material_alpha = 1.0f;

    // Scene ambient.
    mikupan_light_data.uAmbient[0] = lp->ambient[0];
    mikupan_light_data.uAmbient[1] = lp->ambient[1];
    mikupan_light_data.uAmbient[2] = lp->ambient[2];
    mikupan_light_data.uAmbient[3] = lp->ambient[3];
    MikuPan_ApplyBlackWhiteColor(mikupan_light_data.uAmbient);

    mat3 view3;
    glm_mat4_pick3(WorldView, view3);

    const int parCount = MikuPan_ClampLightCount(lp->parallel_num);
    MikuPan_SetParallelSource(eyevec, lp->parallel, parCount);
    MikuPan_UpdateParallelView();
    mikupan_light_data.uParCount[0] = parCount;
    for (int i = 0; i < parCount; ++i)
    {
        mikupan_light_data.uParDiffuse[i][0] = lp->parallel[i].diffuse[0];
        mikupan_light_data.uParDiffuse[i][1] = lp->parallel[i].diffuse[1];
        mikupan_light_data.uParDiffuse[i][2] = lp->parallel[i].diffuse[2];
        mikupan_light_data.uParDiffuse[i][3] = lp->parallel[i].diffuse[3];
        MikuPan_ApplyBlackWhiteColor(mikupan_light_data.uParDiffuse[i]);

        // light_pack carries no separate specular field for parallel lights;
        // gra3d.c:1083 mirrors specular = diffuse on the SgLIGHT side, so
        // match that convention here.
        MikuPan_CopyVec4(mikupan_light_data.uParSpecular[i], mikupan_light_data.uParDiffuse[i]);
    }

    // Point lights.
    int pointCount = MikuPan_ClampLightCount(lp->point_num);
    g_raw_point_count = pointCount;
    mikupan_light_data.uPointCount[0] = pointCount;

    for (int i = 0; i < pointCount; i++)
    {
        vec4 posWS = {lp->point[i].pos[0], lp->point[i].pos[1],
                      lp->point[i].pos[2], 1.0f};
        vec4 posVS;
        glm_mat4_mulv(WorldView, posWS, posVS);

        mikupan_light_data.uPointPos[i][0] = posVS[0];
        mikupan_light_data.uPointPos[i][1] = posVS[1];
        mikupan_light_data.uPointPos[i][2] = posVS[2];
        mikupan_light_data.uPointPos[i][3] = 1.0f;
        g_raw_point_pos[i][0] = posWS[0];
        g_raw_point_pos[i][1] = posWS[1];
        g_raw_point_pos[i][2] = posWS[2];
        g_raw_point_pos[i][3] = 1.0f;

        mikupan_light_data.uPointDiffuse[i][0] = lp->point[i].diffuse[0];
        mikupan_light_data.uPointDiffuse[i][1] = lp->point[i].diffuse[1];
        mikupan_light_data.uPointDiffuse[i][2] = lp->point[i].diffuse[2];
        mikupan_light_data.uPointDiffuse[i][3] = lp->point[i].diffuse[3];
        MikuPan_ApplyBlackWhiteColor(mikupan_light_data.uPointDiffuse[i]);

        // Specular = diffuse, mirroring gra3d.c:1101.
        MikuPan_CopyVec4(mikupan_light_data.uPointSpecular[i], mikupan_light_data.uPointDiffuse[i]);

        mikupan_light_data.uPointPower[i][0] = lp->point[i].power;
    }

    // Spot lights.
    int spotCount = MikuPan_ClampLightCount(lp->spot_num);
    g_raw_spot_count = spotCount;
    mikupan_light_data.uSpotCount[0] = spotCount;

    for (int i = 0; i < spotCount; i++)
    {
        vec4 posWS = {lp->spot[i].pos[0], lp->spot[i].pos[1],
                      lp->spot[i].pos[2], 1.0f};
        vec4 posVS;
        glm_mat4_mulv(WorldView, posWS, posVS);

        mikupan_light_data.uSpotPos[i][0] = posVS[0];
        mikupan_light_data.uSpotPos[i][1] = posVS[1];
        mikupan_light_data.uSpotPos[i][2] = posVS[2];
        mikupan_light_data.uSpotPos[i][3] = 1.0f;
        g_raw_spot_pos[i][0] = posWS[0];
        g_raw_spot_pos[i][1] = posWS[1];
        g_raw_spot_pos[i][2] = posWS[2];
        g_raw_spot_pos[i][3] = 1.0f;

        vec4 dirWS = {lp->spot[i].direction[0], lp->spot[i].direction[1],
                      lp->spot[i].direction[2], lp->spot[i].direction[3]};
        vec4 dirVS = {};
        glm_mat3_mulv(view3, dirWS, dirVS);
        glm_vec3_normalize(dirVS);

        mikupan_light_data.uSpotDir[i][0] = dirVS[0];
        mikupan_light_data.uSpotDir[i][1] = dirVS[1];
        mikupan_light_data.uSpotDir[i][2] = dirVS[2];
        mikupan_light_data.uSpotDir[i][3] = 1.0f;
        g_raw_spot_dir[i][0] = dirWS[0];
        g_raw_spot_dir[i][1] = dirWS[1];
        g_raw_spot_dir[i][2] = dirWS[2];
        g_raw_spot_dir[i][3] = 0.0f;

        mikupan_light_data.uSpotDiffuse[i][0] = lp->spot[i].diffuse[0];
        mikupan_light_data.uSpotDiffuse[i][1] = lp->spot[i].diffuse[1];
        mikupan_light_data.uSpotDiffuse[i][2] = lp->spot[i].diffuse[2];
        mikupan_light_data.uSpotDiffuse[i][3] = lp->spot[i].diffuse[3];
        MikuPan_ApplyBlackWhiteColor(mikupan_light_data.uSpotDiffuse[i]);

        // Specular = diffuse, mirroring gra3d.c:1122.
        MikuPan_CopyVec4(mikupan_light_data.uSpotSpecular[i], mikupan_light_data.uSpotDiffuse[i]);

        mikupan_light_data.uSpotPower[i][0] = lp->spot[i].power;//1250

        // Cone gate parameters. Match SgSetSpotLights (sglight.c:914):
        //   intens   = cos²(half-angle), the inner-cone threshold
        //   intens_b = 1/(1 - intens), the per-spot reciprocal used by
        //              asm_CalcSpotLight (sglight.c:1125-1127) to normalize
        //              cone² ∈ [intens..1] back to a 0..1 falloff ramp.
        // Use the same degenerate-width guard as SgSetSpotLights so
        // narrow beams survive the transition to the first baked material.
        float intens = lp->spot[i].intens;
        if (!__builtin_isfinite(intens))
            intens = 1.0f;
        const float width = 1.0f - intens;
        const float intens_b = width > 1e-6f ? 1.0f / width : 0.0f;
        mikupan_light_data.uSpotIntens[i][0] = intens;
        mikupan_light_data.uSpotIntens[i][1] = intens_b;
    }

    MikuPan_UploadLightData();
}

void MikuPan_SetBakedLighting(int parallel_count,
                              const sceVu0FVECTOR parallel_ambient,
                              const float (*parallel_dcolor)[4],
                              const float (*parallel_scolor)[4],
                              int point_group_count,
                              const int point_lnum[3],
                              const float (*point_dcolor)[4],
                              const float (*point_scolor)[4],
                              const sceVu0FVECTOR point_btimes,
                              int spot_group_count,
                              const int spot_lnum[3],
                              const float (*spot_dcolor)[4],
                              const float (*spot_scolor)[4],
                              const sceVu0FVECTOR spot_btimes,
                              const sceVu0FVECTOR spot_intens,
                              const sceVu0FVECTOR spot_intens_b)
{
    g_current_material_alpha = parallel_dcolor != NULL
        ? MikuPan_Ps2AlphaToUnit(parallel_dcolor[0][3])
        : 1.0f;
#ifdef __vita__
    // The hidden mesh walk still rejects transparent materials and warms the
    // same caches. No draw consumes the transformed lights. DiscardSkippedTick
    // invalidates the upload shortcut before the first visible material.
    if (mikupan_hidden_game_tick)
        return;
#endif
    int parCount = MikuPan_ClampLightCount(parallel_count);
    const bool parallelChanged = g_parallel_dirty;
    if (parallelChanged)
        MikuPan_UpdateParallelView();
    int pointSlots = point_group_count > 0 ? MIKUPAN_MAX_LIGHTS : 0;
#ifdef __vita__
    // Ignore W and both signs of zero. Integer tests avoid a chain of
    // VFP comparisons and preserve nonzero and nonfinite contributions.
    const auto activeSlots = [](const float (*diffuse)[4], const float (*specular)[4]) {
        for (int i = MIKUPAN_MAX_LIGHTS - 1; i >= 0; --i)
        {
            unsigned d[3] = {}, s[3] = {};
            if (diffuse) memcpy(d, diffuse[i], sizeof(d));
            if (specular) memcpy(s, specular[i], sizeof(s));
            if ((d[0] | d[1] | d[2] | s[0] | s[1] | s[2]) & 0x7fffffffu)
                return i + 1;
        }
        return 0;
    };
    if (pointSlots)
        pointSlots = activeSlots(point_dcolor, point_scolor);
#endif
    int spotSlots = spot_group_count > 0 ? MIKUPAN_MAX_LIGHTS : 0;
#ifdef __vita__
    if (spotSlots)
        spotSlots = activeSlots(spot_dcolor, spot_scolor);
#endif

    const bool pointsChanged = g_view_points.changed(pointSlots, point_lnum);
    const bool spotsChanged = g_view_spots.changed(spotSlots, spot_lnum);
    bool updateAmbient = parallel_ambient != NULL;
    bool updateParallel = parCount || mikupan_light_data.uParCount[0];
    bool updatePoints = pointSlots || mikupan_light_data.uPointCount[0];
    bool updateSpots = spotSlots || mikupan_light_data.uSpotCount[0];
#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
    // The usual SG path supplies every active array. Partial packets keep
    // the original null handling and invalidate reuse for the next draw.
    bool fullUpdate = true;
    const bool alphaChanged = memcmp(&g_current_material_alpha, mikupan_light_data.uMaterialAlpha,
                                     sizeof(float)) != 0;
    if (parallel_ambient && (!parCount || (parallel_dcolor && parallel_scolor)) &&
        (!pointSlots || (point_dcolor && point_scolor && point_btimes)) &&
        (!spotSlots || (spot_dcolor && spot_scolor && spot_btimes && spot_intens && spot_intens_b)))
    {
        // Setup replaces the entire block. A view or source change only
        // invalidates the affected vectors and selections. Keep trimmed counts
        // and neutralized missing slots intact when another group changes.
        const bool reset = g_baked.parallel < 0 || g_baked.monochrome != loadbw_flg;
        const bool parCountChanged = g_baked.parallel != parCount;
        fullUpdate = reset;
        updateAmbient = g_baked.update(g_baked.ambient, parallel_ambient, sizeof(vec4)) || reset;
        updateParallel = g_baked.colors(g_baked.par, parallel_dcolor, parallel_scolor, parCount, true)
                         || reset || parCountChanged;
        updatePoints &= reset || pointsChanged;
        updateSpots &= reset || spotsChanged;
        g_baked.parallel = parCount;
        g_baked.monochrome = loadbw_flg;
        if (pointSlots)
        {
            updatePoints |= g_baked.colors(g_baked.point, point_dcolor, point_scolor, pointSlots);
            updatePoints |= g_baked.update(g_baked.pointPower, point_btimes, pointSlots * sizeof(float));
        }
        if (spotSlots)
        {
            updateSpots |= g_baked.colors(g_baked.spot, spot_dcolor, spot_scolor, spotSlots);
            const size_t bytes = spotSlots * sizeof(float);
            updateSpots |= g_baked.update(g_baked.spotPower, spot_btimes, bytes);
            updateSpots |= g_baked.update(g_baked.cone, spot_intens, bytes);
            updateSpots |= g_baked.update(g_baked.reciprocal, spot_intens_b, bytes);
        }
        if (!fullUpdate && !parallelChanged && !pointsChanged && !spotsChanged && !parCountChanged &&
            !updateAmbient && !updateParallel && !updatePoints && !updateSpots && !alphaChanged)
        {
            // Even an identical packet must repair a reset or alternate writer.
            if (MikuPan_GxmUpdateBakedLights)
                MikuPan_GxmUpdateBakedLights(&mikupan_light_data, false, false, false);
            return;
        }
    }
    else
        g_baked.parallel = -1;
#endif

    if (updateAmbient)
    {
        MikuPan_CopyBakedColorVec4(mikupan_light_data.uAmbient,
                                   parallel_ambient);
    }

    mikupan_light_data.uParCount[0] = parCount;
    if (updateParallel)
    {
        MikuPan_CopyBakedColorMatrix(mikupan_light_data.uParDiffuse,
                                     parallel_dcolor, parCount, true);
        MikuPan_CopyBakedColorMatrix(mikupan_light_data.uParSpecular,
                                     parallel_scolor, parCount, true);
    }
    mikupan_light_data.uMaterialAlpha[0] = g_current_material_alpha;

    if (pointsChanged)
    {
        g_view_points.checkSources(g_raw_point_pos, g_raw_point_count);
        MikuPan_CopySelectedPositionView(mikupan_light_data.uPointPos,
                                         g_raw_point_pos, g_raw_point_count,
                                         point_lnum, pointSlots);
    }
    if (updatePoints)
    {
        mikupan_light_data.uPointCount[0] = pointSlots;
        MikuPan_CopyBakedColorMatrix(mikupan_light_data.uPointDiffuse,
                                     point_dcolor, pointSlots);
        MikuPan_CopyBakedColorMatrix(mikupan_light_data.uPointSpecular,
                                     point_scolor, pointSlots);
        MikuPan_CopyBakedPower(mikupan_light_data.uPointPower,
                               point_btimes, pointSlots);
        // A replaced source list can be shorter than a cached selection.
        // Never light the view origin with the previous source's colours.
        if (g_view_points.missing)
            mikupan_light_data.uPointCount[0] = g_view_points.clearMissing(
                mikupan_light_data.uPointDiffuse, mikupan_light_data.uPointSpecular,
                mikupan_light_data.uPointPower);
    }

    if (spotsChanged)
    {
        g_view_spots.checkSources(g_raw_spot_pos, g_raw_spot_count);
        MikuPan_CopySelectedPositionView(mikupan_light_data.uSpotPos,
                                         g_raw_spot_pos, g_raw_spot_count,
                                         spot_lnum, spotSlots);
        MikuPan_CopySelectedDirectionView(mikupan_light_data.uSpotDir,
                                          g_raw_spot_dir, g_raw_spot_count,
                                          spot_lnum, spotSlots);
    }
    if (updateSpots)
    {
        mikupan_light_data.uSpotCount[0] = spotSlots;
        MikuPan_CopyBakedColorMatrix(mikupan_light_data.uSpotDiffuse,
                                     spot_dcolor, spotSlots);
        MikuPan_CopyBakedColorMatrix(mikupan_light_data.uSpotSpecular,
                                     spot_scolor, spotSlots);
        MikuPan_CopyBakedPower(mikupan_light_data.uSpotPower,
                               spot_btimes, spotSlots);
        MikuPan_CopySpotIntens(mikupan_light_data.uSpotIntens,
                               spot_intens, spot_intens_b, spotSlots);
        if (g_view_spots.missing)
            mikupan_light_data.uSpotCount[0] = g_view_spots.clearMissing(
                mikupan_light_data.uSpotDiffuse, mikupan_light_data.uSpotSpecular,
                mikupan_light_data.uSpotPower, mikupan_light_data.uSpotIntens);
    }

#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
    if (MikuPan_GxmUpdateBakedLights)
    {
        MikuPan_GxmUpdateBakedLights(
            &mikupan_light_data,
            fullUpdate || parallelChanged || pointsChanged || updateAmbient || updateParallel || updatePoints,
            fullUpdate || spotsChanged || updateSpots,
            fullUpdate || alphaChanged);
        return;
    }
#endif
    MikuPan_UploadLightData();
}

void MikuPan_SetMaterial(const sceVu0FVECTOR *ambient,
                         const sceVu0FVECTOR *diffuse,
                         const sceVu0FVECTOR *specular,
                         const sceVu0FVECTOR *emission)
{
#ifdef __vita__
    if (mikupan_hidden_game_tick)
        return;
#endif
#ifdef MIKUPAN_USE_GXM_BACKEND
    // GXM never reads its material staging block: mesh lighting is carried
    // entirely by MikuPan_LightData and material alpha.
    (void)ambient;
    (void)diffuse;
    (void)specular;
    (void)emission;
#else
    MikuPan_MaterialData &dst = mikupan_material_data;
    memcpy(dst.uMatAmbient,  *ambient,  sizeof(float[4]));
    memcpy(dst.uMatDiffuse,  *diffuse,  sizeof(float[4]));
    memcpy(dst.uMatSpecular, *specular, sizeof(float[4]));
    memcpy(dst.uMatEmission, *emission, sizeof(float[4]));
    MikuPan_PipelineInfo *p = MikuPan_GetPipelineInfo(MATERIAL_DATA);
    MikuPan_GPUUpdateUniformCPUBuffer(p->buffers[0].id, sizeof(dst), &dst);
#endif
}

MIKUPAN_NAMESPACE_END
