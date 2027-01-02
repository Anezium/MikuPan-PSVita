#include "mikupan/mikupan_lot4_diag.h"
#include "mikupan/mikupan_region.h"
#include "typedefs.h"
#include "common.h"
#include "enums.h"
#include "main.h"
#include <string.h>
#include "main/glob.h"
#include "ingame/photo/pht_make.h"
#include "main/gamemain.h"
#include "outgame/title.h"
#include "os/system.h"
#include "os/eeiop/eeiop.h"
#include "os/eeiop/eese.h"
#include "graphics/mov/movie.h"
#include "graphics/graph2d/tim2_new.h"
#include "graphics/graph2d/g2d_main.h"
#include "graphics/graph3d/sgdma.h"
#include "graphics/graph3d/gra3d.h"
#ifdef __vita__
#include "graphics/graph3d/sg_skinpool.h"
#endif
#include "os/eeiop/adpcm/ea_cmd.h"
#include "os/eeiop/adpcm/ea_ctrl.h"
#include "mikupan/rendering/mikupan_baked_texture.h"
#include "mikupan/rendering/mikupan_renderer.h"
#include "mikupan/rendering/mikupan_font_textures.h"

#define SDL_MAIN_USE_CALLBACKS 1  /* use the callbacks instead of main() */
#include "iop/adpcm/iopadpcm.h"
#include "iop/iopmain.h"
#include "mikupan/io/mikupan_controller.h"
#include "mikupan/io/mikupan_finder_gyro.h"
#include "mikupan/io/mikupan_file_c.h"
#include "mikupan/io/mikupan_undub.h"
#include "spdlog/spdlog.h"
#include "mikupan/ui/mikupan_rml_data_setup.h"
#include "mikupan/ui/mikupan_ui.h"
#include "os/eeiop/se_cmd.h"
#include "mikupan/rendering/mikupan_gpu.h"
#ifdef MIKUPAN_USE_GXM_BACKEND
#include "mikupan/gameplay/mikupan_photo_capture.h"
#endif
#ifdef __vita__
#include "graphics/scene/scene.h"
#include "ingame/event/ev_main.h"
#include "ingame/map/furn_ctl.h"
#include "ingame/menu/pause.h"
#include "mikupan/mikupan_config.h"
#include "mikupan/ui/mikupan_rml_options.h"
#include "mikupan/ui/mikupan_rml_save_load.h"
#include "mikupan/ui/mikupan_rml_save_point.h"
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <mikupan/mikupan_memory.h>
#include <sce/libpad.h>
#include <mikupan/mikupan_framelimiter.h>


MIKUPAN_NAMESPACE_BEGIN

#ifdef __vita__
// Unlike backend draw suppression, this stays set during capture pass-through.
bool mikupan_hidden_game_tick = false;
#endif

static int mikupan_game_initialized = 0;
static int mikupan_missing_data_prompted = 0;
static char mikupan_missing_data_file[256] = "";
MikuPan_FrameLimiter frame_limiter;

