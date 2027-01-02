#include "vita_diag.h"

#include <stdatomic.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include <SDL3/SDL_timer.h>
#include "mikupan/io/mikupan_vita_paths.h"
#include "mikupan/mikupan_vita_finder_diag.h"
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/error.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

unsigned int MikuPan_VitaFinderSkipMask;
int MikuPan_VitaSuppressFinderHudSprites;
#endif

static _Atomic char g_last_marker[64] = {'b', 'o', 'o', 't'};
static _Atomic uint32_t g_marker_version;
static _Atomic uint32_t g_marker_seq = 0;
static _Atomic int g_watchdog_running = 0;
static _Atomic int g_watchdog_armed = 1;
static FILE *g_log_file = NULL;

enum { TRACE_CAPACITY = 16384, TRACE_SCENE_CAPACITY = 65536 };
typedef struct {
    MikuPan_TraceFrame cpu;
    struct {
        uint64_t entry, arm, exit;
        uint16_t vcount, delta;
        uint8_t delta_valid;
        _Atomic uint32_t tag;
    } display;
    struct { uint64_t observed; _Atomic uint32_t tag; } gpu;
    struct { uint64_t begin, end; _Atomic uint32_t tag; } io;
} TraceSlot;

/* File format is little-endian. Size checks keep the Vita and host
 * layouts in step with tools/parse_frametrace.py. */
typedef struct {
    char magic[8];
    uint32_t version, header_size, record_size, capacity;
    uint64_t frequency;
    uint32_t count, dropped_lines;
} TraceHeader;

typedef struct {
    uint64_t frame_begin, tick1_begin, tick1_end, tick2_begin, tick2_end;
    uint64_t scene_submit, submit, gate_end, gpu;
    uint64_t display_entry, display_arm, display_exit;
    uint64_t diag_begin, diag_end, io_begin, io_end;
    uint32_t frame;
    uint16_t flags, queue_depth, vcount, vcount_delta;
    uint8_t ticks, interval;
    /* V1/V2 reserved word, meaningful only with MIKUPAN_TRACE_OTA_WAIT.
     * UINT16_MAX denotes overflow. Never subtract a clipped wait. */
    uint16_t ota_wait_ms;
} TraceRecord;

/* V2 appends this header and stored SceneRecords to each V1 record. The
 * independently sized scene ring needs no per-frame cap or allocations.
 * The oldest records in a long trace can outlive their scene details. */
typedef struct {
    uint64_t texture_bytes, buffer_bytes;
    uint32_t count, draws, texture_uploads, buffer_uploads;
    uint32_t first_stored, stored;
} TraceSceneHeader;

typedef struct {
    uint64_t begin, submit, observed;
    uint32_t target, draws, flags, reserved;
} TraceSceneRecord;

typedef struct {
    TraceSceneRecord cpu;
    uint64_t observed;
    _Atomic uint32_t tag;
} TraceSceneSlot;

typedef struct {
    TraceSceneHeader totals;
    uint32_t first;
} TraceFrameScenes;

_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "trace publication must not lock");
_Static_assert(sizeof(MikuPan_TraceFrame) == 96, "trace frame storage budget");
_Static_assert(sizeof(TraceHeader) == 40 && sizeof(TraceRecord) == 144, "trace ABI");
_Static_assert(sizeof(TraceSceneHeader) == 40 && sizeof(TraceSceneRecord) == 40, "scene trace ABI");

static TraceSlot *g_trace_slots;
static TraceSceneSlot *g_scene_slots;
static TraceFrameScenes *g_frame_scenes;
static uint32_t g_scene_serial, g_scene_retained;
static uint64_t g_trace_frequency;
static uint32_t g_trace_tag;
static _Atomic uint32_t g_deferred_dropped;

static TraceSlot *TraceAt(uint32_t tag)
{
    return &g_trace_slots[(tag - 1) & (TRACE_CAPACITY - 1)];
}

static TraceSceneSlot *SceneAt(uint32_t scene)
{
    return &g_scene_slots[(scene - 1) & (TRACE_SCENE_CAPACITY - 1)];
}

static TraceFrameScenes *FrameScenesAt(uint32_t tag)
{
    return &g_frame_scenes[(tag - 1) & (TRACE_CAPACITY - 1)];
}

int MikuPan_TraceInit(uint64_t frequency, int scene_markers)
{
    /* A static ring would exceed the executable's BSS gate. Allocate its
     * full capacity before frames start. No producer allocates or resizes it. */
    g_trace_slots = calloc(TRACE_CAPACITY, sizeof(*g_trace_slots));
    if (!g_trace_slots)
        return 0;
    if (scene_markers)
    {
        g_scene_slots = calloc(TRACE_SCENE_CAPACITY, sizeof(*g_scene_slots));
        g_frame_scenes = calloc(TRACE_CAPACITY, sizeof(*g_frame_scenes));
        if (!g_scene_slots || !g_frame_scenes)
        {
            MikuPan_TraceShutdown();
            return 0;
        }
        for (unsigned int i = 0; i < TRACE_SCENE_CAPACITY; ++i)
            atomic_init(&g_scene_slots[i].tag, 0);
    }
    for (unsigned int i = 0; i < TRACE_CAPACITY; ++i)
    {
        atomic_init(&g_trace_slots[i].display.tag, 0);
        atomic_init(&g_trace_slots[i].gpu.tag, 0);
        atomic_init(&g_trace_slots[i].io.tag, 0);
    }
    g_trace_frequency = frequency;
    g_trace_tag = 0;
    g_scene_serial = g_scene_retained = 0;
    return 1;
}

