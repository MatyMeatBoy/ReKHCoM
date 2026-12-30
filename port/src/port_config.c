/*
 * Settings, stored as key=value lines in kh_com.ini next to the executable.
 */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include "port/port.h"
#include "port/port_embedded_assets.h"
#include "port/port_aspect.h"
#include "port/port_hd_media.h"
#ifndef PORT_PS5_GUEST
#include "port/port_device_profile_host.h"
#endif

PortConfig gPortConfig = {
    PORT_VIEW_AUTO,     /* viewMode */
    PORT_ZOOM_DEFAULT,   /* zoom: x4 */
    PORT_SCALE_INTEGER, /* scaleMode */
    PORT_FILTER_NEAREST, /* filter */
    0,                  /* fullscreen */
    1,                  /* vsync */
    1,                  /* hudSize */
    1,                  /* narrowFit */
    0,                  /* scanlines */
    0,                  /* colorCorrection */
    1,                  /* frameSkip: a late frame is not drawn, the logic stays exact (test_frameskip.py) */
    0,                  /* showFps */
    4,                  /* windowScale */
    0,                  /* fullscreenWidth: 0 = the desktop's resolution */
    0,                  /* fullscreenHeight */
    100,                /* masterVolume */
    100,                /* musicVolume */
    100,                /* sfxVolume */
    1,                  /* dodgeButton */
    1,                  /* stockButton */
    0,                  /* hdText */
    0,                  /* hdFont: KHMenu */
    8,                  /* cardHudRaise */
    0,                  /* experimental unstock: off by default */
    1,                  /* saveBank */
#ifdef PORT_HD2D
    1,                  /* hd2d: on in the alternative HD-2D build */
#else
    0,                  /* hd2d (experimental) */
#endif
    0,                  /* smoothAudio (experimental) */
    0,                  /* ps2Mode (experimental) */
    0,                  /* ps2Difficulty (experimental) */
    0,                  /* ps2FastText (experimental) */
    0,                  /* hdHud: pending, forced off (see PortConfigLoad) */
    0,                  /* aspect: fill the window */
    0,                  /* integerZoom: legacy key, not shown in the UI */
    {
        { SDLK_X, SDLK_K },             /* A */
        { SDLK_Z, SDLK_J },             /* B */
        { SDLK_A, 0 },                  /* L */
        { SDLK_S, 0 },                  /* R */
        { SDLK_RETURN, 0 },             /* Start */
        { SDLK_BACKSPACE, SDLK_RSHIFT }, /* Select */
        { SDLK_UP, SDLK_W },            /* Up */
        { SDLK_DOWN, 0 },               /* Down */
        { SDLK_LEFT, 0 },               /* Left */
        { SDLK_RIGHT, 0 },              /* Right */
        { SDLK_D, 0 },                  /* stock (L + R) */
        { SDLK_C, 0 },                  /* dodge roll */
        { SDLK_V, 0 },                  /* experimental return stocked cards */
    },
    {
        SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
        SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_BACK,
        SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
        SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_WEST,
        SDL_GAMEPAD_BUTTON_RIGHT_STICK,
    },
};

#define CONFIG_VERSION PORT_ZOOM_CONFIG_VERSION

int gPortSceneFraming = 1;
static int sConfigVersion;
/* a settings file from before the graphics modes (no graphics_mode line): the player's own settings, which "GBA
   enhanced" keeps as they are when the first start asks for a mode */
static int sUpgradedSettings;
static char sDataPath[768];

void PortConfigSetDataPath(const char* path) {
    SDL_snprintf(sDataPath, sizeof(sDataPath), "%s/", path);
}

typedef struct Key {
    const char* name;
    int* value;
    int min;
    int max;
} Key;

