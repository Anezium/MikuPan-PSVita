#!/usr/bin/env python3
r"""Propose Japanese cue windows for the EU subtitle tables, without patching them.

    python3 tools/make_jp_subtitle_timing.py \
        --eu-dir extracted --jp-dir undub-slim --out-dir subtitle-review
    python3 tools/make_jp_subtitle_timing.py \
        --eu-dir extracted --jp-dir undub-slim --out-dir subtitle-review \
        --asr-model /path/to/local-model [--asr-cache-dir /path/to/clip-json \
        [--compare-to /path/to/previous/jp_timing.json]]
    python3 tools/make_jp_subtitle_timing.py --eu-dir extracted --audit

Use the 60 Hz EU assets in MOVIE/MOVIE2. ffprobe counts decoded pictures.
The game's PSS audio is private-stream PCM, not an ordinary FFmpeg audio
track; its small demuxer below follows the engine's SShd/SSbd reader.
The energy-only pass uses the Python standard library. Optional speech recognition
requires Python 3.11+, FFmpeg and NumPy. Local recognition also uses mlx-whisper
and a local model directory containing
config.json and weights.safetensors (e.g. mlx-community/whisper-large-v3-turbo-4bit;
symlink model.safetensors as weights.safetensors if needed). No model is downloaded.
The optional cache directory overrides the local backend clip by clip. Use the
exported WAV basename with a .json extension. The JSON object has "language"
("en"/"ja") and "segments" with start/end in seconds, text, and words (start/end,
word, probability 0–1). Complete external caches do not need a local model.
The output is a review aid, not a measurement of in-game sync.
"""

import argparse
from array import array
import ast
from collections import Counter, defaultdict
from contextlib import ExitStack
from dataclasses import dataclass
from fractions import Fraction
import hashlib
import json
import math
import mmap
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

from jp_subtitle_asr import LEAD, TRAIL, SpeechCache, cue_gaps, refine, speech_words
from make_undub_pack import (
    SECTOR, find_in_folder, inside_git_checkout, load_name_tables,
    load_undub_table, resolve_undub_pairs,
)


STR_RATE = 48000
GAME_RATE = Fraction(60)
MOVIE_RATE = Fraction(30000, 1001)
HOP = 0.020
HIGH = 0.80
LANGUAGES = dict(zip("efgsi", ("English", "French", "German", "Spanish", "Italian")))
FIGURES = {"subtitles_tape_r3": "red-tape-3.png",
           "subtitles_ag00_mayoigo00": "ghost-229.png",
           "subtitles5010": "scn5010.png"}
INT = r"(?:-?[0-9]+|0[xX][0-9a-fA-F]+)"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def source(path):
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(encoding="utf-8"), flags=re.S)


def initializer(text, name):
    match = re.search(rf"\b{name}\s*(?:\[[^\]]*\]\s*)+=\s*\{{(.*?)\}}\s*;",
                      text, re.S)
    require(match is not None, f"Missing initializer for {name}")
    return match[1]


def tokens(body, pattern):
    values = [value.strip() for value in body.strip().rstrip(",").split(",")]
    require(all(re.fullmatch(pattern, value) for value in values),
            f"Unexpected initializer values: {body[:100]}")
    return values


def fields(body):
    rows = re.findall(r"\{([^{}]*)\}\s*,?", body)
    require(rows and not re.sub(r"\{[^{}]*\}\s*,?", "", body).strip(),
            "Expected flat designated initializer rows")
    for row in rows:
        values = {}
        for field in tokens(row, rf"\.\w+\s*=\s*(?:{INT}|\w+)"):
            key, value = field[1:].split("=", 1)
            values[key.strip()] = value.strip()
        yield values


def array_int(path, name):
    return [int(value, 0) for value in tokens(initializer(source(path), name), INT)]


@dataclass(frozen=True)
class Selector:
    kind: str
    type_no: int
    index: int
    key: int
    table: str
    divisor: int
    asset: str
    entry: int = None
    shadowed_by: str = None


def read_tables(engine):
    src = engine / "src"
    data = src / "data_eu"
    selector_cpp = source(src / "graphics/graph2d/subtitles.cpp")
    names = load_name_tables(src / "os/eeiop/cdvd/fnameee.h")["EU"]
    by_symbol = {name.rsplit("/", 1)[-1].upper().replace(".", "_"): n
                 for n, name in enumerate(names)}
    by_name = {name: n for n, name in enumerate(names)}
    jp_count, undub = load_undub_table(src / "mikupan/io/mikupan_undub_data.h")
    pairs = resolve_undub_pairs(undub, names, "EU")
    swaps = {eu: jp for (_, _, kind), (eu, jp) in zip(undub, pairs) if kind == "VOICE"}

    movie_text = source(src / "graphics/mov/movie.cpp")
    movies = [f"{folder}/{name}" for folder, name in re.findall(
        r"cdrom0:\\\\(MOVIE2?)\\\\([\w.]+\.PSS);1", initializer(movie_text, "mpegName"))]
    movie_keys = array_int(data / "scene_movie_no.h", "scene_movie_no")
    # The trailing extra 99 is a sentinel; playback uses the first match.
    require(len(movie_keys) == len(movies) + 1 and movie_keys[-1] == movie_keys[-2],
            "Movie path table does not match scene_movie_no")
    movie_by_key = dict(zip(movie_keys[:-1], movies))
    require(len(movie_by_key) == len(movies), "Non-sentinel movie keys are not unique")

    tape_rows = fields(initializer(source(src / "ingame/menu/item_get.cpp"), "tape_dat"))
    tapes = {int(row["item_no"]): by_symbol[row["adpcm_no"]]
             for row in tape_rows if int(row["item_no"]) >= 0}
    event = source(src / "os/eeiop/adpcm/ea_event.cpp")
    mafuyu = {int(key): by_symbol[symbol] for symbol, key in re.findall(
        r"\.file_no\s*=\s*(\w+);\s*#ifdef BUILD_EU_VERSION\s+InitSubtitlesSys\(\);"
        r"\s*SetSubtitlesNCntOne\(2,\s*(\d+)\);", event)}
    scene_adpcm = source(src / "os/eeiop/adpcm/ea_scene.cpp")
    scene_base = re.search(r"\.file_no\s*=\s*(\w+)\s*\+\s*scene_no;", scene_adpcm)
    require(scene_base is not None, "Missing realtime scene voice entry formula")
    scene_base = by_symbol[scene_base[1]]

    tables = {}
    for path in sorted(data.glob("subtitles*.h")):
        content = source(path)
        if not re.search(r"\bSUBTITLES\s+\w+\s*\[", content):
            continue
        rows = list(fields(initializer(content, path.stem)))
        require(rows and int(rows[-1]["mesno"], 0) == -1, f"No sentinel in {path.name}")
        cues = []
        for row in rows[:-1]:
            cue = {"message_id": int(row["mesno"], 0), "eu_in": int(row["in"], 0),
                   "eu_out": int(row["out"], 0), "attr": int(row["attr"], 0)}
            require(cue["message_id"] >= 0 and 0 <= cue["eu_in"] < cue["eu_out"],
                    f"Invalid cue in {path.name}: {cue}")
            require(not cues or cue["eu_in"] >= cues[-1]["eu_in"],
                    f"Unordered EU cues in {path.name}")
            cues.append(cue)
        if cues:
            tables[path.stem] = cues

    selectors = []
    kinds = ("mov", "tape", "mafuyu", "aghost", "ghost_d", "priest")
    dat = list(fields(initializer(source(data / "subtitles_dat.h"), "subtitles_dat")))
    require(len(dat) == len(kinds), "Unknown subtitle playback type")
    for type_no, (kind, row) in enumerate(zip(kinds, dat)):
        names_list = tokens(initializer(selector_cpp, row["list"]), r"subtitles\w*")
        require(row["list"] == f"subtitles_{kind}_list", f"Unexpected {kind} selector list")
        divisor = int(row["fr_rate"])
        require(divisor > 0, "Invalid cue clock divisor")
        if row["tbl"] == "NULL":
            keys = range(len(names_list))
        else:
            keys = array_int(data / (row["tbl"] + ".h"), row["tbl"])
            require(keys[-1] == -1 and len(keys) == len(names_list) + 1,
                    f"Invalid selector keys for {kind}")
            keys = keys[:-1]
        seen = {}
        for index, (key, table) in enumerate(zip(keys, names_list)):
            previous = seen.setdefault(key, (index, table))
            if table == "subtitles_dummy":
                continue
            require(table in tables, f"Missing cues for {table}")
            entry = None
            playback = kind
            if kind == "mov" and key in movie_by_key:
                playback, asset = "fmv", movie_by_key[key]
            else:
                if kind == "mov":
                    playback, entry = "realtime", scene_base + key
                elif kind == "tape":
                    entry = tapes[key]
                elif kind == "mafuyu":
                    entry = mafuyu[key]
                else:
                    entry = key
                require(0 <= entry < len(names) and names[entry].endswith(".str"),
                        f"Selector {table} did not resolve to an EU .STR")
                asset = names[entry]
            selectors.append(Selector(playback, type_no, index, key, table, divisor, asset,
                                      entry, previous[1] if previous[0] != index else None))
    require(set(tables) == {s.table for s in selectors}, "Some cue tables have no selector")
    return tables, selectors, by_name, jp_count, swaps


