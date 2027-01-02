#!/usr/bin/env python3
"""Exercise the EU GXM monochrome path with real shader layouts and mock GPU heaps.

MIKUPAN_SANITIZE=address,undefined python3 tools/test_vita_r11a_gxm_mono.py -v
"""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

import test_vita_mesh_shaders as mesh
from test_vita_photo_fade import function
from test_vita_r8b_gxm import perf_driver


HEAPS = r"""
#include <limits>
#include "gxm_swizzle.h"
#define MIKUPAN_USE_GXM_BACKEND 1
struct Heap {
    size_t capacity = 32u << 20, used = 0;
    bool fail = false;
    std::set<void *> live;
    void *Alloc(size_t n, size_t) {
        if (fail) return nullptr;
        auto *p = std::malloc(n);
        assert(p && live.insert(p).second);
        return p;
    }
    void Free(void *p) {
        assert(live.erase(p) == 1);
        std::free(p);
    }
    template<class List, class Get> void FreeBatch(const List &l, Get get) {
        for (auto &e : l) if (auto *p = get(e)) Free(p);
    }
};
static Heap g_lpddr_heap, g_cdram_heap;
static void MikuPan_GxmLogHeaps(const char *) {}
using SceGxmColorSurface = int;
using SceGxmDepthStencilSurface = int;
using SceGxmRenderTarget = int;
using SceGxmTextureFormat = int;
using SceGxmColorFormat = int;
using SceGxmTextureAddrMode = int;
enum { SCE_GXM_TEXTURE_LINEAR_STRIDED = 1, SCE_GXM_TEXTURE_SWIZZLED, SCE_GXM_TEXTURE_LINEAR,
       SCE_GXM_TEXTURE_FORMAT_U8U8_GRRR, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
       SCE_GXM_TEXTURE_FORMAT_U8_R, SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_CLAMP,
       SCE_GXM_COLOR_FORMAT_U8_R, SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR,
       SCE_GXM_COLOR_SURFACE_TILED, SCE_GXM_COLOR_SURFACE_LINEAR,
       SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT };
static bool fail_init;
static unsigned serial = 10;
static int init(SceGxmTexture *t, int type, int fmt, unsigned stride) {
    if (fail_init) return -1;
    *t = {++serial, stride, 0, unsigned(type | (fmt << 8))};
    return 0;
}
static int sceGxmTextureInitSwizzled(SceGxmTexture *t, void *, int f, int, int, int) {
    return init(t, SCE_GXM_TEXTURE_SWIZZLED, f, 0);
}
static int sceGxmTextureInitLinear(SceGxmTexture *t, void *, int f, int, int, int) {
    return init(t, SCE_GXM_TEXTURE_LINEAR, f, 0);
}
static int sceGxmTextureInitLinearStrided(SceGxmTexture *t, void *, int f, int, int, unsigned s) {
    return init(t, SCE_GXM_TEXTURE_LINEAR_STRIDED, f, s);
}
static int sceGxmTextureSetUAddrMode(SceGxmTexture *t, int a) { t->revision |= a << 16; return 0; }
static int sceGxmTextureSetVAddrMode(SceGxmTexture *t, int a) { t->revision |= a << 24; return 0; }
static int sceGxmTextureGetUAddrMode(const SceGxmTexture *t) { return t->revision >> 16 & 255; }
static int sceGxmTextureGetVAddrMode(const SceGxmTexture *t) { return t->revision >> 24; }
static int sceGxmTextureGetMagFilter(const SceGxmTexture *t) { return t->mag; }
static int sceGxmTextureGetMinFilter(const SceGxmTexture *t) { return t->min; }
static int sceGxmTextureSetData(SceGxmTexture *, void *) { return 0; }
static int sceGxmTextureInitTiled(...) { return 0; }
static void sceGxmColorSurfaceInit(...) {}
static void sceGxmDestroyRenderTarget(...) {}
template<bool> static void GxmSwizzleIndexed(...) { abort(); }
"""

UPLOAD = r"""
static unsigned g_live_textures, g_texture_write_serial;
static bool g_trace_mark_scenes;
static struct { unsigned texture_creates, texture_uploads, buffer_uploads, buffer_upload_bytes; } g_stats;
static unsigned traced_indices;
static void MikuPan_TraceUpload(int kind, size_t bytes) {
    if (!kind && bytes == 9216) ++traced_indices;
}
static void MikuPan_GPUFlushRenderPass() {}
static void TimedGxmFinish(const char *, bool) {}
static void ReclaimGpuMemory() { abort(); }
static void FlushAllDeferredFreesNow() { abort(); }
static void MikuPan_MeshCache_TrimIdle() { abort(); }
static int EvictCachedTextures(...) { abort(); }
static constexpr size_t kRingSliceBytes = 256 * 1024;
static uint8_t stream[kRingSliceBytes * kRingSlots], *g_ring_base = stream;
static size_t g_ring_offset;
static void DropRetiredBlocks(BufferEntry &, bool) {}
static void *TakeRetiredBlock(BufferEntry &, unsigned, size_t *, bool *) { return nullptr; }
static void RetireCurrentBlock(unsigned id, BufferEntry &b) {
    if (g_buffer_data[id]) DeferFreeGpuMem(g_buffer_data[id], b.is_cdram);
}
static void *AllocTextureMem(size_t n, bool c, size_t a, bool *out, bool) {
    return AllocGpuMem(n, c, a, out);
}
static unsigned AllocTextureSlotOrEvict() {
    auto &t = g_textures[1];
    assert(!t.used);
    t = {};
    t.used = true;
    ++g_live_textures;
    return 1;
}
"""

