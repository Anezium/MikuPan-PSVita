// The playtest include is extracted from the game by test_vita_qa.py.
#include <cassert>
#include <cstdio>
#include <functional>
#include <vector>
#include "enums.h"
#include "main/glob.h"
#include "mikupan/gameplay/mikupan_vita_qa.h"

decltype(plyr_wrk) plyr_wrk{};
decltype(ene_wrk) ene_wrk{};
decltype(ingame_wrk) ingame_wrk{};
decltype(cam_custom_wrk) cam_custom_wrk{};
decltype(photo_wrk) photo_wrk{};
decltype(poss_item) poss_item{};
decltype(dbg_wrk) dbg_wrk{};
decltype(key_now) key_now{};
static u_short keys[32], hp_down_deg;
static u_char no_photo_tm, point_get_end, req_dmg_ef[3];
static int hits, scored, game_over;
static void ClrEneStaDmg(ENE_WRK*);
static void SetEneDmgEffect1(int) { ++hits; }
static void SeStartFix(int, int, int, int, int) {}
static void SeFadeFlame(int, int, int) {}
static void SetPlyrAnime(int, int) {}
static void StartGameOver() { ++game_over; }
static void CallMissionFailed() { ++game_over; }
static bool MikuPan_KeyProfileUsesFinderShoulderToggle() { return false; }
static void PhotoFlyChk() {}
static void PhotoPointSet() { ++scored; }
static void PlyrChargeCtrl(u_char, ENE_WRK*) {}

#ifdef MIKUPAN_VITA_QA
// Store the actual menu callbacks, as RmlUi would do between frames.
struct Row {
    std::function<bool()> get;
    std::function<void(bool)> set;
    std::function<void()> run;
    bool session_only = false;
};
static int MikuPan_GetUiLanguage() { return 1; }
static Row Heading(const char*) { return {}; }
static const char* Fixed(const char* text) { return text; }
static Row Toggle(const char*, const char*, std::function<bool()> get,
                  std::function<void(bool)> set) { return {get, set, {}}; }
static Row Action(const char*, const char*, const char*, std::function<void()> run)
{ return {{}, {}, run}; }
#endif

#include "playtest.inc"

int main()
{
    for (unsigned i = 0; i < 32; ++i) key_now[i] = &keys[i];
    plyr_wrk.hp = 100;
    plyr_wrk.film_no = 1;
    poss_item[1] = 3;
    auto& ghost = ene_wrk[0];
    ghost.hp = 210;
    ghost.sta = 0x400;
    PlyrPhotoChk();
    assert(!scored && !ghost.dmg && !hits && poss_item[1] == 3);
    CROSS_PRESSED() = 1;
    PlyrPhotoChk();
    assert(scored == 1 && ghost.dmg == 10 && poss_item[1] == 2);
    assert(EneDmgChk(&ghost) == 0 && ghost.hp == 200 && hits == 1);
    ReqPlyrHPdown(8, 1);
    PlyrHPdwonCtrl();
    assert(plyr_wrk.hp == 98 && hp_down_deg == 6);

#ifdef MIKUPAN_VITA_QA
    std::vector<Row> rows;
    AddPlaytestRows(rows);
    assert(rows.size() == 5);
    for (int i = 1; i <= 3; ++i) {
        assert(rows[i].session_only && !rows[i].get());
        rows[i].set(true);
        assert(rows[i].get());
    }
    assert(MikuPanQA::PhotoDamage(0, 100, 0) == 0);
    assert(MikuPanQA::PhotoDamage(250, 13, 0) == 250);
    PlyrHPdwonCtrl();
    assert(plyr_wrk.hp == 98 && !hp_down_deg && !(plyr_wrk.sta & 0x800));
    ReqPlyrHPdown(250, 1);
    PlyrHPdwonCtrl();
    assert(plyr_wrk.hp == 98 && !game_over && MikuPanQA::blocked_hits == 2);

    // Empty film, cooldown and a missed shot must not award a kill.
    poss_item[1] = 0;
    PlyrPhotoChk();
    assert(scored == 1 && !ghost.dmg && !poss_item[1]);
    poss_item[1] = 2;
    no_photo_tm = 1;
    PlyrPhotoChk();
    assert(scored == 1 && !ghost.dmg);
    ghost.sta = 0;
    PlyrPhotoChk();
    assert(scored == 2 && !ghost.dmg && poss_item[1] == 2);
    // Stale 0x800 does not make a protected target vulnerable.
    ghost.sta = 0x80000c00u;
    PlyrPhotoChk();
    assert(ghost.dmg == 10 && !ingame_wrk.ghost_cnt && !(plyr_wrk.sta & 0x100));
    assert(EneDmgChk(&ghost) == 0 && ghost.hp == 200 && hits == 1);
    // A real vulnerable window. A non-combat apparition in the same shot
    // must keep its own resolution path.
    ghost.sta |= 0x20000;
    auto& spirit = ene_wrk[1];
    spirit.move_box.idx = 1;
    spirit.type = 2;
    spirit.hp = 72;
    spirit.sta = 0x400;
    PlyrPhotoChk();
    assert(scored == 4 && poss_item[1] == 2 && plyr_wrk.ap_timer == 120);
    assert(ghost.hp == 200 && ghost.dmg == 200 && (ghost.sta & 0x800));
    assert(spirit.hp == 72 && !spirit.dmg && (spirit.sta & 0x80000));
    assert(ingame_wrk.ghost_cnt == 1 && (plyr_wrk.sta & 0x100));
    assert(EneDmgChk(&ghost) == 2 && ghost.hp == 0 && ghost.dmg_old == 200);
    assert(hits == 2 && MikuPanQA::boosted_hits == 1 && MikuPanQA::spared_frames == 3);
    rows.back().run();
    for (int i = 1; i <= 3; ++i) assert(!rows[i].get());
    ghost.sta = 0x400;
    ghost.hp = 200;
    PlyrPhotoChk();
    assert(ghost.dmg == 10 && poss_item[1] == 1 && ingame_wrk.ghost_cnt == 1);
    assert(MikuPanQA::boosted_hits == 1);
    std::puts("PASS private menu, genuine shots, misses, protection, apparition, film, HP and reset");
#else
    std::puts("PASS normal build, shutter, damage and film");
#endif
    ReqPlyrHPdown(250, 1);
    for (int i = 0; i < 49; ++i) PlyrHPdwonCtrl();
    assert(plyr_wrk.hp == 0 && game_over == 1);
}
