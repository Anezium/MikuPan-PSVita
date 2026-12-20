#include "mikupan/mikupan_region.h"
#include "mikupan_meshcache.h"
#include "mikupan_pipeline.h"
#include "mikupan_profiler.h"
#include "mikupan_gpu.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MIKUPAN_MESHCACHE_BUCKETS 1024

/// GPU-memory budget for cached mesh buffers. When exceeded, the least-recently
/// used entries are evicted. This bounds the cache regardless of whether stale
/// entries (PS2 memory overwritten/freed without a clean invalidation) are ever
/// explicitly dropped — they fall to the bottom of the LRU and get reclaimed.
#ifdef __vita__
/// The Vita GXM backend allocates MeshCache VBO/IBO storage from its 28 MiB
/// persistent LPDDR pool (shared with the index table, zero-stream fallback and
/// clear quad), not from desktop VRAM: the 320 MiB desktop budget would just
/// never evict and let the pool overflow.
#define MIKUPAN_MESHCACHE_BUDGET_BYTES (18ull * 1024 * 1024)
#else
#define MIKUPAN_MESHCACHE_BUDGET_BYTES (320ull * 1024 * 1024)
#endif

/// The byte budget alone is not enough: many tiny cached meshes can stay well
/// under the byte cap while still consuming thousands of SDL_GPUBuffer slots.
/// Keep the cache comfortably below the global GPU buffer table limit so stale
/// room/furniture entries are evicted before AllocBufferId reaches 8191.
#ifdef __vita__
#define MIKUPAN_MESHCACHE_MAX_CACHE_BUFFERS 6144u
#else
#define MIKUPAN_MESHCACHE_MAX_CACHE_BUFFERS 4096u
#endif
#define MIKUPAN_MESHCACHE_GPU_BUFFER_HEADROOM 512u

/// Mesh buffers are created small and grown to the actual upload size (most PS2
/// meshes are far under the old fixed 4 MiB), so the budget tracks real usage.
#define MIKUPAN_MESHCACHE_BUF_INITIAL (4 * 1024)

/// MikuPan_MeshCache_StreamVbo: hashed uploads in a row that must have seen
/// new bytes before a stream counts as animated, and how many unhashed
/// uploads it then gets between two hashed rechecks.
#define MIKUPAN_MESHCACHE_HOT_STREAK  4
#define MIKUPAN_MESHCACHE_HOT_RECHECK 7


MIKUPAN_NAMESPACE_BEGIN

static unsigned int g_insert_counter = 0;
static unsigned int g_structure_epoch = 1;
#ifdef MIKUPAN_VITA_MESH_REFRESH
static bool g_refresh_pending = false;
#endif

#if defined(__GNUC__)
void MikuPan_SgBumpRigidPoseEpoch(void) __attribute__((weak));
#else
void MikuPan_SgBumpRigidPoseEpoch(void);
#endif

static void MeshCacheBumpRigidPoseEpoch(void)
{
#if defined(__GNUC__)
    if (MikuPan_SgBumpRigidPoseEpoch != NULL)
#endif
    {
        MikuPan_SgBumpRigidPoseEpoch();
    }
}

static void BumpStructureEpoch(void)
{
    ++g_structure_epoch;
    if (g_structure_epoch == 0)
    {
        g_structure_epoch = 1;
    }
}

unsigned int MikuPan_MeshCache_GetStructureEpoch(void)
{
    return g_structure_epoch;
}

bool MikuPan_MeshCache_HasRefreshPending(void)
{
#ifdef MIKUPAN_VITA_MESH_REFRESH
    return g_refresh_pending;
#else
    return false;
#endif
}


// A partial group upload falls back to single meshes. Only count the
// group once its final index buffer or replacement colours are resident.
static unsigned int JoinedMeshCount(int kind)
{
#ifdef MIKUPAN_VITA_MESH_REFRESH
    if (kind >= MIKUPAN_CHARACTER_PAIR &&
        kind < MIKUPAN_CHARACTER_PAIR + MIKUPAN_CHARACTER_RUN_MAX - 1)
        return 2 + kind - MIKUPAN_CHARACTER_PAIR;
    if (kind >= MIKUPAN_RECEIVER_PAIR &&
        kind < MIKUPAN_RECEIVER_PAIR + MIKUPAN_ROOM_RUN_MAX - 1)
        return 2 + kind - MIKUPAN_RECEIVER_PAIR;
    if (kind >= MIKUPAN_MESHCACHE_KIND_ROOM_PAIR &&
        kind < MIKUPAN_MESHCACHE_KIND_ROOM_PAIR + MIKUPAN_ROOM_RUN_MAX - 1)
        return 2 + kind - MIKUPAN_MESHCACHE_KIND_ROOM_PAIR;
#else
    (void)kind;
#endif
    return 0;
}

unsigned int MikuPan_MeshCache_GetInsertCount(void)
{
    return g_insert_counter;
}

