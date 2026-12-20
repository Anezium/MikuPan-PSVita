#!/usr/bin/env python3
"""Build a slim undub folder for the PS Vita and optionally bake its texture pack.

The undub (engine/MikuPan/src/mikupan/io/mikupan_undub.cpp) reads only the
archive entries listed in mikupan_undub_data.h from the Japanese disc, Zero
(SLPS-25074), plus its movies. This tool copies just those entries into a new
IMG_BD.BIN, writes an IMG_HD.BIN of the Japanese entry count that points at
them (every other entry is left empty), and copies MOVIE/ and MOVIE2/. The
result passes the same checks as the whole disc and is much smaller.

Input: the disc image (.iso) or a folder holding IMG_HD.BIN and IMG_BD.BIN.
Output: a new or empty folder to copy to ux0:data/MikuPan/undub/.

Pass --bake LOCAL_DATA to bake with sgdstitch. LOCAL_DATA is the EU or US game
data folder (or ISO) used on the Vita. Copy IMG_TEX_EU_UNDUB.BIN (EU) or
IMG_TEX_UNDUB.BIN (US) to ux0:data/MikuPan/. The pack matches only that game
data and the slim folder this run writes, not the full Japanese disc.

Never write the output inside a Git checkout: it is game data.
"""

import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from contextlib import ExitStack
from pathlib import Path

SECTOR = 0x800
JP_SECTOR_BASE = 0x100000
JP_OFFSET = JP_SECTOR_BASE * SECTOR
MAX_ARCHIVE_SIZE = 0xFFFFFFFF
SCRIPT_DIR = Path(__file__).resolve().parent
ENGINE_SRC = SCRIPT_DIR / "source" / "src"  # Standalone VitaDataKit
if not ENGINE_SRC.is_dir():
    ENGINE_SRC = (
        SCRIPT_DIR.parent / "src"
        if (SCRIPT_DIR.parent / "src" / "mikupan").is_dir()
        else SCRIPT_DIR.parent / "engine" / "MikuPan" / "src"
    )
DATA_HEADER = ENGINE_SRC / "mikupan" / "io" / "mikupan_undub_data.h"
NAMES_HEADER = ENGINE_SRC / "os" / "eeiop" / "cdvd" / "fnameee.h"
MOVIE_FOLDERS = ("MOVIE", "MOVIE2")
PACK_NAMES = {"EU": "IMG_TEX_EU_UNDUB.BIN", "US": "IMG_TEX_UNDUB.BIN"}


def disc_name(name):
    name = name.upper()
    return name[:-2] if name.endswith(";1") else name


def load_undub_table(header):
    text = header.read_text(encoding="ascii")
    count = re.search(r"#define\s+MIKUPAN_UNDUB_JP_FILE_COUNT\s+(\d+)", text)
    if count is None:
        sys.exit(f"MIKUPAN_UNDUB_JP_FILE_COUNT not found in {header}")
    table = re.search(r"mikupan_undub_files\[\]\s*=\s*\{(.*?)\};", text, re.S)
    if table is None:
        sys.exit(f"Undub entry table not found in {header}")
    row = r"\{\s*(\w+)\s*,\s*(\d+)\s*,\s*MIKUPAN_UNDUB_(\w+)\s*\}\s*,?"
    body = table.group(1)
    entries = [(symbol, int(jp), kind)
               for symbol, jp, kind in re.findall(row, body)]
    if not entries or re.sub(row, "", body).strip():
        sys.exit(f"Cannot parse undub entries in {header}")
    file_count = int(count.group(1))
    if any(jp >= file_count for _, jp, _ in entries):
        sys.exit(f"Japanese entry number out of range in {header}")
    return file_count, entries


def load_name_tables(header):
    text = header.read_text(encoding="ascii")
    regions = re.search(r"^#ifdef[ \t]+BUILD_EU_VERSION\s*$(.*?)"
                        r"^#else\s*$(.*?)^#endif\b", text, re.M | re.S)
    if regions is None:
        sys.exit(f"EU and US name tables not found in {header}")
    tables = {}
    for region, section in zip(("EU", "US"), regions.groups()):
        table = re.fullmatch(r"\s*char\s*\*\s*file_name\[\]\s*=\s*\{(.*?)\};\s*",
                             section, re.S)
        name = r'"([^"\\\n]+)"'
        if table is None or not re.fullmatch(
                rf"\s*(?:{name}\s*,\s*)*{name}\s*,?\s*", table.group(1)):
            sys.exit(f"Cannot parse the {region} name table in {header}")
        tables[region] = re.findall(name, table.group(1))
    return tables


