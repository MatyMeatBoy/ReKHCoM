#!/usr/bin/env python3
"""HD pictures for the 640x480 handhelds (GA36, R36S): resized once, on the PC, to the size the panel draws them at.

The handhelds draw the game at 8/3 screen pixels per GBA pixel (2x in battle). Their packages and imported HD folders
used to carry the PC's pictures (8 per GBA pixel, 1080p): the console then decoded about nine times the pixels and
shrank them again on every load. Lanczos here, once, gives the pictures the console showed in RC0.9.5 and v0.12.

- Packages (port/linux/ga36/package.py, port/linux/r36s/package.py): handheld_title_art() resizes the HD title's
  public art in the staged game folder.
- Imported HD (the launcher's importer or khhd_import.py/khhd_sprites.py on the PC):

    python port/tools/handheld_hd.py <imported data folder or its hd folder> <new output folder>

  writes <output>/hd with sprites/ at the sizes in port/data/hd_handheld_sizes.tsv (measured on the GA36; any other
  sprite at a third of its size, never larger), layouts (.lad) and music copied as they are. Movies are left out: the
  Linux handheld builds do not play the HD movies. Copy the output's hd folder into the game folder on the console.
"""
import argparse
import io
import shutil
import sys
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
SIZES = ROOT / 'port/data/hd_handheld_sizes.tsv'
PANEL = 8 / 3          # screen pixels per GBA pixel on a 640x480 panel
HD = 8                 # the PC's HD pictures: 8 pixels per GBA pixel
# The intro's close-up of the title poster: 168 GBA pixels high x 1.75 zoom x 8/3 = 784.
POSTER = (650, 784)


def sizes():
    table = {}
    for line in SIZES.read_text(encoding='utf-8').splitlines():
        if line and not line.startswith('#'):
            name, w, h = line.split('\t')
            table[name] = (int(w), int(h))
    return table


def resized_png(data, size):
    with Image.open(io.BytesIO(data)) as im:
        im.load()
        if im.size == tuple(size):
            return data
        out = im.convert('RGBA').resize(size, Image.LANCZOS)
    buf = io.BytesIO()
    out.save(buf, 'PNG', optimize=True)
    return buf.getvalue()


def third(size):
    w, h = size
    return max(1, round(w * PANEL / HD)), max(1, round(h * PANEL / HD))


def handheld_title_art(game):
    """Resize the HD title's art in a staged game folder (assets/hd/title) for a 640x480 panel."""
    title = Path(game) / 'assets/hd/title'
    count = 0
    poster = title / 'art/sora.png'
    if poster.is_file():
        poster.write_bytes(resized_png(poster.read_bytes(), POSTER))
        count += 1
    for word in sorted((title / 'words').glob('*.png')):
        if word.name.startswith('gTitleMenuCursor'):
            continue  # the menus' lamp is cut from its 128x128 frames (port_hdsprites.c MenuLightReady)
        with Image.open(word) as im:
            size = third(im.size)
        word.write_bytes(resized_png(word.read_bytes(), size))
        count += 1
    return count


def convert(source, output):
    source = Path(source)
    hd = source / 'hd' if (source / 'hd').is_dir() else source
    if not (hd / 'sprites').is_dir() and not (hd / 'music').is_dir():
        raise ValueError(f'{source}: no hd/sprites or hd/music (import the HD files on the PC first)')
    out = Path(output) / 'hd'
    if out.exists():
        raise FileExistsError(out)
    table = sizes()
    stats = dict(resized=0, kept=0, copied=0, skipped=0, before=0, after=0)
    for src in sorted(hd.rglob('*')):
        if not src.is_file():
            continue
        rel = src.relative_to(hd)
        if rel.parts[0] in ('movies', 'scenes'):
            stats['skipped'] += 1
            continue
        dst = out / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        data = src.read_bytes()
        stats['before'] += len(data)
        if rel.parts[0] == 'sprites' and src.suffix.lower() == '.png':
            with Image.open(io.BytesIO(data)) as im:
                size = table.get(src.name) or third(im.size)
                size = (min(size[0], im.size[0]), min(size[1], im.size[1]))
            new = resized_png(data, size)
            stats['resized' if new is not data else 'kept'] += 1
            data = new
        else:
            stats['copied'] += 1
        dst.write_bytes(data)
        stats['after'] += len(data)
    return stats


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('source', type=Path, help='the imported data folder (or its hd folder)')
    ap.add_argument('output', type=Path, help='a new folder; the result is <output>/hd')
    args = ap.parse_args()
    try:
        s = convert(args.source, args.output)
    except (ValueError, OSError) as error:
        ap.exit(1, f'{error}\n')
    print(f"{s['resized']} sprites resized, {s['kept']} already small, {s['copied']} copied, "
          f"{s['skipped']} movie files left out; {s['before'] / 1e6:.1f} MB -> {s['after'] / 1e6:.1f} MB "
          f"-> {args.output / 'hd'}")


if __name__ == '__main__':
    sys.exit(main())
