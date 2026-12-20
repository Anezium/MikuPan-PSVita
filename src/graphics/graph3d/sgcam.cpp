#include "mikupan/mikupan_region.h"
#include "sgcam.h"
#include "cglm/call/mat4.h"
#include "common.h"
#include "sgsup.h"
#include "typedefs.h"

#include <stdio.h>

#include "ee/eeregs.h"
#include "ee/eestruct.h"
#include "sce/libvu0.h"

#include "graphics/graph3d/libsg.h"
#include "graphics/graph3d/sgdma.h"
#include "graphics/graph3d/sglib.h"
#include "graphics/graph3d/sgsu.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/rendering/mikupan_renderer.h"
#include "mikupan/rendering/mikupan_shader.h"
#include "mikupan/ui/mikupan_ui_debug.h"

#include <math.h>

#if defined(__vita__) && (defined(__ARM_NEON__) || defined(__ARM_NEON))
#include <arm_neon.h>
#define SG_CLIP_NEON 1
#else
#define SG_CLIP_NEON 0
#endif


MIKUPAN_NAMESPACE_BEGIN

sceVu0FVECTOR clip_volume = {1920.0f, 896.0f, 256.0f, 16777000.0f};
static sceVu0FVECTOR clip_volumev = {320.0f, 112.0f, 0.1f, 16777000.0f};

#define VU0_CLIP_X_POS (1 << 0)
#define VU0_CLIP_X_NEG (1 << 1)
#define VU0_CLIP_Y_POS (1 << 2)
#define VU0_CLIP_Y_NEG (1 << 3)
#define VU0_CLIP_Z_POS (1 << 4)
#define VU0_CLIP_Z_NEG (1 << 5)

#define SCRATCHPAD ((u_char *) ps2_virtual_scratchpad)

void SetViewScreenClipMatrix(SgCAMERA *camera, float scrz)
{
    float az;
    float cz;
    float gsx;
    float gsy;
    float gsxv;
    float gsyv;
    float rscrz;
    float zmin;
    float zmax;
    float farz;
    float nearz;
    sceVu0FMATRIX mt = {0};

    zmin = camera->zmin;
    zmax = camera->zmax;
    farz = camera->farz;
    nearz = camera->nearz;

    rscrz = nearz / scrz;

    gsx = clip_volume[0] * rscrz;
    gsy = clip_volume[1] * rscrz;

    gsxv = clip_volumev[0] * rscrz;
    gsyv = clip_volumev[1] * rscrz;

    cz = (-zmax * nearz + zmin * farz) / (-nearz + farz);
    az = (farz * nearz) * (-zmin + zmax) / (-nearz + farz);

    sceVu0UnitMatrix(camera->vs);

    /// camera->vs, camera->wv

    camera->vs[0][0] = scrz;
    camera->vs[1][1] = scrz;
    camera->vs[2][2] = 0.0f;
    camera->vs[2][3] = camera->vs[3][2] = 1.0f;
    camera->vs[3][3] = 0.0f;

    sceVu0UnitMatrix(mt);

    mt[0][0] = camera->ax;
    mt[1][1] = camera->ay;
    mt[2][2] = az;

    mt[3][0] = camera->cx;
    mt[3][1] = camera->cy;
    mt[3][2] = cz;

    sceVu0MulMatrix(camera->vs, mt, camera->vs);

    sceVu0UnitMatrix(camera->vc);

    camera->vc[0][0] = ((nearz + nearz) * camera->ax) / (gsx + gsx);
    camera->vc[1][1] = ((nearz + nearz) * camera->ay) / (gsy + gsy);
    camera->vc[2][2] = (farz + nearz) / (farz - nearz);
    camera->vc[2][3] = 1.0f;
    camera->vc[3][2] = ((farz * nearz) * -2.0f) / (farz - nearz);
    camera->vc[3][3] = 0.0f;

    sceVu0UnitMatrix(camera->vcv);

    camera->vcv[0][0] = ((nearz + nearz) * camera->ax) / (gsxv + gsxv);
    camera->vcv[1][1] = ((nearz + nearz) * camera->ay) / (gsyv + gsyv);
    camera->vcv[2][2] = (farz + nearz) / (farz - nearz);
    camera->vcv[3][2] = ((farz * nearz) * -2.0f) / (farz - nearz);
    camera->vcv[2][3] = 1.0f;
    camera->vcv[3][3] = 0.0f;
}

