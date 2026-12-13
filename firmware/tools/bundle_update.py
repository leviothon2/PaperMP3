#!/usr/bin/env python3
"""Append the font pack to a firmware image (3.0.0).

    bundle_update.py eink_mp3.bin fontpack.bin eink_mp3_vX.Y.Z_bundle.bin

The result is a normal update file for /Firmware: the 3.0+ updater flashes
only the image part (app/fwupdate.c reads the trailer), and the next
library update copies the pack to /.eplayer/fontpack.bin (app/textx.c).
Updaters older than 3.0.0 refuse the file ("Bad size") - update those
players with the plain .bin first.

Trailer (last 32 bytes, little-endian):
    "EPLYFONTPACK", u32 image_len, u32 pack_off, u32 pack_len, u32 pack_id, u32 0
"""
import struct
import sys


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    image = open(sys.argv[1], "rb").read()
    pack = open(sys.argv[2], "rb").read()
    if pack[:4] != b"EGP1":
        sys.exit("not a font pack (tools/gen_fontpack.py)")
    if len(image) > 504 * 1024:
        sys.exit("image larger than a flash bank")
    pad = (-len(image)) % 16
    pack_off = len(image) + pad
    pack_id = struct.unpack_from("<I", pack, 28)[0]
    trailer = struct.pack("<12sIIIII", b"EPLYFONTPACK", len(image), pack_off,
                          len(pack), pack_id, 0)
    with open(sys.argv[3], "wb") as f:
        f.write(image + b"\xff" * pad + pack + trailer)
    print(f"{sys.argv[3]}: image {len(image)} B + font pack {len(pack)} B")


if __name__ == "__main__":
    main()
