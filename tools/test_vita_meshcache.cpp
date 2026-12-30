// Built by test_vita_heap.sh. Exercise the real cache with a byte-addressable
// GPU stub so a test can force an allocation failure on any individual slot.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#define __vita__ 1
#define MIKUPAN_VITA_MESH_REFRESH 1
#define MIKUPAN_MIKUPAN_BASICTYPES_H
#define MIKUPAN_MIKUPAN_PIPELINE_H
#define MIKUPAN_PROFILER_H
#define MIKUPAN_GPU_H
using u_int = unsigned int;
enum MikuPan_GPUBufferKind { MIKUPAN_GPU_BUFFER_VERTEX, MIKUPAN_GPU_BUFFER_INDEX };
enum MikuPan_PipelineType
{
    Room, Sprite, POSITION3_NORMAL3_UV2, POSITION3_NORMAL3_UV2_SOA, MAX_NUMBER_OF_PIPELINES
};
struct MikuPan_PipelineInfo { unsigned num_buffers; };
static MikuPan_PipelineInfo *MikuPan_GetPipelineInfo(MikuPan_PipelineType type)
{
    static MikuPan_PipelineInfo layouts[] = {{2}, {1}, {3}, {4}};
    return layouts + type;
}
struct MikuPan_VitaSectionTimer { explicit MikuPan_VitaSectionTimer(int) {} };
constexpr int MIKUPAN_VITA_SECT_SV_VBO = 0, MIKUPAN_PERF_UPLOAD_MESH0X2_CPU_STREAM = 1;
static int MikuPan_PerfGetUploadContext() { return 0; }
static void MikuPan_PerfRecordMesh0x2StreamSkip(long long) {}
static void MikuPan_ResetGLBindCache() {}

static std::map<unsigned, std::vector<unsigned char>> buffers;
static std::set<unsigned> vaos;
static unsigned nextId, bound, writes, failBuffer;
static bool failVao;
static int createBudget = -1;
static unsigned MikuPan_GPUGetFreeBufferSlotCount() { return 8191 - buffers.size(); }
static unsigned MikuPan_GPUCreateBuffer(unsigned, MikuPan_GPUBufferKind)
{
    if (!createBudget) return 0;
    if (createBudget > 0) --createBudget;
    buffers[++nextId] = {};
    return nextId;
}
static void MikuPan_GPUReleaseBuffer(unsigned id) { assert(buffers.erase(id) == 1); }
static int registeredType;
static unsigned registeredStreams;
static unsigned MikuPan_GPURegisterVertexArray(int type, unsigned n, const unsigned *, unsigned)
{
    if (failVao) return 0;
    registeredType = type;
    registeredStreams = n;
    vaos.insert(++nextId);
    return nextId;
}
static void MikuPan_GPUReleaseVertexArray(unsigned id) { assert(vaos.erase(id) == 1); }
static void MikuPan_GPUBindVertexArray(unsigned vao) { bound = vao; }
static int TestBufferMatches(unsigned id, unsigned n, const void *data)
{
    const auto &bytes = buffers.at(id);
    return n == bytes.size() && std::memcmp(data, bytes.data(), n) == 0;
}
static int MikuPan_GPUUploadMeshBuffer(unsigned id, unsigned n, const void *data, unsigned vao)
{
    assert(vaos.count(vao));
    if (id == failBuffer) return 0;
    const auto *src = static_cast<const unsigned char *>(data);
    buffers.at(id).assign(src, src + n);
    ++writes;
    return 1;
}

#include "mikupan/rendering/mikupan_meshcache.cpp"

static int keys[4], owners[2];
static auto *insert(int k, int owner = 0, int layout = Room, int pass = 0)
{
    return MikuPan_MeshCache_Insert(keys + k, owners + owner, layout, pass);
}
static auto *find(int k, int pass = 0, int owner = 0, int layout = Room)
{
    return MikuPan_MeshCache_Lookup(keys + k, owners + owner, layout, pass);
}
static void draw(MikuPan_MeshCacheEntry *e, int color)
{
    int data = 3;
    MikuPan_MeshCache_StreamVbo(e, 0, sizeof(color), &color);
    MikuPan_MeshCache_UploadVbo(e, 1, sizeof(data), &data);
    MikuPan_MeshCache_UploadIbo(e, sizeof(data), &data);
}

