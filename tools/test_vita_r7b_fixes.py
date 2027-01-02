#!/usr/bin/env python3
"""Exercise the EU Vita gameplay and rendering paths with host-side SDK stubs."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

import test_vita_opt60_mirror_shadow as cadence
from test_vita_opt60_mirror_shadow import function, section


ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"
GRAPH = SRC / "graphics/graph3d"
RENDER = SRC / "mikupan/rendering"
DEPS = Path(os.environ.get("FFV_DEPS_DIR", Path.home() / "vita-j0/fatal-frame/deps"))


def read(path):
    return path.read_text(encoding="utf-8")


PRELUDE = r"""
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <math.h>
#define __vita__ 1
#define MIKUPAN_USE_GXM_BACKEND 1
"""


class VitaFixes(unittest.TestCase):
    def run_cpp(self, body):
        with tempfile.TemporaryDirectory(prefix="r7b-") as tmp:
            src = Path(tmp) / "check.cpp"
            exe = Path(tmp) / "check"
            src.write_text(PRELUDE + body, encoding="utf-8")
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=gnu++20", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                    "-I", str(DEPS / "cglm/include")]
            if os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
                        "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            subprocess.run(cmd + [str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_search_and_furniture(self):
        src = read(GRAPH / "gra3d.cpp")
        self.run_cpp(r"""
using sceVu0FVECTOR = float[4];
struct alignas(16) SgCOORDUNIT { float matrix[4][4], lwmtx[4][4]; };
struct HeaderSection { SgCOORDUNIT cp; int blocks = 2, kind = 0; } model;
SgCOORDUNIT *GetCoordP(HeaderSection *h) { return &h->cp; }
struct { int disp_no[2]; } room_wrk{{1,2}};
unsigned *ssearch_models[15], *ssearch_models2[15], search_num, search_num2;
int disp_frame_counter = 1, disp3d_furn = 1, write_coord;
int MIKUPAN_DRAW_SOURCE_FURNITURE, m000_collision;
unsigned *door_addr_tbl[1], *furn_addr_tbl[4], *pgirlbase = (unsigned *)&model;
struct { int furn_no, room_id, id, mylight; float pos[4]; } furn_wrk[60];
struct { int acs_flg; } furn_dat[4];
struct Ctrl { int furn_id, p_num = 1, move_mode, ticks; float top[4]; };
Ctrl rope_ctrl[20], cmove_ctrl[10], mim_chodo[20];
void acsMoveRope(Ctrl *c, ...) { ++c->ticks; }
void acsChodoMove(Ctrl *c, ...) { ++c->ticks; }
void mimDispChodo(Ctrl *c, ...) { ++c->ticks; }
int Gra3dHiddenVisualTick() { return 0; }
int MikuPan_DrawSourcePush(...) { return 0; }
int GetModelKind(...) { return 0; }
int GetCurrentCameraZDir() { return 0; }
void MikuPan_DrawSourcePop(...) {}
void SetFurnitureBasis(...) {}
void Vu0CopyVector(...) {}
void SetSpeFurnLight(...) {}
void SetMyLightRoom(...) {}
void CalcFurnitureCoordinate(...) {}
void acsCalcCoordinate(...) {}
void sceVu0ApplyMatrix(...) {}
void SgSortUnitKind(...) {}
void SgSortUnit(...) {}
""" + function(src, "void AppendSearchModel") + function(src, "void DrawFurniture") + r"""
int main() {
    unsigned ids[32];
    for (int i=0; i<16; ++i) AppendSearchModel(ids+i, 1);
    for (int i=0; i<16; ++i) AppendSearchModel(ids+16+i, 2);
    assert(search_num == 15 && search_num2 == 15);
    for (int i=0; i<15; ++i)
        assert(ssearch_models[i] == ids+i && ssearch_models2[i] == ids+16+i);
    for (int j=0; j<4; ++j) {
        furn_wrk[j] = {j, 1+j%2, j};
        furn_dat[j].acs_flg = j < 2 ? 0x40 : 0xa0;
        rope_ctrl[j].furn_id = cmove_ctrl[j].furn_id = mim_chodo[j].furn_id = j;
        furn_addr_tbl[j] = pgirlbase;
    }
    furn_wrk[4].furn_no = 0xffff;
    DrawFurniture(1);
    assert(rope_ctrl[0].ticks == 1 && !rope_ctrl[1].ticks);
    assert(mim_chodo[2].ticks == 1 && !cmove_ctrl[3].ticks);
    DrawFurniture(-1);
    ++disp_frame_counter;
    DrawFurniture(2);
    DrawFurniture(-1);
    for (int j=0; j<2; ++j) {
        assert(rope_ctrl[j].ticks == 2);
        assert(cmove_ctrl[j+2].ticks == 2 && mim_chodo[j+2].ticks == 2);
    }
}
""")

    def test_enemy_pack_and_mirror_guards(self):
        src = read(GRAPH / "gra3d.cpp")
        mirror = read(GRAPH / "mirror.cpp")
        self.run_cpp(r"""
