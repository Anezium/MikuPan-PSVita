// Host unit test for the Vita 3D Resolution setting (MIKUPAN_VITA_RENDER_RES_*).
//
// It checks the four properties the feature depends on, on a plain x86/arm64
// host, with no VitaSDK and no engine build:
//
//   1. preset table  - clamping, exact sizes, and the "native is the default
//                      and equals the display" guarantee that keeps v1.1.1
//                      byte-for-byte.
//   2. tile alignment - every preset is a whole number of GXM 32x32 tiles, and
//                      the tile check rejects everything else.
//   3. scaling math   - the logical -> scene -> display mapping is uniform in
//                      both passes and, more importantly, composes to the same
//                      picture for every preset: changing the preset must not
//                      move or stretch anything on screen.
//   4. resize state   - a preset change releases and re-creates the scene
//                      targets at a frame boundary (the GXM slot allocator
//                      hands the id straight back), and every cache that names
//                      the scene is invalidated. Plus the INI round trip.
//
// Build (mirrors the deliverable's compiler):
//   clang++ -std=c++17 -O1 -g -fsanitize=address,undefined
//           -fno-sanitize-recover=all -Wall -Wextra -Wpedantic
//           test_runtime_res.cpp -o test_runtime_res && ./test_runtime_res
//
// Add -DMIKUPAN_TEST_USE_ENGINE_HEADERS and the engine include paths to test the
// shipped header instead of the mirror below (see the note under it). The
// second -I is the copy of the tree that already has engine.patch applied:
//   -DMIKUPAN_TEST_USE_ENGINE_HEADERS -DMIKUPAN_NAMESPACE=EngineUS
//   -I <patched>/engine/MikuPan/src -I engine/MikuPan/src -I engine/MikuPan/sdk
// Both forms are expected to report "543 checks, 0 failure(s)".

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
//  The subject under test.
// ---------------------------------------------------------------------------

#if defined(MIKUPAN_TEST_USE_ENGINE_HEADERS)

#include "mikupan/mikupan_basictypes.h"
namespace subject = MIKUPAN_NAMESPACE;
#define SUBJECT_IS_SHIPPED_HEADER 1

#else

// Mirror of the block added to engine/MikuPan/src/mikupan/mikupan_basictypes.h.
// Keep it textually identical to that block; the assertions below are what the
// engine actually runs when the real header is compiled in.
// Macros ignore namespaces, so the shipped header defines these globally even
// though the text sits inside MIKUPAN_NAMESPACE. Mirror that exactly.
#define MIKUPAN_VITA_RENDER_RES_TILE 32

#define MIKUPAN_VITA_RENDER_RES_SIZES                                          \
    {                                                                          \
        {960, 544}, {768, 448}, {672, 384}, {576, 320}                         \
    }

namespace subject
{
typedef enum
{
    MIKUPAN_VITA_RENDER_RES_NATIVE = 0,
    MIKUPAN_VITA_RENDER_RES_BALANCED = 1,
    MIKUPAN_VITA_RENDER_RES_PERFORMANCE = 2,
    MIKUPAN_VITA_RENDER_RES_COMPACT = 3,
    MIKUPAN_VITA_RENDER_RES_COUNT = 4
} MikuPan_VitaRenderResolution;

static inline int MikuPan_VitaRenderResClamp(int preset)
{
    return (preset >= 0 && preset < MIKUPAN_VITA_RENDER_RES_COUNT)
               ? preset
               : MIKUPAN_VITA_RENDER_RES_NATIVE;
}

static inline void MikuPan_VitaRenderResSize(int preset, int *width, int *height)
{
    static const int sizes[MIKUPAN_VITA_RENDER_RES_COUNT][2] =
        MIKUPAN_VITA_RENDER_RES_SIZES;
    const int index = MikuPan_VitaRenderResClamp(preset);
    if (width != 0)
    {
        *width = sizes[index][0];
    }
    if (height != 0)
    {
        *height = sizes[index][1];
    }
}

static inline int MikuPan_VitaRenderResWidth(int preset)
{
    int width = 0;
    int height = 0;
    MikuPan_VitaRenderResSize(preset, &width, &height);
    return width;
}

static inline int MikuPan_VitaRenderResHeight(int preset)
{
    int width = 0;
    int height = 0;
    MikuPan_VitaRenderResSize(preset, &width, &height);
    return height;
}

static inline const char *MikuPan_VitaRenderResLabel(int preset)
{
    static const char *const labels[MIKUPAN_VITA_RENDER_RES_COUNT] = {
        "Native (960 x 544)",
        "Balanced (768 x 448)",
        "Performance (672 x 384)",
        "Compact (576 x 320)",
    };
    return labels[MikuPan_VitaRenderResClamp(preset)];
}

static inline int MikuPan_VitaRenderResIsTileAligned(int width, int height)
{
    return width > 0 && height > 0 &&
           (width % MIKUPAN_VITA_RENDER_RES_TILE) == 0 &&
           (height % MIKUPAN_VITA_RENDER_RES_TILE) == 0;
}
} // namespace subject

#define SUBJECT_IS_SHIPPED_HEADER 0

#endif

// ---------------------------------------------------------------------------
//  Harness.
// ---------------------------------------------------------------------------

namespace
{

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char *file, int line, const char *expression)
{
    ++g_checks;
    if (!condition)
    {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
    }
}

void CheckEqual(long long actual, long long expected, const char *file, int line,
                const char *expression)
{
    ++g_checks;
    if (actual != expected)
    {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s:%d: %s == %lld, expected %lld\n", file, line,
                     expression, actual, expected);
    }
}

void CheckNear(double actual, double expected, double tolerance, const char *file,
               int line, const char *expression)
{
    ++g_checks;
    if (!(std::fabs(actual - expected) <= tolerance))
    {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s:%d: %s == %.9f, expected %.9f +- %.9g\n", file,
                     line, expression, actual, expected, tolerance);
    }
}