static const Key sKeys[] = {
    { "config_version", &sConfigVersion, 0, 1000 },
    { "view_mode", &gPortConfig.viewMode, 0, PORT_VIEW_COUNT - 1 },
    { "crt_output", &gPortConfig.crtOutput, 0, 3 },
    { "zoom", &gPortConfig.zoom, 0, PORT_ZOOM_LEVELS },
    { "scene_framing", &gPortSceneFraming, 0, 2 },
    { "experimental_battle_zoom", &gPortConfig.battleZoom, 0, PORT_ZOOM_LEVELS },
    { "cheat_unlock_riku", &gPortConfig.cheatUnlockRiku, 0, 1 },
    { "cheat_one_hit", &gPortConfig.cheatOneHit, 0, 1 },
    { "cheat_infinite_hp", &gPortConfig.cheatInfiniteHp, 0, 1 },
    { "cheat_savestates", &gPortConfig.cheatSaveStates, 0, 1 },
    { "experimental_save_point_slot_select", &gPortConfig.savePointSlotSelect, 0, 1 },
    { "experimental_hide_touch_controls", &gPortConfig.hideTouchControls, 0, 2 },
    { "touch_theme", &gPortConfig.touchTheme, 0, 2 },
    { "touch_dpad_x", &gPortConfig.touchPos[0][0], -900, 900 },
    { "touch_dpad_y", &gPortConfig.touchPos[0][1], -900, 900 },
    { "touch_l_x", &gPortConfig.touchPos[1][0], -900, 900 },
    { "touch_l_y", &gPortConfig.touchPos[1][1], -900, 900 },
    { "touch_r_x", &gPortConfig.touchPos[2][0], -900, 900 },
    { "touch_r_y", &gPortConfig.touchPos[2][1], -900, 900 },
    { "touch_face_x", &gPortConfig.touchPos[3][0], -900, 900 },
    { "touch_face_y", &gPortConfig.touchPos[3][1], -900, 900 },
    { "touch_select_x", &gPortConfig.touchPos[4][0], -900, 900 },
    { "touch_select_y", &gPortConfig.touchPos[4][1], -900, 900 },
    { "touch_start_x", &gPortConfig.touchPos[5][0], -900, 900 },
    { "touch_start_y", &gPortConfig.touchPos[5][1], -900, 900 },
    { "touch_menu_x", &gPortConfig.touchPos[6][0], -900, 900 },
    { "touch_menu_y", &gPortConfig.touchPos[6][1], -900, 900 },
    { "undub", &gPortConfig.undub, 0, 1 },
    { "integer_zoom", &gPortConfig.integerZoom, 0, 1 },
    { "scale_mode", &gPortConfig.scaleMode, 0, PORT_SCALE_COUNT - 1 },
    { "filter", &gPortConfig.filter, 0, PORT_FILTER_COUNT - 1 },
    { "fullscreen", &gPortConfig.fullscreen, 0, 1 },
    { "vsync", &gPortConfig.vsync, 0, 2 },
    { "hud_size", &gPortConfig.hudSize, 0, 2 },
    { "narrow_fit", &gPortConfig.narrowFit, 1, 1 },
    { "lcd_grid", &gPortConfig.lcdGrid, 0, 100 },
    { "scanlines", &gPortConfig.scanlines, 0, 100 },
    { "color_correction", &gPortConfig.colorCorrection, 0, 1 },
    { "hide_title_hint", &gPortConfig.hideTitleHint, 0, 1 },
    { "show_fps", &gPortConfig.showFps, 0, 1 },
    { "experimental_frame_skip", &gPortConfig.frameSkip, 0, 1 },
    { "window_scale", &gPortConfig.windowScale, 1, 8 },
    { "fullscreen_width", &gPortConfig.fullscreenWidth, 0, 16384 },
    { "fullscreen_height", &gPortConfig.fullscreenHeight, 0, 16384 },
    { "master_volume", &gPortConfig.masterVolume, 0, 100 },
    { "music_volume", &gPortConfig.musicVolume, 0, 100 },
    { "sfx_volume", &gPortConfig.sfxVolume, 0, 100 },
    { "dodge_button", &gPortConfig.dodgeButton, 0, 1 },
    { "stock_button", &gPortConfig.stockButton, 0, 1 },
    { "pad_layout", &gPortConfig.padLayout, 0, 2 },
    { "controller_prompts", &gPortConfig.controllerPrompts, 0, 4 },
    { "discord_presence", &gPortConfig.discordPresence, 0, 1 },
    { "net_stats", &gPortConfig.netStats, 0, 1 },
    { "net_delay", &gPortConfig.netDelay, 0, 8 },
    { "hd_movies", &gPortConfig.hdMovies, 0, 1 },
#if defined(__ANDROID__) || defined(PORT_ANDROID64)
    { "hd_software_h264", &gPortConfig.hdSoftwareH264, 0, 1 },
#endif
    { "hd_media_language", &gPortConfig.hdMediaLanguage, 0, 2 },
    { "hd_music", &gPortConfig.hdMusic, 0, 1 },
    { "hd_scenes", &gPortConfig.hdScenes, 0, 1 },
    { "hd_subtitles", &gPortConfig.hdSubtitles, 0, 1 },
    { "hd_cards", &gPortConfig.hdCards, 0, 1 },
    { "hd_title", &gPortConfig.hdTitle, 0, 1 },
    { "experimental_title_brightness", &gPortConfig.titleBrightnessButton, 0, 1 },
    { "graphics_mode", &gPortConfig.graphicsMode, 0, PORT_MODE_COUNT - 1 },
    { "graphics_mode_applied", &gPortConfig.graphicsModeApplied, 0, PORT_MODE_COUNT - 1 },
    { "gba_border", &gPortConfig.gbaBorder, 0, 3 },
    { "invert_card_scroll", &gPortConfig.invertCardScroll, 0, 1 },
    { "game_language", &gPortConfig.gameLanguage, 0, 5 },
    { "experimental_moogle_notice", &gPortConfig.moogleNotice, 0, 1 },
    { "experimental_gold_premium", &gPortConfig.goldPremium, 0, 1 },
    { "debug_gba_map_logic", &gPortConfig.gbaMapLogic, 0, 2 },
    { "experimental_unstock", &gPortConfig.unstockButton, 0, 1 },
    { "hd_text", &gPortConfig.hdText, 0, 1 },
    { "hd_font", &gPortConfig.hdFont, 0, 2 },
    { "card_hud_raise", &gPortConfig.cardHudRaise, 0, 16 },
    { "save_bank", &gPortConfig.saveBank, 1, PORT_SAVE_BANKS },
    { "hd2d", &gPortConfig.hd2d, 0, 1 },
    { "smooth_audio", &gPortConfig.smoothAudio, 0, 2 },
    { "ps2_mode", &gPortConfig.ps2Mode, 0, 1 },
    { "ps2_difficulty", &gPortConfig.ps2Difficulty, 0, 2 },
    { "ps2_fast_text", &gPortConfig.ps2FastText, 0, 1 },
    { "hd_hud", &gPortConfig.hdHud, 0, 1 },
    { "aspect", &gPortConfig.aspect, 0, PORT_ASPECT_COUNT - 1 },
    { "hd_hud_pack", &gPortConfig.hdHudPack, 0, 1 },
    { "credito_intro", &gPortConfig.introCredit, 0, 1 },
    { "achievement_notices", &gPortConfig.achievementNotices, 0, 3 },
    { "assets_seen", &gPortConfig.assetsSeen, -1, (1 << PORT_ASSET_COUNT) - 1 },
#define BIND(name, act)                                                           { "kb_" name, &gPortConfig.keys[act][0], 0, 0x7FFFFFFF },                     { "kb_" name "_2", &gPortConfig.keys[act][1], 0, 0x7FFFFFFF },                { "pad_" name, &gPortConfig.pad[act], -1, PORT_PAD_BINDING_MAX }
    BIND("a", PORT_ACT_A), BIND("b", PORT_ACT_B), BIND("l", PORT_ACT_L), BIND("r", PORT_ACT_R),
    BIND("start", PORT_ACT_START), BIND("select", PORT_ACT_SELECT), BIND("up", PORT_ACT_UP),
    BIND("down", PORT_ACT_DOWN), BIND("left", PORT_ACT_LEFT), BIND("right", PORT_ACT_RIGHT),
    BIND("stock", PORT_ACT_STOCK), BIND("dodge", PORT_ACT_DODGE),
    BIND("unstock", PORT_ACT_UNSTOCK),
#undef BIND
};

