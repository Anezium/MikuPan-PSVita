#!/usr/bin/env python3
"""Exercise the EU film and deform paths with the actual GXM selectors."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

import test_vita_grid as grid
from test_vita_opt60_fx import generate_neon, section


TOOLS = Path(__file__).resolve().parent
SRC = grid.SRC
GRAPH = SRC / "graphics/graph2d"
SPRITE = SRC / "mikupan/rendering/mikupan_sprite.cpp"


def read(path):
    return path.read_text(encoding="utf-8")


def arm(database):
    entries = json.loads(read(database))
    for file in [GRAPH / name for name in ("effect.cpp", "effect_scr.cpp", "g2d_main.cpp")] + [SPRITE]:
        row, = [e for e in entries if (Path(e["directory"]) / e["file"]).resolve() == file]
        args = row.get("arguments") or shlex.split(row["command"])
        assert args[0].endswith("arm-vita-eabi-g++")
        assert {"-DBUILD_EU_VERSION=1", "-DNDEBUG", "-mfpu=neon", "-mcpu=cortex-a9"} <= set(args)
        args.remove("-c")
        out = args.index("-o")
        del args[out:out + 2]
        subprocess.run(args + ["-fsyntax-only"], cwd=row["directory"], check=True)
        print("ARM syntax OK", file.name, flush=True)


def run(code):
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        grid.generate(work)
        generate_neon(work)
        source = work / "r9b.cpp"
        source.write_text(code, encoding="utf-8")
        args = shlex.split(os.environ.get("CXX", "c++"))
        args += ["-std=c++20", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                 "-I", tmp, "-I", str(TOOLS)]
        if os.environ.get("MIKUPAN_SANITIZE"):
            args += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
        subprocess.run(args + [source, "-o", work / "test"], check=True)
        subprocess.run([work / "test"], check=True)


screen = read(GRAPH / "effect_scr.cpp")
sprite = read(SPRITE)
gpu = read(TOOLS.parent / "vita/gpu_gxm/mikupan_gpu_gxm.cpp")
utils = read(SRC / "mikupan/mikupan_utils.cpp")
compat = read(SRC / "mikupan/gameplay/mikupan_effect_compat.cpp")
types = read(SRC / "mikupan/rendering/mikupan_gpu.h")
common = (read(TOOLS / "test_vita_opt60_neon.cpp").split("namespace distortion")[0]
          + "\nusing namespace parts;\n#define __vita__ 1\n#define MIKUPAN_USE_GXM_BACKEND 1\n"
          + section(utils, "float MikuPan_ConvertScaleColor(", "float MikuPan_ConvertOverbrightColor(")
          + section(types, "typedef enum MikuPan_GPUBlendMode", "MikuPan_GPUBlendMode MikuPan_GPUBlendModeFromGSAlpha("))


class Effects(unittest.TestCase):
    def test_ig2_accounting(self):
        effect = read(GRAPH / "effect.cpp")
        code = r"""
#include <cassert>
unsigned clock_us=~0u-3, logs;
bool mikupan_hidden_game_tick;
unsigned MikuPan_VitaSectionNowUs(){return clock_us++;}
void MikuPan_DiagLogDeferred(const char*,unsigned visible,unsigned hidden,
                            unsigned hidden_us,unsigned warps,auto... durations){
    assert(visible==300 && hidden==60 && hidden_us==480 && warps==60);
    static_assert(sizeof...(durations)==8);
    assert(((durations==360) && ...));
    ++logs;
}
"""
        code += section(effect, "struct Ig2Timers", "#define IG2_TIME")
        code += r"""
int main(){
    for(int tick=0;tick<720;tick++){
        mikupan_hidden_game_tick=!(tick%6);
        ig2.begin();
        if(mikupan_hidden_game_tick) ++ig2.warps;
        for(int i=0;i<Ig2Timers::Tail;i++) ig2.mark(Ig2Timers::Stage(i));
        ig2.finish();
    }
    assert(logs==2 && !ig2.visible_ticks && !ig2.hidden_us && !ig2.warps);
}
"""
        run(code)

    def test_battle_grid(self):
        # The grid fixture supplies real serial, reuse, and tile blit decisions.
        # Model only the 16-byte aligned stream and outer renderer state.
        code = common + r"""
