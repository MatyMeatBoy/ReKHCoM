/* Ursula's arena in the wide view (Preliminar V2 of the boss arenas, waits for the user's approval).
 * BATTLE_SCENERY_AUDIT.md #6: the floor ends above the wide view's bottom, and Ursula shows twice beside the picture.
 *
 * The cave (gBosUrsulaBgMap0..3, 512x512) already spans the whole map's width, so sideways it goes on by itself. Below
 * its floor the map has its own continuation in its first rows (the floor's spiky edge, then the red glow, rows 0..63
 * of the map); further down that glow stays. Ursula (her four body maps, one block of her own layer) is one: outside
 * the picture only the copy nearest the picture is drawn. Source tiles stay in the user's ROM. */
#include "port/port.h"
#include "port/port_battle_backdrop.h"

extern const uint16_t gBosUrsulaBgMap0[], gBosUrsulaBgMap1[], gBosUrsulaBgMap2[], gBosUrsulaBgMap3[];
extern const uint16_t gBosUrsulaLeftMap[], gBosUrsulaRightMap[], gBosUrsulaHurtLeftMap[], gBosUrsulaHurtRightMap[];
extern const uint8_t gBosUrsulaBgTiles[];

#define BELOW_ROWS 64 /* the map's rows 0..63: what lies under the floor */

static int FloorDiv(int a, int b) {
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

static int SourceIndex(int x, int y) {
    static const uint16_t* const maps[4] = { gBosUrsulaBgMap0, gBosUrsulaBgMap1, gBosUrsulaBgMap2, gBosUrsulaBgMap3 };
    const uint16_t* block;
    unsigned entry;
    int px, py;
    x &= 511;
    y &= 511;
    block = maps[(y >> 8) * 2 + (x >> 8)];
    entry = block[((y & 255) >> 3) * 32 + ((x & 255) >> 3)];
    px = x & 7;
    py = y & 7;
    if (entry & 0x400) px = 7 - px;
    if (entry & 0x800) py = 7 - py;
    px = (gBosUrsulaBgTiles[(entry & 1023) * 32 + py * 4 + px / 2] >> ((px & 1) * 4)) & 15;
    return px ? (int)(entry >> 12) * 16 + px : 0;
}

/* 1 the cave, 2 Ursula's own layer, 0 neither. Her layer is a grid of w x h blocks of 256 pixels (4 x 3 in battle)
   with her body in one block and empty ones around it; *bx, *by get that block. Only the first four blocks were
   looked at, so her layer was never recognised: outside the picture the map's 512-pixel wrap then drew a second
   piece of her body over the floor (the user's report on the GA36, 30/11). */
int PortUrsulaLayer(const void* const* maps, int w, int h, int* bx, int* by) {
    int i;
    if (!maps)
        return 0;
    if (w >= 2 && h >= 2 && maps[0] == gBosUrsulaBgMap0 && maps[1] == gBosUrsulaBgMap1 &&
        maps[w] == gBosUrsulaBgMap2 && maps[w + 1] == gBosUrsulaBgMap3)
        return 1;
    if (maps[0] == gBosUrsulaBgMap0 && maps[1] == gBosUrsulaBgMap1 && maps[2] == gBosUrsulaBgMap2 &&
        maps[3] == gBosUrsulaBgMap3)
        return 1;
    if (w <= 0 || h <= 0 || w * h > 64)
        return 0;
    for (i = 0; i < w * h; i++)
        if (maps[i] == gBosUrsulaLeftMap || maps[i] == gBosUrsulaRightMap || maps[i] == gBosUrsulaHurtLeftMap ||
            maps[i] == gBosUrsulaHurtRightMap) {
            if (bx) *bx = i % w;
            if (by) *by = i / w;
            return 2;
        }
    return 0;
}

/* her own layer outside the picture: only her block, where the world has it (x, y the layer's world position) */
int PortUrsulaBodyVisible(int x, int y, int bx, int by) {
    return FloorDiv(x, 256) == bx && FloorDiv(y, 256) == by;
}

/* The floor's spiky front edge is drawn in her own layer, in front of her, and only across her 256-pixel block: beside
   it the wide view had no edge, so a flat backdrop showed there and what the edge hides on the cartridge (her lower
   body, the tentacles in some attacks) showed below it (user, 30/11). Its rows are the block's tile rows filled from
   side to side; beside her block, those rows repeat her block's (her body never reaches across them). Returns the
   world x to read, or the same x when (x, y) is not on the edge. */
static int LedgeRow(const uint16_t* block, int ty) {
    int i;
    for (i = 0; i < 32; i++)
        if (!(block[ty * 32 + i] & 1023))
            return 0;
    return 1;
}
int PortUrsulaLedgeX(const void* const* maps, int w, int bx, int by, int x, int y) {
    const uint16_t* block;
    if (FloorDiv(y, 256) != by || FloorDiv(x, 256) == bx)
        return x;
    block = (const uint16_t*)maps[by * w + bx];
    if (!LedgeRow(block, (y & 255) >> 3))
        return x;
    return bx * 256 + (x & 255);
}

/* below the picture: what the map keeps under its floor; x, y the layer's world position, cy the picture's middle */
int PortUrsulaFloorPixel(int x, int y, int cy, uint16_t* color) {
    int my = y - FloorDiv(cy, 512) * 512, sy, index;
    if (my < 512)
        return 0; /* the cave as the cartridge draws it */
    sy = my - 512 < BELOW_ROWS ? my - 512 : BELOW_ROWS - 8; /* the spiky edge and the glow, then the glow */
    index = SourceIndex(x, sy);
    *color = index ? ((const uint16_t*)(uintptr_t)GBA_PLTT)[index] & 0x7FFF : 0x8000;
    return 1;
}
