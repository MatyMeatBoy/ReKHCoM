#ifndef PORT_STARTUP_SCREEN_H
#define PORT_STARTUP_SCREEN_H

#include <stdint.h>

int PortHdStartupScreen(void);
uint16_t FadeGetPresentedAmount(void);
void PortStartupCaptureSkipFade(void);
void PortStartupFadeReset(void);

/* Scale2x rounds matching corners using the source colours. Keep isolated
   pixels and one-pixel strokes when the opposite neighbours match. */
static inline void PortStartupScale2x(const uint32_t* src, int width, int height, uint32_t* dst) {
    int x, y;
    for (y = 0; y < height; y++) {
        const uint32_t* row = src + y * width;
        const uint32_t* above = y ? row - width : row;
        const uint32_t* below = y + 1 < height ? row + width : row;
        uint32_t* top = dst + y * 4 * width;
        uint32_t* bottom = top + 2 * width;
        for (x = 0; x < width; x++) {
            const uint32_t center = row[x];
            const uint32_t left = x ? row[x - 1] : center;
            const uint32_t right = x + 1 < width ? row[x + 1] : center;
            const uint32_t up = above[x], down = below[x];
            const int corner = up != down && left != right;
            top[2 * x] = corner && left == up ? left : center;
            top[2 * x + 1] = corner && right == up ? right : center;
            bottom[2 * x] = corner && left == down ? left : center;
            bottom[2 * x + 1] = corner && right == down ? right : center;
        }
    }
}

#endif
