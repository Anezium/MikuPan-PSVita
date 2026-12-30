#!/usr/bin/env python3
"""Generate the temporary EU Chinese text installer payload outside the checkout."""
# SPDX-License-Identifier: AGPL-3.0-only
import argparse
import hashlib
from pathlib import Path
import zlib

SIZE = 642943
DIGEST = "360d63ebf77a0c3d90cb6e96005db7f90bea3e68f83f399710cc37dfdc47839c"
MARKER = b"PZ-CHINESE-BOOTSTRAP-V1\0"


def verified(data):
    return len(data) == SIZE and hashlib.sha256(data).hexdigest() == DIGEST


def generate(source, output):
    if any((p / ".git").exists() for p in output.resolve().parents):
        raise ValueError("Use a private build directory outside Git.")
    if not source.is_file() or source.stat().st_size != SIZE:
        raise ValueError("Expected the ChineseText.bin produced by make_chinese_text.py.")
    data = source.read_bytes()
    if not verified(data):
        raise ValueError("ChineseText.bin failed verification.")
    payload = MARKER + zlib.compress(data, level=9)
    rows = ["// Private generated payload. Never ship this file with the sources.",
            f"constexpr unsigned kChineseSeedOffset = {len(MARKER)};",
            "constexpr unsigned char kChineseSeed[] = {"]
    for i in range(0, len(payload), 24):
        rows.append("    " + ",".join(map(str, payload[i:i + 24])) + ",")
    rows.append("};\n")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("\n".join(rows), encoding="ascii", newline="\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        generate(args.source, args.output)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
