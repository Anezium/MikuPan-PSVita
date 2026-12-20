#include "mikupan/mikupan_region.h"
#include "mikupan_renderer_internal.h"
#include "mikupan_pipeline.h"
#include "mikupan_gpu.h"
#include "mikupan_profiler.h"
#include "mikupan_shader.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "graphics/graph3d/shadow.h"
#include <math.h>
#include <string.h>

/* Shadow map is square. The runtime size is g_shadow_fbo_size (changeable from
 * the UI); SHADOW_FBO_MAX_SIZE bounds it and sizes the probe readback buffer. */
#define SHADOW_FBO_MAX_SIZE 2048

MIKUPAN_NAMESPACE_BEGIN

static int g_shadow_fbo_size = 256;
static int g_shadow_resize_pending = 0;

static GLuint g_shadow_fbo  = 0;
static GLuint g_shadow_tex  = 0;
static GLuint g_shadow_depth = 0;
static int    g_shadow_init = 0;
static GLenum g_shadow_fbo_status = 0;
static int    g_shadow_enabled = 1;

/* Opt-in Vita dynamic shadows (Options > Display > Dynamic Shadows).
 * 0 keeps the port's shipped behaviour: no projector shadow at all.
 * 1 and 2 keep the player's own shadow only, at 128x128 and 256x256. Every
 * room caster stays off in those modes because each one costs a mid-frame
 * scene split plus a full receiver re-draw of the room.
 * g_shadow_caster_deferred: the player's caster pass runs before the main
 * scene opens (MikuPan_ShadowPlayerCasterPrePass), so DrawShadow must not
 * rasterise it again inline.
 * g_shadow_caster_ready: that pre-pass already filled the map this frame. */
static int    g_shadow_mode = MIKUPAN_SHADOW_MODE_OFF;
static int    g_shadow_caster_deferred = 0;
static int    g_shadow_caster_ready = 0;
static GLint  g_shadow_saved_fbo      = 0;
static int    g_shadow_saved_viewport[4] = {0};
static mat4   g_shadow_saved_world_view;
static mat4   g_shadow_saved_projection;
static mat4   g_shadow_world_clip_view;
static int    g_shadow_matrix_valid = 0;
static bool   g_shadow_matrix_pending = false;
static int    g_shadow_pass_active = 0;
static int    g_shadow_receiver_pass_active = 0;
static int    g_shadow_receiver_debug_view = 0;
static float  g_shadow_strength = 0x50 / 128.0f;

/* Caster-model inspection: override the shadow projector with a free orbit
 * camera so the silhouette can be viewed from any angle in the preview. */
static int    g_shadow_inspect = 0;
static int    g_shadow_inspect_wireframe = 0;
static float  g_shadow_inspect_yaw   = 0.6f;
static float  g_shadow_inspect_pitch = 0.6f;

static MikuPan_ShadowDebugInfo g_shadow_debug = {0};

static void MikuPan_UpdateShadowDebugStaticFields(void)
{
    g_shadow_debug.enabled = g_shadow_enabled;
    g_shadow_debug.fbo_initialized = g_shadow_init;
    g_shadow_debug.fbo_complete = (g_shadow_fbo_status == GL_FRAMEBUFFER_COMPLETE);
    g_shadow_debug.fbo_status = g_shadow_fbo_status;
    g_shadow_debug.matrix_valid = g_shadow_matrix_valid;
    g_shadow_debug.texture_id = g_shadow_tex;
    g_shadow_debug.texture_size = g_shadow_fbo_size;
}

void MikuPan_ShadowDebugBeginFrame(void)
{
    const int probe_valid = g_shadow_debug.probe_valid;
    const int probe_nonzero_pixels = g_shadow_debug.probe_nonzero_pixels;
    const int probe_max_value = g_shadow_debug.probe_max_value;
    const float probe_coverage = g_shadow_debug.probe_coverage;
    const float probe_average = g_shadow_debug.probe_average;

    memset(&g_shadow_debug, 0, sizeof(g_shadow_debug));
    g_shadow_debug.probe_valid = probe_valid;
    g_shadow_debug.probe_nonzero_pixels = probe_nonzero_pixels;
    g_shadow_debug.probe_max_value = probe_max_value;
    g_shadow_debug.probe_coverage = probe_coverage;
    g_shadow_debug.probe_average = probe_average;
    MikuPan_UpdateShadowDebugStaticFields();
}

