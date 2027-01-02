#include "mikupan/mikupan_region.h"
#include "mikupan_renderer_internal.h"
#include "graphics/graph3d/sglib.h"
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
#include "graphics/graph3d/sglight.h"
#include "mikupan/bake/mikupan_bake_format.h"
#endif
#include "graphics/graph3d/sgsu.h"
#ifdef MIKUPAN_VITA_INDEX_ACTORS
#include "mikupan/mikupan_vita_finder_diag.h"
#include "mikupan/mikupan_memory.h"
#include <arm_neon.h>
#endif
#include "mikupan/mikupan_utils.h"
#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/ui/mikupan_ui.h"
#include "mikupan/ui/mikupan_ui_debug.h"
#include "mikupan_baked_texture.h"
#include "mikupan_gpu.h"
#include "mikupan_meshcache.h"
#include "mikupan_pipeline.h"
#include "mikupan_profiler.h"
#include "mikupan_shader.h"
#include "SDL3/SDL_timer.h"
#include <stdint.h>
#include <string.h>

#ifdef MIKUPAN_BOUNDED_MESH_SCRATCH
#include <stdlib.h>
#define MIKUPAN_MESH_BUFFER_CAPACITY (64 * 1024)
#else
#define MIKUPAN_MESH_BUFFER_CAPACITY (1024 * 1024)
#endif


MIKUPAN_NAMESPACE_BEGIN

extern int disp_frame_counter;

typedef struct
{
    int   indices  [MIKUPAN_MESH_BUFFER_CAPACITY];
    float positions[MIKUPAN_MESH_BUFFER_CAPACITY];
    float normals  [MIKUPAN_MESH_BUFFER_CAPACITY];
    float uvs      [MIKUPAN_MESH_BUFFER_CAPACITY];
    float colors   [MIKUPAN_MESH_BUFFER_CAPACITY];
} MikuPan_MeshBuffers0x32;

typedef struct
{
    int   indices[MIKUPAN_MESH_BUFFER_CAPACITY];
    float uvs    [MIKUPAN_MESH_BUFFER_CAPACITY];
    float colors [MIKUPAN_MESH_BUFFER_CAPACITY];
} MikuPan_MeshBuffers0x82;

typedef struct
{
    int   indices[MIKUPAN_MESH_BUFFER_CAPACITY];
    float uvs    [MIKUPAN_MESH_BUFFER_CAPACITY];
} MikuPan_MeshBuffers0x2;

#ifdef MIKUPAN_BOUNDED_MESH_SCRATCH
static MikuPan_MeshBuffers0x32 *g_mesh_buffers_0x32_ptr = NULL;
static MikuPan_MeshBuffers0x82 *g_mesh_buffers_0x82_ptr = NULL;
static MikuPan_MeshBuffers0x2  *g_mesh_buffers_0x2_ptr  = NULL;

static MikuPan_MeshBuffers0x32 &MikuPan_GetMeshBuffers0x32(void)
{
    if (!g_mesh_buffers_0x32_ptr)
        g_mesh_buffers_0x32_ptr = (MikuPan_MeshBuffers0x32 *)calloc(1, sizeof(*g_mesh_buffers_0x32_ptr));
    return *g_mesh_buffers_0x32_ptr;
}
static bool EnsureCharacterScratch(bool fixed)
{
    if (fixed)
    {
        if (!g_mesh_buffers_0x82_ptr)
            g_mesh_buffers_0x82_ptr = (MikuPan_MeshBuffers0x82 *)calloc(1, sizeof(*g_mesh_buffers_0x82_ptr));
        return g_mesh_buffers_0x82_ptr != nullptr;
    }
    if (!g_mesh_buffers_0x2_ptr)
        g_mesh_buffers_0x2_ptr = (MikuPan_MeshBuffers0x2 *)calloc(1, sizeof(*g_mesh_buffers_0x2_ptr));
    return g_mesh_buffers_0x2_ptr != nullptr;
}

#define g_mesh_buffers_0x32 (MikuPan_GetMeshBuffers0x32())
#define g_mesh_buffers_0x82 (*g_mesh_buffers_0x82_ptr)
#define g_mesh_buffers_0x2  (*g_mesh_buffers_0x2_ptr)
#else
static constexpr bool EnsureCharacterScratch(bool) { return true; }
static MikuPan_MeshBuffers0x32 g_mesh_buffers_0x32 = {0};
static MikuPan_MeshBuffers0x82 g_mesh_buffers_0x82 = {0};
static MikuPan_MeshBuffers0x2  g_mesh_buffers_0x2  = {0};
#endif

#ifndef MIKUPAN_VITA_GPU_SKINNING
static unsigned int        g_skin_palette_buffer = 0;
static unsigned long long  g_skin_palette_uploaded_hash = 0;
static int                 g_skin_palette_valid = 0;
#endif

static void MikuPan_BindSkinPalette(void)
{
    int bones = 0;
    const void *pal = MikuPan_SkinPalette(&bones);
    if (pal == NULL || bones <= 0)
    {
        return;
    }

#ifdef MIKUPAN_VITA_GPU_SKINNING
    /* GXM has no vertex storage buffer: the palette rides in the vertex default
     * uniform buffer, so hand the CPU pointer + hash straight to the backend and
     * skip the storage-buffer upload entirely. */
    MikuPan_GPUSetSkinPalette(pal, bones, MikuPan_SkinPaletteHash());
#else
    if (g_skin_palette_buffer == 0)
    {
        g_skin_palette_buffer = MikuPan_GPUCreateBuffer(
            (unsigned int)(256 * 64), MIKUPAN_GPU_BUFFER_STORAGE);
    }

    unsigned long long h = MikuPan_SkinPaletteHash();
    if (!g_skin_palette_valid || g_skin_palette_uploaded_hash != h)
    {
        long long size = (long long)bones * 64;
        int old_context = MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_SKIN_PALETTE);
        MikuPan_GPUUploadBuffer(g_skin_palette_buffer, (unsigned int)size, pal);
        MikuPan_PerfSetUploadContext(old_context);
        g_skin_palette_uploaded_hash = h;
        g_skin_palette_valid = 1;
    }

    MikuPan_GPUSetVertexStorageBuffer(g_skin_palette_buffer);
#endif
}

static int MikuPan_GetMeshRenderMode()
{
    if (MikuPan_IsShadowPassActive() || MikuPan_IsShadowReceiverPassActive())
    {
        return GL_TRIANGLES;
    }

    return MikuPan_IsWireframeRendering() ? GL_LINES : GL_TRIANGLES;
}

static void MikuPan_SetMeshRenderStateForCurrentPass(void)
{
    if (MikuPan_IsShadowReceiverPassActive())
    {
        MikuPan_SetRenderStateShadowReceiver();
    }
    else if (MikuPan_IsShadowPassActive())
    {
        MikuPan_SetRenderStateShadow();
    }
    else if (MikuPan_IsMirrorReflectionPass())
    {
        /* The reflection flips winding, so cull the front faces instead of the
         * back — otherwise reflected single-sided geometry is culled away. */
        MikuPan_SetRenderState3DMirror();
    }
    else
    {
        MikuPan_SetRenderState3D();
    }
}

/// Which cache namespace the current pass writes to. The same pPUHead is drawn
/// in the lit pass, the shadow caster pass and the shadow receiver pass with
/// different pipelines, so each pass keeps a separate cache entry.
static int MikuPan_CurrentPassCacheKind(void)
{
    if (MikuPan_IsShadowReceiverPassActive()) return MIKUPAN_MESHCACHE_KIND_RECEIVER;
    if (MikuPan_IsShadowPassActive())         return MIKUPAN_MESHCACHE_KIND_CASTER;
    return MIKUPAN_MESHCACHE_KIND_MAIN;
}

/// The mesh cache now keys on the render pass too (see MikuPan_CurrentPassCacheKind),
/// so the shadow caster / receiver passes get their own cached buffers instead of
/// re-uploading all of their geometry every frame.
static int MikuPan_CanUseMeshCacheForCurrentPass(void)
{
    return MikuPan_MeshCache_IsEnabled();
}

#ifdef MIKUPAN_VITA_MESH_REFRESH
static inline void MikuPan_ClearPoseReuse(MikuPan_MeshCacheEntry *entry)
{
    if (entry == NULL) return;
    entry->pose_skin_gen = 0;
    entry->pose_frame = 0;
    entry->pose_sgd = NULL;
}

static inline void MikuPan_PublishPoseReuse(MikuPan_MeshCacheEntry *entry,
                                            unsigned int generation)
{
    if (entry == NULL || generation == 0) return;
    entry->pose_skin_gen = generation;
    entry->pose_frame = disp_frame_counter;
    entry->pose_sgd = sgd_top_addr;
}

static inline bool MikuPan_PoseReuseMatches(const MikuPan_MeshCacheEntry *entry,
                                            unsigned int generation)
{
    return generation != 0 && entry != NULL && entry->vao != 0 &&
        entry->index_count > 0 && entry->pose_skin_gen == generation &&
        entry->pose_frame == disp_frame_counter && entry->pose_sgd == sgd_top_addr;
}

bool MikuPan_MeshPoseReuseQuery(const void *vuvn, const void *mesh, int post)
{
    if (vuvn == NULL || mesh == NULL ||
        !MikuPan_CanUseMeshCacheForCurrentPass() ||
        MikuPan_IsShadowPassActive() || MikuPan_IsShadowReceiverPassActive())
        return false;
#ifdef __vita__
    if (mikupan_hidden_game_tick)
        return false;
#endif

    const int mesh_type = GET_MESH_TYPE(mesh);
    const auto *desc = (const VUVN_PRIM *)((const u_int *)vuvn + 2);
    unsigned int generation = 0;
    if (post)
    {
        if (mesh_type != 0xA && mesh_type != 0x2)
            return false;
        if (MikuPan_SgPostVtypeUsesWeightedCopy(desc->vtype, mesh_type))
        {
            generation = MikuPan_SgGetVnSkinGeneration(sgd_top_addr);
        }
        else
        {
            return false;
        }
    }
    else
    {
        // Only the plain rigid copy is certifiable. Types 2/3 can rebind a
        // bone palette or leave different work matrices behind.
        if (mesh_type != 0x2 || desc->vtype != 0)
            return false;
        generation = MikuPan_SgGetRigidPoseEpoch();
    }
    if (generation == 0)
        return false;
    MikuPan_MeshCacheEntry *entry = MikuPan_MeshCache_Peek(
        (void *)mesh, sgd_top_addr, POSITION4_NORMAL4_UV2,
        MikuPan_CurrentPassCacheKind());
    return MikuPan_PoseReuseMatches(entry, generation);
}
#endif

#ifdef MIKUPAN_VITA_MESH_REFRESH
#define MIKUPAN_PRESET_FAST_CACHE_SIZE 512

typedef struct MikuPan_PresetFastCacheSlot
{
    const void *mesh;
    unsigned int structure_epoch;
    MikuPan_MeshCacheEntry *entry;
    const void *texture_slot;
    unsigned char skip_count;
    unsigned char cache_kind;
    unsigned char victim; // In the first way only. Zero selects the first way.
} MikuPan_PresetFastCacheSlot;

static MikuPan_PresetFastCacheSlot g_preset_fast_cache[MIKUPAN_PRESET_FAST_CACHE_SIZE];

static unsigned int MikuPan_PresetFastCacheIndex(const void *mesh, int cache_kind)
{
    // SGD packets are quadword aligned. A low-bit mask put all packets
    // from one 64 KiB page in just 32 of the 512 slots. Fold the address
    // before taking the high bits of the multiplicative hash.
    unsigned int key = (unsigned int)((uintptr_t)mesh >> 4);
    key ^= key >> 16;
    key += (unsigned int)cache_kind;
    static_assert(MIKUPAN_PRESET_FAST_CACHE_SIZE == 512);
    return (key * 0x9e3779b9u) >> 23;
}

static int MikuPan_PresetFastCacheEligible(int cache_on, const int *remaining)
{
    return cache_on && remaining != NULL &&
        !MikuPan_MeshCache_HasRefreshPending() &&
        !MikuPan_IsNormalsRendering() &&
        !MikuPan_IsWireframeRendering();
}

static MikuPan_PresetFastCacheSlot *MikuPan_PresetFastCacheHit(
    const void *mesh, int cache_kind)
{
    auto *set = &g_preset_fast_cache[MikuPan_PresetFastCacheIndex(mesh, cache_kind) & ~1u];
    for (unsigned way = 0; way != 2; ++way)
    {
        auto *slot = set + way;
        // The epoch must be checked before reading the entry (even its
        // owner). Eviction or an in-place reload can free both ways.
        if (slot->mesh != mesh || slot->cache_kind != cache_kind ||
            slot->structure_epoch != MikuPan_MeshCache_GetStructureEpoch() ||
            !slot->entry || slot->entry->sgd_top != sgd_top_addr ||
            !slot->entry->vao || slot->entry->rebuild)
            continue;
        set->victim = way ^ 1;
        return slot;
    }
    return nullptr;
}

static void MikuPan_PresetFastCacheStore(
    const void *mesh, int cache_kind, MikuPan_MeshCacheEntry *entry,
    const void *texture_slot, int skip_count, bool crossed_material)
{
    if (entry == NULL || entry->vao == 0 || entry->rebuild || crossed_material ||
        entry->sgd_top != sgd_top_addr || (unsigned)cache_kind > 255 ||
        skip_count < 0 || skip_count > 255)
    {
        return;
    }

    auto *set = &g_preset_fast_cache[MikuPan_PresetFastCacheIndex(mesh, cache_kind) & ~1u];
    const unsigned epoch = MikuPan_MeshCache_GetStructureEpoch();
    unsigned way = set->victim;
    for (unsigned i = 0; i != 2; ++i)
    {
        if (set[i].mesh == mesh && set[i].cache_kind == cache_kind)
        {
            way = i;
            break;
        }
        if (set[i].structure_epoch != epoch) way = i;
    }
    auto *slot = set + way;
    slot->mesh = mesh;
    slot->structure_epoch = epoch;
    slot->cache_kind = (unsigned char)cache_kind;
    slot->entry = entry;
    slot->texture_slot = texture_slot;
    slot->skip_count = (unsigned char)skip_count;
    set->victim = way ^ 1;
}
#endif

static int MikuPan_ShouldSkipFullyTransparentMaterialMesh(void)
{
    if (MikuPan_IsShadowPassActive() || MikuPan_IsShadowReceiverPassActive())
    {
        return 0;
    }

    return MikuPan_IsCurrentMaterialFullyTransparent();
}

/// `slot` is the mesh's texture slot (the 16 data bytes of its A+D packet),
/// which names a baked texture by id; NULL unbinds (shadow caster pass, for
/// preset meshes without a packet).
static void MikuPan_BindDiffuseTextureForShadowCaster(const void *slot)
{
    if (slot != NULL)
    {
        MikuPan_BakedTexture_BindMesh(slot);
    }
    else
    {
        MikuPan_ActiveTextureCached(GL_TEXTURE0);
        MikuPan_BindTexture2DCached(0);
    }
}

