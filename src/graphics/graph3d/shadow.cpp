#include "mikupan/mikupan_region.h"
#include "shadow.h"
#include "common.h"
#include "enums.h"
#include "typedefs.h"

#include "ee/eestruct.h"
#include "sce/libgraph.h"
#include "sce/libvu0.h"

#include "graphics/graph3d/libsg.h"
#include "graphics/graph3d/load3d.h"
#include "graphics/graph3d/sgdma.h"
#include "graphics/graph3d/sgsu.h"
#include "graphics/graph3d/sg_skin_inline.h"
#include "graphics/graph3d/sgsup.h"
// #include "graphics/graph3d/sgsu.h" // LoadSgProg, _SetLWMatrix0, _SetLWMatrix1 should be undeclared
#include "graphics/graph3d/sgcam.h"

#include "graphics/graph3d/sglib.h"
#include "graphics/graph3d/gra3d.h"
#include "ingame/event/ev_main.h"
#include "main/gamemain.h"
#include "main/glob.h"

#define SCRATCHPAD ((u_char *) ps2_virtual_scratchpad)

MIKUPAN_NAMESPACE_BEGIN
#include "data/scamera.h"// SgCAMERA scamera;
MIKUPAN_NAMESPACE_END
#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/mikupan_memory.h"
#include "mikupan/gameplay/mikupan_graph3d_compat.h"
#include "mikupan/rendering/mikupan_renderer.h"
#if defined(__vita__) && defined(MIKUPAN_VITA_QA)
#include "mikupan/rendering/mikupan_profiler.h"
#endif
#include "mikupan/mikupan_config.h"
#include <limits.h>
#include <string.h>
#include <math.h>
MIKUPAN_NAMESPACE_BEGIN



static int write_flg = 0;
static sceVu0FMATRIX *LWSMtx = (sceVu0FMATRIX *) &SCRATCHPAD[0x90];
static sceVu0FMATRIX *LCMtx = (sceVu0FMATRIX *) &SCRATCHPAD[0xd0];
static sceVu0FMATRIX *LIPMatrix = (sceVu0FMATRIX *) &SCRATCHPAD[0x140];
static sceVu0IVECTOR *shadow_col = (sceVu0IVECTOR *) &SCRATCHPAD[0x180];
static u_int *common_vector = NULL;
static int shadow_dbg_flg = 0;
static int shadow_apgnum = -1;

static int write_counter;

static sceVu0FVECTOR ndirection;
static sceVu0FVECTOR spos;
static sceVu0FMATRIX InverseMatrix;
static sceVu0FMATRIX IPMatrix;
static sceVu0FMATRIX CullingMatrix;
static sceVu0FVECTOR wbbox[8];

extern void SHADOWDRAWTYPE0();
extern void SHADOWDRAWTYPE2();
extern void DIVPS_PROLOGUE() ;
extern void DPS_PROLOGUE()   ;

#define SCREENX_TO_GSX_UL(x, swidth) (((2048 - (swidth >> 1)) + (x)) << 4)
#define SCREENY_TO_GSY_UL(y, sheight) (((2048 - (sheight >> 1)) + (y)) << 4)

#define SCREENX_TO_GSX_DR(x, swidth) (((2048 + (swidth >> 1)) + (x)) << 4)
#define SCREENY_TO_GSY_DR(y, sheight) (((2048 + (sheight >> 1)) + (y)) << 4)

#define VU0_CLIP_X_POS (1 << 0)
#define VU0_CLIP_X_NEG (1 << 1)
#define VU0_CLIP_Y_POS (1 << 2)
#define VU0_CLIP_Y_NEG (1 << 3)
#define VU0_CLIP_Z_POS (1 << 4)
#define VU0_CLIP_Z_NEG (1 << 5)

void ShadowDbgOn()
{
    shadow_dbg_flg = 1;
}

void ShadowDbgOff()
{
    shadow_dbg_flg = 0;
}

void ShadowInit()
{
    shadowtex.addr = 0xa0000;
    shadowtex.max_width = 256;
    shadowtex.max_height = 256;
    shadowtex.scale = 1.0176f;
}

void SetShadowTexSize(u_int width, u_int height)
{
    shadowtex.max_width = width;
    shadowtex.max_height = height;
}

void SetShadowTexAddr(u_int addr)
{
    shadowtex.addr = addr;
}

void SetShadowFundamentScale(float size)
{
    shadowtex.fund_scale = size;
}

void SetShadowAssignGroup(int gnum)
{
    shadow_apgnum = gnum;
}

void TransShadowClut()
{
#include "data/shadow_pal.h"// static qword shadow_pal[71];

    shadow_pal[0][0] = 0;
    shadow_pal[0][1] = 0;
    shadow_pal[0][2] = 0;
    shadow_pal[0][3] = DMAcall
                       | (sizeof(shadow_pal) / sizeof(qword)
                          - 1);// could also be a defined value - 1

    *(u_long *) &shadow_pal[1][0] =
        SCE_GIF_SET_TAG(1, SCE_GS_FALSE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 4);
    *(u_long *) &shadow_pal[1][2] =
        0 | SCE_GIF_PACKED_AD << (0 * 4) | SCE_GIF_PACKED_AD << (1 * 4)
        | SCE_GIF_PACKED_AD << (2 * 4) | SCE_GIF_PACKED_AD << (3 * 4);

    *(u_long *) &shadow_pal[2][0] = SCE_GS_SET_BITBLTBUF(
        0, 0, SCE_GS_PSMCT32, shadowtex.addr / 64, 1, SCE_GS_PSMCT32);
    *(u_long *) &shadow_pal[2][2] = SCE_GS_BITBLTBUF;

    *(u_long *) &shadow_pal[3][0] = SCE_GS_SET_TRXPOS(0, 0, 0, 0, 0);
    *(u_long *) &shadow_pal[3][2] = SCE_GS_TRXPOS;

    *(u_long *) &shadow_pal[4][0] = SCE_GS_SET_TRXREG(16, 16);
    *(u_long *) &shadow_pal[4][2] = SCE_GS_TRXREG;

    *(u_long *) &shadow_pal[5][0] = SCE_GS_SET_TRXDIR(0);
    *(u_long *) &shadow_pal[5][2] = SCE_GS_TRXDIR;

    *(u_long *) &shadow_pal[6][0] =
        SCE_GIF_SET_TAG(64, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_IMAGE, 0);

    AppendDmaTag((u_int) shadow_pal,
                 sizeof(shadow_pal)
                     / sizeof(qword));// could also be a defined value
}

void GetShadowTexture()
{
    sceGsStoreImage spi;
}

void DispShadowSprite()
{
    dword *base;
    sceVu0IVECTOR urp;
    sceVu0IVECTOR dlp;

    GetShadowTexture();

    urp[0] = GS_X_COORD(320);// X (DISP_WIDTH/2 ?)
    urp[1] = GS_Y_COORD(8);  // Y
    urp[2] = 0x3A980;        // Z
    urp[3] = 0;              // F

    dlp[0] = GS_X_COORD(448);// X (DISP_HEIGHT ?)
    dlp[1] = GS_Y_COORD(72); // Y
    dlp[2] = 0x3A980;        // Z
    dlp[3] = 0;              // F

    base = (dword *) getObjWrk() + 1;

    base[0][0] =
        SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 6, SCE_GIF_PACKED, 3);
    base[0][1] = 0
                    | SCE_GS_RGBAQ << (0 * 4)
                    | SCE_GS_XYZF2 << (1 * 4)
                    | SCE_GS_XYZF2 << (2 * 4);

    base++;

    ((u_int *) base[0])[0] = 0;   // R
    ((u_int *) base[0])[1] = 0x40;// G
    ((u_int *) base[0])[2] = 0;   // B
    ((u_int *) base[0])[3] = 0x80;// A

    ((u_int *) base[1])[0] = urp[0] - 16;// X
    ((u_int *) base[1])[1] = urp[1] - 16;// Y
    ((u_int *) base[1])[2] = urp[2];     // Z
    ((u_int *) base[1])[3] = 0;          // F

    ((u_int *) base[2])[0] = dlp[0] + 16;// X
    ((u_int *) base[2])[1] = dlp[1] + 16;// Y
    ((u_int *) base[2])[2] = dlp[2];     // Z
    ((u_int *) base[2])[3] = 0;          // F

    base += 3;

    base[0][0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 86, SCE_GIF_PACKED, 7);
    base[0][1] = 0
                 | SCE_GS_TEX0_1 << (0 * 4) | SCE_GS_ST << (1 * 4)
                 | SCE_GS_RGBAQ << (2 * 4) | SCE_GS_XYZF2 << (3 * 4)
                 | SCE_GS_ST << (4 * 4) | SCE_GS_RGBAQ << (5 * 4)
                 | SCE_GS_XYZF2 << (6 * 4);

    base[1][0] =
        SCE_GS_SET_TEX0_1(shadowtex.addr / 64, shadowtex.width / 64,
                          SCE_GS_PSMCT16, shadowtex.width_p, shadowtex.height_p,
                          1, SCE_GS_MODULATE, 0, SCE_GS_PSMCT32, 0, 0, 1);

    base += 2;

    ((float *) base[0])[0] = 0.0f;// S
    ((float *) base[0])[1] = 0.0f;// T
    ((float *) base[0])[2] = 1.0f;// Q
    ((float *) base[0])[3] = 0.0f;// <unused>

    ((u_int *) base[1])[0] = 0x80;// R
    ((u_int *) base[1])[1] = 0x80;// G
    ((u_int *) base[1])[2] = 0x80;// B
    ((u_int *) base[1])[3] = 0x80;// A

    Vu0CopyVector(*(sceVu0FVECTOR *) base[2], *(sceVu0FVECTOR *) urp);// XYZF

    base += 3;

    ((float *) base[0])[0] = 1.0f;// S
    ((float *) base[0])[1] = 1.0f;// T
    ((float *) base[0])[2] = 1.0f;// Q
    ((float *) base[0])[3] = 0.0f;// <unused>

    ((u_int *) base[1])[0] = 0x80;// R
    ((u_int *) base[1])[1] = 0x80;// G
    ((u_int *) base[1])[2] = 0x80;// B
    ((u_int *) base[1])[3] = 0x80;// A

    Vu0CopyVector(*(sceVu0FVECTOR *) base[2], *(sceVu0FVECTOR *) dlp);// XYZF

    AppendDmaBufferFromEndAddress((qword *) (base + 3));
}

void GetInverseMatrix(sceVu0FMATRIX inv, sceVu0FMATRIX org)
{
    int i;
    sceVu0FVECTOR tmpv;
    sceVu0FMATRIX rot;
    sceVu0FMATRIX scale;
    sceVu0FMATRIX trans;

    sceVu0UnitMatrix(rot);
    sceVu0UnitMatrix(trans);
    sceVu0ScaleVector(trans[3], org[3], -1.0f);

    for (i = 0; i < 3; i++)
    {
        rot[i][0] = org[0][i];
        rot[i][1] = org[1][i];
        rot[i][2] = org[2][i];
    }

    sceVu0UnitMatrix(scale);

    tmpv[3] = 0.0f;

    for (i = 0; i < 3; i++)
    {
        scale[i][i] = SgRSqrtf(sceVu0InnerProduct(rot[i], rot[i]));
    }

    _MulMatrix(inv, rot, scale);
    _MulMatrix(inv, inv, trans);
}