#ifdef __EMSCRIPTEN__
/* The browser uses the same bounded settings and persistence as Options.
   SRAM banks are selected before starting, never switched beneath a game. */
EMSCRIPTEN_KEEPALIVE int PortWebOption(const char* name, int value, int write) {
    size_t i;
    for (i = 0; i < sizeof(sKeys) / sizeof(sKeys[0]); i++) {
        if (SDL_strcmp(name, sKeys[i].name)) continue;
        if (write) {
            if (!SDL_strcmp(name, "save_bank") || !SDL_strcmp(name, "config_version")) return -1;
            *sKeys[i].value = SDL_clamp(value, sKeys[i].min, sKeys[i].max);
            PortConfigSave();
        }
        return *sKeys[i].value;
    }
    return -1;
}
#endif

int PortSaveSlotSelectEnabled(void) {
    return gPortConfig.savePointSlotSelect != 0;
}

/* This is a title permission, not a fabricated story-completion flag. */
int PortRikuAvailable(int soraCleared) {
    return soraCleared != 0 || gPortConfig.cheatUnlockRiku != 0;
}

static char* Trim(char* s) {
    char* e;

    while (SDL_isspace((unsigned char)*s))
        s++;
    e = s + SDL_strlen(s);
    while (e > s && SDL_isspace((unsigned char)e[-1]))
        *--e = 0;
    return s;
}

const char* PortConfigPath(const char* name) {
    static char paths[4][1024];
    static int next;
    const char* base = sDataPath[0] ? sDataPath : SDL_GetBasePath();
    char* out = paths[next++ & 3];

    SDL_snprintf(out, 1024, "%s%s", base ? base : "", name);
    return out;
}

/* The badge atlas also lives in the executable, so the achievement badges show
   wherever the file is missing (development builds, console data folders). */
static const unsigned char sBadgesPng[] = {
#include "port/badges_png.inc"
};

/* A file shipped with the game (e.g. "assets/achievements/badges.png"): the data
   folder, then the executable's folder, then the package itself (Android's APK
   assets and the web build's embedded files, stored without "assets/"), then the
   copy built in for the badges. Free with SDL_free. */