static int MikuPan_ShadowBucketOf(int mesh_type)
{
    switch (mesh_type & 0xff)
    {
        case 0x00: return MIKUPAN_SHADOW_BUCKET_0;
        case 0x02: return MIKUPAN_SHADOW_BUCKET_2;
        case 0x0A: return MIKUPAN_SHADOW_BUCKET_A;
        case 0x10: return MIKUPAN_SHADOW_BUCKET_10;
        case 0x12: return MIKUPAN_SHADOW_BUCKET_12;
        case 0x32: return MIKUPAN_SHADOW_BUCKET_32;
        case 0x42: return MIKUPAN_SHADOW_BUCKET_42;
        case 0x80: return MIKUPAN_SHADOW_BUCKET_80;
        case 0x82: return MIKUPAN_SHADOW_BUCKET_82;
        default:   return MIKUPAN_SHADOW_BUCKET_OTHER;
    }
}

void MikuPan_ShadowDebugRecordCasterMeshType(int mesh_type)
{
    g_shadow_debug.caster_seen[MikuPan_ShadowBucketOf(mesh_type)]++;
}

void MikuPan_ShadowDebugRecordReceiverMeshType(int mesh_type)
{
    g_shadow_debug.receiver_seen[MikuPan_ShadowBucketOf(mesh_type)]++;
}

void MikuPan_ShadowDebugRecordCasterDraw(int mesh_type, int index_count)
{
    g_shadow_debug.caster_draws++;
    g_shadow_debug.caster_indices += index_count;
    g_shadow_debug.caster_drawn[MikuPan_ShadowBucketOf(mesh_type)]++;
}

void MikuPan_ShadowDebugRecordReceiverDraw(int mesh_type, int index_count)
{
    g_shadow_debug.receiver_draws++;
    g_shadow_debug.receiver_indices += index_count;
    g_shadow_debug.receiver_drawn[MikuPan_ShadowBucketOf(mesh_type)]++;
}

const MikuPan_ShadowDebugInfo *MikuPan_GetShadowDebugInfo(void)
{
    MikuPan_UpdateShadowDebugStaticFields();
    return &g_shadow_debug;
}

int MikuPan_IsShadowPassActive(void)
{
    return g_shadow_pass_active;
}

int MikuPan_IsShadowReceiverPassActive(void)
{
    return g_shadow_receiver_pass_active;
}

void MikuPan_SetShadowStrengthFromPs2Alpha(int alpha)
{
    if (alpha < 0)
    {
        alpha = 0;
    }
    else if (alpha > 0x80)
    {
        alpha = 0x80;
    }

    g_shadow_strength = (float) alpha / 128.0f;
}

void MikuPan_ReleaseShadowResources(void)
{
    ShadowForgetPlayerCaster();
    g_shadow_matrix_valid = 0;
    if (g_shadow_tex != 0)
    {
        MikuPan_GPUReleaseTexture(g_shadow_tex);
    }
    g_shadow_fbo = 0;
    g_shadow_tex = 0;
    g_shadow_depth = 0;
    g_shadow_init = 0;
    g_shadow_fbo_status = 0;
    g_shadow_resize_pending = 0;
}

static void MikuPan_EnsureShadowFbo(void)
{
    if (g_shadow_init && !g_shadow_resize_pending)
    {
        return;
    }

    /* Resolution changed: tear down the old objects so they're rebuilt below. */
    if (g_shadow_init)
    {
        MikuPan_ReleaseShadowResources();
    }
    g_shadow_resize_pending = 0;

    const int size = g_shadow_fbo_size;

    g_shadow_tex = MikuPan_GPUCreateTextureR8Target(size, size);
    if (g_shadow_tex == 0)
    {
        g_shadow_fbo_status = 0;
        info_log("Shadow texture creation failed");
        return;
    }

    g_shadow_fbo = 1;
    g_shadow_depth = 0;
    g_shadow_fbo_status = GL_FRAMEBUFFER_COMPLETE;
    g_shadow_init = 1;
}

/*
 * Build the shadow projector's world->clip matrix in OpenGL conventions.
 *
 * The PS2 scamera.* matrices map into GS screen space (origin 2048, sub-pixel
 * fixed point, etc.) and are NOT valid as GL clip matrices. Instead we build a
 * proper orthographic light-view-projection here with cglm — the same column-
 * major, NDC [-1,1] convention MikuPan uses for the main camera — from purely
 * world-space inputs:
 *   center       : caster bounding-box centre (world space)
 *   light_dir    : source-side direction, matching shadow.c's ndirection
 *   world_bbox8  : 8 caster bounding-box corners (world space, stride 4 floats)
 *
 * The result is used both as the caster silhouette's view matrix (projection is
 * identity in BeginShadowPass) and, via g_shadow_world_clip_view, as the
 * receiver's uShadowMatrix — so caster and receiver stay perfectly consistent.
 */