// Keep texture creation, costume/animation selection and cache population on
// hidden ticks. Only the visible tick consumes the shader, render state and
// draw. The caller still needs to upload immutable geometry on a cache miss.
static inline bool MikuPan_PrepareMeshDraw(int shader, const void *texture)
{
#ifdef __vita__
    const bool draw = !mikupan_hidden_game_tick;
#else
    constexpr bool draw = true;
#endif
    MikuPan_FlushTexturedSpriteBatch();
    const Uint64 start = MikuPan_PerfBegin();
    if (draw)
    {
        const Uint64 t = MikuPan_PerfBegin();
        MikuPan_SetCurrentShaderProgram(shader);
        MikuPan_PerfEnd(PERF_SECT_SC_SHADER, t);
    }
    if (!MikuPan_IsShadowReceiverPassActive() && (texture || MikuPan_IsShadowPassActive()))
    {
        const Uint64 t = MikuPan_PerfBegin();
        MikuPan_BindDiffuseTextureForShadowCaster(texture);
        MikuPan_PerfEnd(PERF_SECT_SC_TEXTURE, t);
    }
    if (draw)
    {
        const Uint64 t = MikuPan_PerfBegin();
        MikuPan_SetMeshRenderStateForCurrentPass();
        MikuPan_PerfEnd(PERF_SECT_SC_RS3D, t);
    }
    MikuPan_PerfEnd(PERF_SECT_STATE_CHANGE, start);
    return draw;
}

#ifdef MIKUPAN_VITA_PACKED_PRESETS
// Keep XYZ, normal and UV byte-exact. The head of the 0x32 UV array
// holds 2 floats per vertex. Stage the 8-float records at its far end.
// Both ranges stay disjoint, including on an ordinary-layout retry.
// Character runs use a separate 0x2 UV array.
static MikuPan_MeshCacheEntry *TryPackedPreset(void *mesh, int pipeline, int kind,
                                               const float *positions, int declared,
                                               int count, int indices, bool soa)
{
    const bool lit = kind == MIKUPAN_MESHCACHE_KIND_MAIN ||
                     (kind >= MIKUPAN_MESHCACHE_KIND_ROOM_PAIR && kind < MIKUPAN_RECEIVER_PAIR);
    if (!lit || count <= 0 || count != declared || count > MIKUPAN_MESH_BUFFER_CAPACITY / 10 ||
        indices <= 0)
        return nullptr;
    auto *entry = MikuPan_MeshCache_InsertPackedPreset(mesh, sgd_top_addr, pipeline, kind);
    if (!entry) return nullptr;

    auto &src = g_mesh_buffers_0x32;
    float *dst = src.uvs + (MIKUPAN_MESH_BUFFER_CAPACITY - count * 8);
    for (int i = 0; i < count; ++i)
    {
        float *out = dst + i * 8;
        if (soa)
        {
            memcpy(out, positions + i * 3, 12);
            memcpy(out + 3, src.normals + i * 3, 12);
        }
        else
            memcpy(out, positions + i * 6, 24);
        memcpy(out + 6, src.uvs + i * 2, 8);
    }
    MikuPan_MeshCache_UploadVbo(entry, 0, count * 32, dst);
    MikuPan_MeshCache_UploadVbo(entry, 1, count * 12, src.colors);
    MikuPan_MeshCache_UploadIbo(entry, indices * 4, src.indices);
    if (entry->vao) return entry;

    // Release every partial allocation before trying the original streams.
    if (kind == MIKUPAN_MESHCACHE_KIND_MAIN)
        MikuPan_MeshCache_DiscardFailedNewPreset(entry);
    else
        MikuPan_MeshCache_DiscardFailedRun(entry);
    return nullptr;
}
#endif

#ifdef MIKUPAN_VITA_MESH_REFRESH
// SgClearPreRender and SgPreRender only write avColor. A model reload
// still invalidates the entire entry in SgMapUnit. Validate the packet
// length before reusing its positions, normals, UVs and index buffer.
static bool RelightPreset(MikuPan_MeshCacheEntry *entry, SGDPROCUNITHEADER *mesh,
                          _SGDVUMESHCOLORDATA *colors, int slot, int stride)
{
    size_t written = 0;
    // Check the packet against its original length, not the 4 KiB
    // allocation granularity of the buffer.
    const unsigned int bytes = entry->preset_color_bytes;
    if (!bytes || bytes > sizeof(g_mesh_buffers_0x32.colors)) return false;
    for (int i = 0; i < GET_NUM_MESH(mesh); ++i)
    {
        colors = (_SGDVUMESHCOLORDATA *)MikuPan_GetNextUnpackAddr((u_int *)colors);
        const int n = colors->VifUnpack.NUM;
        const size_t size = (size_t)n * stride;
        if (size > bytes - written) return false;
        if (mesh->VUMeshDesc.MeshType.PRE == 1)
            MikuPan_FixColors((float *)&colors->avColor, n);
        memcpy((char *)g_mesh_buffers_0x32.colors + written, colors->avColor, size);
        written += size;
        colors = (_SGDVUMESHCOLORDATA *)&colors->avColor[n];
    }
    if (written != bytes) return false;
    return MikuPan_MeshCache_RelightPreset(entry, slot, bytes, g_mesh_buffers_0x32.colors);
}

// A room may split one strip list into several consecutive vertex/mesh
// packet pairs. A group never crosses a coordinate, image or end packet.
// Repeated texture and material packets require an explicit equivalence
// check. The receiver path ignores source materials
// and texture packets and samples only the shadow map. SgSortUnitPrimP and
// AssignShadowPrim still visit every packet, including the DMA
// and buffer bookkeeping in SetVUMeshDataPNode.
struct RoomNode
{
    SGDPROCUNITHEADER *v, *mesh;
};

static inline SGDPROCUNITHEADER *NextRoomNode(SGDPROCUNITHEADER *p)
{
    if (p->pNext < (int)sizeof(*p) || p->pNext % alignof(SGDPROCUNITHEADER)) return nullptr;
    auto *next = (SGDPROCUNITHEADER *)((char *)p + p->pNext);
    return next->pNext ? next : nullptr;
}

// SgSortUnitPrim ignores category 3. SgSortUnitPrimPost uses it to change
// coordinates and rebuild the vertex buffer, so it remains a hard boundary.
static inline SGDPROCUNITHEADER *NextCharacterNode(SGDPROCUNITHEADER *p, bool post)
{
    auto *next = NextRoomNode(p);
#if MIKUPAN_VITA_HARDWARE && defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
    if (!post && next && next->iCategory == 3)
        next = NextRoomNode(next);
#endif
    return next;
}

static inline int RoomColorOffset(SGDPROCUNITHEADER *p)
{
    return ((SGDVUMESHDATA_PRESET *)(p + 1))->sOffsetToPrim;
}

// Reuse the normal staging buffers. Each packet starts a new strip, so its
// local winding restarts even if the previous strip had an odd length.
static bool StageRoomRun(const RoomNode *nodes, int count, bool soa, bool colors_only,
                         int &total, int &index_count)
{
    total = index_count = 0;
    auto &dst = g_mesh_buffers_0x32;
    for (int j = 0; j < count; ++j)
    {
        auto *v = nodes[j].v;
        auto *p = nodes[j].mesh;
        const int n = v->VUVNDesc.sNumVertex;
        const int strips = GET_NUM_MESH(p);
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
        const bool source_soa = GET_MESH_TYPE(p) == 0x32;
#else
        const bool source_soa = soa;
#endif
        if ((soa && !source_soa) || n <= 0 || n > MIKUPAN_MESH_BUFFER_CAPACITY / 6 - total || strips <= 0 ||
            (source_soa && v->VUVNDesc.sNumNormal < strips))
            return false;

        const auto *normals = (const float *)((char *)(v + 1) + offsetof(SGDVUVNDATA_PRESET, avt2));
        if (!colors_only)
        {
            const int stride = source_soa ? 3 : 6;
            const int offset = source_soa ? v->VUVNDesc.sNumNormal * 3 : 0;
            constexpr int start = sizeof(*v) + offsetof(SGDVUVNDATA_PRESET, avt2);
            if (v->pNext < start + (offset + n * stride) * 4) return false;
            if (source_soa == soa)
                memcpy(dst.positions + total * stride, normals + offset, (size_t)n * stride * 4);
        }

        const int uv_offset = ((SGDVUMESHDATA_PRESET *)(p + 1))->sOffsetToST;
        const int color_offset = RoomColorOffset(p);
        if (uv_offset <= 0 || color_offset <= 0 ||
            uv_offset + 4 > p->pNext / 4 || color_offset >= p->pNext / 4)
            return false;
        auto *st = (u_int *)(p + 1) + uv_offset - 1;
        auto *col = (u_int *)p + color_offset;
        auto *end = (u_int *)((char *)p + p->pNext);
        int start = total;
        for (int i = 0; i < strips; ++i)
        {
            while (col < end && (*col & 0x60000000u) != 0x60000000u) ++col;
            if (col >= end) return false;
            int k = ((_SGDVUMESHCOLORDATA *)col)->VifUnpack.NUM;
            ++col;
            if (k > n - (total - start) || end - col < k * 3 || end - st < 1 + k * 2)
                return false;
            if (!colors_only)
            {
                MikuPan_FixUV((float *)(st + 1), k);
                memcpy(dst.uvs + total * 2, st + 1, (size_t)k * 8);
                if (soa)
                    for (int z = 0; z < k; ++z)
                        memcpy(dst.normals + (total + z) * 3, normals + i * 3, 12);
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
                else if (source_soa)
                {
                    // A mixed run uses the ordinary pos3/normal3 staging
                    // layout. 0x32 stores a single normal for each strip.
                    const float *pos = normals + (v->VUVNDesc.sNumNormal + total - start) * 3;
                    for (int z = 0; z < k; ++z)
                    {
                        float *out = dst.positions + (total + z) * 6;
                        memcpy(out, pos + z * 3, 12);
                        memcpy(out + 3, normals + i * 3, 12);
                    }
                }
#endif
                index_count += MikuPan_SetTriangleIndex(dst.indices, k, total, index_count);
            }
            if (p->VUMeshDesc.MeshType.PRE)
                MikuPan_FixColors((float *)col, k);
            memcpy(dst.colors + total * 3, col, (size_t)k * 12);
            total += k;
            st += 1 + k * 2;
            col += k * 3;
        }
        if (total - start != n) return false;
    }
    return colors_only || index_count > 0;
}

// Return the number of additional meshes covered, zero for normal handling.
// A reflection can use the same strips as the lit pass. The camera and
// front-face culling are set per pass, outside of the mesh cache.
// Receiver runs still have a separate namespace.
static inline SGDPROCUNITHEADER *NextDrawNode(SGDPROCUNITHEADER *p, bool receiver)
{
    auto *next = NextRoomNode(p);
    // AssignShadowPrim has no handler for type 2 (material), or type 3.
    if (receiver && next && (next->iCategory == 2 || next->iCategory == 3))
        next = NextRoomNode(next);
#if MIKUPAN_VITA_HARDWARE && defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
    // SgSortUnitPrimP explicitly ignores category 3 in the lit pass.
    else if (!receiver && next && next->iCategory == 3)
        next = NextRoomNode(next);
#endif
    return next;
}

