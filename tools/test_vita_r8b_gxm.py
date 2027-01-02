#!/usr/bin/env python3
"""Exercise the profiled EU GXM selector, grid uploads and window counters."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

import test_vita_mesh_shaders as mesh


DEFERRED = r"""
#include <cstdarg>
static char deferred[768];
static uint32_t g_frame_index;
static void MikuPan_DiagLogDeferred(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(deferred, sizeof(deferred), fmt, ap);
    va_end(ap);
}
"""


def perf_driver(gpu):
    driver = (mesh.TOOLS / "test_vita_mesh_gxm.h").read_text(encoding="utf-8")
    driver = driver.replace("static uint32_t g_frame_index;", "")
    driver = driver.replace('#include "gxm_types.inc"', DEFERRED + '#include "gxm_types.inc"')
    mock = mesh.section(driver, "static struct {\n    unsigned uniform_uploads,", "static bool BeginActiveScene")
    perf = mesh.section(gpu, "static constexpr int kCopyReasonCount", "/* --- GXM core objects")
    perf = perf.replace("int MikuPan_IsMirrorReflectionPass(void);", "")
    return driver.replace(mock, PROFILE + perf)


# Reuse the mock driver and packaged shader layouts. Supply the actual perf
# counters instead of the driver's small non-profile subset.
PROFILE = r"""
static bool g_in_scene = true, g_pending_clear_color, g_pending_clear_depth;
static unsigned g_live_buffers;
static uint64_t SDL_GetPerformanceFrequency() { return 1000000; }
static uint64_t SDL_GetPerformanceCounter() { return 0; }
static unsigned long long MikuPan_MeshCache_GetInsertCount() { return 0; }
"""

def lighting_driver():
    # Compile the actual producer as a different translation unit, including
    # its weak reference to the private GXM entry point.
    root = mesh.ROOT / "src/mikupan"
    types = (root / "mikupan_types.h").read_text(encoding="utf-8")
    light = (root / "rendering/mikupan_lighting.cpp").read_text(encoding="utf-8")
    return r"""
#include <cglm/cglm.h>
#include <cstring>
#define __vita__ 1
#define MIKUPAN_USE_GXM_BACKEND 1
#define MIKUPAN_PACKED
using sceVu0FVECTOR = float[4];
struct SgLIGHT {
    float direction[4], pos[4], diffuse[4], intens, intens_b, power;
    int Enable, SEnable;
};
struct LIGHT_PACK {
    float ambient[4];
    int parallel_num, point_num, spot_num;
    SgLIGHT parallel[3], point[3], spot[3];
};
int loadbw_flg, MikuPan_SgLightEpoch;
bool mikupan_hidden_game_tick;
mat4 WorldView = GLM_MAT4_IDENTITY_INIT;
struct MikuPan_PipelineInfo { struct { unsigned id; } buffers[1]; };
constexpr int LIGHTING_DATA = 0;
MikuPan_PipelineInfo *MikuPan_GetPipelineInfo(int) { static MikuPan_PipelineInfo p{}; return &p; }
void MikuPan_GPUUpdateUniformCPUBuffer(unsigned, unsigned, const void *);
""" + mesh.section(types, "typedef struct MIKUPAN_PACKED", "MIKUPAN_PACKED_STRUCT_END") + "\n" + \
        mesh.section(light, "#define MIKUPAN_MAX_LIGHTS", "void MikuPan_SetMaterial(") + r"""