void MikuPan_MeshCache_ResetInsertCounter(void)
{
    g_insert_counter = 0;
}

static MikuPan_MeshCacheEntry *g_buckets[MIKUPAN_MESHCACHE_BUCKETS] = {0};
static int g_initialised = 0;
static int g_enabled = 1;
static unsigned long long g_cache_tick = 0;
static unsigned long long g_cache_bytes = 0;
static unsigned int g_cache_buffers = 0;
static unsigned int g_cache_entries = 0;
#ifdef MIKUPAN_VITA_MESH_REFRESH
static unsigned long long g_all_marked_tick = 0;
// Low bits track the existing one-frame grace period. A palette-only
// refresh leaves UVs, topology, skin bindings and unlit geometry intact.
static constexpr unsigned char kReuseGeometry = 4;
#endif

void MikuPan_MeshCache_Touch(MikuPan_MeshCacheEntry *entry)
{
    if (entry != NULL)
    {
        entry->last_used = ++g_cache_tick;
    }
}

/// Record a buffer (slot 0..3 = vbo, 4 = ibo) growing to `size`, updating the
/// global byte total. MikuPan_GPUUploadBuffer only ever grows a buffer, so the
/// tracked size mirrors the real GPU allocation. Returns 1 when the total grew.
static void evict_to_budget(unsigned int buffers_needed);

static int account_buffer(MikuPan_MeshCacheEntry *e, int slot, long long size)
{
    if (size > e->buf_bytes[slot])
    {
        g_cache_bytes += (unsigned long long)(size - e->buf_bytes[slot]);
        e->buf_bytes[slot] = size;
        return 1;
    }
    return 0;
}

/// Bookkeeping after an upload into an existing entry. An upload only changes
/// the byte total (buffer ids are created and released by Insert/destroy,
/// which run their own eviction), so the LRU walk is needed only when the
/// total grew. The GXM backend reads buffer pointers at draw time and an
/// upload changes no bound state there, so the GL bind shadows stay valid on
/// Vita; the SDL_GPU backend ends its render pass on upload and still resets
/// them.
static void after_upload(MikuPan_MeshCacheEntry *e, int slot, long long size)
{
#ifdef MIKUPAN_VITA_INDEX_ACTORS
    // Preserve the expanded byte budget for LRU and the loading screen.
    if (e->actor && (slot == 0 || slot == 1))
        size = e->actor->original * (slot == 0 ? 32 : 8);
#endif
    if (account_buffer(e, slot, size))
    {
        evict_to_budget(0);
    }
#ifndef __vita__
    MikuPan_ResetGLBindCache();
#endif
}

#ifdef __vita__
void MikuPan_MeshCache_ReserveStreamVbo(MikuPan_MeshCacheEntry *entry, int idx, long long size)
{
    // Reserve the usual byte budget on a hidden tick so LRU eviction and
    // load-uncover still see the same cache pressure. Do not mark bytes valid.
    if (entry != NULL && idx >= 0 && idx < entry->num_vbos && size > 0)
    {
        after_upload(entry, idx, size);
    }
}
#endif

static inline unsigned int hash_ptr(const void *p)
{
    /// Pointers are at least 4-byte aligned; shift out the low bits before
    /// folding so adjacent allocations don't all collide into one bucket.
    uintptr_t v = (uintptr_t)p;
    v ^= v >> 16;
    return (unsigned int)((v >> 4) % MIKUPAN_MESHCACHE_BUCKETS);
}

void MikuPan_MeshCache_Init(void)
{
    if (g_initialised) return;
    memset(g_buckets, 0, sizeof(g_buckets));
    g_cache_bytes = 0;
    g_cache_buffers = 0;
    g_cache_entries = 0;
    g_initialised = 1;
}

#ifdef MIKUPAN_VITA_INDEX_ACTORS
// Bound all live CPU plans together. Falling back to a normal group is safe
// both on exhaustion and when this optional allocation is refused.
static unsigned int g_indexed_actor_bytes;

MikuPan_IndexedActor *MikuPan_MeshCache_AllocateIndexedActor(
    MikuPan_MeshCacheEntry *e, int n, int count, int strips)
{
    if (!e || e->actor || n <= 0 || n > 2048 || count <= 0 || count > n ||
        strips <= 0 || strips > n / 3) return nullptr;
    constexpr unsigned budget = 192u * 1024u;
    const unsigned size = sizeof(MikuPan_IndexedActor) + 15 + 10 * n + 48 * count + 2 * strips;
    if (size > budget - g_indexed_actor_bytes) return nullptr;
    auto *a = (MikuPan_IndexedActor *)malloc(size);
    if (!a) return nullptr;
    g_indexed_actor_bytes += size;
    a->bytes = size;
    a->original = n;
    a->count = count;
    a->strips = strips;
    a->resident = 0;
    a->pose = (unsigned char *)(((uintptr_t)(a + 1) + 15u) & ~(uintptr_t)15);
    a->pairs = (unsigned *)(a->pose + 32 * count);
    a->source = a->pairs + 2 * count;
    a->uvs = (float *)(a->source + 2 * n);
    a->map = (unsigned short *)(a->uvs + 2 * count);
    a->lengths = a->map + n;
    return e->actor = a;
}

