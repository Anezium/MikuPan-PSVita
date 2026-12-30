#!/usr/bin/env python3
"""Build a local Simplified Chinese text pack for the EU Vita port.

Reads the Feigao-translated Zero (Japan, SLPS-25074) disc and packages its
Chinese message bytecode, 20x20 Hanzi font atlas, advance widths, and matching
menu label sheets into ChineseText.bin. Only text tables are exported from the
event files, never the event scripts.
"""

import argparse
import hashlib
import struct
import sys
from contextlib import ExitStack
from pathlib import Path

from make_undub_pack import SECTOR, Source, inside_git_checkout

NAME = "ChineseText.bin"
MAGIC = b"PZCNTX01"
WIDTH_OFFSET = 0x1AA618  # SLPS_250.74, five consecutive arrays of 210 LE ints
WIDTH_COUNT = 5 * 210
FONT_SIZE = 346432
IG_COUNT = 53
EVENT_COUNTS = (14, 150, 32, 30, 19)  # EU message IDs, excluding scripts
PUZZLE_CATEGORY = 7
PUZZLE_COUNT = 131  # Feigao moved the first puzzle string past an earlier block
LATIN_GLYPHS = 4 * 21
HANZI_CAPACITY = 8 * 25 + 4 * 12 * 25  # 200 in bank 1 + 300 each in banks 2-5
WORD = struct.Struct("<I")

# Fingerprint only the Feigao SLPS-25074 inputs we use. A reauthored ISO with
# the same files works, while retail Japanese, US/EU or mixed discs cannot pass.
ENTRY_HASHES = {
    15: "23a800432db8668034d0d39acf2c3f4b4b0c7a00965cf06799863fee7a989432",
    16: "81844d537f5baf3d176ff3ba01a52f34479cc255e5524812ef2bd4e0714520b8",
    17: "05e3355fddfc93e7f9814a3ae28700c13e63b2d66def48462b7fb42a5ac54227",
    18: "3a6bbb179247dc2035e9e115cc2c513fdcf2078fe2b3d9e306ef3f66180adf55",
    19: "fce8d2e27031d031027287a351d3844764675fd0709f9245d3a2f1d6085d9a5f",
    20: "c80d541da3e1f8e559cd71328c9fa9f2044744925e93a82c6806e2f0cbb9453e",
    68: "4760f8b0058a82e93eaa4db0b7d73ea1b6c5374bc130682eca2ff808910b1e42",
    70: "04c1c89ad2cbfdd9fe5f18b92939a8dc8b21e325695d870189c8d5d0c96f50c7",
    77: "7e418298ab444eed7169fafb6338ea071969dcfd76a4c34ac93054906a5933b9",
    78: "322324c8005461fb2d0f5cfc60e0b8aa3ffcc12c6c89243bba10562c7ad48b59",
    82: "deb509d939dee137845a77be0ebe813ea0b96803898d7fb0ae1068c2b186351f",
}
WIDTH_HASH = "a23c7bc3da34f4aa5f5daa575c24f273c7e4ff38ed2342fdd881215edbb07adf"

# JP/CN archive entry, first entry in its five-language EU group, TIM2 indices.
LABELS = ((70, 178, (6, 8, 9, 10)),  # pl_stts: menu, save and camera labels
          (77, 209, (1,)),          # pl_pldt: play data
          (78, 214, (1,)),          # pl_mtop: status bar
          (82, 230, (0, 2)))        # pl_file: document categories

# Unused Feigao dialogue placeholders omit the two pri/disptype header bytes
# before 0xFA 0xFF. Drop them to empty fallbacks so SubMessageV3 never reads
# past the end of a 6-byte slice.
EMPTY_DIALOGUE_STUBS = {
    b"\x50\x00\x40\x01\xfa\xff",
    b"\x50\x00\x64\x01\xfa\xff",
}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def read_disc(path):
    with ExitStack() as stack:
        src = Source(path, stack)
        hd, bd = src.open("IMG_HD.BIN"), src.open("IMG_BD.BIN")
        require(hd and bd and hd.size == 1850 * 8,
                "Expected the Simplified Chinese Zero (SLPS-25074) disc.")
        exe = src.open("SLPS_250.74") or src.open("SLPS_250.742")
        require(exe and exe.size >= WIDTH_OFFSET + WIDTH_COUNT * 4,
                "Missing SLPS_250.74. Use the complete Feigao Chinese disc.")
        raw = exe.read_at(WIDTH_OFFSET, WIDTH_COUNT * 4)
        values = [w for (w,) in struct.iter_unpack("<I", raw)]
        require(all(w <= 255 for w in values), "Invalid SLPS_250.74 font metrics.")
        widths = bytes(values)
        require(hashlib.sha256(widths).hexdigest() == WIDTH_HASH,
                "Unknown SLPS_250.74 font metrics. Expected the Feigao Simplified Chinese disc.")
        entries = {}
        for index, digest in ENTRY_HASHES.items():
            sector, size = struct.unpack("<II", hd.read_at(index * 8, 8))
            offset = sector * SECTOR
            require(0 < size <= FONT_SIZE and offset + size <= bd.size,
                    f"Missing or invalid archive entry {index}.")
            data = bd.read_at(offset, size)
            require(hashlib.sha256(data).hexdigest() == digest,
                    f"Archive entry {index} does not match the Feigao Simplified Chinese disc.")
            entries[index] = data
        return widths, entries