static int MikuPan_TryInitializeGame(void)
{
    char missing_file[sizeof(mikupan_missing_data_file)] = "";

    if (mikupan_game_initialized)
    {
        return 1;
    }

    if (!MikuPan_PrepareGameData(missing_file, sizeof(missing_file)))
    {
        if (strcmp(mikupan_missing_data_file, missing_file) != 0)
        {
            strncpy(mikupan_missing_data_file, missing_file,
                    sizeof(mikupan_missing_data_file) - 1);
            mikupan_missing_data_file[sizeof(mikupan_missing_data_file) - 1] =
                '\0';
            mikupan_missing_data_prompted = 0;
        }

        /// The data setup screen asks for the files. The system dialog is all
        /// that is left when RmlUi could not load it.
        if (!mikupan_missing_data_prompted
            && !MikuPan_RmlDataSetupIsAvailable())
        {
            MikuPan_RequestDataFolderSelection(mikupan_missing_data_file);
            mikupan_missing_data_prompted = 1;
        }

        return 0;
    }

    mikupan_missing_data_file[0] = '\0';
    mikupan_missing_data_prompted = 0;

    /// Before anything reads the archive: the undub serves its own.
    MikuPan_Undub_Activate();

    /// Model and 2D textures come from the texture pack, baked from the
    /// user's data on first launch.
    if (!MikuPan_BakedTexture_Prepare())
    {
        /// Nothing has read the undub's archive but the bake, so the game
        /// can still start without it rather than stop at the error.
        if (MikuPan_BakedTexture_GetState() == MIKUPAN_BAKE_FAILED
            && MikuPan_Undub_IsActive())
        {
            spdlog::error("Undub texture bake failed: {}",
                          MikuPan_BakedTexture_GetError());
#ifdef __vita__
            /// PS Vita cannot bake: the pack comes from desktop MikuPan.
            MikuPan_Undub_Deactivate(
                "IMG_TEX_EU_UNDUB.BIN is missing or was baked from other "
                "data. Bake it with desktop MikuPan from the same game data "
                "and Japanese disc, and copy it to ux0:data/MikuPan/. The "
                "undub is off.");
#else
            MikuPan_Undub_Deactivate(
                "Miku's original model could not be prepared, so the "
                "undub is off.");
#endif
            MikuPan_BakedTexture_Shutdown();
        }

        return 0;
    }

    MikuPanFonts::Prepare();
#ifdef BUILD_EU_VERSION
    MikuPan_PrepareJapaneseText();
#endif

    /// GAME LOGIC ///
    InitSystem();
    InitGameFirst();
    mikupan_game_initialized = 1;
    return 1;
}

SDL_AppResult SDL_AppInit(void **appstate, int argc, char *argv[])
{
    SDL_AppResult result = MikuPan_Init();
    if (result != SDL_APP_CONTINUE)
    {
        return result;
    }

    MikuPan_InitPs2Memory();

    MikuPan_TryInitializeGame();

    MikuPan_FrameLimiter_Init(&frame_limiter, 60.0f);

    return result;
}