void MikuPan_TraceShutdown(void)
{
    /* Call only after the backend and deferred logger have joined. */
    free(g_trace_slots);
    g_trace_slots = NULL;
    free(g_scene_slots);
    g_scene_slots = NULL;
    free(g_frame_scenes);
    g_frame_scenes = NULL;
    g_trace_tag = 0;
}

void MikuPan_TraceBegin(uint32_t frame, uint64_t now)
{
    if (!g_trace_slots)
        return;
    g_trace_tag = frame + 1;
    MikuPan_TraceFrame *cpu = &TraceAt(g_trace_tag)->cpu;
    *cpu = (MikuPan_TraceFrame){.frame_begin = now, .tag = g_trace_tag};
    if (g_frame_scenes)
        *FrameScenesAt(g_trace_tag) = (TraceFrameScenes){.first = g_scene_serial + 1};
}

MikuPan_TraceFrame *MikuPan_TraceCurrent(void)
{
    return g_trace_tag ? &TraceAt(g_trace_tag)->cpu : NULL;
}

/* Each lane has one ordered writer. The main thread never clears an async
 * lane and only reads it after acquiring the matching publication tag.
 * During a dump the main thread cannot submit a newer frame that would
 * alias any retained slot, so a matching payload remains immutable. */
void MikuPan_TraceGpu(uint32_t tag, uint64_t observed)
{
    if (!tag)
        return;
    TraceSlot *slot = TraceAt(tag);
    slot->gpu.observed = observed;
    atomic_store_explicit(&slot->gpu.tag, tag, memory_order_release);
}

uint32_t MikuPan_TraceScene(uint64_t begin, uint64_t submit,
                           uint32_t target, uint32_t draws, uint32_t flags)
{
    if (!g_scene_slots || !g_trace_tag || TraceAt(g_trace_tag)->cpu.queued)
        return 0;
    const uint32_t scene = ++g_scene_serial;
    if (g_scene_retained < TRACE_SCENE_CAPACITY)
        ++g_scene_retained;
    SceneAt(scene)->cpu = (TraceSceneRecord){
        .begin = begin, .submit = submit, .target = target, .draws = draws, .flags = flags,
    };
    TraceSceneHeader *totals = &FrameScenesAt(g_trace_tag)->totals;
    ++totals->count;
    totals->draws += draws;
    return scene;
}

void MikuPan_TraceSceneMonitored(uint32_t scene)
{
    SceneAt(scene)->cpu.flags |= MIKUPAN_TRACE_SCENE_MONITORED;
}

void MikuPan_TraceSceneObserved(uint32_t scene, uint64_t observed)
{
    TraceSceneSlot *slot = SceneAt(scene);
    slot->observed = observed;
    atomic_store_explicit(&slot->tag, scene, memory_order_release);
}

void MikuPan_TraceFinalizeScenes(void)
{
    MikuPan_TraceFrame *cpu = MikuPan_TraceCurrent();
    if (!g_frame_scenes || !cpu || !FrameScenesAt(cpu->tag)->totals.count)
        return;
    const TraceSceneRecord *last = &SceneAt(g_scene_serial)->cpu;
    cpu->scene_submit = last->submit;
    if (last->flags & MIKUPAN_TRACE_SCENE_MONITORED)
        cpu->flags |= MIKUPAN_TRACE_GPU_NOTIFICATION;
}

void MikuPan_TraceUpload(int texture, uint32_t bytes)
{
    if (!g_frame_scenes || !g_trace_tag || TraceAt(g_trace_tag)->cpu.queued)
        return;
    TraceSceneHeader *totals = &FrameScenesAt(g_trace_tag)->totals;
    if (texture)
    {
        ++totals->texture_uploads;
        totals->texture_bytes += bytes;
    }
    else
    {
        ++totals->buffer_uploads;
        totals->buffer_bytes += bytes;
    }
}

void MikuPan_TraceDisplay(uint32_t tag, uint64_t entry, uint64_t arm, uint64_t exit,
                          uint16_t vcount, uint16_t delta, int delta_valid)
{
    if (!tag)
        return;
    TraceSlot *slot = TraceAt(tag);
    slot->display.entry = entry;
    slot->display.arm = arm;
    slot->display.exit = exit;
    slot->display.vcount = vcount;
    slot->display.delta = delta;
    slot->display.delta_valid = delta_valid != 0;
    atomic_store_explicit(&slot->display.tag, tag, memory_order_release);
}

#ifdef __vita__
static void TraceDiagIo(uint32_t tag, uint64_t begin, uint64_t end)
{
    if (!tag)
        return;
    TraceSlot *slot = TraceAt(tag);
    slot->io.begin = begin;
    slot->io.end = end;
    atomic_store_explicit(&slot->io.tag, tag, memory_order_release);
}
#endif

void MikuPan_TraceDiagnostics(uint64_t begin, uint64_t end)
{
    MikuPan_TraceFrame *cpu = MikuPan_TraceCurrent();
    if (!cpu)
        return;
    if (!cpu->diag_begin || begin < cpu->diag_begin)
        cpu->diag_begin = begin;
    if (end > cpu->diag_end)
        cpu->diag_end = end;
}