void SgSetRefCamera(SgCAMERA *camera)
{
    sceVu0FMATRIX tmpmat;
    sceVu0FMATRIX clip_screen;
    float scrz;

    nowcamera = camera;

    if (camera->fov == 0.0f)
    {
        camera->fov = 90.0f;
    }

    scrz = clip_volumev[1] / tanf(camera->fov * 0.5f) * 2;

    sceVu0SubVector(camera->zd, camera->i, camera->p);
    sceVu0SubVector(ieye, camera->p, camera->i);

    camera->yd[0] = 0.0f;
    camera->yd[1] = -1.0f;
    camera->yd[2] = 0.0f;
    camera->yd[3] = 0.0f;

    sceVu0UnitMatrix(tmpmat);
    sceVu0RotMatrixZ(tmpmat, tmpmat, -camera->roll);
    sceVu0ApplyMatrix(camera->yd, tmpmat, camera->yd);
    SetViewScreenClipMatrix(camera, scrz);
    sceVu0CameraMatrix(camera->wv, camera->p, camera->zd, camera->yd);
    sceVu0MulMatrix(camera->ws, camera->vs, camera->wv);
    sceVu0MulMatrix(camera->wc, camera->vc, camera->wv);
    sceVu0MulMatrix(camera->wcv, camera->vcv, camera->wv);

    SgSetWsMtx(camera->ws);
    SgSetClipMtx(camera->wc);
    SgSetClipVMtx(camera->wcv);

    MikuPan_SetupCamera((MikuPan_Camera*)camera);
}

void SetViewScreenClipMatrixOrtho(SgCAMERA *camera, float scrz)
{
    float az;
    float cz;
    float zmin;
    float zmax;
    float farz;
    float nearz;
    /* 0x0(sp) */ sceVu0FMATRIX mt;
    float f24, f25, f26, f27;// not in STAB

    zmin = camera->zmin;
    zmax = camera->zmax;
    farz = camera->farz;
    nearz = camera->nearz;

    f24 = clip_volume[0];
    f25 = clip_volume[1];

    f26 = clip_volumev[0];
    f27 = clip_volumev[1];

    cz = ((-zmax * nearz) + (+zmin * farz)) / (-nearz + farz);
    az = ((+farz * nearz) * (-zmin + zmax)) / (-nearz + farz);

    sceVu0UnitMatrix(camera->vs);
    sceVu0UnitMatrix(mt);

    mt[0][0] = camera->ax;
    mt[1][1] = camera->ay;
    mt[2][2] = az;

    mt[3][0] = camera->cx;
    mt[3][1] = camera->cy;
    mt[3][2] = cz;

    sceVu0MulMatrix(camera->vs, mt, camera->vs);
    sceVu0UnitMatrix(camera->vc);

    camera->vc[0][0] = camera->ax / f24;
    camera->vc[1][1] = camera->ay / f25;
    camera->vc[2][2] = -2.0f / (farz - nearz);
    camera->vc[3][2] = (farz + nearz) / (farz - nearz);

    sceVu0UnitMatrix(camera->vcv);

    camera->vcv[0][0] = camera->ax / f26;
    camera->vcv[1][1] = camera->ay / f27;
    camera->vcv[2][2] = -2.0f / (farz - nearz);
    camera->vcv[3][2] = (farz + nearz) / (farz - nearz);
}

