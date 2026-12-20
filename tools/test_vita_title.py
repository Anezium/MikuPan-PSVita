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

    def test_eu_data_errors(self):
        for language in ("fr", "de", "es", "it"):
            catalog = read(f"resources/lang/{language}.po")
            for prefix in ("The game data that was found is not ", "That disc image is not ",
                           "That IMG_HD.BIN is not from "):
                message = prefix + "Project Zero EU (SLES-50821)."
                matches = re.findall('msgid "' + re.escape(message) + '"\nmsgstr "([^"]+)"', catalog)
                self.assertEqual(len(matches), 1, (language, message))
                self.assertNotEqual(message, matches[0])
                self.assertIn("Project Zero EU (SLES-50821)", matches[0])
        self.assertIn('msgstr "Nativ (960 x 544)"', read("resources/lang/de.po"))

    def test_vita_release_version_and_title_credit(self):
        cmake = read("vita/CMakeLists.txt")
        audit = read("tools/audit_vita_release.py")
        title = read("src/mikupan/ui/mikupan_rml_title.cpp")
        self.assertIn('set(VITA_VERSION "02.00")', cmake)
        self.assertIn('EU_VERSION = "02.00"', audit)
        self.assertIn('"MikuPan v1.0.0+ (5a11cd66)<br/>"', title)
        self.assertIn('"PSVita Port by Anezium v%s<br/>"', title)
        self.assertNotIn("v%s Beta", title)

    def test_settings_return_and_prompt(self):
        title = read("src/outgame/title.cpp")
        rml = read("src/mikupan/ui/mikupan_rml_title.cpp")
        enums = read("sdk/enums.h")
        header = read("src/outgame/title.h")
        commands = read("src/mikupan/ui/mikupan_rml_title.h")
        source = [
            enums[enums.index("enum TITLE_MODE {"):enums.index("enum MAP_TYPE_CODE {")],
            header[header.index("typedef struct {"):header.index("} TTL_DSP_WRK;") + len("} TTL_DSP_WRK;")],
            commands[commands.index("#define MIKUPAN_RML_TITLE_COMMAND_NONE"):
                     commands.index("int MikuPan_RmlTitleIsAvailable")],
        ]
        for name in ("void MikuPan_RmlTitleNotifySettingsOpened", "int MikuPan_RmlTitleConsumeSettingsReturnSelection",
                     "int MikuPan_RmlTitleIsInputCooldownActive"):
            source.append(function(rml, name + "("))
        for name in ("static int TitleRmlScreenActive", "static int TitleRmlMenuCommandSelection",
                     "static int TitleRmlVisualSelectionToTitleSelection", "static int TitleRmlCommandConfirmsOriginalMenuItem",
                     "static void TitleOpenSettingsMode", "static int TitleConfirmSettingsOrExit",
                     "static bool TitleCanPromptForUpdate", "static void TitleExitPrompt", "void TitleWaitMode",
                     "static bool TitleMenuInputBlocked", "void TitleStartSlctYW", "void TitleSelectModeYW"):
            source.append(function(title, name + "("))
        # Include the following case so a fallthrough really executes it.
        source.append("void finish() { switch (title_wrk.mode) {\n" +
                      title[title.index("case TITLE_INIT_FROM_IN_BGMREQ:"):title.index("case TITLE_TITLE_SEL_INIT:")] +
                      "} }\n")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "title"
            (Path(tmp) / "title_types.inc").write_text("\n".join(source[:3]), encoding="utf-8")
            (Path(tmp) / "title_menu.inc").write_text("\n".join(source[3:]), encoding="utf-8")
            command = shlex.split(os.environ.get("CXX", "c++"))
            command += ["-std=c++17", "-O1", "-UNDEBUG", "-I", tmp]
            if os.environ.get("MIKUPAN_SANITIZE"):
                command += ["-fsanitize=" + os.environ["MIKUPAN_SANITIZE"],
                            "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
            subprocess.run(command + [str(Path(__file__).with_suffix(".cpp")), "-o", exe], check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
