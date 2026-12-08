/* Direct sceGxm GPU backend for MikuPan on PS Vita.
 * Implements mikupan_gpu.h and mikupan_shader.h with offline-compiled .gxp
 * shaders, split-scene depth/color preservation, 4-frame ring scratch, and
 * deferred resource reclamation. */

#include "mikupan/mikupan_region.h"
#include "mikupan/rendering/mikupan_gpu.h"
#include "mikupan/rendering/mikupan_meshcache.h"
#include "mikupan/rendering/mikupan_shader.h"
#include "mikupan/rendering/mikupan_gl_compat.h"
#include "mikupan/rendering/mikupan_profiler.h"
#include "graphics/graph3d/sgsu.h"
#include "../gpu_null/mikupan_gpu_null.h"
#include "../platform/power_cb.h"
#include "../platform/vita_diag.h"
#include "gxm_alloc.h"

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
#include <psp2/display.h>
#include <psp2/gxm.h>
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

static MikuPan_GPUUniformBlock g_uniforms = {};
alignas(16) static MikuPan_LightData g_lights = {};
/* Bumped whenever a g_lights field other than uMaterialAlpha may have
 * changed (see ActiveSpots and UploadDrawUniforms). */
static uint32_t g_lights_gen = 0;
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
    uint64_t spot_draws = 0;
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
/* MikuPan_ScreenCopyReason of the next MikuPan_GPUCopyTexture. */
static int g_copy_reason = 0;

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
             " | bu_kb=%.1f dp=%.2fms dg=%.2fms | uni_hwm=%lu uni_fallback=%llu",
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
             (unsigned long long)g_perf.uni_fallback);
    for (int i = 0; i < kCopyReasonCount; ++i)
        g_perf.copy_reasons[i] = 0;
    g_perf.copies_phase_reused = 0;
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
    g_perf.spot_draws = 0;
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

static void FlushDeferredFrees(uint32_t slot)
{
    auto &list = g_deferred_frees[slot];
    for (const auto &item : list)
    {
        if (item.is_cdram)
            g_cdram_heap.Free(item.ptr);
        else
            g_lpddr_heap.Free(item.ptr);
    }
    list.clear();
}

static void *AllocRing(size_t bytes, size_t align = 16U)
{
    if (!g_ring_base || bytes == 0)
        return nullptr;
    size_t off = (g_ring_offset + align - 1U) & ~(align - 1U);
    if (off + bytes > kRingSliceBytes)
        return nullptr;
    g_ring_offset = off + bytes;
    g_perf.ring_bytes += bytes;
    const size_t slice = (size_t)(g_frame_index % kRingSlots) * kRingSliceBytes;
    return g_ring_base + slice + off;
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
    sceKernelGetMemBlockBase(uid, &ptr);
    if (sceGxmMapMemory(ptr, size, attrib) != 0)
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
    sceKernelGetMemBlockBase(uid, &ptr);
    if (sceGxmMapVertexUsseMemory(ptr, size, out_offset) != 0)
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
    sceKernelGetMemBlockBase(uid, &ptr);
    if (sceGxmMapFragmentUsseMemory(ptr, size, out_offset) != 0)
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

/* The notification is a fragment-completion token, not a GPU timestamp.
 * Sample it independently of the display queue so vblank waiting cannot
 * hide GPU readiness. The render and display threads never wait for it. */
static constexpr unsigned int kTraceNotifSlot = 65;
static volatile unsigned int *g_trace_notif_addr = nullptr;
static uint32_t g_trace_notif_serial = 0;
struct TraceGpuJob
{
    SceGxmNotification notif;
    uint64_t submit;
    uint32_t tag;
};
struct TraceScene
{
    SceGxmNotification notif = {};
    uint64_t submit = 0;
};
static constexpr uint32_t kTraceGpuJobs = 32;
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
            MikuPan_TraceGpu(job.tag, SDL_GetPerformanceCounter());
        else if (!stop && SDL_GetPerformanceCounter() - job.submit < g_trace_gpu_timeout)
        {
            sceKernelDelayThread(500);
            continue;
        }
        g_trace_gpu_read.store(++read, std::memory_order_release);
    }
}

extern "C" void MikuPan_GxmStartTraceGpu(void)
{
    if (!g_gxm_inited)
        return;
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

static bool ObserveTraceScene(const TraceScene &scene, uint32_t tag)
{
    if (!g_trace_notif_addr || !scene.notif.address)
        return false;
    const uint32_t write = g_trace_gpu_write.load(std::memory_order_relaxed);
    if (write - g_trace_gpu_read.load(std::memory_order_acquire) >= kTraceGpuJobs)
        return false;
    g_trace_gpu_jobs[write % kTraceGpuJobs] = {scene.notif, scene.submit, tag};
    g_trace_gpu_write.store(write + 1, std::memory_order_release);
    sceKernelSignalSema(g_trace_gpu_wake, 1);
    return true;
}

/* --- Shaders -------------------------------------------------------------- */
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
    VS_COUNT
};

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
    FS_COUNT
};

static const char *kVsNames[VS_COUNT] = {
    "clear_v", "sprite_v", "untex_v", "bbox_v",
    "mesh_0x2_v", "mesh_0xA_v", "mesh_0x12_v",
    "shadow_sil_v", "shadow_recv_v"
};

static const char *kFsNames[FS_COUNT] = {
    "clear_f", "sprite_fast_f", "sprite_f", "sprite_alpha_f", "heat_haze_f", "finder_blur_f", "untex_f",
    "mesh_opaque_fast_f", "mesh_opaque_spot1_f", "mesh_opaque_spot_f", "mesh_opaque_f",
    "mesh_cutout_fast_f", "mesh_cutout_spot1_f", "mesh_cutout_spot_f", "mesh_cutout_f",
    "mesh_shadow_caster_f", "mesh_mirror_f",
    "shadow_sil_f", "shadow_recv_f", "postprocess_fast_f", "postprocess_f"
};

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
};

struct FsParams
{
    int tex0_unit = -1;
    int tex1_unit = -1;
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
};

static LoadedProgram g_vs_progs[VS_COUNT];
static LoadedProgram g_fs_progs[FS_COUNT];
static VsParams g_vs_params[VS_COUNT];
static FsParams g_fs_params[FS_COUNT];
static bool g_shaders_loaded = false;

/* Vertex program cache keyed by (GxmVsId, pipeline_type) */
static SceGxmVertexProgram *g_vp_cache[VS_COUNT][MAX_NUMBER_OF_PIPELINES + 1] = {};
static constexpr int kClearPipelineSlot = MAX_NUMBER_OF_PIPELINES;

/* Fragment program cache */
struct FragCacheEntry
{
    uint64_t key;
    SceGxmFragmentProgram *fp;
};
static std::vector<FragCacheEntry> g_fp_cache;
static uint64_t g_fp_mru_key = 0;
static SceGxmFragmentProgram *g_fp_mru = nullptr;

static bool LoadGxpFile(const char *name, LoadedProgram *out)
{
    char path[160];
    FILE *f = nullptr;
    snprintf(path, sizeof(path), "app0:shaders/%s.gxp", name);
    f = fopen(path, "rb");
    if (!f)
    {
        snprintf(path, sizeof(path), "ux0:data/MikuPan/shaders/%s.gxp", name);
        f = fopen(path, "rb");
    }
    if (!f)
    {
        MikuPan_DiagLog("GXM: failed to open shader %s.gxp", name);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0)
    {
        fclose(f);
        return false;
    }
    void *buf = malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz)
    {
        free(buf);
        fclose(f);
        return false;
    }
    fclose(f);

    const SceGxmProgram *prog = (const SceGxmProgram *)buf;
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

static SceGxmVertexProgram *GetOrCreateVertexProgram(GxmVsId vs, int pipe_type)
{
    if (vs < 0 || vs >= VS_COUNT || pipe_type < 0 || pipe_type > kClearPipelineSlot)
        return nullptr;
    if (g_vp_cache[vs][pipe_type])
        return g_vp_cache[vs][pipe_type];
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

/* Backend-only blend mode (outside MikuPan_GPUBlendMode): dst = dst, src
 * ignored. The draw runs the full fragment path with every channel enabled
 * yet leaves the colour buffer unchanged. Used by the depth-query probes. */
static constexpr int kGxmBlendKeepDst = 0xF0;

static SceGxmFragmentProgram *GetOrCreateFragmentProgram(GxmFsId fs, GxmVsId vs,
                                                         int blend_enabled, int blend_mode_low,
                                                         uint8_t color_mask, bool is_r8)
{
    if (fs < 0 || fs >= FS_COUNT || !g_fs_progs[fs].patcher_id || !g_vs_progs[vs].program)
        return nullptr;

    const uint64_t key = ((uint64_t)fs) | ((uint64_t)vs << 8) |
                         ((uint64_t)(blend_enabled ? 1 : 0) << 16) |
                         ((uint64_t)(blend_mode_low & 0xFF) << 20) |
                         ((uint64_t)color_mask << 28) |
                         ((uint64_t)(is_r8 ? 1 : 0) << 36);

    /* Consecutive draws nearly always ask for the same variant. */
    if (g_fp_mru && g_fp_mru_key == key)
        return g_fp_mru;

    for (const auto &e : g_fp_cache)
    {
        if (e.key == key)
        {
            g_fp_mru_key = key;
            g_fp_mru = e.fp;
            return e.fp;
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
    return fp;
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
    MikuPan_GPUBufferKind kind = MIKUPAN_GPU_BUFFER_VERTEX;
    void *data = nullptr;
    size_t capacity = 0;
    size_t size = 0;
    bool is_streaming = false;
    bool is_cdram = false;
    bool in_recycle_list = false;
    uint32_t upload_count = 0;
    uint32_t last_ring_frame = 0xFFFFFFFFu;
    /* Allocated size of the current persistent block (>= size). */
    size_t block_cap = 0;
    RetiredList *retired = nullptr;
};

struct TextureEntry
{
    bool used = false;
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
    bool has_cutout = false;
    bool has_semi_alpha = true;
    int last_nearest = -1;
    /* Bumped from g_texture_write_serial whenever something renders into or
     * uploads this texture; lets MikuPan_GPUCopyTexture skip repeat copies. */
    uint32_t write_serial = 0;
    void *data = nullptr;
    SceGxmTexture gxm_tex;
    SceGxmColorSurface color_surf;
    SceGxmDepthStencilSurface depth_surf;
    SceGxmRenderTarget *rt = nullptr;
};

struct VaoEntry
{
    bool used = false;
    int pipeline_type = 0;
    unsigned int num_buffers = 0;
    unsigned int buffers[4] = {};
    unsigned int ibo = 0;
};

/* The resource tables live on the newlib heap, not in the static image: as
 * arrays they cost 512 KiB (textures) + 256 KiB (VAOs) of .bss and 224 KiB
 * (buffers, constant-initialized because of last_ring_frame) of .data, and
 * .bss is capped at 45 MiB. They are allocated by dynamic initialization at
 * startup, before main() and before any GPU call, so every g_*[i] access stays
 * valid and the call sites keep plain array syntax. new[] runs the default
 * member initializers, so each entry starts exactly as the static array did. */
static BufferEntry (&g_buffers)[kMaxBuffers] = *new BufferEntry[1][kMaxBuffers];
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
    if (!b.data)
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
    rb.ptr = b.data;
    rb.cap = (uint32_t)(b.block_cap ? b.block_cap : b.size);
    rb.frame = g_frame_index;
    rb.is_cdram = b.is_cdram;
    b.data = nullptr;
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
static int g_scene_w = 480;
static int g_scene_h = 336;
static int g_logical_scene_w = 640;
static int g_logical_scene_h = 448;

/* Bound pipeline/render state */
static unsigned int g_bound_vao = 0;
static unsigned int g_bound_tex[2] = {0, 0};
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
            g_buffers[i].used = true;
            ++g_live_buffers;
            return i;
        }
    }
    return 0;
}

