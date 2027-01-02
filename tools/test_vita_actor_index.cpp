// test_vita_rigid.py extracts the live group, index and cache code.
// The packet headers, DMA, GPU and fallback single draws are simulated.
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstdio>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#else
// The host exercises the production gather and full source-pair comparison.
// Loads/stores use memcpy so misaligned PS2 addresses keep their exact bytes.
#include <algorithm>
#include <cstring>
using uint8x16_t = unsigned char __attribute__((vector_size(16)));
using uint32x4_t = unsigned __attribute__((vector_size(16)));
using uint32x2_t = unsigned __attribute__((vector_size(8)));
struct uint8x16x2_t { uint8x16_t val[2]; };
struct uint8x16x4_t { uint8x16_t val[4]; };
struct uint32x4x4_t { uint32x4_t val[4]; };
template<class T> static T load(const void *src) { T v; memcpy(&v, src, sizeof(v)); return v; }
template<class T> static void store(void *dst, T v) { memcpy(dst, &v, sizeof(v)); }
static auto vld1q_u32_x4(const unsigned *p) { return load<uint32x4x4_t>(p); }
static unsigned source_loads;
static auto vld1q_u8(const unsigned char *p) { ++source_loads; return load<uint8x16_t>(p); }
static auto vld1q_u8_x2(const unsigned char *p) { return load<uint8x16x2_t>(p); }
static auto vget_low_u32(uint32x4_t x) { return uint32x2_t{x[0],x[1]}; }
static auto vget_high_u32(uint32x4_t x) { return uint32x2_t{x[2],x[3]}; }
static auto vpmax_u32(uint32x2_t x, uint32x2_t y)
{
    return uint32x2_t{std::max(x[0],x[1]), std::max(y[0],y[1])};
}
static auto vreinterpretq_u32_u8(uint8x16_t x) { return load<uint32x4_t>(&x); }
#define vdupq_n_u32(x) (uint32x4_t{} + (unsigned)(x))
#define vdupq_n_u8(x) (uint8x16_t{} + (unsigned char)(x))
#define vget_lane_u32(x,i) ((x)[i])
#define veorq_u32(x,y) ((x) ^ (y))
#define veorq_u8(x,y) ((x) ^ (y))
#define vorrq_u8(x,y) ((x) | (y))
#define vorrq_u32(x,y) ((x) | (y))
#define vorr_u32(x,y) ((x) | (y))
#define vst1q_u8_x4 store
#define vst1q_u8_x2 store
#endif
static unsigned MikuPan_VitaFinderSkipMask;
constexpr unsigned MIKUPAN_SKIP_ACTOR_GRID = 1u << 19;
#define MIKUPAN_VITA_INDEX_ACTORS 1
#define MIKUPAN_MESH_BUFFER_CAPACITY (64 * 1024)
#include "cache.inc"

struct SGDPROCUNITHEADER { int pNext, pad, n, flags; };
struct VUVN_PRIM { int vnum; };
struct SGDVUVNDATA_PRESET { float avt2[1]; };
struct SGDVUMESHPOINTNUM { unsigned uiPointNum; };
struct SGDVUMESHSTREGSET { unsigned auiVifCode[3]; };
struct SGDVUMESHSTDATA { unsigned vif, astData[40][2]; };
struct RoomNode { SGDPROCUNITHEADER *v, *mesh; };
struct Scratch { int indices[65536]; float uvs[65536], colors[1]; };
static Scratch g_mesh_buffers_0x2, g_mesh_buffers_0x82;
static constexpr int MIKUPAN_VITA_SECT_SV_COPY = 1;
static constexpr int VNBufferAddress = 0x420000, OBJ_WRK_ADDRESS = 0x42fa00, PBUF_ADDRESS = 0x720000;
alignas(16) static unsigned char ps2_virtual_ram[8 * 1024 * 1024];
static auto *vertex_buffer = ps2_virtual_ram + VNBufferAddress;
static auto *normal_buffer = vertex_buffer + 32000;
static unsigned char *objworkdbuf[2] = {ps2_virtual_ram + OBJ_WRK_ADDRESS, ps2_virtual_ram + 0x5a7d00};
static int vnbuf_size = 2000, model_buffer_size = 0x17830;
#define GET_NUM_MESH(mesh) 1
#include "strips.inc"
static inline int MikuPan_GpuSkinMaxBones(void) { return 0; }
static inline int MikuPan_GpuSkinningEnabled(void) { return 0; }
static inline int MikuPan_IsShadowPassActive(void) { return 0; }
static inline int MikuPan_IsShadowReceiverPassActive(void) { return 0; }
static inline int MikuPan_IsMirrorReflectionPass(void) { return 0; }
static void *sgd_top_addr = owners;
static int disp_frame_counter;
static unsigned generation;
static unsigned MikuPan_SgGetVnSkinGeneration(void *) { return generation; }
static void MikuPan_SgEnsureVnMaterialized() {}
#include "pose.inc"
#include "stage.inc"

