#!/usr/bin/env python3
"""Exercise the actual Round 10A engine functions with deterministic host inputs."""

from pathlib import Path
import subprocess
import tempfile
import unittest

from test_vita_opt60_hidden import ENGINE_SRC, compile_and_run, extract_function, extract_region


def read(path):
    return (ENGINE_SRC / path).read_text(encoding="utf-8")


COMMON = r"""
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdlib>
using u_char = unsigned char;
using u_short = unsigned short;
using sceVu0FVECTOR = float[4];
int logs;
void info_log(const char *, ...) { ++logs; }
"""


class Fidelity(unittest.TestCase):
    def run_cpp(self, code):
        with tempfile.TemporaryDirectory(prefix="r10a-") as tmp:
            src = Path(tmp) / "check.cpp"
            src.write_text(COMMON + code, encoding="utf-8")
            try:
                compile_and_run(Path(tmp), "check", [src],
                                definitions=("__vita__", "MIKUPAN_VITA_QA", "BUILD_EU_VERSION"))
            except subprocess.CalledProcessError as error:
                self.fail(error.stderr)

    def test_fog(self):
        src = read("graphics/graph3d/gra3d.cpp")
        self.run_cpp(r"""
struct { int mode, cond; struct { int cam_type; } pr_info; } plyr_wrk;
int fog_lock, locked_fog_room_no, bak_cam_door_or, destination, applied = -1;
int fog_param[64][4], fog_rgb[64][3], fog_param_finder[64][4], fog_rgb_finder[64][3];
bool MikuPan_FirstPersonUseFinderFog() { return false; }
int GetRoomIdBeyondDoor2() { return destination; }
void SgSetFog(int room,int,int,int,int rgb,int,int) { assert(room == rgb); applied = room; }
""" + extract_function(src, "void InitFogSelection()") +
                     extract_function(src, "void FogSelection(int disp_room)") + r"""
int main() {
    for (int i=0;i<64;i++) {
        fog_rgb[i][0] = fog_param[i][0] = i;
        fog_rgb_finder[i][0] = fog_param_finder[i][0] = i+100;
    }
    for (int i=0;i<256;i++) {
        InitFogSelection();
        destination = i;
        plyr_wrk.pr_info.cam_type = 3;
        FogSelection(2);
        assert(applied == (i<64 ? i : 2) && fog_lock == (i<64));
        assert(locked_fog_room_no == (i<64 ? i : -1));
        plyr_wrk.mode = 1;
        FogSelection(6);
        assert(applied == (i<64 ? i : 6)+100);
        plyr_wrk.mode = 0;
        plyr_wrk.pr_info.cam_type = 0;
        FogSelection(8);
        FogSelection(-1); FogSelection(64); FogSelection(255);
        assert(applied == 8);
        plyr_wrk.cond = 4;
        FogSelection(255);
        assert(applied == 48);
        plyr_wrk.cond = 0;
    }
}
""")

    def test_requests_and_map_lookup(self):
        src = read("ingame/map/map_ctrl.cpp")
        for marker in ("int MissonMapDataLoad(", "void MapMissionChange(", "int64_t GetFloorTopAddr("):
            self.assertIn("ResetMapLookups();", extract_function(src, marker))
        self.run_cpp(r"""
constexpr int MAP_DOOR_DAT=10, MAP_REQ_EVENT=7, MAP_FIND_DAT=9, MAP_MOVE_MOT=12;
constexpr int MAP_DATA_ADDRESS=0;
struct { int64_t dat_adr; } map_wrk;
struct { u_char msn_no; } ingame_wrk;
struct { int mode; u_char pos_req[16]; int guard; } ev_wrk;
struct { int mode; u_short pos_req[10]; int guard; } find_wrk;
struct { u_char ev_num, find_num, mot_num; } room_wrk;
struct { struct { u_char room_no; } pr_info; struct { float pos[4]; } move_box; u_char move_mot; } plyr_wrk;
int data[2048], base[13], other[13], resolves, tests;
void *MikuPan_GetHostPointer(int offset) {
    ++resolves;
    assert(offset >= 0 && (size_t)offset < sizeof(data));
    return (char *)data + offset;
}
u_char GetDoorDataRoom(u_char) { return 73; }
bool PosInAreaJudgeSub(int *area,u_short x,u_short y,char type) {
    ++tests;
    assert(type == 2);
    return x >= *area && y == 7;
}
u_char GetPointMoveMotion(float *,u_char);
""" + extract_region(src, "struct MapRoomLookup", "int MissonMapDataLoad(") +
                     extract_function(src, "u_char GetDataRoom(u_char map, u_char room_id)") +
                     extract_region(src, "static int *GetRoomAreas(", "/* /home/") +
                     extract_function(src, "u_char PosInAreaJudge1(") +
                     extract_region(src, "static void GetNowOpenEvent()\n{", "u_char MapCameraCdivideAB(") + r"""
int main() {
    map_wrk.dat_adr = (intptr_t)base;
    for (int i=0;i<13;i++) base[i] = other[i] = 4;
    data[1] = 16; data[2] = 40; data[3] = 40;
    auto ids = (u_char *)&data[4];
    ids[0]=2; ids[1]=5; ids[2]=6;
    data[10] = 200; data[50] = 32;
    for (int i=0;i<32;i++) {
        int n=100+i*8;
        data[11+i]=4*n;
        data[n]=(n+2)*4; data[n+1]=(n+4)*4;
        data[n+2]=i+1000; data[n+3]=0x201; data[n+4]=i;
    }
    assert(GetDataRoom(MAP_DOOR_DAT,5)==73);
    assert(GetDataRoom(255,5)==255);
    assert(GetDataRoom(12,5)==0);
    int before = resolves;
    assert(GetDataRoom(12,5)==0 && GetRoomAreas(12,0)==data+10 && before==resolves);
    assert(GetDataRoom(12,6)==1 && GetDataRoom(12,7)==255);
    ids[1]=7;
    ingame_wrk.msn_no++;
    assert(GetDataRoom(12,7)==0);
    ids[1]=5;
    map_wrk.dat_adr = (intptr_t)other;
    assert(GetDataRoom(12,7)==255);
    ids[1]=7;
    ResetMapLookups();
    assert(GetDataRoom(12,7)==0);
    plyr_wrk.pr_info.room_no=7;
    auto p=plyr_wrk.move_box.pos;
    p[0]=7;
    ev_wrk.guard=find_wrk.guard=12345;
    room_wrk.ev_num=room_wrk.find_num=32;
    for(int x=0;x<32;x++) {
        tests=0; p[2]=x;
        GetNowOpenEvent(); GetNowOpenFindAct(); GetNowPlayerMoveMotion();
        assert(tests==96 && room_wrk.mot_num==32);
        assert(plyr_wrk.move_mot==(u_char)(1000+x));
        for(int i=0;i<16;i++) assert(ev_wrk.pos_req[i]==(i<=x?(u_char)(1000+i):255));
        for(int i=0;i<10;i++) assert(find_wrk.pos_req[i]==(i<=x?1000+i:65535));
        assert(ev_wrk.guard==12345 && find_wrk.guard==12345);
        assert(logs==(x>=10)+(x>=16));
    }
    p[0]=8;
    assert(GetPointMoveMotion(p,7)==255 && GetPointMoveMotion(p,9)==255);
}
""")

    def test_movie(self):
        src = read("graphics/mov/movie.cpp")
        init = extract_function(src, "void initMov(char *bsfilename)\n{")
        self.assertNotIn("SDL_BindAudioStream", init)
        self.assertNotIn("SDL_ResumeAudioDevice", init)
        self.run_cpp(r"""
using SDL_AudioStream = int;
using SDL_AudioDeviceID = int;
using AudioDecoder = int;
struct { int pal_disp_mode; } sys_wrk;
struct { int play_event_sta, play_event_no; } movie_wrk;
struct { int current_frame, ti; } g_vd;
int g_rb, queue, binds, flushes, uploaded, rendered, sub, vib, closed, token, decode = 1;
double clock_sec = 10;
bool g_movie_from_undub, g_movie_pal_fallback, fail_put, fail_flush, pump_eof, pop_empty, skip;
double now_sec() { return clock_sec; }
bool START_PRESSED() { return skip; }
void movVblankPad() {}
void applyMovieAudioGain() {}
bool SDL_BindAudioStream(int,int*) { assert(uploaded == 1); ++binds; return true; }
bool SDL_ResumeAudioDevice(int) { return true; }
int SDL_GetAudioStreamQueued(int*) { return queue; }
bool SDL_FlushAudioStream(int*) {
    ++flushes;
    if (fail_flush) return false;
    queue = 0; return true;
}
bool SDL_PutAudioStreamData(int*,void*,int n) {
    if (fail_put) return false;
    queue += n; return true;
}
void SDL_DestroyAudioStream(int*) { ++closed; }
void SDL_CloseAudioDevice(int) { ++closed; }
void mikupan_decoder_close(int*) { ++closed; }
const char *SDL_GetError() { return "test"; }
bool mikupan_decoder_pump(int*,size_t) { return !pump_eof; }
size_t mikupan_decoder_pop(int*,void*,size_t n) { return pop_empty ? 0 : n; }
int readMpeg(void *,void *) { if (decode == 1) ++g_vd.current_frame; return decode; }
int uploadMovFrame(void *,void *) { uploaded=g_vd.current_frame; return 0; }
void SetMovieSubtitles(int,int n,bool) { sub=n; }
void SceneSetVibrate(int,int n) { vib=n; }
void MakeMovMes() {}
void renderMovFrame(int) {
    assert(uploaded==g_vd.current_frame);
    const bool sixty = g_movie_from_undub || g_movie_pal_fallback;
    assert(sub==(sys_wrk.pal_disp_mode || !sixty ? uploaded : uploaded*5/6));
    assert(vib==(sys_wrk.pal_disp_mode || sixty ? uploaded : uploaded*6/5));
    ++rendered;
}
""" + extract_region(src, "typedef struct AudioState", "//static int readMpeg") +
                     extract_region(src, "static AudioState g_audio_state", "#define IOP_BUFF_SIZE") +
                     extract_region(src, "static void closeMovieAudio()", "static void applyMovieAudioGain") +
                     extract_function(src, "static void feedAudio(void)") +
                     extract_region(src, "static void presentMovFrame()", "static void endMovPlayback(void)\n{") + r"""
void openAudio() {
    g_audio_state.stream = g_audio_state.decoder = &token;
    g_audio_state.device = 1;
    g_audio_state.rate = 1000;
    g_audio_state.channels = 2;
    queue = 0;
}
int main() {
    openAudio();
    g_movie_playback.active=1;
    g_movie_playback.frame_duration=.04;
    feedAudio();
    assert(queue==3000 && !binds);
    decode=0; assert(stepMovPlayback() && !binds && !rendered);
    clock_sec=22; decode=1;
    assert(stepMovPlayback() && binds==1 && uploaded==1 && rendered==1);
    assert(g_movie_playback.start_time==22);
    // Pause with a full queue, then a long stall which drains 500 ms.
    clock_sec+=3;
    assert(stepMovPlayback() && uploaded==1);
    clock_sec+=4; queue=1000;
    assert(stepMovPlayback() && uploaded==4 && rendered==3);
    assert(fabs(clock_sec-g_movie_playback.start_time-.5)<1e-8);
    g_movie_from_undub=true;
    for (int i=0;i<3;i++) assert(stepMovPlayback());
    assert(uploaded==13 && sub==10 && vib==13);
    g_movie_from_undub=false;
    g_movie_pal_fallback=true;
    presentMovFrame();
    assert(sub==10 && vib==13);
    g_movie_pal_fallback=false;
    sys_wrk.pal_disp_mode=1;
    queue=0; clock_sec+=5;
    assert(stepMovPlayback() && uploaded==16 && binds==1);
    assert(fabs(clock_sec-g_movie_playback.start_time-.75)<1e-8);
    fail_put=true; queue=0; feedAudio(); feedAudio();
    assert(logs==1 && closed==3 && !g_audio_state.stream && !g_audio_state.submitted);
    clock_sec+=5;
    assert(stepMovPlayback() && uploaded==17);
    openAudio(); queue=-1;
    assert(!audioQueuedBytes() && closed==6 && logs==2);
    openAudio(); queue=24; g_audio_state.submitted=4000; pump_eof=true;
    feedAudio();
    assert(g_audio_state.eof && flushes==1 && queue==0);
    assert(movieFrameWait(clock_sec)<0 && g_audio_state.clock_finished);
    assert(movieFrameWait(clock_sec+2)==0);
    pump_eof=false; pop_empty=true; fail_flush=true;
    openAudio(); queue=24; g_audio_state.eof=0; g_audio_state.clock_finished=false;
    feedAudio();
    assert(g_audio_state.eof && flushes==2 && g_audio_state.clock_finished);
    pop_empty=false; fail_flush=false;
    skip=true; g_movie_playback.tick=31;
    assert(!stepMovPlayback());
    movie_wrk.play_event_sta=7; decode=2;
    assert(stepMovPlayback() && g_movie_playback.draining_audio);
    assert(!stepMovPlayback());
}
""")

    def test_mirror(self):
        mirror = read("graphics/graph3d/mirror.cpp")
        renderer = read("mikupan/rendering/mikupan_renderer.cpp")
        draw = extract_function(mirror, "void MirrorDraw(")
        self.assertLess(draw.index("MirrorSceneChanged(camera)"), draw.index("MikuPan_ShouldUpdateMirrorTextureEx"))
        self.run_cpp(r"""
struct SgCAMERA { float fov, nearz, farz, ax, ay, cx, cy, zmin, zmax; } cam;
constexpr int PANI_RUN_L=5, PANI_RUN_R=6, PANI_RUN_UP_LONG_L=69, PANI_RUN_DOWN_SHORT_R=76;
struct { int anime_no; struct { float pos[3], rot[3]; } move_box; } plyr_wrk;
struct { struct { int spot_num; struct { float direction[3], pos[3]; } spot[1]; } mylight[1]; } room_wrk;
struct { float pos[3], rotate[3]; u_short furn_no,id; u_char room_id; } furn_wrk[60];
struct { int req; } cmove_ctrl[10];
struct { int stat; } mim_chodo[20];
bool door;
bool IsDoorOpenCtrlMode() { return door; }
int MikuPan_HasMirrorTexture() { return 1; }
constexpr int MIKUPAN_FRAME_ADAPTIVE_60=1;
struct { struct { int frame_rate_mode; } renderer; } mikupan_configuration={{1}};
""" + extract_region(mirror, "static float MirrorDistanceSquared(", "\n#endif\n\nvoid MirrorDraw") +
                     extract_region(renderer, "static int g_mirror_cache_valid", "static unsigned int g_scene_history_id") +
                     extract_function(renderer, "void MikuPan_InvalidateMirrorReuse()") +
                     extract_function(renderer, "int MikuPan_ShouldUpdateMirrorTextureEx(") +
                     extract_function(renderer, "void MikuPan_MarkMirrorTextureUpdated(") + r"""
bool refresh(int frame) {
    float p[3]={},i[3]={};
    if (MirrorSceneChanged(&cam)) MikuPan_InvalidateMirrorReuse();
    if (!MikuPan_ShouldUpdateMirrorTextureEx(frame,&cam,2,0,p,i,0,1,2,3,4)) return false;
    MikuPan_MarkMirrorTextureUpdated(frame,&cam,2,p,i,0,1,2,3,4);
    return true;
}
int main() {
    cam.fov=65;
    auto &spot=room_wrk.mylight[0].spot[0];
    room_wrk.mylight[0].spot_num=1;
    spot.direction[2]=3000;
    for (int n=0;n<=120;n++) {
        if (n>60) plyr_wrk.move_box.pos[0]+=5.5f;
        spot.pos[0]=plyr_wrk.move_box.pos[0]+(n%2);
        spot.direction[1]=float(n%2);
        assert(refresh(n)==(n%2==0));
    }
    spot.direction[0]=53; assert(refresh(121));
    spot.pos[1]+=40; assert(refresh(122));
    plyr_wrk.move_box.rot[1]+=.15f; assert(refresh(123));
    plyr_wrk.move_box.pos[2]+=30; assert(refresh(124));
    door=true; assert(refresh(125) && refresh(126));
    door=false; assert(refresh(127));
    furn_wrk[59].rotate[1]+=.01f; assert(refresh(128));
    furn_wrk[59].pos[2]+=1; assert(refresh(129));
    cam.fov+=.01f; assert(refresh(130));
    cam.nearz+=1; assert(refresh(131));
    cmove_ctrl[9].req=1; assert(refresh(132));
    cmove_ctrl[9].req=0; assert(refresh(133));
    mim_chodo[19].stat=2; assert(refresh(134) && refresh(135));
    mim_chodo[19].stat=1; assert(refresh(136) && !refresh(137));
    assert(refresh(138));
    plyr_wrk.anime_no=PANI_RUN_R;
    plyr_wrk.move_box.pos[0]+=10; assert(refresh(139));
}
""")

    def test_character_siblings(self):
        src = read("graphics/graph3d/gra3d.cpp")
        self.run_cpp(r"""
#include <algorithm>
#define __ARM_NEON__ 1
#define MIKUPAN_PERF_SCOPE(x)
using uint8x16_t = unsigned char __attribute__((vector_size(16)));
using half8 = unsigned char __attribute__((vector_size(8)));
using pair32 = unsigned __attribute__((vector_size(8)));
struct Quad { uint8x16_t val[4]; };
Quad vld1q_u8_x4(const uint8_t *p) { Quad v; memcpy(&v,p,64); return v; }
void vst1q_u8_x4(uint8_t *p,Quad v) { memcpy(p,&v,64); }
uint8x16_t veorq_u8(uint8x16_t a,uint8x16_t b) { return a^b; }
uint8x16_t vorrq_u8(uint8x16_t a,uint8x16_t b) { return a|b; }
half8 vget_low_u8(uint8x16_t a) { half8 r; memcpy(&r,&a,8); return r; }
half8 vget_high_u8(uint8x16_t a) { half8 r; memcpy(&r,(char *)&a+8,8); return r; }
half8 vorr_u8(half8 a,half8 b) { return a|b; }
pair32 vreinterpret_u32_u8(half8 a) { pair32 r; memcpy(&r,&a,8); return r; }
pair32 vpmax_u32(pair32 a,pair32 b) { return pair32{std::max(a[0],a[1]),std::max(b[0],b[1])}; }
unsigned vget_lane_u32(pair32 a,int i) { return a[i]; }
struct SgCAMERA {} camera;
struct SgCOORDUNIT { unsigned matrix[16], lwmtx[16]; int parent, flg; } *base;
SgCOORDUNIT *GetCoordPParent(SgCOORDUNIT *p) { return base+p->parent; }
void sceVu0CopyMatrix(unsigned *o,unsigned *a) { memcpy(o,a,64); }
int products;
// A deterministic, bit-sensitive product surrogate isolates reuse decisions.
void sceVu0MulMatrix(unsigned *o,unsigned *a,unsigned *b) {
    ++products;
    for (int i=0;i<16;++i) o[i]=a[i]^b[i];
}
""" + extract_region(src, "void SetLWS(SgCOORDUNIT *cp,", "static inline void CalcFurnitureCoordinate(") + r"""
int main() {
    for(int bit=-1;bit<512;bit++) {
        SgCOORDUNIT ref[7]={}, opt[7];
        ref[0].parent=ref[1].parent=ref[2].parent=4;
        ref[3].parent=5;
        ref[4].matrix[0]=0x80000000u;
        ref[5].matrix[0]=0x7fc00001u;
        ref[6].parent=2;
        if(bit>=0) ref[1].matrix[bit/32]=1u<<(bit%32);
        memcpy(opt,ref,sizeof(opt));
        base=ref; CalcCoordinate(ref,7);
        products=0; base=opt; CalcCharacterCoordinate(opt,7);
        assert(!memcmp(ref,opt,sizeof(opt)));
        assert(products==(bit<0 ? 3 : 5));
        // A later pose pass must see cloth/attachment edits independently.
        opt[2].matrix[7]=ref[2].matrix[7]=0x7fc00002u;
        base=ref; CalcCoordinate(ref,7);
        base=opt; CalcCharacterCoordinate(opt,7);
        assert(!memcmp(ref,opt,sizeof(opt)));
    }
}
""")


if __name__ == "__main__":
    unittest.main()
