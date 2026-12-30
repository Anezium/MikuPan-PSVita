#!/usr/bin/env python3
"""Exercise the production EU Vita lighting and texture-packet paths on a host."""

import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

import test_vita_opt60_room3d as room
from test_vita_opt60_mirror_shadow import function, section, GRAPH, RENDER, SRC

DEPS = Path(os.environ.get("FFV_DEPS_DIR", Path.home() / "vita-j0/fatal-frame/deps"))
SG = (GRAPH / "sglight.cpp").read_text(encoding="utf-8")
DMA = (GRAPH / "sgdma.cpp").read_text(encoding="utf-8")
SUP = (GRAPH / "sgsup.cpp").read_text(encoding="utf-8")
LIGHT = (RENDER / "mikupan_lighting.cpp").read_text(encoding="utf-8")


def arm_syntax(database):
    commands = json.loads(database.read_text(encoding="utf-8"))
    for source in (GRAPH / "sglight.cpp", GRAPH / "sgsup.cpp", GRAPH / "sgdma.cpp",
                   RENDER / "mikupan_lighting.cpp"):
        entry, = [e for e in commands if e["file"].endswith("/" + source.name)
                  and Path(e["file"]).resolve() == source
                  and "-DBUILD_EU_VERSION=1" in e["command"]]
        args = shlex.split(entry["command"])
        i = args.index("-o")
        del args[i:i+2]
        args[args.index("-c")] = "-fsyntax-only"
        subprocess.run(args, cwd=entry["directory"], check=True)
        print("ARM syntax OK", source.name, flush=True)


