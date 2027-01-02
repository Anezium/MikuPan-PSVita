#!/usr/bin/env python3
"""Compare the combined film grain and the photo review fade with what the
GS sequence and the last review frame would show."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

from test_vita_photo_fade import function
from test_vita_opt60_fx import section

ROOT = Path(__file__).resolve().parents[1]
SCREEN = ROOT / "src/graphics/graph2d/effect_scr.cpp"
TEXTURE = ROOT / "src/mikupan/rendering/mikupan_texture.cpp"


MIKU = ROOT / "src/mikupan"
TYPES = (MIKU / "mikupan_basictypes.h").read_text(encoding="utf-8")
MODES = section(TYPES, "enum MikuPan_NoiseMode", "enum MikuPan_FinderViewportMaskMode")
SETTINGS = (MIKU / "ui/mikupan_ui_settings.cpp").read_text(encoding="utf-8")
OPTIONS = section(SETTINGS, "int MikuPan_GetNoiseModeOptionCount(", "int MikuPan_GetThemeOptionCount(")


def run(code):
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp)
        (path / "test.cpp").write_text(code, encoding="utf-8")
        args = shlex.split(os.environ.get("CXX", "c++"))
        deps = Path(os.environ.get("FFV_DEPS_DIR", ROOT.parent / "deps"))
        args += ["-I", str(deps / "inipp/inipp")]
        args += ["-std=c++20", "-ffp-contract=off", "-no-pie", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            args += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
        args += ["-I", str(ROOT / "src"), "-I", str(ROOT / "vita/gpu_gxm"), "-pthread",
                 str(ROOT / "src/graphics/graph3d/sg_skinpool.cpp")]
        subprocess.run(args + [str(path / "test.cpp"), "-o", str(path / "test")], check=True)
        subprocess.run([path / "test"], check=True)


COMMON = r"""
#if defined(__ARM_NEON__) || defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
typedef unsigned char u_char;
typedef unsigned int u_int;
typedef unsigned long u_long;
"""

GRAIN = r"""
#include "graphics/graph3d/sg_skinpool.h"
#include "mikupan/mikupan_vita_finder_diag.h"
unsigned MikuPan_VitaFinderSkipMask;
constexpr float PI = 3.1415927f;
constexpr int SCE_GS_PSMT8=19;
struct sceGsTex0 {
    int TBP0=0x37fc,TBW=2,PSM=19,TW=7,TH=7,TCC=1,TFX=0,CBP=0x383c,CPSM=0,CSM=0,CSA=0,CLD=1;
};
struct SPRITE_DATA {
    sceGsTex0 g_GsTex0;
    int g_nTexSizeW,g_nTexSizeH,g_bMipmapLv,g_GsMiptbp1,g_GsMiptbp2;
    float pos_x,pos_y,pos_z,size_w,size_h,scale_w,scale_h;
    unsigned clamp_u,clamp_v;
    int rot_center;
    float angle;
    int r,g,b,alpha,mask;
};
struct { struct { int dither_mode=0,noise_mode=MIKUPAN_NOISE_DEFAULT; } renderer; } mikupan_configuration;
u_char grain_alpha[128 * 128], grain_grey[128 * 128];
bool grain_changed = true;
int scene_w = 960, scene_h = 544, creates, uploads, draws;
u_int texels[128 * 128];
float drawn_quad[4][12];
u_long drawn_blend;
float SgSinf(float x) { return std::sin(x); }
unsigned MikuPan_GPUGetSceneWidth() { return scene_w; }
unsigned MikuPan_GPUGetSceneHeight() { return scene_h; }
void MikuPan_GetFrameRenderResolution(float *w, float *h) { *w = 791; *h = 448; }
unsigned MikuPan_GPUCreateTextureRGBA8(int w, int h, const void *p, int pitch, int repeat, int) {
    assert(w == 128 && h == 128 && pitch == 512 && repeat == 1);
    ++creates; std::memcpy(texels, p, sizeof(texels)); return 5;
}
void MikuPan_GPUUploadTextureRGBA8(unsigned id, int w, int h, const void *p, int pitch) {
    assert(id == 5 && w == 128 && h == 128 && pitch == 512);
    ++uploads; std::memcpy(texels, p, sizeof(texels));
}
void EffectScrBuildQuad(float (&v)[4][12], const SPRITE_DATA &, float, float, float, float, int alpha) {
    assert(alpha == 128);
    for (int i=0;i<4;i++) {
        std::fill_n(v[i],12,0.f);
        std::fill_n(v[i]+4,4,1.f);
        v[i][8]=(i&1)?.8f:-.8f;
        v[i][9]=(i&2)?-1.f:1.f;
    }
}
void MikuPan_RenderScreenGrain(sceGsTex0 *, unsigned id, float *quad, int nearest, u_long blend) {
    assert(id == 5 && nearest == 1);
    std::memcpy(drawn_quad, quad, sizeof(drawn_quad)); drawn_blend = blend; ++draws;
}
"""

GRAIN_MAIN = r"""