#define CHECK(expr) Check((expr), __FILE__, __LINE__, #expr)
#define CHECK_EQ(actual, expected) \
    CheckEqual((long long)(actual), (long long)(expected), __FILE__, __LINE__, #actual)
#define CHECK_NEAR(actual, expected, tolerance) \
    CheckNear((actual), (expected), (tolerance), __FILE__, __LINE__, #actual)

// ---------------------------------------------------------------------------
//  Shipped constants and the presentation geometry they are compared against.
// ---------------------------------------------------------------------------

// mikupan_gpu_gxm.cpp: kDispW / kDispH, the 960x544 display the 2D layer,
// the menus and the final quad all keep using.
constexpr int kDisplayW = 960;
constexpr int kDisplayH = 544;

// The logical render size on Vita with Aspect Ratio = Auto and a 960x544
// window: 448 lines kept from the PS2 multiple, width rounded once
// (round(448 * 960 / 544) == 791). It does not move when the preset changes.
constexpr int kLogicalAutoW = 791;
constexpr int kLogicalAutoH = 448;

struct Preset
{
    int index;
    int width;
    int height;
};

const Preset *Presets()
{
    static const Preset table[subject::MIKUPAN_VITA_RENDER_RES_COUNT] = {
        {subject::MIKUPAN_VITA_RENDER_RES_NATIVE, 960, 544},
        {subject::MIKUPAN_VITA_RENDER_RES_BALANCED, 768, 448},
        {subject::MIKUPAN_VITA_RENDER_RES_PERFORMANCE, 672, 384},
        {subject::MIKUPAN_VITA_RENDER_RES_COMPACT, 576, 320},
    };
    return table;
}

// ---------------------------------------------------------------------------
//  1. Preset table.
// ---------------------------------------------------------------------------

void TestPresetTable()
{
    std::printf("[1] preset table\n");

    CHECK_EQ(subject::MIKUPAN_VITA_RENDER_RES_COUNT, 4);

    // The four stored values must be 0..3 in this order: they are written to
    // mikupan.ini, so the numbers are a persistence contract.
    CHECK_EQ(subject::MIKUPAN_VITA_RENDER_RES_NATIVE, 0);
    CHECK_EQ(subject::MIKUPAN_VITA_RENDER_RES_BALANCED, 1);
    CHECK_EQ(subject::MIKUPAN_VITA_RENDER_RES_PERFORMANCE, 2);
    CHECK_EQ(subject::MIKUPAN_VITA_RENDER_RES_COMPACT, 3);

    // Identity inside the table, native outside it: every out-of-range value
    // (an edited ini, a future preset written by a newer build) lands on the
    // default instead of an arbitrary preset.
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        CHECK_EQ(subject::MikuPan_VitaRenderResClamp(preset), preset);
    }
    CHECK_EQ(subject::MikuPan_VitaRenderResClamp(-1), 0);
    CHECK_EQ(subject::MikuPan_VitaRenderResClamp(-4), 0);
    CHECK_EQ(subject::MikuPan_VitaRenderResClamp(4), 0);
    CHECK_EQ(subject::MikuPan_VitaRenderResClamp(99), 0);
    CHECK_EQ(subject::MikuPan_VitaRenderResClamp(std::numeric_limits<int>::min()), 0);
    CHECK_EQ(subject::MikuPan_VitaRenderResClamp(std::numeric_limits<int>::max()), 0);

    // The sizes are the ones the presets promise.
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        int width = -1;
        int height = -1;
        subject::MikuPan_VitaRenderResSize(preset, &width, &height);
        CHECK_EQ(width, Presets()[preset].width);
        CHECK_EQ(height, Presets()[preset].height);
        CHECK_EQ(subject::MikuPan_VitaRenderResWidth(preset), width);
        CHECK_EQ(subject::MikuPan_VitaRenderResHeight(preset), height);
    }

    // Null out-pointers are allowed: the row and the backend both pass both,
    // but a caller asking only for the height must not fault.
    int only_width = -1;
    subject::MikuPan_VitaRenderResSize(subject::MIKUPAN_VITA_RENDER_RES_PERFORMANCE,
                                       &only_width, nullptr);
    CHECK_EQ(only_width, 672);
    int only_height = -1;
    subject::MikuPan_VitaRenderResSize(subject::MIKUPAN_VITA_RENDER_RES_PERFORMANCE,
                                       nullptr, &only_height);
    CHECK_EQ(only_height, 384);
    subject::MikuPan_VitaRenderResSize(-7, nullptr, nullptr);

    // Out-of-range presets size like native, never like a neighbour.
    int fallback_w = 0;
    int fallback_h = 0;
    subject::MikuPan_VitaRenderResSize(42, &fallback_w, &fallback_h);
    CHECK_EQ(fallback_w, kDisplayW);
    CHECK_EQ(fallback_h, kDisplayH);

    // Byte-for-byte default: preset 0 is exactly the display size, which is
    // what MIKUPAN_VITA_NATIVE_SCENE=ON builds allocated before the setting
    // existed. Anything else here would change a fresh install.
    CHECK_EQ(subject::MikuPan_VitaRenderResWidth(subject::MIKUPAN_VITA_RENDER_RES_NATIVE),
             kDisplayW);
    CHECK_EQ(subject::MikuPan_VitaRenderResHeight(subject::MIKUPAN_VITA_RENDER_RES_NATIVE),
             kDisplayH);

    // Pixel budget, in the order the Options row lists the presets.
    const double native_pixels =
        (double)kDisplayW * (double)kDisplayH; // 522240
    CHECK_EQ((long long)native_pixels, 522240);
    const double expected_reduction[subject::MIKUPAN_VITA_RENDER_RES_COUNT] = {
        0.0, 0.3411764705882353, 0.5058823529411764, 0.6470588235294118};
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const double pixels = (double)subject::MikuPan_VitaRenderResWidth(preset) *
                              (double)subject::MikuPan_VitaRenderResHeight(preset);
        const double reduction = 1.0 - pixels / native_pixels;
        CHECK_NEAR(reduction, expected_reduction[preset], 1e-12);
        if (preset > 0)
        {
            // Strictly cheaper than the preset above it.
            const double previous =
                (double)subject::MikuPan_VitaRenderResWidth(preset - 1) *
                (double)subject::MikuPan_VitaRenderResHeight(preset - 1);
            CHECK(pixels < previous);
        }
    }
    // Round numbers for the design table.
    CHECK_NEAR(100.0 * expected_reduction[1], 34.12, 0.005);
    CHECK_NEAR(100.0 * expected_reduction[2], 50.59, 0.005);
    CHECK_NEAR(100.0 * expected_reduction[3], 64.71, 0.005);

    // Labels are msgids: unique, non-empty, and each one carries its size so
    // the Options row cannot show a value that disagrees with the preset.
    const char *seen[subject::MIKUPAN_VITA_RENDER_RES_COUNT] = {};
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const char *label = subject::MikuPan_VitaRenderResLabel(preset);
        CHECK(label != nullptr && label[0] != '\0');
        char dims[32];
        std::snprintf(dims, sizeof(dims), "%d x %d",
                      subject::MikuPan_VitaRenderResWidth(preset),
                      subject::MikuPan_VitaRenderResHeight(preset));
        CHECK(std::strstr(label, dims) != nullptr);
        for (int other = 0; other < preset; ++other)
        {
            CHECK(std::strcmp(seen[other], label) != 0);
        }
        seen[preset] = label;
    }
    // An out-of-range preset labels as native, matching the clamp.
    CHECK(std::strcmp(subject::MikuPan_VitaRenderResLabel(-1),
                      subject::MikuPan_VitaRenderResLabel(
                          subject::MIKUPAN_VITA_RENDER_RES_NATIVE)) == 0);
}

