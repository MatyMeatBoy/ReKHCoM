/*
 * HD sprites (HD mod, beta): sprites of the cartridge drawn with Re:CoM's HD
 * art where the two are the same picture (HUD_HD_RECOM.md). The first group
 * is the battle cards (illustration, category border and value digit), the
 * second the title screen's logo.
 *
 * A sprite is recognised by the ROM tiles it shows (and, for the digits that
 * share one tile set, by its frame), so no game code is touched: engine.c
 * hands every OAM part its tiles, frame and box in the frame's coordinates
 * (PortOamSetHdPart). The importer (khhd_import.py, the launcher) writes one
 * PNG per sprite under hd/sprites/, covering the sprite's own box at a
 * higher resolution; each OAM part is drawn as a quad of its piece of that
 * image, with the part's own affine transform, so rotation, scaling and
 * flips follow the game exactly. Nothing is shipped with ReKHCoM.
 *
 * Missing files keep the cartridge's sprite.
 */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

#include "port/port.h"
#include "port/port_oam.h"
#include "port/port_hdlayout.h"
#include "port/port_hdsprites.h"
#include "port/port_menu_light.h"
#include "../decompui/third_party/stb_image.h"

/* Freestanding guests (console and x64 images) build against a reduced SDL without the software renderer's helpers:
   inert stand-ins, so those paths (they check for the software renderer, or for these calls' success) stay off. */
#if !__STDC_HOSTED__
#define SDL_SetTextureColorModFloat(t, r, g, b) ((void)(t), (void)(r), (void)(g), (void)(b), false)
#define SDL_SetTextureAlphaModFloat(t, a) ((void)(t), (void)(a), false)
#define SDL_FlushRenderer(r) ((void)(r), true)
#define SDL_GetTextureSize(t, w, h) ((void)(t), (void)(w), (void)(h), false)
#endif

typedef struct HdSpriteDef {
    const void* tiles;
    const void* frame; /* NULL: any frame with these tiles */
    const char* name;
    int16_t x0, y0, w, h; /* the sprite's box in its frame's coordinates */
    uint8_t group;
    uint8_t padL, padR, padT, padB; /* the picture goes on past the box this many GBA pixels (a Re:CoM word in its
                                       own proportion, a card's value as big as Re:CoM's: hd_sprites.tsv pad=L,R[,T,B]);
                                       the edge parts draw it */
} HdSpriteDef;

#include "port/hd_sprites.inc"
#include "port/port_eu_boss_stock_alias.h"

#define HD_SPRITE_COUNT ((int)(sizeof(kHdSprites) / sizeof(kHdSprites[0])))
#define MAX_DRAWS 128

typedef struct HdSpriteState {
    SDL_Texture *image, *white;
    uint32_t lastUsed;
    size_t bytes;
    int textureH;
    uint8_t pinned; /* its bytes are in sPinnedBytes */
    uint8_t present; /* 0 not looked up yet, 1 missing, 2 on disk */
    unsigned char* cpu; /* handhelds: the picture's RGBA, drawn by PortFbRasterQuad (CpuPic below) */
    int cpuW, cpuH;
    unsigned char* half[4]; /* its halvings, made when a smaller copy is wanted */
    int halfW[4], halfH[4];
    unsigned char* fit; /* the copy at the size last drawn */
    int fitW, fitH;
    int askW, askH; /* the size asked for last time: an exact copy only once the size holds (not every frame of a zoom) */
    uint32_t askSince; /* the frame that size was first asked for */
    uint32_t* packed; /* the exact copy (fit) as ARGB with its runs (PackRuns), for PortFbBlendArgbRuns */
    uint16_t* packRuns;
    uint32_t* packRowStart;
    const unsigned char* packOf; /* the fit it was made from, and its size */
    int packW, packH;
#if defined(PORT_LINUX) && __STDC_HOSTED__
    /* an exact copy made on a thread (FitJob): a picture that stops zooming changes over without a stalled frame */
    SDL_Thread* job;
    SDL_AtomicInt jobDone;
    unsigned char* jobBuf;
    const unsigned char* jobBase;
    int jobBW, jobBH, jobW, jobH;
    int jobRunsToo; /* an exact copy: drawn 1:1, by its runs */
    uint32_t* jobPacked; /* its runs, packed on the thread too (PackRuns) */
    uint16_t* jobRuns;
    uint32_t* jobRowStart;
#endif
} HdSpriteState;

static HdSpriteState sState[HD_SPRITE_COUNT];
static size_t sBytes;
static size_t sPinnedBytes; /* the title's, made before the game starts: outside the budget, never evicted */
static SDL_Renderer* sRenderer;

typedef struct HdSpriteDraw {
    int id;
    float x[4], y[4]; /* HUD canvas corners: top-left, top-right, bottom-right, bottom-left of the part */
    float u0, v0, u1, v1;
    uint8_t alpha, dark, white;
    uint16_t hudOwner; /* OAM slot + 1: reload counter above native fill, clipped by final OAM ownership */
} HdSpriteDraw;
/* per layer: 0 the game's picture, 1 the HUD canvas, 2 the screen layer (menus, the title's logo) */
#define HD_LAYERS 3
static HdSpriteDraw sDraws[HD_LAYERS][MAX_DRAWS];
static int sDrawCount[HD_LAYERS];
static int sWorldBlendFallback;

void PortHdSpritesWorldFallback(int fallback) { sWorldBlendFallback = fallback; }

/* KHCOM_HD_HUD_PACK (handhelds): only the battle HUD's HD parts (group 3), pre-scaled for the panel, without the
   rest of HD cards (their world light, menu cards and journal paper cost frames there). */
int PortHdHudPack(void);
static int HudPack(void) { return PortHdHudPack(); }
int PortHdHudPack(void) {
    extern int PortHdHudPackPresent(void);
    return gPortConfig.hdHudPack && PortHdHudPackPresent(); /* Options > HD HUD, off by default */
}
#define HD_HUD_ON (gPortConfig.hdCards || HudPack())

/* The HD HUD pack (handhelds) with the battle's cards in it (hd/sprites/gCardWep01Tiles.png, pre-scaled for the
   panel): the cards go with the HUD, without the rest of HD cards (menus, world select, journal). */
static int HudPackCards(void) {
    static int present = -1;
    extern int PortAssetPresent(int asset);
    if (!HudPack())
        return 0;
    if (present < 0)
        present = PortAssetPresent(PORT_ASSET_HD_CARDS) != 0;
    return present;
}

static int GroupOn(int group) {
    switch (group) {
    case 1: return gPortConfig.hdCards || HudPackCards(); /* the battle's cards */
    case 2: return gPortConfig.hdTitle;
    case 3: return HD_HUD_ON; /* the battle HUD's faces and words go with the cards */
    case 4: return gPortConfig.hdCards; /* the world select's worlds */
    case 5: return gPortConfig.hdCards; /* the menus' title banners, in Re:CoM's lettering */
    case 6: /* the menus' small cards: Re:CoM's picture in the window, the cartridge's frame; with the handheld's HUD
               pack, the battle's stocked cards only (a deck's menus stay the cartridge's, but see below) */
        if (gPortConfig.hdCards) return 1;
        if (HudPackCards()) {
            extern const char* PortHarnessModeName(void);
            const char* mode = PortHarnessModeName();
            static int deck = -1; /* KHCOM_HD_DECK_CARDS=1: a deck's menus too (lost between v2.14 and v3.0.1) */
            if (deck < 0) deck = SDL_getenv("KHCOM_HD_DECK_CARDS") != NULL;
            if (deck) return 1;
            return mode && !SDL_strcmp(mode, "mode_battle");
        }
        return 0;
    case 7: return PortHdWordsOn(); /* the title's words, ours (embedded: TitleWordAsset) */
    default: return 0;
    }
}

/* hd/sprites/<name>.png in the data folder (KHCOM_HD_SPRITES=<folder>: the test batteries' shared copy) */
const char* PortHdSpritePath(char* file, size_t size, const char* name);
static const char* SpritePath(char* file, size_t size, const char* name) { return PortHdSpritePath(file, size, name); }
const char* PortHdSpritePath(char* file, size_t size, const char* name) {
    const char* dir = SDL_getenv("KHCOM_HD_SPRITES");
    if (dir) {
        /* a cut path would name another file: say so once, and the cartridge's sprite stays */
        if ((size_t)SDL_snprintf(file, size, "%s/%s.png", dir, name) >= size) {
            static int warned;
            if (!warned++)
                PortLog("hd sprites: KHCOM_HD_SPRITES path too long (%u bytes at most): native sprites", (unsigned)size);
            file[0] = 0;
        }
        return file;
    }
    SDL_snprintf(file, size, "hd/sprites/%s.png", name);
    return PortConfigPath(file);
}

/* The HD title's words (group 7, make_title_words.py): pictures of the game's own, assets/hd/title/words/<name>.png
   (embedded), not imported from Re:CoM. */
static void* TitleWordAsset(const char* name, size_t* size) {
    char file[PORT_HD_PATH_MAX];
    SDL_snprintf(file, sizeof(file), "assets/hd/title/words/%s.png", name);
    return PortLoadAsset(file, size);
}

/* The same authored light for every HD menu. Five small samples and one
   interpolated texture are allocated lazily, never a second animation/video. */
enum { MENU_LIGHT_SIZE = 88, MENU_LIGHT_BYTES = 88 * 88 * 4 };
static unsigned char* sMenuLightSamples;
static unsigned char* sMenuLightPixels;
static SDL_Texture *sMenuLightImage, *sMenuLightWhite;
static int sMenuLightTried, sMenuLightPhase = -1;

static void MenuLightRelease(void) {
    if (sMenuLightImage) SDL_DestroyTexture(sMenuLightImage);
    if (sMenuLightWhite) SDL_DestroyTexture(sMenuLightWhite);
    sMenuLightImage = sMenuLightWhite = NULL;
    SDL_free(sMenuLightSamples); SDL_free(sMenuLightPixels);
    sMenuLightSamples = sMenuLightPixels = NULL;
    sMenuLightTried = 0; sMenuLightPhase = -1;
}

static int MenuLightReady(SDL_Renderer* renderer) {
    int frame, row;
    SDL_Surface* surface;
    if (sMenuLightTried) return sMenuLightImage && sMenuLightWhite;
    sMenuLightTried = 1;
    sMenuLightSamples = SDL_malloc(MENU_LIGHT_BYTES * 5);
    sMenuLightPixels = SDL_malloc(MENU_LIGHT_BYTES);
    if (!sMenuLightSamples || !sMenuLightPixels) goto fail;
    for (frame = 0; frame < 5; frame++) {
        char name[64]; size_t size = 0;
        int w, h, channels;
        SDL_snprintf(name, sizeof(name), "gTitleMenuCursorFrame%d", frame);
        void* file = TitleWordAsset(name, &size);
        unsigned char* pixels = file && size <= 0x7FFFFFFF ? stbi_load_from_memory(file, (int)size, &w, &h, &channels, 4) : NULL;
        SDL_free(file);
        if (!pixels || w != 128 || h != 128) { if (pixels) stbi_image_free(pixels); goto fail; }
        for (row = 0; row < MENU_LIGHT_SIZE; row++)
            memcpy(sMenuLightSamples + frame * MENU_LIGHT_BYTES + row * MENU_LIGHT_SIZE * 4,
                   pixels + (row * w + 24) * 4, MENU_LIGHT_SIZE * 4);
        stbi_image_free(pixels);
    }
    memcpy(sMenuLightPixels, sMenuLightSamples, MENU_LIGHT_BYTES);
    surface = SDL_CreateSurfaceFrom(MENU_LIGHT_SIZE, MENU_LIGHT_SIZE, SDL_PIXELFORMAT_RGBA32,
                                    sMenuLightPixels, MENU_LIGHT_SIZE * 4);
    if (!surface) goto fail;
    /* This image is updated from RGBA bytes every animation tick. A texture
       converted from a surface may use a renderer-native BGRA format. */
    sMenuLightImage = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                        MENU_LIGHT_SIZE, MENU_LIGHT_SIZE);
    if (sMenuLightImage) SDL_UpdateTexture(sMenuLightImage, NULL, sMenuLightSamples, MENU_LIGHT_SIZE * 4);
    for (row = 0; row < MENU_LIGHT_BYTES; row += 4)
        sMenuLightPixels[row] = sMenuLightPixels[row + 1] = sMenuLightPixels[row + 2] = 255;
    sMenuLightWhite = SDL_CreateTextureFromSurface(renderer, surface);
    SDL_DestroySurface(surface);
    if (!sMenuLightImage || !sMenuLightWhite) goto fail;
    SDL_SetTextureBlendMode(sMenuLightImage, SDL_BLENDMODE_BLEND);
    SDL_SetTextureBlendMode(sMenuLightWhite, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(sMenuLightImage, (SDL_ScaleMode)PortSmoothScaleMode());
    SDL_SetTextureScaleMode(sMenuLightWhite, (SDL_ScaleMode)PortSmoothScaleMode());
    return 1;
fail:
    MenuLightRelease();
    sMenuLightTried = 1; /* missing samples keep the existing cartridge light */
    return 0;
}

static int MenuLightName(const char* name) {
    return !SDL_strncmp(name, "gTitleMenuCursorFrame", 21) || !SDL_strncmp(name, "gTitlePressStart", 16);
}

static int Load(int i);
static int LoadCounted(int i);
static unsigned char* sGivenPx; /* PortHdSpritesPreloadStep: the next Load's pixels, already decoded */
static int sGivenW, sGivenH;


static int SpriteTextureReady(SDL_Texture* texture) {
#ifdef PORT_SDL_BRIDGE_TEXTURE_READY
    return PortBridgeTextureReady(texture);
#else
    return texture != NULL; /* native SDL creates its renderer texture immediately */
#endif
}

/* Families a menu shows many of at once (the room cards of the room synthesis list): once one is loaded, the rest of
   its family follows, one picture a frame on frames that loaded nothing else, so scrolling the list does not read and
   decode a whole row of them in one frame (v23-hd-synthesis-image-loads: 7 room cards, 54.8 ms from a cold disk). */
#define WARM_FAMILY_MAX 40
static char sWarmFamily[48];
static uint32_t sWarmFrame, sLoadFrame;

/* "gCardRoom07Tiles" -> "gCardRoom": the name without its number and Tiles */
static void FamilyOf(const char* name, char* out, size_t size) {
    size_t n = SDL_strlen(name);
    if (n >= 5 && !SDL_strcmp(name + n - 5, "Tiles"))
        n -= 5;
    while (n > 0 && name[n - 1] >= '0' && name[n - 1] <= '9')
        n--;
    SDL_strlcpy(out, name, SDL_min(size, n + 1));
}

static void WarmStart(int i) {
    char family[sizeof(sWarmFamily)], other[sizeof(sWarmFamily)];
    int k, members = 0;
    FamilyOf(kHdSprites[i].name, family, sizeof(family));
    /* the room synthesis' banner comes 15 frames before its list of room cards: they start warming with it */
    if (!SDL_strncmp(kHdSprites[i].name, "gMapSelectTitle", 15))
        SDL_strlcpy(family, "gCardRoom", sizeof(family));
    if (!family[0] || SDL_strlen(family) == SDL_strlen(kHdSprites[i].name) || !SDL_strcmp(family, sWarmFamily))
        return; /* no number in the name, or this family is warming already */
    for (k = 0; k < HD_SPRITE_COUNT && members <= WARM_FAMILY_MAX; k++) {
        FamilyOf(kHdSprites[k].name, other, sizeof(other));
        members += !SDL_strcmp(other, family);
    }
    if (members > 1 && members <= WARM_FAMILY_MAX)
        SDL_strlcpy(sWarmFamily, family, sizeof(sWarmFamily));
}

static void WarmStep(void) {
    char other[sizeof(sWarmFamily)];
    int k;
    if (!sWarmFamily[0] || sWarmFrame == PortFrameCount() || sLoadFrame == PortFrameCount())
        return;
    sWarmFrame = PortFrameCount();
    for (k = 0; k < HD_SPRITE_COUNT; k++) {
        if (sState[k].image || sState[k].present == 1)
            continue;
        FamilyOf(kHdSprites[k].name, other, sizeof(other));
        if (!SDL_strcmp(other, sWarmFamily)) {
            if (LoadCounted(k)) {
                sLoadFrame = PortFrameCount();
                sState[k].lastUsed = PortFrameCount();
            }
            return;
        }
    }
    sWarmFamily[0] = 0; /* all of it loaded */
}

/* All rendering paths use this gate.  A menu can discover several HD pieces
   in one PPU pass; keep the cartridge pixels for all but the first one and
   let later frames promote them without a single-frame stall. */
static int LoadThisFrame(int i) {
    if (sState[i].image)
        return 1;
    if (sLoadFrame == PortFrameCount())
        return 0;
    if (!LoadCounted(i))
        return 0;
    sLoadFrame = PortFrameCount();
    WarmStart(i);
    return 1;
}

/* Find runs in game/OAM setup and Queue runs outside the PPU row workers.
   Promise only a usable base image; Queue also checks white when requested.
   Pin it now: later queues must not evict an image after its native pixels were omitted. */
static int SpriteReady(int i) {
    if (!sRenderer || sState[i].present == 1)
        return 0;
#if __STDC_HOSTED__
    if (!SDL_IsMainThread())
        return 0;
#endif
    /* Freestanding guests use the SDL shim without thread introspection.
       Their game/OAM setup and Queue callers run outside the PPU row workers. */
    if (!sState[i].image) {
        /* A menu can queue a whole hand/deck (or the synthesis row) before
           its first present.  Loading each new PNG and its bright copy here
           made that single frame do every decode/upload at once.  Preserve
           the cartridge sprite for the remaining entries and pick them up on
           following frames instead; a short native fallback is preferable to
           losing input or audio on a handheld. */
        if (!LoadThisFrame(i))
            return 0;
    } else {
        WarmStep();
    }
    if (!SpriteTextureReady(sState[i].image))
        return 0;
    sState[i].present = 2;
    sState[i].lastUsed = PortFrameCount();
    return 1;
}

