#!/usr/bin/env python3
"""Generate the temporary, private EU installer payload outside the checkout."""
# SPDX-License-Identifier: AGPL-3.0-only
import argparse
import hashlib
from pathlib import Path
import zlib

SIZE = 662118
DIGEST = "7a1b5019506622da4406a068dc920dc69a9e304d3b843d490149dd5921fa10ad"
MARKER = b"PZ-JAPANESE-BOOTSTRAP-V2\0"


def verified(data):
    return len(data) == SIZE and hashlib.sha256(data).hexdigest() == DIGEST


def generate(source, output):
    if any((p / ".git").exists() for p in output.resolve().parents):
        raise ValueError("Use a private build directory outside Git.")
    if not source.is_file() or source.stat().st_size != SIZE:
        raise ValueError("Expected the JapaneseText.bin produced by make_japanese_text.py.")
    data = source.read_bytes()
    if not verified(data):
        raise ValueError("JapaneseText.bin failed verification.")
    payload = MARKER + zlib.compress(data, level=9)
    rows = ["// Private generated payload. Never ship this file with the sources.",
            f"constexpr unsigned kJapaneseSeedOffset = {len(MARKER)};",
            "constexpr unsigned char kJapaneseSeed[] = {"]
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
