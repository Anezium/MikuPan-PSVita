#include "vita_autotest.h"
#include "vita_diag.h"

/* Engine headers: every engine symbol lives in MIKUPAN_NAMESPACE
 * (EngineUS / EngineEU), which this translation unit defines identically
 * to the engine library, so the declarations below match the ABI exactly. */
#include "mikupan/mikupan_region.h"
#include "mikupan/mikupan_vita_finder_diag.h"
#include "typedefs.h"
#include "enums.h"
#include "main/glob.h"
#include "main/gamemain.h"
#include "mikupan/ui/mikupan_ui_cheats.h"
#include "outgame/btl_mode/btl_mode.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __vita__
static const char kAutotestCfgPath[] = "ux0:data/MikuPan/autotest.cfg";
#else
static const char kAutotestCfgPath[] = "autotest.cfg";
#endif

/* free_dat[] in data/free_dat.h has 39 entries (rooms 0..38); the free
 * mode room cursor in FreeModeMain() is capped at 38. */
#define AUTOTEST_MAX_ROOM 38
#define AUTOTEST_MAX_MISSION 4

/* dq_selftest: the probe points are placed along the active camera's look
 * direction, taken from the engine camera (SgCAMERA camera, main/glob.h,
 * whose p is the eye and i the interest point). The near probe sits inside
 * the room in front of the 10.0 near plane the renderer uses
 * (mikupan_camera.cpp); the far probe sits behind the room's geometry while
 * remaining strictly inside the 32768.0 far plane so the hardware depth test
 * (not far-plane clipping) rejects it. */
#define AUTOTEST_DQ_PROBE_NEAR 150.0f
#define AUTOTEST_DQ_PROBE_FAR 20000.0f
/* Frames after landing before the first probe is queued, and how many
 * consecutive frames the two keys are resubmitted so the asynchronous
 * 1-frame hardware ring submits, completes and caches both probes.
 *
 * The settle window must outlast the post-load fade. Landing (ingame mode
 * NOMAL) comes with SetParam(0x80, 1, 0, 0, 0, 0) + LoadUncoverBegin()
 * (ingame/ig_init.cpp), which holds the screen black for up to
 * LOAD_UNCOVER_MAX_FRAMES (90) frames and then runs SetBlackIn2(0x3c), a
 * 60-frame fade (ingame/event/ev_load.cpp). While sc_col.now_alpha != 0,
 * ScreenCtrl() (graph2d/effect_sub.cpp) draws a full-screen SetPanel2 with
 * ZMSK=0 and GS z 0xfffffff-0x10: depth test on, depth write on, window depth
 * ~0.0005. That panel overwrites the whole scene depth buffer, so a probe
 * submitted during the fade reads ~0 and both probes report occluded.
 * 90 + 60 frames is the worst case; 180 leaves a margin. */
#define AUTOTEST_DQ_SETTLE_FRAMES 180
#define AUTOTEST_DQ_PROBE_FRAMES 15
/* Value MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued() returns while
 * no completed hardware result exists (MIKUPAN_GPU_DEPTH_QUERY_PENDING in
 * mikupan/rendering/mikupan_gpu.h). */
#define AUTOTEST_DQ_PENDING (-2)
/* Depth-query key of the self test. kind 5 is above the engine's own
 * gameplay keys (MIKUPAN_POINT_DEPTH_KEY_* 0..4) so the two probes get
 * their own cache slots and never collide with a game query. */
#define AUTOTEST_DQ_KIND 5
#define AUTOTEST_DQ_OBJECT_ID 0
#define AUTOTEST_DQ_POINT_VIS 0
#define AUTOTEST_DQ_POINT_OCC 1

enum AutotestState
{
    AUTOTEST_WAIT_READY = 0, /* waiting for a stable game state        */
    AUTOTEST_WAIT_DELAY = 1, /* stable state reached, counting frames  */
    AUTOTEST_WAIT_LAND = 2,  /* warp requested, waiting for the room  */
    AUTOTEST_RUNNING = 3     /* landed (or no warp), periodic logging  */
};

typedef struct
{
    int warp;                /* non-zero when warp_mission/warp_room/battle */
    int warp_mission;        /* 0=Prologue .. 4=Night 4                    */
    int warp_room;           /* free-mode room index 0..38                 */
    int warp_battle;         /* -1=off, 0..19=Battle Mode stage            */
    int warp_delay_frames;   /* frames to wait once the game is stable     */
    int give_camera;         /* grant Camera Obscura + film after landing */
    int log_state;           /* emit periodic [AUTOTEST] state lines      */
    int log_interval_frames; /* state log period                           */
    int dq_selftest;         /* deterministic depth-query self test        */
    int trace_done_after_frames; /* running frames before a trace checkpoint */
} AutotestConfig;