static int TryRoomRun(SGDPROCUNITHEADER *v, SGDPROCUNITHEADER *mesh, int type,
                      MikuPan_PipelineType pipeline, bool draw,
                      bool *crossed_material_out = nullptr,
                      MikuPan_MeshCacheEntry **entry_out = nullptr)
{
    // The slot starts at byte 0x38. The colour offset is in words.
    constexpr int slot_word = 0x38 / sizeof(u_int);
    const bool receiver = MikuPan_IsShadowReceiverPassActive();
    bool crossed_material = false;
    if (crossed_material_out) *crossed_material_out = false;
    if (entry_out) *entry_out = nullptr;
    RoomNode nodes[MIKUPAN_ROOM_RUN_MAX];
    nodes[0] = {v, mesh};
    int count = 1;
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
    unsigned soa_mask = type == 0x32;
#endif
    while (count < MIKUPAN_ROOM_RUN_MAX)
    {
        auto *vn = NextDrawNode(nodes[count - 1].mesh, receiver);
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
        if (!vn || (vn->iCategory != 0 && (receiver || type == 0x10 || vn->iCategory != 2)))
            break;
        if (count == 1 && (MikuPan_IsNormalsRendering() || MikuPan_IsWireframeRendering()))
            return 0;
        auto *material = vn->iCategory == 2 ? vn : nullptr;
        if (material)
        {
            crossed_material = true;
            vn = NextDrawNode(material, false);
        }
#endif
        if (!vn || vn->iCategory != 0) break;
        auto *next = NextDrawNode(vn, receiver);
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
#if MIKUPAN_VITA_HARDWARE
        // A VUVN only sets vuvnprim. The same single repeated material is
        // safe on either side of it, subject to the live check below.
        if (!receiver && !material && type != 0x10 && next && next->iCategory == 2)
        {
            crossed_material = true;
            material = next;
            next = NextDrawNode(material, false);
        }
#endif
        if (!next || next->pNext < 32 || next->iCategory != 1 ||
            !next->VUMeshDesc.MeshType.TEX || RoomColorOffset(next) <= 0) break;
        const int next_type = GET_MESH_TYPE(next);
        if (next_type != type)
        {
            if (!((type == 0x12 && next_type == 0x32) || (type == 0x32 && next_type == 0x12)))
                break;
            if (!MikuPan_IsShadowPassActive() &&
                !(next_type == 0x32 ? MikuPan_IsMesh0x32Rendering() : MikuPan_IsMesh0x12Rendering()))
                break;
        }
        if (!receiver)
        {
            // An explicit slot must name the same resident texture or
            // repeat the same no-op. Missing textures retain their retry.
            if (RoomColorOffset(next) > slot_word &&
                (type == 0x10 || RoomColorOffset(mesh) < slot_word + 4 ||
                 RoomColorOffset(next) < slot_word + 4 ||
                 mesh->pNext < 0x48 || next->pNext < 0x48 ||
                 memcmp((const char *)mesh + 0x38, (const char *)next + 0x38, 16) ||
                 !MikuPan_BakedTexture_CanBatchMesh((const char *)mesh + 0x38)))
                break;
            if (material && !SgMaterialRepeatIsNoop((const u_int *)material, count))
                break;
        }
        if (next_type == 0x32) soa_mask |= 1u << count;
#else
        if (!next || next->pNext < 32 || next->iCategory != 1 || GET_MESH_TYPE(next) != type ||
            !next->VUMeshDesc.MeshType.TEX || RoomColorOffset(next) <= 0 ||
            (!receiver && RoomColorOffset(next) > slot_word)) break;
#endif
        nodes[count++] = {vn, next};
    }

#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
    if (count < 2 || RoomColorOffset(mesh) <= 0) return 0;
#else
    if (count < 2 || RoomColorOffset(mesh) <= 0 ||
        MikuPan_IsNormalsRendering() || MikuPan_IsWireframeRendering()) return 0;
#endif
    MikuPan_DrawSourceState source;
    MikuPan_DrawSourceGetCurrent(&source);
    if (receiver)
    {
        if ((source.kind != MIKUPAN_DRAW_SOURCE_ROOM_SHADOW &&
             source.kind != MIKUPAN_DRAW_SOURCE_PLAYER_SHADOW) ||
            MikuPan_IsShadowInspectEnabled() || MikuPan_IsShadowReceiverDebugViewEnabled())
            return 0;
    }
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
    else if (source.kind == MIKUPAN_DRAW_SOURCE_FURNITURE)
    {
        if (type == 0x10 || !sgd_top_addr || !(((HeaderSection *)sgd_top_addr)->kind & 1))
            return 0;
    }
#endif
    else if (source.kind != MIKUPAN_DRAW_SOURCE_ROOM_NEAR &&
             source.kind != MIKUPAN_DRAW_SOURCE_ROOM_SS) return 0;

    const int first = receiver ? (int)MIKUPAN_RECEIVER_PAIR : (int)MIKUPAN_MESHCACHE_KIND_ROOM_PAIR;
    const int kind = first + count - 2;
    const auto single_pipeline = pipeline;
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
    const bool soa = soa_mask == (1u << count) - 1;
    // A mixed run can use AoS even when its first single is SoA.
    if (!soa) pipeline = POSITION3_NORMAL3_UV2;
    // The packet stores its strip count in one byte. Retain the source
    // layout of each member in the other byte of the existing cache field.
    static_assert(MIKUPAN_ROOM_RUN_MAX <= 8);
    const int strips = GET_NUM_MESH(mesh) | (int)(soa_mask << 8);
#else
    const bool soa = type == 0x32;
#endif
    const int color = soa ? 3 : 2;
    auto *entry = MikuPan_MeshCache_Lookup(mesh, sgd_top_addr, pipeline, kind);
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
    if (!entry || entry->preset_vertices != v || entry->preset_type != type ||
        entry->preset_strips != strips || entry->preset_count != v->VUVNDesc.sNumVertex)
#else
    if (!entry || entry->preset_vertices != v)
#endif
    {
        // A retry can already be resident as the first single draw followed
        // by a shorter run. Keep that partition until the cache entry expires.
        if (MikuPan_MeshCache_Lookup(mesh, sgd_top_addr, single_pipeline,
                receiver ? MIKUPAN_MESHCACHE_KIND_RECEIVER : MIKUPAN_MESHCACHE_KIND_MAIN))
            return 0;
        entry = MikuPan_MeshCache_FindRunForRelight(mesh, sgd_top_addr, pipeline,
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
                    v, v->VUVNDesc.sNumVertex, type, strips, kind);
#else
                    v, v->VUVNDesc.sNumVertex, type, GET_NUM_MESH(mesh), kind);
#endif
        int n, indices;
        if (!StageRoomRun(nodes, count, soa, entry != nullptr, n, indices)) return 0;
        auto &src = g_mesh_buffers_0x32;
        if (entry)
        {
#ifdef MIKUPAN_VITA_PACKED_PRESETS
            if (!MikuPan_MeshCache_RelightPreset(entry, entry->num_vbos - 1, n * 12, src.colors))
#else
            if (!MikuPan_MeshCache_RelightPreset(entry, color, n * 12, src.colors))
#endif
            {
                MikuPan_MeshCache_DiscardFailedRun(entry);
                return 0;
            }
            MikuPan_PerfMeshCacheHit();
        }
        else
        {
            MikuPan_PerfMeshCacheMissNew();
#ifdef MIKUPAN_VITA_PACKED_PRESETS
            entry = TryPackedPreset(mesh, pipeline, kind, src.positions, n, n, indices, soa);
            if (!entry)
#endif
            {
                entry = MikuPan_MeshCache_Insert(mesh, sgd_top_addr, pipeline, kind);
                if (!entry) return 0;
                MikuPan_MeshCache_UploadVbo(entry, 0, n * (soa ? 12 : 24), src.positions);
                if (soa) MikuPan_MeshCache_UploadVbo(entry, 1, n * 12, src.normals);
                MikuPan_MeshCache_UploadVbo(entry, color - 1, n * 8, src.uvs);
                MikuPan_MeshCache_UploadVbo(entry, color, n * 12, src.colors);
                MikuPan_MeshCache_UploadIbo(entry, indices * 4, src.indices);
                if (!entry->vao)
                {
                    MikuPan_MeshCache_DiscardFailedRun(entry);
                    return 0;
                }
            }
            entry->preset_vertices = v;
            entry->preset_count = v->VUVNDesc.sNumVertex;
            entry->preset_color_bytes = n * 12;
            entry->preset_type = type;
#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS
            entry->preset_strips = strips;
#else
            entry->preset_strips = GET_NUM_MESH(mesh);
#endif
            entry->index_count = indices;
        }
    }
    else MikuPan_PerfMeshCacheHit();
    if (crossed_material_out) *crossed_material_out = crossed_material;
    if (entry_out) *entry_out = entry;
    if (draw)
    {
        if (receiver)
            MikuPan_ShadowDebugRecordReceiverDraw(type, entry->index_count);
        MikuPan_BindVAO(entry->vao);
        MikuPan_PerfDrawCall();
        MikuPan_TimedDrawElements(GL_TRIANGLES, entry->index_count, GL_UNSIGNED_INT, nullptr);
    }
    return count - 1;
}
#endif

void MikuPan_RenderMeshType0x32(SGDPROCUNITHEADER *pVUVN, SGDPROCUNITHEADER *pPUHead)
{
    MikuPan_RenderPresetNode(pVUVN, pPUHead, nullptr);
}

void MikuPan_RenderPresetNode(SGDPROCUNITHEADER *pVUVN, SGDPROCUNITHEADER *pPUHead, int *remaining)
{
#ifdef MIKUPAN_VITA_MESH_REFRESH
    if (remaining && *remaining)
    {
        --*remaining;
        return;
    }
#else
    (void)remaining;
#endif
    MIKUPAN_PERF_SCOPE(PERF_SECT_MESH_RENDER);
    MikuPan_VitaSectionLeafScope vita_sect_mesh_3d(MIKUPAN_VITA_SECT_MESH_3D);

    char mesh_type = GET_MESH_TYPE(pPUHead);

    if (pPUHead->VUMeshDesc.MeshType.TEX == 0)
    {
        return;
    }

    if (mesh_type != 0x12 && mesh_type != 0x10 && mesh_type != 0x32)
    {
        return;
    }

    if (!MikuPan_IsShadowPassActive())
    {
        if (((mesh_type == 0x12) && !MikuPan_IsMesh0x12Rendering()) || ((mesh_type == 0x10) && !MikuPan_IsMesh0x10Rendering()) ||
            (mesh_type == 0x32 && !MikuPan_IsMesh0x32Rendering()))
        {
            return;
        }
    }

    if (MikuPan_ShouldSkipFullyTransparentMaterialMesh())
    {
        return;
    }

    int per_type_sect = (mesh_type == 0x32) ? PERF_SECT_MESH_0x32 :
                        (mesh_type == 0x12) ? PERF_SECT_MESH_0x12 :
                                              PERF_SECT_MESH_0x10;

    MIKUPAN_PERF_SCOPE(per_type_sect);

    int cache_on   = MikuPan_CanUseMeshCacheForCurrentPass();
    const int cache_kind = MikuPan_CurrentPassCacheKind();

#ifdef MIKUPAN_VITA_MESH_REFRESH
    if (MikuPan_PresetFastCacheEligible(cache_on, remaining))
    {
        MikuPan_PresetFastCacheSlot *fast =
            MikuPan_PresetFastCacheHit(pPUHead, cache_kind);
        if (fast != NULL)
        {
            const bool draw = MikuPan_PrepareMeshDraw(MESH_0x12_SHADER, fast->texture_slot);
            MikuPan_MeshCache_Touch(fast->entry);
            *remaining = fast->skip_count;
            if (draw)
            {
                if (MikuPan_IsShadowReceiverPassActive())
                    MikuPan_ShadowDebugRecordReceiverDraw(mesh_type, fast->entry->index_count);
                MikuPan_BindVAO(fast->entry->vao);
                MikuPan_PerfDrawCall();
                MikuPan_TimedDrawElements(GL_TRIANGLES, fast->entry->index_count,
                                          GL_UNSIGNED_INT, nullptr);
            }
            MikuPan_PerfMeshCacheHit();
            return;
        }
    }
#endif

    SGDPROCUNITDATA *pProcData = (SGDPROCUNITDATA *) &pPUHead[1];

    sceGsTex0 *mesh_tex_reg = (sceGsTex0 *) ((int64_t) pProcData + 0x28);

    SGDVUMESHSTDATA *sgdMeshData = (SGDVUMESHSTDATA *)((int64_t) pProcData + (pProcData->VUMeshData_Preset.sOffsetToST - 1) * 4);
    _SGDVUMESHCOLORDATA *pVMCD = (_SGDVUMESHCOLORDATA*) (&pPUHead->pNext + pProcData->VUMeshData_Preset.sOffsetToPrim);

    enum MikuPan_PipelineType desired_pipeline =
        (mesh_type == 0x32) ? POSITION3_NORMAL3_UV2_SOA : POSITION3_NORMAL3_UV2;

    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(desired_pipeline);
    const int uv_buf_idx    = (mesh_type == 0x32) ? 2 : 1;
    const int color_buf_idx = (mesh_type == 0x32) ? 3 : 2;
    const int uv_stride    = pipeline->buffers[uv_buf_idx].attributes[0].stride;
    const int color_stride = pipeline->buffers[color_buf_idx].attributes[0].stride;

    const void *texture_slot = (int64_t)mesh_tex_reg < (int64_t)pVMCD ? mesh_tex_reg : nullptr;
    const bool draw = MikuPan_PrepareMeshDraw(MESH_0x12_SHADER, texture_slot);
    Uint64 _t;

    /// ── Cache fast path ──
    /// Preset geometry is static. Baked vertex colours are regenerated
    /// on the CPU by the scene lighting passes, including monochrome changes.
    MikuPan_MeshCacheEntry *cache_entry = NULL;
#ifdef MIKUPAN_VITA_MESH_REFRESH
    if (remaining && cache_on && (cache_kind == MIKUPAN_MESHCACHE_KIND_MAIN ||
                                  cache_kind == MIKUPAN_MESHCACHE_KIND_RECEIVER))
    {
        bool crossed_material = false;
        MikuPan_MeshCacheEntry *run_entry = NULL;
        *remaining = TryRoomRun(pVUVN, pPUHead, mesh_type, desired_pipeline, draw,
                                &crossed_material, &run_entry);
        if (*remaining)
        {
            if (MikuPan_PresetFastCacheEligible(cache_on, remaining))
            {
                MikuPan_PresetFastCacheStore(pPUHead, cache_kind, run_entry,
                                             texture_slot, *remaining, crossed_material);
            }
            return;
        }
    }
#endif
    if (cache_on)
    {
        cache_entry = MikuPan_MeshCache_Lookup(pPUHead, sgd_top_addr, desired_pipeline, cache_kind);
#ifdef MIKUPAN_VITA_MESH_REFRESH
        if (!cache_entry)
        {
            cache_entry = MikuPan_MeshCache_FindRunForRelight(pPUHead, sgd_top_addr, desired_pipeline,
                pVUVN, pVUVN->VUVNDesc.sNumVertex, mesh_type, GET_NUM_MESH(pPUHead), cache_kind);
#ifdef MIKUPAN_VITA_PACKED_PRESETS
            if (cache_entry && !RelightPreset(cache_entry, pPUHead, pVMCD, cache_entry->num_vbos - 1, color_stride))
#else
            if (cache_entry && !RelightPreset(cache_entry, pPUHead, pVMCD, color_buf_idx, color_stride))
#endif
                cache_entry = NULL;
        }
#endif
        if (cache_entry != NULL)
        {
#ifdef MIKUPAN_VITA_MESH_REFRESH
            if (MikuPan_PresetFastCacheEligible(cache_on, remaining))
            {
                MikuPan_PresetFastCacheStore(pPUHead, cache_kind, cache_entry,
                                             texture_slot, 0, false);
            }
#endif
            if (!draw)
            {
                MikuPan_PerfMeshCacheHit();
                return;
            }
            _t = MikuPan_PerfBegin();
            MikuPan_BindVAO(cache_entry->vao);
            MikuPan_PerfEnd(PERF_SECT_SC_VAO, _t);

            MikuPan_PerfDrawCall();
            MikuPan_TimedDrawElements(MikuPan_GetMeshRenderMode(),
                                      cache_entry->index_count, GL_UNSIGNED_INT, (void *)0);

            if (!MikuPan_IsShadowPassActive() &&
                !MikuPan_IsShadowReceiverPassActive() &&
                MikuPan_IsNormalsRendering())
            {
                MikuPan_SetCurrentShaderProgram(NORMALS_0x12_SHADER);
                MikuPan_TimedDrawElements(GL_TRIANGLES, cache_entry->index_count,
                                          GL_UNSIGNED_INT, (void *)0);
            }

            MikuPan_PerfMeshCacheHit();
            return;
        }

        MikuPan_PerfMeshCacheMissNew();
#ifndef MIKUPAN_VITA_PACKED_PRESETS
        cache_entry = MikuPan_MeshCache_Insert(pPUHead, sgd_top_addr, desired_pipeline, cache_kind);
        if (cache_entry == NULL)
        {
            // Could not allocate cache-owned buffers even after LRU eviction;
            // fall back to the shared streaming VAO for this draw.
            cache_on = 0;
            _t = MikuPan_PerfBegin();
            MikuPan_BindVAO(pipeline->vao);
            MikuPan_PerfEnd(PERF_SECT_SC_VAO, _t);
        }
#endif
    }
    else
    {
        /// Cache disabled — use the shared streaming VAO so the upload phase
        /// targets the per-frame DYNAMIC buffers (the A/B-comparison baseline).
        _t = MikuPan_PerfBegin();
        MikuPan_BindVAO(pipeline->vao);
        MikuPan_PerfEnd(PERF_SECT_SC_VAO, _t);
    }

    // ── Vertex source ──
    // Packed 0x32 data stores normal triplets followed by vertex triplets
    // after the fixed ten-word header. The payload is a separate array.
    const unsigned char *payload = (const unsigned char *)&pVUVN[1] + offsetof(SGDVUVNDATA_PRESET, avt2);
    const GLfloat *preset_normals = (const GLfloat *)payload;
    const GLfloat *vertices = NULL;
    if (mesh_type == 0x32)
    {
        vertices = preset_normals + pVUVN->VUVNDesc.sNumNormal * 3;
        memcpy(g_mesh_buffers_0x32.positions, vertices, (size_t)pVUVN->VUVNDesc.sNumVertex * 3 * sizeof(float));
    }
    else /* 0x12 / 0x10 */
    {
        vertices = (float *)&(((int *)pVUVN)[14]);
        if (!cache_on)
        {
            size_t byte_size = pVUVN->VUVNDesc.sNumVertex * pipeline->buffers[0].attributes[0].stride;
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id, (GLsizeiptr)byte_size, vertices);
        }
    }

    // ── Build CPU staging buffers (UVs, colors, normals (SoA), indices) ──
    int vertex_offset = 0;
    int index_write_offset = 0;

    for (int i = 0; i < GET_NUM_MESH(pPUHead); i++)
    {
        pVMCD = (_SGDVUMESHCOLORDATA *) MikuPan_GetNextUnpackAddr((u_int *) pVMCD);
        int vertex_count = pVMCD->VifUnpack.NUM;

        if (pPUHead->VUMeshDesc.MeshType.TEX == 1)
        {
            MikuPan_FixUV((float*)&sgdMeshData->astData, vertex_count);
        }

        if (pPUHead->VUMeshDesc.MeshType.PRE == 1)
        {
            MikuPan_FixColors((float*)&pVMCD->avColor, vertex_count);
        }

        index_write_offset += MikuPan_SetTriangleIndex(g_mesh_buffers_0x32.indices, vertex_count, vertex_offset, index_write_offset);

        memcpy((char *)g_mesh_buffers_0x32.uvs + vertex_offset * uv_stride, sgdMeshData->astData, (size_t)vertex_count * uv_stride);
        memcpy((char *)g_mesh_buffers_0x32.colors + vertex_offset * color_stride, pVMCD->avColor, (size_t)vertex_count * color_stride);

        if (mesh_type == 0x32)
        {
            // Per-submesh normal: tight contiguous fill (compiler auto-vectorizes).
            const GLfloat *normals = preset_normals + i * 3;
            const float n0 = normals[0], n1 = normals[1], n2 = normals[2];
            float *ndst = g_mesh_buffers_0x32.normals + vertex_offset * 3;

            for (int j = 0; j < vertex_count; j++)
            {
                ndst[j * 3 + 0] = n0;
                ndst[j * 3 + 1] = n1;
                ndst[j * 3 + 2] = n2;
            }
        }

        vertex_offset += vertex_count;
        sgdMeshData = (SGDVUMESHSTDATA *) &sgdMeshData->astData[vertex_count];
        pVMCD = (_SGDVUMESHCOLORDATA *) &pVMCD->avColor[vertex_count];
    }

    const int N = vertex_offset;
    const int pos_stride = pipeline->buffers[0].attributes[0].stride;