static RoomNode nodes[2];
static unsigned *vuvnprim, packets, retries, expectedUV[2][40][2];
static const unsigned char *source(const SGDPROCUNITHEADER *v, int word)
{
    return ps2_virtual_ram + ((const unsigned *)v)[12 + word];
}
static void SetVUMeshDataPost(unsigned *, int, float *dst, bool grouped)
{
    ++packets;
    if (grouped || !dst) return;
    auto *v = (SGDPROCUNITHEADER *)vuvnprim;
    for (int i = 0; i < v->n * 2; ++i) memcpy(dst + 4 * i, source(v, i), 16);
}
static void MikuPan_RenderMeshType0x2(SGDPROCUNITHEADER *v, SGDPROCUNITHEADER *, float *src)
{
    for (int i = 0; i < v->n * 2; ++i) assert(!memcmp(src + 4 * i, source(v, i), 16));
    assert(insert(++retries));
}
#define SetVUMeshData(...) std::abort()
#define MikuPan_RenderMeshType0x82(...) std::abort()
#define MikuPan_PerfSetUploadContext(context) 0
#define MikuPan_BindVAO(vao) assert(vaos.count(vao))
#define MikuPan_PerfDrawCall()
#define MikuPan_TimedDrawElements(...)

static void submit(MikuPan_MeshCacheEntry *entry, bool miss, bool draw)
{
    constexpr int limit = kCharacterRunLimit, count = 2, n = 68;
    constexpr bool post = true, fixed = false, all_weighted_copy = true;
    int index_count = 0;
    assert(CharacterStrips(nodes, count, index_count));
    packets = retries = 0;
#include "submit.inc"
    assert(packets == 2);
    if (retries || !draw) return;
    const auto &v = buffers.at(entry->vbo[0]), &uv = buffers.at(entry->vbo[1]);
    const auto &ib = buffers.at(entry->ibo);
    int index = 0;
    for (int j = 0; j < count; ++j)
        for (int k = 2; k < nodes[j].v->n; ++k)
            for (int i : {k - 2 + (k & 1), k - 1 - (k & 1), k})
            {
                unsigned id;
                assert((index + 1) * 4u <= ib.size());
                memcpy(&id, ib.data() + index++ * 4, 4);
                assert(id < v.size() / 32 && id < uv.size() / 8);
                assert(!memcmp(v.data() + id * 32, source(nodes[j].v, i * 2), 16));
                assert(!memcmp(v.data() + id * 32 + 16, source(nodes[j].v, i * 2 + 1), 16));
                assert(!memcmp(uv.data() + id * 8, expectedUV[j][i], 8));
            }
    assert(index == index_count && index_count == entry->index_count);
}