float *MikuPan_ComputeShadowClipView(const float *center,
                                     const float *light_dir,
                                     const float *world_bbox8)
{
    static mat4 clip;

    vec3 c   = { center[0], center[1], center[2] };
    vec3 dir = { light_dir[0], light_dir[1], light_dir[2] };
    glm_vec3_normalize(dir);

    /* One-time diagnostic: verify the source-side direction matches the
     * flashlight. A reversed shadow means this vector is being treated as
     * light travel direction instead of caster->light/source direction. */
    {
        static int logged = 0;
        if (logged < 8)
        {
            logged++;
            info_log("Shadow dir: center=(%.1f,%.1f,%.1f) source_dir=(%.3f,%.3f,%.3f)",
                     c[0], c[1], c[2], dir[0], dir[1], dir[2]);
        }
    }

    /* Match SetShadowCamera(): scamera.p = center + ndirection * 25000.
     * ndirection points from the caster toward the light/source side; the
     * resulting projection casts onto receivers away from that source. */
    const float dist = 5000.0f;
    vec3 eye;
    if (g_shadow_inspect)
    {
        /* Inspection: free orbit around the caster centre instead of the light
         * direction, so the silhouette can be examined from any angle in the
         * preview. (This overrides the real cast direction while enabled.) */
        float cp = cosf(g_shadow_inspect_pitch);
        vec3 odir = { cosf(g_shadow_inspect_yaw) * cp,
                      sinf(g_shadow_inspect_pitch),
                      sinf(g_shadow_inspect_yaw) * cp };
        glm_vec3_scale(odir, dist, eye);
        glm_vec3_add(c, eye, eye);
    }
    else
    {
        glm_vec3_scale(dir, dist, eye);
        glm_vec3_add(c, eye, eye);
    }

    /* Avoid a degenerate up vector for a near-vertical view. */
    vec3 view_dir;
    glm_vec3_sub(c, eye, view_dir);
    glm_vec3_normalize(view_dir);
    vec3 up = { 0.0f, 1.0f, 0.0f };
    float dup = glm_vec3_dot(view_dir, up);
    if (dup > 0.99f || dup < -0.99f)
    {
        up[0] = 0.0f; up[1] = 0.0f; up[2] = 1.0f;
    }

    mat4 view;
    glm_lookat(eye, c, up, view);

    /* Fit an ortho box to the caster bbox in view space. */
    float minx =  1e30f, miny =  1e30f, minz =  1e30f;
    float maxx = -1e30f, maxy = -1e30f, maxz = -1e30f;
    for (int i = 0; i < 8; i++)
    {
        vec4 wp = { world_bbox8[i * 4 + 0], world_bbox8[i * 4 + 1],
                    world_bbox8[i * 4 + 2], 1.0f };
        vec4 vp;
        glm_mat4_mulv(view, wp, vp);
        if (vp[0] < minx) minx = vp[0];
        if (vp[0] > maxx) maxx = vp[0];
        if (vp[1] < miny) miny = vp[1];
        if (vp[1] > maxy) maxy = vp[1];
        if (vp[2] < minz) minz = vp[2];
        if (vp[2] > maxz) maxz = vp[2];
    }

    const float padx = (maxx - minx) * 0.05f + 1.0f;
    const float pady = (maxy - miny) * 0.05f + 1.0f;

    /* View space looks down -Z: near = -maxz, far = -minz. Extend far well past
     * the caster so the floor it drops onto stays inside the depth slab. */
    float near_z = -maxz - 1.0f;
    float far_z  = -minz + 20000.0f;
    if (near_z < 1.0f) near_z = 1.0f;

    mat4 proj;
    glm_ortho(minx - padx, maxx + padx, miny - pady, maxy + pady,
              near_z, far_z, proj);

    glm_mat4_mul(proj, view, clip);
    return (float *) clip;
}

