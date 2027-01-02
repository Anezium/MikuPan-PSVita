#include "mikupan/mikupan_region.h"
#include "mirror.h"
#include "cglm/mat4.h"
#include "cglm/vec4.h"
#include "common.h"
#include "typedefs.h"

#include "ee/eestruct.h"
#include "sce/libvu0.h"

#include "graphics/graph2d/effect_sub.h"
#include "graphics/graph3d/gra3d.h"
#include "graphics/graph3d/libsg.h"
#include "graphics/graph3d/sgcam.h"
#include "graphics/graph3d/sgdma.h"
#include "graphics/graph3d/sglib.h"
#include "graphics/graph3d/sglight.h"
#include "graphics/graph3d/sgsu.h"
#include "graphics/graph3d/sgsup.h"
#ifdef __vita__
#include "enums.h"
#include "graphics/motion/motion.h"
#include "ingame/ig_glob.h"
#include "ingame/map/door_ctl.h"
#include "main/glob.h"
#endif
#include "mikupan/rendering/mikupan_profiler.h"
#include "mikupan/rendering/mikupan_renderer.h"
#include "mikupan/rendering/mikupan_shader.h"
#include "os/system.h"

#include <math.h>


MIKUPAN_NAMESPACE_BEGIN

int mirror_points = 0;

static int mxmax;
static int mxmin;
static int mymax;
static int mymin;
static float mzmax;
static float mzmin;

sceVu0FMATRIX mir_mtx = {0};
sceVu0FVECTOR mir_norm = {0};
sceVu0FVECTOR mir_center = {0};
sceVu0FVECTOR mirror_lpos[5] = {0};
sceVu0FVECTOR mirror_cval[5] = {0};

#define GET_MESH_TYPE(intpointer) (((char *) intpointer)[13])
#define GET_MESH_GLOOPS(intpointer) ((int) ((char *) intpointer)[14])
#define GET_MESH_UNK(intpointer) (((short *) intpointer)[11])

#define SCRATCHPAD ((u_char *) ps2_virtual_scratchpad)

#define VU0_CLIP_X_POS (1 << 0)
#define VU0_CLIP_X_NEG (1 << 1)
#define VU0_CLIP_Y_POS (1 << 2)
#define VU0_CLIP_Y_NEG (1 << 3)
#define VU0_CLIP_Z_POS (1 << 4)
#define VU0_CLIP_Z_NEG (1 << 5)

sceVu0FMATRIX work_mirror = {0}; // in [vf25:vf28]

static inline void inline_asm__mirror_c_line_38(sceVu0FMATRIX m0)
{
    memcpy(work_mirror, m0, sizeof(sceVu0FMATRIX));
}

static inline void inline_asm__mirror_c_line_47(sceVu0FVECTOR v0,
                                                sceVu0FVECTOR v1)
{
    sceVu0FVECTOR *wk = work_mirror; // in [vf25:vf28]
    vec4 out = {0};

    out[0] = (wk[0][0] * v1[0]) + (wk[1][0] * v1[1]) + (wk[2][0] * v1[2]) + (wk[3][0] *  1.0f);
    out[1] = (wk[0][1] * v1[0]) + (wk[1][1] * v1[1]) + (wk[2][1] * v1[2]) + (wk[3][1] *  1.0f);
    out[2] = (wk[0][2] * v1[0]) + (wk[1][2] * v1[1]) + (wk[2][2] * v1[2]) + (wk[3][2] *  1.0f);
    out[3] = (wk[0][3] * v1[0]) + (wk[1][3] * v1[1]) + (wk[2][3] * v1[2]) + (wk[3][3] *  1.0f);

    glm_vec4_copy(out, v0);
}

static inline void inline_asm__mirror_c_line_62(MNODE *nm, sceVu0FVECTOR vp)
{
    sceVu0FVECTOR *wk = work_mirror; // in [vf25:vf28]
    sceVu0FVECTOR clip;

    clip[0] = (wk[0][0] * vp[0]) + (wk[1][0] * vp[1]) + (wk[2][0] * vp[2]) + (wk[3][0] *  1.0f);
    clip[1] = (wk[0][1] * vp[0]) + (wk[1][1] * vp[1]) + (wk[2][1] * vp[2]) + (wk[3][1] *  1.0f);
    clip[2] = (wk[0][2] * vp[0]) + (wk[1][2] * vp[1]) + (wk[2][2] * vp[2]) + (wk[3][2] *  1.0f);
    clip[3] = (wk[0][3] * vp[0]) + (wk[1][3] * vp[1]) + (wk[2][3] * vp[2]) + (wk[3][3] *  1.0f);

    memcpy(nm->vp, vp, sizeof(sceVu0FVECTOR));
    memcpy(nm->clip, clip, sizeof(sceVu0FVECTOR));
}

static int work_clip;

