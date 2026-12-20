// Synthetic save slots and a fake Vita filesystem. No disc or console required.
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <cstring>
#include <algorithm>
#include <vector>
#include "enums.h"
#include "mc/mc.cpp"
#include "mc/mc_exec.h"
#include "mikupan/mikupan_memory.h"
#include "mikupan/save/mikupan_save_paths.h"
#include "mikupan/save/mikupan_save_codec.h"
#include "mikupan/debug/mikupan_logging.h"
#define DEF(name) decltype(name) name{};
DEF(mc_header) DEF(mc_ctrl) DEF(mc_game_size) DEF(mc_album_size)
DEF(mc_msn_flg) DEF(mc_photo_num) DEF(mc_album_type)
DEF(mc_language)
DEF(load_dat_wrk) DEF(ap_wrk) DEF(ev_wrk) DEF(event_stts) DEF(find_stts)
DEF(item_ap) DEF(area_wrk) DEF(furn_attr_flg) DEF(door_keep) DEF(room_pass)
DEF(pg_wrk) DEF(f_dat_save) DEF(wander_soul_wrk) DEF(glist_index) DEF(cribo)
DEF(stage_wrk) DEF(save_rank) DEF(mc_album_save)
#undef DEF
const char *mc_iconName[] = {"test0", "test1", "test2"};
extern "C" void info_log(const char *fmt, ...) {}
void print_layout() {
  mc_game_size = mcGetFileSizeCeil(5,4);
  mc_album_size = mcGetFileSizeCeil(8,4);
  assert(mc_game_size==MikuPanSave::NativeSize());
  std::printf("HOST %s game=%u album=%u blocks",MikuPanSave::RegionName,mc_game_size,mc_album_size);
  for(unsigned i=0;i<30;++i) std::printf(" %d",mc_gamedata_str[i].size);
  std::printf("\n");
}

#include "mikupan/io/mikupan_vita_paths.h"
#include "mikupan/mikupan_config.h"
#include "mikupan/io/mikupan_file.h"
#include "vita_diag.h"

namespace fs = std::filesystem;
using Bytes = MikuPanSave::Bytes;
const fs::path currentRoot = MIKUPAN_VITA_DATA_ROOT, oldRoot = MIKUPAN_VITA_LEGACY_ROOT;
extern "C" unsigned sceKernelGetProcessTimeLow() { return 0xabcdef; }
extern "C" int sceIoMkdir(const char *path, int mode) {
    assert(mode == 0777 && fs::path(path).parent_path() == currentRoot);
    std::error_code error;
    return fs::create_directory(path, error) ? 0 : -1;
}
extern "C" int sceIoSync(const char *id, int flags) {
    assert(!std::strcmp(id, "ux0:") && !flags);
    return 0;
}
extern "C" int sceIoRename(const char *a, const char *b) {
    std::string source(a);
    assert(source.starts_with("ux0:data/") && std::string(b).starts_with("ux0:data/"));
    // Exercise the on-device staging path when a direct move fails.
    if (fs::path(a) == oldRoot / "staging-test.bin") return -1;
    if (fs::exists(b)) return -1;
    return std::rename(a,b);
}
extern "C" void MikuPan_DiagLog(const char *fmt, ...) {}

namespace quietlog {
template<class... Ts> void error(Ts&&...) {}
}
#define spdlog quietlog
#include "io.inc"
#undef spdlog
#include "mc.inc"

struct MikuPanSaveEntry { fs::path path; };
static struct { bool mc_active = true; int queued_result=0; } g_save_load;
enum { kSaveLoadStrLoadNotReady, kSaveLoadStrInvalidSize, kSaveLoadStrCouldNotOpenSave,
       kSaveLoadStrCouldNotReadSave, kSaveLoadStrCorrupt, MIKUPAN_RML_SAVE_LOAD_RESULT_LOADED };
static void MikuPan_RmlSaveLoadSetStatus(int,bool){}
static int MikuPan_RmlSaveLoadTr(int x){return x;}
static void MikuPan_RmlSaveLoadCloseInternal(){}
#include "ui.inc"

