/* Oogie Boogie's approved hall in the wide view, with a separate Atlas preview.
 * BATTLE_SCENERY_AUDIT.md: a narrow room (exactly the GBA picture's 240 pixels) with black at its sides, and again
 * beside itself at 32:9.
 *
 * The room (gBosBoogieBgMaps[1] over [0], the right column of a 512x512 BG) is x 256..495, y 192..471: 30 x 35 tiles,
 * built symmetrically. Read as one bay of a long hall, it goes on with its own tiles:
 *  - beside it, more bays: the same pillars, bricks, garlands of lights, pumpkins and stage, without what belongs to
 *    the fight (the teeth grate in the middle, the three counters whose glow goes out with each die broken: there the
 *    ledge and panel of the gap between two counters);
 *  - above, the pillars and the two plain brick rows go on up;
 *  - in front, complete one cut green motif beside each edge (hand-drawn missing contour inside widening green
 *    planes), then the board goes on: plain red and green lanes in turn with the room's own teeth, no figures.
 *    KHCOM_OOGIE_PREVIEW=abyss leaves black outside the two green planes instead;
 *  - below, the path: its white lines go on along their slopes (measured on rows 408..470), the black teeth of the
 *    red follow their line and the carpet continues in plain red. Side planes use the live native green.
 * Source tiles stay in the user's ROM; palette indices resolved live (the game's fades are kept). */
#include <stdlib.h>
#include <string.h>
#include "port/port.h"
#include "port/port_battle_backdrop.h"
#include "port/port_oogie_motifs.h"
#include "port/port_oogie_motifs_detail_preview.h"
#include "port/port_oogie_motifs_shapes_preview.h"
#include "port/port_oogie_motifs_nuevo.h"

extern const uint16_t gBosBoogieBgMaps[]; /* [0]: the room's lower block, [1] (0x400 entries on): its upper block */
extern const uint8_t gBosBoogieBgTiles[];
extern const uint16_t gDefaultBgMap[];

#define ROOM_X 256 /* tile column 0 */
#define ROOM_COLS 30
#define ROW_TOP 24 /* tile rows 24..58 */
#define ROW_BOTTOM 58

static const unsigned char* sOogieLeftMotif = kOogieLeftMotifNuevo;
static const unsigned char* sOogieRightMotif = kOogieRightMotifNuevo;
static int sOogieExpandedRim = 1;
static int sOogieNew = 1;   /* closed figures, teeth, rail and lamps that go on */
static int sOogieLanes = 1; /* more lanes beside the two green planes */

/* Called on the main thread before rendering any rows. */
void PortOogieSetPreview(const char* value) {
    sOogieExpandedRim = 1;
    sOogieNew = sOogieLanes = 0;
    if (value && strcmp(value, "detail") == 0) {
        sOogieLeftMotif = kOogieLeftMotifDetailPreview;
        sOogieRightMotif = kOogieRightMotifDetailPreview;
    } else if (value && strcmp(value, "shapes") == 0) {
        sOogieLeftMotif = kOogieLeftMotifShapesPreview;
        sOogieRightMotif = kOogieRightMotifShapesPreview;
    } else if (value && strcmp(value, "approved") == 0) {
        sOogieExpandedRim = 0;
        sOogieLeftMotif = kOogieLeftMotif;
        sOogieRightMotif = kOogieRightMotif;
    } else {
        sOogieNew = 1;
        sOogieLanes = !(value && strcmp(value, "abyss") == 0);
        sOogieLeftMotif = kOogieLeftMotifNuevo;
        sOogieRightMotif = kOogieRightMotifNuevo;
    }
}