static void checkAnimatedStream()
{
    auto *e = insert(0);
    unsigned char data[4097] = {};
    auto send = [&](unsigned size) {
        MikuPan_MeshCache_StreamVbo(e, 0, size, data + 1);
        assert(e->vao && TestBufferMatches(e->vbo[0], size, data + 1));
    };

    // Include unaligned sources, a moving first vertex and a static prefix
    // with changes elsewhere. Both streams must still publish every write.
    unsigned before = writes;
    for (int i = 0; i < 400; ++i)
    {
        data[1] = (unsigned char)i;
        send(4096);
        if (i > MIKUPAN_MESHCACHE_HOT_STREAK)
            assert(!e->stream_valid[0]);
    }
    for (int i = 0; i < 400; ++i)
    {
        data[4096] = (unsigned char)(i + 1);
        send(4096);
    }
    assert(writes == before + 800);
    for (int i = 0; i < 16; ++i) send(4096);
    assert(e->stream_valid[0] && !e->stream_change_streak[0]);
    before = writes;
    send(4096);
    assert(writes == before);

    // Changing sizes through the sample threshold must not reuse a prefix
    // as a full hash or read beyond the end of a short stream.
    for (unsigned i = 0; i < 256; ++i)
    {
        const unsigned n = 1 + i % 17;
        std::vector<unsigned char> bytes(n, (unsigned char)i);
        MikuPan_MeshCache_StreamVbo(e, 0, n, bytes.data());
        assert(e->vao && buffers.at(e->vbo[0]) == bytes);
    }
    MikuPan_MeshCache_InvalidateSgd(owners);
    assert(vaos.empty() && buffers.empty());
}

