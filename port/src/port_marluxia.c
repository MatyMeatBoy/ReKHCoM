/* Marluxia's last fight in the wide view (Preliminar V2 of the boss arenas, waits for the user's approval).
 * BATTLE_SCENERY_AUDIT.md #7: the field and the body cut at the picture; the wide view switched on and off within the
 * fight (only while the effect layer BG2 was on), so the picture jumped between two sizes.
 *
 * The field (BG0, bos_lst_fld.c) is a 256x256 screen background loaded into VRAM, scrolled line by line (horizon,
 * tunnel, star stream, star drift): on the GBA it wraps, so beyond the picture it goes on the same way. The body (BG1,
 * bos_lst.c) is one 256x256 block of a 512x256 map that follows the boss; the game clears its rows off the screen
 * before loading it, so the wide view draws it from the map as built (PortMarluxiaBodyMap), one copy, whole.
 * Presentation only: the game's flow and VRAM are untouched. */
#include <stdlib.h>
#include <string.h>

#include "port/port.h"
#include "port/port_battle_backdrop.h"

static int sField;
static int sMode = -1;
static const uint16_t *sHofs, *sVofs;
static uint16_t sBody[0x400];
static int sBodyValid;
static int sBodyX, sBodyY, sBodyRise;

void PortMarluxiaField(int on) {
    sField = on;
    sMode = -1;
    sBodyValid = 0;
}

void PortMarluxiaFieldMode(int mode, const uint16_t* hofs, const uint16_t* vofs) {
    sMode = mode;
    sHofs = hofs;
    sVofs = vofs;
}

const uint16_t* PortScanlineDmaSource(void);

/* BG0's scroll above and below the picture: what bos_lst_fld.c does line by line inside it (tables of 1024 and 256) */
void PortMarluxiaFieldRow(int gy, int* hofs, int* vofs) {
    const uint16_t* p = PortScanlineDmaSource();
    if (!p || (gy >= 0 && gy < GBA_SCREEN_H)) return;
    switch (sMode) {
    case 0: /* BOS_LST_FLD_BG_MODE_HORIZON */
        *hofs = p[gy < 0 ? 0 : GBA_SCREEN_H - 1] & 0x1FF;
        if (gy < 0) { /* rows 160..255 of this map are empty: its starry rows 0..71 go on instead, moved aside each time */
            const int k = (-gy - 1) / 72 + 1;
            *vofs = (*vofs + 72 * k) & 0x1FF;
            *hofs = (*hofs + 101 * k) & 0x1FF;
        }
        break;
    case 1: /* TUNNEL */
        *hofs = sHofs[((p - sHofs) + gy) & 0x3FF] & 0x1FF;
        break;
    case 3: /* STAR_STREAM */
        *vofs = sVofs[((p - sVofs) + gy) & 0xFF] & 0x1FF;
        break;
    case 2: /* STAR_DRIFT */
        *vofs = (p[0] + (gy < 128 ? 0 : 255 - 2 * gy)) & 0x1FF;
        break;
    }
}

/* HORIZON below the picture: the map ends at row 159 (the cartridge never shows more), so the sea of clouds goes on
   with the ROM's own green clouds, bank after bank; kCloudTop is where they start in each column of the map. The map
   pixel for (gx, gy), or 0 in any other mode. */
static const uint8_t kCloudTop[256] = {
    142, 142, 141, 141, 141, 142, 142, 141, 141, 141, 141, 141, 141, 142, 142, 143, 143, 144, 144, 144, 145, 146, 147, 147,
    147, 147, 147, 147, 147, 147, 147, 147, 147, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 145, 144, 144, 143, 143,
    143, 142, 141, 141, 141, 140, 140, 140, 140, 140, 140, 140, 140, 140, 141, 141, 143, 144, 143, 142, 142, 141, 140, 138,
    136, 135, 135, 134, 133, 132, 131, 131, 130, 130, 130, 130, 129, 129, 128, 127, 127, 126, 125, 125, 124, 124, 123, 123,
    123, 122, 122, 122, 122, 122, 123, 123, 124, 124, 125, 125, 126, 127, 128, 128, 128, 129, 129, 130, 130, 131, 132, 133,
    135, 136, 137, 138, 139, 139, 140, 141, 143, 144, 145, 146, 147, 147, 148, 148, 148, 148, 148, 148, 147, 147, 147, 146,
    145, 144, 143, 143, 142, 142, 142, 142, 142, 142, 143, 143, 144, 144, 144, 143, 142, 142, 141, 141, 141, 142, 142, 141,
    141, 141, 141, 141, 141, 142, 142, 143, 143, 144, 144, 144, 145, 146, 147, 147, 147, 147, 147, 147, 147, 147, 147, 147,
    147, 146, 146, 146, 146, 146, 146, 146, 146, 146, 146, 145, 144, 144, 143, 143, 143, 142, 141, 141, 141, 140, 140, 140,
    140, 140, 140, 140, 140, 140, 141, 141, 143, 144, 145, 146, 147, 147, 148, 148, 148, 148, 148, 148, 147, 147, 147, 146,
    145, 144, 143, 143, 142, 142, 142, 142, 142, 142, 143, 143, 144, 144, 144, 143,
};

