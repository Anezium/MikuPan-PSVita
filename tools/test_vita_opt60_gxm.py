#!/usr/bin/env python3
"""Regression tests for the opt60 GXM CPU submission fast paths.

Run python3 -B -m unittest tools/test_vita_opt60_gxm.py -v. CXX selects the
compiler and MIKUPAN_SANITIZE=address,undefined enables sanitizers.
"""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent
ROOT = Path(os.environ.get("MIKUPAN_ROOT", TOOLS.parent)).resolve()
GPU = Path(os.environ.get("MIKUPAN_GPU_SOURCE", ROOT / "vita/gpu_gxm/mikupan_gpu_gxm.cpp")).resolve()
BOUNDS = GPU.parent / "gxm_spot_bounds.h"


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)].rstrip()


class VitaOpt60GxmTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="vita-opt60-gxm-")
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        cls.code = GPU.read_text(encoding="utf-8")
        cls.bounds = BOUNDS.read_text(encoding="utf-8")

    def compile_and_run(self, name, source, *, mesh_mock=False):
        cpp = self.work / (name + ".cpp")
        exe = self.work / name
        cpp.write_text(source, encoding="utf-8")
        command = shlex.split(os.environ.get("CXX", "c++"))
        command += ["-std=c++17", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                    "-I", str(GPU.parent)]
        if mesh_mock:
            command += ["-I", str(self.work), "-I", str(TOOLS)]
        else:
            command += ["-Wall", "-Wextra", "-Werror"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
                        "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
        subprocess.run(command + [str(cpp), "-o", str(exe)], cwd=self.work, check=True)
        subprocess.run([str(exe)], cwd=self.work, check=True)

    def test_uniform_word_and_matrix_helpers(self):
        matrix = section(self.code, "enum GxmMatrixTrack", "struct PackedSpots;")
        helpers = section(self.code, "typedef uint32_t __attribute__((may_alias)) GxmAliasU32;",
                          "/* There are over 90 call sites.")
        harness = r'''
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>

static uint32_t g_matrices_gen = 0;

''' + matrix + "\n\n" + helpers + r'''

static int fail(const char *what)
{
    std::fprintf(stderr, "opt60 helper failure: %s\n", what);
    return 1;
}

int main()
{
    if (!UniformNameIs("model", "model")) return fail("exact uniform name");
    if (UniformNameIs("mode", "model")) return fail("short prefix uniform name");
    if (UniformNameIs("modelX", "model")) return fail("long prefix uniform name");
    if (UniformNameIs("view", "model")) return fail("different uniform name");
    if (!UniformNameIs("uPhotoNegativeContentRect", "uPhotoNegativeContentRect"))
        return fail("long exact uniform name");

    alignas(16) float matrix_dst[16] = {};
    alignas(16) float matrix_src[16] = {};
    for (int i = 0; i < 16; ++i)
        matrix_src[i] = (float)(i + 1) * 0.25f;

    const uint32_t global0 = g_matrices_gen;
    const uint32_t model0 = g_matrix_gen[MTX_MODEL];
    CopyMatrixAndNote(matrix_dst, matrix_src, 16, MTX_MODEL);
    if (std::memcmp(matrix_dst, matrix_src, sizeof(matrix_src)) != 0)
        return fail("matrix copy bytes");
    if (g_matrices_gen != global0 + 1 || g_matrix_gen[MTX_MODEL] != model0 + 1)
        return fail("matrix generation increment");

    matrix_src[7] += 1.0f;
    const uint32_t view0 = g_matrix_gen[MTX_VIEW];
    CopyMatrixAndNote(matrix_dst, matrix_src, 16, MTX_MODEL);
    if (std::memcmp(matrix_dst, matrix_src, sizeof(matrix_src)) != 0)
        return fail("matrix recopy bytes");
    if (g_matrices_gen != global0 + 2 || g_matrix_gen[MTX_MODEL] != model0 + 2)
        return fail("matrix generation second increment");
    if (g_matrix_gen[MTX_VIEW] != view0)
        return fail("matrix generation cross-contamination");
    NoteAllMatrixWrites();
    if (g_matrices_gen != global0 + 3 || g_matrix_gen[MTX_MODEL] != model0 + 3 ||
        g_matrix_gen[MTX_VIEW] != view0 + 1)
        return fail("whole uniform block matrix invalidation");

    alignas(16) float normal_dst[12] = {};
    alignas(16) float normal_src[12] = {};
    for (int i = 0; i < 12; ++i)
        normal_src[i] = (float)i;
    normal_src[3] = normal_src[7] = normal_src[11] = 0.0f;
    CopyMatrixAndNote(normal_dst, normal_src, 12, MTX_NORMAL);
    if (std::memcmp(normal_dst, normal_src, sizeof(normal_src)) != 0)
        return fail("normal matrix words");

    alignas(16) uint32_t pair_a[8] = {};
    alignas(16) uint32_t pair_b[8] = {};
    alignas(16) uint32_t pair_src[8] = {0, 1, 2, 3, 0x80000000u, 5, 6, 0x7fc00001u};
    WordsCopyPair(pair_a, pair_b, pair_src, 8);
    if (std::memcmp(pair_a, pair_src, sizeof(pair_src)) != 0 ||
        std::memcmp(pair_b, pair_src, sizeof(pair_src)) != 0)
        return fail("paired word copy");
    if (!WordsEqual(pair_a, pair_b, 8)) return fail("matching NaN payload");
    pair_b[4] = 0;
    if (WordsEqual(pair_a, pair_b, 8)) return fail("signed zero mismatch");

    for (size_t bytes = 1; bytes <= 129; ++bytes)
    {
        uint8_t dst[160];
        uint8_t src[160];
        std::memset(dst, 0xA5, sizeof(dst));
        for (size_t i = 0; i < sizeof(src); ++i)
            src[i] = (uint8_t)((i * 37U + bytes * 11U) & 0xffU);
        CopyToGpuMemory(dst, src, bytes);
        if (std::memcmp(dst, src, bytes) != 0)
            return fail("GPU memory copy bytes");
        if (dst[bytes] != 0xA5 || dst[159] != 0xA5)
            return fail("GPU memory copy overrun");
    }

    return 0;
}
'''
        self.compile_and_run("test_opt60_uniform_helpers", harness)

    def test_spot_clip_outside(self):
        harness = r'''
#include "gxm_spot_bounds.h"

#include <cfenv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

struct TestLights
{
    int count = 0;
    SpotClip::Cone cone[2] = {};
    float pos[2][4] = {};
    float dir[2][4] = {};
};

static int fail(const char *what)
{
    std::fprintf(stderr, "SpotClip Outside failure: %s\n", what);
    return 1;
}

static void identity(float mv[16])
{
    for (int i = 0; i < 16; ++i)
        mv[i] = 0.0f;
    mv[0] = mv[5] = mv[10] = mv[15] = 1.0f;
}

static TestLights make_lights(int count, unsigned int outside_mask, float base_x = 0.0f)
{
    TestLights s;
    s.count = count;
    for (int j = 0; j < count; ++j)
    {
        s.pos[j][0] = base_x;
        s.dir[j][2] = 1.0f;
        const float intens[4] = {0.67f, 2.0f, 0.0f, 0.0f};
        const float power[4] = {1.0f, 0.0f, 0.0f, 0.0f};
        const float rgb[4] = {0.2f, 0.2f, 0.2f, 0.0f};
        s.cone[j] = SpotClip::Prepare(s.dir[j], intens, power, rgb, rgb);
        if (!s.cone[j].cos_a)
            s.cone[j] = {0.8f, 0.6f};
        if (outside_mask & (1u << (unsigned int)j))
            s.pos[j][2] = -10.0f;
    }
    return s;
}

int main()
{
    float mv[16];
    identity(mv);
    SpotClip::Box box{};
    const float bounds_positions[] = {-1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f};
    SpotClip::Build(box, bounds_positions, sizeof(bounds_positions), 12);
    if (box.stride != 12)
        return fail("bounds construction");

    for (int count = 1; count <= 2; ++count)
    {
        const unsigned int full = (1u << (unsigned int)count) - 1u;
        for (unsigned int outside = 0; outside <= full; ++outside)
        {
            const TestLights s = make_lights(count, outside);
            if (SpotClip::Outside(box, mv, s) != (outside == full))
                return fail("1/2-light full, partial, or empty all-or-nothing pruning");
        }
    }

    /* A mirrored modelView has a negative determinant.  The box at x=2 is
     * transformed to x=-2, so the lights are placed at that transformed x. */
    float mirrored[16];
    identity(mirrored);
    mirrored[0] = -1.0f;
    SpotClip::Box mirror_box{{2.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, 12};
    for (unsigned int outside = 0; outside <= 3u; ++outside)
    {
        const TestLights s = make_lights(2, outside, -2.0f);
        if (SpotClip::Outside(mirror_box, mirrored, s) != (outside == 3u))
            return fail("negative-determinant mirrored modelView Outside");
    }

    const TestLights all_out = make_lights(2, 3u);
    float nan_mv[16];
    identity(nan_mv);
    nan_mv[0] = nanf("");
    if (SpotClip::Outside(box, nan_mv, all_out))
        return fail("NaN modelView conservative fallback");
    SpotClip::Box huge{{0.0f, 0.0f, 0.0f}, {2.0e7f, 1.0f, 1.0f}, 12};
    if (SpotClip::Outside(huge, mv, all_out))
        return fail("huge-span conservative fallback");
    SpotClip::Box no_stride = box;
    no_stride.stride = 0;
    if (SpotClip::Outside(no_stride, mv, all_out))
        return fail("zero-stride conservative fallback");
    if (SpotClip::Outside(box, nullptr, all_out))
        return fail("null modelView conservative fallback");

    TestLights invalid_cone = make_lights(2, 3u);
    invalid_cone.cone[1].cos_a = 0.0f;
    if (SpotClip::Outside(box, mv, invalid_cone))
        return fail("malformed cone conservative Outside");

    TestLights short_circuit = make_lights(2, 3u);
    short_circuit.cone[1].cos_a = 0.0f;
    const uint32_t snan_bits = 0x7f800001u;
    float snan;
    memcpy(&snan, &snan_bits, sizeof(snan));
    short_circuit.pos[0][0] = snan;
    std::feclearexcept(FE_ALL_EXCEPT);
    if (SpotClip::Outside(box, mv, short_circuit))
        return fail("last non-separating cone Outside");
    if ((std::fetestexcept(FE_INVALID) & FE_INVALID) != 0)
        return fail("reverse Outside short-circuits before earlier cones");

    TestLights bad_count = make_lights(1, 1u);
    bad_count.count = 3;
    if (SpotClip::Outside(box, mv, bad_count))
        return fail("unsupported light count conservative result");
    bad_count.count = 0;
    if (SpotClip::Outside(box, mv, bad_count))
        return fail("zero light count result");

    return 0;
}
'''
        self.compile_and_run("test_opt60_spot_outside", harness)

    def test_outside_all_spots_helpers(self):
        stride = section(self.code, "static unsigned StaticPositionStride",
                         "struct PackedSpots")
        packed = section(self.code, "struct PackedSpots\n{",
                         "static bool g_buffer_gray_color")
        culling = section(self.code, "static bool OutsideAllSpots",
                          "static const PackedSpots g_no_spots;")
        harness = r'''
#include "gxm_spot_bounds.h"

#include <cstdint>
#include <cstdio>

#define MIKUPAN_VITA_PACKED_PRESETS 1

static constexpr unsigned int kMaxBuffers = 16;
static constexpr unsigned int kMaxVaos = 4;
static constexpr int POSITION3_NORMAL3_UV2 = 12;
static constexpr int POSITION3_NORMAL3_UV2_SOA = 13;
static constexpr int MIKUPAN_PACKED_PRESET_VAO = 99;
static constexpr int MIKUPAN_GPU_TARGET_WINDOW = 0;
static constexpr int MIKUPAN_GPU_TARGET_SCENE = 1;
static constexpr int MIKUPAN_GPU_TARGET_MIRROR = 2;
static constexpr int MESH_0x12_SHADER = 12;

struct VaoEntry
{
    int pipeline_type = 0;
    uint16_t buffers[4] = {};
    uint8_t num_buffers = 0;
    bool used = false;
};

struct BufferEntry
{
    bool used = false;
};

struct MikuPan_GPUUniformBlock
{
    float modelView[16];
};

static VaoEntry g_vaos[kMaxVaos] = {};
static BufferEntry g_buffers[kMaxBuffers] = {};
static unsigned int g_bound_vao = 0;
static SpotClip::Box g_spot_bounds_storage[kMaxBuffers] = {};
static SpotClip::Box *g_spot_bounds = nullptr;
static MikuPan_GPUUniformBlock g_uniforms = {};
static int g_target = MIKUPAN_GPU_TARGET_SCENE;
static int g_shader_override = -1;
static int g_current_shader = MESH_0x12_SHADER;

''' + stride + "\n\n" + packed + "\n\n" + culling + r'''

static int fail(const char *what)
{
    std::fprintf(stderr, "OutsideAllSpots helper failure: %s\n", what);
    return 1;
}

static void identity(float mv[16])
{
    for (int i = 0; i < 16; ++i)
        mv[i] = 0.0f;
    mv[0] = mv[5] = mv[10] = mv[15] = 1.0f;
}

static void fill_spots(PackedSpots &s, int count, unsigned int outside_mask)
{
    s = PackedSpots{};
    s.count = count;
    for (int j = 0; j < count; ++j)
    {
        s.dir[j][2] = 1.0f;
        const float cone_intens[4] = {0.67f, 2.0f, 0.0f, 0.0f};
        const float cone_power[4] = {1.0f, 0.0f, 0.0f, 0.0f};
        const float cone_rgb[4] = {0.2f, 0.2f, 0.2f, 0.0f};
        s.cone[j] = SpotClip::Prepare(s.dir[j], cone_intens, cone_power, cone_rgb, cone_rgb);
        if (!s.cone[j].cos_a)
            s.cone[j] = {0.8f, 0.6f};
        if (outside_mask & (1u << (unsigned int)j))
            s.pos[j][2] = -10.0f;
    }
}

static bool test_outside_all_spots()
{
    identity(g_uniforms.modelView);
    g_target = MIKUPAN_GPU_TARGET_SCENE;
    g_shader_override = -1;
    g_current_shader = MESH_0x12_SHADER;
    g_bound_vao = 1;
    VaoEntry &v = g_vaos[g_bound_vao];
    v.used = true;
    v.pipeline_type = POSITION3_NORMAL3_UV2_SOA;
    v.num_buffers = 4;
    v.buffers[0] = 1;
    v.buffers[1] = 2;
    v.buffers[2] = 3;
    v.buffers[3] = 4;
    g_buffers[1].used = true;
    g_spot_bounds = g_spot_bounds_storage;
    float positions[] = {-1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f};
    SpotClip::Build(g_spot_bounds[1], positions, sizeof(positions), 12);

    for (int count = 1; count <= 2; ++count)
    {
        const unsigned int full = (1u << (unsigned int)count) - 1u;
        for (unsigned int outside = 0; outside <= full; ++outside)
        {
            PackedSpots spots;
            fill_spots(spots, count, outside);
            const bool expected = outside == full;
            if (OutsideAllSpots(spots) != expected)
                return fail("1/2-light all-or-nothing scene culling");
            if (spots.count != count)
                return fail("culling mutates the packed spotlight set");
        }
    }

    g_target = MIKUPAN_GPU_TARGET_MIRROR;
    for (int count = 1; count <= 2; ++count)
    {
        const unsigned int full = (1u << (unsigned int)count) - 1u;
        PackedSpots spots;
        fill_spots(spots, count, full);
        if (OutsideAllSpots(spots))
            return fail("mirror target never runs scene spot culling");
        fill_spots(spots, count, 0u);
        if (OutsideAllSpots(spots))
            return fail("mirror target visibility fallback");
    }

    PackedSpots spots;
    fill_spots(spots, 2, 3u);
    g_target = MIKUPAN_GPU_TARGET_WINDOW;
    if (OutsideAllSpots(spots))
        return fail("non-scene target conservative fallback");
    g_target = MIKUPAN_GPU_TARGET_SCENE;

    spots.count = 3;
    if (OutsideAllSpots(spots))
        return fail("three-light set exceeds the Round 2 culling contract");
    spots.count = 2;

    const unsigned int saved_stride = g_spot_bounds[1].stride;
    g_spot_bounds[1].stride = 0;
    if (OutsideAllSpots(spots))
        return fail("missing bounds conservative fallback");
    g_spot_bounds[1].stride = saved_stride;

    v.pipeline_type = POSITION3_NORMAL3_UV2;
    if (OutsideAllSpots(spots))
        return fail("interleaved layout stride conservative fallback");
    v.pipeline_type = POSITION3_NORMAL3_UV2_SOA;

    g_shader_override = 0;
    if (OutsideAllSpots(spots))
        return fail("shader override conservative fallback");
    g_shader_override = -1;
    g_current_shader = 0;
    if (OutsideAllSpots(spots))
        return fail("non-static mesh shader conservative fallback");
    g_current_shader = MESH_0x12_SHADER;
    return true;
}

int main()
{
    if (!test_outside_all_spots())
        return 1;
    return 0;
}
'''
        self.compile_and_run("test_opt60_outside_all_spots", harness)

    def test_deferred_scene_clear(self):
        code = self.code
        state = section(code, "/* Active GXM scene tracking */", "/* Wrap-around allocation cursors")
        serial = section(code, "static inline void MarkTextureWritten", "/* --- Planar YUV420p")
        draw = section(code, "static uint32_t g_black_scene_serial", "enum GxmFsId")
        fresh = section(code, "static bool g_check_scene_clear", "// The photo pass can omit")
        certify = section(code, "    if (g_check_scene_clear && clear_color", "    InvalidateDrawCache();")
        begin = section(code, "static inline void ApplyPendingClear()", "static void SetUniformIfPresent")
        passes = section(code, "void MikuPan_GPUBeginRenderPass(void)", "/* Physical scene size")
        targets = section(code, "void MikuPan_GPUClearDepth(void)", "void MikuPan_GPUBindTextureSlot")
        blit = section(code, "    if (src_id == g_scene_color_id && !EnsureSceneClear())",
                       "    // A speculative copy")
        copy = section(code, "bool MikuPan_GPUCopyTexture(", "unsigned int MikuPan_GPURegisterVertexArray")
        harness = r'''
#include <cassert>
#include <cstdint>
#include <initializer_list>
enum MikuPan_GPUTarget { MIKUPAN_GPU_TARGET_WINDOW, MIKUPAN_GPU_TARGET_SCENE,
    MIKUPAN_GPU_TARGET_MIRROR, MIKUPAN_GPU_TARGET_SHADOW, MIKUPAN_GPU_TARGET_SCREEN_COPY };
using SceGxmRenderTarget = int;
using SceGxmDepthStencilSurface = int;
using SceGxmColorSurface = int;
using SceGxmSyncObject = int;
using SceGxmPrimitiveType = int;
using SceGxmIndexFormat = int;
enum GxmVsId { VS_MESH, VS_COUNT };
enum { kDispW = 960, kDispH = 544, kMaxTextures = 8,
    MIKUPAN_VITA_SECT_ROOM_3D, MIKUPAN_VITA_SECT_CHARA_3D,
    SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED = 0, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED,
    SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED };
static uint32_t g_texture_write_serial;
static unsigned g_scene_color_id = 1, g_scene_depth_id = 2;
static int g_scene_w = kDispW, g_scene_h = kDispH, g_shader_override = -1;
static bool g_skip_draw, g_window_sync_used_this_frame, g_trace_mark_scenes, g_gxm_inited = true;
static int g_ctx = 1, g_back_idx, *g_window_rt, g_disp_surfaces[1], *g_disp_syncs[1];
static int g_trace_scene_draws, g_trace_room_meshes, g_trace_char_meshes;
static struct TextureEntry {
    bool used = true, is_depth = false, is_r8 = false;
    int width = 960, height = 544, color_surf, depth_surf, *rt;
    uint32_t write_serial;
} g_textures[kMaxTextures];
static struct { int scenes_begun, begin_scene_ticks, copies_skipped, copy_reasons[1]; } g_perf;
static struct { int skip_offscreen, target_switches, copy_tex_calls; } g_stats;
static struct MikuPan_TraceFrame { int ticks; uint64_t tick1_begin, tick1_end, tick2_begin; } trace;
static MikuPan_TraceFrame *MikuPan_TraceCurrent() { return &trace; }
static uint64_t SDL_GetPerformanceCounter() { static uint64_t t; return ++t; }
static void PerfAddTicks(int, uint64_t, uint64_t) {}
static void TraceSceneBegin(uint64_t) {}
static void MikuPan_DiagLog(const char *, ...) {}
static bool MikuPan_VitaSectionIsOpen(int) { return false; }
static bool IsMeshVS(GxmVsId v) { return v == VS_MESH; }
static int sceGxmDraw(int, int, int, const void *, unsigned) { return 0; }
static int depth_load, clear_colors, clear_depths, scene_ends;
static bool color_ok = true, z_ok = true, fail_begin;
static void sceGxmDepthStencilSurfaceSetForceLoadMode(int *, int m) { depth_load = m; }
static void sceGxmDepthStencilSurfaceSetForceStoreMode(int *, int) {}
static int sceGxmBeginScene(int, int, int *, void *, void *, int *, int *, int *) { return fail_begin; }
static bool EnsureRenderTargetCreated(TextureEntry *) { return true; }
static void ApplyViewportAndClip() {}
static void InvalidateDrawCache() {}
namespace dq {
    static void SnapshotSceneViewport() {}
    static bool HasWork() { return false; }
    static void Submit() {}
}
''' + "\n".join((state, serial, draw, fresh)) + r'''
static void DrawClearQuad(bool clear_color, bool clear_depth)
{
    assert(g_in_scene);
    if (g_target == MIKUPAN_GPU_TARGET_SCENE) {
        clear_colors += clear_color;
        clear_depths += clear_depth;
    } else assert(!g_check_scene_clear);
    const int stream_rc = 0, draw_rc = DrawGxm(0, 0, nullptr, 6);
''' + certify + r'''
}
static void MikuPan_GPUFlushRenderPass()
{
    if (g_in_scene) ++scene_ends;
    g_in_scene = false;
}
struct ScopedCapture { ~ScopedCapture() {} };
static int g_copy_reason, blits;
static struct LastCopy { unsigned src, dst; int w, h; uint32_t src_serial, dst_serial; } g_last_copy;
static bool BlitTexQuad(unsigned src_id, float, float, float, float, unsigned, int, int, bool)
{
''' + blit + r'''
    if (src_id == g_scene_color_id) {
        assert(g_in_scene && !g_pending_clear_color && !g_pending_clear_depth);
        assert(g_black_scene_serial == g_textures[src_id].write_serial);
    }
    ++blits;
    MikuPan_GPUFlushRenderPass();
    return true;
}
''' + "\n".join((begin, passes, targets, copy)) + r'''
static void start()
{
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 1);
    MikuPan_GPUBeginRenderPass();
    assert(!g_in_scene && g_scene_clear_check_pending && !g_black_scene_serial);
}
static void geometry()
{
    assert(BeginActiveScene());
    DrawGxm(0, 0, nullptr, 3, VS_MESH);
    assert(!MikuPan_VitaGpuFreshBlackSceneSerial());
}
int main()
{
    g_textures[2].is_depth = g_textures[4].is_depth = true;
    start();
    assert(trace.tick1_begin && !trace.tick2_begin && !g_perf.scenes_begun);
    MikuPan_GPUSetMirrorTarget(3, 4, 1);
    geometry();
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
    assert(g_pending_clear_color && g_pending_clear_depth && g_scene_clear_check_pending);
    assert(!g_deferred_scene_clear_color && !g_deferred_scene_clear_depth && !g_deferred_scene_clear_check);
    geometry();
    assert(!depth_load && clear_colors == 1 && clear_depths == 1);
    MikuPan_GPUResolveSceneForPresent();
    assert(g_perf.scenes_begun == 2 && scene_ends == 2); // mirror + scene

    trace.ticks = 2;
    trace.tick1_end = SDL_GetPerformanceCounter();
    start();
    assert(trace.tick2_begin > trace.tick1_end);
    geometry();
    MikuPan_GPUSetMirrorTarget(3, 4, 1);
    assert(scene_ends == 3);
    geometry();
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
    geometry();
    assert(depth_load && clear_colors == 2 && clear_depths == 2);
    MikuPan_GPUResolveSceneForSampling();
    assert(g_perf.scenes_begun == 5 && scene_ends == 5);

    for (auto resolve : {MikuPan_GPUResolveSceneForPresent, MikuPan_GPUResolveSceneForSampling}) {
        start();
        const int before = clear_colors;
        MikuPan_GPUSetShadowTarget(5, 256, 1);
        geometry();
        MikuPan_GPUSetScreenCopyTarget(6, 960, 544, 1);
        geometry();
        MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
        MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
        resolve();
        resolve();
        assert(!g_in_scene && clear_colors == before + 1 && !depth_load);
        assert(g_black_scene_serial && g_black_scene_serial == g_textures[1].write_serial);
    }
    start();
    fail_begin = true;
    MikuPan_GPUCopyTexture(1, 6, 960, 544);
    assert(!blits && g_scene_clear_check_pending);
    fail_begin = false;
    MikuPan_GPUCopyTexture(1, 6, 960, 544);
    assert(blits == 1 && !g_in_scene && !g_scene_clear_check_pending);
    start();
    assert(MikuPan_VitaGpuFreshBlackSceneSerial());
    geometry();
    MikuPan_GPUFlushRenderPass();
    start();
    color_ok = false;
    assert(!MikuPan_VitaGpuFreshBlackSceneSerial() && !g_black_scene_serial);
    color_ok = true;
    MikuPan_GPUFlushRenderPass();
    MikuPan_GPUClearDepth();
    MikuPan_GPUSetMirrorTarget(3, 4, 0);
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
    assert(!g_pending_clear_color && g_pending_clear_depth);
    MikuPan_GPUResolveSceneForPresent();
    assert(clear_depths == clear_colors + 1);
    start();
    MikuPan_GPUSetMirrorTarget(3, 4, 0);
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 1);
    assert(!g_deferred_scene_clear_color && !g_deferred_scene_clear_check && !g_scene_clear_check_pending);
    MikuPan_GPUResolveSceneForPresent();
    assert(!g_black_scene_serial);
}
'''
        self.compile_and_run("test_opt60_deferred_scene", harness)
        for func in ("GPUBeginFrame", "GPUShutdown", "GPUDestroyInternalBuffer"):
            self.assertIn("ResetDeferredSceneClear();", section(code, "void MikuPan_" + func + "(void)", "\n}"))

    def test_monochrome_mesh_fast_path(self):
        # Reuse the production selector and GXP table in the packed release configuration.
        if __package__:
            from .test_vita_mesh_shaders import generate
        else:
            from test_vita_mesh_shaders import generate
        generate(self.work)
        upload = section(self.code, "void MikuPan_GPUUploadBuffer(", "// The two light sections")
        before_alloc = section(self.code, "static bool TryUploadBuffer(", "    void *&current")
        invalidate = before_alloc[before_alloc.index("    g_buffer_gray_color"):]
        harness = r'''
#define MIKUPAN_VITA_PACKED_PRESETS 1
#define MIKUPAN_PACKED_PRESET_VAO MAX_NUMBER_OF_PIPELINES
#define MIKUPAN_VITA_MESH_REFRESH 1
#include "test_vita_mesh_gxm.h"
static bool TryUploadBuffer(unsigned id, unsigned, const void *, unsigned)
{
''' + invalidate + r'''
    return true; // Stop before GPU allocation. Use the actual upload bookkeeping.
}
''' + upload + r'''
static GxmFsId select_fs()
{
    GxmVsId vs;
    GxmFsId fs;
    const PackedSpots *spots;
    SelectPrograms(&vs, &fs, &spots);
    assert(spots->count == g_lights.uSpotCount[0]);
    return fs;
}
int main()
{
    g_spot2_ready = g_spot3_ready = g_color_spots_ready = g_color_spots3_ready = true;
    g_vertex_variants = true;
    g_target = MIKUPAN_GPU_TARGET_SCENE;
    g_shader_override = -1;
    g_bound_vao = 1;
    auto &v = g_vaos[1];
    v.used = true;
    for (unsigned i = 0; i < 4; ++i) {
        v.buffers[i] = i + 1;
        g_buffers[i + 1].used = true;
    }
    g_bound_tex[0] = 1;
    g_textures[1].used = true;
    MikuPan_GPUSetRenderState3D();
    MikuPan_GPUSetInt("uBlackWhiteMode", 1);
    auto &l = *MikuPan_GPULightData();
    l.uParCount[0] = 2;
    l.uSpotCount[0] = 2;
    l.uMaterialAlpha[0] = 1;
    for (int i = 0; i < 3; ++i) {
        l.uSpotIntens[i][0] = 0.6f;
        l.uSpotIntens[i][1] = 2.5f;
        l.uSpotPower[i][0] = 1;
        l.uSpotDir[i][2] = 1;
        for (int c = 0; c < 3; ++c)
            l.uSpotDiffuse[i][c] = 0.4f;
    }
    g_current_shader = MESH_0x12_SHADER;
    const float gray[] = {0, 0.0001f, 0, 0.5f, 0.5f, 0.5f};
    unsigned char bytes[sizeof(gray) + 1];
    assert(!StaticColorsAreGray(gray, sizeof(gray) - 1));
    struct Layout { int type; unsigned slot; };
    for (Layout layout : {Layout{POSITION3_NORMAL3_UV2, 2}, Layout{POSITION3_NORMAL3_UV2_SOA, 3},
                          Layout{MIKUPAN_PACKED_PRESET_VAO, 1}}) {
        v.pipeline_type = layout.type;
        v.num_buffers = layout.slot + 1;
        const unsigned id = v.buffers[layout.slot];
        memset(g_buffer_gray_color, 0, sizeof(g_buffer_gray_color));
        assert(select_fs() == FS_MESH_OPAQUE_SPOT2);
        memcpy(bytes + 1, gray, sizeof(gray));
        assert(MikuPan_GPUUploadMeshBuffer(id, sizeof(gray), bytes + 1, 1));
        assert(select_fs() == FS_MESH_OPAQUE_SPOT2DU);
        --v.num_buffers;
        assert(select_fs() == FS_MESH_OPAQUE_SPOT2);
        ++v.num_buffers;
        MikuPan_GPUUploadBuffer(id, sizeof(gray), gray);
        assert(select_fs() == FS_MESH_OPAQUE_SPOT2);
        for (float bad : {0.5002f, INFINITY, NAN}) {
            memcpy(bytes + 1 + 5 * sizeof(float), &bad, sizeof(bad));
            assert(MikuPan_GPUUploadMeshBuffer(id, sizeof(gray), bytes + 1, 1));
            assert(select_fs() == FS_MESH_OPAQUE_SPOT2);
        }
        assert(MikuPan_GPUUploadMeshBuffer(id, sizeof(gray), gray, 1));
    }
    v.pipeline_type = POSITION4_NORMAL4_UV2;
    assert(select_fs() == FS_MESH_OPAQUE_SPOT2);
    v.pipeline_type = MIKUPAN_PACKED_PRESET_VAO;
    for (int shader : {MESH_0x2_SHADER, MESH_0xA_SHADER, MESH_0x2_SKINNED_SHADER,
                       MESH_0xA_SKINNED_SHADER, MESH_0x12_SHADER}) {
        g_current_shader = shader;
        for (int n : {2, 3}) {
            MikuPan_GPULightData()->uSpotCount[0] = n;
            const auto fast = n == 2 ? FS_MESH_OPAQUE_SPOT2DU : FS_MESH_OPAQUE_SPOT3DU;
            const auto slow = n == 2 ? FS_MESH_OPAQUE_SPOT2 : FS_MESH_OPAQUE_SPOT;
            assert(select_fs() == fast);
            MikuPan_GPUSetBlackWhiteTexel(1);
            assert(select_fs() == slow);
            MikuPan_GPUSetInt("uBlackWhiteMode", 0);
            assert(select_fs() == slow);
            MikuPan_GPUSetInt("uBlackWhiteMode", 1);
            MikuPan_GPUSetBlackWhiteTexel(0);
            MikuPan_GPULightData()->uPointCount[0] = 1;
            for (float *rgb : {l.uSpotDiffuse[n-1], l.uSpotSpecular[n-1], l.uAmbient,
                               l.uParDiffuse[1], l.uParSpecular[1], l.uPointDiffuse[0], l.uPointSpecular[0]}) {
                const float saved = rgb[2];
                for (float bad : {0.25f, INFINITY, NAN}) {
                    MikuPan_GPULightData();
                    rgb[2] = bad;
                    assert(select_fs() == slow);
                }
                MikuPan_GPULightData();
                rgb[2] = saved;
                assert(select_fs() == fast);
            }
            MikuPan_GPULightData()->uPointCount[0] = 0;
        }
    }
    const auto vertex = [] { return FastMeshVertex(VS_MESH_0x12, FS_MESH_OPAQUE_SPOT3DU); };
    assert(vertex() == VS_MESH_0x12_DIFF && g_lights_no_par_specular);
    MikuPan_LightData changed = l;
    changed.uParSpecular[1][1] = 1;
    MikuPan_GPUUpdateUniformCPUBuffer(0, sizeof(changed), &changed);
    assert(vertex() == VS_MESH_0x12_PAR && !g_lights_no_par_specular);
    MikuPan_GPULightData()->uParSpecular[1][1] = 0;
    assert(vertex() == VS_MESH_0x12_DIFF && g_lights_no_par_specular);
    MikuPan_GPULightData()->uParSpecular[2][1] = 1;
    assert(vertex() == VS_MESH_0x12_DIFF && select_fs() == FS_MESH_OPAQUE_SPOT3DU);
    MikuPan_GPULightData()->uParCount[0] = 3;
    assert(vertex() == VS_MESH_0x12_PAR && select_fs() == FS_MESH_OPAQUE_SPOT);
}
'''
        self.compile_and_run("test_opt60_monochrome", harness, mesh_mock=True)
        release = section(self.code, "void MikuPan_GPUReleaseBuffer(", "void MikuPan_GPUReleaseTexture(")
        self.assertIn("g_buffer_gray_color[id] = false;", release)
        self.assertIn("memset(g_buffer_gray_color, 0, sizeof(g_buffer_gray_color));", self.code)

    def test_sampler_fast_hit_and_invalidation(self):
        cache = section(self.code, "static constexpr unsigned int kCachedTexUnits",
                        "/* --- Default uniform buffer images")
        words = section(self.code, "static inline bool WordsEqual",
                        "static inline void WordsCopy")
        bind = section(self.code, "static bool BindSamplerSlot",
                       "static SpotClip::Box *const")
        harness = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>

struct SceGxmVertexProgram {};
struct SceGxmFragmentProgram {};
struct SceGxmTexture
{
    uint32_t word[4];
};
using SceGxmTextureFilter = int;
static constexpr SceGxmTextureFilter SCE_GXM_TEXTURE_FILTER_POINT = 3;
static constexpr SceGxmTextureFilter SCE_GXM_TEXTURE_FILTER_LINEAR = 7;
static constexpr int SCE_GXM_TEXTURE_LINEAR_STRIDED = 91;
typedef uint32_t __attribute__((may_alias)) GxmAliasU32;

''' + cache + r'''

static int g_ctx = 1;
static constexpr unsigned int kMaxTextures = 8;
struct TextureEntry
{
    bool used = false;
    int last_nearest = -1;
    SceGxmTexture gxm_tex = {};
    uint32_t last_used_frame = 0;
};
static TextureEntry g_textures[kMaxTextures];
static unsigned int g_white_tex_id = 3, g_target_color_id = 1;
enum { MIKUPAN_GPU_TARGET_SHADOW = 3 };
static int g_target;
static uint32_t g_frame_index = 10;
static int g_sampler_nearest_override = 0;
static unsigned int type_calls, min_calls, mag_calls, set_calls;
static bool fail_set;
static SceGxmTexture bound[kCachedTexUnits];

static int sceGxmTextureGetType(const SceGxmTexture *t)
{
    ++type_calls;
    return (int)t->word[0];
}
static int sceGxmTextureSetMinFilter(SceGxmTexture *t, SceGxmTextureFilter filter)
{
    ++min_calls;
    t->word[1] = (uint32_t)filter;
    return 0;
}
static int sceGxmTextureSetMagFilter(SceGxmTexture *t, SceGxmTextureFilter filter)
{
    ++mag_calls;
    t->word[2] = (uint32_t)filter;
    return 0;
}
static int sceGxmSetFragmentTexture(int, unsigned int slot, const SceGxmTexture *t)
{
    ++set_calls;
    if (fail_set)
        return -1;
    bound[slot] = *t;
    return 0;
}

''' + words + "\n\n" + bind + r'''

static int fail(const char *what)
{
    std::fprintf(stderr, "sampler fast-path failure: %s (type=%u min=%u mag=%u set=%u valid=0x%x)\n",
                 what, type_calls, min_calls, mag_calls, set_calls, g_dc.tex_valid);
    return 1;
}

static void reset_counts()
{
    type_calls = min_calls = mag_calls = set_calls = 0;
}

static void reset_fixture()
{
    InvalidateDrawCache();
    for (unsigned int i = 1; i < kMaxTextures; ++i)
    {
        g_textures[i].used = true;
        g_textures[i].last_nearest = -1;
        g_textures[i].gxm_tex = {{1u, 0u, 0u, i * 16u}};
        g_textures[i].last_used_frame = 0;
    }
    g_white_tex_id = 3;
    g_frame_index = 10;
    g_sampler_nearest_override = 0;
    fail_set = false;
    std::memset(bound, 0, sizeof(bound));
    reset_counts();
}

static bool counts_are(unsigned int type, unsigned int min, unsigned int mag, unsigned int set)
{
    return type_calls == type && min_calls == min && mag_calls == mag && set_calls == set;
}

int main()
{
    reset_fixture();
    if (!BindSamplerSlot(0, 1, false))
        return fail("initial linear bind");
    if (!counts_are(1, 1, 1, 1))
        return fail("initial bind programs filter and descriptor once");
    if (g_dc.tex_id[0] != 1 || g_dc.tex_nearest[0] != 0 || !(g_dc.tex_valid & 1u))
        return fail("initial cache metadata");
    ++g_frame_index;
    if (!BindSamplerSlot(0, 1, false))
        return fail("linear fast hit");
    if (!counts_are(1, 1, 1, 1))
        return fail("fast hit repeats GXM type/filter/bind work");
    if (g_textures[1].last_used_frame != 11)
        return fail("fast hit does not refresh last_used_frame");

    if (!BindSamplerSlot(1, 1, false))
        return fail("same texture second slot bind");
    if (!counts_are(1, 1, 1, 2))
        return fail("same filter second slot rebinds descriptor only");
    if (!BindSamplerSlot(1, 1, true))
        return fail("nearest bind on second slot");
    if (!counts_are(2, 2, 2, 3))
        return fail("nearest transition does not mutate and bind once");
    if (g_dc.tex_valid & 1u)
        return fail("filter mutation keeps stale sibling slot alive");
    if (!BindSamplerSlot(0, 1, false))
        return fail("linear restore on first slot");
    if (!counts_are(3, 3, 3, 4))
        return fail("invalidated sibling does not rebind restored filter");
    if (g_dc.tex_valid & 2u)
        return fail("restoring filter keeps the other sibling slot alive");
    ++g_frame_index;
    if (!BindSamplerSlot(0, 1, false))
        return fail("restored linear fast hit");
    if (!counts_are(3, 3, 3, 4))
        return fail("restored linear fast hit repeats work");

    reset_fixture();
    if (!BindSamplerSlot(0, 1, false) || !BindSamplerSlot(1, 2, false))
        return fail("selective invalidation fixture");
    if (!counts_are(2, 2, 2, 2))
        return fail("selective invalidation initial counts");
    g_textures[1].gxm_tex.word[3] ^= 0x40u;
    InvalidateGxmTextureCacheId(1);
    if (!BindSamplerSlot(1, 2, false))
        return fail("unaffected texture fast hit");
    if (!counts_are(2, 2, 2, 2))
        return fail("texture-id invalidation affects an unrelated slot");
    if (!BindSamplerSlot(0, 1, false))
        return fail("invalidated changed descriptor rebind");
    if (!counts_are(2, 2, 2, 3))
        return fail("changed descriptor is not rebound after invalidation");

    reset_fixture();
    if (!BindSamplerSlot(0, 1, false))
        return fail("failure fixture initial bind");
    g_textures[1].gxm_tex.word[3] ^= 0x80u;
    InvalidateGxmTextureCacheId(1);
    fail_set = true;
    if (BindSamplerSlot(0, 1, false))
        return fail("fragment texture failure is hidden");
    if ((g_dc.tex_valid & 1u) || g_dc.tex_id[0] != 0 || g_dc.tex_nearest[0] != -1)
        return fail("fragment texture failure leaves cache metadata valid");
    fail_set = false;
    if (!BindSamplerSlot(0, 1, false) || !(g_dc.tex_valid & 1u))
        return fail("fragment texture retry does not recover");

    reset_fixture();
    g_textures[1].gxm_tex.word[0] = SCE_GXM_TEXTURE_LINEAR_STRIDED;
    if (!BindSamplerSlot(0, 1, false))
        return fail("strided initial bind");
    if (!counts_are(1, 0, 1, 1))
        return fail("strided texture attempts a min-filter write");
    ++g_frame_index;
    if (!BindSamplerSlot(0, 1, false))
        return fail("strided fast hit");
    if (!counts_are(1, 0, 1, 1))
        return fail("strided fast hit repeats type/filter work");

    reset_fixture();
    g_target = MIKUPAN_GPU_TARGET_SHADOW;
    if (!BindSamplerSlot(0, 1, false) || g_dc.tex_id[0] != g_white_tex_id)
        return fail("active shadow mask was bound for sampling");
    g_target = 0;
    if (!BindSamplerSlot(0, 1, false) || g_dc.tex_id[0] != 1)
        return fail("shadow mask stays white after leaving its render pass");

    reset_fixture();
    if (!BindSamplerSlot(0, 999, false))
        return fail("white fallback bind");
    if (g_dc.tex_id[0] != g_white_tex_id)
        return fail("cache key uses the requested invalid id instead of the white fallback");

    reset_fixture();
    if (!BindSamplerSlot(0, 1, false))
        return fail("cache-clear fixture initial bind");
    InvalidateDrawCache();
    if (g_dc.tex_valid)
        return fail("InvalidateDrawCache leaves texture bits valid");
    for (unsigned int i = 0; i < kCachedTexUnits; ++i)
        if (g_dc.tex_id[i] != 0 || g_dc.tex_nearest[i] != -1)
            return fail("InvalidateDrawCache leaves texture cache metadata behind");

    return 0;
}
'''
        self.compile_and_run("test_opt60_sampler_fast_hit", harness)

    def test_sampler_fast_hit_invariants(self):
        code = self.code
        bind = section(code, "static bool BindSamplerSlot",
                       "static SpotClip::Box *const")
        self.assertIn("unsigned int tex_id[kCachedTexUnits];", code)
        self.assertIn("int8_t tex_nearest[kCachedTexUnits];", code)
        fast_hit = "g_dc.tex_id[slot] == id && g_dc.tex_nearest[slot] == want_nearest"
        self.assertIn(fast_hit, bind)
        self.assertLess(bind.index(fast_hit), bind.index("sceGxmTextureGetType"))
        self.assertLess(bind.index(fast_hit), bind.index("WordsEqual"))
        self.assertIn("t.last_used_frame = g_frame_index;\n        return true;", bind)
        self.assertIn("InvalidateGxmTextureCacheIdExcept(id, (unsigned int)slot);", bind)
        self.assertIn("ClearGxmTextureCacheSlot((unsigned int)slot);", bind)

        invalidate = section(code, "static void InvalidateGxmTextureCache()",
                             "static void InvalidateDrawCache()")
        self.assertIn("g_dc.tex_valid = 0;", invalidate)
        self.assertIn("g_dc.tex_id[i] = 0;", invalidate)
        self.assertIn("g_dc.tex_nearest[i] = -1;", invalidate)
        draw_invalidate = section(code, "static void InvalidateDrawCache()",
                                  "/* --- Default uniform buffer images")
        self.assertIn("InvalidateGxmTextureCache();", draw_invalidate)
        self.assertNotIn("g_dc.tex_valid = 0;", draw_invalidate)

        alloc = section(code, "static unsigned int AllocTextureSlot()",
                        "static unsigned int AllocVaoSlot()")
        self.assertIn("InvalidateGxmTextureCacheId(i);", alloc)
        release = section(code, "void MikuPan_GPUReleaseTexture(unsigned int id)",
                          "void *MikuPan_GPUGetTextureHandle")
        self.assertIn("InvalidateGxmTextureCacheId(id);", release)
        upload = section(code, "static void UploadTextureRGBA8(unsigned int id",
                         "void MikuPan_GPUUploadTextureRGBA8(unsigned int id")
        self.assertIn("InvalidateGxmTextureCacheId(id);", upload)
        self.assertLess(upload.index("InvalidateGxmTextureCacheId(id);"),
                        upload.index("ReinitLinearTexture(t, dst_mem)"))
        self.assertLess(upload.index("InvalidateGxmTextureCacheId(id);"),
                        upload.index("t.gxm_tex = tex;"))
        create_scene = section(code, "void MikuPan_GPUCreateInternalBuffer(int width, int height, int msaa)",
                               "unsigned int MikuPan_GPUGetSceneTextureId")
        self.assertIn("MikuPan_GPUCreateRenderTextureRGBA8(rw, rh)", create_scene)
        self.assertIn("MikuPan_GPUDestroyInternalBuffer();", create_scene)

    def test_mirror_depth_discard_and_culling_invariants(self):
        code = self.code
        begin = section(code, "static bool BeginActiveScene(bool depth_only_clear = false)",
                        "static void SetUniformIfPresent")
        self.assertIn("const bool mirror_discard = (g_target == MIKUPAN_GPU_TARGET_MIRROR);", begin)
        self.assertIn("const bool grid_read_only = ds && !depth_only_clear && CanReadGridDepth();", begin)
        self.assertIn("#endif\n    if (ds)\n        sceGxmDepthStencilSurfaceSetForceStoreMode(", begin)
        self.assertIn("(mirror_discard || grid_read_only) ? SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED", begin)
        self.assertIn("g_grid_readonly_depth = grid_read_only;", begin)
        self.assertNotIn("g_grid_readonly_depth = true", begin)

        self.assertIn("SpotClip::Cone cone[2] = {};", code)
        self.assertIn("if (c < 2)\n                out->cone[c] = SpotClip::Prepare", code)
        self.assertIn("if (!g_spot_bounds || spots.count < 1 || spots.count > 2 ||\n        g_target != MIKUPAN_GPU_TARGET_SCENE ||", code)
        self.assertNotIn("g_target != MIKUPAN_GPU_TARGET_SCENE && g_target != MIKUPAN_GPU_TARGET_MIRROR", code)
        self.assertIn("SpotClip::Outside(b, g_uniforms.modelView, spots)", code)
        select = section(code, "static void SelectPrograms",
                         "[[gnu::noinline]] static void ApplyRasterState")
        self.assertIn("if (no_special && n_spots && OutsideAllSpots(**out_spots))\n                    *out_fs = needs_cutout ? FS_MESH_CUTOUT_FAST : FS_MESH_OPAQUE_FAST;", select)
        self.assertEqual(select.count("*out_spots = &g_no_spots;"), 1)
        self.assertNotIn("raw_spots", select)
        self.assertIn("const uint32_t spots_gen = &spots == &g_cached_spots ? g_cached_spots_gen : 0U;", code)
        self.assertIn("(*out_spots)->color_fast && bw_fast_ok", select)
        self.assertIn("(*out_spots)->color_fast3 && bw_fast_ok", select)
        self.assertEqual(select.count("bw_fast_ok"), 3)
        self.assertIn("if (g_spot_bounds && v.used && v.num_buffers && v.buffers[0] == id)", code)

        shutdown = section(code, "void MikuPan_GPUShutdown(void)",
                           "for (unsigned int i = 1; i < kMaxTextures; ++i)")
        self.assertIn("g_cached_spots_valid = false;", shutdown)
        for reverted in ("g_filtered_spots", "FilterMeshSpots"):
            self.assertNotIn(reverted, code)

        outside = section(self.bounds, "template<class Lights>\nstatic bool Outside",
                          "} // namespace SpotClip")
        self.assertIn("if (!box.stride || s.count < 1 || s.count > 2 || !mv) return false;", outside)
        self.assertIn("for (int j = s.count - 1; j >= 0; --j)", outside)
        self.assertNotIn("ActiveMask", self.bounds)
        self.assertNotIn("MakeViewBox", self.bounds)
        self.assertNotIn("Separates(", outside)

    def test_hot_path_integration_invariants(self):
        code = self.code
        self.assertIn("return g_ring_base + (size_t)(g_frame_index % kRingSlots) * kRingSliceBytes + off;", code)
        self.assertIn("return g_uni_ring_base + (size_t)(g_frame_index % kRingSlots) * kUniRingSliceBytes + off;", code)
        self.assertIn("static uint32_t g_fp_hash[kFpHashSize] = {};", code)
        self.assertIn("memset(g_fp_hash, 0, sizeof(g_fp_hash));", code)
        self.assertIn("const unsigned int hash = FragCacheHash(key);", code)
        self.assertIn("WordsCopyPair(sh, u.image + prm.direct_byte_offset, data, count);", code)
        self.assertIn("CopyToGpuMemory(rb, u.image, u.size);", code)
        self.assertIn("CopyToGpuMemory(dst, u.image, u.size);", code)
        matrices = section(code, "        if (!mats_same)\n        {\n            vimg.gens_valid", "        if (!UniCommit(vimg")
        self.assertIn("memcpy(vimg.matrix_gen, g_matrix_gen, sizeof(vimg.matrix_gen));", matrices)
        self.assertEqual(code.count("memcpy(vimg.matrix_gen,"), 1)
        self.assertIn("matrix_same(MTX_MVP)", code)
        self.assertIn("matrix_same(MTX_MODEL_VIEW)", code)
        self.assertIn("matrix_same(MTX_NORMAL)", code)
        self.assertGreaterEqual(code.count("CopyToGpuMemory("), 10)

        self.assertIn("static constexpr uint32_t GxmVsBit(unsigned int id)", code)
        self.assertIn("static constexpr uint64_t GxmEnumBit(unsigned int id)", code)
        self.assertIn("GxmVsId order is part of the fast-path bitmask contract", code)
        self.assertIn("GxmFsId base order is part of the fast-path bitmask contract", code)
        self.assertIn("GxmFsId spot2 order is part of the fast-path bitmask contract", code)
        self.assertIn("GxmFsId spot3 order is part of the fast-path bitmask contract", code)
        self.assertIn("static constexpr uint32_t kWorldSpaceMeshVsMask", code)
        self.assertIn("static constexpr uint64_t kOpaqueMeshFastFsMask", code)
        self.assertIn("static constexpr uint64_t kCutoutMeshFsMask", code)
        self.assertIn("static constexpr uint64_t kMeshFsMask", code)
        self.assertIn("static constexpr uint64_t kSpritePerfFsMask", code)
        self.assertIn("opaque and cutout mesh masks must stay disjoint", code)
        mesh_fs = section(code, "static inline bool IsMeshFragmentProgram",
                          "static void SelectPrograms")
        self.assertIn("return GxmEnumMaskTest(kMeshFsMask, (unsigned int)fs);", mesh_fs)
        self.assertNotIn("switch", mesh_fs)
        prep = section(code, "static bool PrepareDrawCommon",
                       "static SceGxmPrimitiveType PrimFromGL")
        non_mesh = section(prep, "if (!IsMeshVS(vs))", "\n    else\n    {")
        for check in ("if (photo_band)", "NativeWhiteWindow()", "FS_UNTEX", "FS_HEAT_HAZE",
                      "FS_FINDER_BLUR_COMPOSITE", "FS_POSTPROCESS_FAST", "FS_POSTPROCESS_GRADE"):
            self.assertIn(check, non_mesh)
        self.assertNotIn("FastMeshVertex(", non_mesh)
        self.assertIn("vs = FastMeshVertex(original_vs, fs);", prep)
        spec = section(code, "static inline bool NoParallelSpecular", "static GxmVsId FastMeshVertex")
        self.assertLess(spec.index("generation == g_lights_gen"), spec.index("for (int i"))
        self.assertIn("const bool opaque_fast = IsOpaqueMeshFastFragmentProgram(fs);", prep)
        self.assertIn("const bool cutout = IsCutoutMeshFragmentProgram(fs);", prep)
        self.assertIn("GxmEnumMaskTest(kSpritePerfFsMask, (unsigned int)fs)", prep)
        self.assertNotIn("fs == FS_MESH_OPAQUE_SPOT2DU ||", prep)
        self.assertNotIn("fs == FS_MESH_CUTOUT_SPOT2DU ||", prep)

        setters = section(code, "void MikuPan_GPUSetMatrix4(const char *name, const float *mat)",
                          "/* Counts from ResolveUniformParam")
        self.assertNotIn("strcmp(name,", setters)
        self.assertEqual(setters.count("UniformNameIs(name,"), 59)
        self.assertIn("CopyMatrixAndNote(g_uniforms.mvp, mat, 16, MTX_MVP)", setters)
        self.assertIn("CopyMatrixAndNote(dst, packed, 12,", setters)

        matrix4 = section(code, "void MikuPan_GPUSetMatrix4(const char *name, const float *mat)",
                          "void MikuPan_GPUSetMatrix3(const char *name, const float *mat)")
        matrix3 = section(code, "void MikuPan_GPUSetMatrix3(const char *name, const float *mat)",
                          "void MikuPan_GPUSetMatrixById(")
        by_id = section(code, "void MikuPan_GPUSetMatrixById(MikuPan_GPUMatrixId id, const float *mat)",
                        "void MikuPan_GPUSetVec4(const char *name, const float *vec)")
        self.assertNotIn("++g_matrices_gen;", matrix4 + matrix3 + by_id)


if __name__ == "__main__":
    unittest.main()
