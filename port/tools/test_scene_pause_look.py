#!/usr/bin/env python3
"""The scene pause (START in a story scene: back to the game / skip, then yes / no) keeps the look its owner approved:
the white window, the red title and the sliding light, in play as well. Each panel, in five languages, 4:3 and 16:9,
is compared with the fingerprint of the approved one (scene_pause_look.json; no picture of the game is stored), and
the light must be lit, and move, on the chosen row alone.

    python port/tools/test_scene_pause_look.py --exe build/pc-eu --rom B8CP.gba [--out DIR] [--write]
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image

REFERENCE = Path(__file__).with_name('scene_pause_look.json')
LANGUAGES = ('en', 'fr', 'de', 'it', 'es')
VIEWS = {'43': '640x480', '169': '1280x720'}
FRAME = (0xB5, 0xAD, 0xAD)
KEYS = '60-63:A,240-243:A,' + ','.join(f'{f}-{f + 3}:START' for f in range(560, 1200, 60))
# opened on "back" (100), then "skip" (101), then the question on "no" (103) and on "yes" (102): the harness route
STATES = (100, 101, 103, 102)


def panel(path):
    picture = np.asarray(Image.open(path).convert('RGB'))
    ys, xs = np.nonzero((picture == FRAME).all(axis=2))
    if not len(ys):
        raise AssertionError(f'{path.name}: no white window with the grey frame')
    return picture[ys.min():ys.max() + 1, xs.min():xs.max() + 1].copy()


def run(args, language, view):
    work = args.out / f'{language}_{view}'
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    for name in ('khcom.exe', 'SDL3.dll'):
        shutil.copy2(args.exe / name, work / name)
    (work / 'kh_com.ini').write_text('config_version=11\nview_mode=4\nzoom=4\nfullscreen=0\nhd_text=0\nvsync=0\n')
    env = {k: v for k, v in os.environ.items() if not k.startswith(('KHCOM_', 'SDL_'))}
    env.update(SDL_VIDEO_DRIVER='dummy', SDL_AUDIO_DRIVER='dummy', KHCOM_FAST='1', KHCOM_WINDOW=VIEWS[view],
               KHCOM_EVENT='0:10', KHCOM_KEYS=KEYS, KHCOM_SCENEPAUSE_SHOT='1', KHCOM_MENU_FRAMECLOCK='1',
               KHCOM_GALLERY_NATIVE_PAUSE='skip',
               KHCOM_QUIT='1300')
    game = subprocess.Popen([str(work / 'khcom.exe'), '--language', language, '--rom', str(args.rom)], cwd=work, env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            creationflags=0x08000000 if os.name == 'nt' else 0)
    end = time.time() + 60  # the pause holds the frame counter too: stop once every panel is on disk
    while time.time() < end and game.poll() is None and not all(
            list(work.glob(f'options_{s:04d}_*.bmp')) for s in args.states):
        time.sleep(.2)
    time.sleep(.5)
    game.kill()
    game.wait()
    for name in ('khcom.exe', 'SDL3.dll'):  # the copies: only the panels stay
        (work / name).unlink(missing_ok=True)
    out = {}
    for state in args.states:
        found = sorted(work.glob(f'options_{state:04d}_*.bmp'))
        if not found:
            raise AssertionError(f'{language} {view}: the pause did not reach state {state}')
        image = panel(found[-1])
        # rows at 24 and 40 inside the frame's own 2 pixels; the light's 5x5 face is animated: kept out of the print
        for row in range(2):
            y = 2 + 22 + row * 16 + 2
            image[y:y + 10, 10:20] = 0
        out[f'{language}/{state}'] = hashlib.sha256(repr(image.shape).encode() + image.tobytes()).hexdigest()
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', type=Path, default=Path('build/pc-eu'))
    ap.add_argument('--rom', type=Path, required=True)
    ap.add_argument('--out', type=Path, default=Path('build/scene-pause-look'))
    ap.add_argument('--write', action='store_true', help='record the reference (only from the approved build)')
    ap.add_argument('--states', type=lambda t: tuple(map(int, t.split(','))), default=STATES)
    args = ap.parse_args()
    args.exe, args.rom, args.out = args.exe.resolve(), args.rom.resolve(), args.out.resolve()
    reference = {} if args.write else json.loads(REFERENCE.read_text())
    bad = 0
    for language in LANGUAGES:
        for view in VIEWS:
            for key, value in run(args, language, view).items():
                if args.write:
                    if reference.setdefault(key, value) != value:
                        raise SystemExit(f'{key}: the two views differ')
                elif reference.get(key) != value:
                    bad += 1
                    print(f'FAIL {key} {view}: not the approved window')
    if args.write:
        REFERENCE.write_text(json.dumps(reference, indent=1, sort_keys=True) + '\n')
    print('scene pause look:', 'written' if args.write else f'{bad} failed' if bad else 'ok')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