// Man, why?, just keep them in a single function...
// I assume it's always paired with `GetClipValue`
static inline void inline_asm__mirror_c_line_96(sceVu0FVECTOR v0)
{
    int ret = 0;

    if (v0[0] > +fabsf(v0[3])) ret |= VU0_CLIP_X_POS;
    if (v0[0] < -fabsf(v0[3])) ret |= VU0_CLIP_X_NEG;
    if (v0[1] > +fabsf(v0[3])) ret |= VU0_CLIP_Y_POS;
    if (v0[1] < -fabsf(v0[3])) ret |= VU0_CLIP_Y_NEG;
    if (v0[2] > +fabsf(v0[3])) ret |= VU0_CLIP_Z_POS;
    if (v0[2] < -fabsf(v0[3])) ret |= VU0_CLIP_Z_NEG;

    work_clip = ret;
}

static int GetClipValue()
{
    return work_clip;
}

struct MirrorProjection
{
    int x;
    int y;
    float depth;
};

static inline bool ProjectMirrorPoint(const sceVu0FVECTOR vp, MirrorProjection &out)
{
    const auto *screen = work_matrix_1;
    const auto *view = work_matrix_0;
    const float x = screen[0][0] * vp[0] + screen[1][0] * vp[1] + screen[2][0] * vp[2] + screen[3][0];
    const float y = screen[0][1] * vp[0] + screen[1][1] * vp[1] + screen[2][1] * vp[2] + screen[3][1];
    const float w = screen[0][3] * vp[0] + screen[1][3] * vp[1] + screen[2][3] * vp[2] + screen[3][3];
    if (w == 0.0f) return false;
    const float r = 1.0f / w;
    const float sx = (x * r) * 16.0f;
    const float sy = (y * r) * 16.0f;
    // The projected GS coordinates are 16-bit. Leave ample room for
    // clipping precision while rejecting non-finite projections before
    // conversion and keeping the signed area sum in range.
    if (!(fabsf(sx) < 16777216.0f && fabsf(sy) < 16777216.0f))
        return false;
    const float depth = view[0][2] * vp[0] + view[1][2] * vp[1] + view[2][2] * vp[2] + view[3][2] * vp[3];
    out = {(int)sx, (int)sy, depth};
    return true;
}

static float ClampMirrorNdc(float value)
{
    if (value < -1.0f) return -1.0f;
    if (value > 1.0f) return 1.0f;
    return value;
}

static void ConvertMirrorClipToGsBounds(sceVu0FVECTOR clip,
                                        int *xmin, int *ymin,
                                        int *xmax, int *ymax)
{
    float minx = ClampMirrorNdc(clip[0]);
    float maxx = ClampMirrorNdc(clip[1]);
    float miny = ClampMirrorNdc(clip[2]);
    float maxy = ClampMirrorNdc(clip[3]);

    if (maxx < minx)
    {
        float tmp = minx;
        minx = maxx;
        maxx = tmp;
    }

    if (maxy < miny)
    {
        float tmp = miny;
        miny = maxy;
        maxy = tmp;
    }

    *xmin = (int)((1728.0f + (minx + 1.0f) * 320.0f) * 16.0f);
    *xmax = (int)((1728.0f + (maxx + 1.0f) * 320.0f) * 16.0f);
    *ymin = (int)((1936.0f + (1.0f - maxy) * 112.0f) * 16.0f);
    *ymax = (int)((1936.0f + (1.0f - miny) * 112.0f) * 16.0f);
}

static void SetMirrorBoundsFromClipValue(sceVu0FVECTOR clip)
{
    ConvertMirrorClipToGsBounds(clip, &mxmin, &mymin, &mxmax, &mymax);
}

static void UnionMirrorClipBounds(sceVu0FVECTOR dst, const sceVu0FVECTOR src)
{
    if (src[0] < dst[0]) dst[0] = src[0];
    if (src[1] > dst[1]) dst[1] = src[1];
    if (src[2] < dst[2]) dst[2] = src[2];
    if (src[3] > dst[3]) dst[3] = src[3];
}

static void UnionMirrorGsBounds(int *xmin, int *ymin, int *xmax, int *ymax,
                                int other_xmin, int other_ymin,
                                int other_xmax, int other_ymax)
{
    if (other_xmin < *xmin) *xmin = other_xmin;
    if (other_ymin < *ymin) *ymin = other_ymin;
    if (other_xmax > *xmax) *xmax = other_xmax;
    if (other_ymax > *ymax) *ymax = other_ymax;
}

static int GetMirrorClipFromCurrentGlCamera(sceVu0FVECTOR out_clip)
{
    mat4 model;
    mat4 world_clip_view;
    int valid = 0;

    if (mirror_points <= 0)
    {
        return 0;
    }

    glm_mat4_make((float *) &SCRATCHPAD[0x430], model);
    glm_mat4_make(MikuPan_GetWorldClipView(), world_clip_view);

    out_clip[0] =  1.0f;
    out_clip[1] = -1.0f;
    out_clip[2] =  1.0f;
    out_clip[3] = -1.0f;

    for (int i = 0; i < mirror_points; i++)
    {
        vec4 local = {
            mirror_lpos[i][0],
            mirror_lpos[i][1],
            mirror_lpos[i][2],
            1.0f
        };
        vec4 world = {0};
        vec4 clip = {0};
        float w;
        float x;
        float y;

        glm_mat4_mulv(model, local, world);
        glm_mat4_mulv(world_clip_view, world, clip);

        w = fabsf(clip[3]);
        if (w < 0.0001f)
        {
            continue;
        }

        x = clip[0] / w;
        y = clip[1] / w;

        if (x < out_clip[0]) out_clip[0] = x;
        if (x > out_clip[1]) out_clip[1] = x;
        if (y < out_clip[2]) out_clip[2] = y;
        if (y > out_clip[3]) out_clip[3] = y;
        valid = 1;
    }

    if (!valid)
    {
        return 0;
    }

    return 1;
}

