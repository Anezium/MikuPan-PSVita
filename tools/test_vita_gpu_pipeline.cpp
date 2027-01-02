#include <cassert>
#include <climits>
#include <cstdint>
#include <cstring>
#include <utility>
#include <cmath>
#include <initializer_list>
#include <cstdio>
#include "mikupan/finder_clip.h"

static void finder()
{
    using namespace FinderClip;
    const auto a = Opening(791,448,75.5f,0,640,448,28);
    assert(a.left == 103.5f && a.right == 687.5f && a.top == 28 && a.bottom == 420);
    for (auto [w,h] : {Size{960,544}, Size{768,448}, Size{672,384}, Size{576,320}}) {
        const auto c = Tiles(a,791,448,w,h);
        assert(c.left <= a.left*w/791 && c.right+1 >= a.right*w/791);
        assert(c.top <= a.top*h/448 && c.bottom+1 >= a.bottom*h/448);
        assert(!(c.left%32 || c.top%32 || (c.bottom+1)%32 || (c.right+1)%32));
        if (w==960) assert(c.left==96 && c.top==32 && c.right==863 && c.bottom==511);
    }
    State s{true,true,100,true,false,false,false,false,false,false,false,false};
    assert(Allowed(s));
    for (auto flag : {&State::finder,&State::black,&State::stable,&State::pause,&State::hidden,
                      &State::photo,&State::save,&State::timer,&State::shot,&State::copy,&State::deform}) {
        auto changed=s;
        changed.*flag=!(s.*flag);
        assert(!Allowed(changed));
    }
    for (int alpha=0;alpha<100;++alpha) { s.alpha=alpha; assert(!Allowed(s)); }
    Scene scene;
    scene.rect={96,32,863,511};
    scene.next();
    scene.predict(true,scene.rect);
    assert(!scene.mesh(true));
    scene.confirmed=true;
    scene.next();
    scene.predict(true,scene.rect);
    assert(!scene.mesh(true)); // no successful full clear yet
    scene.cleared=true;
    assert(!scene.mesh(false) && scene.mesh(true) && scene.probe(98,34));
    assert(!scene.probe(97,100) && !scene.mesh(true) && !scene.probe(862,100));
    for (int i=0;i<=60;++i) {
        scene.confirmed=true;
        scene.next();
        scene.predict(true,scene.rect);
        scene.cleared=true;
        assert(scene.mesh(true)==(i==60));
    }
    scene.next(); // mask disappeared
    assert(!scene.armed);
    scene.confirmed=true;
    scene.next();
    scene.predict(false,scene.rect);
    assert(!scene.armed);
    std::puts("finder guards and 360/510 native tiles OK");
}

