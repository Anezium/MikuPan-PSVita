#include "mikupan/mikupan_region.h"
#include "graphics/graph3d/mirror.h"
#include "mikupan_renderer_internal.h"
#include "graphics/graph3d/sglib.h"
#include "sce/libvu0.h"
#include "mikupan_pipeline.h"
#include "mikupan_gpu.h"
#include "mikupan_profiler.h"
#include "mikupan_shader.h"
#include "mikupan/mikupan_utils.h"
#include "mikupan/gameplay/mikupan_graph3d_compat.h"
#include <math.h>
#include <string.h>


MIKUPAN_NAMESPACE_BEGIN

mat4 WorldClipView = {0};
mat4 WorldView = {0};
mat4 projection = {0};
mat4 ViewClip = {0};
mat4 WorldClip = {0};
static mat4 g_cached_model_matrix;
static int  g_has_cached_model = 0;

/// Camera/model matrix uniforms. On Vita they go straight to the backend by
/// id; MikuPan_SetUniformMatrix*ToAllShaders resolves the name with string
/// compares, several times per model change.
#ifdef __vita__
#define MIKUPAN_SET_MAT4(id, name, mat) MikuPan_GPUSetMatrixById((id), (const float *)(mat))
#define MIKUPAN_SET_MAT3(id, name, mat) MikuPan_GPUSetMatrixById((id), (const float *)(mat))
#else
#define MIKUPAN_SET_MAT4(id, name, mat) MikuPan_SetUniformMatrix4fvToAllShaders((float *)(mat), (char *)(name))
#define MIKUPAN_SET_MAT3(id, name, mat) MikuPan_SetUniformMatrix3fvToAllShaders((float *)(mat), (char *)(name))
#endif

float* MikuPan_GetWorldClipView()
{
    return (float*)&WorldClipView;
}

float* MikuPan_GetWorldClip()
{
    return (float*)&WorldView;
}

void MikuPan_SetWorldClipView()
{
    MikuPan_SetModelTransformMatrix(WorldClipView);
}

/// viewProj and viewNormalMatrix depend only on WorldView and projection, but
/// every model change used to recompute them (a mat4 multiply plus a 3x3
/// inverse per mesh group). They are cached against the exact view and
/// projection they were built from; WorldView/projection are also written
/// directly (MikuPan_SetupCamera), so the key is their contents, not a flag.
static mat4 g_derived_key_view;
static mat4 g_derived_key_projection;
static mat4 g_derived_vp;
static mat3 g_derived_view_normal;
static int  g_derived_valid = 0;

#ifdef __vita__
static bool MikuPan_IsExactIdentityMat4(mat4 m)
{
    const float *flat = (const float *)m;
    for (int i = 0; i < 16; ++i)
    {
        const float expected = i % 5 == 0 ? 1.0f : 0.0f;
        if (memcmp(flat + i, &expected, sizeof(expected)) != 0)
        {
            return false;
        }
    }
    return true;
}

static float MikuPan_Mat3ColumnDot(mat3 m, int a, int b)
{
    return m[a][0] * m[b][0] + m[a][1] * m[b][1] + m[a][2] * m[b][2];
}

static bool MikuPan_IsOrthonormalMat3(mat3 m)
{
    for (int column = 0; column < 3; ++column)
    {
        for (int row = 0; row < 3; ++row)
        {
            if (!isfinite(m[column][row]))
            {
                return false;
            }
        }
        if (fabsf(MikuPan_Mat3ColumnDot(m, column, column) - 1.0f) > 1e-5f)
        {
            return false;
        }
    }
    return fabsf(MikuPan_Mat3ColumnDot(m, 0, 1)) <= 1e-5f &&
           fabsf(MikuPan_Mat3ColumnDot(m, 0, 2)) <= 1e-5f &&
           fabsf(MikuPan_Mat3ColumnDot(m, 1, 2)) <= 1e-5f;
}
#endif

