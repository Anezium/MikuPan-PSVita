#include "mikupan/mikupan_region.h"
#include "sglight.h"
#include "common.h"
#include "typedefs.h"

#include "sce/libvu0.h"
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#ifdef __vita__
#include "sg_prerender_neon.h"
#include "sg_lightpool.h"
#endif
#endif

#include "graphics/graph3d/libsg.h"
#include "graphics/graph3d/sgdma.h"
#include "graphics/graph3d/sglib.h"
#include "graphics/graph3d/sglight.h"

#include "cglm/mat4.h"
#include "graphics/graph3d/sgsu.h"

#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/rendering/mikupan_profiler.h"
#ifdef MIKUPAN_VITA_MESH_REFRESH
#include "mikupan/rendering/mikupan_meshcache.h"
#endif
#include "mikupan/rendering/mikupan_renderer.h"
#include "mikupan/gameplay/mikupan_graph3d_compat.h"
#include "mikupan/ui/mikupan_ui.h"

#include <stdio.h>


MIKUPAN_NAMESPACE_BEGIN

static int stack_num = 0;
static int dbg_flg = 0;

#ifdef __vita__
alignas(16) static SgVULightCoord g_vita_draw_light_coord;
#endif

static int write_counter;

// The original standalone entry points always accumulate existing colours.
// Only a whole-model reset can supply zero as the initial colour.
#ifdef __vita__
static bool reset_preset_colors;
static uintptr_t reset_first_unseen;
#else
static constexpr bool reset_preset_colors = false;
#endif

static SgLIGHT *stack_light[9];
static sceVu0FVECTOR stack_eye[3];
static int stack_light_num[9];

#define GET_MESH_TYPE(intpointer) (char) ((char *) intpointer)[13]
#define GET_MESH_GLOOPS(intpointer) (int) ((char *) intpointer)[14]
#define POW2(x) ((x) * (x))
#define MIN(x, y) (x) < (y) ? (x) : (y)
#define MAX(x, y) (x) < (y) ? (y) : (x)

sceVu0FVECTOR vf0 = {0.0f, 0.0f, 0.0f, 1.0f};
sceVu0FVECTOR vf1 = {1.0f, 1.0f, 1.0f, -1.0f};
LMATRIX __work_matrix_0; // in [vf4:vf6], set in SetMaterialDataPrerender (from SPAD[0x110])
sceVu0FMATRIX __work_matrix_1; // in [vf7:vf10], set in SetMaterialDataPrerender (from SPAD[0x150])
sceVu0FMATRIX __work_matrix_2; // in [vf14:vf16], set in _CalcPointA
sceVu0FMATRIX __work_matrix_3; // in [vf20:vf22], set in asm_CalcSpotlight and read in _ReadDLightMtx and _CalcPointB

sceVu0FMATRIX __work_matrix_4; // in [vf23:vf25], read in _ReadSLightMtx which is unused so can be treated as a local in the remaining functions
sceVu0FMATRIX __work_matrix_5; // in [vf26:vf28], read in _ReadDColor which is unused so can be treated as a local in the remaining functions

sceVu0FVECTOR __work_vf12; // in vf12, set in _SetSpotPos (pos)
sceVu0FVECTOR __work_vf13; // in vf13, set in _SetSpotPos (dir)
sceVu0FVECTOR __work_vf17; // in vf17, set in _CalcPointA
sceVu0FVECTOR __work_vf18; // in vf18, set in asm_2__SetPreRenderTYPE0, asm_CalcSpotLight and _CalcPointB
sceVu0FVECTOR __work_vf19; // in vf19, set in load_abmient

//#define SCRATCHPAD ((u_char *)0x70000000)
#define SCRATCHPAD ((u_char *) ps2_virtual_scratchpad)

/// Worker threads for the light prepass. 0 keeps every mesh on the calling
/// thread. The platform layer overrides this from its startup configuration
/// before the first palette change; see MikuPan_SgLightPoolWorkers in
/// sglight.h.
int MikuPan_SgLightPoolWorkers = MIKUPAN_SG_LIGHT_POOL_WORKERS;

/// Platform-side setter. Declared for C in vita/platform/vita_diag.h so the
/// startup configuration can pick the worker count before the first palette
/// change. Applying it after the pool has started does not take effect until
/// the next process start: the batch sizes are fixed at Start().
extern "C" void MikuPan_SetSgLightPoolWorkers(int workers)
{
    MikuPan_SgLightPoolWorkers = workers < 0 ? 0 : (workers > 2 ? 2 : workers);
}

void SgPreRenderDbgOn()
{
    dbg_flg = 1;
}

void SgPreRenderDbgOff()
{
    dbg_flg = 0;
}

void QueSetMatrix(sceVu0FMATRIX m, int que, sceVu0FVECTOR v)
{
    sceVu0FVECTOR tmpv;

    _NormalizeVector(tmpv, v);

    m[0][que] = tmpv[0];
    m[1][que] = tmpv[1];
    m[2][que] = tmpv[2];
}

void QueSetMatrixNonNormalized(sceVu0FMATRIX m, int que, sceVu0FVECTOR v)
{
    m[0][que] = v[0];
    m[1][que] = v[1];
    m[2][que] = v[2];
}

void SgSetAmbient(sceVu0FVECTOR ambient)
{
    if (memcmp(TAmbient, ambient, 3 * sizeof(float)) != 0)
    {
        ++MikuPan_SgLightEpoch;
    }
    Vu0CopyVector(TAmbient, ambient);
}

void SgSetDefaultLight(sceVu0FVECTOR eye, SgLIGHT *p0, SgLIGHT *p1, SgLIGHT *p2)
{
    sceVu0FVECTOR nl;
    sceVu0FVECTOR tmpv;
    SgLIGHT *po[3];
    int i;

    _NormalizeVector(ieye, eye);

    Vu0MulVectorX(ieye, ieye, -1.0f);

    for (i = 0; i < 3; i++)
    {
        Vu0ZeroVector(DLightMtx[i]);
        Vu0ZeroVector(SLightMtx[i]);
        Vu0ZeroVector(DColorMtx[i]);
        Vu0ZeroVector(SColorMtx[i]);
    }

    po[0] = p0;
    po[1] = p1;
    po[2] = p2;

    for (i = 0; i < 3; i++)
    {
        if (po[i] != NULL)
        {
            _NormalizeVector(nl, po[i]->direction);
            Vu0CopyVector(DColorMtx[i], po[i]->diffuse);
            Vu0CopyVector(SColorMtx[i], po[i]->specular);
            QueSetMatrix(DLightMtx, i, nl);
            Vu0AddVector(tmpv, ieye, nl);
            _NormalizeVector(tmpv, tmpv);
            QueSetMatrix(SLightMtx, i, tmpv);
        }
        else
        {
            Vu0ZeroVector(DColorMtx[i]);
            Vu0ZeroVector(SColorMtx[i]);
        }
    }

    DColorMtx[0][3] = 1.0f;
}

static void _SetColorMtx(sceVu0FMATRIX dc, sceVu0FMATRIX sc, sceVu0FVECTOR am, sceVu0FVECTOR* v)
{
    sceVu0FVECTOR vf12, vf13, vf14, vf19;

    vf19[0] = (v[0][0] * am[0] * am[3]) + (v[3][0] * dc[0][3]);
    vf19[1] = (v[0][1] * am[1] * am[3]) + (v[3][1] * dc[0][3]);
    vf19[2] = (v[0][2] * am[2] * am[3]) + (v[3][2] * dc[0][3]);
    vf19[3] = dc[0][3];

    __work_matrix_5[0][0] = dc[0][0] * v[1][0] * dc[0][3];
    __work_matrix_5[0][1] = dc[0][1] * v[1][1] * dc[0][3];
    __work_matrix_5[0][2] = dc[0][2] * v[1][2] * dc[0][3];

    __work_matrix_5[1][0] = dc[1][0] * v[1][0] * dc[0][3];
    __work_matrix_5[1][1] = dc[1][1] * v[1][1] * dc[0][3];
    __work_matrix_5[1][2] = dc[1][2] * v[1][2] * dc[0][3];
    __work_matrix_5[1][3] = v[1][3];

    __work_matrix_5[2][0] = dc[2][0] * v[1][0] * dc[0][3];
    __work_matrix_5[2][1] = dc[2][1] * v[1][1] * dc[0][3];
    __work_matrix_5[2][2] = dc[2][2] * v[1][2] * dc[0][3];

    vf12[0] = sc[0][0] * v[2][0] * sc[1][3];
    vf12[1] = sc[0][1] * v[2][1] * sc[1][3];
    vf12[2] = sc[0][2] * v[2][2] * sc[1][3];
    vf12[3] = v[2][3];

    vf13[0] = sc[1][0] * v[2][0] * sc[1][3];
    vf13[1] = sc[1][1] * v[2][1] * sc[1][3];
    vf13[2] = sc[1][2] * v[2][2] * sc[1][3];
    vf13[3] = v[1][3];

    vf14[0] = sc[2][0] * v[2][0] * sc[1][3];
    vf14[1] = sc[2][1] * v[2][1] * sc[1][3];
    vf14[2] = sc[2][2] * v[2][2] * sc[1][3];
    vf14[3] = sc[2][3];

    vf19[3] = sc[2][3]; // ?

    // Move __work_matrix_5 into VU MEM+0x1A0
    // Move vf12 into VU MEM+0x1D0
    // Move vf13 into VU MEM+0x1E0
    // Move vf14 into VU MEM+0x1F0
    // Move vf19 into VU MEM+0x200
}

void _ReadDLightMtx(sceVu0FMATRIX tmp)
{
    memcpy(tmp, __work_matrix_3, sizeof(LMATRIX));
}

static void _ReadSLightMtx(sceVu0FMATRIX tmp)
{
    memcpy(tmp, __work_matrix_4, sizeof(LMATRIX));
}

void _ReadDColor(sceVu0FMATRIX tmp)
{
    memcpy(tmp, __work_matrix_5, sizeof(LMATRIX));
}

static int Tim2CalcBufWidth(int psm, int w)
{
    switch (psm)
    {
        case SCE_GS_PSMT8H:
        case SCE_GS_PSMT4HL:
        case SCE_GS_PSMT4HH:
        case SCE_GS_PSMCT32:
        case SCE_GS_PSMCT24:
        case SCE_GS_PSMZ32:
        case SCE_GS_PSMZ24:
        case SCE_GS_PSMCT16:
        case SCE_GS_PSMCT16S:
        case SCE_GS_PSMZ16:
        case SCE_GS_PSMZ16S:
            return (w + 63) / 64;
            break;
        case SCE_GS_PSMT8:
        case SCE_GS_PSMT4:
            w = (w + 63) / 64;

            if (w & 1)
            {
                w++;
            }
            return w;
            break;
    }

    return 0;
}

int GetDecay()
{
    u_int tmp = 0;

    //__asm__ volatile("\n\
    //    cfc2    %0,$vi13\n\
    //    ": :"r"(tmp)
    //);

    return tmp;
}

static inline void _SetDevay_asm(u_int decay)
{
    //__asm__ volatile("\n\
    //    ctc2    %0,$vi13\n\
    //    ": :"r"(decay)
    //);
}

static void SetDecay(u_int decay)
{
    int count;
    // u_int decay;

    count = 0;

    while (decay != 0)
    {
        decay >>= 1;
        count++;
    }

    _SetDevay_asm(count);
}

float SetMaxColor255(sceVu0FVECTOR dcol, sceVu0FVECTOR col)
{
    float div;

    if (col[0] > col[1])
    {
        if (col[0] > col[2])
        {
            div = col[0] / 255.0f;
        }
        else
        {
            div = col[2] / 255.0f;
        }
    }
    else if (col[1] > col[2])
    {
        div = col[1] / 255.0f;
    }
    else
    {
        div = col[2] / 255.0f;
    }

    if (div == 0.0f)
    {
        div = 1.0f;
    }

    sceVu0DivVectorXYZ(dcol, col, div);

    return div;
}

void SetBWLight(sceVu0FVECTOR col)
{
    float bwcolor;

    if (loadbw_flg != 0)
    {
        bwcolor = (col[0] + col[1] + col[2]) / 3.0f;
        col[0] = col[1] = col[2] = bwcolor;
    }
}

void SetMaterialPointer()
{
    SgLightParallelp = (SgVULightParallel *) &SCRATCHPAD[0x300];
    SgLightSpotp = (SgVULightSpot *) &SCRATCHPAD[0x370];
    SgLightPointp = (SgVULightPoint *) &SCRATCHPAD[0x3f0];
}

#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
static int old_tag_buf = -1;
static SgMaterialC *old_pmatC = NULL;
static unsigned int old_upload_epoch = 0;

static inline bool CachedLightGroupsMatch(const SgMaterialC *m)
{
    if (m->cache_on < 0 || m->Point.num != SgPointGroupNum || m->Spot.num != SgSpotGroupNum)
        return false;
    if (m->Point.num)
        for (int i = 0; i < 3; ++i)
            if (m->Point.lnum[i] != SgPointGroup[0].lnum[i]) return false;
    if (m->Spot.num)
        for (int i = 0; i < 3; ++i)
            if (m->Spot.lnum[i] != SgSpotGroup[0].lnum[i]) return false;
    return true;
}

// Only for adjacent 0x12/0x32 packets in SgSortUnitPrimP. At the first
// mesh, two tags are already queued. Its pending buffer costs one tag
// and one quadword. Each subsequent mesh costs three tags and one
// quadword. A flush before the repeat would invalidate this prediction.
bool SgMaterialRepeatIsNoop(const u_int *prim, int preceding_meshes)
{
#ifdef __vita__
    (void)preceding_meshes;
    if (model_buffer_size - 0x400 <= sbuffer_p)
        return false;
#else
    if (model_buffer_size - 0x400 <= sbuffer_p + preceding_meshes ||
        model_tag_size - 10 <= vu1tag_num + 1 + 3 * (preceding_meshes - 1))
        return false;
#endif
    return old_tag_buf == tagswap && MikuPan_SgLightEpoch == old_upload_epoch &&
           old_pmatC && old_pmatC == MikuPan_GetHostPointer(prim[2]) &&
           CachedLightGroupsMatch(old_pmatC);
}
#endif

