#!/usr/bin/env python3
"""PZEROEU01 receiver clipping and receiver traversal regression tests."""

from test_vita_r10b_shadow_scissor import CASES, GRAPH, function, read, run_cases, section


CLIP = r"""
struct Bounds {
    double x0=960, x1=0, y0=544, y1=0;
    void add(double x, double y, double w) {
        assert(w>0);
        x=480*(1+x/w); y=272*(1-y/w);
        x0=fmin(x0,floor(x-4)); x1=fmax(x1,ceil(x+4));
        y0=fmin(y0,floor(y-4)); y1=fmax(y1,ceil(y+4));
    }
    double area() const {
        return fmax(0,fmin(x1,960)-fmax(x0,0))*fmax(0,fmin(y1,544)-fmax(y0,0))/(960*544);
    }
};

// Independent reference for the old all-corners rule and the near-only option.
// Clip coordinates here use separate view and projection multiplies.
bool reference(mat4 s, Bounds &near, vec4 corners[8]) {
    bool old_open=false;
    for(int i=0;i<8;i++) {
        vec4 p,v;
        unproject(s,i&1?1:-1,i&2?1:-1,i&4?1:-1,p);
        glm_mat4_mulv(WorldView,p,v);
        auto &a=corners[i];
        glm_mat4_mulv(projection,v,a);
        double da=double(a[2])+a[3];
        old_open |= da<=0 || a[3]<=1e-4f;
        if(da>=0) near.add(a[0],a[1],a[3]);
        for(int bit=1;bit<=4;bit*=2) if(i&bit) {
            auto &b=corners[i^bit];
            double db=double(b[2])+b[3];
            if((da<0)==(db<0)) continue;
            auto cut=[&](int j){return (da*b[j]-db*a[j])/(da-db);};
            near.add(cut(0),cut(1),cut(3));
        }
    }
    return old_open;
}

void exact() {
    mat4 s,c;
    int r[4];
    auto clip=[&]{return ShadowReceiverBounds(s,c,960,544,nullptr,r);};
    glm_mat4_identity(s);
    glm_mat4_identity(c);
    c[0][0]=c[1][1]=c[2][2]=4;
    // Both depth caps strictly enclose the viewport. No cube face is visible.
    assert(clip()==ReceiverClip::Clipped && r[2]==960 && r[3]==544);
    c[0][0]=-.25f;
    assert(clip()==ReceiverClip::Clipped && r[0]==356 && r[2]==248 && r[3]==544);
    c[3][2]=-6;
    assert(clip()==ReceiverClip::Empty);
    c[3][2]=6;
    assert(clip()==ReceiverClip::Empty);
    // A diagonal strip x=y+1.5 +/- .125 extends outside two viewport sides.
    glm_mat4_identity(c);
    c[0][0]=.125f; c[1][0]=c[1][1]=2; c[3][0]=1.5f;
    assert(clip()==ReceiverClip::Clipped && r[0]==656 && r[1]==370 && r[2]==304 && r[3]==174);
    c[3][0]=2.5f;
    assert(clip()==ReceiverClip::Empty);
    // Both depth planes cut the same four edges. The caps alone set x limits.
    glm_mat4_identity(c);
    c[0][0]=.125f; c[2][0]=1; c[2][2]=4;
    assert(clip()==ReceiverClip::Clipped && r[0]>=295 && r[0]<=296 && r[0]+r[2]>=664 && r[0]+r[2]<=665);
    c[3][0]=0; c[0][0]=0;
    assert(clip()==ReceiverClip::Open);
    glm_mat4_identity(c);
    c[2][3]=1; c[3][3]=0; c[3][2]=-1e-5f;
    assert(clip()==ReceiverClip::Open); // near cut with unsafe w
    // Binary32 near-plane boundary tie: all cube corners sit at w+z = -2*eps,
    // while a receiver at z = 1+eps survives clipping and rounds to uvz.z = 1.0f.
    glm_mat4_identity(s);
    glm_mat4_zero(c);
    const float eps = ldexpf(1.f, -23);
    c[0][0] = 1.f; c[1][1] = 1.f; c[2][2] = 2.f; c[2][3] = 1.f; c[3][2] = -(3.f + 2.f * eps);
    assert(clip()!=ReceiverClip::Empty);
}

void stress() {
    constexpr int n=120000;
    std::mt19937 rng(0x11c);
    auto f=[&](float a,float b){return std::uniform_real_distribution<float>(a,b)(rng);};
    unsigned long long visible=0,prior_visible=0;
    unsigned old_open=0, full_open=0, crossings=0, empty=0, improved=0;
    double old_area=0, near_area=0, full_area=0;
    double battle_old=0, battle_full=0;
    unsigned battle_open=0;
    for(int k=0;k<n;k++) {
        int scene=k%8;
        float yaw=f(-3.14f,3.14f);
        vec3 center={f(-40000,40000),f(-5000,5000),f(-40000,40000)};
        // DrawGirl's downward direction with a horizontal component from player yaw.
        vec3 light={.45f*sinf(yaw),-1,.45f*cosf(yaw)};
        if(scene!=0) { light[0]=f(-1,1); light[2]=f(-1,1); }
        vec3 size={f(80,400),f(350,1100),f(80,400)};
        vec4 box[8];
        for(int i=0;i<8;i++) {
            for(int j=0;j<3;j++) box[i][j]=center[j]+(i&(1<<j)?size[j]:-size[j]);
            box[i][3]=1;
        }
        mat4 s,c;
        memcpy(s,MikuPan_ComputeShadowClipView(center,light,box[0]),sizeof(s));
        float angle=f(-3.14f,3.14f), d=f(1000,6000);
        vec4 eye={center[0]+d*cosf(angle),center[1]+d*f(-.6,.6),center[2]+d*sinf(angle),1};
        vec3 up={0,1,0}, target={center[0]+d*f(-.3,.3),center[1],center[2]};
        float znear=f(5,60), zfar=65000;
        if(scene==1 || scene==2) {
            // Strict containment and grazing a side of the 20000-unit extension.
            float u=scene==1?f(-.9,.9):f(.995f,1.005f);
            float v=f(-.9,.9), z=f(-.9,.9);
            unproject(s,u,v,z,eye);
            for(int j=0;j<3;j++) target[j]=eye[j]+1000*(scene==1?f(-1,1):light[j]+f(-.01,.01));
        }
        if(scene==3) for(int j=0;j<3;j++) target[j]=2*eye[j]-center[j];
        if(scene==4) zfar=f(200,2*d);
        if(scene==5) znear=d*f(.75,1.25);
        glm_lookat(eye,target,up,WorldView);
        if(scene==6) glm_ortho(-2000,2000,-1200,1200,znear,20000,projection);
        else glm_perspective(f(.55,1.45),960.f/544,znear,zfar,projection);
        if(scene==7) projection[0][0]*=-1;
        glm_mat4_mul(projection,WorldView,c);
        int r[4],rp[4],prior[4]={int(f(0,480)),int(f(0,272)),480,272};
        if(k%16==0) {
            mat4 bad;
            glm_mat4_copy(s,bad);
            glm_vec4_zero(bad[(k/16)%3]);
            assert(ShadowReceiverBounds(bad,c,960,544,prior,rp)==ReceiverClip::Open);
            glm_mat4_copy(c,bad);
            bad[(k/16)%4][(k/64)%4]=k%32?NAN:INFINITY;
            assert(ShadowReceiverBounds(s,bad,960,544,prior,rp)==ReceiverClip::Open);
        }
        auto result=ShadowReceiverBounds(s,c,960,544,nullptr,r);
        auto sub=ShadowReceiverBounds(s,c,960,544,prior,rp);
        full_open+=result==ReceiverClip::Open;
        empty+=result==ReceiverClip::Empty;
        assert(result!=ReceiverClip::Open && sub!=ReceiverClip::Open);
        Bounds near;
        vec4 corners[8];
        bool old=reference(s,near,corners);
        old_open+=old;
        bool front=false, back=false;
        for(auto &a:corners) {
            front|=a[2]>=-a[3]; back|=a[2]<-a[3];
        }
        crossings+=front && back;
        double area=result==ReceiverClip::Empty?0:r[2]*r[3]/(960.*544);
        old_area+=old?1:near.area(); near_area+=near.area(); full_area+=area;
        if(scene==0) {
            battle_old+=old?1:near.area(); battle_full+=area; battle_open+=old;
        }
        improved+=area+.01<near.area();
        for(int i=0;i<192;i++) {
            vec4 p;
            if(i<48) {
                float t[3]={f(-1,1),f(-1,1),f(-1,1)};
                if(i<8) for(int j=0;j<3;j++) t[j]=i&(1<<j)?1:-1;
                else if(i<32) t[i%3]=i&1?1:-1;
                unproject(s,t[0],t[1],t[2],p);
            } else {
                // Sample camera rays including near/far and viewport boundaries.
                float depth=i<64?znear*1.0001f:i<72?zfar*.9999f:expf(f(logf(znear),logf(zfar)));
                float w=scene==6?1:depth;
                float x=(i%4==0?(i&4?.99999f:-.99999f):f(-1,1))*w/projection[0][0];
                float y=(i%4==1?(i&4?.99999f:-.99999f):f(-1,1))*w/projection[1][1];
                for(int j=0;j<3;j++)
                    p[j]=eye[j]+x*WorldView[j][0]+y*WorldView[j][1]-depth*WorldView[j][2];
                p[3]=1;
            }
            vec4 uvz,v,a;
            glm_mat4_mulv(s,p,uvz);
            bool inside=true;
            for(int j=0;j<3;j++) {
                float u=uvz[j]*(j==1?-.5f:.5f)+.5f;
                inside &= u>=0 && u<=1;
            }
            if(!inside) continue;
            glm_mat4_mulv(WorldView,p,v); glm_mat4_mulv(projection,v,a);
            if(a[3]<=0 || fabsf(a[2])>a[3]) continue;
            double x=480*(1+double(a[0])/a[3]), y=272*(1-double(a[1])/a[3]);
            if(x<0 || x>=960 || y<0 || y>=544) continue;
            ++visible;
            auto hit=[&](int *b){return x>=b[0] && y>=b[1] && x<b[0]+b[2] && y<b[1]+b[3];};
            assert(x>=near.x0 && x<near.x1 && y>=near.y0 && y<near.y1);
            assert(result==ReceiverClip::Clipped && hit(r));
            if(hit(prior)) { ++prior_visible; assert(sub==ReceiverClip::Clipped && hit(rp)); }
        }
    }
    assert(visible>2000000 && prior_visible>100000 && crossings>30000 && improved>1000);
    assert(full_area<near_area && near_area<old_area);
    printf("%d scenarios, %u near crossings, %u empty, %llu visible (%llu in prior), 0 clipped\n"
           "mean area old %.3f%% near %.3f%% full %.3f%%, improved >1pp %u, fail_open %u -> %u\n",
           n,crossings,empty,visible,prior_visible,100*old_area/n,100*near_area/n,100*full_area/n,
           improved,old_open,full_open);
    printf("%d synthetic player views, mean %.3f%% -> %.3f%%, fail_open %u -> 0\n",
           n/8,800*battle_old/n,800*battle_full/n,battle_open);
}
"""


