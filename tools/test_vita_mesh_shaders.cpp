// Compiled by test_vita_mesh_shaders.py against the production GXM code.
#include "test_vita_mesh_gxm.h"
#include <random>

alignas(16) static uint8_t ring[kUniRingSliceBytes * kRingSlots];
static unsigned draws, checks, faults;
static std::set<string> covered;
static std::vector<int> active; // Source indices supplied by each test, independent of PackActiveSpots.
static const char *shapes[] = {"0x2", "0xA", "0x12"};
static const int shaders[] = {MESH_0x2_SHADER, MESH_0xA_SHADER, MESH_0x12_SHADER};

static void reset() {
    for (auto &u : g_vs_uni) FreeUniformImage(u);
    for (auto &u : g_fs_uni) FreeUniformImage(u);
    for (auto &p : g_vs_progs) p = {};
    for (auto &p : g_fs_progs) p = {};
    g_shaders_loaded = false;
    g_fp_mru = nullptr;
    g_fp_cache.clear();
    memset(g_rgba_fp, 0, sizeof(g_rgba_fp));
    memset(g_vp_cache, 0, sizeof(g_vp_cache));
    vp_store.clear();
    fp_store.clear();
    fault = {};
    gpu = {};
    InvalidateDrawCache();
    g_uni_ring_base = ring;
    ++g_frame_index;
    g_target = MIKUPAN_GPU_TARGET_SCENE;
    g_target_has_depth = true;
    g_target_is_r8 = false;
    g_target_w = 960;
    g_target_h = 544;
    g_bound_vao = 1;
    memset(g_buffer_gray_color, 0, sizeof(g_buffer_gray_color));
    g_shader_override = -1;
    g_bound_tex[0] = 1;
    g_bound_tex[1] = 2;
    static uint32_t data[kMaxBuffers];
    for (unsigned i = 1; i < kMaxBuffers; ++i) {
        g_buffer_data[i] = &data[i];
        g_buffers[i].used = true;
    }
    for (unsigned i = 1; i < kMaxTextures; ++i) {
        g_textures[i] = {};
        g_textures[i].used = true;
        g_textures[i].gxm_tex.id = i;
    }
#ifdef TEST_SPOT_CLIP
    g_spot_bounds[1] = {};
#endif
    MikuPan_GPUSetRenderState3D();
    auto &u = *MikuPan_GPUUniforms();
    u = {};
    int serial = 0;
    for (auto *m : {u.model, u.view, u.viewProj, u.modelView, u.mvp, u.uShadowMatrix})
        for (int i = 0; i < 16; ++i) m[i] = float(++serial) / 32.0f;
    for (int i = 0; i < 12; ++i) u.normalMatrix[i] = 0.125f * (i + 1);
    const float fog[] = {0.01f, 93.0f, 0.125f, -0.0f}, color[] = {0.3f, 0.7f, 0.2f, 0.5f};
    MikuPan_GPUSetVec4("uFog", fog);
    MikuPan_GPUSetVec4("uFogColor", color);
    u.uParams0[0] = 0.875f;
}

static void mesh(int shape, bool soa = false) {
    auto &v = g_vaos[1];
    g_current_shader = shaders[shape];
    v.used = true;
    v.pipeline_type = shape != 2 ? POSITION4_NORMAL4_UV2 :
                      soa ? POSITION3_NORMAL3_UV2_SOA : POSITION3_NORMAL3_UV2;
    v.num_buffers = shape != 2 ? 2 : soa ? 4 : 3;
    for (int i = 0; i < 4; ++i) v.buffers[i] = i + 1;
}

static MikuPan_LightData lighting(int par, int spots, bool shine = false, bool spot_shine = false) {
    MikuPan_LightData light{};
    light.uParCount[0] = par;
    light.uSpotCount[0] = spots;
    light.uMaterialAlpha[0] = 1;
    light.uAmbient[2] = 0.13f;
    for (int i = 0; i < 3; ++i) {
        int seed = i * 64;
        for (auto *row : {light.uParDir[i], light.uParDiffuse[i], light.uParHalfway[i],
                         light.uPointPos[i], light.uPointDiffuse[i], light.uPointSpecular[i],
                         light.uPointPower[i], light.uSpotPos[i], light.uSpotDiffuse[i]})
            for (int j = 0; j < 4; ++j) row[j] = float(++seed) / 128.f;
        light.uParSpecular[i][3] = 5.f; // Alpha alone is not a specular light.
        light.uSpotSpecular[i][3] = 7.f;
        light.uSpotDir[i][2] = 2.f;
        light.uSpotDir[i][3] = -1.f;
        light.uSpotPower[i][0] = 15.f + i;
        light.uSpotIntens[i][0] = 0.5f + i * 0.125f;
        light.uSpotIntens[i][1] = 1.f / (1.f - light.uSpotIntens[i][0]);
    }
    if (shine) light.uParSpecular[std::clamp(par - 1, 0, 2)][2] = 0.23f;
    if (spot_shine) light.uSpotSpecular[std::clamp(spots - 1, 0, 2)][1] = 0.17f;
    return light;
}

static void lights(const MikuPan_LightData &l, std::vector<int> indices) {
    alignas(16) uint8_t storage[sizeof(l) + 1];
    memcpy(storage + 1, &l, sizeof(l));
    MikuPan_GPUUpdateUniformCPUBuffer(0, sizeof(l), storage + 1);
    assert(!memcmp(&g_lights, &l, sizeof(l)));
    active = indices;
}
static void lights(const MikuPan_LightData &l) {
    std::vector<int> indices;
    for (int i = 0; i < std::min(l.uSpotCount[0], 3); ++i) indices.push_back(i);
    lights(l, indices);
}

// A subset of the specializations can be shipped. State the best legal
// shader in each case and fall back only when that shader is absent.
static string vertex(int shape, const string &variant = "") {
    string base = string("mesh_") + shapes[shape];
    auto name = [&](const string &v) { return base + "_" + v + "_v"; };
    if (!variant.empty() && lookup(name(variant))) return name(variant);
    if (variant == "diffflat" && lookup(name("diff"))) return name("diff");
    if (variant == "diffflat" && lookup(name("parflat"))) return name("parflat");
    if (!variant.empty() && variant != "amb" && lookup(name("par"))) return name("par");
    return base + "_v";
}