static bool MikuPan_ViewDerivedKeyMatches(void)
{
    return g_derived_valid &&
           memcmp(g_derived_key_view, WorldView, sizeof(g_derived_key_view)) == 0 &&
           memcmp(g_derived_key_projection, projection, sizeof(g_derived_key_projection)) == 0;
}

static void MikuPan_UpdateViewDerived(void)
{
    if (MikuPan_ViewDerivedKeyMatches())
    {
        return;
    }

    mat3 view3;

    // vp = projection * view (used by shaders that don't apply model — e.g. 0xA)
    glm_mat4_mul(projection, WorldView, g_derived_vp);

    // viewNormalMatrix3 = transpose(inverse(view_3x3))
    glm_mat4_pick3(WorldView, view3);
    bool orthonormal = false;
#ifdef __vita__
    orthonormal = MikuPan_IsOrthonormalMat3(view3);
#endif
    if (orthonormal)
    {
        memcpy(g_derived_view_normal, view3, sizeof(g_derived_view_normal));
    }
    else
    {
        glm_mat3_inv(view3, g_derived_view_normal);
        glm_mat3_transpose(g_derived_view_normal);
    }

    memcpy(g_derived_key_view, WorldView, sizeof(g_derived_key_view));
    memcpy(g_derived_key_projection, projection, sizeof(g_derived_key_projection));
    g_derived_valid = 1;
}

static void MikuPan_UpdateWorldClipView(void)
{
    MikuPan_InvalidateLightView();
    MikuPan_UpdateViewDerived();
    memcpy(WorldClipView, g_derived_vp, sizeof(WorldClipView));
#ifdef __vita__
    // GXM reads viewProj for world-space vertices and uView for their normals.
    // All camera paths, including mirrors, already build this for culling.
    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_VIEW_PROJ, "viewProj", WorldClipView);
#endif
}

static void MikuPan_RecomputeAndUploadDerived(void)
{
    mat4 mv, mvp;
    mat3 mv3, normalMatrix3;

    MikuPan_UpdateViewDerived();

#ifdef __vita__
    const bool identity_model = !g_has_cached_model ||
                                MikuPan_IsExactIdentityMat4(g_cached_model_matrix);
    if (identity_model)
    {
        glm_mat4_copy(WorldView, mv);
        memcpy(mvp, g_derived_vp, sizeof(mvp));
        memcpy(normalMatrix3, g_derived_view_normal, sizeof(normalMatrix3));
    }
    else
#endif
    {
        // mv = view * model
        if (g_has_cached_model)
        {
            glm_mat4_mul(WorldView, g_cached_model_matrix, mv);
        }
        else
        {
            glm_mat4_copy(WorldView, mv);
        }

        // mvp = projection * mv
        glm_mat4_mul(projection, mv, mvp);

        // normalMatrix3 = transpose(inverse(mv_3x3))
        glm_mat4_pick3(mv, mv3);
        bool orthonormal = false;
#ifdef __vita__
        orthonormal = MikuPan_IsOrthonormalMat3(mv3);
#endif
        if (orthonormal)
        {
            memcpy(normalMatrix3, mv3, sizeof(normalMatrix3));
        }
        else
        {
            glm_mat3_inv(mv3, normalMatrix3);
            glm_mat3_transpose(normalMatrix3);
        }
    }

    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_MVP,          "mvp",              mvp);
    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_MODEL_VIEW,   "modelView",        mv);
    MIKUPAN_SET_MAT3(MIKUPAN_GPU_MATRIX_NORMAL3,      "normalMatrix",     normalMatrix3);
#ifndef __vita__
    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_VIEW_PROJ,    "viewProj",         g_derived_vp);
    MIKUPAN_SET_MAT3(MIKUPAN_GPU_MATRIX_VIEW_NORMAL3, "viewNormalMatrix", g_derived_view_normal);
#endif
}

#ifdef __vita__
static bool g_batch_room_models = false;
static bool g_room_model_dirty = false;