// A black/white change may be followed by several per-model refreshes.
// Unlit and animated entries must keep their stream history and their
// existing retirement deadline. Only the first draw counts for loading.
static void checkPalette()
{
    auto *unlit = insert(0);
    auto *untouched = insert(1);
    auto *preset = insert(2);
    auto *shadow = insert(2, 0, Room, MIKUPAN_MESHCACHE_KIND_RECEIVER);
    auto *incomplete = insert(3);
    assert(unlit && untouched && preset && shadow && incomplete);
    for (auto *e : {unlit, untouched, preset, shadow})
    {
        draw(e, 27);
        e->index_count = 3;
    }
    for (auto *e : {preset, shadow})
    {
        e->preset_vertices = keys + 1;
        e->preset_color_bytes = 12;
        e->preset_count = 1;
        e->preset_type = 0x32;
        e->preset_strips = 1;
    }
    unlit->stream_change_streak[0] = 4;
    unlit->stream_unhashed[0] = 2;
    const auto start = MikuPan_MeshCache_GetInsertCount();
    const auto before = writes;
    MikuPan_MeshCache_RefreshPalette();
    MikuPan_MeshCache_RefreshLighting(owners);
    MikuPan_MeshCache_CollectRefresh(0);
    assert(!find(3) && !find(2) && !find(2, MIKUPAN_MESHCACHE_KIND_RECEIVER));
    auto age = unlit->last_used;
    assert(!find(0, 0, 1) && !find(0, 0, 0, Sprite));
    assert(unlit->last_used == age && unlit->rebuild);
    assert(MikuPan_MeshCache_GetInsertCount() == start);
    assert(find(0) == unlit && find(0) == unlit && writes == before);
    assert(unlit->stream_change_streak[0] == 4 && unlit->stream_unhashed[0] == 2);
    assert(MikuPan_MeshCache_GetInsertCount() == start + 1);
    for (auto *e : {preset, shadow})
    {
        const unsigned char colors[12] = {19};
        auto *p = MikuPan_MeshCache_FindRunForRelight(keys + 2, owners, Room, keys + 1,
                                                       1, 0x32, 1, e->kind);
        assert(e == p && MikuPan_MeshCache_RelightPreset(e, 1, sizeof(colors), colors));
    }
    assert(writes == before + 2 && MikuPan_MeshCache_GetInsertCount() == start + 3);
    MikuPan_MeshCache_RefreshPalette();
    MikuPan_MeshCache_CollectRefresh(0);
    assert(!find(1) && !find(3) && vaos.size() == 3);
    assert(find(0) == unlit);
    MikuPan_MeshCache_RefreshPalette();
    MikuPan_MeshCache_InvalidateSgd(owners);
    assert(!find(0) && !find(2) && vaos.empty() && buffers.empty());

    auto *other = insert(0, 1);
    draw(other, 28);
    other->index_count = 3;
    MikuPan_MeshCache_RefreshLighting(owners + 1);
    MikuPan_MeshCache_RefreshPalette();
    assert(!find(0, 0, 1)); // Never cancel an earlier full rebuild.
    MikuPan_MeshCache_CollectRefresh(1);
    assert(vaos.empty() && buffers.empty());
    auto *last = insert(0);
    draw(last, 29);
    last->index_count = 3;
    MikuPan_MeshCache_RefreshPalette();
    const auto count = MikuPan_MeshCache_GetInsertCount();
    assert(!find(0, 0, 1));
    failVao = true;
    assert(!insert(0, 1) && MikuPan_MeshCache_GetInsertCount() == count);
    failVao = false;
    last = insert(0, 1);
    draw(last, 29);
    last->index_count = 3;
    MikuPan_MeshCache_RefreshLighting(owners + 1);
    assert(!find(0, 0, 1));
    assert(MikuPan_MeshCache_GetInsertCount() == count + 1);
    MikuPan_MeshCache_CollectRefresh(1);
    assert(!find(0) && vaos.empty() && buffers.empty());
    std::puts("Palette refresh, load counts, stream reuse, shadow colours and expiry passed");
}

static void checkPreset()
{
    auto *entry = insert(2);
    auto *shadow = insert(2, 0, Room, MIKUPAN_MESHCACHE_KIND_CASTER);
    entry->preset_vertices = keys + 1;
    entry->preset_count = 22;
    entry->preset_type = 0x12;
    entry->preset_strips = 2;
    const unsigned char colors[12] = {5, 6, 8};
    entry->preset_color_bytes = sizeof(colors);
    auto relight = [&](int owner, int pipeline, int vertices, int count, int mesh, int strips) {
        return MikuPan_MeshCache_FindRunForRelight(keys + 2, owners + owner, pipeline,
            keys + vertices, count, mesh, strips, MIKUPAN_MESHCACHE_KIND_MAIN);
    };
    const unsigned inserts = MikuPan_MeshCache_GetInsertCount();
    assert(!relight(0, Room, 1, 22, 0x12, 2));
    MikuPan_MeshCache_MarkPreset(keys + 2);
    assert(!find(2) && find(2, 1) == shadow);
    assert(!relight(1, Room, 1, 22, 0x12, 2));
    assert(!relight(0, Sprite, 1, 22, 0x12, 2));
    assert(!relight(0, Room, 0, 22, 0x12, 2));
    assert(!relight(0, Room, 1, 17, 0x12, 2));
    assert(!relight(0, Room, 1, 22, 0x10, 2));
    assert(!relight(0, Room, 1, 22, 0x12, 1));
    assert(relight(0, Room, 1, 22, 0x12, 2) == entry);
    assert(!MikuPan_MeshCache_RelightPreset(entry, 1, sizeof(colors) - 1, colors));
    assert(!find(2) && MikuPan_MeshCache_GetInsertCount() == inserts);
    assert(MikuPan_MeshCache_RelightPreset(entry, 1, sizeof(colors), colors));
    assert(buffers.at(entry->vbo[1]) == std::vector<unsigned char>(colors, colors + sizeof(colors)));
    assert(!MikuPan_MeshCache_RelightPreset(entry, 1, sizeof(colors), colors));
    assert(find(2) == entry && MikuPan_MeshCache_GetInsertCount() == inserts + 1);
    MikuPan_MeshCache_CollectRefresh(1);
    assert(find(2) == entry);
    MikuPan_MeshCache_RefreshLighting(nullptr);
    MikuPan_MeshCache_InvalidateSgd(owners);
    assert(!relight(0, Room, 1, 22, 0x12, 2));
    assert(!find(2) && !find(2, 1) && buffers.empty() && vaos.empty());
}

