#!/usr/bin/env python3
"""Compare the combined film grain and the photo review fade with what the
GS sequence and the last review frame would show."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

from test_vita_photo_fade import function

ROOT = Path(__file__).resolve().parents[1]
SCREEN = ROOT / "src/graphics/graph2d/effect_scr.cpp"
TEXTURE = ROOT / "src/mikupan/rendering/mikupan_texture.cpp"


def run(code):
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp)
        (path / "test.cpp").write_text(code, encoding="utf-8")
        args = shlex.split(os.environ.get("CXX", "c++"))
        args += ["-std=c++17", "-O2", "-UNDEBUG", "-Wall", "-Wextra", "-Werror"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            args += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all"]
        subprocess.run(args + [str(path / "test.cpp"), "-o", str(path / "test")], check=True)
        subprocess.run([path / "test"], check=True)


COMMON = r"""
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
typedef unsigned char u_char;
typedef unsigned int u_int;
typedef unsigned long u_long;
"""

GRAIN = r"""
constexpr float PI = 3.1415927f;
struct sceGsTex0 {};
struct SPRITE_DATA { sceGsTex0 g_GsTex0; };
u_char grain_alpha[128 * 128], grain_grey[128 * 128];
bool grain_changed = true;
int scene_w = 960, scene_h = 544, creates, uploads, draws;
u_int texels[128 * 128];
float drawn_quad[4][12];
u_long drawn_blend;
float SgSinf(float x) { return std::sin(x); }
unsigned MikuPan_GPUGetSceneWidth() { return scene_w; }
unsigned MikuPan_GPUGetSceneHeight() { return scene_h; }
void MikuPan_GetFrameRenderResolution(float *w, float *h) { *w = 791; *h = 448; }
unsigned MikuPan_GPUCreateTextureRGBA8(int w, int h, const void *p, int pitch, int repeat, int) {
    assert(w == 128 && h == 128 && pitch == 512 && repeat == 1);
    ++creates; std::memcpy(texels, p, sizeof(texels)); return 5;
}
void MikuPan_GPUUploadTextureRGBA8(unsigned id, int w, int h, const void *p, int pitch) {
    assert(id == 5 && w == 128 && h == 128 && pitch == 512);
    ++uploads; std::memcpy(texels, p, sizeof(texels));
}
void EffectScrBuildQuad(float (&v)[4][12], const SPRITE_DATA &, float, float, float, float, int alpha) {
    assert(alpha == 128);
    for (auto &p : v) for (int i = 4; i < 8; ++i) p[i] = 1;
}
int MikuPan_GetScreenDitherNearestSampler(const sceGsTex0 *, int nearest) { return nearest; }
void MikuPan_RenderScreenGrain(sceGsTex0 *, unsigned id, float *quad, int nearest, u_long blend) {
    assert(id == 5 && nearest == 1);
    std::memcpy(drawn_quad, quad, sizeof(drawn_quad)); drawn_blend = blend; ++draws;
}
"""

GRAIN_MAIN = r"""
// One GS layer. The two approximations of the real path are 8-bit texels and
// an alpha limited to 1.0.
double Gs(u_long blend, double d, double c, double a) {
    switch (blend) {
        case 0x41: return d + d * a - c * a;
        case 0x42: return d - c * a;
        case 0x44: return d + (c - d) * a;
        case 0x48: return d + c * a;
        case 0x49: return d + d * a;
    }
    std::abort();
}