class Archive:
    def __init__(self, path, count, stack):
        hd = find_in_folder(path, "IMG_HD.BIN")
        bd = find_in_folder(path, "IMG_BD.BIN")
        require(hd and bd, f"Missing IMG_HD.BIN or IMG_BD.BIN in {path}")
        raw = hd.read_bytes()
        require(len(raw) == count * 8, f"{hd}: expected {count} archive entries")
        self.rows = list(struct.iter_unpack("<II", raw))
        self.file = stack.enter_context(bd.open("rb"))
        self.size = bd.stat().st_size

    def entry(self, number):
        sector, length = self.rows[number]
        offset = sector * SECTOR
        require(not length or offset + length <= self.size,
                f"Archive entry {number} is outside {self.file.name}")
        return offset, length

    def read(self, number):
        offset, length = self.entry(number)
        if not length:
            return b""
        self.file.seek(offset)
        data = self.file.read(length)
        require(len(data) == length, f"Short read on archive entry {number}")
        return data


def category53(data):
    require(len(data) >= 54 * 4, "Truncated EU message object")
    top, = struct.unpack_from("<I", data)
    require(54 * 4 <= top <= len(data) and top % 4 == 0, "Invalid category pointer table")
    categories = struct.unpack_from(f"<{top // 4}I", data)
    start = categories[53]
    require(top <= start <= len(data) - 4, "Invalid category-53 table offset")
    first, = struct.unpack_from("<I", data, start)
    end = min(first, min((p for p in categories if p > start), default=len(data)))
    require(start < end <= len(data) and (end - start) % 4 == 0 and end <= first < len(data),
            "Invalid category-53 table bounds")
    pointers = struct.unpack_from(f"<{(end - start) // 4}I", data, start)
    require(all(first <= p < len(data) for p in pointers), "Invalid category-53 string offset")
    # Do not let an unterminated string absorb the next string.
    unique = sorted(set(pointers))
    strings = {}
    control_lengths = {0xf0: 1, 0xf1: 1, 0xf2: 1, 0xf3: 1, 0xf5: 3, 0xf6: 4,
                       0xf7: 1, 0xf8: 1, 0xf9: 3, 0xfb: 2, 0xfd: 3}
    for start, limit in zip(unique, unique[1:] + [len(data)]):
        pos = start
        value = bytearray()
        while pos < limit and data[pos] != 0xff:
            skip = control_lengths.get(data[pos], 0)
            require(pos + skip < limit, "Truncated game text control code")
            value.extend(data[pos:pos + skip + 1])
            pos += skip + 1
        require(pos < limit, "Unterminated category-53 string")
        strings[start] = bytes(value)
    return {i: strings[p] for i, p in enumerate(pointers)}


def english_po(path):
    # Only ordinary singular msgid/msgstr and quoted continuations occur here.
    values = []
    entry = {}
    field = None
    for line in path.read_text(encoding="utf-8").splitlines() + [""]:
        line = line.strip()
        if line.startswith("#"):
            continue
        match = re.fullmatch(r'(msgid|msgstr)\s+(".*")', line)
        if (not line or (match and match[1] == "msgid")) and entry:
            ident = re.fullmatch(r"ig_msg#53#(\d+)", entry.get("msgid", ""))
            if ident:
                require("msgstr" in entry, f"Missing msgstr for {entry['msgid']}")
                values.append((int(ident[1]), entry["msgstr"]))
            entry, field = {}, None
        if match:
            field = match[1]
            entry[field] = ast.literal_eval(match[2])
        elif line.startswith('"') and field:
            entry[field] += ast.literal_eval(line)
        elif line:
            raise ValueError(f"Unsupported English subtitle PO line in {path}: {line[:60]}")
    require(values, "Missing English category-53 PO entries")
    return dict(values), sorted(key for key, n in Counter(k for k, _ in values).items() if n > 1)


def audit_bank(strings, compiled, reachable, is_blank):
    identical = defaultdict(list)
    blank, placeholders = [], []
    for key, value in strings.items():
        if is_blank(value):
            blank.append(key)
        else:
            identical[value].append(key)
        if isinstance(value, bytes) and value.startswith(b"\x13\x15\x02\x14\x09\x14\x0c\x05\x13"):
            placeholders.append(key)
    return {
        "entries": len(strings), "blank_ids": sorted(blank),
        "placeholder_ids": sorted(placeholders),
        "identical_nonblank_id_groups": sorted(ids for ids in identical.values() if len(ids) > 1),
        "unreferenced_ids": sorted(strings.keys() - compiled),
        "shadowed_ids": sorted((compiled - reachable) & strings.keys()),
        "missing_reachable_ids": sorted(reachable - strings.keys()),
    }


def coverage(engine, archive, by_name, tables, selectors):
    compiled = {cue["message_id"] for cues in tables.values() for cue in cues}
    reachable = {cue["message_id"] for s in selectors if s.shadowed_by is None
                 for cue in tables[s.table]}
    collisions = []
    for s in selectors:
        if s.shadowed_by:
            collisions.append({"kind": s.kind, "key": s.key, "winning_table": s.shadowed_by,
                               "winning_ids": [c["message_id"] for c in tables[s.shadowed_by]],
                               "later_table": s.table,
                               "later_ids": [c["message_id"] for c in tables[s.table]]})
    result = {"category": 53, "compiled_ids": sorted(compiled), "reachable_ids": sorted(reachable),
              "selector_collisions": collisions, "languages": {}}
    for code, language in LANGUAGES.items():
        entry = by_name[f"bin/msg/ig_msg_{code}.obj"]
        raw = archive.read(entry)
        retail = audit_bank(category53(raw), compiled, reachable,
                            lambda value: not value.strip(b"\x00\x90\xfa\xfe"))
        retail["archive_entry"] = entry
        retail["object_sha256"] = hashlib.sha256(raw).hexdigest()
        result["languages"][language] = {"retail": retail}
    po, duplicates = english_po(engine / "resources/text/english_subtitles.po")
    builtin = audit_bank(po, compiled, reachable,
                         lambda value: not re.sub(r"\\[nr]|\{(?:PARABREAK|[XY]SPACE:[^}]+)\}",
                                                  "", value).strip())
    builtin["duplicate_po_keys"] = duplicates
    result["languages"]["English"]["bundled_po"] = builtin
    return result


