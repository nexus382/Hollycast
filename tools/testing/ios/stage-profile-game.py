#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Copy one game to a fresh directory and print digests of the staged bytes."""

import hashlib
import os
from pathlib import Path
import re
import shutil
import sys


def game_files(image):
    files = [Path(image.name)]
    if image.suffix.lower() != ".gdi":
        return files

    # GDI track records use double quotes when a filename contains whitespace.
    records = os.fsdecode(image.read_bytes()).strip().splitlines()
    if not records or len(records) - 1 != int(records[0]):
        raise ValueError("GDI track count does not match its records")
    for record in records[1:]:
        match = re.fullmatch(r'\s*\d+\s+\d+\s+\d+\s+\d+\s+(?:"([^"]+)"|(\S+))\s+-?\d+\s*', record)
        if not match:
            raise ValueError(f"Invalid GDI track record: {record}")
        name = Path(match.group(1) or match.group(2))
        if name.is_absolute() or ".." in name.parts:
            raise ValueError(f"Expected a track within the disc directory: {name}")
        if name not in files:
            files.append(name)
    return files


def stage(image, destination):
    files = game_files(image)
    directory = image.parent.resolve()
    for name in files:
        source = (directory / name).resolve(strict=True)
        if name != Path(image.name):
            source.relative_to(directory)
        if not source.is_file():
            raise ValueError(f"Expected a file: {name}")

    destination.mkdir()
    for name in files:
        target = destination / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(directory / name, target)
        digest = hashlib.sha256()
        with target.open("rb") as staged:
            for block in iter(lambda: staged.read(1024 * 1024), b""):
                digest.update(block)
        print(f"{digest.hexdigest()}  {name}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("Usage: stage-profile-game.py GAME_IMAGE NEW_DIRECTORY")
    try:
        stage(Path(sys.argv[1]), Path(sys.argv[2]))
    except (OSError, ValueError) as error:
        sys.exit(str(error))
