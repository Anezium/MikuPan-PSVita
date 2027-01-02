#!/usr/bin/env python3
"""Round 8C host parity tests. Pass --arm <EU Release compile_commands.json> for Vita syntax."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

import test_vita_grid as grid
import test_vita_opt60_fx as fx
import test_vita_opt60_mirror as mirror

TOOLS = Path(__file__).resolve().parent
SRC = grid.SRC
FILES = ("sgsu", "mikupan_mesh_render", "mikupan_meshcache", "mikupan_sprite",
         "effect_scr", "effect_ene", "effect_oth", "effect_obj")


def arm_check(database):
    commands = json.loads(Path(database).read_text(encoding="utf-8"))
    def check(stem):
        row, = [c for c in commands if Path(c["file"]).name == stem + ".cpp"]
        args = row.get("arguments") or shlex.split(row["command"])
        assert "-DBUILD_EU_VERSION=1" in args and "-DNDEBUG" in args
        assert "-mfpu=neon" in args and "-mcpu=cortex-a9" in args
        assert "arm-vita-eabi-g++" in args[0]
        flags = [x for i, x in enumerate(args) if x not in ("-o", "-c") and args[i-1] != "-o"]
        p = subprocess.run(flags + ["-ffp-contract=off", "-fsyntax-only"], cwd=row["directory"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        print(stem, p.returncode, flush=True)
        if p.returncode:
            print(p.stdout.decode("utf-8", errors="replace")[-2600:])
            return stem

    with ThreadPoolExecutor(max_workers=4) as pool:
        failed = [name for name in pool.map(check, FILES) if name]
    if failed:
        raise SystemExit(str(failed))


if __name__ == "__main__" and sys.argv[1:2] == ["--arm"]:
    sys.exit(arm_check(sys.argv[2]))



def read(path):
    return path.read_text(encoding="utf-8")


def run(work, name, source):
    src = work / (name + ".cpp")
    src.write_text(source, encoding="utf-8")
    flags = ["-std=c++17", "-O2", "-g", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
             "-fno-strict-aliasing", "-I", work, "-I", TOOLS, "-I", SRC]
    san = os.environ.get("MIKUPAN_SANITIZE")
    if san:
        flags += ["-fsanitize=" + san, "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
    exe = work / name
    subprocess.run(shlex.split(os.environ.get("CXX", "c++")) + flags + [src, "-o", exe], check=True)
    subprocess.run([exe], check=True)
    print(name, "passed", flush=True)


section = fx.section

# Extend the existing host lane model. No fused instructions or numeric
# comparisons of payloads containing NaNs, signed zeros or padding.
LANES = r"""
#include <algorithm>
#include <arm_neon.h>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <sys/types.h>
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = float[4][4];
using float32x2_t = float __attribute__((vector_size(8)));
using uint32x2_t = unsigned __attribute__((vector_size(8)));
using uint8x16_t = unsigned char __attribute__((vector_size(16)));
struct uint8x16x2_t { uint8x16_t val[2]; };
struct uint8x16x4_t { uint8x16_t val[4]; };
struct uint32x4x4_t { uint32x4_t val[4]; };
template<class T> T load(const void *p){T t; memcpy(&t,p,sizeof(t)); return t;}
#define vld1q_u8 load<uint8x16_t>
#define vld1q_u8_x2 load<uint8x16x2_t>
#define vld1q_u8_x4 load<uint8x16x4_t>
#define vld1q_u32_x4 load<uint32x4x4_t>
template<class T> void store(void *p,T t){memcpy(p,&t,sizeof(t));}
#define vst1q_u8 store
#define vst1q_u8_x2 store
#define vst1q_u8_x4 store
uint8x16_t vdupq_n_u8(unsigned char x){uint8x16_t v; memset(&v,x,16);return v;}
uint8x16_t veorq_u8(uint8x16_t x,uint8x16_t y){return x^y;}
uint8x16_t vorrq_u8(uint8x16_t x,uint8x16_t y){return x|y;}
float32x4_t vabsq_f32(float32x4_t a){
    for(auto &x:a.v) x=fabsf(x); return a;
}
void vst2q_f32(float *p,float32x4x2_t a){
    for(int i=0;i<8;i++) p[i]=a.val[i%2].v[i/2];
}
void vst3q_f32(float *p,float32x4x3_t a){
    for(int i=0;i<12;i++) p[i]=a.val[i%3].v[i/3];
}
uint32x4_t vreinterpretq_u32_u8(uint8x16_t x){return load<uint32x4_t>(&x);}
uint32x4_t vreinterpretq_u32_f32(float32x4_t x){return load<uint32x4_t>(&x);}
uint32x4_t vdupq_n_u32(unsigned x){return {{x,x,x,x}};}
uint32x4_t vandq_u32(uint32x4_t x,uint32x4_t y){
    for(int i=0;i<4;i++) x.v[i]&=y.v[i]; return x;
}
uint32x2_t vget_low_u32(uint32x4_t x){return load<uint32x2_t>(x.v);}
uint32x2_t vget_high_u32(uint32x4_t x){return load<uint32x2_t>(x.v+2);}
uint32x2_t vorr_u32(uint32x2_t x,uint32x2_t y){return x|y;}
unsigned vget_lane_u32(uint32x2_t x,int i){return x[i];}
#define MINMAX(op) \
uint32x4_t v##op##q_u32(uint32x4_t x,uint32x4_t y){ \
    for(int i=0;i<4;i++) x.v[i]=std::op(x.v[i],y.v[i]);return x;} \