static Bytes readfile(const fs::path &path) {
    assert(fs::is_regular_file(path));
    Bytes bytes(fs::file_size(path));
    std::ifstream in(path,std::ios::binary);
    in.read((char*)bytes.data(),bytes.size());
    assert(in.good());
    return bytes;
}
static void putfile(const fs::path &path, const Bytes &b) {
    assert(!path.is_absolute() && path.string().starts_with("ux0:data/"));
    fs::create_directories(path.parent_path());
    std::ofstream out(path,std::ios::binary);
    out.write((const char*)b.data(),b.size()); out.close(); assert(out.good());
}
static void puttext(const fs::path &path, const std::string& str) {
    putfile(path,Bytes(str.begin(),str.end()));
}
static bool store(const fs::path &path, const Bytes &b) {
    std::string err;
    return MikuPanSave::WriteSaveFileAtomically(path, b.data(), b.size(), err);
}
static void migrate() {
    MikuPan_VitaMigrateUserData(oldRoot.c_str(),currentRoot.c_str());
}
static int spin(char(*fn)()) {
    mc_ctrl.sub_step=0;
    for(int count=0;count<64;count++) if(int r=fn()) return r;
    assert(false);
}
static const auto pristineConfig = mikupan_configuration;
static void cold() {
    mikupan_configuration=pristineConfig;
    MikuPan_LoadConfiguration(nullptr);
}
struct FrameRateChoice {
    std::vector<std::string> names;
    std::function<int()> get;
    std::function<void(int)> set;
};
static FrameRateChoice frame_rate_menu() {
    auto Fixed = [](const char *text) { return text; };
    auto Choice = [](const char *, const char *, std::vector<std::string> names, auto get, auto set) {
        return FrameRateChoice{names, get, set};
    };
    std::vector<FrameRateChoice> rows;
#include "fps_choice.inc"
    assert(rows.size() == 1 && rows[0].names.size() == 3);
    auto &names = rows[0].names;
    assert(names[MIKUPAN_FRAME_VARIABLE] == "Uncapped");
    assert(names[MIKUPAN_FRAME_FULL_30] == "30 FPS");
    assert(names[MIKUPAN_FRAME_ADAPTIVE_60] == "60 FPS (Experimental)");
    return rows.front();
}
static void options() {
    assert(!fs::exists(oldRoot) && !fs::exists(currentRoot));
    migrate();
    cold();
    auto &cfg=mikupan_configuration;
    assert(std::string(cfg.data_folder)==currentRoot);
    std::printf("Fresh install default frame_rate_mode=%d\n", cfg.renderer.frame_rate_mode);
    const auto menu = frame_rate_menu();
    assert(menu.get() == MIKUPAN_FRAME_FULL_30);
    assert(MikuPan_SaveConfiguration(nullptr)==1);
    assert(fs::is_regular_file(currentRoot/"mikupan.ini"));
    for(int fps=0;fps<3;fps++) {
        const int mode = fps & 1;
        menu.set(fps);
        assert(menu.get()==fps);
        cfg.input.finder_gyro.enabled=1-mode;
        cfg.input.finder_gyro.sensitivity = 4.125f;
        cfg.album_photo_png_export_enabled=mode;
        cfg.input.bindings_saved=1; cfg.input.camera_activation_mode=mode;
        cfg.audio.master=0.375f;
        assert(MikuPan_SaveConfiguration("mikupan.ini")==1);
        auto bytes=readfile(currentRoot/"mikupan.ini");
        cold();
        assert(menu.get()==fps && cfg.renderer.frame_rate_mode==fps && cfg.album_photo_png_export_enabled==mode);
        assert(cfg.input.finder_gyro.enabled==1-mode && cfg.input.finder_gyro.sensitivity==4.125f);
        assert(cfg.input.camera_activation_mode==mode && cfg.audio.master==0.375f);
        assert(MikuPan_SaveConfiguration(nullptr)==1);
        assert(readfile(currentRoot/"mikupan.ini")==bytes);
    }
    for (int invalid : {-1, 3, 256}) {
        puttext(currentRoot/"mikupan.ini", "[renderer]\nframe_rate_mode=" + std::to_string(invalid) + "\n");
        cold();
        assert(cfg.renderer.frame_rate_mode == (invalid > 0 ? 1 : 0));
    }
    assert(!MikuPan_SaveConfiguration("../out-of-root.ini"));
    assert(!fs::exists("ux0:data/out-of-root.ini"));
    fs::remove(currentRoot/"mikupan.ini");
    puttext(oldRoot/"mikupan.ini","[paths]\ndata_folder=ux0:/data/Mikompilation/MikuPan/\niso_path=ux0:/data/Mikompilation/MikuPan/fixture.iso\n[renderer]\nframe_rate_mode=0\n[gameplay]\nalbum_photo_png_export_enabled=1\n[audio]\nmaster=0.75\n");
    auto prior=readfile(oldRoot/"mikupan.ini");
    const auto occupied = currentRoot / ".migration-abcdef";
    puttext(occupied / "entry", "keep");
    puttext(oldRoot / "staging-test.bin", "move");
    migrate();migrate();cold();
    assert(readfile(currentRoot / "staging-test.bin") == Bytes({'m','o','v','e'}));
    assert(readfile(occupied / "entry") == Bytes({'k','e','e','p'}));
    assert(!fs::exists(currentRoot / ".migration-abcdf0"));
    fs::remove(currentRoot / "staging-test.bin");
    fs::remove(occupied / "entry");
    fs::remove(occupied);
    assert(readfile(currentRoot/"mikupan.ini")==prior && !fs::exists(oldRoot));
    assert(std::string(cfg.iso_path)==currentRoot/"fixture.iso");
    assert(cfg.audio.master==0.75f && cfg.album_photo_png_export_enabled==1 && cfg.renderer.frame_rate_mode==0);
    puttext(oldRoot/"mikupan.ini","[renderer]\nframe_rate_mode=1\n");
    auto conflict=readfile(oldRoot/"mikupan.ini");
    migrate();migrate();
    assert(readfile(currentRoot/"mikupan.ini")==prior && readfile(oldRoot/"mikupan.ini")==conflict);
    fs::remove(oldRoot/"mikupan.ini"); migrate();
    std::puts("PASS options fresh load, save, reload, identical bytes, explicit 0/1/2, invalid modes, migration, conflicts, path containment");
}