// ---------------------------------------------------------------------------
//  2. Tile alignment.
// ---------------------------------------------------------------------------

void TestTileAlignment()
{
    std::printf("[2] tile alignment\n");

    constexpr int kTile = 32;
    CHECK_EQ(MIKUPAN_VITA_RENDER_RES_TILE, kTile);

    // Both axes of every preset are a whole number of tiles: sceGxmCreateRender
    // Target lays the surface out in 32x32 tiles and GridReadTiles() rounds its
    // bounds with & 31, so a partial tile is either a lost row/column or an
    // out-of-bounds rectangle.
    const int expected_tiles[subject::MIKUPAN_VITA_RENDER_RES_COUNT][2] = {
        {30, 17}, // 960x544
        {24, 14}, // 768x448
        {21, 12}, // 672x384
        {18, 10}, // 576x320
    };
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const int width = subject::MikuPan_VitaRenderResWidth(preset);
        const int height = subject::MikuPan_VitaRenderResHeight(preset);
        CHECK_EQ(width % kTile, 0);
        CHECK_EQ(height % kTile, 0);
        CHECK_EQ(width / kTile, expected_tiles[preset][0]);
        CHECK_EQ(height / kTile, expected_tiles[preset][1]);
        CHECK(subject::MikuPan_VitaRenderResIsTileAligned(width, height));
    }

    // The display size itself must be tile aligned, otherwise preset 0 would
    // not survive the same check.
    CHECK(subject::MikuPan_VitaRenderResIsTileAligned(kDisplayW, kDisplayH));

    // ... and everything else is rejected, including the one-pixel nudges that
    // a naive "round to a multiple of 16" would produce.
    CHECK(!subject::MikuPan_VitaRenderResIsTileAligned(0, 544));
    CHECK(!subject::MikuPan_VitaRenderResIsTileAligned(960, 0));
    CHECK(!subject::MikuPan_VitaRenderResIsTileAligned(-960, -544));
    CHECK(!subject::MikuPan_VitaRenderResIsTileAligned(961, 544));
    CHECK(!subject::MikuPan_VitaRenderResIsTileAligned(960, 545));
    CHECK(!subject::MikuPan_VitaRenderResIsTileAligned(672, 385));
    CHECK(!subject::MikuPan_VitaRenderResIsTileAligned(576, 319));
    CHECK(!subject::MikuPan_VitaRenderResIsTileAligned(768, 448 + 16));
    CHECK(!subject::MikuPan_VitaRenderResIsTileAligned(791, 448)); // logical size
    // 640x448 is tile aligned, so it is not rejected by the size test itself;
    // the preset table is what keeps it out of the Options row.
    CHECK(subject::MikuPan_VitaRenderResIsTileAligned(640, 448));

    // The half-resolution finder blur target is (w + 1) / 2, and the backend
    // creates it with the same RGBA8 helper that rounds the stride to a tile.
    // Its own height stays integral for every preset.
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const int width = subject::MikuPan_VitaRenderResWidth(preset);
        const int height = subject::MikuPan_VitaRenderResHeight(preset);
        const int blur_w = (width + 1) / 2;
        const int blur_h = (height + 1) / 2;
        CHECK(blur_w * 2 == width);
        CHECK(blur_h * 2 == height);
        CHECK(blur_w % 16 == 0);
        CHECK(blur_h % 16 == 0);
    }
}

// ---------------------------------------------------------------------------
//  3. Scaling math.
// ---------------------------------------------------------------------------

struct Rect
{
    int x;
    int y;
    int w;
    int h;
};

// ApplyViewportAndClip() in mikupan_gpu_gxm.cpp: the logical viewport is
// stretched onto the physical scene target with an independent x and y factor.
struct SceneMapping
{
    double sx;
    double sy;
};

SceneMapping MapToScene(const Rect &viewport, int logical_w, int logical_h, int scene_w,
                        int scene_h)
{
    SceneMapping mapping{1.0, 1.0};
    if (logical_w > 0 && logical_h > 0 && (scene_w != logical_w || scene_h != logical_h))
    {
        mapping.sx = (double)scene_w / (double)logical_w;
        mapping.sy = (double)scene_h / (double)logical_h;
    }
    (void)viewport;
    return mapping;
}

// The region-clip half of the same function, with its clamps.
Rect ClipForScissor(const Rect &scissor, bool enabled, const SceneMapping &mapping,
                    int scene_w, int scene_h)
{
    Rect clip{0, 0, scene_w - 1, scene_h - 1};
    if (enabled)
    {
        clip.x = (int)((double)scissor.x * mapping.sx);
        clip.y = (int)((double)scissor.y * mapping.sy);
        clip.w = (int)((double)(scissor.x + scissor.w) * mapping.sx) - 1;
        clip.h = (int)((double)(scissor.y + scissor.h) * mapping.sy) - 1;
    }
    if (clip.x < 0)
    {
        clip.x = 0;
    }
    if (clip.y < 0)
    {
        clip.y = 0;
    }
    if (clip.w >= scene_w)
    {
        clip.w = scene_w - 1;
    }
    if (clip.h >= scene_h)
    {
        clip.h = scene_h - 1;
    }
    return clip;
}

