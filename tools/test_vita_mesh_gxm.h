// Host-only GXM surface for test_vita_mesh_shaders.cpp. The selector, patch
// caches, attribute mapping, raster state and uniform cache come from the port.
#pragma once
#include <algorithm>
#include "gxm_alpha.h"
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <new>
#include <set>
#include <string>
#include <vector>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

using std::string;
using u_int = unsigned int;
using SceUID = int;
using SceGxmAttributeFormat = int;
using SceGxmDepthFunc = int;
using SceGxmTextureFilter = int;
using SceGxmPolygonMode = int;
using SceGxmDepthWriteMode = int;
using SceGxmCullMode = int;
enum {
    GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS,
    SCE_GXM_DEPTH_FUNC_NEVER, SCE_GXM_DEPTH_FUNC_LESS, SCE_GXM_DEPTH_FUNC_EQUAL,
    SCE_GXM_DEPTH_FUNC_LESS_EQUAL, SCE_GXM_DEPTH_FUNC_GREATER, SCE_GXM_DEPTH_FUNC_NOT_EQUAL,
    SCE_GXM_DEPTH_FUNC_GREATER_EQUAL, SCE_GXM_DEPTH_FUNC_ALWAYS,
    SCE_GXM_CULL_NONE, SCE_GXM_CULL_CW, SCE_GXM_CULL_CCW, SCE_GXM_TWO_SIDED_DISABLED,
    SCE_GXM_POLYGON_MODE_TRIANGLE_LINE, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL,
    SCE_GXM_DEPTH_WRITE_ENABLED, SCE_GXM_DEPTH_WRITE_DISABLED,
    SCE_GXM_TEXTURE_FILTER_POINT, SCE_GXM_TEXTURE_FILTER_LINEAR,
    SCE_GXM_ATTRIBUTE_FORMAT_F32, SCE_GXM_INDEX_SOURCE_INDEX_16BIT, SCE_GXM_INDEX_SOURCE_INDEX_32BIT,
    SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
    SCE_GXM_BLEND_FUNC_NONE, SCE_GXM_BLEND_FUNC_ADD, SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT, SCE_GXM_BLEND_FUNC_SUBTRACT,
    SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_BLEND_FACTOR_SRC_ALPHA,
    SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_DST_COLOR,
    MIKUPAN_FINDER_SKIP_SPOT2, MIKUPAN_FINDER_SKIP_SPRITE_CUTOUT,
    SCE_GXM_COLOR_MASK_A = 1, SCE_GXM_COLOR_MASK_R = 2, SCE_GXM_COLOR_MASK_G = 4,
    SCE_GXM_COLOR_MASK_B = 8, SCE_GXM_COLOR_MASK_ALL = 15,
    SCE_GXM_PARAMETER_CATEGORY_UNIFORM = 1, SCE_GXM_PARAMETER_TYPE_F32 = 0
};
struct SceGxmProgramParameter { const char *name; unsigned kind, components, length, slot; };
struct SceGxmProgram { const char *name; unsigned bytes; std::vector<SceGxmProgramParameter> fields; };
using SceGxmShaderPatcherId = const SceGxmProgram *;
struct SceGxmVertexAttribute { int streamIndex, offset, format, componentCount, regIndex; };
struct SceGxmVertexStream { int stride, source; };
struct SceGxmBlendInfo { int colorMask, colorFunc, alphaFunc, colorSrc, colorDst, alphaSrc, alphaDst; };
struct SceGxmVertexProgram { const SceGxmProgram *program; unsigned streams; };
struct SceGxmFragmentProgram { const SceGxmProgram *program, *link; SceGxmBlendInfo blend; };
struct SceGxmTexture { uint32_t id, min, mag, revision; };
#include "gxm_types.inc"