void SgSetRefCameraOrtho(SgCAMERA *camera)
{
    sceVu0FMATRIX tmpmat;
    sceVu0FMATRIX clip_screen;
    float scrz;

    nowcamera = camera;

    scrz = (clip_volumev[1] / tanf(camera->fov * 0.5f)) * 2;

    sceVu0SubVector(camera->zd, camera->i, camera->p);
    sceVu0SubVector(ieye, camera->p, camera->i);

    camera->yd[0] = 0.0f;
    camera->yd[1] = -1.0f;
    camera->yd[2] = 0.0f;
    camera->yd[3] = 0.0f;

    sceVu0UnitMatrix(tmpmat);
    sceVu0RotMatrixZ(tmpmat, tmpmat, -camera->roll);
    sceVu0ApplyMatrix(camera->yd, tmpmat, camera->yd);

    SetViewScreenClipMatrixOrtho(camera, scrz);

    sceVu0CameraMatrix(camera->wv, camera->p, camera->zd, camera->yd);
    sceVu0MulMatrix(camera->ws, camera->vs, camera->wv);
    sceVu0MulMatrix(camera->wc, camera->vc, camera->wv);
    sceVu0MulMatrix(camera->wcv, camera->vcv, camera->wv);

    SgSetWsMtx(camera->ws);
    SgSetClipMtx(camera->wc);
    SgSetClipVMtx(camera->wcv);
}

void SetClipValue(float minx, float maxx, float miny, float maxy)
{
    clip_value[0] = minx;
    clip_value[1] = maxx;
    clip_value[2] = miny;
    clip_value[3] = maxy;

    if (minx == -1.0f && maxx == 1.0f && miny == -1.0f && maxy == 1.0f)
    {
        clip_value_check = 0;
    }
    else
    {
        clip_value_check = 1;
    }
}

void printClipValue()
{
    info_log("clip_value_check %d", clip_value_check);

    printVectorC(clip_value, "clip_value");
}

int BoundClip(sceVu0FVECTOR ed, sceVu0FVECTOR v)
{
    int ret = 0;

    sceVu0FVECTOR *wk0 = work_matrix_0;// in [vf4:vf7]
    sceVu0FVECTOR *wk1 = work_matrix_1;// in [vf8:vf11]
    sceVu0FVECTOR v0 = {0};

    glm_mat4_mulv(wk0, v, v0);
    glm_mat4_mulv(wk1, v, ed);

    if (v0[0] > +fabsf(v0[3]))
        ret |= VU0_CLIP_X_POS;
    if (v0[0] < -fabsf(v0[3]))
        ret |= VU0_CLIP_X_NEG;
    if (v0[1] > +fabsf(v0[3]))
        ret |= VU0_CLIP_Y_POS;
    if (v0[1] < -fabsf(v0[3]))
        ret |= VU0_CLIP_Y_NEG;
    if (v0[2] > +fabsf(v0[3]))
        ret |= VU0_CLIP_Z_POS;
    if (v0[2] < -fabsf(v0[3]))
        ret |= VU0_CLIP_Z_NEG;

    return ret;
}

int BoundClipQ(sceVu0FVECTOR ed, sceVu0FVECTOR v0, sceVu0FVECTOR v1)
{
    int ret = 0;

    sceVu0FVECTOR *wk0 = work_matrix_0;// in [vf4:vf7]
    sceVu0FVECTOR *wk1 = work_matrix_1;// in [vf8:vf11]

    glm_mat4_mulv(wk0, v1, v0);
    glm_mat4_mulv(wk1, v1, ed);

    if (v0[0] > +fabsf(v0[3]))
        ret |= VU0_CLIP_X_POS;
    if (v0[0] < -fabsf(v0[3]))
        ret |= VU0_CLIP_X_NEG;
    if (v0[1] > +fabsf(v0[3]))
        ret |= VU0_CLIP_Y_POS;
    if (v0[1] < -fabsf(v0[3]))
        ret |= VU0_CLIP_Y_NEG;
    if (v0[2] > +fabsf(v0[3]))
        ret |= VU0_CLIP_Z_POS;
    if (v0[2] < -fabsf(v0[3]))
        ret |= VU0_CLIP_Z_NEG;

    v0[0] = v0[0] * (1.0f / v0[3]);
    v0[1] = v0[1] * (1.0f / v0[3]);
    v0[2] = v0[2] * (1.0f / v0[3]);

    return ret;
}

void printBoundingBox(u_int *prim)
{
    sceVu0FVECTOR tmpvec[8];

    printVectorC(*(sceVu0FVECTOR *) &prim[4], "min");
    printVectorC(*(sceVu0FVECTOR *) &prim[32], "max");
}

