#!/usr/bin/env python3
"""Build ffv_shadertool.vpk and compile vita/shaders/*.cg -> *.gxp via local Vita3K."""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import zipfile
from pathlib import Path

PORT_ROOT = Path(__file__).resolve().parent.parent
SHADER_DIR = PORT_ROOT / "vita" / "shaders"
TOOL_SRC = PORT_ROOT / "tools" / "shadertool"
BUILD_DIR = Path(os.environ.get("FFV_SHADER_BUILD_DIR", Path.home() / "vita-j0/fatal-frame/build/shadertool"))
EMU_ROOT = Path(os.environ.get("FFV_VITA3K_ROOT", Path.home() / "vita-j0/madness-spike/amr-vita3k"))
TITLE_ID = "FFVSSH001"
VITASDK = Path(os.environ.get("VITASDK", Path.home() / "vitasdk"))

OPAQUE_MUST_NOT_DISCARD = {"clear_f", "sprite_fast_f", "mesh_opaque_fast_f", "mesh_opaque_spot1_f", "mesh_opaque_spot2_f", "mesh_opaque_spot_f", "mesh_opaque_f", "shadow_sil_f", "postprocess_fast_f", "postprocess_f"}
OPAQUE_MUST_NOT_DISCARD.update({"finder_blur_prefilter_f", "finder_blur_composite_f",
                                "finder_dither_boost_f", "postprocess_negative_f", "postprocess_band_f"})
OPAQUE_MUST_NOT_DISCARD.update({"untex_positive_f", "postprocess_invert128_f"})
OPAQUE_MUST_NOT_DISCARD.update({"heat_pair_f"})
OPAQUE_MUST_NOT_DISCARD.update({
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


def main() -> int:
    env = os.environ.copy()
    env["VITASDK"] = str(VITASDK)
    env["PATH"] = f"{VITASDK / 'bin'}:{env.get('PATH', '')}"

    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            "cmake",
            "-S", str(TOOL_SRC),
            "-B", str(BUILD_DIR),
            "-G", "Ninja",
            f"-DCMAKE_TOOLCHAIN_FILE={VITASDK}/share/vita.toolchain.cmake",
        ],
        check=True,
        env=env,
    )
    subprocess.run(["cmake", "--build", str(BUILD_DIR)], check=True, env=env)
    vpk = BUILD_DIR / "ffv_shadertool.vpk"
    if not vpk.exists():
        sys.exit(f"Missing {vpk}")

    emu = EMU_ROOT / "app" / "Vita3K.app" / "Contents" / "MacOS" / "Vita3K"
    fs = EMU_ROOT / "app" / "portable" / "fs"
    cfg = EMU_ROOT / "app" / "portable" / "config.yml"
    if not emu.exists():
        sys.exit(f"Vita3K not found at {emu}")

    lock = EMU_ROOT / "amr-run.lock"
    try:
        lock.mkdir()
    except FileExistsError:
        sys.exit(f"Vita3K lock held: {lock}")

    proc = None
    try:
        app_dir = fs / "ux0" / "app" / TITLE_ID
        if app_dir.exists():
            shutil.rmtree(app_dir)
        app_dir.mkdir(parents=True)
        with zipfile.ZipFile(vpk) as z:
            z.extractall(app_dir)

        data_dir = fs / "ux0" / "data" / "MikuPan"
        log_path = data_dir / "shadertool.log"
        if log_path.exists():
            log_path.unlink()

        emu_log = BUILD_DIR / "vita3k.log"
        cmd = [str(emu), "-r", TITLE_ID, "-B", "Vulkan", "-c", str(cfg), "-f", "-w", "-l", "2"]
        with emu_log.open("w") as out:
            t0 = time.monotonic()
            proc = subprocess.Popen(cmd, stdout=out, stderr=subprocess.STDOUT, cwd=BUILD_DIR)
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

        (SHADER_DIR / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        print(f"Wrote {len(manifest['shaders'])} GXP shaders + manifest.json to {SHADER_DIR}")
        return 0
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(5)
            except subprocess.TimeoutExpired:
                proc.kill()
        app_dir = fs / "ux0" / "app" / TITLE_ID
        if app_dir.exists():
            shutil.rmtree(app_dir, ignore_errors=True)
        if lock.exists():
            lock.rmdir()


if __name__ == "__main__":
    sys.exit(main())
