#!/usr/bin/env python3
"""Build ffv_shadertool.vpk and compile vita/shaders/*.cg -> *.gxp via local Vita3K."""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import zipfile
from pathlib import Path, PureWindowsPath

PORT_ROOT = Path(__file__).resolve().parent.parent
SHADER_DIR = PORT_ROOT / "vita" / "shaders"
TOOL_SRC = PORT_ROOT / "tools" / "shadertool"
EMU_ROOT = Path(os.environ.get("FFV_VITA3K_ROOT", Path.home() / "vita-j0/madness-spike/amr-vita3k"))
TITLE_ID = "FFVSSH001"
VITASDK = Path(os.environ.get("VITASDK", Path.home() / "vitasdk"))

OPAQUE_MUST_NOT_DISCARD = {"clear_f", "sprite_fast_f", "mesh_opaque_fast_f", "mesh_opaque_spot1_f", "mesh_opaque_spot2_f", "mesh_opaque_spot_f", "mesh_opaque_f", "shadow_sil_f", "postprocess_fast_f", "postprocess_f"}
OPAQUE_MUST_NOT_DISCARD.update({"finder_blur_prefilter_f", "finder_blur_composite_f",
                                "finder_dither_boost_f", "postprocess_negative_f", "postprocess_band_f"})
OPAQUE_MUST_NOT_DISCARD.update({"untex_positive_f", "postprocess_invert128_f"})
OPAQUE_MUST_NOT_DISCARD.update({"heat_pair_f"})
OPAQUE_MUST_NOT_DISCARD.update({
    "hall_blur_pair_f",
    "mesh_opaque_spot1du_f",
    "mesh_opaque_spot2du_f_t1", "mesh_opaque_fast_f_t2", "mesh_opaque_fast_tex0_f",
    "mesh_opaque_spot2du_f",
    "mesh_opaque_spot2su_f",
    "mesh_opaque_spot3du_f",
    "mesh_opaque_spot3su_f",
    "postprocess_grade_f",
    "movie_yuv_f",
    "shadow_recv_f",
})


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="Use a private Vita3K installation outside Git with your own "
               "libshacccg.suprx in ur0/data or ur0/data/external. Under WSL, "
               "Windows drive paths and /mnt paths are both accepted. Windows "
               "uses the default WSL distribution if no native VitaSDK is configured.")
    parser.add_argument("--vita3k", metavar="EXE", default=os.environ.get("MIKUPAN_VITA3K_EXE"),
                        help="Vita3K executable (MIKUPAN_VITA3K_EXE, otherwise the FFV_VITA3K_ROOT macOS bundle)")
    parser.add_argument("--vita3k-pref-path", metavar="DIR", default=os.environ.get("MIKUPAN_VITA3K_PREF_PATH"),
                        help="VitaFS root containing ux0 and ur0 (MIKUPAN_VITA3K_PREF_PATH, otherwise portable/fs)")
    return parser.parse_args(argv)


def wslpath(flag, path):
    try:
        return subprocess.check_output(["wslpath", flag, str(path)], encoding="utf-8").rstrip("\r\n")
    except (OSError, subprocess.CalledProcessError) as exc:
        sys.exit(f"Cannot translate {path} with wslpath. Run Windows Vita3K from Windows or WSL: {exc}")


def host_path(value):
    if sys.platform == "linux" and PureWindowsPath(value).is_absolute():
        value = wslpath("-u", value)
    return Path(value).expanduser().resolve()


def emulator_paths(args):
    emu = (host_path(args.vita3k) if args.vita3k else
           EMU_ROOT / "app" / "Vita3K.app" / "Contents" / "MacOS" / "Vita3K")
    base = emu.parent
    if base.parts[-2:] == ("Contents", "MacOS"):
        base = base.parents[2]
    fs = base / "portable" / "fs"
    if args.vita3k or args.vita3k_pref_path:
        fs = host_path(args.vita3k_pref_path or fs)
    return emu, fs


def emulator_command(emu, fs, cfg, custom_config):
    windows = emu.suffix.lower() == ".exe"

    def native(path):
        return wslpath("-w", path) if windows and sys.platform == "linux" else str(path)

    if custom_config:
        # Vita3K reads pref-path from YAML. Never rewrite the user's portable config.
        cfg.write_text("pref-path: " + json.dumps(native(fs), ensure_ascii=False) + "\n", encoding="utf-8")
    cmd = [str(emu)]
    if windows:
        cmd += ["--frontend", "sdl"]
    return cmd + ["-r", TITLE_ID, "-B", "Vulkan", "-c", native(cfg), "-f", "-w", "-l", "2"]


