#include "mikupan/mikupan_region.h"
#include "mikupan/mikupan_vita_finder_diag.h"
#include "common.h"
#include "enums.h"
#include "typedefs.h"
#include "effect_oth.h"

#include <stdio.h>
#include <cstring>

#include "effect_rdr.h"
#include "ee/eestruct.h"
#include "sce/libvu0.h"

#include "graphics/graph2d/effect.h"
#include "graphics/graph2d/effect_obj.h"
#include "graphics/graph2d/effect_sub.h"
#include "graphics/graph2d/tim2.h"
#include "graphics/graph2d/tim2_new.h"
#include "graphics/graph3d/libsg.h"
#include "graphics/graph3d/sglib.h"
#include "ingame/enemy/ene_ctl.h"
#include "ingame/ig_glob.h"
#include "ingame/menu/sp_menu.h"
#include "ingame/plyr/unit_ctl.h"
#include "main/glob.h"
#include "mikupan/mikupan_memory.h"
#include "mikupan/mikupan_utils.h"
#include "mikupan/rendering/mikupan_renderer.h"
#include "os/eeiop/cdvd/eecdvd.h"
#include "os/eeiop/eese.h"

#include <math.h>
#include <string.h>
#ifdef __vita__
#if defined(__ARM_NEON__) || defined(__ARM_NEON)
#include <arm_neon.h>
#define EFFECT_OTH_NEON 1
#endif
#endif


MIKUPAN_NAMESPACE_BEGIN

int stop_lf = 0;

static int init_pond;
static int init_hhaze;
static int init_newitem;
static int init_torch;
static int init_smoke;
static int init_haze_pond;
static void *amulet_fire_ret;
static int amulet_fire_flow;
static int amulet_fire_cnt;
static sceVu0FVECTOR effect_room_offset = {0.0f, 0.0f, 0.0f, 0.0f};

static RIPPLE_SUB rs[48];
static EFF_LEAF eff_leaf[6];
static HEAT_HAZE ene_particle[3];
static HEAT_HAZE amu_particle[1];
static HEAT_HAZE torch_particle[5];
static HEAT_HAZE smoke_particle[4];
static NEW_ITEM ni[24];
static RIPPLE2 rip[8];

#define ADDRESS 0x1080000

#define PI 3.1415927f
#define PI2 6.2831855f
// This was defined somewhere else
#define VU0_CLIP_X_POS (1 << 0)
#define VU0_CLIP_X_NEG (1 << 1)
#define VU0_CLIP_Y_POS (1 << 2)
#define VU0_CLIP_Y_NEG (1 << 3)

void SetEffectRoomOffset(float x, float y, float z)
{
    effect_room_offset[0] = x;
    effect_room_offset[1] = y;
    effect_room_offset[2] = z;
    effect_room_offset[3] = 0.0f;
}

void ClearEffectRoomOffset()
{
    SetEffectRoomOffset(0.0f, 0.0f, 0.0f);
}

static void AddEffectRoomOffset(sceVu0FVECTOR pos)
{
    pos[0] += effect_room_offset[0];
    pos[1] += effect_room_offset[1];
    pos[2] += effect_room_offset[2];
}
#define VU0_CLIP_Z_POS (1 << 4)
#define VU0_CLIP_Z_NEG (1 << 5)

#define FLT_TO_FIX4(_val) ((int)((_val) * 16.0f))
#define DISTORTION_PARTICLE_VERTICES 12
#define DISTORTION_PARTICLE_MAX_PARTICLES 200
#define DISTORTION_PARTICLE_MAX_VERTICES (DISTORTION_PARTICLE_VERTICES * DISTORTION_PARTICLE_MAX_PARTICLES)

#define DEG2RAD(x) ((float)(x)*PI/180.0f)

static u_char EffectClampColor(int value)
{
    if (value < 0)
    {
        return 0;
    }

    if (value > 0xff)
    {
        return 0xff;
    }

    return (u_char)value;
}

static float EffectTextureWidth(int tex_no)
{
    sceGsTex0 *tex0;

    if (effdat[tex_no].w > 0)
    {
        return (float)effdat[tex_no].w;
    }

    tex0 = (sceGsTex0 *)&effdat[tex_no].tex0;
    return (float)(1 << tex0->TW);
}

static float EffectTextureHeight(int tex_no)
{
    sceGsTex0 *tex0;

    if (effdat[tex_no].h > 0)
    {
        return (float)effdat[tex_no].h;
    }

    tex0 = (sceGsTex0 *)&effdat[tex_no].tex0;
    return (float)(1 << tex0->TH);
}

struct WaterSample
{
    u_int u, v;
    int fog;
    float r, g, b, a;
};

// Exact byte-to-float divisions in read-only storage. Multiplication by
// 1/255 would change the low bit for some fog and lighting values.
struct WaterUnits
{
    float value[256];
    constexpr WaterUnits() : value{}
    {
        for (int i = 0; i < 256; ++i)
            value[i] = (float)i / 255.0f;
    }
};
static constexpr WaterUnits water_units;

static inline float WaterScaleColor(int color)
{
    const int c = EffectClampColor(color);
    return water_units.value[c <= 127 ? c * 2 : 255];
}

// Keep the order and winding of both triangles in every cell. Four
// strips of unique vertices and 16-bit indices take about the same stack
// space as one expanded strip. Each batch owns its depth values because
// the sprite renderer normalizes them in place.
template<int Width, bool Homogeneous = false, size_t Count, class Visible, class Sample>
static void EffectDrawWaterGrid(const sceVu0FVECTOR (&positions)[Count],
                                u_char fog_rg, u_char fog_b, Visible visible, Sample sample)
{
    static_assert(Count % Width == 0 && Width <= 33);
    const int tex = monochrome_mode + 54;
    const float tex_w = EffectTextureWidth(tex);
    const float tex_h = EffectTextureHeight(tex);
    const float frg = MikuPan_ConvertScaleColor(fog_rg);
    const float fb = MikuPan_ConvertScaleColor(fog_b);
#ifdef __vita__
    constexpr int rows = 4;
    alignas(16) float vertices[(rows + 1) * Width][12];
    uint16_t indices[rows * (Width - 1) * 6];
#else
    constexpr int rows = 1;
    alignas(16) float vertices[(Width - 1) * 6][12];
#endif
    for (int first = 0; first < (int)Count - Width; first += rows * Width)
    {
        int count = 0;
#ifdef __vita__
        // Zero marks a vertex that no visible triangle has used yet.
        uint16_t mapped[(rows + 1) * Width] = {};
        uint16_t source[(rows + 1) * Width];
        int index_count = 0;
#endif
        auto write = [&](int v, float *dst) {
            const WaterSample s = sample(v);
            const float fog = water_units.value[EffectClampColor(s.fog)];
            dst[0] = ((float)s.u / 16.0f) / tex_w;
            dst[1] = ((float)s.v / 16.0f) / tex_h;
            dst[2] = dst[3] = 0.0f;
            dst[4] = frg + (s.r - frg) * fog;
            dst[5] = frg + (s.g - frg) * fog;
            dst[6] = fb + (s.b - fb) * fog;
            dst[7] = s.a;
            dst[8] = positions[v][0];
            dst[9] = positions[v][1];
            dst[10] = positions[v][2];
            dst[11] = Homogeneous ? positions[v][3] : 1.0f;
        };
        // Keep the emitter small enough to inline six times per cell.
        // On Vita shade each vertex only once, still in first-use order.
        auto emit = [&](int v) {
#ifdef __vita__
            uint16_t &slot = mapped[v - first];
            if (!slot)
            {
                source[count++] = v;
                slot = count;
            }
            indices[index_count++] = slot - 1;
#else
            write(v, vertices[count++]);
#endif
        };
        for (int row = first; row < first + rows * Width && row < (int)Count - Width; row += Width)
        {
            for (int x = 0; x < Width - 1; ++x)
            {
                const int v = row + x;
                if (!visible(v + Width) || !visible(v + 1))
                    continue;
                if (visible(v))
                {
                    emit(v);
                    emit(v + Width);
                    emit(v + 1);
                }
                if (visible(v + Width + 1))
                {
                    emit(v + Width);
                    emit(v + 1);
                    emit(v + Width + 1);
                }
            }
        }
#ifdef __vita__
        for (int i = 0; i < count; ++i)
            write(source[i], vertices[i]);
        MikuPan_RenderWaterGrid((sceGsTex0 *)&effdat[tex].tex0, &vertices[0][0], count,
                                indices, index_count, Homogeneous);
#else
        MikuPan_RenderTexturedTriangles3D((sceGsTex0 *)&effdat[tex].tex0, &vertices[0][0], count,
                                         Homogeneous);
#endif
    }
}

static void EffectWriteTexturedVertex(
    float *dst,
    float u,
    float v,
    float r,
    float g,
    float b,
    float a,
    const sceVu0FVECTOR pos)
{
    dst[0] = u;
    dst[1] = v;
    dst[2] = 0.0f;
    dst[3] = 0.0f;
    dst[4] = r;
    dst[5] = g;
    dst[6] = b;
    dst[7] = a;
    dst[8] = pos[0];
    dst[9] = pos[1];
    dst[10] = pos[2];
    dst[11] = 1.0f;
}

static void EffectWriteUntexturedVertex(
    float *dst,
    float r,
    float g,
    float b,
    float a,
    const sceVu0FVECTOR pos)
{
    dst[0] = r;
    dst[1] = g;
    dst[2] = b;
    dst[3] = a;
    dst[4] = pos[0];
    dst[5] = pos[1];
    dst[6] = pos[2];
    dst[7] = 1.0f;
}

static void EffectWriteScreenTexturedVertex(
    float *dst,
    u_int u,
    u_int v,
    float tex_w,
    float tex_h,
    int gs_sub_x,
    int gs_sub_y,
    float z,
    u_char r,
    u_char g,
    u_char b,
    int a)
{
    float ndc[2];

    MikuPan_ConvertPs2GSSubPixelToNDC(
        ndc,
        (float)MikuPan_GetWindowWidth(),
        (float)MikuPan_GetWindowHeight(),
        gs_sub_x,
        gs_sub_y);

    dst[0] = ((float)u / 16.0f) / tex_w;
    dst[1] = ((float)v / 16.0f) / tex_h;
    dst[2] = 0.0f;
    dst[3] = 0.0f;
    dst[4] = MikuPan_ConvertScaleColor(r);
    dst[5] = MikuPan_ConvertScaleColor(g);
    dst[6] = MikuPan_ConvertScaleColor(b);
    dst[7] = MikuPan_ConvertScaleColor(EffectClampColor(a));
    dst[8] = ndc[0];
    dst[9] = ndc[1];
    dst[10] = z;
    dst[11] = 1.0f;
}

static void EffectWriteDistortionTexturedVertex(
    float *dst,
    float window_w,
    float window_h,
    float dst_gs_x,
    float dst_gs_y,
    float src_gs_x,
    float src_gs_y,
    float z,
    float r,
    float g,
    float b,
    float a)
{
    float pos[2];

    MikuPan_ConvertPs2GSCoordToNDC(pos, window_w, window_h, dst_gs_x, dst_gs_y);

    dst[0] = (src_gs_x - 1728.0f) / 1024.0f;
    dst[1] = (src_gs_y - 1936.0f) / 256.0f;
    dst[2] = (dst_gs_x - 1728.0f) / 1024.0f;
    dst[3] = (dst_gs_y - 1936.0f) / 256.0f;
    dst[4] = r;
    dst[5] = g;
    dst[6] = b;
    dst[7] = a;
    dst[8] = pos[0];
    dst[9] = pos[1];
    dst[10] = z;
    dst[11] = 1.0f;
}

static void EffectWriteDistortionUntexturedVertex(
    float *dst,
    float window_w,
    float window_h,
    float dst_gs_x,
    float dst_gs_y,
    float z,
    float r,
    float g,
    float b,
    float a)
{
    float pos[2];

    MikuPan_ConvertPs2GSCoordToNDC(pos, window_w, window_h, dst_gs_x, dst_gs_y);

    dst[0] = r;
    dst[1] = g;
    dst[2] = b;
    dst[3] = a;
    dst[4] = pos[0];
    dst[5] = pos[1];
    dst[6] = z;
    dst[7] = 1.0f;
}

static void EffectTransformPoint(sceVu0FVECTOR out,
                                 const sceVu0FMATRIX *m,
                                 const sceVu0FVECTOR in)
{
    out[0] = (m[0][0][0] * in[0]) + (m[0][1][0] * in[1]) + (m[0][2][0] * in[2])
             + (m[0][3][0] * in[3]);
    out[1] = (m[0][0][1] * in[0]) + (m[0][1][1] * in[1]) + (m[0][2][1] * in[2])
             + (m[0][3][1] * in[3]);
    out[2] = (m[0][0][2] * in[0]) + (m[0][1][2] * in[1]) + (m[0][2][2] * in[2])
             + (m[0][3][2] * in[3]);
    out[3] = (m[0][0][3] * in[0]) + (m[0][1][3] * in[1]) + (m[0][2][3] * in[2])
             + (m[0][3][3] * in[3]);
}

#if EFFECT_OTH_NEON
typedef struct EffectMat4Neon
{
    float32x4_t column[4];
} EffectMat4Neon;

static inline void EffectMat4NeonLoad(EffectMat4Neon *out, const sceVu0FMATRIX *m)
{
    out->column[0] = vld1q_f32((*m)[0]);
    out->column[1] = vld1q_f32((*m)[1]);
    out->column[2] = vld1q_f32((*m)[2]);
    out->column[3] = vld1q_f32((*m)[3]);
}

static inline void EffectMat4NeonMulV(const EffectMat4Neon *m,
                                      const sceVu0FVECTOR in,
                                      sceVu0FVECTOR out)
{
    float32x4_t r = vmulq_n_f32(m->column[0], in[0]);

    r = vaddq_f32(r, vmulq_n_f32(m->column[1], in[1]));
    r = vaddq_f32(r, vmulq_n_f32(m->column[2], in[2]));
    r = vaddq_f32(r, vmulq_n_f32(m->column[3], in[3]));
    vst1q_f32(out, r);
}
#endif

static unsigned int EffectGetClipFlags(const sceVu0FVECTOR v)
{
    unsigned int flags = 0;
    float w = fabsf(v[3]);

    if (v[0] > +w)
    {
        flags |= VU0_CLIP_X_POS;
    }
    if (v[0] < -w)
    {
        flags |= VU0_CLIP_X_NEG;
    }
    if (v[1] > +w)
    {
        flags |= VU0_CLIP_Y_POS;
    }
    if (v[1] < -w)
    {
        flags |= VU0_CLIP_Y_NEG;
    }
    if (v[2] > +w)
    {
        flags |= VU0_CLIP_Z_POS;
    }
    if (v[2] < -w)
    {
        flags |= VU0_CLIP_Z_NEG;
    }

    return flags;
}

void InitEffectOth()
{
    int i;

    for (i = 0; i < 3; i++)
    {
        cont_facespr_tbl[i] = -1;
        cont_facespr_otbl[i] = -1;
    }

    for (i = 0; i < 48; i++)
    {
        rs[i].alp = 0;
    }

    init_pond = 1;
    init_hhaze = 1;
    init_newitem = 1;
    init_torch = 1;

    for (i = 0; i < 5; i++)
    {
        torch_particle[i].flag = 0;
        torch_particle[i].cnt = 0;
    }

    init_smoke = 1;
    init_haze_pond = 0;

    amulet_fire_ret = NULL;
    amulet_fire_flow = -1;
    amulet_fire_cnt = -1;
}

void InitEffectOthEF()
{
    int i;

    for(i = 0; i < cont_facespr_tbl[2]; i++) // out of bounds access!
    {
        cont_facespr_otbl[i] = cont_facespr_tbl[i];
        cont_facespr_tbl[i] = -1;
    }
}

int SearchEmptyRippleBuf()
{
    int i;
    int fl;

    fl = -1;
    i = 0;

    while (i < 48 && fl == -1)
    {
        if (rs[i].alp == 0x0)
        {
            fl = i;
        }

        i++;
    }

    return fl;
}

void* CallRipple(void *pos, void *rot, float scale, int num, int time)
{
    return SetRipple2Effect(8, 1, time, 0x80, 0x80, 0x80, 1.0f, scale, pos, rot, num);
}

void SetRipple(EFFECT_CONT *ec)
{
    int n;
    int init = 0;
    sceVu0FVECTOR vt = { 0.0f, 0.0f, 0.0f, 1.0f };

    if (stop_effects == 0)
    {
        if (ec->cnt == 0)
        {
            init = 1;

            if ((ec->dat.uc8[2] & 0xf) == 2)
            {
                ec->dat.uc8[3] = (char)(int)(vu0Rand() * 24.0f) + 4;
            }

            if ((ec->dat.uc8[1] & 8) != 0)
            {
                ec->dat.uc8[7]--;
            }
        }
        if ((ec->dat.uc8[2] & 0xf) && ec->dat.uc8[3])
        {
            ec->cnt = (ec->cnt + 1) % ec->dat.uc8[3];
        }
        else
        {
            ec->cnt = 1;
        }
    }

    if (init)
    {
        n = SearchEmptyRippleBuf();

        rs[n].scl = 0.1f;
        rs[n].alp = 0x20;

        Vu0CopyVector(rs[n].pos, ec->pnt[0]);

        if (ec->dat.uc8[0] == 0x15)
        {
            rs[n].r = 0x80;
            rs[n].g = 0x80;
            rs[n].b = 0x80;
            rs[n].spd = 1.0f;
            rs[n].mscl = 3.2f;

            Vu0CopyVector(rs[n].rot, vt);

            rs[n].rot[3] = ec->dat.uc8[2] & 0x80 ? 1.0f : (ec->dat.uc8[2] & 0x40 ? 2.0f : 0.0f);
        }
        else
        {
            if (monochrome_mode != 0)
            {
                rs[n].r = rs[n].g = rs[n].b = (ec->dat.uc8[4] + ec->dat.uc8[5] + ec->dat.uc8[6]) / 3;
            }
            else
            {
                rs[n].r = ec->dat.uc8[4];
                rs[n].g = ec->dat.uc8[5];
                rs[n].b = ec->dat.uc8[6];
            }

            rs[n].spd = ec->dat.fv[2];
            rs[n].mscl = ec->dat.fv[3];

            Vu0CopyVector(rs[n].rot, ec->pnt[1]);

            rs[n].rot[3] = ec->dat.uc8[2] & 0x80 ? 1.0f : (ec->dat.uc8[2] & 0x40 ? 2.0f : 0.0f);
        }
    }

    if (
        (ec->dat.uc8[1] & 1) ||
        (ec->dat.ul64[0] & 0xff00000000000000) == 0 && (ec->dat.ul64[0] & 0x800)
    )
    {
        ResetEffects(ec);
    }
}

void RunRipple2()
{
    int i;
    int j;
    int n;
    int bak;
    u_int clip[48];
    u_int clpx2;
    u_int clpy2;
    u_int clpz2;
    float add;
    float q;
    u_long tx0;
    sceVu0IVECTOR vtiw[48][4];
    sceVu0FVECTOR fvec[48][4];
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FMATRIX fslm;
    sceVu0FVECTOR vtw[4] = {
        { -4.0, -0.5, +4.0, +1.0 },
        { +4.0, -0.5, +4.0, +1.0 },
        { -4.0, -0.5, -4.0, +1.0 },
        { +4.0, -0.5, -4.0, +1.0 }
    };

    clpx2 = 0xfd00;
    clpy2 = 0xfd00;
    clpz2 = 0x0fffffff;

    n = 0;

    add = 0.12f;

    for (j = 0; j < 48; j++)
    {
        if (rs[j].alp != 0x0)
        {
            n++;
        }
    }

    if (n != 0)
    {
        for (j = 0, n = 0; j < 48; j++)
        {
            if (rs[j].alp != 0)
            {
                sceVu0UnitMatrix(wlm);
                if (rs[j].rot[3] != 1.0f)
                {
                    wlm[0][0] = wlm[2][2] = rs[j].scl * 25.0f;
                }
                else
                {
                    wlm[0][0] = wlm[2][2] = rs[j].mscl * 25.0f;
                }
                wlm[1][1] = 25.0f;

                sceVu0RotMatrixX(wlm, wlm, rs[j].rot[0]);
                sceVu0RotMatrixY(wlm, wlm, rs[j].rot[1]);
                sceVu0TransMatrix(wlm, wlm, rs[j].pos);
                sceVu0MulMatrix(slm, SgWSMtx, wlm);
                sceVu0RotTransPersN(vtiw[j], slm, vtw, 4, 1);

                clip[j] = 0;

                for (i = 0; i < 4; i++)
                {
                    if ((vtiw[j][i][0] >= 0 && vtiw[j][i][0] < 0x300) || vtiw[j][i][0] > clpx2)
                    {
                        clip[j]++;
                    }

                    if ((vtiw[j][i][1] >= 0 && vtiw[j][i][1] < 0x300) || vtiw[j][i][1] > clpy2)
                    {
                        clip[j]++;
                    }

                    if (vtiw[j][i][2] == 0 || vtiw[j][i][2] > clpz2)
                    {
                        clip[j]++;
                    }
                }

                if (clip[j] != 0)
                {
                    if (stop_effects == 0)
                    {
                        if (rs[j].mscl > rs[j].scl + add * rs[j].spd)
                        {
                            rs[j].alp = (32.0f - (rs[j].scl * 32.0f) / rs[j].mscl);
                            rs[j].scl += add * rs[j].spd;
                        }
                        else
                        {
                            rs[j].scl = rs[j].mscl;
                            rs[j].alp = 0;
                        }
                    }
                }
                else
                {
#ifdef __vita__
                    if (!mikupan_hidden_game_tick)
#endif
                    {
                        sceVu0MulMatrix(fslm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);
                        sceVu0RotTransPersNF(fvec[j], fslm, vtw, 4, 0);
                    }
                    n++;
                }
            }
        }

        if (n != 0)
        {
#ifndef __vita__
            Reserve2DPacket(0x1000);

            bak = ndpkt;

            pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

            pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(5, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
            pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

            pbuf[ndpkt].ul64[0] = 0;
            pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
            pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
            pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
            pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
            pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;
#endif
            for (j = 0; j < 48; j++)
            {
#ifdef __vita__
                if (mikupan_hidden_game_tick)
                    break;
#endif
                if (rs[j].alp != 0)
                {
                    if (clip[j] == 0)
                    {
#ifndef __vita__
                        pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
                        pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;
#endif
                        if (rs[j].rot[3] > 1.0f)
                        {
                            tx0 = effdat[monochrome_mode + 0x2e].tex0;
                        }
                        else if (rs[j].rot[3] > 0.0f)
                        {
                            tx0 = effdat[monochrome_mode + 4].tex0;
                        }
                        else
                        {
                            tx0 = effdat[monochrome_mode + 2].tex0;
                        }

#ifndef __vita__
                        pbuf[ndpkt].ul64[0] = tx0;
                        pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

                        pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, 92, SCE_GIF_PACKED, 3);
                        pbuf[ndpkt++].ul64[1] = 0 \
                            | SCE_GS_ST    << (4 * 0)
                            | SCE_GS_RGBAQ << (4 * 1)
                            | SCE_GS_XYZF2 << (4 * 2);
#endif
                        {
                            static const int fan[6] = {0, 1, 2, 1, 3, 2};
                            float render_buffer[6][12];
                            float cr = MikuPan_ConvertScaleColor(rs[j].r);
                            float cg = MikuPan_ConvertScaleColor(rs[j].g);
                            float cb = MikuPan_ConvertScaleColor(rs[j].b);
                            float ca = MikuPan_ConvertScaleColor(rs[j].alp);

                            for (i = 0; i < 6; i++)
                            {
                                int v = fan[i];

                                render_buffer[i][0] = v % 2 ? 0.98f : 0.02f;
                                render_buffer[i][1] = v / 2 ? 0.98f : 0.02f;
                                render_buffer[i][2] = 0.0f;
                                render_buffer[i][3] = 0.0f;
                                render_buffer[i][4] = cr;
                                render_buffer[i][5] = cg;
                                render_buffer[i][6] = cb;
                                render_buffer[i][7] = ca;
                                render_buffer[i][8] = fvec[j][v][0];
                                render_buffer[i][9] = fvec[j][v][1];
                                render_buffer[i][10] = fvec[j][v][2];
                                render_buffer[i][11] = 1.0f;
                            }

                            MikuPan_RenderTexturedTriangles3DWithState(
                                (sceGsTex0 *)&tx0, &render_buffer[0][0], 6, 0, MIKUPAN_GPU_BLEND_NORMAL);
                        }

#ifndef __vita__
                        for (i = 0;  i < 4; i++)
                        {
                            q = (1.0f / vtiw[j][i][3]);

                            pbuf[ndpkt].fl32[0] = q * (i % 2 ? 0.98f : 0.02f);
                            pbuf[ndpkt].fl32[1] = q * (i / 2 ? 0.98f : 0.02f);
                            pbuf[ndpkt].fl32[2] = q;
                            pbuf[ndpkt++].fl32[3] = 0;

                            pbuf[ndpkt].ui32[0] = rs[j].r;
                            pbuf[ndpkt].ui32[1] = rs[j].g;
                            pbuf[ndpkt].ui32[2] = rs[j].b;
                            pbuf[ndpkt++].ui32[3] = rs[j].alp;

                            pbuf[ndpkt].ui32[0] = vtiw[j][i][0];
                            pbuf[ndpkt].ui32[1] = vtiw[j][i][1];
                            pbuf[ndpkt].ui32[2] = vtiw[j][i][2] * 16;
                            pbuf[ndpkt++].ui32[3] = i > 1 ? 0 : 0x8000;
                        }
#endif
                    }
                }
            }

#ifndef __vita__
            pbuf[bak].ui32[0] = ndpkt + DMAend - bak - 1;
#endif

            if (stop_effects == 0)
            {
                for (j = 0; j < 48; j++)
                {
                    if (rs[j].mscl > rs[j].scl + add * rs[j].spd)
                    {
                        rs[j].alp = (32.0f - (rs[j].scl * 32.0f) / rs[j].mscl);
                        rs[j].scl += add * rs[j].spd;
                    }
                    else
                    {
                        rs[j].scl = rs[j].mscl;
                        rs[j].alp = 0x0;
                    }
                }
            }
        }
    }
}

// Axis-aligned halo sprites share X within a column and Y within a row.
static void EffectDrawHalo(const SPRT_DAT &sprite, float x0, float y0, float x1, float y1,
                           float z, u_long gs_alpha, u_char r, u_char g, u_char b, u_char a)
{
    sceGsTex0 tex;
    std::memcpy(&tex, &sprite.tex0, sizeof(tex));
    const float tw = (float)(1 << tex.TW), th = (float)(1 << tex.TH);
    const float u[] = {0.5f / tw, (sprite.w - 0.5f) / tw};
    const float v[] = {0.5f / th, (sprite.h - 0.5f) / th};
    const float w = (float)MikuPan_GetWindowWidth(), h = (float)MikuPan_GetWindowHeight();
    float corner[2][2], vertices[4][12];
    MikuPan_ConvertPs2GSCoordToNDC(corner[0], w, h, x0, y0);
    MikuPan_ConvertPs2GSCoordToNDC(corner[1], w, h, x1, y1);
    const float cr = MikuPan_ConvertOverbrightColor(r), cg = MikuPan_ConvertOverbrightColor(g);
    const float cb = MikuPan_ConvertOverbrightColor(b), ca = MikuPan_ConvertScaleColor(a);
    for (int i = 0; i < 4; ++i)
    {
        const sceVu0FVECTOR pos = {corner[i & 1][0], corner[i >> 1][1], z, 1.0f};
        EffectWriteTexturedVertex(vertices[i], u[i & 1], v[i >> 1],
                                  cr, cg, cb, ca, pos);
    }
    MikuPan_RenderSprite3DWithStateGSAlpha(&tex, &vertices[0][0], gs_alpha);
}
void SetEffSQTex(int n, const float *v, float w, float h, u_char r, u_char g, u_char b, u_char a)
{
    if (!a) return;
    if (monochrome_mode) r = g = b = (r + g + b) / 3;
    const u_long blend = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD,
                                             SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    EffectDrawHalo(effdat[n], v[0] - w, v[1] - h * 0.5f, v[0] + w, v[1] + h * 0.5f,
                   v[2], blend, r, g, b, a);
}

void SetEffSQITex(int n, int *v, float depth_z, int tp, float w, float h, u_char r, u_char g, u_char b, u_char a)
{
    if (!a) return;
    if (monochrome_mode) r = g = b = (r + g + b) / 3;
    // Bit 0 masks depth writes (always disabled here). Fire halos add Cs * As + Cd.
    const u_long blend = SCE_GS_SET_ALPHA_1(
        SCE_GS_ALPHA_CS, (tp & 2) ? SCE_GS_ALPHA_ZERO : SCE_GS_ALPHA_CD,
        SCE_GS_ALPHA_AS, (tp & 4) ? SCE_GS_ALPHA_ZERO : SCE_GS_ALPHA_CD, 0);
    const int dx = (int)(w * 16.0f), dy = (int)(h * 8.0f);
    EffectDrawHalo(effdat[n], (v[0] - dx) / 16.0f, (v[1] - dy) / 16.0f,
                   (v[0] + dx) / 16.0f, (v[1] + dy) / 16.0f, depth_z, blend, r, g, b, a);
}

void* CallFire(void *pos, u_char r, u_char g, u_char b, float scale)
{
    static float rate = 1.0f;
    return SetTorchEffect(2, 1, pos, &rate, &rate);
}

void* CallFire2(void *pos, u_char r, u_char g, u_char b, float scl, u_char r2, u_char g2, u_char b2, float scl2)
{
    return SetFireEffect(2, 3, pos, r, g, b, scl, r2, g2, b2, scl2);
}

void* CallFire3(void *pos, int type, u_char r, u_char g, u_char b, float scl, u_char r2, u_char g2, u_char b2, float scl2)
{
    return SetFireEffect(2, type ? 0 : 3, pos, r, g, b, scl, r2, g2, b2, scl2);
}

void SubFire1(EFFECT_CONT *ec)
{
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FMATRIX fslm;
    sceVu0IVECTOR ipos;
    sceVu0FVECTOR fpos;
    sceVu0IVECTOR ivec[4];
    sceVu0FVECTOR fvec[4];
    sceVu0FVECTOR vpos;
    sceVu0FVECTOR vtw[4];
    sceVu0FVECTOR wpos[4] = {
        { -2.0f, +8.0f, +0.0f, +1.0f },
        { +2.0f, +8.0f, +0.0f, +1.0f },
        { -2.0f, +0.0f, +0.0f, +1.0f },
        { +2.0f, +0.0f, +0.0f, +1.0f }
    };
    static int pat = 0;
    static int rnbk = 0;
    static float scw = 1.0f;
    static float sch = 1.0f;
    u_long tx0;
    float msc;
    float msch;
    float f;
    float rot_x;
    float rot_y;
    int i;
    int n;
    int rn;
    int tw;
    int th;
    int w;
    int wpat;
    u_char mr;
    u_char mg;
    u_char mb;
    u_char mrh;
    u_char mgh;
    u_char mbh;
    float arate;
    float wscw;
    float wsch;
    DRAW_ENV de = {
        .tex1 = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0),
        .alpha = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0),
        .zbuf = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1),
        .test = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL),
        .clamp = SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0),
        .prim = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, SCE_GS_SET_PRIM(SCE_GS_PRIM_TRISTRIP, 0, 1, 0, 1, 0, 0, 0, 0), SCE_GIF_PACKED, 3),
    };
    int mm; // not in STAB

    if (monochrome_mode != 0)
    {
        mg = (ec->dat.uc8[2] + ec->dat.uc8[3] + ec->dat.uc8[4]) / 3;
        mb = mg;
        mr = mg;
    }
    else
    {
        mr = ec->dat.uc8[2];
        mg = ec->dat.uc8[3];
        mb = ec->dat.uc8[4];
    }

    msc = ec->dat.fl32[2];

    mrh = ec->dat.uc8[5];
    mgh = ec->dat.uc8[6];
    mbh = ec->dat.uc8[7];

    msch = ec->dat.fl32[3];

    if (ec->dat.uc8[1] & 1)
    {
        wpat = pat;
        wscw = scw;
        wsch = sch;
    }
    else
    {
        wpat = ec->cnt;
        wscw = ec->fw[1];
        wsch = ec->fw[2];
    }

    arate = ec->fw[0];

    switch (ec->flow)
    {
    case 0:
        wpat = 0;
        wscw = 1.0f;
        wsch = 1.0f;

        ec->flow = 1;
    break;
    case 1:
        wscw += 9.0f;
        wsch += 12.0f;

        if (wpat >= 6)
        {
            ec->flow = 2;
        }
    break;
    case 2:
        f = 4.0f;
        wsch = wsch - f <= 25.0f ? 25.0f : wsch - f;
        wscw = wscw - f <= 25.0f ? 25.0f : wscw - f;

        if (wsch <= 25.0f && wscw <= 25.0f)
        {
            ec->flow = 3;
        }
    break;
    case 3:
        wscw = 25.0f;
        wsch = 25.0f;
    break;
    }

    if (stop_effects == 0)
    {
        wpat++;
    }

    n = 7;
    mm = monochrome_mode + 32; // mm is not in STAB!
    i = ((wpat / 3) % n) * 2 + mm; // mm is not in STAB!

    tx0 = effdat[i].tex0;

    tw = effdat[i].w * 16;
    th = effdat[i].h * 16;

    Vu0CopyVector(vpos, ec->pnt[0]);
    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);
    sceVu0UnitMatrix(wlm);

    wlm[0][0] = wlm[2][2] = wscw * msc;
    wlm[1][1] = wsch * msc;

    sceVu0RotMatrixX(wlm, wlm, PI);
    sceVu0RotMatrixY(wlm, wlm, rot_y);
    sceVu0TransMatrix(wlm, wlm, vpos);

    sceVu0MulMatrix(fslm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);

    // Only the GL projection gates the flicker RNG. The two opposite
    // GS corners are used solely to size and place the visible halos.
    sceVu0RotTransPersNF(fvec, fslm, wpos, 4, 0);
    w = MikuPan_IsVisibleOnScreen(fvec);

    if (w == 0)
    {
        if (stop_effects == 0)
        {
            rnbk = rn = (int)(vu0Rand() * 8.0f);
        }
        else
        {
            rn = rnbk;
        }

#ifdef __vita__
        if (mikupan_hidden_game_tick)
            w = 1;
#endif
    }

    if (w == 0)
    {
        sceVu0MulMatrix(slm, SgWSMtx, wlm);
        sceVu0RotTransPers(ivec[0], slm, wpos[0], 0);
        sceVu0RotTransPers(ivec[3], slm, wpos[3], 0);
        ipos[0] = (ivec[0][0] + ivec[3][0]) / 2;
        ipos[1] = (ivec[0][1] - ivec[3][1]) * 0.3f + ivec[3][1];
        ipos[2] = ec->z;
        ipos[3] = 0;

        fpos[0] = (fvec[0][0] + fvec[3][0]) / 2;
        fpos[1] = (fvec[0][1] - fvec[3][1]) * 0.3f + fvec[3][1];
        fpos[2] = fvec[3][2];
        fpos[3] = 0;

        f = (((ivec[3][1] - ivec[0][1]) / 2) < ((ivec[3][0] - ivec[0][0]) / 2) ? ((ivec[3][0] - ivec[0][0]) / 2) : ((ivec[3][1] - ivec[0][1]) / 2)) * 0.0625f;

        SetEffSQITex(monochrome_mode + 0x16, ipos, fpos[2], 3, f * msch, f * msch, mrh, mgh, mbh, ((int)(rn / 2) + 5) * arate);
        SetEffSQITex(monochrome_mode + 0x16, ipos, fpos[2], 3, f * msch * 0.5f, f * msch * 0.5f, mrh, mgh, mbh, (rn + 2) * arate);

#ifdef __vita__
        float vertices[4][12];
        for (i = 0; i < 4; ++i)
        {
            const sceVu0FVECTOR pos = {fvec[i][0], fvec[i][1], fvec[0][2], 1.0f};
            EffectWriteTexturedVertex(vertices[i], (float)(i % 2 ? tw - 8 : 8) / tw,
                (float)(i / 2 ? th - 8 : 8) / th, mr / 128.0f, mg / 128.0f,
                mb / 128.0f, (arate * 96.0f) / 128.0f, pos);
        }
        MikuPan_RenderSprite3DWithState((sceGsTex0 *)&tx0, &vertices[0][0], MIKUPAN_GPU_BLEND_ADDITIVE);
#else
        Reserve2DPacket(0x1000);

        pbuf[ndpkt].ul128 = u_long128_from_u64(0);

        pbuf[ndpkt++].ui32[0] = DMAend | 20;

        pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(6, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
        pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

        pbuf[ndpkt].ul64[0] = 0;
        pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

        pbuf[ndpkt].ul64[0] = tx0;
        pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
        pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
        pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_ZERO, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
        pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
        pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

        pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, 348, SCE_GIF_PACKED, 3);
        pbuf[ndpkt++].ul64[1] = 0 \
            | SCE_GS_RGBAQ << (4 * 0)
            | SCE_GS_UV    << (4 * 1)
            | SCE_GS_XYZF2 << (4 * 2);

        float* buf = (float*)&pbuf[ndpkt];

        for (i = 0; i < 4; i++)
        {
            pbuf[ndpkt].fl32[0] = (float)(i % 2 ? tw - 8 : 8) / (float)tw;
            pbuf[ndpkt].fl32[1] = (float)(i / 2 ? th - 8 : 8) / (float)th;
            pbuf[ndpkt].fl32[2] = 0;
            pbuf[ndpkt++].fl32[3] = 0;

            pbuf[ndpkt].fl32[0] = (float)mr/128.0f;
            pbuf[ndpkt].fl32[1] = (float)mg/128.0f;
            pbuf[ndpkt].fl32[2] = (float)mb/128.0f;
            pbuf[ndpkt++].fl32[3] = (arate * 96.0f)/128.0f;

            pbuf[ndpkt].fl32[0] = fvec[i][0];
            pbuf[ndpkt].fl32[1] = fvec[i][1];
            pbuf[ndpkt].fl32[2] = fvec[0][2];
            pbuf[ndpkt++].fl32[3] = 1.0f;
        }

        MikuPan_RenderSprite3DWithState((sceGsTex0*)&tx0, buf, MIKUPAN_GPU_BLEND_ADDITIVE);
#endif

        //for (i = 0; i < 4; i++)
        //{
        //    pbuf[ndpkt].ui32[0] = mr;
        //    pbuf[ndpkt].ui32[1] = mg;
        //    pbuf[ndpkt].ui32[2] = mb;
        //    pbuf[ndpkt++].ui32[3] = arate * 96.0f;
        //    pbuf[ndpkt].ui32[0] = i % 2 ? tw - 8 : 8;
        //    pbuf[ndpkt].ui32[1] = i / 2 ? th - 8 : 8;
        //    pbuf[ndpkt].ui32[2] = 0;
        //    pbuf[ndpkt++].ui32[3] = 0;
        //    pbuf[ndpkt].ui32[0] = ivec[i][0];
        //    pbuf[ndpkt].ui32[1] = ivec[i][1];
        //    pbuf[ndpkt].ui32[2] = ec->z;
        //    pbuf[ndpkt++].ui32[3] = i > 1 ? 0 : 0x8000;
        //}
    }

    if (ec->dat.uc8[1] & 1)
    {
        pat = wpat;
        scw = wscw;
        sch = wsch;

        ResetEffects(ec);
    }
    else
    {
        ec->cnt = wpat;
        ec->fw[1] = wscw;
        ec->fw[2] = wsch;
    }
}
void SetFire(EFFECT_CONT *ec)
{
    static float alp = 1.0f;

    ec->fw[0] = 1.0f;

    if (ec->flow == 3)
    {
        SubFire1(ec);
    }
    else
    {
        SubRDFire(ec);
    }
}