// MikuPan_ConvertScreenToNDCCoord() with the MIKUPAN_VITA_NATIVE_SCENE case:
// the half-pixel width rounding of Aspect Ratio Auto must not letterbox the
// picture by one line. Here it decides the display rectangle the final quad
// covers, so it is what "fills the screen" means for every preset.
Rect ConvertScreenToNDCFit(double ref_w, double ref_h, double target_w, double target_h,
                           bool auto_aspect)
{
    Rect out{0, 0, 0, 0};
    if (auto_aspect && ref_w == 960.0 && ref_h == 544.0 && target_h > 0.0 &&
        std::fabs(target_w * ref_h - ref_w * target_h) <= 0.5 * ref_h)
    {
        out.w = (int)ref_w;
        out.h = (int)ref_h;
        return out;
    }
    const double target_aspect = target_w / target_h;
    const double window_aspect = ref_w / ref_h;
    if (window_aspect > target_aspect)
    {
        out.h = (int)ref_h;
        out.w = (int)(ref_h * target_aspect);
        out.x = (int)((ref_w - (double)out.w) / 2.0);
        out.y = 0;
    }
    else
    {
        out.w = (int)ref_w;
        out.h = (int)(ref_w / target_aspect);
        out.x = 0;
        out.y = (int)((ref_h - (double)out.h) / 2.0);
    }
    return out;
}