void MikuPan_BeginShadowPass(float *world_clip_view)
{
    MikuPan_EnsureShadowFbo();
    g_shadow_debug.caster_passes++;

    // Snapshot viewport so EndShadowPass can hand the renderer back to the
    // main scene pass without it noticing.
    g_shadow_saved_viewport[0] = 0;
    g_shadow_saved_viewport[1] = 0;
    g_shadow_saved_viewport[2] = render_back_msaa.texture.width;
    g_shadow_saved_viewport[3] = render_back_msaa.texture.height;
    memcpy(g_shadow_saved_world_view, WorldView, sizeof(g_shadow_saved_world_view));
    memcpy(g_shadow_saved_projection, projection, sizeof(g_shadow_saved_projection));

    g_shadow_matrix_valid = 0;
    g_shadow_matrix_pending = false;
    MikuPan_GPUSetShadowTarget(g_shadow_tex, g_shadow_fbo_size, 1);
    MikuPan_SetViewportCached(0, 0, g_shadow_fbo_size, g_shadow_fbo_size);
    MikuPan_SetRenderStateShadow();

    /* Inspection wireframe: draw caster silhouettes as edges so the mesh
     * topology (spikes, bridging, winding) is visible in the preview. */
    if (g_shadow_inspect && g_shadow_inspect_wireframe)
    {
        MikuPan_GPUSetFillLine(1);
    }

    if (world_clip_view != NULL)
    {
        mat4 identity_projection;
        glm_mat4_identity(identity_projection);

        memcpy(g_shadow_world_clip_view, world_clip_view, sizeof(g_shadow_world_clip_view));
        MikuPan_SetViewProjectionMatrices(world_clip_view, (float *)identity_projection);
        g_shadow_matrix_pending = (g_shadow_tex != 0);
    }

    MikuPan_SetUniform1iToAllShaders(2, "uShadowEnabled");
    MikuPan_InvalidateModelTransformCache();
    MikuPan_SetShaderOverride(SHADOW_SILHOUETTE_SHADER);
    g_shadow_pass_active = 1;
}

void MikuPan_DrawShadowSilhouetteEllipse(void)
{
    // Reuse the fullscreen sprite VAO — the same one the postprocess pass
    // uses. The shadow caster shader ignores the vertex attributes (all
    // computation is done from gl_FragCoord) so any layout works as long as
    // we issue 4 vertices for a fullscreen TRIANGLE_STRIP.
    MikuPan_PipelineInfo *pi = MikuPan_GetPipelineInfo(UV4_COLOUR4_POSITION4);
    if (pi == NULL) return;

    MikuPan_BindVAO(pi->vao);
    MikuPan_SetCurrentShaderProgram(SHADOW_BLOB_SHADER);

    MikuPan_SetUniform2fToCurrentShader((float)g_shadow_fbo_size,
                                        (float)g_shadow_fbo_size,
                                        "uShadowSize");
    MikuPan_SetUniform1fToCurrentShader(0.6f, "uShadowDarkness");

    // Need additive/normal blending so the ellipse alpha isn't clobbered.
    MikuPan_GPUSetDepthFunc(GL_ALWAYS);
    MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_NORMAL);

    MikuPan_TimedDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    MikuPan_ResetRenderStateCache();
}

void MikuPan_EndShadowPass(void)
{
    MikuPan_GPUSetFillLine(0);

    // Drop the override + active flag *before* we start pushing scene-side
    // uniforms below — those uniform pushes go through SetCurrentShaderProgram
    // internally and would otherwise route into the silhouette shader.
    MikuPan_SetShaderOverride(-1);
    g_shadow_pass_active = 0;
    MikuPan_SetViewProjectionMatrices((float *)g_shadow_saved_world_view,
                                      (float *)g_shadow_saved_projection);

#ifdef MIKUPAN_USE_GXM_BACKEND
    g_shadow_matrix_valid = MikuPan_GPUFinishOffscreenPass(MIKUPAN_GPU_TARGET_SHADOW, g_shadow_tex)
                            && g_shadow_matrix_pending;
#else
    g_shadow_matrix_valid = g_shadow_matrix_pending;
#endif
    g_shadow_matrix_pending = false;
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
    MikuPan_SetViewportCached(g_shadow_saved_viewport[0],
                              g_shadow_saved_viewport[1],
                              g_shadow_saved_viewport[2],
                              g_shadow_saved_viewport[3]);

    if (!g_shadow_enabled || !g_shadow_tex || !g_shadow_matrix_valid)
    {
        MikuPan_SetUniform1iToAllShaders(0, "uShadowEnabled");
        return;
    }
    MikuPan_ShadowReapplyCachedState();
}

void MikuPan_ShadowReapplyCachedState(void)
{
    if (!g_shadow_enabled || !g_shadow_tex || !g_shadow_matrix_valid)
    {
        return;
    }

    // Push shadow uniforms for the receiver decal pass. The forward mesh
    // shader's built-in sampler is kept disabled so the shadow is applied
    // only through AssignShadow's receiver traversal, not order-dependent
    // later mesh draws. Texture unit 1 is reserved for the shadow map; unit 0
    // stays the diffuse path so uTexture continues to work without changes.
    MikuPan_SetUniform1iToAllShaders(0,                                                "uShadowEnabled");
    MikuPan_SetUniform1iToAllShaders(1,                                                "uShadowTex");
    MikuPan_SetUniform1fToAllShaders(g_shadow_strength,                                "uShadowStrength");
    MikuPan_SetUniformMatrix4fvToAllShaders((float *)g_shadow_world_clip_view,         "uShadowMatrix");

    MikuPan_ActiveTextureCached(GL_TEXTURE1);
    MikuPan_BindTexture2DCached(g_shadow_tex);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
}