TESTS = r"""
static void start() {
    reset();
    g_pair_detail = {};
    memset(g_program_draws, 0, sizeof(g_program_draws));
    MikuPan_GPUSetSamplerNearestOverride(0);
    assert(!MikuPan_InitShaders());
    mesh(2, true);
    g_textures[1] = {};
    g_buffer_data[4] = nullptr;
    g_live_buffers = 1;
    MikuPan_GPUSetInt("uBlackWhiteMode", 1);
    MikuPan_GPUSetBlackWhiteTexel(1);
    lights(lighting(2, 2));
}
static void drain() {
    for (unsigned i = 0; i < kRingSlots; ++i) FlushDeferredFrees(i);
    assert(!g_mono_pixels.used && !g_mono_vertices.used);
}
static void finish() {
    MikuPan_GPUReleaseTexture(1);
    MikuPan_GPUReleaseBuffer(4);
    drain();
    assert(g_lpddr_heap.live.empty() && g_cdram_heap.live.empty());
    reset();
}
static void drawFs(GxmFsId want) {
    VaoEntry *vao;
    GxmVsId v;
    GxmFsId f;
    assert(PrepareDrawCommon(&v, &f, &vao));
    assert(want == f && gpu.fs->program == g_fs_progs[f].program);
}
static float uniform(int stage, const string &name, unsigned index) {
    auto *p = stage ? gpu.fs->program : gpu.vs->program;
    for (const auto &f : p->fields) if (name == f.name) {
        assert(index < f.components * f.length);
        const auto *raw = static_cast<const uint8_t *>(gpu.buf[stage]) + 4 * f.slot;
        if (f.kind == 17) {
            _Float16 h;
            memcpy(&h, raw + 2 * index, 2);
            return h;
        }
        float x;
        memcpy(&x, raw + 4 * index, 4);
        return x;
    }
    fprintf(stderr, "%s missing %s\n", p->name, name.c_str());
    abort();
}
static void checkRgb(int stage, const string &name, const float *source, int rows, bool gray) {
    for (int j = 0; j < rows; ++j) {
        auto *v = source + 4*j;
        float g = (v[0]+v[1]+v[2]) * .3333f;
        for (int c = 0; c < 4; ++c) {
            float expected = gray && c < 3 ? g : v[c];
            if (stage) expected = (_Float16)expected;
            assert(uniform(stage, name, 4*j+c) == expected);
        }
    }
}
static const float rgb[] = {.12f, .34f, .06f, .9f, .1f, .22f, 0, .3f, 0};
static void upload(int w = 16, int h = 8, int alpha = 255) {
    std::vector<uint8_t> pixels(w*h*4);
    for (int i = 0; i < w*h; ++i) {
        pixels[i*4] = i;
        pixels[i*4+1] = 67+i;
        pixels[i*4+2] = 11*i;
        pixels[i*4+3] = i & 1 ? 255 : alpha;
    }
    assert(CreateTextureInternal(w, h, pixels.data(), w*4, 1, false, false) == 1);
    g_bound_tex[0] = 1;
    assert(MikuPan_GPUUploadMeshBuffer(4, sizeof(rgb), rgb, 1));
}
static void verifyDraw(bool gray, int n) {
    auto &t = g_textures[1];
    auto &l = g_lights;
    assert(gpu.texture[0].id == (gray ? t.mono->tex.id : t.gxm_tex.id));
    assert(gpu.stream[3] == (gray ? g_buffers[4].mono_rgb : g_buffer_data[4]));
    assert(!memcmp(g_buffer_data[4], rgb, sizeof(rgb)));
    checkRgb(0, "uAmbient", l.uAmbient, 1, gray);
    checkRgb(0, "uParDiffuse", l.uParDiffuse[0], 2, gray);
    checkRgb(0, "uParSpecular", l.uParSpecular[0], 2, gray);
    checkRgb(0, "uPointDiffuse", l.uPointDiffuse[0], 2, gray);
    checkRgb(0, "uPointSpecular", l.uPointSpecular[0], 2, gray);
    checkRgb(1, "uSpotDiff", l.uSpotDiffuse[0], n, gray);
    checkRgb(1, "uSpotSpec", l.uSpotSpecular[0], n, gray);
}
static void transitions() {
    start();
    upload();
    for (int i = 0; i < 43; ++i) drawFs(FS_MESH_OPAQUE_SPOT2DU);
    assert(mesh_hits == 42);
    auto &v = g_vs_uni[last_vs];
    auto &f = g_fs_uni[FS_MESH_OPAQUE_SPOT2DU];
    assert(v.gpu_copy && f.gpu_copy);
    const auto hit = [&] {
        return MeshUniformsBound(last_vs, FS_MESH_OPAQUE_SPOT2DU, gpu.vs, gpu.fs,
                                 g_cached_spots, last_mono);
    };
    assert(hit());
#define MISS(field, change) do { auto old = field; field = change; assert(!hit()); field = old; assert(hit()); } while(0)
    MISS(g_dc.vp, nullptr);
    MISS(g_dc.fp, nullptr);
    MISS(g_dc.vs_uniforms, nullptr);
    MISS(g_dc.fs_uniforms, nullptr);
    MISS(g_target_color_id, 99);
    MISS(g_frame_index, g_frame_index+1);
    MISS(g_pass_failed, true);
    MISS(g_lights_exposed, true);
    MISS(g_matrices_gen, g_matrices_gen+1);
    MISS(g_lights_gen, g_lights_gen+1);
    MISS(g_fog_gen, g_fog_gen+1);
    MISS(g_surface_gen, g_surface_gen+1);
    MISS(g_cached_spots_gen, g_cached_spots_gen+1);
    MISS(g_spots_gen, g_spots_gen+1);
    MISS(g_cached_spots_valid, false);
    MISS(last_mono.diffuse_slot, 1);
    MISS(last_mono.lights, !last_mono.lights);
    MISS(last_mono.sampler, nullptr);
    MISS(v.matrices_shadow_recv, true);
    MISS(f.spots, nullptr);
    MISS(v.fog_gen, v.fog_gen+1);
    MISS(v.mono_lights, !v.mono_lights);
    MISS(f.spots_gen, f.spots_gen+1);
    MISS(f.fog_gen, f.fog_gen+1);
    MISS(f.mono_lights, !f.mono_lights);
    for(auto *img : {&v,&f}) {
        MISS(img->dirty, true);
        MISS(img->write_failed, true);
        MISS(img->gpu_frame, img->gpu_frame+1);
        MISS(img->gpu_copy, nullptr);
        MISS(img->inited, false);
        MISS(img->gens_valid, false);
        MISS(img->size, 0);
    }
    for(int k=0;k<4;++k) {
        MISS(g_uniforms.uFlags0[k], 19);
        MISS(g_uniforms.uFlags1[k], 19);
        MISS(g_uniforms.uFlags2[k], 19);
        MISS(g_uniforms.uFlags3[k], 19);
        MISS(g_uniforms.uPadFlags[k], 19);
    }
    MISS(MikuPan_VitaFinderSkipMask, original_patches | (1u<<17));
#undef MISS
    InvalidateDrawCache();
    assert(!hit());
    assert(g_program_draws[FS_MESH_OPAQUE_SPOT2DU] == 43 && !g_program_draws[FS_MESH_OPAQUE_SPOT2]);
    auto &p = g_pair_detail;
    assert(!(p.unavailable | p.params | p.texel | p.light | p.vertex));
    auto &t = g_textures[1];
    auto *m = t.mono;
    assert(m && m->tex.id == gpu.texture[0].id && g_buffers[4].mono_rgb);
    assert(g_mono_pixels.used == 256 && g_mono_vertices.used == 48);
    for (int n : {2,3}) {
        auto l = lighting(2,n,true,true);
        l.uPointCount[0] = 2;
        l.uMaterialAlpha[0] = .75f;
        lights(l);
        const auto spots = *ActiveSpots();
        for (int i = 0; i < 8; ++i) {
            bool bw = i % 2, nearest = (i / 2) % 2;
            MikuPan_GPUSetSamplerNearestOverride(nearest);
            MikuPan_GPUSetBlackWhiteTexel(bw);
            MikuPan_GPUSetInt("uBlackWhiteMode", bw);
            const auto shader = n == 2 ? FS_MESH_OPAQUE_SPOT2SU : FS_MESH_OPAQUE_SPOT3SU;
            drawFs(shader);
            drawFs(shader);
            verifyDraw(bw, n);
            assert(t.mono == m && g_dc.tex_mono[0] == bw);
            auto &tex = gpu.texture[0];
            assert(tex.mag == (nearest ? SCE_GXM_TEXTURE_FILTER_POINT : SCE_GXM_TEXTURE_FILTER_LINEAR));
            assert(tex.min == tex.mag && sceGxmTextureGetUAddrMode(&tex) == SCE_GXM_TEXTURE_ADDR_REPEAT);
            assert(sceGxmTextureGetVAddrMode(&tex) == SCE_GXM_TEXTURE_ADDR_REPEAT);
            assert(!memcmp(&g_lights, &l, sizeof(l)));
            assert(!memcmp(ActiveSpots()->diff, spots.diff, sizeof(spots.diff)));
            assert(!memcmp(ActiveSpots()->spec, spots.spec, sizeof(spots.spec)));
            assert(uniform(1,"uBwAlpha",0) == 0 && uniform(1,"uBwAlpha",1) == 0);
            assert(uniform(1,"uBwAlpha",2) == .75f);
        }
    }
    lights(lighting(2,3));
    drawFs(FS_MESH_OPAQUE_SPOT3DU);
    auto l = lighting(2,2,true,true);
    l.uPointCount[0] = 2;
    lights(l);
    // The final postprocess pass can clear the light flag independently.
    MikuPan_GPUSetInt("uBlackWhiteMode", 0);
    drawFs(FS_MESH_OPAQUE_SPOT2SU);
    assert(gpu.texture[0].id == m->tex.id && gpu.stream[3] == g_buffer_data[4]);
    checkRgb(0, "uAmbient", l.uAmbient, 1, false);
    checkRgb(1, "uSpotDiff", l.uSpotDiffuse[0], 2, false);
    MikuPan_GPUSetBlackWhiteTexel(0);
    MikuPan_GPUSetInt("uBlackWhiteMode", 1);
    drawFs(FS_MESH_OPAQUE_SPOT2SU);
    assert(gpu.texture[0].id == t.gxm_tex.id && gpu.stream[3] == g_buffers[4].mono_rgb);
    checkRgb(0, "uAmbient", l.uAmbient, 1, true);
    checkRgb(1, "uSpotDiff", l.uSpotDiffuse[0], 2, true);
    // Fractional values use widened flag storage in this harness only.
    for (int lane : {0,1}) {
        g_uniforms.uFlags2[0] = lane ? 1.f : .5f;
        g_uniforms.uFlags3[0] = lane ? .5f : 1.f;
        ++g_surface_gen;
        drawFs(FS_MESH_OPAQUE_SPOT2);
        verifyDraw(false, 2);
        assert(uniform(1,"uBwAlpha",lane) == .5f);
    }
    MikuPan_GPUSetBlackWhiteTexel(1);
    for (int n : {0,1}) {
        lights(lighting(2,n));
        auto shader = n ? FS_MESH_OPAQUE_SPOT1 : FS_MESH_OPAQUE_FAST;
        drawFs(shader);
        assert(gpu.texture[0].id == m->tex.id);
        assert(!uniform(1,"uBwAlpha",0) && !uniform(1,"uBwAlpha",1));
        if (!n) {
            MikuPan_VitaFinderSkipMask = 0;
            auto &texture=g_textures[1];
            assert(MeshPatch(shader,last_mono)==FS_MESH_OPAQUE_FAST_TEX0);
            MonoDraw plain{};
            for (float y : {0.f, -0.f, .5f, 1.f, std::numeric_limits<float>::quiet_NaN()}) {
                g_uniforms.uFlags3[0]=y;
                auto expect = y==0 && !std::signbit(y) ? FS_MESH_OPAQUE_FAST_TEX0 : FS_MESH_OPAQUE_FAST_T2;
                assert(MeshPatch(shader,plain)==expect);
            }
            g_uniforms.uFlags3[0]=0.f;
            for (bool *flag : {&texture.is_r8, &texture.is_depth, &texture.is_tiled, &texture.is_render_target,
                               &texture.static_rgba, &texture.used}) {
                *flag=!*flag;
                assert(MeshPatch(shader,plain)==FS_MESH_OPAQUE_FAST_T2);
                *flag=!*flag;
            }
            g_uniforms.uFlags3[0]=1.f;
            MikuPan_VitaFinderSkipMask = original_patches;
        }
        // Change only eligibility, keeping surface and light generations.
        g_bound_tex[0] = 2;
        drawFs(shader);
        assert(gpu.texture[0].id == 2 && gpu.stream[3] == g_buffer_data[4]);
        assert(uniform(1,"uBwAlpha",0) == 1 && uniform(1,"uBwAlpha",1) == 1);
        checkRgb(0, "uAmbient", g_lights.uAmbient, 1, false);
        g_bound_tex[0] = 1;
    }
    finish();
}
"""