uint32x2_t v##op##_u32(uint32x2_t x,uint32x2_t y){ \
    return uint32x2_t{std::op(x[0],y[0]),std::op(x[1],y[1])};} \
uint32x2_t vp##op##_u32(uint32x2_t x,uint32x2_t y){ \
    return uint32x2_t{std::op(x[0],x[1]),std::op(y[0],y[1])};}
MINMAX(min)
MINMAX(max)
float32x2_t vget_low_f32(float32x4_t x){return load<float32x2_t>(x.v);}
float32x2_t vget_high_f32(float32x4_t x){return load<float32x2_t>(x.v+2);}
float32x2_t vdup_n_f32(float x){return float32x2_t{x,x};}
float32x2_t vdup_lane_f32(float32x2_t x,int i){return vdup_n_f32(x[i]);}
float32x2_t vsub_f32(float32x2_t x,float32x2_t y){return x-y;}
float32x2_t vmul_f32(float32x2_t x,float32x2_t y){return x*y;}
float32x4_t vmulq_lane_f32(float32x4_t a,float32x2_t b,int i){return vmulq_n_f32(a,b[i]);}
float32x4_t vmlaq_lane_f32(float32x4_t r,float32x4_t a,float32x2_t b,int i){
    return vaddq_f32(r,vmulq_n_f32(a,b[i]));
}
"""


def character(work):
    raw = (SRC / "graphics/graph3d/sgsu.cpp").read_bytes()
    assert b"\x97" in raw and b"\r" not in raw.replace(b"\r\n", b"\n")
    sg = raw.decode("latin1").replace("\r\n", "\n")
    mesh = read(SRC / "mikupan/rendering/mikupan_mesh_render.cpp")
    scan = section(mesh, "u_int *MikuPan_TryCharacterRun(", "if (!m) break;")
    assert scan.index("memcmp(CharacterTexture") < scan.index("SgMaterialRepeatIsNoop") < scan.index("nodes[count++]")
    assert scan.count("SgMaterialRepeatIsNoop") == 2 and "if (extra_copy) rigid_copy_only = false" in scan
    skin = read(SRC / "graphics/graph3d/sg_skin_inline.h")
    calc = section(skin, "template<bool normals>", "MIKUPAN_NAMESPACE_END")
    run(work, "skin", LANES + """