static AutotestConfig g_autotest_cfg;
static int g_autotest_active = 0;
static int g_autotest_state = AUTOTEST_WAIT_READY;
static int g_autotest_delay_counter = 0;
static int g_autotest_log_counter = 0;
static int g_autotest_frames = 0;
static int g_autotest_saw_warp_room = 0;
static int g_autotest_running_frames = 0;
static bool g_autotest_trace_done = false;
/* dq_selftest state (16 bytes). g_autotest_dq_frames counts the frames
 * elapsed since the player landed and therefore drives the probe window.
 * g_autotest_dq_logged is set as soon as a result line was emitted, so the
 * self test runs at most once per launch. */
static int g_autotest_dq_vis = AUTOTEST_DQ_PENDING;
static int g_autotest_dq_occ = AUTOTEST_DQ_PENDING;
static int g_autotest_dq_frames = 0;
static int g_autotest_dq_logged = 0;

MIKUPAN_NAMESPACE_BEGIN

/* Declared in mikupan/rendering/mikupan_gpu.h. Repeated here because that
 * header pulls in the SDL3 GPU types, which the Vita platform layer does
 * not compile against; the declaration matches the engine ABI exactly
 * (same namespace, C++ linkage). */
int MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued(int kind,
                                                       int object_id,
                                                       int point_index,
                                                       const float world_pos[4],
                                                       float screen_x,
                                                       float screen_y);

/* Declared in ingame/event/ev_load.h (data/msn_start_room.h); declared
 * locally to keep this translation unit's engine includes minimal. */
extern u_char msn_start_room[];

static void AutotestParseLine(const char *key, const char *value)
{
    AutotestConfig *cfg = &g_autotest_cfg;
    int number = atoi(value);

    if (strcmp(key, "warp_mission") == 0)
    {
        if (number < 0 || number > AUTOTEST_MAX_MISSION)
        {
            MikuPan_DiagLog("[AUTOTEST] warp_mission=%d out of range, clamped", number);
            if (number < 0)
                number = 0;
            if (number > AUTOTEST_MAX_MISSION)
                number = AUTOTEST_MAX_MISSION;
        }
        cfg->warp_mission = number;
        cfg->warp = 1;
    }
    else if (strcmp(key, "warp_room") == 0)
    {
        if (number < 0 || number > AUTOTEST_MAX_ROOM)
        {
            MikuPan_DiagLog("[AUTOTEST] warp_room=%d out of range, clamped", number);
            if (number < 0)
                number = 0;
            if (number > AUTOTEST_MAX_ROOM)
                number = AUTOTEST_MAX_ROOM;
        }
        cfg->warp_room = number;
        cfg->warp = 1;
        g_autotest_saw_warp_room = 1;
    }
    else if (strcmp(key, "warp_delay_frames") == 0)
    {
        if (number < 0)
            number = 0;
        cfg->warp_delay_frames = number;
    }
    else if (strcmp(key, "give_camera") == 0)
    {
        cfg->give_camera = (number != 0);
    }
    else if (strcmp(key, "log_state") == 0)
    {
        cfg->log_state = (number != 0);
    }
    else if (strcmp(key, "log_interval_frames") == 0)
    {
        if (number < 1)
            number = 1;
        cfg->log_interval_frames = number;
    }
    else if (strcmp(key, "warp_battle") == 0)
    {
        if (number < 0)
            number = 0;
        if (number > 19)
            number = 19;
        cfg->warp_battle = number;
        cfg->warp = 1;
    }
    else if (strcmp(key, "dq_selftest") == 0)
    {
        cfg->dq_selftest = (number != 0);
    }
    else if (strcmp(key, "trace_done_after_frames") == 0)
    {
        cfg->trace_done_after_frames = number > 0 ? number : 0;
    }
    else
    {
        MikuPan_DiagLog("[AUTOTEST] unknown key '%s' ignored", key);
    }
}

/* True once the game reached a state the FREE MODE warp can safely start
 * from: the title screen (fresh launch) or normal in-game play. */
static int AutotestGameStable(void)
{
    if (sys_wrk.game_mode == GAME_MODE_OUTGAME &&
        outgame_wrk.mode == OUTGAME_MODE_TITLE)
    {
        return 1;
    }

    if (sys_wrk.game_mode == GAME_MODE_INGAME &&
        ingame_wrk.mode == INGAME_MODE_NOMAL)
    {
        return 1;
    }

    return 0;
}

