#include "mikupan/mikupan_region.h"
#ifndef MIKUPAN_MESHCACHE_H
#define MIKUPAN_MESHCACHE_H

#include "mikupan/mikupan_basictypes.h"


MIKUPAN_NAMESPACE_BEGIN

#ifdef __cplusplus
MIKUPAN_EXTERN_C {
#endif

#ifdef MIKUPAN_VITA_INDEX_ACTORS
typedef struct MikuPan_IndexedActor
{
    unsigned bytes;
    int original, count, strips, resident;
    unsigned char *pose;
    unsigned *pairs, *source;
    float *uvs;
    unsigned short *map, *lengths;
} MikuPan_IndexedActor;
#endif

/// Render-pass namespace for the cache key. The same pPUHead is drawn in
/// multiple passes with different pipelines / topology (lit color pass, shadow
/// caster silhouette pass, shadow receiver pass), so each pass keeps its own
/// cache entry — they must not share GPU buffers.
enum MikuPan_MeshCacheKind
{
    MIKUPAN_MESHCACHE_KIND_MAIN     = 0, ///< Lit / color main scene pass
    MIKUPAN_MESHCACHE_KIND_CASTER   = 1, ///< Shadow caster silhouette pass
    MIKUPAN_MESHCACHE_KIND_RECEIVER = 2, ///< Shadow receiver projection pass
#ifdef MIKUPAN_VITA_MESH_REFRESH
    // First slot for grouped room geometry. Add one per additional member.
    MIKUPAN_MESHCACHE_KIND_ROOM_PAIR = 3,
#endif
};
#ifdef MIKUPAN_VITA_MESH_REFRESH
enum
{
    MIKUPAN_ROOM_RUN_MAX = 8,
    MIKUPAN_RECEIVER_PAIR = MIKUPAN_MESHCACHE_KIND_ROOM_PAIR + MIKUPAN_ROOM_RUN_MAX - 1,
    MIKUPAN_CHARACTER_RUN_MAX = 16,
    MIKUPAN_CHARACTER_PAIR = MIKUPAN_RECEIVER_PAIR + MIKUPAN_ROOM_RUN_MAX - 1
};
#endif

/// Per-mesh GPU buffer cache keyed by the SGD procedure-unit header pointer
/// (pPUHead) plus the render-pass kind. The pointer is stable for the lifetime of a loaded SGD, so once
/// a static mesh (furniture, room geometry) has had its vertex / UV / color /
/// index streams uploaded, every subsequent draw can reuse the same VBOs.
///
/// Each entry owns a private VAO whose attribute layout is cloned from one of
/// the existing MikuPan pipelines, so the per-frame draw path collapses to
/// glBindVertexArray + glDrawElements — no buffer uploads, no attrib pointer
/// shuffling.
typedef struct MikuPan_MeshCacheEntry
{
    void *pPUHead;     ///< Hash key — the SGD procedure-unit header pointer
    int   kind;        ///< Hash key — render-pass namespace (MikuPan_MeshCacheKind)
    void *sgd_top;     ///< Owning SGD top, used for region-level invalidation
    int   pipeline_type;
    int   index_count;
    u_int vao;
    u_int vbo[4];
    int   num_vbos;
    u_int ibo;
    /// Content fingerprint of the last data streamed into each VBO via
    /// MikuPan_MeshCache_StreamVbo. Lets the per-frame stream skip the upload
    /// (and the render-pass break it forces under SDL_GPU) when the bytes are
    /// unchanged — the common case for static furniture/room colour streams.
    /// On Vita the last unhashed upload stores a short prefix here while
    /// stream_valid is false. Only a valid full hash may suppress an upload.
    unsigned long long stream_hash[4];
    long long stream_size[4];
    int   stream_valid[4];
    /// Consecutive streamed uploads whose bytes differed from the previous
    /// ones (animated CPU-skinned meshes), and uploads sent since the last
    /// hashed one. Once a stream is known to change every frame, most of its
    /// uploads skip the hash; see MikuPan_MeshCache_StreamVbo.
    int   stream_change_streak[4];
    int   stream_unhashed[4];
    /// LRU / memory-budget bookkeeping. `last_used` is a monotonic access tick
    /// bumped on every lookup hit and insert; the eviction pass drops the
    /// smallest-tick entries when the cache exceeds its GPU-memory budget. This
    /// reclaims entries whose PS2-memory source was overwritten/freed without a
    /// clean SgMapUnit invalidation (they're simply never looked up again).
    /// `buf_bytes` tracks each owned GPU buffer's allocated size (vbo[0..3],
    /// ibo at index 4) so the budget reflects real usage.
    unsigned long long last_used;
    long long buf_bytes[5];
    struct MikuPan_MeshCacheEntry *next; ///< chaining within hash bucket
#ifdef MIKUPAN_VITA_MESH_REFRESH
    unsigned char rebuild; ///< Refresh age (1 or 2), optionally with kReuseGeometry
    unsigned char preset_type;
    unsigned short preset_strips;
    int preset_count;
    unsigned int preset_color_bytes;
    const void *preset_vertices;
    unsigned int pose_skin_gen;
    int pose_frame;
    void *pose_sgd;
#endif
#ifdef MIKUPAN_VITA_INDEX_ACTORS
    MikuPan_IndexedActor *actor;
#endif
} MikuPan_MeshCacheEntry;

#ifdef MIKUPAN_VITA_INDEX_ACTORS
MikuPan_IndexedActor *MikuPan_MeshCache_AllocateIndexedActor(
    MikuPan_MeshCacheEntry *entry, int n, int count, int strips);
void MikuPan_MeshCache_ReleaseIndexedActor(MikuPan_MeshCacheEntry *entry);
#endif

void MikuPan_MeshCache_Init(void);
void MikuPan_MeshCache_Shutdown(void);

unsigned int MikuPan_MeshCache_GetInsertCount(void);
void MikuPan_MeshCache_ResetInsertCounter(void);
unsigned int MikuPan_MeshCache_GetStructureEpoch(void);
bool MikuPan_MeshCache_HasRefreshPending(void);
void MikuPan_MeshCache_Touch(MikuPan_MeshCacheEntry *entry);
#ifdef __vita__
void MikuPan_MeshCache_ReserveStreamVbo(MikuPan_MeshCacheEntry *entry, int idx, long long size);
#endif

/// Hit only if the owner and vertex layout of this (pPUHead, kind) still
/// match. A stale hit must never advance the loading screen or the LRU.
MikuPan_MeshCacheEntry *MikuPan_MeshCache_Lookup(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind);
MikuPan_MeshCacheEntry *MikuPan_MeshCache_Peek(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind);

/// Creates a fresh cache entry: a VAO with the named pipeline's attribute
/// layout, one VBO per pipeline buffer (up to 4), and an IBO. The returned
/// entry's VAO is bound on return — the caller is expected to fill the VBOs
/// and IBO with glBufferData(GL_STATIC_DRAW) (helpers below) and then set
/// `index_count` before drawing.
MikuPan_MeshCacheEntry *MikuPan_MeshCache_Insert(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind);
#ifdef MIKUPAN_VITA_PACKED_PRESETS
// Cache-private VAO layout. Keep the source pipeline as the lookup key.
// There is no shared streaming template for the interleaved layout.
enum { MIKUPAN_PACKED_PRESET_VAO = MAX_NUMBER_OF_PIPELINES };
MikuPan_MeshCacheEntry *MikuPan_MeshCache_InsertPackedPreset(
    void *pPUHead, void *sgd_top, int pipeline_type, int kind);
#endif

/// One-shot static upload into one of the entry's VBOs. Allocates+copies.
void MikuPan_MeshCache_UploadVbo(MikuPan_MeshCacheEntry *entry,
                                 int idx, long long size, const void *data);

/// One-shot static upload into the entry's IBO.
void MikuPan_MeshCache_UploadIbo(MikuPan_MeshCacheEntry *entry,
                                 long long size, const void *data);

/// Per-frame streaming upload into a cache-owned VBO — used for the partial
/// cache pattern (e.g. CPU-skinned 0x2/0xA meshes) where indices/UVs/VAO are
/// static but positions+normals change every frame. Mirrors the
/// glMapBufferRange(MAP_INVALIDATE_BUFFER) semantics of MikuPan_StreamUploadFull
/// so the GL driver gets the orphan-and-rewrite hint.
void MikuPan_MeshCache_StreamVbo(MikuPan_MeshCacheEntry *entry,
                                 int idx, long long size, const void *data);

/// Drop every entry whose owning sgd_top matches. Called from SgMapUnit when
/// fresh data is detected at an address that may have been cached before.
void MikuPan_MeshCache_InvalidateSgd(void *sgd_top);
#ifdef MIKUPAN_VITA_MESH_REFRESH
/// Lighting changes invalidate colours, not the topology of preset meshes.
/// Other mesh types take the normal rebuild path. NULL marks all models.
void MikuPan_MeshCache_RefreshLighting(void *sgd_top);
/// A palette change only regenerates baked colours. Still age out unused
/// entries and notify the loading screen on their first subsequent use.
void MikuPan_MeshCache_RefreshPalette(void);
/// Consume a failed grouped entry after the last upload, before replaying its members.
void MikuPan_MeshCache_DiscardFailedRun(MikuPan_MeshCacheEntry *entry);
#if defined(MIKUPAN_VITA_PACKED_PRESETS) || defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
/// Only after a failed upload from a fresh single Insert, never a relight.
void MikuPan_MeshCache_DiscardFailedNewPreset(MikuPan_MeshCacheEntry *entry);
#endif
/// Keep the loading-screen count when splitting an already resident run.
void MikuPan_MeshCache_EndRunReplacement(unsigned int before);
void MikuPan_MeshCache_MarkPreset(void *pPUHead);
MikuPan_MeshCacheEntry *MikuPan_MeshCache_FindRunForRelight(
    void *pPUHead, void *owner, int pipeline, const void *vertices,
    int vertex_count, int mesh_type, int strips, int kind);
/// Commit only after the caller has validated the whole colour packet.
bool MikuPan_MeshCache_RelightPreset(MikuPan_MeshCacheEntry *entry, int slot,
                                     unsigned int bytes, const void *colors);
/// Retire entries left unused after a full frame, or immediately under pressure.
void MikuPan_MeshCache_CollectRefresh(int force);
/// Last resort after GPU idle if the heaps are still fragmented.
void MikuPan_MeshCache_TrimIdle(void);
#endif

/// Wipe the cache. Called on global resets (e.g. InitModelLoad).
void MikuPan_MeshCache_Flush(void);

/// Runtime enable/disable. When disabled, callers fall back to the original
/// per-frame streaming-buffer path so the user can A/B steady-state perf.
/// Disabling does NOT free existing entries — they sit dormant and become
/// reusable as soon as caching is re-enabled (provided the underlying SGD
/// data hasn't been reloaded in the meantime).
void MikuPan_MeshCache_SetEnabled(int enabled);
int  MikuPan_MeshCache_IsEnabled(void);
void MikuPan_MeshCache_GetStats(unsigned long long* bytes,
                                 unsigned int* buffers,
                                 unsigned int* entries);

#ifdef __cplusplus
}
#endif


MIKUPAN_NAMESPACE_END
#endif // MIKUPAN_MESHCACHE_H
