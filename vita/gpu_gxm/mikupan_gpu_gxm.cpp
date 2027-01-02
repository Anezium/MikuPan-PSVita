/* Direct sceGxm GPU backend for MikuPan on PS Vita.
 * Implements mikupan_gpu.h and mikupan_shader.h with offline-compiled .gxp
 * shaders, split-scene depth/color preservation, 4-frame ring scratch, and
 * deferred resource reclamation. */

#include "mikupan/mikupan_region.h"
#include "mikupan/mikupan_config.h"
#include "mikupan/gameplay/mikupan_point_depth.h"
#include "mikupan/mikupan_vita_finder_diag.h"
#include "mikupan/mikupan_lot4_diag.h"
#include "mikupan/rendering/mikupan_baked_texture.h"
#include "mikupan/rendering/mikupan_gpu.h"
#include "mikupan/rendering/mikupan_meshcache.h"
#include "mikupan/rendering/mikupan_pipeline.h"
#include "mikupan/rendering/mikupan_renderer.h"
#include "mikupan/rendering/mikupan_shader.h"
#include "mikupan/rendering/mikupan_texture_slots.h"
#include "mikupan/rendering/mikupan_gl_compat.h"
#include "mikupan/rendering/mikupan_profiler.h"
#include "graphics/graph3d/sgsu.h"
#include "../gpu_null/mikupan_gpu_null.h"
#include "../platform/power_cb.h"
#include "../platform/vita_diag.h"
#include "gxm_adaptive.h"
#include "gxm_hud.h"
#include "gxm_alpha.h"
#include "gxm_temporal.h"
#include "gxm_hall.h"
#include "mikupan/finder_clip.h"
#include "gxm_alloc.h"
#include "gxm_spot_bounds.h"
#include "gxm_tex_evict.h"
#include <algorithm>
#include <limits>
#include <new>

#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_timer.h>
#include <atomic>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#ifdef __vita__
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif
#include "gxm_swizzle.h"
#include "gxm_indexed512.h"
#include "gxm_photo_negative.h"
#include <psp2/display.h>
#include <psp2/gxm.h>
#ifdef MIKUPAN_VITA_UPDATER
#include <psp2/common_dialog.h>
#endif
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#endif

static MikuPan_NullGpuStats g_stats = {};
static uint64_t g_frame_begin_ticks = 0;

extern "C" const MikuPan_NullGpuStats *MikuPan_NullGpuGetStats(void) { return &g_stats; }
extern "C" void MikuPan_NullGpuResetStats(void) { memset(&g_stats, 0, sizeof(g_stats)); }
extern "C" int MikuPan_NullGpuWriteCensusCsv(const char *path)
{
    if (!path)
        return 0;
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    fprintf(f, "metric,value\n");
    fprintf(f, "frames,%llu\n", (unsigned long long)g_stats.frames);
    fprintf(f, "draw_arrays_calls,%llu\n", (unsigned long long)g_stats.draw_arrays_calls);
    fprintf(f, "draw_elements_calls,%llu\n", (unsigned long long)g_stats.draw_elements_calls);
    fprintf(f, "total_vertices,%llu\n", (unsigned long long)g_stats.total_vertices);
    fprintf(f, "target_switches,%llu\n", (unsigned long long)g_stats.target_switches);
    fprintf(f, "buffer_creates,%llu\n", (unsigned long long)g_stats.buffer_creates);
    fprintf(f, "buffer_uploads,%llu\n", (unsigned long long)g_stats.buffer_uploads);
    fprintf(f, "buffer_upload_bytes,%llu\n", (unsigned long long)g_stats.buffer_upload_bytes);
    fprintf(f, "texture_creates,%llu\n", (unsigned long long)g_stats.texture_creates);
    fprintf(f, "texture_uploads,%llu\n", (unsigned long long)g_stats.texture_uploads);
    fprintf(f, "read_rgba8_calls,%llu\n", (unsigned long long)g_stats.read_rgba8_calls);
    fprintf(f, "read_r8_calls,%llu\n", (unsigned long long)g_stats.read_r8_calls);
    fprintf(f, "depth_query_calls,%llu\n", (unsigned long long)g_stats.depth_query_calls);
    fprintf(f, "blit_calls,%llu\n", (unsigned long long)g_stats.blit_calls);
    fprintf(f, "copy_tex_calls,%llu\n", (unsigned long long)g_stats.copy_tex_calls);
    fclose(f);
    return 1;
}

#ifdef __vita__

MIKUPAN_NAMESPACE_BEGIN

void MikuPan_SetShadowEnabled(int enabled);
void MikuPan_SetShadowMode(int mode);

static constexpr int kDispW = 960;
static constexpr int kDispH = 544;
static constexpr int kDispStride = 960;
static constexpr int kDispBuffers = 3;
static constexpr int kRingSlots = 5;
static constexpr size_t kRingSliceBytes = 2 * 1024 * 1024; /* 2 MiB/frame x 5 = 10 MiB */

static constexpr unsigned int kMaxBuffers = 8192;
static constexpr unsigned int kMaxTextures = 4096;
static constexpr unsigned int kMaxVaos = 8192;

u_int shader_list[MAX_SHADER_PROGRAMS] = {};

/* Live (non-released) buffer-table slots; read by the perf-detail logger above. */
static unsigned int g_live_buffers = 0;
static unsigned int g_live_textures = 0;
static uint32_t g_next_proactive_evict_frame = 0;

static MikuPan_GPUUniformBlock g_uniforms = {};
alignas(16) static MikuPan_LightData g_lights = {};
/* The mesh VS reads ambient, parallel and point lights. The FS reads
 * spots and material alpha. A change to one group need not dirty the
 * others. Fog is shared, while monochrome flags only affect the FS. */
static uint32_t g_lights_gen = 0;
static uint32_t g_spots_gen = 0;
static uint32_t g_fog_gen = 0;
static uint32_t g_surface_gen = 0;
/* Bumped by every matrix setter (MikuPan_GPUSetMatrix4/3/ById). */
static uint32_t g_matrices_gen = 0;
alignas(16) static MikuPan_MaterialData g_material = {};

/* MIKUPAN_SCREEN_COPY_REASON_COUNT (mikupan_renderer.h); slot 0 is "other". */
static constexpr int kCopyReasonCount = 5;

/* Per-window GPU telemetry counters (reset when logged). */
struct GxmPerfCounters
{
    uint64_t opaque_fast_draws = 0;
    uint64_t opaque_draws = 0;
    uint64_t cutout_draws = 0;
    uint64_t sprite_draws = 0;
    uint64_t other_draws = 0;
    uint64_t scenes_begun = 0;
    uint64_t ring_bytes = 0;
    uint64_t ring_overflows = 0;
    uint32_t mesh_spots[4] = {};
    uint32_t specialized_pairs = 0;
    uint32_t blended_meshes = 0;
    uint32_t specular_pairs = 0;
    uint32_t sprite_cutouts = 0;
    uint32_t negative_draws = 0;
    /* Timers hold raw SDL_GetPerformanceCounter ticks; they are converted to
     * milliseconds once per window in MikuPan_GxmConsumePerfDetail, so the
     * per-draw paths do no 64-bit division. */
    uint64_t swap_wait_ticks = 0;
    /* draw= is draw_prep + draw_gxm: CPU time in MikuPan_GPUDraw* before
     * sceGxmDraw and inside sceGxmDraw (dg=). dp= is draw_prep minus
     * draw_prep_scene, the BeginActiveScene call of PrepareDrawCommon
     * (scene begin and pending clears, already in bs=), so it reads the
     * draw state and uniform work alone. */
    uint64_t draw_prep_ticks = 0;
    uint64_t draw_prep_scene_ticks = 0;
    uint64_t draw_gxm_ticks = 0;
    uint64_t end_scene_ticks = 0;
    /* sceGxmBeginScene: where a frame waits when the GPU falls behind and
     * the display queue is not yet full, so swap= alone can read 0. */
    uint64_t begin_scene_ticks = 0;
    uint64_t upload_ticks = 0;
    /* MikuPan_GPUCopyTexture: CPU time spent in the copy scene's
     * sceGxmBeginScene/sceGxmEndScene (not in bs=/end=), and copies skipped
     * because neither texture changed since the identical previous copy. */
    uint64_t copy_scene_ticks = 0;
    uint64_t copies_skipped = 0;
    /* Upload/create/readback diagnostics (per window). */
    uint64_t buffer_uploads = 0;
    /* Bytes passed to MikuPan_GPUUploadBuffer (bu_kb= on the perf line). */
    uint64_t buffer_upload_bytes = 0;
    uint64_t texture_uploads = 0;
    uint64_t texture_creates = 0;
    uint64_t readbacks = 0;
    uint64_t meshcache_inserts_prev = 0;
    /* Draws issued inside the mirror reflection pass (MirrorRender). */
    uint64_t mirror_draws = 0;
    /* Default uniform buffer images copied to the GPU (uu=), the highest
     * uniform ring offset a frame reached (uni_hwm=), and copies that fell
     * back to the libgxm reserve because the uniform ring was full (ur=,
     * uni_fallback=). */
    uint64_t uniform_uploads = 0;
    size_t uni_hwm = 0;
    uint64_t uni_fallback = 0;
    /* Copies MikuPan_GPUCopyTexture actually ran, per MikuPan_ScreenCopyReason
     * (cpr=aura/pdef/finder/deform/other; anything that names no reason, such
     * as the renderer's own copies, is "other"), and screen-copy draws served
     * by the shared phase snapshot instead of a copy (csp=). */
    uint64_t copy_reasons[kCopyReasonCount] = {};
    uint64_t copies_phase_reused = 0;
    uint64_t finder_blur_prefilters = 0;
    uint64_t finder_dither_boosts = 0;
    uint64_t solid_draws = 0;
    /* sceGxmFinish calls outside init/shutdown (ring overflow, allocation
     * failure, render-target release, readback): window totals (ro= and fin=
     * are logged as window totals while draw/copy counts are per frame). */
    uint64_t gpu_finishes = 0;
    uint64_t gpu_finish_ticks = 0;
};

/* Adds the ticks between t0 and t1 to a GxmPerfCounters timer. */
static inline void PerfAddTicks(uint64_t &acc, uint64_t t0, uint64_t t1)
{
    if (t1 >= t0)
        acc += t1 - t0;
}

int MikuPan_IsMirrorReflectionPass(void);
static GxmPerfCounters g_perf;
static void TimedGxmFinish(const char *site, bool runtime=true);
/* MikuPan_ScreenCopyReason of the next MikuPan_GPUCopyTexture. */
static int g_copy_reason = 0;

#if defined(MIKUPAN_VITA_PERF_PROFILE) || defined(MIKUPAN_VITA_QA)
static void ConsumeProgramCounts(char *out, size_t out_sz, double inv);
#endif

extern "C" void MikuPan_GxmConsumePerfDetail(char *out, size_t out_sz, int frames)
{
    if (!out || out_sz == 0)
        return;
    const double inv = (frames > 0) ? (1.0 / (double)frames) : 0.0;
    const uint64_t freq = SDL_GetPerformanceFrequency();
    const double tick_ms = (freq > 0) ? (1000.0 / (double)freq) : 0.0;
    const unsigned long long mc_now = MikuPan_MeshCache_GetInsertCount();
    const unsigned long long mc_delta =
        (mc_now >= g_perf.meshcache_inserts_prev) ? (mc_now - g_perf.meshcache_inserts_prev) : 0;
    g_perf.meshcache_inserts_prev = mc_now;
    snprintf(out, out_sz,
             "opf=%.0f op=%.0f cut=%.0f spr=%.0f oth=%.0f sc=%.1f | swap=%.1fms draw=%.1fms bs=%.1fms end=%.1fms up=%.1fms"
             " | bu=%.0f tu=%.0f tc=%.0f rd=%.0f lb=%u mc=%llu | cpy=%.1fms cs=%.1f"
             " | mir=%.0f uu=%.0f ur=%.0f"
             " | cpr=%.1f/%.1f/%.1f/%.1f/%.1f csp=%.1f ro=%llu fin=%llu/%.1fms"
             " | bu_kb=%.1f dp=%.2fms dg=%.2fms | uni_hwm=%lu uni_fallback=%llu"
             " | fbl=%.1f fdb=%.1f solid=%.1f"
             " lights=%.1f/%.1f/%.1f/%.1f pair=%.1f spec2=%.1f mblend=%.1f scut=%.1f neg=%.2f",
             (double)g_perf.opaque_fast_draws * inv,
             (double)g_perf.opaque_draws * inv,
             (double)g_perf.cutout_draws * inv,
             (double)g_perf.sprite_draws * inv,
             (double)g_perf.other_draws * inv,
             (double)g_perf.scenes_begun * inv,
             (double)g_perf.swap_wait_ticks * inv * tick_ms,
             (double)(g_perf.draw_prep_ticks + g_perf.draw_gxm_ticks) * inv * tick_ms,
             (double)g_perf.begin_scene_ticks * inv * tick_ms,
             (double)g_perf.end_scene_ticks * inv * tick_ms,
             (double)g_perf.upload_ticks * inv * tick_ms,
             (double)g_perf.buffer_uploads * inv,
             (double)g_perf.texture_uploads * inv,
             (double)g_perf.texture_creates * inv,
             (double)g_perf.readbacks * inv,
             g_live_buffers,
             (unsigned long long)mc_delta,
             (double)g_perf.copy_scene_ticks * inv * tick_ms,
             (double)g_perf.copies_skipped * inv,
             (double)g_perf.mirror_draws * inv,
             (double)g_perf.uniform_uploads * inv,
             (double)g_perf.uni_fallback * inv,
             (double)g_perf.copy_reasons[1] * inv,
             (double)g_perf.copy_reasons[2] * inv,
             (double)g_perf.copy_reasons[3] * inv,
             (double)g_perf.copy_reasons[4] * inv,
             (double)g_perf.copy_reasons[0] * inv,
             (double)g_perf.copies_phase_reused * inv,
             (unsigned long long)g_perf.ring_overflows,
             (unsigned long long)g_perf.gpu_finishes,
             (double)g_perf.gpu_finish_ticks * tick_ms,
             (double)g_perf.buffer_upload_bytes * inv / 1024.0,
             (double)(g_perf.draw_prep_ticks >= g_perf.draw_prep_scene_ticks
                          ? g_perf.draw_prep_ticks - g_perf.draw_prep_scene_ticks
                          : 0) * inv * tick_ms,
             (double)g_perf.draw_gxm_ticks * inv * tick_ms,
             (unsigned long)g_perf.uni_hwm,
             (unsigned long long)g_perf.uni_fallback,
             (double)g_perf.finder_blur_prefilters * inv,
             (double)g_perf.finder_dither_boosts * inv,
             (double)g_perf.solid_draws * inv,
             g_perf.mesh_spots[0] * inv, g_perf.mesh_spots[1] * inv,
             g_perf.mesh_spots[2] * inv, g_perf.mesh_spots[3] * inv,
             g_perf.specialized_pairs * inv, g_perf.specular_pairs * inv,
             g_perf.blended_meshes * inv, g_perf.sprite_cutouts * inv,
             g_perf.negative_draws * inv);
#if defined(MIKUPAN_VITA_PERF_PROFILE) || defined(MIKUPAN_VITA_QA)
    ConsumeProgramCounts(out, out_sz, inv);
#endif
    for (int i = 0; i < kCopyReasonCount; ++i)
        g_perf.copy_reasons[i] = 0;
    g_perf.copies_phase_reused = 0;
    g_perf.finder_blur_prefilters = 0;
    g_perf.finder_dither_boosts = 0;
    g_perf.solid_draws = 0;
    g_perf.gpu_finishes = 0;
    g_perf.gpu_finish_ticks = 0;
    g_perf.mirror_draws = 0;
    g_perf.uniform_uploads = 0;
    g_perf.uni_hwm = 0;
    g_perf.uni_fallback = 0;
    g_perf.copy_scene_ticks = 0;
    g_perf.copies_skipped = 0;
    g_perf.buffer_uploads = 0;
    g_perf.buffer_upload_bytes = 0;
    g_perf.texture_uploads = 0;
    g_perf.texture_creates = 0;
    g_perf.readbacks = 0;
    g_perf.opaque_fast_draws = 0;
    g_perf.opaque_draws = 0;
    g_perf.cutout_draws = 0;
    g_perf.sprite_draws = 0;
    g_perf.other_draws = 0;
    g_perf.scenes_begun = 0;
    g_perf.ring_bytes = 0;
    g_perf.ring_overflows = 0;
    for (auto &count : g_perf.mesh_spots)
        count = 0;
    g_perf.specialized_pairs = 0;
    g_perf.specular_pairs = 0;
    g_perf.blended_meshes = 0;
    g_perf.sprite_cutouts = 0;
    g_perf.negative_draws = 0;
    g_perf.swap_wait_ticks = 0;
    g_perf.draw_prep_ticks = 0;
    g_perf.draw_prep_scene_ticks = 0;
    g_perf.draw_gxm_ticks = 0;
    g_perf.end_scene_ticks = 0;
    g_perf.begin_scene_ticks = 0;
    g_perf.upload_ticks = 0;
}

/* --- GXM core objects ----------------------------------------------------- */
static bool g_gxm_inited = false;
static SceGxmContext *g_ctx = nullptr;
static void *g_ctx_host_mem = nullptr;
static SceUID g_vdm_uid = -1, g_vertex_ring_uid = -1, g_frag_ring_uid = -1, g_frag_usse_uid = -1;
static void *g_vdm_ptr = nullptr, *g_vertex_ring_ptr = nullptr, *g_frag_ring_ptr = nullptr, *g_frag_usse_ptr = nullptr;

static SceGxmShaderPatcher *g_patcher = nullptr;
static SceUID g_patcher_buf_uid = -1, g_patcher_vusse_uid = -1, g_patcher_fusse_uid = -1;
static void *g_patcher_buf_ptr = nullptr, *g_patcher_vusse_ptr = nullptr, *g_patcher_fusse_ptr = nullptr;

static SceUID g_disp_uids[kDispBuffers] = {-1, -1, -1};
static void *g_disp_ptrs[kDispBuffers] = {};
static SceGxmColorSurface g_disp_surfaces[kDispBuffers];
static SceGxmSyncObject *g_disp_syncs[kDispBuffers] = {};
static SceGxmRenderTarget *g_window_rt = nullptr;
static int g_front_idx = 0;
static int g_back_idx = 1;
static int g_vsync = 1;
static bool g_skip_draw = false;
static int g_present_interval = 1;
static gxm_pacing::Adaptive g_adaptive;
static std::atomic<int> g_flips_pending{0};
static std::atomic<uint32_t> g_backoff_requested{0}, g_backoff_recovered{0};
static std::atomic<unsigned int> g_late_flips{0};
static constexpr int kBackoffStart = 180, kBackoffMax = 2880;
static constexpr int kBackoffRecoveryFlips = 600;
static int g_full_speed_backoff = 0;
static int g_backoff_length = 0, g_backoff_next = kBackoffStart, g_backoff_room = -1;
static uint32_t g_backoff_epoch = 1;
static bool g_full_speed_enabled = false;
static bool g_full_speed_retry = false;
static bool g_gate_timeout_logged = false;
static uint64_t g_frame_draw_start = 0;
static uint64_t g_last_frame_draws = 0;
static uint32_t g_frame_index = 0;
static bool g_window_sync_used_this_frame = false;

/* Dynamic per-frame ring + persistent heaps */
static SceUID g_ring_uid = -1;
static uint8_t *g_ring_base = nullptr;
static size_t g_ring_offset = 0;

static GxmLinearHeap g_cdram_heap;
static GxmLinearHeap g_lpddr_heap;

extern "C" void MikuPan_GxmLogHeaps(const char *tag)
{
    constexpr double to_mib = 1.0 / (1024.0 * 1024.0);
    size_t cdram_largest, cdram_free, lpddr_largest, lpddr_free;
    g_cdram_heap.Stats(&cdram_largest, &cdram_free);
    g_lpddr_heap.Stats(&lpddr_largest, &lpddr_free);
    const auto log = strcmp(tag, "perf") == 0 ? MikuPan_DiagLogDeferred : MikuPan_DiagLog;
    log("gxm_heap[%s] cdram used=%.1f/%.1f peak=%.1f lfree=%.1f fb=%lu"
                    " | lpddr used=%.1f/%.1f peak=%.1f lfree=%.1f fb=%lu (MiB)",
                    tag,
                    g_cdram_heap.used * to_mib, g_cdram_heap.capacity * to_mib,
                    g_cdram_heap.peak * to_mib, cdram_largest * to_mib, (unsigned long)cdram_free,
                    g_lpddr_heap.used * to_mib, g_lpddr_heap.capacity * to_mib,
                    g_lpddr_heap.peak * to_mib, lpddr_largest * to_mib, (unsigned long)lpddr_free);
}

/* Shared sequential 16-bit index buffer for DrawArrays (up to 65535 verts) */
static uint16_t *g_seq_indices = nullptr;
/* Shared zeroed vertex stream fallback when a mesh has no vertex color buffer uploaded */
static void *g_zero_stream = nullptr;
/* Shared fullscreen quad vertices for clears & blits */
static float *g_clear_quad_verts = nullptr;
static uint16_t *g_clear_quad_idx = nullptr;

struct DeferredFree
{
    void *ptr;
    bool is_cdram;
};
static std::vector<DeferredFree> g_deferred_frees[kRingSlots];

// Include retired copies until their GPU ring slot actually matures.
struct MonoBudget
{
    size_t used = 0;
    size_t pending[kRingSlots] = {};

    void retire(void *data, size_t bytes, bool cdram);
    void flush(unsigned slot)
    {
        used -= pending[slot];
        pending[slot] = 0;
    }
};
static MonoBudget g_mono_pixels, g_mono_vertices;

static void *AllocGpuMem(size_t bytes, bool prefer_cdram, size_t align, bool *out_is_cdram)
{
    void *p = nullptr;
    if (prefer_cdram)
    {
        p = g_cdram_heap.Alloc(bytes, align);
        if (p)
        {
            *out_is_cdram = true;
            return p;
        }
    }
    p = g_lpddr_heap.Alloc(bytes, align);
    *out_is_cdram = false;
    static uint32_t last_heap_log_frame = 0U - 300U;
    if (prefer_cdram && g_frame_index - last_heap_log_frame >= 300U)
    {
        last_heap_log_frame = g_frame_index;
        MikuPan_GxmLogHeaps(p ? "cdram_fallback" : "alloc_failed");
    }
    return p;
}

static void DeferFreeGpuMem(void *ptr, bool is_cdram)
{
    if (!ptr)
        return;
    g_deferred_frees[g_frame_index % kRingSlots].push_back({ptr, is_cdram});
}

/* For a block the GPU has never been given: release it right away. */
static void FreeUnusedGpuMem(void *ptr, bool is_cdram)
{
    if (!ptr)
        return;
    if (is_cdram)
        g_cdram_heap.Free(ptr);
    else
        g_lpddr_heap.Free(ptr);
}

void MonoBudget::retire(void *data, size_t bytes, bool cdram)
{
    DeferFreeGpuMem(data, cdram);
    pending[g_frame_index % kRingSlots] += bytes;
}

static void FlushDeferredFrees(uint32_t slot)
{
    auto &list = g_deferred_frees[slot];
    if (list.size() < 16U)
    {
        for (const auto &item : list)
            FreeUnusedGpuMem(item.ptr, item.is_cdram);
    }
    else
    {
        // This slot alone has matured, unless the caller has finished the GPU.
        g_cdram_heap.FreeBatch(list, [](const DeferredFree &e) { return e.is_cdram ? e.ptr : nullptr; });
        g_lpddr_heap.FreeBatch(list, [](const DeferredFree &e) { return e.is_cdram ? nullptr : e.ptr; });
    }
    list.clear();
    g_mono_pixels.flush(slot);
    g_mono_vertices.flush(slot);
}

// One streaming IBO owns this immutable LPDDR copy even while it temporarily
// points at unrelated data in the ring. Never retire it as a mesh block.
static struct DeformGridIndices
{
    unsigned owner = 0;
    void *ptr = nullptr;

    void release()
    {
        DeferFreeGpuMem(ptr, false);
        *this = {};
    }
} g_grid_indices;

static void *AllocRing(size_t bytes, size_t align = 16U)
{
    if (!g_ring_base || bytes == 0)
        return nullptr;
    size_t off = (g_ring_offset + align - 1U) & ~(align - 1U);
    if (off + bytes > kRingSliceBytes)
        return nullptr;
    g_ring_offset = off + bytes;
    g_perf.ring_bytes += bytes;
    return g_ring_base + (size_t)(g_frame_index % kRingSlots) * kRingSliceBytes + off;
}

/* --- Patcher memory callbacks --------------------------------------------- */
static void *PatcherHostAlloc(void *user, SceSize size) { (void)user; return malloc(size); }
static void PatcherHostFree(void *user, void *mem) { (void)user; free(mem); }

static SceUID AllocMappedBlock(const char *name, SceKernelMemBlockType type,
                               size_t size, SceGxmMemoryAttribFlags attrib, void **out_ptr)
{
    const size_t align = (type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW) ? (256U * 1024U) : (4U * 1024U);
    size = (size + align - 1U) & ~(align - 1U);
    SceUID uid = sceKernelAllocMemBlock(name, type, (SceSize)size, nullptr);
    if (uid < 0)
        return uid;
    void *ptr = nullptr;
    if (sceKernelGetMemBlockBase(uid, &ptr) != 0 || !ptr ||
        sceGxmMapMemory(ptr, size, attrib) != 0)
    {
        sceKernelFreeMemBlock(uid);
        return -1;
    }
    *out_ptr = ptr;
    return uid;
}

static SceUID AllocVertexUsseBlock(const char *name, size_t size, void **out_ptr, unsigned int *out_offset)
{
    size = (size + 4095U) & ~4095U;
    SceUID uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, (SceSize)size, nullptr);
    if (uid < 0)
        return uid;
    void *ptr = nullptr;
    if (sceKernelGetMemBlockBase(uid, &ptr) != 0 || !ptr ||
        sceGxmMapVertexUsseMemory(ptr, size, out_offset) != 0)
    {
        sceKernelFreeMemBlock(uid);
        return -1;
    }
    *out_ptr = ptr;
    return uid;
}

static SceUID AllocFragmentUsseBlock(const char *name, size_t size, void **out_ptr, unsigned int *out_offset)
{
    size = (size + 4095U) & ~4095U;
    SceUID uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, (SceSize)size, nullptr);
    if (uid < 0)
        return uid;
    void *ptr = nullptr;
    if (sceKernelGetMemBlockBase(uid, &ptr) != 0 || !ptr ||
        sceGxmMapFragmentUsseMemory(ptr, size, out_offset) != 0)
    {
        sceKernelFreeMemBlock(uid);
        return -1;
    }
    *out_ptr = ptr;
    return uid;
}

/* --- Display callback ----------------------------------------------------- */
struct GxmDisplayData
{
    void *address;
    int vsync;
    int interval;
    uint32_t trace_tag;
    uint32_t backoff_epoch;
    uint32_t adaptive_ticket;
};

/* Only the display queue thread updates the vcount and sampling window. */
static uint16_t g_last_flip_vcount = 0;
static bool g_have_flip_vcount = false;
static bool g_have_trace_vcount = false;
static uint32_t g_flip_resume_epoch = 0, g_flip_backoff_epoch = 0;
static constexpr int kLateWindowFlips = 12;
static constexpr int kLateThreshold = kLateWindowFlips * 2 / 3;
static bool g_vcount_window[kLateWindowFlips] = {};
static int g_vcount_samples = 0;
static int g_vcount_slot = 0;
static int g_vcount_late = 0;
static bool g_vcount_reported = false;
static int g_on_time_flips = 0;

static void ResetVcountWindow()
{
    g_vcount_samples = 0;
    g_vcount_slot = 0;
    g_vcount_late = 0;
    g_vcount_reported = false;
    g_on_time_flips = 0;
}

extern "C" unsigned int MikuPan_GxmTakeLateFlips(void)
{
    return g_late_flips.exchange(0, std::memory_order_relaxed);
}

static void GxmDisplayCallback(const void *callback_data)
{
    const GxmDisplayData *dd = (const GxmDisplayData *)callback_data;
    const uint64_t entry = dd->trace_tag ? SDL_GetPerformanceCounter() : 0;
    const uint32_t resume_epoch = MikuPan_PowerGetResumeEpoch();
    if (g_flip_resume_epoch != resume_epoch)
    {
        g_flip_resume_epoch = resume_epoch;
        g_have_flip_vcount = false;
        g_have_trace_vcount = false;
        ResetVcountWindow();
    }
    if (g_flip_backoff_epoch != dd->backoff_epoch)
    {
        g_flip_backoff_epoch = dd->backoff_epoch;
        ResetVcountWindow();
    }
    SceDisplayFrameBuf fb;
    memset(&fb, 0, sizeof(fb));
    fb.size = sizeof(fb);
    fb.base = dd->address;
    fb.pitch = kDispStride;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = kDispW;
    fb.height = kDispH;
    if (dd->vsync && dd->interval > 1 && g_have_flip_vcount)
    {
        while ((uint16_t)((uint16_t)sceDisplayGetVcount() - g_last_flip_vcount) <
               (uint16_t)(dd->interval - 1))
        {
            if (sceDisplayWaitVblankStart() < 0)
                break;
        }
    }
    const uint64_t arm = dd->trace_tag ? SDL_GetPerformanceCounter() : 0;
    sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (dd->vsync)
        sceDisplayWaitVblankStart();
    const uint16_t vcount = (uint16_t)sceDisplayGetVcount();
    const uint16_t delta = (uint16_t)(vcount - g_last_flip_vcount);
    g_adaptive.displayed(dd->adaptive_ticket, g_have_flip_vcount && dd->vsync, delta);
    if (dd->interval == 2 && g_have_flip_vcount)
    {
        if (delta != dd->interval)
            g_on_time_flips = 0;
        else if (g_on_time_flips < kBackoffRecoveryFlips && ++g_on_time_flips == kBackoffRecoveryFlips)
            g_backoff_recovered.store(dd->backoff_epoch, std::memory_order_relaxed);

        const bool late = delta > dd->interval;
        if (late)
            g_late_flips.fetch_add(1, std::memory_order_relaxed);
        if (g_vcount_samples == kLateWindowFlips)
            g_vcount_late -= g_vcount_window[g_vcount_slot];
        else
            ++g_vcount_samples;
        g_vcount_window[g_vcount_slot] = late;
        g_vcount_late += late;
        g_vcount_slot = (g_vcount_slot + 1) % kLateWindowFlips;
        if (!g_vcount_reported && g_vcount_samples == kLateWindowFlips && g_vcount_late >= kLateThreshold)
        {
            g_vcount_reported = true;
            g_backoff_requested.store(dd->backoff_epoch, std::memory_order_release);
        }
    }
    else
    {
        ResetVcountWindow();
    }
    const bool delta_valid = g_have_trace_vcount;
    g_have_trace_vcount = true;
    g_last_flip_vcount = vcount;
    g_have_flip_vcount = dd->vsync != 0;
    if (dd->trace_tag)
        MikuPan_TraceDisplay(dd->trace_tag, entry, arm, SDL_GetPerformanceCounter(),
                             vcount, delta, delta_valid);
    g_flips_pending.fetch_sub(1, std::memory_order_release);
}

#ifdef MIKUPAN_VITA_UPDATER
// Run only between completed title frames, with the simulation paused. Reuse
// the display queue and its sync objects. Reapplying the dialog to its own
// output each frame would progressively darken the title behind the prompt.
extern "C" bool VitaDialogPresent(void* snapshot, bool capture)
{
    if (!g_gxm_inited || !g_ctx || !snapshot)
        return false;
    static_assert(kDispStride == 960 && kDispH == 544);
    constexpr size_t bytes = kDispStride * kDispH * 4;
    if (capture) {
        TimedGxmFinish(__func__, false);
        sceGxmDisplayQueueFinish();
        memcpy(snapshot, g_disp_ptrs[g_front_idx], bytes);
    }
    memcpy(g_disp_ptrs[g_back_idx], snapshot, bytes);
    SceCommonDialogUpdateParam param{};
    param.renderTarget.colorFormat = SCE_GXM_COLOR_FORMAT_A8B8G8R8;
    param.renderTarget.surfaceType = SCE_GXM_COLOR_SURFACE_LINEAR;
    param.renderTarget.width = kDispW;
    param.renderTarget.height = kDispH;
    param.renderTarget.strideInPixels = kDispStride;
    param.renderTarget.colorSurfaceData = g_disp_ptrs[g_back_idx];
    param.displaySyncObject = g_disp_syncs[g_back_idx];
    const int result = sceCommonDialogUpdate(&param);
    if (result < 0) {
        MikuPan_DiagLog("Update: common dialog frame 0x%08x", unsigned(result));
        return false;
    }
    GxmDisplayData flip{g_disp_ptrs[g_back_idx], 1, 1, 0, g_backoff_epoch, 0};
    g_flips_pending.fetch_add(1, std::memory_order_relaxed);
    if (sceGxmDisplayQueueAddEntry(g_disp_syncs[g_front_idx], g_disp_syncs[g_back_idx], &flip) < 0) {
        g_flips_pending.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    g_front_idx = g_back_idx;
    g_back_idx = (g_back_idx + 1) % kDispBuffers;
    sceGxmDisplayQueueFinish();
    return true;
}
#endif

/* The notification is a fragment-completion token, not a GPU timestamp.
 * Sample it independently of the display queue so vblank waiting cannot
 * hide GPU readiness. The render and display threads never wait for it. */
static constexpr unsigned int kTraceNotifSlot = 65;
static constexpr unsigned int kPhotoNotifSlot = 66;
static volatile unsigned int *g_photo_notif_addr;
static uint32_t g_photo_notif_serial;
struct PhotoReadback
{
    uint32_t texture, version, completion;
};
static PhotoReadback g_preview_readback;
static PhotoReadback g_fade_readback;

// One successful full preview over a certified, opaque black scene.
// Compare the submitted vertices byte for byte, including the UVs.
struct PhotoComposition
{
    uint32_t source, version, scene;
    int logical_w, logical_h, width, height;
    float vertices[6][12];
};
static PhotoComposition g_composition, g_prefetched_composition;
static int g_prefetched_crop[6];
static uint32_t g_composition_serial;

static SceGxmNotification NextPhotoNotification()
{
    // Reserve zero for a synchronous capture. A later write by this GXM
    // context also certifies all preceding fragment jobs.
    if (++g_photo_notif_serial == 0)
        ++g_photo_notif_serial;
    return {g_photo_notif_addr, g_photo_notif_serial};
}
static volatile unsigned int *g_trace_notif_addr = nullptr;
static uint32_t g_trace_notif_serial = 0;
static bool g_trace_mark_scenes = false;
static uint64_t g_trace_scene_begin = 0;
static uint32_t g_trace_scene_draws = 0;
static uint32_t g_trace_room_meshes = 0, g_trace_char_meshes = 0;
struct TraceGpuJob
{
    SceGxmNotification notif;
    uint64_t submit;
    uint32_t tag;
    bool per_scene;
};
struct TraceScene
{
    SceGxmNotification notif = {};
    uint64_t submit = 0;
};
static constexpr uint32_t kTraceGpuJobs = 128;
static TraceGpuJob g_trace_gpu_jobs[kTraceGpuJobs];
static std::atomic<uint32_t> g_trace_gpu_read{0}, g_trace_gpu_write{0};
static std::atomic<bool> g_trace_gpu_stop{false};
static uint64_t g_trace_gpu_timeout = 0;
static SceUID g_trace_gpu_tid = -1, g_trace_gpu_wake = -1;

static int TraceGpuThread(SceSize, void *)
{
    uint32_t read = 0;
    for (;;)
    {
        const bool stop = g_trace_gpu_stop.load(std::memory_order_acquire);
        const uint32_t write = g_trace_gpu_write.load(std::memory_order_acquire);
        if (read == write)
        {
            if (stop)
                return 0;
            sceKernelWaitSema(g_trace_gpu_wake, 1, nullptr);
            continue;
        }
        const TraceGpuJob &job = g_trace_gpu_jobs[read % kTraceGpuJobs];
        /* GXM runs this context's jobs in order. A newer serial also
         * proves completion, including across uint32_t wrap. */
        if (uint32_t(*job.notif.address - job.notif.value) < 0x80000000u)
        {
            const uint64_t now = SDL_GetPerformanceCounter();
            if (job.per_scene)
                MikuPan_TraceSceneObserved(job.tag, now);
            else
                MikuPan_TraceGpu(job.tag, now);
        }
        else if (!stop && SDL_GetPerformanceCounter() - job.submit < g_trace_gpu_timeout)
        {
            sceKernelDelayThread(500);
            continue;
        }
        g_trace_gpu_read.store(++read, std::memory_order_release);
    }
}

extern "C" void MikuPan_GxmStartTraceGpu(int scene_markers)
{
    if (!g_gxm_inited)
        return;
    g_trace_mark_scenes = scene_markers != 0;
    volatile unsigned int *region = sceGxmGetNotificationRegion();
    if (!region)
        return;
    g_trace_gpu_read.store(0, std::memory_order_relaxed);
    g_trace_gpu_write.store(0, std::memory_order_relaxed);
    g_trace_gpu_stop.store(false, std::memory_order_relaxed);
    g_trace_gpu_timeout = SDL_GetPerformanceFrequency();
    g_trace_gpu_wake = sceKernelCreateSema("ffv_trace_gpu_wake", 0, 0, 1, nullptr);
    if (g_trace_gpu_wake < 0)
        return;
    g_trace_gpu_tid = MikuPan_DiagStartWorker("ffv_trace_gpu", TraceGpuThread);
    if (g_trace_gpu_tid < 0)
    {
        sceKernelDeleteSema(g_trace_gpu_wake);
        g_trace_gpu_tid = g_trace_gpu_wake = -1;
        return;
    }
    g_trace_notif_addr = region + kTraceNotifSlot;
    g_trace_notif_serial = 0;
    *g_trace_notif_addr = 0;
}

static void StopTraceGpu()
{
    g_trace_mark_scenes = false;
    if (g_trace_gpu_tid < 0)
        return;
    g_trace_gpu_stop.store(true, std::memory_order_release);
    sceKernelSignalSema(g_trace_gpu_wake, 1);
    sceKernelWaitThreadEnd(g_trace_gpu_tid, nullptr, nullptr);
    sceKernelDeleteThread(g_trace_gpu_tid);
    sceKernelDeleteSema(g_trace_gpu_wake);
    g_trace_gpu_tid = g_trace_gpu_wake = -1;
    g_trace_notif_addr = nullptr;
}

static bool ObserveTraceScene(const TraceScene &scene, uint32_t tag, bool per_scene = false)
{
    if (!g_trace_notif_addr || !scene.notif.address)
        return false;
    const uint32_t write = g_trace_gpu_write.load(std::memory_order_relaxed);
    if (write - g_trace_gpu_read.load(std::memory_order_acquire) >= kTraceGpuJobs)
        return false;
    g_trace_gpu_jobs[write % kTraceGpuJobs] = {scene.notif, scene.submit, tag, per_scene};
    g_trace_gpu_write.store(write + 1, std::memory_order_release);
    sceKernelSignalSema(g_trace_gpu_wake, 1);
    return true;
}

static void TraceSceneBegin(uint64_t begin)
{
    g_trace_scene_begin = begin;
    g_trace_scene_draws = 0;
}

/* Preserve the fragment notification used for visibility results. The
 * observer can sample that same token without moving it to another stage. */
static int EndGxmScene(uint64_t submit, uint32_t target, const SceGxmNotification *dq_notif,
                       TraceScene *legacy, const SceGxmNotification *photo = nullptr)
{
    SceGxmNotification marker;
    const SceGxmNotification *notif = dq_notif ? dq_notif : photo;
    if (!notif && g_trace_notif_addr && (legacy || g_trace_mark_scenes))
    {
        marker = {g_trace_notif_addr, ++g_trace_notif_serial};
        notif = &marker;
    }
    const int rc = sceGxmEndScene(g_ctx, nullptr, notif);
    if (g_trace_mark_scenes)
    {
        const uint32_t flags = (dq_notif ? MIKUPAN_TRACE_SCENE_DQ : 0u) |
                               (rc ? MIKUPAN_TRACE_SCENE_END_FAILED : 0u);
        const uint32_t id = MikuPan_TraceScene(g_trace_scene_begin, submit, target,
                                             g_trace_scene_draws, flags);
        if (id && !rc && notif && ObserveTraceScene({*notif, submit}, id, true))
            MikuPan_TraceSceneMonitored(id);
    }
    else if (legacy)
    {
        legacy->submit = submit;
        legacy->notif = rc == 0 && notif ? *notif : SceGxmNotification{};
    }
    return rc;
}

/* Sample per presentation, grouped by the active camera. Room and character
 * counts are mesh submissions inside the corresponding 3D section scopes. */
static void LogFinderSceneWindow(bool finder_up, uint32_t frame)
{
    struct View { uint32_t frames, room, chars; double fov_sum; };
    static View views[2] = {};
    static uint32_t presents = 0;
    const float fov = MikuPan_VitaGameplayFovDegrees();
    if (fov > 0.0f)
    {
        View &view = views[finder_up];
        ++view.frames;
        view.room += g_trace_room_meshes;
        view.chars += g_trace_char_meshes;
        view.fov_sum += fov;
    }
    g_trace_room_meshes = g_trace_char_meshes = 0;
    if (++presents < 300)
        return;
    presents = 0;
    if (views[0].frames || views[1].frames)
        MikuPan_DiagLogDeferred("finder_view frame=%u down_n=%u down_fov_deg=%.2f down_room_mesh=%u down_char_mesh=%u "
                                "up_n=%u up_fov_deg=%.2f up_room_mesh=%u up_char_mesh=%u",
                                frame,
                                views[0].frames, views[0].frames ? views[0].fov_sum / views[0].frames : 0.0,
                                views[0].room, views[0].chars,
                                views[1].frames, views[1].frames ? views[1].fov_sum / views[1].frames : 0.0,
                                views[1].room, views[1].chars);
    views[0] = views[1] = {};
}

/* --- Shaders -------------------------------------------------------------- */
#include "embedded_gxp_shaders.inc"

static const unsigned char *FindEmbeddedGxp(const char *name, size_t *out_size)
{
    for (const auto &shader : kEmbeddedGxpShaders)
    {
        if (strcmp(name, shader.name) == 0)
        {
            *out_size = shader.size;
            return shader.data;
        }
    }
    return nullptr;
}

static inline bool PipelineMarkers();
static void RecordMeshDraw(SceGxmPrimitiveType prim, unsigned vertices);

enum GxmVsId
{
    VS_CLEAR = 0,
    VS_SPRITE,
    VS_UNTEX,
    VS_BBOX,
    VS_MESH_0x2,
    VS_MESH_0xA,
    VS_MESH_0x12,
    VS_SHADOW_SIL,
    VS_SHADOW_RECV,
    VS_MESH_0x12_AMB,
    VS_MESH_0x2_PAR,
    VS_MESH_0xA_PAR,
    VS_MESH_0x12_PAR,
    VS_MESH_0x2_PARF,
    VS_MESH_0xA_PARF,
    VS_MESH_0x12_PARF,
    VS_MESH_0x2_DIFF,
    VS_MESH_0xA_DIFF,
    VS_MESH_0x12_DIFF,
    VS_MESH_0x2_DIFFF,
    VS_MESH_0xA_DIFFF,
    VS_MESH_0x12_DIFFF,
    /* Vertex-stage skinning. Appended after all non-skin VS ids so
     * FastMeshVertex() arithmetic and the short-VS validation loop stay
     * independent of these optional programs. */
    VS_MESH_0x2_SKIN,
    VS_MESH_0xA_SKIN,
    VS_MESH_0x2_SKIN_PAR,
    VS_MESH_0xA_SKIN_PAR,
    VS_COUNT
};

/* Program-side bone palette length: float4 uBoneRows[VS_SKIN_MAX_BONES * 4].
 * 64 bones x 64 B = 4 KiB fits every character skeleton in the game. */
static constexpr int VS_SKIN_MAX_BONES = 64;

static constexpr uint32_t GxmVsBit(unsigned int id)
{
    return 1u << id;
}

static constexpr uint32_t GxmVsRangeMask(unsigned int first, unsigned int last)
{
    return ((1u << (last - first + 1u)) - 1u) << first;
}

static inline bool GxmVsMaskTest(uint32_t mask, unsigned int id)
{
    return ((mask >> id) & 1u) != 0;
}

static_assert(VS_CLEAR == 0 && VS_SPRITE == 1 && VS_UNTEX == 2 && VS_BBOX == 3 &&
              VS_MESH_0x2 == 4 && VS_MESH_0xA == 5 && VS_MESH_0x12 == 6 &&
              VS_SHADOW_SIL == 7 && VS_SHADOW_RECV == 8 && VS_MESH_0x12_AMB == 9 &&
              VS_MESH_0x2_PAR == 10 && VS_MESH_0xA_PAR == 11 && VS_MESH_0x12_PAR == 12 &&
              VS_MESH_0x2_PARF == 13 && VS_MESH_0xA_PARF == 14 && VS_MESH_0x12_PARF == 15 &&
              VS_MESH_0x2_DIFF == 16 && VS_MESH_0xA_DIFF == 17 && VS_MESH_0x12_DIFF == 18 &&
              VS_MESH_0x2_DIFFF == 19 && VS_MESH_0xA_DIFFF == 20 && VS_MESH_0x12_DIFFF == 21 &&
              VS_MESH_0x2_SKIN == 22 && VS_MESH_0xA_SKIN == 23 &&
              VS_MESH_0x2_SKIN_PAR == 24 && VS_MESH_0xA_SKIN_PAR == 25 && VS_COUNT == 26,
              "GxmVsId order is part of the fast-path bitmask contract");

static constexpr uint32_t kWorldSpaceMeshVsMask =
    GxmVsBit(VS_MESH_0xA) | GxmVsBit(VS_MESH_0xA_PAR) |
    GxmVsBit(VS_MESH_0xA_PARF) | GxmVsBit(VS_MESH_0xA_DIFF) |
    GxmVsBit(VS_MESH_0xA_DIFFF) |
    GxmVsRangeMask(VS_MESH_0x2_SKIN, VS_MESH_0xA_SKIN_PAR);

static inline bool IsSkinVS(GxmVsId id)
{
    return (unsigned int)(id - VS_MESH_0x2_SKIN) <=
           (unsigned int)(VS_MESH_0xA_SKIN_PAR - VS_MESH_0x2_SKIN);
}

static inline bool IsWorldSpaceMeshVS(GxmVsId id)
{
    return GxmVsMaskTest(kWorldSpaceMeshVsMask, (unsigned int)id);
}

static inline bool IsMeshVS(GxmVsId id)
{
    return (id >= VS_MESH_0x2 && id <= VS_MESH_0x12) || (id >= VS_MESH_0x12_AMB && id < VS_COUNT);
}

static bool ClipFinderMesh();
static inline void ApplyViewportAndClip();
// The first real draw may share the write serial of a deferred clear.
static uint32_t g_black_scene_serial = 0;
// A target can span multiple GXM scenes. Latch any failure until the next bind.
static bool g_pass_failed = false;
static bool g_pass_completed = false;

static inline int DrawGxm(SceGxmPrimitiveType prim, SceGxmIndexFormat format,
                          const void *indices, unsigned int count, GxmVsId vs = VS_COUNT)
{
    if (vs != VS_COUNT)
        g_black_scene_serial = 0;
    const bool clipped = IsMeshVS(vs) && ClipFinderMesh();
    const int rc = sceGxmDraw(g_ctx, prim, format, indices, count);
    if (clipped) ApplyViewportAndClip();
    if (rc != 0)
        g_pass_failed = true;
    if (PipelineMarkers() && rc == 0 && IsMeshVS(vs)) RecordMeshDraw(prim,count);
    if (g_trace_mark_scenes && rc == 0)
    {
        ++g_trace_scene_draws;
        if (IsMeshVS(vs))
        {
            if (MikuPan_VitaSectionIsOpen(MIKUPAN_VITA_SECT_ROOM_3D))
                ++g_trace_room_meshes;
            else if (MikuPan_VitaSectionIsOpen(MIKUPAN_VITA_SECT_CHARA_3D))
                ++g_trace_char_meshes;
        }
    }
    return rc;
}

enum GxmFsId
{
    FS_CLEAR = 0,
    FS_SPRITE_FAST,
    FS_SPRITE,
    FS_SPRITE_ALPHA,
    FS_HEAT_HAZE,
    FS_FINDER_BLUR,
    FS_UNTEX,
    FS_MESH_OPAQUE_FAST,
    FS_MESH_OPAQUE_SPOT1,
    FS_MESH_OPAQUE_SPOT,
    FS_MESH_OPAQUE,
    FS_MESH_CUTOUT_FAST,
    FS_MESH_CUTOUT_SPOT1,
    FS_MESH_CUTOUT_SPOT,
    FS_MESH_CUTOUT,
    FS_MESH_SHADOW_CASTER,
    FS_MESH_MIRROR,
    FS_SHADOW_SIL,
    FS_SHADOW_RECV,
    FS_POSTPROCESS_FAST,
    FS_POSTPROCESS,
    FS_FINDER_BLUR_PREFILTER,
    FS_FINDER_BLUR_COMPOSITE,
    FS_FINDER_DITHER_BOOST,
    FS_MESH_OPAQUE_SPOT2,
    FS_MESH_CUTOUT_SPOT2,
    FS_SPRITE_CUTOUT,
    FS_POSTPROCESS_NEGATIVE,
    FS_POSTPROCESS_BAND,
    FS_MESH_OPAQUE_SPOT2DU,
    FS_MESH_CUTOUT_SPOT2DU,
    FS_MESH_OPAQUE_SPOT2SU,
    FS_MESH_CUTOUT_SPOT2SU,
    FS_HEAT_DEFORM_COLOR,
    FS_HEAT_PARTICLE_COLOR,
    FS_HEAT_PAIR,
    FS_UNTEX_POSITIVE,
    FS_POSTPROCESS_INVERT128,
    /* Three-spot and grade specialisations. Appended so every existing
     * identifier keeps its index in g_fs_progs / g_fs_params. */
    FS_MESH_OPAQUE_SPOT3DU,
    FS_MESH_CUTOUT_SPOT3DU,
    FS_MESH_OPAQUE_SPOT3SU,
    FS_MESH_CUTOUT_SPOT3SU,
    FS_POSTPROCESS_GRADE,
    FS_MOVIE_YUV,
    FS_HEAT_GHOST,
    FS_HALL_BLUR_PAIR,
    FS_MESH_OPAQUE_SPOT1DU,
    FS_MESH_CUTOUT_SPOT1DU,
    // These binaries share the uniform and sampler ABI of their logical
    // mesh program. Only the patcher and its cache see the physical ID.
    FS_MESH_OPAQUE_SPOT2DU_T1,
    FS_MESH_CUTOUT_SPOT2DU_T1,
    FS_MESH_OPAQUE_FAST_T2,
    FS_MESH_CUTOUT_FAST_T2,
    FS_MESH_OPAQUE_FAST_TEX0,
    FS_MESH_CUTOUT_FAST_TEX0,
    FS_COUNT
};

#if defined(MIKUPAN_VITA_PERF_PROFILE) || defined(MIKUPAN_VITA_QA)
// Count the final program after patch/uniform fallbacks. Aggregate once per
// window. othd = casters + silhouettes / receivers / post / mirror surfaces.
static uint32_t g_program_draws[FS_COUNT] = {};
static uint32_t g_clipped_spots[4] = {};
// Two-light draws outside DU/SU and clip. The first two also fall outside pair.
static struct {
    uint32_t special, loop, unavailable, params, texel, light, vertex;
} g_pair_detail = {};
static uint32_t g_window_clears_saved = 0;
static void ConsumeProgramCounts(char *out, size_t out_sz, double inv)
{
    const auto &n = g_program_draws;
    const auto &p = g_pair_detail;
    // main_vita has only 512 bytes for the entire perf detail. Never append
    // a partial field. Keep the full breakdown together on a deferred line.
    char counts[640];
    const int len = snprintf(counts, sizeof(counts),
             " othd=%.1f/%.1f/%.1f/%.1f s2du=%.1f s3du=%.1f sprf=%.1f hp=%.1f"
             " clip=%.1f/%.1f/%.1f s2=%.1f"
             " spr_full=%.1f spr_cut=%.1f untex=%.1f heat_all=%.1f"
             " heat=%.1f/%.1f/%.1f post=%.1f/%.1f/%.1f/%.1f/%.1f/%.1f"
             " s2su=%.1f s2special=%.1f s2loop=%.1f s2why=%.1f/%.1f/%.1f/%.1f/%.1f wskip=%.1f",
             (double(n[FS_MESH_SHADOW_CASTER]) + n[FS_SHADOW_SIL]) * inv, n[FS_SHADOW_RECV] * inv,
             (double(n[FS_POSTPROCESS_FAST]) + n[FS_POSTPROCESS] + n[FS_POSTPROCESS_GRADE] +
              n[FS_POSTPROCESS_NEGATIVE] + n[FS_POSTPROCESS_BAND] + n[FS_POSTPROCESS_INVERT128]) * inv,
             n[FS_MESH_MIRROR] * inv,
             (double(n[FS_MESH_OPAQUE_SPOT2DU]) + n[FS_MESH_CUTOUT_SPOT2DU]) * inv,
             (double(n[FS_MESH_OPAQUE_SPOT3DU]) + n[FS_MESH_CUTOUT_SPOT3DU]) * inv,
             n[FS_SPRITE_FAST] * inv, n[FS_HEAT_PAIR] * inv,
             g_clipped_spots[1] * inv, g_clipped_spots[2] * inv, g_clipped_spots[3] * inv,
             (double(n[FS_MESH_OPAQUE_SPOT2]) + n[FS_MESH_CUTOUT_SPOT2]) * inv,
             n[FS_SPRITE] * inv, n[FS_SPRITE_CUTOUT] * inv,
             (double(n[FS_UNTEX]) + n[FS_UNTEX_POSITIVE] + n[FS_CLEAR]) * inv,
             (double(n[FS_HEAT_HAZE]) + n[FS_HEAT_GHOST] + n[FS_HEAT_DEFORM_COLOR] + n[FS_HEAT_PARTICLE_COLOR] + n[FS_HEAT_PAIR]) * inv,
             n[FS_HEAT_HAZE] * inv, n[FS_HEAT_DEFORM_COLOR] * inv, n[FS_HEAT_PARTICLE_COLOR] * inv,
             n[FS_POSTPROCESS_FAST] * inv, n[FS_POSTPROCESS] * inv, n[FS_POSTPROCESS_GRADE] * inv,
             n[FS_POSTPROCESS_NEGATIVE] * inv, n[FS_POSTPROCESS_INVERT128] * inv, n[FS_POSTPROCESS_BAND] * inv,
             (double(n[FS_MESH_OPAQUE_SPOT2SU]) + n[FS_MESH_CUTOUT_SPOT2SU]) * inv,
             p.special * inv, p.loop * inv, p.unavailable * inv, p.params * inv, p.texel * inv,
             p.light * inv, p.vertex * inv, g_window_clears_saved * inv);
    const size_t used = strlen(out);
    if (len > 0 && size_t(len) < sizeof(counts) && size_t(len) < out_sz - used)
        memcpy(out + used, counts, size_t(len) + 1);
    else if (len > 0)
        MikuPan_DiagLogDeferred("gxm programs frame=%u%s", (unsigned)g_frame_index, counts);
    memset(g_program_draws, 0, sizeof(g_program_draws));
    memset(g_clipped_spots, 0, sizeof(g_clipped_spots));
    g_pair_detail = {};
    g_window_clears_saved = 0;
}
#endif

static constexpr uint64_t GxmEnumBit(unsigned int id)
{
    return uint64_t(1) << id;
}

static inline bool GxmEnumMaskTest(uint64_t mask, unsigned int id)
{
    return ((mask >> id) & 1u) != 0;
}

static_assert(FS_CLEAR == 0 && FS_SPRITE_FAST == 1 && FS_SPRITE == 2 && FS_SPRITE_ALPHA == 3 &&
              FS_HEAT_HAZE == 4 && FS_FINDER_BLUR == 5 && FS_UNTEX == 6 &&
              FS_MESH_OPAQUE_FAST == 7 && FS_MESH_OPAQUE_SPOT1 == 8 &&
              FS_MESH_OPAQUE_SPOT == 9 && FS_MESH_OPAQUE == 10 &&
              FS_MESH_CUTOUT_FAST == 11 && FS_MESH_CUTOUT_SPOT1 == 12 &&
              FS_MESH_CUTOUT_SPOT == 13 && FS_MESH_CUTOUT == 14 &&
              FS_MESH_SHADOW_CASTER == 15 && FS_MESH_MIRROR == 16 &&
              FS_SHADOW_SIL == 17 && FS_SHADOW_RECV == 18 &&
              FS_POSTPROCESS_FAST == 19 && FS_POSTPROCESS == 20 &&
              FS_FINDER_BLUR_PREFILTER == 21 && FS_FINDER_BLUR_COMPOSITE == 22 &&
              FS_FINDER_DITHER_BOOST == 23,
              "GxmFsId base order is part of the fast-path bitmask contract");
static_assert(FS_MESH_OPAQUE_SPOT2 == 24 && FS_MESH_CUTOUT_SPOT2 == 25 &&
              FS_SPRITE_CUTOUT == 26 && FS_POSTPROCESS_NEGATIVE == 27 &&
              FS_POSTPROCESS_BAND == 28 && FS_MESH_OPAQUE_SPOT2DU == 29 &&
              FS_MESH_CUTOUT_SPOT2DU == 30 && FS_MESH_OPAQUE_SPOT2SU == 31 &&
              FS_MESH_CUTOUT_SPOT2SU == 32 && FS_HEAT_DEFORM_COLOR == 33 &&
              FS_HEAT_PARTICLE_COLOR == 34 && FS_HEAT_PAIR == 35 &&
              FS_UNTEX_POSITIVE == 36 && FS_POSTPROCESS_INVERT128 == 37,
              "GxmFsId spot2 order is part of the fast-path bitmask contract");
static_assert(FS_MESH_OPAQUE_SPOT3DU == 38 && FS_MESH_CUTOUT_SPOT3DU == 39 &&
              FS_MESH_OPAQUE_SPOT3SU == 40 && FS_MESH_CUTOUT_SPOT3SU == 41 &&
              FS_POSTPROCESS_GRADE == 42 && FS_MOVIE_YUV == 43 &&
              FS_HEAT_GHOST == 44 && FS_MESH_OPAQUE_SPOT1DU == 46 && FS_MESH_CUTOUT_SPOT1DU == 47 && FS_MESH_OPAQUE_SPOT2DU_T1 == 48 && FS_COUNT == 54,
              "GxmFsId spot3 order is part of the fast-path bitmask contract");

static constexpr uint64_t kOpaqueMeshFastFsMask =
    GxmEnumBit(FS_MESH_OPAQUE_SPOT1DU) | GxmEnumBit(FS_MESH_OPAQUE_FAST) | GxmEnumBit(FS_MESH_OPAQUE_SPOT1) |
    GxmEnumBit(FS_MESH_OPAQUE_SPOT) | GxmEnumBit(FS_MESH_OPAQUE_SPOT2) |
    GxmEnumBit(FS_MESH_OPAQUE_SPOT2DU) | GxmEnumBit(FS_MESH_OPAQUE_SPOT2SU) |
    GxmEnumBit(FS_MESH_OPAQUE_SPOT3DU) | GxmEnumBit(FS_MESH_OPAQUE_SPOT3SU);
static constexpr uint64_t kCutoutMeshFsMask =
    GxmEnumBit(FS_MESH_CUTOUT_SPOT1DU) | GxmEnumBit(FS_MESH_CUTOUT_FAST) | GxmEnumBit(FS_MESH_CUTOUT_SPOT1) |
    GxmEnumBit(FS_MESH_CUTOUT_SPOT) | GxmEnumBit(FS_MESH_CUTOUT) |
    GxmEnumBit(FS_MESH_CUTOUT_SPOT2) | GxmEnumBit(FS_MESH_CUTOUT_SPOT2DU) |
    GxmEnumBit(FS_MESH_CUTOUT_SPOT2SU) | GxmEnumBit(FS_MESH_CUTOUT_SPOT3DU) |
    GxmEnumBit(FS_MESH_CUTOUT_SPOT3SU);
static constexpr uint64_t kMeshFsMask =
    kOpaqueMeshFastFsMask | kCutoutMeshFsMask | GxmEnumBit(FS_MESH_OPAQUE) |
    GxmEnumBit(FS_MESH_MIRROR) | GxmEnumBit(FS_MESH_SHADOW_CASTER);
static constexpr uint64_t kSpritePerfFsMask =
    GxmEnumBit(FS_SPRITE_FAST) | GxmEnumBit(FS_SPRITE) | GxmEnumBit(FS_SPRITE_CUTOUT) |
    GxmEnumBit(FS_SPRITE_ALPHA) | GxmEnumBit(FS_UNTEX) | GxmEnumBit(FS_UNTEX_POSITIVE) |
    GxmEnumBit(FS_CLEAR) | GxmEnumBit(FS_HEAT_HAZE) | GxmEnumBit(FS_FINDER_BLUR) |
    GxmEnumBit(FS_FINDER_BLUR_COMPOSITE) | GxmEnumBit(FS_FINDER_DITHER_BOOST) |
    GxmEnumBit(FS_MOVIE_YUV);
static_assert((kOpaqueMeshFastFsMask & kCutoutMeshFsMask) == 0,
              "opaque and cutout mesh masks must stay disjoint");

static const char *kVsNames[VS_COUNT] = {
    "clear_v", "sprite_v", "untex_v", "bbox_v",
    "mesh_0x2_v", "mesh_0xA_v", "mesh_0x12_v",
    "shadow_sil_v", "shadow_recv_v",
    "mesh_0x12_amb_v",
    "mesh_0x2_par_v",
    "mesh_0xA_par_v",
    "mesh_0x12_par_v",
    "mesh_0x2_parflat_v",
    "mesh_0xA_parflat_v",
    "mesh_0x12_parflat_v",
    "mesh_0x2_diff_v",
    "mesh_0xA_diff_v",
    "mesh_0x12_diff_v",
    "mesh_0x2_diffflat_v",
    "mesh_0xA_diffflat_v",
    "mesh_0x12_diffflat_v",
    "mesh_0x2_skin_v",
    "mesh_0xA_skin_v",
    "mesh_0x2_skin_par_v",
    "mesh_0xA_skin_par_v"
};

static const char *kFsNames[FS_COUNT] = {
    "clear_f", "sprite_fast_f", "sprite_f", "sprite_alpha_f", "heat_haze_f", "finder_blur_f", "untex_f",
    "mesh_opaque_fast_f", "mesh_opaque_spot1_f", "mesh_opaque_spot_f", "mesh_opaque_f",
    "mesh_cutout_fast_f", "mesh_cutout_spot1_f", "mesh_cutout_spot_f", "mesh_cutout_f",
    "mesh_shadow_caster_f", "mesh_mirror_f",
    "shadow_sil_f", "shadow_recv_f", "postprocess_fast_f", "postprocess_f",
    "finder_blur_prefilter_f", "finder_blur_composite_f", "finder_dither_boost_f",
    "mesh_opaque_spot2_f", "mesh_cutout_spot2_f", "sprite_cutout_f", "postprocess_negative_f",
    "postprocess_band_f",
    "mesh_opaque_spot2du_f", "mesh_cutout_spot2du_f", "mesh_opaque_spot2su_f", "mesh_cutout_spot2su_f",
    "heat_deform_color_f",
    "heat_particle_color_f",
    "heat_pair_f",
    "untex_positive_f",
    "postprocess_invert128_f",
    "mesh_opaque_spot3du_f",
    "mesh_cutout_spot3du_f",
    "mesh_opaque_spot3su_f",
    "mesh_cutout_spot3su_f",
    "postprocess_grade_f",
    "movie_yuv_f",
    "heat_ghost_f", "hall_blur_pair_f",
    "mesh_opaque_spot1du_f", "mesh_cutout_spot1du_f",
    "mesh_opaque_spot2du_f_t1", "mesh_cutout_spot2du_f_t1",
    "mesh_opaque_fast_f_t2", "mesh_cutout_fast_f_t2",
    "mesh_opaque_fast_tex0_f", "mesh_cutout_fast_tex0_f",
};
static constexpr int kFsLayouts = FS_MESH_OPAQUE_SPOT2DU_T1;

struct LoadedProgram
{
    void *raw_bytes = nullptr;
    SceGxmShaderPatcherId patcher_id = nullptr;
    const SceGxmProgram *program = nullptr;
};

/* A default-uniform parameter with its resource index resolved once, when
 * the shader loads. UniPut runs for every uniform of every draw, and
 * sceGxmProgramParameterGetResourceIndex is an import call each time. */
struct GxmUniformParam
{
    const SceGxmProgramParameter *p = nullptr;
    /* Resource index * 2: the UniformImage shadow offset (see UniPut). */
    unsigned int shadow_base = 0;
    /* Byte offset in the default uniform buffer where the parameter's floats
     * sit as one plain contiguous F32 block, or -1. Set only after a probe
     * write through sceGxmSetUniformDataF proved the layout (see
     * ResolveUniformParam), so UniPut can memcpy there instead. */
    int32_t direct_byte_offset = -1;
    uint32_t direct_max_floats = 0;
};

struct VsParams
{
    GxmUniformParam uModel;
    GxmUniformParam uView;
    GxmUniformParam uProjection;
    GxmUniformParam uModelView;
    GxmUniformParam uMvp;
    GxmUniformParam uShadowMatrix;
    GxmUniformParam uNormalMat;
    GxmUniformParam uFog;
    GxmUniformParam uColor;
    GxmUniformParam uAmbient;
    GxmUniformParam uLightCounts;
    GxmUniformParam uParDir;
    GxmUniformParam uParDiffuse;
    GxmUniformParam uParSpecular;
    GxmUniformParam uParHalfway;
    GxmUniformParam uPointPos;
    GxmUniformParam uPointDiffuse;
    GxmUniformParam uPointSpecular;
    GxmUniformParam uPointPower;
    /* clear_v's depth value; resolved once so the per-scene clear quad does
     * not call sceGxmProgramFindParameterByName. */
    GxmUniformParam uClearZ;
    /* Vertex-stage skinning only. uBoneRows covers
     * VS_SKIN_MAX_BONES * 4 vec4; uSkinParams.x carries 4*(bones-1). */
    GxmUniformParam uBoneRows;
    GxmUniformParam uSkinParams;
};

struct FsParams
{
    GxmUniformParam uClearColor;
    int tex0_unit = -1;
    int tex1_unit = -1;
    int tex2_unit = -1;
    GxmUniformParam uMovieYuv;
    GxmUniformParam uMovieYuvCoef;
    GxmUniformParam uFog;
    GxmUniformParam uFogColor;
    GxmUniformParam uParams0;
    GxmUniformParam uParams1;
    GxmUniformParam uMaterialAlpha;
    GxmUniformParam uBwAlpha;
    GxmUniformParam uFlags0;
    GxmUniformParam uFlags1;
    GxmUniformParam uFlags2;
    GxmUniformParam uFlags3;
    GxmUniformParam uPadFlags;
    GxmUniformParam uFixedAlpha;
    GxmUniformParam uRenderSize;
    GxmUniformParam uTextureSize;
    GxmUniformParam uFramebufferUvOffset;
    GxmUniformParam uFramebufferUvScale;
    GxmUniformParam uFramebufferContentUvMax;
    GxmUniformParam uPhotoNegativeContentRect;
    GxmUniformParam uPhotoNegativeRect;
    GxmUniformParam uPs2Feedback;
    GxmUniformParam uScreenNegative;
    GxmUniformParam uSpotCount;
    GxmUniformParam uSpotPos;
    GxmUniformParam uSpotDir;
    GxmUniformParam uSpotDiff;
    GxmUniformParam uSpotSpec;
    GxmUniformParam uSpotPow;
    GxmUniformParam uSpotInt;
    GxmUniformParam uSpot0Pos;
    GxmUniformParam uSpot0Dir;
    GxmUniformParam uSpot0Diff;
    GxmUniformParam uSpot0Spec;
    GxmUniformParam uSpot0Pow;
    GxmUniformParam uSpot0Int;
    GxmUniformParam uGrade;
};

static LoadedProgram g_vs_progs[VS_COUNT];
static LoadedProgram g_fs_progs[FS_COUNT];
static bool g_finder_blur_ready = false;
static bool g_finder_dither_boost_ready = false;
static bool g_solid_color_ready = false;
static bool g_spot2_ready = false;
static bool g_color_spots_ready = false;
static bool g_spot1du_ready = false;
static bool g_spot3_ready = false;
static bool g_color_spots3_ready = false;
static bool g_grade_ready = false;
static bool g_sprite_cutout_ready = false;
static bool g_movie_yuv_ready = false;
static bool g_skin_par_ready = false;
static bool g_negative_ready = false;
static bool g_band_ready = false;
static VsParams g_vs_params[VS_COUNT];
static FsParams g_fs_params[kFsLayouts];
static bool g_post_ready[FS_COUNT];

// Heat variants are optional. A failed patch or uniform upload permanently
// redirects this variant to the original shader until the next init.
static bool g_heat_ready[FS_COUNT];

static bool IsHeatVariant(GxmFsId fs)
{
    return fs >= FS_HEAT_DEFORM_COLOR && fs <= FS_HEAT_PAIR;
}
static bool g_shaders_loaded = false;

/* Vertex program cache keyed by (GxmVsId, pipeline_type) */
#ifdef MIKUPAN_VITA_PACKED_PRESETS
static constexpr int kClearPipelineSlot = MIKUPAN_PACKED_PRESET_VAO + 1;
#else
static constexpr int kClearPipelineSlot = MAX_NUMBER_OF_PIPELINES;
#endif
static SceGxmVertexProgram *g_vp_cache[VS_COUNT][kClearPipelineSlot + 1] = {};

/* Fragment program cache */
struct FragCacheEntry
{
    uint64_t key;
    SceGxmFragmentProgram *fp;
};
static std::vector<FragCacheEntry> g_fp_cache;
static uint64_t g_fp_mru_key = 0;
static SceGxmFragmentProgram *g_fp_mru = nullptr;
static constexpr unsigned int kFpHashBits = 8;
static constexpr unsigned int kFpHashSize = 1U << kFpHashBits;
static uint32_t g_fp_hash[kFpHashSize] = {};

static inline unsigned int FragCacheHash(uint64_t key)
{
    key ^= key >> 17;
    key ^= key >> 9;
    return (unsigned int)key & (kFpHashSize - 1U);
}

static bool LoadGxpFile(const char *name, LoadedProgram *out)
{
    char path[160];
    snprintf(path, sizeof(path), "ux0:data/MikuPan/shaders/%s.gxp", name);
    FILE *f = fopen(path, "rb");
    size_t sz = 0;
    const unsigned char *data = f ? nullptr : FindEmbeddedGxp(name, &sz);
    // Only disk programs own a heap allocation. Embedded programs live with eboot.
    void *buf = nullptr;
    if (!data)
    {
        if (!f)
        {
            snprintf(path, sizeof(path), "app0:shaders/%s.gxp", name);
            f = fopen(path, "rb");
        }
        if (!f)
        {
            MikuPan_DiagLog("GXM: failed to open shader %s.gxp", name);
            return false;
        }
        const long length = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
        if (length <= 0 || fseek(f, 0, SEEK_SET) != 0)
        {
            fclose(f);
            return false;
        }
        sz = (size_t)length;
        buf = malloc(sz);
        if (!buf || fread(buf, 1, sz, f) != sz)
        {
            free(buf);
            fclose(f);
            return false;
        }
        fclose(f);
        data = (const unsigned char *)buf;
    }

    const SceGxmProgram *prog = (const SceGxmProgram *)data;
    int rc = sceGxmShaderPatcherRegisterProgram(g_patcher, prog, &out->patcher_id);
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: RegisterProgram(%s) failed: 0x%08x", name, (unsigned)rc);
        free(buf);
        return false;
    }
    out->raw_bytes = buf;
    out->program = prog;
    return true;
}

static bool AddAttr(const SceGxmProgram *prog, const char *name,
                    uint16_t stream_idx, uint16_t offset,
                    SceGxmAttributeFormat fmt, uint8_t comps,
                    SceGxmVertexAttribute *attrs, unsigned int *count)
{
    const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(prog, name);
    if (!p)
        return false;
    SceGxmVertexAttribute &a = attrs[*count];
    a.streamIndex = stream_idx;
    a.offset = offset;
    a.format = fmt;
    a.componentCount = comps;
    a.regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p);
    ++(*count);
    return true;
}

#ifdef MIKUPAN_VITA_PACKED_PRESETS
static inline bool PositionStreamOnly(GxmVsId vs)
{
    return vs == VS_SHADOW_SIL || vs == VS_SHADOW_RECV || vs == VS_BBOX;
}
#endif

static SceGxmVertexProgram *CreateVertexProgram(GxmVsId vs, int pipe_type)
{
    if (!g_vs_progs[vs].patcher_id)
        return nullptr;

    const SceGxmProgram *prog = g_vs_progs[vs].program;
    SceGxmVertexAttribute attrs[6];
    SceGxmVertexStream streams[4];
    unsigned int num_attrs = 0;
    unsigned int num_streams = 0;

    if (pipe_type == kClearPipelineSlot)
    {
        AddAttr(prog, "aPos", 0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, attrs, &num_attrs);
        streams[0] = {8, SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
        num_streams = 1;
    }
    else if (pipe_type == UV4_COLOUR4_POSITION4)
    {
        AddAttr(prog, "aUV", 0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        AddAttr(prog, "aColor", 0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        AddAttr(prog, "aPos", 0, 32, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        streams[0] = {48, SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
        num_streams = 1;
    }
    else if (pipe_type == COLOUR4_POSITION4)
    {
        AddAttr(prog, "aColor", 0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        AddAttr(prog, "aPos", 0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        streams[0] = {32, SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
        num_streams = 1;
    }
    else if (pipe_type == POSITION4 || pipe_type == SHADOW_POSITION4)
    {
        AddAttr(prog, "aPos", 0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        streams[0] = {16, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        num_streams = 1;
    }
    else if (pipe_type == POSITION4_NORMAL4_UV2)
    {
        AddAttr(prog, "aPos", 0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        AddAttr(prog, "aNormal", 0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        AddAttr(prog, "aUV", 1, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, attrs, &num_attrs);
        streams[0] = {32, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        streams[1] = {8, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        num_streams = (vs == VS_SHADOW_SIL || vs == VS_SHADOW_RECV || vs == VS_BBOX) ? 1 : 2;
    }
    else if (pipe_type == SKIN_POSITION4X2_NORMAL4X2_UV2)
    {
        AddAttr(prog, "aBonePos0", 0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        AddAttr(prog, "aBonePos1", 0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        AddAttr(prog, "aBoneNorm0", 0, 32, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        AddAttr(prog, "aBoneNorm1", 0, 48, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, attrs, &num_attrs);
        AddAttr(prog, "aUV", 1, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, attrs, &num_attrs);
        streams[0] = {64, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        streams[1] = {8, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        num_streams = 2;
    }
#ifdef MIKUPAN_VITA_PACKED_PRESETS
    else if (pipe_type == MIKUPAN_PACKED_PRESET_VAO)
    {
        AddAttr(prog, "aPos", 0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, attrs, &num_attrs);
        AddAttr(prog, "aNormal", 0, 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, attrs, &num_attrs);
        AddAttr(prog, "aUV", 0, 24, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, attrs, &num_attrs);
        AddAttr(prog, "aColor", 1, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, attrs, &num_attrs);
        streams[0] = {32, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        streams[1] = {12, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        num_streams = PositionStreamOnly(vs) ? 1 : 2;
    }
#endif
    else if (pipe_type == POSITION3_NORMAL3_UV2)
    {
        AddAttr(prog, "aPos", 0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, attrs, &num_attrs);
        AddAttr(prog, "aNormal", 0, 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, attrs, &num_attrs);
        AddAttr(prog, "aUV", 1, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, attrs, &num_attrs);
        AddAttr(prog, "aColor", 2, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, attrs, &num_attrs);
        streams[0] = {24, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        streams[1] = {8, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        streams[2] = {12, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        num_streams = (vs == VS_SHADOW_SIL || vs == VS_SHADOW_RECV || vs == VS_BBOX) ? 1 : 3;
    }
    else if (pipe_type == POSITION3_NORMAL3_UV2_SOA)
    {
        AddAttr(prog, "aPos", 0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, attrs, &num_attrs);
        AddAttr(prog, "aNormal", 1, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, attrs, &num_attrs);
        AddAttr(prog, "aUV", 2, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, attrs, &num_attrs);
        AddAttr(prog, "aColor", 3, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, attrs, &num_attrs);
        streams[0] = {12, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        streams[1] = {12, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        streams[2] = {8, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        streams[3] = {12, SCE_GXM_INDEX_SOURCE_INDEX_32BIT};
        num_streams = (vs == VS_SHADOW_SIL || vs == VS_SHADOW_RECV || vs == VS_BBOX) ? 1 : 4;
    }
    else
    {
        return nullptr;
    }

    SceGxmVertexProgram *vp = nullptr;
    int rc = sceGxmShaderPatcherCreateVertexProgram(
        g_patcher, g_vs_progs[vs].patcher_id,
        attrs, num_attrs, streams, num_streams, &vp);
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: CreateVertexProgram(vs=%d pipe=%d) failed: 0x%08x", (int)vs, pipe_type, (unsigned)rc);
        return nullptr;
    }
    g_vp_cache[vs][pipe_type] = vp;
    return vp;
}

static inline SceGxmVertexProgram *GetOrCreateVertexProgram(GxmVsId vs, int pipe_type)
{
    if (vs < 0 || vs >= VS_COUNT || pipe_type < 0 || pipe_type > kClearPipelineSlot)
        return nullptr;
    SceGxmVertexProgram *vp = g_vp_cache[vs][pipe_type];
    return vp ? vp : CreateVertexProgram(vs, pipe_type);
}

/* Backend-only blend mode (outside MikuPan_GPUBlendMode): dst = dst, src
 * ignored. The draw runs the full fragment path with every channel enabled
 * yet leaves the colour buffer unchanged. Used by the depth-query probes. */
static constexpr int kGxmBlendKeepDst = 0xF0;

static SceGxmFragmentProgram *FindOrCreateFragmentProgram(GxmFsId fs, GxmVsId vs,
                                                         int blend_enabled, int blend_mode_low,
                                                         uint8_t color_mask, bool is_r8)
{
    const uint64_t key = ((uint64_t)fs) | ((uint64_t)vs << 8) |
                         ((uint64_t)(blend_enabled ? 1 : 0) << 16) |
                         ((uint64_t)(blend_mode_low & 0xFF) << 20) |
                         ((uint64_t)color_mask << 28) |
                         ((uint64_t)(is_r8 ? 1 : 0) << 36);

    /* Consecutive draws nearly always ask for the same variant. */
    if (g_fp_mru && g_fp_mru_key == key)
        return g_fp_mru;

    const unsigned int hash = FragCacheHash(key);
    const uint32_t hashed = g_fp_hash[hash];
    if (hashed && hashed - 1U < g_fp_cache.size() && g_fp_cache[hashed - 1U].key == key)
    {
        SceGxmFragmentProgram *fp = g_fp_cache[hashed - 1U].fp;
        g_fp_mru_key = key;
        g_fp_mru = fp;
        return fp;
    }

    for (size_t i = 0; i < g_fp_cache.size(); ++i)
    {
        if (g_fp_cache[i].key == key)
        {
            g_fp_hash[hash] = (uint32_t)i + 1U;
            g_fp_mru_key = key;
            g_fp_mru = g_fp_cache[i].fp;
            return g_fp_cache[i].fp;
        }
    }

    SceGxmBlendInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.colorMask = color_mask;
    if (!blend_enabled)
    {
        bi.colorFunc = SCE_GXM_BLEND_FUNC_NONE;
        bi.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
        bi.colorSrc = SCE_GXM_BLEND_FACTOR_ONE;
        bi.colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
        bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
        bi.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
    }
    else
    {
        switch (blend_mode_low)
        {
            case kGxmBlendKeepDst:
                bi.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.colorSrc = SCE_GXM_BLEND_FACTOR_ZERO;
                bi.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
                bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
                bi.alphaDst = SCE_GXM_BLEND_FACTOR_ONE;
                break;
            case MIKUPAN_GPU_BLEND_ADDITIVE:
                bi.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
                bi.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
                bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
                bi.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                break;
            case MIKUPAN_GPU_BLEND_SUBTRACTIVE:
                bi.colorFunc = SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT;
                bi.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
                bi.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
                bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
                bi.alphaDst = SCE_GXM_BLEND_FACTOR_ONE;
                break;
            case MIKUPAN_GPU_BLEND_SRC_MINUS_DST_ALPHA:
                // GS ALPHA 0x84 has no destination addend.
                bi.colorFunc = SCE_GXM_BLEND_FUNC_SUBTRACT;
                bi.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
                bi.colorDst = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
                bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
                bi.alphaDst = SCE_GXM_BLEND_FACTOR_ONE;
                break;
            case MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD:
                bi.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.colorSrc = SCE_GXM_BLEND_FACTOR_DST_COLOR;
                bi.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
                bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
                bi.alphaDst = SCE_GXM_BLEND_FACTOR_ONE;
                break;
            case MIKUPAN_GPU_BLEND_FIXED_ALPHA:
            case MIKUPAN_GPU_BLEND_NORMAL:
            default:
                bi.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
                bi.colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
                bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
                bi.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                break;
        }
    }

    SceGxmFragmentProgram *fp = nullptr;
    int rc = sceGxmShaderPatcherCreateFragmentProgram(
        g_patcher, g_fs_progs[fs].patcher_id,
        is_r8 ? SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4 : SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
        SCE_GXM_MULTISAMPLE_NONE,
        &bi,
        g_vs_progs[vs].program,
        &fp);
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: CreateFragmentProgram(fs=%d vs=%d) failed: 0x%08x", (int)fs, (int)vs, (unsigned)rc);
        return nullptr;
    }
    g_fp_cache.push_back({key, fp});
    g_fp_hash[hash] = (uint32_t)g_fp_cache.size();
    return fp;
}

/* The common RGBA/normal-blend variants can be indexed directly. Keep the
 * owning vector and its exact original key for creation and other variants.
 * Failed patch attempts leave an empty slot, so a later call can retry. */
static SceGxmFragmentProgram *g_rgba_fp[FS_COUNT][VS_COUNT][2];

static inline SceGxmFragmentProgram *GetOrCreateFragmentProgram(
    GxmFsId fs, GxmVsId vs, int blend_enabled, int blend_mode_low, uint8_t color_mask, bool is_r8)
{
    if (fs < 0 || fs >= FS_COUNT || vs < 0 || vs >= VS_COUNT ||
        !g_fs_progs[fs].patcher_id || !g_vs_progs[vs].program)
        return nullptr;
    if (!is_r8 && color_mask == SCE_GXM_COLOR_MASK_ALL && blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL)
    {
        SceGxmFragmentProgram *&fp = g_rgba_fp[fs][vs][blend_enabled != 0];
        if (!fp)
            fp = FindOrCreateFragmentProgram(fs, vs, blend_enabled, blend_mode_low, color_mask, is_r8);
        return fp;
    }
    return FindOrCreateFragmentProgram(fs, vs, blend_enabled, blend_mode_low, color_mask, is_r8);
}

/* --- Resource tables ------------------------------------------------------ */

/* Persistent blocks a buffer stopped pointing at. The GPU may still read one
 * for up to kRingSlots frames (the same window DeferFreeGpuMem waits out), so
 * a block is only written again once that many frames have passed. Buffers
 * re-uploaded every frame (CPU-skinned 0x2 streams) then cycle through their
 * own blocks instead of a heap Alloc + deferred Free on every upload. */
static constexpr int kMaxRetiredBlocks = 12;
/* Retired blocks idle for this many frames go back to the heap. */
static constexpr uint32_t kRetiredKeepFrames = 60;

struct RetiredBlock
{
    void *ptr;
    uint32_t cap;
    uint32_t frame; /* g_frame_index when the block stopped being current */
    bool is_cdram;
};

struct RetiredList
{
    int count = 0;
    RetiredBlock blocks[kMaxRetiredBlocks];
};

struct BufferEntry
{
    bool used = false;
    bool is_streaming = false;
    bool is_cdram = false;
    bool in_recycle_list = false;
    bool static_rgb = false;
    void *mono_rgb = nullptr;
    size_t capacity = 0;
    size_t size = 0;
    /* Allocated size of the current persistent block (>= size). */
    size_t block_cap = 0;
    RetiredList *retired = nullptr;
    Alpha::Bounds uv;
    unsigned uv_stride = 0;
};

struct TextureEntry
{
    bool used = false;
    bool has_cutout = false;
    bool has_semi_alpha = true;
    Alpha::Grid alpha;
    int last_nearest = -1;
    SceGxmTexture gxm_tex;
    int width = 0;
    int height = 0;
    int stride_px = 0;
    size_t byte_stride = 0;
    bool is_r8 = false;
    bool is_depth = false;
    bool is_render_target = false;
    bool repeat = false;
    bool is_cdram = false;
    bool is_swizzled = false;
    bool is_tiled = false;
    bool static_rgba = false;
    struct MonoSampler *mono = nullptr;
    /* Bumped from g_texture_write_serial whenever something renders into or
     * uploads this texture; lets MikuPan_GPUCopyTexture skip repeat copies. */
    uint32_t write_serial = 0;
    uint32_t last_used_frame = 0;
    size_t alloc_bytes = 0;
    void *data = nullptr;
    SceGxmColorSurface color_surf;
    SceGxmDepthStencilSurface depth_surf;
    SceGxmRenderTarget *rt = nullptr;
};

/* Only slot numbers are stored. Resolve each address at draw time after
 * any streaming upload or block retirement. Invalid handles follow the same
 * path as zero, including the zero stream for missing secondary attributes. */
static_assert(kMaxBuffers <= 65536U);
static inline uint16_t BufferSlot(unsigned int id)
{
    return id < kMaxBuffers ? (uint16_t)id : 0;
}

struct VaoEntry
{
    int pipeline_type = 0;
    uint16_t buffers[4] = {};
    uint16_t ibo = 0;
    uint8_t num_buffers = 0;
    bool used = false;
};
static_assert(sizeof(VaoEntry) == 16);

/* The resource tables live on the newlib heap. They are allocated before
 * main so all GPU calls can use plain array syntax. */
static BufferEntry (&g_buffers)[kMaxBuffers] = *new BufferEntry[1][kMaxBuffers];
/* The current GPU address is read for every vertex stream and index
 * buffer. Keep it separate from rarely read allocation data. Unused
 * slots, including zero, have a null address. This is the only copy. */
static void *(&g_buffer_data)[kMaxBuffers] = *new void *[1][kMaxBuffers]{};
static TextureEntry (&g_textures)[kMaxTextures] = *new TextureEntry[1][kMaxTextures];
static VaoEntry (&g_vaos)[kMaxVaos] = *new VaoEntry[1][kMaxVaos];
static unsigned int g_white_tex_id = 0;

/* Monotonic source for TextureEntry::write_serial. */
static uint32_t g_texture_write_serial = 0;

static inline void MarkTextureWritten(unsigned int id)
{
    if (id > 0 && id < kMaxTextures && g_textures[id].used)
        g_textures[id].write_serial = ++g_texture_write_serial;
}

/* --- Planar YUV420p movie ring ------------------------------------------- */
static constexpr int kMovieYuvRingSlots = 5;

struct MovieYuvRing
{
    bool ready = false;
    int width = 0;
    int height = 0;
    int slot = 0;
    unsigned int ids[kMovieYuvRingSlots][3] = {};
};

static MovieYuvRing g_movie_yuv_ring;

/* Defaults: MPEG limited range BT.601 (every PS2 .pss movie). */
static float g_movie_yuv[4] = {255.0f / 219.0f, -16.0f / 219.0f,
                               255.0f / 224.0f, -128.0f / 224.0f};
static float g_movie_yuv_coef[4] = {1.402f, 0.344136f, 0.714136f, 1.772f};

/* The last MikuPan_GPUCopyTexture, with both textures' write serials as they
 * stood right after it. */
struct LastCopy
{
    unsigned int src = 0;
    unsigned int dst = 0;
    int w = 0;
    int h = 0;
    uint32_t src_serial = 0;
    uint32_t dst_serial = 0;
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
    static constexpr int kMaxGridRects = 8;
    uint32_t grid_serial = 0;
    uint16_t grid_tiles[4] = {};
    bool partial = false;    // Only the grid that requested this copy can sample it.
#endif
};
static LastCopy g_last_copy;

/* Buffers that currently hold retired blocks, swept once per frame. May list
 * an id twice or name a released slot; the sweep drops such entries. */
static std::vector<unsigned int> g_recycle_ids;

static inline bool RetiredBlockGpuDone(const RetiredBlock &rb)
{
    return (uint32_t)(g_frame_index - rb.frame) >= (uint32_t)kRingSlots;
}

/* Returns the block to the heap. Only for blocks the GPU is done with. */
static void FreeRetiredBlockNow(const RetiredBlock &rb)
{
    if (rb.is_cdram)
        g_cdram_heap.Free(rb.ptr);
    else
        g_lpddr_heap.Free(rb.ptr);
}

static void RemoveRetiredAt(RetiredList *list, int idx)
{
    list->blocks[idx] = list->blocks[list->count - 1];
    --list->count;
}

/* Hands back (and unlists) the smallest retired block of `b` that holds
 * `size` bytes and that the GPU can no longer be reading. Retired blocks
 * that are past the GPU window but too small are released on the way. */
static void *TakeRetiredBlock(BufferEntry &b, size_t size, size_t *out_cap, bool *out_is_cdram)
{
    RetiredList *list = b.retired;
    if (!list)
        return nullptr;
    int best = -1;
    for (int i = 0; i < list->count; ++i)
    {
        const RetiredBlock &rb = list->blocks[i];
        if (!RetiredBlockGpuDone(rb))
            continue;
        if (rb.cap >= size && (best < 0 || rb.cap < list->blocks[best].cap))
            best = i;
    }
    if (best < 0)
    {
        for (int i = list->count - 1; i >= 0; --i)
        {
            if (RetiredBlockGpuDone(list->blocks[i]) && list->blocks[i].cap < size)
            {
                FreeRetiredBlockNow(list->blocks[i]);
                RemoveRetiredAt(list, i);
            }
        }
        return nullptr;
    }
    void *ptr = list->blocks[best].ptr;
    *out_cap = list->blocks[best].cap;
    *out_is_cdram = list->blocks[best].is_cdram;
    RemoveRetiredAt(list, best);
    return ptr;
}

/* Moves the buffer's current persistent block to its retired list. */
static void RetireCurrentBlock(unsigned int id, BufferEntry &b)
{
    void *&current = g_buffer_data[id];
    if (!current)
        return;
    if (!b.retired)
        b.retired = new RetiredList();
    RetiredList *list = b.retired;
    if (list->count == kMaxRetiredBlocks)
    {
        /* Full: drop the oldest entry, through the deferred-free queue when
         * the GPU may still be reading it. */
        int oldest = 0;
        for (int i = 1; i < list->count; ++i)
        {
            if ((uint32_t)(g_frame_index - list->blocks[i].frame) >
                (uint32_t)(g_frame_index - list->blocks[oldest].frame))
                oldest = i;
        }
        if (RetiredBlockGpuDone(list->blocks[oldest]))
            FreeRetiredBlockNow(list->blocks[oldest]);
        else
            DeferFreeGpuMem(list->blocks[oldest].ptr, list->blocks[oldest].is_cdram);
        RemoveRetiredAt(list, oldest);
    }
    RetiredBlock &rb = list->blocks[list->count++];
    rb.ptr = current;
    rb.cap = (uint32_t)(b.block_cap ? b.block_cap : b.size);
    rb.frame = g_frame_index;
    rb.is_cdram = b.is_cdram;
    current = nullptr;
    b.block_cap = 0;
    if (!b.in_recycle_list)
    {
        b.in_recycle_list = true;
        g_recycle_ids.push_back(id);
    }
}

/* Releases every retired block of `b`: through the deferred-free queue, or
 * straight to the heap when `gpu_idle` (after sceGxmFinish). */
static void DropRetiredBlocks(BufferEntry &b, bool gpu_idle)
{
    RetiredList *list = b.retired;
    if (!list)
        return;
    for (int i = 0; i < list->count; ++i)
    {
        if (gpu_idle || RetiredBlockGpuDone(list->blocks[i]))
            FreeRetiredBlockNow(list->blocks[i]);
        else
            DeferFreeGpuMem(list->blocks[i].ptr, list->blocks[i].is_cdram);
    }
    delete list;
    b.retired = nullptr;
}

/* Once per frame: give blocks idle for kRetiredKeepFrames back to the heap
 * and forget buffers with nothing left to recycle. */
static void SweepRetiredBlocks()
{
    size_t w = 0;
    for (size_t r = 0; r < g_recycle_ids.size(); ++r)
    {
        const unsigned int id = g_recycle_ids[r];
        BufferEntry &b = g_buffers[id];
        if (!b.used || !b.in_recycle_list)
            continue;
        RetiredList *list = b.retired;
        if (list)
        {
            for (int i = list->count - 1; i >= 0; --i)
            {
                if ((uint32_t)(g_frame_index - list->blocks[i].frame) >= kRetiredKeepFrames)
                {
                    FreeRetiredBlockNow(list->blocks[i]);
                    RemoveRetiredAt(list, i);
                }
            }
            if (list->count == 0)
            {
                delete list;
                b.retired = nullptr;
            }
        }
        /* Clearing the flag also drops a duplicate id later in the list. */
        b.in_recycle_list = false;
        if (b.retired)
            g_recycle_ids[w++] = id;
    }
    g_recycle_ids.resize(w);
    for (size_t r = 0; r < w; ++r)
        g_buffers[g_recycle_ids[r]].in_recycle_list = true;
}

/* After sceGxmFinish: every retired block of every buffer is free to reuse. */
static void ReleaseAllRetiredBlocksGpuIdle()
{
    for (size_t r = 0; r < g_recycle_ids.size(); ++r)
    {
        BufferEntry &b = g_buffers[g_recycle_ids[r]];
        if (b.used && b.retired)
            DropRetiredBlocks(b, true);
        b.in_recycle_list = false;
    }
    g_recycle_ids.clear();
}

/* Internal scene target IDs */
static unsigned int g_scene_color_id = 0;
static unsigned int g_scene_depth_id = 0;
static unsigned int g_finder_blur_id = 0;
static int g_scene_w = 480;
static int g_scene_h = 336;
static int g_logical_scene_w = 640;
static int g_logical_scene_h = 448;

/* Bound pipeline/render state */
static unsigned int g_bound_vao = 0;
static unsigned int g_bound_tex[3] = {0, 0, 0};
static int g_current_shader = MESH_0x12_SHADER;
static int g_shader_override = -1;
static unsigned int g_shader_gen = 1;
static int g_sampler_nearest_override = 0;

struct RenderState
{
    int depth_test = 1;
    int depth_write = 1;
    unsigned int depth_func = GL_LEQUAL;
    int blend_enabled = 1;
    int blend_mode_low = MIKUPAN_GPU_BLEND_NORMAL;
    float fixed_alpha = -1.0f;
    int cull_mode = 1; /* 0=none, 1=back, 2=front */
    uint8_t color_mask = SCE_GXM_COLOR_MASK_ALL;
    int fill_line = 0;
    int depth_bias = 0;
};
static RenderState g_state;

static constexpr uint32_t kGridDepthRetryFrames = 120;

// The logic tick between IG2 and IG3 can still trigger a shot or close the
// finder. Retain the immutable streaming-ring addresses until the actual mask.
// Any intervening draw, clear, target change or read resolves in full first.
struct FinderDraw
{
    RenderState state;
    MikuPan_GPUUniformBlock uniforms;
    unsigned vao, texture, mode;
    int shader, nearest, count;
    void *stream;
    float color[4];
    SceGxmTexture grain_image;
    int grain_filter;
};
struct PipelineStorage
{
    struct HallPass {
        unsigned current=0;
        SceGxmVertexProgram *vp=nullptr;
        SceGxmFragmentProgram *fp=nullptr;
        void *base=nullptr;
    } hall;
#ifdef MIKUPAN_VITA_LOT4_DIAG
    struct Detail {
        uint64_t ticks[Lot4::Sections]{}, nested=0;
        unsigned bands[2]{}, mirror[3]{}, grid[4]{};
        unsigned draws[6]{}, tris[6]{}, before[4]{}, after[4]{}, reason[4]{}, hits=0;
        unsigned old=4, cause=0, shader=5;
        bool in_ig2=false, main=false, first_pass=true, grid_attempt=false;
    } detail;
#endif
    unsigned hblur_hits=0;
    FinderDraw pending[3];
    unsigned count = 0;
    bool queue = false, copy = false;
    unsigned grain = 0, fallback = 0, cursor = 0, current = 0;
    uint8_t *pixels = nullptr;
    bool cdram = false;
    uint32_t sampled[kRingSlots] = {};
    bool busy[kRingSlots] = {};
    Temporal::State temporal;
    Temporal::Intent intent;
    Temporal::Pair pair;
    Temporal::Grid grid;
    bool history_failed = false;
    bool temporal_readonly = false;
    // Unsigned elapsed time is already one retry period at frame zero.
    uint32_t temporal_depth_miss = 0u - kGridDepthRetryFrames;
    unsigned direct = 0, fallback_blur = 0, zro_hits = 0, zro_reopen = 0;
    unsigned fclip_hits = 0, fclip3d_hits = 0;
    unsigned refused[unsigned(FinderClip::Refusal::Count)] = {};
    FinderClip::Refusal refusal = FinderClip::Refusal::Other;
    FinderClip::Scene finder;
    bool predicted = false;
    uint64_t hud_px_saved = 0;
    bool markers = false;
    Alpha::Decision decision;
    unsigned alpha[Alpha::Details]={};
    unsigned spots[4] = {}, triangles[4] = {}, blend[Alpha::Count] = {};
    struct HudEntry { unsigned id; Hud::Grid grid; } hud[256] = {};
};
static PipelineStorage &g_pipeline = *new PipelineStorage{};
extern "C" void MikuPan_VitaEnablePipelineLog(bool enabled)
{
    g_pipeline.markers = enabled;
}

static inline bool PipelineMarkers() { return g_pipeline.markers; }
#ifdef MIKUPAN_VITA_LOT4_DIAG
extern "C" uint64_t MikuPan_Lot4Begin()
{
    return PipelineMarkers() && !g_skip_draw ? SDL_GetPerformanceCounter() : 0;
}
extern "C" void MikuPan_Lot4End(unsigned section,uint64_t start)
{
    auto &d=g_pipeline.detail;
    const auto ticks=SDL_GetPerformanceCounter()-start;
    d.ticks[section]+=ticks;
    if (d.in_ig2 && (section==Lot4::Grain || section==Lot4::Swizzle)) d.nested+=ticks;
    if (section==Lot4::IG2) d.in_ig2=false;
}
extern "C" void MikuPan_Lot4Band(bool parallel)
{
    if (PipelineMarkers() && !g_skip_draw) ++g_pipeline.detail.bands[parallel];
}
extern "C" void MikuPan_Lot4IG2() { g_pipeline.detail.in_ig2=true; }

static void LogDetail(unsigned frame)
{
    auto &d=g_pipeline.detail;
    const auto *a=d.draws,*b=d.tris;
    MikuPan_DiagLogDeferred("lot4 frame=%u S1 fast/1du/2du/2su/2gen/other draws=%u/%u/%u/%u/%u/%u "
        "tri=%u/%u/%u/%u/%u/%u",frame,a[0],a[1],a[2],a[3],a[4],a[5],b[0],b[1],b[2],b[3],b[4],b[5]);
    MikuPan_DiagLogDeferred("lot4 frame=%u before=%u/%u/%u/%u after=%u/%u/%u/%u hits=%u "
        "11(other/spec/range/overlap)=%u/%u/%u/%u",frame,d.before[0],d.before[1],d.before[2],d.before[3],
        d.after[0],d.after[1],d.after[2],d.after[3],d.hits,d.reason[0],d.reason[1],d.reason[2],d.reason[3]);
    MikuPan_DiagLogDeferred("lot4 frame=%u mirror(fresh/reused/refused)=%u/%u/%u "
        "grid(arm/commit/refused/pair_hit)=%u/%u/%u/%u grain(par/seq)=%u/%u",frame,
        d.mirror[1],d.mirror[2],d.mirror[0],d.grid[0],d.grid[1],d.grid[2],d.grid[3],d.bands[1],d.bands[0]);
    const double us=1e6/SDL_GetPerformanceFrequency();
    d.ticks[Lot4::IG2]-=d.nested;
    MikuPan_DiagLogDeferred("lot4 frame=%u us grain_comb=%.0f grain_swiz=%.0f miku_mir=%.0f miku_main=%.0f "
        "ene_prep=%.0f ene_drw=%.0f ig2_rest=%.0f ig3=%.0f tick_tail=%.0f",frame,
        d.ticks[0]*us,d.ticks[1]*us,d.ticks[2]*us,d.ticks[3]*us,d.ticks[4]*us,
        d.ticks[5]*us,d.ticks[6]*us,d.ticks[7]*us,d.ticks[8]*us);
    d={};
}
#endif

static inline Alpha::Decision *PendingMesh()
{
    return PipelineMarkers() ? &g_pipeline.decision : nullptr;
}

static void RecordMeshDraw(SceGxmPrimitiveType prim, unsigned vertices)
{
    auto &p=g_pipeline;
    const auto mask=p.decision.spot_mask;
#ifdef MIKUPAN_VITA_LOT4_DIAG
    auto &d=p.detail;
    if (d.main && d.first_pass) {
        ++d.draws[d.shader];
        d.tris[d.shader]+=prim==SCE_GXM_PRIMITIVE_TRIANGLES ? vertices/3 :
            prim==SCE_GXM_PRIMITIVE_TRIANGLE_STRIP && vertices>=3 ? vertices-2 : 0;
        if (mask<4 && d.old<4) {
            ++d.before[d.old]; ++d.after[mask];
            d.hits+=d.old!=mask;
            if (mask==3) ++d.reason[d.cause];
        }
    }
#endif
    if (mask<4)
    {
        ++p.spots[mask];
        if (prim==SCE_GXM_PRIMITIVE_TRIANGLES) p.triangles[mask]+=vertices/3;
        else if (prim==SCE_GXM_PRIMITIVE_TRIANGLE_STRIP && vertices>=3) p.triangles[mask]+=vertices-2;
    }
    for (unsigned j=0;j<Alpha::Details;++j) p.alpha[j]+=(p.decision.details>>j)&1;
    if (p.decision.blend!=Alpha::Count) ++p.blend[p.decision.blend];
}

extern "C" void MikuPan_VitaLogPipeline(unsigned frame)
{
    if (!PipelineMarkers()) return;
    auto &p=g_pipeline;
#ifdef MIKUPAN_VITA_LOT4_DIAG
    LogDetail(frame);
#endif
    MikuPan_DiagLogDeferred("perf [DIAG] frame=%u spot_mask=00/01/10/11 draws=%u/%u/%u/%u "
        "triangles=%u/%u/%u/%u mblend_saved=%u mblend_refuse=%u/%u/%u/%u/%u (mat/mode/semi/cut/notex) "
        "hud_px_saved=%llu tblur_direct/fb=%u/%u zro_hits/reopen=%u/%u fclip_hits=%u fclip3d_hits=%u hblur_hits=%u",
        frame,p.spots[0],p.spots[1],p.spots[2],p.spots[3],
        p.triangles[0],p.triangles[1],p.triangles[2],p.triangles[3],p.blend[Alpha::Saved],
        p.blend[0],p.blend[1],p.blend[2],p.blend[3],p.blend[4],
        (unsigned long long)p.hud_px_saved,p.direct,p.fallback_blur,p.zro_hits,p.zro_reopen,p.fclip_hits,p.fclip3d_hits,p.hblur_hits);
    MikuPan_DiagLogDeferred("perf [DIAG] frame=%u uv_invalid=%u uv_repeat=%u uv_missing=%u "
        "grid_all=%u overlap_semi=%u overlap_cut=%u",frame,p.alpha[Alpha::Invalid],
        p.alpha[Alpha::Repeat],p.alpha[Alpha::Missing],p.alpha[Alpha::GridAll],
        p.alpha[Alpha::OverlapSemi],p.alpha[Alpha::OverlapCut]);
    const auto &r=p.refused;
    static_assert(unsigned(FinderClip::Refusal::Count)==10);
    MikuPan_DiagLogDeferred("perf [DIAG] frame=%u f3d_ref=%u/%u/%u/%u/%u/%u/%u/%u/%u/%u "
        "(pad/state/eff/pdeform/blur/armed/clear/copy/dq/other)",frame,
        r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],r[8],r[9]);
    memset(p.refused,0,sizeof(p.refused));
    memset(p.alpha,0,sizeof(p.alpha));
    memset(p.spots,0,sizeof(p.spots));
    memset(p.triangles,0,sizeof(p.triangles));
    memset(p.blend,0,sizeof(p.blend));
    p.hud_px_saved=p.direct=p.fallback_blur=p.zro_hits=p.zro_reopen=p.fclip_hits=p.fclip3d_hits=p.hblur_hits=0;
}

static void ResolveFinder(const FinderClip::Rect *clip = nullptr);
static void FlushHallBase();
static inline void FlushFinder()
{
    if (g_pipeline.hall.current) FlushHallBase();
    if (g_pipeline.count) ResolveFinder();
}


static int g_viewport[4] = {0, 0, kDispW, kDispH};
static int g_scissor[4] = {0, 0, kDispW, kDispH};
static int g_scissor_enabled = 0;

/* Active GXM scene tracking */
static bool g_in_scene = false;
static MikuPan_GPUTarget g_target = MIKUPAN_GPU_TARGET_WINDOW;
static unsigned int g_target_color_id = 0;
static unsigned int g_target_depth_id = 0;
static int g_target_w = kDispW;
static int g_target_h = kDispH;
static bool g_target_has_depth = false;
static bool g_target_is_r8 = false;
static bool g_pending_clear_color = false;
static bool g_pending_clear_depth = false;
static bool g_scene_clear_check_pending = false;
static bool g_deferred_scene_clear_color = false;
static bool g_deferred_scene_clear_depth = false;
static bool g_deferred_scene_clear_check = false;

static void ResetDeferredSceneClear()
{
    g_scene_clear_check_pending = false;
    g_deferred_scene_clear_color = false;
    g_deferred_scene_clear_depth = false;
    g_deferred_scene_clear_check = false;
}

static bool SceneClearPending()
{
    return !g_in_scene && g_target == MIKUPAN_GPU_TARGET_SCENE &&
           (g_pending_clear_color || g_pending_clear_depth);
}

static void SavePendingSceneClear()
{
    if (!SceneClearPending())
        return;
    g_deferred_scene_clear_color = g_pending_clear_color;
    g_deferred_scene_clear_depth = g_pending_clear_depth;
    g_deferred_scene_clear_check = g_scene_clear_check_pending;
    g_scene_clear_check_pending = false;
}

/* Wrap-around allocation cursors: freed slots are usually recycled soon after
 * release, so probing from the last handed-out slot keeps the common case at
 * one or two probes instead of a full linear scan from index 1. */
static unsigned int g_next_buf_slot = 1;
static unsigned int g_next_vao_slot = 1;

static unsigned int AllocBufferSlot()
{
    for (unsigned int probe = 1; probe < kMaxBuffers; ++probe)
    {
        const unsigned int i = g_next_buf_slot;
        g_next_buf_slot = (i + 1u >= kMaxBuffers) ? 1u : (i + 1u);
        if (!g_buffers[i].used)
        {
            g_buffers[i] = BufferEntry{};
            g_buffer_data[i] = nullptr;
            g_buffers[i].used = true;
            ++g_live_buffers;
            return i;
        }
    }
    return 0;
}

static void InvalidateGxmTextureCacheId(unsigned int id);

static unsigned int AllocTextureSlot()
{
    for (unsigned int i = 1; i < kMaxTextures; ++i)
    {
        if (!g_textures[i].used)
        {
            InvalidateGxmTextureCacheId(i);
            g_textures[i] = TextureEntry{};
            g_textures[i].used = true;
            g_textures[i].last_used_frame = g_frame_index;
            ++g_live_textures;
            return i;
        }
    }
    return 0;
}

static unsigned int AllocVaoSlot()
{
    for (unsigned int probe = 1; probe < kMaxVaos; ++probe)
    {
        const unsigned int i = g_next_vao_slot;
        g_next_vao_slot = (i + 1u >= kMaxVaos) ? 1u : (i + 1u);
        if (!g_vaos[i].used)
        {
            g_vaos[i] = VaoEntry{};
            g_vaos[i].used = true;
            return i;
        }
    }
    return 0;
}

static bool IsPot(int v) { return v > 0 && (v & (v - 1)) == 0; }

/* --- Per-draw GXM state cache --------------------------------------------- */
/* Consecutive mesh draws mostly repeat the previous draw's programs, cull and
 * depth state, vertex streams and textures. GXM keeps all of these in the
 * context until they are set again, so PrepareDrawCommon only issues the
 * sceGxmSet* calls whose value changed. Code that sets GXM state directly
 * (clear quad, depth-query probes, the copy scene) and every scene begin/end
 * calls InvalidateDrawCache, so the next draw re-issues everything. */
// All shipped GXP samplers use units 0..2 (YUV uses all three).
// BindSamplerSlot submits higher units directly without caching them.
static constexpr unsigned int kCachedTexUnits = 3;
static bool g_baked_lights_valid = false;
// A caller can retain GPULightData's writable pointer indefinitely. Even
// identical bytes may have changed since the last uniform image was built.
static bool g_lights_exposed = false;

struct MonoSampler
{
    SceGxmTexture tex;
    void *data;
    bool cdram;
    int last_nearest = -1;
};

struct DrawStateCache
{
    const SceGxmVertexProgram *vp;
    const SceGxmFragmentProgram *fp;
    /* Depth attachment of the last applied raster state. -1 forces the
     * per-field comparisons after a raster setter or a cache reset. */
    int raster_has_depth = -1;
    int cull;
    int two_sided;
    int poly;
    int depth_func;
    int depth_write;
    int depth_bias;
    const void *streams[4];
    const void *vs_uniforms;
    const void *fs_uniforms;
    unsigned mesh_target;
    // Snapshot the flag words, including independently set lanes outside
    // surface_gen. Reuse requires both live bindings in this scene.
    unsigned char mesh_flags[5][16];
    uint32_t tex_valid;
    unsigned int tex_id[kCachedTexUnits];
    int8_t tex_nearest[kCachedTexUnits];
    bool tex_mono[kCachedTexUnits];
    SceGxmTexture tex[kCachedTexUnits];
};
static DrawStateCache g_dc;

static inline void ClearGxmTextureCacheSlot(unsigned int slot)
{
    if (slot >= kCachedTexUnits)
        return;
    g_dc.tex_valid &= ~(1u << slot);
    g_dc.tex_id[slot] = 0;
    g_dc.tex_nearest[slot] = -1;
}

static void InvalidateGxmTextureCache()
{
    g_dc.tex_valid = 0;
    for (unsigned int i = 0; i < kCachedTexUnits; ++i)
    {
        g_dc.tex_id[i] = 0;
        g_dc.tex_nearest[i] = -1;
    }
}

static void InvalidateGxmTextureCacheIdExcept(unsigned int id, unsigned int keep_slot)
{
    if (!id)
        return;
    for (unsigned int i = 0; i < kCachedTexUnits; ++i)
        if (i != keep_slot && g_dc.tex_id[i] == id)
            ClearGxmTextureCacheSlot(i);
}

static void InvalidateGxmTextureCacheId(unsigned int id)
{
    InvalidateGxmTextureCacheIdExcept(id, kCachedTexUnits);
}

static void InvalidateDrawCache()
{
    g_baked_lights_valid = false;
    g_dc.vp = nullptr;
    g_dc.fp = nullptr;
    g_dc.raster_has_depth = -1;
    g_dc.cull = -1;
    g_dc.two_sided = -1;
    g_dc.poly = -1;
    g_dc.depth_func = -1;
    g_dc.depth_write = -1;
    g_dc.depth_bias = -1;
    for (int i = 0; i < 4; ++i)
        g_dc.streams[i] = nullptr;
    g_dc.vs_uniforms = nullptr;
    g_dc.fs_uniforms = nullptr;
    InvalidateGxmTextureCache();
}

/* --- Default uniform buffer images ----------------------------------------- */
/* Each program keeps a CPU image of its default uniform buffer plus the last
 * float data written per parameter. A draw writes only the parameters whose
 * values changed; when nothing changed it reuses the previous GPU copy, and
 * when something did it copies the whole image (a few hundred bytes) into a
 * dedicated per-frame ring and binds it with sceGxmSet*DefaultUniformBuffer.
 * This replaces a buffer reserve plus one sceGxmSetUniformDataF call per
 * parameter on every draw. If the ring is missing or full, the draw falls
 * back to sceGxmReserve*DefaultUniformBuffer and copies the image there. */
static constexpr size_t kUniRingSliceBytes = 768U * 1024U;
static SceUID g_uni_ring_uid = -1;
static uint8_t *g_uni_ring_base = nullptr;
static size_t g_uni_ring_offset = 0;
static uint32_t g_uni_ring_frame = 0xFFFFFFFFu;

enum GxmMatrixTrack
{
    MTX_MODEL,
    MTX_VIEW,
    MTX_PROJECTION,
    MTX_MVP,
    MTX_MODEL_VIEW,
    MTX_VIEW_PROJ,
    MTX_SHADOW,
    MTX_WORLD_CLIP_VIEW,
    MTX_NORMAL,
    MTX_VIEW_NORMAL,
    MTX_COUNT
};
static uint32_t g_matrix_gen[MTX_COUNT] = {};

struct PackedSpots;

struct UniformImage
{
    bool inited = false;
    bool write_failed = false;
    uint32_t size = 0;          /* bytes, from sceGxmProgramGetDefaultUniformBufferSize */
    uint8_t *image = nullptr;   /* CPU image in the program's register layout */
    float *shadow = nullptr;    /* last float input per parameter, 2 floats per buffer word */
    bool dirty = true;
    const void *gpu_copy = nullptr;
    uint32_t gpu_frame = 0;
    /* Inputs the image's light, spot and matrix parameters last went out
     * with. While they still match, those UniPut calls would all compare
     * equal to the shadow, so UploadDrawUniforms skips them. gens_valid is
     * false until the first full upload (and again after InitUniformImage). */
    bool gens_valid = false;
    bool mono_lights = false;
    bool mono_texel = false;
    uint8_t diffuse_slot = 0;
    uint32_t fog_gen = 0;
    uint32_t surface_gen = 0;
    uint32_t lights_gen = 0;
    uint32_t matrices_gen = 0;
    uint32_t matrix_gen[MTX_COUNT] = {};
    bool matrices_shadow_recv = false;
    const PackedSpots *spots = nullptr;
    uint32_t spots_gen = 0;
    bool skin_valid = false;
    uint64_t skin_hash = 0;
    int skin_bones = 0;
};
static UniformImage g_vs_uni[VS_COUNT];
static UniformImage g_fs_uni[kFsLayouts];

/* Bone palette handed over by MikuPan_GPUSetSkinPalette() right before a
 * skinned draw. skin_hash dedupes unchanged palettes across meshes of the
 * same character in O(1) without scanning uBoneRows. */
static const void *g_skin_palette = nullptr;
static int g_skin_palette_bones = 0;
static uint64_t g_skin_palette_hash = 0;

int MikuPan_VitaGpuSkinning = 1;
static int g_gpu_skin_available = 0;
static int g_gpu_skin_pending = -1;

static void ApplyGpuSkinningState(int enabled)
{
    MikuPan_VitaGpuSkinning = enabled ? 1 : 0;
    const int on = g_gpu_skin_available && MikuPan_VitaGpuSkinning;
    MikuPan_SetGpuSkinMaxBones(on ? VS_SKIN_MAX_BONES : 0);
    MikuPan_SetGpuWeightedSkinningEnabled(on);
    MikuPan_SetGpuSkinningEnabled(on);
    MikuPan_DiagLog("GXM: gpu_skin=%d max_bones=%d", on, MikuPan_GpuSkinMaxBones());
}

extern "C" void MikuPan_VitaRequestGpuSkinning(int enabled)
{
    g_gpu_skin_pending = enabled ? 1 : 0;
}

static void *AllocUniformRing(size_t bytes)
{
    if (!g_uni_ring_base || bytes == 0)
        return nullptr;
    /* Slots follow g_frame_index exactly like the vertex ring, so a slot is
     * rewritten only after kRingSlots presented frames. */
    if (g_uni_ring_frame != g_frame_index)
    {
        g_uni_ring_frame = g_frame_index;
        g_uni_ring_offset = 0;
    }
    const size_t off = (g_uni_ring_offset + 15U) & ~(size_t)15U;
    if (off + bytes > kUniRingSliceBytes)
        return nullptr;
    g_uni_ring_offset = off + bytes;
    return g_uni_ring_base + (size_t)(g_frame_index % kRingSlots) * kUniRingSliceBytes + off;
}

static bool InitUniformImage(UniformImage &u, const SceGxmProgram *prog)
{
    u.inited = true;
    u.size = prog ? sceGxmProgramGetDefaultUniformBufferSize(prog) : 0;
    if (u.size == 0)
        return true;
    u.image = (uint8_t *)calloc(1, u.size);
    u.shadow = (float *)malloc((size_t)u.size * 2U);
    if (!u.image || !u.shadow)
    {
        free(u.image);
        free(u.shadow);
        u = UniformImage{}; // Retry the allocation on the next draw.
        return false;
    }
    /* All-ones bytes never match real input, so the first write always lands. */
    memset(u.shadow, 0xFF, (size_t)u.size * 2U);
    u.dirty = true;
    u.gpu_copy = nullptr;
    u.gens_valid = false;
    u.skin_valid = false;
    return true;
}

static void FreeUniformImage(UniformImage &u)
{
    free(u.image);
    free(u.shadow);
    u = UniformImage{};
}

/* 32-bit word views of float data. may_alias keeps the word loads legal for
 * float storage; every pointer passed here is 4-byte aligned. */
typedef uint32_t __attribute__((may_alias)) GxmAliasU32;

/* Bitwise compare of n words: the same answer as memcmp over n * 4 bytes
 * (so -0.0f differs from +0.0f and NaN payloads compare by bits), inlined
 * instead of a libc call for the 4 to 16 floats of a uniform. */
static inline bool WordsEqual(const void *a, const void *b, unsigned int n)
{
    const GxmAliasU32 *x = (const GxmAliasU32 *)a;
    const GxmAliasU32 *y = (const GxmAliasU32 *)b;
    for (unsigned int i = 0; i < n; ++i)
    {
        if (x[i] != y[i])
            return false;
    }
    return true;
}

static inline void WordsCopy(void *dst, const void *src, unsigned int n)
{
    GxmAliasU32 *d = (GxmAliasU32 *)dst;
    const GxmAliasU32 *s = (const GxmAliasU32 *)src;
    for (unsigned int i = 0; i < n; ++i)
        d[i] = s[i];
}

static inline void WordsCopyPair(void *dst_a, void *dst_b, const void *src, unsigned int n)
{
    GxmAliasU32 *a = (GxmAliasU32 *)dst_a;
    GxmAliasU32 *b = (GxmAliasU32 *)dst_b;
    const GxmAliasU32 *s = (const GxmAliasU32 *)src;
    unsigned int i = 0;
#if defined(__vita__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    for (; i + 4U <= n; i += 4U)
    {
        const uint32x4_t v = vld1q_u32(s + i);
        vst1q_u32(a + i, v);
        vst1q_u32(b + i, v);
    }
#endif
    for (; i < n; ++i)
    {
        const GxmAliasU32 v = s[i];
        a[i] = v;
        b[i] = v;
    }
}

static inline void CopyToGpuMemory(void *dst, const void *src, size_t bytes)
{
#if defined(__vita__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t pos = 0;
    for (; pos + 32U <= bytes; pos += 32U)
    {
        vst1q_u8(d + pos, vld1q_u8(s + pos));
        vst1q_u8(d + pos + 16U, vld1q_u8(s + pos + 16U));
    }
    if (pos + 16U <= bytes)
    {
        vst1q_u8(d + pos, vld1q_u8(s + pos));
        pos += 16U;
    }
    if (pos < bytes)
    {
        if (bytes >= 16U)
        {
            const size_t last = bytes - 16U;
            vst1q_u8(d + last, vld1q_u8(s + last));
        }
        else
            memcpy(d + pos, s + pos, bytes - pos);
    }
#else
    memcpy(dst, src, bytes);
#endif
}

static inline void NoteMatrixWrite(GxmMatrixTrack track)
{
    ++g_matrix_gen[track];
    ++g_matrices_gen;
}

static inline void NoteAllMatrixWrites()
{
    for (int i = 0; i < MTX_COUNT; ++i)
        ++g_matrix_gen[i];
    ++g_matrices_gen;
}

static inline void CopyMatrixAndNote(float *dst, const float *src, unsigned int count,
                                     GxmMatrixTrack track)
{
    WordsCopy(dst, src, count);
    NoteMatrixWrite(track);
}

template<size_t N>
static inline bool UniformNameIs(const char *name, const char (&literal)[N])
{
    static_assert(N > 0, "uniform name literals include a terminator");
    for (size_t i = 0; i < N; ++i)
    {
        if (name[i] != literal[i])
            return false;
    }
    return true;
}

/* There are over 90 call sites. Inlining the SDK fallback and the two
 * comparisons at each site crowds the render loop out of the L1 I-cache. */
[[gnu::noinline]] static void UniPut(UniformImage &u, const GxmUniformParam &prm,
                                    unsigned int count, const float *data)
{
    const SceGxmProgramParameter *p = prm.p;
    if (!p)
        return;
    /* Resource indices count 32-bit words; F16 parameters pack two values per
     * word, so 2 shadow floats per word keep every parameter's slot apart. */
    const unsigned int base = prm.shadow_base;
    const bool direct = prm.direct_byte_offset >= 0 && count <= prm.direct_max_floats;
    if (base + count <= u.size / 2U)
    {
        float *sh = u.shadow + base;
        if (WordsEqual(sh, data, count))
            return;
        if (direct)
            WordsCopyPair(sh, u.image + prm.direct_byte_offset, data, count);
        else
        {
            WordsCopy(sh, data, count);
            if (sceGxmSetUniformDataF(u.image, p, 0, count, data) != 0)
                u.write_failed = true;
        }
    }
    /* A verified plain F32 block takes the bytes sceGxmSetUniformDataF would
     * write; anything else (F16, padded rows, larger counts) keeps the call. */
    else if (direct)
        WordsCopy(u.image + prm.direct_byte_offset, data, count);
    else if (sceGxmSetUniformDataF(u.image, p, 0, count, data) != 0)
        u.write_failed = true;
    u.dirty = true;
}

static inline bool BindUniformImage(bool fragment, const void *ptr)
{
    return (fragment ? sceGxmSetFragmentDefaultUniformBuffer(g_ctx, ptr)
                     : sceGxmSetVertexDefaultUniformBuffer(g_ctx, ptr)) == 0;
}

/* A reserved block belongs to libgxm's ring and is valid for one draw.
 * Never cache the reservation or a binding rejected by the driver. */
[[gnu::noinline]] static bool ReserveUniformImage(UniformImage &u, bool fragment, const void **bound)
{
    void *rb = nullptr;
    const int rc = fragment ? sceGxmReserveFragmentDefaultUniformBuffer(g_ctx, &rb)
                            : sceGxmReserveVertexDefaultUniformBuffer(g_ctx, &rb);
    ++g_perf.uni_fallback;
    u.gpu_copy = nullptr;
    *bound = nullptr;
    if (rc != 0 || !rb)
        return false;
    CopyToGpuMemory(rb, u.image, u.size);
    return true;
}

[[gnu::noinline]] static bool UploadUniformImage(UniformImage &u, bool fragment, const void **bound)
{
    void *dst = AllocUniformRing(u.size);
    if (!dst)
        return ReserveUniformImage(u, fragment, bound);
    CopyToGpuMemory(dst, u.image, u.size);
    if (!BindUniformImage(fragment, dst))
        return ReserveUniformImage(u, fragment, bound);
    u.gpu_copy = dst;
    u.gpu_frame = g_frame_index;
    u.dirty = false;
    *bound = dst;
    ++g_perf.uniform_uploads;
    return true;
}

static inline bool UniCommit(UniformImage &u, bool fragment)
{
    const void **bound = fragment ? &g_dc.fs_uniforms : &g_dc.vs_uniforms;
    if (u.write_failed)
    {
        // A failed SDK write may have updated only the float shadow. Drop
        // both CPU images and retry all generation-gated parameters next time.
        FreeUniformImage(u);
        *bound = nullptr;
        return false;
    }
    if (!u.dirty && u.gpu_copy && u.gpu_frame == g_frame_index)
    {
        if (*bound != u.gpu_copy)
        {
            if (!BindUniformImage(fragment, u.gpu_copy))
                return ReserveUniformImage(u, fragment, bound);
            *bound = u.gpu_copy;
        }
        return true;
    }
    return UploadUniformImage(u, fragment, bound);
}

#if defined(MIKUPAN_VITA_GPU_SKINNING)
/* Vertex-stage skinning capability probe: verifies uBoneRows reflects
 * VS_SKIN_MAX_BONES * 4 float4 entries and sceGxmSetUniformDataF accepts
 * a full-length write before enabling GPU skinning. */
static bool ProbeSkinUniforms(void)
{
    for (int i = VS_MESH_0x2_SKIN; i <= VS_MESH_0xA_SKIN_PAR && i < VS_COUNT; ++i)
    {
        const VsParams &vp = g_vs_params[i];
        if (!g_vs_progs[i].program)
            continue;
        if (!vp.uBoneRows.p || !vp.uSkinParams.p)
            return false;
        if (sceGxmProgramParameterGetComponentCount(vp.uBoneRows.p) != 4)
            return false;
        if (sceGxmProgramParameterGetArraySize(vp.uBoneRows.p) <
            (unsigned int)(VS_SKIN_MAX_BONES * 4))
            return false;
        if (sceGxmProgramParameterGetArraySize(vp.uSkinParams.p) < 1)
            return false;
    }

    UniformImage &vu = g_vs_uni[VS_MESH_0x2_SKIN];
    if (!vu.inited && !InitUniformImage(vu, g_vs_progs[VS_MESH_0x2_SKIN].program))
        return false;
    if (vu.image == nullptr || vu.size == 0)
        return false;

    static const float zeros[VS_SKIN_MAX_BONES * 16] = {};
    const bool ok =
        sceGxmSetUniformDataF(vu.image, g_vs_params[VS_MESH_0x2_SKIN].uBoneRows.p,
                              0, VS_SKIN_MAX_BONES * 16, zeros) == 0 &&
        sceGxmSetUniformDataF(vu.image, g_vs_params[VS_MESH_0x2_SKIN].uSkinParams.p,
                              0, 4, zeros) == 0;
    FreeUniformImage(vu);
    return ok;
}
#endif /* MIKUPAN_VITA_GPU_SKINNING */

static void ApplyViewportAndClip()
{
    if (!g_in_scene || !g_ctx)
        return;
    float sx = 1.0f, sy = 1.0f;
    if (g_target == MIKUPAN_GPU_TARGET_SCENE && g_logical_scene_w > 0 && g_logical_scene_h > 0 &&
        (g_scene_w != g_logical_scene_w || g_scene_h != g_logical_scene_h))
    {
        sx = (float)g_scene_w / (float)g_logical_scene_w;
        sy = (float)g_scene_h / (float)g_logical_scene_h;
    }
    const float vx = (float)g_viewport[0] * sx;
    const float vy = (float)g_viewport[1] * sy;
    const float vw = (g_viewport[2] > 0) ? ((float)g_viewport[2] * sx) : (float)g_target_w;
    const float vh = (g_viewport[3] > 0) ? ((float)g_viewport[3] * sy) : (float)g_target_h;
    sceGxmSetViewport(g_ctx,
                      vx + 0.5f * vw, 0.5f * vw,
                      vy + 0.5f * vh, -0.5f * vh,
                      0.0f, 1.0f);

    int x0 = 0, y0 = 0, x1 = g_target_w - 1, y1 = g_target_h - 1;
    if (g_scissor_enabled)
    {
        x0 = (int)((float)g_scissor[0] * sx);
        y0 = (int)((float)g_scissor[1] * sy);
        x1 = (int)((float)(g_scissor[0] + g_scissor[2]) * sx) - 1;
        y1 = (int)((float)(g_scissor[1] + g_scissor[3]) * sy) - 1;
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= g_target_w) x1 = g_target_w - 1;
    if (y1 >= g_target_h) y1 = g_target_h - 1;
    if (x1 < x0 || y1 < y0)
    {
        sceGxmSetRegionClip(g_ctx, SCE_GXM_REGION_CLIP_ALL, 0, 0, 0, 0);
    }
    else
    {
        sceGxmSetRegionClip(g_ctx, SCE_GXM_REGION_CLIP_OUTSIDE,
                            (unsigned int)x0, (unsigned int)y0,
                            (unsigned int)x1, (unsigned int)y1);
    }
}

// Only a successful clear requested by the rendered tick can certify black.
static bool g_check_scene_clear = false;
static bool EnsureSceneClear();

extern "C" unsigned int MikuPan_VitaGpuFreshBlackSceneSerial(void)
{
    // Photo review can ask for proof of black before the first draw.
    if (g_scene_clear_check_pending && g_shader_override < 0)
        EnsureSceneClear();
    if (!g_in_scene || g_target != MIKUPAN_GPU_TARGET_SCENE || !g_scene_color_id ||
        g_target_color_id != g_scene_color_id || g_skip_draw || g_shader_override >= 0 ||
        g_pending_clear_color || g_pending_clear_depth || !g_textures[g_scene_color_id].used)
        return 0;
    return g_textures[g_scene_color_id].write_serial == g_black_scene_serial
               ? g_black_scene_serial : 0;
}

// The photo pass can omit a colour-only operation on an unchanged black
// scene. Check the actual target and effective blend after all state setup.
extern "C" int MikuPan_VitaGpuBlackReviewDraw(unsigned int serial, int blend, int mode)
{
    if (!serial || !g_in_scene || g_target != MIKUPAN_GPU_TARGET_SCENE ||
        !g_scene_color_id || g_target_color_id != g_scene_color_id ||
        g_skip_draw || g_shader_override >= 0 || g_pending_clear_color || g_pending_clear_depth ||
        !g_textures[g_scene_color_id].used || g_textures[g_scene_color_id].write_serial != serial ||
        g_state.depth_write || !g_state.blend_enabled || g_state.blend_mode_low != blend ||
        g_state.fixed_alpha >= 0.0f)
        return 0;
    if (blend == MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD)
        return mode == -1 && g_current_shader == UNTEXTURED_COLOURED_SPRITE_SHADER;
    return (blend == MIKUPAN_GPU_BLEND_NORMAL || blend == MIKUPAN_GPU_BLEND_ADDITIVE) &&
           (mode == 0 || mode == 4) && g_current_shader == HEAT_HAZE_SHADER &&
           g_uniforms.uFlags2[3] == mode;
}

extern "C" void MikuPan_VitaFinderRefused(FinderClip::Refusal reason)
{
    if (PipelineMarkers()) g_pipeline.refusal=reason;
}

// Resolve late failures once, after all meshes. A transient invalid mesh
// or a copy after a successful clip must never count as a refused frame.
static void RecordFinderOutcome()
{
    using Reason=FinderClip::Refusal;
    auto &p=g_pipeline;
    if (p.finder.used) return;
    auto reason=p.refusal;
    if (reason==Reason::Other) {
        if (p.copy) reason=Reason::Copy;
        else if (p.finder.cooldown) reason=Reason::DQ;
        else if (p.finder.armed && !p.finder.cleared) reason=Reason::Clear;
    }
    ++p.refused[unsigned(reason)];
}

extern "C" void MikuPan_VitaPredictFinder(FinderClip::Aperture a, int w, int h)
{
    auto &p=g_pipeline;
    const bool clear=!g_in_scene && g_pending_clear_color && g_pending_clear_depth;
    const bool eligible=!g_skip_draw && w==g_logical_scene_w && h==g_logical_scene_h &&
        g_scene_w==960 && g_scene_h==544 && !(MikuPan_VitaFinderSkipMask & MIKUPAN_FINDER_SKIP_3DCLIP);
    p.finder.predict(eligible && clear && !p.copy,FinderClip::Tiles(a,w,h,g_scene_w,g_scene_h));
    p.predicted=p.finder.armed;
    if (PipelineMarkers()) {
        using Reason=FinderClip::Refusal;
        if (p.copy) p.refusal=Reason::Copy;
        else if (!clear) p.refusal=Reason::Clear;
        else if (!eligible) p.refusal=Reason::Other;
        else if (!p.predicted && p.refusal!=Reason::DQ) p.refusal=Reason::Armed;
    }
}

extern "C" bool MikuPan_VitaFinder3dClippedThisFrame()
{
    return g_pipeline.finder.used;
}

static bool ClipFinderMesh()
{
    auto &p=g_pipeline;
    const bool first=!p.finder.used;
    if (!p.predicted || !p.finder.mesh(!p.copy && !g_scissor_enabled && !g_pass_failed &&
        g_shader_override<0 && g_target==MIKUPAN_GPU_TARGET_SCENE &&
        g_target_color_id==g_scene_color_id && g_target_depth_id==g_scene_depth_id)) return false;
    const auto r=p.finder.rect;
    sceGxmSetRegionClip(g_ctx,SCE_GXM_REGION_CLIP_OUTSIDE,r.left,r.top,r.right,r.bottom);
    if (first && PipelineMarkers()) ++p.fclip3d_hits;
    return true;
}

static void DrawClearQuad(bool clear_color, bool clear_depth)
{
    if (!g_in_scene || !g_ctx || !g_clear_quad_verts || !g_clear_quad_idx)
    {
        g_pass_failed = true;
        return;
    }
    SceGxmVertexProgram *vp = GetOrCreateVertexProgram(VS_CLEAR, kClearPipelineSlot);
    const uint8_t mask = clear_color ? SCE_GXM_COLOR_MASK_ALL : SCE_GXM_COLOR_MASK_NONE;
    SceGxmFragmentProgram *fp = GetOrCreateFragmentProgram(FS_CLEAR, VS_CLEAR, 0, 0, mask, g_target_is_r8);
    if (!vp || !fp)
    {
        g_pass_failed = true;
        return;
    }

    sceGxmSetViewport(g_ctx,
                      0.5f * (float)g_target_w, 0.5f * (float)g_target_w,
                      0.5f * (float)g_target_h, -0.5f * (float)g_target_h,
                      0.0f, 1.0f);
    sceGxmSetRegionClip(g_ctx, SCE_GXM_REGION_CLIP_OUTSIDE,
                        0, 0, (unsigned int)(g_target_w - 1), (unsigned int)(g_target_h - 1));
    sceGxmSetCullMode(g_ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontPolygonMode(g_ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    sceGxmSetFrontDepthFunc(g_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(g_ctx, (clear_depth && g_target_has_depth)
                                              ? SCE_GXM_DEPTH_WRITE_ENABLED
                                              : SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetVertexProgram(g_ctx, vp);
    sceGxmSetFragmentProgram(g_ctx, fp);

    bool z_ok = false, color_ok = false;
    void *vbuf = nullptr;
    if (sceGxmReserveVertexDefaultUniformBuffer(g_ctx, &vbuf) == 0 && vbuf)
    {
        /* Resolved once at shader load; same parameter the name lookup
         * returned, without the import call per clear. */
        const SceGxmProgramParameter *pz = g_vs_params[VS_CLEAR].uClearZ.p;
        float z = 1.0f;
        if (pz)
            z_ok = sceGxmSetUniformDataF(vbuf, pz, 0, 1, &z) == 0;
    }
    void *fbuf = nullptr;
    if (sceGxmReserveFragmentDefaultUniformBuffer(g_ctx, &fbuf) == 0 && fbuf)
    {
        const SceGxmProgramParameter *pc = g_fs_params[FS_CLEAR].uClearColor.p;
        float c[4] = {0.0f, 0.0f, 0.0f, (g_target == MIKUPAN_GPU_TARGET_SHADOW) ? 0.0f : 1.0f};
        if (pc)
            color_ok = sceGxmSetUniformDataF(fbuf, pc, 0, 4, c) == 0;
    }
    const int stream_rc = sceGxmSetVertexStream(g_ctx, 0, g_clear_quad_verts);
    const int draw_rc = DrawGxm(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_clear_quad_idx, 6);
    if (g_check_scene_clear && clear_color && color_ok && z_ok && !stream_rc && !draw_rc)
    {
        g_black_scene_serial = g_textures[g_scene_color_id].write_serial;
        g_pipeline.finder.cleared = clear_depth;
    }
    if (!color_ok || !z_ok || stream_rc || draw_rc)
        g_pass_failed = true;
    InvalidateDrawCache();
    ApplyViewportAndClip();
}

static bool EnsureRenderTargetCreated(TextureEntry *t)
{
    if (!t || !t->used || t->rt)
        return t && t->rt;
    SceGxmRenderTargetParams rtp;
    memset(&rtp, 0, sizeof(rtp));
    rtp.flags = 0;
    rtp.width = (uint16_t)t->width;
    rtp.height = (uint16_t)t->height;
    /* Mid-frame copies split the scene target and start a scene on the copy
     * target several times a frame. Ask for 16 scene slots per frame; the
     * SDK caps this at SCE_GXM_MAX_SCENES_PER_RENDERTARGET, which the vitasdk
     * headers do not define, so fall back to 8 (the previous value) if the
     * driver rejects 16. The accepted value is logged once. */
    static uint16_t s_scenes_per_frame = 16;
    static bool s_scenes_logged = false;
    rtp.scenesPerFrame = s_scenes_per_frame;
    rtp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    rtp.multisampleLocations = 0;
    rtp.driverMemBlock = -1;
    int rc = sceGxmCreateRenderTarget(&rtp, &t->rt);
    if (rc != 0 && s_scenes_per_frame > 8)
    {
        MikuPan_DiagLog("GXM: CreateRenderTarget scenesPerFrame=%u rejected (0x%08x), using 8",
                        (unsigned)s_scenes_per_frame, (unsigned)rc);
        s_scenes_per_frame = 8;
        rtp.scenesPerFrame = s_scenes_per_frame;
        rc = sceGxmCreateRenderTarget(&rtp, &t->rt);
    }
    if (rc == 0 && !s_scenes_logged)
    {
        s_scenes_logged = true;
        MikuPan_DiagLog("GXM: offscreen render targets use scenesPerFrame=%u",
                        (unsigned)s_scenes_per_frame);
    }
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: CreateRenderTarget(%dx%d) failed: 0x%08x", t->width, t->height, (unsigned)rc);
        t->rt = nullptr;
        return false;
    }
    return true;
}

#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
// Screen-copy grids test the original scene depth. Keep the attachment
// and its forced load. If no draw writes depth or stencil, backing memory
// already holds the right S8D24 values when this scene ends.
static bool g_grid_readonly_depth = false;
// Keep the target's logical depth ID and capabilities across colour-only passes.
// This backend does not enable stencil tests or writes for scene draws.
static bool g_scene_depthless = false;
namespace dq { static inline bool HasPendingWork(); }

static bool DrawNeedsDepth()
{
    return g_state.depth_write || (g_state.depth_test && g_state.depth_func != GL_ALWAYS);
}

static uint32_t g_grid_depth_miss = 0u - kGridDepthRetryFrames;
static uint32_t g_depthless_miss = 0u - kGridDepthRetryFrames;

static bool CanReadGridDepth()
{
    const LastCopy &c = g_last_copy;
    return g_target == MIKUPAN_GPU_TARGET_SCENE && g_target_color_id == g_scene_color_id &&
           g_target_depth_id == g_scene_depth_id && !g_pending_clear_color && !g_pending_clear_depth &&
           g_current_shader == HEAT_HAZE_SHADER && g_shader_override < 0 &&
           g_state.depth_test && !g_state.depth_write &&
           c.src == g_scene_color_id && c.dst && c.dst < kMaxTextures &&
           c.dst == g_bound_tex[0] && g_textures[c.dst].used &&
           c.w == g_scene_w && c.h == g_scene_h && c.dst_serial && c.dst_serial != UINT32_MAX &&
           g_textures[c.dst].write_serial == c.dst_serial &&
           g_textures[c.src].write_serial == c.dst_serial + 1u &&
           g_frame_index - g_grid_depth_miss >= kGridDepthRetryFrames;
}

// No depth writes have occurred in this pass. Reopen normally *before*
// the first write. Only back off the optimization that opened this pass.
static void EndGridReadOnlyPass()
{
    if (g_pipeline.temporal_readonly)
        g_pipeline.temporal_depth_miss = g_frame_index;
    else if (g_scene_depthless)
        g_depthless_miss = g_frame_index;
    else
        g_grid_depth_miss = g_frame_index;
    MikuPan_GPUFlushRenderPass();
}
#endif

// A successful clear already restored the viewport and clip. A failed
// clear may have returned before setting either, so keep the caller's restore.
static inline bool ApplyPendingClear()
{
    if (!g_pending_clear_color && !g_pending_clear_depth)
        return false;
    g_check_scene_clear = g_target == MIKUPAN_GPU_TARGET_SCENE &&
                          g_scene_clear_check_pending && g_pending_clear_color;
    DrawClearQuad(g_pending_clear_color, g_pending_clear_depth);
    g_check_scene_clear = false;
    g_scene_clear_check_pending = false;
    g_pending_clear_color = false;
    g_pending_clear_depth = false;
    return !g_pass_failed;
}

static bool BeginActiveScene(bool depth_only_clear = false)
{
    const auto fail = []() {
        g_pass_failed = true;
        return false;
    };
    if (g_skip_draw || !g_gxm_inited || !g_ctx)
        return fail();
#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
    // Applies to both ordinary draws and the pre-submit call for late probes.
    // Reopen before touching depth, with the original backing store intact.
    if (g_scene_depthless && (depth_only_clear || g_pending_clear_depth ||
                              DrawNeedsDepth() || dq::HasPendingWork()))
        EndGridReadOnlyPass();
#endif
    /* Every draw and clear into an offscreen target comes through here. */
    if (!depth_only_clear && g_target != MIKUPAN_GPU_TARGET_WINDOW)
        MarkTextureWritten(g_target_color_id);
    if (g_in_scene)
    {
        ApplyPendingClear();
        return true;
    }

    SceGxmRenderTarget *rt = nullptr;
    SceGxmColorSurface *cs = nullptr;
    SceGxmDepthStencilSurface *ds = nullptr;
    SceGxmSyncObject *frag_sync = nullptr;

    if (g_target == MIKUPAN_GPU_TARGET_WINDOW)
    {
        rt = g_window_rt;
        cs = &g_disp_surfaces[g_back_idx];
        if (!g_window_sync_used_this_frame)
        {
            frag_sync = g_disp_syncs[g_back_idx];
            g_window_sync_used_this_frame = true;
        }
    }
    else
    {
        if (g_target_color_id == 0 || g_target_color_id >= kMaxTextures || !g_textures[g_target_color_id].used)
            return fail();
        TextureEntry *ct = &g_textures[g_target_color_id];
        if (!EnsureRenderTargetCreated(ct))
            return fail();
        rt = ct->rt;
        cs = &ct->color_surf;
        if (g_target_has_depth && g_target_depth_id > 0 && g_target_depth_id < kMaxTextures &&
            g_textures[g_target_depth_id].used && g_textures[g_target_depth_id].is_depth)
        {
            ds = &g_textures[g_target_depth_id].depth_surf;
        }
    }

    if (g_target == MIKUPAN_GPU_TARGET_MIRROR && !ds)
        return fail();
    const bool mirror_discard = (g_target == MIKUPAN_GPU_TARGET_MIRROR);
#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
    // A queued probe must join this pass at present, even if its first
    // draw is a fullscreen effect. Avoid repeated split/reload misses.
    const bool temporal_resume = ds && g_pipeline.temporal.readOnly(
        g_target == MIKUPAN_GPU_TARGET_SCENE && g_target_color_id == g_scene_color_id &&
        g_target_depth_id == g_scene_depth_id,
        depth_only_clear || g_pending_clear_color || g_pending_clear_depth, false);
    g_pipeline.temporal.resume = false;
    // Keep writable depth attached during cooldown. Dropping it would
    // force another split on the same HUD write or a late depth query.
    const bool temporal_read_only = temporal_resume &&
        g_frame_index - g_pipeline.temporal_depth_miss >= kGridDepthRetryFrames;
    const bool depthless = !temporal_resume && ds && g_target == MIKUPAN_GPU_TARGET_SCENE &&
        g_target_color_id == g_scene_color_id && g_target_depth_id == g_scene_depth_id &&
        !depth_only_clear && !g_pending_clear_color && !g_pending_clear_depth &&
        !DrawNeedsDepth() && !dq::HasPendingWork() &&
        g_frame_index - g_depthless_miss >= kGridDepthRetryFrames;
    if (depthless)
        ds = nullptr;
    const bool grid_read_only = temporal_read_only || (ds && !depth_only_clear && CanReadGridDepth());
#else
    const bool grid_read_only = false;
#endif
    if (ds)
    {
        sceGxmDepthStencilSurfaceSetForceLoadMode(
            ds, g_pending_clear_depth ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED
                                      : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
        sceGxmDepthStencilSurfaceSetForceStoreMode(
            ds, (mirror_discard || grid_read_only) ? SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED
                                                   : SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
    }
    const uint64_t bt0 = SDL_GetPerformanceCounter();
    int rc = sceGxmBeginScene(g_ctx, 0, rt, nullptr, nullptr, frag_sync, cs, ds);
    PerfAddTicks(g_perf.begin_scene_ticks, bt0, SDL_GetPerformanceCounter());
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: sceGxmBeginScene(target=%d %dx%d) failed: 0x%08x",
                        (int)g_target, g_target_w, g_target_h, (unsigned)rc);
        return fail();
    }
    g_in_scene = true;
#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
    if (temporal_read_only && PipelineMarkers()) ++g_pipeline.zro_hits;
    g_pipeline.temporal_readonly = temporal_read_only;
    g_grid_readonly_depth = grid_read_only;
    g_scene_depthless = depthless;
#endif
    if (g_trace_mark_scenes)
        TraceSceneBegin(bt0);
    ++g_perf.scenes_begun;
    InvalidateDrawCache();

    if (!ApplyPendingClear())
        ApplyViewportAndClip();
    return true;
}

static bool EnsureSceneClear()
{
    return !SceneClearPending() || BeginActiveScene();
}

static void SetUniformIfPresent(void *ubuf, const SceGxmProgram *prog,
                                const char *name, unsigned int count, const float *data)
{
    const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(prog, name);
    if (p)
        sceGxmSetUniformDataF(ubuf, p, 0, count, data);
}

static SceGxmDepthFunc DepthFuncFromGL(unsigned int gl_func)
{
    switch (gl_func)
    {
        case GL_NEVER:    return SCE_GXM_DEPTH_FUNC_NEVER;
        case GL_LESS:     return SCE_GXM_DEPTH_FUNC_LESS;
        case GL_EQUAL:    return SCE_GXM_DEPTH_FUNC_EQUAL;
        case GL_LEQUAL:   return SCE_GXM_DEPTH_FUNC_LESS_EQUAL;
        case GL_GREATER:  return SCE_GXM_DEPTH_FUNC_GREATER;
        case GL_NOTEQUAL: return SCE_GXM_DEPTH_FUNC_NOT_EQUAL;
        case GL_GEQUAL:   return SCE_GXM_DEPTH_FUNC_GREATER_EQUAL;
        case GL_ALWAYS:
        default:          return SCE_GXM_DEPTH_FUNC_ALWAYS;
    }
}

static bool BindSamplerSlot(int slot, unsigned int tex_id, bool force_nearest,
                            MonoSampler *mono = nullptr)
{
    // A caster must never read the mask it is currently writing.
    if (g_target == MIKUPAN_GPU_TARGET_SHADOW && tex_id == g_target_color_id)
    {
        tex_id = g_white_tex_id;
        mono = nullptr;
    }
    unsigned int id = tex_id;
    if (id == 0 || id >= kMaxTextures || !g_textures[id].used)
    {
        id = g_white_tex_id;
        if (id == 0 || id >= kMaxTextures || !g_textures[id].used)
            return false;
    }
    TextureEntry &t = g_textures[id];
    const int want_nearest = (force_nearest || g_sampler_nearest_override) ? 1 : 0;
    const bool cacheable = (unsigned int)slot < kCachedTexUnits;
    const uint32_t bit = cacheable ? (1u << slot) : 0u;
    if (cacheable && (g_dc.tex_valid & bit) &&
        g_dc.tex_id[slot] == id && g_dc.tex_nearest[slot] == want_nearest &&
        g_dc.tex_mono[slot] == (mono != nullptr))
    {
        t.last_used_frame = g_frame_index;
        return true;
    }
    t.last_used_frame = g_frame_index;
    SceGxmTexture &tex = mono ? mono->tex : t.gxm_tex;
    int &last_nearest = mono ? mono->last_nearest : t.last_nearest;
    if (last_nearest != want_nearest)
    {
        SceGxmTextureFilter flt = want_nearest ? SCE_GXM_TEXTURE_FILTER_POINT : SCE_GXM_TEXTURE_FILTER_LINEAR;
        // LINEAR_STRIDED stores stride bits in the min-filter field. GXM
        // rejects SetMinFilter on those textures (movies and title PNGs).
        // SetMagFilter controls both directions for this layout.
        if ((sceGxmTextureGetType(&tex) != SCE_GXM_TEXTURE_LINEAR_STRIDED &&
             sceGxmTextureSetMinFilter(&tex, flt) != 0) ||
            sceGxmTextureSetMagFilter(&tex, flt) != 0)
        {
            last_nearest = -1;
            InvalidateGxmTextureCacheId(id);
            return false;
        }
        last_nearest = want_nearest;
        InvalidateGxmTextureCacheIdExcept(id, (unsigned int)slot);
    }
    if (cacheable)
    {
        static_assert(sizeof(SceGxmTexture) == 16 && alignof(SceGxmTexture) >= alignof(uint32_t));
        g_dc.tex_mono[slot] = mono != nullptr;
        if ((g_dc.tex_valid & bit) && WordsEqual(&g_dc.tex[slot], &tex, 4))
        {
            g_dc.tex_id[slot] = id;
            g_dc.tex_nearest[slot] = (int8_t)want_nearest;
            return true;
        }
        if (sceGxmSetFragmentTexture(g_ctx, (unsigned int)slot, &tex) != 0)
        {
            ClearGxmTextureCacheSlot((unsigned int)slot);
            return false;
        }
        g_dc.tex[slot] = tex;
        g_dc.tex_id[slot] = id;
        g_dc.tex_nearest[slot] = (int8_t)want_nearest;
        g_dc.tex_valid |= bit;
        return true;
    }
    return sceGxmSetFragmentTexture(g_ctx, (unsigned int)slot, &tex) == 0;
}


static SpotClip::Box *const g_spot_bounds = new(std::nothrow) SpotClip::Box[kMaxBuffers]();

static unsigned StaticPositionStride(int pipeline)
{
    if (pipeline == POSITION3_NORMAL3_UV2_SOA) return 12u;
    if (pipeline == POSITION3_NORMAL3_UV2) return 24u;
#ifdef MIKUPAN_VITA_PACKED_PRESETS
    if (pipeline == MIKUPAN_PACKED_PRESET_VAO) return 32u;
#endif
    return 0u;
}

struct PackedSpots
{
    SpotClip::Cone cone[2] = {};
    SpotClip::Cone third_cone = {};

    int count = 0;
    bool has_specular = false;
    bool color_fast = false;
    bool color_fast3 = false;
    bool all_gray = true;
    float pos[3][4] = {};
    float dir[3][4] = {};
    float diff[3][4] = {};
    float spec[3][4] = {};
    float pow[3][4] = {};
    float intens[3][4] = {};
};

static bool g_buffer_gray_color[kMaxBuffers] = {};

// Match the stride-12 aColor streams in CreateVertexProgram. Slot 4 is
// outside the four VAO streams, and buffer ID zero means missing.
static unsigned int StaticColorSlot(const VaoEntry &v)
{
    if (!v.used) return 4;
    unsigned slot;
    switch (v.pipeline_type)
    {
        case POSITION3_NORMAL3_UV2: slot = 2; break;
        case POSITION3_NORMAL3_UV2_SOA: slot = 3; break;
#ifdef MIKUPAN_VITA_PACKED_PRESETS
        case MIKUPAN_PACKED_PRESET_VAO: slot = 1; break;
#endif
        default: return 4;
    }
    return slot < v.num_buffers ? slot : 4;
}

static unsigned int StaticColorBuffer(const VaoEntry &v)
{
    const unsigned slot = StaticColorSlot(v);
    return slot < 4 ? v.buffers[slot] : 0;
}

static inline bool RgbIsGray(const void *data)
{
    const auto rgb = SpotClip::Read3(data); // memcpy, also safe for unaligned uploads
    return SpotClip::Finite(rgb.x) && SpotClip::Finite(rgb.y) && SpotClip::Finite(rgb.z) &&
           fabsf(rgb.x - rgb.y) <= 1e-4f && fabsf(rgb.y - rgb.z) <= 1e-4f;
}

#ifdef MIKUPAN_VITA_MESH_REFRESH
static bool StaticColorsAreGray(const void *data, unsigned size)
{
    constexpr unsigned stride = 3 * sizeof(float);
    if (!data || !size || size % stride) return false;
    const auto *bytes = static_cast<const uint8_t *>(data);
    for (unsigned offset = 0; offset < size; offset += stride)
        if (!RgbIsGray(bytes + offset)) return false;
    return true;
}
#endif

static bool NonSpotLightsAreGray()
{
    static uint32_t generation = UINT32_MAX;
    static bool gray = false;
    if (generation == g_lights_gen)
        return gray;
    generation = g_lights_gen;
    gray = RgbIsGray(g_lights.uAmbient);
    for (int i = 0; gray && i < 3 && i < g_lights.uParCount[0]; ++i)
        gray = RgbIsGray(g_lights.uParDiffuse[i]) && RgbIsGray(g_lights.uParSpecular[i]);
    for (int i = 0; gray && i < 3 && i < g_lights.uPointCount[0]; ++i)
        gray = RgbIsGray(g_lights.uPointDiffuse[i]) && RgbIsGray(g_lights.uPointSpecular[i]);
    return gray;
}

static bool MeshLightIsGrayscale(const PackedSpots &spots)
{
    if (!spots.all_gray || !NonSpotLightsAreGray())
        return false;
    const int shader = (g_shader_override >= 0 && g_shader_override < MAX_SHADER_PROGRAMS)
                           ? g_shader_override : g_current_shader;
    if (shader != MESH_0x12_SHADER)
        return shader == MESH_0x2_SHADER || shader == MESH_0xA_SHADER ||
               shader == MESH_0x2_SKINNED_SHADER || shader == MESH_0xA_SKINNED_SHADER;
    if (!g_bound_vao || g_bound_vao >= kMaxVaos)
        return false;
    const unsigned color_id = StaticColorBuffer(g_vaos[g_bound_vao]);
    return color_id && color_id < kMaxBuffers && g_buffer_gray_color[color_id];
}

struct MonoDraw
{
    MonoSampler *sampler = nullptr;
    void *colors = nullptr;
    unsigned color_slot = 4;
    bool lights = false;
    bool vertex_failed = false;
    uint8_t diffuse_slot = 0;
};

static inline float MonoValue(const float *rgb)
{
    return (rgb[0] + rgb[1] + rgb[2]) * 0.3333f;
}

#ifdef MIKUPAN_USE_GXM_BACKEND
// Optional copies must never evict a source, restart a scene or stall the GPU.
static constexpr size_t kMonoPixelLimit = 8U << 20;
static constexpr size_t kMonoVertexLimit = 1U << 20;

// Match the heap's rounded allocation sizes, including tiny padded rows.
static size_t MonoPixelBytes(const TextureEntry &t) { return (t.alloc_bytes / 2 + 63u) & ~size_t(63); }
static size_t MonoVertexBytes(const BufferEntry &b) { return (b.size + 15u) & ~size_t(15); }

static void DropMonoSampler(TextureEntry &t)
{
    if (!t.mono) return;
    g_mono_pixels.retire(t.mono->data, MonoPixelBytes(t), t.mono->cdram);
    delete t.mono;
    t.mono = nullptr;
}

static void DropMonoColors(BufferEntry &b)
{
    if (!b.mono_rgb) return;
    g_mono_vertices.retire(b.mono_rgb, MonoVertexBytes(b), false);
    b.mono_rgb = nullptr;
}

static void DropAllMonoCopies()
{
    if (g_mono_pixels.used)
        for (auto &t : g_textures) DropMonoSampler(t);
    if (g_mono_vertices.used)
        for (auto &b : g_buffers) DropMonoColors(b);
    InvalidateGxmTextureCache();
}

[[gnu::noinline]] static MonoSampler *BakeMonoSampler(TextureEntry &t)
{
    if (!t.static_rgba || !t.data || t.is_render_target || t.is_r8 || t.is_depth ||
        t.is_tiled || t.width <= 0 || t.height <= 0 || t.width > 4096 || t.height > 4096 ||
        t.stride_px < t.width || t.stride_px > 4096 || t.byte_stride != 4u * t.stride_px ||
        t.alloc_bytes != t.byte_stride * t.height)
        return nullptr;
    const size_t bytes = MonoPixelBytes(t);
    if (bytes > kMonoPixelLimit - g_mono_pixels.used) return nullptr;
    const auto type = sceGxmTextureGetType(&t.gxm_tex);
    if (t.is_swizzled ? (type != SCE_GXM_TEXTURE_SWIZZLED || t.width != t.stride_px)
                      : (type != SCE_GXM_TEXTURE_LINEAR && type != SCE_GXM_TEXTURE_LINEAR_STRIDED))
        return nullptr;

    auto *m = new(std::nothrow) MonoSampler{};
    if (!m) return nullptr;
    // Leave room for regular texture and mesh uploads in both heaps.
    constexpr size_t reserve = 2U << 20;
    if (g_cdram_heap.capacity - g_cdram_heap.used >= bytes + reserve)
    {
        m->data = g_cdram_heap.Alloc(bytes, 64);
        m->cdram = m->data != nullptr;
    }
    if (!m->data && g_lpddr_heap.capacity - g_lpddr_heap.used >= bytes + reserve)
        m->data = g_lpddr_heap.Alloc(bytes, 64);
    if (!m->data)
    {
        delete m;
        return nullptr;
    }
    // Little-endian [gray, alpha] samples as (R,R,R,G). Preserve Morton
    // order by mapping each source element to the same physical index.
    constexpr auto fmt = SCE_GXM_TEXTURE_FORMAT_U8U8_GRRR;
    int rc;
    if (t.is_swizzled)
        rc = sceGxmTextureInitSwizzled(&m->tex, m->data, fmt, t.width, t.height, 0);
    else if (type == SCE_GXM_TEXTURE_LINEAR)
        rc = sceGxmTextureInitLinear(&m->tex, m->data, fmt, t.width, t.height, 0);
    else
        rc = sceGxmTextureInitLinearStrided(&m->tex, m->data, fmt, t.width, t.height, t.byte_stride / 2);
    if (rc || sceGxmTextureSetUAddrMode(&m->tex, sceGxmTextureGetUAddrMode(&t.gxm_tex)) ||
        sceGxmTextureSetVAddrMode(&m->tex, sceGxmTextureGetVAddrMode(&t.gxm_tex)))
    {
        FreeUnusedGpuMem(m->data, m->cdram);
        delete m;
        return nullptr;
    }
    const auto *src = static_cast<const uint8_t *>(t.data);
    auto *dst = static_cast<uint16_t *>(m->data);
    for (int y = 0; y < t.height; ++y)
    {
        for (int x = 0; x < t.width; ++x)
        {
            // Read the uncached backing store once per texel.
            uint32_t rgba;
            memcpy(&rgba, src + 4 * x, sizeof(rgba));
            const unsigned sum = (rgba & 255) + ((rgba >> 8) & 255) + ((rgba >> 16) & 255);
            // For sums 0..765 this is exactly round(sum * 0.3333).
            dst[x] = (sum + 1u) / 3u | ((rgba >> 16) & 0xff00u);
        }
        src += t.byte_stride;
        dst += t.stride_px;
    }
    g_mono_pixels.used += bytes;
    return t.mono = m;
}

[[gnu::noinline]] static void *BakeMonoColors(unsigned id)
{
    BufferEntry &b = g_buffers[id];
    if (!b.used || !b.static_rgb || !g_buffer_data[id] || b.is_streaming || !b.size ||
        b.size % 12 || MonoVertexBytes(b) > kMonoVertexLimit - g_mono_vertices.used ||
        g_lpddr_heap.capacity - g_lpddr_heap.used < MonoVertexBytes(b) + (2U << 20))
        return nullptr;
    auto *dst = static_cast<float *>(g_lpddr_heap.Alloc(b.size, 16));
    if (!dst) return nullptr;
    const auto *src = static_cast<const float *>(g_buffer_data[id]);
    for (size_t i = 0; i < b.size / sizeof(float); i += 3)
    {
        const float gray = MonoValue(src + i);
        if (!SpotClip::Finite(gray))
        {
            FreeUnusedGpuMem(dst, false);
            return nullptr;
        }
        dst[i] = dst[i + 1] = dst[i + 2] = gray;
    }
    g_mono_vertices.used += MonoVertexBytes(b);
    return b.mono_rgb = dst;
}
#endif

// The engine currently supplies integer flags. Keep the eligibility test
// independent of their storage type so fractional transitions stay in Cg.
static bool PrepareMonoDraw(MonoDraw &draw, int shader, float texel, float light)
{
    if ((!texel && !light) || (texel && !(texel >= 0.999f && texel <= 1.f)) ||
        (light && !(light >= 0.999f && light <= 1.f)) || g_target != MIKUPAN_GPU_TARGET_SCENE)
        return false;
#ifdef MIKUPAN_USE_GXM_BACKEND
    MonoDraw next;
    if (texel)
    {
        const unsigned id = g_bound_tex[0];
        if (!id || id >= kMaxTextures || !g_textures[id].used || id == g_white_tex_id)
            return false;
        auto &t = g_textures[id];
        next.sampler = t.mono ? t.mono : BakeMonoSampler(t);
        if (!next.sampler) return false;
    }
    next.lights = light != 0;
    if (next.lights && shader == MESH_0x12_SHADER)
    {
        const unsigned id = g_bound_vao && g_bound_vao < kMaxVaos
                              ? StaticColorBuffer(g_vaos[g_bound_vao]) : 0;
        if (id && id < kMaxBuffers && !g_buffer_gray_color[id])
        {
            next.color_slot = StaticColorSlot(g_vaos[g_bound_vao]);
            next.colors = g_buffers[id].mono_rgb ? g_buffers[id].mono_rgb : BakeMonoColors(id);
        }
        if (!id || id >= kMaxBuffers || (!g_buffer_gray_color[id] && !next.colors))
        {
            draw.vertex_failed = true;
            return false;
        }
    }
    draw = next;
    return true;
#else
    return false;
#endif
}

static bool CanUseColorSpots(const PackedSpots &spots, int n)
{
    // Clamp the cone contribution to zero outside either light. This
    // replaces the branch only for a finite nonnegative cone scale. The
    // three-spot programs drop max(gain, 0) the same way, so the same
    // contract covers three lights.
    for (int j = 0; j < n; ++j)
    {
        if (!(spots.intens[j][0] >= 0.0f && spots.intens[j][0] <= 1.0f &&
              spots.intens[j][1] > 0.0f && spots.intens[j][1] <= 4096.0f &&
              spots.pow[j][0] > 0.0f && spots.pow[j][0] <= 65504.0f))
            return false;
        for (int k = 0; k < 3; ++k)
        {
            if (!(fabsf(spots.dir[j][k]) <= 1.0001f &&
                  fabsf(spots.pos[j][k]) <= 1.0e7f &&
                  fabsf(spots.diff[j][k]) <= 4096.0f &&
                  fabsf(spots.spec[j][k]) <= 4096.0f))
                return false;
        }
    }
    return true;
}


[[gnu::noinline]] static int PackActiveSpots(PackedSpots *out)
{
    const int n = g_lights.uSpotCount[0] > 3 ? 3 : (g_lights.uSpotCount[0] < 0 ? 0 : g_lights.uSpotCount[0]);
    if (out)
    {
        out->has_specular = false;
        out->all_gray = true;
    }
    int c = 0;
    for (int i = 0; i < n; ++i)
    {
        const float pwr = g_lights.uSpotPower[i][0];
        if (pwr <= 1e-4f)
            continue;
        const float rgb = g_lights.uSpotDiffuse[i][0] + g_lights.uSpotDiffuse[i][1] + g_lights.uSpotDiffuse[i][2] +
                          g_lights.uSpotSpecular[i][0] + g_lights.uSpotSpecular[i][1] + g_lights.uSpotSpecular[i][2];
        if (rgb <= 1e-4f)
            continue;
        if (out)
        {
            memcpy(out->pos[c], g_lights.uSpotPos[i], 16);
            float dx = g_lights.uSpotDir[i][0];
            float dy = g_lights.uSpotDir[i][1];
            float dz = g_lights.uSpotDir[i][2];
            const float len2 = dx * dx + dy * dy + dz * dz;
            if (len2 > 1e-12f)
            {
                const float inv_l = 1.0f / sqrtf(len2);
                dx *= inv_l;
                dy *= inv_l;
                dz *= inv_l;
            }
            out->dir[c][0] = dx;
            out->dir[c][1] = dy;
            out->dir[c][2] = dz;
            out->dir[c][3] = 0.0f;
            memcpy(out->diff[c], g_lights.uSpotDiffuse[i], 16);
            memcpy(out->spec[c], g_lights.uSpotSpecular[i], 16);
            out->all_gray = out->all_gray && RgbIsGray(out->diff[c]) && RgbIsGray(out->spec[c]);
            out->has_specular |= out->spec[c][0] != 0.0f || out->spec[c][1] != 0.0f || out->spec[c][2] != 0.0f;
            out->pow[c][0] = pwr;
            out->pow[c][1] = 0.0f;
            out->pow[c][2] = 0.0f;
            out->pow[c][3] = 0.0f;
            memcpy(out->intens[c], g_lights.uSpotIntens[i], 16);
            if (c < 2)
                out->cone[c] = SpotClip::Prepare(out->dir[c], out->intens[c], out->pow[c],
                                                 out->diff[c], out->spec[c]);
            else
                out->third_cone = SpotClip::Prepare(out->dir[c], out->intens[c], out->pow[c],
                                                    out->diff[c], out->spec[c]);
        }
        ++c;
    }
    if (out)
    {
        out->count = c;
        out->color_fast = c == 2 && CanUseColorSpots(*out, 2);
        out->color_fast3 = c == 3 && CanUseColorSpots(*out, 3);
    }
    return c;
}

/* PackActiveSpots depends on g_lights alone, so its result is kept until
 * g_lights changes instead of being rebuilt for every mesh draw. Only entries
 * 0 .. count-1 are ever read (UploadDrawUniforms uploads count * 4 floats, or
 * entry 0 for the SPOT1 programs, which need count == 1), so the cached
 * struct is never cleared between packs. */
static bool OutsideAllSpots(const PackedSpots &spots, unsigned *mask = nullptr)
{
    if (mask && spots.count==2) *mask=3;
    if (spots.count == 3)
    {
        if (!spots.third_cone.cos_a || !g_spot_bounds || g_target != MIKUPAN_GPU_TARGET_SCENE)
            return false;
    }
    else if (!g_spot_bounds || spots.count < 1 || spots.count > 2 ||
        g_target != MIKUPAN_GPU_TARGET_SCENE || !spots.cone[spots.count - 1].cos_a)
        return false;
    if (g_shader_override >= 0 || g_current_shader != MESH_0x12_SHADER || g_bound_vao >= kMaxVaos)
        return false;
    const auto &v = g_vaos[g_bound_vao];
    const unsigned int id = v.buffers[0];
    if (!v.used || !v.num_buffers || !id || id >= kMaxBuffers || !g_buffers[id].used)
        return false;
    const auto &b = g_spot_bounds[id];
    if (!b.stride || b.stride != StaticPositionStride(v.pipeline_type))
        return false;
    if (mask && spots.count==2)
    {
        *mask=SpotClip::Mask(b,g_uniforms.modelView,spots);
        return *mask==0;
    }
    return spots.count == 3
        ? SpotClip::Outside(b, g_uniforms.modelView, spots, &spots.third_cone)
        : SpotClip::Outside(b, g_uniforms.modelView, spots);
}

static const PackedSpots g_no_spots;
static PackedSpots g_cached_spots;
static uint32_t g_cached_spots_gen = 0;
static bool g_cached_spots_valid = false;

static const PackedSpots *ActiveSpots(void)
{
    if (g_lights.uSpotCount[0] <= 0)
        return &g_no_spots;
    if (!g_cached_spots_valid || g_cached_spots_gen != g_spots_gen)
    {
        PackActiveSpots(&g_cached_spots);
        g_cached_spots_gen = g_spots_gen;
        g_cached_spots_valid = true;
    }
    return &g_cached_spots;
}

static void Mat4MulColMajor(const float *a, const float *b, float *out)
{
    for (int col = 0; col < 4; ++col)
    {
        const float b0 = b[col * 4 + 0];
        const float b1 = b[col * 4 + 1];
        const float b2 = b[col * 4 + 2];
        const float b3 = b[col * 4 + 3];
        out[col * 4 + 0] = a[0] * b0 + a[4] * b1 + a[8] * b2 + a[12] * b3;
        out[col * 4 + 1] = a[1] * b0 + a[5] * b1 + a[9] * b2 + a[13] * b3;
        out[col * 4 + 2] = a[2] * b0 + a[6] * b1 + a[10] * b2 + a[14] * b3;
        out[col * 4 + 3] = a[3] * b0 + a[7] * b1 + a[11] * b2 + a[15] * b3;
    }
}

// Only static streams whose layout was verified at upload can prove a
// smaller footprint. The whole texture remains the fallback for all others.
static unsigned MeshUvSlot(const VaoEntry &v)
{
    if (!v.used) return 4;
    switch (v.pipeline_type)
    {
#ifdef MIKUPAN_VITA_PACKED_PRESETS
        case MIKUPAN_PACKED_PRESET_VAO: return 0;
#endif
        case POSITION3_NORMAL3_UV2_SOA: return 2;
        case POSITION3_NORMAL3_UV2:
        case POSITION4_NORMAL4_UV2: return 1;
        default: return 4;
    }
}

struct MeshRanges : Alpha::Indexed
{
    SpotClip::Cache<kMaxBuffers,512> spots;
    void invalidate(unsigned id) {
        Alpha::Indexed::invalidate(id);
        spots.invalidate(id);
    }
};
static MeshRanges &g_indexed_uv=*new MeshRanges{};

static unsigned IndexedSpotMask(const PackedSpots &spots)
{
    auto &cache=g_indexed_uv.spots;
    auto r=cache.draw;
    if (!r.count || !g_spot_bounds || g_current_shader!=MESH_0x12_SHADER ||
        g_target!=MIKUPAN_GPU_TARGET_SCENE || g_shader_override>=0 || !g_bound_vao ||
        g_bound_vao>=kMaxVaos || g_uniforms.uFlags2[0] || g_uniforms.uFlags3[0] ||
        (MikuPan_VitaFinderSkipMask & MIKUPAN_SKIP_SPOT_GROUPS)) return 3;
    const auto &v=g_vaos[g_bound_vao];
    const unsigned vb=v.buffers[0],ib=v.ibo;
    r.stride=StaticPositionStride(v.pipeline_type);
    if (!v.used || !v.num_buffers || !vb || !ib || vb>=kMaxBuffers || ib>=kMaxBuffers ||
        !r.stride || g_spot_bounds[vb].stride!=r.stride) return 3;
    for (unsigned id : {vb,ib}) {
        const auto &b=g_buffers[id];
        if (!b.used || b.is_streaming || b.is_cdram || !cache.immutable[id] ||
            !g_buffer_data[id] || !b.size) return 3;
    }
    const auto *groups=cache.lookup(g_bound_vao,vb,ib,g_buffer_data[vb],g_buffers[vb].size,
                                   g_buffer_data[ib],g_buffers[ib].size,r);
#ifdef MIKUPAN_VITA_LOT4_DIAG
    if (groups) g_pipeline.detail.cause=3;
#endif
    return groups ? groups->refine(3,g_uniforms.modelView,spots,spots.has_specular) : 3;
}

static bool LocalOpaque(const TextureEntry &tex, Alpha::Decision *diag)
{
    auto *reason=diag ? &diag->blend : nullptr;
    if (g_state.blend_mode_low!=MIKUPAN_GPU_BLEND_NORMAL || !(g_state.fixed_alpha<0) ||
        g_shader_override>=0 || g_target!=MIKUPAN_GPU_TARGET_SCENE)
    {
        if (reason) *reason=Alpha::Mode;
        return false;
    }
    if (g_lights.uMaterialAlpha[0]!=1.f)
    {
        if (reason) *reason=Alpha::Material;
        return false;
    }
    uint64_t mask=Alpha::all;
    bool missing=true;
    if (diag && tex.alpha.non_opaque_mask==Alpha::all) diag->note(Alpha::GridAll);
    if (tex.alpha.non_opaque_mask!=Alpha::all && tex.alpha.non_opaque_mask &&
        g_bound_vao && g_bound_vao<kMaxVaos)
    {
        const auto &v=g_vaos[g_bound_vao];
        const auto slot=MeshUvSlot(v);
        if (slot<4 && slot<v.num_buffers)
        {
            const unsigned id=v.buffers[slot];
            if (id && id<kMaxBuffers && g_buffers[id].used &&
                g_buffers[id].uv_stride==(slot==0?32u:8u))
            {
                const auto &bounds=g_buffers[id].uv;
                missing=false;
                if (!bounds.valid()) {
                    if (diag) diag->note(Alpha::Invalid);
                } else {
                    if (tex.repeat && bounds.tiled()) {
                        if (diag) diag->note(Alpha::Repeat);
                        mask=g_indexed_uv.lookup(id,v.ibo,tex.width,tex.height);
                    }
                    if (mask==Alpha::all) mask=bounds.mask(tex.width,tex.height,tex.repeat);
                }
            }
        }
    }
    if (!(mask & tex.alpha.non_opaque_mask)) return true;
    if (diag) {
        if (missing && tex.alpha.non_opaque_mask!=Alpha::all) diag->note(Alpha::Missing);
        if (mask & tex.alpha.cutout_mask) diag->note(Alpha::OverlapCut);
        if (mask & tex.alpha.non_opaque_mask & ~tex.alpha.cutout_mask) diag->note(Alpha::OverlapSemi);
        *reason=(mask & tex.alpha.cutout_mask)?Alpha::Cut:Alpha::Semi;
    }
    return false;
}

/* Keep the existing near-opaque blend policy. The texture flags classify
 * source texels. With linear sampling even a binary mask can interpolate
 * alpha above the cutout discard threshold (0.004) and below one. Disabling
 * blending then makes those edge samples opaque. Keep semi-alpha textures,
 * GS FIX and nonstandard blend modes out of this approximation. */
static bool MeshBlendIsNoop(bool cutout_discards, bool local_opaque = false)
{
    if (local_opaque) return true;
    if (!g_state.blend_enabled)
        return true;
    if (g_state.blend_mode_low != MIKUPAN_GPU_BLEND_NORMAL || g_state.fixed_alpha >= 0.0f)
        return false;
    if (g_lights.uMaterialAlpha[0] < 0.98f)
        return false;
    const unsigned int t0 = g_bound_tex[0];
    if (t0 == 0 || t0 >= kMaxTextures || !g_textures[t0].used)
        return false;
    const TextureEntry &t = g_textures[t0];
    return !t.has_semi_alpha && (cutout_discards || !t.has_cutout);
}

static inline bool IsSingleDiffuse(GxmFsId fs)
{
    return fs==FS_MESH_OPAQUE_SPOT1DU || fs==FS_MESH_CUTOUT_SPOT1DU;
}

static inline bool IsFastColorSpot(GxmFsId fs)
{
    return IsSingleDiffuse(fs) || (unsigned int)(fs - FS_MESH_OPAQUE_SPOT2DU) <=
           (unsigned int)(FS_MESH_CUTOUT_SPOT2SU - FS_MESH_OPAQUE_SPOT2DU);
}

static inline bool IsSpotPair(GxmFsId fs)
{
    return (unsigned int)(fs - FS_MESH_OPAQUE_SPOT2) <=
           (unsigned int)(FS_MESH_CUTOUT_SPOT2 - FS_MESH_OPAQUE_SPOT2) ||
           IsFastColorSpot(fs);
}

/* The same colour-spot contract as IsFastColorSpot, with three lights. */
static inline bool IsSpotTriple(GxmFsId fs)
{
    return (unsigned int)(fs - FS_MESH_OPAQUE_SPOT3DU) <=
           (unsigned int)(FS_MESH_CUTOUT_SPOT3SU - FS_MESH_OPAQUE_SPOT3DU);
}

static inline bool IsOpaqueMeshFastFragmentProgram(GxmFsId fs)
{
    return GxmEnumMaskTest(kOpaqueMeshFastFsMask, (unsigned int)fs);
}

static inline bool IsCutoutMeshFragmentProgram(GxmFsId fs)
{
    return GxmEnumMaskTest(kCutoutMeshFsMask, (unsigned int)fs);
}

static inline bool IsMeshFragmentProgram(GxmFsId fs)
{
    return GxmEnumMaskTest(kMeshFsMask, (unsigned int)fs);
}

static void SelectPrograms(GxmVsId *out_vs, GxmFsId *out_fs, const PackedSpots **out_spots,
                           MonoDraw *mono = nullptr, bool *certified = nullptr,
                           Alpha::Decision *diag = nullptr)
{
    if (certified) *certified=false;
    if (diag) *diag={};
#ifdef MIKUPAN_VITA_LOT4_DIAG
    g_pipeline.detail.old=4;
    g_pipeline.detail.cause=0;
#endif
    if (mono) *mono = {};
    *out_spots = &g_no_spots;
    const int sh = (g_shader_override >= 0 && g_shader_override < MAX_SHADER_PROGRAMS)
                       ? g_shader_override
                       : g_current_shader;
    switch (sh)
    {
        case MESH_0x2_SHADER:
            *out_vs = VS_MESH_0x2;
            break;
        case MESH_0x2_SKINNED_SHADER:
            *out_vs = VS_MESH_0x2_SKIN;
            break;
        case MESH_0xA_SHADER:
            *out_vs = VS_MESH_0xA;
            break;
        case MESH_0xA_SKINNED_SHADER:
            *out_vs = VS_MESH_0xA_SKIN;
            break;
        case MESH_0x12_SHADER:
            *out_vs = VS_MESH_0x12;
            break;
        case SPRITE_SHADER:
        case SPRITE_ALPHA_AS_RGB_SHADER:
        case FINDER_DITHER_BOOST_SHADER:
        case POSTPROCESS_SHADER:
        case HEAT_HAZE_SHADER:
        case FINDER_VIEWPORT_BLUR_SHADER:
        case FINDER_BLUR_COMPOSITE_SHADER:
        case MOVIE_YUV_SHADER:
            *out_vs = VS_SPRITE;
            break;
        case UNTEXTURED_COLOURED_SPRITE_SHADER:
            *out_vs = VS_UNTEX;
            break;
        case BOUNDING_BOX_SHADER:
        case CAMERA_DEBUG_SHADER:
            *out_vs = VS_BBOX;
            break;
        case SHADOW_SILHOUETTE_SHADER:
        case SHADOW_BLOB_SHADER:
            *out_vs = VS_SHADOW_SIL;
            break;
        case SHADOW_RECEIVER_SHADER:
            *out_vs = VS_SHADOW_RECV;
            break;
        default:
            *out_vs = VS_MESH_0x12;
            break;
    }

    switch (sh)
    {
        case MESH_0x2_SHADER:
        case MESH_0xA_SHADER:
        case MESH_0x12_SHADER:
        case MESH_0x2_SKINNED_SHADER:
        case MESH_0xA_SKINNED_SHADER:
            if (g_uniforms.uFlags1[0] == 2)
                *out_fs = FS_MESH_MIRROR;
            else if (g_uniforms.uFlags1[1] == 2)
                *out_fs = FS_MESH_SHADOW_CASTER;
            else
            {
                *out_spots = ActiveSpots();
                const int n_spots = (*out_spots)->count;
                const unsigned int t0 = g_bound_tex[0];
                const bool tex_valid = (t0 > 0 && t0 < kMaxTextures && g_textures[t0].used);
                const bool tex_cutout = tex_valid ? g_textures[t0].has_cutout : false;
                if (diag && g_state.blend_enabled && !tex_valid) diag->blend=Alpha::NoTexture;
                const bool local=tex_valid && (tex_cutout || g_textures[t0].has_semi_alpha) &&
                    LocalOpaque(g_textures[t0],g_state.blend_enabled ? diag : nullptr);
                if (certified) *certified=local;
                const bool needs_cutout = tex_cutout && !local && (g_state.depth_write || !g_state.blend_enabled);
                /* Black-and-white Prologue meshes no longer reject the fast/spot1
                 * shaders: those carry the B&W desaturation via the packed uBwAlpha
                 * uniform (uFlags2[0] / uFlags3[0] / uMaterialAlpha[0]), matching
                 * the math in mesh_opaque_f / mesh_cutout_f. */
                const bool no_special = (g_uniforms.uFlags0[1] == 0) &&
                                        (g_uniforms.uFlags0[2] == 0) &&
                                        (g_uniforms.uFlags1[0] == 0) &&
                                        (g_uniforms.uFlags1[1] == 0) &&
                                        (g_state.fixed_alpha < 0.0f);
                // DU/SU omit both grayscale conversions. Commit substitutions
                // together, only when every required input is available.
                const auto bw_fast_ok = [out_spots, mono, sh]() {
                    if (!g_uniforms.uFlags3[0] && (!g_uniforms.uFlags2[0] ||
                        (g_uniforms.uFlags2[0] == 1 && MeshLightIsGrayscale(**out_spots))))
                        return true;
                    return mono && PrepareMonoDraw(*mono, sh, g_uniforms.uFlags3[0], g_uniforms.uFlags2[0]);
                };
                unsigned mask=3;
                const bool outside=no_special && n_spots &&
                    OutsideAllSpots(**out_spots,n_spots==2 ? &mask : nullptr);
                if (diag && n_spots==2) diag->spot_mask=mask;
#ifdef MIKUPAN_VITA_LOT4_DIAG
                if (diag && n_spots==2) {
                    g_pipeline.detail.old=mask;
                    g_pipeline.detail.cause=(*out_spots)->has_specular ? 1 : 0;
                }
#endif
                if (outside)
                    *out_fs = needs_cutout ? FS_MESH_CUTOUT_FAST : FS_MESH_OPAQUE_FAST;
                else if (no_special && n_spots == 2 && g_spot2_ready &&
                    !MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_SPOT2))
                {
                    if (g_color_spots_ready && (*out_spots)->color_fast && bw_fast_ok())
                    {
                        if (mask==3 && !(*out_spots)->has_specular && g_spot1du_ready && mono) {
#ifdef MIKUPAN_VITA_LOT4_DIAG
                            g_pipeline.detail.cause=2;
#endif
                            mask=IndexedSpotMask(**out_spots);
                            if (diag) diag->spot_mask=mask;
                        }
                        if (!mask)
                            *out_fs=needs_cutout ? FS_MESH_CUTOUT_FAST : FS_MESH_OPAQUE_FAST;
                        else if ((*out_spots)->has_specular)
                            *out_fs = needs_cutout ? FS_MESH_CUTOUT_SPOT2SU : FS_MESH_OPAQUE_SPOT2SU;
                        else if (mono && g_spot1du_ready && (mask==1 || mask==2))
                        {
                            mono->diffuse_slot=mask-1;
                            *out_fs=needs_cutout ? FS_MESH_CUTOUT_SPOT1DU : FS_MESH_OPAQUE_SPOT1DU;
                        }
                        else
                            *out_fs = needs_cutout ? FS_MESH_CUTOUT_SPOT2DU : FS_MESH_OPAQUE_SPOT2DU;
                    }
                    else
                        *out_fs = needs_cutout ? FS_MESH_CUTOUT_SPOT2 : FS_MESH_OPAQUE_SPOT2;
                }
                else if (no_special && n_spots == 3 && g_spot3_ready && g_color_spots3_ready &&
                         !MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_SPOT2) &&
                         (*out_spots)->color_fast3 && bw_fast_ok())
                {
                    /* Three lights that all pass CanUseColorSpots: the count
                     * branch, the max(gain, 0) clamp and the two grayscale
                     * lerps are all dead, and when nothing specular is packed
                     * the strength^8 chain goes too. */
                    if ((*out_spots)->has_specular)
                        *out_fs = needs_cutout ? FS_MESH_CUTOUT_SPOT3SU : FS_MESH_OPAQUE_SPOT3SU;
                    else
                        *out_fs = needs_cutout ? FS_MESH_CUTOUT_SPOT3DU : FS_MESH_OPAQUE_SPOT3DU;
                }
                else if (needs_cutout)
                {
                    if (no_special && n_spots == 0)
                        *out_fs = FS_MESH_CUTOUT_FAST;
                    else if (no_special && n_spots == 1)
                        *out_fs = FS_MESH_CUTOUT_SPOT1;
                    else if (no_special && n_spots > 1)
                        *out_fs = FS_MESH_CUTOUT_SPOT;
                    else
                        *out_fs = FS_MESH_CUTOUT;
                }
                else
                {
                    if (no_special && n_spots == 0)
                        *out_fs = FS_MESH_OPAQUE_FAST;
                    else if (no_special && n_spots == 1)
                        *out_fs = FS_MESH_OPAQUE_SPOT1;
                    else if (no_special && n_spots > 1)
                        /* mesh_opaque_spot_f outputs tex.a * materialAlpha
                         * like mesh_opaque_f, so it is valid with or without
                         * blending. Flashlight scenes with 2-3 spots used to
                         * fall back to the generic shader whenever the GS
                         * blend stayed on. */
                        *out_fs = FS_MESH_OPAQUE_SPOT;
                    else
                        *out_fs = FS_MESH_OPAQUE;
                }
                if (mono && (g_uniforms.uFlags3[0] || g_uniforms.uFlags2[0]) &&
                    (*out_fs == FS_MESH_OPAQUE_FAST || *out_fs == FS_MESH_CUTOUT_FAST ||
                     *out_fs == FS_MESH_OPAQUE_SPOT1 || *out_fs == FS_MESH_CUTOUT_SPOT1))
                    PrepareMonoDraw(*mono, sh, g_uniforms.uFlags3[0], g_uniforms.uFlags2[0]);
            }
            break;
        case HEAT_HAZE_SHADER:
            *out_fs = FS_HEAT_HAZE;
            break;
        case FINDER_VIEWPORT_BLUR_SHADER:
            *out_fs = FS_FINDER_BLUR;
            break;
        case FINDER_BLUR_COMPOSITE_SHADER:
            *out_fs = FS_FINDER_BLUR_COMPOSITE;
            break;
        case SPRITE_SHADER:
            *out_fs = FS_SPRITE;
            if (g_state.fixed_alpha < 0.0f && g_uniforms.uPadFlags[2] == 0 &&
                g_uniforms.uParams1[1] <= 0.001f)
            {
                if (!g_state.depth_write && g_state.blend_enabled)
                    *out_fs = FS_SPRITE_FAST;
                else if (g_sprite_cutout_ready && g_shader_override < 0 &&
                         !MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_SPRITE_CUTOUT))
                    *out_fs = FS_SPRITE_CUTOUT;
            }
            break;
        case SPRITE_ALPHA_AS_RGB_SHADER:
            *out_fs = FS_SPRITE_ALPHA;
            break;
        case MOVIE_YUV_SHADER:
            *out_fs = FS_MOVIE_YUV;
            break;
        case FINDER_DITHER_BOOST_SHADER:
            *out_fs = g_finder_dither_boost_ready
                          ? FS_FINDER_DITHER_BOOST : FS_SPRITE_ALPHA;
            break;
        case UNTEXTURED_COLOURED_SPRITE_SHADER:
        case BOUNDING_BOX_SHADER:
        case CAMERA_DEBUG_SHADER:
            *out_fs = FS_UNTEX;
            break;
        case POSTPROCESS_SHADER:
            *out_fs = FS_POSTPROCESS;
#ifdef MIKUPAN_VITA_NATIVE_SCENE
            if (g_target == MIKUPAN_GPU_TARGET_WINDOW &&
                g_scene_color_id && g_bound_tex[0] == g_scene_color_id)
            {
                static bool logged_present = false;
                if (!logged_present)
                {
                    MikuPan_DiagLog("GXM: first present %dx%d in %d,%d %dx%d on %dx%d",
                                    g_scene_w, g_scene_h, g_viewport[0], g_viewport[1],
                                    g_viewport[2], g_viewport[3], g_target_w, g_target_h);
                    logged_present = true;
                }
            }
#endif
            if (g_uniforms.uPadFlags[0] == 0 &&
                g_uniforms.uFlags2[0] == 0 &&
                g_uniforms.uFlags2[1] == 0 &&
                fabsf(g_uniforms.uParams0[3] - 1.0f) <= 0.005f &&
                fabsf(g_uniforms.uParams1[2] - 1.0f) <= 0.005f)
            {
                if (g_uniforms.uScreenNegative[3] <= 0.001f &&
                    fabsf(g_uniforms.uParams0[2] - 1.0f) <= 0.005f)
                    *out_fs = FS_POSTPROCESS_FAST;
                // The general shader always multiplies by brightness.
                // Only omit that step for an exact multiplier of one.
                else if (g_negative_ready && g_uniforms.uScreenNegative[3] > 0.001f &&
                         g_uniforms.uParams0[2] == 1.0f)
                    *out_fs = FS_POSTPROCESS_NEGATIVE;
            }
            if (*out_fs == FS_POSTPROCESS &&
                g_grade_ready &&
                g_uniforms.uPadFlags[0] == 0 &&
                g_uniforms.uFlags2[0] == 0 &&
                g_uniforms.uFlags2[1] == 0 &&
                g_uniforms.uScreenNegative[3] <= 0.001f)
            {
                /* Brightness, contrast and/or gamma only: every feature the
                 * general program branches on is provably off, so this pass
                 * replaces ~50 ALU ops and two sampler bindings per pixel
                 * with one multiply-add and a pow(). The CPU folds the two
                 * "skip this step at 1.0" tests into uGrade; see
                 * UploadOtherFragmentUniforms. */
                *out_fs = FS_POSTPROCESS_GRADE;
            }
            break;
        case SHADOW_SILHOUETTE_SHADER:
        case SHADOW_BLOB_SHADER:
            *out_fs = FS_SHADOW_SIL;
            break;
        case SHADOW_RECEIVER_SHADER:
            *out_fs = FS_SHADOW_RECV;
            break;
        default:
            *out_fs = FS_MESH_CUTOUT;
            break;
    }
}

[[gnu::noinline]] static void ApplyRasterState()
{
    /* Cull mode (empirically verified on Vita hardware): SCE_GXM_CULL_CW culls back faces. */
    SceGxmCullMode cm = SCE_GXM_CULL_NONE;
    if (g_state.cull_mode == 1)
        cm = SCE_GXM_CULL_CW;
    else if (g_state.cull_mode == 2)
        cm = SCE_GXM_CULL_CCW;
    if (g_dc.cull != (int)cm)
    {
        sceGxmSetCullMode(g_ctx, cm);
        g_dc.cull = (int)cm;
    }
    if (g_dc.two_sided != (int)SCE_GXM_TWO_SIDED_DISABLED)
    {
        sceGxmSetTwoSidedEnable(g_ctx, SCE_GXM_TWO_SIDED_DISABLED);
        g_dc.two_sided = (int)SCE_GXM_TWO_SIDED_DISABLED;
    }
    const SceGxmPolygonMode poly = g_state.fill_line
                                       ? SCE_GXM_POLYGON_MODE_TRIANGLE_LINE
                                       : SCE_GXM_POLYGON_MODE_TRIANGLE_FILL;
    if (g_dc.poly != (int)poly)
    {
        sceGxmSetFrontPolygonMode(g_ctx, poly);
        g_dc.poly = (int)poly;
    }
    const SceGxmDepthFunc dfunc = (g_state.depth_test && g_target_has_depth)
                                      ? DepthFuncFromGL(g_state.depth_func)
                                      : SCE_GXM_DEPTH_FUNC_ALWAYS;
    if (g_dc.depth_func != (int)dfunc)
    {
        sceGxmSetFrontDepthFunc(g_ctx, dfunc);
        g_dc.depth_func = (int)dfunc;
    }
    /* GL and the SDL_GPU backend never write depth while the depth test is
     * disabled; GXM would (func ALWAYS + write), so gate the write the same
     * way or a 2D draw with a stale depth_write flag stamps its z into the
     * scene depth buffer. */
    const SceGxmDepthWriteMode dwrite = (g_state.depth_test && g_state.depth_write && g_target_has_depth)
                                            ? SCE_GXM_DEPTH_WRITE_ENABLED
                                            : SCE_GXM_DEPTH_WRITE_DISABLED;
    if (g_dc.depth_write != (int)dwrite)
    {
        sceGxmSetFrontDepthWriteEnable(g_ctx, dwrite);
        g_dc.depth_write = (int)dwrite;
    }
    const int dbias = g_state.depth_bias ? 1 : 0;
    if (g_dc.depth_bias != dbias)
    {
        if (dbias)
            sceGxmSetFrontDepthBias(g_ctx, -1, -1);
        else
            sceGxmSetFrontDepthBias(g_ctx, 0, 0);
        g_dc.depth_bias = dbias;
    }
    g_dc.raster_has_depth = (int)g_target_has_depth;
}

// Project additive RGB terms only when writing a changed uniform image.
// Keep alpha, directions, powers, g_lights and packed spot data untouched.
static void PutMeshRgb(UniformImage &image, const GxmUniformParam &param,
                       unsigned count, const float *source)
{
    if (!param.p) return;
    if (!image.mono_lights)
        return UniPut(image, param, count, source);
    float gray[12];
    for (unsigned i = 0; i < count; i += 4)
    {
        gray[i] = gray[i + 1] = gray[i + 2] = MonoValue(source + i);
        gray[i + 3] = source[i + 3];
    }
    UniPut(image, param, count, gray);
}

/* Mesh uniform preparation. Keep the larger material updates and
 * unrelated passes out of the repeated-draw path on Cortex-A9. */
[[gnu::noinline]] static void UploadMeshLights(UniformImage &vimg, const VsParams &vp,
                                              bool shadow_recv, bool lights_same)
{
    const int n_par = g_lights.uParCount[0] > 3 ? 3 : (g_lights.uParCount[0] < 0 ? 0 : g_lights.uParCount[0]);
    const int n_pt = g_lights.uPointCount[0] > 3 ? 3 : (g_lights.uPointCount[0] < 0 ? 0 : g_lights.uPointCount[0]);
    float counts[4] = {(float)n_par, (float)n_pt, shadow_recv ? 1.0f : 0.0f, 0.0f};
    UniPut(vimg, vp.uLightCounts, 4, counts);
    if (!lights_same)
        PutMeshRgb(vimg, vp.uAmbient, 4, g_lights.uAmbient);
    if (n_par > 0 && !lights_same)
    {
        const unsigned int nc = (unsigned int)(n_par * 4);
        UniPut(vimg, vp.uParDir, nc, &g_lights.uParDir[0][0]);
        PutMeshRgb(vimg, vp.uParDiffuse, nc, &g_lights.uParDiffuse[0][0]);
        PutMeshRgb(vimg, vp.uParSpecular, nc, &g_lights.uParSpecular[0][0]);
        UniPut(vimg, vp.uParHalfway, nc, &g_lights.uParHalfway[0][0]);
    }
    if (n_pt > 0 && !lights_same)
    {
        const unsigned int nc = (unsigned int)(n_pt * 4);
        UniPut(vimg, vp.uPointPos, nc, &g_lights.uPointPos[0][0]);
        PutMeshRgb(vimg, vp.uPointDiffuse, nc, &g_lights.uPointDiffuse[0][0]);
        PutMeshRgb(vimg, vp.uPointSpecular, nc, &g_lights.uPointSpecular[0][0]);
        UniPut(vimg, vp.uPointPower, nc, &g_lights.uPointPower[0][0]);
    }
}

[[gnu::noinline]] static void UploadOneOrTwoSpots(UniformImage &fimg, const FsParams &fp,
                                                  const PackedSpots &spots, bool spot1)
{
    if (spot1)
    {
        UniPut(fimg, fp.uSpot0Pos, 4, spots.pos[0]);
        UniPut(fimg, fp.uSpot0Dir, 4, spots.dir[0]);
        PutMeshRgb(fimg, fp.uSpot0Diff, 4, spots.diff[0]);
        PutMeshRgb(fimg, fp.uSpot0Spec, 4, spots.spec[0]);
        UniPut(fimg, fp.uSpot0Pow, 4, spots.pow[0]);
        UniPut(fimg, fp.uSpot0Int, 4, spots.intens[0]);
    }
    else
    {
        const float params[8] = {
            spots.intens[0][0], spots.intens[0][1], spots.pow[0][0], 0.0f,
            spots.intens[1][0], spots.intens[1][1], spots.pow[1][0], 0.0f
        };
        UniPut(fimg, fp.uSpotPos, 8, &spots.pos[0][0]);
        UniPut(fimg, fp.uSpotDir, 8, &spots.dir[0][0]);
        PutMeshRgb(fimg, fp.uSpotDiff, 8, &spots.diff[0][0]);
        PutMeshRgb(fimg, fp.uSpotSpec, 8, &spots.spec[0][0]);
        UniPut(fimg, fp.uSpotInt, 8, params);
    }
}

/* Three spots share the two-spot packing: uSpotInt[i].xyz is
 * (cut, gain, power) with the gain already clamped and the power already in
 * range, so the fragment programs need no uSpotPow array and no max(). The su
 * variants also read uSpotSpec; the du ones do not declare it, and UniPut
 * skips the parameter when the program has no such uniform. */
[[gnu::noinline]] static void UploadThreeSpots(UniformImage &fimg, const FsParams &fp,
                                               const PackedSpots &spots)
{
    const float params[12] = {
        spots.intens[0][0], spots.intens[0][1], spots.pow[0][0], 0.0f,
        spots.intens[1][0], spots.intens[1][1], spots.pow[1][0], 0.0f,
        spots.intens[2][0], spots.intens[2][1], spots.pow[2][0], 0.0f
    };
    UniPut(fimg, fp.uSpotPos, 12, &spots.pos[0][0]);
    UniPut(fimg, fp.uSpotDir, 12, &spots.dir[0][0]);
    PutMeshRgb(fimg, fp.uSpotDiff, 12, &spots.diff[0][0]);
    PutMeshRgb(fimg, fp.uSpotSpec, 12, &spots.spec[0][0]);
    UniPut(fimg, fp.uSpotInt, 12, params);
}

[[gnu::noinline]] static void UploadOtherFragmentUniforms(
    UniformImage &fimg, const FsParams &fp, GxmFsId fs, const PackedSpots &spots,
    bool spots_same, const float *solid_color)
{
    float fa[4] = {g_state.fixed_alpha, 0.0f, 0.0f, 0.0f};
    /* The packed spot data is a pure function of the spots pointer and,
     * for the cached pack, its generation: while both match the last
     * full put, every spot UniPut would compare equal. */
    const bool generic_spot = fs == FS_MESH_OPAQUE_SPOT || fs == FS_MESH_CUTOUT_SPOT;
    if (generic_spot || fs == FS_MESH_OPAQUE || fs == FS_MESH_CUTOUT)
    {
        if (!fimg.gens_valid || fimg.fog_gen != g_fog_gen)
        {
            UniPut(fimg, fp.uFog, 4, g_uniforms.uFog);
            UniPut(fimg, fp.uFogColor, 4, g_uniforms.uFogColor);
            fimg.fog_gen = g_fog_gen;
        }
        if (!generic_spot)
        {
            float f0[4] = {(float)g_uniforms.uFlags0[0], (float)g_uniforms.uFlags0[1], (float)g_uniforms.uFlags0[2], (float)g_uniforms.uFlags0[3]};
            float f1[4] = {(float)g_uniforms.uFlags1[0], (float)g_uniforms.uFlags1[1], (float)g_uniforms.uFlags1[2], (float)g_uniforms.uFlags1[3]};
            UniPut(fimg, fp.uParams0, 4, g_uniforms.uParams0);
            UniPut(fimg, fp.uFlags0, 4, f0);
            UniPut(fimg, fp.uFlags1, 4, f1);
            UniPut(fimg, fp.uFixedAlpha, 4, fa);
        }
        // Other lanes of uFlags2 can change independently of g_surface_gen.
        float f2[4] = {(float)g_uniforms.uFlags2[0], (float)g_uniforms.uFlags2[1], (float)g_uniforms.uFlags2[2], (float)g_uniforms.uFlags2[3]};
        float f3[4] = {(float)g_uniforms.uFlags3[0], (float)g_uniforms.uFlags3[1], (float)g_uniforms.uFlags3[2], (float)g_uniforms.uFlags3[3]};
        if (!fimg.gens_valid || fimg.surface_gen != g_surface_gen)
        {
            UniPut(fimg, fp.uMaterialAlpha, 4, g_lights.uMaterialAlpha);
            fimg.surface_gen = g_surface_gen;
        }
        UniPut(fimg, fp.uFlags2, 4, f2);
        UniPut(fimg, fp.uFlags3, 4, f3);

        if (spots_same)
            return;
        float scnt[4] = {(float)spots.count, 0.0f, 0.0f, 0.0f};
        UniPut(fimg, fp.uSpotCount, 4, scnt);
        if (spots.count > 0)
        {
            const unsigned int nc = (unsigned int)(spots.count * 4);
            UniPut(fimg, fp.uSpotPos, nc, &spots.pos[0][0]);
            UniPut(fimg, fp.uSpotDir, nc, &spots.dir[0][0]);
            UniPut(fimg, fp.uSpotDiff, nc, &spots.diff[0][0]);
            UniPut(fimg, fp.uSpotSpec, nc, &spots.spec[0][0]);
            UniPut(fimg, fp.uSpotPow, nc, &spots.pow[0][0]);
            UniPut(fimg, fp.uSpotInt, nc, &spots.intens[0][0]);
        }
    }
    else if (fs == FS_MESH_SHADOW_CASTER)
    {
        UniPut(fimg, fp.uMaterialAlpha, 4, g_lights.uMaterialAlpha);
    }
    else if (fs == FS_MESH_MIRROR)
    {
        const float phys_rs[4] = {(float)g_target_w, (float)g_target_h, 0.0f, 0.0f};
        UniPut(fimg, fp.uMaterialAlpha, 4, g_lights.uMaterialAlpha);
        UniPut(fimg, fp.uRenderSize, 4, phys_rs);
    }
    else if (fs == FS_HEAT_HAZE || fs == FS_HEAT_GHOST || IsHeatVariant(fs))
    {
        const float phys_rs[4] = {(float)g_target_w, (float)g_target_h, 0.0f, 0.0f};
        float f2[4] = {(float)g_uniforms.uFlags2[0], (float)g_uniforms.uFlags2[1], (float)g_uniforms.uFlags2[2], (float)g_uniforms.uFlags2[3]};
        UniPut(fimg, fp.uRenderSize, 4, phys_rs);
        UniPut(fimg, fp.uFramebufferUvOffset, 4, g_uniforms.uFramebufferUvOffset);
        UniPut(fimg, fp.uFramebufferUvScale, 4, g_uniforms.uFramebufferUvScale);
        UniPut(fimg, fp.uFramebufferContentUvMax, 4, g_uniforms.uFramebufferContentUvMax);
        UniPut(fimg, fp.uFlags2, 4, f2);
    }
    else if (fs == FS_FINDER_BLUR || fs == FS_FINDER_BLUR_COMPOSITE)
    {
        const float phys_rs[4] = {(float)g_target_w, (float)g_target_h, 0.0f, 0.0f};
        UniPut(fimg, fp.uRenderSize, 4, phys_rs);
    }
    else if (fs == FS_MOVIE_YUV)
    {
        UniPut(fimg, fp.uMovieYuv, 4, g_movie_yuv);
        UniPut(fimg, fp.uMovieYuvCoef, 4, g_movie_yuv_coef);
    }
    else if (fs == FS_SPRITE)
    {
        float pf[4] = {(float)g_uniforms.uPadFlags[0], (float)g_uniforms.uPadFlags[1], (float)g_uniforms.uPadFlags[2], (float)g_uniforms.uPadFlags[3]};
        UniPut(fimg, fp.uTextureSize, 4, g_uniforms.uTextureSize);
        UniPut(fimg, fp.uParams1, 4, g_uniforms.uParams1);
        UniPut(fimg, fp.uPadFlags, 4, pf);
        UniPut(fimg, fp.uFixedAlpha, 4, fa);
    }
    else if (fs == FS_CLEAR)
    {
        UniPut(fimg, fp.uClearColor, 4, solid_color);
    }
    else if (fs == FS_UNTEX)
    {
        UniPut(fimg, fp.uFixedAlpha, 4, fa);
    }
    else if (fs == FS_SHADOW_RECV)
    {
        UniPut(fimg, fp.uParams0, 4, g_uniforms.uParams0);
    }
    else if (fs == FS_POSTPROCESS_NEGATIVE)
    {
        UniPut(fimg, fp.uScreenNegative, 4, g_uniforms.uScreenNegative);
    }
    else if (fs == FS_POSTPROCESS_BAND)
    {
        UniPut(fimg, fp.uPhotoNegativeContentRect, 4, g_uniforms.uPhotoNegativeContentRect);
    }
    else if (fs == FS_POSTPROCESS)
    {
        float f2[4] = {(float)g_uniforms.uFlags2[0], (float)g_uniforms.uFlags2[1], (float)g_uniforms.uFlags2[2], (float)g_uniforms.uFlags2[3]};
        float pf[4] = {(float)g_uniforms.uPadFlags[0], (float)g_uniforms.uPadFlags[1], (float)g_uniforms.uPadFlags[2], (float)g_uniforms.uPadFlags[3]};
        UniPut(fimg, fp.uTextureSize, 4, g_uniforms.uTextureSize);
        UniPut(fimg, fp.uPhotoNegativeContentRect, 4, g_uniforms.uPhotoNegativeContentRect);
        UniPut(fimg, fp.uPhotoNegativeRect, 4, g_uniforms.uPhotoNegativeRect);
        UniPut(fimg, fp.uParams0, 4, g_uniforms.uParams0);
        UniPut(fimg, fp.uParams1, 4, g_uniforms.uParams1);
        UniPut(fimg, fp.uPs2Feedback, 4, g_uniforms.uPs2Feedback);
        UniPut(fimg, fp.uScreenNegative, 4, g_uniforms.uScreenNegative);
        UniPut(fimg, fp.uFlags2, 4, f2);
        UniPut(fimg, fp.uPadFlags, 4, pf);
        static int s_logged_pp = 0;
        if (s_logged_pp < 2 && (g_frame_index == 600 || g_frame_index == 2200))
        {
            ++s_logged_pp;
            MikuPan_DiagLog("pp frame=%u br=%.2f gam=%.2f con=%.2f fb_en=%d fb=(%.2f,%.2f,%.2f,%.2f)",
                            (unsigned)g_frame_index,
                            g_uniforms.uParams0[2], g_uniforms.uParams0[3], g_uniforms.uParams1[2],
                            g_uniforms.uPadFlags[0],
                            g_uniforms.uPs2Feedback[0], g_uniforms.uPs2Feedback[1],
                            g_uniforms.uPs2Feedback[2], g_uniforms.uPs2Feedback[3]);
        }
    }
    else if (fs == FS_POSTPROCESS_GRADE)
    {
        /* postprocess_f.cg skips the contrast step when it is 1 and the gamma
         * step when it is 1. Both are draw constants, so decide them here and
         * fold the brightness multiply, the contrast scale and the inverse
         * gamma into one float4: the fragment program is then one
         * multiply-add and a pow(), with no compare, divide or branch. */
        const bool contrast_on = fabsf(g_uniforms.uParams1[2] - 1.0f) > 0.005f;
        const bool gamma_on = fabsf(g_uniforms.uParams0[3] - 1.0f) > 0.005f;
        const float contrast = contrast_on ? (g_uniforms.uParams1[2] > 0.0f ? g_uniforms.uParams1[2] : 0.0f) : 1.0f;
        const float grade[4] = {
            g_uniforms.uParams0[2] * contrast,
            0.5f - 0.5f * contrast,
            gamma_on ? 1.0f / (g_uniforms.uParams0[3] > 0.01f ? g_uniforms.uParams0[3] : 0.01f) : 1.0f,
            0.0f
        };
        UniPut(fimg, fp.uGrade, 4, grade);
    }
}

static inline bool SpecializedMesh(GxmVsId vs, GxmFsId fs)
{
    return IsMeshVS(vs) && !IsSkinVS(vs) &&
           (fs == FS_MESH_OPAQUE_FAST || fs == FS_MESH_CUTOUT_FAST ||
            fs == FS_MESH_OPAQUE_SPOT1 || fs == FS_MESH_CUTOUT_SPOT1 ||
            IsSpotPair(fs) || IsSpotTriple(fs));
}

static inline bool MeshUniformsBound(GxmVsId vs, GxmFsId fs,
                                     const SceGxmVertexProgram *vp, const SceGxmFragmentProgram *fp,
                                     const PackedSpots &spots, const MonoDraw &mono)
{
    if ((MikuPan_VitaFinderSkipMask & MIKUPAN_SKIP_BOUND_UNIFORMS) || g_pass_failed ||
        g_lights_exposed || g_dc.vp != vp || g_dc.fp != fp ||
        g_dc.mesh_target != g_target_color_id)
        return false;
    // FAST also handles culled spots. Only a true zero count uses the
    // immutable sentinel and generation zero recorded by UploadDrawUniforms.
    const bool no_spots = g_lights.uSpotCount[0] == 0;
    if (no_spots ? &spots != &g_no_spots
                 : (&spots != &g_cached_spots || !g_cached_spots_valid || g_cached_spots_gen != g_spots_gen))
        return false;
    const auto bound = [](const UniformImage &img, const void *ptr) {
        return ptr && ptr == img.gpu_copy && img.gpu_frame == g_frame_index &&
               img.inited && img.size && img.gens_valid && !img.dirty && !img.write_failed;
    };
    const auto &v = g_vs_uni[vs];
    const auto &f = g_fs_uni[fs];
    return bound(v, g_dc.vs_uniforms) && bound(f, g_dc.fs_uniforms) &&
           v.matrices_gen == g_matrices_gen && v.lights_gen == g_lights_gen &&
           v.matrices_shadow_recv == (g_uniforms.uFlags1[1] == 1) &&
           v.fog_gen == g_fog_gen && f.fog_gen == g_fog_gen && f.surface_gen == g_surface_gen &&
           v.mono_lights == mono.lights && f.mono_lights == mono.lights &&
           f.mono_texel == (mono.sampler != nullptr) && f.diffuse_slot == mono.diffuse_slot &&
           f.spots == &spots && (no_spots ? f.spots_gen == 0 : f.spots_gen == g_cached_spots_gen) &&
           !memcmp(g_dc.mesh_flags[0], g_uniforms.uFlags0, 16) &&
           !memcmp(g_dc.mesh_flags[1], g_uniforms.uFlags1, 16) &&
           !memcmp(g_dc.mesh_flags[2], g_uniforms.uFlags2, 16) &&
           !memcmp(g_dc.mesh_flags[3], g_uniforms.uFlags3, 16) &&
           !memcmp(g_dc.mesh_flags[4], g_uniforms.uPadFlags, 16);
}

[[gnu::noinline]] static bool UploadDrawUniforms(GxmVsId vs, GxmFsId fs, const PackedSpots &spots,
                                                const float *solid_color, const MonoDraw &mono)
{
    const bool shadow_recv = (g_uniforms.uFlags1[1] == 1);
    UniformImage *vu = nullptr;
    if (vs != VS_SPRITE && vs != VS_UNTEX)
    {
        vu = &g_vs_uni[vs];
        if (!vu->inited && !InitUniformImage(*vu, g_vs_progs[vs].program))
            return false;
        if (vu->size == 0)
            vu = nullptr;
    }
    if (vu)
    {
        UniformImage &vimg = *vu;
        const VsParams &vp = g_vs_params[vs];
        /* Matrix and light parameters skip their UniPut calls while the
         * image already holds what those calls would compare against: same
         * matrix setter generation (and shadow_recv, which picks the shadow
         * matrix put) or same light generation since the last full put. */
        const bool mats_same = vimg.gens_valid && vimg.matrices_gen == g_matrices_gen &&
                               vimg.matrices_shadow_recv == shadow_recv;
        const bool lights_same = vimg.gens_valid && vimg.lights_gen == g_lights_gen &&
                                 vimg.mono_lights == mono.lights;
        vimg.mono_lights = mono.lights;
        const auto matrix_same = [&vimg](GxmMatrixTrack track) {
            return vimg.gens_valid && vimg.matrix_gen[track] == g_matrix_gen[track];
        };
        if (IsMeshVS(vs))
        {
            if (mats_same)
            {
                /* Nothing to put: see mats_same. */
            }
            else if (IsWorldSpaceMeshVS(vs))
            {
                if (!matrix_same(MTX_VIEW_PROJ))
                    UniPut(vimg, vp.uMvp, 16, g_uniforms.viewProj);
                if (!matrix_same(MTX_VIEW))
                    UniPut(vimg, vp.uView, 16, g_uniforms.view);
                if (shadow_recv &&
                    (!matrix_same(MTX_SHADOW) || vimg.matrices_shadow_recv != shadow_recv))
                    UniPut(vimg, vp.uShadowMatrix, 16, g_uniforms.uShadowMatrix);
            }
            else
            {
                if (!matrix_same(MTX_MVP))
                    UniPut(vimg, vp.uMvp, 16, g_uniforms.mvp);
                if (!matrix_same(MTX_MODEL_VIEW))
                    UniPut(vimg, vp.uModelView, 16, g_uniforms.modelView);
                if (!matrix_same(MTX_NORMAL))
                    UniPut(vimg, vp.uNormalMat, 12, g_uniforms.normalMatrix);
                if (shadow_recv &&
                    (!matrix_same(MTX_SHADOW) || !matrix_same(MTX_MODEL) ||
                     vimg.matrices_shadow_recv != shadow_recv))
                {
                    float sh_mvp[16];
                    Mat4MulColMajor(g_uniforms.uShadowMatrix, g_uniforms.model, sh_mvp);
                    UniPut(vimg, vp.uShadowMatrix, 16, sh_mvp);
                }
            }

            if (IsSkinVS(vs) && g_skin_palette && g_skin_palette_bones > 0)
            {
                const int bones = g_skin_palette_bones < VS_SKIN_MAX_BONES
                                      ? g_skin_palette_bones
                                      : VS_SKIN_MAX_BONES;
                if (!vimg.skin_valid || vimg.skin_hash != g_skin_palette_hash ||
                    vimg.skin_bones != bones)
                {
                    UniPut(vimg, vp.uBoneRows, (unsigned int)(bones * 16),
                           (const float *)g_skin_palette);
                    const float skin_params[4] = {(float)(4 * (bones - 1)), 0.0f, 0.0f, 0.0f};
                    UniPut(vimg, vp.uSkinParams, 4, skin_params);
                    vimg.skin_valid = true;
                    vimg.skin_hash = g_skin_palette_hash;
                    vimg.skin_bones = bones;
                }
            }

            if (!vimg.gens_valid || vimg.fog_gen != g_fog_gen)
            {
                UniPut(vimg, vp.uFog, 4, g_uniforms.uFog);
                vimg.fog_gen = g_fog_gen;
            }
            if (!lights_same || vimg.matrices_shadow_recv != shadow_recv)
                UploadMeshLights(vimg, vp, shadow_recv, lights_same);
        }
        else if (vs == VS_BBOX)
        {
            if (!matrix_same(MTX_MODEL))
                UniPut(vimg, vp.uModel, 16, g_uniforms.model);
            if (!matrix_same(MTX_VIEW))
                UniPut(vimg, vp.uView, 16, g_uniforms.view);
            if (!matrix_same(MTX_PROJECTION))
                UniPut(vimg, vp.uProjection, 16, g_uniforms.projection);
            UniPut(vimg, vp.uColor, 4, g_uniforms.uColor);
        }
        else if (vs == VS_SHADOW_SIL)
        {
            if (!matrix_same(MTX_MVP))
                UniPut(vimg, vp.uMvp, 16, g_uniforms.mvp);
        }
        else if (vs == VS_SHADOW_RECV)
        {
            if (!matrix_same(MTX_MODEL))
                UniPut(vimg, vp.uModel, 16, g_uniforms.model);
            if (!matrix_same(MTX_MVP))
                UniPut(vimg, vp.uMvp, 16, g_uniforms.mvp);
            if (!matrix_same(MTX_SHADOW))
                UniPut(vimg, vp.uShadowMatrix, 16, g_uniforms.uShadowMatrix);
        }
        if (!lights_same)
            vimg.lights_gen = g_lights_gen;
        if (!mats_same)
        {
            vimg.gens_valid = true;
            vimg.matrices_gen = g_matrices_gen;
            memcpy(vimg.matrix_gen, g_matrix_gen, sizeof(vimg.matrix_gen));
            vimg.matrices_shadow_recv = shadow_recv;
        }
        if (!UniCommit(vimg, false))
            return false;
    }

    UniformImage *fu = nullptr;
    if (fs != FS_SHADOW_SIL && fs != FS_SPRITE_ALPHA && fs != FS_SPRITE_FAST &&
        fs != FS_SPRITE_CUTOUT && fs != FS_POSTPROCESS_FAST &&
        (fs != FS_HEAT_PAIR || g_fs_params[fs].uRenderSize.p))
    {
        fu = &g_fs_uni[fs];
        if (!fu->inited && !InitUniformImage(*fu, g_fs_progs[fs].program))
            return false;
        if (fu->size == 0)
            fu = nullptr;
    }
    if (fu)
    {
        UniformImage &fimg = *fu;
        const FsParams &fp = g_fs_params[fs];
        const uint32_t spots_gen = &spots == &g_cached_spots ? g_cached_spots_gen : 0U;
        const bool lights_same = fimg.mono_lights == mono.lights;
        const bool spots_same = fimg.gens_valid && lights_same &&
                                fimg.spots == &spots && fimg.spots_gen == spots_gen &&
                                fimg.diffuse_slot == mono.diffuse_slot;
        fimg.diffuse_slot=mono.diffuse_slot;
        fimg.mono_lights = mono.lights;

        const bool spot1 = fs == FS_MESH_OPAQUE_SPOT1 || fs == FS_MESH_CUTOUT_SPOT1;
        const bool spot2 = IsSpotPair(fs);
        const bool spot3 = IsSpotTriple(fs);
        if (spot1 || spot2 || spot3 || fs == FS_MESH_OPAQUE_FAST || fs == FS_MESH_CUTOUT_FAST)
        {
            if (!fimg.gens_valid || fimg.fog_gen != g_fog_gen)
            {
                UniPut(fimg, fp.uFog, 4, g_uniforms.uFog);
                UniPut(fimg, fp.uFogColor, 4, g_uniforms.uFogColor);
                fimg.fog_gen = g_fog_gen;
            }
            if (!fimg.gens_valid || fimg.surface_gen != g_surface_gen || !lights_same ||
                fimg.mono_texel != (mono.sampler != nullptr))
            {
                fimg.mono_texel = mono.sampler != nullptr;
                const float bwa[4] = {mono.lights ? 0.f : (float)g_uniforms.uFlags2[0],
                                      mono.sampler ? 0.f : (float)g_uniforms.uFlags3[0],
                                      g_lights.uMaterialAlpha[0], 0.0f};
                UniPut(fimg, fp.uBwAlpha, 4, bwa);
                fimg.surface_gen = g_surface_gen;
            }
            if (!spots_same && spot3)
                UploadThreeSpots(fimg, fp, spots);
            else if (!spots_same && IsSingleDiffuse(fs))
            {
                const unsigned k=mono.diffuse_slot;
                const float params[4]={spots.intens[k][0],spots.intens[k][1],spots.pow[k][0],0};
                UniPut(fimg,fp.uSpotPos,4,spots.pos[k]);
                UniPut(fimg,fp.uSpotDir,4,spots.dir[k]);
                PutMeshRgb(fimg,fp.uSpotDiff,4,spots.diff[k]);
                UniPut(fimg,fp.uSpotInt,4,params);
            }
            else if (!spots_same && (spot1 || spot2))
                UploadOneOrTwoSpots(fimg, fp, spots, spot1);
        }
        else
            UploadOtherFragmentUniforms(fimg, fp, fs, spots, spots_same, solid_color);

        if (!spots_same)
        {
            fimg.gens_valid = true;
            fimg.spots = &spots;
            fimg.spots_gen = spots_gen;
        }
        return UniCommit(fimg, true);
    }
    return true;
}

// Specialization is optional. No branch of the general program used below
// performs point-light work. The fragment program still owns all spotlights.
static bool g_vertex_variants;
static bool g_lights_no_par_specular = false;
static inline bool NoParallelSpecular(int n)
{
    static uint32_t generation = UINT32_MAX;
    if (generation == g_lights_gen)
        return g_lights_no_par_specular;
    generation = g_lights_gen;
    g_lights_no_par_specular = true;
    for (int i = 0; i != n; ++i)
    {
        if (g_lights.uParSpecular[i][0] != 0.0f || g_lights.uParSpecular[i][1] != 0.0f ||
            g_lights.uParSpecular[i][2] != 0.0f)
        {
            g_lights_no_par_specular = false;
            break;
        }
    }
    return g_lights_no_par_specular;
}
static GxmVsId FastMeshVertex(GxmVsId base, GxmFsId fs)
{
    if (g_shader_override >= 0 || g_uniforms.uFlags1[0] || g_uniforms.uFlags1[1] ||
        g_lights.uPointCount[0] != 0)
        return base;
    const int n = g_lights.uParCount[0];
    if (IsSkinVS(base))
    {
        if (!g_skin_par_ready || n < 1 || n > 3)
            return base;
        return base == VS_MESH_0x2_SKIN ? VS_MESH_0x2_SKIN_PAR : VS_MESH_0xA_SKIN_PAR;
    }
    if (!g_vertex_variants || base < VS_MESH_0x2 || base > VS_MESH_0x12)
        return base;
    if (n == 0)
        return base == VS_MESH_0x12 ? VS_MESH_0x12_AMB : base;
    if (n < 1 || n > 3)
        return base;
    const bool flat = fs == FS_MESH_OPAQUE_FAST || fs == FS_MESH_CUTOUT_FAST;
    const bool diffuse = n >= 2 && NoParallelSpecular(n);
    const int first = flat
        ? (diffuse ? VS_MESH_0x2_DIFFF : VS_MESH_0x2_PARF)
        : (diffuse ? VS_MESH_0x2_DIFF : VS_MESH_0x2_PAR);
    return (GxmVsId)(first + (int)base - VS_MESH_0x2);
}

#if defined(__GNUC__) || defined(__clang__)
extern "C" bool MikuPan_VitaIsTrustedDeformGrid(const void *src, unsigned vertex_count,
                                                unsigned index_count) __attribute__((weak));
#define MIKUPAN_HAS_GRID_IDENTITY_HOOK
#endif

// The all-white opaque deformation grid can omit the discard and use the
// single-read shader when every colour channel and alpha is 1.0.
// Verify the source in cached RAM as it is copied, never read back the ring.
struct OpaqueHeatGrid {
    static constexpr unsigned vertices = 33 * 25, indices = 32 * 24 * 6;
    static constexpr unsigned vertex_bytes = vertices * 12 * sizeof(float);
    static constexpr unsigned small_vertices = 25 * 17, small_indices = 24 * 16 * 6;
    static constexpr unsigned small_vertex_bytes = small_vertices * 12 * sizeof(float);
    const uint8_t *vb = nullptr;
    const void *ib = nullptr;
    uint32_t frame = 0;
    unsigned vertex_count = 0;
    bool opaque = false;

    static bool vertexSize(unsigned bytes)
    {
        return bytes == vertex_bytes || bytes == small_vertex_bytes;
    }

    unsigned indexCount() const { return vertex_count == vertices ? indices : small_indices; }

    static bool white(const void *src, unsigned count)
    {
        const auto *p = static_cast<const uint8_t *>(src);
        for (unsigned i = 0; i < count; ++i, p += 12 * sizeof(float))
        {
            // Access raw bytes. An unrelated streaming buffer may have the
            // same length or contain a nonfinite float even under fast-math.
            uint32_t v[12];
            memcpy(v, p, sizeof(v));
            constexpr uint32_t one = 0x3f800000u;
            if (v[4] != one || v[5] != one || v[6] != one || v[7] != one || v[11] != one)
                return false;
            constexpr uint32_t exponent = 0x7f800000u;
            if ((v[0] & exponent) == exponent || (v[1] & exponent) == exponent ||
                (v[2] & exponent) == exponent || (v[3] & exponent) == exponent ||
                (v[8] & exponent) == exponent || (v[9] & exponent) == exponent ||
                (v[10] & exponent) == exponent)
                return false;
        }
        return true;
    }

    bool trusted(const void *src) const
    {
#ifdef MIKUPAN_HAS_GRID_IDENTITY_HOOK
        return MikuPan_VitaIsTrustedDeformGrid &&
               MikuPan_VitaIsTrustedDeformGrid(src, vertex_count, indexCount());
#else
        return false;
#endif
    }

    bool inBounds(const void *src) const
    {
        if (trusted(src))
            return true;
        const auto *p = static_cast<const uint8_t *>(src);
        unsigned invalid = 0;
        for (unsigned i = 0; i < indexCount(); ++i, p += sizeof(uint16_t))
        {
            uint16_t index;
            memcpy(&index, p, sizeof(index));
            invalid |= index >= vertex_count;
        }
        return invalid == 0;
    }

    bool adjacent(const void *dest, unsigned size) const
    {
        return vb && !ib && frame == g_frame_index && size == indexCount() * sizeof(uint16_t) &&
               dest == vb + vertex_count * 12 * sizeof(float);
    }

    void uploaded(const void *dest, unsigned size, const void *src)
    {
        if (opaque && adjacent(dest, size) && src && inBounds(src))
        {
            ib = dest;
            return;
        }
        vb = nullptr;
        ib = nullptr;
        const unsigned count = size == vertex_bytes ? vertices : small_vertices;
        if (dest && src && vertexSize(size) && g_current_shader == HEAT_HAZE_SHADER &&
            g_uniforms.uFlags2[3] == 2)
        {
            // A translucent full grid may reuse the topology but must still
            // run the original fragment shader.
            opaque = g_heat_ready[FS_HEAT_PAIR] && white(src, count);
            if (!opaque && count != vertices)
                return;
            vb = static_cast<const uint8_t *>(dest);
            vertex_count = count;
            frame = g_frame_index;
        }
    }

    bool matches(unsigned vao, bool triangles, int count, bool u16, const void *offset) const
    {
        if (!opaque || !ib || !vb || frame != g_frame_index || !triangles || count != int(indexCount()) ||
            !u16 || offset || !vao || vao >= kMaxVaos || !g_vaos[vao].used)
            return false;
        const unsigned v = g_vaos[vao].buffers[0], i = g_vaos[vao].ibo;
        return v && v < kMaxBuffers && i && i < kMaxBuffers && g_buffers[v].used &&
               g_buffers[i].used && g_buffer_data[v] == vb && g_buffer_data[i] == ib;
    }
};
static OpaqueHeatGrid g_opaque_grid;

static GxmFsId HeatProgram(GxmVsId vs, int pipeline, bool white_grid = false)
{
    // Only ghost sheets carry fan weights in UV.zw and RGB. Never let a
    // fullscreen copy enter the gain loop, including after a patch failure.
    if (vs != VS_SPRITE || pipeline != UV4_COLOUR4_POSITION4 ||
        g_current_shader != HEAT_HAZE_SHADER || g_shader_override >= 0)
        return FS_HEAT_HAZE;

    const int mode = g_uniforms.uFlags2[3];
    if (mode == 6 || mode == 7)
        return FS_HEAT_GHOST;

    if (g_target != MIKUPAN_GPU_TARGET_SCENE || g_target_is_r8 ||
        g_state.depth_write || !g_state.blend_enabled || !(g_state.fixed_alpha < 0.0f) ||
        g_state.color_mask != SCE_GXM_COLOR_MASK_ALL || g_uniforms.uFlags2[0] != 0)
        return FS_HEAT_HAZE;

    if (white_grid && mode == 2 &&
        g_state.blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL && g_state.depth_test &&
        g_state.depth_func == GL_ALWAYS && g_heat_ready[FS_HEAT_PAIR])
        return FS_HEAT_PAIR;
    if (mode == 2 && g_state.blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL &&
        g_heat_ready[FS_HEAT_DEFORM_COLOR])
        return FS_HEAT_DEFORM_COLOR;
    // Mode 5 supplies an identity map, so both modes need one modulated
    // RGB sample and vertex alpha (the framebuffer alpha is unrelated).
    if (((mode == 3 && g_state.blend_mode_low == MIKUPAN_GPU_BLEND_ADDITIVE) ||
         (mode == 5 && g_state.blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL)) &&
        g_heat_ready[FS_HEAT_PARTICLE_COLOR])
        return FS_HEAT_PARTICLE_COLOR;
    return FS_HEAT_HAZE;
}

static SceGxmFragmentProgram *FallbackHeat(GxmFsId &fs, GxmVsId vs)
{
    g_heat_ready[fs] = false;
    MikuPan_DiagLog("GXM: heat fallback %s", kFsNames[fs]);
    fs = FS_HEAT_HAZE;
    return GetOrCreateFragmentProgram(fs, vs, g_state.blend_enabled,
                                      g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
}

// Optional fast paths for two four-vertex 2D strips. Inspect the uploaded
// bytes, not a texture ID, descriptor capacity or remembered colour.
static const void *PostQuad(int format, unsigned bytes)
{
    if (g_shader_override >= 0 || !g_bound_vao || g_bound_vao >= kMaxVaos ||
        g_target_is_r8 || g_state.depth_test || g_state.depth_write || g_state.cull_mode ||
        g_state.fill_line || !(g_state.fixed_alpha < 0.f) || !g_state.blend_enabled ||
        g_state.blend_mode_low != MIKUPAN_GPU_BLEND_NORMAL ||
        g_state.color_mask != SCE_GXM_COLOR_MASK_ALL || g_scissor_enabled)
        return nullptr;
    const auto &v = g_vaos[g_bound_vao];
    const unsigned id = v.buffers[0];
    return v.used && v.pipeline_type == format && v.num_buffers == 1 &&
           id && id < kMaxBuffers && g_buffers[id].used && g_buffers[id].size == bytes
        ? g_buffer_data[id] : nullptr;
}

static const void *PositiveBlackFade()
{
    if (g_target != MIKUPAN_GPU_TARGET_SCENE ||
        g_current_shader != UNTEXTURED_COLOURED_SPRITE_SHADER)
        return nullptr;
    const void *p = PostQuad(COLOUR4_POSITION4, sizeof(float[4][8]));
    if (!p) return nullptr;

    uint32_t q[4][8];
    memcpy(q, p, sizeof(q));
    for (const auto &v : q)
    {
        // Black with one finite positive alpha in [1/256, 1), no GS FIX.
        // Keep the vertex shader and exact interpolation even for this quad.
        if (v[0] || v[1] || v[2] || v[3] < 0x3b800000u || v[3] >= 0x3f800000u ||
            v[3] != q[0][3] || (v[4] & 0x7fffffffu) != 0x3f800000u ||
            (v[5] & 0x7fffffffu) != 0x3f800000u || v[6] || v[7] != 0x3f800000u)
            return nullptr;
    }
    return p;
}

/* One scene texel per display pixel: presenting it needs no resampling.
 * Every non-native 3D Resolution fails this and keeps the general
 * postprocess path, which is what upscales the smaller scene. */
static inline bool SceneIsDisplaySized()
{
    return g_scene_w == kDispW && g_scene_h == kDispH;
}

static const void *NativeWhiteWindow()
{
    if (g_target != MIKUPAN_GPU_TARGET_WINDOW || g_current_shader != POSTPROCESS_SHADER ||
        g_target_w != kDispW || g_target_h != kDispH || g_viewport[0] || g_viewport[1] ||
        g_viewport[2] != kDispW || g_viewport[3] != kDispH || !g_scene_color_id ||
        g_scene_color_id >= kMaxTextures || g_bound_tex[0] != g_scene_color_id ||
        !g_textures[g_scene_color_id].used || !g_textures[g_scene_color_id].is_tiled ||
        g_textures[g_scene_color_id].is_r8 || !SceneIsDisplaySized() ||
        g_textures[g_scene_color_id].width != kDispW ||
        g_textures[g_scene_color_id].height != kDispH || g_sampler_nearest_override)
        return nullptr;
    constexpr float quad[4][12] = {
        {0,1,0,0, 1,1,1,1, -1,-1,0,1},
        {1,1,0,0, 1,1,1,1,  1,-1,0,1},
        {0,0,0,0, 1,1,1,1, -1, 1,0,1},
        {1,0,0,0, 1,1,1,1,  1, 1,0,1},
    };
    const void *p = PostQuad(UV4_COLOUR4_POSITION4, sizeof(quad));
    return p && !memcmp(p, quad, sizeof(quad)) ? p : nullptr;
}

static bool FullStrengthNegative()
{
    constexpr float negative[4] = {128.f/255.f, 128.f/255.f, 128.f/255.f, 1.f};
    return !memcmp(g_uniforms.uScreenNegative, negative, sizeof(negative));
}

static GxmFsId MeshPatch(GxmFsId fs, const MonoDraw &mono)
{
    const auto mask = MikuPan_VitaFinderSkipMask;
    if (fs == FS_MESH_OPAQUE_SPOT2DU || fs == FS_MESH_CUTOUT_SPOT2DU)
    {
        if (mask & MIKUPAN_SKIP_SPOT2DU_T1) return fs;
        return fs == FS_MESH_OPAQUE_SPOT2DU ? FS_MESH_OPAQUE_SPOT2DU_T1 : FS_MESH_CUTOUT_SPOT2DU_T1;
    }
    if ((mask & MIKUPAN_SKIP_FAST_T2) ||
        (fs != FS_MESH_OPAQUE_FAST && fs != FS_MESH_CUTOUT_FAST))
        return fs;

    // Exactly the y component uploaded by UploadDrawUniforms, including
    // baked mono. Check its bits so negative zero is never a certificate.
    const float y = mono.sampler ? 0.f : (float)g_uniforms.uFlags3[0];
    uint32_t bits;
    memcpy(&bits, &y, sizeof(bits));
    const unsigned id = g_bound_tex[0];
    const bool cut = fs == FS_MESH_CUTOUT_FAST;
    if (!bits && id && id < kMaxTextures &&
        !(g_target == MIKUPAN_GPU_TARGET_SHADOW && id == g_target_color_id))
    {
        // CreateTextureInternal and BakeMonoSampler use U8U8U8U8_ABGR.
        // No readback. Dynamic uploads clear static_rgba.
        const auto &t = g_textures[id];
        if (t.used && t.static_rgba && t.data && !t.is_render_target && !t.is_depth &&
            !t.is_r8 && !t.is_tiled)
            return cut ? FS_MESH_CUTOUT_FAST_TEX0 : FS_MESH_OPAQUE_FAST_TEX0;
    }
    return cut ? FS_MESH_CUTOUT_FAST_T2 : FS_MESH_OPAQUE_FAST_T2;
}

static bool PrepareDrawCommon(GxmVsId *out_vs, GxmFsId *out_fs, VaoEntry **out_vao,
                              const float *solid_color = nullptr, bool photo_band = false,
                              bool white_grid = false, bool verified_window = false)
{
    if (!g_gxm_inited || !g_shaders_loaded || g_bound_vao == 0 || g_bound_vao >= kMaxVaos || !g_vaos[g_bound_vao].used)
        return false;
#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
    // Match ApplyRasterState. Setters alone must not end the pass.
    if (g_state.depth_write && !g_skip_draw)
    {
        g_pipeline.temporal.resume = false;
        if (Temporal::reopen(g_grid_readonly_depth, true, g_skip_draw))
        {
            if (PipelineMarkers()) ++g_pipeline.zro_reopen;
            EndGridReadOnlyPass();
        }
    }
#endif
#ifdef MIKUPAN_VITA_PERF_PROFILE
    bool scene_ok;
#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
    const bool needs_scene = !g_in_scene || g_pending_clear_color || g_pending_clear_depth ||
                             (g_scene_depthless && (DrawNeedsDepth() || dq::HasPendingWork()));
#else
    const bool needs_scene = !g_in_scene || g_pending_clear_color || g_pending_clear_depth;
#endif
    if (needs_scene)
    {
        const uint64_t st0 = SDL_GetPerformanceCounter();
        scene_ok = BeginActiveScene();
        PerfAddTicks(g_perf.draw_prep_scene_ticks, st0, SDL_GetPerformanceCounter());
    }
    else
    {
        scene_ok = BeginActiveScene();
    }
#else
    const bool scene_ok = BeginActiveScene();
#endif
    if (!scene_ok)
        return false;

    VaoEntry *vao = &g_vaos[g_bound_vao];
    GxmVsId vs;
    GxmFsId fs;
    const PackedSpots *spots = &g_no_spots;
    MonoDraw mono;
    bool certified=false;
    auto *diag=PendingMesh();
    SelectPrograms(&vs, &fs, &spots, &mono, &certified, diag);
    const GxmVsId original_vs = vs;
    const bool opaque_fast = IsOpaqueMeshFastFragmentProgram(fs);
    const bool cutout = IsCutoutMeshFragmentProgram(fs);
    bool native_present_1to1 = false;
    int eff_blend = g_state.blend_enabled;
    if (!IsMeshVS(vs))
    {
        if (photo_band)
        {
            if (fs != FS_POSTPROCESS_NEGATIVE || !g_band_ready)
                return false;
            fs = FS_POSTPROCESS_BAND;
        }
        native_present_1to1 = (vs == VS_SPRITE &&
            (fs == FS_POSTPROCESS_FAST || fs == FS_POSTPROCESS_GRADE ||
             fs == FS_POSTPROCESS_NEGATIVE)) && (verified_window || NativeWhiteWindow() != nullptr);
        if (fs == FS_POSTPROCESS_NEGATIVE && vs == VS_SPRITE &&
            g_post_ready[FS_POSTPROCESS_INVERT128] && FullStrengthNegative() && native_present_1to1)
            fs = FS_POSTPROCESS_INVERT128;

        // The mask and additive contrast pass supply the same opaque colour at
        // every vertex. The clear fragment program writes it without a discard.
        // Normal blending with alpha exactly one replaces both RGB and A.
        // Destination-dependent contrast modes must retain their blend.
        if (solid_color && solid_color[3] == 1.0f && g_solid_color_ready &&
            fs == FS_UNTEX && vs == VS_UNTEX && g_shader_override < 0 &&
            g_state.fixed_alpha < 0.0f && !g_target_is_r8)
        {
            fs = FS_CLEAR;
            if (g_state.blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL)
                eff_blend = 0;
        }
        else if (fs == FS_UNTEX && vs == VS_UNTEX && g_post_ready[FS_UNTEX_POSITIVE] &&
                 PositiveBlackFade())
            fs = FS_UNTEX_POSITIVE;

        if (GxmEnumMaskTest(kSpritePerfFsMask, (unsigned int)fs))
            ++g_perf.sprite_draws;
        else
            ++g_perf.other_draws;
        if (fs == FS_HEAT_HAZE)
        {
            fs = HeatProgram(vs, vao->pipeline_type, white_grid);
            // Mode 2 and the live ghost resolve (6) return alpha 1.
            // The history pass (7) still needs its vertex mask blended.
            if (fs == FS_HEAT_PAIR || fs == FS_HEAT_DEFORM_COLOR ||
                (fs == FS_HEAT_GHOST && g_uniforms.uFlags2[3] == 6 &&
                 g_state.blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL && g_state.fixed_alpha < 0.0f))
                eff_blend = 0;
        }
        else if (fs == FS_FINDER_BLUR_COMPOSITE)
        {
            // Only used at full mask opacity.
            eff_blend = 0;
        }
        else if (fs == FS_POSTPROCESS_FAST || fs == FS_POSTPROCESS ||
                 fs == FS_POSTPROCESS_GRADE || fs == FS_POSTPROCESS_NEGATIVE ||
                 fs == FS_POSTPROCESS_BAND || fs == FS_POSTPROCESS_INVERT128)
        {
            /* The postprocess quad covers the whole output. Desktop blends it,
             * but its scene alpha stays 1 (alpha blend ONE, 1-SRC_ALPHA on a
             * target cleared to 1). Here unblended opaque meshes can leave scene
             * alpha < 1, so draw both variants unblended or non-default
             * brightness/gamma/feedback would darken those pixels. */
            eff_blend = 0;
        }
    }
    else
    {
        /* The desktop mesh shader discards every fragment with
         * tex.a * materialAlpha <= 1/255 before any GS FIX alpha applies, so a
         * fully faded model draws no colour and writes no depth. The material
         * alpha is uniform for the draw: skip it outright. */
        if (IsMeshFragmentProgram(fs) && g_lights.uMaterialAlpha[0] <= (1.0f / 255.0f))
            return false;

        if (opaque_fast) ++g_perf.opaque_fast_draws;
        else if (fs == FS_MESH_OPAQUE) ++g_perf.opaque_draws;
        else if (cutout) ++g_perf.cutout_draws;
        else ++g_perf.other_draws;

        vs = FastMeshVertex(original_vs, fs);
        if (eff_blend && (opaque_fast || fs == FS_MESH_OPAQUE || cutout))
        {
            if (MeshBlendIsNoop(cutout,certified))
            {
                if (diag) diag->blend=certified && !MeshBlendIsNoop(g_textures[g_bound_tex[0]].has_cutout &&
                    g_state.depth_write) ? Alpha::Saved : Alpha::Count;
                eff_blend = 0;
            }
            else if (diag && diag->blend==Alpha::Count)
                diag->blend=g_state.fixed_alpha>=0 || g_state.blend_mode_low!=MIKUPAN_GPU_BLEND_NORMAL ?
                    Alpha::Mode : Alpha::Material;
        }
    }
    if (MikuPan_IsMirrorReflectionPass()) ++g_perf.mirror_draws;

    SceGxmVertexProgram *vp = GetOrCreateVertexProgram(vs, vao->pipeline_type);
    const auto patch = [&]() {
        const auto variant = MeshPatch(fs, mono);
        auto *fp = GetOrCreateFragmentProgram(variant, vs, eff_blend, g_state.blend_mode_low,
                                               g_state.color_mask, g_target_is_r8);
        if (!fp && variant != fs)
            fp = GetOrCreateFragmentProgram(fs, vs, eff_blend, g_state.blend_mode_low,
                                            g_state.color_mask, g_target_is_r8);
        return fp;
    };
    SceGxmFragmentProgram *fp = patch();
    if ((!vp || !fp) && vs != original_vs)
    {
        MikuPan_DiagLog("GXM: mesh VS %d unavailable, using %d", (int)vs, (int)original_vs);
        if (IsSkinVS(vs))
            g_skin_par_ready = false;
        else
            g_vertex_variants = false;
        vs = original_vs;
        vp = GetOrCreateVertexProgram(vs, vao->pipeline_type);
        fp = patch();
    }
    if (!fp && fs == FS_POSTPROCESS_BAND)
    {
        // Only the review code can restore the scene and auxiliary bindings
        // for the original full-screen pass.
        g_band_ready = false;
        return false;
    }
    if (!fp && IsHeatVariant(fs))
        fp = FallbackHeat(fs, vs);
    if (!fp && fs == FS_POSTPROCESS_INVERT128)
    {
        g_post_ready[FS_POSTPROCESS_INVERT128] = false;
        fs = FS_POSTPROCESS_NEGATIVE;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!fp && fs == FS_POSTPROCESS_NEGATIVE)
    {
        g_negative_ready = false;
        fs = FS_POSTPROCESS;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!fp && fs == FS_POSTPROCESS_GRADE)
    {
        g_grade_ready = false;
        fs = FS_POSTPROCESS;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!fp && IsSpotTriple(fs))
    {
        /* A three-spot program can only fall back to the full three-light
         * program: the two-spot one would drop the third light. */
        g_color_spots3_ready = false;
        mono = {};
        fs = cutout ? FS_MESH_CUTOUT_SPOT : FS_MESH_OPAQUE_SPOT;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!fp && IsSingleDiffuse(fs))
    {
        g_spot1du_ready=false;
        mono.diffuse_slot=0;
        fs=cutout ? FS_MESH_CUTOUT_SPOT2DU : FS_MESH_OPAQUE_SPOT2DU;
        fp=patch();
    }
    if (!fp && IsFastColorSpot(fs))
    {
        g_color_spots_ready = false;
        mono = {};
        fs = cutout ? FS_MESH_CUTOUT_SPOT2 : FS_MESH_OPAQUE_SPOT2;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!fp && (fs == FS_MESH_OPAQUE_SPOT2 || fs == FS_MESH_CUTOUT_SPOT2))
    {
        g_spot2_ready = false;
        fs = cutout ? FS_MESH_CUTOUT_SPOT : FS_MESH_OPAQUE_SPOT;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!fp && fs == FS_SPRITE_CUTOUT)
    {
        g_sprite_cutout_ready = false;
        fs = FS_SPRITE;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!fp && fs == FS_UNTEX_POSITIVE)
    {
        g_post_ready[FS_UNTEX_POSITIVE] = false;
        fs = FS_UNTEX;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!fp && fs == FS_CLEAR)
    {
        g_solid_color_ready = false;
        fs = FS_UNTEX;
        eff_blend = g_state.blend_enabled;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!fp && fs == FS_FINDER_DITHER_BOOST)
    {
        g_finder_dither_boost_ready = false;
        fs = FS_SPRITE_ALPHA;
        fp = GetOrCreateFragmentProgram(
            fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    }
    if (!vp || !fp)
        return false;
    if (!IsMeshVS(original_vs))
    {
        if (fs == FS_FINDER_DITHER_BOOST)
            ++g_perf.finder_dither_boosts;
        if (fs == FS_CLEAR)
            ++g_perf.solid_draws;
        if (fs == FS_SPRITE_CUTOUT)
            ++g_perf.sprite_cutouts;
        if (fs == FS_POSTPROCESS_NEGATIVE || fs == FS_POSTPROCESS_BAND || fs == FS_POSTPROCESS_INVERT128)
            ++g_perf.negative_draws;
    }
    else if (opaque_fast || fs == FS_MESH_OPAQUE || cutout)
    {
        ++g_perf.mesh_spots[spots->count];
        g_perf.blended_meshes += (eff_blend != 0);
        g_perf.specialized_pairs += IsSpotPair(fs) || IsSpotTriple(fs);
        g_perf.specular_pairs += spots->count >= 2 && spots->has_specular;
    }

#ifdef MIKUPAN_VITA_PACKED_PRESETS
    // Match CreateVertexProgram. Leave unused bindings and their cached
    // addresses intact for the next program that actually consumes them.
    unsigned int stream_count = vao->num_buffers;
    if (stream_count > 1 && PositionStreamOnly(vs))
        stream_count = 1;
    for (unsigned int s = 0; s < stream_count && s < 4; ++s)
#else
    for (unsigned int s = 0; s < vao->num_buffers && s < 4; ++s)
#endif
    {
        unsigned int bid = vao->buffers[s];
        void *stream_ptr = s == mono.color_slot ? mono.colors : g_buffer_data[bid];
        if (!stream_ptr)
        {
            if (s == 0 || !g_zero_stream)
                return false;
            stream_ptr = g_zero_stream;
        }
        if (g_dc.streams[s] != stream_ptr)
        {
            if (sceGxmSetVertexStream(g_ctx, s, stream_ptr) != 0)
            {
                g_dc.streams[s] = nullptr;
                return false;
            }
            g_dc.streams[s] = stream_ptr;
        }
    }

    if (g_dc.raster_has_depth != (int)g_target_has_depth)
        ApplyRasterState();

    /* A program switch also drops the cached uniform buffer binding, so the
     * new program always gets its own default uniform buffer bound. */
    if (g_dc.vp != vp)
    {
        sceGxmSetVertexProgram(g_ctx, vp);
        g_dc.vp = vp;
        g_dc.vs_uniforms = nullptr;
    }
    if (g_dc.fp != fp)
    {
        sceGxmSetFragmentProgram(g_ctx, fp);
        g_dc.fp = fp;
        g_dc.fs_uniforms = nullptr;
    }

    /* Bind fragment textures using pre-cached resource units (zero string lookups!) */
    const FsParams &fparams = g_fs_params[fs];
    const bool force_nearest_slot0 = native_present_1to1 &&
                                     (fs == FS_POSTPROCESS_FAST || fs == FS_POSTPROCESS_GRADE ||
                                      fs == FS_POSTPROCESS_INVERT128 || fs == FS_POSTPROCESS_NEGATIVE);
    if (fparams.tex0_unit >= 0 && !BindSamplerSlot(fparams.tex0_unit, g_bound_tex[0], force_nearest_slot0, mono.sampler))
        return false;
    if (fparams.tex1_unit >= 0 && !BindSamplerSlot(fparams.tex1_unit, g_bound_tex[1], false))
        return false;
    if (fparams.tex2_unit >= 0 && !BindSamplerSlot(fparams.tex2_unit, g_bound_tex[2], false))
        return false;

    const bool specialized = SpecializedMesh(vs, fs);
    const bool reuse_uniforms = specialized && MeshUniformsBound(vs, fs, vp, fp, *spots, mono);
    if (!reuse_uniforms && !UploadDrawUniforms(vs, fs, *spots, solid_color, mono))
    {
        if (!IsHeatVariant(fs))
            return false;
        // These programs share VS_SPRITE and sampler zero. A new fragment
        // binding must also force a new default uniform buffer.
        fp = FallbackHeat(fs, vs);
        if (!fp)
            return false;
        sceGxmSetFragmentProgram(g_ctx, fp);
        g_dc.fp = fp;
        g_dc.fs_uniforms = nullptr;
        if (!UploadDrawUniforms(vs, fs, *spots, solid_color, mono))
            return false;
    }
    if (specialized && !reuse_uniforms)
    {
        g_dc.mesh_target = g_target_color_id;
        memcpy(g_dc.mesh_flags[0], g_uniforms.uFlags0, 16);
        memcpy(g_dc.mesh_flags[1], g_uniforms.uFlags1, 16);
        memcpy(g_dc.mesh_flags[2], g_uniforms.uFlags2, 16);
        memcpy(g_dc.mesh_flags[3], g_uniforms.uFlags3, 16);
        memcpy(g_dc.mesh_flags[4], g_uniforms.uPadFlags, 16);
    }
#if defined(MIKUPAN_VITA_PERF_PROFILE) || defined(MIKUPAN_VITA_QA)
    ++g_program_draws[fs];
    if (fs == FS_MESH_OPAQUE_FAST || fs == FS_MESH_CUTOUT_FAST)
        ++g_clipped_spots[spots->count];
    else if (spots->count == 2 && !IsFastColorSpot(fs))
    {
        auto &p = g_pair_detail;
        if (fs == FS_MESH_OPAQUE || fs == FS_MESH_CUTOUT) ++p.special;
        else if (fs == FS_MESH_OPAQUE_SPOT || fs == FS_MESH_CUTOUT_SPOT) ++p.loop;
        else if (!g_color_spots_ready) ++p.unavailable;
        else if (!spots->color_fast) ++p.params;
        else if (mono.vertex_failed) ++p.vertex;
        else if (g_uniforms.uFlags3[0]) ++p.texel;
        else if (!spots->all_gray || !NonSpotLightsAreGray()) ++p.light;
        else ++p.vertex;
    }
#endif
#ifdef MIKUPAN_VITA_LOT4_DIAG
    if (PipelineMarkers()) {
        auto &d=g_pipeline.detail;
        d.main=g_target==MIKUPAN_GPU_TARGET_SCENE && g_target_color_id==g_scene_color_id;
        d.shader=fs==FS_MESH_OPAQUE_FAST || fs==FS_MESH_CUTOUT_FAST ? 0 :
            fs==FS_MESH_OPAQUE_SPOT1DU || fs==FS_MESH_CUTOUT_SPOT1DU ? 1 :
            fs==FS_MESH_OPAQUE_SPOT2DU || fs==FS_MESH_CUTOUT_SPOT2DU ? 2 :
            fs==FS_MESH_OPAQUE_SPOT2SU || fs==FS_MESH_CUTOUT_SPOT2SU ? 3 :
            fs==FS_MESH_OPAQUE_SPOT2 || fs==FS_MESH_CUTOUT_SPOT2 ? 4 : 5;
    }
#endif
    *out_vs = vs;
    *out_fs = fs;
    *out_vao = vao;
    return true;
}

static SceGxmPrimitiveType PrimFromGL(unsigned int gl_mode)
{
    switch (gl_mode)
    {
        case GL_TRIANGLE_STRIP: return SCE_GXM_PRIMITIVE_TRIANGLE_STRIP;
        case GL_TRIANGLE_FAN:   return SCE_GXM_PRIMITIVE_TRIANGLE_FAN;
        case GL_LINES:          return SCE_GXM_PRIMITIVE_LINES;
        case GL_POINTS:         return SCE_GXM_PRIMITIVE_POINTS;
        case GL_TRIANGLES:
        default:                return SCE_GXM_PRIMITIVE_TRIANGLES;
    }
}

/* =========================================================================
 * Public mikupan_gpu.h API
 * ========================================================================= */

MikuPan_GPUBlendMode MikuPan_GPUBlendModeFromGSAlpha(u_long gs_alpha)
{
    if ((gs_alpha & 0xffULL) == 0x64ULL && ((gs_alpha >> 32) & 0xffULL) <= 128ULL)
    {
        return (MikuPan_GPUBlendMode)(MIKUPAN_GPU_BLEND_FIXED_ALPHA |
                                      (((unsigned int)((gs_alpha >> 32) & 0xffULL)) << 8));
    }
    switch (gs_alpha & 0xffULL)
    {
        case MIKUPAN_GS_ALPHA_ADDITIVE:
        case MIKUPAN_GS_ALPHA_DST_BOOST:
            return MIKUPAN_GPU_BLEND_ADDITIVE;
        case MIKUPAN_GS_ALPHA_SRC_MINUS_DST_ALPHA:
            return MIKUPAN_GPU_BLEND_SRC_MINUS_DST_ALPHA;
        case MIKUPAN_GS_ALPHA_SUBTRACTIVE:
            return MIKUPAN_GPU_BLEND_SUBTRACTIVE;
        case MIKUPAN_GS_ALPHA_DST_MINUS_SRC:
            return MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD;
        case MIKUPAN_GS_ALPHA_NORMAL:
        default:
            return MIKUPAN_GPU_BLEND_NORMAL;
    }
}

/* --- Point depth queries (hardware visibility test) -----------------------
 * Mirrors the desktop queued depth-query contract: callers poll the same key
 * every frame, get MIKUPAN_GPU_DEPTH_QUERY_PENDING until a result exists, and
 * results older than kCacheMaxAge frames count as missing.
 *
 * Instead of a colour marker plus readback, each queued point is drawn as a
 * 2x2 pixel quad at the point's projected depth, tested against the scene
 * depth buffer with the SGX visibility test enabled. The quad goes through
 * the clear pipeline (clear_v/clear_f): no discard in the fragment program,
 * every colour channel enabled with a dst = dst blend, no depth write, so the
 * scene is untouched. Each SGX core accumulates passing samples into its own
 * slice of the visibility buffer (stride kStride), so the result is the sum
 * over cores. A fragment notification on the scene end tells the CPU when the
 * counters are final; nothing waits on the GPU.
 *
 * One visibility buffer is bound once at init, outside any scene, and never
 * rebound. Each bank owns a fixed range of kBankSlots indices inside it, and
 * banks rotate so a batch in flight is never cleared:
 *   FREE -> BOUND (indices zeroed at frame start, receives draws)
 *        -> PENDING (retired at next frame start, waiting for the notification)
 *        -> FREE (counters read into the result cache). */
extern float WorldView[4][4];
extern float projection[4][4];

namespace dq
{
static constexpr int kBanks = 3;
static constexpr int kCores = 4;
static constexpr int kBankSlots = 40;                          /* visibility indices per bank */
static constexpr int kMaxRequests = 64;                        /* queued per frame */
static constexpr unsigned int kStride = 512;                   /* bytes per core */
static constexpr unsigned int kBufferBytes = kStride * kCores; /* 2 KiB */
static_assert(kBanks * kBankSlots * 4 <= (int)kStride, "visibility indices exceed the per-core stride");
static constexpr int kCacheSlots = 128;
static constexpr uint32_t kCacheMaxAge = 8;
static constexpr uint32_t kPendingTimeoutFrames = 60;
static constexpr unsigned int kNotifSlot = 64;
static_assert(kNotifSlot != kTraceNotifSlot);
static_assert(kPhotoNotifSlot != kTraceNotifSlot && kPhotoNotifSlot != kNotifSlot);
static constexpr unsigned int kQuadBytes = 4U * 8U;            /* 4 verts, float2 clip xy */
static constexpr int kDebugProbes = 2;                         /* probes echoed in first_batch */
/* Control draws issued once, on the first batch that carries a probe of the
 * autotest dq_selftest (reserved key kind kSelftestKind), at the pixel of
 * that probe: one DEPTH_FUNC_ALWAYS draw (proves
 * the visibility buffer, shader, viewport and quad produce counts at all) and
 * a depth ladder that brackets the depth value actually stored at that pixel.
 * Tying them to the self-test keeps a gameplay batch drawn during a screen
 * fade from taking the one-shot diagnostic. They use the last kDiagSlots
 * indices of the bank; keys use the first kKeySlots. */
static constexpr int kSelftestKind = MIKUPAN_POINT_DEPTH_KEY_SELFTEST;
struct LadderStep
{
    SceGxmDepthFunc func;
    float depth;
};
/* lt0.0 passes only if the stored depth is above 0, and le0.001 separates the
 * ~0.0005 written by a full-screen 2D fade panel from a buffer holding 0. */
static constexpr LadderStep kLadder[] = {
    {SCE_GXM_DEPTH_FUNC_LESS, 0.0f},
    {SCE_GXM_DEPTH_FUNC_LESS_EQUAL, 0.0f},
    {SCE_GXM_DEPTH_FUNC_LESS_EQUAL, 0.001f},
    {SCE_GXM_DEPTH_FUNC_LESS_EQUAL, 0.5f},
    {SCE_GXM_DEPTH_FUNC_LESS_EQUAL, 0.9f},
    {SCE_GXM_DEPTH_FUNC_LESS_EQUAL, 0.99f},
    {SCE_GXM_DEPTH_FUNC_LESS_EQUAL, 0.999f},
    {SCE_GXM_DEPTH_FUNC_LESS_EQUAL, 1.0f},
};
static constexpr int kLadderSteps = (int)(sizeof(kLadder) / sizeof(kLadder[0]));
static constexpr int kDiagSlots = 1 + kLadderSteps;
static constexpr int kKeySlots = kBankSlots - kDiagSlots;

enum BankState : uint8_t { BANK_FREE = 0, BANK_BOUND, BANK_PENDING };

struct Key
{
    int kind;
    int object_id;
    int point_index;
};

struct Request
{
    Key key;
    float pos[4];
};

struct CacheEntry
{
    Key key;
    uint32_t frame;
    uint8_t valid;
    uint8_t visible;
};

struct Bank
{
    uint32_t seq;       /* notification value that marks this bank complete */
    uint32_t frame;     /* frame the batch was drawn in */
    int count;          /* visibility indices used */
    BankState state;
    Key keys[kKeySlots];
    float probe_clip[kDebugProbes][4];   /* nx, ny, nz, w of the first probes */
    int diag_base;      /* first control slot (kKeySlots), valid when diag_count > 0 */
    int diag_count;     /* control draws in this bank (first self-test batch only) */
    float diag_px[2];   /* target pixel the control draws covered */
};

/* Heap-allocated at init to keep .bss flat (about 7 KiB). */
struct State
{
    uint32_t *vis_mem;  /* kBufferBytes in uncached GPU-visible LPDDR */
    Bank banks[kBanks];
    Request requests[kMaxRequests];
    CacheEntry cache[kCacheSlots];
    int request_count;
    int cur_bank;
    uint32_t frame;
    uint32_t seq;
    int scene_vp[4];    /* logical viewport used by the 3D scene */
    bool scene_vp_valid;
    bool logged_first_batch;
    bool diag_submitted;           /* control draws already issued once */
    uint32_t uniform_failures;     /* default uniform reservations that failed */
};

static State *g_dq = nullptr;
static volatile unsigned int *g_notif_addr = nullptr;
static bool g_armed = false;
static SceGxmNotification g_arm_notif;

static inline bool KeysEqual(const Key &a, const Key &b)
{
    return a.kind == b.kind && a.object_id == b.object_id && a.point_index == b.point_index;
}

/* Counter word of visibility index (bank, slot) in the slice of one core. */
static inline uint32_t *Counter(int bank, int core, int slot)
{
    return g_dq->vis_mem + (size_t)core * (kStride / 4U) + (size_t)(bank * kBankSlots + slot);
}

static void ClearBankCounters(int bank)
{
    for (int c = 0; c < kCores; ++c)
        memset(Counter(bank, c, 0), 0, (size_t)kBankSlots * sizeof(uint32_t));
}

static CacheEntry *CacheFind(const Key &key)
{
    for (int i = 0; i < kCacheSlots; ++i)
    {
        CacheEntry &e = g_dq->cache[i];
        if (e.valid && KeysEqual(e.key, key))
            return &e;
    }
    return nullptr;
}

static void CacheSet(const Key &key, int visible, uint32_t frame)
{
    CacheEntry *e = CacheFind(key);
    if (!e)
    {
        /* Take a free slot, else evict the oldest result. */
        for (int i = 0; i < kCacheSlots; ++i)
        {
            CacheEntry &c = g_dq->cache[i];
            if (!c.valid)
            {
                e = &c;
                break;
            }
            if (!e || (int32_t)(c.frame - e->frame) < 0)
                e = &c;
        }
        e->valid = 1;
        e->key = key;
        e->frame = frame;
        e->visible = visible ? 1 : 0;
        return;
    }
    if ((int32_t)(frame - e->frame) >= 0)
    {
        e->visible = visible ? 1 : 0;
        e->frame = frame;
    }
}

static int CacheGet(const Key &key)
{
    const CacheEntry *e = CacheFind(key);
    if (!e || (g_dq->frame - e->frame) > kCacheMaxAge)
        return MIKUPAN_GPU_DEPTH_QUERY_PENDING;
    return e->visible ? 1 : 0;
}

static void ReadBank(int bank)
{
    Bank &b = g_dq->banks[bank];
    uint32_t core_sums[kCores] = {};
    uint32_t probe_sums[kDebugProbes] = {};
    int vis_count = 0;
    for (int i = 0; i < b.count; ++i)
    {
        uint32_t sum = 0;
        for (int c = 0; c < kCores; ++c)
        {
            const uint32_t v = *Counter(bank, c, i);
            sum += v;
            core_sums[c] += v;
        }
        if (i < kDebugProbes)
            probe_sums[i] = sum;
        if (sum != 0)
            ++vis_count;
        CacheSet(b.keys[i], sum != 0, b.frame);
    }
    if (!g_dq->logged_first_batch && b.count > 0)
    {
        g_dq->logged_first_batch = true;
        const float (*p)[4] = b.probe_clip;
        MikuPan_DiagLog("[dq] first_batch n=%d vis=%d core_sums=%u,%u,%u,%u "
                        "p0=(%.4f,%.4f,%.6f,%.2f) s0=%u p1=(%.4f,%.4f,%.6f,%.2f) s1=%u ufail=%u",
                        b.count, vis_count,
                        (unsigned)core_sums[0], (unsigned)core_sums[1],
                        (unsigned)core_sums[2], (unsigned)core_sums[3],
                        (double)p[0][0], (double)p[0][1], (double)p[0][2], (double)p[0][3],
                        (unsigned)probe_sums[0],
                        (double)p[1][0], (double)p[1][1], (double)p[1][2], (double)p[1][3],
                        (unsigned)probe_sums[1], (unsigned)g_dq->uniform_failures);
    }
    if (b.diag_count > 0)
    {
        /* Control sums: [0] = DEPTH_FUNC_ALWAYS, [1..] = kLadder. */
        uint32_t diag[kDiagSlots];
        for (int d = 0; d < kDiagSlots; ++d)
        {
            uint32_t sum = 0;
            for (int c = 0; c < kCores; ++c)
                sum += *Counter(bank, c, b.diag_base + d);
            diag[d] = sum;
        }
        /* Samples covered by the self-test probes themselves (point 0 is the
         * near probe, point 1 the far one); -1 when absent from this batch. */
        int st[2] = {-1, -1};
        for (int i = 0; i < b.count; ++i)
        {
            const Key &k = b.keys[i];
            if (k.kind != kSelftestKind || k.point_index < 0 || k.point_index > 1)
                continue;
            uint32_t sum = 0;
            for (int c = 0; c < kCores; ++c)
                sum += *Counter(bank, c, i);
            st[k.point_index] = (int)sum;
        }
        /* A ladder entry counts the samples whose stored depth passed the
         * test against that depth: le<z> > 0 means stored >= z, lt0.0 > 0
         * means stored > 0. */
        MikuPan_DiagLog("[dq] selftest_ladder px=(%.1f,%.1f) near=%d far=%d always=%d "
                        "lt0.0=%d le0.0=%d le0.001=%d le0.5=%d le0.9=%d "
                        "le0.99=%d le0.999=%d le1.0=%d",
                        (double)b.diag_px[0], (double)b.diag_px[1], st[0], st[1],
                        (int)diag[0], (int)diag[1], (int)diag[2], (int)diag[3],
                        (int)diag[4], (int)diag[5], (int)diag[6], (int)diag[7],
                        (int)diag[8]);
        b.diag_count = 0;
    }
}

static void Poll()
{
    if (!g_dq || !g_notif_addr)
        return;
    const uint32_t done = *g_notif_addr;
    for (int i = 0; i < kBanks; ++i)
    {
        Bank &b = g_dq->banks[i];
        if (b.state != BANK_PENDING)
            continue;
        if ((int32_t)(done - b.seq) >= 0)
        {
            ReadBank(i);
            b.state = BANK_FREE;
            b.count = 0;
        }
        else if (g_dq->frame - b.frame > kPendingTimeoutFrames)
        {
            /* The scene carrying this batch has long retired; a missing
             * notification must not lock the bank forever. Drop the batch. */
            MikuPan_DiagLog("GXM dq: bank %d timed out (seq=%u done=%u), dropping %d results",
                            i, (unsigned)b.seq, (unsigned)done, b.count);
            b.state = BANK_FREE;
            b.count = 0;
        }
    }
}

/* Runs from MikuPan_GPUInit after the context exists and before any scene. */
static bool Init()
{
    if (!g_ctx)
        return false;
    g_dq = (State *)calloc(1, sizeof(State));
    if (!g_dq)
        return false;
    g_dq->cur_bank = -1;
    g_dq->vis_mem = (uint32_t *)g_lpddr_heap.Alloc(kBufferBytes, 4096U);
    if (!g_dq->vis_mem)
    {
        MikuPan_DiagLog("GXM dq: visibility buffer alloc failed, depth queries disabled");
        free(g_dq);
        g_dq = nullptr;
        return false;
    }
    memset(g_dq->vis_mem, 0, kBufferBytes);
    volatile unsigned int *region = sceGxmGetNotificationRegion();
    const int rc = region ? sceGxmSetVisibilityBuffer(g_ctx, g_dq->vis_mem, kStride) : -1;
    MikuPan_DiagLog("GXM dq: visibility buffer %p stride=%u rc=0x%08x",
                    (void *)g_dq->vis_mem, kStride, (unsigned)rc);
    if (rc != 0)
    {
        g_lpddr_heap.Free(g_dq->vis_mem);
        free(g_dq);
        g_dq = nullptr;
        return false;
    }
    g_notif_addr = region + kNotifSlot;
    *g_notif_addr = 0;
    g_armed = false;
    return true;
}

static void Shutdown()
{
    if (g_dq)
    {
        if (g_dq->vis_mem)
            g_lpddr_heap.Free(g_dq->vis_mem);
        free(g_dq);
        g_dq = nullptr;
    }
    g_notif_addr = nullptr;
    g_armed = false;
    g_arm_notif = {};
}

/* Frame start: retire the previous bank, harvest finished banks, and zero
 * the indices of a free bank for this frame's draws. */
static void BeginFrame()
{
    if (!g_dq || !g_ctx)
        return;
    ++g_dq->frame;
    if (g_dq->cur_bank >= 0)
    {
        Bank &cur = g_dq->banks[g_dq->cur_bank];
        if (cur.count > 0)
        {
            cur.state = BANK_PENDING;
            g_dq->cur_bank = -1;
        }
    }
    Poll();
    if (g_dq->cur_bank >= 0)
        return;   /* unused bank stays bound and is still zero */
    for (int i = 0; i < kBanks; ++i)
    {
        Bank &b = g_dq->banks[i];
        if (b.state != BANK_FREE)
            continue;
        ClearBankCounters(i);
        b.count = 0;
        b.diag_count = 0;
        b.seq = 0;
        b.state = BANK_BOUND;
        g_dq->cur_bank = i;
        return;
    }
    /* All banks in flight: no queries this frame, requests stay PENDING. */
}

static inline bool HasPendingWork()
{
    return g_dq && g_dq->request_count > 0;
}

static inline bool HasWork()
{
    return HasPendingWork() && g_dq->cur_bank >= 0 &&
           g_dq->banks[g_dq->cur_bank].count < kKeySlots &&
           !MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_DQ);
}

static void SnapshotSceneViewport()
{
    if (!g_dq || g_target != MIKUPAN_GPU_TARGET_SCENE)
        return;
    memcpy(g_dq->scene_vp, g_viewport, sizeof(g_dq->scene_vp));
    g_dq->scene_vp_valid = true;
}

/* One probe quad through clear_v/clear_f. clear_v writes (x, y, uClearZ, 1),
 * so depth = uClearZ with the [0, 1] viewport depth range set by Submit. */
static void DrawProbeQuad(const void *verts, float depth,
                          const SceGxmProgramParameter *p_z,
                          const SceGxmProgramParameter *p_color)
{
    sceGxmSetVertexStream(g_ctx, 0, verts);
    void *vbuf = nullptr;
    if (sceGxmReserveVertexDefaultUniformBuffer(g_ctx, &vbuf) == 0 && vbuf)
        sceGxmSetUniformDataF(vbuf, p_z, 0, 1, &depth);
    else
        ++g_dq->uniform_failures;
    void *fbuf = nullptr;
    if (p_color && sceGxmReserveFragmentDefaultUniformBuffer(g_ctx, &fbuf) == 0 && fbuf)
    {
        const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        sceGxmSetUniformDataF(fbuf, p_color, 0, 4, zero);
    }
    else if (p_color)
        ++g_dq->uniform_failures;
    DrawGxm(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_clear_quad_idx, 6);
}

/* Draws every queued point into the bound bank. Requires an open scene on the
 * scene target with depth. Arms the fragment notification for the next
 * sceGxmEndScene issued by MikuPan_GPUFlushRenderPass. */
static void Submit()
{
    if (!HasWork() || !g_in_scene || !g_ctx || !g_clear_quad_idx ||
        g_target != MIKUPAN_GPU_TARGET_SCENE || !g_target_has_depth ||
        g_scene_w <= 0 || g_scene_h <= 0)
        return;
    const int bank = g_dq->cur_bank;
    Bank &b = g_dq->banks[bank];
    const int room = kKeySlots - b.count;
    if (room <= 0)
        return;

    SceGxmVertexProgram *vp = GetOrCreateVertexProgram(VS_CLEAR, kClearPipelineSlot);
    SceGxmFragmentProgram *fp = GetOrCreateFragmentProgram(FS_CLEAR, VS_CLEAR, 1, kGxmBlendKeepDst,
                                                           SCE_GXM_COLOR_MASK_ALL, g_target_is_r8);
    const SceGxmProgramParameter *p_z =
        sceGxmProgramFindParameterByName(g_vs_progs[VS_CLEAR].program, "uClearZ");
    const SceGxmProgramParameter *p_color =
        sceGxmProgramFindParameterByName(g_fs_progs[FS_CLEAR].program, "uClearColor");
    if (!vp || !fp || !p_z)
        return;

    const int todo = (g_dq->request_count < room) ? g_dq->request_count : room;
    /* The first self-test batch also carries the control draws (one extra
     * quad, reserved while they are still owed). */
    const bool want_diag = !g_dq->diag_submitted;
    const int quads = todo + (want_diag ? 1 : 0);
    uint8_t *verts = (uint8_t *)AllocRing((size_t)quads * kQuadBytes, 16U);
    if (!verts)
        return;
    float diag_q[2] = {0.0f, 0.0f};    /* NDC centre of the control quad */
    float diag_px[2] = {0.0f, 0.0f};
    bool diag_pos_set = false;          /* a self-test probe was drawn */

    /* Physical viewport of the 3D scene, same mapping as ApplyViewportAndClip. */
    const float sw = (float)g_scene_w;
    const float sh = (float)g_scene_h;
    float sx = 1.0f, sy = 1.0f;
    if (g_logical_scene_w > 0 && g_logical_scene_h > 0)
    {
        sx = sw / (float)g_logical_scene_w;
        sy = sh / (float)g_logical_scene_h;
    }
    float vx = 0.0f, vy = 0.0f, vw = sw, vh = sh;
    if (g_dq->scene_vp_valid && g_dq->scene_vp[2] > 0 && g_dq->scene_vp[3] > 0)
    {
        vx = (float)g_dq->scene_vp[0] * sx;
        vy = (float)g_dq->scene_vp[1] * sy;
        vw = (float)g_dq->scene_vp[2] * sx;
        vh = (float)g_dq->scene_vp[3] * sy;
    }

    /* Quads are emitted in full-target NDC; restore the caller's viewport after. */
    sceGxmSetViewport(g_ctx, 0.5f * sw, 0.5f * sw, 0.5f * sh, -0.5f * sh, 0.0f, 1.0f);
    sceGxmSetRegionClip(g_ctx, SCE_GXM_REGION_CLIP_OUTSIDE,
                        0, 0, (unsigned int)(g_scene_w - 1), (unsigned int)(g_scene_h - 1));
    /* The probe pipeline below sets GXM state directly. */
    InvalidateDrawCache();
    sceGxmSetCullMode(g_ctx, SCE_GXM_CULL_NONE);
    sceGxmSetTwoSidedEnable(g_ctx, SCE_GXM_TWO_SIDED_DISABLED);
    sceGxmSetFrontPolygonMode(g_ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    sceGxmSetBackPolygonMode(g_ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    sceGxmSetFrontDepthFunc(g_ctx, DepthFuncFromGL(GL_LEQUAL));
    sceGxmSetBackDepthFunc(g_ctx, DepthFuncFromGL(GL_LEQUAL));
    sceGxmSetFrontDepthWriteEnable(g_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(g_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontDepthBias(g_ctx, 0, 0);
    sceGxmSetBackDepthBias(g_ctx, 0, 0);
    sceGxmSetVertexProgram(g_ctx, vp);
    sceGxmSetFragmentProgram(g_ctx, fp);
    sceGxmSetFrontVisibilityTestOp(g_ctx, SCE_GXM_VISIBILITY_TEST_OP_INCREMENT);
    sceGxmSetBackVisibilityTestOp(g_ctx, SCE_GXM_VISIBILITY_TEST_OP_INCREMENT);

    const float *view = (const float *)WorldView;
    const float *proj = (const float *)projection;
    /* Half extent of one pixel in NDC: the quad spans [c-1, c+1] pixels around
     * the pixel centre c, so it covers sample points under either sampling
     * convention (integer or half-integer pixel centres). */
    const float half_ndc_x = 2.0f / sw;
    const float half_ndc_y = 2.0f / sh;
    const uint32_t frame = g_dq->frame;
    bool vis_enabled = false;
    int drawn = 0;

    for (int r = 0; r < todo; ++r)
    {
        const Request &req = g_dq->requests[r];
        float v[4];
        float c[4];
        for (int row = 0; row < 4; ++row)
            v[row] = view[row] * req.pos[0] + view[4 + row] * req.pos[1] +
                     view[8 + row] * req.pos[2] + view[12 + row] * 1.0f;
        for (int row = 0; row < 4; ++row)
            c[row] = proj[row] * v[0] + proj[4 + row] * v[1] +
                     proj[8 + row] * v[2] + proj[12 + row] * v[3];
        if (c[3] <= 1e-5f)
        {
            CacheSet(req.key, 0, frame);
            continue;
        }
        const float inv_w = 1.0f / c[3];
        const float nx = c[0] * inv_w;
        const float ny = c[1] * inv_w;
        const float nz = c[2] * inv_w;
        const float px = vx + 0.5f * vw + nx * 0.5f * vw;
        const float py = vy + 0.5f * vh - ny * 0.5f * vh;   /* viewport Y flip */
        if (!(px >= 0.0f && px < sw && py >= 0.0f && py < sh) || !(nz >= -1.0f && nz <= 1.0f))
        {
            CacheSet(req.key, 0, frame);
            continue;
        }
        if (!g_pipeline.finder.probe(px,py)) continue;
        /* Pixel centre in full-target NDC (inverse of the viewport set above). */
        const float cx = floorf(px) + 0.5f;
        const float cy = floorf(py) + 0.5f;
        const float qx = cx / (0.5f * sw) - 1.0f;
        const float qy = 1.0f - cy / (0.5f * sh);
        /* Same depth mapping as the mesh shaders: z' = z * 0.5 + w * 0.5. */
        const float depth = nz * 0.5f + 0.5f;

        float *q = (float *)(verts + (size_t)drawn * kQuadBytes);
        q[0] = qx - half_ndc_x; q[1] = qy - half_ndc_y;
        q[2] = qx + half_ndc_x; q[3] = qy - half_ndc_y;
        q[4] = qx + half_ndc_x; q[5] = qy + half_ndc_y;
        q[6] = qx - half_ndc_x; q[7] = qy + half_ndc_y;

        if (want_diag && !diag_pos_set && req.key.kind == kSelftestKind)
        {
            diag_q[0] = qx;
            diag_q[1] = qy;
            diag_px[0] = cx;
            diag_px[1] = cy;
            diag_pos_set = true;
        }
        const int slot = b.count;
        if (slot < kDebugProbes)
        {
            b.probe_clip[slot][0] = nx;
            b.probe_clip[slot][1] = ny;
            b.probe_clip[slot][2] = nz;
            b.probe_clip[slot][3] = c[3];
        }
        b.keys[b.count++] = req.key;
        const unsigned int index = (unsigned int)(bank * kBankSlots + slot);
        sceGxmSetFrontVisibilityTestIndex(g_ctx, index);
        sceGxmSetBackVisibilityTestIndex(g_ctx, index);
        if (!vis_enabled)
        {
            sceGxmSetFrontVisibilityTestEnable(g_ctx, SCE_GXM_VISIBILITY_TEST_ENABLED);
            sceGxmSetBackVisibilityTestEnable(g_ctx, SCE_GXM_VISIBILITY_TEST_ENABLED);
            vis_enabled = true;
        }
        DrawProbeQuad(q, depth, p_z, p_color);
        ++drawn;
    }

    /* Control draws, once, on the first batch that drew a self-test probe.
     * They reuse the probe pipeline and pixel so the only variable is the
     * depth test. */
    if (diag_pos_set)
    {
        float *q = (float *)(verts + (size_t)drawn * kQuadBytes);
        q[0] = diag_q[0] - half_ndc_x; q[1] = diag_q[1] - half_ndc_y;
        q[2] = diag_q[0] + half_ndc_x; q[3] = diag_q[1] - half_ndc_y;
        q[4] = diag_q[0] + half_ndc_x; q[5] = diag_q[1] + half_ndc_y;
        q[6] = diag_q[0] - half_ndc_x; q[7] = diag_q[1] + half_ndc_y;
        b.diag_base = kKeySlots;
        b.diag_px[0] = diag_px[0];
        b.diag_px[1] = diag_px[1];
        for (int d = 0; d < kDiagSlots; ++d)
        {
            const unsigned int index = (unsigned int)(bank * kBankSlots + b.diag_base + d);
            const SceGxmDepthFunc func = (d == 0) ? SCE_GXM_DEPTH_FUNC_ALWAYS : kLadder[d - 1].func;
            const float z = (d == 0) ? 0.5f : kLadder[d - 1].depth;
            sceGxmSetFrontDepthFunc(g_ctx, func);
            sceGxmSetBackDepthFunc(g_ctx, func);
            sceGxmSetFrontVisibilityTestIndex(g_ctx, index);
            sceGxmSetBackVisibilityTestIndex(g_ctx, index);
            DrawProbeQuad(q, z, p_z, p_color);
        }
        b.diag_count = kDiagSlots;
        g_dq->diag_submitted = true;
    }

    if (vis_enabled)
    {
        sceGxmSetFrontVisibilityTestEnable(g_ctx, SCE_GXM_VISIBILITY_TEST_DISABLED);
        sceGxmSetBackVisibilityTestEnable(g_ctx, SCE_GXM_VISIBILITY_TEST_DISABLED);
    }

    /* Drop the processed requests, keep any that did not fit in this bank. */
    const int left = g_dq->request_count - todo;
    if (left > 0)
        memmove(&g_dq->requests[0], &g_dq->requests[todo], (size_t)left * sizeof(Request));
    g_dq->request_count = left;

    if (drawn > 0)
    {
        b.frame = frame;
        b.seq = ++g_dq->seq;
        if (b.seq == 0)   /* skip 0, the reset value of the notification word */
            b.seq = ++g_dq->seq;
        g_arm_notif.address = g_notif_addr;
        g_arm_notif.value = b.seq;
        g_armed = true;
    }
    ApplyViewportAndClip();
}
} /* namespace dq */

static constexpr size_t kGrainBytes = 128 * 128 * 4;

static void ReleaseGrainRing()
{
    if (g_pipeline.grain)
        g_textures[g_pipeline.grain] = {};
    FreeUnusedGpuMem(g_pipeline.pixels, g_pipeline.cdram);
    // Clear large caches in place, without a temporary on the Vita stack.
    using Storage = std::remove_reference_t<decltype(g_pipeline)>;
    g_pipeline.~Storage();
    new (&g_pipeline) Storage{};
}

// Optional, acquired last. A single block owns all five swizzled images.
// Only the descriptor is shared: GXM copies it when binding each draw.
static void InitGrainRing()
{
    auto &p = g_pipeline;
    p.pixels = static_cast<uint8_t *>(AllocGpuMem(kRingSlots*kGrainBytes, true, 64, &p.cdram));
    if (!p.pixels) return;
    p.grain = AllocTextureSlot();
    if (p.grain)
    {
        auto &t = g_textures[p.grain];
        t.width = t.height = t.stride_px = 128;
        t.byte_stride = 512;
        t.alloc_bytes = kGrainBytes;
        t.repeat = t.is_swizzled = true;
        t.is_cdram = p.cdram;
        t.data = p.pixels;
        if (!sceGxmTextureInitSwizzled(&t.gxm_tex, t.data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 128, 128, 0) &&
            !sceGxmTextureSetUAddrMode(&t.gxm_tex, SCE_GXM_TEXTURE_ADDR_REPEAT) &&
            !sceGxmTextureSetVAddrMode(&t.gxm_tex, SCE_GXM_TEXTURE_ADDR_REPEAT) &&
            !sceGxmTextureSetMinFilter(&t.gxm_tex, SCE_GXM_TEXTURE_FILTER_LINEAR) &&
            !sceGxmTextureSetMagFilter(&t.gxm_tex, SCE_GXM_TEXTURE_FILTER_LINEAR))
            return;
        --g_live_textures;
    }
    ReleaseGrainRing();
}

template <typename T>
static void ReleaseMappedBlock(SceUID &uid, T *&ptr, int (*unmap)(void *) = sceGxmUnmapMemory)
{
    if (ptr)
        unmap(ptr);
    if (uid >= 0)
        sceKernelFreeMemBlock(uid);
    ptr = nullptr;
    uid = -1;
}

/* Paired with a successful sceGxmInitialize, even when no context exists yet.
 * The normal shutdown path drains the GPU and releases runtime objects first. */
static void ReleaseGxmResources()
{
    ReleaseGrainRing();
    if (g_white_tex_id)
        g_textures[g_white_tex_id] = TextureEntry{};
    g_white_tex_id = 0;
    g_live_textures = 0;
    g_photo_notif_addr = nullptr;
    g_photo_notif_serial = 0;
    dq::Shutdown();

    /* The heaps own the storage for the white texture and shared streams. */
    g_clear_quad_idx = nullptr;
    g_clear_quad_verts = nullptr;
    g_zero_stream = nullptr;
    g_seq_indices = nullptr;
    ReleaseMappedBlock(g_uni_ring_uid, g_uni_ring_base);
    g_uni_ring_offset = 0;
    g_uni_ring_frame = 0xFFFFFFFFu;
    g_lpddr_heap.Shutdown();
    g_lpddr_heap = {};
    g_cdram_heap.Shutdown();
    g_cdram_heap = {};
    ReleaseMappedBlock(g_ring_uid, g_ring_base);
    g_ring_offset = 0;

    for (int i = kDispBuffers - 1; i >= 0; --i)
    {
        if (g_disp_syncs[i])
            sceGxmSyncObjectDestroy(g_disp_syncs[i]);
        g_disp_syncs[i] = nullptr;
        g_disp_surfaces[i] = {};
        ReleaseMappedBlock(g_disp_uids[i], g_disp_ptrs[i]);
    }
    g_front_idx = 0;
    g_back_idx = 1;
    g_frame_index = 0;
    g_frame_draw_start = 0;
    g_window_sync_used_this_frame = false;
    if (g_window_rt)
        sceGxmDestroyRenderTarget(g_window_rt);
    g_window_rt = nullptr;

    if (g_patcher)
        sceGxmShaderPatcherDestroy(g_patcher);
    g_patcher = nullptr;
    ReleaseMappedBlock(g_patcher_fusse_uid, g_patcher_fusse_ptr, sceGxmUnmapFragmentUsseMemory);
    ReleaseMappedBlock(g_patcher_vusse_uid, g_patcher_vusse_ptr, sceGxmUnmapVertexUsseMemory);
    ReleaseMappedBlock(g_patcher_buf_uid, g_patcher_buf_ptr);

    if (g_ctx)
        sceGxmDestroyContext(g_ctx);
    g_ctx = nullptr;
    ReleaseMappedBlock(g_frag_usse_uid, g_frag_usse_ptr, sceGxmUnmapFragmentUsseMemory);
    ReleaseMappedBlock(g_frag_ring_uid, g_frag_ring_ptr);
    ReleaseMappedBlock(g_vertex_ring_uid, g_vertex_ring_ptr);
    ReleaseMappedBlock(g_vdm_uid, g_vdm_ptr);
    free(g_ctx_host_mem);
    g_ctx_host_mem = nullptr;
    sceGxmTerminate();
    g_gxm_inited = false;
}

static int FailGxmInit(const char *stage, int rc = -1, int display = -1)
{
    if (display >= 0)
        MikuPan_DiagLog("GXM: %s[%d] failed: 0x%08x", stage, display, (unsigned)rc);
    else
        MikuPan_DiagLog("GXM: %s failed: 0x%08x", stage, (unsigned)rc);
    ReleaseGxmResources();
    return 0;
}

int MikuPan_GPUInit(SDL_Window *window, int vsync, int hdr_enabled,
                    const char *gpu_driver, int gpu_debug)
{
    (void)window;
    (void)hdr_enabled;
    (void)gpu_driver;
    (void)gpu_debug;
    if (g_gxm_inited)
        return 1;

    g_vsync = vsync ? 1 : 0;
    g_skip_draw = false;
    g_present_interval = 1;
    g_adaptive.reset();
    g_flips_pending.store(0, std::memory_order_relaxed);
    g_backoff_requested.store(0, std::memory_order_relaxed);
    g_backoff_recovered.store(0, std::memory_order_relaxed);
    g_late_flips.store(0, std::memory_order_relaxed);
    g_full_speed_backoff = 0;
    g_backoff_length = 0;
    g_backoff_next = kBackoffStart;
    g_backoff_room = -1;
    g_backoff_epoch = 1;
    g_full_speed_enabled = false;
    g_full_speed_retry = false;
    g_gate_timeout_logged = false;
    g_frame_begin_ticks = 0;
    g_have_flip_vcount = false;
    g_have_trace_vcount = false;
    g_flip_resume_epoch = MikuPan_PowerGetResumeEpoch();
    g_flip_backoff_epoch = 0;
    ResetVcountWindow();
    g_last_frame_draws = 0;
#ifdef MIKUPAN_VITA_PERF_PROFILE
    constexpr int draw_timers = 1;
#else
    constexpr int draw_timers = 0;
#endif
    MikuPan_DiagLog("GXM: init vcount=%d draw_timers=%d", sceDisplayGetVcount(), draw_timers);
    g_uniforms.uParams0[2] = 1.0f; /* uBrightness */
    g_uniforms.uParams0[3] = 1.0f; /* uGamma */
    g_uniforms.uParams1[2] = 1.0f; /* uContrast */
    /* CPU skinning (sgsu.cpp) until MikuPan_InitShaders has proved that the
     * vertex-stage skinning programs load, reflect uBoneRows and accept a
     * full-length uniform write.
     * Safe default until MikuPan_UiSettingsInit() applies renderer.vita_shadows.
     * Mode 0 is OFF; modes 1 and 2 keep only Miku's pre-scene shadow map. */
    MikuPan_SetGpuSkinningEnabled(0);
    MikuPan_SetGpuWeightedSkinningEnabled(0);
    MikuPan_SetShadowMode(MIKUPAN_SHADOW_MODE_OFF);
    MikuPan_DiagLogMemoryAndClocks("gxm_before_init");

    SceGxmInitializeParams init_params;
    memset(&init_params, 0, sizeof(init_params));
    init_params.flags = 0;
    init_params.displayQueueMaxPendingCount = kDispBuffers - 1;
    init_params.displayQueueCallback = GxmDisplayCallback;
    init_params.displayQueueCallbackDataSize = sizeof(GxmDisplayData);
    init_params.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    int rc = sceGxmInitialize(&init_params);
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: sceGxmInitialize failed: 0x%08x", (unsigned)rc);
        return 0;
    }

    g_ctx_host_mem = malloc(512 * 1024);
    if (!g_ctx_host_mem)
        return FailGxmInit("context host memory");
    g_vdm_uid = AllocMappedBlock("ffv_vdm", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                 256 * 1024, SCE_GXM_MEMORY_ATTRIB_READ, &g_vdm_ptr);
    if (g_vdm_uid < 0)
        return FailGxmInit("ffv_vdm", g_vdm_uid);
    g_vertex_ring_uid = AllocMappedBlock("ffv_vring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                         4 * 1024 * 1024, SCE_GXM_MEMORY_ATTRIB_READ, &g_vertex_ring_ptr);
    if (g_vertex_ring_uid < 0)
        return FailGxmInit("ffv_vring", g_vertex_ring_uid);
    g_frag_ring_uid = AllocMappedBlock("ffv_fring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                       1 * 1024 * 1024, SCE_GXM_MEMORY_ATTRIB_READ, &g_frag_ring_ptr);
    if (g_frag_ring_uid < 0)
        return FailGxmInit("ffv_fring", g_frag_ring_uid);
    unsigned int fusse_off = 0;
    g_frag_usse_uid = AllocFragmentUsseBlock("ffv_fusse", 1 * 1024 * 1024, &g_frag_usse_ptr, &fusse_off);
    if (g_frag_usse_uid < 0)
        return FailGxmInit("ffv_fusse", g_frag_usse_uid);

    SceGxmContextParams cp;
    memset(&cp, 0, sizeof(cp));
    cp.hostMem = g_ctx_host_mem;
    cp.hostMemSize = 512 * 1024;
    cp.vdmRingBufferMem = g_vdm_ptr;
    cp.vdmRingBufferMemSize = 256 * 1024;
    cp.vertexRingBufferMem = g_vertex_ring_ptr;
    cp.vertexRingBufferMemSize = 4 * 1024 * 1024;
    cp.fragmentRingBufferMem = g_frag_ring_ptr;
    cp.fragmentRingBufferMemSize = 1 * 1024 * 1024;
    cp.fragmentUsseRingBufferMem = g_frag_usse_ptr;
    cp.fragmentUsseRingBufferMemSize = 1 * 1024 * 1024;
    cp.fragmentUsseRingBufferOffset = fusse_off;

    rc = sceGxmCreateContext(&cp, &g_ctx);
    if (rc != 0 || !g_ctx)
    {
        g_ctx = nullptr;
        return FailGxmInit("sceGxmCreateContext", rc);
    }

    /* Shader patcher */
    unsigned int p_vusse_off = 0, p_fusse_off = 0;
    g_patcher_buf_uid = AllocMappedBlock("ffv_pbuf", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                         2 * 1024 * 1024,
                                         (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE),
                                         &g_patcher_buf_ptr);
    if (g_patcher_buf_uid < 0)
        return FailGxmInit("ffv_pbuf", g_patcher_buf_uid);
    g_patcher_vusse_uid = AllocVertexUsseBlock("ffv_pvusse", 256 * 1024, &g_patcher_vusse_ptr, &p_vusse_off);
    if (g_patcher_vusse_uid < 0)
        return FailGxmInit("ffv_pvusse", g_patcher_vusse_uid);
    g_patcher_fusse_uid = AllocFragmentUsseBlock("ffv_pfusse", 256 * 1024, &g_patcher_fusse_ptr, &p_fusse_off);
    if (g_patcher_fusse_uid < 0)
        return FailGxmInit("ffv_pfusse", g_patcher_fusse_uid);

    SceGxmShaderPatcherParams pp;
    memset(&pp, 0, sizeof(pp));
    pp.hostAllocCallback = PatcherHostAlloc;
    pp.hostFreeCallback = PatcherHostFree;
    pp.bufferMem = g_patcher_buf_ptr;
    pp.bufferMemSize = 2 * 1024 * 1024;
    pp.vertexUsseMem = g_patcher_vusse_ptr;
    pp.vertexUsseMemSize = 256 * 1024;
    pp.vertexUsseOffset = p_vusse_off;
    pp.fragmentUsseMem = g_patcher_fusse_ptr;
    pp.fragmentUsseMemSize = 256 * 1024;
    pp.fragmentUsseOffset = p_fusse_off;
    rc = sceGxmShaderPatcherCreate(&pp, &g_patcher);
    if (rc != 0 || !g_patcher)
    {
        g_patcher = nullptr;
        return FailGxmInit("sceGxmShaderPatcherCreate", rc);
    }

    /* Window render target + 3 display buffers in CDRAM */
    SceGxmRenderTargetParams wrt;
    memset(&wrt, 0, sizeof(wrt));
    wrt.width = kDispW;
    wrt.height = kDispH;
    wrt.scenesPerFrame = 4;
    wrt.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    wrt.driverMemBlock = -1;
    rc = sceGxmCreateRenderTarget(&wrt, &g_window_rt);
    if (rc != 0 || !g_window_rt)
    {
        g_window_rt = nullptr;
        return FailGxmInit("CreateRenderTarget(window)", rc);
    }

    const size_t disp_bytes = (size_t)kDispStride * kDispH * 4U;
    for (int i = 0; i < kDispBuffers; ++i)
    {
        g_disp_uids[i] = AllocMappedBlock("ffv_disp", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                                          disp_bytes,
                                          (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE),
                                          &g_disp_ptrs[i]);
        if (g_disp_uids[i] < 0)
            return FailGxmInit("ffv_disp", g_disp_uids[i], i);
        memset(g_disp_ptrs[i], 0, disp_bytes);
        rc = sceGxmColorSurfaceInit(&g_disp_surfaces[i],
                                    SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                                    SCE_GXM_COLOR_SURFACE_LINEAR,
                                    SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                    SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
                                    kDispW, kDispH, kDispStride, g_disp_ptrs[i]);
        if (rc != 0)
            return FailGxmInit("sceGxmColorSurfaceInit", rc, i);
        rc = sceGxmSyncObjectCreate(&g_disp_syncs[i]);
        if (rc != 0 || !g_disp_syncs[i])
        {
            g_disp_syncs[i] = nullptr;
            return FailGxmInit("sceGxmSyncObjectCreate", rc, i);
        }
    }

    /* Dynamic scratch ring (12 MiB uncached write-combining LPDDR so ARM writes are
     * immediately coherent with SGX543 without stale L1/L2 cache lines!) + persistent pools. */
    void *ring_ptr = nullptr;
    g_ring_uid = AllocMappedBlock("ffv_ring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                  kRingSlots * kRingSliceBytes,
                                  SCE_GXM_MEMORY_ATTRIB_READ, &ring_ptr);
    if (g_ring_uid < 0)
        return FailGxmInit("ffv_ring", g_ring_uid);
    g_ring_base = (uint8_t *)ring_ptr;

    if (!g_cdram_heap.Init("ffv_cdram_pool", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                           60U * 1024U * 1024U,
                           (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE)))
    {
        MikuPan_DiagLog("GXM: 60 MiB CDRAM pool failed, retrying 40 MiB");
        if (!g_cdram_heap.Init("ffv_cdram_pool", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                               40U * 1024U * 1024U,
                               (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE)))
            return FailGxmInit("40 MiB CDRAM pool");
    }
    if (!g_lpddr_heap.Init("ffv_lpddr_pool", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                           28U * 1024U * 1024U,
                           (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE)))
        return FailGxmInit("ffv_lpddr_pool");

    /* Per-frame ring for default uniform buffer copies (see UniCommit). Without
     * it every draw falls back to the libgxm uniform reserve. */
    {
        void *uni_ptr = nullptr;
        g_uni_ring_uid = AllocMappedBlock("ffv_uniring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                          kRingSlots * kUniRingSliceBytes,
                                          SCE_GXM_MEMORY_ATTRIB_READ, &uni_ptr);
        if (g_uni_ring_uid >= 0)
            g_uni_ring_base = (uint8_t *)uni_ptr;
        else
        {
            g_uni_ring_uid = -1;
            g_uni_ring_base = nullptr;
            MikuPan_DiagLog("GXM: uniform ring allocation failed, using reserve path");
        }
        g_uni_ring_offset = 0;
        g_uni_ring_frame = 0xFFFFFFFFu;
    }

    /* Sequential U16 index table + zero stream fallback + clear quad */
    g_seq_indices = (uint16_t *)g_lpddr_heap.Alloc(65536U * sizeof(uint16_t), 64U);
    if (!g_seq_indices)
        return FailGxmInit("sequential indices");
    for (uint32_t i = 0; i < 65536U; ++i)
        g_seq_indices[i] = (uint16_t)i;
    g_zero_stream = g_lpddr_heap.Alloc(512U * 1024U, 64U);
    if (!g_zero_stream)
        return FailGxmInit("zero stream");
    memset(g_zero_stream, 0, 512U * 1024U);

    g_clear_quad_verts = (float *)g_lpddr_heap.Alloc(4 * 2 * sizeof(float), 16U);
    if (!g_clear_quad_verts)
        return FailGxmInit("clear quad vertices");
    static const float kQuad[8] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f};
    memcpy(g_clear_quad_verts, kQuad, sizeof(kQuad));
    g_clear_quad_idx = (uint16_t *)g_lpddr_heap.Alloc(6 * sizeof(uint16_t), 16U);
    if (!g_clear_quad_idx)
        return FailGxmInit("clear quad indices");
    static const uint16_t kQIdx[6] = {0, 1, 2, 0, 2, 3};
    memcpy(g_clear_quad_idx, kQIdx, sizeof(kQIdx));

    dq::Init();
    if (volatile unsigned int *region = sceGxmGetNotificationRegion())
    {
        g_photo_notif_addr = region + kPhotoNotifSlot;
        *g_photo_notif_addr = 0;
        g_photo_notif_serial = 0;
    }

    g_live_textures = 0;
    g_next_proactive_evict_frame = 0;
    g_movie_yuv_ring = MovieYuvRing{};

    /* 1x1 white fallback texture */
    static const uint32_t kWhitePx = 0xFFFFFFFFu;
    g_white_tex_id = MikuPan_GPUCreateTextureRGBA8(1, 1, &kWhitePx, 4, 0, 0);
    /* CreateTextureInternal can return a slot even if TextureInit failed.
     * For this static upload static_rgba also confirms a valid descriptor. */
    if (!g_white_tex_id || !g_textures[g_white_tex_id].static_rgba)
        return FailGxmInit("white fallback texture");

    InitGrainRing();
    g_gxm_inited = true;
    MikuPan_DiagLogMemoryAndClocks("gxm_after_init");
    MikuPan_GxmLogHeaps("gxm_after_init");
    return 1;
}

void MikuPan_GPUShutdown(void)
{
    g_baked_lights_valid = false;
    g_lights_exposed = false;
    ResetDeferredSceneClear();
    memset(g_buffer_gray_color, 0, sizeof(g_buffer_gray_color));
    if (!g_gxm_inited)
        return;
    MikuPan_GPUFlushRenderPass();
    TimedGxmFinish(__func__, false);
    sceGxmDisplayQueueFinish();
    StopTraceGpu();
    g_preview_readback = {};
    g_fade_readback = {};
    g_composition_serial = 0;

    DropAllMonoCopies();
    g_opaque_grid = {};
    if (g_grid_indices.owner && g_buffer_data[g_grid_indices.owner] == g_grid_indices.ptr)
        g_buffer_data[g_grid_indices.owner] = nullptr;
    g_grid_indices.release();
    for (int i = 0; i < kRingSlots; ++i)
        FlushDeferredFrees((uint32_t)i);

    g_cached_spots_valid = false;

    for (unsigned int i = 1; i < kMaxTextures; ++i)
    {
        if (g_textures[i].used && g_textures[i].rt)
        {
            sceGxmDestroyRenderTarget(g_textures[i].rt);
            g_textures[i].rt = nullptr;
        }
        g_textures[i].used = false;
    }
    g_live_textures = 0;
    g_next_proactive_evict_frame = 0;
    g_movie_yuv_ring = MovieYuvRing{};

    for (auto &e : g_fp_cache)
        if (e.fp)
            sceGxmShaderPatcherReleaseFragmentProgram(g_patcher, e.fp);
    g_fp_cache.clear();
    memset(g_fp_hash, 0, sizeof(g_fp_hash));
    memset(g_rgba_fp, 0, sizeof(g_rgba_fp));
    g_fp_mru = nullptr;

    for (int v = 0; v < VS_COUNT; ++v)
        for (int p = 0; p <= kClearPipelineSlot; ++p)
            if (g_vp_cache[v][p])
            {
                sceGxmShaderPatcherReleaseVertexProgram(g_patcher, g_vp_cache[v][p]);
                g_vp_cache[v][p] = nullptr;
            }

    for (int i = 0; i < VS_COUNT; ++i)
        FreeUniformImage(g_vs_uni[i]);
    for (int i = 0; i < kFsLayouts; ++i)
        FreeUniformImage(g_fs_uni[i]);
    InvalidateDrawCache();

    for (int i = 0; i < VS_COUNT; ++i)
    {
        if (g_vs_progs[i].patcher_id)
            sceGxmShaderPatcherUnregisterProgram(g_patcher, g_vs_progs[i].patcher_id);
        free(g_vs_progs[i].raw_bytes);
        g_vs_progs[i] = LoadedProgram{};
    }
    for (int i = 0; i < FS_COUNT; ++i)
    {
        if (g_fs_progs[i].patcher_id)
            sceGxmShaderPatcherUnregisterProgram(g_patcher, g_fs_progs[i].patcher_id);
        free(g_fs_progs[i].raw_bytes);
        g_fs_progs[i] = LoadedProgram{};
    }
    g_shaders_loaded = false;

    ReleaseGxmResources();
}

/* sceGxmFinish on a runtime path: counted and timed for the perf line. */
static void TimedGxmFinish(const char *site, bool runtime)
{
    // Title dialog and shutdown waits stay outside gameplay perf totals.
    if (!runtime && !PipelineMarkers()) {
        sceGxmFinish(g_ctx);
        return;
    }
    const uint64_t t0 = SDL_GetPerformanceCounter();
    sceGxmFinish(g_ctx);
    const uint64_t t1 = SDL_GetPerformanceCounter();
    if (runtime) {
        ++g_perf.gpu_finishes;
        PerfAddTicks(g_perf.gpu_finish_ticks, t0, t1);
    }
    if (PipelineMarkers()) {
        const auto freq=SDL_GetPerformanceFrequency();
        MikuPan_DiagLogDeferred("perf [DIAG] frame=%u finish_site=%s finish_ms=%.3f",
            (unsigned)g_frame_index,site,freq && t1>=t0 ? 1000.0*(t1-t0)/freq : 0.0);
    }
}

void MikuPan_GPUWaitIdle(void)
{
    MikuPan_GPUFlushRenderPass();
    if (g_ctx)
        TimedGxmFinish(__func__);
}

void MikuPan_GPUSetVsync(int vsync) { g_vsync = vsync ? 1 : 0; }
void MikuPan_GPUSetSwapchainOptions(int vsync, int hdr_enabled) { (void)hdr_enabled; g_vsync = vsync ? 1 : 0; }
int MikuPan_GPUIsHdrSwapchainEnabled(void) { return 0; }
int MikuPan_GPUIsHdrDisplayEnabled(void) { return 0; }
int MikuPan_GPUSupportsHdrOutput(void) { return 0; }
float MikuPan_GPUGetHdrSdrWhiteLevel(void) { return 1.0f; }
float MikuPan_GPUGetHdrHeadroom(void) { return 1.0f; }
const char *MikuPan_GPUGetDriverName(void) { return "sceGxm"; }

static void MaybeProactiveTextureEvict(void);

void MikuPan_GPUBeginFrame(void)
{
    g_baked_lights_valid = false;
    ResetDeferredSceneClear();
    if (g_gpu_skin_pending >= 0)
    {
        const int req = g_gpu_skin_pending;
        g_gpu_skin_pending = -1;
        ApplyGpuSkinningState(req);
    }
    g_pipeline.temporal.cancel();
    g_pipeline.intent={};
    g_pipeline.pair={};
    g_pipeline.grid={};
    g_pipeline.history_failed=false;
#ifdef MIKUPAN_VITA_LOT4_DIAG
    g_pipeline.detail.first_pass=true;
    g_pipeline.detail.grid_attempt=false;
#endif
    if (g_pipeline.copy) g_pipeline.finder.confirmed=false;
    if (PipelineMarkers())
        g_pipeline.refusal=g_pipeline.finder.cooldown ? FinderClip::Refusal::DQ : FinderClip::Refusal::Other;
    g_pipeline.finder.next();
    g_pipeline.predicted = false;
    g_pipeline.copy = false;
    g_opaque_grid = {};
    g_trace_room_meshes = g_trace_char_meshes = 0;
    ++g_stats.frames;
    g_frame_draw_start = g_stats.draw_arrays_calls + g_stats.draw_elements_calls;
    g_frame_begin_ticks = SDL_GetPerformanceCounter();
    g_ring_offset = 0;
    g_window_sync_used_this_frame = false;
    FlushDeferredFrees(g_frame_index % kRingSlots);
    SweepRetiredBlocks();
#ifdef MIKUPAN_VITA_MESH_REFRESH
    MikuPan_MeshCache_CollectRefresh(0);
#endif
    MaybeProactiveTextureEvict();
    dq::BeginFrame();
}

void MikuPan_GPUSetSkipDraw(int skip)
{
    if (skip) { FlushFinder(); g_pipeline.temporal.cancel(); g_pipeline.grid={}; g_pipeline.intent={}; }
    if (MikuPan_TraceFrame *trace = MikuPan_TraceCurrent())
    {
        /* The engine toggles skip-draw immediately around its hidden tick. */
        if (skip)
        {
            trace->ticks = 2;
            trace->tick1_begin = SDL_GetPerformanceCounter();
        }
        else
            trace->tick1_end = SDL_GetPerformanceCounter();
    }
#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
    if (skip && (g_grid_readonly_depth || g_scene_depthless))
        MikuPan_GPUFlushRenderPass();
#endif
    g_skip_draw = skip != 0;
}
void MikuPan_GPUSetPresentInterval(int interval) { g_present_interval = interval == 2 ? 2 : 1; }

void MikuPan_GPURecordGameTicks(int ticks, uint64_t tick1)
{
    if (MikuPan_TraceFrame *trace = MikuPan_TraceCurrent())
    {
        const uint64_t now = SDL_GetPerformanceCounter();
        trace->ticks = ticks;
        if (ticks == 2)
            trace->tick2_end = now;
        else
            trace->tick1_end = now;
    }
    if (PipelineMarkers()) RecordFinderOutcome();
    g_stats.game_ticks += ticks;
    g_stats.skipped_ticks += ticks == 2;
    g_stats.tick1_counter += tick1;
}

int MikuPan_GPUAdaptiveTick(int eligible, int room)
{
    return g_adaptive.begin(eligible != 0, room, MikuPan_PowerGetResumeEpoch(), eligible == 1);
}

int MikuPan_GPUFullSpeedInBackoff(int enabled, int room)
{
    // Acquire the request first so a preceding recovery wins over a later miss.
    const uint32_t requested = g_backoff_requested.exchange(0, std::memory_order_acquire);
    const uint32_t recovered = g_backoff_recovered.load(std::memory_order_relaxed);
    const bool room_changed = room != g_backoff_room;
    if (room_changed || g_full_speed_enabled != (enabled != 0))
    {
        g_backoff_room = room;
        g_full_speed_enabled = enabled != 0;
        ++g_backoff_epoch;
    }
    if (g_full_speed_retry)
    {
        MikuPan_DiagLogDeferred("full_speed backoff ended room=%d draws=%llu length=%d",
                                room, (unsigned long long)g_last_frame_draws, g_backoff_length);
        g_full_speed_retry = false;
    }
    if (!enabled || room_changed)
    {
        if (g_full_speed_backoff > 0)
            MikuPan_DiagLogDeferred("full_speed backoff cancelled room=%d draws=%llu length=%d",
                                    room, (unsigned long long)g_last_frame_draws, g_backoff_length);
        g_full_speed_backoff = 0;
        g_backoff_next = kBackoffStart;
    }
    else if (g_full_speed_backoff == 0)
    {
        if (recovered == g_backoff_epoch)
            g_backoff_next = kBackoffStart;
        if (requested == g_backoff_epoch)
        {
            g_full_speed_backoff = g_backoff_length = g_backoff_next;
            g_backoff_next = g_backoff_length < kBackoffMax ? g_backoff_length * 2 : kBackoffMax;
            // In-flight callbacks from the failed attempt cannot recover this retry.
            ++g_backoff_epoch;
            MikuPan_DiagLogDeferred("full_speed backoff=%d room=%d draws=%llu",
                                    g_backoff_length, room, (unsigned long long)g_last_frame_draws);
        }
    }
    return g_full_speed_backoff > 0;
}

/* Late depth queries (queued after the scene was resolved): reopen the scene
 * target once, draw them against its depth, then put the previous target
 * state back so the frame boundary looks the same as before. */
static int FlushRenderPassWithTrace(TraceScene *trace, const SceGxmNotification *photo = nullptr);

static void SubmitLateDepthQueries(TraceScene *trace)
{
    if (!dq::HasWork() || !g_scene_color_id || !g_scene_depth_id)
        return;
    FlushRenderPassWithTrace(nullptr);
    const MikuPan_GPUTarget saved_target = g_target;
    const unsigned int saved_color = g_target_color_id;
    const unsigned int saved_depth = g_target_depth_id;
    const int saved_w = g_target_w;
    const int saved_h = g_target_h;
    const bool saved_has_depth = g_target_has_depth;
    const bool saved_is_r8 = g_target_is_r8;
    const bool saved_clear_color = g_pending_clear_color;
    const bool saved_clear_depth = g_pending_clear_depth;
    const bool saved_pass_failed = g_pass_failed;
    const bool saved_pass_completed = g_pass_completed;

    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
    if (BeginActiveScene())
        dq::Submit();
    FlushRenderPassWithTrace(trace);

    g_target = saved_target;
    g_target_color_id = saved_color;
    g_target_depth_id = saved_depth;
    g_target_w = saved_w;
    g_target_h = saved_h;
    g_target_has_depth = saved_has_depth;
    g_target_is_r8 = saved_is_r8;
    g_pending_clear_color = saved_clear_color;
    g_pending_clear_depth = saved_clear_depth;
    g_pass_failed = saved_pass_failed;
    g_pass_completed = saved_pass_completed;
}

void MikuPan_GPUEndFrame(void)
{
    MikuPan_TraceFrame *trace = MikuPan_TraceCurrent();
    TraceScene scene;
    TraceScene *legacy = trace && !g_trace_mark_scenes ? &scene : nullptr;
    if (g_gxm_inited && g_ctx)
    {
        SubmitLateDepthQueries(legacy);
        /* Callers re-queue every frame with fresh positions, as on desktop. */
        if (dq::g_dq)
            dq::g_dq->request_count = 0;
        /* Ensure the window buffer is touched at least once so sync object signals. */
        if (!g_window_sync_used_this_frame)
        {
            MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_WINDOW, 0);
            BeginActiveScene();
        }
        FlushRenderPassWithTrace(legacy);
        sceGxmPadHeartbeat(&g_disp_surfaces[g_back_idx], g_disp_syncs[g_back_idx]);
    }

    if (g_frame_begin_ticks != 0)
    {
        uint64_t now = SDL_GetPerformanceCounter();
        uint64_t freq = SDL_GetPerformanceFrequency();
        if (freq > 0 && now >= g_frame_begin_ticks)
            g_stats.last_frame_work_us = ((now - g_frame_begin_ticks) * 1000000ULL) / freq;
    }

    if (g_gxm_inited && g_ctx)
    {
        const uint64_t st0 = SDL_GetPerformanceCounter();
        GxmDisplayData dd = {g_disp_ptrs[g_back_idx],
                             g_vsync || g_present_interval == 2 || g_adaptive.ticket(), g_present_interval,
                             trace ? trace->tag : 0, g_backoff_epoch, g_adaptive.ticket()};
        if (trace)
        {
            trace->interval = dd.interval;
            if (dd.adaptive_ticket) trace->flags |= MIKUPAN_TRACE_ADAPTIVE;
            if (dd.vsync)
                trace->flags |= MIKUPAN_TRACE_VSYNC;
            if (g_full_speed_backoff > 0)
                trace->flags |= MIKUPAN_TRACE_BACKOFF;
            if (MikuPan_VitaFinderUp())
                trace->flags |= MIKUPAN_TRACE_FINDER;
            if (!trace->ticks)
            {
                trace->ticks = 1;
                trace->flags |= MIKUPAN_TRACE_UI_ONLY;
            }
            if (g_trace_mark_scenes)
                MikuPan_TraceFinalizeScenes();
            else
            {
                trace->scene_submit = scene.submit;
                if (ObserveTraceScene(scene, trace->tag))
                    trace->flags |= MIKUPAN_TRACE_GPU_NOTIFICATION;
            }
        }
        const int pending = g_flips_pending.fetch_add(1, std::memory_order_relaxed) + 1;
        if (trace)
        {
            trace->queue_depth = pending;
            trace->submit = SDL_GetPerformanceCounter();
        }
        const int rc = sceGxmDisplayQueueAddEntry(g_disp_syncs[g_front_idx], g_disp_syncs[g_back_idx], &dd);
        bool gate_timeout = false;
        if (rc == 0)
        {
            if (dd.interval == 2)
            {
                const uint64_t start = SDL_GetPerformanceCounter();
                const uint64_t budget = SDL_GetPerformanceFrequency() / 10;
                while (g_flips_pending.load(std::memory_order_acquire) > 1)
                {
                    if (SDL_GetPerformanceCounter() - start >= budget)
                    {
                        gate_timeout = true;
                        break;
                    }
                    sceKernelDelayThread(500);
                }
            }
            else if (g_full_speed_backoff > 0)
            {
                g_full_speed_retry = --g_full_speed_backoff == 0;
                ++g_stats.full_speed_backoff_flips;
            }
            g_front_idx = g_back_idx;
            g_back_idx = (g_back_idx + 1) % kDispBuffers;
        }
        else
        {
            g_flips_pending.fetch_sub(1, std::memory_order_relaxed);
            MikuPan_DiagLog("GXM: display queue add failed: 0x%08x", (unsigned)rc);
        }
        const uint64_t gate_end = SDL_GetPerformanceCounter();
        if (trace)
        {
            trace->gate_end = gate_end;
            trace->queued = rc == 0;
            if (gate_timeout)
                trace->flags |= MIKUPAN_TRACE_GATE_TIMEOUT;
        }
        if (gate_timeout && !g_gate_timeout_logged)
        {
            g_gate_timeout_logged = true;
            MikuPan_DiagLogDeferred("GXM: latency gate timed out after 100 ms");
        }
        if (g_trace_mark_scenes && trace && rc == 0)
            LogFinderSceneWindow((trace->flags & MIKUPAN_TRACE_FINDER) != 0, trace->tag - 1);
        PerfAddTicks(g_perf.swap_wait_ticks, st0, gate_end);
        g_last_frame_draws = g_stats.draw_arrays_calls + g_stats.draw_elements_calls - g_frame_draw_start;
        if (g_uni_ring_frame == g_frame_index && g_uni_ring_offset > g_perf.uni_hwm)
            g_perf.uni_hwm = g_uni_ring_offset;
        ++g_frame_index;
    }
}

static int FlushRenderPassWithTrace(TraceScene *trace, const SceGxmNotification *photo)
{
    FlushFinder();
    if (g_in_scene || g_target==MIKUPAN_GPU_TARGET_MIRROR) g_pipeline.predicted=false;
    g_pipeline.temporal.cancel();
    g_pipeline.grid={};
    if (g_skip_draw)
        return -1;
    // A clear-only texture pass must still overwrite last frame's pixels.
    // The main scene keeps its deferred clear across target switches.
    if (!g_in_scene && g_pending_clear_color &&
        (g_target == MIKUPAN_GPU_TARGET_MIRROR || g_target == MIKUPAN_GPU_TARGET_SHADOW ||
         g_target == MIKUPAN_GPU_TARGET_SCREEN_COPY) && !BeginActiveScene())
    {
        g_pass_failed = true;
        g_pending_clear_color = g_pending_clear_depth = false;
        return -1;
    }
    if (g_in_scene && g_ctx)
    {
        const uint64_t et0 = SDL_GetPerformanceCounter();
        const int rc = EndGxmScene(et0, g_target, dq::g_armed ? &dq::g_arm_notif : nullptr, trace, photo);
        dq::g_armed = false;
        InvalidateDrawCache();
        PerfAddTicks(g_perf.end_scene_ticks, et0, SDL_GetPerformanceCounter());
        g_in_scene = false;
#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
        g_pipeline.temporal_readonly = false;
        g_grid_readonly_depth = g_scene_depthless = false;
#endif
#ifdef MIKUPAN_VITA_LOT4_DIAG
        if (g_target==MIKUPAN_GPU_TARGET_SCENE) g_pipeline.detail.first_pass=false;
#endif
        g_pass_failed |= rc != 0;
        if (g_pipeline.intent.armed && g_pass_failed) g_pipeline.history_failed=true;
        g_pass_completed = true;
        return rc;
    }
    return -1;
}

int MikuPan_GPUFinishOffscreenPass(MikuPan_GPUTarget target, unsigned int texture_id)
{
    if (g_skip_draw || target != g_target || !texture_id || texture_id != g_target_color_id)
        return 0;
    MikuPan_GPUFlushRenderPass();
    return g_pass_completed && !g_pass_failed && !g_in_scene && !g_pending_clear_color;
}

void MikuPan_GPUFlushRenderPass(void)
{
    FlushRenderPassWithTrace(nullptr);
}

// S2 is open, but has not consumed its first colour sample yet. Preserve
// the prepared opaque copy until the next draw proves it is the mode-5 history blend.
static Temporal::Surface BlurSurface(unsigned id)
{
    if (!id || id>=kMaxTextures || !g_textures[id].used) return {};
    const auto &t=g_textures[id];
    return {id,reinterpret_cast<uintptr_t>(t.data),t.alloc_bytes,t.write_serial};
}

static bool DeferHallBase(unsigned history, SceGxmVertexProgram *vp, SceGxmFragmentProgram *fp, void *stream)
{
    auto &p=g_pipeline;
    const auto &params=g_fs_params[FS_HALL_BLUR_PAIR];
    if ((MikuPan_VitaFinderSkipMask & MIKUPAN_HALL_SKIP_BLURPAIR) || p.queue || p.count ||
        !g_seq_indices || g_scene_w!=960 || g_scene_h!=544 ||
        params.tex0_unit!=0 || params.tex1_unit!=1) return false;
    p.hall={history,vp,fp,stream};
    MarkTextureWritten(g_scene_color_id);
    InvalidateDrawCache();
    ApplyViewportAndClip();
    return true;
}

static void FlushHallBase()
{
    const auto h=g_pipeline.hall;
    const bool extended=g_pipeline.pair.current.id!=0;
    g_pipeline.hall={};
    g_pipeline.pair={};
    sceGxmSetViewport(g_ctx,480,480,272,-272,0,1);
    sceGxmSetRegionClip(g_ctx,SCE_GXM_REGION_CLIP_OUTSIDE,0,0,959,543);
    sceGxmSetCullMode(g_ctx,SCE_GXM_CULL_NONE);
    sceGxmSetFrontPolygonMode(g_ctx,SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    sceGxmSetFrontDepthFunc(g_ctx,SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(g_ctx,SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetVertexProgram(g_ctx,h.vp);
    sceGxmSetFragmentProgram(g_ctx,h.fp);
    if (!BindSamplerSlot(0,h.current,true) || sceGxmSetVertexStream(g_ctx,0,h.base) ||
        DrawGxm(SCE_GXM_PRIMITIVE_TRIANGLES,SCE_GXM_INDEX_FORMAT_U16,g_clear_quad_idx,6))
        g_pass_failed=true;
    if (extended && g_pass_failed) g_pipeline.history_failed=true;
    InvalidateDrawCache();
    ApplyViewportAndClip();
}

void MikuPan_GPUBeginRenderPass(void)
{
    if (!g_skip_draw)
    {
        /* The first explicit pass is the engine's rendered-tick boundary.
         * RecordGameTicks closes it after game work and finder input. */
        if (MikuPan_TraceFrame *trace = MikuPan_TraceCurrent())
        {
            uint64_t &begin = trace->ticks == 2 ? trace->tick2_begin : trace->tick1_begin;
            if (!begin && (trace->ticks != 2 || trace->tick1_end))
                begin = SDL_GetPerformanceCounter();
        }
        g_black_scene_serial = 0;
        // The mirror can run first. Keep the scene closed until its first draw or read.
        g_scene_clear_check_pending = g_target == MIKUPAN_GPU_TARGET_SCENE && g_scene_color_id &&
                                      g_target_color_id == g_scene_color_id && g_pending_clear_color;
    }
}

static void ExchangeHistory(unsigned history)
{
    // Both are private, equally sized RGBA8 tiled render targets. Move
    // descriptors, storage and RT ownership together, never the main depth.
    std::swap(g_textures[g_scene_color_id],g_textures[history]);
    InvalidateGxmTextureCacheId(g_scene_color_id);
    InvalidateGxmTextureCacheId(history);
    MarkTextureWritten(g_scene_color_id);
    MarkTextureWritten(history);
    g_last_copy = {};
    g_black_scene_serial = 0;
}

extern "C" void MikuPan_VitaPredictBlur(unsigned history, bool same_camera, bool finder,
                                         bool paused, bool photo, bool mirror)
{
    if (!Temporal::eligible(history!=0,same_camera,finder,paused,photo,mirror,g_skip_draw) ||
        history>=kMaxTextures || !g_scene_color_id || history==g_scene_color_id ||
        g_in_scene || !g_pending_clear_color || !g_pending_clear_depth || g_pipeline.copy ||
        g_target!=MIKUPAN_GPU_TARGET_SCENE || g_target_color_id!=g_scene_color_id ||
        !g_scene_depth_id || g_target_depth_id!=g_scene_depth_id || g_shader_override>=0) return;
    auto &dst=g_textures[history], &main=g_textures[g_scene_color_id];
    if (!dst.used || !main.used || !dst.is_render_target || !main.is_render_target ||
        !dst.is_tiled || !main.is_tiled || dst.width!=g_scene_w || dst.height!=g_scene_h ||
        dst.is_r8 || main.is_r8 || !EnsureRenderTargetCreated(&dst) ||
        !EnsureRenderTargetCreated(&main)) return;
    g_pipeline.temporal.begin(history,true,[&]{ ExchangeHistory(history); });
}

static bool BlurMain()
{
    return !g_skip_draw && !g_pass_failed && !g_scissor_enabled && g_shader_override<0 &&
        !g_pipeline.count && !g_pipeline.queue && !g_pipeline.hall.current &&
        g_target==MIKUPAN_GPU_TARGET_SCENE && g_target_color_id==g_scene_color_id &&
        g_target_depth_id==g_scene_depth_id && g_scene_w==960 && g_scene_h==544 &&
        !g_viewport[0] && !g_viewport[1] && g_logical_scene_w>0 && g_logical_scene_h>0 &&
        g_viewport[2]==g_logical_scene_w && g_viewport[3]==g_logical_scene_h;
}

static bool BlurColor(unsigned id)
{
    if (!BlurSurface(id).valid()) return false;
    const auto &t=g_textures[id];
    return t.is_render_target && t.is_tiled && !t.is_depth && !t.is_r8 &&
           t.width==960 && t.height==544;
}

extern "C" void MikuPan_VitaBlurIntent(unsigned slot, unsigned prev, const void *camera, int type, int number)
{
    auto &i=g_pipeline.intent;
    i={};
    if (!camera || !BlurMain() || g_pipeline.copy || g_in_scene ||
        !g_pending_clear_color || !g_pending_clear_depth || !BlurColor(slot) ||
        !BlurColor(prev) || !BlurColor(g_scene_color_id)) return;
    const auto main=BlurSurface(g_scene_color_id), a=BlurSurface(slot), b=BlurSurface(prev);
    const auto z=BlurSurface(g_scene_depth_id);
    if (!main.separate(a) || !main.separate(b) || !a.separate(b) || !b.serial ||
        !z.separate(main) || !z.separate(a) || !z.separate(b)) return;
    i={g_frame_index,main,a,b,z,{},camera,type,number};
}

extern "C" void MikuPan_VitaBlurMirrorEnter()
{
    auto &p=g_pipeline;
    if (MikuPan_VitaFinderSkipMask & MIKUPAN_SKIP_MIRROR_HISTORY) return;
    auto &i=p.intent;
    // A previous borrow is never undone here. The scene may already own pixels.
    if (i.entered || p.temporal.borrowed || !BlurMain() || g_in_scene ||
        !g_pending_clear_color || !g_pending_clear_depth || p.copy) i={};
    i.entered=true;
    p.temporal.cancel();
}

extern "C" bool MikuPan_VitaBlurMatches(unsigned slot, unsigned prev, const void *cam, int type, int number)
{
    return g_pipeline.intent.matches(g_frame_index,slot,prev,cam,type,number);
}

extern "C" void MikuPan_VitaBlurMirrorReturn(unsigned mirror, int result)
{
    auto &p=g_pipeline;
    auto &i=p.intent;
    if (MikuPan_VitaFinderSkipMask & MIKUPAN_SKIP_MIRROR_HISTORY) return;
    const auto m=BlurSurface(mirror);
    if (i.entered && !i.armed && result && !p.temporal.borrowed && i.frame==g_frame_index &&
        BlurMain() && i.distinct(m) && m.serial && i.main.same(BlurSurface(g_scene_color_id)) &&
        i.depth.same(BlurSurface(g_scene_depth_id)) && i.slot.same(BlurSurface(i.slot.id)) &&
        i.previous.same(BlurSurface(i.previous.id))) {
        MikuPan_VitaPredictBlur(i.slot.id,true,false,false,false,false);
        if (p.temporal.borrowed) {
#ifdef MIKUPAN_VITA_LOT4_DIAG
            if (PipelineMarkers()) ++p.detail.mirror[result==1 ? 1 : 2];
#endif
            i.mirror=m;
            i.armed=true;
            return;
        }
    }
#ifdef MIKUPAN_VITA_LOT4_DIAG
    if (PipelineMarkers()) ++p.detail.mirror[0];
#endif
    i={};
    p.temporal.cancel();
}

extern "C" bool MikuPan_VitaBlurCanPublish(bool eligible)
{
    auto &p=g_pipeline;
    if (p.grid.mode && !eligible) p.grid={};
    const auto &i=p.intent;
    if (i.armed && (p.temporal.borrowed || p.grid.mode) &&
        (BlurSurface(g_scene_color_id).address!=i.slot.address ||
         BlurSurface(i.slot.id).address!=i.main.address ||
         !i.depth.same(BlurSurface(g_scene_depth_id)))) {
        p.temporal.cancel();
        p.grid={};
        p.history_failed=true;
    }
    if (p.intent.armed && (!eligible || !BlurMain() ||
        !p.intent.previous.same(BlurSurface(p.intent.previous.id)) ||
        !p.intent.mirror.same(BlurSurface(p.intent.mirror.id)))) {
        p.temporal.cancel();
        p.grid={};
    }
    if (p.intent.armed && g_pass_failed) p.history_failed=true;
    return !p.history_failed;
}

extern "C" void MikuPan_VitaResumeBlur(bool copied)
{
    g_pipeline.temporal.cancel();
    if (PipelineMarkers()) ++g_pipeline.fallback_blur;
    g_pipeline.temporal.resume = copied && !g_in_scene && !g_skip_draw;
}

// One partial S3 on the current borrowed image. Preserve the plan locally
// across FlushRenderPassWithTrace, which deliberately cancels every borrow.
static Temporal::Grid PlanGrid(unsigned dst, unsigned mode, unsigned indices)
{
    auto &p=g_pipeline;
    const auto &i=p.intent;
#ifdef MIKUPAN_VITA_LOT4_DIAG
    if (mode && PipelineMarkers() && !p.detail.grid_attempt) {
        p.detail.grid_attempt=true;
        ++p.detail.grid[2];
    }
#endif
    if ((MikuPan_VitaFinderSkipMask & MIKUPAN_SKIP_GRID_HISTORY) || !i.slot.id ||
        (mode!=2 && mode!=6) || !indices || indices>1536 || indices%3 ||
        i.frame!=g_frame_index || !BlurMain() || !g_in_scene || p.copy ||
        p.temporal.borrowed!=i.slot.id || !BlurColor(dst) ||
        g_pending_clear_color || g_pending_clear_depth || !g_texture_write_serial ||
        g_texture_write_serial>=UINT32_MAX-5) return {};
    auto b=BlurSurface(g_scene_color_id), a=BlurSurface(i.slot.id), d=BlurSurface(dst);
    if (!i.distinct(d) || (i.mirror.id && !i.mirror.separate(d))) {
        p.history_failed=true;
        return {};
    }
    if (!b.serial || b.address!=i.slot.address || a.address!=i.main.address ||
        !i.previous.same(BlurSurface(i.previous.id)) || !i.depth.same(BlurSurface(g_scene_depth_id)))
        return {};
    return {b,a,d,mode,indices};
}

static void GridCopied(Temporal::Grid plan, bool success)
{
    if (!plan.mode) return;
    auto &p=g_pipeline;
    p.intent.armed=true;
    if (!success || g_pass_failed) { p.history_failed=true; return; }
    const auto d=BlurSurface(plan.scratch.id);
    if (!g_in_scene && p.copy && plan.scene.same(BlurSurface(g_scene_color_id)) &&
        d.address==plan.scratch.address && d.serial && d.serial!=plan.scratch.serial &&
        d.serial==g_texture_write_serial && d.serial<UINT32_MAX-4) {
        plan.scratch=d;
        p.grid=plan;
#ifdef MIKUPAN_VITA_LOT4_DIAG
        if (PipelineMarkers()) ++p.detail.grid[0];
#endif
    }
}

extern "C" void MikuPan_VitaGridAbort(bool failed)
{
    auto &p=g_pipeline;
    if (p.grid.mode && failed) p.history_failed=true;
    p.grid={};
}

static void FinishGridDraw(int result, unsigned mode, unsigned count, bool expected)
{
    auto &p=g_pipeline;
    auto &r=p.grid;
    if (!r.mode) return;
    if (result || g_pass_failed) { MikuPan_VitaGridAbort(true); return; }
    const auto b=BlurSurface(g_scene_color_id);
    if (r.drawn || r.indices!=count || r.mode!=mode || !expected || !BlurMain() ||
        !g_in_scene || !p.copy || g_pending_clear_color || g_pending_clear_depth ||
        !g_state.depth_test || g_state.depth_write || g_state.depth_func!=GL_LEQUAL ||
        g_bound_tex[0]!=r.scratch.id || !r.scratch.same(BlurSurface(r.scratch.id)) ||
        r.scene.address!=b.address || b.serial!=r.scratch.serial+1 ||
        b.serial!=g_texture_write_serial) { r={}; return; }
    r.scene=b;
    r.drawn=true;
}

extern "C" bool MikuPan_VitaCaptureBlur(unsigned history)
{
    auto &pass=g_pipeline.temporal;
    auto &p=g_pipeline;
    const auto receipt=p.grid;
    p.grid={};
    if (p.history_failed) return false;
    const auto &i=p.intent;
    const bool grid=receipt.mode && history==i.slot.id && p.copy && BlurMain() &&
        receipt.ready(i,g_frame_index,BlurSurface(g_scene_color_id),BlurSurface(history),
            BlurSurface(receipt.scratch.id),BlurSurface(i.previous.id),BlurSurface(g_scene_depth_id),
            g_texture_write_serial);
    if (!history || (!grid && (history!=pass.borrowed || p.copy)) || !g_in_scene || g_pass_failed || g_skip_draw ||
        g_target!=MIKUPAN_GPU_TARGET_SCENE || g_target_color_id!=g_scene_color_id ||
        g_pending_clear_color || g_pending_clear_depth || g_shader_override>=0 ||
        g_scissor_enabled || !g_clear_quad_idx) return false;

    // Reserve all fallible resources before ending S1. This is the same
    // unblended copy program and vertex order as BlitTexQuad, but the
    // destination stays open for the previous frame, lamp and DQ.
    auto *vp=GetOrCreateVertexProgram(VS_SPRITE,UV4_COLOUR4_POSITION4);
    auto *fp=GetOrCreateFragmentProgram(FS_POSTPROCESS_FAST,VS_SPRITE,0,0,SCE_GXM_COLOR_MASK_ALL,false);
    static constexpr float quad[4][12]={
        {0,0,0,0, 1,1,1,1, -1, 1,0,1},
        {1,0,0,0, 1,1,1,1,  1, 1,0,1},
        {1,1,0,0, 1,1,1,1,  1,-1,0,1},
        {0,1,0,0, 1,1,1,1, -1,-1,0,1}
    };
    void *stream=AllocRing(sizeof(quad),16);
    if (!vp || !fp || !stream) return false;
    CopyToGpuMemory(stream,quad,sizeof(quad));
    auto transaction=pass;
    if (grid) transaction.borrowed=history;
    const auto intent=g_pipeline.intent;
    if (FlushRenderPassWithTrace(nullptr)!=0) {
        if (intent.armed) g_pipeline.history_failed=true;
        return false;
    }
    const bool ok=transaction.capture(history,[&]{ ExchangeHistory(history); },[&]{
        pass.resume=true;
        if (!BeginActiveScene()) {
            // Target creation can fail before BeginActiveScene consumes resume.
            pass.resume=false;
            return false;
        }
        sceGxmSetViewport(g_ctx,g_scene_w*.5f,g_scene_w*.5f,g_scene_h*.5f,-g_scene_h*.5f,0,1);
        sceGxmSetRegionClip(g_ctx,SCE_GXM_REGION_CLIP_OUTSIDE,0,0,g_scene_w-1,g_scene_h-1);
        sceGxmSetCullMode(g_ctx,SCE_GXM_CULL_NONE);
        sceGxmSetFrontPolygonMode(g_ctx,SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
        sceGxmSetFrontDepthFunc(g_ctx,SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetFrontDepthWriteEnable(g_ctx,SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetVertexProgram(g_ctx,vp);
        sceGxmSetFragmentProgram(g_ctx,fp);
        if (DeferHallBase(history,vp,fp,stream)) {
            if (intent.armed)
                g_pipeline.pair={BlurSurface(history),intent.previous,g_frame_index,g_pipeline.copy};
            return true;
        }
        const bool drawn=BindSamplerSlot(0,history,true) &&
            !sceGxmSetVertexStream(g_ctx,0,stream) &&
            !DrawGxm(SCE_GXM_PRIMITIVE_TRIANGLES,SCE_GXM_INDEX_FORMAT_U16,g_clear_quad_idx,6);
        InvalidateDrawCache();
        ApplyViewportAndClip();
        if (!drawn) MikuPan_GPUFlushRenderPass();
        return drawn;
    });
#ifdef MIKUPAN_VITA_LOT4_DIAG
    if (ok && grid && p.detail.grid_attempt) { ++p.detail.grid[1]; --p.detail.grid[2]; }
#endif
    if (!ok && intent.armed) g_pipeline.history_failed=true;
    if (ok && PipelineMarkers()) ++g_pipeline.direct;
    return ok;
}

void MikuPan_GPUResolveSceneForSampling(void)
{
    EnsureSceneClear();
    MikuPan_GPUFlushRenderPass();
}

void MikuPan_GPUResolveSceneForPresent(void)
{
    if (MikuPan_TraceFrame *trace = MikuPan_TraceCurrent())
    {
        /* Texture setup can present without running a game tick. */
        if (!trace->ticks && trace->tick1_begin && !trace->tick1_end)
            trace->tick1_end = SDL_GetPerformanceCounter();
    }
    /* The 3D scene is complete here. MikuPan_EndFrame no longer flushes
     * before this call, so the scene pass is normally still open and the
     * probes join it: BeginActiveScene returns at once and dq::Submit sets and
     * restores its own state. If the pass was already ended, the scene target
     * is reopened (depth is force-loaded) only when depth queries are
     * waiting. */
    FlushFinder();
    EnsureSceneClear();
    dq::SnapshotSceneViewport();
    if (dq::HasWork() && g_target == MIKUPAN_GPU_TARGET_SCENE && g_target_has_depth &&
        BeginActiveScene())
    {
        dq::Submit();
    }
    MikuPan_GPUFlushRenderPass();
}

/* Physical scene size for the current 3D Resolution setting. One place,
 * so the allocation and the size the renderer polls cannot disagree. */
static void SceneTargetSizeForSetting(int *out_w, int *out_h)
{
    int rw = kDispW;
    int rh = kDispH;
    MikuPan_VitaRenderResSize(mikupan_configuration.renderer.vita_render_res, &rw, &rh);
    if (!MikuPan_VitaRenderResIsTileAligned(rw, rh))
    {
        // Never ask GXM for a partial tile; the native pair is always valid.
        rw = kDispW;
        rh = kDispH;
    }
    *out_w = rw;
    *out_h = rh;
}

static void ReclaimGpuMemory();

void MikuPan_GPUCreateInternalBuffer(int width, int height, int msaa)
{
    (void)msaa;
    if (width <= 0) width = 640;
    if (height <= 0) height = 448;
    g_logical_scene_w = width;
    g_logical_scene_h = height;
    // Keep the logical viewport, photo coordinates and final presentation
    // independent of the scene size. The physical size follows the 3D
    // Resolution setting and always uses whole 32x32 tiles.
    int rw = kDispW, rh = kDispH;
    SceneTargetSizeForSetting(&rw, &rh);

    if (g_scene_color_id && g_scene_w == rw && g_scene_h == rh)
        return;
    // Only a second call can be a resize; the first one allocates.
    static bool s_scene_allocated = false;
    if (s_scene_allocated)
    {
        MikuPan_DiagLog("GXM: scene resize preset=%d %dx%d -> %dx%d",
                        MikuPan_VitaRenderResClamp(
                            mikupan_configuration.renderer.vita_render_res),
                        g_scene_w, g_scene_h, rw, rh);
    }
    MikuPan_GPUDestroyInternalBuffer();
    if (s_scene_allocated)
        ReclaimGpuMemory();
    g_scene_w = rw;
    g_scene_h = rh;
    g_scene_color_id = MikuPan_GPUCreateRenderTextureRGBA8(rw, rh);
    g_scene_depth_id = MikuPan_GPUCreateDepthTexture(rw, rh);
    if ((!g_scene_color_id || !g_scene_depth_id) &&
        (rw != MikuPan_VitaRenderResWidth(MIKUPAN_VITA_RENDER_RES_COMPACT) ||
         rh != MikuPan_VitaRenderResHeight(MIKUPAN_VITA_RENDER_RES_COMPACT)))
    {
        MikuPan_DiagLog("GXM: scene target %dx%d alloc failed (c=%u d=%u), falling back to Compact",
                        rw, rh, g_scene_color_id, g_scene_depth_id);
        MikuPan_GPUDestroyInternalBuffer();
        ReclaimGpuMemory();
        mikupan_configuration.renderer.vita_render_res = MIKUPAN_VITA_RENDER_RES_COMPACT;
        rw = MikuPan_VitaRenderResWidth(MIKUPAN_VITA_RENDER_RES_COMPACT);
        rh = MikuPan_VitaRenderResHeight(MIKUPAN_VITA_RENDER_RES_COMPACT);
        g_scene_w = rw;
        g_scene_h = rh;
        g_scene_color_id = MikuPan_GPUCreateRenderTextureRGBA8(rw, rh);
        g_scene_depth_id = MikuPan_GPUCreateDepthTexture(rw, rh);
    }
    if (!g_scene_color_id || !g_scene_depth_id)
    {
        MikuPan_DiagLog("GXM: Compact scene target %dx%d allocation failed (color=%u depth=%u)",
                        rw, rh, g_scene_color_id, g_scene_depth_id);
        MikuPan_GPUDestroyInternalBuffer();
        ReclaimGpuMemory();
        g_scene_w = g_scene_h = 0; // Retry on the next frame's size check.
        s_scene_allocated = false;
        return;
    }
    s_scene_allocated = true;
    MikuPan_DiagLog("GXM: scene target %dx%d (logical %dx%d) color=%u depth=%u",
                    rw, rh, g_logical_scene_w, g_logical_scene_h, g_scene_color_id, g_scene_depth_id);
}

void MikuPan_GPUDestroyInternalBuffer(void)
{
    ResetDeferredSceneClear();
    MikuPan_GPUFlushRenderPass();
    g_pipeline.intent={};
    g_pipeline.pair={};
    g_pipeline.grid={};
    if (g_finder_blur_id) { MikuPan_GPUReleaseTexture(g_finder_blur_id); g_finder_blur_id = 0; }
    if (g_scene_color_id) { MikuPan_GPUReleaseTexture(g_scene_color_id); g_scene_color_id = 0; }
    if (g_scene_depth_id) { MikuPan_GPUReleaseTexture(g_scene_depth_id); g_scene_depth_id = 0; }
    /* Everything below names the scene targets or one of their writers,
     * and the next MikuPan_GPUCreateRenderTextureRGBA8 takes the slot
     * that was just released: same id, different size. Drop them all so
     * no fast path can accept a rectangle measured on the old target. */
    g_last_copy = LastCopy{};
    g_composition = PhotoComposition{};
    g_prefetched_composition = PhotoComposition{};
    g_composition_serial = 0;
    g_black_scene_serial = 0;
    g_check_scene_clear = false;
#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
    g_pipeline.temporal_readonly = false;
    g_grid_readonly_depth = g_scene_depthless = false;
    g_pipeline.temporal_depth_miss = 0u - kGridDepthRetryFrames;
    g_grid_depth_miss = 0u - kGridDepthRetryFrames;
    g_depthless_miss = 0u - kGridDepthRetryFrames;
#endif
}

unsigned int MikuPan_GPUGetSceneTextureId(void) { return g_scene_color_id; }

/* True while draws land on the internal scene target (mikupan_sprite.cpp uses
 * it to draw same-pixel screen-copy effects without a copy). */
extern "C" int MikuPan_VitaGpuIsSceneTargetActive(void)
{
    return (g_target == MIKUPAN_GPU_TARGET_SCENE && g_scene_color_id != 0) ? 1 : 0;
}

extern "C" int MikuPan_VitaGpuGetSceneClip(int viewport[4], int scissor[4])
{
    if (g_target != MIKUPAN_GPU_TARGET_SCENE || g_scene_color_id == 0 ||
        g_target_w <= 0 || g_target_h <= 0)
        return -1;
    if (viewport)
        memcpy(viewport, g_viewport, sizeof(g_viewport));
    if (scissor)
        memcpy(scissor, g_scissor, sizeof(g_scissor));
    return g_scissor_enabled ? 1 : 0;
}

/* Screen-copy reuse support for mikupan_sprite.cpp. */
extern "C" void MikuPan_VitaGpuPrepareRenderTarget(unsigned int texture_id)
{
    if (texture_id && texture_id < kMaxTextures && g_textures[texture_id].is_render_target)
        EnsureRenderTargetCreated(&g_textures[texture_id]);
}

extern "C" unsigned int MikuPan_VitaGpuTextureWriteSerial(unsigned int texture_id)
{
    if (texture_id == 0 || texture_id >= kMaxTextures || !g_textures[texture_id].used)
        return 0;
    return g_textures[texture_id].write_serial;
}

/* True when dst holds a copy of src's current content, made by the last
 * MikuPan_GPUCopyTexture (fresh or skipped as unchanged). */
extern "C" int MikuPan_VitaGpuCopyIsCurrent(unsigned int src, unsigned int dst)
{
    if (src == 0 || src >= kMaxTextures || !g_textures[src].used ||
        dst == 0 || dst >= kMaxTextures || !g_textures[dst].used)
        return 0;
    if (g_pending_clear_color && src == g_target_color_id)
        return 0;
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
    if (g_last_copy.partial) return 0;
#endif
    return (g_last_copy.src == src && g_last_copy.dst == dst &&
            g_last_copy.src_serial == g_textures[src].write_serial &&
            g_last_copy.dst_serial == g_textures[dst].write_serial) ? 1 : 0;
}

extern "C" void MikuPan_VitaGpuNoteScreenCopyReused(void)
{
    ++g_perf.copies_skipped;
}

extern "C" void MikuPan_VitaGpuNoteScreenCopyPhaseReused(void)
{
    ++g_perf.copies_phase_reused;
}

/* Reason for the next MikuPan_GPUCopyTexture only (see cpr= on the perf line). */
extern "C" void MikuPan_VitaGpuSetCopyReason(int reason)
{
    g_copy_reason = (reason >= 0 && reason < kCopyReasonCount) ? reason : 0;
}

/* Maps an NDC box (x0, y0, x1, y1) drawn on the scene target to [0, 1]
 * target coordinates, y down, through the current viewport (the same mapping
 * as ApplyViewportAndClip). */
extern "C" void MikuPan_VitaGpuSceneNdcBoxToUv(const float ndc[4], float out[4])
{
    float lw = (float)g_target_w;
    float lh = (float)g_target_h;
    if (g_logical_scene_w > 0 && g_logical_scene_h > 0)
    {
        lw = (float)g_logical_scene_w;
        lh = (float)g_logical_scene_h;
    }
    const float vx = (float)g_viewport[0];
    const float vy = (float)g_viewport[1];
    const float vw = (g_viewport[2] > 0) ? (float)g_viewport[2] : lw;
    const float vh = (g_viewport[3] > 0) ? (float)g_viewport[3] : lh;
    out[0] = (vx + (ndc[0] + 1.0f) * 0.5f * vw) / lw;
    out[1] = (vy + (1.0f - ndc[3]) * 0.5f * vh) / lh;
    out[2] = (vx + (ndc[2] + 1.0f) * 0.5f * vw) / lw;
    out[3] = (vy + (1.0f - ndc[1]) * 0.5f * vh) / lh;
}

unsigned int MikuPan_GPUGetSceneWidth(void) { return (unsigned int)g_scene_w; }
unsigned int MikuPan_GPUGetSceneHeight(void) { return (unsigned int)g_scene_h; }
unsigned int MikuPan_GPUGetRequestedSceneWidth(void)
{
    int width = kDispW;
    int height = kDispH;
    SceneTargetSizeForSetting(&width, &height);
    return (unsigned int)width;
}
unsigned int MikuPan_GPUGetRequestedSceneHeight(void)
{
    int width = kDispW;
    int height = kDispH;
    SceneTargetSizeForSetting(&width, &height);
    return (unsigned int)height;
}
int MikuPan_GPUGetSceneMSAA(void) { return 1; }

unsigned int MikuPan_GPUCreateBuffer(unsigned int size, MikuPan_GPUBufferKind kind)
{
    ++g_stats.buffer_creates;
    unsigned int id = AllocBufferSlot();
    if (!id)
        return 0;
    (void)kind;
    g_buffers[id].capacity = size;
    /* Defer allocation until MikuPan_GPUUploadBuffer so 4 MiB desktop streaming buffers
     * never waste persistent GPU RAM. */
    return id;
}

unsigned int MikuPan_GPUCreateUniformCPUBuffer(unsigned int size)
{
    return MikuPan_GPUCreateBuffer(size, MIKUPAN_GPU_BUFFER_UNIFORM_CPU);
}

void MikuPan_GPUReleaseBuffer(unsigned int id)
{
    if (id == 0 || id >= kMaxBuffers || !g_buffers[id].used)
        return;
    g_opaque_grid = {};
    g_indexed_uv.invalidate(id);
    if (id == g_grid_indices.owner)
        g_grid_indices.release();
    DropMonoColors(g_buffers[id]);
    if (!g_buffers[id].is_streaming && g_buffer_data[id])
        DeferFreeGpuMem(g_buffer_data[id], g_buffers[id].is_cdram);
    DropRetiredBlocks(g_buffers[id], false);
    g_buffer_data[id] = nullptr;
    g_buffers[id] = BufferEntry{};
    g_buffer_gray_color[id] = false;
    g_buffers[id].uv_stride = 0;
    if (g_spot_bounds) g_spot_bounds[id].stride = 0;
    if (g_live_buffers > 0)
        --g_live_buffers;
}

unsigned int MikuPan_GPUGetLiveBufferCount(void) { return g_live_buffers; }
unsigned int MikuPan_GPUGetFreeBufferSlotCount(void) { return (kMaxBuffers - 1) - g_live_buffers; }
unsigned int MikuPan_GPUGetMaxBufferCount(void) { return kMaxBuffers - 1; }

static void FlushAllDeferredFreesNow()
{
    for (int s = 0; s < kRingSlots; ++s)
        FlushDeferredFrees((uint32_t)s);
}

void MikuPan_VitaGpuTouchTexture(unsigned int id)
{
    if (id > 0 && id < kMaxTextures && g_textures[id].used)
        g_textures[id].last_used_frame = g_frame_index;
}

int MikuPan_VitaGpuGetTextureUsage(unsigned int id, uint32_t *out_last_frame,
                                   size_t *out_bytes, int *out_is_cdram)
{
    if (id == 0 || id >= kMaxTextures || !g_textures[id].used)
        return 0;
    const TextureEntry &t = g_textures[id];
    if (out_last_frame) *out_last_frame = t.last_used_frame;
    if (out_bytes) *out_bytes = t.alloc_bytes;
    if (out_is_cdram) *out_is_cdram = t.is_cdram ? 1 : 0;
    return 1;
}

uint32_t MikuPan_VitaGpuGetFrameIndex(void)
{
    return g_frame_index;
}

static size_t EvictCachedTextures(size_t target_bytes, uint32_t min_age,
                                  bool cdram_only, unsigned int min_slots,
                                  const char *reason,
                                  unsigned int *out_count = nullptr)
{
    static bool s_in_evict = false;
    if (out_count) *out_count = 0;
    if (s_in_evict || !g_gxm_inited)
        return 0;
    s_in_evict = true;

    struct CollectCtx
    {
        std::vector<gxm_tex_evict::Candidate> *list;
        uint32_t now_frame;
        uint32_t min_age;
        bool cdram_only;
        gxm_tex_evict::CacheKind kind;
    };

    static std::vector<gxm_tex_evict::Candidate> s_candidates;
    s_candidates.clear();

    const size_t prepared_freed =
        MikuPan_BakedTexture_DiscardPreparedForEviction(min_age <= 1U ? 1 : 0);
    size_t remaining_bytes =
        target_bytes > prepared_freed ? (target_bytes - prepared_freed) : 0U;

    auto collect = [](uint32_t key, unsigned int gpu_id, void *userdata) {
        const auto *ctx = static_cast<const CollectCtx *>(userdata);
        if (gpu_id == 0 || gpu_id >= kMaxTextures || !g_textures[gpu_id].used)
            return;
        const TextureEntry &t = g_textures[gpu_id];
        if (t.is_render_target || t.is_depth)
            return;
        if (gpu_id == g_bound_tex[0] || gpu_id == g_bound_tex[1] ||
            gpu_id == g_bound_tex[2])
            return;
        if (ctx->cdram_only && !t.is_cdram)
            return;
        const uint32_t age = (uint32_t)(ctx->now_frame - t.last_used_frame);
        if (age < ctx->min_age)
            return;
        ctx->list->push_back({key, age, t.alloc_bytes, gpu_id, ctx->kind, t.is_cdram});
    };

    gxm_tex_evict::Result res{};
    if (remaining_bytes > 0 || min_slots > 0)
    {
        CollectCtx ctx3d{&s_candidates, g_frame_index, min_age, cdram_only,
                         gxm_tex_evict::CacheKind::kBaked3D};
        MikuPan_BakedTexture_CollectEvictable(collect, &ctx3d);

        CollectCtx ctx2d{&s_candidates, g_frame_index, min_age, cdram_only,
                         gxm_tex_evict::CacheKind::kSlot2D};
        MikuPan_TexSlots_CollectEvictable(collect, &ctx2d);

        res = gxm_tex_evict::SelectAndEvict(
            s_candidates, remaining_bytes, min_slots,
            [](const gxm_tex_evict::Candidate &c) {
                if (c.kind == gxm_tex_evict::CacheKind::kBaked3D)
                    return MikuPan_BakedTexture_EvictOwner(c.key) != 0;
                return MikuPan_TexSlots_EvictKey(c.key) != 0;
            });

        if (res.evicted_baked_3d)
            MikuPan_BakedTexture_ClearEvictedAliases();
    }

    const size_t total_freed = prepared_freed + res.freed_bytes;
    if (total_freed > 0 || res.freed_count > 0)
    {
        MikuPan_ResetGLBindCache();
        MikuPan_DiagLogDeferred(
            "tex_evict[%s] count=%u bytes=%.2fMiB prepared=%.2fMiB age>=%u cdram_only=%d",
            reason ? reason : "evict", res.freed_count,
            res.freed_bytes / (1024.0 * 1024.0),
            prepared_freed / (1024.0 * 1024.0),
            (unsigned)min_age, cdram_only ? 1 : 0);
    }

    if (out_count) *out_count = res.freed_count;
    s_in_evict = false;
    return total_freed;
}

static void MaybeProactiveTextureEvict(void)
{
    if (!g_gxm_inited)
        return;
    if ((int32_t)(g_frame_index - g_next_proactive_evict_frame) < 0)
        return;

    const size_t cdram_free =
        g_cdram_heap.capacity > g_cdram_heap.used ? (g_cdram_heap.capacity - g_cdram_heap.used) : 0U;
    const size_t lpddr_free =
        g_lpddr_heap.capacity > g_lpddr_heap.used ? (g_lpddr_heap.capacity - g_lpddr_heap.used) : 0U;
    const unsigned int free_slots =
        (kMaxTextures - 1U) > g_live_textures ? ((kMaxTextures - 1U) - g_live_textures) : 0U;

    size_t cdram_largest = cdram_free;
    size_t lpddr_largest = lpddr_free;
    size_t dummy_blocks = 0;
    if (cdram_free < gxm_tex_evict::Policy::kCdramTargetFree)
        g_cdram_heap.Stats(&cdram_largest, &dummy_blocks);
    if (lpddr_free < gxm_tex_evict::Policy::kLpddrTargetFree)
        g_lpddr_heap.Stats(&lpddr_largest, &dummy_blocks);

    const gxm_tex_evict::Plan plan = gxm_tex_evict::DecideProactive(
        cdram_free, cdram_largest, lpddr_free, lpddr_largest, free_slots);
    if (!plan.needed())
        return;

    unsigned int count = 0;
    const size_t freed = EvictCachedTextures(
        plan.target_bytes, gxm_tex_evict::Policy::kProactiveMinAge,
        plan.cdram_only, plan.target_slots, "proactive", &count);
    if (freed > 0 || count > 0)
        g_next_proactive_evict_frame = g_frame_index + (uint32_t)kRingSlots + 1U;
    else
        g_next_proactive_evict_frame = g_frame_index + gxm_tex_evict::Policy::kProactiveCooldown;
}

static void ReclaimGpuMemory()
{
    MikuPan_GPUFlushRenderPass();
    TimedGxmFinish(__func__);
    // Shed optional duplicates before evicting source textures or meshes.
    if (g_mono_pixels.used || g_mono_vertices.used)
        DropAllMonoCopies();
#ifdef MIKUPAN_VITA_MESH_REFRESH
    // Drop unused models before draining their deferred blocks. The entry
    // currently being rebuilt has already cleared its rebuild flag.
    MikuPan_MeshCache_CollectRefresh(1);
#endif
    FlushAllDeferredFreesNow();
    ReleaseAllRetiredBlocksGpuIdle();
}

static void *AllocTextureMem(size_t bytes, bool prefer_cdram, size_t align,
                             bool *is_cdram, bool prefer_cdram_strongly = false)
{
    if (prefer_cdram_strongly && prefer_cdram)
    {
        if (void *p = g_cdram_heap.Alloc(bytes, align))
        {
            *is_cdram = true;
            return p;
        }
        if (g_gxm_inited)
        {
            ReclaimGpuMemory();
            if (void *p = g_cdram_heap.Alloc(bytes, align))
            {
                *is_cdram = true;
                return p;
            }
            const size_t want =
                bytes * 2U > 4U * 1024U * 1024U ? bytes * 2U : 4U * 1024U * 1024U;
            if (EvictCachedTextures(want, 1U, true, 0U, "rt_cdram") > 0)
            {
                FlushAllDeferredFreesNow();
                if (void *p = g_cdram_heap.Alloc(bytes, align))
                {
                    *is_cdram = true;
                    return p;
                }
            }
            if (EvictCachedTextures(std::numeric_limits<size_t>::max(), 1U, true, 0U,
                                    "rt_cdram_all") > 0)
            {
                FlushAllDeferredFreesNow();
                if (void *p = g_cdram_heap.Alloc(bytes, align))
                {
                    *is_cdram = true;
                    return p;
                }
            }
        }
    }

    void *p = AllocGpuMem(bytes, prefer_cdram, align, is_cdram);
    if (!p && g_gxm_inited)
    {
        ReclaimGpuMemory();
        p = AllocGpuMem(bytes, prefer_cdram, align, is_cdram);
        if (!p)
        {
            const size_t want =
                bytes * 4U > 6U * 1024U * 1024U ? bytes * 4U : 6U * 1024U * 1024U;
            if (EvictCachedTextures(want, 1U, false, 0U, "tex_alloc") > 0)
            {
                FlushAllDeferredFreesNow();
                p = AllocGpuMem(bytes, prefer_cdram, align, is_cdram);
            }
        }
        if (!p)
        {
            EvictCachedTextures(std::numeric_limits<size_t>::max(), 1U, false, 0U,
                                "tex_alloc_all");
#ifdef MIKUPAN_VITA_MESH_REFRESH
            // Small vertex buffers can separate the free ranges. We are
            // still GPU-idle, so these evictions can be reclaimed now.
            MikuPan_MeshCache_TrimIdle();
#endif
            FlushAllDeferredFreesNow();
            p = AllocGpuMem(bytes, prefer_cdram, align, is_cdram);
        }
    }
    return p;
}

static unsigned int AllocTextureSlotOrEvict()
{
    unsigned int id = AllocTextureSlot();
    if (!id && g_gxm_inited)
    {
        ReclaimGpuMemory();
        EvictCachedTextures(0U, 1U, false, 64U, "tex_slots");
        FlushAllDeferredFreesNow();
        id = AllocTextureSlot();
    }
    return id;
}

static void RestartStreamRing()
{
    g_opaque_grid = {};
    ++g_perf.ring_overflows;
    MikuPan_GPUFlushRenderPass();
    TimedGxmFinish(__func__);
    g_ring_offset = 0;
}

int MikuPan_GPUPrepareIndexedStream(unsigned int vertex_bytes, unsigned int index_bytes)
{
    // Both uploads use 16-byte alignment. A wrap between them would fence
    // earlier draws, but not the draw that still needs these vertices.
    if (!g_ring_base || !vertex_bytes || !index_bytes || vertex_bytes > kRingSliceBytes)
        return 0;
    const size_t padded = (vertex_bytes + 15U) & ~15U;
    if (index_bytes > kRingSliceBytes - padded)
        return 0;
    const size_t start = (g_ring_offset + 15U) & ~(size_t)15U;
    if (start + padded + index_bytes > kRingSliceBytes)
        RestartStreamRing();
    return 1;
}

static void *TryGridIndices(unsigned id, unsigned size, const void *data)
{
    static_assert(OpaqueHeatGrid::vertex_bytes % 16 == 0,
                  "Full deform grid vertex payload must be 16-byte aligned");
    // Check the next ring address without advancing it. The immutable
    // block replaces only the immediately adjacent full-grid index upload.
    if (!g_ring_base || (g_grid_indices.owner && g_grid_indices.owner != id))
        return nullptr;
    const auto *next = g_ring_base + (g_frame_index % kRingSlots) * kRingSliceBytes + g_ring_offset;
    if (!g_opaque_grid.adjacent(next, size) || !g_opaque_grid.trusted(data))
        return nullptr;
    if (!g_grid_indices.ptr)
    {
        g_grid_indices.ptr = g_lpddr_heap.Alloc(size, 16U);
        if (!g_grid_indices.ptr)
            return nullptr;
        g_grid_indices.owner = id;
        CopyToGpuMemory(g_grid_indices.ptr, data, size);
        ++g_stats.buffer_uploads;
        ++g_perf.buffer_uploads;
        g_stats.buffer_upload_bytes += size;
        g_perf.buffer_upload_bytes += size;
        if (g_trace_mark_scenes)
            MikuPan_TraceUpload(0, size);
    }
    g_opaque_grid.ib = g_grid_indices.ptr;
    return g_grid_indices.ptr;
}

static bool TryUploadBuffer(unsigned int id, unsigned int size, const void *data,
                            unsigned int mesh_vao)
{
    if (id == 0 || id >= kMaxBuffers || !g_buffers[id].used || !data || size == 0)
    {
        g_opaque_grid = {};
        return false;
    }

    DropMonoColors(g_buffers[id]);
    g_indexed_uv.invalidate(id);
    g_buffers[id].static_rgb = false;
    g_buffer_gray_color[id] = false;
    g_buffers[id].uv_stride = 0;
    if (g_spot_bounds) g_spot_bounds[id].stride = 0;
    void *&current = g_buffer_data[id];
    BufferEntry &b = g_buffers[id];

    /* ONLY huge shared template streaming buffers (>= 512 KiB, always re-uploaded immediately
     * before drawing via MikuPan_StreamUploadFull) may live in the ephemeral per-frame ring.
     * MeshCache buffers (< 512 KiB) MUST stay in persistent LPDDR because MikuPan_MeshCache_StreamVbo
     * hash-dedupes unchanged frames and skips re-uploading across many frames! */
    if (!b.is_streaming && b.capacity >= 512U * 1024U)
    {
        if (current)
        {
            DeferFreeGpuMem(current, b.is_cdram);
            current = nullptr;
        }
        DropRetiredBlocks(b, false);
        b.block_cap = 0;
        b.is_streaming = true;
    }

    if (b.is_streaming)
    {
        if (size == OpaqueHeatGrid::indices * sizeof(uint16_t) && g_opaque_grid.vb)
        {
            if (void *indices = TryGridIndices(id, size, data))
            {
                current = indices;
                b.size = size;
                return true;
            }
        }
        ++g_stats.buffer_uploads;
        ++g_perf.buffer_uploads;
        g_stats.buffer_upload_bytes += size;
        g_perf.buffer_upload_bytes += size;
        void *dst = AllocRing(size, 16U);
        if (!dst)
        {
            /* Emergency flush if a huge frame fills the 2 MiB slice. */
            RestartStreamRing();
            dst = AllocRing(size, 16U);
        }
        if (dst)
        {
            CopyToGpuMemory(dst, data, size);
            if (g_trace_mark_scenes)
                MikuPan_TraceUpload(0, size);
            current = dst;
            b.size = size;
        }
        if (g_opaque_grid.vb || OpaqueHeatGrid::vertexSize(size))
            g_opaque_grid.uploaded(dst, size, data);
        return dst != nullptr;
    }

    ++g_stats.buffer_uploads;
    ++g_perf.buffer_uploads;
    g_stats.buffer_upload_bytes += size;
    g_perf.buffer_upload_bytes += size;

    if (g_opaque_grid.vb)
        g_opaque_grid = {};
    /* Persistent buffer (MeshCache VBO/IBO/stream VBO): the new bytes always go
     * to a block no draw submitted in the last kRingSlots frames can read, so
     * every earlier draw keeps its data (two uploads in one frame included).
     * The previous block is retired, not freed: once the GPU window has
     * passed, this buffer's next upload writes it again in place. */
    /* Keep the current block until the replacement exists. The only
     * exception is an undersized mesh buffer after the GPU is idle:
     * the mesh caller can explicitly cancel its draw on failure. */
    bool is_cdram = false;
    size_t dst_cap = 0;
    void *dst = TakeRetiredBlock(b, size, &dst_cap, &is_cdram);
    if (!dst)
    {
        /* Small slack so a stream whose size wobbles keeps fitting its blocks. */
        const size_t want = ((size_t)size + 63U) & ~(size_t)63U;
        dst = AllocGpuMem(want, false, 16U, &is_cdram);
        if (!dst)
            dst = AllocGpuMem(want, true, 16U, &is_cdram);
        dst_cap = want;
        if (!dst)
        {
            ReclaimGpuMemory();
            if (mesh_vao && current && size > b.block_cap)
            {
                FreeUnusedGpuMem(current, b.is_cdram);
                current = nullptr;
                b.size = 0;
                b.block_cap = 0;
            }
            dst = AllocGpuMem(size, false, 16U, &is_cdram);
            if (!dst)
                dst = AllocGpuMem(size, true, 16U, &is_cdram);
            if (!dst && g_gxm_inited)
            {
                const size_t want =
                    (size_t)size * 4U > 4U * 1024U * 1024U ? (size_t)size * 4U : 4U * 1024U * 1024U;
                if (EvictCachedTextures(want, 1U, false, 0U, "buf_alloc") > 0)
                {
                    FlushAllDeferredFreesNow();
                    dst = AllocGpuMem(size, false, 16U, &is_cdram);
                    if (!dst)
                        dst = AllocGpuMem(size, true, 16U, &is_cdram);
                }
                if (!dst)
                {
                    EvictCachedTextures(std::numeric_limits<size_t>::max(), 1U, false, 0U,
                                        "buf_alloc_all");
#ifdef MIKUPAN_VITA_MESH_REFRESH
                    MikuPan_MeshCache_TrimIdle();
#endif
                    FlushAllDeferredFreesNow();
                    dst = AllocGpuMem(size, false, 16U, &is_cdram);
                    if (!dst)
                        dst = AllocGpuMem(size, true, 16U, &is_cdram);
                }
            }
            dst_cap = size;
            if (!dst && current && size <= b.block_cap)
            {
                /* The GPU is idle after sceGxmFinish, so the current block
                 * can be rewritten in place. */
                CopyToGpuMemory(current, data, size);
                if (g_trace_mark_scenes)
                    MikuPan_TraceUpload(0, size);
                b.size = size;
                return true;
            }
        }
    }
    if (!dst)
    {
        // ReclaimGpuMemory has just finished the GPU and drained retired
        // blocks. A checked upload failure invalidates this entire private
        // VAO. Let the individual retries see the original free spans before
        // they place any smaller allocations. Keep the IDs for cache cleanup.
        if (mesh_vao && mesh_vao < kMaxVaos && g_vaos[mesh_vao].used)
        {
            const VaoEntry &v = g_vaos[mesh_vao];
            auto release = [](unsigned int slot) {
                if (!slot || slot >= kMaxBuffers || !g_buffer_data[slot]) return;
                BufferEntry &buf = g_buffers[slot];
                if (!buf.used || buf.is_streaming) return;
                DropMonoColors(buf);
                g_buffer_gray_color[slot] = false;
                FreeUnusedGpuMem(g_buffer_data[slot], buf.is_cdram);
                g_buffer_data[slot] = nullptr;
                buf.size = buf.block_cap = 0;
            };
            for (unsigned int i = 0; i < v.num_buffers; ++i) release(v.buffers[i]);
            release(v.ibo);
        }
        static unsigned int s_upload_fail_logs = 0;
        if (s_upload_fail_logs < 16U)
        {
            ++s_upload_fail_logs;
            MikuPan_DiagLogDeferred("GXM: buffer %u upload of %u B failed (LPDDR and CDRAM full); retained %lu B",
                                    id, size, (unsigned long)b.size);
        }
        return false;
    }
    RetireCurrentBlock(id, b);
    CopyToGpuMemory(dst, data, size);
    if (g_trace_mark_scenes)
        MikuPan_TraceUpload(0, size);
    current = dst;
    b.size = size;
    b.block_cap = dst_cap;
    b.is_cdram = is_cdram;
    b.static_rgb = mesh_vao && mesh_vao < kMaxVaos && StaticColorBuffer(g_vaos[mesh_vao]) == id;
    return true;
}

void MikuPan_GPUUploadBuffer(unsigned int id, unsigned int size, const void *data)
{
    TryUploadBuffer(id, size, data, 0);
}

#ifdef MIKUPAN_VITA_MESH_REFRESH
int MikuPan_GPUUploadMeshBuffer(unsigned int id, unsigned int size, const void *data,
                                unsigned int mesh_vao)
{
    if (!TryUploadBuffer(id, size, data, mesh_vao)) return 0;
    if (mesh_vao && mesh_vao < kMaxVaos)
    {
        const auto &v = g_vaos[mesh_vao];
        g_indexed_uv.spots.immutable[id]=!g_buffers[id].is_streaming;
        const unsigned slot=MeshUvSlot(v);
        if (slot<4 && slot<v.num_buffers && v.buffers[slot]==id && !g_buffers[id].is_streaming)
        {
            auto &buffer=g_buffers[id];
            buffer.uv_stride=slot==0?32:8;
            buffer.uv.build(data,size,buffer.uv_stride);
        }
        if (id==v.ibo && !g_buffers[id].is_streaming && slot<4 && slot<v.num_buffers)
        {
            const unsigned uv=v.buffers[slot];
            if (uv && uv<kMaxBuffers) {
                const auto &b=g_buffers[uv];
                if (b.used && !b.is_streaming && !b.is_cdram && b.uv_stride==(slot==0?32u:8u) &&
                    b.uv.valid() && b.uv.tiled())
                    g_indexed_uv.build(uv,id,g_buffer_data[uv],b.size,b.uv_stride,data,size);
            }
        }
        if (StaticColorBuffer(v) == id)
            g_buffer_gray_color[id] = StaticColorsAreGray(data, size);
        if (g_spot_bounds && v.used && v.num_buffers && v.buffers[0] == id)
        {
            const unsigned stride = StaticPositionStride(v.pipeline_type);
            if (stride) SpotClip::Build(g_spot_bounds[id], data, size, stride);
        }
    }
    return 1;
}
#endif

// The two light sections contain 27 and 19 vectors. Compare their raw
// bytes, including signed zeros and NaN payloads, before advancing their
// independent generation counters. The packed source can be unaligned.
template<size_t Bytes>
static inline bool LightSectionChanged(const uint8_t *dst, const uint8_t *src)
{
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    static_assert(Bytes % 32 == 16);
    uint8x16_t a = veorq_u8(vld1q_u8(dst), vld1q_u8(src));
    uint8x16_t b = vdupq_n_u8(0);
    for (size_t i = 16; i < Bytes; i += 32)
    {
        const auto x = vld1q_u8_x2(dst + i);
        const auto y = vld1q_u8_x2(src + i);
        a = vorrq_u8(a, veorq_u8(x.val[0], y.val[0]));
        b = vorrq_u8(b, veorq_u8(x.val[1], y.val[1]));
    }
    const uint32x4_t diff = vreinterpretq_u32_u8(vorrq_u8(a, b));
    const uint32x2_t pair = vorr_u32(vget_low_u32(diff), vget_high_u32(diff));
    return vget_lane_u32(vpmax_u32(pair, pair), 0) != 0;
#else
    return memcmp(dst, src, Bytes) != 0;
#endif
}

static void UpdateLightSections(const void *data, bool lights_dirty, bool spots_dirty, bool alpha_dirty)
{
    if (g_lights_exposed)
    {
        ++g_lights_gen;
        ++g_spots_gen;
        ++g_surface_gen;
        if (data != &g_lights)
            memcpy(&g_lights, data, sizeof(g_lights));
        return;
    }
    constexpr size_t spots = offsetof(MikuPan_LightData, uSpotCount);
    constexpr size_t alpha = offsetof(MikuPan_LightData, uMaterialAlpha);
    static_assert(alpha + sizeof(g_lights.uMaterialAlpha) == sizeof(g_lights));
    const auto *src = static_cast<const uint8_t *>(data);
    auto *dst = reinterpret_cast<uint8_t *>(&g_lights);
    if (lights_dirty && LightSectionChanged<spots>(dst, src))
    {
        ++g_lights_gen;
        memcpy(dst, src, spots);
    }
    if (spots_dirty && LightSectionChanged<alpha - spots>(dst + spots, src + spots))
    {
        ++g_spots_gen;
        memcpy(dst + spots, src + spots, alpha - spots);
    }
    if (alpha_dirty && memcmp(dst + alpha, src + alpha, sizeof(g_lights.uMaterialAlpha)))
    {
        ++g_surface_gen;
        memcpy(dst + alpha, src + alpha, sizeof(g_lights.uMaterialAlpha));
    }
}

extern "C" void MikuPan_GxmUpdateBakedLights(const MikuPan_LightData *data,
                                             bool lights, bool spots, bool alpha)
{
    static const MikuPan_LightData *source;
    static MikuPan_GPUTarget target;
    if (!g_baked_lights_valid || source != data || target != g_target)
    {
        source = data;
        target = g_target;
        lights = spots = alpha = true;
    }
    if (lights || spots || alpha)
        UpdateLightSections(data, lights, spots, alpha);
    g_baked_lights_valid = !g_lights_exposed;
}

void MikuPan_GPUUpdateUniformCPUBuffer(unsigned int id, unsigned int size, const void *data)
{
    (void)id;
    if (!data || size == 0)
        return;
    if (size == sizeof(MikuPan_LightData))
    {
        g_baked_lights_valid = false;
        UpdateLightSections(data, true, true, true);
    }
    else if (size == sizeof(MikuPan_MaterialData))
        memcpy(&g_material, data, size);
}

/* Classify RGBA8 alpha for blend/shader selection: has_cutout when any texel
 * has alpha <= 1, has_semi when any texel has 1 < alpha < 245. Stops early
 * once both are known. A row whose minimum alpha is >= 245 has neither, so
 * opaque rows (every FMV frame) cost one min pass and no classification. */
static void ScanRgba8AlphaFlags(const uint8_t *src, size_t src_pitch, int width, int height,
                                bool *out_cutout, bool *out_semi)
{
    bool any_cutout = false;
    bool any_semi = false;
    for (int y = 0; y < height && (!any_cutout || !any_semi); ++y)
    {
        const uint8_t *srow = src + (size_t)y * src_pitch;
        unsigned int min_a = 255U;
        for (int x = 0; x < width; ++x)
        {
            const unsigned int a = srow[x * 4 + 3];
            min_a = (a < min_a) ? a : min_a;
        }
        if (min_a >= 245U)
            continue;
        unsigned int cut = 0;
        unsigned int semi = 0;
        for (int x = 0; x < width; ++x)
        {
            const unsigned int a = srow[x * 4 + 3];
            cut |= (a <= 1U);
            semi |= ((a - 2U) < 243U);
        }
        any_cutout = any_cutout || (cut != 0);
        any_semi = any_semi || (semi != 0);
    }
    *out_cutout = any_cutout;
    *out_semi = any_semi;
}

struct GxmIndexedImage
{
    const uint32_t *palette;
    int width;
    int height;
    bool packed;
};

// Indexed uploads are zero-padded outside the source image, as in
// GxmIndexedEdge. Read only the original CPU data, never the GXM texture.
struct UploadAlpha
{
    const uint8_t *src;
    size_t pitch;
    const GxmIndexedImage *image;

    unsigned operator()(int x, int y) const
    {
        if (!image) return src[y*pitch + x*4 + 3];
        if (x>=image->width || y>=image->height) return 0;
        const auto *row=src+y*pitch;
        const unsigned index=image->packed ? (row[x/2]>>((x&1)*4))&15 : row[x];
        return image->palette[index]>>24;
    }
};

static void CacheHud(unsigned id, int w, int h, UploadAlpha alpha)
{
    if (w<128 || h<128) return;
    auto &entry=g_pipeline.hud[id%256];
    entry={id,{}};
    for (int y=0;y<h;++y)
    {
        auto &row=entry.grid.rows[32*y/h];
        if (row==UINT32_MAX) continue;
        for (int cell=0;cell<32;++cell)
        {
            if (row & (1u<<cell)) continue;
            const int end=((cell+1)*w+31)/32;
            for (int x=(cell*w+31)/32;x<end;++x)
                if (alpha(x,y)) { row|=1u<<cell; break; }
        }
    }
}

static unsigned int CreateTextureInternal(int width, int height, const void *pixels, int pitch,
                                          int repeat, bool is_r8, bool is_render_target,
                                          const GxmIndexedImage *indexed = nullptr)
{
    if (width <= 0 || height <= 0)
        return 0;
    ++g_stats.texture_creates;
    ++g_perf.texture_creates;
    unsigned int id = AllocTextureSlotOrEvict();
    if (!id)
        return 0;

    TextureEntry &t = g_textures[id];
    t.width = width;
    t.height = height;
    t.is_r8 = is_r8;
    t.is_render_target = is_render_target;
    t.write_serial = ++g_texture_write_serial;
    t.repeat = (repeat != 0);

    const size_t bpp = is_r8 ? 1U : 4U;
    const bool use_rt_tiled = (is_render_target && !is_r8 && ((width & 31) == 0) && ((height & 31) == 0));
    const bool use_pot_swizzled = (!is_render_target && !is_r8 && pixels != nullptr &&
                                   IsPot(width) && IsPot(height) && width >= 8 && height >= 8);
    const bool use_pot_linear = (!use_pot_swizzled && !is_render_target && IsPot(width) && IsPot(height) && width >= 8);
    t.is_swizzled = use_pot_swizzled;
    t.is_tiled = use_rt_tiled;
    if (use_rt_tiled)
        t.stride_px = width;
    else if (is_render_target)
        t.stride_px = (int)((width + 63) & ~63);
    else if (use_pot_swizzled || use_pot_linear)
        t.stride_px = width;
    else
        t.stride_px = (int)((width + 7) & ~7);

    t.byte_stride = (size_t)t.stride_px * bpp;
    const size_t total_bytes = t.byte_stride * (size_t)height;
    t.alloc_bytes = total_bytes;
    t.last_used_frame = g_frame_index;

    t.data = AllocTextureMem(total_bytes, true, (is_render_target || use_pot_swizzled) ? 64U : 16U,
                             &t.is_cdram, is_render_target);
    if (!t.data)
    {
        static unsigned int s_tex_alloc_fails = 0;
        static uint32_t s_last_tex_fail_log_frame = 0;
        ++s_tex_alloc_fails;
        if (s_tex_alloc_fails <= 8U || (uint32_t)(g_frame_index - s_last_tex_fail_log_frame) >= 300U)
        {
            s_last_tex_fail_log_frame = g_frame_index;
            MikuPan_DiagLogDeferred("GXM: texture alloc %dx%d (%lu B) failed! (total=%u)",
                                    width, height, (unsigned long)total_bytes, s_tex_alloc_fails);
        }
        t.used = false;
        if (g_live_textures > 0)
            --g_live_textures;
        return 0;
    }

    if (pixels)
    {
        if (g_trace_mark_scenes)
            MikuPan_TraceUpload(1, (size_t)width * height * bpp);
        const uint8_t *src = (const uint8_t *)pixels;
        const size_t src_pitch = (pitch > 0) ? (size_t)pitch : (size_t)width * bpp;
        bool any_cutout = false;
        bool any_semi = false;
        if (!is_r8 && !indexed)
            ScanRgba8AlphaFlags(src, src_pitch, width, height, &any_cutout, &any_semi);
        if (indexed)
        {
            if (indexed->packed)
                GxmSwizzleIndexed<true>((uint32_t *)t.data, src, indexed->palette, width, height,
                                         &any_cutout, &any_semi, indexed->width, indexed->height);
            else
                GxmSwizzleIndexed<false>((uint32_t *)t.data, src, indexed->palette, width, height,
                                          &any_cutout, &any_semi, indexed->width, indexed->height);
        }
        else if (use_pot_swizzled)
        {
            SwizzleRgba8Pot((uint32_t *)t.data, src, src_pitch, (uint32_t)width, (uint32_t)height);
        }
        else
        {
            uint8_t *dst = (uint8_t *)t.data;
            const size_t row_bytes = (size_t)width * bpp;
            for (int y = 0; y < height; ++y)
                CopyToGpuMemory(dst + (size_t)y * t.byte_stride, src + (size_t)y * src_pitch, row_bytes);
        }
        if (!is_r8 && !is_render_target)
            t.alpha.scan(width,height,UploadAlpha{src,src_pitch,indexed});
        if (!is_r8 && !is_render_target && any_cutout)
            CacheHud(id,width,height,{src,src_pitch,indexed});
        t.has_cutout = is_r8 ? false : any_cutout;
        t.has_semi_alpha = is_r8 ? false : any_semi;
    }
    else
    {
        memset(t.data, 0, total_bytes);
        t.has_cutout = false;
        t.has_semi_alpha = !is_r8;
    }

    const SceGxmTextureFormat tfmt = is_r8 ? SCE_GXM_TEXTURE_FORMAT_U8_R
                                           : SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    int rc;
    if (use_rt_tiled)
    {
        rc = sceGxmTextureInitTiled(&t.gxm_tex, t.data, tfmt,
                                    (unsigned int)width, (unsigned int)height, 0);
        sceGxmTextureSetUAddrMode(&t.gxm_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&t.gxm_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    }
    else if (use_pot_swizzled)
    {
        rc = sceGxmTextureInitSwizzled(&t.gxm_tex, t.data, tfmt,
                                       (unsigned int)width, (unsigned int)height, 0);
        SceGxmTextureAddrMode addr = t.repeat ? SCE_GXM_TEXTURE_ADDR_REPEAT : SCE_GXM_TEXTURE_ADDR_CLAMP;
        sceGxmTextureSetUAddrMode(&t.gxm_tex, addr);
        sceGxmTextureSetVAddrMode(&t.gxm_tex, addr);
    }
    else if (use_pot_linear)
    {
        rc = sceGxmTextureInitLinear(&t.gxm_tex, t.data, tfmt,
                                     (unsigned int)width, (unsigned int)height, 0);
        SceGxmTextureAddrMode addr = t.repeat ? SCE_GXM_TEXTURE_ADDR_REPEAT : SCE_GXM_TEXTURE_ADDR_CLAMP;
        sceGxmTextureSetUAddrMode(&t.gxm_tex, addr);
        sceGxmTextureSetVAddrMode(&t.gxm_tex, addr);
    }
    else
    {
        rc = sceGxmTextureInitLinearStrided(&t.gxm_tex, t.data, tfmt,
                                            (unsigned int)width, (unsigned int)height,
                                            (unsigned int)t.byte_stride);
        sceGxmTextureSetUAddrMode(&t.gxm_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&t.gxm_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    }
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: TextureInit(%dx%d r8=%d) failed: 0x%08x", width, height, is_r8 ? 1 : 0, (unsigned)rc);
    }
    t.static_rgba = rc == 0 && pixels && !is_render_target && !is_r8;
    if (use_rt_tiled || use_pot_swizzled || use_pot_linear)
        sceGxmTextureSetMinFilter(&t.gxm_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(&t.gxm_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);

    if (is_render_target)
    {
        const SceGxmColorFormat cfmt = is_r8 ? SCE_GXM_COLOR_FORMAT_U8_R
                                             : SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR;
        sceGxmColorSurfaceInit(&t.color_surf, cfmt,
                               use_rt_tiled ? SCE_GXM_COLOR_SURFACE_TILED : SCE_GXM_COLOR_SURFACE_LINEAR,
                               SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
                               (unsigned int)width, (unsigned int)height,
                               (unsigned int)t.stride_px, t.data);
    }
    return id;
}

unsigned int MikuPan_GPUCreateTextureFromSurface(SDL_Surface *surface)
{
    if (!surface)
        return 0;
    SDL_Surface *conv = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_ABGR8888);
    if (!conv)
        return 0;
    unsigned int id = MikuPan_GPUCreateTextureRGBA8(conv->w, conv->h, conv->pixels, conv->pitch, 0, 0);
    SDL_DestroySurface(conv);
    return id;
}

int MikuPan_VitaGpuCanPreloadTexture(int width, int height)
{
    // Called immediately before CreateTextureInternal on the render thread.
    // Leave at least a full 512x512 RGBA upload and spare slots for the HUD.
    // A fitting CDRAM block also avoids a synchronous GPU idle or eviction.
    const size_t bytes = (size_t)((width + 7) & ~7) * height * 4;
    size_t largest, blocks;
    g_cdram_heap.Stats(&largest, &blocks);
    if (largest < bytes + 1024U * 1024U)
        return 0;

    unsigned int free_slots = 0;
    for (unsigned int i = 1; i < kMaxTextures; ++i)
        if (!g_textures[i].used && ++free_slots > 16)
            return 1;
    return 0;
}

unsigned int MikuPan_GPUCreateTextureRGBA8(int width, int height, const void *pixels,
                                           int pitch, int repeat, int mipmaps)
{
    (void)mipmaps;
    return CreateTextureInternal(width, height, pixels, pitch, repeat, false, false);
}

unsigned int MikuPan_GPUCreateTextureIndexed(int width, int height, const uint8_t *indices,
                                               const uint32_t *palette, int colors,
                                               int image_width, int image_height)
{
    if (!indices || !palette || (colors != 16 && colors != 256) ||
        width < 16 || height < 16 || width > 4096 || height > 4096 ||
        !IsPot(width) || !IsPot(height) ||
        image_width <= 0 || image_height <= 0 || image_width > width || image_height > height ||
        (colors == 16 && (image_width & 1)))
        return 0;
    const GxmIndexedImage image{palette, image_width, image_height, colors == 16};
    const int pitch = image.packed ? image_width / 2 : image_width;
    return CreateTextureInternal(width, height, indices, pitch, 1, false, false, &image);
}

unsigned int MikuPan_GPUCreateTextureR8Target(int width, int height)
{
    return CreateTextureInternal(width, height, nullptr, 0, 0, true, true);
}

unsigned int MikuPan_GPUCreateRenderTextureRGBA8(int width, int height)
{
    return CreateTextureInternal(width, height, nullptr, 0, 0, false, true);
}

unsigned int MikuPan_GPUCreateDepthTexture(int width, int height)
{
    if (width <= 0 || height <= 0)
        return 0;
    ++g_stats.texture_creates;
    ++g_perf.texture_creates;
    unsigned int id = AllocTextureSlotOrEvict();
    if (!id)
        return 0;

    TextureEntry &t = g_textures[id];
    t.width = width;
    t.height = height;
    t.is_depth = true;
    const int sw = (width + 31) & ~31;
    const int sh = (height + 31) & ~31;
    t.stride_px = sw;
    t.byte_stride = (size_t)sw * 4U;
    const size_t total = (size_t)sw * (size_t)sh * 4U;
    t.alloc_bytes = total;
    t.last_used_frame = g_frame_index;
    t.data = AllocTextureMem(total, true, 64U, &t.is_cdram, true);
    if (!t.data)
    {
        t.used = false;
        if (g_live_textures > 0)
            --g_live_textures;
        return 0;
    }
    sceGxmDepthStencilSurfaceInit(&t.depth_surf,
                                  SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
                                  SCE_GXM_DEPTH_STENCIL_SURFACE_TILED,
                                  (unsigned int)sw, t.data, nullptr);
    /* Preserve depth across mid-frame split scenes (shadow / mirror / screen-copy)! */
    sceGxmDepthStencilSurfaceSetForceLoadMode(&t.depth_surf, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
    sceGxmDepthStencilSurfaceSetForceStoreMode(&t.depth_surf, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
    return id;
}

void MikuPan_GPUReleaseTexture(unsigned int id)
{
    if (id == 0 || id >= kMaxTextures || !g_textures[id].used)
        return;
    TextureEntry &t = g_textures[id];
    if (g_pipeline.hud[id%256].id==id) g_pipeline.hud[id%256].id=0;
    DropMonoSampler(t);
    if (t.rt)
    {
        MikuPan_GPUFlushRenderPass();
        TimedGxmFinish(__func__);
        sceGxmDestroyRenderTarget(t.rt);
        t.rt = nullptr;
    }
    if (t.data)
        DeferFreeGpuMem(t.data, t.is_cdram);
    for (int s = 0; s < 3; ++s)
    {
        if (g_bound_tex[s] == id)
            g_bound_tex[s] = 0;
    }
    InvalidateGxmTextureCacheId(id);
    t = TextureEntry{};
    if (g_live_textures > 0)
        --g_live_textures;
}

void *MikuPan_GPUGetTextureHandle(unsigned int id)
{
    return (void *)(uintptr_t)id;
}

void MikuPan_GPUSetSamplerNearestOverride(int enabled)
{
    g_sampler_nearest_override = enabled ? 1 : 0;
}

/* Re-points a linear RGBA8 texture descriptor at new memory. Keeps the U/V
 * address modes and filters of the current descriptor and uses the same init
 * call the texture was created with (InitLinear for POT >= 8 wide, strided
 * otherwise). The descriptor is only replaced when the init succeeds. */
static bool ReinitLinearTexture(TextureEntry &t, void *mem)
{
    const SceGxmTextureAddrMode u = sceGxmTextureGetUAddrMode(&t.gxm_tex);
    const SceGxmTextureAddrMode v = sceGxmTextureGetVAddrMode(&t.gxm_tex);
    const SceGxmTextureFilter fmag = sceGxmTextureGetMagFilter(&t.gxm_tex);
    const SceGxmTextureFormat tfmt = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    SceGxmTexture tex;
    int rc;
    const bool linear = IsPot(t.width) && IsPot(t.height) && t.width >= 8;
    if (linear)
        rc = sceGxmTextureInitLinear(&tex, mem, tfmt, (unsigned int)t.width, (unsigned int)t.height, 0);
    else
        rc = sceGxmTextureInitLinearStrided(&tex, mem, tfmt, (unsigned int)t.width, (unsigned int)t.height,
                                            (unsigned int)t.byte_stride);
    if (rc != 0)
        return false;
    sceGxmTextureSetUAddrMode(&tex, u);
    sceGxmTextureSetVAddrMode(&tex, v);
    if (linear)
        sceGxmTextureSetMinFilter(&tex, sceGxmTextureGetMinFilter(&t.gxm_tex));
    sceGxmTextureSetMagFilter(&tex, fmag);
    t.gxm_tex = tex;
    /* Force BindSamplerSlot to reapply the nearest override on next use. */
    t.last_nearest = -1;
    return true;
}

static void UploadTextureRGBA8(unsigned int id, int width, int height,
                               const void *pixels, int pitch, bool known_opaque)
{
    if (id == 0 || id >= kMaxTextures || !g_textures[id].used || !pixels)
        return;
    ++g_stats.texture_uploads;
    ++g_perf.texture_uploads;
    TextureEntry &t = g_textures[id];
    t.last_used_frame = g_frame_index;
    if (width != t.width || height != t.height || !t.data)
        return;
    DropMonoSampler(t);
    if (g_pipeline.hud[id%256].id==id) g_pipeline.hud[id%256].id=0;
    t.static_rgba = false; // subsequent uploads, including movie frames, are dynamic
    InvalidateGxmTextureCacheId(id);
    if (g_trace_mark_scenes)
        MikuPan_TraceUpload(1, (size_t)width * height * 4U);
    MarkTextureWritten(id);
    const uint8_t *src = (const uint8_t *)pixels;
    const size_t src_pitch = (pitch > 0) ? (size_t)pitch : (size_t)width * 4U;
    const size_t total_bytes = t.byte_stride * (size_t)height;

    /* New pixels can change the alpha classification that drives cutout
     * shader selection and the blend-off shortcut for mesh draws. */
    if (known_opaque)
    {
        t.has_cutout = false;
        t.has_semi_alpha = false;
    }
    else if (!t.is_r8)
        ScanRgba8AlphaFlags(src, src_pitch, width, height, &t.has_cutout, &t.has_semi_alpha);

    t.alpha={};
    if (!t.is_r8 && !t.is_render_target)
    {
        if (known_opaque) t.alpha={0,0};
        else t.alpha.scan(width,height,UploadAlpha{src,src_pitch,nullptr});
    }
    if (!t.is_r8 && !t.is_render_target && t.has_cutout)
        CacheHud(id,width,height,{src,src_pitch,nullptr});

    /* Up to two frames of draws that sample this texture may still be queued
     * on the GPU, so writing t.data in place tears FMV frames and other
     * per-frame textures. Orphan the backing instead: write into a fresh
     * block, point the descriptor at it, and free the old block once the ring
     * slot retires. sceGxmSetFragmentTexture copies the descriptor into the
     * command stream, so queued draws keep sampling the old block. Render
     * targets, depth, R8 and tiled surfaces keep the in-place path (their
     * surfaces reference t.data). If the heap is full, fall back to in place. */
    void *dst_mem = t.data;
    bool dst_cdram = t.is_cdram;
    if (!t.is_render_target && !t.is_depth && !t.is_r8 && !t.is_tiled)
    {
        bool nb_cdram = false;
        void *nb = AllocTextureMem(total_bytes, true, 64U, &nb_cdram, false);
        if (nb)
        {
            dst_mem = nb;
            dst_cdram = nb_cdram;
        }
    }
    bool orphaned = (dst_mem != t.data);

    if (t.is_swizzled)
    {
        /* This is a dynamic texture that was created as one-shot static data
         * (swizzled for cheaper sampling), but is being updated every frame.
         * Instead of running the expensive CPU swizzle on every upload, demote
         * the texture to linear sampling ONCE. This is always valid for
         * swizzled textures: they were only created swizzled when both
         * dimensions are powers of two and >= 8, which is exactly the
         * constraint sceGxmTextureInitLinear uses elsewhere in this file, and
         * the backing allocation is byte-identical (stride_px == width, no
         * extra 8-pixel alignment padding). Re-applying the U/V address modes
         * (from the creation-time repeat flag) and the min/mag filters below
         * keeps sampling behaviour identical apart from the swizzle. */
        SceGxmTextureFormat tfmt = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
        SceGxmTexture tex;
        if (sceGxmTextureInitLinear(&tex, dst_mem, tfmt,
                                    (unsigned int)width, (unsigned int)height, 0) == 0)
        {
            SceGxmTextureAddrMode addr = t.repeat ? SCE_GXM_TEXTURE_ADDR_REPEAT
                                                 : SCE_GXM_TEXTURE_ADDR_CLAMP;
            sceGxmTextureSetUAddrMode(&tex, addr);
            sceGxmTextureSetVAddrMode(&tex, addr);
            sceGxmTextureSetMinFilter(&tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
            sceGxmTextureSetMagFilter(&tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
            t.gxm_tex = tex;
            t.is_swizzled = false;
            /* Force BindSamplerSlot to reapply the nearest override on next use. */
            t.last_nearest = -1;
        }
        else
        {
            /* Demotion rejected: keep the swizzled layout. */
            if (orphaned && sceGxmTextureSetData(&t.gxm_tex, dst_mem) != 0)
            {
                FreeUnusedGpuMem(dst_mem, dst_cdram);
                dst_mem = t.data;
                dst_cdram = t.is_cdram;
                orphaned = false;
            }
            SwizzleRgba8Pot((uint32_t *)dst_mem, src, src_pitch, (uint32_t)width, (uint32_t)height);
            if (orphaned)
            {
                DeferFreeGpuMem(t.data, t.is_cdram);
                t.data = dst_mem;
                t.is_cdram = dst_cdram;
            }
            return;
        }
    }
    else if (orphaned && !ReinitLinearTexture(t, dst_mem))
    {
        /* Descriptor unchanged: give the new block back and write in place. */
        FreeUnusedGpuMem(dst_mem, dst_cdram);
        dst_mem = t.data;
        dst_cdram = t.is_cdram;
        orphaned = false;
    }

    uint8_t *dst = (uint8_t *)dst_mem;
    const size_t row_bytes = (size_t)width * 4U;
    if (src_pitch == row_bytes && t.byte_stride == row_bytes)
        CopyToGpuMemory(dst, src, row_bytes * (size_t)height);
    else
        for (int y = 0; y < height; ++y)
            CopyToGpuMemory(dst + (size_t)y * t.byte_stride, src + (size_t)y * src_pitch, row_bytes);

    if (orphaned)
    {
        DeferFreeGpuMem(t.data, t.is_cdram);
        t.data = dst_mem;
        t.is_cdram = dst_cdram;
    }
}

extern "C" unsigned MikuPan_VitaGrainTexture(const unsigned *pixels)
{
    auto &p = g_pipeline;
    if (!pixels) return p.current;
#ifdef MIKUPAN_VITA_LOT4_DIAG
    Lot4::Scope swiz4(Lot4::Swizzle);
#endif
    if (p.grain)
    {
        auto &t = g_textures[p.grain];
        for (unsigned j = 1; j <= kRingSlots; ++j)
        {
            const unsigned slot = (p.cursor + j) % kRingSlots;
            if (p.busy[slot] && g_frame_index - p.sampled[slot] < kRingSlots) continue;
            auto *dst = p.pixels + kGrainBytes*slot;
            if (sceGxmTextureSetData(&t.gxm_tex, dst)) break;
            p.cursor = slot;
            t.data = dst;
            SwizzleRgba8Pot(reinterpret_cast<uint32_t *>(dst),
                            reinterpret_cast<const uint8_t *>(pixels), 512, 128, 128);
            MarkTextureWritten(p.grain);
            InvalidateGxmTextureCacheId(p.grain);
            ++g_stats.texture_uploads;
            ++g_perf.texture_uploads;
            if (g_trace_mark_scenes) MikuPan_TraceUpload(1, kGrainBytes);
            return p.current = p.grain;
        }
    }
    FlushFinder();
    if (!p.fallback)
        p.fallback = MikuPan_GPUCreateTextureRGBA8(128, 128, pixels, 512, 1, 0);
    else
        UploadTextureRGBA8(p.fallback, 128, 128, pixels, 512, false);
    return p.current = p.fallback;
}

void MikuPan_GPUUploadTextureRGBA8(unsigned int id, int width, int height,
                                   const void *pixels, int pitch)
{
    UploadTextureRGBA8(id, width, height, pixels, pitch, false);
}

/* For sources whose alpha is 255 everywhere (FFmpeg RGBA movie frames): skips
 * the alpha classification pass over the whole frame. */
extern "C" void MikuPan_VitaGpuUploadTextureRGBA8Opaque(unsigned int id, int width, int height,
                                                        const void *pixels, int pitch)
{
    UploadTextureRGBA8(id, width, height, pixels, pitch, true);
}

/* --- GPU YUV420p movie path ---------------------------------------------- */
static bool UploadTextureR8Plane(unsigned int id, const void *src, int pitch,
                                 int width, int height)
{
    if (id == 0 || id >= kMaxTextures || !src || pitch <= 0 || width <= 0 ||
        height <= 0)
        return false;

    TextureEntry &t = g_textures[id];
    if (!t.used || !t.is_r8 || !t.data || width != t.width || height != t.height ||
        (size_t)pitch < (size_t)width)
        return false;

    t.last_used_frame = g_frame_index;
    MarkTextureWritten(id);

    const uint8_t *s = (const uint8_t *)src;
    const size_t row_bytes = (size_t)width;

    if ((size_t)pitch == row_bytes && t.byte_stride == row_bytes)
    {
        memcpy(t.data, s, row_bytes * (size_t)height);
        return true;
    }

    uint8_t *d = (uint8_t *)t.data;
    for (int y = 0; y < height; ++y)
        memcpy(d + (size_t)y * t.byte_stride, s + (size_t)y * pitch, row_bytes);
    return true;
}

int MikuPan_VitaGpuMovieYuvCreateRing(int width, int height)
{
    if (width <= 0 || height <= 0 || (width & 1) || (height & 1))
        return 0;
    if (!g_gxm_inited || !g_ctx)
        return 0;
    if (!g_movie_yuv_ready)
    {
        MikuPan_DiagLog("GXM: movie YUV ring unavailable (movie_yuv_f.gxp)");
        return 0;
    }

    if (g_movie_yuv_ring.ready)
    {
        if (g_movie_yuv_ring.width == width && g_movie_yuv_ring.height == height)
            return 1;
        MikuPan_VitaGpuMovieYuvDestroyRing();
    }

    const int planes[3][2] = {{width, height},
                              {width / 2, height / 2},
                              {width / 2, height / 2}};

    for (int s = 0; s < kMovieYuvRingSlots; ++s)
    {
        for (int p = 0; p < 3; ++p)
        {
            const unsigned int id = CreateTextureInternal(
                planes[p][0], planes[p][1], nullptr, 0, 0, true, false);
            if (!id)
            {
                MikuPan_DiagLog("GXM: movie YUV ring alloc failed at slot %d plane %d",
                                s, p);
                MikuPan_VitaGpuMovieYuvDestroyRing();
                return 0;
            }
            g_movie_yuv_ring.ids[s][p] = id;
        }
    }

    g_movie_yuv_ring.width = width;
    g_movie_yuv_ring.height = height;
    g_movie_yuv_ring.slot = 0;
    g_movie_yuv_ring.ready = true;

    const size_t frame_bytes =
        (size_t)width * (size_t)height + 2U * (size_t)planes[1][0] * (size_t)planes[1][1];
    MikuPan_DiagLog("GXM: movie YUV ring %dx%d, %d slots, %.2f MiB (RGBA ring was %.2f MiB)",
                    width, height, kMovieYuvRingSlots,
                    (double)(frame_bytes * kMovieYuvRingSlots) / (1024.0 * 1024.0),
                    (double)((size_t)width * (size_t)height * 4U * kMovieYuvRingSlots) /
                        (1024.0 * 1024.0));
    return 1;
}

void MikuPan_VitaGpuMovieYuvDestroyRing(void)
{
    for (int s = 0; s < kMovieYuvRingSlots; ++s)
    {
        for (int p = 0; p < 3; ++p)
        {
            if (g_movie_yuv_ring.ids[s][p])
            {
                MikuPan_GPUReleaseTexture(g_movie_yuv_ring.ids[s][p]);
                g_movie_yuv_ring.ids[s][p] = 0;
            }
        }
    }

    g_movie_yuv_ring.ready = false;
    g_movie_yuv_ring.width = 0;
    g_movie_yuv_ring.height = 0;
    g_movie_yuv_ring.slot = 0;
}

int MikuPan_VitaGpuMovieYuvUploadFrame(const void *y, int y_stride,
                                       const void *u, int u_stride,
                                       const void *v, int v_stride,
                                       unsigned int out_ids[3])
{
    if (!out_ids || !g_movie_yuv_ring.ready)
        return 0;

    const int slot = g_movie_yuv_ring.slot;
    const int chroma_w = g_movie_yuv_ring.width / 2;
    const int chroma_h = g_movie_yuv_ring.height / 2;

    if (!UploadTextureR8Plane(g_movie_yuv_ring.ids[slot][0], y, y_stride,
                              g_movie_yuv_ring.width, g_movie_yuv_ring.height) ||
        !UploadTextureR8Plane(g_movie_yuv_ring.ids[slot][1], u, u_stride,
                              chroma_w, chroma_h) ||
        !UploadTextureR8Plane(g_movie_yuv_ring.ids[slot][2], v, v_stride,
                              chroma_w, chroma_h))
        return 0;

    ++g_stats.texture_uploads;
    ++g_perf.texture_uploads;
    if (g_trace_mark_scenes)
        MikuPan_TraceUpload(1, (size_t)g_movie_yuv_ring.width *
                                   (size_t)g_movie_yuv_ring.height * 3U / 2U);

    out_ids[0] = g_movie_yuv_ring.ids[slot][0];
    out_ids[1] = g_movie_yuv_ring.ids[slot][1];
    out_ids[2] = g_movie_yuv_ring.ids[slot][2];

    g_movie_yuv_ring.slot = (slot + 1) % kMovieYuvRingSlots;
    return 1;
}

void MikuPan_VitaGpuMovieYuvSetColorimetry(int full_range, int bt709)
{
    if (full_range)
    {
        g_movie_yuv[0] = 1.0f;
        g_movie_yuv[1] = 0.0f;
        g_movie_yuv[2] = 1.0f;
        g_movie_yuv[3] = -128.0f / 255.0f;
    }
    else
    {
        g_movie_yuv[0] = 255.0f / 219.0f;
        g_movie_yuv[1] = -16.0f / 219.0f;
        g_movie_yuv[2] = 255.0f / 224.0f;
        g_movie_yuv[3] = -128.0f / 224.0f;
    }

    if (bt709)
    {
        g_movie_yuv_coef[0] = 1.5748f;
        g_movie_yuv_coef[1] = 0.187324f;
        g_movie_yuv_coef[2] = 0.468124f;
        g_movie_yuv_coef[3] = 1.8556f;
    }
    else
    {
        g_movie_yuv_coef[0] = 1.402f;
        g_movie_yuv_coef[1] = 0.344136f;
        g_movie_yuv_coef[2] = 0.714136f;
        g_movie_yuv_coef[3] = 1.772f;
    }
}

struct ScopedCapture
{
    const bool was_skipping = g_skip_draw;

    explicit ScopedCapture(bool count = true)
    {
        if (was_skipping)
        {
            g_skip_draw = false;
            if (count)
                ++g_stats.skip_captures;
        }
    }

    ~ScopedCapture()
    {
        if (was_skipping)
            g_skip_draw = true;
    }
};

static GxmFsId DrawArraysInternal(unsigned int gl_mode, int first, int count,
                                  const float *solid_color, bool photo_band);

// A previous capture can still be in the target after a failed draw. Only
// a submitted scene may be read, even when notifications are unavailable.
int MikuPan_VitaGpuSubmitPhoto(unsigned int source, unsigned int id,
                               const float *vertices, unsigned int *token)
{
    if (token)
        *token = 0;
    if (!g_ctx || g_skip_draw || g_target != MIKUPAN_GPU_TARGET_SCREEN_COPY ||
        g_target_color_id != id || !id || id >= kMaxTextures ||
        g_bound_tex[0] != source || !source || source >= kMaxTextures ||
        !g_textures[source].used || source == id ||
        !MikuPan_VitaGpuMatchesSpriteUpload(UV4_COLOUR4_POSITION4, vertices, sizeof(float[4][12])))
        return 0;
    const auto &t = g_textures[id];
    if (!t.used || !t.data || t.is_r8 || t.is_depth ||
        DrawArraysInternal(GL_TRIANGLE_STRIP, 0, 4, nullptr, false) == FS_COUNT)
        return 0;
    if (!token || !g_photo_notif_addr || dq::g_armed || !t.is_tiled)
        return FlushRenderPassWithTrace(nullptr) == 0;
    const auto notif = NextPhotoNotification();
    if (FlushRenderPassWithTrace(nullptr, &notif) != 0)
        return 0;
    g_preview_readback = {id, t.write_serial, notif.value};
    *token = notif.value;
    return 1;
}

// 1 complete, 0 still in flight, -1 source no longer available.
static int ReadPhotoPixels(const PhotoReadback &job, int width, int height,
                           unsigned char *out, int wait)
{
    if (!g_photo_notif_addr || !job.completion || !job.texture || job.texture >= kMaxTextures ||
        !out || width <= 0 || height <= 0)
        return -1;
    const auto &t = g_textures[job.texture];
    if (!t.used || !t.data || !t.is_tiled || t.is_r8 || t.is_depth ||
        width > t.width || height > t.height || t.write_serial != job.version)
        return -1;
    if (uint32_t(*g_photo_notif_addr - job.completion) >= 0x80000000u)
    {
        if (!wait)
            return 0;
        return MikuPan_GPUReadTextureRGBA8(job.texture, width, height, out) ? 1 : -1;
    }
    __sync_synchronize();
    ++g_stats.read_rgba8_calls;
    ++g_perf.readbacks;
    GxmReadTiledRgba8((const uint8_t *)t.data, t.stride_px, width, height, out, width);
    return 1;
}

int MikuPan_VitaGpuReadPhoto(unsigned int token, int width, int height,
                             unsigned char *out, int wait)
{
    if (token != g_preview_readback.completion)
        return -1;
    return ReadPhotoPixels(g_preview_readback, width, height, out, wait);
}

int MikuPan_GPUReadTextureRGBA8(unsigned int texture_id, int width, int height,
                                unsigned char *out_rgba)
{
    ScopedCapture capture;
    ++g_stats.read_rgba8_calls;
    ++g_perf.readbacks;
    if (!out_rgba || width <= 0 || height <= 0 || texture_id == 0 || texture_id >= kMaxTextures || !g_textures[texture_id].used)
        return 0;
    TextureEntry &t = g_textures[texture_id];
    if (!t.data || t.is_r8 || t.is_depth)
        return 0;
    if (texture_id == g_scene_color_id && !EnsureSceneClear())
        return 0;
    MikuPan_GPUFlushRenderPass();
    TimedGxmFinish(__func__);
    const int cw = (width < t.width) ? width : t.width;
    const int ch = (height < t.height) ? height : t.height;
    const uint8_t *src = (const uint8_t *)t.data;
    if (t.is_tiled)
    {
        GxmReadTiledRgba8(src, t.stride_px, cw, ch, out_rgba, width);
        return 1;
    }
    if (t.is_swizzled)
    {
        const uint32_t *src32 = (const uint32_t *)src;
        const uint32_t tw = (uint32_t)t.width;
        const uint32_t th = (uint32_t)t.height;
        const uint32_t min_dim = (tw < th) ? tw : th;
        unsigned k = 0;
        while ((1u << k) < min_dim)
            ++k;
        const uint32_t mask = min_dim - 1u;
        const uint32_t shift = 2u * k;
        const uint32_t total = tw * th;
        const bool wide = (tw >= th);
        for (uint32_t i = 0; i < total; ++i)
        {
            uint32_t lx = GxmCompact1By1(i >> 1) & mask;
            uint32_t ly = GxmCompact1By1(i) & mask;
            const uint32_t upper = (i >> shift) << k;
            if (wide)
                lx |= upper;
            else
                ly |= upper;
            if ((int)lx < cw && (int)ly < ch)
            {
                uint32_t px = src32[i];
                memcpy(out_rgba + ((size_t)ly * (size_t)width + (size_t)lx) * 4U, &px, 4U);
            }
        }
        return 1;
    }
    for (int y = 0; y < ch; ++y)
        memcpy(out_rgba + (size_t)y * (size_t)width * 4U, src + (size_t)y * t.byte_stride, (size_t)cw * 4U);
    return 1;
}

#ifdef MIKUPAN_VITA_GRID_TILE_COPY
// The previous 1:1 copy is complete. If its only subsequent scene write
// is an indexed parts grid, only tiles under that grid need refreshing.
// Keep the full quad and viewport so texture interpolation is unchanged.
extern "C" void MikuPan_VitaGpuNoteGridWrite(unsigned int vao, int vertices, int indices, const float box[4])
{
    LastCopy &c = g_last_copy;
    c.grid_serial = 0;
    if (!box || c.partial || !g_in_scene || g_skip_draw || g_target != MIKUPAN_GPU_TARGET_SCENE ||
        g_pending_clear_color || g_pending_clear_depth || g_sampler_nearest_override ||
        !c.src || !c.dst || c.src >= kMaxTextures || c.dst >= kMaxTextures || c.src == c.dst ||
        c.src != g_target_color_id || c.src != g_scene_color_id ||
        c.dst != g_bound_tex[0] || !c.dst_serial || c.dst_serial == UINT32_MAX ||
        g_textures[c.src].write_serial != c.dst_serial + 1u ||
        g_textures[c.dst].write_serial != c.dst_serial || g_textures[c.src].last_nearest != 0 ||
        g_current_shader != HEAT_HAZE_SHADER || g_shader_override >= 0 ||
        !vao || vao >= kMaxVaos || vao != g_bound_vao || !g_vaos[vao].used ||
        g_vaos[vao].pipeline_type != UV4_COLOUR4_POSITION4 ||
        c.w != g_scene_w || c.h != g_scene_h || ((c.w | c.h) & 31) ||
        g_textures[c.src].width != c.w || g_textures[c.src].height != c.h ||
        // The tracked box clamps NDC before projection. Require a full viewport.
        g_viewport[0] || g_viewport[1] || g_viewport[2] != g_logical_scene_w ||
        g_viewport[3] != g_logical_scene_h || g_logical_scene_w <= 0 || g_logical_scene_h <= 0 ||
        vertices < 3 || vertices > 289 || indices < 3 || indices > 1536 ||
        !g_textures[c.src].is_tiled || !g_textures[c.dst].is_tiled)
        return;

    // GPUPrepareIndexedStream reserves space for these adjacent uploads.
    // Reject stale handles or failed uploads without reading uncached RAM.
    const unsigned vb = g_vaos[vao].buffers[0], ib = g_vaos[vao].ibo;
    const size_t vbytes = vertices * sizeof(float[12]), ibytes = indices * sizeof(uint16_t);
    if (!vb || !ib || vb >= kMaxBuffers || ib >= kMaxBuffers ||
        !g_buffers[vb].used || !g_buffers[ib].used ||
        !g_buffers[vb].is_streaming || !g_buffers[ib].is_streaming ||
        g_buffers[vb].size != vbytes || g_buffers[ib].size != ibytes ||
        !g_ring_base || g_ring_offset < vbytes + ibytes)
        return;
    const auto *end = g_ring_base + (g_frame_index % kRingSlots) * kRingSliceBytes + g_ring_offset;
    if (g_buffer_data[ib] != end - ibytes || g_buffer_data[vb] != end - ibytes - vbytes)
        return;

    // The tracked box already includes one raster pixel. Allow two more
    // texels for the bilinear footprint and round out to whole 32x32 tiles.
    for (int i = 0; i < 2; ++i)
    {
        const int n = i ? c.h : c.w;
        if (!(box[i] >= -1.0f && box[i] < box[i + 2] && box[i + 2] <= 2.0f))
            return;
        const int lo = (int)fmaxf(0.0f, box[i] * n - 2.0f) & ~31;
        const int hi = (int)fminf((float)n - 1.0f, box[i + 2] * n + 2.0f) | 31;
        if (lo >= n || hi < lo)
            return;
        c.grid_tiles[i] = (uint16_t)lo;
        c.grid_tiles[i + 2] = (uint16_t)hi;
    }
    c.grid_serial = g_textures[c.src].write_serial;
}
#endif

static int BlitTexQuad(unsigned int src_id, float u0, float v0, float u1, float v1,
                       unsigned int dst_id, int dst_w, int dst_h, bool nearest,
                       GxmFsId shader = FS_POSTPROCESS_FAST,
                       const SceGxmNotification *photo = nullptr,
                       const uint16_t *read_tiles = nullptr)
{
    if (src_id == 0 || src_id >= kMaxTextures || !g_textures[src_id].used)
        return 0;
    if (dst_id == 0 || dst_id >= kMaxTextures || !g_textures[dst_id].used)
        return 0;
    TextureEntry &dst = g_textures[dst_id];
    if (!dst.is_render_target || !EnsureRenderTargetCreated(&dst))
        return 0;

    // Both full scene copies and cropped readbacks reach this flush.
    if (src_id == g_scene_color_id && !EnsureSceneClear())
        return 0;

    // A speculative copy may certify a source only after a successful
    // submission. Ordinary blits can also start outside a render pass.
    const bool source_open = g_in_scene && src_id == g_target_color_id;
    const int flush_rc = FlushRenderPassWithTrace(nullptr);
    if (flush_rc != 0 && (source_open || photo || read_tiles))
        return 0;

    /* Time this scene's begin/end CPU cost: a render target that is out of
     * free scene slots makes sceGxmBeginScene wait for the GPU, and none of
     * that shows in bs= or end=. */
    const uint64_t ct0 = SDL_GetPerformanceCounter();
    int rc = sceGxmBeginScene(g_ctx, 0, dst.rt, nullptr, nullptr, nullptr, &dst.color_surf, nullptr);
    if (rc != 0)
    {
        static unsigned int s_blit_fail_logs = 0;
        if (s_blit_fail_logs < 8U)
        {
            ++s_blit_fail_logs;
            MikuPan_DiagLog("GXM: copy sceGxmBeginScene(%dx%d) failed: 0x%08x",
                            dst.width, dst.height, (unsigned)rc);
        }
        return 0;
    }
    if (g_trace_mark_scenes)
        TraceSceneBegin(ct0);
    ++g_perf.scenes_begun;
    InvalidateDrawCache();
    bool drew = false, any_drew = false;

    /* Map [0..dst_w, 0..dst_h] into NDC on the destination surface. */
    const float x1 = -1.0f + 2.0f * ((float)dst_w / (float)dst.width);
    const float y1 =  1.0f - 2.0f * ((float)dst_h / (float)dst.height);

    struct SpriteVert { float uv[4]; float col[4]; float pos[4]; };
    SpriteVert *verts = (SpriteVert *)AllocRing(4 * sizeof(SpriteVert), 16U);
    if (verts)
    {
        const SpriteVert q[4] = {
            {{u0, v0, 0, 0}, {1, 1, 1, 1}, {-1.0f, 1.0f, 0.0f, 1.0f}},
            {{u1, v0, 0, 0}, {1, 1, 1, 1}, {   x1, 1.0f, 0.0f, 1.0f}},
            {{u1, v1, 0, 0}, {1, 1, 1, 1}, {   x1,   y1, 0.0f, 1.0f}},
            {{u0, v1, 0, 0}, {1, 1, 1, 1}, {-1.0f,   y1, 0.0f, 1.0f}},
        };
        CopyToGpuMemory(verts, q, sizeof(q));

        SceGxmVertexProgram *vp = GetOrCreateVertexProgram(VS_SPRITE, UV4_COLOUR4_POSITION4);
        SceGxmFragmentProgram *fp = GetOrCreateFragmentProgram(shader, VS_SPRITE, 0, 0, SCE_GXM_COLOR_MASK_ALL, dst.is_r8);
        if (vp && fp)
        {
            sceGxmSetViewport(g_ctx,
                              0.5f * (float)dst.width, 0.5f * (float)dst.width,
                              0.5f * (float)dst.height, -0.5f * (float)dst.height,
                              0.0f, 1.0f);
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
            const LastCopy &c = g_last_copy;
            if (!read_tiles && flush_rc == 0 && !c.partial && c.grid_serial && c.src == src_id && c.dst == dst_id &&
                c.grid_serial == g_textures[src_id].write_serial && c.dst_serial == dst.write_serial &&
                dst_w == c.w && dst_h == c.h && dst.width == c.w && dst.height == c.h &&
                !nearest && !g_sampler_nearest_override && !photo && shader == FS_POSTPROCESS_FAST &&
                u0 == 0.0f && v0 == 0.0f && u1 == 1.0f && v1 == 1.0f)
                sceGxmSetRegionClip(g_ctx, SCE_GXM_REGION_CLIP_OUTSIDE,
                                    c.grid_tiles[0], c.grid_tiles[1], c.grid_tiles[2], c.grid_tiles[3]);
            else if (!read_tiles)
#endif
                sceGxmSetRegionClip(g_ctx, SCE_GXM_REGION_CLIP_OUTSIDE,
                                    0, 0, (unsigned int)(dst.width - 1), (unsigned int)(dst.height - 1));
            sceGxmSetCullMode(g_ctx, SCE_GXM_CULL_NONE);
            sceGxmSetFrontDepthFunc(g_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
            sceGxmSetFrontDepthWriteEnable(g_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
            sceGxmSetVertexProgram(g_ctx, vp);
            sceGxmSetFragmentProgram(g_ctx, fp);
            bool uniforms_ok = true;
            if (shader == FS_FINDER_BLUR_PREFILTER)
            {
                const TextureEntry &src = g_textures[src_id];
                const float source_size[4] = {(float)src.width, (float)src.height, 0.0f, 0.0f};
                const SceGxmProgramParameter *p = g_fs_params[shader].uTextureSize.p;
                void *uniforms = nullptr;
                uniforms_ok = p && sceGxmReserveFragmentDefaultUniformBuffer(g_ctx, &uniforms) == 0 &&
                              sceGxmSetUniformDataF(uniforms, p, 0, 4, source_size) == 0;
            }
            if (uniforms_ok && BindSamplerSlot(0, src_id, nearest))
            {
                if (sceGxmSetVertexStream(g_ctx, 0, verts) == 0)
                {
                    // One scene, one quad and sampler. Each inclusive tile
                    // maximum ends in 31, so zero terminates a short list.
                    for (int i = 0; ; ++i)
                    {
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
                        if (read_tiles)
                        {
                            if (i == LastCopy::kMaxGridRects || !read_tiles[4*i + 2])
                                break;
                            const uint16_t *r = read_tiles + 4*i;
                            sceGxmSetRegionClip(g_ctx, SCE_GXM_REGION_CLIP_OUTSIDE,
                                                r[0], r[1], r[2], r[3]);
                        }
#endif
                        drew = DrawGxm(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                                       g_clear_quad_idx, 6) == 0;
                        any_drew |= drew;
                        if (!drew || !read_tiles)
                            break;
                    }
                }
            }
        }
    }
    const int end_rc = g_trace_mark_scenes || photo
        ? EndGxmScene(SDL_GetPerformanceCounter(), MIKUPAN_GPU_TARGET_SCREEN_COPY, nullptr, nullptr, photo)
        : sceGxmEndScene(g_ctx, nullptr, nullptr);
    InvalidateDrawCache();
    /* Without any draw the copy did not happen; if a later rect in a multi-rect
     * pass fails, earlier rects still committed to dst_id so advance its serial. */
    if (any_drew)
        MarkTextureWritten(dst_id);
    PerfAddTicks(g_perf.copy_scene_ticks, ct0, SDL_GetPerformanceCounter());
    return drew && !end_rc ? 1 : 0;
}

extern "C" unsigned int MikuPan_VitaGpuPrefilterFinderBlur(unsigned int src_id)
{
    if (g_skip_draw || !src_id || src_id != g_scene_color_id || !g_in_scene ||
        g_pending_clear_color || g_target != MIKUPAN_GPU_TARGET_SCENE ||
        g_shader_override >= 0 || g_sampler_nearest_override || !g_finder_blur_ready)
        return 0;

    const int w = (g_scene_w + 1) / 2;
    const int h = (g_scene_h + 1) / 2;
    if (g_finder_blur_id == 0)
        g_finder_blur_id = MikuPan_GPUCreateRenderTextureRGBA8(w, h);
    if (g_finder_blur_id == 0)
        return 0;

    if (!BlitTexQuad(src_id, 0.0f, 0.0f, 1.0f, 1.0f, g_finder_blur_id, w, h, false,
                     FS_FINDER_BLUR_PREFILTER))
        return 0;

    // This replaces the ordinary finder scene copy, not the shared aura snapshot.
    ++g_stats.copy_tex_calls;
    ++g_perf.copy_reasons[MIKUPAN_SCREEN_COPY_REASON_FINDER];
    ++g_perf.finder_blur_prefilters;
    return g_finder_blur_id;
}

static int BlitRegion(unsigned int src_texture_id, int src_x, int src_y,
                      int src_w, int src_h, unsigned int dst_texture_id,
                      int dst_w, int dst_h, const SceGxmNotification *photo)
{
    /* This crop feeds the RGBA8 readback, which counts the capture. */
    ScopedCapture capture(false);
    ++g_stats.blit_calls;
    if (src_texture_id == 0 || src_texture_id >= kMaxTextures || !g_textures[src_texture_id].used)
        return 0;
    const TextureEntry &s = g_textures[src_texture_id];
    if (s.width <= 0 || s.height <= 0 || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0)
        return 0;
    return BlitTexQuad(src_texture_id,
                       (float)src_x / (float)s.width, (float)src_y / (float)s.height,
                       (float)(src_x + src_w) / (float)s.width, (float)(src_y + src_h) / (float)s.height,
                       dst_texture_id, dst_w, dst_h, true, FS_POSTPROCESS_FAST, photo);
}

int MikuPan_GPUBlitTextureRegion(unsigned int src, int x, int y, int w, int h,
                                 unsigned int dst, int width, int height)
{
    return BlitRegion(src, x, y, w, h, dst, width, height, nullptr);
}

// The last unblurred review frames can already contain the exact picture
// used for the fade. Prepare the crop early, but never touch shared PS2
// work memory until the original capture tick. A changed source, expired
// target or different drawing state takes the normal synchronous path.
int MikuPan_VitaGpuPhotoFade(unsigned int src, int x, int y, int w, int h,
                             unsigned int dst, int width, int height, unsigned char *work)
{
    const int crop[6] = {x, y, w, h, width, height};
    const bool verified = g_photo_notif_addr && g_composition_serial &&
        g_in_scene && !g_skip_draw && g_target == MIKUPAN_GPU_TARGET_SCENE &&
        src == g_scene_color_id && src == g_target_color_id && src == g_composition.scene &&
        g_textures[src].write_serial == g_composition_serial &&
        dst && dst < kMaxTextures && g_textures[dst].used && g_textures[dst].is_tiled;
    const bool match = verified && g_fade_readback.texture == dst &&
        g_textures[dst].write_serial == g_fade_readback.version &&
        memcmp(crop, g_prefetched_crop, sizeof(crop)) == 0 &&
        memcmp(&g_composition, &g_prefetched_composition, sizeof(g_composition)) == 0;
    if (!work)
    {
        if (!verified || match)
            return 0;
        const auto notif = NextPhotoNotification();
        if (!BlitRegion(src, x, y, w, h, dst, width, height, &notif))
            return 0;
        g_prefetched_composition = g_composition;
        memcpy(g_prefetched_crop, crop, sizeof(crop));
        g_fade_readback = {dst, g_textures[dst].write_serial, notif.value};
        return 1;
    }

    const auto pending = g_fade_readback;
    g_fade_readback = {};
    if (match && ReadPhotoPixels(pending, width, height, work, 1) == 1)
        return 1;
    return BlitRegion(src, x, y, w, h, dst, width, height, nullptr) &&
           MikuPan_GPUReadTextureRGBA8(dst, width, height, work);
}

int MikuPan_GPUReadTextureR8(unsigned int texture_id, int size, unsigned char *out_r8)
{
    ++g_stats.read_r8_calls;
    (void)texture_id;
    if (out_r8 && size > 0)
        memset(out_r8, 0, (size_t)size);
    return 0;
}

/* The synchronous variants would need a GPU drain (sceGxmFinish) per call.
 * Nothing in the game calls them; the gameplay path uses the queued variant.
 * Returning -1 sends any future caller to the CPU CheckPointDepth fallback. */
int MikuPan_GPUDepthQueryPointVisibleWorld(const float world_pos[4])
{
    ++g_stats.depth_query_calls;
    (void)world_pos;
    return -1;
}

int MikuPan_GPUDepthQueryPointVisibleWorldScreen(const float world_pos[4], float screen_x, float screen_y)
{
    ++g_stats.depth_query_calls;
    (void)world_pos; (void)screen_x; (void)screen_y;
    return -1;
}

int MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued(int kind, int object_id, int point_index,
                                                       const float world_pos[4],
                                                       float screen_x, float screen_y)
{
    ++g_stats.depth_query_calls;
    (void)screen_x; (void)screen_y;   /* the point is re-projected at submit time */
    /* Treat probes as unresolved, not as a request for the legacy CPU fallback. */
    if (MikuPan_VitaFinderDiagSkip(MIKUPAN_FINDER_SKIP_DQ))
        return MIKUPAN_GPU_DEPTH_QUERY_PENDING;
    if (!world_pos || !g_gxm_inited || !dq::g_dq)
        return -1;
    if (!g_skip_draw)
        dq::Poll();

    dq::Key key;
    key.kind = kind;
    key.object_id = object_id;
    key.point_index = point_index;
    const int visible = dq::CacheGet(key);
    if (g_skip_draw)
        return visible;

    dq::Request *req = nullptr;
    for (int i = 0; i < dq::g_dq->request_count; ++i)
    {
        if (dq::KeysEqual(dq::g_dq->requests[i].key, key))
        {
            req = &dq::g_dq->requests[i];
            break;
        }
    }
    if (!req && dq::g_dq->request_count < dq::kMaxRequests)
    {
        req = &dq::g_dq->requests[dq::g_dq->request_count++];
        req->key = key;
    }
    if (req)
    {
        /* PP_JUDGE points often leave w at 0 or garbage: force point semantics. */
        req->pos[0] = world_pos[0];
        req->pos[1] = world_pos[1];
        req->pos[2] = world_pos[2];
        req->pos[3] = 1.0f;
    }
    return visible;
}

#ifdef MIKUPAN_VITA_GRID_TILE_COPY
// Keep the full-viewport quad and UVs. The caller has included the filter
// footprint of both vertex UVs and destination samples. Round outwards by
// another three texels and to complete tiles. Invalid bounds require a full copy.
static bool GridReadTiles(uint16_t tiles[4], const float box[4], int w, int h)
{
    if (!box || w < 32 || h < 32 || ((w | h) & 31) || w > 4096 || h > 4096)
        return false;
    for (int i = 0; i < 2; ++i)
    {
        const int n = i ? h : w;
        if (!(box[i] >= -1.0f && box[i] < box[i + 2] && box[i + 2] <= 2.0f))
            return false;
        const int lo = (int)fmaxf(0.0f, box[i] * n - 3.0f) & ~31;
        const int hi = (int)fminf((float)n - 1.0f, box[i + 2] * n + 3.0f) | 31;
        if (hi < lo || lo >= n) return false;
        tiles[i] = (uint16_t)lo;
        tiles[i + 2] = (uint16_t)hi;
    }
    const int pixels = (tiles[2] - tiles[0] + 1) * (tiles[3] - tiles[1] + 1);
    return 4 * pixels <= 3 * w * h;
}

// Merge after padding and snapping. A growing union may now overlap a
// previously disjoint rectangle, so restart the scan after every merge.
static bool GridCopyRects(uint16_t *tiles, const float (*boxes)[4], int count, int w, int h)
{
    if (!boxes || count < 1 || count > LastCopy::kMaxGridRects)
        return false;
    int used = 0;
    for (int i = 0; i < count; ++i)
    {
        uint16_t r[4];
        if (!GridReadTiles(r, boxes[i], w, h))
            return false;
        for (int j = 0; j < used; )
        {
            uint16_t *t = tiles + 4*j;
            if (r[2] < t[0] || t[2] < r[0] || r[3] < t[1] || t[3] < r[1])
            {
                ++j;
                continue;
            }
            for (int axis = 0; axis < 2; ++axis)
            {
                if (t[axis] < r[axis]) r[axis] = t[axis];
                if (t[axis + 2] > r[axis + 2]) r[axis + 2] = t[axis + 2];
            }
            --used;
            if (j != used)
                memcpy(t, tiles + 4*used, sizeof(r));
            j = 0;
        }
        memcpy(tiles + 4*used++, r, sizeof(r));
    }
    int pixels = 0;
    for (int i = 0; i < used; ++i)
    {
        const uint16_t *r = tiles + 4*i;
        pixels += (r[2] - r[0] + 1) * (r[3] - r[1] + 1);
    }
    if (used < LastCopy::kMaxGridRects)
        tiles[4*used + 2] = 0;
    return 4 * pixels <= 3 * w * h;
}

// Private scratch texture. A partial result can still open a read-only
// depth pass, but cannot satisfy an ordinary copy, phase snapshot or the
// dirty-grid optimisation, all of which require complete content.
extern "C" int MikuPan_VitaGpuTryGridCopy(unsigned int src, unsigned int dst,
                                          int w, int h, const float (*boxes)[4], int count,
                                          unsigned mode, unsigned indices)
{
    uint16_t tiles[4 * LastCopy::kMaxGridRects];
    if (!src || src >= kMaxTextures || !dst || dst >= kMaxTextures || src == dst ||
        !g_in_scene || g_target != MIKUPAN_GPU_TARGET_SCENE || g_skip_draw ||
        g_pending_clear_color || g_pending_clear_depth || g_sampler_nearest_override ||
        g_shader_override >= 0 || src != g_target_color_id || src != g_scene_color_id ||
        w != g_scene_w || h != g_scene_h || g_viewport[0] || g_viewport[1] ||
        g_viewport[2] != g_logical_scene_w || g_viewport[3] != g_logical_scene_h ||
        g_logical_scene_w <= 0 || g_logical_scene_h <= 0 ||
        !g_textures[src].used || !g_textures[dst].used ||
        !g_textures[src].is_tiled || !g_textures[dst].is_tiled ||
        g_textures[src].width != w || g_textures[src].height != h ||
        g_textures[dst].width != w || g_textures[dst].height != h ||
        g_textures[dst].repeat || g_textures[dst].is_depth || g_textures[dst].is_r8 ||
        !g_textures[src].write_serial || MikuPan_VitaGpuCopyIsCurrent(src, dst) ||
        !GridCopyRects(tiles, boxes, count, w, h))
        return 0;

    // Prefer updating a previously complete texture. It stays reusable.
    const LastCopy &c = g_last_copy;
    if (!c.partial && c.grid_serial && c.src == src && c.dst == dst &&
        c.grid_serial == g_textures[src].write_serial &&
        c.dst_serial == g_textures[dst].write_serial)
        return 0;

    const auto plan=PlanGrid(dst,mode,indices);
    if (g_pipeline.history_failed && mode) {
        g_copy_reason=0;
        return -1;
    }
    if (!BlitTexQuad(src, 0, 0, 1, 1, dst, w, h, false, FS_POSTPROCESS_FAST, nullptr, tiles))
    {
        GridCopied(plan,false);
        g_last_copy = LastCopy{};
        return 0;
    }
    ++g_stats.copy_tex_calls;
    g_pipeline.copy = true;
    ++g_perf.copy_reasons[g_copy_reason];
    g_copy_reason = 0;
    g_last_copy = {src, dst, w, h, g_textures[src].write_serial, g_textures[dst].write_serial};
    g_last_copy.partial = true;
    GridCopied(plan,true);
    return 1;
}
#endif

bool MikuPan_GPUCopyTexture(unsigned int src_texture_id, unsigned int dst_texture_id, int width, int height)
{
    FlushFinder();
    g_pipeline.copy = true;
    MikuPan_VitaGridAbort(false);
    ScopedCapture capture;
    const int copy_reason = g_copy_reason;
    g_copy_reason = 0;

    const bool src_ok = src_texture_id > 0 && src_texture_id < kMaxTextures &&
                        g_textures[src_texture_id].used;
    const bool dst_ok = dst_texture_id > 0 && dst_texture_id < kMaxTextures &&
                        g_textures[dst_texture_id].used;
    if (!src_ok || !dst_ok || src_texture_id == dst_texture_id)
        return false;
    const auto &dst = g_textures[dst_texture_id];
    const int dw = width < dst.width ? width : dst.width;
    const int dh = height < dst.height ? height : dst.height;
    if (dw <= 0 || dh <= 0)
        return false;

    /* Nothing has been drawn into the source, and nothing has touched the
     * destination, since this exact copy last ran: the destination already
     * holds the result. Skipping it also keeps the scene pass open instead
     * of ending it and reloading colour and depth for no change. */
    // A deferred depth-only clear cannot change the colour snapshot.
    // Leave it pending until the next scene draw or depth query.
    if (!(src_texture_id == g_target_color_id && g_pending_clear_color) &&
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
        !g_last_copy.partial &&
#endif
        g_last_copy.src == src_texture_id && g_last_copy.dst == dst_texture_id &&
        g_last_copy.w == dw && g_last_copy.h == dh &&
        g_last_copy.src_serial == g_textures[src_texture_id].write_serial &&
        g_last_copy.dst_serial == g_textures[dst_texture_id].write_serial)
    {
        ++g_perf.copies_skipped;
        return true;
    }

    ++g_stats.copy_tex_calls;
    ++g_perf.copy_reasons[copy_reason];
    if (BlitTexQuad(src_texture_id, 0.0f, 0.0f, 1.0f, 1.0f, dst_texture_id, dw, dh, false))
    {
#ifdef MIKUPAN_VITA_GRID_TILE_COPY
        g_last_copy.grid_serial = 0;
        g_last_copy.partial = false;
#endif
        g_last_copy.src = src_texture_id;
        g_last_copy.dst = dst_texture_id;
        g_last_copy.w = dw;
        g_last_copy.h = dh;
        g_last_copy.src_serial = g_textures[src_texture_id].write_serial;
        g_last_copy.dst_serial = g_textures[dst_texture_id].write_serial;
        return true;
    }
    g_last_copy = LastCopy{};
    return false;
}

unsigned int MikuPan_GPURegisterVertexArray(int pipeline_type, unsigned int num_buffers,
                                            const unsigned int *buffers, unsigned int ibo)
{
    unsigned int id = AllocVaoSlot();
    if (!id)
        return 0;
    VaoEntry &v = g_vaos[id];
    v.pipeline_type = pipeline_type;
    v.num_buffers = (num_buffers <= 4) ? num_buffers : 4;
    for (unsigned int i = 0; i < v.num_buffers; ++i)
        v.buffers[i] = buffers ? BufferSlot(buffers[i]) : 0;
    v.ibo = BufferSlot(ibo);
    return id;
}

void MikuPan_GPUUpdateVertexArrayBuffers(unsigned int vao, unsigned int num_buffers,
                                         const unsigned int *buffers, unsigned int ibo)
{
    if (vao == 0 || vao >= kMaxVaos || !g_vaos[vao].used)
        return;
    auto &cache=g_indexed_uv.spots;
    cache.advance(cache.arrays[vao]);
    VaoEntry &v = g_vaos[vao];
    v.num_buffers = (num_buffers <= 4) ? num_buffers : 4;
    for (unsigned int i = 0; i < v.num_buffers; ++i)
        v.buffers[i] = buffers ? BufferSlot(buffers[i]) : 0;
    v.ibo = BufferSlot(ibo);
}

void MikuPan_GPUBindVertexArray(unsigned int vao) { g_bound_vao = vao; }
unsigned int MikuPan_GPUGetBoundVertexArray(void) { return g_bound_vao; }
void MikuPan_GPUReleaseVertexArray(unsigned int vao)
{
    if (vao > 0 && vao < kMaxVaos) {
        auto &cache=g_indexed_uv.spots;
        cache.advance(cache.arrays[vao]);
        g_vaos[vao] = VaoEntry{};
    }
}

void MikuPan_GPUSetCurrentShader(int shader_index) { g_current_shader = shader_index; }
int MikuPan_GPUGetCurrentShader(void) { return g_current_shader; }
void MikuPan_GPUInvalidatePipelines(void) { ++g_shader_gen; }

void MikuPan_GPUSetRenderState3D(void)
{
    g_dc.raster_has_depth = -1;
    g_state.depth_test = 1;
    g_state.depth_write = 1;
    g_state.depth_func = GL_LEQUAL;
    g_state.blend_enabled = 1;
    g_state.blend_mode_low = MIKUPAN_GPU_BLEND_NORMAL;
    g_state.fixed_alpha = -1.0f;
    g_state.cull_mode = 1;
    g_state.color_mask = SCE_GXM_COLOR_MASK_ALL;
    g_state.fill_line = 0;
    g_state.depth_bias = 0;
}

void MikuPan_GPUSetRenderState3DMirror(void)
{
    MikuPan_GPUSetRenderState3D();
    g_state.cull_mode = 2;
}

void MikuPan_GPUSetRenderState2D(void)
{
    g_dc.raster_has_depth = -1;
    g_state.depth_test = 0;
    g_state.depth_write = 0;
    g_state.blend_enabled = 1;
    g_state.blend_mode_low = MIKUPAN_GPU_BLEND_NORMAL;
    g_state.fixed_alpha = -1.0f;
    g_state.cull_mode = 0;
    g_state.color_mask = SCE_GXM_COLOR_MASK_ALL;
    g_state.fill_line = 0;
    g_state.depth_bias = 0;
}

void MikuPan_GPUSetRenderState2DDepth(void)
{
    MikuPan_GPUSetRenderState2D();
    g_state.depth_test = 1;
    g_state.depth_write = 1;
    g_state.depth_func = GL_LEQUAL;
}

void MikuPan_GPUSetRenderStateSprite3D(void)
{
    MikuPan_GPUSetRenderState2D();
    g_state.depth_test = 1;
    g_state.depth_write = 0;
    g_state.depth_func = GL_LEQUAL;
}

void MikuPan_GPUSetRenderStateShadow(void)
{
    g_dc.raster_has_depth = -1;
    g_state.depth_test = 0;
    g_state.depth_write = 0;
    g_state.blend_enabled = 0;
    g_state.blend_mode_low = MIKUPAN_GPU_BLEND_NORMAL;
    g_state.fixed_alpha = -1.0f;
    g_state.cull_mode = 0;
    g_state.color_mask = SCE_GXM_COLOR_MASK_ALL;
    g_state.fill_line = 0;
    g_state.depth_bias = 0;
}

void MikuPan_GPUSetRenderStateShadowReceiver(void)
{
    MikuPan_GPUSetRenderState3D();
    g_state.depth_write = 0;
    g_state.depth_bias = 1;
}

// Reasserting the current value needs no raster walk. A pending program,
// scene or target invalidation still wins because we never mark it clean here.
template<typename T>
static inline void SetRasterValue(T &current, T value)
{
    if (current != value)
    {
        current = value;
        g_dc.raster_has_depth = -1;
    }
}

void MikuPan_GPUSetDepthWrite(int enabled)
{
    SetRasterValue(g_state.depth_write, enabled ? 1 : 0);
}
void MikuPan_GPUSetDepthFunc(unsigned int gl_func)
{
    SetRasterValue(g_state.depth_func, gl_func);
}

void MikuPan_GPUSetBlendMode(int enabled, MikuPan_GPUBlendMode mode)
{
    g_state.blend_enabled = enabled ? 1 : 0;
    g_state.blend_mode_low = (int)((unsigned int)mode & 0xFFu);
    if (g_state.blend_mode_low == MIKUPAN_GPU_BLEND_FIXED_ALPHA)
        g_state.fixed_alpha = (float)(((unsigned int)mode >> 8) & 0xFFu) / 128.0f;
    else
        g_state.fixed_alpha = -1.0f;
}

void MikuPan_GPUSetCullBack(void)
{
    SetRasterValue(g_state.cull_mode, 1);
}
void MikuPan_GPUSetCullFront(void)
{
    SetRasterValue(g_state.cull_mode, 2);
}
void MikuPan_GPUSetCullNone(void)
{
    SetRasterValue(g_state.cull_mode, 0);
}

void MikuPan_GPUSetColorWriteMask(int r, int g, int b, int a)
{
    uint8_t m = 0;
    if (r) m |= SCE_GXM_COLOR_MASK_R;
    if (g) m |= SCE_GXM_COLOR_MASK_G;
    if (b) m |= SCE_GXM_COLOR_MASK_B;
    if (a) m |= SCE_GXM_COLOR_MASK_A;
    g_state.color_mask = m;
}

void MikuPan_GPUSetFillLine(int enabled)
{
    SetRasterValue(g_state.fill_line, enabled ? 1 : 0);
}

void MikuPan_GPUSetViewport(int x, int y, int w, int h)
{
    FlushFinder();
    if (x || y || w!=g_logical_scene_w || h!=g_logical_scene_h) MikuPan_VitaGridAbort(false);
    g_viewport[0] = x;
    g_viewport[1] = y;
    g_viewport[2] = w;
    g_viewport[3] = h;
    ApplyViewportAndClip();
}

void MikuPan_GPUSetScissor(int x, int y, int w, int h)
{
    FlushFinder();
    MikuPan_VitaGridAbort(false);
    g_scissor[0] = x;
    g_scissor[1] = y;
    g_scissor[2] = w;
    g_scissor[3] = h;
    g_scissor_enabled = 1;
    ApplyViewportAndClip();
}

void MikuPan_GPUDisableScissor(void)
{
    g_scissor_enabled = 0;
    ApplyViewportAndClip();
}

void MikuPan_GPUClearDepth(void)
{
    MikuPan_VitaGridAbort(false);
    FlushFinder();
#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY
    if (g_grid_readonly_depth || g_scene_depthless)
    {
        EndGridReadOnlyPass();
        // Keep the normal depth load even if the clear shader is missing.
        // The clear itself never advances the colour serial.
        BeginActiveScene(true);
    }
#endif
    if (g_in_scene)
        DrawClearQuad(false, true);
    else
        g_pending_clear_depth = true;
}

void MikuPan_GPUSetTarget(MikuPan_GPUTarget target, int clear)
{
    if (g_skip_draw && target != MIKUPAN_GPU_TARGET_SCENE)
        ++g_stats.skip_offscreen;
    ++g_stats.target_switches;
    /* Avoid flushing & reloading the active tile target when re-binding the same target without clear. */
    if (g_in_scene && target == g_target && !clear &&
        (target == MIKUPAN_GPU_TARGET_WINDOW || target == MIKUPAN_GPU_TARGET_SCENE))
        return;

    // A no-clear rebind can also precede the first scene draw.
    SavePendingSceneClear();
    MikuPan_GPUFlushRenderPass();
    g_pass_failed = g_pass_completed = false;
    g_target = target;
    g_pending_clear_color = (clear != 0);
    g_pending_clear_depth = (clear != 0);
    if (target == MIKUPAN_GPU_TARGET_WINDOW)
    {
        g_target_color_id = 0;
        g_target_depth_id = 0;
        g_target_w = kDispW;
        g_target_h = kDispH;
        g_target_has_depth = false;
        g_target_is_r8 = false;
    }
    else
    {
        g_target_color_id = g_scene_color_id;
        g_target_depth_id = g_scene_depth_id;
        g_target_w = g_scene_w;
        g_target_h = g_scene_h;
        g_target_has_depth = (g_scene_depth_id != 0);
        g_target_is_r8 = false;
        if (clear)
        {
            ResetDeferredSceneClear();
            // A pending clear changes the target even if nothing is drawn.
            MarkTextureWritten(g_target_color_id);
        }
        else if (g_deferred_scene_clear_color || g_deferred_scene_clear_depth)
        {
            g_pending_clear_color = g_deferred_scene_clear_color;
            g_pending_clear_depth = g_deferred_scene_clear_depth;
            g_scene_clear_check_pending = g_deferred_scene_clear_check;
            g_deferred_scene_clear_color = false;
            g_deferred_scene_clear_depth = false;
            g_deferred_scene_clear_check = false;
        }
    }
}

void MikuPan_GPUSetShadowTarget(unsigned int texture_id, int size, int clear)
{
    if (g_skip_draw)
        ++g_stats.skip_offscreen;
    ++g_stats.target_switches;
    SavePendingSceneClear();
    MikuPan_GPUFlushRenderPass();
    g_pass_failed = g_pass_completed = false;
    g_target = MIKUPAN_GPU_TARGET_SHADOW;
    g_target_color_id = texture_id;
    g_target_depth_id = 0;
    g_target_w = size;
    g_target_h = size;
    g_target_has_depth = false;
    g_target_is_r8 = (texture_id > 0 && texture_id < kMaxTextures) ? g_textures[texture_id].is_r8 : true;
    g_pending_clear_color = (clear != 0);
    g_pending_clear_depth = false;
    if (clear)
        MarkTextureWritten(g_target_color_id);
}

void MikuPan_GPUSetScreenCopyTarget(unsigned int texture_id, int width, int height, int clear)
{
    if (g_skip_draw)
        ++g_stats.skip_offscreen;
    ++g_stats.target_switches;
    SavePendingSceneClear();
    MikuPan_GPUFlushRenderPass();
    g_pass_failed = g_pass_completed = false;
    g_target = MIKUPAN_GPU_TARGET_SCREEN_COPY;
    g_target_color_id = texture_id;
    g_target_depth_id = 0;
    g_target_w = width;
    g_target_h = height;
    g_target_has_depth = false;
    g_target_is_r8 = false;
    g_pending_clear_color = (clear != 0);
    g_pending_clear_depth = false;
    if (clear)
        MarkTextureWritten(g_target_color_id);
}

void MikuPan_GPUSetMirrorTarget(unsigned int color_id, unsigned int depth_id, int clear)
{
    if (g_skip_draw)
        ++g_stats.skip_offscreen;
    ++g_stats.target_switches;
    SavePendingSceneClear();
    MikuPan_GPUFlushRenderPass();
    g_pass_failed = g_pass_completed = false;
    g_target = MIKUPAN_GPU_TARGET_MIRROR;
    g_target_color_id = color_id;
    g_target_depth_id = depth_id;
    g_target_w = (color_id > 0 && color_id < kMaxTextures) ? g_textures[color_id].width : 1;
    g_target_h = (color_id > 0 && color_id < kMaxTextures) ? g_textures[color_id].height : 1;
    g_target_has_depth = (depth_id != 0);
    g_target_is_r8 = false;
    g_pending_clear_color = (clear != 0);
    g_pending_clear_depth = (clear != 0);
    if (clear)
        MarkTextureWritten(g_target_color_id);
}

void MikuPan_GPUBindTextureSlot(int slot, unsigned int texture_id)
{
    if (slot >= 0 && slot <= 2)
        g_bound_tex[slot] = texture_id;
    if (texture_id > 0 && texture_id < kMaxTextures && g_textures[texture_id].used)
        g_textures[texture_id].last_used_frame = g_frame_index;
}

unsigned int MikuPan_GPUGetBoundTexture0(void) { return g_bound_tex[0]; }
void MikuPan_GPUSetVertexStorageBuffer(unsigned int buffer_id) { (void)buffer_id; }

void MikuPan_GPUSetSkinPalette(const void *palette, int bones, unsigned long long hash)
{
    g_skin_palette = (palette && bones > 0) ? palette : nullptr;
    g_skin_palette_bones = (palette && bones > 0) ? bones : 0;
    g_skin_palette_hash = (palette && bones > 0) ? (uint64_t)hash : 0ULL;
}

// Use the original cutout program and raster state. The stream ring is
// uncached user RAM. Never inspect a persistent (possibly CDRAM) stream.
static bool DrawSparseHud(const VaoEntry &vao, GxmVsId vs)
{
    const unsigned id=g_bound_tex[0], buffer=vao.buffers[0];
    const auto &entry=g_pipeline.hud[id%256];
    if (!id || entry.id!=id || g_state.fill_line || g_shader_override>=0 ||
        g_target!=MIKUPAN_GPU_TARGET_SCENE || vao.pipeline_type!=UV4_COLOUR4_POSITION4 ||
        !g_buffers[buffer].is_streaming || g_buffers[buffer].size!=sizeof(Hud::Vertex)*4)
        return false;
    Hud::Vertex a[4], vertices[24];
    memcpy(a,g_buffer_data[buffer],sizeof(a));
    const float area=fabsf((a[3].x-a[0].x)*(a[3].y-a[0].y))*g_scene_w*g_scene_h*.25f;
    if (!(area>=16384 && area<=4.f*g_scene_w*g_scene_h)) return false;
    const int count=Hud::split(entry.grid,a,vertices);
    if (!count) return false;
    const size_t bytes=count*sizeof(Hud::Vertex);
    auto *dst=AllocRing(bytes,16);
    if (!dst) return false;
    CopyToGpuMemory(dst,vertices,bytes);
    if (sceGxmSetVertexStream(g_ctx,0,dst)) return false;
    g_dc.streams[0]=dst;
    if (DrawGxm(SCE_GXM_PRIMITIVE_TRIANGLES,SCE_GXM_INDEX_FORMAT_U16,g_seq_indices,count,vs))
    {
        if (sceGxmSetVertexStream(g_ctx,0,g_buffer_data[buffer])) return true;
        g_dc.streams[0]=g_buffer_data[buffer];
        return false;
    }
    if (PipelineMarkers())
    {
        float saved=area;
        for (int j=0;j<count;j+=6)
            saved-=fabsf((vertices[j+5].x-vertices[j].x)*(vertices[j+5].y-vertices[j].y))
                   *g_scene_w*g_scene_h*.25f;
        if (saved>0) g_pipeline.hud_px_saved+=uint64_t(saved);
    }
    return true;
}

static GxmFsId DrawArraysInternal(unsigned int gl_mode, int first, int count,
                                  const float *solid_color, bool photo_band = false)
{
    if (count <= 0 || first < 0)
        return FS_COUNT;
    if (g_skip_draw)
        return FS_COUNT;
    FlushFinder();
    ++g_stats.draw_arrays_calls;
    g_stats.total_vertices += (uint64_t)count;

#ifdef MIKUPAN_VITA_PERF_PROFILE
    /* Sprites, glyphs and fullscreen passes all come through here; time them
     * into draw= like DrawElements, or 2D-heavy frames (menus) read ~0. */
    struct DrawTimer
    {
        uint64_t t0 = SDL_GetPerformanceCounter();
        /* Set right before sceGxmDraw; 0 when the draw returned early. */
        uint64_t tg = 0;
        ~DrawTimer()
        {
            const uint64_t t1 = SDL_GetPerformanceCounter();
            if (tg != 0)
            {
                PerfAddTicks(g_perf.draw_prep_ticks, t0, tg);
                PerfAddTicks(g_perf.draw_gxm_ticks, tg, t1);
            }
            else
            {
                PerfAddTicks(g_perf.draw_prep_ticks, t0, t1);
            }
        }
    } draw_timer;
#endif

    GxmVsId vs;
    GxmFsId fs;
    VaoEntry *vao = nullptr;
#ifdef MIKUPAN_VITA_NATIVE_SCENE
    // The verified strip covers every display sample. All window post
    // programs (including fallback) write RGBA without discard or blending,
    // even when scene alpha is below one. WINDOW has no depth attachment.
    // Omit the clear on successful submission. On failure restore the
    // black background before any overlays draw.
    if (g_pending_clear_color && g_target == MIKUPAN_GPU_TARGET_WINDOW &&
        !g_in_scene && !g_target_has_depth && gl_mode == GL_TRIANGLE_STRIP &&
        !first && count == 4 && g_seq_indices && !photo_band && !solid_color &&
        !g_uniforms.uFlags2[1] && NativeWhiteWindow())
    {
        const bool depth = g_pending_clear_depth;
        g_pending_clear_color = g_pending_clear_depth = false;
        if (PrepareDrawCommon(&vs, &fs, &vao, nullptr, false, false, true))
        {
#ifdef MIKUPAN_VITA_PERF_PROFILE
            draw_timer.tg = SDL_GetPerformanceCounter();
#endif
            if (!DrawGxm(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, g_seq_indices, 4, vs))
            {
#if defined(MIKUPAN_VITA_PERF_PROFILE) || defined(MIKUPAN_VITA_QA)
                ++g_window_clears_saved;
#endif
                return fs;
            }
        }
        g_pending_clear_color = true;
        g_pending_clear_depth = depth;
        if (g_in_scene)
            ApplyPendingClear();
        return FS_COUNT;
    }
#endif
    if (!PrepareDrawCommon(&vs, &fs, &vao, solid_color, photo_band))
        return FS_COUNT;

    if (fs == FS_SPRITE_CUTOUT && gl_mode == GL_TRIANGLE_STRIP && !first && count == 4 &&
        g_seq_indices && DrawSparseHud(*vao,vs))
        return fs;

    /* GL_LINE_STRIP expansion if debug/bbox lines use it. */
    if (gl_mode == GL_LINE_STRIP && count >= 2)
    {
        const unsigned int seg_idx_count = (unsigned int)(count - 1) * 2U;
        uint16_t *idx = (uint16_t *)AllocRing(seg_idx_count * sizeof(uint16_t), 4U);
        if (!idx)
            return FS_COUNT;
        for (int i = 0; i < count - 1; ++i)
        {
            idx[i * 2 + 0] = (uint16_t)(first + i);
            idx[i * 2 + 1] = (uint16_t)(first + i + 1);
        }
#ifdef MIKUPAN_VITA_PERF_PROFILE
        draw_timer.tg = SDL_GetPerformanceCounter();
#endif
        return DrawGxm(SCE_GXM_PRIMITIVE_LINES, SCE_GXM_INDEX_FORMAT_U16, idx, seg_idx_count, vs)
                   ? FS_COUNT : fs;
    }

    if (first + count <= 65536 && g_seq_indices)
    {
        /* Note: if vertex stream uses INDEX_32BIT (e.g. POSITION4/mesh), upload U32 indices if needed;
         * for 16-bit indexed sprite/untex streams, g_seq_indices + first works directly! */
        if (vao->pipeline_type == UV4_COLOUR4_POSITION4 || vao->pipeline_type == COLOUR4_POSITION4)
        {
#ifdef MIKUPAN_VITA_PERF_PROFILE
            draw_timer.tg = SDL_GetPerformanceCounter();
#endif
            return DrawGxm(PrimFromGL(gl_mode), SCE_GXM_INDEX_FORMAT_U16,
                           g_seq_indices + first, (unsigned int)count, vs) ? FS_COUNT : fs;
        }
        else
        {
            uint32_t *u32 = (uint32_t *)AllocRing((size_t)count * sizeof(uint32_t), 4U);
            if (!u32)
                return FS_COUNT;
            for (int i = 0; i < count; ++i)
                u32[i] = (uint32_t)(first + i);
#ifdef MIKUPAN_VITA_PERF_PROFILE
            draw_timer.tg = SDL_GetPerformanceCounter();
#endif
            return DrawGxm(PrimFromGL(gl_mode), SCE_GXM_INDEX_FORMAT_U32, u32, (unsigned int)count, vs)
                       ? FS_COUNT : fs;
        }
    }
    return FS_COUNT;
}

// A failed allocation can leave the preceding upload bound. Validate the
// actual stream before reusing a result based on the submitted colours.
int MikuPan_VitaGpuMatchesSpriteUpload(int pipeline, const float *vertices, unsigned int bytes)
{
    if (!g_bound_vao || g_bound_vao >= kMaxVaos || !vertices || !bytes)
        return 0;
    const auto &vao = g_vaos[g_bound_vao];
    const auto buffer = vao.buffers[0];
    return vao.used && vao.pipeline_type == pipeline && buffer && buffer < kMaxBuffers &&
           g_buffers[buffer].used && g_buffer_data[buffer] && g_buffers[buffer].size == bytes &&
           memcmp(g_buffer_data[buffer], vertices, bytes) == 0;
}

void MikuPan_VitaGpuDrawPhotoPreview(unsigned int texture, unsigned int black,
                                    const float *vertices)
{
    g_composition_serial = 0;
    const bool base = black && g_in_scene && g_target == MIKUPAN_GPU_TARGET_SCENE &&
        g_scene_color_id && g_target_color_id == g_scene_color_id &&
        g_textures[g_scene_color_id].write_serial == black &&
        !g_pending_clear_color && !g_pending_clear_depth;
    const GxmFsId fs = DrawArraysInternal(GL_TRIANGLES, 0, 6, nullptr);
    if (!base || fs != FS_SPRITE_FAST || g_current_shader != SPRITE_SHADER ||
        g_shader_override >= 0 || g_bound_tex[0] != texture || !texture ||
        texture >= kMaxTextures || !g_textures[texture].used ||
        g_scissor_enabled || g_sampler_nearest_override ||
        g_viewport[0] || g_viewport[1] ||
        g_viewport[2] != g_logical_scene_w || g_viewport[3] != g_logical_scene_h ||
        g_state.depth_test || g_state.depth_write || g_state.cull_mode || g_state.fill_line ||
        g_state.color_mask != SCE_GXM_COLOR_MASK_ALL || !g_state.blend_enabled ||
        g_state.blend_mode_low != MIKUPAN_GPU_BLEND_NORMAL)
        return;
    if (!MikuPan_VitaGpuMatchesSpriteUpload(UV4_COLOUR4_POSITION4, vertices,
                                            sizeof(g_composition.vertices)))
        return;

    g_composition = {texture, g_textures[texture].write_serial, g_scene_color_id,
                     g_logical_scene_w, g_logical_scene_h, g_scene_w, g_scene_h, {}};
    memcpy(g_composition.vertices, vertices, sizeof(g_composition.vertices));
    g_composition_serial = g_textures[g_scene_color_id].write_serial;
}

// The last photo pass draws the scene unmodified except for the negative
// around the picture. Avoid evaluating the general postprocessor (including
// a dependent texture fetch) for every display pixel. The first draw keeps
// the original alpha, flash and side bars. The second writes RGB only.
static bool TryPhotoNegativeWindow(unsigned int mode, int first, int count)
{
    if (mode != GL_TRIANGLE_STRIP || first || count != 4 ||
        g_target != MIKUPAN_GPU_TARGET_WINDOW || g_current_shader != POSTPROCESS_SHADER ||
        g_skip_draw || g_shader_override >= 0 || !g_negative_ready ||
        g_scissor_enabled || g_sampler_nearest_override ||
        g_state.depth_test || g_state.depth_write || g_state.cull_mode || g_state.fill_line ||
        g_state.color_mask != SCE_GXM_COLOR_MASK_ALL ||
        g_uniforms.uPadFlags[0] || g_uniforms.uFlags2[0] || g_uniforms.uFlags2[1] != 1 ||
        !(g_uniforms.uScreenNegative[3] <= 0.001f) || g_uniforms.uParams0[2] != 1.0f ||
        !(fabsf(g_uniforms.uParams0[3] - 1.0f) <= 0.005f) ||
        !(fabsf(g_uniforms.uParams1[2] - 1.0f) <= 0.005f))
        return false;

    const bool auxiliary = g_uniforms.uFlags2[2] > 0;
    const float strength = g_uniforms.uParams1[1];
    // Partial strength with two sources needs the general two-texture lerp.
    if (!(strength > 0.001f) || (auxiliary && (strength < 1.0f || !g_band_ready)))
        return false;
    const unsigned int scene = g_bound_tex[0];
    const unsigned int source = auxiliary ? g_bound_tex[1] : scene;
    if (!scene || scene >= kMaxTextures || !g_textures[scene].used ||
        !source || source >= kMaxTextures || !g_textures[source].used ||
        g_textures[source].repeat || g_textures[source].is_depth || g_textures[source].is_r8)
        return false;

    static constexpr float quad[4][12] = {
        {0,1,0,0, 1,1,1,1, -1,-1,0,1},
        {1,1,0,0, 1,1,1,1,  1,-1,0,1},
        {0,0,0,0, 1,1,1,1, -1, 1,0,1},
        {1,0,0,0, 1,1,1,1,  1, 1,0,1}
    };
    if (!MikuPan_VitaGpuMatchesSpriteUpload(UV4_COLOUR4_POSITION4, quad[0], sizeof(quad)))
        return false;

    gxm_photo::Vertex bands[gxm_photo::kMaxVertices];
    const int n = gxm_photo::NegativeBands(bands, g_uniforms.uPhotoNegativeContentRect,
                                           g_uniforms.uPhotoNegativeRect,
                                           g_viewport[2], g_viewport[3]);
    if (!n)
        return false;
    const size_t bytes = n * sizeof(bands[0]);
    void *stream = AllocRing(bytes, 16U);
    if (!stream)
        return false;
    CopyToGpuMemory(stream, bands, bytes);

    const unsigned int buffer = g_vaos[g_bound_vao].buffers[0];
    void *saved = g_buffer_data[buffer];
    float negative[4];
    memcpy(negative, g_uniforms.uScreenNegative, sizeof(negative));
    g_uniforms.uFlags2[1] = 0;
    bool ok = DrawArraysInternal(GL_TRIANGLE_STRIP, 0, 4, nullptr) == FS_POSTPROCESS_FAST;
    if (ok)
    {
        g_buffer_data[buffer] = stream;
        g_bound_tex[0] = source;
        g_state.color_mask = SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_G | SCE_GXM_COLOR_MASK_B;
        for (int i = 0; i < 3; ++i)
            g_uniforms.uScreenNegative[i] = 96.0f / 255.0f;
        g_uniforms.uScreenNegative[3] = strength;
        const GxmFsId expected = auxiliary ? FS_POSTPROCESS_BAND : FS_POSTPROCESS_NEGATIVE;
        ok = DrawArraysInternal(GL_TRIANGLES, 0, n, nullptr, auxiliary) == expected;
        memcpy(g_uniforms.uScreenNegative, negative, sizeof(negative));
        g_state.color_mask = SCE_GXM_COLOR_MASK_ALL;
        g_bound_tex[0] = scene;
        g_buffer_data[buffer] = saved;
    }
    g_uniforms.uFlags2[1] = 1;
    // The full unblended draw overwrites a partial result on failure.
    return ok;
}

extern "C" void MikuPan_VitaQueueFinderEffects(bool enable)
{
    g_pipeline.queue = enable && !g_pipeline.copy;
}

static bool CanQueueFinder(bool solid = false)
{
    if (!g_pipeline.queue || g_pipeline.copy || g_pipeline.count >= 3 ||
        !g_bound_vao || g_bound_vao >= kMaxVaos) return false;
    const auto &v = g_vaos[g_bound_vao];
    const unsigned id = v.buffers[0];
    // Both formats occupy 48 floats (four textured or six solid vertices).
    return v.used && v.num_buffers == 1 && id && id < kMaxBuffers &&
           g_buffers[id].used && (solid || g_buffers[id].is_streaming) &&
           g_buffers[id].size == 48 * sizeof(float) && g_buffer_data[id] &&
           g_in_scene && !g_skip_draw && !g_pending_clear_color && !g_pending_clear_depth &&
           g_target == MIKUPAN_GPU_TARGET_SCENE && g_target_color_id == g_scene_color_id &&
           !g_scissor_enabled && !g_viewport[0] && !g_viewport[1] &&
           g_viewport[2] == g_logical_scene_w && g_viewport[3] == g_logical_scene_h &&
           g_shader_override < 0 && !g_state.depth_write;
}

static bool QueueFinder(unsigned mode, int count, const float *color)
{
    void *stream = g_buffer_data[g_vaos[g_bound_vao].buffers[0]];
    if (color)
    {
        // The small solid VBO is mutable. Own the snapshot through GPU
        // retirement, even if a second mask reuses this queue in the same frame.
        void *snapshot = AllocRing(48 * sizeof(float), 16);
        if (!snapshot) return false;
        CopyToGpuMemory(snapshot, stream, 48 * sizeof(float));
        stream = snapshot;
    }
    auto &d = g_pipeline.pending[g_pipeline.count++];
    d = {g_state, g_uniforms, g_bound_vao, g_bound_tex[0], mode, g_current_shader,
         g_sampler_nearest_override, count, stream, {}, {}, -1};
    if (color) memcpy(d.color, color, sizeof(d.color));
    else if (count==4)
    {
        // The second layer can retarget the shared descriptor before the
        // mask arrives. Its predecessor still owns its sampled ring slot.
        const auto &t = g_textures[d.texture];
        d.grain_image = t.gxm_tex;
        d.grain_filter = t.last_nearest;
    }
    MarkTextureWritten(g_scene_color_id); // invalidate cached screen copies immediately
    return true;
}

static void ResolveFinder(const FinderClip::Rect *clip)
{
    auto &p = g_pipeline;
    const unsigned count = p.count;
    p.count = 0;
    const auto state = g_state;
    const auto uniforms = g_uniforms;
    const unsigned vao = g_bound_vao, tex = g_bound_tex[0];
    const int shader = g_current_shader, nearest = g_sampler_nearest_override, override_id = g_shader_override;
    g_shader_override = -1;
    for (unsigned j = 0; j < count; ++j)
    {
        auto &d = p.pending[j];
        g_state = d.state;
        g_dc.raster_has_depth = -1;
        g_uniforms = d.uniforms;
        g_bound_vao = d.vao;
        g_bound_tex[0] = d.texture;
        g_current_shader = d.shader;
        g_sampler_nearest_override = d.nearest;
        auto &stream = g_buffer_data[g_vaos[d.vao].buffers[0]];
        void *saved = stream;
        stream = d.stream;
        auto swap_image = [&] {
            if (d.count != 4) return;
            auto &t = g_textures[d.texture];
            std::swap(t.gxm_tex, d.grain_image);
            std::swap(t.last_nearest, d.grain_filter);
            InvalidateGxmTextureCacheId(d.texture);
        };
        swap_image();
        if (clip)
            sceGxmSetRegionClip(g_ctx, SCE_GXM_REGION_CLIP_OUTSIDE,
                                clip->left, clip->top, clip->right, clip->bottom);
        if (DrawArraysInternal(d.mode, 0, d.count, d.count == 6 && d.shader == UNTEXTURED_COLOURED_SPRITE_SHADER ? d.color : nullptr) == FS_COUNT)
            g_pass_failed = true;
        else if (clip && PipelineMarkers()) ++p.fclip_hits;
        if (clip) ApplyViewportAndClip();
        swap_image();
        stream = saved;
    }
    g_state = state;
    g_dc.raster_has_depth = -1;
    g_uniforms = uniforms;
    g_bound_vao = vao;
    g_bound_tex[0] = tex;
    g_current_shader = shader;
    g_shader_override = override_id;
    g_sampler_nearest_override = nearest;
}

extern "C" void MikuPan_VitaFinishFinderEffects(const FinderClip::Aperture *a, int w, int h)
{
    g_pipeline.predicted=false;
    g_pipeline.finder.pending=false;
    if (a && w == g_logical_scene_w && h == g_logical_scene_h && !g_pipeline.copy &&
        !g_scissor_enabled && g_shader_override < 0)
    {
        const auto rect = FinderClip::Tiles(*a,w,h,g_scene_w,g_scene_h);
        if (rect.left >= 0 && rect.top >= 0 && rect.left <= rect.right && rect.top <= rect.bottom &&
            rect.right < g_scene_w && rect.bottom < g_scene_h)
        {
            auto &scene=g_pipeline.finder;
            if (!scene.used || (rect.left==scene.rect.left && rect.top==scene.rect.top &&
                               rect.right==scene.rect.right && rect.bottom==scene.rect.bottom))
            {
                scene.rect=rect;
                scene.pending=!g_pass_failed && g_in_scene && g_target==MIKUPAN_GPU_TARGET_SCENE &&
                              g_target_color_id==g_scene_color_id;
            }
            if (g_pipeline.hall.current) FlushHallBase();
            if (g_pipeline.count) ResolveFinder(&rect);
            return;
        }
    }
    FlushFinder();
}

static bool HallState()
{
    if (!g_bound_vao || g_bound_vao>=kMaxVaos || (g_pipeline.copy && !g_pipeline.pair.copied) || !g_in_scene ||
        g_target!=MIKUPAN_GPU_TARGET_SCENE || g_target_color_id!=g_scene_color_id ||
        g_skip_draw || g_pass_failed || g_shader_override>=0 || g_scissor_enabled ||
        g_viewport[0] || g_viewport[1] || g_viewport[2]!=g_logical_scene_w ||
        g_viewport[3]!=g_logical_scene_h || g_state.depth_write || !g_state.blend_enabled ||
        g_state.fixed_alpha>=0 || g_state.fill_line || g_state.color_mask!=SCE_GXM_COLOR_MASK_ALL ||
        (g_state.depth_test && g_state.depth_func!=GL_ALWAYS)) return false;
    const auto &v=g_vaos[g_bound_vao];
    const unsigned id=v.buffers[0];
    return v.used && v.pipeline_type==UV4_COLOUR4_POSITION4 && v.num_buffers==1 && id && id<kMaxBuffers &&
           g_buffers[id].used && g_buffers[id].size==288 && g_buffer_data[id] &&
           g_buffers[id].is_streaming;
}

static bool TryHall(unsigned mode, int first, int count)
{
    auto &p=g_pipeline;
    if (!p.hall.current || first || p.count || p.queue || count!=6 ||
        mode!=GL_TRIANGLES || g_current_shader!=HEAT_HAZE_SHADER ||
        g_uniforms.uFlags2[3]!=5 || g_uniforms.uFlags2[0] || g_sampler_nearest_override ||
        g_state.blend_mode_low!=MIKUPAN_GPU_BLEND_NORMAL || !HallState()) return false;
    const auto id=g_bound_tex[0];
    if (!id || id>=kMaxTextures || id==p.hall.current || id==g_scene_color_id) return false;
    const auto &t=g_textures[id];
    if (!t.used || !t.is_render_target || !t.is_tiled || t.is_r8 || t.width!=960 || t.height!=544)
        return false;
    float quad[4][12];
    const auto *prev=static_cast<const float *>(g_buffer_data[g_vaos[g_bound_vao].buffers[0]]);
    // All paths share the Hall weight range (at most one UNORM8 step
    // after pack.f16). Extended pairs also require exact pixel centres.
    if (!Hall::vertices(quad,prev)) return false;
    if (p.pair.current.id && (!p.pair.accepts(g_frame_index,p.copy,BlurSurface(p.hall.current),BlurSurface(id)) ||
        prev[8]!=-1 || prev[9]!=1 || prev[68]!=1 || prev[69]!=-1))
        return false;
    auto *fp=GetOrCreateFragmentProgram(FS_HALL_BLUR_PAIR,VS_SPRITE,0,0,SCE_GXM_COLOR_MASK_ALL,false);
    void *stream=fp ? AllocRing(sizeof(quad),16) : nullptr;
    if (!stream) return false;
    CopyToGpuMemory(stream,quad,sizeof(quad));
    const bool ready=BindSamplerSlot(0,p.hall.current,true) && BindSamplerSlot(1,id,false) &&
                     !sceGxmSetVertexStream(g_ctx,0,stream);
    bool ok=false;
    if (ready) {
        sceGxmSetVertexProgram(g_ctx,p.hall.vp);
        sceGxmSetFragmentProgram(g_ctx,fp);
        ok=!DrawGxm(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP,SCE_GXM_INDEX_FORMAT_U16,g_seq_indices,4);
    }
    InvalidateDrawCache();
    if (!ok) {
        if (p.pair.current.id) p.history_failed=true;
        return false;
    }
#ifdef MIKUPAN_VITA_LOT4_DIAG
    if (p.pair.copied && PipelineMarkers()) ++p.detail.grid[3];
#endif
    p.hall={};
    p.pair={};
    MarkTextureWritten(g_scene_color_id);
    if (PipelineMarkers()) ++p.hblur_hits;
    return true;
}

void MikuPan_GPUDrawArrays(unsigned int gl_mode, int first, int count)
{
    if (count == 4 && !first && g_pipeline.grain && g_bound_tex[0] == g_pipeline.grain)
    {
        g_pipeline.sampled[g_pipeline.cursor] = g_frame_index;
        g_pipeline.busy[g_pipeline.cursor] = true;
        if (CanQueueFinder() && QueueFinder(gl_mode, count, nullptr)) return;
    }
    if (g_pipeline.hall.current && TryHall(gl_mode,first,count)) return;
    if (g_uniforms.uFlags2[1] && g_current_shader == POSTPROCESS_SHADER &&
        TryPhotoNegativeWindow(gl_mode, first, count))
        return;
    if (DrawArraysInternal(gl_mode, first, count, nullptr) == FS_COUNT && count > 0)
        g_pass_failed = true;
}

extern "C" void MikuPan_VitaGpuDrawSolidTriangles(const float *rgba, int count)
{
    if (count == 6 && g_current_shader == UNTEXTURED_COLOURED_SPRITE_SHADER &&
        g_state.blend_mode_low == MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD && rgba && CanQueueFinder(true) &&
        QueueFinder(GL_TRIANGLES, count, rgba)) return;
    if (DrawArraysInternal(GL_TRIANGLES, 0, count, rgba) == FS_COUNT && count > 0)
        g_pass_failed = true;
    auto &scene=g_pipeline.finder;
    if (scene.pending)
    {
        scene.pending=false;
        scene.confirmed=!g_pass_failed && !g_pipeline.copy && !g_scissor_enabled &&
            g_shader_override<0 && !g_state.blend_enabled && !g_state.depth_write &&
            g_current_shader==UNTEXTURED_COLOURED_SPRITE_SHADER && count==24 && rgba &&
            rgba[0]==0 && rgba[1]==0 && rgba[2]==0 && rgba[3]==1;
    }
}

void MikuPan_GPUDrawElements(unsigned int gl_mode, int count, unsigned int gl_index_type, const void *indices)
{
    FlushFinder();
    if (count <= 0)
        return;
    if (g_skip_draw)
        return;
    ++g_stats.draw_elements_calls;
    g_stats.total_vertices += (uint64_t)count;

#ifdef MIKUPAN_VITA_PERF_PROFILE
    const uint64_t dt0 = SDL_GetPerformanceCounter();
#endif
    GxmVsId vs;
    GxmFsId fs;
    VaoEntry *vao = nullptr;
    bool white_grid = false;
    if (g_opaque_grid.vb)
    {
        white_grid = g_opaque_grid.matches(g_bound_vao, gl_mode == GL_TRIANGLES, count,
                                           gl_index_type == GL_UNSIGNED_SHORT, indices);
        g_opaque_grid = {};
    }
    if (!indices && gl_mode==GL_TRIANGLES && gl_index_type==GL_UNSIGNED_INT)
        g_indexed_uv.draw_count=count;
    // GPUDrawElements binds vertex stream zero at its start. The index
    // pointer is a byte offset, never a base-vertex displacement.
    const unsigned width=gl_index_type==GL_UNSIGNED_SHORT ? 2 : gl_index_type==GL_UNSIGNED_INT ? 4 : 0;
    const uintptr_t offset=reinterpret_cast<uintptr_t>(indices);
    if (width && !(offset%width) && (gl_mode==GL_TRIANGLES || gl_mode==GL_TRIANGLE_STRIP))
        g_indexed_uv.spots.draw={unsigned(offset/width),unsigned(count),0,width,0,gl_mode==GL_TRIANGLE_STRIP};
    const bool prepared=PrepareDrawCommon(&vs, &fs, &vao, nullptr, false, white_grid);
    g_indexed_uv.spots.draw={};
    g_indexed_uv.draw_count=0;
    if (!prepared || !g_buffer_data[vao->ibo])
    {
        MikuPan_VitaGridAbort(true);
        g_pass_failed = true;
        return;
    }

    const uintptr_t byte_off = (uintptr_t)indices;
    const uint8_t *idx_ptr = (const uint8_t *)g_buffer_data[vao->ibo] + byte_off;
    const SceGxmIndexFormat fmt = (gl_index_type == GL_UNSIGNED_SHORT)
                                      ? SCE_GXM_INDEX_FORMAT_U16
                                      : SCE_GXM_INDEX_FORMAT_U32;
#ifdef MIKUPAN_VITA_PERF_PROFILE
    const uint64_t dtg = SDL_GetPerformanceCounter();
#endif
    const int result=DrawGxm(PrimFromGL(gl_mode), fmt, idx_ptr, (unsigned int)count, vs);
    if (g_pipeline.grid.mode) {
        const int mode=g_uniforms.uFlags2[3];
        FinishGridDraw(result,mode,count,!indices && gl_mode==GL_TRIANGLES &&
            gl_index_type==GL_UNSIGNED_SHORT && vs==VS_SPRITE && vao->pipeline_type==UV4_COLOUR4_POSITION4 &&
            g_current_shader==HEAT_HAZE_SHADER && !g_sampler_nearest_override &&
            g_state.blend_mode_low==MIKUPAN_GPU_BLEND_NORMAL && g_state.fixed_alpha<0 &&
            (mode==6 ? fs==FS_HEAT_GHOST : mode==2 && (fs==FS_HEAT_DEFORM_COLOR || fs==FS_HEAT_HAZE)));
    }
#ifdef MIKUPAN_VITA_PERF_PROFILE
    PerfAddTicks(g_perf.draw_prep_ticks, dt0, dtg);
    PerfAddTicks(g_perf.draw_gxm_ticks, dtg, SDL_GetPerformanceCounter());
#endif
}

/* --- Uniforms & Shaders --------------------------------------------------- */
MikuPan_GPUUniformBlock *MikuPan_GPUUniforms(void)
{
    /* The caller may write the matrices through the pointer. */
    NoteAllMatrixWrites();
    ++g_fog_gen;
    ++g_surface_gen;
    return &g_uniforms;
}
MikuPan_LightData *MikuPan_GPULightData(void)
{
    /* The caller may write through the pointer. */
    g_lights_exposed = true;
    g_baked_lights_valid = false;
    ++g_lights_gen;
    ++g_spots_gen;
    ++g_surface_gen;
    return &g_lights;
}
MikuPan_MaterialData *MikuPan_GPUMaterialData(void) { return &g_material; }

void MikuPan_GPUSetMatrix4(const char *name, const float *mat)
{
    if (!name || !mat) return;
    /* First-character dispatch; every candidate is still confirmed with a full
     * exact match, so match semantics are identical to the old strcmp chain. */
    switch (name[0])
    {
        case 'm':
            if (name[1] == 'o')
            {
                if (UniformNameIs(name, "model")) { CopyMatrixAndNote(g_uniforms.model, mat, 16, MTX_MODEL); return; }
                if (UniformNameIs(name, "modelView")) { CopyMatrixAndNote(g_uniforms.modelView, mat, 16, MTX_MODEL_VIEW); return; }
            }
            else if (name[1] == 'v')
            {
                if (UniformNameIs(name, "mvp")) { CopyMatrixAndNote(g_uniforms.mvp, mat, 16, MTX_MVP); return; }
            }
            return;
        case 'v':
            if (name[1] == 'i')
            {
                if (UniformNameIs(name, "view")) { CopyMatrixAndNote(g_uniforms.view, mat, 16, MTX_VIEW); return; }
                if (UniformNameIs(name, "viewProj")) { CopyMatrixAndNote(g_uniforms.viewProj, mat, 16, MTX_VIEW_PROJ); return; }
            }
            return;
        case 'p':
            if (UniformNameIs(name, "projection")) { CopyMatrixAndNote(g_uniforms.projection, mat, 16, MTX_PROJECTION); return; }
            return;
        case 'u':
            if (name[1] == 'S')
            {
                if (UniformNameIs(name, "uShadowMatrix")) { CopyMatrixAndNote(g_uniforms.uShadowMatrix, mat, 16, MTX_SHADOW); return; }
            }
            else if (name[1] == 'W')
            {
                if (UniformNameIs(name, "uWorldClipView")) { CopyMatrixAndNote(g_uniforms.uWorldClipView, mat, 16, MTX_WORLD_CLIP_VIEW); return; }
            }
            return;
        default:
            return;
    }
}

void MikuPan_GPUSetMatrix3(const char *name, const float *mat)
{
    if (!name || !mat) return;
    float *dst = nullptr;
    GxmMatrixTrack track = MTX_NORMAL;
    if (UniformNameIs(name, "normalMatrix")) dst = g_uniforms.normalMatrix;
    else if (UniformNameIs(name, "viewNormalMatrix"))
    {
        dst = g_uniforms.viewNormalMatrix;
        track = MTX_VIEW_NORMAL;
    }
    if (!dst) return;
    const float packed[12] = {
        mat[0], mat[1], mat[2], 0.0f,
        mat[3], mat[4], mat[5], 0.0f,
        mat[6], mat[7], mat[8], 0.0f
    };
    CopyMatrixAndNote(dst, packed, 12, track);
}

void MikuPan_GPUSetMatrixById(MikuPan_GPUMatrixId id, const float *mat)
{
    if (!mat) return;
    float *dst = nullptr;
    switch (id)
    {
        case MIKUPAN_GPU_MATRIX_MODEL: CopyMatrixAndNote(g_uniforms.model, mat, 16, MTX_MODEL); return;
        case MIKUPAN_GPU_MATRIX_VIEW: CopyMatrixAndNote(g_uniforms.view, mat, 16, MTX_VIEW); return;
        case MIKUPAN_GPU_MATRIX_PROJECTION: CopyMatrixAndNote(g_uniforms.projection, mat, 16, MTX_PROJECTION); return;
        case MIKUPAN_GPU_MATRIX_MODEL_VIEW: CopyMatrixAndNote(g_uniforms.modelView, mat, 16, MTX_MODEL_VIEW); return;
        case MIKUPAN_GPU_MATRIX_MVP: CopyMatrixAndNote(g_uniforms.mvp, mat, 16, MTX_MVP); return;
        case MIKUPAN_GPU_MATRIX_VIEW_PROJ: CopyMatrixAndNote(g_uniforms.viewProj, mat, 16, MTX_VIEW_PROJ); return;
        case MIKUPAN_GPU_MATRIX_NORMAL3: dst = g_uniforms.normalMatrix; break;
        case MIKUPAN_GPU_MATRIX_VIEW_NORMAL3: dst = g_uniforms.viewNormalMatrix; break;
        default: return;
    }
    const float packed[12] = {
        mat[0], mat[1], mat[2], 0.0f,
        mat[3], mat[4], mat[5], 0.0f,
        mat[6], mat[7], mat[8], 0.0f
    };
    CopyMatrixAndNote(dst, packed, 12,
                        id == MIKUPAN_GPU_MATRIX_NORMAL3 ? MTX_NORMAL : MTX_VIEW_NORMAL);
}

void MikuPan_GPUSetVec4(const char *name, const float *vec)
{
    if (!name || !vec) return;
    /* All names start with 'u'; dispatch on the second character, then confirm
     * with a full exact-match so match semantics equal the old strcmp chain. */
    if (name[0] != 'u')
        return;
    switch (name[1])
    {
        case 'C':
            if (UniformNameIs(name, "uColor")) { memcpy(g_uniforms.uColor, vec, 16); return; }
            return;
        case 'F':
            if (name[2] == 'o')
            {
                float *dst = UniformNameIs(name, "uFog") ? g_uniforms.uFog :
                             UniformNameIs(name, "uFogColor") ? g_uniforms.uFogColor : nullptr;
                if (dst && memcmp(dst, vec, 16) != 0)
                {
                    memcpy(dst, vec, 16);
                    ++g_fog_gen;
                }
            }
            else if (name[2] == 'r')
            {
                if (UniformNameIs(name, "uFramebufferUvOffset")) { memcpy(g_uniforms.uFramebufferUvOffset, vec, 16); return; }
                if (UniformNameIs(name, "uFramebufferUvScale")) { memcpy(g_uniforms.uFramebufferUvScale, vec, 16); return; }
                if (UniformNameIs(name, "uFramebufferContentUvMax")) { memcpy(g_uniforms.uFramebufferContentUvMax, vec, 16); return; }
            }
            return;
        case 'S':
            if (UniformNameIs(name, "uShadowSize")) { memcpy(g_uniforms.uShadowSize, vec, 16); return; }
            if (UniformNameIs(name, "uScreenNegative")) { memcpy(g_uniforms.uScreenNegative, vec, 16); return; }
            return;
        case 'T':
            if (UniformNameIs(name, "uTextureSize")) { memcpy(g_uniforms.uTextureSize, vec, 16); return; }
            return;
        case 'O':
            if (UniformNameIs(name, "uOutputSize")) { memcpy(g_uniforms.uOutputSize, vec, 16); return; }
            return;
        case 'P':
            if (name[2] == 'h')
            {
                if (UniformNameIs(name, "uPhotoNegativeContentRect")) { memcpy(g_uniforms.uPhotoNegativeContentRect, vec, 16); return; }
                if (UniformNameIs(name, "uPhotoNegativeRect")) { memcpy(g_uniforms.uPhotoNegativeRect, vec, 16); return; }
            }
            else if (name[2] == 's')
            {
                if (UniformNameIs(name, "uPs2Feedback")) { memcpy(g_uniforms.uPs2Feedback, vec, 16); return; }
            }
            return;
        case 'R':
            if (UniformNameIs(name, "uRenderSize")) { memcpy(g_uniforms.uRenderSize, vec, 16); return; }
            return;
        default:
            return;
    }
}

void MikuPan_GPUSetInt(const char *name, int value)
{
    if (!name) return;
    /* First/second-character dispatch with full exact-match confirmation keeps the
     * match semantics of the old strcmp chain. */
    switch (name[0])
    {
        case 'r':
            if (UniformNameIs(name, "renderNormals")) g_uniforms.uFlags0[0] = value;
            return;
        case 'd':
            if (UniformNameIs(name, "disableLighting")) g_uniforms.uFlags0[1] = value;
            return;
        case 's':
            if (UniformNameIs(name, "staticLighting")) g_uniforms.uFlags0[2] = value;
            return;
        case 'u':
            switch (name[1])
            {
                case 'M':
                    if (UniformNameIs(name, "uMeshLightingMode")) g_uniforms.uFlags0[3] = value;
                    else if (UniformNameIs(name, "uMirrorSurfacePass")) g_uniforms.uFlags1[0] = value;
                    return;
                case 'S':
                    if (UniformNameIs(name, "uShadowEnabled")) g_uniforms.uFlags1[1] = value;
                    else if (UniformNameIs(name, "uShadowDebugView")) g_uniforms.uFlags1[2] = value;
                    return;
                case 'U':
                    if (UniformNameIs(name, "uUseScreenPos")) g_uniforms.uFlags2[3] = value;
                    return;
                case 'C':
                    if (UniformNameIs(name, "uCrtEnabled")) g_uniforms.uFlags1[3] = value;
                    return;
                case 'B':
                    if (UniformNameIs(name, "uBlackWhiteMode") && g_uniforms.uFlags2[0] != value)
                    {
                        g_uniforms.uFlags2[0] = value;
                        ++g_surface_gen;
                    }
                    return;
                case 'P':
                    if (name[2] == 'h')
                    {
                        if (UniformNameIs(name, "uPhotoNegativeEnabled")) g_uniforms.uFlags2[1] = value;
                        else if (UniformNameIs(name, "uPhotoNegativeSourceEnabled")) g_uniforms.uFlags2[2] = value;
                    }
                    else if (name[2] == 's')
                    {
                        if (UniformNameIs(name, "uPs2FeedbackEnabled")) g_uniforms.uPadFlags[0] = value;
                        else if (UniformNameIs(name, "uPs2FeedbackPreviousEnabled")) g_uniforms.uPadFlags[1] = value;
                    }
                    return;
                case 'D':
                    if (UniformNameIs(name, "uDitherSoftMode")) g_uniforms.uPadFlags[2] = value;
                    return;
                case 'H':
                    if (UniformNameIs(name, "uHdrEnabled")) g_uniforms.uPadFlags[3] = value;
                    return;
                default:
                    return;
            }
        default:
            return;
    }
}

void MikuPan_GPUSetBlackWhiteTexel(int enabled)
{
    const int value = enabled ? 1 : 0;
    if (g_uniforms.uFlags3[0] != value)
    {
        g_uniforms.uFlags3[0] = value;
        ++g_surface_gen;
    }
}
void MikuPan_GPUSetUiHdrOutput(int enabled) { g_uniforms.uFlags3[1] = enabled ? 1 : 0; }

void MikuPan_GPUSetFloat(const char *name, float value)
{
    if (!name) return;
    /* First/second-character dispatch with full exact-match confirmation keeps the
     * match semantics of the old strcmp chain. */
    if (name[0] != 'u')
        return;
    switch (name[1])
    {
        case 'N':
            if (UniformNameIs(name, "uNormalLength")) g_uniforms.uParams0[0] = value;
            return;
        case 'S':
            if (UniformNameIs(name, "uShadowStrength")) g_uniforms.uParams0[1] = value;
            else if (UniformNameIs(name, "uShadowDepth")) g_uniforms.uParams1[3] = value;
            return;
        case 'B':
            if (UniformNameIs(name, "uBrightness")) g_uniforms.uParams0[2] = value;
            return;
        case 'G':
            if (UniformNameIs(name, "uGamma")) g_uniforms.uParams0[3] = value;
            return;
        case 'T':
            if (UniformNameIs(name, "uTime")) g_uniforms.uParams1[0] = value;
            return;
        case 'C':
            if (UniformNameIs(name, "uContrast")) g_uniforms.uParams1[2] = value;
            return;
        case 'P':
            if (name[2] == 'h')
            {
                if (UniformNameIs(name, "uPhotoNegativeStrength")) g_uniforms.uParams1[1] = value;
            }
            else if (name[2] == 's')
            {
                if (UniformNameIs(name, "uPs2FeedbackStrength")) g_uniforms.uPs2Feedback[0] = value;
                else if (UniformNameIs(name, "uPs2FeedbackBurn")) g_uniforms.uPs2Feedback[1] = value;
                else if (UniformNameIs(name, "uPs2FeedbackSaturation")) g_uniforms.uPs2Feedback[2] = value;
                else if (UniformNameIs(name, "uPs2FeedbackGhost")) g_uniforms.uPs2Feedback[3] = value;
            }
            return;
        default:
            return;
    }
}

void MikuPan_GPUSetVec2(const char *name, float x, float y)
{
    if (!name) return;
    /* First/second-character dispatch with a full exact-match confirmation, the
     * same pattern as the other uniform setters, instead of a strcmp chain. */
    if (name[0] != 'u')
        return;
    switch (name[1])
    {
        case 'S':
            if (UniformNameIs(name, "uShadowSize")) { g_uniforms.uShadowSize[0] = x; g_uniforms.uShadowSize[1] = y; }
            return;
        case 'T':
            if (UniformNameIs(name, "uTextureSize")) { g_uniforms.uTextureSize[0] = x; g_uniforms.uTextureSize[1] = y; }
            return;
        case 'O':
            if (UniformNameIs(name, "uOutputSize")) { g_uniforms.uOutputSize[0] = x; g_uniforms.uOutputSize[1] = y; }
            return;
        case 'R':
            if (UniformNameIs(name, "uRenderSize")) { g_uniforms.uRenderSize[0] = x; g_uniforms.uRenderSize[1] = y; }
            return;
        case 'F':
            if (UniformNameIs(name, "uFramebufferUvOffset")) { g_uniforms.uFramebufferUvOffset[0] = x; g_uniforms.uFramebufferUvOffset[1] = y; }
            else if (UniformNameIs(name, "uFramebufferUvScale")) { g_uniforms.uFramebufferUvScale[0] = x; g_uniforms.uFramebufferUvScale[1] = y; }
            else if (UniformNameIs(name, "uFramebufferContentUvMax")) { g_uniforms.uFramebufferContentUvMax[0] = x; g_uniforms.uFramebufferContentUvMax[1] = y; }
            return;
        default:
            return;
    }
}

/* Counts from ResolveUniformParam, logged once by MikuPan_InitShaders. */
struct UniformProbeStats
{
    int direct = 0;
    int fallback = 0;
};

/* Finds a default-uniform parameter and checks once whether UniPut may write
 * it with a plain copy. sceGxmSetUniformDataF writes a run of distinct
 * floats into a scratch image filled with a guard pattern; the parameter
 * goes direct only if exactly arraySize * componentCount words at resource
 * index * 4 now hold those floats bit for bit and no other byte changed.
 * F16 parameters, padded matrix rows or any layout this misses keep the
 * sceGxmSetUniformDataF path. */
static void ResolveUniformParam(GxmUniformParam &dst, const SceGxmProgram *prog,
                                const char *name, UniformProbeStats *stats)
{
    dst = GxmUniformParam{};
    if (!prog)
        return;
    const SceGxmProgramParameter *param = sceGxmProgramFindParameterByName(prog, name);
    if (!param)
        return;
    dst.p = param;
    const unsigned int res_index = sceGxmProgramParameterGetResourceIndex(param);
    dst.shadow_base = res_index * 2U;

    const uint32_t size = sceGxmProgramGetDefaultUniformBufferSize(prog);
    const unsigned int floats = sceGxmProgramParameterGetArraySize(param) *
                                sceGxmProgramParameterGetComponentCount(param);
    const size_t offset = (size_t)res_index * 4U;
    bool ok = sceGxmProgramParameterGetCategory(param) == SCE_GXM_PARAMETER_CATEGORY_UNIFORM &&
              sceGxmProgramParameterGetType(param) == SCE_GXM_PARAMETER_TYPE_F32 &&
              floats > 0 && floats <= 64 && size > 0 &&
              offset + (size_t)floats * 4U <= size;
    if (ok)
    {
        /* Guard bytes past the image catch a write beyond the buffer. */
        const size_t scratch_bytes = (size_t)size + 64U;
        uint8_t *scratch = (uint8_t *)malloc(scratch_bytes);
        float sentinel[64];
        for (unsigned int i = 0; i < floats; ++i)
            sentinel[i] = 1.0f + 0.1234567f * (float)(i + 1);
        if (!scratch)
        {
            ok = false;
        }
        else
        {
            memset(scratch, 0xA5, scratch_bytes);
            sceGxmSetUniformDataF(scratch, param, 0, floats, sentinel);
            ok = memcmp(scratch + offset, sentinel, (size_t)floats * 4U) == 0;
            for (size_t b = 0; ok && b < scratch_bytes; ++b)
            {
                if (b >= offset && b < offset + (size_t)floats * 4U)
                    continue;
                if (scratch[b] != 0xA5)
                    ok = false;
            }
            free(scratch);
        }
    }
    if (ok)
    {
        dst.direct_byte_offset = (int32_t)offset;
        dst.direct_max_floats = floats;
    }
    if (stats)
    {
        if (ok)
            ++stats->direct;
        else
            ++stats->fallback;
    }
}

/* --- mikupan_shader.h implementation -------------------------------------- */
int MikuPan_InitShaders()
{
    for (int i = 0; i < MAX_SHADER_PROGRAMS; ++i)
        shader_list[i] = (u_int)(i + 1);

    if (!g_gxm_inited || !g_patcher)
        return -1;
    if (g_shaders_loaded)
        return 0;

    int ok = 1;
    UniformProbeStats probe;
    for (int i = 0; i < VS_COUNT; ++i)
    {
        const bool loaded = LoadGxpFile(kVsNames[i], &g_vs_progs[i]);
        if (i < VS_MESH_0x12_AMB)
            ok &= loaded ? 1 : 0;
        const SceGxmProgram *p = g_vs_progs[i].program;
        VsParams &vp = g_vs_params[i];
        vp = VsParams{};
        if (p)
        {
            ResolveUniformParam(vp.uModel, p, "uModel", &probe);
            ResolveUniformParam(vp.uView, p, "uView", &probe);
            ResolveUniformParam(vp.uProjection, p, "uProjection", &probe);
            ResolveUniformParam(vp.uModelView, p, "uModelView", &probe);
            ResolveUniformParam(vp.uMvp, p, "uMvp", &probe);
            ResolveUniformParam(vp.uShadowMatrix, p, "uShadowMatrix", &probe);
            ResolveUniformParam(vp.uNormalMat, p, "uNormalMat", &probe);
            ResolveUniformParam(vp.uFog, p, "uFog", &probe);
            ResolveUniformParam(vp.uColor, p, "uColor", &probe);
            ResolveUniformParam(vp.uAmbient, p, "uAmbient", &probe);
            ResolveUniformParam(vp.uLightCounts, p, "uLightCounts", &probe);
            ResolveUniformParam(vp.uParDir, p, "uParDir", &probe);
            ResolveUniformParam(vp.uParDiffuse, p, "uParDiffuse", &probe);
            ResolveUniformParam(vp.uParSpecular, p, "uParSpecular", &probe);
            ResolveUniformParam(vp.uParHalfway, p, "uParHalfway", &probe);
            ResolveUniformParam(vp.uPointPos, p, "uPointPos", &probe);
            ResolveUniformParam(vp.uPointDiffuse, p, "uPointDiffuse", &probe);
            ResolveUniformParam(vp.uPointSpecular, p, "uPointSpecular", &probe);
            ResolveUniformParam(vp.uPointPower, p, "uPointPower", &probe);
            if (i == VS_CLEAR)
                ResolveUniformParam(vp.uClearZ, p, "uClearZ", &probe);
            if (IsSkinVS((GxmVsId)i))
            {
                ResolveUniformParam(vp.uBoneRows, p, "uBoneRows", &probe);
                ResolveUniformParam(vp.uSkinParams, p, "uSkinParams", &probe);
            }
        }
    }
    for (int i = 0; i < FS_COUNT; ++i)
    {
        const bool loaded = LoadGxpFile(kFsNames[i], &g_fs_progs[i]);
        if (i >= kFsLayouts) continue; // optional, fall back to the original patch
        if (i < FS_FINDER_BLUR_PREFILTER || i == FS_HEAT_GHOST)
            ok &= loaded ? 1 : 0;
        const SceGxmProgram *p = g_fs_progs[i].program;
        FsParams &fp = g_fs_params[i];
        fp = FsParams{};
        if (p)
        {
            const SceGxmProgramParameter *pt0 = sceGxmProgramFindParameterByName(p, "uTexture");
            const SceGxmProgramParameter *pt1 = sceGxmProgramFindParameterByName(p, "uAuxTexture");
            const SceGxmProgramParameter *pt2 = sceGxmProgramFindParameterByName(p, "uAuxTexture2");
            fp.tex0_unit = pt0 ? (int)sceGxmProgramParameterGetResourceIndex(pt0) : -1;
            fp.tex1_unit = pt1 ? (int)sceGxmProgramParameterGetResourceIndex(pt1) : -1;
            fp.tex2_unit = pt2 ? (int)sceGxmProgramParameterGetResourceIndex(pt2) : -1;
            if (i == FS_CLEAR)
                ResolveUniformParam(fp.uClearColor, p, "uClearColor", &probe);
            ResolveUniformParam(fp.uMovieYuv, p, "uMovieYuv", &probe);
            ResolveUniformParam(fp.uMovieYuvCoef, p, "uMovieYuvCoef", &probe);
            ResolveUniformParam(fp.uFog, p, "uFog", &probe);
            ResolveUniformParam(fp.uFogColor, p, "uFogColor", &probe);
            ResolveUniformParam(fp.uParams0, p, "uParams0", &probe);
            ResolveUniformParam(fp.uParams1, p, "uParams1", &probe);
            ResolveUniformParam(fp.uMaterialAlpha, p, "uMaterialAlpha", &probe);
            ResolveUniformParam(fp.uBwAlpha, p, "uBwAlpha", &probe);
            ResolveUniformParam(fp.uFlags0, p, "uFlags0", &probe);
            ResolveUniformParam(fp.uFlags1, p, "uFlags1", &probe);
            ResolveUniformParam(fp.uFlags2, p, "uFlags2", &probe);
            ResolveUniformParam(fp.uFlags3, p, "uFlags3", &probe);
            ResolveUniformParam(fp.uPadFlags, p, "uPadFlags", &probe);
            ResolveUniformParam(fp.uFixedAlpha, p, "uFixedAlpha", &probe);
            ResolveUniformParam(fp.uRenderSize, p, "uRenderSize", &probe);
            ResolveUniformParam(fp.uTextureSize, p, "uTextureSize", &probe);
            ResolveUniformParam(fp.uFramebufferUvOffset, p, "uFramebufferUvOffset", &probe);
            ResolveUniformParam(fp.uFramebufferUvScale, p, "uFramebufferUvScale", &probe);
            ResolveUniformParam(fp.uFramebufferContentUvMax, p, "uFramebufferContentUvMax", &probe);
            ResolveUniformParam(fp.uPhotoNegativeContentRect, p, "uPhotoNegativeContentRect", &probe);
            ResolveUniformParam(fp.uPhotoNegativeRect, p, "uPhotoNegativeRect", &probe);
            ResolveUniformParam(fp.uPs2Feedback, p, "uPs2Feedback", &probe);
            ResolveUniformParam(fp.uScreenNegative, p, "uScreenNegative", &probe);
            ResolveUniformParam(fp.uSpotCount, p, "uSpotCount", &probe);
            ResolveUniformParam(fp.uSpotPos, p, "uSpotPos", &probe);
            ResolveUniformParam(fp.uSpotDir, p, "uSpotDir", &probe);
            ResolveUniformParam(fp.uSpotDiff, p, "uSpotDiff", &probe);
            ResolveUniformParam(fp.uSpotSpec, p, "uSpotSpec", &probe);
            ResolveUniformParam(fp.uSpotPow, p, "uSpotPow", &probe);
            ResolveUniformParam(fp.uSpotInt, p, "uSpotInt", &probe);
            ResolveUniformParam(fp.uSpot0Pos, p, "uSpot0Pos", &probe);
            ResolveUniformParam(fp.uSpot0Dir, p, "uSpot0Dir", &probe);
            ResolveUniformParam(fp.uSpot0Diff, p, "uSpot0Diff", &probe);
            ResolveUniformParam(fp.uSpot0Spec, p, "uSpot0Spec", &probe);
            ResolveUniformParam(fp.uSpot0Pow, p, "uSpot0Pow", &probe);
            ResolveUniformParam(fp.uSpot0Int, p, "uSpot0Int", &probe);
            ResolveUniformParam(fp.uGrade, p, "uGrade", &probe);
        }
    }

    // Validate the optional variants once. Missing or unpatchable shaders keep
    // using the original blur and grain paths without repeated attempts.
    g_finder_blur_ready = ok &&
        g_fs_params[FS_FINDER_BLUR_PREFILTER].tex0_unit == 0 &&
        g_fs_params[FS_FINDER_BLUR_PREFILTER].uTextureSize.p &&
        g_fs_params[FS_FINDER_BLUR_COMPOSITE].uRenderSize.p &&
        GetOrCreateFragmentProgram(FS_FINDER_BLUR_PREFILTER, VS_SPRITE, 0,
                                   MIKUPAN_GPU_BLEND_NORMAL, SCE_GXM_COLOR_MASK_ALL, false) &&
        GetOrCreateFragmentProgram(FS_FINDER_BLUR_COMPOSITE, VS_SPRITE, 0,
                                   MIKUPAN_GPU_BLEND_NORMAL, SCE_GXM_COLOR_MASK_ALL, false);
    g_finder_dither_boost_ready = ok &&
        GetOrCreateFragmentProgram(FS_FINDER_DITHER_BOOST, VS_SPRITE, 1,
                                   MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD, SCE_GXM_COLOR_MASK_ALL, false);
    // Match the stock sampler layout before accepting a specialized program.
    const auto heat_valid = [&](GxmFsId fs) {
        const auto &p = g_fs_params[fs];
        const auto &base = g_fs_params[FS_HEAT_HAZE];
        return ok && g_fs_progs[fs].program && p.tex0_unit == 0 && p.tex1_unit < 0 &&
               base.tex0_unit == 0 && base.tex1_unit < 0;
    };
    g_heat_ready[FS_HEAT_DEFORM_COLOR] = heat_valid(FS_HEAT_DEFORM_COLOR) &&
        g_fs_params[FS_HEAT_DEFORM_COLOR].uRenderSize.p;
    g_heat_ready[FS_HEAT_PARTICLE_COLOR] = heat_valid(FS_HEAT_PARTICLE_COLOR) &&
        g_fs_params[FS_HEAT_PARTICLE_COLOR].uFramebufferUvOffset.p &&
        g_fs_params[FS_HEAT_PARTICLE_COLOR].uFramebufferUvScale.p &&
        g_fs_params[FS_HEAT_PARTICLE_COLOR].uFramebufferContentUvMax.p;
    // The single-read variant uses sampler zero only and zero uniform words.
    // Older GXPs expose uRenderSize and still receive the physical render size.
    g_heat_ready[FS_HEAT_PAIR] = heat_valid(FS_HEAT_PAIR) &&
        (g_fs_params[FS_HEAT_PAIR].uRenderSize.p ||
         sceGxmProgramGetDefaultUniformBufferSize(g_fs_progs[FS_HEAT_PAIR].program) == 0);
    MikuPan_DiagLog("GXM: deform_color=%d particle_color=%d pair=%d",
                    g_heat_ready[FS_HEAT_DEFORM_COLOR], g_heat_ready[FS_HEAT_PARTICLE_COLOR], g_heat_ready[FS_HEAT_PAIR]);
    g_post_ready[FS_UNTEX_POSITIVE] = ok && g_fs_progs[FS_UNTEX_POSITIVE].program &&
        g_fs_params[FS_UNTEX_POSITIVE].tex0_unit < 0 && g_fs_params[FS_UNTEX_POSITIVE].tex1_unit < 0 &&
        sceGxmProgramGetDefaultUniformBufferSize(g_fs_progs[FS_UNTEX_POSITIVE].program) == 0;
    g_post_ready[FS_POSTPROCESS_INVERT128] = ok && g_fs_progs[FS_POSTPROCESS_INVERT128].program &&
        g_fs_params[FS_POSTPROCESS_INVERT128].tex0_unit == 0 && g_fs_params[FS_POSTPROCESS_INVERT128].tex1_unit < 0 &&
        sceGxmProgramGetDefaultUniformBufferSize(g_fs_progs[FS_POSTPROCESS_INVERT128].program) == 0;
    MikuPan_DiagLog("GXM: untex_positive=%d postprocess_invert128=%d",
                    g_post_ready[FS_UNTEX_POSITIVE], g_post_ready[FS_POSTPROCESS_INVERT128]);
    g_solid_color_ready = ok && g_fs_params[FS_CLEAR].uClearColor.p;
    const auto spot2_valid = [](GxmFsId fs, bool diffuse = false) {
        const FsParams &p = g_fs_params[fs];
        return p.tex0_unit == 0 && p.uFog.p && p.uFogColor.p && p.uBwAlpha.p &&
               p.uSpotPos.p && p.uSpotDir.p && p.uSpotDiff.p && (diffuse || p.uSpotSpec.p) && p.uSpotInt.p;
    };
    g_spot2_ready = ok && spot2_valid(FS_MESH_OPAQUE_SPOT2) && spot2_valid(FS_MESH_CUTOUT_SPOT2);
    g_spot1du_ready = ok && spot2_valid(FS_MESH_OPAQUE_SPOT1DU,true) &&
        spot2_valid(FS_MESH_CUTOUT_SPOT1DU,true);
    g_color_spots_ready = g_spot2_ready &&
        spot2_valid(FS_MESH_OPAQUE_SPOT2DU, true) && spot2_valid(FS_MESH_CUTOUT_SPOT2DU, true) &&
        spot2_valid(FS_MESH_OPAQUE_SPOT2SU) && spot2_valid(FS_MESH_CUTOUT_SPOT2SU);
    /* The three-spot programs take the same packed uniforms as the pairs, with
     * a third array entry and uSpotSpec only in the su variants. */
    g_spot3_ready = ok && spot2_valid(FS_MESH_OPAQUE_SPOT3DU, true);
    g_color_spots3_ready = g_spot3_ready &&
        spot2_valid(FS_MESH_CUTOUT_SPOT3DU, true) &&
        spot2_valid(FS_MESH_OPAQUE_SPOT3SU) && spot2_valid(FS_MESH_CUTOUT_SPOT3SU);
    g_grade_ready = ok && g_fs_progs[FS_POSTPROCESS_GRADE].program &&
                    g_fs_params[FS_POSTPROCESS_GRADE].tex0_unit == 0 &&
                    g_fs_params[FS_POSTPROCESS_GRADE].uGrade.p;
    MikuPan_DiagLog("GXM: color_spots=%d spot3=%d grade=%d",
                    g_color_spots_ready, g_color_spots3_ready, g_grade_ready);
    g_sprite_cutout_ready = ok && g_fs_params[FS_SPRITE_CUTOUT].tex0_unit == 0;
    g_movie_yuv_ready = ok && g_fs_progs[FS_MOVIE_YUV].program &&
                        g_fs_params[FS_MOVIE_YUV].tex0_unit == 0 &&
                        g_fs_params[FS_MOVIE_YUV].tex1_unit == 1 &&
                        g_fs_params[FS_MOVIE_YUV].tex2_unit == 2 &&
                        g_fs_params[FS_MOVIE_YUV].uMovieYuv.p &&
                        g_fs_params[FS_MOVIE_YUV].uMovieYuvCoef.p;
    MikuPan_DiagLog("GXM: movie_yuv=%d", g_movie_yuv_ready);
    g_negative_ready = ok && g_fs_params[FS_POSTPROCESS_NEGATIVE].tex0_unit == 0 &&
                       g_fs_params[FS_POSTPROCESS_NEGATIVE].uScreenNegative.p;
    g_band_ready = ok && g_fs_params[FS_POSTPROCESS_BAND].tex0_unit == 0 &&
                   g_fs_params[FS_POSTPROCESS_BAND].uPhotoNegativeContentRect.p;
    MikuPan_DiagLog("GXM: spot2=%d sprite_cutout=%d negative=%d",
                    g_spot2_ready, g_sprite_cutout_ready, g_negative_ready);
    g_shaders_loaded = (ok != 0);

    bool skin_ready = false;
#if defined(MIKUPAN_VITA_GPU_SKINNING)
    skin_ready = ok != 0 &&
                 g_vs_progs[VS_MESH_0x2_SKIN].program && g_vs_progs[VS_MESH_0xA_SKIN].program &&
                 ProbeSkinUniforms();
#endif
    g_gpu_skin_available = skin_ready ? 1 : 0;
    g_skin_par_ready = skin_ready &&
        g_vs_progs[VS_MESH_0x2_SKIN_PAR].program && g_vs_progs[VS_MESH_0xA_SKIN_PAR].program &&
        g_vs_params[VS_MESH_0x2_SKIN_PAR].uMvp.p && g_vs_params[VS_MESH_0x2_SKIN_PAR].uView.p &&
        g_vs_params[VS_MESH_0x2_SKIN_PAR].uFog.p && g_vs_params[VS_MESH_0x2_SKIN_PAR].uAmbient.p &&
        g_vs_params[VS_MESH_0x2_SKIN_PAR].uLightCounts.p && g_vs_params[VS_MESH_0x2_SKIN_PAR].uParDir.p &&
        g_vs_params[VS_MESH_0x2_SKIN_PAR].uParDiffuse.p && g_vs_params[VS_MESH_0x2_SKIN_PAR].uParSpecular.p &&
        g_vs_params[VS_MESH_0x2_SKIN_PAR].uParHalfway.p &&
        g_vs_params[VS_MESH_0xA_SKIN_PAR].uMvp.p && g_vs_params[VS_MESH_0xA_SKIN_PAR].uView.p &&
        g_vs_params[VS_MESH_0xA_SKIN_PAR].uFog.p && g_vs_params[VS_MESH_0xA_SKIN_PAR].uAmbient.p &&
        g_vs_params[VS_MESH_0xA_SKIN_PAR].uLightCounts.p && g_vs_params[VS_MESH_0xA_SKIN_PAR].uParDir.p &&
        g_vs_params[VS_MESH_0xA_SKIN_PAR].uParDiffuse.p && g_vs_params[VS_MESH_0xA_SKIN_PAR].uParSpecular.p &&
        g_vs_params[VS_MESH_0xA_SKIN_PAR].uParHalfway.p;
    ApplyGpuSkinningState(skin_ready ? MikuPan_VitaGpuSkinning : 0);
    MikuPan_DiagLog("GXM: skin_ready=%d skin_par_ready=%d", (int)skin_ready, (int)g_skin_par_ready);
#ifdef MIKUPAN_VITA_BASE_MESH_VS
    g_vertex_variants = false;
#else
    g_vertex_variants = ok != 0;
    for (int i = VS_MESH_0x12_AMB; i < VS_MESH_0x2_SKIN; ++i)
    {
        const auto &p = g_vs_params[i];
        const bool world = IsWorldSpaceMeshVS((GxmVsId)i);
        g_vertex_variants &= p.uMvp.p && p.uFog.p && p.uAmbient.p &&
            (world ? p.uView.p != nullptr : (p.uModelView.p && p.uNormalMat.p)) &&
            (i == VS_MESH_0x12_AMB ||
             (p.uLightCounts.p && p.uParDir.p && p.uParDiffuse.p &&
              (i >= VS_MESH_0x2_DIFF || (p.uParSpecular.p && p.uParHalfway.p))));
    }
#endif
    MikuPan_DiagLog("GXM: vs_short=%d", (int)g_vertex_variants);
    MikuPan_DiagLog("GXM: MikuPan_InitShaders ok=%d (%d VS + %d FS)", ok, (int)VS_COUNT, (int)FS_COUNT);
    MikuPan_DiagLog("GXM: uniform params direct=%d fallback=%d", probe.direct, probe.fallback);
    return g_shaders_loaded ? 0 : -1;
}

u_int MikuPan_SetCurrentShaderProgram(int shader_program)
{
    int eff = (g_shader_override >= 0 && g_shader_override < MAX_SHADER_PROGRAMS)
                  ? g_shader_override : shader_program;
    if (eff >= 0 && eff < MAX_SHADER_PROGRAMS)
        g_current_shader = eff;
    return (u_int)g_current_shader;
}

u_int MikuPan_GetCurrentShaderProgram() { return (u_int)g_current_shader; }
void MikuPan_SetUniformMatrix4fvToAllShaders(float *mat, char *name) { MikuPan_GPUSetMatrix4(name, mat); }
void MikuPan_SetUniformMatrix3fvToAllShaders(float *mat, char *name) { MikuPan_GPUSetMatrix3(name, mat); }
void MikuPan_SetUniformMatrix4fvToCurrentShader(float *mat, char *name) { MikuPan_GPUSetMatrix4(name, mat); }
void MikuPan_SetUniformMatrix3fvToCurrentShader(float *mat, char *name) { MikuPan_GPUSetMatrix3(name, mat); }
void MikuPan_SetUniform4fvToAllShaders(float *vector, char *name) { MikuPan_GPUSetVec4(name, vector); }
void MikuPan_SetUniform4fvToCurrentShader(float *vector, char *name) { MikuPan_GPUSetVec4(name, vector); }
void MikuPan_SetUniform1iToAllShaders(int value, char *name) { MikuPan_GPUSetInt(name, value); }
void MikuPan_SetUniform1iToCurrentShader(int value, char *name) { MikuPan_GPUSetInt(name, value); }
void MikuPan_SetUniform1fToAllShaders(float value, char *name) { MikuPan_GPUSetFloat(name, value); }
void MikuPan_SetUniform1fToCurrentShader(float value, char *name) { MikuPan_GPUSetFloat(name, value); }
void MikuPan_SetUniform2fToAllShaders(float x, float y, char *name) { MikuPan_GPUSetVec2(name, x, y); }
void MikuPan_SetUniform2fToCurrentShader(float x, float y, char *name) { MikuPan_GPUSetVec2(name, x, y); }
void MikuPan_ResetShaderCache(void) { ++g_shader_gen; }
unsigned int MikuPan_GetShaderGeneration(void) { return g_shader_gen; }
void MikuPan_SetShaderOverride(int shader_index) { g_shader_override = shader_index; }
int MikuPan_GetShaderOverride(void) { return g_shader_override; }
int MikuPan_ReloadShader(int idx, char *err_buf, int err_buf_size) { (void)idx; (void)err_buf; (void)err_buf_size; return 0; }
int MikuPan_ReloadAllShaders(char *err_buf, int err_buf_size) { (void)err_buf; (void)err_buf_size; return 0; }
const char *MikuPan_GetShaderName(int idx) { (void)idx; return "gxm"; }
const char *MikuPan_GetShaderVertSource(int idx) { (void)idx; return NULL; }
const char *MikuPan_GetShaderGeomSource(int idx) { (void)idx; return NULL; }
const char *MikuPan_GetShaderFragSource(int idx) { (void)idx; return NULL; }

MIKUPAN_NAMESPACE_END
#endif