void MikuPan_MeshCache_ReleaseIndexedActor(MikuPan_MeshCacheEntry *e)
{
    if (!e->actor) return;
    g_indexed_actor_bytes -= e->actor->bytes;
    free(e->actor);
    e->actor = nullptr;
#ifdef MIKUPAN_VITA_MESH_REFRESH
    e->pose_skin_gen = 0;
    e->pose_frame = 0;
    e->pose_sgd = NULL;
#endif
}
#endif

static void destroy_entry(MikuPan_MeshCacheEntry *e)
{
    if (e == NULL) return;
    BumpStructureEpoch();
#ifdef MIKUPAN_VITA_INDEX_ACTORS
    MikuPan_MeshCache_ReleaseIndexedActor(e);
#endif

    for (int i = 0; i < 5; i++)
    {
        if (e->buf_bytes[i] > 0)
        {
            g_cache_bytes -= (unsigned long long)e->buf_bytes[i];
        }
    }

    if (e->vao) MikuPan_GPUReleaseVertexArray(e->vao);

    if (e->ibo)
    {
        MikuPan_GPUReleaseBuffer(e->ibo);
        if (g_cache_buffers > 0) g_cache_buffers--;
    }

    for (int i = 0; i < e->num_vbos; i++)
    {
        if (e->vbo[i])
        {
            MikuPan_GPUReleaseBuffer(e->vbo[i]);
            if (g_cache_buffers > 0) g_cache_buffers--;
        }
    }

    if (e->last_used != 0 && g_cache_entries > 0) g_cache_entries--;
    free(e);
}

static MikuPan_MeshCacheEntry **find_lru_victim_link(void)
{
    MikuPan_MeshCacheEntry **victim_link = NULL;
    unsigned long long oldest = (unsigned long long)-1;

    for (int b = 0; b < MIKUPAN_MESHCACHE_BUCKETS; b++)
    {
        for (MikuPan_MeshCacheEntry **link = &g_buckets[b];
             *link != NULL; link = &(*link)->next)
        {
            /// Never evict the entry the caller is mid-render on — it holds
            /// the newest tick (set by the lookup/insert that returned it),
            /// and these eviction passes run from inside its own uploads.
            if ((*link)->last_used != g_cache_tick &&
                (*link)->last_used < oldest)
            {
                oldest = (*link)->last_used;
                victim_link = link;
            }
        }
    }

    return victim_link;
}

static int evict_lru_entry(void)
{
    MikuPan_MeshCacheEntry **victim_link = find_lru_victim_link();
    if (victim_link == NULL)
    {
        return 0;
    }

    MikuPan_MeshCacheEntry *victim = *victim_link;
    *victim_link = victim->next;
    destroy_entry(victim);
    return 1;
}

static int cache_limits_exceeded(unsigned int buffers_needed)
{
    if (g_cache_bytes > MIKUPAN_MESHCACHE_BUDGET_BYTES)
    {
        return 1;
    }

    if (g_cache_buffers + buffers_needed > MIKUPAN_MESHCACHE_MAX_CACHE_BUFFERS)
    {
        return 1;
    }

    /// Leave global buffer-table space for permanent pipelines, skin-palette
    /// buffers, render-target helpers and any future native effects. This is
    /// the bit the old byte-only cache missed: a 4 KiB buffer consumes one of
    /// the same 8191 ids as a 4 MiB buffer.
    if (MikuPan_GPUGetFreeBufferSlotCount() <
        MIKUPAN_MESHCACHE_GPU_BUFFER_HEADROOM + buffers_needed)
    {
        return 1;
    }

    return 0;
}

/// Evict least-recently-used entries until both the memory budget and the GPU
/// buffer-id budget are back under control. `buffers_needed` lets insertions
/// make room before creating the new entry's VBOs/IBO.
static void evict_to_budget(unsigned int buffers_needed)
{
    while (cache_limits_exceeded(buffers_needed))
    {
        if (!evict_lru_entry())
        {
            break; /* nothing evictable left (only the in-use entry remains) */
        }
    }
}

static unsigned int create_cache_buffer(unsigned int size,
                                        MikuPan_GPUBufferKind kind)
{
    unsigned int id = MikuPan_GPUCreateBuffer(size, kind);

    if (id == 0)
    {
        /// Emergency path for pathological rooms: dump a cold mesh entry and
        /// retry once before giving up and letting the caller fall back to the
        /// shared streaming buffers.
        evict_lru_entry();
        id = MikuPan_GPUCreateBuffer(size, kind);
    }

    if (id != 0)
    {
        g_cache_buffers++;
    }

    return id;
}

