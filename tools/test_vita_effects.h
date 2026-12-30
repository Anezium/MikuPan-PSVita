// Uses the production GXM program selection and the same mock driver as the mesh tests.
static unsigned thermal_draws, thermal_faults, thermal_uniforms;
static string special(int mode) {
    return mode == 2 ? "heat_deform_color_f" : "heat_particle_color_f";
}
static void setup_heat(int mode, int bw = 0) {
    g_target = MIKUPAN_GPU_TARGET_SCENE;
    g_target_has_depth = true;
    g_target_is_r8 = false;
    g_current_shader = HEAT_HAZE_SHADER;
    g_shader_override = -1;
    auto &v = g_vaos[1];
    v.used = true;
    v.pipeline_type = UV4_COLOUR4_POSITION4;
    v.num_buffers = 1;
    v.buffers[0] = 1;
    v.ibo = 2;
    g_bound_vao = 1;
    MikuPan_GPUSetRenderStateSprite3D();
    MikuPan_GPUSetDepthWrite(0);
    MikuPan_GPUSetDepthFunc(mode == 3 ? GL_LEQUAL : GL_ALWAYS);
    MikuPan_GPUSetBlendMode(1, mode == 3 ? MIKUPAN_GPU_BLEND_ADDITIVE : MIKUPAN_GPU_BLEND_NORMAL);
    MikuPan_GPUSetColorWriteMask(1, 1, 1, 1);
    g_uniforms.uFlags2[0] = bw;
    g_uniforms.uFlags2[1] = 0;
    g_uniforms.uFlags2[2] = 0;
    g_uniforms.uFlags2[3] = mode;
    for (unsigned i = 0; i < 4; i++) {
        g_uniforms.uFramebufferUvOffset[i] = (i + 1) * 0.0625f;
        g_uniforms.uFramebufferUvScale[i] = (i + 3) * 0.125f;
        g_uniforms.uFramebufferContentUvMax[i] = (i + 1) * 0.25f;
        g_uniforms.uRenderSize[i] = 67 + i;
    }
}
static void verify_heat(const string &expected, bool white = false) {
    GxmVsId vs = VS_COUNT;
    GxmFsId fs = FS_COUNT;
    VaoEntry *vao = nullptr;
    auto state = g_state;
    const auto flags = g_uniforms;
    assert(PrepareDrawCommon(&vs, &fs, &vao, nullptr, false, white));
    assert(!memcmp(&flags, &g_uniforms, sizeof(flags)));
    assert(vao == &g_vaos[1] && g_dc.vp == gpu.vs && g_dc.fp == gpu.fs);
    assert(vs == VS_SPRITE && gpu.fs->link == gpu.vs->program && string(gpu.vs->program->name) == "sprite_v");
    if (expected != kFsNames[fs])
        fprintf(stderr, "Expected %s got %s\n", expected.c_str(), kFsNames[fs]);
    assert(expected == kFsNames[fs] && expected == gpu.fs->program->name);
    assert(gpu.texture[0].id == g_bound_tex[0] && gpu.stream[0] == g_buffer_data[1]);
    assert(gpu.fs->blend.colorMask == state.color_mask);
    assert(gpu.write == (state.depth_write ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED));
    assert(gpu.depth == DepthFuncFromGL(state.depth_func));
    bool disable = expected == "heat_pair_f" || expected == "heat_deform_color_f" ||
        (expected == "heat_ghost_f" && flags.uFlags2[3] == 6 &&
         state.blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL && state.fixed_alpha < 0);
    if (disable || !state.blend_enabled) {
        assert(gpu.fs->blend.colorFunc == SCE_GXM_BLEND_FUNC_NONE);
        assert(gpu.fs->blend.alphaFunc == SCE_GXM_BLEND_FUNC_NONE);
    } else if (state.blend_mode_low == MIKUPAN_GPU_BLEND_ADDITIVE) {
        assert(gpu.fs->blend.colorSrc == SCE_GXM_BLEND_FACTOR_SRC_ALPHA);
        assert(gpu.fs->blend.colorDst == SCE_GXM_BLEND_FACTOR_ONE);
    } else if (state.blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL) {
        assert(gpu.fs->blend.colorSrc == SCE_GXM_BLEND_FACTOR_SRC_ALPHA);
        assert(gpu.fs->blend.colorDst == SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    }
    const auto &p = *gpu.fs->program;
    for (const auto &f : p.fields) {
        if (f.kind == 2) {
            assert(f.slot == 0);
            continue;
        }
        assert(f.kind == 1 && f.length == 1 && f.components == 4);
        const string n = f.name;
        const float rs[] = {float(g_target_w), float(g_target_h), 0, 0};
        const float f2[] = {float(flags.uFlags2[0]), float(flags.uFlags2[1]), float(flags.uFlags2[2]),
                            float(flags.uFlags2[3])};
        const float *ref = n == "uFlags2"                    ? f2
                           : n == "uRenderSize"              ? rs
                           : n == "uFramebufferUvOffset"     ? flags.uFramebufferUvOffset
                           : n == "uFramebufferUvScale"      ? flags.uFramebufferUvScale
                           : n == "uFramebufferContentUvMax" ? flags.uFramebufferContentUvMax
                                                             : nullptr;
        assert(ref && gpu.buf[1]);
        assert(!memcmp((const uint8_t *)gpu.buf[1] + 4 * f.slot, ref, 16));
        ++thermal_uniforms;
    }
    ++thermal_draws;
}
static void heat_sequences() {
    const string base = "heat_haze_f";
    reset();
    assert(!MikuPan_InitShaders());
    for (int repeat = 0; repeat < 3; repeat++) {
        ++g_frame_index;
        for (int mode : {2, 0, 1, 3, 4, 5, 0, 2, 2, 0, 5, -1, 6, 7, 2}) {
            for (int bw : {0, 1, 0}) {
                setup_heat(mode, bw);
                const string normal = (mode == 6 || mode == 7) ? "heat_ghost_f" :
                    (mode == 3 || mode == 2 || mode == 5) && !bw ? special(mode) : base;
                verify_heat(normal);
                g_bound_tex[0] = 2;
                g_uniforms.uFramebufferUvScale[1] = 0.22f + repeat;
                g_target_w = 672;
                g_target_h = 384;
                verify_heat(normal);
                g_target_w = 960;
                g_target_h = 544;
                g_bound_tex[0] = 1;
                verify_heat(normal);
            }
        }
        for (int mode : {6, 7}) {
            setup_heat(mode);
            g_shader_override = HEAT_HAZE_SHADER;
            verify_heat(base);
            setup_heat(mode);
            MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_ADDITIVE);
            verify_heat("heat_ghost_f");
        }
        for (int mode : {3, 2}) {
            setup_heat(mode);
            for (auto target :
                 {MIKUPAN_GPU_TARGET_MIRROR, MIKUPAN_GPU_TARGET_SCREEN_COPY, MIKUPAN_GPU_TARGET_WINDOW}) {
                g_target = target;
                verify_heat(base);
            }
            setup_heat(mode);
            g_target_is_r8 = true;
            verify_heat(base);
            setup_heat(mode);
            MikuPan_GPUSetDepthWrite(1);
            verify_heat(base);
            setup_heat(mode);
            MikuPan_GPUSetColorWriteMask(1, 0, 1, 1);
            verify_heat(base);
            setup_heat(mode);
            MikuPan_GPUSetBlendMode(0, MIKUPAN_GPU_BLEND_NORMAL);
            verify_heat(base);
            setup_heat(mode);
            MikuPan_GPUSetBlendMode(1, mode == 2 ? MIKUPAN_GPU_BLEND_ADDITIVE : MIKUPAN_GPU_BLEND_NORMAL);
            verify_heat(base);
            setup_heat(mode);
            g_state.fixed_alpha = .5f;
            verify_heat(base);
            setup_heat(mode);
            g_shader_override = HEAT_HAZE_SHADER;
            verify_heat(base);
            setup_heat(mode);
            assert(HeatProgram(VS_MESH_0x2, UV4_COLOUR4_POSITION4) == FS_HEAT_HAZE);
            assert(HeatProgram(VS_SPRITE, COLOUR4_POSITION4) == FS_HEAT_HAZE);
            setup_heat(mode);
            verify_heat(special(mode));
            setup_heat(mode);
            MikuPan_GPUSetDepthFunc(GL_LEQUAL);
            verify_heat(special(mode));
        }
    }
}
static void heat_failures() {
    const string base = "heat_haze_f";
    for (int mode : {2, 3}) {
        auto check = [&] {
            setup_heat(mode);
            verify_heat(base);
            fault = {};
            verify_heat(base);
            setup_heat(5 - mode);
            verify_heat(special(5 - mode));
            ++thermal_faults;
        };
        reset();
        fault.unloaded = special(mode);
        assert(!MikuPan_InitShaders());
        check();
        const auto *program = lookup(special(mode));
        assert(program);
        for (const auto &field : program->fields) {
            reset();
            fault.missing_in = special(mode);
            fault.missing = field.name;
            assert(!MikuPan_InitShaders());
            check();
        }
        reset();
        assert(!MikuPan_InitShaders());
        fault.patch = special(mode);
        check();
        for (int allocation : {1, 2}) {
            reset();
            assert(!MikuPan_InitShaders());
            fault.allocation = allocation;
            check();
        }
        reset();
        assert(!MikuPan_InitShaders());
        setup_heat(mode);
        fault.bind = 2;
        verify_heat(special(mode));
        assert(gpu.reserved[1]);
        fault = {};
        verify_heat(special(mode));
        assert(gpu.bound[1]);
        reset();
        assert(!MikuPan_InitShaders());
        setup_heat(mode);
        fault.bind = 2;
        fault.reserve = 2;
        GxmFsId fs;
        GxmVsId vs;
        VaoEntry *v;
        assert(!PrepareDrawCommon(&vs, &fs, &v));
        fault = {};
        verify_heat(base);
        ++thermal_faults;
        if (force_sdk) {
            reset();
            assert(!MikuPan_InitShaders());
            setup_heat(mode);
            fault.fail_write = true;
            assert(!PrepareDrawCommon(&vs, &fs, &v));
            fault = {};
            verify_heat(base);
            ++thermal_faults;
        }
    }
}