static std::vector<unsigned int> work;
static void saves() {
#ifdef MIKUPAN_VITA_QA
    const auto cardRoot = currentRoot/"qa";
    const auto ownerSave = currentRoot/MikuPanSave::NativeFolderName/"MikuPanSave1.dat";
    const auto ownerAlbum = currentRoot/"BASLES-50821albm1"/"BASLES-50821albm1";
    puttext(ownerSave,"public save");
    puttext(ownerAlbum,"public album");
    assert(!fs::exists(cardRoot));
    assert(MikuPan_GetRelativePath("/../BASLES-50821zero0/MikuPanSave1.dat")
           == cardRoot/MikuPanSave::NativeFolderName/"MikuPanSave1.dat");
#else
    const auto cardRoot = currentRoot;
#endif
    work.resize(mc_album_size/4);
    mc_ctrl.work_addr = work.data();
    mc_ctrl.mode = MC_MODE_GAMESAVE;
    mc_ctrl.sel_file = 0;
    auto dir = MikuPan_RmlSaveLoadDirectory().lexically_normal();
    assert(dir == (cardRoot/MikuPanSave::NativeFolderName/"").lexically_normal() ||
           dir == (cardRoot/MikuPanSave::NativeFolderName).lexically_normal());
    fs::create_directories(dir);
    auto slot = dir/"MikuPanSave1.dat";
    auto tmp = MikuPanSave::SaveTemporaryPath(slot), bak = MikuPanSave::SaveBackupPath(slot);
    auto make = [](int chapter,int room){
        ingame_wrk.msn_no = chapter;
        plyr_wrk.pr_info.room_no = room;
        time_wrk.game = 60*3601+35;
        stage_wrk[1].best_shot = 0x11122223333LL;
        mcMakeHeaderFile();
        mcMakeSaveFile(work.data(),MC_FILE_GAMEDATA1);
        auto p = reinterpret_cast<const uint8_t*>(work.data());
        Bytes save(p,p+mc_game_size);
        assert(MikuPanSave::Checksum(save));
        return save;
    };
    auto first = make(1,4), second = make(2,7);
    assert(store(slot,first));
    assert(!fs::exists(bak) && !fs::exists(tmp) && readfile(slot)==first);
    assert(store(slot,second));
    assert(readfile(slot)==second && readfile(bak)==first);
    ingame_wrk.msn_no = 3;
    stage_wrk[1].best_shot = 0;
    assert(MikuPan_RmlSaveLoadRead({slot}));
    assert(ingame_wrk.msn_no==2 && plyr_wrk.pr_info.room_no==7 && stage_wrk[1].best_shot==0x11122223333LL);
    assert(time_wrk.game==60*3601+35);
    // A corrupt primary must fall back to the last complete game.
    auto bad = second;
    bad[1000] ^= 0x80;
    putfile(slot,bad);
    assert(MikuPan_RmlSaveLoadRead({slot}) && ingame_wrk.msn_no==1);
    assert(readfile(slot)==first && !fs::exists(bak));
    // Simulate each boundary of a publish, including incomplete temporary files.
    putfile(tmp,second);
    MikuPan_RmlSaveLoadRepairSlots(dir);
    assert(readfile(slot)==first && !fs::exists(tmp));
    fs::rename(slot,bak);
    putfile(tmp,Bytes(second.begin(),second.begin()+103));
    MikuPan_RmlSaveLoadRepairSlots(dir);
    assert(readfile(slot)==first && !fs::exists(tmp));
    fs::rename(slot,bak);
    putfile(tmp,second);
    MikuPan_RmlSaveLoadRepairSlots(dir);
    assert(readfile(slot)==second && readfile(bak)==first && !fs::exists(tmp));
    auto longFile=second;
    longFile.resize(longFile.size()+976);
    putfile(slot,longFile);
    assert(MikuPan_RmlSaveLoadLoadSlot(slot)==MikuPanSaveLoadSlotResult::InvalidSize);
    std::puts("PASS save, load, backup, corrupt primary, interrupted writes, oversized file");
    auto truncated = second;
    truncated.resize(second.size()-1);
    putfile(slot,truncated);
    auto tr = MikuPan_RmlSaveLoadLoadSlot(slot);
    std::printf("Truncated slot result %d (invalid size expected)\n",int(tr));
    // Earlier ports stored 20 8-byte stage records instead of 16 bytes each.
    std::size_t offset=16;
    for (unsigned i=0;i<26;++i) offset+=mc_gamedata_str[i].size;
    auto legacy=first;
    legacy.erase(legacy.begin()+offset,legacy.begin()+offset+160);
    std::fill_n(legacy.begin()+offset,160,0);
    legacy[offset+8+4]=29;
    MikuPanSave::Seal(legacy);
    putfile(slot,legacy);
    assert(MikuPan_RmlSaveLoadRead({slot}) && stage_wrk[1].best_shot==29);
    assert(!mcIsValidGameFileSize(mc_game_size-1));
    std::puts("PASS legacy stage records");
    auto albumRoot = cardRoot/"album-test";
    auto sample = albumRoot/"test";
    putfile(sample,Bytes(67,63));
    unsigned char buf[95]{};
    assert(MikuPan_ReadFile("/album-test/test",buf,67) && buf[66]==63);
    int shortRead = MikuPan_ReadFile("/album-test/test",buf,95);
    std::printf("Truncated album read result %d (zero expected)\n",shortRead);
    mc_ctrl.mode=MC_MODE_ALBUMSAVE;
    mc_ctrl.sel_file=1;
    mc_photo_num=3;
    auto pixels=static_cast<uint8_t*>(MikuPan_GetHostPointer(0x005b5400));
    for(unsigned i=0;i<0x13CF80u;++i) pixels[i]=uint8_t(i*77+13);
    int saved = spin(mcCtrlSave);
    std::printf("Album save %d (1 expected)\n",saved);
    assert(saved==1);
    memset(pixels,0,0x13CF80);
    mc_photo_num=0;
    mc_ctrl.mode=MC_MODE_ALBUMLOAD_GAME1;
    int loaded = spin(mcCtrlLoad);
    std::printf("Album load %d (1 expected)\n",loaded);
    assert(loaded==1 && mc_photo_num==3);
    for(unsigned i=0;i<0x13CF80u;++i) assert(pixels[i]==uint8_t(i*77+13));
    std::puts("PASS native album write, clear, read and compare");
    assert(tr==MikuPanSaveLoadSlotResult::InvalidSize && !shortRead);
    auto album = fs::path(MikuPan_GetRelativePath(mc_ctrl.rw.name));
    assert(album.filename().string().starts_with("BASLES-50821albm"));
    assert(album.parent_path().parent_path()==cardRoot);
    auto prev = MikuPanSave::SaveBackupPath(album);
    auto next = MikuPanSave::SaveTemporaryPath(album);
    auto pristine = readfile(album);
    mc_ctrl.mode=MC_MODE_ALBUMSAVE;
    mc_photo_num=4;
    assert(spin(mcCtrlSave)==1);
    auto latest=readfile(album);
    assert(readfile(prev)==pristine && latest!=pristine && !fs::exists(next));
    MikuPan_McTblGetDir list[8]{};
    auto pattern = std::string(mc_ctrl.rw.path)+"*";
    assert(MikuPan_GetListFiles(pattern.c_str(),list,8)==1);
    assert(std::string((const char*)list[0].EntryName)==album.filename());
    // The slot has rotated, but the new write has not been published yet.
    fs::rename(album,next);
    assert(MikuPan_GetListFiles(pattern.c_str(),list,8)==1);
    assert(readfile(album)==latest && readfile(prev)==pristine && !fs::exists(next));
    fs::rename(album,next);
    auto damaged=latest;
    damaged.at(5000)^=1;
    putfile(next,damaged);
    mc_ctrl.mode=MC_MODE_ALBUMLOAD_GAME1;
    assert(spin(mcCtrlLoad)==1 && mc_photo_num==3);
    assert(readfile(album)==pristine && !fs::exists(prev));
    assert(MikuPan_GetListFiles(pattern.c_str(),list,8)==1);
    putfile(album,Bytes(latest.begin(),latest.end()-1));
    assert(spin(mcCtrlLoad)!=1);
    std::puts("PASS album backup, directory filtering, interrupted writes, corrupt temporary, short read rejection");
}