#define SG_SKIN_USE_NEON 0
namespace scalar {
""" + section(skin, "static inline void SgSkinCalcPosition", "\n#endif") + calc + """
}
#undef SG_SKIN_USE_NEON
#define SG_SKIN_USE_NEON 1
#define __vita__ 1
unsigned char ps2_virtual_ram[8192];
unsigned MikuPan_VitaFinderSkipMask;
constexpr unsigned MIKUPAN_SKIP_ACTOR_GRID = 1u << 19;
constexpr int SG_SKIN_PS2_RAM_BYTES = sizeof(ps2_virtual_ram);
struct SgCOORDUNIT { float other[9]; sceVu0FMATRIX lwmtx; int pad[11]; };
struct MikuPan_IndexedActor { unsigned *pairs; int count; unsigned char *pose; bool resident; };
struct MikuPan_VitaSectionTimer { explicit MikuPan_VitaSectionTimer(int){} };
constexpr int MIKUPAN_VITA_SECT_SV_COPY = 0;
bool mikupan_hidden_game_tick;
void MikuPan_SgEnsureVnMaterialized(){}
void SkinResolvePair(unsigned *it,const float *&p,const float *&n){
    p=(const float*)(ps2_virtual_ram+it[0]); n=(const float*)(ps2_virtual_ram+it[1]);
}
""" + section(skin, "static inline float32x4_t SgSkinNeonRot", "struct SgSkinBone") + calc
        + section(sg, "static bool VnSkeletonBytesMatch", "static int VnSkeletonStoreSnapshot")
        + section(sg, "static void SkinCopyLoop(", "static void SkinCalcLoopType2(")
        + section(mesh, "static __attribute__((noinline)) bool GatherIndexedActor", "// A changed source table")
        + r"""
int main(){
    std::mt19937 gen(29);
    for(auto &b:ps2_virtual_ram) b=gen();
    SgCOORDUNIT c[17]{};
    unsigned char snap[17*64+1];
    for(int i=0;i<17;i++) memcpy(c[i].lwmtx,ps2_virtual_ram+i*64,64);
    VnSkeletonCopyFromCoord(snap+1,c,17);
    assert(!memcmp(snap+1,ps2_virtual_ram,17*64));
    for(unsigned i=1;i<sizeof(snap);i++){
        assert(VnSkeletonBytesMatch(snap+1,c,17));
        snap[i]^=128; assert(!VnSkeletonBytesMatch(snap+1,c,17)); snap[i]^=128;
    }
    for(int n=1;n<=97;n++){
        unsigned pairs[194];
        sceVu0FVECTOR actual[194], src[194], ref[97], dst[97];
        unsigned char expected[3104], pose[3105];
        for(int i=0;i<2*n;i++){
            pairs[i]=1+gen()%(sizeof(ps2_virtual_ram)-16);
            memcpy(expected+16*i,ps2_virtual_ram+pairs[i],16);
        }
        MikuPan_IndexedActor actor{pairs,n,pose+1,false};
        assert(!GatherIndexedActor(&actor) && !memcmp(expected,pose+1,32*n));
        actor.resident=true; assert(GatherIndexedActor(&actor));
        pose[n*32]^=1; assert(!GatherIndexedActor(&actor) && !memcmp(expected,pose+1,32*n));
        SkinCopyLoop(actual,pairs,n);
        assert(!memcmp(expected,actual,32*n));
        bool same=true;
        SkinCopyLoop(actual,pairs,n,&same); assert(same==(n>=32));
        ((unsigned char*)actual)[32*n-1]^=1;
        SkinCopyLoop(actual,pairs,n,&same); assert(!same && !memcmp(expected,actual,n*32));
        sceVu0FMATRIX a,b;
        auto fill=[&](auto &v){for(auto &row:v) for(float &f:row) f=(int(gen()%20001)-10000)*.00031f;};
        fill(a);fill(b);fill(src);
        scalar::SgSkinCalcList<false>(ref,src,n,a,b); SgSkinCalcList<false>(dst,src,n,a,b);
        assert(!memcmp(ref,dst,n*16));
        scalar::SgSkinCalcList<true>(ref,src,n,a,b); SgSkinCalcList<true>(dst,src,n,a,b);
        assert(!memcmp(ref,dst,n*16));
    }
}
""")



def cache_and_finder(work):
    run(work, "cache", read(TOOLS / "test_vita_meshcache.cpp").split("int main(")[0] + r"""
int main(){
    checkAnimatedStream();
    for(unsigned n: {511u,512u,1025u,8192u}){
        auto *e = insert(0);
        std::vector<unsigned char> data(n+1);
        auto send=[&]{
            MikuPan_MeshCache_StreamVbo(e,0,n,data.data()+1);
            assert(TestBufferMatches(e->vbo[0],n,data.data()+1));
        };
        auto warm=[&]{
            for(int i=0;i<100 && e->stream_unhashed[0]!=MIKUPAN_MESHCACHE_HOT_RECHECK;i++){
                ++data[n]; send();
            }
            assert(e->stream_unhashed[0]==MIKUPAN_MESHCACHE_HOT_RECHECK);
        };
        warm(); ++data[n]; send();
        assert(bool(e->stream_valid[0])==(n<512));
        warm(); ++data[n/2]; send(); // Identical end samples, changed interior.
        assert(e->stream_valid[0]);
        send(); auto count=writes; send(); assert(writes==count);
        MikuPan_MeshCache_InvalidateSgd(owners);
    }
}
""")
    grid.generate(work)
    run(work, "finder", read(TOOLS / "test_vita_grid.cpp").split("int main(")[0] + r"""