// Exercise the real deferred submissions with two consecutive uploads on
// the same texture handle. The simulated driver checks order and restoration.
namespace Deferred
{
using MikuPan_GPUUniformBlock = int;
using SceGxmTexture = int;
constexpr int GL_TRIANGLES=7, UNTEXTURED_COLOURED_SPRITE_SHADER=0, MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD=0;
float solid[48], ring[48];
[[maybe_unused]] void *AllocRing(size_t n,int) { assert(n==192); return ring; }
[[maybe_unused]] void CopyToGpuMemory(void *to,const void *from,size_t n) { memcpy(to,from,n); }
struct RenderState { bool depth_write; int blend_mode_low; bool blend_enabled; } g_state;
struct { int raster_has_depth; } g_dc;
struct { SceGxmTexture gxm_tex; int last_nearest; } g_textures[2];
constexpr unsigned kMaxBuffers=2, kMaxVaos=2, MIKUPAN_GPU_TARGET_SCENE=1;
constexpr int SCE_GXM_REGION_CLIP_OUTSIDE=3, FS_COUNT=8;
unsigned g_bound_vao=1, g_bound_tex[1]={1};
struct { bool used; unsigned num_buffers, buffers[1]; } g_vaos[2]={{},{true,1,{1}}};
struct { bool used, is_streaming; unsigned size,capacity; } g_buffers[2]={{},{true,true,192,128*1024}};
int streams[4], g_current_shader, g_sampler_nearest_override, g_uniforms, g_shader_override=-1;
void *g_buffer_data[2], *g_ctx;
bool g_skip_draw, g_pending_clear_color, g_pending_clear_depth, g_scissor_enabled, g_pass_failed;
bool g_in_scene=true, clipped, expect_clip;
bool PipelineMarkers() { return true; }
unsigned g_target=1, g_target_color_id=1, g_scene_color_id=1;
int g_scene_w=960,g_scene_h=544,g_viewport[4]={0,0,791,448};
int g_logical_scene_w=791,g_logical_scene_h=448, draws;
void MarkTextureWritten(unsigned id) { assert(id==1); }
void InvalidateGxmTextureCacheId(unsigned id) { assert(id==1); }
void ApplyViewportAndClip() { assert(clipped); clipped=false; }
void sceGxmSetRegionClip(void *,int mode,int l,int t,int r,int b)
{
    assert(!clipped && mode==3 && l==96 && t==32 && r==863 && b==511);
    clipped=true;
}
int DrawArraysInternal(unsigned mode,int first,int count,const float *color)
{
    if (count==24) return color[3]==1 ? 0 : FS_COUNT;
    assert(mode==7 && !first && !g_state.depth_write && clipped==expect_clip);
    assert(g_uniforms==draws);
    if (draws<2) assert(g_buffer_data[1]==streams+draws);
    else assert(g_buffer_data[1]==ring && ring[47]==3);
    if (draws<2) assert(count==4 && !color && g_textures[1].gxm_tex==10+draws);
    else assert(count==6 && color && color[0]==.25f);
    ++draws;
    return 0;
}
#include "finder.inc"

// Run the production mask, fade, clip and rearm paths. Only the pad sample,
// player transition and unrelated HUD/driver services are simulated.
namespace Tick
{
enum { PMODE_FINDER=1, INGAME_MODE_NOMAL=0, INGAME_MODE_MENU=2, PAUSE_MODE_NO_REQ=0,
       PHOTO_MODE_NO_REQ=0, MIKUPAN_FINDER_VIEWPORT_MASK_BLACK=0, MIKUPAN_FINDER_VIEWPORT_MASK_BLUR=1,
       MIKUPAN_FINDER_SKIP_SURROUND=1, MIKUPAN_FINDER_SKIP_3DCLIP=2, MIKUPAN_DEPTH_ALWAYS=1,
       MIKUPAN_GPU_BLEND_NORMAL=1, PL_FNDR_PK2_ADDRESS=1, PL_LIFE_PK2_ADDRESS=2 };
struct { int mode, hp, ap_timer, fp[2]; } plyr_wrk;
struct { int mode, stts; } ingame_wrk;
struct { int mode; } pause_wrk, photo_wrk;
struct { int movie_on; } ev_wrk;
struct { int plyr_hp; } info_wrk;
struct { float red_bar; } new_inf;
struct { int disp_pause, fndr_dsp_flg, fndr_fade_alp, fndr_mode_tmr, fndr_fade_tmr,
             phot_shot, stts_dsp_flg, stts_fade_tmr; } inf_dsp;
struct { struct { int finder_viewport_mask_mode; } renderer; } mikupan_configuration;
struct { int flags, push[16]; } pad[1];
struct sceGsTex0 { int TBP0, TW, TH; };
int in_pause, pic_save_flag, MikuPan_VitaFinderSkipMask, g_target_depth_id=1, g_scene_depth_id=1;
int now[16], bak[16], *key_now[16], *key_bak[16];
bool shoulder, mikupan_hidden_game_tick, g_mirror_reflection_pass, g_mirror_texture_valid;
bool MikuPan_KeyProfileUsesFinderShoulderToggle() { return shoulder; }
bool MikuPan_VitaFinderDiagSkip(int) { return false; }
int MikuPan_ArePhotoCaptureScreenCopyEffectsSuppressed() { return 0; }
struct { int flow=3; } eff_blur, eff_focus;
struct Effect { struct { int uc8[5]; } dat; void *pnt[6]; };
using EFFECT_CONT=Effect;
using sceVu0FVECTOR=float[4];
using sceVu0IVECTOR=int[4];
using sceVu0FMATRIX=float[4][4];
using vec4=sceVu0FVECTOR;
using std::isnan;
struct { float p[4],i[4]; } camera;
// Identity camera facing +Z, GS centre (2048,2048), perspective W=z.
// Reverse depth is negative behind the camera (unsigned GS reject).
sceVu0FMATRIX SgWSMtx={{320,0,0,0},{0,224,0,0},{2048,2048,0,1},{0,0,65536,0}};
void Get2PosRot(float*,float*,float *x,float *y) { *x=*y=0; }
void Vu0CopyVector(float *a,const void *b) { memcpy(a,b,16); }
void sceVu0UnitMatrix(sceVu0FMATRIX m) {
    memset(m,0,64);
    for (int i=0;i<4;i++) m[i][i]=1;
}
void sceVu0RotMatrixY(sceVu0FMATRIX,sceVu0FMATRIX,float angle) { assert(angle==0); }
void sceVu0TransMatrix(sceVu0FMATRIX a,sceVu0FMATRIX,float *p) { memcpy(a[3],p,12); }
void sceVu0MulMatrix(sceVu0FMATRIX d,sceVu0FMATRIX a,sceVu0FMATRIX b) {
    for (int j=0;j<4;j++) for (int i=0;i<4;i++) {
        d[j][i]=0;
        for (int k=0;k<4;k++) d[j][i]+=a[k][i]*b[j][k];
    }
}
Effect efcnt[64], efcnt_cnt[64], efcntm[48], efcntm_cnt[48];
struct { unsigned char mode; } rg_dsp_wrk[3];
int change_efbank;
enum { EF_DEFORM=1, EF_BLUR_N, EF_BLUR_B, EF_BLUR_W, EF_FOCUS, EF_OVERLAP,
       EF_PDEFORM, EF_ENEIN, EF_PBLUR, EF_ENEFIRE, EF_ENEOUT };
int MikuPan_GetRenderResolutionWidth() { return 791; }
int MikuPan_GetRenderResolutionHeight() { return 448; }
void MikuPan_GetPS2Viewport(int,int,float *x,float *y,float *w,float *h,float *s)
{ *x=75.5f; *y=0; *w=640; *h=448; *s=1; }
void SttsFade() {}
void FndrInit() {}
void InformationDispWrkSet() {}
void SetSprFile(int) {}
int MikuPan_GetHostAddress(int i) { return i; }
int MikuPan_ClampInt(int i,int,int) { return i; }
float MikuPan_ClampFloat(float f,float,float) { return f; }
float MikuPan_ConvertScaleColor(int a) { return a/128.f; }
void MikuPan_FlushTexturedSpriteBatch() {}
void MikuPan_RenderFinderViewportBlurTriangles3D(sceGsTex0*,float*,int,int,int) { assert(false); }
float opacity;
void MikuPan_RenderUntexturedTriangles3D(float *v,int,int,int) { opacity=v[3]; }
void MikuPan_RenderOpaqueFinderMaskTriangles(float *v,int n)
{
    assert(n==24);
    for (int j=0;j<n;++j) assert(v[j*8+3]==1);
    opacity=1;
    MikuPan_VitaGpuDrawSolidTriangles(v,n);
}
void InformationPredictFinder();
void MikuPan_PredictFinderBeforeDraw();
#define __vita__ 1
#define MIKUPAN_USE_GXM_BACKEND 1
#define BUILD_EU_VERSION 1
#include "tick.inc"
#undef BUILD_EU_VERSION
#undef MIKUPAN_USE_GXM_BACKEND
#undef __vita__

void test()
{
    enum Case { Stable, Photo, Cross, Exit, Release, Pressure, Pause, Disconnect, Damage, Movie, PausedHud };
    const char *names[]={"stable","photo","cross","exit","release","pressure","start","disconnect","damage","movie","paused-hud"};
    int errors=0;
    for (bool alternate : {false,true}) for (int c=Stable;c<=PausedHud;c++) {
        shoulder=alternate;
        for (int i=0;i<16;++i) {
            key_now[i]=&now[i]; key_bak[i]=&bak[i]; now[i]=bak[i]=0;
        }
        pad[0]={}; pad[0].flags=1;
        pad[0].push[5]=pad[0].push[9]=7;
        plyr_wrk={PMODE_FINDER,100,0,{}};
        inf_dsp={0,1,100,10,10,0,0,0};
        ev_wrk={}; pause_wrk={}; photo_wrk={};
        g_pipeline={};
        auto &scene=g_pipeline.finder;
        scene.rect={96,32,863,511};
        scene.confirmed=true;
        scene.next();
        g_in_scene=false;
        g_pending_clear_color=g_pending_clear_depth=true;
        // vfunc/PadSyncCallback supplied these logical keys at the previous tick's end.
        if (c==Photo) now[shoulder?7:10]=1;
        if (c==Cross) now[5]=1;
        if (c==Exit) now[shoulder?10:7]=1;
        if (c==Release) bak[shoulder?10:7]=20;
        if (c==Pressure) {
            bak[shoulder?10:7]=20;
            now[shoulder?10:7]=21;
            pad[0].push[shoulder?9:5]=6;
        }
        if (c==Pause) now[12]=1;
        if (c==Disconnect) pad[0].flags=0;
        if constexpr (earlyPrediction) InformationPredictFinder();
        // EiMain -> GameMain -> InGameMain. The same sample drives player logic.
        if constexpr (!earlyPrediction) MikuPan_PredictFinderBeforeDraw();
        // gra3dDraw: successful full clear, then first scene mesh.
        g_pending_clear_color=g_pending_clear_depth=false;
        g_in_scene=scene.cleared=true;
        bool used=ClipFinderMesh();
        if (used) ApplyViewportAndClip();
        // PauseMain / PlyrCtrlMain and event logic run only after the mesh.
        if (c==Photo || c==Cross) { plyr_wrk.ap_timer=120; photo_wrk.mode=1; }
        if (c==Exit || c==Release || c==Pressure || c==Damage) plyr_wrk.mode=0;
        if (c==Damage) plyr_wrk.hp=50;
        if (c==Movie) ev_wrk.movie_on=4;
        if (c==Pause || c==Disconnect) pause_wrk.mode=1;
        if (c==PausedHud) inf_dsp.disp_pause=1;
        opacity=0;
        InformationDispMain();
        const bool exposed=used && opacity!=1;
        scene.next();
        const bool ok=!exposed && used==(c==Stable || c>=Damage) && scene.armed==(c==Stable) &&
            (!(c==Photo || c==Cross) || opacity==0) &&
            (!(c==Exit || c==Release || c==Pressure) || (opacity>0 && opacity<1)) &&
            (c!=Damage || inf_dsp.fndr_fade_alp==90) && (c!=Movie || !inf_dsp.fndr_dsp_flg);
        std::fprintf(stderr,"%s profile=%d %s clip=%d mask=%.3f exposed=%d next=%d\n",
                     ok?"PASS":"FAIL",shoulder,names[c],used,opacity,exposed,scene.armed);
        errors+=!ok;
    }
    assert(!errors && !earlyPrediction);
    // Exercise both banks with the same successful clear and mask history.
    auto attempt=[] {
        g_pipeline={};
        auto &scene=g_pipeline.finder;
        scene.rect={96,32,863,511};
        scene.confirmed=true;
        scene.next();
        g_in_scene=false;
        g_pending_clear_color=g_pending_clear_depth=true;
        plyr_wrk={PMODE_FINDER,100,0,{}};
        inf_dsp={0,1,100,10,10,0,0,0};
        MikuPan_PredictFinderBeforeDraw();
        g_pending_clear_color=g_pending_clear_depth=false;
        g_in_scene=scene.cleared=true;
        if (ClipFinderMesh()) ApplyViewportAndClip();
        RecordFinderOutcome();
        unsigned outcomes=g_pipeline.fclip3d_hits;
        for (auto v : g_pipeline.refused) outcomes+=v;
        assert(outcomes==1);
        return g_pipeline.fclip3d_hits;
    };
    auto expectRareVeto=[&](const char *scenario) {
        const unsigned hits=attempt();
        const unsigned veto=g_pipeline.refused[unsigned(FinderClip::Refusal::Deform)];
        std::fprintf(stderr,"bank=%d %s fclip3d=%u deform=%u\n",change_efbank,scenario,hits,veto);
        errors+=(hits!=0 || veto!=1);
    };
    for (int bank : {0,1}) {
        camera.i[2]=1;
        change_efbank=bank;
        auto *sorted=bank ? efcntm : efcntm_cnt;
        float pos[]={0,0,-500,0}; // GetFurnHintPos stores w=0
        sorted[47].pnt[0]=pos;
        sorted[47].dat.uc8[0]=EF_PDEFORM;
        sorted[47].dat.uc8[2]=23;
        unsigned hits=attempt();
        std::fprintf(stderr,"bank=%d behind EF_PDEFORM fclip3d=%u\n",bank,hits);
        assert(hits==1 && "offscreen EF_PDEFORM must allow 3D clip");
        sorted[47].dat.uc8[2]=21;
        expectRareVeto("behind EF_PDEFORM type=21");
        for (int type : {3,13,23}) {
            sorted[47].dat.uc8[2]=type;
            pos[2]=500;
            for (float x : {0.f,499.f,500.f,501.f,3000.f}) {
                pos[0]=x;
                assert(attempt()==0); // including a centre just beyond the viewport
            }
            pos[0]=0; pos[2]=0;
            assert(attempt()==0);
            pos[2]=NAN;
            assert(attempt()==0);
            pos[2]=-500;
            assert(attempt()==1);
        }
        sorted[0]=sorted[47];
        float visible[]={0,0,500,1};
        sorted[47].pnt[0]=visible;
        assert(attempt()==0);
        assert(g_pipeline.refused[unsigned(FinderClip::Refusal::Deform)]==1);
        sorted[47].pnt[0]=nullptr;
        assert(attempt()==0);
        for (int id : {EF_ENEIN,EF_PBLUR,EF_ENEFIRE,EF_ENEOUT}) {
            sorted[47].dat.uc8[0]=id;
            sorted[47].pnt[0]=pos;
            assert(attempt()==0);
            assert(g_pipeline.refused[unsigned(FinderClip::Refusal::Effect)]==1);
        }
        sorted[0]=sorted[47]={};
        // DrawRareEne can create a type 21 after prediction, even with an empty bank.
        for (int i=0;i<3;++i) {
            rg_dsp_wrk[i].mode=2;
            std::fprintf(stderr,"rg_dsp_wrk[%d] ",i);
            expectRareVeto("active, empty bank");
            rg_dsp_wrk[i].mode=0;
        }
        assert(attempt()==1);
    }
    assert(!errors && "rare ghost must veto 3D clip as Deform");
    using Reason=FinderClip::Refusal;
    for (auto reason : {Reason::Pad,Reason::State,Reason::Effect,Reason::Blur,Reason::Armed,
                        Reason::Clear,Reason::Copy,Reason::DQ,Reason::Other}) {
        g_pipeline={};
        auto &scene=g_pipeline.finder;
        scene.rect={96,32,863,511};
        scene.confirmed=reason!=Reason::Armed;
        scene.next();
        g_in_scene=false;
        g_pending_clear_color=g_pending_clear_depth=reason!=Reason::Clear;
        g_pipeline.copy=reason==Reason::Copy;
        g_mirror_texture_valid=reason==Reason::Other;
        now[5]=reason==Reason::Pad;
        photo_wrk.mode=reason==Reason::State;
        eff_blur.flow=reason==Reason::Blur ? 2 : 3;
        efcnt[63].dat.uc8[0]=reason==Reason::Effect ? EF_DEFORM : 0;
        MikuPan_PredictFinderBeforeDraw();
        g_pending_clear_color=g_pending_clear_depth=false;
        if (reason==Reason::DQ) assert(scene.probe(0,0) && scene.cooldown==60);
        g_in_scene=scene.cleared=true;
        assert(!ClipFinderMesh());
        RecordFinderOutcome();
        assert(g_pipeline.refused[unsigned(reason)]==1);
    }
    g_mirror_texture_valid=false;
    std::puts("3D clip: all ten refusal reasons, both effect banks and mixed visibility OK");
    for (int blur=0;blur<=3;++blur) for (int focus=0;focus<=3;++focus) {
        eff_blur.flow=blur;
        eff_focus.flow=focus;
        FinderClip::Refusal reason;
        assert(FinderHasSceneEffects(reason)==(blur!=3 || focus!=3));
        if (blur!=3 || focus!=3) assert(reason==FinderClip::Refusal::Blur);
    }
}
}

void test()
{
    const auto a=FinderClip::Opening(791,448,75.5f,0,640,448,28);
    unsigned hits=0;
    for (int reason=-299;reason<6;reason++)
    {
        g_pipeline={};
        draws=0;
        expect_clip=reason<=0;
        MikuPan_VitaQueueFinderEffects(true);
        float color[4]={.25f};
        for (int j=0;j<3;j++)
        {
            g_buffer_data[1]=streams+j;
            g_uniforms=j;
            if (j<2) g_textures[1]={10+j,0};
            g_buffers[1].is_streaming=j<2;
            if (j<2) { assert(CanQueueFinder()); QueueFinder(7,4,nullptr); }
            else {
                g_buffer_data[1]=solid;
                solid[47]=3;
                MikuPan_VitaGpuDrawSolidTriangles(color,6);
                solid[47]=-1;
            }
        }
        assert(!CanQueueFinder() && draws==0);
        g_buffer_data[1]=streams+3;
        g_uniforms=42;
        MikuPan_VitaQueueFinderEffects(false);
        g_pipeline.copy=reason==1;
        auto opening=a;
        if (reason==4) opening.left=opening.right=0;
        if (reason==5) opening.top=opening.bottom=448;
        if (!reason) g_pipeline.hall.current=1;
        MikuPan_VitaFinishFinderEffects(reason==2?nullptr:&opening,reason==3?640:791,448);
        assert(!clipped && !g_pass_failed && !g_pipeline.count && !g_pipeline.hall.current && draws==3);
        assert(!g_pipeline.finder.confirmed);
        float mask[24][8]={};
        for (auto &v:mask) v[3]=1;
        MikuPan_VitaGpuDrawSolidTriangles(mask[0],24);
        assert(g_pipeline.finder.confirmed==expect_clip);
        hits+=g_pipeline.fclip_hits;
        assert(g_pipeline.fclip_hits==(expect_clip?3u:0u));
        assert(g_uniforms==42 && g_buffer_data[1]==streams+3 && g_textures[1].gxm_tex==11);
    }
    assert(hits==900);
    g_pipeline={};
    MikuPan_VitaFinishFinderEffects(&a,791,448);
    float failed[24][8]={};
    MikuPan_VitaGpuDrawSolidTriangles(failed[0],24);
    assert(g_pass_failed && !g_pipeline.finder.confirmed);
    std::puts("900/300f deferred grain descriptors, contrast, clip restore and full-size fallback OK");
}
}
#include "gxm_hud.h"