void SetFire2(EFFECT_CONT *ec)
{
    SubFire1(ec);
}

void SetHalo(EFFECT_CONT *ec)
{
    SubHalo((float *)ec->pnt[0], ec->dat.uc8[2], ec->dat.uc8[6], ec->z, ec->dat.uc8[3], ec->dat.uc8[4], ec->dat.uc8[5], 0x64, ec->dat.fl32[2]);

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void SubHalo(float *p, int type, int textp, u_int z, u_char r, u_char g, u_char b, u_char alp, float sc)
{
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FMATRIX fslm;
    sceVu0IVECTOR ipos;
    sceVu0FVECTOR fpos;
    sceVu0IVECTOR ivec[4];
    sceVu0FVECTOR fvec[4];
    sceVu0FVECTOR vpos;
    sceVu0FVECTOR vtw[4];
    sceVu0FVECTOR wpos[4] = {
        {-4.0f, +4.0f, 0.0f, 1.0f},
        {+4.0f, +4.0f, 0.0f, 1.0f},
        {-4.0f, -4.0f, 0.0f, 1.0f},
        {+4.0f, -4.0f, 0.0f, 1.0f},
    };
    static int rnbk = 0;
    static float scw = 25.0f;
    static float sch = 25.0f;
    float f;
    float rot_x;
    float rot_y;
    int i;
    int rn;
    int w;
    int n;

    Vu0CopyVector(vpos, p);
    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);
    sceVu0UnitMatrix(wlm);

    wlm[0][0] = wlm[2][2] = scw * sc;
    wlm[1][1] = sch * sc;

    sceVu0RotMatrixX(wlm, wlm, rot_x);
    sceVu0RotMatrixY(wlm, wlm, rot_y);
    sceVu0TransMatrix(wlm, wlm, vpos);
    sceVu0MulMatrix(slm, SgWSMtx, wlm);

    w = 0;

    for (i = 0; i < 4; i++)
    {
        sceVu0RotTransPers(ivec[i], slm, wpos[i], 0);

        if (0x5000 < ivec[i][0] - 0x5800U)
        {
            w = 1;
        }

        if (0x1c00 < ivec[i][1] - 0x7200U)
        {
            w = 1;
        }

        if (0xffff00 < ivec[i][2] - 0xffU)
        {
            w = 1;
        }
    }

    if (!w)
    {
        ipos[0] = (ivec[0][0] + ivec[3][0]) / 2;
        ipos[1] = (ivec[0][1] + ivec[3][1]) / 2;
        ipos[2] = (ivec[0][2] + ivec[3][2]) / 2;
        ipos[3] = 0;

        n = (((ivec[3][1] - ivec[0][1]) / 2) < ((ivec[3][0] - ivec[0][0]) / 2) ? ((ivec[3][0] - ivec[0][0]) / 2) : ((ivec[3][1] - ivec[0][1]) / 2));
        f = n * 0.0625f;

        if (stop_effects == 0)
        {
            if ((type & 1) == 0)
            {
                n = vu0Rand() * 9.0f;
                rnbk = rn = n;
            }
            else
            {
                n = (int)(vu0Rand() * 6.0f + 3.0f);
                rnbk = rn = n;
            }
        }
        else
        {
            rn = rnbk;
        }

#ifdef __vita__
        if (mikupan_hidden_game_tick)
            return;
#endif
        sceVu0MulMatrix(fslm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);
        sceVu0RotTransPersF(fvec[0], fslm, wpos[0], 0);
        sceVu0RotTransPersF(fvec[3], fslm, wpos[3], 0);
        fpos[2] = (fvec[0][2] + fvec[3][2]) / 2;
        SetEffSQITex((textp * 2 + 0x16) + monochrome_mode, ipos, fpos[2], 1, f * 2, f * 2, r, g, b, ((int)((rn / 2 + 7) * alp) / 100));
        SetEffSQITex((textp * 2 + 0x16) + monochrome_mode, ipos, fpos[2], 1, f, f, r, g, b, ((int)((rn + 3) * alp) / 100));
    }
}

void InitHeatHaze()
{
    int i;

    for (i = 0; i < 3; i++)
    {
        if (ene_particle[i].flag & 0x80)
        {
            ene_particle[i].flag &= 0x7f;
        }
        else
        {
            ene_particle[i].flag = 0;
        }
    }

    for (i = 0; i < 1; i++)
    {
        if (amu_particle[i].flag & 0x80)
        {
            amu_particle[i].flag &= 0x7f;
        }
        else
        {
            amu_particle[i].flag = 0;
        }
    }

    for (i = 0; i < 5; i++)
    {
        if (torch_particle[i].flag & 0x80)
        {
            torch_particle[i].flag &= 0x7f;
        }
        else
        {
            torch_particle[i].flag = 0;
        }
    }

    for (i = 0; i < 4; i++)
    {
        if (smoke_particle[i].flag & 0x80)
        {
            smoke_particle[i].flag &= 0x7f;
        }
        else
        {
            smoke_particle[i].flag = 0;
        }
    }
}

#ifdef __vita__
// A fan has five vertices but only three distinct x and y coordinates.
// Use the original GS -> screen -> NDC order and one viewport per draw.
struct AuraViewport
{
    float w, h, ox, oy, scale;

    void init(int width, int height)
    {
        w = (float)width;
        h = (float)height;
        float vw, vh;
        MikuPan_GetPS2Viewport(width, height, &ox, &oy, &vw, &vh, &scale);
    }

    struct Axis { float uv, source, ndc; };

    Axis x(float gs, float warp) const
    {
        const float u = gs - 1728.0f;
        const float px = ox + u * scale;
        return {u / 1024.0f, ((gs + warp) - 1728.0f) / 1024.0f,
                (px / w) * 2.0f - 1.0f};
    }

    Axis y(float gs) const
    {
        const float v = gs - 1936.0f;
        const float py = oy + (v * 2.0f) * scale;
        return {v / 256.0f, v / 256.0f, 1.0f - (py / h) * 2.0f};
    }

    void fan(float (*out)[12], const float *center, const float *radius,
             float warp, float z, const float *color) const
    {
        const float r = EffectClampColor((int)color[0]) / 128.0f;
        const float g = EffectClampColor((int)color[1]) / 128.0f;
        const float b = EffectClampColor((int)color[2]) / 128.0f;
        const float a = EffectClampColor((int)color[3]) / 128.0f;
        const Axis cx = x(center[0], warp);
        const Axis cy = y(center[1]);

        auto write = [&](int i, Axis u, Axis v, float alpha) {
            float *p = out[i];
            p[0] = u.source; p[1] = v.source;
            p[2] = u.uv; p[3] = v.uv;
            p[4] = r; p[5] = g; p[6] = b; p[7] = alpha;
            p[8] = u.ndc; p[9] = v.ndc; p[10] = z; p[11] = 1.0f;
        };
        write(0, cx, cy, a);
        write(1, cx, y(center[1] - radius[1]), 0.0f);
        write(2, x(center[0] + radius[0], warp), cy, 0.0f);
        write(3, cx, y(center[1] + radius[1]), 0.0f);
        write(4, x(center[0] - radius[0], warp), cy, 0.0f);
    }
};
#endif

int draw_distortion_particles(sceVu0FMATRIX *local_screen,
                              sceVu0FMATRIX *local_clip,
                              sceVu0FMATRIX *gl_local_clip, int fr,
                              int t_particles, void *particles,
                              int size_of_particle, float psize,
                              float distortion_amount, int type)
{
#ifdef __vita__
    // Ghost aura only. Leave unrelated heat haze and item particles running.
    if ((type == 10 || type == 11) && MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_GHOST))
        return 0;
#endif
    int i;
    int n;
    int num;
    u_long *d;
    u_long areg;
    u_long treg;
    float y_correction = 0.0f;
    float rr;
    float gg;
    float bb;
    sceVu0FVECTOR warp_add = { distortion_amount + y_correction, 0.0f, 0.0f, 0.0f };
    sceVu0FVECTOR particle_size = { psize, psize * 0.5f, 0.0f, 0.0f };
    sceVu0FVECTOR *p;
    u_long distortion_tex0;
    int dtex;
    sceVu0FVECTOR st_add = { -1728.0f, -1936.0f, 0.0f, 0.0f };
    sceVu0FVECTOR st_scale = { 1.0 / 1024.0f, 1.0f / 256.0f, 0.0f, 0.0f };
    unsigned int clip_flags;
    float window_w;
    float window_h;
    int render_vertices;
    int depth_mode;
    MikuPan_GPUBlendMode blend_mode;
    int can_render_gl;
    static float textured_render_buffer[DISTORTION_PARTICLE_MAX_VERTICES][12];
    static float untextured_render_buffer[DISTORTION_PARTICLE_MAX_VERTICES][8];

    (void)fr;
    p = (sceVu0FVECTOR *)particles;
    const int width = MikuPan_GetWindowWidth();
    const int height = MikuPan_GetWindowHeight();
    window_w = (float)width;
    window_h = (float)height;
    render_vertices = 0;
    depth_mode = MIKUPAN_DEPTH_LEQUAL;
    blend_mode = type != 13 ? MIKUPAN_GPU_BLEND_ADDITIVE
                            : MIKUPAN_GPU_BLEND_NORMAL;
    can_render_gl = window_w > 0.0f && window_h > 0.0f;
    distortion_tex0 = SCE_GS_SET_TEX0_1(0x1a40, 10, SCE_GS_PSMCT32, 10, 8, 0, SCE_GS_MODULATE, 0, SCE_GS_PSMCT32, 0, 0, 0);

    switch (type)
    {
        case 9:
        case 10:
        case 11:
            dtex = 1;
            break;
        case 8:
        case 12:
        case 13:
        default:
            dtex = 0;
            break;
    }

    if (dtex != 0)
    {
        switch (type)
        {
            case 8:
            case 9:
            case 10:
            case 11:
            case 12:
            case 13:
                EffectSubMarkLiveFramebufferCopy(0x1a40);
                break;
        }
    }

    switch (type)
    {
        case 9:
            depth_mode = MIKUPAN_DEPTH_ALWAYS;
            treg = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_ALWAYS, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_ALWAYS);
            break;
        case 8:
        case 10:
        case 11:
        case 12:
        case 13:
            treg = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_ALWAYS, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
            break;
    }

    switch (type)
    {
        case 13:
            areg = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
            break;
        case 8:
        case 9:
        case 10:
            areg = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_ZERO, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
            break;
        case 11:
        case 12:
            areg = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_ZERO, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
            break;
    }

    /* The GS packet is never sent on Vita (sceDmaSend is a no-op): build it
     * only when GL cannot draw. ps2_visible stays 0 otherwise, so the
     * per-particle packet writes below are skipped as well. */
#ifdef __vita__
    const int build_ps2_packet = !can_render_gl;
    const bool aura = type == 10 || type == 11;
    if (aura && mikupan_hidden_game_tick)
    {
        // A hidden game tick is never presented, independently of the draw
        // backend. Preserve the live framebuffer marker above, and count
        // active particles even when clipped: the caller uses this count to
        // decide when to stop.
        int active = 0;
        for (int j = 0; j < t_particles; ++j)
        {
            active += p[1][3] > 0.0f;
            p = (sceVu0FVECTOR *)((u_char *)p + size_of_particle);
        }
        return active;
    }
    AuraViewport viewport;
    if (aura && can_render_gl)
        viewport.init(width, height);
#else
    const int build_ps2_packet = 1;
    const bool aura = false;
#endif

    d = NULL;
    n = 0;

    if (build_ps2_packet)
    {
        Reserve2DPacket(0x1000);

        d = (u_long *)&pbuf[ndpkt];

        d[n++] = DMAend;
        d[n++] = 0;

        d[n++] = SCE_GIF_SET_TAG(6, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
        d[n++] = SCE_GIF_PACKED_AD;

        d[n++] = 0;
        d[n++] = SCE_GS_TEXFLUSH;

        d[n++] = distortion_tex0;
        d[n++] = SCE_GS_TEX0_1;

        d[n++] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
        d[n++] = SCE_GS_TEX1_1;

        d[n++] = treg;
        d[n++] = SCE_GS_TEST_1;

        d[n++] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
        d[n++] = SCE_GS_ZBUF_1;

        d[n++] = areg;
        d[n++] = SCE_GS_ALPHA_1;
    }

    num = 0;

#if EFFECT_OTH_NEON
    EffectMat4Neon gl_clip_neon;
    EffectMat4Neon screen_neon;
    if (can_render_gl)
    {
        EffectMat4NeonLoad(&gl_clip_neon, gl_local_clip);
        EffectMat4NeonLoad(&screen_neon, local_screen);
    }
#endif

    for (i = 0; i < t_particles; i++, p = (sceVu0FVECTOR *)((u_char *)p + size_of_particle))
    {
        if (p[1][3] > 0.0f)
        {
            sceVu0FVECTOR tmp;
            sceVu0FVECTOR ps2_clip_pos;
            sceVu0FVECTOR gl_clip_pos;
            int ps2_visible;
            int gl_visible;
            float gl_z = 0.0f;

            num++;

            rr = p[1][0];
            gg = p[1][1];
            bb = p[1][2];

            if (monochrome_mode != 0)
            {
                p[1][0] = p[1][1] = p[1][2] = (rr + gg + bb) / 3.0f;
            }

            ps2_visible = 0;
#ifdef __vita__
            /* The GS packet is never sent on Vita (sceDmaSend is a no-op), so
             * the PS2 clip test and packet only matter when GL cannot draw. */
            if (!can_render_gl)
#endif
            {
                EffectTransformPoint(ps2_clip_pos, local_clip, p[0]);

                clip_flags = EffectGetClipFlags(ps2_clip_pos);
                ps2_visible = (clip_flags & 0x3f) == 0;
            }

            gl_visible = ps2_visible;

            if (can_render_gl)
            {
#if EFFECT_OTH_NEON
                EffectMat4NeonMulV(&gl_clip_neon, p[0], gl_clip_pos);
#else
                EffectTransformPoint(gl_clip_pos, gl_local_clip, p[0]);
#endif

                gl_visible = (EffectGetClipFlags(gl_clip_pos) & 0x3f) == 0;
                gl_z = gl_clip_pos[3] != 0.0f ? gl_clip_pos[2] / gl_clip_pos[3]
                                              : 0.0f;
            }

            if (ps2_visible || gl_visible)
            {
                sceVu0FVECTOR vf8, vf9, vf14, vf22, vf27;

#if EFFECT_OTH_NEON
                if (can_render_gl)
                    EffectMat4NeonMulV(&screen_neon, p[0], tmp);
                else
#endif
                EffectTransformPoint(tmp, local_screen, p[0]);

                float q = 1.0f / tmp[3];

                tmp[0] *= q;
                tmp[1] *= q;
                tmp[2] *= q;
                tmp[3] *= q;

                vf9[0] = particle_size[0] * q; // __work_vf3[0] * q;
                vf9[1] = particle_size[1] * q; // __work_vf3[1] * q;
                vf9[2] = particle_size[2] * q; // __work_vf3[2] * q; // always 0.0f...

#if defined(__vita__)
                if (!can_render_gl)
#endif
                {
                    vf27[0] = tmp[0] + st_add[0] + warp_add[0];
                    vf27[1] = tmp[1] + st_add[1] + warp_add[1];
                    vf27[2] = tmp[2] + st_add[2] + warp_add[2];
                    vf27[3] = tmp[3] + st_add[3] + warp_add[3];
                }

#ifdef __vita__
                if (aura && gl_visible && can_render_gl &&
                    render_vertices < DISTORTION_PARTICLE_MAX_PARTICLES * 5)
                {
                    viewport.fan(&textured_render_buffer[render_vertices],
                                 tmp, vf9, warp_add[0], gl_z, p[1]);
                    render_vertices += 5;
                }
                else
#endif
                if (!aura && gl_visible && can_render_gl &&
                    render_vertices < DISTORTION_PARTICLE_MAX_VERTICES)
                {
                    static const int fan[DISTORTION_PARTICLE_VERTICES] = {
                        0, 1, 2,
                        0, 2, 3,
                        0, 3, 4,
                        0, 4, 1,
                    };
                    float dst_x[5] = { tmp[0], tmp[0], tmp[0] + vf9[0], tmp[0], tmp[0] - vf9[0] };
                    float dst_y[5] = { tmp[1], tmp[1] - vf9[1], tmp[1], tmp[1] + vf9[1], tmp[1] };
                    float src_x[5] = {
                        dst_x[0] + warp_add[0],
                        dst_x[1] + warp_add[0],
                        dst_x[2] + warp_add[0],
                        dst_x[3] + warp_add[0],
                        dst_x[4] + warp_add[0],
                    };
                    float src_y[5] = {
                        dst_y[0] + warp_add[1],
                        dst_y[1] + warp_add[1],
                        dst_y[2] + warp_add[1],
                        dst_y[3] + warp_add[1],
                        dst_y[4] + warp_add[1],
                    };
                    float cr;
                    float cg;
                    float cb;
                    const u_char alpha_byte = EffectClampColor((int)p[1][3]);
                    const float ca = (type == 10 || type == 11)
                        ? alpha_byte / 128.0f : MikuPan_ConvertScaleColor(alpha_byte);
                    // GS modulation uses 0x80 as unity, leaving room for overbright tint.
                    if (dtex != 0)
                    {
                        cr = MikuPan_ConvertOverbrightColor(EffectClampColor((int)p[1][0]));
                        cg = MikuPan_ConvertOverbrightColor(EffectClampColor((int)p[1][1]));
                        cb = MikuPan_ConvertOverbrightColor(EffectClampColor((int)p[1][2]));
                    }
                    else
                    {
                        cr = MikuPan_ConvertScaleColor(EffectClampColor((int)p[1][0]));
                        cg = MikuPan_ConvertScaleColor(EffectClampColor((int)p[1][1]));
                        cb = MikuPan_ConvertScaleColor(EffectClampColor((int)p[1][2]));
                    }
                    int k;
                    int v;

                    // Feedback modulation and untextured particles use the expanded list.
                    if (dtex != 0)
                    {
                        float corner[5][12];

                        for (v = 0; v < 5; v++)
                        {
                            EffectWriteDistortionTexturedVertex(
                                corner[v],
                                window_w, window_h,
                                dst_x[v], dst_y[v],
                                src_x[v], src_y[v],
                                gl_z,
                                cr, cg, cb, v == 0 ? ca : 0.0f);
                        }

                        for (k = 0; k < DISTORTION_PARTICLE_VERTICES; k++)
                        {
                            memcpy(textured_render_buffer[render_vertices++],
                                   corner[fan[k]], sizeof(corner[0]));
                        }
                    }
                    else
                    {
                        float corner[5][8];

                        for (v = 0; v < 5; v++)
                        {
                            EffectWriteDistortionUntexturedVertex(
                                corner[v],
                                window_w, window_h,
                                dst_x[v], dst_y[v],
                                gl_z,
                                cr, cg, cb, v == 0 ? ca : 0.0f);
                        }

                        for (k = 0; k < DISTORTION_PARTICLE_VERTICES; k++)
                        {
                            memcpy(untextured_render_buffer[render_vertices++],
                                   corner[fan[k]], sizeof(corner[0]));
                        }
                    }
                }

                if (ps2_visible)
                {
                    // These two are promptly overwritten without being used just below...
                    // vf13[0] = MAX(vf27[0] - vf9[0] - ones[0], vf0[0]);
                    // vf13[1] = MAX(vf27[1] - vf9[1] - ones[1], vf0[1]);
                    // vf13[2] = MAX(vf27[2] - vf9[2] - ones[2], vf0[2]);
                    // vf13[3] = MAX(vf27[3] - vf9[3] - ones[3], vf0[3]);

                    // vf14[0] = MIN(vf27[0] + vf9[0] + ones[0], screen_size[0]);
                    // vf14[1] = MIN(vf27[1] + vf9[1] + ones[1], screen_size[1]);
                    // vf14[2] = MIN(vf27[2] + vf9[2] + ones[2], screen_size[2]);
                    // vf14[3] = MIN(vf27[3] + vf9[3] + ones[3], screen_size[3]);

                //                                                    prim 0x4d or 0x5d depending on dtex being 0 or 1
                d[n++] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, (u_long)dtex << 4 | 0x4d, SCE_GIF_PACKED, 14);

                d[n++] = 0 \
                    | (long long)SCE_GS_RGBAQ << (4 * 0)
                    | (long long)SCE_GS_ST    << (4 * 1)
                             | (long long)SCE_GS_XYZF2 << (4 * 2)
                             | (long long)SCE_GS_RGBAQ << (4 * 3)
                             | (long long)SCE_GS_ST    << (4 * 4)
                             | (long long)SCE_GS_XYZF2 << (4 * 5)
                             | (long long)SCE_GS_ST    << (4 * 6)
                             | (long long)SCE_GS_XYZF2 << (4 * 7)
                             | (long long)SCE_GS_ST    << (4 * 8)
                             | (long long)SCE_GS_XYZF2 << (4 * 9)
                             | (long long)SCE_GS_ST    << (4 * 10)
                             | (long long)SCE_GS_XYZF2 << (4 * 11)
                             | (long long)SCE_GS_ST    << (4 * 12)
                             | (long long)SCE_GS_XYZF2 << (4 * 13);

                    //  PACKED RGBAQ is just RGBA, and ST becomes STQ instead

                    // SCE_GS_RGBAQ << (4 * 0)
                    ((sceVu0IVECTOR*)&d[n])[0][0] = (int)p[1][0]; // R
                    ((sceVu0IVECTOR*)&d[n])[0][1] = (int)p[1][1]; // G
                    ((sceVu0IVECTOR*)&d[n])[0][2] = (int)p[1][2]; // B
                    ((sceVu0IVECTOR*)&d[n])[0][3] = (int)p[1][3]; // A

                    // SCE_GS_RGBAQ << (4 * 3)
                    ((sceVu0IVECTOR*)&d[n])[3][0] = (int)p[1][0]; // R
                    ((sceVu0IVECTOR*)&d[n])[3][1] = (int)p[1][1]; // G
                    ((sceVu0IVECTOR*)&d[n])[3][2] = (int)p[1][2]; // B
                    ((sceVu0IVECTOR*)&d[n])[3][3] = 0;            // A

                    vf9[0] = vf9[0];
                    vf22[1] = vf9[1];

                    vf8[0] = vf9[0] * st_scale[0];
                    vf14[1] = vf9[1] * st_scale[1];

                    vf27[0] = vf27[0] * st_scale[0];
                    vf27[1] = vf27[1] * st_scale[1];

                    // SCE_GS_ST    << (4 * 1)
                    ((sceVu0FVECTOR*)&d[n])[1][0] = vf27[0]; // S
                    ((sceVu0FVECTOR*)&d[n])[1][1] = vf27[1]; // T
                    ((sceVu0FVECTOR*)&d[n])[1][2] = 1.0f; // Q

                    // SCE_GS_XYZF2 << (4 * 2)
                    ((sceVu0IVECTOR*)&d[n])[2][0] = FLT_TO_FIX4(tmp[0]); // X
                    ((sceVu0IVECTOR*)&d[n])[2][1] = FLT_TO_FIX4(tmp[1]); // Y
                    ((sceVu0IVECTOR*)&d[n])[2][2] = FLT_TO_FIX4(tmp[2]); // Z
                    ((sceVu0IVECTOR*)&d[n])[2][3] = FLT_TO_FIX4(tmp[3]); // F, is it 0?

                    // SCE_GS_ST    << (4 * 4)
                    ((sceVu0FVECTOR*)&d[n])[4][0] = vf27[0]; // S
                    ((sceVu0FVECTOR*)&d[n])[4][1] = vf27[1] - vf14[1]; // T
                    ((sceVu0FVECTOR*)&d[n])[4][2] = 1.0f; // Q

                    // SCE_GS_XYZF2 << (4 * 5)
                    ((sceVu0IVECTOR*)&d[n])[5][0] = FLT_TO_FIX4(tmp[0]); // X
                    ((sceVu0IVECTOR*)&d[n])[5][1] = FLT_TO_FIX4(tmp[1] - vf22[1]); // Y
                    ((sceVu0IVECTOR*)&d[n])[5][2] = FLT_TO_FIX4(tmp[2]); // Z
                    ((sceVu0IVECTOR*)&d[n])[5][3] = FLT_TO_FIX4(tmp[3]); // F, is it 0?

                    // SCE_GS_ST    << (4 * 6)
                    ((sceVu0FVECTOR*)&d[n])[6][0] = vf27[0] + vf8[0]; // S
                    ((sceVu0FVECTOR*)&d[n])[6][1] = vf27[1]; // T
                    ((sceVu0FVECTOR*)&d[n])[6][2] = 1.0f; // Q

                    // SCE_GS_XYZF2 << (4 * 7)
                    ((sceVu0IVECTOR*)&d[n])[7][0] = FLT_TO_FIX4(tmp[0] + vf9[0]); // X
                    ((sceVu0IVECTOR*)&d[n])[7][1] = FLT_TO_FIX4(tmp[1]); // Y
                    ((sceVu0IVECTOR*)&d[n])[7][2] = FLT_TO_FIX4(tmp[2]); // Z
                    ((sceVu0IVECTOR*)&d[n])[7][3] = FLT_TO_FIX4(tmp[3]); // F, is it 0?

                    // SCE_GS_ST    << (4 * 8)
                    ((sceVu0FVECTOR*)&d[n])[8][0] = vf27[0]; // S
                    ((sceVu0FVECTOR*)&d[n])[8][1] = vf27[1] + vf14[1]; // T
                    ((sceVu0FVECTOR*)&d[n])[8][2] = 1.0f; // Q

                    // SCE_GS_XYZF2 << (4 * 9)
                    ((sceVu0IVECTOR*)&d[n])[9][0] = FLT_TO_FIX4(tmp[0]); // X
                    ((sceVu0IVECTOR*)&d[n])[9][1] = FLT_TO_FIX4(tmp[1] + vf22[1]); // Y
                    ((sceVu0IVECTOR*)&d[n])[9][2] = FLT_TO_FIX4(tmp[2]); // Z
                    ((sceVu0IVECTOR*)&d[n])[9][3] = FLT_TO_FIX4(tmp[3]); // F, is it 0?

                    // SCE_GS_ST    << (4 * 10)
                    ((sceVu0FVECTOR*)&d[n])[10][0] = vf27[0] - vf8[0]; // S
                    ((sceVu0FVECTOR*)&d[n])[10][1] = vf27[1]; // T
                    ((sceVu0FVECTOR*)&d[n])[10][2] = 1.0f; // Q

                    // SCE_GS_XYZF2 << (4 * 11)
                    ((sceVu0IVECTOR*)&d[n])[11][0] = FLT_TO_FIX4(tmp[0] - vf9[0]); // X
                    ((sceVu0IVECTOR*)&d[n])[11][1] = FLT_TO_FIX4(tmp[1]); // Y
                    ((sceVu0IVECTOR*)&d[n])[11][2] = FLT_TO_FIX4(tmp[2]); // Z
                    ((sceVu0IVECTOR*)&d[n])[11][3] = FLT_TO_FIX4(tmp[3]); // F, is it 0?

                    // SCE_GS_ST    << (4 * 12)
                    ((sceVu0FVECTOR*)&d[n])[12][0] = vf27[0]; // S
                    ((sceVu0FVECTOR*)&d[n])[12][1] = vf27[1] - vf14[1]; // T
                    ((sceVu0FVECTOR*)&d[n])[12][2] = 1.0f; // Q

                    // SCE_GS_XYZF2 << (4 * 13)
                    ((sceVu0IVECTOR*)&d[n])[13][0] = FLT_TO_FIX4(tmp[0]); // X
                    ((sceVu0IVECTOR*)&d[n])[13][1] = FLT_TO_FIX4(tmp[1] - vf22[1]); // Y
                    ((sceVu0IVECTOR*)&d[n])[13][2] = FLT_TO_FIX4(tmp[2]); // Z
                    ((sceVu0IVECTOR*)&d[n])[13][3] = FLT_TO_FIX4(tmp[3]); // F, is it 0?

                    n += 14 * 2;
                }
            }

            if (monochrome_mode != 0)
            {
                p[1][0] = rr;
                p[1][1] = gg;
                p[1][2] = bb;
            }
        }
    }

    if (build_ps2_packet)
    {
        d[0] = DMAend + (n - 1) / 2;

        ndpkt = ndpkt + (n + 1) / 2;
    }

    if (render_vertices > 0)
    {
        if (dtex != 0)
        {
            if (type == 9)
            {
                MikuPan_RenderScreenCopyTriangles3DModulate(
                    (sceGsTex0 *)&distortion_tex0,
                    &textured_render_buffer[0][0],
                    render_vertices,
                    depth_mode,
                    blend_mode, true);
            }
            else
            {
                /* Types 10/11: the ghost aura. */
#ifdef __vita__
                MikuPan_RenderGhostAuraFans(
#else
                MikuPan_RenderGhostAuraScreenCopyTriangles3D(
#endif
                    (sceGsTex0 *)&distortion_tex0,
                    &textured_render_buffer[0][0],
                    render_vertices,
                    depth_mode,
                    blend_mode);
            }
        }
        else
        {
            MikuPan_RenderUntexturedTriangles3D(
                &untextured_render_buffer[0][0],
                render_vertices,
                depth_mode,
                blend_mode);
        }
    }

    return num;
}

void add_particle(int type, HEAT_HAZE *hh, float *pos, float *vel, float r, float g, float b, float a)
{
    float oolife;
    PARTICLE *p;

    p = &hh->particles[hh->head];

    set_vect(p->position, pos[0], pos[1], pos[2], 1.0f);
    set_vect(p->velocity, vel[0], vel[1], vel[2], 0.0f);

    oolife = a * (1.0f / hh->blife);

    set_vect(p->color, r, g, b, a);

    p->alp_step = -oolife;
    p->lifetime = hh->blife;

    hh->head = (hh->head + 1) % 200;
}

void update_particles(PARTICLE *prt)
{
    int i;

    for (i = 0; i < 200; i++, prt++)
    {
        if (prt->lifetime)
        {
#if EFFECT_OTH_NEON
            {
                const float32x4_t pos = vld1q_f32(prt->position);
                const float32x4_t sum = vaddq_f32(pos, vld1q_f32(prt->velocity));
                vst1q_f32(prt->position, vsetq_lane_f32(vgetq_lane_f32(pos, 3), sum, 3));
            }
#else
            prt->position[0] += prt->velocity[0];
            prt->position[1] += prt->velocity[1];
            prt->position[2] += prt->velocity[2];
#endif
            prt->color[3] += prt->alp_step;
            prt->velocity[2] += 0.0f;
            prt->lifetime--;
        }
        else
        {
            prt->color[3] = 0.0f;
        }
    }
}

void add_particle2(int type, HEAT_HAZE *hh, float *pos, float *vel, float r, float g, float b, float a)
{
    PARTICLE *p;

    p = &hh->particles[hh->head];

    set_vect(p->position, pos[0], pos[1], pos[2], 1.0f);
    set_vect(p->velocity, vel[0], vel[1], vel[2], 0.0f);

    set_vect(p->color, r, g, b, 0.0f);

    p->alp_step = a;
    p->lifetime = hh->blife;

    hh->head = (hh->head + 1) % 200;
}

/* lifetime and blife are small integers, so the age division has only a few
 * hundred possible results. Cache those exact division results instead of
 * executing a VFP division for every live particle every tick. */