#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
extern "C" int MikuPan_VitaGpuGetSceneClip(int viewport[4], int scissor[4]);

enum class ReceiverClip { Open, Clipped, Empty };
static int g_receiver_saved_rect[4];
static int g_receiver_saved_enabled = -1;

// Bound one screen coordinate inside the other coordinate's viewport strip.
// The projected solid is convex. Each extremum is either an original vertex
// or a hull edge crossing a strip boundary. Testing all pairs includes those
// edges, and extra chords stay inside the hull, even for an enclosed viewport.
static bool ReceiverStripBounds(const vec2 *points, int count, int axis, float &lo, float &hi)
{
    const int other = 1 - axis;
    lo = 2;
    hi = -2;
    for (int i = 0; i < count; ++i)
    {
        if (lo <= -1 && hi >= 1)
            break;
        const float *a = points[i];
        if (fabsf(a[other]) <= 1)
        {
            lo = fminf(lo, a[axis]);
            hi = fmaxf(hi, a[axis]);
            continue;
        }
        // Only visit a boundary from its outside endpoint. A chord spanning
        // both sides contributes once at each end.
        const float side = a[other] < 0 ? -1.f : 1.f;
        for (int j = 0; j < count; ++j)
        {
            const float *b = points[j];
            if (side * b[other] >= 1)
                continue;
            const double t = (double(side) - a[other]) / (double(b[other]) - a[other]);
            const float x = float(a[axis] + t * (double(b[axis]) - a[axis]));
            lo = fminf(lo, x);
            hi = fmaxf(hi, x);
        }
    }
    return lo <= hi;
}

