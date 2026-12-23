#!/usr/bin/env python3
"""Every size of the port's icon from port/assets/icon.png (its 512-pixel heart):
    iconos/icon-<n>.png (16..1024), iconos/favicon.ico, port/decompui/assets/rekhcom.ico (executables and launcher),
    port/assets/icon.bmp (the Linux window's, with its transparency)

    python port/tools/make_icons.py
"""
from pathlib import Path

from PIL import Image, ImageFilter

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'port/assets/icon.png'
OUT = ROOT / 'iconos'
PNG = (16, 24, 32, 48, 64, 128, 180, 192, 256, 512, 1024)
ICO = (16, 24, 32, 48, 64, 128, 256)


def sized(src, n):
    if n > 24:
        return src.resize((n, n), Image.LANCZOS)
    # the outline's scrolls blur into grey at these sizes: a plain heart, its silhouette with a dark rim and pale metal
    box = src.getchannel('A').getbbox()
    side = max(box[2] - box[0], box[3] - box[1])
    mask = Image.new('L', (side, side), 0)
    mask.paste(src.getchannel('A').crop(box), ((side - box[2] + box[0]) // 2, (side - box[3] + box[1]) // 2))
    big = mask.resize((n * 16, n * 16), Image.LANCZOS)
    rim = big.filter(ImageFilter.MinFilter(31))
    icon = Image.new('RGBA', big.size, (38, 38, 34, 0))
    icon.putalpha(big)
    metal = Image.linear_gradient('L').resize(big.size)
    face = Image.merge('RGBA', [metal.point(lambda v, c=c: round(c - v * 70 / 255)) for c in (240, 240, 232)] + [rim])
    icon.alpha_composite(face)
    return icon.resize((n, n), Image.LANCZOS)


def main():
    src = Image.open(SRC).convert('RGBA')
    OUT.mkdir(exist_ok=True)
    made = {n: sized(src, n) for n in PNG}
    for n, im in made.items():
        im.save(OUT / f'icon-{n}.png', optimize=True)
    for path, sizes in ((ROOT / 'port/decompui/assets/rekhcom.ico', ICO), (OUT / 'favicon.ico', (16, 32, 48))):
        made[sizes[-1]].save(path, sizes=[(n, n) for n in sizes], append_images=[made[n] for n in sizes[:-1]])
        got = sorted(Image.open(path).info['sizes'])
        assert got == [(n, n) for n in sizes], got
        print(path.relative_to(ROOT), [n for n, _ in got])
    made[128].save(ROOT / 'port/assets/icon.bmp')


if __name__ == '__main__':
    main()
