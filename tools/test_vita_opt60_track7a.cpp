// Host-only parity checks for the production functions extracted by the driver.
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <sys/types.h>

#define __vita__ 1
constexpr float PS2_RESOLUTION_X_FLOAT = 640, PS2_RESOLUTION_Y_FLOAT = 448;
constexpr float PS2_CENTER_X = 320, PS2_CENTER_Y = 224;
constexpr float EFFECT_SCR_SCREEN_COPY_W = 1024, EFFECT_SCR_SCREEN_COPY_H = 256;
constexpr int EFFECT_SCR_DEFORM_MAX_VERTICES = 4608;
constexpr float PI = 3.1415927f;
using sceVu0FVECTOR = float[4];
static struct { sceVu0FVECTOR i; } camera;
static int width, height, calls;
static int MikuPan_GetWindowWidth() { return width; }
static int MikuPan_GetWindowHeight() { return height; }
static bool MikuPan_IsFiniteFloat(float value) { return std::isfinite(value); }
static void GetCamI2DPos(float *p, float *x, float *y)
{
    ++calls;
    *x = p[0] / p[3];
    *y = p[1] / p[3];
}
static void sceVu0CopyVector(float *a, const float *b) { std::memcpy(a, b, 16); }
static float SgSinf(float angle) { ++calls; return std::sin(angle); }
static void verify(int *, float (*)[2], float (*)[3], float (*)[12], int, uint16_t *, int);
#include "native.inc"

static void verify(int *visible, float uv[][2], float ndc[][3], float vertices[][12],
                   int points, uint16_t *idx, int n)
{
    int cursor = 0;
    bool seen[825] = {};
    auto triangle = [&](int a, int b, int c) {
        if (!visible[a] || !visible[b] || !visible[c]) return;
        for (int p : {a, b, c}) {
            float reference[12];
            EffectScrWriteProjectedScreenCopyVertex(reference, uv[p], ndc[p], 67);
            assert(cursor < n && idx[cursor] < points);
            seen[idx[cursor]] = true;
            assert(std::memcmp(vertices[idx[cursor++]], reference, sizeof(reference)) == 0);
        }
    };
    for (int y = 0; y < 24; ++y)
        for (int x = 0; x < 32; ++x) {
            int p = y * 33 + x;
            triangle(p, p + 33, p + 1);
            triangle(p + 1, p + 33, p + 34);
        }
    assert(cursor == n);
    for (int i = 0; i < points; ++i) assert(seen[i]);
}

int main()
{
    std::mt19937 rng(704);
    std::uniform_real_distribution<float> coord(-600.0f, 600.0f);
    for (auto size : {std::pair{960,544}, std::pair{791,448}, std::pair{640,480}}) {
        width = size.first;
        height = size.second;
        for (int a : {-1, 0, 1, 67, 127, 128, 255, 256}) {
            const EffectScrGridTransform grid(a);
            for (int i = 0; i < 825; ++i) {
                float actual[12], expected[12];
                float u = coord(rng), v = coord(rng);
                float x = 2048 + coord(rng), y = 2048 + coord(rng);
                grid.write(actual, u, v, x, y);
                EffectScrWriteScreenCopyVertex(expected, u, v, x, y, 0, 128, 128, 128, a);
                assert(!std::memcmp(expected, actual, sizeof(actual)));
            }
        }
    }
    for (int type : {1, 2})
        for (int phase = 0; phase <= 360; phase += 2) {
            float grid[17][25][4] = {};
            const float amplitude = coord(rng);
            calls = 0;
            wave_test(grid, float(phase), amplitude, type);
            assert(calls == 23);
            for (int y = 0; y <= 16; ++y)
                for (int x = 0; x <= 24; ++x) {
                    auto offset = [&](int k) {
                        if (!x || x == 24 || !y || y == 16) return 0.f;
                        return SgSinf(((phase + k * 50.0f) * PI) / 180.0f) * amplitude;
                    };
                    assert(grid[y][x][0] == offset(y));
                    assert(grid[y][x][1] == offset(type == 2 ? x : y));
                }
        }
    for (int t = 0; t <= 100; ++t) {
        float uv[825][2], ndc[825][3];
        int visible[825];
        for (int p = 0; p < 825; ++p) {
            visible[p] = int(rng() % 100) < t;
            for (float &f : uv[p]) f = coord(rng);
            for (float &f : ndc[p]) f = coord(rng);
        }
        projected_test(visible, uv, ndc);
    }
    float old[4] = {}, x, y;
    calls = 0;
    EffectScrDitherMotion(old, x, y);
    assert(!calls && !x && !y);
    camera.i[3] = 1;
    EffectScrDitherMotion(old, x, y);
    assert(calls == 2 && !x && !y);
    camera.i[0] = 20;
    camera.i[1] = -30;
    EffectScrDitherMotion(old, x, y);
    assert(calls == 4 && x == 4 && y == -3);
    EffectScrDitherMotion(old, x, y);
    assert(calls == 4 && !x && !y);
}
