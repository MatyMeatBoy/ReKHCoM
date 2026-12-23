#!/usr/bin/env python3
"""Every story event that starts a battle and goes on into another event once it is won (34 chains: Leon, Guard Armor,
the Organization, each world's bosses, Agrabah's and Halloween Town's event battles, Riku's...), played as the game
plays them: a room of the right side (Sora or Riku), the event requested as the field does (KHCOM_MODE eventplay),
its dialogues advanced, the battle won (bosskill) and the next event reached. A chain passes when the log shows
the battle and then an event, with no stray access recovered (bios:, which closes Android, the web and Linux ARM) and
no crash. Issue #46 (22/10): Android closed right after Agrabah's first event battle; the debug battle menu and the
debug event menu never take this road.

The chains come from the code (battle_runtime.c's RequestEventMode after a won battle, src/evt/events/*.inc's
battles). --android prints the cases for test_android_scenarios.py's 'story' group instead.

    python port/tools/test_event_battles.py [--build build/pc-eu] [--version eu] [--only 107,110] [--jobs 3]
"""
import argparse
import glob
import os
import re
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ROMS = {'eu': 'B8CP.gba', 'us': 'B8CE.gba', 'jp': 'B8CJ.gba'}
FRAMES = 9000


def chains():
    """(starting event number, battle, event after it) from the code."""
    starts = {}
    for f in glob.glob(str(ROOT / 'src/evt/events/*.inc')):
        for b in re.findall(r'\b(BATTLE_\w+)\s*,', Path(f).read_text(encoding='utf-8', errors='replace')):
            starts.setdefault(b, set()).add(int(os.path.basename(f)[:3]))
    src = (ROOT / 'src/btl/battle_runtime.c').read_text(encoding='utf-8')
    out = []
    for m in re.finditer(r'case (BATTLE_\w+):\s*(?:if[^\n]*\n\s*)?RequestEventMode\((EVENT_\w+)\)', src):
        for ev in sorted(starts.get(m.group(1), ())):
            if (ev >= 149) == (int(m.group(2)[6:9]) >= 149):  # each side has its own ExitBattle list
                out.append((ev, m.group(1), m.group(2)))
    # Riku's Maleficent has no scene after her: ExitBattle moves the floor's story on and goes back to the map
    out.append((154, 'BATTLE_DRAGON_MALEFICENT', 'map'))
    return out


def event_id(event, version):
    """The number the game knows an event by. The European version has no 127 and 128, so from 129 on every event is
    two below the number in its name; asked by name, the test played another scene, one without a battle (23/12)."""
    return event - 2 if version == 'eu' and event >= 129 else event


def env_for(event, version='eu'):
    """The harness settings of one chain: Riku's events (149..) from Riku's side."""
    room = 'roomriku:10001' if event >= 149 else 'room:10001'
    keys = ','.join(f'{f}-{f + 3}:A' for f in range(160, FRAMES, 40))
    if event in (83, 84):  # "try again?" starts on No
        keys += ''.join(f',{f}-{f + 3}:UP' for f in range(180, 1400, 40))
    if event == 92:  # Oogie Boogie can only be hit from his ledge, once three dice are broken: walk up and jump
        keys += f',600-{FRAMES}:UP' + ''.join(f',{f}-{f + 12}:B' for f in range(1010, FRAMES, 80))
    # the event before the field's first random encounter (frame ~270); then, in whatever battle is on, every enemy
    # that can be hit falls to a real hit (bosskill: no battlewin, whose warp left boss parts behind), the player
    # unharmed
    mode = ','.join([f'60:{room}', f'120:eventplay:{event_id(event, version)}'] + [f'{f}:bosskill' for f in range(1000, FRAMES, 150)] +
                    [f'{f}:noharm' for f in range(700, FRAMES, 300)] +
                    # the orbs come to the player (Draw): a boss's never time out and its battle closes only once taken
                    [f'{f}:drawprizes' for f in range(1000, FRAMES, 50)] +
                    # and a boss's prize card comes to the player's feet (takeprize): the battle waits for it too
                    ['1000:takeprize'])
    if event == 92:
        mode += ''.join(f',{f}:gimmick' for f in range(1040, FRAMES, 100))
    return {'KHCOM_MODE': mode, 'KHCOM_KEYS': keys}


