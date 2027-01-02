#!/usr/bin/env python3
"""Static profile of FF1 GXP 1.5 programs. No SDK or console required."""
import argparse
import hashlib
from dataclasses import asdict, dataclass
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "vita/shaders"
REPORT = ROOT / "docs/SHADER-PROFILE.md"


@dataclass(frozen=True)
class Profile:
    name: str
    stage: str
    size: int
    primary: int
    secondary: int
    instructions: int
    cycles: int
    temp: int
    blend_temp: int
    pa: int
    sa: int
    internal: None
    smp: int
    prefetch: int
    fetches: int
    attributes: list[str]
    uniforms: list[str]
    samplers: list[str]
    uniform_words: int


def repeats(word):
    # VitaGX tools/gxptool/usse.c, field "rpt". LDR.count and SMP.mask_count
    # are not repeat counts. Dual issue occupies a single 64-bit slot.
    group = word >> 59
    if group in (3, 7, 9, 15):
        return (word >> 44) & 3
    if group in (6, 8, 10, 11, 12, 13):
        return (word >> 44) & 15
    return 0


def parse(name, data):
    """Read the layout used by FF1. All offsets are relative to their field."""
    def require(ok, message):
        if not ok:
            raise ValueError(f"{name}: {message}")

    require(len(data) >= 0x9c and data[:6] == b"GXP\0\x01\x05", "expected GXP 1.5")
    size, = struct.unpack_from("<I", data, 8)
    require(((size + 3) & ~3) == len(data) and not any(data[size:]), "invalid size or padding")
    fragment = bool(data[0x14] & 1)
    count, params, varying = struct.unpack_from("<III", data, 0x24)
    params += 0x28
    varying += 0x2c
    pa, sa, temp, blend, phases = struct.unpack_from("<HHIHH", data, 0x30)
    p, primary, s, secondary, entries = struct.unpack_from("<5I", data, 0x3c)
    primary += 0x40
    secondary += 0x48
    entries += 0x4c
    uniform_words, = struct.unpack_from("<I", data, 0x64)

    require(0x9c <= varying and varying + 20 <= size, "invalid varyings")
    prefetch = 0
    if fragment:
        inputs, prefetch, offset = struct.unpack_from("<HHI", data, varying + 12)
        require(offset == 4 and prefetch <= inputs, "invalid fragment inputs")
        end = varying + 20 + 16 * inputs
    else:
        end = varying + 32
    # VitaGX gxp.c R3/R4. The phase entry table is data, never USSE.
    require(secondary == end and entries == secondary + 8 * s and
            phases > 0 and primary == entries + 4 * phases and
            p > 0 and primary + 8 * p <= params and params + 16 * count <= size,
            "invalid code or parameter bounds")
    starts = struct.unpack_from(f"<{phases}I", data, entries)
    require(starts[0] == 0 and max(starts) < p, "invalid phase index")
    code = struct.unpack_from(f"<{p}Q", data, primary) + struct.unpack_from(f"<{s}Q", data, secondary)
    smp = sum(word >> 59 == 28 for word in code)
    cycles = len(code) + sum(map(repeats, code))

    # Low nibble = category, high nibble = type (including f16 uniforms).
    groups = ([], [], [])
    for pos in range(params, params + 16 * count, 16):
        rel, kind = struct.unpack_from("<IB", data, pos)
        start = pos + rel
        stop = data.find(b"\0", start, size)
        category = kind & 15
        require(category < len(groups) and params + 16 * count <= start < stop,
                "invalid parameter category or name")
        groups[category].append(data[start:stop].decode("ascii"))
    return Profile(
        name=name, stage="fragment" if fragment else "vertex", size=len(data),
        primary=p, secondary=s, instructions=len(code), cycles=cycles,
        temp=temp, blend_temp=blend, pa=pa, sa=sa, internal=None,
        smp=smp, prefetch=prefetch, fetches=smp + prefetch,
        attributes=groups[0], uniforms=groups[1], samplers=groups[2], uniform_words=uniform_words,
    )


def verify_gxptool(profiles, program):
    """Cross-check total instruction counts against VitaGX's byte-exact round trip."""
    files = [row.name + ".gxp" for row in profiles]
    run = subprocess.run([program, "roundtrip", *files], cwd=SHADERS, text=True, capture_output=True)
    if run.returncode or f"{len(files)} of {len(files)} matched byte for byte" not in run.stdout:
        raise ValueError(f"gxptool roundtrip mismatch\n{run.stdout}{run.stderr}")
    cmd = [program, "textcheck", *files]
    run = subprocess.run(cmd, cwd=SHADERS, text=True, capture_output=True)
    found = re.findall(r"^OK\s+(\S+)\.gxp \((\d+) bytes, (\d+) instructions,", run.stdout, re.M)
    expected = [(r.name, str(r.size), str(r.instructions)) for r in profiles]
    if run.returncode or found != expected:
        raise ValueError(f"gxptool textcheck mismatch\n{run.stdout}{run.stderr}")
    print(f"gxptool: {len(found)} byte-exact round trips, instruction counts agree", file=sys.stderr)


def profile():
    rows = [parse(f.stem, f.read_bytes()) for f in sorted(SHADERS.glob("*.gxp"))]
    if not rows:
        raise ValueError("no shaders")
    program = os.environ.get("GXPTOOL", "gxptool")
    local = ROOT / "build/gxp" / ("gxptool.exe" if os.name == "nt" else "gxptool")
    executable = shutil.which(program)
    if executable:
        verify_gxptool(rows, Path(executable).resolve())
    elif "GXPTOOL" in os.environ:
        raise ValueError(f"GXPTOOL not executable: {program}")
    elif local.is_file():
        verify_gxptool(rows, local)
    return sorted(rows, key=lambda r: (-r.cycles, r.name))


