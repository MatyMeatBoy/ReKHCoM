/*
 * Software GBA PPU.
 *
 * Renders the picture described by the I/O registers, palette, VRAM and OAM
 * into a 32-bit frame buffer. The output can be larger than the GBA's
 * 240x160: GBA pixel (0,0) is placed at (originX, originY) and background
 * layers, sprites and full-screen windows continue past the original edges
 * when the current scene supports a wide view (gPortScreen.wide).
 *
 * Per-line state changes (HBlank interrupts and HBlank DMA) are honoured for
 * the 160 original lines; lines added above and below reuse the state of the
 * nearest original line.
 */
#if defined(__ARM_NEON)
#include <arm_neon.h>
#define PORT_NEON 1
#elif defined(PORT_SIMDE_NEON)
/* x86 builds: the same NEON kernels through SIMDe, which maps them to SSE.
   The x86 intrinsics come first: SIMDe renames a few of them with macros. */
#include <x86intrin.h>
#include <arm_neon.h>
#define PORT_NEON 1
#endif

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "port/port.h"
#include "port/port_oam.h"
#include "evt/event_ids.h"

/* PPU is also compiled by console guests without SDL headers. */
#define PPU_MIN(a, b) ((a) < (b) ? (a) : (b))
#define PPU_MAX(a, b) ((a) > (b) ? (a) : (b))
#if __STDC_HOSTED__ || defined(PORT_PPU_THREADS)
#include <SDL3/SDL.h> /* hosted builds and threaded guests (R36S) */
#endif
#if !__STDC_HOSTED__ && !defined(PORT_PPU_THREADS)
/* Console guests have no SDL or host environment switches. */
#define SDL_getenv(name) ((const char*)0)
#define SDL_GetPerformanceCounter() ((uint64_t)0)
#define SDL_GetPerformanceFrequency() ((uint64_t)1)
#define SDL_atoi(s) atoi(s)
#define SDL_min(a, b) PPU_MIN((a), (b))
#define SDL_max(a, b) PPU_MAX((a), (b))
#define SDL_clamp(x, lo, hi) PPU_MIN(PPU_MAX((x), (lo)), (hi))
#endif
#include "port/port_tuning.h"
/* KHCOM_PPU_* and KHCOM_PSG_* switches, with the default-on fast paths (port_tuning.h). */
static const char* PortTunedEnv(const char* name); /* defined at the end, after SDL */
#include "port/port_hd2d.h"
#include "port/port_hdsprites.h"
#include "port/synthesis_requirement_hd.h"
#include "port/port_hdlayout.h"
#include "engine.h"
#include "mode.h"
#include "evt/event_ids.h"
#include "port/jiminy_paper.h"
#include "sprite.h"
#include "port/port_state.h"
#include "port/port_battle_backdrop.h"
#include "port/port_scene057_tiles.h"
#include "port/port_scene061_tiles.h"
#include "port/port_scene074_tiles.h"
#include "port/port_agrabah_tiles.h"
#include "port/port_agrabah109_tiles.h"
#include "port/port_scene_voids.h"
#include "port/port_maref_flame.h"
#include "port/port_scene_canvas.h"
#include "port/port_ending_art.h"
#include "port/port_preliminar_v1_tiles.h"
#include "port/port_scene130_library.h"
#include "port/port_scene120_engraving.h"
#include "port/port_scene081_clip.h"
#include "port/port_halloween_floor.h"

extern const uint8_t gBtlBgHalloweenTownTiles[16384];
/* Derived every frame from the actual loaded source, never saved game state. */
static int sHalloweenFloor;

extern const void* gMsgwinMapBlocks[4];
extern const unsigned char gStockValueTiles[];
extern const uint16_t gEmy00Palette[];
extern const unsigned char gEmy00L00Tiles[];
extern const unsigned char gMapGmkMonstro03Tiles[];
extern const uint16_t gCheshirePalette[], gAladdinPalette[], gGeniePalette[], gHookPalette[], gJiminyPalette[], gMarefPalette[];
extern const unsigned char gBtlShadowTiles[], gBtlShadowSmallTiles[], gBtlShadowLargeTiles[];

/* PORT_PPU_THREADS (the desktop builds, configure_pc.py): the canvas rows above and below the GBA picture are drawn
   on several cores (RenderOuterRows, below). Each core then has its own line buffers: PPU_TLS marks them. */
#ifdef PORT_PPU_THREADS
#include <SDL3/SDL.h>
#define PPU_TLS _Thread_local
/* While the GBA picture's rows are drawn after the frame's line events (PpuInnerKeep, below), each row reads the
   registers, palettes and OAM its line had: these views point at that row's copy (NULL: the live memory). */
static PPU_TLS const uint8_t* sPpuIoView;
static PPU_TLS const uint16_t* sPpuPlttView;
static PPU_TLS const uint16_t* sPpuOamView;
#define PPU_IO_KEPT 0x60 /* the display registers: DISPCNT to the blend registers */
#undef IO16
#undef IO32
#define IO16(off) (*(volatile uint16_t*)((off) < PPU_IO_KEPT && sPpuIoView ? (uintptr_t)sPpuIoView + (off) \
                                                                         : (uintptr_t)(GBA_IO + (off))))
#define IO32(off) (*(volatile uint32_t*)((off) < PPU_IO_KEPT && sPpuIoView ? (uintptr_t)sPpuIoView + (off) \
                                                                         : (uintptr_t)(GBA_IO + (off))))
#define PPU_PLTT_BASE (sPpuPlttView ? sPpuPlttView : (const uint16_t*)(uintptr_t)GBA_PLTT)
#define PPU_OAM_BASE (sPpuOamView ? sPpuOamView : (const uint16_t*)(uintptr_t)GBA_OAM)
#else
#define PPU_TLS
#define PPU_PLTT_BASE ((const uint16_t*)(uintptr_t)GBA_PLTT)
#define PPU_OAM_BASE ((const uint16_t*)(uintptr_t)GBA_OAM)
#endif

/* Only the first 128 parts occupy GBA OAM. Extra visible parts are an owned
 * rendering extension; HBlank and affine matrices still read native OAM.
 * Game update finishes this store before any PPU worker reads its rows. */
static uint16_t sExtraOam[(PORT_OAM_CAPACITY - PORT_OAM_NATIVE) * 4];
static int sOamPartCount = PORT_OAM_NATIVE;
static int OamCount(void) {
    return sOamPartCount < PORT_OAM_NATIVE ? PORT_OAM_NATIVE :
           sOamPartCount > PORT_OAM_CAPACITY ? PORT_OAM_CAPACITY : sOamPartCount;
}
uint16_t* PortOamPartBuffer(int slot) {
    uint16_t* p = PortOamSlot((uint16_t*)(uintptr_t)GBA_OAM, sExtraOam, slot);
    if (p && slot + 1 > sOamPartCount) sOamPartCount = slot + 1;
    return p;
}
static uint16_t OamAttr(int slot, int attr) {
    return slot < PORT_OAM_NATIVE ? PPU_OAM_BASE[slot * 4 + attr] :
           sExtraOam[(slot - PORT_OAM_NATIVE) * 4 + attr];
}
static void VisitOamRenderState(PortStateVisitor visit);

PortScreen gPortScreen = { GBA_SCREEN_W, GBA_SCREEN_H, 0, 0, 0 };

/* Area the game should keep sprites alive in (see VIEW_* in gba/defines.h). */
int gPortViewLeft = 0;
int gPortViewTop = 0;
int gPortViewRight = GBA_SCREEN_W;
int gPortViewBottom = GBA_SCREEN_H;

/* Full-range sprite positions written alongside OAM by UpdateSpriteOam. */
typedef struct OamExt {
    int16_t x;
    int16_t y;
} OamExt;
static OamExt sOamExt[PORT_OAM_CAPACITY];

/* Map-block backgrounds as they were when the scroll registers were last
   committed: lets the wide view draw the world beyond the VRAM window. */
typedef struct BgLatch {
    void* const* map;
    int width;
    int height;
    int x;
    int y;
    uint16_t hofs;
    uint16_t vofs;
    int valid;
} BgLatch;
static BgLatch sBgLatch[4];
static int sSinglePanelBg = -1;

/* Display offsets requested by the game for docking UI (see engine.h). */
int gPortSpriteShiftX;
typedef struct BgWorld {
    PortWorldTileFunc fn;
    int x;
    int y;
    uint16_t hofs;
    uint16_t vofs;
    int valid;
} BgWorld;
static BgWorld sBgWorld[4];
static BgWorld sBgWorldLatched[4];
static int sBgIso[4];
static int sBgIsoLatched[4];
int PortEventId(void); /* mode_event.c */
int PortEventFrame(void);
/* A scene's number as event_ids.h names it: the European cartridge lacks 127 and 128 */
static int SceneNumber(int event) {
#ifdef VERSION_EU
    return event >= 127 ? event + 2 : event;
#else
    return event;
#endif
}
static int sEventBackdropProfile = -1; /* derived at frame start, not saved */
static int sUseSceneProfiles;
static int sPreliminarV1;
static int sPreviewScene097Trees;
static int sPreliminarApprovedOnly; /* only the Preliminar V1 scenes approved with honours, for everyone */
/* Preliminar V1 scenes approved with honours in the review app; KHCOM_SCENEnnn_WIDE=0 turns one off */
/* every scene accepted in Atlas (Aprobado (mejorar), Aprobado, Honores: all go into the game, user 25/10) that has a
   recipe; KHCOM_SCENEnnn_WIDE=0 turns one off */
static const int kPreliminarApproved[] = {4, 7, 44, 45, 53, 54, 55, 81, 87, 90, 95, 97, 98, 99, 102, 104, 110, 112, 115, 116, 117, 118,
                                          120, 121, 122, 124, 130};
static int sPreliminarApprovedOn[sizeof(kPreliminarApproved)/sizeof(kPreliminarApproved[0])];
/* harness switches, read once per frame on the main thread: getenv in the per-row/per-pixel drawing is slow on
   Windows (a frame a second at 32:9) and not safe to call while the cores draw */
static int sEnvNoGuardPatio, sEnvTitleBandsOff, sEnvActorFrameOff, sEnvHudLayoutFrame = -1;
/* Approved wide art is on; its variable set to 0 turns it off for before/after tests (WORKFLOW_ARTE_AMPLIO.md). */
static int PortArtOn(const char* var) {
    const char* v = getenv(var);
    return v == NULL || atoi(v) != 0;
}
static const PortPreliminarRecipe* sPreliminarRecipe[4];
static const PortCanvasView* sAffineCanvas[2]; /* the same for an affine backdrop on BG2 (scene 125) or BG3 (arenas) */
static const PortCanvasView* sCanvas[4]; /* the layer's drawing past its map (port_scene_canvas.h) */
static int sPreviewScene120Masonry;
static int sAgrabahLayer[4]; /* rebuilt from actual map data each frame */
static int sAgrabah109Layer[4];
static int sDarksideLayer[4]; /* port_darkside.c: 1 beach, 2 body; from the map blocks each frame */
static int sAgrabah109ShopPal[2]; /* live OBJ palette slots, rebuilt per frame */
extern const uint8_t gMapGmkAgrabah00Tiles[], gMapGmkAgrabah09Tiles[];
extern const uint16_t gMapGmkAgrabah00Palette[], gMapGmkAgrabah01Palette[];

/* Scenes reviewed with the continued floor. Many maps end in an authored
   dark void past their walls, which must stay; only listed scenes extend.
   KHCOM_ISOALL=1 (harness) tries it on every scene for review. */
static const int kIsoScenes[] = {
    4, /* 1F Traverse Town: Sora meets Leon */
};

int PortIsoScene(int eventId) {
    size_t i;
    if (getenv("KHCOM_ISOALL"))
        return 1;
    for (i = 0; i < sizeof(kIsoScenes) / sizeof(kIsoScenes[0]); i++)
        if (kIsoScenes[i] == eventId)
            return 1;
    return 0;
}

void PortSetBgIsoExtend(int bg, int enabled) {
    static int disabled = -1;
    if (disabled < 0)
        disabled = getenv("KHCOM_NOISO") != NULL; /* harness: the scene without it */
    if (disabled)
        enabled = 0;
    if (bg >= 0 && bg < 4)
        sBgIso[bg] = enabled != 0;
}

void PortSetBgWorld(int bg, PortWorldTileFunc fn, int originX, int originY) {
    if (bg >= 0 && bg < 4) {
        sBgWorld[bg].fn = fn;
        sBgWorld[bg].x = originX;
        sBgWorld[bg].y = originY;
    }
}

static int sBgShift[4];
static int sBgShiftLatched[4];
static int sBgDocked[4];
static int sBgDockedLatched[4];
static int sBattleView;
static int sOffMapColor = -1; /* PictureOffMap, this frame */
static int sEffectSingle, sEffectStart; /* EffectIsMotif, this frame */
static int sEffectFill; /* EffectFillsScreen, this frame */
static int sArenaBands[6]; /* bounds, left source/width, right source/width */
typedef struct BgTextTile {
    uint16_t code;
    uint8_t style, faceIndex, shadowIndex, panelIndex;
    uint8_t cap, base; /* rows of the digit's ink: height and baseline */
    uint8_t source[32];
} BgTextTile;
static BgTextTile sBgTextTiles[2048];
/* The registration a tile had before its latest: the game requests the new digit's copy by DMA, done at the next
   vertical blank, and registers it at once; until the copy lands the tile still holds the previous digit, which
   this one matches (the deck editor's PN digits showed their pixel font for that frame: a blink, 23/10). */
static BgTextTile sBgTextTilesPrev[2048];

static const BgTextTile* BgTextTileAt(unsigned offset);
typedef struct BgTextGlyph {
    PortTextGlyph glyph;
    uint8_t bg, priority, screen, ink[8];
} BgTextGlyph;
static BgTextGlyph sBgTextGlyphs[1024];
static int sBgTextCount;
#ifdef PORT_PPU_THREADS
/* while RenderOuterRows runs, each core collects its rows' glyphs here (tagged with the row) and the rows are merged
   in order afterwards, so the list is the one a single core makes */
typedef struct PendingGlyph {
    int row;
    BgTextGlyph g;
} PendingGlyph;
static PPU_TLS PendingGlyph* sGlyphPend;
static PPU_TLS int sGlyphPendCount, sGlyphRow;
#endif

static int BgTextRoom(void) {
#ifdef PORT_PPU_THREADS
    if (sGlyphPend)
        return sGlyphPendCount < 1024;
#endif
    return sBgTextCount < 1024;
}

static BgTextGlyph* BgTextNew(void) {
#ifdef PORT_PPU_THREADS
    if (sGlyphPend) {
        sGlyphPend[sGlyphPendCount].row = sGlyphRow;
        return &sGlyphPend[sGlyphPendCount++].g;
    }
#endif
    return &sBgTextGlyphs[sBgTextCount++];
}

void PortClearBgTextTiles(void) {
    memset(sBgTextTiles, 0, sizeof(sBgTextTiles));
    memset(sBgTextTilesPrev, 0, sizeof(sBgTextTilesPrev));
}

void PortRegisterBgTextTile(void* address, int code, int style, const void* source32) {
    uintptr_t offset = (uintptr_t)address - GBA_VRAM;
    BgTextTile* tile;
    if (offset >= 0x10000 || (offset & 31) || !source32) return;
    tile = &sBgTextTiles[offset / 32];
    if (tile->code && memcmp(tile->source, source32, 32))
        sBgTextTilesPrev[offset / 32] = *tile;
    tile->code = (uint16_t)code;
    tile->style = (uint8_t)style;
    tile->faceIndex = (uint8_t)((style & 0xFF00) ? (style >> 8) & 15 : 15);
    tile->shadowIndex = (uint8_t)((style & 0xFF00) ? (style >> 12) & 15 : 14);
    tile->panelIndex = (uint8_t)((style & 0xFF00) ? (style >> 16) & 15 : 13);
    if (!(style & 0xFF00)) {
        /* The tile's own colours: the commonest index is the panel behind the
           digit, the next ones its face and shadow. Greyed-out panels use
           other indices than the active ones, so a fixed choice would not
           match what the cartridge shows. */
        int count[16] = { 0 }, order[3] = { -1, -1, -1 }, i, k;
        for (i = 0; i < 32; i++) {
            count[((const uint8_t*)source32)[i] & 15]++;
            count[((const uint8_t*)source32)[i] >> 4]++;
        }
        for (k = 0; k < 3; k++)
            for (i = 1; i < 16; i++)
                if (count[i] && i != order[0] && i != order[1] && (order[k] < 0 || count[i] > count[order[k]]))
                    order[k] = i;
        if (order[1] >= 0) {
            tile->panelIndex = (uint8_t)order[0];
            tile->faceIndex = (uint8_t)order[1];
            tile->shadowIndex = (uint8_t)(order[2] >= 0 ? order[2] : order[0]);
        }
    }
    {
        /* Measure the selected ink, including callers with explicit palette
           indices. A dense digit can have more shadow than panel pixels;
           frequency is not a safe way to identify those numeric families. */
        int top = 8, bottom = -1, y, xx;
        for (y = 0; y < 8; y++) for (xx = 0; xx < 8; xx++) {
            uint8_t v = ((const uint8_t*)source32)[y * 4 + xx / 2];
            int c = (xx & 1) ? v >> 4 : v & 15;
            if (c && c != tile->panelIndex &&
                (c == tile->faceIndex || c == tile->shadowIndex)) {
                if (y < top) top = y;
                if (y > bottom) bottom = y;
            }
        }
        tile->cap = bottom > top ? (uint8_t)(bottom - top) : 0;
        tile->base = bottom > top ? (uint8_t)bottom : 0;
    }
    memcpy(tile->source, source32, 32);
}

/* A baked numeric tile can share a generated cell's meaning/palette while
   retaining its own original pixels (including different shadow details). */
void PortRegisterBgTextTileLike(void* address, int code, const void* registered, const void* source32) {
    uintptr_t offset = (uintptr_t)registered - GBA_VRAM;
    const BgTextTile* like;
    if (offset >= 0x10000 || (offset & 31) || !source32) return;
    like = &sBgTextTiles[offset / 32];
    if (!like->code) return;
    PortRegisterBgTextTile(address, code,
                          like->style | like->faceIndex << 8 | like->shadowIndex << 12 | like->panelIndex << 16,
                          source32);
}

/* A docked layer is screen UI moved toward an edge: it shows only what the
   hardware would (no world-map continuation), so parked windows stay hidden. */
static unsigned sScreenBgMask;
static int sBgSplit[4]; /* PortBgSplit, below */
static int sBgSplitBands[4]; /* repeat authored ornamental tiles in the split gap */
static int sBgClip[4]; /* PortBgClip: UI layer kept to the GBA columns */
typedef struct MenuBandSource {
    const uint16_t* frame;
    const ObjTiles* tiles;
    const ObjPalette* palette;
    int y;
} MenuBandSource;
/* The menu assets the margins carry on (header, bands, tabs). The game sets
   them while it draws a frame, but that frame's sprites reach the screen
   only after the next VBlank: the margins use the values latched with them
   (PortMenuLatch), so they never run a frame ahead of the picture (the
   extensions blinked while a menu slid in or out). */
typedef struct MenuSources {
    const uint16_t* headerFrame;
    const ObjTiles* headerTiles;
    const ObjPalette* headerPalette;
    MenuBandSource bands[2];
    const uint16_t* tabFrame;
    const ObjTiles* tabTiles;
    const ObjPalette* tabPalette;
    int tabBg[2], tabX[2], tabY[2];
    int headerX, headerDrawn;
} MenuSources;
static MenuSources sMenuShown = { .tabBg = { -1, -1 } }, sMenuPend = { .tabBg = { -1, -1 } };
static uint8_t sJiminyPaperMask[240 * 160];
static uint32_t sJiminyNameEdges[2 * 24];
static int sJiminyPaperCapture;
static int sJiminyDetailCapture;
static int sJiminyPageCapture;
static int sJiminyCoverCapture;
static PortJiminyPageRow sJiminyPageRows[160];
static const void* sJiminyBookFrame;

const void* PortPpuJiminyBookFrame(void) { return sJiminyBookFrame; }

const uint8_t* PortPpuJiminyPaperMask(void) {
    return sJiminyPaperCapture ? sJiminyPaperMask : NULL;
}

const uint32_t* PortPpuJiminyNameEdges(void) {
    return sJiminyDetailCapture ? sJiminyNameEdges : NULL;
}

const PortJiminyPageRow* PortPpuJiminyPageRows(void) {
    return sJiminyPageCapture ? sJiminyPageRows : NULL;
}
/* Sample every menu extension before VBlank changes its rendering inputs. */
static void CaptureMenuMarginPixels(void);
#define sMenuHeaderFrame sMenuShown.headerFrame
#define sMenuHeaderTiles sMenuShown.headerTiles
#define sMenuHeaderPalette sMenuShown.headerPalette
#define sMenuBands sMenuShown.bands
#define sMenuTabFrame sMenuShown.tabFrame
#define sMenuTabTiles sMenuShown.tabTiles
#define sMenuTabPalette sMenuShown.tabPalette
#define sMenuTabBg sMenuShown.tabBg
#define sMenuTabX sMenuShown.tabX
#define sMenuTabY sMenuShown.tabY

/* VBlank: the sprites drawn this frame go on screen; so do their sources */
static uint32_t sMenuModeStart, sMenuHeaderMoved;
void PortMenuLatch(void) {
    if (sMenuPend.headerX != sMenuShown.headerX || sMenuPend.headerDrawn != sMenuShown.headerDrawn)
        sMenuHeaderMoved = PortFrameCount();
    sMenuShown = sMenuPend;
    sMenuPend.headerDrawn = 0;
}

/* a menu sliding in (its first frames) or out (its header moving) */
int PortMenuSliding(void) {
    uint32_t now = PortFrameCount();
    return now - sMenuModeStart < 45 || now - sMenuHeaderMoved < 8;
}
static int sSceneNarrow, sNarrowWanted, sNarrowWait; /* PortSceneNarrow, below */
static int sSpotlight;
static int sSpotlightTileRuns;
static int sObjSkipClear;
static int sObjAffineSpan;
static int sSpotlightBg0Runs;
static int sSpotlightTrimMargins;
static int sSpotlightOverlayFast;
static int sSpotlightBg0Edges;
static int sSpotlightClearRows;
static int sSpotlightSkipMargins;
static int sTitleArtFade, sTitleBands;
static uint32_t sTitleBand[2][GBA_SCREEN_H];
static uint8_t sTitleBandObj[2][GBA_SCREEN_H];
void PortTitleBands(int enabled) { sTitleBands = enabled != 0; }
unsigned int PortTitleBandPixel(int side, int y) {
    return sTitleBands && y >= 0 && y < GBA_SCREEN_H ? sTitleBand[side > 0][y] : 0;
}
unsigned int PortTitleFooterPixel(int side, int y) {
    return sTitleBands && y >= 0 && y < GBA_SCREEN_H && sTitleBandObj[side > 0][y] ? sTitleBand[side > 0][y] : 0;
}
static uint16_t sTitlePalette[256];
static PPU_TLS uint16_t sTitleFadeColors[49][256];
static uint16_t sTitleColorIndex[0x8000];
static struct {
    uint16_t red, green, blue, color;
} sTitleCandidates[256];
static int sTitleCandidateCount;
static PPU_TLS uint8_t sTitleFadeReady[49][256];
static PPU_TLS uint64_t sTitleWorkerPaletteEpoch;
static uint64_t sTitlePaletteEpoch;
static int sTitlePaletteValid;
void PortTitleArtFade(int enabled) {
    sTitleArtFade = enabled != 0;
    sTitlePaletteValid = 0;
}
/* The first illustration (the developer credit over Sora) is on BG0 until the press-start bar takes that layer: its
   right and bottom edges fade as the title's (BG1) do. */
static int sTitleArtFadeBg0;
void PortTitleArtFadeFirst(int enabled) {
    sTitleArtFadeBg0 = enabled != 0;
}
void PortSetSpotlight(int active) { sSpotlight = active; }
int PortSpotlightActive(void) { return sSpotlight; }
void PortPpuVisitState(PortStateVisitor visit) {
    VisitOamRenderState(visit);
    visit(sBgLatch, sizeof(sBgLatch));
    visit(sBgShift, sizeof(sBgShift));
    visit(sBgShiftLatched, sizeof(sBgShiftLatched));
    visit(sBgDocked, sizeof(sBgDocked));
    visit(sBgDockedLatched, sizeof(sBgDockedLatched));
    visit(&sBattleView, sizeof(sBattleView));
    visit(sArenaBands, sizeof(sArenaBands));
    visit(sBgTextTiles, sizeof(sBgTextTiles));
    visit(sOamExt, sizeof(sOamExt));
    visit(sBgWorld, sizeof(sBgWorld));
    visit(sBgWorldLatched, sizeof(sBgWorldLatched));
    visit(sBgIso, sizeof(sBgIso));
    visit(sBgIsoLatched, sizeof(sBgIsoLatched));
    visit(sBgSplit, sizeof(sBgSplit));
    visit(&sScreenBgMask, sizeof(sScreenBgMask));
    visit(sBgSplitBands, sizeof(sBgSplitBands));
    visit(sBgClip, sizeof(sBgClip));
    visit(&sSceneNarrow, sizeof(sSceneNarrow));
    visit(&sNarrowWanted, sizeof(sNarrowWanted));
    visit(&sNarrowWait, sizeof(sNarrowWait));
    visit(&sSpotlight, sizeof(sSpotlight));
    visit(&sTitleArtFade, sizeof(sTitleArtFade));
    visit(&sTitleBands, sizeof(sTitleBands));
    visit(&sMenuShown, sizeof(sMenuShown));
    visit(&sMenuPend, sizeof(sMenuPend));
}

void PortSetBgShiftX(int bg, int shift) {
    if (bg >= 0 && bg < 4) {
        sBgShift[bg] = shift;
        sBgDocked[bg] = 0;
    }
}

void PortDockBg(int bg, int shift) {
    if (bg >= 0 && bg < 4) {
        sBgShift[bg] = shift;
        sBgDocked[bg] = 1;
    }
}

int PortWideMarginX(void) {
    return gPortScreen.wide ? gPortScreen.originX : 0;
}

int gPortSpriteShiftY;

int PortWideMarginY(void) {
    return gPortScreen.wide ? gPortScreen.originY : 0;
}

/* Anchors nest (a HUD task may draw child tasks), so keep a small stack. */
static int sHudStack[16][5];
static int sHudDepth;
static int sHudAx, sHudAy;
static int sHudAyQ; /* ay 3: vertical anchor in 1/256ths, -256 top .. 256 bottom */

void PortHudBegin(int ax, int ay) {
    if (sHudDepth < 16) {
        sHudStack[sHudDepth][0] = gPortSpriteShiftX;
        sHudStack[sHudDepth][1] = gPortSpriteShiftY;
        sHudStack[sHudDepth][2] = sHudAx;
        sHudStack[sHudDepth][3] = sHudAy;
        sHudStack[sHudDepth][4] = sHudAyQ;
    }
    sHudDepth++;
    sHudAx = ax;
    sHudAy = ay;
    sHudAyQ = ay * 256;
    /* ax 2: the HUD's scale, but placed where the world puts it (the
       enemy's card follows its enemy across the arena) */
    gPortSpriteShiftX = (ax == 2 ? 0 : ax) * PortWideMarginX();
    gPortSpriteShiftY = ay * PortWideMarginY();
}

int gPortWorldScale; /* the world's pixel scale (presenter), for ax 2 */

/* x on the HUD canvas of a world-placed sprite (ax 2): its centre stays
   over the same window point as in the world picture */
static int HudWorldX(int ox, int bw, int w) {
    int hs = gPortHudScale > 0 ? gPortHudScale : 1, ws = gPortWorldScale > 0 ? gPortWorldScale : hs;
    int centre = ox + bw / 2 + gPortScreen.originX - gPortScreen.width / 2;
    return w / 2 + centre * ws / hs - bw / 2;
}

void PortHudEnd(void) {
    if (sHudDepth > 0)
        sHudDepth--;
    if (sHudDepth < 16) {
        gPortSpriteShiftX = sHudStack[sHudDepth][0];
        gPortSpriteShiftY = sHudStack[sHudDepth][1];
        sHudAx = sHudStack[sHudDepth][2];
        sHudAy = sHudStack[sHudDepth][3];
        sHudAyQ = sHudStack[sHudDepth][4];
    }
}

/* Cards that travel between the deck (bottom) and the stock under the HP
   gauge (top): each sprite's vertical anchor follows its own height, so it
   ends docked to whichever edge it reaches without jumping on the way. */
void PortHudBeginFollowY(int ax) {
    PortHudBegin(ax, 0);
    sHudAy = 3;
    sHudAyQ = 0;
    gPortSpriteShiftY = 0;
}


/* Pointers/highlights that refer to HUD elements: anchor by screen zone,
   matching the corners the HUD itself is docked to. */
void PortHudBeginAt(int x, int y) {
    int ax = x < 80 ? -1 : (x >= 160 ? 1 : 0);
    int ay = y < 54 ? -1 : (y >= 80 ? 1 : 0);

    PortHudBegin(ax, ay);
}

/* Which sprite entries / OAM slots belong to the HUD, and their anchor. */
typedef struct SpriteTag {
    uint8_t hud;
    int8_t ax;
    int8_t ay;
    uint16_t text; /* HD text: pixel-font character (Shift-JIS in Japanese), 0 for other sprites */
    uint8_t style; /* HD text font: 0 dialogue / menu, 1 movie subtitles, 2 numbers, 4 the pause panel's numbers */
    uint8_t screen; /* drawn by a menu: goes on the screen layer */
    uint8_t header; /* a menu header (DrawMenuHeader) */
    uint8_t hdHudPart; /* HD enemy panel: frame, cap, live bar */
    uint8_t digit;
    uint8_t eventShadowActor; /* exact owner supplied by the event shadow task */
    int16_t ayq; /* ay 3 only */
    int16_t clipX0, clipX1; /* x0==x1: no clip; coordinates include docking shift */
    int16_t anchorX, anchorY; /* exact emitted SpriteEntry origin, before part offsets */
    uint8_t anchorValid;
    uint8_t docked; /* moved to an edge of the wide picture (a message window's portrait and cursor): not of the scene */
} SpriteTag;
_Static_assert(sizeof(SpriteTag) == 24, "SpriteTag: saved in the states");
static SpriteTag sEntryTag[128];
static SpriteTag sOamTag[PORT_OAM_CAPACITY];
static int sSpriteClipX0, sSpriteClipX1;
static uint8_t sEventShadowActor;

void PortSpriteEventShadowOwner(int role) {
    sEventShadowActor = role >= 1 && role <= 3 ? (uint8_t)role : 0;
}

void PortSpriteClipX(int x0, int x1) {
    sSpriteClipX0 = x0;
    sSpriteClipX1 = x1;
}

static int FollowQ(int y) {
    return y >= 96 ? 256 : y <= 40 ? -256 : -256 + (y - 40) * 512 / 56;
}

/* The vertical shift of a sprite drawn now (engine.c, sprite.c). */
int PortSpriteShiftY(int entry, int y) {
    int q, shift;
    const char* handheldRaise;
    PORT_ENV_ONCE(handheldRaise, getenv, "KHCOM_GA36_HUD_RAISE");
    if (sHudDepth == 0)
        return gPortSpriteShiftY;
    q = sHudAy == 3 ? FollowQ(y) : sHudAy * 256;
    if (sHudAy == 3 && entry >= 0 && entry < 128)
        sEntryTag[entry].ayq = (int16_t)q;
    shift = sHudAy == 3 ? q * PortWideMarginY() / 256 : gPortSpriteShiftY;
    /* At fixed 480p the HUD normally shares the world canvas, so TagHudY
       never runs. Raise bottom cards there, including the played stacks. */
    if (sHudAx == 2 && sHudAy == 1)
        q = FollowQ(y); /* enemy stocks reach the top while the hand stays low */
    if (handheldRaise && PortFixed480p() && sBattleView && gPortHudScale == 0 && q > -256) {
        /* The bottom rows (hand, deck and enemy or boss stocks alike) end this
           many lines higher than on the cartridge. */
        static int raise = -1, enemyRaise;
        if (raise < 0) {
            const char* lines = getenv("KHCOM_GA36_HAND_RAISE");
            const char* enemyLines = getenv("KHCOM_GA36_ENEMY_RAISE");
            raise = lines ? atoi(lines) : 16;
            if (raise < 0 || raise > 40) raise = 16;
            /* enemy and boss cards sit higher on the cartridge: their own
               amount puts both bottoms on one line */
            enemyRaise = enemyLines ? atoi(enemyLines) : raise;
            if (enemyRaise < -12 || enemyRaise > 40) enemyRaise = raise;
        }
        shift -= (sHudAx == 2 && sHudAy == 1 ? enemyRaise : raise) * (q + 256) / 512;
    }
    return shift;
}

/* The tag's vertical shift on the world canvas, and its place on the HUD. */
static int TagShiftY(const SpriteTag* t) {
    return t->ay == 3 ? t->ayq * gPortScreen.originY / 256 : t->ay * gPortScreen.originY;
}
static int TagHudY(const SpriteTag* t, int yg, int h, int raise) {
    int q;
    if (t->ay != 3)
        return t->ay < 0 ? yg : (t->ay > 0 ? h - (GBA_SCREEN_H - yg) - raise : yg + (h - GBA_SCREEN_H) / 2);
    q = t->ayq + 256; /* 0 top .. 512 bottom */
    return yg + (h - GBA_SCREEN_H) * q / 512 - raise * q / 512;
}

static int sHudLayer;
static int sHudCanvasFallback;
static int sHudFrameW, sHudFrameH, sHudFrameScale, sHudFrameWorldScale;

/* OAM and HUD geometry belong to the same PPU frame. Options can change the
 * desired geometry while that frame is frozen; its consumer must keep using
 * the preflighted dimensions until a real PPU frame replaces it. */
void PortPpuHudFrameBegin(int saved[4]) {
    saved[0] = gPortHudW; saved[1] = gPortHudH; saved[2] = gPortHudScale; saved[3] = gPortWorldScale;
    gPortHudW = sHudFrameW; gPortHudH = sHudFrameH; gPortHudScale = sHudFrameScale; gPortWorldScale = sHudFrameWorldScale;
}
void PortPpuHudFrameEnd(const int saved[4]) {
    gPortHudW = saved[0]; gPortHudH = saved[1]; gPortHudScale = saved[2]; gPortWorldScale = saved[3];
}

static int sHdText;
static int sJafarFight; /* this frame shows Jafar's room (port_jafar.c) */
int gPortHdHudPart;
int gPortHudDigit;
static PortHudDigit* sHudDigits;
static int sHudDigitCount;
static uint16_t* sHudDigitOwners;
static size_t sHudDigitOwnerSize;
static uint8_t* sEnemyBarMask;
static size_t sEnemyBarMaskSize;
static int sEnemyBarRect[4], sEnemyBarSlot;
static uint32_t sEnemyBarRows[32];
static uint8_t* sPlayerBarMask;
static size_t sPlayerBarMaskSize;
static int sPlayerBarRect[4], sPlayerBarSlot;
static uint32_t sPlayerBarRows[32];
static int sPlayerFullHp;
int PortPpuPlayerHudFullHp(void) { return sPlayerFullHp; }
static int sPlayerFrameRect[4];
int PortPpuPlayerHudFrame(int* rect) {
    if (sPlayerFrameRect[2] < sPlayerFrameRect[0]) return 0;
    memcpy(rect, sPlayerFrameRect, sizeof(sPlayerFrameRect));
    return 1;
}
int PortPpuPlayerHudBar(int* rect, uint32_t* rows) {
    if (sPlayerBarRect[2] < sPlayerBarRect[0]) return 0;
    memcpy(rect, sPlayerBarRect, sizeof(sPlayerBarRect));
    memcpy(rows, sPlayerBarRows, sizeof(sPlayerBarRows));
    return 1;
}
int PortPpuPlayerHudBarVisible(int x, int y) {
    int front;
    if (!sPlayerBarMask || !sHudDigitOwners || x < 0 || y < 0 || x >= gPortHudW || y >= 32) return 0;
    front = sHudDigitOwners[y * gPortHudW + x];
    return sPlayerBarMask[y * gPortHudW + x] && (front == 0 || front >= sPlayerBarSlot + 1);
}
int PortPpuEnemyHudBar(int* rect, uint32_t* rows) {
    if (sEnemyBarRect[2] < sEnemyBarRect[0]) return 0;
    memcpy(rect, sEnemyBarRect, sizeof(sEnemyBarRect));
    memcpy(rows, sEnemyBarRows, sizeof(sEnemyBarRows));
    return 1;
}
int PortPpuEnemyHudBarVisible(int x, int y) {
    int at = y * gPortHudW + x, front;
    if (!sEnemyBarMask || !sHudDigitOwners || x < 0 || y < 0 || x >= gPortHudW || y >= gPortHudH) return 0;
    front = sHudDigitOwners[at];
    return sEnemyBarMask[at] && (front == 0 || front >= sEnemyBarSlot + 1);
}
int PortPpuHudDigits(PortHudDigit* out, int max) {
    int n = sHudDigitCount < max ? sHudDigitCount : max;
    if (n) memcpy(out, sHudDigits, n * sizeof(*out));
    return n;
}
int PortPpuHudDigitVisible(int digit, int x, int y) {
    int front;
    if (!sHudDigitOwners || digit >= sHudDigitCount || x < 0 || y < 0 || x >= gPortHudW || y >= gPortHudH)
        return 0;
    front = sHudDigitOwners[y * gPortHudW + x];
    return front == 0 || front >= sHudDigits[digit].slot + 1;
}
int PortPpuHudSpriteVisible(int slot, int x, int y) {
    int front, frontKey, key;
    if (!sHudDigitOwners || slot<0 || slot>=PORT_OAM_CAPACITY || x<0 || y<0 || x>=gPortHudW || y>=gPortHudH) return 0;
    front=sHudDigitOwners[y*gPortHudW+x];
    if (!front) return 0;
    /* Native priority precedes OAM order. A foreground object can have a larger
       slot than this counter (e.g. a battle effect with OBJ priority zero). */
    frontKey = ((OamAttr(front-1, 2) >> 10) & 3) * PORT_OAM_CAPACITY + front-1;
    key = ((OamAttr(slot, 2) >> 10) & 3) * PORT_OAM_CAPACITY + slot;
    return frontKey >= key;
}
static int sEnemyHudRect[4]; /* left, top, right, bottom in HUD pixels */
static int sEnemyLabelRect[4];
static uint32_t sEnemyLabelColor;
int PortPpuEnemyHudLabel(int* rect, uint32_t* color) {
    if (sEnemyLabelRect[2] < sEnemyLabelRect[0]) return 0;
    memcpy(rect, sEnemyLabelRect, sizeof(sEnemyLabelRect));
    *color = sEnemyLabelColor;
    return 1;
}
int PortPpuEnemyHudRect(int* rect) {
    if (sEnemyHudRect[2] < sEnemyHudRect[0]) return 0;
    memcpy(rect, sEnemyHudRect, sizeof(sEnemyHudRect));
    return 1;
}
int gPortTextChar;
int gPortTextStyle;

/* ---- screen layer ---------------------------------------------------------------
 * Menus over the world (pause, save, world select, level up): their sprites
 * (drawn between PortScreenBegin/End) and the layers that are not world maps
 * are composed into gPortOverlay, gPortOverlayW x 160, which the presenter
 * scales to the window's height; the world keeps its own scale underneath.
 * The game marks every frame it draws such a menu.
 */
uint32_t gPortOverlay[PORT_MAX_W * GBA_SCREEN_H];
int gPortOverlayW = GBA_SCREEN_W;
int gPortScreenLayer; /* this frame uses the screen layer (set by the presenter); 2: only lingering a frame */
static int sScreenDepth, sScreenMark, sOverlay;
static int sScreenBg[4];
/* Synthesis presents its spotlight at menu scale and clears the world pass.
 * Its actors (Sora and the door) are world-tagged, but must share that same
 * composition, priority and scale. Keep this decision identical for native
 * pixels, HD sprite replacements and HD glyph occlusion (#380). */
static int SpriteOnScreen(int taggedScreen) {
    return sOverlay && (taggedScreen || (sSpotlight && (sScreenBgMask & 2u)));
}
void PortScreenBg(int bg, int on) {
    if ((unsigned)bg < 4) {
        if (on) sScreenBgMask |= 1u << bg;
        else sScreenBgMask &= ~(1u << bg);
    }
}
static PPU_TLS uint16_t sScrLine[PORT_MAX_W];
static PPU_TLS uint8_t sScrPrio[PORT_MAX_W];
static PPU_TLS uint16_t sScrIndex[PORT_MAX_W];
/* World-card light: keep the native OBJ blend target independently of the
 * visible HD replacement. Rows remain private to each PPU worker. */
static PPU_TLS uint16_t sScrBlendLine[PORT_MAX_W];
static PPU_TLS uint8_t sScrBlendPrio[PORT_MAX_W], sScrBlendSemi[PORT_MAX_W];
static uint8_t sScreenOccBg[PORT_MAX_W * GBA_SCREEN_H];
static uint8_t sScreenOccBgLayer[PORT_MAX_W * GBA_SCREEN_H];
static uint16_t sScreenOccObj[PORT_MAX_W * GBA_SCREEN_H];
static PPU_TLS uint8_t sScrSemi[PORT_MAX_W];

void PortScreenBegin(void) {
    sScreenDepth++;
    sScreenMark = 1;
}

void PortScreenEnd(void) {
    if (sScreenDepth > 0)
        sScreenDepth--;
}

int PortTakeScreenMark(void) {
    int m = sScreenMark;
    sScreenMark = 0;
    return m;
}

/* Screen-layer BG split (as in the Vita port): the columns left of `column`
   move into the left margin, the rest into the right one. 0: off. */

void PortBgSplit(int bg, int column) {
    if (bg >= 0 && bg < 4)
        sBgSplit[bg] = column;
}

int PortScreenMarginX(void) {
    return (gPortOverlayW - GBA_SCREEN_W) / 2;
}

int gPortHudScale;
int gPortHeaderDraw;
static int HeaderBandColor(int y, int phase);
static int HeaderPick(void);
static int HeaderGone(void);
int gPortHudW;
int gPortHudH;

void PortSpriteTag(int entry) {
    if (entry >= 0 && entry < 128) {
        sEntryTag[entry].hud = sHudDepth > 0;
        sEntryTag[entry].ax = (int8_t)sHudAx;
        sEntryTag[entry].ay = (int8_t)sHudAy;
        sEntryTag[entry].ayq = (int16_t)sHudAyQ;
        sEntryTag[entry].text = (uint16_t)gPortTextChar;
        sEntryTag[entry].style = (uint8_t)gPortTextStyle;
        sEntryTag[entry].screen = sScreenDepth > 0;
        sEntryTag[entry].docked = gPortSpriteShiftX != 0;
        sEntryTag[entry].header = gPortHeaderDraw != 0;
        sEntryTag[entry].hdHudPart = (uint8_t)gPortHdHudPart;
        sEntryTag[entry].digit = (uint8_t)gPortHudDigit;
        sEntryTag[entry].eventShadowActor = sEventShadowActor;
        sEntryTag[entry].clipX0 = (int16_t)sSpriteClipX0;
        sEntryTag[entry].clipX1 = (int16_t)sSpriteClipX1;
    }
}

/* HD sprites: which HD picture an OAM slot shows and the part's box in its frame (PortOamSetHdPart). */
typedef struct OamHdPart {
    uint16_t id;
    int16_t x, y, w, h;
    uint8_t flags, bank;
    const void *tiles, *frame; /* for the export (KHCOM_HDSPRITE_EXPORT) */
    const uint16_t* palette;   /* the part's original palette (ROM), for its fade */
} OamHdPart;
static OamHdPart sOamHd[PORT_OAM_CAPACITY];
extern const unsigned char gOlympiaSmallCardTiles[];
extern const unsigned char gCrabclawSmallCardTiles[], gDivineRoseSmallCardTiles[], gFairyHarpSmallCardTiles[];
extern const unsigned char gMetalChocoboSmallCardTiles[], gOathkeeperSmallCardTiles[], gPumpkinheadSmallCardTiles[];
extern const unsigned char gSpellbinderSmallCardTiles[], gUltimaWeaponSmallCardTiles[], gWishingStarSmallCardTiles[];
extern const unsigned char gJiminyBinderRingTiles[], gJiminyBinderRingFrame0[];

/* Only the native underlay changes: at fractional output scales its white
 * Olympia cell can escape the HD window's filtered right edge. Coordinates
 * are in the authored frame (-8,-20 origin), after the OAM flip/affine map.
 * Call only for an accepted HD replacement; missing/off HD stays untouched. */
static int SmallCardNativeColor(int i, int tx, int ty, int color) {
    /* Old illustration tips outside the HD window, not a recoloured frame:
     * only these 23 audited native cells in the horizontal seam change.
     * The two closing corners and the artwork below stay untouched. */
    static const struct { const void* tiles; unsigned cells; } top[] = {
        { gCrabclawSmallCardTiles, 0x0600u }, { gDivineRoseSmallCardTiles, 0x0700u },
        { gFairyHarpSmallCardTiles, 0x1800u }, { gMetalChocoboSmallCardTiles, 0x0800u },
        { gOathkeeperSmallCardTiles, 0x2400u }, { gPumpkinheadSmallCardTiles, 0x0F00u },
        { gSpellbinderSmallCardTiles, 0x0F00u }, { gUltimaWeaponSmallCardTiles, 0x0400u },
        { gWishingStarSmallCardTiles, 0x0F00u }
    };
    int x = sOamHd[i].x + tx + 8;
    if (sOamHd[i].y + ty == -5 && x >= 2 && x <= 13) {
        for (unsigned k = 0; k < sizeof(top) / sizeof(top[0]); k++)
            if (sOamHd[i].tiles == top[k].tiles && (top[k].cells & (1u << x)))
                return 0;
    }
    if (sOamHd[i].tiles == gOlympiaSmallCardTiles &&
        sOamHd[i].x + tx == 6 && sOamHd[i].y + ty == -1)
        return 0;
    /* Pumpkinhead's native illustration leaks through the HD window's
     * filtered top edge as one coloured output row below the black border.
     * Neutralize only that interior underlay, not the original two closing
     * corners (x=1/14), the native-only fallback or any HD artwork texel. */
    if (sOamHd[i].tiles == gPumpkinheadSmallCardTiles &&
        sOamHd[i].y + ty == -4 && x >= 2 && x <= 13)
        return 0;
    return color;
}

static uint8_t sMainHdPart[PORT_OAM_CAPACITY]; /* slot queued as an HD part of the game's picture (QueueMainHdParts) */
static int16_t sMainHdBox[PORT_OAM_CAPACITY][4]; /* its box on the canvas: x, y, w, h */
static uint8_t sMainHdScreen[PORT_OAM_CAPACITY];  /* ... on the screen layer (menus), its box in the screen layer's coordinates */
static int sMainHdAny;             /* some part queued this frame: the occupancy is collected for MainHdOver */
static int sScreenHdAny;           /* some part queued on the screen layer */
static unsigned char* sWorldBlendMemory;
static size_t sWorldBlendPixels;
static uint32_t *sWorldBlendNative, *sWorldBlendAdd;
static uint8_t* sWorldBlendMask;
static int sWorldBlendActive;
static int sWorldBlendWarned;
static size_t sWorldBlendFailedPixels;
static int sWorldBlendScreen, sWorldBlendW, sWorldBlendH;

static int WorldBlendWanted(void) {
    uint16_t control = IO16(0x50), weights = IO16(0x52);
    return ((control >> 6) & 3) == 1 &&
        (control & 0x1004) == 0x1004 &&
        (weights & 31) >= 16 && ((weights >> 8) & 31) >= 16;
}

static void WorldBlendPrepare(void) {
    size_t pixels;
    int found = 0;
    sWorldBlendActive = 0;
    if (!WorldBlendWanted() || !gPortConfig.hdCards) {
        sWorldBlendWarned = 0;
        sWorldBlendFailedPixels = 0;
        return;
    }
    /* Only the canvas that actually owns the world illustration participates.
     * Original/fixed views use the main picture; Auto may use a screen layer. */
    for (int i = 0; i < OamCount(); i++) {
        if (sOamHd[i].id && PortHdSpriteGroup(sOamHd[i].id) == 4 &&
            (OamAttr(i, 0) & 0x300) != 0x200) {
            sWorldBlendScreen = SpriteOnScreen(sOamTag[i].screen);
            found = 1;
            break;
        }
    }
    if (!found) return;
    sWorldBlendW = sWorldBlendScreen ? gPortOverlayW : gPortScreen.width;
    sWorldBlendH = sWorldBlendScreen ? GBA_SCREEN_H : gPortScreen.height;
    pixels = (size_t)sWorldBlendW * sWorldBlendH;
    if (gPortConfig.colorCorrection || sWorldBlendW < GBA_SCREEN_W || sWorldBlendW > PORT_MAX_W ||
        sWorldBlendH < GBA_SCREEN_H || pixels > PORT_MAX_W * GBA_SCREEN_H ||
        !!sScreenBg[2] != sWorldBlendScreen) {
        if (!sWorldBlendWarned) PortLog("HD world light: native fallback (LCD colour transform or canvas limits)");
        sWorldBlendWarned = 1;
        return;
    }
    if (pixels == sWorldBlendFailedPixels) return; /* retry at a new effect/geometry, not every frame */
    if (pixels != sWorldBlendPixels) {
        /* Release before resize: never overlap two complete scratch sets. */
        free(sWorldBlendMemory);
        sWorldBlendMemory = malloc(pixels * (2 * sizeof(uint32_t) + 1));
        sWorldBlendPixels = sWorldBlendMemory ? pixels : 0;
    }
    if (!sWorldBlendMemory) {
        sWorldBlendFailedPixels = pixels;
        if (!sWorldBlendWarned) PortLog("HD world light: native fallback (scratch allocation)");
        sWorldBlendWarned = 1;
        return;
    }
    sWorldBlendNative = (uint32_t*)sWorldBlendMemory;
    sWorldBlendAdd = sWorldBlendNative + pixels;
    sWorldBlendMask = (uint8_t*)(sWorldBlendAdd + pixels);
    memset(sWorldBlendMemory, 0, pixels * (2 * sizeof(uint32_t) + 1));
    sWorldBlendActive = 1;
    sWorldBlendFailedPixels = 0;
    sWorldBlendWarned = 0;
}

static int WorldBlendCanvasValid(int screen) {
    return sWorldBlendActive && sWorldBlendScreen == screen &&
        sWorldBlendW == (screen ? gPortOverlayW : gPortScreen.width) &&
        sWorldBlendH == (screen ? GBA_SCREEN_H : gPortScreen.height);
}

const uint32_t* PortPpuScreenAdditive(void) {
    return WorldBlendCanvasValid(1) ? sWorldBlendAdd : NULL;
}

const uint32_t* PortPpuMainAdditive(void) {
    return WorldBlendCanvasValid(0) ? sWorldBlendAdd : NULL;
}
/* The title's logo as an affine background (BG2: its zoom in the intro, the staff roll's end), drawn HD instead
   while the title says so (PortTitleLogoBg) and the HD title is on. */
static int sTitleLogoBg, sTitleLogoBgHd;
static int sTitleBarHd; /* the title's press-start bar (BG0) drawn smooth this frame (TitleBarLine) */
static int sTitleArtHd; /* the title's illustration drawn HD this frame: bit 0 in place of BG0 (the intro's close-up),
                           bit 1 of BG1 (the whole picture) */
extern const unsigned char gTitleLogoBgTiles[];
extern const unsigned char gTitleSoraBgPalette[];
extern const unsigned char gTitleLogoBgPalette[];
extern uint8_t gBgPaletteBank[4]; /* engine.c: the palette bank each BG's palette was loaded at */
void PortTitleLogoBg(int on) {
    sTitleLogoBg = on != 0;
}
static void QueueMainHdParts(void);
static void MainHdOver(void);

void PortOamTagsReset(void) {
    sOamPartCount = PORT_OAM_NATIVE;
    memset(sOamTag, 0, sizeof(sOamTag));
    memset(sOamHd, 0, sizeof(sOamHd));
}

/* Snapshot the extra parts with their matching ownership and replacement
 * tags. Cartridge saves and the SpriteWork ABI are unchanged; raw snapshots
 * are already checked against the exact game build by the state loader. */
static void VisitOamRenderState(PortStateVisitor visit) {
    visit(sExtraOam, sizeof(sExtraOam));
    visit(&sOamPartCount, sizeof(sOamPartCount));
    visit(sEntryTag, sizeof(sEntryTag));
    visit(sOamTag, sizeof(sOamTag));
    visit(sOamHd, sizeof(sOamHd));
}

void PortOamSetHdPart(int oamIndex, const void* tiles, const void* frame, int x, int y, int w, int h, int flags,
                      const void* palette, int bank) {
    if (oamIndex < 0 || oamIndex >= PORT_OAM_CAPACITY)
        return;
    sOamHd[oamIndex].id = (uint16_t)PortHdSpriteFind(tiles, frame);
    sOamHd[oamIndex].x = (int16_t)x;
    sOamHd[oamIndex].y = (int16_t)y;
    sOamHd[oamIndex].w = (int16_t)w;
    sOamHd[oamIndex].h = (int16_t)h;
    sOamHd[oamIndex].flags = (uint8_t)flags;
    sOamHd[oamIndex].tiles = tiles;
    sOamHd[oamIndex].frame = frame;
    sOamHd[oamIndex].palette = palette;
    sOamHd[oamIndex].bank = (uint8_t)bank;
}

static void ExportSprites(void);
int PortHdSpriteKeepsCartridge(int id);

/* The native frame closes over the picture at these two authored cells.
 * Keep their own palette colours above the HD window, not a generic black
 * patch or an alpha cutout whose filtering spills into adjacent artwork. */
static int SmallCardNativeCorner(int i, int tx, int ty) {
    int x = sOamHd[i].x + tx;
    return sOamHd[i].y + ty == -4 && (x == -7 || x == 6) &&
           PortHdSpriteKeepsCartridge(sOamHd[i].id);
}

/* Characters the outline font draws: printable Windows-1252 codes. The codes
   below 0x20 are icons (arrows, button shapes) and stay pixel art. */
static int HdTextGlyph(int oamIndex) {
    int c = sOamTag[oamIndex].text;

    if ((sHudCanvasFallback && sOamTag[oamIndex].hud) || !sHdText || c <= 0x20 || c == 0x7F)
        return 0;
    if (c > 0xFF) /* Shift-JIS (Japanese version); 0x8140 is the wide space */
        return c >= 0x8141;
    return c != 0x81 && c != 0x8D && c != 0x8F && c != 0x90 && c != 0x9D;
}

/* HD text for sprites written straight into OAM (movie subtitles). */
void PortOamSetText(int oamIndex, int code, int style) {
    if (oamIndex >= 0 && oamIndex < PORT_OAM_CAPACITY) {
        memset(&sOamTag[oamIndex], 0, sizeof(sOamTag[0]));
        /* Cartridge horizontal bar is glyph 25, below printable Latin.
           Subtitle punctuation belongs in the HD line, unlike button icons. */
        sOamTag[oamIndex].text = (uint16_t)(style == 1 && code == 25 ? 0x97 : code);
        sOamTag[oamIndex].style = (uint8_t)style;
    }
}

void PortOamSetSource(int oamIndex, int entry) {
    if (oamIndex >= 0 && oamIndex < PORT_OAM_CAPACITY && entry >= 0 && entry < 128) {
        sOamTag[oamIndex] = sEntryTag[entry];
        if (gSpriteWork && entry < gSpriteWork->entryCount) {
            sOamTag[oamIndex].anchorX=(int16_t)gSpriteWork->entries[entry].x;
            sOamTag[oamIndex].anchorY=(int16_t)gSpriteWork->entries[entry].y;
            sOamTag[oamIndex].anchorValid=1;
        }
    }
}

int PortPpuOverlayActive(void) {
    return sOverlay;
}

int PortPpuHudActive(void) {
    return sHudLayer;
}
uint32_t* gPortFrame;
uint32_t* gPortMenuBackground;

#define PLTT16 PPU_PLTT_BASE
#define VRAM8 ((const uint8_t*)(uintptr_t)GBA_VRAM)

/* The START menu's panel: level, HP and points are 8x8 parts whose tiles the game fills with its digits
   (MapMenuWriteDigits3 / 5), and the bar of the HP is drawn in the panel itself. Read each frame from the tiles
   shown, so a value written later, a loaded state or HD text switched under the menu need nothing else. */
enum { PANEL_FACE = 1, PANEL_SHADOW = 7, PANEL_BACK = 8 };
extern const unsigned char gMapMenuDigitTiles[], gMapMenuStatusTiles[];
#ifdef VERSION_EU
extern const unsigned char gMapMenuStatusFrenchTiles[], gMapMenuStatusSpanishTiles[], gMapMenuStatusItalianTiles[],
    gMapMenuStatusGermanTiles[];
#endif
static uint8_t sPanelDigit[PORT_OAM_CAPACITY];                             /* this part is one of the digits */
static uint8_t sPanelSlash[PORT_OAM_CAPACITY], sPanelSlashY[PORT_OAM_CAPACITY]; /* the bar in this part; 0: none */
/* The panel's figures in the picture just drawn. The HD text is presented after the game has written the next
   frame's sprites, so what is learnt of these ones is not kept in their tags. */
static struct { int16_t x, y; uint16_t slot, a2; uint8_t code; } sPanelGlyph[24];
static int sPanelGlyphs;

static int IsPausePanel(const void* tiles) {
#ifdef VERSION_EU
    if (tiles == gMapMenuStatusFrenchTiles || tiles == gMapMenuStatusSpanishTiles ||
        tiles == gMapMenuStatusItalianTiles || tiles == gMapMenuStatusGermanTiles)
        return 1;
#endif
    return tiles == gMapMenuStatusTiles;
}

static int PanelPixel(int tile, int wide, int x, int y) {
    int at = 0x10000 + (((tile + (y >> 3) * wide + (x >> 3)) * 32 + (y & 7) * 4 + ((x & 7) >> 1)) & 0x7FFF);
    return (x & 1) ? VRAM8[at] >> 4 : VRAM8[at] & 15;
}

static void KeepPanelGlyph(int i, int dx, int dy, int code) {
    int x = OamAttr(i, 1) & 0x1FF, y = OamAttr(i, 0) & 0xFF;
    if (sPanelGlyphs == (int)(sizeof(sPanelGlyph) / sizeof(sPanelGlyph[0])))
        return;
    if ((sOamExt[i].x & 0x1FF) == x && (sOamExt[i].y & 0xFF) == y) {
        x = sOamExt[i].x;
        y = sOamExt[i].y;
    } else {
        if (y >= GBA_SCREEN_H) y -= 256;
        if (x >= 256) x -= 512;
    }
    sPanelGlyph[sPanelGlyphs].x = (int16_t)(x + dx);
    sPanelGlyph[sPanelGlyphs].y = (int16_t)(y + dy);
    sPanelGlyph[sPanelGlyphs].slot = (uint16_t)i;
    sPanelGlyph[sPanelGlyphs].a2 = OamAttr(i, 2);
    sPanelGlyph[sPanelGlyphs++].code = (uint8_t)code;
}

static void PausePanelNumbers(void) {
    int i, d, k, x, y;

    sPanelGlyphs = 0;
    for (i = 0; i < OamCount(); i++) {
        uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1);
        int tile = OamAttr(i, 2) & 0x3FF;

        sPanelDigit[i] = sPanelSlash[i] = 0;
        if (!sHdText || !sOamTag[i].screen || (a0 & 0x2300) || (a1 & 0x3000) || !IsPausePanel(sOamHd[i].tiles))
            continue;
        if ((a0 >> 14) == 0 && (a1 >> 14) == 0) {
            for (d = 0; d < 10; d++)
                if (!memcmp(VRAM8 + 0x10000 + tile * 32, gMapMenuDigitTiles + d * 32, 32)) {
                    sPanelDigit[i] = 1;
                    KeepPanelGlyph(i, 0, 0, '0' + d);
                    break;
                }
        } else if ((a0 >> 14) == 1 && (a1 >> 14) == 3) {
            for (y = 8; y < 24 && !sPanelSlash[i]; y++)
                for (x = 40; x < 58 && !sPanelSlash[i]; x++) {
                    for (k = 0; k < 6; k++)
                        if (PanelPixel(tile, 8, x + 5 - k, y + k) != PANEL_FACE ||
                            PanelPixel(tile, 8, x + 5 - k, y + k + 1) != PANEL_SHADOW)
                            break;
                    if (k < 6)
                        continue;
                    sPanelSlash[i] = (uint8_t)x;
                    sPanelSlashY[i] = (uint8_t)y;
                    KeepPanelGlyph(i, x - 1, y - 1, '/');
                }
        }
    }
}

/* The registration that matches what the tile holds now: the latest, else the one before. */
static const BgTextTile* BgTextTileAt(unsigned offset) {
    const BgTextTile* t = &sBgTextTiles[offset / 32];
    if (t->code && !memcmp(t->source, VRAM8 + offset, 32))
        return t;
    t = &sBgTextTilesPrev[offset / 32];
    return t->code && !memcmp(t->source, VRAM8 + offset, 32) ? t : &sBgTextTiles[offset / 32];
}

#define OAM16 PPU_OAM_BASE

/* Line buffers hold BGR555 colours; bit 15 marks a transparent pixel. */
#define TRANSPARENT 0x8000

enum {
    LAYER_BG0,
    LAYER_BG1,
    LAYER_BG2,
    LAYER_BG3,
    LAYER_OBJ,
    LAYER_BD,
};

#define WIN_BG(n) (1 << (n))
#define WIN_OBJ 0x10
#define WIN_SFX 0x20

static PPU_TLS uint16_t sBgLine[4][PORT_MAX_W];
static PPU_TLS uint16_t sObjLine[PORT_MAX_W];
static PPU_TLS int sLineHasObjects;
static PPU_TLS uint8_t sObjPrio[PORT_MAX_W];
static PPU_TLS uint16_t sObjIndex[PORT_MAX_W];
/* Native pixels suppressed by HD title signs, used only to continue their
   authored footer bands. They never draw back over the HD lettering. */
static PPU_TLS uint16_t sTitleSampleLine[PORT_MAX_W];
static PPU_TLS uint8_t sTitleSamplePrio[PORT_MAX_W], sTitleSampleSemi[PORT_MAX_W];
/* HUD layer: what covers each canvas pixel in the GBA's own compositing, so
   HUD sprites stay behind what the cartridge draws in front of them: the
   highest-priority opaque BG (4: none) and the winning other OBJ as
   priority * PORT_OAM_CAPACITY + OAM index (0xFFFF: none). A window that hides OBJs there
   reads as 0 / 0. */
static uint8_t* sOccBg;
static uint8_t* sOccBgLayer;
/* HD-2D: 1 where a message window (docked layer) shows; allocated on use. */
static uint8_t* sMsgMask; /* 1 where a message window shows */
static uint16_t* sOccObj;
static PPU_TLS uint8_t sObjSemi[PORT_MAX_W];
static PPU_TLS uint8_t sObjWin[PORT_MAX_W];
static PPU_TLS uint8_t sWinMask[PORT_MAX_W];
/* Wide view: 1 where some layer has world data (or inside the GBA picture);
   the backdrop shows black elsewhere, i.e. beyond the edge of the world. */
static PPU_TLS uint8_t sInWorld[PORT_MAX_W];
static uint16_t sWorldPadding[4]; /* Opaque, uniform map-corner padding; never scenery repeated. */
/* Ephemeral bounds of an entirely opaque rectangular scenery plane. Empty
 * authoring margins may surround it; partial tiles / foreground art reject it. */
static int sTiledBackdropBg = -1;
static int sTiledBackdropBounds[4];

/* Affine background reference points (internal registers). */
static PPU_TLS int32_t sAffX[2], sAffY[2];
static uint32_t sAffLatchX[2], sAffLatchY[2];

static uint32_t sColorLut[0x8000];
static int sLutMode = -1;

/* Visible span of the current frame in GBA coordinates. */
static int sLeft, sRight, sTop, sBottom;

static int32_t Sext28(uint32_t v) {
    return (int32_t)(v << 4) >> 4;
}

static void BuildLut(void) {
    int c;

    if (sLutMode == gPortConfig.colorCorrection)
        return;
    sLutMode = gPortConfig.colorCorrection;
    for (c = 0; c < 0x8000; c++) {
        int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        int R, G, B;

        if (sLutMode) {
            /* Approximation of the GBA's darker, desaturated LCD. */
            double lr = r / 31.0, lg = g / 31.0, lb = b / 31.0;
            double gr = lr * lr * 0.84 + lg * lg * 0.18 + lb * lb * 0.0;
            double gg = lr * lr * 0.09 + lg * lg * 0.67 + lb * lb * 0.26;
            double gb = lr * lr * 0.15 + lg * lg * 0.10 + lb * lb * 0.73;
            R = (int)(255.0 * (gr > 1 ? 1 : gr) + 0.5);
            G = (int)(255.0 * (gg > 1 ? 1 : gg) + 0.5);
            B = (int)(255.0 * (gb > 1 ? 1 : gb) + 0.5);
            /* gamma back up so the result is not overly dark */
            {
                R = (int)(sqrt(R / 255.0) * 255.0 + 0.5);
                G = (int)(sqrt(G / 255.0) * 255.0 + 0.5);
                B = (int)(sqrt(B / 255.0) * 255.0 + 0.5);
            }
        } else {
            R = (r << 3) | (r >> 2);
            G = (g << 3) | (g >> 2);
            B = (b << 3) | (b >> 2);
        }
        sColorLut[c] = 0xFF000000u | ((uint32_t)R << 16) | ((uint32_t)G << 8) | (uint32_t)B;
    }
}

void PortPpuSetResolution(int w, int h) {
    if (w > PORT_MAX_W)
        w = PORT_MAX_W;
    if (h > PORT_MAX_H)
        h = PORT_MAX_H;
    if (w < GBA_SCREEN_W)
        w = GBA_SCREEN_W;
    if (h < GBA_SCREEN_H)
        h = GBA_SCREEN_H;
    gPortScreen.width = w;
    gPortScreen.height = h;
    gPortScreen.originX = (w - GBA_SCREEN_W) / 2;
    gPortScreen.originY = (h - GBA_SCREEN_H) / 2;
    gPortViewLeft = -gPortScreen.originX;
    gPortViewTop = -gPortScreen.originY;
    gPortViewRight = w - gPortScreen.originX;
    gPortViewBottom = h - gPortScreen.originY;
    if (gPortFrame)
        PortCanvasAlloc();
}

/* Development aid (KHCOM_OAMDUMP): log the sprites of the current frame. */
void PortPpuDumpOam(void) {
    int i;

    for (i = 0; i < OamCount(); i++) {
        uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1), a2 = OamAttr(i, 2);
        if ((a0 & 0x300) == 0x200)
            continue;
        PortLog("oam %3d ext(%4d,%4d) raw(%3d,%3d) shape %d size %d prio %d pal %2d tile %4d mode %d hud %d ax %d ay %d "
                "text %d '%c' style %d", i, sOamExt[i].x, sOamExt[i].y, a1 & 0x1FF, a0 & 0xFF, a0 >> 14, a1 >> 14,
                (a2 >> 10) & 3, a2 >> 12, a2 & 0x3FF, (a0 >> 10) & 3, sOamTag[i].hud, sOamTag[i].ax, sOamTag[i].ay,
                sOamTag[i].text, sOamTag[i].text > 0x20 && sOamTag[i].text < 0x7F ? sOamTag[i].text : '.', sOamTag[i].style);
    }
}

void PortOamSetPosition(int index, int x, int y) {
    if (index >= 0 && index < PORT_OAM_CAPACITY) {
        sOamExt[index].x = (int16_t)x;
        sOamExt[index].y = (int16_t)y;
    }
}

void PortLatchBgMaps(const BgEntry* entries) {
    int b;

    for (b = 0; b < 4; b++) {
        BgLatch* l = &sBgLatch[b];
        l->map = entries[b].map;
        l->width = entries[b].width;
        l->height = entries[b].height;
        /* the camera is 16 bits wide and may stand a pixel before its map (075 opens at -1) */
        l->x = (int16_t)entries[b].x;
        l->y = (int16_t)entries[b].y;
        l->hofs = IO16(0x10 + b * 4) & 0x1FF;
        l->vofs = IO16(0x12 + b * 4) & 0x1FF;
        sBgShiftLatched[b] = sBgShift[b];
        sBgWorldLatched[b] = sBgWorld[b];
        sBgWorldLatched[b].hofs = l->hofs;
        sBgWorldLatched[b].vofs = l->vofs;
        sBgDockedLatched[b] = sBgDocked[b];
        sBgIsoLatched[b] = sBgIso[b];
    }
}

void PortSetBattleArenaBands(int left, int right, int leftStart, int leftWidth,
                             int rightStart, int rightWidth) {
    if (left < 0 || right > 1024 || left >= right || leftWidth <= 0 || rightWidth <= 0 ||
        leftStart < left || leftStart + leftWidth > right ||
        rightStart < left || rightStart + rightWidth > right) {
        memset(sArenaBands, 0, sizeof(sArenaBands));
        return;
    }
    sArenaBands[0] = left; sArenaBands[1] = right;
    sArenaBands[2] = leftStart; sArenaBands[3] = leftWidth;
    sArenaBands[4] = rightStart; sArenaBands[5] = rightWidth;
}

static int ArenaBandPixel(int distance, int start, int width, int right) {
    int phase = distance % (width * 2);
    if (phase >= width) phase = width * 2 - 1 - phase;
    return start + (right ? width - 1 - phase : phase);
}

/* Battle: the card hand sits partly below the GBA screen; the sprites are
   whole, so the bottom HUD can be lifted to show more of them. */
/* Only the legal sum1..27 sources used by both cardbattle_2 callers.
 * Keep the native counter untouched unless that side's imported gauge is
 * actually drawing this frame. Card artwork and value digits are unrelated. */
static int HudStockValueY(const void* source, int y, int opponent) {
    uintptr_t value = (uintptr_t)source, first = (uintptr_t)gStockValueTiles;
    int top;
    if (!source || value < first || value - first >= 27u * 128u || (value - first) % 128u)
        return y;
    top = PortHdStockValueTop(opponent);
    return y < top ? top : y;
}

static int HudRaise(void) {
    int r = gPortConfig.cardHudRaise;

    return !sBattleView || r < 0 ? 0 : (r > 16 ? 16 : r);
}

void PortSetBattleView(int on) {
    sBattleView = on;
    if (!on)
        PortMarluxiaField(0);
    memset(sBgClip, 0, sizeof(sBgClip));
    memset(sArenaBands, 0, sizeof(sArenaBands));
}

/* Screen entry of the world map at world pixel (wx, wy); -1 outside it. */
/*
 * Event scenes are isometric: the floor and walls repeat along the 2:1
 * diagonal, two tiles across for one tile down. Past the map's edge, the tile
 * at (tx, ty) is the one reached by stepping inward along that diagonal, with
 * the direction per edge chosen by how often the map repeats itself along
 * each one. One-off tiles (stains, props) are skipped by stepping further, so
 * only repeating scenery is continued. Original tiles only, no new pixels.
 */
#define ISO_COMMON 6
/* one table per background: two iso layers with different maps used to share one, and every lookup of one threw
   the other's away (a 4096-tile recount per pixel: event 004 ran under 5 fps at x1). Filled by IsoPrime before the
   outer rows are split between cores, read-only while they draw. */
#define ISO_MEMO_MARGIN 256 /* tiles around the map whose walk is remembered (2048 px: any canvas) */
typedef struct {
    void* const* map;
    int width, height, ok;
    int leftDy, rightDy, topDx, bottomDx;
    uint16_t freq[65536];
    /* per tile around the map: the map tile its walk ends on, as y << 16 | x, plus 1; 0 not walked yet, -1 none.
       The coordinate, not the entry: the map is read live, so animated tiles keep moving. Cores may store the same
       value at once (aligned 32-bit stores). */
    int32_t* memo;
    int memoW, memoH;
} IsoTable;
static IsoTable sIsoTables[4];

static int MapTile(const BgLatch* l, int tx, int ty) {
    const uint16_t* block = (const uint16_t*)l->map[(ty >> 5) * l->width + (tx >> 5)];
    if (!PORT_GBA_MAP_MEMORY(block))
        return -1;
    return block[(ty & 31) * 32 + (tx & 31)];
}

/* Scene recipes match the whole map in tile row order. Check the block
   address once per block; invalid blocks still contribute the MapTile sentinel. */
static uint32_t HashWorldMap(const BgLatch* l) {
    uint32_t hash = 2166136261u;
    for (int by = 0; by < l->height; by++) {
        const uint16_t* blocks[4];
        for (int bx = 0; bx < l->width; bx++) {
            const uint16_t* block = (const uint16_t*)l->map[by * l->width + bx];
            blocks[bx] = PORT_GBA_MAP_MEMORY(block) ? block : NULL;
        }
        for (int y = 0; y < 32; y++) {
            for (int bx = 0; bx < l->width; bx++) {
                const uint16_t* block = blocks[bx];
                if (block) {
                    const uint16_t* row = block + y * 32;
                    for (int x = 0; x < 32; x++)
                        hash = (hash ^ row[x]) * 16777619u;
                } else {
                    for (int x = 0; x < 32; x++)
                        hash = (hash ^ UINT32_MAX) * 16777619u;
                }
            }
        }
    }
    return hash;
}

/* Matches between each tile near an edge and its diagonal neighbour inward. */
static int IsoScore(const BgLatch* l, int x0, int x1, int y0, int y1, int dx, int dy) {
    int W = l->width * 32, H = l->height * 32, x, y, score = 0;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) {
            int nx = x + dx, ny = y + dy;
            if (nx >= 0 && ny >= 0 && nx < W && ny < H && MapTile(l, x, y) == MapTile(l, nx, ny))
                score++;
        }
    return score;
}

static IsoTable* IsoPrepare(const BgLatch* l) {
    IsoTable* t = &sIsoTables[(l - sBgLatch) & 3];
    int W = l->width * 32, H = l->height * 32, x, y;
    if (t->map == l->map && t->width == l->width && t->height == l->height)
        return t->ok ? t : NULL;
    t->map = l->map;
    t->width = l->width;
    t->height = l->height;
    t->ok = 0;
    if (W < 8 || H < 8)
        return NULL;
    t->memoW = W + 2 * ISO_MEMO_MARGIN;
    t->memoH = H + 2 * ISO_MEMO_MARGIN;
    free(t->memo);
    t->memo = (int32_t*)calloc((size_t)t->memoW * t->memoH, sizeof(int32_t));
    memset(t->freq, 0, sizeof(t->freq));
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            int e = MapTile(l, x, y);
            if (e < 0)
                return NULL;
            if (t->freq[e] < 0xFFFF)
                t->freq[e]++;
        }
    t->leftDy = IsoScore(l, 0, 8, 0, H, 2, -1) >= IsoScore(l, 0, 8, 0, H, 2, 1) ? -1 : 1;
    t->rightDy = IsoScore(l, W - 8, W, 0, H, -2, -1) >= IsoScore(l, W - 8, W, 0, H, -2, 1) ? -1 : 1;
    t->topDx = IsoScore(l, 0, W, 0, 4, 2, 1) >= IsoScore(l, 0, W, 0, 4, -2, 1) ? 2 : -2;
    t->bottomDx = IsoScore(l, 0, W, H - 4, H, 2, -1) >= IsoScore(l, 0, W, H - 4, H, -2, -1) ? 2 : -2;
    t->ok = 1;
    return t;
}

/* every iso layer's table, before the cores read them */
static void IsoPrime(void) {
    int b;
    for (b = 0; b < 4; b++)
        if (sBgIsoLatched[b] && sBgLatch[b].map != NULL && sBgLatch[b].width > 0 && sBgLatch[b].height > 0)
            (void)IsoPrepare(&sBgLatch[b]);
}

static int IsoEntry(const BgLatch* l, int tx, int ty) {
    int W = l->width * 32, H = l->height * 32, dx = 0, dy = 0, i, e;
    const IsoTable* t = IsoPrepare(l);
    int32_t* memo = NULL;
    if (!t)
        return -1;
    if (t->memo && tx >= -ISO_MEMO_MARGIN && ty >= -ISO_MEMO_MARGIN && tx < W + ISO_MEMO_MARGIN &&
        ty < H + ISO_MEMO_MARGIN) {
        int32_t m;
        memo = &t->memo[(ty + ISO_MEMO_MARGIN) * t->memoW + tx + ISO_MEMO_MARGIN];
        m = *memo;
        if (m < 0)
            return -1;
        if (m > 0)
            return MapTile(l, (m - 1) & 0xFFFF, (m - 1) >> 16);
    }
    /* Walk inward: across a side edge along that edge's diagonal, across the
       top or bottom along theirs (both inward at a corner). */
    for (i = 0; i < 4096; i++) {
        int outX = tx < 0 || tx >= W, outY = ty < 0 || ty >= H;
        if (!outX && !outY)
            break;
        if (outX) {
            dx = tx < 0 ? 2 : -2;
            dy = outY ? (ty < 0 ? 1 : -1) : (tx < 0 ? t->leftDy : t->rightDy);
        } else {
            dy = ty < 0 ? 1 : -1;
            dx = ty < 0 ? t->topDx : t->bottomDx;
        }
        tx += dx;
        ty += dy;
    }
    if (tx < 0 || ty < 0 || tx >= W || ty >= H) {
        if (memo)
            *memo = -1;
        return -1;
    }
    e = MapTile(l, tx, ty);
    while (e >= 0 && t->freq[e] < ISO_COMMON && i++ < 4096) {
        int nx = tx + dx, ny = ty + dy;
        if (nx < 0 || ny < 0 || nx >= W || ny >= H)
            break;
        tx = nx;
        ty = ny;
        e = MapTile(l, tx, ty);
    }
    if (memo && e >= 0)
        *memo = (ty << 16 | tx) + 1;
    return e;
}

/* Parasite Cage's wall: pillars every 12 tiles, but the map's two halves are out of step and a pillar is cut at
   x 256. The camera stays in 256-312, so the cartridge never showed it; the wide view's left margin did. Outside the
   right half the wall goes on from it. Found by the map itself: the stage shown twice, one above the other, with
   those rows (3-17) repeating every 12 tiles in both halves. */
#define PILLAR_PERIOD 96
static uint8_t sPillarWall[4];

static int PillarWall(const BgLatch* l) {
    const uint16_t* side[2];
    int x, y;
    if (!sBattleView || !l->valid || !l->map || l->width != 2 || l->height != 3 || l->map[0] != l->map[2] ||
        l->map[1] != l->map[3] || l->map[4] != l->map[5] || l->map[0] == l->map[1])
        return 0;
    side[0] = (const uint16_t*)l->map[0];
    side[1] = (const uint16_t*)l->map[1];
    if (!PORT_GBA_MAP_MEMORY(side[0]) || !PORT_GBA_MAP_MEMORY(side[1]))
        return 0;
    for (y = 3; y < 18; y++)
        for (x = 0; x < 12; x++)
            if (side[0][y * 32 + x] != side[0][y * 32 + x + 12] || side[1][y * 32 + 8 + x] != side[1][y * 32 + 20 + x])
                return 0;
    return 1;
}

static int WorldEntry(const BgLatch* l, int wx, int wy) {
    const uint16_t* block;
    if (sSinglePanelBg >= 0 && l == &sBgLatch[sSinglePanelBg] &&
        (wx < 0 || wy < 0 || wx >= 256 || wy >= 256)) return -1;

    if ((wx < 256 || wx >= 512) && sPillarWall[l - sBgLatch] && (wy & 255) >= 24 && (wy & 255) < 144)
        wx = wx < 256 ? 256 + PILLAR_PERIOD - 1 - (255 - wx) % PILLAR_PERIOD
                    : 512 - PILLAR_PERIOD + (wx - 512) % PILLAR_PERIOD;

    /* battle stages continue sideways instead of ending in the void; so does Jafar's room in the scene before the
       fight (113): it lies across its map's right edge, and from there on it was a black box */
    if ((sBattleView || sJafarFight) && l->width > 0 && (wx < 0 || wx >= l->width * 256))
        wx = ((wx % (l->width * 256)) + l->width * 256) % (l->width * 256);

    if (l->map != NULL && sBgIsoLatched[l - sBgLatch] && !sBattleView && l->width > 0 && l->height > 0 &&
        (wx < 0 || wy < 0 || wx >= l->width * 256 || wy >= l->height * 256))
        return IsoEntry(l, wx >> 3, wy >> 3);
    if (l->map == NULL || wx < 0 || wy < 0 || wx >= l->width * 256 || wy >= l->height * 256)
        return -1;
    block = (const uint16_t*)l->map[(wy >> 8) * l->width + (wx >> 8)];
    /* Blocks live in work RAM or the ROM; anything else is not a world map. Jafar's room and genie keep a block in
       a work RAM buffer, a native global in the PC build (without it his fight had no wide view) */
    if (!PORT_GBA_MAP_MEMORY(block) && !(PortJafarWide() && PortJafarMapBuffer(block)))
        return -1;
    return block[((wy & 255) >> 3) * 32 + ((wx & 255) >> 3)];
}

/* Accepted per-layer source recipes. Called only for the extra viewport
 * pixels; native drawing/validation always uses the original map entries.
 * A declared 64x64 map can have only one occupied 32x32 block (scene 074),
 * so apply profiles before testing declared map bounds. */
static int ExtendedWorldEntry(const BgLatch* l, int wx, int wy) {
    int bg = (int)(l - sBgLatch), tx = wx >> 3, ty = wy >> 3, supported = 0, ok = 0;
    if (sCanvas[bg]) { /* extra tiles are drawn by CanvasPixel before this is asked */
        int cell = PortCanvasCell(sCanvas[bg], tx, ty), kind = cell < 0 ? CANVAS_EMPTY : sCanvas[bg]->kind[cell];
        if (kind == CANVAS_TILE) return sCanvas[bg]->cells[cell];
        if (kind == CANVAS_MAP && tx >= 0 && ty >= 0 && tx < l->width * 32 && ty < l->height * 32)
            return MapTile(l, tx, ty);
        return -1;
    }
    if (sPreliminarRecipe[bg]) {
        ok = PortPreliminarTileSourceForPreview(sPreliminarRecipe[bg], &tx, &ty, sPreviewScene097Trees);
        return ok ? MapTile(l, tx, ty) : -1;
    }
    if (sDarksideLayer[bg]) {
        ok = PortDarksideTileSource(sDarksideLayer[bg], &tx, &ty, (l->x + GBA_SCREEN_W / 2) >> 3,
                                    (l->y + GBA_SCREEN_H / 2) >> 3);
        return ok ? MapTile(l, tx, ty) : -1;
    }
    if (sAgrabah109Layer[bg]) {
        ok = PortAgrabah109TileSource(sAgrabah109Layer[bg], &tx, &ty);
        return ok ? MapTile(l, tx, ty) : -1;
    }
    if (sAgrabahLayer[bg]) {
        ok = PortAgrabahTileSource(sAgrabahLayer[bg], &tx, &ty, 1);
        return ok ? MapTile(l, tx, ty) : -1;
    }
    if (!sBattleView && l->map && sUseSceneProfiles) {
        if (sEventBackdropProfile == 57 && (bg == 2 || bg == 3)) {
            supported = 1;
            ok = PortScene057TileSource(bg, &tx, &ty);
        } else if (sEventBackdropProfile == 61 && (bg == 2 || bg == 3)) {
            supported = 1;
            ok = PortScene061TileSource(bg, l->width * 32, l->height * 32, &tx, &ty);
        } else if (sEventBackdropProfile == 74 && bg >= 1 && bg <= 3) {
            supported = 1;
            ok = PortScene074TileSource(bg, &tx, &ty);
        }
    }
    if (supported)
        return ok && tx >= 0 && ty >= 0 && tx < l->width * 32 && ty < l->height * 32 ? MapTile(l, tx, ty) : -1;
    return WorldEntry(l, wx, wy);
}

/* One pixel of a canvas' extra tile; 0 where the cell is not one. */
static int CanvasPixel(int bg, const uint8_t* chars, int wx, int wy, uint16_t* color) {
    const PortCanvasView* v = sCanvas[bg];
    int cell = PortCanvasCell(v, wx >> 3, wy >> 3), kind = cell < 0 ? CANVAS_EMPTY : v->kind[cell], c;
    uint32_t p;
    if (kind == CANVAS_TILE || kind >= CANVAS_EMPTY) return 0;
    p = v->extra[(kind - 1) * 64 + (wy & 7) * 8 + (wx & 7)];
    if (p & CANVAS_INK) c = p & 255;
    else if (p & CANVAS_REF) {
        unsigned off = ((p >> 6) & 1023) * 32 + ((p & 63) >> 1);
        c = chars + off < VRAM8 + 0x10000 ? (chars[off] >> ((p & 1) * 4)) & 15 : 0;
        if (c) c += ((p >> 16) & 15) * 16;
    } else c = 0;
    *color = c & 15 ? PLTT16[c] & 0x7FFF : TRANSPARENT;
    return 1;
}

/* Only a completely uniform, opaque corner tile is safe exterior padding.
 * Carry its palette colour beyond the map without stretching scenery or UI. */
static uint16_t WorldPadding(int bg, const BgLatch* l) {
    int corner, bpp8 = (IO16(8 + bg * 2) & 0x80) != 0;
    unsigned base = ((IO16(8 + bg * 2) >> 2) & 3) * 0x4000;
    if (sCanvas[bg]) return bg == 3 && sOffMapColor > 0 ? PLTT16[sOffMapColor] & 0x7FFF : TRANSPARENT;
    if (sDarksideLayer[bg] == 2) return TRANSPARENT; /* one Darkside: nothing beside his frame */
    if (!l->valid || sBgDockedLatched[bg] || sScreenBg[bg] ||
        (sPreliminarRecipe[bg] && bg!=3)) return TRANSPARENT;
    /* With the floor continued past the map, the layers above it end there. */
    if (!sBgIsoLatched[bg] && (sBgIsoLatched[0] | sBgIsoLatched[1] | sBgIsoLatched[2] | sBgIsoLatched[3]))
        return TRANSPARENT;
    for (corner = 0; corner < 4; corner++) {
        int entry = WorldEntry(l, (corner & 1) ? l->width * 256 - 1 : 0,
                                  (corner & 2) ? l->height * 256 - 1 : 0);
        unsigned off; int ci, i, bytes = bpp8 ? 64 : 32;
        const uint8_t* tile;
        if (entry < 0) continue;
        off = base + (entry & 1023) * bytes;
        if (off + bytes > 0x10000) continue;
        tile = VRAM8 + off; ci = bpp8 ? tile[0] : tile[0] & 15;
        if (!ci || (!bpp8 && tile[0] != ci * 17)) continue;
        for (i = 1; i < bytes && tile[i] == tile[0]; i++) {}
        if (i == bytes) return PLTT16[(bpp8 ? 0 : (entry >> 12) * 16) + ci] & 0x7FFF;
    }
    return TRANSPARENT;
}

static void FindTiledBackdrop(int bg) {
    const BgLatch* l;
    signed char opacity[1024];
    int x, y, count = 0, left, top, right = 0, bottom = 0;
    int bpp8, bytes;
    unsigned base;
    sTiledBackdropBg = -1;
    if (bg < 0 || bg > 3 || sSinglePanelBg >= 0 || sBattleView || sOverlay ||
        sScreenBg[bg] || sBgDockedLatched[bg] || sCanvas[bg] || sWorldPadding[bg] != TRANSPARENT) return;
    l = &sBgLatch[bg];
    if (!l->valid || l->width > 4 || l->height > 4) return;
    left = l->width * 32; top = l->height * 32;
    bpp8 = (IO16(8 + bg * 2) & 0x80) != 0; bytes = bpp8 ? 64 : 32;
    base = ((IO16(8 + bg * 2) >> 2) & 3) * 0x4000;
    memset(opacity, -1, sizeof(opacity));
    for (y = 0; y < l->height * 32; y++) for (x = 0; x < l->width * 32; x++) {
        int entry = WorldEntry(l, x * 8, y * 8), tile, kind, i;
        const uint8_t* pixels;
        int zero = 0, solid = 0;
        if (entry < 0) return;
        tile = entry & 1023; kind = opacity[tile];
        if (kind < 0) {
            if (base + tile * bytes + bytes > 0x10000) return;
            pixels = VRAM8 + base + tile * bytes;
            for (i = 0; i < bytes; i++) {
                zero += bpp8 ? pixels[i] == 0 : ((pixels[i] & 15) == 0) + ((pixels[i] >> 4) == 0);
                solid += bpp8 ? pixels[i] != 0 : ((pixels[i] & 15) != 0) + ((pixels[i] >> 4) != 0);
            }
            kind = zero ? (solid ? 2 : 0) : 1; opacity[tile] = kind;
        }
        if (kind == 2) return; /* Never extend silhouettes or scenery edges. */
        if (kind == 1) {
            count++; if (x < left) left = x; if (y < top) top = y;
            if (x + 1 > right) right = x + 1; if (y + 1 > bottom) bottom = y + 1;
        }
    }
    if (right - left < 30 || bottom - top < 20 ||
        count != (right - left) * (bottom - top) || count == l->width * l->height * 1024) return;
    sTiledBackdropBg = bg;
    sTiledBackdropBounds[0] = left * 8; sTiledBackdropBounds[1] = top * 8;
    sTiledBackdropBounds[2] = right * 8; sTiledBackdropBounds[3] = bottom * 8;
}

/* Repeat whole native tile bands, with reflected phase at the seam. Only
 * added view pixels use this; the original 240x160 picture is never changed. */
static void TiledBackdropCoordinates(int bg, int* wx, int* wy) {
    if (bg == sTiledBackdropBg) {
        int left = sTiledBackdropBounds[0], top = sTiledBackdropBounds[1];
        int right = sTiledBackdropBounds[2], bottom = sTiledBackdropBounds[3];
        if (*wx < left) *wx = ArenaBandPixel(left - 1 - *wx, left, 64, 0);
        else if (*wx >= right) *wx = ArenaBandPixel(*wx - right, right - 64, 64, 1);
        if (*wy < top) *wy = ArenaBandPixel(top - 1 - *wy, top, 32, 0);
        else if (*wy >= bottom) *wy = ArenaBandPixel(*wy - bottom, bottom - 32, 32, 1);
    }
}

/* Scene 102's BG3 is an isometric floor/water silhouette, not a rectangle.
 * Fill only its transparent added-view pixels from plain floor or water
 * tiles, leaving the original composition and its diagonal trim untouched. */
static uint16_t Preliminar102Underlay(const uint8_t* chars, int bpp8, int wx, int wy) {
    /* The raised path (lighter, between the ledges at 2y-x=-4 and 304), the
     * darker floor on both sides and the sea go on along their diagonal (user
     * 24/10): each pixel slides along 2y-x, two tiles at a time, into a
     * clean strip of the map, the path's back from columns 32..33, its front
     * from columns 12..13. The back ledge curves away up-left at the map's
     * top (along 2x-y=224..287): it goes on that way from row 4, and left of
     * it the path is open. Past the second step below the path (2y-x=400)
     * the floor is one plain colour (columns 0..1, row 29). */
    int d = 2 * wy - wx, k = 2 * wx - wy, x0 = d < 150 ? 256 : 96, n = wx - x0;
    int sx, sy, entry, px, py, ci, pal, tile;
    /* The original corner changes direction before joining the diagonal
       wall. Keep its opaque authored pixels even in the extra viewport;
       replacing them with the straight donor strip cuts a notch at y=32. */
    if (wx >= 112 && wy >= 32 && wx < 192 && wy < 80) {
        entry = MapTile(&sBgLatch[3], wx >> 3, wy >> 3);
        if (entry >= 0) {
            px = entry & 0x400 ? 7 - (wx & 7) : wx & 7;
            py = entry & 0x800 ? 7 - (wy & 7) : wy & 7;
            tile = entry & 0x3FF;
            ci = bpp8 ? chars[tile * 64 + py * 8 + px] :
                 (chars[tile * 32 + py * 4 + (px >> 1)] >> ((px & 1) * 4)) & 15;
            if (ci) return PLTT16[(bpp8 ? 0 : (entry >> 12) * 16) + ci] & 0x7FFF;
        }
    }
    n = n >= 0 ? n / 16 : -((-n + 15) / 16);
    if (wy < 32 && k >= 224 && k < 288) {
        n = (32 - wy + 15) / 16;
        wx += 8 * n; wy += 16 * n;
    } else if (d >= 416) {
        wx &= 15; wy = 232 + (wy & 7);
    } else {
        wx -= 16 * n; wy -= 8 * n;
        if (d < 56 && k < 224) wy += 16 * ((56 - d + 31) / 32);   /* the open path */
        else if (d < -152) wy += 16 * ((-152 - d + 31) / 32);    /* the open sea */
    }
    sx = wx >> 3; sy = wy >> 3;
    entry = MapTile(&sBgLatch[3], sx, sy);
    px = wx & 7; py = wy & 7;
    if (entry < 0) return PLTT16[0] & 0x7FFF;
    tile = entry & 0x3FF;
    if (entry & 0x400) px = 7 - px;
    if (entry & 0x800) py = 7 - py;
    if (bpp8) {
        ci = chars[tile * 64 + py * 8 + px];
        return PLTT16[ci] & 0x7FFF;
    }
    ci = (chars[tile * 32 + py * 4 + (px >> 1)] >> ((px & 1) * 4)) & 15;
    pal = (entry >> 12) * 16;
    return PLTT16[pal + ci] & 0x7FFF;
}

static uint16_t Preliminar102ViewUnderlay(int gx, int gy) {
    const BgLatch* l = &sBgLatch[3];
    uint16_t cnt = IO16(0x0E);
    int hofs = IO16(0x1C) & 0x1FF, vofs = IO16(0x1E) & 0x1FF;
    int wx = l->x + gx + (hofs - l->hofs), wy = l->y + gy + (vofs - l->vofs);
    const uint8_t* chars = VRAM8 + ((cnt >> 2) & 3) * 0x4000;
    TiledBackdropCoordinates(3, &wx, &wy);
    return Preliminar102Underlay(chars, (cnt >> 7) & 1, wx, wy);
}

static int VramEntry(int bg, int gx, int gy) {
    uint16_t cnt = IO16(0x08 + bg * 2);
    const uint16_t* screen = (const uint16_t*)(VRAM8 + ((cnt >> 8) & 31) * 0x800);
    int size = cnt >> 14;
    int px = (gx + (IO16(0x10 + bg * 4) & 0x1FF)) & ((size & 1) ? 511 : 255);
    int py = (gy + (IO16(0x12 + bg * 4) & 0x1FF)) & ((size & 2) ? 511 : 255);
    int tx = px >> 3, ty = py >> 3, block = 0;

    if (tx >= 32)
        block += 1;
    if (ty >= 32)
        block += (size == 3) ? 2 : 1;
    return screen[block * 0x400 + (ty & 31) * 32 + (tx & 31)];
}

static const char* FrameEnv(const char* name);

static int sActorSceneKey; /* below */

/* A map-block BG can be extended when what VRAM shows is the world map. */
static int ValidateBgLatch(int bg, uint16_t dispcnt) {
    static const int xs[3] = { 8, 120, 232 }, ys[3] = { 8, 80, 152 };
    BgLatch* l = &sBgLatch[bg];
    int mode = dispcnt & 7, i, j, match = 0, outsideBlank;

    if (!(dispcnt & (0x100 << bg)) || l->map == NULL || l->width == 0 || l->height == 0)
        return 0;
    /* Darkside's body stands at the bottom of his map: below it VRAM holds the blank tile */
    outsideBlank = PortDarksideLayer((const void* const*)l->map) == 2;
    /* the Parasite Cage's room as a scene (77, 78): the camera stands across its map's right edge, where VRAM wraps */
    const int pastEdge = bg == 0 && l->width == 2 && l->height == 3 && !sBattleView && sActorSceneKey >= 0 &&
                         (SceneNumber(sActorSceneKey) == 77 || SceneNumber(sActorSceneKey) == 78);
    /* Message window layers are screen UI, never part of the world. */
    for (i = 0; i < 4; i++)
        if ((const void*)l->map == gMsgwinMapBlocks[i])
            return 0;
    if (mode > 1 || (mode == 1 && bg == 2))
        return 0;
    /* These exact maps are authored world layers. Their mutable pillar/body
       buffer can already contain the next pose while VRAM shows the previous
       one until the pending redraw. A nine-tile equality probe must not make
       the entire extended room vanish for that frame. */
    if (PortJafarWide() && l->width == 2 && l->height == 2 &&
        PortJafarLayer((const void* const*)l->map))
        return 1;
    /* Maleficent's dragon, the same: while her hall is on screen her layer is known by its maps, or her back and tail
       came and went with her poses. */
    if (PortArenasApproved() && l->width == 2 && l->height == 2 &&
        PortMaleficentDragonLayer((const void* const*)l->map))
        for (i = 0; i < 4; i++)
            if (i != bg && (dispcnt & (0x100 << i)) && sBgLatch[i].map && sBgLatch[i].width == 2 &&
                sBgLatch[i].height == 2 && PortMaleficentLayer((const void* const*)sBgLatch[i].map))
                return 1;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            int we = WorldEntry(l, l->x + xs[i], l->y + ys[j]), ve = VramEntry(bg, xs[i], ys[j]);
            if (we >= 0 ? we == ve : pastEdge || (outsideBlank && (ve & 1023) == 0))
                match++;
        }
    }
    /* 056: a wave moves the picture's lines, and with them the place the nine tiles are looked for */
    if (match < 7 && bg == 3 && l->valid && !sBattleView && sActorSceneKey >= 0 && SceneNumber(sActorSceneKey) == 56) return 1;
    if (match < 7 && FrameEnv("KHCOM_PPULOG"))
        PortLog("ppu: bg%d latch refused %d/9 at %d,%d of %dx%d blocks", bg, match, l->x, l->y, l->width, l->height);
    return match >= 7;
}

/* Same check for a game-provided world (cell rooms). */
static int ValidateBgWorld(int bg, uint16_t dispcnt) {
    static const int xs[3] = { 8, 120, 232 }, ys[3] = { 8, 80, 152 };
    BgWorld* w = &sBgWorldLatched[bg];
    int mode = dispcnt & 7, i, j, match = 0;

    if (!(dispcnt & (0x100 << bg)) || w->fn == NULL || mode > 1 || (mode == 1 && bg == 2))
        return 0;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            if (w->fn(bg, (w->x + xs[i]) >> 3, (w->y + ys[j]) >> 3) == VramEntry(bg, xs[i], ys[j]))
                match++;
    return match >= 7;
}

/* Extend the missing arcs from the panel's own edge samples. Work in
   palette-index space, preserving each native 4x4 dither phase. No image
   filtering or generated RGB shades: palette animation/fades remain exact. */
static int SinglePanelIndex(const BgLatch* l, uint16_t cnt, int x, int y) {
    int entry = WorldEntry(l, x, y), xx, yy, off, value;
    if (entry < 0) return -1;
    xx = (entry & 1024) ? 7 - (x & 7) : x & 7;
    yy = (entry & 2048) ? 7 - (y & 7) : y & 7;
    off = ((cnt >> 2) & 3) * 0x4000 + (entry & 1023) * 32 + yy * 4 + xx / 2;
    if (off >= 0x10000) return -1;
    value = (VRAM8[off] >> ((xx & 1) * 4)) & 15;
    return (entry >> 12) * 16 + value;
}

static int Preliminar120EngravingPixel(uint16_t cnt, int x, int y, uint16_t* color) {
    int entry = PortScene120EngravingEntry(x,y), off, value;
    if (entry < 0 || (cnt & 128)) return 0; /* this native bank is4bpp */
    off = ((cnt >> 2) & 3) * 0x4000 + (entry & 1023) * 32 + (y & 7) * 4 + ((x & 7) >> 1);
    if (off >= 0x10000) return 0;
    value = (VRAM8[off] >> ((x & 1) * 4)) & 15;
    *color = PortScene120EngravingInk(value) ? PLTT16[(entry >> 12) * 16 + value] & 0x7FFF : TRANSPARENT;
    return 1;
}

/* Reconstruct one complete, original fir from its overlapping occurrences.
 * Work in palette indices, then keep the component attached to its tip.
 * No raster art is stored in the repository or extra game objects created.
 * The cache is derived from exact live character bytes, so state loads and
 * reused VRAM allocations cannot retain an unrelated tree. Palette remains live. */
static uint8_t sPreliminarFir[88*152], sPreliminarFirChars[0x4000];
static uint8_t sPreliminarFirSeen[88*152];
static uint16_t sPreliminarFirQueue[88*152];
static int sPreliminarFirValid;
static void PreparePreliminarFir(void) {
    const BgLatch* l=&sBgLatch[2];
    uint16_t cnt=IO16(12);
    const uint8_t* chars=VRAM8+((cnt>>2)&3)*0x4000;
    static const int shifts[5][2]={{0,0},{264,8},{-48,56},{280,112},{208,128}};
    int x,y,i,j,head=0,tail=0;
    if (sPreliminarFirValid && !memcmp(chars,sPreliminarFirChars,0x4000)) return;
    memcpy(sPreliminarFirChars,chars,0x4000);
    for (y=0;y<152;y++) for (x=0;x<88;x++) {
        int c[5],best=x+80<116?1:0,bestCount=0;
        for (i=0;i<5;i++) {
            c[i]=SinglePanelIndex(l,cnt,x+80+shifts[i][0],y+224+shifts[i][1]);
            if (c[i]<0 || !(c[i]&15)) c[i]=0;
        }
        for (j=0;j<5;j++) if (c[j]==c[best]) bestCount++;
        for (i=0;i<5;i++) {
            int count=0;
            for (j=0;j<5;j++) if (c[i]==c[j]) count++;
            if (count>bestCount) { best=i; bestCount=count; }
        }
        sPreliminarFir[y*88+x]=(uint8_t)c[best];
    }
    memset(sPreliminarFirSeen,0,sizeof(sPreliminarFirSeen));
    if (sPreliminarFir[43]) { sPreliminarFirQueue[tail++]=43; sPreliminarFirSeen[43]=1; }
    while (head<tail) {
        int pos=sPreliminarFirQueue[head++],xx,yy;
        x=pos%88; y=pos/88;
        for (yy=y-1;yy<=y+1;yy++) for (xx=x-1;xx<=x+1;xx++) {
            int n;
            if (xx<0 || xx>=88 || yy<0 || yy>=152) continue;
            n=yy*88+xx;
            if (!sPreliminarFirSeen[n] && sPreliminarFir[n]) {
                sPreliminarFirSeen[n]=1;
                sPreliminarFirQueue[tail++]=(uint16_t)n;
            }
        }
    }
    for (i=0;i<88*152;i++) if (!sPreliminarFirSeen[i]) sPreliminarFir[i]=0;
    sPreliminarFirValid=1;
}

static int PreliminarFirPixel(int wx,int wy,uint16_t* color) {
    static const int anchors[][2]={{-880,544},{-608,376},{-400,488},{-168,560},
                                  {616,408},{856,496},{1080,384},{1312,560}};
    unsigned i;
    if (!sPreliminarFirValid || (wx>=0 && wx<512) || wy<224 || wy>=560) return 0;
    for (i=0;i<sizeof(anchors)/sizeof(anchors[0]);i++) {
        int x=wx-anchors[i][0]+44, y=wy-anchors[i][1]+152,ci;
        if (x<0 || x>=88 || y<0 || y>=152) continue;
        ci=sPreliminarFir[y*88+x];
        if (ci) { *color=PLTT16[ci]&0x7fff; return 1; }
    }
    return 0;
}
/* This candidate never changes the native viewport. Outside it, preserve
 * authored library pixels except the reviewed flat-green notch, then extend
 * the empty map background.
 * Palette indices remain live for fades; OBJ furniture/actors stay unique. */
typedef struct LibraryPanelRow {
    uint16_t booksControl, floorControl;
    int floorBase, notch;
} LibraryPanelRow;

typedef struct LibrarySample {
    int books, floor;
    bool authored;
} LibrarySample;

enum { LIBRARY_PAIR_WIDTH = 320, LIBRARY_PAIR_MISS = 0xffff };

typedef struct LibraryScanline {
    int worldX, worldY;
    bool prepared;
    uint16_t floor[LIBRARY_PAIR_WIDTH];
} LibraryScanline;

static LibrarySample SampleLibrary(const LibraryPanelRow* row, int x, int y) {
    LibrarySample sample = {-1, -1, false};
    if ((unsigned)x >= 512 || (unsigned)y >= 512)
        return sample;
    sample.floor = SinglePanelIndex(&sBgLatch[3], row->floorControl, x, y);
    sample.books = SinglePanelIndex(&sBgLatch[2], row->booksControl, x, y);
    /* Continue the reviewed baseboard through the flat-green notch. */
    if (PortScene130LibraryRemate(x, y) && sample.books >= 0 &&
        !(sample.books & 15) && sample.floor >= 0 && sample.floor == row->notch)
        return sample;
    sample.authored = (sample.books >= 0 && (sample.books & 15)) ||
        (sample.floor >= 0 && row->floorBase >= 0 &&
         (PLTT16[sample.floor] & 0x7fff) != (PLTT16[row->floorBase] & 0x7fff));
    return sample;
}

static uint16_t Preliminar130Pixel(const LibraryPanelRow* row, int bg, uint16_t cnt, int x, int y) {
    LibrarySample sample = SampleLibrary(row, x, y);
    int index;
    if (sample.authored) {
        index = bg == 2 ? sample.books : sample.floor;
    } else {
        int sx, sy;
        if (PortScene130LibrarySource(x, y, &sx, &sy)) {
            index = SinglePanelIndex(&sBgLatch[bg], cnt, sx, sy);
        } else {
            sample = SampleLibrary(row, sx, sy);
            index = sample.authored ? (bg == 2 ? sample.books : sample.floor)
                                    : SinglePanelIndex(&sBgLatch[bg], cnt, x < 240 ? 64 : 480, 64);
        }
    }
    return index >= 0 && (index & 15) ? PLTT16[index] & 0x7fff : TRANSPARENT;
}

static uint16_t Preliminar130Pair(const LibraryPanelRow* row, int x, int y, uint16_t* floor) {
    LibrarySample sample = SampleLibrary(row, x, y);
    if (!sample.authored) {
        int sx, sy;
        if (PortScene130LibrarySource(x, y, &sx, &sy)) {
            sample.books = SinglePanelIndex(&sBgLatch[2], row->booksControl, sx, sy);
            sample.floor = SinglePanelIndex(&sBgLatch[3], row->floorControl, sx, sy);
        } else {
            sample = SampleLibrary(row, sx, sy);
            if (!sample.authored) {
                const int donor = x < 240 ? 64 : 480;
                sample.books = SinglePanelIndex(&sBgLatch[2], row->booksControl, donor, 64);
                sample.floor = SinglePanelIndex(&sBgLatch[3], row->floorControl, donor, 64);
            }
        }
    }
    *floor = sample.floor >= 0 && (sample.floor & 15) ? PLTT16[sample.floor] & 0x7fff : TRANSPARENT;
    return sample.books >= 0 && (sample.books & 15) ? PLTT16[sample.books] & 0x7fff : TRANSPARENT;
}

static uint16_t SinglePanelColor(const BgLatch* l, uint16_t cnt, int wx, int wy) {
    int edge, inward, distance, a, b, c, slope, shade, bank;
    int white = SinglePanelIndex(l, cnt, 0, 0);
    if (white < 0) return TRANSPARENT;
    if (wy < 0 || wy >= 256 || wx < -64 || wx >= 320 || (cnt & 128))
        return PLTT16[white] & 0x7FFF;
    edge = wx < 0 ? wx & 3 : 252 + (wx & 3);
    inward = wx < 0 ? 16 : -16;
    distance = wx < 0 ? edge - wx : wx - edge;
    a = SinglePanelIndex(l, cnt, edge, wy);
    b = SinglePanelIndex(l, cnt, edge + inward, wy);
    c = SinglePanelIndex(l, cnt, edge + inward * 2, wy);
    if (a < 0 || b < 0 || c < 0 || (a >> 4) != (white >> 4) ||
        (a >> 4) != (b >> 4) || (a >> 4) != (c >> 4)) return PLTT16[white] & 0x7FFF;
    bank = a & ~15;
    /* The native panel's indices run from white (1) to the dark centre (15).
       A non-increasing outward slope prevents reflected/repeated centres. */
    slope = (a - b) * 16;
    if ((a - c) * 8 < slope) slope = (a - c) * 8;
    if (slope >= 0) slope = -16;
    shade = (a & 15) * 256 + slope * distance;
    shade = shade < 256 ? 1 : shade >> 8;
    return PLTT16[bank + shade] & 0x7FFF;
}

/* ---- backgrounds --------------------------------------------------------- */

/* Requested market dressing, rendered as backdrop pixels rather than new
 * game objects/OAM entries. Original props, actors and the GBA stay intact. */
static int Agrabah109DecorPixel(const BgLatch* l, const uint8_t* chars,
                               int wx, int wy, uint16_t* color) {
    static const struct { int x, kind; } stalls[] = {
        {-752, 1}, {-544, 0}, {-304, 1}, {-64, 0},
        {296, 0}, {536, 1}, {760, 0}, {1008, 1}
    };
    static const int pots[] = {-864, -640, -424, -176, 248, 408, 648, 896, 1128};
    int i, dx, dy, sx, sy, entry, ci, diagonal = 2 * wy + wx;
    if ((wx >= 0 && wx < 256 && wy >= 0 && wy < 256) || diagonal < 112 || diagonal > 328)
        return 0;
    for (i = 0; i < (int)(sizeof(stalls) / sizeof(stalls[0])); i++) {
        int kind = stalls[i].kind;
        int anchorY = ((kind ? 262 : 244) - stalls[i].x) / 2;
        const uint8_t* tiles = kind ? gMapGmkAgrabah09Tiles : gMapGmkAgrabah00Tiles;
        dx = wx - (stalls[i].x - 32); dy = wy - (anchorY - 48);
        if (dx < 0 || dx >= 64 || dy < 0 || dy >= 64 || sAgrabah109ShopPal[kind] < 0)
            continue;
        /* Both authored frames are one 64x64, 4bpp, unflipped 1D piece. */
        ci = (tiles[((dy >> 3) * 8 + (dx >> 3)) * 32 + (dy & 7) * 4 + ((dx & 7) >> 1)]
              >> ((dx & 1) * 4)) & 15;
        if (ci) {
            *color = PLTT16[256 + sAgrabah109ShopPal[kind] * 16 + ci] & 0x7FFF;
            return 1;
        }
    }
    for (i = 0; i < (int)(sizeof(pots) / sizeof(pots[0])); i++) {
        dx = pots[i] - 24; dy = -dx / 2;
        sx = wx - dx; sy = wy - dy;
        /* Complete urn-and-bowl group, including its authored ground contact. */
        if (sx < 8 || sx >= 40 || sy < 80 || sy >= 112) continue;
        entry = MapTile(l, sx >> 3, sy >> 3);
        if (entry < 0) continue;
        sx &= 7; sy &= 7;
        if (entry & 0x400) sx = 7 - sx;
        if (entry & 0x800) sy = 7 - sy;
        ci = (chars[(entry & 1023) * 32 + sy * 4 + sx / 2] >> ((sx & 1) * 4)) & 15;
        if (ci) {
            *color = PLTT16[(entry >> 12) * 16 + ci] & 0x7FFF;
            return 1;
        }
    }
    return 0;
}

/* the boss arenas' Preliminar V2 (BATTLE_SCENERY_AUDIT.md): on in the review copy only until approved */
int PortArenasV2(void) {
    static int on = -1;
    if (on < 0)
        on = getenv("KHCOM_ARENAS_V2") && *getenv("KHCOM_ARENAS_V2") == '1';
    return on;
}

/* the approved ones (Atlas: Oogie, Maleficent, Ursula, Marluxia) are on for everyone; KHCOM_ARENAS_V2=0 turns them off */
int PortArenasApproved(void) {
    static int on = -1;
    if (on < 0)
        on = !(getenv("KHCOM_ARENAS_V2") && *getenv("KHCOM_ARENAS_V2") == '0');
    return on;
}

const uint16_t* PortLatinGlyphWidths(void);
#include "port_worldname.inc"

static int sUniformWorldTiles = -1;

/* A tile's registration and source bytes stay stable during one scanline.
   Resolve both recent frame records at most once for adjacent samples. */
static const BgTextTile* MatchBgTextTile(unsigned offset, unsigned* lastOffset,
                                         const BgTextTile** lastMatch) {
    if (offset != *lastOffset) {
        const BgTextTile* tile = BgTextTileAt(offset);
        *lastOffset = offset;
        *lastMatch = tile->code > 0x20 && !memcmp(tile->source, VRAM8 + offset, 32)
                     ? tile : NULL;
    }
    return *lastMatch;
}

/* A discarded spotlight margin row only has to keep the BG text it finds:
   the other tile rows leave nothing behind. */
static PPU_TLS bool sBgGlyphRowsOnly;

static int sTextNeon; /* KHCOM_PPU_TEXT_NEON */

/* Eight pixels of one 4bpp tile row, leftmost screen pixel first. */
static inline void DecodeTile4(uint16_t* out, const uint8_t* row, const uint16_t* colors, int flip) {
#ifdef PORT_NEON
    uint32_t packed;
    memcpy(&packed, row, sizeof(packed));
    if (!packed) {
        vst1q_u16(out, vdupq_n_u16(TRANSPARENT));
        return;
    }
    const uint8x8_t bytes = vreinterpret_u8_u32(vdup_n_u32(packed));
    uint8x8_t index = vzip_u8(vand_u8(bytes, vdup_n_u8(15)), vshr_n_u8(bytes, 4)).val[0];
    if (flip) index = vrev64_u8(index);
    const uint8x16x2_t halves = vld2q_u8((const uint8_t*)colors); /* low bytes, high bytes */
    const uint8x8x2_t low = {{vget_low_u8(halves.val[0]), vget_high_u8(halves.val[0])}};
    const uint8x8x2_t high = {{vget_low_u8(halves.val[1]), vget_high_u8(halves.val[1])}};
    const uint8x8_t clear = vceq_u8(index, vdup_n_u8(0));
    uint8x8x2_t pixels;
    pixels.val[0] = vbic_u8(vtbl2_u8(low, index), clear);
    pixels.val[1] = vbsl_u8(clear, vdup_n_u8(TRANSPARENT >> 8), vand_u8(vtbl2_u8(high, index), vdup_n_u8(0x7F)));
    vst2_u8((uint8_t*)out, pixels);
#else
    for (int i = 0; i < 8; i++) {
        const int x = flip ? 7 - i : i;
        const int c = (row[x >> 1] >> ((x & 1) * 4)) & 15;
        out[i] = c ? colors[c] & 0x7FFF : TRANSPARENT;
    }
#endif
}

static int sBgPlainRows; /* KHCOM_PPU_BG_PLAIN_ROWS */
/* KHCOM_PPU_TEXT_MOSAIC_RUNS (off by default): a card break pixelates every background for 16 frames
   (battle_runtime.c MosaicStartIn), and each pixel of the text layers (Darkside, Parasite Cage, Marluxia) then found
   its map entry and two divisions of its own; a block of the mosaic is one sample, drawn once and repeated. The game
   leaves the layers' mosaic bit on after it, with blocks of one pixel: those rows are plain ones again. */
static int sTextMosaicRuns;

static void BgFill(uint16_t* out, int from, int to, uint16_t color) {
    for (int x = from; x < to; x++) out[x] = color;
}

/* One row of a 4bpp text layer with no mosaic, spotlight or scene replacement: what is invariant along the row is
   resolved once, then whole tile runs are copied. Same pixels and world marks as DrawTextBg's own run paths.
   Returns 0 at registered HD text, which the caller's per-pixel path then draws the whole row for. */
static int DrawTextBgPlain(int bg, int gy, uint16_t cnt, int hofs, int vofs) {
    const uint16_t* const palette = PLTT16;
    uint16_t* const out = sBgLine[bg];
    uint8_t* const inWorld = sInWorld;
    const BgLatch* const l = &sBgLatch[bg];
    const BgWorld* const wd = &sBgWorldLatched[bg];
    const unsigned base = ((cnt >> 2) & 3) * 0x4000;
    const uint16_t* const screen = (const uint16_t*)(VRAM8 + ((cnt >> 8) & 31) * 0x800);
    const int size = cnt >> 14, wmask = (size & 1) ? 511 : 255;
    const int py = (gy + vofs) & ((size & 2) ? 511 : 255), ty = py >> 3, fy = py & 7;
    const int w = gPortScreen.width, origin = gPortScreen.originX;
    const int start = PPU_MIN(PPU_MAX(origin + sLeft, 0), w);
    const int end = PPU_MIN(PPU_MAX(origin + sRight, start), w);
    const int offset = origin + sBgShiftLatched[bg]; /* the canvas column of the picture's gx 0 */
    const bool outside = gy < 0 || gy >= GBA_SCREEN_H;
    const int pictureStart = outside ? end : PPU_MIN(PPU_MAX(offset, start), end);
    const int pictureEnd = outside ? end : PPU_MIN(PPU_MAX(offset + GBA_SCREEN_W, pictureStart), end);
    const bool world = !sScreenBg[bg] && !sBgDockedLatched[bg] && (l->valid || wd->valid);
    unsigned lastTextOffset = UINT32_MAX;
    const BgTextTile* lastTextMatch = NULL;
    BgFill(out, 0, start, TRANSPARENT);
    BgFill(out, end, w, TRANSPARENT);
    /* the picture */
    for (int x = pictureStart, count; x < pictureEnd; x += count) {
        const int px = (x - offset + hofs) & wmask;
        int block = 0;
        if (px >= 256) block += 1;
        if (ty >= 32) block += (size == 3) ? 2 : 1;
        const int entry = screen[block * 0x400 + (ty & 31) * 32 + ((px >> 3) & 31)];
        const unsigned tileOff = base + (entry & 0x3FF) * 32;
        count = PPU_MIN(8 - (px & 7), pictureEnd - x);
        if (tileOff >= 0x10000) {
            BgFill(out, x, x + count, TRANSPARENT);
            continue;
        }
        if (sHdText && !(entry & 0xC00) && MatchBgTextTile(tileOff, &lastTextOffset, &lastTextMatch))
            return 0;
        const uint8_t* row = VRAM8 + tileOff + ((entry & 0x800) ? 7 - fy : fy) * 4;
        const uint16_t* colors = palette + (entry >> 12) * 16;
        if (count == 8) {
            DecodeTile4(out + x, row, colors, entry & 0x400);
        } else {
            for (int i = 0; i < count; i++) {
                const int sx = (entry & 0x400) ? 7 - (px & 7) - i : (px & 7) + i;
                const int c = (row[sx >> 1] >> ((sx & 1) * 4)) & 15;
                out[x + i] = c ? colors[c] & 0x7FFF : TRANSPARENT;
            }
        }
    }
    /* beyond the picture, on both sides (a row outside it: the whole span, as the "left" side) */
    const int sides[2][2] = {{start, pictureStart}, {pictureEnd, end}};
    const int baseX = world ? (l->valid ? l->x + (hofs - l->hofs) : wd->x + (hofs - wd->hofs)) - offset : 0;
    const int wy = world ? (l->valid ? l->y + gy + (vofs - l->vofs) : wd->y + gy + (vofs - wd->vofs)) : 0;
    for (int side = 0; side < 2; side++) {
        const int to = sides[side][1];
        if (!world) {
            BgFill(out, sides[side][0], to, TRANSPARENT);
            continue;
        }
        for (int x = sides[side][0], run; x < to; x += run) {
            const int wx = baseX + x;
            run = PPU_MIN(8 - (wx & 7), to - x);
            const int we = l->valid ? ExtendedWorldEntry(l, wx, wy) : wd->fn(bg, wx >> 3, wy >> 3);
            if (we < 0) {
                BgFill(out, x, x + run, sWorldPadding[bg]);
                continue;
            }
            unsigned off = base + (we & 1023) * 32;
            if (sHdText && off < 0x10000 && sBgTextTiles[off / 32].code > 0x20)
                return 0;
            off += ((we & 0x800) ? 7 - (wy & 7) : wy & 7) * 4;
            if (run == 8)
                memset(inWorld + x, 1, 8); /* one store */
            else
                memset(inWorld + x, 1, run);
            if (off + 4 > 0x10000) {
                BgFill(out, x, x + run, TRANSPARENT);
                continue;
            }
            const uint16_t* colors = palette + (we >> 12) * 16;
            if (run == 8) {
                DecodeTile4(out + x, VRAM8 + off, colors, we & 0x400);
            } else {
                for (int j = 0; j < run; j++) {
                    const int xx = (we & 0x400) ? 7 - (wx & 7) - j : (wx & 7) + j;
                    const int c = (VRAM8[off + (xx >> 1)] >> ((xx & 1) * 4)) & 15;
                    out[x + j] = c ? colors[c] & 0x7FFF : TRANSPARENT;
                }
            }
        }
    }
    return 1;
}

/* Maleficent's flame (events 132 and 154, BG0): the cartridge ends its drawing where its picture did, so above it the
   wide view showed it cut off straight. port_maref_flame.h goes on with it. */
extern const unsigned char gEventBgEffect6Tiles[];
static int sMarefFlame = -1; /* its frame on the screen, or -1 */
static void FindMarefFlame(void) {
    const int event = sActorSceneKey < 0 ? -1 : SceneNumber(sActorSceneKey);
    const uint16_t cnt = IO16(8);
    int f;
    sMarefFlame = -1;
    if (!gPortScreen.wide || (event != 132 && event != 154) || !(IO16(0) & 0x100) || (IO16(0) & 7) > 1 || (cnt & 0x80)) return;
    for (f = 1; f < MAREF_FLAME_FRAMES; f++)
        if (memcmp(VRAM8 + ((cnt >> 2) & 3) * 0x4000, gEventBgEffect6Tiles + f * 0x1000, 0x1000) == 0) sMarefFlame = f;
}
static void DrawMarefFlameTop(int gy) {
    const uint16_t cnt = IO16(8), *map = (const uint16_t*)(VRAM8 + ((cnt >> 8) & 31) * 0x800);
    int left = -IO16(0x10) & 255, vofs = IO16(0x12) & 255, x, row; /* a layer of 256x256: the copy in the picture */
    if (left >= GBA_SCREEN_W) left -= 256;
    if (vofs > 127) vofs -= 256;
    row = gy + vofs;
    if (row < -MAREF_FLAME_H || row >= 128) return;
    for (x = 0; x < MAREF_FLAME_W; x++) {
        const int at = left + x + gPortScreen.originX;
        int c;
        if (row < 0) c = kMarefFlameTop[sMarefFlame - 1][row + MAREF_FLAME_H][x];
        else { /* the camera is lower than its first rows (154) */
            const int entry = map[(row >> 3) * 32 + (x >> 3)];
            const int tx = (entry & 0x400) ? 7 - (x & 7) : x & 7, ty = (entry & 0x800) ? 7 - (row & 7) : row & 7;
            c = VRAM8[((cnt >> 2) & 3) * 0x4000 + (entry & 1023) * 32 + ty * 4 + (tx >> 1)];
            c = (tx & 1) ? c >> 4 : c & 15;
        }
        if (c && at >= 0 && at < gPortScreen.width) sBgLine[0][at] = PLTT16[(map[(x >> 3) + 64] >> 12) * 16 + c] & 0x7FFF;
    }
}

static void DrawTextBg(int bg, int gy, uint16_t dispcnt, LibraryScanline* libraryPair) {
    /* Resolve this row's TLS buffers once; contents remain live. */
    const uint16_t* const dtPalette = PLTT16;
    uint8_t* const dtInWorld = sInWorld;
    uint16_t cnt = IO16(0x08 + bg * 2);
    int hofs = IO16(0x10 + bg * 4) & 0x1FF;
    int vofs = IO16(0x12 + bg * 4) & 0x1FF;
    if (bg == 0 && (gy < 0 || gy >= GBA_SCREEN_H) && PortMarluxiaExtendOn()) PortMarluxiaFieldRow(gy, &hofs, &vofs);
    const uint8_t* chars = VRAM8 + ((cnt >> 2) & 3) * 0x4000;
    const uint16_t* screen = (const uint16_t*)(VRAM8 + ((cnt >> 8) & 31) * 0x800);
    int size = cnt >> 14;
    int wmask = (size & 1) ? 511 : 255;
    int hmask = (size & 2) ? 511 : 255;
    int bpp8 = (cnt >> 7) & 1;
    int mosaic = (cnt >> 6) & 1;
    int mosH = mosaic ? (IO16(0x4C) & 15) + 1 : 1;
    int mosV = mosaic ? ((IO16(0x4C) >> 4) & 15) + 1 : 1;
    uint16_t* out = sBgLine[bg];
    int x, py, ty, fy, outside;
    int w = gPortScreen.width;
    int cachedTx = 0, cachedTy = 0, cachedEntry = -1, cachedValid = 0;
    unsigned lastTextOffset = UINT32_MAX;
    const BgTextTile* lastTextMatch = NULL;
    /* also in the event before the fight (008), where the armour falls and assembles on the same patio */
    int guardPatio = bg == 0 && sBgLatch[bg].valid &&
        PortGuardArmorBackdropMatches((const void* const*)sBgLatch[bg].map) &&
        !sEnvNoGuardPatio; /* isolated before/after harness */
    /* Atlas c6f2bb42ff5143bf98ee674f64065f71 approved this exact
     * Trickmaster backdrop; explicit arenas Off still restores the original. */
    int tmBoard = sBgLatch[bg].valid && PortTrickmasterBackdropMatches((const void* const*)sBgLatch[bg].map) &&
        PortArenasApproved();
    /* Ursula's cave (1) goes on below its floor; her own layer (2) shows one Ursula */
    int ursBx = 0, ursBy = 0;
    int ursLayer = PortArenasApproved() && sBgLatch[bg].valid ?
        PortUrsulaLayer((const void* const*)sBgLatch[bg].map, sBgLatch[bg].width, sBgLatch[bg].height, &ursBx, &ursBy) : 0;
    /* Jafar's room (1) goes on by its periods; the genie's layer (2) shows one genie */
    int jfLayer = PortJafarWide() && sBgLatch[bg].valid ? PortJafarLayer((const void* const*)sBgLatch[bg].map) : 0;
    /* Marluxia's last fight: the field (BG0) wraps beyond the picture as on the hardware, the body (BG1) once */
    int mxField = PortMarluxiaExtendOn() && (bg == 0 || bg == 1);
    /* Atlas aa913fe773c4446eb5412c3115e222c7 approved this exact hall.
     * Pending descendant proposals must not replace it; the explicit Off
     * switch still restores the original backdrop. */
    int oogieHall = PortArenasApproved() && sBgLatch[bg].valid && PortOogieLayer((const void* const*)sBgLatch[bg].map);
    /* Maleficent's hall (1) goes on by its bays; her dragon's layer (2) shows one dragon */
    int mdLayer = 0;
    if (PortArenasApproved() && sBgLatch[bg].valid) {
        int b;
        if (PortMaleficentLayer((const void* const*)sBgLatch[bg].map))
            mdLayer = 1;
        else if (PortMaleficentDragonLayer((const void* const*)sBgLatch[bg].map))
            for (b = 0; b < 4; b++)
                if (b != bg && sBgLatch[b].valid && PortMaleficentLayer((const void* const*)sBgLatch[b].map))
                    mdLayer = 2;
    }

    const bool library = (bg == 2 || bg == 3) && !sCanvas[bg] && sPreliminarRecipe[2] && sPreliminarRecipe[3] &&
        sPreliminarRecipe[2]->v[0] == 130 && sPreliminarRecipe[3]->v[0] == 130;
    LibraryPanelRow libraryRow;
    if (library) {
        libraryRow.booksControl = IO16(12);
        libraryRow.floorControl = IO16(14);
        libraryRow.floorBase = SinglePanelIndex(&sBgLatch[3], libraryRow.floorControl, 0, 0);
        libraryRow.notch = SinglePanelIndex(&sBgLatch[3], libraryRow.floorControl, 32, 280);
    }

    (void)dispcnt;
    const int sourceY = gy;
    if (mosV > 1)
        gy -= ((gy % mosV) + mosV) % mosV;
    bool pairedLibrary = false;
    if (library && libraryPair && mosH == 1) {
        const BgLatch* l = &sBgLatch[bg];
        const int worldX = l->x - gPortScreen.originX - sBgShiftLatched[bg] + hofs - l->hofs;
        const int worldY = l->y + gy + vofs - l->vofs;
        if (bg == 2) {
            const BgLatch* floor = &sBgLatch[3];
            const int floorMosH = (libraryRow.floorControl & 64) ? (IO16(0x4C) & 15) + 1 : 1;
            const int floorMosV = (libraryRow.floorControl & 64) ? ((IO16(0x4C) >> 4) & 15) + 1 : 1;
            const int floorY = sourceY - ((sourceY % floorMosV) + floorMosV) % floorMosV;
            const int floorWorldX = floor->x - gPortScreen.originX - sBgShiftLatched[3] +
                (IO16(0x1C) & 0x1ff) - floor->hofs;
            const int floorWorldY = floor->y + floorY + (IO16(0x1E) & 0x1ff) - floor->vofs;
            if (floorMosH == 1 && worldX == floorWorldX && worldY == floorWorldY) {
                libraryPair->prepared = true;
                libraryPair->worldX = worldX;
                libraryPair->worldY = worldY;
                memset(libraryPair->floor, 0xff, w * sizeof(libraryPair->floor[0]));
                pairedLibrary = true;
            }
        } else {
            pairedLibrary = libraryPair->prepared && libraryPair->worldX == worldX &&
                libraryPair->worldY == worldY;
        }
    }
    py = (gy + vofs) & hmask;
    ty = py >> 3;
    fy = py & 7;
    outside = gy < 0 || gy >= GBA_SCREEN_H;
    if (sSpotlight && bg == 0) {
        /* Extend the authored shade, never the unused VRAM padding. */
        py = ((gy < 0 ? 0 : gy >= GBA_SCREEN_H ? GBA_SCREEN_H - 1 : gy) + vofs) & hmask;
        ty = py >> 3;
        fy = py & 7;
        outside = 0;
    }
    if (sBgGlyphRowsOnly && (!sHdText || fy))
        return;

    PortDarksideBodyRow darksideRow;
    const char* useDarksideRow = NULL;
    if (sDarksideLayer[bg] == 2) {
#if __STDC_HOSTED__
        PORT_ENV_ONCE(useDarksideRow, SDL_getenv, "KHCOM_DARKSIDE_BODY_ROW");
#endif
        if (useDarksideRow) {
            const BgLatch* l = &sBgLatch[bg];
            PortDarksidePrepareBodyRow(&darksideRow, (const void* const*)l->map, l->y + gy + (vofs - l->vofs),
                                       l->x + GBA_SCREEN_W / 2, l->y + GBA_SCREEN_H / 2);
        }
    }

    if (sBgPlainRows && !bpp8 && (!mosaic || (sTextMosaicRuns && mosH == 1 && mosV == 1)) && !sSpotlight && !sWorldNameOn && !guardPatio && !tmBoard && !ursLayer &&
        !jfLayer && !mxField && !oogieHall && !mdLayer && !sDarksideLayer[bg] &&
        !(bg == sSinglePanelBg && sBgLatch[bg].valid) && !sPreliminarRecipe[bg] && !sCanvas[bg] && !sAgrabahLayer[bg] &&
        !sAgrabah109Layer[bg] && bg != sTiledBackdropBg && DrawTextBgPlain(bg, gy, cnt, hofs, vofs))
        return;

    int rowStart = 0, rowEnd = w;
    const char* trimMargins = NULL;
#if __STDC_HOSTED__
    PORT_ENV_ONCE(trimMargins, PortTunedEnv, "KHCOM_PPU_TRANSPARENT_BG_MARGINS");
#endif
    if (trimMargins && mosH == 1 && (!sSpotlight || (sSpotlightTrimMargins && bg != 0)) &&
        !guardPatio && !tmBoard && !ursLayer && !jfLayer && !mxField && !oogieHall && !mdLayer &&
        !sDarksideLayer[bg] && !(bg == sSinglePanelBg && sBgLatch[bg].valid) &&
        !(bg == 3 && gPortScreen.wide && sBgLatch[bg].valid &&
          sPreliminarRecipe[bg] && sPreliminarRecipe[bg]->v[0] == 102) &&
        (sScreenBg[bg] || sBgDockedLatched[bg] || (!sBgLatch[bg].valid && !sBgWorldLatched[bg].valid))) {
        const int origin = gPortScreen.originX;
        const int offset = origin + sBgShiftLatched[bg];
        rowStart = PPU_MIN(PPU_MAX(PPU_MAX(origin + sLeft, offset), 0), w);
        rowEnd = outside ? rowStart
            : PPU_MIN(PPU_MAX(PPU_MIN(origin + sRight, offset + GBA_SCREEN_W), rowStart), w);
        for (x = 0; x < rowStart; x++) out[x] = TRANSPARENT;
        for (x = rowEnd; x < w; x++) out[x] = TRANSPARENT;
    }
    /* Everything a pixel samples below follows its block's first column. Registered text also places its glyph by the
       pixel's own column: its blocks go on pixel by pixel. */
    const bool mosaicRuns = sTextMosaicRuns && mosH > 1 && !sSpotlight && !sWorldNameOn;
    int blockFirst = -1, blockEnd = rowStart; /* blockFirst: drawn, to be repeated up to blockEnd; -1 none */
    uint8_t blockWorld = 0;                   /* its world mark before it was drawn */
    bool blockText = false;
    for (x = rowStart; x < rowEnd; x++) {
        if (mosaicRuns) {
            if (blockFirst >= 0) {
                const uint8_t marked = dtInWorld[blockFirst];
                if (!marked) dtInWorld[blockFirst] = blockWorld;
                if (!blockText) {
                    for (; x < blockEnd; x++) {
                        out[x] = out[blockFirst];
                        if (marked) dtInWorld[x] = 1;
                    }
                }
                blockFirst = -1;
                if (x >= rowEnd) break;
            }
            if (x >= blockEnd) {
                const int column = x - gPortScreen.originX - sBgShiftLatched[bg];
                const int left = gPortScreen.originX + sLeft, right = gPortScreen.originX + sRight;
                blockEnd = PPU_MIN(x + mosH - ((column % mosH) + mosH) % mosH, rowEnd);
                if (x < left) blockEnd = PPU_MIN(blockEnd, left); /* the view's edges cut a block */
                if (x < right) blockEnd = PPU_MIN(blockEnd, right);
                blockFirst = x;
                blockWorld = dtInWorld[x];
                dtInWorld[x] = 0;
                blockText = false;
            }
        }
        int gx = x - gPortScreen.originX - sBgShiftLatched[bg];
        int px, tx, block, entry, tile, pal, fx, fyy, ci, pastMap;
        const uint16_t* map;

        if (x - gPortScreen.originX < sLeft || x - gPortScreen.originX >= sRight) {
            out[x] = TRANSPARENT;
            continue;
        }
        if (sSpotlight && bg == 0)
            gx = (gx < 0 ? 0 : gx >= GBA_SCREEN_W ? GBA_SCREEN_W - 1 : gx);
        if (mosH > 1)
            gx -= ((gx % mosH) + mosH) % mosH;
        if (gPortScreen.wide && bg == 3 && sBgLatch[3].valid &&
            sPreliminarRecipe[3] && sPreliminarRecipe[3]->v[0] == 102 &&
            (outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            const BgLatch* l = &sBgLatch[3];
            int wx = l->x + gx + (hofs - l->hofs);
            int wy = l->y + gy + (vofs - l->vofs);
            TiledBackdropCoordinates(3, &wx, &wy);
            out[x] = Preliminar102Underlay(chars, bpp8, wx, wy);
            dtInWorld[x] = 1;
            continue;
        }
        if (guardPatio && (outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            const BgLatch* l = &sBgLatch[bg];
            int wx = l->x + gx + (hofs - l->hofs);
            int wy = l->y + gy + (vofs - l->vofs);
            if (PortGuardArmorBackdropPixel(wx, wy, &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
        }
        if (ursLayer && (outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            const BgLatch* l = &sBgLatch[bg];
            int wx = l->x + gx + (hofs - l->hofs), wy = l->y + gy + (vofs - l->vofs);
            int cy = l->y + GBA_SCREEN_H / 2 + (vofs - l->vofs);
            if (ursLayer == 1 && !sCanvas[bg] && gy >= GBA_SCREEN_H && PortUrsulaFloorPixel(wx, wy, cy, &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
            if (ursLayer == 2 && !PortUrsulaBodyVisible(wx, wy, ursBx, ursBy)) { /* her block, not the map's wrap */
                out[x] = TRANSPARENT;
                continue;
            }
        }
        if (mdLayer && (mdLayer == 2 || outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            const BgLatch* l = &sBgLatch[bg];
            int wx = l->x + gx + (hofs - l->hofs), wy = l->y + gy + (vofs - l->vofs);
            int cx = l->x + GBA_SCREEN_W / 2 + (hofs - l->hofs), cy = l->y + GBA_SCREEN_H / 2 + (vofs - l->vofs);
            if (mdLayer == 1 && !sCanvas[bg] && PortMaleficentHallPixel(wx, wy, cx, cy, &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
            if (mdLayer == 2 && (outside || gx < 0 || gx >= GBA_SCREEN_W) &&
                PortMaleficentCrestPixel((const void* const*)l->map, wx, wy, cx, cy, &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
            if (mdLayer == 2 && (outside || gx < 0 || gx >= GBA_SCREEN_W) &&
                PortMaleficentElbowPixel((const void* const*)l->map, wx, wy, cx, cy, &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
            if (mdLayer == 2 && PortMaleficentDragonPixel(l->map[3], wx, wy, cx, cy, &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
            if (mdLayer == 2 && (outside || gx < 0 || gx >= GBA_SCREEN_W) &&
                !PortMaleficentDragonVisible(wx, wy, cx, cy)) {
                out[x] = TRANSPARENT;
                continue;
            }
        }
        if (mxField && (outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            if (bg == 0) {
                int mx, my;
                if (!PortMarluxiaCloudPixel(gx, gy, hofs, &mx, &my))
                    goto picture;
                entry = screen[(my >> 3) * 32 + (mx >> 3)];
                tile = entry & 0x3FF;
                fx = (entry & 0x400) ? 7 - (mx & 7) : (mx & 7);
                fyy = (entry & 0x800) ? 7 - (my & 7) : (my & 7);
                goto pixel;
            }
            entry = PortMarluxiaBodyEntry(gx, gy, hofs, vofs);
            if (entry <= 0) { /* beside the body, or a cell the game left empty */
                out[x] = TRANSPARENT;
                continue;
            }
            tile = entry & 0x3FF;
            fx = (entry & 0x400) ? 7 - ((gx + hofs) & 7) : ((gx + hofs) & 7);
            fyy = (entry & 0x800) ? 7 - fy : fy;
            goto pixel;
        }
        if (jfLayer && (outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            const BgLatch* l = &sBgLatch[bg];
            int wx = l->x + gx + (hofs - l->hofs), wy = l->y + gy + (vofs - l->vofs);
            int cx = l->x + GBA_SCREEN_W / 2 + (hofs - l->hofs), cy = l->y + GBA_SCREEN_H / 2 + (vofs - l->vofs);
            if (jfLayer == 1 && PortJafarHallPixel(wx, wy, cx, cy, &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
            if (jfLayer == 2 && (!PortJafarGenieVisible(wx, wy, cx, cy) || PortJafarGenieCleared(wx, wy))) {
                out[x] = TRANSPARENT;
                continue;
            }
        }
        if (oogieHall && (outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            const BgLatch* l = &sBgLatch[bg];
            int wx = l->x + gx + (hofs - l->hofs), wy = l->y + gy + (vofs - l->vofs);
            int cx = l->x + GBA_SCREEN_W / 2 + (hofs - l->hofs), cy = l->y + GBA_SCREEN_H / 2 + (vofs - l->vofs);
            if (PortOogieHallPixel(wx, wy, cx, cy, &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
        }
        if (tmBoard && (outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            const BgLatch* l = &sBgLatch[bg];
            const int wx = l->x + gx + (hofs - l->hofs), wy = l->y + gy + (vofs - l->vofs);
            const int cell = sCanvas[bg] ? PortCanvasCell(sCanvas[bg], wx >> 3, wy >> 3) : -1;
            if (sCanvas[bg] && CanvasPixel(bg, chars, wx, wy, &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
            /* the drawing's own cells go on below; past it, the board's rule */
            if ((cell < 0 || sCanvas[bg]->kind[cell] == CANVAS_EMPTY || mosH > 1) &&
                PortTrickmasterBackdropPixel(l->x + gx + (hofs - l->hofs), l->y + gy + (vofs - l->vofs),
                    l->x + GBA_SCREEN_W / 2 + (hofs - l->hofs),
                    l->y + GBA_SCREEN_H / 2 + (vofs - l->vofs), &out[x])) {
                dtInWorld[x] = 1;
                continue;
            }
        }
        if (sDarksideLayer[bg] && (sDarksideLayer[bg] == 2 || outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            const BgLatch* l = &sBgLatch[bg];
            int wx = l->x + gx + (hofs - l->hofs), wy = l->y + gy + (vofs - l->vofs);
            int painted;
            if (sDarksideLayer[bg] == 1)
                painted = !sCanvas[bg] && PortDarksideShorePixel(wx, wy, &out[x]);
            else if (useDarksideRow)
                painted = PortDarksideBodyRowPixel(&darksideRow, wx, &out[x]);
            else
                painted = PortDarksideBodyPixel((const void* const*)l->map, wx, wy,
                                                l->x + GBA_SCREEN_W / 2, l->y + GBA_SCREEN_H / 2, &out[x]);
            if (painted) {
                dtInWorld[x] = 1;
                continue;
            }
            if (sDarksideLayer[bg]==2 && (outside || gx<0 || gx>=GBA_SCREEN_W) &&
                PortDarksidePunchFlankPixel((const void* const*)l->map,wx,wy,
                    l->x+GBA_SCREEN_W/2,l->y+GBA_SCREEN_H/2,&out[x])) {
                sInWorld[x]=1;
                continue;
            }
        }
        if (bg == sSinglePanelBg && sBgLatch[bg].valid && !sCanvas[bg] &&
            (outside || gx < 0 || gx >= GBA_SCREEN_W)) {
            const BgLatch* l = &sBgLatch[bg];
            int wx = l->x + gx + (hofs - l->hofs), wy = l->y + gy + (vofs - l->vofs);
            if (wx < 0 || wy < 0 || wx >= 256 || wy >= 256) {
                dtInWorld[x] = 1;
                out[x] = SinglePanelColor(l, cnt, wx, wy);
                continue;
            }
        }
        /* scene 117's camera ends one pixel past its map: the cartridge shows the map's other edge on its last column,
           a line across the wider picture. That column continues like the margin beside it. */
        pastMap = gPortScreen.wide && gx == GBA_SCREEN_W - 1 && sPreliminarRecipe[bg] &&
                  sPreliminarRecipe[bg]->v[0] == 117 && sBgLatch[bg].valid &&
                  sBgLatch[bg].x + gx + (hofs - sBgLatch[bg].hofs) >= 256;
        /* the same in the drawn scenes: 075 starts one pixel before its map (a black line), 192 ends one past it */
        if (gPortScreen.wide && (gx == 0 || gx == GBA_SCREEN_W - 1) && sCanvas[bg] && sBgLatch[bg].valid) {
            const int wx = sBgLatch[bg].x + gx + (hofs - sBgLatch[bg].hofs);
            pastMap |= wx < 0 || wx >= sBgLatch[bg].width * 256;
        }
        if ((outside || gx < 0 || gx >= GBA_SCREEN_W || pastMap) && mosH == 1 &&
            !sScreenBg[bg] && !sBgDockedLatched[bg] &&
            (sBgLatch[bg].valid || sBgWorldLatched[bg].valid)) {
            const BgLatch* l = &sBgLatch[bg];
            const BgWorld* wd = &sBgWorldLatched[bg];
            int wx = l->valid ? l->x + gx + (hofs - l->hofs) : wd->x + gx + (hofs - wd->hofs);
            int wy = l->valid ? l->y + gy + (vofs - l->vofs) : wd->y + gy + (vofs - wd->vofs);
            if (sCanvas[bg]) {
                if (CanvasPixel(bg, chars, wx, wy, &out[x])) {
                    dtInWorld[x] = 1;
                    continue;
                }
            } else if (sPreliminarRecipe[bg] &&
                ((bg==2 && (sPreliminarRecipe[bg]->v[0]==44 || sPreliminarRecipe[bg]->v[0]==45)) ||
                 ((bg==2 || bg==3) && sPreliminarRecipe[bg]->v[0]==87 && PortPreliminar087VineRun(wx,wy)) ||
                 sPreliminarRecipe[bg]->v[0]==81 || sPreliminarRecipe[bg]->v[0]==95 || sPreliminarRecipe[bg]->v[0]==99 || (bg==2 && sPreliminarRecipe[bg]->v[0]==104) ||
                 sPreliminarRecipe[bg]->v[0]==110 || sPreliminarRecipe[bg]->v[0]==112 || sPreliminarRecipe[bg]->v[0]==117 || sPreliminarRecipe[bg]->v[0]==118 ||
                 sPreliminarRecipe[bg]->v[0]==120 || sPreliminarRecipe[bg]->v[0]==121 || sPreliminarRecipe[bg]->v[0]==122 ||
                 sPreliminarRecipe[bg]->v[0]==124 || sPreliminarRecipe[bg]->v[0]==130)) {
                int sx,sy;
                if (sPreliminarRecipe[bg]->v[0]==120 && bg==2 &&
                    Preliminar120EngravingPixel(cnt,wx,wy,&out[x])) {
                    sInWorld[x]=1;
                    continue;
                }
                if (library) {
                    if (pairedLibrary && bg == 2)
                        out[x] = Preliminar130Pair(&libraryRow, wx, wy, &libraryPair->floor[x]);
                    else if (pairedLibrary && libraryPair->floor[x] != LIBRARY_PAIR_MISS)
                        out[x] = libraryPair->floor[x];
                    else
                        out[x] = Preliminar130Pixel(&libraryRow, bg, cnt, wx, wy);
                    dtInWorld[x]=1;
                    continue;
                }
                if (sPreliminarRecipe[bg]->v[0]==45 && PreliminarFirPixel(wx,wy,&out[x])) {
                    dtInWorld[x]=1;
                    continue;
                }
                if ((sPreviewScene120Masonry && PortPreliminar120MasonryPreview(sPreliminarRecipe[bg],wx,wy,&sx,&sy)) ||
                    PortPreliminarPixelSource(sPreliminarRecipe[bg],wx,wy,&sx,&sy)) {
                    int index=SinglePanelIndex(l,cnt,sx,sy);
                    out[x]=index>=0 && (index&15)?dtPalette[index]&0x7fff:TRANSPARENT;
                    dtInWorld[x]=1;
                    continue;
                }
                goto scalar_world;
            }
            if (!sCanvas[bg] && sAgrabahLayer[bg] && PortAgrabahPixelRunNeeded(sAgrabahLayer[bg],wx,wy)) {
                int sx,sy;
                if (PortAgrabahPixelSource(sAgrabahLayer[bg],wx,wy,&sx,&sy)) {
                    int index=SinglePanelIndex(l,cnt,sx,sy);
                    out[x]=index>=0 && (index&15) ? dtPalette[index]&0x7fff : TRANSPARENT;
                    dtInWorld[x]=1;
                    continue;
                }
                goto scalar_world;
            }
            if (!sCanvas[bg] && sAgrabah109Layer[bg] == 2) {
                if (Agrabah109DecorPixel(l, chars, wx, wy, &out[x])) {
                    dtInWorld[x] = 1;
                    continue;
                }
                /* A prop's transparent silhouette can start within a tile. */
                goto scalar_world;
            }
            /* Reflected bands can change direction within a tile: retain the
               scalar sampler there rather than assuming a forward tile run. */
            if (bg == sTiledBackdropBg) goto scalar_world;
            /* The bodies completed beyond the cartridge's cut (Darkside, Maleficent's dragon) are drawn pixel by pixel:
               a tile run started at one of their transparent pixels would skip the drawing behind it. */
            if (mdLayer == 2 || sDarksideLayer[bg] == 2) goto scalar_world;
            int run = 8 - (wx & 7), we, j;
            if (run > w - x) run = w - x;
            if (run > sRight - (x - gPortScreen.originX)) run = sRight - (x - gPortScreen.originX);
            if (!outside && gx < 0 && run > -gx) run = -gx;
            we = l->valid ? ExtendedWorldEntry(l, wx, wy) : wd->fn(bg, wx >> 3, wy >> 3);
            if (we < 0) {
                for (j = 0; j < run; j++) out[x + j] = sWorldPadding[bg];
                x += run - 1;
                continue;
            }
            /* World extensions sample one tile row at a time. UI glyphs
               keep the scalar path, including its exact registration order. */
            {
                unsigned base = ((cnt >> 2) & 3) * 0x4000;
                unsigned off = (we & 1023) * (bpp8 ? 64 : 32);
                if (bpp8 || !sHdText || base + off >= 0x10000 ||
                    sBgTextTiles[(base + off) / 32].code <= 0x20) {
                    int yy = (we & 0x800) ? 7 - (wy & 7) : wy & 7;
                    int palette = (we >> 12) * 16;
                    off += yy * (bpp8 ? 8 : 4);
                    memset(dtInWorld + x, 1, run);
                    if (base + off + (bpp8 ? 8 : 4) > 0x10000) {
                        for (j = 0; j < run; j++) out[x + j] = TRANSPARENT;
                    } else {
                        int xx = (we & 0x400) ? 7 - (wx & 7) : wx & 7;
                        int step = (we & 0x400) ? -1 : 1;
                        const uint8_t* pixels = chars + off;
                        if (bpp8) {
                            for (j = 0; j < run; j++, xx += step) {
                                int c = pixels[xx];
                                out[x + j] = c ? dtPalette[c] & 0x7FFF : TRANSPARENT;
                            }
                        } else {
                            const uint16_t* colors = dtPalette + palette;
                            if (sTextNeon && run == 8) {
                                DecodeTile4(out + x, pixels, colors, we & 0x400);
                                x += 7;
                                continue;
                            }
                            if (sUniformWorldTiles > 0 && run == 8) {
                                uint32_t packed;
                                memcpy(&packed, pixels, sizeof(packed));
                                const unsigned index = packed & 15u;
                                if (packed == index * 0x11111111u) {
                                    const uint16_t color = index ? colors[index] & 0x7FFF : TRANSPARENT;
                                    for (j = 0; j < 8; j++)
                                        out[x + j] = color;
                                    x += 7;
                                    continue;
                                }
                            }
                            for (j = 0; j < run; j++, xx += step) {
                                int c = (pixels[xx >> 1] >> ((xx & 1) * 4)) & 15;
                                out[x + j] = c ? colors[c] & 0x7FFF : TRANSPARENT;
                            }
                        }
                    }
                    x += run - 1;
                    continue;
                }
            }
        }
scalar_world:
        if (outside || gx < 0 || gx >= GBA_SCREEN_W || pastMap) {
            /* Beyond the hardware picture: only map-block layers continue. */
            const BgLatch* l = &sBgLatch[bg];
            int we;

            if (sScreenBg[bg] || sBgDockedLatched[bg] || (!l->valid && !sBgWorldLatched[bg].valid)) {
                out[x] = TRANSPARENT;
                continue;
            }
            if (!l->valid) {
                const BgWorld* wd = &sBgWorldLatched[bg];
                int wx = wd->x + gx + (hofs - wd->hofs), wy = wd->y + gy + (vofs - wd->vofs);
                /* Adjacent pixels share a map entry. Cache only this row,
                   so HBlank scroll/VRAM changes are never carried forward. */
                if (!cachedValid || cachedTx != (wx >> 3) || cachedTy != (wy >> 3)) {
                    cachedTx = wx >> 3; cachedTy = wy >> 3;
                    cachedEntry = wd->fn(bg, cachedTx, cachedTy);
                    cachedValid = 1;
                }
                we = cachedEntry;
                if (we < 0) {
                    out[x] = TRANSPARENT;
                    continue;
                }
                dtInWorld[x] = 1;
                entry = we;
                px = wx & 7;
                fy = wy & 7;
                tile = entry & 0x3FF;
                fx = (entry & 0x400) ? 7 - px : px;
                fyy = (entry & 0x800) ? 7 - fy : fy;
                fy = py & 7;
                goto pixel;
            }
            {
                int wx = l->x + gx + (hofs - l->hofs), wy = l->y + gy + (vofs - l->vofs);
                if (sCanvas[bg] && CanvasPixel(bg, chars, wx, wy, &out[x])) {
                    dtInWorld[x] = 1;
                    continue;
                }
                TiledBackdropCoordinates(bg, &wx, &wy);
                if (!cachedValid || cachedTx != (wx >> 3) || cachedTy != (wy >> 3)) {
                    cachedTx = wx >> 3; cachedTy = wy >> 3;
                    cachedEntry = ExtendedWorldEntry(l, wx, wy);
                    cachedValid = 1;
                }
                we = cachedEntry;
                if (we < 0) {
                    if (gPortScreen.wide && bg == 3 && !sCanvas[bg] && sPreliminarRecipe[bg] &&
                        sPreliminarRecipe[bg]->v[0] == 102)
                        out[x] = Preliminar102Underlay(chars, bpp8, wx, wy);
                    else
                        out[x] = sWorldPadding[bg];
                    continue;
                }
                px = wx & 7; fy = wy & 7;
            }
            dtInWorld[x] = 1;
            entry = we;
            tile = entry & 0x3FF;
            fx = (entry & 0x400) ? 7 - px : px;
            fyy = (entry & 0x800) ? 7 - fy : fy;
            fy = py & 7;
            goto pixel;
        }
    picture:
        px = (gx + hofs) & wmask;
        tx = px >> 3;
        block = 0;
        if (tx >= 32)
            block += 1;
        if (ty >= 32)
            block += (size == 3) ? 2 : 1;
        map = screen + block * 0x400;
        entry = map[(ty & 31) * 32 + (tx & 31)];
        tile = entry & 0x3FF;
        fx = (entry & 0x400) ? 7 - (px & 7) : (px & 7);
        fyy = (entry & 0x800) ? 7 - fy : fy;
        /* BG0's spotlight clamps horizontal coordinates outside the GBA
           picture. Those columns all sample the same pixel; keep registered
           text on the scalar path because it can emit glyphs per position. */
        if (sSpotlight && sSpotlightTileRuns && sSpotlightBg0Edges && bg == 0 && !bpp8 && mosH == 1 &&
            mdLayer != 2 && sDarksideLayer[bg] != 2 && !sWorldNameOn) {
            const int rawX = x - gPortScreen.originX - sBgShiftLatched[bg];
            if (rawX < 0 || rawX >= GBA_SCREEN_W) {
                const unsigned tileOff = ((cnt >> 2) & 3) * 0x4000 + tile * 32;
                if (!sHdText || (entry & 0xC00) || tileOff >= 0x10000 ||
                    !MatchBgTextTile(tileOff, &lastTextOffset, &lastTextMatch)) {
                    const unsigned off = tileOff + fyy * 4 + (fx >> 1);
                    const uint8_t pixels = off < 0x10000 ? VRAM8[off] : 0;
                    const unsigned index = (pixels >> ((fx & 1) * 4)) & 15;
                    const uint16_t color = index ? dtPalette[(entry >> 12) * 16 + index] & 0x7FFF : TRANSPARENT;
                    int count = PPU_MIN(w - x, sRight - (x - gPortScreen.originX));
                    if (rawX < 0) count = PPU_MIN(count, -rawX);
                    for (int i = 0; i < count; i++) out[x + i] = color;
                    x += count - 1;
                    continue;
                }
            }
        }
        /* Native 4bpp runs share the map entry, pixel row and palette.
           Spotlight clamps BG0 coordinates only; other layers can use runs.
           Keep scene replacements and tiles with registered text on the pixel path. */
        if (!bpp8 && !outside && (unsigned)gx < GBA_SCREEN_W &&
            mosH == 1 && (!sSpotlight || (sSpotlightTileRuns && (bg != 0 ||
                (sSpotlightBg0Runs && gx == x - gPortScreen.originX - sBgShiftLatched[bg])))) &&
            mdLayer != 2 && sDarksideLayer[bg] != 2 &&
            !sWorldNameOn) {
            const unsigned tileOff = ((cnt >> 2) & 3) * 0x4000 + tile * 32;
            if (tileOff < 0x10000 &&
                (!sHdText || (entry & 0xC00) || !MatchBgTextTile(tileOff, &lastTextOffset, &lastTextMatch))) {
                const int localX = x - gPortScreen.originX;
                const int end = PPU_MIN(w - x, PPU_MIN(sRight - localX, GBA_SCREEN_W - gx));
                const int count = PPU_MIN(8 - (px & 7), end);
                const uint8_t* row = VRAM8 + tileOff + fyy * 4;
                const uint16_t* palette = dtPalette + (entry >> 12) * 16;
                const int step = (entry & 0x400) ? -1 : 1;
                if (sTextNeon && count == 8) {
                    DecodeTile4(out + x, row, palette, entry & 0x400);
                    x += 7;
                    continue;
                }
                uint32_t packed;
                memcpy(&packed, row, sizeof(packed));
                if (!packed) {
                    for (int i = 0; i < count; i++)
                        out[x + i] = TRANSPARENT;
                } else {
                    for (int i = 0; i < count; i++) {
                        int sourceX = fx + i * step;
                        unsigned index = (row[sourceX >> 1] >> ((sourceX & 1) * 4)) & 15;
                        out[x + i] = index ? palette[index] & 0x7FFF : TRANSPARENT;
                    }
                }
                x += count - 1;
                continue;
            }
        }
    pixel:
        if (bpp8) {
            uint32_t off = tile * 64 + fyy * 8 + fx;
            ci = (((cnt >> 2) & 3) * 0x4000 + off < 0x10000) ? chars[off] : 0;
            out[x] = ci ? (dtPalette[ci] & 0x7FFF) : TRANSPARENT;
        } else {
            uint32_t off = tile * 32 + fyy * 4 + (fx >> 1);
            uint8_t b = (((cnt >> 2) & 3) * 0x4000 + off < 0x10000) ? chars[off] : 0;
            ci = (fx & 1) ? (b >> 4) : (b & 15);
            pal = entry >> 12;
            out[x] = ci ? (dtPalette[pal * 16 + ci] & 0x7FFF) : TRANSPARENT;
            if (sWorldNameOn && ((cnt >> 2) & 3) == 0 && tile >= WORLDNAME_TILE0 &&
                tile < WORLDNAME_TILE0 + WORLDNAME_TILES) {
                /* the world's name in HD (port_worldname.inc): its pixel letters give way to the panel */
                if (ci && (ci == sWorldName.face || ci == sWorldName.shadow))
                    out[x] = dtPalette[pal * 16 + sWorldName.panel] & 0x7FFF;
                if (tile == WORLDNAME_TILE0 && !(entry & 0xC00) && (px & 7) == 0 && (py & 7) == 0)
                    WorldNameEmit(bg, x, gy, pal, cnt & 3);
            }
            if (sHdText && !(entry & 0xC00)) {
                unsigned offset = ((cnt >> 2) & 3) * 0x4000 + tile * 32;
                if (offset < 0x10000) {
                    const BgTextTile* text = MatchBgTextTile(offset, &lastTextOffset, &lastTextMatch);
                    if (text) {
                        blockText = true;
                        if ((px & 7) == 0 && ((py & 7) == 0 || gy == 0) && BgTextRoom()) {
                            BgTextGlyph* glyph = BgTextNew();
                            int xx = x - (px & 7), yy = gy - (py & 7);
                            glyph->bg = (uint8_t)bg;
                            glyph->priority = cnt & 3;
                            glyph->screen = sOverlay && sScreenBg[bg];
                            if (glyph->screen) {
                                xx -= gPortScreen.originX;
                                if (sBgSplit[bg]) xx += xx < sBgSplit[bg] ? -PortScreenMarginX() : PortScreenMarginX();
                                xx += (gPortOverlayW - GBA_SCREEN_W) / 2;
                            } else yy += gPortScreen.originY;
                            memset(&glyph->glyph, 0, sizeof(glyph->glyph));
                            glyph->glyph.x = xx; glyph->glyph.y = yy;
                            glyph->glyph.code = text->code;
                            glyph->glyph.style = text->style;
                            glyph->glyph.cap = text->cap;
                            glyph->glyph.base = text->base;
                            /* Remember actual ink, including holes in 0/3.
                             * A selector behind a hole must not hide a whole digit. */
                            {
                                int ix,iy;
                                memset(glyph->ink,0,sizeof(glyph->ink));
                                for (iy=0;iy<8;iy++) for (ix=0;ix<8;ix++) {
                                    int c=(text->source[iy*4+ix/2]>>((ix&1)*4))&15;
                                    if (c==text->faceIndex || c==text->shadowIndex)
                                        glyph->ink[iy]|=(uint8_t)(1u<<ix);
                                }
                            }
                            /* Numeric BG cells use the same 13/14/15 panel,
                               shadow and face convention as EXP cells. */
                            {
                                /* the face is the lighter of the digit's two
                                   colours in this cell's palette (greyed-out
                                   panels use another palette) */
                                uint16_t a = dtPalette[pal * 16 + text->faceIndex] & 0x7FFF;
                                uint16_t b = dtPalette[pal * 16 + text->shadowIndex] & 0x7FFF;
                                int la = (a & 31) * 2 + ((a >> 5) & 31) * 5 + ((a >> 10) & 31);
                                int lb = (b & 31) * 2 + ((b >> 5) & 31) * 5 + ((b >> 10) & 31);
                                glyph->glyph.face = la >= lb ? a : b;
                                glyph->glyph.shadow = la >= lb ? b : a;
                            }
                        }
                        /* the pixel-art digit gives way to the panel colour, so
                           the layer keeps covering its cell and the occlusion
                           test still finds this panel in front */
                        if (ci == text->shadowIndex || ci == text->faceIndex)
                            out[x] = text->panelIndex ? (dtPalette[pal * 16 + text->panelIndex] & 0x7FFF) : TRANSPARENT;
                    }
                }
            }
        }
        if (out[x] == TRANSPARENT && gPortScreen.wide && bg == 3 &&
            sPreliminarRecipe[bg] && sPreliminarRecipe[bg]->v[0] == 102 &&
            (outside || gx < 0 || gx >= GBA_SCREEN_W) && sBgLatch[bg].valid) {
            const BgLatch* l = &sBgLatch[bg];
            int wx = l->x + gx + (hofs - l->hofs);
            int wy = l->y + gy + (vofs - l->vofs);
            TiledBackdropCoordinates(bg, &wx, &wy);
            out[x] = Preliminar102Underlay(chars, bpp8, wx, wy);
        }
    }
    if (blockFirst >= 0 && !dtInWorld[blockFirst]) /* the row's last block, one pixel wide */
        dtInWorld[blockFirst] = blockWorld;
}

/* Affine BG mosaic: the reference point of the first line of each block of
   mosV lines, which the following lines of the block reuse. */
static PPU_TLS int32_t sMosAffX[2], sMosAffY[2];
/* The line after the last one drawn: a frame's first line (the wide view's rows above the GBA picture start inside
   a block) takes its own reference, never the one a previous drawn frame left (with frame skipping, an older
   frame's: the card-break mosaic's top rows, issue #43). */
static PPU_TLS int sMosNextGy[2] = { 0x7FFFFFFF, 0x7FFFFFFF };
static int MosaicBlockStart(int a, int gy, int mosV) {
    int start = ((gy % mosV) + mosV) % mosV == 0 || gy != sMosNextGy[a];
    sMosNextGy[a] = gy + 1;
    return start;
}

/* An affine effect layer shows one copy on the GBA's 240 columns; beyond them only the copies the original picture
   shows are drawn, whether the layer wraps or the wide view repeats the arena sideways (Darkside's smoke was three
   clouds at 32:9). a, b: the texture x at the picture's edges. */
static int AffineCopyShown(int px, int a, int b, int size) {
    int d, start, shown = 0, k;
    if (sEffectSingle && sDarksideLayer[0] != 1) {
        /* a motif: whole, in every copy the original picture shows some of; else in the one nearest to it */
        const int lo = a < b ? a : b, hi = a < b ? b : a, len = sEffectSingle;
        d = px - sEffectStart;
        start = px - (d % size + size) % size;
        if (start <= hi && start + len > lo) return 1;
        for (k = (lo - sEffectStart) / size - 2; k * size + sEffectStart <= hi; k++)
            shown |= k * size + sEffectStart + len > lo;
        d = 2 * start + len - (a + b);
        return !shown && d >= -size && d < size;
    }
    /* each texture pixel once: in the copy nearest the middle of the original picture */
    d = 2 * px - (a + b);
    return d >= -size && d < size;
}
/* A battle effect on BG2 (an orb, a flame) that is a motif with nothing around it, not a pattern that fills the
   screen: some whole column of its map is one blank tile. A view past 512 pixels showed it twice. Its width in
   pixels, from sEffectStart (it can go on past the map's edge), or 0. */
static int EffectIsMotif(uint16_t cnt) {
    const int tiles = (128 << (cnt >> 14)) >> 3;
    const uint8_t* map = VRAM8 + ((cnt >> 8) & 31) * 0x800;
    const uint8_t* chars = VRAM8 + ((cnt >> 2) & 3) * 0x4000;
    uint8_t blank[128];
    int c, r, i, run = 0, best = 0, end = 0;
    if (map + tiles * tiles > VRAM8 + 0x10000) return 0;
    for (c = 0; c < tiles; c++) {
        const uint8_t* tile = chars + map[c] * 64;
        blank[c] = 0;
        for (r = 1; r < tiles && map[r * tiles + c] == map[c]; r++) {}
        if (r < tiles || tile + 64 > VRAM8 + 0x10000) continue;
        for (i = 0; i < 64 && !tile[i]; i++) {}
        blank[c] = i == 64;
    }
    for (c = 0; c < tiles * 2; c++) { /* the longest blank run, round the edge too */
        run = blank[c % tiles] ? run + 1 : 0;
        if (run > best && run <= tiles) best = run, end = c + 1;
    }
    if (!best || best == tiles) return 0;
    sEffectStart = end % tiles * 8;
    return (tiles - best) * 8;
}

/* The snow of Gifted Miracle and of Vexen's ice storm: a 256x256 block in the corner of a 512x512 map, made of one
   64-pixel pattern repeated, that the GBA only ever shows from inside (its picture stays within the block at every
   tilt and scale of both). The wide view saw the block's edges: snow in the middle and none at the sides. */
static int EffectFillsScreen(uint16_t cnt) {
    const uint8_t* map = VRAM8 + ((cnt >> 8) & 31) * 0x800;
    int r, c;
    if ((cnt >> 14) != 2 || map + 64 * 64 > VRAM8 + 0x10000) return 0;
    for (r = 0; r < 64; r++) /* nothing past the block */
        for (c = r < 32 ? 32 : 0; c < 64; c++)
            if (map[r * 64 + c] != map[63 * 64 + 63]) return 0;
    for (c = 0; c < 32; c++) { /* the pattern: eight rows down, and no two rows of it alike */
        if (map[c] == map[64 + c]) return 0;
        for (r = 0; r < 24; r++)
            if (map[r * 64 + c] != map[(r + 8) * 64 + c]) return 0;
    }
    return 1;
}

/* That layer's row: the block repeats without a seam in every direction. Inside the GBA picture it is the same. */
static void DrawFillAffine(int bg, uint16_t cnt, int32_t refX, int32_t refY, int pa, int pc, int mosH) {
    const int w = gPortScreen.width, origin = gPortScreen.originX;
    const int first = SDL_clamp(origin + sLeft, 0, w), end = SDL_clamp(origin + sRight, first, w);
    const uint8_t* chars = VRAM8 + ((cnt >> 2) & 3) * 0x4000;
    const uint8_t* screen = VRAM8 + ((cnt >> 8) & 31) * 0x800;
    const uint16_t* const palette = PLTT16;
    uint16_t* out = sBgLine[bg];
    int x;
    for (x = 0; x < first; x++) out[x] = TRANSPARENT;
    for (x = end; x < w; x++) out[x] = TRANSPARENT;
    for (x = first; x < end; x++) {
        const int gx = x - origin, sample = mosH > 1 ? gx - ((gx % mosH) + mosH) % mosH : gx;
        const int px = ((refX + (int32_t)pa * sample) >> 8) & 255, py = ((refY + (int32_t)pc * sample) >> 8) & 255;
        const int index = chars[screen[(py >> 3) * 64 + (px >> 3)] * 64 + (py & 7) * 8 + (px & 7)];
        sInWorld[x] = 1;
        out[x] = index ? palette[index] & 0x7FFF : TRANSPARENT;
    }
}

/* Layers that wrap on the GBA only by chance: one copy in the wide view. */
static int AffineSingleCopy(int bg) {
    return bg == 2 && (sDarksideLayer[0] == 1 || sEffectSingle);
}

/* A row of an affine backdrop that has a canvas (scene 125, the battle arenas): inside the GBA picture what the
   cartridge draws, around it the canvas, whatever the zoom, the tilt or the mosaic. */
static void DrawCanvasAffine(int bg, int gy, uint16_t cnt, int32_t refX, int32_t refY, int pa, int pc, int mosH) {
    const int size = 128 << (cnt >> 14), wrap = (cnt >> 13) & 1, w = gPortScreen.width, origin = gPortScreen.originX;
    const int first = SDL_clamp(origin + sLeft, 0, w), end = SDL_clamp(origin + sRight, first, w);
    const int rowMargin = gy < 0 || gy >= GBA_SCREEN_H;
    const uint8_t* chars = VRAM8 + ((cnt >> 2) & 3) * 0x4000;
    const uint8_t* screen = VRAM8 + ((cnt >> 8) & 31) * 0x800;
    const uint16_t* const palette = PLTT16;
    const uint8_t* pixels = NULL;
    const uint32_t* extra = NULL;
    uint16_t* out = sBgLine[bg];
    const PortCanvasView* const canvas = sAffineCanvas[bg - 2];
    int x, lastX = INT_MIN, lastY = 0, lastMargin = -1;
    for (x = 0; x < first; x++) out[x] = TRANSPARENT;
    for (x = end; x < w; x++) out[x] = TRANSPARENT;
    for (x = first; x < end; x++) {
        const int gx = x - origin, margin = rowMargin || gx < 0 || gx >= GBA_SCREEN_W;
        const int sample = mosH > 1 ? gx - ((gx % mosH) + mosH) % mosH : gx;
        const int px = (refX + (int32_t)pa * sample) >> 8, py = (refY + (int32_t)pc * sample) >> 8;
        int index;
        if (px >> 3 != lastX || py >> 3 != lastY || margin != lastMargin) {
            int tx = px >> 3, ty = py >> 3, tile = -1, onMap = 1;
            lastX = tx; lastY = ty; lastMargin = margin;
            extra = NULL;
            if (margin) {
                const int cell = PortCanvasCell(canvas, tx, ty);
                const int kind = cell < 0 ? CANVAS_EMPTY : canvas->kind[cell];
                if (kind == CANVAS_TILE) tile = canvas->cells[cell] & 255;
                else if (kind < CANVAS_EMPTY) { extra = canvas->extra + (kind - 1) * 64; onMap = 0; }
                else if (kind != CANVAS_MAP) onMap = 0;
            } else if (wrap) {
                tx &= (size >> 3) - 1;
                ty &= (size >> 3) - 1;
            }
            if (tile < 0 && onMap && tx >= 0 && ty >= 0 && tx < size >> 3 && ty < size >> 3)
                tile = screen[ty * (size >> 3) + tx];
            pixels = tile < 0 ? NULL : chars + tile * 64;
        }
        if (!pixels && !extra) { out[x] = TRANSPARENT; continue; }
        sInWorld[x] = 1;
        index = extra ? (int)(extra[(py & 7) * 8 + (px & 7)] & 255) : pixels[(py & 7) * 8 + (px & 7)];
        out[x] = index ? palette[index] & 0x7FFF : TRANSPARENT;
    }
}

/* Axis-aligned affine stages reuse their horizontal address calculation
   between scanlines. Cache coordinates only: VRAM and palette are still read
   on each line, so HBlank changes never reuse stale tile pixels or colours. */
static void DrawStraightAffine(int bg, int gy, uint16_t cnt, int32_t refX, int32_t refY) {
    static PPU_TLS int keys[2][14], valid[2];
    static PPU_TLS int16_t columns[2][PORT_MAX_W];
    int key[14], a = bg - 2, w = gPortScreen.width;
    int size = 128 << (cnt >> 14), tiles = size >> 3, wrap = (cnt >> 13) & 1;
    int py = refY >> 8, ornaments, single, edge, x, i, lastTile = -1;
    uint16_t colors[8];
    uint16_t* out = sBgLine[bg];
    const uint8_t* chars = VRAM8 + ((cnt >> 2) & 3) * 0x4000;
    const uint8_t* screen = VRAM8 + ((cnt >> 8) & 31) * 0x800;

    if (sBattleView && gPortScreen.wide && ((cnt >> 2) & 3) == 0 &&
        ((cnt >> 8) & 31) == 12 && size >= 512 && gy >= GBA_SCREEN_H && py >= size)
        py = size - 1;
    ornaments = sBattleView && sArenaBands[1] && size >= 512 &&
                ((cnt >> 2) & 3) == 0 && ((cnt >> 8) & 31) == 12 && py >= 0 && py < size;
    /* Jafar: his full-screen flashes are a 256x256 affine layer that does not wrap; beside the picture its edge goes on,
       so the flash covers the margins instead of showing the GBA box (user, 24/10) */
    edge = sJafarFight && !wrap;
    if (wrap) py &= size - 1;
    else if (edge && (gy < 0 || gy >= GBA_SCREEN_H) && (py < 0 || py >= size))
        py = py < 0 ? 0 : size - 1;
    else if (py < 0 || py >= size) {
        for (x = 0; x < w; x++) out[x] = TRANSPARENT;
        return;
    }
    key[0] = refX; key[1] = w; key[2] = gPortScreen.originX;
    key[3] = sLeft; key[4] = sRight; key[5] = cnt;
    single = AffineSingleCopy(bg);
    key[6] = sBattleView; key[7] = ornaments | single << 1 | edge << 2;
    for (i = 0; i < 6; i++) key[8 + i] = sArenaBands[i];
    if (!valid[a] || memcmp(keys[a], key, sizeof(key))) {
        for (x = 0; x < w; x++) {
            int gx = x - gPortScreen.originX;
            int px = (refX + 256 * gx) >> 8;
            if (gx < sLeft || gx >= sRight) { columns[a][x] = -1; continue; }
            if (single && (gx < 0 || gx >= GBA_SCREEN_W) &&
                !AffineCopyShown(px, refX >> 8, (refX + 256 * (GBA_SCREEN_W - 1)) >> 8, size)) {
                columns[a][x] = -1;
                continue;
            }
            if (ornaments && (gx < 0 || gx >= GBA_SCREEN_W)) {
                if (px < sArenaBands[0])
                    px = ArenaBandPixel(sArenaBands[0] - 1 - px, sArenaBands[2], sArenaBands[3], 0);
                else if (px >= sArenaBands[1])
                    px = ArenaBandPixel(px - sArenaBands[1], sArenaBands[4], sArenaBands[5], 1);
            }
            if (wrap || ((px < 0 || px >= size) && size >= 512 && (gx < 0 || gx >= GBA_SCREEN_W)))
                px &= size - 1;
            if (edge && (gx < 0 || gx >= GBA_SCREEN_W))
                px = px < 0 ? 0 : px >= size ? size - 1 : px;
            columns[a][x] = (px >= 0 && px < size) ? (int16_t)px : -1;
        }
        memcpy(keys[a], key, sizeof(key)); valid[a] = 1;
    }
    screen += (py >> 3) * tiles;
    for (x = 0; x < w; x++) {
        int px = columns[a][x], tile;
        if (px < 0) { out[x] = TRANSPARENT; continue; }
        sInWorld[x] = 1;
        tile = screen[px >> 3];
        if (tile != lastTile) {
            const uint8_t* pixels = chars + tile * 64 + (py & 7) * 8;
            for (i = 0; i < 8; i++) colors[i] = pixels[i] ? PLTT16[pixels[i]] & 0x7FFF : TRANSPARENT;
            lastTile = tile;
        }
        out[x] = colors[px & 7];
    }
}

/* KHCOM_PPU_ARENA_FAST: the battle arena's affine row (wide margins with reflected ornament bands, extended floor)
   without the per-pixel classification. The row is split at the GBA picture's edges; a centre span whose ends lie
   inside the texture is read with no checks (the affine map is linear, so every pixel between lies inside too), and
   the margins take their final texture column from a table of the band reflection plus the sideways repeat, built
   once per band layout. Anything the table does not cover goes through ArenaAffinePixel, the reference rule. */
static int sArenaFast;
#define ARENA_LUT_OFFSET 2048
#define ARENA_LUT_SIZE 5120
static PPU_TLS int16_t sArenaLut[ARENA_LUT_SIZE];
static PPU_TLS int sArenaLutKey[9], sArenaLutValid;

static uint16_t ArenaAffinePixel(int px, int py, bool margin, int size, int wrap, bool extendFloor,
                                 bool extendBands, const uint8_t* screen, const uint8_t* chars,
                                 uint8_t* inWorld) {
    int tile, ci;
    if (extendFloor && py >= size) py = size - 1;
    if (extendBands && margin && py >= 0 && py < size) {
        if (px < sArenaBands[0])
            px = ArenaBandPixel(sArenaBands[0] - 1 - px, sArenaBands[2], sArenaBands[3], 0);
        else if (px >= sArenaBands[1])
            px = ArenaBandPixel(px - sArenaBands[1], sArenaBands[4], sArenaBands[5], 1);
    }
    if (wrap) {
        px &= size - 1;
        py &= size - 1;
    } else if ((px < 0 || px >= size) && py >= 0 && py < size && size >= 512 && margin) {
        px &= size - 1;
    } else if (px < 0 || py < 0 || px >= size || py >= size) {
        return TRANSPARENT;
    }
    *inWorld = 1;
    tile = screen[(py >> 3) * (size >> 3) + (px >> 3)];
    ci = chars[tile * 64 + (py & 7) * 8 + (px & 7)];
    return ci ? (PLTT16[ci] & 0x7FFF) : TRANSPARENT;
}

static void DrawArenaAffineRow(uint16_t* out, uint8_t* inWorld, int first, int end, int origin,
                               int32_t rx, int32_t ry, int pa, int pc, int size, int wrap,
                               bool extendFloor, bool extendBands, const uint8_t* screen,
                               const uint8_t* chars) {
    const int tiles = size >> 3, limit = size << 8;
    const uint16_t* const palette = PLTT16;
    const int cuts[4] = { first, SDL_clamp(origin, first, end), SDL_clamp(origin + GBA_SCREEN_W, first, end), end };
    int key[9], i, s, x;

    key[0] = size; key[1] = wrap; key[2] = extendBands;
    for (i = 0; i < 6; i++) key[3 + i] = sArenaBands[i];
    if (!sArenaLutValid || memcmp(key, sArenaLutKey, sizeof(key))) {
        /* the margin rule for a row inside the texture (0 <= py < size) */
        for (i = 0; i < ARENA_LUT_SIZE; i++) {
            int px = i - ARENA_LUT_OFFSET;
            if (extendBands) {
                if (px < sArenaBands[0])
                    px = ArenaBandPixel(sArenaBands[0] - 1 - px, sArenaBands[2], sArenaBands[3], 0);
                else if (px >= sArenaBands[1])
                    px = ArenaBandPixel(px - sArenaBands[1], sArenaBands[4], sArenaBands[5], 1);
            }
            if (wrap || ((px < 0 || px >= size) && size >= 512)) px &= size - 1;
            sArenaLut[i] = (px >= 0 && px < size) ? (int16_t)px : -1;
        }
        memcpy(sArenaLutKey, key, sizeof(key));
        sArenaLutValid = 1;
    }
    for (s = 0; s < 3; s++) {
        const int a = cuts[s], b = cuts[s + 1];
        const bool margin = s != 1;
        int32_t sx = rx + (int32_t)pa * (a - first), sy = ry + (int32_t)pc * (a - first);
        if (a >= b) continue;
        if (!margin) {
            const int last = b - a - 1;
            if ((unsigned)sx < (unsigned)limit && (unsigned)sy < (unsigned)limit &&
                (unsigned)(sx + (int32_t)pa * last) < (unsigned)limit &&
                (unsigned)(sy + (int32_t)pc * last) < (unsigned)limit) {
                memset(inWorld + a, 1, b - a);
                if (pc == 0) { /* one texture row: its tile row once */
                    const int py = sy >> 8;
                    const uint8_t* row = screen + (py >> 3) * tiles;
                    const uint8_t* line = chars + (py & 7) * 8;
                    for (x = a; x < b; x++, sx += pa) {
                        const int px = sx >> 8;
                        const unsigned index = line[row[px >> 3] * 64 + (px & 7)];
                        out[x] = index ? (palette[index] & 0x7FFF) : TRANSPARENT;
                    }
                } else {
                    for (x = a; x < b; x++, sx += pa, sy += pc) {
                        const int px = sx >> 8, py = sy >> 8;
                        const unsigned tile = screen[(py >> 3) * tiles + (px >> 3)];
                        const unsigned index = chars[tile * 64 + (py & 7) * 8 + (px & 7)];
                        out[x] = index ? (palette[index] & 0x7FFF) : TRANSPARENT;
                    }
                }
                continue;
            }
            for (x = a; x < b; x++, sx += pa, sy += pc)
                out[x] = ArenaAffinePixel(sx >> 8, sy >> 8, false, size, wrap, extendFloor, extendBands,
                                          screen, chars, inWorld + x);
            continue;
        }
        for (x = a; x < b; x++, sx += pa, sy += pc) {
            int px = sx >> 8, py = sy >> 8;
            const unsigned li = (unsigned)(px + ARENA_LUT_OFFSET);
            if (extendFloor && py >= size) py = size - 1;
            if ((unsigned)py < (unsigned)size && li < ARENA_LUT_SIZE) {
                const int m = sArenaLut[li];
                if (m < 0) { out[x] = TRANSPARENT; continue; }
                {
                    const unsigned tile = screen[(py >> 3) * tiles + (m >> 3)];
                    const unsigned index = chars[tile * 64 + (py & 7) * 8 + (m & 7)];
                    inWorld[x] = 1;
                    out[x] = index ? (palette[index] & 0x7FFF) : TRANSPARENT;
                }
                continue;
            }
            out[x] = ArenaAffinePixel(px, py, true, size, wrap, extendFloor, extendBands, screen, chars,
                                      inWorld + x);
        }
    }
}

static void DrawAffineBg(int bg, int gy, uint16_t dispcnt) {
    int a = bg - 2;
    uint16_t cnt = IO16(0x08 + bg * 2);
    int16_t pa = (int16_t)IO16(0x20 + a * 0x10);
    int16_t pc = (int16_t)IO16(0x24 + a * 0x10);
    const uint8_t* chars = VRAM8 + ((cnt >> 2) & 3) * 0x4000;
    const uint8_t* screen = VRAM8 + ((cnt >> 8) & 31) * 0x800;
    int size = 128 << (cnt >> 14);
    int tiles = size >> 3;
    int wrap = (cnt >> 13) & 1;
    uint16_t* out = sBgLine[bg];
    int x, w = gPortScreen.width;
    int mosaic = (cnt >> 6) & 1;
    int mosH = mosaic ? (IO16(0x4C) & 15) + 1 : 1;
    int mosV = mosaic ? ((IO16(0x4C) >> 4) & 15) + 1 : 1;
    int32_t refX = sAffX[a], refY = sAffY[a];
    const int origin = gPortScreen.originX;
    const uint16_t* const palette = PLTT16;
    uint8_t* const inWorld = sInWorld;
    int32_t rx, ry;

    (void)dispcnt;
    if (mosV > 1) {
        if (MosaicBlockStart(a, gy, mosV)) {
            sMosAffX[a] = refX;
            sMosAffY[a] = refY;
        }
        refX = sMosAffX[a];
        refY = sMosAffY[a];
    }
    if (sAffineCanvas[bg - 2]) {
        DrawCanvasAffine(bg, gy, cnt, refX, refY, pa, pc, mosH);
        return;
    }
    if (bg == 2 && sEffectFill) {
        DrawFillAffine(bg, cnt, refX, refY, pa, pc, mosH);
        return;
    }
    if (pa == 256 && pc == 0 && mosH == 1 &&
        !(sHalloweenFloor && gy >= GBA_SCREEN_H && (refY >> 8) >= 512 && size == 512 &&
          ((cnt >> 2) & 3) == 0 && ((cnt >> 8) & 31) == 12)) {
        DrawStraightAffine(bg, gy, cnt, refX, refY);
        return;
    }
    const int first = SDL_clamp(origin + sLeft, 0, w);
    const int end = SDL_clamp(origin + sRight, first, w);
    const bool arena = ((cnt >> 2) & 3) == 0 && ((cnt >> 8) & 31) == 12 && size >= 512;
    const bool extendFloor = arena && sBattleView && gPortScreen.wide && gy >= GBA_SCREEN_H;
    const bool extendBands = arena && sBattleView && sArenaBands[1];
    const bool singleCopy = AffineSingleCopy(bg);
    const int firstSource = refX >> 8;
    const int lastSource = (refX + (int32_t)pa * (GBA_SCREEN_W - 1)) >> 8;
    for (x = 0; x < first; x++) out[x] = TRANSPARENT;
    for (x = end; x < w; x++) out[x] = TRANSPARENT;
    rx = refX + (int32_t)pa * (first - origin);
    ry = refY + (int32_t)pc * (first - origin);
    if (first < end && mosH == 1 && !extendFloor && !extendBands && !singleCopy) {
        const int last = end - first - 1;
        const int limit = size << 8;
        const bool inside = (unsigned)rx < (unsigned)limit && (unsigned)ry < (unsigned)limit &&
                            (unsigned)(rx + (int32_t)pa * last) < (unsigned)limit &&
                            (unsigned)(ry + (int32_t)pc * last) < (unsigned)limit;
        if (wrap || inside) {
            const int mask = size - 1;
            memset(inWorld + first, 1, end - first);
            for (x = first; x < end; x++, rx += pa, ry += pc) {
                const int px = (rx >> 8) & mask;
                const int py = (ry >> 8) & mask;
                const unsigned tile = screen[(py >> 3) * tiles + (px >> 3)];
                const unsigned index = chars[tile * 64 + (py & 7) * 8 + (px & 7)];
                out[x] = index ? (palette[index] & 0x7FFF) : TRANSPARENT;
            }
            return;
        }
    }
    const int mosaicOffset = mosH == 1 ? 0 : (((first - origin) % mosH) + mosH) % mosH;
    const char* colorSpans;
    PORT_ENV_ONCE(colorSpans, PortTunedEnv, "KHCOM_PPU_AFFINE_COLOR_SPANS");
    if (colorSpans && mosH > 1 && !extendBands && !extendFloor) {
        /* A mosaic block and its viewport classification share one sample.
           Split the block when it crosses either edge of the native picture. */
        int sampleEnd = first + mosH - mosaicOffset;
        int32_t sampleX = rx - (int32_t)pa * mosaicOffset;
        int32_t sampleY = ry - (int32_t)pc * mosaicOffset;
        for (x = first; x < end;) {
            const int gx = x - origin;
            const bool margin = gx < 0 || gx >= GBA_SCREEN_W;
            if (x == sampleEnd) {
                sampleEnd += mosH;
                sampleX += (int32_t)pa * mosH;
                sampleY += (int32_t)pc * mosH;
            }
            int stop = PPU_MIN(end, sampleEnd);
            if (gx < 0) stop = PPU_MIN(stop, origin);
            else if (!margin) stop = PPU_MIN(stop, origin + GBA_SCREEN_W);
            int px = sampleX >> 8, py = sampleY >> 8;
            uint16_t color = TRANSPARENT;
            if (!singleCopy || !margin || AffineCopyShown(px, firstSource, lastSource, size)) {
                if (wrap || (margin && size >= 512 && (unsigned)py < (unsigned)size))
                    px &= size - 1;
                if (wrap)
                    py &= size - 1;
                if ((unsigned)px < (unsigned)size && (unsigned)py < (unsigned)size) {
                    const unsigned tile = screen[(py >> 3) * tiles + (px >> 3)];
                    const unsigned index = chars[tile * 64 + (py & 7) * 8 + (px & 7)];
                    color = index ? palette[index] & 0x7FFF : TRANSPARENT;
                    memset(inWorld + x, 1, stop - x);
                }
            }
            while (x < stop) out[x++] = color;
        }
        return;
    }
    if (sArenaFast && mosH == 1 && !singleCopy && !(extendFloor && sHalloweenFloor)) {
        DrawArenaAffineRow(out, inWorld, first, end, origin, rx, ry, pa, pc, size, wrap, extendFloor,
                           extendBands, screen, chars);
        return;
    }
    int mosaicEnd = first + mosH - mosaicOffset;
    int32_t mosaicX = rx - (int32_t)pa * mosaicOffset;
    int32_t mosaicY = ry - (int32_t)pc * mosaicOffset;
    for (x = first; x < end; x++, rx += pa, ry += pc) {
        const int gx = x - origin;
        const bool margin = gx < 0 || gx >= GBA_SCREEN_W;
        int px, py;
        int tile, ci;

        if (mosH > 1) { /* every block of mosH pixels shows its first one */
            if (x == mosaicEnd) {
                mosaicX = rx;
                mosaicY = ry;
                mosaicEnd += mosH;
            }
            px = mosaicX >> 8;
            py = mosaicY >> 8;
        } else {
            px = rx >> 8;
            py = ry >> 8;
        }

        /* Outside the original picture, continue the bottom of the arena
           in texture space. Composition still handles palette zero, fades,
           masks and sprites normally; no framebuffer colours are guessed. */
        if (extendFloor && py >= size) {
            if (!(sHalloweenFloor && size == 512 && PortHalloweenFloorSource(&px, &py)))
                py = size - 1;
        }
        /* Continue authored arena ornaments only in the wide margins. The
           original hardware viewport, camera and collision remain exact.
           Reflecting each short side band joins its edge without bringing
           padding or unique centre landmarks into the added view. */
        if (extendBands && margin && py >= 0 && py < size) {
            if (px < sArenaBands[0])
                px = ArenaBandPixel(sArenaBands[0] - 1 - px,
                                    sArenaBands[2], sArenaBands[3], 0);
            else if (px >= sArenaBands[1])
                px = ArenaBandPixel(px - sArenaBands[1],
                                    sArenaBands[4], sArenaBands[5], 1);
        }
        if (singleCopy && margin && !AffineCopyShown(px, firstSource, lastSource, size)) {
            out[x] = TRANSPARENT;
            continue;
        }
        if (wrap) {
            px &= size - 1;
            py &= size - 1;
        } else if ((px < 0 || px >= size) && py >= 0 && py < size && size >= 512 && margin) {
            /* wide margins of a battle arena: the stage repeats sideways
               instead of ending in the void */
            px &= size - 1;
        } else if (px < 0 || py < 0 || px >= size || py >= size) {
            out[x] = TRANSPARENT;
            continue;
        }
        inWorld[x] = 1;
        tile = screen[(py >> 3) * tiles + (px >> 3)];
        ci = chars[tile * 64 + (py & 7) * 8 + (px & 7)];
        out[x] = ci ? (palette[ci] & 0x7FFF) : TRANSPARENT;
    }
}

static void DrawBitmapBg(int mode, int gy, uint16_t dispcnt) {
    int16_t pa = (int16_t)IO16(0x20);
    int16_t pc = (int16_t)IO16(0x24);
    uint16_t* out = sBgLine[2];
    int x, w = gPortScreen.width;
    int bw = (mode == 5) ? 160 : 240;
    int bh = (mode == 5) ? 128 : 160;
    uint32_t page = (mode != 3 && (dispcnt & 0x10)) ? 0xA000 : 0;
    int mosaic = (IO16(0x0C) >> 6) & 1;
    int mosH = mosaic ? (IO16(0x4C) & 15) + 1 : 1;
    int mosV = mosaic ? ((IO16(0x4C) >> 4) & 15) + 1 : 1;
    int32_t refX = sAffX[0], refY = sAffY[0], rx, ry;

    /* Bitmap modes use BG2's affine engine, including its screen-space
       mosaic. Reuse the first line's reference point within each block. */
    if (mosV > 1) {
        if (MosaicBlockStart(0, gy, mosV)) {
            sMosAffX[0] = refX;
            sMosAffY[0] = refY;
        }
        refX = sMosAffX[0];
        refY = sMosAffY[0];
    }
    rx = refX + (int32_t)pa * (-gPortScreen.originX);
    ry = refY + (int32_t)pc * (-gPortScreen.originX);

    for (x = 0; x < w; x++, rx += pa, ry += pc) {
        int gx = x - gPortScreen.originX;
        int px = rx >> 8, py = ry >> 8;

        if (mosH > 1) {
            int first = gx - ((gx % mosH) + mosH) % mosH;
            px = (refX + (int32_t)pa * first) >> 8;
            py = (refY + (int32_t)pc * first) >> 8;
        }

        if (gx < sLeft || gx >= sRight || px < 0 || py < 0 || px >= bw || py >= bh) {
            out[x] = TRANSPARENT;
            continue;
        }
        if (mode == 4) {
            int ci = VRAM8[page + py * 240 + px];
            out[x] = ci ? (PLTT16[ci] & 0x7FFF) : TRANSPARENT;
        } else {
            out[x] = *(const uint16_t*)(VRAM8 + page + (py * bw + px) * 2) & 0x7FFF;
        }
    }
}

/* ---- sprites --------------------------------------------------------------- */

static const uint8_t sObjSize[3][4][2] = {
    { { 8, 8 }, { 16, 16 }, { 32, 32 }, { 64, 64 } },
    { { 16, 8 }, { 32, 8 }, { 32, 16 }, { 64, 32 } },
    { { 8, 16 }, { 8, 32 }, { 16, 32 }, { 32, 64 } },
};

/* Where an HD glyph's coverage is checked: a pixel of the glyph's own ink, the one nearest (4, 6). A fixed (4, 6)
   falls in the gap of letters such as V or T, where the sprite shows whatever lies behind it, so the glyph was
   taken for covered whenever that changed (the level-up message flickered while its effect animated). */
static void GlyphInkPoint(int i, int* dx, int* dy) {
    uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1), a2 = OamAttr(i, 2);
    int shape = a0 >> 14, w, h, x, y, best = 1 << 30;
    int mapping1d = (IO16(0) >> 6) & 1, tile = a2 & 0x3FF;

    *dx = 4;
    *dy = 6;
    if (shape == 3 || (a0 & 0x2000) || (a0 & 0x100)) /* 8bpp or affine: keep the old point */
        return;
    w = sObjSize[shape][a1 >> 14][0];
    h = sObjSize[shape][a1 >> 14][1];
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            int t = mapping1d ? tile + (y >> 3) * (w >> 3) + (x >> 3) : tile + (y >> 3) * 32 + (x >> 3);
            uint8_t b = VRAM8[0x10000 + ((t * 32 + (y & 7) * 4 + ((x & 7) >> 1)) & 0x7FFF)];
            int sx = (a1 & 0x1000) ? w - 1 - x : x, sy = (a1 & 0x2000) ? h - 1 - y : y;
            int d = (sx - 4) * (sx - 4) + (sy - 6) * (sy - 6);
            if (((x & 1) ? b >> 4 : b & 15) && d < best) {
                best = d;
                *dx = sx;
                *dy = sy;
            }
        }
}

/* Whether the sprite on top at a glyph's ink point hides HD glyph i. Another HD glyph does not: its pixels are
   replaced by the outline font, and the cartridge's proportional text lets neighbouring letter sprites overlap
   (the V of a level-up message covered part of the T next to it, so the T came and went as OAM order changed). */
static int ObjCoversGlyph(uint16_t occ, int prio, int i) {
    return occ < prio * PORT_OAM_CAPACITY + i && !HdTextGlyph(occ & PORT_OAM_SLOT_MASK);
}

/* Actors that wait beyond the cartridge's camera (event 097, Preliminar 112 / 120): a sprite is hidden only while it
   has not yet come into the 240x160 frame and lies wholly outside it. Once it has been in, it draws whole, also as it
   walks out into the wide view; one crossing the frame's edge is never cut (user 25/10: Agrabah's barrels lost half,
   Sora and friends vanished leaving). Reset per scene (PortPpuRender). */
static unsigned char sActorEntered[PORT_OAM_CAPACITY];
static unsigned sStagedActorFirstSeen[6];
static unsigned char sStagedActorEntered[6]; /* Roles 0..2 existing actors, 3 Hook, 4 Jiminy, 5 Maleficent. */
static int sActorSceneKey = -1;
static unsigned sActorSceneFrames;

/* Track 4's human Maleficent and her ground-level shadow share the exact
 * emitted SpriteEntry origin (z == groundZ == 0 throughout event 130).
 * Never infer ownership from a nearby actor or a recycled OAM slot. */
static int Preliminar130Shadow(int i) {
    int j;
    if (!sOamTag[i].anchorValid) return 0;
    for (j=0;j<OamCount();j++) {
        if (sOamHd[j].palette!=gMarefPalette || sOamTag[j].screen ||
            sOamTag[j].hud || sOamTag[j].text || !sOamTag[j].anchorValid) continue;
        if (sOamTag[i].anchorX==sOamTag[j].anchorX &&
            sOamTag[i].anchorY==sOamTag[j].anchorY) return 1;
    }
    return 0;
}

#define ACTOR_PARKED 16
/* PrepareParkedActors: this frame's sprites that wait out of sight (ACTOR_PARKED), or dissolving (1..15 of 16) */
static uint8_t sActorParked[PORT_OAM_CAPACITY];
static int sActorParkedAny;
static uint8_t sActorCome[PORT_OAM_CAPACITY]; /* one a script puts there at once (SCENE_WALK_APPEAR) */
static uint8_t sActorForms[PORT_OAM_CAPACITY]; /* and while it forms, the part in the GBA picture too */
/* Flowers of 190 that stand past the GBA picture: the cards' graphics are loaded over theirs, which the cartridge no longer shows */
static uint8_t sStillTiles[4][64 * 32];
static const uint8_t* sObjStill[PORT_OAM_CAPACITY];
static int sObjStillAny;
/* ApplySceneWalks: how far each sprite is drawn from its place, past the picture (port_scene_voids.h, kSceneWalks) */
static int16_t sActorPush[PORT_OAM_CAPACITY][2];
static int sActorPushAny;
static uint8_t sActorAway[PORT_OAM_CAPACITY]; /* SCENE_WALK_ONWARD: drawn by DrawFadeGhosts instead */
static uint8_t sActorStays[PORT_OAM_CAPACITY]; /* SCENE_WALK_FIXED: the border of the view may cut it */
static uint8_t sActorFront[PORT_OAM_CAPACITY]; /* SCENE_WALK_FRONT: before the scenery, out of the GBA picture */
static uint8_t sActorLeave[PORT_OAM_CAPACITY]; /* SCENE_WALK_FADE: it dissolves as it goes (FadeActors) */

/* The scene map's pixel at the picture's corner. */
static int SceneCamera(int* x, int* y) {
    int b;
    for (b = 3; b > 1; b--) {
        const BgLatch* l = &sBgLatch[b];
        if (!l->valid) continue;
        *x = l->x + (IO16(0x10 + b * 4) & 0x1FF) - l->hofs;
        *y = l->y + (IO16(0x12 + b * 4) & 0x1FF) - l->vofs;
        return 1;
    }
    return 0;
}

static int ObjInPictureBy(int i, int inset) {
    const uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1);
    const int shape = a0 >> 14, size = a1 >> 14, dbl = ((a0 >> 8) & 3) == 3;
    int x = a1 & 0x1FF, y = a0 & 0xFF, w, h;
    if (shape == 3 || ((a0 >> 8) & 3) == 2) return 0;
    w = sObjSize[shape][size][0] << dbl;
    h = sObjSize[shape][size][1] << dbl;
    if ((sOamExt[i].x & 0x1FF) == x && (sOamExt[i].y & 0xFF) == y) {
        x = sOamExt[i].x;
        y = sOamExt[i].y;
    } else {
        if (y >= sBottom) y -= 256;
        if (x >= sRight) x -= 512;
    }
    return x < GBA_SCREEN_W - inset && x + w > inset && y < GBA_SCREEN_H - inset && y + h > inset;
}

static int ObjInPicture(int i) {
    return ObjInPictureBy(i, 0);
}

/* An actor is all the sprites that share its origin: seen whole, or not at all. */
static int ActorInPictureBy(int i, int inset) {
    int j;
    for (j = 0; j < OamCount(); j++)
        if (sOamTag[j].anchorValid && sOamTag[j].anchorX == sOamTag[i].anchorX &&
            sOamTag[j].anchorY == sOamTag[i].anchorY && ObjInPictureBy(j, inset)) return 1;
    return 0;
}

static int ActorInPicture(int i) {
    return ActorInPictureBy(i, 0);
}

/* Whether the GBA picture shows any of the actor: its sprites may reach into it with nothing but their blank rim. */
static int ActorInkInPicture(int i) {
    const int mapping1d = (IO16(0) >> 6) & 1;
    int j;
    for (j = 0; j < OamCount(); j++) {
        const uint16_t a0 = OamAttr(j, 0), a1 = OamAttr(j, 1), a2 = OamAttr(j, 2);
        const int shape = a0 >> 14;
        int x = a1 & 0x1FF, y = a0 & 0xFF, w, h, sx, sy;
        if (!sOamTag[j].anchorValid || sOamTag[j].anchorX != sOamTag[i].anchorX || sOamTag[j].anchorY != sOamTag[i].anchorY ||
            !ObjInPictureBy(j, 0)) continue;
        if ((a0 & 0x2100) || shape == 3) return 1; /* turned, scaled or 8bpp: by its box */
        w = sObjSize[shape][a1 >> 14][0];
        h = sObjSize[shape][a1 >> 14][1];
        if ((sOamExt[j].x & 0x1FF) == x && (sOamExt[j].y & 0xFF) == y) x = sOamExt[j].x, y = sOamExt[j].y;
        else {
            if (y >= sBottom) y -= 256;
            if (x >= sRight) x -= 512;
        }
        for (sy = SDL_max(0, -y); sy < h && y + sy < GBA_SCREEN_H; sy++)
            for (sx = SDL_max(0, -x); sx < w && x + sx < GBA_SCREEN_W; sx++) {
                const int tx = (a1 & 0x1000) ? w - 1 - sx : sx, ty = (a1 & 0x2000) ? h - 1 - sy : sy;
                const int t = (a2 & 0x3FF) + (ty >> 3) * (mapping1d ? w >> 3 : 32) + (tx >> 3);
                const uint8_t b = VRAM8[0x10000 + ((t * 32 + (ty & 7) * 4 + ((tx & 7) >> 1)) & 0x7FFF)];
                if ((tx & 1) ? b >> 4 : b & 15) return 1;
            }
    }
    return 0;
}

static int WorldActor(int i) {
    const SpriteTag* t = &sOamTag[i];
    return t->anchorValid && !t->screen && !t->hud && !t->text && !t->docked;
}

/* Nothing of the scene's layers at a point of the picture's surroundings: past the room its canvas draws. */
static int SceneEmptyAt(int gx, int gy) {
    int b, layers = 0, canvases = 0;
    for (b = 1; b < 4; b++) {
        const BgLatch* l = &sBgLatch[b];
        const uint16_t cnt = IO16(8 + b * 2);
        const uint8_t* tile;
        int wx, wy, entry = -1, i;
        if (!l->valid) continue;
        layers++;
        wx = l->x + gx + (IO16(0x10 + b * 4) & 0x1FF) - l->hofs;
        wy = l->y + gy + (IO16(0x12 + b * 4) & 0x1FF) - l->vofs;
        if (sCanvas[b]) {
            const PortCanvasView* v = sCanvas[b];
            const int cell = PortCanvasCell(v, wx >> 3, wy >> 3), kind = cell < 0 ? CANVAS_EMPTY : v->kind[cell];
            canvases++;
            if (kind == CANVAS_EMPTY) continue;
            if (kind == CANVAS_TILE) entry = v->cells[cell];
            else if (kind != CANVAS_MAP) return 0;
        }
        if (entry < 0) entry = WorldEntry(l, wx, wy);
        if (entry < 0) continue;
        tile = VRAM8 + ((cnt >> 2) & 3) * 0x4000 + (entry & 1023) * 32;
        if ((cnt & 0x80) || tile + 32 > VRAM8 + 0x10000) return 0;
        /* blank, or the plain black some maps (066) are filled with round the room, also while a flash lightens it */
        if (tile[0] & 15) {
            const int c = PLTT16[(entry >> 12) * 16 + (tile[0] & 15)] & 0x7FFF;
            if ((c & 31) > 12 || c != (c & 31) * 0x421) return 0;
        }
        for (i = 0; i < 32; i++)
            if (tile[i] != (tile[0] & 15) * 17) return 0;
    }
    return layers && canvases;
}

/* The table, or the one of KHCOM_WALKS="event,x,y,dx,dy,length,kind,from,to;..." (to adjust it without compiling). */
#define SCENE_WALKS 48
static const PortSceneWalk* SceneWalks(int* count) {
    static PortSceneWalk own[SCENE_WALKS];
    static int n = -1;
    if (n < 0) {
        const char* s = SDL_getenv("KHCOM_WALKS");
        n = 0;
        while (s && *s && n < SCENE_WALKS) {
            int v[9];
            if (sscanf(s, "%d,%d,%d,%d,%d,%d,%d,%d,%d", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7, v + 8) == 9)
                own[n++] = (PortSceneWalk){ (short)v[0], (short)v[1], (short)v[2], (short)v[3], (short)v[4],
                                            (short)v[5], (short)v[6], (short)v[7], (short)v[8] };
            s = strchr(s, ';');
            if (s) s++;
        }
    }
    *count = n ? n : (int)(sizeof(kSceneWalks) / sizeof(kSceneWalks[0]));
    return n ? own : kSceneWalks;
}

/* How far along the walk's direction the whole actor (every sprite of i's origin) is past the view. */
static int WalkOutDistance(int i, int dx, int dy) {
    int j, x0 = 9999, y0 = 9999, x1 = -9999, y1 = -9999, need = 1 << 24;
    for (j = 0; j < OamCount(); j++) {
        const uint16_t a0 = OamAttr(j, 0), a1 = OamAttr(j, 1);
        const int shape = a0 >> 14, size = a1 >> 14, dbl = ((a0 >> 8) & 3) == 3;
        int x = a1 & 0x1FF, y = a0 & 0xFF;
        if (!sOamTag[j].anchorValid || sOamTag[j].anchorX != sOamTag[i].anchorX || sOamTag[j].anchorY != sOamTag[i].anchorY ||
            shape == 3 || ((a0 >> 8) & 3) == 2) continue;
        if ((sOamExt[j].x & 0x1FF) == x && (sOamExt[j].y & 0xFF) == y) x = sOamExt[j].x, y = sOamExt[j].y;
        else {
            if (y >= sBottom) y -= 256;
            if (x >= sRight) x -= 512;
        }
        x0 = PPU_MIN(x0, x); y0 = PPU_MIN(y0, y);
        x1 = SDL_max(x1, x + (sObjSize[shape][size][0] << dbl)); y1 = SDL_max(y1, y + (sObjSize[shape][size][1] << dbl));
    }
    /* the first edge it passes; in 1/256 of the direction's own length */
    if (dx < 0) need = PPU_MIN(need, (x1 - sLeft) * 256 / -dx);
    if (dx > 0) need = PPU_MIN(need, (sRight - x0) * 256 / dx);
    if (dy < 0) need = PPU_MIN(need, (y1 - sTop) * 256 / -dy);
    if (dy > 0) need = PPU_MIN(need, (sBottom - y0) * 256 / dy);
    return SDL_max(need, 0);
}

static int ActorShadowTiles(int i) {
    const void* t = sOamHd[i].tiles;
    return t == gBtlShadowTiles || t == gBtlShadowSmallTiles || t == gBtlShadowLargeTiles;
}

/* What an actor outside the GBA picture looks like, kept to draw it when the game no longer does (FadeActors). */
#define ACTOR_FADE 16
#define FADE_TRACKS 24
#define FADE_PARTS 12
#define FADE_TILES 160
typedef struct FadePart {
    int16_t x, y, pa, pb, pc, pd; /* on the map */
    uint16_t a0, a1, a2, tile;
} FadePart;
typedef struct FadeTrack {
    const void* palette;
    int x, y, level, age, live, matched, seen, parts, tiles, edge, echo;
    FadePart part[FADE_PARTS];
    uint16_t colours[FADE_PARTS][16];
    uint8_t vram[FADE_TILES * 32];
    int come;         /* it forms where a script put it at once */
    int still, whole; /* frames in one place, the camera too; it has been wholly in the view */
    int held;         /* the border cuts it where it stands, whatever its breathing does to its size */
    int vx, vy, rest; /* its last move on the map, and the frames since */
} FadeTrack;
static FadeTrack sFade[FADE_TRACKS];
static int sFadeGhosts, sFadeCamX, sFadeCamY;

/* Keeps what the actor looks like, for when it is gone. */
static void KeepFadeParts(FadeTrack* t, int first, int camX, int camY) {
    int j;
    t->parts = t->tiles = 0;
    if ((IO16(0) & 7) >= 3) return;
    for (j = first; j < OamCount(); j++) {
        const uint16_t a0 = OamAttr(j, 0), a1 = OamAttr(j, 1), a2 = OamAttr(j, 2);
        const int shape = a0 >> 14, size = a1 >> 14, mode = (a0 >> 10) & 3;
        int tiles, row, wide, x = a1 & 0x1FF, y = a0 & 0xFF;
        FadePart* q;
        if (!sOamTag[j].anchorValid || sOamTag[j].anchorX != sOamTag[first].anchorX ||
            sOamTag[j].anchorY != sOamTag[first].anchorY || shape == 3 || ((a0 >> 8) & 3) == 2) continue;
        wide = sObjSize[shape][size][0] >> 3;
        tiles = wide * (sObjSize[shape][size][1] >> 3);
        if ((a0 & 0x2000) || mode > 1 || sMainHdPart[j] || t->parts == FADE_PARTS || t->tiles + tiles > FADE_TILES) {
            t->parts = 0; /* not one this can draw again whole */
            return;
        }
        if ((sOamExt[j].x & 0x1FF) == x && (sOamExt[j].y & 0xFF) == y) x = sOamExt[j].x, y = sOamExt[j].y;
        else {
            if (y >= sBottom) y -= 256;
            if (x >= sRight) x -= 512;
        }
        q = &t->part[t->parts];
        q->x = (int16_t)(camX + x + (sActorPushAny ? sActorPush[j][0] : 0));
        q->y = (int16_t)(camY + y + (sActorPushAny ? sActorPush[j][1] : 0));
        q->a0 = a0; q->a1 = a1; q->a2 = a2;
        q->tile = (uint16_t)t->tiles;
        if (a0 & 0x100) {
            const uint16_t* m = OAM16 + ((a1 >> 9) & 31) * 16;
            q->pa = (int16_t)m[3]; q->pb = (int16_t)m[7]; q->pc = (int16_t)m[11]; q->pd = (int16_t)m[15];
        }
        for (row = 0; row < tiles / wide; row++) {
            const int from = (a2 & 0x3FF) + row * ((IO16(0) & 0x40) ? wide : 32);
            if (from + wide > 1024) { t->parts = 0; return; }
            memcpy(t->vram + (t->tiles + row * wide) * 32, VRAM8 + 0x10000 + from * 32, (size_t)wide * 32);
        }
        memcpy(t->colours[t->parts], PLTT16 + 256 + (a2 >> 12) * 16, 32);
        t->tiles += tiles;
        t->parts++;
    }
}

/* SCENE_WALK_ONWARD: an actor that runs out of the GBA picture and stops there, just past it. Its last strides are
   kept, and once it stops they are drawn over and over, at its own pace, until it is out of the wide view too. */
#define RUN_ACTORS 3
#define RUN_STRIDES 20
typedef struct RunTrack {
    FadeTrack stride[RUN_STRIDES]; /* every second frame */
    const void* palette;
    int count, period, x, y;
    unsigned frame;
} RunTrack;
static RunTrack sRun[RUN_ACTORS];
static int sRunCount, sRunShown;

static int SameStride(const RunTrack* run, int a, int b) {
    const FadeTrack* const p = &run->stride[a % RUN_STRIDES];
    const FadeTrack* const q = &run->stride[b % RUN_STRIDES];
    return p->parts == q->parts && p->tiles == q->tiles && memcmp(p->vram, q->vram, (size_t)p->tiles * 32) == 0;
}

static void RunOnward(const void* palette, int i, int ax, int ay, int camX, int camY, int there) {
    RunTrack* run;
    int j, n;
    for (n = 0; n < sRunCount && sRun[n].palette != palette; n++) ;
    if (n == sRunCount) {
        if (there || n == RUN_ACTORS) return;
        sRun[sRunCount++].palette = palette;
        sRun[n].count = sRun[n].period = 0;
    }
    run = &sRun[n];
    if (!run->period && (ax != run->x || ay != run->y || !run->count)) {
        if (!run->count || sActorSceneFrames >= run->frame + 2) {
            FadeTrack* const t = &run->stride[run->count % RUN_STRIDES];
            KeepFadeParts(t, i, camX, camY);
            if (!t->parts) return;
            t->x = ax;
            t->y = ay;
            t->level = ACTOR_FADE;
            run->count++;
            run->frame = sActorSceneFrames;
            run->x = ax;
            run->y = ay;
        }
        return;
    }
    if (!there || ActorInkInPicture(i)) return;
    if (!run->period) { /* it has stopped: where did its last two strides come before? */
        const int last = run->count - 1, most = PPU_MIN(run->count, RUN_STRIDES) - 2;
        int same = 1;
        if (sActorSceneFrames < run->frame + 3) return;
        for (n = 1; n <= most && !run->period; n++) {
            same &= SameStride(run, last, last - n);
            if (!same && SameStride(run, last, last - n) && SameStride(run, last - 1, last - 1 - n)) run->period = n;
        }
        if (!run->period) run->period = most > 0 ? most : -1;
        if (FrameEnv("KHCOM_ACTORLOG"))
            PortLog("actor onward %04x: %d,%d strides %d period %d frame %u", (unsigned)((uintptr_t)palette & 0xFFFF), ax, ay, run->count, run->period, sActorSceneFrames);
    }
    if (run->period < 0) return;
    for (n = 0; n < PPU_MIN(run->count, RUN_STRIDES); n++) /* the scene fades to black by its palettes */
        for (j = 0; j < run->stride[n].parts; j++)
            memcpy(run->stride[n].colours[j], PLTT16 + 256 + (run->stride[n].part[j].a2 >> 12) * 16, 32);
    for (j = i; j < OamCount(); j++)
        if (sOamTag[j].anchorValid && sOamTag[j].anchorX == sOamTag[i].anchorX && sOamTag[j].anchorY == sOamTag[i].anchorY)
            sActorAway[j] = 1;
    sRunShown |= 1 << (int)(run - sRun);
}

/* Actors whose place outside the GBA picture is inside the wide one: they come from past the view's edge and leave
   through it, along their own way, instead of standing there or being gone at once. Only what is drawn moves, and
   never while any part of the actor is in the GBA picture. */
static void ApplySceneWalks(int camX, int camY) {
    static struct { const void* palette; int seen; unsigned start; } state[SDL_max(SCENE_WALKS, sizeof(kSceneWalks) / sizeof(kSceneWalks[0]))];
    static int lastScene = -2;
    static unsigned lastFrames;
    static uint8_t done[PORT_OAM_CAPACITY];
    int i, j, k, count, here = 0;
    const int clock = PortEventFrame();
    const PortSceneWalk* walks = SceneWalks(&count);
    if (lastScene != sActorSceneKey || sActorSceneFrames < lastFrames) memset(state, 0, sizeof(state)), sRunCount = 0;
    lastScene = sActorSceneKey;
    lastFrames = sActorSceneFrames;
    for (k = 0; k < count; k++) here |= walks[k].event == SceneNumber(sActorSceneKey);
    if (!here) return;
    memset(sActorPush, 0, sizeof(sActorPush));
    memset(done, 0, sizeof(done));
    for (k = 0; k < count; k++) {
        if (walks[k].event != SceneNumber(sActorSceneKey) || !state[k].palette) continue;
        for (i = 0; i < OamCount(); i++)
            if (WorldActor(i) && sOamHd[i].palette == state[k].palette && ObjInPicture(i)) state[k].seen = 1;
    }
    for (i = 0; i < OamCount(); i++) {
        int body = -1, ax, ay;
        if (done[i] || !WorldActor(i)) continue;
        for (j = i; j < OamCount(); j++)
            if (sOamTag[j].anchorValid && sOamTag[j].anchorX == sOamTag[i].anchorX && sOamTag[j].anchorY == sOamTag[i].anchorY) {
                done[j] = 1;
                if (body < 0 && !ActorShadowTiles(j)) body = j;
            }
        if (body < 0) continue;
        const int rim = ActorInPictureBy(i, 4); /* the blank rim of a sprite may still be in it */
        ax = camX + sOamTag[i].anchorX;
        ay = camY + sOamTag[i].anchorY;
        for (k = 0; k < count; k++) {
            const PortSceneWalk* v = &walks[k];
            const int len2 = v->dx * v->dx + v->dy * v->dy, len = (int)sqrtf(len2 * 65536.0f); /* 1/256 */
            const int rx = v->x - ax, ry = v->y - ay;
            /* the rest of the way to the place it waits or stops at, and how far off that way it is; in pixels */
            const int rest = (rx * v->dx + ry * v->dy) * 256 / len, off = abs(rx * v->dy - ry * v->dx) * 256 / len;
            int left, push, out, px, py;
            if (v->event != SceneNumber(sActorSceneKey)) continue;
            if (v->kind == SCENE_WALK_ONWARD) {
                if (clock >= v->from && (!v->to || clock < v->to) && rest < v->length && rest >= -4 && off <= 24)
                    RunOnward(sOamHd[body].palette, i, ax, ay, camX, camY, rest <= 4 && off <= 4);
                continue;
            }
            if (v->kind == SCENE_WALK_FIXED || v->kind == SCENE_WALK_FRONT) {
                uint8_t* const flag = v->kind == SCENE_WALK_FIXED ? sActorStays : sActorFront;
                if (clock < v->from || (v->to && clock >= v->to)) continue;
                if (v->kind == SCENE_WALK_FIXED ? abs(rx) > 3 || abs(ry) > 3 : rx < 0 || ry > 0 || (v->length && rx > v->length)) continue;
                for (j = i; j < OamCount(); j++)
                    if (sOamTag[j].anchorValid && sOamTag[j].anchorX == sOamTag[i].anchorX && sOamTag[j].anchorY == sOamTag[i].anchorY)
                        flag[j] = 1;
                continue;
            }
            if (v->kind == SCENE_WALK_APPEAR) {
                if (abs(rx) > v->length || abs(ry) > v->length || clock < v->from || clock >= v->to) continue;
                for (j = i; j < OamCount(); j++)
                    if (sOamTag[j].anchorValid && sOamTag[j].anchorX == sOamTag[i].anchorX && sOamTag[j].anchorY == sOamTag[i].anchorY)
                        sActorCome[j] = 1;
                continue;
            }
            if (rim && v->kind != SCENE_WALK_FADE) continue; /* one that fades keeps what the picture shows of it */
            if (v->kind == SCENE_WALK_FADE) {
                if (clock < v->from || (v->to && clock >= v->to) || rest >= v->length || rest < -4 || off > 10) continue;
                for (j = i; j < OamCount(); j++)
                    if (sOamTag[j].anchorValid && sOamTag[j].anchorX == sOamTag[i].anchorX && sOamTag[j].anchorY == sOamTag[i].anchorY)
                        sActorLeave[j] = 1;
                break;
            }
            if (v->kind >= SCENE_WALK_ARRIVE) { /* by the script's clock, where it stands: (x, y) */
                if (abs(rx) > 3 || abs(ry) > 3 || clock >= v->to) continue;
                if ((v->kind == SCENE_WALK_STAND || v->kind == SCENE_WALK_AWAY) && clock < v->from) continue;
                if (v->kind == SCENE_WALK_STAND) px = v->dx, py = v->dy;
                else {
                    out = WalkOutDistance(i, v->dx, v->dy) + 512 * 256 / len;
                    left = 256;
                    if (v->kind == SCENE_WALK_ARRIVE && clock >= v->from) {
                        /* two pixels a frame, or what the script leaves: its clock stops at a text, the walk does not */
                        const int frames = SDL_max(out / 256 * len / 256 / 2, 1);
                        if (!state[k].start) state[k].start = sActorSceneFrames;
                        left -= SDL_max((int)(sActorSceneFrames - state[k].start) * 256 / frames,
                                        (clock - v->from) * 256 / SDL_max(v->to - v->from, 1));
                        if (left <= 0) break;
                    }
                    push = (int)((int64_t)out * left / 256);
                    px = push * v->dx / 256;
                    py = push * v->dy / 256;
                }
                goto place;
            }
            if (rest >= v->length || rest < -64 || off > 10 ||
                (state[k].palette && state[k].palette != sOamHd[body].palette)) continue;
            if (v->kind != SCENE_WALK_LEAVE) {
                if (!state[k].palette) {
                    if (rest > 2 || rest < -2) continue; /* it is known by where it waits */
                    state[k].palette = sOamHd[body].palette;
                }
                if (state[k].seen) continue;
            }
            out = WalkOutDistance(i, v->dx, v->dy) + 512 * 256 / len;
            left = 256 - SDL_max(rest, 0) * 256 / v->length;
            push = (int)((int64_t)out * left * (left + 256) / (2 * 65536)); /* gently next to the picture */
            px = push * v->dx / 256;
            py = push * v->dy / 256;
            if (FrameEnv("KHCOM_ACTORLOG"))
                PortLog("actor walk %d: %d,%d rest %d out %d push %d view %d..%d %d..%d frame %u", k, ax, ay, rest, out, push,
                        sLeft, sRight, sTop, sBottom, sActorSceneFrames);
        place:
            for (j = i; j < OamCount(); j++)
                if (sOamTag[j].anchorValid && sOamTag[j].anchorX == sOamTag[i].anchorX && sOamTag[j].anchorY == sOamTag[i].anchorY) {
                    sActorPush[j][0] = (int16_t)px;
                    sActorPush[j][1] = (int16_t)py;
                }
            sActorPushAny = 1;
            break;
        }
    }
}

/* The engine drops sprites past the view; those a SCENE_WALK_STAND is about to bring in from farther off are kept. */
static void KeepFarActors(void) {
    static int kept;
    int k, count, keep = 0;
    const int clock = PortEventFrame();
    const PortSceneWalk* walks = SceneWalks(&count);
    if (gPortScreen.wide && !sEnvActorFrameOff && sActorSceneKey >= 0)
        for (k = 0; k < count && !keep; k++)
            keep = walks[k].kind == SCENE_WALK_STAND && walks[k].event == SceneNumber(sActorSceneKey) &&
                   clock >= walks[k].from - 8 && clock < walks[k].to;
    if (!keep && !kept) return;
    gPortViewRight = gPortScreen.width - gPortScreen.originX + (keep ? 128 : 0);
    gPortViewBottom = gPortScreen.height - gPortScreen.originY + (keep ? 128 : 0);
    kept = keep;
}

/* Actors that a script puts down, takes away or moves at once where only the wide view sees it dissolve in and out
   there, over ACTOR_FADE frames (KHCOM_ACTORFADE=off: at once, as before). Not sparks and dust, nor the images a quick
   one leaves behind. An actor is followed by its palette and by
   how near it is to where it was. One in the GBA picture is never touched, nor is one that comes in from past the view. */
/* Someone in the same colours still stands there: a trail, or a double; else it is the same one, moved. */
static int FadeStillThere(const FadeTrack* t, int camX, int camY) {
    int i;
    for (i = 0; i < OamCount(); i++)
        if (WorldActor(i) && !ActorShadowTiles(i) && sOamHd[i].palette == t->palette &&
            abs(camX + sOamTag[i].anchorX - t->x) < 33 && abs(camY + sOamTag[i].anchorY - t->y) < 33)
            return 1;
    return 0;
}

/* Scenery made of sprites (jars, barrels, mushrooms, pillars) has no shadow of its own, as everyone who walks does. */
static int ActorHasShadow(int i) {
    int j;
    for (j = 0; j < OamCount(); j++)
        if (sOamTag[j].anchorValid && abs(sOamTag[j].anchorX - sOamTag[i].anchorX) < 9 &&
            abs(sOamTag[j].anchorY - sOamTag[i].anchorY) < 9 && ActorShadowTiles(j)) return 1;
    return 0;
}

static void FadeActors(int camX, int camY) {
    static int lastScene = -2;
    static unsigned lastFrame;
    static uint8_t done[PORT_OAM_CAPACITY];
    const int log = FrameEnv("KHCOM_ACTORLOG") != NULL;
    const char* off = FrameEnv("KHCOM_ACTORFADE");
    int i, j, k, cut;
    sFadeGhosts = 0;
    if (off && strcmp(off, "off") == 0) return;
    cut = lastScene != sActorSceneKey || sActorSceneFrames < lastFrame || sActorSceneFrames > lastFrame + 2 ||
          sActorSceneFrames < 8 || abs(camX - sFadeCamX) > 24 || abs(camY - sFadeCamY) > 24;
    const int step = sActorSceneFrames != lastFrame; /* a picture drawn twice does not go on */
    const int panned = camX != sFadeCamX || camY != sFadeCamY;
    if (cut) for (k = 0; k < FADE_TRACKS; k++) sFade[k].live = 0;
    lastScene = sActorSceneKey;
    lastFrame = sActorSceneFrames;
    sFadeCamX = camX;
    sFadeCamY = camY;
    for (k = 0; k < FADE_TRACKS; k++) sFade[k].matched = 0;
    memset(done, 0, sizeof(done));
    for (i = 0; i < OamCount(); i++) {
        const void* key = NULL;
        int idle = 0;
        int x0 = 9999, y0 = 9999, x1 = -9999, y1 = -9999, best = -1, closest, inside, ax, ay, edge, moved = 0, leave, waits;
        FadeTrack* t;
        if (done[i] || !WorldActor(i)) continue;
        for (j = i; j < OamCount(); j++) {
            const uint16_t a0 = OamAttr(j, 0), a1 = OamAttr(j, 1);
            const int shape = a0 >> 14, size = a1 >> 14, dbl = ((a0 >> 8) & 3) == 3;
            int x = a1 & 0x1FF, y = a0 & 0xFF;
            if (!sOamTag[j].anchorValid || sOamTag[j].anchorX != sOamTag[i].anchorX || sOamTag[j].anchorY != sOamTag[i].anchorY)
                continue;
            done[j] = 1;
            if (shape == 3 || ((a0 >> 8) & 3) == 2) continue;
            /* 081 puts both waves of Shadows down beforehand: each comes in when it starts to walk */
            idle |= sActorSceneKey == EVENT_081_MONSTORO_E3 && sOamHd[j].palette == gEmy00Palette && sOamHd[j].tiles == gEmy00L00Tiles;
            if (!key || !ActorShadowTiles(j)) key = ActorShadowTiles(j) ? sOamHd[j].tiles : sOamHd[j].palette;
            if ((sOamExt[j].x & 0x1FF) == x && (sOamExt[j].y & 0xFF) == y) x = sOamExt[j].x, y = sOamExt[j].y;
            else {
                if (y >= sBottom) y -= 256;
                if (x >= sRight) x -= 512;
            }
            if (sActorPushAny) x += sActorPush[j][0], y += sActorPush[j][1];
            x0 = PPU_MIN(x0, x); y0 = PPU_MIN(y0, y);
            x1 = SDL_max(x1, x + (sObjSize[shape][size][0] << dbl)); y1 = SDL_max(y1, y + (sObjSize[shape][size][1] << dbl));
        }
        if (!key || (sActorParkedAny && sActorParked[i] == ACTOR_PARKED)) continue; /* one that waits unseen is not there */
        if (sActorAway[i]) { /* the one that runs on takes its place */
            if (!sActorParkedAny) memset(sActorParked, 0, sizeof(sActorParked)), sActorParkedAny = 1;
            for (j = i; j < OamCount(); j++) if (sActorAway[j]) sActorParked[j] = ACTOR_PARKED;
            for (k = 0; k < FADE_TRACKS; k++)
                if (sFade[k].palette == key && abs(sFade[k].x - camX - sOamTag[i].anchorX) < 33 &&
                    abs(sFade[k].y - camY - sOamTag[i].anchorY) < 33) sFade[k].live = 0;
            continue;
        }
        if (x1 - x0 <= 16 && y1 - y0 <= 16) continue;
        if (idle) sActorLeave[i] = 1;
        inside = x0 < GBA_SCREEN_W - 6 && x1 > 6 && y0 < GBA_SCREEN_H - 6 && y1 > 6; /* not by a blank rim */
        edge = x0 <= sLeft || x1 >= sRight || y0 <= sTop || y1 >= sBottom;
        ax = camX + sOamTag[i].anchorX + (sActorPushAny ? sActorPush[i][0] : 0);
        ay = camY + sOamTag[i].anchorY + (sActorPushAny ? sActorPush[i][1] : 0);
        /* someone the border of this view cuts: not scenery, which is simply there */
        waits = edge && !sActorStays[i] &&
                ((PPU_MIN(x1, sRight) - SDL_max(x0, sLeft)) * 5 < (x1 - x0) * 4 ||
                 (PPU_MIN(y1, sBottom) - SDL_max(y0, sTop)) * 5 < (y1 - y0) * 4) && ActorHasShadow(i);
        closest = inside ? 33 : 17; /* past the picture, a longer jump is the script putting it elsewhere */
        for (k = 0; k < FADE_TRACKS; k++) {
            const int d = SDL_max(abs(sFade[k].x - ax), abs(sFade[k].y - ay));
            if (sFade[k].live && !sFade[k].matched && sFade[k].palette == key && d < closest) closest = d, best = k;
        }
        /* one that darts on the way it was going (Ariel swims off so) is the same one, not another */
        for (k = 0; k < FADE_TRACKS && best < 0 && !inside; k++) {
            const FadeTrack* const f = &sFade[k];
            const int dx = ax - f->x, dy = ay - f->y;
            if (f->live && !f->matched && f->palette == key && f->level == ACTOR_FADE && f->rest < 12 &&
                SDL_max(abs(dx), abs(dy)) < 48 && dx * f->vx + dy * f->vy > 0) best = k;
        }
        if (best < 0) {
            for (k = 0; k < FADE_TRACKS && best < 0; k++) if (!sFade[k].live) best = k;
            if (best < 0) continue; /* a crowd: they are simply there */
            t = &sFade[best];
            t->live = 1;
            t->palette = key;
            t->age = t->seen = t->echo = t->still = t->whole = t->held = t->vx = t->vy = 0;
            t->rest = 1000;
            t->still = -1; /* this frame does not count */
            t->x = ax;
            t->y = ay;
            for (k = 0; k < FADE_TRACKS; k++)
                t->echo |= k != best && sFade[k].live && sFade[k].palette == key && abs(sFade[k].x - ax) < 64 &&
                           abs(sFade[k].y - ay) < 64 && (sFade[k].matched || FadeStillThere(&sFade[k], camX, camY));
            for (k = 0; k < FADE_TRACKS; k++) /* the script puts it elsewhere at once, as the cartridge shows: never two of it */
                if (k != best && sFade[k].live && !sFade[k].matched && sFade[k].palette == key && sFade[k].level == ACTOR_FADE && inside && !sActorCome[i] &&
                    !FadeStillThere(&sFade[k], camX, camY)) sFade[k].live = 0, moved = 1;
            /* across the border of the view: walking in shows a little of it first, more than that is out of nowhere */
            t->level = (cut && (inside || !waits || sActorSceneFrames >= 8)) || inside || moved || t->echo ||
                       (edge && (PPU_MIN(x1, sRight) - SDL_max(x0, sLeft) <= 10 || PPU_MIN(y1, sBottom) - SDL_max(y0, sTop) <= 10))
                       ? ACTOR_FADE : 0;
            t->come = sActorCome[i];
            if (t->come || (sActorLeave[i] && !inside)) t->level = 0;
            if (log && !t->level)
                PortLog("actor pop %d: %d,%d frame %u clock %d palette %04x", SceneNumber(sActorSceneKey), ax, ay,
                        sActorSceneFrames, PortEventFrame(), (unsigned)((uintptr_t)key & 0xFFFF));
        }
        t = &sFade[best];
        t->matched = 1;
        if (t->x != ax || t->y != ay || panned) t->still = 0;
        else if (step && t->still < 1000) t->still++;
        if (t->x != ax || t->y != ay) t->vx = ax - t->x, t->vy = ay - t->y, t->rest = 0;
        else if (step && t->rest < 1000) t->rest++;
        t->held = waits || (t->held && t->still);
        t->x = ax;
        t->y = ay;
        t->edge = edge;
        t->seen |= inside;
        if (!edge) t->whole = 1;
        /* one that waits there since the scene began, and has not come in yet: not until it moves. Never one that has been seen */
        leave = sActorLeave[i] || ((waits || t->held) && !sActorStays[i] && !t->whole && t->level < ACTOR_FADE && (t->still > 3 || t->age < 5));
        if (log && step && (waits || edge) && t->still == 21)
            PortLog("actor edge %d: %d,%d size %dx%d %s level %d clock %d", SceneNumber(sActorSceneKey), ax, ay, x1 - x0,
                    y1 - y0, ActorHasShadow(i) ? "someone" : "scenery", t->level, PortEventFrame());
        if (leave && !sActorLeave[i] && inside) {
            if (ActorInkInPicture(i)) leave = 0;
            else inside = 0;
        }
        if (sActorLeave[i]) inside = x0 < GBA_SCREEN_W - 16 && x1 > 16 && y0 < GBA_SCREEN_H - 16 && y1 > 16 &&
                                         ActorInkInPicture(i); /* not by the blank part of its box */
        if (step) {
            int wait = 0; /* one moved from here to there is gone from here first */
            t->age++;
            for (k = 0; k < FADE_TRACKS && !t->level; k++)
                wait |= sFade[k].live && !sFade[k].matched && !sFade[k].age && sFade[k].palette == key && sFade[k].parts;
            if (leave) t->level = SDL_max(t->level - 1, 0);
            else if (!wait) t->level = PPU_MIN(t->level + 1, ACTOR_FADE);
        }
        const int forms = t->come && t->level < ACTOR_FADE;
        if (!forms) t->come = 0;
        if (inside && !forms) t->level = ACTOR_FADE, t->parts = 0;
        else KeepFadeParts(t, i, camX, camY);
        if (t->level < ACTOR_FADE) {
            if (!sActorParkedAny) memset(sActorParked, 0, sizeof(sActorParked)), sActorParkedAny = 1;
            for (j = i; j < OamCount(); j++)
                if (sOamTag[j].anchorValid && sOamTag[j].anchorX == sOamTag[i].anchorX && sOamTag[j].anchorY == sOamTag[i].anchorY)
                    sActorForms[j] = (uint8_t)forms, sActorParked[j] = (uint8_t)SDL_max(sActorParked[j], !t->level && ActorInPicture(i) ? ACTOR_PARKED + 1 /* all but that rim */
                                                                            : ACTOR_PARKED - t->level * ACTOR_PARKED / ACTOR_FADE);
        }
    }
    for (k = 0; k < FADE_TRACKS; k++) {
        FadeTrack* t = &sFade[k];
        /* these scenes hold some actors back until they have been in the picture (DrawObjs) */
        const int staged = SceneNumber(sActorSceneKey) == 97 || SceneNumber(sActorSceneKey) == 112;
        if (!t->live || t->matched) continue;
        if (log && t->age && t->parts && !t->edge)
            PortLog("actor gone %d: %d,%d frame %u clock %d palette %04x age %d", SceneNumber(sActorSceneKey), t->x, t->y,
                    sActorSceneFrames, PortEventFrame(), (unsigned)((uintptr_t)t->palette & 0xFFFF), t->age);
        t->age = 0;
        if (step) t->level--;
        if (t->level <= 0 || !t->parts || t->edge || t->echo || (staged && !t->seen)) t->live = 0;
        else sFadeGhosts = 1;
    }
}

/* The actors on their way out of FadeActors, behind those that are there, and never over the GBA picture. */
static void DrawGhost(const FadeTrack* t, int gy, int dx, int dy, int front) {
    static const uint8_t kOrder[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    int n, sx;
    {
        for (n = 0; n < t->parts; n++) {
            const FadePart* q = &t->part[n];
            const int ow = sObjSize[q->a0 >> 14][q->a1 >> 14][0], oh = sObjSize[q->a0 >> 14][q->a1 >> 14][1];
            const int affine = (q->a0 >> 8) & 1, dbl = affine && (q->a0 & 0x200), bw = ow << dbl, bh = oh << dbl;
            const int ox = q->x + dx - sFadeCamX, line = gy - (q->y + dy - sFadeCamY);
            const int prio = PPU_MIN((q->a2 >> 10) & 3, front ? 1 : 3);
            if (line < 0 || line >= bh) continue;
            for (sx = 0; sx < bw; sx++) {
                const int gx = ox + sx, x = gx + gPortScreen.originX;
                int tx = (q->a1 & 0x1000) ? ow - 1 - sx : sx, ty = (q->a1 & 0x2000) ? oh - 1 - line : line, ci;
                if (gx < sLeft || gx >= sRight || x < 0 || x >= gPortScreen.width) continue;
                if (gx >= 0 && gx < GBA_SCREEN_W && gy >= 0 && gy < GBA_SCREEN_H) continue;
                if (affine) {
                    const int cx = sx - bw / 2, cy = line - bh / 2;
                    tx = ((q->pa * cx + q->pb * cy) >> 8) + ow / 2;
                    ty = ((q->pc * cx + q->pd * cy) >> 8) + oh / 2;
                    if (tx < 0 || ty < 0 || tx >= ow || ty >= oh) continue;
                }
                if (kOrder[(ty & 3) * 4 + (tx & 3)] >= t->level * 16 / ACTOR_FADE) continue;
                ci = t->vram[(q->tile + (ty >> 3) * (ow >> 3) + (tx >> 3)) * 32 + (ty & 7) * 4 + ((tx & 7) >> 1)];
                ci = (tx & 1) ? ci >> 4 : ci & 15;
                if (!ci || !(sObjLine[x] == TRANSPARENT || prio < sObjPrio[x])) continue;
                sLineHasObjects = 1;
                sObjLine[x] = t->colours[n][ci] & 0x7FFF;
                sObjPrio[x] = (uint8_t)prio;
                sObjIndex[x] = PORT_OAM_CAPACITY - 1;
                sObjSemi[x] = ((q->a0 >> 10) & 3) == 1;
            }
        }
    }
}

static void DrawFadeGhosts(int gy) {
    int k;
    for (k = 0; k < RUN_ACTORS; k++) {
        const RunTrack* const run = &sRun[k];
        const int last = run->count - 1, on = (int)(sActorSceneFrames - run->frame);
        const FadeTrack *from, *to;
        int turns;
        if (!(sRunShown >> k & 1)) continue;
        from = &run->stride[(last - run->period) % RUN_STRIDES];
        to = &run->stride[last % RUN_STRIDES];
        turns = (on / 2 - 1) / run->period + 1; /* what one turn of its strides covers, once more each time */
        DrawGhost(&run->stride[(last - run->period + 1 + (on / 2 - 1) % run->period) % RUN_STRIDES], gy,
                  turns * (to->x - from->x) + (on & 1) * (to->x - from->x) / (2 * run->period),
                  turns * (to->y - from->y) + (on & 1) * (to->y - from->y) / (2 * run->period), 1);
    }
    for (k = 0; k < FADE_TRACKS; k++)
        if (sFade[k].live && !sFade[k].matched) DrawGhost(&sFade[k], gy, 0, 0, 0);
}

static void ParkActors(void) {
    int i, k, x, y, here = 0;
    for (k = 0; k < (int)(sizeof(kSceneVoids) / sizeof(kSceneVoids[0])); k++) here |= kSceneVoids[k].event == SceneNumber(sActorSceneKey);
    for (k = 1; k < 4; k++) here |= sCanvas[k] != NULL;
    if (FrameEnv("KHCOM_ACTORLOG") && SceneCamera(&x, &y)) /* to fill port_scene_voids.h: who stands wholly outside, and where */
        for (i = 0; i < OamCount(); i++)
            if (WorldActor(i) && !ActorInPicture(i))
                PortLog("actor %d: %d,%d camera %d,%d frame %u clock %d palette %04x%s", SceneNumber(sActorSceneKey),
                        x + sOamTag[i].anchorX, y + sOamTag[i].anchorY, x, y, sActorSceneFrames, PortEventFrame(),
                        (unsigned)((uintptr_t)sOamHd[i].palette & 0xFFFF), ActorShadowTiles(i) ? " shadow" : "");
    if (!SceneCamera(&x, &y)) return;
    memset(sActorParked, 0, sizeof(sActorParked));
    /* the map's corner is where the scripts put those who have no place yet: never someone to show, nor the line of
       a shadow that reaches the picture when the camera is at the corner too (120) */
    for (i = 0; i < OamCount(); i++)
        if (WorldActor(i) && abs(x + sOamTag[i].anchorX) < 8 && abs(y + sOamTag[i].anchorY) < 8)
            sActorParked[i] = ACTOR_PARKED, sActorParkedAny = 1;
    if (!here) return;
    for (i = 0; i < OamCount(); i++) {
        int ax, ay;
        if (!WorldActor(i)) continue;
        ax = x + sOamTag[i].anchorX;
        ay = y + sOamTag[i].anchorY;
        if (SceneEmptyAt(sOamTag[i].anchorX, sOamTag[i].anchorY)) {
            if (!ActorInPicture(i)) sActorParked[i] = ACTOR_PARKED, sActorParkedAny = 1;
            continue;
        }
        for (k = 0; k < (int)(sizeof(kSceneVoids) / sizeof(kSceneVoids[0])); k++) {
            const PortSceneVoid* v = &kSceneVoids[k];
            if (v->event != SceneNumber(sActorSceneKey) || ax < v->x0 || ax >= v->x1 || ay < v->y0 || ay >= v->y1) continue;
            if (!ActorInPicture(i)) {
                const int dx = PPU_MIN(ax - v->x0, v->x1 - 1 - ax), dy = PPU_MIN(ay - v->y0, v->y1 - 1 - ay);
                const int in = PPU_MIN(dx, dy) + 1;
                sActorParked[i] = (uint8_t)(in >= v->fade ? ACTOR_PARKED : in * ACTOR_PARKED / v->fade);
                sActorParkedAny |= sActorParked[i] != 0;
            }
            break;
        }
    }
}

static void KeepStillObjects(int camX, int camY) {
    int i, n = 0;
    if (SceneNumber(sActorSceneKey) != 190 || !(IO16(0) & 0x40)) return;
    for (i = 0; i < OamCount() && n < 4; i++) {
        const uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1), a2 = OamAttr(i, 2);
        int bytes;
        if (!WorldActor(i) || camX + sOamTag[i].anchorX != 528 || camY + sOamTag[i].anchorY != 319 || a0 >> 14 == 3 || (a0 & 0x2000)) continue;
        bytes = sObjSize[a0 >> 14][a1 >> 14][0] * sObjSize[a0 >> 14][a1 >> 14][1] / 2;
        if ((a2 & 1023) * 32 + bytes > 0x8000) continue;
        if (PortEventFrame() < 1100) memcpy(sStillTiles[n], VRAM8 + 0x10000 + (a2 & 1023) * 32, (size_t)bytes);
        else if (!ActorInPicture(i)) sObjStill[i] = sStillTiles[n], sObjStillAny = 1;
        n++;
    }
}

static void PrepareParkedActors(void) {
    int x, y;
    KeepFarActors();
    sActorParkedAny = 0;
    sActorPushAny = 0;
    sFadeGhosts = 0;
    memset(sActorLeave, 0, sizeof(sActorLeave));
    memset(sActorStays, 0, sizeof(sActorStays));
    memset(sActorAway, 0, sizeof(sActorAway));
    memset(sActorCome, 0, sizeof(sActorCome));
    memset(sActorForms, 0, sizeof(sActorForms));
    if (sObjStillAny) memset(sObjStill, 0, sizeof(sObjStill)), sObjStillAny = 0;
    sRunShown = 0;
    memset(sActorFront, 0, sizeof(sActorFront));
    if (!gPortScreen.wide || sEnvActorFrameOff || sActorSceneKey < 0) return;
    if (SceneCamera(&x, &y)) ApplySceneWalks(x, y), KeepStillObjects(x, y);
    ParkActors();
    if (SceneCamera(&x, &y)) FadeActors(x, y);
    else if (SceneNumber(sActorSceneKey) == 184 && PortEventFrame() >= 1590) { /* the room is gone from below: its vases too */
        memset(sActorParked, 0, sizeof(sActorParked));
        for (x = 0; x < OamCount(); x++)
            if (WorldActor(x) && !ActorInPicture(x)) sActorParked[x] = ACTOR_PARKED, sActorParkedAny = 1;
    }
}

/* Pixels from tx onwards, in screen order, that are transparent within one
   eight-pixel tile row. tx's own pixel must be transparent. */
static int ObjClearRun(const uint8_t* row, int tx, int bpp8, int flip) {
    const int at = tx & 7;
    if (!bpp8) {
        uint32_t bits;
        memcpy(&bits, row, sizeof(bits));
        bits = flip ? bits << (28 - 4 * at) : bits >> (4 * at);
        if (!bits)
            return flip ? at + 1 : 8 - at;
        return (flip ? __builtin_clz(bits) : __builtin_ctz(bits)) >> 2;
    } else {
        uint64_t bits;
        memcpy(&bits, row, sizeof(bits));
        bits = flip ? bits << (56 - 8 * at) : bits >> (8 * at);
        if (!bits)
            return flip ? at + 1 : 8 - at;
        return (flip ? __builtin_clzll(bits) : __builtin_ctzll(bits)) >> 3;
    }
}

/* Narrow [*first, *end) to the sx where lo <= base + step * sx < hi. */
static void ObjAffineClip(int step, int base, int lo, int hi, int* first, int* end) {
    int from, to;
    if (!step) {
        if (base < lo || base >= hi)
            *end = *first;
        return;
    }
    if (step < 0) { /* mirrored: lo <= v < hi is 1 - hi <= -v < 1 - lo */
        const int above = 1 - hi;
        hi = 1 - lo;
        lo = above;
        base = -base;
        step = -step;
    }
    /* ceil((lo - base) / step) and ceil((hi - base) / step) */
    from = (lo - base) / step + ((lo - base) % step > 0);
    to = (hi - base) / step + ((hi - base) % step > 0);
    if (from > *first)
        *first = from;
    if (to < *end)
        *end = to;
}

static int sObjRowRuns; /* KHCOM_PPU_OBJ_ROW_RUNS */

/* Columns [first, end) of one row of a plain 4bpp sprite (no affine, mosaic, window, header or HD replacement):
   what DrawObjs does per column, with the sprite's state resolved once and each tile row read once. */
static void DrawObjRowRuns(int i, int first, int end, int ox, int ow, int ty, int tileRow, int hflip, int prio,
                           int semi, int palBank) {
    const int gxLo = PPU_MAX(sLeft, -gPortScreen.originX), gxHi = PPU_MIN(sRight, gPortScreen.width - gPortScreen.originX);
    first = PPU_MAX(first, gxLo - ox);
    end = PPU_MIN(end, gxHi - ox);
    if (sOamTag[i].clipX0 < sOamTag[i].clipX1) {
        first = PPU_MAX(first, sOamTag[i].clipX0 - ox);
        end = PPU_MIN(end, sOamTag[i].clipX1 - ox);
    }
    if (first >= end)
        return;
    const bool screen = SpriteOnScreen(sOamTag[i].screen);
    uint16_t* const line = screen ? sScrLine : sObjLine;
    uint8_t* const prios = screen ? sScrPrio : sObjPrio;
    uint16_t* const index = screen ? sScrIndex : sObjIndex;
    uint8_t* const semis = screen ? sScrSemi : sObjSemi;
    const uint16_t* const colors = PLTT16 + 256 + palBank * 16;
    const int origin = ox + gPortScreen.originX, step = hflip ? -4 : 4;
    int drawn = 0;
    for (int sx = first, n; sx < end; sx += n) {
        const int tx = hflip ? ow - 1 - sx : sx;
        n = PPU_MIN(hflip ? (tx & 7) + 1 : 8 - (tx & 7), end - sx);
        const unsigned off = 0x10000 + ((tileRow + (tx >> 3)) & 0x3FF) * 32 + (ty & 7) * 4;
        uint32_t bits;
        memcpy(&bits, VRAM8 + off, sizeof(bits));
        if (!bits)
            continue;
        for (int k = 0, shift = (tx & 7) * 4; k < n; k++, shift += step) {
            const unsigned ci = (bits >> shift) & 15u;
            const int x = origin + sx + k;
            if (ci && (line[x] == TRANSPARENT || prio < prios[x])) {
                line[x] = colors[ci] & 0x7FFF;
                prios[x] = (uint8_t)prio;
                index[x] = (uint16_t)i;
                semis[x] = (uint8_t)semi;
                drawn = 1;
            }
        }
    }
    if (drawn && !screen)
        sLineHasObjects = 1;
}

static void DrawObjs(int gy, uint16_t dispcnt) {
    /* Resolve this row's TLS buffers once; contents remain live. */
    const uint16_t* const obPalette = PLTT16;
    uint16_t* const obObjLine = sObjLine;
    uint8_t* const obObjPrio = sObjPrio;
    uint8_t* const obObjSemi = sObjSemi;
    uint16_t* const obObjIndex = sObjIndex;
    uint16_t* const obScrLine = sScrLine;
    uint8_t* const obScrPrio = sScrPrio;
    uint16_t* const obScrIndex = sScrIndex;
    uint8_t* const obScrSemi = sScrSemi;
    uint16_t* const obScrBlendLine = sScrBlendLine;
    uint8_t* const obScrBlendPrio = sScrBlendPrio;
    uint8_t* const obScrBlendSemi = sScrBlendSemi;
    uint8_t* const obObjWin = sObjWin;
    uint16_t* const obTitleSampleLine = sTitleSampleLine;
    uint8_t* const obTitleSamplePrio = sTitleSamplePrio;
    uint8_t* const obTitleSampleSemi = sTitleSampleSemi;
    int i, w = gPortScreen.width;
    /* Event 097 stages characters just beyond the cartridge's
       240x160 camera. Keep the extended backgrounds, but let those actors
       enter and leave through the original frame as authored. */
    int sceneActorFrame = gPortScreen.wide && sEventBackdropProfile == 97 && !sEnvActorFrameOff;
    int sceneActorId = sceneActorFrame ? 97 : 0;
    /* Use the regional enum: EU's runtime id is 128, not the logical 130.
     * This staging fix also applies without the opt-in background recipe. */
    if (gPortScreen.wide && !sEnvActorFrameOff && sActorSceneKey == EVENT_130_HOLLOWBASTION_E1) {
        sceneActorFrame=1;
        sceneActorId=130;
    }
    /* Jafar: a view wider than the 512-pixel sprite space showed each sprite twice, 512 apart (his attacks
       mirrored in the margin, user 24/10); his fight's sprites live in the 512 columns around the picture */
    int objLeft = sJafarFight && sLeft < GBA_SCREEN_W / 2 - 256 ? GBA_SCREEN_W / 2 - 256 : sLeft;
    int objRight = sJafarFight && sRight > GBA_SCREEN_W / 2 + 256 ? GBA_SCREEN_W / 2 + 256 : sRight;
    /* Same rule for Preliminar V1 scenes whose actors wait beyond the camera (user 24/10: 112 Aladdin, 120 Pepito) */
    if (gPortScreen.wide && !sEnvActorFrameOff) {
        int pb;
        for (pb = 1; pb < 4; pb++)
            if (sPreliminarRecipe[pb] && (sPreliminarRecipe[pb]->v[0] == 97 || sPreliminarRecipe[pb]->v[0] == 112 || sPreliminarRecipe[pb]->v[0] == 118 || sPreliminarRecipe[pb]->v[0] == 120)) {
                sceneActorFrame = 1;
                sceneActorId = sPreliminarRecipe[pb]->v[0];
            }
    }
    int mapping1d = (dispcnt >> 6) & 1;
    int bitmapMode = (dispcnt & 7) >= 3;
    uint16_t mosaic = IO16(0x4C);
    int mosH = ((mosaic >> 8) & 15) + 1;
    int mosV = ((mosaic >> 12) & 15) + 1;

    sLineHasObjects = 0;
    for (i = 0; i < w; i++) {
        obObjLine[i] = TRANSPARENT;
        obObjPrio[i] = 4;
        obObjSemi[i] = 0;
        obScrLine[i] = TRANSPARENT;
        obScrPrio[i] = 4;
        obScrIndex[i] = PORT_OAM_CAPACITY - 1;
        if (sWorldBlendActive) {
            obScrBlendLine[i] = TRANSPARENT;
            obScrBlendPrio[i] = 4;
            obScrBlendSemi[i] = 0;
        }
        obObjWin[i] = 0;
        obTitleSampleLine[i] = TRANSPARENT;
        obTitleSamplePrio[i] = 4;
    }
    if (!(dispcnt & 0x1000))
        return;

    for (i = 0; i < OamCount(); i++) {
        uint16_t a0 = OamAttr(i, 0);
        uint16_t a1 = OamAttr(i, 1);
        uint16_t a2 = OamAttr(i, 2);
        int affine = (a0 >> 8) & 1;
        int dbl = (a0 >> 9) & 1;
        int mode = (a0 >> 10) & 3;
        int shape = (a0 >> 14) & 3;
        int size = (a1 >> 14) & 3;
        int ow, oh, bw, bh, ox, oy, line, sx, x;
        int bpp8 = (a0 >> 13) & 1;
        int prio = (a2 >> 10) & 3;
        int tileBase = a2 & 0x3FF;
        int palBank = a2 >> 12;
        int16_t pa = 0x100, pb = 0, pc = 0, pd = 0x100;
        int objMosaic = (a0 >> 12) & 1;

        if (!affine && dbl)
            continue; /* disabled */
        if (shape == 3 || mode == 3)
            continue;
        ow = sObjSize[shape][size][0];
        oh = sObjSize[shape][size][1];
        bw = ow << (affine && dbl);
        bh = oh << (affine && dbl);

        /* Decode the 8-bit Y and 9-bit X against the visible span. */
        oy = a0 & 0xFF;
        ox = a1 & 0x1FF;
        if ((sOamExt[i].x & 0x1FF) == ox && (sOamExt[i].y & 0xFF) == oy) {
            ox = sOamExt[i].x;
            oy = sOamExt[i].y;
        } else {
            if (oy >= sBottom)
                oy -= 256;
            if (ox >= objRight)
                ox -= 512;
        }
        if (sActorPushAny) {
            ox += sActorPush[i][0];
            oy += sActorPush[i][1];
        }
        if (ox >= objRight || ox + bw <= objLeft)
            continue;
        line = gy - oy;
        /* Staged scenes update actor visibility even on rows outside an
           object's vertical span. The normal path can reject those rows now. */
        if (!sceneActorFrame && (line < 0 || line >= bh))
            continue;
        const int dissolve = sActorParkedAny ? sActorParked[i] : 0;
        const int front = sActorFront[i] && prio > 1, ownPrio = prio;
        if (dissolve == ACTOR_PARKED)
            continue;
        int bandOnly = sMainHdPart[i] && !PortHdSpriteKeepsCartridge(sOamHd[i].id);
        int blendTarget = sWorldBlendActive && bandOnly && SpriteOnScreen(sOamTag[i].screen) == sWorldBlendScreen &&
            PortHdSpriteGroup(sOamHd[i].id) == 4;
        if (sHudLayer && sOamTag[i].hud)
            continue; /* drawn by PortPpuRenderHud */
        if (HdTextGlyph(i) && sOamTag[i].style != 2)
            continue; /* drawn by port_hdtext.c */
        if (bandOnly && !blendTarget && !(sTitleBarHd && gy >= 143))
            continue; /* drawn by port_hdsprites.c over the picture */

        if (sceneActorFrame && !sOamTag[i].screen && !sOamTag[i].hud && !sOamTag[i].text &&
            sceneActorId != 118 && sceneActorId != 120 && sceneActorId != 130 && /* FadeActors brings these in */
            (sceneActorId == 97 || sceneActorId == 112 || prio > 0) &&
            /* Event shadows use the common palette, not the actor palette.
             * Their own OAM must wait at the authored camera edge too. */
            (sceneActorId != 97 || sOamHd[i].palette == gCheshirePalette ||
                sOamHd[i].tiles == gBtlShadowTiles || sOamHd[i].tiles == gBtlShadowSmallTiles ||
                sOamHd[i].tiles == gBtlShadowLargeTiles) &&
            (sceneActorId != 112 || sOamHd[i].palette == gAladdinPalette ||
                sOamHd[i].palette == gGeniePalette ||
                (sOamTag[i].eventShadowActor>=2 && sOamTag[i].eventShadowActor<=3)) &&
            (sceneActorId != 118 || sOamHd[i].palette == gHookPalette ||
                sOamHd[i].tiles == gBtlShadowTiles || sOamHd[i].tiles == gBtlShadowSmallTiles ||
                sOamHd[i].tiles == gBtlShadowLargeTiles) &&
            (sceneActorId != 120 || sOamHd[i].palette == gJiminyPalette ||
                sOamHd[i].tiles == gBtlShadowTiles || sOamHd[i].tiles == gBtlShadowSmallTiles ||
                sOamHd[i].tiles == gBtlShadowLargeTiles) &&

            (sceneActorId != 130 || sOamHd[i].palette == gMarefPalette ||
                ((sOamHd[i].tiles == gBtlShadowTiles || sOamHd[i].tiles == gBtlShadowSmallTiles ||
                  sOamHd[i].tiles == gBtlShadowLargeTiles) && Preliminar130Shadow(i)))) {
            int hookShadow = sceneActorId == 118 &&
                (sOamHd[i].tiles == gBtlShadowTiles || sOamHd[i].tiles == gBtlShadowSmallTiles ||
                 sOamHd[i].tiles == gBtlShadowLargeTiles);
            int jiminyShadow = sceneActorId == 120 &&
                (sOamHd[i].tiles == gBtlShadowTiles || sOamHd[i].tiles == gBtlShadowSmallTiles ||
                 sOamHd[i].tiles == gBtlShadowLargeTiles);
            int maleficentShadow=sceneActorId==130 && sOamHd[i].palette!=gMarefPalette;
            /* This byte occupied padding in old checkpoints. Only the two
             * emitted roles are valid; never index actor state with padding. */
            int eventShadow = sceneActorId == 112 &&
                sOamTag[i].eventShadowActor>=2 && sOamTag[i].eventShadowActor<=3;
            int actor = sOamHd[i].palette == gCheshirePalette ? 0 :
                sOamHd[i].palette == gAladdinPalette ? 1 :
                sOamHd[i].palette == gGeniePalette ? 2 :
                eventShadow ? sOamTag[i].eventShadowActor - 1 :
                sceneActorId == 118 && (sOamHd[i].palette == gHookPalette || hookShadow) ? 3 :
                sceneActorId == 120 && (sOamHd[i].palette == gJiminyPalette || jiminyShadow) ? 4 :
                sceneActorId == 130 ? 5 : -1;
            unsigned char* entered = actor >= 0 ? &sStagedActorEntered[actor] : &sActorEntered[i];
            /* Shared party shadows must neither unlock Hook nor inherit an
             * OAM slot that a party member already brought into the frame. */
            if (!hookShadow && !jiminyShadow && !maleficentShadow && !eventShadow && actor >= 0 && !sStagedActorFirstSeen[actor]) sStagedActorFirstSeen[actor] = sActorSceneFrames + 1;
            if (ox < GBA_SCREEN_W && ox + bw > 0 && oy < GBA_SCREEN_H && oy + bh > 0) {
                /* The first render can precede the authored camera placement.
                 * Preserve its native pixels without unlocking a staged actor. */
                if (!hookShadow && !jiminyShadow && !maleficentShadow && !eventShadow && (actor >= 0 ? sActorSceneFrames + 1 - sStagedActorFirstSeen[actor] >= 3 : sActorSceneFrames >= 3)) *entered = 1;
            }
            else if (!*entered)
                continue;
        }
        /* Reject lines outside the sprite before mosaic quantisation:
           truncating a negative remainder would turn -1 into line zero. */
        if (line < 0 || line >= bh)
            continue;
        if (objMosaic && mosV > 1)
            line -= line % mosV;
        if (bitmapMode && tileBase < 512)
            continue;

        if (affine) {
            const uint16_t* p = OAM16 + ((a1 >> 9) & 31) * 16;
            pa = (int16_t)p[3];
            pb = (int16_t)p[7];
            pc = (int16_t)p[11];
            pd = (int16_t)p[15];
        }

        int sxFirst = 0, sxEnd = bw;
        if (sObjAffineSpan && affine && !(objMosaic && mosH > 1)) {
            /* Only these columns sample inside the texture: (v >> 8) + size / 2
               lies in [0, size) exactly when v lies in the bounds below. */
            const int cx0 = -(bw / 2), cy = line - bh / 2;
            ObjAffineClip(pa, pa * cx0 + pb * cy, -(ow / 2) * 256, (ow - ow / 2) * 256, &sxFirst, &sxEnd);
            ObjAffineClip(pc, pc * cx0 + pd * cy, -(oh / 2) * 256, (oh - oh / 2) * 256, &sxFirst, &sxEnd);
        }
        if (sObjRowRuns && !dissolve && !front && !(sObjStillAny && sObjStill[i]) && !affine && !bpp8 && !(objMosaic && mosH > 1) && mode != 2 && !sMainHdPart[i] &&
            !sOamTag[i].header && !sWorldBlendActive && !sPanelSlash[i] && !sPanelDigit[i] && !(HdTextGlyph(i) && sOamTag[i].style == 2) &&
            !(gPortScreen.wide && sActorSceneKey == EVENT_081_MONSTORO_E3)) {
            const int row = (a1 & 0x2000) ? oh - 1 - line : line;
            DrawObjRowRuns(i, sxFirst, sxEnd, ox, ow, row,
                           tileBase + (row >> 3) * (mapping1d ? ow >> 3 : 32), (a1 & 0x1000) != 0, prio, mode == 1,
                           palBank);
            continue;
        }
        int blockLeft = INT16_MIN; /* the mosaic block's first column: one division a block, not two a pixel */
        for (sx = sxFirst; sx < sxEnd; sx++) {
            int gx = ox + sx;
            int fx = gx;
            int tx, ty, tile, ci, col;
            uint32_t off;

            if (gx < sLeft || gx >= sRight)
                continue;
            if (front) prio = (unsigned)gx < GBA_SCREEN_W && (unsigned)gy < GBA_SCREEN_H ? ownPrio : 1;
            /* the message window, its portrait and text (priority 0) stay where the game puts them (112, PR #71) */
            if (sOamTag[i].clipX0 < sOamTag[i].clipX1 &&
                (gx < sOamTag[i].clipX0 || gx >= sOamTag[i].clipX1))
                continue;
            x = gx + gPortScreen.originX;
            if (x < 0 || x >= w)
                continue;
            if (objMosaic && mosH > 1) {
                if (gx - blockLeft >= mosH) /* gx only grows along the row */
                    blockLeft = gx - (((gx % mosH) + mosH) % mosH);
                fx = blockLeft;
            }
            fx -= ox;

            if (affine) {
                int cx = fx - bw / 2, cy = line - bh / 2;
                tx = ((pa * cx + pb * cy) >> 8) + ow / 2;
                ty = ((pc * cx + pd * cy) >> 8) + oh / 2;
                if (tx < 0 || ty < 0 || tx >= ow || ty >= oh)
                    continue;
            } else {
                if (fx < 0 || fx >= ow)
                    continue;
                tx = (a1 & 0x1000) ? ow - 1 - fx : fx;
                ty = (a1 & 0x2000) ? oh - 1 - line : line;
            }

            if (dissolve) {
                static const uint8_t kOrder[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
                if (kOrder[(ty & 3) * 4 + (tx & 3)] < dissolve &&
                    (sActorForms[i] || gx < 0 || gx >= GBA_SCREEN_W || gy < 0 || gy >= GBA_SCREEN_H)) continue;
            }
            if (bpp8) {
                if (mapping1d)
                    tile = tileBase + ((ty >> 3) * (ow >> 3) + (tx >> 3)) * 2;
                else
                    tile = tileBase + (ty >> 3) * 32 + (tx >> 3) * 2;
                off = 0x10000 + (tile & 0x3FF) * 32 + (ty & 7) * 8 + (tx & 7);
                ci = VRAM8[off];
                col = ci ? (obPalette[256 + ci] & 0x7FFF) : -1;
            } else {
                if (mapping1d)
                    tile = tileBase + (ty >> 3) * (ow >> 3) + (tx >> 3);
                else
                    tile = tileBase + (ty >> 3) * 32 + (tx >> 3);
                off = 0x10000 + (tile & 0x3FF) * 32 + (ty & 7) * 4 + ((tx & 7) >> 1);
                ci = (tx & 1) ? (VRAM8[off] >> 4) : (VRAM8[off] & 15);
                if (sObjStillAny && sObjStill[i]) {
                    const int b = sObjStill[i][(tile - tileBase) * 32 + (ty & 7) * 4 + ((tx & 7) >> 1)];
                    ci = (tx & 1) ? b >> 4 : b & 15;
                }
                col = ci ? (obPalette[256 + palBank * 16 + ci] & 0x7FFF) : -1;
            }
            if (col < 0) {
                /* A transparent texel writes nothing: step over its whole run.
                   Affine and horizontal-mosaic sampling stay per pixel. */
                if (sObjSkipClear && !affine && !(sObjStillAny && sObjStill[i]) && !(objMosaic && mosH > 1))
                    sx += ObjClearRun(VRAM8 + off - (bpp8 ? tx & 7 : (tx & 7) >> 1), tx, bpp8,
                                      (a1 & 0x1000) != 0) - 1;
                continue;
            }
            /* 081: the authored platform leaves a detached lower OBJ arc
             * over the empty map cap. Keep the real backdrop, only outside
             * the native frame; actors and the other decorations bypass it. */
            if (gPortScreen.wide && sActorSceneKey == EVENT_081_MONSTORO_E3 &&
                sBgLatch[1].valid && !sCanvas[1] && sPreliminarRecipe[1] && sPreliminarRecipe[1]->v[0] == 81 &&
                sOamHd[i].tiles == gMapGmkMonstro03Tiles &&
                !sOamTag[i].screen && !sOamTag[i].hud && !sOamTag[i].text) {
                const BgLatch* l = &sBgLatch[1];
                int wx = l->x + gx + ((IO16(0x14) & 0x1ff) - l->hofs);
                int wy = l->y + gy + ((IO16(0x16) & 0x1ff) - l->vofs);
                if (PortScene081DecorBelowCap(gx,gy,wx,wy)) continue;
            }
            if (sMainHdPart[i])
                col = SmallCardNativeColor(i, tx, ty, col);
            if (bandOnly) {
                if (blendTarget) {
                    if (obScrBlendLine[x] == TRANSPARENT || prio < obScrBlendPrio[x]) {
                        obScrBlendLine[x] = (uint16_t)col;
                        obScrBlendPrio[x] = (uint8_t)prio;
                        obScrBlendSemi[x] = mode == 1;
                    }
                    continue;
                }
                if (obTitleSampleLine[x] == TRANSPARENT || prio < obTitleSamplePrio[x]) {
                    obTitleSampleLine[x] = (uint16_t)col;
                    obTitleSamplePrio[x] = (uint8_t)prio;
                    obTitleSampleSemi[x] = mode == 1;
                }
                continue;
            }
            if (sOamTag[i].header && x < gPortScreen.originX) {
                /* off the GBA screen: the band, not hidden lettering */
                int band = HeaderBandColor(gy, x - gPortScreen.originX); /* headers are drawn at y 0 */
                if (band >= 0)
                    col = band;
            }
            if (HdTextGlyph(i) && sOamTag[i].style == 2 && (ci == 14 || ci == 15))
                col = obPalette[256 + palBank * 16 + 13] & 0x7FFF; /* Refill old ink with the blue panel, not transparency. */
            if ((ci == PANEL_FACE || ci == PANEL_SHADOW) &&
                (sPanelDigit[i] ||
                 (sPanelSlash[i] && sx >= sPanelSlash[i] && sx < sPanelSlash[i] + 7 && line >= sPanelSlashY[i] &&
                  line < sPanelSlashY[i] + 8)))
                col = obPalette[256 + palBank * 16 + PANEL_BACK] & 0x7FFF;
            if (mode == 2) {
                obObjWin[x] = 1;
                continue;
            }
            if (SpriteOnScreen(sOamTag[i].screen)) {
                if (sWorldBlendActive && sWorldBlendScreen && (obScrBlendLine[x] == TRANSPARENT || prio < obScrBlendPrio[x])) {
                    obScrBlendLine[x] = (uint16_t)col;
                    obScrBlendPrio[x] = (uint8_t)prio;
                    obScrBlendSemi[x] = mode == 1;
                }
                if (obScrLine[x] == TRANSPARENT || prio < obScrPrio[x]) {
                    obScrLine[x] = (uint16_t)col;
                    obScrPrio[x] = (uint8_t)prio;
                    obScrIndex[x] = (uint16_t)i;
                    obScrSemi[x] = (mode == 1);
                }
            } else {
                if (sWorldBlendActive && !sWorldBlendScreen && (obScrBlendLine[x] == TRANSPARENT || prio < obScrBlendPrio[x])) {
                    obScrBlendLine[x] = (uint16_t)col;
                    obScrBlendPrio[x] = (uint8_t)prio;
                    obScrBlendSemi[x] = mode == 1;
                }
                if (obObjLine[x] == TRANSPARENT || prio < obObjPrio[x]) {
                    sLineHasObjects = 1;
                    obObjLine[x] = (uint16_t)col;
                    obObjPrio[x] = (uint8_t)prio;
                    obObjIndex[x] = (uint16_t)i;
                    obObjSemi[x] = (mode == 1);
                }
            }
        }
    }
    if (sFadeGhosts || sRunShown) DrawFadeGhosts(gy);
}

/* ---- windows --------------------------------------------------------------- */

static void WinSpan(uint16_t reg, int limit, int lo, int hi, int* a, int* b, int* wrapped) {
    int s = reg >> 8, e = reg & 0xFF;

    *wrapped = 0;
    if (e > limit || s > e) {
        if (s > e && e <= limit) {
            *wrapped = 1; /* covers [s, limit) and [0, e) */
        } else {
            e = limit;
        }
    }
    /* A window spanning the whole original screen spans the wide view too. */
    if (!*wrapped && s == 0 && e >= limit) {
        s = lo;
        e = hi;
    }
    *a = s;
    *b = e;
}

static int InWin(int v, int a, int b, int wrapped, int limit, int lo, int hi) {
    if (wrapped)
        return (v >= a && v < hi) || (v < b && v >= lo) || (a >= limit && v >= limit);
    return v >= a && v < b;
}

/* In a battle, a window that crosses the whole picture from side to side and reaches its top or bottom edge is a band
   that goes on past that edge: Ursula's window 0 (bos_ursula.c, rows from her floor's front edge to the bottom) keeps
   her own layer behind the floor, and beside or under the picture it must still do so, or her lower body and
   tentacles, which the cartridge cuts at that edge, showed in the margins (user report on the GA36, 30/11). Outside
   battles the windows keep the picture's edges. hreg the window's horizontal register, ya/yb its vertical span. */
static void BandWinSpan(uint16_t hreg, int* ya, int* yb, int wrapped) {
    int s = hreg >> 8, e = hreg & 0xFF;
    if (!sBattleView || wrapped || s != 0 || e < GBA_SCREEN_W || s > e)
        return;
    if (*ya <= 0)
        *ya = PPU_MIN(*ya, sTop);
    if (*yb >= GBA_SCREEN_H)
        *yb = PPU_MAX(*yb, sBottom);
}

static void BuildWindows(int gy, uint16_t dispcnt) {
    int w = gPortScreen.width;
    int x;
    uint16_t winin = IO16(0x48), winout = IO16(0x4A);
    int win0 = (dispcnt >> 13) & 1, win1 = (dispcnt >> 14) & 1, winObj = (dispcnt >> 15) & 1;
    int in0 = 0, in1 = 0;
    int a0 = 0, b0 = 0, w0 = 0, a1 = 0, b1 = 0, w1 = 0;

    if (!win0 && !win1 && !winObj) {
        memset(sWinMask, 0x3F, w);
        return;
    }
    if (win0) {
        int ya, yb, yw;
        WinSpan(IO16(0x44), GBA_SCREEN_H, sTop, sBottom, &ya, &yb, &yw);
        BandWinSpan(IO16(0x40), &ya, &yb, yw);
        in0 = InWin(gy, ya, yb, yw, GBA_SCREEN_H, sTop, sBottom);
        WinSpan(IO16(0x40), GBA_SCREEN_W, sLeft, sRight, &a0, &b0, &w0);
    }
    if (win1) {
        int ya, yb, yw;
        WinSpan(IO16(0x46), GBA_SCREEN_H, sTop, sBottom, &ya, &yb, &yw);
        BandWinSpan(IO16(0x42), &ya, &yb, yw);
        in1 = InWin(gy, ya, yb, yw, GBA_SCREEN_H, sTop, sBottom);
        WinSpan(IO16(0x42), GBA_SCREEN_W, sLeft, sRight, &a1, &b1, &w1);
    }
    for (x = 0; x < w; x++) {
        int gx = x - gPortScreen.originX;
        uint8_t m = winout & 0x3F;

        if (winObj && sObjWin[x])
            m = (winout >> 8) & 0x3F;
        if (in1 && InWin(gx, a1, b1, w1, GBA_SCREEN_W, sLeft, sRight))
            m = (winin >> 8) & 0x3F;
        if (in0 && InWin(gx, a0, b0, w0, GBA_SCREEN_W, sLeft, sRight))
            m = winin & 0x3F;
        sWinMask[x] = m;
    }
}

/* ---- composition ----------------------------------------------------------- */

static uint16_t Blend(uint16_t a, uint16_t b, int ea, int eb) {
    /* The coefficients are clamped to 0..16. Each weighted channel sum is
       at most 992, so red and blue occupy independent 10-bit lanes. */
    uint32_t redBlue = ((a & 0x7c1fu) * ea + (b & 0x7c1fu) * eb) >> 4;
    const uint32_t green = ((a & 0x03e0u) * ea + (b & 0x03e0u) * eb) >> 4;
    /* After the shift, the sixth bit of each lane marks saturation at 31. */
    const uint32_t overflow = redBlue & 0x8020u;
    redBlue |= overflow - (overflow >> 5);
    return (uint16_t)((redBlue & 0x7c1fu) | ((green & 0x0400u) ? 0x03e0u : (green & 0x03e0u)));
}

static uint16_t Brighten(uint16_t c, int ey) {
    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;

    r += ((31 - r) * ey) >> 4;
    g += ((31 - g) * ey) >> 4;
    b += ((31 - b) * ey) >> 4;
    return (uint16_t)(r | (g << 5) | (b << 10));
}

static uint16_t Darken(uint16_t c, int ey) {
    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;

    r -= (r * ey) >> 4;
    g -= (g * ey) >> 4;
    b -= (b * ey) >> 4;
    return (uint16_t)(r | (g << 5) | (b << 10));
}

static void BuildNarrowSides(int gy, uint16_t dispcnt, const int* bgOn, const int* bgPrio);
static void ClearNarrowSides(int gy);

/* The approved study: six native pixels, original palette only. White is
   entry31 in both regional title palettes. Use its LIVE value so palette
   fades/brightness remain coherent. Cache only while that palette is stable. */
static void TitleArtFadeLine(int gy, int bg) {
    static const int ramp[7] = {0, 19, 66, 128, 189, 236, 255};
    int x, by;
    if (!sTitleArtFade || gy < 0 || gy >= GBA_SCREEN_H) return;
    if (sTitleWorkerPaletteEpoch != sTitlePaletteEpoch) {
        memset(sTitleFadeReady, 0, sizeof(sTitleFadeReady));
        sTitleWorkerPaletteEpoch = sTitlePaletteEpoch;
    }
    by = gy > 153 ? gy - 153 : 0;
    const int left = PPU_MAX(0, gPortScreen.originX + (by ? 0 : 234));
    const int right = PPU_MIN(gPortScreen.width, gPortScreen.originX + GBA_SCREEN_W);
    for (x = left; x < right; x++) {
        int gx = x - gPortScreen.originX, rx, code, c, index, i, strength, target[3], best, distance;
        rx = gx > 233 ? gx - 233 : 0;
        c = sBgLine[bg][x];
        if (c >= 0x8000) continue;
        index = sTitleColorIndex[c];
        if (index == UINT16_MAX) continue;
        code = by * 7 + rx;
        if (!sTitleFadeReady[code][index]) {
            strength = 255 - ((255-ramp[rx])*(255-ramp[by]) + 127)/255;
            for (i = 0; i < 3; i++) {
                int a = (c >> (i*5)) & 31, white = (sTitlePalette[31] >> (i*5)) & 31;
                target[i] = a * (255-strength) + white * strength;
            }
            best = 0; distance = 0x7FFFFFFF;
            for (i = 0; i < sTitleCandidateCount; i++) {
                int r = sTitleCandidates[i].red - target[0];
                int g = sTitleCandidates[i].green - target[1];
                int b = sTitleCandidates[i].blue - target[2];
                int d = r*r + g*g + b*b;
                if (d < distance) {best = i; distance = d;}
            }
            sTitleFadeColors[code][index] = sTitleCandidates[best].color;
            sTitleFadeReady[code][index] = 1;
        }
        sBgLine[bg][x] = sTitleFadeColors[code][index];
    }
}

static uint16_t sTextObjPalette[256], sTextBld[3], sEndingBgPalette[256], sEndingScroll;
static int sTextLatched;
/* The pictures that close the credits (mode_staffroll.c, BG0; Sora's "The End", BG1): the drawing around the one on the screen, in this
   frame's colours, for the window's margins. w x h pixels with the GBA screen at mx, my, which is left unwritten;
   dark is what lies past it. NULL when there is none. Found by its tiles, so a loaded state needs nothing more. */
extern const unsigned char gStaffRollSoraImage1Tiles[], gStaffRollSoraImage2Tiles[], gStaffRollRikuImage1Tiles[],
    gStaffRollRikuImage2Tiles[], gStaffRollRikuImage3Tiles[], gStaffRollSoraEndTiles[];
const uint32_t* PortEndingArt(int* w, int* h, int* mx, int* my, uint32_t* dark) {
    enum { W = GBA_SCREEN_W + 2 * ENDING_ART_MX, H = GBA_SCREEN_H + 2 * ENDING_ART_MY };
    static uint32_t out[W * H];
    const unsigned char* const tiles[6] = { gStaffRollSoraImage1Tiles, gStaffRollSoraImage2Tiles, gStaffRollRikuImage1Tiles,
                                            gStaffRollRikuImage2Tiles, gStaffRollRikuImage3Tiles,
                                            gStaffRollSoraEndTiles };
    const uint16_t dispcnt = IO16(0), bldcnt = sTextLatched ? sTextBld[0] : IO16(0x50);
    const int bg = !(dispcnt & 0x100);
    const uint16_t cnt = IO16(8 + bg * 2);
    const int effect = (bldcnt & (1 << bg)) ? (bldcnt >> 6) & 3 : 0, evy = PPU_MIN((sTextLatched ? sTextBld[2] : IO16(0x54)) & 31, 16);
    uint32_t colors[256];
    int art, i, x, y;
    if ((dispcnt & 0x87) || !(dispcnt & 0x300)) return NULL;
    for (art = bg ? 5 : 0; art < 6; art++)
        if (memcmp(VRAM8 + ((cnt >> 2) & 3) * 0x4000, tiles[art], 0x1000) == 0) break;
    if (art == 6) return NULL;
    for (i = 0; i < 256; i++) {
        uint16_t c = (sTextLatched ? sEndingBgPalette[i] : PLTT16[i]) & 0x7FFF;
        if (effect == 2) c = Brighten(c, evy);
        if (effect == 3) c = Darken(c, evy);
        colors[i] = sColorLut[c & 0x7FFF];
    }
    const uint8_t* const around = kEndingArt[art].around;
    const int rows = kEndingArt[art].rows, scroll = rows <= GBA_SCREEN_H ? 0 : sTextLatched ? sEndingScroll : IO16(0x12) & 511;
    for (y = 0; y < H; y++) {
        const int row = PPU_MIN(y + scroll, rows + 2 * ENDING_ART_MY - 1); /* in the drawing, its top margin included */
        const int inside = row >= ENDING_ART_MY && row < ENDING_ART_MY + rows;
        const uint8_t* const from = around + (row < ENDING_ART_MY ? row * W
            : W * ENDING_ART_MY + (inside ? (row - ENDING_ART_MY) * 2 * ENDING_ART_MX
                                          : rows * 2 * ENDING_ART_MX + (row - ENDING_ART_MY - rows) * W));
        for (x = 0; x < W; x++) {
            const int margin = x < ENDING_ART_MX ? x : x >= W - ENDING_ART_MX ? x - GBA_SCREEN_W : -1;
            if (!inside) out[y * W + x] = colors[from[x]];
            else if (margin >= 0) out[y * W + x] = colors[from[margin]];
            else if (y < ENDING_ART_MY || y >= ENDING_ART_MY + GBA_SCREEN_H) { /* the tall picture's own rows */
                const int px = x - ENDING_ART_MX, py = row - ENDING_ART_MY;
                const uint16_t* const map = (const uint16_t*)(VRAM8 + ((cnt >> 8) & 31) * 0x800);
                const int entry = map[(py >> 3) * 32 + (px >> 3)];
                const int tx = (entry & 0x400) ? 7 - (px & 7) : px & 7, ty = (entry & 0x800) ? 7 - (py & 7) : py & 7;
                const int two = VRAM8[((cnt >> 2) & 3) * 0x4000 + (entry & 1023) * 32 + ty * 4 + (tx >> 1)];
                const int c = (tx & 1) ? two >> 4 : two & 15;
                out[y * W + x] = colors[c ? (entry >> 12) * 16 + c : 0];
            }
        }
    }
    *w = W; *h = H; *mx = ENDING_ART_MX; *my = ENDING_ART_MY;
    *dark = colors[kEndingArt[art].dark];
    return out;
}

static uint32_t JiminyBgColor(uint16_t color, int effects, uint16_t bldcnt, int effect, int evy) {
    if (color == TRANSPARENT) return 0;
    if (effects && (bldcnt & (1 << 1))) {
        if (effect == 1) return 0; /* alpha needs another layer: retain native */
        if (effect == 2) color = Brighten(color, evy);
        if (effect == 3) color = Darken(color, evy);
    }
    return sColorLut[color & 0x7FFF];
}

/* Same native two-layer decision as the normal compositor, using retained
 * world OBJ ink only for the failure image. Never sample the HD bitmap here. */
static uint16_t NativeWorldColor(int x, int mask, const int* order, int count, const int* priority,
                                 uint16_t backdrop, uint16_t control, int effect, int eva, int evb, int evy) {
    int found = 0, objectDone = 0, topLayer = LAYER_BD, secondLayer = LAYER_BD;
    uint16_t top = backdrop, second = backdrop;
    for (int i = 0; i <= count && found < 2; i++) {
        int prio = i < count ? priority[order[i]] : 4;
        if (!objectDone && (mask & WIN_OBJ) && sScrBlendLine[x] != TRANSPARENT && sScrBlendPrio[x] <= prio) {
            objectDone = 1;
            if (!found++) { top = sScrBlendLine[x]; topLayer = LAYER_OBJ; }
            else { second = sScrBlendLine[x]; secondLayer = LAYER_OBJ; }
            if (found == 2) break;
        }
        if (i < count && (mask & WIN_BG(order[i])) && sBgLine[order[i]][x] != TRANSPARENT) {
            if (!found++) { top = sBgLine[order[i]][x]; topLayer = order[i]; }
            else { second = sBgLine[order[i]][x]; secondLayer = order[i]; }
        }
    }
    if (topLayer == LAYER_OBJ && sScrBlendSemi[x] && (control & (0x100 << secondLayer)))
        return Blend(top, second, eva, evb);
    if ((mask & WIN_SFX) && (control & (1 << topLayer))) {
        if (effect == 1 && (control & (0x100 << secondLayer))) return Blend(top, second, eva, evb);
        if (effect == 2) return Brighten(top, evy);
        if (effect == 3) return Darken(top, evy);
    }
    return top;
}

#ifdef PORT_NEON
static bool sNeonOpaqueCompose;
static bool sNeonNarrowCompose;
static bool sNeonScreenCompose;
static bool sNeonEffectCompose;
static bool sNeonEffectUsed;
static bool sNeonScreenRows[GBA_SCREEN_H];
static bool sSpotlightScreenRows[GBA_SCREEN_H];
static bool sNeonOpaqueRows[PORT_MAX_H];
static bool sWorldInspectBgVector;
static bool sWorldInspectBgRows[PORT_MAX_H];
static bool sMapInspectOpaqueVector;
static bool sJournalCentralVector;
static bool sMenuBgVector;
static bool sNarrowPlainVector;
static bool sWidePlainVector;
static bool sNarrowSecondVector;
static bool sWideSecondVector;
static bool sJournalPageVector;
static bool sJournalCentralRows[GBA_SCREEN_H];
static bool sMapInspectOpaqueRows[PORT_MAX_H];
static bool sProbeComposeGates;
static uint16_t sComposeGates[PORT_MAX_H];

static uint8x8_t ExpandColor5(uint16x8_t value) {
    value = vandq_u16(value, vdupq_n_u16(31));
    return vmovn_u16(vorrq_u16(vshlq_n_u16(value, 3), vshrq_n_u16(value, 2)));
}

static void StoreArgb8(uint32_t* dst, uint16x8_t pixel, uint8x8_t alpha) {
    uint8x8x4_t channels;
    channels.val[0] = ExpandColor5(vshrq_n_u16(pixel, 10));
    channels.val[1] = ExpandColor5(vshrq_n_u16(pixel, 5));
    channels.val[2] = ExpandColor5(pixel);
    channels.val[3] = alpha;
    vst4_u8((uint8_t*)dst, channels);
}

static void NeonOpaqueComposeRow(uint32_t* dst, int y, int gy, int n, const int* order,
                                 const int* priorities, uint16_t backdrop, uint16_t marginFill,
                                 bool objects, bool collect, unsigned docked, int begin, int end) {
    const uint16_t (*const layers)[PORT_MAX_W] = sBgLine;
    const uint16_t* const objPixels = sObjLine;
    const uint8_t* const objPrio = sObjPrio;
    const uint16_t* const objIndex = sObjIndex;
    const uint8_t* const world = sInWorld;
    const uint16x8_t clear = vdupq_n_u16(TRANSPARENT);
    const uint16x8_t zero = vdupq_n_u16(0);
    const uint16x8_t back = vdupq_n_u16(backdrop);
    const uint16x8_t margin = vdupq_n_u16(marginFill);
    const int width = gPortScreen.width;
    const bool outside = gy < 0 || gy >= GBA_SCREEN_H;
    const uint16x8_t offsets = {0, 1, 2, 3, 4, 5, 6, 7};
    const int row = y * width;
    uint16x8_t prioritiesByLayer[4], ids[4];
    int dockedLayers[4], dockedCount = 0;
    for (int i = 0; i < n; i++) {
        prioritiesByLayer[i] = vdupq_n_u16((uint16_t)priorities[order[i]]);
        ids[i] = vdupq_n_u16((uint16_t)order[i]);
    }
    for (int i = 0; i < 4; i++)
        if (docked & (1u << i))
            dockedLayers[dockedCount++] = i;

    for (int x = begin; x < end; x += 8) {
        /* Narrow scenes clip whole aligned blocks to black.  The scalar
           compositor leaves their occlusion metadata untouched. */
        const int gx0 = x - gPortScreen.originX;
        if (gx0 + 8 <= sLeft || gx0 >= sRight) {
            vst1q_u32(dst + x, vdupq_n_u32(0xff000000u));
            vst1q_u32(dst + x + 4, vdupq_n_u32(0xff000000u));
            continue;
        }
        const uint16x8_t inWorld = vcgtq_u16(vmovl_u8(vld1_u8(world + x)), zero);
        uint16x8_t pixel = vandq_u16(inWorld, back);
        if (marginFill != TRANSPARENT) {
            const int16x8_t gx = vreinterpretq_s16_u16(vaddq_u16(offsets, vdupq_n_u16((uint16_t)(x - gPortScreen.originX))));
            const uint16x8_t offscreen = outside ? vdupq_n_u16(UINT16_MAX) :
                vorrq_u16(vcltq_s16(gx, vdupq_n_s16(0)), vcgeq_s16(gx, vdupq_n_s16(GBA_SCREEN_W)));
            pixel = vbslq_u16(offscreen, margin, pixel);
        }
        uint16x8_t bgPrio = vdupq_n_u16(4), bgLayer = vdupq_n_u16(4);
        for (int i = n - 1; i >= 0; i--) {
            const uint16x8_t color = vld1q_u16(layers[order[i]] + x);
            const uint16x8_t visible = vmvnq_u16(vceqq_u16(color, clear));
            pixel = vbslq_u16(visible, color, pixel);
            bgPrio = vbslq_u16(visible, prioritiesByLayer[i], bgPrio);
            bgLayer = vbslq_u16(visible, ids[i], bgLayer);
        }
        uint16x8_t hasObj = zero, priority = zero;
        if (objects) {
            const uint16x8_t color = vld1q_u16(objPixels + x);
            hasObj = vmvnq_u16(vceqq_u16(color, clear));
            priority = vmovl_u8(vld1_u8(objPrio + x));
            const uint16x8_t front = vandq_u16(hasObj, vcleq_u16(priority, bgPrio));
            pixel = vbslq_u16(front, color, pixel);
        }
        StoreArgb8(dst + x, pixel, vdup_n_u8(255));
        if (collect) {
            uint16x8_t message = zero;
            for (int i = 0; i < dockedCount; i++) {
                const uint16x8_t color = vld1q_u16(layers[dockedLayers[i]] + x);
                message = vorrq_u16(message, vmvnq_u16(vceqq_u16(color, clear)));
            }
            const uint16x8_t hidden = sHudLayer ? message : zero;
            const uint16x8_t objectKey = vmlaq_n_u16(vld1q_u16(objIndex + x), priority, PORT_OAM_CAPACITY);
            const uint16x8_t occlusion = vbslq_u16(hasObj, objectKey, vdupq_n_u16(UINT16_MAX));
            vst1_u8(sMsgMask + row + x, vmovn_u16(vandq_u16(message, vdupq_n_u16(1))));
            vst1_u8(sOccBg + row + x, vmovn_u16(vbicq_u16(bgPrio, hidden)));
            vst1_u8(sOccBgLayer + row + x, vmovn_u16(vbicq_u16(bgLayer, hidden)));
            vst1q_u16(sOccObj + row + x, vbicq_u16(occlusion, hidden));
        }
    }
    sNeonOpaqueRows[y] = true;
}

/* NeonOpaqueComposeRow with the colour effects, for rows without windows: the
 * two front-most pixels of each column, then the compositor's own choice of
 * alpha, semi-transparent sprite, brighten or darken. */
static uint16x8_t NeonBlend(uint16x8_t a, uint16x8_t b, uint16_t ea, uint16_t eb) {
    const uint16x8_t channel = vdupq_n_u16(31);
    uint16x8_t red = vmlaq_n_u16(vmulq_n_u16(vandq_u16(a, channel), ea), vandq_u16(b, channel), eb);
    uint16x8_t green = vmlaq_n_u16(vmulq_n_u16(vandq_u16(vshrq_n_u16(a, 5), channel), ea),
                                   vandq_u16(vshrq_n_u16(b, 5), channel), eb);
    uint16x8_t blue = vmlaq_n_u16(vmulq_n_u16(vandq_u16(vshrq_n_u16(a, 10), channel), ea),
                                  vandq_u16(vshrq_n_u16(b, 10), channel), eb);
    red = vminq_u16(vshrq_n_u16(red, 4), channel);
    green = vminq_u16(vshrq_n_u16(green, 4), channel);
    blue = vminq_u16(vshrq_n_u16(blue, 4), channel);
    return vorrq_u16(red, vorrq_u16(vshlq_n_u16(green, 5), vshlq_n_u16(blue, 10)));
}

static uint16x8_t NeonFade(uint16x8_t color, uint16_t evy, bool brighten) {
    const uint16x8_t channel = vdupq_n_u16(31);
    uint16x8_t c[3] = {vandq_u16(color, channel), vandq_u16(vshrq_n_u16(color, 5), channel),
                       vandq_u16(vshrq_n_u16(color, 10), channel)};
    for (int i = 0; i < 3; i++)
        c[i] = brighten ? vaddq_u16(c[i], vshrq_n_u16(vmulq_n_u16(vsubq_u16(channel, c[i]), evy), 4))
                        : vsubq_u16(c[i], vshrq_n_u16(vmulq_n_u16(c[i], evy), 4));
    return vorrq_u16(c[0], vorrq_u16(vshlq_n_u16(c[1], 5), vshlq_n_u16(c[2], 10)));
}

static int NeonAny(uint16x8_t mask) {
    const uint16x4_t half = vorr_u16(vget_low_u16(mask), vget_high_u16(mask));
    return vget_lane_u64(vreinterpret_u64_u16(half), 0) != 0;
}

static void NeonEffectComposeRow(uint32_t* dst, int y, int gy, int n, const int* order,
                                 const int* priorities, uint16_t backdrop, uint16_t marginFill,
                                 bool objects, bool collect, unsigned docked, uint16_t bldcnt,
                                 int eva, int evb, int evy) {
    const uint16_t (*const layers)[PORT_MAX_W] = sBgLine;
    const uint16_t* const objPixels = sObjLine;
    const uint8_t* const objPrio = sObjPrio;
    const uint8_t* const objSemi = sObjSemi;
    const uint16_t* const objIndex = sObjIndex;
    const uint8_t* const world = sInWorld;
    const uint16x8_t clear = vdupq_n_u16(TRANSPARENT);
    const uint16x8_t zero = vdupq_n_u16(0);
    const uint16x8_t back = vdupq_n_u16(backdrop);
    const uint16x8_t margin = vdupq_n_u16(marginFill);
    /* layer bits as BLDCNT numbers them: backgrounds, then sprites, backdrop */
    const uint16x8_t backdropBit = vdupq_n_u16(1u << LAYER_BD);
    const uint16x8_t objectBit = vdupq_n_u16(1u << LAYER_OBJ);
    const uint16x8_t firstTargets = vdupq_n_u16(bldcnt & 0x3F);
    const uint16x8_t secondTargets = vdupq_n_u16((bldcnt >> 8) & 0x3F);
    const int effect = (bldcnt >> 6) & 3;
    const int width = gPortScreen.width;
    const bool outside = gy < 0 || gy >= GBA_SCREEN_H;
    const uint16x8_t offsets = {0, 1, 2, 3, 4, 5, 6, 7};
    const int row = y * width;
    uint16x8_t prioritiesByLayer[4], ids[4], bits[4];
    int dockedLayers[4], dockedCount = 0;
    for (int i = 0; i < n; i++) {
        prioritiesByLayer[i] = vdupq_n_u16((uint16_t)priorities[order[i]]);
        ids[i] = vdupq_n_u16((uint16_t)order[i]);
        bits[i] = vdupq_n_u16((uint16_t)(1u << order[i]));
    }
    for (int i = 0; i < 4; i++)
        if (docked & (1u << i))
            dockedLayers[dockedCount++] = i;

    for (int x = 0; x < width; x += 8) {
        const int gx0 = x - gPortScreen.originX;
        if (gx0 + 8 <= sLeft || gx0 >= sRight) {
            vst1q_u32(dst + x, vdupq_n_u32(0xff000000u));
            vst1q_u32(dst + x + 4, vdupq_n_u32(0xff000000u));
            continue;
        }
        const uint16x8_t inWorld = vcgtq_u16(vmovl_u8(vld1_u8(world + x)), zero);
        uint16x8_t base = vandq_u16(inWorld, back);
        if (marginFill != TRANSPARENT) {
            const int16x8_t gx = vreinterpretq_s16_u16(vaddq_u16(offsets, vdupq_n_u16((uint16_t)(x - gPortScreen.originX))));
            const uint16x8_t offscreen = outside ? vdupq_n_u16(UINT16_MAX) :
                vorrq_u16(vcltq_s16(gx, vdupq_n_s16(0)), vcgeq_s16(gx, vdupq_n_s16(GBA_SCREEN_W)));
            base = vbslq_u16(offscreen, margin, base);
        }
        uint16x8_t top = base, topBit = backdropBit, bgPrio = vdupq_n_u16(4), bgLayer = vdupq_n_u16(4);
        uint16x8_t second = base, secondBit = backdropBit, secondPrio = vdupq_n_u16(4);
        for (int i = n - 1; i >= 0; i--) {
            const uint16x8_t color = vld1q_u16(layers[order[i]] + x);
            const uint16x8_t visible = vmvnq_u16(vceqq_u16(color, clear));
            second = vbslq_u16(visible, top, second);
            secondBit = vbslq_u16(visible, topBit, secondBit);
            secondPrio = vbslq_u16(visible, bgPrio, secondPrio);
            top = vbslq_u16(visible, color, top);
            topBit = vbslq_u16(visible, bits[i], topBit);
            bgPrio = vbslq_u16(visible, prioritiesByLayer[i], bgPrio);
            bgLayer = vbslq_u16(visible, ids[i], bgLayer);
        }
        uint16x8_t hasObj = zero, priority = zero, semiFront = zero;
        if (objects) {
            const uint16x8_t color = vld1q_u16(objPixels + x);
            hasObj = vmvnq_u16(vceqq_u16(color, clear));
            priority = vmovl_u8(vld1_u8(objPrio + x));
            const uint16x8_t front = vandq_u16(hasObj, vcleq_u16(priority, bgPrio));
            const uint16x8_t behind = vandq_u16(vbicq_u16(hasObj, front), vcleq_u16(priority, secondPrio));
            second = vbslq_u16(front, top, vbslq_u16(behind, color, second));
            secondBit = vbslq_u16(front, topBit, vbslq_u16(behind, objectBit, secondBit));
            top = vbslq_u16(front, color, top);
            topBit = vbslq_u16(front, objectBit, topBit);
            semiFront = vandq_u16(front, vcgtq_u16(vmovl_u8(vld1_u8(objSemi + x)), zero));
        }
        const uint16x8_t secondOk = vtstq_u16(secondBit, secondTargets);
        const uint16x8_t firstOk = vtstq_u16(topBit, firstTargets);
        const uint16x8_t semiBlend = vandq_u16(semiFront, secondOk);
        uint16x8_t alpha = semiBlend;
        if (effect == 1) alpha = vorrq_u16(alpha, vandq_u16(firstOk, secondOk));
        uint16x8_t pixel = top;
        if (NeonAny(alpha))
            pixel = vbslq_u16(alpha, NeonBlend(top, second, (uint16_t)eva, (uint16_t)evb), pixel);
        if (effect >= 2) {
            const uint16x8_t faded = vbicq_u16(firstOk, semiBlend);
            if (NeonAny(faded))
                pixel = vbslq_u16(faded, NeonFade(top, (uint16_t)evy, effect == 2), pixel);
        }
        StoreArgb8(dst + x, pixel, vdup_n_u8(255));
        if (collect) {
            uint16x8_t message = zero;
            for (int i = 0; i < dockedCount; i++) {
                const uint16x8_t color = vld1q_u16(layers[dockedLayers[i]] + x);
                message = vorrq_u16(message, vmvnq_u16(vceqq_u16(color, clear)));
            }
            const uint16x8_t hidden = sHudLayer ? message : zero;
            const uint16x8_t objectKey = vmlaq_n_u16(vld1q_u16(objIndex + x), priority, PORT_OAM_CAPACITY);
            const uint16x8_t occlusion = vbslq_u16(hasObj, objectKey, vdupq_n_u16(UINT16_MAX));
            vst1_u8(sMsgMask + row + x, vmovn_u16(vandq_u16(message, vdupq_n_u16(1))));
            vst1_u8(sOccBg + row + x, vmovn_u16(vbicq_u16(bgPrio, hidden)));
            vst1_u8(sOccBgLayer + row + x, vmovn_u16(vbicq_u16(bgLayer, hidden)));
            vst1q_u16(sOccObj + row + x, vbicq_u16(occlusion, hidden));
        }
    }
    sNeonEffectUsed = true;
}
#endif

static void ComposeLine(int y, uint16_t dispcnt, const int* bgOn, const int* bgPrio, uint32_t* frame, int objects) {
    /* Resolve this row's TLS buffers once; contents remain live. */
    const uint16_t* const clPalette = PLTT16;
    uint16_t (*const clBgLine)[PORT_MAX_W] = sBgLine;
    uint8_t* const clInWorld = sInWorld;
    uint16_t* const clObjLine = sObjLine;
    uint8_t* const clObjPrio = sObjPrio;
    uint8_t* const clObjSemi = sObjSemi;
    uint16_t* const clObjIndex = sObjIndex;
    uint8_t* const clWinMask = sWinMask;
    int w = gPortScreen.width;
    uint32_t* dst = frame + y * w;
    uint16_t bldcnt = IO16(0x50), bldalpha = IO16(0x52);
    int eva = bldalpha & 31, evb = (bldalpha >> 8) & 31;
    int evy = IO16(0x54) & 31, effect = (bldcnt >> 6) & 3;
    uint16_t backdrop = clPalette[0] & 0x7FFF;
    int order[4], n = 0, p, b, x, docked = 0;
    /* The HD title's picture (BG1 off, drawn HD): the white around it is the picture's own paper, which fades with
       the picture's palette, not the system backdrop (faded on its own, it went black at once). */
    if ((sTitleArtHd & 2) && (((const uint16_t*)gTitleSoraBgPalette)[31] & 0x7FFF) == 0x7FFF)
        backdrop = clPalette[(gBgPaletteBank[1] & 15) * 16 + 31] & 0x7FFF;
    /* Wide margins where no layer draws: the room's own void colour (a map's
       uniform padding), not the system backdrop. A room can end inside its
       map with nothing past it, which showed black or white beside the void
       the rest of the margin has (#56). The GBA's 240x160 is untouched. */
    uint16_t marginFill = TRANSPARENT;
    int gyLine = y - gPortScreen.originY;
    int collect = objects && (sHudLayer || sHdText || sMainHdAny || PortHd2dActive());
    int scene102Fill = gPortScreen.wide && !sBattleView && sBgLatch[3].valid && !sCanvas[3] &&
        sPreliminarRecipe[3] && sPreliminarRecipe[3]->v[0] == 102;
    int row = y * w;

    if (eva > 16) eva = 16;
    if (evb > 16) evb = 16;
    if (evy > 16) evy = 16;
    for (p = 0; p < 4; p++)
        for (b = 0; b < 4; b++)
            if (bgOn[b] && !sScreenBg[b] && bgPrio[b] == p)
                order[n++] = b;
    if (gPortScreen.wide && !sBattleView)
        for (p = n - 1; p >= 0 && marginFill == TRANSPARENT; p--)
            marginFill = sWorldPadding[order[p]];
    if (collect)
        for (b = 0; b < 4; b++)
            if (bgOn[b] && sBgDockedLatched[b]) docked |= 1 << b;

#ifdef PORT_NEON
    if (objects && sProbeComposeGates) {
        unsigned flags = 1u;
        if (w != 320 || !gPortScreen.wide) flags |= 1u << 1;
        if (dispcnt & 0xE000) flags |= 1u << 2;
        if (sLineHasObjects) flags |= 1u << 3;
        if (effect && (bldcnt & 0x3F)) flags |= 1u << 4;
        if (docked || scene102Fill || sJiminyDetailCapture ||
            (sOverlay && sSpotlight && (sScreenBgMask & 2u))) flags |= 1u << 5;
        if (n > 2) flags |= 1u << 6;
        if (sLutMode) flags |= 1u << 7;
        if (bldcnt & 0x3F00) flags |= 1u << 8;
        sComposeGates[y] = (uint16_t)flags;
    }
#endif

    /* The general loop clears every pixel before any metadata or blend work
       when the separate spotlight UI covers the world. */
    if (sSpotlightClearRows && sOverlay && sSpotlight && (sScreenBgMask & 2u)) {
        for (int i = 0; i < w; i++) dst[i] = 0xFF000000u;
        return;
    }

#ifdef PORT_NEON
    int journalBegin = 0, journalEnd = 0;
    if (sJournalCentralVector && sNeonOpaqueCompose && sNeonNarrowCompose && w == 320 &&
        !gPortScreen.wide && (sJiminyDetailCapture || (sJournalPageVector && sJiminyPageCapture)) &&
        !sJiminyPaperCapture && !sLutMode && !scene102Fill &&
        !sWorldBlendActive && !(dispcnt & 0xE000) && (!effect || !(bldcnt & 0x3F)) &&
        /* Root and list pages capture only columns 0 and 200..239, from
           row 16 down; detail keeps its established rows. */
        gyLine >= (sJiminyDetailCapture ? 16 : 0) && gyLine < GBA_SCREEN_H && sLeft <= 8 && sRight >= 200 &&
        gPortScreen.originX >= 0 && gPortScreen.originX + 200 <= w &&
        ((gPortScreen.originX + 8) & 7) == 0 && !(sOverlay && sSpotlight && (sScreenBgMask & 2u))) {
        bool semi = false;
        if (objects && (bldcnt & 0x3F00))
            for (int i = gPortScreen.originX + 8; i < gPortScreen.originX + 200; i++)
                if (clObjLine[i] != TRANSPARENT && clObjSemi[i]) { semi = true; break; }
        if (!semi) {
            journalBegin = gPortScreen.originX + 8;
            journalEnd = gPortScreen.originX + 200;
            NeonOpaqueComposeRow(dst, y, gyLine, n, order, bgPrio, backdrop, marginFill,
                                 objects && sLineHasObjects, collect, (unsigned)docked, journalBegin, journalEnd);
            sJournalCentralRows[gyLine] = true;
        }
    }
    /* A second blend target alone changes nothing: with no first-target
       effect, only a semi-transparent sprite pixel can use it. */
    /* The sprite-free menu background pass feeds no journal capture and
       cannot use a second target. */
    const bool menuBg = !objects && sMenuBgVector && sNeonNarrowCompose && !gPortScreen.wide;
    bool secondIdle = !(bldcnt & 0x3F00) || menuBg;
    if (!secondIdle && !journalEnd &&
        (gPortScreen.wide ? sWideSecondVector : sNarrowSecondVector && sNeonNarrowCompose)) {
        secondIdle = true;
        if (objects && sLineHasObjects)
            for (int i = 0; i < w; i++)
                if (clObjLine[i] != TRANSPARENT && clObjSemi[i]) { secondIdle = false; break; }
    }
    if (!journalEnd && sNeonOpaqueCompose && w == 320 && (gPortScreen.wide || sNeonNarrowCompose) && !sLutMode && !scene102Fill &&
        !(dispcnt & 0xE000) && secondIdle && (!effect || !(bldcnt & 0x3F)) &&
        (menuBg || (!sJiminyDetailCapture && !sJiminyPageCapture && !sJiminyPaperCapture)) && !sWorldBlendActive &&
        !(sOverlay && sSpotlight && (sScreenBgMask & 2u)) &&
        (docked || (objects && sLineHasObjects) || n > 2 || (!objects && sWorldInspectBgVector) ||
         sMapInspectOpaqueVector || (sNarrowPlainVector && !gPortScreen.wide) ||
         (sWidePlainVector && gPortScreen.wide) || menuBg) &&
        (gPortScreen.wide ? (sLeft <= -gPortScreen.originX && sRight >= w - gPortScreen.originX) :
         (((sLeft + gPortScreen.originX) & 7) == 0 && ((sRight + gPortScreen.originX) & 7) == 0))) {
        NeonOpaqueComposeRow(dst, y, gyLine, n, order, bgPrio, backdrop, marginFill,
                             objects && sLineHasObjects, collect, (unsigned)docked, 0, w);
        if (!objects && sWorldInspectBgVector) sWorldInspectBgRows[y] = true;
        if (sMapInspectOpaqueVector && (!objects || !sLineHasObjects)) sMapInspectOpaqueRows[y] = true;
        return;
    }
    /* Colour effects and semi-transparent sprites (battles). */
    if (!journalEnd && sNeonEffectCompose && w >= 8 && !(w & 7) && w <= PORT_MAX_W && !sLutMode && !scene102Fill &&
        !(dispcnt & 0xE000) && !sJiminyDetailCapture && !sJiminyPageCapture && !sJiminyPaperCapture &&
        !sWorldBlendActive && !(sOverlay && sSpotlight && (sScreenBgMask & 2u)) &&
        (gPortScreen.wide ? (sLeft <= -gPortScreen.originX && sRight >= w - gPortScreen.originX) :
         (((sLeft + gPortScreen.originX) & 7) == 0 && ((sRight + gPortScreen.originX) & 7) == 0))) {
        NeonEffectComposeRow(dst, y, gyLine, n, order, bgPrio, backdrop, marginFill,
                             objects && sLineHasObjects, collect, (unsigned)docked, bldcnt, eva, evb, evy);
        return;
    }
#endif

    /* Most extra world scanlines contain only opaque backgrounds. Windows,
       object alpha, docked messages and colour effects retain the full path.
       Keep priority metadata identical for HUD and HD text consumers. */
    if (!sJiminyDetailCapture && gPortScreen.wide && !(dispcnt & 0xE000) &&
        (!objects || !sLineHasObjects) && !docked &&
        (effect == 0 || !(bldcnt & 0x3F)) &&
        !(sOverlay && sSpotlight && (sScreenBgMask & 2u))) {
        for (x = 0; x < w; x++) {
            int bg = -1;
            for (b = 0; b < n; b++) {
                int candidate = order[b];
                if (clBgLine[candidate][x] != TRANSPARENT) { bg = candidate; break; }
            }
            int gx = x - gPortScreen.originX;
            int margin = gx < 0 || gx >= GBA_SCREEN_W || gyLine < 0 || gyLine >= GBA_SCREEN_H;
            dst[x] = sColorLut[bg >= 0 ? clBgLine[bg][x] :
                               scene102Fill && margin ? Preliminar102ViewUnderlay(gx, gyLine) :
                               margin && marginFill != TRANSPARENT ? marginFill : clInWorld[x] ? backdrop : 0];
            if (collect) {
                sMsgMask[row + x] = 0;
                sOccBg[row + x] = bg < 0 ? 4 : (uint8_t)bgPrio[bg];
                sOccBgLayer[row + x] = bg < 0 ? 4 : (uint8_t)bg;
                sOccObj[row + x] = 0xFFFFu;
            }
        }
        return;
    }

    for (x = 0; x < w; x++) {
#ifdef PORT_NEON
        if (journalEnd && x == journalBegin) { x = journalEnd - 1; continue; }
#endif
        int gx = x - gPortScreen.originX;
        uint8_t mask = clWinMask[x];
        int margin = gx < 0 || gx >= GBA_SCREEN_W || gyLine < 0 || gyLine >= GBA_SCREEN_H;
        uint16_t bd = margin && marginFill != TRANSPARENT ? marginFill : clInWorld[x] ? backdrop : 0;
        uint16_t top, second = bd, col;
        int first, topLayer, secondLayer = LAYER_BD, bg = -1;
        int obj = objects && (mask & WIN_OBJ) && clObjLine[x] != TRANSPARENT;
        int objFront, blend;

        /* Only clear the world behind a separately composed synthesis UI.
           Fixed views draw that UI in this very pass, so clearing it would
           leave a black screen with only the later HD text visible (#16). */
        if (gx < sLeft || gx >= sRight || (sOverlay && sSpotlight && (sScreenBgMask & 2u))) {
            dst[x] = 0xFF000000u;
            continue;
        }
        /* Find the first visible BG once. Composition and HD occlusion use
           the same priority decision; the second layer is needed only for
           alpha, not for opaque pixels or brightness effects. */
        for (first = 0; first < n; first++) {
            b = order[first];
            if ((mask & WIN_BG(b)) && clBgLine[b][x] != TRANSPARENT) {
                bg = b;
                break;
            }
        }
        if (bg < 0 && scene102Fill && margin)
            bd = Preliminar102ViewUnderlay(gx, gyLine);
        if (collect) {
            int message = 0;
            if (docked)
                for (b = 0; b < 4; b++)
                    if ((docked & (1 << b)) && (mask & WIN_BG(b)) && clBgLine[b][x] != TRANSPARENT)
                        message = 1;
            sMsgMask[row + x] = (uint8_t)message;
            if (!(mask & WIN_OBJ) || (message && sHudLayer)) {
                sOccBg[row + x] = sOccBgLayer[row + x] = 0;
                sOccObj[row + x] = 0;
            } else {
                sOccBg[row + x] = bg < 0 ? 4 : (uint8_t)bgPrio[bg];
                sOccBgLayer[row + x] = bg < 0 ? 4 : (uint8_t)bg;
                sOccObj[row + x] = clObjLine[x] != TRANSPARENT ?
                    (uint16_t)(clObjPrio[x] * PORT_OAM_CAPACITY + clObjIndex[x]) : 0xFFFFu;
            }
        }
        objFront = obj && (bg < 0 || clObjPrio[x] <= bgPrio[bg]);
        topLayer = objFront ? LAYER_OBJ : bg < 0 ? LAYER_BD : bg;
        top = objFront ? clObjLine[x] : bg < 0 ? bd : clBgLine[bg][x];
        blend = (objFront && clObjSemi[x]) ||
                ((mask & WIN_SFX) && effect == 1 && (bldcnt & (1 << topLayer)));
        if (sJiminyDetailCapture && objects && gx >= 0 && gx < 3 &&
            PortJiminyPaperPixel(topLayer, blend, gx, gyLine))
            sJiminyPageRows[gyLine].leftOwned |= (uint8_t)(1u << gx);
        if (sJiminyPageCapture && !sJiminyDetailCapture && objects && gx == 0 && gyLine >= 16 && gyLine < 160 &&
            bgOn[1] && (mask & WIN_BG(1))) {
            uint32_t left = JiminyBgColor(clBgLine[1][x], mask & WIN_SFX, bldcnt, effect, evy);
            sJiminyPageRows[gyLine].guide = left;
            if (sJiminyCoverCapture) sJiminyPageRows[gyLine].ground = left;
        }
        if (sJiminyPageCapture && objects && gx >= 200 && gx < 240 && gyLine >= 16 && gyLine < 160) {
            PortJiminyPageRow* row = &sJiminyPageRows[gyLine];
            row->kind = sJiminyCoverCapture ? PORT_JIMINY_COVER :
                sJiminyDetailCapture ? PORT_JIMINY_DETAIL : PORT_JIMINY_LIST;
            /* PAGE ends above row20; rows20..23 already contain the
               shaded paper edge in the native list and detail maps. */
            if (gyLine >= 20 && gx >= 224 && topLayer == 1 && !blend)
                row->owned |= (uint16_t)(1u << (gx - 224));
            if (bgOn[1] && (mask & WIN_BG(1))) {
                if (gx == 200) { /* native paper/rules, safely inside the shaded edge */
                    /* PAGE occupies BG1 above row24; it is foreground, not
                       paper to repeat into the new page. */
                    int border = sJiminyCoverCapture ? 24 : 136;
                    uint16_t paper = sJiminyDetailCapture && gyLine < 24 ? clPalette[63] & 0x7FFF :
                        gyLine == 159 ? clPalette[border] & 0x7FFF : clBgLine[1][x];
                    row->fill = JiminyBgColor(paper, mask & WIN_SFX, bldcnt, effect, evy);
                    row->border = JiminyBgColor(clPalette[border] & 0x7FFF, mask & WIN_SFX, bldcnt, effect, evy);
                    if (!sJiminyCoverCapture)
                        row->ground = JiminyBgColor(clPalette[31] & 0x7FFF, mask & WIN_SFX, bldcnt, effect, evy);
                }
                if (gx == 232 && sJiminyDetailCapture) row->guide = gyLine >= 24 && clBgLine[1][x] == (clPalette[133] & 0x7FFF) ?
                    JiminyBgColor(clPalette[59] & 0x7FFF, mask & WIN_SFX, bldcnt, effect, evy) : row->fill;
            }
        }
        if (sJiminyPaperCapture && objects && gx >= 0 && gx < 240 && gyLine >= 16 && gyLine < 160) {
            int binder = objFront && clObjIndex[x] < PORT_OAM_CAPACITY &&
                sOamHd[clObjIndex[x]].tiles == gJiminyBinderRingTiles &&
                sOamHd[clObjIndex[x]].frame == gJiminyBinderRingFrame0;
            sJiminyPaperMask[gyLine * 240 + gx] = (uint8_t)(PortJiminyBookPixel(
                sJiminyBookFrame != NULL, topLayer, blend, gx, gyLine) ||
                PortJiminyBookObject(sJiminyBookFrame != NULL, topLayer, blend, binder, gx, gyLine));
        }
        if (blend) {
            if (objFront) {
                if (bg >= 0) { second = clBgLine[bg][x]; secondLayer = bg; }
            } else if (bg >= 0) {
                int next = -1;
                for (b = first + 1; b < n; b++) {
                    int k = order[b];
                    if ((mask & WIN_BG(k)) && clBgLine[k][x] != TRANSPARENT) { next = k; break; }
                }
                if (obj && (next < 0 || clObjPrio[x] <= bgPrio[next])) {
                    second = clObjLine[x]; secondLayer = LAYER_OBJ;
                } else if (next >= 0) {
                    second = clBgLine[next][x]; secondLayer = next;
                }
            }
        }
        col = top;
        if (objFront && clObjSemi[x] && (bldcnt & (0x100 << secondLayer))) {
            col = Blend(top, second, eva, evb);
        } else if ((mask & WIN_SFX) && (bldcnt & (1 << topLayer))) {
            switch (effect) {
                case 1:
                    if (bldcnt & (0x100 << secondLayer)) col = Blend(top, second, eva, evb);
                    break;
                case 2: col = Brighten(top, evy); break;
                case 3: col = Darken(top, evy); break;
            }
        }
        dst[x] = sColorLut[col];
        if (sWorldBlendActive && !sWorldBlendScreen) {
            int at = row + x;
            sWorldBlendNative[at] = sWorldBlendMask[at] ?
                sColorLut[NativeWorldColor(x, mask, order, n, bgPrio, bd, bldcnt, effect, eva, evb, evy)] : dst[x];
            if (sWorldBlendMask[at] && (mask & (WIN_SFX | WIN_OBJ)) == (WIN_SFX | WIN_OBJ) &&
                topLayer == 2 && blend && effect == 1 && eva == 16 && evb == 16 &&
                (bldcnt & (0x100 << secondLayer))) {
                sWorldBlendAdd[at] = sColorLut[top];
                dst[x] = sColorLut[second];
            }
        }
        if (sJiminyDetailCapture && objects && (gx == 0 || gx == 239) && gyLine >= 16 && gyLine < 40)
            PortJiminyRecordNameEdge(sJiminyNameEdges, topLayer, blend, gx, gyLine, dst[x]);
    }
}

/* ---- frame ------------------------------------------------------------------ */

static void LatchAffine(int force) {
    int a;

    for (a = 0; a < 2; a++) {
        uint32_t rx = IO32(0x28 + a * 0x10), ry = IO32(0x2C + a * 0x10);
        if (force || rx != sAffLatchX[a]) {
            sAffLatchX[a] = rx;
            sAffX[a] = Sext28(rx);
        }
        if (force || ry != sAffLatchY[a]) {
            sAffLatchY[a] = ry;
            sAffY[a] = Sext28(ry);
        }
    }
}

static void StepAffine(int lines) {
    int a;

    for (a = 0; a < 2; a++) {
        sAffX[a] += (int16_t)IO16(0x22 + a * 0x10) * lines;
        sAffY[a] += (int16_t)IO16(0x26 + a * 0x10) * lines;
    }
}

void PortBgClip(int bg, int on) {
    if ((unsigned)bg < 4) sBgClip[bg] = on;
}

void PortBgSplitBands(int bg, int enabled) {
    if ((unsigned)bg < 4) sBgSplitBands[bg] = enabled;
}

static void SplitBgLine(int b, int gy) {
    static PPU_TLS uint16_t tmp[PORT_MAX_W];
    int w = gPortScreen.width, m = PortScreenMarginX(), split = sBgSplit[b], x;

    memcpy(tmp, sBgLine[b], (size_t)w * 2);
    for (x = 0; x < w; x++) {
        int gx = x - gPortScreen.originX, c;
        if (gx < split - m)
            c = gx + m;
        else if (gx >= split + m)
            c = gx - m;
        else {
            if (sBgSplitBands[b] && (gy < 8 || gy >= 152)) {
                /* Repeat the outermost complete tile of the stat-side band.
                   This excludes OBJ cursors, text and the battle backdrop. */
                c = gPortScreen.originX + GBA_SCREEN_W - 8 + ((gx - split + m) & 7);
                sBgLine[b][x] = (c >= 0 && c < w) ? tmp[c] : TRANSPARENT;
                continue;
            }
            sBgLine[b][x] = TRANSPARENT;
            continue;
        }
        c += gPortScreen.originX;
        sBgLine[b][x] = (c >= 0 && c < w) ? tmp[c] : TRANSPARENT;
    }
}

/* A menu layer that is not split (the link battle's options): its top and bottom bars and the title plate reach the
   GBA screen's edges, so they go on to the window's in the colour they have there. */
static void CarryBgBands(int b, int gy) {
    int x, x0 = gPortScreen.originX, x1 = x0 + GBA_SCREEN_W - 1;
    const int band = gy < 16 || gy >= 152;

    for (x = 0; x < x0; x++)
        sBgLine[b][x] = band ? sBgLine[b][x0] : TRANSPARENT;
    for (x = x1 + 1; x < gPortScreen.width; x++)
        sBgLine[b][x] = band ? sBgLine[b][x1] : TRANSPARENT;
}

/* The screen layer's line gy: menu layers only, transparent elsewhere. */
#ifdef PORT_NEON
static void NeonScreenComposeRow(uint32_t* dst, int gy, int width, int start, int n,
                                 const int* order, const int* priorities, unsigned eva, bool spotlightAlpha) {
    const uint16_t (*const layers)[PORT_MAX_W] = sBgLine;
    const uint16_t* const obj = sScrLine + start;
    const uint8_t* const objPrio = sScrPrio + start;
    const uint16_t* const objIndex = sScrIndex + start;
    const uint8_t* const semi = sScrSemi + start;
    const uint16x8_t zero = vdupq_n_u16(0);
    const uint16x8_t clear = vdupq_n_u16(TRANSPARENT);
    const uint8x8_t spriteAlpha = vdup_n_u8((uint8_t)SDL_min(eva * 16, 255u));
    const bool collect = sHdText || sScreenHdAny;
    const int row = gy * width;
    uint16x8_t prioByLayer[4], layerIds[4];
    for (int i = 0; i < n; i++) {
        prioByLayer[i] = vdupq_n_u16((uint16_t)priorities[order[i]]);
        layerIds[i] = vdupq_n_u16((uint16_t)order[i]);
    }
    if (!collect) {
        memset(sScreenOccBg + row, 0, width);
        memset(sScreenOccBgLayer + row, 0, width);
        memset(sScreenOccObj + row, 0, (size_t)width * sizeof(*sScreenOccObj));
    }
    for (int x = 0; x < width; x += 8) {
        uint16x8_t pixel = zero, hasBg = zero;
        uint16x8_t bgPrio = vdupq_n_u16(4), bgLayer = vdupq_n_u16(4);
        for (int i = n - 1; i >= 0; i--) {
            const uint16x8_t color = vld1q_u16(layers[order[i]] + start + x);
            const uint16x8_t visible = vmvnq_u16(vceqq_u16(color, clear));
            hasBg = vorrq_u16(hasBg, visible);
            pixel = vbslq_u16(visible, color, pixel);
            bgPrio = vbslq_u16(visible, prioByLayer[i], bgPrio);
            bgLayer = vbslq_u16(visible, layerIds[i], bgLayer);
        }
        const uint16x8_t object = vld1q_u16(obj + x);
        const uint16x8_t hasObj = vmvnq_u16(vceqq_u16(object, clear));
        const uint16x8_t priority = vmovl_u8(vld1_u8(objPrio + x));
        const uint16x8_t front = vandq_u16(hasObj, vcleq_u16(priority, bgPrio));
        pixel = vbslq_u16(front, object, pixel);
        const uint8x8_t semiFront = vand_u8(vmovn_u16(front), vcgt_u8(vld1_u8(semi + x), vdup_n_u8(0)));
        uint8x8_t alpha = vbsl_u8(semiFront, spriteAlpha, vmovn_u16(vorrq_u16(hasBg, hasObj)));
        if (spotlightAlpha) {
            const uint16x8_t bg0Top = vandq_u16(hasBg, vandq_u16(vceqq_u16(bgLayer, zero), vmvnq_u16(front)));
            alpha = vbsl_u8(vmovn_u16(bg0Top), spriteAlpha, alpha);
        }
        StoreArgb8(dst + x, pixel, alpha);
        if (collect) {
            const uint16x8_t objectKey = vmlaq_n_u16(vld1q_u16(objIndex + x), priority, PORT_OAM_CAPACITY);
            vst1_u8(sScreenOccBg + row + x, vmovn_u16(bgPrio));
            vst1_u8(sScreenOccBgLayer + row + x, vmovn_u16(bgLayer));
            vst1q_u16(sScreenOccObj + row + x, vbslq_u16(hasObj, objectKey, vdupq_n_u16(UINT16_MAX)));
        }
    }
    sNeonScreenRows[gy] = true;
}
#endif

static void ComposeOverlayPixels(int gy, uint16_t dispcnt, const int* bgOn, const int* bgPrio, int nativeWorld) {
    int wo = gPortOverlayW, w = gPortScreen.width;
    int originO = (wo - GBA_SCREEN_W) / 2;
    uint32_t* dst = (nativeWorld ? sWorldBlendNative : gPortOverlay) + gy * wo;
    const uint16_t* objLine = nativeWorld ? sScrBlendLine : sScrLine;
    const uint8_t* objPrio = nativeWorld ? sScrBlendPrio : sScrPrio;
    const uint8_t* objSemi = nativeWorld ? sScrBlendSemi : sScrSemi;
    uint16_t bldcnt = IO16(0x50), bldalpha = IO16(0x52);
    int eva = ((bldalpha & 31) > 16 ? 16 : (bldalpha & 31)), evb = (((bldalpha >> 8) & 31) > 16 ? 16 : ((bldalpha >> 8) & 31));
    int evy = ((IO16(0x54) & 31) > 16 ? 16 : (IO16(0x54) & 31)), effect = (bldcnt >> 6) & 3;
    int order[4], n = 0, p, b, ox;

    for (p = 0; p < 4; p++)
        for (b = 0; b < 4; b++)
            if (bgOn[b] && sScreenBg[b] && bgPrio[b] == p)
                order[n++] = b;
#ifdef PORT_NEON
    const int start = gPortScreen.originX - originO;
    if (sNeonScreenCompose && !nativeWorld && !sWorldBlendActive && !sLutMode &&
        w == 320 && !(wo & 7) && start >= 0 && start + wo <= w &&
        -originO >= sLeft && wo - originO <= sRight &&
        !(dispcnt & 0xE000) && !(bldcnt & 0x3F00) && (!effect || !(bldcnt & 0x3F))) {
        NeonScreenComposeRow(dst, gy, wo, start, n, order, bgPrio, (unsigned)eva, false);
        return;
    }
    /* In synthesis BG1 is above BG0 and the effect targets BG0 over BG1-3.
       BG0 can therefore only blend over the world below, never another BG.
       Semi-transparent objects keep the general compositor. */
    if (sSpotlightOverlayFast && sSpotlight && sNeonScreenCompose && !nativeWorld &&
        !sWorldBlendActive && !sLutMode && w == 320 && wo == 240 && start >= 0 && start + wo <= w &&
        -originO >= sLeft && wo - originO <= sRight && !(dispcnt & 0xE000) &&
        bldcnt == 0x0e41 && n == 2 && order[0] == 1 && order[1] == 0) {
        bool opaqueObjects = true;
        for (int i = start; i < start + wo; i++)
            if (sScrLine[i] != TRANSPARENT && sScrSemi[i]) { opaqueObjects = false; break; }
        if (opaqueObjects) {
            NeonScreenComposeRow(dst, gy, wo, start, n, order, bgPrio, (unsigned)eva, true);
            sSpotlightScreenRows[gy] = true;
            return;
        }
    }
#endif
    for (ox = 0; ox < wo; ox++) {
        int gx = ox - originO, x = gx + gPortScreen.originX, i, found = 0, objDone = 0;
        int topLayer = LAYER_BD, secondLayer = LAYER_BD;
        uint16_t top = 0, second = 0, col;
        uint8_t mask;

        dst[ox] = 0;
        if (!nativeWorld) {
            sScreenOccBg[gy * wo + ox] = 0;
            sScreenOccBgLayer[gy * wo + ox] = 0;
            sScreenOccObj[gy * wo + ox] = 0;
        }
        if (x < 0 || x >= w || gx < sLeft || gx >= sRight)
            continue;
        mask = sWinMask[x];
        if (!nativeWorld && (sHdText || sScreenHdAny) && (mask & WIN_OBJ)) {
            int occ = 4, occLayer = 4;
            for (i = 0; i < n; i++) {
                if ((mask & WIN_BG(order[i])) && sBgLine[order[i]][x] != TRANSPARENT) {
                    occ = bgPrio[order[i]];
                    occLayer = order[i];
                    break;
                }
            }
            sScreenOccBg[gy * wo + ox] = (uint8_t)occ;
            sScreenOccBgLayer[gy * wo + ox] = (uint8_t)occLayer;
            sScreenOccObj[gy * wo + ox] = sScrLine[x] != TRANSPARENT ?
                (uint16_t)(sScrPrio[x] * PORT_OAM_CAPACITY + sScrIndex[x]) : 0xFFFF;
        }
        for (i = 0; i <= n && found < 2; i++) {
            int prio = (i < n) ? bgPrio[order[i]] : 4;
            if (!objDone && (mask & WIN_OBJ) && objLine[x] != TRANSPARENT && objPrio[x] <= prio) {
                objDone = 1;
                if (found++ == 0) {
                    top = objLine[x];
                    topLayer = LAYER_OBJ;
                } else {
                    second = objLine[x];
                    secondLayer = LAYER_OBJ;
                }
                if (found == 2)
                    break;
            }
            if (i < n && (mask & WIN_BG(order[i])) && sBgLine[order[i]][x] != TRANSPARENT) {
                if (found++ == 0) {
                    top = sBgLine[order[i]][x];
                    topLayer = order[i];
                } else {
                    second = sBgLine[order[i]][x];
                    secondLayer = order[i];
                }
            }
        }
        if (found == 0)
            continue;
        col = top;
        {
            uint32_t alpha = 0xFF000000u;
            int blend = (topLayer == LAYER_OBJ && objSemi[x]) || ((mask & WIN_SFX) && effect == 1 && (bldcnt & (1 << topLayer)));
            /* 16/16 is addition, not source-over alpha. Keep the background
             * light separate until the HD illustration is actually drawn.
             * The native canvas below remains an exact failure fallback. */
            if (!nativeWorld && sWorldBlendActive && sWorldBlendScreen && sWorldBlendMask[gy * wo + ox] &&
                (mask & (WIN_SFX | WIN_OBJ)) == (WIN_SFX | WIN_OBJ) &&
                topLayer == 2 && blend && effect == 1 && eva == 16 && evb == 16 &&
                found == 2 && (bldcnt & (0x100 << secondLayer))) {
                sWorldBlendAdd[gy * wo + ox] = sColorLut[top];
                dst[ox] = sColorLut[second];
                continue;
            }
            if (blend) {
                if (found == 2 && (bldcnt & (0x100 << secondLayer)))
                    col = Blend(top, second, eva, evb);
                else
                    alpha = (uint32_t)(eva * 16 > 255 ? 255 : eva * 16) << 24; /* over the world below */
            } else if ((mask & WIN_SFX) && (bldcnt & (1 << topLayer))) {
                if (effect == 2)
                    col = Brighten(top, evy);
                else if (effect == 3)
                    col = Darken(top, evy);
            }
            dst[ox] = (sColorLut[col] & 0x00FFFFFFu) | alpha;
        }
    }
}

static void ComposeOverlayLine(int gy, uint16_t dispcnt, const int* bgOn, const int* bgPrio) {
    ComposeOverlayPixels(gy, dispcnt, bgOn, bgPrio, 0);
    if (sWorldBlendActive && sWorldBlendScreen) ComposeOverlayPixels(gy, dispcnt, bgOn, bgPrio, 1);
}

/* Extend authored title bands over the plain margin, before presentation.
   Sample each uncomposited layer, never the illustration/lettering. Keep
   hardware alpha and palette effects; the title margin is palette white. */
static void BuildTitleBands(int gy, const int* bgOn) {
    int side;
    if (!sTitleBands || gy < 0 || gy >= GBA_SCREEN_H || sEnvTitleBandsOff) return;
    for (side = 0; side < 2; side++) {
        int edge = gPortScreen.originX + (side ? GBA_SCREEN_W - 1 : 0);
        int step = side ? -1 : 1, k, layer = -1, objSemi = 0;
        uint16_t c = TRANSPARENT, white = PLTT16[31] & 0x7FFF;
        uint16_t ctrl = IO16(0x50), alpha = IO16(0x52);
        int effect = (ctrl >> 6) & 3;
        /* The press-start strip is BG0; its edge is a flat run. */
        if (bgOn[0] && sBgLine[0][edge] != TRANSPARENT) {
            c = sBgLine[0][edge];
            for (k = 0; k < 8 && sBgLine[0][edge + k * step] == c; k++) {}
            if (k == 8) layer = 0;
        }
        /* The brightness footer is an OBJ rooted at the native edge.
           Its authored band begins at y=143; labels remain inside. */
        if (gy >= 143) {
            /* Title signs can be assigned to the independent screen layer.
               Its black underline must be sampled there too. */
            int sample = sTitleSampleLine[edge] != TRANSPARENT;
            int screen = sOverlay && sScrLine[edge] != TRANSPARENT;
            const uint16_t* line = sample ? sTitleSampleLine : screen ? sScrLine : sObjLine;
            if (line[edge] != TRANSPARENT) {
                uint16_t obj = line[edge];
                for (k = 0; k < 8 && line[edge + k * step] == obj; k++) {}
                if (k == 8) {
                    c = obj; layer = LAYER_OBJ;
                    objSemi = sample ? sTitleSampleSemi[edge] : screen ? sScrSemi[edge] : sObjSemi[edge];
                }
            }
        }
        if (layer < 0) continue;
        if (sTitleBarHd) {
            /* The HD illustration covers the presenter's old margin bands.
               Extend the actual BG0 run before queueing its smooth HD bar,
               so both its pink stripe and black footer reach the edge. */
            int x, begin = side ? edge + 1 : 0, end = side ? gPortScreen.width : edge;
            for (x = begin; x < end; x++) {
                if (layer == 0) sBgLine[0][x] = c;
            }
        }
        if ((layer == LAYER_OBJ && objSemi) ||
            (effect == 1 && (ctrl & (1 << layer))))
            c = Blend(c, white, (alpha & 31) > 16 ? 16 : alpha & 31,
                      ((alpha >> 8) & 31) > 16 ? 16 : (alpha >> 8) & 31);
        else if (ctrl & (1 << layer)) {
            int evy = IO16(0x54) & 31;
            if (evy > 16) evy = 16;
            if (effect == 2) c = Brighten(c, evy);
            if (effect == 3) c = Darken(c, evy);
        }
        sTitleBand[side][gy] = sColorLut[c];
        sTitleBandObj[side][gy] = layer == LAYER_OBJ;
    }
}

/* The press-start bar with the HD title: BG0's runs on this line handed over as the picture would show them (BLDY,
   a blend only with the backdrop), drawn smooth by the HD layer; BG0 then leaves them to it. */
static void TitleBarLine(int y, int gy) {
    uint16_t ctrl = IO16(0x50), alpha = IO16(0x52);
    int effect = (ctrl >> 6) & 3, x = 0, w = gPortScreen.width;
    uint32_t run[256];
    if (!sTitleBarHd || gy < 0 || gy >= GBA_SCREEN_H)
        return;
    while (x < w) {
        int x0, n = 0;
        if (sBgLine[0][x] == TRANSPARENT) { x++; continue; }
        x0 = x;
        while (x < w && sBgLine[0][x] != TRANSPARENT && n < 256) {
            uint16_t c = sBgLine[0][x];
            if (effect == 1 && (ctrl & 1) && (ctrl & 0x2000)) /* only the backdrop is under it (BG1 is drawn HD) */
                c = Blend(c, PLTT16[0] & 0x7FFF, PPU_MIN(16, alpha & 31), PPU_MIN(16, (alpha >> 8) & 31));
            else if ((ctrl & 1) && effect == 2)
                c = Brighten(c, PPU_MIN(16, IO16(0x54) & 31));
            else if ((ctrl & 1) && effect == 3)
                c = Darken(c, PPU_MIN(16, IO16(0x54) & 31));
            run[n++] = sColorLut[c];
            sBgLine[0][x++] = TRANSPARENT;
        }
        PortHdTitleBarRow(y, x0, n, run);
    }
}

typedef struct PpuRowTimes {
    uint64_t backgrounds, objects, compose, overlay;
    uint32_t bgCount[4];
    uint64_t bgTicks[4], layerTicks[4];
} PpuRowTimes;
static PpuRowTimes sPpuRowTimes[PORT_MAX_H];
static int sPpuSampleRows;

static int sMenuBgCopy;
/* The world rows above and below the GBA picture while the separate spotlight
   UI covers the world: ComposeLine paints them black and nothing reads their
   layer lines. Rows with per-row state (affine layers, world name, title art,
   narrow sides, staged scene actors) keep the full path. */
static bool SpotlightMarginRow(int gy, uint16_t dispcnt) {
    return sSpotlightSkipMargins && sSpotlightClearRows && sOverlay && sSpotlight && (sScreenBgMask & 2u) &&
        (gy < 0 || gy >= GBA_SCREEN_H) && !(dispcnt & 7) && !sSceneNarrow && !sWorldNameOn &&
        !sTitleBands && !sTitleBarHd && !sTitleArtHd && !sTitleLogoBgHd && !sPreliminarRecipe[1] && !sPreliminarRecipe[2] && !sPreliminarRecipe[3] &&
        sEventBackdropProfile != 97 && sActorSceneKey != EVENT_130_HOLLOWBASTION_E1;
}

static void SkipSpotlightMarginRow(int y, int gy, uint16_t dispcnt) {
    const int w = gPortScreen.width;
    if (sHdText) {
        sBgGlyphRowsOnly = true;
        for (int b = 0; b < 4; b++)
            if (dispcnt & (0x100 << b))
                DrawTextBg(b, gy, dispcnt, NULL);
        sBgGlyphRowsOnly = false;
    }
    for (int x = 0; x < w; x++) gPortFrame[y * w + x] = 0xFF000000u;
    if (!gPortScreen.wide)
        for (int x = 0; x < w; x++) gPortMenuBackground[y * w + x] = 0xFF000000u;
}

static void RenderLine(int y, int gy) {
    PpuRowTimes* const rowTimes = sPpuSampleRows ? &sPpuRowTimes[y] : NULL;
    uint64_t stage = rowTimes ? SDL_GetPerformanceCounter() : 0;
    uint16_t dispcnt = IO16(0x00);
    int mode = dispcnt & 7;
    int bgOn[4] = { 0, 0, 0, 0 }, bgPrio[4];
    int b, w = gPortScreen.width;

    if (dispcnt & 0x80) {
        uint32_t* dst = gPortFrame + y * w;
        int x;
        for (x = 0; x < w; x++) {
            int gx = x - gPortScreen.originX;
            dst[x] = (gx < sLeft || gx >= sRight) ? 0xFF000000u : 0xFFFFFFFFu;
            gPortMenuBackground[y * w + x] = dst[x];
        }
        return;
    }
    if (SpotlightMarginRow(gy, dispcnt)) {
        SkipSpotlightMarginRow(y, gy, dispcnt);
        return;
    }

    {
        /* every layer off between two modes: the backdrop's colour is the whole picture, also past the cartridge's */
        const int whole = !gPortScreen.wide || !(dispcnt & 0x1F80);
        int x, inside = whole || (gy >= 0 && gy < GBA_SCREEN_H);
        for (x = 0; x < w; x++) {
            int gx = x - gPortScreen.originX;
            sInWorld[x] = inside && (whole || (gx >= 0 && gx < GBA_SCREEN_W));
        }
    }

    for (b = 0; b < 4; b++) {
        bgPrio[b] = IO16(0x08 + b * 2) & 3;
        if (!(dispcnt & (0x100 << b)))
            continue;
        switch (mode) {
            case 0:
                bgOn[b] = 1;
                break;
            case 1:
                bgOn[b] = b <= 2;
                break;
            case 2:
                bgOn[b] = b >= 2;
                break;
            default:
                bgOn[b] = b == 2;
                break;
        }
    }
    if (sTitleLogoBgHd)
        bgOn[2] = 0; /* the title's logo: drawn HD over the picture (QueueMainHdParts) */
    if (sTitleArtHd & 1)
        bgOn[0] = 0; /* the title's illustration: drawn HD under the picture (TitleArtQueue) */
    if (sTitleArtHd & 2)
        bgOn[1] = 0;
    LibraryScanline libraryPair;
    LibraryScanline* sharedLibrary = NULL;
    if (mode == 0 && w <= LIBRARY_PAIR_WIDTH && bgOn[2] && bgOn[3] &&
            sBgLatch[2].valid && sBgLatch[3].valid && sPreliminarRecipe[2] &&
            sPreliminarRecipe[3] && sPreliminarRecipe[2]->v[0] == 130 &&
            sPreliminarRecipe[3]->v[0] == 130) {
        const char* enabled;
        PORT_ENV_ONCE(enabled, PortTunedEnv, "KHCOM_PPU_LIBRARY_PAIR");
        if (enabled) {
            libraryPair.prepared = false;
            sharedLibrary = &libraryPair;
        }
    }
    for (b = 0; b < 4; b++) {
        if (!bgOn[b])
            continue;
        const bool affine = b >= 2 && (mode == 2 || (mode == 1 && b == 2));
        const uint64_t layerStart = rowTimes ? SDL_GetPerformanceCounter() : 0;
        const int kind = rowTimes ? (mode >= 3 ? 3 : affine ? 2 : !!(IO16(0x08 + 2*b) & 0x80)) : 0;
        if (mode >= 3)
            DrawBitmapBg(mode, gy, dispcnt);
        else if (affine)
            DrawAffineBg(b, gy, dispcnt);
        else
            DrawTextBg(b, gy, dispcnt, sharedLibrary);
        if (b == 0 && sMarefFlame >= 0 && gy < 0) DrawMarefFlameTop(gy);
        if (rowTimes) {
            rowTimes->bgCount[kind]++;
            const uint64_t ticks = SDL_GetPerformanceCounter() - layerStart;
            rowTimes->bgTicks[kind] += ticks;
            rowTimes->layerTicks[b] = ticks;
        }
        if (sOverlay && sScreenBg[b] && sBgSplit[b])
            SplitBgLine(b, gy);
        else if (sOverlay && sScreenBg[b] && sBgSplitBands[b])
            CarryBgBands(b, gy);
        else if (sBgClip[b] && !(sOverlay && sScreenBg[b])) {
            /* its wrapped columns would show in the margins */
            int x;
            for (x = 0; x < w; x++)
                if (x - gPortScreen.originX < 0 || x - gPortScreen.originX >= GBA_SCREEN_W)
                    sBgLine[b][x] = TRANSPARENT;
        }
    }
    if (bgOn[1]) TitleArtFadeLine(gy, 1);
    if (bgOn[0] && sTitleArtFadeBg0) TitleArtFadeLine(gy, 0);
    if (rowTimes) {
        const uint64_t now = SDL_GetPerformanceCounter();
        rowTimes->backgrounds = now - stage;
        stage = now;
    }
    DrawObjs(gy, dispcnt);
    BuildTitleBands(gy, bgOn);
    if (bgOn[0]) TitleBarLine(y, gy);
    if (rowTimes) {
        const uint64_t now = SDL_GetPerformanceCounter();
        rowTimes->objects = now - stage;
        stage = now;
    }
    BuildWindows(gy, dispcnt);
    ComposeLine(y, dispcnt, bgOn, bgPrio, gPortFrame, 1);
    /* The presenter also uses this background in non-menu narrow scenes,
       including the blank frame between modes. Never leave last frame's
       palette/fade in the buffer. */
    if (sSceneNarrow || !gPortScreen.wide) {
        /* A row without sprite pixels composes to the same colours twice.
           World light also writes its own buffers: keep that path. */
        if (sMenuBgCopy && !sLineHasObjects && !sWorldBlendActive)
            memcpy(gPortMenuBackground + y * w, gPortFrame + y * w, (size_t)w * 4);
        else
            ComposeLine(y, dispcnt, bgOn, bgPrio, gPortMenuBackground, 0);
    }
    if (sSceneNarrow)
        BuildNarrowSides(gy, dispcnt, bgOn, bgPrio);
    else if (!gPortScreen.wide)
        ClearNarrowSides(gy);
    if (rowTimes) {
        const uint64_t now = SDL_GetPerformanceCounter();
        rowTimes->compose = now - stage;
        stage = now;
    }
    if (sOverlay && gy >= 0 && gy < GBA_SCREEN_H)
        ComposeOverlayLine(gy, dispcnt, bgOn, bgPrio);
    if (rowTimes)
        rowTimes->overlay = SDL_GetPerformanceCounter() - stage;
}

/* Full-height GBA scenes (menus shown as the GBA picture with side bars):
   what lies beyond the picture's edges, built from the BG layers themselves
   so the bars are the game's own art in its own pixels and palettes. The
   scenery (the lowest enabled BG) continues mirrored, as the hardware's
   horizontal tile flip draws it; a layer above it continues only where it
   reaches the edge as a long horizontal band (a title bar, a banner, a
   panel), and is transparent elsewhere so the scenery shows; the backdrop is
   underneath. The scene's fade applies to the bars too. */
#define NARROW_SIDE_W 96
#define PLTT16_0() (PPU_PLTT_BASE[0])
static uint32_t sNarrowSide[2][GBA_SCREEN_H][NARROW_SIDE_W];
static int sNarrowSideFill;
/* per row: the colour of the layer in front of the scenery at the picture's
   edge, and whether that row was a band (2), only touched the edge (1) or
   showed the scenery (0) */
static uint32_t sNarrowEdge[2][GBA_SCREEN_H];
static uint8_t sNarrowEdgeKind[2][GBA_SCREEN_H];
/* sprite rows at the edge (PortNarrowObjBands): each row's colours and counts */
static int sNarrowObjBands;
#define OBJ_BAND_COLORS 16
static uint16_t sObjBandColor[2][GBA_SCREEN_H][OBJ_BAND_COLORS];
static uint8_t sObjBandCount[2][GBA_SCREEN_H][OBJ_BAND_COLORS];
static uint8_t sObjBandKinds[2][GBA_SCREEN_H], sObjBandTotal[2][GBA_SCREEN_H];

/* A box or title is one block of rows touching the edge; its lettering can
   cut some rows short of a band (the Moogle Shop's points box, the title's
   middle rows), but they belong to it, so a block with any band row carries
   every row on, each in its own edge colour. */
/* 2 when the layer in front of the scenery reaches the edge of row y as a
   long band, 1 when it only touches the edge, 0 when the edge shows the
   scenery itself (GBA-size scenes only; -1 otherwise) */
int PortNarrowEdgeKind(int side, int y) {
    if (!sSceneNarrow || y < 0 || y >= GBA_SCREEN_H)
        return -1;
    return sNarrowEdgeKind[side > 0][y];
}

/* Rows of sprites at the edge (the world select's bands and sliding title plate,
   PortNarrowObjBands): a row of one colour carries on as itself (a band, an
   outline); the others take the colour commonest over their whole run of rows,
   the plate's body rather than its lettering, as the margin shows once the slide
   has ended and the game's own band layer takes over. */
static int ObjBandTop(int side, int y) {
    int j, top = 0;
    for (j = 1; j < sObjBandKinds[side][y]; j++)
        if (sObjBandCount[side][y][j] > sObjBandCount[side][y][top])
            top = j;
    return top;
}

static int ObjBandMixed(int side, int y) {
    return sObjBandKinds[side][y] && sObjBandTotal[side][y] >= 8 &&
           sObjBandCount[side][y][ObjBandTop(side, y)] * 10 < sObjBandTotal[side][y] * 9;
}

static void ObjBandFill(int side, int y, uint16_t c) {
    int d;
    sNarrowEdge[side][y] = sColorLut[c & 0x7FFF];
    sNarrowEdgeKind[side][y] = 2;
    for (d = 0; d < NARROW_SIDE_W; d++)
        sNarrowSide[side][y][d] = sColorLut[c & 0x7FFF];
}

static void FinishObjBands(void) {
    int side, y;
    for (side = 0; side < 2; side++)
        for (y = 0; y < GBA_SCREEN_H; y++) {
            int z = y, k, j, best = -1, kinds = 0;
            uint32_t total[OBJ_BAND_COLORS * 4], rows[OBJ_BAND_COLORS * 4];
            uint16_t cols[OBJ_BAND_COLORS * 4];
            if (!sObjBandKinds[side][y] || sObjBandTotal[side][y] < 8)
                continue;
            if (!ObjBandMixed(side, y)) { /* a band or an outline: its own colour */
                ObjBandFill(side, y, sObjBandColor[side][y][ObjBandTop(side, y)]);
                continue;
            }
            while (z + 1 < GBA_SCREEN_H && ObjBandMixed(side, z + 1)) z++;
            for (k = y; k <= z; k++)
                for (j = 0; j < sObjBandKinds[side][k]; j++) {
                    int m;
                    for (m = 0; m < kinds && cols[m] != sObjBandColor[side][k][j]; m++) {}
                    if (m == kinds) {
                        if (kinds == OBJ_BAND_COLORS * 4)
                            continue;
                        cols[kinds] = sObjBandColor[side][k][j];
                        rows[kinds] = 0;
                        total[kinds++] = 0;
                    }
                    rows[m]++;
                    total[m] += sObjBandCount[side][k][j];
                }
            /* the plate's body runs through every row; its lettering does not */
            for (k = 0; k < kinds; k++)
                if (best < 0 || rows[k] > rows[best] || (rows[k] == rows[best] && total[k] > total[best]))
                    best = k;
            for (k = y; k <= z; k++)
                ObjBandFill(side, k, cols[best]);
            y = z;
        }
}

void PortNarrowSidesFinish(void) {
    int side, y;
    if (sNarrowObjBands)
        FinishObjBands();
    for (side = 0; side < 2; side++)
        for (y = 0; y < GBA_SCREEN_H; y++) {
            int a = y, z = y, band = 0, k, d;
            if (!sNarrowEdgeKind[side][y])
                continue;
            while (z + 1 < GBA_SCREEN_H && sNarrowEdgeKind[side][z + 1]) z++;
            for (k = a; k <= z; k++) band |= sNarrowEdgeKind[side][k] == 2;
            if (band)
                for (k = a; k <= z; k++)
                    if (sNarrowEdgeKind[side][k] == 1)
                        for (d = 0; d < NARROW_SIDE_W; d++)
                            sNarrowSide[side][k][d] = sNarrowEdge[side][k];
            y = z;
        }
}

uint32_t PortNarrowSidePixel(int side, int y, int distance) {
    if (y < 0 || y >= GBA_SCREEN_H)
        return 0;
    if (distance >= NARROW_SIDE_W)
        distance = NARROW_SIDE_W - 1 - (distance % NARROW_SIDE_W);
    return sNarrowSide[side > 0][y][distance < 0 ? 0 : distance];
}

/* World select: while its header slides in, the title and footer bands are
   sprites (the game enables their BG only once the slide ends), so a band of
   sprites at the picture's edge is carried on as well (PortNarrowObjBands). */
void PortNarrowObjBands(int on) {
    sNarrowObjBands = on;
}

/* A GBA picture that is not one of the menus: plain sides, never the last menu's (the link's lobby after loading a
   file showed that screen's columns). */
static void ClearNarrowSides(int gy) {
    int side, d;

    if (gy < 0 || gy >= GBA_SCREEN_H)
        return;
    for (side = 0; side < 2; side++) {
        sNarrowEdgeKind[side][gy] = 0;
        for (d = 0; d < NARROW_SIDE_W; d++)
            sNarrowSide[side][gy][d] = 0xFF000000u;
    }
}

static void BuildNarrowSides(int gy, uint16_t dispcnt, const int* bgOn, const int* bgPrio) {
    int side, d, b, scenery = -1, order[4], n = 0, p, flat;
    int x0 = gPortScreen.originX;
    uint16_t bldcnt = IO16(0x50);
    int effect = (bldcnt >> 6) & 3, evy = IO16(0x54) & 31;

    if (gy < 0 || gy >= GBA_SCREEN_H)
        return;
    if (evy > 16)
        evy = 16;
    /* the scenery: the enabled BG drawn last (largest priority, then index) */
    for (b = 0; b < 4; b++)
        if (bgOn[b] && (scenery < 0 || bgPrio[b] > bgPrio[scenery] ||
                        (bgPrio[b] == bgPrio[scenery] && b > scenery)))
            scenery = b;
    for (p = 0; p < 4; p++)
        for (b = 0; b < 4; b++)
            if (bgOn[b] && bgPrio[b] == p)
                order[n++] = b;
    for (side = 0; side < 2; side++) {
        int edge = side ? x0 + GBA_SCREEN_W - 1 : x0, step = side ? -1 : 1;
        uint16_t band[4];
        int bandOk[4];
        for (b = 0; b < 4; b++) {
            int run = 0, k;
            uint16_t c = sBgLine[b][edge];
            bandOk[b] = 0;
            band[b] = c;
            if (!bgOn[b] || b == scenery || c == TRANSPARENT)
                continue;
            for (k = 0; k < 48 && sBgLine[b][edge + k * step] == c; k++)
                run++;
            bandOk[b] = run >= 24;
        }
        /* scenery that is plain next to the edge (two tiles of one colour)
           carries on plain: mirrored, the shapes further in (the Moogle
           Shop's pedestals) would show up again as reflections */
        flat = 0;
        if (scenery >= 0 && sBgLine[scenery][edge] != TRANSPARENT) {
            /* the world choice's glow ends 15 columns from the edge at its widest: a strip of it was mirrored there */
            int k;
            const int run = sNarrowObjBands ? 12 : 16;
            for (k = 0; k < run && sBgLine[scenery][edge + k * step] == sBgLine[scenery][edge]; k++) {}
            flat = k == run;
        }
        sNarrowEdgeKind[side][gy] = 0;
        for (p = 0; p < n && order[p] != scenery; p++) {
            uint16_t c;
            b = order[p];
            if (band[b] == TRANSPARENT)
                continue;
            c = band[b];
            if (effect == 2 && (bldcnt & 0x3F)) c = Brighten(c, evy);
            if (effect == 3 && (bldcnt & 0x3F)) c = Darken(c, evy);
            sNarrowEdge[side][gy] = sColorLut[c & 0x7FFF];
            sNarrowEdgeKind[side][gy] = bandOk[b] ? 2 : 1;
            break;
        }
        /* Plain scenery, or a band in front of everything, gives every
           column the same colour: resolve the first and repeat it. */
        const int columns = sNarrowSideFill && (flat || (n && order[0] != scenery && bandOk[order[0]]))
            ? 1 : NARROW_SIDE_W;
        for (d = 0; d < columns; d++) {
            uint16_t col = (uint16_t)(PLTT16_0() & 0x7FFF);
            int i, src = flat ? 0 : d < GBA_SCREEN_W ? d : GBA_SCREEN_W - 1;
            for (i = 0; i < n; i++) {
                b = order[i];
                if (b == scenery) {
                    uint16_t c = sBgLine[b][edge + src * step];
                    if (c != TRANSPARENT) { col = c; break; }
                } else if (bandOk[b]) {
                    col = band[b];
                    break;
                }
            }
            if (effect == 2 && (bldcnt & 0x3F)) col = Brighten(col, evy);
            if (effect == 3 && (bldcnt & 0x3F)) col = Darken(col, evy);
            sNarrowSide[side][gy][d] = sColorLut[col & 0x7FFF];
        }
        for (; d < NARROW_SIDE_W; d++)
            sNarrowSide[side][gy][d] = sNarrowSide[side][gy][0];
        /* the sprites touching the edge on this row, counted per colour
           (PortNarrowSidesFinish decides the margin's colour for the run) */
        sObjBandKinds[side][gy] = sObjBandTotal[side][gy] = 0;
        if (sNarrowObjBands && sObjLine[edge] != TRANSPARENT) {
            int k, kinds = 0;
            for (k = 0; k < 48; k++) { /* what meets the margin */
                uint16_t c = sObjLine[edge + k * step];
                int j;
                if (c == TRANSPARENT)
                    break;
                for (j = 0; j < kinds && sObjBandColor[side][gy][j] != c; j++) {}
                if (j == kinds) {
                    if (kinds == OBJ_BAND_COLORS)
                        continue;
                    sObjBandColor[side][gy][j] = c;
                    sObjBandCount[side][gy][kinds++] = 0;
                }
                sObjBandCount[side][gy][j]++;
            }
            sObjBandKinds[side][gy] = (uint8_t)kinds;
            sObjBandTotal[side][gy] = (uint8_t)k;
        }
    }
    (void)dispcnt;
}

/* Start of a line: VCOUNT and the V-counter match flag. */
static void LineStart(int line) {
    uint16_t dispstat = IO16(0x04);

    IO16(0x06) = (uint16_t)line;
    IO16(0x04) = (dispstat & ~6) | (((dispstat >> 8) == line) ? 4 : 0);
}

/* End of a line's drawing period. The V-counter interrupt is delivered here
   rather than at the start of the line: handlers typically wait for HBlank
   anyway, and either way their writes take effect from the next line. */
static int HBlank(int line) {
    uint16_t dispstat;
    int memoryMayChange;

    IO16(0x04) |= 2;
    dispstat = IO16(0x04);
    const int vcountIrq = (dispstat & 0x24) == 0x24;
    if (vcountIrq)
        PortRaiseIrq(0x0004);
    memoryMayChange = line < GBA_SCREEN_H && PortDmaHBlank();
    if (dispstat & 0x10)
        PortRaiseIrq(0x0002);
    IO16(0x04) &= ~2;
    return memoryMayChange || vcountIrq || (dispstat & 0x10);
}

/* A mode switch asks for its framing before the old picture has gone: the
   change waits for a blank frame of the transition (or half a second), so
   the last frame of the old screen never shows at the new size. */
static int sLastFrameBlank; /* the frame just drawn was blank (UpdateSceneNarrow) */

void PortSceneNarrow(int on) {
    sNarrowWanted = on;
    /* the old screen already faded out (the game waits for its fade before
       changing mode): the new framing can start with the new screen */
    sNarrowWait = sLastFrameBlank ? 31 : 0;
}

static void UpdateSceneNarrow(uint16_t dispcnt) {
    uint16_t bldcnt = IO16(0x50);
    /* forced blank, nothing enabled, or every layer faded fully to black or to
       white (the world select comes in from white: waiting the half second
       there switched the framing in the middle of its header's slide) */
    int faded = ((bldcnt >> 6) & 3) >= 2 && (IO16(0x54) & 31) >= 16 && (bldcnt & 0x1F) == 0x1F;
    int blank = (dispcnt & 0x80) || !(dispcnt & 0x1F00) || faded;

    int lastBlank = sLastFrameBlank; /* the frame before: also a one-colour picture */

    sLastFrameBlank = blank; /* PortPpuRenderFrame sets it too for a one-colour picture */
    if (sSceneNarrow == sNarrowWanted)
        return;
    if (blank || lastBlank || ++sNarrowWait > 30)
        sSceneNarrow = sNarrowWanted;
}

/* The scene is one of the full-screen menus over the field (PortSceneNarrow). */
int PortPpuSceneIsMenu(void) {
    return sSceneNarrow;
}

/* Grow to the active canvas, retaining capacity across menu/world switches.
   Each allocation remains separately aligned. New space is zeroed just as
   the former maximum-sized calloc buffers were; existing pixels survive a
   resize until the next frame renders them. */
void PortCanvasAlloc(void) {
    static size_t capacity;
    size_t n = (size_t)gPortScreen.width * gPortScreen.height;
    uint32_t* frame;
    uint32_t* background;
    uint8_t *bg, *layer, *message;
    uint16_t* obj;
    if (n <= capacity)
        return;
    frame = (uint32_t*)realloc(gPortFrame, n * sizeof(*frame));
    background = (uint32_t*)realloc(gPortMenuBackground, n * sizeof(*background));
    bg = (uint8_t*)realloc(sOccBg, n);
    layer = (uint8_t*)realloc(sOccBgLayer, n);
    message = (uint8_t*)realloc(sMsgMask, n);
    obj = (uint16_t*)realloc(sOccObj, n * sizeof(*obj));
    if (!frame || !background || !bg || !layer || !message || !obj)
        PortFatal("Out of memory for the picture buffers");
    gPortFrame = frame; gPortMenuBackground = background;
    sOccBg = bg; sOccBgLayer = layer; sMsgMask = message; sOccObj = obj;
    memset(frame + capacity, 0, (n - capacity) * sizeof(*frame));
    memset(background + capacity, 0, (n - capacity) * sizeof(*background));
    memset(bg + capacity, 0, n - capacity);
    memset(layer + capacity, 0, n - capacity);
    memset(message + capacity, 0, n - capacity);
    memset(obj + capacity, 0, (n - capacity) * sizeof(*obj));
    capacity = n;
}

/* The "/" of a BG number such as 095/095 is a fixed tile of the panel, not one of the digit tiles the game
   copies in, so it stayed pixel art between HD digits. A cell between two registered digits whose ink runs
   from top right to bottom left is registered as that slash, with the colours of the digit on its left. */
static uint16_t TextBgEntry(int bg, int tx, int ty) {
    uint16_t cnt = IO16(0x08 + bg * 2);
    int size = cnt >> 14, block = (tx >= 32) + (ty >= 32) * (size == 3 ? 2 : 1);
    const uint16_t* map = (const uint16_t*)(VRAM8 + ((cnt >> 8) & 31) * 0x800 + block * 0x800);
    return map[(ty & 31) * 32 + (tx & 31)];
}

static const BgTextTile* RegisteredDigit(unsigned base, uint16_t entry) {
    unsigned offset = base + (entry & 0x3FF) * 32;
    const BgTextTile* tile;
    if ((entry & 0xC00) || offset >= 0x10000) return NULL;
    tile = BgTextTileAt(offset);
    return tile->code >= '0' && tile->code <= '9' && !memcmp(tile->source, VRAM8 + offset, 32) ? tile : NULL;
}

static void RegisterBgSlashes(uint16_t dispcnt) {
    int bg, mode = dispcnt & 7;
    if (!sHdText || mode > 1) return;
    for (bg = 0; bg < (mode == 1 ? 2 : 4); bg++) {
        uint16_t cnt = IO16(0x08 + bg * 2);
        unsigned base = ((cnt >> 2) & 3) * 0x4000;
        int w = (cnt >> 14) & 1 ? 64 : 32, h = (cnt >> 14) & 2 ? 64 : 32, tx, ty;
        if (!(dispcnt & (0x100 << bg)) || (cnt & 0x80)) continue;
        for (ty = 0; ty < h; ty++)
            for (tx = 1; tx + 1 < w; tx++) {
                uint16_t e = TextBgEntry(bg, tx, ty);
                unsigned offset = base + (e & 0x3FF) * 32;
                const BgTextTile *left, *right;
                int y, x, top = -1, bottom = -1, topX = 0, bottomX = 0, ink;
                if ((e & 0xC00) || offset >= 0x10000 || sBgTextTiles[offset / 32].code > 0x20) continue;
                if (!(left = RegisteredDigit(base, TextBgEntry(bg, tx - 1, ty))) ||
                    !(right = RegisteredDigit(base, TextBgEntry(bg, tx + 1, ty))))
                    continue;
                for (y = 0; y < 8; y++) {
                    int sum = 0, count = 0;
                    for (x = 0; x < 8; x++) {
                        uint8_t v = VRAM8[offset + y * 4 + x / 2];
                        ink = (x & 1) ? v >> 4 : v & 15;
                        if (ink == left->faceIndex || ink == left->shadowIndex) { sum += x; count++; }
                    }
                    if (count) {
                        if (top < 0) { top = y; topX = sum / count; }
                        bottom = y; bottomX = sum / count;
                    }
                }
                if (top < 0 || bottom - top < 3 || topX < bottomX + 2) continue;
                PortRegisterBgTextTile((void*)(uintptr_t)(GBA_VRAM + offset), '/',
                                       left->style | left->faceIndex << 8 | left->shadowIndex << 12 | left->panelIndex << 16,
                                       VRAM8 + offset);
            }
    }
}

/* PortPpuBeginFrame's switches: the environment never changes while the game
   runs, and a lookup walks every variable (the handheld launchers export over a
   hundred), so each name is read once. Main thread only; keys are literals. */
static const char* FrameEnv(const char* name) {
    static struct { const char* key; const char* value; } seen[32];
    static int count;
    for (int i = 0; i < count; i++)
        if (seen[i].key == name) return seen[i].value;
    const char* value = getenv(name);
    if (count < (int)(sizeof(seen) / sizeof(seen[0]))) { seen[count].key = name; seen[count].value = value; count++; }
    return value;
}
static int FrameArtOn(const char* name) {
    const char* v = FrameEnv(name);
    return v == NULL || atoi(v) != 0;
}

/* The scene plays over an empty corner of its map (193, 194: Riku and the King in the dark): the picture holds none of
   it, so the wide view must not show the room beside it. The palette index the whole picture is made of, or -1. */
static int PictureOffMap(const BgLatch* l, int bg) {
    const uint8_t* chars = VRAM8 + ((IO16(8 + bg * 2) >> 2) & 3) * 0x4000;
    int x, y, i, plain = -1, px = l->x + (IO16(0x10 + bg * 4) & 0x1FF) - l->hofs, py = l->y + (IO16(0x12 + bg * 4) & 0x1FF) - l->vofs;
    for (y = 0; y <= GBA_SCREEN_H; y += 8)
        for (x = 0; x <= GBA_SCREEN_W; x += 8) {
            const int entry = WorldEntry(l, px + (x < GBA_SCREEN_W ? x : GBA_SCREEN_W - 1), py + (y < GBA_SCREEN_H ? y : GBA_SCREEN_H - 1));
            const uint8_t* tile = chars + (entry & 1023) * 32;
            int color;
            if (entry < 0) continue;
            if (tile + 32 > VRAM8 + 0x10000) return -1;
            for (i = 0; i < 32; i++)
                if (tile[i] != (tile[0] & 15) * 17) return -1;
            color = tile[0] & 15 ? (entry >> 12) * 16 + (tile[0] & 15) : 0;
            if (plain >= 0 && plain != color) return -1;
            plain = color;
        }
    return plain;
}

/* Drawing tools (port/tools/lienzo.py). KHCOM_CAMLOG=1: each scene layer's position over its map, when it changes.
   KHCOM_CANVASDUMP=frame[:margin]: what every pixel around each layer's map shows today, as canvas pixels
   (layer<bg>.dump: hash, bg, origin, size, then a word per pixel), a drawing to start from. */
static void SceneCanvasTools(void) {
    static int last[4][3];
    static uint32_t frame;
    const char* dump = FrameEnv("KHCOM_CANVASDUMP");
    int b, x, y, camera = FrameEnv("KHCOM_CAMLOG") != NULL;
    frame++;
    if (!camera && !dump) return;
    /* actors beyond the picture, and where on the map their feet are: port_scene_voids.h */
    if (camera && PortFrameCount() % 20 == 0 && SceneCamera(&x, &y))
        for (b = 0; b < OamCount(); b++) {
            int j;
            if (!WorldActor(b) || ActorInPicture(b)) continue;
            for (j = 0; j < b; j++)
                if (WorldActor(j) && sOamTag[j].anchorX == sOamTag[b].anchorX && sOamTag[j].anchorY == sOamTag[b].anchorY) break;
            if (j == b)
                PortLog("out %u event %d at %d %d screen %d %d", (unsigned)PortFrameCount(), sActorSceneKey,
                        x + sOamTag[b].anchorX, y + sOamTag[b].anchorY, sOamTag[b].anchorX, sOamTag[b].anchorY);
        }
    for (b = 1; b < 4; b++) {
        const BgLatch* l = &sBgLatch[b];
        int hofs = IO16(0x10 + b * 4) & 0x1FF, vofs = IO16(0x12 + b * 4) & 0x1FF, on = l->valid;
        x = on ? l->x + hofs - l->hofs : 0;
        y = on ? l->y + vofs - l->vofs : 0;
        if (camera && (last[b][0] != x || last[b][1] != y || last[b][2] != on)) {
            last[b][0] = x; last[b][1] = y; last[b][2] = on;
            PortLog("cam %u bg%d %d %d %d %dx%d %08x prio %d base %d", (unsigned)PortFrameCount(), b, on, x, y,
                    on ? l->width : 0, on ? l->height : 0, on ? (unsigned)HashWorldMap(l) : 0u, IO16(8 + b * 2) & 3,
                    (IO16(8 + b * 2) >> 2) & 3);
        }
        if (dump && (int)PortFrameCount() == atoi(dump) && on) {
            const char* colon = strchr(dump, ':');
            int m = colon ? atoi(colon + 1) : 480, w = l->width * 256 + 2 * m, h = l->height * 256 + 2 * m;
            int32_t head[6] = { (int32_t)HashWorldMap(l), b, -m, -m, w, h };
            uint32_t* px = (uint32_t*)calloc((size_t)w * h, 4);
            char name[] = "layer0.dump";
            FILE* f;
            name[5] = (char)('0' + b);
            if (!px || !(f = fopen(name, "wb"))) { free(px); continue; }
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++) {
                    int wx = x - m, wy = y - m, sx, sy, e = -1, inside;
                    inside = wx >= 0 && wy >= 0 && wx < l->width * 256 && wy < l->height * 256;
                    if (inside) { sx = wx; sy = wy; e = MapTile(l, wx >> 3, wy >> 3); goto put; }
                    if (sPreliminarRecipe[b] && PortPreliminarPixelSource(sPreliminarRecipe[b], wx, wy, &sx, &sy)) {
                        if (sx >= 0 && sy >= 0 && sx < l->width * 256 && sy < l->height * 256)
                            e = MapTile(l, sx >> 3, sy >> 3);
                    } else if (sAgrabahLayer[b] && PortAgrabahPixelRunNeeded(sAgrabahLayer[b], wx, wy) &&
                               PortAgrabahPixelSource(sAgrabahLayer[b], wx, wy, &sx, &sy)) {
                        e = MapTile(l, sx >> 3, sy >> 3);
                    } else {
                        sx = wx; sy = wy;
                        TiledBackdropCoordinates(b, &sx, &sy);
                        e = ExtendedWorldEntry(l, sx, sy);
                    }
                put:
                    if (e >= 0) {
                        int u = sx & 7, v = sy & 7;
                        if (e & 0x400) u = 7 - u;
                        if (e & 0x800) v = 7 - v;
                        px[y * w + x] = CANVAS_REF | (uint32_t)(e >> 12) << 16 | (uint32_t)(e & 1023) << 6 | v * 8 | u;
                    } else if (sWorldPadding[b] != TRANSPARENT)
                        px[y * w + x] = 0x20000000u | sWorldPadding[b];
                }
            fwrite(head, 4, 6, f);
            fwrite(px, 4, (size_t)w * h, f);
            fclose(f);
            free(px);
        }
    }
    if (dump && (int)PortFrameCount() == atoi(dump)) {
        FILE* f = fopen("vram.dump", "wb");
        if (f) {
            fwrite(VRAM8, 1, 0x10000, f);
            fwrite((const void*)PLTT16, 2, 256, f);
            for (x = 0; x < 0x60; x += 2) { uint16_t v = IO16(x); fwrite(&v, 2, 1, f); }
            fclose(f);
        }
    }
}

int PortPpuParallelRows(void (*fn)(void* ctx, int begin, int end), void* ctx, int count, int chunk);
/* the occupancy the HUD and HD text read (what is in front of each pixel), back to empty for rows [begin, end) */
static void ClearOccupancyRows(void* ctx, int begin, int end) {
    const size_t w = (size_t)gPortScreen.width, rows = (size_t)(end - begin);
    (void)ctx;
    memset(sOccBg + begin * w, 4, rows * w);
    memset(sOccBgLayer + begin * w, 4, rows * w);
    memset(sOccObj + begin * w, 0xFF, rows * w * 2);
}

void PortPpuBeginFrame(void) {
    if (sUniformWorldTiles < 0)
        sUniformWorldTiles = PortTunedEnv("KHCOM_PPU_UNIFORM_TILE_RUNS") != NULL;
    static int oogiePreviewInitialized;
#ifdef __EMSCRIPTEN__
    extern int gPortWebHdReady;
    if(!gPortWebHdReady)gPortConfig.hdText=0;
#endif
    uint16_t dispcnt = IO16(0x00);
    int b, any = 0;
    if (sTitleArtFade && (!sTitlePaletteValid || memcmp(sTitlePalette, PLTT16, sizeof(sTitlePalette)))) {
        memcpy(sTitlePalette, PLTT16, sizeof(sTitlePalette));
        memset(sTitleColorIndex, 0xff, sizeof(sTitleColorIndex));
        /* Keep the first matching palette slot, including duplicate colors. */
        for (int i = 255; i >= 0; i--)
            sTitleColorIndex[sTitlePalette[i] & 0x7fff] = (uint16_t)i;
        sTitleCandidateCount = 0;
        for (int i = 0; i < 256; i++) {
            const uint16_t color = sTitlePalette[i] & 0x7fff;
            if (sTitleColorIndex[color] != i)
                continue;
            const int j = sTitleCandidateCount++;
            sTitleCandidates[j].color = color;
            sTitleCandidates[j].red = (color & 31) * 255;
            sTitleCandidates[j].green = ((color >> 5) & 31) * 255;
            sTitleCandidates[j].blue = (color >> 10) * 255;
        }
        sTitlePaletteEpoch++;
        sTitlePaletteValid = 1;
    }
#if defined(__ANDROID__) || defined(PORT_LINUX) || defined(PORT_PS5_GUEST) /* FreeType / stb_truetype HD text (#77, #277) */
    extern int PortPortableHdReady(void);
#endif
    sBgTextCount = 0;
    sEventBackdropProfile = PortEventBackdropProfile();
    sUseSceneProfiles = FrameEnv("KHCOM_NO_SCENE_PROFILES") == NULL;
    {
        const char* v = FrameEnv("KHCOM_SCENE_ACTOR_FRAME");
        sEnvActorFrameOff = v && strcmp(v, "off") == 0;
        v = FrameEnv("KHCOM_HUD_LAYOUT");
        sEnvHudLayoutFrame = v ? atoi(v) : -1;
        sEnvNoGuardPatio = FrameEnv("KHCOM_NO_GUARD_PATIO") != NULL;
        sEnvTitleBandsOff = FrameEnv("KHCOM_TITLE_BANDS_OFF") != NULL;
    }
    sPreliminarV1 = FrameEnv("KHCOM_PRELIMINAR_V1") != NULL;
    (void)PortArenasV2(); (void)PortArenasApproved(); /* its switch read here, on the main thread, before the cores draw (they ask it per row) */
    if (!oogiePreviewInitialized) {
        PortOogieSetPreview(FrameEnv("KHCOM_OOGIE_PREVIEW"));
        oogiePreviewInitialized = 1;
    }
    sSinglePanelBg = PortEventBackdropPanel();
    {
        /* a new scene: its waiting actors have not come in yet (DrawObjs) */
        extern int PortEventId(void);
        int key = PortEventId();
        if (key != sActorSceneKey) {
            memset(sActorEntered, 0, sizeof(sActorEntered));
            memset(sStagedActorEntered, 0, sizeof(sStagedActorEntered));
            memset(sStagedActorFirstSeen, 0, sizeof(sStagedActorFirstSeen));
            sActorSceneKey = key;
            sActorSceneFrames = 0;
        } else sActorSceneFrames++;
    }

    memset(sTitleBand, 0, sizeof(sTitleBand));
    memset(sTitleBandObj, 0, sizeof(sTitleBandObj));
    BuildLut();
    UpdateSceneNarrow(dispcnt);
    for (b = 0; b < 4; b++) {
        sBgLatch[b].valid = ValidateBgLatch(b, dispcnt);
        sBgWorldLatched[b].valid = !sBgLatch[b].valid && ValidateBgWorld(b, dispcnt);
        any |= sBgLatch[b].valid | sBgWorldLatched[b].valid;
    }
    /* EU decompresses these maps into RAM; US/JP use cartridge maps directly.
     * Identify their tile data, never an event/mode or a cached RAM address.
     * Recompute to handle exits, reused allocations and state loads alike.
     * Preview is opt-in until visually approved. */
    memset(sAgrabahLayer, 0, sizeof(sAgrabahLayer));
    memset(sPreliminarRecipe, 0, sizeof(sPreliminarRecipe));
    memset(sCanvas, 0, sizeof(sCanvas));
    sOffMapColor = -1;
    memset(sAffineCanvas, 0, sizeof(sAffineCanvas));
    sEffectSingle = gPortScreen.wide && sBattleView && ((dispcnt & 7) == 1 || (dispcnt & 7) == 2) && (dispcnt & 0x400) &&
                    EffectIsMotif(IO16(12));
    sEffectFill = gPortScreen.wide && sBattleView && ((dispcnt & 7) == 1 || (dispcnt & 7) == 2) && (dispcnt & 0x400) &&
                  EffectFillsScreen(IO16(12));
    if (!sBattleView && sActorSceneKey >= 0 && FrameArtOn("KHCOM_SCENE_CANVAS")) {
        const int event = SceneNumber(sActorSceneKey);
        for (b = event == 77 || event == 78 ? 0 : 1; b < 4; b++)
            if (sBgLatch[b].valid && sBgLatch[b].width <= 4 && sBgLatch[b].height <= 4)
                sCanvas[b] = PortSceneCanvasFind(b, HashWorldMap(&sBgLatch[b]), b, event);
        if ((event == 193 || event == 194) && sCanvas[3] && (sOffMapColor = PictureOffMap(&sBgLatch[3], 3)) >= 0) {
            static const PortSceneCanvas nothing;
            static const PortCanvasView empty = { &nothing, NULL, NULL, NULL };
            for (b = 1; b < 4; b++)
                if (sBgLatch[b].valid) sCanvas[b] = &empty;
        }
    }
    /* three arenas are drawn on a text layer: BG0, or BG1 (Ursula) */
    if (sBattleView && (dispcnt & 7) < 2 && FrameArtOn("KHCOM_SCENE_CANVAS"))
        for (b = 0; b < 2; b++)
            if (sBgLatch[b].valid && sBgLatch[b].width <= 4 && sBgLatch[b].height <= 4)
                sCanvas[b] = PortSceneCanvasFind(b, HashWorldMap(&sBgLatch[b]), b, -1);
    /* An affine backdrop of 512x512, of a scene (125, BG2), an arena (BG3 in mode 2) or the
       link battle's options, which show the arenas on BG2. Its drawing is filed as "bg 2"
       whichever layer shows it. Its slot belongs to a layer that is no text then: BG3 in mode 1, BG0 and BG3 in mode 2. */
    for (b = 2; b < 4; b++) {
        const uint16_t cnt = IO16(8 + b * 2);
        const uint8_t* map = VRAM8 + ((cnt >> 8) & 31) * 0x800;
        uint32_t hash = 2166136261u;
        int i;
        if (!((dispcnt & 7) == 2 || ((dispcnt & 7) == 1 && b == 2)) ||
            !(dispcnt & (0x100 << b)) || cnt >> 14 != 2 || map + 4096 > VRAM8 + 0x10000 || !FrameArtOn("KHCOM_SCENE_CANVAS"))
            continue;
        for (i = 0; i < 4096; i++) hash = (hash ^ map[i]) * 16777619u;
        sAffineCanvas[b - 2] = PortSceneCanvasFind(b == 2 && (dispcnt & 7) == 2 ? 0 : 3, hash, 2, sBattleView || sActorSceneKey < 0 ? -1 : SceneNumber(sActorSceneKey));
        if (FrameEnv("KHCOM_PPULOG")) {
            static uint32_t said[2];
            if (said[b - 2] != hash)
                PortLog("ppu: affine backdrop %d %08x canvas %d", b, (unsigned)(said[b - 2] = hash), sAffineCanvas[b - 2] != NULL);
        }
    }
    /* Preliminar V1 is opt-in until approved; scenes approved with honours are on for everyone (=0 turns one off) */
    sPreliminarApprovedOnly = !sPreliminarV1;
    static int approvedRead, anyApprovedRead;
    if (approvedRead) {
        if (!anyApprovedRead) sPreliminarApprovedOnly = 0;
    } else {
        int anyApproved = 0;
        for (b = 0; b < (int)(sizeof(kPreliminarApproved)/sizeof(kPreliminarApproved[0])); b++) {
            char var[] = "KHCOM_SCENE000_WIDE";
            var[11] = (char)('0' + kPreliminarApproved[b] / 100);
            var[12] = (char)('0' + kPreliminarApproved[b] / 10 % 10);
            var[13] = (char)('0' + kPreliminarApproved[b] % 10);
            sPreliminarApprovedOn[b] = PortArtOn(var);
            anyApproved |= sPreliminarApprovedOn[b];
        }
        if (!anyApproved) sPreliminarApprovedOnly = 0;
        anyApprovedRead = anyApproved;
        approvedRead = 1;
    }
    if ((sPreliminarV1 || sPreliminarApprovedOnly) && !sBattleView) {
        const char* skipValue=FrameEnv("KHCOM_PRELIMINAR_SKIP");
        int skip=skipValue?atoi(skipValue):-1;
        for (b=1; b<4; b++) {
            const BgLatch* l=&sBgLatch[b];
            if (l->valid && l->width <= 4 && l->height <= 4) {
                const uint32_t hash = HashWorldMap(l);
                sPreliminarRecipe[b]=PortPreliminarFind(hash,b,l->width,l->height);
                if (FrameEnv("KHCOM_PRELIMINAR_LOG"))
                    PortLog("preliminar bg%d %dx%d hash=%08x scene=%d",b,l->width,l->height,hash,
                            sPreliminarRecipe[b]?sPreliminarRecipe[b]->v[0]:-1);
                if (sPreliminarRecipe[b] && sPreliminarRecipe[b]->v[0]==skip)
                    sPreliminarRecipe[b]=NULL;
                if (sPreliminarApprovedOnly && sPreliminarRecipe[b]) {
                    int k, on = 0;
                    for (k = 0; k < (int)(sizeof(kPreliminarApproved)/sizeof(kPreliminarApproved[0])); k++)
                        if (sPreliminarRecipe[b]->v[0] == kPreliminarApproved[k]) on = sPreliminarApprovedOn[k];
                    if (!on) sPreliminarRecipe[b]=NULL;
                }
            }
        }
    }
    sPreviewScene097Trees = 0;
    if (sPreliminarRecipe[2] && sPreliminarRecipe[2]->v[0] == 97) {
        const char* preview = FrameEnv("KHCOM_SCENE097_TREE_PREVIEW");
        sPreviewScene097Trees = preview && strcmp(preview, "1") == 0;
    }
    if (sPreliminarRecipe[2] && sPreliminarRecipe[2]->v[0]==45)
        PreparePreliminarFir();
    sPreviewScene120Masonry = 0;
    if (sPreliminarRecipe[3] && sPreliminarRecipe[3]->v[0]==120) {
        const char* preview=FrameEnv("KHCOM_SCENE120_MASONRY_PREVIEW");
        sPreviewScene120Masonry = preview && strcmp(preview,"1")==0;
    }
    if (sPreliminarV1 || FrameArtOn("KHCOM_AGRABAH_WIDE")) {
        for (b = 2; b <= 3; b++) {
            const BgLatch* l = &sBgLatch[b];
            if (l->valid && l->width == 2 && l->height == 2) {
                const uint32_t hash = HashWorldMap(l);
                if (hash == 0x76732a49u) sAgrabahLayer[b] = 3;
                if (hash == 0x30fe052eu) sAgrabahLayer[b] = 2;
            }
        }
    }
    for (b = 0; b < 2; b++)
        sDarksideLayer[b] = sBgLatch[b].valid ? PortDarksideLayer((const void* const*)sBgLatch[b].map) : 0;
    sDarksideLayer[2] = sDarksideLayer[3] = 0;
    for (b = 0; b < 4; b++)
        sPillarWall[b] = (uint8_t)PillarWall(&sBgLatch[b]);
    memset(sAgrabah109Layer, 0, sizeof(sAgrabah109Layer));
    sAgrabah109ShopPal[0] = sAgrabah109ShopPal[1] = -1;
    if (sPreliminarV1 || FrameArtOn("KHCOM_AGRABAH109_WIDE")) {
        for (b = 2; b <= 3; b++) {
            const BgLatch* l = &sBgLatch[b];
            if (l->valid && l->width == 1 && l->height == 1) {
                const uint32_t hash = HashWorldMap(l);
                if (hash == 0xc704bad0u) sAgrabah109Layer[b] = 3;
                if (hash == 0xe1940c58u) sAgrabah109Layer[b] = 2;
            }
        }
    }
    if (sAgrabah109Layer[2] && gSpriteWork) {
        for (b = 0; b < 16; b++) {
            const ObjPalette* p = &gSpriteWork->palettes[b];
            if (p->self != p || !(p->node.flags & LIST_NODE_FLAG_ACTIVE) || p->index >= 16) continue;
            if (p->src == (const void*)gMapGmkAgrabah00Palette) sAgrabah109ShopPal[0] = p->index;
            if (p->src == (const void*)gMapGmkAgrabah01Palette) sAgrabah109ShopPal[1] = p->index;
        }
    }
    /* Jafar's fight, held for the whole battle: a frame of his flashes (mode 1, a small affine layer, the room not
       latched) showed the bare GBA box for a moment (user, 24/10); the wide view stays on */
    {
        int jb, seen = 0;
        if (PortJafarWide())
            for (jb = 0; jb < 4; jb++)
                if (sBgLatch[jb].valid && PortJafarLayer((const void* const*)sBgLatch[jb].map) == 1)
                    seen = 1;
        if (seen)
            sJafarFight = 1;
        else if (!sBattleView)
            sJafarFight = 0;
        if (sJafarFight)
            any = 1;
    }
    /* Marluxia's last fight: the wide view all along (not only while its effect layer is on) */
    if (PortMarluxiaFieldOn())
        any = 1;
    /* Large affine stages (battle arenas) are fully in VRAM and extend as is. */
    for (b = 2; b < 4; b++) {
        int mode = dispcnt & 7;
        if ((dispcnt & (0x100 << b)) && (mode == 2 || (mode == 1 && b == 2)) && (IO16(0x08 + b * 2) >> 14) >= 2)
            any = 1;
    }
    /* Between two modes the game shows a frame with every layer off, only the backdrop's colour: no map to extend, so
       it fell back to the bare GBA box (a white band with black above and below, entering the 100 Acre Wood). It
       keeps the view of the frame before. */
    static int wideBefore;
    const int onlyBackdrop = !(dispcnt & 0x1F80);
    if (onlyBackdrop && wideBefore)
        any = 1;
    /* the door's spotlight (hitting a door, then room synthesis) is a
       GBA-size scene: shown at the window's height like the other menus,
       never as a small picture at the world's zoom */
    {
        const char* aerithNativeFrame = FrameEnv("KHCOM_AERITH_NATIVE_FRAME");
        int keepAerithFrame = PortEventId() == 9 && aerithNativeFrame &&
                              strcmp(aerithNativeFrame, "on") == 0;
        gPortScreen.wide = any && !sSceneNarrow && !keepAerithFrame &&
                       !(sSpotlight && !(sScreenBgMask & 2u))
                       && (gPortScreen.width > GBA_SCREEN_W || gPortScreen.height > GBA_SCREEN_H)
                       && !(dispcnt & 0x80);
    }
    if (!onlyBackdrop)
        wideBefore = gPortScreen.wide;
    /* 184: the last words are said over nothing, below the room: the wide view does not show the room again over them */
    if (gPortScreen.wide && !sBattleView && sActorSceneKey >= 0 && SceneNumber(sActorSceneKey) == 184 && PortEventFrame() >= 1590)
        for (b = 2; b < 4; b++)
            if (sBgLatch[b].valid && sBgLatch[b].y >= 300) sBgLatch[b].valid = 0; /* found again each frame */
    /* 178 ends and 179 begins over nothing, far below the quay and under the island: the wide view showed them around a black box */
    if (gPortScreen.wide && !sBattleView && sActorSceneKey >= 0 &&
        ((SceneNumber(sActorSceneKey) == 178 && PortEventFrame() >= 1600) ||
         (SceneNumber(sActorSceneKey) == 179 && PortEventFrame() < 206)))
        for (b = 2; b < 4; b++) sBgLatch[b].valid = 0;
    if (FrameEnv("KHCOM_PPULOG"))
        PortLog("ppu: dispcnt %04x latch %d%d%d%d world %d%d%d%d bgcnt %04x %04x %04x %04x wide %d narrow %d", dispcnt,
                sBgLatch[0].valid, sBgLatch[1].valid, sBgLatch[2].valid, sBgLatch[3].valid, sBgWorldLatched[0].valid,
                sBgWorldLatched[1].valid, sBgWorldLatched[2].valid, sBgWorldLatched[3].valid, IO16(0x08), IO16(0x0A),
                IO16(0x0C), IO16(0x0E), gPortScreen.wide, sSceneNarrow);
    sHudLayer = (gPortScreen.wide || gPortSceneCameraAdjusted) && gPortHudScale > 0 && gPortHudW >= GBA_SCREEN_W;
    sHudCanvasFallback = sHudLayer && !PortHudCanvasReady(gPortHudW, gPortHudH);
    if (sHudCanvasFallback) sHudLayer = 0;
    sHudFrameW = gPortHudW;
    sHudFrameH = gPortHudH;
    sHudFrameScale = gPortHudScale;
    sHudFrameWorldScale = gPortWorldScale;
    sHdText = gPortConfig.hdText;
#if defined(__ANDROID__) || defined(PORT_LINUX) || defined(PORT_PS5_GUEST) || defined(_WIN32)
    {
        extern int PortPortableHdReady(void);
        sHdText = sHdText && PortPortableHdReady();
    } /* no HD face: the cartridge's text, never none (#277) */
#endif
    WorldNameFrame();
    RegisterBgSlashes(dispcnt);
    PausePanelNumbers();
    if (sHudLayer || sHdText) {
        /* about 4 bytes a pixel (8 MB at 1080p): cleared in row bands on the renderer's cores */
        if (!PortPpuParallelRows(ClearOccupancyRows, NULL, gPortScreen.height, 64))
            ClearOccupancyRows(NULL, 0, gPortScreen.height);
    }
    /* the frame the layer only lingers (2): once the door's spotlight hands its floor (BG1) back to the world, its
       light blends with that floor there; on the empty screen layer its dark halo showed as a black ball */
    sOverlay = gPortScreenLayer && !(gPortScreenLayer == 2 && sSpotlight && !(sScreenBgMask & 2u));
    for (b = 0; b < 4; b++) {
        int m = dispcnt & 7;
        int arena = (m == 2 || (m == 1 && b == 2)) && b >= 2 && (IO16(0x08 + b * 2) >> 14) >= 2;
        /* Split menus may use the engine's map-block API too; those blocks
           describe UI pages, not a world that should remain under the overlay. */
        sScreenBg[b] = sOverlay && !(sSpotlight && b == 0 && !(sScreenBgMask & 2u)) &&
            ((sScreenBgMask & (1u << b)) || sBgSplit[b] ||
             (!gPortSceneCameraAdjusted && !sBgLatch[b].valid && !sBgWorldLatched[b].valid && !arena));
    }
    if (sOverlay)
        memset(gPortOverlay, 0, (size_t)gPortOverlayW * GBA_SCREEN_H * 4);
    for (b = 0; b < 4; b++) sWorldPadding[b] = WorldPadding(b, &sBgLatch[b]);
    FindTiledBackdrop(PortEventTiledBackdrop());
    SceneCanvasTools();
    /* Texture identity includes every byte, rather than guessing from shared
     * arena registers/bands. This also handles EU's compressed map and every
     * platform's shared PPU without adding guest state or touching gameplay. */
    sHalloweenFloor = sBattleView && gPortScreen.wide &&
        memcmp(VRAM8, gBtlBgHalloweenTownTiles, sizeof(gBtlBgHalloweenTownTiles)) == 0;
    if (gPortScreen.wide) {
        sLeft = -gPortScreen.originX;
        sRight = gPortScreen.width - gPortScreen.originX;
        sTop = -gPortScreen.originY;
        sBottom = gPortScreen.height - gPortScreen.originY;
    } else {
        sLeft = 0;
        sRight = GBA_SCREEN_W;
        sTop = 0;
        sBottom = GBA_SCREEN_H;
        /* A narrow scene still has a full-width independent dialogue layer. */
        if (gPortSceneCameraAdjusted && sOverlay) {
            sLeft = -gPortScreen.originX;
            sRight = gPortScreen.width - gPortScreen.originX;
        }
    }
    FindMarefFlame();
    PrepareParkedActors(); /* measures against this frame's view */
}

/* Draw the visible lines, running the per-line hardware events in between. */
/* ---- rows above and below the GBA picture ----------------------------------------------------------------------
 * They show the state of line 0 (above) or of line 159 (below): no interrupt or DMA of the game runs between them,
 * so with PORT_PPU_THREADS they are drawn on several cores, each with its own line buffers (PPU_TLS). At zoom x1 they
 * are most of the canvas (920 of 1080 rows at 1080p). The result is the one a single core draws, pixel for pixel:
 * each row gets the affine reference it would have had, the BG text glyphs found are merged back in row order, and
 * frames with state carried from row to row (vertical mosaic, the isometric floor, menu headers) stay on one core.
 * KHCOM_PPU_VERIFY=1 draws every threaded batch again on one core and logs any difference; KHCOM_PPU_THREADS=n sets
 * the number of cores (1: one). */
typedef struct OuterRows {
    int y0, y1, below;
    int32_t affX[2], affY[2]; /* the reference point at line 0 (above) or after line 159 (below) */
    struct {
        unsigned layers;
        int height, first, next[2];
        int32_t x[2], y[2];
    } mosaic;
} OuterRows;

static void SeedOuterMosaic(const OuterRows* r, int gy) {
    if (!r->mosaic.layers)
        return;
    const int height = r->mosaic.height;
    const int block = gy - ((gy % height) + height) % height;
    const int anchor = PPU_MAX(block, r->mosaic.first);
    const int offset = r->below ? anchor - GBA_SCREEN_H : anchor;
    for (int a = 0; a < 2; a++) {
        if (!(r->mosaic.layers & (1u << a)))
            continue;
        const bool carry = block < r->mosaic.first && r->mosaic.next[a] == r->mosaic.first;
        sMosAffX[a] = carry ? r->mosaic.x[a] : r->affX[a] + (int16_t)IO16(0x22 + a * 0x10) * offset;
        sMosAffY[a] = carry ? r->mosaic.y[a] : r->affY[a] + (int16_t)IO16(0x26 + a * 0x10) * offset;
        sMosNextGy[a] = gy;
    }
}

static void OuterRow(const OuterRows* r, int y) {
    int w = gPortScreen.width, gy = y - gPortScreen.originY, a, k;
    if (!r->below) {
        if (gy < sTop) {
            memset(gPortFrame + (size_t)y * w, 0, (size_t)w * 4);
            return;
        }
        k = gy;
    } else {
        if (gy >= sBottom) {
            memset(gPortFrame + (size_t)y * w, 0, (size_t)w * 4);
            memset(gPortMenuBackground + (size_t)y * w, 0, (size_t)w * 4);
            return;
        }
        k = y - r->y0; /* the drawn rows below come first: one affine step each */
    }
    for (a = 0; a < 2; a++) {
        sAffX[a] = r->affX[a] + (int16_t)IO16(0x22 + a * 0x10) * k;
        sAffY[a] = r->affY[a] + (int16_t)IO16(0x26 + a * 0x10) * k;
    }
    SeedOuterMosaic(r, gy);
    RenderLine(y, gy);
}

#ifdef PORT_PPU_THREADS
#define PPU_MAX_THREADS 8
#define PPU_CHUNK 4 /* rows a core takes at a time */
extern void MapWorldTilePrime(void); /* src/map/map_cell.c */
static int sPpuWorkers = -1; /* other cores drawing with this one; -1 not started */
static SDL_Semaphore *sPpuGo[PPU_MAX_THREADS], *sPpuDone;
static bool sFusePictureBottom, sFuseAllRows;
static const OuterRows* sPpuTopJob;
static const OuterRows* sPpuJob; /* NULL: the GBA picture's rows (PpuInnerRow) */
static int sPpuEnd, sPpuEdgeChunk = PPU_CHUNK;
static SDL_AtomicInt sPpuNext;
static void PpuInnerRow(int y);
static PendingGlyph sPpuGlyphs[PPU_MAX_THREADS][1024];
static int sPpuGlyphCount[PPU_MAX_THREADS];
static int sPpuVerify, sPpuMismatches;

static void PpuRows(int slot) {
    const OuterRows* r = sPpuJob;
    int y, end, last = sPpuEnd;
    const int chunk = r ? sPpuEdgeChunk : PPU_CHUNK;
    sGlyphPend = sPpuGlyphs[slot];
    sGlyphPendCount = 0;
    for (;;) {
        y = SDL_AddAtomicInt(&sPpuNext, chunk);
        if (y >= last)
            break;
        for (end = y + chunk < last ? y + chunk : last; y < end; y++) {
            sGlyphRow = y;
            if (sPpuTopJob && y < sPpuTopJob->y1)
                OuterRow(sPpuTopJob, y);
            else if (r && y >= r->y0)
                OuterRow(r, y);
            else
                PpuInnerRow(y);
        }
    }
    sPpuGlyphCount[slot] = sGlyphPendCount;
    sGlyphPend = NULL;
}

/* A presentation task borrowed by the idle workers (PortPpuParallelRows). */
static void (*sPpuTask)(void* ctx, int begin, int end);
static void* sPpuTaskCtx;
static int sPpuTaskChunk;

static void PpuTaskRows(void) {
    const int last = sPpuEnd, chunk = sPpuTaskChunk;
    for (;;) {
        const int begin = SDL_AddAtomicInt(&sPpuNext, chunk);
        if (begin >= last)
            break;
        sPpuTask(sPpuTaskCtx, begin, begin + chunk < last ? begin + chunk : last);
    }
}

static int SDLCALL PpuWorker(void* data) {
    int slot = (int)(intptr_t)data;
    for (;;) {
        SDL_WaitSemaphore(sPpuGo[slot]);
        if (sPpuTask)
            PpuTaskRows();
        else
            PpuRows(slot);
        SDL_SignalSemaphore(sPpuDone);
    }
    return 0;
}

static void PpuStart(void) {
    const char* env = PortTunedEnv("KHCOM_PPU_THREADS");
    const char* edgeChunk = PortTunedEnv("KHCOM_PPU_EDGE_CHUNK");
    if (edgeChunk) {
        const int requested = SDL_atoi(edgeChunk);
        if (requested >= 1 && requested <= 16)
            sPpuEdgeChunk = requested;
    }
    /* Every core by default, on every build with the workers: the GA36 ran on one core of four for weeks because
       ARMv7 defaulted to 1 here. KHCOM_PPU_THREADS=1 is for comparisons only. */
    int n = env ? SDL_atoi(env) : SDL_GetNumLogicalCPUCores();
    int i;
    if (n > PPU_MAX_THREADS)
        n = PPU_MAX_THREADS;
    sPpuWorkers = 0;
    sPpuVerify = PortTunedEnv("KHCOM_PPU_VERIFY") != NULL;
    if (n < 2 || !(sPpuDone = SDL_CreateSemaphore(0))) {
        PortLog("ppu: 1 core (KHCOM_PPU_THREADS=%s)", env ? env : "unset");
        return;
    }
    for (i = 0; i < n - 1; i++) {
        /* Each slot consumes exactly one wakeup per batch. A shared semaphore
           let a fast worker run twice and erase its first glyph count while
           another worker had not started yet. */
        if (!(sPpuGo[i] = SDL_CreateSemaphore(0))) break;
        SDL_Thread* th = SDL_CreateThread(PpuWorker, "ppu", (void*)(intptr_t)i);
        if (!th)
            break;
        SDL_DetachThread(th);
        sPpuWorkers++;
    }
    PortLog("ppu: %d cores for the rows beyond the picture%s", sPpuWorkers + 1, sPpuVerify ? " (verified)" : "");
}

/* Runs fn over [0, count) in chunks on this thread and the PPU workers, which
 * are idle between frames. Only the main thread calls it, never while a PPU
 * batch is running; the semaphores order every write before the return.
 * Returns 0 (nothing run) when there are no workers: the caller runs it alone. */
int PortPpuParallelRows(void (*fn)(void* ctx, int begin, int end), void* ctx, int count, int chunk) {
    int i;
    if (sPpuWorkers <= 0 || sPpuTask || chunk <= 0 || count <= chunk)
        return 0;
    sPpuTask = fn;
    sPpuTaskCtx = ctx;
    sPpuTaskChunk = chunk;
    sPpuEnd = count;
    SDL_SetAtomicInt(&sPpuNext, 0);
    for (i = 0; i < sPpuWorkers; i++)
        SDL_SignalSemaphore(sPpuGo[i]);
    PpuTaskRows();
    for (i = 0; i < sPpuWorkers; i++)
        SDL_WaitSemaphore(sPpuDone);
    sPpuTask = NULL;
    return 1;
}

static int PpuGlyphOrder(const void* a, const void* b) {
    const PendingGlyph *x = *(const PendingGlyph* const*)a, *y = *(const PendingGlyph* const*)b;
    if (x->row != y->row)
        return x->row < y->row ? -1 : 1;
    return x < y ? -1 : x > y; /* a row is one core's, kept in its order */
}

/* state that a row hands on to the next one: those frames stay on one core */
/* KHCOM_PROFILE: outer-row batches drawn on several cores, and why the others stayed on one */
static int sPpuStats[5]; /* multi-core, of them with the iso floor, one core: vertical mosaic, menu header, too small */

void PortPpuTakeStats(int out[5]) {
    memcpy(out, sPpuStats, sizeof(sPpuStats));
    memset(sPpuStats, 0, sizeof(sPpuStats));
}

/* Only affine/bitmap vertical mosaic carries a reference between rows.
 * An unused MOSAIC register, text BGs and OBJ coordinate quantization do not. */
static int PpuAffineMosaicDependent(void) {
    uint16_t display=IO16(0x00);
    int mode=display&7;
    if (!(IO16(0x4C)&0xF0) || mode==0) return 0;
    if ((display&0x400) && (IO16(0x0C)&0x40)) return 1;
    return mode==2 && (display&0x800) && (IO16(0x0E)&0x40);
}

static int PpuRowsIndependent(bool allowMosaic) {
    int i;
    if (sBgIsoLatched[0] | sBgIsoLatched[1] | sBgIsoLatched[2] | sBgIsoLatched[3])
        sPpuStats[1]++; /* drawn on several cores: IsoPrime fills the tables first */
    if (!allowMosaic && PpuAffineMosaicDependent()) {
        sPpuStats[2]++;
        return 0; /* vertical mosaic: affine BGs reuse the reference of a block's first row */
    }
    for (i = 0; i < OamCount(); i++)
        if (sOamTag[i].header) {
            const char* parallel;
            PORT_ENV_ONCE(parallel, PortTunedEnv, "KHCOM_PPU_MENU_HEADER_PARALLEL");
            /* Prime the shared once-per-frame band before waking workers. A
               missing source still uses the original serial path. */
            if (parallel && HeaderPick() >= 0)
                break;
            /* A new mode cleared the source while its predecessor's header
               sprites are still in OAM: every row gets "no band". */
            if (HeaderGone())
                break;
            sPpuStats[3]++;
            return 0; /* HeaderPick's once-a-frame choice */
        }
    sPpuStats[0]++;
    return 1;
}

static int GlyphSame(const BgTextGlyph* a, const BgTextGlyph* b) {
    return !memcmp(&a->glyph, &b->glyph, sizeof(a->glyph)) && a->bg == b->bg && a->priority == b->priority &&
           a->screen == b->screen;
}

/* KHCOM_PPU_VERIFY: rows drawn twice, once on several cores and once line by line on this one, must be the same:
   PpuSaveRows keeps what the first drawing left (and takes its glyphs off the list), PpuCheckRows compares */
static uint8_t* sVerifySaved;
static size_t sVerifySavedSize;
static BgTextGlyph sVerifyGlyphs[1024];
static int sVerifyGlyphCount;

static int PpuSaveRows(int y0, int y1, int glyphStart) {
    size_t w = (size_t)gPortScreen.width, off = (size_t)y0 * w, n = (size_t)(y1 - y0) * w;
    size_t need = n * 13; /* frame, background (4 bytes each), three masks (1), sprite occlusion (2) */
    uint8_t* s;
    if (need > sVerifySavedSize) {
        uint8_t* grown = (uint8_t*)realloc(sVerifySaved, need);
        if (!grown)
            return 0;
        sVerifySaved = grown;
        sVerifySavedSize = need;
    }
    s = sVerifySaved;
    memcpy(s, gPortFrame + off, n * 4);
    memcpy(s + n * 4, gPortMenuBackground + off, n * 4);
    memcpy(s + n * 8, sOccBg + off, n);
    memcpy(s + n * 9, sOccBgLayer + off, n);
    memcpy(s + n * 10, sMsgMask + off, n);
    memcpy(s + n * 11, sOccObj + off, n * 2);
    sVerifyGlyphCount = sBgTextCount - glyphStart;
    memcpy(sVerifyGlyphs, sBgTextGlyphs + glyphStart, (size_t)sVerifyGlyphCount * sizeof(*sVerifyGlyphs));
    sBgTextCount = glyphStart;
    return 1;
}

static void PpuCheckRows(int y0, int y1, int glyphStart, const char* what) {
    size_t w = (size_t)gPortScreen.width, rows = (size_t)(y1 - y0), off = (size_t)y0 * w, n = rows * w;
    const uint8_t* s = sVerifySaved;
    int y, bad = -1, i, count = sVerifyGlyphCount;
    for (y = 0; y < (int)rows && bad < 0; y++) {
        size_t o = (size_t)y * w;
        if (memcmp(s + o * 4, gPortFrame + off + o, w * 4) ||
            memcmp(s + n * 4 + o * 4, gPortMenuBackground + off + o, w * 4) ||
            memcmp(s + n * 8 + o, sOccBg + off + o, w) || memcmp(s + n * 9 + o, sOccBgLayer + off + o, w) ||
            memcmp(s + n * 10 + o, sMsgMask + off + o, w) || memcmp(s + n * 11 + o * 2, sOccObj + off + o, w * 2))
            bad = y0 + y;
    }
    if (bad < 0 && sBgTextCount - glyphStart != count)
        bad = -2;
    for (i = 0; bad < 0 && i < count; i++)
        if (!GlyphSame(&sVerifyGlyphs[i], &sBgTextGlyphs[glyphStart + i]))
            bad = -3;
    if (bad != -1 && sPpuMismatches++ < 20)
        PortLog("ppu verify: MISMATCH %s frame %u rows %d-%d (%s %d)", what, (unsigned)PortFrameCount(), y0, y1,
                bad >= 0 ? "row" : "glyphs", bad);
}

static void PpuVerify(const OuterRows* r, int glyphStart) {
    int y;
    if (!PpuSaveRows(r->y0, r->y1, glyphStart))
        return;
    OuterRows serial = *r;
    serial.mosaic.layers = 0;
    if (r->mosaic.layers) {
        memcpy(sMosNextGy, r->mosaic.next, sizeof(sMosNextGy));
        memcpy(sMosAffX, r->mosaic.x, sizeof(sMosAffX));
        memcpy(sMosAffY, r->mosaic.y, sizeof(sMosAffY));
    }
    const int objSkipClear = sObjSkipClear; /* the reference samples every texel */
    sObjSkipClear = 0;
    const int objAffineSpan = sObjAffineSpan;
    sObjAffineSpan = 0;
    const int objRowRuns = sObjRowRuns;
    sObjRowRuns = 0;
    const int skipMargins = sSpotlightSkipMargins; /* compare with the full rows */
    sSpotlightSkipMargins = 0;
    const int textNeon = sTextNeon;
    sTextNeon = 0;
    const int bgPlainRows = sBgPlainRows;
    sBgPlainRows = 0;
    const int textMosaicRuns = sTextMosaicRuns;
    sTextMosaicRuns = 0;
    const int arenaFast = sArenaFast;
    sArenaFast = 0;
    for (y = r->y0; y < r->y1; y++)
        OuterRow(&serial, y);
    sTextNeon = textNeon;
    sBgPlainRows = bgPlainRows;
    sTextMosaicRuns = textMosaicRuns;
    sArenaFast = arenaFast;
    sObjSkipClear = objSkipClear;
    sObjAffineSpan = objAffineSpan;
    sObjRowRuns = objRowRuns;
    sSpotlightSkipMargins = skipMargins;
    PpuCheckRows(r->y0, r->y1, glyphStart, "margins");
}

/* Rows y0..y1 on every core; the glyphs found are merged into the list in row order. */
static void PpuRunBatch(const OuterRows* job, int y0, int y1) {
    static const PendingGlyph* order[PPU_MAX_THREADS * 1024];
    int i, slot, n = 0;
    if (sBgWorldLatched[1].fn || sBgWorldLatched[2].fn || sBgWorldLatched[3].fn)
        MapWorldTilePrime(); /* its per-room tables, filled before the cores read them */
    IsoPrime();
    sPpuJob = job;
    sPpuEnd = y1;
    SDL_SetAtomicInt(&sPpuNext, y0);
    for (i = 0; i < sPpuWorkers; i++)
        SDL_SignalSemaphore(sPpuGo[i]);
    PpuRows(sPpuWorkers);
    for (i = 0; i < sPpuWorkers; i++)
        SDL_WaitSemaphore(sPpuDone);
    for (slot = 0; slot <= sPpuWorkers; slot++)
        for (i = 0; i < sPpuGlyphCount[slot]; i++)
            order[n++] = &sPpuGlyphs[slot][i];
    if (n > 1)
        qsort(order, (size_t)n, sizeof(*order), PpuGlyphOrder);
    for (i = 0; i < n && sBgTextCount < 1024; i++)
        sBgTextGlyphs[sBgTextCount++] = order[i]->g;
}

/* ---- the GBA picture's rows on several cores ----------------------------------------------------------------------
 * Between the picture's lines the game's line events run (V-counter and HBlank interrupts, HBlank DMA): what they
 * change shows from the next line on. So the frame's line events run first, each line keeping what its drawing
 * reads that they can change (the display registers, the affine reference point, and the palettes and OAM when
 * they differ from the line before), and then the rows are drawn from those copies on every core like the margins'.
 * The result is the line-by-line one, pixel for pixel: KHCOM_PPU_VERIFY=1 also draws each frame line by line and
 * logs any difference. Frames with state carried from row to row stay line by line (PpuRowsIndependent, the title's
 * faded art); a vertical mosaic switched on halfway draws the rows kept so far and goes on line by line.
 * On by default on every build with the workers (at1280x720 the picture is160 of the canvas's180 rows).
 * KHCOM_PPU_INNER=0 turns it off for comparisons. */
typedef struct PpuLineState {
    uint8_t io[PPU_IO_KEPT];
    int32_t affX[2], affY[2];
    const uint16_t *pltt, *oam;
} PpuLineState;
static PpuLineState sPpuLines[GBA_SCREEN_H];
static uint16_t sPpuPltt[GBA_SCREEN_H][512], sPpuOam[GBA_SCREEN_H][512];
static int sPpuPlttKept, sPpuOamKept, sPpuInnerFrom, sPpuInnerOn = -1, sPpuInnerGlyphs, sPpuInnerFrames, sPpuInnerShared;
/* Verification draws the same rows twice; restore this once-per-frame marker
   before the parallel pass so the world name is emitted in both passes. */
static uint32_t sPpuInnerWorldEmitted;

static int sPpuInnerMosaicHeight;
static unsigned sPpuInnerMosaicLayers;

static void PpuInnerMosaicSeed(int gy) {
    if (!sPpuInnerMosaicLayers)
        return;
    const PpuLineState* reference = &sPpuLines[gy - gy % sPpuInnerMosaicHeight];
    for (int a = 0; a < 2; a++) {
        if (!(sPpuInnerMosaicLayers & (1u << a)))
            continue;
        sMosAffX[a] = reference->affX[a];
        sMosAffY[a] = reference->affY[a];
        sMosNextGy[a] = gy;
    }
}

static void PpuInnerRow(int y) {
    int gy = y - gPortScreen.originY;
    const PpuLineState* l = &sPpuLines[gy];
    sPpuIoView = l->io;
    sPpuPlttView = l->pltt;
    sPpuOamView = l->oam;
    sAffX[0] = l->affX[0]; sAffX[1] = l->affX[1];
    sAffY[0] = l->affY[0]; sAffY[1] = l->affY[1];
    PpuInnerMosaicSeed(gy);
    RenderLine(y, gy);
    sPpuIoView = NULL;
    sPpuPlttView = sPpuOamView = NULL;
}

/* Only use the block-first reference when the raster cannot change it. */
static bool PpuRasterStatic(void) {
    if (IO16(0x04) & 0x30)
        return false;
    for (int channel = 0; channel < 4; channel++)
        if ((IO16(0xBA + channel * 12) & 0xB000) == 0xA000)
            return false;
    return true;
}

/* The same for the affine mosaic's reference alone: a DMA that only writes a text layer's scroll each line (Marluxia's
   last fight, bos_lst_fld.c: one halfword to BG0's) leaves it as it is, and every row keeps its own registers. Without
   this a card break there with an affine effect on screen draws the whole picture on one core.
   KHCOM_PPU_MOSAIC_SCROLL_DMA, off by default. */
static bool PpuMosaicRasterStatic(void) {
    const char* enabled;
    PORT_ENV_ONCE(enabled, PortTunedEnv, "KHCOM_PPU_MOSAIC_SCROLL_DMA");
    if (!enabled || enabled[0] == '0')
        return PpuRasterStatic();
    if (IO16(0x04) & 0x30)
        return false;
    for (int channel = 0; channel < 4; channel++) {
        const int base = 0xB0 + channel * 12;
        const unsigned control = IO16(base + 10);
        if ((control & 0xB000) != 0xA000)
            continue;
        /* one halfword a line, to the same register: BG0HOFS..BG3VOFS */
        const uint32_t target = IO32(base + 4) - (uint32_t)GBA_IO;
        if (IO16(base + 8) != 1 || (control & 0x0460) != 0x0060 || target < 0x10 || target > 0x1E)
            return false;
    }
    return true;
}

static unsigned PpuStaticMosaicLayers(void) {
    const char* enabled;
    PORT_ENV_ONCE(enabled, PortTunedEnv, "KHCOM_PPU_STATIC_MOSAIC");
    if (!enabled || !PpuAffineMosaicDependent() || !PpuMosaicRasterStatic())
        return 0;
    const unsigned display = IO16(0x00);
    const unsigned mode = display & 7u;
    if (mode != 1 && mode != 2)
        return 0;
    unsigned layers = 0;
    if ((display & 0x400) && (IO16(0x0C) & 0x40) && !sTitleLogoBgHd)
        layers |= 1;
    if (mode == 2 && (display & 0x800) && (IO16(0x0E) & 0x40))
        layers |= 2;
    return layers;
}

/* Whether this frame's picture rows wait for the line events (PpuInnerKeep) */
static int PpuInnerBegin(void) {
    if (sPpuInnerOn < 0) {
        const char* env = PortTunedEnv("KHCOM_PPU_INNER");
        sFusePictureBottom = PortTunedEnv("KHCOM_PPU_FUSE_PICTURE_BOTTOM") != NULL;
        sFuseAllRows = PortTunedEnv("KHCOM_PPU_FUSE_ALL_ROWS") != NULL;
        sPpuInnerOn = !env || SDL_atoi(env) != 0; /* on wherever the workers exist; KHCOM_PPU_INNER=0 compares */
        if (sPpuInnerOn)
            PortLog("ppu: the picture's rows on several cores too");
    }
    if (sPpuWorkers < 0)
        PpuStart();
    if (sPpuInnerOn && ++sPpuInnerFrames == 600) { /* how often it acts, in the log the consoles' players send */
        PortLog("ppu: the picture's rows on %d cores in %d of the last 600 frames", sPpuWorkers + 1, sPpuInnerShared);
        sPpuInnerFrames = sPpuInnerShared = 0;
    }
    /* The HD bar's rows fill slots of their own (port_hdsprites.c PortHdTitleBarRow). Native title fades only
       write the worker's own cache and the row being drawn. */
    sPpuInnerMosaicLayers = 0;
    if (!sPpuInnerOn || sPpuWorkers <= 0 || (IO16(0x00) & 0x80))
        return 0;
    const unsigned mosaicLayers = PpuStaticMosaicLayers();
    const char* audit;
    PORT_ENV_ONCE(audit, PortTunedEnv, "KHCOM_PPU_MOSAIC_AUDIT");
    if (audit && PpuAffineMosaicDependent()) {
        PortLog("ppu mosaic: frame %u layers %u MOSAIC %04x DISPSTAT %04x DMA %04x %04x %04x %04x",
                (unsigned)PortFrameCount(), mosaicLayers, IO16(0x4C), IO16(0x04),
                IO16(0xBA), IO16(0xC6), IO16(0xD2), IO16(0xDE));
    }
    if (!PpuRowsIndependent(mosaicLayers != 0))
        return 0;
    sPpuInnerMosaicLayers = mosaicLayers;
    sPpuInnerMosaicHeight = ((IO16(0x4C) >> 4) & 15) + 1;
    sPpuInnerShared++;
    sPpuPlttKept = sPpuOamKept = -1;
    sPpuInnerFrom = 0;
    sPpuInnerGlyphs = sBgTextCount;
    sPpuInnerWorldEmitted = sWorldName.emitted;
    return 1;
}

static void PpuInnerDraw(int gy1);

/* Line gy, after its LineStart and LatchAffine: keep what its drawing reads. 0: draw this line and the rest now. */
static int PpuInnerKeep(int gy, int memoryMayChange) {
    PpuLineState* l = &sPpuLines[gy];
    if (!sPpuInnerMosaicLayers && PpuAffineMosaicDependent()) { /* a live affine mosaic carries its reference */
        PpuInnerDraw(gy);
        return 0;
    }
    memcpy(l->io, (const void*)(uintptr_t)GBA_IO, PPU_IO_KEPT);
    l->affX[0] = sAffX[0]; l->affX[1] = sAffX[1];
    l->affY[0] = sAffY[0]; l->affY[1] = sAffY[1];
    if (sPpuPlttKept < 0 || (memoryMayChange && memcmp(sPpuPltt[sPpuPlttKept], (const void*)(uintptr_t)GBA_PLTT, 1024)))
        memcpy(sPpuPltt[++sPpuPlttKept], (const void*)(uintptr_t)GBA_PLTT, 1024);
    if (sPpuOamKept < 0 || (memoryMayChange && memcmp(sPpuOam[sPpuOamKept], (const void*)(uintptr_t)GBA_OAM, 1024)))
        memcpy(sPpuOam[++sPpuOamKept], (const void*)(uintptr_t)GBA_OAM, 1024);
    l->pltt = sPpuPltt[sPpuPlttKept];
    l->oam = sPpuOam[sPpuOamKept];
    if (sPpuVerify) { /* the line-by-line drawing to compare with */
        sPpuIoView = NULL;
        int spotlightRuns = sSpotlightTileRuns;
        int spotlightTrim = sSpotlightTrimMargins;
        int spotlightOverlay = sSpotlightOverlayFast;
        int spotlightClear = sSpotlightClearRows;
        sSpotlightTileRuns = 0;
        int objSkipClear = sObjSkipClear;
        sObjSkipClear = 0;
        int objAffineSpan = sObjAffineSpan;
        sObjAffineSpan = 0;
        int objRowRuns = sObjRowRuns;
        sObjRowRuns = 0;
        sSpotlightTrimMargins = 0;
        sSpotlightOverlayFast = 0;
        sSpotlightClearRows = 0;
        int menuBgCopy = sMenuBgCopy;
        sMenuBgCopy = 0;
        int textNeon = sTextNeon;
        sTextNeon = 0;
        int bgPlainRows = sBgPlainRows;
        sBgPlainRows = 0;
        int textMosaicRuns = sTextMosaicRuns;
        sTextMosaicRuns = 0;
        int arenaFast = sArenaFast;
        sArenaFast = 0;
#ifdef PORT_NEON
        /* Compare the experimental narrow vector path against scalar rows,
           including the background and text occlusion buffers. */
        bool narrowVector = sNeonNarrowCompose;
        sNeonNarrowCompose = false;
#endif
        RenderLine(gy + gPortScreen.originY, gy);
        sSpotlightTileRuns = spotlightRuns;
        sObjSkipClear = objSkipClear;
        sObjAffineSpan = objAffineSpan;
        sObjRowRuns = objRowRuns;
        sSpotlightTrimMargins = spotlightTrim;
        sSpotlightOverlayFast = spotlightOverlay;
        sSpotlightClearRows = spotlightClear;
        sMenuBgCopy = menuBgCopy;
        sTextNeon = textNeon;
        sBgPlainRows = bgPlainRows;
        sTextMosaicRuns = textMosaicRuns;
        sArenaFast = arenaFast;
#ifdef PORT_NEON
        sNeonNarrowCompose = narrowVector;
#endif
    }
    return 1;
}

/* The kept rows 0..gy1 of the picture, on every core */
static void PpuInnerDraw(int gy1) {
    int32_t affX[2] = { sAffX[0], sAffX[1] }, affY[2] = { sAffY[0], sAffY[1] };
    int y0 = gPortScreen.originY + sPpuInnerFrom, y1 = gPortScreen.originY + gy1, check = 0;
    if (y1 <= y0)
        return;
    if (sPpuVerify)
        check = PpuSaveRows(y0, y1, sPpuInnerGlyphs);
    if (check)
        sWorldName.emitted = sPpuInnerWorldEmitted;
    PpuRunBatch(NULL, y0, y1);
    if (check)
        PpuCheckRows(y0, y1, sPpuInnerGlyphs, "picture");
    sPpuInnerWorldEmitted = sWorldName.emitted;
    if (sPpuInnerMosaicLayers) {
        PpuInnerMosaicSeed(gy1 - 1);
        for (int a = 0; a < 2; a++)
            if (sPpuInnerMosaicLayers & (1u << a))
                sMosNextGy[a] = gy1;
    }
    sAffX[0] = affX[0]; sAffX[1] = affX[1]; /* this core drew rows too: the line events' reference goes on */
    sAffY[0] = affY[0]; sAffY[1] = affY[1];
    sPpuInnerFrom = gy1;
}

static bool PpuCanDeferTop(void) {
    if (!sFuseAllRows || !sFusePictureBottom || sPpuVerify || sPpuWorkers <= 0 ||
        gPortScreen.originY <= 0 || gPortScreen.originY + GBA_SCREEN_H >= gPortScreen.height ||
        (IO16(0x00) & 7) != 0 || !PpuRasterStatic())
        return false;
    return PpuInnerBegin();
}

static bool PpuDrawPictureAndBottom(const OuterRows* top) {
    const int bottom = gPortScreen.originY + GBA_SCREEN_H;
    if (!sFusePictureBottom || sPpuVerify || sPpuInnerMosaicLayers ||
        sPpuInnerFrom != 0 || bottom >= gPortScreen.height)
        return false;
    /* The last HBlank has run. Picture rows read their own snapshots and
       bottom rows read the final state, with output committed in row order. */
    OuterRows rows = {bottom, gPortScreen.height, 1,
                      {sAffX[0], sAffX[1]}, {sAffY[0], sAffY[1]}, {0}};
    sPpuTopJob = top;
    PpuRunBatch(&rows, top ? top->y0 : gPortScreen.originY, rows.y1);
    sPpuTopJob = NULL;
    if (top) {
        static bool loggedAll;
        if (!loggedAll) {
            PortLog("ppu: fused all rows active");
            loggedAll = true;
        }
    }
    const int drawn = SDL_clamp(sBottom - GBA_SCREEN_H, 0, rows.y1 - rows.y0);
    for (int a = 0; a < 2; a++) {
        sAffX[a] = rows.affX[a] + (int16_t)IO16(0x22 + a * 0x10) * drawn;
        sAffY[a] = rows.affY[a] + (int16_t)IO16(0x26 + a * 0x10) * drawn;
    }
    static bool logged;
    if (!logged) {
        PortLog("ppu: fused picture and bottom batch active");
        logged = true;
    }
    return true;
}
#else
int PortPpuParallelRows(void (*fn)(void* ctx, int begin, int end), void* ctx, int count, int chunk) {
    (void)fn; (void)ctx; (void)count; (void)chunk;
    return 0;
}
#endif

static void RenderOuterRows(int y0, int y1, int below) {
    OuterRows r = {0};
    int a, drawn = 0;
    if (y1 <= y0)
        return;
    r.y0 = y0;
    r.y1 = y1;
    r.below = below;
    for (a = 0; a < 2; a++) {
        r.affX[a] = sAffX[a];
        r.affY[a] = sAffY[a];
    }
#ifdef PORT_PPU_THREADS
    if (sPpuWorkers < 0)
        PpuStart();
#if defined(PORT_LINUX) && defined(__arm__) && !defined(PORT_LINUX64_GUEST)
    /* A handheld's 320x240 field has 40 extension rows above and below. */
    const size_t minBatchPixels = 8 * 1024;
#elif defined(PORT_LINUX64_GUEST)
    /* The same 320x240 handheld field on the R36S (its launcher sets KHCOM_FIXED_480P):
       with the desktop batch its 12800-pixel bands were drawn on one core.
       KHCOM_PPU_HANDHELD_BATCH=0 keeps the desktop batch for A/B timing. */
    static int handheld = -1;
    if (handheld < 0) {
        const char* batch = SDL_getenv("KHCOM_PPU_HANDHELD_BATCH");
        handheld = PortFixed480p() && !(batch && batch[0] == '0' && !batch[1]);
    }
    const size_t minBatchPixels = handheld ? 8 * 1024 : 64 * 1024;
#else
    const size_t minBatchPixels = 64 * 1024;
#endif
    const size_t pixels = (size_t)(y1 - y0) * gPortScreen.width;
    if (sPpuWorkers > 0 && pixels < minBatchPixels)
        sPpuStats[4]++;
    const int first = below ? y0 : PPU_MAX(y0, gPortScreen.originY + sTop);
    const int last = below ? PPU_MIN(y1, gPortScreen.originY + sBottom) - 1 : y1 - 1;
    const char* mosaicMargins;
    PORT_ENV_ONCE(mosaicMargins, PortTunedEnv, "KHCOM_PPU_MOSAIC_MARGINS");
    const unsigned mosaicLayers = mosaicMargins && first <= last && !(IO16(0x00) & 0x80)
        ? PpuStaticMosaicLayers() : 0;
    if (sPpuWorkers > 0 && pixels >= minBatchPixels && PpuRowsIndependent(mosaicLayers != 0)) {
        int glyphStart = sBgTextCount;
        r.mosaic.layers = mosaicLayers;
        if (mosaicLayers) {
            r.mosaic.height = ((IO16(0x4C) >> 4) & 15) + 1;
            r.mosaic.first = first - gPortScreen.originY;
            memcpy(r.mosaic.next, sMosNextGy, sizeof(sMosNextGy));
            memcpy(r.mosaic.x, sMosAffX, sizeof(sMosAffX));
            memcpy(r.mosaic.y, sMosAffY, sizeof(sMosAffY));
        }
        PpuRunBatch(&r, y0, y1);
        if (sPpuVerify)
            PpuVerify(&r, glyphStart);
        if (mosaicLayers) {
            const int gy = last - gPortScreen.originY;
            SeedOuterMosaic(&r, gy);
            for (a = 0; a < 2; a++)
                if (mosaicLayers & (1u << a))
                    sMosNextGy[a] = gy + 1;
        }
    } else
#endif
    {
        int y;
        for (y = y0; y < y1; y++)
            OuterRow(&r, y);
    }
    /* the reference point the single-core loops left: line 0's above, one step per drawn row below */
    if (below)
        for (a = y0; a < y1; a++)
            drawn += a - gPortScreen.originY < sBottom;
    for (a = 0; a < 2; a++) {
        sAffX[a] = r.affX[a] + (int16_t)IO16(0x22 + a * 0x10) * drawn;
        sAffY[a] = r.affY[a] + (int16_t)IO16(0x26 + a * 0x10) * drawn;
    }
}

/* The sprite palette and the blend registers the picture is drawn with: the HD text is presented after the vertical
   blank, when the game has already loaded the next frame's palette, so a fade's text came out a frame ahead of the
   picture (the deck editor's L/R: the words over a black screen, 23/10). */
static uint16_t sTextObjPalette[256], sTextBld[3];
static uint16_t sEndingBgPalette[256], sEndingScroll; /* PortEndingArt is presented as late */
static int sTextLatched;
static uint16_t sJiminyHeaderPalette[16];
static int sJiminyHeaderBlank;

static void KeepJiminyHeaderPalette(void) {
    memcpy(sJiminyHeaderPalette, PLTT16 + 5 * 16, sizeof(sJiminyHeaderPalette));
    sJiminyHeaderBlank = (IO16(0) & 0x80) != 0;
}

void PortPpuJiminyFade(int* dark, int* white) {
    extern const uint16_t gJiminyBgPalette[];
    *dark = *white = 0;
    if (!sTextLatched) return;
    if (sJiminyHeaderBlank) { *white = 255; return; }
    PortPaletteFade(gJiminyBgPalette + 5 * 16, sJiminyHeaderPalette, 16, dark, white);
}

void PortPpuRenderFrame(void) {
    const char* spotlightTileRuns;
    PORT_ENV_ONCE(spotlightTileRuns, PortTunedEnv, "KHCOM_PPU_SPOTLIGHT_TILE_RUNS");
    sSpotlightTileRuns = spotlightTileRuns != NULL;
    const char* objSkipClear;
    PORT_ENV_ONCE(objSkipClear, PortTunedEnv, "KHCOM_PPU_OBJ_SKIP_CLEAR_RUNS");
    sObjSkipClear = objSkipClear != NULL;
    const char* objAffineSpan;
    PORT_ENV_ONCE(objAffineSpan, PortTunedEnv, "KHCOM_PPU_OBJ_AFFINE_SPAN");
    sObjAffineSpan = objAffineSpan != NULL;
    const char* objRowRuns;
    PORT_ENV_ONCE(objRowRuns, PortTunedEnv, "KHCOM_PPU_OBJ_ROW_RUNS");
    sObjRowRuns = objRowRuns != NULL;
    const char* spotlightBg0Runs;
    PORT_ENV_ONCE(spotlightBg0Runs, PortTunedEnv, "KHCOM_PPU_SPOTLIGHT_BG0_RUNS");
    sSpotlightBg0Runs = spotlightBg0Runs != NULL;
    const char* spotlightTrimMargins;
    PORT_ENV_ONCE(spotlightTrimMargins, PortTunedEnv, "KHCOM_PPU_SPOTLIGHT_TRIM_MARGINS");
    sSpotlightTrimMargins = spotlightTrimMargins != NULL;
    const char* spotlightOverlayFast;
    PORT_ENV_ONCE(spotlightOverlayFast, PortTunedEnv, "KHCOM_PPU_SPOTLIGHT_OVERLAY_FAST");
    sSpotlightOverlayFast = spotlightOverlayFast != NULL;
    const char* spotlightBg0Edges;
    PORT_ENV_ONCE(spotlightBg0Edges, PortTunedEnv, "KHCOM_PPU_SPOTLIGHT_BG0_EDGES");
    sSpotlightBg0Edges = spotlightBg0Edges != NULL;
    const char* spotlightClearRows;
    PORT_ENV_ONCE(spotlightClearRows, PortTunedEnv, "KHCOM_PPU_SPOTLIGHT_CLEAR_ROWS");
    sSpotlightClearRows = spotlightClearRows != NULL;
    const char* narrowSideFill;
    PORT_ENV_ONCE(narrowSideFill, PortTunedEnv, "KHCOM_PPU_NARROW_SIDE_FILL");
    sNarrowSideFill = narrowSideFill != NULL;
    const char* menuBgCopy;
    PORT_ENV_ONCE(menuBgCopy, PortTunedEnv, "KHCOM_PPU_MENU_BG_COPY");
    sMenuBgCopy = menuBgCopy != NULL;
    const char* spotlightSkipMargins;
    PORT_ENV_ONCE(spotlightSkipMargins, PortTunedEnv, "KHCOM_PPU_SPOTLIGHT_SKIP_MARGINS");
    sSpotlightSkipMargins = spotlightSkipMargins != NULL;
    const char* textNeon;
    PORT_ENV_ONCE(textNeon, PortTunedEnv, "KHCOM_PPU_TEXT_NEON");
    sTextNeon = textNeon != NULL;
    const char* bgPlainRows;
    PORT_ENV_ONCE(bgPlainRows, PortTunedEnv, "KHCOM_PPU_BG_PLAIN_ROWS");
    sBgPlainRows = bgPlainRows != NULL;
    const char* textMosaicRuns;
    PORT_ENV_ONCE(textMosaicRuns, PortTunedEnv, "KHCOM_PPU_TEXT_MOSAIC_RUNS");
    sTextMosaicRuns = textMosaicRuns != NULL && textMosaicRuns[0] != '0';
    const char* arenaFast;
    PORT_ENV_ONCE(arenaFast, PortTunedEnv, "KHCOM_PPU_ARENA_FAST");
    sArenaFast = arenaFast != NULL;
#ifdef PORT_NEON
    const char* neonOpaqueCompose;
    PORT_ENV_ONCE(neonOpaqueCompose, PortTunedEnv, "KHCOM_PPU_NEON_OPAQUE_COMPOSE");
    sNeonOpaqueCompose = neonOpaqueCompose != NULL;
    const char* neonNarrowCompose;
    PORT_ENV_ONCE(neonNarrowCompose, PortTunedEnv, "KHCOM_PPU_NEON_NARROW_COMPOSE");
    sNeonNarrowCompose = neonNarrowCompose != NULL;
    const char* journalCentralVector;
    PORT_ENV_ONCE(journalCentralVector, PortTunedEnv, "KHCOM_PPU_JOURNAL_CENTRAL_VECTOR");
    sJournalCentralVector = journalCentralVector != NULL;
    const char* menuBgVector;
    PORT_ENV_ONCE(menuBgVector, PortTunedEnv, "KHCOM_PPU_MENU_BG_VECTOR");
    sMenuBgVector = menuBgVector != NULL;
    const char* narrowPlainVector;
    PORT_ENV_ONCE(narrowPlainVector, PortTunedEnv, "KHCOM_PPU_NARROW_PLAIN_VECTOR");
    sNarrowPlainVector = narrowPlainVector != NULL;
    const char* widePlainVector;
    PORT_ENV_ONCE(widePlainVector, PortTunedEnv, "KHCOM_PPU_WIDE_PLAIN_VECTOR");
    sWidePlainVector = widePlainVector != NULL;
    const char* narrowSecondVector;
    PORT_ENV_ONCE(narrowSecondVector, PortTunedEnv, "KHCOM_PPU_NARROW_SECOND_VECTOR");
    sNarrowSecondVector = narrowSecondVector != NULL;
    const char* wideSecondVector;
    PORT_ENV_ONCE(wideSecondVector, PortTunedEnv, "KHCOM_PPU_WIDE_SECOND_VECTOR");
    sWideSecondVector = wideSecondVector != NULL;
    const char* journalPageVector;
    PORT_ENV_ONCE(journalPageVector, PortTunedEnv, "KHCOM_PPU_JOURNAL_PAGE_VECTOR");
    sJournalPageVector = journalPageVector != NULL;
    {
        extern Mode gModeWorldinspect;
        extern Mode* gCurrentMode;
        const char* vectorWorldBackground;
        PORT_ENV_ONCE(vectorWorldBackground, PortTunedEnv, "KHCOM_PPU_WORLDINSPECT_BACKGROUND_VECTOR");
        sWorldInspectBgVector = vectorWorldBackground && gCurrentMode == &gModeWorldinspect;
        extern Mode gModeMapinspect;
        const char* vectorMapInspect;
        PORT_ENV_ONCE(vectorMapInspect, PortTunedEnv, "KHCOM_PPU_MAPINSPECT_OPAQUE_VECTOR");
        sMapInspectOpaqueVector = vectorMapInspect && gCurrentMode == &gModeMapinspect;
    }
    const char* neonScreenCompose;
    PORT_ENV_ONCE(neonScreenCompose, PortTunedEnv, "KHCOM_PPU_NEON_SCREEN_COMPOSE");
    sNeonScreenCompose = neonScreenCompose != NULL;
    const char* neonEffectCompose;
    PORT_ENV_ONCE(neonEffectCompose, PortTunedEnv, "KHCOM_PPU_NEON_EFFECT_COMPOSE");
    sNeonEffectCompose = neonEffectCompose != NULL;
    const char* probeCompose;
    PORT_ENV_ONCE(probeCompose, PortTunedEnv, "KHCOM_PPU_PROBE_COMPOSE");
    sProbeComposeGates = probeCompose && PortFrameCount() % 30 == 0;
    if (sProbeComposeGates)
        memset(sComposeGates, 0, sizeof(sComposeGates));
#endif
    static int profilePhases = -1;
    static int profileRows = -1;
    static unsigned profileFrame = 0;
    if (profileRows < 0) {
        const char* frame = PortTunedEnv("KHCOM_PPU_PROFILE_FRAME");
        profileFrame = frame ? (unsigned)SDL_atoi(frame) : 0;
        profileRows = PortTunedEnv("KHCOM_PPU_ROW_TIMES") != NULL;
    }
    const unsigned frame = (unsigned)PortFrameCount();
    const bool profileSample = frame % 30 == 0 ||
        (profileFrame && frame >= profileFrame - 1 && frame <= profileFrame + 1);
    sPpuSampleRows = profileRows && profileSample;
    if (sPpuSampleRows)
        memset(sPpuRowTimes, 0, sizeof(sPpuRowTimes));
    uint64_t phaseStart = 0, topStart = 0, pictureStart = 0, bottomStart = 0, overlayStart = 0;
    if (profilePhases < 0)
        profilePhases = PortTunedEnv("KHCOM_PPU_PHASES") != NULL;
    if (profilePhases && profileSample)
        phaseStart = SDL_GetPerformanceCounter();
    int gy;
    int w = gPortScreen.width;
    extern Mode gModeJiminy;
    extern Mode* gCurrentMode;
    extern const uint16_t gJiminyStoryDetailMap[];
    extern const uint16_t gJiminyCardDetailMap[], gJiminyCharacterDetailMap[];
    extern const uint16_t gJiminyCardListMap[];
    extern const uint16_t gJiminyRootMap[], gJiminyRikuRootMap[];
    const uint16_t* shownMap = (const uint16_t*)(VRAM8 + ((IO16(0xA) >> 8) & 31) * 2048);
    int journalFrame = gCurrentMode == &gModeJiminy &&
        (IO16(0) & 0x287) == 0x200 && !(IO16(0xA) & 0xC000) &&
        !(IO16(0x14) & 0x1FF) && !(IO16(0x16) & 0x1FF);

    /* All three lists share these body rows; their header tiles differ.
       Select from the map actually presented, never the next menu state. */
    sJiminyBookFrame = PortJiminyDetailMap(shownMap, gJiminyCardListMap) ? gJiminyCardListMap : NULL;
    sJiminyDetailCapture = journalFrame &&
        (PortJiminyDetailMap(shownMap, gJiminyStoryDetailMap) ||
         PortJiminyDetailMap(shownMap, gJiminyCardDetailMap) ||
         PortJiminyDetailMap(shownMap, gJiminyCharacterDetailMap));
    /* The native right sheet also belongs to every list. Geometry repair
       is independent of optional HD cards, HUD and font resources. */
    sJiminyCoverCapture = journalFrame &&
        (PortJiminyDetailMap(shownMap, gJiminyRootMap) ||
         PortJiminyDetailMap(shownMap, gJiminyRikuRootMap));
    sJiminyPageCapture = journalFrame && (sJiminyBookFrame || sJiminyDetailCapture || sJiminyCoverCapture);
    sJiminyPaperCapture = gPortConfig.hdCards && journalFrame && (sJiminyBookFrame || sJiminyDetailCapture);
    if (sJiminyPaperCapture) memset(sJiminyPaperMask, 0, sizeof(sJiminyPaperMask));
    if (sJiminyDetailCapture) memset(sJiminyNameEdges, 0, sizeof(sJiminyNameEdges));
    if (sJiminyPageCapture) memset(sJiminyPageRows, 0, sizeof(sJiminyPageRows));

    memcpy(sTextObjPalette, PLTT16 + 256, sizeof(sTextObjPalette));
    memcpy(sEndingBgPalette, PLTT16, sizeof(sEndingBgPalette));
    sEndingScroll = IO16(0x12) & 511;
    sTextBld[0] = IO16(0x50);
    sTextBld[1] = IO16(0x52);
    sTextBld[2] = IO16(0x54);
    sTextLatched = 1;
    KeepJiminyHeaderPalette();
    PortPpuBeginFrame();
    LatchAffine(1);
    QueueMainHdParts();
    ExportSprites();

    /* Lines above the original picture: state of line 0. */
    if (phaseStart) topStart = SDL_GetPerformanceCounter();
#ifdef PORT_PPU_THREADS
    const bool topQueued = PpuCanDeferTop();
    const OuterRows topRows = {0, gPortScreen.originY, 0,
                               {sAffX[0], sAffX[1]}, {sAffY[0], sAffY[1]}, {0}};
    if (!topQueued)
#endif
        RenderOuterRows(0, gPortScreen.originY, 0);
    if (phaseStart) pictureStart = SDL_GetPerformanceCounter();
    bool bottomDrawn = false;

#ifdef PORT_PPU_THREADS
    if (topQueued || PpuInnerBegin()) {
        int kept = 1;
        int memoryMayChange = 1;
        for (gy = 0; gy < GBA_SCREEN_H; gy++) {
            LineStart(gy);
            LatchAffine(0);
            if (kept)
                kept = PpuInnerKeep(gy, memoryMayChange);
            if (!kept)
                RenderLine(gy + gPortScreen.originY, gy);
            StepAffine(1);
            memoryMayChange = HBlank(gy);
        }
        if (kept) {
            bottomDrawn = PpuDrawPictureAndBottom(topQueued ? &topRows : NULL);
            if (!bottomDrawn)
                PpuInnerDraw(GBA_SCREEN_H);
        }
    } else
#endif
    for (gy = 0; gy < GBA_SCREEN_H; gy++) {
        LineStart(gy);
        LatchAffine(0);
        RenderLine(gy + gPortScreen.originY, gy);
        StepAffine(1);
        HBlank(gy);
    }
#ifdef PORT_PPU_THREADS
    if (topQueued && !bottomDrawn) {
        const int32_t affX[2] = {sAffX[0], sAffX[1]}, affY[2] = {sAffY[0], sAffY[1]};
        PpuRunBatch(&topRows, topRows.y0, topRows.y1);
        for (int a = 0; a < 2; a++) {
            sAffX[a] = affX[a];
            sAffY[a] = affY[a];
        }
    }
#endif
    if (!sLastFrameBlank) {
        /* the game's own fades rewrite the palettes: a picture of one colour
           (all white or all black) is a blank frame of the transition too */
        const uint32_t* row = gPortFrame + gPortScreen.originY * w + gPortScreen.originX;
        uint32_t first = row[0];
        int x, uniform = 1;
        for (gy = 0; gy < GBA_SCREEN_H && uniform; gy += 2, row += 2 * w)
            for (x = 0; x < GBA_SCREEN_W; x += 2)
                if (row[x] != first) { uniform = 0; break; }
        sLastFrameBlank = uniform;
    }

    if (phaseStart) bottomStart = SDL_GetPerformanceCounter();
    /* Lines below the original picture: state after line 159. */
    if (!bottomDrawn)
        RenderOuterRows(gPortScreen.originY + GBA_SCREEN_H, gPortScreen.height, 1);
    if (phaseStart) overlayStart = SDL_GetPerformanceCounter();
    MainHdOver();
    CaptureMenuMarginPixels();
#ifdef PORT_NEON
    if (sProbeComposeGates) {
        unsigned gates[9] = {0};
        for (int row = 0; row < gPortScreen.height; row++)
            for (unsigned bit = 0; bit < 9; bit++)
                gates[bit] += (sComposeGates[row] >> bit) & 1u;
        PortLog("ppu gates: frame %u rows %u geometry %u windows %u sprites %u effects %u special %u layers %u correction %u second %u",
                (unsigned)PortFrameCount(), gates[0], gates[1], gates[2], gates[3], gates[4],
                gates[5], gates[6], gates[7], gates[8]);
    }
    if (sJournalCentralVector) {
        static bool logged;
        if (!logged) for (int y = 0; y < GBA_SCREEN_H; y++) if (sJournalCentralRows[y]) {
            PortLog("ppu: journal central vector active"); logged = true; break;
        }
    }
    static bool neonScreenLogged;
    static bool mapInspectLogged;
    if (sMapInspectOpaqueVector && !mapInspectLogged) {
        for (int row = 0; row < gPortScreen.height; row++) {
            if (sMapInspectOpaqueRows[row]) {
                PortLog("ppu: map inspect opaque vector active");
                mapInspectLogged = true;
                break;
            }
        }
    }
    static bool worldBackgroundLogged;
    if (sWorldInspectBgVector && !worldBackgroundLogged) {
        for (int row = 0; row < gPortScreen.height; row++) {
            if (sWorldInspectBgRows[row]) {
                PortLog("ppu: world inspect background vector active");
                worldBackgroundLogged = true;
                break;
            }
        }
    }
    static bool spotlightScreenLogged;
    if (sSpotlightOverlayFast && sSpotlight && !spotlightScreenLogged) {
        for (int row = 0; row < GBA_SCREEN_H; row++) {
            if (sSpotlightScreenRows[row]) {
                PortLog("ppu: spotlight screen vector active");
                spotlightScreenLogged = true;
                break;
            }
        }
    }
    if (sNeonScreenCompose && !neonScreenLogged) {
        for (int row = 0; row < GBA_SCREEN_H; row++) {
            if (sNeonScreenRows[row]) {
                PortLog("ppu: NEON screen composition active");
                neonScreenLogged = true;
                break;
            }
        }
    }
    static bool neonEffectLogged;
    if (sNeonEffectUsed && !neonEffectLogged) {
        PortLog("ppu: NEON effect composition active");
        neonEffectLogged = true;
    }
    static bool neonOpaqueLogged;
    if (sNeonOpaqueCompose && !neonOpaqueLogged) {
        for (int row = 0; row < gPortScreen.height; row++) {
            if (sNeonOpaqueRows[row]) {
                PortLog("ppu: NEON opaque composition active");
                neonOpaqueLogged = true;
                break;
            }
        }
    }
#endif
    if (sPpuSampleRows) {
        PpuRowTimes bands[2] = {{0}};
        for (int row = 0; row < gPortScreen.height; row++) {
            const int gbaY = row - gPortScreen.originY;
            PpuRowTimes* sum = &bands[gbaY < 0 || gbaY >= GBA_SCREEN_H];
            sum->backgrounds += sPpuRowTimes[row].backgrounds;
            sum->objects += sPpuRowTimes[row].objects;
            sum->compose += sPpuRowTimes[row].compose;
            sum->overlay += sPpuRowTimes[row].overlay;
            for (int kind = 0; kind < 4; kind++) {
                sum->bgCount[kind] += sPpuRowTimes[row].bgCount[kind];
                sum->bgTicks[kind] += sPpuRowTimes[row].bgTicks[kind];
                sum->layerTicks[kind] += sPpuRowTimes[row].layerTicks[kind];
            }
        }
        const double ms = 1000.0 / SDL_GetPerformanceFrequency();
        for (int band = 0; band < 2; band++) {
            const PpuRowTimes* sum = &bands[band];
            PortLog("ppu row work: frame %u %s backgrounds %.3f objects %.3f compose %.3f overlay %.3f core-ms",
                    (unsigned)PortFrameCount(), band ? "margins" : "picture",
                    sum->backgrounds * ms, sum->objects * ms, sum->compose * ms, sum->overlay * ms);
            PortLog("ppu bg modes: frame %u %s text4 %u %.3f text8 %u %.3f affine %u %.3f bitmap %u %.3f",
                    (unsigned)PortFrameCount(), band ? "margins" : "picture",
                    sum->bgCount[0], sum->bgTicks[0] * ms, sum->bgCount[1], sum->bgTicks[1] * ms,
                    sum->bgCount[2], sum->bgTicks[2] * ms, sum->bgCount[3], sum->bgTicks[3] * ms);
            PortLog("ppu bg layers: frame %u %s bg0 %.3f bg1 %.3f bg2 %.3f bg3 %.3f core-ms",
                    frame, band ? "margins" : "picture",
                    sum->layerTicks[0] * ms, sum->layerTicks[1] * ms,
                    sum->layerTicks[2] * ms, sum->layerTicks[3] * ms);
        }
    }
    if (phaseStart) {
        const uint64_t end = SDL_GetPerformanceCounter();
        const double msPerTick = 1000.0 / SDL_GetPerformanceFrequency();
        PortLog("ppu phases: frame %u setup %.3f top %.3f picture %.3f bottom %.3f overlays %.3f ms",
                (unsigned)PortFrameCount(), (topStart - phaseStart) * msPerTick,
                (pictureStart - topStart) * msPerTick, (bottomStart - pictureStart) * msPerTick,
                (overlayStart - bottomStart) * msPerTick, (end - overlayStart) * msPerTick);
    }
}

/* A skipped frame (frame_skip, the device is late): the visible lines' events reach the game as in a drawn frame
   (V-counter and HBlank interrupts, HBlank DMA), nothing is drawn and the canvas keeps the last picture. */
void PortPpuRunFrameEvents(void) {
    int gy;

    for (gy = 0; gy < GBA_SCREEN_H; gy++) {
        LineStart(gy);
        HBlank(gy);
    }
}

/* Remaining lines of the frame (VBlank period) after the VBlank interrupt. */
void PortPpuVBlankLines(void) {
    int line;

    for (line = GBA_SCREEN_H + 1; line < 228; line++) {
        LineStart(line);
        HBlank(line);
    }
    IO16(0x06) = 0;
}

/* ---- HUD layer ----------------------------------------------------------------
 * HUD sprites (drawn between PortHudBegin/End) are rendered into their own
 * ARGB buffer, gPortHudW x gPortHudH, which the presenter scales by
 * gPortHudScale: larger than the world while staying pixel-exact. Each
 * sprite keeps its distance to the screen edge it is anchored to.
 */
void PortMenuTabBg(int side, int bg, int x, int y) {
    int i = side > 0;
    sMenuPend.tabBg[i] = bg; sMenuPend.tabX[i] = x; sMenuPend.tabY[i] = y;
    sMenuPend.tabFrame = NULL;
}
void PortMenuTabSprite(void* frame, void* tiles, void* palette) {
    sMenuPend.tabFrame = frame; sMenuPend.tabTiles = tiles; sMenuPend.tabPalette = palette;
}

void PortMenuHeaderSource(void* frame, void* tiles, void* palette) {
    sMenuPend.headerFrame = frame;
    sMenuPend.headerTiles = tiles;
    sMenuPend.headerPalette = palette;
    if (!frame) {
        memset(sMenuPend.bands, 0, sizeof(sMenuPend.bands));
        sMenuPend.tabFrame = NULL;
        sMenuPend.tabBg[0] = sMenuPend.tabBg[1] = -1;
        sMenuShown = sMenuPend; /* a new mode: nothing of the old one stays */
        sMenuModeStart = PortFrameCount();
    }
}

static int ObjColor(uint16_t a0, uint16_t a2, int tx, int ty, int ow, int mapping1d) {
    int bpp8 = (a0 >> 13) & 1;
    int tileBase = a2 & 0x3FF;
    int tile, ci;
    uint32_t off;

    if (bpp8) {
        tile = mapping1d ? tileBase + ((ty >> 3) * (ow >> 3) + (tx >> 3)) * 2 : tileBase + (ty >> 3) * 32 + (tx >> 3) * 2;
        off = 0x10000 + (tile & 0x3FF) * 32 + (ty & 7) * 8 + (tx & 7);
        ci = VRAM8[off];
        return ci ? (PLTT16[256 + ci] & 0x7FFF) : -1;
    }
    tile = mapping1d ? tileBase + (ty >> 3) * (ow >> 3) + (tx >> 3) : tileBase + (ty >> 3) * 32 + (tx >> 3);
    off = 0x10000 + (tile & 0x3FF) * 32 + (ty & 7) * 4 + ((tx & 7) >> 1);
    ci = (tx & 1) ? (VRAM8[off] >> 4) : (VRAM8[off] & 15);
    return ci ? (PLTT16[256 + (a2 >> 12) * 16 + ci] & 0x7FFF) : -1;
}

/* Development aid for the HD inventory (KHCOM_HDSPRITE_EXPORT=dir): every sprite drawn, assembled in its frame's
   coordinates with the palette it is shown with, saved once as <dir>/<tiles address>_<frame address>.bmp;
   port/tools/hdsprite_catalog.py names them from the ROM symbols. */
#if defined(PORT_PPU_THREADS) && !defined(PORT_GBA_RELOC) /* the desktop builds, where SDL is at hand */
typedef struct ExportCanvas {
    const void *tiles, *frame;
    uint32_t px[256 * 256]; /* frame coordinates -128..127 */
    int used;
} ExportCanvas;

static void ExportSprites(void) {
    static const char* dir;
    static int checked;
    static const void* (*seen)[2];
    static int seenCount;
    ExportCanvas* canvas;
    int i, n = 0, mapping1d = (IO16(0x00) >> 6) & 1;
    if (!checked) {
        dir = SDL_getenv("KHCOM_HDSPRITE_EXPORT");
        checked = 1;
    }
    if (!dir)
        return;
    if (!seen)
        seen = calloc(8192, sizeof(*seen));
    canvas = calloc(32, sizeof(*canvas));
    if (!seen || !canvas) {
        free(canvas);
        return;
    }
    for (i = 0; i < OamCount(); i++) {
        uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1), a2 = OamAttr(i, 2);
        int affine = (a0 >> 8) & 1, dbl = (a0 >> 9) & 1, shape = (a0 >> 14) & 3, size = (a1 >> 14) & 3;
        int ow, oh, k, x, y, hf, vf;
        const OamHdPart* part = &sOamHd[i];
        ExportCanvas* c = NULL;
        if ((!affine && dbl) || shape == 3 || !part->tiles || !part->w)
            continue;
        for (k = 0; k < seenCount; k++)
            if (seen[k][0] == part->tiles && seen[k][1] == part->frame)
                break;
        if (k < seenCount)
            continue;
        for (k = 0; k < n; k++)
            if (canvas[k].tiles == part->tiles && canvas[k].frame == part->frame)
                c = &canvas[k];
        if (!c) {
            if (n == 32)
                continue;
            c = &canvas[n++];
            c->tiles = part->tiles;
            c->frame = part->frame;
        }
        ow = sObjSize[shape][size][0];
        oh = sObjSize[shape][size][1];
        /* the part's own flips: the OAM's less the entry's (affine parts have none) */
        hf = affine ? 0 : (((a1 >> 12) & 1) ^ (part->flags & 1));
        vf = affine ? 0 : (((a1 >> 13) & 1) ^ ((part->flags >> 1) & 1));
        for (y = 0; y < oh; y++)
            for (x = 0; x < ow; x++) {
                int col = ObjColor(a0, a2, hf ? ow - 1 - x : x, vf ? oh - 1 - y : y, ow, mapping1d);
                int lx = part->x + x + 128, ly = part->y + y + 128;
                if (col >= 0 && lx >= 0 && ly >= 0 && lx < 256 && ly < 256) {
                    c->px[ly * 256 + lx] = 0xFF000000u | sColorLut[col];
                    c->used = 1;
                }
            }
    }
    for (i = 0; i < n; i++) {
        char path[512];
        SDL_Surface* s;
        if (!canvas[i].used || seenCount == 8192)
            continue;
        seen[seenCount][0] = canvas[i].tiles;
        seen[seenCount][1] = canvas[i].frame;
        seenCount++;
        SDL_snprintf(path, sizeof(path), "%s/%08x_%08x.bmp", dir, (unsigned)(uintptr_t)canvas[i].tiles,
                     (unsigned)(uintptr_t)canvas[i].frame);
        s = SDL_CreateSurfaceFrom(256, 256, SDL_PIXELFORMAT_ARGB8888, canvas[i].px, 256 * 4);
        if (s) {
            SDL_SaveBMP(s, path);
            SDL_DestroySurface(s);
        }
    }
    free(canvas);
}
#else
static void ExportSprites(void) {
}
#endif

/* Colour of the header asset at (tx, y), tx counted from its left edge; -1
   when transparent or not drawable. Neither cursor OAM nor the finished
   framebuffer enters it. */
static int MenuSpriteColor(const uint16_t* frame, const ObjTiles* tiles,
                           const ObjPalette* palette, int y, int col0, int* top, int* bottom) {
    const uint16_t* p = frame;
    int n, i, left = 32767, offset = 0, col = -1;
    if (!p || !tiles || !palette ||
        tiles->self != tiles || palette->self != palette ||
        (IO16(0) & 0x80) || !(IO16(0) & 0x1000))
        return -2;
    n = *p++;
    if (n > 128) return -2;
    for (i = 0; i < n; i++) {
        int x = p[i * 3 + 1] & 511, oy = p[i * 3] & 255, shape = p[i * 3] >> 14;
        if (x >= 256) x -= 512;
        if (x < left) left = x;
        if (oy >= 128) oy -= 256;
        if (top && shape < 3) {
            int oh = sObjSize[shape][p[i * 3 + 1] >> 14][1];
            if (oy < *top) *top = oy;
            if (oy + oh > *bottom) *bottom = oy + oh;
        }
    }
    for (i = 0; i < n; i++) {
        uint16_t a0 = p[i * 3], a1 = p[i * 3 + 1], a2 = p[i * 3 + 2];
        int shape = a0 >> 14, size = a1 >> 14, x = a1 & 511, oy = a0 & 255;
        int ow, oh, tx, ty, tile;
        if (shape >= 3) continue;
        ow = sObjSize[shape][size][0]; oh = sObjSize[shape][size][1];
        if (x >= 256) x -= 512;
        if (oy >= 128) oy -= 256;
        tx = left + col0 - x; ty = y - oy;
        tile = tiles->allocated ? offset : (a2 & 1023);
        offset += (ow * oh / 64) * ((a0 & 0x2000) ? 2 : 1);
        if (tx < 0 || tx >= ow || ty < 0 || ty >= oh) continue;
        if (a1 & 0x1000) tx = ow - 1 - tx;
        if (a1 & 0x2000) ty = oh - 1 - ty;
        a2 = ((tile + tiles->index) & 1023) |
             (((a2 >> 12) + palette->index) << 12);
        col = ObjColor(a0, a2, tx, ty, ow, (IO16(0) & 0x40) != 0);
        if (col >= 0) break;
    }
    return col;
}

typedef struct HeaderSamplerPiece {
    uint16_t a0, a1, a2;
    int x, y, width, height, tile;
} HeaderSamplerPiece;

typedef struct HeaderSampler {
    HeaderSamplerPiece pieces[128];
    int count, left, top, bottom, mapping1d;
} HeaderSampler;

static int HeaderSamplerInit(HeaderSampler* out, const uint16_t* frame,
                             const ObjTiles* tiles, const ObjPalette* palette) {
    const uint16_t* p;
    int n, i, offset = 0;
    if (!frame || !tiles || !palette || tiles->self != tiles || palette->self != palette ||
        (IO16(0) & 0x80) || !(IO16(0) & 0x1000) || frame[0] > 128)
        return 0;
    n = frame[0]; p = frame + 1;
    out->count = 0; out->left = out->top = 32767; out->bottom = -32767;
    out->mapping1d = (IO16(0) & 0x40) != 0;
    for (i = 0; i < n; i++) {
        int x = p[i*3+1] & 511, y = p[i*3] & 255, shape = p[i*3] >> 14;
        if (x >= 256) x -= 512;
        if (y >= 128) y -= 256;
        if (x < out->left) out->left = x;
        if (shape < 3) {
            int height = sObjSize[shape][p[i*3+1] >> 14][1];
            if (y < out->top) out->top = y;
            if (y + height > out->bottom) out->bottom = y + height;
        }
    }
    for (i = 0; i < n; i++) {
        uint16_t a0 = p[i*3], a1 = p[i*3+1], a2 = p[i*3+2];
        int shape = a0 >> 14, size = a1 >> 14, tile;
        HeaderSamplerPiece* part;
        if (shape >= 3) continue;
        part = &out->pieces[out->count++];
        part->a0 = a0; part->a1 = a1;
        part->x = a1 & 511; if (part->x >= 256) part->x -= 512;
        part->y = a0 & 255; if (part->y >= 128) part->y -= 256;
        part->width = sObjSize[shape][size][0]; part->height = sObjSize[shape][size][1];
        tile = tiles->allocated ? offset : (a2 & 1023);
        offset += (part->width * part->height / 64) * ((a0 & 0x2000) ? 2 : 1);
        part->a2 = (uint16_t)(((tile + tiles->index) & 1023) | (((a2 >> 12) + palette->index) << 12));
    }
    return 1;
}

static int HeaderSamplerColor(const HeaderSampler* sampler, int y, int col0) {
    int i;
    for (i = 0; i < sampler->count; i++) {
        const HeaderSamplerPiece* part = &sampler->pieces[i];
        int tx = sampler->left + col0 - part->x, ty = y - part->y, color;
        if (tx < 0 || tx >= part->width || ty < 0 || ty >= part->height) continue;
        if (part->a1 & 0x1000) tx = part->width - 1 - tx;
        if (part->a1 & 0x2000) ty = part->height - 1 - ty;
        color = ObjColor(part->a0, part->a2, tx, ty, part->width, sampler->mapping1d);
        if (color >= 0) return color;
    }
    return -1;
}

enum { HEADER_SEARCH_WIDTH = 96 };

static void HeaderSamplerRow(const HeaderSampler* sampler, int y, int16_t row[HEADER_SEARCH_WIDTH]) {
    int i;
    for (i = 0; i < HEADER_SEARCH_WIDTH; i++)
        row[i] = -1;
    /* Paint back to front so the first opaque OBJ in the frame still wins. */
    for (i = sampler->count - 1; i >= 0; i--) {
        const HeaderSamplerPiece* part = &sampler->pieces[i];
        int ty = y - part->y, left = part->x - sampler->left;
        int start = left > 0 ? left : 0, end = left + part->width, x;
        int flipped = part->a1 & 0x1000;
        if (ty < 0 || ty >= part->height) continue;
        if (part->a1 & 0x2000) ty = part->height - 1 - ty;
        if (end > HEADER_SEARCH_WIDTH) end = HEADER_SEARCH_WIDTH;
        for (x = start; x < end; x++) {
            int tx = x - left;
            int color = ObjColor(part->a0, part->a2, flipped ? part->width - 1 - tx : tx,
                                 ty, part->width, sampler->mapping1d);
            if (color >= 0) row[x] = (int16_t)color;
        }
    }
}

static int HeaderSamplerPick(const HeaderSampler* sampler) {
    int opaque[HEADER_SEARCH_WIDTH / 2] = {0}, changes[HEADER_SEARCH_WIDTH / 2] = {0};
    int16_t prev[HEADER_SEARCH_WIDTH], row[HEADER_SEARCH_WIDTH];
    int best = 1 << 30, pick = 0, x, y;
    for (y = sampler->top; y < sampler->bottom && y < 32; y++) {
        HeaderSamplerRow(sampler, y, row);
        for (x = 0; x < HEADER_SEARCH_WIDTH; x += 2) {
            opaque[x / 2] += (row[x] >= 0) + (row[x + 1] >= 0);
            if (y > sampler->top)
                changes[x / 2] += (row[x] != prev[x]) + (row[x + 1] != prev[x + 1]);
        }
        memcpy(prev, row, sizeof prev);
    }
    for (x = 0; x < HEADER_SEARCH_WIDTH; x += 2) {
        int score = changes[x / 2] - 64 * opaque[x / 2];
        if (opaque[x / 2] > 0 && score < best) {
            best = score;
            pick = x;
        }
    }
    return pick;
}

/* A repeatable piece of an asset, independent of its animated screen
   position: columns col0 and col0 + 1 from its left end. */
static uint32_t MenuSpritePixel(const uint16_t* frame, const ObjTiles* tiles,
                                const ObjPalette* palette, int y, int phase, int col0) {
    int col = MenuSpriteColor(frame, tiles, palette, y, col0 + (phase & 1), NULL, NULL);
    if (col < 0) return 0;
    if (IO16(0x50) & 0x10) {
        int effect = (IO16(0x50) >> 6) & 3, evy = IO16(0x54) & 31;
        if (evy > 16) evy = 16;
        if (effect == 2) col = Brighten(col, evy);
        if (effect == 3) col = Darken(col, evy);
    }
    return sColorLut[col];
}

/* The header's band: the pair of columns near its left end with the fewest
   colour changes top to bottom, so a title that starts at the very edge
   (US "WORLD CARDS") does not lend a letter stroke to the band. Its colours
   are kept: outside Europe the title is redrawn on a BG once it has slid in
   and its sprite palette is released, while the band must stay. */
static int sHeaderBand[2][32];

static const void* sHeaderKey[3];

/* KHCOM_PPU_HEADER_GONE_PARALLEL: the source of an already picked header was
   cleared, so HeaderPick is -1 for the whole frame and needs no writes. */
static int HeaderGone(void) {
    const char* enabled;
    PORT_ENV_ONCE(enabled, PortTunedEnv, "KHCOM_PPU_HEADER_GONE_PARALLEL");
    return enabled && !sMenuHeaderFrame && sHeaderKey[0];
}

static int HeaderPick(void) {
    const void** key = sHeaderKey;
    static int pick, valid;
    static uint32_t stamp;

    if (HeaderGone())
        return -1;
    /* once a frame: the asset's tiles and palette arrive after it is first drawn */
    if (stamp != PortFrameCount() || key[0] != sMenuHeaderFrame || key[1] != sMenuHeaderTiles ||
        key[2] != sMenuHeaderPalette) {
        int top = 32767, bottom = -32767, best = 1 << 30, k, j, yy;
        const char* fastHeader;
        HeaderSampler sampler;
        int prepared;
        PORT_ENV_ONCE(fastHeader, getenv, "KHCOM_FAST_MENU_HEADER_PICK");
        stamp = PortFrameCount();
        prepared = fastHeader && HeaderSamplerInit(&sampler, sMenuHeaderFrame, sMenuHeaderTiles, sMenuHeaderPalette);
        if (fastHeader && !prepared)
            return sMenuHeaderFrame && key[0] == sMenuHeaderFrame && valid ? pick : -1;
        if (prepared) { top = sampler.top; bottom = sampler.bottom; }
        else if (MenuSpriteColor(sMenuHeaderFrame, sMenuHeaderTiles, sMenuHeaderPalette, 0, 0, &top, &bottom) == -2)
            return sMenuHeaderFrame && key[0] == sMenuHeaderFrame && valid ? pick : -1;
        valid = 0;
        pick = 0;
        /* most opaque first (the band, not its transparent ends or the
           arrow), then fewest changes (no lettering) */
        if (prepared) {
            pick = HeaderSamplerPick(&sampler);
        } else {
            for (k = 0; k < HEADER_SEARCH_WIDTH; k += 2) {
                int changes = 0, opaque = 0, score;
                for (j = 0; j < 2; j++) {
                    int prev = -3;
                    for (yy = top; yy < bottom && yy < 32; yy++) {
                        int c = MenuSpriteColor(sMenuHeaderFrame, sMenuHeaderTiles, sMenuHeaderPalette, yy, k + j, NULL, NULL);
                        if (c >= 0) opaque++;
                        if (yy > top && c != prev) changes++;
                        prev = c;
                    }
                }
                score = changes - opaque * 64;
                if (opaque > 0 && score < best) {
                    best = score;
                    pick = k;
                }
            }
        }
        for (j = 0; j < 2; j++)
            for (yy = 0; yy < 32; yy++)
                sHeaderBand[j][yy] = prepared ? HeaderSamplerColor(&sampler, yy, pick + j) :
                    MenuSpriteColor(sMenuHeaderFrame, sMenuHeaderTiles, sMenuHeaderPalette, yy, pick + j, NULL, NULL);
        key[0] = sMenuHeaderFrame; key[1] = sMenuHeaderTiles; key[2] = sMenuHeaderPalette;
        valid = 1;
    }
    return valid || key[0] == sMenuHeaderFrame ? pick : -1;
}

static int HeaderBandColor(int y, int phase) {
    if (HeaderPick() < 0 || y < 0 || y >= 32)
        return -1;
    return sHeaderBand[phase & 1][y];
}

static uint32_t HeaderPixelRaw(int y, int phase);

/* Is the header on the picture now? Its band must be in the picture's left
   column: while a menu is still coming in (before its title has appeared)
   the margin must not show the band. Checked once a frame, on GBA-size
   pictures only. */
static int HeaderOnScreen(void) {
    static uint32_t checked = ~0u;
    static int shown;
    int yy, opaque = 0, match = 0;
    if (gPortScreen.wide)
        return 1;
    if (checked == PortFrameCount())
        return shown;
    checked = PortFrameCount();
    for (yy = 0; yy < 16 && gPortScreen.originY + yy < gPortScreen.height; yy++) {
        uint32_t a = HeaderPixelRaw(yy, 0) & 0xFFFFFF, b = HeaderPixelRaw(yy, 1) & 0xFFFFFF;
        uint32_t px = gPortFrame[(gPortScreen.originY + yy) * gPortScreen.width + gPortScreen.originX] & 0xFFFFFF;
        if (!a && !b)
            continue;
        opaque++;
        match += px == a || px == b;
    }
    shown = opaque > 0 && match * 2 >= opaque;
    return shown;
}

/* Where the header sprite was drawn (DrawMenuHeader), so its extension in
   the margin travels with it: the margin shows the sprite's own pixels
   where it reaches past the picture's edge, and the band only to its left,
   as if the screen had always been that wide. */
void PortMenuHeaderAt(int x) {
    sMenuPend.headerX = x;
    sMenuPend.headerDrawn = 1;
}

static int HeaderLeft(void) {
    const uint16_t* p = sMenuHeaderFrame;
    int n, i, left = 32767;
    if (!p) return 0;
    n = *p++;
    if (n <= 0 || n > 128) return 0;
    for (i = 0; i < n; i++) {
        int x = p[i * 3 + 1] & 511;
        if (x >= 256) x -= 512;
        if (x < left) left = x;
    }
    return left;
}

static int HeaderWidth(void) {
    const uint16_t* p = sMenuHeaderFrame;
    int n, i, left = HeaderLeft(), right = left;
    if (!p) return 0;
    n = *p++;
    if (n <= 0 || n > 128) return 0;
    for (i = 0; i < n; i++) {
        int x = p[i * 3 + 1] & 511, shape = p[i * 3] >> 14;
        int edge;
        if (shape >= 3) continue;
        if (x >= 256) x -= 512;
        edge = x + sObjSize[shape][p[i * 3 + 1] >> 14][0];
        if (edge > right) right = edge;
    }
    return right - left;
}

static uint32_t HeaderPixelRaw(int y, int phase) {
    int col;
    if (!sMenuHeaderFrame)
        return 0;
    col = HeaderBandColor(y, phase);
    if (col < 0) return 0;
    if (IO16(0x50) & 0x10) {
        int effect = (IO16(0x50) >> 6) & 3, evy = IO16(0x54) & 31;
        if (evy > 16) evy = 16;
        if (effect == 2) col = Brighten(col, evy);
        if (effect == 3) col = Darken(col, evy);
    }
    return sColorLut[col];
}

void PortMenuBandSource(int band, int y, void* frame, void* tiles, void* palette) {
    if ((unsigned)band >= 2) return;
    sMenuPend.bands[band].frame = frame;
    sMenuPend.bands[band].tiles = tiles;
    sMenuPend.bands[band].palette = palette;
    sMenuPend.bands[band].y = y;
}

static uint32_t MenuTabPixelRaw(int y, int phase, int side) {
    int i = side > 0, bg = sMenuTabBg[i], x, yy, ci, col;
    uint16_t cnt, entry;
    uint32_t map, chr, address;
    if (sMenuTabFrame && side < 0)
        return MenuSpritePixel(sMenuTabFrame, sMenuTabTiles, sMenuTabPalette, y - 16, 0, 0);
    if (bg < 0 || y < 16 || y >= 32 || (IO16(0) & 0x80)) return 0;
    cnt = IO16(8 + bg * 2);
    map = ((cnt >> 8) & 31) * 2048; chr = ((cnt >> 2) & 3) * 16384;
    /* Read the clean end of the authored tab tile, ignoring animated scroll
       and all foreground OAM. It remains the same piece when the hand moves. */
    x = sMenuTabX[i]; yy = sMenuTabY[i] + y - 16;
    entry = ((const uint16_t*)VRAM8)[(map + ((yy >> 3) * 32 + (x >> 3)) * 2) / 2];
    x &= 7; yy &= 7;
    if (entry & 0x400) x = 7 - x;
    if (entry & 0x800) yy = 7 - yy;
    address = chr + (entry & 1023) * ((cnt & 0x80) ? 64 : 32);
    if (cnt & 0x80) {
        ci = VRAM8[address + yy * 8 + x];
        col = ci;
    } else {
        int packed = VRAM8[address + yy * 4 + x / 2];
        ci = (x & 1) ? packed >> 4 : packed & 15;
        col = (entry >> 12) * 16 + ci;
    }
    if (!ci) return 0;
    col = PLTT16[col] & 0x7FFF;
    if (IO16(0x50) & (1 << bg)) {
        int effect = (IO16(0x50) >> 6) & 3, evy = IO16(0x54) & 31;
        if (evy > 16) evy = 16;
        if (effect == 2) col = Brighten(col, evy);
        if (effect == 3) col = Darken(col, evy);
    }
    return sColorLut[col];
}

#include "port/menu_margin_snapshot.inc"

/* The backdrop colour (palette 0), as displayed. */
uint32_t PortPpuBackdrop(void) {
    return sColorLut[PLTT16[0] & 0x7FFF];
}

/* HD sprites on the HUD: where an HD part was queued (its cartridge pixels), and what the sprites in front of one
   draw there, which goes on a layer over the HD parts. */
static uint8_t* sHdCover;
static size_t sHdCoverSize;
static uint32_t* sHudOver;
static size_t sHudOverSize;
static int sHudOverUsed;

const uint32_t* PortPpuHudOver(void) {
    return sHudOverUsed ? sHudOver : NULL;
}

/* One frame of a sprite drawn by several OAM pieces that overlap (the room synthesis card: 32x32 at y -20 and 32x8 at
   y 11 share row 11) gave its HD picture twice there: a translucent picture showed a band (user, 27/10).
   Trim only full-width/full-height edge strips covered by an accepted part with the same placement and fade.
   Full containment and interior intersections keep their prior drawing/ownership behavior. */
static struct { int layer, id, ox, oy, x0, y0, x1, y1, alpha, dark, white, priority, clip0, clip1; } sHdPieces[64];
static int sHdPieceCount; /* emptied as each queueing pass starts (QueueMainHdParts, PortPpuRenderHud): a pause
                             redraws the same frame, and its pieces must not count as drawn already */

static int TrimHdPiece(int layer, int id, int ox, int oy, int alpha, int dark, int white, int priority, int clip0, int clip1,
                       int* px, int* py, int* pw, int* ph) {
    int k;
    for (k = 0; k < sHdPieceCount; k++) {
        const int x0 = sHdPieces[k].x0, y0 = sHdPieces[k].y0, x1 = sHdPieces[k].x1, y1 = sHdPieces[k].y1;
        if (sHdPieces[k].layer != layer || sHdPieces[k].id != id || sHdPieces[k].ox != ox || sHdPieces[k].oy != oy ||
            sHdPieces[k].alpha != alpha || sHdPieces[k].dark != dark || sHdPieces[k].white != white ||
            sHdPieces[k].priority != priority || sHdPieces[k].clip0 != clip0 || sHdPieces[k].clip1 != clip1)
            continue;
        if (x0 <= *px && x1 >= *px + *pw) {           /* covers the piece's whole width: trim its top or bottom */
            if (y0 <= *py && y1 > *py && y1 < *py + *ph) { *ph -= y1 - *py; *py = y1; }
            else if (y0 > *py && y0 < *py + *ph && y1 >= *py + *ph) *ph = y0 - *py;
        } else if (y0 <= *py && y1 >= *py + *ph) {    /* its whole height: trim a side */
            if (x0 <= *px && x1 > *px && x1 < *px + *pw) { *pw -= x1 - *px; *px = x1; }
            else if (x0 > *px && x0 < *px + *pw && x1 >= *px + *pw) *pw = x0 - *px;
        }
    }
    if (*pw <= 0 || *ph <= 0)
        return 0;
    return 1;
}

/* Do not claim coverage until bounds, transform, decode/upload and queue
   capacity have all accepted the replacement. A rejected part stays native. */
static void RememberHdPiece(int layer, int id, int ox, int oy, int alpha, int dark, int white, int priority, int clip0, int clip1,
                            int px, int py, int pw, int ph) {
    if (sHdPieceCount < (int)(sizeof(sHdPieces) / sizeof(sHdPieces[0]))) {
        sHdPieces[sHdPieceCount].layer = layer;
        sHdPieces[sHdPieceCount].id = id; sHdPieces[sHdPieceCount].ox = ox; sHdPieces[sHdPieceCount].oy = oy;
        sHdPieces[sHdPieceCount].x0 = px; sHdPieces[sHdPieceCount].y0 = py;
        sHdPieces[sHdPieceCount].x1 = px + pw; sHdPieces[sHdPieceCount].y1 = py + ph;
        sHdPieces[sHdPieceCount].alpha = alpha; sHdPieces[sHdPieceCount].dark = dark;
        sHdPieces[sHdPieceCount].white = white;
        sHdPieces[sHdPieceCount].priority = priority;
        sHdPieces[sHdPieceCount].clip0 = clip0; sHdPieces[sHdPieceCount].clip1 = clip1;
        sHdPieceCount++;
    }
}

/* Queue OAM slot i (shown at hx, hy on the HUD canvas, bounding box bw x bh) as an HD part. */
static int QueueHdPart(int layer, int i, int hx, int hy, int ow, int oh, int bw, int bh, int affine,
                       int16_t pa, int16_t pb, int16_t pc, int16_t pd, int alpha) {
    const OamHdPart* part = &sOamHd[i];
    float x[4], y[4];
    int dark = 0, white = 0;
    int px = part->x, py = part->y, pw = part->w, ph = part->h;
    int ox = hx - part->x, oy = hy - part->y;
    uintptr_t identity = (uintptr_t)part->tiles;
    uintptr_t synthesis = (uintptr_t)gSynthesisHdIdentities;
    /* Limit edge trimming to the independently tagged requirement pictures.
       Other cards intentionally keep their accepted drawing unchanged. */
    int remember = !affine && !(part->flags & 3) && identity >= synthesis &&
                   identity - synthesis < SYNTHESIS_HD_COUNT;
    int priority = (OamAttr(i, 2) >> 10) & 3;
    int clip0 = sOamTag[i].clipX0, clip1 = sOamTag[i].clipX1;
    /* the game fades by rewriting palettes (the title, menus): the HD picture follows its part's palette */
    if (part->palette && !((OamAttr(i, 0) >> 13) & 1))
        PortPaletteFade(part->palette + part->bank * 16, PLTT16 + 256 + (OamAttr(i, 2) >> 12) * 16, 16, &dark, &white);
    if (part->w != ow || part->h != oh)
        return 0;
    if (affine) {
        /* the hardware maps a screen offset s from the box's centre to texture t = M s + (ow, oh) / 2 */
        float det = (float)pa * pd - (float)pb * pc, cx = hx + bw * 0.5f, cy = hy + bh * 0.5f;
        static const int kCorner[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
        int k;
        if (det == 0)
            return 0;
        for (k = 0; k < 4; k++) {
            float tx = (kCorner[k][0] - 0.5f) * ow, ty = (kCorner[k][1] - 0.5f) * oh;
            x[k] = cx + 256.0f * (pd * tx - pb * ty) / det;
            y[k] = cy + 256.0f * (-pc * tx + pa * ty) / det;
        }
    } else {
        float l, r, t, b;
        if (remember) {
            if (!TrimHdPiece(layer, part->id, ox, oy, alpha, dark, white, priority, clip0, clip1, &px, &py, &pw, &ph))
                return 1; /* wholly drawn by an earlier piece of this picture: nothing of the cartridge's shows either */
            hx += px - part->x;
            hy += py - part->y;
        }
        l = (float)hx; r = (float)(hx + pw); t = (float)hy; b = (float)(hy + ph);
        if (part->flags & 1) { float v = l; l = r; r = v; }
        if (part->flags & 2) { float v = t; t = b; b = v; }
        x[0] = l; y[0] = t; x[1] = r; y[1] = t; x[2] = r; y[2] = b; x[3] = l; y[3] = b;
    }
    {
        int queued = PortHdSpriteQueue(layer, part->id, x, y, px, py, pw, ph, alpha, dark, white);
        if (queued && remember)
            RememberHdPiece(layer, part->id, ox, oy, alpha, dark, white, priority, clip0, clip1, px, py, pw, ph);
        if (queued && layer == 1) PortHdSpriteHudOwner(i);
        return queued;
    }
}

/* HD parts on the game's picture (the title's logo): queued once a frame, before the lines are drawn, and left out
   of the lines (DrawObjs). Drawn over the finished picture, so a part is meant to be in front of everything. */

/* HD pictures the game shows with no OAM entry: a menu title its menu has moved to a BG copy once it slid in, its
   tiles released (PortHdStillSprite). Queued with the next picture and drawn over it whole, in the fade it was given. */
typedef struct StillHd {
    int id;
    int16_t x, y;
    uint8_t screen, dark, white;
} StillHd;
static StillHd sStillHd[4];
static int sStillHdCount;

void PortHdStillSprite(const void* tiles, const void* frame, int x, int y, int dark, int white) {
    int id = PortHdSpriteFind(tiles, frame), i;
    if (!id)
        return;
    for (i = 0; i < sStillHdCount && sStillHd[i].id != id; i++)
        ;
    if (i == sStillHdCount) {
        if (sStillHdCount == (int)(sizeof(sStillHd) / sizeof(sStillHd[0])))
            return;
        sStillHdCount++;
    }
    sStillHd[i].id = id;
    sStillHd[i].x = (int16_t)x;
    sStillHd[i].y = (int16_t)y;
    sStillHd[i].screen = sScreenDepth > 0;
    sStillHd[i].dark = (uint8_t)(dark < 0 ? 0 : dark > 255 ? 255 : dark);
    sStillHd[i].white = (uint8_t)(white < 0 ? 0 : white > 255 ? 255 : white);
}

static void QueueStillHdParts(void) {
    int i;
    for (i = 0; i < sStillHdCount; i++) {
        const StillHd* s = &sStillHd[i];
        int layer = SpriteOnScreen(s->screen) ? 2 : 0, x0, y0, w, h;
        float ox = layer == 2 ? (gPortOverlayW - GBA_SCREEN_W) / 2.0f : (float)gPortScreen.originX;
        float oy = layer == 2 ? 0.0f : (float)gPortScreen.originY, x[4], y[4];
        PortHdSpriteBox(s->id, &x0, &y0, &w, &h);
        x[0] = x[3] = ox + s->x + x0;
        x[1] = x[2] = x[0] + w;
        y[0] = y[1] = oy + s->y + y0;
        y[2] = y[3] = y[0] + h;
        PortHdSpriteQueue(layer, s->id, x, y, x0, y0, w, h, 255, s->dark, s->white);
    }
    sStillHdCount = 0;
}

/* The HD title (Sora's: sTitleArtFade) draws the poster (PortHdTitleArtReady) in place of its two illustrations, the
   intro's close-up on BG0 and the whole picture on BG1, and keeps the title's own timing: where the cartridge
   dissolves the close-up into the picture (BLDALPHA, 16 steps), the HD picture zooms out from the close-up's framing
   to its own in those same steps; the white and black fades (BLDY, the palette's fade) follow the game. */
/* a part drawn HD over the picture: the lines collect the occupancy (who is in front where) for MainHdOver, and the
   rows and margins they leave alone must not keep an old one (the title's strips came out black without HD text) */
static void MainHdAnyBegin(void) {
    if (!sMainHdAny && !sHudLayer && !sHdText) {
        memset(sOccBg, 4, (size_t)gPortScreen.width * gPortScreen.height);
        memset(sOccBgLayer, 4, (size_t)gPortScreen.width * gPortScreen.height);
        memset(sOccObj, 0xFF, (size_t)gPortScreen.width * gPortScreen.height * 2);
    }
    sMainHdAny = 1;
}

static void TitleArtQueue(void) {
    static const float kFinal[4] = { 112.5f, -4.0f, 168.0f, 0.0f }; /* left, top, height in GBA pixels */
    uint16_t dispcnt = IO16(0x00), bld = IO16(0x50);
    int intro = sTitleArtFadeBg0 && (dispcnt & 0x100), whole = (dispcnt & 0x200) != 0;
    int effect = (bld >> 6) & 3, dark = 0, white = 0, k;
    float aspect = 0.8289f, t, x0, y0, h, w, x[4], y[4], u0, v0, u1, v1;
    if (!sTitleArtFade || !gPortConfig.hdTitle || (dispcnt & 7) != 1 || (!intro && !whole) ||
        !PortHdTitleArtReady(&aspect))
        return;
    /* how far the dissolve is: BG1's share of the blend while both are up */
    t = !intro ? 1.0f : !whole ? 0.0f : effect == 1 ? PPU_MIN(16, (IO16(0x52) >> 8) & 31) / 16.0f : 0.0f;
    t = t * t * (3.0f - 2.0f * t);
    {
        /* the close-up: Sora's face (the poster's 55%, 22%) near where the cartridge's close-up has it, a little right so
           the credit keeps its white; 1.75 times as big */
        float ch = kFinal[2] * 1.75f, cw = ch * aspect;
        float cx = 214.0f - 0.55f * cw, cy = 40.0f - 0.22f * ch;
        h = ch + (kFinal[2] - ch) * t;
        x0 = cx + (kFinal[0] - cx) * t;
        y0 = cy + (kFinal[1] - cy) * t;
        w = h * aspect;
    }
    x0 += (float)gPortScreen.originX;
    y0 += (float)gPortScreen.originY;
    {
        /* cut to the picture (the original view's black bars stay black), the texture in proportion */
        float cx0 = PPU_MAX(x0, 0.0f), cx1 = PPU_MIN(x0 + w, (float)gPortScreen.width);
        float cy0 = PPU_MAX(y0, 0.0f), cy1 = PPU_MIN(y0 + h, (float)gPortScreen.height);
        if (cx1 <= cx0 || cy1 <= cy0)
            return;
        u0 = (cx0 - x0) / w; u1 = (cx1 - x0) / w;
        v0 = (cy0 - y0) / h; v1 = (cy1 - y0) / h;
        x[0] = x[3] = cx0; x[1] = x[2] = cx1;
        y[0] = y[1] = cy0; y[2] = y[3] = cy1;
    }
    if ((bld & 0x03) && effect == 2)
        white = PPU_MIN(16, IO16(0x54) & 31) * 255 / 16;
    else if ((bld & 0x03) && effect == 3)
        dark = PPU_MIN(16, IO16(0x54) & 31) * 255 / 16;
    {
        int pd = 0, pw = 0; /* the title fades its palette too (BG1's, which the close-up shares) */
        PortPaletteFade((const uint16_t*)gTitleSoraBgPalette, PLTT16 + (gBgPaletteBank[1] & 15) * 16,
                        256 - (gBgPaletteBank[1] & 15) * 16, &pd, &pw);
        dark = PPU_MAX(dark, pd);
        white = PPU_MAX(white, pw);
    }
    for (k = 0; k < 4; k++)
        if (!(x[k] > -4096.0f && x[k] < 8192.0f && y[k] > -4096.0f && y[k] < 8192.0f))
            return;
    PortHdTitleArtQueue(x, y, u0, v0, u1, v1, 255, dark, white);
    sTitleArtHd = (intro ? 1 : 0) | (whole ? 2 : 0);
    MainHdAnyBegin();
}

static int TitlePressStartTiles(const void* tiles) {
    extern const unsigned char gTitlePressStartTiles[];
    if (tiles == gTitlePressStartTiles) return 1;
#ifdef VERSION_EU
    extern const unsigned char gTitlePressStartFrenchTiles[], gTitlePressStartGermanTiles[];
    extern const unsigned char gTitlePressStartItalianTiles[], gTitlePressStartSpanishTiles[];
    return tiles == gTitlePressStartFrenchTiles || tiles == gTitlePressStartGermanTiles ||
           tiles == gTitlePressStartItalianTiles || tiles == gTitlePressStartSpanishTiles;
#else
    return 0;
#endif
}

/* The smooth bar is presented above the native picture. It may only take
   BG0 when every active word part has a usable queued replacement. A blink
   with no word parts keeps its existing HD gradient, rather than flickering. */
static int TitleBarWordsReady(void) {
    int i;
    for (i = 0; i < OamCount(); i++) {
        uint16_t a0;
        if (!TitlePressStartTiles(sOamHd[i].tiles)) continue;
        a0 = OamAttr(i, 0);
        if ((!(a0 & 0x100) && (a0 & 0x200)) || (a0 >> 14) == 3 || ((a0 >> 10) & 3) >= 2)
            continue; /* disabled/invalid or OBJ-window: no visible words */
        if (!sMainHdPart[i]) return 0;
    }
    return 1;
}

/* The HD sprites' blend weight, smoothed across the game's own steps: a fade the cartridge runs one 16th every few
   frames (the title menu's words: every 5, 12 steps a second) moves its HD pictures a little every frame instead,
   reaching each step as the next one comes. Only a single 16th at a steady pace is smoothed; anything else (a jump,
   a pause) shows at once. In 255ths. */
static int SmoothedHdAlpha(int eva) {
    static int last = -1, from, period = 1;
    static uint32_t changed;
    uint32_t now = PortFrameCount();
    int since;
    if (eva > 16) eva = 16;
    if (eva != last) {
        int gap = (int)(now - changed);
        period = last >= 0 && (eva - last == 1 || last - eva == 1) && gap >= 2 && gap <= 8 ? gap : 1;
        from = last < 0 ? eva : last;
        last = eva;
        changed = now;
    }
    since = (int)(now - changed) + 1;
    if (since >= period)
        return eva * 255 / 16;
    return (from * 255 * (period - since) + eva * 255 * since) / (16 * period);
}

static void QueueMainHdParts(void) {
    for (int k = 0; k < sHdPieceCount; k++) /* this pass's pieces start anew (TrimHdPiece) */
        if (sHdPieces[k].layer != 1) sHdPieces[k--] = sHdPieces[--sHdPieceCount];
    uint16_t bldcnt = IO16(0x50);
    int i, eva = IO16(0x52) & 31, smoothAlpha = SmoothedHdAlpha(eva);
    PortHdSpritesBegin(0);
    PortHdSpritesBegin(2);
    memset(sMainHdPart, 0, sizeof(sMainHdPart));
    memset(sMainHdScreen, 0, sizeof(sMainHdScreen));
    sMainHdAny = sScreenHdAny = 0;
    WorldBlendPrepare();
    sTitleLogoBgHd = 0;
    sTitleArtHd = 0;
    TitleArtQueue();
    sTitleBarHd = sTitleBands && gPortConfig.hdTitle && !sEnvTitleBandsOff;
    if (sTitleLogoBg && (IO16(0x00) & 0x400) && ((IO16(0x00) & 7) == 1 || (IO16(0x00) & 7) == 2)) {
        /* BG2 maps screen (sx, sy) to texture ((X + pa sx + pb sy) / 256, (Y + pc sx + pd sy) / 256): the
           texture's corners go back through the inverse to the canvas */
        int id = PortHdSpriteFind(gTitleLogoBgTiles, NULL);
        int16_t pa = (int16_t)IO16(0x20), pb = (int16_t)IO16(0x22), pc = (int16_t)IO16(0x24), pd = (int16_t)IO16(0x26);
        float det = (float)pa * pd - (float)pb * pc;
        if (id && det != 0) {
            static const int kCorner[4][2] = { { 0, 0 }, { 256, 0 }, { 256, 256 }, { 0, 256 } };
            /* a screen-layer BG (the intro) is drawn on the screen layer's canvas: the GBA's lines, centred */
            int screen = sOverlay && sScreenBg[2];
            float ox = screen ? (gPortOverlayW - GBA_SCREEN_W) / 2.0f : (float)gPortScreen.originX;
            float oy = screen ? 0.0f : (float)gPortScreen.originY;
            uint16_t bld = IO16(0x50);
            int effect = (bld >> 6) & 3, k, alpha = 255, dark = 0, white = 0;
            float x[4], y[4];
            for (k = 0; k < 4; k++) {
                float u = kCorner[k][0] * 256.0f - sAffX[0], v = kCorner[k][1] * 256.0f - sAffY[0];
                x[k] = (pd * u - pb * v) / det + ox;
                y[k] = (-pc * u + pa * v) / det + oy;
            }
            if (effect == 1 && (bld & 0x04))
                alpha = ((IO16(0x52) & 31) > 16 ? 16 : (IO16(0x52) & 31)) * 255 / 16;
            else if (effect == 1 && (bld & 0x400))
                alpha = (((IO16(0x52) >> 8) & 31) > 16 ? 16 : ((IO16(0x52) >> 8) & 31)) * 255 / 16;
            else if ((bld & 0x04) && effect == 2)
                white = ((IO16(0x54) & 31) > 16 ? 16 : (IO16(0x54) & 31)) * 255 / 16;
            else if ((bld & 0x04) && effect == 3)
                dark = ((IO16(0x54) & 31) > 16 ? 16 : (IO16(0x54) & 31)) * 255 / 16;
            {
                int pd2 = 0, pw2 = 0; /* the title fades its palette too */
                PortPaletteFade((const uint16_t*)gTitleLogoBgPalette, PLTT16 + (gBgPaletteBank[2] & 15) * 16, 80, &pd2, &pw2);
                if (pd2 > dark) dark = pd2;
                if (pw2 > white) white = pw2;
            }
            sTitleLogoBgHd = PortHdSpriteQueue(screen ? 2 : 0, id, x, y, 0, 0, 256, 256, alpha, dark, white);
        }
    }
    QueueStillHdParts();
    if (!(IO16(0x00) & 0x1000))
        return;
    for (i = OamCount() - 1; i >= 0; i--) {
        uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1);
        int affine = (a0 >> 8) & 1, dbl = (a0 >> 9) & 1, mode = (a0 >> 10) & 3;
        int shape = (a0 >> 14) & 3, size = (a1 >> 14) & 3, ow, oh, bw, bh, ox, oy, alpha = 255;
        int16_t pa = 0x100, pb = 0, pc = 0, pd = 0x100;
        if (!sOamHd[i].id || (sHudCanvasFallback && sOamTag[i].hud) || (!affine && dbl) || shape == 3 || mode >= 2 || (sHudLayer && sOamTag[i].hud) ||
            (((a0 >> 12) & 1) && (IO16(0x4C) & 0xFF00)))
            continue; /* a sprite under a real mosaic (size > 1) keeps the cartridge's pixels */
        if (WorldBlendWanted() && PortHdSpriteGroup(sOamHd[i].id) == 4 &&
            (!sWorldBlendActive || SpriteOnScreen(sOamTag[i].screen) != sWorldBlendScreen))
            continue; /* Scratch/LCD unavailable: retain the complete native light and illustration. */
        ow = sObjSize[shape][size][0];
        oh = sObjSize[shape][size][1];
        bw = ow << (affine && dbl);
        bh = oh << (affine && dbl);
        oy = a0 & 0xFF;
        ox = a1 & 0x1FF;
        if ((sOamExt[i].x & 0x1FF) == ox && (sOamExt[i].y & 0xFF) == oy) {
            ox = sOamExt[i].x;
            oy = sOamExt[i].y;
        } else {
            if (oy >= sBottom)
                oy -= 256;
            if (ox >= sRight)
                ox -= 512;
        }
        if (affine) {
            const uint16_t* p = OAM16 + ((a1 >> 9) & 31) * 16;
            pa = (int16_t)p[3];
            pb = (int16_t)p[7];
            pc = (int16_t)p[11];
            pd = (int16_t)p[15];
        }
        /* a semi-transparent sprite blends with the first target's weight */
        if (mode == 1 || (((bldcnt >> 6) & 3) == 1 && (bldcnt & 0x10)))
            alpha = smoothAlpha;
        if (SpriteOnScreen(sOamTag[i].screen)) {
            /* a menu's sprite: on the screen layer, the GBA's lines centred in its width */
            int sx = ox + (gPortOverlayW - GBA_SCREEN_W) / 2;
            sMainHdPart[i] = (uint8_t)QueueHdPart(2, i, sx, oy, ow, oh, bw, bh, affine, pa, pb, pc, pd, alpha);
            if (sMainHdPart[i]) {
                sMainHdScreen[i] = 1;
                sMainHdBox[i][0] = (int16_t)sx;
                sMainHdBox[i][1] = (int16_t)oy;
                sMainHdBox[i][2] = (int16_t)bw;
                sMainHdBox[i][3] = (int16_t)bh;
                sScreenHdAny = 1;
                if (sWorldBlendActive && sWorldBlendScreen && PortHdSpriteGroup(sOamHd[i].id) == 4) {
                    int x0 = PPU_MAX(0, sx), x1 = PPU_MIN(gPortOverlayW, sx + bw);
                    int y0 = PPU_MAX(0, oy), y1 = PPU_MIN(GBA_SCREEN_H, oy + bh);
                    if (x1 > x0)
                        for (int y = y0; y < y1; y++)
                            memset(sWorldBlendMask + y * gPortOverlayW + x0, 1, x1 - x0);
                }
            }
            continue;
        }
        sMainHdPart[i] = (uint8_t)QueueHdPart(0, i, ox + gPortScreen.originX, oy + gPortScreen.originY, ow, oh, bw, bh,
                                              affine, pa, pb, pc, pd, alpha);
        if (sMainHdPart[i]) {
            sMainHdBox[i][0] = (int16_t)(ox + gPortScreen.originX);
            sMainHdBox[i][1] = (int16_t)(oy + gPortScreen.originY);
            sMainHdBox[i][2] = (int16_t)bw;
            sMainHdBox[i][3] = (int16_t)bh;
            if (sWorldBlendActive && !sWorldBlendScreen && PortHdSpriteGroup(sOamHd[i].id) == 4) {
                int x0 = PPU_MAX(0, sMainHdBox[i][0]), x1 = PPU_MIN(sWorldBlendW, sMainHdBox[i][0] + bw);
                int y0 = PPU_MAX(0, sMainHdBox[i][1]), y1 = PPU_MIN(sWorldBlendH, sMainHdBox[i][1] + bh);
                if (x1 > x0)
                    for (int y = y0; y < y1; y++) memset(sWorldBlendMask + y * sWorldBlendW + x0, 1, x1 - x0);
            }
            MainHdAnyBegin();
        }
    }
    if (sTitleBarHd && !TitleBarWordsReady()) sTitleBarHd = 0;
}

/* What the cartridge draws in front of an HD part of the game's picture (a dialogue over a card, the cursor's
   glove over a room card), or where a window hides the sprites: those pixels of the finished picture go on a
   layer over the HD parts, so the HD picture stays behind them as the cartridge's sprite did. */
static uint32_t* sMainOver;
static size_t sMainOverSize;
static int sMainOverUsed;
static uint32_t sScreenOver[PORT_MAX_W * GBA_SCREEN_H];
static int sScreenOverUsed;

const uint32_t* PortPpuMainOver(void) {
    return sMainOverUsed ? sMainOver : NULL;
}

/* The same for the screen layer's HD parts (menus), gPortOverlayW x 160. */
const uint32_t* PortPpuScreenOver(void) {
    return sScreenOverUsed ? sScreenOver : NULL;
}

/* One layer's parts: where the cartridge has something in front, its final pixel goes on `over`. */
static int SmallCardCornerAt(int i, int x, int y) {
    const OamHdPart* part = &sOamHd[i];
    uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1);
    int sx = x - sMainHdBox[i][0], sy = y - sMainHdBox[i][1], tx, ty;
    if (a0 & 0x100) {
        const uint16_t* p = OAM16 + ((a1 >> 9) & 31) * 16;
        int cx = sx - sMainHdBox[i][2] / 2, cy = sy - sMainHdBox[i][3] / 2;
        tx = (((int16_t)p[3] * cx + (int16_t)p[7] * cy) >> 8) + part->w / 2;
        ty = (((int16_t)p[11] * cx + (int16_t)p[15] * cy) >> 8) + part->h / 2;
    } else {
        tx = (a1 & 0x1000) ? part->w - 1 - sx : sx;
        ty = (a1 & 0x2000) ? part->h - 1 - sy : sy;
    }
    return tx >= 0 && ty >= 0 && tx < part->w && ty < part->h &&
           SmallCardNativeCorner(i, tx, ty);
}

static void HdOverLayer(int screen, int w, int h, const uint8_t* occBg, const uint16_t* occObj, const uint32_t* picture,
                        uint32_t* over, int* used, int skipWorld) {
    int i;
    for (i = 0; i < OamCount(); i++) {
        int prio = (OamAttr(i, 2) >> 10) & 3, x0, y0, x1, y1, x, y;
        if (!sMainHdPart[i] || sMainHdScreen[i] != screen ||
            (skipWorld && PortHdSpriteGroup(sOamHd[i].id) == 4))
            continue;
        x0 = sMainHdBox[i][0] < 0 ? 0 : sMainHdBox[i][0];
        y0 = sMainHdBox[i][1] < 0 ? 0 : sMainHdBox[i][1];
        x1 = sMainHdBox[i][0] + sMainHdBox[i][2] > w ? w : sMainHdBox[i][0] + sMainHdBox[i][2];
        y1 = sMainHdBox[i][1] + sMainHdBox[i][3] > h ? h : sMainHdBox[i][1] + sMainHdBox[i][3];
        for (y = y0; y < y1; y++)
            for (x = x0; x < x1; x++) {
                int k = y * w + x;
                uint16_t obj = occObj[k];
                /* 0 / 0: a window hides the sprites here; a BG of a higher priority; a sprite before this one (not
                   one that keeps its cartridge pixels under its own HD part: that part is drawn over this one anyway,
                   and copying its pixels put the small card above's bottom over the cards below, 23/10) */
                if ((obj == prio * PORT_OAM_CAPACITY + i && SmallCardCornerAt(i, x, y)) ||
                    (occBg[k] == 0 && obj == 0) ||
                    (occBg[k] < prio && !(sWorldBlendActive && screen == sWorldBlendScreen && sWorldBlendAdd[k])) ||
                    (obj != 0xFFFFu && obj < prio * PORT_OAM_CAPACITY + i &&
                     !(sMainHdPart[obj & PORT_OAM_SLOT_MASK] && PortHdSpriteKeepsCartridge(sOamHd[obj & PORT_OAM_SLOT_MASK].id)))) {
                    if (!*used) {
                        memset(over, 0, (size_t)w * h * 4);
                        *used = 1;
                    }
                    over[k] = picture[k] | (screen ? 0 : 0xFF000000u);
                }
            }
    }
}

const uint32_t* PortPpuScreenNativeWorld(void) {
    if (!WorldBlendCanvasValid(1)) return NULL;
    /* World images now remain native; only other HD parts need their normal
     * foreground restored. Do not put the blue-back light above this canvas. */
    sScreenOverUsed = 0;
    HdOverLayer(1, gPortOverlayW, GBA_SCREEN_H, sScreenOccBg, sScreenOccObj,
                sWorldBlendNative, sScreenOver, &sScreenOverUsed, 1);
    return sWorldBlendNative;
}

const uint32_t* PortPpuMainNativeWorld(void) {
    if (!WorldBlendCanvasValid(0)) return NULL;
    sMainOverUsed = 0;
    if (sMainOver && sMainOverSize >= (size_t)gPortScreen.width * gPortScreen.height)
        HdOverLayer(0, gPortScreen.width, gPortScreen.height, sOccBg, sOccObj,
                    sWorldBlendNative, sMainOver, &sMainOverUsed, 1);
    return sWorldBlendNative;
}

/* What the port draws on its copy of the picture (the title's SELECT hint, port_ui.c) stays over the HD
   illustration: every pixel it changed goes to the layer drawn over the HD parts (port_main.c, after PortUiDraw). */
void PortPpuOverKeepDrawn(const uint32_t* composite) {
    enum { ROWS_APART = 8 }; /* farther apart than this, two signs and not one: the picture between them stays */
    int w = gPortScreen.width, h = gPortScreen.height, x, y, row, x0 = w, y0 = 0, x1 = -1, y1 = 0;
    if (!sTitleArtHd || !composite || composite == gPortFrame || !sMainOver || (size_t)w * h > sMainOverSize)
        return;
    for (y = 0; y <= h; y++) {
        int first = w, last = -1;
        for (x = 0; y < h && x < w; x++)
            if (composite[y * w + x] != gPortFrame[y * w + x]) {
                first = PPU_MIN(first, x);
                last = x;
            }
        if (x1 >= 0 && (y == h || (last >= 0 && y - y1 > ROWS_APART))) {
            if (!sMainOverUsed) {
                memset(sMainOver, 0, (size_t)w * h * 4);
                sMainOverUsed = 1;
            }
            /* a sign's whole box, its white inside too (the same white as the title's, so unchanged pixel by pixel) */
            for (row = y0; row <= y1; row++)
                for (x = x0; x <= x1; x++)
                    sMainOver[row * w + x] = composite[row * w + x] | 0xFF000000u;
            x0 = w;
            x1 = -1;
        }
        if (last < 0)
            continue;
        if (x1 < 0)
            y0 = y;
        y1 = y;
        x0 = PPU_MIN(x0, first);
        x1 = PPU_MAX(x1, last);
    }
}

static void MainHdOver(void) {
    int w = gPortScreen.width, h = gPortScreen.height;
    sMainOverUsed = sScreenOverUsed = 0;
    if (sScreenHdAny)
        HdOverLayer(1, gPortOverlayW, GBA_SCREEN_H, sScreenOccBg, sScreenOccObj, gPortOverlay, sScreenOver,
                    &sScreenOverUsed, 0);
    if (!sMainHdAny)
        return;
    if ((size_t)w * h > sMainOverSize) {
        uint32_t* over = realloc(sMainOver, (size_t)w * h * 4);
        if (!over)
            return;
        sMainOver = over;
        sMainOverSize = (size_t)w * h;
    }
    HdOverLayer(0, w, h, sOccBg, sOccObj, gPortFrame, sMainOver, &sMainOverUsed, 0);
    if (sTitleArtHd) {
        /* the HD illustration is the title's bottom layer: whatever the game draws (the press-start bar on BG0, the
           sprites) goes back over it */
        int k;
        for (k = 0; k < w * h; k++)
            if (sOccBg[k] < 4 || sOccObj[k] != 0xFFFFu) {
                if (!sMainOverUsed) {
                    memset(sMainOver, 0, (size_t)w * h * 4);
                    sMainOverUsed = 1;
                }
                sMainOver[k] = gPortFrame[k] | 0xFF000000u;
            }
    }
}

extern const unsigned char gReloadCardGreenTiles[], gRiCardF0RedTiles[];
extern const unsigned char gCardPremiumValueDigitTiles[], gCardModifiedValueDigitTiles[];

/* Imported digit art owns its full color treatment. If it is missing, retain
   the cartridge's multicolor glyph instead of flattening it to one font tint. */
static int HudDigitKeepsPalette(const void* tiles) {
    return tiles == gCardPremiumValueDigitTiles || tiles == gCardModifiedValueDigitTiles;
}
const uint8_t* PortHdSpriteDarkCells(int id, int* x0, int* y0, int* w, int* h);

void PortPpuRenderHud(uint32_t* buf) {
    for (int k = 0; k < sHdPieceCount; k++) /* the HUD pass's pieces start anew (TrimHdPiece) */
        if (sHdPieces[k].layer == 1) sHdPieces[k--] = sHdPieces[--sHdPieceCount];
    const uint8_t* reloadMask; /* the reload card's HD back, this frame: its dark cells and where they lie */
    int reloadBox[4], reloadAt[2];
    uint16_t dispcnt = IO16(0x00);
    uint16_t bldcnt = IO16(0x50);
    int effect = (bldcnt >> 6) & 3, evy = IO16(0x54) & 31;
    int mapping1d = (dispcnt >> 6) & 1;
    int w = gPortHudW, h = gPortHudH;
    int i, seeThrough = 0, frontSolid[4];

    sEnemyHudRect[0] = w; sEnemyHudRect[1] = h;
    PortHdHudSpriteBegin();
    PortHdSpritesBegin(1);
    sHudOverUsed = 0;
    if (gPortConfig.hdCards && (size_t)w * h > sHdCoverSize) {
        uint8_t* cover = realloc(sHdCover, (size_t)w * h);
        uint32_t* over = realloc(sHudOver, (size_t)w * h * 4);
        if (cover) { sHdCover = cover; sHdCoverSize = (size_t)w * h; }
        if (over) { sHudOver = over; sHudOverSize = (size_t)w * h; }
    }
    if (sHdCover && (size_t)w * h <= sHdCoverSize)
        memset(sHdCover, 0, (size_t)w * h);
    sEnemyHudRect[2] = sEnemyHudRect[3] = -1;
    sEnemyLabelRect[0] = w; sEnemyLabelRect[1] = h;
    sEnemyLabelRect[2] = sEnemyLabelRect[3] = -1;
    sEnemyLabelColor = 0;
    sEnemyBarRect[0] = w; sEnemyBarRect[1] = h;
    sPlayerBarRect[0] = w; sPlayerBarRect[1] = h;
    sPlayerFullHp = 0;
    sPlayerFrameRect[0] = w; sPlayerFrameRect[1] = h;
    sPlayerFrameRect[2] = sPlayerFrameRect[3] = -1;
    sPlayerBarRect[2] = sPlayerBarRect[3] = -1;
    memset(sPlayerBarRows, 0, sizeof(sPlayerBarRows));
    if (gPortConfig.hdHud && (size_t)w * 32 > sPlayerBarMaskSize) {
        uint8_t* mask = realloc(sPlayerBarMask, (size_t)w * 32);
        if (mask) { sPlayerBarMask = mask; sPlayerBarMaskSize = (size_t)w * 32; }
    }
    if (sPlayerBarMask && (size_t)w * 32 <= sPlayerBarMaskSize)
        memset(sPlayerBarMask, 0, (size_t)w * 32);
    sEnemyBarRect[2] = sEnemyBarRect[3] = -1;
    memset(sEnemyBarRows, 0, sizeof(sEnemyBarRows));
    sHudDigitCount = 0;
    if ((gPortConfig.hdHud || gPortConfig.hdCards) && (size_t)w * h > sHudDigitOwnerSize) {
        uint16_t* owners = realloc(sHudDigitOwners, (size_t)w * h * sizeof(*owners));
        if (owners) { sHudDigitOwners = owners; sHudDigitOwnerSize = (size_t)w * h; }
    }
    if (sHudDigitOwners && (size_t)w * h <= sHudDigitOwnerSize)
        memset(sHudDigitOwners, 0, (size_t)w * h * sizeof(*sHudDigitOwners));
    if (gPortConfig.hdHud && (size_t)w * h > sEnemyBarMaskSize) {
        uint8_t* mask = realloc(sEnemyBarMask, (size_t)w * h);
        if (mask) { sEnemyBarMask = mask; sEnemyBarMaskSize = (size_t)w * h; }
    }
    if (sEnemyBarMask && (size_t)w * h <= sEnemyBarMaskSize)
        memset(sEnemyBarMask, 0, (size_t)w * h);
    memset(buf, 0, (size_t)w * h * 4);
    if (!sHudLayer || (dispcnt & 0x80) || !(dispcnt & 0x1000))
        return;
    if (evy > 16)
        evy = 16;
    {
        /* backgrounds in front that the GBA blends over the sprites (alpha, they first target, the sprites second:
           Simba's roar puts one over the whole screen) do not hide a HUD sprite: it shows through them there too */
        int bg, p;
        seeThrough = 0;
        if (effect == 1 && (bldcnt & 0x1000))
            for (bg = 0; bg < 4; bg++)
                if (bldcnt & (1 << bg))
                    seeThrough |= 1 << bg;
        for (p = 0; p < 4; p++) {
            frontSolid[p] = 0;
            for (bg = 0; bg < 4; bg++)
                if ((dispcnt & (0x100 << bg)) && (IO16(0x08 + bg * 2) & 3) < p && !(seeThrough & (1 << bg)))
                    frontSolid[p] = 1;
        }
    }

    reloadMask = NULL;
    for (i = OamCount() - 1; i >= 0; i--) {
        uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1), a2 = OamAttr(i, 2);
        int affine = (a0 >> 8) & 1, dbl = (a0 >> 9) & 1, mode = (a0 >> 10) & 3;
        int shape = (a0 >> 14) & 3, size = (a1 >> 14) & 3;
        int ow, oh, bw, bh, ox, oy, xg, yg, hx, hy, sx, sy;
        int16_t pa = 0x100, pb = 0, pc = 0, pd = 0x100;
        const SpriteTag* tag = &sOamTag[i];
        PortHudDigit* digit = NULL;
        uint32_t* rawHud = NULL;
        int hdSprite = 0, hdPart = 0;

        if (!tag->hud || (!affine && dbl) || shape == 3 || mode >= 2 ||
            (HdTextGlyph(i) && tag->style != 2))
            continue;
        ow = sObjSize[shape][size][0];
        oh = sObjSize[shape][size][1];
        if (gPortConfig.hdHud && sHudDigitOwners && (size_t)w * h <= sHudDigitOwnerSize &&
            !HudDigitKeepsPalette(sOamHd[i].tiles) &&
            tag->digit && tag->digit <= 10 && sHudDigitCount < PORT_OAM_CAPACITY) {
            if (!sHudDigits) sHudDigits = calloc(PORT_OAM_CAPACITY, sizeof(*sHudDigits));
            if (sHudDigits) {
                digit = &sHudDigits[sHudDigitCount];
                digit->x = w; digit->y = h; digit->w = digit->h = -1;
                digit->code = '0' + tag->digit - 1;
                digit->slot = i;
                digit->color = 0;
            }
        }
        {
            uint32_t* reference = PortHdHudExportBuffer();
            rawHud = reference;
            if (reference) {
                int xx, yy;
                for (yy = 0; yy < oh; yy++) for (xx = 0; xx < ow; xx++) {
                    int c = ObjColor(a0, a2, xx, yy, ow, mapping1d);
                    reference[yy * ow + xx] = c < 0 ? 0 : sColorLut[c];
                }
                PortHdHudExportSprite(ow, oh, tag->hdHudPart, tag->ax, tag->ay == 3 ? (tag->ayq > 0 ? 1 : -1) : tag->ay);
            }
        }
        bw = ow << (affine && dbl);
        bh = oh << (affine && dbl);
        oy = a0 & 0xFF;
        ox = a1 & 0x1FF;
        if ((sOamExt[i].x & 0x1FF) == ox && (sOamExt[i].y & 0xFF) == oy) {
            ox = sOamExt[i].x;
            oy = sOamExt[i].y;
        }
        /* back to GBA-screen coordinates, then onto the HUD canvas */
        xg = ox - (tag->ax == 2 ? 0 : tag->ax) * gPortScreen.originX;
        yg = oy - TagShiftY(tag);
        hx = tag->ax == 2 ? HudWorldX(xg, bw, w)
             : tag->ax < 0 ? xg : (tag->ax > 0 ? w - (GBA_SCREEN_W - xg) : xg + (w - GBA_SCREEN_W) / 2);
        hy = TagHudY(tag, yg, h, HudRaise());
        hy = HudStockValueY(sOamHd[i].tiles, hy, tag->ax > 0);
        if (!affine && !tag->hdHudPart && !tag->digit && sHudDigitOwners &&
            (size_t)w*h <= sHudDigitOwnerSize)
            hdSprite = PortHdHudSpriteRegister(rawHud, ow, oh, i, hx, hy,
                ((a1 & 0x1000) ? 1 : 0) | ((a1 & 0x2000) ? 2 : 0), mode == 1 ? 0xA0 : 255);
        {
            if (sEnvHudLayoutFrame >= 0 && (uint32_t)sEnvHudLayoutFrame == PortFrameCount())
                PortLog("hud-layout: frame=%u slot=%d x=%d y=%d w=%d h=%d tile=%d palette=%d part=%d affine=%d",
                    PortFrameCount(), i, hx, hy, bw, bh, a2 & 1023, a2 >> 12, tag->hdHudPart, affine);
        }
        if (affine) {
            const uint16_t* p = OAM16 + ((a1 >> 9) & 31) * 16;
            pa = (int16_t)p[3];
            pb = (int16_t)p[7];
            pc = (int16_t)p[11];
            pd = (int16_t)p[15];
        }
        if (sOamHd[i].id && sOamHd[i].tiles == gReloadCardGreenTiles && !affine) {
            /* the reload card's HD back: its dark inside, placed where its frame is (the gauge below keeps to it) */
            reloadMask = PortHdSpriteDarkCells(sOamHd[i].id, &reloadBox[0], &reloadBox[1], &reloadBox[2], &reloadBox[3]);
            reloadAt[0] = hx - sOamHd[i].x;
            reloadAt[1] = hy - sOamHd[i].y;
        }
        if (sOamHd[i].id && !hdSprite && sHdCover && (size_t)w * h <= sHdCoverSize &&
            sHudOver && (size_t)w * h <= sHudOverSize && mode != 2)
            hdPart = QueueHdPart(1, i, hx, hy, ow, oh, bw, bh, affine, pa, pb, pc, pd, mode == 1 ? 0xA0 : 255);
        for (sy = 0; sy < bh; sy++) {
            int py = hy + sy;
            if (py < 0 || py >= h)
                continue;
            for (sx = 0; sx < bw; sx++) {
                int px = hx + sx, tx, ty, col, digitInk = 0, barInk = 0;
                uint32_t argb;
                if (px < 0 || px >= w)
                    continue;
                if (affine) {
                    int cx = sx - bw / 2, cy = sy - bh / 2;
                    tx = ((pa * cx + pb * cy) >> 8) + ow / 2;
                    ty = ((pc * cx + pd * cy) >> 8) + oh / 2;
                    if (tx < 0 || ty < 0 || tx >= ow || ty >= oh)
                        continue;
                } else {
                    tx = (a1 & 0x1000) ? ow - 1 - sx : sx;
                    ty = (a1 & 0x2000) ? oh - 1 - sy : sy;
                }
                col = ObjColor(a0, a2, tx, ty, ow, mapping1d);
                if (col < 0)
                    continue;
                if (hdPart)
                    col = SmallCardNativeColor(i, tx, ty, col);
                if (reloadMask && sOamHd[i].tiles == gRiCardF0RedTiles) {
                    /* the gauge's fill and flash only inside the HD back's black, not over its silver edge or crown */
                    int u = px - reloadAt[0] - reloadBox[0], v = py - reloadAt[1] - reloadBox[1];
                    if (u < 0 || v < 0 || u >= reloadBox[2] || v >= reloadBox[3] || !reloadMask[v * reloadBox[2] + u])
                        continue;
                }
                digitInk = digit && ((col & 31) >= 22 || ((col >> 5) & 31) >= 22 || ((col >> 10) & 31) >= 22);
                if (gPortConfig.hdHud && (tag->hdHudPart == 4 || tag->hdHudPart == 6) && py < 32 && sPlayerBarMask &&
                    (size_t)w * 32 <= sPlayerBarMaskSize && sHudDigitOwners && (size_t)w * h <= sHudDigitOwnerSize) {
                    int r = col & 31, g = (col >> 5) & 31, b = (col >> 10) & 31;
                    int high = r > g ? r : g, low = r < g ? r : g;
                    if (b > high) high = b;
                    if (b < low) low = b;
                    barInk = high - low > 3;
                }
                if (gPortConfig.hdHud && tag->hdHudPart == 3 && sEnemyBarMask && sHudDigitOwners && py < 32 &&
                    (size_t)w * h <= sEnemyBarMaskSize && (size_t)w * h <= sHudDigitOwnerSize) {
                    int r = col & 31, g = (col >> 5) & 31, b = (col >> 10) & 31;
                    int high = r > g ? r : g, low = r < g ? r : g;
                    if (b > high) high = b;
                    if (b < low) low = b;
                    barInk = high - low > 3;
                }
                if (HdTextGlyph(i) && tag->style == 2 &&
                    (col == (PLTT16[256 + (a2 >> 12) * 16 + 14] & 0x7FFF) ||
                     col == (PLTT16[256 + (a2 >> 12) * 16 + 15] & 0x7FFF)))
                    col = PLTT16[256 + (a2 >> 12) * 16 + 13] & 0x7FFF;
                {
                    /* hidden where the cartridge draws something in front */
                    int cx = ox + sx + gPortScreen.originX, cy = oy + sy + gPortScreen.originY;
                    int prio = (a2 >> 10) & 3;
                    if (cx >= 0 && cy >= 0 && cx < gPortScreen.width && cy < gPortScreen.height) {
                        int k = cy * gPortScreen.width + cx;
                        if ((sOccBg[k] < prio && frontSolid[prio]) || sOccObj[k] < prio * PORT_OAM_CAPACITY + i)
                            continue;
                    }
                }
                if ((gPortConfig.hdHud || gPortConfig.hdCards) && sHudDigitOwners && (size_t)w * h <= sHudDigitOwnerSize)
                    sHudDigitOwners[py * w + px] = i + 1;
                if ((hdSprite || hdPart) && sHudOverUsed) {
                    /* This visible, later OAM pixel owns the foreground now.
                     * A lower card's preserved corner cannot cover its HD art.
                     * Its own corner is copied back below, after colour effects. */
                    sHudOver[py * w + px] = 0;
                }
                if (hdSprite) continue;
                if (hdPart) {
                    sHdCover[py * w + px] = 1;
                    /* Small-card HD assets replace only the picture window. Their
                       native crown, frame and value notch stay underneath. */
                    if (!PortHdSpriteKeepsCartridge(sOamHd[i].id))
                        continue;
                }
                if (tag->hdHudPart == 5 && px >= 31 && PortHdHudPlayerFrameReady()) {
                    int r = col & 31, g = (col >> 5) & 31, b = (col >> 10) & 31;
                    int high = r > g ? r : g, low = r < g ? r : g;
                    if (b > high) high = b;
                    if (b < low) low = b;
                    if (high - low <= 3 && high > 0) {
                        if (px < sPlayerFrameRect[0]) sPlayerFrameRect[0] = px;
                        if (py < sPlayerFrameRect[1]) sPlayerFrameRect[1] = py;
                        if (px > sPlayerFrameRect[2]) sPlayerFrameRect[2] = px;
                        if (py > sPlayerFrameRect[3]) sPlayerFrameRect[3] = py;
                        continue;
                    }
                }
                if (gPortConfig.hdHud && (tag->hdHudPart == 1 || tag->hdHudPart == 2)) {
                    int r = col & 31, g = (col >> 5) & 31, b = (col >> 10) & 31;
                    int high = r > g ? r : g, low = r < g ? r : g;
                    if (b > high) high = b;
                    if (b < low) low = b;
                    if (px < sEnemyHudRect[0]) sEnemyHudRect[0] = px;
                    if (py < sEnemyHudRect[1]) sEnemyHudRect[1] = py;
                    if (px > sEnemyHudRect[2]) sEnemyHudRect[2] = px;
                    if (py > sEnemyHudRect[3]) sEnemyHudRect[3] = py;
                    if (tag->hdHudPart == 1 && px >= w - 20 && high - low > 3 && PortHdHudLettersReady()) {
                        uint32_t face = sColorLut[col];
                        if (px < sEnemyLabelRect[0]) sEnemyLabelRect[0] = px;
                        if (py < sEnemyLabelRect[1]) sEnemyLabelRect[1] = py;
                        if (px > sEnemyLabelRect[2]) sEnemyLabelRect[2] = px;
                        if (py > sEnemyLabelRect[3]) sEnemyLabelRect[3] = py;
                        if ((face & 0xFFFFFF) > (sEnemyLabelColor & 0xFFFFFF)) sEnemyLabelColor = face;
                        continue;
                    }
                    /* Replace only the neutral frame. Coloured lettering and
                       lower HP layers retain the cartridge's exact pixels. */
                    /* Native black pixels also clip the live bar beneath
                       the lettering; keep that occlusion exactly intact. */
                    if (high - low <= 3 && high != 0)
                        continue;
                }
                if (bldcnt & 0x10) {
                    if (effect == 2)
                        col = Brighten((uint16_t)col, evy);
                    else if (effect == 3)
                        col = Darken((uint16_t)col, evy);
                }
                argb = sColorLut[col];
                if (barInk) {
                    if (tag->hdHudPart == 4 || tag->hdHudPart == 6) {
                        sPlayerFullHp = tag->hdHudPart == 6;
                        sPlayerBarMask[py * w + px] = 1;
                        sPlayerBarSlot = i;
                        if (px < sPlayerBarRect[0]) sPlayerBarRect[0] = px;
                        if (py < sPlayerBarRect[1]) sPlayerBarRect[1] = py;
                        if (px > sPlayerBarRect[2]) sPlayerBarRect[2] = px;
                        if (py > sPlayerBarRect[3]) sPlayerBarRect[3] = py;
                        sPlayerBarRows[py] = argb;
                        continue;
                    }
                    sEnemyBarMask[py * w + px] = 1;
                    sEnemyBarSlot = i;
                    if (px < sEnemyBarRect[0]) sEnemyBarRect[0] = px;
                    if (py < sEnemyBarRect[1]) sEnemyBarRect[1] = py;
                    if (px > sEnemyBarRect[2]) sEnemyBarRect[2] = px;
                    if (py > sEnemyBarRect[3]) sEnemyBarRect[3] = py;
                    sEnemyBarRows[py] = argb;
                    continue;
                }
                if ((gPortConfig.hdHud || gPortConfig.hdCards) && sHudDigitOwners && (size_t)w * h <= sHudDigitOwnerSize)
                    sHudDigitOwners[py * w + px] = i + 1;
                if (digitInk) {
                    if (px < digit->x) digit->x = px;
                    if (py < digit->y) digit->y = py;
                    if (px > digit->w) digit->w = px;
                    if (py > digit->h) digit->h = py;
                    if ((argb & 0xFFFFFF) > (digit->color & 0xFFFFFF)) digit->color = argb;
                    continue;
                }
                if (mode == 1)
                    argb = (argb & 0x00FFFFFFu) | 0xA0000000u;
                if (sHdCover && (size_t)w * h <= sHdCoverSize && sHdCover[py * w + px] &&
                    (!hdPart || SmallCardNativeCorner(i, tx, ty))) {
                    /* in front of an HD part: drawn over it */
                    if (!sHudOverUsed) {
                        memset(sHudOver, 0, (size_t)w * h * 4);
                        sHudOverUsed = 1;
                    }
                    sHudOver[py * w + px] = argb;
                    continue;
                }
                buf[py * w + px] = argb;
            }
        }
        if (digit && digit->w >= digit->x) {
            digit->w -= digit->x - 1; digit->h -= digit->y - 1;
            sHudDigitCount++;
        }
    }
}

#ifdef PORT_NEON
static uint16_t BgTextVisible16(const uint8_t* bgp, const uint8_t* layer,
                                const uint16_t* obj, int priority, int bg) {
    const uint8x16_t bp = vld1q_u8(bgp), bl = vld1q_u8(layer);
    const uint16x8_t o0 = vld1q_u16(obj), o1 = vld1q_u16(obj + 8);
    const uint16x8_t limit = vdupq_n_u16((uint16_t)((priority + 1) * PORT_OAM_CAPACITY));
    const uint8x16_t objVisible = vcombine_u8(vmovn_u16(vcgeq_u16(o0, limit)), vmovn_u16(vcgeq_u16(o1, limit)));
    const uint8x16_t objZero = vcombine_u8(vmovn_u16(vceqq_u16(o0, vdupq_n_u16(0))), vmovn_u16(vceqq_u16(o1, vdupq_n_u16(0))));
    const uint8x16_t bgVisible = vcgeq_u8(bp, vdupq_n_u8((uint8_t)priority));
    const uint8x16_t layerVisible = vorrq_u8(vmvnq_u8(vceqq_u8(bp, vdupq_n_u8((uint8_t)priority))),
                                               vcgeq_u8(bl, vdupq_n_u8((uint8_t)bg)));
    const uint8x16_t initialized = vmvnq_u8(vandq_u8(vceqq_u8(bp, vdupq_n_u8(0)), objZero));
    const uint8x16_t visible = vandq_u8(vandq_u8(bgVisible, layerVisible), vandq_u8(objVisible, initialized));
    static const uint8_t weights[16] = {1,2,4,8,16,32,64,128,1,2,4,8,16,32,64,128};
    const uint8x16_t bits = vandq_u8(visible, vld1q_u8(weights));
    const uint16x8_t sums16 = vpaddlq_u8(bits);
    const uint32x4_t sums32 = vpaddlq_u16(sums16);
    const uint64x2_t sums64 = vpaddlq_u32(sums32);
    return (uint16_t)(vgetq_lane_u64(sums64, 0) | (vgetq_lane_u64(sums64, 1) << 8));
}
#endif

/* Bucket the background glyphs once, preserving their original within-layer
   order, instead of rescanning the whole list for each of 16 BG priorities. */
static void BuildBgTextOrder(int hud, int* order, int* starts, int* ends) {
    int count[16] = {0}, cursor[16], i, total = 0;
    for (i = 0; i < sBgTextCount; i++) {
        const BgTextGlyph* glyph = &sBgTextGlyphs[i];
        if ((glyph->screen ? 2 : 0) == hud && glyph->priority < 4 && glyph->bg < 4)
            count[(3 - glyph->priority) * 4 + 3 - glyph->bg]++;
    }
    for (i = 0; i < 16; i++) {
        starts[i] = cursor[i] = total;
        total += count[i];
        ends[i] = total;
    }
    for (i = 0; i < sBgTextCount; i++) {
        const BgTextGlyph* glyph = &sBgTextGlyphs[i];
        if ((glyph->screen ? 2 : 0) == hud && glyph->priority < 4 && glyph->bg < 4) {
            int bucket = (3 - glyph->priority) * 4 + 3 - glyph->bg;
            order[cursor[bucket]++] = i;
        }
    }
}

/* HD text glyphs of one layer (0 world canvas, 1 HUD canvas, 2 screen layer), front last. */
int PortPpuTextGlyphs(PortTextGlyph* out, int max, int hud) {
    uint16_t dispcnt = IO16(0x00);
    uint16_t bldcnt = sTextLatched ? sTextBld[0] : IO16(0x50);
    int effect = (bldcnt >> 6) & 3, evy = (sTextLatched ? sTextBld[2] : IO16(0x54)) & 31;
    int n = 0, i;

    if (!sHdText || (dispcnt & 0x80))
        return 0;
    if (evy > 16)
        evy = 16;
    /* BG numbers enter before OBJ text, in the same back-to-front order as
       their authored backgrounds. Their panel pixels still obey windows. */
    {
        int priority, bg, j;
        int order[1024], starts[16], ends[16];
        const char* bucketText;
        PORT_ENV_ONCE(bucketText, PortTunedEnv, "KHCOM_PPU_TEXT_BUCKETS");
        if (bucketText)
            BuildBgTextOrder(hud, order, starts, ends);
        for (priority = 3; priority >= 0; priority--) for (bg = 3; bg >= 0; bg--)
            for (j = bucketText ? starts[(3-priority)*4+3-bg] : 0;
                 j < (bucketText ? ends[(3-priority)*4+3-bg] : sBgTextCount) && n < max; j++) {
                const BgTextGlyph* source = &sBgTextGlyphs[bucketText ? order[j] : j];
                const PortTextGlyph* glyph = &source->glyph;
                int layer = source->screen ? 2 : 0;
                int width = source->screen ? gPortOverlayW : gPortScreen.width;
                int height = source->screen ? GBA_SCREEN_H : gPortScreen.height;
                int px, py, at, inkX=4, inkY=4, best=100, ix, iy;
                const uint8_t* occBg = source->screen ? sScreenOccBg : sOccBg;
                const uint8_t* occLayer = source->screen ? sScreenOccBgLayer : sOccBgLayer;
                const uint16_t* occObj = source->screen ? sScreenOccObj : sOccObj;
                uint16_t face, shadow;
                if (source->priority != priority || source->bg != bg || layer != hud) continue;
                /* Keep any genuinely visible ink instead of testing one
                 * arbitrary pixel. Windows still hide fully covered cells. */
                for (iy=0;iy<8;iy++) for (ix=0;ix<8;ix++) {
                    int distance=abs(ix-4)+abs(iy-4);
                    if (!(source->ink[iy]&(1u<<ix)) || distance>=best) continue;
                    px=glyph->x+ix; py=glyph->y+iy;
                    if (px<0 || px>=width || py<0 || py>=height) continue;
                    at=py*width+px;
                    if ((occBg[at]==0 && occObj[at]==0) || occBg[at]<priority ||
                        (occBg[at]==priority && occLayer[at]<bg) || occObj[at]<(priority+1)* PORT_OAM_CAPACITY) continue;
                    best=distance; inkX=ix; inkY=iy;
                }
                {
                    const char* skipHidden;
                    PORT_ENV_ONCE(skipHidden, PortTunedEnv, "KHCOM_PPU_SKIP_HIDDEN_TEXT");
                    /* Hidden glyphs are discarded below. Avoid their 16x16
                       coverage and clip work unless a coverage trace asks
                       to inspect those discarded glyphs. */
                    if (best == 100 && skipHidden && !getenv("KHCOM_HD_TEXT_COVERAGE"))
                        continue;
                }
                px=glyph->x+inkX; py=glyph->y+inkY;
                out[n] = *glyph;
                /* a window over part of the cell (a menu opened beside the
                   number): only the columns left uncovered are drawn */
                {
                    int c0 = inkX, c1 = inkX, row = py * width;
                    #define BG_TEXT_SHOWN(cx) (glyph->x + (cx) >= 0 && glyph->x + (cx) < width &&                         !((occBg[row + glyph->x + (cx)] == 0 && occObj[row + glyph->x + (cx)] == 0) ||                           occBg[row + glyph->x + (cx)] < priority ||                           (occBg[row + glyph->x + (cx)] == priority && occLayer[row + glyph->x + (cx)] < bg) ||                           occObj[row + glyph->x + (cx)] < (priority + 1) * PORT_OAM_CAPACITY))
                    while (c0 > 0 && BG_TEXT_SHOWN(c0 - 1)) c0--;
                    while (c1 < 8 && BG_TEXT_SHOWN(c1)) c1++;
                    #undef BG_TEXT_SHOWN
                    out[n].clip0 = (uint8_t)c0;
                    out[n].clip1 = (uint8_t)(c0 == 0 && c1 == 8 ? 0 : c1);
                }
                /* A visible ink pixel does not expose the rest of an HD
                 * glyph. Keep the selector/window silhouette in both axes,
                 * from this frame's actual BG/OBJ priorities. Include the
                 * font overhang and shadow, not just the native ink box. */
                out[n].coverage = 0;
                for (iy=0; iy<16; iy++) {
                    uint16_t visible = 0;
#ifdef PORT_NEON
                    const char* neonCoverage;
                    PORT_ENV_ONCE(neonCoverage, PortTunedEnv, "KHCOM_PPU_NEON_TEXT_COVERAGE");
                    py = glyph->y + iy - 4;
                    px = glyph->x - 4;
                    if (neonCoverage && px >= 0 && px + 16 <= width && py >= 0 && py < height) {
                        at = py * width + px;
                        visible = BgTextVisible16(occBg + at, occLayer + at, occObj + at, priority, bg);
                    } else
#endif
                    for (ix=0; ix<16; ix++) {
                        px=glyph->x+ix-4; py=glyph->y+iy-4;
                        if (px<0 || px>=width || py<0 || py>=height) continue;
                        at=py*width+px;
                        if ((occBg[at]==0 && occObj[at]==0) || occBg[at]<priority ||
                            (occBg[at]==priority && occLayer[at]<bg) ||
                            occObj[at]<(priority+1)* PORT_OAM_CAPACITY) continue;
                        visible |= (uint16_t)(1u<<ix);
                    }
                    out[n].visible[iy]=visible;
                    if (visible!=0xffff) out[n].coverage=1;
                }
                {
                    const char* trace=getenv("KHCOM_HD_TEXT_COVERAGE");
                    if (trace && glyph->style==2 && PortFrameCount()>=(uint32_t)atoi(trace)) {
                        char rows[65];
                        for (iy=0;iy<16;iy++) snprintf(rows+iy*4,5,"%04x",out[n].visible[iy]);
                        PortLog("text-cover: frame=%u layer=%d x=%d y=%d code=%u ink=%d rows=%s",
                                (unsigned)PortFrameCount(),layer,glyph->x,glyph->y,
                                (unsigned)glyph->code,best!=100,rows);
                    }
                }
                if (best==100) continue;
                face = (uint16_t)glyph->face; shadow = (uint16_t)glyph->shadow;
                if (bldcnt & (1 << bg)) {
                    if (effect == 2) { face = Brighten(face, evy); shadow = Brighten(shadow, evy); }
                    if (effect == 3) { face = Darken(face, evy); shadow = Darken(shadow, evy); }
                }
                out[n].face = sColorLut[face]; out[n].shadow = sColorLut[shadow];
                n++;
            }
    }
    for (i = OamCount() - 1; i >= 0 && n < max && (dispcnt & 0x1000); i--) {
        uint16_t a0 = OamAttr(i, 0), a1 = OamAttr(i, 1), a2 = OamAttr(i, 2);
        const SpriteTag* tag = &sOamTag[i];
        int onHud = sHudLayer && tag->hud;
        int onScreen = SpriteOnScreen(tag->screen);
        int layer = onScreen ? 2 : onHud;
        int ox, oy, bank, k;
        uint16_t col[2];

        if (!HdTextGlyph(i) || layer != hud || (a0 & 0x300) == 0x200 || ((a0 >> 10) & 3) >= 2)
            continue;
        oy = a0 & 0xFF;
        ox = a1 & 0x1FF;
        if ((sOamExt[i].x & 0x1FF) == ox && (sOamExt[i].y & 0xFF) == oy) {
            ox = sOamExt[i].x;
            oy = sOamExt[i].y;
        } else {
            if (oy >= sBottom)
                oy -= 256;
            if (ox >= sRight)
                ox -= 512;
        }
        if (onScreen) {
            int inkX, inkY;
            GlyphInkPoint(i, &inkX, &inkY);
            int px = ox + (gPortOverlayW - GBA_SCREEN_W) / 2 + inkX;
            int py = oy + inkY, prio = (a2 >> 10) & 3;
            if (px >= 0 && px < gPortOverlayW && py >= 0 && py < GBA_SCREEN_H) {
                int at = py * gPortOverlayW + px;
                if ((sScreenOccBg[at] == 0 && sScreenOccObj[at] == 0) ||
                    sScreenOccBg[at] < prio || ObjCoversGlyph(sScreenOccObj[at], prio, i))
                    continue;
            }
        }
        if (!onScreen) {
            /* HD glyphs bypass DrawObjs, but must still obey the cartridge's
               background/window and object priority. A covered glyph must
               not be painted over a tutorial or confirmation panel. HUD
               glyphs use their original OAM position for coverage, just as
               PortPpuRenderHud does. Their own docked message window is the
               explicit exception below, keeping field dialogue visible. */
            int inkX, inkY;
            GlyphInkPoint(i, &inkX, &inkY);
            int px = ox + gPortScreen.originX + inkX;
            int py = oy + gPortScreen.originY + inkY;
            int prio = (a2 >> 10) & 3;
            if (px >= 0 && px < gPortScreen.width && py >= 0 && py < gPortScreen.height) {
                int at = py * gPortScreen.width + px;
                /* a message window marks its area as covered (it stays in
                   front of the HUD), but the text on it is its own: the
                   field dialogue must stay visible */
                int message = sHudLayer && sMsgMask[at];
                if (!message && ((sOccBg[at] == 0 && sOccObj[at] == 0) || sOccBg[at] < prio ||
                    ObjCoversGlyph(sOccObj[at], prio, i)))
                    continue;
            }
        }
        if (onScreen) {
            /* the screen layer: GBA lines 0..159, centred in its width */
            out[n].x = ox + (gPortOverlayW - GBA_SCREEN_W) / 2;
            out[n].y = oy;
        } else if (onHud) {
            int w = gPortHudW, h = gPortHudH;
            int xg = ox - (tag->ax == 2 ? 0 : tag->ax) * gPortScreen.originX, yg = oy - TagShiftY(tag);
            out[n].x = tag->ax == 2 ? HudWorldX(xg, 8, w)
                       : tag->ax < 0 ? xg : (tag->ax > 0 ? w - (GBA_SCREEN_W - xg) : xg + (w - GBA_SCREEN_W) / 2);
            out[n].y = TagHudY(tag, yg, h, HudRaise());
        } else {
            if (ox + 16 <= sLeft || ox >= sRight || oy + 16 <= sTop || oy >= sBottom)
                continue;
            out[n].x = ox + gPortScreen.originX;
            out[n].y = oy + gPortScreen.originY;
        }
        /* colour 1 is the face, colour 2 the shadow, as the game fades them */
        bank = a2 >> 12;
        for (k = 0; k < 2; k++) {
            int index = bank * 16 + (tag->style == 2 ? 15 - k : 1 + k);
            col[k] = (sTextLatched ? sTextObjPalette[index] : PLTT16[256 + index]) & 0x7FFF;
            if (bldcnt & 0x10) {
                if (effect == 2)
                    col[k] = Brighten(col[k], evy);
                else if (effect == 3)
                    col[k] = Darken(col[k], evy);
            }
        }
        out[n].code = tag->text;
        out[n].clip0 = out[n].clip1 = 0;
        out[n].coverage = 0; /* OBJ glyphs retain their own coverage path. */
        out[n].style = tag->style;
        out[n].cap = out[n].base = 0;
        out[n].semi = 0;
        if (((a0 >> 10) & 3) == 1) {
            int eva = (sTextLatched ? sTextBld[1] : IO16(0x52)) & 31;
            out[n].semi = (uint8_t)(eva >= 1 && eva <= 16 ? eva * 255 / 16 : 0xA0);
        }
        out[n].face = sColorLut[col[0]];
        out[n].shadow = sColorLut[col[1]];
        n++;
    }
    /* the START menu's figures, where their own part of the panel is what shows */
    for (i = 0; hud == 2 && sOverlay && (dispcnt & 0x1000) && i < sPanelGlyphs && n < max; i++) {
        const int x = sPanelGlyph[i].x + (gPortOverlayW - GBA_SCREEN_W) / 2, y = sPanelGlyph[i].y;
        const int at = (y + 4) * gPortOverlayW + x + 4, prio = (sPanelGlyph[i].a2 >> 10) & 3;
        uint16_t col[2];
        int k;
        if (x + 4 < 0 || x + 4 >= gPortOverlayW || y + 4 < 0 || y + 4 >= GBA_SCREEN_H ||
            sScreenOccObj[at] == 0xFFFF || (sScreenOccObj[at] & PORT_OAM_SLOT_MASK) != sPanelGlyph[i].slot ||
            sScreenOccBg[at] < prio)
            continue;
        for (k = 0; k < 2; k++) {
            const int index = (sPanelGlyph[i].a2 >> 12) * 16 + (k ? PANEL_SHADOW : PANEL_FACE);
            col[k] = (sTextLatched ? sTextObjPalette[index] : PLTT16[256 + index]) & 0x7FFF;
            if ((bldcnt & 0x10) && effect == 2) col[k] = Brighten(col[k], evy);
            if ((bldcnt & 0x10) && effect == 3) col[k] = Darken(col[k], evy);
        }
        memset(&out[n], 0, sizeof(out[n]));
        out[n].x = x;
        out[n].y = y;
        out[n].code = sPanelGlyph[i].code;
        out[n].style = 2;
        out[n].cap = 6;
        out[n].base = 7;
        out[n].face = sColorLut[col[0]];
        out[n].shadow = sColorLut[col[1]];
        n++;
    }
    return n;
}

/* HD-2D: 1 where a sprite is what shows, 2 on message windows (from the HUD
   occupancy buffers, filled while PortHd2dActive()); a window hiding OBJs
   reads as 0 / 0. */
void PortPpuSpriteMask(uint8_t* out) {
    int i, n = gPortScreen.width * gPortScreen.height;

    for (i = 0; i < n; i++) {
        uint16_t obj = sOccObj[i];
        uint8_t bg = sOccBg[i];
        out[i] = sMsgMask[i] ? 2 : (obj != 0xFFFFu && !(obj == 0 && bg == 0) && (obj >> PORT_OAM_PRIORITY_SHIFT) <= bg);
    }
}

static const char* PortTunedEnv(const char* name) {
    return PortTuningValue(name, SDL_getenv(name), SDL_getenv("KHCOM_FAST_PATHS"));
}