void SetVU1HeaderShadow()
{
#if MIKUPAN_VITA_HARDWARE
    return;
#else
    sceVu0FVECTOR *svec;
    sceVu0FVECTOR *dvec;
    int i;

    svec = (sceVu0FVECTOR *) getObjWrk();
    dvec = (sceVu0FVECTOR *) &SCRATCHPAD[0];

    for (i = 0; i < 26; svec++, dvec++, i++)
    {
        Vu0CopyVector(*svec, *dvec);
    }

    AppendDmaBuffer(26);
    FlushModel(0);
#endif
}

static void _CalcWeightedVertexSM(sceVu0FVECTOR dp, sceVu0FVECTOR *v)
{
    calc_skinned_position(dp, v);
}

static void _CalcWeightedVertexBufferSM(sceVu0FVECTOR dp, sceVu0FVECTOR *v)
{
    calc_skinned_position(dp, v);
}


static sceVu0FVECTOR *GetShadowVuvnHostPointer(u_int ps2_addr, int index, int vtype)
{
    void *host_addr = SgSkinHostPtr(ps2_addr);

    if (!host_addr || host_addr == (void *)(intptr_t)-1)
    {
        static int logged = 0;
        if (logged < 16)
        {
            logged++;
            info_log("Shadow VUVN pointer invalid: addr=0x%08x index=%d vtype=%d",
                     ps2_addr, index, vtype);
        }

        return NULL;
    }

    return (sceVu0FVECTOR *)host_addr;
}

static void _CalcVertexSM(sceVu0FVECTOR dp, sceVu0FVECTOR v)
{
    sceVu0FVECTOR *wk0 = work_matrix_0; // in [vf4:vf7]

    // regular matrix*vec multiply
    dp[0] = (wk0[0][0] * v[0]) + (wk0[1][0] * v[1]) + (wk0[2][0] * v[2]) + (wk0[3][0] * v[3]);
    dp[1] = (wk0[0][1] * v[0]) + (wk0[1][1] * v[1]) + (wk0[2][1] * v[2]) + (wk0[3][1] * v[3]);
    dp[2] = (wk0[0][2] * v[0]) + (wk0[1][2] * v[1]) + (wk0[2][2] * v[2]) + (wk0[3][2] * v[3]);
    dp[3] = (wk0[0][3] * v[0]) + (wk0[1][3] * v[1]) + (wk0[2][3] * v[2]) + (wk0[3][3] * v[3]);
}

void CalcVertexBufferShadow(u_int *prim)
{
    int i;
    int j;
    VERTEXLIST *vli;
    sceVu0FVECTOR *vpd;
    sceVu0FVECTOR *vps;

    if (prim[3] == 0)
    {
        return;
    }

    //vli = (VERTEXLIST *) lphead->pWeightedList;
    vli = (VERTEXLIST *) MikuPan_GetHostPointer(lphead->pWeightedList);

    if (vli == NULL)
    {
        return;
    }

    //vps = lphead->pWeightedVertex;
    vps = (sceVu0FVECTOR *)MikuPan_GetHostPointer(lphead->pWeightedVertex);
    vpd = vertex_buffer;
    MikuPan_SgInvalidateVnBuffer();
#if MIKUPAN_VITA_HARDWARE
    const bool use_neon = MikuPan_VertexNeonMatchesScalar();
#endif

    for (i = 0; i < vli->list_num; i++)
    {
#if MIKUPAN_VITA_HARDWARE
        if (use_neon)
        {
            const auto &list = vli->lists[i];
            SgSkinCalcList<false>(vpd, vps, list.vIdx, lcp[list.cn0].lwmtx, lcp[list.cn1].lwmtx);
            vpd += list.vIdx;
            vps += 2 * list.vIdx;
            // Only the final matrix pair is visible to subsequent packets.
            if (i + 1 == vli->list_num)
            {
                _SetLWMatrix0(lcp[list.cn0].lwmtx);
                _SetLWMatrix1(lcp[list.cn1].lwmtx);
            }
            continue;
        }
#endif
        _SetLWMatrix0(lcp[vli->lists[i].cn0].lwmtx);
        _SetLWMatrix1(lcp[vli->lists[i].cn1].lwmtx);

        for (j = 0; j < vli->lists[i].vIdx; vpd++, vps += 2, j++)
        {
            _CalcWeightedVertexSM(*vpd, vps);
        }
    }
}

u_int *SetVUVNDataShadowModel(u_int *prim)
{
    MikuPan_ClearSkinMode();
    int i;
    VUVN_PRIM *vh;
    sceVu0FVECTOR *vp;
    sceVu0FVECTOR tmpvec;
    char *cn;

    vh = (VUVN_PRIM *) &prim[2];
    vp = (sceVu0FVECTOR *) getObjWrk();

#if MIKUPAN_VITA_HARDWARE
    // The native paths consume only the payload, never the two VIF rows.
    if (vh->vnum <= 0 || 2 + vh->vnum > model_buffer_size - sbuffer_p)
        return NULL;
#else
    ((u_int *) &vp[0])[0] = 0x1000404;
    ((u_int *) &vp[0])[1] = 0x6C018000;
    ((u_int *) &vp[0])[2] = prim[8];
    ((u_int *) &vp[0])[3] = prim[9];

    ((u_int *) &vp[1])[0] = prim[10];
    ((u_int *) &vp[1])[1] = prim[11];
    ((u_int *) &vp[1])[2] = 0x1000102;
    ((u_int *) &vp[1])[3] = (*(short *) &prim[2] << 0x10) | 0x6c008001;
#endif

    prim = &prim[12];
    vp = vp + 2;

    switch (((char *) vh)[5])
    {
        case 0:
            //_SetLWMatrix0((float (*)[4]) 0x70000430);
            _SetLWMatrix0((float (*)[4]) &ps2_virtual_scratchpad[0x430]);

            for (i = 0; i < vh->vnum; vp++, prim += 2, i++)
            {
                sceVu0FVECTOR *src = GetShadowVuvnHostPointer(*prim, i, vh->vtype);
                if (src == NULL) return NULL;
                Vu0CopyVector(vp[0], *src);
            }
            break;
        case 2:
            if (lphead->pWeightedList != 0)
            {
                for (i = 0; i < vh->vnum; i++, vp++, prim += 2)
                {
                    sceVu0FVECTOR *src = GetShadowVuvnHostPointer(*prim, i, vh->vtype);
                    if (src == NULL) return NULL;
                    Vu0CopyVector(vp[0], *src);
                }
            }
            else
            {
                cn = (char *) GetShadowVuvnHostPointer(*prim, 0, vh->vtype);
                if (cn == NULL) return NULL;

                _SetLWMatrix0(lcp[cn[0x1c]].lwmtx);
                _SetLWMatrix1(lcp[cn[0x1d]].lwmtx);

                for (i = 0; i < vh->vnum; i++, vp++, prim += 2)
                {
                    sceVu0FVECTOR *src = GetShadowVuvnHostPointer(*prim, i, vh->vtype);
                    if (src == NULL) return NULL;
                    _CalcWeightedVertexSM(*vp, src);
                }
            }
            break;
        case 3:
            if (lphead->pWeightedList != 0)
            {
                for (i = 0; i < vh->vnum; i++, vp++, prim += 2)
                {
                    sceVu0FVECTOR *src = GetShadowVuvnHostPointer(*prim, i, vh->vtype);
                    if (src == NULL) return NULL;
                    Vu0CopyVector(vp[0], *src);
                }
            }
            else
            {
                for (i = 0; i < vh->vnum; i++)
                {
                    cn = (char *) GetShadowVuvnHostPointer(*prim, i, vh->vtype);
                    if (cn == NULL) return NULL;
                    _SetLWMatrix0(lcp[cn[0x1c]].lwmtx);
                    _SetLWMatrix1(lcp[cn[0x1d]].lwmtx);
                    _CalcWeightedVertexSM(*vp, (sceVu0FVECTOR *) cn);
                    vp++;
                    prim += 2;
                }
            }
            break;
        default:
            for (i = 0; i < vh->vnum; i++, vp++, prim += 2)
            {
                sceVu0FVECTOR *src = GetShadowVuvnHostPointer(*prim, i, vh->vtype);
                if (src == NULL) return NULL;
                Vu0CopyVector(*vp, *src);
            }
            break;
    }

    return (u_int *) vp;
}

static float *GetPreparedShadowPositions(u_int *vuvn_prim, u_int *write_p)
{
    VUVN_PRIM *vh = (VUVN_PRIM *) &vuvn_prim[2];
    return (float *) (write_p - ((int) vh->vnum * 4));
}

#if MIKUPAN_VITA_HARDWARE
void MikuPan_SetShadowSilhouetteBatch(bool enabled);
void MikuPan_FlushShadowSilhouettes();
#endif

// The textured caster retains its UVs, alpha test and model transform.
// POSITION4_NORMAL4_UV2 steps by two vec4s, while the shadow gather emits
// one. Expand backwards in object work so it never samples alternate
// positions or reads past the gathered payload. Normals are unused.
static bool ExpandTexturedCaster(float *positions, int count, int available)
{
    if (count <= 0 || count > available / 2) return false;
    for (int i = count - 1; i >= 0; --i)
    {
        if (i) memcpy(positions + 8 * i, positions + 4 * i, sizeof(float[4]));
        memset(positions + 8 * i + 4, 0, sizeof(float[4]));
    }
    return true;
}