#include <atomic>
// One GS layer. The two approximations of the real path are 8-bit texels and
// an alpha limited to 1.0.
double Gs(u_long blend, double d, double c, double a) {
    switch (blend) {
        case 0x41: return d + d * a - c * a;
        case 0x42: return d - c * a;
        case 0x44: return d + (c - d) * a;
        case 0x48: return d + c * a;
        case 0x49: return d + d * a;
    }
    std::abort();
}

int main() {
    std::mt19937 rng(20261223);
    assert(MikuPanSkinPool::Start());
    for (unsigned j=0;j<16384;++j) {
        constexpr unsigned char edges[]={0,1,128,255};
        grain_alpha[j]=edges[j%4]; grain_grey[j]=edges[(j/4)%4];
    }
    for (int s : {-1,0,1}) for (int w : {0,1,64,65,128,192,193,255}) {
        int weights[]={w,255-w,w};
        u_int ref[16384],actual[16384],sr[16384],sa[16384];
        MikuPan_VitaFinderSkipMask=MIKUPAN_SKIP_GRAIN_WORKER | MIKUPAN_SKIP_GRAIN_SIMD;
        EffectScrCombineGrain(ref,weights,s);
        SwizzleRgba8Pot(sr,(u_char*)ref,512,128,128);
        for (unsigned mask : {0u,unsigned(MIKUPAN_SKIP_GRAIN_WORKER),unsigned(MIKUPAN_SKIP_GRAIN_SIMD)}) {
            MikuPan_VitaFinderSkipMask=mask;
            memset(actual,0x55,sizeof actual);
            EffectScrCombineGrain(actual,weights,s);
            SwizzleRgba8Pot(sa,(u_char*)actual,512,128,128);
            assert(!memcmp(ref,actual,sizeof ref) && !memcmp(sa,sr,sizeof sr));
        }
    }
    MikuPan_VitaFinderSkipMask=0;
    std::atomic<bool> release=false;
    assert(MikuPanSkinPool::Submit([](void *p) {
        while (!static_cast<std::atomic<bool>*>(p)->load()) {}
    },&release));
    GrainInvalidatePattern();
    GrainPredict(0x41,30,70);
    GrainBeginFrame();
    GrainTrySubmit();
    assert(!grain.inflight && !grain.ready);
    unsigned busy[16384],stopped[16384];
    int weights[]={255,193,128};
    EffectScrCombineGrain(busy,weights,1);
    release=true;
    MikuPanSkinPool::Shutdown();
    EffectScrCombineGrain(stopped,weights,1);
    assert(!memcmp(busy,stopped,sizeof busy));
    GrainPredict(0x41,30,70);
    GrainBeginFrame();
    GrainTrySubmit();
    assert(!grain.inflight && !grain.ready);
    assert(MikuPanSkinPool::Start());
    // Independent scalar oracle for the original fixed-point GS fold.
    for (unsigned seed : {1u, 217u, 0x4011ab19u}) {
        std::mt19937 input(seed);
        for (auto &a : grain_alpha) a = input();
        for (auto &c : grain_grey) c = input();
        for (int sign : {0, 1, -1}) for (int phase=0; phase<360; phase+=17) {
            int w[3];
            for (int i=0;i<3;i++)
                w[i] = int((1+std::sin((phase+120*i)*PI/180))*(sign<0?64:127));
            u_int actual[16384], expected[16384];
            EffectScrCombineGrain(actual,w,sign);
            for (unsigned p=0;p<16384;p++) {
                unsigned prod=16384, sum=0, c=0;
                for (int j=0;j<3;j++) {
                    const unsigned q=p^(j==1?64:j==2?8192:0);
                    const unsigned l=grain_alpha[q]*w[j], m=16384+sign*l;
                    sum+=l;
                    prod=j==0?m:((j==2?std::min(prod,32768u):prod)*m)>>14;
                    c=((c*m)>>14)+((l*grain_grey[q])>>8);
                    if (j==1) c=std::min(c,65535u);
                }
                unsigned a=sign==0?sum:sign>0?prod-16384:16384-prod;
                a=std::min((a*255+8192)>>14,255u);
                unsigned grey=a?(c*((255u<<16)/(64*a)))>>16:0;
                expected[p]=(a<<24)|std::min(grey,255u)*0x10101u;
            }
            static_assert(sizeof actual==65536);
            assert(!memcmp(expected,actual,sizeof actual));
        }
    }
    SPRITE_DATA sd;
    auto fill = [&](int alpha_max, int grey_max) {
        u_char grey[256];
        for (auto &g : grey) g = rng() % grey_max;
        for (int i = 0; i < 128 * 128; ++i) {
            grain_alpha[i] = rng() % alpha_max;
            grain_grey[i] = grey[grain_alpha[i]];
        }
        grain_changed = true;
    };
    double worst = 0;
    long limited = 0, total = 0;
    struct { int alpha, grey; float alp; u_long blend; } cases[] = {
        {101, 64, 53, 0x41}, {101, 64, 80, 0x41}, {106, 101, 24, 0x48},
        {64, 128, 24, 0x44}, {128, 64, 20, 0x49}, {70, 120, 32, 0x42},
    };
    for (auto &c : cases) {
        fill(c.alpha, c.grey);
        for (int phase = 0; phase < 360; phase += 8) {
            assert(EffectScrDrawGrain(sd, c.blend, 0, 0, phase, c.alp));
            assert(drawn_blend == c.blend);
            for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) {
                const double cd = .1 + .3 * ((x * 7 + y) % 10) / 10;
                double expected = cd, boost = 1;
                const int offset[3][2] = {{0, 0}, {64, 0}, {0, 64}};
                for (int i = 0; i < 3; ++i) {
                    const int p = ((y + offset[i][1]) & 127) * 128 + ((x + offset[i][0]) & 127);
                    const int af = int((std::sin(((phase + i * 120.f) * PI) / 180.f) + 1.f) * c.alp);
                    const double a = grain_alpha[p] / 128. * af / 128.;
                    expected = Gs(c.blend, expected, grain_grey[p] / 255., a);
                    boost *= 1 + a;
                }
                ++total;
                const u_int t = texels[y * 128 + x];
                assert((t & 255) == ((t >> 8) & 255) && (t & 255) == ((t >> 16) & 255));
                if ((c.blend == 0x41 || c.blend == 0x49) && boost >= 2) {
                    assert(t >> 24 == 255);
                    ++limited;
                    continue;
                }
                const double actual = Gs(c.blend, cd, (t & 255) / 255., (t >> 24) / 255.);
                worst = std::max(worst, std::abs(actual - expected));
            }
        }
    }
    std::printf("grain: worst error %.4f, %.2f%% limited\n", worst, 100. * limited / total);
    assert(worst < 2. / 255);
    // Extreme settings must saturate rather than wrap.
    std::fill_n(grain_alpha, 128 * 128, 255);
    std::fill_n(grain_grey, 128 * 128, 255);
    grain_changed = true;
    assert(EffectScrDrawGrain(sd, 0x41, 0, 0, 30, 255));
    for (u_int t : texels) assert(t >> 24 == 255);

    // An unchanged layer is not uploaded again, and a blank one not drawn.
    fill(64, 64);
    const int before = creates + uploads, drawn = draws;
    for (int i = 0; i < 3; ++i) assert(EffectScrDrawGrain(sd, 0x41, i, i, 40, 50));
    assert(creates == 1 && creates + uploads == before + 1 && draws == drawn + 3);
    assert(EffectScrDrawGrain(sd, 0x41, 0, 0, 40, 0) && draws == drawn + 3);
    assert(!EffectScrDrawGrain(sd, 0, 0, 0, 40, 50) && draws == drawn + 3);

    // Switch live without altering the combined texture or the scroll phase.
    assert(MikuPan_GetSelectedNoiseModeOption()==1 && MikuPan_GetNoiseModeOptionCount()==3);
    assert(!MikuPan_SelectNoiseModeOption(-1) && !MikuPan_SelectNoiseModeOption(3));
    for (auto size : {std::pair{960,544}, {768,448}, {672,384}, {576,320}})
    for (float scroll : {0.f, 3.75f, 127.9f, -9908638.f})
    for (int mode : {1, 0, 2, 1}) {
        scene_w = size.first; scene_h = size.second;
        assert(MikuPan_SelectNoiseModeOption(mode));
        assert(MikuPan_GetSelectedNoiseModeOption()==mode);
        const int old_draws=draws, old_uploads=creates+uploads;
        assert(EffectScrDrawGrain(sd, 0x41, scroll, scroll, 40, 50));
        assert(creates+uploads==old_uploads && draws==old_draws+(mode!=2));
        sceGsTex0 unrelated=sd.g_GsTex0;
        unrelated.CBP++;
        assert(!MikuPan_IsScreenDitherHidden(&unrelated));
        assert(bool(MikuPan_IsScreenDitherHidden(&sd.g_GsTex0))==(mode==2));
        float other[4][12]={};
        EffectScrBuildQuad(other,sd,0,0,1,1,128);
        for(int i=0;i<4;i++){
            other[i][0]=.03125f+(i&1?5.f:0);
            other[i][1]=.09375f+(i&2?4.f:0);
        }
        float copy[4][12]; memcpy(copy,other,sizeof(copy));
        MikuPan_MatchScreenDitherToRenderResolution(&unrelated,&other[0][0],4);
        assert(!memcmp(copy,other,sizeof(copy)));
        MikuPan_ApplyScreenDitherPresentationScale(&sd.g_GsTex0,&other[0][0],4);
        MikuPan_ExpandScreenEffectQuadNoStretch(&other[0][0],4);
        memcpy(copy,other,sizeof(copy));
        MikuPan_MatchScreenDitherToRenderResolution(&sd.g_GsTex0,&other[0][0],4);
        if(mode!=1) assert(!memcmp(copy,other,sizeof(copy)));
        if(mode==2) {
            assert(EffectScrDrawGrain(sd,0,0,0,90,128)); // even unsupported blends cannot fall back
            assert(creates+uploads==old_uploads && draws==old_draws);
            continue;
        }
        for (int axis = 0; axis < 2; ++axis) {
            const float *first = drawn_quad[0], *last = drawn_quad[3];
            const int n = axis ? scene_h : scene_w;
            assert(first[8 + axis] == (axis ? 1 : -1) && last[8 + axis] == (axis ? -1 : 1));
            const float span=mode==1?n:(axis?256:400); // 640x512 / 2, 1.25x wider
            assert(fabsf((last[axis]-first[axis])*128-span)<.001f);
            assert(fabsf((other[3][axis]-other[0][axis])*128-span)<.001f);
            if(mode==1) for (int i = 0; i < n; ++i) {
                const double uv = first[axis] + (last[axis] - first[axis]) * (i + .5) / n;
                assert(fabs(uv*128-((int(std::floor(scroll))&127)+i+.5))<.0001);
            }
        }
    }
    MikuPanSkinPool::Shutdown();
    std::puts("grain layers, two bands, busy/shutdown, linear and swizzled RGBA8 OK");
}
"""

TICKS = r"""
#define SCE_GS_SET_TEX1(...) 0
#define SCE_GS_SET_ALPHA_1(...) 0x44
#define SCE_GS_SET_ZBUF_1(...) 0
#define SCE_GS_SET_TEST_1(...) 0
#define SCE_GIF_SET_TAG(...) 0
struct DRAW_ENV {int tex1,alpha,zbuf,test,clamp,prim;};
using sceVu0FVECTOR=float[4];
struct alignas(16) u_long128 { unsigned words[4]; };
struct sceGsLoadImage {};
struct { int mode; } plyr_wrk;
struct { sceVu0FVECTOR i; } camera;
int eff_dith_off, stop_effects, waits, rng, gs_uploads;
bool mikupan_hidden_game_tick;
void sceGsSetDefLoadImage(sceGsLoadImage*,int,int,int,int,int,int,int){}
void sceGsExecLoadImage(sceGsLoadImage*,u_long128*){++gs_uploads;}
void FlushCache(int){}
void sceGsSyncPath(int,int){}
void WaitFrameTop(int){++waits;}
float vu0Rand(){++rng;return .5f;}
bool CamChangeCheck(){return false;}
void Vu0CopyVector(float *a,const float *b){memcpy(a,b,16);}
void EffectScrDitherMotion(float*,float &x,float &y){x=y=0;}
void SetTexDirectS2(int,SPRITE_DATA*,DRAW_ENV*,int=0){std::abort();}
"""

TICK_MAIN = r"""
int main(){
    assert(MikuPan_SelectNoiseModeOption(2));
    for(bool hidden:{false,true,false}){
        mikupan_hidden_game_tick=hidden;
        SubDither3(2,10,8,64,128);
    }
    assert(!draws && !creates && !uploads && grain_changed);
    assert(rng==16640 && gs_uploads==2 && waits==1);
    assert(MikuPan_SelectNoiseModeOption(1));
    SubDither3(2,10,8,64,128);
    assert(draws==1 && creates==1 && !uploads && !grain_changed);
    SPRITE_DATA sd{};
    assert(EffectScrDrawGrain(sd,0x48,0,0,24,10));
    assert(draws==2 && !uploads); // same phase and weights after three silent ticks
    assert(MikuPanSkinPool::Start());
    MikuPan_VitaFinderSkipMask=MIKUPAN_SKIP_GRAIN_SPEC;
    GrainBeginFrame();
    GrainTrySubmit();
    assert(!grain.inflight);
    MikuPan_VitaFinderSkipMask=0;
    for(int dim=-1;dim<5;dim++){
        GrainPredict(0x41,45,77);
        GrainBeginFrame();
        GrainTrySubmit();
        assert(grain.inflight && !grain.ready);
        GrainTrySubmit();
        GrainFinish();
        assert(grain.ready && !grain.inflight);
        GrainKey k=grain.job;
        if(dim>=0 && dim<4) ++k.weight[dim];
        if(dim==4) ++k.pattern;
        assert(GrainConsume(k)==(dim<0));
        assert(!GrainConsume(grain.job));
    }
    unsigned saved[16384],ref[16384],sa[16384],sr[16384];
    for(int j=0;j<4;++j){
        GrainPredict(0x41,45,77);
        GrainBeginFrame();
        GrainTrySubmit();
        assert(grain.inflight);
        if(j==3){
            unsigned gen=grain.pattern;
            EffectScrUploadGrain(64,128);
            assert(grain.pattern!=gen && !grain.inflight && !grain.ready);
        }
        const int blend=j==1?0x44:0x41;
        GrainKey actual=GrainWeights(blend,45,j==2?76:77);
        grain_changed=true;
        assert(EffectScrDrawGrain(sd,blend,0,0,45,j==2?76:77));
        assert(!grain.inflight && !grain.ready);
        memcpy(saved,texels,sizeof saved);
        EffectScrCombineGrain(ref,actual.weight,actual.weight[3]);
        SwizzleRgba8Pot(sr,(u_char*)ref,512,128,128);
        SwizzleRgba8Pot(sa,(u_char*)saved,512,128,128);
        assert(!memcmp(saved,ref,sizeof ref) && !memcmp(sa,sr,sizeof sr));
    }
    assert(rng==33280 && gs_uploads==4);
    stop_effects=1;
    SubDither3(2,10,8,64,128);
    GrainBeginFrame();
    GrainTrySubmit();
    assert(grain.inflight);
    int before=uploads;
    SubDither3(2,10,8,64,128);
    assert(!grain.inflight && before==uploads);
    stop_effects=0;
    mikupan_hidden_game_tick=true;
    SubDither3(2,10,8,64,128);
    mikupan_hidden_game_tick=false;
    GrainBeginFrame();
    GrainTrySubmit();
    SubDither3(2,10,8,64,128);
    before=uploads;
    assert(EffectScrDrawGrain(sd,0x48,0,0,40,10));
    assert(uploads==before && rng==33280 && waits==1);
    GrainPredict(0x41,75,31);
    GrainBeginFrame();
    GrainTrySubmit();
    assert(grain.inflight);
    fail_upload=true;
    grain_changed=true;
    assert(!EffectScrDrawGrain(sd,0x41,0,0,75,31));
    assert(grain_changed && !grain.ready && !grain.inflight);
    fail_upload=false;
    assert(EffectScrDrawGrain(sd,0x41,0,0,75,31));
    assert(!grain_changed && rng==33280);
    GrainBeginFrame();
    GrainTrySubmit();
    assert(!grain.inflight); // no new prediction since the previous submission
    SubDither4(10,8);
    GrainBeginFrame();
    GrainTrySubmit();
    assert(grain.inflight);
    SubDither4(10,8);
    assert(!grain.inflight && !grain.ready);
    before=uploads;
    assert(EffectScrDrawGrain(sd,0x44,0,0,8,10) && uploads==before);
    SubDither3(2,10,8,64,128);
    assert(uploads==before+1 && rng==33280 && gs_uploads==4);
    MikuPanSkinPool::Shutdown();
}
"""

FADE = r"""
typedef int GLsizeiptr;
struct MikuPan_TextureInfo { unsigned id; };
struct Buffer { unsigned id; };
struct MikuPan_PipelineInfo { unsigned vao; Buffer buffers[1]; } pipeline_info{1, {{1}}};
enum { GL_TRIANGLES, GL_ARRAY_BUFFER, GL_TEXTURE0, SPRITE_SHADER, UV4_COLOUR4_POSITION4 };
struct { unsigned negative_source_texture_id; } g_photo_debug;
MikuPan_TextureInfo preview;
MikuPan_TextureInfo &PhotoPreview() { return preview; }
constexpr int W = 960, H = 544;
unsigned bound;
float strength;
std::vector<float> uploaded;
std::vector<int> image(W * H);
float opacity;
void MikuPan_GetFrameRenderResolution(float *w, float *h) { *w = 791; *h = 448; }
void MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(float *p, float w, float h, float x, float y) {
    p[0] = (x - 320) * 2 / w; p[1] = (224 - y) * 2 / h;
}
float MikuPan_ConvertScaleColor(u_char c) { return std::min(c / 128.f, 1.f); }
void MikuPan_FlushTexturedSpriteBatch() {}
void MikuPan_SetCurrentShaderProgram(int) {}
void MikuPan_SetUniform1iToCurrentShader(int, const char *) {}
void MikuPan_SetUniform1fToCurrentShader(float v, const char *) { strength = v; }
void MikuPan_SetRenderState2D() {}
MikuPan_PipelineInfo *MikuPan_GetPipelineInfo(int) { return &pipeline_info; }
void MikuPan_BindVAO(unsigned) {}
void MikuPan_ActiveTextureCached(int) {}
void MikuPan_BindTexture2DCached(unsigned id) { bound = id; }
void MikuPan_StreamUploadFull(int, unsigned, GLsizeiptr n, const float *p) { uploaded.assign(p, p + n / 4); }
void MikuPan_PerfDrawCall() {}
void MikuPan_TimedDrawArrays(int, int first, int count) {
    assert(!first && int(uploaded.size()) == count * 12);
    assert(strength == (bound == 7 ? 1 : 0));
    for (int i = 0; i < count; i += 6) {
        const float *a = &uploaded[i * 12], *b = a + 5 * 12; // opposite corners
        opacity = a[7];
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
            const float px = 2 * (x + .5f) / W - 1, py = 1 - 2 * (y + .5f) / H;
            if (px < a[8] || px >= b[8] || py > a[9] || py <= b[9]) continue;
            image[y * W + x] += bound;
            const float u = a[0] + (b[0] - a[0]) * (px - a[8]) / (b[8] - a[8]);
            const float v = a[1] + (b[1] - a[1]) * (py - a[9]) / (b[9] - a[9]);
            // The surround is not scaled at all.
            if (bound == 7)
                assert(std::abs(u * W - x - .5f) < .01f && std::abs(v * H - y - .5f) < .01f);
            else
                assert(u > 0 && u < 1 && v > 0 && v < 1);
        }
    }
}
"""

FADE_MAIN = r"""
int main() {
    assert(!MikuPan_RenderPhotoReviewFade(128, 80, 384, 256, 128));
    g_photo_debug.negative_source_texture_id = 7;
    assert(!MikuPan_RenderPhotoReviewFade(128, 80, 384, 256, 128));
    preview.id = 9;
    assert(MikuPan_RenderPhotoReviewFade(128, 80, 384, 256, 0));
    assert(uploaded.empty());
    assert(MikuPan_RenderPhotoReviewFade(128, 80, 384, 256, 64));
    assert(opacity == .5f && strength == 0);
    int photo = 0;
    for (int pixel : image) { // every pixel of the screen exactly once
        assert(pixel == 7 || pixel == 9);
        photo += pixel == 9;
    }
    const double expected = 384. * W / 791 * 256 * H / 448;
    assert(std::abs(photo - expected) < 1000);
    assert(image[0] == 7 && image[W * H - 1] == 7 && image[W * H / 2 + W / 2] == 9);
    std::puts("photo review fade covers the whole screen OK");
}
"""


class Grain(unittest.TestCase):
    def test_worker_order(self):
        src = (ROOT / "src/graphics/graph3d/gra3d.cpp").read_text(encoding="utf-8")
        for name in ("SceneSortUnit", "gra3dDraw"):
            body = function(src, name)
            self.assertLess(body.index("MikuPan_SgFinishAsyncWeightedSkin();"), body.index("GrainTrySubmit();"))
            self.assertLess(body.index("GrainTrySubmit();"), body.index("DrawFurniture("))
        self.assertLess(body.index("GrainFinish();"), body.index("Gra3dEnemyPrepSubmit();"))

    def test_combined_layer(self):
        screen = SCREEN.read_text(encoding="utf-8")
        compat = (MIKU / "gameplay/mikupan_effect_compat.cpp").read_text(encoding="utf-8")
        code = (COMMON + "#define __vita__ 1\n" + MODES + GRAIN + OPTIONS
                + section(compat, "#define MIKUPAN_SCREEN_DITHER_TBP0", "int MikuPan_TryScreenNegativeOverlay(")
                + section(screen, "struct GrainKey", "static void EffectScrGrainQuad")
                + function(screen, "EffectScrGrainQuad") + function(screen, "EffectScrDrawGrain"))
        self.assertIn("MikuPanSkinPool::Submit", code)
        self.assertLess(code.index("MikuPanSkinPool::Submit"), code.index("MikuPanSkinPool::Wait"))
        # GCC 13 ARM32 lacks the paired loads used only by the unrelated
        # tiled readback helper later in this header.
        swizzle = (ROOT / "vita/gpu_gxm/gxm_swizzle.h").read_text(encoding="utf-8")
        swizzle = swizzle[:swizzle.rindex("#if defined", 0, swizzle.index("// GXM surfaces start"))] + "#endif\n"
        run(code + "\n" + swizzle + GRAIN_MAIN)
        # Test a rejected ring upload and retry with the real GXM draw branch.
        tick_code = code.replace("struct GrainKey", r"""
