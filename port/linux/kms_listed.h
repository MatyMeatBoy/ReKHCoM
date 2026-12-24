#ifndef KH_KMS_LISTED_H
#define KH_KMS_LISTED_H
/* A panel found at a rate the page flips cannot use (the R36H idles at 77.4 Hz) may list a mode of its own near the
 * GBA's: same picture, same pixel clock, a longer vertical blanking (59.94 Hz). Without it the game fell back to
 * copying over /dev/fb0 while the panel read it: torn pictures, with the text console's cursor on top.
 * Only the same clock is taken: these panels go black when it changes. */
static double KmsModeHz(unsigned clockKhz, unsigned htotal, unsigned vtotal) {
    return htotal && vtotal ? clockKhz * 1000.0 / ((double)htotal * vtotal) : 0.0;
}
/* Index of the listed mode to use instead of `now`, or -1 to keep it. */
static int KmsPickListed(const struct drm_mode_modeinfo* now, const struct drm_mode_modeinfo* listed, int count,
                         double target, double minHz, double maxHz) {
    const double own = KmsModeHz(now->clock, now->htotal, now->vtotal);
    int best = -1;
    double bestOff = 0;
    if (own >= minHz && own <= maxHz)
        return -1;
    for (int i = 0; i < count; i++) {
        const struct drm_mode_modeinfo* m = &listed[i];
        const double hz = KmsModeHz(m->clock, m->htotal, m->vtotal), off = hz > target ? hz - target : target - hz;
        if (m->hdisplay != now->hdisplay || m->vdisplay != now->vdisplay || m->clock != now->clock || hz < minHz || hz > maxHz)
            continue;
        if (best < 0 || off < bestOff) {
            best = i;
            bestOff = off;
        }
    }
    return best;
}
#endif
