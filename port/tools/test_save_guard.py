"""The production SRAM code against damaged save files: empty, cut short, all zeros. Real temporary files; no ROM,
installed save or game build. CC selects a C compiler."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import test_save_bank_flush as flush

ROOT = Path(__file__).resolve().parents[2]
SOURCES = ['port/src/port_memory.c', 'port/android/native/port_memory_android.c']
GOOD, OLD, NEW = b'\x11' * 65536, b'\x44' * 65536, b'\x33' * 65536
BLOCKS = [(0x10, 0x40), (0x90, 0xF14), (0x1EC0, 0x418), (0x26F0, 0x418), (0x2F20, 0xF14), (0x4D48, 0xF14)]


def game_save(value, blocks=range(6)):
    """A save as src/save.c writes it: signature, checksum and data, twice."""
    out = bytearray(b'\xff' * 65536)
    for i in blocks:
        at, size = BLOCKS[i]
        block = bytearray(b'KHCOM_BACKUP_VER00000013' + bytes(2) + bytes([value]) * (size - 26))
        total = sum(int.from_bytes(block[k:k + 2], 'little') for k in range(0, size, 2))
        total = (total & 0xFFFF) + (total >> 16)
        block[24:26] = (~(total + (total >> 16)) & 0xFFFF).to_bytes(2, 'little')
        out[at:at + 2 * size] = block * 2
    return bytes(out)


def spoil(save, block, copies=2):
    out = bytearray(save)
    at, size = BLOCKS[block]
    for copy in range(copies):
        out[at + copy * size + 40] ^= 0x5A
    return bytes(out)


MAIN = r'''
int main(int argc,char**argv) {
    (void)PortUiSaved;(void)PortRebelEditedSave;(void)PortUiNotice;(void)ChangeBank;(void)argc;
    PortSramLoad();printf("%d\n",memory[0]);
    if(!strcmp(argv[1],"save")){memset(memory,0x33,sizeof(memory));PortSramSyncIfDirty();}
    return 0;
}
'''


class SaveGuardTests(unittest.TestCase):
    def test_damaged_files(self):
        ui = 'static void ChangeBank(int dir) {(void)dir;(void)Wrap;(void)PortDebugModeAvailable;(void)PortConfigSave;' \
             '(void)BankCopy;(void)PortConfigLoad;(void)PortVideoApplyConfig;(void)Lang;(void)failedLogs;}\n'
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            for index, path in enumerate(SOURCES):
                source = (ROOT / path).read_text(encoding='utf-8')
                source = source[source.index('/* The bank the SRAM was loaded from'):]
                exe, code = directory / f'g{index}.exe', directory / f'g{index}.c'
                code.write_text(flush.PREAMBLE + source + ui + MAIN, encoding='utf-8')
                subprocess.run([os.environ.get('CC', 'clang'), '-std=c99', '-I', str(ROOT / 'port/include'), str(code),
                                '-o', str(exe)], check=True)

                def play(name, save, bak=None, action='save'):
                    work = directory / f'{index}-{name}'
                    work.mkdir()
                    if save is not None:
                        (work / 'kh_com.sav').write_bytes(save)
                    if bak is not None:
                        (work / 'kh_com.sav.bak').write_bytes(bak)
                    out = subprocess.run([str(exe), action], cwd=work, capture_output=True, text=True, timeout=15)
                    self.assertEqual(out.returncode, 0, out.stderr)
                    files = {p.name: p.read_bytes() for p in work.iterdir()}
                    return int(out.stdout), files

                for name, damaged in {'empty': b'', 'cut': GOOD[:5000], 'cut2': GOOD[:40000], 'zeros': bytes(65536)}.items():
                    with self.subTest(source=path, damaged=name):
                        first, files = play(name, damaged, OLD)
                        self.assertEqual(first, 0x44, 'the .bak is loaded')
                        self.assertEqual(files['kh_com.sav.damaged'], damaged)
                        self.assertEqual(files['kh_com.sav.bak'], OLD)
                        self.assertEqual(files['kh_com.sav'], NEW)
                        first, files = play(name + '-look', damaged, OLD, 'look')
                        self.assertEqual((first, files.get('kh_com.sav')), (0x44, OLD), 'closed without saving: still there next time')
                        first, files = play(name + '-alone', damaged)
                        self.assertEqual(first, 0xFF)
                        self.assertEqual(files['kh_com.sav.damaged'], damaged, 'never written over')
                now, before = game_save(7), game_save(9)
                with self.subTest(source=path, case='whole file, spoiled inside'):
                    rubbish = bytes(b ^ 0x5A for b in now)
                    _, files = play('rubbish', rubbish, before)
                    self.assertEqual(files['kh_com.sav.damaged'], rubbish)
                    for at, size in BLOCKS:
                        self.assertEqual(files['kh_com.sav.bak'][at:at + 2 * size], before[at:at + 2 * size])
                    _, files = play('rubbish-look', rubbish, before, 'look')
                    self.assertEqual(files['kh_com.sav.bak'], before)
                    for block, (at, size) in enumerate(BLOCKS):
                        bad = spoil(now, block)
                        _, files = play(f'part{block}', bad, before, 'look')
                        self.assertEqual(files['kh_com.sav'], now[:at] + before[at:at + 2 * size] + now[at + 2 * size:],
                                         'only the damaged part goes back')
                        self.assertEqual(files['kh_com.sav.damaged'], bad)
                    zeroed = now[:0x10] + bytes(0x80) + now[0x90:]
                    _, files = play('zero-header', zeroed, before, 'look')
                    self.assertEqual(files['kh_com.sav'], now[:0x10] + before[0x10:0x90] + now[0x90:])
                with self.subTest(source=path, case='nothing to mend'):
                    erased = bytearray(now)
                    erased[0x90:0x90 + 2 * 0xF14] = bytes(2 * 0xF14)  # a quick save already resumed: must not come back
                    for name, save, bak in (('one-copy', spoil(now, 4, 1), before), ('erased', bytes(erased), before),
                                            ('never', game_save(7, [0, 4]), before), ('no-bak', spoil(now, 4), None),
                                            ('bad-bak', spoil(now, 4), spoil(before, 4))):
                        _, files = play(name, save, bak, 'look')
                        self.assertEqual(files, {'kh_com.sav': save, **({'kh_com.sav.bak': bak} if bak else {})}, name)
                with self.subTest(source=path, case='healthy'):
                    first, files = play('healthy', GOOD)
                    self.assertEqual((first, files), (0x11, {'kh_com.sav': NEW, 'kh_com.sav.bak': GOOD}))
                    first, files = play('untouched', GOOD, OLD, 'look')
                    self.assertEqual((first, files), (0x11, {'kh_com.sav': GOOD, 'kh_com.sav.bak': OLD}))
                    first, files = play('half', GOOD[:32768], None, 'look')
                    self.assertEqual((first, files), (0x11, {'kh_com.sav': GOOD[:32768]}))
                    first, files = play('none', None)
                    self.assertEqual((first, files), (0xFF, {'kh_com.sav': NEW}))


if __name__ == '__main__':
    unittest.main()