static float EffectParticleAgeScale(int lifetime, int blife)
{
    static int cached_blife = 0;
    static float scale[512];

    if (blife > 0 && blife < 512 && lifetime >= 0 && lifetime <= blife)
    {
        if (cached_blife != blife)
        {
            for (int i = 0; i <= blife; ++i)
            {
                scale[i] = (blife - i) / (float)blife;
            }
            cached_blife = blife;
        }

        return scale[lifetime];
    }

    return (blife - lifetime) / (float)blife;
}

void update_particles2(HEAT_HAZE *hh, float lng, float arate)
{
    int i;
    float a;
    float f;
    float f2;
    float center;

    center = 0.9f;
    f2 = 1.0f - center;

    if (lng > 800.0f)
    {
        a = arate;
    }
    else
    {
        a = lng < 500.0f ? 0.0f : ((lng - 500.0f) / 300.0f) * arate;
    }


    for (i = 0; i < 200; i++)
    {
        PARTICLE *p;

        p = &hh->particles[i];

        if (p->lifetime != 0)
        {
#if EFFECT_OTH_NEON
            {
                const float32x4_t pos = vld1q_f32(p->position);
                const float32x4_t sum = vaddq_f32(pos, vld1q_f32(p->velocity));
                vst1q_f32(p->position, vsetq_lane_f32(vgetq_lane_f32(pos, 3), sum, 3));
            }
#else
            p->position[0] += p->velocity[0];
            p->position[1] += p->velocity[1];
            p->position[2] += p->velocity[2];
#endif

            f = EffectParticleAgeScale(p->lifetime, hh->blife);

            if (f <= center)
            {
                p->color[3] = ((p->alp_step * f) / center) * a;
            }
            else
            {
                p->color[3] =  ((p->alp_step * (1.0f - f)) / f2) * a;
            }
            p->lifetime--;
        }
        else
        {
            p->color[3] = 0.0f;
        }
    }
}

void sceVu0RotCameraMatrix(sceVu0FMATRIX m, float *p, float *zd, float *yd, float *rot)
{
    sceVu0FMATRIX work;
    sceVu0FVECTOR direction;
    sceVu0FVECTOR vertical;
    sceVu0FVECTOR position;

    sceVu0UnitMatrix(work);
    sceVu0RotMatrixX(work, work, rot[0]);
    sceVu0RotMatrixY(work, work, rot[1]);
    sceVu0RotMatrixZ(work, work, rot[2]);
    sceVu0ApplyMatrix(direction, work, zd);
    sceVu0ApplyMatrix(vertical, work, yd);
    sceVu0ApplyMatrix(position, work, p);
    sceVu0CameraMatrix(m, position, direction, vertical);
}

void sceVu0ViewClipMatrix(sceVu0FMATRIX vc, float scrw, float scrh, float scrz, float zmin, float zmax)
{
    sceVu0UnitMatrix(vc);
    vc[0][0] = (scrz + scrz) / scrw;
    vc[1][1] = (scrz + scrz) / scrh;
    vc[2][2] = (zmax + zmin) / (zmax - zmin);
    vc[3][2] = (zmax * -2.0f * zmin) / (zmax - zmin);
    vc[2][3] = 1.0f;
    vc[3][3] = 0.0f;
}

static constexpr float enemy_fire_scale = 3.8f;

static void HeatHazeWorldMatrix(sceVu0FMATRIX world, float *pos, float *pos2)
{
    float rx = 0.0f;
    float rz = 0.0f;
    if (pos2)
        Get2PosRot2(pos2, pos, &rx, &rz);

    sceVu0UnitMatrix(world);
    world[0][0] = world[1][1] = world[2][2] = 25.0f;
    sceVu0RotMatrixX(world, world, rx);
    sceVu0RotMatrixZ(world, world, -rz);
    sceVu0TransMatrix(world, world, pos);
}

// IG2 precedes SetEneFire in IG31. Read the same live fan vertices before
// ContHeatHaze advances them, without emitting particles or consuming RNG.
void SampleEnemyFire(const EFFECT_CONT *fire, const float (*uv)[2], float (*light)[3], int count)
{
    const auto *haze = static_cast<const HEAT_HAZE *>(fire->pnt[3]);
    if (!haze || !fire->pnt[0] || !fire->pnt[2] || camera.fov <= 0.0f ||
        ingame_wrk.mode == INGAME_MODE_MENU || (ingame_wrk.stts & INGAME_STTS_DSP3D_OFF))
        return;

    sceVu0FMATRIX world, local_clip, local_screen;
    HeatHazeWorldMatrix(world, (float *)fire->pnt[0], (float *)fire->pnt[4]);
    sceVu0MulMatrix(local_clip, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), world);
    sceVu0MulMatrix(local_screen, SgWSMtx, world);
    const float size = *(const float *)fire->pnt[2] * enemy_fire_scale / camera.fov;
    float half_w, half_h;
    MikuPan_GetFullScreenHalfExtent(&half_w, &half_h);

    // Bound each row once. Most of the 200 fans touch only a few rows of
    // the warped sheet. Use actual bounds even for clipped or tilted grids.
    constexpr int stride = 17;
    struct Row { float xmin, xmax, ymin, ymax; int end; };
    Row rows[stride];
    float field[stride * stride][2];
    if (count <= 0 || count > stride * stride || size <= 0.0f)
        return;
    for (int start = 0; start < count; start += stride)
    {
        Row& row = rows[start / stride];
        row.end = start + stride < count ? start + stride : count;
        for (int i = start; i < row.end; ++i)
        {
            const float x = (2.0f * uv[i][0] - 1.0f) * half_w;
            const float y = (2.0f * uv[i][1] - 1.0f) * half_h;
            field[i][0] = x;
            field[i][1] = y;
            if (i == start || x < row.xmin) row.xmin = x;
            if (i == start || x > row.xmax) row.xmax = x;
            if (i == start || y < row.ymin) row.ymin = y;
            if (i == start || y > row.ymax) row.ymax = y;
        }
    }
    for (const PARTICLE& particle : haze->particles)
    {
        if (particle.color[3] < 1.0f)
            continue;

        sceVu0FVECTOR clip, projected;
        EffectTransformPoint(clip, &local_clip, particle.position);
        if (clip[3] <= 0.0f || EffectGetClipFlags(clip))
            continue;
        EffectTransformPoint(projected, &local_screen, particle.position);
        if (projected[3] <= 0.0f)
            continue;

        // GS Y is in fields. The half-height fan becomes square in frame pixels.
        const float x = projected[0] / projected[3] - 2048.0f;
        const float y = (projected[1] / projected[3] - 2048.0f) * 2.0f;
        const float inv_radius = projected[3] / size;
        const float alpha = EffectClampColor((int)particle.color[3]) / 128.0f;
        float rgb[3];
        const float gray = (particle.color[0] + particle.color[1] + particle.color[2]) / 3.0f;
        for (int c = 0; c < 3; ++c)
            rgb[c] = EffectClampColor((int)(monochrome_mode ? gray : particle.color[c])) / 128.0f;

        for (int start = 0; start < count; start += stride)
        {
            const Row& row = rows[start / stride];
            if ((row.ymin - y) * inv_radius >= 1.0f || (y - row.ymax) * inv_radius >= 1.0f ||
                (row.xmin - x) * inv_radius >= 1.0f || (x - row.xmax) * inv_radius >= 1.0f)
                continue;

            // Parallelize across vertices only. Each light still receives
            // particle contributions in the original order, one at a time.
            const auto sample = [&](int i) {
                const float dx = field[i][0] - x;
                const float dy = field[i][1] - y;
                const float coverage = 1.0f - (fabsf(dx) + fabsf(dy)) * inv_radius;
                if (coverage > 0.0f)
                    for (int c = 0; c < 3; ++c)
                        light[i][c] += coverage * alpha * rgb[c];
            };
            int i = start;
            for (; i + 4 <= row.end; i += 4)
            {
#if EFFECT_OTH_NEON
                const auto xy = vld2q_f32(field[i]);
                const auto dx = vabsq_f32(vsubq_f32(xy.val[0], vdupq_n_f32(x)));
                const auto dy = vabsq_f32(vsubq_f32(xy.val[1], vdupq_n_f32(y)));
                const auto distance = vmulq_n_f32(vaddq_f32(dx, dy), inv_radius);
                const auto coverage = vsubq_f32(vdupq_n_f32(1.0f), distance);
                const auto inside = vcltq_f32(vdupq_n_f32(0.0f), coverage);
                const auto weight = vmulq_n_f32(coverage, alpha);
                auto sum = vld3q_f32(light[i]);
                for (int c = 0; c < 3; ++c)
                {
                    const auto next = vaddq_f32(sum.val[c], vmulq_n_f32(weight, rgb[c]));
                    sum.val[c] = vbslq_f32(inside, next, sum.val[c]);
                }
                vst3q_f32(light[i], sum);
#else
                for (int lane = 0; lane < 4; ++lane)
                    sample(i + lane);
#endif
            }
            for (; i < row.end; ++i)
                sample(i);
        }
    }
}

void* ContHeatHaze(void *addr, int type, float *pos, float *pos2, int st, float r, float g, float b, float a, float size, float arate)
{
    static float pcnt1;
    static float pcnt2;
    int n1;
    int n2;
    int i;
    float f;
    float fw1;
    float lng;
    float escl;
    sceVu0FVECTOR wpos;
    sceVu0FVECTOR camera_p = {0.0f, 0.0f, -12.0f, 0.0f};
    sceVu0FVECTOR camera_zd = {0.0f, 0.0f, 1.0f, 1.0f};
    sceVu0FVECTOR camera_yd = {0.0f, 1.0f, 0.0f, 1.0f};
    sceVu0FVECTOR camera_rot = {PI, 0.0f, 0.0f, 0.0f};
    sceVu0FVECTOR obj_trans = {0.0f, 0.0f, 0.0f, 0.0f};
    sceVu0FVECTOR obj_rot = {PI/16.0f, 0.0f, 0.0f, 0.0f};
    sceVu0FMATRIX local_clip;
    sceVu0FMATRIX gl_local_clip;
    sceVu0FMATRIX view_clip;
    sceVu0FMATRIX local_world;
    sceVu0FMATRIX world_view;
    sceVu0FMATRIX view_screen;
    sceVu0FMATRIX local_screen;
    sceVu0FMATRIX work;
    sceVu0FVECTOR ppos = {0.0f, 0.0f, 0.0f, 1.0f};
    sceVu0FVECTOR pvel = {0.0f, 0.0f, 0.0f, 0.0f};
    sceVu0FVECTOR rot;
    HEAT_HAZE *hh;

    n1 = 25;
    n2 = 12;

    escl = enemy_fire_scale;

    if (addr == NULL)
    {
        return NULL;
    }

    hh = (HEAT_HAZE *)addr;
    hh->flag |= 0xff;

    if (ingame_wrk.mode == INGAME_MODE_MENU)
    {
        return addr;
    }

    if (type == 0)
    {
        return addr;
    }

#ifdef __vita__
    const int hidden_aura = (type == 10 || type == 11) && mikupan_hidden_game_tick;
#else
    const int hidden_aura = 0;
#endif

    if (init_hhaze != 0)
    {
        pcnt1 = 0.0f;
        pcnt2 = 0.0f;

        for (i = 0; i < 3; i++)
        {
            ene_particle[i].flag = 0;
            ene_particle[i].cnt = 0;
        }

        for (i = 0; i < 1; i++)
        {
            amu_particle[i].flag = 0;
            amu_particle[i].cnt = 0;
        }

        init_hhaze = 0;
    }

    switch (type)
    {
    case 9:
        GetTrgtRot(camera.p, camera.i, rot, 3);
        sceVu0UnitMatrix(work);

        work[0][0] = work[1][1] = work[2][2] = camera.fov * 25.0f;

        sceVu0RotMatrixX(work, work, rot[0]);
        sceVu0RotMatrixY(work, work, rot[1]);
        sceVu0TransMatrix(local_world, work, pos);
        sceVu0MulMatrix(local_screen, SgWSMtx, local_world);
#ifdef __vita__
        if (MikuPan_GetWindowWidth() <= 0 || MikuPan_GetWindowHeight() <= 0)
            sceVu0MulMatrix(local_clip, SgCMtx, local_world);
#else
        sceVu0MulMatrix(local_clip, SgCMtx, local_world);
#endif
        sceVu0MulMatrix(gl_local_clip, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), local_world);
    break;
    case 8:
    case 10:
    case 11: {
        float fx;
        float fy;
        float fz;

        fx = (pos[0] - camera.p[0]) * (pos[0] - camera.p[0]);
        fy = (pos[1] - camera.p[1]) * (pos[1] - camera.p[1]);
        fz = (pos[2] - camera.p[2]) * (pos[2] - camera.p[2]);

        lng = SgSqrtf(fx + fy + fz);

        if (!hidden_aura)
        {
            HeatHazeWorldMatrix(local_world, pos, pos2);
            sceVu0MulMatrix(local_screen, SgWSMtx, local_world);
#ifdef __vita__
            if (MikuPan_GetWindowWidth() <= 0 || MikuPan_GetWindowHeight() <= 0)
                sceVu0MulMatrix(local_clip, SgCMtx, local_world);
#else
            sceVu0MulMatrix(local_clip, SgCMtx, local_world);
#endif
            sceVu0MulMatrix(gl_local_clip, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), local_world);
        }
    } break;
    }

    switch (type)
    {
    case 8:
        Vu0CopyVector(wpos, pos);
        wpos[1] -= 10.0f;

        SubHalo(wpos, 1, 0, 0, 0x28, 0x28, 0x6e, 0x6e, 0.6f);

        hh->disp = draw_distortion_particles(&local_screen, &local_clip, &gl_local_clip, sys_wrk.count % 2, 200, hh->particles, 0x40, (size * escl) / camera.fov, -1.0f, type);
    break;
    case 9:
        Vu0CopyVector(wpos, pos);
        wpos[1] -= 20.0f;

        SubHalo(wpos, 0, 0, 0, 0x30, 0x30, 0xff, (hh->disp * 80.0f) / hh->max, (hh->disp * 0.5f) / hh->max);

        hh->disp = draw_distortion_particles(&local_screen, &local_clip, &gl_local_clip, sys_wrk.count % 2, 200, hh->particles, 0x40, size / camera.fov, -1.0f, type);
    break;
    case 10: {
        float fx;
        float fy;
        float fz;
        float l;
        float rate;

        if (!hidden_aura)
        {
            fx = (pos[0] - camera.p[0]) * (pos[0] - camera.p[0]);
            fy = (pos[1] - camera.p[1]) * (pos[1] - camera.p[1]);
            fz = (pos[2] - camera.p[2]) * (pos[2] - camera.p[2]);

            l = SgSqrtf(fx + fy + fz);

            rate = 600.0f < l ? 2.0f : (l < 300.0f ? 8.0f : ((600.0f - l) * 6.0f) / 300.0f + 2.0f);
            fw1 = SgSinf(pcnt1) * rate;
        }
        else
        {
            fw1 = 0.0f;
        }

        f = vu0Rand() * (PI / 360.0f);
        pcnt1 = pcnt1 + f > PI ? pcnt1 + f - PI2 : pcnt1 + f;

        hh->disp = draw_distortion_particles(&local_screen, &local_clip, &gl_local_clip, sys_wrk.count % 2, 200, hh->particles, 0x40, (size * escl) / camera.fov, fw1, type);
    } break;
    case 11: {
        float fx;
        float fy;
        float fz;
        float l;
        float rate;

        if (!hidden_aura)
        {
            fx = (pos[0] - camera.p[0]) * (pos[0] - camera.p[0]);
            fy = (pos[1] - camera.p[1]) * (pos[1] - camera.p[1]);
            fz = (pos[2] - camera.p[2]) * (pos[2] - camera.p[2]);

            l = SgSqrtf(fx + fy + fz);

            rate = 600.0f < l ? 4.0f : (l < 300.0f ? 12.0f : ((600.0f - l) * 8.0f) / 300.0f + 4.0f);
            fw1 = SgSinf(pcnt1) * rate;
        }
        else
        {
            fw1 = 0.0f;
        }

        f = vu0Rand() * (PI / 180.0f);
        pcnt1 = pcnt1 + f > PI ? pcnt1 + f - PI2 : pcnt1 + f;

        hh->disp = draw_distortion_particles(&local_screen, &local_clip, &gl_local_clip, sys_wrk.count % 2, 200, hh->particles, 0x40, (size * escl) / camera.fov, fw1, type);
    } break;
    }

    if (stop_effects != 0)
    {
        return addr;
    }

    if (st == 0)
    {
        switch (type)
        {
        case 8:
            if ((hh->cnt / n1 % 2) == 0 && (hh->cnt % 2) == 0)
            {
                ppos[0] = (vu0Rand() - 0.5f) * 1.3f;
                ppos[1] = 0.0f;
                ppos[2] = (vu0Rand() - 0.5f) * 1.3f;

                pvel[0] = (vu0Rand() - 0.5f) * 0.01;
                pvel[1] = -(vu0Rand() * 0.04f) - 0.01f;
                pvel[2] = (vu0Rand() - 0.5f) * 0.01;

                add_particle(type, hh, ppos, pvel, r, g, b, a);
            }
        break;
        case 9:
            for (i = 0; i < 1; i++)
            {
                ppos[0] = (vu0Rand() - 0.5f) * 1.3f;
                ppos[1] = 0.0f;
                ppos[2] = (vu0Rand() - 0.5f) * 1.3f;

                pvel[0] = (vu0Rand() - 0.5f) * 0.01f;
                pvel[1] = -(vu0Rand() * 0.02f) - 0.02f;
                pvel[2] = (vu0Rand() - 0.5f) * 0.01f;

                add_particle(type, hh, ppos, pvel, r, g, b, a);
            }
        break;
        case 10:
            if ((hh->cnt % 2) == 0)
            {
                ppos[0] = ((vu0Rand() - 0.5f) * 1.5f) * escl;
                ppos[1] = 0.0f;
                ppos[2] = ((vu0Rand() - 0.5f) * 1.5f) * escl;

                pvel[0] = ((vu0Rand() - 0.5f) * 0.015f) * escl;
                pvel[1] = (-(vu0Rand() * 0.02f) - 0.04f) * escl;
                pvel[2] = ((vu0Rand() - 0.5f) * 0.015f) * escl;

                add_particle2(type, hh, ppos, pvel, r, g, b, a);
            }
        break;
        case 11:
            if ((hh->cnt % 4) == 0)
            {
                ppos[0] = ((vu0Rand() - 0.5f) * 1.5f) * escl;
                ppos[1] = 0.0f;
                ppos[2] = ((vu0Rand() - 0.5f) * 1.5f) * escl;

                pvel[0] = ((vu0Rand() - 0.5f) * 0.01f) * escl;
                pvel[1] = (-(vu0Rand() * 0.02f) - 0.01f) * escl;
                pvel[2] = ((vu0Rand() - 0.5f) * 0.01f) * escl;

                add_particle2(type, hh, ppos, pvel, r, g, b, a);
            }
        break;
        }

        hh->cnt++;
    }

    switch (type)
    {
    case 8:
    case 9:
        {
            if (st != 0)
            {
                update_particles(hh->particles);
                update_particles(hh->particles);
                update_particles(hh->particles);
                update_particles(hh->particles);
            }

            update_particles(hh->particles);
        }
    break;
    case 10:
    case 11:
        {
            if (st == 0)
            {
                update_particles2(hh, lng, arate);
            }
            else
            {
                update_particles2(hh, lng, arate);
                update_particles2(hh, lng, arate);
                update_particles2(hh, lng, arate);
                update_particles2(hh, lng, arate);
                update_particles2(hh, lng, arate);
            }
        }
    }
    return addr;
}

void SetPartInit(HEAT_HAZE *addr, int type, int lifetime)
{
    int j;

    for (j = 0; j < 200; j++)
    {
        PARTICLE *p;

        p = &((HEAT_HAZE *)addr)->particles[j];

        set_vect(p->position, 0.0f, 0.0f, 0.0f, 1.0f);

        p->color[3] = 0.0f;
        p->lifetime = 0;
    }
    addr->head = 0;
    addr->flag = 1;
    addr->cnt = 0;
    addr->disp = 0;

    switch(type)
    {
    case 8:
        addr->max = 100;
        addr->blife = 200;
    break;
    case 12:
        addr->max = lifetime * 2;
        addr->blife = lifetime;
    break;
    case 13:
        addr->max = lifetime / 8;
        addr->blife = lifetime;
    break;
    case 9:
        addr->max = 200;
        addr->blife = lifetime;
    break;
    case 10:
        addr->max = lifetime / 2;
        addr->blife = lifetime;
    break;
    case 11:
        addr->max = 75;
        addr->blife = 300;
    break;
    }
}

void* GetItemPartAddr(void *addr, int type, int lifetime)
{
    return NULL;
}

void* GetEnePartAddr(void *addr, int type, int lifetime)
{
    int i;
    int n;
    void *ret;

    if (addr == NULL)
    {
        ret = NULL;

        i = 0;
        n = 0;

        while (i < 3 && n == 0)
        {
            if (ene_particle[i].flag == 0)
            {
                SetPartInit(&ene_particle[i], type, lifetime);
                ret = &ene_particle[i];
                n = 1;
            }

            i++;
        }
    }
    else
    {
        ret = addr;
    }

    return ret;
}

void* GetAmuPartAddr(void *addr, int type, int lifetime)
{
    int i;
    int n;
    void *ret;

    if (addr == NULL)
    {
        ret = NULL;

        i = 0;
        n = 0;

        while (i < 1 && n == 0)
        {
            if (amu_particle[i].flag == 0)
            {
                SetPartInit(&amu_particle[i], type, lifetime);
                ret = &amu_particle[i];
                n = 1;
            }

            i++;
        }
    }
    else
    {
        ret = addr;
    }

    return ret;
}

void* GetTorchPartAddr(void *addr, int type, int lifetime)
{
    int i;
    int n;
    void *ret;

    if (addr == NULL)
    {
        ret = NULL;

        i = 0;
        n = 0;

        while (i < 5 && n == 0)
        {
            if (torch_particle[i].flag == 0)
            {
                info_log("Set Torch work no = [%d]", i);
                SetPartInit(&torch_particle[i], type, lifetime);
                ret = &torch_particle[i];
                n = 1;
            }

            i++;
        }
    }
    else
    {
        ret = addr;
    }

    return ret;
}

void* GetSmokePartAddr(void *addr, int type, int lifetime)
{
    int i;
    int n;
    void *ret;
    float r;

    if (addr == NULL)
    {
        ret = NULL;

        i = 0;
        n = 0;

        while (i < 4 && n == 0)
        {
            if (smoke_particle[i].flag == 0)
            {
                SetPartInit(&smoke_particle[i], type, lifetime);
                smoke_particle[i].cnt = (int)(vu0Rand() * 360.0f);
                ret = &smoke_particle[i];
                n = 1;
            }

            i++;
        }
    }
    else
    {
        ret = addr;
    }

    return ret;
}

void SetNewItemEffect(NEW_ITEM *nip)
{
    int flow;
    int flg;
    float rot_z;
    float cnt;
    float wait;
    float out;
    float rot_x;
    float rot_y;
    float size;
    sceVu0FVECTOR wpos;
    sceVu0FMATRIX wlm[5];
    DRAW_ENV de = {
        .tex1 = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0),
        .alpha = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0),
        .zbuf = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 0),
        .test = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL),
        .clamp = SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0),
        .prim = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, 84, SCE_GIF_PACKED, 3),
    };

    Vu0CopyVector(wpos, nip->pos);

    flow = nip->flow;
    cnt = nip->cnt;
    rot_z = nip->rot;

    flg = GetCornHitCheck(wpos, 1200.0f);

    if (flg == 0)
    {
        if (stop_effects == 0)
        {
            rot_z = PI < rot_z + DEG2RAD(10.0f/3.0f) ? (rot_z + DEG2RAD(10.0f/3.0f)) - PI2 : rot_z + DEG2RAD(10.0f/3.0f);
        }

        wait = 60.0f;
        out = 30.0f;

        switch (flow)
        {
        case 0:
            cnt = cnt > wait ? wait : cnt;
        break;
        case 1:
            cnt = cnt > out ? out : cnt;
        break;
        case 2:
            cnt = cnt > out ? out : cnt;
        break;
        }
    }
    else
    {
        if (stop_effects == 0)
        {
            rot_z = PI < rot_z + DEG2RAD(5) ? (rot_z + DEG2RAD(5)) - PI2 : rot_z + DEG2RAD(5);
        }

        wait = 10.0f;
        out = 20.0f;

        switch (flow)
        {
        case 0:
            cnt = cnt > wait ? wait : cnt;
        break;
        case 1:
            cnt = cnt > out ? out : cnt;
        break;
        case 2:
            cnt = cnt > out ? out : cnt;
        break;
        }
    }

    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);

    switch (flow)
    {
    case 0:
        size = 0;

        if (wait <= cnt)
        {
            cnt = 0.0f;
            flow = 1;
        }
        else if (stop_effects == 0)
        {
            cnt += 1.0f;
        }
    break;
    case 1:
        size = cnt / out;
        if (out <= cnt)
        {
            cnt = 0.0f;
            flow = 2;
        }
        else if (stop_effects == 0)
        {
            cnt += 1.0f;
        }
    break;
    case 2:
        size = (out - cnt) / out;
        if (out <= cnt)
        {
            cnt = 0.0f;
            flow = 0;
        }
        else if (stop_effects == 0)
        {
            cnt += 1.0f;
        }
    break;
    }

    if (flg == 0)
    {
        sceVu0UnitMatrix(wlm[0]);
        sceVu0RotMatrixX(wlm[0], wlm[0], rot_x);
        sceVu0RotMatrixY(wlm[0], wlm[0], rot_y);
        sceVu0TransMatrix(wlm[0], wlm[0], wpos);

        sceVu0UnitMatrix(wlm[1]);
        sceVu0RotMatrixZ(wlm[1], wlm[1], rot_z);
        sceVu0RotMatrixX(wlm[1], wlm[1], rot_x);
        sceVu0RotMatrixY(wlm[1], wlm[1], rot_y);
        sceVu0TransMatrix(wlm[1], wlm[1], wpos);

        Set3DPosTexure(wlm[1], &de, 0x10, size * 120.0f, size * 120.0f, 0xb4, 0xb4, 0xb4, 0x50);
        Set3DPosTexure(wlm[0], &de, 0x12, 54.0f, 54.0f, 0xb4, 0xb4, 0xb4, size * 48.0f);
    }
    else
    {
        sceVu0UnitMatrix(wlm[0]);
        sceVu0RotMatrixX(wlm[0], wlm[0], rot_x);
        sceVu0RotMatrixY(wlm[0], wlm[0], rot_y);
        sceVu0TransMatrix(wlm[0], wlm[0], wpos);

        sceVu0UnitMatrix(wlm[1]);
        sceVu0RotMatrixZ(wlm[1], wlm[1], rot_z);
        sceVu0RotMatrixX(wlm[1], wlm[1], rot_x);
        sceVu0RotMatrixY(wlm[1], wlm[1], rot_y);
        sceVu0TransMatrix(wlm[1], wlm[1], wpos);

        sceVu0UnitMatrix(wlm[2]);
        sceVu0RotMatrixX(wlm[2], wlm[2], rot_z);
        sceVu0RotMatrixY(wlm[2], wlm[2], DEG2RAD(45));
        sceVu0TransMatrix(wlm[2], wlm[2], wpos);

        sceVu0UnitMatrix(wlm[3]);
        sceVu0RotMatrixY(wlm[3], wlm[3], rot_z);
        sceVu0RotMatrixZ(wlm[3], wlm[3], DEG2RAD(45));
        sceVu0TransMatrix(wlm[3], wlm[3], wpos);

        sceVu0UnitMatrix(wlm[4]);
        sceVu0RotMatrixX(wlm[4], wlm[4], DEG2RAD(45));
        sceVu0RotMatrixZ(wlm[4], wlm[4], rot_z);
        sceVu0TransMatrix(wlm[4], wlm[4], wpos);

        Set3DPosTexure(wlm[1], &de, 0x10, size * 150.0f, size * 150.0f, 0xff, 0xff, 0xff, 0x50);
        Set3DPosTexure(wlm[2], &de, 0x12, 78.0f, 78.0f, 0xf0, 0xf0, 0xff, size * 64);
        Set3DPosTexure(wlm[3], &de, 0x12, 78.0f, 78.0f, 0xf0, 0xff, 0xf0, size * 64);
        Set3DPosTexure(wlm[4], &de, 0x12, 78.0f, 78.0f, 0xff, 0xf0, 0xf0, size * 64);
    }

    nip->flow = flow;
    nip->cnt = cnt;
    nip->rot = rot_z;
}

void CheckItemEffect()
{
    int i;
    int j;
    int n;
    int num;
    // The full array, including the tail after the sentinel, becomes next frame's history.
    int item_heat_num[24] = {};
    int iwn[24];
    int iwo[24];
    sceVu0FVECTOR item_heat_wpos[24];
    static int item_heat_onum[24];
    static int item_heat_use[24];
    static void *item_heat_addr[24];
    static sceVu0FVECTOR item_heat_pos[24];

    if (init_newitem != 0)
    {
        for (i = 0; i < 24; i++)
        {
            item_heat_addr[i] = NULL;
            item_heat_onum[i] = -1;
            item_heat_use[i] = -1;

            ni[i].flow = (u_int)(vu0Rand() * 2.9f);
            ni[i].rot = 0.0f;
            ni[i].cnt = vu0Rand() * 10.0f;
        }

        init_newitem = 0;
    }

    for (i = 0; i < 24; i++)
    {
        iwo[i] = 0;
        iwn[i] = 0;
    }

    i = 0;
    n = 0;
    while (i < 2)
    {
        j = 0;
        // A completely full room has no spare slot for the end marker.
        while (j < 16 && item_dsp_wrk[i][j].item_no != 0xffff)
        {
            if (item_dsp_wrk[i][j].room_id == room_wrk.disp_no[i] &&
                item_dsp_wrk[i][j].disp != 0 && n < 24)
            {
                Vu0CopyVector(item_heat_wpos[n], item_dsp_wrk[i][j].pos);
                item_heat_num[n] = item_dsp_wrk[i][j].item_no;
                n++;
            }

            j++;
        }

        i++;
    }

    if (n < 24)
    {
        item_heat_num[n] = -1;
    }

    i = 0;
    while (i < 24 && item_heat_onum[i] != -1)
    {
        j = 0;
        while (j < 24 && item_heat_num[j] != -1)
        {
            if (item_heat_onum[i] == item_heat_num[j])
            {
                iwo[i] = 1;
                iwn[j] = 1;
            }

            j++;
        }

        i++;
    }

    i = 0;
    num = 0;
    while (i < 24 && item_heat_onum[i] != -1)
    {
        if (iwo[i] == 0 || num >= 16)
        {
            j = 0;
            n = 1;
            while (j < 24 && n)
            {
                if (item_heat_onum[i] == item_heat_use[j])
                {
                    item_heat_use[j] = -1;
                    n = 0;
                }

                j++;
            }
        }
        else
        {
            num++;
        }

        i++;
    }

    i = 0;
    while (i < 24 && item_heat_num[i] != -1)
    {
        if (iwn[i] == 0 && num < 16)
        {
            j = 0;
            n = 1;
            while (j < 24 && n)
            {
                if (item_heat_use[j] == -1)
                {
                    item_heat_use[j] = item_heat_num[i];
                    Vu0CopyVector(item_heat_pos[j], item_heat_wpos[i]);
                    item_heat_addr[j] = NULL;
                    n = 0;

                    ni[j].flow = (u_int)(vu0Rand() * 2.9f);
                    ni[j].rot = 0.0f;
                    ni[j].cnt = vu0Rand() * 10.0f;

                    num++;
                }

                j++;
            }
        }

        i++;
    }

    for (i = 0; i < 24; i++)
    {
        item_heat_onum[i] = item_heat_num[i];
    }

    if (1) // preprocessor variable? or just a new context to define and initialize variables?
    {
        int w;
        sceVu0IVECTOR ivec;
        sceVu0FVECTOR fvec;
        sceVu0FMATRIX local_world;
        sceVu0FMATRIX local_screen;
        sceVu0FVECTOR itm_pos = { 0.0f, 0.0f, 0.0f, 1.0f };

        for (i = 0; i < 24; i++)
        {
            if (item_heat_use[i] != -1)
            {
                sceVu0UnitMatrix(local_world);

                local_world[0][0] = local_world[1][1] = local_world[2][2] = 25.0f;

                sceVu0TransMatrix(local_world, local_world, item_heat_pos[i]);
                sceVu0MulMatrix(local_screen, SgWSMtx, local_world);
                sceVu0RotTransPers(ivec, local_screen, itm_pos, 0);

                w = 0;

                if (ivec[0] < 0x6800 || ivec[0] > 0x9800)
                {
                    w = 1;
                }

                if (ivec[1] < 0x7500 || ivec[1] > 0x8b00)
                {
                    w = 1;
                }

                if (ivec[2] < 0xff || ivec[2] > 0xffffff)
                {
                    w = 1;
                }

                if (!w)
                {
                    Vu0CopyVector(ni[i].pos, item_heat_pos[i]);

                    ni[i].pos[1] -= 50.0f;
                    ni[i].pos[3] = 1.0f;

                    SetNewItemEffect(&ni[i]);
                }
            }
        }
    }
}

