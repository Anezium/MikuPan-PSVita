#pragma once
#include <stdint.h>
#ifdef __vita__
#include <psp2common/kernel/threadmgr.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MikuPan_StartupConfig {
    int use_gxm_presenter;
    int run_ilp32_tests;
    int run_ffmpeg_probe;
    int run_storage_probe;
    int enable_census;
    int enable_audio;
    int max_frames;
    int presenter_flips;
    int perf_log_period;
    int frame_trace;
    int gpu_scene_markers;
    /* Worker threads for the SG light prepass: 0, 1 or 2. */
    int light_pool_workers;
    unsigned int finder_skip_mask;
    char data_dir[256];
    char census_path[256];
} MikuPan_StartupConfig;

/* Engine-side: set how many cores may shade the light prepass. Clamped to
 * 0..2 and applied before the first colour/monochrome transition. */
void MikuPan_SetSgLightPoolWorkers(int workers);
/* Backend-side: defer GPU skinning toggle to the next MikuPan_GPUBeginFrame. */
void MikuPan_VitaRequestGpuSkinning(int enabled);

void MikuPan_DiagInit(void);
void MikuPan_VitaMigrateUserData(const char *old_root, const char *new_root);
#ifdef MIKUPAN_INSTALL_JAPANESE_TEXT
void MikuPan_VitaInstallJapaneseText(const char *root);
#endif
#ifdef MIKUPAN_INSTALL_CHINESE_TEXT
void MikuPan_VitaInstallChineseText(const char *root);
#endif
void MikuPan_DiagShutdown(void);
void MikuPan_DiagMarker(const char *marker);
void MikuPan_DiagLog(const char *fmt, ...);
#ifdef __vita__
SceUID MikuPan_DiagStartWorker(const char *name, SceKernelThreadEntry entry);
#endif
/* Frame-thread-only producer. Publish staged lines after the frame. */
void MikuPan_DiagStartDeferred(void);
void MikuPan_DiagPublishDeferred(void);
void MikuPan_DiagStopDeferred(void);
void MikuPan_DiagLogDeferred(const char *fmt, ...);
void MikuPan_DiagMarkerDeferred(const char *marker);
void MikuPan_DiagHeartbeat(void);
void MikuPan_DiagSetWatchdogArmed(int armed);
void MikuPan_DiagLogMemoryAndClocks(const char *tag);
void MikuPan_DiagLoadStartupConfig(MikuPan_StartupConfig *cfg, int argc, char **argv);
const char *MikuPan_DiagDataRoot(void);

enum {
    MIKUPAN_TRACE_BACKOFF = 1u << 0,
    MIKUPAN_TRACE_FINDER = 1u << 1,
    MIKUPAN_TRACE_VSYNC = 1u << 2,
    MIKUPAN_TRACE_UI_ONLY = 1u << 3,
    MIKUPAN_TRACE_GPU_NOTIFICATION = 1u << 4,
    MIKUPAN_TRACE_GPU_DISPLAY_BOUND = 1u << 5,
    MIKUPAN_TRACE_DISPLAY_VALID = 1u << 6,
    MIKUPAN_TRACE_DELTA_VALID = 1u << 7,
    MIKUPAN_TRACE_PERF_LOG = 1u << 8,
    MIKUPAN_TRACE_STATE_LOG = 1u << 9,
    MIKUPAN_TRACE_GATE_TIMEOUT = 1u << 10,
    MIKUPAN_TRACE_FLAG_POLL = 1u << 11,
    MIKUPAN_TRACE_SYNC_DIAG = 1u << 12,
    MIKUPAN_TRACE_ADAPTIVE = 1u << 13,
    MIKUPAN_TRACE_TITLE = 1u << 14,
    MIKUPAN_TRACE_OTA_WAIT = 1u << 15,
};

/* Main-thread fields only. Other producers publish to separate tagged lanes. */
typedef struct MikuPan_TraceFrame {
    uint64_t frame_begin, tick1_begin, tick1_end, tick2_begin, tick2_end;
    uint64_t scene_submit, submit, gate_end, diag_begin, diag_end;
    uint32_t tag;
    uint16_t flags, queue_depth;
    uint8_t ticks, interval, queued;
    uint32_t ota_wait_us; /* Uses existing tail padding. Round once at dump. */
} MikuPan_TraceFrame;

enum {
    MIKUPAN_TRACE_SCENE_DQ = 1u << 0,
    MIKUPAN_TRACE_SCENE_END_FAILED = 1u << 1,
    MIKUPAN_TRACE_SCENE_MONITORED = 1u << 2,
};

int MikuPan_TraceInit(uint64_t frequency, int scene_markers);
void MikuPan_TraceShutdown(void);
void MikuPan_TraceBegin(uint32_t frame, uint64_t now);
MikuPan_TraceFrame *MikuPan_TraceCurrent(void);
void MikuPan_TraceGpu(uint32_t tag, uint64_t observed);
uint32_t MikuPan_TraceScene(uint64_t begin, uint64_t submit,
                           uint32_t target, uint32_t draws, uint32_t flags);
void MikuPan_TraceSceneMonitored(uint32_t scene);
void MikuPan_TraceSceneObserved(uint32_t scene, uint64_t observed);
void MikuPan_TraceFinalizeScenes(void);
void MikuPan_TraceUpload(int texture, uint32_t bytes);
void MikuPan_TraceDisplay(uint32_t tag, uint64_t entry, uint64_t arm, uint64_t exit,
                          uint16_t vcount, uint16_t delta, int delta_valid);
void MikuPan_TraceDiagnostics(uint64_t begin, uint64_t end);
/* Frame thread, after presentation. Only interactive message dialogs count. */
void MikuPan_TraceOtaWait(uint64_t begin, uint64_t end);
int MikuPan_TraceDump(const char *path);
int MikuPan_TraceDumpRequested(void);
void MikuPan_TraceFinishDumpRequest(int dumped);

float MikuPan_VitaGameplayFovDegrees(void);

#ifdef __cplusplus
}
#endif
