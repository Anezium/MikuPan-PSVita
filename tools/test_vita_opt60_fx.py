#!/usr/bin/env python3
"""Regression tests for the Vita 60 FPS screen-copy coalescing work."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

import test_vita_grid


TOOLS = Path(__file__).resolve().parent


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)].rstrip() + "\n"


def generate_neon(work):
    src = test_vita_grid.SRC
    obj = (src / "graphics/graph2d/effect_obj.cpp").read_text(encoding="utf-8")
    oth = (src / "graphics/graph2d/effect_oth.cpp").read_text(encoding="utf-8")
    screen = (src / "graphics/graph2d/effect_scr.cpp").read_text(encoding="utf-8")
    (work / "parts_mat4_neon.inc").write_text(
        section(obj, "typedef struct PartsMat4Neon", "\n#endif\n\nstatic int PartsDeformClipHasUsableW")
        + section(screen, "typedef struct { // 0x18\n\t/* 0x00 */ float rrr;", "} DEFWORK;")
        + "} DEFWORK;\n"
        + section(screen, "static void EffectScrWaveRow(", "\n#endif"),
        encoding="utf-8")
    (work / "effect_mat4_neon.inc").write_text(
        section(oth, "typedef struct EffectMat4Neon", "\n#endif\n\nstatic unsigned int EffectGetClipFlags"),
        encoding="utf-8")
    particles_inc = (
        section(oth, "void update_particles(PARTICLE", chr(10) + "void add_particle2") +
        section(oth, "/* lifetime and blife are small integers", chr(10) + "void sceVu0RotCameraMatrix")
    )
    (work / "effect_particles_neon.inc").write_text(particles_inc, encoding="utf-8")
    g2d = (src / "graphics/graph2d/g2d_main.cpp").read_text(encoding="utf-8")
    g2d_end = chr(10) + "#endif" + chr(10) + chr(10) + "static void gra2dSubG2"
    (work / "g2d_share.inc").write_text(
        section(g2d, "static int gra2dNeedsSharedIg2ScreenCopy", g2d_end),
        encoding="utf-8")
    (work / "arm_neon.h").write_text(r'''#pragma once
struct float32x4_t { float v[4]; };
static inline float32x4_t vld1q_f32(const float *p) {
    float32x4_t r{{p[0], p[1], p[2], p[3]}}; return r;
}
static inline void vst1q_f32(float *p, float32x4_t a) {
    for (int i = 0; i < 4; ++i) p[i] = a.v[i];
}
struct float32x4x2_t { float32x4_t val[2]; };
struct float32x4x3_t { float32x4_t val[3]; };
static inline float32x4x2_t vld2q_f32(const float *p) {
    float32x4x2_t r;
    for (int i=0;i<8;i++) r.val[i%2].v[i/2]=p[i];
    return r;
}
static inline float32x4x3_t vld3q_f32(const float *p) {
    float32x4x3_t r;
    for (int i=0;i<12;i++) r.val[i%3].v[i/3]=p[i];
    return r;
}
static inline float32x4x2_t vuzpq_f32(float32x4_t a, float32x4_t b) {
    float32x4x2_t r;
    for (int i=0;i<4;i++) {
        r.val[i%2].v[i/2]=a.v[i];
        r.val[i%2].v[i/2+2]=b.v[i];
    }
    return r;
}
static inline float32x4_t vmulq_n_f32(float32x4_t a, float b) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] * b; return r;
}
static inline float32x4_t vaddq_f32(float32x4_t a, float32x4_t b) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] + b.v[i]; return r;
}
static inline float32x4_t vsubq_f32(float32x4_t a, float32x4_t b) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] - b.v[i]; return r;
}
static inline float32x4_t vmulq_f32(float32x4_t a, float32x4_t b) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] * b.v[i]; return r;
}
static inline float32x4_t vdupq_n_f32(float a) {
    float32x4_t r{{a, a, a, a}}; return r;
}
struct int32x4_t { int v[4]; };
struct uint32x4_t { unsigned int v[4]; };
static inline int32x4_t vcvtq_s32_f32(float32x4_t a) {
    int32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = (int)a.v[i]; return r;
}
static inline float32x4_t vcvtq_f32_s32(int32x4_t a) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = (float)a.v[i]; return r;
}
static inline uint32x4_t vcltq_f32(float32x4_t a, float32x4_t b) {
    uint32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] < b.v[i] ? 0xffffffffu : 0u; return r;
}
static inline float32x4_t vbslq_f32(uint32x4_t mask, float32x4_t a, float32x4_t b) {
    float32x4_t r;
    for (int i = 0; i < 4; ++i) {
        union { float f; unsigned int u; } av{{a.v[i]}}, bv{{b.v[i]}}, out{};
        out.u = (mask.v[i] & av.u) | (~mask.v[i] & bv.u);
        r.v[i] = out.f;
    }
    return r;
}
static inline float vgetq_lane_f32(float32x4_t a, int lane) {
    return a.v[lane];
}
static inline float32x4_t vsetq_lane_f32(float x, float32x4_t a, int lane) {
    a.v[lane] = x; return a;
}
''', encoding="utf-8")


def water_source():
    """Compare rendering every tick with a mix of visible and hidden ticks."""
    src = test_vita_grid.SRC
    graph = src / "graphics/graph2d"
    oth = (graph / "effect_oth.cpp").read_text(encoding="utf-8")
    header = (graph / "effect_oth.h").read_text(encoding="utf-8")
    sub = (graph / "effect_sub.cpp").read_text(encoding="utf-8")
    vu = (src.parent / "sdk/sce/libvu0.cpp").read_text(encoding="utf-8")
    util = (src / "mikupan/mikupan_utils.cpp").read_text(encoding="utf-8")

    def routine(text, name):
        return section(text, name, "\n}") + "}\n"

    def record(name):
        end = header.index("} " + name + ";")
        return header[header.rindex("typedef struct", 0, end):end] + "} " + name + ";\n"

    common = r"""
