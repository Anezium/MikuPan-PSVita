#!/usr/bin/env python3
"""Read-only checks for a standard extracted MikuPan Vita installation."""
# SPDX-License-Identifier: AGPL-3.0-only
import argparse
import configparser
from contextlib import ExitStack
import hashlib
import importlib.util
from pathlib import Path
import struct
import sys

if __package__:
    from .compact_reader import InvalidData, Logical, check_movies, require
else:
    from compact_reader import InvalidData, Logical, check_movies, require


HD, BD = "IMG_HD.BIN", "IMG_BD.BIN"
KIT = Path(__file__).resolve().parent
UNDUB_TOOL = KIT / "make_undub_pack.py"
if not UNDUB_TOOL.is_file() and (KIT.parent / "make_undub_pack.py").is_file():
    UNDUB_TOOL = KIT.parent / "make_undub_pack.py"
EU_UNDUB = "IMG_TEX_EU_UNDUB.BIN"
JP_TEXT = "JapaneseText.bin"
JP_TEXT_SHA256 = "7a1b5019506622da4406a068dc920dc69a9e304d3b843d490149dd5921fa10ad"
CN_TEXT = "ChineseText.bin"
CN_TEXT_SIZE = 642943
CN_TEXT_SHA256 = "360d63ebf77a0c3d90cb6e96005db7f90bea3e68f83f399710cc37dfdc47839c"
ENTRY_COUNT = 2169
MESSAGE_ENTRY = 40
EU_PACK = "IMG_TEX_EU.BIN"
DISC_ID = "SLES-50821"
TITLE_ID = "PZEROEU01"
HEADER = struct.Struct("<4sIQIIQQQIIQQQQIIQQQII")
INDEX = struct.Struct("<II")
TEXTURE = struct.Struct("<QHHI")
OVERRIDE = struct.Struct("<QII")
TEX2D = struct.Struct("<QQHHIII")
DERIVED = struct.Struct("<QIIII")
PATCH = struct.Struct("<II16s16s")
UINT = struct.Struct("<I")


def movie_paths(*, japanese=False):
    """Loose cutscene paths in graphics/mov/movie.cpp, excluding disc padding."""
    early = "0010 0031 1000 1031 1101 1240 1300 1331 1332 2010 2050 2061 2071 2091 2110 2131 2142 2143 2171 9000 9001 9100 9200"
    late = "3010 3040 3080 3081 3090 4010 4031 4041 4060 4080 4090 4100 4110 4120 5010 5020"
    for suffix in (("",) if japanese else ("", "P")):
        first, second = ("MOVIE3", "MOVIE4") if suffix else ("MOVIE", "MOVIE2")
        yield f"{first}/TECMO{suffix}.PSS"
        for folder, scenes in ((first, early), (second, late)):
            for scene in scenes.split():
                yield f"{folder}/SCN{scene}{suffix}.PSS"
        if not japanese:
            for language in "EFGSI":
                yield f"MOVIE5/SCN900{language}{suffix}.PSS"


def eu_only(value):
    if value.upper() != "EU":
        raise argparse.ArgumentTypeError(f"Project Zero EU only ({DISC_ID}).")
    return "EU"


def check_index_size(size):
    expected = ENTRY_COUNT * INDEX.size
    require(size == expected, f"Project Zero EU only ({DISC_ID}). {HD} has {size} bytes, expected {expected}.")


def check_archives(folder):
    """Mirror CheckGameData in mikupan/host/asset_check.cpp."""
    hd, bd = folder / HD, folder / BD
    check_index_size(hd.stat().st_size)
    with ExitStack() as stack:
        archive = Logical(stack, bd, verify=True)
        size = archive.size
        raw, entries = read_index(hd, size)
        sector, length = entries[MESSAGE_ENTRY]
        table = archive[sector * 2048:sector * 2048 + min(512, length)]
    require(len(table) >= 4, "Missing message bank in IMG_BD.BIN.")
    first = UINT.unpack_from(table)[0]
    require(200 <= first <= len(table) and first % 4 == 0, "Invalid message bank. Check that the archives match.")
    for (offset,) in UINT.iter_unpack(table[:first]):
        require(first <= offset <= length, "Message bank offset out of range. Check that the archives match.")
    return raw, entries