SgCAMERA *nowcamera = NULL;

int ClipCheck(sceVu0FVECTOR *vec)
{
    int ret = 0;

    if (vec[0][0] > +fabsf(vec[0][3]))
        ret |= VU0_CLIP_X_POS;
    if (vec[0][0] < -fabsf(vec[0][3]))
        ret |= VU0_CLIP_X_NEG;
    if (vec[0][1] > +fabsf(vec[0][3]))
        ret |= VU0_CLIP_Y_POS;
    if (vec[0][1] < -fabsf(vec[0][3]))
        ret |= VU0_CLIP_Y_NEG;
    if (vec[0][2] > +fabsf(vec[0][3]))
        ret |= VU0_CLIP_Z_POS;
    if (vec[0][2] < -fabsf(vec[0][3]))
        ret |= VU0_CLIP_Z_NEG;

    ret <<= 6;

    if (vec[1][0] > +fabsf(vec[1][3]))
        ret |= VU0_CLIP_X_POS;
    if (vec[1][0] < -fabsf(vec[1][3]))
        ret |= VU0_CLIP_X_NEG;
    if (vec[1][1] > +fabsf(vec[1][3]))
        ret |= VU0_CLIP_Y_POS;
    if (vec[1][1] < -fabsf(vec[1][3]))
        ret |= VU0_CLIP_Y_NEG;
    if (vec[1][2] > +fabsf(vec[1][3]))
        ret |= VU0_CLIP_Z_POS;
    if (vec[1][2] < -fabsf(vec[1][3]))
        ret |= VU0_CLIP_Z_NEG;

    ret <<= 6;

    if (vec[2][0] > +fabsf(vec[2][3]))
        ret |= VU0_CLIP_X_POS;
    if (vec[2][0] < -fabsf(vec[2][3]))
        ret |= VU0_CLIP_X_NEG;
    if (vec[2][1] > +fabsf(vec[2][3]))
        ret |= VU0_CLIP_Y_POS;
    if (vec[2][1] < -fabsf(vec[2][3]))
        ret |= VU0_CLIP_Y_NEG;
    if (vec[2][2] > +fabsf(vec[2][3]))
        ret |= VU0_CLIP_Z_POS;
    if (vec[2][2] < -fabsf(vec[2][3]))
        ret |= VU0_CLIP_Z_NEG;

    ret <<= 6;

    if (vec[3][0] > +fabsf(vec[3][3]))
        ret |= VU0_CLIP_X_POS;
    if (vec[3][0] < -fabsf(vec[3][3]))
        ret |= VU0_CLIP_X_NEG;
    if (vec[3][1] > +fabsf(vec[3][3]))
        ret |= VU0_CLIP_Y_POS;
    if (vec[3][1] < -fabsf(vec[3][3]))
        ret |= VU0_CLIP_Y_NEG;
    if (vec[3][2] > +fabsf(vec[3][3]))
        ret |= VU0_CLIP_Z_POS;
    if (vec[3][2] < -fabsf(vec[3][3]))
        ret |= VU0_CLIP_Z_NEG;

    return ret;
}

#if SG_CLIP_NEON
// Same column order as glm_mat4_mulv_neon. Return the register so we do not
// have to spill each projected corner to memory and load it back.
static inline float32x4_t ClipTransformNeon(const float32x4x4_t &m, float32x4_t v)
{
    const float32x2_t xy = vget_low_f32(v);
    const float32x2_t zw = vget_high_f32(v);
    float32x4_t result = vmulq_lane_f32(m.val[0], xy, 0);
    result = vmlaq_lane_f32(result, m.val[1], xy, 1);
    result = vmlaq_lane_f32(result, m.val[2], zw, 0);
    return vmlaq_lane_f32(result, m.val[3], zw, 1);
}

