#!/usr/bin/env python3
"""Compile the map controller's area lookups against a small, checked PS2 map."""

from pathlib import Path
import subprocess
import tempfile

from test_vita_opt60_hidden import compile_and_run, extract_function, extract_region


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/ingame/map/map_ctrl.cpp").read_text(encoding="utf-8")
CAMERA_SOURCE = (ROOT / "src/ingame/camera/camera.cpp").read_text(encoding="utf-8")
ENUMS = (ROOT / "sdk/enums.h").read_text(encoding="utf-8")

STUBS = r"""
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

using u_char = unsigned char;
using u_short = unsigned short;
using sceVu0FVECTOR = float[4];
constexpr int MAP_DATA_ADDRESS = 0;
struct { int64_t dat_adr; } map_wrk;
struct { u_char msn_no; } ingame_wrk;
struct { u_char camera_no, camera_bno, height_no, height_num, room_num; } room_wrk;
struct { struct { u_char room_no; } pr_info; struct { float pos[3]; } move_box; float bwp[4]; } plyr_wrk;
u_char gtmp_cam_type, gtmp_room;
u_short gtmp_cam_no;
u_char GetDoorDataRoom(u_char) { std::abort(); }
u_char GetDoorRoomIdFromRoomNo(u_char) { std::abort(); }

// Only two records exist. All other slots (including 256) translate to a trap.
int rooms[] = {2, 3}, areas[257] = {4, 5, 6}, count = 2;
u_char ids[] = {1, 23}, squares[] = {2, 7, 8};
int records[][3] = {{10, 17, 18}, {10, 17, 18}}, shapes[] = {0, 1};
short cam_id_ok = 42, cam_id_bad = 43;
// 4 lines (short a, short b, int c): 2 horizontal (b != 0) + 2 vertical (b == 0, a != 0).
struct AreaLine { short a, b; int c; };
AreaLine rect_lines[4] = {{0, 1, -100}, {0, 1, -300}, {1, 0, -200}, {1, 0, -600}};
AreaLine bad_y_lines[4] = {{1, 0, -10}, {1, 0, -20}, {1, 0, -30}, {0, 1, -40}};
AreaLine degen_lines[4] = {{0, 1, -100}, {0, 1, -100}, {1, 0, -200}, {1, 0, -200}};
int cam_rec_ok[2] = {20, 21};
int cam_rec_bady[2] = {22, 23};
int cam_rec_degen[2] = {20, 24};
int cam_areas[3] = {4, 25, 26};
// Room 23 is second in the floor list but first in the height list.
// Only its second trigger covers the queried point.
int floor_rooms[] = {31, 32, 33}, room_a[] = {40, 17}, room_b[] = {50, 18};
u_char floor_ids[] = {2, 7, 23}, miss[] = {1, 7}, hit[] = {1, 8};
short base_a = 500, base_b = -10, trigger_height = 75;
int heights[] = {4, 61, 62}, low[] = {70, 17}, high[] = {80, 18};
int reads, tests, fail_at;
void *failure;
void *MikuPan_GetHostPointer(int offset) {
    ++reads;
    if (offset && offset == fail_at) return failure;
    switch (offset) {
        case 1: return rooms;
        case 2: return ids;
        case 3: return areas;
        case 4: return &count;
        case 5: return records[0];
        case 6: return records[1];
        case 14: case 15: case 16: return squares + (offset - 14);
        case 17: return &shapes[0];
        case 18: return &shapes[1];
        case 20: return &cam_id_ok;
        case 21: return rect_lines;
        case 22: return &cam_id_bad;
        case 23: return bad_y_lines;
        case 24: return degen_lines;
        case 25: return cam_rec_ok;
        case 26: return cam_rec_bady;
        case 27: return cam_areas;
        case 28: return cam_rec_degen;
        case 30: return floor_rooms;
        case 31: return floor_ids;
        case 32: return room_a;
        case 33: return room_b;
        case 46: return &base_a;
        case 48: case 74: return miss;
        case 56: return &base_b;
        case 58: case 84: return hit;
        case 60: return heights;
        case 61: return low;
        case 62: return high;
        case 80: return &trigger_height;
        default: assert(false && "invalid PS2 map offset"); std::abort();
    }
}
bool PosInAreaJudgeSub(int *area, u_short x, u_short y, char type) {
    ++tests;
    assert(type == 7 + *area);
    return *area == 1 && x == 27310 && y == 28810;
}
"""

