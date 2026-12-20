// Generated includes come from test_vita_rigid.py. Only the packet preflight,
// host DMA, draw calls and GPU are simulated.
#include <cstdint>
#include <cstdlib>
#include "cache.inc"
#undef MIKUPAN_USE_GXM_BACKEND

#if defined(__ARM_NEON__) || defined(__ARM_NEON)
#include <arm_neon.h>
#define SG_SKIN_USE_NEON 1
#else
#define SG_SKIN_USE_NEON 0
#endif
#define SG_SKIN_PS2_RAM_BYTES (32u * 1024u * 1024u)
#define MIKUPAN_MESH_BUFFER_CAPACITY (64 * 1024)
static inline int MikuPan_GpuSkinMaxBones(void) { return 0; }
static inline int MikuPan_GpuSkinningEnabled(void) { return 0; }
static inline int MikuPan_IsShadowPassActive(void) { return 0; }
static inline int MikuPan_IsShadowReceiverPassActive(void) { return 0; }
static inline int MikuPan_IsMirrorReflectionPass(void) { return 0; }
#include "stage.inc"

using u_char = unsigned char;
using sceVu0FVECTOR = float[4];
using SGDPROCUNITHEADER = unsigned;
struct VUVN_PRIM { unsigned vnum, vtype; };
struct SGDVUVNDATA_PRESET { float avt2[1]; };
struct Node { unsigned *v, *mesh; };
struct Scratch { float uvs[65536], colors[1]; int indices[1]; };
static Scratch g_mesh_buffers_0x2, g_mesh_buffers_0x82;
alignas(64) static u_char ps2_virtual_ram[SG_SKIN_PS2_RAM_BYTES];
alignas(16) static unsigned packets[2][12 + 4096], dma[12];
static unsigned *vuvnprim, matches, attempts, tags, flushes, retries;
static bool mikupan_hidden_game_tick;
static void *MikuPan_GetHostPointer(int) { std::abort(); }
static void *getObjWrk() { return dma; }
static void copy_skinned_data(void *out, const float *a, const float *b)
{
    memcpy(out, a, 16);
    memcpy((u_char *)out + 16, b, 16);
}
#define MIKUPAN_PERF_SCOPE(...)
#define MikuPan_PerfRecordSkinPath(...)
#define MikuPan_PerfRecordSkinReject(...)
#define SkinReset()
#include "skin.inc"

static int CharacterVertexCount(const unsigned *v) { return v[2]; }
static void MikuPan_RenderMeshType0x2(unsigned *v, unsigned *, float *src)
{
    const int offset = retries ? CharacterVertexCount(packets[0]) : 0;
    assert(src == g_mesh_buffers_0x2.uvs + 2 * kCharacterRunLimit + 8 * offset);
    const int bytes = CharacterVertexCount(v) * 32;
    auto *single = insert(++retries);
    MikuPan_MeshCache_StreamVbo(single, 0, bytes, src);
    assert(TestBufferMatches(single->vbo[0], bytes, ps2_virtual_ram + 64 + 32 * offset));
}

#define AppendDmaTag(address, size) (++tags)
#define AppendDmaBuffer(size) ((void)0)
static constexpr int VUPROG_SG_PRESET2 = 2, DRAWTYPE2 = 32;
static void FlushModel(int)
{
    assert(!memcmp(dma, vuvnprim + 4, 32));
    assert(dma[8] == 0x14000004 && dma[9] == 0x17000000);
    assert(dma[10] == 0x11000000 && dma[11] == 0x17000000);
    ++flushes;
}
static void SetVUMeshData(unsigned *prim, int prepare_mesh, float *staged, bool *same = nullptr)
{
    if (same && *same) ++attempts;
    unsigned *read_p;
    switch (VUPROG_SG_PRESET2)
    {
#include "packet.inc"
    }
    if (same && *same) ++matches;
}
#define SetVUMeshDataPost(...) std::abort()
#define MikuPan_RenderMeshType0x82(...) std::abort()
#define StageCharacterStrips(...) std::abort()
#define MikuPan_PerfSetUploadContext(context) 0
#define MikuPan_BindVAO(vao) assert(vaos.count(vao))
#define MikuPan_PerfDrawCall()
#define MikuPan_TimedDrawElements(...)

static void submit(MikuPan_MeshCacheEntry *entry, int n)
{
    constexpr int limit = kCharacterRunLimit, count = 2, index_count = 0;
    constexpr bool post = false, fixed = false, miss = false;
    const bool draw = !mikupan_hidden_game_tick;
    Node nodes[] = {{packets[0], packets[0]}, {packets[1], packets[1]}};
    attempts = matches = tags = flushes = retries = 0;
#include "submit.inc"
    assert(tags == 2 && flushes == 2);
    if (!retries && draw)
    {
        assert(TestBufferMatches(entry->vbo[0], n * 32, ps2_virtual_ram + 64));
        assert(entry->stream_valid[0] && entry->stream_size[0] == n * 32);
        assert(entry->stream_hash[0] == meshcache_hash(ps2_virtual_ram + 64, n * 32));
    }
}

static void overwriteUvs()
{
    const int vertex_offset = 0, vertex_count = 32768;
    struct Pipeline { struct { struct { int stride = 8; } attributes[1]; } buffers[2]; };
    Pipeline info;
    Pipeline *pipeline = &info;
#include "overlap.inc"
    memset(g_mesh_buffers_0x2.uvs, 0xcc, sizeof(g_mesh_buffers_0x2.uvs));
}

