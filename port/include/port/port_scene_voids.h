#ifndef PORT_SCENE_VOIDS_H
#define PORT_SCENE_VOIDS_H
/* Where a scene parks its actors until their cue: places the cartridge's picture never shows, over sky or nothing.
   A whole actor beyond the picture with its feet in one of these is not drawn (it would float there in a wide view).
   x0..y1: half open, in the pixels of the event's BG map (the first of BG3 / BG2 that is on). */
typedef struct PortSceneVoid { short event, x0, y0, x1, y1; } PortSceneVoid;
static const PortSceneVoid kSceneVoids[] = {
    { -1, 0, 0, 0, 0 },
};
#endif
