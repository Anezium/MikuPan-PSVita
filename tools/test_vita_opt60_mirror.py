#!/usr/bin/env python3

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest


def between(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]


def function(text, begin):
    start = text.index(begin)
    return text[start:text.index(b"\n}", start) + 2] + b"\n"


def write_vn_harness(tmp, vn_impl):
    (tmp / "vn.inc").write_bytes(vn_impl)
    (tmp / "test_vn.cpp").write_bytes(br'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <thread>

#define __vita__ 1
using u_int = unsigned int;
using u_char = unsigned char;
using u_short = unsigned short;
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = float[4][4];
struct SgCOORDUNIT { sceVu0FMATRIX matrix; sceVu0FMATRIX lwmtx; };
struct PHEAD { u_int pWeightedList, pWeightedVertex, pWeightedNormal; };
struct ONELIST { int cn0, cn1, vIdx; };
struct VERTEXLIST { int list_num; ONELIST lists[1]; };
struct HeaderSection
{
    u_int VersionID;
    u_char MAPFLAG;
    u_char kind;
    u_short materials;
    int coordp;
    int matp;
    u_int phead;
    u_int blocks;
    u_int primitives[2];
};
constexpr int VUPROG_SG_SHADOW = 3;

static void *sgd_top_addr;
int disp_frame_counter;
static SgCOORDUNIT *lcp;
static PHEAD *lphead;
static int blocksm;
static sceVu0FVECTOR *vertex_buffer;
static sceVu0FVECTOR *normal_buffer;
static sceVu0FMATRIX work_matrix_0, work_matrix_1;
int mikupan_hidden_game_tick;
struct MikuPan_VitaSectionTimer { explicit MikuPan_VitaSectionTimer(int) {} };
constexpr int MIKUPAN_VITA_SECT_SV_CALC = 0;

alignas(16) static unsigned char weighted_storage_a[128];
alignas(16) static unsigned char weighted_storage_b[128];
alignas(16) static float weighted_vertices_a[8][4];
alignas(16) static float weighted_normals_a[8][4];
alignas(16) static float weighted_vertices_b[8][4];
alignas(16) static float weighted_normals_b[8][4];
alignas(16) static float weighted_vertices_large[8002][4];
alignas(16) static float weighted_normals_large[8002][4];
static PHEAD enemy_phead;
static u_int enemy_prim[4];
static HeaderSection enemy_model;

static void *MikuPan_GetHostPointer(u_int addr)
{
    switch (addr)
    {
        case 1: return weighted_storage_a;
        case 2: return weighted_vertices_a;
        case 3: return weighted_normals_a;
        case 11: return weighted_storage_b;
        case 12: return weighted_vertices_b;
        case 13: return weighted_normals_b;
        case 50: return weighted_vertices_large;
        case 51: return weighted_normals_large;
        default: return nullptr;
    }
}

static void *MikuPan_GetHostAddress(u_int addr)
{
    switch (addr)
    {
        case 30: return &enemy_phead;
        case 40: return enemy_prim;
        default: return nullptr;
    }
}

static u_int *GetTopProcUnitHeaderPtr(HeaderSection *hs, int index)
{
    return (u_int *)MikuPan_GetHostAddress(hs->primitives[index]);
}

static u_int *GetNextProcUnitHeaderPtr(const u_int *prim)
{
    return prim[0] != 0 ? (u_int *)((char *)prim + prim[0]) : nullptr;
}

static void load_matrix_0(sceVu0FMATRIX m) { std::memcpy(work_matrix_0, m, sizeof(work_matrix_0)); }
static void load_matrix_1(sceVu0FMATRIX m) { std::memcpy(work_matrix_1, m, sizeof(work_matrix_1)); }

static int skin_calls;
// In the concurrency test, pause inside the first private skinning call
// until the reader has scanned once. Later publication remains concurrent.
static std::atomic<int> scan_gate{0};
template<bool normals>
static inline void SgSkinCalcList(sceVu0FVECTOR *dst, const sceVu0FVECTOR *src,
                                  int count, const sceVu0FVECTOR *m0,
                                  const sceVu0FVECTOR *m1)
{
    ++skin_calls;
    if (scan_gate.load(std::memory_order_relaxed) == 1)
    {
        scan_gate.store(2, std::memory_order_release);
        while (scan_gate.load(std::memory_order_acquire) == 2)
            std::this_thread::yield();
    }
    for (int i = 0; i < count; ++i)
    {
        const float base = src[2 * i][0];
        dst[i][0] = m0[3][0] + base + (normals ? 1000.0f : 500.0f);
        dst[i][1] = m0[0][0] + base;
        dst[i][2] = m1[3][2] + base;
        dst[i][3] = 1.0f;
    }
}

#include "vn.inc"

static void setup_weighted_lists(unsigned char *storage)
{
    std::memset(storage, 0, 128);
    auto *positions = (VERTEXLIST *)storage;
    positions->list_num = 1;
    positions->lists[0].cn0 = 0;
    positions->lists[0].cn1 = 0;
    positions->lists[0].vIdx = 1;
    auto *normals = (VERTEXLIST *)(storage + sizeof(VERTEXLIST));
    normals->list_num = 1;
    normals->lists[0].cn0 = 0;
    normals->lists[0].cn1 = 0;
    normals->lists[0].vIdx = 1;
}

static void fill_matrix(sceVu0FMATRIX m, float base)
{
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            m[y][x] = base + (float)(y * 4 + x) * 0.25f;
}

static void set_weighted_bones(unsigned char *storage, int bone)
{
    auto *positions = (VERTEXLIST *)storage;
    positions->lists[0].cn0 = bone;
    positions->lists[0].cn1 = bone;
    auto *normals = (VERTEXLIST *)(storage + sizeof(VERTEXLIST));
    normals->lists[0].cn0 = bone;
    normals->lists[0].cn1 = bone;
}

int main()
{
    alignas(16) static SgCOORDUNIT coords[8] = {};
    alignas(16) static float vertices[8][4] = {};
    alignas(16) static float normals[8][4] = {};
    static PHEAD phead_a = {1, 2, 3};
    static PHEAD phead_b = {11, 12, 13};
    static u_int prim_a[4] = {};
    static u_int prim_b[4] = {};
    int first_model = 0, second_model = 0;
    lcp = coords;
    blocksm = 1;
    vertex_buffer = vertices;
    normal_buffer = normals;
    prim_a[3] = 1;
    prim_b[3] = 1;
    setup_weighted_lists(weighted_storage_a);
    setup_weighted_lists(weighted_storage_b);
    weighted_vertices_a[0][0] = 10.0f;
    weighted_normals_a[0][0] = 110.0f;
    weighted_vertices_b[0][0] = 20.0f;
    weighted_normals_b[0][0] = 120.0f;
    coords[0].lwmtx[0][0] = 3.0f;
    coords[0].lwmtx[3][0] = 7.0f;
    coords[0].lwmtx[3][2] = 5.0f;
    disp_frame_counter = 10;

    const unsigned rigid_epoch = MikuPan_SgGetRigidPoseEpoch();
    MikuPan_SgBumpRigidPoseEpoch();
    assert(MikuPan_SgGetRigidPoseEpoch() == rigid_epoch + 1);

    lphead = &phead_a;
    sgd_top_addr = &first_model;
    CalcVertexBuffer(prim_a);
    assert(skin_calls == 2);
    const unsigned gen_a = MikuPan_SgGetVnSkinGeneration(&first_model);
    assert(gen_a != 0);
    const float vertex_a = vertex_buffer[0][0];
    const float normal_a = normal_buffer[0][0];

    CalcVertexBuffer(prim_a);
    assert(skin_calls == 2);
    assert(MikuPan_SgGetVnSkinGeneration(&first_model) == gen_a);

    lphead = &phead_b;
    sgd_top_addr = &second_model;
    CalcVertexBuffer(prim_b);
    assert(skin_calls == 4);
    const unsigned gen_b = MikuPan_SgGetVnSkinGeneration(&second_model);
    assert(gen_b != 0 && gen_b != gen_a);
    const float vertex_b = vertex_buffer[0][0];
    const float normal_b = normal_buffer[0][0];
    assert(vertex_a != vertex_b && normal_a != normal_b);

    // Model A -> model B -> model A on one frame must not skin A again.
    lphead = &phead_a;
    sgd_top_addr = &first_model;
    CalcVertexBuffer(prim_a);
    assert(skin_calls == 4);
    assert(MikuPan_SgGetVnSkinGeneration(&first_model) == gen_a);
    assert(vertex_buffer[0][0] == vertex_b);
    assert(normal_buffer[0][0] == normal_b);

    // Returning to the RAM owner cancels the pending A materialization.
    lphead = &phead_b;
    sgd_top_addr = &second_model;
    CalcVertexBuffer(prim_b);
    MikuPan_SgEnsureVnMaterialized();
    assert(skin_calls == 4 && vertex_buffer[0][0] == vertex_b);
    lphead = &phead_a;
    sgd_top_addr = &first_model;
    CalcVertexBuffer(prim_a);

    // The deferred pose materializes bit-exactly only when a consumer needs RAM.
    const u_int saved_weighted_list = phead_a.pWeightedList;
    const u_int saved_weighted_vertex = phead_a.pWeightedVertex;
    const u_int saved_weighted_normal = phead_a.pWeightedNormal;
    phead_a.pWeightedList = 11;
    phead_a.pWeightedVertex = 12;
    phead_a.pWeightedNormal = 13;
    MikuPan_SgEnsureVnMaterialized();
    assert(skin_calls == 6);
    assert(vertex_buffer[0][0] == vertex_a);
    assert(normal_buffer[0][0] == normal_a);
    phead_a.pWeightedList = saved_weighted_list;
    phead_a.pWeightedVertex = saved_weighted_vertex;
    phead_a.pWeightedNormal = saved_weighted_normal;
    CalcVertexBuffer(prim_a);
    assert(skin_calls == 6);

    // B is still certified and can defer even while A owns RAM.
    lphead = &phead_b;
    sgd_top_addr = &second_model;
    CalcVertexBuffer(prim_b);
    assert(skin_calls == 6);
    assert(MikuPan_SgGetVnSkinGeneration(&second_model) == gen_b);
    assert(vertex_buffer[0][0] == vertex_a);
    MikuPan_SgEnsureVnMaterialized();
    assert(skin_calls == 8);
    assert(vertex_buffer[0][0] == vertex_b);
    assert(normal_buffer[0][0] == normal_b);

    // A changed skeleton does not match the bit-exact snapshot and skins anew.
    coords[0].lwmtx[3][0] = 8.0f;
    lphead = &phead_a;
    sgd_top_addr = &first_model;
    CalcVertexBuffer(prim_a);
    assert(skin_calls == 10);
    const unsigned gen_a2 = MikuPan_SgGetVnSkinGeneration(&first_model);
    assert(gen_a2 != 0 && gen_a2 != gen_a);
    CalcVertexBuffer(prim_a);
    assert(skin_calls == 10);

    // Invalidating the RAM owner does not erase the same-frame GPU pose proof.
    MikuPan_SgInvalidateVnBuffer();
    assert(MikuPan_SgGetVnSkinGeneration(&first_model) == gen_a2);

    mikupan_hidden_game_tick = 1;
    CalcVertexBuffer(prim_a);
    assert(skin_calls == 10);
    assert(MikuPan_SgGetVnSkinGeneration(&first_model) == 0);
    mikupan_hidden_game_tick = 0;

    ++disp_frame_counter;
    CalcVertexBuffer(prim_a);
    assert(skin_calls == 12);

    // A large pgirlbase-style snapshot certifies every smaller sub-object using
    // the same coordinate array. Seven distinct block counts would exhaust the
    // old exact-match four-slot pool; sharing one larger snapshot must not.
    ++disp_frame_counter;
    MikuPan_SgInvalidateVnBuffer();
    setup_weighted_lists(weighted_storage_a);
    for (int bone = 0; bone < 8; ++bone)
        fill_matrix(coords[bone].lwmtx, 1.0f + (float)bone * 20.0f);
    static PHEAD share_phead[7];
    static u_int share_prim[7][4];
    static int share_model[7];
    const int share_blocks[7] = {7, 6, 5, 4, 3, 2, 1};
    for (int i = 0; i < 7; ++i)
    {
        share_phead[i].pWeightedList = 1;
        share_phead[i].pWeightedVertex = 2;
        share_phead[i].pWeightedNormal = 3;
        share_prim[i][3] = 1;
        lphead = &share_phead[i];
        blocksm = share_blocks[i];
        sgd_top_addr = &share_model[i];
        const int before = skin_calls;
        CalcVertexBuffer(share_prim[i]);
        assert(skin_calls == before + 2);
        assert(MikuPan_SgGetVnSkinGeneration(&share_model[i]) != 0);
    }
    for (int i = 0; i < 7; ++i)
    {
        lphead = &share_phead[i];
        blocksm = share_blocks[i];
        sgd_top_addr = &share_model[i];
        const int before = skin_calls;
        CalcVertexBuffer(share_prim[i]);
        CalcVertexBuffer(share_prim[i]);
        assert(skin_calls == before);
    }

    // Reverse order: a smaller snapshot stored first must not falsely certify a
    // larger model. The large model's deferred materialization must read bone 4
    // from its own complete snapshot.
    ++disp_frame_counter;
    MikuPan_SgInvalidateVnBuffer();
    setup_weighted_lists(weighted_storage_a);
    weighted_vertices_a[0][0] = 30.0f;
    for (int bone = 0; bone < 8; ++bone)
        fill_matrix(coords[bone].lwmtx, 100.0f + (float)bone * 30.0f);
    coords[4].lwmtx[3][0] = 444.0f;
    static PHEAD small_phead = {1, 2, 3};
    static PHEAD large_phead = {1, 2, 3};
    static u_int small_prim[4] = {};
    static u_int large_prim[4] = {};
    static int small_model = 0, large_model = 0;
    small_prim[3] = 1;
    large_prim[3] = 1;
    lphead = &small_phead;
    blocksm = 4;
    sgd_top_addr = &small_model;
    CalcVertexBuffer(small_prim);
    const int before_reverse = skin_calls;
    set_weighted_bones(weighted_storage_a, 4);
    lphead = &large_phead;
    blocksm = 5;
    sgd_top_addr = &large_model;
    CalcVertexBuffer(large_prim);
    assert(skin_calls == before_reverse + 2);
    MikuPan_SgInvalidateVnBuffer();
    const int before_defer = skin_calls;
    CalcVertexBuffer(large_prim);
    assert(skin_calls == before_defer);
    MikuPan_SgEnsureVnMaterialized();
    assert(skin_calls == before_defer + 2);
    assert(vertex_buffer[0][0] == 444.0f + 30.0f + 500.0f);

    // Enemy async staging: hit, ordinary miss, frame mismatch, bone mutation,
    // weighted-pointer mismatch and over-capacity rejection all fall back to
    // the synchronous path without touching the staging result.
    ++disp_frame_counter;
    MikuPan_SgInvalidateVnBuffer();
    setup_weighted_lists(weighted_storage_a);
    set_weighted_bones(weighted_storage_a, 0);
    weighted_vertices_a[0][0] = 50.0f;
    weighted_normals_a[0][0] = 150.0f;
    for (int bone = 0; bone < 8; ++bone)
        fill_matrix(coords[bone].lwmtx, 200.0f + (float)bone * 10.0f);
    coords[0].lwmtx[3][0] = 71.0f;
    coords[0].lwmtx[3][2] = 17.0f;
    enemy_phead.pWeightedList = 1;
    enemy_phead.pWeightedVertex = 2;
    enemy_phead.pWeightedNormal = 3;
    std::memset(enemy_prim, 0, sizeof(enemy_prim));
    enemy_prim[0] = 16;
    enemy_prim[1] = VUPROG_SG_SHADOW;
    enemy_prim[3] = 1;
    std::memset(&enemy_model, 0, sizeof(enemy_model));
    enemy_model.kind = 0;
    enemy_model.blocks = 2;
    enemy_model.phead = 30;
    enemy_model.primitives[1] = 40;
    lphead = &enemy_phead;
    blocksm = 2;
    sgd_top_addr = &enemy_model;

    MikuPan_SgResetAsyncEnemyWeightedSkin();
    int before = skin_calls;
    MikuPan_SgPrepAsyncEnemyWeightedSkin(&enemy_model, coords, disp_frame_counter);
    assert(skin_calls == before + 2);
    before = skin_calls;
    CalcVertexBuffer(enemy_prim);
    assert(skin_calls == before);
    assert(vertex_buffer[0][0] == 71.0f + 50.0f + 500.0f);
    assert(normal_buffer[0][0] == 71.0f + 150.0f + 1000.0f);
    assert(std::memcmp(work_matrix_0, coords[0].lwmtx, sizeof(sceVu0FMATRIX)) == 0);
    assert(std::memcmp(work_matrix_1, coords[0].lwmtx, sizeof(sceVu0FMATRIX)) == 0);
    assert(MikuPan_SgGetVnSkinGeneration(&enemy_model) != 0);

    // No prepared entry: normal synchronous skinning.
    ++disp_frame_counter;
    MikuPan_SgInvalidateVnBuffer();
    MikuPan_SgResetAsyncEnemyWeightedSkin();
    before = skin_calls;
    CalcVertexBuffer(enemy_prim);
    assert(skin_calls == before + 2);

    // A staging frame from the previous frame is ignored.
    MikuPan_SgResetAsyncEnemyWeightedSkin();
    MikuPan_SgPrepAsyncEnemyWeightedSkin(&enemy_model, coords, disp_frame_counter);
    ++disp_frame_counter;
    MikuPan_SgInvalidateVnBuffer();
    before = skin_calls;
    CalcVertexBuffer(enemy_prim);
    assert(skin_calls == before + 2);

    // A two-block model has one coordinate. Mutate its last live bone.
    MikuPan_SgResetAsyncEnemyWeightedSkin();
    MikuPan_SgPrepAsyncEnemyWeightedSkin(&enemy_model, coords, disp_frame_counter);
    coords[0].lwmtx[2][1] += 0.5f;
    before = skin_calls;
    CalcVertexBuffer(enemy_prim);
    assert(skin_calls == before + 2);

    // A weighted-pointer mutation is a miss, but the fallback remains valid.
    MikuPan_SgResetAsyncEnemyWeightedSkin();
    MikuPan_SgPrepAsyncEnemyWeightedSkin(&enemy_model, coords, disp_frame_counter);
    enemy_phead.pWeightedVertex = 12;
    before = skin_calls;
    CalcVertexBuffer(enemy_prim);
    assert(skin_calls == before + 2);
    enemy_phead.pWeightedVertex = 2;

    // More than the 4000-vertex private staging capacity is rejected before any
    // worker skinning or staging-slot publication.
    auto *overflow_positions = (VERTEXLIST *)weighted_storage_a;
    overflow_positions->lists[0].vIdx = 4001;
    MikuPan_SgResetAsyncEnemyWeightedSkin();
    before = skin_calls;
    MikuPan_SgPrepAsyncEnemyWeightedSkin(&enemy_model, coords, disp_frame_counter);
    assert(skin_calls == before);
    overflow_positions->lists[0].vIdx = 1;
    MikuPan_SgResetAsyncEnemyWeightedSkin();

    // Publishable entries may become visible while Core 0 is skinning an
    // unrelated player mesh. Scanning with a non-matching primitive must be
    // race-free even while the worker is still populating private staging.
    auto *large_positions = (VERTEXLIST *)weighted_storage_a;
    auto *large_normals = (VERTEXLIST *)(weighted_storage_a + sizeof(VERTEXLIST));
    large_positions->lists[0].vIdx = 4000;
    large_normals->lists[0].vIdx = 4000;
    enemy_phead.pWeightedVertex = 50;
    enemy_phead.pWeightedNormal = 51;
    static u_int scan_prim[4] = {};
    scan_prim[3] = 1;
    for (int cycle = 0; cycle < 24; ++cycle)
    {
        MikuPan_SgResetAsyncEnemyWeightedSkin();
        std::atomic<bool> done{false};
        scan_gate.store(1, std::memory_order_relaxed);
        std::thread worker([&]() {
            MikuPan_SgPrepAsyncEnemyWeightedSkin(&enemy_model, coords, disp_frame_counter);
            done.store(true, std::memory_order_release);
        });
        while (scan_gate.load(std::memory_order_acquire) != 2)
        {
            assert(!done.load(std::memory_order_acquire));
            std::this_thread::yield();
        }
        unsigned scans = 0;
        while (!done.load(std::memory_order_acquire))
        {
            SgEnemyAsyncSkinConsume(scan_prim);
            if (++scans == 1)
                scan_gate.store(0, std::memory_order_release);
        }
        worker.join();
        assert(scans != 0);
        assert(__atomic_load_n(&g_enemy_async_entry_count, __ATOMIC_ACQUIRE) == 1);
    }
    large_positions->lists[0].vIdx = 1;
    large_normals->lists[0].vIdx = 1;
    enemy_phead.pWeightedVertex = 2;
    enemy_phead.pWeightedNormal = 3;
    MikuPan_SgResetAsyncEnemyWeightedSkin();

    std::free(g_vn_owner_lwmtx);
    return 0;
}
''')


def write_pose_harness(tmp, cache_prefix, pose_impl, fast_impl, preset_impl):
    (tmp / "preset.inc").write_bytes(preset_impl)
    (tmp / "cache.inc").write_bytes(cache_prefix)
    (tmp / "pose.inc").write_bytes(pose_impl)
    (tmp / "fast.inc").write_bytes(fast_impl)
    (tmp / "test_pose.cpp").write_bytes(br'''
#include <cstdint>

#define MIKUPAN_VITA_INDEX_ACTORS 1
#include "cache.inc"

int disp_frame_counter;
void *sgd_top_addr;
int mikupan_hidden_game_tick;
static int shadow_pass;
static int receiver_pass;
static int normals_pass;
static int wireframe_pass;
static unsigned int test_weighted_generation;
static unsigned int test_rigid_epoch;
static int test_skin_mode;
static int test_weighted_copy_cpu;
struct VUVN_PRIM { unsigned int vnum, vtype; };

#define GET_MESH_TYPE(mesh) ((int)((const unsigned char *)(mesh))[13])
static int MikuPan_CanUseMeshCacheForCurrentPass(void) { return 1; }
static int MikuPan_IsShadowPassActive(void) { return shadow_pass; }
static int MikuPan_IsShadowReceiverPassActive(void) { return receiver_pass; }
static void MikuPan_ShadowDebugRecordReceiverDraw(int, int) {}
static int MikuPan_IsNormalsRendering(void) { return normals_pass; }
static int MikuPan_IsWireframeRendering(void) { return wireframe_pass; }
static int MikuPan_CurrentPassCacheKind(void) { return 0; }
unsigned int MikuPan_SgGetVnSkinGeneration(const void *) { return test_weighted_generation; }
unsigned int MikuPan_SgGetRigidPoseEpoch(void) { return test_rigid_epoch; }
int MikuPan_SgPostVtypeUsesWeightedCopy(int, int) { return test_weighted_copy_cpu; }
int MikuPan_SkinMode(void) { return test_skin_mode; }

#include "pose.inc"
#include "fast.inc"

#define MIKUPAN_PERF_SCOPE(...)
#define MIKUPAN_VITA_SECT_MESH_3D 0
constexpr int PERF_SECT_MESH_0x32 = 1, PERF_SECT_MESH_0x12 = 2, PERF_SECT_MESH_0x10 = 3;
constexpr int MESH_0x12_SHADER = 12, GL_TRIANGLES = 4, GL_UNSIGNED_INT = 5;
struct SGDPROCUNITHEADER {
    int pNext, pad[2];
    struct { struct { unsigned char TEX, type; } MeshType; } VUMeshDesc;
};
struct SGDPROCUNITDATA { struct { int sOffsetToST, sOffsetToPrim; } VUMeshData_Preset; };
using sceGsTex0 = unsigned;
using SGDVUMESHSTDATA = unsigned;
using _SGDVUMESHCOLORDATA = unsigned;
using Uint64 = uint64_t;
struct MikuPan_VitaSectionLeafScope { explicit MikuPan_VitaSectionLeafScope(int) {} };
static bool transparent, visible = true;
static bool MikuPan_IsMesh0x12Rendering() { return visible; }
static bool MikuPan_IsMesh0x10Rendering() { return visible; }
static bool MikuPan_IsMesh0x32Rendering() { return visible; }
static bool MikuPan_ShouldSkipFullyTransparentMaterialMesh() { return transparent; }
static const void *prepared;
static int prepares, hits, draws, lookups;
static bool MikuPan_PrepareMeshDraw(int shader, const void *slot)
{
    assert(shader == MESH_0x12_SHADER);
    ++prepares;
    prepared = slot;
    return !mikupan_hidden_game_tick;
}
static void MikuPan_BindVAO(unsigned vao) { MikuPan_GPUBindVertexArray(vao); }
static void MikuPan_PerfMeshCacheHit() { ++hits; }
static void MikuPan_PerfDrawCall() { ++draws; }
static void MikuPan_TimedDrawElements(int mode, int n, int type, const void *data)
{
    assert(mode == GL_TRIANGLES && n == 3 && type == GL_UNSIGNED_INT && !data);
}
static MikuPan_MeshCacheEntry *run;
static int TryRoomRun(SGDPROCUNITHEADER *, SGDPROCUNITHEADER *, int, MikuPan_PipelineType,
                      bool, bool *, MikuPan_MeshCacheEntry **out)
{
    *out = run;
    return 2;
}
#define MikuPan_GetPipelineInfo(type) (++lookups, MikuPan_GetPipelineInfo(type))
#include "preset.inc"
#undef MikuPan_GetPipelineInfo

int main()
{
    MikuPan_MeshCache_Init();
    auto *e = insert(0);
    assert(e != nullptr);
    assert(e->pose_skin_gen == 0 && e->pose_frame == 0 && e->pose_sgd == nullptr);

    assert(MikuPan_MeshCache_AllocateIndexedActor(e, 12, 2, 1) != nullptr);
    e->pose_skin_gen = 9;
    e->pose_frame = 4;
    e->pose_sgd = owners;
    MikuPan_MeshCache_ReleaseIndexedActor(e);
    assert(e->pose_skin_gen == 0 && e->pose_frame == 0 && e->pose_sgd == nullptr);

    e->pose_skin_gen = 9;
    e->pose_frame = 4;
    e->pose_sgd = owners;
    MikuPan_MeshCache_RefreshLighting(owners);
    assert(e->pose_skin_gen == 0 && e->pose_frame == 0 && e->pose_sgd == nullptr);
    assert(e->rebuild != 0);
    MikuPan_MeshCache_Flush();

    e = insert(0);
    assert(e != nullptr);
    int model = 0;
    disp_frame_counter = 33;
    sgd_top_addr = &model;
    e->index_count = 3;
    MikuPan_PublishPoseReuse(e, 55);
    assert(MikuPan_PoseReuseMatches(e, 55));
    assert(!MikuPan_PoseReuseMatches(e, 0));
    assert(!MikuPan_PoseReuseMatches(e, 56));
    ++disp_frame_counter;
    assert(!MikuPan_PoseReuseMatches(e, 55));
    --disp_frame_counter;
    int other_model = 0;
    sgd_top_addr = &other_model;
    assert(!MikuPan_PoseReuseMatches(e, 55));
    sgd_top_addr = &model;
    e->index_count = 0;
    assert(!MikuPan_PoseReuseMatches(e, 55));
    e->index_count = 3;
    MikuPan_ClearPoseReuse(e);
    assert(!MikuPan_PoseReuseMatches(e, 55));
    assert(e->pose_skin_gen == 0 && e->pose_frame == 0 && e->pose_sgd == nullptr);

    // Rigid 0x2 query: the same frame, owner, VAO and epoch must all match.
    alignas(16) static unsigned char rigid_mesh[32] = {};
    static unsigned int rigid_vuvn[4] = {};
    rigid_mesh[13] = 0x2;
    rigid_vuvn[2] = 1;
    rigid_vuvn[3] = 0;
    auto *rigid_entry = MikuPan_MeshCache_Insert(
        rigid_mesh, sgd_top_addr, POSITION4_NORMAL4_UV2, 0);
    assert(rigid_entry != nullptr && rigid_entry->vao != 0);
    rigid_entry->index_count = 3;
    test_rigid_epoch = 70;
    MikuPan_PublishPoseReuse(rigid_entry, test_rigid_epoch);
    assert(MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 0));
    ++test_rigid_epoch;
    assert(!MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 0));
    --test_rigid_epoch;
    assert(MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 0));
    shadow_pass = 1;
    assert(!MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 0));
    shadow_pass = 0;
    receiver_pass = 1;
    assert(!MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 0));
    receiver_pass = 0;
    mikupan_hidden_game_tick = 1;
    assert(!MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 0));
    mikupan_hidden_game_tick = 0;

    // Weighted post-pass reuse remains epoch/generation exact.
    rigid_mesh[13] = 0xA;
    rigid_vuvn[3] = 4;
    test_weighted_copy_cpu = 1;
    test_weighted_generation = 91;
    MikuPan_PublishPoseReuse(rigid_entry, test_weighted_generation);
    assert(MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 1));
    ++test_weighted_generation;
    assert(!MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 1));
    --test_weighted_generation;

    // Both post mesh encodings and every weighted-copy vtype query the same
    // same-frame VN generation. A skinned draw, an unknown mesh type, or a
    // packet outside both certified classes is rejected.
    for (int mesh_type : {0xA, 0x2})
    {
        rigid_mesh[13] = (unsigned char)mesh_type;
        for (int vtype : {2, 3, 4})
        {
            rigid_vuvn[3] = (unsigned int)vtype;
            assert(MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 1));
        }
    }
    rigid_mesh[13] = 0x12;
    assert(!MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 1));
    rigid_mesh[13] = 0xA;
    // MikuPan_SkinMode() still reflects the previous packet before SetVUVNDataPost
    // runs SkinReset(); current-packet GPU eligibility is gated by the helpers.
    test_skin_mode = 1;
    assert(MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 1));
    test_skin_mode = 0;
    test_weighted_copy_cpu = 0;
    assert(!MikuPan_MeshPoseReuseQuery(rigid_vuvn, rigid_mesh, 1));

    // A changed prefix keeps an animated stream unhashed across rechecks.
    // A matching prefix with a changed tail must upload before deduping.
    unsigned char bytes[64] = {};
    auto send = [&] {
        MikuPan_MeshCache_StreamVbo(rigid_entry, 0, sizeof(bytes), bytes);
        assert(TestBufferMatches(rigid_entry->vbo[0], sizeof(bytes), bytes));
    };
    const unsigned before = writes;
    const int warmup = MIKUPAN_MESHCACHE_HOT_STREAK + 1;
    const int frames = warmup + 2 * MIKUPAN_MESHCACHE_HOT_RECHECK;
    for (int i = 0; i < frames; ++i)
    {
        ++bytes[0];
        send();
        if (i >= warmup) assert(!rigid_entry->stream_valid[0]);
    }
    assert(rigid_entry->stream_unhashed[0] == MIKUPAN_MESHCACHE_HOT_RECHECK);
    ++bytes[63];
    send();
    assert(rigid_entry->stream_valid[0] && writes == before + frames + 1);
    send();
    assert(!rigid_entry->stream_change_streak[0] && writes == before + frames + 1);

    // TryRoomRun fast cache: hit, material-crossing refusal, structure-epoch
    // invalidation and refresh-pending suppression.
    int remaining = 1;
    auto *fast_entry = insert(1);
    assert(fast_entry != nullptr && fast_entry->vao != 0);
    fast_entry->index_count = 3;
    sgd_top_addr = owners;
    assert(MikuPan_PresetFastCacheEligible(1, &remaining));
    // All of these aligned packets used to land in the same slot.
    bool used[512] = {};
    int distinct = 0;
    for (uintptr_t address = 0x10000; address < 0x20000; address += 512)
    {
        const unsigned slot = MikuPan_PresetFastCacheIndex((const void *)address, 0);
        assert(slot < 512);
        if (!used[slot]) ++distinct;
        used[slot] = true;
    }
    assert(distinct >= 100);
    // Run the real preset draw through TryRoomRun, then replay each slot
    // without consulting the pipeline or fetching either stride again.
    struct Packet { SGDPROCUNITHEADER head; SGDPROCUNITDATA data; int pad[24]; };
    Packet packet = {};
    run = fast_entry;
    packet.head.VUMeshDesc.MeshType.TEX = 1;
    packet.data.VUMeshData_Preset.sOffsetToST = 1;
    for (bool textured : {true, false})
    {
        packet.head.VUMeshDesc.MeshType.type = textured ? 0x32 : 0x12;
        packet.data.VUMeshData_Preset.sOffsetToPrim = textured ? 18 : 8;
        const void *slot = textured ? (unsigned char *)&packet.data + 0x28 : nullptr;
        remaining = prepares = hits = draws = lookups = 0;
        MikuPan_RenderPresetNode(nullptr, &packet.head, &remaining);
        auto *fast = MikuPan_PresetFastCacheHit(&packet.head, 0);
        assert(fast && fast->entry == run && fast->texture_slot == slot);
        assert(remaining == 2 && prepares == 1 && prepared == slot && lookups == 1);
        const auto old_used = run->last_used;
        remaining = 0;
        prepared = &packet;
        MikuPan_RenderPresetNode(nullptr, &packet.head, &remaining);
        assert(remaining == 2 && prepares == 2 && prepared == slot && lookups == 1);
        assert(run->last_used > old_used && bound == run->vao && hits == 1 && draws == 1);
        MikuPan_RenderPresetNode(nullptr, &packet.head, &remaining);
        assert(remaining == 1 && prepares == 2);
        remaining = 0;
        transparent = true;
        MikuPan_RenderPresetNode(nullptr, &packet.head, &remaining);
        transparent = false;
        visible = false;
        MikuPan_RenderPresetNode(nullptr, &packet.head, &remaining);
        visible = true;
        assert(!remaining && prepares == 2 && lookups == 1);
        mikupan_hidden_game_tick = 1;
        MikuPan_RenderPresetNode(nullptr, &packet.head, &remaining);
        mikupan_hidden_game_tick = 0;
        assert(remaining == 2 && prepares == 3 && hits == 2 && draws == 1 && lookups == 1);
        MikuPan_MeshCache_Flush();
        assert(!MikuPan_PresetFastCacheHit(&packet.head, 0));
        run = fast_entry = insert(1);
        assert(run);
        run->index_count = 3;
    }
    MikuPan_PresetFastCacheStore(keys + 2, 0, fast_entry, nullptr, 0, true);
    assert(MikuPan_PresetFastCacheHit(keys + 2, 0) == nullptr);
    normals_pass = 1;
    assert(!MikuPan_PresetFastCacheEligible(1, &remaining));
    normals_pass = 0;
    wireframe_pass = 1;
    assert(!MikuPan_PresetFastCacheEligible(1, &remaining));
    wireframe_pass = 0;

    MikuPan_PresetFastCacheStore(keys + 1, 0, fast_entry, nullptr, 0, false);
    assert(MikuPan_PresetFastCacheHit(keys + 1, 0) != nullptr);
    MikuPan_MeshCache_RefreshLighting(owners);
    assert(MikuPan_MeshCache_HasRefreshPending());
    assert(!MikuPan_PresetFastCacheEligible(1, &remaining));
    MikuPan_MeshCache_Flush();
    return 0;
}
''')


def write_helper_harness(tmp, helper_impl):
    (tmp / "helper.inc").write_bytes(helper_impl)
    (tmp / "test_helper.cpp").write_bytes(br'''
