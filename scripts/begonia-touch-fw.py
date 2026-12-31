#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Extract the tested CSOT firmware from a local uncompressed Pox 4.14 Image."""
import argparse
import hashlib
from pathlib import Path
import struct

NAME = "novatek_nt36672a_g7_fw01.bin"
DIGEST = "0b57dd62863f0f20ea285263a667af3fdd86f48473e23ac638efeba5c8f6ad03"
BASE = 0xffffff8010080000
RELATIVE = 1027  # R_AARCH64_RELATIVE


def extract(image):
    # The first two fields of builtin_fw are consecutive relocated pointers.
    name = image.index(NAME.encode() + b"\0")
    pos = image.index(struct.pack("<QQ", RELATIVE, BASE + name))
    slot, _, _, data_slot, kind, addr = struct.unpack_from("<6Q", image, pos - 8)
    if data_slot != slot + 8 or kind != RELATIVE or not BASE <= slot < BASE + len(image):
        raise ValueError("unexpected builtin_fw layout")
    size, = struct.unpack_from("<Q", image, slot - BASE + 16)
    blob = image[addr - BASE:addr - BASE + size]
    if hashlib.sha256(blob).hexdigest() != DIGEST:
        raise ValueError("firmware does not match the tested CSOT image")
    return blob


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    try:
        firmware = extract(args.image.read_bytes())
    except (ValueError, struct.error) as exc:
        parser.error(f"unsupported Pox Image ({exc})")
    args.directory.mkdir(parents=True, exist_ok=True)
    target = args.directory / NAME
    if target.exists() and target.read_bytes() != firmware:
        parser.error(f"refusing to overwrite {target}")
    target.write_bytes(firmware)
    print(target)