void SetMaterialDataVU(u_int *prim)
{
#ifndef MIKUPAN_VITA_EXTEND_PRESET_RUNS
    static int old_tag_buf = -1;
#endif
    qword *base;
    SgMaterialC *pmatC;
#ifndef MIKUPAN_VITA_EXTEND_PRESET_RUNS
    static SgMaterialC *old_pmatC = NULL;
    /* MikuPan_SgLightEpoch right after the last cached upload of old_pmatC. */
    static unsigned int old_upload_epoch = 0;
#endif
    int i;
    int qwc;

#ifdef __vita__
    if (sbuffer_p >= model_buffer_size - 0x400)
    {
        FlushModel(0);
    }
#endif

    if (old_tag_buf != tagswap)
    {
        ClearMaterialCache((HeaderSection *) sgd_top_addr);
        old_tag_buf = tagswap;
        ++MikuPan_SgLightEpoch;
    }

    pmatC = (SgMaterialC *) MikuPan_GetHostPointer(prim[2]);

#if defined(MIKUPAN_USE_GXM_BACKEND) && defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
    // Adjacent materials often change only the texture. A VU packet is
    // immutable until the next buffer swap. Share its lighting metadata,
    // leaving the material's own texture and primitive fields untouched.
    if (pmatC != old_pmatC && old_pmatC && old_upload_epoch == MikuPan_SgLightEpoch &&
        pmatC->primtype == old_pmatC->primtype && CachedLightGroupsMatch(old_pmatC))
    {
        constexpr size_t begin = offsetof(SgMaterialC, Ambient);
        constexpr size_t bytes = offsetof(SgMaterialC, cache_on) - begin;
        static_assert(bytes == 16 * sizeof(float));
        if (!memcmp((const u_char *)pmatC + begin, (const u_char *)old_pmatC + begin, bytes))
        {
            pmatC->cache_on = old_pmatC->cache_on;
            pmatC->tagd_addr = old_pmatC->tagd_addr;
            pmatC->qwc = old_pmatC->qwc;
            pmatC->Point = old_pmatC->Point;
            pmatC->Spot = old_pmatC->Spot;
            old_pmatC = pmatC;
            return;
        }
    }
#endif

    if (pmatC->cache_on >= 0)
    {
        if (pmatC->Point.num == SgPointGroupNum
            && pmatC->Spot.num == SgSpotGroupNum)
        {
            if (pmatC->Point.num != 0)
            {
                for (i = 0; i < 3; i++)
                {
                    if (pmatC->Point.lnum[i] != SgPointGroup[0].lnum[i])
                    {
                        goto label;
                    }
                }
            }

            if (SgSpotGroupNum != 0)
            {
                for (i = 0; i < 3; i++)
                {
                    if (pmatC->Spot.lnum[i] != SgSpotGroup[0].lnum[i])
                    {
                        goto label;
                    }
                }
            }

            if (pmatC == old_pmatC)
            {
                /* Nothing the upload reads changed since it last ran for
                 * this material: the renderer already holds the same light
                 * and material data. */
                if (MikuPan_SgLightEpoch == old_upload_epoch)
                {
                    return;
                }

                MikuPan_UploadCachedSgMaterialLighting(pmatC);
                old_upload_epoch = MikuPan_SgLightEpoch;
                return;
            }

            old_pmatC = pmatC;

            MikuPan_UploadCachedSgMaterialLighting(pmatC);
            old_upload_epoch = MikuPan_SgLightEpoch;

#ifndef __vita__
            AppendDmaTag(pmatC->tagd_addr, pmatC->qwc);
            FlushModel(0);
#endif

            return;
        }
    }

label:
    base = (qword *) getObjWrk();

    old_pmatC = pmatC;
    /* Invalidate the previous material before rebuilding the packet. */
    ++MikuPan_SgLightEpoch;
    pmatC->tagd_addr =
        (u_int) MikuPan_GetPs2OffsetFromHostPointer(base) & 0x0fffffff;
    qwc = 0;

    if (SgSpotGroupNum != 0)
    {
        SgLightSpotp = (SgVULightSpot *) base;
        base += 8;
        qwc += 8;
    }

    if (SgPointGroupNum != 0)
    {
        SgLightPointp = (SgVULightPoint *) base;
        base += 8;
        qwc += 8;
    }

    SgLightParallelp = (SgVULightParallel *) base;
    qwc += 8;

    pmatC->qwc = qwc;

    SetMaterialData(prim);
#ifdef __vita__
    // SetMaterialData also issued the native upload. Record it before
    // FlushModel so the normal tag and light invalidations still apply.
    old_upload_epoch = MikuPan_SgLightEpoch;
#endif

    if (SgSpotGroupNum != 0)
    {
#ifndef __vita__
        SgLightSpotp->SpotVif[0] = SCE_VIF1_SET_NOP(0);
        SgLightSpotp->SpotVif[1] = SCE_VIF1_SET_NOP(0);
        SgLightSpotp->SpotVif[2] = SCE_VIF1_SET_STCYCL(4, 4, 0);
        SgLightSpotp->SpotVif[3] = SCE_VIF1_SET_UNPACK(
            0x35, 7, V4_32, 0);// VIF1_TOPS=0x35, count=7, V4_32, irq=0
#endif

        pmatC->Spot.lnum[0] = SgSpotGroup[0].lnum[0];
        pmatC->Spot.lnum[1] = SgSpotGroup[0].lnum[1];
        pmatC->Spot.lnum[2] = SgSpotGroup[0].lnum[2];
    }

    pmatC->Spot.num = SgSpotGroupNum;

    if (SgPointGroupNum != 0)
    {
#ifndef __vita__
        SgLightPointp->PointVif[0] = SCE_VIF1_SET_NOP(0);
        SgLightPointp->PointVif[1] = SCE_VIF1_SET_NOP(0);
        SgLightPointp->PointVif[2] = SCE_VIF1_SET_STCYCL(4, 4, 0);
        SgLightPointp->PointVif[3] = SCE_VIF1_SET_UNPACK(
            0x3c, 7, V4_32, 0);// VIF1_TOPS=0x3c, count=7, V4_32, irq=0
#endif

        pmatC->Point.lnum[0] = SgPointGroup[0].lnum[0];
        pmatC->Point.lnum[1] = SgPointGroup[0].lnum[1];
        pmatC->Point.lnum[2] = SgPointGroup[0].lnum[2];
    }

    pmatC->Point.num = SgPointGroupNum;

#ifndef __vita__
    SgLightParallelp->ParallelVif[0] = SCE_VIF1_SET_NOP(0);
    SgLightParallelp->ParallelVif[1] = SCE_VIF1_SET_NOP(0);
    SgLightParallelp->ParallelVif[2] = SCE_VIF1_SET_STCYCL(4, 4, 0);
    SgLightParallelp->ParallelVif[3] = SCE_VIF1_SET_UNPACK(
        0x2e, 7, V4_32, 0);// VIF1_TOPS=0x2e, count=7, V4_32, irq=0

    AppendDmaBuffer(qwc);
    FlushModel(0);
#else
    sbuffer_p += qwc;
#endif
}

void ClearMaterialCache(HeaderSection *hs)
{
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
    // Never dereference a material from a previous model or packet arena.
    old_pmatC = nullptr;
#endif
    if (hs->materials == 0)
        return;

    SgMaterial *materials = GetMatP(hs);
    for (int i = 0; i < hs->materials; ++i)
    {
        materials[i].vifcode[0] = -1;
    }
}

void SetMaterialPointerCoord()
{
    ++MikuPan_SgLightEpoch;
    SgLightCoordp = (SgVULightCoord *) &SCRATCHPAD[0x1a0];
}

void SetMaterialPointerCoordVU()
{
#ifdef __vita__
    if (SgLightCoordp != &g_vita_draw_light_coord)
    {
        ++MikuPan_SgLightEpoch;
    }
    SgLightCoordp = &g_vita_draw_light_coord;
#else
    ++MikuPan_SgLightEpoch;
    SgLightCoordp = (SgVULightCoord *) &((u_char *) getObjWrk())[0x1a0];
#endif
}

inline static void load_abmient(sceVu0FVECTOR amb)
{
    memcpy(__work_vf19, amb, sizeof(sceVu0FVECTOR));
}

void SetMaterialDataPrerender()
{
    memcpy(__work_matrix_0, &SCRATCHPAD[0x110], sizeof(LMATRIX));
    memcpy(__work_matrix_1, &SCRATCHPAD[0x150], sizeof(sceVu0FMATRIX));

    load_abmient(SgLightParallelp->Parallel_Ambient);
}

#ifdef __vita__
struct PreRenderUpload
{
    bool valid = false;
    u_int type;
    float colors[16];

    bool repeated(const SgMaterialC *material)
    {
        static_assert(offsetof(SgMaterialC, cache_on) - offsetof(SgMaterialC, Ambient) == sizeof(colors));
        const auto *source = (const unsigned char *)material + offsetof(SgMaterialC, Ambient);
        if (valid && type == material->primtype && !memcmp(colors, source, sizeof(colors)))
            return true;
        valid = true;
        type = material->primtype;
        memcpy(colors, source, sizeof(colors));
        return false;
    }
};
#else
struct PreRenderUpload {};
#endif

static void ApplyMaterialData(u_int *prim, PreRenderUpload *upload)
{
    int i;
    int j;
    SgMaterialC *pmatC;
    sceVu0FVECTOR *dvec;
    float max_color;

    //pmatC = (SgMaterialC *)prim[2];
    pmatC = (SgMaterialC *) MikuPan_GetHostAddress(prim[2]);
    pmatC->cache_on = 1;

#ifdef __vita__
    if (upload && upload->repeated(pmatC))
    {
        // Only the destination material changed. Keep its tags, both epoch
        // changes and the one accumulating scratch lane. XYZ multiplies
        // leave W intact. A point or spot group overwrites it with XYZW.
        if (!SgPointGroupNum && !SgSpotGroupNum)
            ((float *)&SCRATCHPAD[0x620])[3] += pmatC->Emission[3];
        pmatC->Point.num = SgPointGroupNum;
        if (SgPointGroupNum)
            memcpy(pmatC->Point.lnum, SgPointGroup[SgPointGroupNum - 1].lnum, sizeof(pmatC->Point.lnum));
        pmatC->Spot.num = SgSpotGroupNum;
        if (SgSpotGroupNum)
            memcpy(pmatC->Spot.lnum, SgSpotGroup[SgSpotGroupNum - 1].lnum, sizeof(pmatC->Spot.lnum));
        MikuPan_SgLightEpoch += mikupan_hidden_game_tick ? 1u : 2u;
        return;
    }
#endif

    if (pmatC->primtype != 0)
    {
        TAmbient[3] = 128.0f;
        DColorMtx[0][3] = 192.0f;
        SColorMtx[1][3] =
            (pmatC->Specular[0] + pmatC->Specular[1] + pmatC->Specular[2])
            * 43.0f;
    }
    else
    {
        TAmbient[3] = 255.0f;
        DColorMtx[0][3] = 255.0f;
        SColorMtx[1][3] =
            (pmatC->Specular[0] + pmatC->Specular[1] + pmatC->Specular[2])
            * 86.0f;
    }

    SColorMtx[2][3] = 255.0f;
    dvec = (sceVu0FVECTOR *) &SCRATCHPAD[0x620];

    Vu0MulVectorXYZ(*dvec, TAmbient, pmatC->Ambient);
    Vu0AddVector(*dvec, *dvec, pmatC->Emission);
    SetBWLight(*dvec);
    Vu0MulVectorX(SgLightParallelp->Parallel_Ambient, *dvec, TAmbient[3]);

    SgLightParallelp->Parallel_Ambient[3] = SColorMtx[2][3];

    for (i = 0; i < SgInfiniteNum; i++)
    {
        Vu0MulVectorXYZ(*dvec, DColorMtx[i], pmatC->Diffuse);
        SetBWLight(*dvec);
        Vu0MulVectorX(SgLightParallelp->Parallel_DColor[i], *dvec,
                      DColorMtx[0][3]);
        Vu0MulVectorXYZ(*dvec, SColorMtx[i], pmatC->Specular);
        SetBWLight(*dvec);
        Vu0MulVectorX(SgLightParallelp->Parallel_SColor[i], *dvec,
                      SColorMtx[1][3]);
    }

    for (; i < 3; i++)
    {
        Vu0ZeroVector(SgLightParallelp->Parallel_DColor[i]);
        Vu0ZeroVector(SgLightParallelp->Parallel_SColor[i]);
    }

    SgLightParallelp->Parallel_DColor[0][3] = pmatC->Diffuse[3];
    SgLightParallelp->Parallel_SColor[0][3] = pmatC->Diffuse[3];

    pmatC->Point.num = SgPointGroupNum;

    for (i = 0; i < SgPointGroupNum; i++)
    {
        SgPOINTGROUP *ppg = &SgPointGroup[i];

        for (j = 0; j < 3; j++)
        {
            Vu0MulVectorXYZW(*dvec, ppg->DColorMtx[j], pmatC->Diffuse);
            SetBWLight(*dvec);
            Vu0MulVectorX(*dvec, *dvec, DColorMtx[0][3]);

            max_color = SetMaxColor255(SgLightPointp->Point_DColor[j], *dvec);

            Vu0MulVectorXYZW(*dvec, ppg->SColorMtx[j], pmatC->Specular);
            SetBWLight(*dvec);
            Vu0MulVectorX(SgLightPointp->Point_SColor[j], *dvec,
                          SColorMtx[1][3] / max_color);

            SgLightPointp->Point_btimes[j] = ppg->btimes[j] * max_color;
            pmatC->Point.lnum[j] = ppg->lnum[j];
        }
    }

    pmatC->Spot.num = SgSpotGroupNum;

    for (i = 0; i < SgSpotGroupNum; i++)
    {
        SgSPOTGROUP *spg = &SgSpotGroup[i];

        for (j = 0; j < 3; j++)
        {
            Vu0MulVectorXYZW(*dvec, spg->DColorMtx[j], pmatC->Diffuse);
            SetBWLight(*dvec);
            Vu0MulVectorX(*dvec, *dvec, DColorMtx[0][3]);

            max_color = SetMaxColor255(SgLightSpotp->Spot_DColor[j], *dvec);

            Vu0MulVectorXYZW(*dvec, spg->SColorMtx[j], pmatC->Specular);
            SetBWLight(*dvec);
            Vu0MulVectorX(SgLightSpotp->Spot_SColor[j], *dvec,
                          SColorMtx[1][3] / max_color);

            SgLightSpotp->Spot_btimes[j] = spg->btimes[j] * max_color;
            pmatC->Spot.lnum[j] = spg->lnum[j];
        }
    }

    MikuPan_UploadSgMaterialLighting(pmatC,
                                      SgLightParallelp,
                                      SgLightPointp,
                                      SgPointGroupNum,
                                      SgPointGroup[0].lnum,
                                      SgLightSpotp,
                                      SgSpotGroupNum,
                                      SgSpotGroup[0].lnum);
}

void SetMaterialData(u_int *prim)
{
    ApplyMaterialData(prim, nullptr);
}

static void _SetDLight(sceVu0FMATRIX m0)
{
    memcpy(__work_matrix_3, m0, sizeof(LMATRIX));
    /* Sends m0 to VU mem+0x140 */
}

static void _SetSLight(sceVu0FMATRIX m0)
{
    memcpy(__work_matrix_4, m0, sizeof(LMATRIX));
    /* Sends m0 to VU mem+0x170 */
}

static void SetPointGroupImpl(bool write_positions)
{
    int i;
    int gnum;
    int gcount;
    SgLIGHT *TmpLight;
    SgPOINTGROUP *TmpGroup;

    if (SgPointNum == 0)
    {
        SgPointGroupNum = 0;
        SgPointGroup[0].lnum[0] = -1;
        SgPointGroup[0].lnum[1] = -1;
        SgPointGroup[0].lnum[2] = -1;
        return;
    }

    Vu0ZeroVector(SgPointGroup[0].DColorMtx[0]);
    Vu0ZeroVector(SgPointGroup[0].DColorMtx[1]);
    Vu0ZeroVector(SgPointGroup[0].DColorMtx[2]);

    Vu0ZeroVector(SgPointGroup[0].SColorMtx[0]);
    Vu0ZeroVector(SgPointGroup[0].SColorMtx[1]);
    Vu0ZeroVector(SgPointGroup[0].SColorMtx[2]);

    SgPointGroup[0].btimes[0] = 0.0f;
    SgPointGroup[0].btimes[1] = 0.0f;
    SgPointGroup[0].btimes[2] = 0.0f;

    SgPointGroup[0].lnum[0] = -1;
    SgPointGroup[0].lnum[1] = -1;
    SgPointGroup[0].lnum[2] = -1;

    gnum = gcount = 0;

    for (i = 0; i < SgPointNum; i++)
    {
        TmpLight = &SgPointLight[i];
        TmpGroup = &SgPointGroup[gnum];

        if (TmpLight->Enable != 0 || TmpLight->SEnable != 0)
        {
            continue;
        }

        if (write_positions)
        {
            // Seed unused prerender lanes on the first selected light,
            // without a separate search on every native draw.
            if (!gcount)
            {
                Vu0CopyVector(SgLightCoordp->Point_pos[1], TmpLight->pos);
                Vu0CopyVector(SgLightCoordp->Point_pos[2], TmpLight->pos);
                SgLightCoordp->Point_pos[1][3] = SgLightCoordp->Point_pos[2][3] =
                    10000000.0f;
                Vu0CopyVector(SgLightCoordp->Point_eyevec, ieye);
            }
            Vu0CopyVector(SgLightCoordp->Point_pos[gcount], TmpLight->pos);

            if (TmpLight->intens != 0.0f)
            {
                SgLightCoordp->Point_pos[gcount][3] =
                    1.0f
                    / (TmpLight->power * TmpLight->intens
                       * (TmpLight->diffuse[0] + TmpLight->diffuse[1]
                          + TmpLight->diffuse[2]));
            }
            else
            {
                SgLightCoordp->Point_pos[gcount][3] = 0.0f;
            }
        }

        TmpGroup->btimes[gcount] = TmpLight->power;

        Vu0CopyVector(TmpGroup->DColorMtx[gcount], TmpLight->diffuse);
        Vu0CopyVector(TmpGroup->SColorMtx[gcount], TmpLight->specular);

        TmpGroup->lnum[gcount] = i;

        gcount++;

        if (gcount > 2)
        {
            gcount = 0;
            gnum++;

            if (gnum > 0)
            {
                i = SgPointNum + 100;
            }
        }
    }
}

void SetPointGroup()
{
    SetPointGroupImpl(true);
}

#ifdef __vita__
static void SetPointGroupDraw()
{
    SetPointGroupImpl(false);
}
#endif