#if !CGLM_ARM64
// ARMv7 cglm uses a separate multiply and add. Use scalar lanes directly
// to skip 16 broadcasts per product. Keep the fused cglm path on AArch64.
static inline void ClipMatMulNeon(const float32x4x4_t &viewRows,
                                  const sceVu0FMATRIX b, sceVu0FMATRIX dest)
{
    // (A * B)^T = B^T * A^T. Transpose during the loads and stores so
    // B remains the first multiplicand as in cglm, even for NaN payloads.
    const auto rows = vld4q_f32(b[0]);
    float32x4x4_t out;
    out.val[0] = ClipTransformNeon(rows, viewRows.val[0]);
    out.val[1] = ClipTransformNeon(rows, viewRows.val[1]);
    out.val[2] = ClipTransformNeon(rows, viewRows.val[2]);
    out.val[3] = ClipTransformNeon(rows, viewRows.val[3]);
    vst4q_f32(dest[0], out);
}
#endif

// The box is outside only when all eight corners fail the same plane.
// The edge flag uses a second matrix and asks whether *any* corner fails.
// Keep both transforms and the scratch output, reducing the comparisons
// across corners in registers. W cannot be outside [-abs(W), abs(W)].
static inline int ClipBoxNeon(sceVu0FVECTOR *__restrict ed, const sceVu0FVECTOR *corners)
{
    // Read the eight columns once. GCC 15 reloads both global matrices
    // for every corner if their loads are left inside the loop.
    const auto model = vld1q_f32_x4(work_matrix_0[0]);
    const auto edge  = vld1q_f32_x4(work_matrix_1[0]);
    uint32x4_t all_pos = vdupq_n_u32(~0u);
    uint32x4_t all_neg = vdupq_n_u32(~0u);
    uint32x4_t any_edge = vdupq_n_u32(0);
    for (int i = 0; i < 8; ++i)
    {
        const float32x4_t v = vld1q_f32(corners[i]);
        const float32x4_t p = ClipTransformNeon(model, v);
        const float32x4_t e = ClipTransformNeon(edge, v);
        vst1q_f32(ed[i], e);
        const float32x4_t w = vdupq_lane_f32(vget_high_f32(p), 1);
        const float32x4_t ew = vdupq_lane_f32(vget_high_f32(e), 1);
        // VACGT performs |p| > |w| in all four lanes even with strict FP.
        // A corner outside the positive plane must also have a clear sign.
        const uint32x4_t failed = vcagtq_f32(p, w);
        // Only the sign bit participates. OR and unsigned max preserve
        // whether it is set, so shift once at the final decision.
        const uint32x4_t bits = vreinterpretq_u32_f32(p);
        all_pos = vandq_u32(all_pos, vbicq_u32(failed, bits));
        all_neg = vandq_u32(all_neg, vandq_u32(failed, bits));
        any_edge = vorrq_u32(any_edge, vcagtq_f32(e, ew));
    }

    const uint32x4_t outside = vorrq_u32(all_pos, all_neg);
    const uint32x2_t failed = vorr_u32(vget_low_u32(outside), vget_high_u32(outside));
    const uint32x2_t edges = vorr_u32(vget_low_u32(any_edge), vget_high_u32(any_edge));
    const uint32x2_t flags = vpmax_u32(failed, edges);
    return (vget_lane_u32(flags, 0) >> 31) ? -1 : (vget_lane_u32(flags, 1) != 0);
}

/* The clip_value pass of CheckBoundingBox and CheckModelBoundingBox runs
 * through the whole mirror reflection walk, where SetClipValue() narrowed
 * the acceptance window and the scalar path below ran eight corners through
 * two glm_mat4_mulv products each. This keeps ClipBoxNeon's register
 * transforms and plane tests; only the divided coordinates stay scalar,
 * with BoundClipQ's exact x * (1/w) arithmetic (a correctly rounded
 * reciprocal), so the min/max window test that follows sees bit-identical
 * values. ed receives the same edge-space corners the scalar loop wrote.
 * The return value is the scalar clip1 != 0 decision: every corner failed
 * the same plane on the same side. As in ClipBoxNeon, only bit 31 of the
 * accumulated masks participates (the failed-plane side), so the unsigned
 * max reduces the six side flags with one shift. */