#define main grid_main
#include "test_vita_grid.cpp"
#undef main
#define EFFECT_SCR_GRID_NEON 1
#define MIKUPAN_PERF_SCOPE(x)
using GLenum = unsigned;
using GLsizeiptr = size_t;
enum { GL_LEQUAL, GL_ALWAYS, GL_GEQUAL, GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER,
       GL_TRIANGLES, GL_UNSIGNED_SHORT, GL_TEXTURE0, VS_SPRITE, SCE_GXM_COLOR_MASK_ALL };
enum { MIKUPAN_DEPTH_LEQUAL, MIKUPAN_DEPTH_ALWAYS, MIKUPAN_DEPTH_GEQUAL };
enum GxmFsId { FS_HEAT_PAIR, FS_HEAT_HAZE, FS_HEAT_DEFORM_COLOR, FS_HEAT_PARTICLE_COLOR, FS_HEAT_GHOST };
using GxmVsId = int;
bool g_heat_ready[] = {true,true,true,true}, g_target_is_r8;
struct { int uFlags2[4]; } g_uniforms;
struct {
    int depth_write, depth_test, blend_enabled, blend_mode_low, color_mask;
    unsigned depth_func;
    float fixed_alpha;
} g_state;
struct MikuPan_PipelineInfo { unsigned vao=1, ibo=2; struct {unsigned id=1;} buffers[1]; } pipe_info;
MikuPan_PipelineInfo *MikuPan_GetPipelineInfo(int){return &pipe_info;}
void MikuPan_SetCurrentShaderProgram(int shader){g_current_shader=shader;}
void MikuPan_SetUniform1iToCurrentShader(int n, const char* key){
    if (!strcmp(key,"uUseScreenPos")) g_uniforms.uFlags2[3]=n;
    else { assert(!strcmp(key,"uBlackWhiteMode")); g_uniforms.uFlags2[0]=n; }
}
void MikuPan_SetUniform2fToCurrentShader(float,float,const char* key){
    assert(!strncmp(key,"uFramebuffer",12));
}
void MikuPan_BindVAO(unsigned v){g_bound_vao=v;}
void MikuPan_ActiveTextureCached(int){}
void MikuPan_BindTexture2DCached(unsigned v){g_bound_tex[0]=v;}
void MikuPan_SetRenderStateSprite3D(){g_state.depth_test=1;g_state.color_mask=SCE_GXM_COLOR_MASK_ALL;}
void MikuPan_GPUSetDepthWrite(int w){g_state.depth_write=w;}
void MikuPan_GPUSetDepthFunc(unsigned f){g_state.depth_func=f;}
void MikuPan_RestoreParticleTriangleState(){}
void MikuPan_PerfDrawCall(){}
bool photo;
int rng_calls, draws, flushes;
bool MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed(){return photo;}
void MikuPan_FlushTexturedSpriteBatch(){++flushes;}
"""
        code += section(gpu, 'extern "C" bool MikuPan_VitaIsTrustedDeformGrid(', "#endif")
        code += section(gpu, "struct OpaqueHeatGrid {", "static SceGxmFragmentProgram *FallbackHeat")
        code += section(gpu, "void MikuPan_GPUSetBlendMode(", "void MikuPan_GPUSetCullBack(")
        code += section(sprite, "static GLenum MikuPan_GetDepthFuncForMode(", "static void MikuPan_ApplyParticleTriangleState(")
        code += section(sprite, "static void MikuPan_ApplyHeatHazeTriangleState(", "static void MikuPan_RestoreParticleTriangleState(")
        code += section(sprite, "static void MikuPan_SetHeatCopyUniforms(", "static void MikuPan_RenderScreenCopyTriangles3DInternal(")
        code += section(sprite, "bool MikuPan_TrySkipNeutralScreenBlur(", "\n}") + "}\n"
        code += r"""