static SGDVUMESHSTDATA *strip(SGDPROCUNITHEADER *mesh)
{
    auto *info = (SGDVUMESHPOINTNUM *)(mesh + 4);
    return (SGDVUMESHSTDATA *)((SGDVUMESHSTREGSET *)(info + 1) + 1);
}
static void verify(int failure)
{
    for (int j = 0; j < 2; ++j)
    {
        auto *v = (SGDPROCUNITHEADER *)(ps2_virtual_ram + PBUF_ADDRESS + j * 1024);
        auto *m = v + 32;
        nodes[j] = {v, m};
        v->pNext = m->pNext = 512;
        v->n = 33 + 2 * j;
        ((SGDVUMESHPOINTNUM *)(m + 4))->uiPointNum = v->n;
        auto *st = strip(m);
        for (int i = 0; i < v->n; ++i)
        {
            const unsigned slot = unsigned(i % 7);
            ((unsigned *)v)[12 + i * 2] = VNBufferAddress + 16 * slot;
            ((unsigned *)v)[13 + i * 2] = VNBufferAddress + 32000 + 16 * slot;
            memset(vertex_buffer + 16 * slot, i, 16);
            memset(normal_buffer + 16 * slot, i + 1, 16);
            st->astData[i][0] = i == 7 ? 0x80000000u : slot;
            st->astData[i][1] = i == 11 ? 1u : 0x7fc00000u + slot;
        }
        memcpy(expectedUV[j], st->astData, v->n * 8);
        MikuPan_FixUV((float *)expectedUV[j], v->n);
    }

    ++disp_frame_counter;
    generation = 33;
    auto *e = insert(0, 0, Room, MIKUPAN_CHARACTER_PAIR);
    const auto initial = MikuPan_MeshCache_GetInsertCount();
    if (failure < 0)
    {
        if (failure == -2) ((unsigned *)nodes[0].v)[12] = 64; // outside the weighted lists
        submit(e, true, true);
        assert(bool(e->actor) == (failure == -1));
        MikuPan_MeshCache_InvalidateSgd(owners);
    }
    else if (failure >= 1 && failure <= 3)
    {
        failBuffer = failure == 3 ? e->ibo : e->vbo[failure - 1];
        submit(e, true, true);
    }
    else
    {
        submit(e, true, false);
        assert(e->actor && e->actor->count == 9 && !e->actor->resident);
        if (failure == 4) failBuffer = e->vbo[0];
        submit(e, false, true);
        if (failure != 4)
        {
            const auto stable = writes;
            submit(e, false, true);
            assert(writes == stable);
            ++generation;
            normal_buffer[16 * 6 + 15] ^= 0x80; // last normal W only
            if (failure == 7) failBuffer = e->vbo[0];
#if !defined(__ARM_NEON) && !defined(__ARM_NEON__)
            source_loads = 0;
#endif
            submit(e, false, true);
            if (failure == 7) {
                assert(retries == 2 && !g_indexed_actor_bytes);
                failBuffer = 0;
                MikuPan_MeshCache_InvalidateSgd(owners);
                assert(buffers.empty() && vaos.empty());
                return;
            }
#if !defined(__ARM_NEON) && !defined(__ARM_NEON__)
            assert(source_loads == (MikuPan_VitaFinderSkipMask ? 36u : 18u));
#endif
            assert(writes == stable + 1);
            // Change only the second vertex of the next dirty pair. submit()
            // compares the entire uploaded pose with the source strips.
            ++generation;
            vertex_buffer[16 * 3 + 15] ^= 0x40;
            submit(e, false, true);
            assert(writes == stable + 2);
            // Split one old pair on a new pose generation. The cached UVs must survive a later RAM edit.
            ++generation;
            ((unsigned *)nodes[1].v)[12 + 34 * 2] += 16;
            strip(nodes[0].mesh)->astData[7][0] ^= 0x100u;
            if (failure == 5) failBuffer = e->vbo[1];
            if (failure == 6) failBuffer = e->ibo;
            submit(e, false, true);
            if (!failure) assert(!e->actor && buffers.at(e->vbo[0]).size() == 68 * 32);
        }
    }
    assert(retries == (failure > 0 ? 2u : 0u));
    assert(!g_indexed_actor_bytes && MikuPan_MeshCache_GetInsertCount() == initial + 2);
    failBuffer = 0;
    MikuPan_MeshCache_InvalidateSgd(owners);
    assert(buffers.empty() && vaos.empty());
}
int main()
{
    MikuPan_MeshCache_Init();
    for (unsigned mask : {0u, MIKUPAN_SKIP_ACTOR_GRID}) {
        MikuPan_VitaFinderSkipMask = mask;
        for (int failure = -2; failure <= 7; ++failure) verify(failure);
    }
    MikuPan_MeshCache_Shutdown();
    puts("Indexed actors, UV seams, winding, pose changes, expansion and retries passed");
}
