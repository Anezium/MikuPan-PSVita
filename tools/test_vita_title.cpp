// Exercise the EU Vita title state machine with fake input, assets and audio.
// Intentionally no ImGui or "leave" message renderer is available here.
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#define __vita__ 1
#define BUILD_EU_VERSION 1
#include "title_types.inc"

enum { GAME_MODE_OUTGAME, OUTGAME_MODE_TITLE, OUTGAME_MODE_MODESEL, MS_OPTION, MS_EXIT,
       SE_CLIC, SE_CSR0, SE_CANCEL, GMC_OUT_MENU_IN, TITLE_E_PK2, SPRITE_ADDRESS, PL_BGBG_PK2,
       PL_STTS_E_PK2, PL_PSVP_E_PK2, PL_SAVE_E_PK2, SV_PHT_PK2, PL_ALBM_SAVE_E_PK2,
       SPRITE_ADDR_2, SPRITE_ADDR_3, SPRITE_ADDR_4 };
TITLE_WRK title_wrk{};
TTL_DSP_WRK ttl_dsp{};
struct { int mode; } outgame_wrk;
struct { int game_mode = GAME_MODE_OUTGAME; } sys_wrk;
struct { int title_room_background; } mikupan_configuration;
struct { int clear_count, ghost_cnt, rg_pht_cnt, pht_cnt, high_score, difficult, game, stts; } ingame_wrk;
struct { int costume, clear_info; } cribo;
struct DISP_SPRT { int alpha, alphar, r, g, b, y, tex1; };
int title_sprt[11], font_sprt[21], realtime_scene_flg;
bool settings_from_mode_sel, modern, exit_prompt_open, options, loaded, ready, faded;
int g_title_restore_from_settings, g_title_restored_selection, g_title_input_cooldown_frames;
int exit_prompt_sel, command, sounds, music, dialogs, new_games;
int buttons[16], *key_now[16];
#define TRIANGLE_PRESSED() buttons[4]
#define CROSS_PRESSED() buttons[5]
#define START_PRESSED() buttons[12]
#define DPAD_UP_PRESSED() buttons[0]
#define DPAD_DOWN_PRESSED() buttons[1]
#define DPAD_LEFT_PRESSED() buttons[2]
#define DPAD_RIGHT_PRESSED() buttons[3]
#define CIRCLE_PRESSED() buttons[6]
#define SCE_GS_SET_ALPHA_1(...) 0
#define SCE_GS_SET_TEX1_1(...) 0
int Ana2PadDirCnt(int) { return 0; }
float SgSinf(float f) { return sinf(f); }
void CopySprDToSpr(DISP_SPRT *ds, int *) { *ds = {}; }
void DispSprD(DISP_SPRT *) {}
void TitleDrawClassicBackground(int, int) {}
void TitleDrawGameTitle() {}
bool MikuPan_RmlOptionsIsOpen() { return options; }
bool MikuPan_TitleUseRoomBackground() { return modern; }
bool MikuPan_RmlTitleIsAvailable() { return true; }
bool MikuPan_TitleBackgroundRoomReady() { return ready; }
void MikuPan_TitleResetSceneColourState() {}
void MikuPan_TitleBackgroundBeginRoomLoad() {}
void MikuPan_RmlTitleShowPress(float) {}
void MikuPan_RmlTitleShowMenu(int, int) {}
void MikuPan_RmlTitleShowExitPrompt(int) { assert(modern); ++dialogs; }
int MikuPan_RmlTitleConsumeCommand() { int c = command; command = 0; return c; }
int MikuPan_RmlTitleConsumeSelection() { return -1; }
void MikuPan_RequestQuit() { abort(); }
void MikuPan_TitleAudioPlayBgm(int) { assert(faded); faded = false; ++music; }
bool IsLoadEnd(int) { return loaded; }
int LoadReq(int, int) { return 5; }
int LoadReqLanguage(int, int) { return 6; }
void InitialDmaBuffer() {}
void SeStopAll() {}
void SeStartFix(int, int, int, int, int) { ++sounds; }
void ModeSlctInit(int page, int end) { assert(page == MS_OPTION && end == MS_EXIT); }
void OutGameModeChange(int mode) { outgame_wrk.mode = mode; }
void EAdpcmFadeOut(int) { faded = false; }
bool IsEndAdpcmFadeOut() { return faded; }
void NewgameMenuAlbumInit() {}
void MovieInitWrk() {}
void motInitMsn() {}
void NewGameInit() { ++new_games; }
void GameModeChange(int) { abort(); }
#include "title_menu.inc"