static string fragment(bool cutout, string suffix) {
    string family = cutout ? "mesh_cutout" : "mesh_opaque";
    if (suffix == "spot2du" || suffix == "spot2su") {
        if (!lookup(family + "_" + suffix + "_f")) suffix.pop_back();
        if (!lookup(family + "_" + suffix + "_f")) suffix = "spot2";
    }
    return family + (suffix.empty() ? "" : "_" + suffix) + "_f";
}

// Compare all active words in the buffer that was actually bound, never
// the CPU shadow or the renderer’s own packed spot list.
static void uniforms(const SceGxmProgram &p, const void *buf) {
    const auto &u = g_uniforms;
    const auto &l = g_lights;
    const bool world = string(p.name).find("mesh_0xA_") == 0 || string(p.name).find("_skin") != string::npos;
    const bool pair = string(p.name).find("_spot1du") != string::npos || string(p.name).find("_spot2") != string::npos || string(p.name).find("_spot3") != string::npos;
    const int par = std::clamp(l.uParCount[0], 0, 3), point = std::clamp(l.uPointCount[0], 0, 3);
    for (const auto &f : p.fields) {
        const string n = f.name;
        if (f.kind == 0) continue;
        if (f.kind == 2) {
            unsigned id = g_bound_tex[n == "uAuxTexture"];
            if (!id || id >= kMaxTextures || !g_textures[id].used) id = g_white_tex_id;
            assert(f.slot < 2 && gpu.texture[f.slot].id == id);
            continue;
        }
        assert(buf && p.bytes <= sizeof(reserved[0][0]));
        float tmp[16]{};
        const float *ref = tmp;
        unsigned count = f.components * f.length;
        if (n == "uMvp") ref = world ? u.viewProj : u.mvp;
        else if (n == "uView") ref = u.view;
        else if (n == "uModel") ref = u.model;
        else if (n == "uModelView") ref = u.modelView;
        else if (n == "uNormalMat") ref = u.normalMatrix;
        else if (n == "uShadowMatrix") ref = u.uShadowMatrix;
        else if (n == "uAmbient") ref = l.uAmbient;
        else if (n == "uFog") ref = u.uFog;
        else if (n == "uFogColor") ref = u.uFogColor;
        else if (n == "uMaterialAlpha") ref = l.uMaterialAlpha;
        else if (n == "uParams0") ref = u.uParams0;
        else if (n == "uLightCounts") { tmp[0] = par; tmp[1] = point; tmp[2] = u.uFlags1[1] == 1; }
        else if (n == "uRenderSize") { tmp[0] = g_target_w; tmp[1] = g_target_h; }
        else if (n == "uFixedAlpha") tmp[0] = g_state.fixed_alpha;
        else if (n == "uBwAlpha") { tmp[0] = u.uFlags2[0]; tmp[1] = u.uFlags3[0]; tmp[2] = l.uMaterialAlpha[0]; }
        else if (n.find("uFlags") == 0) {
            const int *flags[] = {u.uFlags0, u.uFlags1, u.uFlags2, u.uFlags3};
            assert(n.back() >= '0' && n.back() <= '3');
            std::copy_n(flags[n.back() - '0'], 4, tmp);
        }
        else if (n == "uSpotCount") tmp[0] = active.size();
        else if (n.find("uSpot") == 0) {
            const string kind = n.substr(n[5] == '0' ? 6 : 5);
            count = 4 * active.size();
            for (size_t j = 0; j < active.size(); ++j) {
                int i = active[j];
                auto *v = tmp + j * 4;
                if (kind == "Pos") std::copy_n(l.uSpotPos[i], 4, v);
                else if (kind == "Dir") v[2] = 1; // Synthetic directions are (0,0,2,-1).
                else if (kind == "Diff") std::copy_n(l.uSpotDiffuse[i], 4, v);
                else if (kind == "Spec") std::copy_n(l.uSpotSpecular[i], 4, v);
                else if (kind == "Pow") v[0] = l.uSpotPower[i][0];
                else if (kind == "Int") {
                    std::copy_n(l.uSpotIntens[i], pair ? 2 : 4, v);
                    if (pair) v[2] = l.uSpotPower[i][0];
                }
                else assert(false);
            }
        }
        else if (n == "uBoneRows" || n == "uSkinParams") { continue; }
        else {
            count = 4 * (n.find("uPar") == 0 ? par : point);
            if (n == "uParDir") memcpy(tmp, l.uParDir, sizeof(l.uParDir));
            else if (n == "uParDiffuse") memcpy(tmp, l.uParDiffuse, sizeof(l.uParDiffuse));
            else if (n == "uParSpecular") memcpy(tmp, l.uParSpecular, sizeof(l.uParSpecular));
            else if (n == "uParHalfway") memcpy(tmp, l.uParHalfway, sizeof(l.uParHalfway));
            else if (n == "uPointPos") memcpy(tmp, l.uPointPos, sizeof(l.uPointPos));
            else if (n == "uPointDiffuse") memcpy(tmp, l.uPointDiffuse, sizeof(l.uPointDiffuse));
            else if (n == "uPointSpecular") memcpy(tmp, l.uPointSpecular, sizeof(l.uPointSpecular));
            else if (n == "uPointPower") memcpy(tmp, l.uPointPower, sizeof(l.uPointPower));
            else assert(false);
        }
        unsigned width = f.kind == 17 ? 2 : 4;
        assert(count <= f.components * f.length && 4 * f.slot + width * count <= p.bytes);
        auto *raw = static_cast<const uint8_t *>(buf) + 4 * f.slot;
        for (unsigned i = 0; i < count; ++i) {
            ++checks;
            const _Float16 half = static_cast<_Float16>(ref[i]);
            const void *word = width == 2 ? (const void *)&half : (const void *)&ref[i];
            if (memcmp(raw + i * width, word, width)) {
                fprintf(stderr, "Uniform mismatch in %s.%s[%u], draw %u\n", p.name, f.name, i, draws);
                std::exit(1);
            }
        }
    }
}

static bool prepare() {
    GxmVsId v;
    GxmFsId f;
    VaoEntry *vao = nullptr;
    if (!PrepareDrawCommon(&v, &f, &vao)) return false;
    ++draws;
    assert(vao == &g_vaos[g_bound_vao] && gpu.vs && gpu.fs);
    assert(gpu.vs->program == g_vs_progs[v].program && gpu.fs->program == g_fs_progs[f].program);
    assert(gpu.fs->link == gpu.vs->program && gpu.vs->streams <= vao->num_buffers);
    for (unsigned i = 0; i < gpu.vs->streams; ++i)
        assert(gpu.stream[i] == g_buffer_data[vao->buffers[i]]);
    assert(gpu.fs->blend.colorMask == g_state.color_mask);
    assert(gpu.write == (g_target_has_depth && g_state.depth_test && g_state.depth_write ?
                         SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED));
    assert(gpu.bias == (g_state.depth_bias ? -1 : 0));
    uniforms(*gpu.vs->program, gpu.buf[0]);
    uniforms(*gpu.fs->program, gpu.buf[1]);
    return true;
}