#ifdef MIKUPAN_VITA_PACKED_PRESETS
    // Keep the original 0x32 staging copy bounded by the declared length.
    // The compact layout also requires a matching sum over all strips.
    if (cache_on)
    {
        const bool soa = desired_pipeline == POSITION3_NORMAL3_UV2_SOA;
        cache_entry = TryPackedPreset(pPUHead, desired_pipeline, cache_kind,
                        soa ? g_mesh_buffers_0x32.positions : vertices, pVUVN->VUVNDesc.sNumVertex,
                        N, index_write_offset, soa);
        if (!cache_entry)
            cache_entry = MikuPan_MeshCache_Insert(pPUHead, sgd_top_addr, desired_pipeline, cache_kind);
    }
    if (cache_entry && cache_entry->num_vbos != 2)
#else
    if (cache_on)
#endif
    {
        if (desired_pipeline == POSITION3_NORMAL3_UV2_SOA)
        {
            MikuPan_MeshCache_UploadVbo(cache_entry, 0, (long long)(N * pos_stride), g_mesh_buffers_0x32.positions);
            MikuPan_MeshCache_UploadVbo(cache_entry, 1, (long long)(N * pipeline->buffers[1].attributes[0].stride), g_mesh_buffers_0x32.normals);
            MikuPan_MeshCache_UploadVbo(cache_entry, 2, (long long)(N * pipeline->buffers[2].attributes[0].stride), g_mesh_buffers_0x32.uvs);
        }
        else
        {
            /// 0x12 / 0x10: pos+norm AoS in buffer 0, UVs in 1, colors in 2.
            MikuPan_MeshCache_UploadVbo(cache_entry, 0, (long long)(pVUVN->VUVNDesc.sNumVertex * pos_stride), vertices);
            MikuPan_MeshCache_UploadVbo(cache_entry, 1, (long long)(N * uv_stride),    g_mesh_buffers_0x32.uvs);
        }
        // This buffer is static until invalidation. It never needs a
        // per-frame stream hash, even for the non-interleaved layout.
        MikuPan_MeshCache_UploadVbo(cache_entry, color_buf_idx, (long long)(N * color_stride), g_mesh_buffers_0x32.colors);
        MikuPan_MeshCache_UploadIbo(cache_entry, (long long)(index_write_offset * (int)sizeof(u_int)), g_mesh_buffers_0x32.indices);
#if defined(MIKUPAN_VITA_PACKED_PRESETS) || defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
    }
    // An ordinary upload can fail too. Keep this draw and leave no partial
    // entry or false insertion behind, including after a split run.
    if (cache_on && (!cache_entry || !cache_entry->vao))
    {
        MikuPan_MeshCache_DiscardFailedNewPreset(cache_entry);
        cache_on = 0;
        _t = MikuPan_PerfBegin();
        MikuPan_BindVAO(pipeline->vao);
        MikuPan_PerfEnd(PERF_SECT_SC_VAO, _t);
        if (desired_pipeline != POSITION3_NORMAL3_UV2_SOA)
        {
            size_t bytes = pVUVN->VUVNDesc.sNumVertex * pos_stride;
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id, (GLsizeiptr)bytes, vertices);
        }
    }
    if (cache_on)
    {
#endif

#ifdef MIKUPAN_VITA_MESH_REFRESH
        // Keep the colour data of shadow variants current as well. This
        // also distinguishes every preset from a zero-colour 0x82 mesh.
        {
            cache_entry->preset_vertices = pVUVN;
            cache_entry->preset_count = pVUVN->VUVNDesc.sNumVertex;
            cache_entry->preset_color_bytes = (unsigned int)(N * color_stride);
            cache_entry->preset_type = mesh_type;
            cache_entry->preset_strips = GET_NUM_MESH(pPUHead);
        }
#endif
        cache_entry->index_count = index_write_offset;

        /// Bind the freshly-populated VAO. The bind-cache shadow was reset by
        _t = MikuPan_PerfBegin();
        MikuPan_BindVAO(cache_entry->vao);
        MikuPan_PerfEnd(PERF_SECT_SC_VAO, _t);
    }
    else
    {
        if (desired_pipeline == POSITION3_NORMAL3_UV2_SOA)
        {
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id, (GLsizeiptr)(N * pos_stride), g_mesh_buffers_0x32.positions);
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[1].id, (GLsizeiptr)(N * pipeline->buffers[1].attributes[0].stride), g_mesh_buffers_0x32.normals);
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[2].id, (GLsizeiptr)(N * pipeline->buffers[2].attributes[0].stride), g_mesh_buffers_0x32.uvs);
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[3].id, (GLsizeiptr)(N * pipeline->buffers[3].attributes[0].stride), g_mesh_buffers_0x32.colors);
        }
        else
        {
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[1].id, (GLsizeiptr)(N * uv_stride),    g_mesh_buffers_0x32.uvs);
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[2].id, (GLsizeiptr)(N * color_stride), g_mesh_buffers_0x32.colors);
        }
        MikuPan_StreamUploadFull(GL_ELEMENT_ARRAY_BUFFER, pipeline->ibo, (GLsizeiptr)(index_write_offset * (int)sizeof(u_int)), g_mesh_buffers_0x32.indices);
    }

    if (!draw)
        return;

    if (MikuPan_IsShadowPassActive())
    {
        MikuPan_ShadowDebugRecordCasterDraw(mesh_type, index_write_offset);
    }
    else if (MikuPan_IsShadowReceiverPassActive())
    {
        MikuPan_ShadowDebugRecordReceiverDraw(mesh_type, index_write_offset);
    }

    MikuPan_PerfDrawCall();
    MikuPan_TimedDrawElements(MikuPan_GetMeshRenderMode(), index_write_offset, GL_UNSIGNED_INT, (void *)0);

    if (!MikuPan_IsShadowPassActive() &&
        !MikuPan_IsShadowReceiverPassActive() &&
        MikuPan_IsNormalsRendering())
    {
        MikuPan_SetCurrentShaderProgram(NORMALS_0x12_SHADER);
        MikuPan_TimedDrawElements(GL_TRIANGLES, index_write_offset, GL_UNSIGNED_INT, (void *)0);
    }
}

static void DrawPreparedSilhouette(const float *positions, int vertices, int indices, int type,
                                   sceVu0FVECTOR *local_to_world)
{
    auto *pipeline = MikuPan_GetPipelineInfo(SHADOW_POSITION4);
    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(SHADOW_SILHOUETTE_SHADER);
    MikuPan_SetMeshRenderStateForCurrentPass();
    if (local_to_world)
        MikuPan_SetModelTransformMatrix(local_to_world);
    else
        MikuPan_SetWorldSpaceModelTransform();
    MikuPan_BindVAO(pipeline->vao);
    MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
        (GLsizeiptr)vertices * pipeline->buffers[0].attributes[0].stride, positions);
    MikuPan_StreamUploadFull(GL_ELEMENT_ARRAY_BUFFER, pipeline->ibo,
        (GLsizeiptr)indices * sizeof(unsigned int), g_mesh_buffers_0x82.indices);
    MikuPan_ShadowDebugRecordCasterDraw(type, indices);
    MikuPan_PerfDrawCall();
    MikuPan_TimedDrawElements(MikuPan_GetMeshRenderMode(), indices, GL_UNSIGNED_INT, (void *)0);
}

#if MIKUPAN_VITA_HARDWARE
// Batch only within a coordinate block and a single transform. Reuse
// the idle colour stream, leaving persistent rigid UV staging untouched.
static bool batch_silhouettes;
static sceVu0FVECTOR *silhouette_transform;
static int silhouette_vertices, silhouette_indices, silhouette_type;

void MikuPan_FlushShadowSilhouettes()
{
    if (!silhouette_indices) return;
    DrawPreparedSilhouette(g_mesh_buffers_0x82.colors, silhouette_vertices,
                           silhouette_indices, silhouette_type, silhouette_transform);
    silhouette_vertices = silhouette_indices = 0;
}

void MikuPan_SetShadowSilhouetteBatch(bool enabled)
{
    MikuPan_FlushShadowSilhouettes();
    batch_silhouettes = enabled;
}
#endif

/*
 * Draw a shadow caster from SetVUVNDataShadowModel's compact vec4 positions.
 * Regular mesh pipelines include normal/UV/color strides; using them here
 * skips vertices and produces unstable silhouettes.
 */
void MikuPan_RenderShadowSilhouettePrepared(unsigned int *pVUVN,
                                            unsigned int *pPUHead,
                                            const float *shadow_positions,
                                            sceVu0FVECTOR *local_to_world)
{
    MIKUPAN_PERF_SCOPE(PERF_SECT_MESH_RENDER);

    if (!MikuPan_IsShadowPassActive() || !EnsureCharacterScratch(true))
    {
        return;
    }

    SGDVUMESHPOINTNUM* pMeshInfo = (SGDVUMESHPOINTNUM*) &((unsigned int*) pPUHead)[6];
    VUVN_PRIM *v = ((VUVN_PRIM *) &((int *) pVUVN)[2]);

    const int num_mesh = (int) GET_NUM_MESH(pPUHead);
    const int vnum     = (int) v->vnum;
    const int mesh_type = (int) GET_MESH_TYPE(pPUHead);

    /* Header sanity — bail (logged once) rather than trust a bad parse. */
    if (shadow_positions == NULL ||
        num_mesh <= 0 || num_mesh > 256 ||
        vnum <= 0 || vnum > MIKUPAN_MESH_BUFFER_CAPACITY)
    {
        static int logged = 0;
        if (!logged)
        {
            logged = 1;
            info_log("Shadow silhouette skipped: mtype=0x%x pos=%p num_mesh=%d vnum=%d",
                     mesh_type, (const void *)shadow_positions, num_mesh, vnum);
        }
        return;
    }

    int base_vertex = 0, base_index = 0;
#if MIKUPAN_VITA_HARDWARE
    constexpr int capacity = MIKUPAN_MESH_BUFFER_CAPACITY / 4;
    static_assert(capacity * 3 <= MIKUPAN_MESH_BUFFER_CAPACITY);
    const bool stage = batch_silhouettes && vnum <= capacity;
    if (!stage || mesh_type != silhouette_type || local_to_world != silhouette_transform ||
        vnum > capacity - silhouette_vertices)
        MikuPan_FlushShadowSilhouettes();
    base_vertex = silhouette_vertices;
    base_index = silhouette_indices;
#endif

    /* Build positions-only triangle indices from each submesh's strip. */
    int vertex_offset = 0;
    int index_write_offset = 0;
    for (int i = 0; i < num_mesh; i++)
    {
        int vertex_count = (int) pMeshInfo[i].uiPointNum;
        if (vertex_count == 0) continue;

        if (vertex_count < 3 ||
            vertex_offset + vertex_count > vnum ||
            (long long) index_write_offset + (long long) (vertex_count - 2) * 3 >
                (long long) MIKUPAN_MESH_BUFFER_CAPACITY)
        {
            static int logged = 0;
            if (!logged)
            {
                logged = 1;
                info_log("Shadow silhouette skipped: mtype=0x%x submesh %d count=%d off=%d vnum=%d",
                         mesh_type, i, vertex_count, vertex_offset, vnum);
            }
            return;
        }

        index_write_offset += MikuPan_SetTriangleIndex(
            g_mesh_buffers_0x82.indices, vertex_count, base_vertex + vertex_offset,
            base_index + index_write_offset);
        vertex_offset += vertex_count;
    }

    /* One-time layout diagnostic: if vertex_offset (sum of submesh strip lengths)
     * is much less than vnum, the per-submesh counts / mesh count are being
     * under-read and most of the geometry is missing (thin-sliver silhouette).
     * v->nnum / vif_size / vtype tell us the true vertex format. */
    {
        static int diag_count = 0;
        if (diag_count < 6)
        {
            diag_count++;
            info_log("Shadow silhouette diag: mtype=0x%x num_mesh=%d vnum=%d nnum=%d vif_size=%d vtype=%d sum_counts=%d tris=%d first_counts=[%d,%d,%d,%d]",
                     mesh_type, num_mesh, vnum, (int) v->nnum,
                     (int) v->vif_size, (int) v->vtype,
                     vertex_offset, index_write_offset / 3,
                     num_mesh > 0 ? (int) pMeshInfo[0].uiPointNum : -1,
                     num_mesh > 1 ? (int) pMeshInfo[1].uiPointNum : -1,
                     num_mesh > 2 ? (int) pMeshInfo[2].uiPointNum : -1,
                     num_mesh > 3 ? (int) pMeshInfo[3].uiPointNum : -1);
        }
    }

    if (index_write_offset <= 0)
    {
        return;
    }

#if MIKUPAN_VITA_HARDWARE
    if (stage)
    {
        // Commit only after every strip validates. A rejected packet may
        // have written indices past the tail, never inside the live run.
        memcpy(g_mesh_buffers_0x82.colors + base_vertex * 4, shadow_positions,
               vertex_offset * sizeof(float[4]));
        silhouette_type = mesh_type;
        silhouette_transform = local_to_world;
        silhouette_vertices += vertex_offset;
        silhouette_indices += index_write_offset;
        return;
    }
#endif
    DrawPreparedSilhouette(shadow_positions, vnum, index_write_offset, mesh_type, local_to_world);
}

/*
 * 0x80 uses the same inline VUVN position/normal block as 0x82, but has no
 * ST/texture payload. For the shadow map we only need positions and topology,
 * so reuse avt2 and avoid the 0x82 UV parser entirely.
 */
