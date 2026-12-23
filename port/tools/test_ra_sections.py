"""The extra achievement lists: the converter (gen_ra_section.py) on a made-up set, and, with a C compiler (CC), the
section table, the progress files and the mark of a game (port/achievements/ra_sections.inc) in their real code.
No ROM, account, network or game build. `python test_ra_sections.py Converter` needs no compiler."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from PIL import Image

import gen_ra_section as gen

ROOT = Path(__file__).resolve().parents[2]
C_TEST = r'''
#include <assert.h>
#include "offline_achievements.c"
static KhRun Run(unsigned flags, int rank) { KhRun r; r.flags = flags; r.rank = rank; return r; }
int main(int argc, char** argv) {
    enum { S = KH_RUN_STARTED, R = KH_RUN_RECOM, B = KH_RUN_BROKEN };
    static KhRunStore store, again;
    static KhSectionState state, read;
    KhRun run;
    KhRaRule rule = { KH_RULE_LEVEL, 5, 0, -1, 2, 10 };
    unsigned gba1 = KhSectionAt(KH_SECTION_40413)->need, proud1 = KhSectionAt(KH_SECTION_21479)->need;
    int i;
    assert(argc == 3);
    for (i = 0; i < KH_SECTION_COUNT; ++i) assert(KhSectionAt(i)->count <= KH_SECTION_MAX);
    assert(!KhSectionAt(-1) && !KhSectionAt(KH_SECTION_COUNT) && KhSectionVisible(KH_SECTION_768));
    /* one Re:CoM list at a time */
    assert(KhSectionVisible(KH_SECTION_RECOM_OWN) == !KhSectionVisible(KH_SECTION_19290));
    assert(KhRecomOwnRetired() == KhSectionVisible(KH_SECTION_19290));

    run = Run(S, 1); assert(KhRunMeets(&run, gba1, 1) && !KhRunMeets(&run, gba1, 2) && !KhRunMeets(&run, proud1, 1));
    run = Run(0, 2); assert(!KhRunMeets(&run, gba1, 1) && KhRunMeets(&run, 0, 50)); /* a game from before the mark */
    run = Run(S | B, 2); assert(!KhRunMeets(&run, gba1, 1));
    run = Run(S | R, 2); assert(KhRunMeets(&run, proud1, 1) && !KhRunMeets(&run, gba1, 1));
    run = Run(S | R, 1); assert(!KhRunMeets(&run, proud1, 1)); /* it was lowered once */
    run = Run(S | R, 2); assert(!KhRunMeets(&run, KH_NEED_UNDECIDED, 1));
    assert(KhRunMeetsRule(&run, &rule, 10) && !KhRunMeetsRule(&run, &rule, 11));
    run.rank = 1; assert(!KhRunMeetsRule(&run, &rule, 5));

    assert(KhRunPrint(0, "ab", 2) == KhRunPrint(KhRunPrint(0, "a", 1), "b", 1) && KhRunPrint(0, "ab", 2) != KhRunPrint(0, "ba", 2));
    KhRunsLoad(&store, argv[1]); assert(store.count == 0 && !KhRunFind(&store, 7).flags);
    run = Run(S | R, 2); KhRunPut(&store, 0xfedcba9876543210ull, &run);
    run = Run(S, 1); KhRunPut(&store, 8, &run);
    assert(KhRunsSave(&store, argv[1])); KhRunsLoad(&again, argv[1]);
    assert(again.count == 2 && KhRunFind(&again, 0xfedcba9876543210ull).flags == (S | R) && KhRunFind(&again, 8).rank == 1);
    /* the same saved state twice: only what both allow */
    run = Run(S | R, 0); KhRunPut(&again, 0xfedcba9876543210ull, &run);
    assert(again.count == 2 && KhRunFind(&again, 0xfedcba9876543210ull).rank == 0);
    run = Run(S | B, 1); KhRunPut(&again, 8, &run); assert(KhRunFind(&again, 8).flags & B);
    run = Run(0, 0); KhRunPut(&again, 8, &run); assert(!KhRunFind(&again, 8).flags);
    run = Run(S, 1); KhRunPut(&again, 8, &run); assert(!KhRunFind(&again, 8).flags); /* and it stays so */
    for (i = 0; i < KH_RUNS_MAX + 5; ++i) KhRunPut(&again, 1000 + i, &run);
    assert(again.count == KH_RUNS_MAX && KhRunFind(&again, 1000 + KH_RUNS_MAX + 4).flags == S && !KhRunFind(&again, 1000).flags);

    memset(&state, 0, sizeof(state)); state.when[3] = 77;
    assert(KhSectionSave(KH_SECTION_768, &state, argv[2]) && KhSectionLoad(KH_SECTION_768, &read, argv[2]));
    assert(read.when[3] == 77 && !read.when[2]);
    puts("sections PASS");
    return 0;
}
'''


def achievement(ident, flags=3, definition='0xH0422ce=1', **more):
    return {'ID': ident, 'Title': f'Title "{ident}"', 'Description': 'Do it.', 'Points': 5, 'Type': None,
            'MemAddr': definition, 'BadgeName': str(ident), 'Flags': flags, **more}


class Converter(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name) / 'tree'
        self.set = Path(temporary.name) / 'set'
        (self.root / 'port/achievements/ra_sets').mkdir(parents=True)
        (self.root / 'port/achievements/ra_rules').mkdir()
        (self.root / 'port/assets/achievements').mkdir(parents=True)
        (self.set / 'badges').mkdir(parents=True)
        self.atlas = self.root / 'port/assets/achievements/badges.png'
        Image.new('RGBA', (640, 640), (1, 2, 3, 255)).save(self.atlas)

    def give(self, ident, achievements, rules):
        (self.set / 'logros.json').write_text(json.dumps({'game_id': ident, 'Token': 'SECRET', 'achievements': achievements}))
        for a in achievements:
            Image.new('RGBA', (64, 64), (200, a['ID'] % 256, 0, 255)).save(self.set / f'badges/{a["ID"]}.png')
        (self.root / f'port/achievements/ra_rules/{ident}.json').write_text(json.dumps(rules))

    def run_tool(self, ident, *more):
        gen.main([str(ident), '--set', str(self.set), '--root', str(self.root), *more])

    def refused(self, ident, *more):
        with self.assertRaises(SystemExit) as stop:
            self.run_tool(ident, *(more or ('--check',)))
        self.assertIsInstance(stop.exception.code, str)
        return stop.exception.code

    def test_rules_set(self):
        self.give(19290, [achievement(30, UserToken='SECRET'), achievement(20), achievement(40), achievement(50, flags=5)], {
            '20': {'rule': 'boss', 'a': 'BATTLE_GUARD_ARMOR', 'who': 'sora', 'rank': 'proud'},
            '30': {'rule': 'world', 'a': 'WORLD_AGRABAH'}, '40': {'left_out': 'a PS2 */ minigame'}})
        self.assertIn('credited', self.refused(19290, '--authors', ' '))
        self.run_tool(19290, '--authors', 'Somebody')
        text = (self.root / 'port/achievements/ra_sets/set_19290.inc').read_text(encoding='utf-8')
        for part in ('KH_RA_19290_COUNT 2', 'Somebody', '{ KH_RULE_BOSS, 148, 0, 0, 2, 0 }', '{ KH_RULE_WORLD, 1, 0, -1, 0, 0 }',
                     'a PS2 * / minigame', 'Title \\"20\\"'):
            self.assertIn(part, text)
        for part in ('SECRET', '0xH0422ce', '50u'):  # no account data, no PS2 trigger, no unofficial achievement
            self.assertNotIn(part, text)
        self.assertLess(text.index('20u'), text.index('30u'))
        with Image.open(self.atlas) as atlas:
            self.assertEqual(atlas.size, (640, 11 * 64))
            self.assertEqual(atlas.getpixel((5, 5)), (1, 2, 3, 255))
            self.assertEqual(atlas.getpixel((70, 645)), (200, 30, 0, 255))

    def test_second_set_and_again(self):
        for ident in (21479, 40413, 21479):
            self.give(ident, [achievement(20)], {'20': {'trigger': 'same-memory'} if ident == 40413 else {'rule': 'story', 'a': 0}})
            self.run_tool(ident, '--authors', 'Somebody')
        cells = (self.root / 'port/achievements/ra_sets/cells.inc').read_text(encoding='utf-8')
        self.assertIn('KH_RA_40413_CELL 100', cells)
        self.assertIn('KH_RA_21479_CELL 110', cells)
        with Image.open(self.atlas) as atlas:
            self.assertEqual(atlas.size, (640, 12 * 64))

    def test_refusals(self):
        self.give(19290, [achievement(20)], {})
        self.assertIn('without a decision', self.refused(19290))
        self.assertIn('not 21479', self.refused(21479))
        for rule in ({'rule': 'boss', 'a': 'BATTLE_NOBODY'}, {'rule': 'boss', 'a': 'BATTLE_SHADOW_100'}, {'rule': 'boss'}, {'rule': 'magic', 'a': 1}, {'left_out': ' '},
                     {'rule': 'level', 'a': 200}, {'rule': 'level', 'a': 5, 'b': 6}, {'rule': 'story', 'a': 0, 'rank': 'hard'}):
            self.give(19290, [achievement(20)], {'20': rule})
            self.refused(19290)
        self.give(19290, [achievement(20)], {'20': {'rule': 'story', 'a': 0}, '21': {'left_out': 'x'}})
        self.assertIn('not in the set', self.refused(19290))
        self.give(19290, [achievement(20)], {'20': {'rule': 'story', 'a': 0}})
        (self.set / 'badges/20.png').unlink()
        self.assertIn('badge missing', self.refused(19290))

    def test_memory_of_the_cartridge(self):
        same, level = {'20': {'trigger': 'same-memory'}}, '0xH0422c8=1'
        self.give(40413, [achievement(20)], same)
        self.run_tool(40413, '--check')
        self.give(40413, [achievement(20, definition=level)], same)
        self.assertIn('0x422c8', self.refused(40413))
        self.give(40413, [achievement(20, definition=level)], {'20': {'trigger': 'verified', 'how': 'GameState layout'}})
        self.run_tool(40413, '--check')
        self.assertEqual(gen.reads('I:0xW000010_0x 000004=1S0xH000020>d0xH000020'),
                         {((), 16), ((), 17), ((), 18), (('0xW000010',), 4), (('0xW000010',), 5), ((), 32)})


class Sections(unittest.TestCase):
    def test_c(self):
        compiler = os.environ.get('CC', 'clang')
        if not shutil.which(compiler):
            self.skipTest('no C compiler (CC)')
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / 't.c').write_text(C_TEST, encoding='utf-8')
            subprocess.run([compiler, '-std=c99', '-D_CRT_SECURE_NO_WARNINGS', '-I', str(ROOT / 'port/achievements'),
                            str(directory / 't.c'), '-o', str(directory / 't.exe')], check=True)
            subprocess.run([str(directory / 't.exe'), str(directory / 'runs.dat'), str(directory / 'progress.dat')], check=True)


if __name__ == '__main__':
    unittest.main()
