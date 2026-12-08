/* Opt-in autotest & multi-room warp hook for the PS Vita port.
 *
 * The hook is 100% inert while ux0:data/MikuPan/autotest.cfg does not exist:
 * MikuPan_AutotestInit() performs a single failed file open at boot and
 * MikuPan_AutotestFrame() returns on the first branch, so normal gameplay
 * is completely unchanged.
 *
 * When the config file exists it is parsed once at startup (simple
 * key=value lines) and drives a small per-frame state machine:
 *   warp_mission=<0..4>       0=Prologue, 1=Night 1, 2=Night 2,
 *                             3=Night 3, 4=Night 4 (ingame_wrk.msn_no)
 *   warp_room=<0..38>         free-mode room warp index (btl_wrk.csr[2],
 *                             positions from data/free_dat.h)
 *   warp_delay_frames=<N>     wait until the game reaches a stable state
 *                             (title screen or in-game), then N frames
 *                             before triggering the warp
 *   give_camera=<0|1>         grant the Camera Obscura (item 9) plus
 *                             Type-14 film once the test room is loaded
 *   log_state=<0|1>           periodic [AUTOTEST] state lines in boot.log
 *   log_interval_frames=<N>  state log period (default 60 frames)
 *   trace_done_after_frames=<N> enable frame tracing and dump a checkpoint
 *                             after N running frames (default 0, off)
 *   dq_selftest=<0|1>         deterministic hardware depth-query self test
 *                             (default 0). Once the player has landed and
 *                             the warp settled, two probe points are
 *                             anchored to the active camera and fed to the
 *                             async visibility ring for 15 frames:
 *                               A = camera position + forward * 150
 *                                   (open space in front of the near
 *                                   plane, expected visible)
 *                               B = camera position + forward * 20000
 *                                   (behind room walls, strictly inside the
 *                                   32768 far plane so GPU depth rejects it)
 *                             Both probes are queued with their own
 *                             depth-query key so the ring caches them
 *                             independently, and the outcome is reported
 *                             once as:
 *                               [AUTOTEST] dq_selftest vis=%d occ=%d
 *                             GXM backend only; every other backend
 *                             ignores the key.
 *
 * The warp reuses the engine's own debug FREE MODE entry
 * (outgame/btl_mode/btl_menu.cpp FreeModeMain -> INGAME_GAME_FREE) so no
 * new engine-side warp path is introduced.
 */
#ifndef VITA_AUTOTEST_H
#define VITA_AUTOTEST_H

#ifdef __cplusplus
extern "C" {
#endif

/* Parses ux0:data/MikuPan/autotest.cfg once at startup. Fully inert when
 * the file does not exist. */
void MikuPan_AutotestInit(void);

/* Per-frame autotest state machine; call once per engine frame. Returns
 * immediately when no autotest config was loaded. */
void MikuPan_AutotestFrame(void);

/* Non-zero when an autotest config was loaded this session. */
int MikuPan_AutotestActive(void);

/* Query the checkpoint opt-in before entering the frame loop. */
int MikuPan_AutotestWantsTrace(void);
/* Completion is a one-shot trace checkpoint, not a game exit. */
int MikuPan_AutotestTakeTraceDone(void);

#ifdef __cplusplus
}
#endif

#endif /* VITA_AUTOTEST_H */