constexpr int MIKUPAN_SCREEN_COPY_INDEXED_MAX_INDICES=4608;
float *ExpandScreenCopy(const float*,const uint16_t*,int){abort();}
void MikuPan_RenderScreenCopyTriangles3DSTQ(sceGsTex0*,float*,int,int,int,bool){abort();}
bool MikuPan_IsPs2MainFramebufferAddress(int addr){return addr==0 || addr==0x8c0;}
unsigned previous;
unsigned MikuPan_RequestGhostFrame(){return previous;}
alignas(16) unsigned char memory[50000];
size_t offset;
GxmFsId expected;
bool MikuPan_GPUPrepareIndexedStream(size_t vb,size_t ib){
    assert(vb==39600 && ib==9216); offset=0; return true;
}
void MikuPan_StreamUploadFull(int target,unsigned id,size_t size,const void *data){
    assert(id==(offset?2:1) && target==(offset?GL_ELEMENT_ARRAY_BUFFER:GL_ARRAY_BUFFER));
    offset=(offset+15)&~size_t(15);
    auto *dst=memory+offset;
    assert(offset+size<=sizeof(memory));
    memcpy(dst,data,size);
    g_buffer_data[id]=dst;
    g_opaque_grid.uploaded(dst,size,data);
    offset+=size;
}
void MikuPan_TimedDrawElements(int mode,int n,int format,void *index){
    bool white=g_opaque_grid.matches(g_bound_vao,mode==GL_TRIANGLES,n,format==GL_UNSIGNED_SHORT,index);
    assert(HeatProgram(VS_SPRITE,UV4_COLOUR4_POSITION4,white)==expected);
    assert(colours[scene]==colours[scratch]);
    ++draws;
    MarkTextureWritten(scene);
}
constexpr float PS2_RESOLUTION_Y_FLOAT=448,PS2_CENTER_X=320;
constexpr float EFFECT_SCR_SCREEN_COPY_W=1024,EFFECT_SCR_SCREEN_COPY_H=256;
int MikuPan_GetWindowWidth(){return 960;}
int MikuPan_GetWindowHeight(){return 544;}
void MikuPan_GetFullScreenHalfExtent(float *x,float *y){*x=395.29413f;*y=224;}
float GetYOffsetf(){return .375f;}
float vu0Rand(){return (++rng_calls%127)*.0078125f;}
DEFWORK dw[25][33];
"""
        code += section(sprite, "static unsigned int PrepareDeformSource(", "void MikuPan_RenderScreenCopyTriangles3DSTQ(")
        code += section(sprite, "void MikuPan_RenderScreenCopyTriangles3DSTQIndexed(", "const MikuPan_TextureInfo *MikuPan_GetScreenCopyTextureInfo(").replace("reason, bool ghost)", "reason, bool ghost = false)")
        code += section(sprite, "static constexpr void BuildDeformIndices(", "\n#endif") + "\n"
        code += section(screen, "static u_char EffectScrClampColor", "static float EffectScrFullScreenHalfWidth")
        code += section(screen, "struct EffectScrGridTransform", "\n#endif\n\nvoid MakeScrDeformPacket(")
        code += section(screen, "static inline int EffectScrDeformDrawRows(", "void SetDeform4(")
        code += r"""