void MikuPan_MeshCache_Shutdown(void)
{
    MikuPan_MeshCache_Flush();
    g_initialised = 0;
}

MikuPan_MeshCacheEntry *MikuPan_MeshCache_Lookup(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind)
{
    if (!g_initialised || pPUHead == NULL) return NULL;
    unsigned int h = hash_ptr(pPUHead);
    for (MikuPan_MeshCacheEntry *e = g_buckets[h]; e != NULL; e = e->next)
    {
        if (e->pPUHead == pPUHead && e->kind == kind)
        {
            if (e->sgd_top != sgd_top || e->pipeline_type != pipeline_type)
                return NULL;
#ifdef MIKUPAN_VITA_MESH_REFRESH
            if (!e->vao) return NULL;
            if (e->rebuild)
            {
                if (!(e->rebuild & kReuseGeometry)) return NULL;
                // Preserve both the streaming history and the first-use
                // notification that LoadUncoverCtrl sees after a refresh.
                e->rebuild = 0;
                const unsigned joined = JoinedMeshCount(kind);
                g_insert_counter += joined ? joined : 1;
            }
#endif
            e->last_used = ++g_cache_tick; /* keep hot entries out of the LRU */
            return e;
        }
    }
    return NULL;
}

MikuPan_MeshCacheEntry *MikuPan_MeshCache_Peek(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind)
{
    if (!g_initialised || pPUHead == NULL) return NULL;
    unsigned int h = hash_ptr(pPUHead);
    for (MikuPan_MeshCacheEntry *e = g_buckets[h]; e != NULL; e = e->next)
    {
        if (e->pPUHead == pPUHead && e->kind == kind)
        {
            if (e->sgd_top != sgd_top || e->pipeline_type != pipeline_type)
                return NULL;
#ifdef MIKUPAN_VITA_MESH_REFRESH
            if (!e->vao || e->rebuild) return NULL;
#endif
            return e;
        }
    }
    return NULL;
}

#ifdef MIKUPAN_VITA_PACKED_PRESETS
static MikuPan_MeshCacheEntry *InsertCacheEntry(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind, bool packed)
#else
MikuPan_MeshCacheEntry *MikuPan_MeshCache_Insert(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind)
#endif
{
    if (!g_initialised) MikuPan_MeshCache_Init();

    MikuPan_PipelineInfo *p = MikuPan_GetPipelineInfo(
        (enum MikuPan_PipelineType)pipeline_type);
    if (p == NULL) return NULL;

    int num_vbos = (p->num_buffers > 4) ? 4 : (int)p->num_buffers;
    int vao_type = pipeline_type;
#ifdef MIKUPAN_VITA_PACKED_PRESETS
    if (packed)
    {
        num_vbos = 2;
        vao_type = MIKUPAN_PACKED_PRESET_VAO;
    }
#endif
    const unsigned int buffers_needed = (unsigned int)num_vbos + 1u;

    /// Evict any existing entry for this exact key first. Insert is only reached
    /// on a miss (no entry, or the entry's sgd_top went stale), so a stale entry
    /// must be destroyed here — otherwise re-inserting would orphan its VAO/VBOs
    /// and leak GPU memory every frame the key keeps missing.
    {
        unsigned int hk = hash_ptr(pPUHead);
        MikuPan_MeshCacheEntry **link = &g_buckets[hk];
        while (*link != NULL)
        {
            MikuPan_MeshCacheEntry *cur = *link;
            if (cur->pPUHead == pPUHead && cur->kind == kind)
            {
#ifdef MIKUPAN_VITA_MESH_REFRESH
                // A lighting change is still a miss. Rebuild the packets and
                // count the insertion for LoadUncoverCtrl, but keep the handles
                // when the owner and the complete VAO layout match.
                if (cur->rebuild && cur->vao && cur->sgd_top == sgd_top &&
                    cur->pipeline_type == pipeline_type && cur->num_vbos == num_vbos)
                {
#ifdef MIKUPAN_VITA_INDEX_ACTORS
                    MikuPan_MeshCache_ReleaseIndexedActor(cur);
#endif
                    cur->rebuild = 0;
                    cur->preset_vertices = NULL;
                    cur->preset_color_bytes = 0;
                    cur->index_count = 0;
                    memset(cur->stream_valid, 0, sizeof(cur->stream_valid));
                    memset(cur->stream_change_streak, 0, sizeof(cur->stream_change_streak));
                    memset(cur->stream_unhashed, 0, sizeof(cur->stream_unhashed));
                    cur->pose_skin_gen = 0;
                    cur->pose_frame = 0;
                    cur->pose_sgd = NULL;
                    cur->last_used = ++g_cache_tick;
                    if (!JoinedMeshCount(kind)) ++g_insert_counter;
                    MikuPan_ResetGLBindCache();
                    BumpStructureEpoch();
                    return cur;
                }
#endif
                *link = cur->next;
                destroy_entry(cur);
                break; /* keys are unique, so at most one match */
            }
            link = &cur->next;
        }
    }

    /// Make room by buffer-count as well as byte budget. This prevents the
    /// cache from ramping the global GPU buffer id table to 8191 even when
    /// each individual mesh is tiny.
    evict_to_budget(buffers_needed);

    MikuPan_MeshCacheEntry *e = (MikuPan_MeshCacheEntry *)calloc(
        1, sizeof(MikuPan_MeshCacheEntry));
    if (e == NULL)
    {
        return NULL;
    }
    e->pPUHead       = pPUHead;
    e->kind          = kind;
    e->sgd_top       = sgd_top;
    e->pipeline_type = pipeline_type;
    e->num_vbos      = num_vbos;

    /// Mirror the template pipeline's vertex-buffer layout with private GPU
    /// buffers. Attribute metadata lives on the template pipeline and is read
    /// by the SDL_GPU pipeline creator. Buffers start small and grow to the
    /// actual upload size (MikuPan_GPUUploadBuffer grows on demand), so a small
    /// mesh doesn't pin the old fixed 4 MiB per buffer.
    for (int b = 0; b < e->num_vbos; b++)
    {
        e->vbo[b] = create_cache_buffer(
            MIKUPAN_MESHCACHE_BUF_INITIAL, MIKUPAN_GPU_BUFFER_VERTEX);
        if (e->vbo[b] == 0)
        {
            destroy_entry(e);
            return NULL;
        }
        account_buffer(e, b, MIKUPAN_MESHCACHE_BUF_INITIAL);
    }

    e->ibo = create_cache_buffer(
        MIKUPAN_MESHCACHE_BUF_INITIAL, MIKUPAN_GPU_BUFFER_INDEX);
    if (e->ibo == 0)
    {
        destroy_entry(e);
        return NULL;
    }
    account_buffer(e, 4, MIKUPAN_MESHCACHE_BUF_INITIAL);
    e->vao = MikuPan_GPURegisterVertexArray(
        vao_type, (unsigned int)e->num_vbos, e->vbo, e->ibo);
    if (!e->vao)
    {
        destroy_entry(e);
        return NULL;
    }

    e->last_used = ++g_cache_tick;
    g_cache_entries++;
    if (!JoinedMeshCount(kind)) ++g_insert_counter;

    /// The cached bind shadows in mikupan_pipeline.c are now stale — anything
    /// the caller does next will go through MikuPan_BindVAO / BindBufferCached
    /// which will compare against shadowed state. Reset to force a re-issue.
    MikuPan_ResetGLBindCache();

    unsigned int h = hash_ptr(pPUHead);
    e->next = g_buckets[h];
    g_buckets[h] = e;

    evict_to_budget(0);

    BumpStructureEpoch();
    return e;
}