int CheckMirrorModel(void *sgd_top)
{
    u_int *prim;
    HeaderSection *hs;

    hs = (HeaderSection *) sgd_top;

    //prim = (u_int *)hs->primitives;

    prim = GetTopProcUnitHeaderPtr(hs, 0);

    if (prim == NULL)
    {
        return 0;
    }

    while (prim[0])
    {
        if (prim[1] == 0x40)
        {
            return prim[2];
        }

        //prim = (u_int *)prim[0];
        prim = GetNextProcUnitHeaderPtr(prim);
    }

    return 0;
}

static inline void inline_asm__mirror_c_line_207(MNODE *dst, MNODE *src)
{
    Vu0CopyVector(dst->vp, src->vp);
    Vu0CopyVector(dst->clip, src->clip);
}

void MirrorInterPNode(MNODE *dst, MNODE *inner, MNODE *outer, ClipData *cldata)
{
    float alpha;
    float ialpha;

    // On the negative X/Y/Z planes the signed distance decreases
    // towards the exterior. Only a zero denominator is degenerate.
    const float a = inner->clip[cldata->xyz] - cldata->sgn * inner->clip[3];
    const float b = outer->clip[cldata->xyz] - cldata->sgn * outer->clip[3];
    const float denom = b - a;
    alpha = denom != 0.0f ? __builtin_fabsf(a / denom) : 0.0f;
    if (alpha > 1.0f) alpha = 1.0f;
    ialpha = 1.0f - alpha;

    dst->vp[0] = inner->vp[0] * ialpha + outer->vp[0] * alpha;
    dst->vp[1] = inner->vp[1] * ialpha + outer->vp[1] * alpha;
    dst->vp[2] = inner->vp[2] * ialpha + outer->vp[2] * alpha;
    dst->vp[3] = 1.0f;

    inline_asm__mirror_c_line_47(dst->clip, dst->vp);
}

void SliceMirrorPolygon(MFlipNode *fn, ClipData *cldata)
{
    // This pass clips a single plane. Test only its signed coordinate,
    // with the same absolute W used by VCLIP. The tenth slot in each
    // scratch array holds the closing copy of the first vertex.
    int n = 0;
    for (int i = 0; i < fn->nodes; ++i)
    {
        MNODE *a = &fn->in[i];
        MNODE *b = &fn->in[i + 1];
        const bool a_out = cldata->sgn * a->clip[cldata->xyz] > fabsf(a->clip[3]);
        const bool b_out = cldata->sgn * b->clip[cldata->xyz] > fabsf(b->clip[3]);
        if (!a_out)
        {
            if (n >= 9) { fn->nodes = 0; return; }
            inline_asm__mirror_c_line_207(&fn->out[n++], a);
        }
        if (a_out == b_out)
            continue;

        // A vertex exactly on this plane is already in the output.
        MNODE *inside = a_out ? b : a;
        if (inside->clip[cldata->xyz] == cldata->sgn * inside->clip[3])
            continue;
        if (n >= 9) { fn->nodes = 0; return; }
        MirrorInterPNode(&fn->out[n++], inside, a_out ? a : b, cldata);
    }

    if (n > 0)
        inline_asm__mirror_c_line_207(&fn->out[n], &fn->out[0]);
    fn->nodes = n;
    MNODE *swap = fn->in;
    fn->in = fn->out;
    fn->out = swap;
}