TESTS += r"""
static void fastSpots() {
    for (bool cut : {false, true}) {
        start();
        upload(16, 8, cut ? 0 : 255);
        const auto shader = cut ? FS_MESH_CUTOUT_FAST : FS_MESH_OPAQUE_FAST;
        auto &f = g_fs_uni[shader];
        auto l = lighting(2, 0);
        // A disabled spot keeps the FAST shader and all non-spot state fixed.
        l.uSpotPower[0][0] = 0;
        lights(l);
        mesh_hits = 0;
        drawFs(shader);
        assert(!mesh_hits && f.spots == &g_no_spots && !f.spots_gen);
        drawFs(shader);
        assert(mesh_hits == 1);
        const auto hit = [&](const PackedSpots &spots) {
            return MeshUniformsBound(last_vs, shader, gpu.vs, gpu.fs, spots, last_mono);
        };
        f.spots = &g_cached_spots;
        assert(!hit(g_no_spots));
        f.spots = &g_no_spots;
        f.spots_gen = 1;
        assert(!hit(g_no_spots));
        f.spots_gen = 0;
        assert(hit(g_no_spots));
        l.uSpotCount[0] = 1;
        lights(l);
        assert(!hit(g_no_spots));
        assert(ActiveSpots() == &g_cached_spots && !hit(g_cached_spots));
        drawFs(shader);
        assert(mesh_hits == 1 && hit(g_cached_spots));
        l.uSpotPos[0][0] += 1;
        lights(l);
        assert(!hit(*ActiveSpots()));
        drawFs(shader);
        assert(mesh_hits == 1 && hit(g_cached_spots));
        l.uSpotCount[0] = 0;
        lights(l);
        assert(ActiveSpots() == &g_no_spots && !hit(g_no_spots));
        drawFs(shader);
        assert(mesh_hits == 1 && hit(g_no_spots));
        drawFs(shader);
        assert(mesh_hits == 2);
        finish();
    }
}
static void lifetime() {
    start();
    upload(16, 8, 0);
    auto &t = g_textures[1];
    drawFs(FS_MESH_CUTOUT_SPOT2DU);
    auto *old = t.mono->data;
    auto *old_rgb = g_buffers[4].mono_rgb;
    float gray[] = {.12f, .12f, .12f};
    assert(MikuPan_GPUUploadMeshBuffer(4, sizeof(gray), gray, 1));
    assert(!g_buffers[4].mono_rgb && g_buffer_gray_color[4]);
    drawFs(FS_MESH_CUTOUT_SPOT2DU);
    assert(gpu.stream[3] == g_buffer_data[4] && g_lpddr_heap.live.count(old_rgb));
    // The backend exposes only whole-image uploads. A padded pitch also
    // exercises the row copy used for a source rectangle in a larger image.
    uint8_t bytes[8][20*4] = {};
    MikuPan_GPUUploadTextureRGBA8(1,16,8,bytes,sizeof(bytes[0]));
    assert(!t.mono && !t.static_rgba && !(g_dc.tex_valid & 1));
    assert(g_cdram_heap.live.count(old) && g_mono_pixels.used == 256);
    drawFs(FS_MESH_CUTOUT_SPOT2);
    assert(gpu.texture[0].id == t.gxm_tex.id && !g_dc.tex_mono[0]);
    assert(g_pair_detail.texel == 1);
    drain();
    assert(!g_cdram_heap.live.count(old) && !g_lpddr_heap.live.count(old_rgb));
    MikuPan_GPUReleaseTexture(1);
    upload(16,8,127);
    drawFs(FS_MESH_OPAQUE_SPOT2DU);
    old = t.mono->data;
    MikuPan_GPUReleaseTexture(1);
    assert(!t.mono && !(g_dc.tex_valid & 1) && g_cdram_heap.live.count(old));
    MikuPan_GPUReleaseBuffer(4);
    assert(!g_buffers[4].mono_rgb && !g_mono_vertices.pending[(g_frame_index+1)%kRingSlots]);
    drain();
    g_buffers[4].used = true;
    upload();
    drawFs(FS_MESH_OPAQUE_SPOT2DU);
    shutdownCopies();
    assert(!t.mono && !g_buffers[4].mono_rgb && !g_mono_pixels.used && !g_mono_vertices.used);
    finish();
}
static void fallback() {
    start();
    upload();
    auto &t = g_textures[1];
    for (auto target : {MIKUPAN_GPU_TARGET_MIRROR, MIKUPAN_GPU_TARGET_SHADOW,
                        MIKUPAN_GPU_TARGET_SCREEN_COPY}) {
        g_target = target;
        drawFs(FS_MESH_OPAQUE_SPOT2);
        assert(!t.mono && gpu.texture[0].id == t.gxm_tex.id);
    }
    g_target = MIKUPAN_GPU_TARGET_SCENE;
    for (auto *bad : {&t.is_r8, &t.is_depth, &t.is_tiled, &t.is_render_target}) {
        *bad = true;
        drawFs(FS_MESH_OPAQUE_SPOT2);
        *bad = false;
    }
    fail_init = true;
    drawFs(FS_MESH_OPAQUE_SPOT2);
    fail_init = false;
    g_cdram_heap.fail = g_lpddr_heap.fail = true;
    drawFs(FS_MESH_OPAQUE_SPOT2);
    g_cdram_heap.fail = g_lpddr_heap.fail = false;
    assert(!t.mono && !g_mono_pixels.used);
    g_mono_pixels.used = kMonoPixelLimit;
    drawFs(FS_MESH_OPAQUE_SPOT2);
    g_mono_pixels.used = 0;
    g_mono_vertices.used = kMonoVertexLimit;
    drawFs(FS_MESH_OPAQUE_SPOT2);
    assert(t.mono && !g_buffers[4].mono_rgb && g_pair_detail.vertex == 1);
    assert(gpu.texture[0].id == t.gxm_tex.id && gpu.stream[3] == g_buffer_data[4]);
    checkRgb(0,"uAmbient",g_lights.uAmbient,1,false);
    g_mono_vertices.used = 0;
    // Force the actual patcher fallback after both resources succeeded.
    fault.patch = "mesh_opaque_spot2du_f";
    drawFs(FS_MESH_OPAQUE_SPOT2);
    assert(!g_color_spots_ready && t.mono && g_buffers[4].mono_rgb);
    assert(gpu.texture[0].id == t.gxm_tex.id && gpu.stream[3] == g_buffer_data[4]);
    checkRgb(0,"uAmbient",g_lights.uAmbient,1,false);
    finish();
}
static void layouts() {
    start();
    upload();
    auto &v = g_vaos[1];
    for (int slot : {1,2,3}) {
        v.pipeline_type = slot == 1 ? MIKUPAN_PACKED_PRESET_VAO :
                          slot == 2 ? POSITION3_NORMAL3_UV2 : POSITION3_NORMAL3_UV2_SOA;
        v.num_buffers = slot+1;
        for (int i = 0; i < slot; ++i) v.buffers[i] = i+1;
        v.buffers[slot] = 4;
        assert(MikuPan_GPUUploadMeshBuffer(4, sizeof(rgb), rgb, 1));
        drawFs(FS_MESH_OPAQUE_SPOT2DU);
        assert(gpu.stream[slot] == g_buffers[4].mono_rgb);
        MikuPan_GPUUploadBuffer(4, sizeof(rgb), rgb);
        drawFs(FS_MESH_OPAQUE_SPOT2);
        assert(gpu.stream[slot] == g_buffer_data[4] && !g_buffers[4].mono_rgb);
    }
    for (int shape : {0,1}) {
        mesh(shape);
        drawFs(FS_MESH_OPAQUE_SPOT2DU);
        assert(gpu.texture[0].id == g_textures[1].mono->tex.id);
    }
    finish();
}
static void pixels() {
    start();
    for (int alpha : {0, 1, 127, 245, 255})
    for (auto dims : {std::pair{32,16}, std::pair{16,32}, std::pair{8,4}, std::pair{13,21}}) {
        const int w = dims.first, h = dims.second;
        upload(w,h,alpha);
        drawFs(alpha <= 1 ? FS_MESH_CUTOUT_SPOT2DU : FS_MESH_OPAQUE_SPOT2DU);
        auto &t = g_textures[1];
        auto &m = *t.mono;
        assert((m.tex.revision >> 8 & 255) == SCE_GXM_TEXTURE_FORMAT_U8U8_GRRR);
        assert(sceGxmTextureGetType(&m.tex) == sceGxmTextureGetType(&t.gxm_tex));
        if (w == 13) {
            assert(m.tex.min == 32 && sceGxmTextureGetUAddrMode(&m.tex) == SCE_GXM_TEXTURE_ADDR_CLAMP);
            assert(BindSamplerSlot(0,1,true,&m) && m.tex.min == 32);
        }
        auto *src = static_cast<uint8_t *>(t.data);
        auto *dst = static_cast<uint8_t *>(m.data);
        auto *vc = static_cast<const float *>(gpu.stream[3]);
        for (int j = 0; j < 9; j += 3) {
            float v = (rgb[j]+rgb[j+1]+rgb[j+2])*.3333f;
            for (int i = 0; i < 3; ++i) assert(vc[j+i] == v);
        }
        // Independent reference for light accumulation, filtering and the
        // final saturated product from mesh_opaque_spot2_f.cg.
        float light = 0, grayLight = vc[0] + uniform(0,"uAmbient",0);
        for (int c = 0; c < 3; ++c) {
            float channel = rgb[c]+g_lights.uAmbient[c];
            for (int i = 0; i < 2; ++i) {
                channel += g_lights.uParDiffuse[i][c]*.13f + g_lights.uSpotDiffuse[i][c]*.31f;
                if (!c) grayLight += uniform(0,"uParDiffuse",4*i)*.13f +
                                     uniform(1,"uSpotDiff",4*i)*.31f;
            }
            light += channel*.3333f;
        }
        assert(fabsf(light-grayLight) < 1.f/255);
        // Encode logical neighbours independently of the upload swizzler.
        auto index = [&](int x, int y) {
            if (!t.is_swizzled) return y*t.stride_px + x;
            int side = std::min(w,h), k = (x/side + y/side)*side*side;
            for (int bit = 1; bit < side; bit *= 2) {
                if (y & bit) k += bit*bit;
                if (x & bit) k += 2*bit*bit;
            }
            return k;
        };
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            int k = index(x,y);
            assert(src[4*k] == uint8_t(y*w+x));
            assert(dst[2*k+1] == ((y*w+x)&1 ? 255 : alpha));
            assert(src[4*k+3] == dst[2*k+1]);
            auto gray = [&](int i) { return (src[4*i]+src[4*i+1]+src[4*i+2])*.3333f; };
            assert(dst[2*k] == lroundf(gray(k)));
            if (x == w-1 || y == h-1) continue;
            float a = 0, b = 0;
            for (int i = 0; i < 4; ++i) {
                int j = index(x + (i&1), y + (i>>1));
                float weight = (i&1 ? .3f : .7f) * (i&2 ? .4f : .6f);
                a += weight*gray(j);
                b += weight*dst[2*j];
            }
            auto shade = [](float t, float l) {
                return std::min(1.f,std::min(l,1.f)*t*(1.9921875f/255.f));
            };
            assert(fabsf(shade(a,light)-shade(b,grayLight)) <= 1.f/255);
        }
        MikuPan_GPUReleaseTexture(1);
    }
    finish();
}
static void grid_uploads() {
    reset();
    assert(!MikuPan_InitShaders());
    g_current_shader = HEAT_HAZE_SHADER;
    g_uniforms.uFlags2[3] = 2;
    g_vaos[1].used = true;
    g_vaos[1].buffers[0] = 1;
    g_vaos[1].ibo = 2;
    for (int id : {1,2,3}) {
        g_buffers[id] = {};
        g_buffers[id].used = true;
        g_buffers[id].capacity = 512u << 10;
        g_buffer_data[id] = nullptr;
    }
    g_trace_mark_scenes = true;
    using Grid = OpaqueHeatGrid;
    std::vector<float> v(Grid::vertices * 12, 1.f);
    auto &fixed = full_deform_grid.indices;
    static_assert(sizeof(fixed) == 9216);
    auto vertex = [&] {
        assert(MikuPan_GPUPrepareIndexedStream(Grid::vertex_bytes, sizeof(fixed)));
        assert(TryUploadBuffer(1, Grid::vertex_bytes, v.data(), 0));
    };
    auto index = [&](const uint16_t *src, bool cached, bool opaque, unsigned id = 2) {
        size_t off = g_ring_offset;
        assert(TryUploadBuffer(id, sizeof(fixed), src, 0));
        assert(g_ring_offset == off + (cached ? 0 : sizeof(fixed)));
        assert((g_buffer_data[id] == g_grid_indices.ptr) == cached);
        assert(!memcmp(g_buffer_data[id], src, sizeof(fixed)));
        assert(g_opaque_grid.matches(1, true, Grid::indices, true, nullptr) == opaque);
    };
    g_lpddr_heap.fail = true;
    vertex(); index(fixed, false, true);
    g_lpddr_heap.fail = false;
    vertex(); index(fixed, true, true);
    void *first = g_grid_indices.ptr;
    unsigned copied = traced_indices;
    for (int i = 0; i < kRingSlots + 1; ++i) {
        ++g_frame_index;
        g_ring_offset = 0;
        vertex(); index(fixed, true, true);
        assert(g_grid_indices.ptr == first && traced_indices == copied);
    }
    v[7] = .5f;
    vertex(); index(fixed, true, false);
    v[7] = 1.f;
    index(fixed, false, false); // No new vertices.
    vertex(); AllocRing(16); index(fixed, false, false);
    vertex(); RestartStreamRing(); index(fixed, false, false);
    vertex(); index(fixed, false, false, 3); // Different IBO.
    auto other = full_deform_grid;
    vertex(); index(other.indices, false, true);
    other.indices[37] = Grid::vertices;
    vertex(); index(other.indices, false, false);
    assert(!memcmp(first, fixed, sizeof(fixed)));
    MikuPan_GPUReleaseBuffer(2); // Currently points into the ring.
    assert(!g_grid_indices.owner && !g_grid_indices.ptr && g_lpddr_heap.live.count(first));
    drain();
    assert(g_lpddr_heap.live.empty());
    g_buffers[2].used = true;
    g_buffers[2].capacity = 512u << 10;
    vertex(); index(fixed, true, true);
    shutdownCopies();
    assert(!g_buffer_data[2] && !g_grid_indices.owner && !g_lpddr_heap.live.size());
    g_trace_mark_scenes = false;
    reset();
}
int main() {
    transitions();
    fastSpots();
    lifetime();
    fallback();
    layouts();
    pixels();
    grid_uploads();
}
"""