#define MIKUPAN_USE_GXM_BACKEND 1
bool fail_upload;
unsigned MikuPan_VitaGrainTexture(const unsigned *p) {
    if (!p) return creates ? 5 : 0;
    assert(!fail_upload || creates);
    if (fail_upload) return 0;
    if (creates) ++uploads;
    else ++creates;
    memcpy(texels,p,sizeof(texels));
    return 5;
}
struct GrainKey""", 1)
        run(tick_code + "\n" + swizzle + TICKS + function(screen, "EffectScrUploadGrain") + "\n"
            + function(screen, "SubDither3") + "\n" + function(screen, "SubDither4") + TICK_MAIN)

    def test_noise_ini(self):
        ini = (MIKU / "mikupan_config_ini.cpp").read_text(encoding="utf-8")
        config = (MIKU / "mikupan_config.cpp").read_text(encoding="utf-8")
        self.assertIn("MIKUPAN_NOISE_DEFAULT", section(config, "MikuPan_Config mikupan_configuration", "};"))
        for vita in (True, False):
            code = COMMON + """
#include <iomanip>
#include <sstream>
#include "inipp.h"
using Ini = inipp::Ini<char>;
#define info_log(...) ((void)0)
""" + ("#define __vita__ 1\n" if vita else "") + MODES
            code += section(ini, "template <typename T>\nstd::string ConfigValueToString", "void ApplyString(")
            code += function(config, "MikuPan_ConfigClampIndex")
            code += """