static void SetSpotGroupImpl(sceVu0FMATRIX wlmtx, bool write_positions)
{
    int i;
    int gnum;
    int gcount;
    sceVu0FVECTOR dtmp;
    sceVu0FVECTOR stmp;
    SgLIGHT *TmpLight;
    SgSPOTGROUP *TmpGroup;

    if (SgSpotNum == 0)
    {
        SgSpotGroupNum = 0;
        SgSpotGroup[0].lnum[0] = -1;
        SgSpotGroup[0].lnum[1] = -1;
        SgSpotGroup[0].lnum[2] = -1;
    }
    else
    {
        for (i = 0; i < 1; i++)
        {
            SgSPOTGROUP *TmpGroup = &SgSpotGroup[i];

            SgLightCoordp->Spot_intens[0] = 100.0f;
            SgLightCoordp->Spot_intens[1] = 100.0f;
            SgLightCoordp->Spot_intens[2] = 100.0f;
            SgLightCoordp->Spot_intens_b[0] = 1.0f;
            SgLightCoordp->Spot_intens_b[1] = 1.0f;
            SgLightCoordp->Spot_intens_b[2] = 1.0f;

            if (write_positions)
            {
                Vu0CopyVector(SgLightCoordp->Spot_pos[1], SgSpotLight->pos);
                Vu0CopyVector(SgLightCoordp->Spot_pos[2], SgSpotLight->pos);

                Vu0ZeroVector(SgLightCoordp->Spot_WDLightMtx[1]);
                Vu0ZeroVector(SgLightCoordp->Spot_WDLightMtx[2]);
                Vu0ZeroVector(SgLightCoordp->Spot_SLightMtx[0]);
                Vu0ZeroVector(SgLightCoordp->Spot_SLightMtx[1]);
                Vu0ZeroVector(SgLightCoordp->Spot_SLightMtx[2]);
            }

            TmpGroup->btimes[0] = 1.0f;
            TmpGroup->btimes[1] = 1.0f;
            TmpGroup->btimes[2] = 1.0f;

            Vu0ZeroVector(TmpGroup->DColorMtx[0]);
            Vu0ZeroVector(TmpGroup->DColorMtx[1]);
            Vu0ZeroVector(TmpGroup->DColorMtx[2]);
            Vu0ZeroVector(TmpGroup->SColorMtx[0]);
            Vu0ZeroVector(TmpGroup->SColorMtx[1]);
            Vu0ZeroVector(TmpGroup->SColorMtx[2]);

            TmpGroup->lnum[0] = -1;
            TmpGroup->lnum[1] = -1;
            TmpGroup->lnum[2] = -1;
        }

        gnum = gcount = 0;

        for (i = 0; i < SgSpotNum; i++)
        {
            TmpLight = &SgSpotLight[i];
            TmpGroup = &SgSpotGroup[gnum];

            if (TmpLight->Enable != 0 || TmpLight->SEnable != 0)
            {
                continue;
            }

            if (write_positions)
            {
                Vu0CopyVector(SgLightCoordp->Spot_pos[gcount], TmpLight->pos);
                Vu0CopyVector(SgLightCoordp->Spot_WDLightMtx[gcount],
                              TmpLight->direction);

                if (wlmtx != NULL)
                {
                    Vu0LoadMatrix(wlmtx);
                    Vu0ApplyVectorInline(dtmp, TmpLight->direction);
                    Vu0ApplyVectorInline(stmp, ieye);
                }
                else
                {
                    Vu0CopyVector(dtmp, TmpLight->direction);
                    Vu0CopyVector(stmp, ieye);
                }

                Vu0SubVector(stmp, dtmp, stmp);
                QueSetMatrix(SgLightCoordp->Spot_SLightMtx, gcount, dtmp);
            }

            SgLightCoordp->Spot_intens[gcount] = TmpLight->intens;
            SgLightCoordp->Spot_intens_b[gcount] = TmpLight->intens_b;

            TmpGroup->btimes[gcount] = TmpLight->btimes;

            Vu0CopyVector(TmpGroup->DColorMtx[gcount], TmpLight->diffuse);
            Vu0CopyVector(TmpGroup->SColorMtx[gcount], TmpLight->specular);

            TmpGroup->lnum[gcount] = i;

            gcount++;

            if (gcount > 2)
            {
                gcount = 0;
                gnum++;

                if (gnum > 0)
                {
                    i = SgSpotNum + 100;
                }
            }
        }
    }
}

void SetSpotGroup(sceVu0FMATRIX wlmtx)
{
    SetSpotGroupImpl(wlmtx, true);
}

#ifdef __vita__
static void SetSpotGroupDraw()
{
    SetSpotGroupImpl(NULL, false);
}
#endif

void SetLightData(SgCOORDUNIT *cp0, SgCOORDUNIT *cp1)
{
    MIKUPAN_PERF_SCOPE(PERF_SECT_LIGHT_SETUP);
    ++MikuPan_SgLightEpoch;
    int i;
    sceVu0FMATRIX tmp = {0};
    sceVu0FMATRIX tmp2;
    sceVu0FVECTOR tmpv = {0};
    sceVu0FVECTOR tmpv2;
    sceVu0FVECTOR scale = {0};

    if (cp1 == NULL)
    {
        for (i = 0; i < 3; i++)
        {
            tmpv[0] = cp0->lwmtx[0][i];
            tmpv[1] = cp0->lwmtx[1][i];
            tmpv[2] = cp0->lwmtx[2][i];

            scale[i] = SgRSqrtf(tmpv[0] * tmpv[0] + tmpv[1] * tmpv[1]
                                + tmpv[2] * tmpv[2]);

            _NormalizeVector(tmpv, tmpv);

            tmp[0][i] = tmpv[0];
            tmp[1][i] = tmpv[1];
            tmp[2][i] = tmpv[2];
        }

        Vu0CopyMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x150], cp0->lwmtx);
        Vu0CopyMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x110], tmp);

        _MulRotMatrix(SgLightCoordp->Parallel_DLight, DLightMtx, tmp);
        _MulRotMatrix(SgLightCoordp->Parallel_SLight, SLightMtx, tmp);

        SetPointGroup();
        sceVu0UnitMatrix(tmp);

        for (i = 0; i < 3; i++)
        {
            tmp[i][0] = cp0->lwmtx[0][i] * scale[i];
            tmp[i][1] = cp0->lwmtx[1][i] * scale[i];
            tmp[i][2] = cp0->lwmtx[2][i] * scale[i];
        }

        SetSpotGroup(tmp);
    }
    else
    {
        for (i = 0; i < SgSpotNum; i++)
        {
            SgSpotLight[i].SEnable = 0;
        }

        for (i = 0; i < SgPointNum; i++)
        {
            SgPointLight[i].SEnable = 0;
        }

        sceVu0UnitMatrix(tmp);
        Vu0CopyMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x150], tmp);
        Vu0CopyMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x110], tmp);
        Vu0CopyMatrix(SgLightCoordp->Parallel_DLight, DLightMtx);
        Vu0CopyMatrix(SgLightCoordp->Parallel_SLight, SLightMtx);
        SetPointGroup();
        SetSpotGroup(NULL);
    }

    *((int *) &SCRATCHPAD[0x64]) = SgSpotGroupNum;
    *((int *) &SCRATCHPAD[0x68]) = SgPointGroupNum;
}

// The native material upload reads the selected groups and spot intensities.
// The positions, parallel rotations and scratch matrices belong to CPU
// prerendering, which continues to call SetLightData.
void SetDrawLightData(SgCOORDUNIT *cp)
{
#ifdef __vita__
    (void)cp;
    static int last_point_group_num = -1;
    static int last_spot_group_num = -1;
    static unsigned int last_epoch;
    // SelectLight updates SEnable, not lnum. Match the first three
    // enabled sources in group order, including a shrinking tail. Setters,
    // camera changes and prerender scratch writes invalidate the epoch.
    const auto selected = [](const SgLIGHT *lights, int count, const int *ids) {
        int slot = 0;
        for (int i = 0; i < count; ++i)
        {
            if (lights[i].Enable || lights[i].SEnable)
                continue;
            if (ids[slot++] != i)
                return false;
            if (slot == 3)
                return true;
        }
        return ids[slot] == -1;
    };
    if (SgLightCoordp == &g_vita_draw_light_coord &&
        last_epoch == MikuPan_SgLightEpoch &&
        last_point_group_num == SgPointGroupNum && last_spot_group_num == SgSpotGroupNum &&
        selected(SgPointLight, SgPointNum, SgPointGroup[0].lnum) &&
        selected(SgSpotLight, SgSpotNum, SgSpotGroup[0].lnum))
    {
        *((int *) &SCRATCHPAD[0x64]) = SgSpotGroupNum;
        *((int *) &SCRATCHPAD[0x68]) = SgPointGroupNum;
        return;
    }
    SgVULightCoord *previous_coordp = SgLightCoordp;
    const int previous_point_group_num = last_point_group_num;
    const int previous_spot_group_num = last_spot_group_num;
    int previous_point_lnum[3];
    int previous_spot_lnum[3];
    sceVu0FVECTOR previous_spot_intens = {0.0f, 0.0f, 0.0f, 0.0f};
    sceVu0FVECTOR previous_spot_intens_b = {0.0f, 0.0f, 0.0f, 0.0f};

    memcpy(previous_point_lnum, SgPointGroup[0].lnum,
           sizeof(previous_point_lnum));
    memcpy(previous_spot_lnum, SgSpotGroup[0].lnum,
           sizeof(previous_spot_lnum));
    if (previous_coordp != NULL)
    {
        memcpy(previous_spot_intens, previous_coordp->Spot_intens,
               sizeof(previous_spot_intens));
        memcpy(previous_spot_intens_b, previous_coordp->Spot_intens_b,
               sizeof(previous_spot_intens_b));
    }

    SetPointGroupDraw();
    SetSpotGroupDraw();

    const bool light_outputs_changed =
        previous_coordp != SgLightCoordp || previous_coordp == NULL
        || SgLightCoordp == NULL
        || previous_point_group_num != SgPointGroupNum
        || previous_spot_group_num != SgSpotGroupNum
        || memcmp(previous_point_lnum, SgPointGroup[0].lnum,
                  sizeof(previous_point_lnum)) != 0
        || memcmp(previous_spot_lnum, SgSpotGroup[0].lnum,
                  sizeof(previous_spot_lnum)) != 0
        || memcmp(previous_spot_intens, SgLightCoordp->Spot_intens,
                  sizeof(previous_spot_intens)) != 0
        || memcmp(previous_spot_intens_b, SgLightCoordp->Spot_intens_b,
                  sizeof(previous_spot_intens_b)) != 0;
    if (light_outputs_changed)
    {
        ++MikuPan_SgLightEpoch;
    }
    last_point_group_num = SgPointGroupNum;
    last_spot_group_num = SgSpotGroupNum;
    last_epoch = MikuPan_SgLightEpoch;

    *((int *) &SCRATCHPAD[0x64]) = SgSpotGroupNum;
    *((int *) &SCRATCHPAD[0x68]) = SgPointGroupNum;
#else
    SetLightData(cp, NULL);
#endif
}

void SgSetInfiniteLights(sceVu0FVECTOR eye, SgLIGHT *lights, int num)
{
    // The packet and both colour matrices have exactly three rows.
    num = !lights || num < 0 ? 0 : num > 3 ? 3 : num;
    ++MikuPan_SgLightEpoch;
    SgInfiniteLight = lights;
    SgInfiniteNum = num;
    MikuPan_OnSgSetInfiniteLights(eye, lights, num);

    switch (num)
    {
        case 0:
            SgSetDefaultLight(eye, NULL, NULL, NULL);
            break;
        case 1:
            SgSetDefaultLight(eye, &lights[0], NULL, NULL);
            break;
        case 2:
            SgSetDefaultLight(eye, &lights[0], &lights[1], NULL);
            break;
        default:
            SgSetDefaultLight(eye, &lights[0], &lights[1], &lights[2]);
            break;
    }
}

void SgSetPointLights(SgLIGHT *lights, int num)
{
    int i;

    if (!lights || num < 0) num = 0;
    SgPointLight = lights;
    SgPointNum = num;

    for (i = 0; i < num; i++)
    {
        if (lights[i].Enable == 0)
        {
            lights[i].SEnable = 0;
        }
    }

    MikuPan_OnSgSetPointLights(lights, num);
}

void SgSetSpotLights(SgLIGHT *lights, int num)
{
    int i;

    if (!lights || num < 0) num = 0;
    SgSpotLight = lights;
    SgSpotNum = num;

    for (i = 0; i < num; i++)
    {
        if (lights[i].Enable == 0)
        {
            _NormalizeVector(lights[i].direction, lights[i].direction);

            if (!__builtin_isfinite(lights[i].intens))
                lights[i].intens = 1.0f;
            const float width = 1.0f - lights[i].intens;
            lights[i].intens_b = width > 1e-6f ? 1.0f / width : 0.0f;
            lights[i].btimes = lights[i].power;
            lights[i].SEnable = 0;
        }
    }

    MikuPan_OnSgSetSpotLights(lights, num);
}

void PushLight()
{
    sceVu0FVECTOR eye;

    if (stack_num < 3)
    {
        stack_light[stack_num * 3 + 0] = SgInfiniteLight;
        stack_light[stack_num * 3 + 1] = SgPointLight;
        stack_light[stack_num * 3 + 2] = SgSpotLight;

        Vu0MulVectorX(eye, ieye, -1.0f);
        Vu0CopyVector(stack_eye[stack_num], eye);

        stack_light_num[stack_num * 3 + 0] = SgInfiniteNum;
        stack_light_num[stack_num * 3 + 1] = SgPointNum;
        stack_light_num[stack_num * 3 + 2] = SgSpotNum;

        stack_num++;
    }
}

void PopLight()
{
    sceVu0FVECTOR eye;

    if (stack_num != 0)
    {
        stack_num--;

        SgInfiniteLight = stack_light[stack_num * 3 + 0];
        SgPointLight = stack_light[stack_num * 3 + 1];
        SgSpotLight = stack_light[stack_num * 3 + 2];

        Vu0CopyVector(eye, stack_eye[stack_num]);

        SgInfiniteNum = stack_light_num[stack_num * 3 + 0];
        ++MikuPan_SgLightEpoch;
        SgPointNum = stack_light_num[stack_num * 3 + 1];
        SgSpotNum = stack_light_num[stack_num * 3 + 2];

        SgSetInfiniteLights(eye, SgInfiniteLight, SgInfiniteNum);
        SgSetPointLights(SgPointLight, SgPointNum);
        SgSetSpotLights(SgSpotLight, SgSpotNum);
    }
}

void ClearLightStack()
{
    stack_num = 0;
}

// The NEON range check defers coincident vertices to the scalar path.
// There is no incident direction at the light itself. An infinite
// reciprocal would turn 0 * infinity into a saturated point or a NaN cone.
static inline float LightInverseDistanceSquared(float d2)
{
    return d2 == 0.0f ? 0.0f : 1.0f / d2;
}

template<bool load_colors>
static void _CalcPointA(sceVu0FMATRIX grc, float *grm, float *len)
{
    sceVu0FVECTOR* wk0 = __work_matrix_0; // in [vf4:vf6]
    sceVu0FVECTOR* grm1 = (sceVu0FVECTOR*)grm; // in [vf4:vf6]
    float *lPos = __work_vf12; // in vf12
    float *lDir = __work_vf13; // in vf13
    sceVu0FVECTOR vf14, vf15, vf16, vf17;
    sceVu0FVECTOR vf23, vf24, vf25, vf26;

    vf14[0] = grc[0][0] - lPos[0];
    vf14[1] = grc[0][1] - lPos[1];
    vf14[2] = grc[0][2] - lPos[2];

    vf15[0] = grc[1][0] - lPos[0];
    vf15[1] = grc[1][1] - lPos[1];
    vf15[2] = grc[1][2] - lPos[2];

    vf16[0] = grc[2][0] - lPos[0];
    vf16[1] = grc[2][1] - lPos[1];
    vf16[2] = grc[2][2] - lPos[2];

    vf26[0] = (wk0[0][0] * lDir[0]) + (wk0[1][0] * lDir[1]) + (wk0[2][0] * lDir[2]);
    vf26[1] = (wk0[0][1] * lDir[0]) + (wk0[1][1] * lDir[1]) + (wk0[2][1] * lDir[2]);
    vf26[2] = (wk0[0][2] * lDir[0]) + (wk0[1][2] * lDir[1]) + (wk0[2][2] * lDir[2]);

    // These 2 actually use vf01, but it's set to [1, 1, 1, -1]
    // in SgPreRender, by calling Set12Register
    vf23[0] = POW2(vf14[0]) + POW2(vf14[1]) + POW2(vf14[2]);
    vf23[1] = POW2(vf15[0]) + POW2(vf15[1]) + POW2(vf15[2]);
    vf23[2] = POW2(vf16[0]) + POW2(vf16[1]) + POW2(vf16[2]);

    vf17[0] = (vf26[0] * vf14[0]) + (vf26[1] * vf14[1]) + (vf26[2] * vf14[2]);
    vf17[1] = (vf26[0] * vf15[0]) + (vf26[1] * vf15[1]) + (vf26[2] * vf15[2]);
    vf17[2] = (vf26[0] * vf16[0]) + (vf26[1] * vf16[1]) + (vf26[2] * vf16[2]);

    __work_vf17[0] = MAX(vf17[0] * grm1[0][0], 0.0f);
    __work_vf17[1] = MAX(vf17[1] * grm1[0][1], 0.0f);
    __work_vf17[2] = MAX(vf17[2] * grm1[0][2], 0.0f);

    if (load_colors)
    {
        memcpy(__work_matrix_3, &grm1[1][0], sizeof(LMATRIX));
        memcpy(__work_matrix_2, &grm1[4][0], sizeof(LMATRIX));
    }

    len[0] = LightInverseDistanceSquared(vf23[0]);
    len[1] = LightInverseDistanceSquared(vf23[1]);
    len[2] = LightInverseDistanceSquared(vf23[2]);
    // len[3] = vf27[3]; // undefined, vf27[3] is not set here ever
}