void MikuPan_TraceOtaWait(uint64_t begin, uint64_t end)
{
    MikuPan_TraceFrame *cpu = MikuPan_TraceCurrent();
    if (!cpu || !g_trace_frequency || end <= begin)
        return;
    /* A prompt and a result message can share a frame. Saturate before
     * conversion if the user left a dialog open for a long time. */
    const uint32_t limit_us = UINT16_MAX * 1000u;
    const uint64_t elapsed = end - begin;
    const uint64_t us = elapsed / g_trace_frequency > UINT16_MAX / 1000u
        ? limit_us : elapsed * 1000000u / g_trace_frequency;
    cpu->flags |= MIKUPAN_TRACE_OTA_WAIT;
    cpu->ota_wait_us = us >= limit_us - cpu->ota_wait_us
        ? limit_us : cpu->ota_wait_us + (uint32_t)us;
}

static TraceRecord TraceRead(const TraceSlot *slot)
{
    const MikuPan_TraceFrame *p = &slot->cpu;
    const uint32_t tag = p->tag;
    TraceRecord r = {
        .frame_begin = p->frame_begin, .tick1_begin = p->tick1_begin, .tick1_end = p->tick1_end,
        .tick2_begin = p->tick2_begin, .tick2_end = p->tick2_end, .scene_submit = p->scene_submit,
        .submit = p->submit, .gate_end = p->gate_end, .diag_begin = p->diag_begin, .diag_end = p->diag_end,
        .frame = tag - 1, .flags = p->flags, .queue_depth = p->queue_depth,
        .ticks = p->ticks, .interval = p->interval,
        .ota_wait_ms = (uint16_t)((p->ota_wait_us + 500u) / 1000u),
    };
    if (g_scene_slots)
    {
        const TraceFrameScenes *frame = FrameScenesAt(tag);
        const uint32_t last = frame->first + frame->totals.count - 1;
        if (frame->totals.count && g_scene_serial - last < g_scene_retained)
        {
            const TraceSceneSlot *scene = SceneAt(last);
            if (atomic_load_explicit(&scene->tag, memory_order_acquire) == last)
                r.gpu = scene->observed;
        }
    }
    else if (atomic_load_explicit(&slot->gpu.tag, memory_order_acquire) == tag)
        r.gpu = slot->gpu.observed;
    if (atomic_load_explicit(&slot->display.tag, memory_order_acquire) == tag)
    {
        r.display_entry = slot->display.entry;
        r.display_arm = slot->display.arm;
        r.display_exit = slot->display.exit;
        r.vcount = slot->display.vcount;
        r.vcount_delta = slot->display.delta;
        r.flags |= MIKUPAN_TRACE_DISPLAY_VALID;
        if (slot->display.delta_valid)
            r.flags |= MIKUPAN_TRACE_DELTA_VALID;
        if (!r.gpu && !(r.flags & MIKUPAN_TRACE_GPU_NOTIFICATION))
        {
            r.gpu = r.display_entry;
            r.flags |= MIKUPAN_TRACE_GPU_DISPLAY_BOUND;
        }
    }
    if (atomic_load_explicit(&slot->io.tag, memory_order_acquire) == tag)
    {
        r.io_begin = slot->io.begin;
        r.io_end = slot->io.end;
    }
    return r;
}

static int TraceWriteScenes(FILE *file, uint32_t frame_tag, uint64_t last_observed)
{
    const TraceFrameScenes *frame = FrameScenesAt(frame_tag);
    TraceSceneHeader totals = frame->totals;
    if (totals.count)
    {
        const uint32_t age = g_scene_serial - frame->first;
        if (age >= g_scene_retained)
        {
            const uint32_t overwritten = age - g_scene_retained + 1;
            totals.first_stored = overwritten < totals.count ? overwritten : totals.count;
        }
        totals.stored = totals.count - totals.first_stored;
    }
    if (fwrite(&totals, sizeof(totals), 1, file) != 1)
        return 0;
    for (uint32_t i = totals.first_stored; i < totals.count; ++i)
    {
        const uint32_t id = frame->first + i;
        const TraceSceneSlot *slot = SceneAt(id);
        TraceSceneRecord r = slot->cpu;
        // Use the same final observation as the V1-compatible frame fields.
        if (i + 1 == totals.count)
            r.observed = last_observed;
        else if (atomic_load_explicit(&slot->tag, memory_order_acquire) == id)
            r.observed = slot->observed;
        if (fwrite(&r, sizeof(r), 1, file) != 1)
            return 0;
    }
    return 1;
}

int MikuPan_TraceDump(const char *path)
{
    if (!g_trace_slots)
        return 0;
    const uint32_t span = g_trace_tag < TRACE_CAPACITY ? g_trace_tag : TRACE_CAPACITY;
    TraceHeader header = {
        .magic = {'F', 'F', 'V', 'T', 'R', 'A', 'C', 'E'},
        .version = g_scene_slots ? 2 : 1, .header_size = sizeof(TraceHeader),
        .record_size = sizeof(TraceRecord), .capacity = TRACE_CAPACITY,
        .frequency = g_trace_frequency,
        .dropped_lines = atomic_load_explicit(&g_deferred_dropped, memory_order_relaxed),
    };
    for (uint32_t i = span; i; --i)
        header.count += TraceAt(g_trace_tag - i + 1)->cpu.queued != 0;
    FILE *file = fopen(path, "wb");
    if (!file)
        return 0;
    enum { TRACE_BUFFER_SIZE = 64 * 1024 };
    char *buffer = malloc(TRACE_BUFFER_SIZE);
    if (buffer)
        setvbuf(file, buffer, _IOFBF, TRACE_BUFFER_SIZE);
    int ok = fwrite(&header, sizeof(header), 1, file) == 1;
    for (uint32_t i = span; i && ok; --i)
    {
        const TraceSlot *slot = TraceAt(g_trace_tag - i + 1);
        if (slot->cpu.queued)
        {
            const TraceRecord r = TraceRead(slot);
            ok = fwrite(&r, sizeof(r), 1, file) == 1;
            if (ok && g_scene_slots)
                ok = TraceWriteScenes(file, slot->cpu.tag,
                                      r.flags & MIKUPAN_TRACE_GPU_NOTIFICATION ? r.gpu : 0);
        }
    }
    ok = fclose(file) == 0 && ok;
    free(buffer);
    return ok;
}