#ifdef MIKUPAN_VITA_PACKED_PRESETS
MikuPan_MeshCacheEntry *MikuPan_MeshCache_Insert(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind)
{
    return InsertCacheEntry(pPUHead, sgd_top, pipeline_type, kind, false);
}

MikuPan_MeshCacheEntry *MikuPan_MeshCache_InsertPackedPreset(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind)
{
    if (pipeline_type != POSITION3_NORMAL3_UV2 && pipeline_type != POSITION3_NORMAL3_UV2_SOA)
        return NULL;
    return InsertCacheEntry(pPUHead, sgd_top, pipeline_type, kind, true);
}
#endif

static inline bool UploadSlot(MikuPan_MeshCacheEntry *entry, int slot,
                              unsigned int id, unsigned int size, const void *data)
{
#ifdef MIKUPAN_VITA_MESH_REFRESH
    if (!entry->vao) return false;
    (void)slot;
    if (MikuPan_GPUUploadMeshBuffer(id, size, data, entry->vao)) return true;

    // A previous, smaller buffer may still be resident. Do not draw it
    // with the new index count, or publish a hash for the missing bytes.
    // Keep the entry alive until the caller finishes all its uploads.
    MikuPan_GPUReleaseVertexArray(entry->vao);
    entry->vao = 0;
    MikuPan_GPUBindVertexArray(0);
    MikuPan_ResetGLBindCache();
    return false;
#else
    (void)entry;
    (void)slot;
    MikuPan_GPUUploadBuffer(id, size, data);
    return true;
#endif
}

void MikuPan_MeshCache_UploadVbo(MikuPan_MeshCacheEntry *entry,
                                 int idx, long long size, const void *data)
{
    if (entry == NULL || idx < 0 || idx >= entry->num_vbos || size <= 0) return;

    if (UploadSlot(entry, idx, entry->vbo[idx], (unsigned int)size, data))
        after_upload(entry, idx, size);
}

void MikuPan_MeshCache_UploadIbo(MikuPan_MeshCacheEntry *entry,
                                 long long size, const void *data)
{
    if (entry == NULL || size <= 0) return;

    if (UploadSlot(entry, 4, entry->ibo, (unsigned int)size, data))
    {
        g_insert_counter += JoinedMeshCount(entry->kind);
        after_upload(entry, 4, size);
    }
}