#include <cassert>
#include <cstddef>
#include <initializer_list>

#define __vita__ 1
using u_int = unsigned int;
struct PHEAD { u_int pWeightedList, pWeightedVertex, pWeightedNormal; };
static PHEAD *lphead;
static int realtime_scene_flg;
static int g_gpu_skin_enabled;
static int g_gpu_skin_max_bones;
static int g_skin_palette_bones;
static int shadow_pass;
static int receiver_pass;
static int mirror_pass;
static int MikuPan_IsShadowPassActive(void) { return shadow_pass; }
static int MikuPan_IsShadowReceiverPassActive(void) { return receiver_pass; }
static void MikuPan_ShadowDebugRecordReceiverDraw(int, int) {}
static int MikuPan_IsMirrorReflectionPass(void) { return mirror_pass; }

#include "helper.inc"

int main()
{
    static PHEAD phead = {};
    lphead = &phead;

    assert(MikuPan_SgPostVtypeUsesWeightedCopy(4, 0x2));
    assert(MikuPan_SgPostVtypeUsesWeightedCopy(4, 0xA));
    assert(MikuPan_SgPostVtypeCanBatchCpu(4, 0x2));
    assert(!MikuPan_SgPostVtypeCanBatchCpu(0, 0x2));
    for (int vtype : {2, 3})
    {
        for (int type : {0x2, 0xA})
        {
            g_gpu_skin_enabled = 0;
            assert(MikuPan_SgPostVtypeCanBatchCpu(vtype, type));
            assert(!MikuPan_SgPostVtypeUsesWeightedCopy(vtype, type));
            g_gpu_skin_enabled = 1;
            assert(!MikuPan_SgPostVtypeCanBatchCpu(vtype, type));
            assert(!MikuPan_SgPostVtypeUsesWeightedCopy(vtype, type));
            assert(MikuPan_SgPostVtypeCanBatchCpu(4, type));
            mirror_pass = 1;
            assert(MikuPan_SgPostVtypeCanBatchCpu(vtype, type));
            assert(!MikuPan_SgPostVtypeUsesWeightedCopy(vtype, type));
            mirror_pass = 0;
        }
    }
    assert(!MikuPan_SgPostVtypeUsesWeightedCopy(0, 0x2));

    // gpu_skin=0: weighted vtype 2/3 use the materialized-copy path and
    // unweighted vtype 2/3 use the plain CPU path.
    g_gpu_skin_enabled = 0;
    phead.pWeightedList = 1;
    assert(MikuPan_SgPostVtypeUsesWeightedCopy(2, 0x2));
    assert(MikuPan_SgPostVtypeUsesWeightedCopy(3, 0xA));
    phead.pWeightedList = 0;
    assert(!MikuPan_SgPostVtypeUsesWeightedCopy(2, 0x2));
    assert(!MikuPan_SgPostVtypeUsesWeightedCopy(3, 0xA));

    // gpu_skin=1 with an allowed mesh must never be bypassed. Type 0xA is
    // not GPU-eligible during realtime scenes, while type 0x2 remains eligible.
    g_gpu_skin_enabled = 1;
    phead.pWeightedList = 1;
    assert(!MikuPan_SgPostVtypeUsesWeightedCopy(2, 0x2));
    assert(!MikuPan_SgPostVtypeUsesWeightedCopy(3, 0xA));
    realtime_scene_flg = 1;
    assert(MikuPan_SgPostVtypeUsesWeightedCopy(3, 0xA));
    assert(!MikuPan_SgPostVtypeUsesWeightedCopy(2, 0x2));
    realtime_scene_flg = 0;

    // Shadow/mirror exclusion makes SkinAllowed false again, so the CPU copy
    // classifier is allowed (the passes themselves still opt out of batching).
    shadow_pass = 1;
    assert(MikuPan_SgPostVtypeUsesWeightedCopy(2, 0x2));
    shadow_pass = 0;
    mirror_pass = 1;
    assert(MikuPan_SgPostVtypeUsesWeightedCopy(3, 0xA));
    mirror_pass = 0;

    g_gpu_skin_enabled = 0;
    lphead = nullptr;
    assert(MikuPan_SgPostVtypeUsesWeightedCopy(4, 0x2));
    assert(!MikuPan_SgPostVtypeUsesWeightedCopy(2, 0x2));
    return 0;
}
''')


def write_post_harness(tmp, post_impl, run_impl):
    (tmp / "run.inc").write_bytes(run_impl)
    (tmp / "post.inc").write_bytes(post_impl)
    (tmp / "test_post.cpp").write_bytes(br'''