void SetEneFire(EFFECT_CONT *ec)
{
    float r;
    float g;
    float b;
    float a;
    float s;
    float t;
    float ar;
    u_int col;
    u_int ty;
    sceVu0FVECTOR pos1;
    sceVu0FVECTOR pos2;

    if (ingame_wrk.stts & INGAME_STTS_DSP3D_OFF)
    {
        return;
    }

    col = *(u_int *)ec->pnt[1];

    r = (col >> 24) & 0xff;
    g = (col >> 16) & 0xff;
    b = (col >>  8) & 0xff;
    a = (col >>  0) & 0xff;

    s = *(float *)ec->pnt[2];
    t = ec->dat.ui32[3];

    ar = *(float *)ec->pnt[5];
    ty = ec->dat.uc8[2] ? 11 : 10;

    Vu0CopyVector(pos1, ec->pnt[0]);

    if (ec->pnt[4] != NULL)
    {
        Vu0CopyVector(pos2, ec->pnt[4]);

        ec->pnt[3] = GetEnePartAddr(ec->pnt[3], ty, t);
        ec->pnt[3] = ContHeatHaze(ec->pnt[3], ty, pos1, pos2, 0, r, g, b, a, s, ar);
    }
    else
    {
        ec->pnt[3] = GetEnePartAddr(ec->pnt[3], ty, t);
        ec->pnt[3] = ContHeatHaze(ec->pnt[3], ty, pos1, NULL, 0, r, g, b, a, s, ar);
    }


    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void CallAmuletFire()
{
    amulet_fire_flow = 0;
    amulet_fire_cnt = 0;
}

int SetAmuletFire()
{
    static u_char alp[17];
    static int cnt;
    static int load_id;
    static float h = 0.0f;
    int i;
    int c;
    int n;
    int w;
    int ret;
    float fdiv;
    float size;
    float fx;
    float fy;
    float fz;
    float l;
    float lla;
    sceVu0IVECTOR ivec[17][2];
    sceVu0FVECTOR seal[17][2];
    sceVu0FMATRIX local_world;
    sceVu0FMATRIX world_view;
    sceVu0FMATRIX world_screen;
    sceVu0FMATRIX view_screen;
    sceVu0FMATRIX local_screen;
    sceVu0FMATRIX local_clip;
    sceVu0FMATRIX work;
    sceVu0FVECTOR rot;
    sceVu0FVECTOR bpos;
    sceVu0FVECTOR obj_pos;
    sceVu0FVECTOR fire_pos;
    sceVu0FVECTOR gl_seal[17][2];
    U32DATA ts[17][2];
    U32DATA tt[17][2];
    U32DATA tq[17][2];

    n = 1;
    ret = 0;

    lla = 200.0f;

    if (dbg_wrk.eff_amufire == 0)
    {
        return 0;
    }

    switch (amulet_fire_flow)
    {
    case -1:
    case 0:
        for (i = 0; i < 17; i++)
        {
            alp[i] = 0x80;
        }
    break;
    }

    fx = (camera.i[0] - camera.p[0]) * (camera.i[0] - camera.p[0]);
    fy = (camera.i[1] - camera.p[1]) * (camera.i[1] - camera.p[1]);
    fz = (camera.i[2] - camera.p[2]) * (camera.i[2] - camera.p[2]);

    l = SgSqrtf(fx + fy + fz);

    bpos[0] = camera.p[0] + ((camera.i[0] - camera.p[0]) * lla) / l;
    bpos[1] = camera.p[1] + ((camera.i[1] - camera.p[1]) * lla) / l;
    bpos[2] = camera.p[2] + ((camera.i[2] - camera.p[2]) * lla) / l;
    bpos[3] = 1.0f;

    Vu0CopyVector(obj_pos, bpos);

    fdiv = 16.0f;
    size = 4.0f;

    for (i = 0; i < 17; i++)
    {
        seal[i][0][0] = -0.8f;
        seal[i][0][1] = ( size * i) / fdiv - (size * 0.5f);
        seal[i][0][2] = 0.0f;
        seal[i][0][3] = 1.0f;

        seal[i][1][0] = 0.8f;
        seal[i][1][1] = (size * i) / fdiv - (size * 0.5f);
        seal[i][1][2] = 0.0f;
        seal[i][1][3] = 1.0f;
    }

    GetTrgtRot(camera.p, camera.i, rot, 3);

    sceVu0UnitMatrix(local_world);

    local_world[0][0] = local_world[1][1] = local_world[2][2] = camera.fov * 25.0f;

    sceVu0RotMatrixX(local_world, local_world, rot[0]);
    sceVu0RotMatrixY(local_world, local_world, rot[1]);
    sceVu0TransMatrix(local_world, local_world, obj_pos);
    sceVu0MulMatrix(local_screen, SgWSMtx, local_world);
    sceVu0MulMatrix(local_clip, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), local_world);

    for (i = 0, w = 0; i < 17; i++)
    {
        sceVu0RotTransPers(ivec[i][0], local_screen, seal[i][0], 1);
        sceVu0RotTransPers(ivec[i][1], local_screen, seal[i][1], 1);
        sceVu0RotTransPersF(gl_seal[i][0], local_clip, seal[i][0], 0);
        sceVu0RotTransPersF(gl_seal[i][1], local_clip, seal[i][1], 0);

        if (0x5000 < ivec[i][0][0] - 0x5800U)
        {
            w = 1;
        }

        if (0x1c00 < ivec[i][0][1] - 0x7200U)
        {
            w = 1;
        }

        if (0xffff00 < ivec[i][0][2] - 0xffU)
        {
            w = 1;
        }

        if (0x5000 < ivec[i][1][0] - 0x5800U)
        {
            w = 1;
        }

        if (0x1c00 < ivec[i][1][1] - 0x7200U)
        {
            w = 1;
        }

        if (0xffff00 < ivec[i][1][2] - 0xffU)
        {
            w = 1;
        }

        tq[i][0].fl32 = 1.0f / ivec[i][0][3];
        ts[i][0].fl32 = tq[i][0].fl32 * 0.02f * 94.0f / 128.0f;
        tt[i][0].fl32 = ((i * 0.96f) / fdiv + 0.02f) * tq[i][0].fl32;
        tq[i][1].fl32 = 1.0f / ivec[i][1][3];
        ts[i][1].fl32 = tq[i][1].fl32 * 0.98f * 94.0f / 128.0f;
        tt[i][1].fl32 = ((i * 0.96f) / fdiv + 0.02f) * tq[i][1].fl32;
    }

    // Keep this clipping check disabled;
    // The renderer clips the Amulet effect after projection.
    //if (w)
    //{
    //    return ret;
    //}

    Reserve2DPacket(0x1000);

    c = ndpkt;

    pbuf[ndpkt].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt++].ui32[0] = DMAend;

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(6, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

    pbuf[ndpkt].ul64[0] = effdat[monochrome_mode + 28].tex0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_ALWAYS);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(17, SCE_GS_TRUE, SCE_GS_TRUE, 92, SCE_GIF_PACKED, 6);
    pbuf[ndpkt++].ul64[1] = 0 \
        | SCE_GS_ST    << (4 * 0)
        | SCE_GS_RGBAQ << (4 * 1)
        | SCE_GS_XYZF2 << (4 * 2)
        | SCE_GS_ST    << (4 * 3)
        | SCE_GS_RGBAQ << (4 * 4)
        | SCE_GS_XYZF2 << (4 * 5);

    for (i = 0; i < 17; i++)
    {
        pbuf[ndpkt].ui32[0] = ts[i][0].ui32;
        pbuf[ndpkt].ui32[1] = tt[i][0].ui32;
        pbuf[ndpkt].ui32[2] = tq[i][0].ui32;
        pbuf[ndpkt++].ui32[3] = 0;

        pbuf[ndpkt].ui32[0] = 0x40;
        pbuf[ndpkt].ui32[1] = 0x40;
        pbuf[ndpkt].ui32[2] = 0x40;
        pbuf[ndpkt++].ui32[3] = alp[i];

        pbuf[ndpkt].ui32[0] = ivec[i][0][0];
        pbuf[ndpkt].ui32[1] = ivec[i][0][1];
        pbuf[ndpkt].ui32[2] = ivec[i][0][2] * 16;
        pbuf[ndpkt++].ui32[3] = (i > 0) ? 0 : 0x8000;

        pbuf[ndpkt].ui32[0] = ts[i][1].ui32;
        pbuf[ndpkt].ui32[1] = tt[i][1].ui32;
        pbuf[ndpkt].ui32[2] = tq[i][1].ui32;
        pbuf[ndpkt++].ui32[3] = 0;

        pbuf[ndpkt].ui32[0] = 0x40;
        pbuf[ndpkt].ui32[1] = 0x40;
        pbuf[ndpkt].ui32[2] = 0x40;
        pbuf[ndpkt++].ui32[3] = alp[i];

        pbuf[ndpkt].ui32[0] = ivec[i][1][0];
        pbuf[ndpkt].ui32[1] = ivec[i][1][1];
        pbuf[ndpkt].ui32[2] = ivec[i][1][2] * 16;
        pbuf[ndpkt++].ui32[3] = (i > 0) ? 0 : 0x8000;
    }

    {
        float render_buffer[16 * 6][12];
        int out = 0;
        float cr = MikuPan_ConvertScaleColor(0x40);
        float cg = MikuPan_ConvertScaleColor(0x40);
        float cb = MikuPan_ConvertScaleColor(0x40);
        float u0 = 0.02f * 94.0f / 128.0f;
        float u1 = 0.98f * 94.0f / 128.0f;

        for (i = 0; i < 16; i++)
        {
            float v0 = ((i * 0.96f) / fdiv) + 0.02f;
            float v1 = (((i + 1) * 0.96f) / fdiv) + 0.02f;
            float a0 = MikuPan_ConvertScaleColor(alp[i]);
            float a1 = MikuPan_ConvertScaleColor(alp[i + 1]);

            EffectWriteTexturedVertex(&render_buffer[out++][0], u0, v0, cr, cg, cb, a0, gl_seal[i][0]);
            EffectWriteTexturedVertex(&render_buffer[out++][0], u1, v0, cr, cg, cb, a0, gl_seal[i][1]);
            EffectWriteTexturedVertex(&render_buffer[out++][0], u0, v1, cr, cg, cb, a1, gl_seal[i + 1][0]);

            EffectWriteTexturedVertex(&render_buffer[out++][0], u1, v0, cr, cg, cb, a0, gl_seal[i][1]);
            EffectWriteTexturedVertex(&render_buffer[out++][0], u1, v1, cr, cg, cb, a1, gl_seal[i + 1][1]);
            EffectWriteTexturedVertex(&render_buffer[out++][0], u0, v1, cr, cg, cb, a1, gl_seal[i + 1][0]);
        }

        MikuPan_RenderTexturedTriangles3DWithState(
            (sceGsTex0 *)&effdat[monochrome_mode + 28].tex0,
            &render_buffer[0][0],
            out,
            1,
            MIKUPAN_GPU_BLEND_NORMAL);
    }

    pbuf[c].ui32[0] = ndpkt + DMAend - c - 1;


    switch (amulet_fire_flow)
    {
    case -1:
        return 0;
    break;
    case 0:
        cnt = 0;
        load_id = SeFileLoadAndSet(ST012_OFUDA_BD, SE_ADDRNO_WIDE);
        amulet_fire_flow++;
    break;
    case 1:
        if (IsLoadEnd(load_id) != 0)
        {
            SeStartFix(SE_HANYOU, 0, 0x1000, 0x1000, 0);
            amulet_fire_ret = NULL;
            amulet_fire_flow++;
        }
    break;
    case 2:
        if (stop_effects == 0)
        {
            cnt++;
        }

        if (cnt < 60)
        {
            h = -size * 0.5f;
            n = 0;
        }
        else
        {
            if (alp[0] != 0)
            {
                if (stop_effects == 0)
                {
                    alp[0] = alp[0] - 16 < 0 ? 0 : alp[0] - 16;
                }
                h = (((128.0f - alp[0]) / 128.0f + 0.0f) * size) / fdiv - (size * 0.5f);
                n = 0;
            }

            for (i = 1; i < 17; i++)
            {
                if (alp[i-1] == 0 && alp[i] != 0)
                {
                    if (stop_effects == 0)
                    {
                        alp[i] = alp[i] - 16 < 0 ? 0 : alp[i] - 16;
                    }

                    h = ((i + ((128.0f - alp[i]) / 128.0f)) * size) / fdiv - (size * 0.5f);
                    n = i < 15 ? 0 : 1;
                }
            }
        }

        if (1) // always true condition, or simply a context block?
        {
            sceVu0FVECTOR fpos = {0.0f, 0.0f, 0.0f, 1.0f};
            HEAT_HAZE *hh;

            fpos[1] = h + 0.6f;
            fpos[3] = 1.0f;
            sceVu0ApplyMatrix(fire_pos, local_world, fpos);
            amulet_fire_ret = GetAmuPartAddr(amulet_fire_ret, 9, 200);
            amulet_fire_ret = ContHeatHaze(amulet_fire_ret, 9, fire_pos, NULL, n, 128.0f, 120.0f, 255.0f, 128.0f, 3500.0f, 1.0f);
            hh = (HEAT_HAZE *)amulet_fire_ret;
            if (alp[16] == 0 && hh->disp <= 0)
            {
                amulet_fire_flow = 0xfe;
            }
        }
    break;
    case 0xfe:
        amulet_fire_flow = 0xff;
    case 0xff:
        ret = 1;
    break;
    }

    return ret;
}


u_char prgb = 0x40;
u_char pa = 0x0c;
float wind1 = 0.3f;
float wind2 = 0.002f;
float ppos1 = 0.3f;
float pvel1 = 0.004f;
float pvel2 = 0.005;
float pvel3 = 0.005;
float psize = 4000.0f;

void* ContTorch(void *addr, int type, float *pos, float *pos2, int st, float r, float g, float b, float a, float size, float arate, int tp2, float ar, float sr)
{
    float rrate;
    float escl;
    float ysp1;
    float ysp2;
    int i;
    int j;
    float wind;
    sceVu0FMATRIX work;
    sceVu0FMATRIX local_clip;
    sceVu0FMATRIX gl_local_clip;
    sceVu0FMATRIX local_world;
    sceVu0FMATRIX local_screen;
    sceVu0FVECTOR ppos = {0.0f, 0.0f, 0.0f, 1.0f};
    sceVu0FVECTOR pvel = {0.0f, 0.0f, 0.0f, 0.0f};
    sceVu0FVECTOR wpos;
    float fx;
    float fy;
    float fz;
    float rx;
    float rz;
    HEAT_HAZE *hh;

    rrate = 3.4f;
    escl = 3.8f;
    ysp1 = 0.13f;
    ysp2 = 0.11f;
    wind = 0.0f;

    if (init_torch != 0)
    {
        init_torch = 0;
    }

    if (addr == NULL)
    {
        return NULL;
    }

    hh = (HEAT_HAZE *)addr;

    hh->flag |= 0xff;

    if (ingame_wrk.mode == INGAME_MODE_MENU)
    {
        return addr;
    }

    if (pos2 == NULL)
    {
        rx = wind;
        rz = wind;
    }
    else
    {
        Get2PosRot2(pos2, pos, &rx, &rz);
    }

    fx = (pos[0] - camera.p[0]) * (pos[0] - camera.p[0]);
    fy = (pos[1] - camera.p[1]) * (pos[1] - camera.p[1]);
    fz = (pos[2] - camera.p[2]) * (pos[2] - camera.p[2]);

    SgSqrtf(fx + fy + fz);

    sceVu0UnitMatrix(work);

    work[0][0] = work[1][1] = work[2][2] = 25.0f;

    sceVu0RotMatrixX(work, work, rx);
    sceVu0RotMatrixZ(work, work, -rz);
    sceVu0TransMatrix(local_world, work, pos);
    sceVu0MulMatrix(local_screen, SgWSMtx, local_world);
    sceVu0MulMatrix(local_clip, SgCMtx, local_world);
    sceVu0MulMatrix(gl_local_clip, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), local_world);
    Vu0CopyVector(wpos, pos);

    switch(tp2)
    {
    case 0:
        rrate = 1.14f;
        escl = 3.8f;
        wpos[1] -= 40.0f;
        SubHalo(wpos, 0, 0, 0, 0x80, 0x5c, 0x3c, (hh->disp * 80.0f * ar) / hh->max, (hh->disp * 0.3f * sr) / hh->max);
    break;
    case 1:
        rrate = 1.14f;
        escl = 3.8f;
        wpos[1] -= 40.0f;
        SubHalo(wpos, 0, 0, 0, 0x3c, 0x5c, 0x80, (hh->disp * 80.0f * ar) / hh->max, (hh->disp * 0.3f * sr) / hh->max);
    break;
    case 2:
        rrate = 1.2f;
        escl = 3.8f;
        wpos[1] -= 20.0f;
        SubHalo(wpos, 0, 0, 0, 0x3c, 0x5c, 0x80, (hh->disp * 80.0f * ar) / hh->max, (hh->disp * 0.2f * sr) / hh->max);
        wpos[1] += 10.0f;
        SubHalo(wpos, 0, 0, 0, 0xff, 0xff, 0xff, (hh->disp * 200.0f * ar) / hh->max, (hh->disp * 0.04f * sr) / hh->max);
    break;
    case 3:
        ysp1 = 0.12f;
        ysp2 = 0.1f;
        rrate = 3.4f;
        escl = 3.8f;
        wpos[1] -= 40.0f;
        SubHalo(wpos, 2, 0, 0, 0xff, 0xa0, 0x80, (hh->disp * 128.0f * ar) / hh->max, (hh->disp * 0.8f * sr) / hh->max);
    break;
    case 4:
        ysp1 = 0.16f;
        ysp2 = 0.3f;
        rrate = 4.8f;
        escl = 3.8f;
        wpos[1] -= 40.0f;
        SubHalo(wpos, 2, 0, 0, 0xff, 0xa0, 0x80, (hh->disp * 128.0f * ar) / hh->max,  (hh->disp * 0.8f * sr) / hh->max);
    break;
    }

    hh->disp = draw_distortion_particles(&local_screen, &local_clip, &gl_local_clip, sys_wrk.count & 1, 200, addr, 0x40, (size * escl * sr) / camera.fov, -1.0f, type);

    wind = vu0Rand() * 0.02f - 0.01f;

    if (stop_effects == 0)
    {
        for (j = 0; j < st; j++)
        {
            switch (tp2)
            {
            case 3:
            case 4:
                for (i = 0; i < 4; i++)
                {
                    ppos[0] = (vu0Rand() - 0.5f) * 0.9f * rrate;
                    ppos[1] = 0.0f;
                    ppos[2] = (vu0Rand() - 0.5f) * 0.9f * rrate;

                    pvel[0] = (vu0Rand() - 0.5f) * 0.02f * rrate + wind;
                    pvel[1] = -(ysp1 * vu0Rand()) - ysp2;
                    pvel[2] = (vu0Rand() - 0.5f) * 0.02f * rrate;

                    add_particle(type, (HEAT_HAZE *)addr, ppos, pvel, r, g, b, a * ar);
                }
            break;
            case 0:
            case 1:
            case 2:
                for (i = 0; i < 4; i++)
                {
                    ppos[0] = (vu0Rand() - 0.5f) * 0.7f * rrate;
                    ppos[1] = 0.0f;
                    ppos[2] = (vu0Rand() - 0.5f) * 0.7f * rrate;

                    pvel[0] = (vu0Rand() - 0.5f) * 0.02f + wind;
                    pvel[1] = -(vu0Rand() * 0.03f) - 0.05f;
                    pvel[2] = (vu0Rand() - 0.5f) * 0.02f;

                    add_particle(type, (HEAT_HAZE *)addr, ppos, pvel, r, g, b, a * ar);
                }
            break;
            }

            hh->cnt++;

            update_particles(hh->particles);
        }
    }

    return addr;
}

void SetTorch(EFFECT_CONT *ec)
{
    sceVu0FVECTOR pos;
    int st;
    int life;
    float tr;
    float tg;
    float tb;
    float sr;
    float ar;
    int torch_type;

    st = 1;
    life = 50;
    tr = 6.0f;
    tg = 6.0f;
    tb = 32.0f;

    if (ec->dat.uc8[2] == 3)
    {
        if (ec->dat.uc8[3])
        {
            torch_type = 4;
            ec->dat.uc8[3]--;
        }
        else
        {
            torch_type = 3;
        }
    }
    else
    {
        torch_type = ec->dat.uc8[2];
    }

    sr = ec->pnt[2] != NULL ? *(float *)ec->pnt[2] : 1.0f;
    ar = ec->pnt[3] != NULL ? *(float *)ec->pnt[3] : 1.0f;

    switch(torch_type)
    {
    case 0:
        tr = 80.0f;
        tg = 48.0f;
        tb = 16.0f;
        st = 1;
    break;
    case 1:
        tr = 32.0f;
        tg = 32.0f;
        tb = 80.0f;
        st = 1;
    break;
    case 2:
        tr = 6.0f;
        tg = 6.0f;
        tb = 60.0f;
        st = 1;
    break;
    case 3:
        tr = 80.0f;
        tg = 48.0f;
        tb = 16.0f;
        ar = 0.27f;
        sr = 3.3f;
        st = 1;
    break;
    case 4:
        tr = 80.0f;
        tg = 48.0f;
        tb = 16.0f;
        st = 3;
        ar = 0.5f;
        sr = 4.5f;
    break;
    }

    Vu0CopyVector(pos, ec->pnt[0]);

    ec->pnt[1] = GetTorchPartAddr(ec->pnt[1], 12, life * sr);
    ec->pnt[1] = ContTorch(ec->pnt[1], 12, pos, NULL, st, tr, tg, tb, 128.0f, 1300.0f, 1.0f, torch_type, ar, sr);

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void* ContSmoke(void *addr, int type, float *pos, float *pos2, int st, float r, float g, float b, float a, float size, float arate)
{
    int i;
    float rate;
    float escl;
    float wind;
    sceVu0FMATRIX work;
    sceVu0FMATRIX local_clip;
    sceVu0FMATRIX gl_local_clip;
    sceVu0FMATRIX local_world;
    sceVu0FMATRIX local_screen;
    sceVu0FVECTOR ppos = { 0.0f, 0.0f, 0.0f, 1.0f };
    sceVu0FVECTOR pvel = { 0.0f, 0.0f, 0.0f, 0.0f };
    sceVu0FVECTOR wpos;
    float fx;
    float fy;
    float fz;
    float rx;
    float rz;
    HEAT_HAZE *hh;

    rate = 1.14f;
    escl = 3.8f;

    if (init_smoke != 0)
    {
        for (i = 0; i < 4; i++)
        {
            smoke_particle[i].flag = 0;
            smoke_particle[i].cnt = 0;
        }

        init_smoke = 0;
    }

    if (addr == NULL)
    {
        return NULL;
    }

    hh = (HEAT_HAZE *)addr;

    hh->flag |= 0xff;

    if (ingame_wrk.mode != INGAME_MODE_MENU)
    {
        if (pos2 == NULL)
        {
            rx = 0.0f;
            rz = 0.0f;
        }
        else
        {
            Get2PosRot2(pos2, pos, &rx, &rz);
        }

        fx = (pos[0] - camera.p[0]) * (pos[0] - camera.p[0]);
        fy = (pos[1] - camera.p[1]) * (pos[1] - camera.p[1]);
        fz = (pos[2] - camera.p[2]) * (pos[2] - camera.p[2]);

        SgSqrtf(fx + fy + fz);

        sceVu0UnitMatrix(work);

        work[0][0] = work[1][1] = work[2][2] = 25.0f;

        sceVu0RotMatrixX(work, work, rx);
        sceVu0RotMatrixZ(work, work, -rz);
        sceVu0TransMatrix(local_world, work, pos);
        sceVu0MulMatrix(local_screen, SgWSMtx, local_world);
        sceVu0MulMatrix(local_clip, SgCMtx, local_world);
        sceVu0MulMatrix(gl_local_clip, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), local_world);

        hh->disp = draw_distortion_particles(
            &local_screen, &local_clip, &gl_local_clip, sys_wrk.count % 2,
            200, hh->particles, sizeof(PARTICLE),
            (psize * escl) / camera.fov, -1.0f, type);

        if (stop_effects == 0)
        {
            if (st == 0)
            {
                wind = SgSinf((hh->cnt * wind1 * PI) / 180.0f) * wind2;

                if (hh->cnt % 8 == 0)
                {
                    ppos[0] = (vu0Rand() - 0.5f) * ppos1 * rate;
                    ppos[1] = 0.0f;
                    ppos[2] = (vu0Rand() - 0.5f) * ppos1 * rate;

                    pvel[0] = (vu0Rand() - 0.5f) * pvel3 + wind;
                    pvel[1] = -(pvel1 * vu0Rand()) - pvel2;
                    pvel[2] = (vu0Rand() - 0.5f) * pvel3 + wind;

                    add_particle(type, hh, ppos, pvel, prgb, prgb, prgb, pa);
                }

                hh->cnt++;

                update_particles(hh->particles);

                return addr;
            }

            if (st == 1)
            {
                for (i = 0; i < 5; i++)
                {
                    update_particles(hh->particles);
                }

                return addr;
            }

            if (st != 0xff)
            {
                return addr;
            }

            for (i = 0; i < 800; i++)
            {
                wind = SgSinf((hh->cnt * wind1 * PI) / 180.0f) * wind2;

                if (hh->cnt % 8 == 0)
                {
                    ppos[0] = (vu0Rand() - 0.5f) * ppos1 * rate;
                    ppos[1] = 0.0f;
                    ppos[2] = (vu0Rand() - 0.5f) * ppos1 * rate;

                    pvel[0] = (vu0Rand() - 0.5f) * pvel3 + wind;
                    pvel[1] = -(pvel1 * vu0Rand()) - pvel2;
                    pvel[2] = (vu0Rand() - 0.5f) * pvel3 + wind;

                    add_particle(type, hh, ppos, pvel, prgb, prgb, prgb, pa);
                }

                hh->cnt++;

                update_particles(hh->particles);
            }
        }
    }

    return addr;
}