struct { struct { int noise_mode; } renderer; } mikupan_configuration;
int load(const std::string &text){
    Ini ini;
    std::istringstream input(text);
    ini.parse(input);
    auto *renderer=&mikupan_configuration.renderer;
"""
            code += section(ini, "    mikupan_configuration.renderer.noise_mode =", '    ApplyValue(ini, "renderer", "smooth_2d"')
            code += section(config, "    renderer->noise_mode =", "    renderer->smooth_2d =")
            code += """
    return renderer->noise_mode;
}
int main(){
    for(int mode=0;mode<3;++mode){
        Ini ini;
        mikupan_configuration.renderer.noise_mode=mode;
"""
            code += section(ini, '    SetValue(ini, "renderer", "noise_mode"', '    SetValue(ini, "renderer", "smooth_2d"')
            code += r"""
        std::ostringstream out;
        ini.generate(out);
        assert(load(out.str())==mode);
    }
    for(auto invalid:{"", "noise_mode=-1", "noise_mode=3", "noise_mode=99999999999", "noise_mode=1x"}){
        mikupan_configuration.renderer.noise_mode=2;
        assert(load(std::string("[renderer]\n")+invalid+"\n")==MIKUPAN_NOISE_DEFAULT);
    }
#ifdef __vita__
    static_assert(MIKUPAN_NOISE_DEFAULT==1);
#else
    static_assert(MIKUPAN_NOISE_DEFAULT==0);
#endif
}
"""
            run(code)

    def test_photo_review_fade(self):
        texture = TEXTURE.read_text(encoding="utf-8")
        run(COMMON + FADE + function(texture, "MikuPan_RenderPhotoReviewFade") + FADE_MAIN)


if __name__ == "__main__":
    unittest.main()
