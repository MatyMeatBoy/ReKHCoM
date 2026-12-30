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
    { 101, -40, 60, 44, 124, 12 },   /* Ariel waits in the water, */
    { 101, 352, 96, 420, 140, 12 },  /* and stops there once gone */
    { 103, 494, 280, 720, 420, 10 }, /* Ursula, before she comes and as she leaves */
    { 104, -8, -8, 16, 16 },    /* Flounder: gone later without leaving */
    { 115, -8, -8, 16, 16 },    /* Jiminy and a shadow without him */
    { 117, -24, -48, 0, -24 },  /* Peter hanging in the air */
    { 117, -20, 52, -4, 68 },   /* and his shadow */
    { 119, 24, 80, 48, 104 },   /* Tinker Bell */
    { 119, 24, 184, 48, 208 },
    { 130, 470, 436, 560, 560, 12 }, /* Goofy, hidden from Maleficent, */
    { 130, 436, 398, 470, 436, 8 },  /* and Sora */
    { 168, -60, 140, 32, 206 }, /* Riku's replica, once out through the wall */
    { 173, 336, 40, 360, 64 },  /* Ansem: then he is inside at once */
    { 182, 104, 144, 128, 168 }, /* the two Rikus */
    { 182, 152, 56, 176, 80 },
    { 184, 424, 78, 448, 102 }, /* a black coat, over the room */
};
#endif