// shadow_recv_v folds XYZ by (0.5,-0.5,0.5) + 0.5. shadow_recv_f tests
// all three against [0,1], so invert the entire [-1,1]^3 slab, including
// the extra 20000 world units behind the caster. Never refit a cached pose.
static ReceiverClip ShadowReceiverBounds(mat4 shadow, mat4 camera, int width, int height,
                                         const int *prior, int rect[4])
{
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384 ||
        shadow[0][3] != 0 || shadow[1][3] != 0 || shadow[2][3] != 0 || shadow[3][3] != 1)
        return ReceiverClip::Open;

    // A fitted projector has a very small determinant even for ordinary
    // player sizes. Also test the linear part's scale-independent condition
    // number and the inverse's round trip (including translation) below.
    const float det = glm_mat4_det(shadow);
    const float camera_det = glm_mat4_det(camera);
    if (!isfinite(det) || fabsf(det) < 1e-14f || !isfinite(camera_det) || camera_det == 0)
        return ReceiverClip::Open;

    mat4 inverse;
    glm_mat4_inv(shadow, inverse);
    float norm = 0, inv_norm = 0;
    for (int i = 0; i < 3; ++i)
    {
        norm = fmaxf(norm, glm_vec3_norm_one(shadow[i]));
        inv_norm = fmaxf(inv_norm, glm_vec3_norm_one(inverse[i]));
    }
    if (!(norm * inv_norm < 1e5f))
        return ReceiverClip::Open;

    vec4 corners[8];
    float depth_pad = 0;
    for (int i = 0; i < 8; ++i)
    {
        vec4 corner = {i & 1 ? 1.f : -1.f, i & 2 ? 1.f : -1.f, i & 4 ? 1.f : -1.f, 1.f};
        vec4 world, check;
        vec4 &clip = corners[i];
        glm_mat4_mulv(inverse, corner, world);
        glm_mat4_mulv(shadow, world, check);
        glm_mat4_mulv(camera, world, clip);
        for (int j = 0; j < 4; ++j)
        {
            if (!isfinite(world[j]) || !isfinite(clip[j]) || !(fabsf(check[j] - corner[j]) < 0.001f))
                return ReceiverClip::Open;
        }
        // Allow for cancellation in w-z when the GPU applies view and
        // projection separately, especially with a distant far plane.
        depth_pad = fmaxf(depth_pad, fabsf(clip[3]) * 2e-6f);
    }

    // Clip the solid to the GL depth range before dividing by w. Each new
    // vertex lies on one of the 12 box edges: the two depth planes cannot
    // meet at positive w. Check w on the entire near-clipped solid first.
    // This also covers both depth caps, which clipping only the six original
    // faces against all planes would miss when the frustum is inside the box.
    vec2 points[8 + 2 * 12];
    int count = 0;
    auto project = [&](float x, float y, float w) {
        vec2 &p = points[count++];
        p[0] = x / w;
        p[1] = y / w;
        return isfinite(p[0]) && isfinite(p[1]);
    };
    float distance[2][8];
    unsigned outside[2] = {};
    for (int i = 0; i < 8; ++i)
    {
        const float *a = corners[i];
        distance[0][i] = a[3] + a[2] + depth_pad;
        distance[1][i] = a[3] - a[2] + depth_pad;
        if (!isfinite(distance[0][i]) || !isfinite(distance[1][i]))
            return ReceiverClip::Open;
        if (distance[0][i] < 0) outside[0] |= 1u << i;
        if (distance[1][i] < 0) outside[1] |= 1u << i;
        if (distance[0][i] < 0) continue;
        if (a[3] <= 1e-4f || (distance[1][i] >= 0 && !project(a[0], a[1], a[3])))
            return ReceiverClip::Open;
    }
    if (outside[0] == 0xff || outside[1] == 0xff)
        return ReceiverClip::Empty;
    for (int plane = 0; plane < 2; ++plane)
    {
        if (!outside[plane]) continue;
        for (int i = 0; i < 8; ++i)
        {
            if (!(outside[plane] & (1u << i))) continue;
            const float *a = corners[i];
            const float da = distance[plane][i];
            // Visit each crossing once from its outside endpoint. Corners
            // exactly on the plane have already been considered above.
            for (int bit = 1; bit <= 4; bit <<= 1)
            {
                const float db = distance[plane][i ^ bit];
                if (db <= 0) continue;
                const float *b = corners[i ^ bit];
                const double t = double(da) / (double(da) - db);
                auto cut = [&](int j) { return float(a[j] + t * (double(b[j]) - a[j])); };
                const float w = cut(3);
                if (plane && w <= 0) continue; // far crossing behind the eye
                if (!(w > 1e-4f) || !project(cut(0), cut(1), w))
                    return ReceiverClip::Open;
            }
        }
    }

    // Positive w makes the projected solid the convex hull of these points.
    // Intersect each strip's range with the other two sides by clamping below.
    float left, right, bottom, top;
    if (!ReceiverStripBounds(points, count, 0, left, right) ||
        !ReceiverStripBounds(points, count, 1, bottom, top))
        return ReceiverClip::Empty;
    const float xmin = (1 + left) * (0.5f * width);
    const float xmax = (1 + right) * (0.5f * width);
    const float ymin = (1 - top) * (0.5f * height);
    const float ymax = (1 - bottom) * (0.5f * height);

    // Clamp before integer conversion, including very distant projections.
    // GXM takes top-left logical coordinates and makes the end inclusive.
    int x0 = (int)floorf(fmaxf(0, xmin - 4));
    int y0 = (int)floorf(fmaxf(0, ymin - 4));
    int x1 = (int)ceilf(fminf(width, xmax + 4));
    int y1 = (int)ceilf(fminf(height, ymax + 4));
    if (prior)
    {
        const long long right = (long long)prior[0] + prior[2];
        const long long bottom = (long long)prior[1] + prior[3];
        if (right <= x0 || bottom <= y0)
            return ReceiverClip::Empty;
        if (prior[0] > x0) x0 = prior[0];
        if (prior[1] > y0) y0 = prior[1];
        if (right < x1) x1 = (int)right;
        if (bottom < y1) y1 = (int)bottom;
    }
    if (x1 <= x0 || y1 <= y0)
        return ReceiverClip::Empty;
    rect[0] = x0;
    rect[1] = y0;
    rect[2] = x1 - x0;
    rect[3] = y1 - y0;
    return ReceiverClip::Clipped;
}