static unsigned long long meshcache_hash(const void *data, long long size)
{
    /// Word-at-a-time 64-bit hash using 32-bit native multiplies so 32-bit ARM
    /// avoids byte-by-byte 64-bit multiply overhead on streamed vertex buffers.
    const unsigned char *p = (const unsigned char *)data;
    unsigned int h1 = 2166136261u ^ (unsigned int)size;
    unsigned int h2 = 0x9e3779b9u ^ (unsigned int)((unsigned long long)size >> 32);
    // Walk by pointer so ARMv7 has no 64-bit loop counter. memcpy keeps
    // the same hash and permits unaligned streams.
    const unsigned char *end = p + (size_t)size;
    const unsigned char *words_end = p + ((size_t)size & ~(size_t)3);
    for (; p != words_end; p += 4)
    {
        unsigned int w;
        memcpy(&w, p, 4);
        h1 = (h1 ^ w) * 16777619u;
        h2 = (h2 ^ ((w << 13) | (w >> 19))) * 2246822519u;
    }
    for (; p != end; ++p)
    {
        unsigned int b = *p;
        h1 = (h1 ^ b) * 16777619u;
        h2 = (h2 ^ b) * 2246822519u;
    }
    return ((unsigned long long)h2 << 32) | (unsigned long long)h1;
}

#ifdef __vita__
// A pinned first vertex is common on animated strips. Sample both ends
// for the periodic change test. A collision only triggers a full recheck.
static unsigned long long StreamChangeSample(const void *data, size_t size)
{
    const auto *p = (const unsigned char *)data;
    unsigned long long first, last;
    memcpy(&first, p, sizeof(first));
    // On small packets a second cache-line fetch is rarely worthwhile.
    // Retain the short-stream prefix policy and rapid idle-pose recovery.
    if (size < 512) return first;
    memcpy(&last, p + size - sizeof(last), sizeof(last));
    return first ^ ((last << 32) | (last >> 32));
}
#endif

void MikuPan_MeshCache_StreamVbo(MikuPan_MeshCacheEntry *entry,
                                 int idx, long long size, const void *data)
{
    if (entry == NULL || idx < 0 || idx >= entry->num_vbos || size <= 0) return;

    /// vita_sections sv_vbo: hash/dedupe plus upload, summed over the frame.
    MikuPan_VitaSectionTimer vita_sect_sv_vbo(MIKUPAN_VITA_SECT_SV_VBO);

    /// A stream whose bytes changed on each of its last few hashed uploads
    /// (an animated CPU-skinned mesh) is uploaded without hashing: the hash
    /// would only confirm the change. Recheck periodically so a stream
    /// that stops changing (pause, idle pose) returns to the dedupe below.
    /// Uploading unchanged bytes draws exactly what skipping would.
#ifdef __vita__
    // Animated character meshes often enter this mode together. At the end
    // of the interval, use both ends to prove a change before
    // hashing two full frames of vertices. A matching sample cannot justify
    // skipping a write. It always goes through the full check below.
    if (entry->stream_unhashed[idx] == MIKUPAN_MESHCACHE_HOT_RECHECK &&
        !entry->stream_valid[idx] && size == entry->stream_size[idx] &&
        size >= (long long)sizeof(entry->stream_hash[idx]) &&
        entry->stream_hash[idx] != StreamChangeSample(data, (size_t)size))
        entry->stream_unhashed[idx] = 0;
#endif
    if (entry->stream_change_streak[idx] >= MIKUPAN_MESHCACHE_HOT_STREAK &&
        entry->stream_unhashed[idx] < MIKUPAN_MESHCACHE_HOT_RECHECK)
    {
        entry->stream_unhashed[idx]++;
        /// The VBO no longer matches the stored hash.
        entry->stream_valid[idx] = 0;
#ifdef __vita__
        if (entry->stream_unhashed[idx] == MIKUPAN_MESHCACHE_HOT_RECHECK)
        {
            entry->stream_size[idx] = size;
            if (size >= (long long)sizeof(entry->stream_hash[idx]))
                entry->stream_hash[idx] = StreamChangeSample(data, (size_t)size);
        }
#endif
        if (UploadSlot(entry, idx, entry->vbo[idx], (unsigned int)size, data))
            after_upload(entry, idx, size);
        return;
    }

    /// Skip the upload when this VBO already holds identical bytes. Under the
    /// SDL_GPU backend MikuPan_GPUUploadBuffer ends the active render pass (copy
    /// passes cannot run inside one), so an unconditional per-mesh stream tore
    /// the scene pass down and rebuilt it for every cached mesh. Skipping the
    /// no-op uploads keeps all unchanged geometry inside a single render pass.
    unsigned long long h = meshcache_hash(data, size);
    const int recheck = entry->stream_unhashed[idx] != 0;
    entry->stream_unhashed[idx] = 0;
    if (entry->stream_valid[idx] &&
        entry->stream_size[idx] == size &&
        entry->stream_hash[idx] == h)
    {
        entry->stream_change_streak[idx] = 0;
        if (MikuPan_PerfGetUploadContext() == MIKUPAN_PERF_UPLOAD_MESH0X2_CPU_STREAM)
        {
            MikuPan_PerfRecordMesh0x2StreamSkip(size);
        }
        return;
    }

    if (recheck)
    {
        /// After unhashed uploads the stored hash says nothing about the VBO,
        /// so this upload cannot be compared. Hash the next one too: it either
        /// matches (the stream went static) or puts the stream back in the
        /// unhashed mode.
        entry->stream_change_streak[idx] = MIKUPAN_MESHCACHE_HOT_STREAK - 1;
    }
    else if (entry->stream_valid[idx])
    {
        entry->stream_change_streak[idx]++;
    }

    if (!UploadSlot(entry, idx, entry->vbo[idx], (unsigned int)size, data)) return;
    entry->stream_hash[idx]  = h;
    entry->stream_size[idx]  = size;
    entry->stream_valid[idx] = 1;
    after_upload(entry, idx, size);
}