int PortMarluxiaCloudPixel(int gx, int gy, int hofs, int* px, int* py) {
    int x = (gx + hofs) & 255, k, row = gy, col = x;
    if (sMode != 0 || gy < GBA_SCREEN_H)
        return 0;
    for (k = (gy - 160) / 26 + 1; k > 0; k--) {
        row = gy - 38 - (k - 1) * 26;
        col = (x + k * 93) & 255;
        if (row >= kCloudTop[col])
            break;
    }
    if (k <= 0) {
        row = gy;
        col = x;
    }
    if (row > 159) { /* between two banks: the shade of the last row, along its slope */
        col = (col - 2 * (row - 159)) & 255;
        row = 159;
    }
    *px = col;
    *py = row;
    return 1;
}

int PortEventId(void);
int PortEventFrame(void);

/* The scene before the fight (event 70) keeps the boss parked just off the picture until its entrance (clock 430):
   the wide view showed it hanging there for ten seconds. How far above its place it waits; it comes down to it just
   before, still outside the picture. Multiple of 8. */
static int MarluxiaRise(void) {
    int left;
    if (!PortMarluxiaExtendOn() || PortEventId() != 70)
        return 0;
    left = 430 - PortEventFrame();
    return left <= 0 ? 0 : left > 40 ? 320 : left * 8;
}

/* where the game puts the body: its scroll alone cannot tell -180 from 76. Returns the rise for its sprites. */
int PortMarluxiaBodyPos(int sx, int sy) {
    sBodyX = sx;
    sBodyY = sy;
    return sBodyRise = MarluxiaRise();
}

void PortMarluxiaBodyMap(const void* map) {
    memcpy(sBody, map, sizeof(sBody));
    sBodyValid = 1;
}

int PortMarluxiaFieldOn(void) {
    return sField && PortArenasApproved();
}

/* the field and body beyond the picture (KHCOM_NO_MARLUXIA_FIELD: the isolated before/after harness, wide view kept) */
int PortMarluxiaExtendOn(void) {
    const char* off;
    PORT_ENV_ONCE(off, getenv, "KHCOM_NO_MARLUXIA_FIELD");
    return PortMarluxiaFieldOn() && !off;
}

/* the body's map entry at picture position (gx, gy), from its scroll; one copy (the nearest the picture), -1 outside
   it, 0 for an empty cell */
int PortMarluxiaBodyEntry(int gx, int gy, int hofs, int vofs) {
    int left = (-hofs) & 511, top = (-vofs) & 255, u, v;
    if (!sBodyValid)
        return -1;
    if (left + 128 - GBA_SCREEN_W / 2 > 256) /* the copy nearest the picture */
        left -= 512;
    if (top + 128 - GBA_SCREEN_H / 2 > 128)
        top -= 256;
    /* the copy at the body's own place: the scroll on screen may be a step behind it while he flies or hovers */
    u = ((left - sBodyX + 256) & 511) - 256;
    v = ((top - sBodyY + 128) & 255) - 128;
    if (abs(u) <= 64 && abs(v) <= 64) {
        left = sBodyX + u;
        top = sBodyY + v - sBodyRise;
    }
    u = gx - left;
    v = gy - top;
    if (u < 0 || u >= 256 || v < 0 || v >= 256)
        return -1;
    return sBody[(v >> 3) * 32 + (u >> 3)];
}