void SetSmoke(EFFECT_CONT *ec)
{
    sceVu0FVECTOR pos;
    int st;
    int life;
    float r;
    float g;
    float b;
    float a;
    float s;

    life = 1600;

    r = 80.0f;
    g = 48.0f;
    b = 16.0f;

    a = 128.0f;
    s = 1600.0f;

    Vu0CopyVector(pos, ec->pnt[0]);

    st = ec->pnt[1] != NULL ? 0 : 0xff;

    ec->pnt[1] = GetSmokePartAddr(ec->pnt[1], 13, life);
    ec->pnt[1] = ContSmoke(ec->pnt[1], 13, pos, NULL, st, r, g, b, a, s, 1.0f);

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void SetSunshine(EFFECT_CONT *ec)
{
#ifdef __vita__
    if (mikupan_hidden_game_tick)
    {
        ec->cnt = (int)ec->cnt + 2 >= 2000 ? 0 : (int)ec->cnt + 1;
        if (ec->dat.uc8[1] & 1)
            ResetEffects(ec);
        return;
    }
#endif
    int nsun = 1;
    int i; int j; int k; int n;
    int num;
    float rot_x; float rot_y; float power;
    float ww;
    float hh;
    float fx; float fy; float fz;
    float l;
    float add;
    sceVu0FMATRIX wlm = {0};
    sceVu0FMATRIX slm = {0};
    sceVu0FMATRIX gl_slm = {0};
    sceVu0FVECTOR wpos = {0};
    sceVu0FVECTOR gl_ray[6][8];
    sceVu0FVECTOR base_pos = {22875.0f, -457.0f, 8676.0f, 1.0f};
    sceVu0FVECTOR mpos[6] = {
        {0.0f, -120.0f, -92.0f, 1.0f},
        {-5.0f, +5.0f, 0.0f, 1.0f},
        {+5.0f, +5.0f, 0.0f, 1.0f},
        {+5.0f, -5.0f, 0.0f, 1.0f},
        {-5.0f, -5.0f, 0.0f, 1.0f},
        {-5.0f, +5.0f, 0.0f, 1.0f}
    };

    EFF_SUNSHINE eff_ray[6];
    Q_WORDDATA pbh[1024];
#ifdef MATCHING_DECOMP
    u_int *cnt_ptr;
#endif
    u_char mr, mg, mb;
    u_int max;

    Vu0CopyVector(mpos[0], ec->pnt[0]);
    Vu0CopyVector(base_pos, ec->pnt[1]);
    Vu0CopyVector(wpos, ec->pnt[2]);

    max = ec->max;
    ww = ec->dat.fl32[2];
    hh = ec->dat.fl32[3];

    rot_x = wpos[0];
    rot_y = wpos[1];
    power = max;
#ifdef MATCHING_DECOMP
    cnt_ptr = &ec->cnt;

    if (rot_x) {}
    if (rot_y) {}
    {
        hh = -hh;
        hh = -hh;
        ww = -ww;
        ww = -ww;
    }
#endif

    mr = ec->dat.uc8[2];
    mg = ec->dat.uc8[3];
    mb = ec->dat.uc8[4];
    add = (int)ec->cnt / 2000.0f;

    mpos[1][0] = mpos[4][0] = mpos[5][0] = -ww;
    mpos[2][0] = mpos[3][0] = ww;

    mpos[3][1] = mpos[4][1] = -hh;
    mpos[1][1] = mpos[2][1] = mpos[5][1] = hh;

    num = 7;

    for (i = 0; i < 6; i++)
    {
        Vu0CopyVector(eff_ray[i].fpos[0], mpos[i]);
    }

    for (i = 1; i < 6; i++)
    {
        fx = eff_ray[i].fpos[0][0] - eff_ray[0].fpos[0][0];
        fy = eff_ray[i].fpos[0][1] - eff_ray[0].fpos[0][1];
        fz = eff_ray[i].fpos[0][2] - eff_ray[0].fpos[0][2];

        l = SgSqrtf(fx * fx + fy * fy + fz * fz);

        eff_ray[i].ts[0].fl32 = i - 1;
        eff_ray[i].tt[0].fl32 = 1.0f - add;
        eff_ray[i].alp[0] = (512 - (u_char)MikuPan_TruncateUnsigned((l * 512) / power)) / nsun;

        eff_ray[i].fpos[num][0] = eff_ray[0].fpos[0][0] + ((eff_ray[i].fpos[0][0] - eff_ray[0].fpos[0][0]) * power) / l;
        eff_ray[i].fpos[num][1] = eff_ray[0].fpos[0][1] + ((eff_ray[i].fpos[0][1] - eff_ray[0].fpos[0][1]) * power) / l;
        eff_ray[i].fpos[num][2] = eff_ray[0].fpos[0][2] + ((eff_ray[i].fpos[0][2] - eff_ray[0].fpos[0][2]) * power) / l;
        eff_ray[i].fpos[num][3] = 1.0f;

        eff_ray[i].ts[num].fl32 = i - 1;
        eff_ray[i].tt[num].fl32 = 2.0f - add;
        eff_ray[i].alp[num] = 0;

        for (j = 1; j < num; j++)
        {
            eff_ray[i].fpos[j][0] = ((eff_ray[i].fpos[num][0] - eff_ray[i].fpos[0][0]) * j) / num + eff_ray[i].fpos[0][0];
            eff_ray[i].fpos[j][1] = ((eff_ray[i].fpos[num][1] - eff_ray[i].fpos[0][1]) * j) / num + eff_ray[i].fpos[0][1];
            eff_ray[i].fpos[j][2] = ((eff_ray[i].fpos[num][2] - eff_ray[i].fpos[0][2]) * j) / num + eff_ray[i].fpos[0][2];
            eff_ray[i].fpos[j][3] = 1.0f;

            eff_ray[i].ts[j].fl32 = ((eff_ray[i].ts[num].fl32 - eff_ray[i].ts[0].fl32) * j) / num + eff_ray[i].ts[0].fl32;
            eff_ray[i].tt[j].fl32 = ((eff_ray[i].tt[num].fl32 - eff_ray[i].tt[0].fl32) * j) / num + eff_ray[i].tt[0].fl32;
            eff_ray[i].alp[j] = (((eff_ray[i].alp[num] - eff_ray[i].alp[0]) * j) / num) + eff_ray[i].alp[0];
        }
    }

#ifdef MATCHING_DECOMP
    *cnt_ptr = (int)*cnt_ptr + 2 >= 2000 ? 0 : (int)*cnt_ptr + 1;
#else
    ec->cnt = (int)ec->cnt + 2 >= 2000 ? 0 : (int)ec->cnt + 1;
#endif

    sceVu0UnitMatrix(wlm);

    wlm[0][0] = wlm[1][1] = wlm[2][2] = 25.0f;

    sceVu0RotMatrixX(wlm, wlm, rot_x);
    sceVu0RotMatrixY(wlm, wlm, rot_y);
    sceVu0TransMatrix(wlm, wlm, base_pos);
    sceVu0MulMatrix(slm, SgWSMtx, wlm);
    sceVu0MulMatrix(gl_slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);

    sceVu0RotTransPers(eff_ray[0].ipos[0], slm, eff_ray[0].fpos[0], 0);
    sceVu0RotTransPersF(gl_ray[0][0], gl_slm, eff_ray[0].fpos[0], 0);

    n = 0;

    if (eff_ray[0].ipos[0][0] < 0x4000 ||  eff_ray[0].ipos[0][0] > 0xc000)
    {
        n = 1;
    }

    if (eff_ray[0].ipos[0][1] < 0x4000 ||  eff_ray[0].ipos[0][1] > 0xc000)
    {
        n = 1;
    }

    if (eff_ray[0].ipos[0][2] < 0xff || eff_ray[0].ipos[0][2] > 0xfffffff)
    {
        n = 1;
    }

    eff_ray[0].clip[0] = !n;

    for (j = 0; j <= num; j++)
    {
        eff_ray[0].clip[j] = 0;
    }

    for (i = 1; i < 6; i++)
    {
        for (j = 0; j <= num; j++)
        {
            sceVu0RotTransPers(eff_ray[i].ipos[j], slm, eff_ray[i].fpos[j], 1);
            sceVu0RotTransPersF(gl_ray[i][j], gl_slm, eff_ray[i].fpos[j], 0);

            eff_ray[i].tq[j].fl32 = 1.0f / (eff_ray[i].ipos[j][3] == 0 ? 1.0f : (float)eff_ray[i].ipos[j][3]);
            eff_ray[i].ts[j].fl32 = eff_ray[i].ts[j].fl32 * eff_ray[i].tq[j].fl32;
            eff_ray[i].tt[j].fl32 = eff_ray[i].tt[j].fl32 * eff_ray[i].tq[j].fl32;

            n = 0;

            if (eff_ray[i].ipos[j][0] < 0x300 || eff_ray[i].ipos[j][0] > 0xfd00)
            {
                n = 1;
            }

            if (eff_ray[i].ipos[j][1] < 0x300 || eff_ray[i].ipos[j][1] > 0xfd00)
            {
                n = 1;
            }

            if (eff_ray[i].ipos[j][2] < 0xff || eff_ray[i].ipos[j][2] > 0xfffffff)
            {
                n = 1;
            }

            eff_ray[i].clip[j] = !n;
        }
    }

#ifndef __vita__
    Reserve2DPacket(0x1000);

    n = ndpkt;

    pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX0_1(7, 2, SCE_GS_PSMCT32, 0, 0, 0, SCE_GS_MODULATE, 0, SCE_GS_PSMCT32, 0, 16, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

    pbuf[ndpkt].ul64[0] = effdat[monochrome_mode + 30].tex0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_ZERO, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_CLAMP_1;

    if (eff_ray[0].clip[0] != 0)
    {
        pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 64, SCE_GIF_PACKED, 2);
        pbuf[ndpkt++].ul64[1] = 0 \
            | SCE_GS_RGBAQ << (4 * 0)
            | SCE_GS_XYZF2 << (4 * 1);

        pbuf[ndpkt].ui32[0] = 0xff;
        pbuf[ndpkt].ui32[1] = 0xff;
        pbuf[ndpkt].ui32[2] = 0xff;
        pbuf[ndpkt++].ui32[3] = 0x80;

        pbuf[ndpkt].ui32[0] = eff_ray[0].ipos[0][0];
        pbuf[ndpkt].ui32[1] = eff_ray[0].ipos[0][1];
        pbuf[ndpkt].ui32[2] = eff_ray[0].ipos[0][2];
        pbuf[ndpkt++].ui32[3] = 0;
    }

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(32, SCE_GS_TRUE, SCE_GS_TRUE, 92, SCE_GIF_PACKED, 6);
    pbuf[ndpkt++].ul64[1] = 0 \
        | SCE_GS_ST    << (4 * 0)
        | SCE_GS_RGBAQ << (4 * 1)
        | SCE_GS_XYZF2 << (4 * 2)
        | SCE_GS_ST    << (4 * 3)
        | SCE_GS_RGBAQ << (4 * 4)
        | SCE_GS_XYZF2 << (4 * 5);

    for (i = 1; i < 5; i++)
    {
        for (j = 0; j <= num; j++)
        {
            k = j != 0 ? eff_ray[i].clip[j-1] + eff_ray[i+1].clip[j-1] + eff_ray[i].clip[j] : 0;

            pbuf[ndpkt].ui32[0] = eff_ray[i].ts[j].ui32;
            pbuf[ndpkt].ui32[1] = eff_ray[i].tt[j].ui32;
            pbuf[ndpkt].ui32[2] = eff_ray[i].tq[j].ui32;
            pbuf[ndpkt++].ui32[3] = 0;

            pbuf[ndpkt].ui32[0] = mr;
            pbuf[ndpkt].ui32[1] = mg;
            pbuf[ndpkt].ui32[2] = mb;
            pbuf[ndpkt++].ui32[3] = eff_ray[i].alp[j];

            pbuf[ndpkt].ui32[0] = eff_ray[i].ipos[j][0];
            pbuf[ndpkt].ui32[1] = eff_ray[i].ipos[j][1];
            pbuf[ndpkt].ui32[2] = eff_ray[i].ipos[j][2] * 16;
            pbuf[ndpkt++].ui32[3] = k > 2 ? 0 : 0x8000;

            k = j != 0 ? eff_ray[i+1].clip[j-1] + eff_ray[i].clip[j] + eff_ray[i+1].clip[j] : 0;

            pbuf[ndpkt].ui32[0] = eff_ray[i+1].ts[j].ui32;
            pbuf[ndpkt].ui32[1] = eff_ray[i+1].tt[j].ui32;
            pbuf[ndpkt].ui32[2] = eff_ray[i+1].tq[j].ui32;
            pbuf[ndpkt++].ui32[3] = 0;

            pbuf[ndpkt].ui32[0] = mr;
            pbuf[ndpkt].ui32[1] = mg;
            pbuf[ndpkt].ui32[2] = mb;
            pbuf[ndpkt++].ui32[3] = eff_ray[i+1].alp[j];

            pbuf[ndpkt].ui32[0] = eff_ray[i+1].ipos[j][0];
            pbuf[ndpkt].ui32[1] = eff_ray[i+1].ipos[j][1];
            pbuf[ndpkt].ui32[2] = eff_ray[i+1].ipos[j][2] * 16;
            pbuf[ndpkt++].ui32[3] = k > 2 ? 0 : 0x8000;
        }
    }

#endif
    {
        float render_buffer[4 * 7 * 6][12];
        int out = 0;
        float cr = MikuPan_ConvertScaleColor(mr);
        float cg = MikuPan_ConvertScaleColor(mg);
        float cb = MikuPan_ConvertScaleColor(mb);

        for (i = 1; i < 5; i++)
        {
            for (j = 0; j < num; j++)
            {
                int a = eff_ray[i].clip[j] && eff_ray[i + 1].clip[j] && eff_ray[i].clip[j + 1];
                int b = eff_ray[i + 1].clip[j] && eff_ray[i].clip[j + 1] && eff_ray[i + 1].clip[j + 1];

                if (a)
                {
                    float q0 = eff_ray[i].tq[j].fl32;
                    float q1 = eff_ray[i + 1].tq[j].fl32;
                    float q2 = eff_ray[i].tq[j + 1].fl32;

                    EffectWriteTexturedVertex(&render_buffer[out++][0],
                        q0 != 0.0f ? eff_ray[i].ts[j].fl32 / q0 : eff_ray[i].ts[j].fl32,
                        q0 != 0.0f ? eff_ray[i].tt[j].fl32 / q0 : eff_ray[i].tt[j].fl32,
                        cr, cg, cb, MikuPan_ConvertScaleColor(eff_ray[i].alp[j]), gl_ray[i][j]);
                    EffectWriteTexturedVertex(&render_buffer[out++][0],
                        q1 != 0.0f ? eff_ray[i + 1].ts[j].fl32 / q1 : eff_ray[i + 1].ts[j].fl32,
                        q1 != 0.0f ? eff_ray[i + 1].tt[j].fl32 / q1 : eff_ray[i + 1].tt[j].fl32,
                        cr, cg, cb, MikuPan_ConvertScaleColor(eff_ray[i + 1].alp[j]), gl_ray[i + 1][j]);
                    EffectWriteTexturedVertex(&render_buffer[out++][0],
                        q2 != 0.0f ? eff_ray[i].ts[j + 1].fl32 / q2 : eff_ray[i].ts[j + 1].fl32,
                        q2 != 0.0f ? eff_ray[i].tt[j + 1].fl32 / q2 : eff_ray[i].tt[j + 1].fl32,
                        cr, cg, cb, MikuPan_ConvertScaleColor(eff_ray[i].alp[j + 1]), gl_ray[i][j + 1]);
                }

                if (b)
                {
                    float q0 = eff_ray[i + 1].tq[j].fl32;
                    float q1 = eff_ray[i + 1].tq[j + 1].fl32;
                    float q2 = eff_ray[i].tq[j + 1].fl32;

                    EffectWriteTexturedVertex(&render_buffer[out++][0],
                        q0 != 0.0f ? eff_ray[i + 1].ts[j].fl32 / q0 : eff_ray[i + 1].ts[j].fl32,
                        q0 != 0.0f ? eff_ray[i + 1].tt[j].fl32 / q0 : eff_ray[i + 1].tt[j].fl32,
                        cr, cg, cb, MikuPan_ConvertScaleColor(eff_ray[i + 1].alp[j]), gl_ray[i + 1][j]);
                    EffectWriteTexturedVertex(&render_buffer[out++][0],
                        q1 != 0.0f ? eff_ray[i + 1].ts[j + 1].fl32 / q1 : eff_ray[i + 1].ts[j + 1].fl32,
                        q1 != 0.0f ? eff_ray[i + 1].tt[j + 1].fl32 / q1 : eff_ray[i + 1].tt[j + 1].fl32,
                        cr, cg, cb, MikuPan_ConvertScaleColor(eff_ray[i + 1].alp[j + 1]), gl_ray[i + 1][j + 1]);
                    EffectWriteTexturedVertex(&render_buffer[out++][0],
                        q2 != 0.0f ? eff_ray[i].ts[j + 1].fl32 / q2 : eff_ray[i].ts[j + 1].fl32,
                        q2 != 0.0f ? eff_ray[i].tt[j + 1].fl32 / q2 : eff_ray[i].tt[j + 1].fl32,
                        cr, cg, cb, MikuPan_ConvertScaleColor(eff_ray[i].alp[j + 1]), gl_ray[i][j + 1]);
                }
            }
        }

        if (out > 0)
        {
            MikuPan_RenderTexturedTriangles3DWithState(
                (sceGsTex0 *)&effdat[monochrome_mode + 30].tex0,
                &render_buffer[0][0],
                out,
                0,
                MIKUPAN_GPU_BLEND_ADDITIVE);
        }
    }

#ifndef __vita__
    pbuf[n].ui32[0] = ndpkt + DMAend - n - 1;
#endif

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void SetDust(EFFECT_CONT *ec)
{
    static float malp = 80.0f;
    static float mala = 2.3f;
    static float mphs = 0.3f;
    static float mang = 20.0f;
    static float mscl = 0.1f;
    static u_char mr = 0x40;
    static u_char mg = 0x36;
    static u_char mb = 0x30;
    static float mv1x = 100.0f;
    static float mv1y = 45.0f;
    static float grv1x = 8.0f;
    static float grv1y = 4.0f;
    static float mv2x = 180.0f;
    static float mv2y = 20.0f;
    static float grv2x = 10.0f;
    static float grv2y = 5.0f;
    static EFF_DUST eff_dust[64];
    float f;
    float ss;
    float cc;
    float fw1;
    float fw2;
    float rot_x;
    float rot_y;
    int c;
    int i;
    int j;
    int k;
    int n;
    int w;
    int th;
    int tw;
    int so[64];
    u_long tx0;
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FVECTOR bpos;
    sceVu0FVECTOR wpos;
    sceVu0FVECTOR ppos[4] = {
        {-5.0f, 10.0f, 0.0f, 1.0f},
        {+5.0f, 10.0f, 0.0f, 1.0f},
        {-5.0f,  0.0f, 0.0f, 1.0f},
        {+5.0f,  0.0f, 0.0f, 1.0f},
    };

    if (ec->dat.uc8[2] != 0)
    {
        for (f = 0.0f, n = 0; f < 360.0f; f += mang, n++)
        {
            eff_dust[n].alp = malp;
            eff_dust[n].cnt = 0.0f;
            eff_dust[n].pos[0] = 0.0f;
            eff_dust[n].pos[1] = 0.0f;
            eff_dust[n].vel[0] = vu0Rand() * 60.0f + mv1x;
            eff_dust[n].vel[1] = vu0Rand() * 10.0f + mv1y;
        }

        for (f = 0.0f; f < 360.0f; f += mang, n++)
        {
            eff_dust[n].alp = malp;
            eff_dust[n].cnt = 0.0f;
            eff_dust[n].pos[0] = 0.0f;
            eff_dust[n].pos[1] = 0.0f;
            eff_dust[n].vel[0] = vu0Rand() * 40.0f + mv2x;
            eff_dust[n].vel[1] = vu0Rand() * 10.0f + mv2y;
        }

        ec->dat.uc8[2] = 0;
    }

    if (eff_dust[0].alp <= 0.0f)
    {
        ResetEffects(ec);

        return;
    }

    Vu0CopyVector(bpos, ec->pnt[0]);

    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);

    for (f = 0.0f, n = 0; f < 360.0f; f += mang)
    {
        eff_dust[n].pos[0] = +eff_dust[n].vel[0] * eff_dust[n].cnt - grv1x * eff_dust[n].cnt * eff_dust[n].cnt;
        eff_dust[n].pos[1] = -eff_dust[n].vel[1] * eff_dust[n].cnt + grv1y * eff_dust[n].cnt * eff_dust[n].cnt;

        if (eff_dust[n].opos[1] < eff_dust[n].pos[1])
        {
            fw1 = mala * 0.3f;
            fw2 = mphs * 0.3f;
        }
        else
        {
            fw1 = mala;
            fw2 = mphs;
        }

        eff_dust[n].alp = eff_dust[n].alp - fw1 <= 0.0f ? 0.0f : eff_dust[n].alp - fw1;
        eff_dust[n].cnt += fw2;

        Vu0CopyVector(eff_dust[n].opos, eff_dust[n].pos);
#ifdef __vita__
        if (mikupan_hidden_game_tick)
        {
            ++n;
            continue;
        }
#endif
        Vu0CopyVector(wpos, bpos);

        ss = SgSinf((f * PI) / 180.0f);
        cc = SgCosf((f * PI) / 180.0f);

        wpos[0] += (eff_dust[n].pos[0] * cc - eff_dust[n].pos[2] * ss) * 0.2f;
        wpos[1] += (eff_dust[n].pos[1]) * 0.2f;
        wpos[2] += (eff_dust[n].pos[0] * ss + eff_dust[n].pos[2] * cc) * 0.2f;

        sceVu0UnitMatrix(wlm);

        wlm[0][0] = wlm[1][1] = wlm[2][2] = eff_dust[n].pos[0] * mscl * 0.2f;

        sceVu0RotMatrixX(wlm, wlm, rot_x);
        sceVu0RotMatrixY(wlm, wlm, rot_y);
        sceVu0TransMatrix(wlm, wlm, wpos);
        sceVu0MulMatrix(slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);
        //sceVu0MulMatrix(slm, SgWSMtx, wlm);

        w = 0;

        for (i = 0; i < 4; i++)
        {
            //sceVu0RotTransPers(eff_dust[n].ivec[i], slm, ppos[i], 0);
            sceVu0RotTransPersF(eff_dust[n].ivec[i], slm, ppos[i], 0);

            if (eff_dust[n].ivec[i][0] < 0x4000 || eff_dust[n].ivec[i][0] > 0xc000)
            {
                //w = 1;
            }

            if (eff_dust[n].ivec[i][1] < 0x4000 || eff_dust[n].ivec[i][1] > 0xc000)
            {
                //w = 1;
            }

            if (eff_dust[n].ivec[i][2] < 0xff || eff_dust[n].ivec[i][2] > 0x00ffffff)
            {
                //w = 1;
            }
        }

        if (!w)
        {
            n++;
        }
    }

    for (f = mang * 0.5f; f < mang * 0.5f + 360.0f; f = f + mang)
    {
        eff_dust[n].pos[0] = +eff_dust[n].vel[0] * eff_dust[n].cnt - grv2x * eff_dust[n].cnt * eff_dust[n].cnt;
        eff_dust[n].pos[1] = -eff_dust[n].vel[1] * eff_dust[n].cnt + grv2y * eff_dust[n].cnt * eff_dust[n].cnt;

        if (eff_dust[n].opos[1] < eff_dust[n].pos[1])
        {
            fw1 = mala * 0.4f;
            fw2 = mphs * 0.4f;
        }
        else
        {
            fw1 = mala;
            fw2 = mphs;
        }

        eff_dust[n].alp = eff_dust[n].alp - fw1 <= 0.0f ? 0.0f : eff_dust[n].alp - fw1;
        eff_dust[n].cnt += fw2;

        Vu0CopyVector(eff_dust[n].opos, eff_dust[n].pos);
#ifdef __vita__
        if (mikupan_hidden_game_tick)
        {
            ++n;
            continue;
        }
#endif
        Vu0CopyVector(wpos, bpos);

        ss = SgSinf((f * PI) / 180.0f);
        cc = SgCosf((f * PI) / 180.0f);

        wpos[0] += (eff_dust[n].pos[0] * cc - eff_dust[n].pos[2] * ss) * 0.2f;
        wpos[1] += (eff_dust[n].pos[1]) * 0.2f;
        wpos[2] += (eff_dust[n].pos[0] * ss + eff_dust[n].pos[2] * cc) * 0.2f;

        sceVu0UnitMatrix(wlm);

        wlm[0][0] = wlm[1][1] = wlm[2][2] = ((eff_dust[n].pos[0] * mscl) / 1.5f) * 0.2f;

        sceVu0RotMatrixX(wlm, wlm, rot_x);
        sceVu0RotMatrixY(wlm, wlm, rot_y);
        sceVu0TransMatrix(wlm, wlm, wpos);
        sceVu0MulMatrix(slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);
        //sceVu0MulMatrix(slm, SgWSMtx, wlm);

        w = 0;

        for (i = 0; i < 4; i++)
        {
            //sceVu0RotTransPers(eff_dust[n].ivec[i], slm, ppos[i], 0);
            sceVu0RotTransPersF(eff_dust[n].ivec[i], slm, ppos[i], 0);

            if (eff_dust[n].ivec[i][0] < 0x4000 || eff_dust[n].ivec[i][0] > 0xc000)
            {
                //w = 1;
            }

            if (eff_dust[n].ivec[i][1] < 0x4000 || eff_dust[n].ivec[i][1] > 0xc000)
            {
                //w = 1;
            }

            if (eff_dust[n].ivec[i][2] < 0xff || eff_dust[n].ivec[i][2] > 0x00ffffff)
            {
                //w = 1;
            }
        }

        if (!w)
        {
            n++;
        }
    }

#ifdef __vita__
    if (mikupan_hidden_game_tick)
        n = 0;
#endif
    if (n != 0)
    {
        for (i = 0; i < n; i++)
        {
            so[i] = i;
        }

        for (j = 0; j < n - 1; j++)
        {
            for (i = j + 1; i < n; i++)
            {
                if (eff_dust[so[j]].ivec[0][2] > eff_dust[so[i]].ivec[0][2])
                {
                    k = so[i];
                    so[i] = so[j];
                    so[j] = k;
                }
            }
        }

        th = effdat[monochrome_mode + 6].h * 16;
        tw = effdat[monochrome_mode + 6].w * 16;
        tx0 = effdat[monochrome_mode + 6].tex0;

#ifdef __vita__
        const float u[2] = {8.0f / tw, (float)(tw - 8) / tw};
        const float v[2] = {8.0f / th, (float)(th - 8) / th};
        const float cr = MikuPan_ConvertScaleColor(mr), cg = MikuPan_ConvertScaleColor(mg);
        const float cb = MikuPan_ConvertScaleColor(mb);
        for (j = 0; j < n; ++j)
        {
            const auto &dust = eff_dust[so[j]];
            const float ca = MikuPan_ConvertScaleColor(dust.alp);
            float vertices[4][12];
            for (i = 0; i < 4; ++i)
                EffectWriteTexturedVertex(vertices[i], u[i & 1], v[i >> 1], cr, cg, cb, ca,
                                          dust.ivec[i]);
            MikuPan_RenderSprite3D((sceGsTex0 *)&tx0, &vertices[0][0]);
        }
#else
        Reserve2DPacket(0x1000);

        c = ndpkt;

        pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

        pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(6, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
        pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

        pbuf[ndpkt].ul64[0] = 0;
        pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

        pbuf[ndpkt].ul64[0] = tx0;
        pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
        pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
        pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
        pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
        pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

        for (j = 0; j < n; j++)
        {
            k = so[j];

            pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, 348, SCE_GIF_PACKED, 3);
            pbuf[ndpkt++].ul64[1] = 0 \
                    | SCE_GS_RGBAQ << (4 * 0)
                    | SCE_GS_UV    << (4 * 1)
                    | SCE_GS_XYZF2 << (4 * 2);

            float* buf = (float*)&pbuf[ndpkt];

            for (i = 0; i < 4; i++)
            {
                pbuf[ndpkt].fl32[0] = (float)((i & 1) != 0 ? tw - 8 : 8) / (float)tw;
                pbuf[ndpkt].fl32[1] = (float)((i / 2) != 0 ? th - 8 : 8) / (float)th;
                pbuf[ndpkt].fl32[2] = 0;
                pbuf[ndpkt++].fl32[3] = 0;

                pbuf[ndpkt].fl32[0] = MikuPan_ConvertScaleColor(mr);
                pbuf[ndpkt].fl32[1] = MikuPan_ConvertScaleColor(mg);
                pbuf[ndpkt].fl32[2] = MikuPan_ConvertScaleColor(mb);
                pbuf[ndpkt++].fl32[3] = MikuPan_ConvertScaleColor(eff_dust[k].alp);

                pbuf[ndpkt].fl32[0] = eff_dust[k].ivec[i][0];
                pbuf[ndpkt].fl32[1] = eff_dust[k].ivec[i][1];
                pbuf[ndpkt].fl32[2] = eff_dust[k].ivec[i][2];
                pbuf[ndpkt++].fl32[3] = 1.0f;
            }

            MikuPan_RenderSprite3D((sceGsTex0*)&tx0, buf);

            //for (i = 0; i < 4; i++)
            //{
            //    pbuf[ndpkt].ui32[0] = mr;
            //    pbuf[ndpkt].ui32[1] = mg;
            //    pbuf[ndpkt].ui32[2] = mb;
            //    pbuf[ndpkt++].ui32[3] = eff_dust[k].alp;
            //    pbuf[ndpkt].ui32[0] = (i & 1) != 0 ? tw - 8 : 8;
            //    pbuf[ndpkt].ui32[1] = (i / 2) != 0 ? th - 8 : 8;
            //    pbuf[ndpkt].ui32[2] = 0;
            //    pbuf[ndpkt++].ui32[3] = 0;
            //    pbuf[ndpkt].ui32[0] = eff_dust[k].ivec[i][0];
            //    pbuf[ndpkt].ui32[1] = eff_dust[k].ivec[i][1];
            //    pbuf[ndpkt].ui32[2] = eff_dust[k].ivec[i][2];
            //    pbuf[ndpkt++].ui32[3] = i > 1 ? 0 : 0x8000;
            //}
        }

        pbuf[c].ui32[0] = ndpkt + DMAend - c - 1;
#endif
    }

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void SetWaterdrop(EFFECT_CONT *ec)
{
    u_char r;
    u_char g;
    u_char b;
    int c;
    int i;
    int w;
    int th;
    int tw;
    int so[64];
    int uv[6][2];
    u_int wdbwait;
    u_int wdnwait;
    float wdadd;
    float wdcnt;
    float wddely;
    float rot_x;
    float rot_y;
    float pos_y;
    float grv1;
    u_long tx0;
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FMATRIX gl_slm;
    sceVu0FVECTOR wpos;
    sceVu0FVECTOR fvec[4];
    static sceVu0FVECTOR dummy_rot = {0.0f, 0.0f, 0.0f, 1.0f};
    static sceVu0FVECTOR wwpos[24];
    static int wwcnt = 0;
    sceVu0IVECTOR ivec[4];
    sceVu0FVECTOR ppos[4] = {
        {-1.0f, +1.0f, 0.0f, 1.0f},
        {+1.0f, +1.0f, 0.0f, 1.0f},
        {-1.0f, -1.0f, 0.0f, 1.0f},
        {+1.0f, -1.0f, 0.0f, 1.0f},
    };
    u_int val50 = 50;

    wddely = ec->dat.fl32[2];
    wdbwait = ec->max;
    wdnwait = ec->cnt;

    wdadd = 0.4f;
    grv1 = 9.8f;
    wdcnt = ec->dat.fl32[3];

    if (ec->dat.uc8[7] == 0)
    {
        r = ec->dat.uc8[2];
        g = ec->dat.uc8[3];
        b = ec->dat.uc8[4];
    }
    else
    {
        g = 0x00;
        r = 0x80;
        b = 0x00;
    }

    Vu0CopyVector(wpos, ec->pnt[0]);
    pos_y = grv1 * wdcnt * wdcnt;
    wpos[1] += pos_y;

    if (stop_effects == 0)
    {
        if (wddely < wpos[1])
        {
            if (!(wdnwait-- > 0))
            {
                wdcnt = 0.0f;
                wdnwait = (u_int)(vu0Rand() * 100.0f) + (wdbwait - val50);

                if (ec->dat.uc8[5] == 4)
                {
                    ec->dat.uc8[7] = vu0Rand() * 100.0f < 10.0f ? 1 : 0;
                }
            }

            ec->cnt = wdnwait;
            ec->dat.fl32[3] = wdcnt;

            if (ec->flow == 0)
            {
                return;
            }

            if (ec->dat.uc8[5] == 1)
            {
                Vu0CopyVector(wwpos[wwcnt], wpos);
                wwpos[wwcnt][1] = wddely;

                SetRipple2Effect(8, 1, (u_int)(vu0Rand() * 16.0f) + 8, 0x20, 0x20, 0x30, 0.3f, 4.5f, wwpos[wwcnt], dummy_rot, 2);

                if (plyr_wrk.pr_info.room_no == R023_IKESU)
                {
                    SeStartPosEventFlame(plyr_wrk.pr_info.room_no, 0, wwpos[wwcnt], 0, 0x1000, 0x1000);
                }

                wwcnt = (wwcnt + 1) % 16;
                ec->flow = 0;
            }

            if (ec->flow == 0)
            {
                return;
            }

            if (ec->dat.uc8[5] == 0x2)
            {
                Vu0CopyVector(wwpos[wwcnt], wpos);
                wwpos[wwcnt][0] += (vu0Rand() * 128.0f - 64.0f);
                wwpos[wwcnt][1] = wddely;
                wwpos[wwcnt][2] += (vu0Rand() * 128.0f - 64.0f);

                SetRipple2Effect(8, 0x81, 0x10, 0x40, 0, 0, 0.002f, 0.3f, wwpos[wwcnt], dummy_rot, 1);

                if (plyr_wrk.pr_info.room_no == R001_FUSUMA || plyr_wrk.pr_info.room_no == RO26_OYASHIRO)
                {
                    SeStartPosEventFlame(plyr_wrk.pr_info.room_no, 0x0, wwpos[wwcnt], 0, 0x1000, 0x1000);
                }

                wwcnt = (wwcnt + 1) % 24;
                ec->flow = 0;
            }

            if (ec->flow == 0)
            {
                return;
            }

            if (ec->dat.uc8[5] != 4)
            {
                return;
            }

            Vu0CopyVector(wwpos[wwcnt], wpos);
            wwpos[wwcnt][1] = wddely;

            if (ec->dat.uc8[7] != 0)
            {
                SetRipple2Effect(8, 0x41, 0x20, 0x40, 0, 0, 0.05f, 4.0f, wwpos[wwcnt], dummy_rot, 2);
            }
            else
            {
                SetRipple2Effect(8, 1, (u_int)(vu0Rand() * 16.0f) + 8, 0x20, 0x20, 0x30, 0.3f, 4.5f, wwpos[wwcnt], dummy_rot, 2);
            }
            if (plyr_wrk.pr_info.room_no == R023_IKESU)
            {
                SeStartPosEventFlame(plyr_wrk.pr_info.room_no, 0, wwpos[wwcnt], 0, 0x1000, 0x1000);
            }

            wwcnt = (wwcnt + 1) % 0x18;
            ec->flow = 0;

            return;
        }

        ec->flow = 1;
        wdcnt += wdadd;
    }

    wdnwait = wdnwait;
    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);
    sceVu0UnitMatrix(wlm);

    wlm[0][0] = wlm[1][1] = wlm[2][2] = 8.0f;

    sceVu0RotMatrixY(wlm, wlm, rot_y);
    sceVu0TransMatrix(wlm, wlm, wpos);
    sceVu0MulMatrix(slm, SgWSMtx, wlm);
    sceVu0MulMatrix(gl_slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);

    w = 0;

    for (i = 0; i < 4; i++)
    {
        sceVu0RotTransPers(ivec[i], slm, ppos[i], 0);
        sceVu0RotTransPersF(fvec[i], gl_slm, ppos[i], 0);

        if (ivec[i][0] < 0x4000 || ivec[i][0] > 0xc000)
        {
            w = 1;
        }

        if (ivec[i][1] < 0x4000 || ivec[i][1] > 0xc000)
        {
            w = 1;
        }

        if (ivec[i][2] < 0xff || ivec[i][2] > 0x00ffffff)
        {
            w = 1;
        }
    }

    if (w)
    {
        ec->cnt = wdnwait;
        ec->dat.fl32[3] = wdcnt;

        return;
    }

    th = effdat[monochrome_mode + 52].h * 16;
    tw = effdat[monochrome_mode + 52].w * 16;
    tx0 = effdat[monochrome_mode + 52].tex0;

#ifndef __vita__
    Reserve2DPacket(0x1000);

    c = ndpkt;

    pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(6, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

    pbuf[ndpkt].ul64[0] = tx0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_ZERO, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, 348, SCE_GIF_PACKED, 3);
    pbuf[ndpkt++].ul64[1] = 0 \
                    | SCE_GS_RGBAQ << (4 * 0)
                    | SCE_GS_UV    << (4 * 1)
                    | SCE_GS_XYZF2 << (4 * 2);

#endif
    {
        float render_buffer[4][12];

        for (i = 0; i < 4; i++)
        {
            render_buffer[i][0] = (float)((i & 1) != 0 ? tw - 8 : 8) / (float)tw;
            render_buffer[i][1] = (float)((i / 2) == 0 ? th - 8 : 8) / (float)th;
            render_buffer[i][2] = 0.0f;
            render_buffer[i][3] = 0.0f;

            render_buffer[i][4] = MikuPan_ConvertScaleColor(r);
            render_buffer[i][5] = MikuPan_ConvertScaleColor(g);
            render_buffer[i][6] = MikuPan_ConvertScaleColor(b);
            render_buffer[i][7] = MikuPan_ConvertScaleColor(0x20);

            render_buffer[i][8] = fvec[i][0];
            render_buffer[i][9] = fvec[i][1];
            render_buffer[i][10] = fvec[i][2];
            render_buffer[i][11] = 1.0f;
        }

        MikuPan_RenderSprite3D((sceGsTex0 *)&tx0, &render_buffer[0][0]);
    }

#ifndef __vita__
    for (i = 0; i < 4; i++)
    {
        pbuf[ndpkt].ui32[0] = r;
        pbuf[ndpkt].ui32[1] = g;
        pbuf[ndpkt].ui32[2] = b;
        pbuf[ndpkt++].ui32[3] = 0x20;

        pbuf[ndpkt].ui32[0] = (i & 1) != 0 ? tw - 8 : 8;
        pbuf[ndpkt].ui32[1] = (i / 2) == 0 ? th - 8 : 8;
        pbuf[ndpkt].ui32[2] = 0;
        pbuf[ndpkt++].ui32[3] = 0;

        pbuf[ndpkt].ui32[0] = ivec[i][0];
        pbuf[ndpkt].ui32[1] = ivec[i][1];
        pbuf[ndpkt].ui32[2] = ivec[i][2];
        pbuf[ndpkt++].ui32[3] = i > 1 ? 0 : 0x8000;
    }

    pbuf[c].ui32[0] = ndpkt + DMAend - c - 1;
#endif

    ec->cnt = wdnwait;
    ec->dat.fl32[3] = wdcnt;

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void SetDustLeaf(sceVu0FVECTOR pos, int type)
{
    u_char rgb1[3] = {0x12, 0x18, 0x1e};
    u_char rgb2[3] = {0x16, 0x16, 0x1a};
    u_char mr;
    u_char mg;
    u_char mb;
    u_char mrr;
    u_char mrg;
    u_char mrb;
    int i;
    int num;
    int status;
    int leaf_num;
    float ang;
    float angr;
    float wvx;
    float wvy;
    float mv1x;
    float mv1y;
    float mangr;
    EFF_LEAF *lep;
    EFF_LEAF_ONE *lepo;

    if (type == 0)
    {
        if (plyr_wrk.pr_info.room_no == R021_URANIWA)
        {
            mr = rgb1[0];
            mg = rgb1[1];
            mb = rgb1[2];

            mrr = 2;
            mrg = 2;
            mrb = 2;
        }
        else
        {
            mr = rgb2[0];
            mg = rgb2[1];
            mb = rgb2[2];

            mrr = 12;
            mrg = 12;
            mrb = 8;
        }

        mv1x = 20.0f;
        mv1y = 20.0f;

        mangr = 180.0f;
        leaf_num = 8;
    }
    else
    {
        mr = 28;
        mg = 24;
        mb = 20;

        mrr = 1;
        mrg = 1;
        mrb = 1;

        mv1x = 34.0f;
        mv1y = 20.0f;

        mangr = 360.0f;
        leaf_num = 16;
    }

    for (i = 0, num = -1; i < 6; i++)
    {
        if (eff_leaf[i].flag == 0)
        {
            num = i;
            break;
        }
    }

    if (num != -1)
    {
        if (plyr_wrk.sta & 1)
        {
            wvx = mv1x;
            wvy = mv1y;
        }
        else if (plyr_wrk.sta & 2)
        {
            wvx = mv1x * 0.4f;
            wvy = mv1y * 0.4f;
        }
        else if (plyr_wrk.sta & 4)
        {
            wvx = mv1x * 0.3f;
            wvy = mv1y * 0.3f;
        }
        else if (plyr_wrk.sta & 8)
        {
            wvx = mv1x * 0.2f;
            wvy = mv1y * 0.2f;
        }
        else
        {
            wvx = mv1x * 0.7f;
            wvy = mv1y * 0.7f;
        }

        ang = -plyr_wrk.move_box.rot[1] - (PI / 2);
        angr = (mangr * PI) / 180.0f;

        lep = &eff_leaf[num];
        lepo = eff_leaf[num].lo;

        lep->flag = 1;
        lep->type = type;

        Vu0CopyVector(lep->bpos, pos);

        for (i = 0; i < leaf_num; i++)
        {

            lepo[i].mang = (ang - angr * vu0Rand()) + angr * 0.5f;
            lepo[i].mang = lepo[i].mang < -PI ? lepo[i].mang + PI2 : (lepo[i].mang > PI ? lepo[i].mang - PI2 : lepo[i].mang);

            lepo[i].cnt = 0.0f;

            lepo[i].pos[0] = 0.0f;
            lepo[i].pos[1] = 0.0f;
            lepo[i].pos[2] = 0.0f;

            lepo[i].vel[0] = vu0Rand() * 10.0f + wvx;
            lepo[i].vel[1] = vu0Rand() * 15.0f + wvy;

            lepo[i].fl = 0;

            lepo[i].ang[0] = vu0Rand() * PI2 - PI;
            lepo[i].ang[1] = vu0Rand() * PI2 - PI;

            lepo[i].r = (mrr * vu0Rand() + mr);
            lepo[i].g = (mrg * vu0Rand() + mg);
            lepo[i].b = (mrb * vu0Rand() + mb);

            status = lep->type;

            lepo[i].a = status ? 0x1c : 0x80;
        }
    }
}

void SetLeaf(sceVu0FVECTOR pos)
{
    SetDustLeaf(pos, 0);
}

void SetDust2(sceVu0FVECTOR pos)
{
    SetDustLeaf(pos, 1);
}

#include "data/canal_bpos.h" // sceVu0FVECTOR canal_bpos[3];
#include "data/canal_size.h" // float canal_size[3][2];
float texsc[3] = {0};
float canaltm[3] = {0};

static float ini_yvel = 200.0f;
static float grav = 250.0f;
static float ydec = 0.85f;
static float ldec = 2000.0f;
static float lvel = 20.0f;
float ligscl = 2.0f;
float cana1 = 22.5f;
float cana2 = 15.0f;
float cana3 = 1.6f;
float cana4 = 12.0f;
int setlight = 1;
int setpoly = 0;

void RunLeafSub(EFF_LEAF *lep)
{
    float f;
    float ss;
    float cc;
    float fw2;
    int c;
    int i;
    int j;
    int k;
    int w;
    int th;
    int tw;
    int so[16];
    int leaf_num;
    int disp[32];
    float grv1y = 3.0f;
    float mphs = 0.3f;
    u_char rr;
    u_char gg;
    u_char bb;
    u_long tx0;
    float rot_x;
    float rot_y;
    sceVu0IVECTOR ivec[16][5];
    sceVu0FVECTOR gl_pos[16][5];
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FMATRIX gl_slm;
    sceVu0FVECTOR bpos;
    sceVu0FVECTOR wpos;
    sceVu0FVECTOR ppos[2][5] = {
        {
            {-6.0f, 13.5f, 0.0f, 1.0f},
            {+6.0f, 13.5f, 0.0f, 1.0f},
            {-6.0f, 0.0f, 0.0f, 1.0f},
            {+6.0f, 0.0f, 0.0f, 1.0f},
            {0.0f, 6.7f, 0.0f, 1.0f},
        },
        {
            {-20.0f, +20.0f, 0.0f, 1.0f},
            {+20.0f, +20.0f, 0.0f, 1.0f},
            {-20.0f, -20.0f, 0.0f, 1.0f},
            {+20.0f, -20.0f, 0.0f, 1.0f},
            {0.0f, 0.0f, 0.0f, 1.0f},
        }
    };
    EFF_LEAF_ONE *elo = lep->lo;

    if (lep->type == 0)
    {
        leaf_num = 8;
    }
    else
    {
        leaf_num = 12;
    }

    Vu0CopyVector(bpos, lep->bpos);
    if (lep->type != 0)
        Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);

    for (i = 0; i < leaf_num; i++)
    {
        f = elo[i].mang;

        elo[i].pos[0] = +elo[i].vel[0] * elo[i].cnt;
        elo[i].pos[1] = -elo[i].vel[1] * elo[i].cnt + grv1y * elo[i].cnt * elo[i].cnt;

        if (elo[i].pos[1] > 0.0f)
        {
            elo[i].fl = 2;
        }
        else if (elo[i].opos[1] < elo[i].pos[1])
        {
            elo[i].fl = 1;
        }
        else
        {
            elo[i].fl = 0;
        }

        if (lep->type != 0 && elo[i].fl >= 1)
        {
            fw2 = mphs * 0.2f;
        }
        else
        {
            fw2 = mphs;
        }

        if (stop_effects == 0 && stop_lf == 0)
        {
#ifdef MATCHING_DECOMP
            elo[i].fl += 0; // fixes float regswap
#endif
            elo[i].cnt += fw2;
        }

        Vu0CopyVector(elo[i].opos, elo[i].pos);
#ifdef __vita__
        if (mikupan_hidden_game_tick)
            continue;
#endif
        Vu0CopyVector(wpos, bpos);

        ss = SgSinf(f);
        cc = SgCosf(f);

        wpos[0] += elo[i].pos[0] * cc - elo[i].pos[2] * ss;
        wpos[1] += elo[i].pos[1];
        wpos[2] += elo[i].pos[0] * ss + elo[i].pos[2] * cc;

        sceVu0UnitMatrix(wlm);

        wlm[0][0] = wlm[1][1] = wlm[2][2] = 4.0f;

        if (lep->type == 0)
        {
            sceVu0RotMatrixX(wlm, wlm, elo[i].ang[0]);
            sceVu0RotMatrixY(wlm, wlm, elo[i].ang[1]);
        }
        else
        {
            sceVu0RotMatrixX(wlm, wlm, rot_x);
            sceVu0RotMatrixY(wlm, wlm, rot_y);
        }

        sceVu0TransMatrix(wlm, wlm, wpos);
        sceVu0MulMatrix(slm, SgWSMtx, wlm);
        sceVu0MulMatrix(gl_slm, *(sceVu0FMATRIX *)MikuPan_GetWorldClipView(), wlm);

        for (j = 0, w = 0; j < 5; j++)
        {
            sceVu0RotTransPers(ivec[i][j], slm, ppos[lep->type][j], 0);

            if (ivec[i][j][0] < 0x4000 || ivec[i][j][0] > 0xc000)
            {
                w = 1;
            }

            if (ivec[i][j][1] < 0x4000 || ivec[i][j][1] > 0xc000)
            {
                w = 1;
            }

            if (ivec[i][j][2] < 0xff || ivec[i][j][2] > 0x00ffffff)
            {
                w = 1;
            }
        }

        disp[i] = !w;
        if (!w)
            sceVu0RotTransPersNF(gl_pos[i], gl_slm, ppos[lep->type], 4, 0);
    }

    j = 0;

    for (i = 0; i < leaf_num; i++)
    {
        j += elo[i].fl;
    }

    if (j / 2 == leaf_num)
    {
        lep->flag = 0;
    }
#ifdef __vita__
    if (mikupan_hidden_game_tick)
        return;
#endif

    for (i = 0; i < leaf_num; i++)
    {
        so[i] = i;
    }

    for (j = 0; j < leaf_num - 1; j++)
    {
        for (i = j + 1; i < leaf_num; i++)
        {
            if (ivec[so[j]][4][2] > ivec[so[i]][4][2])
            {
                k = so[i];
                so[i] = so[j];
                so[j] = k;
            }
        }
    }

    if (lep->type == 0)
    {
        th = effdat[monochrome_mode + 20].h * 16;
        tw = effdat[monochrome_mode + 20].w * 16;
        tx0 = effdat[monochrome_mode + 20].tex0;
    }
    else
    {
        th = effdat[monochrome_mode + 6].h * 16;
        tw = effdat[monochrome_mode + 6].w * 16;
        tx0 = effdat[monochrome_mode + 6].tex0;
    }

#ifndef __vita__
    Reserve2DPacket(0x1000);

    c = ndpkt;

    pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(6, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

    pbuf[ndpkt].ul64[0] = tx0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

#endif
    for (j = 0; j < leaf_num; j++)
    {
        if (elo[j].fl != 2)
        {
            k = so[j];

            if (disp[k] != 0)
            {
                float render_buffer[4][12];
                float cr;
                float cg;
                float cb;
                float ca;

#ifndef __vita__
                pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, SCE_GS_SET_PRIM(SCE_GS_PRIM_TRISTRIP, 1, 1, 0, 1, 0, 1, 0, 0), SCE_GIF_PACKED, 3);
                pbuf[ndpkt++].ul64[1] = 0 \
                    | SCE_GS_RGBAQ << (4 * 0)
                    | SCE_GS_UV    << (4 * 1)
                    | SCE_GS_XYZF2 << (4 * 2);
#endif

                if (monochrome_mode != 0)
                {
                    gg = (elo[k].r + elo[k].g + elo[k].b) / 3;
                    bb = gg;
                    rr = gg;
                }
                else
                {
                    rr = elo[k].r;
                    gg = elo[k].g;
                    bb = elo[k].b;
                }

                cr = MikuPan_ConvertScaleColor(rr);
                cg = MikuPan_ConvertScaleColor(gg);
                cb = MikuPan_ConvertScaleColor(bb);
                ca = MikuPan_ConvertScaleColor(elo[k].a);

                for (i = 0; i < 4; i++)
                {
                    float u = (float)(i & 1 ? tw - 8 : 8) / (float)tw;
                    float v = (float)(i / 2 ? th - 8 : 8) / (float)th;

#ifndef __vita__
                    pbuf[ndpkt].ui32[0] = rr;
                    pbuf[ndpkt].ui32[1] = gg;
                    pbuf[ndpkt].ui32[2] = bb;
                    pbuf[ndpkt++].ui32[3] = elo[k].a;

                    pbuf[ndpkt].ui32[0] = i & 1 ? tw - 8 : 8;
                    pbuf[ndpkt].ui32[1] = i / 2 ? th - 8 : 8;
                    pbuf[ndpkt].ui32[2] = 0;
                    pbuf[ndpkt++].ui32[3] = 0;

                    pbuf[ndpkt].ui32[0] = ivec[k][i][0];
                    pbuf[ndpkt].ui32[1] = ivec[k][i][1];
                    pbuf[ndpkt].ui32[2] = ivec[k][i][2];
                    pbuf[ndpkt++].ui32[3] = i > 1 ? 0 : 0x8000;
#endif

                    EffectWriteTexturedVertex(&render_buffer[i][0],
                        u, v, cr, cg, cb, ca, gl_pos[k][i]);
                }

                MikuPan_RenderSprite3D((sceGsTex0 *)&tx0, &render_buffer[0][0]);
            }
        }
    }

#ifndef __vita__
    pbuf[c].ui32[0] = ndpkt + DMAend - c - 1;
#endif
}

void RunLeaf()
{
    int i;

    for(i = 0; i < 6; i++)
    {
        if (eff_leaf[i].flag != 0)
        {
            RunLeafSub(&eff_leaf[i]);
        }
    }
}

void light_rgb(sceVu0IVECTOR c0, sceVu0FMATRIX LocalLightMatrix, sceVu0FMATRIX LightColorMatrix, float *v0, float *v1, float *v2, float *c1)
{
    sceVu0FVECTOR vector;

    Vu0SubOuterProduct(vector, v0, v2, v1);
    Vu0Normalize(vector, vector);
#if EFFECT_OTH_NEON
    // Same column order as glm_mat4_mulv_neon. Keep normalization exact
    // and combine the two clamps, colour modulation and truncation in NEON.
    auto light = [](sceVu0FMATRIX m, float32x4_t v) {
        float32x4_t r = vmulq_n_f32(vld1q_f32(m[0]), vgetq_lane_f32(v, 0));
        r = vmlaq_n_f32(r, vld1q_f32(m[1]), vgetq_lane_f32(v, 1));
        r = vmlaq_n_f32(r, vld1q_f32(m[2]), vgetq_lane_f32(v, 2));
        r = vmlaq_n_f32(r, vld1q_f32(m[3]), vgetq_lane_f32(v, 3));
        return vminq_f32(vmaxq_f32(r, vdupq_n_f32(0.0f)), vdupq_n_f32(1.0f));
    };
    float32x4_t weights = light(LocalLightMatrix, vld1q_f32(vector));
    float32x4_t color = light(LightColorMatrix, vsetq_lane_f32(1.0f, weights, 3));
    vst1q_s32(c0, vcvtq_s32_f32(vmulq_f32(vld1q_f32(c1), color)));
#else
    Vu0ApplyMatrix(vector, LocalLightMatrix, vector);
    sceVu0ClampVector(vector, vector, 0.0f, 1.0f);
    vector[3] = 1.0f;
    Vu0ApplyMatrix(vector, LightColorMatrix, vector);
    sceVu0ClampVector(vector, vector, 0.0f, 1.0f);
    Vu0MulVector(vector, c1, vector);
    Vu0FTOI0Vector(c0, vector);
#endif
}

// On a hidden tick the springs still bounce and decay, but there is no
// height field to displace. Water drops use the separate RunRipple2 pool.
static void AdvanceCanalRipples(int no, sceVu0FVECTOR *vertices)
{
    for (int j = 0; j < 8; j++)
    {
        if (rip[j].sufno == no + 1)
        {
            RIPPLE2 *ripp = &rip[j];

            for (int i = 0; i < 275; i++)
            {
                RIPPLE2_M *rippm = &ripp->rip2m[i];
                const float lw = (int)(rippm->dist / 4);

                if (lw < ripp->time)
                {
                    float y = rippm->v * rippm->t - grav * rippm->t * rippm->t * 0.5f;

                    if (rippm->mode != 0)
                    {
                        y = -y;
                    }

                    if (stop_effects == 0)
                    {
                        if (y >= 0 && rippm->oy < 0.0f)
                        {
                            rippm->mode = 0;
                            rippm->v *= ydec;
                            rippm->t = 0.0f;
                        }
                        if (y <= 0.0f && rippm->oy > 0.0f)
                        {
                            rippm->mode = 1;
                            rippm->v *= ydec;
                            rippm->t = 0.0f;
                        }
                    }

                    if (rippm->v < 0.1f)
                    {
                        rippm->v = 0.0f;
                    }
                    else
                    {
                        if (stop_effects == 0)
                        {
                            rippm->oy = y;
                            rippm->t += 0.1f;
                        }

                        if (vertices)
                        {
                            float l = 1.0f - lw / ldec;
                            l = (l < 0.0f) ? 0.0f : l;
                            vertices[i][1] += -y * l;
                        }
                    }
                }
            }

            if (stop_effects == 0)
            {
                ripp->time += lvel;
            }
        }
    }
}

// The water world matrices contain only a translation. Keep the two
// additions separate so rounding matches ApplyMatrix then Get2PLength.
static inline float WaterDistance(const float *local, const float *origin)
{
    const float x = (local[0] + origin[0]) - camera.p[0];
    const float y = (local[1] + origin[1]) - camera.p[1];
    const float z = (local[2] + origin[2]) - camera.p[2];
    return sqrtf(fabsf(x * x + y * y + z * z));
}

static void ProjectCanal(sceVu0IVECTOR *screen, sceVu0FVECTOR *clip,
                         sceVu0FMATRIX &sm, sceVu0FMATRIX &cm, sceVu0FVECTOR *vertices, int count)
{
#if EFFECT_OTH_NEON
    // Both projections are live. The PS2 integer coordinates select
    // triangles, while the floating-point coordinates reach GXM.
    EffectMat4Neon s, c;
    EffectMat4NeonLoad(&s, &sm);
    EffectMat4NeonLoad(&c, &cm);
    for (int i = 0; i < count; ++i)
    {
        sceVu0FVECTOR a, b;
        EffectMat4NeonMulV(&s, vertices[i], a);
        EffectMat4NeonMulV(&c, vertices[i], b);
        // Keep the scalar reciprocals and the original W, as in libvu0.
        const float qs = 1.0f / a[3];
        const float qc = 1.0f / b[3];
        float32x4_t sv = vmulq_n_f32(vld1q_f32(a), qs);
        float32x4_t cv = vmulq_n_f32(vld1q_f32(b), qc);
        vst1q_s32(screen[i], vcvtq_s32_f32(vsetq_lane_f32(a[3], sv, 3)));
        vst1q_f32(clip[i], vsetq_lane_f32(b[3], cv, 3));
    }
#else
    sceVu0RotTransPersN(screen, sm, vertices, count, 1);
    sceVu0RotTransPersNF(clip, cm, vertices, count, 0);
#endif
}

u_char SetCanalSub(int no, float *mpos)
{
    int tagnum;
    int cnt;
    u_long reg;
    RIP_WORK1 rw1;
    RIP_WORK2 rw2;
    sceVu0FVECTOR rip_light0 = {0.0f, 0.1f, -1.0f, 1.0f};
    sceVu0FVECTOR rip_light1 = {0.0f, 1.0f, 0.0f, 1.0f};
    sceVu0FVECTOR rip_light2 = {0.0f, 0.1f, +1.0f, 1.0f};
    sceVu0FVECTOR rip_color0 = {1.5f, 1.6f, 1.8f, 1.0f};
    sceVu0FVECTOR rip_color1 = {0.1f, 0.1f, 0.1f, 1.0f};
    sceVu0FVECTOR rip_color2 = {0.0f, 0.0f, 0.1f, 1.0f};
    sceVu0FVECTOR rip_ambient = {0.0f, 0.0f, 0.0f, 0.0f};
    u_int clpx2 = 0xfd00;
    u_int clpy2 = 0xfd00;
    u_int clpz2 = 0xfffffff;
    int i;
    int j;
    int k;
    int t;
    int m;
    int n;
    int wix;
    int wiy;
    float f;
    float l;
    int v1;
    int v2;
    int v3;
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX gl_slm;
    sceVu0FVECTOR rw1_gl[275];
    sceVu0FVECTOR rw2_gl[15];
    sceVu0IVECTOR c0;
    sceVu0FVECTOR c1;
    sceVu0FVECTOR sufcol;
    sceVu0FMATRIX LightColorMatrix = {};
    sceVu0FMATRIX LocalLightMatrix = {};
    float far = 5500.0f;
    float near = 800.0f;
    int tt = 0x2000;

    // Rendering samples the old clocks. Both clocks advance on hidden ticks.
    const float phase = canaltm[no];
    t = (u_int)(texsc[no] * 16);
    if (stop_effects == 0)
    {
        canaltm[no] = 360.0f > canaltm[no] + cana3 ? canaltm[no] + cana3 : canaltm[no] + cana3 - 360.0f;
        texsc[no] = texsc[no] + 0.02f > 256.0f ? texsc[no] + 0.02f - 256.0f : texsc[no] + 0.02f;
    }

#ifdef __vita__
    if (mikupan_hidden_game_tick)
    {
        AdvanceCanalRipples(no, nullptr);
        return 0;
    }
#endif

    // Passing the work matrices to external VU routines makes their
    // sibling fields escape. Keep divisors constant on Cortex-A9.
    constexpr int width = 25, height = 11, baseWidth = 5, baseHeight = 3;
    rw1.tsw = canal_size[no][0] / 24.0f;
    rw1.tsh = canal_size[no][1] / 10.0f;
    rw2.tsw = canal_size[no][0] * 0.25f;
    rw2.tsh = canal_size[no][1] * 0.5f;

    Vu0CopyVector(rw1.bpos, mpos);
    Vu0CopyVector(rw2.bpos, mpos);

    rw1.bpos[1] += 80.0f;

    sufcol[2] = sufcol[1] = sufcol[0] = 255.0f;
    sufcol[3] = 0.0f;

    if (setlight != 0)
    {
        // The water grid faces -Y. Dot its normal with the direction
        // towards each light, then use those three weights as RGB inputs.
        float *directions[] = { rip_light0, rip_light1, rip_light2 };
        for (int light = 0; light < 3; ++light)
        {
            sceVu0FVECTOR unit;
            sceVu0Normalize(unit, directions[light]);
            for (int axis = 0; axis < 3; ++axis)
                LocalLightMatrix[axis][light] = -ligscl * unit[axis];
        }
        sceVu0CopyVector(LightColorMatrix[0], rip_color0);
        sceVu0CopyVector(LightColorMatrix[1], rip_color1);
        sceVu0CopyVector(LightColorMatrix[2], rip_color2);
        sceVu0CopyVector(LightColorMatrix[3], rip_ambient);
    }
    else
    {
        // An unlit surface uses the supplied vertex colour unchanged.
        LightColorMatrix[3][0] = LightColorMatrix[3][1] = LightColorMatrix[3][2] = 1.0f;
    }

    sceVu0UnitMatrix(wlm);
    sceVu0TransMatrix(wlm, wlm, rw1.bpos);
    sceVu0MulMatrix(rw1.slm, SgWSMtx, wlm);
    sceVu0MulMatrix(gl_slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);

    // With the default wavelengths, (x + 2, y - 3) has exactly
    // the same phase. Reuse its height before adding any ripples.
    const bool shared_phase = cana1 == 22.5f && cana2 == 15.0f;
    for (i = 0; i < width * height; i++)
    {
        wix = i % width;
        wiy = i / width;

        rw1.vt[i][0] = wix * rw1.tsw - canal_size[no][0] * 0.5f;
        if (shared_phase && wiy >= 3 && wix + 2 < width)
            rw1.vt[i][1] = rw1.vt[i - 3 * width + 2][1];
        else
        {
            f = wix * cana1 + wiy * cana2 + phase;
            rw1.vt[i][1] = SgSinf((f * PI) / 180.0f) * cana4;
        }
        rw1.vt[i][2] = wiy * rw1.tsh - canal_size[no][1] * 0.5f;
        rw1.vt[i][3] = 1.0f;

        rw1.tx[i] = (wix * 256) / (width - 1) * 16 + t;
        rw1.ty[i] = (wiy * 128) / (height - 1) * 16;
    }

    AdvanceCanalRipples(no, rw1.vt);

    for (i = 0; i < width * height; i++)
    {
        l = WaterDistance(rw1.vt[i], rw1.bpos);
        rw1.fg[i] = far <= l ? 0 : (l <= near ? 0xff : (u_int)(((far - l) * 255.0f) / (far - near)));
    }

    ProjectCanal(rw1.vtiw, rw1_gl, rw1.slm, gl_slm, rw1.vt, width * height);

    for (i = 0; i < width * height; i++)
    {
        rw1.clip[i] = 1;

        if ((rw1.vtiw[i][0] >= 0 && rw1.vtiw[i][0] < 0x300) || clpx2 < rw1.vtiw[i][0])
        {
            rw1.clip[i] = 0;
        }

        if ((rw1.vtiw[i][1] >= 0 && rw1.vtiw[i][1] < 0x300) || clpy2 < rw1.vtiw[i][1])
        {
            rw1.clip[i] = 0;
        }

        if ((rw1.vtiw[i][2] == 0) || clpz2 < rw1.vtiw[i][2])
        {
            rw1.clip[i] = 0;
        }
    }

    f = (setlight != 0 ? 255.0f : 128.0f) / (width * height);

    for (i = 0; i < width * height; i++)
    {
#ifdef __vita__
        // Rejected vertices can still be neighbours in a normal, but
        // their colours are never sampled by EffectDrawWaterGrid.
        if (!rw1.clip[i])
            continue;
#endif
        wix = i % width;
        wiy = i / width;

        // The last corner uses the opposite triangle. Elsewhere use the
        // top-left triangle of the nearest cell, including the two edges.
        if (wix == width - 1 && wiy == height - 1)
        {
            v1 = i - 1;
            v2 = i;
            v3 = i - width;
        }
        else
        {
            v1 = i - (wix == width - 1) - (wiy == height - 1 ? width : 0);
            v2 = v1 + width;
            v3 = v1 + 1;
        }

        if (setpoly != 0)
        {
            c1[2] = c1[1] = c1[0] = i * f;
            c1[3] = 0.0f;
            light_rgb(rw1.col[i], LocalLightMatrix, LightColorMatrix, rw1.vt[v1], rw1.vt[v2], rw1.vt[v3], c1);
        }
        else
        {
            light_rgb(rw1.col[i], LocalLightMatrix, LightColorMatrix, rw1.vt[v1], rw1.vt[v2], rw1.vt[v3], sufcol);
        }
    }

    sceVu0UnitMatrix(wlm);
    sceVu0TransMatrix(wlm, wlm, rw2.bpos);
    sceVu0MulMatrix(rw2.slm, SgWSMtx, wlm);
    sceVu0MulMatrix(gl_slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);

    for (i = 0; i < baseWidth * baseHeight; i++)
    {
        wix = i % baseWidth;
        wiy = i / baseWidth;

        rw2.vt[i][0] = wix * rw2.tsw - canal_size[no][0] * 0.5f;
        rw2.vt[i][1] = 0.0f;
        rw2.vt[i][2] = wiy * rw2.tsh - canal_size[no][1] * 0.5f;
        rw2.vt[i][3] = 1.0f;

        rw2.tx[i] = (wix * 256 / (baseWidth - 1)) * 16 - (t * 2 - tt);
        rw2.ty[i] = (wiy * 128 / (baseHeight - 1)) * 16;

        l = WaterDistance(rw2.vt[i], rw2.bpos);
        rw2.fg[i] = far <= l ? 0 : (l <= near ? 0xff : (u_int)(((far - l) * 255.0f) / (far - near)));
    }

    ProjectCanal(rw2.vtiw, rw2_gl, rw2.slm, gl_slm, rw2.vt, baseWidth * baseHeight);

    for (i = 0; i < baseWidth * baseHeight; i++)
    {
        rw2.clip[i] = 1;

        if ((rw2.vtiw[i][0] >= 0 && rw2.vtiw[i][0] < 0x300) || clpx2 < rw2.vtiw[i][0])
        {
            rw2.clip[i] = 0;
        }

        if ((rw2.vtiw[i][1] >= 0 && rw2.vtiw[i][1] < 0x300) || clpy2 < rw2.vtiw[i][1])
        {
            rw2.clip[i] = 0;
        }

        if ((rw2.vtiw[i][2] == 0) || clpz2 < rw2.vtiw[i][2])
        {
            rw2.clip[i] = 0;
        }
    }

    const float opacity = MikuPan_ConvertScaleColor(0x38);
    EffectDrawWaterGrid<width>(rw1_gl, 0x13, 0x14,
        [&](int v) { return rw1.clip[v]; },
        [&](int v) {
            return WaterSample{rw1.tx[v], rw1.ty[v], rw1.fg[v],
                WaterScaleColor(rw1.col[v][0]),
                WaterScaleColor(rw1.col[v][1]),
                WaterScaleColor(rw1.col[v][2]), opacity};
        });
    if (!setpoly)
    {
        const float white = MikuPan_ConvertScaleColor(0x80);
        const float alpha = MikuPan_ConvertScaleColor(0x30);
        EffectDrawWaterGrid<baseWidth>(rw2_gl, 0x13, 0x14,
            [&](int v) { return rw2.clip[v]; },
            [&](int v) { return WaterSample{rw2.tx[v], rw2.ty[v], rw2.fg[v], white, white, white, alpha}; });
    }

#ifndef __vita__
    Reserve2DPacket(0x1000);

    n = ndpkt;

    pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(8, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

    pbuf[ndpkt].ul64[0] = effdat[monochrome_mode + 54].tex0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_CLAMP_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_FOGCOL(0x13, 0x13, 0x14);
    pbuf[ndpkt++].ul64[1] = SCE_GS_FOGCOL;

    m = (height - 1) * width;

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, 2);
    pbuf[ndpkt++].ul64[1] = 0xf0;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_PRIM(SCE_GS_PRIM_TRISTRIP, 1, 1, 1, 1, 0, 1, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_PRIM;

    tagnum = ndpkt++;

    reg = 0;
    cnt = 0;

    for (i = 0; i < m; i++)
    {
        j = i + width;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_UV(rw1.tx[i], rw1.ty[i]);
        pbuf[ndpkt++].ul64[1] = SCE_GS_SET_RGBAQ((u_char)rw1.col[i][0], (u_char)rw1.col[i][1], (u_char)rw1.col[i][2], 0x38, 0x3f800000);

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_XYZF(rw1.vtiw[i][0], rw1.vtiw[i][1], rw1.vtiw[i][2], rw1.fg[i]);

        k = i % width ? rw1.clip[i-1] + rw1.clip[j-1] + rw1.clip[i] : 0;

        if (k >= 3)
        {
            reg |= (long long)(0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF2 << (4 * 2)
            ) << (cnt * 12);
        }
        else
        {
            reg |= (long long)(0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF3 << (4 * 2)
            ) << (cnt * 12);
        }
        pbuf[ndpkt++].ul64[1] = SCE_GS_SET_UV(rw1.tx[j], rw1.ty[j]);

        cnt++;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_RGBAQ((u_char)rw1.col[j][0], (u_char)rw1.col[j][1], (u_char)rw1.col[j][2], 0x38, 0x3f800000);
        pbuf[ndpkt++].ul64[1] = SCE_GS_SET_XYZF(rw1.vtiw[j][0], rw1.vtiw[j][1], rw1.vtiw[j][2], rw1.fg[j]);

        k = i % width ? rw1.clip[j-1] + rw1.clip[i] + rw1.clip[j] : 0;

        if (k >= 3)
        {
            reg |= (long long)(0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF2 << (4 * 2)
            ) << (cnt * 12);
        }
        else
        {
            reg |= (long long)(0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF3 << (4 * 2)
            ) << (cnt * 12);
        }

        cnt++;

        if (cnt > 3)
        {
            pbuf[tagnum].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, cnt * 3);
            pbuf[tagnum].ul64[1] = reg;

            tagnum = ndpkt++;

            reg = 0;
            cnt = 0;
        }
    }
    if (cnt >= 1)
    {
        pbuf[tagnum].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, cnt * 3);
        pbuf[tagnum].ul64[1] = reg;
    }
    else
    {
        ndpkt--;
    }

    if (setpoly == 0)
    {
        m = (baseHeight - 1) * baseWidth;

        pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, 2);
        pbuf[ndpkt++].ul64[1] = 0xf0;

        pbuf[ndpkt].ul64[0] = 0x17c;
        pbuf[ndpkt++].ul64[1] = 0;

        tagnum = ndpkt++;

        reg = 0;
        cnt = 0;

        for (i = 0; i < m; i++)
        {
            j = i + baseWidth;

            pbuf[ndpkt].ul64[0] = pbuf[ndpkt].ul64[0] = SCE_GS_SET_UV(rw2.tx[i], rw2.ty[i]);
            pbuf[ndpkt++].ul64[1] = SCE_GS_SET_RGBAQ(0x80, 0x80, 0x80, 0x30, 0x3f800000);

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_XYZF(rw2.vtiw[i][0], rw2.vtiw[i][1], rw2.vtiw[i][2], rw2.fg[i]);

            k = i % baseWidth ? rw2.clip[i-1] + rw2.clip[j-1] + rw2.clip[i] : 0;

            if (k >= 3)
            {
                reg |= (long long)(0 | SCE_GS_UV    << (4 * 0) | SCE_GS_RGBAQ << (4 * 1) | SCE_GS_XYZF2 << (4 * 2)) << (cnt * 12);
            }
            else
            {
                reg |= (long long)(0 | SCE_GS_UV    << (4 * 0) | SCE_GS_RGBAQ << (4 * 1) | SCE_GS_XYZF3 << (4 * 2)) << (cnt * 12);
            }
            pbuf[ndpkt++].ul64[1] = SCE_GS_SET_UV(rw2.tx[j], rw2.ty[j]);

            cnt++;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_RGBAQ(0x80, 0x80, 0x80, 0x30, 0x3f800000);
            pbuf[ndpkt++].ul64[1] = SCE_GS_SET_XYZF(rw2.vtiw[j][0], rw2.vtiw[j][1], rw2.vtiw[j][2], rw2.fg[j]);

            k = i % baseWidth ? rw2.clip[j-1] + rw2.clip[i] + rw2.clip[j] : 0;

            if (k >= 3)
            {
                reg |= (long long)(0 | SCE_GS_UV    << (4 * 0) | SCE_GS_RGBAQ << (4 * 1) | SCE_GS_XYZF2 << (4 * 2)) << (cnt * 12);
            }
            else
            {
                reg |= (long long)(0 | SCE_GS_UV    << (4 * 0) | SCE_GS_RGBAQ << (4 * 1) | SCE_GS_XYZF3 << (4 * 2)) << (cnt * 12);
            }

            cnt++;

            if (cnt > 3)
            {
                pbuf[tagnum].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, cnt * 3);
                pbuf[tagnum].ul64[1] = reg;

                tagnum = ndpkt++;

                reg = 0;
                cnt = 0;
            }
        }

        if (cnt >= 1)
        {
            pbuf[tagnum].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, cnt * 3);
            pbuf[tagnum].ul64[1] = reg;
        }
        else
        {
            ndpkt--;
        }
    }

    pbuf[n].ui32[0] = ndpkt + DMAend - n - 1;