#ifdef __vita__
static SceUID g_watchdog_tid = -1;
static const char *kVitaRoot = MIKUPAN_VITA_DATA_ROOT;
static const char *kVitaLogsDir = "ux0:data/MikuPan/logs";
static const char *kVitaBootLog = "ux0:data/MikuPan/logs/boot.log";
static const char *kVitaWatchdogLog = "ux0:data/MikuPan/logs/watchdog.txt";
static const char *kVitaStartupTxt = "ux0:data/MikuPan/config/startup.txt";
/* Its presence turns on frame tracing and the boot self-tests (ILP32 contract
 * tests, FFmpeg MPEG-2 probe, 16 MiB storage read benchmark). */
static const char *kVitaDiagFlag = "ux0:data/MikuPan/run_diag.flag";
static const char *kTraceDumpFlag = "ux0:data/MikuPan/trace_dump.flag";
static _Atomic int g_trace_dump_requested;
static SceKernelLwMutexWork g_boot_log_mutex;
static int g_boot_log_mutex_ready;

static SceUID OpenBootLog(void)
{
    if (g_boot_log_mutex_ready && sceKernelLockLwMutex(&g_boot_log_mutex, 1, NULL) < 0)
        return -1;
    SceUID fd = sceIoOpen(kVitaBootLog, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    if (fd < 0 && g_boot_log_mutex_ready)
        sceKernelUnlockLwMutex(&g_boot_log_mutex, 1);
    return fd;
}

static void CloseBootLog(SceUID fd)
{
    sceIoClose(fd);
    if (g_boot_log_mutex_ready)
        sceKernelUnlockLwMutex(&g_boot_log_mutex, 1);
}

enum { DEFERRED_CAPACITY = 64 };
typedef struct {
    uint32_t tag;
    uint16_t size;
    char text[800];
} DeferredLine;
static DeferredLine g_deferred[DEFERRED_CAPACITY];
static uint32_t g_deferred_staged;
static _Atomic uint32_t g_deferred_published, g_deferred_read;
static _Atomic int g_deferred_stop;
static _Atomic SceUID g_frame_diag_tid = -1;
static SceUID g_deferred_tid = -1, g_deferred_wake = -1;

static int WriteDeferredLine(SceUID fd, const DeferredLine *line)
{
    unsigned int pos = 0;
    while (fd >= 0 && pos < line->size)
    {
        const int n = sceIoWrite(fd, line->text + pos, line->size - pos);
        if (n <= 0)
            break;
        pos += n;
    }
    return pos == line->size;
}

static int DeferredLogThread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    uint32_t read = 0;
    const int poll_trace = g_trace_slots != NULL;
    enum { TRACE_POLL_MS = 5000 };
    uint64_t next_poll = 0;
    for (;;)
    {
        const int stop = atomic_load_explicit(&g_deferred_stop, memory_order_acquire);
        const uint32_t end = atomic_load_explicit(&g_deferred_published, memory_order_acquire);
        SceUInt timeout = 0;
        if (poll_trace && !stop)
        {
            const uint64_t now = SDL_GetTicks();
            if (now >= next_poll)
            {
                if (!atomic_load_explicit(&g_trace_dump_requested, memory_order_acquire))
                {
                    SceIoStat st;
                    if (sceIoGetstat(kTraceDumpFlag, &st) >= 0)
                        atomic_store_explicit(&g_trace_dump_requested, 1, memory_order_release);
                }
                next_poll = now + TRACE_POLL_MS;
            }
            timeout = (SceUInt)(next_poll - now) * 1000;
        }
        if (read == end)
        {
            if (stop)
                break;
            sceKernelWaitSema(g_deferred_wake, 1, poll_trace ? &timeout : NULL);
            continue;
        }
        /* Publish once per frame, so all of its lines share one open/close.
         * Reopen each batch to preserve the suspend/resume behavior. */
        const uint32_t tag = g_deferred[read % DEFERRED_CAPACITY].tag;
        const uint64_t begin = tag ? SDL_GetPerformanceCounter() : 0;
        SceUID fd = OpenBootLog();
        do
        {
            const DeferredLine *line = &g_deferred[read % DEFERRED_CAPACITY];
            fwrite(line->text, 1, line->size, stderr);
            if (!WriteDeferredLine(fd, line))
                atomic_fetch_add_explicit(&g_deferred_dropped, 1, memory_order_relaxed);
            ++read;
        } while (read != end && g_deferred[read % DEFERRED_CAPACITY].tag == tag);
        fflush(stderr);
        if (fd >= 0)
            CloseBootLog(fd);
        if (tag)
            TraceDiagIo(tag, begin, SDL_GetPerformanceCounter());
        atomic_store_explicit(&g_deferred_read, read, memory_order_release);
    }
    return 0;
}