int main() {
    std::mt19937 rng(20261223);
    SPRITE_DATA sd;
    auto fill = [&](int alpha_max, int grey_max) {
        u_char grey[256];
        for (auto &g : grey) g = rng() % grey_max;
        for (int i = 0; i < 128 * 128; ++i) {
            grain_alpha[i] = rng() % alpha_max;
            grain_grey[i] = grey[grain_alpha[i]];
        }
        grain_changed = true;
    };
    double worst = 0;
    long limited = 0, total = 0;
    struct { int alpha, grey; float alp; u_long blend; } cases[] = {
        {101, 64, 53, 0x41}, {101, 64, 80, 0x41}, {106, 101, 24, 0x48},
        {64, 128, 24, 0x44}, {128, 64, 20, 0x49}, {70, 120, 32, 0x42},
    };
    for (auto &c : cases) {
        fill(c.alpha, c.grey);
        for (int phase = 0; phase < 360; phase += 8) {
            assert(EffectScrDrawGrain(sd, c.blend, 0, 0, phase, c.alp));
            assert(drawn_blend == c.blend);
            for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) {
                const double cd = .1 + .3 * ((x * 7 + y) % 10) / 10;
                double expected = cd, boost = 1;
                const int offset[3][2] = {{0, 0}, {64, 0}, {0, 64}};
                for (int i = 0; i < 3; ++i) {
                    const int p = ((y + offset[i][1]) & 127) * 128 + ((x + offset[i][0]) & 127);
                    const int af = int((std::sin(((phase + i * 120.f) * PI) / 180.f) + 1.f) * c.alp);
                    const double a = grain_alpha[p] / 128. * af / 128.;
                    expected = Gs(c.blend, expected, grain_grey[p] / 255., a);
                    boost *= 1 + a;
                }
                ++total;
                const u_int t = texels[y * 128 + x];
                assert((t & 255) == ((t >> 8) & 255) && (t & 255) == ((t >> 16) & 255));
                if ((c.blend == 0x41 || c.blend == 0x49) && boost >= 2) {
                    assert(t >> 24 == 255);
                    ++limited;
                    continue;
                }
                const double actual = Gs(c.blend, cd, (t & 255) / 255., (t >> 24) / 255.);
                worst = std::max(worst, std::abs(actual - expected));
            }
        }
    }
    std::printf("grain: worst error %.4f, %.2f%% limited\n", worst, 100. * limited / total);
    assert(worst < 2. / 255);
    // Extreme settings must saturate rather than wrap.
    std::fill_n(grain_alpha, 128 * 128, 255);
    std::fill_n(grain_grey, 128 * 128, 255);
    grain_changed = true;
    assert(EffectScrDrawGrain(sd, 0x41, 0, 0, 30, 255));
    for (u_int t : texels) assert(t >> 24 == 255);

    // An unchanged layer is not uploaded again, and a blank one not drawn.
    fill(64, 64);
    const int before = creates + uploads, drawn = draws;
    for (int i = 0; i < 3; ++i) assert(EffectScrDrawGrain(sd, 0x41, i, i, 40, 50));
    assert(creates == 1 && creates + uploads == before + 1 && draws == drawn + 3);
    assert(EffectScrDrawGrain(sd, 0x41, 0, 0, 40, 0) && draws == drawn + 3);
    assert(!EffectScrDrawGrain(sd, 0, 0, 0, 40, 50) && draws == drawn + 3);

    // Every grain covers the same whole number of scene pixels, at every
    // 3D resolution, and follows the scroll position.
    for (auto size : {std::pair<int, int>{960, 544}, {720, 408}, {672, 384}, {1920, 1088}})
    for (float scroll : {0.f, 3.75f, 127.9f, -9908638.f}) {
        scene_w = size.first; scene_h = size.second;
        const int cell = scene_h > 1000 ? 2 : 1;
        assert(EffectScrDrawGrain(sd, 0x41, scroll, scroll, 40, 50));
        for (int axis = 0; axis < 2; ++axis) {
            const float *first = drawn_quad[0], *last = drawn_quad[3];
            const int n = axis ? scene_h : scene_w;
            assert(first[8 + axis] == (axis ? 1 : -1) && last[8 + axis] == (axis ? -1 : 1));
            for (int i = 0; i < n; ++i) {
                const double uv = first[axis] + (last[axis] - first[axis]) * (i + .5) / n;
                const double texel = uv * 128;
                assert(int(texel) == (int(std::floor(scroll)) & 127) + i / cell);
                // Sample positions stay away from the texel borders.
                assert(texel - std::floor(texel) > .2 && texel - std::floor(texel) < .8);
            }
        }
    }
    std::puts("grain layers, reuse and pixel grid OK");
}
"""

FADE = r"""
typedef int GLsizeiptr;
struct MikuPan_TextureInfo { unsigned id; };
struct Buffer { unsigned id; };
struct MikuPan_PipelineInfo { unsigned vao; Buffer buffers[1]; } pipeline_info{1, {{1}}};
enum { GL_TRIANGLES, GL_ARRAY_BUFFER, GL_TEXTURE0, SPRITE_SHADER, UV4_COLOUR4_POSITION4 };
struct { unsigned negative_source_texture_id; } g_photo_debug;
MikuPan_TextureInfo preview;
MikuPan_TextureInfo &PhotoPreview() { return preview; }
constexpr int W = 960, H = 544;
unsigned bound;
float strength;
std::vector<float> uploaded;
std::vector<int> image(W * H);
float opacity;
void MikuPan_GetFrameRenderResolution(float *w, float *h) { *w = 791; *h = 448; }
void MikuPan_ConvertPs2ScreenCoordToNDCMaintainAspectRatio(float *p, float w, float h, float x, float y) {
    p[0] = (x - 320) * 2 / w; p[1] = (224 - y) * 2 / h;
}
float MikuPan_ConvertScaleColor(u_char c) { return std::min(c / 128.f, 1.f); }
void MikuPan_FlushTexturedSpriteBatch() {}
void MikuPan_SetCurrentShaderProgram(int) {}
void MikuPan_SetUniform1iToCurrentShader(int, const char *) {}
void MikuPan_SetUniform1fToCurrentShader(float v, const char *) { strength = v; }
void MikuPan_SetRenderState2D() {}
MikuPan_PipelineInfo *MikuPan_GetPipelineInfo(int) { return &pipeline_info; }
void MikuPan_BindVAO(unsigned) {}
void MikuPan_ActiveTextureCached(int) {}
void MikuPan_BindTexture2DCached(unsigned id) { bound = id; }
void MikuPan_StreamUploadFull(int, unsigned, GLsizeiptr n, const float *p) { uploaded.assign(p, p + n / 4); }
void MikuPan_PerfDrawCall() {}
void MikuPan_TimedDrawArrays(int, int first, int count) {
    assert(!first && int(uploaded.size()) == count * 12);
    assert(strength == (bound == 7 ? 1 : 0));
    for (int i = 0; i < count; i += 6) {
        const float *a = &uploaded[i * 12], *b = a + 5 * 12; // opposite corners
        opacity = a[7];
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
            const float px = 2 * (x + .5f) / W - 1, py = 1 - 2 * (y + .5f) / H;
            if (px < a[8] || px >= b[8] || py > a[9] || py <= b[9]) continue;
            image[y * W + x] += bound;
            const float u = a[0] + (b[0] - a[0]) * (px - a[8]) / (b[8] - a[8]);
            const float v = a[1] + (b[1] - a[1]) * (py - a[9]) / (b[9] - a[9]);
            // The surround is not scaled at all.
            if (bound == 7)
                assert(std::abs(u * W - x - .5f) < .01f && std::abs(v * H - y - .5f) < .01f);
            else
                assert(u > 0 && u < 1 && v > 0 && v < 1);
        }
    }
}
"""

FADE_MAIN = r"""
int main() {
    assert(!MikuPan_RenderPhotoReviewFade(128, 80, 384, 256, 128));
    g_photo_debug.negative_source_texture_id = 7;
    assert(!MikuPan_RenderPhotoReviewFade(128, 80, 384, 256, 128));
    preview.id = 9;
    assert(MikuPan_RenderPhotoReviewFade(128, 80, 384, 256, 0));
    assert(uploaded.empty());
    assert(MikuPan_RenderPhotoReviewFade(128, 80, 384, 256, 64));
    assert(opacity == .5f && strength == 0);
    int photo = 0;
    for (int pixel : image) { // every pixel of the screen exactly once
        assert(pixel == 7 || pixel == 9);
        photo += pixel == 9;
    }
    const double expected = 384. * W / 791 * 256 * H / 448;
    assert(std::abs(photo - expected) < 1000);
    assert(image[0] == 7 && image[W * H - 1] == 7 && image[W * H / 2 + W / 2] == 9);
    std::puts("photo review fade covers the whole screen OK");
}
"""


class Grain(unittest.TestCase):
    def test_combined_layer(self):
        screen = SCREEN.read_text(encoding="utf-8")
        run(COMMON + GRAIN + "\n".join(function(screen, name) for name in (
            "EffectScrCombineGrain", "EffectScrGrainQuad", "EffectScrDrawGrain")) + GRAIN_MAIN)

    def test_photo_review_fade(self):
        texture = TEXTURE.read_text(encoding="utf-8")
        run(COMMON + FADE + function(texture, "MikuPan_RenderPhotoReviewFade") + FADE_MAIN)


if __name__ == "__main__":
    unittest.main()