def resolve_undub_pairs(entries, names, region):
    # The enum name is the uppercased basename with dots replaced by underscores.
    by_symbol = {}
    for no, path in enumerate(names):
        symbol = path.rsplit("/", 1)[-1].upper().replace(".", "_")
        by_symbol.setdefault(symbol, []).append(no)
    pairs = []
    seen = set()
    for symbol, jp, _ in entries:
        matches = by_symbol.get(symbol, [])
        if len(matches) != 1:
            sys.exit(f"{symbol} has {len(matches)} matches in the {region} name table")
        no = matches[0]
        if no in seen:
            sys.exit(f"{symbol} occurs more than once in the undub table")
        seen.add(no)
        pairs.append((no, jp))
    return pairs


class IsoImage:
    """Just enough ISO 9660 to find files on a PS2 DVD image."""

    def __init__(self, stream):
        self.file = stream
        self.size = os.fstat(stream.fileno()).st_size
        for sector in range(16, 48):
            pvd = self.read(sector * SECTOR, SECTOR)
            if pvd[1:7] != b"CD001\x01" or pvd[0] == 255:
                break
            if pvd[0] == 1:
                if struct.unpack_from("<H", pvd, 128)[0] != SECTOR:
                    sys.exit("Expected an ISO image with 2048-byte sectors")
                self.root = self.parse_record(pvd[156:190])
                return
        sys.exit(f"{stream.name} is not an ISO 9660 image")

    def read(self, offset, size):
        if offset + size > self.size:
            sys.exit("Unexpected end of the disc image")
        self.file.seek(offset)
        data = self.file.read(size)
        if len(data) != size:
            sys.exit("Unexpected end of the disc image")
        return data

    @staticmethod
    def parse_record(raw):
        if len(raw) < 34 or raw[0] != len(raw) or not 0 < raw[32] <= len(raw) - 33:
            sys.exit("Invalid ISO directory record")
        extent = struct.unpack_from("<I", raw, 2)[0] + raw[1]
        size = struct.unpack_from("<I", raw, 10)[0]
        flags = raw[25]
        name_len = raw[32]
        name = raw[33:33 + name_len].decode("ascii", "replace")
        return {"extent": extent, "size": size, "flags": flags,
                "interleaved": any(raw[26:28]), "name": disc_name(name)}

    def list_dir(self, record):
        if (not self.is_dir(record) or record["size"] > 4 * 1024 * 1024
                or record["flags"] & 0x80 or record["interleaved"]):
            sys.exit("Unsupported ISO directory layout")
        data = self.read(record["extent"] * SECTOR, record["size"])
        pos = 0
        out = []
        while pos < len(data):
            length = data[pos]
            if length == 0:
                pos = (pos // SECTOR + 1) * SECTOR
                continue
            entry = self.parse_record(data[pos:pos + length])
            if entry["name"] not in ("\x00", "\x01"):
                out.append(entry)
            pos += length
        return out

    def find(self, path):
        record = self.root
        for part in path.upper().split("/"):
            match = [e for e in self.list_dir(record) if e["name"] == part]
            if not match:
                return None
            if len(match) != 1:
                sys.exit(f"Duplicate or multi-extent ISO entry: {path}")
            record = match[0]
        if record["flags"] & 0x80:
            sys.exit(f"{path} spans several extents, which is not supported")
        return record

    def is_dir(self, record):
        return bool(record["flags"] & 0x02)

    def open_file(self, record):
        if self.is_dir(record) or record["flags"] & 0x80 or record["interleaved"]:
            sys.exit(f"Unsupported ISO file layout for {record['name']}")
        if record["extent"] * SECTOR + record["size"] > self.size:
            sys.exit(f"Truncated ISO file {record['name']}")
        return _Slice(self.file, record["extent"] * SECTOR, record["size"])


class _Slice:
    def __init__(self, file, offset, size):
        self.file, self.offset, self.size = file, offset, size

    def read_at(self, offset, size):
        if offset + size > self.size:
            sys.exit("Read past the end of a file on the disc")
        self.file.seek(self.offset + offset)
        data = self.file.read(size)
        if len(data) != size:
            sys.exit("Unexpected end of file on the disc")
        return data


def plain_file(stream):
    return _Slice(stream, 0, os.fstat(stream.fileno()).st_size)


def find_in_folder(folder, name):
    matches = [p for p in folder.iterdir() if disc_name(p.name) == name.upper()]
    if len(matches) > 1:
        sys.exit(f"Multiple files match {name} in {folder}")
    return matches[0] if matches else None


class Source:
    def __init__(self, path, stack):
        self.stack = stack
        self.iso = None
        self.folder = None
        if path.is_dir():
            self.folder = path
        elif not path.is_file():
            sys.exit(f"Expected a regular ISO file or extracted directory: {path}")
        elif path.suffix.lower() == ".bin":
            self.folder = path.parent
        else:
            self.iso = IsoImage(stack.enter_context(path.open("rb")))

    def open(self, name):
        if self.iso is not None:
            record = self.iso.find(name)
            return self.iso.open_file(record) if record else None
        path = find_in_folder(self.folder, name)
        if path is None:
            return None
        if path.is_symlink() or not path.is_file():
            sys.exit(f"Expected a regular file: {path}")
        return plain_file(self.stack.enter_context(path.open("rb")))

    def movies(self, folder):
        """Yield Japanese movies, excluding disc padding and unsafe host paths."""
        if self.iso is not None:
            record = self.iso.find(folder)
            if record is None:
                return
            entries = ((e["name"], e) for e in self.iso.list_dir(record))
        else:
            path = find_in_folder(self.folder, folder)
            if path is None:
                return
            if path.is_symlink() or not path.is_dir() or path.resolve().parent != self.folder:
                sys.exit(f"Expected an ordinary movie directory: {path}")
            entries = ((disc_name(p.name), p) for p in sorted(path.iterdir()))
        seen = set()
        for name, item in entries:
            if not name.endswith(".PSS") or name == "DUMMY.PSS":
                continue
            if (not re.fullmatch(r"[A-Z0-9_-]+\.PSS", name)
                    or re.fullmatch(r"(?:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])\.PSS", name)):
                sys.exit(f"Unsafe movie name in {folder}: {name!r}")
            if name in seen:
                sys.exit(f"Duplicate movie {folder}/{name}")
            seen.add(name)
            if self.iso is not None:
                yield name, self.iso.open_file(item)
            else:
                if item.is_symlink() or not item.is_file():
                    sys.exit(f"Expected a regular movie file: {item}")
                with item.open("rb") as stream:
                    yield name, plain_file(stream)


def inside_git_checkout(path):
    for parent in [path, *path.parents]:
        if (parent / ".git").exists():
            return parent
    return None


def copy_stream(reader, dst, offset=0, length=None, digest=None):
    remaining = reader.size if length is None else length
    while remaining:
        size = min(8 << 20, remaining)
        data = reader.read_at(offset, size)
        if dst is not None:
            dst.write(data)
        if digest is not None:
            digest.update(data)
        offset += size
        remaining -= size


def open_local_archive(path, output, entries, stack):
    if not path.exists():
        sys.exit(f"Local game data path does not exist: {path}")
    local = Source(path.resolve(), stack)
    if local.folder is not None and (local.folder == output
                                     or (output.exists() and output.samefile(local.folder))):
        sys.exit("Refusing to write the slim archive into the local game data folder")
    hd = local.open("IMG_HD.BIN")
    bd = local.open("IMG_BD.BIN")
    if hd is None or bd is None:
        sys.exit("IMG_HD.BIN and IMG_BD.BIN were not found in the local game data")
    if not 0 < bd.size <= JP_OFFSET:
        sys.exit(f"Local IMG_BD.BIN must be nonempty and at most {JP_OFFSET} bytes")
    tables = load_name_tables(NAMES_HEADER)
    regions = [region for region, names in tables.items() if hd.size == len(names) * 8]
    if len(regions) != 1:
        expected = ", ".join(f"{r}: {len(names)} entries" for r, names in tables.items())
        sys.exit(f"Local IMG_HD.BIN size ({hd.size} bytes) does not identify a "
                 f"single region ({expected})")
    region = regions[0]
    pairs = resolve_undub_pairs(entries, tables[region], region)
    raw = bytearray(hd.read_at(0, hd.size))
    for no, (sector, length) in enumerate(struct.iter_unpack("<II", raw)):
        if sector * SECTOR + length > bd.size:
            sys.exit(f"Entry {no} extends beyond the local IMG_BD.BIN")
    return region, pairs, raw, bd


def verify_pack(path, hd, bd_size):
    # PackHeader in mikupan_bake_format.h.
    with path.open("rb") as pack:
        header = pack.read(128)
        if len(header) != 128 or header[:8] != struct.pack("<4sI", b"MPTX", 4):
            sys.exit("Baked pack has an invalid MPTX v4 header")
        entry_count, = struct.unpack_from("<I", header, 0x14)
        hd_offset, hd_size, source_bd_size, pack_size = struct.unpack_from(
            "<QI4xQQ", header, 0x28)
        if entry_count != len(hd) // 8:
            sys.exit(f"Baked pack has {entry_count} entries, expected {len(hd) // 8}")
        if pack_size != os.fstat(pack.fileno()).st_size:
            sys.exit("Baked pack size does not match its header")
        if source_bd_size != bd_size:
            sys.exit(f"Baked pack records IMG_BD.BIN as {source_bd_size} bytes, "
                     f"expected {bd_size}")
        if hd_size != len(hd) or hd_offset < 128 or hd_offset + hd_size > pack_size:
            sys.exit("Baked pack has an invalid embedded IMG_HD.BIN range")
        pack.seek(hd_offset)
        if pack.read(hd_size) != hd:
            sys.exit("Baked pack's embedded IMG_HD.BIN does not match the merged archive")
    print(f"Pack verified: MPTX, {entry_count} entries, merged HD matches, "
          f"merged BD {bd_size} bytes, pack {pack_size} bytes")


def bake_pack(slim, pack_out, sgdstitch, keep_merged, local_archive):
    region, pairs, hd, local_bd = local_archive
    jp_hd = (slim / "IMG_HD.BIN").read_bytes()
    jp_bd = slim / "IMG_BD.BIN"
    bd_size = JP_OFFSET + jp_bd.stat().st_size
    if bd_size > MAX_ARCHIVE_SIZE:
        sys.exit(f"Merged IMG_BD.BIN would exceed {MAX_ARCHIVE_SIZE} bytes")
    for no, jp in pairs:
        start, length = struct.unpack_from("<II", jp_hd, jp * 8)
        struct.pack_into("<II", hd, no * 8, start + JP_SECTOR_BASE, length)

    pack = pack_out / PACK_NAMES[region]
    if pack.is_symlink() or pack.exists():
        sys.exit(f"Refusing to overwrite an existing pack: {pack}")
    pack_out.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="undub-merged-", dir=pack_out))
    merged_hd, merged_bd = work / "IMG_HD.BIN", work / "IMG_BD.BIN"
    merged_ready = False
    try:
        merged_hd.write_bytes(hd)
        with merged_bd.open("xb") as dst, jp_bd.open("rb") as src:
            copy_stream(local_bd, dst)
            # The runtime presents the same zero-filled gap before the JP data.
            dst.seek(JP_OFFSET)
            shutil.copyfileobj(src, dst, length=8 << 20)
        merged_ready = True
        print(f"Baking {region} undub texture pack with sgdstitch", flush=True)
        with tempfile.TemporaryDirectory(prefix="bake-", dir=work) as staged:
            # Windows starts the executable with a Unicode cwd, but MinGW's
            # narrow argv cannot represent every path in a localized home folder.
            staged = Path(staged)
            shutil.copyfile(NAMES_HEADER, staged / "fnameee.h")
            command = [sgdstitch, "bake", merged_hd.name, merged_bd.name,
                       "--names", staged.name + "/fnameee.h", "--out", staged.name]
            try:
                subprocess.run(command, cwd=work, check=True)
            except subprocess.CalledProcessError as exc:
                sys.exit(f"sgdstitch bake failed (exit code {exc.returncode})")
            baked = staged / "IMG_TEX.BIN"
            verify_pack(baked, hd, bd_size)
            if pack.is_symlink() or pack.exists():
                sys.exit(f"Pack appeared during preparation: {pack}")
            baked.replace(pack)
    finally:
        if keep_merged and merged_ready:
            print(f"Merged archive kept in {work}")
        else:
            shutil.rmtree(work)
    return pack


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("source", type=Path,
                    help="Zero (SLPS-25074) disc image, or a folder holding "
                         "IMG_HD.BIN and IMG_BD.BIN")
    ap.add_argument("output", type=Path,
                    help="new or empty folder to copy to ux0:data/MikuPan/undub/")
    ap.add_argument("--no-movies", action="store_true",
                    help="leave the Japanese movies out (the release's own "
                         "movies play instead)")
    ap.add_argument("--bake", type=Path, metavar="LOCAL_DATA",
                    help="bake the undub texture pack for this EU or US data folder or ISO")
    ap.add_argument("--sgdstitch", metavar="PATH",
                    help="sgdstitch executable (default: find sgdstitch in PATH)")
    ap.add_argument("--pack-out", type=Path, metavar="DIR",
                    help="folder for the pack (default: parent of the slim folder)")
    ap.add_argument("--keep-merged", action="store_true",
                    help="keep the merged archive in a subfolder of the pack folder")
    args = ap.parse_args(argv)
    if args.bake is None and (args.sgdstitch or args.pack_out or args.keep_merged):
        ap.error("--sgdstitch, --pack-out and --keep-merged require --bake")

    with ExitStack() as stack:
        prepare(args, stack)