const MikuPan_LightData &bake(int change) {
    static LIGHT_PACK lp{};
    static float ambient[4]{}, par[3][4]{{32,0,0,128}}, color[3][4]{{64}}, spec[3][4]{};
    static float point[4]{2}, spot[4]{3}, cone[4]{.75f}, scale[4]{4};
    static int point_ids[3]{}, spot_ids[3]{};
    if (change == 1) {
        lp.point_num = lp.spot_num = 2;
        lp.point[1].pos[0] = 3;
        lp.spot[1].direction[1] = 1;
        float eye[4] = {0,0,-1};
        MikuPan_SetupAmbientLighting(&lp, eye);
    }
    if (change == 2) point[0] += 1;
    if (change == 3) spot[0] += 1;
    if (change == 4) par[0][3] = 64;
    if (change == 5) { point_ids[0] = 1; spot_ids[0] = 1; }
    if (change == 6) { WorldView[3][0] = 7; MikuPan_InvalidateLightView(); }
    if (change == 7) loadbw_flg ^= 1;
    if (change == 9) point_ids[0] ^= 1;
    if (change == 10) spot_ids[0] ^= 1;
    MikuPan_SetBakedLighting(0, change == 8 ? nullptr : ambient, par, spec,
                              1, point_ids, color, spec, point, 1, spot_ids, color, spec, spot, cone, scale);
    return mikupan_light_data;
}
"""


CHECKS = r"""
const MikuPan_LightData &bake(int);
static void dirty_lights() {
    auto check = [](int change, unsigned comparisons) {
        light_checks = 0;
        auto &cpu = bake(change);
        assert(!memcmp(&cpu, &g_lights, sizeof(cpu)) && light_checks == comparisons);
    };
    check(1, 4); // Setup and first complete packet.
    check(0, 0);
    auto l = g_lights_gen, s = g_spots_gen, a = g_surface_gen;
    check(2, 1);
    assert(g_lights_gen == l + 1 && g_spots_gen == s && g_surface_gen == a);
    check(3, 1);
    assert(g_lights_gen == l + 1 && g_spots_gen == s + 1 && g_surface_gen == a);
    check(4, 0);
    assert(g_surface_gen == a + 1 && g_lights.uMaterialAlpha[0] == .5f);
    for (int change : {5,6,7,8,0}) check(change, 2);
    check(0, 0);
    l = g_lights_gen; s = g_spots_gen; a = g_surface_gen;
    check(9, 1); // Point ID change checks only the light section.
    assert(g_lights_gen == l + 1 && g_spots_gen == s && g_surface_gen == a);
    check(10, 1); // Spot ID change checks only the spot section.
    assert(g_lights_gen == l + 1 && g_spots_gen == s + 1 && g_surface_gen == a);
    check(0, 0);
    g_target = MIKUPAN_GPU_TARGET_MIRROR;
    check(0, 2);
    g_target = MIKUPAN_GPU_TARGET_SCENE;
    check(0, 2);
    InvalidateDrawCache();
    check(0, 2);
    lights(lighting(3,3));
    check(0, 2);
    check(0, 0);
    auto *alias = MikuPan_GPULightData();
    alias->uAmbient[1] = -0.f;
    check(0, 0);
    alias->uSpotPower[0][0] = 123;
    alias->uMaterialAlpha[0] = .125f;
    check(0, 0);
    // Retained alias already contains the next packet's value. The GPU
    // image still has the old power and must be invalidated anyway.
    s = g_spots_gen;
    alias->uSpotPower[0][0] += 1;
    check(3, 0);
    assert(g_spots_gen == s + 1);
}

static void pair_layouts() {
    // Emulate both packaged revisions, independent of which GXP is installed.
    for (auto &p : programs) {
        if (string(p.name) != "heat_pair_f") continue;
        const auto original = p;
        for (int layout : {0, 1, 2, 3}) {
            reset();
            p = original;
            for (auto it = p.fields.begin(); it != p.fields.end(); ) {
                if (it->kind != 2) it = p.fields.erase(it);
                else ++it;
            }
            p.bytes = layout == 0 ? 0 : 16;
            if (layout == 1 || layout == 3)
                p.fields.push_back({"uRenderSize", 1, 4, 1, 0});
            assert(!MikuPan_InitShaders());
            if (layout == 2) {
                // Non-zero default uniform buffer without uRenderSize must be rejected.
                assert(!g_heat_ready[FS_HEAT_PAIR]);
                setup_heat(2);
                verify_heat("heat_deform_color_f", true);
                continue;
            }
            assert(g_heat_ready[FS_HEAT_PAIR]);
            setup_heat(2);
            const auto writes = thermal_uniforms;
            const auto before = gpu; // Shader init probes SDK uniform offsets.
            if (layout == 3) {
                fault.allocation = 1;
                verify_heat("heat_haze_f", true);
                assert(!g_heat_ready[FS_HEAT_PAIR]);
                continue;
            }
            verify_heat("heat_pair_f", true);
            assert(thermal_uniforms - writes == unsigned(layout == 1));
            if (layout != 1) {
                assert(gpu.bound[1] == before.bound[1] && gpu.reserved[1] == before.reserved[1]);
                assert(gpu.sdk_writes == before.sdk_writes);
                assert(!g_fs_uni[FS_HEAT_PAIR].inited && !g_dc.fs_uniforms);
            }
        }
        reset();
        p = original;
        fault.patch = p.name;
        assert(!MikuPan_InitShaders());
        setup_heat(2);
        verify_heat("heat_haze_f", true);
        assert(!g_heat_ready[FS_HEAT_PAIR]);
        return;
    }
    assert(false);
}