def messages(blob, category, *, fixed_count=None):
    """Split by physical offsets, then return messages in logical ID order."""
    header = WORD.unpack_from(blob)[0]
    require(0 < header <= len(blob) and header % 4 == 0 and 0 <= category < header // 4,
            "Invalid message header.")
    starts = [p for (p,) in struct.iter_unpack("<I", blob[:header])]
    pos = starts[category]
    end = min((p for p in starts if p > pos), default=len(blob))
    require(header <= pos < end <= len(blob), "Invalid category extent.")
    pointers = []
    if fixed_count is not None:
        table_end = pos + fixed_count * 4
        require(table_end <= end, "Truncated fixed-count message pointer table.")
        for (pointer,) in struct.iter_unpack("<I", blob[pos:table_end]):
            require(table_end <= pointer < end, "Message pointer outside category.")
            pointers.append(pointer)
    else:
        first = end
        while pos < first:
            require(pos + 4 <= first, "Truncated message pointer.")
            pointer = WORD.unpack_from(blob, pos)[0]
            pos += 4
            require(pos <= pointer < end, "Message pointer outside category.")
            pointers.append(pointer)
            first = min(first, pointer)
    ordered = sorted(set(pointers)) + [end]
    limits = dict(zip(ordered, ordered[1:]))
    return [blob[start:limits[start]] for start in pointers]


def trim_trailing_zeros(data, dialogue):
    """Strip zero padding inserted by Feigao's repacker after the final 0xFF."""
    if not data or data[-1] != 0:
        return data
    if dialogue and len(data) >= 6 and data[:6] in EMPTY_DIALOGUE_STUBS:
        return data[:6] if all(b == 0 for b in data[6:]) else data
    pos = 6 if (dialogue and len(data) > 6 and
                data[:6] in (b"\x50\0\x40\x01\0\0", b"\x50\0\x64\x01\0\0")) else 0
    last_end = 0
    while pos < len(data):
        code = data[pos]
        pos += 1
        if code == 0xFF:
            last_end = pos
            if all(b == 0 for b in data[pos:]):
                return data[:last_end]
        elif code < 0xF0 or code in (0xFA, 0xFE):
            continue
        elif 0xF0 <= code <= 0xF4:
            if pos >= len(data):
                return data
            pos += 1
        elif code == 0xFD:
            if pos + 3 > len(data):
                return data
            pos += 3
        else:
            return data
    return data[:last_end] if last_end and all(b == 0 for b in data[last_end:]) else data


def map_ingame(category, strings):
    # Work in EU IDs. Empty slices explicitly fall through to the player's
    # usual language. Never use a default CN index for an unknown EU entry.
    if category in (31, 32):  # nested enemy tables and region-specific furniture
        return []
    if category == PUZZLE_CATEGORY:
        require(len(strings) == PUZZLE_COUNT, "Unexpected puzzle table.")
        return (strings[:44] + [b""] + strings[44:79] + [b""] * 3 +
                strings[79:85] + [b""] * 2 + strings[85:])
    if category == 28:  # EU controller types E-H
        return strings[:11] + [b""] * 4 + strings[11:]
    if category == 49:  # EU battle photo and save commands
        return strings[:12] + [b"", b""] + strings[12:14]
    if category == 8:  # platform-specific save prompts, retain only the file labels
        return [b""] * 100 + strings[100:109]
    if category == 6:
        return [s if 11 <= i <= 15 or 28 <= i < 40 else b"" for i, s in enumerate(strings)]
    if category == 40:
        return strings[:21]  # EU calendar and month names follow
    if category == 20:
        # Last entry is a boundary marker without a terminator.
        return strings[:40]
    return strings


def map_event(map_no, strings):
    count = EVENT_COUNTS[map_no]
    require(len(strings) >= count, "Missing event messages.")
    # EU scripts removed these cues (one-byte placeholders on the EU disc).
    unused = {1: {0, 98, 99, 100, 101, 106, 107, 108, *range(139, 149)}, 4: {0}}
    return [b"" if i in unused.get(map_no, ()) else s for i, s in enumerate(strings[:count])]


