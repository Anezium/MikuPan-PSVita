// Host Cg subset for the rigid mesh vertex shaders. The generated functions
// below use the original Cg bodies, including lighting order and half casts.
namespace cg {
using std::clamp;
using std::max;
using std::min;

struct float2 { float x, y; };
struct float3 {
    float x, y, z;
    float3() = default;
    float3(float x, float y, float z) : x(x), y(y), z(z) {}
    float3 &operator+=(float3 b) { x += b.x; y += b.y; z += b.z; return *this; }
};
struct float4 {
    float x, y, z, w;
    float4() = default;
    float4(float3 v, float w) : x(v.x), y(v.y), z(v.z), w(w) {}
    float3 xyz() const { return {x, y, z}; }
    operator float3() const { return xyz(); }
};
struct float4x4 { float4 row[4]; };
struct half3 {
    _Float16 x, y, z;
    half3() = default;
    explicit half3(float3 v) : x(_Float16(v.x)), y(_Float16(v.y)), z(_Float16(v.z)) {}
};
struct half4 {
    half3 rgb;
    _Float16 fog;
    half4() = default;
    explicit half4(float4 v) : rgb(v.xyz()), fog(_Float16(v.w)) {}
};
static_assert(sizeof(float3) == 12 && sizeof(float4) == 16 && sizeof(half3) == 6 && sizeof(half4) == 8);

float3 operator+(float3 a, float3 b) { return a += b; }
float3 operator-(float3 a, float3 b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }
float3 operator*(float3 a, float b) { return {a.x*b, a.y*b, a.z*b}; }
float3 operator*(float a, float3 b) { return b * a; }
float dot(float3 a, float3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
float rsqrt(float x) { return 1.f / std::sqrt(x); }
float4 mul(float4 v, const float4x4 &m) {
    const auto *r = m.row;
    return {v.x*r[0].xyz() + v.y*r[1].xyz() + v.z*r[2].xyz() + v.w*r[3].xyz(),
            v.x*r[0].w + v.y*r[1].w + v.z*r[2].w + v.w*r[3].w};
}

template<typename T> void read_uniform(const char *name, T &out) {
    const auto &p = *gpu.vs->program;
    for (const auto &f : p.fields) {
        if (strcmp(f.name, name)) continue;
        assert(f.kind == 1 && sizeof(T) == 4 * f.components * f.length);
        assert(4 * f.slot + sizeof(T) <= p.bytes);
        memcpy(&out, static_cast<const uint8_t *>(gpu.buf[0]) + 4 * f.slot, sizeof(T));
        return;
    }
    fprintf(stderr, "Missing vertex uniform %s in %s\n", name, p.name);
    std::exit(1);
}

struct Vertex { float4 aPos, aNormal; float2 aUV; float3 aColor; };
struct Varyings { float4 vPos; float2 vUV; half4 vLitColor; half3 vNormalVS; float3 vViewPos; };
struct Shader { const char *name; void (*run)(const Vertex &, Varyings &); };
#include "mesh_vertex.inc"

Varyings run(const Vertex &input) {
    Varyings result{};
    for (const auto &shader : shaders) {
        if (strcmp(shader.name, gpu.vs->program->name)) continue;
        shader.run(input, result);
        return result;
    }
    std::abort();
}

void compare(const Varyings &full, const Varyings &selected, bool flat) {
    auto check = [](const char *field, const auto &a, const auto &b) {
        if (!memcmp(&a, &b, sizeof(a))) return;
        fprintf(stderr, "Vertex mismatch in %s.%s, draw %u\n", gpu.vs->program->name, field, draws);
        std::exit(1);
    };
    check("position/depth", full.vPos, selected.vPos);
    check("UV", full.vUV, selected.vUV);
    check("lit RGB", full.vLitColor.rgb, selected.vLitColor.rgb);
    check("fog", full.vLitColor.fog, selected.vLitColor.fog);
    if (!flat) {
        check("normal", full.vNormalVS, selected.vNormalVS);
        check("view position", full.vViewPos, selected.vViewPos);
    }
}
} // namespace cg
