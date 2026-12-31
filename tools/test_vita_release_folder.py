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
import zipfile

from audit_vita_release import (
    CHINESE_TEXT_INSTALLER_VERSIONS,
    EU_ASSET,
    EU_VERSION,
    TEXT_INSTALLER_VERSIONS,
    release_vpk,
)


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
    parser.add_argument("release", type=Path,
                        help=f"directory with the final EU {EU_VERSION} VPK")
    parser.add_argument("--transition", type=Path,
                        help="optional EU 01.21–01.23 VPK with embedded Japanese text installer")
    args = parser.parse_args()
    expect_embedded = EU_VERSION in TEXT_INSTALLER_VERSIONS
    expect_chinese = EU_VERSION in CHINESE_TEXT_INSTALLER_VERSIONS
    shipped = run(args.root, args.release)
    assert bool(shipped["embedded_japanese_text"]) is expect_embedded
    assert bool(shipped["embedded_chinese_text"]) is expect_chinese
    assert not shipped["private_qa"]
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
        kit = folder / "VitaDataKit-EU.zip"
        with zipfile.ZipFile(kit, "w") as archive:
            archive.writestr("VitaDataKit/prepare_data.py", "prepare")
        run(args.root, folder, expected=2, message="COMPACT.md")
        with zipfile.ZipFile(kit, "a") as archive:
            source = Path(__file__).with_name("vita_data")
            for file in [source / "COMPACT.md", *source.glob("compact*.py")]:
                archive.write(file, "VitaDataKit/" + file.name)
        run(args.root, folder)
        kit.unlink()
        if expect_embedded:
            run(args.root, folder, "--version", "02.00", expected=1, message="unexpected embedded")
        else:
            run(args.root, folder, "--version", "01.21", expected=1,
                message="expected exactly one verified")
        if expect_chinese:
            run(args.root, folder, "--version", "02.31", expected=1, message="unexpected embedded Chinese")
        else:
            run(args.root, folder, "--version", "02.30", expected=1,
                message="expected exactly one verified Chinese")
        if args.transition:
            shutil.copyfile(args.transition, target)
            run(args.root, folder, expected=1, message="unexpected embedded")
            old = run(args.root, folder, "--version", "01.21")
            assert old["embedded_japanese_text"] and not old["private_qa"]
    print("Single EU release VPK, installer policy and rejection cases passed")


if __name__ == "__main__":
    main()