#include <cassert>
#include <cstddef>
#include <cstring>
#include <initializer_list>

#include <cstdint>
#define MIKUPAN_VITA_INDEX_ACTORS 1
#define MIKUPAN_VITA_HARDWARE 1
#define MIKUPAN_VITA_EXTEND_PRESET_RUNS 1
namespace MikuPanBake { constexpr unsigned kNoTexture = 0xffffffffu, kSlotMarker = 0x7f; }
#include "cache.inc"
#define SG_SKIN_USE_NEON 0
#define MIKUPAN_PERF_SCOPE(x)
using u_int = unsigned int;
using sceVu0FVECTOR = float[4];
using sceVu0FMATRIX = float[4][4];
struct SgCOORDUNIT { sceVu0FMATRIX matrix; sceVu0FMATRIX lwmtx; };
struct PHEAD { u_int pWeightedList, pWeightedVertex, pWeightedNormal; };
struct VUVN_PRIM { short vnum; short nnum; char vif_size; char vtype; };
static_assert(offsetof(VUVN_PRIM, vtype) == 5);

constexpr int VUPROG_SG_PRESET2 = 2;
constexpr int VUPROG_SG_SHADOW = 3;
constexpr int PERF_SECT_SKIN_PREP = 0;
constexpr int MIKUPAN_PERF_SKIN_COPY = 0;
constexpr int MIKUPAN_PERF_SKIN_REJECT_UNSUPPORTED_VTYPE = 0;
constexpr int MIKUPAN_VITA_SECT_SV_COPY = 0;