CHECKS = r"""
int main() {
    int base[MAP_MOVE_MOT + 1];
    for (int &offset : base) offset = 1;
    map_wrk.dat_adr = (intptr_t)base;
    plyr_wrk.pr_info.room_no = 23;
    plyr_wrk.move_box.pos[0] = 28810;

    // Outside both camera triggers on one frame, then recheck the cached indices.
    assert(GetNowCameraEach(MAP_CAMERA, 2, &room_wrk.camera_no) == 0xffff);
    assert(GetNowCameraEach(MAP_CAMERA_B, 2, &room_wrk.camera_bno) == 0xffff);
    assert(room_wrk.camera_no == 0xff && room_wrk.camera_bno == 0xff);
    room_wrk.height_no = 0xff;
    ResetMapLookups();
    reads = tests = 0;
    assert(!CameraChangeJudgeEach(MAP_CAMERA, room_wrk.camera_no));
    assert(!CameraChangeJudgeEach(MAP_CAMERA_B, room_wrk.camera_bno));
    assert(!CameraChangeJudge() && !HeightChangeJudge());
    assert(!PosInAreaJudge1(MAP_CAMERA, 0, 0xff, 27310, 28810));
    assert(!PosInAreaJudge1(MAP_CAMERA, 0xff, 0, 0, 0));
    assert(!PosInAreaJudge1(MAP_MOVE_MOT + 1, 0, 0, 0, 0));
    assert(!MapDebugGetDataRecord(MAP_REQ_EVENT, 0, 0xff));
    assert(GetPointRoom(0, 0) == 0xff && GetPointHeight(0, 0) == 0.0f);
    assert(reads == 0 && tests == 0);
    sceVu0FVECTOR pos{};
    assert(GetRoomPos(0xff, pos) == 1);

    for (int i = count; i < 255; ++i) {
        assert(!PosInAreaJudge1(MAP_HEIGHT, 0, i, 27310, 28810));
        assert(!MapDebugGetDataRecord(MAP_REQ_EVENT, 0, i));
    }
    room_wrk.height_no = count;
    assert(!HeightChangeJudge());
    count = 0;
    assert(!PosInAreaJudge1(MAP_CAMERA, 0, 0, 27310, 28810));
    assert(tests == 0);
    count = 2;
    plyr_wrk.move_box.pos[2] = 27310;
    for (int i = 0; i < count; ++i) {
        tests = 0;
        assert(PosInAreaJudge1(MAP_CAMERA, 0, i, 27310, 28810) == 1);
        assert(PosInAreaJudge1(MAP_CAMERA, 0, i, 27311, 28810) == 0);
        assert(tests == 4);
        assert(MapDebugGetDataRecord(MAP_REQ_EVENT, 0, i) == records[i]);
        room_wrk.camera_no = room_wrk.height_no = i;
        assert(CameraChangeJudgeEach(MAP_CAMERA_B, i));
        assert(CameraChangeJudge() && HeightChangeJudge());
    }

    room_wrk.camera_no = 0;
    for (int bad = 0; bad >= -1; --bad) {
        failure = (void *)(intptr_t)bad;
        map_wrk.dat_adr = bad;
        assert(!CameraChangeJudge() && !PosInAreaJudge1(MAP_CAMERA, 0, 0, 0, 0));
        map_wrk.dat_adr = (intptr_t)base;
        for (int offset : {1, 2, 3, 4, 5, 14, 18}) {
            ResetMapLookups();
            fail_at = offset;
            assert(!CameraChangeJudge());
        }
    }

    base[MAP_ROOM_DAT] = 30;
    rooms[1] = 60;
    room_wrk.room_num = 2;
    room_wrk.height_num = 1;
    room_wrk.height_no = 77;
    fail_at = 0;
    ResetMapLookups();
    assert(GetPointRoom(28810, 27310) == 23);
    assert(GetPointHeight(28810, 27310) == 65.0f);
    assert(room_wrk.height_no == 77 && room_wrk.height_num == 1);
    room_wrk.height_num = 200;
    count = 1;
    assert(GetPointHeight(28810, 27310) == 0.0f);
    count = 2;
    for (int bad = 0; bad >= -1; --bad) {
        failure = (void *)(intptr_t)bad;
        for (int off : {30, 31, 33, 58, 18, 1, 2, 60, 4, 62, 84, 80, 56}) {
            fail_at = off;
            ResetMapLookups();
            assert(GetPointHeight(28810, 27310) == 0.0f);
            assert(room_wrk.height_no == 77);
        }
    }
    fail_at = 0;
    floor_ids[0] = 1;
    ResetMapLookups();
    assert(GetPointHeight(28810, 27310) == 0.0f);
    floor_ids[0] = 2;
    ids[1] = 7;
    ResetMapLookups();
    assert(GetPointHeight(28810, 27310) == 0.0f);
    ids[1] = 23;

    // MapCameraCdivideAB + GetMCLocalPosPer bounds, pointer translation, and degeneracy.
    fail_at = 0;
    failure = nullptr;
    rooms[1] = 27; // cam_areas -> {count(2), cam_rec_ok(42), cam_rec_bady(43)}
    count = 2;
    ResetMapLookups();
    u_short xmin = 0, xmax = 0, ymin = 0, ymax = 0;
    assert(MapCameraCdivideAB(42, &xmin, &xmax, &ymin, &ymax, MAP_CAMERA) == 1);
    assert(xmin == 100 && xmax == 300 && ymin == 200 && ymax == 600);
    // Missing data_no must terminate at area count instead of scanning OOB.
    assert(MapCameraCdivideAB(999, &xmin, &xmax, &ymin, &ymax, MAP_CAMERA) == 0);
    // >2 vertical lines must reject without overflowing cmpy[2].
    assert(MapCameraCdivideAB(43, &xmin, &xmax, &ymin, &ymax, MAP_CAMERA) == 0);
    // Invalid dat_addr2 or invalid room areas return cleanly.
    fail_at = 21;
    assert(MapCameraCdivideAB(42, &xmin, &xmax, &ymin, &ymax, MAP_CAMERA) == 0);
    fail_at = 0;

    // GetMCLocalPosPer: valid interpolation, invalid kind, missing camera, degenerate bounds.
    plyr_wrk.bwp[0] = 200.0f;
    plyr_wrk.bwp[2] = 400.0f;
    assert(GetMCLocalPosPer(0, 0, 0xff) == 0.0f);
    assert(GetMCLocalPosPer(42, 4, 0) == 0.0f);
    assert(GetMCLocalPosPer(999, 0, 0) == 0.0f);
    assert(GetMCLocalPosPer(42, 0, 0) == 0.5f);
    cam_areas[1] = 28; // degenerate xmin == xmax == 100
    assert(GetMCLocalPosPer(0, 0, 0xff) == 0.0f);
    assert(GetMCLocalPosPer(42, 0, 0) == 0.0f);
}
"""


