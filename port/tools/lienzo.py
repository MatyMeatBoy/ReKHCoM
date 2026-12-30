"""Continue a scene's drawing past the cartridge's map, offline (WORKFLOW_ARTE_AMPLIO.md; port_scene_canvas.h).

A layer is two arrays over its world, margin included: idx (palette index, 0 = nothing) and ref (which pixel of which
VRAM tile it is, or -1 for a pixel drawn by hand). Copying keeps the reference, so the build holds no cartridge pixel.

    from lienzo import Escena
    e = Escena(6)                          # gEventBg006: e.capas[3], [2], [1]; world coordinates in pixels
    c = e.capas[3]
    c.copia((512, 40), (440, 40, 64, 80))  # stamp: destination corner, source rectangle x, y, w, h
    c.sigue((512, 0, 400, 300), (64, 32), (384, 0, 128, 300))  # carry on by a period, from a donor rectangle
    c.pinta(mask, lambda x, y: (x % 64, y))                    # any mapping of arrays of coordinates
    e.vista(cam=(100, 60), wh=(640, 360)).save('v.png')        # what the game will show; cam: the GBA picture's corner
    e.guarda('dir')                        # <hash>-<bg>.canvas for KHCOM_CANVAS_DIR=dir

    python port/tools/lienzo.py mapa 6 out.png [--capa 3] [--rejilla] [--escala 2] [--rect x,y,w,h]
    python port/tools/lienzo.py integra dir...      # the .canvas files -> port/src/port_scene_canvas_data.inc
"""
import re
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'port/tools'))
INK, REF = 0x80000000, 0x40000000
MAP, EMPTY = 0xFFFF, 0xFFFE


def huella(entries):
    h = 2166136261
    for v in entries.ravel().tolist():
        h = ((h ^ v) * 16777619) & 0xFFFFFFFF
    return h


def comprime(data):
    out, i, n, last = bytearray(), 0, len(data), {}
    while i < n:
        at = len(out)
        out.append(0)
        flags = 0
        for b in range(8):
            if i >= n:
                break
            best = where = 0
            key = data[i:i + 4]
            if len(key) == 4:
                for p in reversed(last.get(key, ())):
                    if i - p > 65535:
                        break
                    k = 4
                    top = min(259, n - i)
                    while k < top and data[p + k] == data[i + k]:
                        k += 1
                    if k > best:
                        best, where = k, i - p
                        if k == top:
                            break
            step = best or 1
            for j in range(i, i + step):
                k4 = data[j:j + 4]
                q = last.setdefault(k4, [])
                q.append(j)
                if len(q) > 24:
                    del q[0]
            if best:
                flags |= 1 << b
                out += struct.pack('<HB', where, best - 4)
            else:
                out.append(data[i])
            i += step
        out[at] = flags
    return bytes(out)


def teselas(tiles):
    """(1024, 64) palette-less colours of the 4bpp tiles."""
    b = np.frombuffer(bytes(tiles[:32768]).ljust(32768, b'\0'), np.uint8)
    p = np.empty(65536, np.uint8)
    p[0::2], p[1::2] = b & 15, b >> 4
    return p.reshape(1024, 64)