static PHEAD *lphead;
static SgCOORDUNIT *lcp;
static int blocksm;
static sceVu0FMATRIX work_matrix_0, work_matrix_1;
static bool g_vn_pose_reuse_copy;
int mikupan_hidden_game_tick;
alignas(16) static unsigned char host_memory[4096];
alignas(16) static unsigned char objwork[1024];

static void *SgSkinHostPtr(u_int addr)
{
    return addr < sizeof(host_memory) ? host_memory + addr : nullptr;
}

static int copy_header_calls;
static void copy_skinned_data(sceVu0FVECTOR *, float *, float *) { ++copy_header_calls; }
static void *getObjWrk(void) { return objwork; }
static void SkinReset(void) {}
static int ensure_calls;
static void MikuPan_SgEnsureVnMaterialized(void) { ++ensure_calls; }
static int copy_calls;
static int copy_vnum;
static sceVu0FVECTOR *copy_dst;
static void SkinCopyLoop(sceVu0FVECTOR *vp, u_int *prim, int vnum, bool *same = nullptr)
{
    (void)same;
    if (mikupan_hidden_game_tick) return;
    ++copy_calls;
    copy_vnum = vnum;
    copy_dst = vp;
    for (int i = 0; i < vnum; ++i, vp += 2, prim += 2)
    {
        std::memcpy(vp[0], SgSkinHostPtr(prim[0]), 16);
        std::memcpy(vp[1], SgSkinHostPtr(prim[1]), 16);
    }
}
static int gpu_weighted_calls;
static int gpu_weighted_result;
static int SkinTryGpuWeighted(u_int *, int, int, int)
{
    ++gpu_weighted_calls;
    return gpu_weighted_result;
}
static int gpu_plain_calls;
static int gpu_plain_result;
static int SkinTryGpuPlain(u_int *, int, int, int)
{
    ++gpu_plain_calls;
    return gpu_plain_result;
}
static void *MikuPan_GetHostPointer(u_int addr) { return SgSkinHostPtr(addr); }
static void load_matrix_0(sceVu0FMATRIX m) { memcpy(work_matrix_0, m, sizeof(work_matrix_0)); }
static void load_matrix_1(sceVu0FMATRIX m) { memcpy(work_matrix_1, m, sizeof(work_matrix_1)); }
static void MikuPan_PerfRecordSkinPath(int, int, int, int) {}
static void MikuPan_PerfRecordSkinReject(int, int, int) {}
static int g_gpu_skin_enabled, g_gpu_skin_max_bones, g_skin_palette_bones, realtime_scene_flg;
static int MikuPan_IsShadowPassActive() { return 0; }
static int MikuPan_IsShadowReceiverPassActive() { return 0; }
static int MikuPan_IsMirrorReflectionPass() { return 0; }
#include "helper.inc"
#include "post.inc"