def main():
    code = [STUBS, extract_region(ENUMS, "enum MAP_TYPE_CODE", "};") + "};",
            extract_region(SOURCE, "struct MapRoomLookup", "int MissonMapDataLoad("),
            extract_function(SOURCE, "u_char GetDataRoom("),
            extract_function(SOURCE, "u_char GetRoomIdFromRoomNo("),
            extract_region(SOURCE, "static int *GetRoomAreas(", "static u_char GetDataNum(")]
    definitions = SOURCE[SOURCE.index("static int *GetRoomAreas("):]
    for signature in ("u_char PosInAreaJudge0(", "int GetPointRoomNo(",
                      "u_char PosInAreaJudge1(", "static int *MapDebugGetDataRecord(",
                      "int GetPointRoom(", "float GetPointHeight(", "int GetRoomPos(",
                      "static u_char CameraChangeJudgeEach(", "static u_char CameraChangeJudge(",
                      "static u_char HeightChangeJudge(", "static u_short GetNowCameraEach(",
                      "u_char MapCameraCdivideAB("):
        code.append(extract_function(definitions, signature))
    code.append(extract_function(CAMERA_SOURCE, "float GetMCLocalPosPer("))
    with tempfile.TemporaryDirectory(prefix="map-ctrl-") as tmp:
        src = Path(tmp) / "bounds.cpp"
        src.write_text("\n".join([*code, CHECKS]), encoding="utf-8")
        try:
            compile_and_run(Path(tmp), "bounds", [src])
        except subprocess.CalledProcessError as error:
            raise SystemExit(error.stderr) from error
    print("Map controller area bounds passed")


if __name__ == "__main__":
    main()
