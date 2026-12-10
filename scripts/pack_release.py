#!/usr/bin/env python3
"""Build the release archive from the checked-out sources.

The release ships only the Windows PC side (``luckfox-pcmon-<tag>-windows-pc.zip``)
and ``SHA256SUMS.txt``. The board binary is deliberately NOT packaged: it is
statically linked against Ubuntu's glibc, and redistributing such a binary would
require shipping the complete corresponding LGPL 2.1 source material for glibc.
Board users cross-compile it themselves with ``make -C board`` (see README).
"""

import argparse
import hashlib
from pathlib import Path
import re
from tempfile import TemporaryDirectory
import zipfile


ROOT = Path(__file__).resolve().parent.parent
VERSION_PATTERN = r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)"
DOCUMENTS = ("LICENSE", "README.md", "README.zh-CN.md", "CHANGELOG.md", "THIRD_PARTY_NOTICES.md")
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


def pack_pc(path):
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name in (*PC_RUNTIME, *DOCUMENTS):
            archive.writestr(name, (ROOT / name).read_bytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True, help="release tag in the form vX.Y.Z")
    parser.add_argument("--out-dir", type=Path, default=Path("dist-release"))
    args = parser.parse_args()

    try:
        check_version(args.tag)
        args.out_dir.mkdir(parents=True, exist_ok=True)
        prefix = f"luckfox-pcmon-{args.tag}"
        with TemporaryDirectory(dir=args.out_dir) as directory:
            staging = Path(directory)
            archives = []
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