static void fill_matrix(sceVu0FMATRIX m, float base)
{
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            m[y][x] = base + (float)(y * 4 + x) * 0.25f;
}

static void store_float(u_int addr, float value)
{
    std::memcpy(host_memory + addr, &value, 4);
}

static void reset_counts()
{
    copy_header_calls = 0;
    ensure_calls = 0;
    copy_calls = 0;
    copy_vnum = 0;
    copy_dst = nullptr;
    gpu_weighted_calls = 0;
    gpu_plain_calls = 0;
}

static void make_packet(u_int *prim, int vtype)
{
    std::memset(prim, 0, 64 * sizeof(u_int));
    auto *vh = (VUVN_PRIM *)&prim[2];
    vh->vnum = 2;
    vh->vtype = (char)vtype;
    prim[12] = 0x100;
    prim[13] = 0x180;
    prim[14] = 0x200;
    prim[15] = 0x280;
}

// Exercise the real run scanner, pose gates, stream, and failed-upload
// replay with a small strip fixture and the in-memory GPU from cache.inc.
struct SGDPROCUNITHEADER {
    int pNext, iCategory, pad;
    struct { struct { unsigned char TEX, type; } MeshType; } VUMeshDesc;
};
static_assert(sizeof(SGDPROCUNITHEADER) == 16);
struct SGDVUVNDATA_PRESET { float avt2[1]; };
struct Scratch { float uvs[20480], colors[24]; int indices[64]; };
static Scratch g_mesh_buffers_0x2, g_mesh_buffers_0x82;
constexpr int kCharacterRunLimit = 2048, MIKUPAN_MESH_BUFFER_CAPACITY = 20480;
constexpr int MESH_0x12_SHADER = 18, MESH_0x2_SHADER = 2, MESH_0xA_SHADER = 10;
enum { MIKUPAN_DRAW_SOURCE_DRAWGIRL_NORMAL, MIKUPAN_DRAW_SOURCE_DRAWGIRL_MIRROR,
       MIKUPAN_DRAW_SOURCE_ENEMY };
struct MikuPan_DrawSourceState { int kind; };
static u_int *vuvnprim;
static void *sgd_top_addr = owners;
static int disp_frame_counter = 9;
static int packets, replays, draws;
static float reference[12][8];
static sceVu0FMATRIX matrix0[3], matrix1[3];
static void SetVUMeshDataPost(u_int *mesh, int prepare, float *dst = nullptr, bool grouped = false)
{
    assert(!prepare && !grouped && (!!dst != !!mikupan_hidden_game_tick));
    SetVUVNDataPost(vuvnprim, SkinAllowedForMeshType(((unsigned char *)mesh)[13]), dst, grouped);
    assert(packets < 3);
    assert(!memcmp(matrix0[packets], work_matrix_0, sizeof(work_matrix_0)));
    assert(!memcmp(matrix1[packets], work_matrix_1, sizeof(work_matrix_1)));
    ++packets;
}
static void MikuPan_RenderMeshType0x2(SGDPROCUNITHEADER *, SGDPROCUNITHEADER *, float *src)
{
    assert(replays < 3 && !memcmp(src, reference + 4 * replays, 4 * 32));
    ++replays;
}
struct RigidStage { int start; unsigned long long hash; unsigned vbo; };
#define AcquireRigidStage(...) ((RigidStage *)nullptr)
#define GetNextProcUnitHeaderPtr(p) ((u_int *)NextRoomNode((SGDPROCUNITHEADER *)(p)))
static bool SgMaterialRepeatIsNoop(const u_int *p, int preceding)
{
    assert(p[1] == 2 && preceding >= 1);
    return p[2] == 77;
}
#define MikuPan_IsNormalsRendering() false
#define MikuPan_IsWireframeRendering() false
#define MikuPan_CanUseMeshCacheForCurrentPass() true
#define MikuPan_IsMesh0x82Rendering() true
#define MikuPan_IsMesh0x2Rendering() true
static int character_source = MIKUPAN_DRAW_SOURCE_DRAWGIRL_NORMAL;
static bool transparent;
#define MikuPan_ShouldSkipFullyTransparentMaterialMesh() transparent
#define MikuPan_DrawSourceGetCurrent(s) ((s)->kind = character_source)
#define EnsureCharacterScratch(...) true
#define MikuPan_BakedTexture_CanBatchMesh(...) true
#define MikuPan_PrepareMeshDraw(...) (!mikupan_hidden_game_tick)
#define MikuPan_PerfMeshCacheMissNew()
#define MikuPan_PerfMeshCacheHit()
#define MikuPan_SgGetRigidPoseEpoch() 71u
#define MikuPan_SgGetVnSkinGeneration(...) (std::abort(), 0u)
#define IndexActor(...) (std::abort(), nullptr)
#define ActorPackets(...) (std::abort(), false)
#define GatherIndexedActor(...) (std::abort(), false)
static void SetVUMeshData(u_int *mesh, int prepare, float *stage = nullptr,
                          bool *same = nullptr, bool reuse = false)
{
    if (((unsigned char *)mesh)[13] == 0x82) {
        assert(!prepare && !reuse && !stage);
        ++packets;
        return;
    }
    assert(!prepare && !reuse && stage);
    auto *desc = (VUVN_PRIM *)(vuvnprim + 2);
    SkinCopyLoop((sceVu0FVECTOR *)stage, vuvnprim + 12, desc->vnum, same);
}
#define MikuPan_RenderMeshType0x82(...) std::abort()
#define CharacterStrips(nodes, count, n) ((n) = 6 * (count), true)
#define StageCharacterStrips(...) ((void)0)
#define MikuPan_PerfSetUploadContext(...) 0
#define MikuPan_BindVAO(vao) assert(vaos.count(vao))
#define MikuPan_PerfDrawCall() (++draws)
#define MikuPan_TimedDrawElements(...)
constexpr int kRigidBegin = 0;
#include "run.inc"

static void check_fixed_run()
{
    alignas(16) u_int words[2 * 44 + 4] = {};
    float expected[48];
    for (int j = 0; j < 2; ++j)
    {
        auto *v = words + 44 * j;
        v[0] = 112;
        ((VUVN_PRIM *)(v + 2))->vnum = 4;
        for (int i = 0; i < 24; ++i) expected[j*24+i] = float(j*24+i);
        memcpy(v + 4, expected + j*24, 96);
        auto *m = (SGDPROCUNITHEADER *)(v + 28);
        m->pNext = 64;
        m->iCategory = 1;
        m->VUMeshDesc.MeshType = {1, 0x82};
    }
    auto *first = words + 28;
    packets = draws = 0;
    assert(!MikuPan_TryCharacterRun(words, first, true));
    assert(MikuPan_TryCharacterRun(words, first, false) == first + 44);
    auto *e = MikuPan_MeshCache_Peek(first, sgd_top_addr, POSITION3_NORMAL3_UV2,
                                    MIKUPAN_CHARACTER_PAIR);
    assert(e && packets == 2 && draws == 1 && TestBufferMatches(e->vbo[0], sizeof(expected), expected));
    MikuPan_MeshCache_Flush();
}