void MikuPan_RenderShadowSilhouette0x80(unsigned int *pVUVN,
                                        unsigned int *pPUHead)
{
    MIKUPAN_PERF_SCOPE(PERF_SECT_MESH_RENDER);

    if (!MikuPan_IsShadowPassActive() || !EnsureCharacterScratch(true))
    {
        return;
    }

    SGDVUVNDATA_PRESET *pVUVNData = (SGDVUVNDATA_PRESET *) &(((SGDPROCUNITHEADER *) pVUVN)[1]);
    SGDVUMESHPOINTNUM* pMeshInfo = (SGDVUMESHPOINTNUM*) &((unsigned int*) pPUHead)[6];
    VUVN_PRIM *v = ((VUVN_PRIM *) &((int *) pVUVN)[2]);

    const int num_mesh = (int) GET_NUM_MESH(pPUHead);
    const int vnum = (int) v->vnum;
    const int mesh_type = (int) GET_MESH_TYPE(pPUHead);

    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(POSITION3_NORMAL3_UV2);
    const int pos_stride = pipeline->buffers[0].attributes[0].stride;

    if (num_mesh <= 0 || num_mesh > 256 ||
        vnum <= 0 || vnum > MIKUPAN_MESH_BUFFER_CAPACITY)
    {
        static int logged = 0;
        if (!logged)
        {
            logged = 1;
            info_log("Shadow 0x80 silhouette skipped: mtype=0x%x num_mesh=%d vnum=%d",
                     mesh_type, num_mesh, vnum);
        }
        return;
    }

    /// Per-draw state (shader + render state) is outside the geometry cache and
    /// must run on every draw — set it before the cache fast path.
    MikuPan_FlushTexturedSpriteBatch();
    MikuPan_SetCurrentShaderProgram(SHADOW_SILHOUETTE_SHADER);
    MikuPan_SetMeshRenderStateForCurrentPass();

    /// ── Cache fast path ──
    /// 0x80 casters are static map geometry (fences, stairs); their positions
    /// (avt2) and strip topology never change for the life of the loaded SGD.
    /// Cache the position VBO + IBO + VAO once, then steady-state draws collapse
    /// to bind + glDrawElements — no index rebuild, no per-frame GPU upload.
    int cache_on = MikuPan_CanUseMeshCacheForCurrentPass();
    MikuPan_MeshCacheEntry *cache_entry = NULL;

    if (cache_on)
    {
        cache_entry = MikuPan_MeshCache_Lookup(pPUHead, sgd_top_addr, POSITION3_NORMAL3_UV2,
                                               MIKUPAN_MESHCACHE_KIND_CASTER);
        if (cache_entry != NULL)
        {
            MikuPan_BindVAO(cache_entry->vao);
            MikuPan_ShadowDebugRecordCasterDraw(mesh_type, cache_entry->index_count);
            MikuPan_PerfDrawCall();
            MikuPan_TimedDrawElements(GL_TRIANGLES,
                                      cache_entry->index_count, GL_UNSIGNED_INT, (void *) 0);
            MikuPan_PerfMeshCacheHit();
            return;
        }

        MikuPan_PerfMeshCacheMissNew();
        cache_entry = MikuPan_MeshCache_Insert(pPUHead, sgd_top_addr,
                                               POSITION3_NORMAL3_UV2,
                                               MIKUPAN_MESHCACHE_KIND_CASTER);
        if (cache_entry == NULL)
        {
            cache_on = 0;
            MikuPan_BindVAO(pipeline->vao);
        }
    }
    else
    {
        MikuPan_BindVAO(pipeline->vao);
    }

    int vertex_offset = 0;
    int index_write_offset = 0;
    for (int i = 0; i < num_mesh; i++)
    {
        int vertex_count = (int) pMeshInfo[i].uiPointNum;
        if (vertex_count == 0) continue;

        if (vertex_count < 3 ||
            vertex_offset + vertex_count > vnum ||
            (long long) index_write_offset + (long long) (vertex_count - 2) * 3 >
                (long long) MIKUPAN_MESH_BUFFER_CAPACITY)
        {
            static int logged = 0;
            if (!logged)
            {
                logged = 1;
                info_log("Shadow 0x80 silhouette skipped: mtype=0x%x submesh %d count=%d off=%d vnum=%d",
                         mesh_type, i, vertex_count, vertex_offset, vnum);
            }
            return;
        }

        index_write_offset += MikuPan_SetTriangleIndex(
            g_mesh_buffers_0x82.indices, vertex_count, vertex_offset, index_write_offset);
        vertex_offset += vertex_count;
    }

    if (index_write_offset <= 0)
    {
        return;
    }

    if (cache_on)
    {
        MikuPan_MeshCache_UploadVbo(cache_entry, 0,
            (long long) ((long long) vnum * pos_stride), pVUVNData->avt2);
        MikuPan_MeshCache_UploadIbo(cache_entry,
            (long long) ((long long) index_write_offset * (int) sizeof(unsigned int)),
            g_mesh_buffers_0x82.indices);
        cache_entry->index_count = index_write_offset;
        MikuPan_BindVAO(cache_entry->vao);
    }
    else
    {
        MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
            (GLsizeiptr) ((long long) vnum * pos_stride), pVUVNData->avt2);
        MikuPan_StreamUploadFull(GL_ELEMENT_ARRAY_BUFFER, pipeline->ibo,
            (GLsizeiptr) ((long long) index_write_offset * (int) sizeof(unsigned int)),
            g_mesh_buffers_0x82.indices);
    }

    MikuPan_ShadowDebugRecordCasterDraw(mesh_type, index_write_offset);

    MikuPan_PerfDrawCall();
    MikuPan_TimedDrawElements(GL_TRIANGLES,
                              index_write_offset, GL_UNSIGNED_INT, (void *) 0);
}

#ifdef MIKUPAN_VITA_MESH_REFRESH
// A group never crosses a material change, transform, texture upload or
// the end of the current block.
static const unsigned char *CharacterTexture(const SGDPROCUNITHEADER *m)
{
    return (const unsigned char *)(m + 1) + 0x18;
}

static int CharacterVertexCount(const SGDPROCUNITHEADER *v)
{
    return ((const VUVN_PRIM *)((const u_int *)v + 2))->vnum;
}

// Validate all strip lengths before fixing the first UV in place.
static bool CharacterStrips(const RoomNode *nodes, int count, int &index_count)
{
    index_count = 0;
    for (int j = 0; j < count; ++j)
    {
        const auto *mesh = nodes[j].mesh;
        int n = CharacterVertexCount(nodes[j].v);
        const int strips = GET_NUM_MESH(mesh);
        if (strips <= 0 || mesh->pNext < int(4 * sizeof(*mesh) +
            strips * sizeof(SGDVUMESHPOINTNUM) + offsetof(SGDVUMESHSTREGSET, auiVifCode) + 12))
            return false;
        const auto *info = (const SGDVUMESHPOINTNUM *)(mesh + 4);
        const auto *reg = (const SGDVUMESHSTREGSET *)(info + strips);
        const auto *st = (const SGDVUMESHSTDATA *)&reg->auiVifCode[3];
        const auto *end = (const unsigned char *)mesh + mesh->pNext;
        for (int i = 0; i < strips; ++i)
        {
            const int k = info[i].uiPointNum;
            if (k < 3 || k > n ||
                end - (const unsigned char *)st < (ptrdiff_t)(offsetof(SGDVUMESHSTDATA, astData) + k * 8))
                return false;
            st = (const SGDVUMESHSTDATA *)&st->astData[k];
            index_count += 3 * (k - 2);
            n -= k;
        }
        if (n) return false;
    }
    return index_count > 0;
}

#ifdef MIKUPAN_VITA_INDEX_ACTORS
static void StageCharacterStrips(const RoomNode *nodes, int count, float *uvs, int *indices,
                                 int *preview = nullptr)
#else
static void StageCharacterStrips(const RoomNode *nodes, int count, float *uvs, int *indices)
#endif
{
    int offset = 0, pos = 0;
    for (int j = 0; j < count; ++j)
    {
        auto *mesh = nodes[j].mesh;
        const int strips = GET_NUM_MESH(mesh);
        auto *info = (SGDVUMESHPOINTNUM *)(mesh + 4);
        auto *reg = (SGDVUMESHSTREGSET *)(info + strips);
        auto *st = (SGDVUMESHSTDATA *)&reg->auiVifCode[3];
        for (int i = 0; i < strips; ++i)
        {
            const int k = info[i].uiPointNum;
#ifdef MIKUPAN_VITA_INDEX_ACTORS
            if (preview)
            {
                *preview++ = k;
                memcpy(uvs + offset * 2, st->astData, k * 8);
                MikuPan_FixUV(uvs + offset * 2, k);
                st = (SGDVUMESHSTDATA *)&st->astData[k];
                offset += k;
                continue;
            }
#endif
            MikuPan_FixUV((float *)st->astData, k);
            memcpy(uvs + offset * 2, st->astData, k * 8);
            pos += MikuPan_SetTriangleIndex(indices, k, offset, pos);
            st = (SGDVUMESHSTDATA *)&st->astData[k];
            offset += k;
        }
    }
}

static constexpr int kCharacterRunLimit = 2048;
#ifdef __vita__
// Keep a few stable 0x2 groups in the unused end of the existing UV
// scratch. The low 2 * 2048 floats remain available to single retries,
// followed by the normal 8 * 2048 staging area. No GPU memory is read.
static constexpr int kRigidBegin = 10 * kCharacterRunLimit;
struct RigidStage
{
    unsigned long long hash;
    unsigned vbo;
    unsigned short start, count;
};
static RigidStage g_rigid[16];
static unsigned g_rigid_next, g_rigid_cursor;

static RigidStage *AcquireRigidStage(const MikuPan_MeshCacheEntry *e, unsigned n, bool &same)
{
    // A fully hashed stream. A recycled VBO name merely
    // selects a candidate. Its full hash and every byte must still match.
    if (n < 64 || !e->vao || !e->vbo[0] || !e->stream_valid[0] ||
        e->stream_size[0] != n * 32 || e->stream_change_streak[0] > 1 ||
        e->stream_unhashed[0]) return nullptr;
    for (auto &s : g_rigid)
    {
        if (s.vbo != e->vbo[0] || s.count != n) continue;
        same = s.hash == e->stream_hash[0];
        s.vbo = 0;
        return &s;
    }
    static_assert(MIKUPAN_MESH_BUFFER_CAPACITY >= 64 * 1024);
    constexpr unsigned capacity = (64 * 1024 - kRigidBegin) / 8;
    if (g_rigid_cursor + n > capacity) g_rigid_cursor = 0;
    const unsigned start = g_rigid_cursor;
    g_rigid_cursor += n;
    for (auto &s : g_rigid)
        if (s.start < g_rigid_cursor && s.start + s.count > start) s.vbo = 0;
    auto &s = g_rigid[g_rigid_next++ % 16];
    s.vbo = 0;
    s.start = start;
    s.count = n;
    return &s;
}
#endif

#ifdef MIKUPAN_VITA_INDEX_ACTORS
// Vita's memcmp walks aligned words one at a time. Compare 8 pairs in a
// block, overlapping the first block for a short tail. No read extends
// past the last pair, including packets whose length is not a multiple of 8.
static bool SameActorPairs(const unsigned *a, const unsigned *b, int n)
{
    if (n < 8) return !memcmp(a, b, n * 8);
    const unsigned *end = a + 2 * n;
    int step = 2 * (((n - 1) & 7) + 1);
    uint32x4_t diff = vdupq_n_u32(0);
    do
    {
        const auto p = vld1q_u32_x4(a);
        const auto q = vld1q_u32_x4(b);
        const auto lo = vorrq_u32(veorq_u32(p.val[0], q.val[0]), veorq_u32(p.val[1], q.val[1]));
        const auto hi = vorrq_u32(veorq_u32(p.val[2], q.val[2]), veorq_u32(p.val[3], q.val[3]));
        diff = vorrq_u32(diff, vorrq_u32(lo, hi));
        a += step;
        b += step;
        step = 16;
    } while (a != end);
    const auto lanes = vorr_u32(vget_low_u32(diff), vget_high_u32(diff));
    return vget_lane_u32(vpmax_u32(lanes, lanes), 0) == 0;
}

// A compact vertex is keyed by both source offsets and all eight fixed UV
// bytes. Positions, normals and both W lanes are fetched anew on each draw.
// gra3dInitFirst places the weighted lists immediately before both DMA
// buffers. Only accept packets beyond the buffers and lists in that layout.
static bool ActorPackets(const RoomNode *nodes, int count,
                         const MikuPan_IndexedActor *old)
{
    const uintptr_t base = (uintptr_t)ps2_virtual_ram;
    constexpr unsigned ram = 32u * 1024u * 1024u;
    if ((uintptr_t)vertex_buffer != base + VNBufferAddress ||
        (uintptr_t)normal_buffer != base + (VNBufferAddress + OBJ_WRK_ADDRESS) / 2 ||
        vnbuf_size != (OBJ_WRK_ADDRESS - VNBufferAddress) / 32 ||
        (uintptr_t)objworkdbuf[0] != base + OBJ_WRK_ADDRESS ||
        (uintptr_t)objworkdbuf[1] != base + (OBJ_WRK_ADDRESS + PBUF_ADDRESS) / 2 ||
        model_buffer_size != (PBUF_ADDRESS - OBJ_WRK_ADDRESS) / 32) return false;

    int offset = 0;
    for (int j = 0; j < count; ++j)
    {
        const auto *v = nodes[j].v;
        const auto *m = nodes[j].mesh;
        const uintptr_t a = (uintptr_t)v - base;
        const uintptr_t b = (uintptr_t)m - base;
        if (a < PBUF_ADDRESS || a >= b || b >= ram || (unsigned)m->pNext > ram - b)
            return false;
        // A hit preserves the UV and strip data in the cache. Validate the
        // live source mapping in full, even if the VBO name was recycled.
        if (old)
        {
            const int size = CharacterVertexCount(v);
            if (!SameActorPairs(old->source + offset * 2, (const unsigned *)v + 12, size))
                return false;
            offset += size;
        }
    }
    return true;
}

static MikuPan_IndexedActor *IndexActor(const RoomNode *nodes, int count, int n,
                                       MikuPan_MeshCacheEntry *e, float *uvs)
{
    if (n < 64 || !ActorPackets(nodes, count, nullptr)) return nullptr;
    // The index scratch is free until StageCharacterStrips commits the UVs.
    constexpr int limit = kCharacterRunLimit;
    static_assert(7 * limit <= MIKUPAN_MESH_BUFFER_CAPACITY);
    int *table = g_mesh_buffers_0x2.indices;
    int *owner = table + 2 * limit;
    int *map = owner + limit;
    int *lengths = map + limit;
    auto *source = (unsigned *)(lengths + limit);
    int strips = 0, offset = 0;
    for (int j = 0; j < count; ++j)
    {
        const auto *v = nodes[j].v;
        const int nv = CharacterVertexCount(v);
        memcpy(source + offset * 2, (const unsigned *)v + 12, nv * 8);
        offset += nv;
        strips += GET_NUM_MESH(nodes[j].mesh);
    }
    // Preview the sentinel fix on private bytes. Only the normal staging
    // step may change the model, after the first VBO upload has succeeded.
    StageCharacterStrips(nodes, count, uvs, nullptr, lengths);

    constexpr unsigned span = (OBJ_WRK_ADDRESS - VNBufferAddress) / 2;
    constexpr unsigned mask = 2 * limit - 1;
    static_assert(mask == (1u << 12) - 1);
    memset(table, 0, (mask + 1) * sizeof(*table));
    int unique = 0;
    for (int i = 0; i < n; ++i)
    {
        const unsigned p = source[i * 2], q = source[i * 2 + 1];
        if (((p | q) & 15u) || p - VNBufferAddress >= span ||
            q - (VNBufferAddress + span) >= span) return nullptr;

        // Open addressing only locates a candidate. All four words must
        // match, including UV seams, signed zeroes and NaN representations.
        unsigned uv[2];
        memcpy(uv, uvs + i * 2, 8);
        const unsigned key = (p >> 4) + (q << 7) + uv[0] * 33u + uv[1];
        unsigned h = (key * 0x9e3779b9u) >> 20;
        int probes = 0;
        while (table[h])
        {
            const int k = owner[table[h] - 1];
            if (source[k * 2] == p && source[k * 2 + 1] == q &&
                !memcmp(uvs + i * 2, uvs + k * 2, 8)) break;
            if (++probes == 32) return nullptr;
            h = (h + 1) & mask;
        }
        if (!table[h])
        {
            owner[unique] = i;
            table[h] = ++unique;
        }
        map[i] = table[h] - 1;
    }
    if (unique * 4 > n * 3) return nullptr;
    auto *a = MikuPan_MeshCache_AllocateIndexedActor(e, n, unique, strips);
    if (!a) return nullptr;
    memcpy(a->source, source, n * 8);
    for (int i = 0; i < unique; ++i)
    {
        memcpy(a->pairs + 2 * i, source + 2 * owner[i], 8);
        memcpy(a->uvs + 2 * i, uvs + 2 * owner[i], 8);
    }
    for (int i = 0; i < n; ++i) a->map[i] = (unsigned short)map[i];
    for (int i = 0; i < strips; ++i) a->lengths[i] = (unsigned short)lengths[i];
    return a;
}

