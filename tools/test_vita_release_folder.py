#!/usr/bin/env python3
"""Check the staged EU updater asset, including negative release cases."""
# SPDX-License-Identifier: AGPL-3.0-only
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from audit_vita_release import EU_ASSET, release_vpk


def run(root, folder, *options, expected=0, message=None):
    command = [sys.executable, "-B", str(Path(__file__).with_name("audit_vita_release.py")),
               "--root", str(root), "--release-dir", str(folder), *options]
    result = subprocess.run(command, encoding="utf-8", capture_output=True)
    if result.returncode != expected:
        raise AssertionError((result.returncode, result.stderr, result.stdout[-800:]))
    if expected == 2:
        if message not in result.stderr:
            raise AssertionError(result.stderr)
        return
    package = json.loads(result.stdout)["packages"]["EU"]
    if expected == 1 and not any(message in error for error in package["errors"]):
        raise AssertionError(package["errors"])
    return package


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path("."))
    parser.add_argument("release", type=Path, help="directory with the final EU 01.21 VPK")
    parser.add_argument("reader_only", type=Path, help="EU 01.21 test VPK built without the installer")
    parser.add_argument("--after", type=Path, help="optional EU 01.24 test VPK without the installer")
    args = parser.parse_args()
    shipped = run(args.root, args.release)
    assert shipped["embedded_japanese_text"] and not shipped["private_qa"]
    with tempfile.TemporaryDirectory() as td:
        folder = Path(td)
        target = folder / EU_ASSET
        run(args.root, folder, expected=2, message="exactly one VPK")
        wrong = folder / "test.vpk"
        wrong.write_bytes(b"test")
        run(args.root, folder, expected=2, message=EU_ASSET)
        wrong.unlink()
        shutil.copyfile(release_vpk(args.release), target)
        extra = folder / "old" / "test.VPK"
        extra.parent.mkdir()
        extra.write_bytes(b"test")
        run(args.root, folder, expected=2, message="exactly one VPK")
        extra.unlink()
        run(args.root, folder, "--private-qa", expected=2, message="standalone EU release")
        run(args.root, folder, "--update-list", str(extra), expected=2, message="standalone EU release")
        assert not extra.exists()
        run(args.root, folder, "--version", "01.24", expected=1, message="unexpected embedded")
        shutil.copyfile(args.reader_only, target)
        missing = run(args.root, folder, expected=1, message="expected exactly one verified")
        assert missing["errors"] == ["expected exactly one verified Japanese text payload"]
        if args.after:
            shutil.copyfile(args.after, target)
            final = run(args.root, folder, "--version", "01.24")
            assert not final["embedded_japanese_text"] and not final["private_qa"]
    print("Single EU release VPK, installer policy and rejection cases passed")


if __name__ == "__main__":
    main()
