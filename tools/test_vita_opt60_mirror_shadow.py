#!/usr/bin/env python3
"""Exercise the Vita mirror and player shadow caches against production C++."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


SRC = Path(__file__).resolve().parents[1] / "engine/MikuPan/src"
RENDER = SRC / "mikupan/rendering"
GRAPH = SRC / "graphics/graph3d"


def section(src, start, end):
    first = src.index(start)
    return src[first:src.index(end, first)]


def function(src, name):
    first = src.index(name + "(")
    return src[first:src.index("\n}", first) + 2] + "\n"


COMMON = r"""
#include <cassert>
#include <climits>
#include <initializer_list>
#include <cstring>
#include <math.h>
enum { MIKUPAN_FRAME_ADAPTIVE_60 = 2, GL_TEXTURE0 = 0, GL_TEXTURE1 = 1 };
struct { struct { int frame_rate_mode; } renderer; } mikupan_configuration;
int &mode = mikupan_configuration.renderer.frame_rate_mode;
int slot, bound;
void MikuPan_ActiveTextureCached(int s) { slot = s; }
void MikuPan_BindTexture2DCached(int t) { assert(slot == 1); bound = t; }
void MikuPan_GPUReleaseTexture(unsigned) {}
"""


MIRROR = r"""
constexpr int MIKUPAN_GPU_TARGET_SCENE = 1;
struct { struct { int width, height; } texture; } render_back_msaa = {{960, 544}};
bool allocate = true, scissor = true;
int render_size_updates;
int MikuPan_EnsureMirrorTexture() { g_mirror_texture_id = allocate ? 9 : 0; return allocate; }
bool MikuPan_EnableMirrorScissorFromGsBoundsForSize(int,int,int,int,int,int,int) { return scissor; }
void MikuPan_GPUSetMirrorTarget(unsigned,unsigned,int) {}
void MikuPan_GPUSetTarget(int,int) {}
void MikuPan_SetViewportCached(int,int,int,int) {}
void MikuPan_GPUFlushRenderPass() {}
void MikuPan_GPUDisableScissor() {}
void MikuPan_ResetRenderStateCache() {}
void MikuPan_ResetGLBindCache() {}
void MikuPan_SetUniform2fToAllShaders(float w, float h, const char *name) {
    assert(w == 960 && h == 544 && !strcmp(name, "uRenderSize"));
    ++render_size_updates;
}
int MikuPan_HasMirrorTexture(void);
"""


MIRROR_DRAW = r"""
struct MikuPan_DrawSourceState { int detail0; };
void MikuPan_DrawSourceGetCurrent(MikuPan_DrawSourceState *s) { s->detail0 = 2; }
int CamChangeCheck() { return 0; }
struct Camera { float p[3], i[3], roll; } view;
struct HeaderSection { int blocks; } mirror{3};
struct DrawEnv { int scissor1; } env, *pdrawenv = &env;
int renders, planes, glass, pass, blocksm;
bool full_clip;
void *sgd_top_addr, *lcp;
void CalcMirrorMatrix(Camera *) { ++planes; }
void MirrorRender(Camera *camera, int) { ++renders; CalcMirrorMatrix(camera); }
void MikuPan_EnableMirrorScissorFromGsBounds(int,int,int,int) {}
void MikuPan_ClearMirrorScissorDepth() {}
void MikuPan_DisableMirrorScissor() {}
void SetEnvironment() { assert(env.scissor1 == 7); }
void *GetCoordP(HeaderSection *hs) { return hs; }
void ClearMaterialCache(HeaderSection *) {}
void SetUpSortUnit() {}
void SetClipValue(float a,float b,float c,float d) { full_clip = a == -1 && b == 1 && c == -1 && d == 1; }
void MikuPan_SetUniform1iToAllShaders(int v, const char *name) {
    assert(!strcmp(name, "uMirrorSurfacePass")); pass = v;
}
unsigned *GetTopProcUnitHeaderPtr(HeaderSection *, int) { return nullptr; }
void MirrorPrim(unsigned *) {
    assert(full_clip && blocksm == 3 && sgd_top_addr == &mirror && lcp == &mirror);
    assert(pass == 2 && bound == 9 && slot == 0 && MikuPan_HasMirrorTexture());
    ++glass;
}
void draw(int disp_frame_counter) {
    Camera *camera = &view;
    HeaderSection *hs = &mirror;
    void *sgd_top = hs;
    int draw_xmin = 1, draw_ymin = 2, draw_xmax = 3, draw_ymax = 4;
    int bak_scissor = 7, render_func = 0, num = 1;
    env.scissor1 = blocksm = 0;
    sgd_top_addr = lcp = nullptr;
    full_clip = false;
"""


MIRROR_TEST = r"""
HeaderSection &a = mirror, b{3};
float p[3], i[3], roll;
int bounds[] = {1, 2, 3, 4};
int check(int frame, int cut = 0, int room = 2, void *model = &a,
          float *pos = p, float *interest = i) {
    return MikuPan_ShouldUpdateMirrorTextureEx(frame, model, room, cut, pos, interest,
                                               roll, bounds[0], bounds[1], bounds[2], bounds[3]);
}
void render(int frame, void *model = &a) {
    assert(MikuPan_BeginMirrorTextureUpdate(1,2,3,4));
    MikuPan_EndMirrorTextureUpdate();
    MikuPan_MarkMirrorTextureUpdated(frame, model, 2, p, i, roll, 1,2,3,4);
}
int main() {
    for (int n = 0; n < 4; ++n) { assert(check(n)); render(n); }
    mode = MIKUPAN_FRAME_ADAPTIVE_60;
#ifndef __vita__
    for (int n = 4; n < 8; ++n) { assert(check(n)); render(n); }
#else
    MikuPan_ReleaseMirrorTarget();
    for (int n = 0; n < 4; ++n) {
        assert(check(n) == (n % 2 == 0));
        draw(n);
        assert(renders == n / 2 + 1 && planes == n + 1 && glass == n + 1);
        assert(!pass && !bound && slot == 0 && render_size_updates == n + 1);
    }
    assert(check(4)); // a hidden tick after rendering frame 2 also forces refresh
    assert(check(2) && check(0) && check(3, 1) && check(3, 0, 3));
    assert(check(3, 0, 2, &b));
    assert(check(3, 0, 2, &a, nullptr) && check(3, 0, 2, &a, p, nullptr));
    for (int &v : bounds) { ++v; assert(check(3)); --v; }
    for (float *v : {p, i}) {
        for (int k = 0; k < 3; ++k) {
            v[k] = 0.01f; assert(!check(3));
            v[k] = -0.011f; assert(check(3));
            v[k] = NAN; assert(check(3));
            v[k] = 0;
        }
    }
    roll = 1e-4f; assert(!check(3));
    roll = 2e-4f; assert(check(3));
    roll = INFINITY; assert(check(3));
    render(3); roll = 0; assert(check(4));
    render(4); assert(check(4, 0, 2, &b));
    render(4, &b); assert(check(5) && !check(5, 0, 2, &b));
    render(INT_MAX); assert(check(INT_MIN));
    render(INT_MIN); assert(check(INT_MAX) && !check(INT_MIN + 1));
    render(5); g_mirror_texture_valid = 0; assert(check(6));
    render(5); MikuPan_ReleaseMirrorTarget(); assert(!g_mirror_cache_valid && check(6));
    render(5); allocate = false;
    assert(!MikuPan_BeginMirrorTextureUpdate(1,2,3,4) && !g_mirror_cache_valid && check(6));
    allocate = true; render(5); scissor = false;
    assert(!MikuPan_BeginMirrorTextureUpdate(1,2,3,4) && !MikuPan_HasMirrorTexture() && check(6));
    scissor = true; render(5); mode = 0; assert(check(6));
    assert(MikuPan_ShouldUpdateMirrorTexture(6));
#endif
}
"""


SHADOW = r"""
#define SHADOW_FBO_MAX_SIZE 2048
enum { MIKUPAN_SHADOW_MODE_OFF, MIKUPAN_SHADOW_MODE_PLAYER_FAST, MIKUPAN_SHADOW_MODE_PLAYER_SHARP };
enum { GAME_MODE_INGAME = 1, GL_FRAMEBUFFER_COMPLETE = 1 };
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = float[4][4];
struct SgCOORDUNIT { sceVu0FMATRIX matrix, lwmtx; };
struct HeaderSection { unsigned blocks; };
struct PHEAD {};
HeaderSection a{64}, b{64}, *pgirlshadow = &a;
SgCOORDUNIT bones[64], *lcp;
SgCOORDUNIT *GetCoordP(HeaderSection *) { return bones; }
PHEAD *lphead;
void *sgd_top_addr;
int blocksm;
sceVu0FVECTOR ndirection, wbbox[8], box[8], direction = {1,0,0,0};
int color[] = {0,0,0,64};
struct { int game_mode; } sys_wrk{GAME_MODE_INGAME};
struct { int movie_on; } ev_wrk;
struct { int msn_no; } ingame_wrk;
struct { int now_room; } map_wrk;
bool mikupan_hidden_game_tick;
void Vu0CopyVector(float *o, const float *v) { memcpy(o, v, sizeof(sceVu0FVECTOR)); }
void _NormalizeVector(float *o, const float *v) { Vu0CopyVector(o, v); } // unit fixtures
void Vu0LoadMatrix(sceVu0FMATRIX) {}
void Vu0ApplyVectorInline(float *o, float *v) { Vu0CopyVector(o, v); }
void sceVu0AddVector(float *,float *,float *) {}
void sceVu0ScaleVector(float *,float *,float) {}
float *MikuPan_ComputeShadowClipView(float *,float *,float *) { return nullptr; }
int g_shadow_mode, g_shadow_enabled, g_shadow_caster_deferred, g_shadow_caster_ready;
int g_shadow_fbo_size = 256, g_shadow_resize_pending, g_shadow_init, g_shadow_fbo_status;
unsigned g_shadow_fbo, g_shadow_depth, g_shadow_tex;
int g_shadow_matrix_valid;
float g_shadow_strength, g_shadow_world_clip_view[16];
bool allocation_ok = true;
int starts, draws, ends, uniforms;
unsigned MikuPan_GPUCreateTextureR8Target(int w, int h) {
    assert(w == g_shadow_fbo_size && h == w);
    return allocation_ok ? 17 : 0;
}
void info_log(const char *) {}
void MikuPan_SetUniform1iToAllShaders(int v, const char *name) {
    assert((!strcmp(name,"uShadowEnabled") && !v) || (!strcmp(name,"uShadowTex") && v == 1));
    ++uniforms;
}
void MikuPan_SetUniform1fToAllShaders(float v, const char *name) {
    assert(!strcmp(name,"uShadowStrength") && v == color[3] / 128.f);
    ++uniforms;
}
void MikuPan_SetUniformMatrix4fvToAllShaders(float *m, const char *name) {
    assert(!strcmp(name,"uShadowMatrix") && m == g_shadow_world_clip_view && m[0] == starts);
    ++uniforms;
}
void ShadowForgetPlayerCaster();
void MikuPan_SetShadowResolution(int);
"""


SHADOW_PASS = r"""
void MikuPan_ApplyShadowStrengthFromPs2Alpha(int alpha) { MikuPan_SetShadowStrengthFromPs2Alpha(alpha); }
void MikuPan_BeginShadowPass(float *) {
    MikuPan_EnsureShadowFbo();
    g_shadow_world_clip_view[0] = ++starts;
    g_shadow_matrix_valid = g_shadow_tex != 0;
}
void DrawShadowModel(HeaderSection *hs, int n) {
    assert(hs == pgirlshadow && n == -1);
    ++draws;
    lcp = bones; blocksm = 42; sgd_top_addr = hs;
}
void MikuPan_EndShadowPass() { ++ends; MikuPan_ShadowReapplyCachedState(); }
"""


SHADOW_TEST = r"""
void arm() { ShadowRememberPlayerCaster(pgirlshadow, box, direction, color); }
void tick(bool raster) {
    const int expected = starts + raster;
    bound = uniforms = 0;
    arm();
    assert(MikuPan_ShadowPlayerCasterPrePass());
    assert(starts == expected && draws == expected && ends == expected);
    assert(!lcp && !blocksm && !sgd_top_addr);
    assert(uniforms == 4 && bound == 17 && !slot);
    assert(MikuPan_ShadowCasterTake() && !MikuPan_ShadowCasterTake());
}
int main() {
    MikuPan_SetShadowMode(MIKUPAN_SHADOW_MODE_PLAYER_SHARP);
    tick(true);
    color[3] = 32;
    for (int n = 0; n < 128; ++n) tick(false);
    for (auto &bone : bones) {
        bone.lwmtx[1][2] = -0.f; // numeric equality is insufficient
        tick(true);
        tick(false);
    }
    ++box[7][3]; tick(true);
    direction[0] = 0; direction[2] = 1; tick(true);
    ++bones[0].lwmtx[3][0]; tick(true); // even gentle movements in 30 FPS
    mode = MIKUPAN_FRAME_ADAPTIVE_60;
    for (int n = 1; n <= 8; ++n) {
        mikupan_hidden_game_tick = true;
        arm();
        assert(!MikuPan_ShadowPlayerCasterPrePass());
        arm(); // hidden ticks supply poses, never a new raster sequence
        mikupan_hidden_game_tick = false;
        bones[0].lwmtx[3][0] += 2;
        tick(n % 2 == 0);
    }
    for (int k = 0; k < 3; ++k) {
        bones[0].lwmtx[3][k] -= 15; tick(true);
    }
    bones[0].lwmtx[3][0] = INFINITY; tick(true);
    bones[0].lwmtx[3][0] = 1; tick(true);
    direction[0] = 1; direction[2] = 0; tick(true);
    ++box[0][0]; tick(true);
    ++map_wrk.now_room; tick(true);
    ++ingame_wrk.msn_no; tick(true);
    pgirlshadow = &b; tick(true);
    ShadowForgetPlayerCaster(); tick(true);
    g_shadow_matrix_valid = 0; tick(true);
    MikuPan_SetShadowResolution(128); assert(!MikuPan_GetShadowMatrix()); tick(true);
    MikuPan_SetShadowMode(MIKUPAN_SHADOW_MODE_OFF);
    uniforms = 0; MikuPan_ShadowReapplyCachedState(); assert(!uniforms);
    MikuPan_SetShadowMode(MIKUPAN_SHADOW_MODE_PLAYER_SHARP); tick(true);
    MikuPan_ReleaseShadowResources();
    assert(!MikuPan_GetShadowTexture() && !MikuPan_GetShadowMatrix());
    allocation_ok = false; arm();
    assert(!MikuPan_ShadowPlayerCasterPrePass() && !MikuPan_ShadowCasterTake());
    allocation_ok = true; tick(true);
    mode = 0;
    b.blocks = 65; tick(true); tick(true); // never read past the fixed snapshot
    b.blocks = 0; arm(); assert(!MikuPan_ShadowPlayerCasterPrePass());
}
"""


class MirrorShadowTests(unittest.TestCase):
    def run_cpp(self, code, vita=True):
        with tempfile.TemporaryDirectory(prefix="opt60-cadence-") as tmp:
            src = Path(tmp) / "test.cpp"
            exe = Path(tmp) / "test"
            src.write_text(COMMON + code, encoding="utf-8")
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=c++17", "-O2", "-fno-fast-math", "-UNDEBUG"]
            if vita:
                cmd.append("-D__vita__=1")
            if os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
                        "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            subprocess.run(cmd + [str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], cwd=tmp, check=True)

    def test_mirror(self):
        src = (RENDER / "mikupan_renderer.cpp").read_text(encoding="utf-8")
        mirror = (GRAPH / "mirror.cpp").read_text(encoding="utf-8")
        code = (section(src, "static int g_mirror_scissor_enabled", "static unsigned int g_scene_history_id")
                + MIRROR + function(src, "static void MikuPan_ReleaseMirrorTarget")
                + section(src, "int MikuPan_ShouldUpdateMirrorTexture(",
                          "void MikuPan_EnableMirrorScissorFromGsBounds(")
                + MIRROR_DRAW + section(mirror, "    MikuPan_DrawSourceState source;", "void MirrorRender(")
                + MIRROR_TEST)
        for vita in (True, False):
            with self.subTest(vita=vita):
                self.run_cpp(code, vita)

    def test_shadow(self):
        src = (GRAPH / "shadow.cpp").read_text(encoding="utf-8")
        gpu = (RENDER / "mikupan_shadow.cpp").read_text(encoding="utf-8")
        code = (SHADOW
                + section(gpu, "void MikuPan_SetShadowStrengthFromPs2Alpha(", "/*\n * Build the shadow projector")
                + function(gpu, "void MikuPan_ShadowReapplyCachedState")
                + section(gpu, "unsigned int MikuPan_GetShadowTexture(", "int MikuPan_IsShadowInspectEnabled(")
                + function(gpu, "void MikuPan_SetShadowResolution")
                + SHADOW_PASS
                + section(src, "static constexpr unsigned int PLAYER_SHADOW_MAX_BONES", "#endif")
                + section(src, "typedef struct\n{\n    int valid;\n    void *shadow_model;", "MIKUPAN_NAMESPACE_END")
                + SHADOW_TEST)
        self.run_cpp(code)


if __name__ == "__main__":
    unittest.main()
