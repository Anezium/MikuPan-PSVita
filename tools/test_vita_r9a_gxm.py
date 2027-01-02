#!/usr/bin/env python3
"""Native GXM window coverage, blend state and private QA telemetry, off console."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

import test_vita_mesh_shaders as mesh
from test_vita_photo_fade import function
from test_vita_r8b_gxm import perf_driver


SCENE = r"""
static bool g_skip_draw, g_check_scene_clear, g_scene_clear_check_pending;
static int clears, submits;
static bool fail_begin, fail_draw;
static void DrawClearQuad(bool color, bool depth) {
    assert(g_in_scene && color && depth);
    ++clears;
}
static inline bool ApplyPendingClear();
static bool BeginActiveScene() {
    if (fail_begin) return false;
    g_in_scene = true;
    ApplyPendingClear();
    return true;
}
"""

DRAW = r"""
static void FlushFinder() {}
static bool DrawSparseHud(const VaoEntry &, GxmVsId) { assert(false); return false; }
enum { GL_LINE_STRIP, GL_TRIANGLE_STRIP, GL_TRIANGLES, SCE_GXM_PRIMITIVE_LINES,
       SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, SCE_GXM_INDEX_FORMAT_U32 };
static struct { int draw_arrays_calls, total_vertices; } g_stats;
static uint16_t seq[] = {0, 1, 2, 3, 4}, *g_seq_indices = seq;
static void *AllocRing(size_t, unsigned) { return nullptr; }
static int PrimFromGL(int m) { return m == GL_TRIANGLE_STRIP ? SCE_GXM_PRIMITIVE_TRIANGLE_STRIP : m; }
static void MikuPan_SetScreenNegativeOverlayActiveForFrame(float r, float g, float b, float a) {
    float c[] = {r,g,b,a};
    memcpy(g_uniforms.uScreenNegative,c,sizeof(c));
}
static float MikuPan_GetWindowWidth() { return 960; }
static float MikuPan_GetWindowHeight() { return 544; }
constexpr float PS2_RESOLUTION_X_FLOAT = 640, PS2_RESOLUTION_Y_FLOAT = 448;
constexpr float EFFECT_SCR_SCREEN_COPY_W = 1024, EFFECT_SCR_SCREEN_COPY_H = 256;
static int DrawGxm(int prim, int format, const void *idx, unsigned n, GxmVsId vs) {
    ++submits;
    if (!clears) {
        assert(idx == seq && format == SCE_GXM_INDEX_FORMAT_U16 && n == 4);
        assert(prim == SCE_GXM_PRIMITIVE_TRIANGLE_STRIP && vs == VS_SPRITE);
        assert(gpu.fs->blend.colorFunc == SCE_GXM_BLEND_FUNC_NONE);
        assert(gpu.fs->blend.alphaFunc == SCE_GXM_BLEND_FUNC_NONE);
        assert(gpu.fs->blend.colorMask == SCE_GXM_COLOR_MASK_ALL);
        assert(gpu.depth == SCE_GXM_DEPTH_FUNC_ALWAYS && gpu.write == SCE_GXM_DEPTH_WRITE_DISABLED);
    }
    return fail_draw;
}
"""

TESTS = r"""
static void window() {
    setupPost(false);
    memcpy(windowVertices, engineQuad, sizeof(windowVertices));
    g_in_scene = false;
    g_pending_clear_color = g_pending_clear_depth = true;
    clears = submits = 0;
    InvalidateDrawCache();
}

static GxmFsId present(int mode = GL_TRIANGLE_STRIP, int first = 0, int count = 4) {
    return DrawArraysInternal(mode, first, count, nullptr);
}