/* True once the warp landed and the player is actually playing. */
static int AutotestInGameNormal(void)
{
    return sys_wrk.game_mode == GAME_MODE_INGAME &&
           ingame_wrk.mode == INGAME_MODE_NOMAL;
}

/* Mirrors FreeModeMain()'s START branch (outgame/btl_mode/btl_menu.cpp):
 * the engine's own debug warp entry, reusing the FREE MODE load path
 * (MissionTitleLoad -> FreeModeRoomNo/FreeModePosSet). */
static void AutotestTriggerWarp(void)
{
    if (g_autotest_cfg.warp_battle >= 0)
    {
        btl_wrk.stage_no = (u_char) g_autotest_cfg.warp_battle;
        ingame_wrk.game = 1; /* INGAME_GAME_BATTLE */
        sys_wrk.load = 0;
        GameModeChange(GMC_OUT_MENU_IN);
        return;
    }

    btl_wrk.csr[1] = (u_char) g_autotest_cfg.warp_mission;
    btl_wrk.csr[2] = (u_char) g_autotest_cfg.warp_room;
    ingame_wrk.game = INGAME_GAME_FREE;
    ingame_wrk.msn_no = (u_char) g_autotest_cfg.warp_mission;
    sys_wrk.load = 0;

    GameModeChange(GMC_OUT_MENU_IN);
}

/* Grant the Camera Obscura plus a stack of film (items 1..4) so photo
 * capture works in test rooms; mirrors the debug cheat helpers. */
static void AutotestGiveCamera(void)
{
    MikuPan_CheatUnlockCameraMenu();
    MikuPan_CheatSetInventoryItem(1, 30);
    MikuPan_CheatSetInventoryItem(2, 30);
    MikuPan_CheatSetInventoryItem(3, 30);
    MikuPan_CheatSetInventoryItem(4, 30);

    if (plyr_wrk.film_no < 1 || plyr_wrk.film_no > 4)
    {
        plyr_wrk.film_no = 1;
    }
}

static void AutotestLogState(void)
{
    if (MikuPan_TraceFrame *trace = MikuPan_TraceCurrent())
        trace->flags |= MIKUPAN_TRACE_STATE_LOG;
    MikuPan_DiagLogDeferred(
        "[AUTOTEST] state frame=%d mode=%u msn=%u room=%u "
        "pos=(%d,%d,%d) finder=%d",
        (int) g_autotest_frames,
        (unsigned) ingame_wrk.mode,
        (unsigned) ingame_wrk.msn_no,
        (unsigned) map_wrk.now_room,
        (int) plyr_wrk.move_box.pos[0],
        (int) plyr_wrk.move_box.pos[1],
        (int) plyr_wrk.move_box.pos[2],
        plyr_wrk.mode == PMODE_FINDER ? 1 : 0);
}

/* Deterministic Camera Obscura hardware depth-query self test.
 *
 * Two world points are anchored to the active render camera along its look
 * direction and queued on every frame of the probe window. Each point uses
 * its own depth-query key, so the asynchronous visibility ring submits both,
 * completes them a frame later and caches both verdicts independently:
 *   vis_probe = camera.p + dir * 150     open space, expected visible (1)
 *   occ_probe = camera.p + dir * 50000   past the room, expected occluded (0)
 * The queued call returns AUTOTEST_DQ_PENDING until a completed hardware
 * result is cached, so the return value doubles as the completion poll. */
static void AutotestDepthQueryProbe(void)
{
#ifdef MIKUPAN_USE_GXM_BACKEND
    float dir[3];
    float vis[4];
    float occ[4];
    float length;

    dir[0] = camera.i[0] - camera.p[0];
    dir[1] = camera.i[1] - camera.p[1];
    dir[2] = camera.i[2] - camera.p[2];
    length = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (length < 1.0f)
    {
        /* Degenerate camera (interest point on the eye): skip this frame so
         * the probe window keeps counting instead of probing nothing. */
        return;
    }

    dir[0] /= length;
    dir[1] /= length;
    dir[2] /= length;

    vis[0] = camera.p[0] + dir[0] * AUTOTEST_DQ_PROBE_NEAR;
    vis[1] = camera.p[1] + dir[1] * AUTOTEST_DQ_PROBE_NEAR;
    vis[2] = camera.p[2] + dir[2] * AUTOTEST_DQ_PROBE_NEAR;
    vis[3] = 1.0f;

    occ[0] = camera.p[0] + dir[0] * AUTOTEST_DQ_PROBE_FAR;
    occ[1] = camera.p[1] + dir[1] * AUTOTEST_DQ_PROBE_FAR;
    occ[2] = camera.p[2] + dir[2] * AUTOTEST_DQ_PROBE_FAR;
    occ[3] = 1.0f;

    /* The GXM ring re-projects the world point at submit time, so the screen
     * hint is unused there; 0,0 keeps the call signature honest. */
    g_autotest_dq_vis = MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued(
        AUTOTEST_DQ_KIND, AUTOTEST_DQ_OBJECT_ID, AUTOTEST_DQ_POINT_VIS,
        vis, 0.0f, 0.0f);
    g_autotest_dq_occ = MikuPan_GPUDepthQueryPointVisibleWorldScreenQueued(
        AUTOTEST_DQ_KIND, AUTOTEST_DQ_OBJECT_ID, AUTOTEST_DQ_POINT_OCC,
        occ, 0.0f, 0.0f);
#endif
}

