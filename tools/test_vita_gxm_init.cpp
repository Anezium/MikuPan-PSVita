// Host driver for the production startup, visibility queries and shutdown.
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/mman.h>
#include "gxm_adaptive.h"

using std::string;
using SceUID = int;
using SceSize = unsigned;
using SceKernelMemBlockType = int;
using SceGxmMemoryAttribFlags = int;
enum { SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
       SCE_GXM_MEMORY_ATTRIB_READ = 1, SCE_GXM_MEMORY_ATTRIB_WRITE = 2 };

static string fault, retryFault, logText;
static int hits, display, notifications;
static std::vector<string> live;

static void check(bool ok, const string &what)
{
    if (ok) return;
    std::printf("%s %s: %s (%zu live resources)\n", fault.c_str(), retryFault.c_str(),
                what.c_str(), live.size());
    std::exit(1);
}

static bool refuse(const string &stage)
{
    if (stage != fault && stage != retryFault) return false;
    ++hits;
    return true;
}

static void release(const string &name)
{
    check(!live.empty() && live.back() == name, "out-of-order or duplicate release of " + name);
    live.pop_back();
}

// Kernel blocks are inaccessible until mapped. This also catches writes via
// stale non-null addresses if base lookup succeeds but mapping fails.
struct Block {
    string name;
    void *base;
    size_t size;
    string mapping;
};
static std::vector<Block> blocks;

static Block &block(void *p)
{
    for (auto &b : blocks)
        if (b.base == p) return b;
    check(false, "unknown block");
    std::abort();
}

static SceUID sceKernelAllocMemBlock(string name, int, SceSize size, void *)
{
    if (name == "ffv_disp") name += std::to_string(display++);
    if (name == "ffv_cdram_pool") name += std::to_string(size >> 20);
    if (refuse(name + ".alloc")) return -42;
    void *p = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(p != MAP_FAILED, "host mmap");
    blocks.push_back({name, p, size, {}});
    live.push_back(name);
    return int(blocks.size()) - 1; // UID zero is valid.
}

static int sceKernelGetMemBlockBase(int uid, void **out)
{
    auto &b = blocks.at(uid);
    *out = refuse(b.name + ".null") ? nullptr : b.base;
    return refuse(b.name + ".base") ? -1 : 0; // Even an error may leave a pointer.
}

static void sceKernelFreeMemBlock(int uid)
{
    check(size_t(uid) + 1 == blocks.size(), "wrong block UID");
    auto &b = blocks.back();
    release(b.name);
    check(b.mapping.empty() && !munmap(b.base, b.size), "free while mapped");
    blocks.pop_back();
}

static int mapBlock(void *p, size_t n, const string &kind)
{
    auto &b = block(p);
    check(b.mapping.empty() && n == b.size, "invalid mapping");
    if (refuse(b.name + ".map")) return -1;
    check(!mprotect(p, n, PROT_READ | PROT_WRITE), "host mprotect");
    b.mapping = kind;
    live.push_back(b.name + kind);
    return 0;
}

static int unmapBlock(void *p, const string &kind)
{
    auto &b = block(p);
    release(b.name + kind);
    check(b.mapping == kind && !mprotect(p, b.size, PROT_NONE), "wrong unmap");
    b.mapping.clear();
    return 0;
}

static int sceGxmMapMemory(void *p, size_t n, int) { return mapBlock(p, n, "gpu"); }
static int sceGxmMapVertexUsseMemory(void *p, size_t n, unsigned *) { return mapBlock(p, n, "vs"); }
static int sceGxmMapFragmentUsseMemory(void *p, size_t n, unsigned *) { return mapBlock(p, n, "fs"); }
static int sceGxmUnmapMemory(void *p) { return unmapBlock(p, "gpu"); }
static int sceGxmUnmapVertexUsseMemory(void *p) { return unmapBlock(p, "vs"); }
static int sceGxmUnmapFragmentUsseMemory(void *p) { return unmapBlock(p, "fs"); }

#define __vita__
#include "gxm_alloc.h"
#undef __vita__

struct TestHeap : GxmLinearHeap {
    void *Alloc(size_t n, size_t alignment)
    {
        const char *name = n == 65536 * 2 ? "indices" : n == 512 * 1024 ? "zero" :
                           n == 8 * sizeof(float) ? "vertices" : n == 6 * 2 ? "quad" : "visibility";
        check(gpu_mapped && block(base).mapping == "gpu", "heap not mapped");
        if (refuse(name)) return nullptr;
        void *p = GxmLinearHeap::Alloc(n, alignment);
        if (p) memset(p, 0xa5, n);
        return p;
    }
};