static void hud()
{
    using namespace Hud;
    Grid grid{};
    for (int y=0;y<512;y++) for (int x=0;x<512;x++)
        if (x<18 || y<18 || x>=494 || y>=494) grid.add(x,y,512,512);
    for (int flip=0;flip<4;flip++) for (float crop : {0.f, .017f}) {
        Vertex a[4]{};
        for (int j=0;j<4;j++) {
            a[j].u=((j^flip)&1)?1-crop:crop;
            a[j].v=((j^flip)&2)?1-crop:crop;
            a[j].x=(j&1)?.8f:-.75f;
            a[j].y=(j&2)?-.875f:.95f;
            a[j].w=1; a[j].z=.375f; a[j].rgba[3]=.75f;
        }
        Vertex out[24];
        int n=split(grid,a,out);
        assert(n>0 && n<=24);
        int saved=0;
        for (int y=0;y<512;y++) for (int x=0;x<512;x++) {
            const double s=(x+.5)/512, t=(y+.5)/512;
            const double px=a[0].x+s*(double(a[3].x)-a[0].x);
            const double py=a[0].y+t*(double(a[3].y)-a[0].y);
            const double u=a[0].u+s*(double(a[3].u)-a[0].u);
            const double v=a[0].v+t*(double(a[3].v)-a[0].v);
            int hits=0;
            for (int j=0;j<n;j+=6) {
                auto &l=out[j], &r=out[j+5];
                if (px<l.x || px>=r.x || py>l.y || py<=r.y) continue;
                hits++;
                assert(fabs(l.u+(px-l.x)*(double(r.u)-l.u)/(double(r.x)-l.x)-u)<2e-7);
                assert(fabs(l.v+(py-l.y)*(double(r.v)-l.v)/(double(r.y)-l.y)-v)<2e-7);
                assert(l.z==.375f && r.w==1 && r.rgba[3]==.75f);
            }
            if (u*512<19 || v*512<19 || u*512>493 || v*512>493) assert(hits==1);
            assert(hits<=1);
            saved+=hits==0;
        }
        assert(saved>=512*512/2);
        for (float alpha : {NAN, INFINITY, -INFINITY}) {
            for (auto &v : a) v.rgba[3]=alpha;
            assert(!split(grid,a,out));
        }
        for (auto &v : a) v.rgba[3]=.75f;
        a[1].y+=.01f;
        assert(!split(grid,a,out));
    }
    std::puts("HUD coverage, UV, flips, bilinear edges and >50% omitted OK");
}