def destination(path, src):
    if path.is_symlink():
        sys.exit(f"Refusing a symbolic link as output: {path}")
    path = path.resolve()
    if src.folder and (path == src.folder or src.folder in path.parents):
        sys.exit("Refusing to write output into the Japanese source folder")
    repo = inside_git_checkout(path)
    if repo is not None:
        sys.exit(f"Refusing to write game data inside the Git checkout {repo}")
    return path


def prepare(args, stack):
    if not args.source.exists():
        sys.exit(f"Source path does not exist: {args.source}")
    src = Source(args.source.resolve(), stack)
    output = destination(args.output, src)
    if output.exists() and (not output.is_dir() or any(output.iterdir())):
        sys.exit(f"Choose a new or empty output folder: {output}")

    file_count, entries = load_undub_table(DATA_HEADER)
    if args.bake is not None:
        pack_out = destination(args.pack_out or output.parent, src)
        sgdstitch = shutil.which(args.sgdstitch or "sgdstitch")
        if sgdstitch is None:
            sys.exit("sgdstitch executable not found: use --sgdstitch PATH or add it to PATH")
        sgdstitch = str(Path(sgdstitch).resolve())
        local_archive = open_local_archive(args.bake, output, entries, stack)

    # Keep incomplete files private, even when running outside prepare_data.py.
    output.parent.mkdir(parents=True, exist_ok=True)
    work = Path(stack.enter_context(tempfile.TemporaryDirectory(
        prefix="undub-slim-", dir=output.parent)))
    slim = work / "undub"
    write_slim(src, slim, file_count, entries, args.no_movies)
    if args.bake is not None:
        target = pack_out
        if pack_out == output or output in pack_out.parents:
            target = slim / pack_out.relative_to(output)
        pack = bake_pack(slim, target, sgdstitch, args.keep_merged, local_archive)
    if output.exists():
        output.rmdir()  # Works only if the existing directory is still empty.
    slim.rename(output)
    print(f"Written to {output}")
    if args.bake is not None:
        print(f"Pack written to {pack_out / pack.name}")
        print("Next: copy the slim folder to ux0:data/MikuPan/undub/ and the pack "
              "to ux0:data/MikuPan/. The pack only matches this slim folder, "
              "not the full Japanese disc.")
    else:
        print("Next: use --bake LOCAL_DATA with sgdstitch to bake a pack for this "
              "slim folder, not the full Japanese disc. Copy the slim folder to "
              "ux0:data/MikuPan/undub/ and the pack to ux0:data/MikuPan/.")