int main(){
    const auto a=quad(.1f,.2f);
    for(int stale=0;stale<3;++stale){
        reset();
        MikuPan_ScreenCopyPhaseBeginIg2();
        assert(copy(a,MIKUPAN_SCREEN_COPY_REASON_AURA));
        tracked(a);
        assert(full==1 && g_screen_copy_phase.valid);
        if(stale) MarkTextureWritten(stale==1 ? scene:scratch);
        assert(copy(quad(0,0,1),MIKUPAN_SCREEN_COPY_REASON_FINDER,MIKUPAN_SCREEN_COPY_SAMPLE_BLUR));
        assert(full==(stale ? 2 : 1));
        MikuPan_ScreenCopyPhaseEnd();
    }
}
""")


def effects(work):
    screen = read(SRC / "graphics/graph2d/effect_scr.cpp")
    obj = read(SRC / "graphics/graph2d/effect_obj.cpp")
    sprite = read(SRC / "mikupan/rendering/mikupan_sprite.cpp")
    other = read(SRC / "graphics/graph2d/effect_oth.cpp")
    enemy = read(SRC / "graphics/graph2d/effect_ene.cpp")
    for source in (enemy, section(other, "void DrawNewPerticleSub(", "void SetSpirit("),
                   section(other, "void SetFaceSpirit(", "void SetSaveCameraLamp(")):
        # Preprocess Vita guards alone, with includes omitted.
        source = "\n".join(s for s in source.splitlines() if not s.lstrip().startswith("#include"))
        out = subprocess.check_output(["c++", "-x", "c++", "-D__vita__", "-E", "-P", "-"],
                                      input=source, text=True, encoding="utf-8")
        assert "Reserve2DPacket(" not in out and "pbuf[" not in out
    common = read(TOOLS / "test_vita_opt60_neon.cpp").split("namespace distortion")[0]
    common = common.replace('#include "parts_mat4_neon.inc"',
                            section(obj, "static inline uint32_t PartsMaxAbs", "typedef struct PartsMat4Neon")
                            + '#include "parts_mat4_neon.inc"')
    code = LANES + "#define PARTS_GRID_NEON 1\n" + common + r"""
using namespace parts;
#define __vita__ 1
#define EFFECT_SCR_GRID_NEON 1
struct sceGsTex0 { unsigned long bits; unsigned PSM,TBP0,TW,TH,CSA,CLD; };
constexpr float PS2_RESOLUTION_X_FLOAT=640, PS2_RESOLUTION_Y_FLOAT=448;
constexpr float PS2_CENTER_X=320,PS2_CENTER_Y=224;
constexpr float EFFECT_SCR_SCREEN_COPY_W=1024, EFFECT_SCR_SCREEN_COPY_H=256;
constexpr int MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES=4608, MIKUPAN_SCREEN_COPY_REASON_DEFORM=3;
int MikuPan_GetWindowWidth(){return 960;}
int MikuPan_GetWindowHeight(){return 544;}
float MikuPan_ConvertScaleColor(int x){return x/128.f;}
int EffectScrClampColor(int x){return std::clamp(x,0,255);}
void MikuPan_GetFullScreenHalfExtent(float *x,float *y){ *x=395.29413f;*y=224.f; }
float GetYOffsetf(){return .375f;}
bool mikupan_hidden_game_tick;
int draws,flushes,calls;
float vu0Rand(){return (++calls%127)*.0078125f;}
bool MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed(){return false;}
void MikuPan_FlushTexturedSpriteBatch(){flushes++;}
DEFWORK dw[25][33];
float got[825*12];
void MikuPan_RenderScreenCopyTriangles3DSTQIndexed(sceGsTex0*,float *v,int n,const uint16_t *idx,int ni,int,int){
    assert((n==825 && ni==4608)||(n==425 && ni==2304));
    for(int i=0;i<ni;i++) assert(idx[i]<n);
    memcpy(got,v,n*12*sizeof(float)); ++draws;
}
""" + section(sprite, "static bool MikuPan_MapFullDeformUV", "void MikuPan_RenderScreenCopyTriangles3DFullDeform(")
    code += section(screen, "struct EffectScrGridTransform", "\n#endif\n\nvoid MakeScrDeformPacket(")
    code += section(screen, "static inline int EffectScrDeformDrawRows(", "void SetDeform4(")
    code += r"""