#endif

    return 0;
}

void Call3DRipple(sceVu0FVECTOR bpos)
{
    static int m = 0;
    int i;
    int n;
    int vnumw;
    int vnumh;
    float cntw;
    float cnth;
    float tsw;
    float tsh;
    float x1;
    float x2;
    float x3;
    float z1;
    float z2;
    float z3;

    vnumw = 25;
    vnumh = 11;

    cntw = bpos[0];
    cnth = bpos[2];

    n = -1;

    if (
        bpos[0] < canal_bpos[0][0] + canal_size[0][0] * 0.5f &&
        bpos[0] > canal_bpos[0][0] - canal_size[0][0] * 0.5f &&
        bpos[2] < canal_bpos[0][2] + canal_size[0][1] * 0.5f &&
        bpos[2] > canal_bpos[0][2] - canal_size[0][1] * 0.5f
    )
    {
        n = 0;
    }

    if (
        bpos[0] < canal_bpos[1][0] + canal_size[1][0] * 0.5f &&
        bpos[0] > canal_bpos[1][0] - canal_size[1][0] * 0.5f &&
        bpos[2] < canal_bpos[1][2] + canal_size[1][1] * 0.5f &&
        bpos[2] > canal_bpos[1][2] - canal_size[1][1] * 0.5f
    )
    {
        n = 1;
    }

    if (
        bpos[0] < canal_bpos[2][0] + canal_size[2][0] * 0.5f &&
        bpos[0] > canal_bpos[2][0] - canal_size[2][0] * 0.5f &&
        bpos[2] < canal_bpos[2][2] + canal_size[2][1] * 0.5f &&
        bpos[2] > canal_bpos[2][2] - canal_size[2][1] * 0.5f
    )
    {
        n = 2;
    }

    if (n != -1)
    {
        m = (m + 1) % 8;

        tsw = canal_size[n][0] / 24.0f;
        tsh = canal_size[n][1] / 10.0f;

        for (i = 0; i < vnumh * vnumw; i++)
        {
            rip[m].rip2m[i].v = ini_yvel;
            rip[m].rip2m[i].t = 0.0f;
            rip[m].rip2m[i].oy = 0.0f;
            rip[m].rip2m[i].mode = 0;

            x1 = (int)(i % vnumw) * tsw - canal_size[n][0] * 0.5f;
            z1 = (int)(i / vnumw) * tsh - canal_size[n][1] * 0.5f;

            x2 = cntw - canal_bpos[n][0];
            z2 = cnth - canal_bpos[n][2];

            x3 = x2 - x1;
            z3 = z2 - z1;

            rip[m].rip2m[i].dist = SgSqrtf(x3 * x3 + z3 * z3) * 4.0f;
        }

        rip[m].time = 0.0f;
        rip[m].sufno = n + 1;
    }
}

void ContCanal()
{
    static sceVu0FVECTOR bcp = {27850.0f, 200.0f, 29300.0f, 1.0f};
    int n;

    if (R3_PRESSED() == 1)
    {
        Call3DRipple(bcp);
    }

    if (CIRCLE_PRESSED() != 0)
    {
        bcp[0] += 20.0f;
    }

    if (SQUARE_PRESSED() != 0)
    {
        bcp[0] -= 20.0f;
    }

    if (TRIANGLE_PRESSED() != 0)
    {
        bcp[2] += 20.0f;
    }

    if (CROSS_PRESSED() != 0)
    {
        bcp[2] -= 20.0f;
    }

    n = 0;

    if (
        (bcp[0] < canal_bpos[0][0] + canal_size[0][0] * 0.5f) &&
        (canal_bpos[0][0] - canal_size[0][0] * 0.5f < bcp[0]) &&
        (bcp[2] < canal_bpos[0][2] + canal_size[0][1] * 0.5f) &&
        (canal_bpos[0][2] - canal_size[0][1] * 0.5f < bcp[2])
    )
    {
        n = 1;
    }

    if (
        (bcp[0] < canal_bpos[1][0] + canal_size[1][0] * 0.5f) &&
        (canal_bpos[1][0] - canal_size[1][0] * 0.5f < bcp[0]) &&
        (bcp[2] < canal_bpos[1][2] + canal_size[1][1] * 0.5f) &&
        (canal_bpos[1][2] - canal_size[1][1] * 0.5f < bcp[2])
    )
    {
        n = 1;
    }

    if (
        (bcp[0] < canal_bpos[2][0] + canal_size[2][0] * 0.5f) &&
        (canal_bpos[2][0] - canal_size[2][0] * 0.5f < bcp[0]) &&
        (bcp[2] < canal_bpos[2][2] + canal_size[2][1] * 0.5f) &&
        (canal_bpos[2][2] - canal_size[2][1] * 0.5f < bcp[2])
    )
    {
        n = 1;
    }

    DrawPoint(bcp, n);
}

#include "data/eneface.h" // static SPRT_DAT eneface[];
int cont_facespr_tbl[3] = {0};
int cont_facespr_otbl[3] = {0};
FACESPIRIT_ST facespirit[3] = {0};

void SetCanal()
{
    int i;

    if (plyr_wrk.pr_info.room_no == R023_IKESU)
    {
        for (i = 0; i < 3; i++)
        {
            SetCanalSub(i, canal_bpos[i]);
        }
    }
}

void SetGlowOfAFirefly(float *p, float sc, u_char r1, u_char g1, u_char b1, u_char r2, u_char g2, u_char b2, u_char alp)
{
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FMATRIX fslm;
    sceVu0IVECTOR ipos;
    sceVu0FVECTOR fpos;
    sceVu0IVECTOR ivec[4];
    sceVu0FVECTOR fvec[4];
    sceVu0FVECTOR vpos;
    sceVu0FVECTOR vtw[4];
    sceVu0FVECTOR wpos[4] = {
        {-1.0f, +1.0f, 0.0f, 1.0f},
        {+1.0f, +1.0f, 0.0f, 1.0f},
        {-1.0f, -1.0f, 0.0f, 1.0f},
        {+1.0f, -1.0f, 0.0f, 1.0f},
    };
    float f;
    float rot_x;
    float rot_y;
    int i;
    int w;
    int n;

    Vu0CopyVector(vpos, p);
    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);
    sceVu0UnitMatrix(wlm);

    wlm[0][0] = wlm[1][1] = wlm[2][2] = sc;

    sceVu0RotMatrixX(wlm, wlm, rot_x);
    sceVu0RotMatrixY(wlm, wlm, rot_y);
    sceVu0TransMatrix(wlm, wlm, vpos);
    sceVu0MulMatrix(slm, SgWSMtx, wlm);
    sceVu0MulMatrix(fslm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);

    w = 0;

    for (i = 0; i < 4; i++)
    {
        sceVu0RotTransPers(ivec[i], slm, wpos[i], 0);
        sceVu0RotTransPersF(fvec[i], fslm, wpos[i], 0);

        if (0x5000 < ivec[i][0] - 0x5800U)
        {
            w = 1;
        }

        if (0x1c00 < ivec[i][1] - 0x7200U)
        {
            w = 1;
        }

        if (0xffff00 < ivec[i][2] - 0xffU)
        {
            w = 1;
        }
    }

    if (!w)
    {

        ipos[0] = (ivec[0][0] + ivec[3][0]) / 2;
        ipos[1] = (ivec[0][1] + ivec[3][1]) / 2;
        ipos[2] = (ivec[0][2] + ivec[3][2]) / 2;
        ipos[3] = 0;

        fpos[0] = (fvec[0][0] + fvec[3][0]) / 2;
        fpos[1] = (fvec[0][1] + fvec[3][1]) / 2;
        fpos[2] = (fvec[0][2] + fvec[3][2]) / 2;
        fpos[3] = 0.0f;

        n = (((ivec[3][1] - ivec[0][1]) / 2) < ((ivec[3][0] - ivec[0][0]) / 2) ? ((ivec[3][0] - ivec[0][0]) / 2) : ((ivec[3][1] - ivec[0][1]) / 2));
        f = n * 0.0625f;

        n = alp;

        SetEffSQITex(24, ipos, fpos[2], 1, f * 7.0f, f * 7.0f, r1, g1, b1, n / 4);
        SetEffSQITex(24, ipos, fpos[2], 1, f, f, r2, g2, b2, n);
    }
}

