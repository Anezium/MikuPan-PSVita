#!/usr/bin/env python3
"""Make private Vita data archives from a prepared Project Zero EU folder."""
# SPDX-License-Identifier: AGPL-3.0-only
import argparse
from pathlib import Path
import shutil
import sys
import zipfile

sys.dont_write_bytecode = True
import check_data as data


def filenames(japanese_only, root=None):
    """Only paths emitted by prepare_data.py, never the contents of a directory."""
    if japanese_only:
        yield data.EU_UNDUB
        yield "undub/" + data.HD
        yield "undub/" + data.BD
        if root and (root / "undub/MOVIES.MPV").is_file():
            yield "undub/MOVIES.MPV"
            return
        for movie in data.movie_paths(japanese=True):
            yield "undub/" + movie
    else:
        yield data.HD
        yield data.BD
        yield data.EU_PACK
        if root and (root / "MOVIES.MPV").is_file():
            yield "MOVIES.MPV"
        else:
            yield from data.movie_paths()


def pack(root, output, japanese_only=False, *, combined=False, text_only=False, chinese_text_only=False):
    data.require(sum((japanese_only, combined, text_only, chinese_text_only)) <= 1, "Choose one archive type.")
    root = root.resolve(strict=True)
    if not (text_only or chinese_text_only) and data.nonempty(root / data.HD):
        data.check_index_size((root / data.HD).stat().st_size)
    if text_only:
        names = [data.JP_TEXT]
    elif chinese_text_only:
        names = [data.CN_TEXT]
    else:
        names = list(filenames(japanese_only, root))
    # Text packs can be used without the undub. The base ZIP carries them once.
    if not (japanese_only or text_only or chinese_text_only):
        if (root / data.JP_TEXT).is_file():
            names.append(data.JP_TEXT)
        if (root / data.CN_TEXT).is_file():
            names.append(data.CN_TEXT)
    if combined:
        names.extend(filenames(True, root))
    for name in names:
        source = root / name
        data.require(source.resolve() == source and data.nonempty(source),
                     f"Expected a regular, nonempty file at {source}. Run prepare_data.py first.")
    if text_only:
        data.check_japanese_text(root / data.JP_TEXT)
    elif chinese_text_only:
        data.check_chinese_text(root / data.CN_TEXT)
    else:
        data.check_folder(root, require_movies=True, japanese=japanese_only or combined)
    # Catalog installers supply ux0:data/MikuPan as the destination themselves.
    prefix = "" if combined else "data/MikuPan/"
    paths = {prefix + name: root / name for name in names}
    sizes = {name: path.stat().st_size for name, path in paths.items()}
    # Stored entries, no extra fields, descriptors, directories or comments.
    total = sum(size + 76 + 2 * len(name) for name, size in sizes.items()) + 22
    if not combined:
        data.require(total < 2**32, "This selection exceeds the classic ZIP size limit.")
    data.require(output.suffix.lower() == ".zip", "Choose a new .zip file.")
    # CPython normally switches to ZIP64 at 2 GiB. Our two independent
    # archives fit the unsigned 32-bit fields of classic Vita extractors.
    previous_limit = zipfile.ZIP64_LIMIT
    stream = output.open("x+b")  # Never replace or clean up an existing ZIP.
    try:
        with stream:
            if not combined:
                zipfile.ZIP64_LIMIT = 2**32 - 2
            with zipfile.ZipFile(stream, "w", allowZip64=combined) as archive:
                for name, path in paths.items():
                    info = zipfile.ZipInfo(name)
                    if combined:
                        info.compress_type = zipfile.ZIP_DEFLATED
                    info.file_size = sizes[name]
                    info.create_system = 0
                    info.external_attr = 0x20
                    with path.open("rb") as src, archive.open(info, "w") as dst:
                        shutil.copyfileobj(src, dst, length=1024 * 1024)
                    data.require(info.file_size == sizes[name], f"Size changed while reading {path}.")
            if combined:
                total = stream.tell()
            else:
                data.require(stream.tell() == total, "Unexpected ZIP length.")
            stream.seek(0)
            with zipfile.ZipFile(stream) as archive:
                data.require(archive.namelist() == list(paths), "Unexpected ZIP contents.")
                bad = archive.testzip()
                data.require(bad is None, f"ZIP verification failed for {bad}.")
    except BaseException:
        output.unlink(missing_ok=True)
        raise
    finally:
        zipfile.ZIP64_LIMIT = previous_limit
    return len(paths), total


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="MikuPan folder from prepare_data.py")
    parser.add_argument("--out", type=Path, required=True, help="New ZIP file")
    kind = parser.add_mutually_exclusive_group()
    kind.add_argument("--japanese-only", action="store_true", help="Only the Japanese voice add-on")
    kind.add_argument("--text-only", action="store_true", help="Just JapaneseText.bin for existing EU installs")
    kind.add_argument("--chinese-text-only", action="store_true", help="Just ChineseText.bin for existing EU installs")
    kind.add_argument("--combined", action="store_true",
                      help="EU + Japanese in one ZIP64 archive for extraction at ux0:data/MikuPan")
    args = parser.parse_args()
    try:
        count, size = pack(args.folder, args.out, args.japanese_only,
                           combined=args.combined, text_only=args.text_only,
                           chinese_text_only=args.chinese_text_only)
    except (OSError, ValueError, RuntimeError, zipfile.BadZipFile, zipfile.LargeZipFile) as exc:
        parser.exit(1, f"Error: {exc}\n")
    dest = "ux0:data/MikuPan" if args.combined else "ux0:/"
    print(f"{args.out} verified ({count} files, {size:,} bytes). Extract at {dest}")


if __name__ == "__main__":
    main()
