#!/usr/bin/env python3
"""Offline content checks and shader packaging for the Project Zero EU Vita package.

Example: python3 tools/audit_vita_release.py --root . --eu foo.vpk
Accept a build directory with MikuPanVita.vpk or the VPK itself.
Use --release-dir for the single EU VPK prepared for the in-game updater.
An optional --previous PATH can be repeated to compare older bubble IDs.
Produces a JSON inventory on stdout. Exit 1 for a mismatch, 2 for bad input.
Checks the agreed file inventory and the contents of the SDK-produced
executable. Does not certify provenance or model distribution rights.
"""
import argparse
import collections
import hashlib
import json
from pathlib import Path
import re
import stat
import struct
import sys
import zipfile
import zlib

SHADERS = """bbox_v clear_f clear_v finder_blur_composite_f finder_blur_f
finder_blur_prefilter_f finder_dither_boost_f heat_haze_f
heat_deform_color_f heat_pair_f heat_particle_color_f postprocess_invert128_f untex_positive_f
mesh_0x12_amb_v
mesh_0x12_diff_v mesh_0x12_diffflat_v mesh_0x12_par_v mesh_0x12_parflat_v mesh_0x12_v
mesh_0x2_diff_v mesh_0x2_diffflat_v mesh_0x2_par_v mesh_0x2_parflat_v mesh_0x2_v
mesh_0xA_diff_v mesh_0xA_diffflat_v mesh_0xA_par_v mesh_0xA_parflat_v mesh_0xA_v
mesh_cutout_f mesh_cutout_fast_f mesh_cutout_spot1_f mesh_cutout_spot2_f
mesh_cutout_spot2du_f mesh_cutout_spot2su_f
mesh_cutout_spot_f mesh_mirror_f
mesh_opaque_f mesh_opaque_fast_f mesh_opaque_spot1_f mesh_opaque_spot2_f
mesh_opaque_spot2du_f mesh_opaque_spot2su_f
mesh_opaque_spot_f mesh_shadow_caster_f
postprocess_band_f postprocess_f postprocess_fast_f postprocess_negative_f
shadow_recv_f shadow_recv_v shadow_sil_f shadow_sil_v sprite_alpha_f
sprite_cutout_f sprite_f sprite_fast_f sprite_v untex_f untex_v""".split()
# The v1.1.x updater accepts exactly the original EU paths, including 60 GXPs.
EMBEDDED_SHADERS = """mesh_opaque_spot1du_f mesh_cutout_spot1du_f hall_blur_pair_f heat_ghost_f mesh_0x2_skin_par_v mesh_0x2_skin_v mesh_0xA_skin_par_v mesh_0xA_skin_v
mesh_cutout_spot3du_f mesh_cutout_spot3su_f mesh_opaque_spot3du_f mesh_opaque_spot3su_f
movie_yuv_f postprocess_grade_f
mesh_opaque_spot2du_f_t1 mesh_cutout_spot2du_f_t1
mesh_opaque_fast_f_t2 mesh_cutout_fast_f_t2
mesh_opaque_fast_tex0_f mesh_cutout_fast_tex0_f""".split()
EMBEDDED_CHINESE_UI = (
    "resources/lang/zh-Hans.po",
    "resources/fonts/LXGWWenKai-Medium-Subset.ttf",
)
FONTS = ["C059-Roman.ttf", "URW Chancery L Medium Italic U.ttf", "LICENSE", "COPYING",
         "FONT-SOURCES.txt", "URW-Chancery-L-COPYING", "URW-Chancery-L-LICENSE"]
SFO = "sce_sys/param.sfo"
TITLE_ID = "PZEROEU01"
TITLE = "Project Zero"
SUBTITLES = "resources/text/english_subtitles.po"
# The approved EU images are supplied separately from the source.
LIVEAREA = {
    "sce_sys/icon0.png": "0d73158e3350b0190134b99d6adb75abc4a86ff1329c6d81f91c9bf8f62071b1",
    "sce_sys/livearea/contents/bg.png": "a1ee848f80b4d247bceb4e1dc563d4d24b06602807445a520ecfc7f926c7fa9e",
    "sce_sys/livearea/contents/startup.png": "5179e695a7190ce3281d58eb99876540cce28fc05292cc72b46a58edc2581e0e",
    "sce_sys/livearea/contents/template.xml": "aa9a707cbc96950a26313a2739ef0c7db0c5b59cb7cf9553b96d0ee8502dbe89",
}
HOST_PATH = re.compile(rb"(?:/Users/|/home/|/private/var/|/Volumes/|/opt/homebrew/|/mnt/[a-z]/|[a-zA-Z]:[\\/]Users[\\/])[^\x00-\x1f]{1,384}", re.I)
MAX_BYTES = 64 * 1024 * 1024
EU_ASSET = "Project-Zero-EU-25th.vpk"
EU_VERSION = "02.50"
TEXT_INSTALLER_VERSIONS = {"01.21", "01.22", "01.23"}
CHINESE_TEXT_INSTALLER_VERSIONS = {"02.30"}