static void checkJoinedPresets(int pair)
{
    const unsigned char color[12] = {5, 6, 8};
    for (int n = 2; n <= MIKUPAN_ROOM_RUN_MAX; ++n)
    {
        const int kind = pair + n - 2;
        auto dirty = [&](int k = 0) {
            return MikuPan_MeshCache_FindRunForRelight(keys, owners, Room,
                       keys+1, 13, 0x12, 1, k ? k : kind);
        };
        auto *single = insert(0);
        auto *shadow = insert(0, 0, Room, MIKUPAN_MESHCACHE_KIND_RECEIVER);
        single->preset_vertices = keys + 1;
        single->preset_color_bytes = sizeof(color);
        auto base = MikuPan_MeshCache_GetInsertCount();
        for (int bad = 0; bad < 3; ++bad)
        {
            auto *a = insert(0, 0, Room, kind);
            assert(a && a->num_vbos == 2);
            failBuffer = bad == 2 ? a->ibo : a->vbo[bad];
            draw(a, 0);
            failBuffer = 0;
            assert(!find(0, kind));
            MikuPan_MeshCache_DiscardFailedRun(a);
            assert(vaos.size() == 2 && buffers.size() == 6);
            assert(find(0) == single && find(0, 2) == shadow);
            assert(MikuPan_MeshCache_GetInsertCount() == base);
        }
        auto *run = insert(0, 0, Room, kind);
        assert(run && MikuPan_MeshCache_GetInsertCount() == base);
        draw(run, 0);
        run->preset_vertices = keys + 1;
        run->preset_color_bytes = sizeof(color);
        run->preset_count = 13;
        run->preset_type = 0x12;
        run->preset_strips = 1;
        assert(find(0, kind) == run);
        assert(MikuPan_MeshCache_GetInsertCount() == base + n);
        MikuPan_MeshCache_MarkPreset(keys + 2);
        assert(find(0, kind) == run);
        MikuPan_MeshCache_MarkPreset(keys);
        assert(!find(0) && !find(0, kind) && find(0, 2) == shadow);
        assert(!dirty(kind + 1) && dirty() == run);
        auto before = writes;
        assert(MikuPan_MeshCache_RelightPreset(run, 1, sizeof(color), color));
        assert(writes == before + 1 && find(0, kind) == run);
        assert(MikuPan_MeshCache_GetInsertCount() == base + 2 * n);
        MikuPan_MeshCache_RefreshLighting(owners);
        assert(!find(0, kind) && dirty() == run);
        failBuffer = run->vbo[1];
        assert(!MikuPan_MeshCache_RelightPreset(run, 1, sizeof(color), color));
        failBuffer = 0;
        assert(!find(0, kind) && !dirty());
        MikuPan_MeshCache_DiscardFailedRun(run);
        assert(vaos.size() == 2 && buffers.size() == 6);
        assert(MikuPan_MeshCache_GetInsertCount() == base + 2 * n);
        auto *retry = insert(0, 0, Room, kind);
        draw(retry, 0);
        assert(find(0, kind) == retry);
        assert(MikuPan_MeshCache_GetInsertCount() == base + 3 * n);
        MikuPan_MeshCache_InvalidateSgd(owners);
        assert(!find(0, kind) && !find(0));
        assert(vaos.empty() && buffers.empty());
    }
    std::puts("Joined presets, allocation failures, deferred inserts, relighting, retry and owners passed");
}


