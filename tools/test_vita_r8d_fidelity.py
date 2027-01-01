#!/usr/bin/env python3
"""Exercise the actual 8D routines with small host-side packet and GPU stubs."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[1] / "src/graphics"


def read(name):
    return (SRC / name).read_text(encoding="utf-8")


def function(src, name):
    start = src.index(name + "(")
    return src[start:src.index("\n}", start) + 2] + "\n"


gra = read("graph3d/gra3d.cpp")
shadow = read("graph3d/shadow.cpp")
mime = read("motion/mime.cpp")
skin = read("graph3d/sg_skin_inline.h")

common = r"""
#include <cassert>
#include <cstring>
#include <cmath>
#include <random>
#include <cstdint>
#include <cstdio>
using std::isfinite;
using u_int = unsigned int;
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = sceVu0FVECTOR[4];
#define MIKUPAN_VITA_HARDWARE 1
"""

mirror = r"""
struct SgCAMERA {} camera;
struct HeaderSection { int kind = 2; } rooms[2];
struct { HeaderSection *near_sgd; } room_addr_tbl[256];
struct { int disp_no[2]; } room_wrk = {{4, 9}};
struct { int mirror_flg; } map_wrk;
struct { struct { float pos[4]; } move_box; } plyr_wrk;
enum { R008_KAIROU=8, RO26_OYASHIRO=26, MIKUPAN_DRAW_SOURCE_MIRROR_PASS=1 };
int mir_reflect_flg, mir_room_workno = 77, disp3d_mirror = 1;
bool hidden;
int seen, expected, resets;
bool Gra3dHiddenVisualTick() { return hidden; }
void SetWScissorBox(int) {}
void ReSetWScissorBox() {}
void CalcReflectLight() { assert(mir_room_workno == 77); ++resets; }
int MikuPan_DrawSourcePush(int, int room, int slot) {
    assert(room_wrk.disp_no[slot] == room);
    return expected = slot;
}
void MikuPan_DrawSourcePop(int) { assert(mir_room_workno == 77); }
void callback() { assert(mir_room_workno == expected); seen |= 1 << expected; }
void MirrorDraw(SgCAMERA *cam, HeaderSection *hs, void (*draw)()) {
    assert(cam == &camera && hs == rooms + expected);
    draw();
}
""" + function(gra, "static void Gra3dDrawMirrorRooms") + r"""
void test_mirrors() {
    for (int mask=0; mask<4; ++mask) for (bool skip : {false,true}) {
        room_addr_tbl[4].near_sgd = (mask & 1) ? rooms : nullptr;
        room_addr_tbl[9].near_sgd = (mask & 2) ? rooms+1 : nullptr;
        seen = resets = 0;
        hidden = skip;
        Gra3dDrawMirrorRooms(&camera, callback);
        assert(mir_room_workno == 77 && seen == (skip ? 0 : mask));
        assert(map_wrk.mirror_flg == !!mask && resets == __builtin_popcount(seen));
    }
    hidden = false;
    room_wrk.disp_no[1] = RO26_OYASHIRO;
    room_addr_tbl[RO26_OYASHIRO].near_sgd = rooms+1;
    seen = 0;
    Gra3dDrawMirrorRooms(&camera, callback);
    assert(seen == 1);
}
"""

animation = r"""
struct ANI_CTRL { u_int *mdl_p, *tanm_p; };
struct { u_int *mdl_p; int offset; } ene_vram_ctrl[4];
struct { int count; } sys_wrk;
int lookups, uploads, received, frame;
bool bad;
u_int data[8] = {};
void *GetFileInPak(u_int *pack, int n) {
    assert(n >= 0 && n < 8 && (unsigned)n < *pack);
    ++lookups;
    return bad ? nullptr : data + n;
}
void SetManmdlTm2(u_int *p, int offset, int mode) {
    assert(mode == 0 && p);
    frame = p - data;
    received = offset;
    ++uploads;
}
""" + function(read("motion/mdlwork.cpp"), "void motEneTexAnm") + r"""
void test_animation() {
    u_int model, pack = 8;
    ANI_CTRL actor{&model,&pack};
    for (int i=0; i<4; ++i) {
        ene_vram_ctrl[i] = {&model, 123+i};
        motEneTexAnm(&actor, 9);
        assert(uploads == i+1 && received == 123+i && frame == 0);
        ene_vram_ctrl[i] = {};
    }
    motEneTexAnm(&actor, 9);
    motEneTexAnm(nullptr, 9);
    assert(uploads == 4 && lookups == 4);
    ene_vram_ctrl[3] = {&model, 77};
    pack = 0;
    motEneTexAnm(&actor, 9);
    assert(uploads == 4 && lookups == 4);
    pack = 8; bad = true;
    motEneTexAnm(&actor, 9);
    assert(uploads == 4 && lookups == 5);
    bad = false;
    for (sys_wrk.count=1; sys_wrk.count<=28; ++sys_wrk.count) {
        motEneTexAnm(&actor, 9);
        assert(frame == 7 - std::abs(7 - ((sys_wrk.count+1)/2)%14));
    }
    pack = 1; sys_wrk.count = 1;
    motEneTexAnm(&actor, 9);
    assert(uploads == 32 && lookups == 33);
    actor.tanm_p = nullptr;
    motEneTexAnm(&actor, 9);
}
"""

bounds = r"""
void test_height() {
    sceVu0FVECTOR points[8]{}, center{};
    struct Handle { sceVu0FVECTOR *bbox; } handle{points}, *shandle = &handle;
    points[0][1] = points[5][1] = -10;
    points[7][1] = 90;
""" + next(line for line in gra.splitlines() if "center[1] = shandle->bbox" in line) + r"""
    assert(std::abs(center[1]-20.f) < 0.00001f);
}
""" + function(shadow, "static bool ShadowReceiverOutside") + r"""
void test_projection() {
    sceVu0FVECTOR box[8];
    sceVu0FMATRIX model = {{1},{0,1},{0,0,1},{0,0,0,1}};
    float proj[16] = {1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    auto outside = [&] { return ShadowReceiverOutside(box, model, proj); };
    for (int i=0; i<8; ++i) {
        for (int j=0; j<3; ++j) box[i][j] = i & (1<<j) ? 0.5f : -0.5f;
        box[i][3] = 1;
    }
    assert(!outside());
    assert(!ShadowReceiverOutside(box, model, nullptr));
    for (int axis=0; axis<3; ++axis) for (float sign : {-1.f,1.f}) {
        for (float d : {1.f,1.5f,1.50001f,2.f}) {
            model[3][axis] = d*sign;
            assert(outside() == (d == 2));
        }
        proj[12+axis] = -2.f*sign;
        assert(!outside());
        proj[12+axis] = 0;
        for (float bad : {NAN, INFINITY, -INFINITY}) {
            for (int k=0; k<4; ++k) {
                float save = box[7][k];
                box[7][k] = bad;
                assert(!outside());
                box[7][k] = save;
            }
            proj[12] = bad;
            assert(!outside());
            proj[12] = 0;
        }
        proj[3] = .25f;
        assert(!outside());
        proj[3] = 0;
        model[3][axis] = 0;
    }
    // A wide box can cover the entire map with all eight vertices outside.
    model[0][0] = model[1][1] = model[2][2] = 4;
    assert(!outside());
    // Axis permutation plus nonuniform projection and translation.
    model[0][0] = model[1][1] = 0;
    model[1][0] = 2; model[0][1] = -3; model[3][0] = 4;
    proj[0] = .5f;
    assert(outside());
    proj[12] = -2;
    assert(!outside());
    // Validate every rejection against double-precision common-plane tests,
    // including shear, nonuniform scaling and large translations.
    std::mt19937 rng(933);
    std::uniform_real_distribution<float> f(-1,1);
    int rejected = 0;
    for (int pass=0; pass<20000; ++pass) {
        for (int j=0; j<3; ++j) {
            for (int k=0; k<3; ++k) {
                model[k][j] = f(rng)*100;
                proj[k*4+j] = f(rng)*.01f;
            }
            model[3][j] = f(rng)*30000;
        }
        for (int j=0; j<3; ++j) {
            proj[12+j] = f(rng)*2;
            for (int k=0; k<3; ++k)
                proj[12+j] -= model[3][k]*proj[k*4+j];
        }
        if (!outside()) continue;
        ++rejected;
        int common = 63;
        for (auto &v : box) {
            int mask = 0;
            for (int j=0; j<3; ++j) {
                double clip = proj[12+j];
                for (int k=0; k<3; ++k) {
                    double world = model[3][k];
                    for (int l=0; l<3; ++l) world += double(v[l])*model[l][k];
                    clip += world*proj[k*4+j];
                }
                if (clip < -1) mask |= 1 << (j*2);
                if (clip > 1) mask |= 2 << (j*2);
            }
            common &= mask;
        }
        assert(common);
    }
    assert(rejected > 1000 && rejected < 19000);
}
"""

timing = r"""
namespace timing {
#define __vita__ 1
enum { MIKUPAN_FRAME_VARIABLE, MIKUPAN_FRAME_FULL_30, MIKUPAN_FRAME_ADAPTIVE_60 };
enum { INGAME_MODE_NOMAL, INGAME_MODE_EVENT, INGAME_MODE_SPECIAL_EVENT,
       INGAME_MODE_AREA_MOVE, INGAME_MODE_GET_ITEM, INGAME_MODE_WANDER_SOUL,
       INGAME_MODE_GHOST_DEAD, INGAME_MODE_SGST_DISP, INGAME_MODE_LOAD_START };
enum { GAME_MODE_INGAME=1, INGAME_STTS_DSP3D_OFF=32, PAUSE_MODE_NO_REQ=0, PHOTO_MODE_NO_REQ=0 };
struct { struct { int frame_rate_mode; } renderer; } mikupan_configuration;
struct { int room_no; } room_wrk;
struct { int movie_on; } ev_wrk;
struct { int game_mode, reset; } sys_wrk{GAME_MODE_INGAME,0};
struct { int play_event_sta; } movie_wrk;
struct { int stts, mode; } ingame_wrk;
struct { int mode; } pause_wrk, photo_wrk;
int pic_save_flag, furn_disp_flg, mikupan_game_initialized=1;
int options, load, save, setup, throttled;
bool mikupan_hidden_game_tick, pending;
bool LoadUncoverPending() { return pending; }
bool MikuPan_GPUFullSpeedInBackoff(bool enabled,int) { return enabled && throttled; }
bool MikuPan_RmlOptionsIsOpen() { return options; }
bool MikuPan_RmlSaveLoadIsOpen() { return load; }
bool MikuPan_RmlSavePointIsOpen() { return save; }
bool MikuPan_RmlDataSetupIsOpen() { return setup; }
""" + function(read("../main/main.cpp"), "static int MikuPan_PacingKey") + \
    function(read("../main/main.cpp"), "static bool MikuPan_FullSpeedEligible") + \
    function(gra, "static inline int Gra3dHiddenVisualTick") + r"""
void test() {
    assert(!MikuPan_FullSpeedEligible());
    for (int mode : {MIKUPAN_FRAME_FULL_30, MIKUPAN_FRAME_ADAPTIVE_60}) {
        mikupan_configuration.renderer.frame_rate_mode = mode;
        for (int *gate : {&pic_save_flag, &photo_wrk.mode, &pause_wrk.mode, &sys_wrk.reset,
                          &movie_wrk.play_event_sta, &options, &save, &load, &setup}) {
            assert(MikuPan_FullSpeedEligible());
            *gate = 1;
            assert(!MikuPan_FullSpeedEligible());
            *gate = 0;
        }
        throttled = 1;
        assert(MikuPan_FullSpeedEligible() == (mode == MIKUPAN_FRAME_ADAPTIVE_60));
        throttled = 0;
        for (int event : {INGAME_MODE_EVENT, INGAME_MODE_SPECIAL_EVENT}) {
            ingame_wrk.mode = event;
            // EventSceneCtrl sets both bits when SceneDraw takes over from gra3dDraw.
            ingame_wrk.stts = INGAME_STTS_DSP3D_OFF | 0x08;
            ev_wrk.movie_on = 4;
            assert(MikuPan_FullSpeedEligible() && "real-time cutscene lost full speed");
            mikupan_configuration.renderer.frame_rate_mode = MIKUPAN_FRAME_VARIABLE;
            assert(!MikuPan_FullSpeedEligible());
            mikupan_configuration.renderer.frame_rate_mode = mode;
            throttled = 1;
            assert(MikuPan_FullSpeedEligible());
            throttled = 0;
            for (int *gate : {&movie_wrk.play_event_sta, &pause_wrk.mode, &sys_wrk.reset}) {
                *gate = 1;
                assert(!MikuPan_FullSpeedEligible());
                *gate = 0;
            }
            for (int state : {0, 1, 2, 3, 4, 5}) {
                ev_wrk.movie_on = state;
                ingame_wrk.stts = INGAME_STTS_DSP3D_OFF;
                assert(MikuPan_FullSpeedEligible() == (state == 4));
                ingame_wrk.stts = 0;
                assert(MikuPan_FullSpeedEligible() == (state <= 2 || state == 4));
            }
            ev_wrk.movie_on = 0;
            ingame_wrk.stts = INGAME_STTS_DSP3D_OFF;
            furn_disp_flg = 1;
            assert(MikuPan_FullSpeedEligible());
            furn_disp_flg = 0;
            ingame_wrk.stts = 0;
        }
        ingame_wrk.mode = INGAME_MODE_LOAD_START;
        assert(!MikuPan_FullSpeedEligible());
        ev_wrk.movie_on = 4;
        assert(!MikuPan_FullSpeedEligible());
        ingame_wrk.mode = INGAME_MODE_NOMAL;
        assert(!MikuPan_FullSpeedEligible());
        ev_wrk.movie_on = 0;
        for (bool h : {false,true}) for (bool p : {false,true}) {
            pending=p; mikupan_hidden_game_tick=h;
            assert(Gra3dHiddenVisualTick() == (h && !p));
        }
    }
}
#undef __vita__
}
"""

# On non-ARM hosts model A9's separate multiply and add with compiler vectors.
# This checks lane selection and bit preservation without requiring a target SDK.
math_tests = r"""
#if defined(__ARM_NEON) && !defined(__aarch64__)
#include <arm_neon.h>
#else
using float32x4_t = float __attribute__((vector_size(16)));
using float32x2_t = float __attribute__((vector_size(8)));
using uint32x4_t = unsigned __attribute__((vector_size(16)));
float32x4_t vld1q_f32(const float *p) { float32x4_t v; memcpy(&v,p,16); return v; }
void vst1q_f32(float *p, float32x4_t v) { memcpy(p,&v,16); }
float32x4_t vbslq_f32(uint32x4_t m, float32x4_t a, float32x4_t b) {
    return (float32x4_t)((m & (uint32x4_t)a) | (~m & (uint32x4_t)b));
}
float32x2_t vget_low_f32(float32x4_t v) { return float32x2_t{v[0],v[1]}; }
float32x2_t vget_high_f32(float32x4_t v) { return float32x2_t{v[2],v[3]}; }
float32x2_t vdup_n_f32(float v) { return float32x2_t{v,v}; }
float32x2_t vdup_lane_f32(float32x2_t v, int i) { return vdup_n_f32(v[i]); }
float32x4_t vsetq_lane_f32(float v, float32x4_t a, int i) { a[i]=v; return a; }
#define vmulq_lane_f32(a,b,i) ((a)*(b)[i])
#define vmlaq_lane_f32(a,b,c,i) ((a)+(b)*(c)[i])
#define vmlaq_n_f32(a,b,c) ((a)+(b)*(c))
#define vsub_f32(a,b) ((a)-(b))
#define vmul_f32(a,b) ((a)*(b))
#define vaddq_f32(a,b) ((a)+(b))
#endif
#define SG_SKIN_USE_NEON 1
struct MIME_DAT { sceVu0FVECTOR *pkt, *vtx; unsigned vtx_num; };
struct MIME_CTRL { MIME_DAT *mdat; };
int bumps;
void mimBumpRigidPoseEpoch() { ++bumps; }
sceVu0FMATRIX work_matrix_0, work_matrix_1;
""" + function(mime, "void mimClearVertex") + function(mime, "static inline void mimBlendBlock") + \
    function(skin, "static inline float32x4_t SgSkinNeonRot") + \
    function(skin, "template<bool normals>\nstatic inline void SgSkinCalcList") + \
    function(read("graph3d/libsg.cpp"), "void calc_skinned_position") + r"""
struct Bone { sceVu0FMATRIX lwmtx; } lcp[3];
struct VERTEXLIST { int list_num; struct { int cn0,cn1,vIdx; } lists[3]; };
struct PHEAD { VERTEXLIST *pWeightedList; sceVu0FVECTOR *pWeightedVertex; } *lphead;
sceVu0FVECTOR vertex_buffer[64];
int invalidated;
bool vector_mode;
bool MikuPan_VertexNeonMatchesScalar() { return vector_mode; }
void _CalcWeightedVertexSM(float *p, sceVu0FVECTOR *v) { calc_skinned_position(p,v); }
void MikuPan_SgInvalidateVnBuffer() { ++invalidated; }
void *MikuPan_GetHostPointer(void *p) { return p; }
void _SetLWMatrix0(sceVu0FMATRIX m) { memcpy(work_matrix_0,m,sizeof(work_matrix_0)); }
void _SetLWMatrix1(sceVu0FMATRIX m) { memcpy(work_matrix_1,m,sizeof(work_matrix_1)); }
""" + function(shadow, "void CalcVertexBufferShadow") + r"""
void test_math() {
    std::mt19937 rng(92773);
    std::uniform_real_distribution<float> f(-32.f,32.f);
    sceVu0FVECTOR pkt[64], ref[64], source[128];
    VERTEXLIST list = {3, {{0,1,7},{2,1,0},{1,2,57}}};
    PHEAD header{&list,source};
    lphead = &header;
    unsigned prim[4] = {};
    CalcVertexBufferShadow(prim);
    assert(!invalidated);
    prim[3] = 1;
    for (int pass=0; pass<256; ++pass) {
        for (auto &b : lcp) for (auto &c : b.lwmtx) for (float &v : c) v = f(rng);
        for (auto &p : source) for (float &v : p) v = f(rng);
        for (auto &p : ref) for (float &v : p) v = f(rng);
        ref[0][3] = -0.f; ref[1][3] = NAN;
        MIME_DAT dat{pkt,ref,64};
        MIME_CTRL ctrl{&dat};
        mimClearVertex(&ctrl);
        assert(bumps == pass+1 && !memcmp(ref,pkt,sizeof(pkt)));
        unsigned n = pass%65;
        float weight = f(rng);
        mimBlendBlock(pkt,source,n,weight);
        for (unsigned i=0; i<n; ++i) for (int j=0; j<3; ++j)
            ref[i][j] += source[i][j]*weight;
        assert(!memcmp(ref,pkt,sizeof(pkt)));
        vector_mode = pass & 1;
        CalcVertexBufferShadow(prim);
        assert(invalidated == pass+1);
        assert(!memcmp(work_matrix_0,lcp[1].lwmtx,sizeof(work_matrix_0)));
        assert(!memcmp(work_matrix_1,lcp[2].lwmtx,sizeof(work_matrix_1)));
        for (int i=0; i<64; ++i) {
            _SetLWMatrix0(lcp[i<7 ? 0 : 1].lwmtx);
            _SetLWMatrix1(lcp[i<7 ? 1 : 2].lwmtx);
            calc_skinned_position(ref[i],source+2*i);
        }
        assert(!memcmp(ref,vertex_buffer,sizeof(ref)));
    }
}
"""


class Fidelity(unittest.TestCase):
    def test_packets_and_math(self):
        main = """
int main() {
    test_mirrors();
    test_animation();
    test_height();
    test_projection();
    test_math();
    timing::test();
}
"""
        with tempfile.TemporaryDirectory(prefix="r8d-") as tmp:
            src = Path(tmp) / "fidelity.cpp"
            exe = src.with_suffix("")
            src.write_text(common + mirror + animation + bounds + math_tests + timing + main,
                           encoding="utf-8")
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=gnu++20", "-O2", "-fno-fast-math", "-ffp-contract=off",
                    "-fno-strict-aliasing", "-UNDEBUG", "-g"]
            san = os.environ.get("MIKUPAN_SANITIZE")
            if san:
                cmd += ["-fsanitize=" + san, "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer"]
            subprocess.run(cmd + [str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
