#!/usr/bin/env python3
"""Compare the EU IG2 implementation against scalar ordering, geometry and tick behavior."""

import json
import os
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

import test_vita_r8c_chara_fx as r8
import test_vita_r9b_fx as r9
from test_vita_opt60_fx import section

graph = r9.GRAPH
effect = r9.read(graph / "effect.cpp")
obj = r9.read(graph / "effect_obj.cpp")
oth = r9.read(graph / "effect_oth.cpp")


def arm(database):
    """Use a pre-change EU compile database and its objects as the size baseline."""
    entries = json.loads(r9.read(Path(database)))
    with tempfile.TemporaryDirectory() as tmp:
        def verify(unit):
            path = graph / (unit + ".cpp")
            row, = [e for e in entries if os.path.abspath(Path(e["directory"]) / e["file"]) == str(path)]
            args = row.get("arguments") or shlex.split(row["command"])
            assert args[0].endswith("arm-vita-eabi-g++")
            assert {"-DBUILD_EU_VERSION=1", "-DMIKUPAN_SINGLE_REGION_EU=1", "-DNDEBUG",
                    "-mfpu=neon", "-mcpu=cortex-a9"} <= set(args)
            directory = Path(row["directory"])
            idx = args.index("-o")
            before = directory / args[idx + 1]
            del args[idx:idx + 2]
            args.remove("-c")
            for flags in (["-fsyntax-only"], ["-c", "-o", Path(tmp) / (unit + ".o")]):
                completed = subprocess.run(args + flags, cwd=directory, stderr=subprocess.PIPE)
                if completed.returncode:
                    print(completed.stderr.decode("utf-8", errors="replace")[-4000:])
                    completed.check_returncode()
            after = Path(tmp) / (unit + ".o")
            size = Path(args[0]).with_name("arm-vita-eabi-size")
            rows = subprocess.check_output([size, before, after], text=True).splitlines()
            old, new = (int(line.split()[2]) for line in rows[1:])
            print(unit, "syntax OK, BSS", old, "->", new, flush=True)
            return new - old

        with ThreadPoolExecutor(max_workers=4) as pool:
            delta = sum(pool.map(verify, ("effect", "effect_obj", "effect_oth", "effect_scr")))
    print("BSS delta", delta, "bytes")
    assert delta <= 2048