static void draw(const string &v, const string &f, bool blend = false) {
    assert(prepare());
    if (v != gpu.vs->program->name || f != gpu.fs->program->name) {
        fprintf(stderr, "Draw %u expected %s + %s, got %s + %s\n", draws, v.c_str(), f.c_str(),
                gpu.vs->program->name, gpu.fs->program->name);
        std::exit(1);
    }
    assert((gpu.fs->blend.colorFunc != SCE_GXM_BLEND_FUNC_NONE) == blend);
    covered.insert(v);
    covered.insert(f);
}

static void mesh_draw(int shape, const string &v, const string &f, bool cut = false, bool blend = false) {
    draw(vertex(shape, v), fragment(cut, f), blend);
}

#include "test_vita_mesh_parity.h"

// parflat evaluates light zero unconditionally. Compare with the full vertex
// after actual selection and buffer binding, including stale inactive lights.
static void fuzz_parflat() {
    unsigned pairs = 0;
    for (unsigned seed : {6u, 163u, 907423u}) {
        std::mt19937 rng(seed);
        auto value = [&]() { return float(int(rng() % 8193) - 4096) / 2048.f; };
        auto rgb = [&]() { return cg::float3{value(), value(), value()}; };
        for (int shape : {0, 1, 2}) for (int n : {1, 2, 3}) for (bool cut : {false, true}) {
            mesh(shape, cut);
            g_textures[1].has_cutout = cut;
            ++g_frame_index;
            for (int i = 0; i < 128; ++i) {
                auto l = lighting(n, 0);
                for (int k = 0; k < 3; ++k) {
                    l.uAmbient[k] = value();
                    for (int j = 0; j < 3; ++j) {
                        l.uParDir[j][k] = value();
                        l.uParDiffuse[j][k] = value();
                        l.uParHalfway[j][k] = value();
                        l.uParSpecular[j][k] = j < n ? 0.f : value();
                    }
                }
                // One source accepts either kind, two or three need a nonzero specular RGB.
                if (n > 1 || (i & 1))
                    l.uParSpecular[i % n][i % 3] = i & 2 ? .5f : -0.00001f;
                lights(l);
                float fog[] = {0, 1, value(), value()};
                MikuPan_GPUSetVec4("uFog", fog);
                cg::Vertex input{{rgb(), 1}, {rgb(), 0}, {value(), value()}, rgb()};
                if (i % 8 == 0) input.aNormal = {{0, 0, 0}, 0};
                if (i % 8 == 1) input.aNormal = {{1e-8f, -0.f, 0}, 0};
                assert(g_vertex_variants);
                g_vertex_variants = false;
                mesh_draw(shape, "", "fast", cut);
                auto full = cg::run(input);
                g_vertex_variants = true;
                mesh_draw(shape, "parflat", "fast", cut);
                cg::compare(full, cg::run(input), true);
                ++pairs;
            }
        }
    }
    printf("%u bit-exact parflat pairs (%s)\n", pairs, force_sdk ? "SDK" : "direct");
}

static void vertex_parity() {
    // Both sides use the real patcher selection and uniform uploads. Run the
    // reference before rebinding, since the SDK path reuses its reservation.
    const cg::Vertex inputs[] = {
        {{{0, 0, 0}, 1}, {{0, 0, 0}, 0}, {0, 1}, {0, 0, 0}},
        {{{-2, 1, -3}, 1}, {{-1, 0, 0}, 0}, {-2, .5f}, {1, .2f, .8f}},
        {{{.1f, 4, -2}, 1}, {{.1f, .2f, .9f}, 0}, {.2f, .7f}, {.1f, .3f, .5f}},
        {{{4, -3, -8}, 1}, {{1e-8f, 0, 0}, 0}, {1, 3}, {1, 1, 1}},
    };
    const float fogs[][4] = {{0, 1, 1, 0}, {0, 1, -.25f, 2.f}, {0, 1, .5f, -2.f}};
    unsigned pairs = 0;
    for (int shape : {0, 1, 2}) for (bool flat : {false, true}) for (bool cut : {false, true}) {
        mesh(shape, cut);
        g_textures[1].has_cutout = cut;
        const string fs = flat ? "fast" : "spot1";
        for (int invalid : {-1, 4}) {
            lights(lighting(invalid, flat ? 0 : 1));
            mesh_draw(shape, "", fs, cut);
        }
        for (int n = 0; n <= 3; ++n) for (int spec = -1; spec < n * 3; ++spec) {
            auto l = lighting(n, flat ? 0 : 1);
            if (spec >= 0) l.uParSpecular[spec / 3][spec % 3] = .625f;
            if (n < 3) l.uParSpecular[n][1] = 2; // Inactive tail must be ignored.
            lights(l);
            string variant = n == 0 ? (shape == 2 ? "amb" : "") :
                             n >= 2 && spec < 0 ? "diff" : "par";
            if (flat && n) variant += "flat";
            for (const auto &fog : fogs) {
                MikuPan_GPUSetVec4("uFog", fog);
                assert(g_vertex_variants);
                g_vertex_variants = false;
                mesh_draw(shape, "", fs, cut);
                cg::Varyings full[std::size(inputs)];
                for (size_t i = 0; i < std::size(inputs); ++i) full[i] = cg::run(inputs[i]);
                g_vertex_variants = true;
                mesh_draw(shape, variant, fs, cut);
                for (size_t i = 0; i < std::size(inputs); ++i) {
                    cg::compare(full[i], cg::run(inputs[i]), flat && n);
                    ++pairs;
                }
            }
            l.uPointCount[0] = 1;
            lights(l);
            mesh_draw(shape, "", fs, cut);
        }
    }
    printf("%u bit-exact vertex pairs (%s)\n", pairs, force_sdk ? "SDK" : "direct");
}

