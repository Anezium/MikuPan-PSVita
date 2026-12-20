#!/usr/bin/env python3
"""Exercise the actual feed, ZIP validation and transaction code on disposable files."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import struct
import subprocess
import tempfile
import warnings
import zipfile

from audit_vita_release import allowed, parse_sfo

ROOT = Path(__file__).resolve().parents[1]
ASSET = "Project-Zero-EU-25th.vpk"
SFO = "sce_sys/param.sfo"
API = "https://github.com/Anezium/MikuPan-PSVita/releases/download"


def compile_test(directory, sanitize):
    out = directory / "check"
    flags = os.getenv("UPDATER_TEST_FLAGS")
    if not flags:
        flags = subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "jsoncpp", "libzip", "libcurl", "libavutil", "zlib"], text=True)
    update = ROOT / "vita/update"
    command = [os.getenv("CXX", "c++"), "-std=c++20", "-g", "-O1", "-I", directory, "-I", update,
               "-Wall", "-Wextra", ROOT / "tools/test_vita_updater.cpp", update / "github.cpp",
               update / "package.cpp", *shlex.split(flags), "-o", out]
    if sanitize:
        command += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    subprocess.run(command, check=True)
    return out


def metadata(version, title="PZEROEU01"):
    keys = b"TITLE_ID\0APP_VER\0"
    values = title.encode() + b"\0" + version.encode() + b"\0"
    return (struct.pack("<4sIIII", b"\0PSF", 0x101, 52, 52 + len(keys), 2)
            + struct.pack("<HHIII", 0, 0x204, 10, 10, 0)
            + struct.pack("<HHIII", 9, 0x204, 6, 6, 10) + keys + values)


def fake_files(version):
    payload = {name: b"mock:" + name.encode() for name in sorted(allowed())}
    payload[SFO] = metadata(version)
    header = bytearray(512)
    header[:4] = b"SCE\0"
    struct.pack_into("<Q", header, 64, 128)
    header[128:134] = b"\x7fELF\x01\x01"
    struct.pack_into("<H", header, 146, 40)
    payload["eboot.bin"] = bytes(header) + version.encode()
    payload["resources/lang/fr.po"] += version.encode()
    return payload


def inventory(path):
    return {f.relative_to(path).as_posix(): f.read_bytes() for f in path.rglob("*") if f.is_file()}


def read_vpk(path):
    if not 1024 <= path.stat().st_size <= 32 * 1024 * 1024:
        raise ValueError(f"Unexpected download size for {path}")
    with zipfile.ZipFile(path) as archive:
        names = archive.namelist()
        if (len(names) > 512 or len(set(n.lower() for n in names)) != len(names)
                or any(not n or n.startswith("/") or "\\" in n or ":" in n
                       or any(p in ("", ".", "..") for p in n.split("/")) for n in names)
                or sum(entry.file_size for entry in archive.infolist()) > 64 * 1024 * 1024):
            raise ValueError(f"Invalid EU VPK inventory for {path}")
        files = {name: archive.read(name) for name in names}
    sfo = parse_sfo(files[SFO])
    if sfo.get("TITLE_ID") != "PZEROEU01" or not re.fullmatch(r"[0-9]{2}\.[0-9]{2}", sfo["APP_VER"]):
        raise ValueError(f"Unexpected title or version in {path}")
    return int(sfo["APP_VER"].replace(".", "")), files


def exercise_upgrade(work, test, current, candidate):
    """Run the same transaction on release packages without publishing either one."""
    installed, old = read_vpk(current)
    available, new = read_vpk(candidate)
    if available <= installed or new["eboot.bin"] == old["eboot.bin"]:
        raise ValueError("The candidate needs a higher APP_VER and a new executable")
    old["sce_sys/package/head.bin"] = b"system-owned"
    app = work / "app"
    for name, data in old.items():
        dest = app / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    tag = f"v{available // 100}.{available // 10 % 10}.{available % 10}-beta"
    asset = dict(name=ASSET, state="uploaded", size=candidate.stat().st_size,
                 digest="sha256:" + hashlib.sha256(candidate.read_bytes()).hexdigest(),
                 browser_download_url=f"{API}/{tag}/{ASSET}")
    feed = [dict(tag_name=tag, prerelease=True, draft=False, assets=[asset])]
    (work / "feed").write_text(json.dumps(feed), encoding="utf-8")
    # A user may update past all the builds containing the optional installer.
    # Neither a rollback nor an upgrade owns the installed text or preferences.
    user = work / "data/MikuPan"
    user.mkdir(parents=True)
    (user / "JapaneseText.bin").write_bytes(b"existing player pack")
    (user / "mikupan.ini").write_bytes(b"[gameplay]\njapanese_text=1\n")
    (user / "config").mkdir()
    (user / "config/livearea-pzeroeu01.status").write_bytes(b"vpk " + b"a" * 64)
    before = inventory(user)
    # Each changed file is backed up and then placed. Fail the very last move.
    moves = sum(1 if name not in old else 2 * (old[name] != data) for name, data in new.items())
    for mode, fail_at, expected in [("rollback", moves, old), ("success", 0, {**old, **new})]:
        subprocess.run([test, candidate.resolve(), "feed", mode, str(fail_at), str(installed),
                        str(available)], cwd=work, check=True)
        assert not (work / "scratch").exists()
        assert inventory(app) == expected
        assert inventory(user) == before
        print(f"PASS {mode}, {len(expected)} files including preserved package/head.bin")


def exercise(work, test):
    old, new = fake_files("01.01"), fake_files("01.02")
    old["sce_sys/package/head.bin"] = b"system-owned"
    old["other.bin"] = b"user file"
    absent = "shaders/untex_v.gxp"
    del old[absent]
    for name, data in old.items():
        dest = work / "app" / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    sentinel = work / "data/MikuPan/undub/save"
    sentinel.parent.mkdir(parents=True)
    sentinel.write_bytes(b"untouched")
    text_pack = work / "data/MikuPan/JapaneseText.bin"
    text_pack.write_bytes(b"keep Japanese text")
    vpk = work / ASSET

    def package(payload, link=None, duplicate=False):
        with zipfile.ZipFile(vpk, "w", zipfile.ZIP_DEFLATED) as out:
            for name, contents in payload.items():
                info = zipfile.ZipInfo(name)
                if name == link:
                    info.external_attr = 0o120777 << 16
                out.writestr(info, contents, compress_type=zipfile.ZIP_DEFLATED)
            if duplicate:
                with warnings.catch_warnings():
                    warnings.simplefilter("ignore", UserWarning)
                    out.writestr("eboot.bin", b"duplicate")

    def row(tag="v1.0.2-beta", body=None, prerelease=True, **asset):
        fields = dict(name=ASSET, size=vpk.stat().st_size, state="uploaded",
                      digest="sha256:" + hashlib.sha256(vpk.read_bytes()).hexdigest(),
                      browser_download_url=f"{API}/{tag}/{ASSET}")
        fields.update(asset)
        entry = dict(tag_name=tag, prerelease=prerelease, draft=False, assets=[fields])
        if body is not None:
            entry["body"] = body
        return entry

    checks = 0

    def run(mode, feed=None, expected=102, fail_at=0):
        nonlocal checks
        if feed is None:
            feed = [row()]
        (work / "feed").write_text(feed if isinstance(feed, str) else json.dumps(feed), encoding="utf-8")
        args = [test, ASSET, "feed", mode, str(fail_at), "101", str(expected)]
        subprocess.run(args, cwd=work, check=True, stdout=subprocess.PIPE)
        assert sentinel.read_bytes() == b"untouched"
        assert text_pack.read_bytes() == b"keep Japanese text"
        assert not (work / "outside").exists()
        if mode not in {"success", "broken-rollback"}:
            assert inventory(work / "app") == old, (mode, fail_at)
        if mode not in {"storage", "broken-rollback"}:
            assert not (work / "scratch").exists()
        checks += 1

    package(new)
    run("feed", [row("v1.00-beta"), row("v1.09"),
                 row("v1.1.0", body="## What's New\n- Fixed mirror performance\n- Fixed 1-5 FPS VRAM leak\n"),
                 row("v1.0.2-beta")], 110)
    run("feed", [row("v1.02", body="")])
    run("feed", [row("v1.9.9-beta"), row("v2.0.0", prerelease=False)], 200)
    run("feed", [row("v2.00", prerelease=False)], 200)
    run("feed", [row("v2.0", prerelease=False)], 0)
    for bad in ["{", "[] trailing", "[]" + " " * 524288, "{}", [], [None], [row("v1.0.1")],
                [row("v1.00-beta")], [dict(row(), draft=True)], [row("v1.2.3-rc")],
                [row(digest=None)], [row(digest="sha256:" + "g" * 64)], [row(size=-1)],
                [row(size=33 * 1024 * 1024)], [row(name="data.zip")], [row(state="new")],
                [row(browser_download_url="https://github.com.example.com/elsewhere")],
                [dict(row(), assets=row()["assets"] * 2)]]:
        run("feed", bad, 0)
    run("hash", [row(digest="sha256:" + "0" * 64)])
    for mode in ("truncate", "offline", "cancel", "busy"):
        run(mode)
    (work / "scratch").mkdir()
    (work / "scratch/old").write_bytes(b"do not delete")
    run("storage")
    assert (work / "scratch/old").read_bytes() == b"do not delete"
    (work / "scratch/old").unlink()
    (work / "scratch").rmdir()

    # Each possible failure before/during the last eboot swap must undo every earlier move.
    for index in range(1, 8):
        run("rollback", fail_at=index)
    for bad in [metadata("01.03"), metadata("01.02", "WRONG0001"), b"\0PSF" + b"\xff" * 50,
                metadata("01.02")[:-1]]:
        package({**new, SFO: bad})
        run("invalid")
    for bad in [b"bad executable", old["eboot.bin"]]:
        package({**new, "eboot.bin": bad})
        run("invalid")
    for name in ("../outside", "ux0:data/evil", "shaders\\bad.gxp", "sce_sys/package/head.bin",
                 "shaders/bad.txt", "evil.bin", "shaders/sub/nested.gxp", "shaders/UNTEX_v.gxp",
                 "/resources/file", "resources//file", "resources/../outside", "resources/./file",
                 "resources/file/", "resources/missing/file", "resources/file\x7f", "resources/é",
                 "resources/" + "a" * 220, "sce_sys/livearea/contents/sub/x.png",
                 "sce_sys/livearea/contents/x.bin", "resources/file."):
        package({**new, name: b"bad"})
        run("invalid")
    for required in ("eboot.bin", SFO):
        package({k: v for k, v in new.items() if k != required})
        run("invalid")
    package({**new, "resources/empty": b""})
    run("invalid")
    package({**new, **{f"resources/extra{i}": b"x" for i in range(513 - len(new))}})
    run("invalid")
    link = work / "app/resources/link"
    link.symlink_to(work / "data", target_is_directory=True)
    package({**new, "resources/link/outside": b"escape"})
    run("invalid")
    assert not (work / "data/outside").exists()
    link.unlink()
    package(new, link=absent)
    run("invalid")
    package(new, duplicate=True)
    run("invalid")

    # Omitted optional files stay installed. Each extra file costs one rename.
    future = {**new, "shaders/future_extra_f.gxp": b"shader", "resources/lang/pt.po": b"text",
              "resources/rml/future.rml": b"markup", "sce_sys/livearea/contents/extra.png": b"icon"}
    del future["resources/lang/de.po"]
    package(future)
    future_moves = sum(1 if name not in old else 2 * (old[name] != data)
                       for name, data in future.items())
    for index in range(1, future_moves + 1):
        run("rollback", fail_at=index)
    run("success")
    assert inventory(work / "app") == {**old, **future}
    for name in future.keys() - old.keys():
        (work / "app" / name).unlink()
    for name in old:
        (work / "app" / name).write_bytes(old[name])

    package(new)
    run("success")
    assert inventory(work / "app") == {**old, **new}

    for name in old:
        (work / "app" / name).write_bytes(old[name])
    (work / "app" / absent).unlink()
    # Exercise selection, SFO validation, rollback and installation for a
    # stable major release without changing the shipped version metadata.
    stable = fake_files("02.00")
    package(stable)
    feed = [row("v2.0.0", prerelease=False)]
    run("rollback", feed, 200, fail_at=7)
    run("success", feed, 200)
    assert inventory(work / "app") == {**old, **stable}
    for name in old:
        (work / "app" / name).write_bytes(old[name])
    (work / "app" / absent).unlink()
    package(new)
    run("broken-rollback", fail_at=7)
    assert any(p.read_bytes() == old["eboot.bin"] for p in (work / "scratch").glob("old-*"))
    print(f"PASS {checks} updater cases, including rollback at every move and retained recovery files")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--live", action="store_true", help="also read public GitHub release metadata")
    parser.add_argument("--upgrade", type=Path, nargs=2, metavar=("CURRENT", "CANDIDATE"),
                        help="also test rollback and installation between two complete EU VPKs offline")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        test = compile_test(work, args.sanitize)
        exercise(work, test)
        if args.upgrade:
            exercise_upgrade(work / "upgrade", test, *args.upgrade)
        if args.live:
            subprocess.run([test, "--live"], cwd=work, check=True)


if __name__ == "__main__":
    main()