static void verify(int n, int split)
{
    auto *e = insert(0);
    auto *source = ps2_virtual_ram + 64;
    for (int i = 0; i < 32 * n; ++i) source[i] = (u_char)(i * 13 + n);
    unsigned off = 64;
    for (int j = 0; j < 2; ++j)
    {
        auto *v = packets[j];
        v[2] = j ? n - split : split;
        for (unsigned i = 0; i < 2 * v[2]; ++i, off += 16) v[12 + i] = off;
    }
    unsigned zerosAndNan[] = {0x80000000u, 0x7fc01234u};
    memcpy(source + 32 * n - 8, zerosAndNan, 8);
    MikuPan_MeshCache_StreamVbo(e, 0, n * 32, source);
    const auto initial = writes;
    submit(e, n);
    submit(e, n);
    const bool fast = SG_SKIN_USE_NEON && split >= 32 && n - split >= 32;
    assert(matches == (fast ? 2u : 0u) && writes == initial);

    // Flip every byte of one position/normal pair, including both W lanes.
    for (int byte = 0; byte < 32; ++byte)
    {
        source[32 * n - 1 - byte] ^= 0x80;
        submit(e, n);
        assert(matches == unsigned(fast));
        submit(e, n);
        assert(!e->stream_change_streak[0]);
    }
    assert(writes == initial + 32);
    packets[1][12] |= 0x20000000u;
    submit(e, n);
    assert(matches == unsigned(fast));
    packets[1][12] &= ~0x20000000u;

    // Same name and old staged bytes, different valid hash in the cache.
    std::vector<u_char> other(source, source + n * 32);
    other[0] ^= 1;
    MikuPan_MeshCache_StreamVbo(e, 0, n * 32, other.data());
    submit(e, n);
    assert(!attempts);
    submit(e, n);
    overwriteUvs();
    submit(e, n);
    assert(!attempts);
    submit(e, n);
    assert(matches == (fast ? 2u : 0u));

    mikupan_hidden_game_tick = true;
    const auto before = writes;
    const auto hash = e->stream_hash[0];
    source[32 * n - 1] ^= 1;
    submit(e, n);
    assert(!attempts && writes == before && e->stream_hash[0] == hash);
    mikupan_hidden_game_tick = false;
    const auto inserts = MikuPan_MeshCache_GetInsertCount();
    failBuffer = e->vbo[0];
    submit(e, n);
    assert(retries == 2 && !find(0) && MikuPan_MeshCache_GetInsertCount() == inserts);
    failBuffer = 0;
    MikuPan_MeshCache_InvalidateSgd(owners);
    assert(vaos.empty() && buffers.empty());
}

static void overlap()
{
    // Every store becomes the next source. Comparing ahead would be unsafe.
    auto *base = ps2_virtual_ram + 128;
    unsigned refs[128];
    for (unsigned i = 0; i < 128; ++i) refs[i] = 112 + 16 * i;
    memset(base - 16, 0x37, 16);
    memset(base, 0xd7, 2048);
    bool same = true;
    SkinCopyLoop((sceVu0FVECTOR *)base, refs, 64, &same);
    assert(!same);
    for (int i = 0; i < 2048; ++i) assert(base[i] == 0x37);
    alignas(16) unsigned out[512] = {};
    memcpy(out + 384, refs, sizeof(refs));
    same = true;
    SkinCopyLoop((sceVu0FVECTOR *)out, out + 384, 64, &same);
    assert(!same && !memcmp(out, base, 2048));

    // Equal bytes must still use the ordered path on either kind of alias.
    same = true;
    SkinCopyLoop((sceVu0FVECTOR *)base, refs, 64, &same);
    assert(!same);
    for (auto &word : out) word = 112;
    memcpy(base - 16, out, 16);
    same = true;
    SkinCopyLoop((sceVu0FVECTOR *)out, out + 384, 64, &same);
    assert(!same);
}

static void wrap()
{
    auto *e = insert(0);
    e->stream_valid[0] = 1;
    const auto id = e->vbo[0];
    for (unsigned i = 0; i < 80; ++i)
    {
        const unsigned n = 64 + (i * 371) % 1985;
        e->vbo[0] = id + i;
        e->stream_size[0] = n * 32;
        bool same = false;
        auto *s = AcquireRigidStage(e, n, same);
        assert(s && !same && kRigidBegin + 8 * (s->start + n) <= MIKUPAN_MESH_BUFFER_CAPACITY);
        for (auto &old : g_rigid)
            if (old.vbo) assert(old.start + old.count <= s->start || s->start + n <= old.start);
        s->vbo = e->vbo[0];
        s->hash = e->stream_hash[0];
    }
    e->vbo[0] = id;
    MikuPan_MeshCache_InvalidateSgd(owners);
}

int main()
{
    MikuPan_MeshCache_Init();
    overlap();
    verify(64, 32);
    verify(71, 33);
    verify(65, 31);
    verify(2048, 2016);
    wrap();
    MikuPan_MeshCache_Shutdown();
    printf("Rigid staging, overlap, hidden ticks, DMA markers and retries passed (%s)\n",
           SG_SKIN_USE_NEON ? "NEON" : "scalar");
}