int PortTitleShown(void); /* port_main.c */
int PortTitleOfRiku(void);

int PortHdSpriteFind(const void* tiles, const void* frame) {
    int i, shared = -1;
    /* every OAM part of every frame asks: with HD off (the HUD pack's option too) it must cost nothing; with HD text
       alone only the title has pictures (its words) */
    if (!tiles || (!HD_HUD_ON && !gPortConfig.hdTitle && !(PortTitleShown() && PortHdWordsOn())))
        return 0;
    PortHdNormalizeEuBossStock(&tiles, &frame);
    for (i = 0; i < HD_SPRITE_COUNT; i++) {
        const HdSpriteDef* d = &kHdSprites[i];
        if (d->tiles != tiles || !GroupOn(d->group))
            continue;
        if (d->frame == frame) {
#ifdef VERSION_JP
            /* the selected entry's bar with its katakana is painted in Sora's red: Riku's title keeps the cartridge's */
            if (d->group == 7 && tiles == gTitleMenuSelectedBarTiles && PortTitleOfRiku()) return 0;
#endif
            return SpriteReady(i) ? i + 1 : 0;
        }
        if (!d->frame && shared < 0) shared = i;
    }
    /* A missing exact replacement keeps its native pixels. A shared image
       for these tiles is a default only when no exact definition exists. */
    return shared >= 0 && SpriteReady(shared) ? shared + 1 : 0;
}

/* Which cells (GBA pixels of the sprite's box) of an HD picture are its dark, opaque inside: the reload card's black
   back, where the cartridge's gauge fill may show (port_ppu.c). Read once from the imported picture; NULL if there is
   none. A cell counts when almost all of it is opaque and dark, so the silver edge and the crown keep their art. */
static uint8_t* sCellMask[HD_SPRITE_COUNT];
static uint8_t sCellMaskTried[HD_SPRITE_COUNT];
const uint8_t* PortHdSpriteDarkCells(int id, int* x0, int* y0, int* w, int* h) {
    const HdSpriteDef* d;
    char file[PORT_HD_PATH_MAX];
    int pw, ph, n, cx, cy;
    unsigned char* px;
    if (id < 1 || id > HD_SPRITE_COUNT)
        return NULL;
    d = &kHdSprites[id - 1];
    *x0 = d->x0; *y0 = d->y0; *w = d->w; *h = d->h;
    if (sCellMaskTried[id - 1])
        return sCellMask[id - 1];
    sCellMaskTried[id - 1] = 1;
    px = stbi_load(SpritePath(file, sizeof(file), d->name), &pw, &ph, &n, 4);
    if (!px)
        return NULL;
    sCellMask[id - 1] = (uint8_t*)SDL_calloc((size_t)d->w * d->h, 1);
    for (cy = 0; sCellMask[id - 1] && cy < d->h; cy++)
        for (cx = 0; cx < d->w; cx++) {
            int u0 = cx * pw / d->w, u1 = (cx + 1) * pw / d->w, v0 = cy * ph / d->h, v1 = (cy + 1) * ph / d->h, u, v;
            int total = 0, dark = 0;
            for (v = v0; v < v1; v++)
                for (u = u0; u < u1; u++) {
                    const unsigned char* q = px + ((size_t)v * pw + u) * 4;
                    total++;
                    dark += q[3] > 200 && q[0] < 70 && q[1] < 70 && q[2] < 70;
                }
            sCellMask[id - 1][cy * d->w + cx] = total && dark * 10 >= total * 9;
        }
    stbi_image_free(px);
    return sCellMask[id - 1];
}

int PortHdSpriteAny(const void* tiles) {
    int i;
    for (i = 0; i < HD_SPRITE_COUNT; i++)
        if (kHdSprites[i].tiles == tiles && PortHdSpriteFind(tiles, kHdSprites[i].frame))
            return 1;
    return 0;
}

/* 1: the cartridge still draws its sprite under the HD part (the small cards keep their pixel crown, border and the
   value's notch; the picture covers only their window). */
int PortHdSpriteKeepsCartridge(int id) {
    return id >= 1 && id <= HD_SPRITE_COUNT && kHdSprites[id - 1].group == 6;
}

int PortHdSpriteGroup(int id) {
    return id >= 1 && id <= HD_SPRITE_COUNT ? kHdSprites[id - 1].group : 0;
}

void PortHdSpriteBox(int id, int* x0, int* y0, int* w, int* h) {
    const HdSpriteDef* d = &kHdSprites[id - 1];
    *x0 = d->x0; *y0 = d->y0; *w = d->w; *h = d->h;
}

/* The HD HUD pack (handhelds): its pictures (group 3: faces, the battle's signs, LEVEL UP; group 1, the battle's
   cards, when the pack has them) load before the first battle and stay. Decoding a PNG took the console a frame or
   more each, so the frame that loaded one was late and the audio rescue skipped it: a steady stutter on the title and
   the field while they loaded (user 26/11: "on the map it feels as if something loads in the background"). A thread
   decodes them; the frame loop only uploads a decoded picture, one a frame. Paths are made here (PortConfigPath is
   not thread-safe), only for files that exist (the pack has a few dozen of the hundreds of names). Missing files
   are tried once. KHCOM_HD_HUD_NO_PRELOAD keeps the old way. */
#if __STDC_HOSTED__
typedef struct {
    int id, w, h;
    char* path;
    unsigned char* px;
    SDL_AtomicInt state; /* 0 waiting, 1 decoded, 2 failed */
} PreloadItem;
static PreloadItem* sPre;
static int sPreCount, sPreNext;
static SDL_Thread* sPreThread;
static SDL_AtomicInt sPreStop;

static int SDLCALL PreloadThread(void* unused) {
    int k;
    (void)unused;
    /* below the game and the PPU workers: the decode yields to the frame (4 cores, all busy on a handheld) */
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    for (k = 0; k < sPreCount && !SDL_GetAtomicInt(&sPreStop); k++) {
        int n = 0;
        sPre[k].px = stbi_load(sPre[k].path, &sPre[k].w, &sPre[k].h, &n, 4);
        SDL_SetAtomicInt(&sPre[k].state, sPre[k].px ? 1 : 2);
    }
    return 0;
}

static void PreloadStop(void) {
    int k;
    if (sPreThread) {
        SDL_SetAtomicInt(&sPreStop, 1);
        SDL_WaitThread(sPreThread, NULL);
        sPreThread = NULL;
    }
    for (k = 0; k < sPreCount; k++) {
        if (sPre[k].px) stbi_image_free(sPre[k].px);
        SDL_free(sPre[k].path);
    }
    SDL_free(sPre);
    sPre = NULL;
    sPreCount = sPreNext = 0;
}

void PortHdSpritesPreloadStep(SDL_Renderer* renderer) {
    static int started, off = -1;
    if (off < 0) off = SDL_getenv("KHCOM_HD_HUD_NO_PRELOAD") != NULL;
    if (off || !renderer || !HudPack() || gPortConfig.hdCards)
        return;
    sRenderer = renderer;
    if (!started) {
        int i, count = 0;
        started = 1;
        sPre = (PreloadItem*)SDL_calloc(HD_SPRITE_COUNT, sizeof(*sPre));
        if (!sPre)
            return;
        for (i = 0; i < HD_SPRITE_COUNT; i++) {
            char file[PORT_HD_PATH_MAX];
            const char* path;
            /* the HUD's parts, and with the cards in the pack the battle's cards and the stocked (small) cards */
            if ((kHdSprites[i].group != 3 && !((kHdSprites[i].group == 1 || kHdSprites[i].group == 6) && HudPackCards())) ||
                sState[i].image ||
                sState[i].present == 1)
                continue;
            path = SpritePath(file, sizeof(file), kHdSprites[i].name);
            if (!path || !path[0] || !SDL_GetPathInfo(path, NULL)) {
                sState[i].present = 1; /* not in the pack: never looked for again */
                continue;
            }
            sPre[count].id = i;
            sPre[count].path = SDL_strdup(path);
            if (sPre[count].path) count++;
        }
        sPreCount = count;
        PortLog("hd hud preload: %d pictures, decoded in the background", count);
        if (count && !(sPreThread = SDL_CreateThread(PreloadThread, "hd-preload", NULL))) {
            PortLog("hd hud preload: no thread (%s), loading as drawn", SDL_GetError());
            PreloadStop();
        }
        return;
    }
    if (!sPre || sLoadFrame == PortFrameCount())
        return;
    while (sPreNext < sPreCount) {
        PreloadItem* it = &sPre[sPreNext];
        int state = SDL_GetAtomicInt(&it->state), id = it->id;
        if (state == 0)
            return; /* still decoding */
        sPreNext++;
        if (state == 2 || sState[id].image) {
            if (it->px) { stbi_image_free(it->px); it->px = NULL; }
            if (state == 2) sState[id].present = 1;
            continue;
        }
        sGivenPx = it->px;
        sGivenW = it->w;
        sGivenH = it->h;
        it->px = NULL;
        if (LoadCounted(id)) {
            sLoadFrame = PortFrameCount();
            sState[id].lastUsed = PortFrameCount();
        }
        sGivenPx = NULL;
        return; /* one upload a frame */
    }
    if (sPreThread) {
        SDL_WaitThread(sPreThread, NULL); /* it has finished: every item is past waiting */
        sPreThread = NULL;
        PortLog("hd hud preload: done");
        PreloadStop();
    }
}
#else
/* freestanding guests (SDL shim): no threads; the HUD pack is a handheld's (software renderer) */
static void PreloadStop(void) {}
void PortHdSpritesPreloadStep(SDL_Renderer* renderer) { (void)renderer; }
#endif

static void CpuFree(HdSpriteState* st) {
    int k;
#if defined(PORT_LINUX) && __STDC_HOSTED__
    if (st->job) { SDL_WaitThread(st->job, NULL); st->job = NULL; }
    SDL_free(st->jobBuf); st->jobBuf = NULL;
    SDL_free(st->jobPacked); SDL_free(st->jobRuns); SDL_free(st->jobRowStart);
    st->jobPacked = NULL; st->jobRuns = NULL; st->jobRowStart = NULL;
    SDL_SetAtomicInt(&st->jobDone, 0);
#endif
    SDL_free(st->packed); SDL_free(st->packRuns); SDL_free(st->packRowStart);
    st->packed = NULL; st->packRuns = NULL; st->packRowStart = NULL; st->packOf = NULL;
    SDL_free(st->cpu);
    SDL_free(st->fit);
    st->cpu = st->fit = NULL;
    st->fitW = st->fitH = 0;
    for (k = 0; k < 4; k++) {
        SDL_free(st->half[k]);
        st->half[k] = NULL;
    }
}

static void Unload(int i) {
    CpuFree(&sState[i]);
    if (sState[i].image) SDL_DestroyTexture(sState[i].image);
    if (sState[i].white) SDL_DestroyTexture(sState[i].white);
    sState[i].image = sState[i].white = NULL;
    if (sState[i].pinned) sPinnedBytes -= sState[i].bytes;
    else sBytes -= sState[i].bytes;
    sState[i].pinned = 0;
    sState[i].bytes = 0;
}

/* a decode and upload, counted for OptiPort's stutter view while the frame log is on (gPortStutter) */
static int LoadCounted(int i) {
    uint64_t t0, spent;
    int ok;
    if (!gPortStutter.on)
        return Load(i);
    t0 = SDL_GetPerformanceCounter();
    ok = Load(i);
    spent = SDL_GetPerformanceCounter() - t0;
    gPortStutter.hdLoads++;
    gPortStutter.hdLoadTicks += spent;
    if (spent >= gPortStutter.worstLoadTicks) {
        gPortStutter.worstLoadTicks = spent;
        gPortStutter.worstLoad = kHdSprites[i].name;
    }
    if (SDL_getenv("KHCOM_HDLOADLOG")) /* which pictures a stutter loaded: with KHCOM_FRAMELOG */
        PortLog("hd load: frame %u %s %.1f ms", (unsigned)PortFrameCount(), kHdSprites[i].name,
                spent * 1000.0 / SDL_GetPerformanceFrequency());
    return ok;
}

static int Load(int i) {
    char file[PORT_HD_PATH_MAX];
    int w = 0, h = 0, n, k, decodedW, decodedH;
    unsigned char* px;
    unsigned char* given = sGivenPx;
    void* data = NULL;
    size_t size = 0, need;
    SDL_Surface* s;
#ifdef PORT_GBA_RELOC
    const size_t budget = 12u * 1024 * 1024;
#else
    const size_t budget = 32u * 1024 * 1024;
#endif
    if (kHdSprites[i].group == 7) {
        data = TitleWordAsset(kHdSprites[i].name, &size);
        SDL_snprintf(file, sizeof(file), "%s", kHdSprites[i].name);
        if (!data || size > 0x7FFFFFFF || !stbi_info_from_memory(data, (int)size, &w, &h, &n))
            goto invalid;
    } else if (given) {
        SDL_snprintf(file, sizeof(file), "%s (preloaded)", kHdSprites[i].name);
        w = sGivenW;
        h = sGivenH;
    } else {
        uint64_t t0 = PORT_STUTTER_NOW();
        /* the full path for both the header and the decode: `file` alone is relative to the data folder, and the
           decode read it from the working folder (every HD sprite was rejected with --data-dir) */
        const char* path = SpritePath(file, sizeof(file), kHdSprites[i].name);
        int ok;
        if (path != file) SDL_strlcpy(file, path, sizeof(file));
        ok = stbi_info(file, &w, &h, &n);
        PORT_STUTTER_ADD(hdHeaderTicks, t0);
        if (!ok)
            goto invalid;
    }
    /* Reject unsafe dimensions, old recipes and oversized texture pairs before decoding. */
    if (w < 1 || h < 1 || w > 4096 || h > 4096)
        goto invalid;
    {
        const HdSpriteDef* d = &kHdSprites[i];
        float want = (float)(d->padL + d->w + d->padR) / (d->padT + d->h + d->padB);
        float got = (float)w / h;
        if (got > want * 1.03f || got < want * 0.97f)
            goto invalid;
    }
    need = (size_t)w * h * 8;
    if (need > budget)
        goto invalid;
    /* Never evict this frame's textures or exceed the texture-pair budget. */
    while (sBytes > budget - need) {
        int victim = -1;
        for (k = 0; k < HD_SPRITE_COUNT; k++)
            if (sState[k].image && !sState[k].pinned && sState[k].lastUsed != PortFrameCount() &&
                (victim < 0 || sState[k].lastUsed < sState[victim].lastUsed))
                victim = k;
        if (victim < 0) {
            SDL_free(data);
            if (given) stbi_image_free(given);
            return 0; /* transient pressure: allow another attempt next frame */
        }
        Unload(victim);
    }
    {
        uint64_t t0 = PORT_STUTTER_NOW();
        if (given) {
            px = given;
            given = NULL; /* Load owns it from here */
            decodedW = w;
            decodedH = h;
        } else {
            px = kHdSprites[i].group == 7
                ? stbi_load_from_memory(data, (int)size, &decodedW, &decodedH, &n, 4)
                : stbi_load(file, &decodedW, &decodedH, &n, 4);
        }
        PORT_STUTTER_ADD(hdDecodeTicks, t0);
    }
    SDL_free(data);
    data = NULL;
    /* A file may change between the header read and decode. Never upload a different size. */
    if (!px || decodedW != w || decodedH != h) {
        if (px) stbi_image_free(px);
        goto invalid;
    }
    /* Kingdom Key's one-cell seam correction:
       Kingdom Key's native white dot lies outside the HD window; cover just
       that GBA cell with its neighbouring native near-black.
       Cure's black and Simba's blue native top lines, every other illustration
       and all separately rendered value digits stay unchanged. */
    if (kHdSprites[i].group == 6 && w == 128 && h == 256) {
        if (!strcmp(kHdSprites[i].name, "gKingdomKeySmallCardHD")) {
            for (int y = 120; y < 128; y++)
                for (int x = 88; x < 96; x++) {
                    unsigned char* p = px + (y * w + x) * 4;
                    p[0] = p[1] = p[2] = 8; p[3] = 255;
                }
        }
    }
    if (kHdSprites[i].group == 7 && MenuLightName(kHdSprites[i].name) && MenuLightReady(sRenderer)) {
        /* Remove only this light's box, not its words, bar or underline.
           German Press Start has eight extra rows above the same orb. */
        const HdSpriteDef* d = &kHdSprites[i];
        int left = 3 * w / d->w, right = 14 * w / d->w;
        int top = SDL_max(0, d->h - 16) * h / d->h, bottom = top + 11 * h / d->h;
        for (int y = top; y < bottom; y++)
            for (int x = left; x < right; x++) px[(y * w + x) * 4 + 3] = 0;
    }
    sState[i].textureH = h;
    s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4);
    if (s) {
        uint64_t t0 = PORT_STUTTER_NOW();
        sState[i].image = SDL_CreateTextureFromSurface(sRenderer, s);
#if defined(PORT_LINUX) && __STDC_HOSTED__
        if ((((kHdSprites[i].group == 1 || kHdSprites[i].group == 6) && HudPackCards()) ||
             kHdSprites[i].group == 2 || kHdSprites[i].group == 7) && !sState[i].cpu &&
            !SDL_strcmp(SDL_GetRendererName(sRenderer), SDL_SOFTWARE_RENDERER) &&
            (sState[i].cpu = (unsigned char*)SDL_malloc((size_t)w * h * 4)) != NULL) {
            memcpy(sState[i].cpu, px, (size_t)w * h * 4); /* before the white copy below rewrites px */
            sState[i].cpuW = w;
            sState[i].cpuH = h;
        }
#endif
        /* the white copy for the game's brightening fades */
        for (k = 0; k < w * h; k++) px[k * 4] = px[k * 4 + 1] = px[k * 4 + 2] = 255;
        sState[i].white = SDL_CreateTextureFromSurface(sRenderer, s);
        SDL_DestroySurface(s);
        PORT_STUTTER_ADD(hdUploadTicks, t0);
    }
    stbi_image_free(px);
    if (!sState[i].image || !sState[i].white) {
        Unload(i);
        sState[i].present = 1;
        return 0;
    }
    SDL_SetTextureBlendMode(sState[i].image, SDL_BLENDMODE_BLEND);
    SDL_SetTextureBlendMode(sState[i].white, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(sState[i].image, (SDL_ScaleMode)PortSmoothScaleMode()); /* LINEAR, but not on SDL's software renderer */
    SDL_SetTextureScaleMode(sState[i].white, (SDL_ScaleMode)PortSmoothScaleMode());
    sState[i].bytes = need;
    sBytes += need;
    return 1;
invalid:
    SDL_free(data);
    if (given) stbi_image_free(given); /* rejected before its pixels were used */
    sState[i].present = 1;
    PortLog("HD sprites: %s rejected (header, dimensions, recipe, budget or decode)", file);
    return 0;
}