struct ANI_CTRL { unsigned *mpk_p; };
struct SgCOORDUNIT {};
unsigned models[4], resolves, preps[4];
unsigned *GetFileInPak(unsigned *, unsigned i) {
    ++resolves;
    return i%5 == 0 ? nullptr : models + i%4;
}
enum { MIKUPAN_SKIP_MPK_CURSOR=32768, MikuPan_VitaFinderSkipMask=0 };
// Synthetic file resolver returns aliases, unlike a contiguous byte pack.
struct MpkCursor {
    unsigned *pack, i=0;
    explicit MpkCursor(unsigned *p):pack(p) {}
    void *next() { return GetFileInPak(pack,++i); }
};
void MikuPan_SgPrepAsyncEnemyWeightedSkin(unsigned *m, SgCOORDUNIT *, int) {
    ++preps[m-models];
}
""" + function(src, "static void Gra3dEnemyPrepWeightedSkin") + r"""
int mirror_points, fresh, mir_reflect_flg, planes, reflections;
struct { struct { int spot_num; } mylight[1]; } room_wrk;
int CheckMirrorModel(int) { return 1; }
unsigned *GetTopProcUnitHeaderPtr(int,int) { return nullptr; }
bool PreMirrorPrim(int,unsigned *) {
    if (fresh >= 0) mirror_points = fresh;
    return fresh != -2;
}
void draw() {
    int num, sgd_top=0, camera=0, hs=0;
""" + section(mirror, "    mirror_points = 0;\n    num = CheckMirrorModel", "    clip_value[0] = 1.0f;") + r"""
    ++planes;
}
void reflect() {
""" + section(src, "    if (mir_reflect_flg != 0 ||", "    psp = &room_wrk.mylight[0].spot[0];") + r"""
    ++reflections;
}
int main() {
    for (unsigned n : {8u, 32u, 40u}) {
        resolves = 0;
        memset(preps, 0, sizeof(preps));
        ANI_CTRL ani{&n};
        Gra3dEnemyPrepWeightedSkin(&ani, models, nullptr, 1);
        assert(resolves == n-1);
        for (auto v : preps) assert(v == 1);
    }
    fresh = 4;
    draw(); reflect(); assert(planes == 1 && !reflections);
    room_wrk.mylight[0].spot_num = 1;
    reflect(); assert(reflections == 1);
    for (fresh=-2; fresh<4; ++fresh) {
        mirror_points = 4;
        draw(); reflect();
        assert(planes == 1 && reflections == 1);
    }
}
""")

    def test_shadow_owner_spin_and_publication(self):
        src = read(GRAPH / "shadow.cpp")
        gpu = read(RENDER / "mikupan_shadow.cpp")
        fixtures = cadence.SHADOW.replace("unsigned blocks;", "unsigned blocks, coordp = 1;")
        fixtures = fixtures.replace("bones[64]", "bones[2]")
        self.run_cpp(cadence.COMMON + fixtures + r"""
