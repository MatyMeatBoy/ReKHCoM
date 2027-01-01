#include <stdint.h>
#include <stdio.h>
#include "port/overlay_vertical_bands.h"
int main(void) {
    uint32_t row[240], color = 0;
    for (int i = 0; i < 240; i++) row[i] = 0xff123456u;
    if (!PortOverlayEdgeColor(row, 240, &color) || color != 0xff123456u) return 1;
    for (int i = 150; i < 240; i++) row[i] = 0xff4a6b63u; /* a panel over the bar */
    if (!PortOverlayEdgeColor(row, 240, &color) || color != 0xff123456u) return 2;
    for (int i = 120; i < 240; i++) row[i] = 0xff4a6b63u; /* half and half: no bar */
    if (PortOverlayEdgeColor(row, 240, &color)) return 3;
    for (int i = 0; i < 240; i++) row[i] = 0x80123456u; /* a fade keeps its opacity */
    if (!PortOverlayEdgeColor(row, 240, &color) || color != 0x80123456u) return 4;
    for (int i = 0; i < 240; i++) row[i] = 0; /* nothing drawn there yet */
    if (PortOverlayEdgeColor(row, 240, &color)) return 5;
    if (PortOverlayEdgeColor(row, 0, &color)) return 6;
    /* START's bar sliding in, as measured: its shadow line alone, its bright line, its first own row, and at rest with
       the title and a panel over the second row; the same from below */
    {
        enum { W = 240, BAR = 0xff08184a, LINE = 0xff0042ef, SHADOW = 0xff00298c };
        static const uint32_t rows[5][2] = { { SHADOW, 0 }, { LINE, SHADOW }, { BAR, LINE }, { BAR, BAR }, { BAR, BAR } };
        static const int shown[5] = { 0, 0, 1, 1, 1 };
        uint32_t two[2 * W];
        for (int up = 0; up < 2; up++) {
            uint32_t *edge = two + up * W, *next = two + !up * W;
            for (int k = 0; k < 5; k++) {
                for (int i = 0; i < W; i++) edge[i] = rows[k][0], next[i] = rows[k][1];
                if (k == 4) for (int i = 100; i < W; i++) next[i] = i < 150 ? 0xff00298c : 0xff4a6b63; /* 100 of 240 left */
                color = 0;
                if (PortOverlayBarColor(edge, W, up ? -W : W, &color) != shown[k]) return 10 + up * 10 + k;
                if (shown[k] && color != (uint32_t)BAR) return 30 + k;
            }
        }
    }
    puts("PASS menu bar colours of overlay edges and rejection cases");
    return 0;
}