void* PortLoadAsset(const char* name, size_t* size) {
    const char* base = SDL_GetBasePath();
    char path[1024];
    void* data = SDL_LoadFile(PortConfigPath(name), size);

    if (!data && base) {
        SDL_snprintf(path, sizeof(path), "%s%s", base, name);
        data = SDL_LoadFile(path, size);
    }
    if (!data && SDL_strncmp(name, "assets/", 7) == 0)
        data = SDL_LoadFile(name + 7, size);
    if (!data) {
        size_t embeddedSize = 0;
        const void* embedded = PortEmbeddedAssetData(name, &embeddedSize);
        if (embedded && embeddedSize < (size_t)-1 && (data = SDL_malloc(embeddedSize + 1)) != NULL) {
            SDL_memcpy(data, embedded, embeddedSize);
            ((unsigned char*)data)[embeddedSize] = 0;
            if (size) *size = embeddedSize;
            PortLog("core asset: embedded %s (%u bytes)", name, (unsigned)embeddedSize);
        }
    }
    if (!data && SDL_strcmp(name, "assets/achievements/badges.png") == 0 &&
        (data = SDL_malloc(sizeof(sBadgesPng))) != NULL) {
        SDL_memcpy(data, sBadgesPng, sizeof(sBadgesPng));
        if (size) *size = sizeof(sBadgesPng);
    }
    return data;
}

void PortConfigView(int mode, int* w, int* h) {
    switch (mode) {
        case PORT_VIEW_ORIGINAL:
            *w = 240;
            *h = 160;
            break;
        case PORT_VIEW_WIDE:
            *w = 284;
            *h = 160;
            break;
        case PORT_VIEW_MAXIMUM:
            *w = 384;
            *h = 216;
            break;
        case PORT_VIEW_CRT: /* 4:3, the 240 lines of a CRT (#202) */
            *w = 320;
            *h = 240;
            break;
        default:
            *w = 320;
            *h = 180;
            break;
    }
}

/* Match the v1.4 numeric labels: xN means N output pixels per GBA pixel.
 * The classic preset uses v1.4's exact fourth-step formula. */
static int sZoomOutW = 1920, sZoomOutH = 1080;
#define ZOOM_PIXEL_BUDGET (640 * 360 * 5 / 4)
int PortConfigZoomId(int level) {
    return PortZoomNormalize(level, 1, sZoomOutW, sZoomOutH);
}
int PortConfigZoomNext(int level, int dir) {
    return PortZoomStep(level, dir, 1, sZoomOutW, sZoomOutH);
}
int PortConfigBattleZoomNext(int level, int dir) {
    int index = level ? PortZoomIndex(level, 1, sZoomOutW, sZoomOutH) + 1 : 0;
    index = SDL_clamp(index + dir, 0, PortZoomCount(1, sZoomOutW, sZoomOutH));
    return index ? PortZoomAt(index - 1, 1, sZoomOutW, sZoomOutH) : 0;
}
float PortConfigZoomScaleF(int level) {
    return PortConfigZoomId(level) * 0.5f;
}
int PortConfigZoomScale(int level) {
    return (int)PortConfigZoomScaleF(level);
}
int PortConfigZoomExact(int level) {
    return !(PortConfigZoomId(level) & 1);
}

int PortConfigZoomHeavy(int level) {
    float f = PortConfigZoomScaleF(level);
    return (sZoomOutW / f) * (sZoomOutH / f) > ZOOM_PIXEL_BUDGET;
}

float gPortAutoScaleF; /* the Auto view's exact pixel scale (may be fractional) */

float PortConfigMenuScaleF(int outW, int outH) {
    /* On the 640x480 handheld, a 320x240 canvas gives the options menu
       integer 2x pixels and larger text. Its list already scrolls to fit. */
    if (PortFixed480p() && outW == 640 && outH == 480) {
        static int handheld2x = -1;
        if (handheld2x < 0) handheld2x = SDL_getenv("KHCOM_GA36_OPTIONS_2X") != NULL;
        if (handheld2x) return 2.0f;
    }
    return SDL_max(outH / 320.0f, SDL_max(outW / (float)PORT_MAX_W, outH / (float)PORT_MAX_H));
}

void PortConfigAutoView(int outW, int outH, int battle, int* w, int* h, int* scale) {
    float f;
    extern int PortUiMenuCanvas(void);

    sZoomOutW = outW;
    sZoomOutH = outH;
    /* the options menu is drawn on the canvas: while it is open the canvas
       keeps the Enhanced size, so its text stays readable at any zoom */
    f = PortUiMenuCanvas() ? PortConfigMenuScaleF(outW, outH)
                       : PortConfigZoomScaleF(battle && gPortConfig.battleZoom ? gPortConfig.battleZoom : gPortConfig.zoom);
    /* a screen taller than 16:9 (Android tablets 16:10 and 4:3, a foldable opened): the same rows as a 16:9 screen
       of its width at this zoom, so the floor below the fight and the HUD's distance stay as designed (less width
       instead). Approved by the user 24/10; KHCOM_TALL_FIT=0 turns it off (tests). */
    if (!PortUiMenuCanvas() && outW > 0 && outH * 16 > outW * 9) {
        static int tall = -1;
        if (tall < 0)
            tall = !(SDL_getenv("KHCOM_TALL_FIT") && SDL_getenv("KHCOM_TALL_FIT")[0] == '0');
        if (tall)
            f *= (outH * 16.0f) / (outW * 9.0f);
    }
    /* never closer than the GBA's own 240x160: a 4:3 window at zoom x4 had its sides, the HP gauge and the cards cut */
    if (outW > 0 && outH > 0 && !PortFixed480p()) { /* the 640x480 handheld has its own fit */
        float most = SDL_min(outW / (float)GBA_SCREEN_W, outH / (float)GBA_SCREEN_H);
        if (f > most * 1.001f)
            f = most;
    }
    while (SDL_ceilf(outW / f) > PORT_MAX_W || SDL_ceilf(outH / f) > PORT_MAX_H)
        f += 0.25f;
    *w = SDL_max((int)SDL_ceilf(outW / f), GBA_SCREEN_W);
    *h = SDL_max((int)SDL_ceilf(outH / f), GBA_SCREEN_H);
    *scale = SDL_max((int)f, 1);
    gPortAutoScaleF = f;
}