static void grid(int cols, int rows) {
    setup_heat(2);
    const int nv = (cols+1)*(rows+1), ni = 6*cols*rows;
    const unsigned vb = nv*12*sizeof(float), ib = ni*sizeof(uint16_t);
    assert(OpaqueHeatGrid::vertexSize(vb) && !OpaqueHeatGrid::vertexSize(vb-1));
    std::vector<float> v(nv*12, 1.f);
    std::vector<uint16_t> i;
    for (int y=0; y<rows; ++y) for (int x=0; x<cols; ++x) {
        const int a = y*(cols+1)+x, b = a+cols+1;
        for (int k : {a,b,a+1,a+1,b,b+1}) i.push_back(k);
    }
    assert(i.size() == size_t(ni) && i.back() == nv-1);
    std::vector<uint8_t> bytes(vb+ib+16);
    auto *dst = bytes.data();
    g_buffer_data[1] = dst;
    g_buffer_data[2] = dst+vb;
    auto upload = [&] {
        g_opaque_grid.uploaded(dst, vb, v.data());
        g_opaque_grid.uploaded(dst+vb, ib, i.data());
    };
    auto match = [&] { return g_opaque_grid.matches(1, true, ni, true, nullptr); };
    upload();
    assert(match());
    verify_heat("heat_pair_f", match());
    assert(g_program_draws[FS_HEAT_PAIR] == 1);
    assert(!g_opaque_grid.matches(1, true, ni == 2304 ? 4608 : 2304, true, nullptr));
    assert(!g_opaque_grid.matches(1, true, ni, false, nullptr));
    assert(!g_opaque_grid.matches(1, true, ni, true, dst));
    assert(!g_opaque_grid.matches(1, false, ni, true, nullptr));
    MikuPan_GPUSetDepthFunc(GL_LEQUAL);
    verify_heat("heat_deform_color_f", match());
    setup_heat(2, 1);
    verify_heat("heat_haze_f", match());
    setup_heat(2);
    ++g_frame_index;
    assert(!match());
    for (int p : {0,nv/2,nv-1}) for (int k=0; k<12; ++k) {
        float &f = v[p*12+k];
        f = NAN;
        upload();
        assert(!match());
        if ((k>=4 && k<=7) || k==11) {
            f = std::nextafter(1.f,0.f);
            upload();
            assert(!match());
        }
        f = 1.f;
    }
    for (int p : {0,ni/2,ni-1}) {
        auto save = i[p];
        i[p] = nv;
        upload();
        assert(!match());
        i[p] = save;
    }
    g_opaque_grid.uploaded(dst, vb, v.data());
    g_opaque_grid.uploaded(dst+vb+16, ib, i.data());
    assert(!match());
    g_opaque_grid.uploaded(dst, vb, v.data());
    g_opaque_grid.uploaded(dst+vb, ni == 2304 ? 9216 : 4608, i.data());
    assert(!match());
    g_opaque_grid.uploaded(dst, vb, v.data());
    ++g_frame_index;
    g_opaque_grid.uploaded(dst+vb, ib, i.data());
    assert(!match());
    upload();
    assert(match());
    g_buffer_data[2] = dst;
    assert(!match());
    g_opaque_grid = {};
}

