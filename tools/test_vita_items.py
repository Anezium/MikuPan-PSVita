#!/usr/bin/env python3
"""Exercise the room item lists, targeting and sparkle history on the host."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent
SRC = Path(os.environ.get("MIKUPAN_ROOT", TOOLS.parent)) / "src"


def generate(folder):
    def definition(filename, name):
        source = (SRC / filename).read_text(encoding="utf-8")
        end = "} " + name + ";"
        stop = source.index(end)
        return source[source.rindex("typedef struct {", 0, stop):stop + len(end)] + "\n"

    def function(filename, signature):
        source = (SRC / filename).read_text(encoding="utf-8")
        start = source.index(signature + "\n{")
        return source[start:source.index("\n}", start) + 2] + "\n"

    header = "ingame/map/item_ctl.h"
    types = (definition(header, "MAP_ITEM_DAT") + definition(header, "MAP_FILE_DAT")
             + definition("ingame/ig_glob_types.h", "ITEM_DISP_WRK"))
    routines = [
        ("ingame/menu/item.cpp", "static void ResetItemDisplayWork()"),
        ("ingame/map/item_ctl.cpp", "void SetItemDispData(u_char id)"),
        ("ingame/map/item_ctl.cpp", "void ItemDispCtrl()"),
        ("ingame/map/item_ctl.cpp", "int GetMapItemJudge()"),
        ("ingame/plyr/plyr_ctl.cpp", "u_char NeckTargetItemChk(sceVu0FVECTOR p)"),
        ("graphics/graph2d/effect_oth.cpp", "void CheckItemEffect()"),
    ]
    (folder / "items_types.inc").write_text(types, encoding="utf-8")
    (folder / "items.inc").write_text("".join(function(*r) for r in routines), encoding="utf-8")


class ItemDisplayTest(unittest.TestCase):
    def test_room_refresh_order(self):
        area = (SRC / "ingame/map/map_area.cpp").read_text(encoding="utf-8")
        clear = area.split("void ClearDispRoom(int wrk_no)\n{", 1)[1].split("\n}", 1)[0]
        self.assertLess(clear.index("room_wrk.disp_no[wrk_no] = 0xff;"),
                        clear.index("SetItemDispData((u_char)wrk_no);"))
        game = (SRC / "ingame/ingame.cpp").read_text(encoding="utf-8")
        hidden = game.index("room_wrk.disp_no[1] = 0xff;", game.index("const bool hide_next_room"))
        draw = game.index("gra2dDraw(GRA2D_CALL_IG2);", hidden)
        restore = game.index("room_wrk.disp_no[1] = tmp_room_no;", draw)
        self.assertLess(game.index("SetItemDispData(1);", hidden), draw)
        self.assertLess(game.index("SetItemDispData(1);", restore), game.index("AnaPonChk();", restore))

    def test_room_changes_and_capacity(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            generate(folder)
            exe = folder / "test-items"
            command = shlex.split(os.environ.get("CXX", "c++")) + ["-std=c++17", "-O1"]
            if flags := os.environ.get("MIKUPAN_SANITIZE"):
                command += ["-fsanitize=" + flags, "-fno-sanitize-recover=all"]
            subprocess.run(command + ["-I", folder, TOOLS / "test_vita_items.cpp", "-o", exe], check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