static void checkCharacterRuns()
{
    for (int n = 2; n <= MIKUPAN_CHARACTER_RUN_MAX; ++n)
    {
        const int kind = MIKUPAN_CHARACTER_PAIR + n - 2;
        MikuPan_MeshCache_ResetInsertCounter();
        for (int slot = 0; slot < 3; ++slot)
        {
            createBudget = slot; // fail the requested slot and its retry
            assert(!insert(0, 0, Room, kind));
            createBudget = -1;
            assert(buffers.empty() && vaos.empty());
            assert(!g_cache_entries && !g_cache_buffers && !g_cache_bytes);
        }
        failVao = true;
        assert(!insert(0, 0, Room, kind));
        failVao = false;
        assert(buffers.empty() && vaos.empty() && !MikuPan_MeshCache_GetInsertCount());

        // These use the same head, but cannot be discarded with a failed run.
        auto *single = insert(0);
        auto *caster = insert(0, 0, Room, MIKUPAN_MESHCACHE_KIND_CASTER);
        const auto bytes = g_cache_bytes;
        for (int slot = 0; slot < 3; ++slot)
        {
            auto *entry = insert(0, 0, Room, kind);
            assert(entry && entry->vao);
            failBuffer = slot == 2 ? entry->ibo : entry->vbo[slot];
            draw(entry, 17);
            failBuffer = 0;
            assert(!entry->vao && !find(0, kind));
            MikuPan_MeshCache_DiscardFailedRun(entry);
            assert(find(0) == single && find(0, MIKUPAN_MESHCACHE_KIND_CASTER) == caster);
            assert(vaos.size() == 2 && buffers.size() == 6);
            assert(g_cache_entries == 2 && g_cache_buffers == 6 && g_cache_bytes == bytes);
            assert(MikuPan_MeshCache_GetInsertCount() == 2);
        }
        MikuPan_MeshCache_InvalidateSgd(owners);

        // A hidden load reserves the pose. Only the UVs and index data exist.
        MikuPan_MeshCache_ResetInsertCounter();
        auto *run = insert(0, 0, Room, kind);
        const int uv = 13, index = 7;
        MikuPan_MeshCache_ReserveStreamVbo(run, 0, 8192);
        MikuPan_MeshCache_UploadVbo(run, 1, sizeof(uv), &uv);
        assert(!MikuPan_MeshCache_GetInsertCount());
        MikuPan_MeshCache_UploadIbo(run, sizeof(index), &index);
        run->index_count = 3;
        assert(run->buf_bytes[0] == 8192 && buffers.at(run->vbo[0]).empty());
        assert(!run->stream_valid[0] && MikuPan_MeshCache_GetInsertCount() == (unsigned)n);
        const int pose = 37;
        MikuPan_MeshCache_StreamVbo(run, 0, sizeof(pose), &pose);
        assert(TestBufferMatches(run->vbo[0], sizeof(pose), &pose));
        const auto before = writes;
        MikuPan_MeshCache_RefreshPalette();
        MikuPan_MeshCache_RefreshLighting(owners);
        assert(!find(0, kind, 1) && !find(0, kind, 0, Sprite));
        assert(MikuPan_MeshCache_GetInsertCount() == (unsigned)n);
        assert(find(0, kind) == run && find(0, kind) == run);
        MikuPan_MeshCache_StreamVbo(run, 0, sizeof(pose), &pose);
        assert(writes == before && MikuPan_MeshCache_GetInsertCount() == 2u * n);

        // Reusing the same packet address for a new SGD must retire every stream.
        const auto oldVao = run->vao;
        auto *other = insert(0, 1, Room, kind);
        assert(other && other->vao != oldVao && !vaos.count(oldVao));
        assert(!other->stream_valid[0] && !other->index_count && !find(0, kind));
        draw(other, 38);
        assert(MikuPan_MeshCache_GetInsertCount() == 3u * n);
        MikuPan_MeshCache_InvalidateSgd(owners);
        assert(find(0, kind, 1) == other);
        failBuffer = other->vbo[0];
        const int nextPose = 39;
        MikuPan_MeshCache_StreamVbo(other, 0, sizeof(nextPose), &nextPose);
        failBuffer = 0;
        assert(!find(0, kind, 1));
        MikuPan_MeshCache_DiscardFailedRun(other);
        assert(!g_cache_entries && !g_cache_buffers && !g_cache_bytes);
        assert(vaos.empty() && buffers.empty());
    }
    std::puts("Character runs 2..16, allocation, rollback, hidden poses, palette and owner changes passed");
}