// Permit the discard-free path only for a complete in-bounds grid.
static void white_tests() {
    using Grid = OpaqueHeatGrid;
    alignas(16) static uint8_t ring7[Grid::vertex_bytes + Grid::indices * 2 + 64];
    static uint32_t vertices[Grid::vertices][12];
    static uint16_t indices[Grid::indices];
    constexpr uint32_t one = 0x3f800000u;
    const auto normal = special(2);
    const string stock = "heat_haze_f";
    const string opaque = "heat_pair_f";
    for (auto &vertex : vertices)
        for (auto &lane : vertex)
            lane = one;
    for (unsigned i = 0; i < Grid::indices; i++)
        indices[i] = i % Grid::vertices;
    auto setup = [] {
        setup_heat(2);
        g_buffer_data[1] = ring7;
        g_buffer_data[2] = ring7 + Grid::vertex_bytes;
        g_opaque_grid = {};
    };
    auto uploadV = [] {
        memcpy(ring7, vertices, sizeof(vertices));
        g_opaque_grid.uploaded(ring7, sizeof(vertices), vertices);
    };
    auto uploadI = [] {
        memcpy(ring7 + Grid::vertex_bytes, indices, sizeof(indices));
        g_opaque_grid.uploaded(ring7 + Grid::vertex_bytes, sizeof(indices), indices);
    };
    auto upload = [&] {
        uploadV();
        uploadI();
    };
    auto test = [] { return g_opaque_grid.matches(1, true, 4608, true, nullptr); };
    auto draw = [&](const string &name) {
        bool white = test();
        g_opaque_grid = {};
        verify_heat(name, white);
    };
    reset();
    assert(!MikuPan_InitShaders());
    setup();
    upload();
    assert(test());
    draw(opaque);
    assert(!test());
    draw(normal);
    setup();
    upload();
    assert(!g_opaque_grid.matches(1, false, 4608, true, nullptr));
    assert(!g_opaque_grid.matches(1, true, 4608, false, nullptr));
    assert(!g_opaque_grid.matches(1, true, 4608, true, vertices));
    assert(!g_opaque_grid.matches(0, true, 4608, true, nullptr));
    assert(!g_opaque_grid.matches(kMaxVaos, true, 4608, true, nullptr));
    for (int n : {-1, 0, 1, 1536, 4607, 4609})
        assert(!g_opaque_grid.matches(1, true, n, true, nullptr));
    for (int id : {1, 2}) {
        auto slot = g_buffer_data[id];
        g_buffer_data[id] = ring7 + 8;
        assert(!test());
        g_buffer_data[id] = slot;
        g_buffers[id].used = false;
        assert(!test());
        g_buffers[id].used = true;
    }
    assert(test());
    ++g_frame_index;
    assert(!test());
    draw(normal);
    for (unsigned ix : {0u, 137u, 824u}) {
        for (int k = 0; k < 12; k++) {
            for (uint32_t invalid : {0x7fc00000u, 0x7f800000u, 0xff800000u}) {
                vertices[ix][k] = invalid;
                upload();
                assert(!test());
                draw(normal);
            }
            if ((k >= 4 && k <= 7) || k == 11) {
                vertices[ix][k] = one - 1;
                upload();
                assert(!test());
                draw(normal);
            }
            vertices[ix][k] = one;
        }
    }
    for (unsigned pos : {0u, 1025u, 4607u}) {
        indices[pos] = 825;
        upload();
        assert(!test());
        draw(normal);
        indices[pos] = 0;
    }
    uploadI();
    uploadV();
    assert(!test());
    draw(normal);
    uploadV();
    g_opaque_grid.uploaded(nullptr, sizeof(indices), indices);
    assert(!test());
    draw(normal);
    uploadV();
    g_opaque_grid.uploaded(ring7 + Grid::vertex_bytes + 16, sizeof(indices), indices);
    assert(!test());
    draw(normal);
    upload();
    g_opaque_grid.uploaded(ring7 + 1, 2, indices);
    assert(!test());
    draw(normal);
    uploadV();
    ++g_frame_index;
    uploadI();
    assert(!test());
    draw(normal);
    setup();
    upload();
    MikuPan_GPUSetDepthFunc(GL_LEQUAL);
    draw(normal);
    setup();
    upload();
    MikuPan_GPUSetDepthWrite(1);
    draw(stock);
    setup();
    upload();
    g_uniforms.uFlags2[0] = 1;
    draw(stock);
    setup();
    upload();
    g_state.fixed_alpha = .5f;
    draw(stock);
    setup();
    upload();
    g_shader_override = HEAT_HAZE_SHADER;
    draw(stock);
    setup();
    upload();
    MikuPan_GPUSetBlendMode(0, MIKUPAN_GPU_BLEND_NORMAL);
    draw(stock);
    setup();
    upload();
    MikuPan_GPUSetBlendMode(1, MIKUPAN_GPU_BLEND_ADDITIVE);
    draw(stock);
    setup();
    upload();
    g_target = MIKUPAN_GPU_TARGET_WINDOW;
    draw(stock);
    for (int failure = 0; failure < 5; failure++) {
        reset();
        if (failure == 0)
            fault.unloaded = opaque;
        if (failure == 1) {
            fault.missing_in = opaque;
            fault.missing = "uTexture";
        }
        if (failure == 2) {
            fault.missing_in = opaque;
            fault.missing = "uRenderSize";
        }
        assert(!MikuPan_InitShaders());
        setup();
        upload();
        if (failure == 3)
            fault.patch = opaque;
        if (failure == 4)
            fault.allocation = 2;
        const bool zero_uni = (failure == 2 || failure == 4);
        draw(zero_uni ? opaque : (failure < 3 ? normal : stock));
        fault = {};
        setup();
        upload();
        draw(zero_uni ? opaque : normal);
        ++thermal_faults;
    }
}