void CalcScreenMirror(sceVu0FVECTOR vp0, sceVu0FVECTOR vp1, sceVu0FVECTOR vp2,
                      float sgn)
{
    int i;
    int allclip;
    MFlipNode *fn;
    sceVu0FVECTOR v0;
    sceVu0FVECTOR v1;
    sceVu0FVECTOR v2;
    static ClipData cldata[6] = {
        {16, 2,  1.0f},
        {32, 2, -1.0f},
        { 1, 0,  1.0f},
        { 2, 0, -1.0f},
        { 4, 1,  1.0f},
        { 8, 1, -1.0f},
    };

    fn = (MFlipNode *) &SCRATCHPAD[0x6c0];

    fn->in = (MNODE *) fn;
    fn->out = (MNODE *) &SCRATCHPAD[0x800];

    v0[0] = vp0[0];
    v0[1] = vp0[1];
    v0[2] = vp0[2];
    v0[3] = 1.0f;

    v1[0] = vp1[0];
    v1[1] = vp1[1];
    v1[2] = vp1[2];
    v1[3] = 1.0f;

    v2[0] = vp2[0];
    v2[1] = vp2[1];
    v2[2] = vp2[2];
    v2[3] = 1.0f;

    inline_asm__mirror_c_line_62(&fn->in[0], v0);
    inline_asm__mirror_c_line_62(&fn->in[1], v1);
    inline_asm__mirror_c_line_62(&fn->in[2], v2);
    inline_asm__mirror_c_line_62(&fn->in[3], v0);

    fn->nodes = 3;

    inline_asm__mirror_c_line_96(fn->in[0].clip);
    allclip = GetClipValue() & 0x3f;

    inline_asm__mirror_c_line_96(fn->in[1].clip);
    allclip |= GetClipValue() & 0x3f;

    inline_asm__mirror_c_line_96(fn->in[2].clip);
    allclip |= GetClipValue() & 0x3f;

    if (allclip & (0x20 | 0x10))
    {
        if (allclip & cldata[0].mask)
        {
            SliceMirrorPolygon(fn, &cldata[0]);
        }

        if (allclip & cldata[1].mask)
        {
            SliceMirrorPolygon(fn, &cldata[1]);
        }

        for (i = 0; i < fn->nodes; i++)
        {
            inline_asm__mirror_c_line_96(fn->in[i].clip);
            allclip |= GetClipValue() & 0x3f;
        }
    }

    for (i = 2; i < 6; i++)
    {
        if (allclip & cldata[i].mask)
        {
            SliceMirrorPolygon(fn, &cldata[i]);
        }
    }

    if (fn->nodes <= 2)
        return;

    // A convex triangle gains at most one vertex per clip plane. At a
    // corner the first three projected points can coincide or be collinear.
    // Sum the signed area of the whole fan in the original GS coordinates.
    MirrorProjection p[9];
    long long area = 0;
    for (i = 0; i < fn->nodes; ++i)
    {
        if (!ProjectMirrorPoint(fn->in[i].vp, p[i])) return;
        if (i >= 2)
        {
            area += ((long long)p[i - 1].x - p[0].x) * ((long long)p[i].y - p[0].y)
                  - ((long long)p[i - 1].y - p[0].y) * ((long long)p[i].x - p[0].x);
        }
    }

    if (area == 0 && allclip) return;
    if (sgn > 0.0f ? area >= 0 : area <= 0)
    {
        mzmax = 2000000.0f;
        return;
    }

    for (i = 0; i < fn->nodes; ++i)
    {
        if (mxmax < p[i].x) mxmax = p[i].x;
        if (p[i].x < mxmin) mxmin = p[i].x;
        if (mymax < p[i].y) mymax = p[i].y;
        if (p[i].y < mymin) mymin = p[i].y;
        if (p[i].depth < mzmax) mzmax = p[i].depth;
        if (mzmin < p[i].depth)
        {
            mzmin = p[i].depth;
            Vu0CopyVector(mir_center, fn->in[i].vp);
        }
    }
}

void AppendLocalMPos(sceVu0FVECTOR vp)
{
    if (mirror_points >= 5)
    {
        return;
    }

    Vu0CopyVector(mirror_lpos[mirror_points], vp);

    inline_asm__mirror_c_line_47(mirror_cval[mirror_points], vp);

    mirror_points++;
}

int MakeMirrorEnvironment(u_int *prim)
{
    int i;
    int j;
    int loops;
    int gloops;
    int mtype;
    int disp_flg;
    sceVu0FVECTOR cp;
    float sgn;
    float *vp;
    sceVu0FVECTOR vertex = {0};

    mzmin = 0.0f;
    mzmax = 1000000.0f;
    mxmin = 0xa800;
    mxmax = 0;
    mymin = 0xa800;
    mymax = 0;

    mtype = GET_MESH_TYPE(prim);
    gloops = GET_MESH_GLOOPS(prim);

    i = GET_MESH_UNK(prim);

    if (i == 0)
    {
        return 0;
    }

    prim += i;

    vertex[3] = 1.0f;

    disp_flg = 1;

    switch (mtype)
    {
        case 0x12:
            vp = (float *) &vuvnprim[14];

            for (j = 0; j < gloops; j++)
            {
                prim = GetNextUnpackAddr(prim);

                loops = ((u_char *) prim)[2];
                loops -= 2;

                prim++;

                vertex[0] = vp[0];
                vertex[1] = vp[1];
                vertex[2] = vp[2];
                AppendLocalMPos(vertex);

                vertex[0] = vp[6];
                vertex[1] = vp[7];
                vertex[2] = vp[8];
                AppendLocalMPos(vertex);

                prim += 6;
                vp += 12;
                sgn = 1.0f;

                for (i = 0; i < loops; i++)
                {
                    if (prim[0] != 1)
                    {
                        vertex[0] = vp[0];
                        vertex[1] = vp[1];
                        vertex[2] = vp[2];
                        AppendLocalMPos(vertex);

                        CalcScreenMirror(&vp[-12], &vp[-6], &vp[0], sgn);

                        if (mzmax > 1000000.0f)
                        {
                            disp_flg = 0;
                        }
                    }

                    prim += 3;
                    vp += 6;
                    sgn = -sgn;
                }
            }
            break;
        case 0x32:
            vp = (float *) &vuvnprim[14];
            vp = (float *) ((int64_t) vp + ((short *) vuvnprim)[5] * 12);

            for (j = 0; j < gloops; j++)
            {
                prim = GetNextUnpackAddr(prim);

                loops = ((u_char *) prim)[2];
                loops -= 2;

                prim++;

                vertex[0] = vp[0];
                vertex[1] = vp[1];
                vertex[2] = vp[2];
                AppendLocalMPos(vertex);

                vertex[0] = vp[3];
                vertex[1] = vp[4];
                vertex[2] = vp[5];
                AppendLocalMPos(vertex);

                prim += 6;
                vp += 6;
                sgn = 1.0f;

                for (i = 0; i < loops; i++)
                {
                    if (prim[0] != 1)
                    {
                        vertex[0] = vp[0];
                        vertex[1] = vp[1];
                        vertex[2] = vp[2];
                        AppendLocalMPos(vertex);

                        CalcScreenMirror(&vp[-6], &vp[-3], &vp[0], sgn);

                        if (mzmax > 1000000.0f)
                        {
                            disp_flg = 0;
                        }
                    }

                    prim += 3;
                    vp += 3;
                    sgn = -sgn;
                }
            }
            break;
        default:
            return 0;
    }

    mxmax += 16;
    mxmin -= 16;
    mymax += 16;
    mymin -= 16;

    if (0x280 < (mxmax / 16) - 0x6c0)
    {
        mxmax = 0x9400;
    }

    if ((mxmin / 16) + -0x6c0 < 0)
    {
        mxmin = 0x6c00;
    }

    if (0xe0 < (mymax / 16) - 0x790)
    {
        mymax = 0x8700;
    }

    if ((mymin / 16) - 0x790 < 0)
    {
        mymin = 0x7900;
    }

    return 1;
}