void SetFireflySub(FIREFLY *ffp)
{
    sceVu0FVECTOR pos;
    sceVu0FMATRIX mtx;
    int cnt = 20;
    float fw1;
    float fw2;
    float rate = 0.1f;
    float top = 0.0f;
    float under; // unused?
    float ph;

    if (ffp->time <= 0)
    {
        if (ffp->vel[2] != 0.0f)
        {
            fw1 = vu0Rand();
            fw1 = fw1 * 2.0f - 1.0f;
            fw1 = fw1 * 0.5f;

            if (ffp->npos[1] > 200.0f)
            {
                fw2 = (vu0Rand() - 1.0f) * 0.5f;
            }
            else if (ffp->npos[1] < top)
            {
                fw2 = vu0Rand() * 0.5f;
            }
            else
            {
                fw2 = (vu0Rand() * 2.0f - 1.0f) * 0.5f;
            }

            ffp->vel[0] = ffp->vel[0] + fw1 > 0.7f || ffp->vel[0] + fw1 < -0.7f ? ffp->vel[0] : ffp->vel[0] + fw1;
            ffp->vel[1] = ffp->vel[1] + fw2 > 0.7f || ffp->vel[1] + fw2 < -0.7f ? ffp->vel[1] : ffp->vel[1] + fw2;

            ffp->vel[0] *= rate;
            ffp->vel[1] *= rate;
        }

        ffp->time = cnt;
    }

    // No rotation is applied to this translation-only movement.
    sceVu0UnitMatrix(mtx);
    sceVu0TransMatrix(mtx,mtx,ffp->npos);
    sceVu0ApplyMatrix(pos,mtx,ffp->vel);

    Vu0CopyVector(ffp->bpos, ffp->npos);
    Vu0CopyVector(ffp->npos, pos);

    if (ffp->vel[2] != 0.0f)
    {
        fw1 = ((vu0Rand() * 2.0f) - 1.0f) / 5.0f;
        under = ffp->vel[2] + fw1;
        under = under < 10.0f ? 8.0f : (12.0f < under ? 12.0f : under);
        ffp->vel[2] = under * rate;
    }

    if (ffp->life >= 836)
    {
        ffp->alp = 900 - ffp->life;
    }
    else if (ffp->life < 65)
    {
        ffp->alp = ffp->life;
    }
    else
    {
        ph = ((((836 - ffp->life) * 1080.0f) / 772.0f) * PI);
        ffp->alp = (SgCosf(ph / 180.0f) + 1.0f) * 64.0f * 0.5f + 12.0f;
    }

    ffp->life--;
    ffp->time--;
}

void SetFirefly()
{
    static int wait = 0;
    static int no = 0;
    static FIREFLY ff[20];
    int i;
    float rate = 0.1f;
    sceVu0FVECTOR fpos;
    sceVu0FVECTOR draw_pos;
    sceVu0FVECTOR bpos = { 19800.0f, 100.0f, 36500.0f, 1.0f };
    sceVu0FMATRIX mtx;
    FIREFLY *ffp;

    if (plyr_wrk.pr_info.room_no == R022_NAKASU)
    {
        if (stop_effects == 0 && wait == 0)
        {
            ffp = &ff[no];

            Vu0CopyVector(ffp->npos, bpos);

            ffp->npos[0] = ffp->npos[0] + ((vu0Rand() * 2.0f) - 1.0f) * 7000.0f;
            ffp->npos[1] = ffp->npos[1] + ((vu0Rand() * 2.0f) - 1.0f) * 100.0f;
            ffp->npos[2] = ffp->npos[2] + ((vu0Rand() * 2.0f) - 1.0f) * 3000.0f;

            if (vu0Rand() * 2.0f < 1.0f)
            {
                ffp->vel[0] = 0.0f;
                ffp->vel[1] = 0.0f;
                ffp->vel[2] = 0.0f;
            }
            else
            {
                ffp->vel[0] = vu0Rand() * 2.0f - 1.0f;
                ffp->vel[1] = vu0Rand() * 2.0f - 1.0f;
                ffp->vel[2] = vu0Rand() * 5.0f + 10.0f;
            }

            ffp->vel[3] = 1.0f;
            ffp->time = 20;
            ffp->life = 900;
            ffp->vel[0] *= rate;
            ffp->vel[1] *= rate;
            ffp->vel[2] *= rate;

            sceVu0UnitMatrix(mtx);
            sceVu0TransMatrix(mtx, mtx,ffp->npos);
            sceVu0ApplyMatrix(fpos, mtx, ffp->vel);

            Vu0CopyVector(ffp->bpos, ffp->npos);
            Vu0CopyVector(ffp->npos, fpos);

            wait = 45;
            no = no + 1 >= 20 ? 0 : no + 1;
        }

        for (i = 0; i < 20; i++)
        {
            if (ff[i].life != 0)
            {
                if (stop_effects == 0)
                {
                    SetFireflySub(&ff[i]);
                }

#ifdef __vita__
                if (mikupan_hidden_game_tick)
                    continue;
#endif
                Vu0CopyVector(draw_pos, ff[i].npos);
                AddEffectRoomOffset(draw_pos);
                SetGlowOfAFirefly(draw_pos, 7.0f, 0xdc, 0xff, 0x80, 0x6a, 0xa0, 0x10, ff[i].alp);
            }
        }

        if (stop_effects == 0)
        {
            wait--;
        }
    }
}

void SetSky()
{
    float fx;
    float fz;
    float l;
    sceVu0FVECTOR ivec;
    //sceVu0IVECTOR ivec;
    sceVu0FVECTOR cpos;
    sceVu0FVECTOR rot;
    float length;
    float height;
    float sc_speed;
    int clip;
    int clpx2;
    int clpy2;
    u_int clpz2;
    float wline;
    u_int u1;
    u_int u2;
    u_int x1;
    u_int x2;
    u_int y1;
    u_int y2;
    u_int y_clamp;
    int hori;
    int hline;
    int c;
    int sky_tex;
    int sky_v_pixels;
    float tex_w;
    float tex_h;
    float uv_u1;
    float uv_u2;
    float uv_u_left;
    float uv_u_right;
    float uv_v_clamp;
    float uv_v_edge;
    float viewport_x;
    float viewport_y;
    float viewport_w;
    float viewport_h;
    float viewport_scale;
    float uv_pad;
    float ndc_1[2];
    float ndc_2[2];
    float ndc_clamp[2];
    float color;
    const float win_w = (float)MikuPan_GetWindowWidth();
    const float win_h = (float)MikuPan_GetWindowHeight();

    clpx2 = 0xc000;
    clpy2 = 0x8f00;
    clpz2 = 0xffffff;

    length = 5000.0f;
    wline = 400.0f;
    sc_speed = 6.0f;

    if (
        plyr_wrk.pr_info.room_no == R016_NAKANIWA || plyr_wrk.pr_info.room_no == R022_NAKASU ||
        plyr_wrk.pr_info.room_no == R021_URANIWA || plyr_wrk.pr_info.room_no == R024_TSUKIMI ||
        plyr_wrk.pr_info.room_no == R038_TYOUBOU || plyr_wrk.pr_info.room_no == R025_SANDO
    )
    {
        fx = (camera.i[0] - camera.p[0]) * (camera.i[0] - camera.p[0]);
        fz = (camera.i[2] - camera.p[2]) * (camera.i[2] - camera.p[2]);

        l = SgSqrtf(fx + fz);

        cpos[0] = camera.p[0] + ((camera.i[0] - camera.p[0]) * length) / l;
        cpos[1] = wline;
        cpos[2] = camera.p[2] + ((camera.i[2] - camera.p[2]) * length) / l;
        cpos[3] = 1.0f;

        sceVu0RotTransPersF(ivec, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), cpos, 0);
        //sceVu0RotTransPers(ivec, SgWSMtx, cpos, 0);

        clip = 0;

        if (ivec[0] < 0x4000 || clpx2 < ivec[0])
        {
            clip = 1;
        }

        if (ivec[1] < 0x7800 || clpy2 < ivec[1])
        {
            clip = 1;
        }
        if ((ivec[2] >= 0 && ivec[2] < 0xf) || ivec[2] > clpz2)
        {
            clip = 1;
        }

        //if (!clip)
        {
            GetTrgtRot(camera.p, camera.i, rot, 2);

            hori = (int)((1.0f - ivec[1]) * (PS2_CENTER_Y * 0.5f));
            hline = hori < 128 ? 128 : (352 < hori ? 352 : hori);

            height = (rot[1] * 256.0f) * sc_speed / PI;
            while (height <    0.0f) height += 256.0f;
            while (height >= 256.0f) height -= 256.0f;

            x1 = 0x6c00;
            x2 = 0x9400;

            y1 = (u_int)((1936.0f + (float)hori) * 16.0f);
            y2 = (u_int)((1936.0f + (float)(hori - hline)) * 16.0f);

            { // MACRO ?
            sceVu0IVECTOR ivec = {0};
            ((float *)ivec)[0] = height;
            ((float *)ivec)[1] = height + 639.0f;
            _ftoi4(ivec, (float *)ivec);
            u1 = ivec[0];
            u2 = ivec[1];
            }

            sky_tex = monochrome_mode + 50;
            tex_w = (float)effdat[sky_tex].w;
            tex_h = (float)effdat[sky_tex].h;

            if (tex_w <= 0.0f || tex_h <= 0.0f)
            {
                sceGsTex0 *tex0 = (sceGsTex0 *)&effdat[sky_tex].tex0;
                tex_w = (float)(1 << tex0->TW);
                tex_h = (float)(1 << tex0->TH);
            }

            uv_u1 = ((float)u1 / 16.0f) / tex_w;
            uv_u2 = ((float)u2 / 16.0f) / tex_w;
            MikuPan_GetPS2Viewport((int)win_w, (int)win_h, &viewport_x, &viewport_y, &viewport_w, &viewport_h, &viewport_scale);
            uv_pad = viewport_scale > 0.0f ? ((viewport_x / viewport_scale) * ((uv_u2 - uv_u1) / PS2_RESOLUTION_X_FLOAT)) : 0.0f;
            uv_u_left = uv_u1 - uv_pad;
            uv_u_right = uv_u2 + uv_pad;
            sky_v_pixels = hline < (int)tex_h ? hline : (int)tex_h;
            uv_v_edge = (tex_h - 0.5f) / tex_h;
            uv_v_clamp = (float)sky_v_pixels / tex_h;

            if (uv_v_clamp >= 1.0f)
            {
                uv_v_clamp = uv_v_edge;
            }

            y_clamp = (u_int)((1936.0f + (float)(hori - sky_v_pixels)) * 16.0f);

            MikuPan_ConvertPs2GSSubPixelToNDC(ndc_1, win_w, win_h, x1, y1);
            MikuPan_ConvertPs2GSSubPixelToNDC(ndc_2, win_w, win_h, x2, y2);
            MikuPan_ConvertPs2GSSubPixelToNDC(ndc_clamp, win_w, win_h, x2, y_clamp);
            ndc_1[0] = -1.0f;
            ndc_2[0] =  1.0f;

            Reserve2DPacket(0x1000);

            c = ndpkt;

            pbuf[ndpkt].ul128 = u_long128_from_u64(0);

            pbuf[ndpkt++].ui32[0] = DMAend;

            pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(7, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
            pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

            pbuf[ndpkt].ul64[0] = 0;
            pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

            pbuf[ndpkt].ul64[0] = effdat[sky_tex].tex0;
            pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
            pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 0);
            pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
            pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
            pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

            pbuf[ndpkt].ul64[0] = SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_CLAMP, 0, 0, 0, 0);
            pbuf[ndpkt++].ul64[1] = SCE_GS_CLAMP_1;

            pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 342, SCE_GIF_PACKED, 5);
            pbuf[ndpkt++].ul64[1] = 0 \
                | SCE_GS_RGBAQ << (4 * 0)
                | SCE_GS_UV    << (4 * 1)
                | SCE_GS_XYZF2 << (4 * 2)
                | SCE_GS_UV    << (4 * 3)
                | SCE_GS_XYZF2 << (4 * 4);

            color = (float)0x40 / 128.0f;
            float buffer[4][12] = {
                {uv_u_left, 0.0f, 0.0f, 0.0f, color, color, color, MikuPan_ConvertScaleColor(0x80), ndc_1[0], ndc_1[1], 1.0f, 1.0f},
                {uv_u_right, 0.0f, 0.0f, 0.0f, color, color, color, MikuPan_ConvertScaleColor(0x80), ndc_2[0], ndc_1[1], 1.0f, 1.0f},
                {uv_u_left, uv_v_clamp, 0.0f, 0.0f, color, color, color, MikuPan_ConvertScaleColor(0x80), ndc_1[0], ndc_clamp[1], 1.0f, 1.0f},
                {uv_u_right, uv_v_clamp, 0.0f, 0.0f, color, color, color, MikuPan_ConvertScaleColor(0x80), ndc_2[0], ndc_clamp[1], 1.0f, 1.0f},
            };

            MikuPan_RenderSprite3D((sceGsTex0 *)&effdat[sky_tex].tex0, &buffer[0][0]);

            if (sky_v_pixels < hline)
            {
                float clamp_buffer[4][12] = {
                    {uv_u_left, uv_v_edge, 0.0f, 0.0f, color, color, color, MikuPan_ConvertScaleColor(0x80), ndc_1[0], ndc_clamp[1], 1.0f, 1.0f},
                    {uv_u_right, uv_v_edge, 0.0f, 0.0f, color, color, color, MikuPan_ConvertScaleColor(0x80), ndc_2[0], ndc_clamp[1], 1.0f, 1.0f},
                    {uv_u_left, uv_v_edge, 0.0f, 0.0f, color, color, color, MikuPan_ConvertScaleColor(0x80), ndc_1[0], ndc_2[1], 1.0f, 1.0f},
                    {uv_u_right, uv_v_edge, 0.0f, 0.0f, color, color, color, MikuPan_ConvertScaleColor(0x80), ndc_2[0], ndc_2[1], 1.0f, 1.0f},
                };

                MikuPan_RenderSprite3D((sceGsTex0 *)&effdat[sky_tex].tex0, &clamp_buffer[0][0]);
            }

            /// RGBA
            pbuf[ndpkt].ui32[0] = 0x40;
            pbuf[ndpkt].ui32[1] = 0x40;
            pbuf[ndpkt].ui32[2] = 0x40;
            pbuf[ndpkt++].ui32[3] = 0x80;

            /// UV
            pbuf[ndpkt].ui32[0] = u1;
            pbuf[ndpkt].ui32[1] = 0;
            pbuf[ndpkt].ui32[2] = 0;
            pbuf[ndpkt++].ui32[3] = 0;

            /// XYZF2
            pbuf[ndpkt].ui32[0] = x1;
            pbuf[ndpkt].ui32[1] = y1;
            pbuf[ndpkt].ui32[2] = 0;
            pbuf[ndpkt++].ui32[3] = 0x8000;

            /// UV
            pbuf[ndpkt].ui32[0] = u2;
            pbuf[ndpkt].ui32[1] = hline * 16;
            pbuf[ndpkt].ui32[2] = 0;
            pbuf[ndpkt++].ui32[3] = 0;

            /// XYZF2
            pbuf[ndpkt].ui32[0] = x2;
            pbuf[ndpkt].ui32[1] = y2;
            pbuf[ndpkt].ui32[2] = 0;
            pbuf[ndpkt++].ui32[3] = 0;

            pbuf[c].ui32[0] = ndpkt + DMAend - c - 1;
        }
    }
}

void SetPond()
{
    static float wave = 0.0f;
    static float texsc = 0.0f;
    int i;
    int j;
    int k;
    int t;
    int m;
    int n;
    int tagnum;
    int cnt;
    int wix;
    int wiy;
    int pnumw;
    int pnumh;
    int vnumw;
    int vnumh;
    u_int clpx2;
    u_int clpy2;
    u_int clpz2;
    float f;
    float l;
    float tsh;
    float fcana2;
    float fcana3;
    float fcana4;
    float far;
    float near;
    u_long reg;
#ifdef __vita__
    struct { u_int tx, ty, fg, alp; } txw[1089];
#else
    TEX_WORK txw[1089];
#endif
    sceVu0FVECTOR bpos = {19000.0f, 630.0f, 38000.0f, 1.0f};
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FMATRIX gl_slm;
    sceVu0FVECTOR wfv;
    sceVu0FVECTOR gl_pos[1089];

    clpx2 = 0xfd00;
    clpy2 = 0xfd00;
    clpz2 = 0x0fffffff;

    fcana2 = 90.0f;
    // fcana3 = ???
    fcana4 = 16.0f;

    far = 5500.0f;
    near = 2000.0f;

    if (plyr_wrk.pr_info.room_no != R022_NAKASU || EnemyUseJudge(0) != 0)
    {
        return;
    }

    // Preserve the original asymmetric scroll step at the wrap boundary.
    const float phase = wave;
    t = (u_int)(texsc * fcana4);
    if (stop_effects == 0)
    {
        wave = wave + 1.0f < 360.0f ? wave + 1.0f : wave + 1.0f - 360.0f;
        texsc = texsc + 0.015f > 512.0f ? (texsc + 0.015f) - 512.0f : texsc + 0.01f;
    }

#ifdef __vita__
    if (mikupan_hidden_game_tick)
        return;
#endif

    pnumw = 0x20;
    pnumh = 0x20;
    vnumw = 0x21;
    vnumh = 0x21;

    tsh = 625.0f;
    AddEffectRoomOffset(bpos);

    sceVu0UnitMatrix(wlm);
    sceVu0TransMatrix(wlm, wlm, bpos);
#ifndef __vita__
    sceVu0MulMatrix(slm, SgWSMtx, wlm);
#endif
    sceVu0MulMatrix(gl_slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);

#if EFFECT_OTH_NEON
    EffectMat4Neon clip;
    EffectMat4NeonLoad(&clip, &gl_slm);
#endif

    // 33 by 33 points, 65 distinct sums of integer multiples of 90.
    // Avoid reducing modulo 360: SgSinf has its own range reduction.
    float heights[65];
    for (i = 0; i < vnumw + vnumh - 1; ++i)
    {
        f = i * fcana2 + phase;
        heights[i] = SgSinf((f * PI) / 180.0f) * fcana4;
    }

    for (i = 0; i < vnumw*vnumh; i++)
    {
        wix = i % vnumw;
        wiy = i / vnumw;

        wfv[0] = wix * tsh - 10000.0f;
        wfv[1] = heights[wix + wiy];
        wfv[2] = wiy * tsh - 10000.0f;
        wfv[3] = 1.0f;

        txw[i].tx = ((wix * 512) / pnumw) * 16 + t;
        txw[i].ty = ((wiy * 256) / pnumh) * 16;

        l = WaterDistance(wfv, bpos);

        txw[i].fg = far <= l ? 0 : (l <= near ? 0xff : ((far - l) * 255.0f) / (far - near));
        txw[i].alp = ((0x80 - (txw[i].fg / 2) & 0xffff) / 2) + 0x40;

#if EFFECT_OTH_NEON
        EffectMat4NeonMulV(&clip, wfv, gl_pos[i]);
#else
        sceVu0ApplyMatrix(gl_pos[i], gl_slm, wfv);
#endif
#ifndef __vita__
        sceVu0RotTransPers(txw[i].iv, slm, wfv, 1);

        txw[i].cl = 1;

        if ((txw[i].iv[0] >= 0 && txw[i].iv[0] < 0x300) || clpx2 < txw[i].iv[0])
        {
            txw[i].cl = 0;
        }

        if ((txw[i].iv[1] >= 0 && txw[i].iv[1] < 0x300) || clpy2 < txw[i].iv[1])
        {
            txw[i].cl = 0;
        }

        if (txw[i].iv[2] == 0 || clpz2 < txw[i].iv[2])
        {
            txw[i].cl = 0;
        }
#endif
    }

    const float white = MikuPan_ConvertScaleColor(0x80);
    // Keep W and both triangles so the GPU clips cells crossing the camera.
    // The per-vertex visibility flags still drive the legacy GS packet below.
    EffectDrawWaterGrid<33, true>(gl_pos, 0x0a, 0x0a,
        [](int) { return true; },
        [&](int v) {
            return WaterSample{txw[v].tx, txw[v].ty, (int)txw[v].fg, white, white, white,
                               WaterScaleColor(txw[v].alp)};
        });

#ifndef __vita__
    Reserve2DPacket(0x1000);

    n = ndpkt;
    m = (pnumw + 1) * pnumh;

    pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(8, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

    pbuf[ndpkt].ul64[0] = effdat[monochrome_mode + 54].tex0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_CLAMP_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_FOGCOL(0xa, 0xa, 0xa);
    pbuf[ndpkt++].ul64[1] = SCE_GS_FOGCOL;


    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, 2);
    pbuf[ndpkt++].ul64[1] = (u_long)0xf0;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_PRIM(SCE_GS_PRIM_TRISTRIP, 1, 1, 1, 1, 0, 1, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_PRIM;

    tagnum = ndpkt;
    ndpkt++;

    reg = 0;
    cnt = 0;

    for (i = 0; i < m; i++)
    {
        j = i + pnumw+1;

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_UV(txw[i].tx, txw[i].ty);
        pbuf[ndpkt++].ul64[1] = SCE_GS_SET_RGBAQ(0x80, 0x80, 0x80, txw[i].alp, 0x3f800000);

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_XYZF(txw[i].iv[0], txw[i].iv[1], txw[i].iv[2], txw[i].fg);

        k = i % (pnumw+1) ? txw[i-1].cl + txw[j-1].cl + txw[i].cl : 0;

        if (k >= 3)
        {
            reg |= (long long)(0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF2 << (4 * 2)
            ) << (cnt * 12);
        }
        else
        {
            reg |= (long long)(0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF3 << (4 * 2)
            ) << (cnt * 12);
        }
        pbuf[ndpkt++].ul64[1] = SCE_GS_SET_UV(txw[j].tx, txw[j].ty);

        pbuf[ndpkt].ul64[0] = SCE_GS_SET_RGBAQ(0x80, 0x80, 0x80, txw[j].alp, 0x3f800000);
        pbuf[ndpkt++].ul64[1] = SCE_GS_SET_XYZF(txw[j].iv[0], txw[j].iv[1], txw[j].iv[2], txw[j].fg);

        cnt++;

        k = i % (pnumw+1) ? txw[j-1].cl + txw[i].cl + txw[j].cl : 0;

        if (k >= 3)
        {
            reg |= (long long)(0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF2 << (4 * 2)
            ) << (cnt * 12);
        }
        else
        {
            reg |= (long long)(0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF3 << (4 * 2)
            ) << (cnt * 12);
        }

        cnt++;

        if (cnt > 3)
        {
            pbuf[tagnum].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, cnt * 3);
            pbuf[tagnum].ul64[1] = reg;

            tagnum = ndpkt;
            ndpkt++;

            reg = 0;
            cnt = 0;
        }
    }

    if (cnt >= 1)
    {
        pbuf[tagnum].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, cnt * 3);
        pbuf[tagnum].ul64[1] = reg;
    }
    else
    {
        ndpkt--;
    }

    pbuf[n].ui32[0] = ndpkt + DMAend - n - 1;
#endif
}

void SetHaze_Pond_SW(int sw)
{
    init_haze_pond = sw;
}

int GetHaze_Pond_SW()
{
    return init_haze_pond;
}

void SetHaze_Pond()
{
    int i;
    int c;
    float far;
    float near;
    float dist;
    float wline;
    float ang;
    float maxalp;
    float lft;
    float rht;
    float fx;
    float fz;
    float l;
    float ll;
    sceVu0IVECTOR ivec;
    sceVu0FVECTOR cpos;
    sceVu0FVECTOR gl_cpos;
    sceVu0FVECTOR rot;
    sceVu0FVECTOR rw1;
    sceVu0FVECTOR rw2;
    HAZE_WORK hw[10];
    float gl_z[10];
    static HAZE_NUMS hn[10];
    long long v2;

    if ((plyr_wrk.pr_info.room_no != R022_NAKASU && plyr_wrk.pr_info.room_no != R016_NAKANIWA) || realtime_scene_flg != 0 || init_haze_pond == 0)
    {
        return;
    }

    maxalp = 128.0f;
    dist = 500.0f;
    near = 800.0f;
    far   = 5000.0f;

    if (init_pond != 0)
    {
        for (i = 0; i < 10; i++)
        {
            hn[i].scr = vu0Rand() * 128.0f;
            hn[i].mov = vu0Rand() * 0.15f - 0.05f;
            hn[i].lng = near + (float)(9 - i) * dist;
        }
    }

    if (hn[9].lng < near)
    {
        for (i = 9; i > 0; i--)
        {
            hn[i].lng = hn[i].lng + dist;
            hn[i].scr = hn[i-1].scr;
            hn[i].mov = hn[i-1].mov;
        }

        hn[0].lng = hn[0].lng + dist;
        hn[0].scr = vu0Rand() * 128.0f;
        hn[0].mov = vu0Rand() * 0.15f - 0.05f;
    }

    if (hn[9].lng >= (dist+near))
    {
        for (i = 0; i < 9; i++)
        {
            hn[i].lng = hn[i].lng - dist;
            hn[i].scr = hn[i+1].scr;
            hn[i].mov = hn[i+1].mov;
        }

        hn[9].lng = hn[9].lng - dist;
        hn[9].scr = vu0Rand() * 128.0f;
        hn[9].mov = vu0Rand() * 0.15f - 0.05f;
    }

    const float dx = camera.i[0] - camera.p[0];
    const float dz = camera.i[2] - camera.p[2];
    const float length = SgSqrtf(dx * dx + dz * dz);
    GetTrgtRot(camera.p, camera.i, rot, 2);
    {
        float eff_hw_val, eff_hh_val;
        MikuPan_GetFullScreenHalfExtent(&eff_hw_val, &eff_hh_val);
        for (i = 0; i < 10; i++)
        {
            hw[i].x1 = (int)((-eff_hw_val + 2048.0f) * 16.0f);
            hw[i].x2 = (int)((eff_hw_val + 2048.0f) * 16.0f);
        }
    }

    for (i = 0; i < 10; i++)
    {
        cpos[0] = camera.p[0] + (dx * hn[i].lng) / length;
        cpos[1] = 330.0f;
        cpos[2] = camera.p[2] + (dz * hn[i].lng) / length;
        cpos[3] = 1.0f;

        if (init_pond != 0)
        {
            Vu0CopyVector(hn[i].oposp, cpos);
            Vu0CopyVector(hn[i].oposc, camera.p);
        }

        if (CamChangeCheck() == 0)
        {
            GetTrgtRot(hn[i].oposc, hn[i].oposp, rw1, 2);
            GetTrgtRot(hn[i].oposc, camera.p, rw2, 2);

            ang = rw2[1] - rw1[1];

            while (ang < -PI) ang += PI2;
            while (ang >= PI) ang -= PI2;

            fx = camera.p[0] - hn[i].oposc[0];
            fz = camera.p[2] - hn[i].oposc[2];

            l = SgSqrtf(fx * fx + fz * fz);

            ll = l * SgCosf(ang);

            hn[i].lng = hn[i].lng - ll;
        }

        Vu0CopyVector(hn[i].oposp, cpos);
        Vu0CopyVector(hn[i].oposc, camera.p);

        const float scroll = hn[i].scr;
        if (stop_effects == 0)
            hn[i].scr += hn[i].mov;
#ifdef __vita__
        if (mikupan_hidden_game_tick)
            continue;
#endif
        cpos[0] = camera.p[0] + (dx * hn[i].lng) / length;
        cpos[1] = 330.0f;
        cpos[2] = camera.p[2] + (dz * hn[i].lng) / length;
        cpos[3] = 1.0f;

        sceVu0RotTransPers(ivec, SgWSMtx, cpos, 0);
        sceVu0RotTransPersF(gl_cpos, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), cpos, 0);
        gl_z[i] = gl_cpos[2];

        wline = (rot[1] * 128.0f) / PI;
        wline += scroll;

        v2 = 0x400; // long var ???

        while (wline < 0.0f) wline += 128.0f;
        while (wline >= 128.0f) wline -= 128.0f;

        hw[i].y1 = ivec[1];
        hw[i].y2 = (u_int)ivec[1] - 0x300u;
        hw[i].zz = ivec[2];
        hw[i].u1 = wline * 16;
        hw[i].u2 = (wline + 128.0f) * 16;
        hw[i].v1 = 0;
        hw[i].v2 = v2;
    }

#ifdef __vita__
    if (mikupan_hidden_game_tick)
    {
        init_pond = 0;
        return;
    }
#endif

    for (i = 1; i < 10; i++)
    {
        hw[i].alp = ((hn[i].lng - near) * maxalp) / (dist * 9);
    }

    hw[0].alp = (((far + near) - hn[0].lng) * maxalp) / dist;

    if (rot[1] < DEG2RAD(30) && -DEG2RAD(45) < rot[1])
    {
        lft = 1.0f;
        rht = 1.0f;
    }

    if (DEG2RAD(130) <= rot[1] || rot[1] <= DEG2RAD(-135))
    {
        lft = 0.0f;
        rht = 0.0f;
    }

    if (DEG2RAD(30) <= rot[1] && rot[1] < DEG2RAD(80))
    {
        lft = 1.0f;
        rht = (DEG2RAD(80) - rot[1]) / DEG2RAD(50);
    }

    if (DEG2RAD(80) <= rot[1] && rot[1] < DEG2RAD(130))
    {
        lft = (DEG2RAD(130) - rot[1]) / DEG2RAD(50);
        rht = 0.0f;
    }

    if (rot[1] <= DEG2RAD(-45) && DEG2RAD(-90) < rot[1])
    {
        lft = (DEG2RAD(-90) - rot[1]) / DEG2RAD(-45);
        rht = 1.0f;
    }

    if (rot[1] <= DEG2RAD(-90) && DEG2RAD(-135) < rot[1])
    {
        lft = 0.0f;
        rht = (DEG2RAD(-135) - rot[1]) / DEG2RAD(-45);
    }

    if (35000.0f < camera.p[2])
    {
        l = (40000.0f - camera.p[2]) / 5000.0f;
    }
    else
    {
        l = 1.0f;
    }

    lft = 1.0f - (1.0f - lft) * l;
    rht = 1.0f - (1.0f - rht) * l;

#ifndef __vita__
    Reserve2DPacket(0x1000);

    c = ndpkt;

    pbuf[ndpkt].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt++].ui32[0] = DMAend;

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(7, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

    pbuf[ndpkt].ul64[0] = effdat[monochrome_mode + 10].tex0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_CLAMP_1;

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(40, SCE_GS_TRUE, SCE_GS_TRUE, SCE_GS_SET_PRIM(SCE_GS_PRIM_TRISTRIP, 1, 1, 0, 1, 0, 1, 0, 0), SCE_GIF_PACKED, 3);
    pbuf[ndpkt++].ul64[1] = 0 \
                | SCE_GS_RGBAQ << (4 * 0)
                | SCE_GS_UV    << (4 * 1)
                | SCE_GS_XYZF2 << (4 * 2);

    for (i = 0; i < 10; i++)
    {
        pbuf[ndpkt].ui32[0] = 0x44;
        pbuf[ndpkt].ui32[1] = 0x44;
        pbuf[ndpkt].ui32[2] = 0x44;
        pbuf[ndpkt++].ui32[3] = MikuPan_TruncateUnsigned(hw[i].alp * lft);

        pbuf[ndpkt].ui32[0] = hw[i].u1;
        pbuf[ndpkt].ui32[1] = hw[i].v1;
        pbuf[ndpkt].ui32[2] = 0;
        pbuf[ndpkt++].ui32[3] = 0;

        pbuf[ndpkt].ui32[0] = hw[i].x1;
        pbuf[ndpkt].ui32[1] = hw[i].y1;
        pbuf[ndpkt].ui32[2] = hw[i].zz;
        pbuf[ndpkt++].ui32[3] = 0x8000;

        pbuf[ndpkt].ui32[0] = 0x44;
        pbuf[ndpkt].ui32[1] = 0x44;
        pbuf[ndpkt].ui32[2] = 0x44;
        pbuf[ndpkt++].ui32[3] = MikuPan_TruncateUnsigned(hw[i].alp * lft);

        pbuf[ndpkt].ui32[0] = hw[i].u1;
        pbuf[ndpkt].ui32[1] = hw[i].v2;
        pbuf[ndpkt].ui32[2] = 0;
        pbuf[ndpkt++].ui32[3] = 0;

        pbuf[ndpkt].ui32[0] = hw[i].x1;
        pbuf[ndpkt].ui32[1] = hw[i].y2;
        pbuf[ndpkt].ui32[2] = hw[i].zz;
        pbuf[ndpkt++].ui32[3] = 0x8000;

        pbuf[ndpkt].ui32[0] = 0x44;
        pbuf[ndpkt].ui32[1] = 0x44;
        pbuf[ndpkt].ui32[2] = 0x44;
        pbuf[ndpkt++].ui32[3] = MikuPan_TruncateUnsigned(hw[i].alp * rht);

        pbuf[ndpkt].ui32[0] = hw[i].u2;
        pbuf[ndpkt].ui32[1] = hw[i].v1;
        pbuf[ndpkt].ui32[2] = 0;
        pbuf[ndpkt++].ui32[3] = 0;

        pbuf[ndpkt].ui32[0] = hw[i].x2;
        pbuf[ndpkt].ui32[1] = hw[i].y1;
        pbuf[ndpkt].ui32[2] = hw[i].zz;
        pbuf[ndpkt++].ui32[3] = 0;

        pbuf[ndpkt].ui32[0] = 0x44;
        pbuf[ndpkt].ui32[1] = 0x44;
        pbuf[ndpkt].ui32[2] = 0x44;
        pbuf[ndpkt++].ui32[3] = MikuPan_TruncateUnsigned(hw[i].alp * rht);

        pbuf[ndpkt].ui32[0] = hw[i].u2;
        pbuf[ndpkt].ui32[1] = hw[i].v2;
        pbuf[ndpkt].ui32[2] = 0;
        pbuf[ndpkt++].ui32[3] = 0;

        pbuf[ndpkt].ui32[0] = hw[i].x2;
        pbuf[ndpkt].ui32[1] = hw[i].y2;
        pbuf[ndpkt].ui32[2] = hw[i].zz;
        pbuf[ndpkt++].ui32[3] = 0;
    }

#endif
    {
        int haze_tex = monochrome_mode + 10;
        float tex_w = EffectTextureWidth(haze_tex);
        float tex_h = EffectTextureHeight(haze_tex);
        float render_buffer[10 * 6][12];
        int out = 0;

        for (i = 0; i < 10; i++)
        {
            EffectWriteScreenTexturedVertex(&render_buffer[out++][0],
                hw[i].u1, hw[i].v1, tex_w, tex_h,
                hw[i].x1, hw[i].y1, gl_z[i],
                0x44, 0x44, 0x44, (int)(hw[i].alp * lft));
            EffectWriteScreenTexturedVertex(&render_buffer[out++][0],
                hw[i].u1, hw[i].v2, tex_w, tex_h,
                hw[i].x1, hw[i].y2, gl_z[i],
                0x44, 0x44, 0x44, (int)(hw[i].alp * lft));
            EffectWriteScreenTexturedVertex(&render_buffer[out++][0],
                hw[i].u2, hw[i].v1, tex_w, tex_h,
                hw[i].x2, hw[i].y1, gl_z[i],
                0x44, 0x44, 0x44, (int)(hw[i].alp * rht));

            EffectWriteScreenTexturedVertex(&render_buffer[out++][0],
                hw[i].u1, hw[i].v2, tex_w, tex_h,
                hw[i].x1, hw[i].y2, gl_z[i],
                0x44, 0x44, 0x44, (int)(hw[i].alp * lft));
            EffectWriteScreenTexturedVertex(&render_buffer[out++][0],
                hw[i].u2, hw[i].v2, tex_w, tex_h,
                hw[i].x2, hw[i].y2, gl_z[i],
                0x44, 0x44, 0x44, (int)(hw[i].alp * rht));
            EffectWriteScreenTexturedVertex(&render_buffer[out++][0],
                hw[i].u2, hw[i].v1, tex_w, tex_h,
                hw[i].x2, hw[i].y1, gl_z[i],
                0x44, 0x44, 0x44, (int)(hw[i].alp * rht));
        }

        MikuPan_RenderTexturedTriangles3DWithState(
            (sceGsTex0 *)&effdat[haze_tex].tex0,
            &render_buffer[0][0],
            out,
            0,
            MIKUPAN_GPU_BLEND_NORMAL);
    }

#ifndef __vita__
    pbuf[c].ui32[0] = ndpkt + DMAend - c - 1;
#endif

    if (init_pond != 0)
    {
        init_pond = 0;
    }
}