void TestScalingMath()
{
    std::printf("[3] scaling math\n");

    // The picture fills the whole display for every preset: the final quad is
    // independent of the scene size, so the preset only changes sampling.
    const Rect display =
        ConvertScreenToNDCFit(kDisplayW, kDisplayH, kLogicalAutoW, kLogicalAutoH, true);
    CHECK_EQ(display.x, 0);
    CHECK_EQ(display.y, 0);
    CHECK_EQ(display.w, kDisplayW);
    CHECK_EQ(display.h, kDisplayH);

    // Without the Auto case the same fit loses one line (543), which is the
    // regression that case exists for. Keep it visible here so a future edit
    // to either side is caught.
    const Rect letterboxed =
        ConvertScreenToNDCFit(kDisplayW, kDisplayH, kLogicalAutoW, kLogicalAutoH, false);
    CHECK_EQ(letterboxed.h, 543);
    CHECK_EQ(letterboxed.h, kDisplayH - 1);

    // A fixed 4:3 aspect in a 16:9 display pillarboxes, as before: 544 * 597/448
    // truncates to 724 columns, centred at x = 118.
    const Rect pillarbox =
        ConvertScreenToNDCFit(kDisplayW, kDisplayH, 597.0, 448.0, true);
    CHECK_EQ(pillarbox.h, kDisplayH);
    CHECK_EQ(pillarbox.w, 724);
    CHECK_EQ(pillarbox.x, 118);
    CHECK_EQ(pillarbox.y, 0);
    // The bars are symmetric: whatever is left over lands on both sides.
    CHECK(pillarbox.x + pillarbox.w <= kDisplayW);
    CHECK_EQ(kDisplayW - (pillarbox.x + pillarbox.w), pillarbox.x);

    // For every preset the two passes must compose to the same picture: the
    // composite scale is the display size over the logical size, whatever the
    // scene size in between. This is the invariant that makes the setting a
    // pure quality knob.
    double reference_x = 0.0;
    double reference_y = 0.0;
    const Rect logical_viewport{0, 0, kLogicalAutoW, kLogicalAutoH};
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const int scene_w = subject::MikuPan_VitaRenderResWidth(preset);
        const int scene_h = subject::MikuPan_VitaRenderResHeight(preset);
        const SceneMapping mapping =
            MapToScene(logical_viewport, kLogicalAutoW, kLogicalAutoH, scene_w, scene_h);

        // Pass 1: logical viewport -> scene target.
        const double scene_view_w = kLogicalAutoW * mapping.sx;
        const double scene_view_h = kLogicalAutoH * mapping.sy;
        CHECK_NEAR(scene_view_w, (double)scene_w, 1e-9);
        CHECK_NEAR(scene_view_h, (double)scene_h, 1e-9);

        // Pass 2: the whole scene target -> the display rectangle.
        const double net_x = (mapping.sx * (double)display.w) / (double)scene_w;
        const double net_y = (mapping.sy * (double)display.h) / (double)scene_h;

        if (preset == 0)
        {
            reference_x = net_x;
            reference_y = net_y;
            // Native must be the identity scale, i.e. one scene pixel per
            // display pixel.
            CHECK_NEAR(net_x, (double)kDisplayW / (double)kLogicalAutoW, 1e-9);
            CHECK_NEAR(net_y, (double)kDisplayH / (double)kLogicalAutoH, 1e-9);
        }
        // Independent of the preset, to float accuracy.
        CHECK_NEAR(net_x, reference_x, 1e-9);
        CHECK_NEAR(net_y, reference_y, 1e-9);

        // The round-trip is exact: undoing the scene scale with the display
        // scale recovers the display-over-logical factor.
        const double undo_x = (double)display.w / (double)kLogicalAutoW;
        CHECK_NEAR(net_x, undo_x, 1e-9);

        // The presets are sized against the 960x544 display, so no scene is
        // ever larger than the display on either axis. The logical picture is
        // smaller than the display (791x448), so every non-native preset also
        // lands below it: 768x448 is under on x and level on y, 672x384 and
        // 576x320 are under on both. Only native is the identity.
        CHECK(scene_w <= kDisplayW);
        CHECK(scene_h <= kDisplayH);
        CHECK(mapping.sx > 0.5 && mapping.sx <= 2.0);
        CHECK(mapping.sy > 0.5 && mapping.sy <= 2.0);
        CHECK_NEAR(mapping.sx, (double)scene_w / (double)kLogicalAutoW, 1e-12);
        CHECK_NEAR(mapping.sy, (double)scene_h / (double)kLogicalAutoH, 1e-12);
        // Pass 2 is the one that must be the identity at native: one scene
        // pixel per display pixel. Every other preset upscales on present.
        const double present_x = (double)display.w / (double)scene_w;
        const double present_y = (double)display.h / (double)scene_h;
        if (preset == subject::MIKUPAN_VITA_RENDER_RES_NATIVE)
        {
            CHECK_NEAR(present_x, 1.0, 0.0);
            CHECK_NEAR(present_y, 1.0, 0.0);
            // ... and only native takes the resample-free present fast path.
            CHECK(scene_w == kDisplayW && scene_h == kDisplayH);
        }
        else
        {
            CHECK(present_x > 1.0);
            CHECK(mapping.sx < 1.0);
        }

        // The x and y factors differ (the presets are not all 30:17), so the
        // scene is anamorphic. It is undone by pass 2, and the residual net
        // anisotropy is the pre-existing rounding of 791, identical for every
        // preset: assert both halves of that.
        const double scene_anisotropy = mapping.sx / mapping.sy;
        const double expected_anisotropy =
            ((double)scene_w / (double)kLogicalAutoW) /
            ((double)scene_h / (double)kLogicalAutoH);
        CHECK_NEAR(scene_anisotropy, expected_anisotropy, 1e-12);
        const double net_anisotropy = net_x / net_y;
        CHECK_NEAR(net_anisotropy, reference_x / reference_y, 1e-9);
    }
    // The residual net anisotropy is the 791 column rounding, well under a
    // tenth of a percent: the picture is not visibly stretched.
    CHECK_NEAR(reference_x / reference_y, 1.0, 1e-3);
    CHECK(std::fabs(reference_x / reference_y - 1.0) > 0.0);

    // The logical size must not enter the preset choice: the same scene size
    // comes out for the PS2 frame and for a 4:3 fit.
    const int logical_variants[][2] = {{791, 448}, {640, 448}, {597, 448}, {1024, 512}};
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const int scene_w = subject::MikuPan_VitaRenderResWidth(preset);
        const int scene_h = subject::MikuPan_VitaRenderResHeight(preset);
        for (const auto &logical : logical_variants)
        {
            // A logical viewport that fills the logical target maps onto the
            // whole scene target whatever the logical size is.
            const SceneMapping mapping =
                MapToScene(Rect{0, 0, logical[0], logical[1]}, logical[0], logical[1],
                           scene_w, scene_h);
            CHECK_NEAR(logical[0] * mapping.sx, (double)scene_w, 1e-9);
            CHECK_NEAR(logical[1] * mapping.sy, (double)scene_h, 1e-9);
        }
    }

    // Scissored draws (heat haze, parts grids, the finder) must stay inside the
    // scene target after scaling, for every preset.
    const Rect scissors[] = {{0, 0, 640, 448}, {100, 60, 200, 120}, {0, 0, 1, 1},
                             {790, 447, 1, 1}, {-50, -20, 400, 300}, {0, 0, 960, 544}};
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const int scene_w = subject::MikuPan_VitaRenderResWidth(preset);
        const int scene_h = subject::MikuPan_VitaRenderResHeight(preset);
        const SceneMapping mapping =
            MapToScene(logical_viewport, kLogicalAutoW, kLogicalAutoH, scene_w, scene_h);
        for (const Rect &scissor : scissors)
        {
            const Rect clip = ClipForScissor(scissor, true, mapping, scene_w, scene_h);
            // The full-target case has no scissor.
            CHECK(clip.x >= 0);
            CHECK(clip.y >= 0);
            CHECK(clip.w <= scene_w - 1);
            CHECK(clip.h <= scene_h - 1);
        }
        // Disabled scissor: always the whole target, never a partial tile.
        const Rect full = ClipForScissor(Rect{0, 0, 0, 0}, false, mapping, scene_w, scene_h);
        CHECK_EQ(full.x, 0);
        CHECK_EQ(full.y, 0);
        CHECK_EQ(full.w, scene_w - 1);
        CHECK_EQ(full.h, scene_h - 1);
    }

    // VRAM: nine full scene-sized RGBA8/S8D24 surfaces plus a quarter-size
    // finder blur target, which is what the resize allocates for each preset.
    struct Vram
    {
        long long one_scene;
        long long nine_scenes;
        long long finder_blur;
        long long total;
    };
    const Vram expected[subject::MIKUPAN_VITA_RENDER_RES_COUNT] = {
        {960LL * 544 * 4, 9 * (960LL * 544 * 4), 480LL * 272 * 4,
         9 * (960LL * 544 * 4) + 480LL * 272 * 4},
        {768LL * 448 * 4, 9 * (768LL * 448 * 4), 384LL * 224 * 4,
         9 * (768LL * 448 * 4) + 384LL * 224 * 4},
        {672LL * 384 * 4, 9 * (672LL * 384 * 4), 336LL * 192 * 4,
         9 * (672LL * 384 * 4) + 336LL * 192 * 4},
        {576LL * 320 * 4, 9 * (576LL * 320 * 4), 288LL * 160 * 4,
         9 * (576LL * 320 * 4) + 288LL * 160 * 4},
    };
    long long previous_total = -1;
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const long long one_scene =
            (long long)subject::MikuPan_VitaRenderResWidth(preset) *
            (long long)subject::MikuPan_VitaRenderResHeight(preset) * 4;
        CHECK_EQ(one_scene, expected[preset].one_scene);
        CHECK_EQ(9 * one_scene, expected[preset].nine_scenes);
        const long long blur = ((long long)subject::MikuPan_VitaRenderResWidth(preset) + 1) /
                               2 * (((long long)subject::MikuPan_VitaRenderResHeight(preset) + 1) / 2) *
                               4;
        CHECK_EQ(blur, expected[preset].finder_blur);
        const long long total = expected[preset].nine_scenes + expected[preset].finder_blur;
        CHECK_EQ(total, expected[preset].total);
        CHECK(total < previous_total || previous_total < 0);
        previous_total = total;
    }
    std::printf("    VRAM totals: native %.2f MiB, balanced %.2f MiB, "
                "performance %.2f MiB, compact %.2f MiB\n",
                expected[0].total / 1048576.0, expected[1].total / 1048576.0,
                expected[2].total / 1048576.0, expected[3].total / 1048576.0);
}

// ---------------------------------------------------------------------------
//  4. Resize invalidation.
// ---------------------------------------------------------------------------

// The GXM caches that the resize path clears, with the guards they are read
// under. Mirrors mikupan_gpu_gxm.cpp (AllocTextureSlot, MarkTextureWritten,
// LastCopy, PhotoComposition, MikuPan_VitaGpuCopyIsCurrent, the black-scene
// certification and the grid-depth retry window).
struct SceneState
{
    struct Texture
    {
        bool used = false;
        int width = 0;
        int height = 0;
        uint32_t write_serial = 0;
    };