def main(argv=None) -> int:
    args = parse_args(argv)
    emu, fs = emulator_paths(args)
    if not emu.is_file():
        sys.exit(f"Vita3K not found at {emu}. Set --vita3k or MIKUPAN_VITA3K_EXE.")

    custom = bool(args.vita3k or args.vita3k_pref_path)
    if custom:
        if fs == PORT_ROOT or PORT_ROOT in fs.parents:
            sys.exit("Use a private Vita3K pref-path outside the repository.")
        if not any((fs / "ur0" / "data" / sub / "libshacccg.suprx").is_file()
                   for sub in ("external", "")):
            sys.exit(f"Missing libshacccg.suprx under {fs / 'ur0/data'} or its external directory.")

    if sys.platform == "win32" and not (VITASDK / "share/vita.toolchain.cmake").is_file():
        if "VITASDK" in os.environ or not shutil.which("wsl.exe"):
            sys.exit("Missing native VitaSDK. Set VITASDK to its root or run the script in WSL.")
        # Pass Windows paths as separate arguments. The WSL process owns the build.
        cmd = ["wsl.exe", "--exec"]
        if os.environ.get("FFV_SHADER_BUILD_DIR"):
            cmd += ["env", f"FFV_SHADER_BUILD_DIR={host_path(os.environ['FFV_SHADER_BUILD_DIR'])}"]
        cmd += ["python3", "-B", "tools/compile_shaders_gxp.py",
                "--vita3k", str(emu), "--vita3k-pref-path", str(fs)]
        return subprocess.run(cmd, cwd=PORT_ROOT).returncode

    build_dir = host_path(os.environ.get("FFV_SHADER_BUILD_DIR",
                                         Path.home() / "vita-j0/fatal-frame/build/shadertool"))
    env = os.environ.copy()
    env["VITASDK"] = str(VITASDK)
    env["PATH"] = f"{VITASDK / 'bin'}{os.pathsep}{env.get('PATH', '')}"

    build_dir.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            "cmake",
            "-S", str(TOOL_SRC),
            "-B", str(build_dir),
            "-G", "Ninja",
            f"-DCMAKE_TOOLCHAIN_FILE={VITASDK}/share/vita.toolchain.cmake",
        ],
        check=True,
        env=env,
    )
    subprocess.run(["cmake", "--build", str(build_dir)], check=True, env=env)
    vpk = build_dir / "ffv_shadertool.vpk"
    if not vpk.exists():
        sys.exit(f"Missing {vpk}")

    lock = fs / "ffv-shadertool.lock" if custom else EMU_ROOT / "amr-run.lock"
    cfg = lock / "config.yml" if custom else fs.parent / "config.yml"
    try:
        lock.mkdir()
    except FileExistsError:
        sys.exit(f"Vita3K lock held: {lock}")

    proc = None
    app_dir = fs / "ux0" / "app" / TITLE_ID
    installed = False
    try:
        cmd = emulator_command(emu, fs, cfg, custom)
        if app_dir.exists():
            if custom:
                sys.exit(f"Refusing to overwrite an existing shader tool at {app_dir}")
            shutil.rmtree(app_dir)
        app_dir.mkdir(parents=True)
        installed = True
        with zipfile.ZipFile(vpk) as z:
            z.extractall(app_dir)

        data_dir = fs / "ux0" / "data" / "MikuPan"
        log_path = data_dir / "shadertool.log"
        if log_path.exists():
            log_path.unlink()

        emu_log = build_dir / "vita3k.log"
        with emu_log.open("w") as out:
            t0 = time.monotonic()
            cwd = emu.parent if emu.suffix.lower() == ".exe" else build_dir
            proc = subprocess.Popen(cmd, stdout=out, stderr=subprocess.STDOUT, cwd=cwd)
            reached = False
            while time.monotonic() - t0 < 60.0 and proc.poll() is None:
                if log_path.exists() and "ffv_shadertool done" in log_path.read_text(errors="replace"):
                    reached = True
                    break
                time.sleep(0.5)
            if reached:
                time.sleep(1.0)

        if not log_path.exists():
            sys.exit(f"No shadertool.log produced; check {emu_log}")
        log_text = log_path.read_text(errors="replace")
        print(log_text)
        m = re.search(r"ffv_shadertool done ok=(\d+)/(\d+)", log_text)
        if not m or m.group(1) != m.group(2):
            sys.exit("One or more shaders failed to compile!")

        out_dir = data_dir / "shaders"
        manifest = {"shaders": {}}
        for line in log_text.splitlines():
            om = re.match(r"OK\s+(\S+)\s+bytes=(\d+)\s+discard=(\d+)", line.strip())
            if not om:
                continue
            name, nbytes, disc = om.group(1), int(om.group(2)), int(om.group(3))
            if name in OPAQUE_MUST_NOT_DISCARD and disc != 0:
                sys.exit(f"GATE FAIL: opaque shader {name} uses discard!")
            src_gxp = out_dir / f"{name}.gxp"
            dst_gxp = SHADER_DIR / f"{name}.gxp"
            shutil.copy2(src_gxp, dst_gxp)
            manifest["shaders"][name] = {
                "cg_sha256": sha256_file(SHADER_DIR / f"{name}.cg"),
                "gxp_sha256": sha256_file(dst_gxp),
                "gxp_bytes": nbytes,
                "discard": bool(disc),
            }

        # Keep the generated manifest byte-identical across host platforms.
        (SHADER_DIR / "manifest.json").write_bytes((json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
        print(f"Wrote {len(manifest['shaders'])} GXP shaders + manifest.json to {SHADER_DIR}")
        return 0
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(5)
            except subprocess.TimeoutExpired:
                proc.kill()
                try:
                    proc.wait(5)
                except subprocess.TimeoutExpired:
                    pass
        if installed:
            shutil.rmtree(app_dir, ignore_errors=True)
        if custom and cfg.exists():
            cfg.unlink()
        if lock.exists():
            lock.rmdir()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, subprocess.CalledProcessError) as exc:
        sys.exit(f"Shader compilation failed: {exc}")
