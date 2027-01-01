#ifndef PORT_SCENE_VOIDS_H
#define PORT_SCENE_VOIDS_H
/* Where a scene parks its actors until their cue: places the cartridge's picture never shows, over sky or nothing.
   A whole actor beyond the picture with its feet in one of these is not drawn (it would float there in a wide view).
   fade: over a floor, not a void, the actor dissolves over so many pixels from the zone's nearest edge (0: at once).
   x0..y1: half open, in the pixels of the event's BG map (the first of BG3 / BG2 that is on). */
typedef struct PortSceneVoid { short event, x0, y0, x1, y1, fade; } PortSceneVoid;
static const PortSceneVoid kSceneVoids[] = {
    { 29, 430, 390, 480, 436, 10 }, /* Goofy and Donald, off the steps until they run in */
    { 38, -8, -8, 16, 16 },     /* a shadow whose foot showed at the top */
    { 44, -8, -8, 16, 16 },     /* Jiminy, in the sky */
    { 45, -8, -8, 16, 16 },     /* a black coat, in the sky */
    { 88, 304, 16, 328, 40 },   /* Jack: then he is inside at once */
    { 91, 104, 200, 128, 224 }, /* Oogie */
    { 93, 384, 256, 412, 276 }, /* Finkelstein, on the lamp */
    { 94, 400, 232, 424, 252 }, /* the White Rabbit */
    { 97, -8, -8, 16, 16 },     /* Jiminy and the cat */
    { 102, -8, -8, 16, 16 },    /* Jiminy, before he jumps out */
    { 104, -8, -8, 16, 16 },    /* Flounder: gone later without leaving */
    { 115, -8, -8, 16, 16 },    /* Jiminy and a shadow without him */
    { 117, -24, -48, 0, -24 },  /* Peter hanging in the air */
    { 117, -16, 56, -8, 64 },   /* and his shadow: Sora passes close by */
    { 119, 20, 50, 48, 150 },   /* Tinker Bell, and the dust she goes on leaving */
    { 119, 24, 184, 48, 208 },
    { 130, 488, 488, 512, 512 }, /* Maleficent: then she is in the doorway at once */
    { 168, -60, 140, 32, 206 }, /* Riku's replica, once out through the wall */
    { 173, 336, 40, 360, 64 },  /* Ansem: then he is inside at once */
    { 149, 90, 20, 106, 47, 10 }, /* the dark orb, before it comes down into the picture */
    { 182, 104, 144, 128, 168 }, /* the two Rikus */
    { 182, 152, 56, 176, 80 },
    { 183, 36, 165, 56, 185 },  /* Zexion, and then Sora, beside the island */
    { 184, 424, 78, 448, 102 }, /* a black coat, over the room */
};
/* Actors that wait or stop over a floor the wide view shows, and that the cartridge kept out of its picture. Only what
   is drawn moves, and only outside the GBA picture. In the pixels of the event's BG map, as above; (dx, dy) is the way
   out, as a direction; from and to are times of the event script (its clock stands still while a text is up).
   ENTER   waits at (x, y) out of view, and comes over the first length pixels of its own way in.
   LEAVE   over the last length pixels of the way to (x, y), where it stops, it runs ahead and out of view.
   ARRIVE  waits at (x, y) out of view until from, then walks up to it, there at the latest by to.
   AWAY    is out of view while it stands at (x, y), from from until to.
   FADE    from from (until to, 0: for good) it dissolves over the last length pixels of the way to (x, y), and stays gone.
   STAND   from from to to it is drawn (dx, dy) pixels off (x, y): the place the script puts it at next.
   FIXED   belongs to the place: at (x, y) it is drawn whole or cut by the border of the view, moving or not.
   ONWARD  stopped at (x, y), it runs on out of view with the strides of its last length pixels.
   FRONT   to the left of x (length pixels at most; 0: all the way) and below y it passes before the scenery that is out of
           the GBA picture.
   APPEAR  from from to to, within length pixels of (x, y), it forms there little by little: the script puts it there at
           once, by the edge of the GBA picture or across it. */
