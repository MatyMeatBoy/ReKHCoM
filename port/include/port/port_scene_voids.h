#ifndef PORT_SCENE_VOIDS_H
#define PORT_SCENE_VOIDS_H
/* Where a scene parks its actors until their cue: places the cartridge's picture never shows, over sky or nothing.
   A whole actor beyond the picture with its feet in one of these is not drawn (it would float there in a wide view).
   fade: over a floor, not a void, the actor dissolves over so many pixels from the zone's nearest edge (0: at once).
   x0..y1: half open, in the pixels of the event's BG map (the first of BG3 / BG2 that is on). */
typedef struct PortSceneVoid { short event, x0, y0, x1, y1, fade; } PortSceneVoid;
static const PortSceneVoid kSceneVoids[] = {
    { 38, -8, -8, 16, 16 },     /* a shadow whose foot showed at the top */
    { 44, -8, -8, 16, 16 },     /* Jiminy, in the sky */
    { 45, -8, -8, 16, 16 },     /* a black coat, in the sky */
    { 88, 304, 16, 328, 40 },   /* Jack: then he is inside at once */
    { 91, 104, 200, 128, 224 }, /* Oogie */
    { 93, 384, 256, 412, 276 }, /* Finkelstein, on the lamp */
    { 94, 400, 232, 424, 252 }, /* the White Rabbit */
    { 97, -8, -8, 16, 16 },     /* Jiminy and the cat */
    { 104, -8, -8, 16, 16 },    /* Flounder: gone later without leaving */
    { 115, -8, -8, 16, 16 },    /* Jiminy and a shadow without him */
    { 117, -24, -48, 0, -24 },  /* Peter hanging in the air */
    { 117, -20, 52, -4, 68 },   /* and his shadow */
    { 119, 24, 80, 48, 104 },   /* Tinker Bell */
    { 119, 24, 184, 48, 208 },
    { 168, -60, 140, 32, 206 }, /* Riku's replica, once out through the wall */
    { 173, 336, 40, 360, 64 },  /* Ansem: then he is inside at once */
    { 182, 104, 144, 128, 168 }, /* the two Rikus */
    { 182, 152, 56, 176, 80 },
    { 184, 424, 78, 448, 102 }, /* a black coat, over the room */
};
/* Actors that wait or stop over a floor the wide view shows: over the last length pixels of the way to (x, y), where
   they wait (leaving 0) or stop (1), what is drawn runs ahead of them, so that at (x, y) they are past the view's
   edge. (dx, dy): the way out, as a direction. In the pixels of the event's BG map, as above. */
typedef struct PortSceneWalk { short event, x, y, dx, dy, length, leaving; } PortSceneWalk;
static const PortSceneWalk kSceneWalks[] = {
    { 101, 16, 106, -2, -1, 40, 0 },   /* Ariel comes swimming, */
    { 101, 376, 120, 2, -1, 26, 1 },   /* and swims away */
    { 103, 507, 291, 2, 1, 40, 0 },    /* Ursula comes; she leaves on her own feet */
    { 124, 405, 338, 2, 1, 14, 0 },    /* Hades */
    { 130, 503, 460, 2, 1, 80, 1 },    /* Sora, Donald and Goofy hide from Maleficent, */
    { 130, 444, 456, 2, 1, 60, 1 },
    { 130, 449, 412, 2, 1, 100, 1 },
    { 130, 394, 344, 2, 1, 16, 0 },    /* and come back */
    { 130, 371, 368, 2, 1, 16, 0 },
    { 130, 410, 334, 2, 1, 16, 0 },
};
#endif