int ClipBoxValueNeon(sceVu0FVECTOR *ed, const sceVu0FVECTOR *corners,
                     sceVu0FVECTOR *div)
{
    const auto model = vld1q_f32_x4(work_matrix_0[0]);
    const auto edge  = vld1q_f32_x4(work_matrix_1[0]);
    uint32x4_t all_pos = vdupq_n_u32(~0u);
    uint32x4_t all_neg = vdupq_n_u32(~0u);
    for (int i = 0; i < 8; ++i)
    {
        const float32x4_t v = vld1q_f32(corners[i]);
        const float32x4_t p = ClipTransformNeon(model, v);
        vst1q_f32(ed[i], ClipTransformNeon(edge, v));
        const float32x4_t w = vdupq_lane_f32(vget_high_f32(p), 1);
        const uint32x4_t failed = vcagtq_f32(p, w);
        const uint32x4_t bits = vreinterpretq_u32_f32(p);
        all_pos = vandq_u32(all_pos, vbicq_u32(failed, bits));
        all_neg = vandq_u32(all_neg, vandq_u32(failed, bits));
        const float px = vgetq_lane_f32(p, 0);
        const float py = vgetq_lane_f32(p, 1);
        const float pz = vgetq_lane_f32(p, 2);
        const float pw = vgetq_lane_f32(p, 3);
        const float r = 1.0f / pw;
        div[i][0] = px * r;
        div[i][1] = py * r;
        div[i][2] = pz * r;
        div[i][3] = pw;
    }
    const uint32x4_t outside = vorrq_u32(all_pos, all_neg);
    const uint32x2_t o = vorr_u32(vget_low_u32(outside), vget_high_u32(outside));
    return (vget_lane_u32(vpmax_u32(o, o), 0) >> 31) != 0;
}
#endif

#if SG_CLIP_NEON && !CGLM_ARM64
// Shared with _SetMulMatrixBB. Avoid inlining both products into the already
// register-heavy clip loop and keep just one ARM implementation.
__attribute__((noinline))
#endif
static void asm_1__CheckBoundingBox(sceVu0FMATRIX m0, sceVu0FMATRIX m1,
                                    sceVu0FMATRIX lw)
{
    /* Every bounding-box check of one camera pass passes the same m0 and m1
     * (the clip view and SgCMtx); only lw changes per node. The shared m0 * m1
     * product is therefore recomputed only when an input actually changed,
     * and a hit restores the cached bytes, so work_matrix_1 holds exactly
     * what a recompute would have written for every later reader. Other
     * writers of the row in between (the shadow skinning pair, the mirror
     * perspective matrix) are unaffected: this call always rewrites it. */
    static sceVu0FMATRIX cached_m0, cached_m1, cached_out;
    static int cached_valid = 0;
    const int shared_same = cached_valid &&
        memcmp(cached_m0, m0, sizeof(cached_m0)) == 0 &&
        memcmp(cached_m1, m1, sizeof(cached_m1)) == 0;
#if SG_CLIP_NEON && !CGLM_ARM64
    const auto view = vld4q_f32(m0[0]);
    ClipMatMulNeon(view, lw, work_matrix_0);
    if (shared_same)
    {
        memcpy(work_matrix_1, cached_out, sizeof(work_matrix_1));
        return;
    }
    ClipMatMulNeon(view, m1, work_matrix_1);
#else
    sceVu0FVECTOR *wk0 = work_matrix_0;// in [vf4:vf7]
    sceVu0FVECTOR *wk1 = work_matrix_1;// in [vf8:vf11]

    glm_mat4_mul(m0, lw, wk0);
    if (shared_same)
    {
        memcpy(work_matrix_1, cached_out, sizeof(work_matrix_1));
        return;
    }
    glm_mat4_mul(m0, m1, wk1);
#endif
    memcpy(cached_m0, m0, sizeof(cached_m0));
    memcpy(cached_m1, m1, sizeof(cached_m1));
    memcpy(cached_out, work_matrix_1, sizeof(cached_out));
    cached_valid = 1;
}