SDL_AppResult SDL_AppEvent(void *appstate, SDL_Event *event)
{
#ifdef MIKUPAN_USE_GXM_BACKEND
    if (event->type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
        event->type == SDL_EVENT_WINDOW_FOCUS_LOST)
        MikuPan_ServiceAlbumExport(ALBUM_EXPORT_BACKGROUND);
#endif
    if (event->type == SDL_EVENT_QUIT)
    {
        return SDL_APP_SUCCESS;  /* end the program, reporting success to the OS. */
    }

    if (event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
    {
        MikuPan_UpdateWindowSize(event->window.data1, event->window.data2);
    }

    if (event->type == SDL_EVENT_GAMEPAD_REMOVED)
    {
        scePadPortOpen(0, 0 ,0);
    }

    if (event->type == SDL_EVENT_GAMEPAD_ADDED)
    {
        scePadPortOpen(0, 0 ,0);
    }

    MikuPan_ControllerProcessEvent(event);
    MikuPan_ProcessEventUi(event);

    return SDL_APP_CONTINUE;
}

#ifdef __vita__
static int MikuPan_PacingKey()
{
    // Room numbers are bytes. Isolate backoff and late display callbacks
    // even before SceneDraw selects the active slot, and across room loads.
    return ev_wrk.movie_on == 4 ? 0x100 : room_wrk.room_no;
}
#endif

static bool MikuPan_FullSpeedEligible(void)
{
#ifdef __vita__
    const int mode = mikupan_configuration.renderer.frame_rate_mode;
    // Voiced cutscenes cannot drop into 50% single-tick backoff without
    // losing audio sync; passing enabled=false also clears prior room backoff.
    const bool backoff = MikuPan_GPUFullSpeedInBackoff(
        mode == MIKUPAN_FRAME_FULL_30 && ev_wrk.movie_on != 4, MikuPan_PacingKey());
    if (mode == MIKUPAN_FRAME_VARIABLE || backoff || !mikupan_game_initialized ||
        sys_wrk.game_mode != GAME_MODE_INGAME || sys_wrk.reset != 0 ||
        movie_wrk.play_event_sta != 0 ||
        pause_wrk.mode != PAUSE_MODE_NO_REQ ||
        photo_wrk.mode != PHOTO_MODE_NO_REQ || pic_save_flag != 0 ||
        MikuPan_RmlOptionsIsOpen() || MikuPan_RmlSaveLoadIsOpen() ||
        MikuPan_RmlSavePointIsOpen() || MikuPan_RmlDataSetupIsOpen())
    {
        return false;
    }

    switch (ev_wrk.movie_on)
    {
    case 0:
        if ((ingame_wrk.stts & INGAME_STTS_DSP3D_OFF) && furn_disp_flg != 1)
            return false;
        break;
    case 1:
    case 2: // Keep the gameplay fade paced until SceneFadeOut holds black.
        if (ingame_wrk.stts & INGAME_STTS_DSP3D_OFF)
            return false;
        break;
    case 4: // EventSceneCtrl replaces gra3dDraw with SceneDraw.
        return ingame_wrk.mode == INGAME_MODE_EVENT || ingame_wrk.mode == INGAME_MODE_SPECIAL_EVENT;
    default: // MPEG fade/playback or scene reload.
        return false;
    }

    switch (ingame_wrk.mode)
    {
    case INGAME_MODE_NOMAL:
    case INGAME_MODE_EVENT:
    case INGAME_MODE_SPECIAL_EVENT:
    case INGAME_MODE_AREA_MOVE:
    case INGAME_MODE_GET_ITEM:
    case INGAME_MODE_WANDER_SOUL:
    case INGAME_MODE_GHOST_DEAD:
    case INGAME_MODE_SGST_DISP:
        return true;
    }
#endif
    return false;
}

static void MikuPan_RunGameTick(void)
{
    if (!SoftResetChk())
    {
        if (!PlayMpegEvent())
        {
            EiMain();
            GameMain();
#ifdef MIKUPAN_VITA_LOT4_DIAG
            Lot4::Scope tail4(Lot4::Tail);
#endif
            CheckDMATrans();
            sceGsSyncPath(0, 0);
            vfunc();
            DrawAll2DMes_P2();
            FlushModel(1);
            ClearTextureCache();
            SeCtrlMain();
        }
        else
        {
            /// Empty the packets for 2D stuff otherwise it crashes
            DrawAll2DMes_P2();
        }
    }
    else
    {
        InitGameFirst();
    }
}

SDL_AppResult SDL_AppIterate(void *appstate)
{
#ifdef MIKUPAN_USE_GXM_BACKEND
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_POLL);
#endif
    MikuPan_ServiceMissingDataFolderDialog();
    MikuPan_ServiceDataSourceBrowser();
    MikuPan_Undub_ServiceBrowser();

    MikuPan_Clear();
#ifndef __vita__
    MikuPan_BeginRenderedTick();
#endif
    MikuPan_StartFrameUi();
    MikuPan_LegacyMouseBeginFrame();
#ifndef __vita__
    MikuPan_FinderGyroBeginFrame();
#endif

    if (!mikupan_game_initialized && !MikuPan_TryInitializeGame())
    {
#ifdef __vita__
        MikuPan_BeginRenderedTick();
        MikuPan_FinderGyroBeginFrame();
#endif
        if (MikuPan_BakedTexture_GetState() == MIKUPAN_BAKE_RUNNING
            || MikuPan_BakedTexture_GetState() == MIKUPAN_BAKE_FAILED)
        {
            MikuPan_DrawTextureBakeUi();
        }
        else
        {
            MikuPan_RmlDataSetupShow();
        }

#ifdef __vita__
        MikuPan_GPUAdaptiveTick(0, 0);
#endif
        MikuPan_GPUSetPresentInterval(1);
        MikuPan_EndFrame();
        MikuPan_FrameLimiter_Wait(&frame_limiter);
        return SDL_APP_CONTINUE;
    }

    const bool eligible = MikuPan_FullSpeedEligible();
#ifdef __vita__
    const bool adaptive = mikupan_configuration.renderer.frame_rate_mode == MIKUPAN_FRAME_ADAPTIVE_60;
    // An overlap snapshots this tick's scene at IG32. Present its source once
    // at interval 1 without spending any owed adaptive catch-up tick.
    const bool hold_overlap = eligible && ev_wrk.movie_on == 4 && SceneNeedsOverlapCapture();
    // Always inform the scheduler when leaving gameplay, even on a mode switch.
    const int adaptive_req = adaptive && eligible ? (hold_overlap ? 2 : 1) : 0;
    const bool extra = MikuPan_GPUAdaptiveTick(adaptive_req, MikuPan_PacingKey());
    const bool two = !hold_overlap && (adaptive ? extra : eligible);
#else
    const bool adaptive = false;
    const bool two = eligible;
#endif
    uint64_t tick1 = 0;
    if (two)
    {
#ifdef __vita__
        mikupan_hidden_game_tick = true;
#endif
        MikuPan_GPUSetSkipDraw(1);
        const uint64_t start = SDL_GetPerformanceCounter();
        MikuPan_FinderGyroBeginFrame();
        MikuPan_RunGameTick();
        MikuPan_RendererDiscardSkippedTick();
        tick1 = SDL_GetPerformanceCounter() - start;
        MikuPan_GPUSetSkipDraw(0);
#ifdef __vita__
        mikupan_hidden_game_tick = false;
#endif
    }

#ifdef __vita__
    MikuPan_BeginRenderedTick();
    MikuPan_FinderGyroBeginFrame();
#endif
    MikuPan_RunGameTick();

    /* Resolve finder mouse-look capture once per frame. Runs unconditionally so
     * the cursor is released whenever this frame did not request aiming (movie,
     * menu, soft reset, etc.). */
    MikuPan_FinderMouseUpdate();

    MikuPan_GPURecordGameTicks(two ? 2 : 1, tick1);
    MikuPan_GPUSetPresentInterval(two && !adaptive ? 2 : 1);
    MikuPan_EndFrame();

    MikuPan_FrameLimiter_Wait(&frame_limiter);

    return SDL_APP_CONTINUE;
}

