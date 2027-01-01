#ifndef PORT_OVERLAY_VERTICAL_BANDS_H
#define PORT_OVERLAY_VERTICAL_BANDS_H

#include <stdint.h>

/* The colour (with its opacity) that more than half of an edge row shares: a
 * menu's bar. Lettering, panels over the bar or a bar still sliding in never
 * smear into the margin; a row without such a colour gives none. */
static int PortOverlayEdgeColor(const uint32_t* row, int width, uint32_t* color) {
    int balance = 0, count = 0;
    uint32_t c = 0;
    if (!row || !color || width <= 0)
        return 0;
    for (int x = 0; x < width; x++) {
        if (!balance) c = row[x];
        balance += row[x] == c ? 1 : -1;
    }
    for (int x = 0; x < width; x++)
        count += row[x] == c;
    if (!(c >> 24) || count * 2 <= width)
        return 0;
    *color = c;
    return 1;
}

static int PortOverlayLight(uint32_t c) {
    return (int)((c >> 16) & 255) + (int)((c >> 8) & 255) + (int)(c & 255);
}

/* The same for a bar that ends in two thin lines (START's), on its way in or
 * out too: while only those lines show at the edge they give none, or the whole
 * margin would flash in their bright blue. The bar itself goes on in the next
 * row, or has the brighter line there. inward: the step to the next row. */
static int PortOverlayBarColor(const uint32_t* row, int width, int inward, uint32_t* color) {
    uint32_t c, next;
    int same = 0;
    if (!PortOverlayEdgeColor(row, width, &c))
        return 0;
    for (int x = 0; x < width; x++)
        same += row[inward + x] == c;
    if (same * 3 < width &&
        (!PortOverlayEdgeColor(row + inward, width, &next) || PortOverlayLight(next) <= PortOverlayLight(c)))
        return 0;
    *color = c;
    return 1;
}

#endif