// The two postprocess paths have independent guards and fallbacks.
static float windowVertices[4][12], fadeVertices[4][8];
static constexpr float nativeWindow[4][12] = {{0, 1, 0, 0, 1, 1, 1, 1, -1, -1, 0, 1},
                                              {1, 1, 0, 0, 1, 1, 1, 1, 1, -1, 0, 1},
                                              {0, 0, 0, 0, 1, 1, 1, 1, -1, 1, 0, 1},
                                              {1, 0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 1}};
static void setupPost(bool fade, int alpha = 24) {
    auto &v = g_vaos[1];
    g_current_shader = fade ? UNTEXTURED_COLOURED_SPRITE_SHADER : POSTPROCESS_SHADER;
    g_shader_override = -1;
    g_sampler_nearest_override = 0;
    g_scissor_enabled = 0;
    g_target = fade ? MIKUPAN_GPU_TARGET_SCENE : MIKUPAN_GPU_TARGET_WINDOW;
    g_target_has_depth = fade;
    g_target_is_r8 = false;
    g_target_w = 960;
    g_target_h = 544;
    g_viewport[0] = g_viewport[1] = 0;
    g_viewport[2] = 960;
    g_viewport[3] = 544;
    v.used = true;
    v.pipeline_type = fade ? COLOUR4_POSITION4 : UV4_COLOUR4_POSITION4;
    v.num_buffers = 1;
    v.buffers[0] = 1;
    v.ibo = 0;
    g_bound_vao = 1;
    g_bound_tex[0] = g_scene_color_id;
    auto &c = g_textures[g_scene_color_id];
    c.used = true;
    c.width = c.stride_px = 960;
    c.height = 544;
    c.is_tiled = true;
    c.is_depth = c.is_r8 = false;
    MikuPan_GPUSetRenderState2D();
    memcpy(windowVertices, nativeWindow, sizeof(windowVertices));
    for (unsigned i = 0; i < 4; i++) {
        auto &q = fadeVertices[i];
        q[0] = q[1] = q[2] = q[6] = 0;
        q[3] = alpha / 255.f;
        q[4] = i < 2 ? -1 : 1;
        q[5] = i % 2 ? -1 : 1;
        q[7] = 1;
    }
    g_buffer_data[1] = fade ? (void *)fadeVertices : (void *)windowVertices;
    g_buffers[1].size = fade ? sizeof(fadeVertices) : sizeof(windowVertices);
    auto &u = g_uniforms;
    u.uFlags2[0] = u.uFlags2[1] = u.uPadFlags[0] = 0;
    u.uParams0[2] = u.uParams0[3] = u.uParams1[2] = 1;
    for (int q = 0; q < 4; q++)
        u.uScreenNegative[q] = (q == 3) ? 1.f : 128.f / 255.f;
}