static void ShadowModelMesh(u_int *prim, bool courtyard_stone, SgCOORDUNIT *coordinate,
                            bool &restore_coordinate)
{
    int mtype;
    u_int *read_p;
    u_int *mesh_read_p;
    short *tmp;

    tmp = (short *) vuvnprim;

    mtype = ((u_char *) prim)[13];
    MikuPan_ShadowDebugRecordCasterMeshType(mtype);

    const int kind = mtype & (0x1 | 0x2 | 0x10 | 0x40 | 0x80);
#if MIKUPAN_VITA_HARDWARE
    // Textured and inline casters keep their own material, stride and transform.
    if (kind != 0) MikuPan_FlushShadowSilhouettes();
#endif
    // Flushing a world-space silhouette can leave the identity transform
    // active until the next coordinate block. Local casters need this block.
    if (restore_coordinate && (kind == 2 || kind == 0x80 || kind == 0x82))
    {
        MikuPan_SetModelTransformMatrix(coordinate->lwmtx);
        restore_coordinate = false;
    }

    switch (kind)
    {
        case 0:
            read_p = SetVUVNDataShadowModel(vuvnprim);
            if (read_p == NULL)
            {
                break;
            }

            if (MikuPan_IsShadowEnabled())
            {
                // Only unique VUVN vertices are still in block-local coordinates.
                const auto *vuvn = reinterpret_cast<const VUVN_PRIM *>(&vuvnprim[2]);
                MikuPan_RenderShadowSilhouettePrepared(vuvnprim, prim,
                    GetPreparedShadowPositions(vuvnprim, read_p),
                    vuvn->vtype == 0 && coordinate ? coordinate->lwmtx : nullptr);
                if (coordinate && vuvn->vtype != 0)
                    restore_coordinate = true;
            }

#if !MIKUPAN_VITA_HARDWARE
            read_p[0] = 0x14000000 | ((u_int) SHADOWDRAWTYPE0 >> 3);
            read_p[1] = 0x17000000;
            read_p[2] = 0x11000000;
            read_p[3] = 0x17000000;

            AppendDmaTag((u_int) &prim[4], prim[2]);
            AppendDmaBuffer(tmp[4] + 3);
            FlushModel(0);
#endif
            break;
        case 2:
            //mesh_read_p = SetVUVNData(vuvnprim);
            read_p = SetVUVNDataShadowModel(vuvnprim);

            if (read_p == NULL)
            {
                break;
            }

            if (MikuPan_IsShadowEnabled())
            {
                float *positions = GetPreparedShadowPositions(vuvnprim, read_p);
                const auto *vh = reinterpret_cast<const VUVN_PRIM *>(&vuvnprim[2]);
                const bool rope_gaps = courtyard_stone && mtype == 0x02 && vh->vtype == 0;
#if MIKUPAN_VITA_HARDWARE
                if (!ExpandTexturedCaster(positions, vh->vnum, model_buffer_size - sbuffer_p - 2))
                    break;
#else
                // Leave the original packed DMA payload intact.
                if (rope_gaps)
                {
                    alignas(16) static float expanded[256 * 8];
                    if (vh->vnum <= 0 || vh->vnum > 256)
                        break;
                    memcpy(expanded, positions, vh->vnum * sizeof(sceVu0FVECTOR));
                    ExpandTexturedCaster(expanded, vh->vnum, 512);
                    positions = expanded;
                }
#endif
                MikuPan_RenderMeshType0x2((SGDPROCUNITHEADER *) vuvnprim,
                    (SGDPROCUNITHEADER *) prim, positions, rope_gaps);
            }

#if !MIKUPAN_VITA_HARDWARE
            read_p[0] = 0x14000000 | ((u_int) SHADOWDRAWTYPE2 >> 3);
            read_p[1] = 0x17000000;
            read_p[2] = 0x11000000;
            read_p[3] = 0x17000000;

            AppendDmaTag((u_int) &prim[4], prim[2]);
            AppendDmaBuffer(tmp[4] + 3);
            FlushModel(0);
#endif
            break;
        case 0x80:
            if (MikuPan_IsShadowEnabled())
            {
                MikuPan_RenderShadowSilhouette0x80(vuvnprim, prim);
            }

#if !MIKUPAN_VITA_HARDWARE
            AppendDmaTag((u_int) &prim[4], prim[2]);
            AppendDmaTag((u_int) & ((u_char *) vuvnprim)[16],
                         ((u_char *) vuvnprim)[12]);
            
            read_p = (u_int *) getObjWrk();
            read_p[0] = 0x14000000 | ((u_int) SHADOWDRAWTYPE0 >> 3);
            read_p[1] = 0x17000000;
            read_p[2] = 0x11000000;
            read_p[3] = 0x17000000;

            AppendDmaBuffer(1);
            FlushModel(0);
#endif
            break;
        case 0x82:
            if (MikuPan_IsShadowEnabled())
            {
                MikuPan_RenderMeshType0x82(vuvnprim, prim);
            }

#if !MIKUPAN_VITA_HARDWARE
            AppendDmaTag((u_int) & ((u_char *) vuvnprim)[16],
                         ((u_char *) vuvnprim)[12]);
            AppendDmaTag((u_int) &prim[4], prim[2]);

            read_p = (u_int *) getObjWrk();

            read_p[0] = 0x14000000 | ((u_int) SHADOWDRAWTYPE2 >> 3);
            read_p[1] = 0x17000000;
            read_p[2] = 0x11000000;
            read_p[3] = 0x17000000;

            AppendDmaBuffer(1);
            FlushModel(0);
#endif
            break;
    }
}

static void DrawShadowModelPrim(u_int *prim, bool courtyard_stone)
{
    u_int *read_p;
    SgCOORDUNIT *coordinate = nullptr;
    bool restore_coordinate = false;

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
                ShadowModelMesh(prim, courtyard_stone, coordinate, restore_coordinate);
                break;
            case 3:
                if (prim[3] != 0)
                {
                    CalcVertexBufferShadow(prim);

#if !MIKUPAN_VITA_HARDWARE
                    read_p = (u_int *) getObjWrk();

                    read_p[0] = 0;
                    read_p[1] = 0;
                    read_p[2] = 0x01000404;
                    read_p[3] = 0x6c040008;

                    Vu0CopyMatrix(*(sceVu0FMATRIX *) &read_p[4], SgWSMtx);
                    AppendDmaBuffer(5);
#endif
                }
                break;
            case 4:
                coordinate = &lcp[prim[2]];
                restore_coordinate = false;
                if (MikuPan_IsShadowEnabled())
                {
#if MIKUPAN_VITA_HARDWARE
                    MikuPan_FlushShadowSilhouettes();
#endif
                    MikuPan_SetModelTransformMatrix(coordinate->lwmtx);
                }

#if !MIKUPAN_VITA_HARDWARE
                read_p = (u_int *) getObjWrk();

                read_p[0] = 0;
                read_p[1] = 0;
                read_p[2] = 0x01000404;
                read_p[3] = 0x6c040008;

                _MulMatrix(*(sceVu0FMATRIX *) &read_p[4], SgWSMtx,
                           coordinate->lwmtx);
                AppendDmaBuffer(5);
#endif
                break;
        }

        //prim = (u_int *) prim[0];
        prim = GetNextProcUnitHeaderPtr(prim);
    }
}

void SetUpShadowModel()
{
#if MIKUPAN_VITA_HARDWARE
    return;
#else
    u_int *datap;

    LoadSgProg(3);

    datap = (u_int *) getObjWrk();

    datap[0] = 0x11000000;
    datap[1] = 0;
    datap[2] = 0x01000404;
    datap[3] = 0x6c110000;

    datap += 4;

    *((u_long *) &datap[12]) =
        SCE_GIF_SET_TAG(0, SCE_GS_TRUE, SCE_GS_TRUE, 68, SCE_GIF_PACKED, 2);
    datap[14] = 0 | SCE_GS_RGBAQ << (0 * 4) | SCE_GS_XYZF2 << (1 * 4);
    datap[15] = 0;

    *((u_long *) &datap[16]) =
        SCE_GIF_SET_TAG(0, SCE_GS_TRUE, SCE_GS_TRUE, 84, SCE_GIF_PACKED, 3);
    datap[18] = 0 | SCE_GS_ST << (0 * 4) | SCE_GS_RGBAQ << (1 * 4)
                | SCE_GS_XYZF2 << (2 * 4);
    datap[19] = 0;

    Vu0CopyMatrix(*(sceVu0FMATRIX *) &datap[32], SgWSMtx);
    Vu0CopyMatrix(*(sceVu0FMATRIX *) &datap[48], SgCMtx);

    Vu0CopyVector(*(sceVu0FVECTOR *) &datap[0], vf12reg[0]);
    Vu0CopyVector(*(sceVu0FVECTOR *) &datap[4], vf12reg[1]);

    datap[64] = 0;
    datap[65] = 0;
    datap[66] = 0;
    datap[67] = 0x80;

    AppendDmaBuffer(18);

    datap = (u_int *) getObjWrk();

    datap[0] = 0x30000000;
    ((float *) datap)[1] = 0.0f;
    ((float *) datap)[2] = 0.0f;
    ((float *) datap)[3] = 1.0f;
    ((float *) datap)[4] = 1.0f;
    ((float *) datap)[5] = 0.0f;
    ((float *) datap)[6] = 0.0f;
    ((float *) datap)[7] = 0.0f;

    AppendDmaBuffer(2);
#endif
}

void DrawShadowModel(void *sgd_top, int pnum)
{
    u_int *pk;
    u_int i;
    HeaderSection *hs;

    hs = (HeaderSection *) sgd_top;

    const bool courtyard = sgd_top == room_addr_tbl[R016_NAKANIWA].sh_sgd;
    constexpr int stone_group = 4;

    /// Publish the owning SGD for the mesh cache. The shadow caster / receiver
    /// passes key their cached GPU buffers on (pPUHead, sgd_top); without this
    /// the global still holds the last main-pass SGD, so every shadow draw would
    /// see a stale sgd_top, miss, and re-create its VAO/VBOs (GPU memory leak).
    sgd_top_addr = sgd_top;

    lcp = GetCoordP(hs);
    blocksm = hs->blocks;

    //lphead = (PHEAD *)hs->phead;
    lphead = (PHEAD *) MikuPan_GetHostAddress(hs->phead);

    pk = (u_int *) &hs->primitives;

    SetUpShadowModel();

#if MIKUPAN_VITA_HARDWARE
    MikuPan_SetShadowSilhouetteBatch(true);
#endif
    if (pnum < 0)
    {
        //SgSortPreProcess((u_int *) pk[0]);
        SgSortPreProcess((u_int *) GetTopProcUnitHeaderPtr(hs, 0));

        for (i = 1; i < blocksm; i++)
        {
            DrawShadowModelPrim(GetTopProcUnitHeaderPtr(hs, i), courtyard && i == stone_group);
        }
    }
    else if (pnum == 0)
    {
        //SgSortPreProcess((u_int *) pk[0]);
        SgSortPreProcess(GetTopProcUnitHeaderPtr(hs, 0));
    }
    else
    {
        DrawShadowModelPrim(GetTopProcUnitHeaderPtr(hs, pnum), courtyard && pnum == stone_group);
    }
#if MIKUPAN_VITA_HARDWARE
    MikuPan_SetShadowSilhouetteBatch(false);
#endif
}