#ifdef MIKUPAN_VITA_PACKED_PRESETS
static void checkPackedPresets()
{
    const unsigned indices[] = {0, 1, 2};
    const int kind = MIKUPAN_MESHCACHE_KIND_MAIN;
    assert(!MikuPan_MeshCache_InsertPackedPreset(keys, owners, Sprite, kind));
    unsigned geometry[24] = {23, 24};
    unsigned colors[9] = {7, 8};
    for (auto pipe : {POSITION3_NORMAL3_UV2, POSITION3_NORMAL3_UV2_SOA})
    {
        for (int fault : {-1, 0, 1, 2})
        {
            MikuPan_MeshCache_ResetInsertCounter();
            auto *e = MikuPan_MeshCache_InsertPackedPreset(keys, owners, pipe, kind);
            assert(e && e->num_vbos == 2 && e->pipeline_type == pipe);
            assert(registeredType == MIKUPAN_PACKED_PRESET_VAO && registeredStreams == 2);
            assert(find(0, kind, 0, pipe) == e && !find(0, kind, 1, pipe));
            const unsigned packed_vao = e->vao;
            if (fault >= 0) failBuffer = fault == 2 ? e->ibo : e->vbo[fault];
            MikuPan_MeshCache_UploadVbo(e, 0, sizeof(geometry), geometry);
            MikuPan_MeshCache_UploadVbo(e, 1, sizeof(colors), colors);
            MikuPan_MeshCache_UploadIbo(e, sizeof(indices), indices);
            if (fault >= 0)
            {
                failBuffer = 0;
                assert(!e->vao && !find(0, kind, 0, pipe));
                MikuPan_MeshCache_DiscardFailedNewPreset(e);
                assert(!MikuPan_MeshCache_GetInsertCount() && buffers.empty() && vaos.empty());
                e = insert(0, 0, pipe, kind);
                assert(e && e->vao != packed_vao && registeredType == pipe);
                assert(e->num_vbos == (pipe == POSITION3_NORMAL3_UV2 ? 3 : 4));
                for (int i = 0; i < e->num_vbos - 1; ++i)
                    MikuPan_MeshCache_UploadVbo(e, i, sizeof(geometry), geometry);
                MikuPan_MeshCache_UploadVbo(e, e->num_vbos - 1, sizeof(colors), colors);
                MikuPan_MeshCache_UploadIbo(e, sizeof(indices), indices);
            }
            assert(MikuPan_MeshCache_GetInsertCount() == 1);
            e->preset_vertices = keys + 1;
            e->preset_count = 3;
            e->preset_type = pipe == POSITION3_NORMAL3_UV2 ? 0x12 : 0x32;
            e->preset_strips = 1;
            e->preset_color_bytes = sizeof(colors);
            MikuPan_MeshCache_MarkPreset(keys);
            ++colors[0];
            assert(MikuPan_MeshCache_RelightPreset(e, e->num_vbos - 1, sizeof(colors), colors));
            assert(TestBufferMatches(e->vbo[0], sizeof(geometry), geometry));
            assert(TestBufferMatches(e->vbo[e->num_vbos - 1], sizeof(colors), colors));
            assert(TestBufferMatches(e->ibo, sizeof(indices), indices));
            assert(find(0, kind, 0, pipe) == e && MikuPan_MeshCache_GetInsertCount() == 2);
            MikuPan_MeshCache_InvalidateSgd(owners);
            assert(!g_cache_entries && !g_cache_buffers && !g_cache_bytes);
            assert(buffers.empty() && vaos.empty());
        }
    }
    std::puts("Packed presets, three upload failures, planar and interleaved retries passed");
}
#endif