/* Test harness: KHCOM_CONFIG="key=value;key=value" sets settings over kh_com.ini (the batteries run with the HD
   options on without writing each case's file). */
static void ApplyEnvConfig(void) {
    const char* env = SDL_getenv("KHCOM_CONFIG");
    char buf[512], *item, *next;
    size_t i;
    if (!env)
        return;
    SDL_strlcpy(buf, env, sizeof(buf));
    for (item = buf; item; item = next) {
        char* eq;
        next = SDL_strchr(item, ';');
        if (next)
            *next++ = '\0';
        eq = SDL_strchr(item, '=');
        if (!eq)
            continue;
        *eq = '\0';
        for (i = 0; i < sizeof(sKeys) / sizeof(sKeys[0]); i++)
            if (SDL_strcmp(Trim(item), sKeys[i].name) == 0)
                *sKeys[i].value = SDL_clamp(SDL_atoi(eq + 1), sKeys[i].min, sKeys[i].max);
    }
}

static void PortConfigLoadFile(void);

/* Device defaults are applied before either ini file; saved settings always win.
   Auto pad layout already detects SDL's Deck controller correctly, so keep it Auto.
   No graphics/HD preference belongs to a hardware profile. */
static void PortConfigDeviceDefaults(void) {
    static int applied;
    const char* profile;
    if (applied) return;
    applied = 1;
#ifdef PORT_PS5_GUEST
    profile = SDL_getenv("KHCOM_HOST_DEVICE_PROFILE");
    if (!profile) profile = "generic:host-context-unavailable";
#else
    profile = PortDeviceHostQuery("KHCOM_HOST_DEVICE_PROFILE");
#endif
    if (strcmp(profile, "steam-deck:steam-env") == 0 || strcmp(profile, "steam-deck:valve-dmi") == 0 ||
        strcmp(profile, "steam-deck:valve-bios") == 0)
        gPortConfig.fullscreen = 1;
    PortLog("Device profile: %s", profile);
}

int PortFixed480p(void) {
#if defined(PORT_LINUX) || defined(PORT_LINUX64_GUEST)
    const char* fixed = SDL_getenv("KHCOM_FIXED_480P");
    return fixed && SDL_strcmp(fixed, "1") == 0;
#else
    return 0;
#endif
}

int PortFixedFullscreen(void) {
#if defined(PORT_LINUX) || defined(PORT_LINUX64_GUEST)
    const char* fixed = SDL_getenv("KHCOM_FIXED_FULLSCREEN");
    return PortFixed480p() || (fixed && SDL_strcmp(fixed, "1") == 0);
#else
    return 0;
#endif
}

void PortConfigLoad(void) {
    PortConfigDeviceDefaults();
    PortConfigLoadFile();
    ApplyEnvConfig();
    /* A card carrying the HD HUD pack is a handheld: the full HD cards (menu cards, world light, journal) stay off
       whatever an old settings file says, or they would load their pictures at the first battle with the pack's
       option off. The pack's own option (hd_hud_pack) is the only HD HUD switch there, and the HD title goes with it
       (one switch; user, 26/11). */
    if (PortHdHudPackPresent()) {
        gPortConfig.hdCards = 0;
        gPortConfig.hdTitle = gPortConfig.hdHudPack;
    }
    if (PortFixed480p()) {
        gPortConfig.viewMode = PORT_VIEW_AUTO;
        gPortConfig.aspect = PORT_ASPECT_4_3;
        gPortConfig.zoom = 4;
        gPortConfig.battleZoom = 4;
        gPortConfig.filter = PORT_FILTER_NEAREST;
        gPortConfig.scaleMode = PORT_SCALE_INTEGER;
        gPortSceneFraming = 1; /* scenes as wide as gameplay (user, 30/12) */
    }
    if (PortFixedFullscreen()) {
        gPortConfig.fullscreen = 1;
        gPortConfig.fullscreenWidth = 0;
        gPortConfig.fullscreenHeight = 0;
    }
}