class Capa:
    def __init__(self, bg, entries, tiles, margen):
        self.bg, self.e, self.m = bg, np.array(entries, np.uint16), margen
        self.t = teselas(tiles)
        self.H, self.W = (v * 8 for v in self.e.shape)
        self.hash = huella(self.e)
        h, w = self.H + 2 * margen, self.W + 2 * margen
        self.idx, self.ref = np.zeros((h, w), np.uint8), np.full((h, w), -1, np.int32)
        yy, xx = np.mgrid[0:self.H, 0:self.W]
        en = self.e[yy >> 3, xx >> 3].astype(np.int32)
        fx = np.where(en & 0x400, 7 - (xx & 7), xx & 7)
        fy = np.where(en & 0x800, 7 - (yy & 7), yy & 7)
        r = (en & 1023) << 6 | fy << 3 | fx
        ci = self.t.ravel()[r]
        s = slice(margen, margen + self.H), slice(margen, margen + self.W)
        self.idx[s] = np.where(ci, (en >> 12) * 16 + ci, 0)
        self.ref[s] = r
        self.base_idx, self.base_ref = self.idx.copy(), self.ref.copy()

    # world coordinates everywhere below; the margin is only an array offset
    def rejilla(self, rect):
        x, y, w, h = rect
        yy, xx = np.mgrid[y:y + h, x:x + w]
        return xx, yy

    def _dentro(self, x, y):
        return (x >= -self.m) & (y >= -self.m) & (x < self.W + self.m) & (y < self.H + self.m)

    def pinta(self, donde, fn, transparente=True, solo_vacio=False):
        """donde: rectangle or world-sized mask (self.mascara()). fn(x, y) -> source x, y arrays (world). With
        transparente, an empty source pixel leaves what was there; solo_vacio paints only over empty pixels."""
        if isinstance(donde, tuple):
            xx, yy = self.rejilla(donde)
            xx, yy = xx.ravel(), yy.ravel()
        else:
            yy, xx = np.nonzero(donde)
            xx, yy = xx - self.m, yy - self.m
        ok = self._dentro(xx, yy)
        xx, yy = xx[ok], yy[ok]
        sx, sy = fn(xx, yy)
        sx, sy = np.asarray(sx).astype(int), np.asarray(sy).astype(int)
        sx, sy = np.broadcast_to(sx, xx.shape), np.broadcast_to(sy, yy.shape)
        ok = self._dentro(sx, sy)
        xx, yy, sx, sy = xx[ok], yy[ok], sx[ok], sy[ok]
        i, r = self.idx[sy + self.m, sx + self.m], self.ref[sy + self.m, sx + self.m]
        k = np.ones(len(i), bool)
        if transparente:
            k &= i > 0
        if solo_vacio:
            k &= self.idx[yy + self.m, xx + self.m] == 0
        self.idx[yy[k] + self.m, xx[k] + self.m] = i[k]
        self.ref[yy[k] + self.m, xx[k] + self.m] = r[k]
        return self

    def copia(self, a, de, voltea_x=False, transparente=True, solo_vacio=False):
        x, y, w, h = de
        return self.pinta((a[0], a[1], w, h), lambda X, Y: (x + (w - 1 - (X - a[0]) if voltea_x else X - a[0]),
                                                            y + Y - a[1]), transparente, solo_vacio)

    def sigue(self, donde, periodo, donante, transparente=True, solo_vacio=False):
        """Each pixel steps by the period vector until it falls in the donor rectangle (tried along x, or along y
        when the period has no x). The donor should be exactly one period long on that axis."""
        px, py = periodo
        x, y, w, h = donante

        def fn(X, Y):
            k = (X - x) // px if px else (Y - y) // py
            return X - k * px, Y - k * py
        return self.pinta(donde, fn, transparente, solo_vacio)

    def mascara(self, fn=None):
        """A mask over the whole array; fn(x, y) of world coordinate arrays."""
        yy, xx = np.mgrid[0:self.idx.shape[0], 0:self.idx.shape[1]]
        return np.ones(self.idx.shape, bool) if fn is None else np.asarray(fn(xx - self.m, yy - self.m), bool)

    def fuera(self):
        return self.mascara(lambda x, y: (x < 0) | (y < 0) | (x >= self.W) | (y >= self.H))

    def borra(self, donde):
        if isinstance(donde, tuple):
            x, y, w, h = donde
            donde = self.mascara(lambda X, Y: (X >= x) & (X < x + w) & (Y >= y) & (Y < y + h))
        self.idx[donde], self.ref[donde] = 0, -1
        return self

    def pon(self, x, y, indice):
        """One hand-drawn pixel: palette index (bank * 16 + colour)."""
        self.idx[y + self.m, x + self.m], self.ref[y + self.m, x + self.m] = indice, -1

    def lee(self, x, y):
        return int(self.idx[y + self.m, x + self.m])

    def exporta(self, todo=False):
        """The .canvas bytes, or None when nothing past the map was drawn. Cells inside the map stay the map's unless
        changed (they are drawn only beside the GBA picture; a changed one would jump as the camera passes)."""
        m = self.m // 8
        H, W = self.idx.shape[0] // 8, self.idx.shape[1] // 8
        I = self.idx.reshape(H, 8, W, 8).swapaxes(1, 2).reshape(H * W, 64)
        R = self.ref.reshape(H, 8, W, 8).swapaxes(1, 2).reshape(H * W, 64)
        same = ((self.idx == self.base_idx) & ((self.idx == 0) | (self.ref == self.base_ref))) \
            .reshape(H, 8, W, 8).swapaxes(1, 2).reshape(H * W, 64).all(1)
        cy, cx = np.divmod(np.arange(H * W), W)
        inside = (cy >= m) & (cy < m + self.e.shape[0]) & (cx >= m) & (cx < m + self.e.shape[1])
        kind, cell = np.zeros(H * W, np.uint16), np.zeros(H * W, np.uint16)
        look = {}
        pos = np.arange(64)
        for f in range(4):
            q = pos ^ (7 if f & 1 else 0) ^ (56 if f & 2 else 0)
            for t in range(1024):
                look.setdefault(self.t[t][q].tobytes(), t | f << 10)
        extra, seen = [], {}
        for i in range(H * W):
            if inside[i] and same[i]:
                kind[i] = MAP
                continue
            v = I[i]
            if not v.any():
                kind[i] = EMPTY
                continue
            pals = np.unique(v[v > 0] >> 4)
            # the very tile it came from, first: an animated tile keeps moving
            r = R[i]
            if len(pals) == 1:
                k = np.where(v > 0, v & 15, 0).astype(np.uint8)
                j = int(np.argmax(v > 0))
                if r[j] >= 0:
                    t, flip = int(r[j]) >> 6, (int(r[j]) & 63) ^ j
                    if flip in (0, 7, 56, 63):
                        ent = t | (0x400 if flip & 7 else 0) | (0x800 if flip & 56 else 0)
                        if (self.t[t][pos ^ flip] == k).all():
                            cell[i] = ent | int(pals[0]) << 12
                            continue
                hit = look.get(k.tobytes())
                if hit is not None:
                    cell[i] = hit | int(pals[0]) << 12
                    continue
            px = np.where(v == 0, 0, np.where(r >= 0, REF | (v.astype(np.int64) >> 4) << 16 | r,
                                              INK | v.astype(np.int64))).astype(np.uint32)
            key = px.tobytes()
            if key not in seen:
                seen[key] = len(extra) + 1
                extra.append(key)
            kind[i] = seen[key]
        if (kind == MAP).sum() == inside.sum() and not ((kind != EMPTY) & ~inside).any() and not todo:
            return None
        assert len(extra) < 0xFF00, 'too many extra tiles: %d' % len(extra)
        raw = cell.tobytes() + kind.tobytes() + b''.join(extra)
        z = comprime(raw)
        self.informe = dict(celdas=W * H, extra=len(extra), bytes=len(z), ram=len(raw))
        return b'KHCV' + struct.pack('<I5hHI', self.hash, self.bg, -m, -m, W, H, len(extra), len(z)) + z