#include "gxm_temporal.h"

static void temporal()
{
    using namespace Temporal;
    for (unsigned failure=0;failure<9;++failure)
    {
        State pass;
        int main=1, history=2, scenes=1;
        auto swap=[&]{ int tmp=main; main=history; history=tmp; };
        const bool predict=failure!=1 && failure!=2 && failure!=3 && failure!=4;
        pass.begin(42,predict,swap);
        assert(main==(predict?2:1));
        main=99; // S1, read through the stable main texture handle
        if (failure==5 || failure==6) pass.cancel(); // mirror / intermediate photo
        if (failure==7) { pass.cancel(); assert(main==99); continue; } // no request
        const bool ok=pass.capture(42,swap,[&]{
            ++scenes;
            assert(history==99);
            if (failure==8) return false;
            main=history;
            return true;
        });
        if (!ok) {
            assert(main==99);
            history=main;
            scenes+=2;
        }
        assert(main==99 && history==99 && ok==(failure==0));
        if (ok) { ++scenes; assert(scenes==3); } // includes window
        pass.resume=true;
        assert(pass.readOnly(true,false,false)); // late DQ still needs Z
        assert(!pass.readOnly(false,false,false));
        assert(!pass.readOnly(true,true,false));
        assert(!pass.readOnly(true,false,true));
        assert(!reopen(true,false,false) && reopen(true,true,false) && !reopen(true,true,true));
    }
    for (int j=0;j<7;j++)
    {
        bool flags[7]{};
        flags[j]=true;
        assert(!eligible(!flags[0],!flags[1],flags[2],flags[3],flags[4],flags[5],flags[6]));
    }
    assert(eligible(true,true,false,false,false,false,false));
    std::puts("Hall three scenes, cut, finder, pause, skip, capture, mirror, rollback and late DQ OK");
}