static void cones() {
    struct Pair {
        int count = 3;
        SpotClip::Cone cone[2]{};
        float pos[2][4]{}, dir[2][4]{};
    } pair;
    mesh(2, true);
    float mv[16]{};
    mv[0] = mv[5] = mv[10] = mv[15] = 1;
    MikuPan_GPUSetMatrix4("modelView", mv);
    float positions[] = {-1,-1,12, 1,1,13};
    SpotClip::Build(g_spot_bounds[1], positions, sizeof(positions), 12);
    SpotClip::Cone extra{.8f,.6f};
    assert(!SpotClip::Outside(g_spot_bounds[1], mv, pair, &extra));
    for (bool cut : {false,true}) for (int n : {1,2,3}) {
        g_textures[1].has_cutout = cut;
        auto l = lighting(2,n);
        const string full = n == 1 ? "spot1" : n == 2 ? "spot2du" : "spot3du";
        for (int hits=0; hits<(1<<n); ++hits) {
            for (int j=0; j<n; ++j) l.uSpotPos[j][2] = hits & (1<<j) ? 30.f : 0.f;
            lights(l);
            const auto *s = ActiveSpots();
            assert(OutsideAllSpots(*s) == !hits && s->count == n);
            if (n==2 && (hits==1 || hits==2)) {
                active={hits-1};
                mesh_draw(2,"diff","spot1du",cut);
                active={0,1};
            } else mesh_draw(2, hits ? "diff" : "diffflat", hits ? full : "fast", cut);
            g_target = MIKUPAN_GPU_TARGET_MIRROR;
            mesh_draw(2, "diff", full, cut);
            g_target = MIKUPAN_GPU_TARGET_WINDOW;
            assert(!OutsideAllSpots(*s));
            g_target = MIKUPAN_GPU_TARGET_SCENE;
            g_shader_override = MESH_0x12_SHADER;
            assert(!OutsideAllSpots(*s));
            g_shader_override = -1;
        }
    }
    for (int j=1; j<=3; ++j) assert(g_clipped_spots[j] == 2);
    auto l = lighting(2,3);
    for (int j=0; j<3; ++j) {
        auto invalid = l;
        invalid.uSpotIntens[j][0] = NAN;
        lights(invalid);
        assert(!OutsideAllSpots(*ActiveSpots()));
    }
    lights(l);
    assert(OutsideAllSpots(*ActiveSpots()));
    mv[5] = NAN;
    MikuPan_GPUSetMatrix4("modelView", mv);
    assert(!OutsideAllSpots(*ActiveSpots()));
}

static void colors() {
    mesh(2, true);
    auto l = lighting(0,3);
    for (auto &rgb : l.uSpotDiffuse) rgb[0] = rgb[1] = rgb[2];
    l.uAmbient[0] = l.uAmbient[1] = l.uAmbient[2];
    float color[] = {.5f,.5f,.5f, .1f,.1f,.1f};
    g_buffer_gray_color[4] = StaticColorsAreGray(color, sizeof(color));
    MikuPan_GPUSetInt("uBlackWhiteMode", 1);
    lights(l);
    mesh_draw(2,"amb","spot3du");
    color[5] = 1.f; // Blue emissive vertex on a static mesh.
    g_buffer_gray_color[4] = StaticColorsAreGray(color, sizeof(color));
    mesh_draw(2,"amb","spot");
    g_buffer_gray_color[4] = true;
    l.uSpotDiffuse[2][2] += .3f;
    lights(l);
    mesh_draw(2,"amb","spot");
    l.uSpotCount[0] = 2;
    lights(l);
    mesh_draw(2,"amb","spot2du");
    l.uAmbient[2] += .2f;
    lights(l);
    mesh_draw(2,"amb","spot2");
    MikuPan_GPUSetBlackWhiteTexel(1);
    MikuPan_GPUSetInt("uBlackWhiteMode", 0);
    mesh_draw(2,"amb","spot2");
    setup_heat(2);
    g_current_shader = SPRITE_SHADER;
    GxmVsId vs;
    GxmFsId fs;
    const PackedSpots *s;
    for (int soft : {0,1}) for (float neg : {0.f,.5f}) {
        g_uniforms.uPadFlags[2] = soft;
        g_uniforms.uParams1[1] = neg;
        SelectPrograms(&vs,&fs,&s);
        assert(fs == (soft || neg > 0 ? FS_SPRITE : FS_SPRITE_FAST));
    }
}