void MirrorPrim(u_int *prim)
{
    if (prim == NULL)
    {
        return;
    }

    while (prim[0] != 0)
    {
        switch (prim[1])
        {
            case 0:
                vuvnprim = prim;
                break;
            case 1:
                SetVUMeshDataP(prim);
                break;
            case 2:
                SetMaterialDataVU(prim);
                break;
            case 3:
                Vu0CopyMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x430],
                              lcp[prim[2]].lwmtx);
                _MulMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x90], SgWSMtx,
                           *(sceVu0FMATRIX *) &SCRATCHPAD[0x430]);
                break;
            case 4:
                if (BoundingBoxCalcP(prim) == 0)
                {
                    return;
                }
                break;
            case 5:
                GsImageProcess(prim);
                break;
            case 10:
                LoadTRI2Files(prim);
        }

        prim = GetNextProcUnitHeaderPtr(prim);
    }
}

int PreMirrorPrim(SgCAMERA *camera, u_int *prim)
{
    sceVu0FMATRIX tmpmat;
    int mir_flag = 0;

    if (prim == NULL)
    {
        return 0;
    }

    while (prim[0] != 0)
    {
        switch (prim[1])
        {
            case 0:
                vuvnprim = prim;
                break;
            case 1:
                mirror_points = 0;

                _MulMatrix(tmpmat, camera->wv,
                           *(sceVu0FMATRIX *) &SCRATCHPAD[0x430]);
                Vu0LoadMatrix(tmpmat);

                inline_asm__mirror_c_line_38(*(sceVu0FMATRIX *) &SCRATCHPAD[0xd0]);
                _SetRotTransPersMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x90]);

                return MakeMirrorEnvironment(prim);
            case 3:
                Vu0CopyMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x430], lcp[prim[2]].lwmtx);
                _MulMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x90], SgWSMtx, *(sceVu0FMATRIX *) &SCRATCHPAD[0x430]);
                break;
            case 4:
                mir_flag = CheckBoundingBox(prim);

                if (mir_flag == 0)
                {
                    return 0;
                }

                _MulMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0xd0], SgCMVtx, *(sceVu0FMATRIX *) &SCRATCHPAD[0x430]);
                break;
        }

        prim = GetNextProcUnitHeaderPtr(prim);
    }

    return mir_flag;
}

void MirrorBufferFlush(int tlen)
{
    u_int *datap;

    datap = (u_int *) getObjWrk();

    datap[0] = 0x11000000;
    datap[1] = 0;
    datap[2] = 0;
    datap[3] = DMAcall | tlen;

    AppendDmaBuffer(tlen + 1);

    FlushModel(0);
}

static inline void inline_asm__mirror_c_line_639(sceVu0FVECTOR v0,
                                                 sceVu0FVECTOR v1,
                                                 sceVu0FVECTOR v2,
                                                 sceVu0FVECTOR v3)
{
    sceVu0FVECTOR tmp0, tmp1;

    tmp0[0] = v2[0] - v1[0];
    tmp0[1] = v2[1] - v1[1];
    tmp0[2] = v2[2] - v1[2];
    tmp0[3] = v2[3] - v1[3];

    tmp1[0] = v3[0] - v2[0];
    tmp1[1] = v3[1] - v2[1];
    tmp1[2] = v3[2] - v2[2];
    tmp1[3] = v3[3] - v2[3];

    v0[0] = tmp0[1] * tmp1[2] - tmp1[1] * tmp0[2];
    v0[1] = tmp0[2] * tmp1[0] - tmp1[2] * tmp0[0];
    v0[2] = tmp0[0] * tmp1[1] - tmp1[0] * tmp0[1];
}