#include "gxm_alpha.h"
#include "gxm_spot_bounds.h"
#include <limits>
#include <array>
#include "gxm_hall.h"
namespace HallTest {
enum { UV4_COLOUR4_POSITION4, COLOUR4_POSITION4, GL_TRIANGLES, GL_TRIANGLE_STRIP,
       SPRITE_SHADER, HEAT_HAZE_SHADER, UNTEXTURED_COLOURED_SPRITE_SHADER, GL_ALWAYS,
       MIKUPAN_GPU_BLEND_NORMAL, MIKUPAN_GPU_BLEND_ADDITIVE, MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD,
       SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, FS_HALL_BLUR_PAIR,
       VS_SPRITE, SCE_GXM_COLOR_MASK_ALL };
constexpr unsigned kMaxBuffers=2,kMaxVaos=2,kMaxTextures=5;
unsigned g_bound_vao=1, g_bound_tex[1], g_target=1, MIKUPAN_GPU_TARGET_SCENE=1;
unsigned g_target_color_id=1,g_scene_color_id=1;
int g_ctx,g_seq_indices=1,g_current_shader,g_shader_override=-1,g_sampler_nearest_override;
bool g_skip_draw,g_pass_failed,g_scissor_enabled,g_in_scene=true;
int g_viewport[]={0,0,791,448},g_logical_scene_w=791,g_logical_scene_h=448;
struct { bool used=true; int pipeline_type; unsigned num_buffers=1,buffers[1]={1}; } g_vaos[2];
struct { bool used=true,is_streaming=true; unsigned size; } g_buffers[2];
struct { bool used=true,is_render_target=true,is_tiled=true,is_r8=false; int width=960,height=544; } g_textures[5];
struct { int uFlags2[4]={0,0,0,5},uPadFlags[3]; float uParams1[2]; } g_uniforms;
struct {
    bool depth_write,blend_enabled=true,fill_line,depth_test;
    int fixed_alpha=-1,color_mask=SCE_GXM_COLOR_MASK_ALL,depth_func,blend_mode_low;
} g_state;
using SceGxmVertexProgram=int;
using SceGxmFragmentProgram=int;
constexpr unsigned MIKUPAN_HALL_SKIP_BLURPAIR=512;
int g_scene_w=960, g_scene_h=544;
unsigned MikuPan_VitaFinderSkipMask;
struct { int tex0_unit=0,tex1_unit=1; } g_fs_params[FS_HALL_BLUR_PAIR+1];
struct Pipeline {
    struct { unsigned current; int *vp,*fp; void *base; } hall;
    Temporal::Pair pair;
    bool history_failed=false;
    unsigned count=0,hblur_hits=0;
    bool queue=false,copy=false;
} g_pipeline;
uint32_t g_frame_index=41;
enum Case {
    HallOnly, Skip, Cropped, WrongMode, NoRing, NoSampler, DrawError, UnreceiptedCopy,
    SameTexture, ZeroCorner, BadUV, Full, Prologue, StalePrevious, ReplacedCurrent,
    WrongFrame, WrongCopy, Threshold, AboveOne, NotFinite, OffCentre, AboveThreshold,
    BelowOne, Zero, Tinted, BadW, MixedWeights, Alias, StaleCurrent, ReplacedPrevious
};
Case scenario;
Temporal::Surface BlurSurface(unsigned id) {
    return {id,scenario==Alias ? 128u : id*64u,64,id};
}
void ApplyViewportAndClip() {}
void *g_buffer_data[2];
float ring[48];
void *AllocRing(unsigned,int) { return scenario==NoRing ? nullptr : ring; }
void CopyToGpuMemory(void *d,void *s,unsigned n) { memcpy(d,s,n); }
int *GetOrCreateFragmentProgram(int fs,int,int blend,int,int,bool) {
    assert(fs==FS_HALL_BLUR_PAIR && !blend);
    return &g_ctx;
}
bool BindSamplerSlot(unsigned slot,unsigned id,bool point) {
    assert(id==slot+2 && point==(slot!=1) && !g_sampler_nearest_override);
    return scenario!=NoSampler;
}
int sceGxmSetVertexStream(int,int,void*) { return 0; }
void sceGxmSetVertexProgram(int,int*) {}
void sceGxmSetFragmentProgram(int,int*) {}
int DrawGxm(int,int,int,int count) { assert(count==4); return scenario==DrawError; }
void InvalidateDrawCache() {}
void MarkTextureWritten(unsigned) {}
bool PipelineMarkers() { return true; }
#include "hall_draw.inc"
void test() {
    for (bool copied : {false,true}) for (int i=copied ? Full : HallOnly; i<=ReplacedPrevious; ++i) {
        scenario=Case(i);
        g_pipeline=Pipeline{};
        MikuPan_VitaFinderSkipMask=scenario==Skip ? MIKUPAN_HALL_SKIP_BLURPAIR : 0;
        const bool deferred=DeferHallBase(2,&g_ctx,&g_ctx,ring);
        assert(deferred==(scenario!=Skip));
        float prev[72]={};
        for (int j=0;j<6;j++) {
            const int c=std::array{0,1,2,2,1,3}[j];
            auto *p=prev+12*j;
            p[0]=c&1; p[1]=c>>1;
            p[4]=p[5]=p[6]=p[11]=1;
            p[7]=57.f/128;
            p[8]=c&1 ? 1.003f : -1.001f; p[9]=c&2 ? -1.004f : 1.002f;
        }
        g_bound_tex[0]=scenario==SameTexture ? 2 : 3; g_buffer_data[1]=prev;
        g_vaos[1].pipeline_type=UV4_COLOUR4_POSITION4; g_buffers[1].size=288;
        g_state.blend_mode_low=MIKUPAN_GPU_BLEND_NORMAL; g_current_shader=HEAT_HAZE_SHADER;
        g_uniforms.uFlags2[3]=scenario==WrongMode ? 4 : 5;
        if (scenario==Cropped) prev[8]=0;
        if (scenario==UnreceiptedCopy) g_pipeline.copy=true;
        if (scenario==ZeroCorner) prev[7]=0;
        if (scenario==BadUV) prev[12]=.99f;
        if (scenario>=Full) {
            g_pipeline.copy=copied;
            g_pipeline.pair={BlurSurface(2),BlurSurface(3),g_frame_index,copied};
            for (int j=0;j<6;++j) {
                auto p=prev+j*12;
                p[8]=p[0] ? 1 : -1; p[9]=p[1] ? -1 : 1;
                if (scenario==Full) p[7]=1;
                if (scenario==Threshold) p[7]=.004f;
                if (scenario==AboveOne) p[7]=std::nextafter(1.f,2.f);
                if (scenario==NotFinite) p[7]=NAN;
                if (scenario==OffCentre && !p[0]) p[8]=-1.001f; // Hall coverage, off centre
                if (scenario==AboveThreshold) p[7]=std::nextafter(.004f,1.f);
                if (scenario==BelowOne) p[7]=std::nextafter(1.f,0.f);
                if (scenario==Zero) p[7]=0;
            }
            if (scenario==StalePrevious) ++g_pipeline.pair.previous.serial;
            if (scenario==ReplacedCurrent) ++g_pipeline.pair.current.address;
            if (scenario==WrongFrame) ++g_pipeline.pair.frame;
            if (scenario==WrongCopy) g_pipeline.pair.copied=!copied;
            if (scenario==Tinted) prev[5]=.99f;
            if (scenario==BadW) prev[71]=.99f;
            if (scenario==MixedWeights) prev[7]=.5f;
            if (scenario==StaleCurrent) ++g_pipeline.pair.current.serial;
            if (scenario==ReplacedPrevious) ++g_pipeline.pair.previous.address;
        }
        const bool hit=scenario==HallOnly || scenario==Full || scenario==Prologue
                       || scenario==AboveThreshold || scenario==BelowOne;
        assert(TryHall(GL_TRIANGLES,0,6)==hit);
        assert(!g_pipeline.count && g_pipeline.hblur_hits==hit);
        if (!hit) {
            assert(g_pipeline.hall.current==(deferred ? 2u : 0u));
            continue;
        }
        assert(!g_pipeline.hall.current && !g_pipeline.pair.current.id);
        assert(g_pipeline.copy==(scenario>=Full && copied));
        assert(!TryHall(GL_TRIANGLES,0,6) && g_pipeline.hblur_hits==1);
        for (int j=0;j<4;++j) {
            const float *p=prev+(j==3 ? 5 : j)*12, *d=ring+j*12;
            assert(d[2]==p[0] && d[3]==p[1] && d[7]==p[7] && d[8]==p[8] && d[9]==p[9]);
            assert(d[0]==(p[8]+1)*.5f && d[1]==(1-p[9])*.5f);
        }
    }
}
}
#include <random>

