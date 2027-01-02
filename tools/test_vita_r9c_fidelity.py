#!/usr/bin/env python3
"""Off-console EU Vita caster, light and pose regressions against extracted C++."""

from pathlib import Path
import tempfile
import unittest

import test_vita_opt60_mirror as mirror
import test_vita_opt60_mirror_shadow as cadence
import test_vita_r8a_lighting as lighting
from test_vita_opt60_mirror_shadow import GRAPH, RENDER, SRC, function, section


def read(path):
    return path.read_text(encoding="utf-8")


SHADOW = read(GRAPH / "shadow.cpp")
DRAW = read(GRAPH / "gra3d.cpp")


class Fidelity(unittest.TestCase):
    run_cpp = lighting.Lighting.run_cpp

    def test_courtyard_rope_gaps(self):
        mesh = read(RENDER / "mikupan_mesh_render.cpp")
        self.run_cpp(function(mesh, "static int CourtyardRopeIndices") + r"""
int main() {
    float uv[7 * 2]{};
    const uint32_t adc = 1;
    memcpy(&uv[3 * 2 + 1], &adc, sizeof(adc));
    memcpy(&uv[4 * 2 + 1], &adc, sizeof(adc));
    uv[5 * 2 + 1] = 1.0f; // regular T, first triangle after the gap is odd
    const int expected[] = {7,8,9, 11,10,12, 11,12,13};
    for (int pass = 0; pass < 2; ++pass) {
        int indices[9]{};
        assert(CourtyardRopeIndices(indices, uv, 7, 7) == 9);
        assert(!memcmp(expected, indices, sizeof(indices)));
    }
}
""")

    def test_indexed_pond_clip_space(self):
        effect = read(SRC / "graphics/graph2d/effect_oth.cpp")
        self.run_cpp(r"""
using sceVu0FVECTOR = float[4];
struct sceGsTex0 {};
struct { sceGsTex0 tex0; } effdat[55];
int monochrome_mode, batches;
float EffectTextureWidth(int) { return 512; }
float EffectTextureHeight(int) { return 256; }
float MikuPan_ConvertScaleColor(int v) { return v / 128.f; }
int EffectClampColor(int v) { return v; }
void MikuPan_RenderWaterGrid(sceGsTex0 *, float *p, int n, const uint16_t *idx, int count, bool clip) {
    assert(n == 165 && count == 768);
    for (int i = 0; i < count; ++i) {
        assert(idx[i] < n);
        const float *v = p + 12 * idx[i];
        const int corners[] = {0, 33, 1, 33, 1, 34};
        const int id = batches * 132 + i / 6 + i / 192 + corners[i % 6];
        assert(v[8] == id && v[10] == id + 2);
        assert(v[11] == (clip ? id - 512.f : 1.f));
    }
    ++batches;
}
""" + section(effect, "struct WaterSample", "static void EffectWriteTexturedVertex") + r"""
int main() {
    sceVu0FVECTOR positions[1089]{};
    for (int i = 0; i < 1089; ++i) {
        positions[i][0] = i;
        positions[i][2] = i + 2;
        positions[i][3] = i - 512.f;
    }
    auto visible = [](int) { return true; };
    auto sample = [](int) { return WaterSample{}; };
    EffectDrawWaterGrid<33, true>(positions, 10, 10, visible, sample);
    assert(batches == 8);
    batches = 0;
    EffectDrawWaterGrid<33>(positions, 10, 10, visible, sample);
    assert(batches == 8);
}
""")

    def test_silhouette_stream(self):
        mesh = read(RENDER / "mikupan_mesh_render.cpp")
        util = read(SRC / "mikupan/mikupan_utils.cpp")
        self.run_cpp(r"""
#include <vector>
#define MIKUPAN_VITA_HARDWARE 1
#define MIKUPAN_MESH_BUFFER_CAPACITY 1024
#define MIKUPAN_PERF_SCOPE(x)
#define GET_MESH_TYPE(p) (((unsigned char *)(p))[13])
#define GET_NUM_MESH(p) ((p)[4])
#define info_log(...)
using GLsizeiptr = ptrdiff_t;
struct SGDVUMESHPOINTNUM { unsigned uiPointNum; };
struct VUVN_PRIM { short vnum, nnum; char vif_size, vtype; };
enum {SHADOW_POSITION4, GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER,
      SHADOW_SILHOUETTE_SHADER, GL_UNSIGNED_INT};
struct Pipeline {
    int vao, ibo;
    struct { int id; struct { int stride=16; } attributes[1]; } buffers[1];
} pipe_info{};
struct { int indices[1024]; float colors[1024]; } g_mesh_buffers_0x82;
Pipeline *MikuPan_GetPipelineInfo(int p) { assert(p==SHADOW_POSITION4); return &pipe_info; }
bool EnsureCharacterScratch(bool fixed) { return fixed; }
bool MikuPan_IsShadowPassActive() { return true; }
void MikuPan_FlushTexturedSpriteBatch() {}
void MikuPan_SetCurrentShaderProgram(int s) { assert(s==SHADOW_SILHOUETTE_SHADER); }
void MikuPan_SetMeshRenderStateForCurrentPass() {}
using sceVu0FVECTOR = float[4];
struct SgCOORDUNIT { sceVu0FVECTOR lwmtx[4]; } lcp[2]{};
auto &matrix = lcp[1].lwmtx;
sceVu0FVECTOR *active_transform;
int transforms, draws, uploads, local_draws;
void MikuPan_SetModelTransformMatrix(sceVu0FVECTOR *m) {
    assert(m == matrix); active_transform = m; ++local_draws;
}
void MikuPan_SetWorldSpaceModelTransform() { active_transform = nullptr; ++transforms; }
void MikuPan_BindVAO(int) {}
void MikuPan_ShadowDebugRecordCasterDraw(int,int) {}
void MikuPan_PerfDrawCall() { ++draws; }
int MikuPan_GetMeshRenderMode() { return 1; }
std::vector<float> positions, triangles;
std::vector<int> indices;
void MikuPan_StreamUploadFull(int t, int, int size, const void *p) {
    ++uploads;
    if(t==GL_ARRAY_BUFFER) positions.assign((float*)p,(float*)p+size/4);
    else indices.assign((int*)p,(int*)p+size/4);
}
void MikuPan_TimedDrawElements(int, int n, int, void*) {
    assert(n==int(indices.size()) && n%3==0);
    for(int i:indices) for(int k=0;k<4;++k) triangles.push_back(positions.at(i*4+k));
}
""" + function(SHADOW, "static bool ExpandTexturedCaster")
            + function(util, "int MikuPan_SetTriangleIndex")
            + section(mesh, "static void DrawPreparedSilhouette", "/*\n * 0x80 uses") + r"""
unsigned v[12]{}, m[10]{};
float scratch[300*4];
using SGDPROCUNITHEADER = unsigned;
unsigned *vuvnprim;
int model_buffer_size=600, sbuffer_p, local_casters;
bool MikuPan_IsShadowEnabled() { return true; }
void MikuPan_ShadowDebugRecordCasterMeshType(int) {}
unsigned *SetVUVNDataShadowModel(unsigned *p) { return p; }
float *GetPreparedShadowPositions(unsigned *, unsigned *) { return scratch; }
void CalcVertexBufferShadow(unsigned *) { abort(); }
unsigned *GetNextProcUnitHeaderPtr(unsigned *p) { return p + p[0]; }
void local_caster() {
    assert(transforms == 1 && active_transform == lcp[1].lwmtx);
    ++local_casters;
}
void MikuPan_RenderMeshType0x2(unsigned *, unsigned *, float *, bool) { local_caster(); }
void MikuPan_RenderShadowSilhouette0x80(unsigned *, unsigned *) { local_caster(); }
void MikuPan_RenderMeshType0x82(unsigned *, unsigned *) { local_caster(); }
""" + function(SHADOW, "static void ShadowModelMesh")
            + function(SHADOW, "static void DrawShadowModelPrim") + r"""
void mixed_casters(bool batch, int kind) {
    // One coordinate, a pre-transformed mesh, then two local meshes.
    unsigned p[7][12]{};
    for (int i=0; i<6; ++i) p[i][0]=12;
    p[0][1]=4; p[0][2]=1;
    auto world = reinterpret_cast<VUVN_PRIM *>(&p[1][2]);
    world->vnum=7; world->vtype=1;
    p[2][1]=1; p[2][4]=2; p[2][6]=4; p[2][7]=3;
    reinterpret_cast<VUVN_PRIM *>(&p[3][2])->vnum=7;
    for (int i : {4,5}) {
        p[i][1]=1;
        reinterpret_cast<unsigned char *>(p[i])[13]=kind;
    }
    local_casters=local_draws=transforms=0;
    MikuPan_SetShadowSilhouetteBatch(batch);
    DrawShadowModelPrim(p[0], false);
    MikuPan_SetShadowSilhouetteBatch(false);
    assert(local_casters==2 && local_draws==2 && transforms==1);
}
void packet(int id, int n=7, int tail=3, int type=0, sceVu0FVECTOR *transform=nullptr) {
    ((VUVN_PRIM*)&v[2])->vnum=n;
    ((unsigned char*)m)[13]=type;
    m[4]=2; m[6]=n-3; m[7]=tail;
    for(int k=0;k<n*4;++k) scratch[k]=id*2000+k;
    MikuPan_RenderShadowSilhouettePrepared(v,m,scratch,transform);
    memset(scratch,0,sizeof(scratch));
}
void sequence(bool batch) {
    triangles.clear();
    draws=uploads=transforms=0;
    MikuPan_SetShadowSilhouetteBatch(batch);
    for(int i=0;i<28;++i) {
        packet(i);
        if(i==5) packet(80,7,9); // invalid second strip must roll back
    }
    MikuPan_SetShadowSilhouetteBatch(false);
    assert(draws==(batch?1:28) && transforms==draws && uploads==2*draws);
    assert(triangles.size()==28*9*4);
}
int main() {
    float textured[40];
    for(int i=0;i<20;i++) textured[i]=i+1;
    assert(!ExpandTexturedCaster(textured,5,9));
    assert(ExpandTexturedCaster(textured,5,10));
    for(int i=0;i<5;i++) for(int k=0;k<4;k++) {
        assert(textured[8*i+k]==4*i+k+1);
        assert(textured[8*i+4+k]==0);
    }
    sequence(false);
    const auto reference=triangles;
    sequence(true);
    assert(triangles==reference);
    MikuPan_SetShadowSilhouetteBatch(true);
    packet(1,256); packet(2); // exact fit, then rollover
    assert(draws==2);
    packet(3,257); // drain and submit oversized packet directly
    assert(draws==4);
    packet(4); packet(5,7,3,8);
    assert(draws==5);
    MikuPan_SetShadowSilhouetteBatch(false);
    MikuPan_FlushShadowSilhouettes();
    assert(draws==6);
    MikuPan_SetShadowSilhouetteBatch(true);
    packet(6);
    packet(7,7,3,0,matrix);
    packet(8,7,3,0,matrix);
    packet(9);
    MikuPan_SetShadowSilhouetteBatch(false);
    assert(draws==9 && local_draws==1);
    for (bool batch : {false,true})
        for (int kind : {2,0x80,0x82}) mixed_casters(batch, kind);
}
""")
        dispatch = function(SHADOW, "void ShadowModelMesh")
        self.assertLess(dispatch.index("if (kind != 0) MikuPan_FlushShadowSilhouettes"),
                        dispatch.index("switch (kind)"))
        transform = function(SHADOW, "void DrawShadowModelPrim")
        self.assertLess(transform.index("MikuPan_FlushShadowSilhouettes"),
                        transform.index("MikuPan_SetModelTransformMatrix"))
        model = function(SHADOW, "void DrawShadowModel")
        self.assertLess(model.index("MikuPan_SetShadowSilhouetteBatch(true)"), model.index("if (pnum < 0)"))
        self.assertGreater(model.index("MikuPan_SetShadowSilhouetteBatch(false)"), model.rindex("DrawShadowModelPrim"))

    def test_visible_cadence_and_joint_motion(self):
        gpu = read(RENDER / "mikupan_shadow.cpp")
        fixture = cadence.SHADOW.replace("unsigned blocks;", "unsigned blocks, coordp=1;")
        self.run_cpp(cadence.COMMON + fixture + r"""
HeaderSection owner{4}, *pgirlbase=&owner;
int disp_frame_counter;
""" + section(gpu, "void MikuPan_SetShadowStrengthFromPs2Alpha(", "/*\n * Build the shadow projector")
            + function(gpu, "void MikuPan_ShadowReapplyCachedState")
            + section(gpu, "unsigned int MikuPan_GetShadowTexture(", "int MikuPan_IsShadowInspectEnabled(")
            + function(gpu, "void MikuPan_SetShadowResolution") + cadence.SHADOW_PASS
            + section(SHADOW, "static constexpr unsigned int PLAYER_SHADOW_MAX_BONES", "#endif")
            + section(SHADOW, "typedef struct\n{\n    int valid;\n    void *shadow_model;", "MIKUPAN_NAMESPACE_END")
            + section(cadence.SHADOW_TEST, "void arm()", "int main()") + r"""
int main() {
    MikuPan_SetShadowMode(MIKUPAN_SHADOW_MODE_PLAYER_SHARP);
    mode=MIKUPAN_FRAME_ADAPTIVE_60;
    a.blocks=4;
    for(auto &bone:bones) for(int i=0;i<4;i++) bone.lwmtx[i][i]=1;
    tick(true);
    for(int i=1;i<=8;i++) {
        disp_frame_counter+=2;
        ++bones[0].lwmtx[3][0];
        mikupan_hidden_game_tick=true; arm(); mikupan_hidden_game_tick=false;
        tick(i%2==0);
    }
    ++disp_frame_counter; bones[2].lwmtx[3][2]+=20; tick(true);
    ++disp_frame_counter; bones[1].lwmtx[1][1]=-1; tick(true);
    ++disp_frame_counter; bones[0].lwmtx[3][0]+=150; tick(true);
    disp_frame_counter+=2; ++bones[0].lwmtx[3][0]; tick(true);
}
""")

    def test_three_enemy_staging_and_hidden_ticks(self):
        sg = mirror.source_bytes(GRAPH / "sgsu.cpp")
        impl = mirror.between(sg, b"template<bool normals>\nstatic void SkinWeightedListsDirect",
                              b"\nextern int MikuPan_IsShadowPassActive")
        with tempfile.TemporaryDirectory() as name:
            tmp = Path(name)
            mirror.write_vn_harness(tmp, impl)
            fixture = read(tmp / "test_vn.cpp").split("int main()")[0]
        self.run_cpp(fixture.replace('#include "vn.inc"', impl.decode("latin1")) + r"""
bool uncover;
bool LoadUncoverPending() { return uncover; }
""" + function(DRAW, "static inline int Gra3dHiddenVisualTick") + r"""
int main() {
    HeaderSection models[3]{};
    SgCOORDUNIT *cp[3]{};
    sceVu0FVECTOR vertex[1], normal[1];
    vertex_buffer=vertex; normal_buffer=normal;
    setup_weighted_lists(weighted_storage_a);
    enemy_phead={1,2,3};
    enemy_prim[0]=16; enemy_prim[1]=VUPROG_SG_SHADOW; enemy_prim[3]=1;
    blocksm=2; lphead=&enemy_phead; disp_frame_counter=3;
    MikuPan_SgResetAsyncEnemyWeightedSkin();
    for(int i=0;i<3;i++) {
        cp[i]=new SgCOORDUNIT[1]{}; // exactly blocks - 1
        cp[i]->lwmtx[3][0]=float(10+i);
        models[i].blocks=2; models[i].phead=30; models[i].primitives[1]=40;
        MikuPan_SgPrepAsyncEnemyWeightedSkin(models+i,cp[i],disp_frame_counter);
    }
    assert(g_enemy_async_entry_count==3 && skin_calls==6);
    for(int i:{2,0,1,2,1,0}) {
        lcp=cp[i]; sgd_top_addr=models+i;
        CalcVertexBuffer(enemy_prim);
        MikuPan_SgEnsureVnMaterialized();
        assert(vertex[0][0]==510+i && normal[0][0]==1010+i);
        assert(g_vn_owner_bones==1);
    }
    MikuPan_SgResetAsyncEnemyWeightedSkin();
    set_weighted_bones(weighted_storage_a,1);
    MikuPan_SgPrepAsyncEnemyWeightedSkin(models,cp[0],disp_frame_counter);
    assert(!g_enemy_async_entry_count);
    set_weighted_bones(weighted_storage_a,0);
    mikupan_hidden_game_tick=true;
    assert(Gra3dHiddenVisualTick());
    uncover=true; assert(!Gra3dHiddenVisualTick());
    MikuPan_SgPrepAsyncEnemyWeightedSkin(models,cp[0],disp_frame_counter);
    assert(!g_enemy_async_entry_count && !MikuPan_SgGetVnSkinGeneration(models));
    for(auto p:cp) delete[] p;
}
""")
        draw = function(DRAW, "void gra3dDraw")
        self.assertLess(draw.index("Gra3dEnemyPrepFinish()"), draw.index("DrawEnemy(i)"))
        enemy = function(DRAW, "int DrawEnemy")
        self.assertIn("same_actor && Gra3dEnemyPrepReady(j)", enemy)
        self.assertIn("Gra3dEnemyPublishMpos(j)", enemy)

    def test_proxy_bounds(self):
        self.run_cpp(r"""
#define MIKUPAN_VITA_HARDWARE 1
struct HeaderSection { unsigned blocks; } model[]={{3},{4},{2}};
struct ANI_CTRL { unsigned *mpk_p; };
struct SgCOORDUNIT {};
unsigned hits[3]{};
unsigned *GetFileInPak(unsigned*,unsigned i) { return (unsigned*)&model[i]; }
enum { MIKUPAN_SKIP_MPK_CURSOR=32768, MikuPan_VitaFinderSkipMask=0 };
// Synthetic file resolver returns aliases, unlike a contiguous byte pack.
struct MpkCursor {
    unsigned *pack, i=0;
    explicit MpkCursor(unsigned *p):pack(p) {}
    void *next() { return GetFileInPak(pack,++i); }
};
void MikuPan_SgPrepAsyncEnemyWeightedSkin(unsigned *m,SgCOORDUNIT*,int) {
    ++hits[(HeaderSection*)m-model];
}
""" + function(DRAW, "static void Gra3dEnemyPrepWeightedSkin") + r"""
int main() {
    unsigned n=3;
    ANI_CTRL ani{&n};
    SgCOORDUNIT cp;
    Gra3dEnemyPrepWeightedSkin(&ani,(unsigned*)model,&cp,1);
    assert(hits[0]==1 && !hits[1] && hits[2]==1);
}
""")

    def test_light_selection_and_transitions(self):
        types = read(SRC / "mikupan/mikupan_types.h")
        light = lighting.LIGHT
        self.run_cpp(r"""
#include <cglm/cglm.h>
using sceVu0FVECTOR = float[4];
struct SgLIGHT {
    float direction[4],pos[4],intens,intens_b,power,btimes;
    int Enable,SEnable;
} *SgPointLight,*SgSpotLight;
int SgPointNum,SgSpotNum,MikuPan_SgLightEpoch,loadbw_flg,uploads;
bool mikupan_hidden_game_tick;
mat4 WorldView=GLM_MAT4_IDENTITY_INIT;
void MikuPan_UploadLightData() { ++uploads; }
void _NormalizeVector(float *a,float *b) { glm_vec3_normalize_to(b,a); }
#define MIKUPAN_PACKED
""" + section(types, "typedef struct MIKUPAN_PACKED", "MIKUPAN_PACKED_STRUCT_END")
            + section(light, "#define MIKUPAN_MAX_LIGHTS", "static void MikuPan_UploadLightData(")
            + section(light, "template <typename Light>", "void MikuPan_SetupAmbientLighting(")
            + function(light, "void MikuPan_SetBakedLighting")
            + section(lighting.SG, "void SgSetPointLights(", "void PushLight()") + r"""
int main() {
    SgLIGHT lights[3]{};
    lights[1].Enable=1;
    lights[2].direction[0]=3; lights[2].direction[1]=4;
    lights[2].pos[0]=7;
    WorldView[3][0]=42;
    SgSetPointLights(lights,3); SgSetSpotLights(lights,3);
    int ids[]={0,1,2};
    float dif[3][4]{}, spec[3][4]{}, power[]={10,20,30,0}, gate[]={.2f,.3f,.4f,0};
    spec[2][2]=64; dif[1][0]=255; dif[0][3]=64;
    auto bake=[&] {
        MikuPan_SetBakedLighting(0,nullptr,dif,spec,1,ids,dif,spec,power,
                                  1,ids,dif,spec,power,gate,power);
    };
    auto &d=mikupan_light_data;
    for(int bw:{0,1,0}) {
        loadbw_flg=bw; bake();
        assert(d.uPointCount[0]==3 && d.uSpotCount[0]==3 && d.uMaterialAlpha[0]==.5f);
        assert(d.uSpotPos[2][0]==49 && fabsf(d.uSpotDir[2][1]-.8f)<1e-6f);
        assert(!d.uSpotPos[1][0] && !d.uPointPos[1][0] && !d.uSpotPower[1][0]);
        assert(!d.uPointDiffuse[1][0] && !d.uSpotIntens[1][1]);
        assert((d.uPointSpecular[2][0]>0)==bool(bw));
        assert(d.uSpotSpecular[2][2]>0);
    }
    dif[0][1]=100;
    SgSetPointLights(lights,1); SgSetSpotLights(lights,1);
    bake(); bake();
    assert(d.uSpotCount[0]==1 && d.uPointCount[0]==1);
    assert(!d.uSpotPower[2][0] && !d.uPointSpecular[2][2] && !d.uSpotDir[2][1]);
    SgSetPointLights(nullptr,3); SgSetSpotLights(lights,-1);
    bake();
    assert(!SgPointNum && !SgSpotNum && !d.uPointCount[0] && !d.uSpotCount[0]);
    const int prior=uploads;
    mikupan_hidden_game_tick=true; dif[0][3]=0; bake();
    assert(MikuPan_IsCurrentMaterialFullyTransparent() && uploads==prior);
}
""")

    def test_coincident_character_lights(self):
        self.run_cpp(r"""
#include <cglm/cglm.h>
using sceVu0FVECTOR=float[4];
#define SgSqrtf sqrtf
#define Vu0CopyVector(dst,src) glm_vec4_copy(src,dst)
#define sceVu0SubVector(dst,a,b) glm_vec4_sub(a,b,dst)
#define sceVu0MulVector(dst,a,b) glm_vec4_mul(a,b,dst)
#define sceVu0ScaleVector(dst,a,s) glm_vec4_scale(a,s,dst)
#define Vu0AddVector(dst,a,b) glm_vec4_add(a,b,dst)
#define _NormalizeVector(dst,src) glm_vec3_normalize_to(src,dst)
""" + section(read(GRAPH / "light_types.h"), "typedef struct {\n\tsceVu0FVECTOR pos;", "MIKUPAN_NAMESPACE_END")
            + function(DRAW, "void TransMyLight") + r"""
int main() {
    LIGHT_PACK src{}, dst{};
    src.parallel_num=2; src.spot_num=src.point_num=1;
    src.spot[0].power=src.point[0].power=100;
    src.spot[0].diffuse[0]=src.point[0].diffuse[1]=1;
    float pos[4]{};
    TransMyLight(&dst,&src,pos);
    assert(dst.parallel_num==3);
    for(auto &p:dst.parallel) for(int j=0;j<3;j++)
        assert(p.diffuse[j]==0 && std::isfinite(p.direction[j]));
    src.point[0].pos[0]=5;
    TransMyLight(&dst,&src,pos);
    assert(dst.parallel[0].diffuse[1]==120 && dst.parallel[0].direction[0]==1);
}
""")


if __name__ == "__main__":
    unittest.main()
