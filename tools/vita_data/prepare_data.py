#!/usr/bin/env python3
"""Prepare Project Zero EU for Vita offline, optionally adding Japanese voices and text from Zero."""
# SPDX-License-Identifier: AGPL-3.0-only
import argparse
from contextlib import ExitStack
from pathlib import Path
import os
import shutil
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from check_data import (BD, CN_TEXT, DISC_ID, EU_PACK, HD, JP_TEXT, TITLE_ID, UNDUB_TOOL, InvalidData,
                        check_archives, check_folder, check_index_size, eu_only, movie_paths, require)

KIT = Path(__file__).resolve().parent
TEXT_TOOL = UNDUB_TOOL.with_name("make_japanese_text.py")
CHINESE_TEXT_TOOL = UNDUB_TOOL.with_name("make_chinese_text.py")
SOURCE = KIT / "source"
if not SOURCE.is_dir():
    SOURCE = KIT.parents[1] if (KIT.parents[1] / "src/mikupan").is_dir() else KIT.parents[1] / "engine/MikuPan"
SECTOR = 2048


def copy_slice(stream, offset, length, output):
    stream.seek(offset)
    with output.open("xb") as target:
        while length:
            block = stream.read(min(length, 1024 * 1024))
            require(block, f"Unexpected end of input while copying {output.name}.")
            target.write(block)
            length -= len(block)


def normalized(name):
    name = name.upper()
    return name[:-2] if name.endswith(";1") else name


class Extracted:
    def __init__(self, path):
        self.root = path
        self.directories = {}

    def record(self, name):
        path = self.root
        for part in name.split("/"):
            if not path.is_dir():
                return None
            if path not in self.directories:
                listing = {}
                for child in path.iterdir():
                    listing.setdefault(normalized(child.name), []).append(child)
                self.directories[path] = listing
            matches = self.directories[path].get(part, [])
            if not matches:
                return None
            require(len(matches) == 1, f"Multiple files match {name} in the source.")
            path = matches[0]
            require(not path.is_symlink(), f"Extracted input must contain ordinary files and folders ({name}).")
        return (path, path.stat().st_size) if path.is_file() else None

    @staticmethod
    def copy(record, output):
        path, size = record
        with path.open("rb") as stream:
            copy_slice(stream, 0, size, output)


class Iso9660:
    """Read contiguous 2048-byte ISO 9660 records. Only fixed game paths are copied."""
    def __init__(self, stream):
        self.file = stream
        self.size = os.fstat(stream.fileno()).st_size
        self.directories = {}
        for sector in range(16, 48):
            pvd = self.read(sector * SECTOR, SECTOR)
            require(pvd[1:6] == b"CD001" and pvd[6] == 1, "Expected an uncompressed ISO 9660 image or extracted folder.")
            if pvd[0] == 1:
                require(struct.unpack_from("<H", pvd, 128)[0] == SECTOR, "Unsupported disc sector size.")
                self.root = self.parse(pvd[156:190])[1]
                break
            if pvd[0] == 255:
                break
        else:
            raise InvalidData("Missing ISO 9660 primary descriptor.")
        require(hasattr(self, "root") and self.root[2] & 2, "Missing ISO 9660 root directory.")

    def read(self, offset, length):
        self.file.seek(offset)
        data = self.file.read(length)
        require(len(data) == length, "Truncated ISO 9660 image.")
        return data

    @staticmethod
    def parse(data):
        require(len(data) >= 34 and 33 + data[32] <= len(data), "Malformed ISO directory entry.")
        start = (struct.unpack_from("<I", data, 2)[0] + data[1]) * SECTOR
        length = struct.unpack_from("<I", data, 10)[0]
        name = data[33:33 + data[32]].decode("ascii", "replace")
        return normalized(name), (start, length, data[25], data[26:28])

    def listing(self, directory):
        if directory in self.directories:
            return self.directories[directory]
        start, length, flags, interleave = directory
        require(flags & 2 and length <= 4 * 1024 * 1024 and not flags & 128 and not any(interleave),
                "Unsupported ISO 9660 directory layout.")
        data = self.read(start, length)
        result = {}
        pos = 0
        while pos < length:
            n = data[pos]
            if not n:
                pos += SECTOR - pos % SECTOR
                continue
            require(pos + n <= length, "Truncated ISO directory record.")
            name, record = self.parse(data[pos:pos+n])
            result.setdefault(name, []).append(record)
            pos += n
        self.directories[directory] = result
        return result

    def record(self, name):
        record = self.root
        for part in name.split("/"):
            matches = self.listing(record).get(part, [])
            if not matches:
                return None
            require(len(matches) == 1, f"Unsupported multi-extent or duplicate ISO file {name}.")
            record = matches[0]
        start, length, flags, interleave = record
        require(not flags & (128 | 2) and not any(interleave), f"Unsupported ISO file layout for {name}.")
        require(start + length <= self.size, f"Truncated ISO file {name}.")
        return start, length

    def copy(self, record, output):
        copy_slice(self.file, *record, output)


