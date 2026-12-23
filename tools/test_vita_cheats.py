#!/usr/bin/env python3
"""Exercise the cheats menu, costume choice, shutter and damage paths, in a normal and a QA build."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


def snippets(src):
    def block(path, start, end):
        body = (src / path).read_text(encoding="utf-8")
        i = body.index(start)
        return body[i:body.index(end, i + len(start))]

    plyr = "ingame/plyr/plyr_ctl.cpp"
    yield block(plyr, "u_char charge_max_tbl[]", "float photo_dist_ratio[]")
    yield block(plyr, "void ReqPlyrHPdown(", "void PlyrSpotLightOnChk(")
    yield "static void FinderEndSet() {}\n"
    yield block("ingame/enemy/move_ctl.cpp", "void EJob06C(MOVE_BOX *mb)\n{", "void EJob06D(")
    yield block(plyr, "u_short PhotoDmgChkSub(ENE_WRK *ew)\n{", "void PhotoPointSet(")
    yield block(plyr, "u_short PhotoDmgChk()\n{", "u_short PhotoDmgChkSub(")
    yield block(plyr, "void PlyrPhotoChk()\n{", "void EneFrameHitChk(")
    yield block("ingame/enemy/ene_ctl.cpp", "u_char EneDmgChk(ENE_WRK *ew)\n{",
                "u_char PlyrOutAreaChk(")
    yield block("mikupan/ui/mikupan_rml_options.cpp", "bool InStory(void)", "Page SpecialPage(")
    # The costume that is loaded must go through the setting.
    yield "static int LoadedCostume() { char pk2_id; int costume = 0;"
    yield block("graphics/motion/mdlwork.cpp", "        costume = MikuPanCheats::Costume(", "    }")
    yield "wanted = costume; return pk2_id; }"


def main():
    root = Path(__file__).resolve().parents[1]
    src = root / "src"
    with tempfile.TemporaryDirectory(prefix="vita-cheats-") as tmp:
        directory = Path(tmp)
        (directory / "playtest.inc").write_text("\n".join(snippets(src)), encoding="utf-8")
        flags = shlex.split(os.environ.get("CXX", "c++"))
        flags += ["-std=gnu++20", "-O1", "-fno-strict-aliasing", "-fsigned-char",
                  "-fwrapv", "-UNDEBUG", "-DBUILD_EU_VERSION", "-I", src,
                  "-I", src.parent / "sdk", "-I", directory]
        if os.environ.get("MIKUPAN_SANITIZE"):
            flags += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
                      "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
        for private in (False, True):
            out = directory / ("qa" if private else "public")
            defs = ["-DMIKUPAN_VITA_QA=1"] if private else []
            subprocess.run(flags + defs + [Path(__file__).with_suffix(".cpp"),
                                           src / "mikupan/gameplay/mikupan_cheats.cpp", "-o", out],
                           check=True)
            subprocess.run([out], cwd=directory, check=True)


if __name__ == "__main__":
    main()
