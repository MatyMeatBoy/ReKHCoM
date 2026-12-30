#ifndef PORT_SCENE_CANVAS_H
#define PORT_SCENE_CANVAS_H
#include <stdint.h>

/* A scene layer's drawing past the cartridge's map, laid out cell by cell (port/tools/lienzo.py). A cell names a tile
 * the scene already has in VRAM (a GBA map entry), or an extra tile whose pixels point at pixels of those tiles or
 * at a palette index. No cartridge pixel is stored, and palettes and tile animations stay live. */
typedef struct PortSceneCanvas {
    uint32_t hash; /* HashWorldMap of the layer it continues */
    int16_t event; /* the scene it is for (its number in event_ids.h), or -1: every scene with that map */
    int16_t bg, ox, oy, cw, ch; /* origin and size in tiles; the map's own corner is 0,0 */
    uint16_t extras;
    uint32_t packed;
    const uint8_t* data;
} PortSceneCanvas;

typedef struct PortCanvasView {
    const PortSceneCanvas* canvas;
    const uint16_t* cells; /* map entries */
    const uint16_t* kind;  /* CANVAS_TILE, an extra tile's number + 1, CANVAS_MAP or CANVAS_EMPTY */
    const uint32_t* extra; /* 64 per extra tile */
} PortCanvasView;

enum { CANVAS_TILE = 0, CANVAS_EMPTY = 0xFFFE, CANVAS_MAP = 0xFFFF };
#define CANVAS_INK 0x80000000u /* | palette index (bank * 16 + colour) */
#define CANVAS_REF 0x40000000u /* | bank << 16 | tile << 6 | y * 8 + x */

/* The layer's canvas ready to read (the scene's own first), or NULL. Main thread only (it unpacks); slot is the layer number. */
const PortCanvasView* PortSceneCanvasFind(int slot, uint32_t hash, int bg, int event);

/* The cell's kind at a tile of the layer's world; past the canvas its outer 8 columns or rows go on. */
static inline int PortCanvasCell(const PortCanvasView* v, int tx, int ty) {
    int w = v->canvas->cw, h = v->canvas->ch;
    tx -= v->canvas->ox;
    ty -= v->canvas->oy;
    if (tx < 0 || tx >= w || ty < 0 || ty >= h) return -1;
    return ty * w + tx;
}
#endif