static unsigned postDraws, postFaults;
static void checkPost(const string &expected) {
    const auto flags = g_uniforms;
    GxmVsId vs = VS_COUNT;
    GxmFsId fs = FS_COUNT;
    VaoEntry *vao{};
    assert(PrepareDrawCommon(&vs, &fs, &vao));
    assert(!memcmp(&flags, &g_uniforms, sizeof(flags)));
    assert(vao == &g_vaos[1] && g_dc.vp == gpu.vs && g_dc.fp == gpu.fs);
    bool fade = g_current_shader == UNTEXTURED_COLOURED_SPRITE_SHADER;
    assert(vs == (fade ? VS_UNTEX : VS_SPRITE));
    assert(gpu.fs->link == gpu.vs->program &&
           string(gpu.vs->program->name) == (fade ? "untex_v" : "sprite_v"));
    if (expected != kFsNames[fs])
        fprintf(stderr, "post expected %s got %s\n", expected.c_str(), kFsNames[fs]);
    assert(expected == kFsNames[fs] && expected == gpu.fs->program->name);
    assert(gpu.stream[0] == g_buffer_data[1]);
    if (!fade)
        assert(gpu.texture[0].id == g_bound_tex[0]);
    assert(gpu.fs->blend.colorMask == g_state.color_mask);
    if (fade && g_state.blend_enabled && g_state.blend_mode_low == MIKUPAN_GPU_BLEND_NORMAL) {
        assert(gpu.fs->blend.colorSrc == SCE_GXM_BLEND_FACTOR_SRC_ALPHA);
        assert(gpu.fs->blend.colorDst == SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
        assert(gpu.fs->blend.alphaSrc == SCE_GXM_BLEND_FACTOR_ONE);
        assert(gpu.fs->blend.alphaDst == SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    } else if (!fade) {
        assert(gpu.fs->blend.colorFunc == SCE_GXM_BLEND_FUNC_NONE);
        assert(gpu.fs->blend.alphaFunc == SCE_GXM_BLEND_FUNC_NONE);
    }
    if (expected == "postprocess_negative_f" || expected == "untex_f") {
        assert(g_dc.fs_uniforms && g_dc.fs_uniforms == g_fs_uni[fs].gpu_copy);
        bool seen = false;
        for (const auto &f : gpu.fs->program->fields)
            if (f.kind == 1 && !strcmp(f.name, "uScreenNegative")) {
                assert(!memcmp((const uint8_t *)gpu.buf[1] + 4 * f.slot, g_uniforms.uScreenNegative, 16));
                seen = true;
            }
        assert(seen == (expected == "postprocess_negative_f"));
    } else if (expected == "postprocess_invert128_f" || expected == "untex_positive_f") {
        assert(!g_dc.fs_uniforms);
    }
    ++postDraws;
}
static void testPostGuards() {
    reset();
    assert(!MikuPan_InitShaders());
    const string fade = "untex_positive_f", old = "untex_f", neg = "postprocess_negative_f",
                 one = "postprocess_invert128_f";
    for (unsigned i = 0; i < 256; i++) {
        setupPost(true, i);
        checkPost(i && i < 255 ? fade : old);
        setupPost(false);
        checkPost(one);
        setupPost(false);
        g_uniforms.uScreenNegative[3] = float(1 + i) / 512;
        checkPost(neg);
    }
    for (bool black : {false, true}) {
        auto stock = black ? old : neg;
        setupPost(black);
        g_state.fixed_alpha = .5f;
        checkPost(stock);
        setupPost(black);
        g_state.cull_mode = 1;
        checkPost(stock);
        setupPost(black);
        g_state.fill_line = 1;
        checkPost(stock);
        setupPost(black);
        g_state.depth_write = 1;
        checkPost(stock);
        setupPost(black);
        g_state.depth_test = 1;
        checkPost(stock);
        setupPost(black);
        g_scissor_enabled = 1;
        checkPost(stock);
        setupPost(black);
        g_state.blend_enabled = 0;
        checkPost(stock);
        setupPost(black);
        g_state.blend_mode_low = MIKUPAN_GPU_BLEND_ADDITIVE;
        checkPost(stock);
        setupPost(black);
        g_buffers[1].size -= 4;
        checkPost(stock);
        setupPost(black);
        g_state.color_mask = 1;
        checkPost(stock);
        setupPost(black);
        g_target_is_r8 = true;
        checkPost(stock);
        setupPost(black);
        g_shader_override = g_current_shader;
        checkPost(stock);
        setupPost(black);
        g_target = MIKUPAN_GPU_TARGET_MIRROR;
        checkPost(stock);
    }
    for (unsigned i = 0; i < 4; i++) {
        for (unsigned j = 0; j < 8; j++) {
            setupPost(true);
            uint32_t q;
            memcpy(&q, &fadeVertices[i][j], 4);
            q ^= 1;
            memcpy(&fadeVertices[i][j], &q, 4);
            checkPost(old);
        }
        for (unsigned j = 0; j < 12; j++) {
            setupPost(false);
            windowVertices[i][j] += .000001f;
            checkPost(neg);
        }
        setupPost(false);
        ++g_viewport[i];
        checkPost(neg);
        setupPost(false);
        g_uniforms.uScreenNegative[i] -= .000001f;
        checkPost(neg);
    }
    setupPost(false);
    g_sampler_nearest_override = 1;
    checkPost(neg);
    setupPost(false);
    --g_textures[1].height;
    checkPost(neg);
    setupPost(false);
    --g_target_h;
    checkPost(neg);
    setupPost(false);
    g_bound_tex[0] = 2;
    checkPost(neg);
    setupPost(false);
    g_uniforms.uScreenNegative[3] = 0;
    checkPost("postprocess_fast_f");
    setupPost(false);
    g_uniforms.uParams0[2] = .99f;
    checkPost("postprocess_f");
    setupPost(false);
    g_uniforms.uFlags2[1] = 1;
    checkPost("postprocess_f");
    setupPost(false);
    g_uniforms.uPadFlags[0] = 1;
    checkPost("postprocess_f");
    setupPost(false);
    g_uniforms.uFlags2[0] = 1;
    checkPost("postprocess_f");
    for (bool black : {false, true})
        for (int kind = 0; kind < (black ? 2 : 3); kind++) {
            reset();
            const auto &candidate = black ? fade : one;
            const auto &stock = black ? old : neg;
            if (kind == 0)
                fault.unloaded = candidate;
            if (kind == 2) {
                fault.missing_in = candidate;
                fault.missing = "uTexture";
            }
            assert(!MikuPan_InitShaders());
            if (kind == 1)
                fault.patch = candidate;
            setupPost(black);
            checkPost(stock);
            fault = {};
            checkPost(stock);
            setupPost(!black);
            checkPost(black ? one : fade);
            ++postFaults;
        }
}

static void testEffects() {
    heat_sequences();
    heat_failures();
    white_tests();
    testPostGuards();
    // Flip the selected fragment program on the same context and buffer ring.

    reset();
    assert(!MikuPan_InitShaders());
    for (int i = 1; i <= 128; i++) {
        ++g_frame_index;
        setup_heat(2);
        verify_heat(special(2));
        setupPost(true, i);
        checkPost("untex_positive_f");
        setup_heat(3);
        verify_heat(special(3));
        setupPost(false);
        checkPost("postprocess_invert128_f");
        setupPost(false);
        g_uniforms.uScreenNegative[3] = .5f;
        checkPost("postprocess_negative_f");
        setup_heat(2, 1);
        verify_heat("heat_haze_f");
        setupPost(true, 0);
        checkPost("untex_f");
        setup_heat(3);
        verify_heat(special(3));
        setupPost(false);
        g_uniforms.uScreenNegative[3] = 0;
        checkPost("postprocess_fast_f");
        setupPost(true, i);
        checkPost("untex_positive_f");
        setup_heat(2);
        verify_heat(special(2));
        setupPost(false);
        g_uniforms.uFlags2[1] = 1;
        checkPost("postprocess_f");
    }
}