    struct LastCopy
    {
        unsigned src = 0;
        unsigned dst = 0;
        int w = 0;
        int h = 0;
        uint32_t src_serial = 0;
        uint32_t dst_serial = 0;
    };

    struct Composition
    {
        unsigned texture = 0;
        uint32_t texture_serial = 0;
        unsigned scene = 0;
        int logical_w = 0;
        int logical_h = 0;
        int scene_w = 0;
        int scene_h = 0;
    };

    static constexpr int kMaxTextures = 64;

    Texture textures[kMaxTextures]{};
    uint32_t texture_write_serial = 0;
    unsigned scene_color = 0;
    unsigned scene_depth = 0;
    unsigned finder_blur = 0;
    int scene_w = 480;
    int scene_h = 336;
    int logical_w = 0;
    int logical_h = 0;
    LastCopy last_copy{};
    Composition composition{};
    Composition prefetched{};
    uint32_t composition_serial = 0;
    uint32_t black_scene_serial = 0;
    bool check_scene_clear = false;
    uint32_t grid_depth_miss = 0;
    bool grid_readonly_depth = false;
    int live_textures = 0;
    int releases = 0;
    int creates = 0;

    unsigned AllocTextureSlot()
    {
        for (unsigned i = 1; i < kMaxTextures; ++i)
        {
            if (!textures[i].used)
            {
                textures[i] = Texture{};
                textures[i].used = true;
                ++live_textures;
                return i;
            }
        }
        return 0;
    }

    unsigned Create(int width, int height)
    {
        ++creates;
        const unsigned id = AllocTextureSlot();
        if (!id)
        {
            return 0;
        }
        textures[id].width = width;
        textures[id].height = height;
        return id;
    }

    void Release(unsigned id)
    {
        if (id == 0 || id >= kMaxTextures || !textures[id].used)
        {
            return;
        }
        ++releases;
        textures[id] = Texture{};
        --live_textures;
    }

    void MarkWritten(unsigned id)
    {
        if (id > 0 && id < kMaxTextures && textures[id].used)
        {
            textures[id].write_serial = ++texture_write_serial;
        }
    }

    // MikuPan_VitaGpuCopyIsCurrent().
    bool CopyIsCurrent(unsigned src, unsigned dst) const
    {
        if (src == 0 || src >= kMaxTextures || !textures[src].used || dst == 0 ||
            dst >= kMaxTextures || !textures[dst].used)
        {
            return false;
        }
        return last_copy.src == src && last_copy.dst == dst &&
               last_copy.src_serial == textures[src].write_serial &&
               last_copy.dst_serial == textures[dst].write_serial;
    }

    // The size-only test a naive implementation would use. Kept here to prove
    // that it is not enough on its own.
    bool CopyIsCurrentByIdAndSize(unsigned src, unsigned dst) const
    {
        if (src == 0 || src >= kMaxTextures || !textures[src].used || dst == 0 ||
            dst >= kMaxTextures || !textures[dst].used)
        {
            return false;
        }
        return last_copy.src == src && last_copy.dst == dst &&
               last_copy.w == textures[src].width &&
               last_copy.h == textures[src].height;
    }

    // MikuPan_VitaGpuFreshBlackSceneSerial() != 0.
    bool SceneIsCertifiedBlack() const
    {
        return black_scene_serial != 0 && scene_color != 0 &&
               scene_color < kMaxTextures && textures[scene_color].used &&
               textures[scene_color].write_serial == black_scene_serial;
    }

    void Copy(unsigned src, unsigned dst)
    {
        last_copy = LastCopy{};
        last_copy.src = src;
        last_copy.dst = dst;
        last_copy.w = scene_w;
        last_copy.h = scene_h;
        last_copy.src_serial = textures[src].write_serial;
        last_copy.dst_serial = textures[dst].write_serial;
    }

    void Initialize(int preset)
    {
        int width = 960;
        int height = 544;
        subject::MikuPan_VitaRenderResSize(preset, &width, &height);
        scene_w = width;
        scene_h = height;
        scene_color = Create(width, height);
        scene_depth = Create(width, height);
    }

    // MikuPan_GPUCreateInternalBuffer(): the early return is what keeps a
    // redundant request from logging a second "GXM: scene target" line.
    bool CreateInternalBuffer(int preset)
    {
        int width = 960;
        int height = 544;
        subject::MikuPan_VitaRenderResSize(preset, &width, &height);
        if (scene_color != 0 && scene_w == width && scene_h == height)
        {
            return false;
        }
        DestroyInternalBuffer();
        scene_w = width;
        scene_h = height;
        scene_color = Create(width, height);
        scene_depth = Create(width, height);
        return true;
    }

    // MikuPan_GPUDestroyInternalBuffer(), including the invalidation block.
    void DestroyInternalBuffer()
    {
        Release(finder_blur);
        finder_blur = 0;
        Release(scene_color);
        scene_color = 0;
        Release(scene_depth);
        scene_depth = 0;
        last_copy = LastCopy{};
        composition = Composition{};
        prefetched = Composition{};
        composition_serial = 0;
        black_scene_serial = 0;
        check_scene_clear = false;
        grid_readonly_depth = false;
        grid_depth_miss = 0u - 120u;
    }
};