static void coverage() {
    static_assert(sizeof(engineQuad) == sizeof(windowVertices));
    // Double pixel coordinates so all sample centers and edge tests are exact.
    int x[4], y[4];
    for (int i=0; i<4; ++i) {
        const float *v = engineQuad + 12*i;
        assert(v[10] == 0 && v[11] == 1);
        x[i] = int((1+v[8])*960);
        y[i] = int((1-v[9])*544);
    }
    for (int j=1; j<1088; j+=2) for (int i=1; i<1920; i+=2) {
        auto edge = [&](int a, int b) {
            return (x[b]-x[a])*(j-y[a]) - (y[b]-y[a])*(i-x[a]);
        };
        auto inside = [&](int a, int b, int c) {
            return edge(a,b)<=0 && edge(b,c)<=0 && edge(c,a)<=0;
        };
        assert(inside(0,1,2) || inside(2,1,3));
    }
    window();
    assert(present() == FS_POSTPROCESS_INVERT128 && !clears && submits == 1);
    window();
    g_uniforms.uScreenNegative[3] = 127.f/128.f;
    assert(present() == FS_POSTPROCESS_NEGATIVE && !clears);
    window();
    g_uniforms.uScreenNegative[3] = 0;
    assert(present() == FS_POSTPROCESS_FAST && !clears);
    window();
    g_uniforms.uScreenNegative[3] = 0;
    g_uniforms.uParams0[3] = 1.2f;
    assert(present() == FS_POSTPROCESS_GRADE && !clears);
    window();
    g_uniforms.uPadFlags[0] = 1;
    assert(present() == FS_POSTPROCESS && !clears);
    assert(!g_pending_clear_color && !g_pending_clear_depth && g_window_clears_saved == 5);
    assert(!g_perf.uni_fallback && !g_perf.buffer_uploads);
    window();
    g_pending_clear_color = g_pending_clear_depth = false;
    assert(present() == FS_POSTPROCESS_INVERT128 && !clears && g_window_clears_saved == 5);
    // Reset the patch cache so this actually exercises a failed patch.
    reset();
    assert(!MikuPan_InitShaders());
    window();
    fault.patch = "postprocess_invert128_f";
    assert(present() == FS_POSTPROCESS_NEGATIVE && !clears && submits == 1);
}

static void effects() {
    setup_heat(2);
    EffectScrGridTransform grid(0x80);
    float vertices[25][33][12];
    for (int j=0; j<25; ++j) for (int i=0; i<33; ++i)
        grid.write(vertices[j][i], i*20.f, j*9.f, 1728+i*20.f, 1936+j*9.f);
    assert(OpaqueHeatGrid::white(vertices,33*25));
    verify_heat("heat_pair_f", true);
    g_current_shader = SPRITE_SHADER;
    MikuPan_GPUSetRenderState2D();
    MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_ADDITIVE);
    GxmVsId vs;
    GxmFsId fs;
    VaoEntry *vao;
    assert(PrepareDrawCommon(&vs,&fs,&vao) && fs == FS_SPRITE_FAST);
    assert(gpu.fs->blend.colorDst == SCE_GXM_BLEND_FACTOR_ONE);
    for (int a=1; a<=128; ++a) {
        window();
        assert(MikuPan_TryScreenNegativeOverlay(64,64,64,196,a));
        assert(FullStrengthNegative() == (a==128));
        assert(present() == (a==128 ? FS_POSTPROCESS_INVERT128 : FS_POSTPROCESS_NEGATIVE));
    }
    char detail[512];
    MikuPan_GxmConsumePerfDetail(detail,sizeof(detail),1);
    assert(strstr(deferred,"sprf=1.0 hp=1.0") && strstr(deferred,"heat_all=1.0"));
    assert(strstr(deferred,"post=0.0/0.0/0.0/127.0/1.0/0.0"));
}

