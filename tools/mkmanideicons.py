#!/usr/bin/env python3
"""
Generate desktop/manide/icons.c: ManiDE Aero Glass icon bitmaps (ARGB8888).

Reads the 512x512 PNG masters from manide-icons.zip and writes C arrays:
  MD_ICONS_16[MD_ICON_COUNT][MD_ICON_SZ*MD_ICON_SZ]  (16x16, all 17 icons)
  MD_START_ICON[MD_START_SZ*MD_START_SZ]           (24x24 start icon)

Icon order: start first, then the rest alphabetically.
"""

import zipfile, io, sys, os, argparse
from PIL import Image, ImageDraw

ICON_ORDER = ['start', 'about', 'babrai', 'calculator', 'clock', 'editor', 'files',
               'lock', 'manidos', 'maniwrite', 'netsurf', 'paint', 'processes',
               'settings', 'system-info', 'terminal', 'welcome']

def parse_args():
    ap = argparse.ArgumentParser()
    ap.add_argument('--icons-dir',
                    default='/home/zyg/Dokumentai/ChatGPT/ManiOS/manide-icons.zip')
    ap.add_argument('--out', default='desktop/manide/icons.c')
    return ap.parse_args()

def load_zip_master(z, name, size=512):
    return Image.open(io.BytesIO(z.read(f'{size}/{name}.png'))).convert('RGBA')

def downscale(master, sz):
    # Icons are rounded tiles on a dark sheet: cut the corners away
    # with a rounded-rect alpha mask so no black blobs show around them.
    # Symbol only: alpha from brightness, so the dark tile and sheet
    # become transparent and only the glowing symbol remains.
    master = master.resize((512, 512), Image.LANCZOS)
    px0 = master.load()
    for yy in range(512):
        for xx in range(512):
            r, g, b, a = px0[xx, yy]
            alpha = max(0, min(255, (max(r, g, b) - 40) * 4))
            px0[xx, yy] = (r, g, b, alpha)
    # Premultiply before resizing, else black from outside the tile
    # bleeds into the edge pixels and shows as dark blobs.
    px = master.load()
    for yy in range(512):
        for xx in range(512):
            r, g, b, a = px[xx, yy]
            px[xx, yy] = (r * a // 255, g * a // 255, b * a // 255, a)
    small = master.resize((sz, sz), Image.LANCZOS)
    px = small.load()
    for yy in range(sz):
        for xx in range(sz):
            r, g, b, a = px[xx, yy]
            if a:
                px[xx, yy] = (min(255, r * 255 // a), min(255, g * 255 // a),
                              min(255, b * 255 // a), a)
    out = []
    for r, g, b, a in small.getdata():
        out.append((a << 24) | (r << 16) | (g << 8) | b)
    return out

def main():
    args = parse_args()
    z = zipfile.ZipFile(args.icons_dir)
    # sanity: all sizes present
    for n in ICON_ORDER:
        for sz in (16, 32, 48, 64, 512):
            assert f'{sz}/{n}.png' in z.namelist(), f'missing {sz}/{n}.png'
    print('Icon order:', ICON_ORDER)

    # MD_ICONS_16: all 17 icons at 16x16
    arr16 = []
    for name in ICON_ORDER:
        arr16.extend(downscale(load_zip_master(z, name, 512), 16))
    # MD_START_ICON: start at 24x24
    arr24 = downscale(load_zip_master(z, 'start', 512), 24)

    with open(args.out, 'w') as f:
        f.write('/* Auto-generated ManiDE icon bitmaps (ARGB8888). */\n')
        f.write('#include "manide.h"\n\n')
        f.write(f'const uint32_t MD_ICONS_16[MD_ICON_COUNT][MD_ICON_SZ * MD_ICON_SZ] = {{\n')
        for i, name in enumerate(ICON_ORDER):
            f.write(f'\t/* {name} */\n\t{{\n')
            vals = arr16[i*256:(i+1)*256]
            for row in range(16):
                line = ', '.join(f'0x{v:08x}u' for v in vals[row*16:(row+1)*16])
                f.write(f'\t\t{line},\n')
            f.write('\t},\n')
        f.write('};\n\n')
        f.write(f'const uint32_t MD_START_ICON[MD_START_SZ * MD_START_SZ] = {{\n')
        f.write('\t/* start */\n')
        for row in range(24):
            line = ', '.join(f'0x{v:08x}u' for v in arr24[row*24:(row+1)*24])
            f.write(f'\t\t{line},\n')
        f.write('};\n')
    print(f'Wrote {args.out}')

if __name__ == '__main__':
    main()
