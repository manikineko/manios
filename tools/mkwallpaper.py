#!/usr/bin/env python3
"""Convert an image into ManiDE's compact MWP1 wallpaper format.

Format (little-endian):
  0..3   "MWP1"
  4..5   width  (uint16)
  6..7   height (uint16)
  8      ncolors - 1 (uint8; 0..255 => 1..256 palette entries)
  9      flags  (uint8; 0 = raw indices, 1 = LZSS compressed)
  10..11 reserved (0)
  12..   ncolors * 3 bytes of RGB palette
  rest   width * height palette indices (raw or LZSS)

LZSS stream:
  Each group begins with a flag byte (8 items, LSB first):
    bit 0 -> literal byte
    bit 1 -> 2-byte LE code: offset = (code >> 4) + 1 (1..4096),
                             length = (code & 0xF) + 3 (3..18)
"""
import argparse
import struct
import sys
from pathlib import Path
from PIL import Image, ImageFilter


def lzss_compress(data: bytes) -> bytes:
    out = bytearray()
    n = len(data)
    i = 0
    head = {}
    while i < n:
        flag_pos = len(out)
        out.append(0)
        flags = 0
        for bit in range(8):
            if i >= n:
                break
            best_len = 0
            best_off = 0
            if i + 3 <= n:
                key = data[i:i + 3]
                prevs = head.get(key)
                if prevs:
                    for p in reversed(prevs[-16:]):
                        off = i - p
                        if off > 4096:
                            break
                        ml = 3
                        lim = min(18, n - i)
                        while ml < lim and data[p + ml] == data[i + ml]:
                            ml += 1
                        if ml > best_len:
                            best_len = ml
                            best_off = off
                            if ml == 18:
                                break
            if best_len >= 3:
                flags |= (1 << bit)
                code = ((best_off - 1) << 4) | (best_len - 3)
                out.append(code & 0xFF)
                out.append((code >> 8) & 0xFF)
                for k in range(best_len):
                    if i + k + 3 <= n:
                        head.setdefault(data[i + k:i + k + 3], []).append(i + k)
                i += best_len
            else:
                out.append(data[i])
                if i + 3 <= n:
                    head.setdefault(data[i:i + 3], []).append(i)
                i += 1
        out[flag_pos] = flags
    return bytes(out)


def encode(src: Path, dst: Path, width: int, height: int, colors: int, smooth: bool) -> None:
    if not (1 <= colors <= 256):
        sys.exit("mkwallpaper: colors must be 1..256")
    im = Image.open(src).convert("RGB")
    im = im.resize((width, height), Image.Resampling.LANCZOS)
    if smooth:
        im = im.filter(ImageFilter.MedianFilter(3))
    q = im.quantize(colors=colors, dither=Image.Dither.NONE)
    pal = bytes(q.getpalette()[:colors * 3])
    if len(pal) < colors * 3:
        pal += bytes(colors * 3 - len(pal))
    raw = bytes(q.getdata())
    comp = lzss_compress(raw)
    if len(comp) < len(raw):
        flags = 1
        payload = comp
    else:
        flags = 0
        payload = raw
    header = struct.pack("<4sHHBBH", b"MWP1", width, height, colors - 1, flags, 0)
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(header + pal + payload)
    print(f"mkwallpaper: {dst} ({width}x{height}, {colors} colors, "
          f"{len(header) + len(pal) + len(payload)} bytes)")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("src", type=Path)
    ap.add_argument("dst", type=Path)
    ap.add_argument("--width", type=int, default=512)
    ap.add_argument("--height", type=int, default=288)
    ap.add_argument("--colors", type=int, default=128)
    ap.add_argument("--no-smooth", action="store_true")
    args = ap.parse_args()
    encode(args.src, args.dst, args.width, args.height, args.colors, not args.no_smooth)


if __name__ == "__main__":
    main()
