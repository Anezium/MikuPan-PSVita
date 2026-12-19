#!/usr/bin/env python3
"""Build a slim undub folder for the PS Vita and optionally bake its texture pack.

The undub (engine/MikuPan/src/mikupan/io/mikupan_undub.cpp) reads only the
archive entries listed in mikupan_undub_data.h from the Japanese disc, Zero
(SLPS-25074), plus its movies. This tool copies just those entries into a new
IMG_BD.BIN, writes an IMG_HD.BIN of the Japanese entry count that points at
them (every other entry is left empty), and copies MOVIE/ and MOVIE2/. The
result passes the same checks as the whole disc and is much smaller.

Input: the disc image (.iso) or a folder holding IMG_HD.BIN and IMG_BD.BIN.
Output: a folder to copy to ux0:data/MikuPan/undub/.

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
from pathlib import Path

SECTOR = 0x800
JP_SECTOR_BASE = 0x100000
JP_OFFSET = JP_SECTOR_BASE * SECTOR
MAX_ARCHIVE_SIZE = 0xFFFFFFFF
REPO_ROOT = Path(__file__).resolve().parent.parent
ENGINE_SRC = REPO_ROOT / "engine" / "MikuPan" / "src"
DATA_HEADER = ENGINE_SRC / "mikupan" / "io" / "mikupan_undub_data.h"
NAMES_HEADER = ENGINE_SRC / "os" / "eeiop" / "cdvd" / "fnameee.h"
MOVIE_FOLDERS = ("MOVIE", "MOVIE2")
PACK_NAMES = {"EU": "IMG_TEX_EU_UNDUB.BIN", "US": "IMG_TEX_UNDUB.BIN"}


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

    def __init__(self, path, stack=None):
        self.file = open(path, "rb")
        if stack is not None:
            stack.enter_context(self.file)
        pvd = self.read(16 * SECTOR, SECTOR)
        if pvd[0] != 1 or pvd[1:6] != b"CD001":
            sys.exit(f"{path} is not an ISO 9660 image")
        self.root = self.parse_record(pvd[156:190])

    def read(self, offset, size):
        self.file.seek(offset)
        data = self.file.read(size)
        if len(data) != size:
            sys.exit("Unexpected end of the disc image")
        return data

    @staticmethod
    def parse_record(raw):
        extent = struct.unpack_from("<I", raw, 2)[0]
        size = struct.unpack_from("<I", raw, 10)[0]
        flags = raw[25]
        name_len = raw[32]
        name = raw[33:33 + name_len].decode("ascii", "replace")
        return {"extent": extent, "size": size, "flags": flags,
                "name": name.split(";")[0].upper()}

    def list_dir(self, record):
        if not self.is_dir(record) or record["size"] > 4 * 1024 * 1024:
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
            record = match[0]
        if record["flags"] & 0x80:
            sys.exit(f"{path} spans several extents, which is not supported")
        return record

    def is_dir(self, record):
        return bool(record["flags"] & 0x02)

    def open_file(self, record):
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


class _Plain:
    def __init__(self, path):
        self.file = open(path, "rb")
        self.size = os.fstat(self.file.fileno()).st_size

    def read_at(self, offset, size):
        if offset + size > self.size:
            sys.exit("Read past the end of a file")
        self.file.seek(offset)
        data = self.file.read(size)
        if len(data) != size:
            sys.exit(f"Unexpected end of {self.file.name}")
        return data


def find_in_folder(folder, name):
    for candidate in (name, name.lower()):
        path = folder / candidate
        if path.exists():
            return path
    return None


class Source:
    def __init__(self, path, stack=None):
        self.stack = stack
        self.iso = None
        self.folder = None
        if path.is_dir():
            self.folder = path
        elif path.suffix.lower() == ".bin":
            self.folder = path.parent
        else:
            self.iso = IsoImage(path, stack)

    def open(self, name):
        if self.iso is not None:
            record = self.iso.find(name)
            return self.iso.open_file(record) if record else None
        path = find_in_folder(self.folder, name)
        if not path:
            return None
        reader = _Plain(path)
        if self.stack is not None:
            self.stack.enter_context(reader.file)
        return reader

    def movies(self, folder):
        """(name, reader) of every .PSS in `folder` of the disc."""
        if self.iso is not None:
            record = self.iso.find(folder)
            if record is None or not self.iso.is_dir(record):
                return []
            return [(e["name"], self.iso.open_file(e))
                    for e in self.iso.list_dir(record)
                    if e["name"].endswith(".PSS")]
        path = find_in_folder(self.folder, folder)
        if path is None or not path.is_dir():
            return []
        return [(p.name.upper(), _Plain(p)) for p in sorted(path.iterdir())
                if p.suffix.upper() == ".PSS"]


def inside_git_checkout(path):
    for parent in [path, *path.parents]:
        if (parent / ".git").exists():
            return parent
    return None


def copy_stream(reader, dst, chunk=8 << 20):
    pos = 0
    while pos < reader.size:
        size = min(chunk, reader.size - pos)
        dst.write(reader.read_at(pos, size))
        pos += size


def open_local_archive(path, output, entries):
    if not path.exists():
        sys.exit(f"Local game data path does not exist: {path}")
    local = Source(path.resolve())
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
    return region, pairs, bytearray(hd.read_at(0, hd.size)), bd


def verify_pack(path, hd, bd_size):
    # PackHeader in mikupan_bake_format.h.
    with path.open("rb") as pack:
        header = pack.read(128)
        if len(header) != 128 or header[:4] != b"MPTX":
            sys.exit("Baked pack has an invalid MPTX header")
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
        if hd_size != len(hd) or hd_offset + hd_size > pack_size:
            sys.exit("Baked pack has an invalid embedded IMG_HD.BIN range")
        pack.seek(hd_offset)
        if pack.read(hd_size) != hd:
            sys.exit("Baked pack's embedded IMG_HD.BIN does not match the merged archive")
    print(f"Pack verified: MPTX, {entry_count} entries, merged HD matches, "
          f"merged BD {bd_size} bytes, pack {pack_size} bytes")


def bake_pack(slim, pack_out, sgdstitch, keep_merged, local_archive):
    region, pairs, hd, local_bd = local_archive
    jp_hd = (slim / "IMG_HD.BIN").read_bytes()
    jp_bd = _Plain(slim / "IMG_BD.BIN")
    bd_size = JP_OFFSET + jp_bd.size
    if bd_size > MAX_ARCHIVE_SIZE:
        sys.exit(f"Merged IMG_BD.BIN would exceed {MAX_ARCHIVE_SIZE} bytes")
    for no, jp in pairs:
        start, length = struct.unpack_from("<II", jp_hd, jp * 8)
        struct.pack_into("<II", hd, no * 8, start + JP_SECTOR_BASE, length)

    pack_out.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="undub-merged-", dir=pack_out))
    merged_hd, merged_bd = work / "IMG_HD.BIN", work / "IMG_BD.BIN"
    merged_ready = False
    try:
        merged_hd.write_bytes(hd)
        with merged_bd.open("wb") as dst:
            copy_stream(local_bd, dst)
            # The unwritten gap reads as zeros without taking up disk space.
            dst.seek(JP_OFFSET)
            copy_stream(jp_bd, dst)
        merged_ready = True
        print(f"Baking {region} undub texture pack with sgdstitch", flush=True)
        with tempfile.TemporaryDirectory(prefix="bake-", dir=work) as staged:
            command = [sgdstitch, "bake", str(merged_hd), str(merged_bd),
                       "--names", str(NAMES_HEADER), "--out", staged]
            try:
                subprocess.run(command, check=True)
            except subprocess.CalledProcessError as exc:
                sys.exit(f"sgdstitch bake failed (exit code {exc.returncode})")
            baked = Path(staged) / "IMG_TEX.BIN"
            verify_pack(baked, hd, bd_size)
            pack = pack_out / PACK_NAMES[region]
            baked.replace(pack)
    finally:
        if keep_merged and merged_ready:
            print(f"Merged archive kept in {work}")
        else:
            shutil.rmtree(work)
    print(f"Pack written to {pack}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("source", type=Path,
                    help="Zero (SLPS-25074) disc image, or a folder holding "
                         "IMG_HD.BIN and IMG_BD.BIN")
    ap.add_argument("output", type=Path,
                    help="folder to write; copy it to ux0:data/MikuPan/undub/")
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
    args = ap.parse_args()
    if args.bake is None and (args.sgdstitch or args.pack_out or args.keep_merged):
        ap.error("--sgdstitch, --pack-out and --keep-merged require --bake")

    if not args.source.exists():
        sys.exit(f"Source path does not exist: {args.source}")
    source = args.source.resolve()
    output = args.output.resolve()
    if output == source or (source.is_file() and output == source.parent):
        sys.exit("Refusing to write output into the source folder")
    repo = inside_git_checkout(output)
    if repo is not None:
        sys.exit(f"Refusing to write game data inside the Git checkout {repo}")

    file_count, entries = load_undub_table(DATA_HEADER)
    if args.bake is not None:
        pack_out = args.pack_out.resolve() if args.pack_out else output.parent
        repo = inside_git_checkout(pack_out)
        if repo is not None:
            sys.exit(f"Refusing to write game data inside the Git checkout {repo}")
        sgdstitch = shutil.which(args.sgdstitch or "sgdstitch")
        if sgdstitch is None:
            sys.exit("sgdstitch executable not found: use --sgdstitch PATH or add it to PATH")
        local_archive = open_local_archive(args.bake, output, entries)

    src = Source(source)

    hd_reader = src.open("IMG_HD.BIN")
    bd_reader = src.open("IMG_BD.BIN")
    if hd_reader is None or bd_reader is None:
        sys.exit("IMG_HD.BIN and IMG_BD.BIN were not found in the source")
    hd = hd_reader.read_at(0, hd_reader.size)
    if len(hd) != file_count * 8:
        sys.exit(f"IMG_HD.BIN has {len(hd) // 8} entries, the Japanese disc "
                 f"has {file_count}: this is not Zero (SLPS-25074)")
    if bd_reader.size % SECTOR != 0:
        sys.exit("IMG_BD.BIN is incomplete")

    wanted = sorted({jp for _, jp, _ in entries})
    output.mkdir(parents=True, exist_ok=True)

    new_hd = bytearray(file_count * 8)
    digests = {}
    sector = 0
    with open(output / "IMG_BD.BIN", "wb") as bd_out:
        for no in wanted:
            start, length = struct.unpack_from("<II", hd, no * 8)
            if length == 0 or start * SECTOR + length > bd_reader.size:
                sys.exit(f"Entry {no} is missing from IMG_BD.BIN: the disc "
                         "is incomplete")
            data = bd_reader.read_at(start * SECTOR, length)
            digests[no] = hashlib.sha256(data).hexdigest()
            bd_out.write(data)
            bd_out.write(b"\0" * (-length % SECTOR))
            struct.pack_into("<II", new_hd, no * 8, sector, length)
            sector += (length + SECTOR - 1) // SECTOR
    (output / "IMG_HD.BIN").write_bytes(new_hd)

    # Read back what was written, as the undub will.
    bd_written = _Plain(output / "IMG_BD.BIN")
    for no in wanted:
        start, length = struct.unpack_from("<II", new_hd, no * 8)
        data = bd_written.read_at(start * SECTOR, length)
        if hashlib.sha256(data).hexdigest() != digests[no]:
            sys.exit(f"Entry {no} does not read back intact")

    movie_bytes = 0
    movie_count = 0
    if not args.no_movies:
        for folder in MOVIE_FOLDERS:
            movies = src.movies(folder)
            if not movies:
                continue
            (output / folder).mkdir(exist_ok=True)
            for name, reader in movies:
                with open(output / folder / name, "wb") as dst:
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
    print(f"Written to {output}")
    if args.bake is not None:
        bake_pack(output, pack_out, sgdstitch, args.keep_merged, local_archive)
        print("Next: copy the slim folder to ux0:data/MikuPan/undub/ and the pack "
              "to ux0:data/MikuPan/. The pack only matches this slim folder, "
              "not the full Japanese disc.")
    else:
        print("Next: use --bake LOCAL_DATA with sgdstitch to bake a pack for this "
              "slim folder, not the full Japanese disc. Copy the slim folder to "
              "ux0:data/MikuPan/undub/ and the pack to ux0:data/MikuPan/.")


if __name__ == "__main__":
    try:
        main()
    except OSError as exc:
        sys.exit(str(exc))
