"""Every KHCOM_ setting a handheld launcher exports must exist in the sources.

v3.0.1 went to the R36H without the code behind KHCOM_KMS_LISTED: the launcher asked for the panel's 60 Hz mode, nobody
listened, and the game fell back to copying over the picture on screen (torn frames)."""
from pathlib import Path
import re, subprocess, sys

ROOT = Path(__file__).resolve().parents[2]
known = set()
for folder in ('port/src', 'port/linux', 'port/portable', 'port/include', 'port/achievements', 'port/android/native', 'src'):
    for path in (ROOT / folder).rglob('*'):
        if path.suffix in ('.c', '.h', '.inc') and path.is_file():
            known |= set(re.findall(r'"(KHCOM_[A-Z0-9_]+)"', path.read_text(encoding='utf-8', errors='replace')))
known |= set(re.findall(r'KHCOM_[A-Z0-9_]+', (ROOT / 'port/linux/ReKHCoM.sh').read_text(encoding='utf-8')))
bad = []
for name in ('r36h', 'ga36', 'r36s'):
    text = (ROOT / f'port/linux/{name}/ReKHCoM.sh').read_text(encoding='utf-8')
    used = set(re.findall(r'\b(KHCOM_[A-Z0-9_]+)=', text))
    bad += [f'{name}: {key}' for key in sorted(used - known)]
print('launcher settings nobody reads:', bad or 'none')

# the listed mode: the R36H's own numbers (29 MHz, 732x512 at 77.4 Hz and 732x661 at 59.94 Hz)
unit = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
struct drm_mode_modeinfo { uint32_t clock; uint16_t hdisplay, htotal, vdisplay, vtotal; };
#include "port/linux/kms_listed.h"
int main(void) {
    struct drm_mode_modeinfo l[4] = { { 29000, 640, 732, 480, 512 }, { 29000, 640, 732, 480, 661 }, { 22464, 640, 732, 480, 512 }, { 29000, 320, 732, 240, 661 } };
    assert(KmsPickListed(&l[0], l, 4, 59.7275, 58.5, 61.5) == 1);  /* 77 Hz found: its 59.94 mode, not the slower clock */
    assert(KmsPickListed(&l[1], l, 4, 59.7275, 58.5, 61.5) == -1); /* 60 already: left alone */
    assert(KmsPickListed(&l[0], l, 1, 59.7275, 58.5, 61.5) == -1); /* nothing better */
    assert(KmsPickListed(&l[0], l + 2, 2, 59.7275, 58.5, 61.5) == -1); /* another clock or size: never */
    puts("listed mode: PASS");
    return 0;
}
'''
out = ROOT / 'build/launcher-env-test'
out.mkdir(parents=True, exist_ok=True)
(out / 'listed.c').write_text(unit, encoding='utf-8')
cc = next((ROOT.parent / 'toolchain').glob('llvm-mingw-*/bin/x86_64-w64-mingw32-clang.exe'))
subprocess.run([str(cc), '-I' + str(ROOT), str(out / 'listed.c'), '-o', str(out / 'listed.exe')], check=True)
subprocess.run([str(out / 'listed.exe')], check=True)
sys.exit(bool(bad))