static int WatchdogThread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    uint32_t prev_seq = atomic_load_explicit(&g_marker_seq, memory_order_relaxed);
    int stagnant_s = 0;
    int stall_reported = 0;
    int elapsed_s = 0;
    char marker[64] = "boot";

    while (g_watchdog_running)
    {
        SceUID fd = sceIoOpen(kVitaWatchdogLog,
                              SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
        if (fd >= 0)
        {
            char line[192];
            char candidate[sizeof(marker)];
            const uint32_t version = atomic_load(&g_marker_version);
            if (!(version & 1))
            {
                for (size_t i = 0; i < sizeof(candidate); ++i)
                    candidate[i] = atomic_load(&g_last_marker[i]);
                if (atomic_load(&g_marker_version) == version)
                    memcpy(marker, candidate, sizeof(marker));
            }
            uint32_t cur_seq = atomic_load_explicit(&g_marker_seq, memory_order_acquire);
            if (cur_seq != prev_seq)
            {
                prev_seq = cur_seq;
                stagnant_s = 0;
                stall_reported = 0;
            }
            else if (g_watchdog_armed)
            {
                stagnant_s += 2;
            }

            int n = snprintf(line, sizeof(line), "t=%d last_marker=%s armed=%d\n",
                             elapsed_s, marker, (int)g_watchdog_armed);
            if (n > 0)
                sceIoWrite(fd, line, (SceSize)n);

            if (g_watchdog_armed && stagnant_s >= 10 && !stall_reported)
            {
                n = snprintf(line, sizeof(line), "stall after %s\n", marker);
                if (n > 0)
                    sceIoWrite(fd, line, (SceSize)n);
                stall_reported = 1;
            }
            sceIoClose(fd);
        }

        for (int i = 0; i < 20 && g_watchdog_running; ++i)
            sceKernelDelayThread(100 * 1000);
        elapsed_s += 2;
    }
    return 0;
}
#endif

const char *MikuPan_DiagDataRoot(void)
{
#ifdef __vita__
    return kVitaRoot;
#else
    return ".";
#endif
}

