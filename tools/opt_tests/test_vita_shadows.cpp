/*
 * test_vita_shadows.cpp - host test for the opt-in Vita dynamic shadow bundle.
 *
 * Standalone C++17, no engine headers. Build and run with
 *
 *   clang++ -std=c++17 -O1 -g -fsanitize=address,undefined
 *       -fno-omit-frame-pointer test_vita_shadows.cpp -o test_vita_shadows
 *   ./test_vita_shadows
 *
 * What is actually being checked, and why it is worth checking:
 *
 * 1. Receiver culling. AssignShadow()/CheckBoundingBoxShadowTrace() in
 *    graphics/graph3d/shadow.cpp decides whether each room mesh is re-drawn
 *    for a caster by ANDing the six VU0 clip masks of the mesh's eight corner
 *    points in the projector's light-aligned space, against three planes
 *    (mask 0x2a: X_NEG | Y_NEG | Z_NEG). That test is the only thing standing
 *    between "Miku has a shadow" and "the whole room is re-rasterised". A false
 *    negative silently drops a receiver (a hole in the shadow), a false
 *    positive re-draws geometry for nothing. Both are checked here against the
 *    analytic form of the same predicate: a convex box is entirely outside a
 *    half-space iff its eight corners are, so the corner-AND test must agree
 *    with "the box's maximum signed distance on every tested plane" exactly,
 *    for every box, not just on average.
 *
 * 2. shadow_recv_f border and alpha math. The shader used to `discard` three
 *    times (w <= 0, uv/z out of range, alpha <= 0.001) and swapped v with
 *    1.0 - v. The replacement folds the flip and the [0,1] mapping into the
 *    vertex stage and masks alpha instead of branching. Depth writes are off
 *    in that pass and the blend is SRC_ALPHA / ONE_MINUS_SRC_ALPHA, so a zero
 *    alpha fragment must be indistinguishable from a discarded one: that is
 *    checked against the exact blend equation, including the alpha channel and
 *    the inclusive [0,1] borders the original `discard` allowed.
 *
 * 3. Setting clamping and lifecycle. MikuPan_SetShadowMode() is the only writer
 *    of the mode, the enabled flag, the deferred-caster flag and the R8 size.
 *    The test drives the same state machine and checks that the one-shot
 *    "caster ready" handshake between the pre-scene pass and DrawShadow can
 *    never fire twice in a frame or leak into the next one.
 */

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace
{
int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char *what, const char *detail = nullptr)
{
    ++g_checks;
    if (ok)
    {
        return;
    }
    ++g_failures;
    std::printf("FAIL %s", what);
    if (detail != nullptr)
    {
        std::printf(": %s", detail);
    }
    std::printf("\n");
}

void CheckNear(float a, float b, float eps, const char *what)
{
    ++g_checks;
    if (std::fabs(a - b) <= eps)
    {
        return;
    }
    ++g_failures;
    std::printf("FAIL %s: %.9g vs %.9g\n", what, (double) a, (double) b);
}

/* ------------------------------------------------------------------------- */
/* 1. Receiver culling                                                       */
/* ------------------------------------------------------------------------- */

struct Vec3
{
    float x, y, z;
};

struct Aabb
{
    Vec3 lo, hi;
};

/* The three planes CheckBoundingBoxShadowTrace() tests in its first stage. */
enum
{
    VU0_CLIP_X_NEG = 1 << 1,
    VU0_CLIP_Y_NEG = 1 << 3,
    VU0_CLIP_Z_NEG = 1 << 5,
    VU0_CLIP_MASK = VU0_CLIP_X_NEG | VU0_CLIP_Y_NEG | VU0_CLIP_Z_NEG,
};

/*
 * The caster's world box becomes the reference slab, exactly like
 * SetShadowCamera()'s "cbbox" step: translate so the slab's min corner is the
 * origin, so the slab spans [0, extent] on every axis. The engine also rotates
 * the frame with GetRotMatrixYZPlain()/GetRotMatrixZAxis(); that is a pure
 * rotation applied to the reference box and the tested box alike, so it does
 * not change the relative test this file verifies.
 */
Vec3 ToSlab(const Aabb &caster, const Vec3 &p)
{
    return Vec3{p.x - caster.lo.x, p.y - caster.lo.y, p.z - caster.lo.z};
}

