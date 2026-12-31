"""Create a lossless compact Vita installation from a prepared v2.3.0 folder."""
import argparse
from contextlib import ExitStack
from hashlib import sha256
import mmap
import shutil
from pathlib import Path
import struct
import tempfile
from zlib import crc32

if __package__:
    from .compact_zstd import compressor, decompressor
    from . import compact_movies as movies
else:
    from compact_zstd import compressor, decompressor
    import compact_movies as movies

CHUNK = 65536
HEADER = struct.Struct("<8s10I")
RECORD = struct.Struct("<6I")
PACK = struct.Struct("<4sIQIIQQQIIQQQQIIQQQII")
ZERO, RAW, ZSTD, P8, BASE, XOR = range(6)
EU = "IMG_TEX_EU.BIN"
JP = "IMG_TEX_EU_UNDUB.BIN"


def split(start, end):
    for pos in range(start, end, CHUNK):
        yield pos, min(CHUNK, end - pos)


def archive_chunks(data, hd):
    if not data or len(data) % 2048 or len(data) > 2**31 or not hd or len(hd) % 8:
        raise ValueError("invalid disc archive size")
    boundaries = {0, len(data)}
    for sector, length in struct.iter_unpack("<II", hd):
        if length:
            if sector * 2048 + length > len(data):
                raise ValueError("IMG_HD entry exceeds IMG_BD")
            boundaries.update((sector * 2048, (sector + (length + 2047) // 2048) * 2048))
    ends = sorted(boundaries)
    for start, end in zip(ends, ends[1:]):
        for pos, n in split(start, end):
            yield pos, n, None


def texture_chunks(data):
    h = PACK.unpack_from(data)
    if h[:2] != (b"MPTX", 4) or h[11] != len(data) or len(data) > 2**31:
        raise ValueError("expected an intact MPTX v4 pack")
    # Keep logical v4 addresses, including unmodified probes and directory padding.
    # An owner and its aliases name the same extent.
    spans = {}
    for kind, count, offset, stride in (("model", h[3], h[5], 16),
                                         ("entry", h[4], h[6], 16),
                                         ("2d", h[14], h[13], 32)):
        if offset + count * stride > len(data):
            raise ValueError("invalid texture directory")
        for i in range(count):
            at = offset + stride * i
            start, = struct.unpack_from("<Q", data, at)
            if kind == "entry":
                length, = struct.unpack_from("<I", data, at + 8)
            else:
                w, height = struct.unpack_from("<HH", data, at + (8 if kind == "model" else 16))
                length = w * height * 4
            if start and length:
                spans.setdefault((start, length), (kind, i))
    cursor = PACK.size
    for (start, length), key in sorted(spans.items()):
        if start < cursor or start + length > len(data):
            raise ValueError("overlapping or invalid texture extent")
        for pos, n in split(cursor, start):
            yield pos, n, None
        # Select the fallback for the whole image, even if individual
        # slices would happen to fit different 256-color palettes.
        if key[0] == "model" and length > CHUNK:
            colors = set()
            for rgba in memoryview(data)[start:start+length].cast("I"):
                colors.add(rgba)
                if len(colors) > 256:
                    key = ("rgba", key[1])
                    break
        for pos, n in split(start, start + length):
            yield pos, n, (*key, pos - start)
        cursor = start + length
    for pos, n in split(cursor, len(data)):
        yield pos, n, None


def indexed(data):
    colors = {}
    indices = bytearray()
    for rgba in memoryview(data).cast("I"):
        code = colors.setdefault(rgba, len(colors))
        if code == 256:
            return None
        indices.append(code)
    # Preserve the byte order of the four original color channels.
    return struct.pack("<H", len(colors)) + struct.pack(f"={len(colors)}I", *colors) + indices


def write_container(out, data, chunks, compress, texture=False, base=None):
    prefix = PACK.size if texture else 0
    base_pool, entries = {}, {}
    if base is not None:
        for pos, n, key in texture_chunks(base):
            base_pool[sha256(base[pos:pos+n]).digest()] = pos
            if key and key[0] == "entry":
                entries[key] = (pos, n)

    def encode(raw, digest, key):
        if not any(raw):
            return ZERO, b"", 0
        ref = base_pool.get(digest)
        if ref is not None and base[ref:ref+len(raw)] == raw:
            return BASE, b"", ref
        palette = indexed(raw) if key and key[0] == "model" else None
        payload = compress(palette if palette else raw)
        kind = P8 if palette else ZSTD
        if not palette and len(payload) >= len(raw):
            kind, payload = RAW, raw
        if key in entries:
            ref, length = entries[key]
            if length == len(raw):
                diff = int.from_bytes(raw, "little") ^ int.from_bytes(base[ref:ref+length], "little")
                delta = compress(diff.to_bytes(length, "little"))
                if len(delta) < len(payload):
                    return XOR, delta, ref
        return kind, payload, 0

    chunks = list(chunks)
    if not chunks or len(chunks) > 65536:
        raise ValueError("unsupported chunk count")
    out.seek(prefix + HEADER.size + RECORD.size * len(chunks))
    table = bytearray()
    pool = {}
    for pos, n, key in chunks:
        raw = data[pos:pos+n]
        digest = sha256(raw).digest()
        old = pool.get(digest)
        if old is not None and data[old[0]:old[0]+n] == raw:
            _, kind, offset, stored, ref = old
        else:
            kind, payload, ref = encode(raw, digest, key)
            offset, stored = out.tell() if payload else 0, len(payload)
            out.write(payload)
            pool[digest] = pos, kind, offset, stored, ref
        table.extend(RECORD.pack(pos, kind, offset, stored, ref, crc32(raw)))

    # Physical MPBD files are never sector-aligned, even if magic is damaged.
    pad = int(not texture and out.tell() % 2048 == 0)
    out.write(bytes(pad))
    physical = out.tell()
    out.seek(0)
    outer = bytearray(data[:prefix])
    if texture:
        struct.pack_into("<I", outer, 4, 5)
        struct.pack_into("<Q", outer, 64, physical)
    header = HEADER.pack(b"MPTXIDX5" if texture else b"MPBDZSTD", 1, len(data), CHUNK,
                         len(chunks), physical, crc32(table), len(base) if base else 0,
                         crc32(base[:PACK.size]) if base else 0, pad, 0)
    out.write(outer + header[:-4] + struct.pack("<I", crc32(outer + header[:-4])))
    out.write(table)


def compact_file(source, output, *, hd=None, base=None, level=9):
    """Write one new file atomically. hd selects an archive, base a v4 overlay source."""
    source, output = Path(source), Path(output)
    if base and hd:
        raise ValueError("only a texture pack can reference a base")
    if output.resolve() in {Path(p).resolve() for p in (source, hd, base) if p}:
        raise ValueError("output must be separate from inputs")
    output.parent.mkdir(parents=True, exist_ok=True)
    with ExitStack() as stack:
        def mapped(path):
            stream = stack.enter_context(Path(path).open("rb"))
            return stack.enter_context(mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ))

        data = mapped(source)
        chunks = archive_chunks(data, Path(hd).read_bytes()) if hd else texture_chunks(data)
        tmp = tempfile.NamedTemporaryFile(dir=output.parent, delete=False)
        try:
            with tmp:
                write_container(tmp, data, chunks, compressor(level), hd is None,
                                mapped(base) if base else None)
            Path(tmp.name).chmod(0o644)
            Path(tmp.name).replace(output)
        finally:
            Path(tmp.name).unlink(missing_ok=True)


def warn_extras(source, paths):
    # Inspect only the directories we convert. List user folders as a whole.
    expected = {}
    for name in paths:
        path = Path(name)
        while path.name:
            expected.setdefault(path.parent, set()).add(path.name)
            path = path.parent
    extras = []
    for parent, names in expected.items():
        folder = source / parent
        if folder.is_dir():
            for child in folder.iterdir():
                if child.name not in names:
                    extras.append(child.relative_to(source).as_posix() + ("/" if child.is_dir() else ""))
    if extras:
        print("NOTICE  These files and folders will not be copied. Back up your saves, settings and "
              "other personal data before replacing the original folder:", flush=True)
        for name in sorted(extras):
            print(f"  {name}", flush=True)


def build(source, output, *, level=9, keep_pal=False):
    """Stage a whole installation beside its destination. Never merge with stale files."""
    compress = compressor(level)
    decompressor()
    if __package__:
        from . import check_data as kit
    else:
        import check_data as kit
    source = source.resolve(strict=True)
    kit.require(not output.exists() and not output.is_symlink(), "Choose a new output directory.")
    output = output.resolve()
    kit.require(source not in output.parents, "Choose an output outside the original folder.")
    jp = (source / "undub").exists() or (source / JP).exists()
    kit.check_folder(source, japanese=jp)
    # PAL duplicates are intentionally optional, not personal data.
    known = [kit.BD, kit.HD, EU, kit.JP_TEXT, kit.CN_TEXT, *kit.movie_paths()]
    if jp:
        known.append(JP)
        known.extend("undub/" + name for name in (kit.BD, kit.HD, *kit.movie_paths(japanese=True)))
    warn_extras(source, known)
    names = [name for name in kit.movie_paths() if keep_pal or not name.endswith("P.PSS")]
    jp_names = list(kit.movie_paths(japanese=True))
    for folder, paths in [(source, names), (source / "undub", jp_names if jp else [])]:
        for name in paths:
            kit.require(kit.nonempty(folder / name), f"Missing movie {folder / name}")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        stage = Path(tmp) / "MikuPan"
        for name in (kit.BD, EU, "undub/" + kit.BD, JP) if jp else (kit.BD, EU):
            src, dst = source / name, stage / name
            hd = src.with_name(kit.HD) if src.name == kit.BD else None
            compact_file(src, dst, level=level, hd=hd, base=source / EU if name == JP else None)
            if hd:
                shutil.copyfile(hd, dst.with_name(kit.HD))
            print(f"{name}: {src.stat().st_size} -> {dst.stat().st_size}", flush=True)
        for name in (kit.JP_TEXT, kit.CN_TEXT):
            if (source / name).is_file():
                shutil.copyfile(source / name, stage / name)
        base = movies.write_movies(source, stage / movies.NAME, names, compress)
        if jp:
            movies.write_movies(source / "undub", stage / "undub" / movies.NAME, jp_names, compress, base)
        lines, warnings = kit.check_folder(stage, japanese=jp, require_movies=True)
        kit.require(not output.exists() and not output.is_symlink(), "Output appeared during conversion.")
        stage.rename(output)
        return [line.replace(str(stage), str(output)) for line in lines], warnings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--level", type=int, default=9, choices=range(1, 20))
    parser.add_argument("--keep-pal", action="store_true", help="Keep the 45 additional 50 Hz movies")
    args = parser.parse_args()
    try:
        build(args.source, args.output, level=args.level, keep_pal=args.keep_pal)
    except (OSError, ValueError, RuntimeError, struct.error) as error:
        parser.exit(1, f"ERROR  {error}\n")


if __name__ == "__main__":
    main()