static struct {
    string unloaded, missing_in, missing, patch, second_patch, failed_link;
    int allocation, bind, reserve;
    bool no_reservation, fail_write, fail_stream, fail_sampler;
} fault;
static struct {
    const SceGxmVertexProgram *vs;
    const SceGxmFragmentProgram *fs;
    const void *buf[2], *stream[4];
    SceGxmTexture texture[3];
    int cull, poly, depth, write, bias;
    unsigned reserved[2], bound[2], sdk_writes;
} gpu;
static std::deque<SceGxmVertexProgram> vp_store;
static std::deque<SceGxmFragmentProgram> fp_store;
static bool force_sdk;
static int g_ctx = 1, g_patcher = 1, g_current_shader, g_shader_override, g_sampler_nearest_override;
static uint32_t g_frame_index;
static bool g_gxm_inited = true, g_target_has_depth, g_target_is_r8;
static constexpr int kDispW = 960, kDispH = 544;
static int g_target_w = 960, g_target_h = 544;
static int g_scene_w = 960, g_scene_h = 544;
static MikuPan_GPUTarget g_target;
static unsigned shader_list[MAX_SHADER_PROGRAMS], g_bound_vao, g_bound_tex[3], g_white_tex_id = 3;
static float g_movie_yuv[4] = {1.f, 0.f, 1.f, -0.5f};
static float g_movie_yuv_coef[4] = {1.402f, 0.344136f, 0.714136f, 1.772f};
static void MikuPan_SetGpuSkinMaxBones(int) {}
static int MikuPan_GpuSkinMaxBones() { return 0; }
static void MikuPan_SetGpuWeightedSkinningEnabled(int) {}
static void MikuPan_SetGpuSkinningEnabled(int) {}
static constexpr unsigned kMaxVaos = 3, kMaxBuffers = 8, kMaxTextures = 5;
static VaoEntry g_vaos[kMaxVaos];
constexpr unsigned MIKUPAN_SKIP_SPOT2DU_T1=1u<<20, MIKUPAN_SKIP_FAST_T2=1u<<21;
constexpr unsigned original_patches = MIKUPAN_SKIP_SPOT2DU_T1 | MIKUPAN_SKIP_FAST_T2;
static unsigned MikuPan_VitaFinderSkipMask = original_patches;
constexpr unsigned MIKUPAN_SKIP_SPOT_GROUPS=4096, MIKUPAN_SKIP_BOUND_UNIFORMS=1u<<17;
static bool PipelineMarkers() { return false; }
static Alpha::Decision *PendingMesh() { return nullptr; }
static struct { bool used; size_t size; Alpha::Bounds uv; unsigned uv_stride; bool is_streaming, is_cdram; } g_buffers[kMaxBuffers];
static RenderState g_state;
static unsigned g_scene_color_id=1, g_target_color_id=7;
static int g_viewport[4]={0,0,960,544}, g_scissor_enabled;
static void *g_buffer_data[kMaxBuffers], *g_zero_stream;
static struct TextureEntry {
    bool used, has_cutout, has_semi_alpha;
    int last_nearest;
    SceGxmTexture gxm_tex;
    unsigned width, height, stride_px, write_serial;
    uint32_t last_used_frame;
    bool is_tiled, is_depth, is_r8, is_render_target, static_rgba;
    unsigned char *data;
    Alpha::Grid alpha;
    bool repeat;
} g_textures[kMaxTextures];
static struct {
    unsigned uniform_uploads, uni_fallback, opaque_fast_draws, opaque_draws, cutout_draws,
             sprite_draws, other_draws, mirror_draws, finder_dither_boosts, solid_draws,
             mesh_spots[4], blended_meshes, specialized_pairs, specular_pairs, sprite_cutouts, negative_draws;
} g_perf;