def find_baker(work, requested):
    if requested:
        require(requested.is_file(), f"Cannot find the selected baker at {requested}.")
        return requested.resolve()
    windows = os.name == "nt"
    bundled = KIT / "bin" / "sgdstitch-win64.exe"
    if windows and bundled.is_file():
        return bundled
    require(shutil.which("cmake"), "Install CMake 3.20+ and a C++17 compiler, or pass --baker PATH.")
    build = work / "build"
    subprocess.run(["cmake", "-S", str(SOURCE / "tools/sgdstitch"), "-B", str(build),
                    "-DCMAKE_BUILD_TYPE=Release"], check=True)
    subprocess.run(["cmake", "--build", str(build), "--config", "Release", "--parallel", "3"], check=True)
    for folder in (build, build / "Release"):
        exe = folder / ("sgdstitch.exe" if windows else "sgdstitch")
        if exe.is_file():
            return exe
    raise InvalidData("CMake finished without producing sgdstitch.")


def prepare(src, dest, *, baker=None, allow_missing=False, japanese=None, voices_only=False, chinese=None,
            compact=False, keep_pal=False):
    if compact:
        from compact_zstd import compressor, decompressor
        compressor()
        decompressor()
    # Stage beside the final path. No source file, existing installation or save is updated.
    src = src.resolve(strict=True)
    require(not dest.is_symlink() and not dest.exists(), f"Output already exists at {dest}. Choose a new --out folder.")
    dest = dest.resolve()
    require(dest.parent.is_dir(), f"Create the parent folder {dest.parent} first.")
    require(src not in dest.parents, "Choose an output folder outside the source directory.")
    require(src.is_file() or src.is_dir(), "Select a regular ISO file or extracted directory.")
    require(not keep_pal or compact, "--keep-pal requires --compact.")
    require(not compact or not allow_missing, "--compact requires the complete selected movie set.")
    require(not voices_only or japanese is not None, "--voices-only requires --japanese.")
    if japanese is not None:
        japanese = japanese.resolve(strict=True)
        require(japanese.is_file() or japanese.is_dir(), "Select the Japanese ISO or an extracted directory.")
        require(japanese not in dest.parents, "Choose an output folder outside the Japanese source directory.")
        require(not japanese.samefile(src), "Select separate European and Japanese discs.")
        require(UNDUB_TOOL.is_file(), "Missing make_undub_pack.py. Extract the complete data kit.")
        require(voices_only or TEXT_TOOL.is_file(), "Missing make_japanese_text.py. Extract the complete data kit.")
    if chinese is not None:
        chinese = chinese.resolve(strict=True)
        require(chinese.is_file() or chinese.is_dir(), "Select the Chinese ISO or an extracted directory.")
        require(chinese not in dest.parents, "Choose an output folder outside the Chinese source directory.")
        require(not chinese.samefile(src), "Select separate European and Chinese discs.")
        require(CHINESE_TEXT_TOOL.is_file(), "Missing make_chinese_text.py. Extract the complete data kit.")
    with ExitStack() as stack:
        disc = Extracted(src) if src.is_dir() else Iso9660(stack.enter_context(src.open("rb")))
        hd, bd = disc.record(HD), disc.record(BD)
        require(hd and bd and bd[1], f"Missing or empty {HD} / {BD} at the disc root.")
        check_index_size(hd[1])
        print(f"Detected EU / {DISC_ID} / {TITLE_ID}", flush=True)
        movies = {}
        missing = []
        for name in movie_paths():
            if compact and not keep_pal and name.endswith("P.PSS"):
                continue
            record = disc.record(name)
            if record and record[1]:
                movies[name] = record
            else:
                missing.append(name)
        if missing:
            detail = f"{len(missing)} missing or empty movies including " + ", ".join(missing[:3])
            require(allow_missing, detail + ". Use a complete dump or explicitly pass --allow-missing-movies.")
            print("WARN  " + detail, flush=True)
        copied = hd[1] + bd[1] + sum(item[1] for item in movies.values())
        need = copied + 256 * 1024 * 1024
        if japanese is not None:
            # Slim archive, JP movies, merged bake input (allow a non-sparse
            # filesystem on Windows) and the additional texture pack.
            need += 4 * 1024**3
        if compact:
            need += copied + (2 * 1024**3 if japanese is not None else 0)
        require(shutil.disk_usage(dest.parent).free >= need, f"Allow at least {need / 2**30:.2f} GiB free at {dest.parent}.")
        work = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="vita-data-", dir=str(dest.parent))))
        stage = work / "data"
        stage.mkdir()
        if japanese is not None and not voices_only:
            print("Extracting Japanese messages, fonts and menu labels...", flush=True)
            subprocess.run([sys.executable, "-B", str(TEXT_TOOL), str(japanese), "--out", str(stage)],
                           check=True, stdout=subprocess.DEVNULL)
            require((stage / JP_TEXT).is_file(), "Japanese text extraction produced no file.")
        if chinese is not None:
            print("Extracting Simplified Chinese messages, fonts and menu labels...", flush=True)
            subprocess.run([sys.executable, "-B", str(CHINESE_TEXT_TOOL), str(chinese), "--out", str(stage)],
                           check=True, stdout=subprocess.DEVNULL)
            require((stage / CN_TEXT).is_file(), "Chinese text extraction produced no file.")
        print("Copying disc archives and checking the message bank...", flush=True)
        disc.copy(hd, stage / HD)
        disc.copy(bd, stage / BD)
        check_archives(stage)
        executable = find_baker(work, baker)
        # Pass plain ASCII paths to the C++ command line even on localized Windows installations.
        shutil.copyfile(SOURCE / "src/os/eeiop/cdvd/fnameee.h", work / "fnameee.h")
        print("Baking the texture pack...", flush=True)
        subprocess.run([str(executable), "bake", "data/" + HD, "data/" + BD, "--names", "fnameee.h",
                        "--out", "baked"], cwd=work, check=True)
        (work / "baked/IMG_TEX.BIN").rename(stage / EU_PACK)
        print(f"Copying {len(movies)} cutscenes and checking the finished folder...", flush=True)
        for name, record in movies.items():
            output = stage / name
            output.parent.mkdir(exist_ok=True)
            disc.copy(record, output)
        if japanese is not None:
            print("Preparing Japanese voices, character model and movies from SLPS-25074...", flush=True)
            subprocess.run([sys.executable, "-B", str(UNDUB_TOOL), str(japanese), str(stage / "undub"),
                            "--bake", str(stage), "--sgdstitch", str(executable), "--pack-out", str(stage)],
                           check=True)
        if compact:
            from compact import build
            result, warnings = build(stage, work / "compact", keep_pal=keep_pal)
            stage = work / "compact"
        else:
            result, warnings = check_folder(stage, require_movies=not allow_missing, japanese=japanese is not None)
        require(not dest.exists() and not dest.is_symlink(), "Output folder appeared during preparation. Choose another path.")
        stage.rename(dest)
        for line in result:
            print("OK    " + line.replace(str(stage), str(dest)))
        for warning in warnings:
            print("WARN  " + warning)
    print(f"Copy the contents of {dest} to ux0:data/MikuPan/ and install the Project Zero EU VPK ({TITLE_ID}).")
    if japanese is not None:
        print("Open Options > Special > Japanese Disc, choose Search, then restart. Select the subtitle language in the game.")
        if not voices_only:
            print("Japanese Text is available independently under Options > Special. Restart after changing it.")
    if chinese is not None:
        print("Simplified Chinese is available independently under Options > Special. Restart after changing it.")
    return "EU"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Local ISO 9660 image or extracted disc folder")
    parser.add_argument("--out", type=Path, default=Path("MikuPan"), help="New folder to create (default MikuPan)")
    parser.add_argument("--region", type=eu_only, metavar="EU", help="European Project Zero, SLES-50821")
    parser.add_argument("--japanese", type=Path, help="Also prepare voices, movies and text from Zero (SLPS-25074)")
    parser.add_argument("--voices-only", action="store_true", help="With --japanese, omit the text pack")
    parser.add_argument("--chinese", type=Path, help="Also prepare Simplified Chinese text from the Feigao SLPS-25074 disc")
    parser.add_argument("--baker", type=Path, help="Use a locally built sgdstitch executable")
    parser.add_argument("--allow-missing-movies", action="store_true", help="Allow incomplete cutscene folders")
    parser.add_argument("--compact", action="store_true", help="Write lossless compact archives and 60 Hz movies")
    parser.add_argument("--keep-pal", action="store_true", help="With --compact, retain the PAL copies too")
    args = parser.parse_args()
    try:
        prepare(args.source, args.out, baker=args.baker, allow_missing=args.allow_missing_movies,
                japanese=args.japanese, voices_only=args.voices_only, chinese=args.chinese,
                compact=args.compact, keep_pal=args.keep_pal)
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError, OverflowError, struct.error) as error:
        print(f"ERROR  {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