static void PortConfigLoadFile(void) {
    FILE* f = fopen(PortConfigPath("kh_com.ini"), "r");
    char line[256];

    gPortSceneFraming = 1; /* Extendido: scenes keep the gameplay view */
    gPortConfig.discordPresence = 1; /* on unless the file says otherwise */
    gPortConfig.assetsSeen = -1;     /* an older kh_com.ini: what is there now counts as known */
    gPortConfig.netStats = 1;        /* the online alpha: the network line shows unless turned off */
#ifdef PORT_SWITCH
    gPortConfig.hideTouchControls = 1; /* the console has buttons; Minus + Plus held opens the options (issue #36) */
#endif
#if defined(__ANDROID__) || defined(PORT_ANDROID64)
    gPortConfig.hideTouchControls = 2; /* a new install hides them while a controller is used (issue #710) */
#endif
    gPortConfig.introCredit = 1;
    gPortConfig.hdSubtitles = 1;
    gPortConfig.hdMovies = 1;        /* the HD mod is used once imported (HD_MOD.md); the full scenes mod is opt-in */
    gPortConfig.hdMusic = 1;

    /* a package preset (the Steam Deck's fullscreen) ships as
       kh_com.default.ini, so an update extracted over an install never
       replaces the player's own kh_com.ini */
    gPortConfig.achievementNotices = f != NULL ? 3 : 0; /* settings from before this key: nothing to say again */
    sUpgradedSettings = f != NULL; /* the player's own file (not the package's preset) */
    if (f == NULL)
        f = fopen(PortConfigPath("kh_com.default.ini"), "r");
    if (f == NULL)
        return;
    while (fgets(line, sizeof(line), f)) {
        char* eq = strchr(line, '=');
        size_t i;

        if (SDL_strncmp(line, "graphics_mode=", 14) == 0)
            sUpgradedSettings = 0;
        if (line[0] == '#' || line[0] == ';' || eq == NULL)
            continue;
        *eq = '\0';
        if (SDL_strcmp(Trim(line), "online_name") == 0) { /* the one text setting */
            SDL_strlcpy(gPortConfig.onlineName, Trim(eq + 1), sizeof(gPortConfig.onlineName));
            continue;
        }
        for (i = 0; i < sizeof(sKeys) / sizeof(sKeys[0]); i++) {
            if (SDL_strcmp(Trim(line), sKeys[i].name) == 0) {
                int v = SDL_atoi(eq + 1);
                *sKeys[i].value = SDL_clamp(v, sKeys[i].min, sKeys[i].max);
            }
        }
    }
    fclose(f);
    /* Settings files from before the auto view switch to it once. */
    if (sConfigVersion < 2)
        gPortConfig.viewMode = PORT_VIEW_AUTO;
    /* ...and from before v1.0 to filling the height in GBA-size scenes,
       whose margins are now drawn on the picture's own pixel grid. */
    if (sConfigVersion < 3)
        gPortConfig.narrowFit = 1;
    /* ...and from before v1.5 (fullscreen 1920x1080 by default) to the
       monitor's own resolution, so ultrawide monitors fill at 32:9. */
    /* ...and from before v1.6.2 back to the Normal zoom (x3 at 1080p): the
       steps were renumbered while testing */
    if (sConfigVersion < 5)
        gPortConfig.zoom = 1;
    /* ...and to filling the window (the aspect limit was left on by tests;
       it is an opt-in for very wide monitors) */
    if (sConfigVersion < 6)
        gPortConfig.aspect = 0;
    /* ...and from the named zoom steps to Enhanced (0) or a scale (xN) */
    if (sConfigVersion < 8) {
        gPortConfig.zoom = 2; /* x2, Enhanced */
        gPortConfig.integerZoom = 1;
    }
    /* Replace the ambiguous v1.7 zoom/pixel-rounding combination once. */
    if (sConfigVersion < 9) {
        gPortConfig.zoom = PORT_ZOOM_DEFAULT;
        gPortConfig.integerZoom = 1;
    }
    /* Only numbered, whole-pixel steps remain; migrate old half steps up. */
    if (gPortConfig.zoom & 1)
        gPortConfig.zoom++;
    if (gPortConfig.battleZoom & 1)
        gPortConfig.battleZoom++;
    if (gPortConfig.zoom == PORT_ZOOM_CLASSIC) gPortConfig.zoom = PORT_ZOOM_DEFAULT;
    gPortConfig.integerZoom = 0;
    /* ...and once from Ajuste, the old default, to Extendido: every scene's surroundings are drawn now */
    if (sConfigVersion < 12 && gPortSceneFraming == 0)
        gPortSceneFraming = 1;
    if (sConfigVersion < 4 && gPortConfig.fullscreenWidth == 1920 && gPortConfig.fullscreenHeight == 1080) {
        gPortConfig.fullscreenWidth = 0;
        gPortConfig.fullscreenHeight = 0;
    }
    /* HD HUD: pending, off for players until it is finished, whatever an
       older kh_com.ini says. Development builds turn it on with
       KHCOM_HD_HUD_DEV=1 (then kh_com.ini's hd_hud applies). */
    if (!SDL_getenv("KHCOM_HD_HUD_DEV"))
        gPortConfig.hdHud = 0;
    gPortConfig.hdSubtitles = 1; /* no switch of their own any more (Options: part of HD text) */
    /* the launcher changed the graphics mode: its presets now */
    if (gPortConfig.graphicsMode != PORT_MODE_CHOOSE && gPortConfig.graphicsMode != gPortConfig.graphicsModeApplied)
        PortApplyGraphicsMode(gPortConfig.graphicsMode);
#ifndef PORT_HD2D
    /* HD-2D look: pending as well (too many scenes still wrong); forced off
       outside its own build unless KHCOM_HD2D_DEV=1. */
    if (!SDL_getenv("KHCOM_HD2D_DEV"))
        gPortConfig.hd2d = 0;
#endif
}