ADPCM_FILTER = [(0, 0), (60, 0), (115, -52), (98, -55), (122, -60)] + [(0, 0)] * 11
ADPCM_DELTAS = [[[signed * 4096 >> shift for signed in (lo, hi)]
                 for lo, hi in ((i % 16 - (16 if i & 8 else 0),
                                 i // 16 - (16 if i & 128 else 0)) for i in range(256))]
                for shift in range(16)]


def decode_channel(sectors):
    """Port of MikuPan_DecodeAdpcmBlock, retaining the predictor across sectors."""
    pcm = array("h")
    previous = older = 0
    for sector in sectors:
        for i in range(0, len(sector) - 15, 16):
            header = sector[i]
            a, b = ADPCM_FILTER[header >> 4]
            deltas = ADPCM_DELTAS[header & 15]
            samples = []
            for byte in sector[i + 2:i + 16]:
                low, high = deltas[byte]
                first = low + ((a * previous + b * older + 32) >> 6)
                first = 32767 if first > 32767 else -32768 if first < -32768 else first
                second = high + ((a * first + b * previous + 32) >> 6)
                second = 32767 if second > 32767 else -32768 if second < -32768 else second
                samples.extend((first, second))
                older, previous = first, second
            pcm.extend(samples)
    return pcm


@dataclass
class Track:
    duration: float
    energy: list
    peaks: list
    measurement: dict
    digest: str


def features(blocks, rate, count, movie):
    """Binned stereo envelope and an AC energy proxy sampled near 8 kHz.

    The difference term reduces low-frequency rumble. Movie VAD uses the
    mid signal, with a small stereo-energy floor to retain panned voices.
    """
    stride = max(1, round(rate / 8000))
    per_hop = round(rate * HOP / stride)
    lows, highs, levels = [], [], []
    energy = n = phase = 0
    lo = hi = 0
    last_l = last_r = 0
    for left, right in blocks:
        for i in range(phase, len(left), stride):
            l, r = left[i], right[i]
            dl, dr = l - last_l, r - last_r
            last_l, last_r = l, r
            stereo = (l * l + r * r + dl * dl + dr * dr) / 2
            mid = (l + r) / 2
            dm = (dl + dr) / 2
            energy += 0.8 * (mid * mid + dm * dm) + 0.2 * stereo if movie else stereo
            lo, hi = min(lo, l, r), max(hi, l, r)
            n += 1
            if n == per_hop:
                lows.append(lo)
                highs.append(hi)
                levels.append(10 * math.log10(max(1, energy / n) / (32768 ** 2)))
                n = lo = hi = energy = 0
        phase = (phase - len(left)) % stride
    if n:
        lows.append(lo)
        highs.append(hi)
        levels.append(10 * math.log10(max(1, energy / n) / (32768 ** 2)))
    require(len(levels) == math.ceil(math.ceil(count / stride) / per_hop),
            "Audio frame count does not match the envelope")
    return levels, list(zip(lows, highs))


def str_duration(size):
    # Nominal length at unity pitch: two 16-byte blocks per 28 stereo samples.
    return size // 32 * 28 / STR_RATE


def str_pcm(raw):
    require(len(raw) >= 2 * SECTOR and len(raw) % 32 == 0, "Invalid stereo STR size")
    padded = raw + bytes(-len(raw) % (2 * SECTOR))
    pcm = [decode_channel(padded[i:i + SECTOR]
                          for i in range(channel * SECTOR, len(padded), 2 * SECTOR))
           for channel in range(2)]
    count = len(raw) // 32 * 28
    return pcm[0][:count], pcm[1][:count]


def str_track(raw, recognize=None):
    pair = str_pcm(raw)
    count = len(pair[0])
    digest = hashlib.sha256(raw).hexdigest()
    levels, peaks = features([pair], STR_RATE, count, False)
    if recognize:
        recognize(digest, lambda: iter((pair,)), STR_RATE, count)
    return Track(count / STR_RATE, levels, peaks, {
        "format": "PS ADPCM, 2048-byte left/right interleave", "archive_bytes": len(raw),
        "sample_rate": STR_RATE, "audio_samples_per_channel": count,
        "audio_duration_s": round(count / STR_RATE, 6),
        "partial_stereo_sector_bytes": len(raw) % (2 * SECTOR),
    }, digest)


def private_pcm(path):
    """Return the PSS stereo PCM layout and declared SSbd payload."""
    raw = bytearray()
    header = bytearray()
    remaining = None
    rate = interleave = None
    with path.open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as media:
        pos = 0
        while remaining != 0:
            pos = media.find(b"\x00\x00\x01\xbd", pos)
            if pos < 0:
                break
            start = pos
            pos += 4
            if pos + 5 > len(media) or media[pos + 2] & 0xC0 != 0x80:
                continue
            length, = struct.unpack_from(">H", media, pos)
            end = pos + 2 + length
            payload = pos + 5 + media[pos + 4]
            if payload + 4 > end or end > len(media):
                continue
            if media[payload:payload + 4] != b"\xff\xa0\x00\x00":
                continue
            pos = end
            chunk = media[payload + 4:end]
            if remaining is None:
                header.extend(chunk)
                h = header.find(b"SShd")
                if h >= 0 and h + 8 <= len(header):
                    size, = struct.unpack_from("<I", header, h + 4)
                    require(16 <= size <= 1024, f"{path.name}: unsupported SShd header")
                    body = h + 8 + size
                    if body + 8 <= len(header):
                        require(header[body:body + 4] == b"SSbd", f"{path.name}: missing SSbd")
                        codec, rate, channels, interleave = struct.unpack_from("<4I", header, h + 8)
                        require(codec == 1 and channels == 2 and rate == 48000
                                and 0 < interleave <= 65536 and interleave % 2 == 0,
                                f"{path.name}: unsupported PSS PCM layout")
                        remaining, = struct.unpack_from("<I", header, body + 4)
                        chunk = header[body + 8:]
                        header.clear()
                require(len(header) <= 65536, f"{path.name}: audio header not found at {start}")
            if remaining is not None:
                take = min(remaining, len(chunk))
                raw.extend(chunk[:take])
                remaining -= take
    require(raw and remaining is not None and remaining < 2 * interleave,
            f"{path.name}: missing or truncated PSS PCM")
    return raw, rate, interleave, remaining


def pcm_blocks(raw, interleave):
    # Like the engine, omit a final partial left/right interleave block.
    frame = interleave * 2
    for pos in range(0, len(raw) - frame + 1, frame):
        pair = array("h")
        pair.frombytes(raw[pos:pos + frame])
        if sys.byteorder != "little":
            pair.byteswap()
        yield pair[:interleave // 2], pair[interleave // 2:]


def movie_track(path, ffprobe, recognize=None):
    proc = subprocess.run([ffprobe, "-v", "error", "-threads", "2", "-select_streams", "v:0",
                           "-count_frames", "-show_entries",
                           "stream=avg_frame_rate,nb_read_frames,start_time,duration",
                           "-of", "json", str(path)], capture_output=True, check=True)
    streams = json.loads(proc.stdout)["streams"]
    require(len(streams) == 1, f"{path.name}: missing video stream")
    stream = streams[0]
    fps = Fraction(stream["avg_frame_rate"])
    frames = int(stream["nb_read_frames"])
    require(fps == MOVIE_RATE and frames > 0, f"{path.name}: unexpected video clock {fps}")
    raw, rate, interleave, missing = private_pcm(path)
    count = len(raw) // (2 * interleave) * interleave // 2
    require(count > 0, f"{path.name}: no complete PCM blocks")
    digest = hashlib.sha256(raw).hexdigest()
    levels, peaks = features(pcm_blocks(raw, interleave), rate, count, True)
    if recognize:
        recognize(digest, lambda: pcm_blocks(raw, interleave), rate, count)
    return Track(min(float(frames / fps), count / rate), levels, peaks, {
        "format": "PSS private-stream stereo PCM", "sample_rate": rate,
        "audio_samples_per_channel": count, "audio_duration_s": round(count / rate, 6),
        "video_fps": str(fps), "decoded_video_frames": frames,
        "video_reported_duration_s": float(stream["duration"]) if "duration" in stream else None,
        "video_start_pts_s": float(stream["start_time"]) if "start_time" in stream else None,
        "video_decode_diagnostics": bool(proc.stderr.strip()),
        "declared_pcm_tail_missing_bytes": missing,
        "discarded_partial_pcm_interleave_bytes": len(raw) % (2 * interleave),
    }, digest)


def percentile(ordered, q):
    return ordered[round((len(ordered) - 1) * q)]


def vad(track, movie, variant=0):
    from bisect import bisect_left, insort
    levels = track.energy[:math.ceil(track.duration / HOP)]
    if not levels:
        return []
    ordered = sorted(levels)
    strong = percentile(ordered, 0.90)
    threshold = max(-43 if movie else -50, min(-27, strong - (25 if movie else 23)))
    if not movie:
        # Tape hiss can be louder than a global peak-relative gate.
        threshold = max(threshold, min(-21, percentile(ordered, 0.25) + 10))
    perturbation = 2 if movie else 3
    threshold += perturbation * variant
    gap = (0.18 if movie else 0.24) + variant * 0.04
    min_run = 0.12 if movie else 0.14
    radius = round(2 / HOP)
    local = sorted(levels[:radius + 1]) if movie else []
    spans = []
    begin = last = None
    for i, level in enumerate(levels):
        gate = threshold
        if movie:
            gate = max(gate, percentile(local, 0.25) + 7 + perturbation * variant)
            if i >= radius:
                local.pop(bisect_left(local, levels[i - radius]))
            if i + radius + 1 < len(levels):
                insort(local, levels[i + radius + 1])
        if level >= gate - (4 if begin is not None else 0):
            if begin is None:
                begin = i
            last = i
        if begin is not None and (i == len(levels) - 1 or i - last > round(gap / HOP)):
            if (last + 1 - begin) * HOP >= min_run:
                spans.append((begin * HOP, min((last + 1) * HOP, track.duration)))
            begin = last = None
    return spans


def extent(spans):
    return spans[0][0], spans[-1][1]


def overlap(span, other):
    return max(0.0, min(span[1], other[1]) - max(span[0], other[0]))


def width(span):
    return span[1] - span[0]


def ordered_pairs(eu, jp, eu_duration, jp_duration, movie):
    """Align groups in sequence. Allow skipped activity and 1:n or n:1 runs."""
    m, n = len(eu), len(jp)
    distances = [[math.inf] * (n + 1) for _ in range(m + 1)]
    previous = [[None] * (n + 1) for _ in range(m + 1)]
    distances[0][0] = 0.0
    scale = jp_duration / eu_duration
    for i in range(m + 1):
        for j in range(n + 1):
            for a, b in ((1, 1), (1, 2), (2, 1), (1, 3), (3, 1), (1, 0), (0, 1)):
                if i + a > m or j + b > n:
                    continue
                if not a or not b:
                    span = eu[i] if a else jp[j]
                    cost = 0.72 + 0.24 * min(2, width(span))
                else:
                    left, right = extent(eu[i:i + a]), extent(jp[j:j + b])
                    ratio = width(right) / max(0.05, width(left))
                    loc = abs(sum(right) - sum(left) * (1 if movie else scale)) / 2
                    if movie and loc > 3.0:
                        continue
                    cost = (0.60 * abs(math.log(ratio / (1 if movie else scale)))
                            + loc * (0.64 if movie else 4.0 / jp_duration)
                            + (a + b - 2) * 0.40)
                total = distances[i][j] + cost
                if total < distances[i + a][j + b]:
                    distances[i + a][j + b] = total
                    previous[i + a][j + b] = (i, j, cost)
    matched = []
    i, j = m, n
    while i or j:
        p, q, cost = previous[i][j]
        if p < i and q < j:
            matched.append((eu[p:i], jp[q:j], cost))
        i, j = p, q
    return matched[::-1]


def interpolate(x, left, right):
    # Preserve the cue's existing lead/trail margin at speech anchors.
    if x < left[0]:
        return right[0] - min(0.35, left[0] - x)
    if x > left[1]:
        return right[1] + min(0.45, x - left[1])
    return right[0] + (x - left[0]) * width(right) / width(left)


def estimate_trigger_lead(windows, activity):
    """Estimate a common EU trigger lead for menu/event cues, if supported.

    The counters start at request time, not the first decoded sample. Fit
    only small positive offsets that improve several cue/activity overlaps.
    No time is added back on the JP side: output is in media-relative ticks.
    """
    if len(windows) < 3 or not activity:
        return 0.0

    def evidence(lead):
        hits = [sum(overlap((a - lead, b - lead), span) for span in activity)
                for a, b in windows]
        score = sum(min(1, h / min(2, b - a)) for h, (a, b) in zip(hits, windows)) / len(hits)
        return score - 0.04 * lead, hits

    base, initial = evidence(0.0)
    candidates = []
    for i in range(1, 31):
        lead = i / 20
        score, hits = evidence(lead)
        if score >= base + 0.10 and sum(h >= p + 0.12 for h, p in zip(hits, initial)) >= 2:
            candidates.append((lead, score))
    if not candidates:
        return 0.0
    best = max(score for _, score in candidates)
    return next(lead for lead, score in candidates if score >= best - 0.015)


def propose(windows, eu, jp, eu_duration, jp_duration, movie, single_voice):
    pairs = ordered_pairs(eu, jp, eu_duration, jp_duration, movie)
    out = []
    for window in windows:
        key_spans = [(a, b, cost) for a, b, cost in pairs if
                     sum(overlap(window, s) for s in a) >= 0.06]
        eu_activity = sum(overlap(window, span) for span in eu)
        coverage = eu_activity / width(window)
        related = sum(overlap(window, s) for a, _, _ in key_spans for s in a)
        fraction = related / max(eu_activity, HOP)
        if single_voice and eu and jp and eu_activity >= 0.40 * sum(map(width, eu)):
            left, right = extent(eu), extent(jp)
            # A single voice-only caption can cover the entire utterance,
            # rather than making an EU reverb tail an alignment anchor.
            lead = min(0.25, max(0.08, left[0] - window[0]))
            trail = min(0.40, max(0.20, window[1] - left[1]))
            proposal = (right[0] - lead, right[1] + trail)
            score = 0.94 - 0.06 * (len(eu) != len(jp)) - 0.04 * (coverage < 0.35)
            reason = "single voice cue encloses detected Japanese activity"
        elif not key_spans or coverage < 0.10 or fraction < 0.40:
            scale = 1 if movie else jp_duration / eu_duration
            proposal = tuple(x * scale for x in window)
            score = 0.27 if movie else 0.33
            reason = "insufficient matching activity; " + ("EU clock prior" if movie else
                                                           "duration-ratio fallback")
        else:
            first, last = key_spans[0], key_spans[-1]
            proposal = (interpolate(window[0], extent(first[0]), extent(first[1])),
                        interpolate(window[1], extent(last[0]), extent(last[1])))
            cost = sum(p[2] for p in key_spans) / len(key_spans)
            score = 0.96 - 0.13 * min(2.0, cost) - 0.14 * (1 - fraction)
            score -= 0.10 * (coverage < 0.30) + 0.05 * (len(eu) != len(jp))
            reason = f"{len(key_spans)} ordered activity group(s); {coverage:.0%} EU cue activity"
        if movie:
            # Mixed effects/music are not evidence of speech. Bias toward
            # the picture edit and limit movement even when VAD proposes more.
            proposal = tuple(x + 0.65 * max(-2.0, min(2.0, y - x))
                             for x, y in zip(window, proposal))
            score = min(score, 0.72)
            reason += "; mixed FMV soundtrack"
        out.append((proposal, score, reason))
    return out, len(pairs)


def nonoverlap(windows, ticks, bound):
    require(bound >= len(windows), "Japanese track is too short to fit the cue count")
    raw = [(round(a * ticks), round(b * ticks)) for a, b in windows]
    fitted = []
    for i, (start, end) in enumerate(raw):
        start = min(max(0, start), bound - (len(raw) - i))
        end = min(max(start + 1, end), bound - (len(raw) - i - 1))
        if fitted and start < fitted[-1][1]:
            prev_start, prev_end = fitted[-1]
            split = min(end - 1, max(prev_start + 1, (prev_end + start) // 2))
            # The next cue can be proposed before the previous onset.
            split = max(prev_start + 1, split)
            fitted[-1] = (prev_start, split)
            start = split
            end = max(end, start + 1)
        fitted.append((start, end))
    require(all(0 <= a < b <= bound for a, b in fitted)
            and all(b <= a for (_, b), (a, _) in zip(fitted, fitted[1:])),
            "Internal error fitting non-overlapping Japanese cues")
    return fitted, raw


def timed_cues(cues, s, eu, jp, ticks):
    windows = [(c["eu_in"] / ticks, c["eu_out"] / ticks) for c in cues]
    movie = s.kind == "fmv"
    single_voice = s.kind in {"aghost", "ghost_d", "priest"} and len(cues) == 1
    eu_spans, jp_spans = vad(eu, movie), vad(jp, movie)
    identical = eu.digest == jp.digest
    lead = 0.0
    if identical:
        estimates = [(w, 0.99, "byte-identical " + ("PCM" if movie else "ADPCM")
                      + "; EU cue retained") for w in windows]
        alternatives = []
        matches = len(eu_spans)
    else:
        def alignment(left, right):
            lead = estimate_trigger_lead(windows, left) if s.kind in {"tape", "mafuyu"} else 0
            shifted = [(a - lead, b - lead) for a, b in windows]
            estimates, matches = propose(shifted, left, right, eu.duration, jp.duration,
                                         movie, single_voice)
            return estimates, matches, lead

        estimates, matches, lead = alignment(eu_spans, jp_spans)
        alternatives = [alignment(vad(eu, movie, v), vad(jp, movie, v))[0] for v in (-1, 1)]
    bound = math.floor(jp.duration * ticks + 1e-8)
    fitted, raw = nonoverlap([w for w, _, _ in estimates], ticks, bound)
    results = []
    for i, ((a, b), (x, y), (estimate, score, reason), cue) in enumerate(
            zip(fitted, raw, estimates, cues)):
        if alternatives:
            spread = max(abs(max(0, min(jp.duration, p)) - max(0, min(jp.duration, q)))
                         for alt in alternatives for p, q in zip(alt[i][0], estimate))
            score -= min(0.35, 0.22 * spread)
            if spread >= 0.20:
                reason += f"; VAD perturbation moves edge by {spread:.2f} s"
        adjusted = max(abs(a - x), abs(b - y)) / ticks
        if adjusted > 0:
            reason += "; clamped/split to fit Japanese track"
            score -= min(0.30, 0.15 * adjusted)
        if (abs(a - x) > 2 and a > 0) or (abs(b - y) > 2 and b < bound):
            score = min(score, 0.75)
        if lead:
            score = min(score, 0.79)
            reason += f"; EU trigger lead inferred at {lead:.2f} s"
        if (b - a) / ticks < 0.65:
            score = min(score, 0.75)
            reason += "; short display window"
        if s.shadowed_by and s.shadowed_by != s.table:
            score = 0
            reason += f"; unreachable selector (wins: {s.shadowed_by})"
        confidence = round(max(0, score), 3)
        results.append({**cue, "jp_in": a, "jp_out": b, "confidence": confidence,
                        "reason": reason, "review": confidence < HIGH,
                        "max_shift_s": round(max(abs(a - cue["eu_in"]),
                                                 abs(b - cue["eu_out"])) / ticks, 4)})
    return results, eu_spans, jp_spans, matches, identical, lead


def asset_path(folder, name):
    directory, filename = name.split("/")
    sub = find_in_folder(folder, directory)
    return find_in_folder(sub, filename) if sub and sub.is_dir() else None


def no_proposal(cues, reason):
    return [{**c, "jp_in": None, "jp_out": None, "confidence": 0.0, "reason": reason,
             "review": True, "max_shift_s": None} for c in cues]


def proposal(cue):
    return {k: cue[k] for k in ("jp_in", "jp_out", "confidence")}


def select_cues(local, preferred):
    """Choose intact, ordered windows with the greatest total support for this track."""
    require(len(local) == len(preferred), "Candidate tracks have different cue counts")
    # Each state ends with one source's current cue. Two states suffice because
    # only the previous endpoint constrains the next window.
    states = {(0, 0): ((0, 0), ())}
    pairs = list(zip(local, preferred))
    for pair in pairs:
        next_states = {}
        for source, cue in enumerate(pair):
            window = (cue["jp_in"], cue["jp_out"])
            compatible = [
                ((score + round(cue["confidence"] * 1000), ties + (source == 0)), path + (source,))
                for (_, end), ((score, ties), path) in states.items() if end <= window[0]
            ]
            if compatible:
                next_states[source, window[1]] = max(compatible)
        states = next_states
    selected = max(states.values())[1]
    return [
        {**pair[source], "selection": {
            "source": "preferred" if source else "local",
            "local_filtered": proposal(pair[0]), "preferred_filtered": proposal(pair[1]),
        }}
        for source, pair in zip(selected, pairs)
    ]


def asr_summary(data):
    return {
        **{k: data[k] for k in ("cache", "audio", "language", "source")},
        "segments": [{k: seg[k] for k in ("start", "end", "text")} for seg in data["segments"]],
    }


def analyze_tables(tables, selectors, eu, jp, swaps, args, speech=None, texts=None):
    results = {name: {"variants": []} for name in tables}
    review_figures = {}
    for s in selectors:
        variants = results[s.table]["variants"]
        row = {"type": s.type_no, "key": s.key, "index": s.index, "shadowed_by": s.shadowed_by}
        # A redundant selector of the same table and same asset is not a
        # second cue variant. Keep the redundant row for the coverage audit.
        if s.shadowed_by == s.table:
            same = next(v for v in variants if v["asset"] == s.asset)
            same["selectors"].append(row)
            continue
        movie = s.kind == "fmv"
        ticks = None if s.kind == "realtime" else (MOVIE_RATE if movie else GAME_RATE) / s.divisor
        number = swaps.get(s.entry)
        if s.entry is not None:
            _, eu_size = eu.entry(s.entry)
            _, jp_size = jp.entry(number) if number is not None else (0, 0)
        cues = tables[s.table]
        variant = {
            "kind": s.kind, "asset": s.asset, "eu_entry": s.entry, "jp_entry": number,
            "selectors": [row], "clock": {"divisor": s.divisor,
                "unit": "animation_frame" if ticks is None else
                        "decoded_video_frame" if movie else "game_tick",
                "ticks_per_second": str(ticks) if ticks is not None else None},
        }
        variants.append(variant)
        if not movie:
            variant["voice_size"] = {"eu_bytes": eu_size, "jp_bytes": jp_size or None,
                                     "changed": eu_size != jp_size if jp_size else None}
        if s.kind == "realtime":
            variant["status"] = "animation_clock"
            variant["cues"] = no_proposal(cues, "Animation clock; voice length is not cue time")
            continue
        if movie:
            eu_file = asset_path(args.eu_dir, s.asset)
            jp_file = asset_path(args.jp_dir, s.asset)
            require(eu_file is not None, f"Missing required EU movie {s.asset}")
            swapped = jp_file is not None
        else:
            require(eu_size > 0, f"Empty EU voice archive entry {s.entry}")
            swapped = jp_size > 0
        if not swapped:
            variant["status"] = "eu_fallback"
            variant["cues"] = no_proposal(cues, "No Japanese asset; engine uses existing EU cues")
            continue
        print(f"{s.table}: {s.asset}", file=sys.stderr, flush=True)
        speech_data = {}

        def capture(side, language):
            if speech is None:
                return None

            def recognize(digest, blocks, rate, count):
                speech_data[side] = speech.read(s.asset, language, digest, blocks, rate, count)
            return recognize

        if movie:
            eu_track = movie_track(eu_file, args.ffprobe, capture("eu", "en"))
            jp_track = movie_track(jp_file, args.ffprobe, capture("jp", "ja"))
        else:
            eu_track = str_track(eu.read(s.entry), capture("eu", "en"))
            jp_track = str_track(jp.read(number), capture("jp", "ja"))
        fitted, eu_spans, jp_spans, matches, identical, lead = timed_cues(
            cues, s, eu_track, jp_track, float(ticks))
        bound = math.floor(jp_track.duration * float(ticks) + 1e-8)
        variant["status"] = ("shadowed" if s.shadowed_by else
                             "unchanged_audio" if identical else "proposal")
        if speech is not None:
            baseline = fitted
            cue_texts = [texts.get(c["message_id"], "") for c in cues]

            def align(data):
                return refine(baseline, cue_texts, data["eu"], data["jp"], eu_spans, jp_spans,
                              eu_track.duration, jp_track.duration, float(ticks), bound, movie, lead,
                              identical, bool(s.shadowed_by), nonoverlap)

            fitted, uncovered = align(speech_data)
            variant["asr"] = {side: asr_summary(data) for side, data in speech_data.items()}
            if any("local_alternative" in data for data in speech_data.values()):
                local_data = {side: data.get("local_alternative", data)
                              for side, data in speech_data.items()}
                local, _ = align(local_data)
                fitted = select_cues(local, fitted)
                variant["local_asr"] = {side: asr_summary(data) for side, data in local_data.items()}
                all_local = all(c["selection"]["source"] == "local" for c in fitted)
                gap_data = local_data["jp"] if all_local else speech_data["jp"]
                if not s.shadowed_by:
                    uncovered = cue_gaps(fitted, speech_words(gap_data, jp_track.duration),
                                         jp_spans, float(ticks))
                variant["uncovered_jp_speech_source"] = gap_data["source"]
            variant["uncovered_jp_speech"] = uncovered
        variant.update(cues=fitted, eu=eu_track.measurement, jp=jp_track.measurement,
                       music_or_effects_possible=True if movie else None,
                       activity={"eu_segments_s": [[round(a, 4), round(b, 4)] for a, b in eu_spans],
                                 "jp_segments_s": [[round(a, 4), round(b, 4)] for a, b in jp_spans],
                                 "ordered_groups_matched": matches,
                                 "inferred_eu_trigger_lead_s": lead},
                       jp_timeline_limit_s=round(jp_track.duration, 6),
                       jp_timeline_limit_ticks=bound)
        if s.table in FIGURES and not s.shadowed_by:
            review_figures[s.table] = eu_track, jp_track, eu_spans, jp_spans, variant
    return results, review_figures


# A compact raster alphabet for portable PNG labels (no system font dependency).
FONT = dict(zip("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ.- /", (
    "75557 26227 71747 71717 55711 74717 74757 71111 75757 75717 "
    "25755 65656 74447 65556 74647 74644 74557 55755 72227 11157 "
    "55655 44447 57755 57775 75557 75744 75573 75655 74717 72222 "
    "55557 55552 55577 55255 55222 71247 00002 00700 00000 11244").split()))


class Canvas:
    def __init__(self, width, height, color):
        self.width, self.height = width, height
        self.pixels = bytearray(bytes(color) * width * height)

    def fill(self, x, y, x1, y1, color):
        x, x1 = max(x, 0), min(x1, self.width)
        if x1 <= x:
            return
        run = bytes(color) * (x1 - x)
        for row in range(max(y, 0), min(y1, self.height)):
            offset = 3 * (row * self.width + x)
            self.pixels[offset:offset + len(run)] = run

    def label(self, x, y, content, color, size=2):
        for char in content.upper():
            for row, bits in enumerate(FONT.get(char, "00000")):
                for col in range(3):
                    if int(bits) & (4 >> col):
                        self.fill(x + col * size, y + row * size, x + (col + 1) * size,
                                  y + (row + 1) * size, color)
            x += size * 4

    def png(self):
        def chunk(tag, data):
            return (struct.pack(">I", len(data)) + tag + data
                    + struct.pack(">I", zlib.crc32(tag + data)))
        stride = self.width * 3
        rows = b"".join(b"\0" + self.pixels[i:i + stride]
                        for i in range(0, len(self.pixels), stride))
        return (b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", struct.pack(">2I5B", self.width, self.height, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def plot(figure):
    eu, jp, eu_spans, jp_spans, v = figure
    ticks = float(Fraction(v["clock"]["ticks_per_second"]))
    last_cue = max(c["eu_out"] for c in v["cues"]) / ticks
    timeline = max(eu.duration, jp.duration, last_cue)
    graph = Canvas(1800 if v["kind"] == "fmv" else 1150, 405, (248, 250, 252))
    ink, grid = (28, 43, 61), (206, 214, 224)
    wave, active = (15, 98, 102), (203, 237, 228)
    cue_colors = ((43, 89, 169), (63, 117, 184))
    recognized, review_cue = (127, 65, 156), (154, 87, 22)
    x0, x1, step = 80, graph.width - 30, 1
    while timeline / step > 14:
        step = next(n for n in (1, 2, 5, 10, 15, 30, 60, 120, 300) if n > step)

    def xpos(seconds):
        return x0 + round(seconds / timeline * (x1 - x0))

    asset = Path(v["asset"]).stem.replace("_", " ")
    graph.label(x0, 16, asset, ink, 3)
    graph.fill(x0, 44, x0 + 14, 53, wave)
    graph.label(x0 + 21, 44, "PCM PEAK ENVELOPE", ink)
    graph.fill(x0 + 195, 44, x0 + 209, 53, active)
    graph.label(x0 + 216, 44, "VAD ACTIVITY", ink)
    graph.fill(x0 + 347, 44, x0 + 361, 53, cue_colors[0])
    graph.label(x0 + 368, 44, "CUE / MESSAGE ID", ink)
    if "asr" in v:
        graph.fill(x0 + 528, 44, x0 + 542, 53, recognized)
        graph.label(x0 + 549, 44, "ASR SEGMENT", ink)
        graph.fill(x0 + 672, 44, x0 + 686, 53, review_cue)
        graph.label(x0 + 693, 44, "JP CUE NEEDS REVIEW", ink)
    for y, label, track, spans in ((71, "EU", eu, eu_spans), (225, "JP", jp, jp_spans)):
        graph.label(42, y + 34, label, ink, 3)
        graph.fill(x0, y, x1, y + 91, (233, 239, 246))
        graph.fill(x0, y, xpos(track.duration), y + 91, (255, 255, 255))
        for a, b in spans:
            graph.fill(xpos(a), y, xpos(b), y + 91, active)
        for sec in range(0, math.floor(timeline) + 1, step):
            x = xpos(sec)
            graph.fill(x, y, x + 1, y + 135, grid)
            if label == "JP":
                graph.label(min(x + 2, x1 - len(f"{sec} s") * 8 + 5),
                            y + 145, f"{sec} s", ink)
        zero = y + 45
        graph.fill(x0, zero, xpos(track.duration), zero + 1, grid)
        for i, (lo, hi) in enumerate(track.peaks):
            now = i * HOP
            if now >= track.duration:
                break
            x, end = xpos(now), xpos(min(track.duration, now + HOP))
            graph.fill(x, zero - round(hi * 43 / 32768), max(x + 1, end),
                       zero - round(lo * 43 / 32768) + 1, wave)
        for segment in v.get("asr", {}).get(label.lower(), {}).get("segments", []):
            left = xpos(max(0.0, segment["start"]))
            right = xpos(min(track.duration, segment["end"]))
            if right > left:
                graph.fill(left, y + 94, right, y + 105, recognized)
                graph.fill(left, y + 93, left + 1, y + 106, ink)
        for i, cue in enumerate(v["cues"]):
            a, b = [cue[label.lower() + "_" + suffix] / ticks for suffix in ("in", "out")]
            left, right = xpos(a), xpos(b)
            color = review_cue if label == "JP" and "asr" in v and cue["review"] else cue_colors[i % 2]
            graph.fill(left, y + 110, right, y + 133, color)
            msg = str(cue["message_id"])
            if right - left >= len(msg) * 8 + 4:
                graph.label((left + right - len(msg) * 8) // 2, y + 116, msg, (255, 255, 255))
            elif right - left >= len(msg) * 4 + 2:
                graph.label((left + right - len(msg) * 4) // 2, y + 119, msg, (255, 255, 255), 1)
    return graph.png()


def all_variants(tables):
    return [(name, v) for name, table in tables.items() for v in table["variants"]]


def compare_previous(tables, previous):
    require(previous["schema_version"] == 2, "Comparison requires a prior speech timing run")

    def keyed(variants):
        return {(name, v["asset"], v["status"]): v for name, v in all_variants(variants)
                if v["status"] in {"proposal", "unchanged_audio"}}

    old, new = keyed(previous["tables"]), keyed(tables)
    require(old.keys() == new.keys(), "Previous run describes different timed assets")
    for key, variant in new.items():
        prior = old[key]
        identity = ("message_id", "eu_in", "eu_out", "attr")
        require(all(variant[k] == prior[k] for k in ("clock", "jp_timeline_limit_ticks", "selectors"))
                and [[c[k] for k in identity] for c in variant["cues"]]
                == [[c[k] for k in identity] for c in prior["cues"]],
                f"Previous run describes different cue timing inputs for {key[1]}")
        ticks = float(Fraction(variant["clock"]["ticks_per_second"]))
        for cue, old_cue in zip(variant["cues"], prior["cues"]):
            cue["previous_run"] = {
                **proposal(old_cue),
                "delta_s": [round((cue[k] - old_cue[k]) / ticks, 4) for k in ("jp_in", "jp_out")],
            }


def stats(tables):
    variants = all_variants(tables)
    timed = [c for _, v in variants if v["status"] in {"proposal", "unchanged_audio"}
             for c in v["cues"]]
    changed = [c for c in timed if c["jp_in"] != c["eu_in"] or c["jp_out"] != c["eu_out"]]
    by_status = Counter()
    for _, v in variants:
        by_status[v["status"]] += len(v["cues"])
    result = {
        "authored_tables": len(tables),
        "authored_cues": sum(len(t["variants"][0]["cues"]) for t in tables.values()),
        "asset_variants": len(variants),
        "reachable_timed_cue_instances": len(timed),
        "reachable_changed_cue_instances": len(changed),
        "high_confidence_changed": sum(c["confidence"] >= HIGH for c in changed),
        "timed_review": sum(c["review"] for c in timed),
        "timed_high_confidence": sum(c["confidence"] >= HIGH for c in timed),
        "timed_high_confidence_unchanged": sum(c["confidence"] >= HIGH for c in timed)
                                         - sum(c["confidence"] >= HIGH for c in changed),
        "all_review_including_untimed": by_status["animation_clock"] + by_status["shadowed"]
                                        + sum(c["review"] for c in timed),
        "cue_instances_by_status": dict(by_status),
    }
    if any("asr" in c for c in timed):
        gaps = [g for _, v in variants for g in v.get("uncovered_jp_speech", [])]
        result.update(
            vad_only_high_confidence=sum(c["vad_only"]["confidence"] >= HIGH for c in timed),
            newly_high_confidence=sum(c["vad_only"]["review"] and not c["review"] for c in timed),
            now_needs_review=sum(not c["vad_only"]["review"] and c["review"] for c in timed),
            uncovered_jp_speech=len(gaps),
            suspect_uncovered_recognition=sum(g["suspect_recognition"] for g in gaps),
        )
    return result


def md_ids(ids):
    return ", ".join(map(str, ids)) if ids else "—"


def transcript_cell(text):
    return re.sub(r"([\\`*_\[\]<>|])", r"\\\1", " ".join(text.split())) or "—"


def comparison_report(timed):
    rows = [(name, v, c) for name, v in timed for c in v["cues"]]
    moved = sum(any(c["previous_run"]["delta_s"]) for _, _, c in rows)
    before = sum(c["previous_run"]["confidence"] >= HIGH for _, _, c in rows)
    after = sum(c["confidence"] >= HIGH for _, _, c in rows)
    gained = sum(c["previous_run"]["confidence"] < HIGH <= c["confidence"] for _, _, c in rows)
    lost = sum(c["confidence"] < HIGH <= c["previous_run"]["confidence"] for _, _, c in rows)
    lines = [
        "## Comparison with the previous run", "",
        f"- **{before} → {after} / {len(rows)}** reach {HIGH:.2f} "
        f"({gained} newly pass, {lost} drop below it). {moved} windows moved.",
        "- Precomputed transcripts override local ones where provided in the preferred pass. "
        "For an affected asset, a second pass also scores the local transcripts with the same "
        "filter. Select the higher-confidence proposal per cue when compatible with its neighbors. "
        "If choices would overlap, maximize summed track confidence across intact, ordered "
        "windows. Favor local proposals on equal total confidence to limit churn. "
        "The original unfiltered run is a comparison baseline, not a selection candidate.",
        "- The uncovered-speech survey uses the preferred Japanese transcript for mixed tracks "
        "and the local transcript for tracks whose proposals were all selected from the local pass.",
        "", "### Biggest window changes from the previous run", "",
    ]
    heading = ["| Table | Asset | ID | Before → after confidence | Before → after ticks | Δ start / end | Selected |",
               "|---|---|---:|---:|---:|---:|---|"]

    def detail(row):
        name, v, c = row
        old = c["previous_run"]
        win = f"{old['jp_in']}–{old['jp_out']} → {c['jp_in']}–{c['jp_out']}"
        a, b = old["delta_s"]
        selection = c.get("selection", {}).get("source", "local only")
        return (f"| `{name}` | `{v['asset']}` | {c['message_id']} | "
                f"{old['confidence']:.3f} → {c['confidence']:.3f} | {win} | "
                f"{a:+.3f} / {b:+.3f} s | {selection} |")

    largest = sorted((r for r in rows if any(r[2]["previous_run"]["delta_s"])),
                     key=lambda r: -max(map(abs, r[2]["previous_run"]["delta_s"])))
    lines.extend(heading + [detail(row) for row in largest[:12]])
    lines.extend(["", "### All cue instances", "", *heading, *(detail(row) for row in rows), ""])
    return lines


def hallucination_report(dropped):
    counts = Counter(d["source"] for d in dropped)
    lines = [
        "## Dropped hallucination candidates", "",
        f"{len(dropped)} segments in total ({counts['local']} local and "
        f"{counts['precomputed']} precomputed). The raw transcripts remain in the cache.",
        "", "| Asset | Source | Language | Segment | Window | Reason | Text |",
        "|---|---|---|---:|---:|---|---|",
    ]
    for d in dropped:
        lines.append(f"| `{d['asset']}` | {d['source']} | {d['language']} | {d['segment']} | "
                     f"{d['start']:.3f}–{d['end']:.3f} s | {', '.join(d['reasons'])} | "
                     f"{transcript_cell(d['text'])} |")
    return lines + [""]


def speech_report(result, timed):
    counts, run = result["summary"], result["asr_run"]
    lines = [
        "## Speech evidence and confidence", "",
        f"- **{counts['timed_high_confidence']} / {counts['reachable_timed_cue_instances']}** "
        f"reach {HIGH:.2f} (VAD only: {counts['vad_only_high_confidence']}). "
        f"{counts['newly_high_confidence']} now pass, and {counts['now_needs_review']} "
        "previously passing cues are now flagged.",
        f"- Timing and export run: {result['runtime_seconds']:.2f} s, with "
        f"{run['local_cache_hits']} local cache hits, {run['local_inference_clips']} local "
        f"transcriptions and {run['precomputed_clips']} precomputed clips. "
        f"Local inference used by this result totaled {run['local_clip_inference_seconds']:.2f} s "
        f"across the cached clips, of which {run['local_inference_seconds']:.2f} s ran this time.",
        "- English word ranges are selected by an ordered fuzzy match against the bundled "
        "English subtitle text. Word sequence, character similarity and token overlap "
        "contribute to the lexical score. The authored engine clock is a soft position prior.",
        "- Japanese words are recognized directly. Ordered matching uses anchored English "
        "speech duration and position, Japanese word/segment breaks and internal pause "
        "counts. FMVs use a local picture-clock prior. Audio-only clips use a relative "
        "speech clock. Both matches can skip cues and words.",
        "- Confidence is a heuristic, not a probability or confirmation of translation. "
        "It combines 30% English lexical evidence, 28% Japanese order/duration/boundaries, "
        "16% Japanese recognition quality, 14% independent energy-VAD overlap on "
        "recognized words (30:70 EU:JP with 10% off for mixed FMV audio), and 12% "
        "distinctiveness against materially different alternatives between neighboring matches. "
        "Weak, missing or ambiguous evidence, clipped speech and short displays cannot pass. "
        "Nearby uncovered speech also triggers review if it could belong to the cue.",
        f"- Word ranges get {LEAD * 1000:.0f} ms of lead and {TRAIL * 1000:.0f} ms of trail "
        "before tick rounding, splitting overlaps and clamping to media. If Japanese words "
        "cannot be matched, keep the energy-only proposal but cap its confidence. "
        "Keep dated picture-card timing on the authored picture clock. The JSON preserves "
        "old ticks and old scores under each cue's `vad_only`.",
        "- Before alignment, both local and precomputed transcripts reject stock phrases, "
        "consecutive repeats, compression ratios over 2.4, and segments with both "
        "no-speech probability over 0.6 and average log probability below −1.0.",
        "- The recognizer does not prove that the matched Japanese wording translates to "
        "the cue. Unusual dialogue edits and splits within continuous sentences can still "
        "need listening. Neither method checks runtime playback delay.",
        "", "## Remaining low-confidence cue instances", "",
        "| Asset | Message IDs (confidence) |",
        "|---|---|",
    ]
    priority = []
    for _, v in sorted(timed, key=lambda row: row[1]["asset"]):
        if "asr" not in v:
            continue
        reviews = [c for c in v["cues"] if c["review"]]
        if not reviews:
            continue
        ids = ", ".join(f"{c['message_id']} ({c['confidence']:.3f})" for c in reviews)
        lines.append(f"| `{v['asset']}` | {ids} |")
        for side, field, metric, limit in (("eu", "english_words", "lexical_score", 0.76),
                                           ("jp", "japanese_words", "recognition_quality", 0.73)):
            ids = [c["message_id"] for c in reviews if c["timing_method"] != "picture_card"
                   and (not c["asr"][field] or c["asr"][field][metric] < limit)]
            if ids:
                priority.append((len(ids), v["asr"][side]["audio"], ids))
    lines.extend(["", "## External recognition rerun", "",
                  f"[`asr_rerun_list.txt`](./asr_rerun_list.txt) contains both WAV sides "
                  f"of every affected asset ({run['rerun_clip_count']} clips). "
                  "These clips are exported as 16 kHz mono WAV.",
                  "A higher-accuracy GPU pass is worth trying first where the local pass "
                  "missed words or returned weak text. Better recognition alone will not "
                  "resolve picture cards, subtitle segmentation or dubbing order changes.",
                  "", "| Priority WAV | Low-confidence IDs with missing/weak recognition |",
                  "|---|---|"])
    for _, wav, ids in sorted(priority, key=lambda item: (-item[0], item[1])):
        lines.append(f"| `{wav}` | {md_ids(ids)} |")
    lines.extend(["", "## Uncovered Japanese speech candidates", "",
                  f"{counts['uncovered_jp_speech']} spans have more than 1.0 s of recognized word "
                  f"activity outside all final cues. {counts['suspect_uncovered_recognition']} "
                  "are marked suspect for weak recognition, poor VAD agreement or stock "
                  "sign-off text. A candidate can be part of a nearby cue, an uncaptioned "
                  "line, an exclamation or a recognition error.",
                  "", "| Asset | Window | Word activity | JP ASR text | VAD overlap | Nearby cues |",
                  "|---|---:|---:|---|---:|---|"])
    for _, v in sorted(timed, key=lambda row: row[1]["asset"]):
        for gap in v.get("uncovered_jp_speech", []):
            a, b = gap["s"]
            text = gap["text"].replace("|", "｜").replace("\n", " ")
            suspect = " (suspect)" if gap["suspect_recognition"] else ""
            lines.append(f"| `{v['asset']}` | {a:.2f}–{b:.2f} s | "
                         f"{gap['word_activity_s']:.2f} s | {text}{suspect} | "
                         f"{gap['vad_coverage']:.0%} | {md_ids(gap['nearby_cue_ids'])} |")
    return lines + [""]


def report(result, figures):
    tables, audit, counts = (result[k] for k in ("tables", "coverage", "summary"))
    variants = all_variants(tables)
    rt = [(n, v) for n, v in variants if v["status"] == "animation_clock"]
    fallback = [(n, v) for n, v in variants if v["status"] == "eu_fallback"]
    timed = [(n, v) for n, v in variants if "activity" in v and v["status"] != "shadowed"]
    lines = [
        "# Japanese subtitle timing review", "",
        f"{counts['authored_cues']} authored cues across {counts['authored_tables']} tables. "
        f"{counts['reachable_timed_cue_instances']} reachable cue/asset instances have proposals "
        "(some tables are reused by the alternate title movies).",
        "",
        f"- **{counts['high_confidence_changed']} changed** at confidence ≥ {HIGH:.2f}.",
        f"- **{counts['timed_review']} proposed cue instances** need a listening check. "
        f"{counts['timed_high_confidence_unchanged']} unchanged instances meet the threshold.",
        f"- Separately, {len(rt)} realtime scenes are excluded from retiming, "
        f"{counts['cue_instances_by_status'].get('shadowed', 0)} authored cue is shadowed, "
        f"and {len(fallback)} assets fall back to EU.",
        "",
        "## Methods and limits", "",
        "- **Measured:** archive entry sizes, PCM sample counts, decoded video frame counts, "
        "and signal energy. Activity intervals are derived by thresholding that energy; they "
        "are not speech transcriptions. Partial STR interleaves are zero-padded for decoding, "
        "then trimmed to the nominal duration from the archive byte count.",
        "- **Inferred:** correspondence between periods of activity and translated cue text, "
        "and thus the proposed edges. The confidence number is a heuristic, not a probability. "
        "Threshold and gap sensitivity, missing matches, and edge fitting can lower it.",
        "- Both media paths use a 20 ms RMS envelope with a first-difference term from "
        "stereo PCM sampled near 8 kHz. STR starts at p90 − 23 dB (clipped to −50…−27 dBFS), "
        "raised to at least p25 + 10 dB (capped at −21 dBFS) to handle tape hiss. "
        "FMV weights mid-channel energy, uses p90 − 25 dB (clipped to −43…−27 dBFS), "
        "and gates at least 7 dB above a rolling 4 s p25. Release is 4 dB below onset. "
        "Bridge gaps of 240/180 ms (STR/FMV), with minimum spans of 140/120 ms. "
        "Sensitivity uses ±3/±2 dB and ±40 ms gap variants.",
        "- Sequence alignment allows skipped activity and up to 3:1 / 1:3 matches. It uses "
        "group duration, order and relative position. EU cue edges are anchored to the "
        "matched activity, retaining limited lead/trail margin, with a low-confidence "
        "fallback where evidence is weak. Single-cue voice clips can follow the whole phrase.",
        "- For multi-cue tapes and events, the EU cue clock can precede playback. A "
        "0–1.5 s EU trigger lead is inferred only when it improves activity overlap for "
        "several cues. VAD-only proposals with this lead are capped below high confidence. Proposed JP ticks "
        "are measured from the media origin; they do not add a guessed playback delay.",
        "- VAD-only FMV alignment has a local picture-clock prior and a 0.72 confidence ceiling "
        "when the PCM differs. Music and effects can dominate the energy proxy. "
        "Identical audio keeps EU windows where the media limit allows.",
        "- STR uses nominal 60 Hz game time divided by the selector's divisor, not a "
        "measured Vita playback trace. Queue/fade delays, battle pitch, pause, skip and loop "
        "behavior are not modeled. FMV uses decoded pictures at 30000/1001 fps, from the "
        "movie-relative origin, not 60 fps. It is bounded by both audio and the picture track. "
        "Localized MOVIE5 staff credits stay EU and have no existing cue table.",
        "- These windows apply only when the actual asset comes from the Japanese pack. "
        "An undub toggle alone is not a sufficient selector. None of the proposals establishes "
        "translation splits or Vita on-screen sync.",
        "",
    ]
    if "asr_run" in result:
        lines.extend(speech_report(result, timed))
        lines.extend(hallucination_report(result["asr_run"]["dropped_segments"]))
        if result["asr_run"]["compared_previous_run"]:
            lines.extend(comparison_report(timed))
    lines.extend([
        "## Largest proposed corrections", "",
        "| Table | Asset | ID | Start change | End change | Confidence |",
        "|---|---|---:|---:|---:|---:|",
    ])
    top = sorted(((c["max_shift_s"], name, v, c) for name, v in timed for c in v["cues"]),
                 key=lambda row: (-row[0], row[1], row[3]["message_id"]))
    for shift, name, v, c in top[:12]:
        if shift == 0:
            break
        rate = float(Fraction(v["clock"]["ticks_per_second"]))
        din = (c["jp_in"] - c["eu_in"]) / rate
        dout = (c["jp_out"] - c["eu_out"]) / rate
        lines.append(f"| `{name}` | `{Path(v['asset']).name}` | {c['message_id']} "
                     f"| {din:+.2f} s | {dout:+.2f} s | {c['confidence']:.2f} |")
    lines.extend(["", "## Timed asset risk list", "",
                  "Sorted by review fraction, then segment-count mismatch and largest edge shift.",
                  "", "| Table | Asset | Review / cues | Min conf. | VAD spans EU→JP | Max shift |",
                  "|---|---|---:|---:|---:|---:|"])
    risk = []
    for name, v in timed:
        cues = v["cues"]
        reviews = sum(c["review"] for c in cues)
        a = len(v["activity"]["eu_segments_s"])
        b = len(v["activity"]["jp_segments_s"])
        shift = max(c["max_shift_s"] for c in cues)
        row = (f"| `{name}` | `{Path(v['asset']).name}` | {reviews}/{len(cues)} | "
               f"{min(c['confidence'] for c in cues):.2f} | {a}→{b} | {shift:.2f} s |")
        risk.append((-reviews / len(cues), -abs(a - b), -shift, row))
    lines.extend(row for _, _, _, row in sorted(risk))

    lines.extend(["", "## Animation-clock scenes not retimed", "",
                  "| Scene key | Table | Voice stream | EU bytes | JP bytes | Changed length |",
                  "|---:|---|---|---:|---:|---|"])
    for name, v in sorted(rt, key=lambda row: row[1]["selectors"][0]["key"]):
        sizes = v["voice_size"]
        flag = "yes" if sizes["changed"] else ("no" if sizes["changed"] is False else "not swapped")
        lines.append(f"| {v['selectors'][0]['key']} | `{name}` | `{Path(v['asset']).name}` "
                     f"| {sizes['eu_bytes']} | {sizes['jp_bytes'] or '—'} | {flag} |")
    if fallback:
        lines.extend(["", "## Missing Japanese media (EU fallback)", ""])
        lines.extend(f"- `{name}` uses EU `{v['asset']}`." for name, v in fallback)

    lines.extend(["", "## Category-53 coverage", "",
                  f"{len(audit['compiled_ids'])} compiled IDs, "
                  f"{len(audit['reachable_ids'])} reachable through first-match selectors.", "",
                  "| Language / source | Entries | Blank IDs | Identical text ID groups | "
                  "Shadowed IDs present | Unreferenced IDs |",
                  "|---|---:|---|---|---|---|"])
    for language, banks in audit["languages"].items():
        for label, bank in banks.items():
            groups = " / ".join(md_ids(group) for group in bank["identical_nonblank_id_groups"]) or "—"
            lines.append(f"| {language} / {label} | {bank['entries']} | {md_ids(bank['blank_ids'])} "
                         f"| {groups} | {md_ids(bank['shadowed_ids'])} "
                         f"| {md_ids(bank['unreferenced_ids'])} |")
    lines.extend(["", "Identical text groups are exact nonblank byte or PO-value matches, "
                  "not necessarily duplicate playback or a fault. "
                  "Retail English placeholders are not dialogue. "
                  "See the JSON audit for missing and placeholder IDs and duplicate PO keys.", ""])
    for c in audit["selector_collisions"]:
        suffix = (" (same table, no lost ID)" if c["winning_table"] == c["later_table"]
                  else " (later cue is unreachable)")
        lines.append(f"- File {c['key']} picks {md_ids(c['winning_ids'])} before "
                     f"{md_ids(c['later_ids'])}{suffix}.")
    lines.extend([
        "- Spanish 229 is blank in a reachable ghost cue. ID 91 is unreferenced; "
        "201 is blank in Spanish and Italian, and the adjacent line already carries its meaning. "
        "205 has no visible line in the bundled English PO or the four retail translations. "
        "Keep text repair separate from this timing pass.",
        "",
        "## Waveform review", "",
        "The plots show the stereo peak envelope, energy activity and EU/JP cue lanes "
        "on a shared seconds axis. Purple lanes show recognition segments when present. "
        "Message IDs label the cue blocks. Orange JP blocks remain below threshold.",
        "",
    ])
    for name in sorted(figures):
        eu, jp, _, _, v = figures[name]
        a = len(v["activity"]["eu_segments_s"])
        b = len(v["activity"]["jp_segments_s"])
        detail = (f"EU {eu.measurement['audio_duration_s']:.2f} s and JP "
                  f"{jp.measurement['audio_duration_s']:.2f} s of audio, {a}→{b} activity spans")
        if v["kind"] == "fmv":
            detail += (f", {eu.measurement['decoded_video_frames']}→"
                       f"{jp.measurement['decoded_video_frames']} decoded pictures")
        lines.append(f"- {detail}. [{name}](./{FIGURES[name]})")
    partial = [(Path(v["asset"]).name, side, v[side]["declared_pcm_tail_missing_bytes"])
               for _, v in timed if v["kind"] == "fmv" for side in ("eu", "jp")
               if v[side]["declared_pcm_tail_missing_bytes"]]
    if partial:
        lines.extend(["", "Sub-interleave PCM tail shortfalls in the source files were recorded "
                      "and the incomplete stereo block was omitted, as in playback."])
        for asset, side, n in partial:
            lines.append(f"- `{asset}` ({side.upper()}): {n} bytes below its declared PCM size.")
    return "\n".join(lines) + "\n"


def checked_output(path):
    path = path.resolve()
    checkout = inside_git_checkout(path)
    require(checkout is None, f"Refusing output inside Git checkout: {path}")
    return path


def write_atomic(path, data):
    path = checked_output(path)
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix=f".{path.name}.", delete=False) as file:
        tmp = Path(file.name)
    try:
        tmp.write_bytes(data)
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)


def main(argv=None):
    start = time.monotonic()
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--eu-dir", required=True, type=Path, help="Extracted EU game folder")
    parser.add_argument("--jp-dir", type=Path, help="Slim Japanese undub folder")
    parser.add_argument("--out-dir", type=Path, help="Output folder outside all Git checkouts")
    parser.add_argument("--engine-root", type=Path,
                        default=Path(__file__).resolve().parents[1] / "engine/MikuPan",
                        help="MikuPan source root (default: this repository's engine submodule)")
    parser.add_argument("--ffprobe", default="ffprobe", help="FFprobe executable")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg executable for ASR audio export")
    parser.add_argument("--asr-model", type=Path, help="Local speech recognition model directory")
    parser.add_argument("--asr-cache-dir", type=Path, help="Prefer precomputed JSON matching the WAV basenames")
    parser.add_argument("--compare-to", type=Path,
                        help="Compare to prior jp_timing.json and select from filtered local/precomputed "
                             "proposals (requires --asr-model and --asr-cache-dir)")
    parser.add_argument("--audit", action="store_true", help="Read-only category-53 audit, JSON to stdout")
    args = parser.parse_args(argv)
    if args.audit:
        if args.out_dir or args.asr_model or args.asr_cache_dir or args.compare_to:
            parser.error("--audit writes to stdout only; do not pass output or ASR options")
    elif not args.jp_dir or not args.out_dir:
        parser.error("--jp-dir and --out-dir are required to generate timing")
    if args.compare_to and not (args.asr_model and args.asr_cache_dir):
        parser.error("--compare-to requires --asr-model and --asr-cache-dir")
    try:
        previous = json.loads(args.compare_to.read_text(encoding="utf-8")) if args.compare_to else None
        speech = None
        if not args.audit:
            output = checked_output(args.out_dir)
            for input_dir in (args.eu_dir, args.jp_dir):
                require(input_dir.resolve() not in (output, *output.parents),
                        "Refusing output inside a game input folder")
            asr_enabled = bool(args.asr_model or args.asr_cache_dir)
            extra = ("asr_rerun_list.txt",) if asr_enabled else ()
            for name in ("jp_timing.json", "REPORT.md", *FIGURES.values(), *extra):
                path = checked_output(output / name)
                require(path.parent == output and not (output / name).is_symlink(),
                        f"Refusing redirected output: {output / name}")
            require(shutil.which(args.ffprobe), "ffprobe is required for decoded video frame counts")
            output.mkdir(parents=True, exist_ok=True)
            if asr_enabled:
                require(shutil.which(args.ffmpeg), "ffmpeg is required for ASR audio export")
                if args.asr_cache_dir:
                    require(args.asr_cache_dir.is_dir(), "--asr-cache-dir must exist")
                for folder in ("asr", "audio"):
                    child = output / folder
                    require(checked_output(child).parent == output and not child.is_symlink(),
                            f"Refusing redirected ASR directory: {child}")
                    child.mkdir(exist_ok=True)
                speech = SpeechCache(output / "asr", args.asr_model, args.ffmpeg, write_atomic,
                                     audio=output / "audio", precomputed=args.asr_cache_dir,
                                     compare_local=previous is not None)

        tables, selectors, by_name, jp_count, swaps = read_tables(args.engine_root)
        with ExitStack() as stack:
            eu = Archive(args.eu_dir, len(by_name), stack)
            audit = coverage(args.engine_root, eu, by_name, tables, selectors)
            if args.audit:
                print(json.dumps(audit, indent=2))
                return 0
            jp = Archive(args.jp_dir, jp_count, stack)
            texts = english_po(args.engine_root / "resources/text/english_subtitles.po")[0] if speech else None
            fitted, figures = analyze_tables(tables, selectors, eu, jp, swaps, args, speech, texts)
        if previous is not None:
            compare_previous(fitted, previous)
        result = {"schema_version": 2 if speech else 1, "high_confidence_threshold": HIGH,
                  "summary": stats(fitted), "tables": fitted, "coverage": audit}
        if speech:
            rerun = sorted({data["audio"] for _, v in all_variants(fitted)
                            if v["status"] in {"proposal", "unchanged_audio"}
                            and any(c["review"] for c in v["cues"])
                            for data in v["asr"].values()})
            write_atomic(output / "asr_rerun_list.txt", "".join(f"{p}\n" for p in rerun).encode())
            result["asr_run"] = {"local_inference_clips": speech.runs, "local_cache_hits": speech.hits,
                                 "precomputed_clips": speech.external_hits,
                                 "local_inference_seconds": round(speech.inference_seconds, 2),
                                 "local_clip_inference_seconds": round(sum(speech.local_clip_seconds.values()), 2),
                                 "rerun_clip_count": len(rerun),
                                 "compared_previous_run": previous is not None,
                                 "dropped_segments": [d for _, d in sorted(speech.dropped.items())]}
        for name, figure in figures.items():
            write_atomic(output / FIGURES[name], plot(figure))
        result["runtime_seconds"] = round(time.monotonic() - start, 2)
        write_atomic(output / "jp_timing.json", (json.dumps(result, ensure_ascii=False, indent=2) + "\n").encode())
        write_atomic(output / "REPORT.md", report(result, figures).encode())
        print(json.dumps(result["summary"], indent=2))
        return 0
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        detail = getattr(error, "stderr", None)
        if isinstance(detail, bytes):
            detail = detail.decode(errors="replace").strip()
        print(f"Error: {error}" + (f"\n{detail}" if detail else ""), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
