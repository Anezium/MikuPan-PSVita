#!/usr/bin/env python3
"""
Verifies PS Vita Spike 1 ELF / VELF / VPK gates (docs/01-architecture.md):
  - BSS <= 44.5 MiB
  - Loaded RX+RO <= 10 MiB (target) / 20 MiB (hard stop)
  - RX-to-RW import headroom >= 128 KiB (and zero PT_LOAD overlap in VELF)
  - Exactly one 0x02000000 ps2_virtual_ram arena
  - No EngineUS symbols in the EU executable
  - Zero forbidden SDL display/renderer/dialog imports
  - Project Zero EU metadata, required UI resources in the VPK and no disc data or excluded resources
"""

import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

from audit_vita_release import EMBEDDED_SHADERS, SHADERS, SFO, TITLE, TITLE_ID, parse_sfo
from check_vita_bss import MAX_BSS_BYTES, parse_sections


def run(cmd):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if p.returncode != 0:
        raise RuntimeError(f"Command failed ({p.returncode}): {' '.join(cmd)}\n{p.stderr}")
    return p.stdout


def parse_phdrs(readelf, path):
    out = run([readelf, "-l", "-W", str(path)])
    phdrs = []
    pat = re.compile(
        r"^\s*LOAD\s+(0x[0-9a-fA-F]+)\s+(0x[0-9a-fA-F]+)\s+(0x[0-9a-fA-F]+)\s+"
        r"(0x[0-9a-fA-F]+)\s+(0x[0-9a-fA-F]+)\s+([RWE ]+?)\s+(0x[0-9a-fA-F]+)\s*$"
    )
    for line in out.splitlines():
        m = pat.match(line)
        if m:
            phdrs.append({
                "offset": int(m.group(1), 16),
                "vaddr": int(m.group(2), 16),
                "paddr": int(m.group(3), 16),
                "filesz": int(m.group(4), 16),
                "memsz": int(m.group(5), 16),
                "flags": m.group(6).strip(),
                "align": int(m.group(7), 16),
            })
    return phdrs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", required=True)
    ap.add_argument("--engine-lib", default="")
    ap.add_argument("--velf", default="")
    ap.add_argument("--vpk", default="")
    ap.add_argument("--shaders", type=Path, help="check the complete packaged GXP manifest")
    ap.add_argument("--toolchain-prefix", default="arm-vita-eabi-")
    ap.add_argument("--max-bss-mib", type=float, default=MAX_BSS_BYTES / (1024 * 1024))
    ap.add_argument("--max-rx-mib", type=float, default=20.0)
    ap.add_argument("--target-rx-mib", type=float, default=10.0)
    ap.add_argument("--min-headroom-kib", type=float, default=128.0)
    args = ap.parse_args()

    readelf = args.toolchain_prefix + "readelf"
    size_bin = args.toolchain_prefix + "size"
    nm_bin = args.toolchain_prefix + "nm"

    failures = []

    elf_phdrs = parse_phdrs(readelf, args.elf)
    rx_segs = [p for p in elf_phdrs if "E" in p["flags"] and "W" not in p["flags"]]
    rw_segs = [p for p in elf_phdrs if "W" in p["flags"]]
    if not rx_segs or not rw_segs:
        failures.append(f"Expected RX and RW PT_LOAD segments, got {elf_phdrs}")
    else:
        rx_end = max(p["vaddr"] + p["memsz"] for p in rx_segs)
        rw_start = min(p["vaddr"] for p in rw_segs)
        rx_total = sum(p["memsz"] for p in rx_segs)
        rw_memsz = sum(p["memsz"] for p in rw_segs)
        gap = rw_start - rx_end
        print(f"[image] ELF RX total : {rx_total:,} B ({rx_total / (1024*1024):.2f} MiB)")
        print(f"[image] ELF RW memsz : {rw_memsz:,} B ({rw_memsz / (1024*1024):.2f} MiB)")
        print(f"[image] ELF RX->RW   : rx_end=0x{rx_end:08x} rw_start=0x{rw_start:08x} gap={gap:,} B ({gap/1024:.1f} KiB)")

        if rx_total > args.max_rx_mib * 1024 * 1024:
            failures.append(f"RX {rx_total/(1024*1024):.2f} MiB exceeds hard cap {args.max_rx_mib} MiB")
        elif rx_total > args.target_rx_mib * 1024 * 1024:
            print(f"[image] WARN: RX {rx_total/(1024*1024):.2f} MiB exceeds target {args.target_rx_mib} MiB")

        if gap < args.min_headroom_kib * 1024:
            failures.append(f"RX->RW gap {gap/1024:.1f} KiB < {args.min_headroom_kib} KiB")

    secs = parse_sections(size_bin, args.elf)
    bss = secs[".bss"]
    data = secs.get(".data", 0)
    text = secs.get(".text", 0)
    rodata = secs.get(".rodata", 0)
    print(f"[image] Sections     : .text={text:,} .rodata={rodata:,} .data={data:,} .bss={bss:,} ({bss/(1024*1024):.2f} MiB)")
    if bss > args.max_bss_mib * 1024 * 1024:
        failures.append(f".bss {bss/(1024*1024):.2f} MiB exceeds cap {args.max_bss_mib} MiB")

    if args.velf and Path(args.velf).exists():
        velf_phdrs = sorted(parse_phdrs(readelf, args.velf), key=lambda p: p["vaddr"])
        for a, b in zip(velf_phdrs, velf_phdrs[1:]):
            a_end = a["vaddr"] + a["memsz"]
            if a_end > b["vaddr"]:
                failures.append(
                    f"VELF PT_LOAD overlap: [0x{a['vaddr']:08x}, 0x{a_end:08x}) overlaps 0x{b['vaddr']:08x}"
                )
        v_rx = [p for p in velf_phdrs if "E" in p["flags"] and "W" not in p["flags"]]
        v_rw = [p for p in velf_phdrs if "W" in p["flags"]]
        if v_rx and v_rw:
            v_gap = min(p["vaddr"] for p in v_rw) - max(p["vaddr"] + p["memsz"] for p in v_rx)
            print(f"[image] VELF RX->RW  : post-import gap={v_gap:,} B ({v_gap/1024:.1f} KiB)")
            if v_gap < args.min_headroom_kib * 1024:
                failures.append(f"VELF post-import gap {v_gap/1024:.1f} KiB < {args.min_headroom_kib} KiB")

    nm_out = run([nm_bin, "-C", "-S", str(args.elf)])
    forbidden_region = "EngineUS::"
    bad_region = [l for l in nm_out.splitlines() if forbidden_region in l]
    if bad_region:
        failures.append(f"Found {len(bad_region)} cross-region symbols ({forbidden_region}) in EU ELF")

    arenas = [l for l in nm_out.splitlines() if "ps2_virtual_ram" in l and (" B " in l or " b " in l)]
    print(f"[image] EE arenas    : {len(arenas)} ({arenas[0].strip() if arenas else 'none'})")
    if len(arenas) != 1:
        failures.append(f"Expected exactly 1 ps2_virtual_ram BSS arena, found {len(arenas)}")

    required_hooks = [
        "MikuPan_GxmUpdateBakedLights",
        "MikuPan_VitaIsTrustedDeformGrid",
    ]
    for sym in required_hooks:
        defs = [l for l in nm_out.splitlines() if re.search(rf"\b[Tt]\s+{re.escape(sym)}\b", l)]
        if not defs:
            failures.append(f"Required Vita hook symbol missing or not strongly defined in ELF: {sym}")

    forbidden_sdl = [
        "SDL_CreateRenderer",
        "SDL_GetWindowSurface",
        "SDL_ShowSimpleMessageBox",
        "SDL_StartTextInput",
    ]
    if args.engine_lib and Path(args.engine_lib).exists():
        eng_undef = run([nm_bin, "-u", str(args.engine_lib)])
        for sym in forbidden_sdl:
            hits = [l for l in eng_undef.splitlines() if re.search(rf"\b{sym}\b", l)]
            if hits:
                failures.append(f"Forbidden SDL symbol referenced by engine lib: {sym}")

    if args.vpk:
        if Path(args.vpk).is_file():
            failures.extend(check_vpk(Path(args.vpk)))
            if args.shaders:
                failures.extend(check_shaders(args.shaders, Path(args.elf), Path(args.vpk)))
        else:
            failures.append(f"VPK does not exist: {args.vpk}")

    if failures:
        print("\n[image] GATE FAILED:")
        for f in failures:
            print(f"  - {f}")
        sys.exit(1)

    print("[image] ALL ELF/VELF/VPK GATES PASSED.")


