#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MikuPan_NullGpuStats {
    uint64_t frames;
    uint64_t draw_arrays_calls;
    uint64_t draw_elements_calls;
    uint64_t total_vertices;
    uint64_t target_switches;
    uint64_t buffer_creates;
    uint64_t buffer_uploads;
    uint64_t buffer_upload_bytes;
    uint64_t texture_creates;
    uint64_t texture_uploads;
    uint64_t read_rgba8_calls;
    uint64_t read_r8_calls;
    uint64_t depth_query_calls;
    uint64_t blit_calls;
    uint64_t copy_tex_calls;
    uint64_t last_frame_work_us;
    uint64_t game_ticks;
    uint64_t skipped_ticks;
    uint64_t tick1_counter;
    uint64_t skip_captures;
    uint64_t skip_offscreen;
    uint64_t full_speed_backoff_flips;
} MikuPan_NullGpuStats;

const MikuPan_NullGpuStats *MikuPan_NullGpuGetStats(void);
void MikuPan_NullGpuResetStats(void);
int MikuPan_NullGpuWriteCensusCsv(const char *path);

#ifdef __cplusplus
}
#endif
