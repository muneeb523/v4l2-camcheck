#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Convert a raw frame saved by `camcheck -o` into a PPM/PGM image you can open.

Bayer frames become a half-size RGB image: one output pixel per 2x2 tile, the
two greens averaged. No demosaic artefacts, which is what you want when
checking exposure, focus, black level and the Bayer order.

Example:
    camcheck -f pRAA -s 1920x1080 -o frame.raw
    raw2pnm.py frame.raw -f pRAA -s 1920x1080 -p 2400 --black 64
"""
import argparse
import sys

import numpy as np

# fourcc: (colour filter order or None, bits, storage)
FORMATS = {}
for cfa, c8, c10, c10p, c12, c12p, c16 in (
        ("RGGB", "RGGB", "RG10", "pRAA", "RG12", "pRCC", "RG16"),
        ("GRBG", "GRBG", "BA10", "pgAA", "BA12", "pgCC", "GR16"),
        ("GBRG", "GBRG", "GB10", "pGAA", "GB12", "pGCC", "GB16"),
        ("BGGR", "BA81", "BG10", "pBAA", "BG12", "pBCC", "BYR2")):
    FORMATS[c8] = (cfa, 8, "8")
    FORMATS[c10] = (cfa, 10, "16")
    FORMATS[c10p] = (cfa, 10, "p10")
    FORMATS[c12] = (cfa, 12, "16")
    FORMATS[c12p] = (cfa, 12, "p12")
    FORMATS[c16] = (cfa, 16, "16")
FORMATS.update({
    "GREY": (None, 8, "8"), "Y10 ": (None, 10, "16"), "Y12 ": (None, 12, "16"),
    "Y16 ": (None, 16, "16"), "YUYV": (None, 8, "yuyv"), "UYVY": (None, 8, "uyvy"),
})


def line_bytes(storage, width):
    if storage == "8":
        return width
    if storage in ("16", "yuyv", "uyvy"):
        return 2 * width
    if storage == "p10":
        if width % 4:
            sys.exit("packed RAW10 needs a width that is a multiple of 4")
        return width // 4 * 5
    if width % 2:
        sys.exit("packed RAW12 needs an even width")
    return width // 2 * 3


def unpack(data, storage, width, height, stride):
    """Returns a (height, width) uint16 array of samples (luma for YUV)."""
    lb = line_bytes(storage, width)
    stride = stride or lb
    if stride < lb:
        sys.exit(f"stride {stride} is smaller than one line ({lb} bytes)")
    need = (height - 1) * stride + lb
    if len(data) < need:
        sys.exit(f"file has {len(data)} bytes, the frame needs {need}")
    buf = np.zeros(height * stride, np.uint8)
    buf[:need] = np.frombuffer(data, np.uint8, count=need)
    rows = buf.reshape(height, stride)[:, :lb]

    if storage == "8":
        return rows.astype(np.uint16)
    if storage == "16":
        return np.ascontiguousarray(rows).view("<u2").astype(np.uint16)
    if storage == "yuyv":
        return rows[:, 0::2].astype(np.uint16)
    if storage == "uyvy":
        return rows[:, 1::2].astype(np.uint16)
    if storage == "p10":
        g = rows.reshape(height, width // 4, 5).astype(np.uint16)
        shifts = np.array([0, 2, 4, 6], np.uint16)
        px = (g[:, :, :4] << 2) | ((g[:, :, 4:5] >> shifts) & 3)
        return px.reshape(height, width)
    g = rows.reshape(height, width // 2, 3).astype(np.uint16)
    p0 = (g[:, :, 0] << 4) | (g[:, :, 2] & 0xF)
    p1 = (g[:, :, 1] << 4) | (g[:, :, 2] >> 4)
    return np.stack([p0, p1], axis=2).reshape(height, width)


def bayer_to_rgb(img, cfa):
    h, w = img.shape[0] & ~1, img.shape[1] & ~1
    tiles = [img[0:h:2, 0:w:2], img[0:h:2, 1:w:2], img[1:h:2, 0:w:2], img[1:h:2, 1:w:2]]
    tiles = [t.astype(np.float64) for t in tiles]
    red = tiles[cfa.index("R")]
    blue = tiles[cfa.index("B")]
    greens = [t for t, c in zip(tiles, cfa) if c == "G"]
    return np.dstack([red, (greens[0] + greens[1]) / 2, blue])


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("input")
    ap.add_argument("-f", "--format", required=True, help="V4L2 fourcc, e.g. RG10, pRAA, GREY")
    ap.add_argument("-s", "--size", required=True, help="WxH")
    ap.add_argument("-p", "--stride", type=int, default=0, help="bytes per line (0 = packed)")
    ap.add_argument("-o", "--output", help="output file (default: input + .ppm/.pgm)")
    ap.add_argument("--black", type=float, default=0.0, help="black level to subtract, in codes")
    ap.add_argument("--auto", action="store_true",
                    help="stretch so the 99.5th percentile is white")
    ap.add_argument("--linear", action="store_true", help="no display gamma")
    args = ap.parse_args()

    fourcc = args.format.ljust(4)
    if fourcc not in FORMATS:
        sys.exit(f"unsupported format {args.format!r}; known: {', '.join(sorted(FORMATS))}")
    cfa, bits, storage = FORMATS[fourcc]
    try:
        width, height = (int(v) for v in args.size.lower().split("x"))
    except ValueError:
        sys.exit("size must be WxH, e.g. 1920x1080")

    with open(args.input, "rb") as fp:
        data = fp.read()
    img = unpack(data, storage, width, height, args.stride)

    full = float((1 << bits) - 1)
    over = int(np.count_nonzero(img > full))
    if over:
        print(f"warning: {over} samples above {bits} bits (MSB-aligned data?)", file=sys.stderr)

    pic = bayer_to_rgb(img, cfa) if cfa else img.astype(np.float64)
    pic = np.clip(pic - args.black, 0, None)
    white = np.percentile(pic, 99.5) if args.auto else full - args.black
    pic = np.clip(pic / max(white, 1e-9), 0.0, 1.0)
    if not args.linear:
        pic = pic ** (1 / 2.2)
    out8 = np.round(pic * 255).astype(np.uint8)

    out = args.output or args.input + (".ppm" if cfa else ".pgm")
    with open(out, "wb") as fp:
        fp.write(f"{'P6' if cfa else 'P5'}\n{out8.shape[1]} {out8.shape[0]}\n255\n".encode())
        fp.write(out8.tobytes())
    print(f"wrote {out} ({out8.shape[1]}x{out8.shape[0]})")


if __name__ == "__main__":
    main()