static int FloorDiv(int a, int b) {
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

static int Mod(int a, int b) {
    int m = a % b;
    return m < 0 ? m + b : m;
}

static unsigned RoomEntry(int c, int r) {
    const uint16_t* block = r < 32 ? gBosBoogieBgMaps + 0x400 : gBosBoogieBgMaps;
    return block[(r & 31) * 32 + c];
}

static int TileIndex(unsigned entry, int x, int y) {
    int px = x & 7, py = y & 7, v;
    if (entry & 0x400) px = 7 - px;
    if (entry & 0x800) py = 7 - py;
    v = (gBosBoogieBgTiles[(entry & 1023) * 32 + py * 4 + px / 2] >> ((px & 1) * 4)) & 15;
    return v ? (int)(entry >> 12) * 16 + v : 0;
}

static int RoomIndex(int x, int y) {
    return TileIndex(RoomEntry((x - ROOM_X) >> 3, y >> 3), x, y);
}

/* the plain bricks of the room's rows 232 (odd tile rows) and 256 (even) */
static unsigned Brick(int c, int r) {
    return RoomEntry(2 + Mod(c - 2, 4), (r & 1) ? 29 : 32);
}

/* the path's white lines (outer and inner edge, left and right; mirrored about x 375.5) */
static void Lines(int y, float* oL, float* iL, float* iR, float* oR) {
    *oL = 319.0f - 0.484f * (float)(y - 408);
    *iL = 330.0f - 0.339f * (float)(y - 408);
    *iR = 751.0f - *iL;
    *oR = 751.0f - *oL;
}

/* below the room inside its columns: -1 = the green field */
static int PathIndex(int x, int y) {
    float oL, iL, iR, oR, soL, siL, siR, soR, xs;
    int ys = 456 + Mod(y - 456, 16), sx;
    Lines(y, &oL, &iL, &iR, &oR);
    Lines(ys, &soL, &siL, &siR, &soR);
    if ((float)x < oL - 3.0f || (float)x > oR + 3.0f)
        return -1;
    if ((float)x < iL + 8.0f)
        xs = (float)x - ((float)x < (oL + iL) * 0.5f ? oL - soL : iL - siL);
    else if ((float)x > iR - 8.0f)
        xs = (float)x - ((float)x > (oR + iR) * 0.5f ? oR - soR : iR - siR);
    else
        return RoomIndex(346, 470); /* the path's plain red */
    sx = (int)(xs + 0.5f);
    sx = sx < ROOM_X ? ROOM_X : sx > ROOM_X + ROOM_COLS * 8 - 1 ? ROOM_X + ROOM_COLS * 8 - 1 : sx;
    return RoomIndex(sx, ys);
}

#define LANE_RED 147
#define LANE_GREEN 159
#define LANE_BLACK 146

/* A tooth of the room's own lanes, dist pixels in from the lane's edge at row ys (456..471). rightEdge: the edge at
 * the lane's right. A green one is taken only while it hangs from the edge (the room's figures are near). */
static int ToothIndex(int rightEdge, int green, int dist, int ys) {
    float oL, iL, iR, oR, f;
    int x, i;
    Lines(ys, &oL, &iL, &iR, &oR);
    if (green)
        f = rightEdge ? oL - 1.0f - (float)dist : oR + 1.0f + (float)dist;
    else
        f = rightEdge ? iR - (float)dist : iL + (float)dist;
    x = (int)(f + 0.5f);
    if (green) {
        for (i = 0; i < dist; i++) {
            if (RoomIndex(x + (rightEdge ? dist - i : i - dist), ys) == LANE_GREEN)
                return LANE_GREEN;
        }
    }
    return RoomIndex(x, ys);
}

/* the teeth under the rail: 12 pixels apart on green, 14 on red. 0 = plain */
static int FringeIndex(int green, int x, int y) {
    int v;
    if (y > 412) return 0;
    v = green ? RoomIndex(272 + Mod(x - 272, 12), y) : RoomIndex(346 + Mod(x - 346, 14), y);
    return v == (green ? LANE_GREEN : LANE_RED) ? 0 : v;
}

/* y >= 408: white rims and the lanes beyond the first; -1 = inside the first green plane. In hundredths of a pixel,
 * measured on the left half (the right one's rims stand at the same distance; its teeth are the room's right ones). */
static int LaneIndex(int x, int y) {
    int right = x >= 376, u = (right ? 751 - x : x) * 100, d = y - 408, half = (1400 + 10 * d) / 2, k;
    for (k = 0; k < 12; k++) {
        int c = 23900 - 8600 * k - (57 + 16 * k) * d, n = c - 8600 - 16 * d;
        if (u > c + half)
            return -1;
        if (u >= c - half)
            return (u - (c - half)) / 100 < 2 || (c + half - u) / 100 < 2 ? 150 : 151;
        if (!sOogieLanes)
            return 0;
        if (u > n + half) {
            int green = k & 1, plain = green ? LANE_GREEN : LANE_RED, reach = green ? 14 : 9;
            int di = (c - half - u) / 100, doo = (u - n - half) / 100, ys = 456 + Mod(y - 456 + 5 * (k + 1), 16);
            int v = 0, f = FringeIndex(green, x, y);
            if (di < reach)
                v = ToothIndex(!right, green, di, ys);
            else if (doo < reach)
                v = ToothIndex(right, green, doo, ys);
            if (v == plain)
                v = 0;
            if (v == LANE_BLACK || f == LANE_BLACK)
                return LANE_BLACK;
            return v ? v : f ? f : plain;
        }
    }
    return 0;
}

/* the floor in front (y >= 400) */
static int BoardIndex(int x, int y) {
    int v;
    if (y < 408) {
        if (y == 407) { /* each rim opens into the rail, as the room's do */
            int k = x < 376 ? 239 - x : x - 512, m = Mod(k, 86);
            if ((m <= 3 || m >= 83) && (k < 4 || sOogieLanes))
                return 133;
        }
        return RoomIndex(ROOM_X, y);
    }
    v = LaneIndex(x, y);
    if (v >= 0)
        return v;
    if (y < 488 && ((x >= 224 && x < 296) || (x >= 456 && x < 528))) {
        int isLeft = x < 376, offset = (y - 408) * 72 + x - (isLeft ? 224 : 456);
        v = ((isLeft ? sOogieLeftMotif : sOogieRightMotif)[offset / 2] >> ((offset & 1) * 4)) & 15;
        if (v)
            return 144 + v;
    }
    v = FringeIndex(1, x, y);
    return v ? v : LANE_GREEN;
}

/* below the room: the green planes' inner teeth go on beside the path. -1 = none here */
static int InnerToothIndex(int x, int y) {
    float oL, iL, iR, oR;
    int v = LANE_GREEN, ys = 456 + Mod(y - 456, 16);
    Lines(y, &oL, &iL, &iR, &oR);
    if (oL - (float)x > 0.0f && oL - (float)x < 15.0f)
        v = ToothIndex(1, 1, (int)(oL - (float)x), ys);
    else if ((float)x - oR > 0.0f && (float)x - oR < 15.0f)
        v = ToothIndex(0, 1, (int)((float)x - oR), ys);
    return v == LANE_GREEN ? -1 : v;
}

/* The two side planes widen independently of the approved central path.
 * Their outer white rims use the clean native rail ramp, never a reflected figure. */
static int FloorMotifIndex(int x, int y) {
    float depth, left, right, width, t;
    int sx, offset, packed, index;
    if (sOogieNew && y >= 400)
        return BoardIndex(x, y);
    /* Complete the straight front rim to both viewport edges using its
     * clean outer-row indices. The native room keeps the two central path
     * joins; the outer rows must not stop at the old reflected side caps. */
    if (sOogieExpandedRim && y >= 400 && y < 408)
        return RoomIndex(ROOM_X, y);
    if (y < 408) {
        /* Preserve the authored upper cap beside the room. */
        sx = x;
        if (sx < ROOM_X) {
            if (sx < ROOM_X - 32) return 0;
            sx = 2 * ROOM_X - 1 - sx;
        } else if (sx >= ROOM_X + ROOM_COLS * 8) {
            if (sx >= ROOM_X + ROOM_COLS * 8 + 32) return 0;
            sx = 2 * (ROOM_X + ROOM_COLS * 8) - 1 - sx;
        }
        return RoomIndex(sx, y);
    }
    depth = (float)(y - 408);
    left = 239.0f - 0.57f * depth;
    right = 751.0f - left;
    width = 14.0f + 0.1f * depth;
    if ((float)x < left - width * 0.5f || (float)x > right + width * 0.5f)
        return 0;
    if ((float)x <= left + width * 0.5f || (float)x >= right - width * 0.5f) {
        t = (float)x <= left + width * 0.5f ?
            ((float)x - (left - width * 0.5f)) / width :
            (right + width * 0.5f - (float)x) / width;
        sx = (int)(t * 20.0f);
        if (sx < 0) sx = 0;
        if (sx > 19) sx = 19;
        return RoomIndex(295 + sx, 456);
    }
    if (y < 488 && ((x >= 224 && x < 296) || (x >= 456 && x < 528))) {
        int isLeft = x < 376;
        offset = (y - 408) * 72 + x - (isLeft ? 224 : 456);
        packed = (isLeft ? sOogieLeftMotif : sOogieRightMotif)[offset / 2];
        index = (packed >> ((offset & 1) * 4)) & 15;
        if (index) return 144 + index;
    }
    if (y == 408) return 146;
    if (y == 409) return 157;
    if (y == 410) return 158;
    return 159;
}

static int HallIndex(int x, int y) {
    int c = FloorDiv(x - ROOM_X, 8), r = FloorDiv(y, 8), cc = Mod(c, ROOM_COLS);
    unsigned e;
    if (r > ROW_BOTTOM) {
        int v = PathIndex(x, y);
        if (v >= 0)
            return v;
        if (sOogieNew && (v = InnerToothIndex(x, y)) >= 0)
            return v;
        return FloorMotifIndex(x, y);
    } else if (sOogieNew && r == 49) { /* the rail's slanted marks keep the lean of the room's outermost one */
        x = x < ROOM_X ? 260 + Mod(x - 260, 18) : 491 - Mod(491 - x, 18);
        return RoomIndex(x, y);
    } else if (sOogieNew && r == 35 && cc >= 12 && cc <= 17) {
        e = RoomEntry(cc - 8, r); /* a lamp hangs half over the grate: its whole twin's bricks */
    } else if (r < ROW_TOP) {
        e = cc < 2 || cc >= 28 ? RoomEntry(cc, ROW_TOP) : Brick(cc, r); /* the pillars and the bricks go on up */
    } else if (r > ROW_BOTTOM || r >= 50) { /* from the rail's white band down: the green field */
        return FloorMotifIndex(x, y);
    } else if (r >= 35 && r <= 38 && cc >= 12 && cc <= 17) {
        e = Brick(cc, r); /* the teeth grate is the fight's own */
    } else if (r >= 44 && r <= 46) {
        e = RoomEntry(9 + (cc & 1), r); /* the counters too: the ledge and panel of the gap between two */
    } else {
        e = RoomEntry(cc, r);
    }
    return TileIndex(e, x, y);
}

int PortOogieLayer(const void* const* maps) {
    return maps && maps[0] == gDefaultBgMap && maps[1] == gBosBoogieBgMaps + 0x400 && maps[2] == gDefaultBgMap &&
           maps[3] == gBosBoogieBgMaps;
}

/* x, y: the layer's world position; cx, cy: the picture's middle (its copy of the room is the one continued) */
int PortOogieHallPixel(int x, int y, int cx, int cy, uint16_t* color) {
    int mx = x - FloorDiv(cx, 512) * 512, my = y - FloorDiv(cy, 512) * 512, index;
    if (mx >= ROOM_X && mx < ROOM_X + ROOM_COLS * 8 && my >= ROW_TOP * 8 && my < (ROW_BOTTOM + 1) * 8)
        return 0; /* the room as the cartridge draws it */
    index = HallIndex(mx, my);
    *color = index ? ((const uint16_t*)(uintptr_t)GBA_PLTT)[index] & 0x7FFF : 0x8000;
    return 1;
}