void CalcMirrorMatrix(SgCAMERA *camera)
{
    sceVu0FMATRIX tmpmat = {0};
    sceVu0FVECTOR centerpos = {0};
    sceVu0FVECTOR norm = {0};
    float center_dot;

    (void)camera;

    Vu0AddVector(centerpos, mirror_lpos[0], mirror_lpos[1]);
    Vu0AddVector(centerpos, centerpos, mirror_lpos[2]);
    Vu0AddVector(centerpos, centerpos, mirror_lpos[3]);

    sceVu0ScaleVector(centerpos, centerpos, 0.25f);

    Vu0LoadMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x430]);

    Vu0ApplyVectorInline(centerpos, centerpos);

    inline_asm__mirror_c_line_639(norm, mirror_lpos[0], mirror_lpos[1],
                                  mirror_lpos[2]);

    _ApplyMatrixXYZ(norm, *(sceVu0FMATRIX *) &SCRATCHPAD[0x430], norm);
    _NormalizeVector(norm, norm);

    sceVu0UnitMatrix(tmpmat);

    center_dot = sceVu0InnerProduct(norm, centerpos);

    tmpmat[0][0] = 1.0f - 2.0f * norm[0] * norm[0];
    tmpmat[0][1] =       - 2.0f * norm[0] * norm[1];
    tmpmat[0][2] =       - 2.0f * norm[0] * norm[2];

    tmpmat[1][0] =       - 2.0f * norm[1] * norm[0];
    tmpmat[1][1] = 1.0f - 2.0f * norm[1] * norm[1];
    tmpmat[1][2] =       - 2.0f * norm[1] * norm[2];

    tmpmat[2][0] =       - 2.0f * norm[2] * norm[0];
    tmpmat[2][1] =       - 2.0f * norm[2] * norm[1];
    tmpmat[2][2] = 1.0f - 2.0f * norm[2] * norm[2];

    tmpmat[3][0] = 2.0f * center_dot * norm[0];
    tmpmat[3][1] = 2.0f * center_dot * norm[1];
    tmpmat[3][2] = 2.0f * center_dot * norm[2];

    Vu0CopyVector(mir_center, centerpos);
    Vu0CopyVector(mir_norm, norm);

    Vu0CopyMatrix(mir_mtx, tmpmat);
}

#ifdef __vita__
void MikuPan_InvalidateMirrorReuse();

static float MirrorDistanceSquared(const float *a, const float *b)
{
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x*x + y*y + z*z;
}

// The renderer permits reuse only on the tick immediately after an update.
// Thus whenever reuse is possible the previous observation was a render.
static bool MirrorSceneChanged(const SgCAMERA *cam)
{
    struct Pose { float pos[3], rot[3]; u_short model, id; u_char room; };
    static Pose poses[sizeof(furn_wrk) / sizeof(furn_wrk[0])];
    static float player[3], yaw, lamp[3], direction[3], projection[9];
    static bool lit, was_moving;
    const float params[] = {cam->fov, cam->nearz, cam->farz, cam->ax, cam->ay,
                            cam->cx, cam->cy, cam->zmin, cam->zmax};
    const auto &move = plyr_wrk.move_box;
    // Allow a walking step and hand bob. Larger displacements and turns
    // should not leave a second pose in the glass.
    const int anim = plyr_wrk.anime_no;
    const bool running = anim == PANI_RUN_L || anim == PANI_RUN_R ||
                         (anim >= PANI_RUN_UP_LONG_L && anim <= PANI_RUN_DOWN_SHORT_R);
    const float step2 = MirrorDistanceSquared(player, move.pos);
    bool changed = !(step2 <= 16.f*16.f) || (running && step2 > 1.f) ||
                   !(fabsf(yaw - move.rot[1]) <= 0.035f) ||
                   memcmp(projection, params, sizeof(params)) != 0;
    memcpy(projection, params, sizeof(params));
    memcpy(player, move.pos, sizeof(player));
    yaw = move.rot[1];

    // Use the same light as CalcReflectLight. Its direction is not unit
    // length, so compare relative to its magnitude (~0.7 degree tolerance).
    const auto &lights = room_wrk.mylight[0];
    changed |= lit != (lights.spot_num > 0);
    lit = lights.spot_num > 0;
    if (lit)
    {
        const auto &spot = lights.spot[0];
        const float *d = spot.direction;
        const float len2 = d[0]*d[0] + d[1]*d[1] + d[2]*d[2];
        changed |= !(MirrorDistanceSquared(direction, d) <= 0.000144f * len2) ||
                   !(MirrorDistanceSquared(lamp, spot.pos) <= 24.f*24.f);
        memcpy(direction, d, sizeof(direction));
        memcpy(lamp, spot.pos, sizeof(lamp));
    }

    // Auto-closing doors also publish their transforms in furn_wrk.
    for (size_t i = 0; i < sizeof(poses) / sizeof(poses[0]); ++i)
    {
        const auto &f = furn_wrk[i];
        Pose &p = poses[i];
        changed |= p.model != f.furn_no;
        p.model = f.furn_no;
        if (p.model == 0xffff)
            continue;
        changed |= p.id != f.id || p.room != f.room_id ||
                   !(MirrorDistanceSquared(p.pos, f.pos) <= 0.01f) ||
                   !(MirrorDistanceSquared(p.rot, f.rotate) <= 1e-8f);
        p.id = f.id;
        p.room = f.room_id;
        memcpy(p.pos, f.pos, sizeof(p.pos));
        memcpy(p.rot, f.rotate, sizeof(p.rot));
    }

    bool moving = IsDoorOpenCtrlMode() != 0;
    for (const auto &ctrl : cmove_ctrl)
        moving |= ctrl.req != 0;
    for (const auto &ctrl : mim_chodo)
        moving |= ctrl.stat == 2;
    changed |= moving || was_moving;
    was_moving = moving;
    return changed;
}
#endif

