#!/usr/bin/env python3
"""handheld_hd.py: title art and imported HD folders at the 640x480 panel's size."""
import sys
import tempfile
import unittest
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import handheld_hd  # noqa: E402


def png(path, size):
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.new('RGBA', size, (200, 40, 40, 255)).save(path)


class HandheldHdTest(unittest.TestCase):
    def test_title_art(self):
        with tempfile.TemporaryDirectory() as folder:
            game = Path(folder)
            png(game / 'assets/hd/title/art/sora.png', (1080, 1303))
            png(game / 'assets/hd/title/words/gTitlePressStartFrame0.png', (1920, 128))
            png(game / 'assets/hd/title/words/gTitleMenuCursorFrame0.png', (128, 128))
            self.assertEqual(handheld_hd.handheld_title_art(game), 2)
            self.assertEqual(Image.open(game / 'assets/hd/title/words/gTitleMenuCursorFrame0.png').size, (128, 128))
            self.assertEqual(Image.open(game / 'assets/hd/title/art/sora.png').size, (650, 784))
            self.assertEqual(Image.open(game / 'assets/hd/title/words/gTitlePressStartFrame0.png').size, (640, 43))

    def test_imported_folder(self):
        table = handheld_hd.sizes()
        name, size = next(iter(table.items()))
        with tempfile.TemporaryDirectory() as folder:
            src = Path(folder) / 'data/hd'
            png(src / 'sprites' / name, (size[0] * 3, size[1] * 3))
            png(src / 'sprites/gUnlistedTiles.png', (240, 96))
            png(src / 'sprites/gTinyTiles.png', (2, 2))
            (src / 'sprites/gHudGaugeHdLad.lad').write_bytes(b'LAYD')
            (src / 'music').mkdir()
            (src / 'music/Title.ogg').write_bytes(b'OggS')
            (src / 'movies').mkdir()
            (src / 'movies/ROP.mp4').write_bytes(b'mp4')
            stats = handheld_hd.convert(Path(folder) / 'data', Path(folder) / 'out')
            out = Path(folder) / 'out/hd'
            self.assertEqual(Image.open(out / 'sprites' / name).size, size)
            self.assertEqual(Image.open(out / 'sprites/gUnlistedTiles.png').size, (80, 32))
            self.assertEqual(Image.open(out / 'sprites/gTinyTiles.png').size, (1, 1))
            self.assertEqual((out / 'sprites/gHudGaugeHdLad.lad').read_bytes(), b'LAYD')
            self.assertTrue((out / 'music/Title.ogg').is_file())
            self.assertFalse((out / 'movies').exists())
            self.assertEqual(stats['skipped'], 1)
            with self.assertRaises(FileExistsError):
                handheld_hd.convert(Path(folder) / 'data', Path(folder) / 'out')


if __name__ == '__main__':
    unittest.main()