static void guards() {
    for (int k=0; k<48; ++k) {
        window();
        windowVertices[k/12][k%12] += .125f;
        assert(present() != FS_COUNT && clears == 1);
    }
    window(); present(GL_TRIANGLES); assert(clears == 1);
    window(); present(GL_TRIANGLE_STRIP,1); assert(clears == 1);
    window(); present(GL_TRIANGLE_STRIP,0,3); assert(clears == 1);
    window(); g_scissor_enabled = 1; present(); assert(clears == 1);
    window(); g_viewport[2]--; present(); assert(clears == 1);
    window(); g_state.color_mask = 14; present(); assert(clears == 1);
    window(); g_state.depth_test = 1; present(); assert(clears == 1);
    window(); g_state.cull_mode = 1; present(); assert(clears == 1);
    window(); g_state.fill_line = 1; present(); assert(clears == 1);
    window(); g_target_has_depth = true; present(); assert(clears == 1);
    window(); g_uniforms.uFlags2[1] = 1; present(); assert(clears == 1);
    window(); g_target = MIKUPAN_GPU_TARGET_SCENE; present(); assert(clears == 1);
    window(); g_seq_indices = nullptr; assert(present() == FS_COUNT && clears == 1);
    g_seq_indices = seq;
    window(); fail_begin = true;
    assert(present() == FS_COUNT && !clears && g_pending_clear_color && g_pending_clear_depth);
    fail_begin = false;
    window(); fault.fail_stream = true;
    assert(present() == FS_COUNT && clears == 1 && !submits && !g_pending_clear_color);
    fault = {};
    window(); fail_draw = true;
    assert(present() == FS_COUNT && clears == 1 && submits == 1 && !g_pending_clear_depth);
    assert(!g_window_clears_saved);
}

static void solid() {
    setupPost(true, 255);
    float rgba[] = {.25f,.5f,.75f,1.f};
    GxmVsId vs;
    GxmFsId fs;
    VaoEntry *vao;
    auto check = [&](GxmFsId expected, bool blended) {
        assert(PrepareDrawCommon(&vs, &fs, &vao, rgba) && fs == expected);
        assert((gpu.fs->blend.colorFunc != SCE_GXM_BLEND_FUNC_NONE) == blended);
        assert(gpu.fs->blend.colorMask == g_state.color_mask);
    };
    for (int mask : {15, 14, 1}) {
        g_state.color_mask = mask;
        check(FS_CLEAR, false);
        assert(gpu.fs->blend.alphaFunc == SCE_GXM_BLEND_FUNC_NONE && g_state.blend_enabled);
    }
    for (int mode : {MIKUPAN_GPU_BLEND_ADDITIVE, MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD,
                     MIKUPAN_GPU_BLEND_SUBTRACTIVE}) {
        g_state.blend_mode_low = mode;
        check(FS_CLEAR, true);
    }
    g_state.blend_mode_low = MIKUPAN_GPU_BLEND_NORMAL;
    rgba[3] = std::nextafter(1.f,0.f); check(FS_UNTEX, true);
    rgba[3] = 1.f;
    g_state.fixed_alpha = .5f; check(FS_UNTEX, true);
    g_state.fixed_alpha = -1.f;
    g_target_is_r8 = true; check(FS_UNTEX, true);
    g_target_is_r8 = false;
    g_state.color_mask = 7; // Fresh cache key.
    fault.patch = "clear_f";
    check(FS_UNTEX, true);
    assert(!g_solid_color_ready && g_state.blend_enabled);
}