def generate(work):
    mesh.generate(work)
    code = mesh.GPU.read_text(encoding="utf-8")
    # Keep production structure offsets and allow future fractional transitions.
    types = work / "gxm_types.inc"
    text = types.read_text(encoding="utf-8")
    for flag in ("uFlags2", "uFlags3"):
        text = text.replace("int " + flag + "[4]", "float " + flag + "[4]")
    types.write_text(text, encoding="utf-8")
    renderer = work / "gxm_renderer.inc"
    body = renderer.read_text(encoding="utf-8")
    anchor = "if (!reuse_uniforms && !UploadDrawUniforms("
    assert anchor in body
    body = body.replace("static bool PrepareDrawCommon(", "static unsigned mesh_hits; static GxmVsId last_vs; static MonoDraw last_mono;\nstatic bool PrepareDrawCommon(")
    body = body.replace(anchor, "mesh_hits += reuse_uniforms; last_vs=vs; last_mono=mono; " + anchor)
    renderer.write_text(body, encoding="utf-8")
    driver = perf_driver(code)
    # The shared mock knows only the older 3/4-stream preset layouts.
    driver = driver.replace('if (string(p->name).find("mesh_") == 0 &&', r'''
    if (string(p->name).find("mesh_0x12_") == 0 && ns == 2) {
        assert(n == 4 && streams[0].stride == 32 && streams[1].stride == 12);
        assert(attr[3].streamIndex == 1 && attr[3].componentCount == 3 && !attr[3].offset);
    } else if (string(p->name).find("mesh_") == 0 &&''')
    driver = driver.replace("static constexpr int SCE_GXM_TEXTURE_LINEAR_STRIDED = 1;", "")
    resources = "\n".join([
        HEAPS, mesh.section(code, "struct DeferredFree", "static void *AllocRing("),
        "struct RetiredList;", mesh.declaration(code, "struct BufferEntry"),
        mesh.declaration(code, "struct TextureEntry"),
        "static BufferEntry g_buffers[kMaxBuffers];",
        "static TextureEntry g_textures[kMaxTextures];",
        '#include "gxm_hud.h"',
        'static struct { struct { unsigned id; Hud::Grid grid; } hud[256]; } g_pipeline;',

    ])
    driver = driver.replace("static struct { bool used; size_t size; Alpha::Bounds uv; unsigned uv_stride; bool is_streaming, is_cdram; } g_buffers[kMaxBuffers];", resources)
    driver = driver.replace(mesh.section(driver, "static struct TextureEntry {", "} g_textures[kMaxTextures];")
                            + "\n} g_textures[kMaxTextures];", "")
    driver = driver.replace("return t == mock_strided ? SCE_GXM_TEXTURE_LINEAR_STRIDED : 0;",
                            "return t->revision & 255;")
    (work / "test_vita_mesh_gxm.h").write_text(driver, encoding="utf-8")
    tests = (mesh.TOOLS / "test_vita_mesh_shaders.cpp").read_text(encoding="utf-8")
    shutdown = function(code, "MikuPan_GPUShutdown")
    sprite = (mesh.ROOT / "src/mikupan/rendering/mikupan_sprite.cpp").read_text(encoding="utf-8")
    grid = mesh.section(sprite, "static constexpr void BuildDeformIndices", "void MikuPan_RenderScreenCopyDeformGrid")
    source = "\n".join([
        tests[:tests.index("static string vertex(")], UPLOAD,
        mesh.section(code, "static bool IsPot(", "/* --- Per-draw GXM"),
        function(code, "MarkTextureWritten"),
        function(code, "MikuPan_GPUReleaseBuffer"),
        function(code, "AllocRing"),
        mesh.section(code, "static void RestartStreamRing(", "// The two light sections"),
        mesh.section(code, "/* Classify RGBA8 alpha", "unsigned int MikuPan_GPUCreateTextureFromSurface"),
        mesh.section(code, "void MikuPan_GPUReleaseTexture(unsigned int id)", 'extern "C" unsigned MikuPan_VitaGrainTexture'),
        mesh.section(code, "void MikuPan_GPUUploadTextureRGBA8(unsigned int id,", "/* --- GPU YUV420p movie path"),
        "static void shutdownCopies() {", mesh.section(shutdown, "DropAllMonoCopies();",
                                                      "g_cached_spots_valid = false;"), "}",
        grid, TESTS,
    ])
    (work / "mono.cpp").write_text(source, encoding="utf-8")


class MonoGxm(unittest.TestCase):
    def test_draws_and_lifetimes(self):
        with tempfile.TemporaryDirectory(prefix="vita-r11a-") as tmp:
            work = Path(tmp)
            generate(work)
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=c++17", "-O1", "-fno-fast-math", "-ffp-contract=off", "-UNDEBUG",
                    "-DMIKUPAN_VITA_QA=1", "-DMIKUPAN_VITA_MESH_REFRESH=1",
                    "-DMIKUPAN_VITA_PACKED_PRESETS=1",
                    "-DMIKUPAN_PACKED_PRESET_VAO=MAX_NUMBER_OF_PIPELINES",
                    "-I", str(mesh.TOOLS), "-I", str(mesh.GPU.parent)]
            if os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
                        "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
            subprocess.run(cmd + ["mono.cpp", "-o", "mono"], cwd=work, check=True)
            subprocess.run([work / "mono"], cwd=work, check=True)


if __name__ == "__main__":
    unittest.main()