void DrawNewPerticleSub(int num, sceVu0FVECTOR *pos, u_char r1, u_char g1, u_char b1, u_char r2, u_char g2, u_char b2, u_char a)
{
    u_int clpx2;
    u_int clpy2;
    u_int clpz2;
    u_char rr1;
    u_char gg1;
    u_char bb1;
    u_char rr2;
    u_char gg2;
    u_char bb2;
    int i;
    int j;
    int k;
    int n;
    int alp;
    int cl;
    int tagnum;
    int cnt;
    int clip[192];
    sceVu0IVECTOR ivec[192];
    sceVu0FVECTOR fvec[192];
    u_long xyzf[192];
    u_long rgbaq1;
    u_long rgbaq2;
    u_long reg;
    int render_num;

    clpx2 = 0xff80;
    clpy2 = 0xff80;
    clpz2 = 0xffffff;

    if (monochrome_mode != 0)
    {
        gg1 = (r1 + g1 + b1) / 3;
        bb1 = gg1;
        rr1 = gg1;

        gg2 = (r2 + g2 + b2) / 3;
        bb2 = gg2;
        rr2 = gg2;
    }
    else
    {
        rr1 = r1;
        gg1 = g1;
        bb1 = b1;

        rr2 = r2;
        gg2 = g2;
        bb2 = b2;
    }

#ifndef __vita__
    rgbaq2 = SCE_GS_SET_RGBAQ(rr2, gg2, bb2, 0, 0);
#endif

    render_num = num > 64 ? 64 : num;

    if (render_num <= 1) return;
    num = render_num; // Both projection arrays have room for 64 triples.
    sceVu0RotTransPersN(ivec, SgWSMtx, pos, num * 3, 1);
    sceVu0RotTransPersNF(fvec, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), pos, render_num * 3, 1);

    for (i = 0; i < num * 3; i++)
    {
        clip[i] = 1;

        if ((ivec[i][0] >= 0 && ivec[i][0] < 0x80) || ivec[i][0] > clpx2)
        {
            clip[i] = 0;
        }

        if ((ivec[i][1] >= 0 && ivec[i][1] < 0x80) || ivec[i][1] > clpy2)
        {
            clip[i] = 0;
        }

        if (ivec[i][2] == 0 || ivec[i][2] > clpz2)
        {
            clip[i] = 0;
        }

#ifndef __vita__
        xyzf[i] = SCE_GS_SET_XYZF(ivec[i][0], ivec[i][1], ivec[i][2], 0);
#endif
    }

#ifndef __vita__
    Reserve2DPacket(0x1000);

    n = ndpkt;

    pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(3, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_ALWAYS, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, 2);
    pbuf[ndpkt++].ul64[1] = 0 \
        | SCE_GS_PRIM << (4 * 0)
        | 0x0f        << (4 * 1);

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_PRIM(SCE_GS_PRIM_TRISTRIP, 1, 0, 0, 1, 0, 1, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_PRIM;

    tagnum = ndpkt;

    reg = 0;
    cnt = 0;

    ndpkt++;

    for (j = 0; j < 2; j++)
    {
        for (i = 0; i < num; i++)
        {
            alp = (((num - i) - 1) * a) / num;

            if (plyr_wrk.mode != 1)
            {
                alp = (i * alp) / num;
            }

            rgbaq1 = SCE_GS_SET_RGBAQ(rr1, gg1, bb1, alp, 0);

            k = i * 3 + j;

            pbuf[ndpkt].ul64[0] = j != 0 ? rgbaq1 : rgbaq2;
            pbuf[ndpkt++].ul64[1] = xyzf[k];

            cl = i != 0 ? clip[k-3] + clip[k-2] + clip[k] : 0;

            if (cl >= 3)
            {
                reg |= (long long)(0 \
                    | SCE_GS_RGBAQ << (4 * 0)
                    | SCE_GS_XYZF2 << (4 * 1)
                ) << (cnt * 8);
            }
            else
            {
                reg |= (long long)(0 \
                    | SCE_GS_RGBAQ << (4 * 0)
                    | SCE_GS_XYZF3 << (4 * 1)
                ) << (cnt * 8);
            }

            pbuf[ndpkt].ul64[0] = j != 0 ? rgbaq2 : rgbaq1;
            pbuf[ndpkt++].ul64[1] = xyzf[k + 1];

            cnt++;

            cl = i != 0 ? clip[k-2] + clip[k] + clip[k+1] : 0;

            if (cl >= 3)
            {
                reg |= (long long)(0 \
                    | SCE_GS_RGBAQ << (4 * 0)
                    | SCE_GS_XYZF2 << (4 * 1)
                ) << (cnt * 8);
            }
            else
            {
                reg |= (long long)(0 \
                    | SCE_GS_RGBAQ << (4 * 0)
                    | SCE_GS_XYZF3 << (4 * 1)
                ) << (cnt * 8);
            }

            cnt++;

            if (cnt > 7)
            {
                pbuf[tagnum].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, cnt * 2);
                pbuf[tagnum].ul64[1] = reg;

                reg = 0;
                cnt = 0;

                tagnum = ndpkt;

                ndpkt++;
            }
        }
    }

    if (cnt >= 1)
    {
        pbuf[tagnum].ul64[0] = SCE_GIF_SET_TAG(1, SCE_GS_TRUE, SCE_GS_TRUE, 0, SCE_GIF_REGLIST, cnt * 2);
        pbuf[tagnum].ul64[1] = reg;
    }
    else
    {
        ndpkt--;
    }

#endif
    {
        float render_buffer[64 * 2 * 6][8];
        int out = 0;

        const float center[3] = {MikuPan_ConvertScaleColor(rr1), MikuPan_ConvertScaleColor(gg1),
                                 MikuPan_ConvertScaleColor(bb1)};
        const float edge[3] = {MikuPan_ConvertScaleColor(rr2), MikuPan_ConvertScaleColor(gg2),
                               MikuPan_ConvertScaleColor(bb2)};
        float opacity[64];
        for (i = 0; i < render_num; ++i)
        {
            int value = ((num - i - 1) * a) / num;
            if (plyr_wrk.mode != 1) value = (i * value) / num;
            opacity[i] = MikuPan_ConvertScaleColor(EffectClampColor(value));
        }
        for (j = 0; j < 2; j++)
        {
            for (i = 0; i < render_num - 1; i++)
            {
                int k0 = i * 3 + j;
                int k1 = k0 + 1;
                int k2 = (i + 1) * 3 + j;
                int k3 = k2 + 1;
                auto emit = [&](int k, bool middle, int row) {
                    const float *rgb = middle ? center : edge;
                    EffectWriteUntexturedVertex(render_buffer[out++], rgb[0], rgb[1], rgb[2],
                                                 middle ? opacity[row] : 0.0f, fvec[k]);
                };

                if (clip[k0] && clip[k1] && clip[k2])
                {
                    emit(k0, j == 1, i);
                    emit(k1, j == 0, i);
                    emit(k2, j == 1, i + 1);
                }

                if (clip[k1] && clip[k3] && clip[k2])
                {
                    emit(k1, j == 0, i);
                    emit(k3, j == 0, i + 1);
                    emit(k2, j == 1, i + 1);
                }
            }
        }

        if (out > 0)
        {
            MikuPan_RenderUntexturedTriangles3D(&render_buffer[0][0], out, 0, MIKUPAN_GPU_BLEND_NORMAL);
        }
    }

#ifndef __vita__
    pbuf[n].ui32[0] = ndpkt + DMAend - n - 1;
#endif
}

void SetEneFace(EFFECT_CONT *ec)
{
    int alp;
    int direc;
    int i;
    int j;
    int th;
    int tw;
    int bak;
    int num;
    u_int clip[16][4];
    u_int clpx2;
    u_int clpy2;
    u_int clpz2;
    float scl;
    float dirfl;
    float rot_x;
    float rot_y;
    float stq[2] = {0.01f, 0.99f};
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FMATRIX gl_slm;
    sceVu0IVECTOR ivec[16][4];
    sceVu0FVECTOR gl_pos[16][4];
    sceVu0FVECTOR wpos;
    sceVu0FVECTOR ppos[4] = {
        {-256.0f, -217.0f, 0.0f, 1.0f},
        {+256.0f, -217.0f, 0.0f, 1.0f},
        {-256.0f, +217.0f, 0.0f, 1.0f},
        {+256.0f, +217.0f, 0.0f, 1.0f},
    };
    U32DATA ts[16][4];
    U32DATA tt[16][4];
    U32DATA tq[16][4];

#ifdef MATCHING_DECOMP
    if (rot_x)
    {
        // fixes stack reordering issue
    }
#endif

    clpx2 = 0xfd00;
    clpy2 = 0xfd00;
    clpz2 = 0x00ffffff;

    SetSprFile(MikuPan_GetHostAddress(ADDRESS));

    wpos[0] = ec->dat.fl32[1];
    wpos[1] = ec->dat.fl32[2];
    wpos[2] = ec->dat.fl32[3];

    num = ec->dat.uc8[2];

    direc = ec->dat.uc8[3];
    ec->cnt += 2;

    if (ec->cnt >= 180.0f)
    {
        alp = 0;
        ResetEffects(ec);
    }
    else if (ec->cnt < 90.0f)
    {
        alp = (ec->cnt * 32.0f) / 90.0f;
    }
    else
    {
        alp = ((180.0f - ec->cnt) * 32.0f) / 90.0f;
    }

    dirfl = scl = 1.0f;

    if (direc != 0)
    {
        dirfl = -1.0f;
    }

    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);

    sceVu0UnitMatrix(wlm);
    sceVu0RotMatrixX(wlm, wlm, rot_x);
    sceVu0RotMatrixY(wlm, wlm, rot_y);
    sceVu0TransMatrix(wlm, wlm, wpos);
    sceVu0MulMatrix(slm, SgWSMtx, wlm);
    sceVu0MulMatrix(gl_slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);

    tw = eneface[num + monochrome_mode].w;
    th = eneface[num + monochrome_mode].h;

    for (j = 0; j < 16; j++)
    {
        ppos[0][0] = ppos[2][0] = -((j * 0.2f / 16.0f + scl) * 192.0f) * dirfl;
        ppos[1][0] = ppos[3][0] = +((j * 0.2f / 16.0f + scl) * 192.0f) * dirfl;
        ppos[0][1] = ppos[1][1] = +((j * 0.2f / 16.0f + scl) * 175.0f);
        ppos[2][1] = ppos[3][1] = -((j * 0.2f / 16.0f + scl) * 175.0f);

        sceVu0RotTransPersN(ivec[j], slm, ppos, 4, 1);
        sceVu0RotTransPersNF(gl_pos[j], gl_slm, ppos, 4, 1);


        for (i = 0; i < 4; i++)
        {
            clip[j][i] = 0;

            if ((ivec[j][i][0] >= 0 && ivec[j][i][0] < 0x300) || ivec[j][i][0] > clpx2)
            {
                clip[j][i] = 1;
            }

            if ((ivec[j][i][1] >= 0 && ivec[j][i][1] < 0x300) || ivec[j][i][1] > clpy2)
            {
                clip[j][i] = 1;
            }

            if (ivec[j][i][2] == 0 || ivec[j][i][2] > clpz2)
            {
                clip[j][i] = 1;
            }

            tq[j][i].fl32 = 1.0f / ivec[j][i][3];
            ts[j][i].fl32 = stq[i % 2] * tw * tq[j][i].fl32 / 256.0f;
            tt[j][i].fl32 = stq[i / 2] * th * tq[j][i].fl32 / 256.0f;
        }
    }

#ifndef __vita__
    Reserve2DPacket(0x1000);

    bak = ndpkt;

    pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(6, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

    pbuf[ndpkt].ul64[0] = eneface[num + monochrome_mode].tex0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_CD, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    for (j = 15; j >= 0; j--)
    {
        if (clip[j][0] + clip[j][1] + clip[j][2] + clip[j][3] == 0)
        {
            pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, 84, SCE_GIF_PACKED, 3);
            pbuf[ndpkt++].ul64[1] = 0 \
                    | SCE_GS_ST    << (4 * 0)
                    | SCE_GS_RGBAQ << (4 * 1)
                    | SCE_GS_XYZF2 << (4 * 2);

            for (i = 0; i < 4; i++)
            {
                pbuf[ndpkt].ui32[0] = ts[j][i].ui32;
                pbuf[ndpkt].ui32[1] = tt[j][i].ui32;
                pbuf[ndpkt].ui32[2] = tq[j][i].ui32;
                pbuf[ndpkt++].ui32[3] = 0;

                pbuf[ndpkt].ui32[0] = 0x80;
                pbuf[ndpkt].ui32[1] = 0x80;
                pbuf[ndpkt].ui32[2] = 0x80;
                pbuf[ndpkt++].ui32[3] = alp - (j * alp / 16);

                pbuf[ndpkt].ui32[0] = ivec[j][i][0];
                pbuf[ndpkt].ui32[1] = ivec[j][i][1];
                pbuf[ndpkt].ui32[2] = ivec[j][i][2] * 16;
                pbuf[ndpkt++].ui32[3] = i > 1 ? 0 : 0x8000;
            }
        }
    }

#endif
    {
        static const int tri[6] = {0, 1, 2, 1, 3, 2};
        float render_buffer[16 * 6][12];
        int out = 0;
        float cr = MikuPan_ConvertScaleColor(0x80);
        float cg = MikuPan_ConvertScaleColor(0x80);
        float cb = MikuPan_ConvertScaleColor(0x80);

        for (j = 15; j >= 0; j--)
        {
            if (clip[j][0] + clip[j][1] + clip[j][2] + clip[j][3] == 0)
            {
                float ca = MikuPan_ConvertScaleColor(EffectClampColor(alp - (j * alp / 16)));

                for (i = 0; i < 6; i++)
                {
                    int v = tri[i];
                    float u = stq[v % 2] * (float)tw / 256.0f;
                    float t = stq[v / 2] * (float)th / 256.0f;

                    EffectWriteTexturedVertex(&render_buffer[out++][0],
                        u, t, cr, cg, cb, ca, gl_pos[j][v]);
                }
            }
        }

        if (out > 0)
        {
            MikuPan_RenderTexturedTriangles3DWithState(
                (sceGsTex0 *)&eneface[num + monochrome_mode].tex0,
                &render_buffer[0][0],
                out,
                0,
                MIKUPAN_GPU_BLEND_NORMAL);
        }
    }

#ifndef __vita__
    pbuf[bak].ui32[0] = ndpkt + DMAend - bak - 1;
#endif
}

void SetSpirit(EFFECT_CONT *ec)
{
    static sceVu0FVECTOR bpos;
    static sceVu0FVECTOR opos[24];
    static int tbl[24];
    u_char mr;
    u_char mg;
    u_char mb;
    u_char mrh;
    u_char mgh;
    u_char mbh;
    u_char mf;
    int i;
    int n;
    int num;
    int top;
    float sc;
    float arate;
    float msc;
    float msch;

    mf = ec->flow;

    mr = ec->dat.uc8[2];
    mg = ec->dat.uc8[3];
    mb = ec->dat.uc8[4];

    msc = ec->dat.fl32[2];

    mrh = ec->dat.uc8[5];
    mgh = ec->dat.uc8[6];
    mbh = ec->dat.uc8[7];

    msch = ec->dat.fl32[3];

    Vu0CopyVector(bpos, ec->pnt[0]);

    arate = *(float *)ec->pnt[1];

    if (ec->keep == 0)
    {
        for (i = 0; i < 24; i++)
        {
            tbl[i] = i;
        }

        ec->cnt = 0;
        ec->keep = 1;
        ec->max = 0;
    }

    num = ec->cnt;
    top = ec->max;

    if (stop_effects == 0)
    {
        n = top;

        for (i = 0; i < 24; i++)
        {
            tbl[i] = n;

            n = n - 1 < 0 ? 23 : n - 1;
        }

        if (opos[tbl[1]][0] == bpos[0] && opos[tbl[1]][1] == bpos[1] && opos[tbl[1]][2] == bpos[2])
        {
            num = num - 1 < 0 ? 0 : num - 1;
        }
        else
        {
            num = num + 1 > 24 ? 24 : num + 1;
        }

        Vu0CopyVector(opos[top], bpos);

        top = (top + 1) % 24;
    }

    for (i = num - 1; i >= 0; i--)
    {
        sc = (float)(num - i) / (num + 1);

        SetFire2Effect(1, mf, &opos[tbl[i]], mr, mg, mb, msc * sc, mrh, mgh, mbh, msch * sc, sc * arate);
    }

    SetFireEffect(1, mf, bpos, mr, mg, mb, msc, mrh, mgh, mbh, msch * arate);

    ec->cnt = num;
    ec->max = top;

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void SetFaceSpirit(EFFECT_CONT *ec)
{
#ifdef __vita__
    if (MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_GHOST))
        return;
#endif
    float mr;
    float mg;
    float mb;
    int i;
    int j;
    int n;
    int tw;
    int th;
    int bak;
    int num;
    int top;
    int clip[24];
    int bclip;
    u_int clpx2 = 0xc000;
    u_int clpy2 = 0xc000;
    u_int clpz1 = 1; // ???
    u_int clpz2;
    float sc;
    float arate;
    float fx;
    float fy;
    float fz;
    float l;
    float rot_x;
    float rot_y;
    float tailsc[24];
    u_long tx0;
    u_long cnt;
    FACESPIRIT_ST *fs;
    sceVu0FMATRIX wlm;
    sceVu0FMATRIX slm;
    sceVu0FMATRIX gl_slm;
    sceVu0IVECTOR ivclip;
    sceVu0IVECTOR ivec[24][4];
    sceVu0IVECTOR ivecb[4];
    sceVu0FVECTOR gl_pos[24][4];
    sceVu0FVECTOR gl_posb[4];
    sceVu0FVECTOR bpos;
    sceVu0FVECTOR wpos;
    sceVu0FVECTOR zero = {0.0f, 0.0f, 0.0f, 1.0f};
    sceVu0FVECTOR ppos[4] = {
        {-180.0f, -180.0f, 0.0f, 1.0f},
        {+180.0f, -180.0f, 0.0f, 1.0f},
        {-180.0f, +180.0f, 0.0f, 1.0f},
        {+180.0f, +180.0f, 0.0f, 1.0f},
    };

#ifdef MATCHING_DECOMP
    if (rot_x)
    {
        // fixes stack order
    }
#endif

    // clpz1 = 1; // ???
    clpz2 = 0xffffff;

    cnt = sys_wrk.count;

    mr = ec->dat.uc8[2];
    mg = ec->dat.uc8[3];
    mb = ec->dat.uc8[4];

    Vu0CopyVector(bpos, ec->pnt[0]);

    arate = *(float *)ec->pnt[clpz1]; // clpz1 ???
    if (ec->keep == 0)
    {
        ec->cnt = 0;
        ec->max = 0;
        ec->keep = 1;
        fs = &facespirit[ec->dat.uc8[5]];
        ec->dat.uc8[6] = fly_wrk[ec->dat.uc8[5]].ene;
        for (i = 0; i < 24; i++)
        {
            fs->tbl[i] = i;
        }
    }
    else
    {
        fs = &facespirit[ec->dat.uc8[5]];
    }

    num = ec->cnt;
    top = ec->max;

    arate *= ene_wrk[ec->dat.uc8[6]].tr_rate / 60.0f;

    if (stop_effects == 0 && (cnt % 3) == 0)
    {
        n = top;
        for (i = 0; i < 24; i++)
        {
            fs->tbl[i] = n;
            n = n - 1 < 0 ? 23 : n - 1;
        }

        if (num >= 3)
        {
            fx = bpos[0] - fs->opos[fs->tbl[1]][0];
            fy = 0.0f;
            fz = bpos[2] - fs->opos[fs->tbl[1]][2];

            l = SgSqrtf(fx * fx + fy * fy + fz * fz);
        }
        else
        {
            l = 3.0f;
        }

        if (l > 100.0f)
        {
            ec->cnt = 0;
            ec->max = 0;
            ec->keep = 1;

            for (i = 0; i < 24; i++)
            {
                fs->tbl[i] = i;
            }

            if (ec->dat.uc8[1] & 1)
            {
                ResetEffects(ec);
            }
            return;
        }

        if (l < 3.0f)
        {
            Vu0CopyVector(fs->opos[top], bpos);
        }
        else
        {
            num = num + 1 > 24 ? 24 : num + 1;
            Vu0CopyVector(fs->opos[top], bpos);
            top = (top + 1) % 24;
        }

        for (j = num-1; j > 0; j--)
        {
            fs->opos[fs->tbl[j]][1] = fs->opos[fs->tbl[j-1]][1];
        }
    }

    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);

    for (i = num-1; i >= 0; i--)
    {
        n = fs->tbl[i];

        fx = fs->opos[n][0] - camera.p[0];
        fy = fs->opos[n][1] - camera.p[1];
        fz = fs->opos[n][2] - camera.p[2];

        l = SgSqrtf(fx * fx + fy * fy + fz * fz);

        wpos[0] = camera.p[0] + (fs->opos[n][0] - camera.p[0]) * (l - 150.0f) / l;
        wpos[1] = camera.p[1] + (fs->opos[n][1] - camera.p[1]) * (l - 150.0f) / l;
        wpos[2] = camera.p[2] + (fs->opos[n][2] - camera.p[2]) * (l - 150.0f) / l;
        wpos[3] = 1.0f;

        tailsc[n] = (num - i) / (float)(num + 1);

        sceVu0UnitMatrix(wlm);

        wlm[0][0] = wlm[1][1] = wlm[2][2] = tailsc[n];

        sceVu0RotMatrixX(wlm, wlm, rot_x);
        sceVu0RotMatrixY(wlm, wlm, rot_y);
        sceVu0TransMatrix(wlm, wlm, wpos);
        sceVu0MulMatrix(slm, SgWSMtx, wlm);
        sceVu0MulMatrix(gl_slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);
#ifndef __vita__
        sceVu0RotTransPersN(ivec[n], slm, ppos, 4, 0);
#endif
        sceVu0RotTransPersNF(gl_pos[n], gl_slm, ppos, 4, 0);

        clip[n] = 0;

        sceVu0RotTransPers(ivclip, slm, zero, 0);

        if ((ivclip[0] >= 0 && ivclip[0] < 0x4000) || ivclip[0] > clpx2)
        {
            clip[n] = 1;
        }

        if ((ivclip[1] >= 0 && ivclip[1] < 0x4000) || ivclip[1] > clpy2)
        {
            clip[n] = 1;
        }

        if (ivclip[2] == 0 || ivclip[2] > clpz2)
        {
            clip[n] = 1;
        }
    }

    fx = bpos[0] - camera.p[0];
    fy = bpos[1] - camera.p[1];
    fz = bpos[2] - camera.p[2];

    l = SgSqrtf(fx * fx + fy * fy + fz * fz);

    wpos[0] = camera.p[0] + ((bpos[0] - camera.p[0]) * (l - 150.0f)) / l;
    wpos[1] = camera.p[1] + ((bpos[1] - camera.p[1]) * (l - 150.0f)) / l;
    wpos[2] = camera.p[2] + ((bpos[2] - camera.p[2]) * (l - 150.0f)) / l;
    wpos[3] = 1.0f;

    sceVu0UnitMatrix(wlm);
    sceVu0RotMatrixX(wlm, wlm, rot_x);
    sceVu0RotMatrixY(wlm, wlm, rot_y);
    sceVu0TransMatrix(wlm, wlm, wpos);
    sceVu0MulMatrix(slm, SgWSMtx, wlm);
    sceVu0MulMatrix(gl_slm, *(sceVu0FMATRIX*)MikuPan_GetWorldClipView(), wlm);
#ifndef __vita__
    sceVu0RotTransPersN(ivecb, slm, ppos, 4, 0);
#endif
    sceVu0RotTransPersNF(gl_posb, gl_slm, ppos, 4, 0);
    sceVu0RotTransPers(ivclip, slm, zero, 0);

    bclip = 0;

    if ((ivclip[0] >= 0 && ivclip[0] < 0x4000) || ivclip[0] > clpx2)
    {
        bclip = 1;
    }

    if ((ivclip[1] >= 0 && ivclip[1] < 0x4000) || ivclip[1] > clpy2)
    {
        bclip = 1;
    }

    if (ivclip[2] == 0 || ivclip[2] > clpz2)
    {
        bclip = 1;
    }

    th = effdat[24].h * 16;
    tw = effdat[24].w * 16;
    tx0 = effdat[24].tex0;

#ifndef __vita__
    Reserve2DPacket(0x1000);

    bak = ndpkt;

    pbuf[ndpkt++].ul128 = u_long128_from_u64(0);

    pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(6, SCE_GS_TRUE, SCE_GS_FALSE, 0, SCE_GIF_PACKED, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GIF_PACKED_AD;

    pbuf[ndpkt].ul64[0] = 0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEXFLUSH;

    pbuf[ndpkt].ul64[0] = tx0;
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX0_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEX1_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ZBUF_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_ZERO, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0);
    pbuf[ndpkt++].ul64[1] = SCE_GS_ALPHA_1;

    pbuf[ndpkt].ul64[0] = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL);
    pbuf[ndpkt++].ul64[1] = SCE_GS_TEST_1;

    for (j = num-1; j >= 0; j--)
    {
        l = (float)j / num;
        if (clip[fs->tbl[j]] == 0)
        {
            pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, 340, SCE_GIF_PACKED, 3);
            pbuf[ndpkt++].ul64[1] = 0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF2 << (4 * 2);

            sc = (float)(num - j) / (num + 1);

            for (i = 0; i < 4; i++)
            {
                pbuf[ndpkt].ui32[0] = (i & 1) != 0 ? tw - 8 : 8;
                pbuf[ndpkt].ui32[1] = (i / 2) != 0 ? th - 8 : 8;
                pbuf[ndpkt].ui32[2] = 0;
                pbuf[ndpkt++].ui32[3] = 0;

                pbuf[ndpkt].ui32[0] = (u_char)(mr * l);
                pbuf[ndpkt].ui32[1] = (u_char)(mg * l);
                pbuf[ndpkt].ui32[2] = (u_char)(mb * l);
                pbuf[ndpkt++].ui32[3] = sc * 32 * arate;

                pbuf[ndpkt].ui32[0] = ivec[fs->tbl[j]][i][0];
                pbuf[ndpkt].ui32[1] = ivec[fs->tbl[j]][i][1];
                pbuf[ndpkt].ui32[2] = ivec[fs->tbl[j]][i][2];
                pbuf[ndpkt++].ui32[3] = i > 1 ? 0 : 0x8000;
            }
        }
    }

    if (bclip == 0)
    {
        pbuf[ndpkt].ul64[0] = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, 340, SCE_GIF_PACKED, 3);
        pbuf[ndpkt++].ul64[1] = 0 \
                | SCE_GS_UV    << (4 * 0)
                | SCE_GS_RGBAQ << (4 * 1)
                | SCE_GS_XYZF2 << (4 * 2);

        for (i = 0; i < 4; i++)
        {
            pbuf[ndpkt].ui32[0] = (i & 1) != 0 ? tw - 8 : 8;
            pbuf[ndpkt].ui32[1] = (i / 2) != 0 ? th - 8 : 8;
            pbuf[ndpkt].ui32[2] = 0;
            pbuf[ndpkt++].ui32[3] = 0;

            pbuf[ndpkt].ui32[0] = mr;
            pbuf[ndpkt].ui32[1] = mg;
            pbuf[ndpkt].ui32[2] = mb;
            pbuf[ndpkt++].ui32[3] = arate * 48;

            pbuf[ndpkt].ui32[0] = ivecb[i][0];
            pbuf[ndpkt].ui32[1] = ivecb[i][1];
            pbuf[ndpkt].ui32[2] = ivecb[i][2];
            pbuf[ndpkt++].ui32[3] = i > 1 ? 0 : 0x8000;
        }
    }

#endif
    {
        static const int tri[6] = {0, 1, 2, 1, 3, 2};
        float render_buffer[(24 + 1) * 6][12];
        int out = 0;
        float tex_w = (float)tw;
        float tex_h = (float)th;

        for (j = num - 1; j >= 0; j--)
        {
            int fn = fs->tbl[j];
            float fade = num != 0 ? (float)j / (float)num : 0.0f;

            if (clip[fn] == 0)
            {
                sc = (float)(num - j) / (num + 1);

                for (i = 0; i < 6; i++)
                {
                    int v = tri[i];
                    float u = (float)((v & 1) != 0 ? tw - 8 : 8) / tex_w;
                    float t = (float)((v / 2) != 0 ? th - 8 : 8) / tex_h;

                    EffectWriteTexturedVertex(&render_buffer[out++][0],
                        u, t,
                        MikuPan_ConvertScaleColor(EffectClampColor((int)(mr * fade))),
                        MikuPan_ConvertScaleColor(EffectClampColor((int)(mg * fade))),
                        MikuPan_ConvertScaleColor(EffectClampColor((int)(mb * fade))),
                        MikuPan_ConvertScaleColor(EffectClampColor((int)(sc * 32.0f * arate))),
                        gl_pos[fn][v]);
                }
            }
        }

        if (bclip == 0)
        {
            for (i = 0; i < 6; i++)
            {
                int v = tri[i];
                float u = (float)((v & 1) != 0 ? tw - 8 : 8) / tex_w;
                float t = (float)((v / 2) != 0 ? th - 8 : 8) / tex_h;

                EffectWriteTexturedVertex(&render_buffer[out++][0],
                    u, t,
                    MikuPan_ConvertScaleColor(EffectClampColor((int)mr)),
                    MikuPan_ConvertScaleColor(EffectClampColor((int)mg)),
                    MikuPan_ConvertScaleColor(EffectClampColor((int)mb)),
                    MikuPan_ConvertScaleColor(EffectClampColor((int)(arate * 48.0f))),
                    gl_posb[v]);
            }
        }

        if (out > 0)
        {
            MikuPan_RenderTexturedTriangles3DWithState(
                (sceGsTex0 *)&tx0,
                &render_buffer[0][0],
                out,
                0,
                MIKUPAN_GPU_BLEND_ADDITIVE);
        }
    }

#ifndef __vita__
    pbuf[bak].ui32[0] = ndpkt + DMAend - bak - 1;
#endif

    ec->cnt = num;
    ec->max = top;

    if (ec->dat.uc8[1] & 1)
    {
        ResetEffects(ec);
    }
}

void SetSaveCameraLamp()
{
    sceVu0FVECTOR bbpos[7] = {
        {23100.0f, 0.0f, 10325.0f, 1.0f},
        {17875.0f, 0.0f, 23125.0f, 1.0f},
        {35900.0f, 400.0f, 28050.0f, 1.0f},
        {27968.0f, -1400.0f, 16345.0f, 1.0f},
        {35850.0f, 400.0f, 17850.0f, 1.0f},
        {33050.0f, -1800.0, 20750.0f, 1.0f},
        {20775.0f, 3000.0f, 25975.0f, 1.0f},
    };
    int n;
    int col;
    u_char rgb1[2][4] = {
        {0xff, 0x00, 0x00, 0x08},
        {0x10, 0x10, 0xff, 0x08},
    };
    u_char rgb2[2][4] = {
        {0xff, 0x10, 0x10, 0x40},
        {0x40, 0x40, 0xff, 0x40},
    };
    float rot_x;
    float rot_y;
    float direc[7] = {
        PI, -PI/2, PI, -(3*PI)/4, 0.0f, -PI/2, PI,
    };
    sceVu0FVECTOR comp = {0.0f, -574.0f, 38.0f, 1.0f};
    sceVu0FVECTOR wpos;
    sceVu0FMATRIX wlm;
    DRAW_ENV de = {
        .tex1 = SCE_GS_SET_TEX1_1(1, 0, SCE_GS_LINEAR, SCE_GS_LINEAR_MIPMAP_LINEAR, 0, 0, 0),
        .alpha = SCE_GS_SET_ALPHA_1(SCE_GS_ALPHA_CS, SCE_GS_ALPHA_ZERO, SCE_GS_ALPHA_AS, SCE_GS_ALPHA_CD, 0),
        .zbuf = SCE_GS_SET_ZBUF_1(0x8c, SCE_GS_PSMCT24, 1),
        .test = SCE_GS_SET_TEST_1(1, SCE_GS_ALPHA_GREATER, 0, SCE_GS_AFAIL_KEEP, 0, 0, 1, SCE_GS_DEPTH_GEQUAL),
        .clamp = SCE_GS_SET_CLAMP_1(SCE_GS_REPEAT, SCE_GS_REPEAT, 0, 0, 0, 0),
        .prim = SCE_GIF_SET_TAG(4, SCE_GS_TRUE, SCE_GS_TRUE, 84, SCE_GIF_PACKED, 3),
    };
    float pos1 = 128.0f;
    float pos2 = 20.0f;

    if (plyr_wrk.pr_info.room_no == R000_GENKAN)
    {
        n = 0;
    }
    else if (plyr_wrk.pr_info.room_no == R015_KOUJI)
    {
        n = 1;
    }
    else if (plyr_wrk.pr_info.room_no == R021_URANIWA)
    {
        n = 2;
    }
    else if (plyr_wrk.pr_info.room_no == R041_HIKAE)
    {
        n = 3;
    }
    else if (plyr_wrk.pr_info.room_no == R006_HAKONIWA)
    {
        n = 4;
    }
    else if (plyr_wrk.pr_info.room_no == R014)
    {
        n = 5;
    }
    else if (plyr_wrk.pr_info.room_no == R031)
    {
        n = 6;
    }
    else
    {
        return;
    }

    col = SavePointLightJudge();

    sceVu0UnitMatrix(wlm);
    sceVu0RotMatrixY(wlm, wlm, direc[n]);
    sceVu0TransMatrix(wlm, wlm, bbpos[n]);
    sceVu0ApplyMatrix(wpos, wlm, comp);
    Get2PosRot(camera.p, camera.i, &rot_x, &rot_y);
    sceVu0UnitMatrix(wlm);
    sceVu0RotMatrixX(wlm, wlm, rot_x);
    sceVu0RotMatrixY(wlm, wlm, rot_y);
    sceVu0TransMatrix(wlm, wlm, wpos);

    Set3DPosTexure(wlm, &de, 22, pos1, pos1, rgb1[col][0], rgb1[col][1], rgb1[col][2], rgb1[col][3]);
    Set3DPosTexure(wlm, &de, 14, pos2, pos2, rgb2[col][0], rgb2[col][1], rgb2[col][2], rgb2[col][3]);
}

MIKUPAN_NAMESPACE_END