void MikuPan_SetRoomTransformBatch(bool active)
{
    g_batch_room_models = active && !MikuPan_IsMirrorReflectionPass();
    if (!g_batch_room_models && g_room_model_dirty)
    {
        g_room_model_dirty = false;
        MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_MODEL, "model", g_cached_model_matrix);
        MikuPan_RecomputeAndUploadDerived();
    }
}
#endif

void MikuPan_SetModelTransformMatrix(sceVu0FVECTOR *m)
{
    if (g_has_cached_model && memcmp(g_cached_model_matrix, m, sizeof(g_cached_model_matrix)) == 0)
    {
#ifdef __vita__
        if (!MikuPan_ViewDerivedKeyMatches())
        {
            MikuPan_RecomputeAndUploadDerived();
        }
#endif
        return;
    }

    memcpy(g_cached_model_matrix, m, sizeof(g_cached_model_matrix));
    g_has_cached_model = 1;

    MikuPan_PerfStateChange();

#ifdef __vita__
    // Keep every cache transition, including A -> B -> A. Only the derived
    // matrices and uniform writes can wait until the end of this room model.
    if (g_batch_room_models)
    {
        g_room_model_dirty = true;
        return;
    }
#endif
    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_MODEL, "model", m);
    MikuPan_RecomputeAndUploadDerived();
}

void MikuPan_SetViewProjectionMatrices(float *view_matrix,
                                       float *projection_matrix)
{
    memcpy(WorldView, view_matrix, sizeof(WorldView));
    ++MikuPan_SgLightEpoch;
    memcpy(projection, projection_matrix, sizeof(projection));
    MikuPan_UpdateWorldClipView();

    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_VIEW, "view", WorldView);
    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_PROJECTION, "projection", projection);
    MikuPan_RecomputeAndUploadDerived();
}

void MikuPan_SetWorldSpaceModelTransform(void)
{
    sceVu0FMATRIX identity;
    sceVu0UnitMatrix(identity);
    MikuPan_SetModelTransformMatrix(identity);
}

void MikuPan_InvalidateModelTransformCache(void)
{
    g_has_cached_model = 0;
}

void MikuPan_SetupCamera(MikuPan_Camera *mikupan_camera)
{
    // View -> camera->wv
    vec3 center = {0};
    glm_vec3_add(mikupan_camera->p, mikupan_camera->zd, center);
    vec3 up = {0};
    mat4 roll = {0};
    vec3 axis = {0.0f, 0.0f, 1.0f};
    glm_mat4_identity(roll);
    glm_rotate(roll, -mikupan_camera->roll, axis);
    glm_mat4_mulv3(roll, mikupan_camera->yd, 1.0f, up);
    glm_lookat(mikupan_camera->p, center, up, WorldView);
    ++MikuPan_SgLightEpoch;

    // Projection -> camera->vcv
    glm_mat4_zero(projection);
    //glm_perspective(mikupan_camera->fov, (float)MikuPan_GetWindowWidth() / (float)MikuPan_GetWindowHeight(), 10.0f, mikupan_camera->farz, projection);
    float nearz = 10.0f;
    float farz  = mikupan_camera->farz;
    float halfW;
    float fullHalfH;
    MikuPan_GetFullScreenHalfExtent(&halfW, &fullHalfH);
    float halfH = fullHalfH * 0.5f;
    float focalHalfH = PS2_CENTER_Y * 0.5f;
    float scrz = focalHalfH / tanf(mikupan_camera->fov * 0.5f) * 2.0f;
    float rscrz = nearz / scrz;
    float gsxv = halfW * rscrz;
    float gsyv = halfH * rscrz;
    float l = -gsxv;
    float r =  gsxv;
    float b = -gsyv;
    float t =  gsyv;

    projection[0][0] = (2.0f * nearz) / (r - l);
    projection[1][1] = (2.0f * nearz) / (t - b);
    projection[0][2] = (r + l) / (r - l);
    projection[1][2] = (t + b) / (t - b);
    projection[2][2] = -(farz + nearz) / (farz - nearz);
    projection[2][3] = -1.0f;
    projection[3][2] = -(2.0f * farz * nearz) / (farz - nearz);
    projection[3][3] = 0.0f;
    projection[0][0] *= mikupan_camera->ax;
    projection[1][1] *= mikupan_camera->ay;

    MikuPan_UpdateWorldClipView();
    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_VIEW, "view", WorldView);
    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_PROJECTION, "projection", projection);

    // View / projection just changed — refresh the precomputed mvp/modelView/etc.
    MikuPan_RecomputeAndUploadDerived();

    nearz = mikupan_camera->nearz;
    float gs_width  = 4096.0f;
    float gs_height = 4096.0f;

    float scaleX = (halfW * 2.0f) / gs_width;
    float scaleY = (fullHalfH * 2.0f) / gs_height;

    mat4 vc;
    glm_mat4_identity(vc);

    vc[0][0] = (((nearz + nearz) * mikupan_camera->ax) / (gs_width)) * scaleX;
    vc[1][1] = (((nearz + nearz) * mikupan_camera->ay) / (gs_height)) * scaleY;

    vc[2][2] = (farz + nearz) / (farz - nearz);
    vc[2][3] = 1.0f;

    vc[3][2] = ((farz * nearz) * -2.0f) / (farz - nearz);
    vc[3][3] = 0.0f;

    glm_mat4_mul(vc, WorldView, WorldClip);

    SgSetClipMtx(WorldClip);
    SgSetClipVMtx(WorldClipView);
}