def allowed():
    files = {"eboot.bin", SFO, "resources/mikupan.png"}
    files.update("shaders/" + name + ".gxp" for name in SHADERS)
    files.update("resources/fonts/" + name for name in FONTS)
    files.update("resources/lang/" + lang + ".po" for lang in ("fr", "it", "es", "de"))
    files.update("resources/title/eu/" + name + ".png" for name in "title back_1 back_1_glow back_2 back_3".split())
    files.update("resources/rml/images/" + name + ".png" for name in "rule cursor_glow cursor_bar grain vignette".split())
    files.update("resources/rml/" + page + "." + ext
                 for page in "title data_setup options mode_select save_load save_point".split()
                 for ext in ("rml", "rcss"))
    files.add("resources/rml/message_box.rcss")
    files.add(SUBTITLES)
    files.update(LIVEAREA)
    return files


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def release_vpk(folder):
    """Match the exact, case-sensitive name used by the EU update client."""
    require(folder.is_dir(), "expected an EU release directory")
    packages = [path for path in folder.rglob("*") if path.suffix.lower() == ".vpk"]
    require(len(packages) == 1, "an EU release must contain exactly one VPK")
    path = packages[0]
    require(path.parent == folder and path.name == EU_ASSET and path.is_file() and not path.is_symlink(),
            "expected one regular " + EU_ASSET + " at the release root")
    return path


def check_data_kit(path):
    """The PC tools belong beside prepare_data.py, never in the updater VPK."""
    required = {"COMPACT.md", "compact.py", "compact_reader.py", "compact_movies.py", "compact_zstd.py"}
    with zipfile.ZipFile(path) as kit:
        files = {item.filename for item in kit.infolist() if item.file_size}
        scripts = [name for name in files if name.split("/")[-1] == "prepare_data.py"]
        require(len(scripts) == 1, f"{path.name}: expected one prepare_data.py")
        prefix = scripts[0].removesuffix("prepare_data.py")
        for name in sorted(required):
            require(prefix + name in files, f"{path.name}: missing or empty {name}")


def embedded_shaders(root):
    for name in EMBEDDED_SHADERS:
        data = (root / "vita/shaders" / (name + ".gxp")).read_bytes()
        require(data.startswith(b"GXP\0"), "invalid embedded shader " + name)
        yield name, data


def embed_shaders(root, output):
    lines = ["// Generated by audit_vita_release.py"]
    for name, data in embedded_shaders(root):
        lines.append(f"alignas(16) static const unsigned char gxp_{name}[] = {{")
        for i in range(0, len(data), 16):
            lines.append("    " + ", ".join(f"0x{b:02x}" for b in data[i:i+16]) + ",")
        lines.append("};")
    lines.append("static const struct { const char *name; const unsigned char *data; size_t size; } "
                 "kEmbeddedGxpShaders[] = {")
    for name in EMBEDDED_SHADERS:
        lines.append(f'    {{"{name}", gxp_{name}, sizeof(gxp_{name})}},')
    lines.append("};")
    output.write_text("\n".join(lines) + "\n", encoding="utf-8")


def embedded_chinese_ui(root):
    base = engine_root(root)
    for rel in EMBEDDED_CHINESE_UI:
        raw = (base / rel).read_bytes()
        require(len(raw) > 0, "empty embedded Chinese UI asset " + rel)
        yield rel, zlib.compress(raw, 9), len(raw)