int CheckBoundingBox(u_int *prim)
{
    sceVu0FVECTOR *pvec;
    sceVu0FVECTOR *tmpvec;
    int i;
    int clip1;
    int xmax_flg;
    int xmin_flg;
    int ymin_flg;
    int ymax_flg;
    sceVu0FVECTOR *ed;
    sceVu0FVECTOR *vec_690;
    sceVu0FVECTOR *vec_6e0;

    tmpvec = (sceVu0FVECTOR *) &SCRATCHPAD[0x620];
    vec_690 = (sceVu0FVECTOR *) &SCRATCHPAD[0x690];
    ed = (sceVu0FVECTOR *) &SCRATCHPAD[0x6a0];
    vec_6e0 = (sceVu0FVECTOR *) &SCRATCHPAD[0x6e0];
#if SG_CLIP_NEON
    int box_edge = -1;
#endif

    lcp[prim[2]].camin = 0;

    asm_1__CheckBoundingBox(*(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), SgCMtx, lcp[prim[2]].lwmtx);
    //asm_1__CheckBoundingBox(SgCMVtx, SgCMtx, lcp[prim[2]].lwmtx);

    // The clipping tests use the VU matrices above. Only the debug overlay
    // needs a renderer model (including its inverse transpose) before culling.
#ifdef __vita__
    const bool draw_bounds = MikuPan_IsBoundingBoxRendering();
    if (draw_bounds)
#endif
    {
        MikuPan_SetModelTransformMatrix(lcp[prim[2]].lwmtx);
        DrawBoundingBox((sceVu0FVECTOR*)&prim[4]);
    }

    pvec = (sceVu0FVECTOR *) &prim[4];

    if (clip_value_check != 0)
    {
#if SG_CLIP_NEON
        if (ClipBoxValueNeon(ed, pvec, tmpvec))
        {
            return 0;
        }
#else
        clip1 = 0x3f;

        for (i = 0; i < 8; i++, pvec++)
        {
            clip1 &= BoundClipQ(ed[i], tmpvec[i], *pvec);
        }

        if (clip1 != 0)
        {
            return 0;
        }
#endif

        ymax_flg = 1;
        ymin_flg = 1;
        xmax_flg = 1;
        xmin_flg = 1;

        for (i = 0; i < 8; i++)
        {
            if (clip_value[0] < tmpvec[i][0])
            {
                xmin_flg = 0;
            }

            if (tmpvec[i][0] < clip_value[1])
            {
                xmax_flg = 0;
            }

            if (clip_value[2] < tmpvec[i][1])
            {
                ymin_flg = 0;
            }

            if (tmpvec[i][1] < clip_value[3])
            {
                ymax_flg = 0;
            }
        }

        if (xmin_flg | xmax_flg | ymin_flg | ymax_flg)
        {
            return 0;
        }
    }
    else
    {
#if SG_CLIP_NEON
        box_edge = ClipBoxNeon(ed, pvec);
        if (box_edge < 0)
            return 0;
#else
        pvec = (sceVu0FVECTOR *) &prim[4];

        clip1 = 0x3f;

        for (i = 0; i < 8; i++, pvec++)
        {
            clip1 &= BoundClip(ed[i], *pvec);
        }

        if (clip1 != 0)
        {
            return 0;
        }
#endif
    }

    if (wscissor_flg != 0)
    {
        Vu0LoadMatrix(lcp[prim[2]].lwmtx);

        pvec = (sceVu0FVECTOR *) &prim[4];

        for (i = 0; i < 8; i++, pvec++)
        {
            Vu0ApplyVectorInline(tmpvec[i], *pvec);
        }

        if (wscissor_upper[1] != 0.0f && wscissor_upper[1] < tmpvec[0][1]
            && wscissor_upper[1] < vec_690[0][1])
        {
            return 0;
        }

        if (wscissor_lower[1] != 0.0f && wscissor_lower[1] > tmpvec[0][1]
            && wscissor_lower[1] > vec_690[0][1])
        {
            return 0;
        }
    }

#ifdef __vita__
    if (!draw_bounds)
        MikuPan_SetModelTransformMatrix(lcp[prim[2]].lwmtx);
#endif
    lcp[prim[2]].camin = 1;

#if SG_CLIP_NEON
    if (box_edge >= 0)
    {
        edge_check = box_edge;
        return 1;
    }
#endif
    clip1 = ClipCheck(ed);
    clip1 |= ClipCheck(vec_6e0);

    if (clip1 & 0xffffff)
    {
        edge_check = 1;
    }
    else
    {
        edge_check = 0;
    }

    return 1;
}