static void combinations() {
    struct Directional { int n; bool specular; const char *lit, *flat; };
    const Directional directional[] = {
        {0, false, "amb", "amb"}, {1, false, "par", "parflat"},
        {2, true, "par", "parflat"}, {2, false, "diff", "diffflat"},
        {3, false, "diff", "diffflat"}, {3, true, "par", "parflat"},
    };
    struct Spots { int n; bool specular; const char *suffix; };
    const Spots spots[] = {
        {0, false, "fast"}, {2, false, "spot2du"}, {1, true, "spot1"},
        {2, true, "spot2su"}, {3, false, "spot3du"}, {3, true, "spot3su"}
    };
    for (auto s : spots) for (auto d : directional) for (bool cut : {false, true}) {
        g_textures[1].has_cutout = cut;
        auto l = lighting(d.n, s.n, d.specular, s.specular);
        if (!d.n) l.uParSpecular[0][0] = 4; // Ignore trailing inactive records.
        lights(l);
        for (int shape : {2, 1, 0, 2}) {
            mesh(shape, cut);
            mesh_draw(shape, s.n ? d.lit : d.flat, s.suffix, cut);
            auto uploads = g_perf.uniform_uploads;
            auto writes = gpu.sdk_writes;
            auto patches = fp_store.size();
            mesh_draw(shape, s.n ? d.lit : d.flat, s.suffix, cut);
            assert(uploads == g_perf.uniform_uploads && writes == gpu.sdk_writes && patches == fp_store.size());
        }
    }
    for (int shape : {0, 1, 2}) {
        mesh(shape);
        auto l = lighting(2, 2);
        lights(l);
        MikuPan_GPUSetInt("uBlackWhiteMode", 1);
        mesh_draw(shape, "diff", "spot2", true);
        g_textures[1].has_cutout = false;
        mesh_draw(shape, "diff", "spot2");
        auto l3 = lighting(2, 3);
        lights(l3);
        mesh_draw(shape, "diff", "spot");
        g_textures[1].has_cutout = true;
        mesh_draw(shape, "diff", "spot", true);
        lights(l);
        MikuPan_GPUSetInt("uBlackWhiteMode", 0);
        g_textures[1].has_cutout = true;
        l.uPointCount[0] = 1;
        lights(l);
        mesh_draw(shape, "", "spot2du", true);
        l.uPointCount[0] = 4;
        l.uParCount[0] = 4;
        l.uSpotCount[0] = 4;
        lights(l);
        mesh_draw(shape, "", "spot3du", true);
        l.uParCount[0] = -1;
        l.uPointCount[0] = -1;
        l.uSpotCount[0] = -1;
        lights(l);
        mesh_draw(shape, "", "fast", true);
    }
}

static void monochrome() {
    MikuPan_GPUSetInt("uBlackWhiteMode", 1);
    for (int n : {2, 3}) for (bool spec : {false, true}) for (bool cut : {false, true}) {
        auto l = lighting(2, n);
        l.uAmbient[0] = l.uAmbient[1] = l.uAmbient[2];
        for (int i = 0; i < n; ++i) {
            for (float *rgb : {l.uSpotDiffuse[i], l.uParDiffuse[i]})
                rgb[0] = rgb[1] = rgb[2];
            if (spec) for (int c = 0; c < 3; ++c) l.uSpotSpecular[i][c] = 0.125f;
        }
        lights(l);
        g_textures[1].has_cutout = cut;
        const string fast = string(n == 2 ? "spot2" : "spot3") + (spec ? "su" : "du");
        const string slow = n == 2 ? "spot2" : "spot";
        for (int shape : {0, 1, 2}) {
            mesh(shape, cut);
            if (shape == 2) {
                const unsigned color = cut ? 4 : 3;
                g_buffer_gray_color[color] = false;
                mesh_draw(shape, "diff", slow, cut);
                g_buffer_gray_color[color] = true;
            }
            mesh_draw(shape, "diff", fast, cut);
            MikuPan_GPUSetBlackWhiteTexel(1);
            mesh_draw(shape, "diff", slow, cut);
            MikuPan_GPUSetBlackWhiteTexel(0);
            mesh_draw(shape, "diff", fast, cut);
        }
        // Only the light generation changes. Reuse the matrix image and
        // change vertex variant when parallel specular becomes active.
        l.uParSpecular[1][0] = 0.25f;
        lights(l);
        mesh_draw(2, "par", slow, cut);
        l.uParSpecular[1][1] = l.uParSpecular[1][2] = 0.25f;
        lights(l);
        mesh_draw(2, "par", fast, cut);
    }
}