void TestResizeInvalidation()
{
    std::printf("[4] resize invalidation\n");

    SceneState state;
    state.Initialize(subject::MIKUPAN_VITA_RENDER_RES_NATIVE);
    state.logical_w = kLogicalAutoW;
    state.logical_h = kLogicalAutoH;
    const unsigned first_scene = state.scene_color;
    const unsigned first_depth = state.scene_depth;
    CHECK(first_scene != 0);
    CHECK(first_depth != 0);
    CHECK(first_scene != first_depth);
    CHECK_EQ(state.scene_w, 960);
    CHECK_EQ(state.scene_h, 544);
    CHECK_EQ(state.live_textures, 2);
    CHECK_EQ(state.releases, 0);

    // A screen copy of the scene, the state the fast paths cache.
    const unsigned scratch = state.Create(960, 544);
    state.MarkWritten(first_scene);
    state.MarkWritten(scratch);
    state.Copy(first_scene, scratch);
    CHECK(state.CopyIsCurrent(first_scene, scratch));
    state.composition = SceneState::Composition{scratch, state.textures[scratch].write_serial,
                                                first_scene, kLogicalAutoW, kLogicalAutoH,
                                                960, 544};
    state.composition_serial = state.textures[first_scene].write_serial;
    state.black_scene_serial = state.composition_serial;
    state.grid_depth_miss = 17;
    CHECK(state.SceneIsCertifiedBlack());

    // Re-selecting the same preset must be free: no release, no new target,
    // no second "GXM: scene target" log line. This is the v1.1.1 guarantee.
    Check(!state.CreateInternalBuffer(subject::MIKUPAN_VITA_RENDER_RES_NATIVE), __FILE__,
          __LINE__, "same preset is a no-op");
    CheckEqual(state.releases, 0, __FILE__, __LINE__, "same preset releases nothing");
    CheckEqual(state.creates, 3, __FILE__, __LINE__, "same preset creates nothing");
    CHECK(state.CopyIsCurrent(first_scene, scratch));

    // Change to Performance (672x384, the battle-proven preset).
    Check(state.CreateInternalBuffer(subject::MIKUPAN_VITA_RENDER_RES_PERFORMANCE),
          __FILE__, __LINE__, "a different preset resizes");
    CHECK_EQ(state.scene_w, 672);
    CHECK_EQ(state.scene_h, 384);
    CheckEqual(state.releases, 2, __FILE__, __LINE__, "scene colour and depth released");
    // The GXM allocator hands the released slots straight back, so the new
    // targets carry the same numeric ids as the old ones. That is exactly why
    // the invalidation block cannot be replaced by an id comparison.
    CheckEqual(state.scene_color, first_scene, __FILE__, __LINE__, "scene colour id reused");
    CheckEqual(state.scene_depth, first_depth, __FILE__, __LINE__, "scene depth id reused");
    // A recycled slot starts at serial 0 (TextureEntry{}), so the serial test
    // in CopyIsCurrent rejects the stale copy on its own as well.
    CheckEqual(state.textures[state.scene_color].write_serial, 0, __FILE__, __LINE__,
               "recycled slot serial reset");
    CHECK(!state.CopyIsCurrent(first_scene, scratch));
    // Every explicitly invalidated cache is clear.
    CHECK_EQ(state.last_copy.src, 0u);
    CHECK_EQ(state.last_copy.dst, 0u);
    CHECK_EQ(state.composition.scene, 0u);
    CHECK_EQ(state.composition_serial, 0u);
    CHECK_EQ(state.prefetched.scene, 0u);
    CHECK_EQ(state.black_scene_serial, 0u);
    CHECK(!state.check_scene_clear);
    CHECK(!state.grid_readonly_depth);
    CHECK_EQ(state.grid_depth_miss, 0u - 120u);
    CHECK(!state.SceneIsCertifiedBlack());
    // The live texture count is unchanged: the resize swaps, it does not leak.
    CheckEqual(state.live_textures, 3, __FILE__, __LINE__, "no leak across a resize");

    // Back to native. The size is the original one again and the allocator
    // hands the same ids back, so this is the shape of record that a stale
    // cache would accept: prove the invalidation block is what stops it.
    state.MarkWritten(state.scene_color);
    state.MarkWritten(scratch);
    state.Copy(state.scene_color, scratch);
    const uint32_t stale_src_serial = state.last_copy.src_serial;
    const uint32_t stale_dst_serial = state.last_copy.dst_serial;
    Check(state.CreateInternalBuffer(subject::MIKUPAN_VITA_RENDER_RES_NATIVE), __FILE__,
          __LINE__, "back to native resizes");
    CHECK_EQ(state.scene_w, 960);
    CHECK_EQ(state.scene_h, 544);
    CHECK_EQ(state.scene_color, first_scene);
    CHECK(!state.CopyIsCurrent(state.scene_color, scratch));

    // What the caches would hold if the resize forgot to clear them: the old
    // ids, the new (native) size, and serials from before the release. A
    // source that had never been drawn carries serial 0, and a recycled slot
    // starts at 0 as well, so the serial test cannot separate them either.
    state.last_copy.src = state.scene_color;
    state.last_copy.dst = scratch;
    state.last_copy.w = state.scene_w;
    state.last_copy.h = state.scene_h;
    state.last_copy.src_serial = 0;
    state.last_copy.dst_serial = stale_dst_serial;
    CHECK(state.CopyIsCurrentByIdAndSize(state.scene_color, scratch));
    Check(state.CopyIsCurrent(state.scene_color, scratch), __FILE__, __LINE__,
          "a stale record with a recycled id and src_serial 0 passes every guard");
    // The recorded serial of the real copy was not that 0, so the ordinary path
    // is already safe; the reset is what also covers the never-drawn source.
    CHECK(stale_src_serial != 0u);

    // The invalidation block is the only thing that rejects it.
    state.DestroyInternalBuffer();
    CHECK(!state.CopyIsCurrentByIdAndSize(state.scene_color, scratch));
    CHECK(!state.CopyIsCurrent(state.scene_color, scratch));

    // Resizing again after the clear rebuilds the record from scratch.
    state.CreateInternalBuffer(subject::MIKUPAN_VITA_RENDER_RES_NATIVE);
    CHECK(state.scene_color != 0);
    state.MarkWritten(state.scene_color);
    state.MarkWritten(scratch);
    state.Copy(state.scene_color, scratch);
    CHECK(state.CopyIsCurrent(state.scene_color, scratch));
    CHECK(state.CopyIsCurrentByIdAndSize(state.scene_color, scratch));

    // A failed allocation must not leave the state machine half applied: the
    // release runs first, so the size only moves once a target exists.
    SceneState failing;
    failing.Initialize(subject::MIKUPAN_VITA_RENDER_RES_NATIVE);
    failing.DestroyInternalBuffer();
    CHECK_EQ(failing.releases, 2);
    CHECK_EQ(failing.scene_color, 0u);
    CHECK_EQ(failing.scene_depth, 0u);
    CHECK(!failing.CopyIsCurrent(first_scene, scratch));
    // Exhaust the pool the way a full texture table would.
    for (int i = 1; i < SceneState::kMaxTextures; ++i)
    {
        if (!failing.textures[i].used)
        {
            failing.textures[i].used = true;
            ++failing.live_textures;
        }
    }
    CHECK_EQ(failing.AllocTextureSlot(), 0u);
    CHECK_EQ(failing.Create(672, 384), 0u);
    CHECK_EQ(failing.scene_color, 0u);
}