static void uniforms_and_alpha() {
    mesh(2);
    auto l = lighting(2,3);
    lights(l);
    MikuPan_GPUSetInt("uBlackWhiteMode", 1);
    mesh_draw(2,"diff","spot");
    auto gen = g_fog_gen;
    assert(g_dc.raster_has_depth == 1);
    MikuPan_GPUSetDepthWrite(1);
    MikuPan_GPUSetDepthFunc(GL_LEQUAL);
    MikuPan_GPUSetCullBack();
    MikuPan_GPUSetFillLine(0);
    assert(g_dc.raster_has_depth == 1);
    MikuPan_GPUSetCullNone();
    MikuPan_GPUSetCullNone();
    assert(g_dc.raster_has_depth == -1);
    MikuPan_GPUSetCullBack();
    assert(g_dc.raster_has_depth == -1);
    float fog[4];
    memcpy(fog, g_uniforms.uFog, sizeof(fog));
    MikuPan_GPUSetVec4("uFog", fog);
    assert(g_fog_gen == gen);
    const auto uploads = g_perf.uniform_uploads;
    mesh_draw(2,"diff","spot");
    assert(uploads == g_perf.uniform_uploads);
    fog[3] = 0.f; // -0 to +0 must invalidate, even under numeric equality.
    MikuPan_GPUSetVec4("uFog", fog);
    assert(g_fog_gen == gen+1);
    mesh_draw(2,"diff","spot");
    l.uMaterialAlpha[0] = .5f;
    lights(l);
    mesh_draw(2,"diff","spot",false,true);
    MikuPan_GPUSetInt("uShadowEnabled", 1);
    mesh_draw(2,"","",false,true);
    l.uSpotCount[0] = 0;
    lights(l);
    mesh_draw(2,"","",false,true);
    auto &t = g_textures[1];
    uint8_t pixels[24]{};
    pixels[3] = 0;
    pixels[7] = 255;
    pixels[15] = 1;
    auto scan = [&] {
        ScanRgba8AlphaFlags(pixels, 12, 2, 2, &t.has_cutout, &t.has_semi_alpha);
    };
    l.uMaterialAlpha[0] = 1;
    lights(l);
    for (int a : {1,2,127,244,245,255}) {
        pixels[19] = a;
        scan();
        assert(t.has_cutout && t.has_semi_alpha == (a>=2 && a<245));
        assert(!MeshBlendIsNoop(false) && MeshBlendIsNoop(true) == !t.has_semi_alpha);
    }
    assert(BindSamplerSlot(0,1,false) && gpu.texture[0].id == 1);
    auto white = g_white_tex_id;
    g_white_tex_id = kMaxTextures;
    assert(!BindSamplerSlot(0,0,false));
    g_white_tex_id = white;
}

static void profile() {
    char text[1024];
    g_perf.other_draws = 22;
    g_program_draws[FS_MESH_SHADOW_CASTER] = 2;
    g_program_draws[FS_SHADOW_SIL] = 3;
    g_program_draws[FS_SHADOW_RECV] = 7;
    for (auto id : {FS_POSTPROCESS_FAST, FS_POSTPROCESS, FS_POSTPROCESS_GRADE,
                    FS_POSTPROCESS_NEGATIVE, FS_POSTPROCESS_BAND, FS_POSTPROCESS_INVERT128})
        ++g_program_draws[id];
    g_program_draws[FS_MESH_MIRROR] = 4;
    g_program_draws[FS_MESH_OPAQUE_SPOT2DU] = 80;
    g_program_draws[FS_MESH_CUTOUT_SPOT2DU] = 6;
    g_program_draws[FS_MESH_OPAQUE_SPOT2SU] = 2;
    g_program_draws[FS_MESH_OPAQUE_SPOT3DU] = 12;
    g_program_draws[FS_MESH_CUTOUT_SPOT3DU] = 4;
    g_program_draws[FS_SPRITE_FAST] = 14;
    g_program_draws[FS_HEAT_PAIR] = 1;
    g_clipped_spots[2] = 16;
    g_program_draws[FS_MESH_CUTOUT_SPOT2] = 4;
    MikuPan_GxmConsumePerfDetail(text,sizeof(text),2);
    assert(strstr(text,"oth=11 ") && strstr(text,"othd=2.5/3.5/3.0/2.0 s2du=43.0 s3du=8.0 sprf=7.0 hp=0.5 clip=0.0/8.0/0.0 s2=2.0"));
    MikuPan_GxmConsumePerfDetail(text,sizeof(text),1);
    assert(strstr(text,"othd=0.0/0.0/0.0/0.0 s2du=0.0 s3du=0.0 sprf=0.0 hp=0.0 clip=0.0/0.0/0.0 s2=0.0"));
    char tiny[2] = {'x','y'};
    MikuPan_GxmConsumePerfDetail(tiny,1,0);
    assert(!tiny[0] && tiny[1]=='y');
}

