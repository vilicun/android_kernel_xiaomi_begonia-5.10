#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Stage verified MT6785 WMT and Gen4m sources for the Begonia 5.10 build."""

import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DEST = ROOT / "drivers/misc/mediatek/connectivity"
SUBTREES = ("common/common_main", "common/common_detect", "common/debug_utility", "wlan")
DIGEST = "5c70b2f2ceb2bb2450a76b631fae777791c394a9b9555870112fb8487dc086a7"


def stage(source, dest):
    files = {"common/Makefile": (source / "common/Makefile").read_bytes()}
    for subtree in SUBTREES:
        for path in (source / subtree).rglob("*"):
            if path.is_file() and (path.suffix in (".c", ".h") or path.name == "Makefile"):
                files[path.relative_to(source).as_posix()] = path.read_bytes()
    digest = hashlib.sha256()
    for name, contents in sorted(files.items()):
        digest.update(name.encode() + b"\0" + hashlib.sha256(contents).digest())
    if digest.hexdigest() != DIGEST:
        raise SystemExit("Unexpected connectivity sources. Check the pinned revision in .github/README.md.")

    with tempfile.TemporaryDirectory() as tmp:
        for name, contents in files.items():
            path = Path(tmp) / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(contents)
        subprocess.run(["patch", "--batch", "--fuzz=0", "-s", "-p1", "-i",
                        Path(__file__).with_suffix(".patch").resolve()], cwd=tmp, check=True)
        # Check for local edits before writing any files into the kernel tree.
        missing = []
        for name in files:
            path = dest / name
            if not path.exists():
                missing.append(name)
            elif path.read_bytes() != (Path(tmp) / name).read_bytes():
                raise SystemExit(f"Refusing to overwrite {path}")
        for name in missing:
            path = dest / name
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as output:
                output.write((Path(tmp) / name).read_bytes())
        print(f"Verified {len(files)} source files, staged {len(missing)}.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Original MediaTek connectivity directory")
    stage(parser.parse_args().source, DEST)
