#!/usr/bin/env python3
"""Check both EU title menus, their shared settings and the Vita update prompt."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return (ROOT / name).read_text(encoding="utf-8")


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2] + "\n"


class VitaTitle(unittest.TestCase):
    def test_toggle_and_catalogs(self):
        options = read("src/mikupan/ui/mikupan_rml_options.cpp")
        start = options.index('"Original Title Screen"')
        toggle = options[start:options.index('"Mini Map"', start)]
        self.assertIn("title_room_background == 0", toggle)
        self.assertIn("title_room_background = on ? 0 : 1", toggle)
        messages = re.findall(r'"([^"]+)"', toggle)
        self.assertEqual(len(messages), 2)
        for language in ("fr", "de", "es", "it"):
            catalog = read(f"resources/lang/{language}.po")
            for message in messages:
                self.assertRegex(catalog, 'msgid "' + re.escape(message) + '"\nmsgstr "[^"]+"')

    def test_settings_return_and_prompt(self):
        title = read("src/outgame/title.cpp")
        rml = read("src/mikupan/ui/mikupan_rml_title.cpp")
        wait = title.split("case TITLE_WAIT_FROM_IN:", 1)[1].split("case TITLE_TITLE_SEL_BGMREQ:", 1)[0]
        source = r"""
#include <cassert>
enum { TITLE_TITLE, TITLE_TITLE_SEL, TITLE_MODE_SEL, TITLE_WAIT_FROM_IN, TITLE_TITLE_SEL_BGMREQ,
       GAME_MODE_OUTGAME, OUTGAME_MODE_TITLE, OUTGAME_MODE_MODESEL, MS_OPTION, MS_EXIT };
struct { int mode, csr, load_id; } title_wrk;
struct { int mode; } outgame_wrk;
struct { int game_mode = GAME_MODE_OUTGAME; } sys_wrk;
bool settings_from_mode_sel, modern, exit_prompt_open, options, loaded, ready;
int g_title_restore_from_settings, g_title_restored_selection, g_title_input_cooldown_frames;
bool MikuPan_RmlOptionsIsOpen() { return options; }
bool MikuPan_TitleUseRoomBackground() { return modern; }
bool MikuPan_RmlTitleIsAvailable() { return true; }
bool MikuPan_TitleBackgroundRoomReady() { return ready; }
bool IsLoadEnd(int) { return loaded; }
void SeStopAll() {}
void ModeSlctInit(int page, int end) { assert(page == MS_OPTION && end == MS_EXIT); }
void OutGameModeChange(int mode) { outgame_wrk.mode = mode; }
void EAdpcmFadeOut(int) {}
"""
        source += function(rml, "void MikuPan_RmlTitleNotifySettingsOpened(")
        source += function(rml, "int MikuPan_RmlTitleConsumeSettingsReturnSelection(")
        source += function(title, "static int TitleRmlScreenActive(")
        source += function(title, "static void TitleOpenSettingsMode(")
        source += function(title, "static bool TitleCanPromptForUpdate(")
        source += "void finish() { switch (title_wrk.mode) { case TITLE_WAIT_FROM_IN:" + wait + "} }\n"
        source += r"""
int main() {
    for (int i = 0; i < 4; ++i) {
        const bool original = i & 1;
        modern = i & 2;
        outgame_wrk.mode = OUTGAME_MODE_TITLE;
        title_wrk.mode = original ? TITLE_MODE_SEL : TITLE_TITLE_SEL;
        const int before = title_wrk.mode;
        assert(TitleCanPromptForUpdate(before, 0));
        TitleOpenSettingsMode();
        assert(!TitleCanPromptForUpdate(before, 0));
        assert(title_wrk.mode == TITLE_TITLE_SEL_BGMREQ && outgame_wrk.mode == OUTGAME_MODE_MODESEL);
        outgame_wrk.mode = OUTGAME_MODE_TITLE;
        title_wrk.mode = TITLE_WAIT_FROM_IN;
        ready = loaded = false;
        finish();
        assert(title_wrk.mode == TITLE_WAIT_FROM_IN);
        loaded = true;
        finish();
        if (modern) assert(title_wrk.mode == TITLE_WAIT_FROM_IN);
        ready = true;
        finish();
        assert(title_wrk.mode == (original && !modern ? TITLE_MODE_SEL : TITLE_TITLE_SEL));
        assert(title_wrk.csr == (modern ? 3 : original ? 1 : 0));
        assert(MikuPan_RmlTitleConsumeSettingsReturnSelection() == -1);
        exit_prompt_open = true;
        assert(!TitleCanPromptForUpdate(title_wrk.mode, 0));
        exit_prompt_open = false;
        options = true;
        assert(!TitleCanPromptForUpdate(title_wrk.mode, 0));
        options = false;
    }
    title_wrk.mode = TITLE_TITLE;
    assert(!TitleCanPromptForUpdate(TITLE_TITLE, 9));
    assert(TitleCanPromptForUpdate(TITLE_TITLE, 10));
    sys_wrk.game_mode = -1;
    assert(!TitleCanPromptForUpdate(TITLE_TITLE, 10));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "title"
            command = shlex.split(os.environ.get("CXX", "c++"))
            subprocess.run(command + ["-std=c++17", "-x", "c++", "-", "-o", exe],
                           input=source, text=True, check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