int main(){
    reset();
    auto sheet = quad(.1f,.1f);
    assert(PrepareDeformSource(&tex,sheet.data(),4,indices,6,grid,true)==scratch);
    assert(g_uniforms.uFlags2[3]==6);
    tex.TBP0=0x8c0;
    assert(!PrepareDeformSource(&tex,sheet.data(),4,indices,6,grid,true));
    previous=history;
    assert(PrepareDeformSource(&tex,sheet.data(),4,indices,6,grid,true)==history);
    assert(g_uniforms.uFlags2[3]==7 && full+crops==1);
    tex.TBP0=0x1a40;
    reset();
    assert(MikuPan_TrySkipNeutralScreenBlur(&tex) && flushes==1);
    tex.src=history;
    assert(!MikuPan_TrySkipNeutralScreenBlur(&tex));
    tex.src=scene;
    for(int j=0;j<25;j++) for(int i=0;i<33;i++){
        auto &p=dw[j][i];
        float x=(i-16)*24.705883f,y=(j-12)*(448.f/24);
        p.lll=hypotf(x,y); p.rrr=atan2f(x,y);
        p.mm1=p.lll*.014f; p.mm2=1-p.lll/455.f;
        p.sss=sinf(p.rrr); p.ccc=cosf(p.rrr);
    }
    for(int j=0;j<24;j+=2){
        alignas(16) float pair[132], single[66];
        EffectScrWaveRow(dw[j],.24f,pair,dw[j+1]);
        for(int row=0;row<2;row++){
            EffectScrWaveRow(dw[j+row],.24f,single);
            assert(!memcmp(pair+66*row,single,sizeof(single)));
        }
    }
    auto warp=[](int alpha){
        rng_calls=0;
        const unsigned serial=g_texture_write_serial;
        EffectScrRadialGrid<false,true>(&tex,alpha,.24f,5.f,-75.29413f,24.705883f,.375f);
        assert(rng_calls==825);
        if(mikupan_hidden_game_tick || photo) assert(g_texture_write_serial==serial);
        else {
            assert(g_textures[scratch].write_serial==serial+1);
            assert(g_textures[scene].write_serial==serial+2);
        }
    };
    mikupan_hidden_game_tick=1;
    warp(128);
    mikupan_hidden_game_tick=0; photo=true;
    warp(128); photo=false;
    assert(!draws && !full && !crops);
    MikuPan_ScreenCopyPhaseBeginIg2();
    for(auto q:{quad(.12f,.22f),quad(.43f,.58f)}){assert(copy(q));tracked(q);}
    g_uniforms.uFlags2[0]=1;
    expected=FS_HEAT_PAIR;
    warp(128);
    assert(draws==1 && full==1 && crops==1 && g_screen_copy_reuse.partial);
    assert(offset==39600+9216);
    uint16_t ref[4608];
    int n=0;
    for(int y=0;y<24;++y) for(int x=0;x<32;++x)
        for(int d:{0,33,1,1,33,34}) ref[n++]=y*33+x+d;
    assert(!memcmp(memory+39600,ref,sizeof(ref)));
    const void *trusted=full_deform_grid.indices;
    assert(MikuPan_VitaIsTrustedDeformGrid(trusted,825,4608));
    assert(!MikuPan_VitaIsTrustedDeformGrid(trusted,425,2304));
    assert(!MikuPan_VitaIsTrustedDeformGrid(trusted,825,4607));
    assert(!MikuPan_VitaIsTrustedDeformGrid(ref,825,4608));
    assert(g_opaque_grid.trusted(trusted) && !g_opaque_grid.trusted(ref));
    assert(g_opaque_grid.inBounds(ref));
    ref[4607]=825;
    assert(!g_opaque_grid.inBounds(ref));
    assert(!g_screen_copy_phase.aura_bridge_valid);
    MikuPan_ScreenCopyPhaseEnd();
    reset();
    expected=FS_HEAT_DEFORM_COLOR;
    warp(127);
    assert(draws==2 && full==1 && !crops);
}
"""
        run(code)


    def test_grain_ticks_and_sprite_selection(self):
        code = common + r"""