static void check_rigid_copy_run()
{
    alignas(16) u_int words[2 * 36 + 4] = {};
    for (int j = 0; j < 2; ++j)
    {
        u_int *v = words + 36 * j;
        v[0] = 80;
        auto *desc = (VUVN_PRIM *)(v + 2);
        desc->vnum = 4;
        desc->vtype = j;
        auto *m = (SGDPROCUNITHEADER *)(v + 20);
        m->pNext = 64;
        m->iCategory = 1;
        m->VUMeshDesc.MeshType = {1, 2};
        for (int i = 0; i < 8; ++i)
            v[12 + i] = 256 + (8 * j + i) * 16;
    }
    auto *first = words + 20;
    auto *second = first + 36;
    auto *desc = (VUVN_PRIM *)(words + 38);
    desc->vtype = 2;
    assert(!MikuPan_TryCharacterRun(words, first, false));
    desc->vtype = 1;
    // Same-frame edits in the second packet must never hit the rigid epoch.
    for (float value : {1.f, 7.f})
    {
        store_float(384, value);
        assert(MikuPan_TryCharacterRun(words, first, false) == second);
        auto *e = MikuPan_MeshCache_Peek(first, sgd_top_addr, POSITION4_NORMAL4_UV2,
                                        MIKUPAN_CHARACTER_PAIR);
        assert(e && !e->pose_skin_gen && !e->actor);
        assert(TestBufferMatches(e->vbo[0], 256, host_memory + 256));
    }
    MikuPan_MeshCache_Flush();
}

static void check_plain_run(int type, int last_type, bool repeats = false)
{
    // A material can repeat before or after a VUVN. Include both placements.
    alignas(16) u_int words[3 * 44 + 4] = {};
    const int step = repeats ? 44 : 36;
    auto *first = words + (repeats ? 24 : 20);
    auto *last = first + 2 * step;
    const int types[] = {2, 3, last_type};
    // Type 2 uses only its first pair. Type 3 changes either, both or
    // neither bone, including across a packet boundary.
    const unsigned char pairs[][2] = {
        {0,0}, {1,1}, {1,1}, {1,0},
        {1,0}, {1,0}, {0,0}, {0,1},
        {0,1}, {1,0}, {1,1}, {1,0}
    };
    for (int j = 0; j < 3; ++j)
    {
        auto *v = words + step * j;
        auto *m = (SGDPROCUNITHEADER *)(first + step * j);
        if (repeats)
        {
            for (int offset : {20, 40})
            {
                v[offset] = 16;
                v[offset + 1] = 2;
                v[offset + 2] = 77;
            }
        }
        v[0] = 80;
        auto *desc = (VUVN_PRIM *)(v + 2);
        desc->vnum = 4;
        desc->vtype = types[j];
        m->pNext = 64;
        m->iCategory = 1;
        m->VUMeshDesc.MeshType = {1, (unsigned char)type};
        for (int k = 0; k < 4; ++k)
        {
            const int i = j * 4 + k;
            const unsigned p = 256 + i * 64;
            v[12 + 2*k] = p;
            v[13 + 2*k] = p + 32;
            for (int a = 0; a < 16; ++a) store_float(p + a*4, (i*16 + a + 1) * 0.125f);
            store_float(p + 12, 0.25f);
            store_float(p + 44, 0.75f);
            memcpy(host_memory + p + 0x1c, pairs[i], 2);
        }
    }

    auto singles = [&] {
        for (int j = 0; j < 3; ++j)
        {
            auto *out = SetVUVNDataPost(words + step*j, 1, nullptr, false);
            memcpy(reference + 4 * j, out, 4 * 32);
            memcpy(matrix0[j], work_matrix_0, sizeof(work_matrix_0));
            memcpy(matrix1[j], work_matrix_1, sizeof(work_matrix_1));
            const auto &pair = pairs[j == 0 ? 0 : (types[j] != 3 ? 7 : j * 4 + 3)];
            assert(!memcmp(work_matrix_0, lcp[pair[0]].lwmtx, sizeof(work_matrix_0)));
            assert(!memcmp(work_matrix_1, lcp[pair[1]].lwmtx, sizeof(work_matrix_1)));
        }
    };
    singles();
    auto submit = [&] {
        memset(work_matrix_0, 0, sizeof(work_matrix_0));
        memset(work_matrix_1, 0, sizeof(work_matrix_1));
        packets = replays = draws = 0;
        assert(MikuPan_TryCharacterRun(words, first, true) == last);
        assert(packets == 3);
        assert(!memcmp(matrix0[2], work_matrix_0, sizeof(work_matrix_0)));
        assert(!memcmp(matrix1[2], work_matrix_1, sizeof(work_matrix_1)));
    };
    g_gpu_skin_enabled = 1;
    assert(!MikuPan_TryCharacterRun(words, first, true));
    g_gpu_skin_enabled = 0;
    words[step] = 76; // Truncated vertex pair makes the second node ineligible.
    assert(!MikuPan_TryCharacterRun(words, first, true));
    words[step] = 80;
    transparent = true;
    assert(!MikuPan_TryCharacterRun(words, first, true));
    transparent = false;
    character_source = -1;
    assert(!MikuPan_TryCharacterRun(words, first, true));
    character_source = repeats ? MIKUPAN_DRAW_SOURCE_ENEMY : MIKUPAN_DRAW_SOURCE_DRAWGIRL_NORMAL;
    if (repeats)
    {
        for (int offset : {40, step + 20})
        {
            words[offset + 2] = 78;
            assert(!MikuPan_TryCharacterRun(words, first, true));
            words[offset + 2] = 77;
            words[offset + 1] = 5;
            assert(!MikuPan_TryCharacterRun(words, first, true));
            words[offset + 1] = 2;
        }
        first[step + 10] ^= 1;
        assert(!MikuPan_TryCharacterRun(words, first, true));
        first[step + 10] ^= 1;
        first[step + 11] = 4;
        assert(!MikuPan_TryCharacterRun(words, first, true));
        first[step + 10] = MikuPanBake::kNoTexture;
        assert(!MikuPan_TryCharacterRun(words, first, true));
        first[step + 12] = MikuPanBake::kSlotMarker; // preserves the binding
    }

    submit();
    auto *e = MikuPan_MeshCache_Peek(first, sgd_top_addr, POSITION4_NORMAL4_UV2,
                                    MIKUPAN_CHARACTER_PAIR + 1);
    assert(e && !e->actor && !e->pose_skin_gen && draws == 1);
    assert(TestBufferMatches(e->vbo[0], sizeof(reference), reference));

    // No hidden payload writes, even when vp points to object work.
    mikupan_hidden_game_tick = 1;
    const auto before = writes;
    memset(objwork, 0x5a, sizeof(objwork));
    submit();
    assert(!draws && writes == before);
    for (unsigned char byte : objwork) assert(byte == 0x5a);
    mikupan_hidden_game_tick = 0;

    // A cached indexed plan and matching pose stamp cannot skip CPU work.
    auto *a = MikuPan_MeshCache_AllocateIndexedActor(e, 12, 1, 3);
    assert(a);
    a->resident = 1;
    a->uvs[0] = a->uvs[1] = 0;
    for (int i = 0; i < 12; ++i) a->map[i] = 0;
    for (int i = 0; i < 3; ++i) a->lengths[i] = 4;
    MikuPan_PublishPoseReuse(e, 91);
    store_float(256, -8);
    singles();
    submit();
    assert(!e->actor && !e->pose_skin_gen && draws == 1);
    assert(TestBufferMatches(e->vbo[0], sizeof(reference), reference));

    failBuffer = e->vbo[0];
    store_float(256, 17);
    singles();
    submit();
    assert(replays == 3 && !draws);
    failBuffer = 0;
    MikuPan_MeshCache_Flush();
}

