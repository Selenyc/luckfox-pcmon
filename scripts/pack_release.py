#!/usr/bin/env python3
"""Build the release archives from the checked-out sources and a prebuilt board binary."""

import argparse
import hashlib
import io
from pathlib import Path
import re
import tarfile
from tempfile import TemporaryDirectory
import zipfile


ROOT = Path(__file__).resolve().parent.parent
VERSION_PATTERN = r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)"
DOCUMENTS = ("LICENSE", "README.md", "README.zh-CN.md", "CHANGELOG.md")
BOARD_SCRIPTS = ("scripts/S99pcmon", "scripts/S99overlay")
PC_RUNTIME = (
    "pc/afterburner.py",
    "pc/install_autostart.ps1",
    "pc/protocol.py",
    "pc/requirements.txt",
    "pc/run_hidden.py",
    "pc/sender.py",
)


def check_version(tag):
    version_file = (ROOT / "VERSION").read_text(encoding="utf-8")
    version = version_file.removesuffix("\n")
    if not re.fullmatch(VERSION_PATTERN, version):
        raise ValueError("VERSION must contain a release version X.Y.Z without leading zeros")
    if tag != f"v{version}":
        raise ValueError(f"tag must be exactly v{version} (from VERSION)")
    source = (ROOT / "board/src/main.c").read_text(encoding="utf-8")
    versions = re.findall(r'^[ \t]*#[ \t]*define[ \t]+PCMON_VERSION[ \t]+"([^"\n]+)"[ \t]*$', source, re.M)
    if versions != [version]:
        raise ValueError(f"board/src/main.c must define PCMON_VERSION as {version}")


def pack_board(path, board_bin):
    binary = board_bin.read_bytes()
    if not binary:
        raise ValueError(f"board binary is empty: {board_bin}")

    with tarfile.open(path, "w:gz") as archive:
        member = tarfile.TarInfo("pcmon")
        member.mode = 0o755
        member.size = len(binary)
        archive.addfile(member, io.BytesIO(binary))

        files = (*BOARD_SCRIPTS, "board/dts/st7789-fbtft.dts", "THIRD_PARTY_NOTICES.md", *DOCUMENTS)
        for name in files:
            data = (ROOT / name).read_bytes()
            executable = name in BOARD_SCRIPTS
            if executable and (b"\r" in data or not data.startswith(b"#!/bin/sh\n") or not data.endswith(b"\n")):
                raise ValueError(f"{name} must be a shell script with LF line endings")
            member = tarfile.TarInfo(name)
            member.mode = 0o755 if executable else 0o644
            member.size = len(data)
            archive.addfile(member, io.BytesIO(data))


def pack_pc(path):
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name in (*PC_RUNTIME, *DOCUMENTS):
            archive.writestr(name, (ROOT / name).read_bytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True, help="release tag in the form vX.Y.Z")
    parser.add_argument("--out-dir", type=Path, default=Path("dist-release"))
    parser.add_argument("--board-bin", type=Path, help="include a prebuilt board binary")
    parser.add_argument("--board-only", action="store_true", help="skip the Windows ZIP")
    args = parser.parse_args()
    if args.board_only and args.board_bin is None:
        parser.error("--board-only requires --board-bin")

    try:
        check_version(args.tag)
        args.out_dir.mkdir(parents=True, exist_ok=True)
        prefix = f"luckfox-pcmon-{args.tag}"
        with TemporaryDirectory(dir=args.out_dir) as directory:
            staging = Path(directory)
            archives = []
            if args.board_bin is not None:
                board = staging / f"{prefix}-luckfox-armhf-board.tar.gz"
                pack_board(board, args.board_bin)
                archives.append(board)
            if not args.board_only:
                pc = staging / f"{prefix}-windows-pc.zip"
                pack_pc(pc)
                archives.append(pc)

            checksums = staging / "SHA256SUMS.txt"
            lines = []
            for archive in sorted(archives, key=lambda path: path.name):
                with archive.open("rb") as stream:
                    digest = hashlib.file_digest(stream, "sha256").hexdigest()
                lines.append(f"{digest}  {archive.name}\n")
            checksums.write_text("".join(lines), encoding="utf-8", newline="\n")
            for path in (*archives, checksums):
                destination = args.out_dir / path.name
                path.replace(destination)
                print(destination)
    except (OSError, ValueError) as error:
        parser.exit(1, f"error: {error}\n")


if __name__ == "__main__":
    main()