/* Drives the dq_selftest window once the player landed and reports the
 * outcome exactly once per launch. */
static void AutotestDepthQuerySelftest(void)
{
    if (g_autotest_dq_logged != 0)
    {
        return;
    }

    if (g_autotest_dq_frames < AUTOTEST_DQ_SETTLE_FRAMES)
    {
        g_autotest_dq_frames++;
        return;
    }

    if (g_autotest_dq_frames >=
        AUTOTEST_DQ_SETTLE_FRAMES + AUTOTEST_DQ_PROBE_FRAMES)
    {
        /* The window closed without two completed hardware results. */
        g_autotest_dq_logged = 1;
        MikuPan_DiagLogDeferred("[AUTOTEST] dq_selftest pending vis=%d occ=%d "
                        "after %d frames",
                        g_autotest_dq_vis, g_autotest_dq_occ,
                        g_autotest_dq_frames - AUTOTEST_DQ_SETTLE_FRAMES);
        return;
    }

    g_autotest_dq_frames++;
    AutotestDepthQueryProbe();

    if (g_autotest_dq_vis != AUTOTEST_DQ_PENDING &&
        g_autotest_dq_occ != AUTOTEST_DQ_PENDING)
    {
        g_autotest_dq_logged = 1;
        MikuPan_DiagLogDeferred("[AUTOTEST] dq_selftest vis=%d occ=%d",
                        g_autotest_dq_vis, g_autotest_dq_occ);
    }
}

static void AutotestFrameUpdate(void)
{
    switch (g_autotest_state)
    {
    case AUTOTEST_WAIT_READY:
        if (AutotestGameStable())
        {
            MikuPan_DiagLogDeferred("[AUTOTEST] game ready after %d frames (mode=%s)",
                            g_autotest_frames,
                            sys_wrk.game_mode == GAME_MODE_OUTGAME
                                ? "title"
                                : "ingame");
            g_autotest_state = AUTOTEST_WAIT_DELAY;
            g_autotest_delay_counter = 0;
        }
    break;

    case AUTOTEST_WAIT_DELAY:
        if (g_autotest_cfg.warp == 0)
        {
            /* No warp requested: wait for normal play for give_camera. */
            if (AutotestInGameNormal())
            {
                if (g_autotest_cfg.give_camera != 0)
                {
                    AutotestGiveCamera();
                }
                MikuPan_DiagLogDeferred("[AUTOTEST] ready msn=%u room=%u frame=%d",
                                (unsigned) ingame_wrk.msn_no,
                                (unsigned) map_wrk.now_room,
                                g_autotest_frames);
                g_autotest_state = AUTOTEST_RUNNING;
            }
            break;
        }

        if (g_autotest_delay_counter < g_autotest_cfg.warp_delay_frames)
        {
            g_autotest_delay_counter++;
            break;
        }

        AutotestTriggerWarp();
        MikuPan_DiagLogDeferred("[AUTOTEST] warp start msn=%d room=%d frame=%d",
                        g_autotest_cfg.warp_mission,
                        g_autotest_cfg.warp_room, g_autotest_frames);
        g_autotest_state = AUTOTEST_WAIT_LAND;
    break;

    case AUTOTEST_WAIT_LAND:
        if (AutotestInGameNormal())
        {
            if (g_autotest_cfg.give_camera != 0)
            {
                AutotestGiveCamera();
            }
            MikuPan_DiagLogDeferred("[AUTOTEST] warp complete msn=%d room=%u frame=%d",
                            g_autotest_cfg.warp_mission,
                            (unsigned) map_wrk.now_room,
                            g_autotest_frames);
            g_autotest_state = AUTOTEST_RUNNING;
            g_autotest_log_counter = 0;
        }
    break;

    case AUTOTEST_RUNNING:
        if (g_autotest_cfg.log_state != 0)
        {
            g_autotest_log_counter++;
            if (g_autotest_log_counter >= g_autotest_cfg.log_interval_frames)
            {
                g_autotest_log_counter = 0;
                AutotestLogState();
            }
        }
        if (g_autotest_cfg.dq_selftest != 0)
        {
            AutotestDepthQuerySelftest();
        }
        if (g_autotest_cfg.trace_done_after_frames > 0 &&
            ++g_autotest_running_frames == g_autotest_cfg.trace_done_after_frames)
        {
            g_autotest_trace_done = true;
            g_autotest_cfg.trace_done_after_frames = 0;
        }
    break;
    }
}