#define SCE_GS_SET_TEX1(...) 0
#define SCE_GS_SET_ALPHA_1(...) 0x44
#define SCE_GS_SET_ZBUF_1(...) 0
#define SCE_GS_SET_TEST_1(...) 0
#define SCE_GIF_SET_TAG(...) 0
constexpr int SCE_GS_PSMT8=19, PMODE_FINDER=1;
constexpr float PI=3.1415927f;
struct sceGsTex0 { int TBP0,TBW,PSM,TW,TH,TCC,TFX,CBP,CPSM,CSM,CSA,CLD; };
struct SPRITE_DATA {
    sceGsTex0 g_GsTex0;
    int g_nTexSizeW,g_nTexSizeH,g_bMipmapLv,g_GsMiptbp1,g_GsMiptbp2;
    float pos_x,pos_y,pos_z,size_w,size_h,scale_w,scale_h;
    unsigned clamp_u,clamp_v;
    int rot_center;
    float angle;
    int r,g,b,alpha,mask;
};
struct DRAW_ENV {int tex1,alpha,zbuf,test,clamp,prim;};
enum { MIKUPAN_NOISE_ORIGINAL, MIKUPAN_NOISE_RENDER, MIKUPAN_NOISE_OFF };
struct {struct {int dither_mode,noise_mode;} renderer;} mikupan_configuration;
struct {int mode;} plyr_wrk;
struct {sceVu0FVECTOR i;} camera;
struct EFFECT_CONT {
    union {unsigned char uc8[16]; float fl32[4];} dat;
    int cnt,flow,in,keep,out;
};
int resets, draws, rng, uploads, waits, stop_effects, eff_dith_off;
bool mikupan_hidden_game_tick;
using u_long128=__uint128_t;
struct sceGsLoadImage {int addr;};
void sceGsSetDefLoadImage(sceGsLoadImage *l,int addr,int,int,int,int,int,int){l->addr=addr;}
void sceGsExecLoadImage(sceGsLoadImage *l,u_long128 *data){
    assert(l->addr==(uploads++%2?0x383c:0x37fc));
    if(l->addr==0x383c){
        auto *pal=reinterpret_cast<unsigned*>(data);
        for(unsigned i=0;i<512;i++) assert(pal[i]==(i<256?((i<<24)|0x404040u):0u));
    }else{
        auto *pixels=reinterpret_cast<unsigned char*>(data);
        for(int i=0;i<16384;i++) assert(pixels[i]==32);
    }
}
float vu0Rand(){++rng;return .5f;}
void FlushCache(int){}
void sceGsSyncPath(int,int){}
void WaitFrameTop(int){++waits;}
bool CamChangeCheck(){return false;}
void GetCamI2DPos(float *p,float *x,float *y){*x=p[0];*y=p[1];}
void Vu0CopyVector(float *a,float *b){memcpy(a,b,16);}
#define sceVu0CopyVector Vu0CopyVector
#define MikuPan_IsFiniteFloat std::isfinite
void ResetEffects(EFFECT_CONT*){++resets;}
void SetTexDirectS2(int,SPRITE_DATA*,DRAW_ENV*,int){abort();}
int MikuPan_GetShaderOverride(){return -1;}
struct {int uPadFlags[4];float uParams1[4];} g_uniforms;
struct {int depth_write,blend_enabled,blend_mode_low;float fixed_alpha;} g_state;
int writes, last_x, last_y;
float last_phase;
void MikuPan_SetUniform1iToCurrentShader(int n,const char *key){
    assert(!strcmp(key,"uDitherSoftMode")); ++writes;g_uniforms.uPadFlags[2]=n;
}
void MikuPan_SetUniform2fToCurrentShader(float x,float y,const char *key){
    assert(!strcmp(key,"uTextureSize") && x==128 && y==128);++writes;
}
"""
        code += section(compat, "#define MIKUPAN_SCREEN_DITHER_TBP0", "void MikuPan_ExpandScreenEffectQuadNoStretch(")
        code += section(gpu, "void MikuPan_GPUSetBlendMode(", "void MikuPan_GPUSetCullBack(")
        code += r"""