int main()
{
    static PHEAD phead = {1, 2, 3};
    alignas(16) static SgCOORDUNIT coords[2] = {};
    alignas(16) static float staged[64][4] = {};
    static u_int prim[64] = {};
    lphead = &phead;
    lcp = coords;
    blocksm = 2;
    fill_matrix(coords[0].lwmtx, 1.0f);
    fill_matrix(coords[1].lwmtx, 9.0f);
    store_float(0x100, 10.0f);
    store_float(0x180, 20.0f);
    store_float(0x200, 30.0f);
    store_float(0x280, 40.0f);

    // Weighted vtype 2/3 on the CPU path materialize once, then copy into the
    // caller's staged run buffer rather than the dead object-work staging.
    for (int vtype : {2, 3})
    {
        make_packet(prim, vtype);
        reset_counts();
        SetVUVNDataPost(prim, 0, (float *)staged, false);
        assert(ensure_calls == 1);
        assert(copy_calls == 1 && copy_vnum == 2);
        assert(copy_dst == (sceVu0FVECTOR *)staged);
        assert(staged[0][0] == 10.0f && staged[1][0] == 20.0f);
        assert(gpu_weighted_calls == 0);

        reset_counts();
        SetVUVNDataPost(prim, 0, (float *)staged, true);
        assert(ensure_calls == 0 && copy_calls == 0 && gpu_weighted_calls == 0);

        reset_counts();
        g_vn_pose_reuse_copy = true;
        SetVUVNDataPost(prim, 0, (float *)staged, false);
        assert(ensure_calls == 0 && copy_calls == 0 && gpu_weighted_calls == 0);
        assert(!g_vn_pose_reuse_copy);

        // An explicitly usable GPU path remains in control. Successful GPU
        // preparation suppresses the CPU copy; failure falls back to it.
        reset_counts();
        g_gpu_skin_enabled = 1;
        gpu_weighted_result = 1;
        SetVUVNDataPost(prim, 1, (float *)staged, false);
        assert(gpu_weighted_calls == 1 && copy_calls == 0 && ensure_calls == 0);
        reset_counts();
        gpu_weighted_result = 0;
        SetVUVNDataPost(prim, 1, (float *)staged, false);
        assert(gpu_weighted_calls == 1 && copy_calls == 1 && ensure_calls == 1);
        g_gpu_skin_enabled = 0;
        gpu_weighted_result = 0;
    }

    // Plain type-3 skinning always performs the real CPU calculation. The
    // removed Round-4 certificate must never let a pose-reuse flag skip it.
    phead.pWeightedList = 0;
    make_packet(prim, 3);
    reset_counts();
    g_vn_pose_reuse_copy = true;
    SetVUVNDataPost(prim, 0, (float *)staged, false);
    assert(gpu_plain_calls == 1 && staged[0][3] == 1 && staged[3][3] == 1);
    assert(copy_calls == 0 && ensure_calls == 0);

    // CPU reuse never suppresses an explicitly usable GPU plain-skin path.
    make_packet(prim, 2);
    reset_counts();
    g_gpu_skin_enabled = 1;
    gpu_plain_result = 1;
    staged[0][3] = -1;
    g_vn_pose_reuse_copy = true;
    SetVUVNDataPost(prim, 1, (float *)staged, false);
    assert(gpu_plain_calls == 1 && staged[0][3] == -1);
    g_gpu_skin_enabled = 0;
    gpu_plain_result = 0;

    // A missing weighted-list header is the unweighted CPU path, never a
    // dereference of lphead.
    lphead = nullptr;
    make_packet(prim, 2);
    reset_counts();
    SetVUVNDataPost(prim, 0, (float *)staged, false);
    assert(gpu_plain_calls == 1 && staged[0][3] == 1);
    assert(copy_calls == 0 && ensure_calls == 0);

    // Without a caller buffer the same fallback keeps its original object-work
    // destination, preserving the non-batched legacy call contract.
    reset_counts();
    auto *single = SetVUVNDataPost(prim, 0, nullptr, false);
    assert(!memcmp(single, staged, 64));
    lphead = &phead;
    MikuPan_MeshCache_Init();
    check_plain_run(2, 3);
    check_plain_run(0xA, 3);
    check_plain_run(0xA, 4);
    check_plain_run(2, 0, true);
    check_plain_run(0xA, 1, true);
    check_fixed_run();
    check_rigid_copy_run();
    return 0;
}
''')


def write_alpha_harness(tmp, alpha_impl):
    (tmp / "alpha.inc").write_bytes(alpha_impl)
    (tmp / "test_alpha.cpp").write_bytes(br'''
#include <cassert>

using u_char = unsigned char;
using u_int = unsigned int;
struct SgMaterial { float Diffuse[4]; };
struct HeaderSection { int unused; };
static SgMaterial materials[2];
static HeaderSection header;
unsigned int MikuPan_SgLightEpoch;

static SgMaterial *GetMaterialPtr(HeaderSection *, int) { return materials; }
static u_int *GetPHead(HeaderSection *) { return (u_int *)(materials + 2); }

#include "alpha.inc"