static void ShadowMeshNode(u_int *prim, int *remaining)
{
    int mtype;
    u_int *datap;

    mtype = ((char *) prim)[13];
    MikuPan_ShadowDebugRecordReceiverMeshType(mtype);

    switch (mtype & (0x40 | 0x10 | 0x2 | 0x1))
    {
        case 0:
            // values other than 0 are also ok
            break;
        case 18:
        case 0x32:
            if (MikuPan_IsShadowReceiverPassActive())
            {
                MikuPan_RenderPresetNode((SGDPROCUNITHEADER *)vuvnprim,
                                         (SGDPROCUNITHEADER *)prim, remaining);
            }

#if !MIKUPAN_VITA_HARDWARE
            AppendDmaTag((u_int) & ((u_char *) vuvnprim)[16],
                         ((u_char *) vuvnprim)[12]);
            AppendDmaTag((u_int) &prim[8], prim[2]);

            datap = (u_int *) getObjWrk();

            if (edge_check != 0)
            {
                datap[0] = 0x15000000 | ((u_int) DIVPS_PROLOGUE >> 3);
                datap[2] = 0x17000000;
                datap[1] = 0x11000000;
                datap[3] = 0x17000000;
            }
            else
            {
                datap[0] = 0x14000000 | ((u_int) DPS_PROLOGUE >> 3);
                datap[1] = 0x17000000;
                datap[2] = 0x11000000;
                datap[3] = 0x17000000;
            }

            AppendDmaBuffer(1);
            FlushModel(0);
#endif
    }
}



void ShadowMeshDataVU(u_int *prim)
{
    ShadowMeshNode(prim, nullptr);
}

// Very similar to sgcam.c's ClipCheck
int ClipCheckShadow(sceVu0FMATRIX vec, sceVu0FVECTOR cul)
{
    int ret = 0;

    if (vec[0][0] > +fabsf(cul[3]))
        ret |= VU0_CLIP_X_POS;
    if (vec[0][0] < -fabsf(cul[3]))
        ret |= VU0_CLIP_X_NEG;
    if (vec[0][1] > +fabsf(cul[3]))
        ret |= VU0_CLIP_Y_POS;
    if (vec[0][1] < -fabsf(cul[3]))
        ret |= VU0_CLIP_Y_NEG;
    if (vec[0][2] > +fabsf(cul[3]))
        ret |= VU0_CLIP_Z_POS;
    if (vec[0][2] < -fabsf(cul[3]))
        ret |= VU0_CLIP_Z_NEG;

    ret <<= 6;

    if (vec[1][0] > +fabsf(cul[3]))
        ret |= VU0_CLIP_X_POS;
    if (vec[1][0] < -fabsf(cul[3]))
        ret |= VU0_CLIP_X_NEG;
    if (vec[1][1] > +fabsf(cul[3]))
        ret |= VU0_CLIP_Y_POS;
    if (vec[1][1] < -fabsf(cul[3]))
        ret |= VU0_CLIP_Y_NEG;
    if (vec[1][2] > +fabsf(cul[3]))
        ret |= VU0_CLIP_Z_POS;
    if (vec[1][2] < -fabsf(cul[3]))
        ret |= VU0_CLIP_Z_NEG;

    ret <<= 6;

    if (vec[2][0] > +fabsf(cul[3]))
        ret |= VU0_CLIP_X_POS;
    if (vec[2][0] < -fabsf(cul[3]))
        ret |= VU0_CLIP_X_NEG;
    if (vec[2][1] > +fabsf(cul[3]))
        ret |= VU0_CLIP_Y_POS;
    if (vec[2][1] < -fabsf(cul[3]))
        ret |= VU0_CLIP_Y_NEG;
    if (vec[2][2] > +fabsf(cul[3]))
        ret |= VU0_CLIP_Z_POS;
    if (vec[2][2] < -fabsf(cul[3]))
        ret |= VU0_CLIP_Z_NEG;

    ret <<= 6;

    if (vec[3][0] > +fabsf(cul[3]))
        ret |= VU0_CLIP_X_POS;
    if (vec[3][0] < -fabsf(cul[3]))
        ret |= VU0_CLIP_X_NEG;
    if (vec[3][1] > +fabsf(cul[3]))
        ret |= VU0_CLIP_Y_POS;
    if (vec[3][1] < -fabsf(cul[3]))
        ret |= VU0_CLIP_Y_NEG;
    if (vec[3][2] > +fabsf(cul[3]))
        ret |= VU0_CLIP_Z_POS;
    if (vec[3][2] < -fabsf(cul[3]))
        ret |= VU0_CLIP_Z_NEG;

    return ret;
}

int ShadowBoundClip(sceVu0FVECTOR v0, sceVu0FVECTOR v1)
{
    sceVu0FVECTOR *wk0 = work_matrix_0; // in [vf4:vf7]
    int ret = 0;

    v0[0] = (wk0[0][0] * v1[0]) + (wk0[1][0] * v1[1]) + (wk0[2][0] * v1[2]) + (wk0[3][0] * 1.0f);
    v0[1] = (wk0[0][1] * v1[0]) + (wk0[1][1] * v1[1]) + (wk0[2][1] * v1[2]) + (wk0[3][1] * 1.0f);
    v0[2] = (wk0[0][2] * v1[0]) + (wk0[1][2] * v1[1]) + (wk0[2][2] * v1[2]) + (wk0[3][2] * 1.0f);
    v0[3] = (wk0[0][3] * v1[0]) + (wk0[1][3] * v1[1]) + (wk0[2][3] * v1[2]) + (wk0[3][3] * 1.0f);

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

int AppendShadowClipCheck(sceVu0FVECTOR *sts, BoundLine *bl)
{
    float bmin;
    float bmax;
    float smin;
    float smax;
    float tmp;
    float tmp2;
    int i;
    int s;
    int e;
    static sceVu0FVECTOR shadowtex[4] = {
        {-0.5f, -0.5f, 0.0f, 1.0f},
        {+0.5f, -0.5f, 0.0f, 1.0f},
        {-0.5f, +0.5f, 0.0f, 1.0f},
        {+0.5f, +0.5f, 0.0f, 1.0f},
    };
    sceVu0FVECTOR kei;

    s = bl->s;
    e = bl->e;

    if (sts[e][0] != sts[s][0])
    {
        kei[0] = (sts[e][1] - sts[s][1]) / (sts[e][0] - sts[s][0]);
    }
    else
    {
        kei[0] = 0.0f;
    }

    if (kei[0] == 0.0f)
    {
        return 1;
    }

    kei[1] = -1.0f;
    kei[2] = 0.0f;
    kei[3] = 0.0f;

    bmin = bmax = sceVu0InnerProduct(sts[bl[0].s], kei);
    smin = smax = sceVu0InnerProduct(shadowtex[0], kei);

    for (i = 1; i < 4; i++)
    {
        tmp = sceVu0InnerProduct(sts[bl[i].s], kei);
        tmp2 = sceVu0InnerProduct(shadowtex[i], kei);

        if (bmax < tmp)
        {
            bmax = tmp;
        }

        if (tmp < bmin)
        {
            bmin = tmp;
        }

        if (smax < tmp2)
        {
            smax = tmp2;
        }

        if (tmp2 < smin)
        {
            smin = tmp2;
        }
    }

    if (bmin > smax || smin > bmax)
    {
        return 0;
    }

    return 1;
}

int CheckBoundingBoxShadowTrace(sceVu0FMATRIX lwmtx, sceVu0FVECTOR *tmpv,
                                float *dir)
{
    int i;
    int clip;
    sceVu0FMATRIX tmpmat;
    static sceVu0FMATRIX clipmtx = {
        { 1.0f,  0.0f,  0.0f, 0.0f},
        { 0.0f,  1.0f,  0.0f, 0.0f},
        { 0.0f,  0.0f,  1.0f, 0.0f},
        {-0.5f, -0.5f, -0.5f, 0.5f},
    };
    static BoundLine boundline[12] = {
        {0, 1},
        {4, 5},
        {2, 3},
        {6, 7},
        {0, 4},
        {1, 5},
        {2, 6},
        {3, 7},
        {1, 3},
        {5, 7},
        {4, 6},
        {0, 2},
    };
    int clip0;
    int clip1;
    int cliparray[8];
    char text[256];

    _SetMulMatrix(CullingMatrix, lwmtx);

    clip = 0x2a;
    // The second test rewrites its own corners before the edge tests. Once
    // the common mask is empty, the remaining first-pass corners are dead.
    for (i = 0; i < 8 && clip; ++i)
    {
        sceVu0FVECTOR corner;
        clip &= ShadowBoundClip(corner, tmpv[i]);
    }

    if (clip != 0)
    {
        return 0;
    }

    _MulMatrix(tmpmat, IPMatrix, lwmtx);
    _SetMulMatrix(clipmtx, tmpmat);

    clip0 = 0x2f;
    clip1 = 0;

    for (i = 0; i < 8; i++)
    {
        clip = ShadowBoundClip(((sceVu0FVECTOR *) &SCRATCHPAD[0x7a0] + i)[0],
                               tmpv[i])
               & 0xf;

        if (clip == 0)
        {
            return 1;
        }

        clip0 = clip0 & clip;
        clip1 = clip1 | clip;
#if MIKUPAN_VITA_HARDWARE
        // AND cannot regain a common side and OR cannot lose a side. Once
        // both are final, neither rejection nor the scratch edge tests below
        // are possible, even for a large room block with no corner inside.
        if (clip0 == 0 && clip1 == 0xf)
            return 1;
#endif
    }

    if (clip0 != 0)
    {
        return 0;
    }

    if ((clip1 & 0xf) != 0xf)
    {

        if (AppendShadowClipCheck(((sceVu0FVECTOR *) &SCRATCHPAD[0x7a0]),
                                  &boundline[0])
                == 0
            || AppendShadowClipCheck(((sceVu0FVECTOR *) &SCRATCHPAD[0x7a0]),
                                     &boundline[4])
                   == 0)
        {

            return 0;
        }
    }

    return 1;
}

#if MIKUPAN_VITA_HARDWARE
// The deferred map may use an earlier pose. Test the actual orthographic
// projector from shadow_recv_v, independent of the legacy IPMatrix above.
static bool ShadowReceiverOutside(const sceVu0FVECTOR *box, const sceVu0FVECTOR *model,
                                  const float *projector)
{
    if (!projector || model[0][3] != 0 || model[1][3] != 0 ||
        model[2][3] != 0 || model[3][3] != 1 || projector[3] != 0 ||
        projector[7] != 0 || projector[11] != 0 || projector[15] != 1)
        return false;

    unsigned common = 0x3f;
    for (int i = 0; i < 8 && common; ++i)
    {
        // The shader supplies local w=1. Fail open on malformed packets.
        const float *v = box[i];
        if (!isfinite(v[3]))
            return false;
        float world[3];
        for (int j = 0; j < 3; ++j)
            world[j] = v[0] * model[0][j] + v[1] * model[1][j] +
                       v[2] * model[2][j] + model[3][j];

        unsigned outside = 0;
        for (int j = 0; j < 3; ++j)
        {
            const float x = world[0] * projector[j];
            const float y = world[1] * projector[4 + j];
            const float z = world[2] * projector[8 + j];
            const float t = projector[12 + j];
            const float clip = x + y + z + t;
            if (!isfinite(clip))
                return false;
            // Pad the inclusive clip planes for interpolation and cancellation
            // of world translations. The Y flip leaves these limits unchanged.
            const float limit = 1.002f + 0.000004f * (fabsf(x) + fabsf(y) + fabsf(z) + fabsf(t));
            if (clip < -limit) outside |= 1u << (2 * j);
            if (clip >  limit) outside |= 2u << (2 * j);
        }
        common &= outside;
    }
    return common != 0;
}
#endif

int CheckBoundingBoxShadow(u_int *prim)
{
    if (CheckBoundingBoxShadowTrace(lcp[prim[2]].lwmtx,
                                    (sceVu0FVECTOR *) &prim[4], ndirection)
        != 0)
    {
#if MIKUPAN_VITA_HARDWARE
        if (MikuPan_IsShadowReceiverPassActive() && !MikuPan_IsShadowInspectEnabled() &&
            !MikuPan_IsShadowReceiverDebugViewEnabled() &&
            ShadowReceiverOutside((sceVu0FVECTOR *)&prim[4], lcp[prim[2]].lwmtx,
                                  MikuPan_GetShadowMatrix()))
            return 0;
#endif
        edge_check = lcp[prim[2]].edge_check;

        return 1;
    }

    return 0;
}

void AssignShadowPrim(u_int *prim)
{
    int remaining = 0;
    int i;
    int cn;
    sceVu0FVECTOR tmpvec = {0};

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
                ShadowMeshNode(prim, &remaining);
                break;
            case 3:
                // do nothing
                break;
            case 4:
                if (CheckBoundingBoxShadow(prim) == 0)
                {
                    return;
                }

                cn = prim[2];
                if (MikuPan_IsShadowReceiverPassActive())
                {
                    MikuPan_SetModelTransformMatrix(lcp[cn].lwmtx);
                }

#if !MIKUPAN_VITA_HARDWARE
                // Only the PS2 VU header consumes these scratch matrices.
                if (ccahe.cache_on == 1 && ccahe.edge_check == edge_check)
                {
                    for (i = 0; i < 4; i++)
                    {
                        if (lcp[cn].lwmtx[i][0] != lcp[ccahe.cn0].lwmtx[i][0]
                            || lcp[cn].lwmtx[i][1] != lcp[ccahe.cn0].lwmtx[i][1]
                            || lcp[cn].lwmtx[i][2] != lcp[ccahe.cn0].lwmtx[i][2]
                            || lcp[cn].lwmtx[i][3]
                                   != lcp[ccahe.cn0].lwmtx[i][3])
                        {
                            ccahe.cache_on = -1;

                            break;
                        }
                    }
                }

                if (ccahe.cache_on != 1)
                {
                    ccahe.cache_on = 1;
                    ccahe.edge_check = edge_check;
                    ccahe.cn0 = cn;

                    Vu0CopyMatrix((sceVu0FVECTOR *) &SCRATCHPAD[0x430],
                                  lcp[cn].lwmtx);

                    GetInverseMatrix(*LIPMatrix,
                                     (sceVu0FVECTOR *) &SCRATCHPAD[0x430]);

                    _ApplyMatrixXYZ(tmpvec, *LIPMatrix, ndirection);

                    _MulMatrix(*LIPMatrix, IPMatrix,
                               (sceVu0FVECTOR *) &SCRATCHPAD[0x430]);
                    _MulMatrix(*LWSMtx, SgWSMtx,
                               (sceVu0FVECTOR *) &SCRATCHPAD[0x430]);
                    _MulMatrix(*LCMtx, SgCMtx,
                               (sceVu0FVECTOR *) &SCRATCHPAD[0x430]);

                    (*LIPMatrix)[0][3] = -tmpvec[0];
                    (*LIPMatrix)[1][3] = -tmpvec[1];
                    (*LIPMatrix)[2][3] = -tmpvec[2];
                    (*LIPMatrix)[3][3] = 0.0f;

                    (*LWSMtx)[3][2] += 10000.0f;

                    SetVU1HeaderShadow();
                }
#endif
                break;
            case 0xFF:
                // dummy case
                break;
        }

        //prim = (u_int *) *prim;
        prim = (u_int *) GetNextProcUnitHeaderPtr(prim);
    }
}

