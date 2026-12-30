#!/usr/bin/env python3
"""Track 10C packet, baked light and draw-boundary proofs for PZEROEU01."""

import unittest

import test_vita_opt60_room3d as room
import test_vita_r8a_lighting as lighting
from test_vita_opt60_mirror_shadow import RENDER, SRC, section


class LightCpu(unittest.TestCase):
    run_cpp = lighting.Lighting.run_cpp

    def test_exact_packet_snapshot(self):
        harness = (room.TOOLS / "opt_tests/test_sgreadlights_cache.cpp").read_text(encoding="utf-8")
        marker, = [line for line in harness.splitlines() if line.startswith("// EXTRACTED_ENGINE_CODE")]
        engine = section(lighting.SG, "static void SgReadLightsParse(", "u_int *GetNextUnpackAddr(")
        self.run_cpp(harness[:harness.index("int main()")].replace(marker, engine) + r"""
int main() {
    build_models();
    auto *model = (HeaderSection *)(g_mem + 0x100);
    float ambient[4];
    SgLIGHT i[3], p[16], s[16];
    auto read = [&] {
        reset_outputs(ambient,i,p,s);
        SgReadLights(model,nullptr,ambient,i,3,p,16,s,16);
    };
    read();
    // Every bit of each consumed vector, including unused W and NaN payloads.
    for (auto block : {0x400,0x440,0x480,0x500}) {
        auto *unit = (unsigned *)(g_mem + block);
        const int words = block==0x400 ? 4 : block==0x440 ? 8 : block==0x480 ? 16 : 12;
        for (int w=4; w<4+words; ++w) for (int bit=0; bit<32; ++bit) {
            const int before = parse_calls();
            unit[w] ^= 1u << bit;
            read();
            assert(parse_calls()==before+3);
            float a[4]; SgLIGHT ri[3]{}, rp[16]{}, rs[16]{};
            SgReadLightsParse(model,nullptr,a,ri,3,rp,16,rs,16);
            assert(!memcmp(a,ambient,sizeof(a)) && !memcmp(ri,i,sizeof(*i)));
            assert(!memcmp(rp,p,2*sizeof(*p)) && !memcmp(rs,s,sizeof(*s)));
            unit[w] ^= 1u << bit;
            read();
            assert(parse_calls()==before+9);
            read();
            assert(parse_calls()==before+9);
        }
    }
    auto *point = (unsigned *)(g_mem+0x480);
    point[0]=0; read(); assert(!s->num && p->num==2);
    point[3]=1; read(); assert(p->num==1);
    point[1]=5; read(); assert(!p->num);
    point[1]=11; point[2]=0; read(); assert(!p->num && i->diffuse[0]==200);
    model->primitives[0]=0; read(); assert(!i->num && !ambient[0]);

    // Multiple light units of one type are legal. Never reuse a truncated
    // snapshot if their combined length exceeds the fixed cache budget.
    model->primitives[0]=0x2000;
    for (int j=0; j<3; ++j) {
        auto *u=(unsigned *)(g_mem+0x2000+j*1024);
        u[0]=j==2 ? 0 : 1024; u[1]=11; u[2]=2; u[3]=16;
    }
    auto *last=(float *)(g_mem+0x2800)+4+15*12;
    for (int n=1;n<5;++n) {
        *last=float(n); read(); assert(s->num==16 && s[15].diffuse[0]==n);
    }
    model->primitives[0]=0x2800; read();
    const int before=parse_calls();
    read(); assert(parse_calls()==before && s[15].diffuse[0]==4);
    model->coordp=0; read(); assert(parse_calls()==before+16);
    SgReadLights(nullptr,model,nullptr,nullptr,3,nullptr,16,s,16);
    assert(s[15].diffuse[0]==4);
}
""")

    def test_selection_parity(self):
        body = section(lighting.SG, "#if defined(__ARM_NEON) || defined(__ARM_NEON__)\n"
                       "#define SG_SELECT_LIGHT_NEON", "\n\nvoid SgPreRenderPrim")
        self.run_cpp("#define __ARM_NEON__ 1\n#define MIKUPAN_VITA_HARDWARE 1\n" + room.NEON_PRELUDE + body
                     + room.SELECT_REFERENCE_AND_MAIN)

    def test_baked_upload_reuse(self):
        types = (SRC / "mikupan/mikupan_types.h").read_text(encoding="utf-8")
        self.run_cpp(r"""
#include <cglm/cglm.h>
using sceVu0FVECTOR = float[4];
struct SgLIGHT {
    float direction[4],pos[4],diffuse[4],intens,power;
    int Enable,SEnable;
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
            + section(lighting.LIGHT, "#define MIKUPAN_MAX_LIGHTS", "static void MikuPan_UploadLightData(")
            + section(lighting.LIGHT, "template <typename Light>", "void MikuPan_SetMaterial(") + r"""
int main() {
    LIGHT_PACK lp{};
    lp.point_num=lp.spot_num=lp.parallel_num=3;
    float eye[4]={0,0,-1}, ambient[4]={1,2,3,4};
    float colors[6][3][4]{}, scalars[4][4]{};
    int ids[2][3]={{1,2,0},{2,0,1}};
    for (int i=0;i<3;i++) {
        lp.point[i].pos[i]=i+1; lp.spot[i].pos[i]=i+5;
        lp.parallel[i].direction[i]=lp.spot[i].direction[i]=1;
        for (auto &c:colors) c[i][0]=42;
    }
    MikuPan_SetupAmbientLighting(&lp,eye);
    int par=3, point=1, spot=1;
    bool partial=false;
    auto bake=[&] {
        MikuPan_SetBakedLighting(par,ambient,colors[0],colors[1],
            point,ids[0],colors[2],colors[3],scalars[0],
            spot,ids[1],colors[4],colors[5],scalars[1],scalars[2],partial?nullptr:scalars[3]);
    };
    auto &d=mikupan_light_data;
    auto verify=[&] {
        int n=uploads; bake(); assert(uploads==n+1);
        auto snapshot=d;
        bake(); assert(uploads==n+1 && !memcmp(&d,&snapshot,sizeof(d)));
        // Force a cold view and all conversions to check partial updates.
        MikuPan_InvalidateLightView(); g_baked.parallel=-1; bake();
        assert(uploads==n+2 && !memcmp(&d,&snapshot,sizeof(d)));
    };
    verify();
    for (float &f:ambient) { f+=10; verify(); }
    for (int c=0;c<6;++c) for (int i=0;i<3;++i) {
        for (int j=0;j<3;++j) { colors[c][i][j]+=1; verify(); }
        colors[c][i][3]=33;
        if (c<2 && i==0) verify();
        else { int n=uploads; bake(); assert(uploads==n); }
    }
    for (auto &v:scalars) for (int i=0;i<3;++i) { v[i]+=4; verify(); }
    scalars[1][0]=-0.f; verify(); scalars[1][0]=0.f; verify();
    for (unsigned nan:{0x7fc00003u,0x7fc01003u}) { memcpy(&scalars[3][0],&nan,4); verify(); }
    for (auto &v:ids) for (int &i:v) { i=(i+1)%3; verify(); }
    loadbw_flg=1; verify(); loadbw_flg=0; verify();
    lp.parallel[0].direction[1]=1; MikuPan_OnSgSetInfiniteLights(eye,lp.parallel,3); verify();
    WorldView[3][2]=-19; MikuPan_InvalidateLightView(); verify();
    lp.point[0].SEnable=1; MikuPan_OnSgSetPointLights(lp.point,3); verify();
    MikuPan_OnSgSetSpotLights(lp.spot,1); verify();
    ambient[2]+=17; verify();
    assert(d.uSpotCount[0]==1 && !d.uSpotPower[2][0]);
    ids[1][0]=-1; verify();
    ambient[0]+=9; verify(); assert(!d.uSpotCount[0]);
    ids[1][0]=0; verify();
    for (int n:{0,1,3}) { par=n; point=spot=n; verify(); }
    partial=true; bake(); partial=false; verify();
    par=0; verify();
    int n=uploads; mikupan_hidden_game_tick=true; colors[0][0][3]=0; bake();
    assert(uploads==n && MikuPan_IsCurrentMaterialFullyTransparent());
    mikupan_hidden_game_tick=false; verify(); assert(!d.uMaterialAlpha[0]);
    lp.parallel_num=0; MikuPan_SetupAmbientLighting(&lp,eye); verify();
    for (auto &dir:d.uParDir) for (float f:dir) assert(!f);
}
""")

    def test_room_and_character_boundaries(self):
        mesh = (RENDER / "mikupan_mesh_render.cpp").read_text(encoding="utf-8")
        # Exercise the production scans, stopping before cache allocation.
        self.run_cpp(r"""
#define MIKUPAN_VITA_HARDWARE 1
#define MIKUPAN_VITA_EXTEND_PRESET_RUNS 1
#define MIKUPAN_ROOM_RUN_MAX 8
#define MIKUPAN_CHARACTER_RUN_MAX 8
#define MIKUPAN_MESH_BUFFER_CAPACITY 20480
#define GET_MESH_TYPE(p) ((p)->VUMeshDesc.MeshType.type)
constexpr int kCharacterRunLimit=2048;
using MikuPan_PipelineType=int;
struct SGDPROCUNITHEADER {
    int pNext, iCategory, index;
    struct { struct { unsigned char TEX,type,pad[2]; } MeshType; } VUMeshDesc;
};
struct SGDVUMESHDATA_PRESET { int sOffsetToPrim; };
struct SGDVUVNDATA_PRESET { float avt2[6]; };
struct VUVN_PRIM { short vnum, nnum; char size,vtype; };
struct MikuPan_MeshCacheEntry {};
namespace MikuPanBake { constexpr unsigned kNoTexture=99,kSlotMarker=88; }
bool receiver, debug;
bool MikuPan_IsShadowReceiverPassActive(){return receiver;}
bool MikuPan_IsShadowPassActive(){return false;}
bool MikuPan_IsNormalsRendering(){return debug;}
bool MikuPan_IsWireframeRendering(){return false;}
bool MikuPan_IsMesh0x32Rendering(){return true;}
bool MikuPan_IsMesh0x12Rendering(){return true;}
bool MikuPan_BakedTexture_CanBatchMesh(const void*){return true;}
bool MikuPan_SgPostVtypeCanBatchCpu(int,int){return true;}
bool SgMaterialRepeatIsNoop(const unsigned *p,int){return p[2]==77;}
""" + section(mesh, "struct RoomNode\n", "// Reuse the normal staging buffers.")
            + section(mesh, "static inline SGDPROCUNITHEADER *NextDrawNode", "    MikuPan_DrawSourceState source;")
            + """
    if (crossed_material_out) *crossed_material_out=crossed_material;
    return count-1;
}
""" + section(mesh, "static const unsigned char *CharacterTexture", "static int CharacterVertexCount")
            + section(mesh, "u_int *MikuPan_TryCharacterRun(", "    if (count < 2 || MikuPan_IsShadowPassActive()")
            + r"""
    return count<2 ? nullptr : (unsigned *)nodes[count-1].mesh;
}
int main() {
    struct Packet { SGDPROCUNITHEADER h; unsigned words[16]; };
    Packet p[10]{};
    auto setup=[&](std::initializer_list<int> categories,int type) {
        memset(p,0,sizeof(p));
        int j=0;
        for (auto category:categories) {
            auto &a=p[j++];
            a.h.pNext=sizeof(Packet);
            a.h.iCategory=category;
            a.h.index=category==2?77:3;
            if (category==1) {
                a.h.VUMeshDesc.MeshType.TEX=1;
                a.h.VUMeshDesc.MeshType.type=type;
                a.words[0]=10;
            }
        }
    };
    bool material;
    auto room=[&] { return TryRoomRun(&p[0].h,&p[1].h,0x12,0,true,&material); };
    setup({0,1,3,0,3,2,3,1},0x12);
    assert(room()==1 && material);
    p[5].h.index=78; assert(!room());
    p[5].h.index=77; debug=true; assert(!room()); debug=false;
    p[5].h.pNext=1; assert(!room());
    setup({0,1,0,2,1},0x12);
    assert(room()==1 && material);
    p[4].h.VUMeshDesc.MeshType.TEX=0; assert(!room());
    setup({0,1,2,0,2,1},0x12); assert(!room());
    setup({0,1,3,0,3,1},0x12);
    assert(room()==1 && !material);
    receiver=true; assert(room()==1 && !material); receiver=false;
    for (int stop:{4,5,65}) {
        p[2].h.iCategory=stop; assert(!room());
        p[2].h.iCategory=3; p[4].h.iCategory=stop; assert(!room());
        p[4].h.iCategory=3;
    }
    setup({0,1,3,0,3,1},2);
    auto run=[&](bool post) {return MikuPan_TryCharacterRun((unsigned *)p,(unsigned *)(p+1),post);};
    assert(run(false)==(unsigned *)(p+5) && !run(true));
    p[2].h.iCategory=2; p[2].h.index=77;
    assert(run(false)==(unsigned *)(p+5) && !run(true));
    p[2].h.index=76; assert(!run(false));
    p[2].h.index=77; p[4].h.iCategory=5; assert(!run(false));
    p[4].h.iCategory=3; p[5].words[6]=1; assert(!run(false));
    setup({0,3,1,3,0,1},2);
    assert(MikuPan_TryCharacterRun((unsigned *)p,(unsigned *)(p+2),false)==(unsigned *)(p+5));
    assert(!MikuPan_TryCharacterRun((unsigned *)p,(unsigned *)(p+2),true));
}
""")


if __name__ == "__main__":
    unittest.main()
