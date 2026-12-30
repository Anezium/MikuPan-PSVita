#!/usr/bin/env python3
"""Host-only launch checks. Never build, start Vita3K or touch a VitaFS."""

import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch

import compile_shaders_gxp as compiler


class CompilerLaunchTest(unittest.TestCase):
    def test_legacy_bundle(self):
        with patch.dict(os.environ, {}, clear=True):
            emu, fs = compiler.emulator_paths(compiler.parse_args([]))
        app = compiler.EMU_ROOT / "app"
        self.assertEqual(emu, app / "Vita3K.app/Contents/MacOS/Vita3K")
        self.assertEqual(fs, app / "portable/fs")
        cfg = app / "portable/config.yml"
        with patch.object(Path, "write_text") as write:
            cmd = compiler.emulator_command(emu, fs, cfg, False)
        write.assert_not_called()
        self.assertEqual(cmd, [str(emu), "-r", "FFVSSH001", "-B", "Vulkan",
                               "-c", str(cfg), "-f", "-w", "-l", "2"])

    def test_overrides_and_portable_default(self):
        with patch.dict(os.environ, {"MIKUPAN_VITA3K_EXE": "My Folder/Vita3K.exe",
                                     "MIKUPAN_VITA3K_PREF_PATH": "My Files/fs"}):
            emu, fs = compiler.emulator_paths(compiler.parse_args([]))
            self.assertEqual(emu, Path("My Folder/Vita3K.exe").resolve())
            self.assertEqual(fs, Path("My Files/fs").resolve())
            args = compiler.parse_args(["--vita3k", "alt/Vita3K.exe", "--vita3k-pref-path", "alt/fs"])
            self.assertEqual(compiler.emulator_paths(args),
                             (Path("alt/Vita3K.exe").resolve(), Path("alt/fs").resolve()))
            del os.environ["MIKUPAN_VITA3K_PREF_PATH"]
            self.assertEqual(compiler.emulator_paths(compiler.parse_args([]))[1],
                             emu.parent / "portable/fs")

    def test_wsl_launch(self):
        exe = r"D:\Tools & Games\Vita3K.exe"
        win_fs = r"D:\Private FS\日本語"
        win_cfg = win_fs + r"\ffv-shadertool.lock\config.yml"
        with patch.object(compiler.sys, "platform", "linux"), \
                patch.object(compiler.subprocess, "check_output",
                             side_effect=["/mnt/d/Tools & Games/Vita3K.exe\n", win_fs + "\n", win_cfg + "\n"]) as convert, \
                patch.object(Path, "write_text") as write:
            args = compiler.parse_args(["--vita3k", exe, "--vita3k-pref-path", "/mnt/d/Private FS/日本語"])
            emu, fs = compiler.emulator_paths(args)
            cfg = fs / "ffv-shadertool.lock/config.yml"
            cmd = compiler.emulator_command(emu, fs, cfg, True)
        self.assertEqual([c.args[0] for c in convert.call_args_list],
                         [["wslpath", "-u", exe], ["wslpath", "-w", str(fs)], ["wslpath", "-w", str(cfg)]])
        self.assertEqual(cmd, [str(emu), "--frontend", "sdl", "-r", "FFVSSH001",
                               "-B", "Vulkan", "-c", win_cfg, "-f", "-w", "-l", "2"])
        self.assertEqual(json.loads(write.call_args.args[0].split(": ", 1)[1]), win_fs)

    def test_native_windows_launch(self):
        emu = Path("Private folder/Vita3K.EXE")
        fs = emu.parent / "portable/fs"
        cfg = fs / "ffv-shadertool.lock/config.yml"
        with patch.object(compiler.sys, "platform", "win32"), \
                patch.object(compiler, "wslpath") as convert, patch.object(Path, "write_text") as write:
            cmd = compiler.emulator_command(emu, fs, cfg, True)
        convert.assert_not_called()
        self.assertEqual(cmd[:3], [str(emu), "--frontend", "sdl"])
        self.assertEqual(cmd[cmd.index("-c") + 1], str(cfg))
        self.assertEqual(json.loads(write.call_args.args[0].split(": ", 1)[1]), str(fs))

    def test_invalid_pref_path_stops_before_build(self):
        private = compiler.PORT_ROOT.parent / "Private folder"
        with patch.object(compiler.subprocess, "run") as run:
            for fs, checks, message in (
                (compiler.PORT_ROOT / "portable/fs", [True], "outside the repository"),
                (private / "fs", [True, False, False], "Missing libshacccg"),
            ):
                with self.subTest(fs=fs), patch.object(Path, "is_file", side_effect=checks), \
                        self.assertRaisesRegex(SystemExit, message):
                    compiler.main(["--vita3k", str(private / "Vita3K.exe"), "--vita3k-pref-path", str(fs)])
            run.assert_not_called()

    def test_windows_without_native_sdk(self):
        with patch.dict(os.environ, {}, clear=True), patch.object(compiler.sys, "platform", "win32"), \
                patch.object(Path, "is_file", side_effect=[True, True, False]), \
                patch.object(compiler.shutil, "which", return_value="wsl.exe"), \
                patch.object(compiler.subprocess, "run") as run:
            run.return_value.returncode = 17
            self.assertEqual(compiler.main(["--vita3k", "../Private folder/Vita3K.exe"]), 17)
        exe = Path("../Private folder/Vita3K.exe").resolve()
        run.assert_called_once_with(["wsl.exe", "--exec", "python3", "-B", "tools/compile_shaders_gxp.py",
                                     "--vita3k", str(exe), "--vita3k-pref-path", str(exe.parent / "portable/fs")],
                                    cwd=compiler.PORT_ROOT)


if __name__ == "__main__":
    unittest.main()