static void pairs() {
    mesh(2, true);
    auto l = lighting(0,2);
    lights(l);
    auto check = [](GxmFsId want) {
        GxmVsId vs;
        GxmFsId fs;
        VaoEntry *vao;
        assert(PrepareDrawCommon(&vs, &fs, &vao) && fs == want);
    };
    g_uniforms.uFlags0[1] = 1; check(FS_MESH_OPAQUE);
    g_uniforms.uFlags0[1] = 0;
    g_spot2_ready = false; check(FS_MESH_OPAQUE_SPOT);
    g_spot2_ready = true;
    g_color_spots_ready = false; check(FS_MESH_OPAQUE_SPOT2);
    g_color_spots_ready = true;
    l.uSpotIntens[0][1] = 4097; lights(l); check(FS_MESH_OPAQUE_SPOT2);
    l.uSpotIntens[0][1] = 2; lights(l);
    MikuPan_GPUSetBlackWhiteTexel(1); check(FS_MESH_OPAQUE_SPOT2);
    MikuPan_GPUSetBlackWhiteTexel(0);
    MikuPan_GPUSetInt("uBlackWhiteMode", 1); check(FS_MESH_OPAQUE_SPOT2);
    l.uAmbient[0] = l.uAmbient[1] = l.uAmbient[2];
    for (auto &row : l.uSpotDiffuse) row[0] = row[1] = row[2];
    lights(l); check(FS_MESH_OPAQUE_SPOT2);
    g_buffer_gray_color[4] = true; check(FS_MESH_OPAQUE_SPOT2DU);
    auto &v = g_vaos[1];
    assert(StaticColorBuffer(v) == 4);
    v.pipeline_type = POSITION3_NORMAL3_UV2;
    assert(StaticColorBuffer(v) == 3);
    v.pipeline_type = MIKUPAN_PACKED_PRESET_VAO;
    assert(StaticColorBuffer(v) == 2);
    v.pipeline_type = POSITION3_NORMAL3_UV2_SOA;
    MikuPan_GPUSetInt("uBlackWhiteMode", 0);
    lights(lighting(0,2,false,true)); check(FS_MESH_OPAQUE_SPOT2SU);
    assert(g_perf.mesh_spots[2] == 9 && g_perf.specialized_pairs == 7 && g_perf.specular_pairs == 1);
    char detail[512];
    MikuPan_GxmConsumePerfDetail(detail,sizeof(detail),1);
    assert(strstr(deferred,"s2su=1.0 s2special=1.0 s2loop=1.0 s2why=1.0/1.0/1.0/1.0/1.0"));
    assert(strstr(deferred,"s2=5.0 ") && strstr(deferred,"s2du=1.0 "));
}

static void counters() {
    char text[512];
    for (auto id : {FS_UNTEX, FS_UNTEX_POSITIVE, FS_CLEAR, FS_HEAT_HAZE,
                    FS_HEAT_DEFORM_COLOR, FS_HEAT_PARTICLE_COLOR, FS_HEAT_PAIR, FS_HEAT_GHOST})
        ++g_program_draws[id];
    g_program_draws[FS_SPRITE] = 5;
    g_program_draws[FS_SPRITE_CUTOUT] = 2;
    g_window_clears_saved = 2;
    MikuPan_GxmConsumePerfDetail(text,sizeof(text),2);
    assert(strstr(text,"neg=0.00") && !strstr(text,"othd="));
    assert(strstr(deferred,"gxm programs frame=") && strstr(deferred,"wskip=1.0"));
    assert(strstr(deferred,"spr_full=2.5 spr_cut=1.0 untex=1.5 heat_all=2.5 heat=0.5/0.5/0.5"));
    assert(strstr(deferred,"hp=0.5"));
    MikuPan_GxmConsumePerfDetail(text,sizeof(text),0);
    assert(strstr(deferred,"spr_full=0.0 spr_cut=0.0 untex=0.0 heat_all=0.0"));
    assert(strstr(deferred,"wskip=0.0"));
    for (auto &n : g_program_draws) n = UINT32_MAX;
    MikuPan_GxmConsumePerfDetail(text,sizeof(text),1);
    assert(strstr(deferred,"untex=12884901885.0 heat_all=21474836475.0"));
    assert(strstr(deferred,"wskip=0.0"));
}

