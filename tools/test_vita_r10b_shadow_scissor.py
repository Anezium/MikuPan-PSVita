#!/usr/bin/env python3
"""Exercise the actual EU Vita shadow projector, receiver, GXM clip and QA code."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile

from test_vita_opt60_mirror_shadow import GRAPH, RENDER, function, section


ROOT = Path(__file__).resolve().parents[1]
DEPS = Path(os.environ.get("FFV_DEPS_DIR", ROOT.parent / "deps"))
CGLM = Path(os.environ.get("CGLM_INCLUDE", DEPS / "cglm/include"))


def read(path):
    return path.read_text(encoding="utf-8")


STUBS = r"""
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <random>
#include <cglm/cglm.h>
#define __vita__ 1
#define MIKUPAN_USE_GXM_BACKEND 1
#define MIKUPAN_VITA_QA 1
#define info_log(...)

enum { MIKUPAN_GPU_TARGET_SCENE=1, SCE_GXM_REGION_CLIP_OUTSIDE, SCE_GXM_REGION_CLIP_ALL,
       SHADOW_RECEIVER_SHADER, GL_TEXTURE1, GL_TEXTURE0 };
int g_target=1, g_scene_color_id=1, g_ctx=1, g_in_scene=1;
void FlushFinder() {}
void MikuPan_VitaGridAbort(bool) {}
int g_scene_w=960, g_scene_h=544, g_logical_scene_w=960, g_logical_scene_h=544;
int g_target_w=960, g_target_h=544, g_viewport[4]={0,0,960,544};
int g_scissor[4]={4,6,32,64}, g_scissor_enabled, physical[4], region_calls;
float ox, sx_ndc, oy, sy_ndc;
void sceGxmSetViewport(int, float x, float sx, float y, float sy, float, float) {
    ox=x; sx_ndc=sx; oy=y; sy_ndc=sy;
}
void sceGxmSetRegionClip(int, int mode, int x, int y, int r, int b) {
    assert(mode==SCE_GXM_REGION_CLIP_OUTSIDE && x<=r && y<=b);
    physical[0]=x; physical[1]=y; physical[2]=r; physical[3]=b;
    ++region_calls;
}

struct { struct { int width, height; } texture; } render_back_msaa{{960,544}};
struct { int receiver_passes; } g_shadow_debug;
mat4 g_shadow_world_clip_view, WorldView, projection;
mat4 uploaded;
float g_shadow_strength;
void MikuPan_SetUniform1iToAllShaders(int,const char*) {}
void MikuPan_SetUniform1fToAllShaders(float,const char*) {}
void MikuPan_SetUniformMatrix4fvToAllShaders(float *m,const char *name) {
    assert(!strcmp(name,"uShadowMatrix")); memcpy(uploaded,m,sizeof(uploaded));
}
int g_shadow_inspect, g_shadow_receiver_debug_view, g_shadow_pass_active, mirror;
int g_shadow_enabled=1, g_shadow_matrix_valid=1, g_shadow_tex=9, g_shadow_receiver_pass_active;
float g_shadow_inspect_pitch, g_shadow_inspect_yaw;
int MikuPan_IsMirrorReflectionPass() { return mirror; }
void MikuPan_FlushTexturedSpriteBatch() { assert(!g_shadow_receiver_pass_active); }
void MikuPan_SetRenderStateShadowReceiver() {}
void MikuPan_SetShaderOverride(int) {}
void MikuPan_SetCurrentShaderProgram(int) {}
void MikuPan_SetUniform1iToCurrentShader(int,const char*) {}
void MikuPan_ActiveTextureCached(int) {}
void MikuPan_BindTexture2DCached(int handle) { assert(handle==9); }
void MikuPan_InvalidateModelTransformCache() {}
void MikuPan_ResetRenderStateCache() {}