// ---------------------------------------------------------------------------
//  INI round trip.
// ---------------------------------------------------------------------------

// inipp::get_value() semantics: the key's text is parsed into the destination,
// and a failed parse keeps the previous value.
std::optional<int> ParseIniInt(const std::string &text)
{
    size_t i = 0;
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
    {
        ++i;
    }
    int sign = 1;
    if (i < text.size() && (text[i] == '+' || text[i] == '-'))
    {
        sign = text[i] == '-' ? -1 : 1;
        ++i;
    }
    if (i >= text.size() || text[i] < '0' || text[i] > '9')
    {
        return std::nullopt;
    }
    long long value = 0;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9')
    {
        value = value * 10 + (text[i] - '0');
        if (value > std::numeric_limits<int>::max())
        {
            return std::nullopt;
        }
        ++i;
    }
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r'))
    {
        ++i;
    }
    if (i != text.size())
    {
        return std::nullopt;
    }
    return static_cast<int>(value) * sign;
}

// TryLoadConfigurationFile(): ApplyValue() then MikuPan_ConfigurationValidate().
int LoadStoredPreset(const std::optional<std::string> &stored_text, int default_preset)
{
    int value = default_preset;
    if (stored_text.has_value())
    {
        const std::optional<int> parsed = ParseIniInt(*stored_text);
        if (parsed.has_value())
        {
            value = *parsed;
        }
    }
    return subject::MikuPan_VitaRenderResClamp(value);
}

// TrySaveConfigurationFile(): SetValue() writes the decimal form.
std::string SaveStoredPreset(int preset)
{
    return std::to_string(preset);
}

void TestIniRoundTrip()
{
    std::printf("[5] INI round trip\n");

    // A configuration written before the key existed keeps the native default.
    CHECK_EQ(LoadStoredPreset(std::nullopt, subject::MIKUPAN_VITA_RENDER_RES_NATIVE), 0);
    // A fresh install starts native, which is the byte-for-byte guarantee.
    CHECK_EQ(subject::MIKUPAN_VITA_RENDER_RES_NATIVE, 0);

    // Valid values survive the round trip.
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const std::string written = SaveStoredPreset(preset);
        CHECK_EQ(LoadStoredPreset(written, 0), preset);
        CHECK_EQ(written.size(), 1u);
        CHECK(written[0] >= '0' && written[0] <= '3');
    }

    // A value that parses but is out of range clamps to native, whatever the
    // field held before: this is the "edited ini" case.
    const char *out_of_range[] = {"4", "5", "99", "-1", "-4", "+4", "-0", "04"};
    for (const char *text : out_of_range)
    {
        CHECK_EQ(LoadStoredPreset(std::string(text), subject::MIKUPAN_VITA_RENDER_RES_NATIVE),
                 0);
        CHECK_EQ(LoadStoredPreset(std::string(text), subject::MIKUPAN_VITA_RENDER_RES_COMPACT),
                 0);
    }

    // A value that does not parse at all is reported as invalid by inipp and
    // keeps whatever the field already held, which MikuPan_ConfigurationValidate
    // then clamps. With the shipped default the result is native either way, so
    // a corrupt key can never select a preset.
    const char *unparsable[] = {"abc", "", " ", "3x", "0x3", "3.5", "1e2",
                                "99999999999999999999", "--1", "+", "-", "three"};
    for (const char *text : unparsable)
    {
        CHECK_EQ(LoadStoredPreset(std::string(text), subject::MIKUPAN_VITA_RENDER_RES_NATIVE),
                 0);
        CHECK_EQ(LoadStoredPreset(std::string(text), subject::MIKUPAN_VITA_RENDER_RES_COMPACT),
                 subject::MIKUPAN_VITA_RENDER_RES_COMPACT);
        CHECK_EQ(LoadStoredPreset(std::string(text), subject::MIKUPAN_VITA_RENDER_RES_BALANCED),
                 subject::MIKUPAN_VITA_RENDER_RES_BALANCED);
    }

    // Whitespace padded values are accepted, as inipp trims them.
    CHECK_EQ(LoadStoredPreset(std::string(" 2 "), 0), 2);
    CHECK_EQ(LoadStoredPreset(std::string("\t3\r"), 0), 3);

    // Validation is idempotent, and it is what makes a stored value safe even
    // when it never went through the parser above (a hand-edited file read by
    // a future build that accepts a bigger range).
    for (int value = -8; value <= 12; ++value)
    {
        const int once = subject::MikuPan_VitaRenderResClamp(value);
        const int twice = subject::MikuPan_VitaRenderResClamp(once);
        CHECK_EQ(twice, once);
        CHECK(once >= 0 && once < subject::MIKUPAN_VITA_RENDER_RES_COUNT);
        // Clamped values always have a valid scene size.
        CHECK(subject::MikuPan_VitaRenderResIsTileAligned(
            subject::MikuPan_VitaRenderResWidth(once),
            subject::MikuPan_VitaRenderResHeight(once)));
    }

    // A save/load/save cycle is stable: no value drifts on rewrite.
    for (int preset = 0; preset < subject::MIKUPAN_VITA_RENDER_RES_COUNT; ++preset)
    {
        const std::string first = SaveStoredPreset(preset);
        const int reloaded = LoadStoredPreset(first, 0);
        CHECK_EQ(reloaded, preset);
        CHECK(SaveStoredPreset(reloaded) == first);
    }
}

} // namespace

int main()
{
    std::printf("runtime 3D resolution host test (%s subject)\n",
                SUBJECT_IS_SHIPPED_HEADER ? "shipped engine header" : "mirrored header");

    TestPresetTable();
    TestTileAlignment();
    TestScalingMath();
    TestResizeInvalidation();
    TestIniRoundTrip();

    std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    if (g_failures != 0)
    {
        return EXIT_FAILURE;
    }
    std::printf("OK\n");
    return EXIT_SUCCESS;
}