/* The HD title's illustration (assets/hd/title/art/sora.png: the CoM poster, a mod, port/assets/hd/title/art/LEEME.md), drawn
   on the game's picture under every other HD part, in place of the cartridge's title art (port_ppu.c TitleArtQueue). */
static SDL_Texture *sArt, *sArtWhite;
static int sArtTried, sArtW, sArtH;
static HdSpriteState sArtCpu; /* its RGBA on a handheld (PortFbRasterQuad from a copy at the drawn size) */
static HdSpriteState sArtFull; /* only the runs of the picture as it is (the intro's close-up on a handheld) */
static HdSpriteState sArtFinal; /* its copy at the size the title stays at, and that copy's runs; made before the game */
static HdSpriteDraw sArtDraws[2];
static int sArtCount;

int PortHdTitleArtReady(float* aspect) {
    if (!sArtTried && sRenderer) {
        size_t size = 0;
        void* data = PortLoadAsset("assets/hd/title/art/sora.png", &size);
        int w = 0, h = 0, n = 0, k;
        unsigned char* px = data && size <= 0x7FFFFFFF ? stbi_load_from_memory(data, (int)size, &w, &h, &n, 4) : NULL;
        SDL_Surface* s = px ? SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4) : NULL;
        sArtTried = 1;
        if (s) {
            sArt = SDL_CreateTextureFromSurface(sRenderer, s);
#if defined(PORT_LINUX) && __STDC_HOSTED__
            if (!SDL_strcmp(SDL_GetRendererName(sRenderer), SDL_SOFTWARE_RENDERER) &&
                (sArtCpu.cpu = (unsigned char*)SDL_malloc((size_t)w * h * 4)) != NULL) {
                memcpy(sArtCpu.cpu, px, (size_t)w * h * 4);
                sArtCpu.cpuW = w;
                sArtCpu.cpuH = h;
            }
#endif
            for (k = 0; k < w * h; k++) px[k * 4] = px[k * 4 + 1] = px[k * 4 + 2] = 255;
            sArtWhite = SDL_CreateTextureFromSurface(sRenderer, s);
            SDL_DestroySurface(s);
        }
        if (px) stbi_image_free(px);
        SDL_free(data);
        if (sArt && sArtWhite) {
            SDL_SetTextureBlendMode(sArt, SDL_BLENDMODE_BLEND);
            SDL_SetTextureBlendMode(sArtWhite, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(sArt, (SDL_ScaleMode)PortSmoothScaleMode());
            SDL_SetTextureScaleMode(sArtWhite, (SDL_ScaleMode)PortSmoothScaleMode());
            sArtW = w;
            sArtH = h;
        } else {
            if (sArt) SDL_DestroyTexture(sArt);
            if (sArtWhite) SDL_DestroyTexture(sArtWhite);
            sArt = sArtWhite = NULL;
            PortLog("HD title: assets/hd/title/art/sora.png missing, the cartridge's illustration stays");
        }
    }
    if (aspect && sArtH)
        *aspect = (float)sArtW / sArtH;
    return sArt != NULL;
}

/* Keep first-open decoding/upload outside a live menu frame. Shared menu
   and title assets use the existing bounded cache; cards stay on demand. */
/* The title's own memory. Within the budget they pushed each other out, or were pushed out by the battle's pictures,
   which load before the title shows: the words then came up in the cartridge's letters. */
#ifdef PORT_GBA_RELOC
#define HD_PINNED_MAX 0
#else
#define HD_PINNED_MAX (64u * 1024 * 1024)
#endif
#if defined(PORT_LINUX) && __STDC_HOSTED__
static void CpuHalves(HdSpriteState* st);
static int PackRuns(HdSpriteState* st, const unsigned char* px, int w, int h);
static void ArtPrepare(void);
#endif
/* One picture ready before the game starts, outside the limit of one a frame (that is for a running game). */
static void WarmSprite(int i) {
    if (sPinnedBytes >= HD_PINNED_MAX || sState[i].pinned) return;
    sLoadFrame = PortFrameCount() - 1;
    if (!SpriteReady(i)) return;
    if (sState[i].bytes <= HD_PINNED_MAX - sPinnedBytes) {
        sState[i].pinned = 1;
        sBytes -= sState[i].bytes;
        sPinnedBytes += sState[i].bytes;
    }
#if defined(PORT_LINUX) && __STDC_HOSTED__
    CpuHalves(&sState[i]);
    {
        /* a logo part already at its size on the 640x480 panel: its runs too, or the frame the logo comes in makes them all */
        const HdSpriteDef* d = &kHdSprites[i];
        HdSpriteState* st = &sState[i];
        if (PortFixed480p() && d->group == 2 && d->w < 256 && st->cpu && (size_t)st->cpuW * st->cpuH >= 4096 &&
            SDL_abs(st->cpuW * 3 - d->w * 8) <= 3 && SDL_abs(st->cpuH * 3 - d->h * 8) <= 3)
            PackRuns(st, st->cpu, st->cpuW, st->cpuH);
    }
#endif
}

/* The title's words in the language in use: the others are never drawn. */
static int WarmWord(const char* name) {
#ifdef VERSION_EU
    static const char* const kLang[] = { "English", "French", "German", "Italian", "Spanish" };
    int k;
    for (k = 0; k < 5; k++)
        if (SDL_strstr(name, kLang[k])) return k + 1 == gPortConfig.gameLanguage;
#endif
    (void)name;
    return 1;
}

void PortHdMenuAssetsWarm(SDL_Renderer* renderer) {
    int i;
    if (!PortHdWordsOn() || !renderer) return;
    sRenderer = renderer;
    MenuLightReady(renderer);
    for (i = 0; i < HD_SPRITE_COUNT; i++)
        if (kHdSprites[i].group == 7 && WarmWord(kHdSprites[i].name)) WarmSprite(i);
    if (!gPortConfig.hdTitle) return; /* HD text alone: the poster and the logo stay the cartridge's */
    PortHdTitleArtReady(NULL);
    /* Skipping the title's intro exposes its logo parts together. Decode
       that fixed imported set before game audio starts, through the normal
       bounded cache/readiness path. Cards and menu words remain on demand. */
    for (i = 0; i < HD_SPRITE_COUNT; i++)
        if (kHdSprites[i].group == 2 && !SDL_strncmp(kHdSprites[i].name, "gTitleLogo", 10)) WarmSprite(i);
#if defined(PORT_LINUX) && __STDC_HOSTED__
    CpuHalves(&sArtCpu);
    ArtPrepare();
#endif
    PortLog("HD title: %u KB of pictures made before the game", (unsigned)(sPinnedBytes >> 10));
    sLoadFrame = PortFrameCount() - 1;
}

/* The illustration in a w x h box at x, y (the Options panel's picture): as tall as the box, its right side kept. */
int PortHdTitleArtDraw(SDL_Renderer* renderer, float x, float y, float w, float h) {
    float aw;
    SDL_FRect src, dst;
    sRenderer = renderer;
    if (w <= 0 || h <= 0 || !PortHdTitleArtReady(NULL))
        return 0;
    aw = h * sArtW / sArtH;
    src.y = 0; src.h = (float)sArtH;
    if (aw > w) { /* cut on the left */
        src.w = sArtW * w / aw; src.x = sArtW - src.w;
        dst = (SDL_FRect){ x, y, w, h };
    } else {
        src.x = 0; src.w = (float)sArtW;
        dst = (SDL_FRect){ x + w - aw, y, aw, h };
    }
    SDL_SetTextureColorMod(sArt, 255, 255, 255);
    SDL_SetTextureAlphaMod(sArt, 255);
    return SDL_RenderTexture(renderer, sArt, &src, &dst);
}

void PortHdTitleArtQueue(const float* x, const float* y, float u0, float v0, float u1, float v1, int alpha, int dark,
                         int white) {
    HdSpriteDraw* q;
    if (sArtCount == 2)
        return;
    q = &sArtDraws[sArtCount++];
    q->id = 0; /* not a table sprite: only its corners and fades are used */
    memcpy(q->x, x, sizeof(q->x));
    memcpy(q->y, y, sizeof(q->y));
    q->u0 = u0; q->v0 = v0;
    q->u1 = u1; q->v1 = v1;
    q->alpha = (uint8_t)SDL_clamp(alpha, 0, 255);
    q->dark = (uint8_t)SDL_clamp(dark, 0, 255);
    q->white = (uint8_t)SDL_clamp(white, 0, 255);
}

/* The title's press-start bar (BG0, a gradient the cartridge steps column by column): its rows as the game colours
   them (port_ppu.c TitleBarLine), drawn smooth at the output's resolution, colours interpolated between the columns'
   centres, over the illustration and under the HD words. */
/* Slots by row (two runs a row): the PPU draws the picture's rows on several cores, each row on one of them, so the
   rows fill their own slots with no shared counter (a shared queue had kept the HD title's picture on one core:
   GA36's PPU 8.4 ms a frame against 3.4). */
#define BAR_ROWS 1024
#define BAR_PER_ROW 2
#define BAR_RUNS (BAR_ROWS * BAR_PER_ROW)
typedef struct BarRun {
    int16_t y, x0, n;
    uint32_t c[256];
} BarRun;
static BarRun sBar[BAR_RUNS];
static uint8_t sBarRowN[BAR_ROWS];
static int sBarCount; /* 1 when some row has a run this frame */
#define BAR_SLOT_USED(i) (((i) % BAR_PER_ROW) < sBarRowN[(i) / BAR_PER_ROW])

void PortHdTitleBarRow(int y, int x0, int n, const uint32_t* argb) {
    BarRun* r;
    if (y < 0 || y >= BAR_ROWS || n < 1 || sBarRowN[y] >= BAR_PER_ROW)
        return;
    r = &sBar[y * BAR_PER_ROW + sBarRowN[y]++];
    sBarCount = 1;
    r->y = (int16_t)y;
    r->x0 = (int16_t)x0;
    r->n = (int16_t)SDL_min(n, 256);
    memcpy(r->c, argb, (size_t)r->n * 4);
}

static void BarDraw(SDL_Renderer* renderer, float ox, float oy, float scale, float shade) {
    static SDL_Vertex v[(256 + 2) * 2];
    static int index[(256 + 1) * 6];
    int i, k;
#if defined(PORT_LINUX) && __STDC_HOSTED__
    /* a handheld's framebuffer: each run's row of colours (centres interpolated, as the triangles had them) is made
       once and copied down its rows; SDL's gouraud triangles cost GA36 3 million instructions a frame */
    static int fbOff = -1;
    if (fbOff < 0) fbOff = SDL_getenv("KHCOM_HD_BAR_TRIANGLES") != NULL;
    if (!fbOff) {
        extern bool PortFbFillRows(SDL_Renderer*, const uint32_t*, int, int, int, int);
        static uint32_t row[2048];
        int done = 1;
        for (i = 0; i < BAR_RUNS && done; i++) {
            if (!BAR_SLOT_USED(i)) continue;
            const BarRun* r = &sBar[i];
            const int y0 = (int)SDL_ceilf(oy + r->y * scale - 0.5f), y1 = (int)SDL_ceilf(oy + (r->y + 1) * scale - 0.5f);
            const int x0 = (int)SDL_floorf(ox + r->x0 * scale + 0.5f), x1 = (int)SDL_floorf(ox + (r->x0 + r->n) * scale + 0.5f);
            const int w = SDL_min(x1 - x0, 2048);
            const unsigned sh = (unsigned)(SDL_clamp(shade, 0.0f, 1.0f) * 256.0f + 0.5f);
            if (w <= 0 || y1 <= y0) continue;
            for (k = 0; k < w; k++) {
                /* the pixel centre in GBA columns of the run, between the centres of two columns */
                float gx = (x0 + k + 0.5f - ox) / scale - r->x0 - 0.5f;
                int c0 = (int)SDL_floorf(gx);
                float t = gx - c0;
                uint32_t a, b;
                if (c0 < 0) { c0 = 0; t = 0; }
                if (c0 >= r->n - 1) { c0 = r->n - 1; t = 0; }
                a = r->c[c0];
                b = r->c[SDL_min(c0 + 1, r->n - 1)];
                {
                    const unsigned ti = (unsigned)(t * 256.0f);
                    unsigned rr = (((a >> 16) & 255) * (256 - ti) + ((b >> 16) & 255) * ti) >> 8;
                    unsigned gg = (((a >> 8) & 255) * (256 - ti) + ((b >> 8) & 255) * ti) >> 8;
                    unsigned bb = ((a & 255) * (256 - ti) + (b & 255) * ti) >> 8;
                    rr = rr * sh >> 8; gg = gg * sh >> 8; bb = bb * sh >> 8;
                    row[k] = 0xFF000000u | (SDL_min(rr, 255u) << 16) | (SDL_min(gg, 255u) << 8) | SDL_min(bb, 255u);
                }
            }
            done = PortFbFillRows(renderer, row, x0, w, y0, y1);
        }
        if (done) return;
    }
#endif
    for (i = 0; i < BAR_RUNS; i++) {
        if (!BAR_SLOT_USED(i)) continue;
        const BarRun* r = &sBar[i];
        /* Match the presenter's nearest-sampled row boundaries. Fractional
           geometry edges otherwise leave a one-pixel slit before the native
           black border, especially at 1920x1080 (scale 6.75). */
        float y0 = SDL_ceilf(oy + r->y * scale - 0.5f);
        float y1 = SDL_ceilf(oy + (r->y + 1) * scale - 0.5f);
        int nv = 0, ni = 0;
        for (k = -1; k <= r->n; k++) {
            /* the run's two ends, then each column's centre */
            float x = k < 0 ? r->x0 : k == r->n ? r->x0 + r->n : r->x0 + k + 0.5f;
            uint32_t c = r->c[SDL_clamp(k, 0, r->n - 1)];
            SDL_FColor f = { ((c >> 16) & 255) / 255.0f * shade, ((c >> 8) & 255) / 255.0f * shade,
                             (c & 255) / 255.0f * shade, 1.0f };
            v[nv].position.x = ox + x * scale; v[nv].position.y = y0; v[nv].color = f; nv++;
            v[nv].position.x = ox + x * scale; v[nv].position.y = y1; v[nv].color = f; nv++;
        }
        for (k = 0; k + 3 < nv; k += 2) {
            index[ni++] = k; index[ni++] = k + 2; index[ni++] = k + 1;
            index[ni++] = k + 1; index[ni++] = k + 2; index[ni++] = k + 3;
        }
        SDL_RenderGeometry(renderer, NULL, v, nv, index, ni);
    }
}

void PortHdSpritesBegin(int layer) {
    if (layer == 0) sWorldBlendFallback = 0;
    if ((unsigned)layer < HD_LAYERS)
        sDrawCount[layer] = 0;
    if (layer == 0) {
        if (sBarCount) memset(sBarRowN, 0, sizeof(sBarRowN));
        sArtCount = sBarCount = 0;
    }
}

/* Test aid (KHCOM_HDDRAWLOG=frame,frame,...): this frame's HD drawing is logged ("hd draw <frame> <name> layer <n>",
   "hd gauge ..."), so test_hd_menus.py can tell an HD title still on screen from one that fell back to the cartridge. */
int PortHdDrawLogged(void) {
    static const char* list;
    static int checked;
    const char* p;
    unsigned frame = PortFrameCount();
    if (!checked) {
        list = SDL_getenv("KHCOM_HDDRAWLOG");
        checked = 1;
    }
    for (p = list; p && *p;) {
        if ((unsigned)SDL_atoi(p) == frame)
            return 1;
        p = SDL_strchr(p, ',');
        if (p)
            p++;
    }
    return 0;
}