MIKUPAN_NAMESPACE_END

void MikuPan_AutotestInit(void)
{
    g_autotest_active = 0;
    g_autotest_state = AUTOTEST_WAIT_READY;
    g_autotest_delay_counter = 0;
    g_autotest_log_counter = 0;
    g_autotest_frames = 0;
    g_autotest_saw_warp_room = 0;
    g_autotest_running_frames = 0;
    g_autotest_trace_done = false;
    g_autotest_dq_vis = AUTOTEST_DQ_PENDING;
    g_autotest_dq_occ = AUTOTEST_DQ_PENDING;
    g_autotest_dq_frames = 0;
    g_autotest_dq_logged = 0;
    memset(&g_autotest_cfg, 0, sizeof(g_autotest_cfg));
    g_autotest_cfg.warp_battle = -1;
    g_autotest_cfg.log_interval_frames = 60;

    FILE *file = fopen(kAutotestCfgPath, "rb");
    if (file == NULL)
    {
        /* No config: autotest stays fully inert. */
        return;
    }

    char line[256];
    while (fgets(line, sizeof(line), file) != NULL)
    {
        char *eq = strchr(line, '=');
        if (eq == NULL)
        {
            continue;
        }

        *eq = '\0';
        char *key = line;
        char *value = eq + 1;

        while (*key == ' ' || *key == '\t')
        {
            key++;
        }

        size_t length = strlen(value);
        while (length > 0 && (value[length - 1] == '\n' ||
                              value[length - 1] == '\r' ||
                              value[length - 1] == ' '))
        {
            value[--length] = '\0';
        }

        if (key[0] != '\0' && key[0] != '#')
        {
            MIKUPAN_NAMESPACE::AutotestParseLine(key, value);
        }
    }

    fclose(file);

    if (g_autotest_cfg.warp != 0 && g_autotest_saw_warp_room == 0)
    {
        /* warp_mission without warp_room: start in the mission's own
         * start room when it has a free_dat entry, else room 0. */
        int start_room = MIKUPAN_NAMESPACE::msn_start_room
            [g_autotest_cfg.warp_mission];

        if (start_room > AUTOTEST_MAX_ROOM)
        {
            start_room = 0;
        }
        g_autotest_cfg.warp_room = start_room;
    }

    g_autotest_active = 1;

    MikuPan_DiagLog(
        "[AUTOTEST] config loaded: warp=%d msn=%d room=%d delay=%d "
        "give_camera=%d log_state=%d interval=%d dq_selftest=%d",
        g_autotest_cfg.warp, g_autotest_cfg.warp_mission,
        g_autotest_cfg.warp_room, g_autotest_cfg.warp_delay_frames,
        g_autotest_cfg.give_camera, g_autotest_cfg.log_state,
        g_autotest_cfg.log_interval_frames, g_autotest_cfg.dq_selftest);
}

int MikuPan_AutotestActive(void)
{
    return g_autotest_active;
}

int MikuPan_AutotestWantsTrace(void)
{
    return g_autotest_active && g_autotest_cfg.trace_done_after_frames > 0;
}

int MikuPan_AutotestTakeTraceDone(void)
{
    const bool done = g_autotest_trace_done;
    g_autotest_trace_done = false;
    return done;
}

#ifdef __vita__
int MikuPan_VitaFinderUp(void)
{
    using namespace MIKUPAN_NAMESPACE;
    return sys_wrk.game_mode == GAME_MODE_INGAME && plyr_wrk.mode == PMODE_FINDER;
}

float MikuPan_VitaGameplayFovDegrees(void)
{
    using namespace MIKUPAN_NAMESPACE;
    return sys_wrk.game_mode == GAME_MODE_INGAME ? camera.fov * (180.0f / 3.14159265358979323846f) : 0.0f;
}
#endif

void MikuPan_AutotestFrame(void)
{
    if (g_autotest_active == 0)
    {
        return;
    }

    g_autotest_frames++;

    MIKUPAN_NAMESPACE::AutotestFrameUpdate();
}