def read_index(hd, size):
    raw = hd.read_bytes()
    require(len(raw) == ENTRY_COUNT * INDEX.size, f"{HD} changed during the check.")
    entries = list(INDEX.iter_unpack(raw))
    for i, (sector, length) in enumerate(entries):
        require(sector * 2048 + length <= size, f"{HD} entry {i} extends beyond {BD}. Check the disc pair.")
    return raw, entries


def data_path(root, name):
    path = root / name
    return path if path.is_file() else root / "game" / name


def check_pack(pack, bd, raw, entries, japanese_bd=None, jp_offset=None, base=None):
    """Mirror the v4 OpenPack metadata and BD probes, without loading pixels."""
    with ExitStack() as stack:
        data = Logical(stack, pack, texture=True, base=base, verify=True)
        size = data.size
        local = Logical(stack, bd)
        expected_size = local.size
        if japanese_bd is not None:
            require(jp_offset is not None and local.size <= jp_offset, "Invalid archive boundary.")
            japanese = Logical(stack, japanese_bd)
            expected_size = jp_offset + japanese.size

        def unpack(record, at=0):
            return record.unpack(data[at:at+record.size])

        (magic, version, _, textures, count, tex, overrides, index, hd_size, _, bd_size,
         pack_size, probes, sprites, nsprites, nderived, derived, patches, ranges, npatches, _) = unpack(HEADER)
        require(magic == b"MPTX" and version == 4, f"{pack.name} is not MPTX v4. Bake it again.")
        require(pack_size == size, f"{pack.name} size mismatch. Check the transfer.")
        require(count == len(entries) and hd_size == len(raw) and bd_size == expected_size,
                f"{pack.name} was baked for a different disc pair.")
        tables = ((index, hd_size, 1), (tex, textures, TEXTURE.size), (overrides, count, OVERRIDE.size),
                  (probes, count, 16), (sprites, nsprites, TEX2D.size), (derived, nderived, DERIVED.size),
                  (patches, npatches, PATCH.size), (ranges, count, INDEX.size))
        for start, n, stride in tables:
            require(start + n * stride <= size, f"Table outside {pack.name} at offset {start}.")
        require(data[index:index + hd_size] == raw, f"{pack.name} contains a different {HD}. Bake it again.")
        for i in range(textures):
            off, w, h, owner = unpack(TEXTURE, tex + TEXTURE.size * i)
            require(owner < textures and off + 4 * w * h <= size, f"Invalid texture {i}.")
            root = unpack(TEXTURE, tex + TEXTURE.size * owner)
            require((root[0], root[3]) == (off, owner), f"Invalid texture owner for {i}.")
        checked = 0
        for i, (sector, length) in enumerate(entries):
            off, n, _ = unpack(OVERRIDE, overrides + i * OVERRIDE.size)
            if n:
                require(n == length and off + n <= size, f"Invalid pack override {i}.")
                middle = ((n // 2) & ~15) if n >= 32 else 0
                position = sector * 2048
                source = local
                if japanese_bd is not None and position >= jp_offset:
                    source = japanese
                    position -= jp_offset
                sample = source[position + middle:position + middle + min(16, n)]
                pos = probes + 16 * i
                require(len(sample) == min(16, n) and sample.ljust(16, b"\0") == data[pos:pos + 16],
                        f"{BD} probe {i} differs. Bake the pack from this exact disc pair.")
                checked += 1
            first, total = unpack(INDEX, ranges + INDEX.size * i)
            require(first + total <= npatches, f"Invalid patch range {i}.")
            for j in range(first, first + total):
                offset = unpack(UINT, patches + j * PATCH.size)[0]
                require(offset + 16 <= length, f"Patch {j} extends beyond archive entry {i}.")
        for i in range(nsprites):
            off, _, w, h, first, n, _ = unpack(TEX2D, sprites + TEX2D.size * i)
            require(1 <= w <= 4096 and 1 <= h <= 4096 and (not off or off + 4 * w * h <= size)
                    and first + n <= nderived, f"Invalid 2D texture {i}.")
        for i in range(nderived):
            ref = unpack(DERIVED, derived + i * DERIVED.size)[1]
            require(ref < nsprites and unpack(TEX2D, sprites + ref * TEX2D.size)[0] != 0,
                    f"Invalid derived texture {i}.")
    return checked


def nonempty(path):
    return path.is_file() and path.stat().st_size > 0


def movie_inventory(folder, *, japanese=False):
    names = list(movie_paths(japanese=japanese))
    path = folder / "MOVIES.MPV"
    if not path.exists():
        return names, [name for name in names if not nonempty(folder / name)]
    found = check_movies(path, data_path(folder.parent, path.name) if japanese else None)
    if not japanese and len(found) == 45:
        names = [name for name in names if not name.endswith("P.PSS")]
    require(found == set(names), f"Invalid movie inventory in {path}")
    return names, []


def check_japanese(root, folder, raw, require_movies):
    """Reconstruct the runtime directory in memory and probe both original archives."""
    require(UNDUB_TOOL.is_file(), "Missing make_undub_pack.py. Extract the complete data kit.")
    spec = importlib.util.spec_from_file_location("make_undub_pack", UNDUB_TOOL)
    undub = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(undub)
    try:
        count, rows = undub.load_undub_table(undub.DATA_HEADER)
        names = undub.load_eu_names(undub.NAMES_HEADER)
        pairs = undub.resolve_undub_pairs(rows, names)
    except SystemExit as exc:
        raise InvalidData(str(exc)) from exc
    jp = root / "undub"
    pack = data_path(root, EU_UNDUB)
    require(nonempty(jp / HD) and nonempty(jp / BD), "Missing Japanese archives in undub/.")
    require(nonempty(pack), f"Missing {EU_UNDUB}. Prepare it from both discs.")
    require((jp / HD).stat().st_size == count * INDEX.size, "Wrong Japanese disc index. Expected SLPS-25074.")
    jp_hd = (jp / HD).read_bytes()
    with ExitStack() as stack:
        size = Logical(stack, jp / BD, verify=True).size
    require(undub.JP_OFFSET + size <= undub.MAX_ARCHIVE_SIZE, "Japanese archive is too large.")
    combined = bytearray(raw)
    for local_id, jp_id in pairs:
        sector, length = INDEX.unpack_from(jp_hd, jp_id * INDEX.size)
        require(length and sector * 2048 + length <= size, f"Missing or incomplete Japanese entry {jp_id}.")
        INDEX.pack_into(combined, local_id * INDEX.size, sector + undub.JP_SECTOR_BASE, length)
    probes = check_pack(pack, folder / BD, combined, list(INDEX.iter_unpack(combined)),
                        jp / BD, undub.JP_OFFSET, base=data_path(root, EU_PACK))
    # Japanese cutscenes use the original unsuffixed names in MOVIE and MOVIE2.
    movies, missing = movie_inventory(jp, japanese=True)
    warnings = []
    if missing:
        message = f"{len(missing)} Japanese movies missing or empty, including " + ", ".join(missing[:3])
        require(not require_movies, message)
        warnings.append(message)
    label = "undub/MOVIES.MPV / " if (jp / "MOVIES.MPV").is_file() else ""
    return [f"{pack} / {len(pairs)} Japanese mappings / {probes} BD probes",
            f"{label}{len(movies) - len(missing)}/{len(movies)} Japanese cutscenes present and nonempty"], warnings


def configuration_warnings(root, japanese=False):
    # Never follow paths read from mikupan.ini on a host computer.
    ini = root / "mikupan.ini"
    if ini.is_file():
        cfg = configparser.ConfigParser(interpolation=None, strict=False)
        try:
            with ini.open("r", encoding="utf-8-sig") as src:
                cfg.read_file(src)
            base = cfg.get("paths", "data_folder", fallback="").rstrip("/").lower()
            if base not in ("", "ux0:data/mikupan") or any(
                    cfg.get("paths", key, fallback="").strip() for key in ("iso_path", "img_hd_path", "img_bd_path")):
                yield "Custom [paths] in mikupan.ini may override this folder. This check covers the standard layout."
            if not japanese and cfg.getboolean("undub", "enabled", fallback=False):
                yield "Undub is enabled. This check only verifies the standard disc and pack."
        except (ValueError, configparser.Error):
            yield "Could not parse mikupan.ini. This check covers the standard layout."
    if (root / "autotest.cfg").is_file() or (root / "run_diag.flag").is_file():
        yield "Test or diagnostic flags present. Move them aside for a normal launch."


def check_japanese_text(path):
    require(not path.is_symlink() and path.is_file() and path.stat().st_size == 662118 and
            hashlib.sha256(path.read_bytes()).hexdigest() == JP_TEXT_SHA256,
            f"Invalid {path}. Regenerate it with make_japanese_text.py from the Japanese disc.")


def check_chinese_text(path):
    require(not path.is_symlink() and path.is_file() and path.stat().st_size == CN_TEXT_SIZE and
            hashlib.sha256(path.read_bytes()).hexdigest() == CN_TEXT_SHA256,
            f"Invalid {path}. Regenerate it with make_chinese_text.py from the Simplified Chinese disc.")


def check_folder(root, *, archives_only=False, require_movies=False, japanese=False):
    require(root.is_dir(), f"Expected an extracted data directory at {root}.")
    warnings = list(configuration_warnings(root, japanese))
    folders = (root, root / "game")
    pairs = [p for p in folders if nonempty(p / HD) and nonempty(p / BD)]
    require(pairs, f"Put both {HD} and {BD} in the same folder, at the root or inside game/.")
    folder = pairs[0]
    if len(pairs) > 1:
        warnings.append("Two disc pairs found. The root pair takes priority over game/.")
    raw, entries = check_archives(folder)
    require(not japanese or not archives_only,
            "Japanese pack checks require the European game and both texture packs.")
    result = [f"EU / {DISC_ID} / {TITLE_ID} / {len(entries)} entries in {folder}"]
    with (folder / BD).open("rb") as stream:
        if stream.read(8) == b"MPBDZSTD":
            result[0] += " / MPBDZSTD"
    text = folder / JP_TEXT
    if not archives_only and (text.exists() or text.is_symlink()):
        check_japanese_text(text)
        result.append(f"{text} / Japanese messages and original fonts verified")
    cn_text = folder / CN_TEXT
    if not archives_only and (cn_text.exists() or cn_text.is_symlink()):
        check_chinese_text(cn_text)
        result.append(f"{cn_text} / Simplified Chinese messages and fonts verified")
    if not archives_only:
        packs = [p / EU_PACK for p in folders if (p / EU_PACK).is_file()]
        require(packs, f"Missing {EU_PACK}. Bake it from this disc on a computer.")
        if len(packs) > 1:
            warnings.append(f"Two copies of {EU_PACK}. The root pack takes priority over game/.")
        probes = check_pack(packs[0], folder / BD, raw, entries)
        with packs[0].open("rb") as stream:
            version = HEADER.unpack(stream.read(HEADER.size))[1]
        result.append(f"{packs[0]} / MPTX v{version} / {probes} BD probes")
    movies, missing = movie_inventory(folder)
    label = "MOVIES.MPV / " if (folder / "MOVIES.MPV").is_file() else ""
    result.append(f"{label}{len(movies) - len(missing)}/{len(movies)} cutscene files present and nonempty")
    if missing:
        detail = f"{len(missing)} missing or empty cutscene files including " + ", ".join(missing[:3])
        require(not require_movies, detail)
        warnings.append(detail)
    if japanese:
        jp_result, jp_warnings = check_japanese(root, folder, raw, require_movies)
        result.extend(jp_result)
        warnings.extend(jp_warnings)
    return result, warnings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="Local copy of ux0:data/MikuPan/")
    parser.add_argument("--region", type=eu_only, metavar="EU", help="European Project Zero, SLES-50821")
    parser.add_argument("--japanese", action="store_true", help="Also check the Japanese voice pack and cutscenes")
    parser.add_argument("--archives-only", action="store_true", help="Skip pack checks before baking")
    parser.add_argument("--require-movies", action="store_true", help="Fail if any cutscene file is missing or empty")
    args = parser.parse_args()
    try:
        result, warnings = check_folder(args.folder, archives_only=args.archives_only,
                                        require_movies=args.require_movies, japanese=args.japanese)
    except (OSError, ValueError, RuntimeError, OverflowError, struct.error) as error:
        print(f"ERROR  {error}", file=sys.stderr)
        return 1
    for line in result:
        print(f"OK     {line}")
    for warning in warnings:
        print(f"WARN   {warning}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