#ifdef TEST_PRESET_FAST_CACHE
static void *sgd_top_addr = owners;
static bool MikuPan_IsNormalsRendering() { return false; }
static bool MikuPan_IsWireframeRendering() { return false; }
#include "fast.inc"

static void checkPresetAssociativity()
{
    MikuPan_MeshCache_Flush();
    // Three distinct aligned packets with the very same old direct-map key.
    alignas(16) static unsigned char packets[65536];
    void *p[3] = {packets};
    int used = 1;
    const auto bucket = MikuPan_PresetFastCacheIndex(p[0], 0);
    for (unsigned i = 16; i < sizeof(packets) && used < 3; i += 16)
        if (MikuPan_PresetFastCacheIndex(packets + i, 0) == bucket)
            p[used++] = packets + i;
    assert(used == 3);
    MikuPan_MeshCacheEntry *entries[3];
    for (int i = 0; i < 3; ++i)
    {
        entries[i] = MikuPan_MeshCache_Insert(p[i], owners, Room, 0);
        assert(entries[i]);
        draw(entries[i], i);
    }
    auto put = [&](int i, bool crossed = false) {
        MikuPan_PresetFastCacheStore(p[i], 0, entries[i], keys + i, i + 1, crossed);
    };
    auto hit = [&](int i) {
        auto *slot = MikuPan_PresetFastCacheHit(p[i], 0);
        if (slot) assert(slot->entry == entries[i] && slot->texture_slot == keys + i &&
                         slot->skip_count == i + 1);
        return slot != nullptr;
    };
    put(0); put(1);
    for (int i = 0; i < 280; ++i) assert(hit(i & 1));
    put(2, true);
    assert(!hit(2) && hit(1) && hit(0));
    put(2);
    assert(!hit(1) && hit(0) && hit(2));
    assert(!MikuPan_PresetFastCacheHit(p[2], MIKUPAN_MESHCACHE_KIND_RECEIVER));
    sgd_top_addr = owners + 1;
    assert(!hit(2));
    sgd_top_addr = owners;
    int remaining = 0;
    assert(MikuPan_PresetFastCacheEligible(1, &remaining));
    MikuPan_MeshCache_RefreshLighting(owners);
    assert(!MikuPan_PresetFastCacheEligible(1, &remaining) && !hit(0) && !hit(2));
    MikuPan_MeshCache_Flush();
    // Recycle all GPU names at the same SGD address. Stale ways must never
    // touch freed entries, even if a new VAO happens to have the old value.
    const auto saved = nextId;
    for (int round = 0; round < 2; ++round)
    {
        nextId = saved;
        entries[0] = MikuPan_MeshCache_Insert(p[0], owners, Room, 0);
        assert(!hit(0));
        put(0); assert(hit(0));
        MikuPan_MeshCache_InvalidateSgd(owners);
        assert(!hit(0));
    }
    // A dense synthetic room with two distinct meshes sharing each of 140
    // old direct-map keys. All 280 must survive repeated ordered traversals.
    void *room[140][2] = {};
    for (unsigned i = 0; i < sizeof(packets); i += 16)
    {
        const auto key = MikuPan_PresetFastCacheIndex(packets + i, 0);
        if (key >= 280 || (key & 1)) continue;
        auto &pair = room[key / 2];
        if (!pair[0]) pair[0] = packets + i;
        else if (!pair[1]) pair[1] = packets + i;
    }
    for (auto &pair : room)
        for (auto *mesh : pair)
            assert(mesh && MikuPan_MeshCache_Insert(mesh, owners, Room, 0));
    for (auto &pair : room)
        for (auto *mesh : pair)
        {
            auto *entry = MikuPan_MeshCache_Lookup(mesh, owners, Room, 0);
            MikuPan_PresetFastCacheStore(mesh, 0, entry, nullptr, 0, false);
        }
    for (int pass = 0; pass < 3; ++pass)
        for (auto &pair : room)
            for (auto *mesh : pair)
            {
                auto *slot = MikuPan_PresetFastCacheHit(mesh, 0);
                assert(slot && slot->entry->pPUHead == mesh);
            }
    MikuPan_MeshCache_TrimIdle();
    assert(!MikuPan_PresetFastCacheHit(room[0][0], 0));
    MikuPan_MeshCache_Flush();
    std::puts("Preset collision, LRU, relighting, material guard and recycled GPU names passed");
}
#endif