HeaderSection owner{3}, *pgirlbase = &owner;
int disp_frame_counter;
bool pass_ok = true, g_shadow_matrix_pending;
int MIKUPAN_GPU_TARGET_SHADOW;
int MikuPan_GPUFinishOffscreenPass(int, unsigned tex) { return pass_ok && tex; }
""" + section(gpu, "void MikuPan_SetShadowStrengthFromPs2Alpha(", "/*\n * Build the shadow projector")
            + function(gpu, "void MikuPan_ShadowReapplyCachedState")
            + section(gpu, "unsigned int MikuPan_GetShadowTexture(", "int MikuPan_IsShadowInspectEnabled(")
            + function(gpu, "void MikuPan_SetShadowResolution")
            + section(cadence.SHADOW_PASS, "void MikuPan_Apply", "void MikuPan_EndShadowPass")
            + "void MikuPan_EndShadowPass() { ++ends; g_shadow_matrix_pending = true;\n"
            + section(gpu, "#ifdef MIKUPAN_USE_GXM_BACKEND\n    g_shadow_matrix_valid", "    MikuPan_GPUSetTarget(")
            + "MikuPan_ShadowReapplyCachedState(); }\n"
            + section(src, "static constexpr unsigned int PLAYER_SHADOW_MAX_BONES", "#endif")
            + section(src, "typedef struct\n{\n    int valid;\n    void *shadow_model;", "MIKUPAN_NAMESPACE_END")
            + section(cadence.SHADOW_TEST, "void arm()", "int main()") + r"""
int main() {
    MikuPan_SetShadowMode(MIKUPAN_SHADOW_MODE_PLAYER_SHARP);
    a.blocks = 3;
    bones[0].lwmtx[0][0] = bones[0].lwmtx[2][2] = 2;
    tick(true); tick(false);
    ++bones[1].lwmtx[2][1]; tick(true);
    mode = MIKUPAN_FRAME_ADAPTIVE_60;
    ++disp_frame_counter; ++bones[0].lwmtx[3][0]; tick(false);
    ++disp_frame_counter; tick(true);
    ++disp_frame_counter; bones[0].lwmtx[0][0] = -2; tick(true);
    ++disp_frame_counter; bones[0].lwmtx[2][2] = -2; tick(true);
    disp_frame_counter += 2; ++bones[0].lwmtx[3][0]; tick(true);
    for (unsigned count : {4u, 64u, 65u}) {
        a.blocks = count;
        tick(true); tick(true);
        assert(!player_shadow_cache.valid);
    }
    a.blocks = 3;
    pgirlbase = nullptr; arm(); assert(!MikuPan_ShadowPlayerCasterPrePass());
    pgirlbase = &owner; owner.blocks = 1; arm(); assert(!MikuPan_ShadowPlayerCasterPrePass());
    owner.blocks = 3;
    pass_ok = false; arm();
    assert(!MikuPan_ShadowPlayerCasterPrePass());
    assert(!player_shadow_cache.valid && !MikuPan_ShadowCasterTake() && !MikuPan_GetShadowMatrix());
    pass_ok = true; tick(true);
}
""")

    def test_offscreen_flush_and_mirror_failure(self):
        src = read(ROOT / "vita/gpu_gxm/mikupan_gpu_gxm.cpp")
        renderer = read(RENDER / "mikupan_renderer.cpp")
        self.run_cpp(r"""
enum MikuPan_GPUTarget { MIKUPAN_GPU_TARGET_WINDOW, MIKUPAN_GPU_TARGET_SCENE,
    MIKUPAN_GPU_TARGET_MIRROR, MIKUPAN_GPU_TARGET_SHADOW, MIKUPAN_GPU_TARGET_SCREEN_COPY };