void AssignShadowPreProcess(u_int *prim)
{
    pGroupPacket = NULL;

    if (prim == NULL)
    {
        return;
    }

    pGroupPacket = NULL;

    while (prim[0] != 0)
    {
        if (prim[1] == 14)
        {
            pGroupPacket = prim;
        }

        //prim = (u_int *) prim[0];
        prim = GetNextProcUnitHeaderPtr(prim);
    }
}

void AssignShadow(void *sgd_top, int except_num)
{
    u_int *pk;
    u_int i;
    u_int groups;
    ModelGroup *mgp;
    HeaderSection *hs;

    hs = (HeaderSection *) sgd_top;

    if (hs->VersionID != 0x1050)
    {
        return;
    }

    /// Publish the owning SGD so the receiver pass's mesh-cache entries key on
    /// the correct sgd_top (see the matching note in DrawShadowModel).
    sgd_top_addr = sgd_top;

    ccahe.cache_on = -1;
    lcp = GetCoordP(hs);
    blocksm = hs->blocks;

    pk = (u_int *) &hs->primitives;

    if (except_num == -1)
    {
        if (shadow_apgnum >= 0)
        {
            //AssignShadowPreProcess((u_int *) pk[0]);
            AssignShadowPreProcess((u_int *) GetTopProcUnitHeaderPtr(hs, 0));

            if (pGroupPacket != NULL)
            {
                groups = pGroupPacket[2];
                mgp = (ModelGroup *) &pGroupPacket[4];

                if (groups < shadow_apgnum)
                {
                    shadow_apgnum = groups;
                }

                for (i = 0; i < shadow_apgnum; i++)
                {
                    mgp = (ModelGroup *) ((int64_t) mgp
                                          + (mgp->Num + 2) * sizeof(short));
                }

                for (i = 0; i < mgp->Num != 0; i++)
                {
                    groups = mgp->Lists[i];

                    if (lcp[groups].camin != 0)
                    {
                        AssignShadowPrim((u_int *) GetTopProcUnitHeaderPtr(hs, groups));
                    }
                }
            }
        }
        else
        {
            for (i = 1; i < blocksm - 1; i++)
            {
                if (lcp[i].camin != 0)
                {
                    AssignShadowPrim((u_int *) GetTopProcUnitHeaderPtr(hs, i));
                }
            }
        }
    }
    else
    {
        for (i = 1; i < blocksm - 1; i++)
        {
            if (lcp[i].camin != 0 && i != except_num)
            {
                AssignShadowPrim((u_int *) GetTopProcUnitHeaderPtr(hs, i));
            }
        }
    }
}

void SetUpShadow(ShadowHandle *shandle)
{
#if MIKUPAN_VITA_HARDWARE
    // Preserve the SG program transition. GXM sets its own texture, blend
    // and depth state in MikuPan_BeginShadowReceiverPass.
    LoadSgProg(3);
#else
    u_int *datap;
    dword *base;
    static sceDmaTag tag[2][3];
    static sceDmaTag *tp;

    *(u_int *) &SCRATCHPAD[0] = 0;
    *(u_int *) &SCRATCHPAD[4] = 0;
    *(u_int *) &SCRATCHPAD[8] = 0x01000404;
    *(u_int *) &SCRATCHPAD[12] = 0x6c190000;

    datap = (u_int *) &SCRATCHPAD[16];

    *(float *) &datap[12] = 0.0f;
    *(float *) &datap[13] = 0.0f;
    *(float *) &datap[14] = 625.0f;
    *(float *) &datap[15] = 0.0f;

    *(u_long *) &datap[16] = SCE_GIF_SET_TAG(
        0, SCE_GS_TRUE, SCE_GS_TRUE,
        SCE_GS_SET_PRIM(SCE_GS_PRIM_TRISTRIP, 0, 1, 1, 1, 0, 0, 0, 0),
        SCE_GIF_PACKED, 3);
    datap[18] = 0 | SCE_GS_ST << (0 * 4) | SCE_GS_RGBAQ << (1 * 4)
                | SCE_GS_XYZF2 << (2 * 4);
    datap[19] = 0;

    *(u_long *) &datap[20] = SCE_GIF_SET_TAG(
        0, SCE_GS_TRUE, SCE_GS_TRUE,
        SCE_GS_SET_PRIM(SCE_GS_PRIM_TRIFAN, 0, 1, 1, 1, 0, 0, 0, 0),
        SCE_GIF_PACKED, 3);
    datap[22] = 0 | SCE_GS_ST << (0 * 4) | SCE_GS_RGBAQ << (1 * 4)
                | SCE_GS_XYZF2 << (2 * 4);
    datap[23] = 0;

    Vu0CopyVector(*(sceVu0FVECTOR *) &SCRATCHPAD[16], vf12reg[0]);
    Vu0CopyVector(*(sceVu0FVECTOR *) &SCRATCHPAD[32], vf12reg[1]);

    datap[8] = 0x60;
    datap[9] = 0x230;

    Vu0CopyVector(*(sceVu0FVECTOR *) &SCRATCHPAD[0x190], fog_value);

    LoadSgProg(3);

    datap = (u_int *) getObjWrk();

    datap[0] = 0;
    datap[1] = 0;
    datap[2] = 0;
    datap[3] = DMAcall | 4;

    base = (dword *) &datap[4];

    base[0][0] =
        SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 3);
    base[0][1] = 0 | SCE_GIF_PACKED_AD << (0 * 4) | SCE_GIF_PACKED_AD << (1 * 4)
                 | SCE_GIF_PACKED_AD << (2 * 4);

    base[1][0] = shandle->shadow_tex0;
    base[1][1] = SCE_GS_TEX0_1;

    base[2][0] = SCE_GS_SET_CLAMP_1(SCE_GS_CLAMP, SCE_GS_CLAMP, 0, 0, 0, 0);
    base[2][1] = SCE_GS_CLAMP_1;

    base[3][0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GEQUAL, 1, SCE_GS_AFAIL_KEEP,
                                   0, 1, 1, SCE_GS_DEPTH_GEQUAL);
    base[3][1] = SCE_GS_TEST_1;

    AppendDmaBuffer(5);

    datap = (u_int *) getObjWrk();

    ((u_int *) datap)[0] = DMAref;
    ((float *) datap)[1] = 0.0f;
    ((float *) datap)[2] = 0.0f;
    ((float *) datap)[3] = 1.0f;
    ((float *) datap)[4] = 1.0f;
    ((float *) datap)[5] = 0.0f;
    ((float *) datap)[6] = 0.0f;
    ((float *) datap)[7] = 0.0f;

    AppendDmaBuffer(2);
    FlushModel(0);

    Vu0CopyVector(*(sceVu0FVECTOR *) shadow_col,
                  *(sceVu0FVECTOR *) &shandle->color);
#endif
}