class Escena:
    def __init__(self, n, margen=560, rom='B8CP'):
        assert margen % 8 == 0
        import scene_tile_data as s
        s.ROM = (ROOT / f'roms/{rom}.gba').read_bytes()
        syms = next(p for p in (ROOT / 'build/eu/pc/rom_symbols.s', ROOT.parent / 'v311/build/eu/pc/rom_symbols.s')
                    if p.is_file()).read_text()
        b = s.load_bg(int(re.search(r'\.set _gEventBg%03d, (0x[0-9a-fA-F]+)' % n, syms)[1], 16))
        self.n, self.colores = n, np.array(b['colors'], np.uint8)
        self.capas = {}
        for bg in (3, 2, 1):
            g = b['bg%d' % bg]
            if g:
                self.capas[bg] = Capa(bg, g, b['tiles2'] if bg == 1 and b['tiles2'] else b['tiles'], margen)
        self.fondo = tuple(int(v) for v in self.colores[0])

    def imagen(self, rect, capas=(3, 2, 1), vacio=None):
        """World rectangle x, y, w, h, the layers one over another (BG1 in front)."""
        x, y, w, h = rect
        out = np.empty((h, w, 3), np.uint8)
        out[:] = self.fondo if vacio is None else vacio
        for bg in (3, 2, 1):
            c = self.capas.get(bg)
            if c is None or bg not in capas:
                continue
            yy, xx = np.mgrid[y:y + h, x:x + w]
            ok = c._dentro(xx, yy)
            i = np.zeros((h, w), np.uint8)
            i[ok] = c.idx[yy[ok] + c.m, xx[ok] + c.m]
            out[i > 0] = self.colores[i[i > 0]]
        return Image.fromarray(out)

    def vista(self, cam, wh=(640, 360), capas=(3, 2, 1), marco=True, escala=1):
        """The game's view with its GBA picture's corner at cam (all layers at the same scroll: parallax is not)."""
        w, h = wh
        im = self.imagen((cam[0] - (w - 240) // 2, cam[1] - (h - 160) // 2, w, h), capas)
        im = im.resize((w * escala, h * escala), Image.NEAREST)
        if marco:
            a, b = (w - 240) // 2 * escala, (h - 160) // 2 * escala
            ImageDraw.Draw(im).rectangle((a - 1, b - 1, a + 240 * escala, b + 160 * escala), outline=(255, 0, 0))
        return im

    def plano(self, rect=None, capas=(3, 2, 1), escala=2, rejilla=True, vacio=(90, 0, 90)):
        """A map to work from: tile grid and pixel coordinates every 32, the map's own edge in red."""
        c = next(iter(self.capas.values()))
        x, y, w, h = rect or (-64, -64, c.W + 128, c.H + 128)
        im = self.imagen((x, y, w, h), capas, vacio).resize((w * escala, h * escala), Image.NEAREST)
        d = ImageDraw.Draw(im)
        if rejilla:
            for v in range(-(-x // 32) * 32, x + w, 32):
                d.line(((v - x) * escala, 0, (v - x) * escala, im.height), fill=(255, 255, 0))
                d.text(((v - x) * escala + 2, 1), str(v), fill=(255, 255, 255), stroke_width=1, stroke_fill=(0, 0, 0))
            for v in range(-(-y // 32) * 32, y + h, 32):
                d.line((0, (v - y) * escala, im.width, (v - y) * escala), fill=(255, 255, 0))
                d.text((2, (v - y) * escala + 1), str(v), fill=(255, 255, 255), stroke_width=1, stroke_fill=(0, 0, 0))
        d.rectangle(((0 - x) * escala, (0 - y) * escala, (c.W - x) * escala, (c.H - y) * escala), outline=(255, 0, 0))
        return im

    def guarda(self, carpeta):
        carpeta = Path(carpeta)
        carpeta.mkdir(parents=True, exist_ok=True)
        for bg, c in self.capas.items():
            d = c.exporta()
            p = carpeta / ('%08x-%d.canvas' % (c.hash, bg))
            if d is None:
                p.unlink(missing_ok=True)
                continue
            p.write_bytes(d)
            print('bg%d %08x' % (bg, c.hash), c.informe)


def carga_dump(e, carpeta):
    """Start from what the game shows today: layer<bg>.dump of KHCOM_CANVASDUMP=<frame>:<margin>."""
    for bg, c in e.capas.items():
        p = Path(carpeta) / ('layer%d.dump' % bg)
        if not p.is_file():
            continue
        d = p.read_bytes()
        h, b, ox, oy, w, hh = struct.unpack_from('<I5i', d)
        assert h == c.hash, 'the dump is of another map: %08x, not %08x' % (h, c.hash)
        a = np.frombuffer(d, np.uint32, w * hh, 24).reshape(hh, w)
        m = min(c.m, -ox)
        v = a[-oy - m:-oy + c.H + m, -ox - m:-ox + c.W + m]
        r = (v & 0xFFFF).astype(np.int32)
        ci = c.t.ravel()[r]
        i = np.where((v & REF > 0) & (ci > 0), ((v >> 16) & 15) * 16 + ci, 0).astype(np.uint8)
        s = slice(c.m - m, c.m + c.H + m), slice(c.m - m, c.m + c.W + m)
        c.idx[s], c.ref[s] = i, np.where(i > 0, r, -1)
        y, x = slice(c.m, c.m + c.H), slice(c.m, c.m + c.W)
        c.idx[y, x], c.ref[y, x] = c.base_idx[y, x], c.base_ref[y, x]
    return e


def integra(carpetas):
    files = {}
    for d in carpetas:
        for p in sorted(Path(d).glob('*.canvas')):
            files[p.name] = p
    out, rows = ['/* Generated by port/tools/lienzo.py */'], []
    for name, p in sorted(files.items()):
        d = p.read_bytes()
        h, bg, ox, oy, cw, ch, ex, n = struct.unpack_from('<I5hHI', d, 4)
        z = d[24:24 + n]
        ev = int(name[:-7].split('-')[2]) if name.count('-') == 2 else -1  # <hash>-<bg>[-<event>].canvas
        sym = 'kCanvas_%08x_%d' % (h, bg) + ('_%03d' % ev if ev >= 0 else '')
        out.append('static const uint8_t %s[] = {' % sym)
        out += [','.join(map(str, z[i:i + 32])) + ',' for i in range(0, len(z), 32)]
        out.append('};')
        rows.append('    { 0x%08xu, %d, %d, %d, %d, %d, %d, %d, %d, %s },' % (h, ev, bg, ox, oy, cw, ch, ex, n, sym))
    out.append('static const PortSceneCanvas kSceneCanvases[] = {')
    out += rows or ['    { 0, -1, 0, 0, 0, 0, 0, 0, 0, NULL }']
    out.append('};')
    (ROOT / 'port/src/port_scene_canvas_data.inc').write_text('\n'.join(out) + '\n', newline='\n')
    print(len(rows), 'canvases')


if __name__ == '__main__':
    if sys.argv[1] == 'integra':
        integra(sys.argv[2:])
    else:
        import argparse
        p = argparse.ArgumentParser()
        p.add_argument('orden')
        p.add_argument('n', type=int)
        p.add_argument('salida')
        p.add_argument('--capa', type=int)
        p.add_argument('--rejilla', action='store_true')
        p.add_argument('--escala', type=int, default=2)
        p.add_argument('--rect', help='--rect=-30,0,200,160')
        a = p.parse_args()
        e = Escena(a.n)
        im = e.plano(tuple(map(int, a.rect.split(','))) if a.rect else None, (a.capa,) if a.capa else (3, 2, 1),
                     a.escala, a.rejilla)
        im.save(a.salida)
        print(a.salida, im.size, {b: ('%08x' % c.hash, c.W, c.H) for b, c in e.capas.items()})