def embed_chinese_ui(root, output):
    lines = ["// Generated by audit_vita_release.py", "#include <cstddef>"]
    rows = []
    for idx, (rel, comp, raw_size) in enumerate(embedded_chinese_ui(root)):
        sym = f"kEmbeddedChineseUiData{idx}"
        lines.append(f"static const unsigned char {sym}[] = {{")
        for i in range(0, len(comp), 16):
            lines.append("    " + ", ".join(f"0x{b:02x}" for b in comp[i:i+16]) + ",")
        lines.append("};")
        rows.append((rel, sym, len(comp), raw_size))
    lines.append(
        "static const struct { const char *path; const unsigned char *compressed; "
        "std::size_t compressed_size; std::size_t raw_size; } kEmbeddedChineseUiAssets[] = {"
    )
    for rel, sym, comp_size, raw_size in rows:
        lines.append(f'    {{"{rel}", {sym}, {comp_size}u, {raw_size}u}},')
    lines.append("};")
    output.write_text("\n".join(lines) + "\n", encoding="utf-8")


def parse_sfo(data):
    magic, version, kstart, dstart, n = struct.unpack_from("<4sIIII", data)
    require(magic == b"\0PSF" and 20 + 16 * n <= kstart <= dstart <= len(data), "invalid metadata table")
    values = {}
    for i in range(n):
        pos, kind, size, capacity, offset = struct.unpack_from("<HHIII", data, 20 + 16*i)
        end = data.find(b"\0", kstart + pos, dstart)
        require(kstart + pos < end and size <= capacity and dstart + offset + capacity <= len(data),
                "inconsistent metadata bounds")
        key = data[kstart+pos:end].decode("ascii")
        require(key not in values, "duplicate metadata field")
        value = data[dstart+offset:dstart+offset+size]
        if kind == 0x204:
            require(value.endswith(b"\0"), "truncated metadata field")
            values[key] = value.rstrip(b"\0").decode("utf-8")
        elif kind == 0x404:
            values[key], = struct.unpack("<I", value)
        else:
            values[key] = value.hex()
    return values


def linked_segments(data):
    """Read the zlib-compressed segments from our VitaSDK build in memory."""
    require(data[:4] == b"SCE\0", "expected VitaSDK SELF")
    elf, phdr = struct.unpack_from("<QQ", data, 0x40)
    table, = struct.unpack_from("<Q", data, 0x58)
    require(data[elf:elf+6] == b"\x7fELF\x01\x01", "expected SDK ELF32 header")
    phsize, count = struct.unpack_from("<HH", data, elf + 42)
    require(phsize == 32 and 1 <= count <= 16, "unrecognized SDK program headers")
    remaining = MAX_BYTES
    for i in range(count):
        size, = struct.unpack_from("<I", data, phdr + i * phsize + 16)
        start, length, packing, state = struct.unpack_from("<4Q", data, table + i * 32)
        require(size <= remaining and start + length <= len(data) and state == 2,
                "unexpected SDK segment bounds or format")
        payload = data[start:start+length]
        if packing == 2:
            stream = zlib.decompressobj()
            payload = stream.decompress(payload, size+1)
            require(stream.eof and not stream.unused_data, "incomplete SDK segment")
        else:
            require(packing == 1, "unsupported SDK compression")
        require(len(payload) == size, "SDK segment size mismatch")
        remaining -= size
        yield i, payload


def path_hits(blob):
    # Report the file basename only. Never copy absolute host paths to the report.
    return sorted({re.split(rb"[\\/]", match)[-1].decode("ascii", "replace") for match in HOST_PATH.findall(blob)})


def check_names(names):
    names = list(names)
    counts = collections.Counter(name.casefold() for name in names)
    errors = ["duplicate " + key for key, n in counts.items() if n > 1]
    errors += ["unexpected " + name for name in sorted(set(names) - allowed())]
    errors += ["missing " + name for name in sorted(allowed() - set(names))]
    return errors


def vpk_path(path):
    return path / "MikuPanVita.vpk" if path.is_dir() else path


def file_hash(data):
    return hashlib.sha256(data).hexdigest()


def engine_root(root):
    return root if (root / "src/mikupan").is_dir() else root / "engine/MikuPan"