void ClearShadowFrame()
{
    dword *base;

    base = (dword *) getObjWrk();

    base[1][0] = SCE_GIF_SET_TAG(
        1, SCE_GS_TRUE, SCE_GS_TRUE,
        SCE_GS_SET_PRIM(SCE_GS_PRIM_SPRITE, 0, 0, 0, 0, 0, 0, 0, 0),
        SCE_GIF_PACKED, 3);
    base[1][1] = 0 | SCE_GS_RGBAQ << (0 * 4) | SCE_GS_XYZF2 << (1 * 4)
                 | SCE_GS_XYZF2 << (2 * 4);

    base += 2;

    ((u_int *) &base[0])[0] = 0;// R
    ((u_int *) &base[0])[1] = 0;// G
    ((u_int *) &base[0])[2] = 0;// B
    ((u_int *) &base[0])[3] = 0;// A

    ((u_int *) &base[1])[0] = SCREENX_TO_GSX_UL(0, shadowtex.width); // X
    ((u_int *) &base[1])[1] = SCREENY_TO_GSY_UL(0, shadowtex.height);// Y
    ((u_int *) &base[1])[2] = 0x3a980;                               // Z
    ((u_int *) &base[1])[3] = 0;                                     // F

    ((u_int *) &base[2])[0] = SCREENX_TO_GSX_DR(0, shadowtex.width); // X
    ((u_int *) &base[2])[1] = SCREENY_TO_GSY_DR(0, shadowtex.height);// Y
    ((u_int *) &base[2])[2] = 0x3a980;                               // Z
    ((u_int *) &base[2])[3] = 0;                                     // F

    AppendDmaBufferFromEndAddress((qword *) (base + 3));
}

void SetShadowEnvironment()
{
    qword *base;

    base = (qword *) getObjWrk() + 1;

    base[0][0] = (int) (SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0,
                                        SCE_GIF_PACKED, 9)
                        >> 0);
    base[0][1] = (int) (SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0,
                                        SCE_GIF_PACKED, 9)
                        >> 32);
    base[0][2] = 0 | SCE_GIF_PACKED_AD << (0 * 4) | SCE_GIF_PACKED_AD << (1 * 4)
                 | SCE_GIF_PACKED_AD << (2 * 4) | SCE_GIF_PACKED_AD << (3 * 4)
                 | SCE_GIF_PACKED_AD << (4 * 4) | SCE_GIF_PACKED_AD << (5 * 4)
                 | SCE_GIF_PACKED_AD << (6 * 4) | SCE_GIF_PACKED_AD << (7 * 4);
    base[0][3] = 0 | SCE_GIF_PACKED_AD << (0 * 4);

    base[1][2] = SCE_GS_TEXFLUSH;

    base[2][2] = SCE_GS_ALPHA_1;
    base[2][0] =
        (int) (SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD,
                                  SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0x40)
               >> 0);
    base[2][1] =
        (int) (SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD,
                                  SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0x40)
               >> 32);

    base[3][2] = SCE_GS_TEX1_1;
    base[3][0] =
        (int) (SCE_GS_SET_TEX1_1(0, 0, SCE_GS_LINEAR, SCE_GS_LINEAR, 0, 0, 0)
               >> 0);

    base[4][2] = SCE_GS_CLAMP_1;
    base[4][0] =
        (int) (SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0)
               >> 0);
    base[4][1] =
        (int) (SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0)
               >> 32);

    base[5][2] = SCE_GS_TEST_1;
    base[5][0] =
        (int) (SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_ALWAYS, 128, SCE_GS_AFAIL_KEEP,
                                 0, 0, 1, SCE_GS_DEPTH_ALWAYS)
               >> 0);

    base[6][2] = SCE_GS_SCISSOR_1;
    base[6][0] =
        (shadowtex.width - 1)
        << 16;// SCE_GS_SET_SCISSOR(0, shadowtex.width - 1, 0, shadowtex.height - 1)
    base[6][1] =
        (shadowtex.height - 1)
        << 16;// SCE_GS_SET_SCISSOR(0, shadowtex.width - 1, 0, shadowtex.height - 1)

    base[7][2] = SCE_GS_ZBUF_1;
    base[7][0] = (int) (SCE_GS_SET_ZBUF_1(0, SCE_GS_PSMCT32, 1) >> 0);
    base[7][1] = (int) (SCE_GS_SET_ZBUF_1(0, SCE_GS_PSMCT32, 1) >> 32);

    base[8][2] = SCE_GS_FRAME_1;
    base[8][0] =
        (shadowtex.addr >> 11 | (shadowtex.width >> 6) << 16
         | SCE_GS_PSMCT16
               << 24);// SCE_GS_SET_FRAME(shadowtex.addr >> 11, shadowtex.width >> 6, SCE_GS_PSMCT16, 0)
    base[8][1] =
        0;// SCE_GS_SET_FRAME(shadowtex.addr >> 11, shadowtex.width >> 6, SCE_GS_PSMCT16, 0)

    base[9][2] = SCE_GS_XYOFFSET_1;
    base[9][0] = SCREENX_TO_GSX_UL(0, shadowtex.width);
    base[9][1] = SCREENY_TO_GSY_UL(0, shadowtex.height);

    AppendDmaBufferFromEndAddress((qword *) (base + 10));

    ClearShadowFrame();

    base = (qword *) getObjWrk() + 1;
    base[0][0] = (int) (SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0,
                                        SCE_GIF_PACKED, 2)
                        >> 0);
    base[0][1] = (int) (SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0,
                                        SCE_GIF_PACKED, 2)
                        >> 32);
    base[0][2] =
        0 | SCE_GIF_PACKED_AD << (0 * 4) | SCE_GIF_PACKED_AD << (1 * 4);

    base[1][2] = SCE_GS_TEST_1;
    base[1][0] =
        (int) (SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GEQUAL, 1, SCE_GS_AFAIL_KEEP,
                                 0, 0, 1, SCE_GS_DEPTH_ALWAYS)
               >> 0);

    base[2][2] = SCE_GS_SCISSOR_1;
    base[2][0] =
        1
        | (shadowtex.width - 2)
              << 16;// SCE_GS_SET_SCISSOR(1, shadowtex.width - 2, 1, shadowtex.height - 2)
    base[2][1] =
        1
        | (shadowtex.height - 2)
              << 16;// SCE_GS_SET_SCISSOR(1, shadowtex.width - 2, 1, shadowtex.height - 2)

    AppendDmaBufferFromEndAddress((qword *) (base + 3));
}

void GetRotMatrixYZPlain(sceVu0FMATRIX rmat, sceVu0FVECTOR vec)
{
    sceVu0FVECTOR cvec;
    float xzr;

    Vu0CopyVector(cvec, vec);

    xzr = 0.0f;

    sceVu0UnitMatrix(rmat);

    if (cvec[0] != 0.0f || cvec[2] != 0.0f)
    {
        xzr = SgAtan2f(cvec[0], cvec[2]);
        sceVu0RotMatrixY(rmat, rmat, -xzr);
    }
}

void GetRotMatrixZAxis(sceVu0FMATRIX rmat, sceVu0FVECTOR vec)
{
    sceVu0FVECTOR cvec;
    float yzr;

    Vu0CopyVector(cvec, vec);

    yzr = 0.0f;

    sceVu0UnitMatrix(rmat);

    if (cvec[0] != 0.0f || cvec[2] != 0.0f)
    {
        yzr = SgAtan2f(cvec[0], cvec[2]);
        sceVu0RotMatrixY(rmat, rmat, -yzr);
        sceVu0ApplyMatrix(cvec, rmat, cvec);
    }

    if (cvec[1] != 0.0f || cvec[2] != 0.0f)
    {
        yzr = SgAtan2f(cvec[1], cvec[2]);
        sceVu0RotMatrixX(rmat, rmat, yzr);
    }
}

void CalcShadowMatrix(ShadowHandle *shandle, sceVu0FVECTOR center, float ax,
                      float ay)
{
    sceVu0FMATRIX touei;
    sceVu0FMATRIX tmpmat;
    sceVu0FMATRIX quat;
    sceVu0FVECTOR culplain;
    float culval[4];
    float mincal;
    int i;

    sceVu0UnitMatrix(touei);

    touei[0][0] = (shadowtex.scale / (float) shadowtex.width) * ax;
    touei[1][1] = (-shadowtex.scale / (float) shadowtex.height) * ay;
    touei[2][2] = -1.0f;

    sceVu0UnitMatrix(tmpmat);

    tmpmat[3][0] = 0.5f;
    tmpmat[3][1] = 0.5f;
    tmpmat[3][2] = 0.0f;

    sceVu0MulMatrix(touei, tmpmat, touei);

    GetRotMatrixZAxis(quat, ndirection);

    sceVu0MulMatrix(touei, touei, quat);

    sceVu0UnitMatrix(tmpmat);

    tmpmat[3][0] = -center[0];
    tmpmat[3][1] = -center[1];
    tmpmat[3][2] = -center[2];

    sceVu0MulMatrix(touei, touei, tmpmat);

    culplain[0] = touei[0][2];
    culplain[1] = touei[1][2];
    culplain[2] = touei[2][2];
    culplain[3] = touei[3][2];

    culval[0] = sceVu0InnerProduct(culplain, wbbox[0]);
    culval[1] = sceVu0InnerProduct(culplain, wbbox[1]);
    culval[2] = sceVu0InnerProduct(culplain, wbbox[4]);
    culval[3] = sceVu0InnerProduct(culplain, wbbox[5]);

    mincal = culval[0];

    if (culval[1] < mincal)
    {
        mincal = culval[1];
    }

    if (culval[2] < mincal)
    {
        mincal = culval[2];
    }

    if (culval[3] < mincal)
    {
        mincal = culval[3];
    }

    touei[3][2] = -mincal;

    sceVu0CopyMatrix(IPMatrix, touei);

    write_counter = 0;
    write_flg = 0;

#ifdef __vita__
    /*
     * With shadows disabled (the Vita default) the caster walk in DrawShadow
     * and the receiver walk below only feed draws that are gated off, yet they
     * cost a full SGD traversal of the caster plus a bounding-box trace and
     * matrix inverse per block of up to 30 receiver models, every frame, for
     * Miku and each room shadow. The shadow camera and IPMatrix above stay
     * computed so nowcamera and the shadow globals end in the same state.
     */
    if (!MikuPan_IsShadowEnabled())
    {
        return;
    }
#endif

    SetUpShadow(shandle);

    MikuPan_BeginShadowReceiverPass();

#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
    if (!MikuPan_IsShadowReceiverPassActive())
    {
        MikuPan_EndShadowReceiverPass();
        return;
    }
#endif
    for (i = 0; i < shandle->search_num; i++)
    {
        if (shandle->search_model[i] != shandle->source_model)
        {
            AssignShadow(shandle->search_model[i], -1);
        }
    }

    MikuPan_EndShadowReceiverPass();
}

