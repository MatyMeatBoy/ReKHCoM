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