unsigned now_us;
bool info_ok=true;
struct SceKernelThreadInfo {
    unsigned size, threadPreemptCount, intrPreemptCount;
    unsigned long long runClocks;
    int currentCpuAffinityMask, currentCpuId;
} sample;
unsigned sceKernelGetProcessTimeLow() { return now_us; }
int sceKernelGetThreadId() { return 1; }
int sceKernelGetThreadInfo(int, SceKernelThreadInfo *p) {
    assert(p->size==sizeof(*p)); *p=sample; return info_ok?0:-1;
}
char qa[768];
extern "C" void MikuPan_DiagLogDeferred(const char *fmt, ...) {
    va_list ap; va_start(ap,fmt); vsnprintf(qa,sizeof(qa),fmt,ap); va_end(ap);
}
"""

TRAVERSAL = r"""
int walks;
struct ShadowHandle { int search_num=3, search_model[3]={1,2,3}, source_model=2; } handle;
void AssignShadow(int model,int) {
    assert(model!=handle.source_model && g_shadow_receiver_pass_active && g_scissor_enabled);
    ++walks;
}
void traverse(ShadowHandle *shandle) {
    int i;
"""

CASES = r"""
void test_profiler() {
    char out[640];
    for (int i=0;i<4;i++) {
        now_us=10000*i;
        MikuPan_VitaSectionBegin(MIKUPAN_VITA_SECT_GAME);
        now_us+=125;
        MikuPan_VitaSectionEnd(MIKUPAN_VITA_SECT_FRAME_INIT);
        unsigned start=MikuPan_VitaSectionEnter(MIKUPAN_VITA_SECT_SHADOW_PRE);
        now_us+=250;
        MikuPan_VitaSectionLeave(MIKUPAN_VITA_SECT_SHADOW_PRE,start);
        now_us+=625;
        if(i==1) sample.runClocks=500;
        if(i==2) sample.runClocks=0; // reset must never underflow
        info_ok=i!=3;
        MikuPan_VitaSectionEnd(MIKUPAN_VITA_SECT_GAME);
    }
    MikuPan_VitaRecordShadowClip(0.5f,0,0);
    MikuPan_VitaRecordShadowClip(1,1,0);
    MikuPan_VitaRecordShadowClip(0,0,1);
    MikuPan_VitaSectionStatsConsume(out,sizeof(out),0);
    assert(strstr(out,"vita_sections frames=4 game=1.00") && strstr(out," rest=1.00 "));
    assert(strstr(out," game_run=0.12 ") || strstr(out," game_run=0.13 "));
    assert(strstr(out," ef_zs=0.00") && !strstr(out,"shd_scis"));
    assert(strstr(qa,"frame_init=0.125 shadow_pre=0.250 shd_scis=50.00%"));
    assert(strstr(qa,"clipped=1 fail_open=1 offscreen=1 run_unchanged=1 run_invalid=2"));
    MikuPan_VitaSectionStatsConsume(out,sizeof(out),0);
    assert(strstr(qa,"clipped=0 fail_open=0 offscreen=0 run_unchanged=0 run_invalid=0"));
}

void pass(bool active, bool change) {
    int saved[4], enabled=g_scissor_enabled, before=region_calls;
    memcpy(saved,g_scissor,sizeof(saved));
    MikuPan_BeginShadowReceiverPass();
    assert(bool(g_shadow_receiver_pass_active)==active);
    assert(region_calls==before+int(change));
    MikuPan_EndShadowReceiverPass();
    MikuPan_EndShadowReceiverPass();
    assert(!g_shadow_receiver_pass_active && enabled==g_scissor_enabled);
    assert(!memcmp(saved,g_scissor,sizeof(saved)));
    assert(region_calls==before+(change?2+!enabled:0));
}

void test_guards() {
    auto &s=g_shadow_world_clip_view;
    glm_mat4_identity(WorldView); glm_mat4_identity(projection);
    glm_mat4_identity(s); s[0][0]=s[1][1]=s[2][2]=4; s[3][1]=-2;
    pass(true,true);
    traverse(&handle);
    assert(walks==2 && !g_scissor_enabled && !g_shadow_receiver_pass_active);
    g_scissor[2]=0; pass(true,false); g_scissor[2]=32;
    MikuPan_BeginShadowReceiverPass();
    // NDC y [.25,.75] maps to [68,204], then four pixels on each side.
    assert(oy+sy_ndc*.75f==68 && oy+sy_ndc*.25f==204);
    assert(physical[0]==356 && physical[2]==603 && physical[1]==64 && physical[3]==207);
    MikuPan_EndShadowReceiverPass();
    // GXM scales the logical box to physical target pixels before subtracting one.
    g_logical_scene_w=g_viewport[2]=render_back_msaa.texture.width=640;
    g_logical_scene_h=g_viewport[3]=render_back_msaa.texture.height=448;
    MikuPan_BeginShadowReceiverPass();
    assert(physical[0]==354 && physical[2]==605);
    assert(physical[1]==int(52*(544.f/448)) && physical[3]==int(172*(544.f/448))-1);
    MikuPan_EndShadowReceiverPass();
    g_logical_scene_w=g_viewport[2]=render_back_msaa.texture.width=960;
    g_logical_scene_h=g_viewport[3]=render_back_msaa.texture.height=544;
    MikuPan_GPUSetScissor(450,90,350,230);
    pass(true,true);
    MikuPan_BeginShadowReceiverPass();
    assert(physical[0]==450 && physical[1]==90 && physical[2]==603 && physical[3]==207);
    MikuPan_EndShadowReceiverPass();
    assert(physical[0]==450 && physical[1]==90 && physical[2]==799 && physical[3]==319);
    MikuPan_GPUSetScissor(470,110,15,20); pass(true,false);
    MikuPan_GPUSetScissor(0,0,50,50); pass(false,false);
    traverse(&handle);
    assert(walks==2 && g_scissor_enabled && !g_shadow_receiver_pass_active);
    MikuPan_GPUDisableScissor();
    s[3][0]=7; pass(false,false); s[3][0]=0;
    for (int *p : {&mirror,&g_shadow_pass_active,&g_shadow_inspect,&g_shadow_receiver_debug_view,
                   &g_viewport[0],&g_viewport[1]}) {
        *p=1; pass(true,false); *p=0;
    }
    for (int *p : {&g_target,&g_scene_color_id,&g_target_w,&g_target_h,&g_viewport[2],&g_viewport[3]}) {
        int value=*p; *p=0; pass(true,false); *p=value;
    }
    for(int *p:{&g_shadow_matrix_valid,&g_shadow_enabled}) {
        *p=0; pass(false,false); *p=1;
    }
    for(auto m : {s,projection,WorldView}) for(int i=0;i<4;i++) for(int j=0;j<4;j++) {
        float old=m[i][j];
        for(float v : {NAN,INFINITY,-INFINITY}) { m[i][j]=v; pass(true,false); }
        m[i][j]=old;
    }
    for(float v:{0.f,1e-18f,1e-6f}) { s[0][0]=v; pass(true,false); }
    s[0][0]=4; s[0][3]=.1f; pass(true,false); s[0][3]=0;
    projection[2][3]=5; pass(true,true); // w=0 is behind the near plane
    projection[2][3]=0; projection[3][3]=1e-4f; pass(true,false);
    projection[3][3]=1; projection[3][2]=-0.9f; pass(true,true); // crosses z=-w
    glm_mat4_identity(projection);
    int r[4];
    assert(ShadowReceiverBounds(s,projection,0,544,nullptr,r)==ReceiverClip::Open);
    assert(ShadowReceiverBounds(s,projection,960,-1,nullptr,r)==ReceiverClip::Open);
}

// Independent double-precision solve of shadow * world = corner.
// Eliminate the three linear columns with partial pivoting.
void unproject(mat4 s, double x, double y, double z, vec4 p) {
    double a[3][4], b[3]={x,y,z};
    for(int i=0;i<3;i++) {
        for(int j=0;j<3;j++) a[i][j]=s[j][i];
        a[i][3]=b[i]-s[3][i];
    }
    for(int j=0;j<3;j++) {
        for(int i=j+1;i<3;i++) if(fabs(a[i][j])>fabs(a[j][j])) std::swap(a[i],a[j]);
        const double pivot=a[j][j]; assert(pivot!=0);
        for(double &v:a[j]) v/=pivot;
        for(int i=0;i<3;i++) if(i!=j) {
            double q=a[i][j];
            for(int k=0;k<4;k++) a[i][k]-=q*a[j][k];
        }
    }
    for(int j=0;j<3;j++) p[j]=float(a[j][3]);
    p[3]=1;
}

void fuzz() {
    std::mt19937 rng(0x10b);
    auto randf=[&](float a,float b){ return std::uniform_real_distribution<float>(a,b)(rng); };
    constexpr int n=60000;
    unsigned visible=0, bounded=0, visible_passes=0, empty=0, open=0;
    double sum=0, visible_sum=0;
    for(int k=0;k<n;k++) {
        const int scene=k%6;
        vec3 center={randf(-40000,40000),randf(-5000,5000),randf(-40000,40000)};
        vec3 light={randf(-1,1),randf(.25,1),randf(-1,1)};
        if(scene==2 || scene==3) light[0]=light[2]=0;
        vec3 size={randf(80,400),randf(350,1100),randf(80,400)};
        vec4 box[8];
        for(int i=0;i<8;i++) {
            for(int j=0;j<3;j++) box[i][j]=center[j]+(i&(1<<j)?size[j]:-size[j]);
            box[i][3]=1;
        }
        auto &s=g_shadow_world_clip_view;
        memcpy(s,MikuPan_ComputeShadowClipView(center,light,box[0]),sizeof(s));
        mat4 saved; glm_mat4_copy(s,saved);
        // Reusing the map after an unrelated call overwrites the builder's static matrix.
        if(k%2) MikuPan_ComputeShadowClipView(center,size,box[0]);
        MikuPan_ShadowReapplyCachedState();
        assert(!memcmp(saved,uploaded,sizeof(saved)));
        float angle=randf(-3.14f,3.14f), elevation=scene==3?randf(1.3,1.56):randf(-.3,.85);
        float d=scene==4?randf(20,800):randf(1600,12500);
        vec3 eye={center[0]+d*cosf(angle)*cosf(elevation),center[1]+d*sinf(elevation),
                  center[2]+d*sinf(angle)*cosf(elevation)};
        vec3 up={0,1,0}, target={center[0]+randf(-.3,.3)*d,center[1]+randf(-.2,.2)*d,center[2]};
        if(scene==5) target[0]+=randf(-3,3)*d;
        glm_lookat(eye,target,up,WorldView);
        glm_perspective(randf(.55,1.45),960.f/544,10,65000,projection);
        MikuPan_BeginShadowReceiverPass();
        assert(!memcmp(saved,s,sizeof(s)));
        bool active=g_shadow_receiver_pass_active;
        if(!active) ++empty;
        if(active && !g_scissor_enabled) ++open;
        const double area=!active?0:g_scissor_enabled?g_scissor[2]*g_scissor[3]/(960.*544):1;
        sum+=area;
        unsigned prev=visible;
        const float slope=randf(-1,1);
        for(int j=0;j<72;j++) {
            vec4 p;
            if(j<40) {
                double xyz[3];
                for(int l=0;l<3;l++) xyz[l]=j<8?(j&(1<<l)?1:-1):randf(-1,1);
                if(j>=8 && j<24) xyz[2]=randf(-1,-.8);
                unproject(s,xyz[0],xyz[1],xyz[2],p);
            } else {
                float dx=randf(-500,500), dz=randf(-500,500);
                float rise=scene==1?floorf(dx/100)*60:scene==2?0:slope*dx;
                p[0]=center[0]+dx; p[1]=center[1]-size[1]+rise; p[2]=center[2]+dz; p[3]=1;
            }
            vec4 uvz, eye_p, clip;
            glm_mat4_mulv(uploaded,p,uvz);
            bool inside=true;
            for(int l=0;l<3;l++) {
                float t=uvz[l]*(l==1?-.5f:.5f)+.5f;
                inside &= t>=0 && t<=1;
            }
            // Also cover exact mathematical corners rounded a few ulps outside by the shader.
            if(!inside && j>=8) continue;
            glm_mat4_mulv(WorldView,p,eye_p);
            glm_mat4_mulv(projection,eye_p,clip);
            if(clip[3]<=0 || fabsf(clip[2])>clip[3]) continue;
            double x=ox+sx_ndc*double(clip[0])/clip[3], y=oy+sy_ndc*double(clip[1])/clip[3];
            if(!(x>0 && x<960 && y>0 && y<544)) continue;
            ++visible;
            assert(active && x>physical[0] && x<physical[2]+1 && y>physical[1] && y<physical[3]+1);
            if(g_scissor_enabled) ++bounded;
        }
        if(prev!=visible) { ++visible_passes; visible_sum+=area; }
        MikuPan_EndShadowReceiverPass();
        assert(!g_scissor_enabled && g_receiver_saved_enabled==-1);
    }
    assert(bounded>100000 && empty && open && visible_passes>30000);
    printf("%d cases, %u on-screen samples (%u scissored), 0 clipped, %u empty, %u unrestricted, "
           "mean area reduction %.2f%% (%.2f%% for %u visible cases)\n",
           n,visible,bounded,empty,open,100*(1-sum/n),100*(1-visible_sum/visible_passes),visible_passes);
}
int main() { test_profiler(); test_guards(); fuzz(); }
"""


def run_cases(cases=CASES):
    gpu = read(ROOT / "vita/gpu_gxm/mikupan_gpu_gxm.cpp")
    shadow = read(RENDER / "mikupan_shadow.cpp")
    profiler = read(RENDER / "mikupan_profiler.cpp")
    header = read(RENDER / "mikupan_profiler.h")
    graph = read(GRAPH / "shadow.cpp")
    code = (STUBS
            + function(gpu, "static void ApplyViewportAndClip")
            + function(gpu, "void MikuPan_GPUSetScissor")
            + function(gpu, "void MikuPan_GPUDisableScissor")
            + function(gpu, 'extern "C" int MikuPan_VitaGpuGetSceneClip')
            + section(header, "#define MIKUPAN_VITA_SECT_GAME ", "\n#ifdef __vita__\nvoid MikuPan_VitaSectionBegin")
            + section(profiler, "static unsigned int g_vita_sect_us", "MIKUPAN_NAMESPACE_END")
            + function(shadow, "float *MikuPan_ComputeShadowClipView")
            + function(shadow, "void MikuPan_ShadowReapplyCachedState")
            + function(shadow, "int MikuPan_IsShadowReceiverPassActive")
            + section(shadow, '#if defined(__vita__) && defined(MIKUPAN_USE_GXM_BACKEND)\nextern "C"',
                      "unsigned int MikuPan_GetShadowTexture(")
            + TRAVERSAL
            + section(graph, "    MikuPan_BeginShadowReceiverPass();", "void CalcShadowHeight(")
            + cases)
    with tempfile.TemporaryDirectory(prefix="r10b-") as tmp:
        source = Path(tmp) / "receiver.cpp"
        exe = Path(tmp) / "receiver"
        source.write_text(code, encoding="utf-8")
        cmd = shlex.split(os.environ.get("CXX", "g++"))
        cmd += ["-std=c++17", "-O2", "-fno-fast-math", "-UNDEBUG", "-I", str(CGLM),
                "-fsanitize=" + os.environ.get("MIKUPAN_SANITIZE", "address,undefined"),
                "-fno-sanitize-recover=all",
                "-fno-omit-frame-pointer", "-no-pie", str(source), "-o", str(exe)]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    run_cases()