static bool BeginReceiverClip()
{
    int viewport[4], rect[4];
    const int enabled = MikuPan_VitaGpuGetSceneClip(viewport, g_receiver_saved_rect);
    const int width = render_back_msaa.texture.width;
    const int height = render_back_msaa.texture.height;
    ReceiverClip result = ReceiverClip::Open;
    // Restoring a disabled scissor briefly enables its saved box. Leave
    // even the stored coordinates alone if that box cannot be submitted.
    const int *saved = g_receiver_saved_rect;
    if (enabled >= 0 && saved[2] > 0 && saved[3] > 0 && saved[2] <= 16384 && saved[3] <= 16384 &&
        saved[0] < width && saved[1] < height &&
        (long long)saved[0] + saved[2] > 0 && (long long)saved[1] + saved[3] > 0 &&
        !g_shadow_inspect && !g_shadow_receiver_debug_view &&
        !MikuPan_IsMirrorReflectionPass() && !g_shadow_pass_active &&
        viewport[0] == 0 && viewport[1] == 0 && viewport[2] == width && viewport[3] == height)
    {
        mat4 camera;
        glm_mat4_mul(projection, WorldView, camera);
        result = ShadowReceiverBounds(g_shadow_world_clip_view, camera, width, height,
                                      enabled ? g_receiver_saved_rect : nullptr, rect);
    }
    const bool change = result == ReceiverClip::Clipped &&
        (enabled ? memcmp(rect, saved, sizeof(rect)) != 0 : rect[2] != width || rect[3] != height);
#if defined(__vita__) && defined(MIKUPAN_VITA_QA)
    const float area = result == ReceiverClip::Clipped ?
        (float)(rect[2] * rect[3]) / (width * height) : (result == ReceiverClip::Open ? 1.f : 0.f);
    MikuPan_VitaRecordShadowClip(area, result == ReceiverClip::Open,
                               result == ReceiverClip::Empty);
#endif
    if (change)
    {
        g_receiver_saved_enabled = enabled;
        MikuPan_GPUSetScissor(rect[0], rect[1], rect[2], rect[3]);
    }
    return result != ReceiverClip::Empty;
}
#endif

void MikuPan_BeginShadowReceiverPass(void)
{
    if (!g_shadow_enabled || !g_shadow_matrix_valid)
    {
        g_shadow_receiver_pass_active = 0;
        return;
    }

#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
    // Submit any earlier sprites under their own clip and shader.
    MikuPan_FlushTexturedSpriteBatch();
    if (!BeginReceiverClip())
        return;
#endif
    g_shadow_debug.receiver_passes++;
    MikuPan_SetRenderStateShadowReceiver();
    MikuPan_SetShaderOverride(SHADOW_RECEIVER_SHADER);
    MikuPan_SetCurrentShaderProgram(SHADOW_RECEIVER_SHADER);
    MikuPan_SetUniform1iToCurrentShader(g_shadow_receiver_debug_view,
                                        "uShadowDebugView");
    g_shadow_receiver_pass_active = 1;

    MikuPan_ActiveTextureCached(GL_TEXTURE1);
    MikuPan_BindTexture2DCached(g_shadow_tex);
    MikuPan_ActiveTextureCached(GL_TEXTURE0);
    MikuPan_InvalidateModelTransformCache();
}

void MikuPan_EndShadowReceiverPass(void)
{
#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
    if (g_receiver_saved_enabled >= 0)
    {
        const int *r = g_receiver_saved_rect;
        MikuPan_GPUSetScissor(r[0], r[1], r[2], r[3]);
        if (!g_receiver_saved_enabled)
            MikuPan_GPUDisableScissor();
        g_receiver_saved_enabled = -1;
    }
#endif
    if (!g_shadow_receiver_pass_active)
    {
        return;
    }

    MikuPan_SetShaderOverride(-1);
    g_shadow_receiver_pass_active = 0;
    MikuPan_ResetRenderStateCache();
    MikuPan_InvalidateModelTransformCache();
}

unsigned int MikuPan_GetShadowTexture(void)
{
    return g_shadow_tex;
}

float* MikuPan_GetShadowMatrix(void)
{
    return g_shadow_matrix_valid ? (float *)g_shadow_world_clip_view : NULL;
}

int MikuPan_IsShadowEnabled(void)
{
    return g_shadow_enabled;
}

void MikuPan_SetShadowEnabled(int enabled)
{
    if (g_shadow_enabled != (enabled ? 1 : 0))
    {
        ShadowForgetPlayerCaster();
        g_shadow_enabled = enabled ? 1 : 0;
    }
}

int MikuPan_ShadowModeResolution(int mode)
{
    switch (mode)
    {
        case MIKUPAN_SHADOW_MODE_PLAYER_FAST:  return 128;
        case MIKUPAN_SHADOW_MODE_PLAYER_SHARP: return 256;
        default:                               return 0;
    }
}