void check_grid(int mode,float phase,bool hidden){
    mikupan_hidden_game_tick=hidden;
    draws=calls=flushes=0;
    float x0=-75.29413f,step=24.705883f, y0=GetYOffsetf();
    float fw=3.25f;
    if(mode==4) EffectScrRadialGrid<false,false>(nullptr,83,phase,fw,x0,step,y0);
    if(mode==5) EffectScrRadialGrid<true,false>(nullptr,83,phase,fw,x0,step,y0);
    if(mode==6) EffectScrRadialGrid<false,true>(nullptr,83,phase,fw,x0,step,y0);
    assert(calls==825 && draws==!hidden && flushes==hidden);
    if(hidden) return;
    calls=0;
    float ref[825*12];
    float y=y0;
    for(int j=0;j<=24;j++,y+=56.f/6.f){
        float x=x0;
        for(int i=0;i<=32;i++,x+=step){
            const auto &p=dw[j][i];
            float u=mode==5?x:i*step+x0,v=mode==5?y:(j*224)/24.f+y0;
            if(!i) u+=1; if(i==32) u-=1; if(!j) v+=1; if(j==24) v-=1;
            float f=vu0Rand()+1.f;
            float dy=SgSinf(p.mm1-phase)*fw*p.mm2*SgSinf((phase+p.rrr)*18.f)*f;
            float gx=p.sss*p.lll-p.ccc*dy+2048.f;
            float gy=mode==6?p.ccc*p.lll+p.sss*dy:p.ccc*p.lll-p.sss*dy;
            EffectScrGridTransform(83).write(ref+(j*33+i)*12,u/1024.f,(v-y0)/256.f,gx,gy*.5f+2048.f);
        }
    }
    assert(MikuPan_MapFullDeformUV(ref,825) && !memcmp(ref,got,sizeof(ref)));
}
struct SPRITE_DATA {
    sceGsTex0 g_GsTex0;
    unsigned clamp_u,clamp_v;
    float pos_x=-320.5f,pos_y=-224.5f,size_w=640,size_h=448,pos_z=0;
    int r=128,g=128,b=128;
    unsigned char alpha=0;
    int g_nTexSizeW=96,g_nTexSizeH=120;
};
struct DRAW_ENV {int alpha=0x44;};
bool MikuPan_IsScreenDitherTexture(sceGsTex0 *t){return t->bits==7;}
void MikuPan_ConvertPs2HalfScreenCoordToNDCMaintainAspectRatio(float *p,float w,float h,float x,float y){
    p[0]=x/w; p[1]=y/h;
}
float MikuPan_ConvertGsDepthToNDC(float z){return z;}
int stage;
void SetTexDirectS2(int,SPRITE_DATA*,DRAW_ENV*,int){assert(false);}
void MikuPan_ExpandScreenEffectQuadNoStretch(float*,int n){assert(n==4&&stage++==1);}
void MikuPan_RenderSprite2DFilteredGSAlpha(sceGsTex0*,float *v,int s,int a){
    assert(a==0x44&&!s&&stage++==2);memcpy(got,v,48*sizeof(float));
}
void MikuPan_RenderScreenCopyTriangles3DScreenPosGSAlpha(sceGsTex0*,float *p,int n,int pos,u_long blend){
    assert(n==6 && pos==1 && blend==0x48);memcpy(got,p,72*sizeof(float));
}
"""
    code += section(screen, "static void EffectScrBuildQuad(", "\n#endif")
    fade = section(screen, "void SubFadeFrame(", "void SetFadeFrame(")
    code += """