def check_shaders(directory, elf, package):
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))["shaders"]
    files = {path.stem for path in directory.glob("*.gxp")}
    if files != manifest.keys() or files != set(SHADERS + EMBEDDED_SHADERS):
        return ["GXP inventory differs from manifest or packaging list"]
    failures = []
    executable = elf.read_bytes()
    with zipfile.ZipFile(package) as archive:
        for name, record in manifest.items():
            data = (directory / (name + ".gxp")).read_bytes()
            if hashlib.sha256(data).hexdigest() != record["gxp_sha256"]:
                failures.append(f"Stale GXP manifest for {name}")
            if name in EMBEDDED_SHADERS:
                if data not in executable:
                    failures.append(f"Embedded GXP missing or stale in ELF: {name}")
            else:
                member = "shaders/" + name + ".gxp"
                if archive.namelist().count(member) != 1 or archive.read(member) != data:
                    failures.append(f"External GXP missing or stale in VPK: {name}")
    if not failures:
        print(f"[image] {len(files)} GXP verified ({len(EMBEDDED_SHADERS)} embedded)")
    return failures


def check_vpk(path):
    failures = []
    with zipfile.ZipFile(path) as zf:
        names = zf.namelist()
        if names.count(SFO) == 1:
            try:
                fields = parse_sfo(zf.read(SFO))
                if fields.get("TITLE_ID") != TITLE_ID or fields.get("TITLE") != TITLE:
                    failures.append(f"Expected {TITLE} ({TITLE_ID}) in {SFO}")
            except (ValueError, struct.error) as error:
                failures.append(f"Invalid {SFO}: {error}")
    print(f"[image] VPK entries  : {len(names)} ({path.stat().st_size:,} B)")
    required = [
        SFO,
        "resources/rml/title.rml",
        "resources/fonts/C059-Roman.ttf",
        "resources/fonts/URW Chancery L Medium Italic U.ttf",
        "resources/text/english_subtitles.po",
    ]
    for name in required:
        count = names.count(name)
        if count != 1:
            failures.append(f"Expected exactly one {name} in VPK, found {count}")

    excluded = {"centuryoldstyle.ttf", "mikupan.ini"}
    hd_atlas = re.compile(r"resources/fonts/[0-9a-f]{64}(?:/|$)")
    bad_exts = (".iso", ".bin", ".pss", ".suprx", ".skprx")
    for name in names:
        low = name.lower().rstrip("/")
        if low.rsplit("/", 1)[-1] in excluded or hd_atlas.match(low):
            failures.append(f"Disallowed resource in VPK: {name}")
        if low == "eboot.bin" or low.startswith("sce_sys/"):
            continue
        if low.endswith(bad_exts) or "img_hd" in low or "img_bd" in low or "img_tex" in low:
            failures.append(f"Disallowed file in VPK: {name}")
    return failures


if __name__ == "__main__":
    main()