static void transitions() {
    mesh(2);
    auto l = lighting(2, 2);
    lights(l);
    mesh_draw(2, "diff", "spot2du");
    // Same shader IDs, different vertex layouts. The link still targets
    // the same VS and neither side needs another copy of its parameters.
    const auto *vp = gpu.vs;
    const auto *fp = gpu.fs;
    const auto copies = g_perf.uniform_uploads;
    mesh(2, true);
    mesh_draw(2, "diff", "spot2du");
    assert(gpu.vs != vp && gpu.fs == fp && g_perf.uniform_uploads == copies);
    mesh(2);
    mesh_draw(2, "diff", "spot2du");
    assert(gpu.vs == vp && gpu.fs == fp && g_perf.uniform_uploads == copies);
    l.uSpotPos[1][1] = -47.f;
    lights(l);
    mesh_draw(2, "diff", "spot2du");
    assert(g_perf.uniform_uploads == copies + 1);
    auto *v0 = gpu.buf[0], *f0 = gpu.buf[1];
    l.uParSpecular[1][0] = -0.00001f;
    lights(l);
    mesh_draw(2, "par", "spot2du");
    assert(gpu.buf[1] == f0);
    l.uParSpecular[1][0] = 0;
    l.uSpotSpecular[1][2] = 0.00001f;
    lights(l);
    mesh_draw(2, "diff", "spot2su");
    if (lookup("mesh_0x12_diff_v")) assert(gpu.buf[0] == v0);
    const auto *v1 = gpu.buf[0];
    l.uMaterialAlpha[0] = .45f;
    lights(l);
    mesh_draw(2, "diff", "spot2su", false, true);
    assert(gpu.buf[0] == v1);
    MikuPan_GPUSetInt("uBlackWhiteMode", 1);
    mesh_draw(2, "diff", "spot2", false, true);
    MikuPan_GPUSetBlackWhiteTexel(1);
    MikuPan_GPUSetInt("uBlackWhiteMode", 0);
    mesh_draw(2, "diff", "spot2", false, true);
    MikuPan_GPUSetBlackWhiteTexel(0);
    mesh_draw(2, "diff", "spot2su", false, true);
    float fog[] = {17.f, 42.f, -0.0f, .8f};
    MikuPan_GPUSetVec4("uFog", fog);
    mesh_draw(2, "diff", "spot2su", false, true);
    const auto *v2 = gpu.buf[0];
    MikuPan_GPUSetVec4("uFogColor", fog);
    mesh_draw(2, "diff", "spot2su", false, true);
    assert(gpu.buf[0] == v2);
    auto *last = gpu.buf[1];
    float matrix[16] = {};
    matrix[4] = -3.25f;
    MikuPan_GPUSetMatrix4("mvp", matrix);
    mesh_draw(2, "diff", "spot2su", false, true);
    MikuPan_GPUSetMatrixById(MIKUPAN_GPU_MATRIX_NORMAL3, matrix);
    mesh_draw(2, "diff", "spot2su", false, true);
    assert(gpu.buf[1] == last);
    ++g_frame_index;
    mesh_draw(2, "diff", "spot2su", false, true);
    assert(gpu.buf[1] != last);
    l.uMaterialAlpha[0] = 1;
    l.uSpotCount[0] = 3;
    l.uSpotPower[1][0] = 1e-4f;
    lights(l, {0, 2});
    mesh_draw(2, "diff", "spot2du");
    std::fill_n(l.uSpotDiffuse[0], 3, 0.f);
    lights(l, {2});
    mesh_draw(2, "diff", "spot1");
    l.uSpotPower[2][0] = -1;
    lights(l, {});
    mesh_draw(2, "diffflat", "fast");
    for (bool shine : {true, false}) {
        l = lighting(2, 2, false, shine);
        for (int i = 0; i < 2; ++i) {
            for (float scale : {-1.f, 0.f, 4097.f}) {
                l.uSpotIntens[i][1] = scale;
                lights(l);
                mesh_draw(2, "diff", "spot2");
            }
            l.uSpotIntens[i][1] = 4096.f;
            lights(l);
            mesh_draw(2, "diff", shine ? "spot2su" : "spot2du");
        }
        l.uSpotPower[1][0] = 65505;
        lights(l);
        mesh_draw(2, "diff", "spot2");
        l.uSpotPower[1][0] = 65504;
        l.uSpotPos[1][0] = NAN;
        lights(l);
        mesh_draw(2, "diff", "spot2");
        l.uSpotPos[1][0] = 0;
        l.uSpotIntens[0][0] = std::nextafter(1.f, 2.f);
        lights(l);
        mesh_draw(2, "diff", "spot2");
    }
}

static void raster() {
    mesh(2);
    auto l = lighting(3, 2);
    lights(l);
    g_textures[1].has_cutout = true;
    mesh_draw(2, "diff", "spot2du", true);
    MikuPan_GPUSetDepthWrite(0);
    mesh_draw(2, "diff", "spot2du", false, true);
    MikuPan_GPUSetBlendMode(0, MIKUPAN_GPU_BLEND_NORMAL);
    mesh_draw(2, "diff", "spot2du", true);
    MikuPan_GPUSetRenderState3D();
    g_bound_tex[0] = 0;
    mesh_draw(2, "diff", "spot2du", false, true);
    g_bound_tex[0] = 1;
    MikuPan_GPUSetRenderState2D();
    MikuPan_GPUSetDepthWrite(1); // GL must not write without a depth test.
    mesh_draw(2, "diff", "spot2du", true);
    assert(gpu.write == SCE_GXM_DEPTH_WRITE_DISABLED && gpu.depth == SCE_GXM_DEPTH_FUNC_ALWAYS);
    MikuPan_GPUSetRenderState3D();
    g_textures[1].has_semi_alpha = true;
    mesh_draw(2, "diff", "spot2du", true, true);
    // Real selector and blend state, including the atlas false positive.
    auto &tex=g_textures[1];
    tex.width=tex.height=128;
    const float uv[]={.1f,.1f,.2f,.2f};
    g_buffers[2].uv.build(uv,sizeof(uv),8);
    g_buffers[2].uv_stride=8;
    tex.alpha={1ull<<63,1ull<<63};
    mesh_draw(2,"diff","spot2du",false,false);
    l.uMaterialAlpha[0]=std::nextafter(1.f,0.f);
    lights(l);
    mesh_draw(2,"diff","spot2du",true,true);
    l.uMaterialAlpha[0]=1;
    lights(l);
    tex.alpha.non_opaque_mask |= 1; // alpha 254 in the local region
    mesh_draw(2,"diff","spot2du",true,true);
    const float tiled[]={2.4f,-1.6f,2.5f,-1.6f,2.4f,-1.5f};
    g_buffers[2].uv.build(tiled,sizeof(tiled),8);
    tex.repeat=true;
    mesh_draw(2,"diff","spot2du",false,false);
    tex.repeat=false;
    tex.alpha={};
    g_buffers[2].uv_stride=0;
    g_textures[1].has_semi_alpha = false;
    l.uMaterialAlpha[0] = std::nextafter(.98f, 0.f);
    lights(l);
    mesh_draw(2, "diff", "spot2du", true, true);
    l.uMaterialAlpha[0] = .98f;
    lights(l);
    mesh_draw(2, "diff", "spot2du", true);
    for (int mask = 15; mask >= 0; --mask) {
        MikuPan_GPUSetColorWriteMask(mask & 1, mask & 2, mask & 4, mask & 8);
        MikuPan_GPUSetDepthFunc(mask & 1 ? GL_GREATER : GL_LEQUAL);
        MikuPan_GPUSetFillLine(mask & 2);
        g_target_has_depth = mask & 4;
        g_target_is_r8 = mask & 8;
        mesh_draw(2, "diff", "spot2du", true);
        assert(gpu.fs->blend.colorMask == (((mask << 1) & 15) | (mask >> 3))); // GXM packs A in bit zero.
        assert(gpu.poly == ((mask & 2) ? SCE_GXM_POLYGON_MODE_TRIANGLE_LINE : SCE_GXM_POLYGON_MODE_TRIANGLE_FILL));
        assert(gpu.depth == (!g_target_has_depth ? SCE_GXM_DEPTH_FUNC_ALWAYS :
                             mask & 1 ? SCE_GXM_DEPTH_FUNC_GREATER : SCE_GXM_DEPTH_FUNC_LESS_EQUAL));
    }
    g_target_has_depth = true;
    g_target_is_r8 = false;
    MikuPan_GPUSetRenderState3D();
    for (auto mode : {MIKUPAN_GPU_BLEND_ADDITIVE, MIKUPAN_GPU_BLEND_SUBTRACTIVE, MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD}) {
        MikuPan_GPUSetBlendMode(1, mode);
        mesh_draw(2, "diff", "spot2du", true, true);
        auto b = gpu.fs->blend;
        assert(b.colorFunc == (mode == MIKUPAN_GPU_BLEND_SUBTRACTIVE ? SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT : SCE_GXM_BLEND_FUNC_ADD));
        assert(b.colorSrc == (mode == MIKUPAN_GPU_BLEND_SRC_TIMES_DST_ADD ? SCE_GXM_BLEND_FACTOR_DST_COLOR : SCE_GXM_BLEND_FACTOR_SRC_ALPHA));
    }
    const auto contrast = MikuPan_GPUBlendModeFromGSAlpha(0x84);
    assert(contrast == MIKUPAN_GPU_BLEND_SRC_MINUS_DST_ALPHA);
    MikuPan_GPUSetBlendMode(1, contrast);
    mesh_draw(2, "diff", "spot2du", true, true);
    assert(gpu.fs->blend.colorFunc == SCE_GXM_BLEND_FUNC_SUBTRACT);
    assert(gpu.fs->blend.colorSrc == SCE_GXM_BLEND_FACTOR_SRC_ALPHA);
    assert(gpu.fs->blend.colorDst == SCE_GXM_BLEND_FACTOR_SRC_ALPHA);
    MikuPan_GPUSetBlendMode(1, MikuPan_GPUBlendMode(MIKUPAN_GPU_BLEND_FIXED_ALPHA | (77 << 8)));
    mesh_draw(2, "diff", "", true, true);
    assert(g_state.fixed_alpha == 77.f / 128.f);
    MikuPan_GPUSetRenderState3D();
    for (const char *name : {"disableLighting", "staticLighting"}) {
        MikuPan_GPUSetInt(name, 1);
        mesh_draw(2, "diff", "", true);
        g_textures[1].has_cutout = false;
        mesh_draw(2, "diff", "");
        MikuPan_GPUSetInt(name, 0);
        g_textures[1].has_cutout = true;
    }
    l.uMaterialAlpha[0] = 1.f / 255;
    lights(l);
    assert(!prepare());
    l.uSpotSpecular[1][2] = 1.f;
    lights(l);
    assert(!prepare());
    l.uMaterialAlpha[0] = std::nextafter(1.f / 255, 1.f);
    lights(l);
    mesh_draw(2, "diff", "spot2su", true, true);
}

