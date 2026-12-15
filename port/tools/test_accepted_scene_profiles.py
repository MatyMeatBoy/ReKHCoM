"""Compare accepted event profiles with the same executable and native pixels.

Hidden, isolated runs; captures and saves are private under build/. A passing
fixture proves pixel isolation and execution, not user acceptance of new art.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shutil
import subprocess
from PIL import Image, ImageChops
from test_events import event_lists

ROOT = Path(__file__).resolve().parents[2]
FRAMES = (100, 180, 300)
PROFILE_EVENTS = (57, 61, 74)
LIBRARY_EVENT = 130


def run(case, args, root):
    region, event, aspect, original = case
    label = f'{region}-{event:03d}-{aspect}-{int(original)}'
    entry = next((l, i) for l, i, name in event_lists() if name.startswith(f'EVENT_{event:03d}_'))
    images = []
    presentations = []
    for enabled in (False, True):
        d = root / label / ('after' if enabled else 'before')
        d.mkdir(parents=True)
        for name in ('khcom.exe', 'SDL3.dll'):
            shutil.copy2(ROOT / (args.build_prefix + region) / name, d / name)
        width, height, zoom = {'4x3': (640, 480, 4), '16x9': (960, 540, 4),
                               '32x9': (960, 270, 2)}[aspect]
        (d / 'kh_com.ini').write_text(f'config_version=11\nview_mode={0 if original else 4}\nzoom={zoom}\nhd_text=0\nvsync=0\n')
        env = dict(os.environ, SDL_VIDEO_DRIVER='dummy', SDL_AUDIO_DRIVER='dummy', KHCOM_FAST='1',
                   KHCOM_WINDOW=f'{width}x{height}', KHCOM_EVENT=f'{entry[0]}:{entry[1]}',
                   KHCOM_SHOTS=','.join(map(str, FRAMES)), KHCOM_OUTPUT_SHOT=','.join(map(str, FRAMES)),
                   KHCOM_QUIT='310', KHCOM_KEYS='60-63:A')
        profile_switch = 'KHCOM_SCENE130_WIDE' if event == LIBRARY_EVENT else 'KHCOM_NO_SCENE_PROFILES'
        env.pop(profile_switch, None)
        if aspect == '4x3':
            env['KHCOM_CONFIG'] = 'aspect=5;battle_zoom=4;filter=0'
        if not enabled:
            env[profile_switch] = '0' if event == LIBRARY_EVENT else '1'
        code = {'eu': 'B8CP', 'us': 'B8CE', 'jp': 'B8CJ'}[region]
        process = subprocess.run([str(d / 'khcom.exe'), '--rom', str(ROOT / 'roms' / (code + '.gba'))],
                                 cwd=d, env=env, timeout=180, capture_output=True)
        if process.returncode or 'CRASH' in (d / 'kh_com.log').read_text(errors='replace'):
            raise RuntimeError(f'{label}: process failed {process.returncode}')
        frames = []
        outputs = []
        for frame in FRAMES:
            with Image.open(d / f'shot_{frame:05d}.bmp') as image:
                if aspect == '4x3' and image.size != ((240, 160) if original else (320, 240)):
                    raise RuntimeError(f'{label}: unexpected native canvas {image.size}')
                frames.append(image.convert('RGB'))
            with Image.open(d / f'out_{frame:05d}.bmp') as image:
                if image.size != (width, height):
                    raise RuntimeError(f'{label}: unexpected output size {image.size}')
                if aspect == '4x3':
                    outputs.append(image.convert('RGB'))
                image.save(d / f'out_{frame:05d}.png')
        images.append(frames)
        presentations.append(outputs)
    native, changed = 0, 0
    for before, after in zip(*images):
        if before.size != after.size:
            raise RuntimeError(label + ': viewport changed')
        w, h = before.size
        box = ((w - 240) // 2, (h - 160) // 2, (w + 240) // 2, (h + 160) // 2)
        native += ImageChops.difference(before.crop(box), after.crop(box)).getbbox() is not None
        changed += ImageChops.difference(before, after).getbbox() is not None
    want = not original and event in (*PROFILE_EVENTS, LIBRARY_EVENT)
    passed = native == 0 and (changed > 0 if want else changed == 0)
    result = dict(case=label, passed=passed, native_changed_frames=native, changed_frames=changed)
    if aspect == '4x3':
        diffs = [ImageChops.difference(before, after) for before, after in zip(*presentations)]
        presented = sum(diff.getbbox() is not None for diff in diffs)
        # 240x160 at the R36S launcher scale of 2, centred on the 640x480 panel.
        center = sum(diff.crop((80, 80, 560, 400)).getbbox() is not None for diff in diffs)
        passed = passed and center == 0 and bool(presented) == want
        result.update(passed=passed, presented_changed_frames=presented, presented_center_changed_frames=center)
    print(('PASS ' if passed else 'FAIL ') + json.dumps(result), flush=True)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-prefix', default='build/codex-evidence/guard-patio-')
    parser.add_argument('--out', default='build/codex-evidence/accepted-scene-tests')
    parser.add_argument('--regions', nargs='+', choices=('eu', 'us', 'jp'), default=['eu', 'us', 'jp'])
    parser.add_argument('--aspects', nargs='+', choices=('4x3', '16x9', '32x9'),
                        default=['4x3', '16x9', '32x9'])
    args = parser.parse_args()
    root = (ROOT / args.out).resolve()
    if not root.is_relative_to(ROOT / 'build'):
        parser.error('output must be under build/')
    root.mkdir(parents=True, exist_ok=False)
    cases = [(region, event, aspect, False) for region in args.regions for event in PROFILE_EVENTS
             for aspect in args.aspects]
    cases += [(region, LIBRARY_EVENT, '4x3', False) for region in args.regions if '4x3' in args.aspects]
    cases += [('eu', event, aspect, True) for event in PROFILE_EVENTS
              for aspect in args.aspects if aspect != '32x9']
    cases += [('eu', 4, aspect, False) for aspect in args.aspects]
    with ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(lambda case: run(case, args, root), cases))
    (root / 'report.json').write_text(json.dumps(results, indent=2) + '\n')
    print(f'{sum(r["passed"] for r in results)}/{len(results)} passed', flush=True)
    return 0 if all(r['passed'] for r in results) else 1


if __name__ == '__main__':
    raise SystemExit(main())
