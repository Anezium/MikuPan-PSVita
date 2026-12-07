#pragma once
#include <stdint.h>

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
    char data_dir[256];
    char census_path[256];
} MikuPan_StartupConfig;

void MikuPan_DiagInit(void);
void MikuPan_VitaMigrateUserData(const char *old_root, const char *new_root);
void MikuPan_DiagShutdown(void);
void MikuPan_DiagMarker(const char *marker);
void MikuPan_DiagLog(const char *fmt, ...);
void MikuPan_DiagSetWatchdogArmed(int armed);
void MikuPan_DiagLogMemoryAndClocks(const char *tag);
void MikuPan_DiagLoadStartupConfig(MikuPan_StartupConfig *cfg, int argc, char **argv);
const char *MikuPan_DiagDataRoot(void);

#ifdef __cplusplus
}
#endif