namespace SparseHud
{
constexpr int g_scene_w=960, g_scene_h=544;
constexpr int kMaxTextures=258, MIKUPAN_GPU_TARGET_SCENE=1, UV4_COLOUR4_POSITION4=2;
constexpr int SCE_GXM_PRIMITIVE_TRIANGLES=3, SCE_GXM_INDEX_FORMAT_U16=4;
using GxmVsId=int;
struct TextureEntry {
    bool used, is_r8, is_render_target, static_rgba, is_cdram, has_cutout, has_semi_alpha;
    int width, height, *rt;
    unsigned last_used_frame, byte_stride;
    void *data;
    Alpha::Grid alpha;
} g_textures[kMaxTextures];
struct VaoEntry { unsigned buffers[1]; int pipeline_type; };
struct { bool is_streaming; size_t size; } g_buffers[1];
struct { void *streams[1]; } g_dc;
struct { bool fill_line; } g_state;
struct { int texture_uploads; } g_stats, g_perf;
struct {
    struct { unsigned id; Hud::Grid grid; } hud[256];
    uint64_t hud_px_saved;
} g_pipeline;
int g_ctx, g_shader_override=-1, g_target=MIKUPAN_GPU_TARGET_SCENE, g_live_textures, draws;
unsigned g_bound_tex[3], g_frame_index, g_seq_indices[24];
void *g_buffer_data[1];
bool g_trace_mark_scenes, fail_ring, fail_draw;
Hud::Vertex ring[24];
void *AllocRing(size_t bytes,int align) {
    assert(bytes<=sizeof(ring) && align==16);
    return fail_ring ? nullptr : ring;
}
bool PipelineMarkers() { return true; }
void DropMonoSampler(TextureEntry &) {}
void InvalidateGxmTextureCacheId(unsigned) {}
void MikuPan_TraceUpload(int,size_t) {}
void MarkTextureWritten(unsigned) {}
void MikuPan_GPUFlushRenderPass() {}
void TimedGxmFinish(const char *) {}
void sceGxmDestroyRenderTarget(int *) {}
void DeferFreeGpuMem(void *,bool) {}
void CopyToGpuMemory(void *dst,const void *src,size_t bytes) { memcpy(dst,src,bytes); }
int sceGxmSetVertexStream(int,int,void *data) {
    assert(data==ring || data==g_buffer_data[0]);
    return 0;
}
int DrawGxm(int prim,int format,unsigned *idx,int count,int vs) {
    assert(prim==3 && format==4 && idx==g_seq_indices && count==24 && vs==5);
    assert(g_dc.streams[0]==ring);
    ++draws;
    return fail_draw ? -1 : 0;
}
#include "hud.inc"

void test()
{
    Hud::Vertex quad[4]{};
    for (int j=0;j<4;j++) {
        auto &v=quad[j];
        v.u=j&1; v.v=j>>1; v.x=2*v.u-1; v.y=1-2*v.v; v.w=v.rgba[3]=1;
    }
    g_buffer_data[0]=quad;
    g_buffers[0]={true,sizeof(quad)};
    uint32_t pixels[128][128]{};
    for (int y=0;y<128;++y) for (int x=0;x<128;++x)
        if (!x || !y || x==127 || y==127) pixels[y][x]=UINT32_MAX;
    auto upload=[&](unsigned id) {
        auto &t=g_textures[id];
        t.used=true;
        t.width=t.height=128;
        t.byte_stride=512;
        t.data=pixels;
        UploadTextureRGBA8(id,128,128,pixels,512,false);
    };
    auto draw=[&](unsigned id) {
        g_dc.streams[0]=quad;
        g_bound_tex[0]=id;
        return DrawSparseHud({{0},UV4_COLOUR4_POSITION4},5);
    };
    upload(1);
    assert(draw(1) && g_pipeline.hud_px_saved>0);
    upload(257);
    assert(!draw(1) && draw(257));
    MikuPan_GPUReleaseTexture(1);
    assert(draw(257)); // releasing an evicted texture must preserve its replacement
    memset(pixels,255,sizeof(pixels));
    upload(257);
    assert(!draw(257));
    for (int y=1;y<127;y++) memset(&pixels[y][1],0,126*sizeof(uint32_t));
    upload(257);
    fail_ring=true;
    assert(!draw(257) && draws==3 && g_dc.streams[0]==quad);
    fail_ring=false;
    fail_draw=true;
    assert(!draw(257) && draws==4 && g_dc.streams[0]==quad);
    fail_draw=false;
    assert(draw(257) && draws==5);
    MikuPan_GPUReleaseTexture(257);
    assert(!g_bound_tex[0] && !draw(257) && draws==5);
    std::puts("sparse HUD collision, eviction, reupload, release, ring and draw failures OK");
}
}