int main(int argc, char **argv) {
    assert(argc == 2);
    reset();
    assert(!MikuPan_InitShaders());
    const string suite = argv[1];
    if (suite == "coverage") coverage();
    else if (suite == "effects") effects();
    else if (suite == "guards") guards();
    else if (suite == "solid") solid();
    else if (suite == "pairs") pairs();
    else if (suite == "counters") counters();
    else return 2;
    reset();
}
"""


class GxmRound9(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="vita-r9a-")
        cls.addClassCleanup(temp.cleanup)
        work = Path(temp.name)
        mesh.generate(work)
        gpu = mesh.GPU.read_text(encoding="utf-8")
        driver = perf_driver(gpu).replace("static bool BeginActiveScene() { return true; }", SCENE)
        (work / "test_vita_mesh_gxm.h").write_text(driver, encoding="utf-8")
        src = mesh.ROOT / "src"
        renderer = src / "mikupan/rendering/mikupan_renderer.cpp"
        utils = (src / "mikupan/mikupan_utils.cpp").read_text(encoding="utf-8")
        compat = (src / "mikupan/gameplay/mikupan_effect_compat.cpp").read_text(encoding="utf-8")
        effects = (src / "graphics/graph2d/effect_scr.cpp").read_text(encoding="utf-8")
        frame = function(renderer.read_text(encoding="utf-8"), "MikuPan_EndFrame")
        quad = mesh.section(frame, "float quad[] = {", "};").replace("quad[]", "engineQuad[]")
        tests = (mesh.TOOLS / "test_vita_mesh_shaders.cpp").read_text(encoding="utf-8")
        cpp = work / "r9a.cpp"
        cpp.write_text("\n".join([tests[:tests.index("int main(")], DRAW, quad + "};",
                                  function(utils, "MikuPan_ConvertScaleColor"),
                                  function(compat, "MikuPan_TryScreenNegativeOverlay"),
                                  function(effects, "EffectScrClampColor"),
                                  mesh.declaration(effects, "struct EffectScrGridTransform"),
                                  function(gpu, "ApplyPendingClear"), function(gpu, "DrawArraysInternal"),
                                  TESTS]), encoding="utf-8")
        cls.exe = work / "r9a"
        cmd = shlex.split(os.environ.get("CXX", "c++"))
        cmd += ["-std=c++17", "-O1", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                "-DMIKUPAN_VITA_NATIVE_SCENE=1", "-DMIKUPAN_VITA_MESH_REFRESH=1",
                "-DMIKUPAN_VITA_PACKED_PRESETS=1", "-DMIKUPAN_PACKED_PRESET_VAO=MAX_NUMBER_OF_PIPELINES",
                "-I", str(work), "-I", str(mesh.TOOLS), "-I", str(mesh.GPU.parent)]
        # Preprocess the same production sections with profiling and QA both off.
        cls.release = subprocess.check_output(cmd + ["-E", str(cpp)], encoding="utf-8").split(
            "static void window()")[0]
        if os.environ.get("MIKUPAN_SANITIZE"):
            cmd += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all",
                    "-fno-omit-frame-pointer"]
        subprocess.run(cmd + ["-DMIKUPAN_VITA_QA=1", str(cpp), "-o", str(cls.exe)], check=True)

    def test_release(self):
        for name in ("g_program_draws", "g_clipped_spots", "ConsumeProgramCounts",
                     "g_pair_detail", "g_window_clears_saved", "spr_full="):
            self.assertNotIn(name, self.release)

    def test_full_coverage(self):
        for path in mesh.SHADERS.glob("postprocess*_f.cg"):
            self.assertNotIn("discard", path.read_text(encoding="utf-8"))
        subprocess.run([self.exe, "coverage"], check=True)

    def test_clear_guards_and_recovery(self):
        subprocess.run([self.exe, "guards"], check=True)

    def test_grid_grain_and_negative(self):
        subprocess.run([self.exe, "effects"], check=True)

    def test_solid_blend_and_fallback(self):
        subprocess.run([self.exe, "solid"], check=True)

    def test_pair_reasons(self):
        subprocess.run([self.exe, "pairs"], check=True)

    def test_private_qa_window(self):
        subprocess.run([self.exe, "counters"], check=True)


if __name__ == "__main__":
    unittest.main()