template<bool gray>
static void _CalcPointB(sceVu0FVECTOR len)
{
    const auto *wk0 = gray ? SgLightPointp->Point_DColor : __work_matrix_3;
    const auto *wk1 = gray ? SgLightPointp->Point_SColor : __work_matrix_2;
    float *wk18 = __work_vf18; // in vf18
    float x0, y0, z0, x1, y1, z1;

    x0 = MIN(len[0] * __work_vf17[0], 1.0f);
    y0 = MIN(len[1] * __work_vf17[1], 1.0f);
    z0 = MIN(len[2] * __work_vf17[2], 1.0f);

    // Original VU0 _CalcPointB (before 41f63236): vmul.xyz squares
    // all three lanes, then vmaddax/y/z use vf25.x/y/z respectively.
    x1 = POW2(x0);
    y1 = POW2(y0);
    z1 = POW2(z0);
    x1 *= x1;
    y1 *= y1;
    z1 *= z1;
    x1 *= x1;
    y1 *= y1;
    z1 *= z1;

    wk18[0] = (wk0[0][0] * x0) + (wk0[1][0] * y0) + (wk0[2][0] * z0) + (wk1[0][0] * x1) + (wk1[1][0] * y1) + (wk1[2][0] * z1) + wk18[0];
    if (gray)
        return;
    wk18[1] = (wk0[0][1] * x0) + (wk0[1][1] * y0) + (wk0[2][1] * z0) + (wk1[0][1] * x1) + (wk1[1][1] * y1) + (wk1[2][1] * z1) + wk18[1];
    wk18[2] = (wk0[0][2] * x0) + (wk0[1][2] * y0) + (wk0[2][2] * z0) + (wk1[0][2] * x1) + (wk1[1][2] * y1) + (wk1[2][2] * z1) + wk18[2];
}

template<bool gray>
static void CalcPointLightVertex()
{
    sceVu0FVECTOR len = {0};
    static float max_len = 0.0f;

    if (SgPointGroupNum > 0)
    {
        _CalcPointA<!gray>(SgLightCoordp->Point_pos, SgLightPointp->Point_btimes, len);

        if (len[0] < SgLightCoordp->Point_pos[0][3])
        {
            len[0] = 0.0f;
        }

        if (len[1] < SgLightCoordp->Point_pos[1][3])
        {
            len[1] = 0.0f;
        }

        if (len[2] < SgLightCoordp->Point_pos[2][3])
        {
            len[2] = 0.0f;
        }

        _CalcPointB<gray>(len);
    }
}

void CalcPointLight()
{
    CalcPointLightVertex<false>();
}

// SetSpotGroup can repeat slot 0's position in slot 2. When all three
// positions match, slots 1 and 2 can also share their shading weights
// if their directions, intensities and power factors match bit for bit.
enum class SpotReuse { None, PositionOnly, PositionAndWeights };

template<bool gray = false, SpotReuse reuse = SpotReuse::None>
inline static void asm_CalcSpotLight(LMATRIX cdata, sceVu0FMATRIX mdata)
{
    sceVu0FVECTOR *wk0 = __work_matrix_0; // in [vf4:vf6]
    float *lPos = __work_vf12; // in vf12
    float *lDir = __work_vf13; // in vf13
    float *wk18 = __work_vf18; // in vf18
    sceVu0FVECTOR vf14, vf15, vf16, vf17;
    sceVu0FVECTOR vf23, vf24, vf25, vf26;
    LMATRIX dLgtMtx;

    vf14[0] = cdata[0][0] - lPos[0];
    vf14[1] = cdata[0][1] - lPos[1];
    vf14[2] = cdata[0][2] - lPos[2];

    // Select identical inputs so the compiler can share reciprocal distances
    // and weights. Keep the six color products and their addition order.
    constexpr bool sharedWeights = reuse == SpotReuse::PositionAndWeights;
    constexpr int pos1 = sharedWeights ? 0 : 1;
    constexpr int pos2 = reuse == SpotReuse::None ? 2 : 0;
    constexpr int params2 = sharedWeights ? 1 : 2;
    vf15[0] = cdata[pos1][0] - lPos[0];
    vf15[1] = cdata[pos1][1] - lPos[1];
    vf15[2] = cdata[pos1][2] - lPos[2];

    vf16[0] = cdata[pos2][0] - lPos[0];
    vf16[1] = cdata[pos2][1] - lPos[1];
    vf16[2] = cdata[pos2][2] - lPos[2];

    vf26[0] = (wk0[0][0] * lDir[0]) + (wk0[1][0] * lDir[1]) + (wk0[2][0] * lDir[2]);
    vf26[1] = (wk0[0][1] * lDir[0]) + (wk0[1][1] * lDir[1]) + (wk0[2][1] * lDir[2]);
    vf26[2] = (wk0[0][2] * lDir[0]) + (wk0[1][2] * lDir[1]) + (wk0[2][2] * lDir[2]);

    dLgtMtx[0][0] = cdata[5][0] * vf14[0];
    dLgtMtx[0][1] = cdata[5][1] * vf14[1];
    dLgtMtx[0][2] = cdata[5][2] * vf14[2];

    dLgtMtx[1][0] = cdata[6][0] * vf15[0];
    dLgtMtx[1][1] = cdata[6][1] * vf15[1];
    dLgtMtx[1][2] = cdata[6][2] * vf15[2];

    dLgtMtx[2][0] = cdata[5 + params2][0] * vf16[0];
    dLgtMtx[2][1] = cdata[5 + params2][1] * vf16[1];
    dLgtMtx[2][2] = cdata[5 + params2][2] * vf16[2];

    vf23[0] = LightInverseDistanceSquared(POW2(vf14[0]) + POW2(vf14[1]) + POW2(vf14[2]));
    vf23[1] = LightInverseDistanceSquared(POW2(vf15[0]) + POW2(vf15[1]) + POW2(vf15[2]));
    vf23[2] = LightInverseDistanceSquared(POW2(vf16[0]) + POW2(vf16[1]) + POW2(vf16[2]));

    vf17[0] = MAX(dLgtMtx[0][0] + dLgtMtx[0][1] + dLgtMtx[0][2], 0.0f);
    vf17[1] = MAX(dLgtMtx[1][0] + dLgtMtx[1][1] + dLgtMtx[1][2], 0.0f);
    vf17[2] = MAX(dLgtMtx[2][0] + dLgtMtx[2][1] + dLgtMtx[2][2], 0.0f);

    vf17[0] = MAX((POW2(vf17[0]) * vf23[0]) - cdata[3][0], 0.0f) * cdata[4][0];
    vf17[1] = MAX((POW2(vf17[1]) * vf23[1]) - cdata[3][1], 0.0f) * cdata[4][1];
    vf17[2] = MAX((POW2(vf17[2]) * vf23[2]) - cdata[3][params2], 0.0f) * cdata[4][params2];

    vf24[0] = MAX((vf26[0] * vf14[0]) + (vf26[1] * vf14[1]) + (vf26[2] * vf14[2]), 0.0f);
    vf24[1] = MAX((vf26[0] * vf15[0]) + (vf26[1] * vf15[1]) + (vf26[2] * vf15[2]), 0.0f);
    vf24[2] = MAX((vf26[0] * vf16[0]) + (vf26[1] * vf16[1]) + (vf26[2] * vf16[2]), 0.0f);

    vf24[0] = MIN(vf24[0] * vf23[0] * mdata[0][0], 1.0f);
    vf24[1] = MIN(vf24[1] * vf23[1] * mdata[0][1], 1.0f);
    vf24[2] = MIN(vf24[2] * vf23[2] * mdata[0][params2], 1.0f);

    // POW8
    vf25[0] = POW2(vf24[0]);
    vf25[1] = POW2(vf24[1]);
    vf25[2] = POW2(vf24[2]);
    vf25[0] *= vf25[0];
    vf25[1] *= vf25[1];
    vf25[2] *= vf25[2];
    vf25[0] *= vf25[0];
    vf25[1] *= vf25[1];
    vf25[2] *= vf25[2];

    vf24[0] *= vf17[0];
    vf24[1] *= vf17[1];
    vf24[2] *= vf17[2];
    vf25[0] *= vf17[0];
    vf25[1] *= vf17[1];
    vf25[2] *= vf17[2];

    wk18[0] += (mdata[1][0] * vf24[0]) + (mdata[2][0] * vf24[1]) + (mdata[3][0] * vf24[2]) + (mdata[4][0] * vf25[0]) + (mdata[5][0] * vf25[1]) + (mdata[6][0] * vf25[2]);
    if (gray)
        return;
    wk18[1] += (mdata[1][1] * vf24[0]) + (mdata[2][1] * vf24[1]) + (mdata[3][1] * vf24[2]) + (mdata[4][1] * vf25[0]) + (mdata[5][1] * vf25[1]) + (mdata[6][1] * vf25[2]);
    wk18[2] += (mdata[1][2] * vf24[0]) + (mdata[2][2] * vf24[1]) + (mdata[3][2] * vf24[2]) + (mdata[4][2] * vf25[0]) + (mdata[5][2] * vf25[1]) + (mdata[6][2] * vf25[2]);
}

void CalcSpotLight()
{
    if (SgSpotGroupNum > 0)
    {
        asm_CalcSpotLight(SgLightCoordp->Spot_pos, &SgLightSpotp->Spot_btimes);
    }
}

static void SgReadLightsParse(void *sgd_top, void *light_top, float *Ambient,
                  SgLIGHT *Ilight, int imax, SgLIGHT *Plight, int pmax,
                  SgLIGHT *Slight, int smax)
{
    int num;
    int i;
    u_int *prim;
    u_int *pk;
    sceVu0FVECTOR *pvec;
    sceVu0FVECTOR interest;
    sceVu0FVECTOR tmpvec;
    SgCOORDUNIT *cp;
    float scale;
    float cc;

    if (sgd_top == NULL && light_top == NULL)
    {
        return;
    }

    cp = NULL;

    if (sgd_top != NULL)
    {
        //cp = ((HeaderSection *)sgd_top)->coordp;
        cp = GetCoordP((HeaderSection *)sgd_top);
    }

    if (cp != NULL)
    {
        scale =
            SgSqrtf(Vu0DotProduct(cp->lwmtx[0], cp->lwmtx[0]));
        scale +=
            SgSqrtf(Vu0DotProduct(cp->lwmtx[1], cp->lwmtx[1]));
        scale +=
            SgSqrtf(Vu0DotProduct(cp->lwmtx[2], cp->lwmtx[2]));
        scale /= 3.0f;
    }
    else
    {
        scale = 1.0f;
    }

    // Some rooms embed lights in the model instead of providing a light pack.
    pk = static_cast<HeaderSection *>(light_top ? light_top : sgd_top)->primitives;

    if (Ilight != NULL)
    {
        Ilight->num = 0;
    }

    if (Plight != NULL)
    {
        Plight->num = 0;
    }

    if (Slight != NULL)
    {
        Slight->num = 0;
    }

    Vu0ZeroVector(Ambient);

    //prim = (u_int *)*pk;
    prim = (u_int *) MikuPan_GetHostPointer((int) *pk);

    while (prim != NULL)
    {
        if (prim[1] == 11)
        {
            num = prim[3];

            switch (prim[2])
            {
                case 0:
                    if (imax < num)
                    {
                        num = imax;
                    }

                    pvec = (sceVu0FVECTOR *) &prim[4];

                    if (Ilight != NULL)
                    {
                        Ilight->num = num;

                        for (i = 0; i < num; i++)
                        {
                            Vu0CopyVector(Ilight[i].diffuse, pvec[0]);
                            Vu0CopyVector(Ilight[i].specular, pvec[0]);

                            Ilight[i].ambient[0] = 0.0f;
                            Ilight[i].ambient[1] = 0.0f;
                            Ilight[i].ambient[2] = 0.0f;
                            Ilight[i].ambient[3] = 0.0f;

                            Vu0CopyVector(Ilight[i].direction, pvec[1]);

                            Ilight[i].Enable = 0;

                            pvec += 2;
                        }
                    }
                    break;
                case 1:
                    if (pmax < num)
                    {
                        num = pmax;
                    }

                    pvec = (sceVu0FVECTOR *) &prim[4];

                    if (Plight != NULL)
                    {
                        Plight->num = num;

                        for (i = 0; i < num; i++)
                        {
                            Vu0CopyVector(Plight[i].diffuse, pvec[0]);
                            Vu0CopyVector(Plight[i].specular, pvec[0]);

                            Plight[i].intens = pvec[0][3] * scale;
                            Plight[i].ambient[0] = 0.0f;
                            Plight[i].ambient[1] = 0.0f;
                            Plight[i].ambient[2] = 0.0f;
                            Plight[i].ambient[3] = 0.0f;

                            if (cp != NULL)
                            {
                                sceVu0ApplyMatrix(Plight[i].pos, cp->lwmtx,
                                                  pvec[1]);
                            }
                            else
                            {
                                Vu0CopyVector(Plight[i].pos, pvec[1]);
                            }

                            Plight[i].power = _TransPPower(scale);
                            Plight[i].ambient[0] = scale;
                            Plight[i].Enable = 0;

                            pvec += 2;
                        }
                    }
                    break;
                case 2:
                    if (smax < num)
                    {
                        num = smax;
                    }

                    pvec = (sceVu0FVECTOR *) &prim[4];

                    if (Slight != NULL)
                    {
                        Slight->num = num;

                        for (i = 0; i < num; i++)
                        {
                            Vu0CopyVector(Slight[i].diffuse, pvec[0]);
                            Vu0CopyVector(Slight[i].specular, pvec[0]);

                            Slight[i].ambient[0] = 0.0f;
                            Slight[i].ambient[1] = 0.0f;
                            Slight[i].ambient[2] = 0.0f;
                            Slight[i].ambient[3] = 0.0f;

                            if (cp != NULL)
                            {
                                Vu0CopyVector(tmpvec, pvec[1]);
                                tmpvec[3] = 1.0f;

                                sceVu0ApplyMatrix(Slight[i].pos, cp->lwmtx,
                                                  tmpvec);

                                Vu0CopyVector(tmpvec, pvec[2]);
                                tmpvec[3] = 1.0f;

                                sceVu0ApplyMatrix(interest, cp->lwmtx, tmpvec);
                                sceVu0SubVector(Slight[i].direction,
                                                Slight[i].pos, interest);
                            }
                            else
                            {
                                Vu0CopyVector(Slight[i].pos, pvec[1]);
                                Slight[i].pos[3] = 1.0f;

                                sceVu0SubVector(Slight[i].direction, pvec[1],
                                                pvec[2]);
                            }

                            cc = SgCosfd(pvec[1][3]);

                            Slight[i].intens = cc * cc;
                            Slight[i].power = _TransSPower(scale);
                            Slight[i].ambient[0] = scale;
                            Slight[i].ambient[1] = pvec[1][3];
                            Slight[i].Enable = 0;

                            pvec += 3;
                        }
                    }
                    break;
                case 3:
                    if (Ambient != NULL)
                    {
                        pvec = (sceVu0FVECTOR *) &prim[4];
                        Vu0CopyVector(Ambient, pvec[0]);
                    }
                    break;
            }
        }

        //prim = (u_int *)*prim;
        prim = GetNextProcUnitHeaderPtr(prim);
    }
}

// The light editor can rewrite a packet in place, and callers mutate the
// returned records. Compare the exact input bytes on every hit and keep the
// parsed records private. No address, frame or epoch proves immutability.
#define SGREADLIGHTS_CACHE_IMAX 3
#define SGREADLIGHTS_CACHE_PMAX 16
#define SGREADLIGHTS_CACHE_SMAX 16
#define SGREADLIGHTS_CACHE_ENTRIES 4

typedef struct {
    int valid;
    void *sgd_top;
    void *light_top;
    int imax;
    int pmax;
    int smax;
    int has_cp;
    sceVu0FMATRIX lwmtx;
    unsigned int age;
    sceVu0FVECTOR ambient;
    SgLIGHT ilight[SGREADLIGHTS_CACHE_IMAX];
    SgLIGHT plight[SGREADLIGHTS_CACHE_PMAX];
    SgLIGHT slight[SGREADLIGHTS_CACHE_SMAX];
    // One header pair per type, plus the vectors consumed by the parser.
    int words;
    u_int packet[8 + 4 + 8 * SGREADLIGHTS_CACHE_IMAX +
                 8 * SGREADLIGHTS_CACHE_PMAX + 12 * SGREADLIGHTS_CACHE_SMAX];
} SgReadLightsCacheEntry;