/* A graphics mode's presets (the player can change any of them afterwards in Options or the launcher):
   HD: every HD asset of the imported mod and every improvement on; GBA enhanced: the port's improvements (wide
   view, one-button controls) with the HD extras off; GBA classic: everything off, the GBA picture at a whole scale
   with a decorative border, almost an emulator but native. */
/* What the launcher imported (the HD mod, HD_MOD.md) or found (the Japanese ROM of the undub): an option whose files
   are missing is never turned on (checked once a second at most). */
static Uint64 sAssetWhen[PORT_ASSET_COUNT];
static Uint64 sMediaVariantWhen[2][2];
static int sMediaVariantKnown[2][2], sMediaVariantResult[2][2];
int PortHdMediaVariantAvailable(int language, int component) {
    Uint64 now = SDL_GetTicks();
    int index = language - 1;
    if (index < 0 || index > 1 || component < 0 || component > 1) return 0;
    if (!sMediaVariantKnown[index][component] || now - sMediaVariantWhen[index][component] >= 1000) {
        sMediaVariantResult[index][component] = PortHdMediaCachedAvailable(PortConfigPath(""), language, component);
        sMediaVariantWhen[index][component] = now; sMediaVariantKnown[index][component] = 1;
    }
    return sMediaVariantResult[index][component];
}
void PortHdMediaInvalidate(void) {
    memset(sAssetWhen, 0, sizeof(sAssetWhen));
    memset(sMediaVariantKnown, 0, sizeof(sMediaVariantKnown));
    PortHdMediaAvailabilityReset();
    PortHdMovieInvalidatePaths();
}
/* a handheld's HD HUD pack: its launcher says so and the card carries it (the HP ring, made from the player's copy) */
int PortHdHudPackPresent(void) {
    static int present = -1;
    if (present < 0) {
        FILE* f = SDL_getenv("KHCOM_HD_HUD_PACK") ? fopen(PortConfigPath("hd/sprites/gBtlHpRing.png"), "rb") : NULL;
        present = f != NULL;
        if (f) fclose(f);
    }
    return present;
}

/* HD lettering: the title's words, the port's own menus and its signs. The HD text option turns it on as the HD title
   does: the words are the game's own pictures and fonts, nothing imported (user 23/12: with HD text on and no Re:CoM
   import, "Press Start", the credit and the title's menu stayed in the cartridge's pixels). */
int PortHdWordsOn(void) {
    return gPortConfig.hdTitle || gPortConfig.hdText;
}

int PortAssetPresent(int asset) {
    extern int PortUndubAvailable(void);
    static const char* const files[PORT_ASSET_COUNT][2] = {
        { "hd/sprites/gCardWep01Tiles.png", NULL },
        { "hd/music/Title.ogg", NULL },
        { "hd/movies/ROP.mp4", NULL },
        { "hd/scenes/zz_event_011.mp4", "hd/movies/zz_event_011.mp4" }, /* hd/scenes since 23/10 */
        { "hd/subs/ROP.us.txt", NULL },
        { NULL, NULL },
    };
    static int result[PORT_ASSET_COUNT];
    static int mediaLanguage = -1;
    Uint64 now = SDL_GetTicks();
    int i;
    if (asset < 0 || asset >= PORT_ASSET_COUNT)
        return 0;
    if (asset == PORT_ASSET_UNDUB)
        return PortUndubAvailable();
    if (mediaLanguage != gPortConfig.hdMediaLanguage) {
        memset(sAssetWhen, 0, sizeof(sAssetWhen));
        mediaLanguage = gPortConfig.hdMediaLanguage;
    }
    if (!sAssetWhen[asset] || now - sAssetWhen[asset] > 1000) {
        result[asset] = 0;
        if (gPortConfig.hdMediaLanguage && (asset == PORT_ASSET_HD_MOVIES || asset == PORT_ASSET_HD_SCENES)) {
            result[asset] = PortHdMediaVariantAvailable(gPortConfig.hdMediaLanguage, asset == PORT_ASSET_HD_SCENES);
            sAssetWhen[asset] = now ? now : 1;
            return result[asset];
        }
        for (i = 0; i < 2 && files[asset][i] && !result[asset]; i++) {
            FILE* f = fopen(PortConfigPath(files[asset][i]), "rb");
            result[asset] = f != NULL;
            if (f)
                fclose(f);
        }
        sAssetWhen[asset] = now ? now : 1;
    }
    return result[asset];
}

