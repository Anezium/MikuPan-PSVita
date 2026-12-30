#!/usr/bin/env python3
"""Exercise Vita scheduling, EventSceneCtrl and SCN playback with host draw spies."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

from test_vita_opt60_hidden import extract_function, extract_region

ROOT = Path(__file__).resolve().parents[1]


def read(path):
    return (ROOT / "src" / path).read_text(encoding="utf-8")


def main():
    loop = read("main/main.cpp")
    scene = read("graphics/scene/scene.cpp")
    screen = read("graphics/graph2d/effect_scr.cpp")
    event = read("ingame/event/ev_main.cpp")
    fod = read("graphics/scene/fod.cpp")
    code = [
        extract_function(loop, "static int MikuPan_PacingKey("),
        extract_function(loop, "static bool MikuPan_FullSpeedEligible("),
        extract_function(screen, "void InitEffectScrEF("),
        extract_region(screen, "static float overlap_position", "void SetForcusDepth("),
        extract_function(screen, "void SetFocus1("),
        extract_function(fod, "int FodNextFrame("),
        extract_function(fod, "void FodSetFrame("),
        extract_function(fod, "void FodSetEffect("),
        extract_function(fod, "void FodSetEffectParam("),
        extract_function(scene, "u_int GetPrefixNo("),
        extract_function(scene, "void SceneSetFadeMdlEffect("),
        extract_function(scene, "static void SceneAdvanceTexture("),
        extract_function(scene, "bool SceneNeedsOverlapCapture("),
        extract_function(scene, "void SceneRenewEnvironment("),
        extract_function(scene, "void SceneDrawRoom("),
        extract_function(scene, "void SceneDrawOtherMdl("),
        extract_function(scene, "void SceneDrawManMdl("),
        extract_function(scene, "void SceneDraw("),
        extract_function(scene, "void SceneReleaseEffect("),
        extract_function(scene, "int SceneIsEnd("),
        extract_function(event, "int EventSceneCtrl("),
        "void run_frame() {",
        extract_region(loop, "    const bool eligible = MikuPan_FullSpeedEligible();",
                       "    MikuPan_EndFrame();\n\n    MikuPan_FrameLimiter_Wait"),
        "}",
    ]
    with tempfile.TemporaryDirectory(prefix="vita-cutscene-") as tmp:
        (Path(tmp) / "cutscene.inc").write_text("\n".join(code), encoding="utf-8")
        exe = Path(tmp) / "cutscene"
        command = shlex.split(os.environ.get("CXX", "c++"))
        command += ["-std=gnu++20", "-O2", "-UNDEBUG", "-fno-strict-aliasing",
                    "-DBUILD_EU_VERSION", "-Wno-write-strings", "-Wno-narrowing",
                    "-I", tmp, "-I", "sdk", "-I", "src", "-I", "vita/gpu_gxm"]
        if os.environ.get("MIKUPAN_SANITIZE"):
            command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
                        "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
        subprocess.run(command + ["tools/test_vita_cutscene.cpp", "-o", str(exe)],
                       cwd=ROOT, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