static __attribute__((noinline)) bool GatherIndexedActor(MikuPan_IndexedActor *a)
{
    MikuPan_SgEnsureVnMaterialized();
    MikuPan_VitaSectionTimer timer(MIKUPAN_VITA_SECT_SV_COPY);
    const unsigned *it = a->pairs, *end = it + 2 * a->count;
    unsigned char *dst = a->pose;
    // A changed prefix proves a new pose. An equal prefix requires
    // comparison of every byte against the last successful upload.
    if (a->resident)
    {
        uint64_t first, previous;
        memcpy(&first, ps2_virtual_ram + it[0], sizeof(first));
        memcpy(&previous, dst, sizeof(previous));
        if (first == previous && !(MikuPan_VitaFinderSkipMask & MIKUPAN_SKIP_ACTOR_GRID))
        {
            // Keep the clean prefix in the private CPU pose. Commit the
            // first unequal pair from registers, then gather just the tail.
            while (it != end)
            {
                const bool pair = end - it >= 4;
                const auto *ram = ps2_virtual_ram;
                const uint8x16x2_t a = {{vld1q_u8(ram + it[0]), vld1q_u8(ram + it[1])}};
                const auto prev = vld1q_u8_x2(dst);
                auto diff = vorrq_u8(veorq_u8(a.val[0], prev.val[0]), veorq_u8(a.val[1], prev.val[1]));
                uint8x16x2_t b{};
                if (pair)
                {
                    b.val[0] = vld1q_u8(ram + it[2]);
                    b.val[1] = vld1q_u8(ram + it[3]);
                    const auto next = vld1q_u8_x2(dst + 32);
                    diff = vorrq_u8(diff, vorrq_u8(veorq_u8(b.val[0], next.val[0]),
                                                   veorq_u8(b.val[1], next.val[1])));
                }
                const auto d = vreinterpretq_u32_u8(diff);
                const auto lanes = vorr_u32(vget_low_u32(d), vget_high_u32(d));
                const bool changed = vget_lane_u32(vpmax_u32(lanes, lanes), 0) != 0;
                if (changed)
                {
                    vst1q_u8_x2(dst, a);
                    if (pair) vst1q_u8_x2(dst + 32, b);
                }
                it += pair ? 4 : 2;
                dst += pair ? 64 : 32;
                if (changed) break;
                if (it == end) return true;
            }
        }
        else if (first == previous)
        {
            uint8x16_t pos = vdupq_n_u8(0), normal = pos;
            const unsigned char *old = dst;
            for (const unsigned *p = it; p != end; p += 2, old += 32)
            {
                const auto prev = vld1q_u8_x2(old);
                pos = vorrq_u8(pos, veorq_u8(prev.val[0], vld1q_u8(ps2_virtual_ram + p[0])));
                normal = vorrq_u8(normal, veorq_u8(prev.val[1], vld1q_u8(ps2_virtual_ram + p[1])));
            }
            const auto d = vreinterpretq_u32_u8(vorrq_u8(pos, normal));
            const auto lanes = vorr_u32(vget_low_u32(d), vget_high_u32(d));
            if (!vget_lane_u32(vpmax_u32(lanes, lanes), 0)) return true;
        }
    }
    // The compact pose is private storage. Group two vertices per store,
    // keeping the four independent RAM loads ahead of the write.
    const unsigned char *base = ps2_virtual_ram;
    for (; end - it >= 4; it += 4, dst += 64)
    {
        const uint8x16x4_t vectors = {{vld1q_u8(base + it[0]), vld1q_u8(base + it[1]),
                                       vld1q_u8(base + it[2]), vld1q_u8(base + it[3])}};
        vst1q_u8_x4(dst, vectors);
    }
    if (it != end)
    {
        const uint8x16x2_t vectors = {{vld1q_u8(ps2_virtual_ram + it[0]),
                                       vld1q_u8(ps2_virtual_ram + it[1])}};
        vst1q_u8_x2(dst, vectors);
    }
    return false;
}

// A changed source table may split any old equivalence class. Use the
// unmodified gather and restore the *cached* UVs and index order. Reading
// live UVs here could change the appearance of an otherwise valid hit.
static void ExpandIndexedActor(MikuPan_MeshCacheEntry *e, float *uvs)
{
    const auto *a = e->actor;
    int *indices = g_mesh_buffers_0x2.indices;
    int offset = 0, pos = 0;
    for (int i = 0; i < a->strips; ++i)
    {
        const int k = a->lengths[i];
        pos += MikuPan_SetTriangleIndex(indices, k, offset, pos);
        offset += k;
    }
    for (int i = 0; i < offset; ++i)
        memcpy(uvs + 2 * i, a->uvs + 2 * a->map[i], 8);
    const unsigned int before = MikuPan_MeshCache_GetInsertCount();
    MikuPan_MeshCache_UploadVbo(e, 1, offset * 8, uvs);
    MikuPan_MeshCache_UploadIbo(e, pos * 4, indices);
    MikuPan_MeshCache_EndRunReplacement(before);
    MikuPan_MeshCache_ReleaseIndexedActor(e);
}
#endif

/// True while a backend that indexes a fixed bone palette (GXM) is skinning in
/// the vertex stage for the pass being drawn. Only such backends set a bone cap,
/// so desktop behaviour is unchanged.
static inline bool MikuPan_VertexStageSkinningActive(void)
{
    return MikuPan_GpuSkinMaxBones() > 0 &&
           MikuPan_GpuSkinningEnabled() != 0 &&
           !MikuPan_IsShadowPassActive() &&
           !MikuPan_IsShadowReceiverPassActive() &&
           !MikuPan_IsMirrorReflectionPass();
}

u_int *MikuPan_TryCharacterRun(u_int *vuvn, u_int *first, bool post)
{
    const int type = ((const unsigned char *)first)[13];
    const bool fixed = type == 0x82;
    if ((post ? (type != 0xA && type != 0x2) : (type != 2 && !fixed)) ||
        !vuvn) return nullptr;
    RoomNode nodes[MIKUPAN_CHARACTER_RUN_MAX];
    auto *head = NextCharacterNode((SGDPROCUNITHEADER *)vuvn, post);
#if MIKUPAN_VITA_HARDWARE && defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
    // The leading material already ran in SgSortUnitPrim.
    if (head && head->iCategory == 2)
        head = NextCharacterNode(head, post);
#endif
    if ((u_int *)head != first) return nullptr;

    constexpr int limit = kCharacterRunLimit;
    static_assert(limit * 10 <= MIKUPAN_MESH_BUFFER_CAPACITY);
    int count = 0, n = 0;
    bool rigid_copy_only = true;
#ifdef MIKUPAN_VITA_INDEX_ACTORS
    bool all_weighted_copy = true;
#endif
    auto *v = (SGDPROCUNITHEADER *)vuvn;
    auto *m = (SGDPROCUNITHEADER *)first;
#if MIKUPAN_VITA_HARDWARE && defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
    const SGDPROCUNITHEADER *before_v = nullptr, *before_m = nullptr;
#endif
    while (count < MIKUPAN_CHARACTER_RUN_MAX)
    {
        if (m->pNext < 64 || m->iCategory != 1 || ((const unsigned char *)m)[13] != type ||
            !m->VUMeshDesc.MeshType.TEX || v->pNext < 48) break;
        const auto *desc = (const VUVN_PRIM *)((const u_int *)v + 2);
        // The pre pass gathers both copy formats through SetVUVNData.
        // Post 0/1 go through SetVUVNDataPost's default copy, in order.
        // They cannot authorize a weighted plan or a rigid pose stamp.
        const bool extra_copy = !fixed && (desc->vtype == 1 || (post && desc->vtype == 0));
        if ((!extra_copy && (post ? !MikuPan_SgPostVtypeCanBatchCpu(desc->vtype, type)
                                  : desc->vtype != 0)) ||
            desc->vnum <= 0 || desc->vnum > limit - n)
            break;
        if (fixed ? v->pNext < int(sizeof(*v) + offsetof(SGDVUVNDATA_PRESET, avt2) + 24 * desc->vnum)
                  : v->pNext < 48 + 8 * desc->vnum)
            break;
        if (count && memcmp(CharacterTexture(nodes[0].mesh), CharacterTexture(m), 16))
        {
#if MIKUPAN_VITA_HARDWARE && defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
            // A baked kNoTexture keeps the preceding texture AND its B&W
            // flag. Only the leading slot needs to be resident. A real
            // change, including a different CLUT, still breaks the run.
            unsigned int slot[3];
            memcpy(slot, CharacterTexture(m), sizeof(slot));
            if (slot[0] != MikuPanBake::kNoTexture || slot[2] != MikuPanBake::kSlotMarker)
                break;
#else
            break;
#endif
        }
#if MIKUPAN_VITA_HARDWARE && defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
        // Only consult the light cache after proving that we can actually
        // join this mesh. Both intervening materials must still be no-ops.
        if ((before_v && !SgMaterialRepeatIsNoop((const u_int *)before_v, count)) ||
            (before_m && !SgMaterialRepeatIsNoop((const u_int *)before_m, count)))
            break;
#endif
        if (extra_copy) rigid_copy_only = false;
#ifdef MIKUPAN_VITA_INDEX_ACTORS
        // Plain CPU skinning must run in packet order, even on a pose hit.
        if (post && all_weighted_copy)
            all_weighted_copy = MikuPan_SgPostVtypeUsesWeightedCopy(desc->vtype, type);
#endif
        n += desc->vnum;
        nodes[count++] = {v, m};
        if (count == MIKUPAN_CHARACTER_RUN_MAX || n == limit) break;
        v = NextCharacterNode(m, post);
#if MIKUPAN_VITA_HARDWARE && defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
        before_v = v && v->iCategory == 2 && v->pNext >= 16 ? v : nullptr;
        if (before_v) v = NextCharacterNode(v, post);
#endif
        if (!v || v->iCategory != 0) break;
        m = NextCharacterNode(v, post);
#if MIKUPAN_VITA_HARDWARE && defined(MIKUPAN_VITA_EXTEND_PRESET_RUNS)
        before_m = m && m->iCategory == 2 && m->pNext >= 16 ? m : nullptr;
        if (before_m) m = NextCharacterNode(m, post);
#endif
        if (!m) break;
    }
    if (count < 2 || MikuPan_IsShadowPassActive() || MikuPan_IsShadowReceiverPassActive() ||
        MikuPan_IsNormalsRendering() ||
        MikuPan_IsWireframeRendering() || !MikuPan_CanUseMeshCacheForCurrentPass() ||
        (fixed ? !MikuPan_IsMesh0x82Rendering() : !MikuPan_IsMesh0x2Rendering()) ||
        MikuPan_ShouldSkipFullyTransparentMaterialMesh()) return nullptr;
    MikuPan_DrawSourceState source;
    MikuPan_DrawSourceGetCurrent(&source);
    const bool mirror = MikuPan_IsMirrorReflectionPass();
    if (source.kind != MIKUPAN_DRAW_SOURCE_DRAWGIRL_NORMAL &&
        source.kind != MIKUPAN_DRAW_SOURCE_ENEMY &&
        !(mirror && source.kind == MIKUPAN_DRAW_SOURCE_DRAWGIRL_MIRROR))
        return nullptr;
    const auto *slot = CharacterTexture(nodes[0].mesh);
    if (!EnsureCharacterScratch(fixed)) return nullptr;

    MIKUPAN_PERF_SCOPE(PERF_SECT_MESH_RENDER);
    const auto pipeline = fixed ? POSITION3_NORMAL3_UV2 : POSITION4_NORMAL4_UV2;
    const int kind = MIKUPAN_CHARACTER_PAIR + count - 2;
    auto *entry = MikuPan_MeshCache_Lookup(first, sgd_top_addr, pipeline, kind);
    // Reflections use the same local vertices. Gather the live pose again
    // and let PrepareMeshDraw select the reflected cull state. Keep the
    // per-mesh bind/retry sequence for textures that cannot be batched.
    if (!MikuPan_BakedTexture_CanBatchMesh(slot))
    {
        if (!entry || entry->preset_count != n) return nullptr;
        // Replay with shared buffers to avoid another set of cache entries
        // and a second notification to the loading screen.
        MikuPan_MeshCache_SetEnabled(0);
        for (int j = 0; j < count; ++j)
        {
            vuvnprim = (u_int *)nodes[j].v;
            auto *mesh = (u_int *)nodes[j].mesh;
            if (post) SetVUMeshDataPost(mesh, 1);
            else SetVUMeshData(mesh, 1);
        }
        MikuPan_MeshCache_SetEnabled(1);
        return (u_int *)nodes[count - 1].mesh;
    }
    const bool miss = !entry;
    int index_count = 0;
    // A cold texture or refused group can leave a valid single at the head.
    // Replacing it here would restart the three-tick loading cover delay.
    if (miss && MikuPan_MeshCache_Lookup(
            first, sgd_top_addr, pipeline, MIKUPAN_MESHCACHE_KIND_MAIN))
        return nullptr;
    // Strip lengths and winding already live with the uploaded run. On
    // eviction or failed allocation, validate them again before staging.
    if (miss && !CharacterStrips(nodes, count, index_count))
        return nullptr;
    if (entry && entry->preset_count != n) return nullptr;

    const int shader = fixed ? MESH_0x12_SHADER : (type == 0xA ? MESH_0xA_SHADER : MESH_0x2_SHADER);
    const bool draw = MikuPan_PrepareMeshDraw(shader, slot);
    if (miss)
    {
        entry = MikuPan_MeshCache_Insert(first, sgd_top_addr, pipeline, kind);
        if (!entry) return nullptr;
        MikuPan_PerfMeshCacheMissNew();
    }
    else MikuPan_PerfMeshCacheHit();

    // The upper part of the UV scratch is unused even by the largest
    // individual mesh in a run. Keep it intact for single-draw fallback.
    float *uvs = fixed ? g_mesh_buffers_0x82.uvs : g_mesh_buffers_0x2.uvs;
    float *vertices = uvs + limit * 2;
    unsigned int rigid_gen = 0;
    bool rigid_pose_reuse = false;
    bool rigid_pose_ready = false;
    bool rigid_pose_publish = false;
#if MIKUPAN_VITA_HARDWARE
    if (!post && !fixed)
    {
        rigid_gen = rigid_copy_only ? MikuPan_SgGetRigidPoseEpoch() : 0;
        rigid_pose_reuse = draw && !miss && rigid_gen != 0 &&
            MikuPan_PoseReuseMatches(entry, rigid_gen);
        if (!draw || rigid_gen == 0)
            MikuPan_ClearPoseReuse(entry);
    }
#endif
#ifdef __vita__
    bool same = false;
    auto *stage = !post && !fixed && !miss && draw && !rigid_pose_reuse ?
        AcquireRigidStage(entry, n, same) : nullptr;
    if (stage) vertices = uvs + kRigidBegin + stage->start * 8;
#endif
#ifdef MIKUPAN_VITA_INDEX_ACTORS
    auto *actor = all_weighted_copy ? entry->actor : nullptr;
    unsigned int cur_gen = 0;
    bool pose_reuse = false;
    bool pose_ready = false;
    if (post && all_weighted_copy)
    {
        cur_gen = MikuPan_SgGetVnSkinGeneration(sgd_top_addr);
        pose_reuse = draw && !miss && (!actor || actor->resident) &&
            MikuPan_PoseReuseMatches(entry, cur_gen);
        if (!draw || cur_gen == 0)
            MikuPan_ClearPoseReuse(entry);
    }
    else if (post)
        MikuPan_ClearPoseReuse(entry);
    if (post && miss && all_weighted_copy) actor = IndexActor(nodes, count, n, entry, uvs);
    else if (actor && draw && (!post || (!pose_reuse && !ActorPackets(nodes, count, actor))))
    {
        actor = nullptr;
        if (post)
            MikuPan_ClearPoseReuse(entry);
    }
#endif
    int offset = 0;
    for (int j = 0; j < count; ++j)
    {
        vuvnprim = (u_int *)nodes[j].v;
        auto *mesh = (u_int *)nodes[j].mesh;
        const int size = CharacterVertexCount(nodes[j].v);
        if (fixed && miss)
        {
            const auto *pos = (const SGDVUVNDATA_PRESET *)(nodes[j].v + 1);
            memcpy(vertices + offset * 6, pos->avt2, size * 24);
        }
        float *dst = !fixed && draw ? vertices + offset * 8 : nullptr;
#ifdef MIKUPAN_VITA_INDEX_ACTORS
        if (post) SetVUMeshDataPost(mesh, 0, dst, draw && (actor || pose_reuse));
#else
        if (post) SetVUMeshDataPost(mesh, 0, dst);
#endif
#ifdef __vita__
#if MIKUPAN_VITA_HARDWARE
        else if (rigid_pose_reuse) SetVUMeshData(mesh, 0, nullptr, nullptr, true);
#endif
        else if (same) SetVUMeshData(mesh, 0, dst, &same);
#endif
        else SetVUMeshData(mesh, 0, dst);
        offset += size;
    }
    if (!fixed)
    {
        if (draw)
        {
            const int context = MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_MESH0X2_CPU_STREAM);
#ifdef MIKUPAN_VITA_INDEX_ACTORS
            if (actor) same = pose_reuse || GatherIndexedActor(actor);
            else if (post && pose_reuse) same = true;
#endif
#ifdef __vita__
            if (rigid_pose_reuse)
            {
                MikuPan_VitaSectionTimer timer(MIKUPAN_VITA_SECT_SV_VBO);
                entry->stream_change_streak[0] = 0;
                MikuPan_PerfRecordMesh0x2StreamSkip(n * 32);
            }
            else
#endif
#ifdef __vita__
            if (same)
            {
                // Match StreamVbo on a verified hit, including poses
                // displayed twice before the next animation key.
                MikuPan_VitaSectionTimer timer(MIKUPAN_VITA_SECT_SV_VBO);
                entry->stream_change_streak[0] = 0;
                if (MikuPan_PerfGetUploadContext() == MIKUPAN_PERF_UPLOAD_MESH0X2_CPU_STREAM)
#ifdef MIKUPAN_VITA_INDEX_ACTORS
                    MikuPan_PerfRecordMesh0x2StreamSkip((actor ? actor->count : n) * 32);
#else
                    MikuPan_PerfRecordMesh0x2StreamSkip(n * 32);
#endif
            }
            else
#endif
#ifdef MIKUPAN_VITA_INDEX_ACTORS
            if (actor)
            {
                MikuPan_VitaSectionTimer timer(MIKUPAN_VITA_SECT_SV_VBO);
                MikuPan_MeshCache_UploadVbo(entry, 0, actor->count * 32, actor->pose);
                actor->resident = entry->vao != 0;
            }
            else
#endif
                MikuPan_MeshCache_StreamVbo(entry, 0, n * 32, vertices);
#ifdef __vita__
            if (stage && entry->vao && entry->stream_valid[0])
            {
                stage->hash = entry->stream_hash[0];
                stage->vbo = entry->vbo[0];
            }
#endif
            MikuPan_PerfSetUploadContext(context);
#ifdef MIKUPAN_VITA_INDEX_ACTORS
            pose_ready = true;
#endif
            rigid_pose_ready = true;
        }
#ifdef __vita__
        else if (miss) MikuPan_MeshCache_ReserveStreamVbo(entry, 0, n * 32);
#endif
    }
    if (miss && entry->vao)
    {
        int *indices = fixed ? g_mesh_buffers_0x82.indices : g_mesh_buffers_0x2.indices;
        StageCharacterStrips(nodes, count, uvs, indices);
        if (fixed)
        {
            MikuPan_MeshCache_UploadVbo(entry, 0, n * 24, vertices);
            memset(g_mesh_buffers_0x82.colors, 0, n * 12);
            MikuPan_MeshCache_UploadVbo(entry, 2, n * 12, g_mesh_buffers_0x82.colors);
        }
#ifdef MIKUPAN_VITA_INDEX_ACTORS
        if (actor)
        {
            for (int i = 0; i < index_count; ++i) indices[i] = actor->map[indices[i]];
            MikuPan_MeshCache_UploadVbo(entry, 1, actor->count * 8, actor->uvs);
        }
        else
#endif
            MikuPan_MeshCache_UploadVbo(entry, 1, n * 8, uvs);
        MikuPan_MeshCache_UploadIbo(entry, index_count * 4, indices);
        entry->preset_count = n;
        entry->index_count = index_count;
    }