static void localAlpha()
{
    using namespace Alpha;
    Grid tex;
    uint8_t pixels[128][128];
    memset(pixels,255,sizeof(pixels));
    auto upload=[&]{ tex.scan(128,128,[&](int x,int y){return pixels[y][x];}); };
    pixels[0][127]=0;
    upload();
    assert(tex.non_opaque_mask==128 && tex.cutout_mask==128);
    float uv[][2]={{0,0},{.125f,.125f},{.16f,.19f}};
    Bounds b;
    b.build(uv,sizeof(uv),8);
    assert(!(b.mask(128,128,false)&tex.non_opaque_mask));
    assert(b.mask(128,128,true)&tex.non_opaque_mask);
    pixels[0][127]=255;
    pixels[0][21]=254; // one texel beyond the vertex
    upload();
    assert(!tex.cutout_mask && (b.mask(128,128,false)&tex.non_opaque_mask));
    pixels[0][21]=255; upload();
    assert(!tex.non_opaque_mask);
    float tiled[][2]={{-.1f,2.1f},{.1f,2.14f},{0.f,2.15f}};
    b.build(tiled,sizeof(tiled),8);
    assert(b.mask(128,128,true)!=all && (b.mask(128,128,true)&129)==129);
    assert(!(b.mask(128,128,false)&129));
    tiled[0][0]=-.9f;
    tiled[1][0]=.1f;
    b.build(tiled,sizeof(tiled),8);
    assert((b.mask(128,128,true)&255)==255);
    for (float invalid:{-INFINITY,INFINITY,NAN}) {
        uv[0][1]=invalid;
        b.build(uv,sizeof(uv),8);
        assert(b.mask(128,128,true)==~uint64_t(0));
    }
    Indexed index;
    float islands[][2]={{2.1f,2.1f},{2.12f,2.1f},{2.1f,2.14f},
                        {-2.6f,-2.6f},{-2.65f,-2.6f},{-2.6f,-2.65f}};
    unsigned tri[]={0,1,2,3,4,5};
    auto cache=[&] { index.build(7,8,islands,sizeof(islands),8,tri,sizeof(tri)); };
    cache();
    assert(index.lookup(7,8,128,128)==all);
    index.draw_count=6;
    auto cells=index.lookup(7,8,128,128);
    assert((cells&1) && (cells&(1ull<<27)) && !(cells&(1ull<<63)));
    assert(index.lookup(7,8,32,128)==all && index.lookup(7,9,128,128)==all);
    for (unsigned id:{7u,8u}) {
        index.invalidate(id);
        assert(index.lookup(7,8,128,128)==all);
        cache();
    }
    tri[2]=6; cache();
    assert(index.lookup(7,8,128,128)==all);
    for (unsigned seed:{11u,13u,61u}) {
        std::mt19937 rng(seed);
        for (int j=0;j<17000;++j) {
            const float base=(int(rng()%16001)-8000)/1000.f;
            for (auto &point:uv) for (float &v:point) {
                v=j<8000 ? (rng()%1001)/1000.f : base+(int(rng()%2001)-1000)/(j%2 ? 1000.f : 5000.f);
            }
            const int w=1+rng()%512,h=1+rng()%512;
            b.build(uv,sizeof(uv),8);
            for (bool repeat:{true,false}) {
                uint64_t covered=b.mask(w,h,repeat);
                if (repeat && w>=64 && h>=64) {
                    const unsigned indices[]={0,1,2};
                    index.build(7,8,uv,sizeof(uv),8,indices,sizeof(indices));
                    index.draw_count=3;
                    covered &= index.lookup(7,8,w,h);
                }
                for (int k=0;k<=8;k++) for (int m=0;m<=8-k;m++) {
                    int xy[2];
                    for (int d=0;d<2;d++)
                        xy[d]=int(floorf((uv[0][d]*k+uv[1][d]*m+uv[2][d]*(8-k-m))/8*(d?h:w)-.5f));
                    for (int a=0;a<4;a++) {
                        auto wrap=[&](int i,int n) { return repeat?((i%n)+n)%n:i<0?0:i>=n?n-1:i; };
                        int x=wrap(xy[0]+(a&1),w),y=wrap(xy[1]+(a>>1),h);
                        assert(covered&(uint64_t(1)<<(x*8/w+8*(y*8/h))));
                    }
                }
            }
        }
    }
    std::puts("alpha 254, reupload, wrap, clamp and 51000 triangle footprints OK");
}

