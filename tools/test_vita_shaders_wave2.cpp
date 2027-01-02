// Clang's vector extensions preserve Cg swizzles and half-width storage.
// This compares host arithmetic and sample requests, not GPU rounding or filtering.
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

using half = _Float16;
using half3 = half __attribute__((ext_vector_type(3)));
using half4 = half __attribute__((ext_vector_type(4)));
using float2 = float __attribute__((ext_vector_type(2)));
using float3 = float __attribute__((ext_vector_type(3)));
using float4 = float __attribute__((ext_vector_type(4)));
using sampler2D = int;
static_assert(sizeof(half4) == 8 && sizeof(float4) == 16 && sizeof(float2) == 8);
using std::abs;
using std::max;
using std::min;

float2 make_float2(float x, float y) { return {x, y}; }
float3 make_float3(float x, float y, float z) { return {x, y, z}; }
half3 make_half3(half x, half y, half z) { return {x, y, z}; }
half4 make_half4(half3 v, half a) { return {v.x, v.y, v.z, a}; }
float4 make_float4(float3 v, float a) { return {v.x, v.y, v.z, a}; }
half3 to_half(float3 v) { return __builtin_convertvector(v, half3); }
half4 to_half(float4 v) { return __builtin_convertvector(v, half4); }
float2 max(float2 a, float2 b) { return {max(a.x,b.x), max(a.y,b.y)}; }
float3 max(float3 a, float3 b) { return {max(a.x,b.x), max(a.y,b.y), max(a.z,b.z)}; }
float3 pow(float3 a, float3 b) { return {powf(a.x,b.x), powf(a.y,b.y), powf(a.z,b.z)}; }
float rsqrt(float x) { return 1.f / sqrtf(x); }