static bool BeginActiveScene() { return true; }
static bool MikuPan_VitaFinderDiagSkip(int) { return false; }
static bool MikuPan_IsMirrorReflectionPass() { return g_target == MIKUPAN_GPU_TARGET_MIRROR; }
static void MikuPan_DiagLog(const char *, ...) {}
static const SceGxmProgram *lookup(const string &name) {
    for (auto &p : programs) if (name == p.name) return &p;
    return nullptr;
}
static bool LoadGxpFile(const char *name, LoadedProgram *out) {
    *out = {};
    if (fault.unloaded == name) return false;
    out->program = out->patcher_id = lookup(name);
    return out->program != nullptr;
}
static const SceGxmProgramParameter *sceGxmProgramFindParameterByName(const SceGxmProgram *p, const char *name) {
    if (fault.missing_in == p->name && fault.missing == name) return nullptr;
    for (const auto &f : p->fields) if (!strcmp(f.name, name)) return &f;
    return nullptr;
}
using Param = const SceGxmProgramParameter *;
static unsigned sceGxmProgramParameterGetResourceIndex(Param p) { return p->slot; }
static unsigned sceGxmProgramParameterGetArraySize(Param p) { return p->length; }
static unsigned sceGxmProgramParameterGetComponentCount(Param p) { return p->components; }
static unsigned sceGxmProgramParameterGetCategory(Param p) { return p->kind & 15; }
static unsigned sceGxmProgramParameterGetType(Param p) { return force_sdk ? 1 : p->kind >> 4; }
static unsigned sceGxmProgramGetDefaultUniformBufferSize(const SceGxmProgram *p) { return p->bytes; }
static int sceGxmSetUniformDataF(void *dst, Param p, unsigned start, unsigned count, const float *data) {
    assert(dst && start == 0 && count <= p->components * p->length);
    ++gpu.sdk_writes;
    if (fault.fail_write) return -1;
    auto *at = static_cast<uint8_t *>(dst) + p->slot * 4;
    if (p->kind == 1) memcpy(at, data, count * 4);
    else for (unsigned i = 0; i < count; ++i) {
        const _Float16 h = data[i];
        memcpy(at + i * 2, &h, 2);
    }
    return 0;
}
static int sceGxmShaderPatcherCreateVertexProgram(int, SceGxmShaderPatcherId p,
        const SceGxmVertexAttribute *attr, unsigned n, const SceGxmVertexStream *streams,
        unsigned ns, SceGxmVertexProgram **out) {
    if (fault.patch == p->name) return -1;
    if (string(p->name).find("mesh_") == 0 && string(p->name).find("_skin") == string::npos) {
        const bool preset = string(p->name).find("mesh_0x12_") == 0;
        const bool soa = ns == 4;
        assert(n == (preset ? 4u : 3u) && ns == (soa ? 4u : preset ? 3u : 2u));
        const unsigned width = preset ? 3 : 4;
        assert(streams[0].stride == int((soa ? 4 : 8) * width));
        for (unsigned i = 0; i < n; ++i) {
            assert(attr[i].regIndex == int(i * 4));
            assert(attr[i].componentCount == int(i == 2 ? 2 : width));
            assert(attr[i].streamIndex == int(soa || i == 0 ? i : i - 1));
            assert(attr[i].offset == int(!soa && i == 1 ? 4 * width : 0));
        }
    }
    for (unsigned i = 0; i < n; ++i) {
        assert(unsigned(attr[i].streamIndex) < ns);
        assert(attr[i].offset + 4 * attr[i].componentCount <= streams[attr[i].streamIndex].stride);
    }
    vp_store.push_back({p, ns});
    *out = &vp_store.back();
    return 0;
}
static int sceGxmShaderPatcherCreateFragmentProgram(int, SceGxmShaderPatcherId p,
        int, int, const SceGxmBlendInfo *blend, const SceGxmProgram *link, SceGxmFragmentProgram **out) {
    if (fault.patch == p->name || fault.second_patch == p->name) return -1;
    if (link && fault.failed_link == link->name) return -1;
    fp_store.push_back({p, link, *blend});
    *out = &fp_store.back();
    return 0;
}
static void sceGxmSetVertexProgram(int, const SceGxmVertexProgram *p) { gpu.vs = p; gpu.buf[0] = nullptr; }
static void sceGxmSetFragmentProgram(int, const SceGxmFragmentProgram *p) { gpu.fs = p; gpu.buf[1] = nullptr; }
static int bind(int s, const void *p) {
    assert(p && !(reinterpret_cast<uintptr_t>(p) & 15));
    if (fault.bind == s + 1) return -1;
    ++gpu.bound[s];
    gpu.buf[s] = p;
    return 0;
}
alignas(16) static uint8_t reserved[2][2][8192];
static int reserve(int s, void **out) {
    if (fault.reserve == s + 1) return -1;
    if (fault.no_reservation) { *out = nullptr; return 0; }
    *out = reserved[s][gpu.reserved[s]++ % 2];
    memset(*out, 0xA5, sizeof(reserved[s][0]));
    gpu.buf[s] = *out;
    return 0;
}
static int sceGxmSetVertexDefaultUniformBuffer(int, const void *p) { return bind(0, p); }
static int sceGxmSetFragmentDefaultUniformBuffer(int, const void *p) { return bind(1, p); }
static int sceGxmReserveVertexDefaultUniformBuffer(int, void **p) { return reserve(0, p); }
static int sceGxmReserveFragmentDefaultUniformBuffer(int, void **p) { return reserve(1, p); }
static int sceGxmSetVertexStream(int, unsigned i, void *p) {
    if (fault.fail_stream) return -1;
    gpu.stream[i] = p;
    return 0;
}
static int sceGxmSetFragmentTexture(int, unsigned i, const SceGxmTexture *t) {
    if (fault.fail_sampler) return -1;
    assert(i < 3);
    gpu.texture[i] = *t;
    return 0;
}
// In a strided GXM descriptor the minification bits hold part of the stride.
static constexpr int SCE_GXM_TEXTURE_LINEAR_STRIDED = 1;
static const SceGxmTexture *mock_strided;
static unsigned strided_min_attempts;
[[maybe_unused]] static int sceGxmTextureGetType(const SceGxmTexture *t) {
    return t == mock_strided ? SCE_GXM_TEXTURE_LINEAR_STRIDED : 0;
}
static int sceGxmTextureSetMinFilter(SceGxmTexture *t, int v) {
    if (t == mock_strided) { ++strided_min_attempts; return -1; }
    t->min = v;
    return 0;
}
static int sceGxmTextureSetMagFilter(SceGxmTexture *t, int v) { t->mag = v; return 0; }
static void sceGxmSetCullMode(int, int v) { gpu.cull = v; }
static void sceGxmSetTwoSidedEnable(int, int v) { assert(v == SCE_GXM_TWO_SIDED_DISABLED); }
static void sceGxmSetFrontPolygonMode(int, int v) { gpu.poly = v; }
static void sceGxmSetFrontDepthFunc(int, int v) { gpu.depth = v; }
static void sceGxmSetFrontDepthWriteEnable(int, int v) { gpu.write = v; }
static void sceGxmSetFrontDepthBias(int, int a, int b) { assert(a == b); gpu.bias = a; }

static bool fail_allocation() { return fault.allocation > 0 && --fault.allocation == 0; }
#define malloc(n) (fail_allocation() ? nullptr : std::malloc(n))
#define calloc(n, size) (fail_allocation() ? nullptr : std::calloc(n, size))
#include "gxm_renderer.inc"
#undef calloc
#undef malloc