int PortHdSpriteQueue(int layer, int id, const float* x, const float* y, int px, int py, int pw, int ph, int alpha,
                      int dark, int white) {
    const HdSpriteDef* d;
    HdSpriteDraw* q;
    int k;
    if ((unsigned)layer >= HD_LAYERS)
        return 0;
    if (id < 1 || id > HD_SPRITE_COUNT || sDrawCount[layer] == MAX_DRAWS)
        return 0;
    d = &kHdSprites[id - 1];
    /* a part outside the picture's box (another frame of these tiles) or a
       degenerate transform keeps the cartridge's pixels */
    if (px < d->x0 || py < d->y0 || px + pw > d->x0 + d->w || py + ph > d->y0 + d->h) {
        static int sLogged;
        if (sLogged++ < 8)
            PortLog("HD sprites: %s part %d,%d %dx%d outside its box", d->name, px, py, pw, ph);
        return 0;
    }
    for (k = 0; k < 4; k++)
        if (!(x[k] > -4096.0f && x[k] < 8192.0f && y[k] > -4096.0f && y[k] < 8192.0f))
            return 0;
    if (!SpriteReady(id - 1))
        return 0;
    {
        /* Match the global OBJ brighten applied by the world/HUD draw calls;
         * screen-menu layer2 only uses the part's palette fade. */
        unsigned bld = layer == 2 ? 0 : IO16(0x50);
        int globalWhite = (bld & 0x10) && ((bld >> 6) & 3) == 2 && (IO16(0x54) & 31);
        if ((white > 0 || globalWhite) && !SpriteTextureReady(sState[id - 1].white))
            return 0;
    }
    if (PortHdDrawLogged()) {
        static uint32_t sLoggedAt[HD_SPRITE_COUNT];
        if (sLoggedAt[id - 1] != PortFrameCount() + 1) {
            sLoggedAt[id - 1] = PortFrameCount() + 1;
            PortLog("hd draw %u %s layer %d", (unsigned)PortFrameCount(), d->name, layer);
        }
    }
    q = &sDraws[layer][sDrawCount[layer]++];
    q->id = id - 1;
    q->hudOwner = 0;
    memcpy(q->x, x, sizeof(q->x));
    memcpy(q->y, y, sizeof(q->y));
    {
        /* the picture is padL + w + padR wide: a part on the box's edge carries the overhang, along its own axis */
        float total = (float)(d->padL + d->w + d->padR);
        int left = d->padL && px == d->x0, right = d->padR && px + pw == d->x0 + d->w;
        float ux = (x[1] - x[0]) / pw, uy = (y[1] - y[0]) / pw;
        q->u0 = (float)(px - d->x0 + d->padL) / total;
        q->u1 = (float)(px + pw - d->x0 + d->padL) / total;
        if (left) {
            q->x[0] -= ux * d->padL; q->y[0] -= uy * d->padL;
            q->x[3] -= ux * d->padL; q->y[3] -= uy * d->padL;
            q->u0 = 0;
        }
        if (right) {
            q->x[1] += ux * d->padR; q->y[1] += uy * d->padR;
            q->x[2] += ux * d->padR; q->y[2] += uy * d->padR;
            q->u1 = 1;
        }
    }
    {
        float total = (float)(d->padT + d->h + d->padB);
        int top = d->padT && py == d->y0, bottom = d->padB && py + ph == d->y0 + d->h;
        float vx = (q->x[3] - q->x[0]) / ph, vy = (q->y[3] - q->y[0]) / ph; /* down the part, as drawn */
        q->v0 = (float)(py - d->y0 + d->padT) / total;
        q->v1 = (float)(py + ph - d->y0 + d->padT) / total;
        if (top) {
            q->x[0] -= vx * d->padT; q->y[0] -= vy * d->padT;
            q->x[1] -= vx * d->padT; q->y[1] -= vy * d->padT;
            q->v0 = 0;
        }
        if (bottom) {
            q->x[3] += vx * d->padB; q->y[3] += vy * d->padB;
            q->x[2] += vx * d->padB; q->y[2] += vy * d->padB;
            q->v1 = 1;
        }
    }
    q->alpha = (uint8_t)alpha;
    q->dark = (uint8_t)SDL_clamp(dark, 0, 255);
    q->white = (uint8_t)SDL_clamp(white, 0, 255);
    return 1;
}

void PortHdSpriteHudOwner(int slot) {
    HdSpriteDraw* q;
    static const char prefix[] = "gReloadCounterWhiteTiles_";
    if (slot < 0 || slot >= PORT_OAM_CAPACITY || !sDrawCount[1]) return;
    q = &sDraws[1][sDrawCount[1] - 1];
    /* These nineteen frame-specific records are the decomp's gauge->gfx3, not the deck's REV_COUNT. */
    if (!SDL_strncmp(kHdSprites[q->id].name, prefix, sizeof(prefix) - 1)) q->hudOwner = slot + 1;
}

/* The picture's height in whole pixels can be a little less than its rows times the scale (426 for 426.67 at 640x480):
   by the title's last rows the HD words had come a pixel lower than the cartridge's bar beside them, a white slit
   between the bar and its black line. The words follow the picture's own rows. */
static float sWordsTop, sWordsRatio = 1.0f;

void PortHdWordsRows(float top, float height, float scaled) {
    sWordsTop = top;
    sWordsRatio = scaled > 0 && height > scaled * 0.98f && height < scaled - 0.01f ? height / scaled : 1.0f;
}

static float WordsRow(const HdSpriteDraw* q, float y) {
    if (kHdSprites[q->id].group != 7 || sWordsRatio >= 1.0f) return y;
    /* Press Start's line is the bar's own: never under it */
    return sWordsTop + (y - sWordsTop) * sWordsRatio -
           (SDL_strncmp(kHdSprites[q->id].name, "gTitlePressStart", 16) ? 0.0f : 0.25f);
}

#if defined(PORT_LINUX) && __STDC_HOSTED__
/* Box average of an RGBA picture to dw x dh, weighted by alpha (no dark fringe at the edges). */
static uint32_t kRecip[64]; /* 65536 / n, rounded up (BoxScale's alpha) */
static uint32_t kInvOpaque[64]; /* 2^32 / (255 n) + 1: an opaque box's mean without a division */
static void BoxScale(const unsigned char* src, int sw, int sh, unsigned char* dst, int dw, int dh) {
    if (!kRecip[1])
        for (int k = 1; k < 64; k++) {
            kRecip[k] = (65536u + k - 1) / k;
            kInvOpaque[k] = 0xFFFFFFFFu / (255u * k) + 1u;
        }
    /* each column's box once: a 64-bit division per pixel is a library call on ARM32 (a near 1:1 copy of the title's
       poster cost GA36 270 million instructions, a frame of the intro's zoom); on the stack: FitJob runs it on a thread */
    uint16_t colFrom[4097], colTo[4097];
    if (dw > 4096 || sw > 65535 || sh > 65535) return;
    for (int x = 0; x < dw; x++) {
        const int x0 = (int)((uint32_t)x * (uint32_t)sw / (uint32_t)dw);
        colFrom[x] = (uint16_t)x0;
        colTo[x] = (uint16_t)SDL_max(x0 + 1, (int)((uint32_t)(x + 1) * (uint32_t)sw / (uint32_t)dw));
    }
    for (int y = 0; y < dh; y++) {
        const int y0 = (int)((uint32_t)y * (uint32_t)sh / (uint32_t)dh), y1 = SDL_max(y0 + 1, (int)((uint32_t)(y + 1) * (uint32_t)sh / (uint32_t)dh));
        unsigned char* out = dst + (size_t)y * dw * 4;
        for (int x = 0; x < dw; x++, out += 4) {
            const int x0 = colFrom[x], x1 = colTo[x];
            if (x1 - x0 == 1 && y1 - y0 == 1) { /* one pixel: itself */
                memcpy(out, src + ((size_t)y0 * sw + x0) * 4, 4);
                continue;
            }
            uint32_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int yy = y0; yy < y1; yy++) {
                const unsigned char* in = src + ((size_t)yy * sw + x0) * 4;
                for (int xx = x0; xx < x1; xx++, in += 4) {
                    const uint32_t ia = in[3];
                    r += in[0] * ia; g += in[1] * ia; b += in[2] * ia; a += ia;
                }
                n += (uint32_t)(x1 - x0);
            }
            if (!a) { out[0] = out[1] = out[2] = out[3] = 0; continue; }
            {
                /* one 32-bit division a pixel for the three channels (ARMv7 without a divide instruction calls a
                   routine for each) and the alpha by a table of reciprocals */
                const uint32_t inv = n < 64 && a == 255u * n ? kInvOpaque[n] : 0xFFFFFFFFu / a + 1u;
                out[0] = (unsigned char)SDL_min((uint32_t)(((uint64_t)r * inv) >> 32), 255u);
                out[1] = (unsigned char)SDL_min((uint32_t)(((uint64_t)g * inv) >> 32), 255u);
                out[2] = (unsigned char)SDL_min((uint32_t)(((uint64_t)b * inv) >> 32), 255u);
                out[3] = (unsigned char)(n < 64 ? ((a + n / 2) * kRecip[n]) >> 16 : (a + n / 2) / n);
            }
        }
    }
}

/* The picture at about dw x dh (within 2%): made from the smallest halving still as large, kept until the size
   changes. SDL's software renderer scaled the title's 1080x1303 poster and 1920-pixel words down every frame:
   30 million instructions a frame on GA36. */
static int kSyncFit = -1; /* KHCOM_HD_FIT_SYNC=1: copies made on the frame (the earlier behaviour) */
/* a copy from a source this large is made on a thread, not on the frame that first wants it (the title's poster and
   its intro's logo: a 30 ms frame on the R36H); a smaller one (a word) costs little and shows at its size at once */
#define FIT_ASYNC_SOURCE (128 * 1024)
static int FitLogOn(void) {
    static int on = -1;
    if (on < 0) on = SDL_getenv("KHCOM_HD_FIT_LOG") != NULL;
    return on;
}
static double MsSince(uint64_t start) {
    return (SDL_GetPerformanceCounter() - start) * 1000.0 / SDL_GetPerformanceFrequency();
}
static int SDLCALL FitJob(void* data) {
    HdSpriteState* st = (HdSpriteState*)data;
    HdSpriteState pack;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    BoxScale(st->jobBase, st->jobBW, st->jobBH, st->jobBuf, st->jobW, st->jobH);
    SDL_memset(&pack, 0, sizeof(pack));
    if (st->jobRunsToo && PackRuns(&pack, st->jobBuf, st->jobW, st->jobH)) {
        st->jobPacked = pack.packed; st->jobRuns = pack.packRuns; st->jobRowStart = pack.packRowStart;
    } else {
        SDL_free(pack.packed); SDL_free(pack.packRuns); SDL_free(pack.packRowStart);
    }
    SDL_SetAtomicInt(&st->jobDone, 1);
    return 0;
}

static int CpuHalf(HdSpriteState* st, int k, const unsigned char* base, int bw, int bh) {
    const int hw = bw / 2, hh = bh / 2;
    if (st->half[k]) return 1;
    if (hw < 1 || hh < 1 || !(st->half[k] = (unsigned char*)SDL_malloc((size_t)hw * hh * 4))) return 0;
    BoxScale(base, bw, bh, st->half[k], hw, hh);
    st->halfW[k] = hw; st->halfH[k] = hh;
    return 1;
}

/* Every halving, before the game starts: the first frame that drew the title's poster small made them (30 ms). */
static void CpuHalves(HdSpriteState* st) {
    const unsigned char* base = st->cpu;
    int bw = st->cpuW, bh = st->cpuH, k;
    for (k = 0; base && k < 4 && CpuHalf(st, k, base, bw, bh); k++) {
        base = st->half[k]; bw = st->halfW[k]; bh = st->halfH[k];
    }
}

/* A copy made on its thread, once done, becomes the fit, with its runs. */
static void CpuTakeJob(HdSpriteState* st) {
    if (!st->job || !SDL_GetAtomicInt(&st->jobDone)) return;
    SDL_WaitThread(st->job, NULL);
    st->job = NULL;
    SDL_SetAtomicInt(&st->jobDone, 0);
    SDL_free(st->fit);
    st->fit = st->jobBuf; st->fitW = st->jobW; st->fitH = st->jobH;
    st->jobBuf = NULL;
    st->packOf = NULL;
    if (st->jobPacked) {
        SDL_free(st->packed); SDL_free(st->packRuns); SDL_free(st->packRowStart);
        st->packed = st->jobPacked; st->packRuns = st->jobRuns; st->packRowStart = st->jobRowStart;
        st->packOf = st->fit; st->packW = st->fitW; st->packH = st->fitH;
        st->jobPacked = NULL; st->jobRuns = NULL; st->jobRowStart = NULL;
    }
    if (FitLogOn()) PortLog("probe fit f=%u %dx%d ready from its thread", PortFrameCount(), st->fitW, st->fitH);
}

/* The copy at dw x dh on a thread; 0: no thread or memory for it. One at a time a picture. */
static int CpuStartJob(HdSpriteState* st, const unsigned char* base, int bw, int bh, int dw, int dh, int runsToo) {
    static int recipReady;
    if (!recipReady) { unsigned char one[4] = { 0 }, out[4]; BoxScale(one, 1, 1, out, 1, 1); recipReady = 1; }
    if (st->job) return 1;
    if (!(st->jobBuf = (unsigned char*)SDL_malloc((size_t)dw * dh * 4))) return 0;
    st->jobBase = base; st->jobBW = bw; st->jobBH = bh; st->jobW = dw; st->jobH = dh; st->jobRunsToo = runsToo;
    SDL_SetAtomicInt(&st->jobDone, 0);
    if (!(st->job = SDL_CreateThread(FitJob, "hd-fit", st))) { SDL_free(st->jobBuf); st->jobBuf = NULL; return 0; }
    if (FitLogOn()) PortLog("probe fit f=%u %dx%d from %dx%d on a thread", PortFrameCount(), dw, dh, bw, bh);
    return 1;
}

/* The poster's runs at its own size and its copy at the size the title stays at (168 of the 160 lines' pixels tall at
   x8/3: port_ppu.c TitleArtQueue), before the game starts. Pressing a button in the intro jumps to that size, and the
   frame made the copy and its runs. Another size (another panel) only leaves it unused. */
static void ArtPrepare(void) {
    const unsigned char* base = sArtCpu.cpu;
    int bw = sArtCpu.cpuW, bh = sArtCpu.cpuH, k;
    const int dh = 448, dw = bh > 0 ? (int)(448.0f * bw / bh + 0.5f) : 0;
    if (!base || !PortFixed480p()) return;
    if ((size_t)bw * bh <= 640u * 900u && !(sArtFull.packed && sArtFull.packOf == base))
        PackRuns(&sArtFull, base, bw, bh);
    if (sArtFinal.fit || dw < 1 || dw * 5 >= bw * 4 || dh * 5 >= bh * 4) return;
    for (k = 0; k < 4 && bw / 2 >= dw && bh / 2 >= dh && sArtCpu.half[k]; k++) { /* CpuFit's own choice */
        base = sArtCpu.half[k]; bw = sArtCpu.halfW[k]; bh = sArtCpu.halfH[k];
    }
    if (!(sArtFinal.fit = (unsigned char*)SDL_malloc((size_t)dw * dh * 4))) return;
    BoxScale(base, bw, bh, sArtFinal.fit, dw, dh);
    sArtFinal.fitW = dw; sArtFinal.fitH = dh;
    PackRuns(&sArtFinal, sArtFinal.fit, dw, dh);
    if (FitLogOn()) PortLog("probe fit poster %dx%d ready before the game, from %dx%d", dw, dh, bw, bh);
}

static const unsigned char* CpuFit(HdSpriteState* st, int dw, int dh, int* w, int* h, int exact) {
    const unsigned char* base = st->cpu;
    int bw = st->cpuW, bh = st->cpuH, k;
    if (dw < 1 || dh < 1) return NULL;
    CpuTakeJob(st);
    if (st->fit && (exact ? st->fitW == dw && st->fitH == dh
                          : SDL_abs(st->fitW - dw) * 8 <= dw && SDL_abs(st->fitH - dh) * 8 <= dh)) {
        *w = st->fitW; *h = st->fitH;
        return st->fit;
    }
    for (k = 0; k < 4 && bw / 2 >= dw && bh / 2 >= dh; k++) {
        if (!CpuHalf(st, k, base, bw, bh)) break;
        base = st->half[k]; bw = st->halfW[k]; bh = st->halfH[k];
    }
    if (kSyncFit < 0) kSyncFit = SDL_getenv("KHCOM_HD_FIT_SYNC") != NULL;
    if (exact && !kSyncFit) {
        /* the exact copy on a thread; meanwhile the copy kept (or the picture), drawn by the rasteriser */
        if (CpuStartJob(st, base, bw, bh, dw, dh, 1)) {
            if (st->fit) { *w = st->fitW; *h = st->fitH; return st->fit; }
            return NULL;
        }
    } else if (!exact && !kSyncFit && bw * bh >= FIT_ASYNC_SOURCE && CpuStartJob(st, base, bw, bh, dw, dh, 0)) {
        /* a large one passing through a size: its picture or halving, a few frames more */
        *w = bw; *h = bh;
        return base;
    }
    if (st->fitW * st->fitH < dw * dh || !st->fit) {
        SDL_free(st->fit);
        if (!(st->fit = (unsigned char*)SDL_malloc((size_t)dw * dh * 4))) { st->fitW = st->fitH = 0; return NULL; }
    }
    const uint64_t fitStart = SDL_GetPerformanceCounter();
    BoxScale(base, bw, bh, st->fit, dw, dh);
    if (FitLogOn())
        PortLog("probe fit f=%u %dx%d from %dx%d (picture %dx%d) %.1f ms", PortFrameCount(), dw, dh, bw, bh, st->cpuW, st->cpuH,
                MsSince(fitStart));
    st->fitW = dw; st->fitH = dh;
    *w = dw; *h = dh;
    return st->fit;
}
#endif

