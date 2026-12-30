#!/usr/bin/env python3
"""Run the EU first-person controller and drama requests at both Vita tick cadences."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


ROOT = Path(os.environ.get("MIKUPAN_ROOT", Path(__file__).resolve().parents[1]))

STUBS = r'''
#include <cassert>
#include <cstdlib>
#include <cmath>
#include <vector>
#include "typedefs.h"
#define __vita__ 1
int look_requests;
void MikuPan_FinderMouseRequest() { ++look_requests; }
int MikuPan_FinderMouseConsume(float*,float*) { return 0; }
float MikuPan_FinderMouseSensitivity() { return 1; }
float SgAtan2f(float y,float x) { return atan2f(y,x); }
'''

CHECKS = r'''
SYS_WRK sys_wrk{};
INGAME_WRK ingame_wrk{};
PLYR_WRK plyr_wrk{};
SgCAMERA camera{};
PAD_STRUCT pad[2]{};
DOOR_OPEN_CTRL door_open_ctrl{};
u_short *key_now[32]{};
u_short drm_cam_no[12]{};
u_short shot[] = {7,0xffff};
u_short *dc_no_tbl0[] = {shot}, *dc_no_tbl1[] = {shot};
u_short *dc_no_tbl2[] = {shot}, *dc_no_tbl3[] = {shot};
int MikuPan_KeyProfileUsesFinderReverseY() { return 0; }
void GetMoveSpeed(float*) { std::abort(); }
u_char PlyrMoveStaChk(float) { std::abort(); }
float GetPlyrSpd() { std::abort(); }
void sceVu0AddVector(float *a,float *b,float *c) {
    for (int i=0;i<4;i++) a[i]=b[i]+c[i];
}
void sceVu0SubVector(float *a,float *b,float *c) {
    for (int i=0;i<4;i++) a[i]=b[i]-c[i];
}
void sceVu0CopyVector(float *a,float *b) {
    for (int i=0;i<4;i++) a[i]=b[i];
}
void RotFvector(float *rot,float *v) {
    assert(rot[0]==0 && v[0]==0);
    v[0]=sinf(rot[1])*v[2];
    v[2]*=cosf(rot[1]);
}

void tick(int mode, int player=PMODE_NORMAL, bool own=true) {
    ingame_wrk.mode=mode;
    plyr_wrk.mode=player;
    ++sys_wrk.count;
    MikuPan_FirstPersonBeginFrame();
    assert(MikuPan_FirstPersonCameraCtrl()==own);
    assert(MikuPan_FirstPersonActive()==own);
    assert(MikuPan_FirstPersonShouldUseCameraSpotlight()==own);
    assert(MikuPan_FirstPersonUseFinderFog()==own);
}

std::vector<float> traverse(int ticks_per_frame) {
    MikuPan_FirstPersonSetEnabled(0);
    plyr_wrk={};
    MikuPan_FirstPersonSetEnabled(1);
    mikupan_first_person_eye_forward=0;
    plyr_wrk.bwp[1]=-150;
    look_requests=0;
    tick(INGAME_MODE_NOMAL);
    tick(INGAME_MODE_AREA_MOVE);
    plyr_wrk.sta=8;
    door_open_ctrl.stts=1;
    plyr_wrk.move_box.rot[1]=0.5f;
    std::vector<float> samples;
    for (int frame=0; frame<10/ticks_per_frame; ++frame) {
        for (int t=0; t<ticks_per_frame; ++t) {
            // At 30 FPS only the second tick is presented.
            int step=frame*ticks_per_frame+t;
            plyr_wrk.bwp[0]=100+step*5;
            tick(INGAME_MODE_NOMAL, PMODE_ANIME);
            assert(!MikuPan_FirstPersonShouldBlockSpotMove());
            assert(MikuPan_FirstPersonShouldHidePlayerModel());
            if (!step) assert(camera.p[0]==0 && camera.i[0]==0);
        }
        samples.push_back(camera.p[0]);
    }
    assert(samples.back()>100 && samples.back()<145 && look_requests==1);
    assert(camera.p[1]==-mikupan_first_person_eye_height);
    assert(camera.i[0]>camera.p[0]);
    door_open_ctrl.stts=0;
    plyr_wrk.sta=0;
    plyr_wrk.move_box.pos[0]=145;
    tick(INGAME_MODE_NOMAL);
    assert(camera.p[0]>samples.back() && camera.p[0]<145 && look_requests==2);
    return samples;
}

int main() {
    auto full=traverse(1), half=traverse(2);
    for (size_t i=0; i<half.size(); ++i) assert(half[i]==full[i*2+1]);

    ReqDramaCamera(1,0,0);
    tick(INGAME_MODE_EVENT,PMODE_MSG_DISP); // locked door
    tick(INGAME_MODE_GET_ITEM,PMODE_MSG_DISP);
    tick(INGAME_MODE_SPECIAL_EVENT,PMODE_MSG_DISP); // inherited close-up
    assert(look_requests==2 && !MikuPan_FirstPersonShouldBlockSpotMove());
    ReqDramaCamera(1,0,0); // replace it without an intervening idle tick
    tick(INGAME_MODE_SPECIAL_EVENT,PMODE_MSG_DISP,false);
    assert(!MikuPan_FirstPersonShouldHidePlayerModel());
    ClearDramaCamReq();
    tick(INGAME_MODE_SPECIAL_EVENT,PMODE_MSG_DISP);
    assert(camera.p[0]==145);
    tick(INGAME_MODE_NOMAL,PMODE_FINDER_IN);
    tick(INGAME_MODE_NOMAL,PMODE_FINDER,false);
    assert(MikuPan_FirstPersonShouldHidePlayerModel());
    tick(INGAME_MODE_NOMAL,PMODE_FINDER_END);
    tick(INGAME_MODE_NOMAL,PMODE_DMG,false);
    tick(INGAME_MODE_NOMAL);

    // Event cutscenes skip CameraMain, including its BeginFrame reset.
    ingame_wrk.mode=INGAME_MODE_EVENT;
    ingame_wrk.stts=INGAME_STTS_CAMERA_LOCK;
    ++sys_wrk.count;
    assert(!MikuPan_FirstPersonActive() && !MikuPan_FirstPersonShouldHidePlayerModel());
    assert(!MikuPan_FirstPersonShouldUseCameraSpotlight() && !MikuPan_FirstPersonUseFinderFog());
    ingame_wrk.stts=0;
    ReqDramaCamera(1,0,0);
    tick(INGAME_MODE_SPECIAL_EVENT,PMODE_NORMAL,false);
    ClearDramaCamReq();

    traverse(1);
    plyr_wrk.sta=8;
    door_open_ctrl.stts=1;
    plyr_wrk.bwp[0]=1100;
    plyr_wrk.move_box.rot[1]=0;
    tick(INGAME_MODE_NOMAL,PMODE_ANIME);
    assert(camera.p[0]==1100 && camera.i[0]==1100);
    traverse(2);
    // Reload during residual door easing, no explicit first-person toggle.
    sys_wrk.count+=90;
    plyr_wrk={};
    plyr_wrk.move_box.pos[0]=320;
    tick(INGAME_MODE_NOMAL);
    assert(camera.p[0]==320 && camera.i[0]==320);
    traverse(1);
    ++sys_wrk.count;
    MikuPan_FirstPersonBeginFrame(); // SaveCamChk returned early
    tick(INGAME_MODE_NOMAL);
    assert(camera.p[0]==145);
}
'''


class FirstPersonTest(unittest.TestCase):
    def test_camera(self):
        src = ROOT / "src"
        controller = (src / "mikupan/gameplay/mikupan_first_person.cpp").read_text(encoding="utf-8")
        camera = (src / "ingame/camera/camera.cpp").read_text(encoding="utf-8")
        unit = (src / "ingame/plyr/unit_ctl.cpp").read_text(encoding="utf-8")
        # Strip the SDL and renderer interfaces. Use the real game types,
        # controller, angle wrapping and camera request lifecycle.
        controller = controller.replace('#include "mikupan/io/mikupan_controller.h"', '')
        controller = controller.replace('#include "graphics/graph3d/sglib.h"', '')
        source = (STUBS + controller
                  + unit[unit.index("void RotLimitChk("):unit.index("float GetTrgtRotY(")]
                  + camera[camera.index("static u_char drm_cam_req"):camera.index("u_char DBG_cam_id")]
                  + camera[camera.index("void ReqDramaCamera("):camera.rindex("MIKUPAN_NAMESPACE_END")]
                  + CHECKS)
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "test"
            cmd = shlex.split(os.environ.get("CXX", "c++"))
            cmd += ["-std=gnu++20", "-O1", "-UNDEBUG", "-DBUILD_EU_VERSION",
                    "-idirafter", ROOT / "src", "-idirafter", ROOT / "sdk"]
            if flags := os.environ.get("MIKUPAN_SANITIZE"):
                cmd += ["-fsanitize=" + flags, "-fno-sanitize-recover=all",
                        "-fno-omit-frame-pointer", "-no-pie"]
            subprocess.run(cmd + ["-x", "c++", "-", "-o", exe], cwd=tmp,
                           input=source, text=True, check=True)
            subprocess.run([exe], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