void MirrorDraw(SgCAMERA *camera, void *sgd_top,
                void (*render_func)(/* parameters unknown */))
{
    int i;
    int num;
    u_int *pk;
    sceVu0FVECTOR clip_value;
    sceVu0FVECTOR gl_clip_value;
    sceVu0FVECTOR draw_clip_value;
    sceGsScissor bak_scissor;
    sceVu0FVECTOR tmpv;
    HeaderSection *hs;
    int has_gl_clip;
    int draw_xmin;
    int draw_ymin;
    int draw_xmax;
    int draw_ymax;

    hs = (HeaderSection *) sgd_top;

    SetClipValue(-1.0f, 1.0f, -1.0f, 1.0f);

    lcp = GetCoordP(hs);
    blocksm = hs->blocks;
    pk = (u_int *) &hs->primitives;
    sgd_top_addr = sgd_top;

    // PreMirrorPrim can leave before reaching a mesh. The plane needs
    // four local vertices from this mirror, including on the reuse path.
    mirror_points = 0;
    num = CheckMirrorModel(sgd_top);
    if (num == 0 || PreMirrorPrim(camera, (u_int *) GetTopProcUnitHeaderPtr(hs, num)) == 0 ||
        mirror_points < 4)
    {
        mirror_points = 0;
        return;
    }

    clip_value[0] = 1.0f;
    clip_value[1] = -1.0f;
    clip_value[2] = 1.0f;
    clip_value[3] = clip_value[1];

    for (i = 0; i < mirror_points; i++)
    {
        sceVu0DivVectorXYZ(tmpv, mirror_cval[i],
                           __builtin_fabsf(mirror_cval[i][3]));

        if (tmpv[0] < clip_value[0])
        {
            clip_value[0] = tmpv[0];
        }

        if (tmpv[0] > clip_value[1])
        {
            clip_value[1] = tmpv[0];
        }

        if (tmpv[1] < clip_value[2])
        {
            clip_value[2] = tmpv[1];
        }

        if (tmpv[1] > clip_value[3])
        {
            clip_value[3] = tmpv[1];
        }
    }

    if (clip_value[0] < -1.0f)
    {
        clip_value[0] = -1.0f;
    }

    if (clip_value[1] > 1.0f)
    {
        clip_value[1] = 1.0f;
    }

    if (clip_value[2] < -1.0f)
    {
        clip_value[2] = -1.0f;
    }

    if (clip_value[3] > 1.0f)
    {
        clip_value[3] = 1.0f;
    }

    if (mxmax <= mxmin || mymax <= mymin)
    {
        SetMirrorBoundsFromClipValue(clip_value);
    }

    has_gl_clip = GetMirrorClipFromCurrentGlCamera(gl_clip_value);

    draw_clip_value[0] = clip_value[0];
    draw_clip_value[1] = clip_value[1];
    draw_clip_value[2] = clip_value[2];
    draw_clip_value[3] = clip_value[3];

    draw_xmin = mxmin;
    draw_ymin = mymin;
    draw_xmax = mxmax;
    draw_ymax = mymax;

    if (has_gl_clip)
    {
        int gl_xmin;
        int gl_ymin;
        int gl_xmax;
        int gl_ymax;

        gl_clip_value[0] = ClampMirrorNdc(gl_clip_value[0]);
        gl_clip_value[1] = ClampMirrorNdc(gl_clip_value[1]);
        gl_clip_value[2] = ClampMirrorNdc(gl_clip_value[2]);
        gl_clip_value[3] = ClampMirrorNdc(gl_clip_value[3]);

        UnionMirrorClipBounds(draw_clip_value, gl_clip_value);

        ConvertMirrorClipToGsBounds(gl_clip_value,
                                    &gl_xmin, &gl_ymin,
                                    &gl_xmax, &gl_ymax);
        UnionMirrorGsBounds(&draw_xmin, &draw_ymin, &draw_xmax, &draw_ymax,
                            gl_xmin, gl_ymin, gl_xmax, gl_ymax);
    }

    SetClipValue(draw_clip_value[0], draw_clip_value[1],
                 draw_clip_value[2], draw_clip_value[3]);

    bak_scissor = pdrawenv->scissor1;

    pdrawenv->scissor1.SCAX0 = (draw_xmin / 16) + -0x6c0;
    pdrawenv->scissor1.SCAX1 = (draw_xmax / 16) + -0x6c0;
    pdrawenv->scissor1.SCAY0 = (draw_ymin / 16) + -0x790;
    pdrawenv->scissor1.SCAY1 = (draw_ymax / 16) + -0x790;

    SetEnvironment();

#ifdef __vita__
    if (MirrorSceneChanged(camera))
        MikuPan_InvalidateMirrorReuse();
#endif
    // Gra3dDrawMirrorRooms supplies the displayed room for each of its two slots.
    MikuPan_DrawSourceState source;
    MikuPan_DrawSourceGetCurrent(&source);
    const int room_id = source.detail0;
    const int cut=CamChangeCheck();
#ifdef MIKUPAN_USE_GXM_BACKEND
    bool fresh_ok=false, reused_ok=false;
    MikuPan_BlurMirrorEnter();
#endif
    if (MikuPan_ShouldUpdateMirrorTextureEx(disp_frame_counter, sgd_top, room_id,
                                            cut, camera->p, camera->i, camera->roll,
                                            draw_xmin, draw_ymin, draw_xmax, draw_ymax))
    {
        if (MikuPan_BeginMirrorTextureUpdate(draw_xmin, draw_ymin,
                                             draw_xmax, draw_ymax))
        {
            MirrorRender(camera, render_func);
            MikuPan_EndMirrorTextureUpdate();
#ifdef MIKUPAN_USE_GXM_BACKEND
            fresh_ok = MikuPan_HasMirrorTexture();
#endif
            if (MikuPan_HasMirrorTexture())
            {
                MikuPan_MarkMirrorTextureUpdated(disp_frame_counter, sgd_top, room_id,
                                                 camera->p, camera->i, camera->roll,
                                                 draw_xmin, draw_ymin, draw_xmax, draw_ymax);
            }
        }
        else
        {
            MikuPan_EnableMirrorScissorFromGsBounds(draw_xmin, draw_ymin,
                                                    draw_xmax, draw_ymax);
            MirrorRender(camera, render_func);
            MikuPan_ClearMirrorScissorDepth();
            MikuPan_DisableMirrorScissor();
        }
    }
    else
    {
        // CalcReflectLight still needs this mirror's plane after MirrorDraw.
        CalcMirrorMatrix(camera);
#ifdef MIKUPAN_USE_GXM_BACKEND
        reused_ok = MikuPan_HasMirrorTexture();
#endif
    }

    pdrawenv->scissor1 = bak_scissor;

    SetEnvironment();

    lcp = GetCoordP(hs);
    blocksm = hs->blocks;
    sgd_top_addr = sgd_top;

    ClearMaterialCache((HeaderSection *) sgd_top);
    SetUpSortUnit();
    SetClipValue(-1.0f, 1.0f, -1.0f, 1.0f);

#ifdef MIKUPAN_USE_GXM_BACKEND
    MikuPan_BlurMirrorReturn(cut ? 0 : fresh_ok ? 1 : reused_ok ? 2 : 0);
#endif
    int using_mirror_texture = MikuPan_HasMirrorTexture();

    if (using_mirror_texture)
    {
        MikuPan_BindMirrorTextureToAuxSlot();
        MikuPan_SetUniform1iToAllShaders(2, "uMirrorSurfacePass");
    }
    else
    {
        MikuPan_SetUniform1iToAllShaders(1, "uMirrorSurfacePass");
    }

    MirrorPrim((u_int *) GetTopProcUnitHeaderPtr(hs, num));
    MikuPan_SetUniform1iToAllShaders(0, "uMirrorSurfacePass");

    if (using_mirror_texture)
    {
        MikuPan_UnbindMirrorTextureFromAuxSlot();
    }
}