#include <cassert>
#include <climits>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <vector>
#include <random>
#include <sys/types.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif
#define __vita__ 1
#define PI 3.1415927f
#define PI2 6.2831855f
#define DEG2RAD(x) ((float)(x)*PI/180.0f)
using namespace std;
using sceVu0FVECTOR = float[4];
using sceVu0IVECTOR = int[4];
using sceVu0FMATRIX = float[4][4];
using vec4 = sceVu0FVECTOR;
struct { struct { int room_no; } pr_info; } plyr_wrk;
struct { sceVu0FVECTOR p, i; } camera;
struct sceGsTex0 {};
struct { sceGsTex0 tex0; } effdat[56];
int monochrome_mode, stop_effects, realtime_scene_flg, enemy, projections;
enum {R022_NAKASU=22,R016_NAKANIWA=16,MIKUPAN_GPU_BLEND_NORMAL=1};
int EnemyUseJudge(int){return enemy;}
int CamChangeCheck(){return 0;}
sceVu0FMATRIX SgWSMtx, world;
auto MikuPan_GetWorldClipView(){++projections;return &world;}
void MikuPan_GetFullScreenHalfExtent(float *x,float *y){*x=320;*y=224;}
float EffectTextureWidth(int){return 512;}
float EffectTextureHeight(int){return 256;}
float SgSinf(float f){return sinf(f);}
float SgCosf(float f){return cosf(f);}
float SgSqrtf(float f){return sqrtf(fabsf(f));}
void GetTrgtRot(float *a,float *b,float *r,int){r[1]=atan2f(b[0]-a[0],b[2]-a[2]);}
void AddEffectRoomOffset(float *v){v[0]+=5730;v[2]-=7129;}
void sceVu0UnitMatrix(sceVu0FMATRIX m){
    for(int j=0;j<4;++j) for(int k=0;k<4;++k) m[j][k]=j==k;
}
void sceVu0TransMatrix(sceVu0FMATRIX m,sceVu0FMATRIX,float *p){
    for(int i=0;i<3;i++)m[3][i]+=p[i];
}
void sceVu0CopyVector(float *a,float *b){memcpy(a,b,16);}
#define Vu0CopyVector sceVu0CopyVector
void sceVu0ApplyMatrix(float *out,sceVu0FMATRIX m,float *v){
    float tmp[4];
    for(int k=0;k<4;k++) tmp[k]=m[0][k]*v[0]+m[1][k]*v[1]+m[2][k]*v[2]+m[3][k]*v[3];
    memcpy(out,tmp,16);
}
void sceVu0MulMatrix(sceVu0FMATRIX out,sceVu0FMATRIX a,sceVu0FMATRIX b){
    for(int k=0;k<4;k++)sceVu0ApplyMatrix(out[k],a,b[k]);
}
void sceVu0Normalize(float *o,float *v){
    const float len=sqrtf(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
    for(int k=0;k<3;k++)o[k]=len<0x1p-23f?0:v[k]*(1.f/len);
    o[3]=0;
}
vector<unsigned char> output;
void capture(const void *p,size_t n){
    if(!n)return;
    auto b=static_cast<const unsigned char*>(p);output.insert(output.end(),b,b+n);
}
void MikuPan_RenderWaterGrid(sceGsTex0*,float *v,int n,uint16_t *idx,int count,bool homogeneous){
    for(int i=0;i<count;i++)assert(idx[i]<n);
    capture(&homogeneous,1);capture(&n,4);capture(&count,4);
    capture(idx,count*2);capture(v,n*48);
}
void SetGlowOfAFirefly(float *v,float,int,int,int,int,int,int,int a){capture(v,16);capture(&a,4);}
void EffectWriteScreenTexturedVertex(float *v,int u,int t,float,float,int x,int y,float z,int,int,int,int a){
    float data[12]={float(u),float(t),float(x),float(y),z,float(a)};memcpy(v,data,48);
}
void MikuPan_RenderTexturedTriangles3DWithState(sceGsTex0*,float *v,int n,int,int){capture(v,n*48);}
"""
    common += "".join(record(name) for name in (
        "FIREFLY", "HAZE_WORK", "HAZE_NUMS", "RIPPLE2_M", "RIPPLE2", "RIP_WORK1", "RIP_WORK2", "TEX_WORK"))
    common += routine(util, "float MikuPan_ConvertScaleColor(")
    common += routine(oth, "static u_char EffectClampColor(")
    common += routine(sub, "float Get2PLength(")
    common += section(sub, "void Vu0SubOuterProduct(", "MIKUPAN_NAMESPACE_END")
    common += routine(vu, "void sceVu0ClampVector(")
    common += section(vu, "static inline void StoreProjected(", "void sceVu0RotTransPersF(")
    common += routine(vu, "void sceVu0RotTransPersF(")

    def implementation(text):
        code = r"""
bool mikupan_hidden_game_tick;
int init_pond=1,init_haze_pond=1;
unsigned state=123, calls;
float vu0Rand(){calls++;state=state*1664525u+1013904223u;return (state>>8)*0x1p-24f;}
RIPPLE2 rip[8];
float canal_size[3][2]={{3400,1200},{3400,1500},{3400,1600}};
"""
        code += section(text, "float texsc[3]", "void RunLeafSub(")
        code += section(text, "struct WaterSample", "static void EffectWriteTexturedVertex")
        code += section(text, "#if EFFECT_OTH_NEON\ntypedef struct EffectMat4Neon", "static unsigned int EffectGetClipFlags")
        code += section(text, "void light_rgb(", "void Call3DRipple(")
        code += section(text, "void SetFireflySub(", "void SetSky(")
        code += section(text, "void SetPond()", "void DrawNewPerticleSub(")
        return code + r"""
void tick(int t){
    setpoly=t%9==0;setlight=t%7!=0;cana1=t%5?22.5f:21.25f;
    for(int i=0;i<3;i++){
        float p[4]={27850,250,27360.f+i*1940,1};
        SetCanalSub(i,p);
    }
    SetPond();
    for(int i=0;i<2;++i){SetHaze_Pond();SetFirefly();}
}
"""

    return (common + "\n#define EFFECT_OTH_NEON 0\nnamespace full {\n" + implementation(oth) +
            "}\n#undef EFFECT_OTH_NEON\n#if defined(__ARM_NEON) || defined(__ARM_NEON__)\n"
            "#define EFFECT_OTH_NEON 1\n#endif\nnamespace mixed {\n" + implementation(oth) + "}\n" + r"""
// Independently reconstruct the two triangles per cell and each batch's
// first-use vertices. Include empty, dense and randomly clipped strips.
template<int W,int H,bool homogeneous>
void check_grid(mt19937 &gen){
    sceVu0FVECTOR pos[W*H];
    bool live[W*H];
    for(int pass=0;pass<16;pass++){
        for(int i=0;i<W*H;i++){
            live[i]=pass==0?false:pass==1 || gen()%4!=0;
            for(float &v:pos[i])v=(int(gen()%20001)-10000)*0.003f;
        }
        auto sample=[](int i){
            return mixed::WaterSample{unsigned(i*16+3),unsigned(i*7),i%256,
                                       0.125f,0.5f,1.f,float(i%128)/128};
        };
        output.clear();
        mixed::EffectDrawWaterGrid<W,homogeneous>(pos,19,20,[&](int i){return live[i];},sample);
        const auto actual=output;
        output.clear();
        for(int row=0;row<H-1;row+=4){
            vector<int> used;
            vector<uint16_t> indices;
            vector<float> vertices;
            for(int y=row;y<row+4 && y<H-1;y++)for(int x=0;x<W-1;x++){
                int a=y*W+x;
                int cells[2][3]={{a,a+W,a+1},{a+W,a+1,a+W+1}};
                for(auto &tri:cells){
                    if(!live[tri[0]] || !live[tri[1]] || !live[tri[2]])continue;
                    for(int i:tri){
                        size_t slot=0;
                        while(slot<used.size() && used[slot]!=i)++slot;
                        indices.push_back(slot);
                        if(slot!=used.size())continue;
                        used.push_back(i);
                        auto s=sample(i);
                        float f=s.fog/255.f,r=38.f/255.f,b=40.f/255.f;
                        vertices.insert(vertices.end(),{s.u/8192.f,s.v/4096.f,0.f,0.f,
                            r+(s.r-r)*f,r+(s.g-r)*f,b+(s.b-b)*f,s.a,
                            pos[i][0],pos[i][1],pos[i][2],homogeneous?pos[i][3]:1.f});
                    }
                }
            }
            MikuPan_RenderWaterGrid(nullptr,vertices.data(),used.size(),indices.data(),indices.size(),homogeneous);
        }
        assert(output==actual);
    }
}
int main(){
    mt19937 gen(20261229);
    mt19937 grid(22);
    check_grid<33,33,true>(grid);
    check_grid<25,11,false>(grid);
    check_grid<5,3,false>(grid);
    for(int c=-128;c<512;++c)
        assert(mixed::WaterScaleColor(c)==MikuPan_ConvertScaleColor(EffectClampColor(c)));
    // Frozen v2.1.0 scalar reference for SetPond (unoptimized per-vertex sinf + Get2PLength + fog/alpha/UVs).
    {
        for(auto &row:world)for(auto &x:row)x=(int(gen()%2001)-1000)*0.001f;
        sceVu0UnitMatrix(SgWSMtx);
        camera.p[0]=26100.f; camera.p[1]=630.f; camera.p[2]=31500.f; camera.p[3]=1.f;
        plyr_wrk.pr_info.room_no=22; stop_effects=0; enemy=0;
        mixed::mikupan_hidden_game_tick=false;
        output.clear();
        mixed::SetPond();
        const auto actual=output;
        // Reconstruct v2.1.0 SetPond independently (tick 0: phase=0, texsc=0).
        sceVu0FVECTOR bpos={19000.f,630.f,38000.f,1.f};
        AddEffectRoomOffset(bpos);
        sceVu0FMATRIX wlm, gl_slm;
        sceVu0UnitMatrix(wlm); sceVu0TransMatrix(wlm,wlm,bpos);
        sceVu0MulMatrix(gl_slm,world,wlm);
        sceVu0FVECTOR gl_pos[1089];
        unsigned tx[1089], ty[1089], fg[1089], alp[1089];
        for(int i=0;i<1089;i++){
            int wix=i%33, wiy=i/33;
            sceVu0FVECTOR wfv={wix*625.f-10000.f, SgSinf(((wix+wiy)*90.f)*PI/180.f)*16.f, wiy*625.f-10000.f, 1.f};
            sceVu0FVECTOR wp={wfv[0]+bpos[0], wfv[1]+bpos[1], wfv[2]+bpos[2], 1.f};
            float l=Get2PLength(camera.p, wp);
            tx[i]=((wix*512)/32)*16;
            ty[i]=((wiy*256)/32)*16;
            fg[i]=5500.f<=l?0:(l<=2000.f?0xff:unsigned(((5500.f-l)*255.f)/(5500.f-2000.f)));
            alp[i]=((0x80-(fg[i]/2)&0xffff)/2)+0x40;
            sceVu0ApplyMatrix(gl_pos[i], gl_slm, wfv);
        }
        output.clear();
        const float white=MikuPan_ConvertScaleColor(0x80);
        for(int row=0;row<32;row+=4){
            vector<int> used; vector<uint16_t> idx; vector<float> verts;
            for(int y=row;y<row+4 && y<32;y++)for(int x=0;x<32;x++){
                int a=y*33+x, cells[2][3]={{a,a+33,a+1},{a+33,a+1,a+34}};
                for(auto &tri:cells)for(int i:tri){
                    size_t slot=0; while(slot<used.size() && used[slot]!=i)++slot;
                    idx.push_back(slot);
                    if(slot!=used.size())continue;
                    used.push_back(i);
                    float f=fg[i]/255.f, c=20.f/255.f;
                    verts.insert(verts.end(),{tx[i]/8192.f,ty[i]/4096.f,0.f,0.f,
                        c+(white-c)*f,c+(white-c)*f,c+(white-c)*f,MikuPan_ConvertScaleColor(EffectClampColor(alp[i])),
                        gl_pos[i][0],gl_pos[i][1],gl_pos[i][2],gl_pos[i][3]});
                }
            }
            MikuPan_RenderWaterGrid(nullptr,verts.data(),used.size(),idx.data(),idx.size(),true);
        }
        assert(output==actual);
        // Advance full::SetPond once so both namespaces keep identical static wave/texsc state.
        output.clear(); full::SetPond();
        assert(output==actual);
    }
    for(int j=0;j<8;++j){
        auto &r=full::rip[j];r.sufno=j%3+1;r.time=gen()%300;
        for(auto &m:r.rip2m){
            m.dist=gen()%8400;m.mode=gen()%2;m.v=gen()%7?200.f:0.09f;
            m.t=(gen()%25)*0.1f;m.oy=gen()%2?1.f:-1.f;
        }
    }
    memcpy(mixed::rip,full::rip,sizeof(full::rip));
    full::texsc[1]=mixed::texsc[1]=255.99f;
    full::canaltm[0]=mixed::canaltm[0]=359.5f;
    plyr_wrk.pr_info.room_no=22;
    for(int t=0;t<550;t++){
        for(auto &row:world)for(auto &x:row)x=(int(gen()%2001)-1000)*0.001f;
        sceVu0UnitMatrix(SgWSMtx);
        SgWSMtx[3][1]=32000;
        SgWSMtx[3][0]=t%4?0:-27000;
        SgWSMtx[0][3]=t%3?0.f:-0.000036f;
        camera.p[0]=24730+int(gen()%6000);camera.p[2]=30871+(t%10)*150;
        camera.i[0]=camera.p[0];camera.i[2]=camera.p[2]+1;
        stop_effects=t%11==0;enemy=t%13==0;
        bool hidden=mixed::mikupan_hidden_game_tick=(t%4==0 || t%4==1);
        output.clear();full::tick(t);
        const auto expected=output;
        output.clear();projections=0;mixed::tick(t);
        if(hidden)assert(output.empty() && !projections);
        else assert(output==expected && !output.empty());
        assert(full::state==mixed::state && full::calls==mixed::calls);
        assert(!memcmp(full::rip,mixed::rip,sizeof(full::rip)));
        assert(!memcmp(full::texsc,mixed::texsc,sizeof(full::texsc)));
        assert(!memcmp(full::canaltm,mixed::canaltm,sizeof(full::canaltm)));
    }
    assert(full::calls>1000);
}
""")


class WaterTest(unittest.TestCase):
    def test_water_ticks(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "water.cpp"
            exe = Path(tmp) / "water"
            src.write_text(water_source(), encoding="utf-8")
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=c++17", "-O2", "-fno-fast-math", "-ffp-contract=off", "-UNDEBUG"]
            if os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
            subprocess.run(cmd + [src, "-o", exe], check=True)
            subprocess.run(shlex.split(os.environ.get("MIKUPAN_WATER_RUNNER", "")) + [exe], check=True)


class Opt60FxTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        cls.exe = cls.work / "opt60_fx"
        test_vita_grid.generate(cls.work)
        sprite = (test_vita_grid.SRC /
                  "mikupan/rendering/mikupan_sprite.cpp").read_text(encoding="utf-8")
        blend = section(sprite,
                        "static MikuPan_GPUBlendMode MikuPan_ScreenCopyBlendForHeatHaze",
                        "\nstatic void MikuPan_ApplyHeatHazeTriangleState")
        render = section(sprite,
                         "static void MikuPan_SetHeatCopyUniforms",
                         "\nvoid MikuPan_RenderScreenCopyTriangles3D(")
        copyfree = section(sprite,
                           "#ifdef __vita__\n#define MIKUPAN_COPY_FREE_MAX_VERTICES",
                           "\nstatic void MikuPan_RenderScreenCopyTriangles3DScreenPosMode")
        (cls.work / "opt60_render.inc").write_text(
            blend + "\n" + render + "\n" + copyfree, encoding="utf-8")
        command = shlex.split(os.environ.get("CXX", "c++"))
        command += ["-std=c++17", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                    "-I", str(cls.work), "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
        subprocess.run(command + [str(TOOLS / "test_vita_opt60_fx.cpp"), "-o", str(cls.exe)],
                       cwd=cls.work, check=True)

        generate_neon(cls.work)
        cls.neon_exe = cls.work / "opt60_neon"
        neon_command = shlex.split(os.environ.get("CXX", "c++"))
        neon_command += ["-std=c++17", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                         "-I", str(cls.work), "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            neon_command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
        subprocess.run(neon_command + [str(TOOLS / "test_vita_opt60_neon.cpp"), "-o", str(cls.neon_exe)],
                       cwd=cls.work, check=True)

    def test_ig2_ig31_coalescing(self):
        subprocess.run([self.exe, "ig2"], cwd=self.work, check=True)

    def test_contrast_carrying_bridge_battle(self):
        subprocess.run([self.exe, "contrast"], cwd=self.work, check=True)

    def test_localized_uniform_contrast_breaks_bridge(self):
        subprocess.run([self.exe, "localizedcontrast"], cwd=self.work, check=True)

    def test_nonuniform_contrast_breaks_bridge(self):
        subprocess.run([self.exe, "nonuniform"], cwd=self.work, check=True)

    def test_normal_aura_declines_scaled_bridge(self):
        subprocess.run([self.exe, "normalaura"], cwd=self.work, check=True)

    def test_finder_declines_scaled_bridge(self):
        subprocess.run([self.exe, "finder"], cwd=self.work, check=True)

    def test_fullscreen_noncontrast_breaks_scaled_bridge(self):
        subprocess.run([self.exe, "otherfullscreen"], cwd=self.work, check=True)

    def test_untracked_write_breaks_scaled_bridge(self):
        subprocess.run([self.exe, "contrastuntracked"], cwd=self.work, check=True)

    def test_photo_review_resets_scaled_bridge(self):
        subprocess.run([self.exe, "photoreview"], cwd=self.work, check=True)

    def test_ig2_localized_particles_keep_bridge(self):
        subprocess.run([self.exe, "particles"], cwd=self.work, check=True)

    def test_ig2_fullscreen_write_breaks_bridge(self):
        subprocess.run([self.exe, "fullscreen"], cwd=self.work, check=True)

    def test_ig2_untracked_write_breaks_bridge(self):
        subprocess.run([self.exe, "untracked"], cwd=self.work, check=True)

    def test_ig2_explicit_invalidation_breaks_bridge(self):
        subprocess.run([self.exe, "invalidate"], cwd=self.work, check=True)

    def test_damage_refresh_matches_full_copy(self):
        subprocess.run([self.exe, "damage"], cwd=self.work, check=True)

    def test_parts_deform_alone_stays_partial(self):
        subprocess.run([self.exe, "partial"], cwd=self.work, check=True)

    def test_neon_matrix_bit_exact_lane_order(self):
        subprocess.run([self.neon_exe], cwd=self.work, check=True)


if __name__ == "__main__":
    unittest.main()