#if defined(PORT_LINUX) && __STDC_HOSTED__
/* The exact copy in runs (opaque runs copied, clear ones skipped, soft ones blended): once per copy. */
static int PackRuns(HdSpriteState* st, const unsigned char* px, int w, int h) {
    if (st->packed && st->packOf == px && st->packW == w && st->packH == h)
        return 1;
    const uint64_t packStart = SDL_GetPerformanceCounter();
    SDL_free(st->packed); SDL_free(st->packRuns); SDL_free(st->packRowStart);
    st->packed = (uint32_t*)SDL_malloc((size_t)w * h * 4);
    st->packRuns = (uint16_t*)SDL_malloc((size_t)w * h * 2 + (size_t)h * 2);
    st->packRowStart = (uint32_t*)SDL_malloc((size_t)h * 4);
    st->packOf = NULL;
    if (!st->packed || !st->packRuns || !st->packRowStart) return 0;
    uint32_t n = 0;
    for (int y = 0; y < h; y++) {
        const unsigned char* in = px + (size_t)y * w * 4;
        uint32_t* out = st->packed + (size_t)y * w;
        st->packRowStart[y] = n;
        int x = 0;
        while (x < w) {
            const unsigned a = in[x * 4 + 3];
            const int kind = !a ? 0 : a == 255 ? 1 : 2;
            int e = x;
            while (e < w && e - x < 0x3FFF) {
                const unsigned b = in[e * 4 + 3];
                if ((!b ? 0 : b == 255 ? 1 : 2) != kind) break;
                out[e] = ((uint32_t)b << 24) | ((uint32_t)in[e * 4] << 16) | ((uint32_t)in[e * 4 + 1] << 8) | in[e * 4 + 2];
                e++;
            }
            st->packRuns[n++] = (uint16_t)(kind << 14 | (e - x));
            x = e;
        }
    }
    st->packOf = px; st->packW = w; st->packH = h;
    if (SDL_IsMainThread() && FitLogOn())
        PortLog("probe pack f=%u %dx%d %.1f ms", PortFrameCount(), w, h, MsSince(packStart));
    return 1;
}
#endif

#if defined(PORT_LINUX) && __STDC_HOSTED__
/* The whole picture's top left corner on screen, rounded once, from an upright part: the same for every piece of
   one picture (its width in cartridge pixels, (x1 - x0) / (u1 - u0), is shared), so pieces drawn 1:1 from the copy
   at the drawn size keep their neighbours' offset and meet without a step. */
static void PieceOrigin(const HdSpriteDraw* q, float ox, float oy, float scale, int* x, int* y) {
    const float pw = (q->x[1] - q->x[0]) / (q->u1 - q->u0), ph = (q->y[3] - q->y[0]) / (q->v1 - q->v0);
    *x = (int)SDL_roundf(ox + (q->x[0] - q->u0 * pw) * scale);
    *y = (int)SDL_roundf(WordsRow(q, oy + (q->y[0] - q->v0 * ph) * scale));
}
#endif

/* KHCOM_PIECE_LOG: how the presentation's HD parts were drawn (count, time): runs, plain 1:1, scaled, rasteriser,
   SDL. Logged with the piece log (port_main.c). */
uint32_t gPortQuadCount[8];
uint64_t gPortQuadTicks[8];
static int QuadPath(SDL_Texture* t, const HdSpriteDraw* q, float ox, float oy, float scale, SDL_FColor c, int* path);
static int sQuadLastPath; /* how the last part was drawn (as gPortQuadCount's slots): the title's still layer */
static int Quad(SDL_Texture* t, const HdSpriteDraw* q, float ox, float oy, float scale, SDL_FColor c) {
    int path = 5;
    static int logOn = -1;
    if (logOn < 0) logOn = SDL_getenv("KHCOM_PIECE_LOG") != NULL;
    if (logOn) {
        /* what SDL had queued before this part (other layers) is drawn here: counted apart (slot 4) */
        const uint64_t f0 = SDL_GetPerformanceCounter();
        SDL_FlushRenderer(sRenderer);
        gPortQuadCount[4]++;
        gPortQuadTicks[4] += SDL_GetPerformanceCounter() - f0;
    }
    const uint64_t t0 = SDL_GetPerformanceCounter();
    const int r = QuadPath(t, q, ox, oy, scale, c, &path);
    sQuadLastPath = r ? path : -1;
    gPortQuadCount[path]++;
    gPortQuadTicks[path] += SDL_GetPerformanceCounter() - t0;
#if defined(PORT_LINUX) && __STDC_HOSTED__
    if (FitLogOn() && MsSince(t0) >= 2.0) /* paths: 0 runs, 1 plain 1:1, 2 scaled, 3 rasteriser, 5 SDL */
        PortLog("probe quad f=%u %s%s path %d %.1f ms", PortFrameCount(),
                t == sArt || t == sArtWhite ? "poster" : kHdSprites[q->id].name,
                t == sArtWhite || t == sState[q->id].white ? " white" : "", path, MsSince(t0));
#endif
    return r;
}
static int QuadPath(SDL_Texture* t, const HdSpriteDraw* q, float ox, float oy, float scale, SDL_FColor c, int* path) {
    SDL_Vertex v[4];
    static const int kIndex[6] = { 0, 1, 2, 0, 2, 3 };
    float area;
    int k;
    for (k = 0; k < 4; k++) {
        v[k].position.x = ox + q->x[k] * scale;
        v[k].position.y = oy + q->y[k] * scale;
        v[k].color = c;
    }
    v[0].tex_coord.x = q->u0; v[0].tex_coord.y = q->v0;
    v[1].tex_coord.x = q->u1; v[1].tex_coord.y = q->v0;
    v[2].tex_coord.x = q->u1; v[2].tex_coord.y = q->v1;
    v[3].tex_coord.x = q->u0; v[3].tex_coord.y = q->v1;
    area = (v[1].position.x - v[0].position.x) * (v[3].position.y - v[0].position.y) -
           (v[1].position.y - v[0].position.y) * (v[3].position.x - v[0].position.x);
    if (area < 0.5f && area > -0.5f)
        return 0;
    /* An axis-aligned quad is cut to the window first (texture coordinates in proportion): SDL's software
       renderer drops a triangle that reaches far past the canvas (the title's logo in its intro zoom was not
       drawn at all), and it saves the work of what cannot be seen. */
    if (v[0].position.y == v[1].position.y && v[0].position.x == v[3].position.x) {
        int ow = 0, oh = 0;
        /* Corners on whole pixels: pieces of one picture meet on a shared edge, and with the canvas on a half pixel
           (the title's logo at x4.5) that edge ran through the pixel centres; the hundredth-of-a-pixel tilt below
           then left that row to neither piece and the background showed as a thin line (23/10). Rounded, shared
           edges stay shared. */
        for (k = 0; k < 4; k++) {
            v[k].position.x = SDL_roundf(v[k].position.x);
            v[k].position.y = SDL_roundf(t == sArt || t == sArtWhite ? v[k].position.y : WordsRow(q, v[k].position.y));
        }
        if (SDL_GetCurrentRenderOutputSize(sRenderer, &ow, &oh) && ow > 0 && oh > 0) {
            float x0 = v[0].position.x, x1 = v[1].position.x, y0 = v[0].position.y, y1 = v[3].position.y;
            float u0 = q->u0, u1 = q->u1, w0 = q->v0, w1 = q->v1;
            float cx0 = SDL_clamp(x0, 0, (float)ow), cx1 = SDL_clamp(x1, 0, (float)ow);
            float cy0 = SDL_clamp(y0, 0, (float)oh), cy1 = SDL_clamp(y1, 0, (float)oh);
            if (cx0 == cx1 || cy0 == cy1)
                return 0; /* entirely outside */
            v[0].position.x = v[3].position.x = cx0;
            v[1].position.x = v[2].position.x = cx1;
            v[0].position.y = v[1].position.y = cy0;
            v[2].position.y = v[3].position.y = cy1;
            v[0].tex_coord.x = v[3].tex_coord.x = u0 + (u1 - u0) * (cx0 - x0) / (x1 - x0);
            v[1].tex_coord.x = v[2].tex_coord.x = u0 + (u1 - u0) * (cx1 - x0) / (x1 - x0);
            v[0].tex_coord.y = v[1].tex_coord.y = w0 + (w1 - w0) * (cy0 - y0) / (y1 - y0);
            v[2].tex_coord.y = v[3].tex_coord.y = w0 + (w1 - w0) * (cy1 - y0) / (y1 - y0);
        }
    }
    if (kHdSprites[q->id].group == 5 && sState[q->id].textureH > 0 &&
        SDL_fabsf(scale - SDL_roundf(scale)) > 0.001f &&
        SDL_strstr(kHdSprites[q->id].name, "gWorldInspectBar") == kHdSprites[q->id].name) {
        /* Match the cartridge band's pixel-centre convention. At fractional
         * scales the exact texel-boundary sample otherwise removes a row from
         * both white strokes where the HD header meets its native margin. */
        float halfTexel = 0.5f / sState[q->id].textureH;
        for (k = 0; k < 4; k++)
            v[k].tex_coord.y = SDL_clamp(v[k].tex_coord.y - halfTexel, 0.0f, 1.0f);
    }
#if defined(PORT_LINUX) && __STDC_HOSTED__
    {
        /* A handheld's framebuffer: the pictures that keep their pixels (battle cards, stocked cards, the title's
           poster and words) are drawn by their own rasteriser (fbdev_linux.c PortFbRasterQuad), not SDL's triangles
           or scaled copies; one made smaller than its picture is drawn from a copy at that size (CpuFit). */
        extern bool PortFbRasterQuad(SDL_Renderer*, const unsigned char*, int, int, const SDL_Vertex*, unsigned, unsigned,
                                     unsigned, unsigned, int);
        static int off = -1;
        HdSpriteState* st = t == sArt || t == sArtWhite ? &sArtCpu : &sState[q->id];
        const int white = t == sArtWhite || (st != &sArtCpu && t == st->white);
        if (off < 0) off = SDL_getenv("KHCOM_HD_SPRITE_TRIANGLES") != NULL;
        if (!off && st->cpu && (white || t == st->image || t == sArt)) {
            const unsigned char* px = st->cpu;
            int pw = st->cpuW, ph = st->cpuH;
            HdSpriteState* pk = st; /* whose runs */
            /* the whole picture's size from the part's own corners (before rounding and clipping): every part of one
               picture (the title's words come in 32-pixel pieces) asks for the same copy */
            const float du = q->u1 - q->u0, dv = q->v1 - q->v0;
            const float ew = scale * SDL_sqrtf((q->x[1] - q->x[0]) * (q->x[1] - q->x[0]) + (q->y[1] - q->y[0]) * (q->y[1] - q->y[0]));
            const float eh = scale * SDL_sqrtf((q->x[3] - q->x[0]) * (q->x[3] - q->x[0]) + (q->y[3] - q->y[0]) * (q->y[3] - q->y[0]));
            if (du > 0.0001f && dv > 0.0001f) {
                /* the whole picture's size as drawn */
                const int fw = (int)(ew / du + 0.5f), fh = (int)(eh / dv + 0.5f);
                /* upright and unmirrored, on whole pixels (cut and rounded above): a 1:1 copy of the picture at the
                   size drawn, a sixth of the rasteriser's cost */
                const int upright = v[0].position.y == v[1].position.y && v[0].position.x == v[3].position.x &&
                                    v[1].position.x == v[2].position.x && v[2].position.y == v[3].position.y &&
                                    v[1].position.x > v[0].position.x && v[3].position.y > v[0].position.y &&
                                    v[1].tex_coord.x > v[0].tex_coord.x && v[3].tex_coord.y > v[0].tex_coord.y;
                /* steady: the same size for 8 frames (the title's zoom steps every 5) */
                if (fw != st->askW || fh != st->askH) { st->askW = fw; st->askH = fh; st->askSince = PortFrameCount(); }
                const int steady = PortFrameCount() - st->askSince >= 8;
                /* a copy at the drawn size: much smaller than the picture, or (upright and the size holding) a 1:1
                   copy; while a zoom changes the size every frame the rasteriser samples the nearest copy kept */
                if (st == &sArtCpu && sArtFinal.fit && fw == sArtFinal.fitW && fh == sArtFinal.fitH) {
                    CpuTakeJob(st); /* the zoom's last copy, or the still layer waits for it for ever */
                    pk = &sArtFinal;
                    px = sArtFinal.fit; pw = fw; ph = fh;
                } else if (fw * 5 < pw * 4 || fh * 5 < ph * 4 || (upright && steady && (fw < pw || fh < ph))) {
                    int w2 = 0, h2 = 0;
                    const unsigned char* fit = CpuFit(st, fw, fh, &w2, &h2, upright && steady);
                    if (fit) { px = fit; pw = w2; ph = h2; }
                }
                if (st == &sArtCpu && px == st->cpu && sArtFull.packed && sArtFull.packOf == px) pk = &sArtFull;
                if (upright && pw == fw && ph == fh && !white && c.r >= 1.0f && c.g >= 1.0f && c.b >= 1.0f && c.a >= 1.0f &&
                    (size_t)pw * ph >= 4096 && PackRuns(pk, px, pw, ph)) {
                    /* a large picture as it is (the title's poster): its runs */
                    extern bool PortFbBlendArgbRuns(SDL_Renderer*, const uint32_t*, int, const uint16_t*, const uint32_t*,
                                                    int, int, int, int, int, int);
                    int sx = (int)(v[0].tex_coord.x * pw + 0.5f), sy = (int)(v[0].tex_coord.y * ph + 0.5f);
                    int bx, by, bw, bh;
                    sx = SDL_clamp(sx, 0, pw - 1); sy = SDL_clamp(sy, 0, ph - 1);
                    PieceOrigin(q, ox, oy, scale, &bx, &by); /* the picture's corner, shared by its pieces */
                    bw = (int)(v[1].tex_coord.x * pw + 0.5f) - sx; bh = (int)(v[3].tex_coord.y * ph + 0.5f) - sy;
                    bx += sx; by += sy;
                    bw = SDL_min(bw, pw - sx); bh = SDL_min(bh, ph - sy);
                    if (PortFbBlendArgbRuns(sRenderer, pk->packed, pw, pk->packRuns, pk->packRowStart, sx, sy, bw, bh, bx, by))
                        return *path = 0, 1;
                }
                if (upright && (pw != fw || ph != fh)) {
                    /* upright but not at its size (a zoom, or a copy still being made): scaled by a column table */
                    extern bool PortFbBlendRgbaScaled(SDL_Renderer*, const unsigned char*, int, int, float, float, float,
                                                      float, int, int, int, int, unsigned, unsigned, unsigned, unsigned, int);
                    if (PortFbBlendRgbaScaled(sRenderer, px, pw, ph, v[0].tex_coord.x, v[0].tex_coord.y, v[2].tex_coord.x,
                                              v[2].tex_coord.y, (int)v[0].position.x, (int)v[0].position.y,
                                              (int)v[1].position.x, (int)v[3].position.y,
                                              (unsigned)(SDL_clamp(c.r, 0.0f, 1.0f) * 255.0f + 0.5f), (unsigned)(SDL_clamp(c.g, 0.0f, 1.0f) * 255.0f + 0.5f),
                                              (unsigned)(SDL_clamp(c.b, 0.0f, 1.0f) * 255.0f + 0.5f), (unsigned)(SDL_clamp(c.a, 0.0f, 1.0f) * 255.0f + 0.5f),
                                              white))
                        return *path = 2, 1;
                }
                if (upright && pw == fw && ph == fh) {
                    extern bool PortFbBlendRgba(SDL_Renderer*, const unsigned char*, int, int, int, int, int, int, int,
                                                unsigned, unsigned, unsigned, unsigned, int);
                    int sx = (int)(v[0].tex_coord.x * pw + 0.5f), sy = (int)(v[0].tex_coord.y * ph + 0.5f);
                    int bx, by, bw, bh;
                    sx = SDL_clamp(sx, 0, pw - 1); sy = SDL_clamp(sy, 0, ph - 1);
                    PieceOrigin(q, ox, oy, scale, &bx, &by); /* the picture's corner, shared by its pieces */
                    bw = (int)(v[1].tex_coord.x * pw + 0.5f) - sx; bh = (int)(v[3].tex_coord.y * ph + 0.5f) - sy;
                    bx += sx; by += sy;
                    bw = SDL_min(bw, pw - sx); bh = SDL_min(bh, ph - sy);
                    if (PortFbBlendRgba(sRenderer, px, pw, sx, sy, bw, bh, bx, by,
                                        (unsigned)(SDL_clamp(c.r, 0.0f, 1.0f) * 255.0f + 0.5f), (unsigned)(SDL_clamp(c.g, 0.0f, 1.0f) * 255.0f + 0.5f),
                                        (unsigned)(SDL_clamp(c.b, 0.0f, 1.0f) * 255.0f + 0.5f), (unsigned)(SDL_clamp(c.a, 0.0f, 1.0f) * 255.0f + 0.5f),
                                        white))
                        return *path = 1, 1;
                }
            }
            if (PortFbRasterQuad(sRenderer, px, pw, ph, v,
                                 (unsigned)(SDL_clamp(c.r, 0.0f, 1.0f) * 255.0f + 0.5f), (unsigned)(SDL_clamp(c.g, 0.0f, 1.0f) * 255.0f + 0.5f),
                                 (unsigned)(SDL_clamp(c.b, 0.0f, 1.0f) * 255.0f + 0.5f), (unsigned)(SDL_clamp(c.a, 0.0f, 1.0f) * 255.0f + 0.5f),
                                 white))
                return *path = 3, 1;
        }
    }
#endif
    {
        /* SDL's software renderer: a quad that is upright, unmirrored and inside the canvas (cut to it above) is a
           plain scaled copy, a tenth of its triangle rasteriser's cost per pixel (the battle's "Card Break" sign
           cost GA36 3 million instructions a frame). The source rectangle stays inside the texture. */
        static int software = -1;
        float tw = 0, th = 0;
        if (software < 0)
            software = SDL_strcmp(SDL_GetRendererName(sRenderer), SDL_SOFTWARE_RENDERER) == 0 &&
                       !SDL_getenv("KHCOM_HD_SPRITE_TRIANGLES");
        if (software && v[0].position.y == v[1].position.y && v[0].position.x == v[3].position.x &&
            v[1].position.x == v[2].position.x && v[2].position.y == v[3].position.y &&
            v[1].position.x > v[0].position.x && v[3].position.y > v[0].position.y &&
            v[1].tex_coord.x > v[0].tex_coord.x && v[3].tex_coord.y > v[0].tex_coord.y &&
            v[0].tex_coord.x >= 0 && v[0].tex_coord.y >= 0 && v[2].tex_coord.x <= 1.0f && v[2].tex_coord.y <= 1.0f &&
            SDL_GetTextureSize(t, &tw, &th) && tw > 0 && th > 0) {
            int ow = 0, oh = 0;
            if (SDL_GetCurrentRenderOutputSize(sRenderer, &ow, &oh) && v[0].position.x >= 0 && v[0].position.y >= 0 &&
                v[2].position.x <= (float)ow && v[2].position.y <= (float)oh) {
                SDL_FRect src = { v[0].tex_coord.x * tw, v[0].tex_coord.y * th,
                                  (v[2].tex_coord.x - v[0].tex_coord.x) * tw, (v[2].tex_coord.y - v[0].tex_coord.y) * th };
                SDL_FRect dst = { v[0].position.x, v[0].position.y, v[1].position.x - v[0].position.x,
                                  v[3].position.y - v[0].position.y };
                bool ok;
                SDL_SetTextureColorModFloat(t, c.r, c.g, c.b);
                SDL_SetTextureAlphaModFloat(t, c.a);
                ok = SDL_RenderTexture(sRenderer, t, &src, &dst);
                SDL_SetTextureColorModFloat(t, 1.0f, 1.0f, 1.0f);
                SDL_SetTextureAlphaModFloat(t, 1.0f);
                if (ok)
                    return 1;
            }
        }
    }
    /* SDL turns an axis-aligned quad into a texture copy, and the software
       renderer's scaled copy reads outside the texture when the quad is
       mirrored, turned a quarter (a card spinning) or partly off the canvas (a
       face at the HUD's edge): it crashed. A hundredth of a pixel keeps every
       such quad on the triangle path, which clips and maps it correctly. */
    if (v[0].position.x == v[1].position.x || v[0].position.y == v[1].position.y) {
        v[1].position.x += 0.01f;
        v[1].position.y += 0.01f;
    }
    const char* spriteLog;
    PORT_ENV_ONCE(spriteLog, SDL_getenv, "KHCOM_HDSPRITES_LOG");
    if (spriteLog)
        PortLog("hdsprite f=%u %s (%.1f,%.1f) (%.1f,%.1f) (%.1f,%.1f) (%.1f,%.1f) uv %.3f,%.3f-%.3f,%.3f", PortFrameCount(),
                kHdSprites[q->id].name, v[0].position.x, v[0].position.y, v[1].position.x, v[1].position.y,
                v[2].position.x, v[2].position.y, v[3].position.x, v[3].position.y, q->u0, q->v0, q->u1, q->v1);
    {
        /* A large quad goes as a grid of smaller ones: SDL's software renderer draws nothing of a triangle
           this big (the title's logo, 1700 pixels wide in the intro). Corners and texture coordinates are
           interpolated, exact for any affine transform. */
        float span = SDL_max(SDL_fabsf(v[2].position.x - v[0].position.x), SDL_fabsf(v[2].position.y - v[0].position.y));
        int n = SDL_clamp((int)(span / 256.0f) + 1, 1, 8), i, j;
        SDL_Vertex grid[81];
        int index[6 * 64], ni = 0;
        if (n == 1) {
            return SDL_RenderGeometry(sRenderer, t, v, 4, kIndex, 6);
        }
        for (j = 0; j <= n; j++)
            for (i = 0; i <= n; i++) {
                float a = (float)i / n, b = (float)j / n;
                SDL_Vertex* g = &grid[j * (n + 1) + i];
#define LERP2(f) ((1 - b) * ((1 - a) * v[0].f + a * v[1].f) + b * ((1 - a) * v[3].f + a * v[2].f))
                g->position.x = LERP2(position.x);
                g->position.y = LERP2(position.y);
                g->tex_coord.x = LERP2(tex_coord.x);
                g->tex_coord.y = LERP2(tex_coord.y);
#undef LERP2
                g->color = c;
            }
        for (j = 0; j < n; j++)
            for (i = 0; i < n; i++) {
                int p = j * (n + 1) + i;
                index[ni++] = p; index[ni++] = p + 1; index[ni++] = p + n + 2;
                index[ni++] = p; index[ni++] = p + n + 2; index[ni++] = p + n + 1;
            }
        return SDL_RenderGeometry(sRenderer, t, grid, (n + 1) * (n + 1), index, ni);
    }
}

