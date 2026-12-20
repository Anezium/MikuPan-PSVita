// Host proof for the per-frame SgReadLights cache (opt60 track 3).
//
// The python driver extracts the real implementations of SgReadLightsParse,
// the content hash, the copy-out helpers and the cached SgReadLights wrapper
// from engine/MikuPan/src/graphics/graph3d/sglight.cpp and prepends this
// file's shim layer, so the test exercises the shipping code rather than a
// copy of it.
//
// Covered behavior:
//   * first call parses, repeated calls hit and do not re-parse,
//   * outputs are copied out, so mutating the caller arrays never corrupts
//     the cache and the next hit restores them,
//   * in-place light packet mutation invalidates through the content hash,
//   * root lwmtx mutation invalidates,
//   * a second room alternates without thrashing (multi-entry cache),
//   * mutations past the caller's clamp do not invalidate (they never reach
//     the output),
//   * lights embedded in the model itself (light_top == NULL) cache too, as
//     do explicit (sgd, light pack) pairs.
//
// Parse activity is observed through the _TransPPower/_TransSPower shims,
// which only run inside SgReadLightsParse.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using u_int = unsigned int;
using u_char = unsigned char;
using u_short = unsigned short;

typedef float sceVu0FVECTOR[4];
typedef sceVu0FVECTOR sceVu0FMATRIX[4];

typedef struct SgCOORDUNIT SgCOORDUNIT;
struct SgCOORDUNIT {
    sceVu0FMATRIX matrix;
    sceVu0FMATRIX lwmtx;
    sceVu0FMATRIX workm;
    sceVu0FVECTOR rot;
    int parent;
    u_int flg;
    u_int edge_check;
    u_int camin;
};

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

typedef struct {
    u_int VersionID;
    u_char MAPFLAG;
    u_char kind;
    u_short materials;
    int coordp;
    int matp;
    u_int phead;
    u_int blocks;
    u_int primitives[];
} HeaderSection;

// ---------------------------------------------------------------------------
// Memory model. Every "host pointer" is a byte offset into g_mem, mirroring
// the engine's PS2-offset addressing closely enough for the extracted code.
// ---------------------------------------------------------------------------

static unsigned char g_mem[1 << 17];
static SgCOORDUNIT g_coords[8];

static inline SgCOORDUNIT *GetCoordP(HeaderSection *hs)
{
    if (hs->coordp <= 0 || hs->coordp > 8)
    {
        return (SgCOORDUNIT *)nullptr;
    }

    return &g_coords[hs->coordp - 1];
}

void *MikuPan_GetHostPointer(int offset)
{
    if (offset == 0)
    {
        return nullptr;
    }

    return g_mem + offset;
}

static inline u_int *GetNextProcUnitHeaderPtr(const u_int *prim)
{
    if (prim[0] != 0x0)
    {
        return (u_int *)((uintptr_t)prim + prim[0]);
    }

    return nullptr;
}

// ---------------------------------------------------------------------------
// Math shims. _TransPPower/_TransSPower only run inside the parse, so their
// counters observe re-parsing directly.
// ---------------------------------------------------------------------------

static int g_parse_ppower_calls = 0;
static int g_parse_spower_calls = 0;

static inline void Vu0CopyVector(sceVu0FVECTOR dst, const sceVu0FVECTOR src)
{
    memcpy(dst, src, sizeof(sceVu0FVECTOR));
}

static inline void Vu0ZeroVector(sceVu0FVECTOR dst)
{
    memset(dst, 0, sizeof(sceVu0FVECTOR));
}