int main(int argc, char **argv) {
    assert(argc == 2);
    reset();
    assert(!MikuPan_InitShaders());
    const string suite = argv[1];
    if (suite == "layouts") pair_layouts();
    else if (suite == "large") grid(32,24);
    else if (suite == "small") grid(24,16);
    else if (suite == "cones") cones();
    else if (suite == "colors") colors();
    else if (suite == "profile") profile();
    else if (suite == "uniforms") uniforms_and_alpha();
    else if (suite == "dirty") dirty_lights();
    else return 2;
    reset();
}
"""


class GxmRound8(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="vita-r8b-")
        cls.addClassCleanup(temp.cleanup)
        work = Path(temp.name)
        mesh.generate(work)
        types = work / "gxm_types.inc"
        types.write_text(types.read_text(encoding="utf-8").replace(
            "static const SceGxmProgram programs[]", "static SceGxmProgram programs[]"), encoding="utf-8")
        renderer = work / "gxm_renderer.inc"
        text = renderer.read_text(encoding="utf-8")
        probe = mesh.function(text, "LightSectionChanged")
        renderer.write_text("static unsigned light_checks;\n" + text.replace(
            probe, probe.replace("\n{", "\n{\n    ++light_checks;", 1)), encoding="utf-8")
        lighting = work / "lighting.cpp"
        lighting.write_text(lighting_driver(), encoding="utf-8")
        gpu = mesh.GPU.read_text(encoding="utf-8")
        (work / "test_vita_mesh_gxm.h").write_text(perf_driver(gpu), encoding="utf-8")
        tests = (mesh.TOOLS / "test_vita_mesh_shaders.cpp").read_text(encoding="utf-8")
        scan = mesh.section(gpu, "static void ScanRgba8AlphaFlags", "struct GxmIndexedImage")
        cpp = work / "r8b.cpp"
        cpp.write_text(tests[:tests.index("int main(")] + scan + CHECKS, encoding="utf-8")
        cls.exe = work / "r8b"
        cmd = shlex.split(os.environ.get("CXX", "c++"))
        cmd += ["-std=c++17", "-O1", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                "-DMIKUPAN_VITA_PERF_PROFILE=1", "-DMIKUPAN_VITA_MESH_REFRESH=1",
                "-I", str(work), "-I", str(mesh.TOOLS), "-I", str(mesh.GPU.parent)]
        if os.environ.get("MIKUPAN_SANITIZE"):
            cmd += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all",
                    "-fno-omit-frame-pointer"]
        deps = Path(os.environ.get("FFV_DEPS_DIR", Path.home() / "vita-j0/fatal-frame/deps"))
        subprocess.run(cmd + ["-I", str(deps / "cglm/include"), str(cpp), str(lighting),
                              "-o", str(cls.exe)], check=True)

    def test_baked_light_sections(self):
        subprocess.run([self.exe, "dirty"], check=True)

    def test_heat_pair_layouts(self):
        subprocess.run([self.exe, "layouts"], check=True)

    def test_grid_33x25(self):
        subprocess.run([self.exe, "large"], check=True)

    def test_grid_25x17(self):
        subprocess.run([self.exe, "small"], check=True)

    def test_cones(self):
        subprocess.run([self.exe, "cones"], check=True)

    def test_colored_lights_and_sprites(self):
        subprocess.run([self.exe, "colors"], check=True)

    def test_uniforms_and_cutouts(self):
        subprocess.run([self.exe, "uniforms"], check=True)

    def test_perf_window(self):
        subprocess.run([self.exe, "profile"], check=True)


if __name__ == "__main__":
    unittest.main()