static void spots()
{
    using namespace SpotClip;
    struct Cones {
        Cone data[2];
        mutable int reads=0;
        Cone &operator[](int i) { return data[i]; }
        Cone operator[](int i) const { ++reads; return data[i]; }
    };
    struct Lights { int count=2; Cones cone; float pos[2][4],dir[2][4]; } s{};
    float mv[16]{}, point[3]{}, intens[]={.8f,1}, power[]={1}, rgb[]={1,1,1};
    mv[0]=mv[5]=mv[10]=mv[15]=1;
    Box box;
    Build(box,point,sizeof(point),12);
    for (int j=0;j<2;j++) {
        s.dir[j][2]=1;
        s.cone[j]=Prepare(s.dir[j],intens,power,rgb,rgb);
    }
    for (unsigned mask=0;mask<4;mask++) {
        s.pos[0][2]=(mask&1)?40:-40;
        s.pos[1][2]=(mask&2)?50:-50;
        s.cone.reads=0;
        assert(Mask(box,mv,s)==mask && s.cone.reads==2);
        s.cone.reads=0;
        assert(Outside(box,mv,s)==(mask==0) && s.cone.reads==((mask&2)?1:2));
    }
    s.pos[0][2]=-40;
    for (float bad:{NAN,INFINITY,-INFINITY}) {
        s.pos[1][0]=bad;
        assert(Mask(box,mv,s)==3);
        s.pos[1][0]=0;
        mv[0]=bad; assert(Mask(box,mv,s)==3); mv[0]=1;
        s.dir[1][0]=bad; assert(Mask(box,mv,s)==3); s.dir[1][0]=0;
    }
    std::puts("spot masks 00/01/10/11, different origins and nonfinite fallback OK");
}

#include <random>

// Compile the production Cg channel arithmetic as scalar C++.
static float lerp(float a,float b,float t) { return a+(b-a)*t; }
#include "hall.inc"
static void hall()
{
    int worst=0, full=0, prologue=0;
    for (int i=0;i<=128;++i) {
        const float t=i/128.f;
        int maximum=0;
        for (int a=0;a<256;++a) for (int b=0;b<256;++b) {
            // Centre sample of the reference RGBA8 copy followed by blend.
            const int copied=std::lround(255*(a/255.f));
            assert(copied==a);
            const int rgb=((128-i)*copied+i*b+64)/128;
            const int alpha=((128-i)*copied+i*255+64)/128;
            auto check=[&](float value,int reference) {
                // Check both the Cg result and the final GXP pack.f16.
                for (float sample : {value,float((_Float16)value)}) {
                    const int delta=std::abs(int(std::lround(255*sample))-reference);
                    if (delta>maximum) maximum=delta;
                }
            };
            check(blurRGB(a/255.f,b/255.f,t),rgb);
            check(blurAlpha(a/255.f,t),alpha);
        }
        assert(maximum<=1);
        if (maximum>worst) worst=maximum;
        if (i==57) prologue=maximum;
        if (i==128) full=maximum;
    }
    assert(full==0);
    std::printf("65536 RGBA8 pairs x 129 weights, RGB and alpha max delta %d/255 "
                "(57/128: %d/255, 128/128: %d/255)\n",worst,prologue,full);
}

namespace FinishTest
{
struct { unsigned gpu_finishes; uint64_t gpu_finish_ticks; } g_perf;
unsigned g_frame_index=312, g_ctx, finishes, logs, reads;
bool markers;
bool PipelineMarkers() { return markers; }
uint64_t SDL_GetPerformanceCounter() { return ++reads*1500; }
uint64_t SDL_GetPerformanceFrequency() { assert(markers); return 1000000; }
void sceGxmFinish(unsigned) { ++finishes; }
void PerfAddTicks(uint64_t &total,uint64_t t0,uint64_t t1) { total+=t1-t0; }
void MikuPan_DiagLogDeferred(const char *, unsigned frame, const char *site, double ms) {
    assert(markers && frame==312 && !strcmp(site,"photo") && ms==1.5);
    ++logs;
}
#include "finish.inc"
void test() {
    TimedGxmFinish("title",false);
    assert(!reads);
    TimedGxmFinish("idle",true);
    assert(!logs && finishes==2 && g_perf.gpu_finishes==1);
    markers=true;
    TimedGxmFinish("photo",true);
    TimedGxmFinish("photo",true);
    assert(logs==2 && finishes==4 && g_perf.gpu_finishes==3 && g_perf.gpu_finish_ticks==4500);
}
}

int main()
{
    FinishTest::test();
    hall();
    finder();
    Deferred::Tick::test();
    Deferred::test();
    HallTest::test();
    hud();
    SparseHud::test();
    temporal();
    localAlpha();
    spots();
}