constexpr int kDispW = 960, kDispH = 544, kMaxTextures = 8;
unsigned g_scene_color_id = 1, g_scene_depth_id = 2;
int g_scene_w = kDispW, g_scene_h = kDispH, g_ctx = 1;
bool g_skip_draw, g_pass_failed, g_pass_completed;
struct { int width, height; bool is_r8; } g_textures[8];
struct { int skip_offscreen, target_switches; } g_stats;
struct { int end_scene_ticks; } g_perf;
struct TraceScene {};
struct SceGxmNotification {};
namespace dq { bool g_armed; SceGxmNotification g_arm_notif; }
void MarkTextureWritten(unsigned) {}
void InvalidateDrawCache() {}
void PerfAddTicks(...) {}
uint64_t SDL_GetPerformanceCounter() { return 0; }
void MikuPan_GPUFlushRenderPass();
void FlushFinder() {}
struct {
    bool predicted, history_failed;
    struct { void cancel() {} } temporal;
    struct { bool armed; } intent;
    struct { unsigned mode; } grid;
} g_pipeline;
int begins, ends, error;
""" + section(src, "/* Active GXM scene tracking */", "/* Wrap-around allocation cursors") + r"""
bool BeginActiveScene() {
    ++begins;
    if (error == 1 || !g_target_color_id) return false;
    g_pass_failed |= error == 2;
    g_pending_clear_color = g_pending_clear_depth = false;
    return g_in_scene = true;
}
int EndGxmScene(...) { ++ends; return error == 3 ? -1 : 0; }
static int FlushRenderPassWithTrace(TraceScene *, const SceGxmNotification * = nullptr);
""" + section(src, "static int FlushRenderPassWithTrace(TraceScene *trace, const SceGxmNotification *photo)\n{",
              "void MikuPan_GPUFlushRenderPass(void)")
            + function(src, "void MikuPan_GPUFlushRenderPass")
            + section(src, "void MikuPan_GPUSetTarget(", "void MikuPan_GPUBindTextureSlot(")
            + r"""
struct { struct { int width, height; } texture; } render_back_msaa;
unsigned g_mirror_texture_id = 3;
int g_mirror_scissor_enabled, g_mirror_texture_valid;
void MikuPan_GPUDisableScissor() {}
void MikuPan_SetViewportCached(...) {}
void MikuPan_ResetRenderStateCache() {}
void MikuPan_ResetGLBindCache() {}
""" + function(renderer, "void MikuPan_EndMirrorTextureUpdate") + r"""
int main() {
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 1);
    MikuPan_GPUFlushRenderPass();
    assert(!begins && g_pending_clear_color);
    MikuPan_GPUSetMirrorTarget(3,4,1);
    assert(!begins && g_deferred_scene_clear_color);
    MikuPan_GPUSetShadowTarget(5,128,1);
    assert(begins == 1 && ends == 1);
    MikuPan_GPUSetScreenCopyTarget(6,64,64,1);
    assert(begins == 2 && ends == 2);
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
    assert(begins == 3 && ends == 3 && g_pending_clear_color);
    MikuPan_GPUSetShadowTarget(5,128,1);
    MikuPan_GPUFlushRenderPass();
    assert(MikuPan_GPUFinishOffscreenPass(MIKUPAN_GPU_TARGET_SHADOW,5));
    assert(!MikuPan_GPUFinishOffscreenPass(MIKUPAN_GPU_TARGET_SHADOW,6));
    assert(begins == 4 && ends == 4);
    for (int rc : {0,1,2,3,0}) {
        error = rc;
        MikuPan_GPUSetMirrorTarget(3,4,1);
        MikuPan_EndMirrorTextureUpdate();
        assert(g_mirror_texture_valid == !rc);
        assert(g_target == MIKUPAN_GPU_TARGET_SCENE && g_pending_clear_color);
    }
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_WINDOW, 1);
    MikuPan_GPUFlushRenderPass();
    assert(g_pending_clear_color && !g_in_scene);
}
""")

    def test_lighting(self):
        lights = read(RENDER / "mikupan_lighting.cpp")
        setters = read(GRAPH / "sglight.cpp")
        room = read(GRAPH / "gra3d.cpp")
        types = read(SRC / "mikupan/mikupan_types.h")
        self.run_cpp(r"""