#include "port/jiminy_book_draw.inc"

static int MenuLightPaint(SDL_Renderer* renderer, const float* x, const float* y,
                          const float* u, const float* v, uint64_t ticks, float shade, float white, float alpha) {
    static const int indices[6] = {0,1,2,0,2,3};
    SDL_Vertex vertices[4];
    int a, b, k, phase = (int)(ticks % 64);
    float blend;
    if (!MenuLightReady(renderer)) return 0;
    if (phase != sMenuLightPhase) {
        PortMenuLightFrames(ticks, &a, &b, &blend);
        for (k = 0; k < MENU_LIGHT_BYTES; k++) {
            int first = sMenuLightSamples[a * MENU_LIGHT_BYTES + k];
            int next = sMenuLightSamples[b * MENU_LIGHT_BYTES + k];
            sMenuLightPixels[k] = (unsigned char)(first + (next - first) * blend + 0.5f);
        }
        SDL_UpdateTexture(sMenuLightImage, NULL, sMenuLightPixels, MENU_LIGHT_SIZE * 4);
        sMenuLightPhase = phase;
    }
    for (k = 0; k < 4; k++) {
        vertices[k].position = (SDL_FPoint){x[k],y[k]};
        vertices[k].tex_coord = (SDL_FPoint){u[k],v[k]};
        vertices[k].color = (SDL_FColor){shade,shade,shade,alpha};
    }
    /* Keep SDL's software renderer on its clipped geometry path, as Quad. */
    if (x[0] == x[1] || y[0] == y[1]) {
        vertices[1].position.x += 0.01f;
        vertices[1].position.y += 0.01f;
    }
    SDL_RenderGeometry(renderer, sMenuLightImage, vertices, 4, indices, 6);
    if (white > 0) {
        for (k = 0; k < 4; k++) vertices[k].color = (SDL_FColor){1,1,1,alpha * white};
        SDL_RenderGeometry(renderer, sMenuLightWhite, vertices, 4, indices, 6);
    }
    return 1;
}

int PortHdMenuLightDraw(SDL_Renderer* renderer, float x, float y, float size, uint64_t ticks, float shade, float white) {
    float xx[4] = {x,x+size,x+size,x}, yy[4] = {y,y,y+size,y+size};
    static const float u[4] = {0,1,1,0}, v[4] = {0,0,1,1};
    return PortHdWordsOn() && size > 0 && MenuLightPaint(renderer, xx, yy, u, v, ticks, shade, white, 1);
}

static void SpriteMenuLight(SDL_Renderer* renderer, const HdSpriteDraw* q, float ox, float oy,
                            float scale, float shade, float white) {
    extern uint64_t PortUiMenuLightTicks(void);
    const HdSpriteDef* d = &kHdSprites[q->id];
    float top = (float)SDL_max(0, d->h - 16);
    float left = SDL_max(q->u0 * d->w, 3.0f), right = SDL_min(q->u1 * d->w, 14.0f);
    float y0 = SDL_max(q->v0 * d->h, top), y1 = SDL_min(q->v1 * d->h, top + 11);
    float xx[4], yy[4], u[4], v[4];
    if (right <= left || y1 <= y0 || q->u1 <= q->u0 || q->v1 <= q->v0) return;
    for (int k = 0; k < 4; k++) {
        float sx = k == 0 || k == 3 ? left : right, sy = k < 2 ? y0 : y1;
        float a = (sx / d->w - q->u0) / (q->u1 - q->u0);
        float b = (sy / d->h - q->v0) / (q->v1 - q->v0);
        xx[k] = ox + ((1-b)*((1-a)*q->x[0]+a*q->x[1]) + b*((1-a)*q->x[3]+a*q->x[2])) * scale;
        yy[k] = oy + ((1-b)*((1-a)*q->y[0]+a*q->y[1]) + b*((1-a)*q->y[3]+a*q->y[2])) * scale;
        u[k] = (sx - 3) / 11; v[k] = (sy - top) / 11;
    }
    MenuLightPaint(renderer, xx, yy, u, v, PortUiMenuLightTicks(), shade, white, q->alpha / 255.0f);
}

/* ---- HP ring (Re:CoM's player gauge, the user's pick 22/10) ---------------------------------------------------
   hd/sprites/gBtlHpRing.png is pl_gauge at 8 pixels a GBA pixel: a ring (green between radii 128 and 170 around
   RING_CX, RING_CY, open at the top right) that runs into a bar along the top. Re:CoM's own fill logic is in its
   executable, not in its data: this gauge fills with the game's HP, the bar's tip emptying first, then the ring back
   to its lower right end. The face in it is the cartridge's (its HD picture, with its expressions): the ring's baked
   face is cut out when it loads. The empty part is the same picture in dark grey. */
#define RING_CX 178.7f
#define RING_CY 179.5f
#define RING_RMID 149.0f
#define RING_HOLE 118.0f
#define RING_BAR_END 577.0f
#define RING_FACE_X 9.0f /* the ring's centre in the face frame's coordinates (GBA pixels) */
#define RING_FACE_Y 8.0f
static SDL_Texture *sRingFull, *sRingEmpty;
static int sRingTried, sRingRatio = -1;

static int RingLoad(void) {
    char file[PORT_HD_PATH_MAX];
    int w, h, n, k;
    unsigned char *px, *dark;
    SDL_Surface* sf;
    if (sRingFull)
        return 1;
    if (sRingTried || !sRenderer)
        return 0;
    sRingTried = 1;
    px = stbi_load(SpritePath(file, sizeof(file), "gBtlHpRing"), &w, &h, &n, 4);
    if (!px)
        return 0;
    for (k = 0; k < w * h; k++) {
        float dx = (k % w) * 592.0f / w - RING_CX, dy = (k / w) * 360.0f / h - RING_CY;
        float d = SDL_sqrtf(dx * dx + dy * dy) - RING_HOLE;
        /* the baked face: the game's own (HD) face shows there; a soft edge of a picture pixel and a half, not a
           cut that left the green's inner rim jagged (art review, 24/10) */
        if (d < 1.5f)
            px[k * 4 + 3] = d <= 0.0f ? 0 : (unsigned char)(px[k * 4 + 3] * d / 1.5f);
    }
    dark = SDL_malloc((size_t)w * h * 4);
    if (dark) {
        SDL_memcpy(dark, px, (size_t)w * h * 4);
        for (k = 0; k < w * h; k++) {
            unsigned char* c = dark + k * 4;
            /* the green: the empty track's dark grey; its antialiased rim too (yellow-green where it meets the black
               outline), which a stricter test left as a bright line along the grey (user report 27/10) */
            if (c[1] >= c[0] && c[1] > c[2] + 8)
                c[0] = c[1] = c[2] = (unsigned char)(28 + c[1] / 16);
        }
    }
    sf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4);
    if (sf) {
        sRingFull = SDL_CreateTextureFromSurface(sRenderer, sf);
        SDL_DestroySurface(sf);
    }
    sf = dark ? SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, dark, w * 4) : NULL;
    if (sf) {
        sRingEmpty = SDL_CreateTextureFromSurface(sRenderer, sf);
        SDL_DestroySurface(sf);
    }
    SDL_free(dark);
    stbi_image_free(px);
    /* drawn smaller than the picture: filtered, or its round edges show steps */
    if (sRingFull) SDL_SetTextureScaleMode(sRingFull, (SDL_ScaleMode)PortSmoothScaleMode());
    if (sRingEmpty) SDL_SetTextureScaleMode(sRingEmpty, (SDL_ScaleMode)PortSmoothScaleMode());
    if (!sRingFull || !sRingEmpty) {
        if (sRingFull) SDL_DestroyTexture(sRingFull);
        if (sRingEmpty) SDL_DestroyTexture(sRingEmpty);
        sRingFull = sRingEmpty = NULL;
        return 0;
    }
    return 1;
}

int PortHdHpRing(const void* faceTiles, const void* faceFrame, int ratio) {
    char file[PORT_HD_PATH_MAX];
    FILE* f;
    if (!HD_HUD_ON || !PortHdSpriteFind(faceTiles, faceFrame))
        return 0;
    if (!sRingFull) {
        if (sRingTried)
            return 0;
        f = fopen(SpritePath(file, sizeof(file), "gBtlHpRing"), "rb"); /* loaded when first drawn */
        if (!f)
            return 0;
        fclose(f);
    }
    sRingRatio = SDL_clamp(ratio, 0, 256);
    return 1;
}

/* GBA pixels the battle EXP line (btl_exp.c) goes down when the HD HP ring is in use: the ring reaches lower than the
   cartridge's gauge and covered the line's start ("SIG. NIVEL", user report 27/10). */
int PortHdHudExpDrop(void) {
    extern int PortHdGaugeShown(void);
    if (HD_HUD_ON && PortHdGaugeShown())
        /* Re:CoM's ring (port_hdlayout.c) ends at GBA y 35 on a shared canvas (4/3 larger, user report 26/11),
           29 on the HUD canvas; the line's ink starts 11 above its y */
        return gPortHudScale ? 8 : 9; /* HUD canvas: measured at 720p (PC), the ring reaches GBA y 35 there */
    return HD_HUD_ON && sRingFull ? 7 : 0;
}

/* GBA pixels the player's stocked cards and their total move while Re:CoM's gauge is drawn: its ring reaches
   x 38 and its bar y 9.5 on a shared canvas (28 and 7 on the HUD canvas, 3/4 of it), where the cartridge's stack
   starts at x 24 with its total's ink at y 6 (user report 26/11: the stack sat under the ring and the bar).
   axis 0 x, 1 y. */
/* GBA pixels the opponent's stocked cards and their total go down while Re:CoM's enemy bar is drawn: on a shared
   canvas its bar and "HP" reach y 11, where the total's ink starts at y 6 (user 26/11: the enemy's HUD too). */
int PortHdHudOpponentStockDrop(void) {
    extern int PortHdEnemyGaugeShown(void);
    if (!HD_HUD_ON || !PortHdEnemyGaugeShown() || gPortHudScale)
        return 0;
    return 6;
}

/* GBA pixels the opponent's stock total moves with Re:CoM's enemy bar on a shared canvas: under its stocked cards
   (they drop 6 under the bar and end about y 41), not at the top where the opponent's sleight name shows ("Tormenta",
   user 26/11); its x a little right, under the stack. axis 0 x, 1 y. */
int PortHdHudOpponentStockValueShift(int axis) {
    if (!PortHdHudOpponentStockDrop())
        return 0;
    return axis ? 33 : 12;
}

int PortHdHudStockShift(int axis) {
    extern int PortHdGaugeShown(void);
    if (!HD_HUD_ON || !PortHdGaugeShown())
        return 0;
    if (gPortHudScale) /* the HUD canvas (PC, measured at 720p: the ring reaches GBA x 34); the total's height is
                          PortHdStockValueTop's there */
        return axis == 1 ? 0 : axis == 2 ? 3 : 10;
    /* axis 2: the total alone, a little further right, clear of the third card's crown (user, 26/11) */
    return axis == 1 ? 6 : axis == 2 ? 6 : 19;
}

/* GBA x of the opponent's sleight name (card_friend_card.c draws it at 120, top centre). On the wide HUD canvas the
   opponent's stack docks right while the name stays centred, so a long name ran under the stack's total and first
   card (Axel's "Muro de fuego", user report 27/10). With the HD cards the name ends 2 pixels before the stack: its
   width is its sprite frame's (count, then attr0/attr1/attr2 per piece); the stack starts at its total's x
   (card_battle_riku.c: 184/172/160 for 1/2/3 cards), docked by the canvas' whole margin where the name gets half.
   GBA modes, and a canvas no wider than the cartridge, keep the cartridge's place. */
int PortHdHudStockNameX(int x, const uint16_t* frame, int stockCount) {
    static const uint8_t width[3][4] = { { 8, 16, 32, 64 }, { 16, 32, 32, 64 }, { 8, 8, 16, 32 } };
    int i, right = 0, stack, half = (gPortHudW - GBA_SCREEN_W) / 2;
    if (!HD_HUD_ON || !frame || stockCount < 1 || stockCount > 3 || half <= 0)
        return x;
    for (i = 0; i < frame[0]; i++) {
        const uint16_t* p = frame + 1 + i * 3;
        int shape = p[0] >> 14, px = (int16_t)(p[1] << 7) >> 7;
        if (shape < 3 && px + width[shape][p[1] >> 14] > right)
            right = px + width[shape][p[1] >> 14];
    }
    stack = 196 - 12 * stockCount + half;
    return x + right + 2 > stack ? stack - 2 - right : x;
}

/* A point of the ring picture, its centre placed at (cx, cy) on the screen, s screen pixels a picture pixel. */
static SDL_Vertex RingVertex(float px, float py, float cx, float cy, float s, SDL_FColor c) {
    SDL_Vertex v;
    v.position.x = cx + (px - RING_CX) * s;
    v.position.y = cy + (py - RING_CY) * s;
    v.tex_coord.x = px / 592.0f;
    v.tex_coord.y = py / 360.0f;
    v.color = c;
    return v;
}