static SgReadLightsCacheEntry sg_read_lights_cache[SGREADLIGHTS_CACHE_ENTRIES];
static unsigned int sg_read_lights_age;

// Replace SgReadLightsContentHash with a collision-free comparison. Each
// (type, count) determines its payload length for these fixed clamps, so
// packet order, duplicates and removal are significant. Follow live links,
// never pointers into a previous model. An oversized chain is not cacheable.
static bool SgReadLightsUpdateSnapshot(SgReadLightsCacheEntry *entry, bool match)
{
    const auto *header = static_cast<HeaderSection *>(entry->light_top ?
                                                      entry->light_top : entry->sgd_top);
    auto *prim = (u_int *)MikuPan_GetHostPointer((int)header->primitives[0]);
    constexpr int capacity = sizeof(entry->packet) / sizeof(u_int);
    int used = 0;
    for (; prim; prim = GetNextProcUnitHeaderPtr(prim))
    {
        if (prim[1] != 11) continue;
        const int n = (int)prim[3];
        int words = 2;
        switch (prim[2])
        {
            case 0: if (n > 0) words += 8 * (n < entry->imax ? n : entry->imax); break;
            case 1: if (n > 0) words += 8 * (n < entry->pmax ? n : entry->pmax); break;
            case 2: if (n > 0) words += 12 * (n < entry->smax ? n : entry->smax); break;
            case 3: words += 4; break;
        }
        if (words > capacity - used)
        {
            entry->valid = 0;
            return false;
        }
        const size_t bytes = words * sizeof(u_int);
        if (!match || used + words > entry->words ||
            memcmp(entry->packet + used, prim + 2, bytes))
        {
            match = false;
            memcpy(entry->packet + used, prim + 2, bytes);
        }
        used += words;
    }
    const bool hit = match && used == entry->words;
    entry->words = used;
    entry->valid = 1;
    return hit;
}

static void SgReadLightsCopyLights(SgLIGHT *dst, const SgLIGHT *src)
{
    int num;

    if (dst == NULL)
    {
        return;
    }

    num = src[0].num;

    if (num > 0)
    {
        memcpy(dst, src, num * sizeof(SgLIGHT));
    }
    else
    {
        dst[0].num = num;
    }
}

static void SgReadLightsCopyOut(const SgReadLightsCacheEntry *entry, float *Ambient,
                                SgLIGHT *Ilight, SgLIGHT *Plight, SgLIGHT *Slight)
{
    if (Ambient != NULL)
    {
        memcpy(Ambient, entry->ambient, sizeof(sceVu0FVECTOR));
    }

    SgReadLightsCopyLights(Ilight, entry->ilight);
    SgReadLightsCopyLights(Plight, entry->plight);
    SgReadLightsCopyLights(Slight, entry->slight);
}

void SgReadLights(void *sgd_top, void *light_top, float *Ambient,
                  SgLIGHT *Ilight, int imax, SgLIGHT *Plight, int pmax,
                  SgLIGHT *Slight, int smax)
{
    SgReadLightsCacheEntry *entry = NULL;
    SgReadLightsCacheEntry *victim = sg_read_lights_cache;

    if (sgd_top == NULL && light_top == NULL)
    {
        return;
    }

    if (imax < 0 || imax > SGREADLIGHTS_CACHE_IMAX
        || pmax < 0 || pmax > SGREADLIGHTS_CACHE_PMAX
        || smax < 0 || smax > SGREADLIGHTS_CACHE_SMAX)
    {
        SgReadLightsParse(sgd_top, light_top, Ambient, Ilight, imax, Plight, pmax, Slight, smax);
        return;
    }

    SgCOORDUNIT *cp = sgd_top ? GetCoordP((HeaderSection *)sgd_top) : NULL;

    for (auto &candidate : sg_read_lights_cache)
    {
        if (candidate.valid && candidate.sgd_top == sgd_top && candidate.light_top == light_top &&
            candidate.imax == imax && candidate.pmax == pmax && candidate.smax == smax)
        {
            entry = &candidate;
            break;
        }
        if (!candidate.valid || (victim->valid && candidate.age < victim->age))
            victim = &candidate;
    }

    const bool same_key = entry != NULL;
    if (!entry)
    {
        entry = victim;
        entry->sgd_top = sgd_top;
        entry->light_top = light_top;
        entry->imax = imax;
        entry->pmax = pmax;
        entry->smax = smax;
    }
    entry->age = ++sg_read_lights_age;
    if (!SgReadLightsUpdateSnapshot(entry, same_key) || entry->has_cp != (cp != NULL) ||
        (cp && memcmp(entry->lwmtx, cp->lwmtx, sizeof(sceVu0FMATRIX))))
    {
        entry->has_cp = cp != NULL;
        if (cp)
            memcpy(entry->lwmtx, cp->lwmtx, sizeof(sceVu0FMATRIX));
        SgReadLightsParse(sgd_top, light_top, entry->ambient,
                          entry->ilight, imax, entry->plight, pmax, entry->slight, smax);
    }
    SgReadLightsCopyOut(entry, Ambient, Ilight, Plight, Slight);
}

u_int *GetNextUnpackAddr(u_int *prim)
{
    while (1)
    {
        if ((*prim & 0x60000000) == 0x60000000)
        {
            return prim;
        }

        prim++;
    }
}

inline static void Vu0RowMajorMatrixMultiply(sceVu0FVECTOR normal,
                                            sceVu0FVECTOR vertex)
{
    sceVu0FVECTOR *wk0 = __work_matrix_1; // in [vf7:vf10]

    memcpy(__work_vf13, normal, sizeof(sceVu0FVECTOR));

    __work_vf12[0] = (wk0[0][0] * vertex[0]) + (wk0[1][0] * vertex[1]) + (wk0[2][0] * vertex[2]) + (wk0[3][0] * vertex[3]);
    __work_vf12[1] = (wk0[0][1] * vertex[0]) + (wk0[1][1] * vertex[1]) + (wk0[2][1] * vertex[2]) + (wk0[3][1] * vertex[3]);
    __work_vf12[2] = (wk0[0][2] * vertex[0]) + (wk0[1][2] * vertex[1]) + (wk0[2][2] * vertex[2]) + (wk0[3][2] * vertex[3]);
    __work_vf12[3] = (wk0[0][3] * vertex[0]) + (wk0[1][3] * vertex[1]) + (wk0[2][3] * vertex[2]) + (wk0[3][3] * vertex[3]);
}


inline static void Vu0LoadVectorRegisterVF18(sceVu0FVECTOR first)
{
    memcpy(__work_vf18, first, sizeof(sceVu0FVECTOR));
}

inline static void Vu0ClampColors(sceVu0FVECTOR pcol)
{
    pcol[0] = __work_vf18[0] = MIN(__work_vf18[0], __work_vf19[3]);
    pcol[1] = __work_vf18[1] = MIN(__work_vf18[1], __work_vf19[3]);
    pcol[2] = __work_vf18[2] = MIN(__work_vf18[2], __work_vf19[3]);
    pcol[3] = __work_vf18[3] = MIN(__work_vf18[3], __work_vf19[3]);
    pcol[0] /= 255.0f;
    pcol[1] /= 255.0f;
    pcol[2] /= 255.0f;
}

void SetPreRenderTYPE0(int gloops, u_int *prim)
{
#ifdef __vita__
    SgFlushLightPool();
#endif
    int i;
    int j;
    int loops;
    float *vp;
    sceVu0FVECTOR normal;
    sceVu0FVECTOR vertex;
    sceVu0FVECTOR first;
    sceVu0FVECTOR pcol = {0.0f, 0.0f, 0.0f, 0.0f};

    first[0] = 0.0f;
    first[1] = 0.0f;
    first[2] = 0.0f;
    first[3] = 0.0f;
    normal[3] = 1.0f;
    vertex[3] = 1.0f;

    vp = (float *) &vuvnprim[14];

    i = ((short *) prim)[11];

    if (i == 0)
    {
        return;
    }

    prim = &prim[i];

    for (j = 0; j < gloops; j++)
    {
        prim = GetNextUnpackAddr(prim);

        loops = ((u_char *) prim)[2];

        prim = &prim[1];

        for (i = 0; i < loops; i++)
        {
            if (prim[0] != 1)
            {
                vertex[0] = vp[0];
                vertex[1] = vp[1];
                vertex[2] = vp[2];

                normal[0] = vp[3];
                normal[1] = vp[4];
                normal[2] = vp[5];

                Vu0RowMajorMatrixMultiply(normal, vertex);

                if (!reset_preset_colors)
                {
                    memcpy(first, prim, 3 * sizeof(float));
                    MikuPan_ApplyBlackWhiteToBaseVertexColor(first);
                }

                Vu0LoadVectorRegisterVF18(first);

                CalcPointLight();
                CalcSpotLight();

                Vu0ClampColors(pcol);

                ((float *) prim)[0] = pcol[0];
                ((float *) prim)[1] = pcol[1];
                ((float *) prim)[2] = pcol[2];
            }

            vp += 6;
            prim = &prim[3];
        }
    }
}

void SetPreRenderTYPE2(int gloops, u_int *prim)
{
#ifdef __vita__
    SgFlushLightPool();
#endif
    int i;
    int j;
    int loops;
    float *vp;
    sceVu0FVECTOR normal;
    sceVu0FVECTOR vertex;
    sceVu0FVECTOR first;
    sceVu0FVECTOR pcol;

    first[0] = 0.0f;
    first[1] = 0.0f;
    first[2] = 0.0f;
    first[3] = 0.0f;
    normal[3] = 1.0f;
    vertex[3] = 1.0f;

    vp = (float *) &vuvnprim[14];

    i = ((short *) prim)[11];

    if (i == 0)
    {
        return;
    }

    prim = &prim[i];

    for (j = 0; j < gloops; j++)
    {
        prim = GetNextUnpackAddr(prim);

        loops = ((u_char *) prim)[2];

        prim = &prim[1];

        for (i = 0; i < loops; i++)
        {
            if (prim[0] != 1)
            {
                vertex[0] = vp[0];
                vertex[1] = vp[1];
                vertex[2] = vp[2];

                normal[0] = vp[3];
                normal[1] = vp[4];
                normal[2] = vp[5];

                Vu0RowMajorMatrixMultiply(normal, vertex);

                if (!reset_preset_colors)
                {
                    memcpy(first, prim, 3 * sizeof(float));
                    MikuPan_ApplyBlackWhiteToBaseVertexColor(first);
                }

                Vu0LoadVectorRegisterVF18(first);

                CalcPointLight();
                CalcSpotLight();

                Vu0ClampColors(pcol);

                if (dbg_flg != 0)
                {
                    info_log("%f %f %f", pcol[0], pcol[1], pcol[2]);
                }

                ((float *) prim)[0] = pcol[0];
                ((float *) prim)[1] = pcol[1];
                ((float *) prim)[2] = pcol[2];

                if ((prim[0] & 0xffff) == 1)
                {
                    prim[0] = prim[0] + 1;
                }
            }

            vp += 6;
            prim = &prim[3];
        }
    }
}

void SetPreRenderTYPE2F(int gloops, u_int *prim)
{
#ifdef __vita__
    SgFlushLightPool();
#endif
    int i;
    int j;
    int loops;
    float *vp;
    float *np;
    sceVu0FVECTOR normal;
    sceVu0FVECTOR vertex;
    sceVu0FVECTOR first;
    sceVu0FVECTOR pcol;

    first[0] = 0.0f;
    first[1] = 0.0f;
    first[2] = 0.0f;
    first[3] = 0.0f;
    vertex[3] = 1.0f;
    normal[3] = 1.0f;

    np = (float *) &vuvnprim[14];

    vp = (float *) ((int64_t) np + ((short *) vuvnprim)[5] * 12);

    i = ((short *) prim)[11];

    if (i == 0)
    {
        return;
    }

    prim = &prim[i];

    for (j = 0; j < gloops; j++)
    {
        prim = GetNextUnpackAddr(prim);

        loops = ((u_char *) prim)[2];

        prim = &prim[1];

        normal[0] = np[0];
        normal[1] = np[1];
        normal[2] = np[2];

        np += 3;

        for (i = 0; i < loops; i++)
        {
            if (prim[0] != 1)
            {
                vertex[0] = vp[0];
                vertex[1] = vp[1];
                vertex[2] = vp[2];

                Vu0RowMajorMatrixMultiply(normal, vertex);

                if (!reset_preset_colors)
                {
                    memcpy(first, prim, 3 * sizeof(float));
                    MikuPan_ApplyBlackWhiteToBaseVertexColor(first);
                }

                Vu0LoadVectorRegisterVF18(first);

                CalcPointLight();
                CalcSpotLight();

                Vu0ClampColors(pcol);

                if (dbg_flg != 0)
                {
                    info_log("%f %f %f", pcol[0], pcol[1], pcol[2]);
                }

                ((float *) prim)[0] = pcol[0];
                ((float *) prim)[1] = pcol[1];
                ((float *) prim)[2] = pcol[2];

                if ((prim[0] & 0xffff) == 1)
                {
                    prim[0] = prim[0] + 1;
                }
            }

            prim = &prim[3];
            vp += 3;
        }
    }
}

#ifdef __vita__
/// Close the deferred batch and run the original calculation for any mesh
/// whose shading range checks failed on a worker. Defined after
/// SetPreRenderMeshData.
void SgFlushLightPool(void);

inline static bool PreRenderSameXYZ(const float *a, const float *b)
{
    u_int x[3], y[3];
    memcpy(x, a, sizeof(x));
    memcpy(y, b, sizeof(y));
    return x[0] == y[0] && x[1] == y[1] && x[2] == y[2];
}

inline static bool PreRenderSameLastTwo(const float *v)
{
    u_int bits[2];
    memcpy(bits, v + 1, sizeof(bits));
    return bits[0] == bits[1];
}

static SpotReuse PreRenderSpotReuse()
{
    // Bitwise checks distinguish signed zeros and NaN payloads.
    const auto *pos = SgLightCoordp->Spot_pos;
    if (!PreRenderSameXYZ(pos[0], pos[2]))
        return SpotReuse::None;

    const auto *dir = SgLightCoordp->Spot_WDLightMtx;
    if (PreRenderSameXYZ(pos[0], pos[1]) &&
        PreRenderSameXYZ(dir[1], dir[2]) &&
        PreRenderSameLastTwo(SgLightCoordp->Spot_intens) &&
        PreRenderSameLastTwo(SgLightCoordp->Spot_intens_b) &&
        PreRenderSameLastTwo(SgLightSpotp->Spot_btimes))
        return SpotReuse::PositionAndWeights;
    return SpotReuse::PositionOnly;
}

static bool PreRenderGrayRows(const LMATRIX colors)
{
    // Match both adjacent pairs bit for bit, including the sign of zero.
    for (int i = 0; i < 3; ++i)
    {
        u_int bits[3];
        memcpy(bits, colors[i], sizeof(bits));
        if (bits[0] != bits[1] || bits[0] != bits[2])
            return false;
    }
    return true;
}

// SetSpotGroup stores unused projectors at slot zero's position. Require
// the full inactive values as real projectors can have the same origin.
static bool PreRenderUnusedSpot(int j)
{
    const auto &coord = *SgLightCoordp;
    const auto &spot = *SgLightSpotp;
    const float zero[3] = {};
    const float params[3] = {100.0f, 1.0f, 1.0f};
    const float actual[3] = {coord.Spot_intens[j], coord.Spot_intens_b[j], spot.Spot_btimes[j]};
    return PreRenderSameXYZ(coord.Spot_pos[j], coord.Spot_pos[0]) &&
           PreRenderSameXYZ(coord.Spot_WDLightMtx[j], zero) &&
           PreRenderSameXYZ(spot.Spot_DColor[j], zero) &&
           PreRenderSameXYZ(spot.Spot_SColor[j], zero) &&
           PreRenderSameXYZ(actual, params);
}