/* One corner, as ShadowBoundClip() scores it against the three planes. */
int CornerClip(const Vec3 &v)
{
    int ret = 0;
    if (v.x < 0.0f)
    {
        ret |= VU0_CLIP_X_NEG;
    }
    if (v.y < 0.0f)
    {
        ret |= VU0_CLIP_Y_NEG;
    }
    if (v.z < 0.0f)
    {
        ret |= VU0_CLIP_Z_NEG;
    }
    return ret;
}

/*
 * CheckBoundingBoxShadowTrace()'s first stage: AND the eight corner masks (then
 * AND with 0x2a, which only keeps the three negative planes). Non-zero means
 * every corner is outside the same plane, so the box is entirely outside the
 * slab and the mesh is not a receiver.
 */
bool CornerTestAccepts(const Aabb &caster, const Aabb &box)
{
    int clip = VU0_CLIP_MASK;
    for (int i = 0; i < 8; ++i)
    {
        Vec3 corner{(i & 1) ? box.hi.x : box.lo.x,
                    (i & 2) ? box.hi.y : box.lo.y,
                    (i & 4) ? box.hi.z : box.lo.z};
        clip &= CornerClip(ToSlab(caster, corner));
    }
    return clip == 0;
}

/*
 * The same predicate in closed form: a convex box lies entirely outside a
 * half-space iff its *maximum* signed distance on that plane is negative, and
 * the maximum over a box is attained at its coordinate-wise extreme.
 */
bool AnalyticAccepts(const Aabb &caster, const Aabb &box)
{
    const float max_x = box.hi.x - caster.lo.x;
    const float max_y = box.hi.y - caster.lo.y;
    const float max_z = box.hi.z - caster.lo.z;
    return max_x >= 0.0f && max_y >= 0.0f && max_z >= 0.0f;
}

/*
 * Second stage: the projector's own [0,1] x [0,1] window, i.e. the box
 * projected onto the plane perpendicular to the light. Which world axes that
 * plane uses is decided by the light's dominant axis; the game's player shadow
 * looks mostly straight down (`tmpvec[1] = -1.0f` in gra3d.cpp), so the window
 * ends up being the x/z rectangle.
 */
void WindowAxes(const Vec3 &dir, int *u_axis, int *v_axis)
{
    const float ax = std::fabs(dir.x);
    const float ay = std::fabs(dir.y);
    const float az = std::fabs(dir.z);

    if (ax >= ay && ax >= az)
    {
        *u_axis = 1; /* x is the light axis: the window spans y/z */
        *v_axis = 2;
    }
    else if (ay >= ax && ay >= az)
    {
        *u_axis = 0; /* y is the light axis: the window spans x/z */
        *v_axis = 2;
    }
    else
    {
        *u_axis = 0;
        *v_axis = 1;
    }
}

bool ProjectorWindowAccepts(const Aabb &box, const Aabb &caster, const Vec3 &dir)
{
    int u_axis, v_axis;
    WindowAxes(dir, &u_axis, &v_axis);

    const float *lo = &box.lo.x;
    const float *hi = &box.hi.x;
    const float *clo = &caster.lo.x;
    const float *chi = &caster.hi.x;

    const float u0 = lo[u_axis] - clo[u_axis];
    const float u1 = hi[u_axis] - clo[u_axis];
    const float v0 = lo[v_axis] - clo[v_axis];
    const float v1 = hi[v_axis] - clo[v_axis];

    return (u1 >= 0.0f) && (u0 <= chi[u_axis] - clo[u_axis]) &&
           (v1 >= 0.0f) && (v0 <= chi[v_axis] - clo[v_axis]);
}

struct Rng
{
    unsigned long long s;
    explicit Rng(unsigned long long seed) : s(seed) {}
    unsigned int Next()
    {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        return (unsigned int) (s >> 33);
    }
    float Float(float lo, float hi)
    {
        const float t = (float) (Next() & 0xFFFFFFu) / (float) 0xFFFFFFu;
        return lo + (hi - lo) * t;
    }
};