void MikuPan_DiagInit(void)
{
#ifdef __vita__
    sceIoMkdir(kVitaRoot, 0777);
    sceIoMkdir(kVitaLogsDir, 0777);

    /* Truncate boot & watchdog logs for fresh launch; writes use append-per-line
     * so logs survive both crashes and PS Vita suspend/resume FD invalidation. */
    SceUID bfd = sceIoOpen(kVitaBootLog,
                           SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (bfd >= 0)
        sceIoClose(bfd);
    g_boot_log_mutex_ready =
        sceKernelCreateLwMutex(&g_boot_log_mutex, "ffv_boot_log", 0, 0, NULL) >= 0;

    MikuPan_VitaMigrateUserData(MIKUPAN_VITA_LEGACY_ROOT, kVitaRoot);
#ifdef MIKUPAN_INSTALL_JAPANESE_TEXT
    MikuPan_VitaInstallJapaneseText(kVitaRoot);
#endif
#ifdef MIKUPAN_INSTALL_CHINESE_TEXT
    MikuPan_VitaInstallChineseText(kVitaRoot);
#endif
    sceIoMkdir(MIKUPAN_VITA_DATA_ROOT "/config", 0777);
    sceIoMkdir(MIKUPAN_VITA_DATA_ROOT "/game", 0777);

    g_log_file = NULL;
    g_watchdog_armed = 1;

    /* The watchdog appends a line to the memory card every 2 seconds, so it
     * only runs on diagnostic boots (run_diag.flag present). */
    SceIoStat diag_st;
    if (sceIoGetstat(kVitaDiagFlag, &diag_st) >= 0)
    {
        SceUID wfd = sceIoOpen(kVitaWatchdogLog,
                               SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        if (wfd >= 0)
            sceIoClose(wfd);

        g_watchdog_running = 1;
        g_watchdog_tid = sceKernelCreateThread("ffv_watchdog", WatchdogThread,
                                               0x10000100, 0x10000, 0, 0, NULL);
        if (g_watchdog_tid >= 0)
        {
            if (sceKernelStartThread(g_watchdog_tid, 0, NULL) < 0)
            {
                sceKernelDeleteThread(g_watchdog_tid);
                g_watchdog_tid = -1;
                g_watchdog_running = 0;
            }
        }
        else
        {
            g_watchdog_running = 0;
        }
    }
    else
    {
        /* Remove any stale watchdog log from an earlier diagnostic boot. */
        sceIoRemove(kVitaWatchdogLog);
    }
#endif
    MikuPan_DiagMarker("boot");
}

void MikuPan_DiagShutdown(void)
{
    MikuPan_DiagStopDeferred();
#ifdef __vita__
    g_watchdog_running = 0;
    if (g_watchdog_tid >= 0)
    {
        sceKernelWaitThreadEnd(g_watchdog_tid, NULL, NULL);
        sceKernelDeleteThread(g_watchdog_tid);
        g_watchdog_tid = -1;
    }
#endif
    if (g_log_file)
    {
        fflush(g_log_file);
        fclose(g_log_file);
        g_log_file = NULL;
    }
#ifdef __vita__
    if (g_boot_log_mutex_ready)
    {
        sceKernelDeleteLwMutex(&g_boot_log_mutex);
        g_boot_log_mutex_ready = 0;
    }
    sceIoSync("ux0:", 0);
#endif
}

void MikuPan_DiagSetWatchdogArmed(int armed)
{
    g_watchdog_armed = armed ? 1 : 0;
}

#ifdef __vita__
SceUID MikuPan_DiagStartWorker(const char *name, SceKernelThreadEntry entry)
{
    int priority = 0x10000110;
    SceUID tid = sceKernelCreateThread(name, entry, priority, 0x10000, 0, 0, NULL);
    if (tid == (SceUID)SCE_KERNEL_ERROR_ILLEGAL_PRIORITY)
    {
        /* The power callback and watchdog already use this priority. */
        priority = 0x10000100;
        tid = sceKernelCreateThread(name, entry, priority, 0x10000, 0, 0, NULL);
    }
    if (tid < 0)
    {
        MikuPan_DiagLog("%s create failed priority=0x%08x rc=0x%08x",
                        name, (unsigned)priority, (unsigned)tid);
        return tid;
    }
    const int rc = sceKernelStartThread(tid, 0, NULL);
    if (rc < 0)
    {
        sceKernelDeleteThread(tid);
        MikuPan_DiagLog("%s start failed priority=0x%08x rc=0x%08x",
                        name, (unsigned)priority, (unsigned)rc);
        return rc;
    }
    MikuPan_DiagLog("%s started priority=0x%08x", name, (unsigned)priority);
    return tid;
}
#endif

void MikuPan_DiagStartDeferred(void)
{
#ifdef __vita__
    atomic_store_explicit(&g_frame_diag_tid, sceKernelGetThreadId(), memory_order_relaxed);
    g_deferred_staged = 0;
    atomic_store(&g_deferred_published, 0);
    atomic_store(&g_deferred_read, 0);
    atomic_store(&g_deferred_stop, 0);
    atomic_store(&g_trace_dump_requested, 0);
    /* A synchronous append must never race a second boot.log handle. */
    if (g_boot_log_mutex_ready)
        g_deferred_wake = sceKernelCreateSema("ffv_diag_wake", 0, 0, 1, NULL);
    if (g_deferred_wake >= 0)
    {
        g_deferred_tid = MikuPan_DiagStartWorker("ffv_diag_writer", DeferredLogThread);
        if (g_deferred_tid >= 0)
            return;
        sceKernelDeleteSema(g_deferred_wake);
        g_deferred_tid = g_deferred_wake = -1;
    }
    MikuPan_DiagLog("deferred diagnostics unavailable");
#endif
}

void MikuPan_DiagPublishDeferred(void)
{
#ifdef __vita__
    if (g_deferred_tid >= 0 &&
        atomic_load_explicit(&g_deferred_published, memory_order_relaxed) != g_deferred_staged)
    {
        atomic_store_explicit(&g_deferred_published, g_deferred_staged, memory_order_release);
        sceKernelSignalSema(g_deferred_wake, 1);
    }
#endif
}

void MikuPan_DiagStopDeferred(void)
{
#ifdef __vita__
    atomic_store_explicit(&g_frame_diag_tid, -1, memory_order_relaxed);
    if (g_deferred_tid >= 0)
    {
        MikuPan_DiagPublishDeferred();
        atomic_store_explicit(&g_deferred_stop, 1, memory_order_release);
        sceKernelSignalSema(g_deferred_wake, 1);
        sceKernelWaitThreadEnd(g_deferred_tid, NULL, NULL);
        sceKernelDeleteThread(g_deferred_tid);
        sceKernelDeleteSema(g_deferred_wake);
        g_deferred_tid = g_deferred_wake = -1;
    }
#endif
}

int MikuPan_TraceDumpRequested(void)
{
#ifdef __vita__
    return atomic_load_explicit(&g_trace_dump_requested, memory_order_acquire);
#else
    return 0;
#endif
}

void MikuPan_TraceFinishDumpRequest(int dumped)
{
#ifdef __vita__
    if (dumped)
        sceIoRemove(kTraceDumpFlag);
    atomic_store_explicit(&g_trace_dump_requested, 0, memory_order_release);
#else
    (void)dumped;
#endif
}

static void DiagLogSync(const char *buf)
{

    fprintf(stderr, "[FFV] %s\n", buf);
    fflush(stderr);
#ifdef __vita__
    {
        char line[800];
        int n = snprintf(line, sizeof(line), "[FFV] %s\n", buf);
        if (n > 0)
        {
            if (n >= (int)sizeof(line))
                n = (int)sizeof(line) - 1;
            SceUID fd = OpenBootLog();
            if (fd >= 0)
            {
                sceIoWrite(fd, line, (SceSize)n);
                CloseBootLog(fd);
            }
        }
    }
#else
    if (g_log_file)
    {
        fprintf(g_log_file, "[FFV] %s\n", buf);
        fflush(g_log_file);
    }
#endif
}

void MikuPan_DiagLog(const char *fmt, ...)
{
#ifdef __vita__
    const SceUID frame_tid = atomic_load_explicit(&g_frame_diag_tid, memory_order_relaxed);
    MikuPan_TraceFrame *trace = frame_tid >= 0 && sceKernelGetThreadId() == frame_tid
        ? MikuPan_TraceCurrent() : NULL;
    const uint64_t begin = trace ? SDL_GetPerformanceCounter() : 0;
#endif
    char buf[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    DiagLogSync(buf);
#ifdef __vita__
    if (trace)
    {
        trace->flags |= MIKUPAN_TRACE_SYNC_DIAG;
        MikuPan_TraceDiagnostics(begin, SDL_GetPerformanceCounter());
    }
#endif
}

void MikuPan_DiagLogDeferred(const char *fmt, ...)
{
#ifdef __vita__
    const int defer = g_deferred_tid >= 0;
    const uint32_t read = atomic_load_explicit(&g_deferred_read, memory_order_acquire);
    if (defer && g_deferred_staged - read >= DEFERRED_CAPACITY)
    {
        atomic_fetch_add_explicit(&g_deferred_dropped, 1, memory_order_relaxed);
        return;
    }
    MikuPan_TraceFrame *cpu = MikuPan_TraceCurrent();
    const uint64_t begin = cpu ? SDL_GetPerformanceCounter() : 0;
#endif
    char buf[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
#ifdef __vita__
    if (defer)
    {
        DeferredLine *line = &g_deferred[g_deferred_staged % DEFERRED_CAPACITY];
        line->tag = cpu ? cpu->tag : 0;
        line->size = (uint16_t)snprintf(line->text, sizeof(line->text), "[FFV] %s\n", buf);
        ++g_deferred_staged;
    }
    else
    {
        DiagLogSync(buf);
        if (cpu)
            cpu->flags |= MIKUPAN_TRACE_SYNC_DIAG;
    }
    if (cpu)
        MikuPan_TraceDiagnostics(begin, SDL_GetPerformanceCounter());
#else
    DiagLogSync(buf);
#endif
}

void MikuPan_DiagHeartbeat(void)
{
    atomic_fetch_add_explicit(&g_marker_seq, 1, memory_order_release);
}

static void SetMarker(const char *marker)
{
    char buf[sizeof(g_last_marker)] = {0};
    snprintf(buf, sizeof(buf), "%s", marker);
    atomic_fetch_add(&g_marker_version, 1);
    for (size_t i = 0; i < sizeof(buf); ++i)
        atomic_store(&g_last_marker[i], buf[i]);
    atomic_fetch_add(&g_marker_version, 1);
    MikuPan_DiagHeartbeat();
}

void MikuPan_DiagMarker(const char *marker)
{
    if (!marker)
        return;
    SetMarker(marker);
    MikuPan_DiagLog("marker=%s", marker);
#ifdef __vita__
    if (g_log_file)
        fflush(g_log_file);
#endif
}

void MikuPan_DiagMarkerDeferred(const char *marker)
{
    if (!marker)
        return;
    SetMarker(marker);
    MikuPan_DiagLogDeferred("marker=%s", marker);
}

void MikuPan_DiagLogMemoryAndClocks(const char *tag)
{
#ifdef __vita__
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    int rc = sceKernelGetFreeMemorySize(&info);
    int arm = scePowerGetArmClockFrequency();
    int bus = scePowerGetBusClockFrequency();
    int gpu = scePowerGetGpuClockFrequency();
    int xbar = scePowerGetGpuXbarClockFrequency();
    MikuPan_DiagLog(
        "mem[%s] rc=%d free_main=%u B (%.2f MiB) free_cdram=%u B (%.2f MiB) "
        "free_phycont=%u B (%.2f MiB) clocks=%d/%d/%d/%d MHz",
        tag ? tag : "?", rc,
        (unsigned)info.size_user, (double)info.size_user / (1024.0 * 1024.0),
        (unsigned)info.size_cdram, (double)info.size_cdram / (1024.0 * 1024.0),
        (unsigned)info.size_phycont, (double)info.size_phycont / (1024.0 * 1024.0),
        arm, bus, gpu, xbar);
#else
    MikuPan_DiagLog("mem[%s] host-build (no Vita kernel pools)", tag ? tag : "?");
#endif
}

static void ParseKeyValueLine(MikuPan_StartupConfig *cfg, char *line)
{
    char *eq = strchr(line, '=');
    if (!eq)
        return;
    *eq = '\0';
    char *k = line;
    char *v = eq + 1;
    while (*k == ' ' || *k == '\t') ++k;
    while (*v == ' ' || *v == '\t') ++v;
    size_t vl = strlen(v);
    while (vl > 0 && (v[vl - 1] == '\r' || v[vl - 1] == '\n' || v[vl - 1] == ' '))
        v[--vl] = '\0';

    if (strcmp(k, "gpu") == 0)
        cfg->use_gxm_presenter = (strcmp(v, "gxm") == 0 || strcmp(v, "presenter") == 0);
    else if (strcmp(k, "ilp32_tests") == 0)
        cfg->run_ilp32_tests = atoi(v) != 0;
    else if (strcmp(k, "ffmpeg_probe") == 0)
        cfg->run_ffmpeg_probe = atoi(v) != 0;
    else if (strcmp(k, "storage_probe") == 0)
        cfg->run_storage_probe = atoi(v) != 0;
    else if (strcmp(k, "census") == 0)
        cfg->enable_census = atoi(v) != 0;
    else if (strcmp(k, "audio") == 0)
        cfg->enable_audio = atoi(v) != 0;
    else if (strcmp(k, "frames") == 0)
        cfg->max_frames = atoi(v);
    else if (strcmp(k, "presenter_flips") == 0)
        cfg->presenter_flips = atoi(v);
    else if (strcmp(k, "frame_trace") == 0)
        cfg->frame_trace = strcmp(v, "1") == 0;
#ifdef __vita__
    else if (strcmp(k, "perf_opt_mask") == 0)
    {
        char *end;
        errno = 0;
        const unsigned long bits = strtoul(v, &end, 0);
        if (end != v && !*end && !errno && !(bits & ~0x3bfc00ul))
            cfg->finder_skip_mask = (cfg->finder_skip_mask & ~0x3bfc00u) | (unsigned int)bits;
    }
    else if (strcmp(k, "gpu_scene_markers") == 0)
        cfg->gpu_scene_markers = strcmp(v, "1") == 0;
#endif
    else if (strcmp(k, "light_pool") == 0)
    {
        char *end;
        errno = 0;
        const long workers = strtol(v, &end, 10);
        if (end != v && *end == '\0' && !errno && workers >= 0 && workers <= 2)
            cfg->light_pool_workers = (int)workers;
    }
    else if (strcmp(k, "perf_log_period") == 0)
    {
        char *end;
        errno = 0;
        const long period = strtol(v, &end, 10);
        if (end != v && *end == '\0' && !errno && period >= 0 && period <= INT_MAX)
            cfg->perf_log_period = (int)period;
    }
#ifdef __vita__
    else
    {
        static const struct { const char *key; unsigned int bit; } finder_keys[] = {
            {"hall_skip_blurpair", MIKUPAN_HALL_SKIP_BLURPAIR},
            {"finder_skip_3dclip", MIKUPAN_FINDER_SKIP_3DCLIP},
            {"finder_skip_hud", MIKUPAN_FINDER_SKIP_HUD},
            {"finder_skip_grain", MIKUPAN_FINDER_SKIP_GRAIN},
            {"finder_skip_contrast", MIKUPAN_FINDER_SKIP_CONTRAST},
            {"finder_skip_surround", MIKUPAN_FINDER_SKIP_SURROUND},
            {"finder_skip_dq", MIKUPAN_FINDER_SKIP_DQ},
            {"finder_skip_ghost", MIKUPAN_FINDER_SKIP_GHOST},
            {"finder_skip_spot2", MIKUPAN_FINDER_SKIP_SPOT2},
            {"finder_skip_sprite_cutout", MIKUPAN_FINDER_SKIP_SPRITE_CUTOUT},
        };
        for (unsigned int i = 0; i < sizeof(finder_keys) / sizeof(*finder_keys); ++i)
        {
            if (strcmp(k, finder_keys[i].key) == 0)
            {
                if (strcmp(v, "1") == 0)
                    cfg->finder_skip_mask |= finder_keys[i].bit;
                else
                    cfg->finder_skip_mask &= ~finder_keys[i].bit;
                break;
            }
        }
    }
#endif
}

void MikuPan_DiagLoadStartupConfig(MikuPan_StartupConfig *cfg, int argc, char **argv)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->perf_log_period = 300;
    cfg->light_pool_workers = 2;
#ifdef __vita__
    cfg->use_gxm_presenter = 1;
    cfg->presenter_flips = 300;
    snprintf(cfg->data_dir, sizeof(cfg->data_dir), "%s", kVitaRoot);
    snprintf(cfg->census_path, sizeof(cfg->census_path), "%s/logs/census.csv", kVitaRoot);
#else
    cfg->light_pool_workers = 0;
    cfg->use_gxm_presenter = 0;
    cfg->presenter_flips = 0;
    snprintf(cfg->data_dir, sizeof(cfg->data_dir), ".");
    snprintf(cfg->census_path, sizeof(cfg->census_path), "census.csv");
#endif
    /* Boot self-tests cost a 16 MiB card read plus the ILP32 and FFmpeg
     * checks; normal boots skip them unless run_diag.flag exists. startup.txt
     * keys below still override either way. */
    int run_diag = 0;
#ifdef __vita__
    {
        SceIoStat st;
        run_diag = (sceIoGetstat(kVitaDiagFlag, &st) >= 0) ? 1 : 0;
    }
#else
    run_diag = 1;
#endif
    cfg->run_ilp32_tests = run_diag;
    cfg->run_ffmpeg_probe = run_diag;
    cfg->run_storage_probe = run_diag;
    cfg->enable_census = 1;
#ifdef MIKUPAN_USE_GXM_BACKEND
    cfg->enable_audio = 1;
    cfg->max_frames = 0;
#else
    cfg->enable_audio = 0;
    cfg->max_frames = 60;
#endif

#ifdef __vita__
    SceUID fd = sceIoOpen(kVitaStartupTxt, SCE_O_RDONLY, 0);
    if (fd >= 0)
    {
        char text[2048];
        int n = sceIoRead(fd, text, sizeof(text) - 1);
        sceIoClose(fd);
        if (n > 0)
        {
            text[n] = '\0';
            char *p = text;
            while (*p)
            {
                char *nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                if (p[0] != '#' && p[0] != '\0')
                    ParseKeyValueLine(cfg, p);
                if (!nl) break;
                p = nl + 1;
            }
        }
    }
    cfg->frame_trace |= run_diag;
    MikuPan_SetSgLightPoolWorkers(cfg->light_pool_workers);
    MikuPan_VitaFinderSkipMask = cfg->finder_skip_mask;
    if (cfg->finder_skip_mask || cfg->gpu_scene_markers)
        MikuPan_DiagLog("finder diagnostics skip_mask=0x%02x gpu_scene_markers=%d",
                        cfg->finder_skip_mask, cfg->gpu_scene_markers);
#endif

    for (int i = 1; i < argc; ++i)
    {
        if (strcmp(argv[i], "--data") == 0 && i + 1 < argc)
            snprintf(cfg->data_dir, sizeof(cfg->data_dir), "%s", argv[++i]);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc)
            cfg->max_frames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--census") == 0 && i + 1 < argc)
        {
            cfg->enable_census = 1;
            snprintf(cfg->census_path, sizeof(cfg->census_path), "%s", argv[++i]);
        }
        else if (strcmp(argv[i], "--no-ffmpeg-probe") == 0)
            cfg->run_ffmpeg_probe = 0;
        else if (strcmp(argv[i], "--audio") == 0)
            cfg->enable_audio = 1;
    }

    MikuPan_DiagLog("startup effective: presenter=%d flips=%d diag_flag=%d ilp32=%d ffmpeg=%d storage=%d frames=%d audio=%d",
                    cfg->use_gxm_presenter, cfg->presenter_flips, run_diag, cfg->run_ilp32_tests,
                    cfg->run_ffmpeg_probe, cfg->run_storage_probe, cfg->max_frames, cfg->enable_audio);
}
