#!/usr/bin/env python3
"""Build a slim undub folder for the PS Vita from the Japanese disc.

The undub (engine/MikuPan/src/mikupan/io/mikupan_undub.cpp) reads only the
archive entries listed in mikupan_undub_data.h from the Japanese disc, Zero
(SLPS-25074), plus its movies. This tool copies just those entries into a new
IMG_BD.BIN, writes an IMG_HD.BIN of the Japanese entry count that points at
them (every other entry is left empty), and copies MOVIE/ and MOVIE2/. The
result passes the same checks as the whole disc and is much smaller.

Input: the disc image (.iso) or a folder holding IMG_HD.BIN and IMG_BD.BIN.
Output: a folder to copy to ux0:data/MikuPan/undub/.

IMG_TEX_UNDUB.BIN (IMG_TEX_EU_UNDUB.BIN for the EU build) records the archive
layout it was baked from. Bake it with desktop MikuPan pointed at the folder
this tool writes, not at the disc, or the Vita rejects it.

Never write the output inside a Git checkout: it is game data.
"""

import argparse
import hashlib
import os
import re
import shutil
import struct
import sys
from pathlib import Path

SECTOR = 0x800
REPO_ROOT = Path(__file__).resolve().parent.parent
DATA_HEADER = (REPO_ROOT / "engine" / "MikuPan" / "src" / "mikupan" / "io"
               / "mikupan_undub_data.h")
MOVIE_FOLDERS = ("MOVIE", "MOVIE2")


def load_undub_table(header):
    text = header.read_text(encoding="ascii")
    count = re.search(r"#define\s+MIKUPAN_UNDUB_JP_FILE_COUNT\s+(\d+)", text)
    if count is None:
        sys.exit(f"MIKUPAN_UNDUB_JP_FILE_COUNT not found in {header}")
    table = text[text.index("mikupan_undub_files[]"):]
    table = table[:table.index("};")]
    entries = re.findall(
        r"\{\s*\w+\s*,\s*(\d+)\s*,\s*MIKUPAN_UNDUB_(\w+)\s*\}", table)
    if not entries:
        sys.exit(f"No undub entries found in {header}")
    return int(count.group(1)), entries


class IsoImage:
    """Just enough ISO 9660 to find files on a PS2 DVD image."""

    def __init__(self, path):
        self.file = open(path, "rb")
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
        self.size = os.path.getsize(path)

    def read_at(self, offset, size):
        if offset + size > self.size:
            sys.exit("Read past the end of a file")
        self.file.seek(offset)
        return self.file.read(size)


def find_in_folder(folder, name):
    for candidate in (name, name.lower()):
        path = folder / candidate
        if path.exists():
            return path
    return None


class Source:
    def __init__(self, path):
        self.iso = None
        self.folder = None
        if path.is_dir():
            self.folder = path
        elif path.suffix.lower() == ".bin":
            self.folder = path.parent
        else:
            self.iso = IsoImage(path)

    def open(self, name):
        if self.iso is not None:
            record = self.iso.find(name)
            return self.iso.open_file(record) if record else None
        path = find_in_folder(self.folder, name)
        return _Plain(path) if path else None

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
    args = ap.parse_args()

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

    wanted = sorted({int(no) for no, _ in entries})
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
    for _, kind in entries:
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
    print("Next: bake the undub texture pack with desktop MikuPan pointed at "
          "this folder, then copy the folder to ux0:data/MikuPan/undub/ and "
          "the pack to ux0:data/MikuPan/.")


if __name__ == "__main__":
    main()