void TestReceiverCulling()
{
    /* A caster the size of Miku's 160cm box standing on the ground. */
    const Aabb caster{{-400.0f, 0.0f, -400.0f}, {400.0f, 1600.0f, 400.0f}};

    /* Hand-checked cases first, so a broken analytic form cannot agree with a
     * broken corner test. */
    {
        const Aabb inside{{-100.0f, 0.0f, -100.0f}, {100.0f, 50.0f, 100.0f}};
        Check(CornerTestAccepts(caster, inside), "box inside the slab is kept");
        Check(AnalyticAccepts(caster, inside), "analytic keeps a box inside the slab");
    }
    {
        const Aabb below{{-100.0f, -900.0f, -100.0f}, {100.0f, -100.0f, 100.0f}};
        Check(!CornerTestAccepts(caster, below), "box under the slab is culled");
        Check(!AnalyticAccepts(caster, below), "analytic culls a box under the slab");
    }
    {
        /* Stage 1 is a half-space test on the three *negative* planes only
         * (mask 0x2a), so a box beside the caster survives it: the reference
         * slab is anchored at the caster's min corner and extends to +infinity
         * on every axis. Stage 2, the projector window, is what rejects it.
         * This is why the room walk is conservative and why the receiver
         * re-draw cost tracks the projector window, not the room. */
        const Aabb right{{900.0f, 0.0f, -100.0f}, {1400.0f, 100.0f, 100.0f}};
        Check(CornerTestAccepts(caster, right),
              "stage 1 keeps a box beside the caster (half-space test)");
        Check(!ProjectorWindowAccepts(right, caster, Vec3{0.0f, -1.0f, 0.2f}),
              "stage 2 rejects a box outside the projector window");
    }
    {
        /* Straddles the slab edge: shared receivers (walls the shadow falls
         * across) must survive. */
        const Aabb straddle{{300.0f, 400.0f, -100.0f}, {900.0f, 500.0f, 100.0f}};
        Check(CornerTestAccepts(caster, straddle), "box straddling the slab is kept");
        Check(AnalyticAccepts(caster, straddle), "analytic keeps a straddling box");
    }
    {
        /* Touches the slab corner exactly: the engine's comparisons are strict
         * (< 0), so a box resting on the plane is still a receiver. */
        const Aabb touching{{-400.0f, -1600.0f, -400.0f}, {400.0f, 0.0f, 400.0f}};
        Check(CornerTestAccepts(caster, touching), "box touching the slab plane is kept");
        Check(AnalyticAccepts(caster, touching), "analytic keeps a touching box");
    }

    /* Exhaustive property check. Around the slab, boxes both overlapping and
     * clear of it, including degenerate (flat/zero-size) ones. */
    Rng rng(0x5eed1234u);
    int false_negatives = 0;
    int false_positives = 0;
    int accepted = 0;
    int rejected = 0;
    for (int i = 0; i < 200000; ++i)
    {
        const float cx = rng.Float(-3000.0f, 3000.0f);
        const float cy = rng.Float(-3000.0f, 3000.0f);
        const float cz = rng.Float(-3000.0f, 3000.0f);
        const float sx = rng.Float(0.0f, 1200.0f);
        const float sy = rng.Float(0.0f, 1200.0f);
        const float sz = rng.Float(0.0f, 1200.0f);
        const Aabb box{{cx, cy, cz}, {cx + sx, cy + sy, cz + sz}};

        const bool corner = CornerTestAccepts(caster, box);
        const bool analytic = AnalyticAccepts(caster, box);
        if (analytic && !corner)
        {
            ++false_negatives;
        }
        if (!analytic && corner)
        {
            ++false_positives;
        }
        accepted += corner ? 1 : 0;
        rejected += corner ? 0 : 1;
    }
    Check(false_negatives == 0, "receiver culling has no false negatives");
    Check(false_positives == 0, "receiver culling rejects every box outside the slab");
    Check(accepted > 1000 && rejected > 1000,
          "the random sweep exercises both outcomes");
    std::printf("  culling sweep: accepted=%d rejected=%d\n", accepted, rejected);

    /* The projector-window stage must also be conservative: a box whose
     * projection touches the window is kept. */
    const Vec3 dir{0.0f, -1.0f, 0.2f};
    int window_false_negatives = 0;
    for (int i = 0; i < 50000; ++i)
    {
        const float cx = rng.Float(-3000.0f, 3000.0f);
        const float cy = rng.Float(-3000.0f, 3000.0f);
        const float cz = rng.Float(-3000.0f, 3000.0f);
        const float s = rng.Float(0.0f, 900.0f);
        const Aabb box{{cx, cy, cz}, {cx + s, cy + s, cz + s}};
        if (!AnalyticAccepts(caster, box))
        {
            continue;
        }
        /* Inside the slab and overlapping the window must never be rejected by
         * the window stage: compute the same overlap independently. */
        int u_axis, v_axis;
        WindowAxes(dir, &u_axis, &v_axis);
        const float *blo = &box.lo.x, *bhi = &box.hi.x;
        const float *clo = &caster.lo.x, *chi = &caster.hi.x;
        const bool window = ProjectorWindowAccepts(box, caster, dir);
        const bool really_overlaps =
            (bhi[u_axis] >= clo[u_axis]) && (blo[u_axis] <= chi[u_axis]) &&
            (bhi[v_axis] >= clo[v_axis]) && (blo[v_axis] <= chi[v_axis]);
        if (really_overlaps && !window)
        {
            ++window_false_negatives;
        }
    }
    Check(window_false_negatives == 0, "projector window culling has no false negatives");
}