#include <cglm/cglm.h>
using sceVu0FVECTOR = float[4];
struct SgLIGHT {
    float direction[4], pos[4], intens, intens_b, power, btimes;
    int Enable, SEnable, num;
} *SgInfiniteLight, *SgPointLight, *SgSpotLight;
int SgInfiniteNum, SgPointNum, SgSpotNum, MikuPan_SgLightEpoch, loadbw_flg;
bool mikupan_hidden_game_tick;
mat4 WorldView = GLM_MAT4_IDENTITY_INIT;
void SgSetDefaultLight(...) {}
void _NormalizeVector(...) {}
void MikuPan_UploadLightData() {}
int ambient;
void SgSetAmbient(float *v) { ambient = v[0]; }
void SgPreRender(...) { assert(ambient == 42 && !SgInfiniteNum && !SgPointNum && !SgSpotNum); }
#define MIKUPAN_PACKED
""" + section(types, "typedef struct MIKUPAN_PACKED", "MIKUPAN_PACKED_STRUCT_END")
            + section(lights, "#define MIKUPAN_MAX_LIGHTS", "static void MikuPan_UploadLightData(")
            + section(lights, "template <typename Light>", "void MikuPan_SetupAmbientLighting(")
            + function(lights, "void MikuPan_SetBakedLighting")
            + section(setters, "void SgSetInfiniteLights(", "void PushLight()") + r"""
float diffuse[3][4], specular[3][4], power[4] = {10,11,12};
void bake(int count=1) {
    MikuPan_SetBakedLighting(count,nullptr,nullptr,nullptr,1,nullptr,diffuse,specular,power,
                            0,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr);
}
int main() {
    auto &data = mikupan_light_data;
    SgLIGHT lights[3]{}, plights[3]{}, slights[3]{};
    struct { float zd[4]; } camera{{0,0,-1}};
    lights[0].direction[0] = 2;
    SgSetInfiniteLights(camera.zd, lights, 1);
    lights[0].direction[0] = 0;
    bake();
    assert(data.uParDir[0][0] == 1 && data.uParHalfway[0][2] > 0.70f);
    WorldView[0][0] = -1;
    MikuPan_InvalidateLightView(); bake();
    assert(data.uParDir[0][0] == -1 && data.uParHalfway[0][0] < -0.70f);
    for (float v : {1.f,1.1f,0.9999999f,NAN,INFINITY,-INFINITY,0.5f}) {
        slights[0].intens = v;
        SgSetSpotLights(slights,1);
        assert(isfinite(slights[0].intens) && slights[0].intens_b == (v==0.5f ? 2 : 0));
    }
    SgSetPointLights(plights,3);
    for (unsigned mask=0; mask<64; ++mask) {
        int count = 0;
        for (int i=0; i<3; ++i) {
            diffuse[i][i] = mask & (1<<i) ? 128 : -0.f;
            specular[i][2-i] = mask & (8<<i) ? 16 : 0;
            diffuse[i][3] = NAN;
            if (diffuse[i][i] || specular[i][2-i]) count = i+1;
        }
        bake();
        assert(data.uPointCount[0] == count);
        for (int c=0; c<3; ++c) {
            float full = .125f, trimmed = full;
            for (int i=0; i<3; ++i) {
                float t = (i+1)*.25f, s = t*t; s *= s; s *= s;
                full += diffuse[i][c]/255.f*t + specular[i][c]/255.f*s;
                if (i<count)
                    trimmed += data.uPointDiffuse[i][c]*t + data.uPointSpecular[i][c]*s;
            }
            assert(!memcmp(&full,&trimmed,sizeof(full)));
        }
    }
    memset(diffuse,0,sizeof(diffuse)); memset(specular,0,sizeof(specular));
    bake(); assert(!data.uPointCount[0]);
    float room_ambient_light[4] = {42};
    int buf = 0;
""" + section(room, "    // Empty groups must also replace", "    cp[0].flg = 0;") + r"""
    bake(0);
    assert(!g_parallel_count && !g_raw_point_count && !g_raw_spot_count);
}
""")

    def test_camera_key(self):
        src = read(RENDER / "mikupan_camera.cpp")
        self.run_cpp(r"""