namespace album_name {
static u_char unknown[] = "unknown";
static int64_t GetIngameMSGAddr(u_char page, int message) {
    assert(page == 0x21 && message == 3);
    return reinterpret_cast<int64_t>(unknown);
}
#undef BASE_ADDRESS
#include "album_name.inc"
static void check() {
    for (unsigned kind : {0, 6, 7, 255, 65535})
        assert(GetSubjectNameAddr(kind, 65535, 65535) == unknown);
    // A recognized subject still resolves from the disc's name table.
    auto word = [](int at, uint32_t value) {
        std::memcpy(MikuPan_GetHostPointer(BASE_ADDRESS + at), &value, sizeof(value));
    };
    word(32 * 4, 1024);
    word(1024 + 3 * 4, 4096);
    assert(GetSubjectNameAddr(4, 3, 0) == MikuPan_GetHostPointer(BASE_ADDRESS + 4096));
    std::puts("PASS album subject names and localized fallback");
}
#undef BASE_ADDRESS
}

int main() {
    // The test runner supplies a fresh working directory.
    assert(!fs::exists("ux0:data"));
    print_layout();
    options();
    saves();
#ifdef MIKUPAN_VITA_QA
    auto save = readfile(currentRoot/MikuPanSave::NativeFolderName/"MikuPanSave1.dat");
    auto album = readfile(currentRoot/"BASLES-50821albm1"/"BASLES-50821albm1");
    assert(std::string(save.begin(),save.end())=="public save");
    assert(std::string(album.begin(),album.end())=="public album");
    std::puts("PASS private test card isolated from public album and saves");
#endif
    album_name::check();
}