def write_slim(src, output, file_count, entries, no_movies):
    hd_reader = src.open("IMG_HD.BIN")
    bd_reader = src.open("IMG_BD.BIN")
    if hd_reader is None or bd_reader is None:
        sys.exit("IMG_HD.BIN and IMG_BD.BIN were not found in the source")
    if hd_reader.size != file_count * 8:
        sys.exit(f"IMG_HD.BIN has {hd_reader.size // 8} entries, the Japanese disc "
                 f"has {file_count}: this is not Zero (SLPS-25074)")
    hd = hd_reader.read_at(0, hd_reader.size)
    if not bd_reader.size or bd_reader.size % SECTOR != 0:
        sys.exit("IMG_BD.BIN is incomplete")

    wanted = sorted({jp for _, jp, _ in entries})
    output.mkdir()

    new_hd = bytearray(file_count * 8)
    digests = {}
    sector = 0
    with open(output / "IMG_BD.BIN", "xb") as bd_out:
        for no in wanted:
            start, length = struct.unpack_from("<II", hd, no * 8)
            if length == 0 or start * SECTOR + length > bd_reader.size:
                sys.exit(f"Entry {no} is missing from IMG_BD.BIN: the disc "
                         "is incomplete")
            if JP_OFFSET + sector * SECTOR + length + (-length % SECTOR) > MAX_ARCHIVE_SIZE:
                sys.exit("Japanese data is too large for the merged archive")
            digest = hashlib.sha256()
            copy_stream(bd_reader, bd_out, start * SECTOR, length, digest)
            digests[no] = digest.digest()
            bd_out.write(b"\0" * (-length % SECTOR))
            struct.pack_into("<II", new_hd, no * 8, sector, length)
            sector += (length + SECTOR - 1) // SECTOR
    (output / "IMG_HD.BIN").write_bytes(new_hd)

    # Read back what was written, as the undub will.
    with (output / "IMG_BD.BIN").open("rb") as stream:
        bd_written = plain_file(stream)
        for no in wanted:
            start, length = struct.unpack_from("<II", new_hd, no * 8)
            digest = hashlib.sha256()
            copy_stream(bd_written, None, start * SECTOR, length, digest)
            if digest.digest() != digests[no]:
                sys.exit(f"Entry {no} does not read back intact")

    movie_bytes = 0
    movie_count = 0
    if not no_movies:
        for folder in MOVIE_FOLDERS:
            for name, reader in src.movies(folder):
                if not reader.size:
                    sys.exit(f"Empty movie: {folder}/{name}")
                (output / folder).mkdir(exist_ok=True)
                with open(output / folder / name, "xb") as dst:
                    copy_stream(reader, dst)
                if (output / folder / name).stat().st_size != reader.size:
                    sys.exit(f"{folder}/{name} was not copied whole")
                movie_bytes += reader.size
                movie_count += 1

    kinds = {}
    for _, _, kind in entries:
        kinds[kind.lower()] = kinds.get(kind.lower(), 0) + 1
    bd_size = (output / "IMG_BD.BIN").stat().st_size
    mib = 1024 * 1024
    print(f"Entries      : {len(wanted)} ("
          + ", ".join(f"{v} {k}" for k, v in sorted(kinds.items())) + ")")
    print(f"IMG_BD.BIN   : {bd_size / mib:.1f} MiB (disc: "
          f"{bd_reader.size / mib:.1f} MiB)")
    print(f"Movies       : {movie_count} files, {movie_bytes / mib:.1f} MiB")
    print(f"Total        : {(bd_size + len(new_hd) + movie_bytes) / mib:.1f} MiB")


if __name__ == "__main__":
    # Redirected Windows output may be encoded with a legacy code page.
    sys.stdout.reconfigure(errors="backslashreplace")
    try:
        main()
    except OSError as exc:
        sys.exit(str(exc))
