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

    def test_grid_receipt(self):
        draw = section(self.code, "void MikuPan_GPUDrawElements(", "PerfAddTicks(g_perf.draw_prep_ticks")
        self.assertIn("FinishGridDraw", draw)
        self.assertIn("const int result=DrawGxm", draw)
        self.assertLess(draw.index("DrawGxm"), draw.index("FinishGridDraw(result"))
        self.assertIn("g_pipeline.copy = true;", self.code)
        self.assertEqual(self.code.count("g_pipeline.copy = false;"), 1)

    def test_mirror_transaction(self):
        mirror = (ROOT / "src/graphics/graph3d/mirror.cpp").read_text(encoding="utf-8")
        draw = section(mirror, "if (MirrorSceneChanged(camera))", "MirrorPrim((u_int *)")
        self.assertLess(draw.index("MikuPan_BlurMirrorEnter"), draw.index("MikuPan_ShouldUpdateMirrorTextureEx"))
        self.assertLess(draw.index("MikuPan_EndMirrorTextureUpdate"), draw.index("fresh_ok ="))
        self.assertLess(draw.index("CalcMirrorMatrix"), draw.index("reused_ok ="))
        self.assertLess(draw.index("MikuPan_BlurMirrorReturn"), draw.index("MikuPan_BindMirrorTextureToAuxSlot"))

    def test_deferred_scene_clear(self):
        code = self.code
        state = section(code, "/* Active GXM scene tracking */", "/* Wrap-around allocation cursors")
        serial = section(code, "static inline void MarkTextureWritten", "/* --- Planar YUV420p")
        draw = section(code, "static uint32_t g_black_scene_serial", "enum GxmFsId")
        fresh = section(code, "static bool g_check_scene_clear", "// The photo pass can omit")
        certify = section(code, "    if (g_check_scene_clear && clear_color", "\n}")
        begin = section(code, "#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY\n// Screen-copy grids", "static void SetUniformIfPresent")
        flush = section(code, "static int FlushRenderPassWithTrace(TraceScene *trace, const SceGxmNotification *photo)\n{",
                        "int MikuPan_GPUFinishOffscreenPass")
        flush = flush.replace("const SceGxmNotification *photo)", "const SceGxmNotification *photo = nullptr)")
        passes = section(code, "void MikuPan_GPUBeginRenderPass(void)", "/* Physical scene size")
        retry = section(code, "static constexpr uint32_t kGridDepthRetryFrames", "\n")
        temporal = section(code, "    Temporal::State temporal;", "    unsigned fclip_hits")
        # Run the production depth transition and scene acquisition before shader selection.
        prep = section(code, "static bool PrepareDrawCommon", "    VaoEntry *vao = &g_vaos[g_bound_vao];")
        prep = section(prep, "#ifdef MIKUPAN_VITA_GRID_READ_DEPTH_ONLY", "    if (!scene_ok)")
        targets = section(code, "void MikuPan_GPUClearDepth(void)", "void MikuPan_GPUBindTextureSlot")
        blit = section(code, "    if (src_id == g_scene_color_id && !EnsureSceneClear())",
                       "    // A speculative copy")
        copy = section(code, "bool MikuPan_GPUCopyTexture(", "unsigned int MikuPan_GPURegisterVertexArray")
        harness = r'''
#include <cassert>
#include <cstdint>
#include <initializer_list>
#include <cstdio>
#include <cstring>
#include <utility>
enum MikuPan_GPUTarget { MIKUPAN_GPU_TARGET_WINDOW, MIKUPAN_GPU_TARGET_SCENE,
    MIKUPAN_GPU_TARGET_MIRROR, MIKUPAN_GPU_TARGET_SHADOW, MIKUPAN_GPU_TARGET_SCREEN_COPY };
#define MIKUPAN_VITA_GRID_READ_DEPTH_ONLY 1
#include "gxm_temporal.h"
#include "gxm_hall.h"
''' + retry + r'''
static struct {
    bool copy, predicted, queue;
    unsigned count;
    struct { unsigned current; int *vp,*fp; void *base; } hall;
    unsigned hblur_hits;
    struct { bool cleared; } finder;
''' + temporal + r'''
} g_pipeline;
static bool PipelineMarkers() { return true; }
static void FlushHallBase();
static void FlushFinder() { if (g_pipeline.hall.current) FlushHallBase(); }
using TraceScene = int;
using SceGxmNotification = int;
using SceGxmRenderTarget = int;
using SceGxmDepthStencilSurface = int;
using SceGxmColorSurface = int;
using SceGxmSyncObject = int;
using SceGxmPrimitiveType = int;
using SceGxmIndexFormat = int;
enum GxmVsId { VS_MESH, VS_COUNT };
static bool ClipFinderMesh() { return false; }
static unsigned MikuPan_VitaFinderSkipMask;
enum { MIKUPAN_SKIP_MIRROR_HISTORY=1024, MIKUPAN_SKIP_GRID_HISTORY=2048 };
static int g_viewport[]={0,0,791,448},g_logical_scene_w=791,g_logical_scene_h=448;
using SceGxmVertexProgram=int;
using SceGxmFragmentProgram=int;
enum { MIKUPAN_HALL_SKIP_BLURPAIR=512, FS_HALL_BLUR_PAIR=0, GL_TRIANGLES=4,
       MIKUPAN_GPU_BLEND_NORMAL=1, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP=5, kMaxVaos=2, kMaxBuffers=2 };
static int *g_seq_indices, g_sampler_nearest_override;
static unsigned g_bound_vao=1;
static struct { int uFlags2[4]={0,0,0,5}; } g_uniforms;
static struct { int tex0_unit=0,tex1_unit=1; } g_fs_params[1];
static float vertices[72];
static void *g_buffer_data[]={nullptr,vertices};
static struct { bool used=true,is_streaming=true; unsigned size=288; } g_buffers[2];
static void RecordMeshDraw(int,unsigned) {}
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
    bool used = true, is_depth = false, is_r8 = false, is_render_target = true, is_tiled = true;
    int width = 960, height = 544, color_surf, depth_surf, *rt;
    uint32_t write_serial;
    void *data;
    size_t alloc_bytes;
} g_textures[kMaxTextures];
''' + section(code, 'static Temporal::Surface BlurSurface(', 'static bool DeferHallBase(') + r'''
static struct { int scenes_begun, begin_scene_ticks, end_scene_ticks, copies_skipped, copy_reasons[1]; } g_perf;
static uint32_t g_frame_index;
static unsigned g_bound_tex[1];
enum { HEAT_HAZE_SHADER = 12, GL_ALWAYS = 1, GL_LEQUAL };
static int g_current_shader;
static struct { bool depth_test = true, depth_write = true; int depth_func = GL_LEQUAL;
    bool blend_enabled=true,fill_line=false;
    int fixed_alpha=-1,color_mask=0,blend_mode_low=MIKUPAN_GPU_BLEND_NORMAL;
} g_state;
static struct { int skip_offscreen, target_switches, copy_tex_calls; } g_stats;
static struct MikuPan_TraceFrame { int ticks; uint64_t tick1_begin, tick1_end, tick2_begin; } trace;
static MikuPan_TraceFrame *MikuPan_TraceCurrent() { return &trace; }
static uint64_t SDL_GetPerformanceCounter() { static uint64_t t; return ++t; }
static void PerfAddTicks(int, uint64_t, uint64_t) {}
static void TraceSceneBegin(uint64_t) {}
static void MikuPan_DiagLog(const char *, ...) {}
static bool MikuPan_VitaSectionIsOpen(int) { return false; }
static bool IsMeshVS(GxmVsId v) { return v == VS_MESH; }
enum Fault { None, End, Texture, Stream, Draw, Ring, Target, ResumeTarget };
static Fault fault;
static int sceGxmDraw(int, int, int, const void *, unsigned) { return fault == Draw ? -1 : 0; }
static int depth_load, clear_colors, clear_depths, scene_ends;
static bool color_ok = true, z_ok = true, fail_begin;
static void sceGxmDepthStencilSurfaceSetForceLoadMode(int *, int m) { depth_load = m; }
static int *attached, depth_store, tile_z, load_calls;
static void sceGxmDepthStencilSurfaceSetForceStoreMode(int *, int mode) { depth_store = mode; }
static int sceGxmBeginScene(int, int, int *, void *, void *, int *, int *, int *ds) {
    if (fail_begin) return -1;
    attached = ds;
    if (ds && depth_load) ++load_calls;
    tile_z = ds && depth_load ? *ds : -1;
    return 0;
}
static int EndGxmScene(uint64_t, int, const int *, TraceScene *, const int *) {
    if (attached && depth_store == SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED)
        *attached = tile_z;
    attached = nullptr;
    ++scene_ends;
    return fault == End ? -1 : 0;
}
static bool EnsureRenderTargetCreated(TextureEntry *) { return fault != Target && fault != ResumeTarget; }
enum { VS_SPRITE, UV4_COLOUR4_POSITION4, FS_POSTPROCESS_FAST, SCE_GXM_COLOR_MASK_ALL,
       SCE_GXM_REGION_CLIP_OUTSIDE, SCE_GXM_CULL_NONE, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL,
       SCE_GXM_DEPTH_FUNC_ALWAYS, SCE_GXM_DEPTH_WRITE_DISABLED, SCE_GXM_PRIMITIVE_TRIANGLES,
       SCE_GXM_INDEX_FORMAT_U16 };
static int indices[6], *g_clear_quad_idx = indices, g_scissor_enabled, invalidations[kMaxTextures];
static void InvalidateGxmTextureCacheId(unsigned id) { ++invalidations[id]; }
static int *GetOrCreateVertexProgram(int,int) { return &g_ctx; }
static unsigned pairPrograms;
static int *GetOrCreateFragmentProgram(int fs,int,int,int,int,bool) {
    if (fs==FS_HALL_BLUR_PAIR) ++pairPrograms;
    return &g_ctx;
}
static void *AllocRing(size_t bytes,int align) {
    alignas(16) static float quad[4][12];
    assert(bytes == sizeof(quad) && align == 16);
    return fault == Ring ? nullptr : quad;
}
static void CopyToGpuMemory(void *dst,const void *src,size_t bytes) { memcpy(dst,src,bytes); }
static void sceGxmSetViewport(int,...) {}
static void sceGxmSetRegionClip(int,...) {}
static void sceGxmSetCullMode(int,int) {}
static void sceGxmSetFrontPolygonMode(int,int) {}
static void sceGxmSetFrontDepthFunc(int,int) {}
static void sceGxmSetFrontDepthWriteEnable(int,int) {}
static void sceGxmSetVertexProgram(int,int *) {}
static void sceGxmSetFragmentProgram(int,int *) {}
static bool BindSamplerSlot(int slot,unsigned id,bool nearest) {
    assert((!slot && id == 7 && nearest) || (slot==1 && id==5 && !nearest));
    return fault != Texture;
}
static int sceGxmSetVertexStream(int,int,void *) { return fault == Stream ? -1 : 0; }
static int restores;
static bool fail_program;
static void ApplyViewportAndClip() { ++restores; }
static void InvalidateDrawCache() {}
namespace dq {
    static void SnapshotSceneViewport() {}
    static bool pending, g_armed;
    static int g_arm_notif, probes, observed;
    static inline bool HasPendingWork() { return pending; }
    static bool HasWork() { return pending; }
    static void Submit() {
        assert(attached == &g_textures[2].depth_surf);
        ++probes;
        observed = tile_z;
        pending = false;
    }
}
''' + "\n".join((state, serial, draw, fresh)) + r'''
static void DrawClearQuad(bool clear_color, bool clear_depth)
{
    assert(g_in_scene);
    if (fail_program) { g_pass_failed = true; return; }
    if (g_target == MIKUPAN_GPU_TARGET_SCENE) {
        clear_colors += clear_color;
        clear_depths += clear_depth;
        if (clear_depth) { assert(attached); tile_z = 0; }
    } else assert(!g_check_scene_clear);
    const int stream_rc = 0, draw_rc = DrawGxm(0, 0, nullptr, 6);
''' + certify + r'''
}
static void MikuPan_GPUFlushRenderPass();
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
''' + "\n".join((begin, flush, "static void MikuPan_GPUFlushRenderPass() { FlushRenderPassWithTrace(nullptr); }",
                 section(code,"static bool DeferHallBase(","void MikuPan_GPUBeginRenderPass(void)"),
                 passes, targets, copy, "static bool prepareDraw() {", prep, "return scene_ok; }",
                 "static struct { bool used=true; int pipeline_type=UV4_COLOUR4_POSITION4; unsigned num_buffers=1,buffers[1]={1}; } g_vaos[2];",
                 section(code,"static bool HallState()", "void MikuPan_GPUDrawArrays("))) + r'''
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
static bool blurHud(bool predict)
{
    // Count the blur sequence only. Probe an independent, eligible grid after every HUD.
    int passes = 0, disabled = 0, retries = 0;
    bool cadence = true;
    for (unsigned frame = 0; frame < 600; ++frame, ++g_frame_index) {
        const int before = g_perf.scenes_begun;
        g_current_shader = 0;
        g_state = {true, true, GL_LEQUAL};
        start();
        MikuPan_VitaPredictBlur(7, true, !predict, false, false, false);
        assert(g_pipeline.temporal.borrowed == (predict ? 7u : 0u));
        geometry();
        tile_z = 73;
        g_state = {false, false, GL_ALWAYS};
        assert(MikuPan_VitaCaptureBlur(7) == predict);
        if (!predict) {
            MikuPan_GPUSetScreenCopyTarget(7, 960, 544, 0);
            assert(BeginActiveScene());
            MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
            MikuPan_VitaResumeBlur(true);
        }
        assert(prepareDraw() && attached && tile_z == 73);
        retries += g_grid_readonly_depth;
        cadence &= g_grid_readonly_depth == (frame % kGridDepthRetryFrames == 0);
        g_state.depth_write = true; // FND_FRAME_L/R with z_sw == 0
        assert(prepareDraw() && attached && tile_z == 73);
        assert(depth_store == SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        tile_z = 81;
        MikuPan_GPUFlushRenderPass();
        assert(g_textures[2].depth_surf == 81);
        passes += g_perf.scenes_begun - before;

        g_current_shader = HEAT_HAZE_SHADER;
        g_state = {true, false, GL_LEQUAL};
        g_bound_tex[0] = 6;
        MarkTextureWritten(6);
        g_last_copy = {1, 6, 960, 544, g_textures[1].write_serial, g_textures[6].write_serial};
        assert(prepareDraw() && attached && tile_z == 81);
        disabled += depth_store != SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED;
        MikuPan_GPUFlushRenderPass();
    }
    fprintf(stderr, "blur+Z HUD %s: %d/600 = %.4f passes/frame, grid disabled %d/600, retries %d\n",
            predict ? "predicted" : "fallback", passes, passes / 600., disabled, retries);
    return cadence && !disabled && passes <= (predict ? 1212 : 1812);
}
static void captureFailures()
{
    static int main_rt, history_rt;
    for (Fault f : {None, End, Texture, Stream, Draw, Ring, Target, ResumeTarget}) {
        for (bool begin : {false, true}) {
            if (begin && f != None) continue;
            start();
            g_textures[1].rt = &main_rt;
            g_textures[7].rt = &history_rt;
            g_textures[1].color_surf = 11;
            g_textures[7].color_surf = 77;
            const int a = invalidations[1], b = invalidations[7];
            fault = f == Target ? Target : None;
            MikuPan_VitaPredictBlur(7, true, false, false, false, false);
            fault = None;
            assert(g_textures[1].rt == (f == Target ? &main_rt : &history_rt));
            assert(g_textures[1].color_surf == (f == Target ? 11 : 77));
            geometry();
            g_textures[1].color_surf = 99;
            fault = f;
            fail_begin = begin;
            const bool ok = MikuPan_VitaCaptureBlur(7);
            fault = None;
            fail_begin = false;
            assert(ok == (f == None && !begin));
            const bool early = f == Ring || f == Target;
            assert(g_in_scene == (early || ok));
            assert(g_pass_failed == (begin || f == End || f == Draw || f == ResumeTarget));
            const int swaps = f == Target ? 0 : early || f == End ? 1 : ok ? 2 : 3;
            assert(invalidations[1] == a + swaps && invalidations[7] == b + swaps);
            assert(g_textures[1].rt == (swaps % 2 ? &history_rt : &main_rt));
            assert(g_textures[7].rt == (swaps % 2 ? &main_rt : &history_rt));
            assert(g_textures[ok ? 7 : 1].color_surf == 99);
            assert(!g_pipeline.temporal.resume && !g_last_copy.src);
            MikuPan_GPUFlushRenderPass();
            assert(!g_pipeline.temporal.borrowed && !g_grid_readonly_depth && !g_pipeline.temporal_readonly);
        }
    }
    puts("blur exchange, capture, target/ring/begin/end/texture/stream/draw failures OK");
}
static void consumePair(bool copied, int failure=0)
{
    assert(g_pipeline.hall.current==7 && g_pipeline.pair.copied==copied);
    g_bound_tex[0]=5;
    g_current_shader=HEAT_HAZE_SHADER;
    g_state.depth_test=false;
    g_state.depth_write=false;
    g_state.color_mask=SCE_GXM_COLOR_MASK_ALL;
    for (int j=0;j<6;++j) {
        float *v=vertices+12*j;
        v[0]=j==1 || j==4 || j==5;
        v[1]=j==2 || j==3 || j==5;
        v[4]=v[5]=v[6]=v[11]=1;
        v[7]=failure==1 || failure==3 ? .004f : 57.f/128;
        v[8]=2*v[0]-1; v[9]=1-2*v[1];
    }
    fault=failure==2 ? Draw : None;
    assert(TryHall(GL_TRIANGLES,0,6)==!failure);
    fault=failure==3 ? Stream : None;
    FlushFinder();
    fault=None;
    assert(!g_pipeline.hall.current && !g_pipeline.pair.current.id);
    assert(g_pipeline.copy==copied && g_pipeline.history_failed==(failure>=2));
    assert(!TryHall(GL_TRIANGLES,0,6));
    g_state.depth_test=true;
}
static void prologue(unsigned mode, unsigned mask)
{
    static int surfaces[8];
    g_pipeline={};
    MikuPan_VitaFinderSkipMask=mask;
    g_seq_indices=indices;
    const int before=g_perf.scenes_begun;
    const unsigned programs=pairPrograms;
    start();
    for (int j=1;j<8;++j) {
        g_textures[j].data=surfaces+j;
        g_textures[j].alloc_bytes=sizeof(int);
        MarkTextureWritten(j);
    }
    MikuPan_VitaBlurIntent(7,5,&trace,2,9);
    MikuPan_VitaBlurMirrorEnter();
    MikuPan_GPUSetMirrorTarget(3,4,1);
    geometry();
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE,0);
    MikuPan_VitaBlurMirrorReturn(3,1);
    const bool mirror=!(mask & 0x400);
    assert(g_pipeline.temporal.borrowed==(mirror ? 7u : 0u));
    geometry();
    tile_z=73;
    const bool direct=mirror && !(mode && (mask & 0x800));
    if (mode) {
        const auto plan=PlanGrid(6,mode,6);
        assert(bool(plan.mode)==direct);
        // S3 writes D. Only the subsequent S4 draw into B may become history.
        MikuPan_GPUSetScreenCopyTarget(6,960,544,0);
        geometry();
        MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE,0);
        g_pipeline.copy=true;
        GridCopied(plan,true);
        g_bound_tex[0]=6;
        g_state={true,false,GL_LEQUAL};
        g_current_shader=HEAT_HAZE_SHADER;
        assert(BeginActiveScene());
        FinishGridDraw(DrawGxm(0,0,indices,6),mode,6,true);
    }
    assert(MikuPan_VitaBlurCanPublish(true));
    assert(MikuPan_VitaCaptureBlur(7)==direct);
    const bool paired=direct && !(mask & 0x200);
    if (paired) consumePair(mode!=0);
    else {
        assert(!g_pipeline.hall.current && !g_pipeline.pair.current.id);
        assert(!TryHall(GL_TRIANGLES,0,6));
    }
    assert(pairPrograms-programs==unsigned(paired) && g_pipeline.hblur_hits==unsigned(paired));
    assert(g_pipeline.direct==unsigned(direct) && !g_pipeline.fallback_blur);
    assert(g_pipeline.copy==bool(mode) && !g_pipeline.grid.mode && !g_pipeline.history_failed);
    if (direct) {
        dq::Submit();
        assert(dq::observed==73);
        MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_WINDOW,0);
        assert(BeginActiveScene());
        assert(g_perf.scenes_begun-before==(mode ? 6 : 4));
        printf("Prologue 57/128 grid=%u mask=%#x pair_hit=%u fallback=%u scenes=%d\n",
               mode,mask,g_pipeline.hblur_hits,g_pipeline.fallback_blur,g_perf.scenes_begun-before);
    }
    MikuPan_GPUFlushRenderPass();
    MikuPan_VitaFinderSkipMask=0;
}
static void gridHistory()
{
    static int surfaces[8];
    for (int reason=0; reason<=34; ++reason) {
        g_pipeline={};
        start();
        for (int j=1;j<8;++j) {
            g_textures[j].data=surfaces+j;
            g_textures[j].alloc_bytes=sizeof(int);
            MarkTextureWritten(j);
        }
        MikuPan_VitaBlurIntent(7,5,&trace,2,9);
        MikuPan_VitaPredictBlur(7,true,false,false,false,false);
        geometry();
        tile_z=42;
        if (reason>=2 && reason<=4) g_textures[6].data=surfaces+(reason==2?7:reason==3?1:5);
        if (reason==5) g_texture_write_serial=UINT32_MAX;
        // A standalone grid remains eligible when mirror history is disabled.
        MikuPan_VitaFinderSkipMask=reason==6 ? 0x800 : reason==1 ? 0x400 : 0;
        unsigned mode=reason==1 ? 2 : reason==7 ? 7 : 6;
        auto plan=PlanGrid(6,mode,6);
        assert(bool(plan.mode)==(reason<=1 || reason>7));
        MikuPan_GPUFlushRenderPass();
        assert(!g_pipeline.temporal.borrowed);
        if (reason==5) g_texture_write_serial=1000;
        if (!plan.mode) continue;
        MarkTextureWritten(6);
        g_pipeline.copy=true;
        GridCopied(plan,reason!=8);
        g_bound_tex[0]=6;
        g_state.depth_write=reason==9;
        g_state.depth_test=true;
        g_state.depth_func=GL_LEQUAL;
        g_current_shader=HEAT_HAZE_SHADER;
        assert(BeginActiveScene());
        if (reason!=10) FinishGridDraw(reason==11,mode,6,reason!=12);
        if (reason==13) MarkTextureWritten(6);
        if (reason==14) MarkTextureWritten(1);
        if (reason==15) ++g_frame_index;
        if (reason==16) MikuPan_VitaGridAbort(true);
        if (reason==17) MikuPan_VitaGridAbort(false);
        if (reason==18) g_textures[6].data=surfaces+7;
        if (reason==19) {
            g_texture_write_serial=UINT32_MAX;
            assert(!g_pipeline.grid.ready(g_pipeline.intent,g_frame_index,BlurSurface(1),BlurSurface(7),
                BlurSurface(6),BlurSurface(5),BlurSurface(2),UINT32_MAX));
        }
        if (reason==20) fault=End;
        if (reason==21) FinishGridDraw(0,mode,6,true);
        if (reason==23) g_textures[7].data=surfaces+5;
        if (reason==24) g_textures[1].data=surfaces+6;
        if (reason==25) MarkTextureWritten(5);
        if (reason==26) g_scissor_enabled=true;
        if (reason==27) g_viewport[2]=517;
        if (reason==28) g_skip_draw=true;
        if (reason==29) MarkTextureWritten(2);
        if (reason==30) g_pass_failed=true;
        if (reason==34) MarkTextureWritten(3); // unrelated target still consumes a serial
        g_seq_indices=indices;
        const bool ok=MikuPan_VitaBlurCanPublish(reason!=22) && MikuPan_VitaCaptureBlur(7);
        assert(ok==(reason<=1 || (reason>30 && reason<34)) && g_pipeline.copy && !g_pipeline.grid.mode);
        if (ok) {
            assert(g_textures[7].data==surfaces+7 && g_textures[1].data==surfaces+1);
            consumePair(true,reason>30 ? reason-30 : 0);
            dq::Submit(); assert(dq::observed==42);
        }
        if (reason==8 || reason==11 || reason==16 || reason==20 || reason==23 || reason==24 ||
            reason==29 || reason==30) assert(g_pipeline.history_failed);
        g_scissor_enabled=false;
        g_skip_draw=false;
        g_viewport[2]=791;
        fault=None;
        MikuPan_GPUFlushRenderPass();
    }
    puts("post-grid single receipt, D/A/B/C, mode 2/6/7, stream, serial, wrap, Z and DQ OK");
}
static void mirrorHistory()
{
    static int surfaces[8];
    for (int reason=0;reason<=19;++reason) {
        g_pipeline={};
        start();
        for (int j=1;j<8;++j) {
            g_textures[j].data=surfaces+j;
            g_textures[j].alloc_bytes=sizeof(int);
            MarkTextureWritten(j);
        }
        const int before=invalidations[1];
        const int beforeClear=clear_colors, beforeDepth=clear_depths, beforePasses=g_perf.scenes_begun;
        MikuPan_VitaFinderSkipMask=reason==13 ? 1024 : 0;
        MikuPan_VitaBlurIntent(7,5,&trace,2,9);
        if (reason==2) MikuPan_VitaPredictBlur(7,true,false,false,false,false);
        MikuPan_VitaBlurMirrorEnter();
        if (reason==2) assert(!g_pipeline.intent.slot.id);
        if (reason!=1 && reason!=3) {
            MikuPan_GPUSetMirrorTarget(3,4,1);
            geometry();
            fault=reason==4 ? End : None;
            MikuPan_GPUFlushRenderPass();
            fault=None;
            MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE,0);
        }
        if (reason==5) g_pending_clear_depth=false;
        if (reason==6) g_scissor_enabled=true;
        if (reason==7) g_pipeline.copy=true;
        if (reason==8) g_pipeline.queue=true;
        if (reason==9) g_textures[3].data=surfaces+7;
        if (reason==10) { g_skip_draw=true; assert(!BlurMain()); }
        if (reason==11) ++g_frame_index;
        if (reason==12) g_viewport[2]--;
        if (reason==14) g_shader_override=0;
        if (reason==15) MarkTextureWritten(5);
        if (reason==16) g_pass_failed=true;
        const bool same=MikuPan_VitaBlurMatches(7,5,&trace,2,reason==17 ? 10 : 9);
        MikuPan_VitaBlurMirrorReturn(3,!same || reason==3 || reason==4 ? 0 : reason==1 ? 2 : 1);
        assert(bool(g_pipeline.temporal.borrowed)==(reason<=1 || reason>=18));
        assert(invalidations[1]-before==(reason<=2 || reason>=18));
        if (reason<=1 || reason>=18) {
            geometry();
            assert(g_textures[1].data==surfaces+7);
            tile_z=73;
            if (reason==18) {
                MikuPan_VitaBlurMirrorEnter();
                MikuPan_VitaBlurMirrorReturn(3,2);
            }
            assert(MikuPan_VitaBlurCanPublish(reason!=19));
            g_seq_indices=indices;
            assert(MikuPan_VitaCaptureBlur(7)==(reason<=1));
            assert(g_textures[5].data==surfaces+5 && g_textures[reason<=1?7:1].data==surfaces+7);
            if (reason<=1) {
                consumePair(false);
                dq::Submit(); assert(dq::observed==73);
                assert(clear_colors==beforeClear+1 && clear_depths==beforeDepth+1);
                assert(g_perf.scenes_begun-beforePasses==(reason==1 ? 2 : 3));
            }
        }
        g_skip_draw=false; g_scissor_enabled=0; g_shader_override=-1; g_viewport[2]=791;
        MikuPan_GPUFlushRenderPass();
    }
    puts("mirror fresh/reuse, early borrow, stale, skip, vetoes, second mirror, Z and DQ OK");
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
    // Test the production clear tail and the new scene's fallback restore.
    for (int failure : {0, 1, 2}) {
        start();
        restores = 0;
        fail_program = failure == 1;
        z_ok = failure != 2;
        assert(BeginActiveScene() && g_pass_failed == (failure != 0));
        assert(restores == (failure == 2 ? 2 : 1));
        fail_program = false;
        z_ok = true;
        MikuPan_GPUFlushRenderPass();
    }
    MikuPan_GPUSetTarget(MIKUPAN_GPU_TARGET_SCENE, 0);
    restores = 0;
    assert(BeginActiveScene() && restores == 1);
    g_pending_clear_color = true;
    assert(BeginActiveScene() && restores == 2);
    MikuPan_GPUClearDepth();
    assert(restores == 3);
    MikuPan_GPUFlushRenderPass();
    // Model S8D24 backing memory and the private tile contents separately.
    int &z = g_textures[2].depth_surf;
    auto resume = [&] {
        g_frame_index += kGridDepthRetryFrames;
        g_state = {true, false, GL_ALWAYS};
        z = 73;
        const int before = load_calls;
        assert(BeginActiveScene() && g_scene_depthless && !attached);
        assert(g_target_has_depth && g_target_depth_id == 2 && !g_grid_readonly_depth);
        g_state.depth_test = false;
        g_state.depth_func = GL_LEQUAL;
        assert(BeginActiveScene() && !attached && before == load_calls);
    };
    resume();
    const int ends = scene_ends;
    g_state.depth_test = true;
    assert(BeginActiveScene() && !g_scene_depthless && scene_ends == ends + 1);
    assert(attached == &z && depth_load && tile_z == 73);
    g_state.depth_write = true;
    assert(BeginActiveScene() && scene_ends == ends + 1);
    tile_z = 81;
    MikuPan_GPUFlushRenderPass();
    assert(z == 81 && !g_scene_depthless);
    // A depthless miss must not disable read-only depth for subsequent LEQUAL grids.
    assert(g_depthless_miss == g_frame_index && g_grid_depth_miss != g_frame_index);
    g_current_shader = HEAT_HAZE_SHADER;
    g_shader_override = -1;
    g_bound_tex[0] = 6;
    MarkTextureWritten(6);
    g_last_copy = {1, 6, g_scene_w, g_scene_h, g_textures[1].write_serial, g_textures[6].write_serial};
    g_state = {true, false, GL_LEQUAL};
    assert(BeginActiveScene() && g_grid_readonly_depth && !g_scene_depthless);
    assert(attached == &z && depth_load && depth_store == SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
    MikuPan_GPUFlushRenderPass();
    // Depthless stays suppressed on the same frame until its own cooldown expires.
    g_current_shader = 0;
    g_state = {true, false, GL_ALWAYS};
    assert(BeginActiveScene() && !g_scene_depthless && !g_grid_readonly_depth && attached == &z);
    MikuPan_GPUFlushRenderPass();
    resume();
    g_state = {true, true, GL_ALWAYS};
    assert(BeginActiveScene() && attached == &z && depth_load && tile_z == 73);
    MikuPan_GPUFlushRenderPass();
    resume();
    const auto serial = g_textures[1].write_serial;
    MikuPan_GPUClearDepth();
    assert(attached == &z && depth_load && tile_z == 0 && g_textures[1].write_serial == serial);
    MikuPan_GPUFlushRenderPass();
    assert(!z);
    resume();
    dq::pending = true;
    MikuPan_GPUResolveSceneForPresent();
    assert(dq::probes == 1 && dq::observed == 73 && !g_in_scene && z == 73);
    // A temporal copy must keep Z attached even before DQ is queued.
    g_pipeline.temporal.resume = true;
    g_frame_index += kGridDepthRetryFrames;
    assert(BeginActiveScene() && attached == &z && g_grid_readonly_depth);
    assert(depth_load && depth_store == SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
    tile_z = -2; // must not reach backing storage
    MikuPan_GPUFlushRenderPass();
    assert(z == 73);
    // Hall: already queued probes share the resumed pass through present.
    g_pipeline.temporal.resume = true;
    g_frame_index += kGridDepthRetryFrames;
    dq::pending = true;
    const int before = g_perf.scenes_begun;
    for (int i = 0; i < 7; ++i) assert(BeginActiveScene() && attached == &z);
    MikuPan_GPUResolveSceneForPresent();
    assert(g_perf.scenes_begun == before + 1 && dq::probes == 2 && dq::observed == 73);
    start();
    assert(BeginActiveScene() && attached == &z && !depth_load && !g_scene_depthless);
    MikuPan_GPUFlushRenderPass();
    fail_begin = true;
    assert(!BeginActiveScene() && !g_scene_depthless);
    fail_begin = false;
    g_textures[6].width = 320;
    g_textures[6].height = 192;
    assert(MikuPan_GPUCopyTexture(3, 6, 960, 544));
    assert(g_last_copy.w == 320 && g_last_copy.h == 192);
    const int copies = blits;
    assert(MikuPan_GPUCopyTexture(3, 6, 320, 192) && blits == copies);
    for (unsigned id : {0u, 3u, unsigned(kMaxTextures), ~0u}) {
        g_copy_reason = 1;
        assert(!MikuPan_GPUCopyTexture(3, id, 320, 192) && !g_copy_reason);
    }
    g_textures[6].height = 0;
    assert(!MikuPan_GPUCopyTexture(3, 6, 320, 192) && blits == copies);
    g_textures[6] = {};
    g_pipeline.copy = false;
    g_frame_index = 0;
    const bool fallback = blurHud(false);
    const bool predicted = blurHud(true);
    assert(fallback && predicted);
    // Conversely, a real grid miss must not delay the next temporal attempt.
    MarkTextureWritten(6);
    g_last_copy = {1, 6, 960, 544, g_textures[1].write_serial, g_textures[6].write_serial};
    assert(prepareDraw() && g_grid_readonly_depth && !g_pipeline.temporal_readonly);
    g_state.depth_write = true;
    assert(prepareDraw() && g_grid_depth_miss == g_frame_index);
    MikuPan_GPUFlushRenderPass();
    g_current_shader = 0;
    g_state = {false, false, GL_ALWAYS};
    MikuPan_VitaResumeBlur(true);
    assert(prepareDraw() && g_grid_readonly_depth);
    MikuPan_GPUFlushRenderPass();
    assert(!g_pipeline.temporal_readonly);
    captureFailures();
    for (unsigned mode : {0u,2u,6u})
        for (unsigned mask : {0u,0x200u,0x400u,0x800u})
            prologue(mode,mask);
    mirrorHistory();
    gridHistory();
}
'''
        self.compile_and_run("test_opt60_deferred_scene", harness)
        for func in ("GPUBeginFrame", "GPUShutdown", "GPUDestroyInternalBuffer"):
            self.assertIn("ResetDeferredSceneClear();", section(code, "void MikuPan_" + func + "(void)", "\n}"))
        self.assertIn("g_depthless_miss = 0u - kGridDepthRetryFrames;",
                      section(code, "void MikuPan_GPUDestroyInternalBuffer(void)", "\n}"))

    def test_multi_rect_copy_scene(self):
        # Use the real planner, serial checks and blit loop. Only GXM calls
        # are mocked, with one colour value per tile to detect missed writes.
        import test_vita_grid as grid
        grid.generate(self.work)
        driver = (TOOLS / "test_vita_grid.cpp").read_text(encoding="utf-8")
        prefix = driver[:driver.index("static int BlitTexQuad(")]
        prefix = prefix.replace("struct Texture {", "struct Texture { int rt, color_surf; bool is_render_target = true;")
        prefix = prefix.replace("int copy_reasons[", "int scenes_begun, copy_scene_ticks, copy_reasons[")
        blit = section(self.code, "static int BlitTexQuad(", 'extern "C" unsigned int MikuPan_VitaGpuPrefilterFinderBlur')
        harness = prefix + r'''
using TextureEntry = Texture;
using GxmFsId = int;
using SceGxmNotification = int;
using SceGxmVertexProgram = int;
using SceGxmFragmentProgram = int;
using SceGxmProgramParameter = int;
enum { VS_SPRITE, FS_FINDER_BLUR_PREFILTER, SCE_GXM_COLOR_MASK_ALL, SCE_GXM_REGION_CLIP_OUTSIDE,
       SCE_GXM_CULL_NONE, SCE_GXM_DEPTH_FUNC_ALWAYS, SCE_GXM_DEPTH_WRITE_DISABLED,
       SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, MIKUPAN_GPU_TARGET_SCREEN_COPY };
static int g_ctx, g_clear_quad_idx, begins, ends, draws, fail_draw, clip[4], blit_fault;
static bool g_trace_mark_scenes;
static struct { struct { int *p; } uTextureSize; } g_fs_params[16];
static bool EnsureRenderTargetCreated(Texture *) { return true; }
static bool EnsureSceneClear() { return true; }
static int FlushRenderPassWithTrace(void *) { return 0; }
static int SDL_GetPerformanceCounter() { return 0; }
static void PerfAddTicks(...) {}
static void MikuPan_DiagLog(...) {}
static void TraceSceneBegin(...) {}
static void InvalidateDrawCache() {}
static int sceGxmBeginScene(...) { assert(begins == ends); if (blit_fault==1) return -1; ++begins; return 0; }
static int sceGxmEndScene(...) { ++ends; return blit_fault==2 ? -1 : 0; }
static int EndGxmScene(...) { assert(false); return -1; }
static void *AllocRing(size_t n, unsigned) { assert(n <= sizeof(ring)); return ring; }
static void CopyToGpuMemory(void *d, const void *s, size_t n) { memcpy(d,s,n); }
static int *GetOrCreateVertexProgram(...) { return &g_ctx; }
static int *GetOrCreateFragmentProgram(...) { return &g_ctx; }
static void sceGxmSetViewport(...) {}
static void sceGxmSetRegionClip(int, int, int x, int y, int r, int b) {
    assert(!(x%32) && !(y%32) && r%32 == 31 && b%32 == 31);
    clip[0] = x; clip[1] = y; clip[2] = r; clip[3] = b;
}
static void sceGxmSetCullMode(...) {}
static void sceGxmSetFrontDepthFunc(...) {}
static void sceGxmSetFrontDepthWriteEnable(...) {}
static void sceGxmSetVertexProgram(...) {}
static void sceGxmSetFragmentProgram(...) {}
static int sceGxmReserveFragmentDefaultUniformBuffer(...) { return -1; }
static int sceGxmSetUniformDataF(...) { return -1; }
static bool BindSamplerSlot(int slot, unsigned id, bool nearest) { return blit_fault!=3 && !slot && id == scene && !nearest; }
static int sceGxmSetVertexStream(...) { return blit_fault==4 ? -1 : 0; }
static int DrawGxm(...) {
    assert(begins == ends + 1);
    if (++draws == fail_draw) return -1;
    for (int y = clip[1]; y <= clip[3]; y += 32)
        for (int x = clip[0]; x <= clip[2]; x += 32) {
            const unsigned i = (y/32)*30 + x/32;
            colours[scratch].at(i) = colours[scene].at(i);
        }
    return 0;
}
''' + blit + "\n" + section(driver, '#include "grid_gpu.inc"', 'static void bounds()') + r'''
int main() {
    for (blit_fault=1;blit_fault<=4;++blit_fault) {
        reset();
        assert(!copy(quad(.25f,.25f)));
        assert(!accepted && begins==ends && !g_screen_copy_reuse.valid);
    }
    blit_fault=0;
    const auto warp = MIKUPAN_SCREEN_COPY_REASON_DEFORM;
    const auto screen = quad(0,0,1), left = quad(.02f,.02f), right = quad(.88f,.88f);
    auto prepare = [&] {
        reset();
        begins = ends = draws = fail_draw = 0;
        MikuPan_ScreenCopyPhaseBeginIg2();
        assert(copy(left));
        tracked(left);
        assert(copy(right));
        tracked(right);
        assert(begins == 1 && draws == 1 && ends == 1);
    };
    prepare();
    assert(copy(screen, warp) && begins == 2 && ends == 2 && draws == 3);
    assert(colours[scratch] == colours[scene] && g_last_copy.partial);
    assert(!MikuPan_VitaGpuCopyIsCurrent(scene, scratch));
    assert(MikuPan_GPUCopyTexture(scene, scratch, 960, 544) && begins == 3);
    g_pending_clear_depth = true;
    assert(MikuPan_GPUCopyTexture(scene, scratch, 960, 544) && begins == 3 && g_pending_clear_depth);
    g_pending_clear_depth = false;
    prepare();
    fail_draw = 3; // A failure on clip two must force a complete retry.
    assert(copy(screen, warp) && begins == 3 && ends == 3 && draws == 4);
    assert(colours[scratch] == colours[scene] && !g_last_copy.partial);
    // Partial commit failure: rect 1 drew into scratch, so dst serial must still advance.
    {
        reset();
        begins = ends = draws = 0;
        float two[2][4] = {{.02f,.02f,.05f,.05f}, {.88f,.88f,.92f,.92f}};
        const uint32_t before_serial = g_textures[scratch].write_serial;
        fail_draw = 2;
        assert(!MikuPan_VitaGpuTryGridCopy(scene, scratch, 960, 544, two, 2,0,0));
        assert(draws == 2 && g_textures[scratch].write_serial != before_serial);
        fail_draw = 0;
    }
    for (int i = 0; i < 4; ++i) {
        prepare();
        if (i == 0) MarkTextureWritten(scene);
        if (i == 1) MarkTextureWritten(scratch);
        if (i == 2) tracked(screen);
        assert(copy(screen, warp, i == 3 ? MIKUPAN_SCREEN_COPY_SAMPLE_ANY : both));
        assert(!g_last_copy.partial && draws == 2 && colours[scratch] == colours[scene]);
    }
    uint16_t t[4 * LastCopy::kMaxGridRects];
    float bridge[][4] = {{.01f,.1f,.1f,.2f}, {.2f,.1f,.3f,.2f}, {.09f,.1f,.21f,.2f}};
    assert(GridCopyRects(t, bridge, 3, 960, 544) && t[0] == 0 && t[2] >= 288 && !t[6]);
    float strips[][4] = {{0,0,.37f,1}, {.63f,0,1,1}};
    assert(!GridCopyRects(t, strips, 2, 960, 544)); // Each small enough, sum > 75%.
    strips[0][2] = .36f;
    strips[1][0] = .64f;
    assert(GridCopyRects(t, strips, 2, 960, 544));
    float edge[][4] = {{0,0,.74f,1}};
    assert(GridCopyRects(t, edge, 1, 1024, 512) && t[2] == 767); // exactly 75%
    edge[0][2] = .75f;
    assert(!GridCopyRects(t, edge, 1, 1024, 512));
    bridge[1][2] = NAN;
    assert(!GridCopyRects(t, bridge, 3, 960, 544));
    assert(!GridCopyRects(t, nullptr, 1, 960, 544) && !GridCopyRects(t, strips, 9, 960, 544));
    float eight[8][4];
    for (int i=0; i<8; ++i) {
        eight[i][0] = .02f + .12f*i; eight[i][2] = eight[i][0] + .02f;
        eight[i][1] = .2f; eight[i][3] = .21f;
    }
    reset();
    const int base = draws, start = begins;
    assert(MikuPan_VitaGpuTryGridCopy(scene, scratch, 960, 544, eight, 8,0,0));
    assert(draws == base + 8 && begins == start + 1 && begins == ends);
}
'''
        self.compile_and_run("test_opt60_grid_blit", harness, mesh_mock=True)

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
        # This fixture omits the light setters that consume the alias flag.
        cache = cache.replace("static bool g_lights_exposed = false;", "")
        words = section(self.code, "static inline bool WordsEqual",
                        "static inline void WordsCopy")
        bind = section(self.code, "static bool BindSamplerSlot",
                       "static SpotClip::Box *const")
        harness = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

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
static SceGxmTexture bound[16];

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
    if (!BindSamplerSlot(2, 1, false) || !BindSamplerSlot(2, 1, false) || set_calls != 1)
        return fail("third movie sampler must hit the cache");
    for (int unit : {3, 15}) {
        reset_counts();
        if (!BindSamplerSlot(unit, 2, false) || !BindSamplerSlot(unit, 2, false) ||
            set_calls != 2 || bound[unit].word[3] != 32 || g_dc.tex_valid != (1u << 2))
            return fail("higher units must bind directly without disturbing cached units");
    }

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
        self.assertIn("const bool grid_read_only = temporal_read_only || (ds && !depth_only_clear && CanReadGridDepth());", begin)
        self.assertIn("if (depthless)\n        ds = nullptr;", begin)
        self.assertIn("sceGxmDepthStencilSurfaceSetForceStoreMode(", begin)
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
        self.assertIn("const bool outside=no_special && n_spots &&\n                    OutsideAllSpots(**out_spots,n_spots==2 ? &mask : nullptr);", select)
        self.assertIn("if (outside)\n                    *out_fs = needs_cutout ? FS_MESH_CUTOUT_FAST : FS_MESH_OPAQUE_FAST;", select)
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

        outside = section(self.bounds, "static unsigned Mask(",
                          "} // namespace SpotClip")
        self.assertIn("if (!box.stride || s.count < 1 || s.count > 2 || !mv) return all;", outside)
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
