#!/usr/bin/env python3
"""Check that a compressed r3d2dng DNG holds exactly the same pixels as an uncompressed one.

Usage:
    python3 tools/verify_dng.py compressed.dng uncompressed.dng

Export the same frame twice, once normally and once with --uncompressed, then run this.
Every lossless-JPEG tile of the first file is decoded with ffmpeg, whose decoder shares no
code with r3d2dng, and compared sample by sample with the second file.

Needs ffmpeg on the PATH. Exit status 0 means the files match.
"""

import struct
import subprocess
import sys

TYPE_SIZE = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1, 10: 8}


def read_ifd(data, offset):
    """Return {tag: list of values} for the TIFF directory at `offset` (little-endian files)."""
    (count,) = struct.unpack_from("<H", data, offset)
    tags = {}
    for i in range(count):
        tag, typ, n, _ = struct.unpack_from("<HHI4s", data, offset + 2 + 12 * i)
        size = TYPE_SIZE[typ] * n
        pos = offset + 2 + 12 * i + 8
        if size > 4:
            (pos,) = struct.unpack_from("<I", data, pos)
        if typ == 3:
            values = list(struct.unpack_from("<%dH" % n, data, pos))
        elif typ == 4:
            values = list(struct.unpack_from("<%dI" % n, data, pos))
        else:
            values = [data[pos:pos + size]]
        tags[tag] = values
    return tags


def raw_ifd(path):
    """Read a DNG and return (file bytes, tags of the full-resolution image)."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"II*\x00":
        sys.exit("%s: not a little-endian TIFF/DNG file" % path)
    ifd0 = read_ifd(data, struct.unpack_from("<I", data, 4)[0])
    if 330 not in ifd0:
        sys.exit("%s: no SubIFD; not a DNG written by r3d2dng" % path)
    return data, read_ifd(data, ifd0[330][0])


def decode_tile(jpeg):
    """Decode one lossless-JPEG tile to 16-bit RGB with ffmpeg."""
    result = subprocess.run(
        ["ffmpeg", "-loglevel", "error", "-f", "mjpeg", "-i", "pipe:0",
         "-f", "rawvideo", "-pix_fmt", "rgb48le", "pipe:1"],
        input=jpeg, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode != 0:
        sys.exit("ffmpeg could not decode a tile: " + result.stderr.decode(errors="replace").strip())
    return result.stdout


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__.strip())
    cdata, c = raw_ifd(sys.argv[1])
    udata, u = raw_ifd(sys.argv[2])

    if c[259][0] != 7:
        sys.exit("%s is not lossless-JPEG compressed (give the compressed file first)" % sys.argv[1])
    if u[259][0] != 1:
        sys.exit("%s is not uncompressed (export it with --uncompressed)" % sys.argv[2])
    width, height = c[256][0], c[257][0]
    if (width, height) != (u[256][0], u[257][0]):
        sys.exit("the two files have different sizes")

    tile_w, tile_h = c[322][0], c[323][0]
    offsets, counts = c[324], c[325]
    across = (width + tile_w - 1) // tile_w
    down = (height + tile_h - 1) // tile_h
    if len(offsets) != across * down:
        sys.exit("unexpected number of tiles: %d, expected %d" % (len(offsets), across * down))
    strip = u[273][0]
    row_bytes = width * 6

    bad_rows = 0
    checked_rows = 0
    for index, (offset, count) in enumerate(zip(offsets, counts)):
        pixels = decode_tile(cdata[offset:offset + count])
        if len(pixels) != tile_w * tile_h * 6:
            sys.exit("tile %d decoded to %d bytes, expected %d" % (index, len(pixels), tile_w * tile_h * 6))
        x0 = (index % across) * tile_w
        y0 = (index // across) * tile_h
        visible = min(tile_w, width - x0) * 6
        for y in range(min(tile_h, height - y0)):
            want = strip + (y0 + y) * row_bytes + x0 * 6
            got = y * tile_w * 6
            checked_rows += 1
            if pixels[got:got + visible] != udata[want:want + visible]:
                bad_rows += 1
        print("\rtile %d of %d" % (index + 1, len(offsets)), end="", file=sys.stderr)
    print(file=sys.stderr)

    print("%d x %d, %d tiles, %d tile rows compared, %d differ" % (width, height, len(offsets), checked_rows, bad_rows))
    if bad_rows:
        sys.exit(1)
    print("The compressed file is bit-identical to the uncompressed one.")


if __name__ == "__main__":
    main()