/* ------------------------------------------------------------------------- */
/* 2. shadow_recv_f border and alpha math                                    */
/* ------------------------------------------------------------------------- */

struct RecevierOut
{
    float alpha;
    bool discarded; /* what the previous three-discard shader did */
    float u, v;
};

/* shadow_recv_v.cg: fold projector space into [0,1] texture space with the map's
 * y flipped. */
void ReceiverVertexFold(const float ndc[4], float out_clip[4])
{
    out_clip[0] = ndc[0] * 0.5f + 0.5f;
    out_clip[1] = ndc[1] * -0.5f + 0.5f;
    out_clip[2] = ndc[2] * 0.5f + 0.5f;
    out_clip[3] = ndc[3] * 1.0f + 0.0f;
}

/* shadow_recv_f.cg, new version: no discard, masked alpha. */
RecevierOut ReceiverFragmentNew(const float clip[4], float occluded, float strength)
{
    RecevierOut out{};
    const float invw = 1.0f / (clip[3] > 1.0f / 65536.0f ? clip[3] : 1.0f / 65536.0f);
    const float u = clip[0] * invw;
    const float v = clip[1] * invw;
    const float z = clip[2] * invw;

    const float lo_u = (u >= 0.0f) ? 1.0f : 0.0f;
    const float lo_v = (v >= 0.0f) ? 1.0f : 0.0f;
    const float hi_u = (u <= 1.0f) ? 1.0f : 0.0f;
    const float hi_v = (v <= 1.0f) ? 1.0f : 0.0f;
    const float inz = ((z >= 0.0f) ? 1.0f : 0.0f) * ((z <= 1.0f) ? 1.0f : 0.0f);
    const float inside = lo_u * lo_v * hi_u * hi_v * inz;

    out.u = u;
    out.v = v;
    out.alpha = occluded * strength * inside;
    out.discarded = false;
    return out;
}

/* The shipped version, for the equivalence check. */
RecevierOut ReceiverFragmentOld(const float ndc[4], float occluded, float strength)
{
    RecevierOut out{};
    if (ndc[3] <= 0.0f)
    {
        out.discarded = true;
        return out;
    }
    const float u = ndc[0] / ndc[3] * 0.5f + 0.5f;
    const float v = ndc[1] / ndc[3] * 0.5f + 0.5f;
    const float z = ndc[2] / ndc[3];
    out.u = u;
    out.v = 1.0f - v;
    if (u < 0.0f || u > 1.0f || (1.0f - v) < 0.0f || (1.0f - v) > 1.0f ||
        z < -1.0f || z > 1.0f)
    {
        out.discarded = true;
        return out;
    }
    const float alpha = occluded * strength;
    if (alpha <= 0.001f)
    {
        out.discarded = true;
        out.alpha = 0.0f;
        return out;
    }
    out.alpha = alpha;
    return out;
}

/* SRC_ALPHA / ONE_MINUS_SRC_ALPHA on both channels, as
 * MikuPan_GPUSetRenderState3D()'s normal blend configures for the pass. */
void BlendNormal(const float src[4], float dst[4])
{
    for (int i = 0; i < 4; ++i)
    {
        dst[i] = src[i] * src[3] + dst[i] * (1.0f - src[3]);
    }
}