#ifdef MIKUPAN_VITA_MESH_REFRESH
// UploadSlot keeps the entry alive while the caller finishes its upload
// sequence. Before retrying as individual meshes, retire every block of
// the failed run so the normal GXM reclaim path can reuse those bytes.
static bool RemoveFailedUpload(MikuPan_MeshCacheEntry *entry)
{
    auto **link = &g_buckets[hash_ptr(entry->pPUHead)];
    while (*link && *link != entry) link = &(*link)->next;
    if (!*link) return false;
    *link = entry->next;
    destroy_entry(entry);
    return true;
}

void MikuPan_MeshCache_DiscardFailedRun(MikuPan_MeshCacheEntry *entry)
{
    if (!entry || entry->vao || !JoinedMeshCount(entry->kind)) return;
    RemoveFailedUpload(entry);
}

#if defined(MIKUPAN_VITA_PACKED_PRESETS) || defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
void MikuPan_MeshCache_DiscardFailedNewPreset(MikuPan_MeshCacheEntry *entry)
{
    if (!entry || entry->vao || JoinedMeshCount(entry->kind)) return;
    // Insert counts a single immediately. Cancel just this failed insertion
    // before retrying or streaming, so LoadUncoverCtrl can still settle.
    if (RemoveFailedUpload(entry)) --g_insert_counter;
}
#endif

void MikuPan_MeshCache_EndRunReplacement(unsigned int before)
{
    // This is a one-for-one replacement of already counted geometry.
    g_insert_counter = before;
}

void MikuPan_MeshCache_MarkPreset(void *head)
{
    if (!g_initialised || !head) return;
    bool marked = false;
    // SgClearPreRenderPrim visits every mesh in the block. Joined sequences
    // never cross a block and always begin with a nonzero colour offset.
    for (auto *e = g_buckets[hash_ptr(head)]; e; e = e->next)
        if (e->pPUHead == head && e->preset_vertices && !e->rebuild)
        {
            e->rebuild = 1;
            g_refresh_pending = true;
            marked = true;
        }
    if (marked) BumpStructureEpoch();
}

MikuPan_MeshCacheEntry *MikuPan_MeshCache_FindRunForRelight(
    void *pPUHead, void *owner, int pipeline, const void *vertices,
    int vertex_count, int mesh_type, int strips, int kind)
{
    if (!g_refresh_pending || !vertices || !g_initialised || !pPUHead) return NULL;
    auto *e = g_buckets[hash_ptr(pPUHead)];
    while (e && (e->pPUHead != pPUHead || e->kind != kind)) e = e->next;
    if (!e || !e->rebuild || !e->vao || e->sgd_top != owner ||
        e->pipeline_type != pipeline || e->preset_vertices != vertices ||
        e->preset_count != vertex_count || e->preset_type != mesh_type ||
        e->preset_strips != strips)
        return NULL;

    return e;
}

bool MikuPan_MeshCache_RelightPreset(MikuPan_MeshCacheEntry *e, int slot,
                                     unsigned int bytes, const void *colors)
{
    if (!e || !e->rebuild || !e->vao || !colors || slot < 0 ||
        slot >= e->num_vbos || !bytes || bytes != e->preset_color_bytes)
        return false;

    // Protect the entry from eviction during upload. A rejected packet
    // still goes through Insert and must count only once for LoadUncover.
    e->rebuild = 0;
    e->last_used = ++g_cache_tick;
    MikuPan_MeshCache_UploadVbo(e, slot, bytes, colors);
    if (!e->vao) return false;
    const unsigned int joined = JoinedMeshCount(e->kind);
    g_insert_counter += joined ? joined : 1;
    return true;
}