// Gather one mesh before writing any colours. A failed range check must
// be able to fall back to the original VU calculation for the whole mesh.
namespace PreRenderBatch
{
using Vec = float32x4_t;
constexpr int kMaxVertices = 96;

struct alignas(16) Quad
{
    // Start as packed xyz triples, then transpose in place for the lights.
    float p[12], n[12];
};

// The points, directions and colours of the material that is in effect for
// one mesh. The scratchpad copies are rewritten by the next material, so a
// mesh that is queued for another core keeps its own bit copy.
// The field order mirrors SgVULightPoint/SgVULightSpot in the scratchpad.
// _CalcPointA<true>() treats rows 1..3 of the btimes vector as the point
// diffuse table and row 4 as the first row of the specular table, so btimes
// has to be followed by exactly three rows of DColor and then SColor for the
// copy to behave like the original memory.
struct alignas(16) LightState
{
    sceVu0FVECTOR Point_pos[3];     // LMATRIX
    sceVu0FVECTOR Spot_pos[3];      // LMATRIX
    sceVu0FVECTOR Spot_dir[3];      // LMATRIX (Spot_WDLightMtx)
    sceVu0FVECTOR Spot_intens;
    sceVu0FVECTOR Spot_intens_b;
    sceVu0FVECTOR Point_btimes;
    sceVu0FVECTOR Point_DColor[3];  // LMATRIX
    sceVu0FVECTOR Point_SColor[3];  // LMATRIX
    sceVu0FVECTOR Spot_btimes;
    sceVu0FVECTOR Spot_DColor[3];   // LMATRIX
    sceVu0FVECTOR Spot_SColor[3];   // LMATRIX
};

struct alignas(16) Batch
{
    Quad vertices[kMaxVertices / 4];
    u_int *destination[kMaxVertices];
    LightState light;
    float last[3][4];
    sceVu0FVECTOR lastPosition;
    sceVu0FVECTOR lastNormal;
    float wm0[3][4];
    float wm1[4][4];
    u_int *head;
    u_int *prim;
    u_int *vuvn;
    int count;
    int spots;
    int gloops;
    int type;
    int point_groups;
    int spot_groups;
    bool kick;
    bool gray;
    bool resetColors;
    bool failed;
};

// Per-worker temporaries. One instance is reused for every item that a
// worker handles, so the weight and colour tables stay out of the item
// array that the producer and the workers hand over.
struct alignas(16) Scratch
{
    Vec point[3][kMaxVertices / 4];
    Vec diffuse[3][kMaxVertices / 4];
    Vec shiny[3][kMaxVertices / 4];
};

static inline bool CompatibleMode()
{
#if defined(__arm__)
    u_int fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    return (fpscr & 0x03c00000U) == 0x03000000U;
#elif defined(__aarch64__)
    unsigned long long fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    return (fpcr & 0x03c00000U) == 0x03000000U;
#else
    return false;
#endif
}

static inline bool Any(uint32x4_t mask)
{
    const auto both = vorr_u32(vget_low_u32(mask), vget_high_u32(mask));
    return (vget_lane_u32(both, 0) | vget_lane_u32(both, 1)) != 0;
}

static inline Vec Positive(Vec x)
{
    // Input is finite. A signed zero contributes +0 to the cleared base.
    const auto u = vreinterpretq_s32_f32(x);
    return vreinterpretq_f32_s32(vmaxq_s32(u, vdupq_n_s32(0)));
}

static inline Vec Saturate(Vec x)
{
    return vreinterpretq_f32_u32(vminq_u32(vreinterpretq_u32_f32(x), vdupq_n_u32(0x3f800000U)));
}

static inline Vec EighthPower(Vec x)
{
    x = vmulq_f32(x, x);
    x = vmulq_f32(x, x);
    return vmulq_f32(x, x);
}

static inline Vec Dot(Vec x, Vec y, Vec z, const float *n)
{
    const auto xy = vaddq_f32(vmulq_f32(x, vld1q_f32(n)), vmulq_f32(y, vld1q_f32(n + 4)));
    return vaddq_f32(xy, vmulq_f32(z, vld1q_f32(n + 8)));
}

template<bool vertex>
static inline void Transform(float *xyz, const sceVu0FVECTOR *m)
{
    const auto v = vld3q_f32(xyz);
    for (int c = 0; c < 3; ++c)
    {
        auto a = vmulq_n_f32(v.val[0], m[0][c]);
        a = vaddq_f32(a, vmulq_n_f32(v.val[1], m[1][c]));
        a = vaddq_f32(a, vmulq_n_f32(v.val[2], m[2][c]));
        if (vertex) a = vaddq_f32(a, vdupq_n_f32(m[3][c]));
        vst1q_f32(xyz + c * 4, a);
    }
}

static inline bool ClaimDestination(u_int *p);

static bool Gather(Batch &batch, u_int *prim, int gloops, int type,
                   sceVu0FVECTOR lastPosition, sceVu0FVECTOR lastNormal)
{
    const bool flat = type == 0x32;
    if (flat && ((short *)vuvnprim)[5] != gloops) return false;
    const auto *np = (const float *)(vuvnprim + 14);
    const auto *vp = flat ? np + 3 * gloops : np;
    const int stride = flat ? 3 : 6;
    int n = 0;
    int visited = 0;
    u_int base = 0;
    for (int j = 0; j < gloops; ++j)
    {
        prim = GetNextUnpackAddr(prim);
        const int count = ((u_char *)prim)[2];
        ++prim;
        for (int i = 0; i < count; ++i, vp += stride, prim += 3)
        {
            // Even the marker is part of the worker's 12-byte store.
            // Count markers too so a batch cannot fill the alias table.
            if (++visited > kMaxVertices || !ClaimDestination(prim)) return false;
            if (prim[0] == 1) continue;
            if (!reset_preset_colors) base |= prim[0] | prim[1] | prim[2];
            Quad &q = batch.vertices[n / 4];
            const int k = (n % 4) * 3;
            memcpy(q.p + k, vp, 12);
            memcpy(q.n + k, flat ? np : vp + 3, 12);
            batch.destination[n++] = prim;
        }
        if (flat) np += 3;
    }
    // A second pass on dual-lit doors adds to the first room's colours.
    if (base || n < 8) return false;
    auto &tail = batch.vertices[(n - 1) / 4];
    int k = (n - 1) % 4;
    memcpy(lastNormal, tail.n + k * 3, 12);
    memcpy(lastPosition, tail.p + k * 3, 12);
    for (++k; k < 4; ++k)
    {
        memcpy(tail.n + k * 3, lastNormal, 12);
        memcpy(tail.p + k * 3, lastPosition, 12);
    }
    batch.count = n;
    for (int i = 0; i < (n + 3) / 4; ++i)
    {
        Transform<false>(batch.vertices[i].n, __work_matrix_0);
        Transform<true>(batch.vertices[i].p, __work_matrix_1);
    }
    return true;
}

// Keep one light in registers and shade four independent vertices at a time.
// Accumulate the distance checks before touching any emulated memory.
template<bool projector>
static __attribute__((noinline)) bool Weights(Batch &batch, Scratch &scratch, int slot)
{
    const auto &coord = batch.light;
    const auto *pos = projector ? coord.Spot_pos[slot] : coord.Point_pos[slot];
    const auto power = projector ? coord.Spot_btimes[slot] : coord.Point_btimes[slot];
    const auto cutoff = vreinterpretq_u32_f32(vdupq_n_f32(projector ? 0.0f : pos[3]));
    auto invalid = vdupq_n_u32(0);
    const int groups = (batch.count + 3) / 4;
    for (int i = 0; i < groups; ++i)
    {
        const auto &q = batch.vertices[i];
        const auto x = vsubq_f32(vdupq_n_f32(pos[0]), vld1q_f32(q.p));
        const auto y = vsubq_f32(vdupq_n_f32(pos[1]), vld1q_f32(q.p + 4));
        const auto z = vsubq_f32(vdupq_n_f32(pos[2]), vld1q_f32(q.p + 8));
        const auto xy = vaddq_f32(vmulq_f32(x, x), vmulq_f32(y, y));
        const auto d2 = vaddq_f32(xy, vmulq_f32(z, z));
        // Guard reciprocal input and result, including zero distance and
        // nonfinite coordinates. The accepted range is [2^-90, 2^90).
        const auto offset = vsubq_u32(vreinterpretq_u32_f32(d2), vdupq_n_u32(37U << 23));
        invalid = vorrq_u32(invalid, vcgeq_u32(offset, vdupq_n_u32(180U << 23)));
        const auto inv = PreRenderMath::Inverse(d2);
        const auto dot = Dot(x, y, z, q.n);
        const auto magnitude = vandq_u32(vreinterpretq_u32_f32(dot), vdupq_n_u32(0x7fffffffU));
        invalid = vorrq_u32(invalid, vcgeq_u32(magnitude, vdupq_n_u32(190U << 23)));
        if (projector)
        {
            const auto *dir = coord.Spot_dir[slot];
            const auto proj = Positive(vaddq_f32(vaddq_f32(vmulq_n_f32(x, dir[0]), vmulq_n_f32(y, dir[1])),
                                                 vmulq_n_f32(z, dir[2])));
            const auto cone = vsubq_f32(vmulq_f32(vmulq_f32(proj, proj), inv),
                                         vdupq_n_f32(coord.Spot_intens[slot]));
            const auto scale = vmulq_n_f32(Positive(cone), coord.Spot_intens_b[slot]);
            const auto f = Saturate(Positive(vmulq_n_f32(vmulq_f32(Positive(dot), inv), power)));
            scratch.diffuse[slot][i] = vmulq_f32(f, scale);
            scratch.shiny[slot][i] = vmulq_f32(EighthPower(f), scale);
        }
        else
        {
            const auto keep = vcgeq_u32(vreinterpretq_u32_f32(inv), cutoff);
            const auto incident = vmulq_f32(Positive(vmulq_n_f32(dot, power)), inv);
            scratch.point[slot][i] = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(Saturate(incident)), keep));
        }
    }
    return !Any(invalid);
}

template<bool gray>
static __attribute__((noinline)) bool Finish(Batch &batch, Scratch &scratch)
{
    const auto &point = batch.light;
    const auto *projector = &batch.light;
    const int spots = batch.spots;
    const bool kick = batch.kick;
    const auto one = vdupq_n_u32(1);
    const auto limit = vdupq_n_u32(0x437f0000U); // 255.0
    auto largest = vdupq_n_u32(0);
    const int groups = (batch.count + 3) / 4;
    for (int i = 0; i < groups; ++i)
    {
        const auto a = scratch.point[0][i], b = scratch.point[1][i], c = scratch.point[2][i];
        const Vec specular[3] = {EighthPower(a), EighthPower(b), EighthPower(c)};
        float32x4x3_t colors;
        for (int k = 0; k < (gray ? 1 : 3); ++k)
        {
            const auto &pd = point.Point_DColor;
            const auto &ps = point.Point_SColor;
            auto intensity = vaddq_f32(vmulq_n_f32(a, pd[0][k]), vmulq_n_f32(b, pd[1][k]));
            intensity = vaddq_f32(intensity, vmulq_n_f32(c, pd[2][k]));
            for (int j = 0; j < 3; ++j)
                intensity = vaddq_f32(intensity, vmulq_n_f32(specular[j], ps[j][k]));
            if (spots)
            {
                const auto &sd = projector->Spot_DColor;
                const auto &ss = projector->Spot_SColor;
                Vec sum = vmulq_n_f32(scratch.diffuse[0][i], sd[0][k]);
                for (int j = 1; j < spots; ++j)
                    sum = vaddq_f32(sum, vmulq_n_f32(scratch.diffuse[j][i], sd[j][k]));
                for (int j = 0; j < spots; ++j)
                    sum = vaddq_f32(sum, vmulq_n_f32(scratch.shiny[j][i], ss[j][k]));
                intensity = vaddq_f32(intensity, sum);
            }
            // Only finite nonnegative intensities can use the integer clamp.
            const auto raw = vreinterpretq_u32_f32(intensity);
            largest = vmaxq_u32(largest, raw);
            const auto value = vreinterpretq_f32_u32(vminq_u32(raw, limit));
            if (i + 1 == groups) vst1q_f32(batch.last[k], value);
            colors.val[k] = PreRenderMath::Divide255(value);
        }
        const auto red = vreinterpretq_u32_f32(colors.val[0]);
        if (gray) colors.val[1] = colors.val[2] = colors.val[0];
        if (kick)
        {
            const auto marked = vceqq_u32(vandq_u32(red, vdupq_n_u32(0xffffU)), one);
            colors.val[0] = vreinterpretq_f32_u32(vsubq_u32(red, marked));
        }
        // Positions are no longer needed. Reuse them for ordered writeback.
        vst3q_f32(batch.vertices[i].p, colors);
    }
    return !Any(vcgeq_u32(largest, vdupq_n_u32(0x7f800000U)));
}

// The normal and light vectors occupy xyz. Padding lanes can be leftover
// scratchpad values and must not affect the choice of path.
static inline u_int Bits(float x)
{
    u_int u;
    memcpy(&u, &x, sizeof(u));
    return u;
}

static inline bool Bounded(float x)
{
    return (Bits(x) & 0x7fffffffU) < (147U << 23);
}

static int LightCount(bool spot)
{
    if (Bits(__work_vf19[3]) != 0x437f0000U || !CompatibleMode()) return -1;
    const auto &coord = *SgLightCoordp;
    const auto &point = *SgLightPointp;
    for (int j = 0; j < 3; ++j)
    {
        if (Bits(coord.Point_pos[j][3]) >= (160U << 23) || !Bounded(point.Point_btimes[j])) return -1;
    }
    if (!spot) return 0;
    const int count = !PreRenderUnusedSpot(2) ? 3 : !PreRenderUnusedSpot(1) ? 2 : 1;
    for (int j = 0; j < count; ++j)
    {
        if (!Bounded(coord.Spot_intens[j]) || !Bounded(coord.Spot_intens_b[j]) ||
            Bits(SgLightSpotp->Spot_btimes[j]) >= (147U << 23))
            return -1;
        for (int k = 0; k < 3; ++k)
            if ((Bits(coord.Spot_WDLightMtx[j][k]) & 0x7fffffffU) > 0x40000000U)
                return -1; // |direction| <= 2 per component
    }
    return count;
}

// Copy the material lighting out of the scratchpad. The next material
// rewrites those bytes, so a queued mesh must keep its own copy.
static void CaptureLightState(LightState &out)
{
    if (SgLightCoordp)
    {
        memcpy(out.Point_pos, SgLightCoordp->Point_pos, sizeof(out.Point_pos));
        memcpy(out.Spot_pos, SgLightCoordp->Spot_pos, sizeof(out.Spot_pos));
        memcpy(out.Spot_dir, SgLightCoordp->Spot_WDLightMtx, sizeof(out.Spot_dir));
        memcpy(out.Spot_intens, SgLightCoordp->Spot_intens, sizeof(out.Spot_intens));
        memcpy(out.Spot_intens_b, SgLightCoordp->Spot_intens_b, sizeof(out.Spot_intens_b));
    }
    if (SgLightPointp)
    {
        memcpy(out.Point_btimes, SgLightPointp->Point_btimes, sizeof(out.Point_btimes));
        memcpy(out.Point_DColor, SgLightPointp->Point_DColor, sizeof(out.Point_DColor));
        memcpy(out.Point_SColor, SgLightPointp->Point_SColor, sizeof(out.Point_SColor));
    }
    if (SgLightSpotp)
    {
        memcpy(out.Spot_btimes, SgLightSpotp->Spot_btimes, sizeof(out.Spot_btimes));
        memcpy(out.Spot_DColor, SgLightSpotp->Spot_DColor, sizeof(out.Spot_DColor));
        memcpy(out.Spot_SColor, SgLightSpotp->Spot_SColor, sizeof(out.Spot_SColor));
    }
}

// Shade one gathered mesh. Every input is inside `batch` and every output is
// one of that batch's own destination vertices, so no two items ever touch
// the same bytes. `scratch` belongs to the thread that runs this item.
static bool ShadeItem(Batch &batch, Scratch &scratch)
{
    for (int j = 0; j < 3; ++j)
        if (!Weights<false>(batch, scratch, j)) return false;
    for (int j = 0; j < batch.spots; ++j)
        if (!Weights<true>(batch, scratch, j)) return false;
    if (!(batch.gray ? Finish<true>(batch, scratch) : Finish<false>(batch, scratch)))
        return false;
    for (int i = 0; i < batch.count; ++i)
        memcpy(batch.destination[i], batch.vertices[i / 4].p + (i % 4) * 3, 12);
    return true;
}

// Publish exactly the VU state of the last unmarked vertex, including the
// unclipped point weights and the colours before division by 255.
static void PublishLastVertex(Batch &batch)
{
    Vu0RowMajorMatrixMultiply(batch.lastNormal, batch.lastPosition);
    sceVu0FVECTOR length;
    _CalcPointA<true>(batch.light.Point_pos, batch.light.Point_btimes, length);
    for (int k = 0; k < 3; ++k)
        __work_vf18[k] = batch.last[batch.gray ? 0 : k][(batch.count - 1) & 3];
    __work_vf18[3] = 0.0f;
}

// --- Deferred shading on the spare cores ----------------------------------
//
// A mesh's colours depend only on its own packets and on the light state
// captured with it, so the main thread can keep walking primitive chains
// while the pool shades the meshes it has already published. The order in
// which meshes are shaded is not observable: every VU register mirror that
// these helpers touch is written by the same call chain before it is read
// (__work_vf18, __work_vf17, __work_vf12/13, __work_matrix_2/3) or constant
// for a whole prepass (__work_vf19, __work_matrix_0/1). Only the vertex
// colours reach memory, and each item owns its own destinations.
//
// A range check that fails inside Weights()/Finish() still has to fall back
// to the original calculation. The item records that, and the fallback runs
// on the main thread when the batch closes, before anything can draw.