class Ig2(unittest.TestCase):
    def test_order(self):
        # Build the same implementation twice, using the original matrix path
        # and a separate copy of the old strict pairwise exchanges as oracle.
        order = section(effect, "static int EffectOrder(", "#if defined(__vita__) && defined(MIKUPAN_VITA_QA)")
        reference = order[:order.index("    // Strict exchanges")].replace("EffectOrder(", "Reference(")
        reference += r"""
    for (int j=0;j<count-1;j++)
        for(int i=j+1;i<count;i++)
            if(ecm[order[i]].z < ecm[order[j]].z) std::swap(order[i],order[j]);
    return count;
}
"""
        r9.run(r"""
#include <cassert>
#include <random>
#include <cstring>
#include <cmath>
using sceVu0FVECTOR=float[4];
using sceVu0IVECTOR=int[4];
using sceVu0FMATRIX=float[4][4];
struct EFFECT_CONT {struct {unsigned char uc8[2];} dat; float *pnt[1]; unsigned z;};
sceVu0FMATRIX SgWSMtx;
void Vu0CopyVector(float *a,float *b){memcpy(a,b,16);}
void sceVu0UnitMatrix(sceVu0FMATRIX m){
    for(int i=0;i<4;i++) for(int j=0;j<4;j++) m[i][j]=(i==j);
}
void sceVu0TransMatrix(sceVu0FMATRIX d,sceVu0FMATRIX m,float *p){
    for(int i=0;i<3;i++) d[3][i]=m[3][i]+p[i];
}
float dot(sceVu0FMATRIX m,float *v,int j){
    return m[0][j]*v[0]+m[1][j]*v[1]+m[2][j]*v[2]+m[3][j]*v[3];
}
void sceVu0MulMatrix(sceVu0FMATRIX d,sceVu0FMATRIX a,sceVu0FMATRIX b){
    for(int i=0;i<4;i++) for(int j=0;j<4;j++) d[i][j]=dot(a,b[i],j);
}
void sceVu0RotTransPers(int *o,sceVu0FMATRIX m,float *v,int){
    float z=dot(m,v,2)*(1.f/dot(m,v,3))*16.f;
    o[2]=std::isnan(z)?0:z>=2147483648.f?2147483647:z<=-2147483648.f?(-2147483647-1):int(z);
}
""" + reference + "#define __vita__ 1\n" + order + r"""
int main(){
    std::mt19937 gen(231);
    for(int trial=0;trial<4000;trial++){
        EFFECT_CONT a[48]{},b[48]{};
        int order[48]{},ref[48]{};
        sceVu0FVECTOR pos[48];
        for(auto &row:SgWSMtx) for(float &v:row) v=float(int(gen()%8192)-4096)*.003f;
        if(trial%11==0) for(auto &row:SgWSMtx) row[3]=0;
        for(int i=0;i<48;i++){
            for(float &v:pos[i]) v=float(int(gen()%12000)-6000);
            a[i].dat.uc8[0]=i<trial%49;
            a[i].dat.uc8[1]=gen()%3?128:0;
            a[i].pnt[0]=pos[gen()%(i+1)];
            a[i].z=gen();
            b[i]=a[i];
        }
        int n=EffectOrder(a,order);
        assert(n==Reference(b,ref) && !memcmp(order,ref,sizeof(ref)));
        for(int i=0;i<48;i++) assert(a[i].z==b[i].z);
    }
}
""")

    def test_parts_grid(self):
        # Feed the actual packet builder varying scales, clip matrices and
        # displacements. Compare against scalar expansion in first-use order.
        lanes = r9.read(r9.TOOLS / "test_vita_opt60_neon.cpp").split("namespace distortion")[0]
        lanes = lanes.replace('#include "parts_mat4_neon.inc"',
                              section(obj, "static inline uint32_t PartsBits", "typedef struct PartsMat4Neon")
                              + '#include "parts_mat4_neon.inc"')
        code = r8.LANES + "#define PARTS_GRID_NEON 1\n" + lanes + r"""
using namespace parts;
using std::isfinite;
#define __vita__ 1
constexpr unsigned MIKUPAN_SKIP_ACTOR_GRID=1u<<19;
unsigned MikuPan_VitaFinderSkipMask;
using sceVu0IVECTOR=int[4];
using Q_WORDDATA=int;
using sceGsTex0=unsigned long;
struct EFFECT_CONT { void *pnt[5]; struct { u_char uc8[1]; } dat; } efcnt[1], deform;
struct Enemy { float d_pd,d_pd2,nee_col,nee_rate; void *nee; } ene_wrk[1];
enum { EF_ENEFIRE=1, EF_NEGA=0 };
#define EFFECT_OTH_NEON 1
constexpr int MIKUPAN_DEPTH_LEQUAL=1, MIKUPAN_SCREEN_COPY_REASON_PARTS_DEFORM=2;
bool mikupan_hidden_game_tick;
int draws, matrices, vertices, indices;
float captured[289][12];
uint16_t elements[1536];
sceVu0FMATRIX SgWSMtx,SgCMtx,g_vu0_stq_matrix,world;
sceVu0FVECTOR g_vu0_stq_params[3];
float32x4_t vminq_f32(float32x4_t a,float32x4_t b){
    for(int i=0;i<4;i++) a.v[i]=std::min(a.v[i],b.v[i]);return a;
}
float32x4_t vmaxq_f32(float32x4_t a,float32x4_t b){
    for(int i=0;i<4;i++) a.v[i]=std::max(a.v[i],b.v[i]);return a;
}
auto MikuPan_GetWorldClipView(){return &world;}
void _SetMulMatrixBB(sceVu0FMATRIX,sceVu0FMATRIX,sceVu0FMATRIX){++matrices;}
void Vu0CopyVector(float *a,const float *b){memcpy(a,b,16);}
void sceVu0MulMatrix(sceVu0FMATRIX d,sceVu0FMATRIX m,sceVu0FMATRIX){
    memcpy(d,m,sizeof(world)); // identity local transform
}
void MikuPan_RenderScreenCopyTriangles3DSTQIndexed(sceGsTex0*,float *v,int n,
    const uint16_t *idx,int ni,int depth,int reason,bool ghost){
    assert(ghost == (deform.pnt[1] != nullptr));
    assert(n<=289 && ni<=1536 && depth==1 && reason==2);
    ++draws;vertices=n;indices=ni;
    memcpy(captured,v,n*48);memcpy(elements,idx,ni*2);
}
"""
        code += r8.fire_fixture() + section(oth, "void SampleEnemyFire(", "void* ContHeatHaze(")
        code += section(obj, "static inline void PartsDeformGridSTQ", "static inline void dummy1")
        code += section(obj, "static inline int PartsDeformIsFinite", "#if PARTS_GRID_NEON")
        code += section(obj, "static int PartsDeformClipHasUsableW", "typedef struct {\n    u_int type;")
        code += section(obj, "struct PartsGridIndices", "u_char SubPartsDeform1(").replace(
            "struct PartsGridIndices", "#ifdef __vita__\nstruct PartsGridIndices", 1)
        code += r"""
float project(const float *v,int i){
    return world[0][i]*v[0]+world[1][i]*v[1]+world[2][i]*v[2]+world[3][i]*v[3];
}
int main(){
    std::mt19937 gen(4567);
    auto noise=[&](){return float(int(gen()%8193)-4096)/4096.f;};
    int empty=0,partial=0,full=0,fast=0,slow=0,lit=0;
    HEAT_HAZE haze{};
    float radius=512;
    EFFECT_CONT fire{{&radius,&ene_wrk[0].nee_col,&radius,&haze,nullptr},{{EF_ENEFIRE}}};
    ene_wrk[0].nee=&fire;
    ene_wrk[0].nee_rate=1;
    for(auto &p:haze.particles){
        p.position[0]=p.position[1]=2048;
        p.position[3]=1;
        p.color[0]=p.color[1]=128;p.color[2]=200;p.color[3]=16;
    }
    for(int trial=0;trial<500;trial++){
        if(trial%3!=1){
            for(auto &col:world) for(float &v:col) v=noise()*.05f;
            world[3][3]=trial%7==0?-3.f:1.f;
            world[3][0]=trial%5==1?4.f:noise()*.75f;
        }
        float dx=trial%8<4?.73f:1.75f,dy=trial%8<4?1.19f:1.4f;
        float rate=trial%6<3?1.f:.64f;
        g_vu0_stq_params[0][2]=rate;
        g_vu0_stq_params[2][2]=1;g_vu0_stq_params[2][3]=.0625f;
        g_vu0_stq_matrix[3][3]=trial%13?1.f:-1.f;
        g_vu0_stq_matrix[0][3]=trial%11?0.f:.25f;
        g_vu0_stq_matrix[1][3]=trial%17?0.f:-.25f;
        // Bracket the strict Q cutoff, exercise a zero W, negative scales
        // and changes to the GS row while the clip transform is cached.
        if(trial%19==0) g_vu0_stq_matrix[3][3]=6250000.f;
        if(trial%31==0) g_vu0_stq_matrix[3][3]=0.f;
        if(trial%37==0) g_vu0_stq_params[2][2]=-1.f;
        sceVu0FVECTOR v[289];
        PartsGridBase(v,dx,dy);
        unsigned char alpha[289];
        bool ok[289]; float expected[289][12];
        float y=-8.f*dy;
        for(int j=0;j<17;j++,y+=dy){
            float x=-8.f*dx;
            for(int i=0;i<17;i++,x+=dx){
                int k=j*17+i;
                assert(v[k][0]==x && v[k][1]==y && v[k][2]==0 && v[k][3]==1);
                alpha[k]=gen()%129;
                float src[4]={x*rate,y*rate,0,1};
                if(trial%4) for(int axis=0;axis<3;axis++) v[k][axis]+=noise()*.9f;
                float w=project(v[k],3),sw=project(src,3);
                float q=g_vu0_stq_matrix[0][3]*src[0]+g_vu0_stq_matrix[1][3]*src[1]+g_vu0_stq_matrix[3][3];
                ok[k]=w>.00001f && q!=0 && g_vu0_stq_params[2][2]*(1.f/q)*.0625f>1.e-8f;
                auto &e=expected[k];
                e[0]=sw>.00001f?project(src,0)*(1.f/sw)*.5f+.5f:0;
                e[1]=sw>.00001f?.5f-project(src,1)*(1.f/sw)*.5f:0;
                e[2]=e[3]=0;e[4]=e[5]=e[6]=e[11]=1;
                e[7]=(alpha[k]*.73f)/128.f;
                for(int axis=0;axis<3;axis++){
                    float c=project(v[k],axis);
                    ok[k]&=fabsf(c)<=w;
                    e[8+axis]=c*(1.f/w);
                }
            }
        }
        auto submit=[&](float a){
            int before=matrices;
            draws=indices=vertices=0;
            MakePartsDeformPacket(16,16,v,SgCMtx,s_parts_source.stq,s_parts_source.uv,alpha,a,0,&deform);
            assert(matrices==before+1);
        };
        mikupan_hidden_game_tick=true;submit(.73f);assert(!draws);
        mikupan_hidden_game_tick=false;submit(0);assert(!draws);
        submit(.73f);
        if(draws){
            if(s_parts_source.all_q_valid) ++fast; else ++slow;
        }
        int slots[289],nv=0,ni=0;
        std::fill_n(slots,289,-1);
        auto triangle=[&](int a,int b,int c){
            if(!ok[a]||!ok[b]||!ok[c])return;
            for(int k:{a,b,c}){
                if(slots[k]<0)slots[k]=nv++;
                assert(ni<indices && elements[ni++]==slots[k]);
                assert(!memcmp(expected[k],captured[slots[k]],48));
            }
        };
        for(int j=0;j<16;j++)for(int i=0;i<16;i++){
            int t=j*17+i;triangle(t,t+17,t+1);triangle(t+17,t+1,t+18);
        }
        assert(ni==indices && nv==vertices && draws==(ni>0));
        if(!ni)++empty;else if(ni==1536)++full;else ++partial;
        // A trail can reuse the projection but must warp a private UV array.
        float original[289][2];
        memcpy(original,s_parts_source.uv,sizeof(original));
        deform.pnt[1]=&ene_wrk[0].d_pd2;
        MikuPan_VitaFinderSkipMask = trial&1 ? MIKUPAN_SKIP_ACTOR_GRID : 0;
        submit(.73f);
        assert(ni==indices && nv==vertices && draws==(ni>0));
        assert(!memcmp(original,s_parts_source.uv,sizeof(original)));
        for(int k=0;k<nv;k++)
            for(int c=2;c<=6;c++) assert(captured[k][c]==0);
        deform.pnt[1]=&ene_wrk[0].d_pd;
        submit(.73f);
        assert(ni==indices && nv==vertices && draws==(ni>0));
        assert(!memcmp(original,s_parts_source.uv,sizeof(original)));
        for(int k=0;k<nv;k++){
            assert(captured[k][4]==captured[k][5] && captured[k][6]>=captured[k][4]);
            if(captured[k][2]>0 && captured[k][4]>0) ++lit;
        }
        deform.pnt[1]=nullptr;
    }
    assert(empty && full && partial && fast && slow && lit);
}
"""
        r9.run(code)

    def test_simulation(self):
        # Compare actual particle state, including all random crossing updates,
        # to a scalar run which prepares every frame for drawing.
        code = r9.common + r"""
#include <algorithm>
#include <sys/types.h>
using sceVu0IVECTOR=int[4];
struct Q_WORDDATA {unsigned char uc8[16];float fl32[4];};
struct EFFECT_CONT {
    Q_WORDDATA dat;void *pnt[6];float fw[3];unsigned z,flow,cnt,in,keep,out,max;
};
struct {float p[4],i[4];} camera;
struct {unsigned count;} sys_wrk;
sceVu0FMATRIX SgWSMtx;
bool mikupan_hidden_game_tick;
int stop_effects,eff_blur_off;
#define PI 3.1415927f
#define SCE_GS_SET_TEX0_1(...) 0
#define MIKUPAN_FINDER_SKIP_GHOST 0
#define info_log(...) ((void)0)
bool MikuPan_VitaFinderDiagSkip(int){return false;}
bool MikuPan_DisablePartsDeformEnabled(){return false;}
bool MikuPan_ScreenCopyConsoleLogEnabled(){return false;}
void ResetEffects(void *ec){*static_cast<u_char*>(ec)=0;}
float GetYOffsetf(){return .375f;}
void Get2PosRot(float*,float*,float *x,float *y){*x=*y=0;}
void Vu0CopyVector(float *a,const void *b){memcpy(a,b,16);}
void sceVu0UnitMatrix(sceVu0FMATRIX m){memset(m,0,64);}
void sceVu0RotMatrixY(sceVu0FMATRIX,sceVu0FMATRIX,float){}
void sceVu0TransMatrix(sceVu0FMATRIX,sceVu0FMATRIX,float*){}
void sceVu0MulMatrix(sceVu0FMATRIX d,sceVu0FMATRIX,sceVu0FMATRIX){memset(d,0,64);}
void sceVu0RotTransPers(int *p,sceVu0FMATRIX,float*,int){p[0]=p[1]=p[2]=4096;}
void PartsDeformCopyLtoLDraw(int,int){}
void dummy1(sceVu0FMATRIX){}
void dummy2(sceVu0FVECTOR*){}
float SgSqrtf(float x){return sqrtf(x);}
float SgSinfd(float x){return SgSinf(x*.01745329f);}
float SgCosfd(float x){return SgSinfd(x+90.f);}
float SgCosf(float x){return SgSinf(x+3.1415925f/2.f);}
""" + section(r9.read(graph / "effect_obj.h"), "typedef struct {\n\tfloat r;", "MIKUPAN_NAMESPACE_END")
        code += section(obj, "static bool PartsDeformRejected(", "#ifdef MIKUPAN_USE_GXM_BACKEND")
        code += section(obj, "static inline bool PartsDeformNeedsProjection", "#if defined(__vita__) && defined(MIKUPAN_VITA_QA)")
        code += section(obj, "struct PartsGridSource", "static PartsGridSource s_parts_source;")
        sim = section(obj, "u_char SubPartsDeform1(", "int GetCornHitCheck(")
        for key in ["alpha", "alpha1", "alpha2"]:
            sim = sim.replace('#include "data/' + key + '.h"', "u_char " + key + "[289]={};")
        sim += section(obj, "void SetPartsDeform(", "int CalcPartsDeformXYZ(")
        sim += section(obj, "void InitEffectObjEF()", "void SetPartsBlurSW(")
        state = r"""
static PartsGridSource s_parts_source;
static EFFINFO2 efi[8];
static int init_pdef2;
unsigned seed=7,calls,draws;
float vu0Rand(){seed=1664525u*seed+1013904223u;++calls;return float(seed>>9)/8388608.f;}
sceVu0FVECTOR result[289];
void MakePartsDeformPacket(int,int,sceVu0FVECTOR *v,sceVu0FMATRIX,sceVu0FVECTOR*,
                           float (*)[2],u_char*,float a,u_long,const EFFECT_CONT*){
    if(PartsDeformNeedsProjection(a)){memcpy(result,v,sizeof(result));++draws;}
}
"""
        base = section(obj, "static void PartsGridBase(", "#if PARTS_GRID_NEON")
        code += "namespace fast {\n#define PARTS_GRID_NEON 1\n" + state + base + sim
        code += "\n#undef PARTS_GRID_NEON\n}\nnamespace scalar {\n" + state + r"""
void PartsGridBase(sceVu0FVECTOR *v,float dx,float dy){
    float y=-8.f*dy;
    for(int j=0;j<17;j++,y+=dy){
        float x=-8.f*dx;
        for(int i=0;i<17;i++,x+=dx,++v){(*v)[0]=x;(*v)[1]=y;(*v)[2]=0;(*v)[3]=1;}
    }
}
""" + sim + r"""
}
int main(){
    float pos[4]={100,300,-50,1};
    for(int type:{4,5,21,22,23}){
        EFFECT_CONT a{};
        a.dat.uc8[0]=8;a.dat.uc8[1]=4;a.dat.uc8[2]=type;a.dat.uc8[4]=255;
        a.dat.fl32[2]=.75f;a.dat.fl32[3]=1.05f;
        a.pnt[0]=pos;a.in=4;a.keep=160;a.out=5;a.max=80;
        auto b=a;
        for(int tick=0;tick<200;tick++){
            ++sys_wrk.count;
            fast::InitEffectObjEF();scalar::InitEffectObjEF();
            stop_effects=(tick%13==6);
            bool hide=tick%3==0 || tick>180;
            unsigned old=fast::draws;
            mikupan_hidden_game_tick=hide;
            if(a.dat.uc8[0])fast::SetPartsDeform(&a);
            mikupan_hidden_game_tick=false;
            if(b.dat.uc8[0])scalar::SetPartsDeform(&b);
            assert(!memcmp(&a,&b,sizeof(a)));
            assert(!memcmp(fast::efi,scalar::efi,sizeof(fast::efi)));
            assert(fast::calls==scalar::calls && fast::seed==scalar::seed);
            if(hide)assert(fast::draws==old);
            else if(fast::draws!=old)assert(!memcmp(fast::result,scalar::result,sizeof(fast::result)));
        }
        assert(!a.dat.uc8[0] && a.flow==4 && !fast::efi[0].use);
    }
    assert(fast::calls>2000 && fast::draws && scalar::draws>fast::draws);
}
"""
        r9.run(code)

    def test_leaf_ticks_and_colours(self):
        code = r9.common + r"""
#include <sys/types.h>
using sceVu0IVECTOR=int[4];
using sceGsTex0=u_long;
int stop_effects,stop_lf,monochrome_mode,draws,projections;
bool mikupan_hidden_game_tick;
struct {float p[4],i[4];} camera;
struct {int h=64,w=32;u_long tex0=1;} effdat[32];
sceVu0FMATRIX SgWSMtx;
auto MikuPan_GetWorldClipView(){return &SgWSMtx;}
void Vu0CopyVector(float *a,float *b){memcpy(a,b,16);}
void Get2PosRot(float*,float*,float *x,float *y){*x=*y=0;}
void sceVu0UnitMatrix(sceVu0FMATRIX m){memset(m,0,64);}
void sceVu0RotMatrixX(sceVu0FMATRIX,sceVu0FMATRIX,float){}
void sceVu0RotMatrixY(sceVu0FMATRIX,sceVu0FMATRIX,float){}
void sceVu0TransMatrix(sceVu0FMATRIX m,sceVu0FMATRIX,float *p){memcpy(m[3],p,16);}
void sceVu0MulMatrix(sceVu0FMATRIX d,sceVu0FMATRIX,sceVu0FMATRIX m){memcpy(d,m,64);}
void sceVu0RotTransPers(int *p,sceVu0FMATRIX,float*,int){
    ++projections;p[0]=p[1]=0x8000;p[2]=512;
}
void sceVu0RotTransPersNF(sceVu0FVECTOR *p,sceVu0FMATRIX m,sceVu0FVECTOR *src,int n,int){
    assert(n==4);
    for(int i=0;i<4;i++) for(int k=0;k<4;k++)p[i][k]=m[3][k]+src[i][k];
}
float SgCosf(float a){return SgSinf(a+3.1415925f/2.f);}
float got[16][4][12];
void MikuPan_RenderSprite3D(sceGsTex0*,float *p){memcpy(got[draws++],p,192);}
"""
        header = r9.read(graph / "effect_oth.h")
        start = header.rindex("typedef struct", 0, header.index("} EFF_LEAF_ONE;"))
        code += header[start:header.index("} EFF_LEAF;")] + "} EFF_LEAF;\n"
        code += section(oth, "static void EffectWriteTexturedVertex(", "static void EffectWriteUntexturedVertex(")
        code += section(oth, "void RunLeafSub(", "void RunLeaf()")
        code += r"""
int main(){
    for(int type:{0,1}) for(int grey:{0,1}){
        EFF_LEAF a{};a.flag=1;a.type=type;
        int n=type?12:8;
        monochrome_mode=grey;
        for(int i=0;i<n;i++){
            auto &p=a.lo[i];p.r=15+i;p.g=40;p.b=92;p.a=80+i;
            p.vel[0]=1+i;p.vel[1]=9+i;
        }
        auto b=a;
        for(int tick=0;tick<200 && a.flag;tick++){
            stop_effects=tick%8==0;stop_lf=tick%13==0;
            projections=draws=0;
            mikupan_hidden_game_tick=true;RunLeafSub(&a);
            assert(!draws && !projections);
            mikupan_hidden_game_tick=false;RunLeafSub(&b);
            assert(!memcmp(&a,&b,sizeof(a)));
            int k=0;
            for(int i=0;i<n;i++){
                auto &p=b.lo[i];
                if(p.fl==2)continue;
                int g=(p.r+p.g+p.b)/3;
                for(int v=0;v<4;v++){
                    const float *out=got[k][v];
                    assert(out[4]==MikuPan_ConvertScaleColor(grey?g:p.r));
                    assert(out[5]==MikuPan_ConvertScaleColor(grey?g:p.g));
                    assert(out[6]==MikuPan_ConvertScaleColor(grey?g:p.b));
                    assert(out[7]==MikuPan_ConvertScaleColor(p.a));
                    assert(out[8]==p.pos[0]*SgCosf(0)+(v%2?1:-1)*(type?20.f:6.f));
                    assert(out[9]==p.pos[1]+(type?(v<2?20.f:-20.f):(v<2?13.5f:0.f)));
                }
                ++k;
            }
            assert(k==draws);
        }
        assert(!a.flag);
    }
}
"""
        r9.run(code)

    def test_warp_and_dirty_tiles(self):
        # Uses real screen-copy serial tracking and the GXM program selector.
        r9.Effects("test_battle_grid").test_battle_grid()


if __name__ == "__main__":
    if sys.argv[1:2] == ["--arm"]:
        for database in sys.argv[2:]:
            arm(database)
    else:
        unittest.main()