namespace test {
static void *host, *queries;
static void *malloc(size_t n)
{
    if (refuse("host")) return nullptr;
    live.push_back("host");
    return host = std::malloc(n);
}
static void *calloc(size_t count, size_t n)
{
    if (refuse("queries")) return nullptr;
    live.push_back("queries");
    return queries = std::calloc(count, n);
}
static void free(void *p)
{
    if (!p) return;
    check(p == queries || p == host, "unknown host memory");
    release(p == queries ? "queries" : "host");
    (p == queries ? queries : host) = nullptr;
    std::free(p);
}

struct SceGxmInitializeParams {
    int flags, displayQueueMaxPendingCount, displayQueueCallbackDataSize, parameterBufferSize;
    void (*displayQueueCallback)(const void *);
};
struct SceGxmContextParams {
    void *hostMem, *vdmRingBufferMem, *vertexRingBufferMem, *fragmentRingBufferMem, *fragmentUsseRingBufferMem;
    unsigned hostMemSize, vdmRingBufferMemSize, vertexRingBufferMemSize, fragmentRingBufferMemSize,
             fragmentUsseRingBufferMemSize, fragmentUsseRingBufferOffset;
};
struct SceGxmShaderPatcherParams {
    void *(*hostAllocCallback)(void *, SceSize);
    void (*hostFreeCallback)(void *, void *);
    void *bufferMem, *vertexUsseMem, *fragmentUsseMem;
    unsigned bufferMemSize, vertexUsseMemSize, vertexUsseOffset, fragmentUsseMemSize, fragmentUsseOffset;
};
struct SceGxmRenderTargetParams { int width, height, scenesPerFrame, multisampleMode, driverMemBlock; };
struct SceGxmColorSurface { void *address; };
struct SceGxmContext {} context;
struct SceGxmRenderTarget {} window;
struct SceGxmShaderPatcher {} patcher;
struct SceGxmSyncObject {} syncs[3];
struct SceGxmNotification { volatile unsigned *address; unsigned value; };
using SceGxmDepthFunc = int;
enum { SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE, SCE_GXM_MULTISAMPLE_NONE, SCE_GXM_COLOR_FORMAT_A8B8G8R8,
       SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
       SCE_GXM_DEPTH_FUNC_LESS, SCE_GXM_DEPTH_FUNC_LESS_EQUAL, MIKUPAN_SHADOW_MODE_OFF };

template<class T> static int create(const string &name, T **out, T *object)
{
    *out = object;
    if (refuse(name)) return -1; // Failed calls do not transfer ownership.
    if (refuse(name + ".null")) { *out = nullptr; return 0; }
    live.push_back(name);
    return 0;
}

static int sceGxmInitialize(SceGxmInitializeParams *)
{
    if (refuse("initialize")) return -1;
    live.push_back("gxm");
    return 0;
}
static int sceGxmCreateContext(SceGxmContextParams *p, SceGxmContext **out)
{
    check(host && host == p->hostMem && block(p->vdmRingBufferMem).mapping == "gpu" &&
          block(p->vertexRingBufferMem).mapping == "gpu" && block(p->fragmentRingBufferMem).mapping == "gpu" &&
          block(p->fragmentUsseRingBufferMem).mapping == "fs", "incomplete context");
    return create("context", out, &context);
}
static int sceGxmShaderPatcherCreate(SceGxmShaderPatcherParams *p, SceGxmShaderPatcher **out)
{
    check(block(p->bufferMem).mapping == "gpu" && block(p->vertexUsseMem).mapping == "vs" &&
          block(p->fragmentUsseMem).mapping == "fs", "incomplete patcher");
    return create("patcher", out, &patcher);
}
static int sceGxmCreateRenderTarget(SceGxmRenderTargetParams *, SceGxmRenderTarget **out)
{ return create("window", out, &window); }
static int sceGxmColorSurfaceInit(SceGxmColorSurface *s, int, int, int, int, int, int, int, void *p)
{
    s->address = p;
    check(block(p).mapping == "gpu", "invalid display surface");
    return refuse(block(p).name + ".surface") ? -1 : 0;
}
static int sceGxmSyncObjectCreate(SceGxmSyncObject **out)
{ return create("sync" + std::to_string(display - 1), out, &syncs[display - 1]); }
static void sceGxmSyncObjectDestroy(SceGxmSyncObject *s) { release("sync" + std::to_string(s - syncs)); }
static void sceGxmDestroyRenderTarget(SceGxmRenderTarget *) { release("window"); }
static void sceGxmShaderPatcherDestroy(SceGxmShaderPatcher *) { release("patcher"); }
static void sceGxmDestroyContext(SceGxmContext *) { release("context"); }
static void sceGxmTerminate() { release("gxm"); }
static volatile unsigned *sceGxmGetNotificationRegion()
{
    static unsigned region[128];
    return refuse("notification" + std::to_string(notifications++)) ? nullptr : region;
}
static int sceGxmSetVisibilityBuffer(SceGxmContext *, void *, unsigned) { return refuse("bind") ? -1 : 0; }

static void MikuPan_DiagLog(const char *fmt, ...)
{
    char line[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    logText += line;
}
static auto MikuPan_DiagLogDeferred = MikuPan_DiagLog;
static void MikuPan_DiagLogMemoryAndClocks(const char *tag) { logText += tag; }

// No scene, shaders or user textures have been submitted at startup.
struct SDL_Window {};
static int sceDisplayGetVcount() { return 0; }
static unsigned MikuPan_PowerGetResumeEpoch() { return 1; }
static void GxmDisplayCallback(const void *) {}
static void ResetVcountWindow() {}
static void MikuPan_SetGpuSkinningEnabled(int) {}
static void MikuPan_SetGpuWeightedSkinningEnabled(int) {}
static void MikuPan_SetShadowMode(int) {}
static bool g_have_flip_vcount, g_have_trace_vcount, g_cached_spots_valid, g_shaders_loaded;
static uint32_t g_flip_resume_epoch, g_flip_backoff_epoch, g_photo_notif_serial;
static uint64_t g_frame_begin_ticks;
static struct { float uParams0[4], uParams1[4]; } g_uniforms;
constexpr unsigned kPhotoNotifSlot = 66, kTraceNotifSlot = 65;
static volatile unsigned *g_photo_notif_addr;
static int g_preview_readback, g_fade_readback, g_composition_serial, g_buffer_gray_color[1];
static bool g_baked_lights_valid, g_lights_exposed;
static int g_opaque_grid;
static void *g_buffer_data[2];
static struct {
    unsigned owner;
    void *ptr;
    void release() { *this = {}; }
} g_grid_indices;
static unsigned g_live_textures, g_next_proactive_evict_frame, g_white_tex_id;
static struct MovieYuvRing {} g_movie_yuv_ring;
constexpr unsigned kMaxTextures = 3;
static struct TextureEntry {
    bool used, static_rgba;
    SceGxmRenderTarget *rt;
    int width=0, height=0, stride_px=0, byte_stride=0, alloc_bytes=0, gxm_tex=0;
    bool repeat=false, is_swizzled=false, is_cdram=false;
    void *data=nullptr;
} g_textures[kMaxTextures];
static unsigned MikuPan_GPUCreateTextureRGBA8(int, int, const void *, int, int, int)
{
    if (refuse("white")) return 0;
    ++g_live_textures;
    g_textures[1] = {true, !refuse("white.init"), nullptr};
    return 1;
}
static void ResetDeferredSceneClear() {}
static void MikuPan_GPUFlushRenderPass() {}
static void TimedGxmFinish(const char *, bool);
static void sceGxmDisplayQueueFinish() {}
static void StopTraceGpu() {}
static void DropAllMonoCopies() {}
static void FlushDeferredFrees(unsigned) {}
static void InvalidateDrawCache() {}
struct Fragment { void *fp; };
static std::vector<Fragment> g_fp_cache;
static void *g_fp_mru, *g_rgba_fp[1], *g_vp_cache[1][1];
static int g_fp_hash[1], g_vs_uni[1], g_fs_uni[1];
static struct LoadedProgram { void *patcher_id, *raw_bytes; } g_vs_progs[1], g_fs_progs[7];
constexpr int VS_COUNT = 1, FS_COUNT = 7, kFsLayouts = 1, kClearPipelineSlot = 0;
static void FreeUniformImage(int) {}
static void sceGxmShaderPatcherReleaseFragmentProgram(SceGxmShaderPatcher *, void *) {}
static void sceGxmShaderPatcherReleaseVertexProgram(SceGxmShaderPatcher *, void *) {}
static void sceGxmShaderPatcherUnregisterProgram(SceGxmShaderPatcher *, void *) {}

static struct { unsigned grain; uint8_t *pixels; bool cdram; } g_pipeline;
constexpr int SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR=1, SCE_GXM_TEXTURE_ADDR_REPEAT=2,
              SCE_GXM_TEXTURE_FILTER_LINEAR=3;
static unsigned AllocTextureSlot() {
    if (refuse("grain.slot")) return 0;
    ++g_live_textures;
    g_textures[2].used=true;
    return 2;
}
static void *AllocGpuMem(size_t n, bool, size_t, bool *cdram) {
    check(n==5*65536,"grain ring size");
    *cdram=true;
    return refuse("grain.alloc") ? nullptr : std::malloc(n);
}
static void FreeUnusedGpuMem(void *p, bool) { std::free(p); }
static int sceGxmTextureInitSwizzled(int*,void*,int,int,int,int) { return refuse("grain.init"); }
static int sceGxmTextureSetUAddrMode(int*,int) { return refuse("grain.u"); }
static int sceGxmTextureSetVAddrMode(int*,int) { return refuse("grain.v"); }
static int sceGxmTextureSetMinFilter(int*,int) { return refuse("grain.min"); }
static int sceGxmTextureSetMagFilter(int*,int) { return refuse("grain.mag"); }
#include "startup.inc"
static void TimedGxmFinish(const char *, bool runtime) { check(g_ctx == &context && !runtime, "invalid finish"); }

static void clean()
{
    check(!g_pipeline.pixels && !g_pipeline.grain && !g_textures[2].used, "stale grain");
    check(live.empty() && blocks.empty() && !host && !queries, "startup leaked resources");
    check(g_front_idx == 0 && g_back_idx == 1 && !g_frame_index && !g_frame_draw_start &&
          !g_window_sync_used_this_frame && !dq::g_armed, "stale frame state");
    check(!dq::g_arm_notif.address && !g_photo_notif_serial && g_uni_ring_frame == 0xFFFFFFFFu,
          "stale notification or uniform frame");
    check(!g_gxm_inited && !g_ctx && !g_ctx_host_mem && !g_window_rt && !g_patcher &&
          !g_vdm_ptr && !g_vertex_ring_ptr && !g_frag_ring_ptr && !g_frag_usse_ptr &&
          !g_patcher_buf_ptr && !g_patcher_vusse_ptr && !g_patcher_fusse_ptr, "stale GXM object");
    for (int id : {g_vdm_uid, g_vertex_ring_uid, g_frag_ring_uid, g_frag_usse_uid, g_patcher_buf_uid,
                   g_patcher_vusse_uid, g_patcher_fusse_uid, g_ring_uid, g_uni_ring_uid})
        check(id == -1, "stale UID");
    for (int i = 0; i < kDispBuffers; ++i)
        check(!g_disp_ptrs[i] && !g_disp_surfaces[i].address && !g_disp_syncs[i] && g_disp_uids[i] == -1,
              "stale display");
    for (auto *heap : {&g_cdram_heap, &g_lpddr_heap})
        check(heap->uid == -1 && !heap->base && !heap->gpu_mapped && !heap->used && !heap->capacity &&
              heap->blocks.empty() && !heap->blocks.capacity(), "stale heap");
    check(!g_seq_indices && !g_zero_stream && !g_clear_quad_verts && !g_clear_quad_idx &&
          !g_ring_base && !g_uni_ring_base && !g_ring_offset && !g_uni_ring_offset &&
          !dq::g_dq && !dq::g_notif_addr && !g_photo_notif_addr && !g_white_tex_id &&
          !g_live_textures && !g_textures[1].used, "stale heap reference");
}

static void run(const string &first, const string &second, bool success)
{
    fault = first;
    retryFault = second;
    hits = display = notifications = 0;
    logText.clear();
    check(bool(MikuPan_GPUInit(nullptr, 1, 0, nullptr, 0)) == success, "wrong startup result");
    check(hits == int(!first.empty()) + int(!second.empty()), "fault not exercised");
    const bool retry = first.find("ffv_cdram_pool60") == 0;
    const bool reserve = first.find("ffv_uniring") == 0;
    check((logText.find("retrying 40 MiB") != string::npos) == retry, "CDRAM diagnostic");
    check((logText.find("using reserve path") != string::npos) == reserve, "uniform diagnostic");
    check((logText.find("gxm_after_init") != string::npos) == success, "startup diagnostic");
    if (success) {
        check(g_gxm_inited && g_ctx && g_patcher && g_window_rt && g_ring_base && g_white_tex_id,
              "incomplete startup");
        check(g_cdram_heap.capacity == (retry ? 40U : 60U) << 20 && g_lpddr_heap.capacity == 28U << 20,
              "wrong pool size");
        check(bool(g_uni_ring_base) == !reserve && (g_uni_ring_uid >= 0) == !reserve, "uniform fallback");
        const bool disabled = first == "queries" || first == "visibility" || first == "bind" ||
                              first == "notification0";
        check(bool(dq::g_dq) == !disabled && bool(dq::g_notif_addr) == !disabled, "visibility fallback");
        if (first == "visibility")
            check(logText.find("depth queries disabled") != string::npos, "visibility diagnostic");
        check(bool(g_photo_notif_addr) == (first != "notification1"), "photo notification");
        for (int i = 0; i < kDispBuffers; ++i)
            check(g_disp_ptrs[i] && g_disp_surfaces[i].address == g_disp_ptrs[i] && g_disp_syncs[i],
                  "missing display");
        for (unsigned i = 0; i < 65536; ++i)
            if (g_seq_indices[i] != i) check(false, "sequential indices");
        constexpr float vertices[] = {-1,-1, 1,-1, 1,1, -1,1};
        constexpr uint16_t indices[] = {0,1,2,0,2,3};
        auto *zero = static_cast<uint8_t *>(g_zero_stream);
        check(zero && std::all_of(zero, zero + 512 * 1024, [](uint8_t v) { return !v; }), "zero stream");
        check(!memcmp(vertices, g_clear_quad_verts, sizeof(vertices)) &&
              !memcmp(indices, g_clear_quad_idx, sizeof(indices)), "invalid quad");
        check(MikuPan_GPUInit(nullptr, 1, 0, nullptr, 0) == 1, "second init");
        g_frame_index = g_uni_ring_frame = g_photo_notif_serial = 4;
        g_ring_offset = g_uni_ring_offset = 64;
        g_front_idx = 1;
        g_back_idx = 2;
        g_window_sync_used_this_frame = true;
        dq::g_arm_notif.address = dq::g_notif_addr;
    } else {
        clean(); // No caller-side shutdown required to roll back a failed init.
    }
    MikuPan_GPUShutdown();
    clean();
    MikuPan_GPUShutdown();
    clean();
}

static int scenarios;
static void exercise(const string &stage, bool optional = false, const string &second = {})
{
    ++scenarios;
    for (int cycle = 0; cycle < 2; ++cycle) {
        run(stage, second, optional);
        run({}, {}, true);
    }
}
} // namespace test

int main()
{
    using test::exercise;
    for (auto stage : {"context", "initialize", "host", "context.null", "patcher", "patcher.null",
                       "window", "window.null", "indices", "zero", "vertices", "quad", "white", "white.init"})
        exercise(stage);
    for (string suffix : {".alloc", ".base", ".null", ".map"}) {
        for (string name : {"ffv_vdm", "ffv_vring", "ffv_fring", "ffv_fusse", "ffv_pbuf", "ffv_pvusse",
                            "ffv_pfusse", "ffv_disp0", "ffv_disp1", "ffv_disp2", "ffv_ring", "ffv_lpddr_pool"})
            exercise(name + suffix);
        exercise("ffv_cdram_pool60" + suffix, true);
        exercise("ffv_cdram_pool60" + suffix, false, "ffv_cdram_pool40" + suffix);
        exercise("ffv_uniring" + suffix, true);
    }
    for (string i : {"0", "1", "2"}) {
        exercise("ffv_disp" + i + ".surface");
        exercise("sync" + i);
        exercise("sync" + i + ".null");
    }
    for (auto stage : {"queries", "visibility", "notification0", "bind", "notification1"})
        exercise(stage, true);
    for (auto stage : {"grain.alloc", "grain.slot", "grain.init", "grain.u", "grain.v", "grain.min", "grain.mag"})
        exercise(stage, true);
    check(test::scenarios == 95, "unexpected scenario count");
    std::printf("%d startup scenarios passed\n", test::scenarios);
}