static void RefreshEntries(void *sgd_top, bool palette)
{
    BumpStructureEpoch();
    // ScenePrerender visits each owner after changing the global palette.
    // A hit, relight or insert advances the tick. Until then, every live
    // entry was already marked and another full table walk is redundant.
    MikuPan_ResetGLBindCache();
    if (g_all_marked_tick == g_cache_tick) return;
    if (!sgd_top) g_all_marked_tick = g_cache_tick;

    // SgMapUnit and chapter loads still invalidate the owning SGD or
    // release all entries. Unused models stay eligible for LRU eviction.
    for (int b = 0; b < MIKUPAN_MESHCACHE_BUCKETS; ++b)
        for (auto *e = g_buckets[b]; e; e = e->next)
            if (!e->rebuild && (!sgd_top || e->sgd_top == sgd_top))
            {
                // SgPreRender may visit the same owner immediately after
                // this pass. Entries already waiting keep their original
                // deadline. Incomplete uploads always require a full retry.
                e->rebuild = 1;
                e->pose_skin_gen = 0;
                e->pose_frame = 0;
                e->pose_sgd = NULL;
                if (palette && !e->preset_vertices && e->vao && e->index_count > 0)
                    e->rebuild |= kReuseGeometry;
                g_refresh_pending = true;
            }
}

void MikuPan_MeshCache_RefreshLighting(void *sgd_top)
{
    MeshCacheBumpRigidPoseEpoch();
    RefreshEntries(sgd_top, false);
}

void MikuPan_MeshCache_RefreshPalette(void)
{
    MeshCacheBumpRigidPoseEpoch();
    RefreshEntries(NULL, true);
}

static void CollectEntries(bool force, bool trim)
{
    if (!g_refresh_pending && !trim) return;
    // Lighting can change after the last scene draw. Allow one complete
    // frame to reuse those buffers. Repeated changes never extend the grace.
    g_refresh_pending = false;
    bool released = false;
    for (auto &bucket : g_buckets)
    {
        auto **link = &bucket;
        while (*link)
        {
            auto *e = *link;
            if ((e->rebuild & ~kReuseGeometry) == 1 && !force)
            {
                ++e->rebuild;
                g_refresh_pending = true;
            }
            // Same protection as find_lru_victim_link: the newest entry
            // can still be in the middle of a sequence of buffer uploads.
            else if (e->rebuild || (trim && e->last_used != g_cache_tick))
            {
                *link = e->next;
                destroy_entry(e);
                released = true;
                continue;
            }
            link = &e->next;
        }
    }
    if (released) MikuPan_ResetGLBindCache();
}

void MikuPan_MeshCache_CollectRefresh(int force)
{
    CollectEntries(force != 0, false);
}

void MikuPan_MeshCache_TrimIdle(void)
{
    CollectEntries(true, true);
}
#endif

void MikuPan_MeshCache_InvalidateSgd(void *sgd_top)
{
    MeshCacheBumpRigidPoseEpoch();
    BumpStructureEpoch();
    if (!g_initialised || sgd_top == NULL) return;
    for (int b = 0; b < MIKUPAN_MESHCACHE_BUCKETS; b++)
    {
        MikuPan_MeshCacheEntry **link = &g_buckets[b];
        while (*link != NULL)
        {
            MikuPan_MeshCacheEntry *cur = *link;
            if (cur->sgd_top == sgd_top)
            {
                *link = cur->next;
                destroy_entry(cur);
            }
            else
            {
                link = &cur->next;
            }
        }
    }

    MikuPan_ResetGLBindCache();
}

void MikuPan_MeshCache_Flush(void)
{
    MeshCacheBumpRigidPoseEpoch();
    BumpStructureEpoch();
#ifdef MIKUPAN_VITA_MESH_REFRESH
    g_refresh_pending = false;
#endif
    for (int b = 0; b < MIKUPAN_MESHCACHE_BUCKETS; b++)
    {
        MikuPan_MeshCacheEntry *e = g_buckets[b];
        while (e != NULL)
        {
            MikuPan_MeshCacheEntry *next = e->next;
            destroy_entry(e);
            e = next;
        }
        g_buckets[b] = NULL;
    }
    g_cache_bytes = 0;
    g_cache_buffers = 0;
    g_cache_entries = 0;
    MikuPan_ResetGLBindCache();
}

void MikuPan_MeshCache_SetEnabled(int enabled)
{
    g_enabled = enabled ? 1 : 0;
}

int MikuPan_MeshCache_IsEnabled(void)
{
    return g_enabled;
}

void MikuPan_MeshCache_GetStats(unsigned long long* bytes,
                                 unsigned int* buffers,
                                 unsigned int* entries)
{
    if (bytes != NULL) *bytes = g_cache_bytes;
    if (buffers != NULL) *buffers = g_cache_buffers;
    if (entries != NULL) *entries = g_cache_entries;
}

MIKUPAN_NAMESPACE_END