int PortAssetsPresentMask(void) {
    int i, mask = 0;
    for (i = 0; i < PORT_ASSET_COUNT; i++)
        mask |= PortAssetPresent(i) << i;
    return mask;
}

int PortTitleBrightnessAllowed(void) {
    return gPortConfig.titleBrightnessButton || gPortConfig.graphicsMode == PORT_MODE_GBA_CLASSIC ||
           gPortConfig.viewMode == PORT_VIEW_ORIGINAL;
}

void PortApplyGraphicsMode(int mode) {
    extern void PortSetQolButtons(int on);
    int hd = mode == PORT_MODE_HD, classic = mode == PORT_MODE_GBA_CLASSIC;
    if (mode <= PORT_MODE_CHOOSE || mode >= PORT_MODE_COUNT)
        return;
    gPortConfig.graphicsMode = gPortConfig.graphicsModeApplied = mode;
    if (mode == PORT_MODE_GBA_ENHANCED && sUpgradedSettings) { /* an update: the player's settings are that mode */
        sUpgradedSettings = 0;
        return;
    }
    sUpgradedSettings = 0;
    gPortConfig.viewMode = classic && !PortFixed480p() ? PORT_VIEW_ORIGINAL : PORT_VIEW_AUTO;
    /* the HD mod's parts only once imported: the new start offers them when the launcher brings them */
    gPortConfig.hdText = !classic; /* every mode but GBA classic (user 25/10) */
    /* a handheld's HD HUD pack may carry the battle's cards: they go with its HD HUD option, never the full HD cards
       (menus, journal, world select), too heavy there */
    gPortConfig.hdCards = hd && PortAssetPresent(PORT_ASSET_HD_CARDS) && !PortHdHudPackPresent();
    gPortConfig.hdTitle = gPortConfig.hdCards;
    gPortConfig.hdMusic = hd && PortAssetPresent(PORT_ASSET_HD_MUSIC);
    /* HD replacements for cartridge movies: on unless GBA Original */
    gPortConfig.hdMovies = !classic && PortAssetPresent(PORT_ASSET_HD_MOVIES);
    gPortConfig.hdSubtitles = 1; /* part of HD text now: the HD videos always carry their subtitles */
    gPortConfig.hdScenes = hd && PortAssetPresent(PORT_ASSET_HD_SCENES);
    PortSetQolButtons(!classic);
    gPortConfig.gbaBorder = classic ? (gPortConfig.gbaBorder ? gPortConfig.gbaBorder : 1) : 0;
}

/* The system's language as gLanguage has it (English 0, French, German, Italian, Spanish), or -1: only where the first
   start's language screen puts its cursor. */
int PortSystemLanguage(void) {
#ifdef _WIN32
    __declspec(dllimport) unsigned short __stdcall GetUserDefaultUILanguage(void);
    switch (GetUserDefaultUILanguage() & 0x3FF) {
        case 0x09: return 0;
        case 0x0C: return 1;
        case 0x07: return 2;
        case 0x10: return 3;
        case 0x0A: return 4;
    }
#else
    static const char codes[][3] = { "en", "fr", "de", "it", "es" };
    static const char* const names[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
    for (int n = 0; n < 3; n++) {
        const char* v = SDL_getenv(names[n]);
        if (!v || !*v) continue;
        for (int i = 0; i < 5; i++)
            if (!SDL_strncmp(v, codes[i], 2)) return i;
        return -1;
    }
#endif
    return -1;
}

/* Written beside and then put in its place: a cut while saving leaves the settings (and the chosen language) whole. */
void PortConfigSave(void) {
    char path[1024], part[1032];
    FILE* f;
    size_t i;

    SDL_strlcpy(path, PortConfigPath("kh_com.ini"), sizeof(path));
    SDL_snprintf(part, sizeof(part), "%s.tmp", path);
    f = fopen(part, "w");

    if (f == NULL)
        return;
    fprintf(f, "# Kingdom Hearts: Chain of Memories (PC) settings\n");
    sConfigVersion = CONFIG_VERSION;
    for (i = 0; i < sizeof(sKeys) / sizeof(sKeys[0]); i++)
        fprintf(f, "%s=%d\n", sKeys[i].name, *sKeys[i].value);
    if (gPortConfig.onlineName[0])
        fprintf(f, "online_name=%s\n", gPortConfig.onlineName);
    {
        int bad = fflush(f) != 0 || ferror(f);
        if (fclose(f) != 0 || bad) {
            remove(part);
            return;
        }
    }
#ifdef _WIN32
    {
        __declspec(dllimport) int __stdcall MoveFileExA(const char*, const char*, unsigned long);
        if (!MoveFileExA(part, path, 1 /* MOVEFILE_REPLACE_EXISTING */))
            remove(part);
    }
#else
    if (rename(part, path) != 0)
        remove(part);
#endif
#ifdef __EMSCRIPTEN__
    EM_ASM({ if(Module.persistSoon)Module.persistSoon(); });
#endif
}