int main()
{
    materials[0].Diffuse[3] = 64.0f;
    materials[1].Diffuse[3] = 64.0f;
    MikuPan_SgLightEpoch = 20;
    ManmdlSetAlpha(&header, 64);
    assert(MikuPan_SgLightEpoch == 20);

    materials[1].Diffuse[3] = 63.0f;
    ManmdlSetAlpha(&header, 64);
    assert(MikuPan_SgLightEpoch == 21);
    assert(materials[0].Diffuse[3] == 64.0f);
    assert(materials[1].Diffuse[3] == 64.0f);

    ManmdlSetAlpha(&header, 32);
    assert(MikuPan_SgLightEpoch == 22);
    ManmdlSetAlpha(&header, 32);
    assert(MikuPan_SgLightEpoch == 22);
    return 0;
}
''')


def source_bytes(path):
    return path.read_bytes().replace(b"\r\n", b"\n")


def check(root):
    src = root / "src"
    graph = src / "graphics/graph3d"
    render = src / "mikupan/rendering/mikupan_mesh_render.cpp"
    cache_cpp = src / "mikupan/rendering/mikupan_meshcache.cpp"
    motion = src / "graphics/motion/mdlwork.cpp"
    sgsu = source_bytes(graph / "sgsu.cpp")
    sgsu_h = source_bytes(graph / "sgsu.h")
    gra3d = source_bytes(graph / "gra3d.cpp")
    shadow = source_bytes(graph / "shadow.cpp")
    draw = source_bytes(render)
    meshcache = source_bytes(cache_cpp)
    meshcache_h = source_bytes(src / "mikupan/rendering/mikupan_meshcache.h")
    mdlwork = source_bytes(motion)
    cache_harness = source_bytes(root / "tools/test_vita_meshcache.cpp")
    cache_harness = cache_harness.replace(
        b"Room, Sprite, POSITION3_NORMAL3_UV2, POSITION3_NORMAL3_UV2_SOA, MAX_NUMBER_OF_PIPELINES",
        b"Room, Sprite, POSITION3_NORMAL3_UV2, POSITION3_NORMAL3_UV2_SOA, POSITION4_NORMAL4_UV2, MAX_NUMBER_OF_PIPELINES",
        1)
    cache_harness = cache_harness.replace(
        b"static MikuPan_PipelineInfo layouts[] = {{2}, {1}, {3}, {4}};",
        b"static MikuPan_PipelineInfo layouts[] = {{2}, {1}, {3}, {4}, {4}};",
        1)

    vn_impl = between(
        sgsu,
        b"template<bool normals>\nstatic void SkinWeightedListsDirect",
        b"\nextern int MikuPan_IsShadowPassActive")
    pose_end = b"\n#endif\n\n#ifdef MIKUPAN_VITA_MESH_REFRESH\n#define MIKUPAN_PRESET_FAST_CACHE_SIZE"
    pose_impl = between(
        draw,
        b"static inline void MikuPan_ClearPoseReuse",
        pose_end)
    fast_impl = between(
        draw,
        b"#define MIKUPAN_PRESET_FAST_CACHE_SIZE",
        b"\n#endif\n\nstatic int MikuPan_ShouldSkipFullyTransparentMaterialMesh")
    # Compile through the run hit. The unrelated relight and rebuild tail
    # must never be reached by these fixtures.
    preset_impl = between(draw, b"void MikuPan_RenderPresetNode(",
                          b"\n    if (cache_on)\n    {\n        cache_entry = MikuPan_MeshCache_Lookup")
    assert preset_impl.index(b"MikuPan_PresetFastCacheHit(") < preset_impl.index(b"SGDPROCUNITDATA *pProcData")
    preset_impl += b"\n    assert(false);\n}\n"
    cache_harness = cache_harness.replace(
        b"struct MikuPan_PipelineInfo { unsigned num_buffers; };",
        b"struct MikuPan_PipelineInfo { unsigned num_buffers; struct { struct { int stride; } attributes[1]; } buffers[4]; };")
    alpha_impl = function(mdlwork, b"void ManmdlSetAlpha(")
    helper_impl = between(
        sgsu,
        b"static int SkinAllowed(void)",
        b"\nstatic int g_vuvn_post_pass")
    post_impl = function(sgsu, b"#ifdef MIKUPAN_VITA_INDEX_ACTORS" + bytes([10]) + b"u_int *SetVUVNDataPost(")

    inline = source_bytes(graph / "sg_skin_inline.h")
    scalar = inline[inline.index(b"/* calc_skinned_data() with the two bone matrices passed in."):]
    post_impl = (function(scalar, b"static inline void SgSkinCalcData(")
                 + between(sgsu, b"static void SkinCalcLoopType2(", b"static int SkinTryGpuWeighted(")
                 + post_impl)
    utils = source_bytes(src / "mikupan/mikupan_utils.cpp")
    run_impl = (between(draw, b"struct RoomNode\n", b"static inline int RoomColorOffset(")
                + function(draw, b"static const unsigned char *CharacterTexture(")
                + function(draw, b"static int CharacterVertexCount(")
                + between(pose_impl, b"static inline void MikuPan_ClearPoseReuse", b"bool MikuPan_MeshPoseReuseQuery(")
                + function(utils, b"int MikuPan_SetTriangleIndex(")
                + function(draw, b"static void ExpandIndexedActor(")
                + function(draw, b"u_int *MikuPan_TryCharacterRun("))

    invalidate_at = shadow.index(b"MikuPan_SgInvalidateVnBuffer();")
    write_at = shadow.index(b"vpd = vertex_buffer;")
    assert write_at < invalidate_at
    assert shadow.index(b"for (i = 0; i < vli->list_num; i++)", invalidate_at) > invalidate_at
    assert b"MikuPan_SgInvalidateVnBuffer();" in between(
        sgsu, b"void SgSetVNBuffer", b"\n}")
    assert b"MikuPan_SgBumpRigidPoseEpoch();" in between(
        sgsu, b"void SgSetVNBuffer", b"\n}")
    assert b"same = pose_reuse || GatherIndexedActor(actor)" in draw
    assert b"MikuPan_PublishPoseReuse(entry, cur_gen)" in draw
    assert b"MikuPan_ClearPoseReuse(cache_entry);" in draw
    assert b"MikuPan_PublishPoseReuse(cache_entry, pose_gen)" in draw
    assert b"MikuPan_MeshPoseReuseQuery(vuvnprim, prim, 1)" in sgsu
    assert b"MikuPan_MeshPoseReuseQuery(vuvnprim, prim, 0)" in sgsu
    assert b"if (reuse_vn_copy) break;" in sgsu
    assert meshcache.count(b"pose_skin_gen = 0") >= 3
    assert meshcache.count(b"MeshCacheBumpRigidPoseEpoch();") >= 4
    assert sgsu.count(b"#if !MIKUPAN_VITA_HARDWARE") >= 8
    assert b"#if MIKUPAN_VITA_HARDWARE" in shadow
    assert b"SetMaterialPointerCoordVU();\n                    SetDrawLightData" in sgsu
    assert b"slot->structure_epoch != MikuPan_MeshCache_GetStructureEpoch()" in draw
    assert b"!MikuPan_MeshCache_HasRefreshPending()" in draw
    assert b"crossed_material = true;" in draw
    assert b"if (changed)" in mdlwork

    # Only weighted copies may reuse a same-frame pose. The run harness
    # aborts on any indexed gather or generation query for plain CPU skinning.
    assert b"post ? (type != 0xA && type != 0x2)" in draw
    assert b"MikuPan_SgPostVtypeCanBatchCpu(desc->vtype, type)" in draw
    assert b"MikuPan_SgPostVtypeUsesWeightedCopy(desc->vtype, type)" in draw
    assert b"type == 0xA ? MESH_0xA_SHADER : MESH_0x2_SHADER" in draw
    assert b"draw && (actor || pose_reuse)" in draw
    assert b"else if (post && pose_reuse) same = true;" in draw
    assert b"pose_ready && draw && (!actor || actor->resident) && entry->vao" in draw
    assert b"entry->index_count > 0 && cur_gen != 0" in draw
    assert b"pose_reuse = draw && !miss && (!actor || actor->resident) &&" in draw
    assert b"MikuPan_PoseReuseMatches(entry, cur_gen);" in draw
    assert b"MikuPan_SgPostPassActive()" in draw
    assert b"PlainSkin" not in sgsu
    assert b"PlainSkin" not in draw
    assert b"MikuPan_SgGetPlainSkinGeneration" not in sgsu_h
    assert b"SkinCopyLoop(staged ? (sceVu0FVECTOR *)staged : vp, prim, vh->vnum);" in sgsu
    assert b"if (grouped_copy) break;" in sgsu

    # Track 5B skeleton sharing and enemy pre-skinning are structural Vita-only
    # changes: private staging, exact metadata, bit-exact bone validation and
    # synchronous fallback must all remain visible in the implementation.
    assert b"#define VN_SKELETON_POOL_SIZE 12" in sgsu
    assert b"snapshot->blocks < blocks" in sgsu
    assert b"snapshot->frame == frame && snapshot->lcp == coord && snapshot->blocks >= blocks" in sgsu
    assert b"#define SG_ENEMY_ASYNC_SKIN_MAX_VERTICES 4000" in sgsu
    assert b"alignas(16) static sceVu0FVECTOR g_enemy_async_pos" in sgsu
    assert b"alignas(16) static sceVu0FVECTOR g_enemy_async_nrm" in sgsu
    assert b"SkinWeightedListsDirect<false>(positions, g_enemy_async_pos + pos_offset, src_pos, coord);" in sgsu
    assert b"SkinWeightedListsDirect<true>(normals, g_enemy_async_nrm + nrm_offset, src_nrm, coord);" in sgsu
    assert b"__atomic_store_n(&entry->ready, 1u, __ATOMIC_RELEASE);" in sgsu
    assert b"entry->weighted_list != lphead->pWeightedList" in sgsu
    assert b"memcmp(entry->lwmtx[bone], lcp[bone].lwmtx, sizeof(sceVu0FMATRIX)) != 0" in sgsu
    assert b"MikuPan_SgResetAsyncEnemyWeightedSkin(void);" in sgsu_h
    assert b"MikuPan_SgPrepAsyncEnemyWeightedSkin(void *sgd_top, SgCOORDUNIT *coord, int frame);" in sgsu_h

    gra3d_lf = gra3d.replace(b"\r\n", b"\n")
    worker = between(gra3d_lf, b"static void Gra3dEnemyPrepWorker", b"\nstatic void Gra3dEnemyPrepFinish")
    assert worker.index(b"acsClothCtrl(ani_ctrl, ani_ctrl->mpk_p, item->mdl_no, 0);") < worker.index(b"Gra3dEnemyPrepWeightedSkin(ani_ctrl, item->model, cp, job->frame);")
    assert b"resolved[i] = sub_obj;" in gra3d_lf
    assert b"duplicate = sub_obj == resolved[k];" in gra3d_lf
    submit = between(gra3d_lf, b"static void Gra3dEnemyPrepSubmit", b"\n}")
    assert submit.index(b"MikuPan_SgResetAsyncEnemyWeightedSkin();") < submit.index(b"MikuPanSkinPool::Submit(Gra3dEnemyPrepWorker, &g_enemy_prep_job)")

    for removed in (b"stream_frame", b"MeshCacheFrameCounter", b"StreamVboPass", b"force_hashed"):
        assert removed not in meshcache + meshcache_h + draw
    assert b"MikuPan_MeshCache_StreamVbo(entry, 0, n * 32, vertices);" in draw
    assert b"MikuPan_MeshCache_StreamVbo(cache_entry, 0," in draw

    # The Vita sort-unit prologue keeps light/cache state but emits none of the
    # dead PS2 scratchpad object-work or microprogram DMA packets.
    load_sg = between(sgsu, b"void LoadSgProg(int load_prog)", b"\nvoid SetUpSortUnit")
    assert load_sg.index(b"#if MIKUPAN_VITA_HARDWARE") < load_sg.index(b"vu_prog_num = load_prog;") < load_sg.index(b"#else")
    assert load_sg.index(b"AppendDmaTag") > load_sg.index(b"#else")
    assert load_sg.index(b"FlushModel(0);") > load_sg.index(b"#else")
    setup_sort = between(sgsu, b"void SetUpSortUnit()", b"\nvoid SgSortUnit")
    assert b"ccahe.cache_on = -1;" in setup_sort
    assert b"SgPointGroupNum = 1;" in setup_sort
    assert b"SgSpotGroupNum = 1;" in setup_sort
    assert setup_sort.index(b"SCRATCHPAD[0]") > setup_sort.index(b"#if !MIKUPAN_VITA_HARDWARE", setup_sort.index(b"SgSpotGroupNum = 0;"))
    assert setup_sort.index(b"getObjWrk()") > setup_sort.index(b"#if !MIKUPAN_VITA_HARDWARE", setup_sort.index(b"SgSpotGroupNum = 0;"))
    assert setup_sort.index(b"AppendDmaBuffer(2);") > setup_sort.index(b"#if !MIKUPAN_VITA_HARDWARE", setup_sort.index(b"SgSpotGroupNum = 0;"))

    # The Vita shadow path keeps live matrix/caster work but removes the dead
    # PS2 GIF/DMA packets in both the model prologue and primitive cases.
    shadow_lf = shadow.replace(b"\r\n", b"\n")
    setup = between(shadow_lf, b"void SetUpShadowModel()", b"\nvoid DrawShadowModel")
    assert b"#if MIKUPAN_VITA_HARDWARE\n    return;\n#else" in setup
    assert setup.index(b"LoadSgProg(3);") > setup.index(b"#else")
    assert setup.index(b"AppendDmaBuffer(18);") > setup.index(b"#else")
    assert setup.index(b"AppendDmaBuffer(2);") < setup.index(b"#endif")
    prim = between(shadow_lf, b"void DrawShadowModelPrim", b"\nvoid SetUpShadowModel")
    case3 = between(prim, b"case 3:", b"break;")
    assert case3.index(b"CalcVertexBufferShadow(prim);") < case3.index(b"#if !MIKUPAN_VITA_HARDWARE")
    assert b"AppendDmaBuffer(5);" in case3
    case4 = between(prim, b"case 4:", b"break;")
    assert case4.index(b"MikuPan_SetModelTransformMatrix(coordinate->lwmtx);") < case4.index(b"#if !MIKUPAN_VITA_HARDWARE")
    assert b"AppendDmaBuffer(5);" in case4
    mesh = between(shadow_lf, b"void ShadowModelMesh", b"\nstatic void DrawShadowModelPrim")
    assert mesh.index(b"MikuPan_RenderMeshType0x2((SGDPROCUNITHEADER *) vuvnprim") < mesh.index(b"#if !MIKUPAN_VITA_HARDWARE", mesh.index(b"case 2:"))
    assert mesh.count(b"#if !MIKUPAN_VITA_HARDWARE") >= 4
    assert b"AppendDmaBuffer(tmp[4] + 3);" in mesh
    assert b"FlushModel(0);" in mesh

    with tempfile.TemporaryDirectory() as tmp_name:
        tmp = Path(tmp_name)
        write_vn_harness(tmp, vn_impl)
        write_pose_harness(tmp, cache_harness[:cache_harness.index(b"static void draw(")], pose_impl, fast_impl, preset_impl)
        write_alpha_harness(tmp, alpha_impl)
        write_helper_harness(tmp, helper_impl)
        write_post_harness(tmp, post_impl, run_impl)
        flags = ["-std=c++17", "-O2", "-g", "-UNDEBUG", "-pthread", "-fno-strict-aliasing", "-fwrapv",
                 "-ffp-contract=off", "-fno-fast-math", "-I", str(tmp), "-I", str(src)]
        if os.environ.get("MIKUPAN_SANITIZE"):
            flags += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"], "-fno-sanitize-recover=all",
                      "-fno-omit-frame-pointer"]
        command = shlex.split(os.environ.get("CXX", "c++"))
        for source in (tmp / "test_vn.cpp", tmp / "test_pose.cpp", tmp / "test_alpha.cpp",
                       tmp / "test_helper.cpp", tmp / "test_post.cpp"):
            exe = tmp / source.stem
            subprocess.run(command + flags + [str(source), "-o", str(exe)], check=True)
            run_command = [exe]
            if "thread" in os.environ.get("MIKUPAN_SANITIZE", "") and shutil.which("setarch"):
                import platform
                run_command = ["setarch", platform.machine(), "-R"] + run_command
            subprocess.run(run_command, check=True)
    print("multi-model/shared-skeleton VN reuse, enemy async skinning hit/miss fallback, hot stream rechecks, weighted and unweighted vtype 2/3 batching, DMA stripping, rigid epochs, TryRoomRun fast cache and alpha dirty-check passed")


class VitaOpt60MirrorTest(unittest.TestCase):
    def test_common_draw_revalidates_after_scene_changes(self):
        src = (Path(__file__).resolve().parents[1] / "vita/gpu_gxm/mikupan_gpu_gxm.cpp").read_text(encoding="utf-8")
        prep = src[src.index("static bool PrepareDrawCommon("):]
        for op in ("BeginActiveScene()", "SelectPrograms(", "sceGxmSetVertexStream(",
                   "sceGxmSetVertexProgram(", "sceGxmSetFragmentProgram(", "BindSamplerSlot("):
            self.assertLess(prep.index(op), prep.index("MeshUniformsBound("))
        self.assertIn("g_dc.vs_uniforms = nullptr;", src[src.index("static void InvalidateDrawCache()"):src.index("struct UniformImage")])

    def test_same_frame_vn_and_pose_reuse(self):
        check(Path(__file__).resolve().parents[1])


if __name__ == "__main__":
    unittest.main()