STATES = {'none': 'the battle never began', 'fighting': 'not won in the time given', 'nowhere': 'battle over, NO SCENE',
          'scene': 'scene reached'}


def state_of(log):
    """How far a chain got: the event, then its battle, then an event again."""
    steps = re.findall(r'frame (\d+) mode (\S+)', log)
    event = battle = False
    for frame, mode in steps:
        if mode == 'Event' and not event:
            event = True
        elif event and not battle:
            if mode != 'mode_battle':
                break
            battle = True
        elif battle:
            return ('scene' if mode == 'Event' else 'nowhere'), ' '.join(f'{f}:{m}' for f, m in steps[2:7])
    return ('fighting' if battle else 'none'), ' '.join(f'{f}:{m}' for f, m in steps[2:7])


def run(build, version, chain):
    event, battle, after = chain
    d = ROOT / 'build' / 'eventbattles' / version / f'{event:03d}'
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True)
    for f in ('khcom.exe', 'SDL3.dll'):
        shutil.copy2(build / f, d / f)
    env = dict(os.environ, SDL_VIDEO_DRIVER='dummy', SDL_AUDIO_DRIVER='dummy', KHCOM_FAST='1', KHCOM_TRACE_MODES='1',
               KHCOM_QUIT=str(FRAMES), KHCOM_WATCHDOG='400', **env_for(event, version))
    log_file = d / 'kh_com.log'
    game = subprocess.Popen([str(d / 'khcom.exe'), '--rom', str(ROOT / 'roms' / ROMS[version])], cwd=d, env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    limit = time.monotonic() + 900
    code = None
    while code is None:
        try:
            code = game.wait(2)
        except subprocess.TimeoutExpired:
            log = log_file.read_text(errors='replace') if log_file.exists() else ''
            if state_of(log)[0] in ('scene', 'nowhere'):  # let the scene start for real, then this chain is done
                time.sleep(4)
                code = game.poll()
                if code is None:
                    game.kill()
                    game.wait()
                    code = 0
            elif time.monotonic() > limit:
                game.kill()
                game.wait()
                code = 'timeout'
    log = log_file.read_text(errors='replace') if log_file.exists() else ''
    state, frames = state_of(log)
    reached = state == 'scene'
    bios = len(re.findall(r'bios:', log))
    crash = 'CRASH' in log
    if after == 'map':
        reached = state == 'nowhere' and re.search(r'mode mode_battle.*?mode (\S+)', log, re.S)[1] == 'Mode_MapFld'
    ok = code == 0 and reached and not bios and not crash
    detail = '' if ok else f'{STATES[state]}; code {code} bios {bios} crash {crash} {frames}'
    return chain, ok, detail


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--build', default='build/pc-eu')
    ap.add_argument('--version', default='eu')
    ap.add_argument('--only')
    ap.add_argument('--jobs', type=int, default=3)
    ap.add_argument('--frames', type=int, default=FRAMES)
    ap.add_argument('--android', action='store_true')
    args = ap.parse_args()
    globals()['FRAMES'] = args.frames
    todo = [c for c in chains() if not args.only or str(c[0]) in args.only.split(',')]
    if args.android:
        for event, battle, after in todo:
            e = env_for(event, args.version)
            print(f'story-{event:03d}-{battle}\t{FRAMES}\tKHCOM_MODE={e["KHCOM_MODE"]}\nKHCOM_KEYS={e["KHCOM_KEYS"]}')
        return 0
    with ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda c: run(ROOT / args.build, args.version, c), todo))
    bad = 0
    for (event, battle, after), ok, detail in results:
        bad += not ok
        print(f'{"ok  " if ok else "FAIL"} {event:03d} {battle:26} -> {after:36} {detail}', flush=True)
    print(f'test_event_battles {args.version}: {len(results) - bad}/{len(results)} chains')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