template<class T> T clamp(T x, T lo, T hi) { return min(max(x, lo), hi); }
float2 clamp(float2 x, float2 lo, float2 hi) {
    return {clamp(x.x,lo.x,hi.x), clamp(x.y,lo.y,hi.y)};
}
template<class T> T saturate(T x) { return clamp(x, T(0), T(1)); }
float2 saturate(float2 x) { return {saturate(x.x), saturate(x.y)}; }
float3 saturate(float3 x) { return {saturate(x.x), saturate(x.y), saturate(x.z)}; }
half3 saturate(half3 x) { return {saturate(x.x), saturate(x.y), saturate(x.z)}; }
template<class V> auto dot(V a, V b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
template<class V, class T> V lerp(V a, V b, T t) { return a + (b-a)*t; }

struct Trace {
    bool discarded;
    int count, unit[3];
    float2 uv[3];
};
static Trace trace;
static float4 texels[3];

float4 tex2D(sampler2D unit, float2 uv) {
    int i = trace.count++;
    assert(i < 3);
    trace.unit[i] = unit;
    trace.uv[i] = uv;
    return texels[i];
}
half4 reject() {
    trace.discarded = true;
    return {};
}

using half2 = half __attribute__((ext_vector_type(2)));
half2 make_half2(half x, half y) { return {x,y}; }
half2 to_half(float2 a) { return __builtin_convertvector(a,half2); }
float2 to_float(half2 a) { return __builtin_convertvector(a,float2); }
float2 rsqrt(float2 a) { return {rsqrt(a.x),rsqrt(a.y)}; }
half2 max(half2 a,half b) { return {max(a.x,b),max(a.y,b)}; }
half2 min(half2 a,half b) { return {min(a.x,b),min(a.y,b)}; }
half2 saturate(half2 a) { return {saturate(a.x),saturate(a.y)}; }
#include "fragments.inc"

static std::mt19937 rng;
static unsigned pairs;
static float random_value() { return float(int(rng() % 8193) - 2048) / 4096.f; }
static float flag() { return float(rng() & 1); }
static float4 vec() { return {random_value(), random_value(), random_value(), random_value()}; }
static float edge(unsigned i, float threshold) {
    switch (i % 8) {
        case 0: return std::nextafter(threshold, 0.f);
        case 1: return threshold;
        case 2: return std::nextafter(threshold, 1.f);
        case 3: return -0.f;
        case 4: return 1.f;
        default: return random_value();
    }
}

// Take the adjacent half values. Adjacent float32 values round back to the
// same half before either alpha test sees them.
static float alpha(unsigned i) {
    if (i % 8 > 2) return edge(i, .004f);
    constexpr float step = 0x1p-18f; // half ULP in [2^-8, 2^-7)
    return float(half(.004f)) + (int(i % 8) - 1) * step;
}

template<class Shader>
void compare(Shader &s, const char *name, unsigned seed, int sample) {
    trace = {};
    auto expected = s.reference();
    auto reads = trace;
    trace = {};
    auto result = s.run();
    bool equal = reads.discarded == trace.discarded && reads.count == trace.count &&
                 !memcmp(&expected, &result, sizeof(result));
    for (int j = 0; equal && j < reads.count; ++j)
        equal = reads.unit[j] == trace.unit[j] &&
                !memcmp(&reads.uv[j], &trace.uv[j], sizeof(float2));
    if (!equal) {
        fprintf(stderr, "%s seed %u case %d: RGBA/discard or texture mismatch (%d vs %d reads)\n",
                name, seed, sample, reads.count, trace.count);
        exit(1);
    }
    ++pairs;
}

static void post(unsigned seed, int i) {
    postprocess_f s{};
    s.vUV = vec().xy;
    s.vColor = vec();
    s.uAuxTexture = 1;
    s.uTextureSize = {i % 7 ? 960.f : 0.f, i % 9 ? 544.f : 1.f, 0, 0};
    s.uPhotoNegativeContentRect = {0, 0, 1, 1};
    s.uPhotoNegativeRect = {.25f, .25f, .75f, .75f};
    s.uParams0 = {0, 0, 1, 1};
    s.uParams1 = {0, random_value(), 1, 0};
    s.uPs2Feedback = {edge(i, .001f), random_value(), random_value(), edge(i / 8, .0001f)};
    s.uPadFlags = {flag(), flag(), 0, 0};
    if (i & 64) {
        s.uParams0.zw = vec().xy;
        s.uParams1.z = random_value();
        s.uScreenNegative = vec();
        s.uFlags2 = {flag(), flag(), flag(), 0};
    }
    compare(s, "postprocess", seed, i);
}

static void heat(unsigned seed, int i) {
    heat_haze_f s{};
    s.vWpos = vec() * 960.f;
    s.vUV = vec().xy;
    s.vDstUV = vec().xy;
    s.vColor = to_half(vec());
    s.vColor.a = half(alpha(i / 10));
    s.uRenderSize = {i % 7 ? 960.f : 0.f, i % 9 ? 544.f : 1.f, 0, 0};
    s.uFramebufferUvOffset = vec();
    s.uFramebufferUvScale = vec();
    s.uFramebufferContentUvMax = s.uFramebufferUvOffset + saturate(vec().xy).xyxy;
    s.uFlags2 = {flag(), 0, 0, float(i % 10 - 2)};
    compare(s, "heat haze", seed, i);
}

template<class Shader>
void mesh(unsigned seed, int i, const char *name) {
    Shader s{};
    s.vUV = vec().xy;
    s.vLitColor = to_half(vec());
    s.vNormalVS = to_half(vec().xyz);
    s.vViewPos = vec().xyz;
    s.uFog = {0, 1, 0, 0};
    s.uFogColor = to_half(vec());
    s.uMaterialAlpha = to_half(vec());
    s.uFlags0 = {0, float(i % 13 == 0), float(i % 17 == 0), 0};
    s.uFlags1.x = flag();
    s.uFlags2.x = half(flag());
    s.uFlags3.x = half(flag());
    s.uFixedAlpha.x = random_value();
    s.uSpotCount.x = float(i % 4);
    for (int j = 0; j < 3; ++j) {
        s.uSpotPos[j] = vec();
        if (i % 19 == j) s.uSpotPos[j].xyz = s.vViewPos;
        s.uSpotDir[j] = to_half(vec());
        s.uSpotDiff[j] = to_half(vec());
        s.uSpotSpec[j] = to_half(vec());
        s.uSpotPow[j] = vec();
        s.uSpotInt[j] = {edge(rng(), .5f), random_value(), 0, 0};
    }
    compare(s, name, seed, i);
}

template<class One,class Pair>
void diffuse(int i) {
    One a{};
    Pair b{};
    const int k=i&1;
    a.vUV=b.vUV=vec().xy;
    a.vViewPos=b.vViewPos=vec().xyz;
    a.vNormalVS=b.vNormalVS=to_half(vec().xyz);
    a.vLitColor=b.vLitColor=to_half(vec());
    a.uFog=b.uFog=float4{0,1,0,0};
    a.uFogColor=b.uFogColor=to_half(vec());
    a.uBwAlpha=b.uBwAlpha=to_half(vec());
    a.uSpotPos=b.uSpotPos[k]=vec();
    a.uSpotDir=b.uSpotDir[k]=to_half(vec());
    a.uSpotDiff=b.uSpotDiff[k]=to_half(vec());
    a.uSpotInt=b.uSpotInt[k]=float4{.5f,2.f,float(i%29),0};
    b.uSpotPos[1-k]=vec();
    b.uSpotPos[1-k].z=b.vViewPos.z-10;
    b.uSpotDir[1-k].z=1;
    b.uSpotDiff[1-k]=to_half(vec());
    b.uSpotInt[1-k]=float4{.5f,2,12,0};
    trace={};
    const auto one=a.run();
    const auto request=trace;
    trace={};
    const auto pair=b.run();
    assert(!memcmp(&one,&pair,sizeof(one)) && trace.discarded==request.discarded);
    assert(trace.count==1 && request.count==1 && trace.unit[0]==request.unit[0] &&
           !memcmp(trace.uv,request.uv,sizeof(trace.uv)));
}

int main() {
    for (unsigned seed : {6u, 163u, 907423u}) {
        rng.seed(seed);
        for (int i = 0; i < 4096; ++i) {
            for (auto &value : texels) value = vec();
            post(seed, i);
            heat(seed, i);
            texels[0].a = alpha(i / 4);
            diffuse<mesh_opaque_spot1du_f,mesh_opaque_spot2du_f>(i);
            diffuse<mesh_cutout_spot1du_f,mesh_cutout_spot2du_f>(i);
            mesh<mesh_opaque_f>(seed, i, "opaque");
            mesh<mesh_cutout_f>(seed, i, "cutout");
        }
    }
    puts("24576 bit-exact diffuse pairs, alternating light slots");
    printf("%u bit-exact fragment pairs (RGBA, discard, texture units and UV)\n", pairs);
}