def trace_cases():
    shadow = read(GRAPH / "shadow.cpp")
    trace = function(shadow, "int CheckBoundingBoxShadowTrace")
    return (r"""
using sceVu0FVECTOR = vec4;
using sceVu0FMATRIX = mat4;
struct BoundLine { int s,e; };
alignas(16) unsigned char SCRATCHPAD[0x820];
mat4 work_matrix_0, IPMatrix, CullingMatrix;
int transforms;
void _SetMulMatrix(mat4 a,mat4 b){glm_mat4_mul(a,b,work_matrix_0);}
#define _MulMatrix(dst,a,b) glm_mat4_mul(a,b,dst)
#define sceVu0InnerProduct glm_vec3_dot
""" + section(shadow, "#define VU0_CLIP_X_POS", "void ShadowDbgOn")
            + function(shadow, "int ShadowBoundClip")
            + function(shadow, "int AppendShadowClipCheck")
            + r"""
int counted(vec4 out,vec4 in) { ++transforms; return ShadowBoundClip(out,in); }
#define ShadowBoundClip counted
#define MIKUPAN_VITA_HARDWARE 0
""" + trace.replace("CheckBoundingBoxShadowTrace", "baseline")
            + "#undef MIKUPAN_VITA_HARDWARE\n#define MIKUPAN_VITA_HARDWARE 1\n" + trace
            + r"""
void test_trace() {
    std::mt19937 rng(1103);
    auto f=[&](float a,float b){return std::uniform_real_distribution<float>(a,b)(rng);};
    glm_mat4_identity(CullingMatrix);
    glm_mat4_identity(IPMatrix);
    unsigned before=0,after=0,accepted=0;
    for(int k=0;k<100000;k++) {
        mat4 model;
        glm_mat4_identity(model);
        for(int i=0;i<3;i++) {
            model[i][i]=f(.01,5);
            model[3][i]=f(-3,3);
        }
        model[1][0]=f(-2,2);
        vec4 box[8];
        for(int i=0;i<8;i++) {
            for(int j=0;j<3;j++) box[i][j]=(i&(1<<j))?1:-1;
            box[i][3]=1;
        }
        transforms=0;
        int expected=baseline(model,box,nullptr);
        int cost=transforms;
        transforms=0;
        assert(CheckBoundingBoxShadowTrace(model,box,nullptr)==expected && transforms<=cost);
        before+=cost; after+=transforms; accepted+=expected;
    }
    assert(accepted && accepted<100000 && after<before);
    printf("100000 receiver box decisions identical, transforms %u -> %u\n",before,after);
}
""")


if __name__ == "__main__":
    run_cases(section(CASES, "// Independent double-precision", "void fuzz()")
              + CLIP + trace_cases() + "int main() { exact(); test_trace(); stress(); }")