static void RingDrawTo(SDL_Renderer* rr, SDL_Texture* full, SDL_Texture* empty, float cx, float cy, float s, SDL_FColor c) {
    static const int kQuad[6] = { 0, 1, 2, 0, 2, 3 };
    const float ringLen = 1.5f * SDL_PI_F * RING_RMID, barLen = RING_BAR_END - RING_CX;
    float filled = (ringLen + barLen) * sRingRatio / 256.0f, end;
    SDL_Vertex v[4], fan[40];
    int idx[3 * 38], n = 0, ni = 0, k, steps;
    /* the empty track whole, then the filled part over it */
    v[0] = RingVertex(0, 0, cx, cy, s, c);
    v[1] = RingVertex(592, 0, cx, cy, s, c);
    v[2] = RingVertex(592, 360, cx, cy, s, c);
    v[3] = RingVertex(0, 360, cx, cy, s, c);
    v[1].position.x += 0.01f; /* off the triangle path SDL's software renderer copies, and reads past (Quad) */
    v[1].position.y += 0.01f;
    SDL_RenderGeometry(rr, empty, v, 4, kQuad, 6);
    if (filled <= 0)
        return;
    /* the ring: a fan from its lower right end (angle 0), clockwise on the screen */
    end = SDL_min(filled, ringLen) / RING_RMID;
    steps = SDL_clamp((int)(end / 0.13f) + 1, 1, 37);
    fan[n++] = RingVertex(RING_CX, RING_CY, cx, cy, s, c);
    for (k = 0; k <= steps; k++) {
        float a = end * k / steps, r = 182.0f;
        fan[n++] = RingVertex(RING_CX + r * SDL_cosf(a), RING_CY + r * SDL_sinf(a), cx, cy, s, c);
        if (k > 0) {
            idx[ni++] = 0;
            idx[ni++] = n - 2;
            idx[ni++] = n - 1;
        }
    }
    SDL_RenderGeometry(rr, full, fan, n, idx, ni);
    /* the bar: the top right quarter, up to the HP's length */
    if (filled > ringLen) {
        float x = filled - ringLen >= barLen ? 592.0f : RING_CX + (filled - ringLen);
        v[0] = RingVertex(RING_CX, 0, cx, cy, s, c);
        v[1] = RingVertex(x, 0, cx, cy, s, c);
        v[2] = RingVertex(x, RING_CY, cx, cy, s, c);
        v[3] = RingVertex(RING_CX, RING_CY, cx, cy, s, c);
        v[1].position.x += 0.01f;
        v[1].position.y += 0.01f;
        SDL_RenderGeometry(rr, full, v, 4, kQuad, 6);
    }
}

static void RingDraw(float cx, float cy, float s, SDL_FColor c) {
    RingDrawTo(sRenderer, sRingFull, sRingEmpty, cx, cy, s, c);
}

#if defined(PORT_LINUX) && __STDC_HOSTED__
/* The HD title's parts (its logo pieces, the background behind them and its words: groups 2 and 7) overlap and stay
   put on the title screen: composed once into a premultiplied layer, cut into runs, and copied each frame while
   the same parts are drawn in the same places (about 6 ms a frame on GA36 with the HD logo). A part that moves,
   fades or is not yet at its drawn size leaves the frame to the usual drawing; the shimmering words (MenuLightName)
   are drawn as usual over the layer. covered[i]: the part is in the layer. */
#define PART_CACHE_MAX 64
static uint32_t* sPartLayer;
static uint16_t* sPartRuns;
static uint32_t sPartRowStart[481];
static int sPartX, sPartY, sPartW, sPartH, sPartCap;
static uint32_t sPartKey;
static unsigned sPartStat[8]; /* calls, hits, rebuilds, no: fade, kind, quad, size, few */
static uint64_t sPartTicks, sPartOther;
/* probe: only which parts it would hold (covered), its key and its box (x0, y0, x1, y1); nothing drawn or counted */
static int PartCacheDraw(SDL_Renderer* renderer, int layer, float ox, float oy, float scale, int darken, int brighten,
                         uint8_t* covered, int probe, uint32_t* keyOut, int* box) {
    if (!probe) sPartStat[0]++;
    typedef struct { const unsigned char* px; int pw, sx, sy, x0, y0, x1, y1; } Part;
    static Part part[PART_CACHE_MAX];
    static int off = -1;
    int n = 0, i, bx0 = 640, by0 = 480, bx1 = 0, by1 = 0;
    uint32_t key = 2166136261u;
    if (off < 0) off = SDL_getenv("KHCOM_HD_PART_CACHE_OFF") != NULL;
    /* the game's darkening (the SELECT menu over the title, fades) is applied when copying: refusing it drew every part
       again each frame and the title's menu ran slow (user, 27/11); a whitening still draws as usual */
    if (off || brighten > 0 || darken >= 16 || sDrawCount[layer] < 1 || sDrawCount[layer] > PART_CACHE_MAX)
        return probe ? 0 : (sPartStat[3]++, 0);
    for (i = 0; i < sDrawCount[layer]; i++) {
        const HdSpriteDraw* q = &sDraws[layer][i];
        const HdSpriteDef* d = &kHdSprites[q->id];
        HdSpriteState* st = &sState[q->id];
        covered[i] = 0;
        if (d->group == 7)
            continue; /* the title's words animate (their frames change): drawn as usual, over the layer */
        if (d->group != 2 || q->hudOwner || q->alpha != 255 || q->dark || q->white || !st->cpu)
            return probe ? 0 : (sPartStat[4]++, 0);
        if (q->y[0] != q->y[1] || q->x[0] != q->x[3] || q->x[1] != q->x[2] || q->y[2] != q->y[3] ||
            q->x[1] <= q->x[0] || q->y[3] <= q->y[0] || q->u1 <= q->u0 || q->v1 <= q->v0)
            return probe ? 0 : (sPartStat[5]++, 0);
        const float ew = scale * (q->x[1] - q->x[0]), eh = scale * (q->y[3] - q->y[0]);
        const int fw = (int)(ew / (q->u1 - q->u0) + 0.5f), fh = (int)(eh / (q->v1 - q->v0) + 0.5f);
        const unsigned char* px = NULL;
        if (st->cpuW == fw && st->cpuH == fh) px = st->cpu;
        else if (st->fit && st->fitW == fw && st->fitH == fh) px = st->fit;
        if (!px) return probe ? 0 : (sPartStat[6]++, 0); /* not yet at its size: the usual drawing makes the copy */
        Part* t = &part[n];
        int orgX, orgY;
        t->px = px; t->pw = fw;
        /* every piece of one picture from the picture's own corner, rounded once: rounding each piece's corner and
           its place in the picture apart shifted pieces a pixel against their neighbours (crooked lines across the
           logo's 8- and 32-pixel pieces at 640x480, x2.667: user, 27/11) */
        PieceOrigin(q, ox, oy, scale, &orgX, &orgY);
        t->sx = (int)SDL_roundf(q->u0 * fw); t->sy = (int)SDL_roundf(q->v0 * fh);
        t->x0 = orgX + t->sx; t->y0 = orgY + t->sy;
        t->x1 = orgX + (int)SDL_roundf(q->u1 * fw); t->y1 = orgY + (int)SDL_roundf(q->v1 * fh);
        t->x1 = SDL_min(t->x1, t->x0 + fw - t->sx); t->y1 = SDL_min(t->y1, t->y0 + fh - t->sy);
        {
            const int k[8] = { q->id, t->x0, t->y0, t->x1, t->y1, t->sx, t->sy, fw };
            for (int j = 0; j < 8; j++) { key ^= (uint32_t)k[j]; key *= 16777619u; }
            key ^= (uint32_t)(uintptr_t)px; key *= 16777619u;
        }
        bx0 = SDL_min(bx0, SDL_max(t->x0, 0)); by0 = SDL_min(by0, SDL_max(t->y0, 0));
        bx1 = SDL_max(bx1, SDL_min(t->x1, 640)); by1 = SDL_max(by1, SDL_min(t->y1, 480));
        covered[i] = 1;
        n++;
    }
    if (n < 1 || bx1 <= bx0 || by1 <= by0)
        return probe ? 0 : (sPartStat[7]++, 0);
    key ^= (uint32_t)(bx0 | bx1 << 10 | by0 << 20); key *= 16777619u;
    if (probe) {
        *keyOut = key;
        box[0] = bx0; box[1] = by0; box[2] = bx1; box[3] = by1;
        return 1;
    }
    if (sPartLayer && key == sPartKey) sPartStat[1]++; else sPartStat[2]++;
    if (!sPartLayer || key != sPartKey) {
        /* compose: premultiplied "over", the parts in their drawing order */
        const int w = bx1 - bx0, h = by1 - by0;
        if (w * h > sPartCap) {
            SDL_free(sPartLayer); SDL_free(sPartRuns);
            sPartLayer = (uint32_t*)SDL_malloc((size_t)w * h * 4);
            sPartRuns = (uint16_t*)SDL_malloc(((size_t)w * h + 512) * 2); /* at most a run a pixel, and one a row */
            sPartCap = sPartLayer && sPartRuns ? w * h : 0;
            if (!sPartCap) { sPartLayer = NULL; return 0; }
        }
        memset(sPartLayer, 0, (size_t)w * h * 4);
        for (i = 0; i < n; i++) {
            const Part* t = &part[i];
            const int cx0 = SDL_max(t->x0, bx0), cy0 = SDL_max(t->y0, by0), cx1 = SDL_min(t->x1, bx1), cy1 = SDL_min(t->y1, by1);
            for (int y = cy0; y < cy1; y++) {
                const unsigned char* in = t->px + ((size_t)(t->sy + y - t->y0) * t->pw + t->sx + cx0 - t->x0) * 4;
                uint32_t* out = sPartLayer + (size_t)(y - by0) * w + (cx0 - bx0);
                for (int x = cx0; x < cx1; x++, in += 4, out++) {
                    const unsigned a = in[3];
                    if (!a) continue;
                    unsigned r = in[0] * a, g = in[1] * a, b = in[2] * a; /* premultiplied */
                    r = (r + 1 + (r >> 8)) >> 8; g = (g + 1 + (g >> 8)) >> 8; b = (b + 1 + (b >> 8)) >> 8;
                    if (a == 255) { *out = 0xFF000000u | (r << 16) | (g << 8) | b; continue; }
                    const uint32_t d = *out;
                    const unsigned inv = 255 - a;
                    unsigned da = (d >> 24) * inv, dr = ((d >> 16) & 255) * inv, dg = ((d >> 8) & 255) * inv, db = (d & 255) * inv;
                    da = ((da + 1 + (da >> 8)) >> 8) + a; dr = ((dr + 1 + (dr >> 8)) >> 8) + r;
                    dg = ((dg + 1 + (dg >> 8)) >> 8) + g; db = ((db + 1 + (db >> 8)) >> 8) + b;
                    *out = (SDL_min(da, 255u) << 24) | (SDL_min(dr, 255u) << 16) | (SDL_min(dg, 255u) << 8) | SDL_min(db, 255u);
                }
            }
        }
        uint32_t nr = 0;
        for (int y = 0; y < h; y++) {
            const uint32_t* row = sPartLayer + (size_t)y * w;
            sPartRowStart[y] = nr;
            int x = 0;
            while (x < w) {
                const unsigned a = row[x] >> 24;
                const int kind = !a ? 0 : a == 255 ? 1 : 2;
                int e = x;
                while (e < w && e - x < 0x3FFF) {
                    const unsigned b = row[e] >> 24;
                    if ((!b ? 0 : b == 255 ? 1 : 2) != kind) break;
                    e++;
                }
                sPartRuns[nr++] = (uint16_t)(kind << 14 | (e - x));
                x = e;
            }
        }
        sPartX = bx0; sPartY = by0; sPartW = w; sPartH = h; sPartKey = key;
    }
    extern bool PortFbBlendPremulRuns(SDL_Renderer*, const uint32_t*, const uint16_t*, const uint32_t*, int, int, int, int,
                                      unsigned);
    return PortFbBlendPremulRuns(renderer, sPartLayer, sPartRuns, sPartRowStart, sPartW, sPartH, sPartX, sPartY,
                                 darken > 0 ? 256u - (unsigned)darken * 16u : 256u);
}

/* The HD title's still layer (port_main.c TitleStill): the frame as drawn up to the press-start bar, or up to the
   logo's cached parts when the bar is clear of them, kept whole and copied back while nothing that made it changes.
   This is the HD side of what made it: the illustration's draws and the copy they came from (only 1:1 from its
   exact copy, none being made), the bar's rows (drawn again each frame over the same pixels: opaque), the logo
   parts the cache holds, the fade, and where the picture is. 0: not kept. *parts: the layer holds the logo. */
static int sStillMode;   /* this frame: 0 or 4 none, 1 take the layer, 2 the layer is in the framebuffer, 3 check it */
#define STILL_SLOTS 4    /* port_main.c keeps as many */
static int sStillSlot;   /* this frame's layer */
static int sStillParts[STILL_SLOTS]; /* the kept layer holds the logo's parts */
static int sStillTaken;  /* taken (1) this frame; checked (2) */
static uint32_t sStillKey[STILL_SLOTS];
static int sArtExact;    /* the illustration's last drawing: 1:1 from an exact copy, no copy being made */
static int sStillBar[4]; /* the bar's box at the last key */
static uint32_t StillKey(float ox, float oy, float scale, int darken, int brighten, int* parts) {
    extern int PortHdGaugesDrawn(void);
    uint32_t key = 2166136261u;
#define STILL_MIX(v) do { key ^= (uint32_t)(v); key *= 16777619u; } while (0)
    union { float f; uint32_t u; } bits;
    int i, bar[4] = { 640, 480, 0, 0 };
    *parts = 0;
    if (!sArt || sArtCount < 1 || !sArtExact || sArtCpu.job || !gPortConfig.hdTitle)
        return 0;
    if (!gPortHudScale && HD_HUD_ON && PortHdGaugesDrawn())
        return 0; /* the shared HUD's gauges are drawn under the illustration */
    for (i = 0; i < sArtCount; i++) {
        const HdSpriteDraw* q = &sArtDraws[i];
        for (int k = 0; k < 4; k++) { bits.f = q->x[k]; STILL_MIX(bits.u); bits.f = q->y[k]; STILL_MIX(bits.u); }
        bits.f = q->u0; STILL_MIX(bits.u); bits.f = q->v0; STILL_MIX(bits.u);
        bits.f = q->u1; STILL_MIX(bits.u); bits.f = q->v1; STILL_MIX(bits.u);
        STILL_MIX(q->alpha | q->dark << 8 | q->white << 16);
    }
    STILL_MIX(sArtCount);
    STILL_MIX((uintptr_t)sArtCpu.cpu); STILL_MIX((uintptr_t)sArtCpu.fit); STILL_MIX(sArtCpu.fitW); STILL_MIX(sArtCpu.fitH);
    STILL_MIX((uintptr_t)sArtCpu.packed); STILL_MIX((uintptr_t)sArtCpu.packOf); STILL_MIX(sArtCpu.askW); STILL_MIX(sArtCpu.askH);
    bits.f = ox; STILL_MIX(bits.u); bits.f = oy; STILL_MIX(bits.u); bits.f = scale; STILL_MIX(bits.u);
    STILL_MIX(darken); STILL_MIX(brighten); STILL_MIX(sBarCount);
    for (i = 0; sBarCount && i < BAR_RUNS; i++) {
        if (!BAR_SLOT_USED(i)) continue;
        const BarRun* r = &sBar[i];
        const int y0 = (int)SDL_ceilf(oy + r->y * scale - 0.5f), y1 = (int)SDL_ceilf(oy + (r->y + 1) * scale - 0.5f);
        const int x0 = (int)SDL_floorf(ox + r->x0 * scale + 0.5f), x1 = (int)SDL_floorf(ox + (r->x0 + r->n) * scale + 0.5f);
        STILL_MIX(i); STILL_MIX(r->y); STILL_MIX(r->x0); STILL_MIX(r->n);
        if (x1 <= x0 || y1 <= y0) continue;
        bar[0] = SDL_min(bar[0], x0); bar[1] = SDL_min(bar[1], y0); bar[2] = SDL_max(bar[2], x1); bar[3] = SDL_max(bar[3], y1);
    }
    if (sDrawCount[0] <= PART_CACHE_MAX) {
        uint8_t covered[MAX_DRAWS];
        uint32_t partKey = 0;
        int box[4];
        /* the parts go in the layer only clear of the bar, which is drawn under them */
        if (PartCacheDraw(NULL, 0, ox, oy, scale, darken, brighten, covered, 1, &partKey, box) &&
            (bar[2] <= bar[0] || box[2] <= bar[0] || bar[2] <= box[0] || box[3] <= bar[1] || bar[3] <= box[1])) {
            *parts = 1;
            STILL_MIX(partKey);
        }
    }
    STILL_MIX(*parts);
    memcpy(sStillBar, bar, sizeof(sStillBar));
#undef STILL_MIX
    return key | 1u;
}

/* port_main.c: the HD side of the still layer's key, for the place and fade the frame would draw it at; equal to
   PortHdTitleStillKept() only if the kept layer is what the frame would draw */
uint32_t PortHdTitleStillKey(float ox, float oy, float scale, int darken, int brighten) {
    int parts;
    return StillKey(ox, oy, scale, darken, brighten, &parts);
}
uint32_t PortHdTitleStillKept(int slot) { return sStillKey[slot]; }
void PortHdTitleStillMode(int mode, int slot) { sStillMode = mode; sStillSlot = slot; sStillTaken = 0; }
int PortHdTitleStillTaken(void) { return sStillTaken; }
void PortHdTitleStillDrop(void) { SDL_memset(sStillKey, 0, sizeof(sStillKey)); }

/* At the layer's end in layer 0's drawing: keep it (mode 1) or compare it with the kept one (mode 3) */
static void StillTake(SDL_Renderer* renderer, uint32_t key, int parts) {
    extern bool PortFbStillSave(SDL_Renderer*, int);
    extern int PortFbStillCompare(SDL_Renderer*, int, const int*);
    if (sStillMode == 1) {
        sStillKey[sStillSlot] = 0;
        if (key && PortFbStillSave(renderer, sStillSlot)) {
            sStillKey[sStillSlot] = key; sStillParts[sStillSlot] = parts; sStillTaken = 1;
        }
    } else if (sStillMode == 3 && key && key == sStillKey[sStillSlot]) {
        const int differ = PortFbStillCompare(renderer, sStillSlot, sStillBar);
        sStillTaken = 2;
        if (differ)
            PortLog("title still check f=%u: %d pixels differ from the kept layer", PortFrameCount(), differ);
    }
}
#endif