void CalcShadowHeight(sceVu0FVECTOR *bbox)
{
    int tmp;
    sceVu0FVECTOR tmpvec;
    float scale;

    sceVu0SubVector(tmpvec, bbox[0], bbox[7]);
    sceVu0MulVector(tmpvec, tmpvec, tmpvec);

    scale = SgSqrtf(tmpvec[0] + tmpvec[1] + tmpvec[2]);
    // The title room can draw before SetShadowFundamentScale. Use the
    // minimum tile then, and only convert the dimension we actually need.
    const float tiles = shadowtex.fund_scale > 0.0f ? scale / shadowtex.fund_scale + 0.5f : 1.0f;
    tmp = (tiles >= 1.0f && tiles < (float)(INT_MAX / 64)) ? (int)tiles : 1;

    if (tmp == 3)
    {
        tmp = 4;
    }
    else if (tmp >= 5 && tmp <= 7)
    {
        tmp = 8;
    }

    shadowtex.width = tmp * 64;
    shadowtex.height = tmp * 64;

    if (shadowtex.width > shadowtex.max_width)
    {
        shadowtex.width = shadowtex.max_width;
    }

    if (shadowtex.height > shadowtex.max_height)
    {
        shadowtex.height = shadowtex.max_height;
    }

    tmp = 2;
    shadowtex.width_p = 1;

    while (tmp < shadowtex.width)
    {
        shadowtex.width_p++;
        tmp *= 2;
    }

    tmp = 2;
    shadowtex.height_p = 1;

    while (tmp < shadowtex.height)
    {
        shadowtex.height_p++;
        tmp *= 2;
    }
}

void SetShadowCamera(float *center, sceVu0FVECTOR *bbox, SgCOORDUNIT *cp)
{
    int i;
    float xmax;
    float ymax;
    sceVu0FVECTOR tmpvec;
    sceVu0FVECTOR *cbbox;
    sceVu0FMATRIX tmpmat;
    sceVu0FMATRIX quat;

    cbbox = (sceVu0FVECTOR *) &SCRATCHPAD[0x6a0];

    Vu0LoadMatrix(cp->lwmtx);

    Vu0ApplyVectorInline(wbbox[0], bbox[0]);
    Vu0ApplyVectorInline(wbbox[1], bbox[1]);
    Vu0ApplyVectorInline(wbbox[2], bbox[2]);
    Vu0ApplyVectorInline(wbbox[3], bbox[3]);
    Vu0ApplyVectorInline(wbbox[4], bbox[4]);
    Vu0ApplyVectorInline(wbbox[5], bbox[5]);
    Vu0ApplyVectorInline(wbbox[6], bbox[6]);
    Vu0ApplyVectorInline(wbbox[7], bbox[7]);

    sceVu0AddVector(center, wbbox[0], wbbox[7]);

    sceVu0ScaleVector(center, center, 0.5f);
    center[3] = 1.0f;

    Vu0CopyVector(scamera.i, center);

    sceVu0ScaleVector(tmpvec, ndirection, 25000.0f);

    sceVu0AddVector(scamera.p, scamera.i, tmpvec);

    scamera.ax = scamera.ay = 1.0f;

    SgSetRefCameraOrtho(&scamera);

    xmax = ymax = 0.0f;

    _SetMulMatrix(scamera.ws, cp->lwmtx);

    for (i = 0; i < 8; i++)
    {
        Vu0ApplyVectorInline(tmpvec, bbox[i]);

        tmpvec[0] = __builtin_fabsf(tmpvec[0] - scamera.cx);
        tmpvec[1] = __builtin_fabsf(tmpvec[1] - scamera.cy);

        if (xmax < tmpvec[0])
        {
            xmax = tmpvec[0];
        }

        if (ymax < tmpvec[1])
        {
            ymax = tmpvec[1];
        }
    }

    CalcShadowHeight(wbbox);

    scamera.ax = (shadowtex.width * 0.5f) / xmax;
    scamera.ay = (shadowtex.height * 0.5f) / ymax;

    SgSetRefCameraOrtho(&scamera);

    sceVu0UnitMatrix(tmpmat);

    if (0.0f < ndirection[0])
    {
        tmpmat[0][0] = -1.0f;
    }

    if (0.0f < ndirection[1])
    {
        tmpmat[1][1] = -1.0f;
    }

    if (0.0f < ndirection[2])
    {
        tmpmat[2][2] = -1.0f;
    }

    Vu0LoadMatrix(tmpmat);

    Vu0ApplyVectorInline(cbbox[0], wbbox[0]);
    Vu0ApplyVectorInline(cbbox[1], wbbox[1]);
    Vu0ApplyVectorInline(cbbox[2], wbbox[2]);
    Vu0ApplyVectorInline(cbbox[3], wbbox[3]);
    Vu0ApplyVectorInline(cbbox[4], wbbox[4]);
    Vu0ApplyVectorInline(cbbox[5], wbbox[5]);
    Vu0ApplyVectorInline(cbbox[6], wbbox[6]);
    Vu0ApplyVectorInline(cbbox[7], wbbox[7]);

    Vu0CopyVector(tmpvec, cbbox[0]);

    for (i = 1; i < 8; i++)
    {
        if (tmpvec[0] > cbbox[i][0])
        {
            tmpvec[0] = cbbox[i][0];
        }

        if (tmpvec[1] > cbbox[i][1])
        {
            tmpvec[1] = cbbox[i][1];
        }

        if (tmpvec[2] > cbbox[i][2])
        {
            tmpvec[2] = cbbox[i][2];
        }
    }

    tmpvec[3] = 0.0f;

    Vu0MulVectorX(tmpmat[3], tmpvec, -1.0f);

    Vu0CopyMatrix(CullingMatrix, tmpmat);
}

#ifdef __vita__
// This snapshot describes the contents of the single shadow target. Only a
// successful player raster may advance it, even when DrawGirl arms a new pose.
static constexpr unsigned int PLAYER_SHADOW_MAX_BONES = 64;
static struct
{
    int valid;
    HeaderSection *shadow_model;
    int msn_no;
    int room_no;
    unsigned int blocks;
    sceVu0FMATRIX lwmtx[PLAYER_SHADOW_MAX_BONES];
    unsigned int coord_count;
    sceVu0FVECTOR bbox[8];
    float ndirection[3];
    unsigned int raster_seq;
} player_shadow_cache;
#endif

static void DrawShadowInternal(ShadowHandle *shandle, EnvFuncCallback env_func,
                              int use_deferred_caster)
{
#ifdef __vita__
    // DrawGirl already saved the pose. Only the visible tick needs a
    // projector, a silhouette or a receiver traversal.
    if (use_deferred_caster && mikupan_hidden_game_tick)
        return;
#endif
    SgCOORDUNIT oldcoord;
    sceVu0FMATRIX tmpmat;
    sceVu0FMATRIX quat;
    sceVu0FMATRIX touei;
    sceVu0FVECTOR tmpvec;
    sceVu0FVECTOR center;
    sceVu0FVECTOR vf2reg;
    HeaderSection *hs;
    static int count = 0;

    _NormalizeVector(ndirection, shandle->direction);

    hs = (HeaderSection *) shandle->shadow_model;

    SetShadowCamera(center, shandle->bbox, GetCoordP(hs));

    shandle->shadow_tex0 = SCE_GS_SET_TEX0_1(
        shadowtex.addr >> 6, shadowtex.width >> 6, SCE_GS_PSMCT16,
        shadowtex.width_p, shadowtex.height_p, 1, SCE_GS_MODULATE,
        shadowtex.addr >> 6, SCE_GS_PSMCT32, 0, 0, 1);

    int use_precast_caster = 0;
#ifdef __vita__
    if (MikuPan_IsShadowEnabled() && use_deferred_caster &&
        MikuPan_ShadowCasterDeferred() && MikuPan_ShadowCasterTake())
    {
        use_precast_caster = 1;
    }
#endif

    if (!use_precast_caster)
    {
        SetShadowEnvironment();
    }

    if (MikuPan_IsShadowEnabled())
    {
        MikuPan_ApplyShadowStrengthFromPs2Alpha(shandle->color[3]);

        if (use_precast_caster)
        {
            /*
             * Opt-in Vita player shadow. MikuPan_ShadowPlayerCasterPrePass()
             * already rasterised this caster before the frame's scene pass
             * existed, and its EndShadowPass() left uShadowMatrix,
             * uShadowStrength and the silhouette map bound for the receiver
             * traversal below. Do not rebuild the projector here: the map was
             * fitted with the previous tick's box, and sampling it with a
             * different matrix would smear the silhouette.
             */
        }
        else
        {
#ifdef __vita__
            // An inline caster overwrites the same target as the pre-pass.
            player_shadow_cache.valid = 0;
            (void) MikuPan_ShadowCasterTake();
#endif
            // scamera.wcv is a PS2 GS-space matrix and is not a valid GL clip
            // transform. Build the projector's world->clip matrix in GL conventions
            // (cglm ortho * lookat, NDC [-1,1]) from world-space inputs instead.
            MikuPan_BeginShadowPass(
                MikuPan_ComputeShadowClipView((float *)center, ndirection, (float *)wbbox));
            DrawShadowModel(hs, shandle->smodel_num);
            MikuPan_EndShadowPass();
        }
    }
#ifndef __vita__
    else
    {
        DrawShadowModel(hs, shandle->smodel_num);
    }
#endif

    SgSetWsMtx(shandle->camera->ws);
    SgSetClipMtx(shandle->camera->wc);
    SgSetClipVMtx(shandle->camera->wcv);

    env_func();

    CalcShadowMatrix(shandle, center, scamera.ax, scamera.ay);
}

void DrawShadow(ShadowHandle *shandle, EnvFuncCallback env_func)
{
    DrawShadowInternal(shandle, env_func, 0);
}

void DrawShadowPlayer(ShadowHandle *shandle, EnvFuncCallback env_func)
{
    /* The only caller whose caster can already be in the map: Miku's, drawn by
     * MikuPan_ShadowPlayerCasterPrePass() before the frame's scene pass. */
    DrawShadowInternal(shandle, env_func, 1);
}

/*
 * Opt-in Vita dynamic shadows: the player's caster pass.
 *
 * The PS2 engine draws each caster and then immediately re-emits the room as
 * receiver geometry, which the GXM backend turns into a mid-frame scene split.
 * At 960x544 RGBA8 + S8D24 that split stores and reloads ~8.4 MB of tiles, so
 * nine casters per frame cost more than the whole 33 ms frame budget.
 *
 * A silhouette only needs one target: the map. The receivers are the room,
 * which is already on screen. So the caster can run before the frame's scene
 * pass even exists, and the receiver decals are drawn later, inside the scene,
 * with no target change at all. That is what this pair does:
 *
 *   ShadowRememberPlayerCaster() - DrawGirl hands over what the pass needs.
 *   MikuPan_ShadowPlayerCasterPrePass() - runs at the start of the visible
 *     tick, one 16/64 KiB load+store instead of a scene split.
 *
 * Use the preceding tick's pose (the hidden tick at 30 FPS or the previous
 * frame at 60 FPS) and sample with the same matrix that rasterised it.
 */
typedef struct
{
    int valid;
    void *shadow_model;
    int msn_no;
    int room_no;
    sceVu0FVECTOR bbox[8];
    sceVu0FVECTOR direction;
    int color[4];
} PlayerShadowCaster;

static PlayerShadowCaster player_caster;
#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
static unsigned int hidden_caster_ticks;
#endif