void MikuPan_SetShadowMode(int mode)
{
    if (mode < MIKUPAN_SHADOW_MODE_OFF || mode > MIKUPAN_SHADOW_MODE_PLAYER_SHARP)
    {
        mode = MIKUPAN_SHADOW_MODE_OFF;
    }

    g_shadow_mode = mode;
    g_shadow_enabled = (mode != MIKUPAN_SHADOW_MODE_OFF) ? 1 : 0;
    g_shadow_caster_deferred = g_shadow_enabled;
    g_shadow_caster_ready = 0;
    ShadowForgetPlayerCaster();

    const int size = MikuPan_ShadowModeResolution(mode);
    if (size > 0)
    {
        MikuPan_SetShadowResolution(size);
    }
}

int MikuPan_GetShadowMode(void)
{
    return g_shadow_mode;
}

int MikuPan_ShadowRoomCastersEnabled(void)
{
    /* Every player-only mode drops the room's projector casters. With the mode
     * off the caller gates on MikuPan_IsShadowEnabled() instead, so a desktop
     * build that turns shadows on from the debug window keeps them all. */
    return g_shadow_mode == MIKUPAN_SHADOW_MODE_OFF;
}

int MikuPan_ShadowCasterDeferred(void)
{
    return g_shadow_caster_deferred;
}

void MikuPan_ShadowCasterMarkReady(void)
{
    g_shadow_caster_ready = 1;
}

int MikuPan_ShadowCasterTake(void)
{
    const int ready = g_shadow_caster_ready;
    g_shadow_caster_ready = 0;
    return ready;
}

int MikuPan_IsShadowInspectEnabled(void)
{
    return g_shadow_inspect;
}

void MikuPan_SetShadowInspectEnabled(int enabled)
{
    g_shadow_inspect = enabled ? 1 : 0;
}

void MikuPan_GetShadowInspectAngles(float *yaw, float *pitch)
{
    if (yaw)   *yaw   = g_shadow_inspect_yaw;
    if (pitch) *pitch = g_shadow_inspect_pitch;
}

void MikuPan_SetShadowInspectAngles(float yaw, float pitch)
{
    g_shadow_inspect_yaw   = yaw;
    g_shadow_inspect_pitch = pitch;
}

int MikuPan_IsShadowInspectWireframe(void)
{
    return g_shadow_inspect_wireframe;
}

void MikuPan_SetShadowInspectWireframe(int enabled)
{
    g_shadow_inspect_wireframe = enabled ? 1 : 0;
}

int MikuPan_GetShadowResolution(void)
{
    return g_shadow_fbo_size;
}

void MikuPan_SetShadowResolution(int size)
{
    if (size < 64)                   size = 64;
    if (size > SHADOW_FBO_MAX_SIZE)  size = SHADOW_FBO_MAX_SIZE;

    if (size != g_shadow_fbo_size)
    {
        ShadowForgetPlayerCaster();
        g_shadow_matrix_valid = 0;
        g_shadow_fbo_size = size;
        /* Rebuilt lazily on the GL thread by MikuPan_EnsureShadowFbo(). */
        g_shadow_resize_pending = 1;
    }
}

int MikuPan_IsShadowReceiverDebugViewEnabled(void)
{
    return g_shadow_receiver_debug_view;
}

void MikuPan_SetShadowReceiverDebugViewEnabled(int enabled)
{
    g_shadow_receiver_debug_view = enabled ? 1 : 0;
}

void MikuPan_ShadowDebugProbeTexture(void)
{
#ifdef __vita__
    g_shadow_debug.probe_valid = 0;
    return;
#else
    /* Static (not stack) so the largest resolution doesn't overflow the stack. */
    static unsigned char pixels[SHADOW_FBO_MAX_SIZE * SHADOW_FBO_MAX_SIZE];
    int nonzero = 0;
    int max_value = 0;
    unsigned int sum = 0;

    MikuPan_EnsureShadowFbo();

    const int size = g_shadow_fbo_size;
    const int total = size * size;

    if (!MikuPan_GPUReadTextureR8(g_shadow_tex, size, pixels))
    {
        g_shadow_debug.probe_valid = 0;
        return;
    }

    for (int i = 0; i < total; i++)
    {
        int value = pixels[i];
        if (value != 0)
        {
            nonzero++;
        }
        if (value > max_value)
        {
            max_value = value;
        }
        sum += (unsigned int)value;
    }

    g_shadow_debug.probe_valid = 1;
    g_shadow_debug.probe_nonzero_pixels = nonzero;
    g_shadow_debug.probe_max_value = max_value;
    g_shadow_debug.probe_coverage =
        (float)nonzero / (float)total;
    g_shadow_debug.probe_average =
        (float)sum / (float)(total * 255);
#endif
}

MIKUPAN_NAMESPACE_END