def jp_windows(root):
    source = engine_root(root) / "src/data_eu/subtitles_jp_timing.h"
    text = source.read_text(encoding="utf-8").split("kJapaneseSubtitleTracks", 1)[0]
    cues = re.findall(r"^\s*\{(\d+),\s*(\d+)\},", text, re.M)
    declared = re.search(r"std::array<SubtitleTimingWindow,\s*(\d+)>", text)
    require(cues and declared and len(cues) == int(declared[1]), "incomplete JP subtitle table")
    return b"".join(struct.pack("<II", int(a), int(b)) for a, b in cues)


def inspect(path, root, version, previous, private_qa=False,
            with_japanese_text=False, with_chinese_text=False):
    import embed_chinese_text as cn_seed
    import embed_japanese_text as seed
    path = vpk_path(path)
    errors = []
    members = {}
    segments = []
    result = {"sha256": file_hash(path.read_bytes()), "bytes": path.stat().st_size,
              "members": members, "errors": errors, "segments": segments}
    with zipfile.ZipFile(path) as archive:
        errors.extend(check_names(archive.namelist()))
        result["files"] = len(archive.infolist())
        result["unpacked_bytes"] = sum(rec.file_size for rec in archive.infolist())
        require(result["unpacked_bytes"] < MAX_BYTES, "unexpected VPK size")
        if archive.comment:
            errors.append("unexpected ZIP comment")
        for rec in archive.infolist():
            name = rec.filename
            payload = archive.read(rec)
            digest = file_hash(payload)
            members[name] = {"sha256": digest, "bytes": len(payload)}
            if rec.comment or stat.S_ISLNK(rec.external_attr >> 16):
                errors.append("unexpected metadata " + name)
            if name not in allowed():
                continue
            if name == SFO:
                result["sfo"] = fields = parse_sfo(payload)
                for key, target in (("TITLE_ID", TITLE_ID), ("TITLE", TITLE), ("APP_VER", version), ("ATTRIBUTE2", 12)):
                    if fields.get(key) != target:
                        errors.append("unexpected " + key)
                result["older_bubbles_with_same_id"] = [
                    prev for prev in previous if prev["title_id"] == fields["TITLE_ID"]]
            elif name == "eboot.bin":
                timing = jp_windows(root)
                has_experimental = False
                qa_controls = {b"qa_one_shot\0", b"qa_diary\0",
                               b"qa_protect_hp\0", b"qa_keep_film\0"}
                assists = set()
                missing = dict(embedded_shaders(root))
                missing_cn = {rel: comp for rel, comp, _ in embedded_chinese_ui(root)}
                seeds = 0
                cn_seeds = 0
                for i, body in linked_segments(payload):
                    if seed.MARKER in body:
                        seeds += body.count(seed.MARKER)
                        decoder = zlib.decompressobj()
                        data = decoder.decompress(body.split(seed.MARKER, 1)[1], seed.SIZE + 1)
                        if not decoder.eof or not seed.verified(data):
                            errors.append("invalid embedded Japanese text")
                    if cn_seed.MARKER in body:
                        cn_seeds += body.count(cn_seed.MARKER)
                        decoder = zlib.decompressobj()
                        data = decoder.decompress(body.split(cn_seed.MARKER, 1)[1], cn_seed.SIZE + 1)
                        if not decoder.eof or not cn_seed.verified(data):
                            errors.append("invalid embedded Chinese text")
                    missing = {n: data for n, data in missing.items() if data not in body}
                    missing_cn = {n: data for n, data in missing_cn.items() if data not in body}
                    found = path_hits(body)
                    if timing in body:
                        result["japanese_subtitle_windows"] = len(timing) // 8
                        result["japanese_subtitle_sha256"] = file_hash(timing)
                    has_experimental |= b"60 FPS (Experimental)\0" in body
                    assists.update(key for key in qa_controls if key in body)
                    segments.append({"index": i, "bytes": len(body), "host_path_basenames": found})
                    if found:
                        errors.append("personal build path in eboot segment " + str(i))
                errors.extend("embedded shader missing or stale: " + n for n in missing)
                errors.extend("embedded Chinese UI asset missing or stale: " + n for n in missing_cn)
                result["embedded_japanese_text"] = seeds == 1
                if seeds != int(with_japanese_text):
                    errors.append("expected exactly one verified Japanese text payload" if with_japanese_text
                                  else "unexpected embedded Japanese text")
                result["embedded_chinese_text"] = cn_seeds == 1
                if cn_seeds != int(with_chinese_text):
                    errors.append("expected exactly one verified Chinese text payload" if with_chinese_text
                                  else "unexpected embedded Chinese text")
                if "japanese_subtitle_windows" not in result:
                    errors.append("JP subtitle timings missing or stale in EU executable")
                if not has_experimental:
                    errors.append("experimental frame-rate option missing")
                result["private_qa"] = bool(assists)
                if private_qa and assists != qa_controls:
                    errors.append("expected the private EU playtest controls")
                elif not private_qa and assists:
                    errors.append("private playtest controls in a public VPK")
                sibling = path.parent / name
                if sibling.is_file() and sibling.read_bytes() != payload:
                    errors.append("external eboot.bin differs from VPK")
            elif name in LIVEAREA:
                if LIVEAREA[name] != digest:
                    errors.append("LiveArea differs from the approved release " + name)
            else:
                ref = (root / "vita" if name.startswith("shaders/") else engine_root(root)) / name
                if not ref.is_file() or file_hash(ref.read_bytes()) != digest:
                    errors.append("source bytes differ " + name)
            if path_hits(payload):
                errors.append("personal path in " + name)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path("."))
    parser.add_argument("--eu", type=Path)
    parser.add_argument("--previous", action="append", type=Path, default=[])
    parser.add_argument("--version", help="expected APP_VER (defaults to the current EU build)")
    parser.add_argument("--update-list", type=Path, help="generate the legacy EU update allowlist")
    parser.add_argument("--list-embedded-shaders", action="store_true", help="print CMake shader dependencies")
    parser.add_argument("--embed-shaders", type=Path, help="write the GXM embedded program table")
    parser.add_argument("--embed-chinese-ui", type=Path, help="write the embedded Simplified Chinese UI table")
    parser.add_argument("--private-qa", action="store_true",
                        help="require the private playtest controls in an EU test VPK")
    parser.add_argument("--with-japanese-text", "--private-japanese-text", action="store_true",
                        help="require and verify the EU Japanese text installer in an individual build")
    parser.add_argument("--with-chinese-text", "--private-chinese-text", action="store_true",
                        help="require and verify the EU Chinese text installer in an individual build")
    parser.add_argument("--release-dir", type=Path,
                        help="audit the only EU release VPK and enforce the installer policy for its version")
    args = parser.parse_args()
    if args.release_dir is not None:
        if (args.eu or args.private_qa or args.with_japanese_text or args.with_chinese_text
                or args.update_list or args.list_embedded_shaders or args.embed_shaders
                or args.embed_chinese_ui):
            parser.error("--release-dir requires a standalone EU release audit")
        args.eu = release_vpk(args.release_dir)
        for kit in args.release_dir.glob("VitaDataKit*.zip"):
            check_data_kit(kit)
        target_version = args.version or EU_VERSION
        args.with_japanese_text = target_version in TEXT_INSTALLER_VERSIONS
        args.with_chinese_text = target_version in CHINESE_TEXT_INSTALLER_VERSIONS
    if args.list_embedded_shaders:
        print(";".join(name + ".gxp" for name in EMBEDDED_SHADERS))
        return 0
    if args.embed_shaders:
        embed_shaders(args.root, args.embed_shaders)
        return 0
    if args.embed_chinese_ui:
        embed_chinese_ui(args.root, args.embed_chinese_ui)
        return 0
    if args.update_list:
        order = sorted(allowed() - {"eboot.bin", SFO}) + [SFO, "eboot.bin"]
        args.update_list.write_text("".join(json.dumps(name) + ",\n" for name in order), encoding="utf-8")
        return 0
    if not args.eu:
        parser.error("supply --eu or --release-dir")
    older = []
    for path in args.previous:
        with zipfile.ZipFile(vpk_path(path)) as pkg:
            fields = parse_sfo(pkg.read(SFO))
        older.append({"file": path.name, "title_id": fields["TITLE_ID"], "app_ver": fields["APP_VER"]})
    package = inspect(args.eu, args.root, args.version or EU_VERSION, older,
                      args.private_qa, args.with_japanese_text, args.with_chinese_text)
    print(json.dumps({"packages": {"EU": package}}, sort_keys=True, indent=2))
    return int(bool(package["errors"]))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, KeyError, OSError, zipfile.BadZipFile, struct.error, zlib.error) as error:
        print("Cannot complete VPK inventory: " + str(error), file=sys.stderr)
        sys.exit(2)