def validate_message(data, dialogue):
    if not data:
        return
    if dialogue:
        require(len(data) > 6 and data[:6] in (b"\x50\0\x40\x01\0\0", b"\x50\0\x64\x01\0\0"),
                "Invalid dialogue header.")
    pos = 6 if dialogue else 0
    terminated = False
    while pos < len(data):
        code = data[pos]
        pos += 1
        terminated = (code == 0xFF)
        if code < 0xF0 or code in (0xFA, 0xFE, 0xFF):
            continue
        if 0xF0 <= code <= 0xF4:
            require(pos < len(data), "Truncated Hanzi opcode.")
            glyph = data[pos]
            pos += 1
            number = 0xF0 + (code - 0xF0) * 256 + glyph
            require(0 <= number - LATIN_GLYPHS < HANZI_CAPACITY,
                    f"Out-of-range Chinese glyph 0x{code:02x} 0x{glyph:02x}.")
        elif code == 0xFD:
            require(pos + 3 <= len(data), "Truncated color opcode.")
            pos += 3
        else:
            raise ValueError(f"Unsupported text opcode 0x{code:02x}.")
    require(pos == len(data) and terminated, "Unterminated Chinese message.")


def menu_labels(entries):
    for source, target, indices in LABELS:
        blob = entries[source]
        for i in indices:
            require(i < WORD.unpack_from(blob)[0], "Missing menu sheet.")
            start = WORD.unpack_from(blob, 16 + i * 4)[0]
            require(blob[start:start + 4] == b"TIM2", "Invalid menu sheet.")
            header = start + 16
            _, palette, pixels, header_size = struct.unpack_from("<IIIH", blob, header)
            size = header_size + pixels + palette
            require(header_size == 48 and pixels > 0 and palette > 0 and header + size <= len(blob),
                    "Invalid menu sheet size.")
            yield struct.pack("<III", target, header, size) + blob[header:header + size]


def build_pack(widths, entries):
    require(len(widths) == WIDTH_COUNT and len(entries[68]) == FONT_SIZE, "Invalid font.")
    banks = [
        map_ingame(i, messages(entries[20], i, fixed_count=PUZZLE_COUNT if i == PUZZLE_CATEGORY else None))
        for i in range(IG_COUNT)
    ]
    banks.extend(map_event(i, messages(entries[15 + i], 2)) for i in range(len(EVENT_COUNTS)))
    # Absolute byte offsets. Each bank ends with a sentinel offset, so a
    # page reader never has to scan into a different bank or an EU fallback.
    pack = bytearray(MAGIC + widths + entries[68])
    directory = len(pack)
    pack.extend(bytes(4 * (len(banks) + 1)))
    payload = bytearray()
    start = len(pack) + sum(4 * (len(bank) + 1) for bank in banks)
    for i, bank in enumerate(banks):
        WORD.pack_into(pack, directory + i * 4, len(pack))
        for number, raw in enumerate(bank):
            dialogue = (i >= IG_COUNT or i in (5, 41, 42, 43, 44) or
                        (i == 6 and number in (28, 29)) or (i == 7 and number in (31, 72)))
            data = trim_trailing_zeros(raw, dialogue)
            if dialogue and data in EMPTY_DIALOGUE_STUBS:
                data = b""
            validate_message(data, dialogue)
            pack.extend(WORD.pack(start + len(payload)))
            payload.extend(data)
        pack.extend(WORD.pack(start + len(payload)))
    WORD.pack_into(pack, directory + len(banks) * 4, len(pack))
    pack.extend(payload)
    for label in menu_labels(entries):
        pack.extend(label)
    return pack


def prepare(source, output):
    source, output = source.resolve(), output.resolve()
    require(source.is_file() or source.is_dir(), "Select the Chinese ISO or an extracted disc folder.")
    require(not inside_git_checkout(output), "Keep extracted game data outside Git.")
    if source.is_dir():
        require(not output.is_relative_to(source), "Use an output folder outside the source disc.")
    pack = build_pack(*read_disc(source))
    output.mkdir(parents=True, exist_ok=True)
    dest = output / NAME
    if dest.exists() and dest.is_file() and not dest.is_symlink() and dest.stat().st_size == len(pack):
        if dest.read_bytes() == pack:
            return dest
    with dest.open("xb") as stream:
        stream.write(pack)
    return dest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Feigao Simplified Chinese Zero (SLPS-25074) ISO or extracted folder")
    parser.add_argument("--out", type=Path, required=True, help="MikuPan data folder outside Git")
    args = parser.parse_args()
    try:
        dest = prepare(args.source, args.out)
    except FileExistsError:
        sys.exit(f"Output already exists. Move the old {NAME} aside or use another folder.")
    except (OSError, ValueError, struct.error) as error:
        sys.exit(f"Cannot prepare Chinese text: {error}")
    print(f"Copy {dest} to ux0:data/MikuPan/ and enable Settings > Special > Simplified Chinese.")


if __name__ == "__main__":
    main()