static void check_press_start() {
    modern = false;
    for (int confirm : {5, 12}) {
        title_wrk.mode = TITLE_TITLE;
        TRIANGLE_PRESSED() = 1;
        TitleWaitMode();
        assert(!exit_prompt_open && !dialogs && title_wrk.mode == TITLE_TITLE);
        assert(!TitleCanPromptForUpdate(TITLE_TITLE, 9));
        assert(TitleCanPromptForUpdate(TITLE_TITLE, 10));
        TRIANGLE_PRESSED() = 0;
        buttons[confirm] = 1;
        TitleWaitMode();
        assert(title_wrk.mode == TITLE_TITLE_SEL_INIT && !TitleCanPromptForUpdate(TITLE_TITLE, 10));
        buttons[confirm] = 0;
    }
    // The modern menu still has a visible exit prompt and can cancel it.
    modern = true;
    title_wrk.mode = TITLE_TITLE_SEL;
    command = MIKUPAN_RML_TITLE_COMMAND_EXIT_GAME;
    TitleStartSlctYW(0, 128);
    assert(exit_prompt_open && !TitleCanPromptForUpdate(TITLE_TITLE_SEL, 10));
    command = MIKUPAN_RML_TITLE_COMMAND_EXIT_NO;
    TitleStartSlctYW(0, 128);
    assert(!exit_prompt_open && dialogs == 1);
}

static void check_settings_return(bool from_option, bool use_modern) {
    modern = use_modern;
    title_wrk.mode = from_option ? TITLE_MODE_SEL : TITLE_TITLE_SEL;
    const int before = title_wrk.mode;
    assert(TitleCanPromptForUpdate(before, 0));
    TitleOpenSettingsMode();
    assert(!TitleCanPromptForUpdate(before, 0));
    assert(title_wrk.mode == TITLE_TITLE_SEL_BGMREQ && outgame_wrk.mode == OUTGAME_MODE_MODESEL);
    outgame_wrk.mode = OUTGAME_MODE_TITLE;
    title_wrk.mode = TITLE_INIT_FROM_IN_BGMREQ;
    music = 0;
    loaded = ready = false;
    finish();
    assert(!music && title_wrk.mode == TITLE_INIT_FROM_IN_BGMREQ);
    faded = true;
    finish();
    assert(music == 1 && title_wrk.mode == TITLE_WAIT_FROM_IN);
    finish();
    assert(title_wrk.mode == TITLE_WAIT_FROM_IN);
    loaded = true;
    finish();
    if (modern) assert(title_wrk.mode == TITLE_WAIT_FROM_IN);
    ready = true;
    finish();
    const int menu = from_option && !modern ? TITLE_MODE_SEL : TITLE_TITLE_SEL;
    const int cursor = modern ? 3 : from_option ? 1 : 0;
    assert(title_wrk.mode == menu && title_wrk.csr == cursor && music == 1);
    assert(MikuPan_RmlTitleConsumeSettingsReturnSelection() == -1);
    auto draw = menu == TITLE_MODE_SEL ? TitleSelectModeYW : TitleStartSlctYW;
    sounds = 0;
    CROSS_PRESSED() = 1;
    draw(1, 128);
    assert(g_title_input_cooldown_frames == 10);
    for (int i = 9; i >= 0; --i) {
        draw(0, 128);
        assert(g_title_input_cooldown_frames == i && !sounds);
        assert(title_wrk.mode == menu && title_wrk.csr == cursor);
    }
    options = true;
    assert(!TitleCanPromptForUpdate(menu, 0));
    draw(0, 128);
    assert(!sounds && title_wrk.mode == menu);
    options = false;
    CROSS_PRESSED() = 0;
    DPAD_DOWN_PRESSED() = 1;
    draw(0, 128);
    DPAD_DOWN_PRESSED() = 0;
    assert(sounds == 1 && title_wrk.csr != cursor);
}

int main() {
    for (int i = 0; i < 16; ++i) key_now[i] = &buttons[i];
    outgame_wrk.mode = OUTGAME_MODE_TITLE;
    check_press_start();
    for (bool from_option : {false, true})
        for (bool use_modern : {false, true}) check_settings_return(from_option, use_modern);
    assert(!new_games);
    // A non-Settings MS_EXIT also starts music before loading. Do not wait
    // for the newly playing track to stop, or restart it a second time.
    title_wrk.mode = TITLE_INIT_FROM_IN_BGMREQ;
    music = 0;
    faded = true;
    finish();
    assert(title_wrk.mode == TITLE_WAIT_FROM_IN && music == 1 && !faded);
    finish();
    assert(title_wrk.mode == TITLE_TITLE_SEL && music == 1);

    // Direct gameplay returns load immediately and may still be fading out.
    title_wrk.mode = TITLE_INIT_FROM_IN;
    music = 0;
    faded = false;
    finish();
    assert(title_wrk.mode == TITLE_WAIT_FROM_IN && !music);
    finish();
    assert(title_wrk.mode == TITLE_TITLE_SEL_BGMREQ && !music);
    finish();
    assert(title_wrk.mode == TITLE_TITLE_SEL_BGMREQ && !music);
    faded = true;
    finish();
    assert(title_wrk.mode == TITLE_TITLE_SEL_INIT && music == 1);
    sys_wrk.game_mode = -1;
    title_wrk.mode = TITLE_TITLE;
    assert(!TitleCanPromptForUpdate(TITLE_TITLE, 10));
}
