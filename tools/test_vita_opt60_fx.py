#!/usr/bin/env python3
"""Regression tests for the Vita 60 FPS screen-copy coalescing work."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

import test_vita_grid


TOOLS = Path(__file__).resolve().parent


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)].rstrip() + "\n"


def generate_neon(work):
    root = test_vita_grid.ROOT
    obj = (root / "engine/MikuPan/src/graphics/graph2d/effect_obj.cpp").read_text(encoding="utf-8")
    oth = (root / "engine/MikuPan/src/graphics/graph2d/effect_oth.cpp").read_text(encoding="utf-8")
    screen = (root / "engine/MikuPan/src/graphics/graph2d/effect_scr.cpp").read_text(encoding="utf-8")
    (work / "parts_mat4_neon.inc").write_text(
        section(obj, "typedef struct PartsMat4Neon", "\n#endif\n\nstatic int PartsDeformClipHasUsableW")
        + section(screen, "typedef struct { // 0x18\n\t/* 0x00 */ float rrr;", "} DEFWORK;")
        + "} DEFWORK;\n"
        + section(screen, "static void EffectScrWaveRow(", "\n#endif"),
        encoding="utf-8")
    (work / "effect_mat4_neon.inc").write_text(
        section(oth, "typedef struct EffectMat4Neon", "\n#endif\n\nstatic unsigned int EffectGetClipFlags"),
        encoding="utf-8")
    particles_inc = (
        section(oth, "void update_particles(PARTICLE", chr(10) + "void add_particle2") +
        section(oth, "/* lifetime and blife are small integers", chr(10) + "void sceVu0RotCameraMatrix")
    )
    (work / "effect_particles_neon.inc").write_text(particles_inc, encoding="utf-8")
    g2d = (root / "engine/MikuPan/src/graphics/graph2d/g2d_main.cpp").read_text(encoding="utf-8")
    g2d_end = chr(10) + "#endif" + chr(10) + chr(10) + "static void gra2dSubG2"
    (work / "g2d_share.inc").write_text(
        section(g2d, "static int gra2dNeedsSharedIg2ScreenCopy", g2d_end),
        encoding="utf-8")
    (work / "arm_neon.h").write_text(r'''#pragma once
struct float32x4_t { float v[4]; };
static inline float32x4_t vld1q_f32(const float *p) {
    float32x4_t r{{p[0], p[1], p[2], p[3]}}; return r;
}
static inline void vst1q_f32(float *p, float32x4_t a) {
    for (int i = 0; i < 4; ++i) p[i] = a.v[i];
}
struct float32x4x2_t { float32x4_t val[2]; };
struct float32x4x3_t { float32x4_t val[3]; };
static inline float32x4x2_t vld2q_f32(const float *p) {
    float32x4x2_t r;
    for (int i=0;i<8;i++) r.val[i%2].v[i/2]=p[i];
    return r;
}
static inline float32x4x3_t vld3q_f32(const float *p) {
    float32x4x3_t r;
    for (int i=0;i<12;i++) r.val[i%3].v[i/3]=p[i];
    return r;
}
static inline float32x4x2_t vuzpq_f32(float32x4_t a, float32x4_t b) {
    float32x4x2_t r;
    for (int i=0;i<4;i++) {
        r.val[i%2].v[i/2]=a.v[i];
        r.val[i%2].v[i/2+2]=b.v[i];
    }
    return r;
}
static inline float32x4_t vmulq_n_f32(float32x4_t a, float b) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] * b; return r;
}
static inline float32x4_t vaddq_f32(float32x4_t a, float32x4_t b) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] + b.v[i]; return r;
}
static inline float32x4_t vsubq_f32(float32x4_t a, float32x4_t b) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] - b.v[i]; return r;
}
static inline float32x4_t vmulq_f32(float32x4_t a, float32x4_t b) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] * b.v[i]; return r;
}
static inline float32x4_t vdupq_n_f32(float a) {
    float32x4_t r{{a, a, a, a}}; return r;
}
struct int32x4_t { int v[4]; };
struct uint32x4_t { unsigned int v[4]; };
static inline int32x4_t vcvtq_s32_f32(float32x4_t a) {
    int32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = (int)a.v[i]; return r;
}
static inline float32x4_t vcvtq_f32_s32(int32x4_t a) {
    float32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = (float)a.v[i]; return r;
}
static inline uint32x4_t vcltq_f32(float32x4_t a, float32x4_t b) {
    uint32x4_t r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] < b.v[i] ? 0xffffffffu : 0u; return r;
}
static inline float32x4_t vbslq_f32(uint32x4_t mask, float32x4_t a, float32x4_t b) {
    float32x4_t r;
    for (int i = 0; i < 4; ++i) {
        union { float f; unsigned int u; } av{{a.v[i]}}, bv{{b.v[i]}}, out{};
        out.u = (mask.v[i] & av.u) | (~mask.v[i] & bv.u);
        r.v[i] = out.f;
    }
    return r;
}
static inline float vgetq_lane_f32(float32x4_t a, int lane) {
    return a.v[lane];
}
static inline float32x4_t vsetq_lane_f32(float x, float32x4_t a, int lane) {
    a.v[lane] = x; return a;
}
''', encoding="utf-8")


class Opt60FxTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        cls.exe = cls.work / "opt60_fx"
        test_vita_grid.generate(cls.work)
        sprite = (test_vita_grid.ROOT /
                  "engine/MikuPan/src/mikupan/rendering/mikupan_sprite.cpp").read_text(encoding="utf-8")
        blend = section(sprite,
                        "static MikuPan_GPUBlendMode MikuPan_ScreenCopyBlendForHeatHaze",
                        "\nstatic void MikuPan_ApplyHeatHazeTriangleState")
        render = section(sprite,
                         "static void MikuPan_SetHeatCopyUniforms",
                         "\nvoid MikuPan_RenderScreenCopyTriangles3D(")
        copyfree = section(sprite,
                           "#ifdef __vita__\n#define MIKUPAN_COPY_FREE_MAX_VERTICES",
                           "\nstatic void MikuPan_RenderScreenCopyTriangles3DScreenPosMode")
        (cls.work / "opt60_render.inc").write_text(
            blend + "\n" + render + "\n" + copyfree, encoding="utf-8")
        command = shlex.split(os.environ.get("CXX", "c++"))
        command += ["-std=c++17", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                    "-I", str(cls.work), "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
        subprocess.run(command + [str(TOOLS / "test_vita_opt60_fx.cpp"), "-o", str(cls.exe)],
                       cwd=cls.work, check=True)

        generate_neon(cls.work)
        cls.neon_exe = cls.work / "opt60_neon"
        neon_command = shlex.split(os.environ.get("CXX", "c++"))
        neon_command += ["-std=c++17", "-O2", "-UNDEBUG", "-fno-fast-math", "-ffp-contract=off",
                         "-I", str(cls.work), "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            neon_command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
        subprocess.run(neon_command + [str(TOOLS / "test_vita_opt60_neon.cpp"), "-o", str(cls.neon_exe)],
                       cwd=cls.work, check=True)

    def test_ig2_ig31_coalescing(self):
        subprocess.run([self.exe, "ig2"], cwd=self.work, check=True)

    def test_contrast_carrying_bridge_battle(self):
        subprocess.run([self.exe, "contrast"], cwd=self.work, check=True)

    def test_localized_uniform_contrast_breaks_bridge(self):
        subprocess.run([self.exe, "localizedcontrast"], cwd=self.work, check=True)

    def test_nonuniform_contrast_breaks_bridge(self):
        subprocess.run([self.exe, "nonuniform"], cwd=self.work, check=True)

    def test_normal_aura_declines_scaled_bridge(self):
        subprocess.run([self.exe, "normalaura"], cwd=self.work, check=True)

    def test_finder_declines_scaled_bridge(self):
        subprocess.run([self.exe, "finder"], cwd=self.work, check=True)

    def test_fullscreen_noncontrast_breaks_scaled_bridge(self):
        subprocess.run([self.exe, "otherfullscreen"], cwd=self.work, check=True)

    def test_untracked_write_breaks_scaled_bridge(self):
        subprocess.run([self.exe, "contrastuntracked"], cwd=self.work, check=True)

    def test_photo_review_resets_scaled_bridge(self):
        subprocess.run([self.exe, "photoreview"], cwd=self.work, check=True)

    def test_ig2_localized_particles_keep_bridge(self):
        subprocess.run([self.exe, "particles"], cwd=self.work, check=True)

    def test_ig2_fullscreen_write_breaks_bridge(self):
        subprocess.run([self.exe, "fullscreen"], cwd=self.work, check=True)

    def test_ig2_untracked_write_breaks_bridge(self):
        subprocess.run([self.exe, "untracked"], cwd=self.work, check=True)

    def test_ig2_explicit_invalidation_breaks_bridge(self):
        subprocess.run([self.exe, "invalidate"], cwd=self.work, check=True)

    def test_damage_refresh_matches_full_copy(self):
        subprocess.run([self.exe, "damage"], cwd=self.work, check=True)

    def test_parts_deform_alone_stays_partial(self):
        subprocess.run([self.exe, "partial"], cwd=self.work, check=True)

    def test_neon_matrix_bit_exact_lane_order(self):
        subprocess.run([self.neon_exe], cwd=self.work, check=True)


if __name__ == "__main__":
    unittest.main()