void TestReceiverShaderMath()
{
    /* The vertex fold must place the projector's y = +1 on the map's top row
     * (v = 0) and keep w untouched. */
    {
        float clip[4];
        const float top[4] = {0.0f, 1.0f, 0.0f, 1.0f};
        ReceiverVertexFold(top, clip);
        CheckNear(clip[1], 0.0f, 1e-6f, "vertex fold flips v: ndc y=+1 -> v=0");
        CheckNear(clip[3], 1.0f, 1e-6f, "vertex fold keeps w");
        const float bottom[4] = {0.0f, -1.0f, 0.0f, 1.0f};
        ReceiverVertexFold(bottom, clip);
        CheckNear(clip[1], 1.0f, 1e-6f, "vertex fold flips v: ndc y=-1 -> v=1");
    }

    /* In range: full strength. Miku's PS2 shadow alpha is 0x40/128. */
    {
        const float ndc[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        float clip[4];
        ReceiverVertexFold(ndc, clip);
        const RecevierOut out = ReceiverFragmentNew(clip, 1.0f, 0x40 / 128.0f);
        CheckNear(out.alpha, 0.5f, 1e-6f, "receiver alpha is occluded * strength");
        CheckNear(out.u, 0.5f, 1e-6f, "centre of the map maps to u=0.5");
        CheckNear(out.v, 0.5f, 1e-6f, "centre of the map maps to v=0.5");
    }

    /* The borders are inclusive, exactly like the old `< 0 || > 1` discard. */
    for (int axis = 0; axis < 2; ++axis)
    {
        for (int edge = 0; edge < 2; ++edge)
        {
            const float e = edge == 0 ? 0.0f : 1.0f;
            const float ndc[4] = {axis == 0 ? (e * 2.0f - 1.0f) : 0.0f,
                                  axis == 1 ? (e * 2.0f - 1.0f) : 0.0f,
                                  0.0f, 1.0f};
            float clip[4];
            ReceiverVertexFold(ndc, clip);
            const RecevierOut out = ReceiverFragmentNew(clip, 1.0f, 0.5f);
            CheckNear(out.alpha, 0.5f, 1e-6f, "border pixel keeps the shadow");
        }
    }

    /* Just outside: nothing. */
    {
        const float ndc[4] = {1.02f, 0.0f, 0.0f, 1.0f};
        float clip[4];
        ReceiverVertexFold(ndc, clip);
        CheckNear(ReceiverFragmentNew(clip, 1.0f, 0.5f).alpha, 0.0f, 1e-6f,
                  "outside the map adds nothing");
        const float zout[4] = {0.0f, 0.0f, 1.02f, 1.0f};
        ReceiverVertexFold(zout, clip);
        CheckNear(ReceiverFragmentNew(clip, 1.0f, 0.5f).alpha, 0.0f, 1e-6f,
                  "outside the depth slab adds nothing");
    }

    /* Equivalence with the shipped shader over a sweep, judged by the blend
     * equation rather than by the alpha alone: a discarded fragment and a zero
     * alpha fragment must leave the tile identical. */
    Rng rng(0xC0FFEEu);
    int mismatches = 0;
    int discarded_old = 0;
    for (int i = 0; i < 200000; ++i)
    {
        const float ndc[4] = {rng.Float(-1.4f, 1.4f), rng.Float(-1.4f, 1.4f),
                              rng.Float(-1.4f, 1.4f), 1.0f};
        const float occluded = rng.Float(0.0f, 1.0f);
        const float strength = rng.Float(0.0f, 1.0f);

        const RecevierOut old_out = ReceiverFragmentOld(ndc, occluded, strength);
        float clip[4];
        ReceiverVertexFold(ndc, clip);
        const RecevierOut new_out = ReceiverFragmentNew(clip, occluded, strength);
        if (old_out.discarded)
        {
            ++discarded_old;
        }

        float dst_old[4] = {0.25f, 0.5f, 0.75f, 0.9f};
        float dst_new[4] = {0.25f, 0.5f, 0.75f, 0.9f};
        if (!old_out.discarded)
        {
            const float src[4] = {0.0f, 0.0f, 0.0f, old_out.alpha};
            BlendNormal(src, dst_old);
        }
        {
            const float src[4] = {0.0f, 0.0f, 0.0f, new_out.alpha};
            BlendNormal(src, dst_new);
        }
        /* Where the shipped shader kept the fragment the two must agree
         * exactly: same formula, same inputs. Where it discarded, the new one
         * writes an alpha the old one had already floored below 1/1000, which
         * cannot move an 8-bit channel by even one level - so compare there at
         * 8-bit depth, which is what the display sees. */
        const float tolerance = old_out.discarded ? (0.5f / 255.0f) : 1e-6f;
        for (int c = 0; c < 4; ++c)
        {
            if (std::fabs(dst_old[c] - dst_new[c]) > tolerance)
            {
                ++mismatches;
                break;
            }
        }
        if (std::fabs(old_out.u - new_out.u) > 1e-5f ||
            (!old_out.discarded && std::fabs(old_out.v - new_out.v) > 1e-5f))
        {
            ++mismatches;
        }
    }
    Check(mismatches == 0, "no-discard receiver matches the shipped discard version");
    Check(discarded_old > 1000, "the sweep exercises the discarded cases");
    std::printf("  receiver sweep: discarded_before=%d mismatches=%d\n",
                discarded_old, mismatches);

    /* A zero alpha write must not disturb the tile at all, including alpha. */
    {
        float dst[4] = {0.1f, 0.2f, 0.3f, 0.4f};
        float before[4];
        std::memcpy(before, dst, sizeof(before));
        const float src[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        BlendNormal(src, dst);
        Check(std::memcmp(before, dst, sizeof(before)) == 0,
              "alpha 0 leaves the tile bit-identical under normal blending");
    }
}

/* ------------------------------------------------------------------------- */
/* 3. Setting clamping and lifecycle                                          */
/* ------------------------------------------------------------------------- */

enum
{
    MODE_OFF = 0,
    MODE_PLAYER_FAST = 1,
    MODE_PLAYER_SHARP = 2,
};

/* Mirrors mikupan_shadow.cpp's state, which is what the whole bundle hangs on. */
struct ShadowState
{
    int mode = MODE_OFF;
    int enabled = 1;          /* desktop default in the engine */
    int caster_deferred = 0;
    int caster_ready = 0;
    int resolution = 256;     /* renderer.shadow_resolution default */
    int resize_pending = 0;
};

int ModeResolution(int mode)
{
    switch (mode)
    {
        case MODE_PLAYER_FAST:  return 128;
        case MODE_PLAYER_SHARP: return 256;
        default:                return 0;
    }
}

void SetShadowResolution(ShadowState &s, int size)
{
    if (size < 64)
    {
        size = 64;
    }
    if (size > 2048)
    {
        size = 2048;
    }
    if (size != s.resolution)
    {
        s.resolution = size;
        s.resize_pending = 1;
    }
}

void SetShadowMode(ShadowState &s, int mode)
{
    if (mode < MODE_OFF || mode > MODE_PLAYER_SHARP)
    {
        mode = MODE_OFF;
    }
    s.mode = mode;
    s.enabled = (mode != MODE_OFF) ? 1 : 0;
    s.caster_deferred = s.enabled;
    s.caster_ready = 0;
    const int size = ModeResolution(mode);
    if (size > 0)
    {
        SetShadowResolution(s, size);
    }
}

bool RoomCastersEnabled(const ShadowState &s)
{
    return s.mode == MODE_OFF;
}

void MarkCasterReady(ShadowState &s)
{
    s.caster_ready = 1;
}

/* DrawShadow vs DrawShadowPlayer: only the player's entry point may consume the
 * pre-pass map. The album/scene viewer (SceneDrawManShadow) draws apparition
 * shadows through the plain entry point, and for most apparitions its caster
 * model is pgirlshadow too, so the distinction has to be explicit rather than
 * inferred from the handle. */
bool TakeCaster(ShadowState &s, bool is_player = true)
{
    if (!is_player || !s.caster_deferred)
    {
        return false;
    }
    const bool ready = s.caster_ready != 0;
    s.caster_ready = 0;
    return ready;
}

void TestSettingLifecycle()
{
    /* The shipped default: off, and the renderer keeps whatever
     * renderer.shadow_resolution held. */
    ShadowState s;
    SetShadowMode(s, 0);
    Check(s.mode == MODE_OFF, "mode 0 stays Off");
    Check(s.enabled == 0, "mode 0 disables the shadow passes");
    Check(s.caster_deferred == 0, "mode 0 runs no deferred caster");
    Check(RoomCastersEnabled(s), "mode 0 leaves the room casters to the enabled flag");
    Check(s.resolution == 256, "mode 0 keeps the configured shadow_resolution");

    SetShadowMode(s, MODE_PLAYER_FAST);
    Check(s.mode == MODE_PLAYER_FAST, "mode 1 is stored");
    Check(s.enabled == 1, "mode 1 enables the shadow passes");
    Check(s.caster_deferred == 1, "mode 1 defers the caster to the pre-pass");
    Check(!RoomCastersEnabled(s), "mode 1 drops the room casters");
    Check(s.resolution == 128, "mode 1 uses a 128 px map");
    Check(s.resize_pending == 1, "mode 1 requests a rebuild of the map");
    Check((size_t) s.resolution * s.resolution == 16384u,
          "mode 1 costs 16 KiB of VRAM");

    SetShadowMode(s, MODE_PLAYER_SHARP);
    Check(s.resolution == 256, "mode 2 uses a 256 px map");
    Check((size_t) s.resolution * s.resolution == 65536u,
          "mode 2 costs 64 KiB of VRAM");
    Check(!RoomCastersEnabled(s), "mode 2 drops the room casters");

    /* Clamping: an ini value out of range must land on Off, not on "mode 3". */
    SetShadowMode(s, 3);
    Check(s.mode == MODE_OFF, "mode 3 clamps to Off");
    Check(s.enabled == 0, "clamped mode is disabled");
    SetShadowMode(s, -7);
    Check(s.mode == MODE_OFF, "negative mode clamps to Off");

    /* Pre-pass handshake: exactly one caster per frame, and it cannot leak. */
    ShadowState t;
    SetShadowMode(t, MODE_PLAYER_FAST);
    Check(!TakeCaster(t), "no caster is ready before the pre-pass runs");
    MarkCasterReady(t);
    Check(TakeCaster(t), "the pre-pass arms one caster");
    Check(!TakeCaster(t), "a second DrawShadow in the same frame gets nothing");
    MarkCasterReady(t);
    SetShadowMode(t, MODE_PLAYER_SHARP);
    Check(!TakeCaster(t), "changing the mode drops a pending caster");

    /* Off->on->off leaves no armed caster behind. */
    SetShadowMode(t, MODE_PLAYER_FAST);
    MarkCasterReady(t);
    SetShadowMode(t, MODE_OFF);
    Check(!TakeCaster(t), "turning shadows off clears the armed caster");
    Check(!t.caster_deferred, "turning shadows off stops the pre-pass");

    /* Only the player's DrawShadow may consume the pre-pass map, and a
     * non-player caster must leave it armed for the player. */
    ShadowState w;
    SetShadowMode(w, MODE_PLAYER_FAST);
    MarkCasterReady(w);
    Check(!TakeCaster(w, false), "an apparition caster never uses the player map");
    Check(TakeCaster(w, true), "the player's caster still finds the map armed");

    /* With the mode off there is no deferred caster at all, so even the player
     * entry point must not skip its own caster pass. */
    ShadowState z;
    MarkCasterReady(z);
    Check(!TakeCaster(z, true), "mode off never defers a caster");

    /* Resolution changes must not be silently ignored when switching back. */
    ShadowState u;
    SetShadowMode(u, MODE_PLAYER_SHARP);
    u.resize_pending = 0;
    SetShadowMode(u, MODE_PLAYER_FAST);
    Check(u.resize_pending == 1, "switching sharp->fast rebuilds the map");
}

/* ------------------------------------------------------------------------- */
/* Tile traffic model used by DESIGN.md                                      */
/* ------------------------------------------------------------------------- */

void TestSplitCostModel()
{
    /* 960x544 scene, RGBA8 colour + S8D24 depth. */
    const size_t w = 960, h = 544;
    const size_t colour = w * h * 4u;
    const size_t depth = w * h * 4u;
    const size_t per_split = 2u * (colour + depth); /* store + reload both */
    Check(per_split == 8355840u, "one mid-frame split moves 8,355,840 bytes");

    const size_t room_casters = 9; /* the observed 8..10 per frame */
    const size_t desktop_bytes = per_split * (room_casters + 1);
    const size_t fast_bytes = 128u * 128u * 2u; /* 16 KiB, store + reload */
    Check(desktop_bytes > 80000000u, "the PS2 path moves >80 MB of tiles per frame");
    Check(fast_bytes == 32768u, "the pre-scene pass moves 32 KiB");
    std::printf("  tile traffic/frame: desktop=%zu B vita=%zu B ratio=%.0fx\n",
                desktop_bytes, fast_bytes,
                (double) desktop_bytes / (double) fast_bytes);
}

} /* namespace */

int main()
{
    std::printf("vita dynamic shadows: host test\n");
    TestReceiverCulling();
    TestReceiverShaderMath();
    TestSettingLifecycle();
    TestSplitCostModel();

    std::printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
