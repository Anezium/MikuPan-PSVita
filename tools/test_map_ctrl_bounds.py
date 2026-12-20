#!/usr/bin/env python3
"""Compile the map controller's area lookups against a small, checked PS2 map."""

from pathlib import Path
import subprocess
import tempfile

from test_vita_opt60_hidden import compile_and_run, extract_function, extract_region


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/ingame/map/map_ctrl.cpp").read_text(encoding="utf-8")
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
struct { u_char camera_no, camera_bno, height_no, height_num; } room_wrk;
struct { struct { u_char room_no; } pr_info; struct { float pos[3]; } move_box; } plyr_wrk;
u_char gtmp_cam_type, gtmp_room;
u_short gtmp_cam_no;
u_char GetDoorDataRoom(u_char) { std::abort(); }
u_char GetRoomIdFromRoomNo(u_char, u_char room) { assert(room != 0xff); return 23; }
int GetPointRoomNo(u_short, u_short) { return 0xff; }

// Only two records exist. All other slots (including 256) translate to a trap.
int rooms[] = {2, 3}, areas[257] = {4, 5, 6}, count = 2;
u_char ids[] = {1, 23}, squares[] = {2, 7, 8};
int records[][3] = {{10, 17, 18}, {10, 17, 18}}, shapes[] = {0, 1};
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
}
"""


def main():
    code = [STUBS, extract_region(ENUMS, "enum MAP_TYPE_CODE", "};") + "};",
            extract_region(SOURCE, "struct MapRoomLookup", "int MissonMapDataLoad("),
            extract_function(SOURCE, "u_char GetDataRoom("),
            extract_region(SOURCE, "static int *GetRoomAreas(", "static u_char GetDataNum(")]
    definitions = SOURCE[SOURCE.index("static int *GetRoomAreas("):]
    for signature in ("u_char PosInAreaJudge1(", "static int *MapDebugGetDataRecord(",
                      "int GetPointRoom(", "float GetPointHeight(", "int GetRoomPos(",
                      "static u_char CameraChangeJudgeEach(", "static u_char CameraChangeJudge(",
                      "static u_char HeightChangeJudge(", "static u_short GetNowCameraEach("):
        code.append(extract_function(definitions, signature))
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
