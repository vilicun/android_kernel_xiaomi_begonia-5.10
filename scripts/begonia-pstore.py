#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Compare OrangeFox console records with a pre-boot snapshot and kernel ZIP."""
import argparse
import hashlib
from pathlib import Path
import re
import struct
import sys
import zipfile
import zlib


def kernel_payload(archive):
    with zipfile.ZipFile(archive) as package:
        members = [entry for entry in package.infolist()
                   if entry.filename == "Image.gz-dtb"]
        if len(members) != 1:
            raise ValueError("ZIP must contain exactly one Image.gz-dtb")
        return package.read(members[0])


def verify_readback(readback, payload):
    if not readback.is_file():
        raise ValueError("Boot readback must be a saved regular file")
    with readback.open("rb") as image:
        header = image.read(48)
        if len(header) != 48 or header[:8] != b"ANDROID!":
            raise ValueError("Invalid Android boot image header")
        kernel_size, = struct.unpack_from("<I", header, 8)
        page_size, header_version = struct.unpack_from("<II", header, 36)
        if page_size != 2048 or header_version not in (0, 1, 2):
            raise ValueError("Expected a legacy Begonia boot image with 2048-byte pages")
        if kernel_size != len(payload):
            raise ValueError("Boot readback kernel size does not match ZIP")
        image.seek(page_size)
        if image.read(kernel_size) != payload:
            raise ValueError("Boot readback Image.gz-dtb does not match ZIP")


def banner(payload):
    # Stop at the end of the first gzip stream, before the appended DTB.
    image = zlib.decompress(payload, 16 + zlib.MAX_WBITS)
    match = re.search(rb"Linux version [^\0\n]+ #[0-9]+[^\0\n]*\n", image)
    if not match:
        raise ValueError("No kernel build banner in Image.gz-dtb")
    return match.group().rstrip()


def records(directory):
    if not directory.is_dir():
        raise ValueError(f"Missing pstore directory {directory}")
    for path in sorted(directory.glob("console-ramoops*")):
        data = path.read_bytes()
        yield path.name, hashlib.sha256(data).hexdigest(), data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("zip", type=Path)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path, nargs="?")
    parser.add_argument("--boot-readback", type=Path, metavar="BOOT_IMAGE",
                        help="check the complete ZIP payload against a saved boot image")
    args = parser.parse_args()
    payload = kernel_payload(args.zip)
    expected = banner(payload)
    if args.boot_readback is not None:
        verify_readback(args.boot_readback, payload)
    print("Expected", expected.decode(errors="replace"))
    if args.boot_readback is not None:
        print("Saved boot readback payload matches ZIP (including appended DTB).")
    seen = {digest for _, digest, _ in records(args.before)}
    if args.after is None:
        return 0
    found = False
    for name, digest, data in records(args.after):
        banners = re.findall(rb"Linux version [^\0\r\n]+", data)
        if digest in seen:
            state = "unchanged"
        elif banners == [expected]:
            state = "changed, matching build"
            found = True
        elif banners:
            state = "different or ambiguous build"
        else:
            state = "no build banner"
        print(name, digest, state)
    if not found:
        print("No changed console record attributable to this build.")
        return 3
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, KeyError, ValueError, zipfile.BadZipFile, zlib.error) as exc:
        sys.exit(str(exc))