constexpr int kDeferredItems = 64;
alignas(16) Batch g_deferred[kDeferredItems];
Scratch g_scratch[MikuPanLightPool::kMaxWorkers];
// The producer never shares a worker's scratch: a mesh can fall back to the
// inline path while a batch is still open.
alignas(16) Scratch g_inline_scratch;
bool g_deferred_open = false;
bool g_deferred_inline = false;   // set while a fallback re-enters the walk

// A colour word that two items of one prepass both write has to be written in
// walk order, because the later item's value is the one the frame draws. The
// walk usually names every word once, but a repeated block head or a shared
// mesh can name one twice, so every gathered item records its destinations
// here and a second item that reaches the same word closes the batch first.
// Sized above kDeferredItems * kMaxVertices so a full batch always fits.
constexpr int kAliasSlots = 8192;
static_assert(kAliasSlots > kDeferredItems * kMaxVertices);
u_int *g_alias[kAliasSlots];
unsigned g_alias_stamp[kAliasSlots];
unsigned g_alias_generation;

void ResetAlias()
{
    ++g_alias_generation;
    if (g_alias_generation == 0)
    {
        // Wrapped: the stamps are all valid again, so clear them by hand.
        memset(g_alias_stamp, 0, sizeof(g_alias_stamp));
        g_alias_generation = 1;
    }
}

static inline unsigned AliasHash(const u_int *p)
{
    return (unsigned)(((uintptr_t)p >> 2) * 2654435761U) & (unsigned)(kAliasSlots - 1);
}

// Producer only. An unsuccessful gather is never published. Shade closes
// the batch before retrying inline, discarding any partial claims.
static inline bool ClaimDestination(u_int *p)
{
    if (!g_deferred_open)
        return true;
    const unsigned gen = g_alias_generation;
    unsigned h = AliasHash(p);
    while (g_alias_stamp[h] == gen)
    {
        if (g_alias[h] == p)
            return false;
        h = (h + 1) & (unsigned)(kAliasSlots - 1);
    }
    g_alias_stamp[h] = gen;
    g_alias[h] = p;
    return true;
}

static void RunDeferred(void *ctx, int worker, int index)
{
    (void)ctx;
    Batch &batch = g_deferred[index];
    Scratch &scratch = (worker >= 0 && worker < MikuPanLightPool::kMaxWorkers)
                           ? g_scratch[worker]
                           : g_inline_scratch;
    batch.failed = !ShadeItem(batch, scratch);
}

// Gather one mesh. Everything the shading step or a later fallback needs is
// copied into the item, including the chain-wide state that the walk changes
// between blocks (vuvnprim, reset_preset_colors, the two work matrices).
static bool Prepare(Batch &batch, int gloops, int type, u_int *head, u_int *prim, int spots)
{
    batch.head = head;
    batch.prim = prim;
    batch.vuvn = vuvnprim;
    batch.gloops = gloops;
    batch.type = type;
    batch.spots = spots;
    batch.point_groups = SgPointGroupNum;
    batch.spot_groups = SgSpotGroupNum;
    batch.kick = type != 0x10;
    batch.gray = loadbw_flg != 0;
    batch.resetColors = reset_preset_colors;
    memcpy(batch.wm0, __work_matrix_0, sizeof(batch.wm0));
    memcpy(batch.wm1, __work_matrix_1, sizeof(batch.wm1));
    if (!Gather(batch, prim, gloops, type, batch.lastPosition, batch.lastNormal))
        return false;
    CaptureLightState(batch.light);
    return true;
}

// Fill one item and publish it. Returns 0 when the mesh has to take the
// original path, which is also what an exhausted pool does.
static bool QueueDeferred(int gloops, int type, u_int *head, u_int *prim, int spots)
{
    if (g_deferred_inline)
        return false;

    // Retry once on an empty batch if the previous one was full.
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        if (!g_deferred_open)
        {
            if (MikuPanLightPool::Start(MikuPan_SgLightPoolWorkers) == 0)
                return false;
            ResetAlias();
            MikuPanLightPool::Open(RunDeferred, nullptr, kDeferredItems);
            g_deferred_open = true;
        }

        int index = MikuPanLightPool::Alloc();
        if (index < 0)
        {
            SgFlushLightPool();
            if (MikuPanLightPool::Workers() == 0)
                return false;
            continue;
        }

        Batch &batch = g_deferred[index];
        batch.failed = false;
        if (!Prepare(batch, gloops, type, head, prim, spots))
            return false;
        MikuPanLightPool::Publish(index);
        return true;
    }
    return false;
}

static bool Shade(int gloops, int type, u_int *head, u_int *prim, bool spot)
{
    const int spots = LightCount(spot);
    if (spots < 0) return false;

    if (QueueDeferred(gloops, type, head, prim, spots))
        return true;

    // This mesh adds to colours the walk has already written, so nothing may
    // still be in flight. Only the first inline mesh after a deferred run
    // reaches an open batch.
    if (g_deferred_open)
        SgFlushLightPool();

    Batch batch;
    batch.failed = false;
    if (!Prepare(batch, gloops, type, head, prim, spots))
        return false;
    if (!ShadeItem(batch, g_inline_scratch))
        return false;
    PublishLastVertex(batch);
    return true;
}
} // namespace PreRenderBatch

static bool TryPreRenderMesh(int gloops, int type, u_int *prim)
{
    u_int *const head = prim;
    const int offset = ((short *)prim)[11];
    if (!offset || gloops <= 0)
        return true;
    prim += offset;
    const bool point = SgPointGroupNum > 0;
    const bool spot = SgSpotGroupNum > 0;
    if (!point && !spot)
        return false;

    if (loadbw_flg)
    {
        // For short single strips the material checks can exceed the saving.
        if (type != 0x32 && gloops == 1 && ((u_char *)GetNextUnpackAddr(prim))[2] < 64)
            return false;
        // On repeated prerenders, validate the actual material as well.
        if ((point && (!SgLightPointp || !PreRenderGrayRows(SgLightPointp->Point_DColor) ||
                                         !PreRenderGrayRows(SgLightPointp->Point_SColor))) ||
            (spot && (!SgLightSpotp || !PreRenderGrayRows(SgLightSpotp->Spot_DColor) ||
                                       !PreRenderGrayRows(SgLightSpotp->Spot_SColor))))
            return false;
    }

    if (point && vuvnprim && SgLightCoordp && SgLightPointp && (!spot || SgLightSpotp) &&
        PreRenderBatch::Shade(gloops, type, head, prim, spot))
        return true;
    if (!loadbw_flg)
        return false;

    // Spot-only meshes and rejected light states bypass Shade's drain.
    SgFlushLightPool();
    const bool flat = type == 0x32;
    const SpotReuse reuse = spot && SgLightCoordp ? PreRenderSpotReuse() : SpotReuse::None;
    const float *np = (const float *)&vuvnprim[14];
    const float *vp = flat ? np + 3 * ((short *)vuvnprim)[5] : np;
    const int stride = flat ? 3 : 6;
    bool shaded = false;
    sceVu0FVECTOR normal = {0, 0, 0, 1};
    for (int j = 0; j < gloops; ++j)
    {
        prim = GetNextUnpackAddr(prim);
        const int count = ((u_char *)prim)[2];
        ++prim;
        if (flat)
        {
            memcpy(normal, np, 3 * sizeof(float));
            np += 3;
        }
        for (int i = 0; i < count; ++i, vp += stride, prim += 3)
        {
            if (prim[0] == 1)
                continue;
            if (!flat)
                memcpy(normal, vp + 3, 3 * sizeof(float));
            sceVu0FVECTOR vertex = {vp[0], vp[1], vp[2], 1.0f};
            Vu0RowMajorMatrixMultiply(normal, vertex);
            __work_vf18[0] = 0.0f;
            if (!reset_preset_colors && (prim[0] | prim[1] | prim[2]))
            {
                const float *c = (const float *)prim;
                __work_vf18[0] = (c[0] + c[1] + c[2]) / 3.0f;
            }

            shaded = true;
            if (point)
                CalcPointLightVertex<true>();
            if (spot)
            {
                auto *positions = SgLightCoordp->Spot_pos;
                auto *powers = &SgLightSpotp->Spot_btimes;
                if (reuse == SpotReuse::PositionAndWeights)
                    asm_CalcSpotLight<true, SpotReuse::PositionAndWeights>(positions, powers);
                else if (reuse == SpotReuse::PositionOnly)
                    asm_CalcSpotLight<true, SpotReuse::PositionOnly>(positions, powers);
                else
                    asm_CalcSpotLight<true>(positions, powers);
            }

            const float color = MIN(__work_vf18[0], __work_vf19[3]);
            __work_vf18[0] = __work_vf18[1] = __work_vf18[2] = color;
            __work_vf18[3] = MIN(0.0f, __work_vf19[3]);
            ((float *)prim)[0] = ((float *)prim)[1] = ((float *)prim)[2] = color / 255.0f;
            if (type != 0x10 && (prim[0] & 0xffff) == 1)
                ++prim[0];
        }
    }
    // Both tables are constant for the entire mesh. Publish them once,
    // and only if a point-lit vertex actually touched the registers.
    if (point && shaded)
    {
        memcpy(__work_matrix_3, SgLightPointp->Point_DColor, sizeof(LMATRIX));
        memcpy(__work_matrix_2, SgLightPointp->Point_SColor, sizeof(LMATRIX));
    }
    return true;
}
#endif

void SetPreRenderMeshData(u_int *prim)
{
    int gloops = GET_MESH_GLOOPS(prim);
    int mtype = GET_MESH_TYPE(prim);

#if defined(MIKUPAN_VITA_MESH_REFRESH)
    // Keep head-based invalidation for joined sequences and reused addresses.
    // RefreshLighting only marks entries. Neither operation draws or frees.
    if (reset_preset_colors && (mtype == 0x10 || mtype == 0x12 || mtype == 0x32) &&
        ((short *)prim)[11])
        MikuPan_MeshCache_MarkPreset(prim);
#endif
#ifdef __vita__
    if (!dbg_flg && (mtype == 0x10 || mtype == 0x12 || mtype == 0x32) &&
        TryPreRenderMesh(gloops, mtype, prim))
        return;
#endif

    switch (mtype)
    {
        case 0x10:
            SetPreRenderTYPE0(gloops, prim);
            break;
        case 0x12:
            SetPreRenderTYPE2(gloops, prim);
            break;
        case 0x32:
            SetPreRenderTYPE2F(gloops, prim);
            break;
    }
}

void SgFlushLightPool(void)
{
#ifdef __vita__
    if (!PreRenderBatch::g_deferred_open)
        return;

    PreRenderBatch::g_deferred_open = false;
    const int count = MikuPanLightPool::Close();

    /* Restore the per-item light state snapshot too when a mesh falls back:
     * later materials in the same walk overwrote the scratchpad lighting. */
    for (int i = 0; i < count; ++i)
    {
        PreRenderBatch::Batch &item = PreRenderBatch::g_deferred[i];
        if (!item.failed)
            continue;

        PreRenderBatch::LightState saved_light;
        PreRenderBatch::CaptureLightState(saved_light);
        if (SgLightCoordp)
        {
            memcpy(SgLightCoordp->Point_pos, item.light.Point_pos, sizeof(item.light.Point_pos));
            memcpy(SgLightCoordp->Spot_pos, item.light.Spot_pos, sizeof(item.light.Spot_pos));
            memcpy(SgLightCoordp->Spot_WDLightMtx, item.light.Spot_dir, sizeof(item.light.Spot_dir));
            memcpy(SgLightCoordp->Spot_intens, item.light.Spot_intens, sizeof(item.light.Spot_intens));
            memcpy(SgLightCoordp->Spot_intens_b, item.light.Spot_intens_b, sizeof(item.light.Spot_intens_b));
        }
        if (SgLightPointp)
        {
            memcpy(SgLightPointp->Point_btimes, item.light.Point_btimes, sizeof(item.light.Point_btimes));
            memcpy(SgLightPointp->Point_DColor, item.light.Point_DColor, sizeof(item.light.Point_DColor));
            memcpy(SgLightPointp->Point_SColor, item.light.Point_SColor, sizeof(item.light.Point_SColor));
        }
        if (SgLightSpotp)
        {
            memcpy(SgLightSpotp->Spot_btimes, item.light.Spot_btimes, sizeof(item.light.Spot_btimes));
            memcpy(SgLightSpotp->Spot_DColor, item.light.Spot_DColor, sizeof(item.light.Spot_DColor));
            memcpy(SgLightSpotp->Spot_SColor, item.light.Spot_SColor, sizeof(item.light.Spot_SColor));
        }

        u_int *const saved_vuvn = vuvnprim;
        const bool saved_reset = reset_preset_colors;
        const int saved_pnum = SgPointGroupNum;
        const int saved_snum = SgSpotGroupNum;
        float saved_wm0[3][4];
        float saved_wm1[4][4];
        memcpy(saved_wm0, __work_matrix_0, sizeof(saved_wm0));
        memcpy(saved_wm1, __work_matrix_1, sizeof(saved_wm1));
        vuvnprim = item.vuvn;
        reset_preset_colors = item.resetColors;
        SgPointGroupNum = item.point_groups;
        SgSpotGroupNum = item.spot_groups;
        memcpy(__work_matrix_0, item.wm0, sizeof(saved_wm0));
        memcpy(__work_matrix_1, item.wm1, sizeof(saved_wm1));
        PreRenderBatch::g_deferred_inline = true;
        SetPreRenderMeshData(item.head);
        PreRenderBatch::g_deferred_inline = false;
        memcpy(__work_matrix_0, saved_wm0, sizeof(saved_wm0));
        memcpy(__work_matrix_1, saved_wm1, sizeof(saved_wm1));
        SgSpotGroupNum = saved_snum;
        SgPointGroupNum = saved_pnum;
        reset_preset_colors = saved_reset;
        vuvnprim = saved_vuvn;

        if (SgLightCoordp)
        {
            memcpy(SgLightCoordp->Point_pos, saved_light.Point_pos, sizeof(saved_light.Point_pos));
            memcpy(SgLightCoordp->Spot_pos, saved_light.Spot_pos, sizeof(saved_light.Spot_pos));
            memcpy(SgLightCoordp->Spot_WDLightMtx, saved_light.Spot_dir, sizeof(saved_light.Spot_dir));
            memcpy(SgLightCoordp->Spot_intens, saved_light.Spot_intens, sizeof(saved_light.Spot_intens));
            memcpy(SgLightCoordp->Spot_intens_b, saved_light.Spot_intens_b, sizeof(saved_light.Spot_intens_b));
        }
        if (SgLightPointp)
        {
            memcpy(SgLightPointp->Point_btimes, saved_light.Point_btimes, sizeof(saved_light.Point_btimes));
            memcpy(SgLightPointp->Point_DColor, saved_light.Point_DColor, sizeof(saved_light.Point_DColor));
            memcpy(SgLightPointp->Point_SColor, saved_light.Point_SColor, sizeof(saved_light.Point_SColor));
        }
        if (SgLightSpotp)
        {
            memcpy(SgLightSpotp->Spot_btimes, saved_light.Spot_btimes, sizeof(saved_light.Spot_btimes));
            memcpy(SgLightSpotp->Spot_DColor, saved_light.Spot_DColor, sizeof(saved_light.Spot_DColor));
            memcpy(SgLightSpotp->Spot_SColor, saved_light.Spot_SColor, sizeof(saved_light.Spot_SColor));
        }
    }
    if (count > 0 && !PreRenderBatch::g_deferred[count - 1].failed)
        PreRenderBatch::PublishLastVertex(PreRenderBatch::g_deferred[count - 1]);
#else
    /* No deferred path on this target: nothing can be pending. */
#endif
}

static void _SetSpotPos(sceVu0FVECTOR pos, sceVu0FVECTOR dir)
{
    memcpy(__work_vf12, pos, sizeof(sceVu0FVECTOR));
    memcpy(__work_vf13, dir, sizeof(sceVu0FVECTOR));
}