static inline float Vu0DotProduct(const sceVu0FVECTOR a, const sceVu0FVECTOR b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static inline float SgSqrtf(float f)
{
    return sqrtf(f);
}

static inline float SgCosfd(float deg)
{
    return cosf(deg * 3.1415927f / 180.0f);
}

static inline void sceVu0ApplyMatrix(sceVu0FVECTOR out, const sceVu0FMATRIX m, const sceVu0FVECTOR v)
{
    sceVu0FVECTOR tmp;

    for (int r = 0; r < 4; r++)
    {
        tmp[r] = m[0][r] * v[0] + m[1][r] * v[1] + m[2][r] * v[2] + m[3][r] * v[3];
    }

    memcpy(out, tmp, sizeof(tmp));
}

static inline void sceVu0SubVector(sceVu0FVECTOR out, const sceVu0FVECTOR a, const sceVu0FVECTOR b)
{
    out[0] = a[0] - b[0];
    out[1] = a[1] - b[1];
    out[2] = a[2] - b[2];
    out[3] = a[3] - b[3];
}

static inline float _TransPPower(float scale)
{
    g_parse_ppower_calls++;
    return scale * 1000.0f;
}

static inline float _TransSPower(float scale)
{
    g_parse_spower_calls++;
    return scale * 2000.0f;
}

// EXTRACTED_ENGINE_CODE — the driver inserts the sglight.cpp region here.

// ---------------------------------------------------------------------------
// Test harness
// ---------------------------------------------------------------------------

static int g_failures = 0;

#define CHECK(cond)                                                                            \
    do                                                                                         \
    {                                                                                          \
        if (!(cond))                                                                           \
        {                                                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                             \
            g_failures++;                                                                      \
        }                                                                                      \
    } while (0)

static int parse_calls()
{
    return g_parse_ppower_calls + g_parse_spower_calls;
}

// Chain unit layout in memory: prim[0] rel-next, prim[1]=11, prim[2]=type,
// prim[3]=num, payload vectors from prim[4].
static u_int g_unit_offsets[8];
static int g_unit_count;

static void put_unit(int byte_offset, int type, int num, const float *payload, int payload_dwords)
{
    u_int *prim = (u_int *)(g_mem + byte_offset);

    g_unit_offsets[g_unit_count++] = (u_int)byte_offset;
    prim[0] = 0;
    prim[1] = 11;
    prim[2] = (u_int)type;
    prim[3] = (u_int)num;
    memset(&prim[4], 0, payload_dwords * sizeof(float));
    memcpy(&prim[4], payload, payload_dwords * sizeof(float));
}

static void link_units()
{
    for (int i = 0; i + 1 < g_unit_count; i++)
    {
        u_int *prim = (u_int *)(g_mem + g_unit_offsets[i]);
        prim[0] = g_unit_offsets[i + 1] - g_unit_offsets[i];
    }
}

static HeaderSection *put_header(int byte_offset, int coord_index, u_int first_unit)
{
    HeaderSection *hs = (HeaderSection *)(g_mem + byte_offset);

    memset(hs, 0, sizeof(HeaderSection) + sizeof(u_int));
    hs->VersionID = 0x1050;
    hs->coordp = coord_index;
    hs->blocks = 2;
    hs->primitives[0] = (u_int)first_unit;
    return hs;
}

static void unit_matrix(sceVu0FMATRIX m)
{
    memset(m, 0, sizeof(sceVu0FMATRIX));

    for (int i = 0; i < 4; i++)
    {
        m[i][i] = 1.0f;
    }
}

// Memory map:
//   0x100  header A      0x200  header B      0x300  header C
//   0x400+ A chain (ambient, parallel, 2 points, 1 spot)
//   0x600+ B chain (ambient, 1 point)
//   0x1000+ C chain: a single 20-point unit with room for the full payload
static void build_models()
{
    memset(g_mem, 0, sizeof(g_mem));
    memset(g_coords, 0, sizeof(g_coords));

    unit_matrix(g_coords[0].lwmtx);
    g_coords[0].lwmtx[3][0] = 10.0f;
    g_coords[0].lwmtx[3][1] = 20.0f;
    g_coords[0].lwmtx[3][2] = 30.0f;
    g_coords[0].lwmtx[3][3] = 1.0f;

    g_unit_count = 0;
    {
        float amb[4] = {64.0f, 65.0f, 66.0f, 0.0f};
        put_unit(0x400, 3, 1, amb, 4);

        float par[8] = {128.0f, 128.0f, 128.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f};
        put_unit(0x440, 0, 1, par, 8);

        float pt[16] = {
            200.0f, 150.0f, 100.0f, 50.0f, 1.0f, 2.0f, 3.0f, 1.0f,
            210.0f, 160.0f, 110.0f, 60.0f, 4.0f, 5.0f, 6.0f, 1.0f,
        };
        put_unit(0x480, 1, 2, pt, 16);

        float sp[12] = {
            255.0f, 200.0f, 150.0f, 0.0f, 7.0f, 8.0f, 9.0f, 30.0f, 10.0f, 11.0f,
            12.0f, 1.0f,
        };
        put_unit(0x500, 2, 1, sp, 12);
    }
    link_units();
    put_header(0x100, 1, 0x400);

    g_unit_count = 0;
    {
        float amb[4] = {32.0f, 33.0f, 34.0f, 0.0f};
        put_unit(0x600, 3, 1, amb, 4);

        float pt[8] = {90.0f, 80.0f, 70.0f, 40.0f, 13.0f, 14.0f, 15.0f, 1.0f};
        put_unit(0x640, 1, 1, pt, 8);
    }
    link_units();
    put_header(0x200, 1, 0x600);

    g_unit_count = 0;
    {
        // 20 declared point lights, payload space for all of them. The first
        // light is the only one with meaningful content.
        float pt[8] = {55.0f, 44.0f, 33.0f, 22.0f, 1.0f, 1.0f, 1.0f, 1.0f};
        put_unit(0x1000, 1, 20, pt, 8);
    }
    link_units();
    put_header(0x300, 1, 0x1000);
}

static void reset_outputs(float *amb, SgLIGHT *il, SgLIGHT *pl, SgLIGHT *sl)
{
    memset(amb, 0xFF, sizeof(float) * 4);
    memset(il, 0xFF, sizeof(SgLIGHT) * 3);
    memset(pl, 0xFF, sizeof(SgLIGHT) * 16);
    memset(sl, 0xFF, sizeof(SgLIGHT) * 16);
}

int main()
{
    build_models();

    void *sgd_a = g_mem + 0x100;
    void *sgd_b = g_mem + 0x200;
    void *sgd_c = g_mem + 0x300;

    float ambient[4];
    SgLIGHT ilight[3];
    SgLIGHT plight[16];
    SgLIGHT slight[16];

    // 1. First call parses.
    reset_outputs(ambient, ilight, plight, slight);
    int before = parse_calls();
    SgReadLights(sgd_a, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() > before);
    CHECK(ambient[0] == 64.0f && ambient[1] == 65.0f);
    CHECK(ilight[0].num == 1);
    CHECK(plight[0].num == 2);
    CHECK(slight[0].num == 1);
    CHECK(plight[0].diffuse[0] == 200.0f);
    CHECK(plight[1].diffuse[0] == 210.0f);
    // Point positions go through the lwmtx (+10/+20/+30 translation).
    CHECK(plight[0].pos[0] == 11.0f);
    CHECK(plight[0].pos[1] == 22.0f);
    CHECK(plight[0].pos[2] == 33.0f);
    CHECK(slight[0].pos[0] == 17.0f);
    CHECK(plight[0].power == 1000.0f);

    // 2. Immediate second call hits: no parse, same outputs.
    reset_outputs(ambient, ilight, plight, slight);
    before = parse_calls();
    SgReadLights(sgd_a, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() == before);
    CHECK(ambient[0] == 64.0f);
    CHECK(plight[0].num == 2);
    CHECK(plight[0].pos[0] == 11.0f);
    CHECK(slight[0].num == 1);

    // 3. Caller mutation isolation: trashing the outputs must not corrupt
    //    the cache and the hit must restore them.
    plight[0].num = 0;
    plight[0].diffuse[0] = -999.0f;
    plight[1].pos[0] = -999.0f;
    ambient[0] = -999.0f;
    before = parse_calls();
    SgReadLights(sgd_a, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() == before);
    CHECK(plight[0].num == 2);
    CHECK(plight[0].diffuse[0] == 200.0f);
    CHECK(plight[1].pos[0] == 14.0f);
    CHECK(ambient[0] == 64.0f);

    // 4. In-place packet mutation invalidates through the content hash.
    {
        u_int *point_unit = (u_int *)(g_mem + 0x480);
        float *diffuse = (float *)&point_unit[4];
        diffuse[0] = 201.0f;
    }
    reset_outputs(ambient, ilight, plight, slight);
    before = parse_calls();
    SgReadLights(sgd_a, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() > before);
    CHECK(plight[0].diffuse[0] == 201.0f);

    // ... and hits again right after.
    before = parse_calls();
    SgReadLights(sgd_a, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() == before);

    // 5. lwmtx mutation invalidates; positions re-transform.
    g_coords[0].lwmtx[3][0] = 100.0f;
    before = parse_calls();
    SgReadLights(sgd_a, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() > before);
    CHECK(plight[0].pos[0] == 101.0f);
    g_coords[0].lwmtx[3][0] = 10.0f;
    before = parse_calls();
    SgReadLights(sgd_a, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    // Restoring the original lwmtx may legitimately hit the surviving first
    // entry — either way the outputs must be the correct original ones.
    CHECK(plight[0].pos[0] == 11.0f);
    (void)before;

    // 6. Two rooms alternate without thrashing.
    reset_outputs(ambient, ilight, plight, slight);
    before = parse_calls();
    SgReadLights(sgd_b, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() > before);
    CHECK(ambient[0] == 32.0f);
    CHECK(plight[0].num == 1);

    before = parse_calls();
    for (int i = 0; i < 4; i++)
    {
        SgReadLights(sgd_a, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
        SgReadLights(sgd_b, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    }
    CHECK(parse_calls() == before);
    CHECK(ambient[0] == 32.0f);

    // 7. Model C declares 20 point lights but the caller clamps to 16. The
    //    parse reads at most 16, so mutating payload past the clamp must not
    //    invalidate, while mutating inside it must.
    reset_outputs(ambient, ilight, plight, slight);
    before = parse_calls();
    SgReadLights(sgd_c, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() > before);
    CHECK(plight[0].num == 16);
    CHECK(plight[0].diffuse[0] == 55.0f);

    before = parse_calls();
    SgReadLights(sgd_c, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() == before);

    {
        // Light 17 diffuse: outside both the parse and the hashed region.
        u_int *point_unit = (u_int *)(g_mem + 0x1000);
        float *payload = (float *)&point_unit[4];
        payload[16 * 2 * 4] = 77.0f;
    }
    before = parse_calls();
    SgReadLights(sgd_c, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() == before);

    {
        // Light 5 diffuse: inside the clamped region.
        u_int *point_unit = (u_int *)(g_mem + 0x1000);
        float *payload = (float *)&point_unit[4];
        payload[4 * 2 * 4] = 56.0f;
    }
    before = parse_calls();
    SgReadLights(sgd_c, nullptr, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() > before);
    CHECK(plight[4].diffuse[0] == 56.0f);

    // 8. Explicit (sgd, light pack) pair: the pack is B's header, so the
    //    ambient comes from B, keyed independently of case 6's (B, NULL).
    reset_outputs(ambient, ilight, plight, slight);
    before = parse_calls();
    SgReadLights(sgd_a, g_mem + 0x200, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() > before);
    CHECK(ambient[0] == 32.0f);
    before = parse_calls();
    SgReadLights(sgd_a, g_mem + 0x200, ambient, ilight, 3, plight, 16, slight, 16);
    CHECK(parse_calls() == before);

    if (g_failures == 0)
    {
        printf("sgreadlights cache: all checks passed\n");
        return 0;
    }

    printf("sgreadlights cache: %d failure(s)\n", g_failures);
    return 1;
}
