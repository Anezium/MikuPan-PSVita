// The playtest include is extracted from the game by test_vita_cheats.py.
#include <cassert>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>
#include "enums.h"
#include "main/glob.h"
#include "mikupan/gameplay/mikupan_cheats.h"
#include "mikupan/io/mikupan_xbox_costume.h"

static struct { int costume_override; } mikupan_configuration;
static struct { int costume; } cribo;
static struct { bool in_game; } g_opt;
static int wanted;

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

// Store the actual menu callbacks, as RmlUi would do between frames.
struct Row {
    std::function<int()> get;
    std::function<void(int)> set;
    std::function<void()> run;
    std::function<std::string()> action_text;
    std::function<bool()> enabled;
    std::vector<std::string> names;
    std::function<bool(int)> choosable;
    bool session_only = false;
};
static int dirty, asked;
static bool answer;
static void MarkDirty() { ++dirty; }
static std::string T(const char* text) { return text; }
static void ConfirmOpen(const std::string&, const std::string&, std::function<void()> yes,
                        std::function<void()>) { ++asked; if (answer) yes(); }
static Row Heading(const char*) { return {}; }
static Row Choice(const char*, const char*, std::vector<std::string> names,
                  std::function<int()> get, std::function<void(int)> set)
{ Row row; row.get = get; row.set = set; row.names = names; return row; }
static Row ListChoice(const char*, const char*, std::function<int()> count,
                      std::function<const char*(int)> name, std::function<int()> get,
                      std::function<void(int)> set)
{
    Row row; row.get = get; row.set = set;
    for (int i = 0; i < count(); ++i) row.names.push_back(name(i));
    return row;
}
// The console's costume table: only the China dress (5) is installed.
int MikuPan_IsXboxCostume(int costume) { return costume >= 4 && costume < MIKUPAN_COSTUME_COUNT; }
int MikuPan_CostumeInstalled(int costume) { return costume < 4 || costume == 5; }
const char* MikuPan_XboxCostumeName(int costume) { return costume == 5 ? "China Dress" : "Xbox"; }
static Row When(Row&& row, std::function<bool()> enabled) { row.enabled = enabled; return row; }
static const char* Fixed(const char* text) { return text; }
static Row Toggle(const char*, const char*, std::function<bool()> get,
                  std::function<void(bool)> set)
{ Row row; row.get = get; row.set = [set](int on) { set(on != 0); }; return row; }
static Row Action(const char*, const char*, const char*, std::function<void()> run)
{ Row row; row.run = run; return row; }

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

    std::vector<Row> rows;
    AddCheatRows(rows);
    assert(rows.size() == 7);
    for (int i = 1; i <= 3; ++i) {
        assert(rows[i].session_only && !rows[i].get());
        rows[i].set(true);
        assert(rows[i].get());
    }
    assert(MikuPanCheats::PhotoDamage(0, 100, 0) == 0);
    assert(MikuPanCheats::PhotoDamage(250, 13, 0) == 250);
    PlyrHPdwonCtrl();
    assert(plyr_wrk.hp == 98 && !hp_down_deg && !(plyr_wrk.sta & 0x800));
    ReqPlyrHPdown(250, 1);
    PlyrHPdwonCtrl();
    assert(plyr_wrk.hp == 98 && !game_over && MikuPanCheats::blocked_hits == 2);
    // An attack that kills outright must not leave a single HP behind.
    MOVE_BOX box{};
    EJob06C(&box);
    PlyrHPdwonCtrl();
    assert(plyr_wrk.hp == 98 && !game_over && MikuPanCheats::blocked_hits == 3);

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
    assert(hits == 2 && MikuPanCheats::boosted_hits == 1 && MikuPanCheats::spared_frames == 3);
    for (int i = 1; i <= 3; ++i) rows[i].set(false);
    for (int i = 1; i <= 3; ++i) assert(!rows[i].get());
    ghost.sta = 0x400;
    ghost.hp = 200;
    PlyrPhotoChk();
    assert(ghost.dmg == 10 && poss_item[1] == 1 && ingame_wrk.ghost_cnt == 1);
    assert(MikuPanCheats::boosted_hits == 1);

    // The costume setting never touches the one the story menu picked.
    Row& costume = rows[4];
    cribo.costume = 2;
    assert(costume.names.size() == 14 && !costume.session_only);
    assert(costume.names[0] == "Story Menu" && costume.names[4] == "Special 3"
           && costume.names[6] == "China Dress");
    for (int i = 0; i < 14; ++i) assert(costume.choosable(i) == (i <= 4 || i == 6));
    assert(costume.get() == 0 && LoadedCostume() == 2);
    for (int i = 1; i <= 4; ++i) {
        costume.set(i);
        assert(costume.get() == i && LoadedCostume() == i - 1 && cribo.costume == 2);
    }
    assert(dirty == 4);
    // An Xbox costume takes Normal's files wherever it needs PS2 ones.
    costume.set(6);
    assert(LoadedCostume() == 0 && wanted == 5);
    costume.set(0);
    cribo.costume = 7;
    assert(LoadedCostume() == 0 && wanted == 7);
    cribo.costume = 2;
    mikupan_configuration.costume_override = 99;
    assert(LoadedCostume() == 2 && wanted == 2);

    // Items and upgrades: only in the story, and only after a yes.
    Row& refill = rows[5];
    Row& upgrade = rows[6];
    assert(!refill.enabled() && !upgrade.enabled());
    g_opt.in_game = true;
    ingame_wrk.game = INGAME_GAME_BATTLE;
    assert(!refill.enabled() && !upgrade.enabled());
    ingame_wrk.game = INGAME_GAME_STORY;
    assert(refill.enabled() && refill.action_text() == "Refill");
    poss_item[8] = 0;
    poss_item[9] = 0;
    refill.run();
    assert(asked == 1 && poss_item[1] == 1);
    answer = true;
    refill.run();
    for (int i = 1; i <= 7; ++i) assert(poss_item[i] == 99);
    assert(poss_item[0] == 0 && poss_item[8] == 1 && poss_item[9] == 0);
    assert(refill.action_text() == "Done");
    refill.run();
    assert(asked == 2);
    cam_custom_wrk.func_sub[1] = 3;
    cam_custom_wrk.func_sub[2] = 1;
    cam_custom_wrk.set_sub = 1;
    cam_custom_wrk.set_spe = 0xff;
    cam_custom_wrk.point = 1234;
    assert(upgrade.action_text() == "Unlock");
    upgrade.run();
    assert(upgrade.action_text() == "Done");
    assert(cam_custom_wrk.charge_range == 3 && cam_custom_wrk.charge_speed == 3
           && cam_custom_wrk.charge_max == 3);
    for (int i = 0; i < 5; ++i)
        assert(cam_custom_wrk.func_sub[i] == (i == 1 ? 3 : 2) && cam_custom_wrk.func_spe[i] == 2);
    assert(cam_custom_wrk.set_sub == 1 && cam_custom_wrk.set_spe == 0xff);
    assert(cam_custom_wrk.point == 1234);
    std::puts("PASS cheats menu, shots, misses, protection, film, HP, costume, items and upgrades");
    // The Mirror Stone from the refill is a real one: it revives Miku once.
    ReqPlyrHPdown(250, 1);
    for (int i = 0; i < 49 + 100; ++i) PlyrHPdwonCtrl();
    assert(plyr_wrk.hp == 500 && poss_item[8] == 0 && !game_over);
    plyr_wrk.sta = 0;
    plyr_wrk.hp = 98;
    hp_down_deg = 0;
    ReqPlyrHPdown(250, 1);
    for (int i = 0; i < 49; ++i) PlyrHPdwonCtrl();
    assert(plyr_wrk.hp == 0 && game_over == 1);
    plyr_wrk.sta = 0;
    plyr_wrk.hp = 98;
    hp_down_deg = 0;
    EJob06C(&box);
    assert(plyr_wrk.hp == 1 && hp_down_deg == 100);
}