#include <cglm/cglm.h>
int multiplies, invalidations, uploads;
mat4 WorldView = GLM_MAT4_IDENTITY_INIT, projection = GLM_MAT4_IDENTITY_INIT, WorldClipView;
void MikuPan_InvalidateLightView() { ++invalidations; }
#define MIKUPAN_SET_MAT4(id,name,value) ++uploads
void multiply(mat4 a, mat4 b, mat4 out) { ++multiplies; glm_mat4_mul(a,b,out); }
#define glm_mat4_mul multiply
""" + section(src, "static mat4 g_derived_key_view;", "static void MikuPan_RecomputeAndUploadDerived(") + r"""
int main() {
    for (int n=0; n<4; ++n) {
        if (n == 2) WorldView[3][0] = 3;
        if (n == 3) projection[0][0] = 2;
        MikuPan_UpdateWorldClipView();
        MikuPan_UpdateViewDerived();
        assert(multiplies == (n ? n : 1));
        assert(invalidations == n+1 && uploads == n+1);
        assert(WorldClipView[3][0] == (n<2 ? 0 : n==2 ? 3 : 6));
    }
    WorldView[3][0] = 5;
    MikuPan_UpdateViewDerived();
    MikuPan_UpdateWorldClipView();
    assert(multiplies == 4 && WorldClipView[3][0] == 10);
}
""")

    def test_hidden_cloth_teleport(self):
        # Reuse the full panel, wrist, collision and spring fixtures. Enable
        # hidden ticks just in the accessory implementation on the host.
        fixture = read(ROOT / "tools/test_vita_cloth.cpp")
        include = '#include "graphics/motion/accessory.cpp"'
        fixture = fixture.replace(include, "bool mikupan_hidden_game_tick;\nu_int realtime_scene_flg;\n#define __vita__ 1\n"
                                  + include + "\n#undef __vita__")
        fixture = fixture.replace("        ++checks;", r"""
        std::memcpy(&initial, &state, sizeof(state));
        unsigned char mirror_mesh[sizeof(state.mesh)];
        for (int hidden : {0, 1, 2}) {
            std::memcpy(&state, &initial, sizeof(state));
            realtime_scene_flg = hidden == 2;
            mikupan_hidden_game_tick = hidden;
            inversions = 0;
            for (int i=0; i<2; ++i) {
                pose[0].lwmtx[3][0] = 2.f+i;
                acsMoveCloth(vtx, panel, pose, collision, 1.919f, 1.f, model);
            }
            if (hidden == 1 && !contacts && wrist != Shared) {
                assert(!inversions);
                assert(!memcmp(state.mesh, initial.mesh, sizeof(state.mesh)));
            }
            if (!hidden) std::memcpy(mirror_mesh, state.mesh, sizeof(state.mesh));
            if (realtime_scene_flg) assert(!std::memcmp(mirror_mesh, state.mesh, sizeof(state.mesh)));
            mikupan_hidden_game_tick = false;
            realtime_scene_flg = 0;
            pose[0].lwmtx[3][0] = 201.f;
            panel->reset_flg |= 4;
            acsMoveCloth(vtx, panel, pose, collision, 1.919f, 1.f, model);
            if (!hidden) std::memcpy(&expected, &state, sizeof(state));
            else assert(!std::memcmp(&state, &expected, sizeof(state)));
        }
        ++checks;""")
        script = read(ROOT / "tools/test_vita_cloth.sh")
        with tempfile.TemporaryDirectory(prefix="r7b-cloth-") as tmp:
            src = Path(tmp) / "teleport.cpp"
            src.write_text(fixture, encoding="utf-8")
            script = script.replace('"$root/tools/test_vita_cloth.cpp"', shlex.quote(str(src)))
            script = script.replace("$" + "{BASH_SOURCE[0]}", "$1")
            subprocess.run(["bash", "-s", str(ROOT / "tools/test_vita_cloth.sh")],
                           input=script, text=True, encoding="utf-8", check=True)


if __name__ == "__main__":
    unittest.main()