#ifdef MIKUPAN_VITA_INDEX_ACTORS
    if (draw && !actor && entry->actor && entry->vao)
        ExpandIndexedActor(entry, uvs);
    if (post && all_weighted_copy)
    {
        if (pose_ready && draw && (!actor || actor->resident) && entry->vao &&
            entry->index_count > 0 && cur_gen != 0)
            MikuPan_PublishPoseReuse(entry, cur_gen);
        else
            MikuPan_ClearPoseReuse(entry);
    }
#endif
#if MIKUPAN_VITA_HARDWARE
    if (!post && !fixed)
    {
        rigid_pose_publish = rigid_pose_ready && draw && entry->vao && rigid_gen != 0;
        if (!rigid_pose_publish)
            MikuPan_ClearPoseReuse(entry);
    }
#endif
    if (!entry->vao)
    {
#ifdef MIKUPAN_VITA_INDEX_ACTORS
        // DiscardFailedRun destroys the CPU plan. Restore every input of
        // the original single draws before releasing it, without more DMA.
        if (actor && draw)
            for (int i = 0; i < n; ++i)
                memcpy(vertices + 8 * i, actor->pose + 32 * actor->map[i], 32);
#endif
#ifdef __vita__
        if (stage)
        {
            // Recover the original staging layout before replaying singles.
            memcpy(uvs + limit * 2, vertices, n * 32);
            vertices = uvs + limit * 2;
        }
#endif
        MikuPan_MeshCache_DiscardFailedRun(entry);
        // The first visible pose can fail after a hidden tick has already
        // counted the whole run. Replacing it must not restart the cover.
        const unsigned int before = MikuPan_MeshCache_GetInsertCount();
        // The DMA side has already run. Replay just the original draws.
        offset = 0;
        for (int j = 0; j < count; ++j)
        {
            auto &node = nodes[j];
            if (fixed) MikuPan_RenderMeshType0x82((u_int *)node.v, (u_int *)node.mesh);
            else MikuPan_RenderMeshType0x2(node.v, node.mesh, vertices + offset * 8);
            offset += CharacterVertexCount(node.v);
        }
        if (!miss) MikuPan_MeshCache_EndRunReplacement(before);
    }
    else if (draw)
    {
        MikuPan_BindVAO(entry->vao);
        MikuPan_PerfDrawCall();
        MikuPan_TimedDrawElements(GL_TRIANGLES, entry->index_count, GL_UNSIGNED_INT, nullptr);
#if MIKUPAN_VITA_HARDWARE
        if (rigid_pose_publish)
            MikuPan_PublishPoseReuse(entry, rigid_gen);
#endif
    }
    return (u_int *)nodes[count - 1].mesh;
}
#endif


void MikuPan_RenderMeshType0x82(unsigned int *pVUVN, unsigned int *pPUHead)
{
    MIKUPAN_PERF_SCOPE(PERF_SECT_MESH_RENDER);
    MikuPan_VitaSectionLeafScope vita_sect_mesh_3d(MIKUPAN_VITA_SECT_MESH_3D);

    if (!MikuPan_IsShadowPassActive() && !MikuPan_IsMesh0x82Rendering())
    {
        return;
    }

    if (MikuPan_ShouldSkipFullyTransparentMaterialMesh() || !EnsureCharacterScratch(true))
    {
        return;
    }

    MIKUPAN_PERF_SCOPE(PERF_SECT_MESH_0x82);

    SGDVUVNDATA_PRESET *pVUVNData = (SGDVUVNDATA_PRESET *) &(((SGDPROCUNITHEADER *) pVUVN)[1]);
    SGDVUMESHPOINTNUM *pMeshInfo = (SGDVUMESHPOINTNUM *) &(((SGDPROCUNITHEADER *) pPUHead)[4]);
    SGDPROCUNITDATA *pProcData = (SGDPROCUNITDATA *) &(((SGDPROCUNITHEADER *) pPUHead)[1]);
    SGDVUMESHSTREGSET* sgdVuMeshStRegSet = (SGDVUMESHSTREGSET *) &pMeshInfo[GET_NUM_MESH(pPUHead)];
    SGDVUMESHSTDATA* sgdMeshData = (SGDVUMESHSTDATA *) &sgdVuMeshStRegSet->auiVifCode[3];
    VUVN_PRIM *v = ((VUVN_PRIM *) &((int*)pVUVN)[2]);
    sceGsTex0 *mesh_tex_reg = (sceGsTex0 *) ((int64_t) pProcData + 0x18);

    MikuPan_PipelineInfo *pipeline = MikuPan_GetPipelineInfo(POSITION3_NORMAL3_UV2);

    // ── State setup ──
    const bool draw = MikuPan_PrepareMeshDraw(MESH_0x12_SHADER, mesh_tex_reg);
    Uint64 _t;

    /// ── Cache fast path ──
    int cache_on   = MikuPan_CanUseMeshCacheForCurrentPass();
    const int cache_kind = MikuPan_CurrentPassCacheKind();
    MikuPan_MeshCacheEntry *cache_entry = NULL;

    if (cache_on)
    {
        cache_entry = MikuPan_MeshCache_Lookup(pPUHead, sgd_top_addr, POSITION3_NORMAL3_UV2, cache_kind);
        if (cache_entry != NULL)
        {
            if (!draw)
            {
                MikuPan_PerfMeshCacheHit();
                return;
            }
            _t = MikuPan_PerfBegin();
            MikuPan_BindVAO(cache_entry->vao);
            MikuPan_PerfEnd(PERF_SECT_SC_VAO, _t);

            MikuPan_PerfDrawCall();
            MikuPan_TimedDrawElements(MikuPan_GetMeshRenderMode(),
                                      cache_entry->index_count, GL_UNSIGNED_INT, (void *)0);

            if (!MikuPan_IsShadowPassActive() &&
                !MikuPan_IsShadowReceiverPassActive() &&
                MikuPan_IsNormalsRendering())
            {
                MikuPan_SetCurrentShaderProgram(NORMALS_0x12_SHADER);
                MikuPan_TimedDrawElements(GL_TRIANGLES, cache_entry->index_count,
                                          GL_UNSIGNED_INT, (void *)0);
            }

            MikuPan_PerfMeshCacheHit();
            return;
        }

        MikuPan_PerfMeshCacheMissNew();
        cache_entry = MikuPan_MeshCache_Insert(pPUHead, sgd_top_addr, POSITION3_NORMAL3_UV2, cache_kind);
        if (cache_entry == NULL)
        {
            cache_on = 0;
            _t = MikuPan_PerfBegin();
            MikuPan_BindVAO(pipeline->vao);
            MikuPan_PerfEnd(PERF_SECT_SC_VAO, _t);
        }
    }
    else
    {
        _t = MikuPan_PerfBegin();
        MikuPan_BindVAO(pipeline->vao);
        MikuPan_PerfEnd(PERF_SECT_SC_VAO, _t);
    }

    // ── Build UV / color (zeros for NVL) / index staging ──
    int vertex_offset = 0;
    int index_write_offset = 0;
    for (int i = 0; i < GET_NUM_MESH(pPUHead); i++)
    {
        int vertex_count = pMeshInfo[i].uiPointNum;
        if (vertex_count == 0) continue;

        MikuPan_FixUV((float*)sgdMeshData->astData, vertex_count);
        index_write_offset += MikuPan_SetTriangleIndex(
            g_mesh_buffers_0x82.indices, vertex_count, vertex_offset, index_write_offset);

        memcpy((char *)g_mesh_buffers_0x82.uvs + vertex_offset * pipeline->buffers[1].attributes[0].stride,
               sgdMeshData->astData,
               (size_t)vertex_count * pipeline->buffers[1].attributes[0].stride);

        memset((char *)g_mesh_buffers_0x82.colors + vertex_offset * pipeline->buffers[2].attributes[0].stride,
               0,
               (size_t)vertex_count * pipeline->buffers[2].attributes[0].stride);

        sgdMeshData = (SGDVUMESHSTDATA*) &sgdMeshData->astData[vertex_count];
        vertex_offset += vertex_count;
    }

    // ── Upload pos+norm + UV + color + indices ──
    const int N = vertex_offset;
    if (cache_on)
    {
        MikuPan_MeshCache_UploadVbo(cache_entry, 0,
            (long long)(v->vnum * pipeline->buffers[0].attributes[0].stride),
            pVUVNData->avt2);
        MikuPan_MeshCache_UploadVbo(cache_entry, 1,
            (long long)(N * pipeline->buffers[1].attributes[0].stride),
            g_mesh_buffers_0x82.uvs);
        MikuPan_MeshCache_UploadVbo(cache_entry, 2,
            (long long)(N * pipeline->buffers[2].attributes[0].stride),
            g_mesh_buffers_0x82.colors);
        MikuPan_MeshCache_UploadIbo(cache_entry,
            (long long)(index_write_offset * (int)sizeof(u_int)),
            g_mesh_buffers_0x82.indices);

        cache_entry->index_count = index_write_offset;

        _t = MikuPan_PerfBegin();
        MikuPan_BindVAO(cache_entry->vao);
        MikuPan_PerfEnd(PERF_SECT_SC_VAO, _t);
    }
    else
    {
        MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
            (GLsizeiptr)(v->vnum * pipeline->buffers[0].attributes[0].stride),
            pVUVNData->avt2);
        MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[1].id,
            (GLsizeiptr)(N * pipeline->buffers[1].attributes[0].stride),
            g_mesh_buffers_0x82.uvs);
        MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[2].id,
            (GLsizeiptr)(N * pipeline->buffers[2].attributes[0].stride),
            g_mesh_buffers_0x82.colors);
        MikuPan_StreamUploadFull(GL_ELEMENT_ARRAY_BUFFER, pipeline->ibo,
            (GLsizeiptr)(index_write_offset * (int)sizeof(u_int)),
            g_mesh_buffers_0x82.indices);
    }

    if (!draw)
        return;

    if (MikuPan_IsShadowPassActive())
    {
        MikuPan_ShadowDebugRecordCasterDraw(0x82, index_write_offset);
    }
    else if (MikuPan_IsShadowReceiverPassActive())
    {
        MikuPan_ShadowDebugRecordReceiverDraw(0x82, index_write_offset);
    }

    MikuPan_PerfDrawCall();
    MikuPan_TimedDrawElements(MikuPan_GetMeshRenderMode(),
                              index_write_offset, GL_UNSIGNED_INT, (void *)0);

    if (!MikuPan_IsShadowPassActive() &&
        !MikuPan_IsShadowReceiverPassActive() &&
        MikuPan_IsNormalsRendering())
    {
        MikuPan_SetCurrentShaderProgram(NORMALS_0x12_SHADER);
        MikuPan_TimedDrawElements(GL_TRIANGLES,
                                  index_write_offset, GL_UNSIGNED_INT, (void *)0);
    }
}