static unsigned int AllocTextureSlot()
{
    for (unsigned int i = 1; i < kMaxTextures; ++i)
    {
        if (!g_textures[i].used)
        {
            g_textures[i] = TextureEntry{};
            g_textures[i].used = true;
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
static constexpr unsigned int kCachedTexUnits = 16;

struct DrawStateCache
{
    const SceGxmVertexProgram *vp;
    const SceGxmFragmentProgram *fp;
    int cull;
    int two_sided;
    int poly;
    int depth_func;
    int depth_write;
    int depth_bias;
    const void *streams[4];
    const void *vs_uniforms;
    const void *fs_uniforms;
    uint32_t tex_valid;
    SceGxmTexture tex[kCachedTexUnits];
};
static DrawStateCache g_dc;

static void InvalidateDrawCache()
{
    g_dc.vp = nullptr;
    g_dc.fp = nullptr;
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
    g_dc.tex_valid = 0;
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

struct PackedSpots;

struct UniformImage
{
    bool inited = false;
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
    uint32_t lights_gen = 0;
    uint32_t matrices_gen = 0;
    bool matrices_shadow_recv = false;
    const PackedSpots *spots = nullptr;
    uint32_t spots_gen = 0;
};
static UniformImage g_vs_uni[VS_COUNT];
static UniformImage g_fs_uni[FS_COUNT];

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

static void InitUniformImage(UniformImage &u, const SceGxmProgram *prog)
{
    u.inited = true;
    u.size = prog ? sceGxmProgramGetDefaultUniformBufferSize(prog) : 0;
    if (u.size == 0)
        return;
    u.image = (uint8_t *)calloc(1, u.size);
    u.shadow = (float *)malloc((size_t)u.size * 2U);
    if (!u.image || !u.shadow)
    {
        free(u.image);
        free(u.shadow);
        u.image = nullptr;
        u.shadow = nullptr;
        u.size = 0;
        return;
    }
    /* All-ones bytes never match real input, so the first write always lands. */
    memset(u.shadow, 0xFF, (size_t)u.size * 2U);
    u.dirty = true;
    u.gpu_copy = nullptr;
    u.gens_valid = false;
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

static inline void UniPut(UniformImage &u, const GxmUniformParam &prm,
                          unsigned int count, const float *data)
{
    const SceGxmProgramParameter *p = prm.p;
    if (!p)
        return;
    /* Resource indices count 32-bit words; F16 parameters pack two values per
     * word, so 2 shadow floats per word keep every parameter's slot apart. */
    const unsigned int base = prm.shadow_base;
    if (base + count <= u.size / 2U)
    {
        float *sh = u.shadow + base;
        if (WordsEqual(sh, data, count))
            return;
        WordsCopy(sh, data, count);
    }
    /* A verified plain F32 block takes the bytes sceGxmSetUniformDataF would
     * write; anything else (F16, padded rows, larger counts) keeps the call. */
    if (prm.direct_byte_offset >= 0 && count <= prm.direct_max_floats)
        WordsCopy(u.image + prm.direct_byte_offset, data, count);
    else
        sceGxmSetUniformDataF(u.image, p, 0, count, data);
    u.dirty = true;
}

static void UniCommit(UniformImage &u, bool fragment)
{
    const void **bound = fragment ? &g_dc.fs_uniforms : &g_dc.vs_uniforms;
    if (!u.dirty && u.gpu_copy && u.gpu_frame == g_frame_index)
    {
        if (*bound != u.gpu_copy)
        {
            if (fragment)
                sceGxmSetFragmentDefaultUniformBuffer(g_ctx, u.gpu_copy);
            else
                sceGxmSetVertexDefaultUniformBuffer(g_ctx, u.gpu_copy);
            *bound = u.gpu_copy;
        }
        return;
    }

    void *dst = AllocUniformRing(u.size);
    if (dst)
    {
        memcpy(dst, u.image, u.size);
        if (fragment)
            sceGxmSetFragmentDefaultUniformBuffer(g_ctx, dst);
        else
            sceGxmSetVertexDefaultUniformBuffer(g_ctx, dst);
        u.gpu_copy = dst;
        u.gpu_frame = g_frame_index;
        u.dirty = false;
        *bound = dst;
        ++g_perf.uniform_uploads;
        return;
    }

    void *rb = nullptr;
    const int rc = fragment ? sceGxmReserveFragmentDefaultUniformBuffer(g_ctx, &rb)
                            : sceGxmReserveVertexDefaultUniformBuffer(g_ctx, &rb);
    if (rc == 0 && rb)
        memcpy(rb, u.image, u.size);
    ++g_perf.uni_fallback;
    /* The reserved block belongs to libgxm's ring: never rebind it later. */
    u.gpu_copy = nullptr;
    *bound = nullptr;
}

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

static void DrawClearQuad(bool clear_color, bool clear_depth)
{
    if (!g_in_scene || !g_ctx || !g_clear_quad_verts || !g_clear_quad_idx)
        return;
    SceGxmVertexProgram *vp = GetOrCreateVertexProgram(VS_CLEAR, kClearPipelineSlot);
    const uint8_t mask = clear_color ? SCE_GXM_COLOR_MASK_ALL : SCE_GXM_COLOR_MASK_NONE;
    SceGxmFragmentProgram *fp = GetOrCreateFragmentProgram(FS_CLEAR, VS_CLEAR, 0, 0, mask, g_target_is_r8);
    if (!vp || !fp)
        return;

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

    void *vbuf = nullptr;
    if (sceGxmReserveVertexDefaultUniformBuffer(g_ctx, &vbuf) == 0 && vbuf)
    {
        const SceGxmProgramParameter *pz = sceGxmProgramFindParameterByName(g_vs_progs[VS_CLEAR].program, "uClearZ");
        float z = 1.0f;
        if (pz)
            sceGxmSetUniformDataF(vbuf, pz, 0, 1, &z);
    }
    void *fbuf = nullptr;
    if (sceGxmReserveFragmentDefaultUniformBuffer(g_ctx, &fbuf) == 0 && fbuf)
    {
        const SceGxmProgramParameter *pc = sceGxmProgramFindParameterByName(g_fs_progs[FS_CLEAR].program, "uClearColor");
        float c[4] = {0.0f, 0.0f, 0.0f, (g_target == MIKUPAN_GPU_TARGET_SHADOW) ? 0.0f : 1.0f};
        if (pc)
            sceGxmSetUniformDataF(fbuf, pc, 0, 4, c);
    }
    sceGxmSetVertexStream(g_ctx, 0, g_clear_quad_verts);
    sceGxmDraw(g_ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_clear_quad_idx, 6);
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

static bool BeginActiveScene()
{
    if (g_skip_draw || !g_gxm_inited || !g_ctx)
        return false;
    /* Every draw and clear into an offscreen target comes through here. */
    if (g_target != MIKUPAN_GPU_TARGET_WINDOW)
        MarkTextureWritten(g_target_color_id);
    if (g_in_scene)
    {
        if (g_pending_clear_color || g_pending_clear_depth)
        {
            DrawClearQuad(g_pending_clear_color, g_pending_clear_depth);
            g_pending_clear_color = false;
            g_pending_clear_depth = false;
        }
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
            return false;
        TextureEntry *ct = &g_textures[g_target_color_id];
        if (!EnsureRenderTargetCreated(ct))
            return false;
        rt = ct->rt;
        cs = &ct->color_surf;
        if (g_target_has_depth && g_target_depth_id > 0 && g_target_depth_id < kMaxTextures &&
            g_textures[g_target_depth_id].used && g_textures[g_target_depth_id].is_depth)
        {
            ds = &g_textures[g_target_depth_id].depth_surf;
            sceGxmDepthStencilSurfaceSetForceLoadMode(
                ds, g_pending_clear_depth ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED
                                          : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
        }
    }

    const uint64_t bt0 = SDL_GetPerformanceCounter();
    int rc = sceGxmBeginScene(g_ctx, 0, rt, nullptr, nullptr, frag_sync, cs, ds);
    PerfAddTicks(g_perf.begin_scene_ticks, bt0, SDL_GetPerformanceCounter());
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: sceGxmBeginScene(target=%d %dx%d) failed: 0x%08x",
                        (int)g_target, g_target_w, g_target_h, (unsigned)rc);
        return false;
    }
    g_in_scene = true;
    ++g_perf.scenes_begun;
    InvalidateDrawCache();

    if (g_pending_clear_color || g_pending_clear_depth)
    {
        DrawClearQuad(g_pending_clear_color, g_pending_clear_depth);
        g_pending_clear_color = false;
        g_pending_clear_depth = false;
    }
    ApplyViewportAndClip();
    return true;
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

static void BindSamplerSlot(int slot, unsigned int tex_id, bool force_nearest)
{
    unsigned int id = tex_id;
    if (id == 0 || id >= kMaxTextures || !g_textures[id].used)
        id = g_white_tex_id;
    if (id == 0 || !g_textures[id].used)
        return;
    TextureEntry &t = g_textures[id];
    const int want_nearest = (force_nearest || g_sampler_nearest_override) ? 1 : 0;
    if (t.last_nearest != want_nearest)
    {
        SceGxmTextureFilter flt = want_nearest ? SCE_GXM_TEXTURE_FILTER_POINT : SCE_GXM_TEXTURE_FILTER_LINEAR;
        sceGxmTextureSetMinFilter(&t.gxm_tex, flt);
        sceGxmTextureSetMagFilter(&t.gxm_tex, flt);
        t.last_nearest = want_nearest;
    }
    if ((unsigned int)slot < kCachedTexUnits)
    {
        const uint32_t bit = 1u << slot;
        if ((g_dc.tex_valid & bit) && memcmp(&g_dc.tex[slot], &t.gxm_tex, sizeof(SceGxmTexture)) == 0)
            return;
        g_dc.tex[slot] = t.gxm_tex;
        g_dc.tex_valid |= bit;
    }
    sceGxmSetFragmentTexture(g_ctx, (unsigned int)slot, &t.gxm_tex);
}

struct PackedSpots
{
    int count = 0;
    float pos[3][4] = {};
    float dir[3][4] = {};
    float diff[3][4] = {};
    float spec[3][4] = {};
    float pow[3][4] = {};
    float intens[3][4] = {};
};

static int PackActiveSpots(PackedSpots *out)
{
    const int n = g_lights.uSpotCount[0] > 3 ? 3 : (g_lights.uSpotCount[0] < 0 ? 0 : g_lights.uSpotCount[0]);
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
            out->pow[c][0] = pwr;
            out->pow[c][1] = 0.0f;
            out->pow[c][2] = 0.0f;
            out->pow[c][3] = 0.0f;
            memcpy(out->intens[c], g_lights.uSpotIntens[i], 16);
        }
        ++c;
    }
    if (out)
        out->count = c;
    return c;
}

/* PackActiveSpots depends on g_lights alone, so its result is kept until
 * g_lights changes instead of being rebuilt for every mesh draw. Only entries
 * 0 .. count-1 are ever read (UploadDrawUniforms uploads count * 4 floats, or
 * entry 0 for the SPOT1 programs, which need count == 1), so the cached
 * struct is never cleared between packs. */
static const PackedSpots g_no_spots;
static PackedSpots g_cached_spots;
static uint32_t g_cached_spots_gen = 0;
static bool g_cached_spots_valid = false;

static const PackedSpots *ActiveSpots(void)
{
    if (g_lights.uSpotCount[0] <= 0)
        return &g_no_spots;
    if (!g_cached_spots_valid || g_cached_spots_gen != g_lights_gen)
    {
        PackActiveSpots(&g_cached_spots);
        g_cached_spots_gen = g_lights_gen;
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

/* True when blending the current mesh draw cannot change the result, so the
 * draw may run with blending off (keeps HSR effective on opaque geometry).
 * That holds with blending disabled, or with standard source-alpha blending
 * when every output alpha is ~1: material alpha >= 0.98, no GS FIX alpha, and
 * a texture with no semi-transparent texels. Opaque shaders do not discard,
 * so they also need a texture without cutout texels; cutout shaders discard
 * those texels themselves (cutout_discards). */
static bool MeshBlendIsNoop(bool cutout_discards)
{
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

static bool IsMeshFragmentProgram(GxmFsId fs)
{
    switch (fs)
    {
        case FS_MESH_OPAQUE:
        case FS_MESH_OPAQUE_FAST:
        case FS_MESH_OPAQUE_SPOT1:
        case FS_MESH_OPAQUE_SPOT:
        case FS_MESH_CUTOUT:
        case FS_MESH_CUTOUT_FAST:
        case FS_MESH_CUTOUT_SPOT1:
        case FS_MESH_CUTOUT_SPOT:
        case FS_MESH_MIRROR:
        case FS_MESH_SHADOW_CASTER:
            return true;
        default:
            return false;
    }
}

static void SelectPrograms(GxmVsId *out_vs, GxmFsId *out_fs, const PackedSpots **out_spots)
{
    *out_spots = &g_no_spots;
    const int sh = (g_shader_override >= 0 && g_shader_override < MAX_SHADER_PROGRAMS)
                       ? g_shader_override
                       : g_current_shader;
    switch (sh)
    {
        case MESH_0x2_SHADER:
        case MESH_0x2_SKINNED_SHADER:
            *out_vs = VS_MESH_0x2;
            break;
        case MESH_0xA_SHADER:
        case MESH_0xA_SKINNED_SHADER:
            *out_vs = VS_MESH_0xA;
            break;
        case MESH_0x12_SHADER:
            *out_vs = VS_MESH_0x12;
            break;
        case SPRITE_SHADER:
        case SPRITE_ALPHA_AS_RGB_SHADER:
        case POSTPROCESS_SHADER:
        case HEAT_HAZE_SHADER:
        case FINDER_VIEWPORT_BLUR_SHADER:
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
                const bool needs_cutout = tex_cutout && (g_state.depth_write || !g_state.blend_enabled);
                /* Black-and-white Prologue meshes no longer reject the fast/spot1
                 * shaders: those carry the B&W desaturation via the packed uBwAlpha
                 * uniform (uFlags2[0] / uFlags3[0] / uMaterialAlpha[0]), matching
                 * the math in mesh_opaque_f / mesh_cutout_f. */
                const bool no_special = (g_uniforms.uFlags0[1] == 0) &&
                                        (g_uniforms.uFlags0[2] == 0) &&
                                        (g_uniforms.uFlags1[0] == 0) &&
                                        (g_uniforms.uFlags1[1] == 0) &&
                                        (g_state.fixed_alpha < 0.0f);
                if (needs_cutout)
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
            }
            break;
        case HEAT_HAZE_SHADER:
            *out_fs = FS_HEAT_HAZE;
            break;
        case FINDER_VIEWPORT_BLUR_SHADER:
            *out_fs = FS_FINDER_BLUR;
            break;
        case SPRITE_SHADER:
            if (!g_state.depth_write && g_state.blend_enabled &&
                g_state.fixed_alpha < 0.0f &&
                g_uniforms.uPadFlags[2] == 0 &&
                g_uniforms.uParams1[1] <= 0.001f)
                *out_fs = FS_SPRITE_FAST;
            else
                *out_fs = FS_SPRITE;
            break;
        case SPRITE_ALPHA_AS_RGB_SHADER:
            *out_fs = FS_SPRITE_ALPHA;
            break;
        case UNTEXTURED_COLOURED_SPRITE_SHADER:
        case BOUNDING_BOX_SHADER:
        case CAMERA_DEBUG_SHADER:
            *out_fs = FS_UNTEX;
            break;
        case POSTPROCESS_SHADER:
            if (g_uniforms.uPadFlags[0] == 0 &&
                g_uniforms.uFlags2[0] == 0 &&
                g_uniforms.uFlags2[1] == 0 &&
                g_uniforms.uScreenNegative[3] <= 0.001f &&
                fabsf(g_uniforms.uParams0[2] - 1.0f) <= 0.005f &&
                fabsf(g_uniforms.uParams0[3] - 1.0f) <= 0.005f &&
                fabsf(g_uniforms.uParams1[2] - 1.0f) <= 0.005f)
                *out_fs = FS_POSTPROCESS_FAST;
            else
                *out_fs = FS_POSTPROCESS;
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

static void UploadDrawUniforms(GxmVsId vs, GxmFsId fs, const PackedSpots &spots)
{
    const bool shadow_recv = (g_uniforms.uFlags1[1] == 1);
    UniformImage *vu = nullptr;
    if (vs != VS_SPRITE && vs != VS_UNTEX)
    {
        vu = &g_vs_uni[vs];
        if (!vu->inited)
            InitUniformImage(*vu, g_vs_progs[vs].program);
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
        const bool lights_same = vimg.gens_valid && vimg.lights_gen == g_lights_gen;
        if (vs == VS_MESH_0x2 || vs == VS_MESH_0xA || vs == VS_MESH_0x12)
        {
            if (mats_same)
            {
                /* Nothing to put: see mats_same. */
            }
            else if (vs == VS_MESH_0xA)
            {
                UniPut(vimg, vp.uMvp, 16, g_uniforms.viewProj);
                UniPut(vimg, vp.uView, 16, g_uniforms.view);
                if (shadow_recv)
                    UniPut(vimg, vp.uShadowMatrix, 16, g_uniforms.uShadowMatrix);
            }
            else
            {
                UniPut(vimg, vp.uMvp, 16, g_uniforms.mvp);
                UniPut(vimg, vp.uModelView, 16, g_uniforms.modelView);
                UniPut(vimg, vp.uNormalMat, 12, g_uniforms.normalMatrix);
                if (shadow_recv)
                {
                    float sh_mvp[16];
                    Mat4MulColMajor(g_uniforms.uShadowMatrix, g_uniforms.model, sh_mvp);
                    UniPut(vimg, vp.uShadowMatrix, 16, sh_mvp);
                }
            }

            UniPut(vimg, vp.uFog, 4, g_uniforms.uFog);
            const int n_par = g_lights.uParCount[0] > 3 ? 3 : (g_lights.uParCount[0] < 0 ? 0 : g_lights.uParCount[0]);
            const int n_pt = g_lights.uPointCount[0] > 3 ? 3 : (g_lights.uPointCount[0] < 0 ? 0 : g_lights.uPointCount[0]);
            float counts[4] = {(float)n_par, (float)n_pt, shadow_recv ? 1.0f : 0.0f, 0.0f};
            UniPut(vimg, vp.uLightCounts, 4, counts);
            if (!lights_same)
                UniPut(vimg, vp.uAmbient, 4, g_lights.uAmbient);
            if (n_par > 0 && !lights_same)
            {
                const unsigned int nc = (unsigned int)(n_par * 4);
                UniPut(vimg, vp.uParDir, nc, &g_lights.uParDir[0][0]);
                UniPut(vimg, vp.uParDiffuse, nc, &g_lights.uParDiffuse[0][0]);
                UniPut(vimg, vp.uParSpecular, nc, &g_lights.uParSpecular[0][0]);
                UniPut(vimg, vp.uParHalfway, nc, &g_lights.uParHalfway[0][0]);
            }
            if (n_pt > 0 && !lights_same)
            {
                const unsigned int nc = (unsigned int)(n_pt * 4);
                UniPut(vimg, vp.uPointPos, nc, &g_lights.uPointPos[0][0]);
                UniPut(vimg, vp.uPointDiffuse, nc, &g_lights.uPointDiffuse[0][0]);
                UniPut(vimg, vp.uPointSpecular, nc, &g_lights.uPointSpecular[0][0]);
                UniPut(vimg, vp.uPointPower, nc, &g_lights.uPointPower[0][0]);
            }
        }
        else if (vs == VS_BBOX)
        {
            if (!mats_same)
            {
                UniPut(vimg, vp.uModel, 16, g_uniforms.model);
                UniPut(vimg, vp.uView, 16, g_uniforms.view);
                UniPut(vimg, vp.uProjection, 16, g_uniforms.projection);
            }
            UniPut(vimg, vp.uColor, 4, g_uniforms.uColor);
        }
        else if (vs == VS_SHADOW_SIL)
        {
            if (!mats_same)
                UniPut(vimg, vp.uMvp, 16, g_uniforms.mvp);
        }
        else if (vs == VS_SHADOW_RECV)
        {
            if (!mats_same)
            {
                UniPut(vimg, vp.uModel, 16, g_uniforms.model);
                UniPut(vimg, vp.uMvp, 16, g_uniforms.mvp);
                UniPut(vimg, vp.uShadowMatrix, 16, g_uniforms.uShadowMatrix);
            }
        }
        if (!lights_same || !mats_same)
        {
            vimg.gens_valid = true;
            vimg.lights_gen = g_lights_gen;
            vimg.matrices_gen = g_matrices_gen;
            vimg.matrices_shadow_recv = shadow_recv;
        }
        UniCommit(vimg, false);
    }

    UniformImage *fu = nullptr;
    if (fs != FS_SHADOW_SIL && fs != FS_SPRITE_ALPHA && fs != FS_SPRITE_FAST && fs != FS_POSTPROCESS_FAST)
    {
        fu = &g_fs_uni[fs];
        if (!fu->inited)
            InitUniformImage(*fu, g_fs_progs[fs].program);
        if (fu->size == 0)
            fu = nullptr;
    }
    if (fu)
    {
        UniformImage &fimg = *fu;
        const FsParams &fp = g_fs_params[fs];
        float fa[4] = {g_state.fixed_alpha, 0.0f, 0.0f, 0.0f};
        /* The packed spot data is a pure function of the spots pointer and,
         * for the cached pack, its generation: while both match the last
         * full put, every spot UniPut would compare equal. */
        const uint32_t spots_gen = (&spots == &g_cached_spots) ? g_cached_spots_gen : 0U;
        const bool spots_same = fimg.gens_valid && fimg.spots == &spots && fimg.spots_gen == spots_gen;

        if (fs == FS_MESH_OPAQUE_FAST || fs == FS_MESH_CUTOUT_FAST)
        {
            /* Packed B&W + material alpha for the fast path: .x=uFlags2[0],
             * .y=uFlags3[0], .z=uMaterialAlpha[0], .w=0. */
            float bwa[4] = {(float)g_uniforms.uFlags2[0], (float)g_uniforms.uFlags3[0],
                            g_lights.uMaterialAlpha[0], 0.0f};
            UniPut(fimg, fp.uFog, 4, g_uniforms.uFog);
            UniPut(fimg, fp.uFogColor, 4, g_uniforms.uFogColor);
            UniPut(fimg, fp.uBwAlpha, 4, bwa);
        }
        else if (fs == FS_MESH_OPAQUE_SPOT1 || fs == FS_MESH_CUTOUT_SPOT1)
        {
            float bwa[4] = {(float)g_uniforms.uFlags2[0], (float)g_uniforms.uFlags3[0],
                            g_lights.uMaterialAlpha[0], 0.0f};
            UniPut(fimg, fp.uFog, 4, g_uniforms.uFog);
            UniPut(fimg, fp.uFogColor, 4, g_uniforms.uFogColor);
            UniPut(fimg, fp.uBwAlpha, 4, bwa);
            if (!spots_same)
            {
                UniPut(fimg, fp.uSpot0Pos, 4, spots.pos[0]);
                UniPut(fimg, fp.uSpot0Dir, 4, spots.dir[0]);
                UniPut(fimg, fp.uSpot0Diff, 4, spots.diff[0]);
                UniPut(fimg, fp.uSpot0Spec, 4, spots.spec[0]);
                UniPut(fimg, fp.uSpot0Pow, 4, spots.pow[0]);
                UniPut(fimg, fp.uSpot0Int, 4, spots.intens[0]);
            }
        }
        else if (fs == FS_MESH_OPAQUE_SPOT || fs == FS_MESH_CUTOUT_SPOT)
        {
            float f2[4] = {(float)g_uniforms.uFlags2[0], (float)g_uniforms.uFlags2[1], (float)g_uniforms.uFlags2[2], (float)g_uniforms.uFlags2[3]};
            float f3[4] = {(float)g_uniforms.uFlags3[0], (float)g_uniforms.uFlags3[1], (float)g_uniforms.uFlags3[2], (float)g_uniforms.uFlags3[3]};
            UniPut(fimg, fp.uFog, 4, g_uniforms.uFog);
            UniPut(fimg, fp.uFogColor, 4, g_uniforms.uFogColor);
            UniPut(fimg, fp.uFlags2, 4, f2);
            UniPut(fimg, fp.uFlags3, 4, f3);
            UniPut(fimg, fp.uMaterialAlpha, 4, g_lights.uMaterialAlpha);
            float scnt[4] = {(float)spots.count, 0.0f, 0.0f, 0.0f};
            UniPut(fimg, fp.uSpotCount, 4, scnt);
            if (spots.count > 0 && !spots_same)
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
        else if (fs == FS_MESH_OPAQUE || fs == FS_MESH_CUTOUT)
        {
            float f0[4] = {(float)g_uniforms.uFlags0[0], (float)g_uniforms.uFlags0[1], (float)g_uniforms.uFlags0[2], (float)g_uniforms.uFlags0[3]};
            float f1[4] = {(float)g_uniforms.uFlags1[0], (float)g_uniforms.uFlags1[1], (float)g_uniforms.uFlags1[2], (float)g_uniforms.uFlags1[3]};
            float f2[4] = {(float)g_uniforms.uFlags2[0], (float)g_uniforms.uFlags2[1], (float)g_uniforms.uFlags2[2], (float)g_uniforms.uFlags2[3]};
            float f3[4] = {(float)g_uniforms.uFlags3[0], (float)g_uniforms.uFlags3[1], (float)g_uniforms.uFlags3[2], (float)g_uniforms.uFlags3[3]};
            UniPut(fimg, fp.uFog, 4, g_uniforms.uFog);
            UniPut(fimg, fp.uFogColor, 4, g_uniforms.uFogColor);
            UniPut(fimg, fp.uParams0, 4, g_uniforms.uParams0);
            UniPut(fimg, fp.uMaterialAlpha, 4, g_lights.uMaterialAlpha);
            UniPut(fimg, fp.uFlags0, 4, f0);
            UniPut(fimg, fp.uFlags1, 4, f1);
            UniPut(fimg, fp.uFlags2, 4, f2);
            UniPut(fimg, fp.uFlags3, 4, f3);
            UniPut(fimg, fp.uFixedAlpha, 4, fa);

            float scnt[4] = {(float)spots.count, 0.0f, 0.0f, 0.0f};
            UniPut(fimg, fp.uSpotCount, 4, scnt);
            if (spots.count > 0 && !spots_same)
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
        else if (fs == FS_HEAT_HAZE)
        {
            const float phys_rs[4] = {(float)g_target_w, (float)g_target_h, 0.0f, 0.0f};
            float f2[4] = {(float)g_uniforms.uFlags2[0], (float)g_uniforms.uFlags2[1], (float)g_uniforms.uFlags2[2], (float)g_uniforms.uFlags2[3]};
            UniPut(fimg, fp.uRenderSize, 4, phys_rs);
            UniPut(fimg, fp.uFramebufferUvOffset, 4, g_uniforms.uFramebufferUvOffset);
            UniPut(fimg, fp.uFramebufferUvScale, 4, g_uniforms.uFramebufferUvScale);
            UniPut(fimg, fp.uFramebufferContentUvMax, 4, g_uniforms.uFramebufferContentUvMax);
            UniPut(fimg, fp.uFlags2, 4, f2);
        }
        else if (fs == FS_FINDER_BLUR)
        {
            const float phys_rs[4] = {(float)g_target_w, (float)g_target_h, 0.0f, 0.0f};
            UniPut(fimg, fp.uRenderSize, 4, phys_rs);
        }
        else if (fs == FS_SPRITE)
        {
            float pf[4] = {(float)g_uniforms.uPadFlags[0], (float)g_uniforms.uPadFlags[1], (float)g_uniforms.uPadFlags[2], (float)g_uniforms.uPadFlags[3]};
            UniPut(fimg, fp.uTextureSize, 4, g_uniforms.uTextureSize);
            UniPut(fimg, fp.uParams1, 4, g_uniforms.uParams1);
            UniPut(fimg, fp.uPadFlags, 4, pf);
            UniPut(fimg, fp.uFixedAlpha, 4, fa);
        }
        else if (fs == FS_UNTEX)
        {
            UniPut(fimg, fp.uFixedAlpha, 4, fa);
        }
        else if (fs == FS_SHADOW_RECV)
        {
            UniPut(fimg, fp.uParams0, 4, g_uniforms.uParams0);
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
        if (!spots_same)
        {
            fimg.gens_valid = true;
            fimg.spots = &spots;
            fimg.spots_gen = spots_gen;
        }
        UniCommit(fimg, true);
    }
}

static bool PrepareDrawCommon(GxmVsId *out_vs, GxmFsId *out_fs, VaoEntry **out_vao)
{
    if (!g_gxm_inited || !g_shaders_loaded || g_bound_vao == 0 || g_bound_vao >= kMaxVaos || !g_vaos[g_bound_vao].used)
        return false;
#ifdef MIKUPAN_VITA_PERF_PROFILE
    bool scene_ok;
    if (!g_in_scene || g_pending_clear_color || g_pending_clear_depth)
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
    SelectPrograms(&vs, &fs, &spots);

    /* The desktop mesh shader discards every fragment with
     * tex.a * materialAlpha <= 1/255 before any GS FIX alpha applies, so a
     * fully faded model draws no colour and writes no depth. The material
     * alpha is uniform for the draw: skip it outright. */
    if (IsMeshFragmentProgram(fs) && g_lights.uMaterialAlpha[0] <= (1.0f / 255.0f))
        return false;

    if (fs == FS_MESH_OPAQUE_FAST || fs == FS_MESH_OPAQUE_SPOT1 || fs == FS_MESH_OPAQUE_SPOT) ++g_perf.opaque_fast_draws;
    else if (fs == FS_MESH_OPAQUE) ++g_perf.opaque_draws;
    else if (fs == FS_MESH_CUTOUT_FAST || fs == FS_MESH_CUTOUT_SPOT1 || fs == FS_MESH_CUTOUT_SPOT || fs == FS_MESH_CUTOUT) ++g_perf.cutout_draws;
    else if (fs == FS_SPRITE_FAST || fs == FS_SPRITE || fs == FS_SPRITE_ALPHA || fs == FS_UNTEX || fs == FS_HEAT_HAZE || fs == FS_FINDER_BLUR) ++g_perf.sprite_draws;
    else ++g_perf.other_draws;
    if (spots->count > 0) ++g_perf.spot_draws;
    if (MikuPan_IsMirrorReflectionPass()) ++g_perf.mirror_draws;

    SceGxmVertexProgram *vp = GetOrCreateVertexProgram(vs, vao->pipeline_type);
    int eff_blend = g_state.blend_enabled;
    if (fs == FS_POSTPROCESS_FAST || fs == FS_POSTPROCESS)
    {
        /* The postprocess quad covers the whole output. Desktop blends it,
         * but its scene alpha stays 1 (alpha blend ONE, 1-SRC_ALPHA on a
         * target cleared to 1). Here unblended opaque meshes can leave scene
         * alpha < 1, so draw both variants unblended or non-default
         * brightness/gamma/feedback would darken those pixels. */
        eff_blend = 0;
    }
    else if (fs == FS_MESH_OPAQUE_FAST || fs == FS_MESH_OPAQUE_SPOT1 || fs == FS_MESH_OPAQUE_SPOT || fs == FS_MESH_OPAQUE)
    {
        if (MeshBlendIsNoop(false))
            eff_blend = 0;
    }
    else if (fs == FS_MESH_CUTOUT_FAST || fs == FS_MESH_CUTOUT_SPOT1 || fs == FS_MESH_CUTOUT_SPOT || fs == FS_MESH_CUTOUT)
    {
        if (MeshBlendIsNoop(true))
            eff_blend = 0;
    }
    SceGxmFragmentProgram *fp = GetOrCreateFragmentProgram(
        fs, vs, eff_blend, g_state.blend_mode_low, g_state.color_mask, g_target_is_r8);
    if (!vp || !fp)
        return false;

    for (unsigned int s = 0; s < vao->num_buffers && s < 4; ++s)
    {
        unsigned int bid = vao->buffers[s];
        void *stream_ptr = nullptr;
        if (bid > 0 && bid < kMaxBuffers && g_buffers[bid].used)
            stream_ptr = g_buffers[bid].data;
        if (!stream_ptr)
        {
            if (s == 0 || !g_zero_stream)
                return false;
            stream_ptr = g_zero_stream;
        }
        if (g_dc.streams[s] != stream_ptr)
        {
            sceGxmSetVertexStream(g_ctx, s, stream_ptr);
            g_dc.streams[s] = stream_ptr;
        }
    }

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
    if (fparams.tex0_unit >= 0)
        BindSamplerSlot(fparams.tex0_unit, g_bound_tex[0], false);
    if (fparams.tex1_unit >= 0)
        BindSamplerSlot(fparams.tex1_unit, g_bound_tex[1], false);

    UploadDrawUniforms(vs, fs, *spots);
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
static constexpr unsigned int kQuadBytes = 4U * 8U;            /* 4 verts, float2 clip xy */
static constexpr int kDebugProbes = 2;                         /* probes echoed in first_batch */
/* Control draws issued once, on the first batch that carries a probe of the
 * autotest dq_selftest (key kind kSelftestKind, above the engine's gameplay
 * kinds 0..4), at the pixel of that probe: one DEPTH_FUNC_ALWAYS draw (proves
 * the visibility buffer, shader, viewport and quad produce counts at all) and
 * a depth ladder that brackets the depth value actually stored at that pixel.
 * Tying them to the self-test keeps a gameplay batch drawn during a screen
 * fade from taking the one-shot diagnostic. They use the last kDiagSlots
 * indices of the bank; keys use the first kKeySlots. */
static constexpr int kSelftestKind = 5;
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

static inline bool HasWork()
{
    return g_dq && g_dq->request_count > 0 && g_dq->cur_bank >= 0 &&
           g_dq->banks[g_dq->cur_bank].count < kKeySlots;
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
    sceGxmDraw(g_ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_clear_quad_idx, 6);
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
    MikuPan_DiagLog("GXM: init vcount=%d", sceDisplayGetVcount());
    g_uniforms.uParams0[2] = 1.0f; /* uBrightness */
    g_uniforms.uParams0[3] = 1.0f; /* uGamma */
    g_uniforms.uParams1[2] = 1.0f; /* uContrast */
    /* Use CPU skinning (sgsu.cpp) on Vita until dedicated GPU skinning shaders exist.
     * Disable heavyweight multi-pass projector shadow maps by default on Vita to avoid
     * 10+ mid-frame tile-buffer flushes/reloads per frame on SGX543. */
    MikuPan_SetGpuSkinningEnabled(0);
    MikuPan_SetGpuWeightedSkinningEnabled(0);
    MikuPan_SetShadowEnabled(0);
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
    g_vdm_uid = AllocMappedBlock("ffv_vdm", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                 256 * 1024, SCE_GXM_MEMORY_ATTRIB_READ, &g_vdm_ptr);
    g_vertex_ring_uid = AllocMappedBlock("ffv_vring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                         4 * 1024 * 1024, SCE_GXM_MEMORY_ATTRIB_READ, &g_vertex_ring_ptr);
    g_frag_ring_uid = AllocMappedBlock("ffv_fring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                       1 * 1024 * 1024, SCE_GXM_MEMORY_ATTRIB_READ, &g_frag_ring_ptr);
    unsigned int fusse_off = 0;
    g_frag_usse_uid = AllocFragmentUsseBlock("ffv_fusse", 1 * 1024 * 1024, &g_frag_usse_ptr, &fusse_off);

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
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: sceGxmCreateContext failed: 0x%08x", (unsigned)rc);
        return 0;
    }

    /* Shader patcher */
    unsigned int p_vusse_off = 0, p_fusse_off = 0;
    g_patcher_buf_uid = AllocMappedBlock("ffv_pbuf", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                         2 * 1024 * 1024,
                                         (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE),
                                         &g_patcher_buf_ptr);
    g_patcher_vusse_uid = AllocVertexUsseBlock("ffv_pvusse", 256 * 1024, &g_patcher_vusse_ptr, &p_vusse_off);
    g_patcher_fusse_uid = AllocFragmentUsseBlock("ffv_pfusse", 256 * 1024, &g_patcher_fusse_ptr, &p_fusse_off);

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
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: sceGxmShaderPatcherCreate failed: 0x%08x", (unsigned)rc);
        return 0;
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
    if (rc != 0)
    {
        MikuPan_DiagLog("GXM: CreateRenderTarget(window) failed: 0x%08x", (unsigned)rc);
        return 0;
    }

    const size_t disp_bytes = (size_t)kDispStride * kDispH * 4U;
    for (int i = 0; i < kDispBuffers; ++i)
    {
        g_disp_uids[i] = AllocMappedBlock("ffv_disp", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                                          disp_bytes,
                                          (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE),
                                          &g_disp_ptrs[i]);
        memset(g_disp_ptrs[i], 0, disp_bytes);
        sceGxmColorSurfaceInit(&g_disp_surfaces[i],
                               SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                               SCE_GXM_COLOR_SURFACE_LINEAR,
                               SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
                               kDispW, kDispH, kDispStride, g_disp_ptrs[i]);
        sceGxmSyncObjectCreate(&g_disp_syncs[i]);
    }

    /* Dynamic scratch ring (12 MiB uncached write-combining LPDDR so ARM writes are
     * immediately coherent with SGX543 without stale L1/L2 cache lines!) + persistent pools. */
    void *ring_ptr = nullptr;
    g_ring_uid = AllocMappedBlock("ffv_ring", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                  kRingSlots * kRingSliceBytes,
                                  SCE_GXM_MEMORY_ATTRIB_READ, &ring_ptr);
    g_ring_base = (uint8_t *)ring_ptr;

    if (!g_cdram_heap.Init("ffv_cdram_pool", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                           60U * 1024U * 1024U,
                           (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE)))
    {
        MikuPan_DiagLog("GXM: 60 MiB CDRAM pool failed, retrying 40 MiB");
        g_cdram_heap.Init("ffv_cdram_pool", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                          40U * 1024U * 1024U,
                          (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE));
    }
    g_lpddr_heap.Init("ffv_lpddr_pool", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                      28U * 1024U * 1024U,
                      (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE));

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
    for (uint32_t i = 0; i < 65536U; ++i)
        g_seq_indices[i] = (uint16_t)i;
    g_zero_stream = g_lpddr_heap.Alloc(512U * 1024U, 64U);
    if (g_zero_stream)
        memset(g_zero_stream, 0, 512U * 1024U);

    g_clear_quad_verts = (float *)g_lpddr_heap.Alloc(4 * 2 * sizeof(float), 16U);
    static const float kQuad[8] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f};
    memcpy(g_clear_quad_verts, kQuad, sizeof(kQuad));
    g_clear_quad_idx = (uint16_t *)g_lpddr_heap.Alloc(6 * sizeof(uint16_t), 16U);
    static const uint16_t kQIdx[6] = {0, 1, 2, 0, 2, 3};
    memcpy(g_clear_quad_idx, kQIdx, sizeof(kQIdx));

    dq::Init();

    g_gxm_inited = true;

    /* 1x1 white fallback texture */
    static const uint32_t kWhitePx = 0xFFFFFFFFu;
    g_white_tex_id = MikuPan_GPUCreateTextureRGBA8(1, 1, &kWhitePx, 4, 0, 0);

    MikuPan_DiagLogMemoryAndClocks("gxm_after_init");
    MikuPan_GxmLogHeaps("gxm_after_init");
    return 1;
}

void MikuPan_GPUShutdown(void)
{
    if (!g_gxm_inited)
        return;
    MikuPan_GPUFlushRenderPass();
    sceGxmFinish(g_ctx);
    sceGxmDisplayQueueFinish();
    StopTraceGpu();

    for (int i = 0; i < kRingSlots; ++i)
        FlushDeferredFrees((uint32_t)i);

    for (unsigned int i = 1; i < kMaxTextures; ++i)
    {
        if (g_textures[i].used && g_textures[i].rt)
        {
            sceGxmDestroyRenderTarget(g_textures[i].rt);
            g_textures[i].rt = nullptr;
        }
        g_textures[i].used = false;
    }

    for (auto &e : g_fp_cache)
        if (e.fp)
            sceGxmShaderPatcherReleaseFragmentProgram(g_patcher, e.fp);
    g_fp_cache.clear();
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
    for (int i = 0; i < FS_COUNT; ++i)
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

    dq::Shutdown();
    g_cdram_heap.Shutdown();
    g_lpddr_heap.Shutdown();

    if (g_ring_base) { sceGxmUnmapMemory(g_ring_base); g_ring_base = nullptr; }
    if (g_ring_uid >= 0) { sceKernelFreeMemBlock(g_ring_uid); g_ring_uid = -1; }
    if (g_uni_ring_base) { sceGxmUnmapMemory(g_uni_ring_base); g_uni_ring_base = nullptr; }
    if (g_uni_ring_uid >= 0) { sceKernelFreeMemBlock(g_uni_ring_uid); g_uni_ring_uid = -1; }

    for (int i = 0; i < kDispBuffers; ++i)
    {
        if (g_disp_syncs[i]) { sceGxmSyncObjectDestroy(g_disp_syncs[i]); g_disp_syncs[i] = nullptr; }
        if (g_disp_ptrs[i]) { sceGxmUnmapMemory(g_disp_ptrs[i]); g_disp_ptrs[i] = nullptr; }
        if (g_disp_uids[i] >= 0) { sceKernelFreeMemBlock(g_disp_uids[i]); g_disp_uids[i] = -1; }
    }
    if (g_window_rt) { sceGxmDestroyRenderTarget(g_window_rt); g_window_rt = nullptr; }
    if (g_patcher) { sceGxmShaderPatcherDestroy(g_patcher); g_patcher = nullptr; }
    if (g_patcher_fusse_ptr) { sceGxmUnmapFragmentUsseMemory(g_patcher_fusse_ptr); g_patcher_fusse_ptr = nullptr; }
    if (g_patcher_vusse_ptr) { sceGxmUnmapVertexUsseMemory(g_patcher_vusse_ptr); g_patcher_vusse_ptr = nullptr; }
    if (g_patcher_buf_ptr) { sceGxmUnmapMemory(g_patcher_buf_ptr); g_patcher_buf_ptr = nullptr; }
    if (g_patcher_fusse_uid >= 0) { sceKernelFreeMemBlock(g_patcher_fusse_uid); g_patcher_fusse_uid = -1; }
    if (g_patcher_vusse_uid >= 0) { sceKernelFreeMemBlock(g_patcher_vusse_uid); g_patcher_vusse_uid = -1; }
    if (g_patcher_buf_uid >= 0) { sceKernelFreeMemBlock(g_patcher_buf_uid); g_patcher_buf_uid = -1; }

    if (g_ctx) { sceGxmDestroyContext(g_ctx); g_ctx = nullptr; }
    free(g_ctx_host_mem); g_ctx_host_mem = nullptr;
    if (g_frag_usse_ptr) { sceGxmUnmapFragmentUsseMemory(g_frag_usse_ptr); g_frag_usse_ptr = nullptr; }
    if (g_frag_ring_ptr) { sceGxmUnmapMemory(g_frag_ring_ptr); g_frag_ring_ptr = nullptr; }
    if (g_vertex_ring_ptr) { sceGxmUnmapMemory(g_vertex_ring_ptr); g_vertex_ring_ptr = nullptr; }
    if (g_vdm_ptr) { sceGxmUnmapMemory(g_vdm_ptr); g_vdm_ptr = nullptr; }
    if (g_frag_usse_uid >= 0) { sceKernelFreeMemBlock(g_frag_usse_uid); g_frag_usse_uid = -1; }
    if (g_frag_ring_uid >= 0) { sceKernelFreeMemBlock(g_frag_ring_uid); g_frag_ring_uid = -1; }
    if (g_vertex_ring_uid >= 0) { sceKernelFreeMemBlock(g_vertex_ring_uid); g_vertex_ring_uid = -1; }
    if (g_vdm_uid >= 0) { sceKernelFreeMemBlock(g_vdm_uid); g_vdm_uid = -1; }

    sceGxmTerminate();
    g_gxm_inited = false;
}

/* sceGxmFinish on a runtime path: counted and timed for the perf line. */
static void TimedGxmFinish(void)
{
    const uint64_t t0 = SDL_GetPerformanceCounter();
    sceGxmFinish(g_ctx);
    ++g_perf.gpu_finishes;
    PerfAddTicks(g_perf.gpu_finish_ticks, t0, SDL_GetPerformanceCounter());
}

void MikuPan_GPUWaitIdle(void)
{
    MikuPan_GPUFlushRenderPass();
    if (g_ctx)
        TimedGxmFinish();
}

void MikuPan_GPUSetVsync(int vsync) { g_vsync = vsync ? 1 : 0; }
void MikuPan_GPUSetSwapchainOptions(int vsync, int hdr_enabled) { (void)hdr_enabled; g_vsync = vsync ? 1 : 0; }
int MikuPan_GPUIsHdrSwapchainEnabled(void) { return 0; }
int MikuPan_GPUIsHdrDisplayEnabled(void) { return 0; }
int MikuPan_GPUSupportsHdrOutput(void) { return 0; }
float MikuPan_GPUGetHdrSdrWhiteLevel(void) { return 1.0f; }
float MikuPan_GPUGetHdrHeadroom(void) { return 1.0f; }
const char *MikuPan_GPUGetDriverName(void) { return "sceGxm"; }

void MikuPan_GPUBeginFrame(void)
{
    ++g_stats.frames;
    g_frame_draw_start = g_stats.draw_arrays_calls + g_stats.draw_elements_calls;
    g_frame_begin_ticks = SDL_GetPerformanceCounter();
    g_ring_offset = 0;
    g_window_sync_used_this_frame = false;
    FlushDeferredFrees(g_frame_index % kRingSlots);
    SweepRetiredBlocks();
    dq::BeginFrame();
}

void MikuPan_GPUSetSkipDraw(int skip)
{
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
    g_stats.game_ticks += ticks;
    g_stats.skipped_ticks += ticks == 2;
    g_stats.tick1_counter += tick1;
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
static void FlushRenderPassWithTrace(TraceScene *trace);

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
}

void MikuPan_GPUEndFrame(void)
{
    MikuPan_TraceFrame *trace = MikuPan_TraceCurrent();
    TraceScene scene;
    if (g_gxm_inited && g_ctx)
    {
        SubmitLateDepthQueries(trace ? &scene : nullptr);
        /* Callers re-queue every frame with fresh positions, as on desktop. */
        if (dq::g_dq)
            dq::g_dq->request_count = 0;
        /* Ensure the window buffer is touched at least once so sync object signals. */
        if (!g_window_sync_used_this_frame)
        {
            MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_WINDOW, 0);
            BeginActiveScene();
        }
        FlushRenderPassWithTrace(trace ? &scene : nullptr);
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
                             g_vsync || g_present_interval == 2, g_present_interval,
                             trace ? trace->tag : 0, g_backoff_epoch};
        if (trace)
        {
            trace->interval = dd.interval;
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
            trace->scene_submit = scene.submit;
            if (ObserveTraceScene(scene, trace->tag))
                trace->flags |= MIKUPAN_TRACE_GPU_NOTIFICATION;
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
        PerfAddTicks(g_perf.swap_wait_ticks, st0, gate_end);
        g_last_frame_draws = g_stats.draw_arrays_calls + g_stats.draw_elements_calls - g_frame_draw_start;
        if (g_uni_ring_frame == g_frame_index && g_uni_ring_offset > g_perf.uni_hwm)
            g_perf.uni_hwm = g_uni_ring_offset;
        ++g_frame_index;
    }
}

static void FlushRenderPassWithTrace(TraceScene *trace)
{
    if (g_skip_draw)
        return;
    if (g_in_scene && g_ctx)
    {
        const uint64_t et0 = SDL_GetPerformanceCounter();
        /* A depth-query batch drawn in this scene completes with it. */
        SceGxmNotification marker;
        const SceGxmNotification *notif = dq::g_armed ? &dq::g_arm_notif : nullptr;
        if (trace && !notif && g_trace_notif_addr)
        {
            marker = {g_trace_notif_addr, ++g_trace_notif_serial};
            notif = &marker;
        }
        const int rc = sceGxmEndScene(g_ctx, nullptr, notif);
        if (trace)
        {
            trace->submit = et0;
            trace->notif = rc == 0 && notif ? *notif : SceGxmNotification{};
        }
        dq::g_armed = false;
        InvalidateDrawCache();
        PerfAddTicks(g_perf.end_scene_ticks, et0, SDL_GetPerformanceCounter());
        g_in_scene = false;
    }
}

void MikuPan_GPUFlushRenderPass(void)
{
    FlushRenderPassWithTrace(nullptr);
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
        BeginActiveScene();
    }
}

void MikuPan_GPUResolveSceneForSampling(void)
{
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
    dq::SnapshotSceneViewport();
    if (dq::HasWork() && g_target == MIKUPAN_GPU_TARGET_SCENE && g_target_has_depth &&
        BeginActiveScene())
    {
        dq::Submit();
    }
    MikuPan_GPUFlushRenderPass();
}

void MikuPan_GPUCreateInternalBuffer(int width, int height, int msaa)
{
    (void)msaa;
    if (width <= 0) width = 640;
    if (height <= 0) height = 448;
    g_logical_scene_w = width;
    g_logical_scene_h = height;
    /* Render internally at 672x384 (exact 21x12 32x32 tiles, ~16:9 square pixels, 1.75x pixel count
     * over 512x288 while keeping SGX543 comfortably at 35-48 FPS including Camera Obscura). */
    int rw = 672;
    int rh = 384;

    if (g_scene_color_id && g_scene_w == rw && g_scene_h == rh)
        return;
    MikuPan_GPUDestroyInternalBuffer();
    g_scene_w = rw;
    g_scene_h = rh;
    g_scene_color_id = MikuPan_GPUCreateRenderTextureRGBA8(rw, rh);
    g_scene_depth_id = MikuPan_GPUCreateDepthTexture(rw, rh);
    MikuPan_DiagLog("GXM: scene target %dx%d (logical %dx%d) color=%u depth=%u",
                    rw, rh, g_logical_scene_w, g_logical_scene_h, g_scene_color_id, g_scene_depth_id);
}

void MikuPan_GPUDestroyInternalBuffer(void)
{
    MikuPan_GPUFlushRenderPass();
    if (g_scene_color_id) { MikuPan_GPUReleaseTexture(g_scene_color_id); g_scene_color_id = 0; }
    if (g_scene_depth_id) { MikuPan_GPUReleaseTexture(g_scene_depth_id); g_scene_depth_id = 0; }
}

unsigned int MikuPan_GPUGetSceneTextureId(void) { return g_scene_color_id; }

/* True while draws land on the internal scene target (mikupan_sprite.cpp uses
 * it to draw same-pixel screen-copy effects without a copy). */
extern "C" int MikuPan_VitaGpuIsSceneTargetActive(void)
{
    return (g_target == MIKUPAN_GPU_TARGET_SCENE && g_scene_color_id != 0) ? 1 : 0;
}

/* Screen-copy reuse support for mikupan_sprite.cpp. */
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
int MikuPan_GPUGetSceneMSAA(void) { return 1; }

unsigned int MikuPan_GPUCreateBuffer(unsigned int size, MikuPan_GPUBufferKind kind)
{
    ++g_stats.buffer_creates;
    unsigned int id = AllocBufferSlot();
    if (!id)
        return 0;
    g_buffers[id].kind = kind;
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
    if (!g_buffers[id].is_streaming && g_buffers[id].data)
        DeferFreeGpuMem(g_buffers[id].data, g_buffers[id].is_cdram);
    DropRetiredBlocks(g_buffers[id], false);
    g_buffers[id] = BufferEntry{};
    if (g_live_buffers > 0)
        --g_live_buffers;
}

unsigned int MikuPan_GPUGetLiveBufferCount(void) { return g_live_buffers; }
unsigned int MikuPan_GPUGetFreeBufferSlotCount(void) { return (kMaxBuffers - 1) - g_live_buffers; }
unsigned int MikuPan_GPUGetMaxBufferCount(void) { return kMaxBuffers - 1; }

void MikuPan_GPUUploadBuffer(unsigned int id, unsigned int size, const void *data)
{
    if (id == 0 || id >= kMaxBuffers || !g_buffers[id].used || !data || size == 0)
        return;
    ++g_stats.buffer_uploads;
    ++g_perf.buffer_uploads;
    g_stats.buffer_upload_bytes += size;
    g_perf.buffer_upload_bytes += size;

    BufferEntry &b = g_buffers[id];
    ++b.upload_count;

    /* ONLY huge shared template streaming buffers (>= 512 KiB, always re-uploaded immediately
     * before drawing via MikuPan_StreamUploadFull) may live in the ephemeral per-frame ring.
     * MeshCache buffers (< 512 KiB) MUST stay in persistent LPDDR because MikuPan_MeshCache_StreamVbo
     * hash-dedupes unchanged frames and skips re-uploading across many frames! */
    if (!b.is_streaming && b.capacity >= 512U * 1024U)
    {
        if (b.data)
        {
            DeferFreeGpuMem(b.data, b.is_cdram);
            b.data = nullptr;
        }
        DropRetiredBlocks(b, false);
        b.block_cap = 0;
        b.is_streaming = true;
    }

    if (b.is_streaming)
    {
        void *dst = AllocRing(size, 16U);
        if (!dst)
        {
            /* Emergency flush if a huge frame fills the 2 MiB slice. */
            ++g_perf.ring_overflows;
            MikuPan_GPUFlushRenderPass();
            TimedGxmFinish();
            g_ring_offset = 0;
            dst = AllocRing(size, 16U);
        }
        if (dst)
        {
            memcpy(dst, data, size);
            b.data = dst;
            b.size = size;
            b.last_ring_frame = g_frame_index;
        }
        return;
    }

    /* Persistent buffer (MeshCache VBO/IBO/stream VBO): the new bytes always go
     * to a block no draw submitted in the last kRingSlots frames can read, so
     * every earlier draw keeps its data (two uploads in one frame included).
     * The previous block is retired, not freed: once the GPU window has
     * passed, this buffer's next upload writes it again in place. */
    /* The current block is retired only once the replacement exists: on
     * allocation failure the buffer keeps its previous contents instead of
     * losing them (and the GPU-idle release below cannot free it). */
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
            MikuPan_GPUFlushRenderPass();
            TimedGxmFinish();
            for (int s = 0; s < kRingSlots; ++s)
                FlushDeferredFrees((uint32_t)s);
            ReleaseAllRetiredBlocksGpuIdle();
            dst = AllocGpuMem(size, false, 16U, &is_cdram);
            if (!dst)
                dst = AllocGpuMem(size, true, 16U, &is_cdram);
            dst_cap = size;
            if (!dst && b.data && size <= b.block_cap)
            {
                /* The GPU is idle after sceGxmFinish, so the current block
                 * can be rewritten in place. */
                memcpy(b.data, data, size);
                b.size = size;
                return;
            }
        }
    }
    if (!dst)
    {
        static unsigned int s_upload_fail_logs = 0;
        if (s_upload_fail_logs < 16U)
        {
            ++s_upload_fail_logs;
            MikuPan_DiagLog("GXM: buffer %u upload of %u B failed (LPDDR and CDRAM full); keeping previous %lu B",
                            id, size, (unsigned long)b.size);
        }
        return;
    }
    RetireCurrentBlock(id, b);
    memcpy(dst, data, size);
    b.data = dst;
    b.size = size;
    b.block_cap = dst_cap;
    b.is_cdram = is_cdram;
}

void MikuPan_GPUUpdateUniformCPUBuffer(unsigned int id, unsigned int size, const void *data)
{
    (void)id;
    if (!data || size == 0)
        return;
    if (size == sizeof(MikuPan_LightData))
    {
        /* Material alpha changes per model; it is uploaded on every draw that
         * reads it, so only the other light fields drive the generation. */
        if (memcmp(&g_lights, data, offsetof(MikuPan_LightData, uMaterialAlpha)) != 0)
            ++g_lights_gen;
        memcpy(&g_lights, data, size);
    }
    else if (size == sizeof(MikuPan_MaterialData))
        memcpy(&g_material, data, size);
}

static inline uint32_t GxmCompact1By1(uint32_t v)
{
    v &= 0x55555555u;
    v = (v ^ (v >> 1)) & 0x33333333u;
    v = (v ^ (v >> 2)) & 0x0F0F0F0Fu;
    v = (v ^ (v >> 4)) & 0x00FF00FFu;
    v = (v ^ (v >> 8)) & 0x0000FFFFu;
    return v;
}

static void SwizzleRgba8Pot(uint32_t *dst, const uint8_t *src, size_t src_pitch,
                            uint32_t width, uint32_t height)
{
    const uint32_t min_dim = (width < height) ? width : height;
    unsigned k = 0;
    while ((1u << k) < min_dim)
        ++k;
    const uint32_t mask = min_dim - 1u;
    const uint32_t shift = 2u * k;
    const uint32_t total = width * height;
    const bool wide = (width >= height);
    for (uint32_t i = 0; i < total; ++i)
    {
        uint32_t lx = GxmCompact1By1(i >> 1) & mask;
        uint32_t ly = GxmCompact1By1(i) & mask;
        const uint32_t upper = (i >> shift) << k;
        if (wide)
            lx |= upper;
        else
            ly |= upper;
        uint32_t px;
        memcpy(&px, src + (size_t)ly * src_pitch + (size_t)lx * 4U, 4U);
        dst[i] = px;
    }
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

static unsigned int CreateTextureInternal(int width, int height, const void *pixels, int pitch,
                                          int repeat, bool is_r8, bool is_render_target)
{
    if (width <= 0 || height <= 0)
        return 0;
    ++g_stats.texture_creates;
    ++g_perf.texture_creates;
    unsigned int id = AllocTextureSlot();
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

    t.data = AllocGpuMem(total_bytes, true, (is_render_target || use_pot_swizzled) ? 64U : 16U, &t.is_cdram);
    if (!t.data)
    {
        MikuPan_DiagLog("GXM: texture alloc %dx%d (%lu B) failed!", width, height, (unsigned long)total_bytes);
        t.used = false;
        return 0;
    }

    if (pixels)
    {
        const uint8_t *src = (const uint8_t *)pixels;
        const size_t src_pitch = (pitch > 0) ? (size_t)pitch : (size_t)width * bpp;
        bool any_cutout = false;
        bool any_semi = false;
        if (!is_r8)
            ScanRgba8AlphaFlags(src, src_pitch, width, height, &any_cutout, &any_semi);
        if (use_pot_swizzled)
        {
            SwizzleRgba8Pot((uint32_t *)t.data, src, src_pitch, (uint32_t)width, (uint32_t)height);
        }
        else
        {
            uint8_t *dst = (uint8_t *)t.data;
            const size_t row_bytes = (size_t)width * bpp;
            for (int y = 0; y < height; ++y)
                memcpy(dst + (size_t)y * t.byte_stride, src + (size_t)y * src_pitch, row_bytes);
        }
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

unsigned int MikuPan_GPUCreateTextureRGBA8(int width, int height, const void *pixels,
                                           int pitch, int repeat, int mipmaps)
{
    (void)mipmaps;
    return CreateTextureInternal(width, height, pixels, pitch, repeat, false, false);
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
    unsigned int id = AllocTextureSlot();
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
    t.data = AllocGpuMem(total, true, 64U, &t.is_cdram);
    if (!t.data)
    {
        t.used = false;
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
    if (t.rt)
    {
        MikuPan_GPUFlushRenderPass();
        TimedGxmFinish();
        sceGxmDestroyRenderTarget(t.rt);
        t.rt = nullptr;
    }
    if (t.data)
        DeferFreeGpuMem(t.data, t.is_cdram);
    t = TextureEntry{};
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
    const SceGxmTextureFilter fmin = sceGxmTextureGetMinFilter(&t.gxm_tex);
    const SceGxmTextureFilter fmag = sceGxmTextureGetMagFilter(&t.gxm_tex);
    const SceGxmTextureFormat tfmt = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    SceGxmTexture tex;
    int rc;
    if (IsPot(t.width) && IsPot(t.height) && t.width >= 8)
        rc = sceGxmTextureInitLinear(&tex, mem, tfmt, (unsigned int)t.width, (unsigned int)t.height, 0);
    else
        rc = sceGxmTextureInitLinearStrided(&tex, mem, tfmt, (unsigned int)t.width, (unsigned int)t.height,
                                            (unsigned int)t.byte_stride);
    if (rc != 0)
        return false;
    sceGxmTextureSetUAddrMode(&tex, u);
    sceGxmTextureSetVAddrMode(&tex, v);
    sceGxmTextureSetMinFilter(&tex, fmin);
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
    if (width != t.width || height != t.height || !t.data)
        return;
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
        void *nb = AllocGpuMem(total_bytes, t.is_cdram, 64U, &nb_cdram);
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
        memcpy(dst, src, row_bytes * (size_t)height);
    else
        for (int y = 0; y < height; ++y)
            memcpy(dst + (size_t)y * t.byte_stride, src + (size_t)y * src_pitch, row_bytes);

    if (orphaned)
    {
        DeferFreeGpuMem(t.data, t.is_cdram);
        t.data = dst_mem;
        t.is_cdram = dst_cdram;
    }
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

int MikuPan_GPUReadTextureRGBA8(unsigned int texture_id, int width, int height,
                                unsigned char *out_rgba)
{
    ScopedCapture capture;
    ++g_stats.read_rgba8_calls;
    ++g_perf.readbacks;
    if (!out_rgba || texture_id == 0 || texture_id >= kMaxTextures || !g_textures[texture_id].used)
        return 0;
    TextureEntry &t = g_textures[texture_id];
    if (!t.data || t.is_r8 || t.is_depth)
        return 0;
    MikuPan_GPUFlushRenderPass();
    TimedGxmFinish();
    const int cw = (width < t.width) ? width : t.width;
    const int ch = (height < t.height) ? height : t.height;
    const uint8_t *src = (const uint8_t *)t.data;
    if (t.is_tiled)
    {
        const uint32_t *src32 = (const uint32_t *)src;
        const int tiles_x = t.stride_px >> 5;
        for (int y = 0; y < ch; ++y)
        {
            uint32_t *drow = (uint32_t *)(out_rgba + (size_t)y * (size_t)width * 4U);
            const int ty = y >> 5;
            const int iy = (y & 31) << 5;
            for (int x = 0; x < cw; ++x)
            {
                const size_t tidx = ((size_t)(ty * tiles_x + (x >> 5)) << 10) + (size_t)(iy + (x & 31));
                drow[x] = src32[tidx];
            }
        }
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

static int BlitTexQuad(unsigned int src_id, float u0, float v0, float u1, float v1,
                       unsigned int dst_id, int dst_w, int dst_h, bool nearest)
{
    if (src_id == 0 || src_id >= kMaxTextures || !g_textures[src_id].used)
        return 0;
    if (dst_id == 0 || dst_id >= kMaxTextures || !g_textures[dst_id].used)
        return 0;
    TextureEntry &dst = g_textures[dst_id];
    if (!dst.is_render_target || !EnsureRenderTargetCreated(&dst))
        return 0;

    MikuPan_GPUFlushRenderPass();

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
    ++g_perf.scenes_begun;
    InvalidateDrawCache();
    bool drew = false;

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
        memcpy(verts, q, sizeof(q));

        SceGxmVertexProgram *vp = GetOrCreateVertexProgram(VS_SPRITE, UV4_COLOUR4_POSITION4);
        SceGxmFragmentProgram *fp = GetOrCreateFragmentProgram(FS_POSTPROCESS_FAST, VS_SPRITE, 0, 0, SCE_GXM_COLOR_MASK_ALL, dst.is_r8);
        if (vp && fp)
        {
            sceGxmSetViewport(g_ctx,
                              0.5f * (float)dst.width, 0.5f * (float)dst.width,
                              0.5f * (float)dst.height, -0.5f * (float)dst.height,
                              0.0f, 1.0f);
            sceGxmSetRegionClip(g_ctx, SCE_GXM_REGION_CLIP_OUTSIDE,
                                0, 0, (unsigned int)(dst.width - 1), (unsigned int)(dst.height - 1));
            sceGxmSetCullMode(g_ctx, SCE_GXM_CULL_NONE);
            sceGxmSetFrontDepthFunc(g_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
            sceGxmSetFrontDepthWriteEnable(g_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
            sceGxmSetVertexProgram(g_ctx, vp);
            sceGxmSetFragmentProgram(g_ctx, fp);
            BindSamplerSlot(0, src_id, nearest);
            sceGxmSetVertexStream(g_ctx, 0, verts);
            sceGxmDraw(g_ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_clear_quad_idx, 6);
            drew = true;
        }
    }
    sceGxmEndScene(g_ctx, nullptr, nullptr);
    InvalidateDrawCache();
    /* Without the draw the copy did not happen: reporting success would let
     * MikuPan_GPUCopyTexture record it in g_last_copy and skip the retry. */
    if (drew)
        MarkTextureWritten(dst_id);
    PerfAddTicks(g_perf.copy_scene_ticks, ct0, SDL_GetPerformanceCounter());
    return drew ? 1 : 0;
}

int MikuPan_GPUBlitTextureRegion(unsigned int src_texture_id, int src_x, int src_y,
                                 int src_w, int src_h, unsigned int dst_texture_id,
                                 int dst_w, int dst_h)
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
                       dst_texture_id, dst_w, dst_h, true);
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

void MikuPan_GPUCopyTexture(unsigned int src_texture_id, unsigned int dst_texture_id, int width, int height)
{
    ScopedCapture capture;
    int dw = width, dh = height;
    if (dst_texture_id > 0 && dst_texture_id < kMaxTextures && g_textures[dst_texture_id].used)
    {
        if (dw > g_textures[dst_texture_id].width) dw = g_textures[dst_texture_id].width;
        if (dh > g_textures[dst_texture_id].height) dh = g_textures[dst_texture_id].height;
    }

    /* Nothing has been drawn into the source, and nothing has touched the
     * destination, since this exact copy last ran: the destination already
     * holds the result. Skipping it also keeps the scene pass open instead
     * of ending it and reloading colour and depth for no change. */
    const int copy_reason = g_copy_reason;
    g_copy_reason = 0;

    const bool src_ok = src_texture_id > 0 && src_texture_id < kMaxTextures &&
                        g_textures[src_texture_id].used;
    const bool dst_ok = dst_texture_id > 0 && dst_texture_id < kMaxTextures &&
                        g_textures[dst_texture_id].used;
    if (src_ok && dst_ok &&
        g_last_copy.src == src_texture_id && g_last_copy.dst == dst_texture_id &&
        g_last_copy.w == dw && g_last_copy.h == dh &&
        g_last_copy.src_serial == g_textures[src_texture_id].write_serial &&
        g_last_copy.dst_serial == g_textures[dst_texture_id].write_serial)
    {
        ++g_perf.copies_skipped;
        return;
    }

    ++g_stats.copy_tex_calls;
    ++g_perf.copy_reasons[copy_reason];
    if (BlitTexQuad(src_texture_id, 0.0f, 0.0f, 1.0f, 1.0f, dst_texture_id, dw, dh, false) &&
        src_ok && dst_ok)
    {
        g_last_copy.src = src_texture_id;
        g_last_copy.dst = dst_texture_id;
        g_last_copy.w = dw;
        g_last_copy.h = dh;
        g_last_copy.src_serial = g_textures[src_texture_id].write_serial;
        g_last_copy.dst_serial = g_textures[dst_texture_id].write_serial;
    }
    else
    {
        g_last_copy = LastCopy{};
    }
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
        v.buffers[i] = buffers ? buffers[i] : 0;
    v.ibo = ibo;
    return id;
}

void MikuPan_GPUUpdateVertexArrayBuffers(unsigned int vao, unsigned int num_buffers,
                                         const unsigned int *buffers, unsigned int ibo)
{
    if (vao == 0 || vao >= kMaxVaos || !g_vaos[vao].used)
        return;
    VaoEntry &v = g_vaos[vao];
    v.num_buffers = (num_buffers <= 4) ? num_buffers : 4;
    for (unsigned int i = 0; i < v.num_buffers; ++i)
        v.buffers[i] = buffers ? buffers[i] : 0;
    v.ibo = ibo;
}

void MikuPan_GPUBindVertexArray(unsigned int vao) { g_bound_vao = vao; }
unsigned int MikuPan_GPUGetBoundVertexArray(void) { return g_bound_vao; }
void MikuPan_GPUReleaseVertexArray(unsigned int vao)
{
    if (vao > 0 && vao < kMaxVaos)
        g_vaos[vao] = VaoEntry{};
}

void MikuPan_GPUSetCurrentShader(int shader_index) { g_current_shader = shader_index; }
int MikuPan_GPUGetCurrentShader(void) { return g_current_shader; }
void MikuPan_GPUInvalidatePipelines(void) { ++g_shader_gen; }

void MikuPan_GPUSetRenderState3D(void)
{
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

void MikuPan_GPUSetDepthWrite(int enabled) { g_state.depth_write = enabled ? 1 : 0; }
void MikuPan_GPUSetDepthFunc(unsigned int gl_func) { g_state.depth_func = gl_func; }

void MikuPan_GPUSetBlendMode(int enabled, MikuPan_GPUBlendMode mode)
{
    g_state.blend_enabled = enabled ? 1 : 0;
    g_state.blend_mode_low = (int)((unsigned int)mode & 0xFFu);
    if (g_state.blend_mode_low == MIKUPAN_GPU_BLEND_FIXED_ALPHA)
        g_state.fixed_alpha = (float)(((unsigned int)mode >> 8) & 0xFFu) / 128.0f;
    else
        g_state.fixed_alpha = -1.0f;
}

void MikuPan_GPUSetCullBack(void) { g_state.cull_mode = 1; }
void MikuPan_GPUSetCullFront(void) { g_state.cull_mode = 2; }
void MikuPan_GPUSetCullNone(void) { g_state.cull_mode = 0; }

void MikuPan_GPUSetColorWriteMask(int r, int g, int b, int a)
{
    uint8_t m = 0;
    if (r) m |= SCE_GXM_COLOR_MASK_R;
    if (g) m |= SCE_GXM_COLOR_MASK_G;
    if (b) m |= SCE_GXM_COLOR_MASK_B;
    if (a) m |= SCE_GXM_COLOR_MASK_A;
    g_state.color_mask = m;
}

void MikuPan_GPUSetFillLine(int enabled) { g_state.fill_line = enabled ? 1 : 0; }

void MikuPan_GPUSetViewport(int x, int y, int w, int h)
{
    g_viewport[0] = x;
    g_viewport[1] = y;
    g_viewport[2] = w;
    g_viewport[3] = h;
    ApplyViewportAndClip();
}

void MikuPan_GPUSetScissor(int x, int y, int w, int h)
{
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

    MikuPan_GPUFlushRenderPass();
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
        /* A pending clear changes the target even if nothing is drawn. */
        if (clear)
            MarkTextureWritten(g_target_color_id);
    }
}

void MikuPan_GPUSetShadowTarget(unsigned int texture_id, int size, int clear)
{
    if (g_skip_draw)
        ++g_stats.skip_offscreen;
    ++g_stats.target_switches;
    MikuPan_GPUFlushRenderPass();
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
    MikuPan_GPUFlushRenderPass();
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
    MikuPan_GPUFlushRenderPass();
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
    if (slot == 0 || slot == 1)
        g_bound_tex[slot] = texture_id;
}

unsigned int MikuPan_GPUGetBoundTexture0(void) { return g_bound_tex[0]; }
void MikuPan_GPUSetVertexStorageBuffer(unsigned int buffer_id) { (void)buffer_id; }

void MikuPan_GPUDrawArrays(unsigned int gl_mode, int first, int count)
{
    if (count <= 0 || first < 0)
        return;
    if (g_skip_draw)
        return;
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
    if (!PrepareDrawCommon(&vs, &fs, &vao))
        return;

    /* GL_LINE_STRIP expansion if debug/bbox lines use it. */
    if (gl_mode == GL_LINE_STRIP && count >= 2)
    {
        const unsigned int seg_idx_count = (unsigned int)(count - 1) * 2U;
        uint16_t *idx = (uint16_t *)AllocRing(seg_idx_count * sizeof(uint16_t), 4U);
        if (!idx)
            return;
        for (int i = 0; i < count - 1; ++i)
        {
            idx[i * 2 + 0] = (uint16_t)(first + i);
            idx[i * 2 + 1] = (uint16_t)(first + i + 1);
        }
#ifdef MIKUPAN_VITA_PERF_PROFILE
        draw_timer.tg = SDL_GetPerformanceCounter();
#endif
        sceGxmDraw(g_ctx, SCE_GXM_PRIMITIVE_LINES, SCE_GXM_INDEX_FORMAT_U16, idx, seg_idx_count);
        return;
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
            sceGxmDraw(g_ctx, PrimFromGL(gl_mode), SCE_GXM_INDEX_FORMAT_U16,
                       g_seq_indices + first, (unsigned int)count);
        }
        else
        {
            uint32_t *u32 = (uint32_t *)AllocRing((size_t)count * sizeof(uint32_t), 4U);
            if (!u32)
                return;
            for (int i = 0; i < count; ++i)
                u32[i] = (uint32_t)(first + i);
#ifdef MIKUPAN_VITA_PERF_PROFILE
            draw_timer.tg = SDL_GetPerformanceCounter();
#endif
            sceGxmDraw(g_ctx, PrimFromGL(gl_mode), SCE_GXM_INDEX_FORMAT_U32, u32, (unsigned int)count);
        }
    }
}

void MikuPan_GPUDrawElements(unsigned int gl_mode, int count, unsigned int gl_index_type, const void *indices)
{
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
    if (!PrepareDrawCommon(&vs, &fs, &vao))
        return;
    if (vao->ibo == 0 || vao->ibo >= kMaxBuffers || !g_buffers[vao->ibo].used || !g_buffers[vao->ibo].data)
        return;

    const uintptr_t byte_off = (uintptr_t)indices;
    const uint8_t *idx_ptr = (const uint8_t *)g_buffers[vao->ibo].data + byte_off;
    const SceGxmIndexFormat fmt = (gl_index_type == GL_UNSIGNED_SHORT)
                                      ? SCE_GXM_INDEX_FORMAT_U16
                                      : SCE_GXM_INDEX_FORMAT_U32;
#ifdef MIKUPAN_VITA_PERF_PROFILE
    const uint64_t dtg = SDL_GetPerformanceCounter();
#endif
    sceGxmDraw(g_ctx, PrimFromGL(gl_mode), fmt, idx_ptr, (unsigned int)count);
#ifdef MIKUPAN_VITA_PERF_PROFILE
    PerfAddTicks(g_perf.draw_prep_ticks, dt0, dtg);
    PerfAddTicks(g_perf.draw_gxm_ticks, dtg, SDL_GetPerformanceCounter());
#endif
}

/* --- Uniforms & Shaders --------------------------------------------------- */
MikuPan_GPUUniformBlock *MikuPan_GPUUniforms(void)
{
    /* The caller may write the matrices through the pointer. */
    ++g_matrices_gen;
    return &g_uniforms;
}
MikuPan_LightData *MikuPan_GPULightData(void)
{
    /* The caller may write through the pointer. */
    ++g_lights_gen;
    return &g_lights;
}
MikuPan_MaterialData *MikuPan_GPUMaterialData(void) { return &g_material; }

void MikuPan_GPUSetMatrix4(const char *name, const float *mat)
{
    if (!name || !mat) return;
    ++g_matrices_gen;
    /* First-character dispatch; every candidate is still confirmed with a full
     * strcmp, so match semantics are identical to the old strcmp chain. */
    switch (name[0])
    {
        case 'm':
            if (name[1] == 'o')
            {
                if (strcmp(name, "model") == 0) { memcpy(g_uniforms.model, mat, sizeof(g_uniforms.model)); return; }
                if (strcmp(name, "modelView") == 0) { memcpy(g_uniforms.modelView, mat, sizeof(g_uniforms.modelView)); return; }
            }
            else if (name[1] == 'v')
            {
                if (strcmp(name, "mvp") == 0) { memcpy(g_uniforms.mvp, mat, sizeof(g_uniforms.mvp)); return; }
            }
            return;
        case 'v':
            if (name[1] == 'i')
            {
                if (strcmp(name, "view") == 0) { memcpy(g_uniforms.view, mat, sizeof(g_uniforms.view)); return; }
                if (strcmp(name, "viewProj") == 0) { memcpy(g_uniforms.viewProj, mat, sizeof(g_uniforms.viewProj)); return; }
            }
            return;
        case 'p':
            if (strcmp(name, "projection") == 0) { memcpy(g_uniforms.projection, mat, sizeof(g_uniforms.projection)); return; }
            return;
        case 'u':
            if (name[1] == 'S')
            {
                if (strcmp(name, "uShadowMatrix") == 0) { memcpy(g_uniforms.uShadowMatrix, mat, sizeof(g_uniforms.uShadowMatrix)); return; }
            }
            else if (name[1] == 'W')
            {
                if (strcmp(name, "uWorldClipView") == 0) { memcpy(g_uniforms.uWorldClipView, mat, sizeof(g_uniforms.uWorldClipView)); return; }
            }
            return;
        default:
            return;
    }
}

void MikuPan_GPUSetMatrix3(const char *name, const float *mat)
{
    if (!name || !mat) return;
    ++g_matrices_gen;
    float *dst = nullptr;
    if (strcmp(name, "normalMatrix") == 0) dst = g_uniforms.normalMatrix;
    else if (strcmp(name, "viewNormalMatrix") == 0) dst = g_uniforms.viewNormalMatrix;
    if (!dst) return;
    /* Pack column-major 3x3 into std140 3 x float4 */
    dst[0] = mat[0]; dst[1] = mat[1]; dst[2] = mat[2]; dst[3] = 0.0f;
    dst[4] = mat[3]; dst[5] = mat[4]; dst[6] = mat[5]; dst[7] = 0.0f;
    dst[8] = mat[6]; dst[9] = mat[7]; dst[10] = mat[8]; dst[11] = 0.0f;
}

void MikuPan_GPUSetMatrixById(MikuPan_GPUMatrixId id, const float *mat)
{
    if (!mat) return;
    ++g_matrices_gen;
    float *dst = nullptr;
    switch (id)
    {
        case MIKUPAN_GPU_MATRIX_MODEL: memcpy(g_uniforms.model, mat, sizeof(g_uniforms.model)); return;
        case MIKUPAN_GPU_MATRIX_VIEW: memcpy(g_uniforms.view, mat, sizeof(g_uniforms.view)); return;
        case MIKUPAN_GPU_MATRIX_PROJECTION: memcpy(g_uniforms.projection, mat, sizeof(g_uniforms.projection)); return;
        case MIKUPAN_GPU_MATRIX_MODEL_VIEW: memcpy(g_uniforms.modelView, mat, sizeof(g_uniforms.modelView)); return;
        case MIKUPAN_GPU_MATRIX_MVP: memcpy(g_uniforms.mvp, mat, sizeof(g_uniforms.mvp)); return;
        case MIKUPAN_GPU_MATRIX_VIEW_PROJ: memcpy(g_uniforms.viewProj, mat, sizeof(g_uniforms.viewProj)); return;
        case MIKUPAN_GPU_MATRIX_NORMAL3: dst = g_uniforms.normalMatrix; break;
        case MIKUPAN_GPU_MATRIX_VIEW_NORMAL3: dst = g_uniforms.viewNormalMatrix; break;
        default: return;
    }
    /* Same std140 packing as MikuPan_GPUSetMatrix3. */
    dst[0] = mat[0]; dst[1] = mat[1]; dst[2] = mat[2]; dst[3] = 0.0f;
    dst[4] = mat[3]; dst[5] = mat[4]; dst[6] = mat[5]; dst[7] = 0.0f;
    dst[8] = mat[6]; dst[9] = mat[7]; dst[10] = mat[8]; dst[11] = 0.0f;
}

void MikuPan_GPUSetVec4(const char *name, const float *vec)
{
    if (!name || !vec) return;
    /* All names start with 'u'; dispatch on the second character, then confirm
     * with a full strcmp so match semantics equal the old strcmp chain. */
    if (name[0] != 'u')
        return;
    switch (name[1])
    {
        case 'C':
            if (strcmp(name, "uColor") == 0) { memcpy(g_uniforms.uColor, vec, 16); return; }
            return;
        case 'F':
            if (name[2] == 'o')
            {
                if (strcmp(name, "uFog") == 0) { memcpy(g_uniforms.uFog, vec, 16); return; }
                if (strcmp(name, "uFogColor") == 0) { memcpy(g_uniforms.uFogColor, vec, 16); return; }
            }
            else if (name[2] == 'r')
            {
                if (strcmp(name, "uFramebufferUvOffset") == 0) { memcpy(g_uniforms.uFramebufferUvOffset, vec, 16); return; }
                if (strcmp(name, "uFramebufferUvScale") == 0) { memcpy(g_uniforms.uFramebufferUvScale, vec, 16); return; }
                if (strcmp(name, "uFramebufferContentUvMax") == 0) { memcpy(g_uniforms.uFramebufferContentUvMax, vec, 16); return; }
            }
            return;
        case 'S':
            if (strcmp(name, "uShadowSize") == 0) { memcpy(g_uniforms.uShadowSize, vec, 16); return; }
            if (strcmp(name, "uScreenNegative") == 0) { memcpy(g_uniforms.uScreenNegative, vec, 16); return; }
            return;
        case 'T':
            if (strcmp(name, "uTextureSize") == 0) { memcpy(g_uniforms.uTextureSize, vec, 16); return; }
            return;
        case 'O':
            if (strcmp(name, "uOutputSize") == 0) { memcpy(g_uniforms.uOutputSize, vec, 16); return; }
            return;
        case 'P':
            if (name[2] == 'h')
            {
                if (strcmp(name, "uPhotoNegativeContentRect") == 0) { memcpy(g_uniforms.uPhotoNegativeContentRect, vec, 16); return; }
                if (strcmp(name, "uPhotoNegativeRect") == 0) { memcpy(g_uniforms.uPhotoNegativeRect, vec, 16); return; }
            }
            else if (name[2] == 's')
            {
                if (strcmp(name, "uPs2Feedback") == 0) { memcpy(g_uniforms.uPs2Feedback, vec, 16); return; }
            }
            return;
        case 'R':
            if (strcmp(name, "uRenderSize") == 0) { memcpy(g_uniforms.uRenderSize, vec, 16); return; }
            return;
        default:
            return;
    }
}

void MikuPan_GPUSetInt(const char *name, int value)
{
    if (!name) return;
    /* First/second-character dispatch with full strcmp confirmation keeps the
     * match semantics of the old strcmp chain. */
    switch (name[0])
    {
        case 'r':
            if (strcmp(name, "renderNormals") == 0) g_uniforms.uFlags0[0] = value;
            return;
        case 'd':
            if (strcmp(name, "disableLighting") == 0) g_uniforms.uFlags0[1] = value;
            return;
        case 's':
            if (strcmp(name, "staticLighting") == 0) g_uniforms.uFlags0[2] = value;
            return;
        case 'u':
            switch (name[1])
            {
                case 'M':
                    if (strcmp(name, "uMeshLightingMode") == 0) g_uniforms.uFlags0[3] = value;
                    else if (strcmp(name, "uMirrorSurfacePass") == 0) g_uniforms.uFlags1[0] = value;
                    return;
                case 'S':
                    if (strcmp(name, "uShadowEnabled") == 0) g_uniforms.uFlags1[1] = value;
                    else if (strcmp(name, "uShadowDebugView") == 0) g_uniforms.uFlags1[2] = value;
                    return;
                case 'U':
                    if (strcmp(name, "uUseScreenPos") == 0) g_uniforms.uFlags2[3] = value;
                    return;
                case 'C':
                    if (strcmp(name, "uCrtEnabled") == 0) g_uniforms.uFlags1[3] = value;
                    return;
                case 'B':
                    if (strcmp(name, "uBlackWhiteMode") == 0) g_uniforms.uFlags2[0] = value;
                    return;
                case 'P':
                    if (name[2] == 'h')
                    {
                        if (strcmp(name, "uPhotoNegativeEnabled") == 0) g_uniforms.uFlags2[1] = value;
                        else if (strcmp(name, "uPhotoNegativeSourceEnabled") == 0) g_uniforms.uFlags2[2] = value;
                    }
                    else if (name[2] == 's')
                    {
                        if (strcmp(name, "uPs2FeedbackEnabled") == 0) g_uniforms.uPadFlags[0] = value;
                        else if (strcmp(name, "uPs2FeedbackPreviousEnabled") == 0) g_uniforms.uPadFlags[1] = value;
                    }
                    return;
                case 'D':
                    if (strcmp(name, "uDitherSoftMode") == 0) g_uniforms.uPadFlags[2] = value;
                    return;
                case 'H':
                    if (strcmp(name, "uHdrEnabled") == 0) g_uniforms.uPadFlags[3] = value;
                    return;
                default:
                    return;
            }
        default:
            return;
    }
}

void MikuPan_GPUSetBlackWhiteTexel(int enabled) { g_uniforms.uFlags3[0] = enabled ? 1 : 0; }
void MikuPan_GPUSetUiHdrOutput(int enabled) { g_uniforms.uFlags3[1] = enabled ? 1 : 0; }

void MikuPan_GPUSetFloat(const char *name, float value)
{
    if (!name) return;
    /* First/second-character dispatch with full strcmp confirmation keeps the
     * match semantics of the old strcmp chain. */
    if (name[0] != 'u')
        return;
    switch (name[1])
    {
        case 'N':
            if (strcmp(name, "uNormalLength") == 0) g_uniforms.uParams0[0] = value;
            return;
        case 'S':
            if (strcmp(name, "uShadowStrength") == 0) g_uniforms.uParams0[1] = value;
            else if (strcmp(name, "uShadowDepth") == 0) g_uniforms.uParams1[3] = value;
            return;
        case 'B':
            if (strcmp(name, "uBrightness") == 0) g_uniforms.uParams0[2] = value;
            return;
        case 'G':
            if (strcmp(name, "uGamma") == 0) g_uniforms.uParams0[3] = value;
            return;
        case 'T':
            if (strcmp(name, "uTime") == 0) g_uniforms.uParams1[0] = value;
            return;
        case 'C':
            if (strcmp(name, "uContrast") == 0) g_uniforms.uParams1[2] = value;
            return;
        case 'P':
            if (name[2] == 'h')
            {
                if (strcmp(name, "uPhotoNegativeStrength") == 0) g_uniforms.uParams1[1] = value;
            }
            else if (name[2] == 's')
            {
                if (strcmp(name, "uPs2FeedbackStrength") == 0) g_uniforms.uPs2Feedback[0] = value;
                else if (strcmp(name, "uPs2FeedbackBurn") == 0) g_uniforms.uPs2Feedback[1] = value;
                else if (strcmp(name, "uPs2FeedbackSaturation") == 0) g_uniforms.uPs2Feedback[2] = value;
                else if (strcmp(name, "uPs2FeedbackGhost") == 0) g_uniforms.uPs2Feedback[3] = value;
            }
            return;
        default:
            return;
    }
}

void MikuPan_GPUSetVec2(const char *name, float x, float y)
{
    if (!name) return;
    if (strcmp(name, "uShadowSize") == 0) { g_uniforms.uShadowSize[0] = x; g_uniforms.uShadowSize[1] = y; }
    else if (strcmp(name, "uTextureSize") == 0) { g_uniforms.uTextureSize[0] = x; g_uniforms.uTextureSize[1] = y; }
    else if (strcmp(name, "uOutputSize") == 0) { g_uniforms.uOutputSize[0] = x; g_uniforms.uOutputSize[1] = y; }
    else if (strcmp(name, "uFramebufferUvOffset") == 0) { g_uniforms.uFramebufferUvOffset[0] = x; g_uniforms.uFramebufferUvOffset[1] = y; }
    else if (strcmp(name, "uFramebufferUvScale") == 0) { g_uniforms.uFramebufferUvScale[0] = x; g_uniforms.uFramebufferUvScale[1] = y; }
    else if (strcmp(name, "uFramebufferContentUvMax") == 0) { g_uniforms.uFramebufferContentUvMax[0] = x; g_uniforms.uFramebufferContentUvMax[1] = y; }
    else if (strcmp(name, "uRenderSize") == 0) { g_uniforms.uRenderSize[0] = x; g_uniforms.uRenderSize[1] = y; }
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
        ok &= LoadGxpFile(kVsNames[i], &g_vs_progs[i]) ? 1 : 0;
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
        }
    }
    for (int i = 0; i < FS_COUNT; ++i)
    {
        ok &= LoadGxpFile(kFsNames[i], &g_fs_progs[i]) ? 1 : 0;
        const SceGxmProgram *p = g_fs_progs[i].program;
        FsParams &fp = g_fs_params[i];
        fp = FsParams{};
        if (p)
        {
            const SceGxmProgramParameter *pt0 = sceGxmProgramFindParameterByName(p, "uTexture");
            const SceGxmProgramParameter *pt1 = sceGxmProgramFindParameterByName(p, "uAuxTexture");
            fp.tex0_unit = pt0 ? (int)sceGxmProgramParameterGetResourceIndex(pt0) : -1;
            fp.tex1_unit = pt1 ? (int)sceGxmProgramParameterGetResourceIndex(pt1) : -1;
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
        }
    }

    g_shaders_loaded = (ok != 0);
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