class Lighting(unittest.TestCase):
    def run_cpp(self, body, pool=False):
        with tempfile.TemporaryDirectory(prefix="r8a-") as tmp:
            src = Path(tmp) / "test.cpp"
            exe = src.with_suffix("")
            src.write_text("""#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#define __vita__ 1
#define MIKUPAN_USE_GXM_BACKEND 1
""" + body, encoding="utf-8")
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=gnu++20", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                    "-fno-strict-aliasing", "-I", str(DEPS / "cglm/include"), "-I", str(GRAPH)]
            if os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-no-pie",
                        "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            if pool:
                cmd += ["-pthread", str(GRAPH / "sg_lightpool.cpp")]
            subprocess.run(cmd + [str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=60)

    def test_texture_passes(self):
        self.run_cpp(r"""
struct TextureAnimation { u_char TexNum, pads, AnmON, AnmStep, AnmCnt, AnmLoop; };
struct { unsigned count; } sys_wrk;
struct SgCOORDUNIT { alignas(16) float m[16]; } coord, *lcp;
struct HeaderSection { unsigned primitives[16], blocks = 2; } nearModel, ss;
struct { unsigned disp_no[2] = {0,255}; } room_wrk;
struct { void *near_sgd, *ss_sgd; } room_addr_tbl[64] = {{&nearModel,&ss}};
int frame, loads, blocks, blocksm, write_flg, write_counter, write_coord;
bool visible;
unsigned *save_tri2_pointer, *save_bw_pointer, *pGroupPacket;
int loadbw_flg;
using sceDmaTag = unsigned;
using qword = unsigned;
void *sgd_top_addr;
void info_log(...) { assert(false); }
void ClearMaterialCache(...) {}
void SetUpSortUnit() {}
void GsImageProcess(...) {}
void LoadTRI2Files(unsigned *p) { assert(p != (u_int *)0xFFFFFFFF); }
void SgSortUnitPrimP(...) { ++blocks; }
#define MIKUPAN_VITA_HARDWARE 1
enum { MIKUPAN_DRAW_SOURCE_ROOM_NEAR, MIKUPAN_DRAW_SOURCE_ROOM_SS, FURNITURE };
struct MikuPan_DrawSourceState { int kind; };
int kind, clip_value_check, wscissor_flg, SgSpotNum, builds, batched;
bool mirror, overlay;
bool MikuPan_IsMirrorReflectionPass() { return mirror; }
bool MikuPan_IsBoundingBoxRendering() { return overlay; }
void MikuPan_DrawSourceGetCurrent(MikuPan_DrawSourceState *s) { s->kind=kind; }
void BuildRoomSpotPlanes(float (*p)[2]) { p[0][0]=++builds; }
void SortPresetBlock(unsigned *, const float (*p)[2]) {
    ++blocks;
    if (p) { assert(p[0][0]==builds); ++batched; }
}
SgCOORDUNIT *GetCoordP(...) { return &coord; }
bool SgShouldPrepareMesh() { return visible; }
unsigned *GetTopProcUnitHeaderPtr(HeaderSection *h, int) { return h->primitives; }
unsigned *GetNextProcUnitHeaderPtr(unsigned *p) { return p + *p; }
bool MikuPan_BakedTexture_IsList(unsigned *p) { return p[0] == 123; }
void MikuPan_BakedTexture_SetAnimationFrame(int n) { frame = n; }
void MikuPan_BakedTexture_LoadList(unsigned *) { ++loads; }
""" + section(DMA, "void SelectTextureAnimationFrame(", "MIKUPAN_NAMESPACE_END")
            + function(SUP, "static bool CanBatchRoomPlanes")
            + function(SUP, "void SgSortPreProcessP") + function(SUP, "void SgSortUnitP") + r"""
TextureAnimation &init(HeaderSection &h) {
    auto p = h.primitives;
    memset(p, 0, sizeof(h.primitives));
    p[0]=14; p[1]=12; p[5]=123;
    auto &a = *(TextureAnimation *)(p+2);
    a={5,4,1,16,0,1};
    return a;
}
unsigned reference(TextureAnimation &a) {
    if (!a.AnmON) return a.AnmCnt;
    unsigned f = a.AnmCnt++ * (a.AnmStep ? a.AnmStep : 16) / 16;
    if (f < a.TexNum) return f;
    if (!a.AnmLoop) a.AnmON=0;
    a.AnmCnt=0;
    return 0;
}
int main() {
    auto &a=init(nearModel), &b=init(ss);
    SgSortUnitP(&nearModel,-1);
    assert(a.AnmCnt==1 && b.AnmCnt==1 && !blocks && loads==1);
    visible=true;
    ++sys_wrk.count;
    for (auto *model : {&nearModel, &ss, &nearModel, &ss}) {
        SgSortUnitP(model,-1);
        assert(frame==1);
        frame=-1;
        SelectTextureAnimationFrame(model->primitives);
        assert(frame==1);
    }
    assert(blocks==4 && loads==3 && a.AnmCnt==2 && b.AnmCnt==2);
    SgSortUnitP(&nearModel,0);
    assert(a.AnmCnt==2 && frame==1 && loads==3);
    nearModel.blocks=5;
    SgSpotNum=16;
    SgSortUnitP(&nearModel,-1);
    kind=MIKUPAN_DRAW_SOURCE_ROOM_SS;
    SgSortUnitP(&nearModel,-1);
    assert(builds==2 && batched==8);
    kind=FURNITURE; SgSortUnitP(&nearModel,-1); kind=MIKUPAN_DRAW_SOURCE_ROOM_NEAR;
    mirror=true; SgSortUnitP(&nearModel,-1); mirror=false;
    overlay=true; SgSortUnitP(&nearModel,-1); overlay=false;
    clip_value_check=1; SgSortUnitP(&nearModel,-1); clip_value_check=0;
    wscissor_flg=1; SgSortUnitP(&nearModel,-1); wscissor_flg=0;
    SgSpotNum=17; SgSortUnitP(&nearModel,-1);
    SgSpotNum=0; SgSortUnitP(&nearModel,-1);
    assert(builds==2 && batched==8);
    a.AnmON=0; a.AnmCnt=4;
    LoadTextureAnimation(nearModel.primitives);
    assert(frame==4 && a.AnmCnt==4);
    for (int step : {0,1,7,8,16,17,255})
    for (int n : {0,1,7,127,255})
    for (int loop : {0,1})
    for (int initial : {0,2,254,255}) {
        init(nearModel);
        a.AnmStep=step; a.TexNum=n; a.AnmLoop=loop; a.AnmCnt=initial;
        TextureAnimation ref=a;
        unsigned tick=0xfffffffeu;
        for (int gap : {1,1,2,8,11,255,256,5003}) {
            unsigned f=0;
            for (int j=0;j<gap;++j) f=reference(ref);
            tick+=gap;
            sys_wrk.count=tick;
            for (int pass=0;pass<3;++pass) {
                LoadTextureAnimation(nearModel.primitives);
                assert(frame==int(f) && !memcmp(&a,&ref,sizeof(a)));
            }
        }
    }
}
""")


    def test_pool_shared_chain(self):
        for name in ("SetPreRenderTYPE0", "SetPreRenderTYPE2", "SetPreRenderTYPE2F",
                     "ClearPreRenderMeshData"):
            path = function(SG, "void " + name)
            self.assertLess(path.index("SgFlushLightPool();"), path.index("GetNextUnpackAddr("))
        gray = function(SG, "static bool TryPreRenderMesh")
        self.assertLess(gray.index("SgFlushLightPool();"), gray.index("prim[0] == 1"))
        self.run_cpp(r"""
#include "sg_lightpool.h"
#include <atomic>
#include <thread>
using sceVu0FVECTOR = float[4];
using Vec = float[4];
int MikuPan_SgLightPoolWorkers=2, SgPointGroupNum=1, SgSpotGroupNum, loadbw_flg;
bool reset_preset_colors;
unsigned vn[14+6*128], *vuvnprim=vn;
float __work_matrix_0[3][4], __work_matrix_1[4][4];
template<bool> void Transform(float *, const sceVu0FVECTOR *) {}
""" + function(SG, "u_int *GetNextUnpackAddr")
            + section(SG, "constexpr int kMaxVertices =", "static inline bool CompatibleMode()")
            + section(SG, "static inline bool ClaimDestination(u_int *p);", "// Keep one light in registers")
            + r"""
std::atomic<int> ran;
int drains, inlineWrites;
bool ShadeItem(Batch &batch, Scratch &) {
    const unsigned rgb[3]={10,20,30};
    if (batch.count==8) std::this_thread::yield();
    for (int j=0;j<batch.count;j++) memcpy(batch.destination[j],rgb,12);
    ++ran;
    return true;
}
void CaptureLightState(LightState &) {}
void PublishLastVertex(Batch &) { ++inlineWrites; }
int LightCount(bool) { return 0; }
void SgFlushLightPool();
""" + section(SG, "constexpr int kDeferredItems =", "} // namespace PreRenderBatch") + r"""
void SgFlushLightPool() {
    if (!g_deferred_open) return;
    g_deferred_open=false;
    MikuPanLightPool::Close();
    ++drains;
}
int main() {
    unsigned p[1+3*100], q[1+3*100];
    assert(MikuPanLightPool::Start(2)==2);
    for (int i=0;i<512;i++) {
        memset(p,0,sizeof(p)); memset(q,0,sizeof(q));
        p[0]=q[0]=0x60080000;
        reset_preset_colors=false;
        assert(Shade(1,0x12,p,p,false));
        assert(Shade(1,0x12,q,q,false));
        assert(!Shade(1,0x12,p,p,false));
        assert(!g_deferred_open && p[1]==10 && q[24]==30);
        reset_preset_colors=true;
        assert(Shade(1,0x12,p,p,false));
        assert(Shade(1,0x12,p,p,false));
        assert(!g_deferred_open && p[1]==10 && q[24]==30);
    }
    assert(drains==1024 && inlineWrites==512 && ran==2048);
    p[0]=0x60640000;
    for (int i=0;i<100;i++) p[1+i*3]=1;
    assert(!Shade(1,0x12,p,p,false));
    assert(!g_deferred_open);
    MikuPanLightPool::Stop();
}
""", pool=True)

    def test_specular_lanes(self):
        # Emulate NEON with compiler vectors while executing Finish itself.
        self.run_cpp(r"""
using sceVu0FVECTOR = float[4];
using Vec = float __attribute__((vector_size(16)));
using U = unsigned __attribute__((vector_size(16)));
struct float32x4x3_t { Vec val[3]; };
U vdupq_n_u32(unsigned v) { return U{v,v,v,v}; }
U vreinterpretq_u32_f32(Vec v) { return (U)v; }
Vec vreinterpretq_f32_u32(U v) { return (Vec)v; }
U vminq_u32(U a,U b) { return a<b?a:b; }
U vmaxq_u32(U a,U b) { return a>b?a:b; }
U vcgeq_u32(U a,U b) { return (U)(a>=b); }
U vceqq_u32(U a,U b) { return (U)(a==b); }
U vandq_u32(U a,U b) { return a&b; }
U vsubq_u32(U a,U b) { return a-b; }
Vec vmulq_n_f32(Vec a,float b) { return a*b; }
Vec vmulq_f32(Vec a,Vec b) { return a*b; }
Vec vaddq_f32(Vec a,Vec b) { return a+b; }
void vst1q_f32(float *p,Vec a) { memcpy(p,&a,16); }
void vst3q_f32(float *p,float32x4x3_t a) {
    for(int i=0;i<4;i++) for(int c=0;c<3;c++) *p++=a.val[c][i];
}
bool Any(U v) { return v[0]|v[1]|v[2]|v[3]; }
namespace PreRenderMath { Vec Divide255(Vec v) { return v/255.f; } }
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)<(b)?(b):(a))
#define POW2(x) ((x)*(x))
using LMATRIX = float[3][4];
using sceVu0FMATRIX = float[4][4];
float __work_matrix_0[3][4], __work_vf12[4], __work_vf13[4];
float __work_matrix_2[4][4], __work_matrix_3[4][4], __work_vf17[4], __work_vf18[4];
""" + section(SG, "constexpr int kMaxVertices =", "static inline bool CompatibleMode()")
            + "LightState light, *SgLightPointp=&light;\n"
            + section(SG, "static inline float LightInverseDistanceSquared", "template<bool gray>\nstatic void CalcPointLightVertex")
            + section(SG, "enum class SpotReuse", "void CalcSpotLight()")
            + function(SG, "static inline Vec EighthPower")
            + section(SG, "template<bool gray>\nstatic __attribute__((noinline)) bool Finish", "// The normal and light")
            + r"""
int main() {
    Batch b{};
    Scratch s{};
    b.count=4;
    float len[4]={1,1,1};
    for (int i=0;i<3;i++) {
        b.light.Point_SColor[i][i]=__work_matrix_2[i][i]=128;
        __work_vf17[i]=(i+1)*0.25f;
        for(int j=0;j<4;j++) s.point[i][0][j]=__work_vf17[i];
    }
    _CalcPointB<false>(len);
    assert(Finish<false>(b,s));
    for (int i=0;i<3;i++) {
        float w=__work_vf17[i]; w*=w; w*=w; w*=w;
        assert(__work_vf18[i]==128*w && b.last[i][0]==128*w);
    }
    // At the light origin, dot products vanish. Both scalar fallbacks
    // must leave the accumulated colour intact, including a zero cone.
    float coord[8][4]{}, packet[7][4]{};
    for (int i=0;i<3;i++) {
        packet[0][i]=packet[1+i][i]=coord[4][i]=1;
        __work_vf18[i]=3;
    }
    _CalcPointA<false>(coord,packet[0],len);
    _CalcPointB<false>(len);
    asm_CalcSpotLight(coord,packet);
    for (int i=0;i<3;i++) assert(__work_vf18[i]==3 && len[i]==0);
    assert(LightInverseDistanceSquared(4)==.25f);
}
""")


    def test_baked_slot_transitions(self):
        types = (SRC / "mikupan/mikupan_types.h").read_text(encoding="utf-8")
        self.run_cpp(r"""
#include <cglm/cglm.h>
using sceVu0FVECTOR = float[4];
struct SgLIGHT {
    float direction[4], pos[4], diffuse[4], intens, intens_b, power, btimes;
    int Enable, SEnable, num;
};
struct LIGHT_PACK {
    float ambient[4];
    int parallel_num,point_num,spot_num;
    SgLIGHT parallel[3],point[3],spot[3];
};
int loadbw_flg, MikuPan_SgLightEpoch, uploads;
bool mikupan_hidden_game_tick;
mat4 WorldView = GLM_MAT4_IDENTITY_INIT;
void MikuPan_UploadLightData() { ++uploads; }
#define MIKUPAN_PACKED
""" + section(types, "typedef struct MIKUPAN_PACKED", "MIKUPAN_PACKED_STRUCT_END")
            + section(LIGHT, "#define MIKUPAN_MAX_LIGHTS", "static void MikuPan_UploadLightData(")
            + section(LIGHT, "template <typename Light>", "void MikuPan_SetMaterial(") + r"""
int main() {
    LIGHT_PACK lp{};
    lp.point_num=lp.spot_num=3;
    lp.parallel_num=1; lp.parallel[0].direction[0]=1;
    float eye[4]={0,0,-1}, power[4]={5,6,7}, gate[4]={.75f,.5f,.5f}, scale[4]={4,2,2};
    for(int i=0;i<3;i++) {
        lp.point[i].pos[0]=i+1;
        lp.spot[i].pos[1]=i+2;
        lp.spot[i].direction[i]=1;
        lp.spot[i].intens=.99995f;
    }
    auto &d=mikupan_light_data;
    MikuPan_SetupAmbientLighting(&lp,eye);
    assert(d.uSpotIntens[0][1]==1.f/(1.f-.99995f));
    MikuPan_OnSgSetInfiniteLights(eye,lp.parallel,1);
    assert(!g_parallel_dirty);
    MikuPan_OnSgSetPointLights(lp.point,3);
    MikuPan_OnSgSetSpotLights(lp.spot,3);
    int ids[3]={2,0,1};
    float dif[3][4]{}, spec[3][4]{};
    auto bake=[&](int n) {
        for(int i=0;i<3;i++) {
            dif[i][0]=i<n ? 128.f : -0.f;
            spec[i][1]=i<n ? 16.f : 0.f;
            spec[i][3]=dif[i][3]=NAN;
        }
        MikuPan_SetBakedLighting(1,nullptr,nullptr,nullptr,1,ids,dif,spec,power,
                                  1,ids,dif,spec,power,gate,scale);
    };
    float zero[4]{};
    for(int n : {3,1,0,0,3,2,1,3}) {
        bake(n);
        assert(d.uPointCount[0]==n && g_view_points.count==n);
        assert(d.uSpotCount[0]==n && g_view_spots.count==n);
        for(int i=0;i<n;i++) {
            assert(d.uPointPos[i][0]==ids[i]+1 && d.uSpotPos[i][1]==ids[i]+2);
            assert(d.uSpotDir[i][ids[i]]==1 && d.uSpotIntens[i][1]==scale[i]);
            assert(d.uSpotPower[i][0]==power[i] && d.uPointPower[i][0]==power[i]);
        }
        for(int i=n;i<3;i++)
            for(auto p : {d.uPointPos[i],d.uPointDiffuse[i],d.uPointSpecular[i],d.uPointPower[i],
                          d.uSpotPos[i],d.uSpotDir[i],d.uSpotDiffuse[i],d.uSpotSpecular[i],
                          d.uSpotPower[i],d.uSpotIntens[i]})
                assert(!memcmp(p,zero,sizeof(zero)));
        auto before=d;
        bake(n);
        assert(!memcmp(&before,&d,sizeof(d)));
    }
    WorldView[0][0]=-1; WorldView[3][0]=9;
    MikuPan_InvalidateLightView(); bake(3);
    assert(d.uPointPos[0][0]==6 && d.uSpotDir[1][0]==-1 && d.uParDir[0][0]==-1);
    MikuPan_OnSgSetPointLights(lp.point,1);
    MikuPan_OnSgSetSpotLights(lp.spot,1);
    bake(3);
    assert(!memcmp(d.uPointPos[0],zero,16) && !memcmp(d.uSpotDir[0],zero,16));
    auto before=d;
    int old=uploads;
    mikupan_hidden_game_tick=true;
    bake(0);
    assert(uploads==old && !memcmp(&before,&d,sizeof(d)));
}
""")

    def test_material_reuse_and_selection(self):
        helpers = section(SG, "#ifdef MIKUPAN_VITA_EXTEND_PRESET_RUNS\nstatic int old_tag_buf",
                          "void SetMaterialDataVU(")
        pre = room.EPOCH_PRELUDE.replace("void ClearMaterialCache(HeaderSection *) { ++clear_material_cache_calls; }",
                                         "void ClearMaterialCache(HeaderSection *);")
        self.run_cpp("#define MIKUPAN_VITA_EXTEND_PRESET_RUNS 1\n" + pre + r"""
alignas(16) static SgVULightCoord g_vita_draw_light_coord;
struct SgMaterial { unsigned vifcode[4]; };
SgMaterial *GetMatP(HeaderSection *) { return nullptr; }
SgCOORDUNIT coords[1], *lcp=coords;
bool edge_check;
sceVu0FMATRIX SgWSMtx, SgCMVtx, SgCMtx;
int CheckBoundingBox(unsigned *) { return 1; }
bool MikuPan_IsMirrorReflectionPass() { return false; }
void Vu0CopyMatrix(...) {}
void _MulMatrix(...) {}
#define MIKUPAN_VITA_HARDWARE 1
""" + helpers + function(SG, "void SetMaterialDataVU")
            + function(SG, "void ClearMaterialCache")
            + section(SG, "static void SetPointGroupImpl(", "void SetLightData(")
            + function(SG, "void SetDrawLightData")
            + function(SG, "void SetMaterialPointerCoordVU")
            + function(room.NEON_PRELUDE, "static inline void Vu0AddVector")
            + function(room.NEON_PRELUDE, "static inline void Vu0MulVectorX")
            + function(room.NEON_PRELUDE, "static inline float Vu0DotProduct")
            + function(room.NEON_PRELUDE, "static inline float _CalcLen")
            + section(SG, "static inline void SpotPlaneTerms", "void SgPreRenderPrim")
            + function(SUP, "static int CheckPresetBounds")
            + section(room.EPOCH_MAIN, "void init_packet_memory(", "int main()") + r"""
int main() {
    init_packet_memory();
    unsigned a[4]={0,2,0x1000}, b[4]={0,2,0x2000};
    auto &x=*(SgMaterialC *)MikuPan_GetHostPointer(a[2]);
    auto &y=*(SgMaterialC *)MikuPan_GetHostPointer(b[2]);
    x.cache_on=y.cache_on=-1;
    SgLightCoordp=&g_vita_draw_light_coord;
    SgPointNum=4;
    sceVu0UnitMatrix(lcp[0].lwmtx);
    unsigned box[36]{};
    for(int i=0;i<4;i++) {
        point_lights[i].pos[0]=4-i;
        point_lights[i].power=point_lights[i].diffuse[0]=1;
    }
    assert(CheckPresetBounds(box,false));
    SetMaterialDataVU(a);
    SetMaterialDataVU(b);
    assert(set_material_data_calls==1 && cached_upload_calls==0 && sbuffer_p==16);
    assert(y.tagd_addr==x.tagd_addr && y.Point.lnum[0]==1);
    SetDrawLightData(nullptr);
    SetDrawLightData(nullptr);
    auto epoch=MikuPan_SgLightEpoch;
    // Same transform, different bounds. The nearest three sources change.
    ((float *)box)[4]=((float *)box)[32]=5;
    assert(CheckPresetBounds(box,false));
    assert(MikuPan_SgLightEpoch!=epoch && SgPointGroup[0].lnum[0]==0);
    SetMaterialDataVU(a);
    assert(set_material_data_calls==2);
    y.Diffuse[3]=128;
    SetMaterialDataVU(b);
    assert(set_material_data_calls==3 && y.tagd_addr!=x.tagd_addr);
    y.Diffuse[3]=0; x.cache_on=-1;
    ++MikuPan_SgLightEpoch;
    SetMaterialDataVU(a);
    assert(set_material_data_calls==4);
    ClearMaterialCache((HeaderSection *)sgd_top_addr);
    assert(!old_pmatC);
}
""")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--arm-syntax":
        arm_syntax(Path(sys.argv[2]))
    else:
        unittest.main()