static void shadows() {
    auto l = lighting(3, 2, true, false);
    lights(l);
    for (int shape : {0, 1, 2}) {
        mesh(shape);
        mesh_draw(shape, "par", "spot2du");
        if (shape != 2) {
            g_current_shader = shape ? MESH_0xA_SKINNED_SHADER : MESH_0x2_SKINNED_SHADER;
            g_vaos[g_bound_vao].pipeline_type = SKIN_POSITION4X2_NORMAL4X2_UV2;
            draw(shape ? "mesh_0xA_skin_par_v" : "mesh_0x2_skin_par_v", fragment(false, "spot2du"));
            auto lp = l;
            lp.uPointCount[0] = 1;
            lights(lp);
            draw(shape ? "mesh_0xA_skin_v" : "mesh_0x2_skin_v", fragment(false, "spot2du"));
            lights(l);
            mesh(shape);
        }
        MikuPan_GPUSetRenderState3DMirror();
        MikuPan_GPUSetInt("uMirrorSurfacePass", 1);
        mesh_draw(shape, "", "");
        assert(gpu.cull == SCE_GXM_CULL_CCW);
        MikuPan_GPUSetInt("uMirrorSurfacePass", 2);
        draw(vertex(shape), "mesh_mirror_f", true);
        g_target_w = 512;
        g_target_h = 288;
        draw(vertex(shape), "mesh_mirror_f", true);
        MikuPan_GPUSetInt("uMirrorSurfacePass", 0);
        MikuPan_GPUSetRenderState3D();
        MikuPan_GPUSetInt("uShadowEnabled", 1);
        mesh_draw(shape, "", "");
        MikuPan_GPUSetInt("uShadowEnabled", 2);
        draw(vertex(shape), "mesh_shadow_caster_f", true);
        MikuPan_GPUSetInt("uShadowEnabled", 0);
        MikuPan_GPUSetRenderStateShadow();
        g_shader_override = SHADOW_SILHOUETTE_SHADER;
        draw("shadow_sil_v", "shadow_sil_f");
        MikuPan_GPUSetRenderStateShadowReceiver();
        g_shader_override = SHADOW_RECEIVER_SHADER;
        draw("shadow_recv_v", "shadow_recv_f", true);
        float shadow[16]{};
        shadow[1] = 2.5f + shape;
        MikuPan_GPUSetMatrix4("uShadowMatrix", shadow);
        draw("shadow_recv_v", "shadow_recv_f", true);
        MikuPan_GPUSetRenderState3D();
        g_shader_override = shaders[shape];
        mesh_draw(shape, "", "spot2du");
        g_shader_override = -1;
        mesh_draw(shape, "par", "spot2du");
        assert(gpu.cull == SCE_GXM_CULL_CW);
        g_target_w = 960;
        g_target_h = 544;
    }
}

