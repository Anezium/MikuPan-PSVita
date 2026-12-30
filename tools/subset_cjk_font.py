#!/usr/bin/env python3
"""Subset a CJK TrueType font to the glyphs required by resources/lang/zh-Hans.po.

Preserves SIL OFL name-table metadata while shrinking the bundled fallback font
from ~24 MB down to a few hundred kilobytes suitable for the PS Vita VPK.
"""

import argparse
from pathlib import Path
import sys


def collect_codepoints(po_path: Path) -> set[int]:
    text = po_path.read_text(encoding="utf-8")
    cps = set(range(0x20, 0x7F))  # Basic ASCII fallback
    # Common punctuation & symbols used in Chinese UI formatting
    for ch in "—–…·•×÷°±·「」『』【】《》〈〉（）“”‘’，。、；：！？～￥%‰":
        cps.add(ord(ch))
    for ch in text:
        code = ord(ch)
        if code >= 0x80:
            cps.add(code)
    return cps


def subset_font(source: Path, po_path: Path, output: Path) -> tuple[int, int]:
    from fontTools import subset as ft_subset

    cps = collect_codepoints(po_path)
    options = ft_subset.Options()
    options.name_IDs = ["*"]  # Retain copyright, family, license & OFL notice
    options.name_legacy = True
    options.name_languages = ["*"]
    options.layout_features = ["*"]
    options.hinting = False
    options.glyph_names = False
    options.notdef_outline = True
    options.recommended_glyphs = True

    font = ft_subset.load_font(str(source), options)
    subsetter = ft_subset.Subsetter(options=options)
    subsetter.populate(unicodes=sorted(cps))
    subsetter.subset(font)
    output.parent.mkdir(parents=True, exist_ok=True)
    ft_subset.save_font(font, str(output), options)
    font.close()
    return len(cps), output.stat().st_size


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Full LXGWWenKai-Medium.ttf font file")
    parser.add_argument("--po", type=Path, default=Path("resources/lang/zh-Hans.po"))
    parser.add_argument("--out", type=Path, default=Path("resources/fonts/LXGWWenKai-Medium-Subset.ttf"))
    args = parser.parse_args()
    count, size = subset_font(args.source, args.po, args.out)
    print(f"Wrote {args.out} ({size:,} bytes, {count} target codepoints)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