int main()
{
    MikuPan_MeshCache_Init();
    auto *a = insert(0);
    const unsigned original = a->vao;
    draw(a, 10);
    draw(insert(0, 0, Room, 1), 11);
    draw(insert(1, 1), 12);
    MikuPan_MeshCache_RefreshLighting(owners);
    assert(!find(0) && !find(0, 1) && find(1, 0, 1));
    MikuPan_MeshCache_CollectRefresh(0);
    a = insert(0);
    assert(a->vao == original && MikuPan_MeshCache_GetInsertCount() == 4);
    draw(a, 10);
    assert(writes == 12);
    MikuPan_MeshCache_RefreshLighting(nullptr);
    a = insert(0);
    draw(a, 9);
    assert(writes == 15 && a->vao == original);
    MikuPan_MeshCache_CollectRefresh(0);
    assert(vaos.size() == 2); // The older shadow pass has expired.
    MikuPan_MeshCache_CollectRefresh(0);
    assert(vaos.size() == 1 && find(0));
    MikuPan_MeshCache_RefreshLighting(nullptr);
    assert(insert(0, 1)->vao != original);
    MikuPan_MeshCache_RefreshLighting(nullptr);
    assert(insert(0, 1, Sprite)->num_vbos == 1);
    MikuPan_MeshCache_InvalidateSgd(owners + 1);
    assert(!find(0) && buffers.empty() && vaos.empty());

    for (int slot = 0; slot < 3; ++slot)
    {
        a = insert(0);
        draw(a, 8);
        MikuPan_MeshCache_RefreshLighting(nullptr);
        a = insert(0);
        bound = a->vao;
        failBuffer = slot == 2 ? a->ibo : a->vbo[slot];
        buffers.at(failBuffer).clear();
        const auto before = writes;
        draw(a, 8);
        MikuPan_MeshCache_CollectRefresh(1);
        draw(a, 4); // Remaining calls in this draw must be harmless.
        assert(!a->vao && !bound && !find(0) && writes == before + (unsigned)slot);
        assert(slot != 0 || !a->stream_valid[0]);
        failBuffer = 0;
        draw(insert(0), 4);
        assert(find(0) && writes == before + (unsigned)slot + 3);
    }

    failVao = true;
    assert(!insert(1) && vaos.size() == 1 && buffers.size() == 3);
    failVao = false;
    a = insert(1);
    MikuPan_MeshCache_TrimIdle();
    assert(!find(0) && find(1) == a);
    MikuPan_MeshCache_RefreshLighting(nullptr);
    MikuPan_MeshCache_CollectRefresh(1);
    assert(!find(1) && vaos.empty() && buffers.empty());
    assert(!g_cache_entries && !g_cache_buffers && !g_cache_bytes);
    checkAnimatedStream();
    checkPalette();
    checkPreset();
    checkJoinedPresets(MIKUPAN_MESHCACHE_KIND_ROOM_PAIR);
    checkJoinedPresets(MIKUPAN_RECEIVER_PAIR);
    checkCharacterRuns();
#ifdef TEST_PRESET_FAST_CACHE
    checkPresetAssociativity();
#endif
#ifdef MIKUPAN_VITA_PACKED_PRESETS
    checkPackedPresets();
#endif
    MikuPan_MeshCache_Shutdown();
    std::puts("Vita mesh refresh, expiry, ownership, failed uploads and retry passed");
}