static void spot_bounds() {
#ifdef TEST_SPOT_CLIP
    mesh(2, true);
    auto l = lighting(2, 2);
    lights(l);
    float mv[16] = {};
    mv[0] = mv[5] = mv[10] = mv[15] = 1.f;
    MikuPan_GPUSetMatrix4("modelView", mv);
    float positions[] = {-1,-1,12, 1,1,13};
    auto &b = g_spot_bounds[1];
    SpotClip::Build(b, positions, sizeof(positions), 12);
    mesh_draw(2, "diffflat", "fast");
    g_target = MIKUPAN_GPU_TARGET_MIRROR;
    mesh_draw(2, "diff", "spot2du");
    g_target = MIKUPAN_GPU_TARGET_SCENE;
    mesh(2); // The interleaved layout must reject this SoA bounding box.
    mesh_draw(2, "diff", "spot2du");
    mesh(2, true);
    l.uSpotPos[1][2] = 30;
    lights(l);
    active={1};
    mesh_draw(2, "diff", "spot1du");
    // Move the same geometry between cones without changing the light generation.
    l.uSpotPos[0][0]=-100; l.uSpotPos[1][0]=100;
    l.uSpotPos[0][2]=30;
    lights(l);
    for (bool cut : {false,true}) for (int slot : {1,0,1,1,0}) {
        mv[12]=l.uSpotPos[slot][0];
        MikuPan_GPUSetMatrix4("modelView",mv);
        g_textures[1].has_cutout=cut;
        active={slot};
        mesh_draw(2,"diff","spot1du",cut);
    }
    mv[12]=0;
    MikuPan_GPUSetMatrix4("modelView",mv);
    g_textures[1].has_cutout=false;
    l=lighting(2,2);
    l.uSpotPos[1][2] = 0;
    lights(l);
    mesh_draw(2, "diffflat", "fast");
    mv[14] = -24;
    MikuPan_GPUSetMatrix4("modelView", mv);
    mesh_draw(2, "diff", "spot2du");
    mv[14] = 0;
    MikuPan_GPUSetMatrix4("modelView", mv);
    // Route the actual indexed draw through SelectPrograms, packed lights
    // and the production uniform cache, including slot 1 after narrowing.
    float split[][3]={{-1200,0,-1000},{-1201,1,-1000},{-1199,-1,-1000},
                      {1200,0,-1000},{1201,1,-1000},{1199,-1,-1000}};
    unsigned indices[]={0,1,2,3,4,5};
    auto &cache=g_indexed_uv.spots;
    g_vaos[1].ibo=5;
    g_buffer_data[1]=split; g_buffer_data[5]=indices;
    g_buffers[1].size=sizeof(split); g_buffers[5].size=sizeof(indices);
    cache.immutable[1]=cache.immutable[5]=true;
    cache.draw={0,6,0,4,0,false};
    l.uSpotIntens[0][0]=.7f; l.uSpotIntens[1][0]=.4f;
    l.uSpotIntens[0][1]=1.f/.3f; l.uSpotIntens[1][1]=1.f/.6f;
    SpotClip::Build(b,split,sizeof(split),12);
    lights(l);
    for (bool cut : {false,true}) {
        g_textures[1].has_cutout=cut;
        active={1};
        mesh_draw(2,"diff","spot1du",cut);
        active={0,1};
        g_buffers[5].is_cdram=true;
        mesh_draw(2,"diff","spot2du",cut);
        g_buffers[5].is_cdram=false;
        g_buffers[1].is_streaming=true;
        mesh_draw(2,"diff","spot2du",cut);
        g_buffers[1].is_streaming=false;
        MikuPan_VitaFinderSkipMask=original_patches | MIKUPAN_SKIP_SPOT_GROUPS;
        mesh_draw(2,"diff","spot2du",cut);
        MikuPan_VitaFinderSkipMask=original_patches;
    }
    cache.draw={};
    g_textures[1].has_cutout=false;
    positions[2] = NAN;
    SpotClip::Build(b, positions, sizeof(positions), 12);
    mesh_draw(2, "diff", "spot2du");
#endif
}

static void register_variants() {
    for (bool cut : {false,true}) for (int kind : {0,1,2}) {
        const string prefix = cut ? "mesh_cutout_" : "mesh_opaque_";
        const string name = prefix + (kind==0 ? "spot2du_f_t1" : kind==1 ? "fast_f_t2" : "fast_tex0_f");
        const string base = prefix + (kind==0 ? "spot2du_f" : "fast_f");
        for (int failure : {0,1,2}) {
            reset();
            if (failure==1) fault.unloaded = name;
            if (failure==2) fault.patch = name;
            assert(!MikuPan_InitShaders());
            mesh(0);
            lights(lighting(0,kind ? 0 : 2,false,false));
            auto &t = g_textures[1];
            t.has_cutout = cut;
            t.static_rgba = kind==2;
            t.data = ring;
            auto draw_patch = [&](unsigned mask, const string &expected) {
                MikuPan_VitaFinderSkipMask=mask;
                GxmVsId v;
                GxmFsId f;
                VaoEntry *vao;
                assert(PrepareDrawCommon(&v,&f,&vao));
                assert(string(kFsNames[f])==base && gpu.fs->program->name==expected);
                assert(gpu.fs->link==gpu.vs->program && g_dc.fs_uniforms==gpu.buf[1]);
                covered.insert(expected);
            };
            draw_patch(original_patches,base);
            const auto *before=gpu.buf[1];
            draw_patch(kind ? MIKUPAN_SKIP_SPOT2DU_T1 : MIKUPAN_SKIP_FAST_T2, failure ? base : name);
            assert(before==gpu.buf[1]);
            // A warm physical patch must bypass the shared MRU/hash lookup.
            const auto *patched = gpu.fs;
            g_fp_mru = nullptr;
            draw_patch(0,failure ? base : name);
            if (!failure) assert(gpu.fs == patched && !g_fp_mru);
            draw_patch(original_patches,base);
        }
    }
}

static void program_failures() {
    // A required program cannot disappear silently.
    for (const char *base : {"mesh_0x2_v", "mesh_opaque_fast_f"}) {
        reset();
        mesh(0);
        lights(lighting(0, 0));
        fault.unloaded = base;
        assert(MikuPan_InitShaders() != 0 && !prepare());
        fault = {};
        assert(MikuPan_InitShaders() == 0);
        fault.patch = base;
        assert(!prepare());
        fault = {};
        mesh_draw(0, "", "fast");
        faults += 2;
    }
    for (auto &p : programs) {
        const string n = p.name;
        const bool vs = n.find("mesh_0x") == 0 && n.find("_skin") == string::npos &&
                        n != vertex(0) && n != vertex(1) && n != vertex(2);
        if (n.find("_f_t1") != string::npos) continue; // exercised by register_variants
        if (!vs && n.find("_spot2") == string::npos) continue;
        const bool flat = n.find("flat") != string::npos, cut = n.find("cutout") != string::npos;
        const bool generic_pair = n.find("_spot2_f") != string::npos;
        const int shape = vs ? (n.find("0x12") != string::npos ? 2 : n.find("0xA") != string::npos ? 1 : 0) : 0;
        const int par = vs && n.find("_amb_") == string::npos ? 2 : 0;
        const int spots = vs ? (flat ? 0 : 1) : 2;
        const auto l = lighting(par, spots, n.find("_diff") == string::npos, n.find("spot2s") != string::npos);
        auto fixture = [&] {
            reset();
            mesh(shape);
            lights(l);
            g_textures[1].has_cutout = cut;
            if (generic_pair) MikuPan_GPUSetInt("uBlackWhiteMode", 1);
        };
        // Prove this fixture would actually select the program being removed.
        fixture();
        assert(MikuPan_InitShaders() == 0);
        const auto ordinary_fs = fragment(cut, flat ? "fast" : "spot1");
        draw(vs ? n : vertex(shape), vs ? ordinary_fs : n);
        if (vs) {
            fixture();
            assert(MikuPan_InitShaders() == 0);
            fault.failed_link = n; // Same fragment must still link against the full VS.
            draw(vertex(shape), ordinary_fs);
            assert(!g_vertex_variants);
            ++faults;
        }
        for (int i = -2; i < int(p.fields.size()); ++i) {
            if (i >= 0 && p.fields[i].kind == 0) continue;
            fixture();
            if (i == -2) fault.unloaded = n;
            else if (i == -1) fault.patch = n;
            else {
                fault.missing_in = n;
                fault.missing = p.fields[i].name;
            }
            if (MikuPan_InitShaders() != 0) {
                fprintf(stderr, "Optional program %s prevented initialization\n", n.c_str());
                std::exit(1);
            }
            auto fs = vs ? ordinary_fs : fragment(cut, generic_pair ? "spot" : "spot2");
            draw(vertex(shape), fs);
            ++faults;
        }
        if (!vs && !generic_pair) {
            fixture();
            assert(MikuPan_InitShaders() == 0);
            fault.patch = n;
            fault.second_patch = fragment(cut, "spot2");
            mesh_draw(shape, "", "spot", cut);
            ++faults;
        }
    }
}