void PortHdSpritesDraw(SDL_Renderer* renderer, int layer, float ox, float oy, float scale, int darken, int brighten) {
    int i;
    sRenderer = renderer;
    if ((unsigned)layer >= HD_LAYERS)
        return;
    /* no HUD canvas (a small panel: the HUD shares the world's): the gauges go in the world's pass, under its parts */
    const int sharedHud = layer == 0 && !gPortHudScale && HD_HUD_ON;
    /* there, Re:CoM's gauges sit lower in their box than the cartridge's: 3 of its pixels up, faces and ring with them */
    const float hudOy = sharedHud ? oy - 3.0f * scale : oy;
    /* and 4/3 larger from its top left corner (Sora's head as large as the cartridge's; Re:CoM's textures 1:1) */
    const float hudScale = sharedHud ? scale * 4.0f / 3.0f : scale;
    if (layer == 1 || sharedHud) { /* Re:CoM's HP gauge on the HUD canvas, under the cards */
        extern float gPortHdEnemyGaugeZoom;
        const int hudW = gPortHudW;
        if (sharedHud) gPortHudW = gPortScreen.width;
        static int gaugeLog = -1;
        if (gaugeLog < 0) gaugeLog = SDL_getenv("KHCOM_PIECE_LOG") != NULL;
        if (gaugeLog) SDL_FlushRenderer(renderer);
        const uint64_t g0 = SDL_GetPerformanceCounter();
        PortHdGaugeDraw(renderer, ox, hudOy, hudScale, 1.0f - (darken > 0 ? darken / 16.0f : 0.0f));
        /* on the small panel Re:CoM's thin enemy bar would read at half the cartridge's: 4/3 (the remaster texture pixel for pixel), from the same right edge */
        gPortHdEnemyGaugeZoom = sharedHud ? 4.0f / 3.0f : 1.0f; /* its texture 1:1 */
        if (gaugeLog) SDL_FlushRenderer(renderer);
        const uint64_t e0 = SDL_GetPerformanceCounter();
        PortHdEnemyGaugeDraw(renderer, ox, hudOy, scale, 1.0f - (darken > 0 ? darken / 16.0f : 0.0f));
        gPortHdEnemyGaugeZoom = 1.0f;
        gPortHudW = hudW;
        if (gaugeLog) {
            SDL_FlushRenderer(renderer);
            gPortQuadCount[7]++; /* of them, the enemy's */
            gPortQuadTicks[7] += SDL_GetPerformanceCounter() - e0;
            gPortQuadCount[6]++; /* the HP gauges */
            gPortQuadTicks[6] += SDL_GetPerformanceCounter() - g0;
        }
    }
    extern uint64_t gPortPiece[24];
    uint64_t _pt = SDL_GetPerformanceCounter();
#if defined(PORT_LINUX) && __STDC_HOSTED__
    const int still = layer == 0 ? sStillMode : 0; /* the HD title's still layer (StillKey) */
    int artExact = sArtCount > 0;
#define ART_EXACT() (artExact &= sQuadLastPath == 0 || sQuadLastPath == 1)
#else
    const int still = 0;
#define ART_EXACT() ((void)0)
#endif
    for (i = 0; layer == 0 && still != 2 && i < sArtCount && sArt; i++) { /* the title's illustration, under everything */
        const HdSpriteDraw* q = &sArtDraws[i];
        float shade = 1.0f - SDL_max(darken > 0 ? darken / 16.0f : 0.0f, q->dark / 255.0f);
        float white = SDL_max(brighten > 0 ? brighten / 16.0f : 0.0f, q->white / 255.0f);
        if (white < 1.0f) {
            Quad(sArt, q, ox, oy, scale, (SDL_FColor){ shade, shade, shade, q->alpha / 255.0f });
            ART_EXACT();
        }
        if (white > 0) {
            Quad(sArtWhite, q, ox, oy, scale, (SDL_FColor){ 1, 1, 1, q->alpha / 255.0f * white });
            ART_EXACT();
        }
    }
#undef ART_EXACT
#if defined(PORT_LINUX) && __STDC_HOSTED__
    if (layer == 0 && still != 2)
        sArtExact = artExact && sArt && !sArtCpu.job;
#endif
    gPortPiece[6] += SDL_GetPerformanceCounter() - _pt; _pt = SDL_GetPerformanceCounter();
    if (layer == 0 && sBarCount)
        BarDraw(renderer, ox, oy, scale, 1.0f - (darken > 0 ? darken / 16.0f : 0.0f));
    gPortPiece[7] += SDL_GetPerformanceCounter() - _pt; _pt = SDL_GetPerformanceCounter();
    uint8_t covered[MAX_DRAWS];
    int partCached = 0;
#if defined(PORT_LINUX) && __STDC_HOSTED__
    uint32_t stillKey = 0;
    int stillParts = 0;
    if (still == 1 || still == 3) {
        stillKey = StillKey(ox, oy, scale, darken, brighten, &stillParts);
        if (!stillParts)
            StillTake(renderer, stillKey, 0); /* the logo's parts are drawn over it each frame */
    }
    if (still == 2 && sStillParts[sStillSlot]) {
        /* the layer holds the logo's parts: only which they are */
        uint32_t partKey;
        int box[4];
        partCached = PartCacheDraw(renderer, layer, ox, oy, scale, darken, brighten, covered, 1, &partKey, box);
    } else if (layer != 1 && PortHdWordsOn() && sDrawCount[layer] <= PART_CACHE_MAX) { /* shared HUD too: only title parts qualify */
        const uint64_t t0 = SDL_GetPerformanceCounter();
        partCached = PartCacheDraw(renderer, layer, ox, oy, scale, darken, brighten, covered, 0, NULL, NULL);
        sPartTicks += SDL_GetPerformanceCounter() - t0;
        static int partLog = -1;
        if (partLog < 0) partLog = SDL_getenv("KHCOM_PIECE_LOG") != NULL;
        if (partLog && sPartStat[0] % 100 == 0) {
            PortLog("probe partcache calls %u hits %u rebuilds %u no: fade %u kind %u quad %u size %u few %u | cache %.2f other %.2f ms/call | draws %d",
                    sPartStat[0], sPartStat[1], sPartStat[2], sPartStat[3], sPartStat[4], sPartStat[5], sPartStat[6], sPartStat[7],
                    sPartTicks / 1e8, sPartOther / 1e8, sDrawCount[layer]);
            SDL_memset(sPartStat, 0, sizeof(sPartStat)); sPartTicks = sPartOther = 0;
        }
    }
    if ((still == 1 || still == 3) && stillParts)
        StillTake(renderer, partCached ? stillKey : 0, 1);
    const uint64_t tOther = SDL_GetPerformanceCounter();
#endif
    for (i = 0; i < sDrawCount[layer]; i++) {
        const HdSpriteDraw* q = &sDraws[layer][i];
        HdSpriteState* st = &sState[q->id];
        if (partCached && covered[i]) { st->lastUsed = PortFrameCount(); continue; }
        if (sWorldBlendFallback && kHdSprites[q->id].group == 4) continue;
        if (q->hudOwner) continue;
        /* the game's brightness fade (BLDY) and the part's palette fade, whichever is further */
        float shade = 1.0f - SDL_max(darken > 0 ? darken / 16.0f : 0.0f, q->dark / 255.0f);
        float white = SDL_max(brighten > 0 ? brighten / 16.0f : 0.0f, q->white / 255.0f);
        if (!st->image && !LoadThisFrame(q->id))
            continue;
        st->lastUsed = PortFrameCount();
        const int face = SDL_strstr(kHdSprites[q->id].name, "FaceTiles") != NULL;
        const float qy = sharedHud && face ? hudOy : oy, qs = sharedHud && face ? hudScale : scale;
        if ((layer == 1 || sharedHud) && sRingRatio >= 0 && SDL_strstr(kHdSprites[q->id].name, "FaceTiles") && RingLoad()) {
            /* the HP ring behind the face: the face frame's origin from this part's corner and its place in the
               picture (faces are drawn unturned) */
            const HdSpriteDef* d = &kHdSprites[q->id];
            float fx = q->x[0] - (q->u0 * d->w + d->x0), fy = q->y[0] - (q->v0 * d->h + d->y0);
            static int ringLog = -1;
            if (ringLog < 0) ringLog = SDL_getenv("KHCOM_PIECE_LOG") != NULL;
            if (ringLog) SDL_FlushRenderer(renderer);
            const uint64_t r0 = SDL_GetPerformanceCounter();
            RingDraw(ox + (fx + RING_FACE_X) * qs, qy + (fy + RING_FACE_Y) * qs, qs / 8.0f,
                     (SDL_FColor){ shade, shade, shade, q->alpha / 255.0f });
            if (ringLog) {
                SDL_FlushRenderer(renderer);
                gPortQuadCount[3]++; /* slot 3 (raster, unused here): the HP ring */
                gPortQuadTicks[3] += SDL_GetPerformanceCounter() - r0;
            }
            sRingRatio = -1; /* once a frame, behind its first face part */
        }
        /* At full white the coloured base must not remain under its own
         * translucent white copy: AA edges otherwise retain A*(1-A) colour. */
        if (white < 1.0f)
            Quad(st->image, q, ox, qy, qs, (SDL_FColor){ shade, shade, shade, q->alpha / 255.0f });
        if (white > 0)
            Quad(st->white, q, ox, qy, qs, (SDL_FColor){ 1, 1, 1, q->alpha / 255.0f * white });
        if (kHdSprites[q->id].group == 7 && MenuLightName(kHdSprites[q->id].name))
            SpriteMenuLight(renderer, q, ox, oy, scale, shade, white);
        if (q->u0 <= 0.0f && SDL_strstr(kHdSprites[q->id].name, "PremireChanceTitle")) {
            /* Bonus Elite's banner starts at the cartridge screen's left edge, over a black band (the other menus'
               banners sit on a band of their own colour that the wide view carries on): its first column goes on to
               the window's edge, so the banner is not cut short (user, 24/10) */
            HdSpriteDraw edge = *q;
            float left = -ox / scale;
            if (left < q->x[0] - 0.5f) {
                edge.x[1] = q->x[0]; edge.x[2] = q->x[3];
                edge.x[0] = edge.x[3] = left;
                edge.y[1] = q->y[0]; edge.y[2] = q->y[3];
                edge.u1 = edge.u0 + 0.25f / kHdSprites[q->id].w; /* a quarter of a cartridge pixel */
                if (white < 1.0f)
                    Quad(st->image, &edge, ox, oy, scale, (SDL_FColor){ shade, shade, shade, q->alpha / 255.0f });
                if (white > 0)
                    Quad(st->white, &edge, ox, oy, scale, (SDL_FColor){ 1, 1, 1, q->alpha / 255.0f * white });
            }
        }
    }
    gPortPiece[8] += SDL_GetPerformanceCounter() - _pt;
#if defined(PORT_LINUX) && __STDC_HOSTED__
    sPartOther += SDL_GetPerformanceCounter() - tOther;
#endif
}

/* The original draws base -> affine fill/full cap -> counter. The fill remains the game's own tiles,
   palette, matrix and animation; drawing every HD part before the native overlay hid the counter under it. */
void PortHdSpritesHudFront(SDL_Renderer* renderer, float ox, float oy, float scale, int darken, int brighten) {
    int i;
    sRenderer = renderer;
    if (scale <= 0) return;
    for (i = 0; i < sDrawCount[1]; i++) {
        const HdSpriteDraw* q = &sDraws[1][i];
        HdSpriteState* st = &sState[q->id];
        int k, x, y, left, top, right, bottom;
        float l = q->x[0], r = l, t = q->y[0], b = t;
        float shade, white;
        if (!q->hudOwner || (!st->image && !LoadThisFrame(q->id))) continue;
        st->lastUsed = PortFrameCount();
        for (k = 1; k < 4; k++) {
            l = SDL_min(l, q->x[k]); r = SDL_max(r, q->x[k]);
            t = SDL_min(t, q->y[k]); b = SDL_max(b, q->y[k]);
        }
        left = SDL_max(0, (int)SDL_floorf(l)); right = SDL_min(gPortHudW, (int)SDL_ceilf(r));
        top = SDL_max(0, (int)SDL_floorf(t)); bottom = SDL_min(gPortHudH, (int)SDL_ceilf(b));
        shade = 1.0f - SDL_max(darken > 0 ? darken / 16.0f : 0.0f, q->dark / 255.0f);
        white = SDL_max(brighten > 0 ? brighten / 16.0f : 0.0f, q->white / 255.0f);
        for (y = top; y < bottom; y++) {
            x = left;
            while (x < right) {
                int start;
                SDL_Rect clip;
                while (x < right && !PortPpuHudSpriteVisible(q->hudOwner - 1, x, y)) x++;
                start = x;
                while (x < right && PortPpuHudSpriteVisible(q->hudOwner - 1, x, y)) x++;
                if (x == start) continue;
                clip = (SDL_Rect){(int)(ox + start * scale), (int)(oy + y * scale),
                                  (int)((x - start) * scale), (int)scale};
                SDL_SetRenderClipRect(renderer, &clip);
                if (white < 1.0f)
                    Quad(st->image, q, ox, oy, scale, (SDL_FColor){shade, shade, shade, q->alpha / 255.0f});
                if (white > 0)
                    Quad(st->white, q, ox, oy, scale, (SDL_FColor){1, 1, 1, q->alpha / 255.0f * white});
            }
        }
    }
    SDL_SetRenderClipRect(renderer, NULL);
}

/* How far a palette is faded to black (*dark) or white (*white), 0..255, from its original: the game's fades
   (engine.c FadeUpdate) scale it (c = o (1 - f)), take a step off every channel (FADE_MODE_BLACK: c = o - a), add one
   (FADE_MODE_ADD_WHITE: c = o + a) or raise every channel to one (FADE_MODE_WHITE: c = max(o, a)); any of them is
   recognised, and its share of the way (the channels' sum) is what the HD pictures follow. */
static int FadeFits(const uint16_t* original, const volatile uint16_t* current, int count, int kind, int f, int a) {
    int i, k, err = 0;
    for (i = 1; i < count; i++)
        for (k = 0; k < 15; k += 5) {
            int o = (original[i] >> k) & 31, c = (current[i] >> k) & 31, e;
            switch (kind) {
            case 0: e = o * (256 - f) / 256; break;           /* scaled to black */
            case 1: e = SDL_max(0, o - a); break;              /* a step off */
            case 2: e = o + (31 - o) * f / 256; break;         /* scaled to white */
            case 3: e = SDL_min(31, o + a); break;             /* a step on */
            default: e = SDL_max(o, a); break;                 /* raised to a */
            }
            err += SDL_abs(c - e);
        }
    return err <= 2 * 3 * (count - 1);
}

void PortPaletteFade(const uint16_t* original, const volatile uint16_t* current, int count, int* dark, int* white) {
    int i, so = 0, sc = 0, room = 0, k, step = 0, top = 0;
    *dark = *white = 0;
    if (!original || count < 2)
        return;
    for (i = 1; i < count; i++) /* entry 0 is transparent */
        for (k = 0; k < 15; k += 5) {
            int o = (original[i] >> k) & 31, c = (current[i] >> k) & 31;
            so += o;
            sc += c;
            room += 31 - o;
            if (c > 0 && o - c > step) step = o - c; /* the step a black fade took (where it left something) */
            if (c - o > top) top = c - o;            /* ... a white one added */
        }
    if (sc < so && so > 0) {
        int f = 256 * (so - sc) / so; /* c = o (1 - f) */
        if (step == 0) step = 31;     /* everything at black */
        if (f > 6 && (FadeFits(original, current, count, 0, f, 0) || FadeFits(original, current, count, 1, 0, step)))
            *dark = SDL_min(f, 255);
    } else if (sc > so && room > 0) {
        int f = 256 * (sc - so) / room, a; /* c = o + (31 - o) f */
        a = 31; /* FADE_MODE_WHITE's level: the lowest channel left */
        for (i = 1; i < count; i++)
            for (k = 0; k < 15; k += 5)
                a = SDL_min(a, (current[i] >> k) & 31);
        if (f > 6 && (FadeFits(original, current, count, 2, f, 0) || FadeFits(original, current, count, 3, 0, top) ||
                      FadeFits(original, current, count, 4, 0, a)))
            *white = SDL_min(f, 255);
    }
}

/* Renderer gone (or the HD files re-imported): drop the textures and look the files up again. */
void PortHdSpritesShutdown(void) {
    int i;
    PreloadStop();
    MenuLightRelease();
    if (sJiminyForeground) SDL_DestroyTexture(sJiminyForeground);
    sJiminyForeground = NULL;
    if (sRingFull) SDL_DestroyTexture(sRingFull);
    if (sRingEmpty) SDL_DestroyTexture(sRingEmpty);
    sRingFull = sRingEmpty = NULL;
    sRingTried = 0;
    for (i = 0; i < HD_SPRITE_COUNT; i++) {
        Unload(i);
        sState[i].present = 0;
    }
    if (sArt) SDL_DestroyTexture(sArt);
    if (sArtWhite) SDL_DestroyTexture(sArtWhite);
    sArt = sArtWhite = NULL;
    CpuFree(&sArtCpu);
    CpuFree(&sArtFull);
    CpuFree(&sArtFinal);
    memset(sBarRowN, 0, sizeof(sBarRowN));
    sArtTried = sArtW = sArtH = sArtCount = sBarCount = 0;
    SDL_memset(sDrawCount, 0, sizeof(sDrawCount));
    sRenderer = NULL;
}
