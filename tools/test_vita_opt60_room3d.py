#!/usr/bin/env python3
"""Host regression tests for the Vita room3d DMA/material-cache work.

The tests extract the shipping implementations from sglight.cpp and run them
against small memory-model shims. On x86 hosts the NEON intrinsics are emulated
lane-for-lane with contraction disabled; the Vita cross-compile syntax check
covers the real arm_neon.h types.

Run python3 -B tools/test_vita_opt60_room3d.py. CXX selects the compiler and
MIKUPAN_SANITIZE=address,undefined enables sanitizers.
"""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent
ROOT = Path(os.environ.get("MIKUPAN_ROOT", TOOLS.parent)).resolve()
ENGINE_SRC = ROOT / "src"


def extract_function(source, signature_start):
    start = source.index(signature_start)
    brace = source.index("{", start)
    depth = 0
    for i in range(brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[start : i + 1]
    raise ValueError(f"unbalanced braces after {signature_start}")


def compile_and_run(case_dir, name, source_text, *, definitions=(), include_dirs=()):
    case_dir.mkdir(parents=True, exist_ok=True)
    src = case_dir / f"{name}.cpp"
    exe = case_dir / name
    src.write_text(source_text, encoding="utf-8")
    command = shlex.split(os.environ.get("CXX", "c++"))
    command += [
        "-std=c++17",
        "-O2",
        "-UNDEBUG",
        "-fno-fast-math",
        "-ffp-contract=off",
        "-Wall",
        "-Wextra",
    ]
    if os.environ.get("MIKUPAN_SANITIZE"):
        command += [
            "-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
            "-fno-omit-frame-pointer",
            "-fno-sanitize-recover=all",
        ]
    for definition in definitions:
        command.append("-D" + definition)
    for directory in include_dirs:
        command += ["-I", str(directory)]
    command += [str(src), "-o", str(exe)]
    build = subprocess.run(command, cwd=case_dir, capture_output=True, text=True)
    if build.returncode != 0:
        raise AssertionError(
            f"{name} compile exited {build.returncode}\nstdout: {build.stdout}\nstderr: {build.stderr}"
        )
    result = subprocess.run([str(exe)], cwd=case_dir, capture_output=True, text=True)
    if result.returncode != 0:
        raise AssertionError(
            f"{name} exited {result.returncode}\nstdout: {result.stdout}\nstderr: {result.stderr}"
        )
    return result


NEON_PRELUDE = r'''
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>

using u_int = unsigned int;
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = float[4][4];

struct float32x2_t { float v[2]; };
struct float32x4_t { float v[4]; };
struct float32x4x4_t { float32x4_t val[4]; };

static inline float32x2_t vget_low_f32(float32x4_t a) { return {a.v[0], a.v[1]}; }
static inline float32x2_t vget_high_f32(float32x4_t a) { return {a.v[2], a.v[3]}; }
static inline float32x4_t vld1q_f32(const float *p) { return {p[0], p[1], p[2], p[3]}; }
static inline void vst1q_f32(float *p, float32x4_t a) { for (int i = 0; i < 4; ++i) p[i] = a.v[i]; }
static inline float32x4x4_t vld1q_f32_x4(const float *p)
{
    float32x4x4_t r;
    for (int q = 0; q < 4; ++q) for (int i = 0; i < 4; ++i) r.val[q].v[i] = p[q * 4 + i];
    return r;
}
static inline float32x4x4_t vld4q_f32(const float *p)
{
    float32x4x4_t r;
    for (int corner = 0; corner < 4; ++corner)
        for (int component = 0; component < 4; ++component)
            r.val[component].v[corner] = p[corner * 4 + component];
    return r;
}
static inline float32x4_t vaddq_f32(float32x4_t a, float32x4_t b)
{
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] + b.v[i]; return r;
}
static inline float32x4_t vmulq_n_f32(float32x4_t a, float b)
{
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] * b; return r;
}
static inline float32x4_t vmulq_lane_f32(float32x4_t a, float32x2_t b, int lane)
{
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] * b.v[lane]; return r;
}
static inline float32x4_t vdupq_n_f32(float a) { return {a, a, a, a}; }
static inline float vgetq_lane_f32(float32x4_t a, int lane) { return a.v[lane]; }
static inline float32x4_t vsetq_lane_f32(float x, float32x4_t a, int lane)
{
    a.v[lane] = x; return a;
}

typedef struct {
    sceVu0FMATRIX matrix;
    sceVu0FMATRIX lwmtx;
    sceVu0FMATRIX workm;
    sceVu0FVECTOR rot;
    int parent;
    u_int flg;
    u_int edge_check;
    u_int camin;
} SgCOORDUNIT;

typedef struct {
    sceVu0FVECTOR pos;
    sceVu0FVECTOR direction;
    sceVu0FVECTOR ldirection;
    sceVu0FVECTOR spvector;
    sceVu0FVECTOR diffuse;
    sceVu0FVECTOR specular;
    sceVu0FVECTOR ambient;
    float intens;
    float intens_b;
    float power;
    float btimes;
    float spower;
    int Enable;
    int SEnable;
    int num;
} SgLIGHT;

static unsigned char g_scratchpad_storage[0x800];
#define SCRATCHPAD (g_scratchpad_storage)

static SgCOORDUNIT g_coords[1];
static SgCOORDUNIT *lcp = g_coords;
static SgLIGHT g_point_lights[16];
static SgLIGHT g_spot_lights[16];
SgLIGHT *SgPointLight = g_point_lights;
SgLIGHT *SgSpotLight = g_spot_lights;
int SgPointNum = 0;
int SgSpotNum = 0;
int SgPointGroupNum = 0;
int SgSpotGroupNum = 0;
sceVu0FMATRIX work_matrix_0 = {};

static inline void Vu0AddVector(sceVu0FVECTOR out, const sceVu0FVECTOR a, const sceVu0FVECTOR b)
{
    for (int i = 0; i < 4; ++i) out[i] = a[i] + b[i];
}
static inline void Vu0MulVectorX(sceVu0FVECTOR out, const sceVu0FVECTOR in, float x)
{
    for (int i = 0; i < 3; ++i) out[i] = in[i] * x;
}
static inline void Vu0CopyVector(sceVu0FVECTOR out, const sceVu0FVECTOR in)
{
    memcpy(out, in, sizeof(sceVu0FVECTOR));
}
static inline void Vu0LoadMatrix(sceVu0FMATRIX m) { memcpy(work_matrix_0, m, sizeof(sceVu0FMATRIX)); }
static inline void Vu0ApplyVectorInline(sceVu0FVECTOR out, const sceVu0FVECTOR in)
{
    sceVu0FVECTOR r;
    for (int component = 0; component < 4; ++component)
    {
        r[component] = work_matrix_0[0][component] * in[0];
        r[component] = r[component] + work_matrix_0[1][component] * in[1];
        r[component] = r[component] + work_matrix_0[2][component] * in[2];
        r[component] = r[component] + work_matrix_0[3][component] * 1.0f;
    }
    memcpy(out, r, sizeof(r));
}
static inline float Vu0DotProduct(const sceVu0FVECTOR a, const sceVu0FVECTOR b)
{
    return (a[0] * b[0]) + (a[1] * b[1]) + (a[2] * b[2]);
}
static inline float _CalcLen(const sceVu0FVECTOR a, const sceVu0FVECTOR b)
{
    const float x = a[0] - b[0];
    const float y = a[1] - b[1];
    const float z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
}
'''


SELECT_REFERENCE_AND_MAIN = r'''
// Scalar reference for the original selection walk. It intentionally uses the
// same pre-optimization control flow, including the Vita <=3-source rule.
static void SelectLightReference(u_int *prim)
{
    SgLIGHT *TmpLight;
    sceVu0FVECTOR *pvec;
    sceVu0FVECTOR *tmpvec;
    sceVu0FVECTOR plain;
    sceVu0FVECTOR interest;
    float maxpower[4];
    float colscale;
    float spotdir;
    float spotvalue[8];
    int maxnum[4];
    int i;
    int j;
    int k;

    if (SgSpotNum == 0 && SgPointNum == 0)
        return;

    tmpvec = (sceVu0FVECTOR *)&SCRATCHPAD[0x620];
    pvec = (sceVu0FVECTOR *)&prim[4];

    Vu0AddVector(*(sceVu0FVECTOR *)&SCRATCHPAD[0x6a0], *pvec,
                 *(sceVu0FVECTOR *)&prim[32]);
    Vu0MulVectorX(*(sceVu0FVECTOR *)&SCRATCHPAD[0x6a0],
                  *(sceVu0FVECTOR *)&SCRATCHPAD[0x6a0], 0.5f);
    Vu0LoadMatrix(lcp[prim[2]].lwmtx);

    if (SgSpotNum > 0)
        for (i = 0; i < 8; i++)
            Vu0ApplyVectorInline(tmpvec[i], pvec[i]);

    Vu0ApplyVectorInline(*(sceVu0FVECTOR *)&SCRATCHPAD[0x6a0],
                         *(sceVu0FVECTOR *)&SCRATCHPAD[0x6a0]);

    maxpower[0] = maxpower[1] = maxpower[2] = 0.0f;
    maxnum[0] = maxnum[1] = maxnum[2] = -1;

    for (i = 0; i < SgPointNum; i++)
    {
        TmpLight = &SgPointLight[i];
        if (TmpLight->Enable == 0)
        {
            TmpLight->SEnable = 1;
            colscale = (TmpLight->diffuse[0] + TmpLight->diffuse[1] + TmpLight->diffuse[2]) * TmpLight->power;
            TmpLight->spower = colscale / _CalcLen(TmpLight->pos, *(sceVu0FVECTOR *)&SCRATCHPAD[0x6a0]);
            if (SgPointNum <= 3)
            {
                if (TmpLight->spower > 0.0f) maxnum[i] = i;
                continue;
            }
            for (j = 0; j < 3; j++)
                if (maxpower[j] < TmpLight->spower)
                {
                    for (k = 3; k > j; k--)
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
        if (maxnum[j] >= 0)
        {
            SgPointLight[maxnum[j]].SEnable = 0;
            SgPointGroupNum = 1;
        }

    maxpower[0] = maxpower[1] = maxpower[2] = 0.0f;
    maxnum[0] = maxnum[1] = maxnum[2] = -1;

    for (i = 0; i < SgSpotNum; i++)
    {
        TmpLight = &SgSpotLight[i];
        if (TmpLight->Enable == 0)
        {
            TmpLight->SEnable = 1;
            Vu0CopyVector(plain, TmpLight->direction);
            plain[3] = -Vu0DotProduct(plain, TmpLight->pos);
            Vu0AddVector(interest, TmpLight->pos, TmpLight->direction);
            spotdir = Vu0DotProduct(plain, interest) + plain[3];
            for (j = 0; j < 8; j++)
            {
                spotvalue[j] = Vu0DotProduct(plain, tmpvec[j]) + plain[3];
                if (spotvalue[j] * spotdir < 0.0f) break;
            }
            if (j != 8)
            {
                colscale = (TmpLight->diffuse[0] + TmpLight->diffuse[1] + TmpLight->diffuse[2]) * TmpLight->power;
                TmpLight->spower = colscale / _CalcLen(TmpLight->pos, *(sceVu0FVECTOR *)&SCRATCHPAD[0x6a0]);
                if (SgSpotNum <= 3)
                {
                    if (TmpLight->spower > 0.0f) maxnum[i] = i;
                    continue;
                }
                for (j = 0; j < 3; j++)
                    if (maxpower[j] < TmpLight->spower)
                    {
                        for (k = 3; k > j; k--)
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
        if (maxnum[j] >= 0)
        {
            SgSpotLight[maxnum[j]].SEnable = 0;
            SgSpotGroupNum = 1;
        }
}

struct SelectionResult
{
    int point_groups;
    int spot_groups;
    int point_enable[16];
    int spot_enable[16];
    float point_power[16];
    float spot_power[16];
    unsigned char scratch[0x800];
    sceVu0FMATRIX matrix;
};

static SelectionResult capture()
{
    SelectionResult r = {};
    r.point_groups = SgPointGroupNum;
    r.spot_groups = SgSpotGroupNum;
    for (int i = 0; i < 16; ++i)
    {
        r.point_enable[i] = g_point_lights[i].SEnable;
        r.spot_enable[i] = g_spot_lights[i].SEnable;
        r.point_power[i] = g_point_lights[i].spower;
        r.spot_power[i] = g_spot_lights[i].spower;
    }
    memcpy(r.scratch, SCRATCHPAD, sizeof(r.scratch));
    memcpy(r.matrix, work_matrix_0, sizeof(r.matrix));
    return r;
}

static bool same_result(const SelectionResult &a, const SelectionResult &b)
{
    return memcmp(&a, &b, sizeof(a)) == 0;
}

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %d: %s\n", __LINE__, #cond); ++failures; } } while (0)

int main()
{
    std::mt19937 gen(0x72003d);
    std::uniform_real_distribution<float> dist(-64.0f, 64.0f);
    std::uniform_int_distribution<int> count_dist(0, 16);
    std::uniform_int_distribution<int> enable_dist(0, 3);

    for (int test = 0; test < 3000; ++test)
    {
        u_int prim[40] = {};
        float corners[8][4];
        for (int c = 0; c < 8; ++c)
            for (int x = 0; x < 4; ++x)
                corners[c][x] = dist(gen);
        memcpy(&prim[4], corners, sizeof(corners));
        prim[2] = 0;
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                lcp[0].lwmtx[c][r] = dist(gen);

        SgPointNum = count_dist(gen);
        SgSpotNum = count_dist(gen);
        for (int i = 0; i < 16; ++i)
        {
            memset(&g_point_lights[i], 0, sizeof(SgLIGHT));
            memset(&g_spot_lights[i], 0, sizeof(SgLIGHT));
            for (int x = 0; x < 3; ++x)
            {
                g_point_lights[i].pos[x] = dist(gen);
                g_point_lights[i].diffuse[x] = fabsf(dist(gen)) * 0.02f;
                g_spot_lights[i].pos[x] = dist(gen);
                g_spot_lights[i].direction[x] = dist(gen) * 0.02f;
                g_spot_lights[i].diffuse[x] = fabsf(dist(gen)) * 0.02f;
            }
            g_point_lights[i].power = fabsf(dist(gen)) + 0.125f;
            g_spot_lights[i].power = fabsf(dist(gen)) + 0.125f;
            g_point_lights[i].Enable = enable_dist(gen) == 0 ? 1 : 0;
            g_spot_lights[i].Enable = enable_dist(gen) == 0 ? 1 : 0;
        }

        // Every combination of counts, including ties at the third slot.
        if (test < 17 * 17)
        {
            SgPointNum = test % 17;
            SgSpotNum = test / 17;
            memset(&prim[4], 0, sizeof(corners));
            memset(lcp[0].lwmtx, 0, sizeof(lcp[0].lwmtx));
            for (int i = 0; i < 16; ++i)
            {
                SgLIGHT light = {};
                light.pos[0] = light.direction[0] = light.diffuse[0] = light.power = 1;
                light.SEnable = 7;
                light.spower = -3;
                g_point_lights[i] = g_spot_lights[i] = light;
            }
        }
        SgLIGHT point0[16], spot0[16];
        memcpy(point0, g_point_lights, sizeof(point0));
        memcpy(spot0, g_spot_lights, sizeof(spot0));

        auto reset = [&] {
            memcpy(g_point_lights, point0, sizeof(point0));
            memcpy(g_spot_lights, spot0, sizeof(spot0));
            memset(SCRATCHPAD, 0xa5, 0x800);
            memset(work_matrix_0, 0x55, sizeof(work_matrix_0));
            SgPointGroupNum = SgSpotGroupNum = 9;
        };
        float terms[16][2];
        BuildRoomSpotPlanes(terms);
        reset();
        SelectLight(prim);
        SelectionResult got = capture();
        reset();
        SelectLightReference(prim);
        SelectionResult expected = capture();
        reset();
        SelectLightWithPlanes(prim, terms);
        CHECK(same_result(capture(), expected));
        if (test < 17 * 17)
        {
            for (int i = 0; i < SgPointNum; ++i) CHECK(g_point_lights[i].SEnable == (i >= 3));
            for (int i = 0; i < SgSpotNum; ++i) CHECK(g_spot_lights[i].SEnable == (i >= 3));
        }
        // Reuse the terms for another box with different local corners.
        memcpy(&prim[4], corners, sizeof(corners));
        ((float *)prim)[4] += 5.0f;
        reset();
        SelectLightReference(prim);
        const auto second = capture();
        reset();
        SelectLightWithPlanes(prim, terms);
        CHECK(same_result(capture(), second));

        if (!same_result(got, expected))
        {
            printf("select mismatch test %d counts p=%d s=%d groups got %d/%d expected %d/%d\n",
                   test, SgPointNum, SgSpotNum, got.point_groups, got.spot_groups,
                   expected.point_groups, expected.spot_groups);
            ++failures;
            if (failures > 4) return 1;
        }
    }

    CHECK(failures == 0);
    if (failures) return 1;
    puts("SelectLight NEON emulation matched scalar reference for 3000 randomized cases");
    return 0;
}
'''


EPOCH_PRELUDE = r'''
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>

using u_int = unsigned int;
using u_char = unsigned char;
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = float[4][4];
using LMATRIX = float[3][4];
typedef int qword[4];

typedef struct {
    sceVu0FMATRIX matrix;
    sceVu0FMATRIX lwmtx;
    sceVu0FMATRIX workm;
    sceVu0FVECTOR rot;
    int parent;
    u_int flg;
    u_int edge_check;
    u_int camin;
} SgCOORDUNIT;

typedef struct {
    sceVu0FVECTOR pos;
    sceVu0FVECTOR direction;
    sceVu0FVECTOR ldirection;
    sceVu0FVECTOR spvector;
    sceVu0FVECTOR diffuse;
    sceVu0FVECTOR specular;
    sceVu0FVECTOR ambient;
    float intens;
    float intens_b;
    float power;
    float btimes;
    float spower;
    int Enable;
    int SEnable;
    int num;
} SgLIGHT;

typedef struct { int num; int lnum[3]; } MatCache;
typedef struct {
    u_int primtype;
    char name[12];
    sceVu0FVECTOR Ambient;
    sceVu0FVECTOR Diffuse;
    sceVu0FVECTOR Specular;
    sceVu0FVECTOR Emission;
    int cache_on;
    u_int tagd_addr;
    int qwc;
    MatCache Parallel;
    MatCache Point;
    MatCache Spot;
} SgMaterialC;
typedef struct { int materials; } HeaderSection;

typedef struct {
    sceVu0FVECTOR pos[3];
    sceVu0FVECTOR btimes;
    sceVu0FVECTOR eyevec;
    LMATRIX DColorMtx;
    LMATRIX SColorMtx;
    int lnum[3];
    u_int pad;
} SgPOINTGROUP;
typedef struct {
    sceVu0FVECTOR pos[3];
    sceVu0FVECTOR intens;
    sceVu0FVECTOR intens_b;
    sceVu0FVECTOR btimes;
    LMATRIX WDLightMtx;
    LMATRIX SLightMtx;
    LMATRIX DColorMtx;
    LMATRIX SColorMtx;
    int lnum[3];
    u_int pad;
} SgSPOTGROUP;
typedef struct {
    LMATRIX Parallel_DLight;
    LMATRIX Parallel_SLight;
    LMATRIX Spot_pos;
    sceVu0FVECTOR Spot_intens;
    sceVu0FVECTOR Spot_intens_b;
    LMATRIX Spot_WDLightMtx;
    LMATRIX Spot_SLightMtx;
    LMATRIX Point_pos;
    sceVu0FVECTOR Point_eyevec;
} SgVULightCoord;
typedef struct { qword ParallelVif; sceVu0FVECTOR Parallel_Ambient; LMATRIX Parallel_DColor; LMATRIX Parallel_SColor; } SgVULightParallel;
typedef struct { qword SpotVif; sceVu0FVECTOR Spot_btimes; LMATRIX Spot_DColor; LMATRIX Spot_SColor; } SgVULightSpot;
typedef struct { qword PointVif; sceVu0FVECTOR Point_btimes; LMATRIX Point_DColor; LMATRIX Point_SColor; } SgVULightPoint;

unsigned int MikuPan_SgLightEpoch = 0;
int tagswap = 0;
int vu1tag_num = 0;
int sbuffer_p = 0;
int model_buffer_size = 0x1000;
int model_tag_size = 0x1800;
sceVu0FVECTOR *objwork = nullptr;
sceVu0FVECTOR *objworkdbuf[2] = {};
void *sgd_top_addr = nullptr;
SgVULightCoord *SgLightCoordp = nullptr;
SgVULightParallel *SgLightParallelp = nullptr;
SgVULightSpot *SgLightSpotp = nullptr;
SgVULightPoint *SgLightPointp = nullptr;
int SgPointNum = 0;
int SgSpotNum = 0;
int SgPointGroupNum = 0;
int SgSpotGroupNum = 0;
SgPOINTGROUP SgPointGroup[3] = {};
SgSPOTGROUP SgSpotGroup[3] = {};
static SgLIGHT point_lights[16];
static SgLIGHT spot_lights[16];
SgLIGHT *SgPointLight = point_lights;
SgLIGHT *SgSpotLight = spot_lights;
sceVu0FVECTOR ieye = {0.0f, 0.0f, 1.0f, 0.0f};
sceVu0FVECTOR TAmbient = {};
sceVu0FMATRIX work_matrix_0 = {};
static unsigned char scratchpad_storage[0x800];
#define SCRATCHPAD (scratchpad_storage)

alignas(16) static unsigned char host_memory[1 << 20];
static int clear_material_cache_calls = 0;
static int flush_model_calls = 0;
static int append_dma_tag_calls = 0;
static int append_dma_buffer_calls = 0;
static int set_material_data_calls = 0;
static int cached_upload_calls = 0;

void *MikuPan_GetHostPointer(int offset) { return host_memory + (offset & 0x0fffffff); }
int MikuPan_GetPs2OffsetFromHostPointer(void *p) { return (int)((unsigned char *)p - host_memory); }
qword *getObjWrk() { return (qword *)&objwork[sbuffer_p]; }
void FlushModel(int) { ++flush_model_calls; }
void AppendDmaTag(int64_t, int) { ++append_dma_tag_calls; }
void AppendDmaBuffer(int) { ++append_dma_buffer_calls; }
void ClearMaterialCache(HeaderSection *) { ++clear_material_cache_calls; }
void SetMaterialData(u_int *prim)
{
    ++set_material_data_calls;
    ((SgMaterialC *)MikuPan_GetHostPointer(prim[2]))->cache_on = 1;
}
void MikuPan_UploadCachedSgMaterialLighting(SgMaterialC *) { ++cached_upload_calls; }
void MikuPan_OnSgSetPointLights(SgLIGHT *, int) { ++MikuPan_SgLightEpoch; }
void MikuPan_OnSgSetSpotLights(SgLIGHT *, int) { ++MikuPan_SgLightEpoch; }

static inline void Vu0CopyVector(sceVu0FVECTOR out, const sceVu0FVECTOR in) { memcpy(out, in, sizeof(sceVu0FVECTOR)); }
static inline void Vu0ZeroVector(sceVu0FVECTOR out) { memset(out, 0, sizeof(sceVu0FVECTOR)); }
static inline void Vu0SubVector(sceVu0FVECTOR out, const sceVu0FVECTOR a, const sceVu0FVECTOR b)
{
    for (int i = 0; i < 4; ++i) out[i] = a[i] - b[i];
}
static inline void Vu0LoadMatrix(sceVu0FMATRIX m) { memcpy(work_matrix_0, m, sizeof(sceVu0FMATRIX)); }
static inline void Vu0ApplyVectorInline(sceVu0FVECTOR out, const sceVu0FVECTOR in)
{
    sceVu0FVECTOR r;
    for (int component = 0; component < 4; ++component)
        r[component] = work_matrix_0[0][component] * in[0] + work_matrix_0[1][component] * in[1] +
                       work_matrix_0[2][component] * in[2] + work_matrix_0[3][component] * 1.0f;
    memcpy(out, r, sizeof(r));
}
static inline void _NormalizeVector(sceVu0FVECTOR out, const sceVu0FVECTOR in)
{
    const float len = sqrtf(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
    for (int i = 0; i < 3; ++i) out[i] = in[i] / len;
    out[3] = in[3];
}
static inline void QueSetMatrix(sceVu0FMATRIX m, int que, sceVu0FVECTOR v)
{
    sceVu0FVECTOR n;
    _NormalizeVector(n, v);
    m[0][que] = n[0]; m[1][que] = n[1]; m[2][que] = n[2];
}
static inline void sceVu0UnitMatrix(sceVu0FMATRIX m)
{
    memset(m, 0, sizeof(sceVu0FMATRIX));
    for (int i = 0; i < 4; ++i) m[i][i] = 1.0f;
}
static inline float SgRSqrtf(float x) { return 1.0f / sqrtf(x); }

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %d: %s\n", __LINE__, #cond); ++failures; } } while (0)
'''


EPOCH_MAIN = r'''
static void init_packet_memory()
{
    objworkdbuf[0] = (sceVu0FVECTOR *)(host_memory + 0x10000);
    objworkdbuf[1] = (sceVu0FVECTOR *)(host_memory + 0x18000);
    objwork = objworkdbuf[0];
    sgd_top_addr = host_memory + 0x400;
}

int main()
{
    init_packet_memory();
    auto *mat_a = (SgMaterialC *)(host_memory + 0x1000);
    auto *mat_b = (SgMaterialC *)(host_memory + 0x2000);
    memset(mat_a, 0, sizeof(*mat_a));
    memset(mat_b, 0, sizeof(*mat_b));
    mat_a->cache_on = mat_b->cache_on = -1;
    u_int prim_a[4] = {0, 2, 0x1000, 0};
    u_int prim_b[4] = {0, 2, 0x2000, 0};

    const unsigned start_epoch = MikuPan_SgLightEpoch;
    SetMaterialDataVU(prim_a);
    CHECK(set_material_data_calls == 1);
    CHECK(MikuPan_SgLightEpoch > start_epoch);
    CHECK(sbuffer_p == 8);
    CHECK(vu1tag_num == 0);
    CHECK(append_dma_tag_calls == 0);
    CHECK(append_dma_buffer_calls == 0);
    CHECK(flush_model_calls == 0);
    CHECK(tagswap == 0);

    unsigned epoch = MikuPan_SgLightEpoch;
    SetMaterialDataVU(prim_a);
    CHECK(MikuPan_SgLightEpoch == epoch);
    CHECK(set_material_data_calls == 1);
    CHECK(cached_upload_calls == 0);
    CHECK(sbuffer_p == 8);

    ++MikuPan_SgLightEpoch; // external light/view invalidation
    epoch = MikuPan_SgLightEpoch;
    SetMaterialDataVU(prim_a);
    CHECK(cached_upload_calls == 1);
    CHECK(MikuPan_SgLightEpoch == epoch);
    SetMaterialDataVU(prim_a);
    CHECK(cached_upload_calls == 1);
    CHECK(MikuPan_SgLightEpoch == epoch);

    SetMaterialDataVU(prim_b);
    CHECK(set_material_data_calls == 2);
    CHECK(sbuffer_p == 16);
    epoch = MikuPan_SgLightEpoch;
    SetMaterialDataVU(prim_a);
    CHECK(cached_upload_calls == 2);
    CHECK(MikuPan_SgLightEpoch == epoch);
    CHECK(SgMaterialRepeatIsNoop(prim_a, 4));
    CHECK(vu1tag_num == 0);
    CHECK(tagswap == 0);

    SgLightCoordp = nullptr;
    epoch = MikuPan_SgLightEpoch;
    SetMaterialPointerCoordVU();
    CHECK(MikuPan_SgLightEpoch == epoch + 1);
    epoch = MikuPan_SgLightEpoch;
    SetMaterialPointerCoordVU();
    CHECK(MikuPan_SgLightEpoch == epoch);

    memset(point_lights, 0, sizeof(point_lights));
    memset(spot_lights, 0, sizeof(spot_lights));
    point_lights[0].pos[0] = 2.0f;
    point_lights[0].pos[1] = 3.0f;
    point_lights[0].pos[2] = 4.0f;
    point_lights[0].diffuse[0] = point_lights[0].diffuse[1] = point_lights[0].diffuse[2] = 80.0f;
    point_lights[0].specular[0] = point_lights[0].specular[1] = point_lights[0].specular[2] = 20.0f;
    point_lights[0].power = 2.0f;
    spot_lights[0].pos[0] = 1.0f;
    spot_lights[0].direction[2] = -1.0f;
    spot_lights[0].diffuse[0] = spot_lights[0].diffuse[1] = spot_lights[0].diffuse[2] = 90.0f;
    spot_lights[0].specular[0] = spot_lights[0].specular[1] = spot_lights[0].specular[2] = 30.0f;
    spot_lights[0].intens = 0.5f;
    spot_lights[0].power = 3.0f;

    epoch = MikuPan_SgLightEpoch;
    SgSetPointLights(point_lights, 1);
    CHECK(MikuPan_SgLightEpoch > epoch);
    epoch = MikuPan_SgLightEpoch;
    SgSetSpotLights(spot_lights, 1);
    CHECK(MikuPan_SgLightEpoch > epoch);

    SgPointGroupNum = 1;
    SgSpotGroupNum = 1;
    SgCOORDUNIT cp = {};
    for (int i = 0; i < 4; ++i) cp.lwmtx[i][i] = 1.0f;
    epoch = MikuPan_SgLightEpoch;
    SetDrawLightData(&cp);
    CHECK(MikuPan_SgLightEpoch > epoch);
    epoch = MikuPan_SgLightEpoch;
    SetDrawLightData(&cp);
    CHECK(MikuPan_SgLightEpoch == epoch);
    SetDrawLightData(&cp);
    CHECK(MikuPan_SgLightEpoch == epoch);

    memcpy(&point_lights[1], &point_lights[0], sizeof(SgLIGHT));
    point_lights[1].pos[0] = 6.0f;
    epoch = MikuPan_SgLightEpoch;
    SgSetPointLights(point_lights, 2);
    CHECK(MikuPan_SgLightEpoch > epoch);
    epoch = MikuPan_SgLightEpoch;
    SetDrawLightData(&cp);
    CHECK(MikuPan_SgLightEpoch > epoch);
    epoch = MikuPan_SgLightEpoch;
    SetMaterialDataVU(prim_a);
    CHECK(set_material_data_calls == 3);
    CHECK(MikuPan_SgLightEpoch > epoch);
    CHECK(sbuffer_p == 40);
    epoch = MikuPan_SgLightEpoch;
    SetMaterialDataVU(prim_a);
    CHECK(set_material_data_calls == 3);
    CHECK(cached_upload_calls == 2);
    CHECK(MikuPan_SgLightEpoch == epoch);

    spot_lights[0].intens = 0.25f;
    epoch = MikuPan_SgLightEpoch;
    SgSetSpotLights(spot_lights, 1);
    CHECK(MikuPan_SgLightEpoch > epoch);
    epoch = MikuPan_SgLightEpoch;
    SetDrawLightData(&cp);
    CHECK(MikuPan_SgLightEpoch > epoch);
    epoch = MikuPan_SgLightEpoch;
    SetDrawLightData(&cp);
    CHECK(MikuPan_SgLightEpoch == epoch);

    epoch = MikuPan_SgLightEpoch;
    SetMaterialPointerCoord();
    CHECK(MikuPan_SgLightEpoch > epoch);
    epoch = MikuPan_SgLightEpoch;
    SetMaterialPointerCoordVU();
    CHECK(MikuPan_SgLightEpoch > epoch);
    epoch = MikuPan_SgLightEpoch;
    SetMaterialPointerCoordVU();
    CHECK(MikuPan_SgLightEpoch == epoch);

    sceVu0FVECTOR ambient = {32.0f, 48.0f, 64.0f, 128.0f};
    epoch = MikuPan_SgLightEpoch;
    SgSetAmbient(ambient);
    CHECK(MikuPan_SgLightEpoch > epoch);
    epoch = MikuPan_SgLightEpoch;
    TAmbient[3] = 255.0f; // material baking owns this working alpha lane
    SgSetAmbient(ambient);
    CHECK(MikuPan_SgLightEpoch == epoch);
    ambient[3] = 64.0f;
    SgSetAmbient(ambient);
    CHECK(MikuPan_SgLightEpoch == epoch);
    ambient[0] += 1.0f;
    epoch = MikuPan_SgLightEpoch;
    SgSetAmbient(ambient);
    CHECK(MikuPan_SgLightEpoch > epoch);

    // Regression: shrinking from 2 active lights to 1 must clear unused lnum
    // slots to -1 so SetDrawLightData bumps the epoch and SetMaterialDataVU
    // never suffers a false cache hit when light #1 returns on a later block.
    memcpy(&spot_lights[1], &spot_lights[0], sizeof(SgLIGHT));
    spot_lights[1].pos[0] = 5.0f;
    spot_lights[1].intens = 0.6f;
    SgSetSpotLights(spot_lights, 2);
    SgPointGroupNum = 1;
    SgSpotGroupNum = 1;
    SetDrawLightData(&cp);
    CHECK(SgPointGroup[0].lnum[0] == 0 && SgPointGroup[0].lnum[1] == 1 && SgPointGroup[0].lnum[2] == -1);
    CHECK(SgSpotGroup[0].lnum[0] == 0 && SgSpotGroup[0].lnum[1] == 1 && SgSpotGroup[0].lnum[2] == -1);
    int prev_mat_calls = set_material_data_calls;
    SetMaterialDataVU(prim_a);
    CHECK(set_material_data_calls == prev_mat_calls + 1);

    // Block 2 culls point #1 and spot #1 (SEnable = 1) while group count stays 1.
    point_lights[1].SEnable = 1;
    spot_lights[1].SEnable = 1;
    epoch = MikuPan_SgLightEpoch;
    SetDrawLightData(&cp);
    CHECK(MikuPan_SgLightEpoch > epoch);
    CHECK(SgPointGroup[0].lnum[0] == 0 && SgPointGroup[0].lnum[1] == -1 && SgPointGroup[0].lnum[2] == -1);
    CHECK(SgSpotGroup[0].lnum[0] == 0 && SgSpotGroup[0].lnum[1] == -1 && SgSpotGroup[0].lnum[2] == -1);
    prev_mat_calls = set_material_data_calls;
    SetMaterialDataVU(prim_a);
    CHECK(set_material_data_calls == prev_mat_calls + 1);

    // Block 3 re-enables point #1 and spot #1: must re-bake (not false hit!).
    point_lights[1].SEnable = 0;
    spot_lights[1].SEnable = 0;
    epoch = MikuPan_SgLightEpoch;
    SetDrawLightData(&cp);
    CHECK(MikuPan_SgLightEpoch > epoch);
    CHECK(SgPointGroup[0].lnum[0] == 0 && SgPointGroup[0].lnum[1] == 1 && SgPointGroup[0].lnum[2] == -1);
    CHECK(SgSpotGroup[0].lnum[0] == 0 && SgSpotGroup[0].lnum[1] == 1 && SgSpotGroup[0].lnum[2] == -1);
    prev_mat_calls = set_material_data_calls;
    SetMaterialDataVU(prim_a);
    CHECK(set_material_data_calls == prev_mat_calls + 1);

    if (failures) return 1;
    puts("material cache epochs stable; DMA packet writes absent; light changes invalidate");
    return 0;
}
'''



CAMERA_PRELUDE = r'''
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include "cglm/cglm.h"

using sceVu0FVECTOR = float[4];

mat4 WorldClipView = {0};
mat4 WorldView = {0};
mat4 projection = {0};
mat4 ViewClip = {0};
mat4 WorldClip = {0};
static mat4 g_cached_model_matrix;
static int g_has_cached_model = 0;
static mat4 g_derived_key_view;
static mat4 g_derived_key_projection;
static mat4 g_derived_vp;
static mat3 g_derived_view_normal;
static int g_derived_valid = 0;
static bool g_batch_room_models = false;
static bool g_room_model_dirty = false;

#define MIKUPAN_GPU_MATRIX_MVP 1
#define MIKUPAN_GPU_MATRIX_MODEL_VIEW 2
#define MIKUPAN_GPU_MATRIX_NORMAL3 3
#define MIKUPAN_GPU_MATRIX_MODEL 4

static mat4 uploaded_mvp;
static mat4 uploaded_model_view;
static mat3 uploaded_normal3;
static mat4 uploaded_model;
static int mvp_uploads = 0;
static int model_view_uploads = 0;
static int normal3_uploads = 0;
static int model_uploads = 0;

void MikuPan_GPUSetMatrixById(int id, const float *mat)
{
    if (id == MIKUPAN_GPU_MATRIX_MVP)
    {
        memcpy(uploaded_mvp, mat, sizeof(uploaded_mvp));
        ++mvp_uploads;
    }
    else if (id == MIKUPAN_GPU_MATRIX_MODEL_VIEW)
    {
        memcpy(uploaded_model_view, mat, sizeof(uploaded_model_view));
        ++model_view_uploads;
    }
    else if (id == MIKUPAN_GPU_MATRIX_NORMAL3)
    {
        memcpy(uploaded_normal3, mat, sizeof(uploaded_normal3));
        ++normal3_uploads;
    }
    else if (id == MIKUPAN_GPU_MATRIX_MODEL)
    {
        memcpy(uploaded_model, mat, sizeof(uploaded_model));
        ++model_uploads;
    }
}

#define MIKUPAN_SET_MAT4(id, name, mat) MikuPan_GPUSetMatrixById((id), (const float *)(mat))
#define MIKUPAN_SET_MAT3(id, name, mat) MikuPan_GPUSetMatrixById((id), (const float *)(mat))

void MikuPan_PerfStateChange(void) {}

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %d: %s\n", __LINE__, #cond); ++failures; } } while (0)

static bool same_bits(const float *a, const float *b, int count)
{
    return memcmp(a, b, count * sizeof(float)) == 0;
}

static float max_abs_diff_mat3(const mat3 a, const mat3 b)
{
    float worst = 0.0f;
    for (int column = 0; column < 3; ++column)
        for (int row = 0; row < 3; ++row)
            worst = fmaxf(worst, fabsf(a[column][row] - b[column][row]));
    return worst;
}

static void make_projection(mat4 out)
{
    glm_mat4_zero(out);
    out[0][0] = 1.3125f;
    out[1][1] = 1.75f;
    out[0][2] = 0.03125f;
    out[1][2] = -0.0234375f;
    out[2][2] = -1.0002f;
    out[2][3] = -1.0f;
    out[3][2] = -20.002f;
}

static void make_random_rotation(std::mt19937 &gen, mat4 out)
{
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    std::uniform_real_distribution<float> angle_dist(-3.0f, 3.0f);
    vec3 axis = {dist(gen), dist(gen), dist(gen)};
    if (glm_vec3_norm(axis) < 0.125f)
    {
        axis[0] = 0.75f;
        axis[1] = -0.25f;
        axis[2] = 0.5f;
    }
    glm_vec3_normalize(axis);
    glm_mat4_identity(out);
    glm_rotate(out, angle_dist(gen), axis);
    out[3][0] = dist(gen) * 20.0f;
    out[3][1] = dist(gen) * 20.0f;
    out[3][2] = dist(gen) * 20.0f;
}

static void scale_rotation_columns(mat4 m, float x, float y, float z)
{
    const float scale[3] = {x, y, z};
    for (int column = 0; column < 3; ++column)
        for (int row = 0; row < 3; ++row)
            m[column][row] *= scale[column];
}

static void make_case_matrix(std::mt19937 &gen, int category, mat4 out)
{
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    make_random_rotation(gen, out);
    switch (category)
    {
        case 0:
            break;
        case 1:
        {
            const int mirrored = (int)(dist(gen) < 0.0f) + (int)(fabsf(dist(gen)) < 0.5f);
            for (int row = 0; row < 3; ++row)
                out[mirrored % 3][row] = -out[mirrored % 3][row];
            break;
        }
        case 2:
        {
            const float scale = dist(gen) < 0.0f ? 0.35f + fabsf(dist(gen)) * 0.25f
                                                 : 1.25f + fabsf(dist(gen)) * 0.75f;
            scale_rotation_columns(out, scale, scale, scale);
            break;
        }
        case 3:
            scale_rotation_columns(out,
                                   0.5f + fabsf(dist(gen)),
                                   0.5f + fabsf(dist(gen)),
                                   0.5f + fabsf(dist(gen)));
            break;
        case 4:
            out[1][0] += 0.03125f + fabsf(dist(gen)) * 0.125f;
            out[2][1] += 0.0234375f + fabsf(dist(gen)) * 0.125f;
            break;
        case 5:
            for (int row = 0; row < 3; ++row)
                out[2][row] = out[0][row] * 1.0e-7f;
            break;
        case 6:
            out[1][1] = NAN;
            break;
        default:
            out[0][2] = INFINITY;
            break;
    }
}
'''


CAMERA_MAIN = r'''
int main()
{
    mat4 identity;
    glm_mat4_identity(identity);

    mat4 view;
    std::mt19937 initial_gen(0x5c);
    make_random_rotation(initial_gen, view);
    make_projection(projection);
    memcpy(WorldView, view, sizeof(WorldView));

    g_has_cached_model = 0;
    g_derived_valid = 0;
    MikuPan_SetModelTransformMatrix(identity);

    CHECK(model_uploads == 1);
    CHECK(same_bits(&uploaded_model_view[0][0], &WorldView[0][0], 16));
    mat4 expected_vp;
    glm_mat4_mul(projection, WorldView, expected_vp);
    CHECK(same_bits(&uploaded_mvp[0][0], &expected_vp[0][0], 16));

    mat3 view3, exact_normal;
    glm_mat4_pick3(WorldView, view3);
    glm_mat3_inv(view3, exact_normal);
    glm_mat3_transpose(exact_normal);
    CHECK(max_abs_diff_mat3(uploaded_normal3, exact_normal) < 1e-4f);
    CHECK(same_bits(&uploaded_normal3[0][0], &view3[0][0], 9));

    int before_uploads = mvp_uploads;
    MikuPan_SetModelTransformMatrix(identity);
    CHECK(mvp_uploads == before_uploads);

    WorldView[3][0] += 0.25f;
    projection[0][0] *= 1.0009765625f;
    MikuPan_SetModelTransformMatrix(identity);
    CHECK(mvp_uploads == before_uploads + 1);
    glm_mat4_mul(projection, WorldView, expected_vp);
    CHECK(same_bits(&uploaded_mvp[0][0], &expected_vp[0][0], 16));

    glm_mat4_identity(WorldView);
    make_projection(projection);
    g_derived_valid = 0;

    std::mt19937 gen(0x60060);
    int fast_cases = 0;
    int fallback_cases = 0;
    for (int test = 0; test < 2400; ++test)
    {
        const int category = test % 8;
        mat4 model;
        make_case_matrix(gen, category, model);
        g_has_cached_model = 0;
        MikuPan_SetModelTransformMatrix(model);

        mat3 mv3, reference;
        glm_mat4_pick3(uploaded_model_view, mv3);
        const bool fast = MikuPan_IsOrthonormalMat3(mv3);
        const bool expect_fast = category == 0 || category == 1;
        if (fast != expect_fast)
        {
            printf("orthonormal classification mismatch test %d category %d fast %d\n",
                   test, category, (int)fast);
            ++failures;
        }

        glm_mat3_inv(mv3, reference);
        glm_mat3_transpose(reference);
        if (fast)
        {
            ++fast_cases;
            CHECK(same_bits(&uploaded_normal3[0][0], &mv3[0][0], 9));
            const float error = max_abs_diff_mat3(uploaded_normal3, reference);
            if (!(error < 1e-4f))
            {
                printf("fast normal error %.9g test %d category %d\n", error, test, category);
                ++failures;
            }
        }
        else
        {
            ++fallback_cases;
            if (!same_bits(&uploaded_normal3[0][0], &reference[0][0], 9))
            {
                printf("fallback normal not bit-exact test %d category %d\n", test, category);
                ++failures;
            }
        }
        if (failures > 8) return 1;
    }

    CHECK(fast_cases == 600);
    CHECK(fallback_cases == 1800);
    if (failures) return 1;
    puts("identity/worldview cache plus 2400 orthonormal matrix cases passed");
    return 0;
}
'''


LIGHT_PARITY_MAIN = r'''
static void init_packet_memory()
{
    objworkdbuf[0] = (sceVu0FVECTOR *)(host_memory + 0x10000);
    objworkdbuf[1] = (sceVu0FVECTOR *)(host_memory + 0x18000);
    objwork = objworkdbuf[0];
    sgd_top_addr = host_memory + 0x400;
}

struct ConsumedLighting
{
    int point_groups;
    int spot_groups;
    int point_lnum[3];
    int spot_lnum[3];
    sceVu0FVECTOR point_btimes;
    sceVu0FVECTOR spot_btimes;
    LMATRIX point_dcolor;
    LMATRIX point_scolor;
    LMATRIX spot_dcolor;
    LMATRIX spot_scolor;
    sceVu0FVECTOR spot_intens;
    sceVu0FVECTOR spot_intens_b;
};

static void capture_consumed(ConsumedLighting &out)
{
    memset(&out, 0, sizeof(out));
    out.point_groups = SgPointGroupNum;
    out.spot_groups = SgSpotGroupNum;
    memcpy(out.point_lnum, SgPointGroup[0].lnum, sizeof(out.point_lnum));
    memcpy(out.spot_lnum, SgSpotGroup[0].lnum, sizeof(out.spot_lnum));
    memcpy(out.point_btimes, SgPointGroup[0].btimes, sizeof(out.point_btimes));
    memcpy(out.spot_btimes, SgSpotGroup[0].btimes, sizeof(out.spot_btimes));
    memcpy(out.point_dcolor, SgPointGroup[0].DColorMtx, sizeof(out.point_dcolor));
    memcpy(out.point_scolor, SgPointGroup[0].SColorMtx, sizeof(out.point_scolor));
    memcpy(out.spot_dcolor, SgSpotGroup[0].DColorMtx, sizeof(out.spot_dcolor));
    memcpy(out.spot_scolor, SgSpotGroup[0].SColorMtx, sizeof(out.spot_scolor));
    memcpy(out.spot_intens, SgLightCoordp->Spot_intens, sizeof(out.spot_intens));
    memcpy(out.spot_intens_b, SgLightCoordp->Spot_intens_b, sizeof(out.spot_intens_b));
}

static bool same_consumed(const ConsumedLighting &a, const ConsumedLighting &b)
{
    return a.point_groups == b.point_groups && a.spot_groups == b.spot_groups &&
           memcmp(a.point_lnum, b.point_lnum, sizeof(a.point_lnum)) == 0 &&
           memcmp(a.spot_lnum, b.spot_lnum, sizeof(a.spot_lnum)) == 0 &&
           memcmp(a.point_btimes, b.point_btimes, sizeof(a.point_btimes)) == 0 &&
           memcmp(a.spot_btimes, b.spot_btimes, sizeof(a.spot_btimes)) == 0 &&
           memcmp(a.point_dcolor, b.point_dcolor, sizeof(a.point_dcolor)) == 0 &&
           memcmp(a.point_scolor, b.point_scolor, sizeof(a.point_scolor)) == 0 &&
           memcmp(a.spot_dcolor, b.spot_dcolor, sizeof(a.spot_dcolor)) == 0 &&
           memcmp(a.spot_scolor, b.spot_scolor, sizeof(a.spot_scolor)) == 0 &&
           memcmp(a.spot_intens, b.spot_intens, sizeof(a.spot_intens)) == 0 &&
           memcmp(a.spot_intens_b, b.spot_intens_b, sizeof(a.spot_intens_b)) == 0;
}

static bool all_bytes(const void *memory, size_t size, unsigned char value)
{
    const unsigned char *bytes = (const unsigned char *)memory;
    for (size_t i = 0; i < size; ++i)
        if (bytes[i] != value) return false;
    return true;
}

static int active_light_count(const SgLIGHT *lights, int count)
{
    int active = 0;
    for (int i = 0; i < count; ++i)
        if (lights[i].Enable == 0 && lights[i].SEnable == 0) ++active;
    return active;
}

static void reset_group_state(int point_groups, int spot_groups)
{
    memset(SgPointGroup, 0, sizeof(SgPointGroup));
    memset(SgSpotGroup, 0, sizeof(SgSpotGroup));
    SgPointGroupNum = point_groups;
    SgSpotGroupNum = spot_groups;
}

int main()
{
    init_packet_memory();
    std::mt19937 gen(0x51a7);
    std::uniform_real_distribution<float> dist(-32.0f, 32.0f);
    std::uniform_real_distribution<float> color_dist(0.0f, 255.0f);
    std::uniform_int_distribution<int> count_dist(0, 5);
    std::uniform_int_distribution<int> flag_dist(0, 3);

    for (int test = 0; test < 600; ++test)
    {
        memset(point_lights, 0, sizeof(point_lights));
        memset(spot_lights, 0, sizeof(spot_lights));
        SgPointNum = count_dist(gen);
        SgSpotNum = count_dist(gen);
        for (int i = 0; i < 16; ++i)
        {
            for (int k = 0; k < 3; ++k)
            {
                point_lights[i].pos[k] = dist(gen);
                point_lights[i].diffuse[k] = color_dist(gen);
                point_lights[i].specular[k] = color_dist(gen);
                spot_lights[i].pos[k] = dist(gen);
                spot_lights[i].direction[k] = dist(gen) * 0.04f;
                spot_lights[i].diffuse[k] = color_dist(gen);
                spot_lights[i].specular[k] = color_dist(gen);
            }
            point_lights[i].power = fabsf(dist(gen)) + 0.03125f;
            point_lights[i].intens = 0.5f + fabsf(dist(gen)) * 0.01f;
            spot_lights[i].power = fabsf(dist(gen)) + 0.03125f;
            spot_lights[i].btimes = spot_lights[i].power;
            spot_lights[i].intens = fabsf(dist(gen)) * 0.015625f;
            spot_lights[i].intens_b = 0.75f + fabsf(dist(gen)) * 0.03125f;
            point_lights[i].Enable = flag_dist(gen) == 0 ? 1 : 0;
            point_lights[i].SEnable = flag_dist(gen) == 0 ? 1 : 0;
            spot_lights[i].Enable = flag_dist(gen) == 0 ? 1 : 0;
            spot_lights[i].SEnable = flag_dist(gen) == 0 ? 1 : 0;
        }

        SgCOORDUNIT cp = {};
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 4; ++row)
                cp.lwmtx[column][row] = dist(gen) * 0.03125f;
        for (int i = 0; i < 3; ++i) cp.lwmtx[i][i] += 1.75f;
        cp.lwmtx[3][3] = 1.0f;

        const int input_point_groups = active_light_count(point_lights, SgPointNum) != 0 ? 1 : 0;
        const int input_spot_groups = active_light_count(spot_lights, SgSpotNum) != 0 ? 1 : 0;

        reset_group_state(input_point_groups, input_spot_groups);
        SetMaterialPointerCoordVU();
        memset(&g_vita_draw_light_coord, 0xA5, sizeof(g_vita_draw_light_coord));
        SetDrawLightData(&cp);
        ConsumedLighting optimized;
        capture_consumed(optimized);
        CHECK(all_bytes(g_vita_draw_light_coord.Point_pos,
                        sizeof(g_vita_draw_light_coord.Point_pos), 0xA5));
        CHECK(all_bytes(&g_vita_draw_light_coord.Point_eyevec,
                        sizeof(g_vita_draw_light_coord.Point_eyevec), 0xA5));
        CHECK(all_bytes(g_vita_draw_light_coord.Spot_pos,
                        sizeof(g_vita_draw_light_coord.Spot_pos), 0xA5));
        CHECK(all_bytes(g_vita_draw_light_coord.Spot_WDLightMtx,
                        sizeof(g_vita_draw_light_coord.Spot_WDLightMtx), 0xA5));
        CHECK(all_bytes(g_vita_draw_light_coord.Spot_SLightMtx,
                        sizeof(g_vita_draw_light_coord.Spot_SLightMtx), 0xA5));

        alignas(16) SgVULightCoord reference_coord;
        memset(&reference_coord, 0xA5, sizeof(reference_coord));
        SgLightCoordp = &reference_coord;
        reset_group_state(input_point_groups, input_spot_groups);
        SetPointGroup();
        sceVu0FMATRIX reference_basis;
        sceVu0UnitMatrix(reference_basis);
        for (int i = 0; i < 3; ++i)
        {
            const float x = cp.lwmtx[0][i];
            const float y = cp.lwmtx[1][i];
            const float z = cp.lwmtx[2][i];
            const float scale = SgRSqrtf(x * x + y * y + z * z);
            reference_basis[i][0] = x * scale;
            reference_basis[i][1] = y * scale;
            reference_basis[i][2] = z * scale;
        }
        SetSpotGroup(reference_basis);
        ConsumedLighting reference;
        capture_consumed(reference);

        if (!same_consumed(optimized, reference))
        {
            printf("draw lighting mismatch test %d groups p=%d/%d s=%d/%d counts p=%d s=%d\n",
                   test, optimized.point_groups, reference.point_groups,
                   optimized.spot_groups, reference.spot_groups, SgPointNum, SgSpotNum);
            ++failures;
            if (failures > 6) return 1;
        }
    }

    if (failures) return 1;
    puts("SetDrawLightData Vita outputs bit-match full reference for 600 randomized scenes; prerender-only fields untouched");
    return 0;
}
'''


class Room3dOptTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="opt60-room3d-")
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        cls.sglight = (ENGINE_SRC / "graphics/graph3d/sglight.cpp").read_text(encoding="utf-8")

    def test_select_light_neon_matches_scalar_reference(self):
        start = self.sglight.index("#if defined(__ARM_NEON) || defined(__ARM_NEON__)\n#define SG_SELECT_LIGHT_NEON")
        end = self.sglight.index("\n\nvoid SgPreRenderPrim", start)
        extracted = self.sglight[start:end]
        source = NEON_PRELUDE + "\n" + extracted + "\n" + SELECT_REFERENCE_AND_MAIN
        compile_and_run(
            self.work / "select",
            "test_select_light",
            source,
            definitions=("__vita__", "__ARM_NEON__", "MIKUPAN_VITA_HARDWARE=1"),
        )

    def test_material_cache_and_epoch_stability(self):
        cache_start = self.sglight.index("#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS\nstatic int old_tag_buf")
        cache_end = self.sglight.index("#endif\n\nvoid SetMaterialDataVU", cache_start)
        cache_helpers = self.sglight[cache_start:cache_end] + "#endif\n"
        coord_decl = "alignas(16) static SgVULightCoord g_vita_draw_light_coord;"
        self.assertIn(coord_decl, self.sglight)
        fragments = [
            cache_helpers,
            coord_decl,
            extract_function(self.sglight, "void SetMaterialDataVU(u_int *prim)"),
            extract_function(self.sglight, "void SetMaterialPointerCoord()"),
            extract_function(self.sglight, "void SetMaterialPointerCoordVU()"),
            extract_function(self.sglight, "static void SetPointGroupImpl(bool write_positions)"),
            extract_function(self.sglight, "static void SetSpotGroupImpl(sceVu0FMATRIX wlmtx, bool write_positions)"),
            extract_function(self.sglight, "void SetPointGroup()"),
            extract_function(self.sglight, "static void SetPointGroupDraw()"),
            extract_function(self.sglight, "void SetSpotGroup(sceVu0FMATRIX wlmtx)"),
            extract_function(self.sglight, "static void SetSpotGroupDraw()"),
            extract_function(self.sglight, "void SetDrawLightData(SgCOORDUNIT *cp)"),
            extract_function(self.sglight, "void SgSetPointLights(SgLIGHT *lights, int num)"),
            extract_function(self.sglight, "void SgSetSpotLights(SgLIGHT *lights, int num)"),
            extract_function(self.sglight, "void SgSetAmbient(sceVu0FVECTOR ambient)"),
        ]
        source = EPOCH_PRELUDE + "\n" + "\n".join(fragments) + "\n" + EPOCH_MAIN
        compile_and_run(
            self.work / "epoch",
            "test_room3d_epoch",
            source,
            definitions=("__vita__", "MIKUPAN_VITA_EXTEND_PRESET_RUNS"),
        )

    def test_camera_identity_and_orthonormal_fast_paths(self):
        camera = (ENGINE_SRC / "mikupan/rendering/mikupan_camera.cpp").read_text(encoding="utf-8")
        fragments = [
            extract_function(camera, "static bool MikuPan_IsExactIdentityMat4(mat4 m)"),
            extract_function(camera, "static float MikuPan_Mat3ColumnDot(mat3 m, int a, int b)"),
            extract_function(camera, "static bool MikuPan_IsOrthonormalMat3(mat3 m)"),
            extract_function(camera, "static bool MikuPan_ViewDerivedKeyMatches(void)"),
            extract_function(camera, "static void MikuPan_UpdateViewDerived(void)"),
            extract_function(camera, "static void MikuPan_RecomputeAndUploadDerived(void)"),
            extract_function(camera, "void MikuPan_SetModelTransformMatrix(sceVu0FVECTOR *m)"),
        ]
        source = CAMERA_PRELUDE + "\n" + "\n".join(fragments) + "\n" + CAMERA_MAIN
        deps = Path(os.environ.get("FFV_DEPS_DIR", ROOT.parent / "deps"))
        cglm_include = Path(os.environ.get("CGLM_INCLUDE", deps / "cglm/include"))
        self.assertTrue((cglm_include / "cglm/mat4.h").is_file())
        neon_mat4 = (cglm_include / "cglm/simd/neon/mat4.h").read_text(encoding="utf-8")
        self.assertIn("glm_mat4_mul_neon", neon_mat4)
        compile_and_run(
            self.work / "camera",
            "test_camera_fast_paths",
            source,
            definitions=("__vita__",),
            include_dirs=(cglm_include,),
        )

    def test_draw_lighting_vita_outputs_match_full_reference(self):
        coord_decl = "alignas(16) static SgVULightCoord g_vita_draw_light_coord;"
        fragments = [
            coord_decl,
            extract_function(self.sglight, "void SetMaterialPointerCoord()"),
            extract_function(self.sglight, "void SetMaterialPointerCoordVU()"),
            extract_function(self.sglight, "static void SetPointGroupImpl(bool write_positions)"),
            extract_function(self.sglight, "static void SetSpotGroupImpl(sceVu0FMATRIX wlmtx, bool write_positions)"),
            extract_function(self.sglight, "void SetPointGroup()"),
            extract_function(self.sglight, "static void SetPointGroupDraw()"),
            extract_function(self.sglight, "void SetSpotGroup(sceVu0FMATRIX wlmtx)"),
            extract_function(self.sglight, "static void SetSpotGroupDraw()"),
            extract_function(self.sglight, "void SetDrawLightData(SgCOORDUNIT *cp)"),
        ]
        source = EPOCH_PRELUDE + "\n" + "\n".join(fragments) + "\n" + LIGHT_PARITY_MAIN
        compile_and_run(
            self.work / "light_parity",
            "test_draw_light_parity",
            source,
            definitions=("__vita__", "MIKUPAN_VITA_EXTEND_PRESET_RUNS"),
        )

    def test_lighting_prerender_and_preset_bounds_source_structure(self):
        draw = extract_function(self.sglight, "void SetDrawLightData(SgCOORDUNIT *cp)")
        vita_start = draw.index("#ifdef __vita__")
        vita_end = draw.index("#else", vita_start)
        vita_branch = draw[vita_start:vita_end]
        self.assertIn("SetPointGroupDraw();", vita_branch)
        self.assertIn("SetSpotGroupDraw();", vita_branch)
        for dead in ("SgRSqrtf", "Vu0LoadMatrix", "Vu0ApplyVectorInline", "QueSetMatrix", "SetSpotGroup(tmp)"):
            self.assertNotIn(dead, vita_branch)

        full = extract_function(self.sglight, "void SetLightData(SgCOORDUNIT *cp0, SgCOORDUNIT *cp1)")
        self.assertIn("SetPointGroup();", full)
        self.assertIn("SetSpotGroup(tmp);", full)
        self.assertNotIn("SetPointGroupDraw", full)
        self.assertNotIn("SetSpotGroupDraw", full)

        prerender = extract_function(self.sglight, "void SgPreRenderPrim(u_int *prim)")
        self.assertIn("SetLightData(&lcp[prim[2]], NULL);", prerender)
        self.assertNotIn("SetDrawLightData", prerender)

        sgsup = (ENGINE_SRC / "graphics/graph3d/sgsup.cpp").read_text(encoding="utf-8")
        bounds = extract_function(sgsup, "static int CheckPresetBounds(u_int *prim, bool write_vu_matrices,")
        self.assertIn("write_vu_matrices || MikuPan_IsMirrorReflectionPass()", bounds)
        self.assertIn("Vu0CopyMatrix(*(sceVu0FMATRIX *) &SCRATCHPAD[0x430]", bounds)

    def test_read_lights_exact_cache(self):
        start = self.sglight.index("static void SgReadLightsParse(")
        end = self.sglight.index("u_int *GetNextUnpackAddr(u_int *prim)", start)
        harness = (TOOLS / "opt_tests/test_sgreadlights_cache.cpp").read_text(encoding="utf-8")
        marker, = [line for line in harness.splitlines() if line.startswith("// EXTRACTED_ENGINE_CODE")]
        source = harness.replace(marker, self.sglight[start:end])
        compile_and_run(self.work / "packets", "test_room3d_packets", source)

    def test_vita_dma_dead_packet_source_structure(self):
        sgsup = (ENGINE_SRC / "graphics/graph3d/sgsup.cpp").read_text(encoding="utf-8")
        node = extract_function(sgsup, "static void SetVUMeshDataPNode(u_int *prim, int *remaining)")
        vita_start = node.index("#ifdef __vita__")
        vita_end = node.index("#else", vita_start)
        vita_branch = node[vita_start:vita_end]
        self.assertIn("MikuPan_RenderPresetNode", vita_branch)
        self.assertNotIn("AppendDma", vita_branch)
        self.assertNotIn("FlushModel", vita_branch)
        self.assertNotIn("LoadSgProg", vita_branch)

        sgdma = (ENGINE_SRC / "graphics/graph3d/sgdma.cpp").read_text(encoding="utf-8")
        image = extract_function(sgdma, "void GsImageProcess(u_int *prim)")
        self.assertIn("#ifdef __vita__", image)
        tri2 = extract_function(sgdma, "void LoadTRI2Files(u_int *prim)")
        previous = tri2.index("previous_tri2_prim = prim;")
        vita_return = tri2.index("#ifdef __vita__", previous)
        self.assertLess(vita_return, tri2.index("tnum = prim[2];"))
        self.assertIn("MikuPan_BakedTexture_LoadList(&prim[4]);", sgsup)


if __name__ == "__main__":
    unittest.main()