int CheckBoundingBoxEdge(u_int *prim)
{
    sceVu0FVECTOR *pvec;
    int clip;
    sceVu0FVECTOR *tmpvec;

    tmpvec = (sceVu0FVECTOR *) &SCRATCHPAD[0x620];

    _SetMulMatrix(SgCMtx, lcp[prim[2]].lwmtx);

    pvec = (sceVu0FVECTOR *) &prim[4];

    Vu0ApplyVectorInline(tmpvec[0], pvec[0]);
    Vu0ApplyVectorInline(tmpvec[1], pvec[1]);
    Vu0ApplyVectorInline(tmpvec[2], pvec[2]);
    Vu0ApplyVectorInline(tmpvec[3], pvec[3]);

    clip = ClipCheck(&tmpvec[0]);

    Vu0ApplyVectorInline(tmpvec[4], pvec[4]);
    Vu0ApplyVectorInline(tmpvec[5], pvec[5]);
    Vu0ApplyVectorInline(tmpvec[6], pvec[6]);
    Vu0ApplyVectorInline(tmpvec[7], pvec[7]);

    clip |= ClipCheck(&tmpvec[4]);

    return (clip & 0x00ffffff) != 0;
}

void SgSetFog(float min, float max, float near, float far, int r, int g, int b)
{
    u_int *datap;

    min /= 255.0f;
    max /= 255.0f;

    fog_value[0] = min;
    fog_value[1] = max;
    fog_value[2] = (((min - max) * (far + near)) / (far - near) + (min + max)) / 2;
    fog_value[3] = (far * near * (max - min)) / (far - near);

    float fog_colour[4];

    fog_colour[0] = (float)r / 255.0f;
    fog_colour[1] = (float)g / 255.0f;
    fog_colour[2] = (float)b / 255.0f;
    fog_colour[3] = 1.0f;

    datap = (u_int *) getObjWrk();

    datap[0] = 0;
    datap[1] = 0;
    datap[2] = VU0_MICRO_ADDR;
    datap[3] = 0x50000002;

    *(u_long *) &datap[4] =
        SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    *(u_long *) &datap[6] = SCE_GIF_PACKED_AD;

    *(u_long *) &datap[8] = SCE_GS_SET_FOGCOL(r, g, b);
    *(u_long *) &datap[10] = SCE_GS_FOGCOL;

    MikuPan_SetUniform4fvToAllShaders(fog_value, "uFog");
    MikuPan_SetUniform4fvToAllShaders(fog_colour, "uFogColor");

    min *= 255.0f;
    max *= 255.0f;

    fog_value[0] = min;
    fog_value[1] = max;
    fog_value[2] = (((min - max) * (far + near)) / (far - near) + (min + max)) / 2;
    fog_value[3] = (far * near * (max - min)) / (far - near);

    AppendDmaBuffer(3);
    FlushModel(0);
}

void SgSetWScissorBox(float ax, float ay, float az, float bx, float by,
                      float bz)
{
    if (ax == 0.0f && ay == 0.0f && az == 0.0f && bx == 0.0f && by == 0.0f
        && bz == 0.0f)
    {
        wscissor_flg = 0;
    }
    else
    {
        wscissor_flg = 1;

        wscissor_upper[0] = ax;
        wscissor_upper[1] = ay;
        wscissor_upper[2] = az;

        wscissor_lower[0] = bx;
        wscissor_lower[1] = by;
        wscissor_lower[2] = bz;
    }
}

void _SetMulMatrixBB(sceVu0FMATRIX m0, sceVu0FMATRIX m1, sceVu0FMATRIX lw)
{
    asm_1__CheckBoundingBox(m0, m1, lw);
}

MIKUPAN_NAMESPACE_END