static float _SpotInnerProduct(sceVu0FVECTOR bpos)
{
    float x, y, z;

    x = __work_vf13[0] * (__work_vf12[0] - bpos[0]);
    y = __work_vf13[1] * (__work_vf12[1] - bpos[1]);
    z = __work_vf13[2] * (__work_vf12[2] - bpos[2]);

    return x + y + z;
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#define SG_SELECT_LIGHT_NEON 1
#else
#define SG_SELECT_LIGHT_NEON 0
#endif

#if SG_SELECT_LIGHT_NEON
/* Same rounding order as Vu0ApplyVectorInline: four separately rounded
 * products accumulated x, y, z, then translation. The input W is ignored;
 * the scalar path always multiplies the translation column by 1.0f. */
static inline float32x4_t SelectLightApplyMatrixNeon(const float32x4x4_t m,
                                                     const float32x4_t v)
{
    const float32x2_t xy = vget_low_f32(v);
    const float32x2_t zw = vget_high_f32(v);
    float32x4_t out = vmulq_lane_f32(m.val[0], xy, 0);
    out = vaddq_f32(out, vmulq_lane_f32(m.val[1], xy, 1));
    out = vaddq_f32(out, vmulq_lane_f32(m.val[2], zw, 0));
    return vaddq_f32(out, vmulq_n_f32(m.val[3], 1.0f));
}

/* corners is a deinterleaved group of four xyzw corner vectors. Each lane
 * keeps the scalar expression ((x*a + y*b) + z*c) + plane_w exactly. */
static inline void SelectLightSpotPlanesNeon(const float32x4x4_t corners,
                                             const sceVu0FVECTOR plane,
                                             float out[4])
{
    float32x4_t value = vmulq_n_f32(corners.val[0], plane[0]);
    value = vaddq_f32(value, vmulq_n_f32(corners.val[1], plane[1]));
    value = vaddq_f32(value, vmulq_n_f32(corners.val[2], plane[2]));
    value = vaddq_f32(value, vdupq_n_f32(plane[3]));
    vst1q_f32(out, value);
}
#endif

// Evaluate the original expressions, including the rounding in pos + direction.
// Neither a squared direction length nor a normalized plane is equivalent.
static inline void SpotPlaneTerms(SgLIGHT *light, float &w, float &side)
{
    sceVu0FVECTOR interest;
    w = -Vu0DotProduct(light->direction, light->pos);
    Vu0AddVector(interest, light->pos, light->direction);
    side = Vu0DotProduct(light->direction, interest) + w;
}

#if MIKUPAN_VITA_HARDWARE
void BuildRoomSpotPlanes(float (*planes)[2])
{
    for (int i = 0; i < SgSpotNum; ++i)
        if (!SgSpotLight[i].Enable)
            SpotPlaneTerms(&SgSpotLight[i], planes[i][0], planes[i][1]);
}
#endif

void SelectLightWithPlanes(u_int *prim, const float (*planes)[2])
{
    SgLIGHT *TmpLight;
    sceVu0FVECTOR *pvec;
    sceVu0FVECTOR minvec;
    sceVu0FVECTOR maxvec;
    sceVu0FVECTOR ominvec;
    sceVu0FVECTOR omaxvec;
    sceVu0FVECTOR *tmpvec;
    sceVu0FVECTOR plain;
    float maxpower[3];
    float colscale;
    float spotdir;
    float spotvalue[8];
    int maxnum[3];
    int i;
    int j;
    int k;

    if (SgSpotNum == 0 && SgPointNum == 0)
    {
        return;
    }

    tmpvec = (sceVu0FVECTOR *) &SCRATCHPAD[0x620];
    pvec = (sceVu0FVECTOR *) &prim[4];

#if SG_SELECT_LIGHT_NEON
    float32x4_t centre_sum = vaddq_f32(vld1q_f32(pvec[0]), vld1q_f32(pvec[7]));
    float32x4_t centre = vmulq_n_f32(centre_sum, 0.5f);
    centre = vsetq_lane_f32(vgetq_lane_f32(centre_sum, 3), centre, 3);
    vst1q_f32((float *) &SCRATCHPAD[0x6a0], centre);
#else
    Vu0AddVector(*(sceVu0FVECTOR *) &SCRATCHPAD[0x6a0], *pvec,
                 *(sceVu0FVECTOR *) &prim[32]);
    Vu0MulVectorX(*(sceVu0FVECTOR *) &SCRATCHPAD[0x6a0],
                  *(sceVu0FVECTOR *) &SCRATCHPAD[0x6a0], 0.5f);
#endif
    Vu0LoadMatrix(lcp[prim[2]].lwmtx);

#if SG_SELECT_LIGHT_NEON
    const float32x4x4_t light_mtx = vld1q_f32_x4(work_matrix_0[0]);
#endif

    // Point lights use the centre only. The eight world-space corners are
    // read exclusively by the spotlight plane tests below.
    if (SgSpotNum > 0)
    {
#if SG_SELECT_LIGHT_NEON
        for (i = 0; i < 8; i++)
            vst1q_f32(tmpvec[i],
                      SelectLightApplyMatrixNeon(light_mtx, vld1q_f32(pvec[i])));
#else
        for (i = 0; i < 8; i++)
            Vu0ApplyVectorInline(tmpvec[i], pvec[i]);
#endif
    }

#if SG_SELECT_LIGHT_NEON
    vst1q_f32((float *) &SCRATCHPAD[0x6a0],
              SelectLightApplyMatrixNeon(
                  light_mtx, vld1q_f32((const float *) &SCRATCHPAD[0x6a0])));
#else
    Vu0ApplyVectorInline(*(sceVu0FVECTOR *) &SCRATCHPAD[0x6a0],
                         *(sceVu0FVECTOR *) &SCRATCHPAD[0x6a0]);
#endif

    maxpower[0] = maxpower[1] = maxpower[2] = 0.0f;
    maxnum[0] = maxnum[1] = maxnum[2] = -1;

    for (i = 0; i < SgPointNum; i++)
    {
        TmpLight = &SgPointLight[i];

        if (TmpLight->Enable != 0)
        {
            continue;
        }

        TmpLight->SEnable = 1;
        colscale = (TmpLight->diffuse[0] + TmpLight->diffuse[1]
                    + TmpLight->diffuse[2])
                   * TmpLight->power;
        TmpLight->spower =
            colscale
            / _CalcLen(TmpLight->pos,
                       *(sceVu0FVECTOR *) &SCRATCHPAD[0x6a0]);

#ifdef __vita__
        // Groups enumerate sources in index order. With <= 3 candidates
        // every strictly positive power survives the top-three selection.
        if (SgPointNum <= 3)
        {
            if (TmpLight->spower > 0.0f)
                maxnum[i] = i;
            continue;
        }
#endif

        for (j = 0; j < 3; j++)
        {
            if (maxpower[j] < TmpLight->spower)
            {
                for (k = 2; k > j; k--)
                {
                    maxpower[k] = maxpower[k - 1];
                    maxnum[k] = maxnum[k - 1];
                }

                maxpower[j] = TmpLight->spower;
                maxnum[j] = i;
                break;
            }
        }
    }

    SgPointGroupNum = 0;

    for (j = 0; j < 3; j++)
    {
        if (maxnum[j] >= 0)
        {
            SgPointLight[maxnum[j]].SEnable = 0;
            SgPointGroupNum = 1;
        }
    }

    maxpower[0] = maxpower[1] = maxpower[2] = 0.0f;
    maxnum[0] = maxnum[1] = maxnum[2] = -1;

#if SG_SELECT_LIGHT_NEON
    float32x4x4_t spot_corners03 = {};
    float32x4x4_t spot_corners47 = {};
    if (SgSpotNum > 0)
    {
        spot_corners03 = vld4q_f32(&tmpvec[0][0]);
        spot_corners47 = vld4q_f32(&tmpvec[4][0]);
    }
#endif

    for (i = 0; i < SgSpotNum; i++)
    {
        TmpLight = &SgSpotLight[i];
        if (TmpLight->Enable != 0)
        {
            continue;
        }

        TmpLight->SEnable = 1;

        Vu0CopyVector(plain, TmpLight->direction);

        if (planes)
        {
            plain[3] = planes[i][0];
            spotdir = planes[i][1];
        }
        else
            SpotPlaneTerms(TmpLight, plain[3], spotdir);

#if SG_SELECT_LIGHT_NEON
        SelectLightSpotPlanesNeon(spot_corners03, plain, &spotvalue[0]);
        for (j = 0; j < 4; j++)
        {
            if (spotvalue[j] * spotdir < 0.0f)
                break;
        }
        if (j == 4)
        {
            SelectLightSpotPlanesNeon(spot_corners47, plain, &spotvalue[4]);
            for (; j < 8; j++)
                if (spotvalue[j] * spotdir < 0.0f)
                    break;
        }
#else
        for (j = 0; j < 8; j++)
        {
            spotvalue[j] =
                Vu0DotProduct(plain, tmpvec[j]) + plain[3];
            if (spotvalue[j] * spotdir < 0.0f)
            {
                break;
            }
        }
#endif

        if (j != 8)
        {
            colscale = (TmpLight->diffuse[0] + TmpLight->diffuse[1]
                        + TmpLight->diffuse[2])
                       * TmpLight->power;
            TmpLight->spower =
                colscale
                / _CalcLen(TmpLight->pos,
                           *(sceVu0FVECTOR *) &SCRATCHPAD[0x6a0]);

#ifdef __vita__
            // Apply the same rule after the original spotlight plane test.
            if (SgSpotNum <= 3)
            {
                if (TmpLight->spower > 0.0f)
                    maxnum[i] = i;
                continue;
            }
#endif

            for (j = 0; j < 3; j++)
            {
                if (maxpower[j] < TmpLight->spower)
                {
                    for (k = 2; k > j; k--)
                    {
                        maxpower[k] = maxpower[k - 1];
                        maxnum[k] = maxnum[k - 1];
                    }

                    maxpower[j] = TmpLight->spower;
                    maxnum[j] = i;
                    break;
                }
            }
        }
    }

    SgSpotGroupNum = 0;

    for (j = 0; j < 3; j++)
    {
        if (maxnum[j] >= 0)
        {
            SgSpotLight[maxnum[j]].SEnable = 0;
            SgSpotGroupNum = 1;
        }
    }
}

void SelectLight(u_int *prim)
{
    SelectLightWithPlanes(prim, nullptr);
}

void SgPreRenderPrim(u_int *prim)
{
    if (prim == NULL)
    {
        return;
    }

#ifdef __vita__
    // A block starts with a fresh key. Coordinates also overlap the VU
    // colour scratch, and selection may replace only part of a group.
    PreRenderUpload batch;
#endif
#ifdef __vita__
    // A later head can enter the tail of an earlier chain. Those colours
    // have already been baked once, so this visit must accumulate.
    if (reset_first_unseen)
        reset_preset_colors = (uintptr_t)prim >= reset_first_unseen;
#endif
    while (prim[0] != 0)
    {
        switch (prim[1])
        {
            case 0:
                vuvnprim = prim;
                break;
            case 1:
                nextprim = prim[0];

                SetPreRenderMeshData(prim);
                break;
            case 2:
#ifdef __vita__
                ApplyMaterialData(prim, dbg_flg ? nullptr : &batch);
#else
                SetMaterialData(prim);
#endif
                SetMaterialDataPrerender();

                if (dbg_flg != 0)
                {
                    info_log("PNum %d(%d) SNum %d(%d)", SgPointGroupNum,
                             SgPointNum, SgSpotGroupNum, SgSpotNum);

                    printVectorC(SgLightCoordp->Spot_pos[0], "pos0");
                    printVectorC(SgLightCoordp->Spot_pos[1], "pos1");
                    printVectorC(SgLightCoordp->Spot_pos[2], "pos2");
                    printVectorC(SgLightCoordp->Spot_intens, "intens");
                    printVectorC(SgLightCoordp->Spot_intens_b, "intens_b");
                    printLMatC(SgLightCoordp->Spot_WDLightMtx, "WDLightMtx");
                    printLMatC(SgLightCoordp->Spot_SLightMtx, "SLightMtx");
                    printVectorC(SgLightSpotp->Spot_btimes, "btimes");
                    printLMatC(SgLightSpotp->Spot_DColor, "DColor");
                    printLMatC(SgLightSpotp->Spot_SColor, "SColor");
                }
                break;
            case 3:
#ifdef __vita__
                batch.valid = false;
#endif
                Vu0CopyMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x430],
                              lcp[prim[2]].lwmtx);
                _MulMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x90], SgWSMtx,
                           *(sceVu0FMATRIX *) &SCRATCHPAD[0x430]);
                break;
            case 4:
#ifdef __vita__
                batch.valid = false;
#endif
                SelectLight(prim);
                SetLightData(&lcp[prim[2]], NULL);
                break;
        }

        prim = (u_int *) GetNextProcUnitHeaderPtr(prim);
    }
#ifdef __vita__
    if (reset_first_unseen && reset_preset_colors)
        reset_first_unseen = (uintptr_t)prim;
#endif
}

void SgPreRender(void *sgd_top, int pnum)
{
    int i;
    u_int *pk;
    HeaderSection *hs;

    if (sgd_top == NULL)
    {
        return;
    }

    MikuPan_OnSgPreRenderBegin(sgd_top);

    Set12Register();

    write_counter = 0;

    hs = (HeaderSection *) sgd_top;

    //pk = (u_int *)&hs->primitives;
    pk = GetPrimitiveAddr(hs, 0);
    lcp = GetCoordP(hs);
    blocksm = hs->blocks;

    SetMaterialPointer();
    SetMaterialPointerCoord();

    if (pnum < 0)
    {
        for (i = 1; i < blocksm; i++)
        {
            //SgPreRenderPrim((u_int *)pk[i]);
            SgPreRenderPrim(GetTopProcUnitHeaderPtr(hs, i));
        }
    }
    else if (pnum != 0)
    {
        //SgPreRenderPrim((u_int *)pk[pnum]);
        SgPreRenderPrim(GetTopProcUnitHeaderPtr(hs, pnum));
    }

#ifdef __vita__
    /* The walk is done. Wait for the queued meshes before the caller can
     * sample, copy or draw their colours. This is one handshake per model,
     * not one per mesh. */
    SgFlushLightPool();
#endif
}

void SgResetPreRender(void *sgd_top)
{
#ifdef __vita__
    if (!sgd_top)
        return;

    HeaderSection *hs = (HeaderSection *)sgd_top;
    // Each mapped unit owns its inline colour streams. Repeated or unordered
    // block heads can revisit one of them, in which case the second visit
    // must accumulate the first one instead of starting from zero again.
    bool ordered = !dbg_flg;
    u_int previous = 0;
    for (u_int i = 1; ordered && i < hs->blocks; ++i)
        if (const u_int head = hs->primitives[i])
        {
            ordered = previous < head;
            previous = head;
        }
    if (ordered)
    {
        SetMaterialPointer();
        SetMaterialPointerCoord();
        reset_first_unseen = 1;
        SgPreRender(sgd_top, -1);
        reset_first_unseen = 0;
        reset_preset_colors = false;
        return;
    }
#endif
    SgClearPreRender(sgd_top, -1);
    SgPreRender(sgd_top, -1);
}

void ClearPreRenderMeshData(u_int *prim)
{
#ifdef __vita__
    SgFlushLightPool();
#endif
    int i;
    int j;
    int loops;
    int gloops;
    int mtype;
    sceVu0FVECTOR first;

    mtype = ((char *) prim)[0xd];
    gloops = ((char *) prim)[0xe];

    i = ((short *) prim)[11];

    if (i == 0)
    {
        return;
    }

#ifdef MIKUPAN_VITA_MESH_REFRESH
    // A clear need not be followed by SgPreRender (e.g. unloaded lights).
    if (mtype == 0x10 || mtype == 0x12 || mtype == 0x32)
        MikuPan_MeshCache_MarkPreset(prim);
#endif
    prim = &prim[i];

    switch (mtype)
    {
        case 0x10:
            for (j = 0; j < gloops; j++)
            {
                prim = GetNextUnpackAddr(prim);

                loops = ((u_char *) prim)[2];

                prim = &prim[1];

                for (i = 0; i < loops; i++)
                {
                    if (prim[0] != 1)
                    {
                        prim[0] = 0;
                        prim[1] = 0;
                        prim[2] = 0;
                    }

                    prim = &prim[3];
                }
            }
            break;
        case 0x12:
        case 0x32:
            for (j = 0; j < gloops; j++)
            {
                prim = GetNextUnpackAddr(prim);

                loops = ((u_char *) prim)[2];

                prim = &prim[1];

                for (i = 0; i < loops; i++)
                {
                    if (prim[0] != 1)
                    {
                        prim[0] = 0;
                        prim[1] = 0;
                        prim[2] = 0;
                    }

                    prim = &prim[3];
                }
            }
            break;
    }
}

void SgClearPreRenderPrim(u_int *prim)
{
    if (prim == NULL)
    {
        return;
    }

    while (prim[0] != 0)
    {
        if (prim[1] == 1)
        {
            ClearPreRenderMeshData(prim);
        }

        //prim = (u_int *)prim[0];
        prim = (u_int *) GetNextProcUnitHeaderPtr(prim);
    }
}

void SgClearPreRender(void *sgd_top, int pnum)
{
    int i;
    u_int *pk;
    HeaderSection *hs;

    if (sgd_top == NULL)
    {
        return;
    }

    hs = (HeaderSection *) sgd_top;

    blocksm = hs->blocks;
    pk = (u_int *) &hs->primitives;

    SetMaterialPointer();
    SetMaterialPointerCoord();

    if (pnum < 0)
    {
        for (i = 1; i < blocksm; i++)
        {
            SgClearPreRenderPrim(GetTopProcUnitHeaderPtr(hs, i));
        }
    }
    else if (pnum != 0)
    {
        SgClearPreRenderPrim(GetTopProcUnitHeaderPtr(hs, pnum));
    }
}

MIKUPAN_NAMESPACE_END
