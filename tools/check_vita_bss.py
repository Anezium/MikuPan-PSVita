#!/usr/bin/env python3
"""Check the linked Vita ELF before creating the SELF or VPK."""

import argparse
import subprocess


MAX_BSS_BYTES = 46_661_632  # 44.5 MiB


def parse_sections(size_bin, path):
    output = subprocess.check_output([size_bin, "-A", "-d", str(path)], text=True)
    sections = {}
    for line in output.splitlines():
        fields = line.split()
        if len(fields) >= 3 and fields[1].isdigit():
            if fields[0] == ".bss" and ".bss" in sections:
                raise ValueError(f"{path}: ambiguous .bss size")
            sections[fields[0]] = int(fields[1])
    if ".bss" not in sections:
        raise ValueError(f"{path}: missing or unreadable .bss section")
    return sections


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--size", default="arm-vita-eabi-size")
    parser.add_argument("elf")
    args = parser.parse_args()
    try:
        bss = parse_sections(args.size, args.elf)[".bss"]
    except (OSError, subprocess.CalledProcessError, ValueError) as error:
        raise SystemExit(f"[link] Cannot measure .bss: {error}") from error
    margin = MAX_BSS_BYTES - bss
    if margin < 0:
        raise SystemExit(f"[link] .bss {bss} > {MAX_BSS_BYTES} bytes (44.5 MiB). "
                         f"Reduce static storage by at least {-margin} B.")
    print(f"[link] .bss {bss} / {MAX_BSS_BYTES} bytes, {margin} bytes free")


if __name__ == "__main__":
    main()