// The courtyard rope uses a raw T word of 1 (ADC) to skip a triangle.
// Read it before fixing UVs and preserve strip parity across gaps.
static int CourtyardRopeIndices(int *indices, const float *uv, int count, int offset)
{
    int written = 0;
    for (int j = 2; j < count; ++j)
    {
        uint32_t t;
        memcpy(&t, uv + 2 * j + 1, sizeof(t));
        if (t == 1)
            continue;
        const int first = offset + j - 2;
        indices[written++] = first + (j & 1);
        indices[written++] = first + 1 - (j & 1);
        indices[written++] = first + 2;
    }
    return written;
}

void MikuPan_RenderMeshType0x2(SGDPROCUNITHEADER *pVUVN, SGDPROCUNITHEADER *pPUHead,
                              const float *vertices, bool rope_gaps)
{
    MIKUPAN_PERF_SCOPE(PERF_SECT_MESH_RENDER);
    MikuPan_VitaSectionLeafScope vita_sect_mesh_3d(MIKUPAN_VITA_SECT_MESH_3D);

    // Visibility filter is skipped during the shadow pass so the silhouette
    // captures all of the caster regardless of UI debug toggles.
    if (!MikuPan_IsShadowPassActive() && !MikuPan_IsMesh0x2Rendering())
    {
        return;
    }

    char mesh_type = GET_MESH_TYPE(pPUHead);
    int shader;
    if (mesh_type == 0x2)      shader = MESH_0x2_SHADER;
    else if (mesh_type == 0xA) shader = MESH_0xA_SHADER;
    else return;

    const int is_skin = (MikuPan_SkinMode() != 0);
    if (is_skin)
    {
        shader = (mesh_type == 0x2) ? MESH_0x2_SKINNED_SHADER
                                    : MESH_0xA_SKINNED_SHADER;
    }
    const int pipeline_type = is_skin ? SKIN_POSITION4X2_NORMAL4X2_UV2
                                      : POSITION4_NORMAL4_UV2;

    if (MikuPan_ShouldSkipFullyTransparentMaterialMesh() || !EnsureCharacterScratch(false))
    {
        return;
    }

    int per_type_sect = (mesh_type == 0x2) ? PERF_SECT_MESH_0x2
                                           : PERF_SECT_MESH_0xA;
    MIKUPAN_PERF_SCOPE(per_type_sect);

    VUVN_PRIM *v = ((VUVN_PRIM *) &((int*)pVUVN)[2]);
    SGDVUMESHPOINTNUM *pMeshInfo = (SGDVUMESHPOINTNUM *) &pPUHead[4];
    SGDVUMESHSTREGSET *sgdVuMeshStRegSet = (SGDVUMESHSTREGSET *) &pMeshInfo[GET_NUM_MESH(pPUHead)];
    SGDVUMESHSTDATA *sgdMeshData = (SGDVUMESHSTDATA *) &sgdVuMeshStRegSet->auiVifCode[3];
    SGDPROCUNITDATA *pProcData = (SGDPROCUNITDATA *) &pPUHead[1];
    sceGsTex0 *mesh_tex_reg = (sceGsTex0 *) ((int64_t) pProcData + 0x18);

    MikuPan_PipelineInfo *pipeline =
        MikuPan_GetPipelineInfo((enum MikuPan_PipelineType)pipeline_type);

    [[maybe_unused]] const bool hidden_tick = !MikuPan_PrepareMeshDraw(shader, mesh_tex_reg);

    int cache_on   = MikuPan_CanUseMeshCacheForCurrentPass();
    const int cache_kind = MikuPan_CurrentPassCacheKind();
    MikuPan_MeshCacheEntry *cache_entry = NULL;
    const void *bind_data = nullptr;
    int need_static_upload = 0;
    int cache_hit = 0;
#ifdef MIKUPAN_VITA_MESH_REFRESH
    const bool post_mesh = mesh_type == 0xA ||
        (mesh_type == 0x2 && MikuPan_SgPostPassActive());
    const bool post_weighted_copy = post_mesh && !is_skin &&
        MikuPan_SgPostVtypeUsesWeightedCopy(v->vtype, mesh_type);
    const unsigned int pose_gen =
        post_weighted_copy ? MikuPan_SgGetVnSkinGeneration(sgd_top_addr) :
        mesh_type == 0x2 && !is_skin && v->vtype == 0 ?
            MikuPan_SgGetRigidPoseEpoch() : 0;
    bool pose_reuse = false;
    bool pose_state = false;
#endif

    if (cache_on)
    {
        cache_entry = MikuPan_MeshCache_Lookup(pPUHead, sgd_top_addr, pipeline_type, cache_kind);
        if (cache_entry == NULL)
        {
            // A failed gather must not leave an empty entry for the next frame.
            if (is_skin)
            {
                bind_data = MikuPan_SkinBindData();
                if (!bind_data)
                    return;
            }
            cache_entry = MikuPan_MeshCache_Insert(pPUHead, sgd_top_addr, pipeline_type, cache_kind);
            need_static_upload = 1;
            MikuPan_PerfMeshCacheMissNew();
            if (cache_entry == NULL)
            {
                cache_on = 0;
                need_static_upload = 0;
            }
        }
        else
        {
            cache_hit = 1;
            MikuPan_PerfMeshCacheHit();
        }
    }

#ifdef MIKUPAN_VITA_MESH_REFRESH
    pose_reuse = cache_hit != 0 && !hidden_tick &&
        !MikuPan_IsShadowPassActive() && !MikuPan_IsShadowReceiverPassActive() &&
        MikuPan_PoseReuseMatches(cache_entry, pose_gen);
#endif

#ifdef __vita__
    if (hidden_tick)
    {
        // LoadUncoverCtrl watches cache inserts. Keep LRU and byte accounting
        // and initialize the static buffers on a miss, without a pose upload.
#ifdef MIKUPAN_VITA_MESH_REFRESH
        MikuPan_ClearPoseReuse(cache_entry);
#endif
        if (cache_on && !is_skin)
        {
            const long long bytes = (long long)v->vnum * pipeline->buffers[0].attributes[0].stride;
            if (bytes > cache_entry->buf_bytes[0])
            {
                MikuPan_MeshCache_ReserveStreamVbo(cache_entry, 0, bytes);
            }
        }
        if (!need_static_upload)
        {
            return;
        }
    }
#endif

    const Uint64 vao_start = MikuPan_PerfBegin();
    MikuPan_BindVAO(cache_on ? cache_entry->vao : pipeline->vao);
    MikuPan_PerfEnd(PERF_SECT_SC_VAO, vao_start);

    if (is_skin && (!cache_on || need_static_upload))
    {
        /* Only the static upload consumes the gathered bind-pose records. On a
         * cache hit they already live in the entry's VBO, and rebuilding them
         * here cost one 64 B memcpy plus two list probes per vertex per pass. */
        if (!bind_data)
            bind_data = MikuPan_SkinBindData();
        if (bind_data == NULL)
        {
            return;
        }

        const long long bind_bytes =
            (long long)MikuPan_SkinVertexCount() *
            pipeline->buffers[0].attributes[0].stride;
        if (cache_on)
        {
            int old_context = MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_MESH0X2_GPU_BIND);
            MikuPan_MeshCache_UploadVbo(cache_entry, 0, bind_bytes, bind_data);
            MikuPan_PerfSetUploadContext(old_context);
        }
        else
        {
            int old_context = MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_MESH0X2_GPU_BIND);
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
                (GLsizeiptr)bind_bytes, bind_data);
            MikuPan_PerfSetUploadContext(old_context);
        }
    }
#ifdef __vita__
    else if (!is_skin && !hidden_tick)
#else
    else if (!is_skin)
#endif
    {
#ifdef MIKUPAN_VITA_MESH_REFRESH
        if (!pose_reuse)
        {
            MikuPan_ClearPoseReuse(cache_entry);
#endif
        if (cache_on)
        {
            int old_context = MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_MESH0X2_CPU_STREAM);
            MikuPan_MeshCache_StreamVbo(cache_entry, 0,
                (long long)(v->vnum * pipeline->buffers[0].attributes[0].stride),
                vertices);
            MikuPan_PerfSetUploadContext(old_context);
        }
        else
        {
            int old_context = MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_MESH0X2_CPU_STREAM);
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[0].id,
                (GLsizeiptr)(v->vnum * pipeline->buffers[0].attributes[0].stride),
                vertices);
            MikuPan_PerfSetUploadContext(old_context);
        }
#ifdef MIKUPAN_VITA_MESH_REFRESH
        }
        pose_state = true;
#endif
    }

    int index_count;
    if (need_static_upload || !cache_on)
    {
        int vertex_offset = 0;
        int index_write_offset = 0;
        for (int i = 0; i < GET_NUM_MESH(pPUHead); i++)
        {
            int vertex_count = pMeshInfo[i].uiPointNum;

            if (!rope_gaps && pPUHead->VUMeshDesc.MeshType.TEX == 1)
            {
                MikuPan_FixUV((float*)&sgdMeshData->astData, vertex_count);
            }

#if defined(__vita__) && defined(MIKUPAN_VITA_MESH_REFRESH)
            // Exceptionally large standalone UV arrays may reach the tail.
            if (((size_t)vertex_offset + vertex_count) * pipeline->buffers[1].attributes[0].stride >
                kRigidBegin * sizeof(float))
                memset(g_rigid, 0, sizeof(g_rigid));
#endif
            const int stride = pipeline->buffers[1].attributes[0].stride;
            auto *uv = (float *)((char *)g_mesh_buffers_0x2.uvs + vertex_offset * stride);
            memcpy(uv, sgdMeshData->astData, (size_t)vertex_count * stride);
            if (rope_gaps)
            {
                index_write_offset += CourtyardRopeIndices(g_mesh_buffers_0x2.indices + index_write_offset,
                                                          uv, vertex_count, vertex_offset);
                // Only repair the copy so cache eviction cannot erase the ADC markers.
                MikuPan_FixUV(uv, vertex_count);
            }
            else
            {
                index_write_offset += MikuPan_SetTriangleIndex(
                    g_mesh_buffers_0x2.indices, vertex_count, vertex_offset, index_write_offset);
            }

            sgdMeshData = (SGDVUMESHSTDATA *) &sgdMeshData->astData[vertex_count];
            vertex_offset += vertex_count;
        }

        const int N = vertex_offset;
        if (cache_on)
        {
            int old_context = MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_MESH0X2_UV);
            MikuPan_MeshCache_UploadVbo(cache_entry, 1,
                (long long)(N * pipeline->buffers[1].attributes[0].stride),
                g_mesh_buffers_0x2.uvs);
            MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_MESH0X2_IBO);
            MikuPan_MeshCache_UploadIbo(cache_entry,
                (long long)(index_write_offset * (int)sizeof(u_int)),
                g_mesh_buffers_0x2.indices);
            MikuPan_PerfSetUploadContext(old_context);
            cache_entry->index_count = index_write_offset;

            MikuPan_BindVAO(cache_entry->vao);
        }
        else
        {
            int old_context = MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_MESH0X2_UV);
            MikuPan_StreamUploadFull(GL_ARRAY_BUFFER, pipeline->buffers[1].id,
                (GLsizeiptr)(N * pipeline->buffers[1].attributes[0].stride),
                g_mesh_buffers_0x2.uvs);
            MikuPan_PerfSetUploadContext(MIKUPAN_PERF_UPLOAD_MESH0X2_IBO);
            MikuPan_StreamUploadFull(GL_ELEMENT_ARRAY_BUFFER, pipeline->ibo,
                (GLsizeiptr)(index_write_offset * (int)sizeof(u_int)),
                g_mesh_buffers_0x2.indices);
            MikuPan_PerfSetUploadContext(old_context);
        }

        index_count = index_write_offset;
    }
    else
    {
        index_count = cache_entry->index_count;
    }

#ifdef __vita__
    if (hidden_tick)
    {
        return;
    }
#endif

    MikuPan_PerfRecordMesh0x2Packet(mesh_type, is_skin, cache_on, cache_hit,
        need_static_upload, GET_NUM_MESH(pPUHead), v->vnum, index_count,
        MikuPan_IsShadowPassActive(), MikuPan_IsShadowReceiverPassActive());

    if (MikuPan_IsShadowPassActive())
    {
        MikuPan_ShadowDebugRecordCasterDraw(mesh_type, index_count);
    }
    else if (MikuPan_IsShadowReceiverPassActive())
    {
        MikuPan_ShadowDebugRecordReceiverDraw(mesh_type, index_count);
    }

    if (is_skin)
    {
        MikuPan_BindSkinPalette();
    }

    MikuPan_PerfDrawCall();
    MikuPan_TimedDrawElements(MikuPan_GetMeshRenderMode(),
                              index_count, GL_UNSIGNED_INT, (void *)0);

    if (is_skin)
    {
        MikuPan_GPUSetVertexStorageBuffer(0);
    }

    if (!is_skin &&
        !MikuPan_IsShadowPassActive() &&
        !MikuPan_IsShadowReceiverPassActive() &&
        MikuPan_IsNormalsRendering())
    {
        MikuPan_SetCurrentShaderProgram(NORMALS_0x2_SHADER);
        MikuPan_TimedDrawElements(GL_TRIANGLES,
                                  index_count, GL_UNSIGNED_INT, (void *)0);
    }

#ifdef MIKUPAN_VITA_MESH_REFRESH
    if (cache_on)
    {
        if (pose_state && cache_entry->vao && pose_gen != 0 && !hidden_tick &&
            !MikuPan_IsShadowPassActive() && !MikuPan_IsShadowReceiverPassActive())
            MikuPan_PublishPoseReuse(cache_entry, pose_gen);
        else
            MikuPan_ClearPoseReuse(cache_entry);
    }
#endif
}

MIKUPAN_NAMESPACE_END