constexpr float PI=3.1415927f;
constexpr int SCE_GS_PSMT4=20,SCE_GS_PSMT8=19;
void fade_frame(SPRITE_DATA sd,int alp){
    DRAW_ENV de;
""" + section(fade, "if ((sd.g_GsTex0.PSM", "\n#endif") + "assert(false); }\n"
    code += r"""
void check_feedback(){
    SPRITE_DATA s{{7},0,0};
    for(int blur=0;blur<2;blur++) for(int wide=0;wide<2;wide++){
        s.pos_x=wide?-395.f:-320.5f; s.size_w=wide?790.f:640.f;
        stage=1;
        EffectScrFeedback(s,0x48,blur);
        assert(stage==(wide?1:2));
        float inset=blur?.5f:0.f;
        int k=0;
        for(int i:{0,2,1,1,2,3}){
            float *p=got+12*k++;
            assert(p[0]==(i%2?640-inset:inset)/1024.f && p[1]==(i/2?224-inset:inset)/256.f);
            assert(p[7]==(blur?128:s.alpha)/128.f);
        }
    }
    for(unsigned psm:{19u,20u}){
        s.g_GsTex0={1,psm,128,7,7,2,0};
        stage=1;
        fade_frame(s,30);
        assert(got[0]==.5f/128 && got[36]==95.5f/128 && got[37]==119.5f/128);
        assert(got[7]==30.f/128);
    }
}
"""
    utils = read(SRC / "mikupan/mikupan_utils.cpp")
    run(work, "effects", code + PARTICLES
        + section(utils, "float MikuPan_ConvertOverbrightColor(", "float MikuPan_ConvertColorFloat(")
        + section(other, "static u_char EffectClampColor(", "static float EffectTextureWidth(")
        + section(other, "static void EffectWriteTexturedVertex(", "static void EffectWriteScreenTexturedVertex(")
        + section(other, "static void EffectDrawHalo(", "void SetEffSQTex(")
        + section(other, "void DrawNewPerticleSub(", "void SetEneFace(") + EFFECT_MAIN)


PARTICLES = r"""
using sceVu0IVECTOR=int[4];
int monochrome_mode;
struct { int mode; } plyr_wrk;
sceVu0FMATRIX SgWSMtx;
auto MikuPan_GetWorldClipView(){return &SgWSMtx;}
void sceVu0RotTransPersN(sceVu0IVECTOR *p,const sceVu0FMATRIX,sceVu0FVECTOR*,int n,int){
    for(int i=0;i<n;++i) p[i][0]=p[i][1]=p[i][2]=1024;
}
void sceVu0RotTransPersNF(sceVu0FVECTOR *p,const sceVu0FMATRIX,sceVu0FVECTOR *s,int n,int){
    memcpy(p,s,n*sizeof(*s));
}
void MikuPan_ConvertPs2GSCoordToNDC(float *p,float w,float h,float x,float y){p[0]=x/w;p[1]=y/h;}
struct SPRT_DAT { sceGsTex0 tex0; int w,h; };
void MikuPan_RenderSprite3DWithStateGSAlpha(sceGsTex0*,float *p,u_long blend){
    assert(blend==0x48);memcpy(got,p,48*sizeof(float));
}
constexpr int MIKUPAN_GPU_BLEND_NORMAL=1;
int count;
void MikuPan_RenderUntexturedTriangles3D(float *p,int n,int,int blend){
    assert(n<=756 && blend==1); memcpy(got,p,n*8*sizeof(float));count=n;
}
"""

EFFECT_MAIN = r"""
int main(){
    std::mt19937 rng(777);
    auto rnd=[&]{return int(rng()%10000)*.0004f-2.f;};
    for(auto &row:dw) for(auto &p:row) p={rnd(),rnd()*250,rnd(),rnd(),rnd(),rnd()};
    for(int i=0;i<32;i++) for(int m=4;m<=6;m++){
        check_grid(m,rnd()*3,false);check_grid(m,0,true);
    }
    for(int i=0;i<4;i++) for(float v:{INFINITY,-INFINITY,NAN,1024.f,-1024.f,1023.9f}){
        float angles[]={1.f,-.3f,.4f,11.7f},wave[4];
        angles[i]=v;
        PartsSinRad4Neon(angles,wave);
        for(int j=0;j<4;j++){
            float r=SgSinf(angles[j]);
            assert((std::isnan(r)&&std::isnan(wave[j])) || !memcmp(&r,wave+j,4));
        }
    }
    float small[425*12]={},ref[425*12];
    for(int y=0;y<17;y++) for(int x=0;x<25;x++){
        float *p=small+(y*25+x)*12; p[0]=x*.0417f;p[1]=y*.062f;p[8]=rnd();p[9]=rnd();
    }
    memcpy(ref,small,sizeof(ref));
    mikupan_hidden_game_tick=false;
    EffectScrDrawGrid(nullptr,24,16,
        [&](int i){return small[i*12]*1024.f;},
        [&](int j){return small[j*25*12+1]*256.f;},
        [&](float *dst,int j,int i,float u,float v){
            memcpy(dst,small+(j*25+i)*12,48);
            dst[0]=u;dst[1]=v;
        });
    assert(MikuPan_MapFullDeformUV(ref,425) && !memcmp(got,ref,sizeof(ref)));
    check_feedback();
    EffectDrawHalo({{7,0,0,6,5,0,0},48,32},12,22,121,221,.75f,0x48,255,128,3,44);
    for(int i=0;i<4;i++){
        float *p=got+i*12;
        assert(p[0]==(i%2?47.5f:.5f)/64 && p[1]==(i/2?31.5f:.5f)/32);
        assert(p[4]==255/128.f && p[5]==1 && p[6]==3/128.f);
        assert(p[8]==(i%2?121:12)/960.f && p[9]==(i/2?221:22)/544.f);
        assert(p[10]==.75f && p[11]==1 && p[7]==44/128.f);
    }
    sceVu0FVECTOR pos[192]={};
    for(int i=0;i<192;i++) pos[i][0]=float(i);
    for(int mode=0;mode<2;mode++) for(int n:{0,1,2,7,63,64,65}){
        count=0;plyr_wrk.mode=mode;
        DrawNewPerticleSub(n,pos,1,2,3,4,5,6,127);
        const int rows=std::min(n,64);
        assert(count==std::max(0,rows-1)*12);
        int k=0;
        for(int j=0;j<2;j++) for(int i=0;i<rows-1;i++) for(int offset:{0,1,3,1,4,3}){
            const int v=i*3+j+offset,row=v/3;
            int alpha=((rows-row-1)*127)/rows;
            if(!mode) alpha=row*alpha/rows;
            const float *p=got+8*k++;
            assert(p[4]==v && p[0]==(v%3==1?1:4)/128.f && p[3]==(v%3==1?alpha:0)/128.f);
        }
    }
}
"""


def fire_fixture():
    other = read(SRC / "graphics/graph2d/effect_oth.cpp")
    return r"""
struct PARTICLE { float position[4], color[4]; };
struct HEAT_HAZE { PARTICLE particles[200]; };
struct { float fov; } camera{1};
struct { int mode, stts; } ingame_wrk;
constexpr int INGAME_MODE_MENU=1, INGAME_STTS_DSP3D_OFF=2, enemy_fire_scale=1;
int monochrome_mode;
void HeatHazeWorldMatrix(sceVu0FMATRIX,float*,float*){}
void MikuPan_GetFullScreenHalfExtent(float *x,float *y){*x=320;*y=224;}
void EffectTransformPoint(float *out,sceVu0FMATRIX*,const float *in){memcpy(out,in,16);}
int EffectGetClipFlags(float *p){return p[2]<0;}
""" + section(other, "static u_char EffectClampColor(", "static float EffectTextureWidth(")


def ghost_light(work):
    other = read(SRC / "graphics/graph2d/effect_oth.cpp")
    obj = read(SRC / "graphics/graph2d/effect_obj.cpp")
    # Identity clip and GS transforms isolate the actual field sampling math.
    code = LANES + r"""
struct EFFECT_CONT { void *pnt[5]; };
sceVu0FMATRIX SgWSMtx;
auto MikuPan_GetWorldClipView(){return &SgWSMtx;}
void sceVu0MulMatrix(sceVu0FMATRIX,sceVu0FMATRIX,sceVu0FMATRIX){}
""" + fire_fixture()
    body = (section(other, "void SampleEnemyFire(", "void* ContHeatHaze(")
            + section(obj, "static void FilterGhostLight(", "void MakePartsDeformPacket("))
    code += "namespace scalar {\n" + body + "}\n"
    code += "#define EFFECT_OTH_NEON 1\n#define PARTS_GRID_NEON 1\n" + body
    run(work, "ghost_light", code + r"""
int main(){
    std::mt19937 random(456);
    HEAT_HAZE haze{};
    float size=64;
    EFFECT_CONT fire{{&size,nullptr,&size,&haze,nullptr}};
    for(int trial=0;trial<48;++trial){
        size=trial==0?64.f:float(random()%401+1)*.517f;
        monochrome_mode=trial%2;
        for(auto &p:haze.particles){
            p.position[0]=float(1728+random()%640);
            p.position[1]=float(1936+random()%224);
            p.position[2]=trial && random()%9==0?-1.f:0.f;
            p.position[3]=trial?float(random()%5+31)/32.f:1.f;
            for(float &v:p.color) v=float(random()%300)+.25f;
            if(!trial) p.color[3]=128;
        }
        const int n=trial%3?289:trial==0?289:1+random()%288;
        float uv[289][2], light[289][3]={}, expected[289][3]={}, portable[289][3]={};
        for(int i=0;i<n;++i){
            uv[i][0]=float(random()%1025)/1024.f;
            uv[i][1]=(i/17)/16.f+(int(random()%9)-4)/64.f;
            if(i%13==0) uv[i][0]=uv[i][1]=0; // clipped placeholders
            if(trial%4==1 && i<17) uv[i][0]=2.f; // full horizontal rejection
            for(int c=0;c<3;c++)
                light[i][c]=portable[i][c]=expected[i][c]=float(random()%121)*.003f;
        }
        SampleEnemyFire(&fire,uv,light,n);
        scalar::SampleEnemyFire(&fire,uv,portable,n);
        // Unbounded scalar reference. No endpoint, row or lane rejection.
        for(int i=0;i<n;++i) for(const auto &p:haze.particles){
            if(p.color[3]<1 || p.position[2]<0) continue;
            const float w=p.position[3];
            float dx=(2*uv[i][0]-1)*320-(p.position[0]/w-2048);
            float dy=(2*uv[i][1]-1)*224-2*(p.position[1]/w-2048);
            float coverage=1-(fabsf(dx)+fabsf(dy))*(w/size);
            const float gray=(p.color[0]+p.color[1]+p.color[2])/3.f;
            if(coverage>0) for(int c=0;c<3;c++)
                expected[i][c]+=coverage*(EffectClampColor(int(p.color[3]))/128.f)*
                    (EffectClampColor(int(monochrome_mode?gray:p.color[c]))/128.f);
        }
        assert(!memcmp(expected,light,sizeof(light)) && !memcmp(expected,portable,sizeof(light)));
        for(int stride:{1,4,9,16,17}){
            const int count=(n/stride)*stride;
            float soft[289][2], ref[289][2];
            for(auto &v:soft) for(float &c:v) c=float(random()%127)*.007f;
            memcpy(ref,soft,sizeof(ref));
            FilterGhostLight(stride,count,light,soft);
            scalar::FilterGhostLight(stride,count,light,ref);
            assert(!memcmp(soft,ref,sizeof(ref)));
        }
    }
}
""")


def synchronized_mirror():
    """Run the entire mirror suite with a start handshake in its temporary VN fixture.

    Under TSan the 4000-vertex worker can finish before std::thread returns
    to the caller. Keep the original assertion and let the first scanner
    iteration release the worker. The subsequent scans still race publication.
    """
    original = mirror.write_vn_harness

    def synchronized(work, impl):
        original(work, impl)
        path = work / "test_vn.cpp"
        fixture = read(path)
        start = "std::thread worker([&]() {"
        assert fixture.count(start) == fixture.count("++scans;") == 1
        fixture = fixture.replace(start, "std::atomic<bool> scanning{false};\n" + start +
                                  "\nwhile (!scanning.load(std::memory_order_acquire)) std::this_thread::yield();")
        fixture = fixture.replace("++scans;", "if (++scans == 1) scanning.store(true, std::memory_order_release);")
        path.write_text(fixture, encoding="utf-8")

    mirror.write_vn_harness = synchronized
    try:
        mirror.check(TOOLS.parent)
    finally:
        mirror.write_vn_harness = original


if __name__ == "__main__" and "thread" in os.environ.get("MIKUPAN_SANITIZE", ""):
    synchronized_mirror()
elif __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        fx.generate_neon(work)
        ghost_light(work)
        character(work)
        cache_and_finder(work)
        effects(work)