void SDL_AppQuit(void *appstate, SDL_AppResult result)
{
#ifdef MIKUPAN_USE_GXM_BACKEND
    MikuPan_ServiceAlbumExport(ALBUM_EXPORT_FINISH);
    MikuPan_FinishPhotoCompression();
#endif
#ifdef __vita__
    MikuPanSkinPool::Shutdown();
#endif
    if (mikupan_game_initialized)
    {
        IopShutDown();
    }

    if (result == SDL_APP_SUCCESS)
    {
        MikuPan_ShutDownUi();
    }

    MikuPan_BakedTexture_Shutdown();
    MikuPan_Shutdown();
}

void InitGameFirst()
{
    sys_wrk.reset = 0;
    gra3dInitFirst();
    gra2dInitBG();
    PhotoMakeSaveInit();
    MovieInitWrk();
    realtime_scene_flg = 0;
    sys_wrk.game_mode = GAME_MODE_INIT;
    outgame_wrk.mode = OUTGAME_MODE_INIT;
    outgame_wrk.mode_next = OUTGAME_MODE_TITLE;
    memset(&ingame_wrk, 0, sizeof(INGAME_WRK));
    sys_wrk.sreset_ng = 0;
    opening_movie_type = 0;
}

void CallSoftReset()
{
    int lcount = 0;

    SeStopAll();
    InitSe();
    SetIopCmdSm(IC_SE_INIT, 0, 0, 0);
    EAdpcmCmdStop(0, 0, 0);

    sys_wrk.reset = 0;

    SetSysBackColor(0, 0, 0);

    scene_bg_color = 0;

    while (1)
    {
        EiMain();

        if (EAGetRetStat() == ADPCM_STAT_FULL_STOP || EAGetRetStat() == ADPCM_STAT_LOOPEND_STOP)
        {
            AdpcmReturnFromMovie(); // Reinitialize once and release any movie mute.
            break;
        }

        lcount++;

        if (lcount > 30)
        {
            EAdpcmCmdStop(0, 0, 0);
            lcount = 0;
        }

        vfunc();
    }
}

int SoftResetChk()
{
    if (
        L1_PRESSED() && L2_PRESSED() && R1_PRESSED() &&
        R2_PRESSED() && START_PRESSED() && SELECT_PRESSED()
    )
    {
        sys_wrk.sreset_count += 1;
    }
    else
    {
        sys_wrk.sreset_count = 0;
    }
    
    if (sys_wrk.sreset_ng != 0)
    {
        sys_wrk.sreset_count = 0;
    }

    if (sys_wrk.sreset_count >= 60)
    {
        sys_wrk.reset = 1;
    }
    
    if (sys_wrk.reset == 1)
    {
        sys_wrk.sreset_count = 0;
        CallSoftReset();
        return 1;
    }
    
    return 0;
}

MIKUPAN_NAMESPACE_END