void MikuPan_Setup3D()
{
    MikuPan_SetRenderState3D();
    MikuPan_GPUSetCullBack();
}

void MikuPan_SetupMirrorMtx(float* mtx)
{
    MikuPan_SetRenderState3DMirror();

    mat4 out = {0};
    mat4 m = {0};

    mat4 original_inverse;
    glm_mat4_inv(WorldView, original_inverse);
    glm_mat4_make(mtx, m);
    glm_mat4_mul(WorldView, m, out);
    memcpy(WorldView, out, sizeof(WorldView));
    ++MikuPan_SgLightEpoch;

    // Clip the reflected view at the mirror, excluding geometry behind its surface.
    vec4 plane = {mir_norm[0], mir_norm[1], mir_norm[2],
        -(mir_norm[0] * mir_center[0] + mir_norm[1] * mir_center[1] +
          mir_norm[2] * mir_center[2])};
    float side = plane[0] * original_inverse[3][0] +
                 plane[1] * original_inverse[3][1] +
                 plane[2] * original_inverse[3][2] + plane[3];
    if (side < 0.0f)
    {
        for (int i = 0; i < 4; ++i)
            plane[i] = -plane[i];
    }

    mat4 inverse_view, inverse_projection;
    glm_mat4_inv(WorldView, inverse_view);
    glm_mat4_transpose(inverse_view);
    vec4 eye_plane;
    glm_mat4_mulv(inverse_view, plane, eye_plane);
    glm_mat4_inv(projection, inverse_projection);
    vec4 corner = {eye_plane[0] >= 0.0f ? 1.0f : -1.0f,
                   eye_plane[1] >= 0.0f ? 1.0f : -1.0f, 1.0f, 1.0f};
    vec4 q;
    glm_mat4_mulv(inverse_projection, corner, q);
    float dot = glm_vec4_dot(eye_plane, q);
    if (fabsf(dot) > 0.00001f)
    {
        for (int i = 0; i < 4; ++i)
            projection[i][2] = eye_plane[i] * (2.0f / dot) - projection[i][3];
        MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_PROJECTION, "projection", projection);
    }
    MikuPan_UpdateWorldClipView();

    MIKUPAN_SET_MAT4(MIKUPAN_GPU_MATRIX_VIEW, "view", WorldView);
    MikuPan_RecomputeAndUploadDerived();
}

MIKUPAN_NAMESPACE_END
