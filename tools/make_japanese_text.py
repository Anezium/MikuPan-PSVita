#!/usr/bin/env python3
"""Build a local Japanese text pack for the EU Vita port from Zero SLPS-25074.

The game reads glyph numbers, color commands, choices and page breaks. Keep
that bytecode intact and pair it with the original font and advance widths.
Only text tables are exported from the event files, never the event scripts.
"""

import argparse
import hashlib
import struct
import sys
from contextlib import ExitStack
from pathlib import Path

from make_undub_pack import SECTOR, Source, inside_git_checkout

NAME = "JapaneseText.bin"
MAGIC = b"PZJPTX02"
WIDTH_OFFSET = 0x1AA618  # SLPS_250.74, five consecutive arrays of 210 LE ints
WIDTH_COUNT = 5 * 210
FONT_SIZE = 346432
IG_COUNT = 53
EVENT_COUNTS = (14, 150, 32, 30, 19)  # EU message IDs, excluding scripts
WORD = struct.Struct("<I")

# Fingerprint only the inputs we use. A reauthored ISO with the same files
# works, but another revision, the slim voice pack or mixed files cannot pass.
ENTRY_HASHES = {
    15: "76a28716418f23e8339e07473b41b8f7234f31621a0d7fac313b84d9783ceaaa",
    16: "2a0685302cb056fdc6433ffa5cb1ff905b8a3e732c4780b2d777eb935434aeb1",
    17: "21ee9d1857a1712a5786b8e67bb8f58dbaabf31bc638348a81f39daead70359c",
    18: "45ccb95abfeb128ff7b4ed53671318ab5da71d322c1bc8109a878d7fe09e3fe7",
    19: "bd620e793a0b63af720331d83c9280b50c8ecfcc5ba0d5c3a3c336a8f0cf9119",
    20: "b96e36b386d16a7c6705097eb00432e53a3d28563af305a8397a1b6bd9079af0",
    68: "de34a88616a6b705731157ff1d237a1f5d23927236e0ec6f01138313dc5d2658",
    70: "28f495b3e87069ed47a34be1f8ae291baf0805d8e9f356706bd59a350beae562",
    77: "7e418298ab444eed7169fafb6338ea071969dcfd76a4c34ac93054906a5933b9",
    78: "322324c8005461fb2d0f5cfc60e0b8aa3ffcc12c6c89243bba10562c7ad48b59",
    82: "8fec49c891bc509e7980cd106a6a7a9bc3108bb54cff0311dfddfac408d7a440",
}
WIDTH_HASH = "a624675c272c0b802e1ac1cf6c6df1f77937164bafecba1d747de48dbcf24739"

# JP archive entry, first entry in its five-language EU group, TIM2 indices.
# These sheets have matching sprite positions and identical picture layouts.
# In particular, the extra European button captions following pl_stts[10]
# have no Japanese counterpart, and the photo labels use a different order.
LABELS = ((70, 178, (6, 8, 9, 10)),  # pl_stts: menu, save and camera labels
          (77, 209, (1,)),          # pl_pldt: play data
          (78, 214, (1,)),          # pl_mtop: status bar
          (82, 230, (0, 2)))        # pl_file: document categories


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def read_disc(path):
    with ExitStack() as stack:
        src = Source(path, stack)
        hd, bd = src.open("IMG_HD.BIN"), src.open("IMG_BD.BIN")
        require(hd and bd and hd.size == 1850 * 8, "Expected the full Zero (Japan) SLPS-25074 disc.")
        exe = src.open("SLPS_250.74")
        require(exe and exe.size >= WIDTH_OFFSET + WIDTH_COUNT * 4,
                "Missing SLPS_250.74. Use the original Japanese disc, not a prepared voice pack.")
        raw = exe.read_at(WIDTH_OFFSET, WIDTH_COUNT * 4)
        widths = bytes(w for (w,) in struct.iter_unpack("<I", raw))
        require(hashlib.sha256(widths).hexdigest() == WIDTH_HASH, "Unknown SLPS_250.74 font metrics.")
        entries = {}
        for index, digest in ENTRY_HASHES.items():
            sector, size = struct.unpack("<II", hd.read_at(index * 8, 8))
            offset = sector * SECTOR
            require(0 < size <= FONT_SIZE and offset + size <= bd.size,
                    f"Missing or invalid Japanese archive entry {index}.")
            data = bd.read_at(offset, size)
            require(hashlib.sha256(data).hexdigest() == digest,
                    f"Japanese entry {index} does not match SLPS-25074.")
            entries[index] = data
        return widths, entries


def messages(blob, category):
    """Split by physical offsets, then return messages in logical ID order.

    Categories 29/30 and 44/45 are stored out of order. In the puzzle bank
    the first physical string belongs to ID 31, so offsets[0] is not a count.
    """
    header = WORD.unpack_from(blob)[0]
    require(0 < header <= len(blob) and header % 4 == 0 and 0 <= category < header // 4,
            "Invalid message header.")
    starts = [p for (p,) in struct.iter_unpack("<I", blob[:header])]
    pos = starts[category]
    end = min((p for p in starts if p > pos), default=len(blob))
    require(header <= pos < end <= len(blob), "Invalid category extent.")
    first = end
    pointers = []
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


def map_ingame(category, strings):
    # Work in EU IDs. Empty slices explicitly fall through to the player's
    # usual language. Never use a default JP index for an unknown EU entry.
    if category in (31, 32):  # nested enemy tables and region-specific furniture
        return []
    if category == 7:
        # The EU puzzle list adds a door clue, mask prompts and two blank
        # slots. In particular EU 72 (a V3 dialogue) must read JP 71.
        require(len(strings) == 131, "Unexpected puzzle table.")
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
        # Last entry is a boundary marker without a terminator. Keep the
        # previous document's pages, never return the marker as a string.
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
    while pos < len(data):
        code = data[pos]
        pos += 1
        if code < 210 or code in (0xFA, 0xFE, 0xFF):
            continue
        if 0xF0 <= code <= 0xF3:
            require(pos < len(data) and data[pos] < 210, "Invalid kanji index.")
            pos += 1
        elif code == 0xFD:
            pos += 3
        else:
            raise ValueError(f"Unsupported text opcode 0x{code:02x}.")
    require(pos == len(data) and data[-1] == 0xFF, "Unterminated Japanese message.")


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
    banks = [map_ingame(i, messages(entries[20], i)) for i in range(IG_COUNT)]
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
        for number, data in enumerate(bank):
            dialogue = (i >= IG_COUNT or i in (5, 41, 42, 43, 44) or
                        (i == 6 and number in (28, 29)) or (i == 7 and number in (31, 72)))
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
    require(source.is_file() or source.is_dir(), "Select the Japanese ISO or an extracted disc folder.")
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
    parser.add_argument("source", type=Path, help="Zero (Japan) ISO or full extracted folder")
    parser.add_argument("--out", type=Path, required=True, help="MikuPan data folder outside Git")
    args = parser.parse_args()
    try:
        dest = prepare(args.source, args.out)
    except FileExistsError:
        sys.exit(f"Output already exists. Move the old {NAME} aside or use another folder.")
    except (OSError, ValueError, struct.error) as error:
        sys.exit(f"Cannot prepare Japanese text: {error}")
    print(f"Copy {dest} to ux0:data/MikuPan/ and enable Settings > Special > Japanese Text.")


if __name__ == "__main__":
    main()