def usage(name):
    if name.startswith("mesh_0x"):
        space = {"0x12": "couleur par sommet", "0x2": "espace local",
                 "0xA": "espace monde"}.get(name.split("_")[1], "maillage")
        if "_skin" in name:
            space = "skinning GPU à deux os"
        lighting = {"amb": "ambiant", "diff": "diffus", "diffflat": "diffus plat",
                    "par": "directionnel", "parflat": "directionnel plat"}
        return space + ", " + lighting.get(name.split("_")[-2], "éclairage complet")
    if name.startswith(("mesh_cutout", "mesh_opaque")):
        effect = "découpe" if "cutout" in name else "opaque"
        if name.endswith("_t1"):
            return effect + ", 2 spots diffus, Temp 1"
        if name.endswith("_t2"):
            return effect + ", sans spot, Temp 2"
        if name.endswith("_tex0_f"):
            return effect + ", sans spot, texture UNORM sans désaturation"
        variant = name.split("_")[2]
        return effect + ", " + {"f": "général", "fast": "sans spot", "spot1": "1 spot",
                                 "spot2": "2 spots", "spot": "2–3 spots"}.get(variant, variant)
    return {
        "postprocess_f": "post-traitement général", "heat_haze_f": "distorsion thermique",
        "heat_ghost_f": "rémanence et halo du champ précédent",
        "shadow_recv_v": "projection de l’ombre", "shadow_recv_f": "masque du récepteur",
        "shadow_sil_v": "projection silhouette", "shadow_sil_f": "silhouette",
        "mesh_shadow_caster_f": "émetteur texturé", "finder_blur_f": "flou pleine taille",
        "finder_blur_prefilter_f": "préfiltre 3×3", "finder_blur_composite_f": "vignettage",
        "hall_blur_pair_f": "flou temporel, deux images",
        "finder_dither_boost_f": "tramage du viseur",
    }.get(name, name[:-2].replace("_", " "))


def table(rows, start):
    lines = ["| Rang | Shader | Stage | P+S | USSE | Cycles est. | T/B/PA/SA | Tex | Param./U | Octets | Usage |",
             "|---:|---|---|---:|---:|---:|---:|---:|---:|---:|---|"]
    for rank, r in enumerate(rows, start):
        params = len(r.attributes) + len(r.uniforms) + len(r.samplers)
        lines.append(f"| {rank} | `{r.name}` | {r.stage} | {r.primary}+{r.secondary} | "
                     f"{r.instructions} | {r.cycles} | {r.temp}/{r.blend_temp}/{r.pa}/{r.sa} | "
                     f"{r.fetches} | {params}/{len(r.uniforms)} | {r.size} | {usage(r.name)} |")
    return "\n".join(lines)


def render(rows):
    shaders = {r.name: r for r in rows}
    vertices = sum(r.stage == "vertex" for r in rows)
    comparisons = []
    for variant, formats in (("amb", ["0x12"]), ("diff", ["0x2", "0x12", "0xA"]),
                             ("par", ["0x2", "0x12", "0xA"])):
        for fmt in formats:
            base = shaders[f"mesh_{fmt}_v"]
            short = shaders[f"mesh_{fmt}_{variant}_v"]
            comparisons.append(f"| `{base.name}` | `{short.name}` | {base.instructions} → {short.instructions} "
                               f"| {base.cycles} → {short.cycles} | {base.cycles - short.cycles} "
                               f"| {base.sa} → {short.sa} |")
    template = Path(__file__).with_name("vita_shader_profile.md.in").read_text(encoding="utf-8")
    return template.format(
        count=len(rows), vertices=vertices, fragments=len(rows) - vertices,
        instructions=sum(r.instructions for r in rows), cycles=sum(r.cycles for r in rows),
        smp=sum(r.smp for r in rows), prefetch=sum(r.prefetch for r in rows),
        top=table(rows[:15], 1), rest=table(rows[15:], 16), shaders=shaders,
        comparisons="\n".join(comparisons),
        finder=shaders["finder_blur_prefilter_f"].fetches / 4 + shaders["finder_blur_composite_f"].fetches)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--json", action="store_true", help="include all parameter names")
    mode.add_argument("--write", action="store_true", help="regenerate docs/SHADER-PROFILE.md")
    mode.add_argument("--check", action="store_true", help="verify the checked-in shader report")
    args = parser.parse_args()
    rows = profile()
    if args.json:
        print(json.dumps([asdict(r) for r in rows], indent=2))
    elif args.check:
        manifest = json.loads((SHADERS / "manifest.json").read_text(encoding="utf-8"))["shaders"]
        if {r.name for r in rows} != manifest.keys():
            sys.exit("GXP inventory differs from manifest.json")
        for r in rows:
            data = (SHADERS / (r.name + ".gxp")).read_bytes()
            if hashlib.sha256(data).hexdigest() != manifest[r.name]["gxp_sha256"]:
                sys.exit(f"{r.name}: GXP hash differs from manifest.json")
        if not REPORT.is_file() or REPORT.read_text(encoding="utf-8") != render(rows):
            sys.exit("Stale shader report. Run tools/profile_vita_shaders.py --write")
        print(f"{len(rows)} shaders match {REPORT.name}")
    elif args.write:
        REPORT.write_text(render(rows), encoding="utf-8", newline="\n")
    else:
        print(render(rows), end="")


if __name__ == "__main__":
    main()