static void uniform_failures() {
    auto begin = [] {
        reset();
        mesh(2);
        lights(lighting(2, 2));
        assert(MikuPan_InitShaders() == 0);
    };
    auto good = [] { mesh_draw(2, "diff", "spot2du"); };
    auto recover = [&] {
        assert(!prepare());
        ++faults;
        fault = {};
        good(); // No setter between the failure and the retry.
    };
    for (int i = 1; i <= 4; ++i) {
        begin();
        fault.allocation = i; // VS and FS, both image and shadow allocations.
        recover();
    }
    for (int s : {0, 1}) {
        begin();
        fault.bind = s + 1;
        good();
        assert(gpu.reserved[s] == 1 && !(s ? g_dc.fs_uniforms : g_dc.vs_uniforms));
        fault = {};
        good();
        assert(gpu.bound[s] == 1);
        begin();
        fault.bind = fault.reserve = s + 1;
        recover();
        begin();
        g_uni_ring_base = nullptr;
        fault.reserve = s + 1;
        recover();
        auto *first = gpu.buf[s];
        good();
        assert(gpu.buf[s] != first);
        begin();
        good();
        g_shader_override = SHADOW_BLOB_SHADER;
        MikuPan_GPUSetRenderStateShadow();
        draw("shadow_sil_v", "shadow_sil_f");
        g_shader_override = -1;
        MikuPan_GPUSetRenderState3D();
        const size_t offset = g_uni_ring_offset;
        fault.bind = s + 1;
        good();
        assert(gpu.reserved[s] == 1 && g_uni_ring_offset == offset); // Cached rebind failed.
        faults += 2;
    }
    begin();
    g_uni_ring_frame = g_frame_index;
    g_uni_ring_offset = kUniRingSliceBytes;
    fault.no_reservation = true;
    recover();
    begin();
    good();
    float fog[] = {0.407f, 0.254f, .117f, 1.f};
    MikuPan_GPUSetVec4(force_sdk ? "uFog" : "uFogColor", fog);
    fault.fail_write = true;
    recover();
    begin();
    fault.fail_sampler = true;
    recover();
    begin();
    fault.fail_stream = true;
    recover();
}

#include "test_vita_effects.h"

static void strided_sprites() {
    // Both the title PNGs and movie frames are non-power-of-two sprites.
    auto &entry = g_textures[1];
    auto &tex = entry.gxm_tex;
    mock_strided = &tex;
    tex.min = 0x3bu;
    entry.last_nearest = -1;
    g_sampler_nearest_override = 0;
    strided_min_attempts = 0;
    for (bool nearest : {false, true, false}) {
        assert(BindSamplerSlot(0, 1, nearest));
        assert(gpu.texture[0].min == 0x3bu);
        assert(gpu.texture[0].mag == (nearest ? SCE_GXM_TEXTURE_FILTER_POINT : SCE_GXM_TEXTURE_FILTER_LINEAR));
        assert(!strided_min_attempts);
    }
    // Uploading the next movie frame replaces the backing memory.
    ++tex.revision;
    entry.last_nearest = -1;
    InvalidateGxmTextureCacheId(1);
    fault.fail_sampler = true;
    assert(!BindSamplerSlot(0, 1, false));
    fault.fail_sampler = false;
    assert(BindSamplerSlot(0, 1, false));
    assert(gpu.texture[0].revision == tex.revision && !strided_min_attempts);
    mock_strided = nullptr;
}

#include "test_vita_screen_copy.h"

int main(int argc, char **argv) {
    assert(argc == 2);
    const string suite = argv[1];
    for (bool sdk : {false, true}) {
        force_sdk = sdk;
        if (suite == "draws") {
            covered.clear();
            register_variants();
            for (auto test : {combinations, monochrome, transitions, raster, shadows, spot_bounds, strided_sprites}) {
                reset();
                assert(MikuPan_InitShaders() == 0);
                test();
            }
            for (auto &p : programs) {
                string n = p.name;
                if ((n.find("mesh_") == 0 || n.find("shadow_") == 0) && !covered.count(n)) {
                    fprintf(stderr, "Uncovered shader %s\n", p.name);
                    return 1;
                }
            }
        }
        else if (suite == "parity") {
            reset();
            assert(MikuPan_InitShaders() == 0);
            fuzz_parflat();
            vertex_parity();
        }
        else if (suite == "programs") program_failures();
        else if (suite == "uniforms") uniform_failures();
        else if (suite == "effects") testEffects();
        else if (suite == "screen") screen::test();
        else return 2;
    }
    reset();
    if (suite == "screen") {
        printf("%u screen-copy draws with direct and SDK uniform uploads\n", thermal_draws);
        return 0;
    }
    if (suite == "effects") {
        printf("%u heat draws, %u postprocess draws, %u uploads, %u injected faults\n",
               thermal_draws, postDraws, thermal_uniforms, thermal_faults + postFaults);
        return 0;
    }
    printf("%u draws, %u components, %zu programs, %u injected faults\n", draws, checks, covered.size(), faults);
}