enum { SCENE_WALK_ENTER, SCENE_WALK_LEAVE, SCENE_WALK_ARRIVE, SCENE_WALK_AWAY, SCENE_WALK_STAND, SCENE_WALK_FADE,
       SCENE_WALK_FIXED, SCENE_WALK_ONWARD, SCENE_WALK_FRONT, SCENE_WALK_APPEAR };
typedef struct PortSceneWalk { short event, x, y, dx, dy, length, kind, from, to; } PortSceneWalk;
static const PortSceneWalk kSceneWalks[] = {
    { 4, 369, 254, 2, 1, 0, SCENE_WALK_AWAY, 0, 966 },       /* Leon, until he speaks up */
    { 9, 4, 358, -2, 1, 89, SCENE_WALK_LEAVE, 0, 0 },        /* Yuffie, Leon and Cid go; */
    { 9, -7, 404, -2, 1, 98, SCENE_WALK_LEAVE, 0, 0 },
    { 9, -32, 379, -2, 1, 110, SCENE_WALK_LEAVE, 0, 0 },
    { 9, 86, 355, -2, 1, 0, SCENE_WALK_ARRIVE, 740, 828 },   /* Aerith too, and then she comes back */
    { 9, 51, 367, -2, 1, 35, SCENE_WALK_LEAVE, 0, 0 },
    { 19, 1060, 98, 2, -1, 212, SCENE_WALK_FADE, 250, 0 },   /* Goofy and Donald go up the stairs, not over the wall, */
    { 19, 1060, 120, 2, -1, 212, SCENE_WALK_FADE, 250, 0 },
    { 19, 1060, 110, 2, -1, 212, SCENE_WALK_FADE, 880, 0 },  /* and Donald again, alone */
    { 29, 1000, 140, 2, -1, 212, SCENE_WALK_FADE, 330, 0 },  /* Sora, by the steps, not over their rail */
    { 34, 933, 174, 2, -1, 62, SCENE_WALK_FADE, 540, 0 },    /* Riku goes up the stairs, not over the wall beside them, */
    { 50, 1060, 104, 2, -1, 208, SCENE_WALK_FADE, 1150, 0 }, /* and so does Sora */
    { 53, 752, 537, 2, 1, 345, SCENE_WALK_FADE, 2495, 0 },   /* the three friends run off */
    { 53, 805, 530, 2, 1, 345, SCENE_WALK_FADE, 2495, 0 },
    { 53, 739, 501, 2, 1, 345, SCENE_WALK_FADE, 2495, 0 },
    { 60, 1085, 24, 2, -1, 255, SCENE_WALK_FADE, 3500, 0 },  /* Goofy and Donald, by the door, not over it */
    { 60, 1045, 70, 2, -1, 240, SCENE_WALK_FADE, 3500, 0 },
    { 66, 963, 357, 2, 1, 46, SCENE_WALK_FADE, 1490, 0 },   /* Namine, before the floor ends */
    { 67, 715, 241, 1, 0, 8, SCENE_WALK_APPEAR, 725, 745 },  /* Namine, then by the others at once */
    { 72, 723, 244, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },       /* Donald, across the border of the 4:3 view */
    { 73, 135, 382, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },       /* Donald stands with the others as it opens */
    { 90, 413, 305, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },       /* Sally looks on */
    { 94, 540, 433, 2, 1, 151, SCENE_WALK_FADE, 0, 0 },      /* the White Rabbit, before the grass ends, */
    { 94, 470, 340, 1, 0, 80, SCENE_WALK_FRONT, 0, 0 },      /* and whole while he is on it */
    { 96, 64, 370, -5, 4, 90, SCENE_WALK_ONWARD, 700, 0 },   /* Goofy and Donald stop there, still running after Sora */
    { 96, 77, 380, -2, 1, 90, SCENE_WALK_ONWARD, 700, 0 },
    { 96, 92, 330, 1, 0, 0, SCENE_WALK_FRONT, 740, 0 },      /* once through the arch */
    { 96, 381, 260, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },       /* the card soldiers at their posts */
    { 96, 394, 254, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 96, 324, 199, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 96, 313, 206, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 96, 302, 213, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 96, 368, 267, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 98, 265, 228, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },       /* the Queen's court is there from the start */
    { 98, 279, 253, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 98, 347, 258, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 98, 353, 288, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 101, 16, 106, -2, -1, 40, SCENE_WALK_ENTER, 0, 0 },    /* Ariel comes swimming, */
    { 101, 376, 120, 2, -1, 26, SCENE_WALK_LEAVE, 0, 0 },    /* and swims away */
    { 103, 289, 176, 2, -1, 0, SCENE_WALK_AWAY, 0, 132 },    /* Ariel, until Sora finds her */
    { 103, 507, 291, 1, 0, 0, SCENE_WALK_FIXED, 345, 0 },      /* before the next: it ends the search */
    { 103, 507, 291, 2, 1, 0, SCENE_WALK_ARRIVE, 345, 391 },  /* Ursula comes as she speaks */
    { 110, 130, 476, 1, 0, 40, SCENE_WALK_APPEAR, 700, 715 },  /* Aladdin, with the others, not at once */
    { 111, 205, -14, 0, -1, 50, SCENE_WALK_FADE, 1160, 0 },  /* the Genie flies off with Jasmine */
    { 118, 352, 178, 2, -1, 176, SCENE_WALK_ENTER, 0, 0 },   /* Hook walks in */
    { 118, 351, 225, 1, 0, 14, SCENE_WALK_APPEAR, 1005, 1020 }, /* Peter comes down from above */
    { 119, 159, 60, 0, -1, 100, SCENE_WALK_FADE, 1066, 1090 }, /* and flies off with Wendy, Tinker Bell behind */
    { 119, 107, 60, 0, -1, 110, SCENE_WALK_FADE, 1066, 1090 },
    { 121, 376, 234, 2, 1, 0, SCENE_WALK_AWAY, 0, 404 },     /* the one who comes from the right, until he does, */
    { 121, 23, 248, -2, 1, 0, SCENE_WALK_AWAY, 0, 1166 },    /* and Cloud */
    { 117, -13, 23, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },       /* Goofy, beside Sora */
    { 124, 405, 338, 2, 1, 0, SCENE_WALK_AWAY, 0, 550 },     /* Hades, until his first words */
    { 124, 106, 300, -2, 1, 0, SCENE_WALK_AWAY, 1140, 1286 },   /* Sora, Donald and Goofy: by the road again once the light is back; */
    { 124, 129, 342, -2, 1, 0, SCENE_WALK_AWAY, 1140, 1286 },
    { 124, 83, 323, -2, 1, 0, SCENE_WALK_AWAY, 1140, 1286 },
    { 124, 456, 135, 2, -1, 60, SCENE_WALK_FADE, 1119, 0 },  /* Cloud is thrown out, */
    { 124, 64, 333, -2, 1, 60, SCENE_WALK_FADE, 1120, 1286 },   /* and so are they */
    { 124, 48, 356, -2, 1, 60, SCENE_WALK_FADE, 1120, 1286 },
    { 124, 21, 344, -2, 1, 60, SCENE_WALK_FADE, 1120, 1286 },
    { 124, 106, 300, 1, 0, 0, SCENE_WALK_FIXED, 1286, 0 },
    { 124, 129, 342, 1, 0, 0, SCENE_WALK_FIXED, 1286, 0 },
    { 124, 83, 323, 1, 0, 0, SCENE_WALK_FIXED, 1286, 0 },
    { 126, 328, 211, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },      /* Cloud lies there */
    { 130, 503, 460, -107, -115, 0, SCENE_WALK_STAND, 1866, 1902 }, /* Sora, Donald and Goofy, back with the light */
    { 130, 480, 474, -109, -106, 0, SCENE_WALK_STAND, 1866, 1902 },
    { 130, 449, 412, -16, -66, 0, SCENE_WALK_STAND, 1866, 1902 },
    { 130, 503, 460, 2, 1, 80, SCENE_WALK_LEAVE, 0, 0 },     /* they hide from Maleficent */
    { 130, 444, 456, 2, 1, 60, SCENE_WALK_LEAVE, 0, 0 },
    { 130, 449, 412, 2, 1, 100, SCENE_WALK_LEAVE, 0, 0 },
    { 131, 46, 239, -2, 1, 0, SCENE_WALK_AWAY, 0, 250 },     /* Goofy, Sora and Donald, until they find them */
    { 131, 44, 232, -2, 1, 0, SCENE_WALK_AWAY, 0, 250 },
    { 131, 11, 230, -2, 1, 0, SCENE_WALK_AWAY, 0, 250 },
    { 131, 400, 460, 2, 1, 0, SCENE_WALK_AWAY, 0, 442 },   /* the Beast, until he comes for Belle */
    { 131, 60, 287, -2, 1, 40, SCENE_WALK_FADE, 2002, 0 },   /* Jiminy goes with them */
    { 131, 104, 321, -2, 1, 40, SCENE_WALK_FADE, 2140, 2286 }, /* the dark is for Maleficent and the Beast alone */
    { 131, 102, 292, -2, 1, 40, SCENE_WALK_FADE, 2140, 2286 },
    { 131, 46, 239, 1, 0, 0, SCENE_WALK_FIXED, 250, 0 },
    { 131, 44, 232, 1, 0, 0, SCENE_WALK_FIXED, 250, 0 },
    { 131, 11, 230, 1, 0, 0, SCENE_WALK_FIXED, 250, 0 },
    { 131, 168, 416, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },      /* the glass cases */
    { 131, 224, 432, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 131, 48, 376, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },
    { 141, 2544, 1368, 2, 1, 96, SCENE_WALK_LEAVE, 0, 0 },   /* Tigger bounces off */
    { 154, 279, 260, 2, -1, 0, SCENE_WALK_AWAY, 0, 70 },     /* Maleficent, as Riku sees her */
    { 163, 829, 228, 2, -1, 0, SCENE_WALK_AWAY, 0, 333 },    /* Riku's replica, until he comes down to him */
    { 164, 1100, 86, 2, -1, 224, SCENE_WALK_FADE, 500, 0 },  /* and goes up the stairs, not over the wall */
    { 167, 200, 218, 0, 1, 10, SCENE_WALK_FADE, 1782, 0 },   /* Axel and Vexen go with the light */
    { 167, 244, 276, 0, 1, 10, SCENE_WALK_FADE, 1782, 0 },
    { 168, 155, 258, -2, 1, 0, SCENE_WALK_AWAY, 0, 303 },    /* and until he walks in on the two of them */
    { 168, 3, 183, -2, -1, 160, SCENE_WALK_FADE, 985, 0 },   /* he leaves */
    { 175, 380, 327, 2, 1, 0, SCENE_WALK_AWAY, 0, 104 },      /* Axel, until he comes with his news */
    { 179, 99, 427, 0, 1, 10, SCENE_WALK_FADE, 0, 96 },      /* Riku and Zexion, until the picture is theirs */
    { 179, 160, 400, 0, 1, 10, SCENE_WALK_FADE, 0, 96 },
    { 184, 322, 326, 2, 1, 0, SCENE_WALK_AWAY, 0, 326 },     /* the replica and Axel, just before the picture goes to them */
    { 184, 424, 280, 2, 1, 40, SCENE_WALK_FADE, 1590, 0 },   /* the vases, once the picture is below the room */
    { 184, 104, 220, 2, 1, 40, SCENE_WALK_FADE, 1590, 0 },
    { 184, 264, 180, 2, 1, 40, SCENE_WALK_FADE, 1590, 0 },
    { 184, 338, 286, 2, 1, 0, SCENE_WALK_AWAY, 0, 326 },
    { 142, 2545, 1314, 1, 0, 0, SCENE_WALK_FIXED, 0, 0 },    /* Rabbit, before he comes over */
};
#endif