void ShadowForgetPlayerCaster(void)
{
#ifdef __vita__
    player_shadow_cache.valid = 0;
#endif
    player_caster.valid = 0;
    player_caster.shadow_model = NULL;
    (void) MikuPan_ShadowCasterTake(); // A reload can also follow the pre-pass.
}

void ShadowRememberPlayerCaster(void *shadow_model, sceVu0FVECTOR *bbox,
                                sceVu0FVECTOR direction, const int *color)
{
    int i;

    if (!MikuPan_ShadowCasterDeferred() || shadow_model == NULL || bbox == NULL)
    {
        player_caster.valid = 0;
        return;
    }

#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)
    // gra3dDraw increments disp_frame_counter on both ticks. Only subtract
    // catch-up ticks that supplied this player pose, never an unexplained gap.
    if (mikupan_hidden_game_tick) ++hidden_caster_ticks;
#endif
    player_caster.shadow_model = shadow_model;
    player_caster.msn_no = (int) ingame_wrk.msn_no;
    player_caster.room_no = (int) map_wrk.now_room;

    for (i = 0; i < 8; i++)
    {
        Vu0CopyVector(player_caster.bbox[i], bbox[i]);
    }

    Vu0CopyVector(player_caster.direction, direction);

    for (i = 0; i < 4; i++)
    {
        player_caster.color[i] = color != NULL ? color[i] : 0;
    }

    player_caster.valid = 1;
}

#ifdef __vita__
static bool ShadowRootAxisStable(const float *a, const float *b)
{
    if (memcmp(a, b, 3 * sizeof(float)) == 0)
        return isfinite(a[0]) && isfinite(a[1]) && isfinite(a[2]);
    float dot = 0, aa = 0, bb = 0;
    for (int k = 0; k < 3; ++k)
    {
        dot += a[k] * b[k];
        aa += a[k] * a[k];
        bb += b[k] * b[k];
    }
    // Player matrices may include a uniform model scale.
    return isfinite(dot) && dot > 0.995f * sqrtf(aa * bb);
}

static bool ShadowCanReusePlayerCaster(const HeaderSection *hs, const SgCOORDUNIT *cp,
                                        unsigned int coord_count, unsigned int prepass_seq)
{
    const auto &cache = player_shadow_cache;
    if (!coord_count || coord_count > PLAYER_SHADOW_MAX_BONES || cache.coord_count != coord_count ||
        !cache.valid || cache.shadow_model != hs || cache.msn_no != player_caster.msn_no ||
        cache.room_no != player_caster.room_no || cache.blocks != hs->blocks ||
        memcmp(cache.bbox, player_caster.bbox, sizeof(cache.bbox)) != 0)
    {
        return false;
    }

    // Exact poses can keep the same map indefinitely in either frame mode.
    if (memcmp(cache.ndirection, ndirection, sizeof(cache.ndirection)) == 0)
    {
        unsigned int i = 0;
        while (i < coord_count && memcmp(cache.lwmtx[i], cp[i].lwmtx, sizeof(cache.lwmtx[i])) == 0)
        {
            ++i;
        }
        if (i == coord_count)
        {
            return true;
        }
    }

    // Allow gentle motion for just one visible pre-pass after rasterization.
    if (mikupan_configuration.renderer.frame_rate_mode != MIKUPAN_FRAME_ADAPTIVE_60 ||
        prepass_seq - cache.raster_seq != 1u ||
        !ShadowRootAxisStable(cp[0].lwmtx[0], cache.lwmtx[0][0]) ||
        !ShadowRootAxisStable(cp[0].lwmtx[2], cache.lwmtx[0][2]))
    {
        return false;
    }
    float dot = 0.0f;
    for (int k = 0; k < 3; ++k)
    {
        if (!(fabsf(cp[0].lwmtx[3][k] - cache.lwmtx[0][3][k]) < 15.0f))
        {
            return false;
        }
        dot += ndirection[k] * cache.ndirection[k];
    }
    if (!isfinite(dot) || dot <= 0.995f) return false;

    // A stationary root can hide a sudden animation change. Bound each
    // changed joint's displacement and basis delta (including scale and
    // handedness) relative to the pose actually rasterized.
    for (unsigned int i = 0; i < coord_count; ++i)
    {
        const auto &now = cp[i].lwmtx;
        const auto &old = cache.lwmtx[i];
        if (!memcmp(now, old, sizeof(old))) continue;
        for (int k = 0; k < 3; ++k)
        {
            if (i && !(fabsf(now[3][k] - old[3][k]) < 15.0f)) return false;
            float delta = 0, scale = 0;
            for (int j = 0; j < 3; ++j)
            {
                const float d = now[k][j] - old[k][j];
                delta += d * d;
                scale += old[k][j] * old[k][j];
            }
            if (!(delta <= 0.01f * scale) || !isfinite(scale)) return false;
        }
    }
    return true;
}

static void ShadowSavePlayerCaster(HeaderSection *hs, const SgCOORDUNIT *cp,
                                   unsigned int coord_count, unsigned int prepass_seq)
{
    auto &cache = player_shadow_cache;
    cache.valid = 0;
    if (!coord_count || coord_count > PLAYER_SHADOW_MAX_BONES)
        return;
    cache.coord_count = coord_count;
    cache.shadow_model = hs;
    cache.msn_no = player_caster.msn_no;
    cache.room_no = player_caster.room_no;
    cache.blocks = hs->blocks;
    for (unsigned int i = 0; i < coord_count; ++i)
        memcpy(cache.lwmtx[i], cp[i].lwmtx, sizeof(cache.lwmtx[i]));
    memcpy(cache.bbox, player_caster.bbox, sizeof(cache.bbox));
    memcpy(cache.ndirection, ndirection, sizeof(cache.ndirection));
    cache.raster_seq = prepass_seq;
    cache.valid = 1;
}
#endif

int MikuPan_ShadowPlayerCasterPrePass(void)
{
#if defined(__vita__) && defined(MIKUPAN_VITA_QA)
    MikuPan_VitaSectionScope shadow_pre(MIKUPAN_VITA_SECT_SHADOW_PRE);
#endif
#ifdef __vita__
    if (!MikuPan_GetShadowTexture() || !MikuPan_GetShadowMatrix())
    {
        player_shadow_cache.valid = 0;
    }
#endif
    HeaderSection *hs;
    void *saved_sgd_top;
    SgCOORDUNIT *saved_lcp;
    int saved_blocksm;
    PHEAD *saved_lphead;
    sceVu0FVECTOR center;
    int i;

    if (!MikuPan_ShadowCasterDeferred() || !player_caster.valid)
    {
        (void) MikuPan_ShadowCasterTake();
        return 0;
    }

    /* One pass per request: DrawGirl arms this again when it rebuilds the
     * handle, so a frame that draws no player never repeats the pass. */
    player_caster.valid = 0;

    /* Guard against room/mission/mode/FMV transitions and hidden ticks so a
     * stale pgirlshadow pointer from an earlier room or mode is never walked. */
    if (sys_wrk.game_mode != GAME_MODE_INGAME || ev_wrk.movie_on != 0 ||
#ifdef __vita__
        mikupan_hidden_game_tick ||
#endif
        pgirlshadow == NULL ||
        player_caster.shadow_model != (void *) pgirlshadow ||
        player_caster.msn_no != (int) ingame_wrk.msn_no ||
        player_caster.room_no != (int) map_wrk.now_room)
    {
        (void) MikuPan_ShadowCasterTake();
        return 0;
    }

    hs = (HeaderSection *) player_caster.shadow_model;

    if (hs == NULL)
    {
        (void) MikuPan_ShadowCasterTake();
        return 0;
    }

    SgCOORDUNIT *cp = GetCoordP(hs);
    if (!cp || !hs->blocks)
    {
        ShadowForgetPlayerCaster();
        return 0;
    }
    _NormalizeVector(ndirection, player_caster.direction);
    MikuPan_ApplyShadowStrengthFromPs2Alpha(player_caster.color[3]);
#ifdef __vita__
#ifdef MIKUPAN_USE_GXM_BACKEND
    // PlayerAccessoryInit and SGDLoadInit redirect coordp to pgirlbase.
    // SgMapUnit and CalcGirlCoord walk blocks - 1 coordinates (block 0
    // carries the setup packet). Snapshot the owner, never the proxy length.
    HeaderSection *owner = (HeaderSection *)pgirlbase;
    if (!owner || !owner->coordp || owner->blocks <= 1 || GetCoordP(owner) != cp)
    {
        ShadowForgetPlayerCaster();
        return 0;
    }
    const unsigned int coord_count = hs->blocks <= owner->blocks &&
        hs->blocks <= PLAYER_SHADOW_MAX_BONES ? owner->blocks - 1 : 0;
    const unsigned int prepass_seq = (unsigned int)disp_frame_counter - hidden_caster_ticks;
#else
    const unsigned int coord_count = hs->blocks;
    static unsigned int prepass_seq;
    ++prepass_seq;
#endif
    if (ShadowCanReusePlayerCaster(hs, cp, coord_count, prepass_seq))
    {
        MikuPan_ShadowReapplyCachedState();
        MikuPan_ShadowCasterMarkReady();
        return 1;
    }
    player_shadow_cache.valid = 0;
#endif

    /*
     * The world-space caster box and its centre. SetShadowCamera() computes
     * these too, but it also points nowcamera and the SG matrices at the
     * projector; this pass runs before the scene exists and must leave both
     * alone (the old PS2-side scamera/IPMatrix work is not used by the GXM
     * silhouette or receiver shaders at all).
     */
    Vu0LoadMatrix(cp->lwmtx);

    for (i = 0; i < 8; i++)
    {
        Vu0ApplyVectorInline(wbbox[i], player_caster.bbox[i]);
    }

    sceVu0AddVector(center, wbbox[0], wbbox[7]);
    sceVu0ScaleVector(center, center, 0.5f);
    center[3] = 1.0f;

    /* Restore the SG coordinate and packet state before the visible tick. */
    saved_sgd_top = sgd_top_addr;
    saved_lcp = lcp;
    saved_blocksm = blocksm;
    saved_lphead = lphead;

    MikuPan_BeginShadowPass(MikuPan_ComputeShadowClipView((float *) center,
                                                          ndirection,
                                                          (float *) wbbox));
    DrawShadowModel(hs, -1);
    MikuPan_EndShadowPass();

    sgd_top_addr = saved_sgd_top;
    lcp = saved_lcp;
    blocksm = saved_blocksm;
    lphead = saved_lphead;

    if (MikuPan_GetShadowTexture() != 0 && MikuPan_GetShadowMatrix() != NULL)
    {
#ifdef __vita__
        ShadowSavePlayerCaster(hs, cp, coord_count, prepass_seq);
#endif
        MikuPan_ShadowCasterMarkReady();
        return 1;
    }
    (void) MikuPan_ShadowCasterTake();
    return 0;
}

MIKUPAN_NAMESPACE_END