unsigned char grain_alpha[16384], grain_grey[16384];
bool grain_changed;
int predictions, invalidations;
float predicted_phase;
void GrainInvalidatePattern(){ ++invalidations; }
void GrainPredict(unsigned long, float phase, float){ ++predictions; predicted_phase=phase; }
bool EffectScrDrawGrain(SPRITE_DATA &sd,unsigned long blend,float cx,float cy,float phase,float alp){
    assert(!mikupan_hidden_game_tick);
    auto *tex=&sd.g_GsTex0;
    assert(MikuPan_IsScreenDitherTexture(tex));
    if(MikuPan_IsScreenDitherHidden(tex)) return true;
    last_x=int(cx*16);last_y=int(cy*16);last_phase=phase;
    ++draws;
    if(blend==0x44) return true;
    assert(blend==0x48 && alp==10);
    writes=0;
    MikuPan_GPUSetBlendMode(1,MIKUPAN_GPU_BLEND_ADDITIVE);
"""
        code += section(sprite, "    const int soft = MikuPan_IsScreenDitherSoft(tex);", "    if (depth_enabled)")
        code += """
    enum {FS_SPRITE,FS_SPRITE_FAST,FS_SPRITE_CUTOUT};
    int fs, *out_fs=&fs;
    constexpr bool g_sprite_cutout_ready=false;
    constexpr int g_shader_override=-1;
    #define MikuPan_VitaFinderDiagSkip(x) false
"""
        code += section(gpu, "            *out_fs = FS_SPRITE;\n            if (g_state.fixed_alpha", "            break;")
        code += """
    assert(fs==(soft?FS_SPRITE:FS_SPRITE_FAST));
    assert(MikuPan_GetScreenDitherNearestSampler(tex,1)==!soft);
"""
        code += section(sprite, "    if (soft)\n        MikuPan_SetUniform1iToCurrentShader", "    if (shader !=")
        code += """
    assert(!g_uniforms.uPadFlags[2] && writes==(soft?3:0));
    return true;
}
void SubDither4(float,float);
"""
        code += section(screen, "static void EffectScrUploadGrain(", "void MakeRDither3(")
        code += section(screen, "static void EffectScrDitherMotion(", "void SetDither4(")
        code += r"""
int main(){
    auto grain=[](){SubDither3(2,10,8,64,128);};
    grain();
    assert(draws==1 && !uploads);
    mikupan_hidden_game_tick=true;
    mikupan_configuration.renderer.noise_mode=MIKUPAN_NOISE_OFF;
    camera.i[0]=10; camera.i[1]=20;
    grain();
    assert(draws==1 && uploads==2 && waits==1 && rng==16640);
    assert(grain_changed && grain_alpha[0]==32 && grain_alpha[16383]==32 && grain_grey[16383]==64);
    EFFECT_CONT ec{};
    ec.dat.uc8[1]=4; ec.dat.uc8[2]=2; ec.dat.uc8[3]=64; ec.dat.uc8[4]=128;
    ec.dat.fl32[2]=10; ec.dat.fl32[3]=8;
    ec.in=ec.keep=ec.out=1;
    for(int i=0;i<6;i++) SetDither3(&ec);
    assert(ec.cnt==0 && ec.flow==3 && resets==1 && draws==1);
    ec.dat.uc8[1]=1;
    SetDither3(&ec);
    SubDither4(10,8);
    assert(resets==2 && draws==1);
    mikupan_hidden_game_tick=false;
    grain();
    assert(draws==1 && uploads==2 && rng==16640);
    mikupan_configuration.renderer.noise_mode=MIKUPAN_NOISE_RENDER;
    float last=9*8; // one visible tick, seven hidden, one Off
    for(int mode:{0,1,0}){
        mikupan_configuration.renderer.dither_mode=mode;
        grain();
        assert(last_x==32 && last_y==32);
        assert(last_phase==last+8);last=last_phase;
    }
    assert(draws==4 && uploads==2 && rng==16640 && waits==1);
    assert(invalidations==1 && predictions>draws && predicted_phase==last_phase+8);
}
"""
        run(code)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--arm":
        arm(Path(sys.argv[2]))
    else:
        unittest.main()