void MirrorRender(SgCAMERA *camera,
                  void (*render_func)(/* parameters unknown */))
{
    sceVu0FVECTOR rreg;
    SgCAMERA mir_camera;

    mir_camera = *camera;
    mir_camera.nearz = mzmax;

    SgSetRefCamera(&mir_camera);
    CalcMirrorMatrix(camera);

    MikuPan_SetupMirrorMtx((float*)mir_mtx);

    sceVu0MulMatrix(mir_camera.ws, mir_camera.ws, mir_mtx);
    sceVu0MulMatrix(mir_camera.wc, mir_camera.wc, mir_mtx);
    sceVu0MulMatrix(mir_camera.wcv, mir_camera.wcv, mir_mtx);

    SgSetWsMtx(mir_camera.ws);
    SgSetClipMtx(mir_camera.wc);
    SgSetClipVMtx(mir_camera.wcv);

    rreg[0] = -1.0f;
    rreg[1] = 0.0f;
    rreg[2] = 0.0f;
    rreg[3] = 0.0f;

    SetVF2Register(rreg);

    MikuPan_SetMirrorReflectionPass(1);
    render_func();
    MikuPan_SetMirrorReflectionPass(0);

    rreg[0] = 1.0f;
    rreg[1] = 0.0f;
    rreg[2] = 0.0f;
    rreg[3] = 0.0f;

    SetVF2Register(rreg);
    SgSetRefCamera(camera);

    MikuPan_Setup3D();
}

MIKUPAN_NAMESPACE_END
