/*
 * In-game options overlay (graphics, display and sound settings).
 *
 * Drawn into the frame at the internal resolution with the game's own Latin
 * message font, so it matches the pixel art. Opened from the title screen
 * (SELECT), with F1 / Esc on the keyboard, or Start + Select (keyboard or
 * gamepad, as bound) / Guide anywhere. The game is paused while it is open.
 */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

#include "port/port.h"
#include "port/port_version.h"
#include "port/port_aspect.h"
#include "port/port_ui.h"
#include "port/port_achievement_list.h"
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__) || defined(PORT_ANDROID64) || defined(PORT_TOUCH)
#include "port/port_android.h"
#endif
#include "port/pad_layout.h"
#include "port/menu_input.h"

/* A pad button in the menus: whatever is bound to the game's A confirms and to B goes back
   (as the in-game controls), so the menu follows the player's mapping; the face buttons
   bound to something else do nothing there. */
static int UiPadButton(const SDL_Event* ev) {
    int b = ev->gbutton.button;
    if (b == gPortConfig.pad[PORT_ACT_A]) return SDL_GAMEPAD_BUTTON_SOUTH;
    if (b == gPortConfig.pad[PORT_ACT_B]) return SDL_GAMEPAD_BUTTON_EAST;
    if (b == SDL_GAMEPAD_BUTTON_SOUTH || b == SDL_GAMEPAD_BUTTON_EAST) return -1;
    return b;
}

static unsigned char sUiAxisHeld[2];
static void ResetMenuAxes(void) {
    SDL_JoystickID* ids;
    int count, i, action;
    sUiAxisHeld[0] = sUiAxisHeld[1] = 0;
    PortInputResetRawMenu();
    ids = SDL_GetGamepads(&count);
    for (i = 0; ids && i < count; i++) {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
        if (!pad) continue;
        for (action = 0; action < 2; action++) {
            int encoded = gPortConfig.pad[action] - PORT_PAD_AXIS_BASE;
            if (encoded >= 0 && encoded / 2 < SDL_GAMEPAD_AXIS_COUNT)
                sUiAxisHeld[action] |= KhPadAxisHeld(SDL_GetGamepadAxis(pad, (SDL_GamepadAxis)(encoded / 2)), encoded & 1, 1);
        }
    }
    SDL_free(ids);
}

extern void* gMsgLatinFontFrames[];
extern const uint8_t gMsgLatinFontTiles[];
extern int PortDebugModeAvailable(void);
extern int PortCheatActionsAvailable(void);
extern int PortCheatMaxLevel(void);
extern int PortCheatMapCards(void);
extern int PortCheatJournal(void);
extern unsigned PortGameFlags(void);
extern int PortRematchAvailable(int i);
extern int PortRematchStart(int i);
extern void PortDebugModeEnter(void);
#ifdef VERSION_EU
extern uint32_t gLanguage;
extern int gPortStartupLanguage;
/* each in its own language, in gLanguage's order */
static const char* const sLanguageNames[5] = { "English", "Français", "Deutsch", "Italiano", "Español" };
static int LanguageChosen(void) {
    return gPortConfig.gameLanguage ? gPortConfig.gameLanguage - 1 : gLanguage < 5 ? (int)gLanguage : 0;
}
#endif
const uint16_t* PortLatinGlyphWidths(void);
void PortInputSuppressUntilRelease(void);

enum { LANG_EN, LANG_FR, LANG_DE, LANG_IT, LANG_ES, LANG_JA, LANG_COUNT };

/* Both desktop hosts use PORT_LINUX64_GUEST for their shared guest image.
 * Quit uses the common event pump, including where SDL_PushEvent is absent. */
#if ((defined(_WIN32) || defined(PORT_LINUX)) && !defined(PORT_GBA_RELOC)) || defined(PORT_LINUX64_GUEST)
#define QUIT_ROW 1
#else
#define QUIT_ROW 0
#endif

/* where the HD mod plays: its music and cards everywhere but the web; its movies where port_hdmovie.c decodes them */
#ifdef __EMSCRIPTEN__
#define HD_MOD_PLAYS 0
#else
#define HD_MOD_PLAYS 1
#endif
#if defined(_WIN32) || defined(__ANDROID__) || defined(PORT_ANDROID64) || defined(PORT_LINUX) || defined(PORT_LINUX64_GUEST)
#define HD_MOVIES_PLAY 1
#else
#define HD_MOVIES_PLAY 0
#endif

enum {
    /* the main page in sections, as a modern game orders them (25/10): gameplay, video, audio, general,
       the HD mod and Re:CoM, experimental, more menus; ITEM_HEAD_* are headings, not selectable */
    ITEM_HEAD_GAME, /* section heading, not selectable */
    ITEM_DODGE,
    ITEM_STOCK,
    ITEM_CARDS,
    ITEM_INVERT_CARD_SCROLL,
    ITEM_HEAD_VIDEO, /* section heading, not selectable */
    ITEM_VIEW,
    ITEM_CRT_OUTPUT, /* the CRT view's output (#202), only in that view */
    ITEM_ASPECT,
    ITEM_ZOOM,
    ITEM_INTZOOM,
    ITEM_SCALE,
    ITEM_HUD,
    ITEM_FULLSCREEN,
    ITEM_FS_RES,
    ITEM_VSYNC,
    ITEM_FILTER,
    ITEM_SCANLINES,
    ITEM_LCD_GRID,
    ITEM_LCD,
    ITEM_GBA_BORDER,   /* Decorative border, independent of view/aspect/zoom. */
    ITEM_MODE_RESET,   /* a graphics mode's defaults (PortApplyGraphicsMode), confirmed twice */
    ITEM_FPS,
    ITEM_HEAD_AUDIO, /* section heading, not selectable */
    ITEM_MASTER,
    ITEM_MUSIC,
    ITEM_SFX,
    ITEM_UNDUB,
    ITEM_HEAD_GENERAL, /* section heading, not selectable */
    ITEM_LANGUAGE,     /* the European game's language (game_language), from the next start */
    ITEM_SAVEBANK,
    ITEM_DISCORD,
    ITEM_HIDE_TITLE_HINT,
    ITEM_HIDE_TOUCH,
    ITEM_TOUCH_THEME,  /* the touch buttons' look: Clear, Dark, Color */
    ITEM_TOUCH_EDIT,   /* the layout editor: drag the touch buttons where the player wants them */
    ITEM_RECOM_EXTRAS, /* the HD section's heading (every HD row together, 25/10), not selectable */
    ITEM_HDTEXT,
    ITEM_HD_MOVIES,    /* the HD mod (HD_MOD.md): greyed with a note until imported (NeedsLauncher) */
    ITEM_HD_MUSIC,
    ITEM_HD_SCENES,
    ITEM_HD_CARDS,     /* HD cards, faces and battle words (port_hdsprites.c), once imported */
    ITEM_HDHUD,
    ITEM_HD2D,
    ITEM_HD_SUBTITLES,
    ITEM_HDFONT,
    ITEM_HD_TITLE,     /* the title's HD logo */
    ITEM_PS2_MODE,
    ITEM_PS2_MENU,     /* opens the Re:CoM page */
    ITEM_EXPERIMENTAL, /* section heading, not selectable */
    ITEM_SCENE_FRAMING,
    ITEM_BATTLE_ZOOM,
    ITEM_SMOOTHAUDIO,
    ITEM_SAVE_SLOT_EXPERIMENTAL,
    ITEM_MOOGLE_NOTICE,
    ITEM_GOLD_PREMIUM,
    ITEM_UNSTOCK,
    ITEM_FRAMESKIP,
    ITEM_HEAD_MORE, /* section heading, not selectable */
    ITEM_CONTROLS_MENU,
    ITEM_ACHIEVEMENTS_MENU,
    ITEM_ACH_MODE,     /* which list this game earns: normal (RetroAchievements), Re:CoM or Rebel mode; a sign says why */
    ITEM_SCENES_MENU,  /* the scene gallery (port_scene_gallery_menu.inc) */
    ITEM_REMATCH_MENU,
    ITEM_CHEATS_MENU,
    ITEM_CLOSE,
    ITEM_TITLE,        /* back to the title screen, as the game's own Continue screen does: last, asked twice */
    ITEM_QUIT,         /* closes the game and its launcher for good: last, asked twice */
    /* the Re:Chain of Memories page */
    ITEM_PS2_DIFFICULTY,
    ITEM_PS2_FASTTEXT,
    ITEM_PS2_HDSCENES, /* the HD mod's scenes in place of the events (only once imported) */
    ITEM_PS2_BACK,
    /* the new game page: how to start it */
    ITEM_NG_VERSION,
    ITEM_NG_DIFFICULTY,
    ITEM_NG_HDTEXT,
    ITEM_NG_QOL,
    ITEM_NG_START,
    ITEM_CHEAT_DEBUG,
    ITEM_CHEAT_RIKU,
    ITEM_CHEAT_ONEHIT,
    ITEM_CHEAT_INFHP,
    ITEM_CHEAT_STATES,
    ITEM_CHEAT_MAXLEVEL,
    ITEM_CHEAT_MAPCARDS,
    ITEM_CHEAT_JOURNAL,
    ITEM_CHEAT_SCENES, /* every scene in the gallery */
    ITEM_CHEAT_REBEL_HEADING, /* Rebel mode's section (port_achievements.c), once it was reached; not selectable */
    ITEM_CHEAT_REBEL,         /* on / off: A turns it off, saying what goes off with it */
    ITEM_CHEAT_REBEL_LIST,    /* its own achievements */
    ITEM_CHEAT_DEBUG_HEADING, /* section heading, not selectable */
    ITEM_CHEAT_GBA_MAP,
    ITEM_CHEAT_TITLE_BRIGHTNESS,
    ITEM_CHEATS_BACK,
    ITEM_REMATCH_0, /* PortRematchCount() rows: the bosses, then the two tutorials */
    ITEM_REMATCH_LAST = ITEM_REMATCH_0 + 13,
    ITEM_REMATCH_BACK,
    ITEM_CONTROL_A,
    ITEM_CONTROL_B,
    ITEM_CONTROL_L,
    ITEM_CONTROL_R,
    ITEM_CONTROL_START,
    ITEM_CONTROL_SELECT,
    ITEM_CONTROL_UP,
    ITEM_CONTROL_DOWN,
    ITEM_CONTROL_LEFT,
    ITEM_CONTROL_RIGHT,
    ITEM_CONTROL_STOCK,
    ITEM_CONTROL_DODGE,
    ITEM_CONTROL_UNSTOCK,
    ITEM_CONTROL_RESET,
    ITEM_CONTROL_NINTENDO_HEADING, /* section heading, not selectable */
    ITEM_PAD_LAYOUT,               /* force the Nintendo layout */
    ITEM_CONTROLLER_PROMPTS,       /* experimental display family, never remaps inputs */
    ITEM_CONTROLLER_CONFIRM_PRESET, /* explicit, confirmed replacement of pad A/B only */
    ITEM_CONTROLS_BACK,
    ITEM_HD_MEDIA_AUTO, ITEM_HD_MEDIA_EN, ITEM_HD_MEDIA_JP,
    ITEM_HD_MEDIA_RESCAN, ITEM_HD_MEDIA_GUIDE, ITEM_HD_MEDIA_BACK,
    ITEM_COUNT
};

/* Two pages, each a run of items: the options and the Re:CoM settings. */
enum { PAGE_MAIN, PAGE_PS2, PAGE_NEWGAME, PAGE_CHEATS, PAGE_CONTROLS, PAGE_REMATCH, PAGE_ACHIEVEMENTS, PAGE_LOBBY,
       PAGE_SCENES, PAGE_HD_MEDIA };
static int sPage;
static int sTitleRequest; /* ITEM_TITLE: due once the menu has closed */
/* a big window over Options that asks twice, as the scene pause asks before a skip: back to the title (ITEM_TITLE),
   or which mode's presets to go back to (ITEM_MODE_RESET) */
enum { CONFIRM_NONE, CONFIRM_TITLE, CONFIRM_MODE, CONFIRM_STATES, CONFIRM_QUIT, CONFIRM_FONT, CONFIRM_REBEL, CONFIRM_PAD_PRESET };
static int sConfirm, sConfirmStep, sConfirmCursor, sConfirmMode;
static int sPadPresetFamily;
static void ConfirmOpen(int what);
static void ConfirmKey(int key);
static const char* const sModeNames[PORT_MODE_COUNT][LANG_COUNT] = {
    { "Choose", "Choisir", "Wählen", "Scegli", "Elegir", "選ぶ" },
    { "HD mode", "Mode HD", "HD-Modus", "Modalità HD", "Modo HD", "HDモード" },
    { "GBA enhanced", "GBA amélioré", "GBA verbessert", "GBA migliorato", "GBA mejorado", "GBA強化" },
    { "GBA classic", "GBA classique", "GBA klassisch", "GBA classico", "GBA clásico", "GBAクラシック" },
};
static void AchievementMenuOpen(void);
static void RebelMenuOpen(void);
extern int PortRebelActive(void);
int PortRecomActive(void);
static int AchMode(void) { /* 0 normal, 1 Re:CoM, 2 Rebel mode */
    return PortRebelActive() ? 2 : gPortConfig.ps2Mode && PortRecomActive() ? 1 : 0;
}
static const char* AchModeName(int l) {
    static const char* const kNames[3][6] = {
        { "Normal", "Normal", "Normal", "Normale", "Normal", "ノーマル" },
        { "Re:CoM", "Re:CoM", "Re:CoM", "Re:CoM", "Re:CoM", "Re:CoM" },
        { "Rebel", "Rebelle", "Rebell", "Ribelle", "Rebelde", "反逆" } };
    return kNames[AchMode()][l];
}
static const char* const sAchModeNote[3][6] = {
    { "Normal: the official list, synced with RetroAchievements when an account is signed in.",
      "Normal : la liste officielle, synchronisée avec RetroAchievements si un compte est connecté.",
      "Normal: die offizielle Liste, mit RetroAchievements abgeglichen, wenn ein Konto angemeldet ist.",
      "Normale: la lista ufficiale, sincronizzata con RetroAchievements se c'è un account.",
      "Normal: la lista oficial, sincronizada con RetroAchievements si hay una cuenta iniciada.",
      "ノーマル: こうしきのリスト。アカウントがあればRetroAchievementsとどうきします。" },
    { "Re:CoM: this game earns the Re:CoM list, on this computer only. For the normal list, start a game in the original version.",
      "Re:CoM : cette partie gagne la liste Re:CoM, sur cet ordinateur. Pour la liste normale, commence une partie en version originale.",
      "Re:CoM: dieses Spiel sammelt die Re:CoM-Liste, nur auf diesem PC. Für die normale Liste ein Spiel in der Originalfassung beginnen.",
      "Re:CoM: questa partita ottiene la lista Re:CoM, solo su questo PC. Per la lista normale inizia una partita nella versione originale.",
      "Re:CoM: esta partida gana la lista Re:CoM, solo en este equipo. Para la lista normal, empieza una partida en la versión original.",
      "Re:CoM: このゲームはRe:CoMのリスト(このPCだけ)。ノーマルはオリジナルでゲームをはじめてください。" },
    { "Rebel: cheats are on; achievements go to their own list on this computer. A: turn it off.",
      "Rebelle : astuces actives ; les succès vont dans leur liste sur cet ordinateur. A : désactiver.",
      "Rebell: Cheats aktiv; Erfolge in eigener Liste auf diesem PC. A: ausschalten.",
      "Ribelle: trucchi attivi; obiettivi in una lista a parte su questo PC. A: spegni.",
      "Rebelde: hay trucos; los logros van a su propia lista en este equipo. A: apagarlo.",
      "反逆: チートがオン。じっせきはこのPCの別リストへ。A: オフにする" } };
static const char* RebelValue(int l) { /* Cheats > Rebel mode's value */
    static const char* const kOn[] = { "On", "Activé", "An", "Attiva", "Activo", "オン" };
    static const char* const kOff[] = { "Off", "Désactivé", "Aus", "Spenta", "Apagado", "オフ" };
    return PortRebelActive() ? kOn[l] : kOff[l];
}
static void SceneMenuOpen(void);
static int SceneMenuInput(const SDL_Event* ev);
static int sSceneHd; /* the gallery's HD tab */
static int AchievementMenuInput(const SDL_Event* ev);
static int sControlPad, sControlCapture;
static void ControlBindingName(int binding, int l, char* out, size_t size);
static int sNgRecom; /* new game page: the Re:CoM version chosen */
/* WIZ_MODE and WIZ_MODE_GBA: the graphics mode on the first start; WIZ_ASSETS: something new imported since the last
   start, offered once */
enum { WIZ_VERSION, WIZ_DIFFICULTY, WIZ_OPTIONS, WIZ_MODE, WIZ_MODE_GBA, WIZ_ASSETS,
       WIZ_SCREEN /* the first start, after the mode (desktops): full screen or a window (user 25/10) */ };
static int sWizStep, sWizCursor; /* the new game window's step and row */
static void WizKey(int key);
/* the section headings: red text and a thin line, never selected */
static int IsHeading(int item) {
    switch (item) {
        case ITEM_HEAD_GAME: case ITEM_HEAD_VIDEO: case ITEM_HEAD_AUDIO: case ITEM_HEAD_GENERAL: case ITEM_RECOM_EXTRAS:
        case ITEM_EXPERIMENTAL: case ITEM_HEAD_MORE: case ITEM_CHEAT_DEBUG_HEADING: case ITEM_CHEAT_REBEL_HEADING: case ITEM_CONTROL_NINTENDO_HEADING:
            return 1;
        default:
            return 0;
    }
}

/* the rows that open a page or a window: A (or a tap) does, left and right do not (25/10) */
static int OpensSomething(int item) {
    if (item == ITEM_ACH_MODE)
        return PortRebelActive(); /* A turns Rebel mode off; the other modes only explain */
    switch (item) {
        case ITEM_PS2_MENU: case ITEM_CONTROLS_MENU: case ITEM_ACHIEVEMENTS_MENU: case ITEM_SCENES_MENU: case ITEM_REMATCH_MENU:
        case ITEM_CHEAT_REBEL_LIST: case ITEM_CHEAT_REBEL:
        case ITEM_CHEATS_MENU: case ITEM_TOUCH_EDIT: case ITEM_TITLE: case ITEM_QUIT: case ITEM_MODE_RESET: case ITEM_CONTROLLER_CONFIRM_PRESET:
        case ITEM_HD_SUBTITLES: case ITEM_HD_MEDIA_GUIDE: case ITEM_HD_MEDIA_RESCAN:
        /* these act at once and cannot be taken back: the confirm button only, never a push to the right */
        case ITEM_CONTROL_RESET: case ITEM_CHEAT_DEBUG: case ITEM_CHEAT_MAXLEVEL: case ITEM_CHEAT_MAPCARDS:
        case ITEM_CHEAT_JOURNAL: case ITEM_CHEAT_SCENES:
            return 1;
        default:
            return 0;
    }
}

static int PageFirst(void) {
    if (sPage == PAGE_HD_MEDIA) return ITEM_HD_MEDIA_AUTO;
    return sPage == PAGE_REMATCH ? ITEM_REMATCH_0 : sPage == PAGE_CHEATS ? ITEM_CHEAT_DEBUG : sPage == PAGE_CONTROLS ? ITEM_CONTROL_A : sPage == PAGE_PS2 ? ITEM_PS2_DIFFICULTY : sPage == PAGE_NEWGAME ? ITEM_NG_VERSION : 0;
}
static int PageEnd(void) {
    if (sPage == PAGE_HD_MEDIA) return ITEM_HD_MEDIA_BACK + 1;
    return sPage == PAGE_REMATCH ? ITEM_REMATCH_BACK + 1 : sPage == PAGE_CHEATS ? ITEM_CHEATS_BACK + 1 : sPage == PAGE_CONTROLS ? ITEM_CONTROLS_BACK + 1 : sPage == PAGE_PS2 ? ITEM_PS2_BACK + 1 : sPage == PAGE_NEWGAME ? ITEM_NG_START + 1 : ITEM_QUIT + 1;
}

/* rows shown only where they apply */
static int ItemVisible(int item);
/* a heading shows while a row of its section does (Re:CoM's with nothing imported has none) */
static int SectionShown(int heading) {
    int i;
    for (i = heading + 1; i < ITEM_CLOSE && !IsHeading(i); i++)
        if (ItemVisible(i))
            return 1;
    return 0;
}

static int ItemVisible(int item) {
    if (PortFixed480p()) {
        switch (item) {
            case ITEM_VIEW: case ITEM_CRT_OUTPUT: case ITEM_ASPECT:
            case ITEM_ZOOM: case ITEM_BATTLE_ZOOM: case ITEM_SCENE_FRAMING:
            case ITEM_INTZOOM: case ITEM_SCALE: case ITEM_FILTER: case ITEM_MODE_RESET:
                return 0;
        }
    }
    if ((item == ITEM_FULLSCREEN || item == ITEM_FS_RES) && PortFixedFullscreen())
        return 0;
    if (IsHeading(item) && item < ITEM_CLOSE)
        return SectionShown(item);
    switch (item) {
        case ITEM_CHEAT_REBEL_HEADING:
        case ITEM_CHEAT_REBEL:
        case ITEM_CHEAT_REBEL_LIST: { extern int PortRebelUnlocked(void); return PortRebelUnlocked(); }
        case ITEM_QUIT: return QUIT_ROW;
#ifdef VERSION_EU
        case ITEM_LANGUAGE: return gPortStartupLanguage < 0; /* the launcher's choice wins where it passes one */
#else
        case ITEM_LANGUAGE: return 0; /* one language in the cartridge */
#endif
        case ITEM_CRT_OUTPUT: return gPortConfig.viewMode == PORT_VIEW_CRT;
        /* in HD text now (user 25/10): the subtitles always with it, the font from its row (A) */
        case ITEM_HDFONT:
            return 0;
        case ITEM_HD_SUBTITLES: return HD_MOVIES_PLAY; /* now the independent audio page; text owns subtitles */
#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__) && !defined(PORT_ANDROID64) && !defined(PORT_TOUCH)
        case ITEM_HIDE_TOUCH:
        case ITEM_TOUCH_THEME:
        case ITEM_TOUCH_EDIT: return 0;
#endif
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__) || defined(PORT_ANDROID64)
        case ITEM_REMATCH_MENU: return 0; /* rematches need states, not on these yet */
#endif
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__) /* the console images hide them through build_ps5.PORT_PATCHES */
        case ITEM_FULLSCREEN:
        case ITEM_FS_RES: return 0;
#endif
        case ITEM_INTZOOM:
        case ITEM_SCALE: return 0;
        case ITEM_DISCORD: return PortDiscordAvailable();
        /* the HD mod's rows show wherever the mod plays (greyed, with a note, until the launcher imports it, 25/10) */
        case ITEM_HD_MOVIES:
        case ITEM_HD_SCENES:
        case ITEM_PS2_HDSCENES: return HD_MOVIES_PLAY;
        case ITEM_HD_MUSIC:
        case ITEM_HD_CARDS: return HD_MOD_PLAYS;
#ifdef VERSION_JP
        case ITEM_UNDUB: return 0; /* already Japanese */
#endif
        case ITEM_HD_TITLE: return 0; /* part of HD HUD (ITEM_HD_CARDS) since 23/10 */
        case ITEM_GBA_BORDER: return 1;
        /* the version and its difficulty are chosen at New Game and stay
           with the save, as in the original: no switch for them here */
        case ITEM_PS2_MODE:
        case ITEM_PS2_MENU: return 0;
        /* settings of our own, not the player's to tune */
        case ITEM_FILTER:
        case ITEM_CARDS: return 0;
        case ITEM_NG_VERSION: return 1;
        case ITEM_NG_DIFFICULTY: return sNgRecom;
        case ITEM_HDHUD: return 0; /* HD HUD pending: hidden and forced off (KHCOM_HD_HUD_DEV=1 for development) */
#ifndef PORT_HD2D
        case ITEM_HD2D: return 0; /* HD-2D pending: hidden and forced off (KHCOM_HD2D_DEV=1 for development) */
#endif
        default: return 1;
    }
}

/* how many rows the items [from, to) take: hidden ones take none */
static int VisibleBetween(int from, int to) {
    int n = 0;
    for (; from < to; from++)
        n += ItemVisible(from) != 0;
    return n;
}

/* Strings: UTF-8, one row per item, columns in LANG_* order. */
static const char* const sMainZoom[LANG_COUNT] = {
    "Same as main zoom", "Comme le zoom principal", "Wie Hauptzoom",
    "Come zoom principale", "Igual al zoom principal", "通常ズームと同じ"
};
/* A button inside a text: one control byte, drawn as the button itself (DrawIcon), never as a letter. On a pad it is
   the PlayStation symbol of the place where the bound button is; on a keyboard, the key. */
#define UI_ICON 0x2000000
#define B_OK "\001"     /* the bound A: accept */
#define B_NO "\002"     /* the bound B: back */
#define B_CARD_L "\003" /* the bound L and R of the game */
#define B_CARD_R "\004"
#define B_L1 "\005" /* the lists' fixed shoulders and triggers */
#define B_R1 "\006"
#define B_L2 "\016"
#define B_R2 "\017"
#define B_START "\020"
#define B_SELECT "\021"
#define B_UD "\022" /* the d-pad, up and down / left and right */
#define B_LR "\023"
#define B_BOUND "\024" /* then one byte, '@' + action: what that action is bound to on the pad */
static int IconWidth(int code);
static void DrawIcon(int code, int x, int y);

static const char* const sLabels[ITEM_COUNT][LANG_COUNT] = {
    { "Gameplay", "Jeu", "Spiel", "Gioco", "Juego", "ゲーム" },
    { "One-button dodge roll", "Roulade en un bouton", "Ausweichrolle mit einer Taste", "Capriola con un tasto",
      "Voltereta con un botón", "ワンボタンドッジ" },
    { "One-button stock (" B_CARD_L "+" B_CARD_R ")", "Réserve en un bouton (" B_CARD_L "+" B_CARD_R ")", "Vorrat mit einer Taste (" B_CARD_L "+" B_CARD_R ")",
      "Accumulo con un tasto (" B_CARD_L "+" B_CARD_R ")", "Acumular con un botón (" B_CARD_L "+" B_CARD_R ")", "ワンボタンストック (" B_CARD_L "+" B_CARD_R ")" },
    { "Battle cards raised", "Cartes de combat relevées", "Kampfkarten angehoben", "Carte di battaglia rialzate",
      "Subir cartas en combate", "カードを上げる" },
    { "Invert card scrolling", "Inverser le défilement", "Kartenauswahl umkehren", "Inverti scorrimento carte",
      "Invertir selección de cartas", "カード送りを反転" },
    { "Video", "Vidéo", "Video", "Video", "Video", "ビデオ" },
    { "View", "Vue", "Ansicht", "Visuale", "Vista", "表示" },
    { "CRT output", "Sortie CRT", "CRT-Ausgabe", "Uscita CRT", "Salida CRT", "CRTしゅつりょく" },
    { "Aspect ratio", "Format d'image", "Seitenverhältnis", "Proporzioni", "Relación de aspecto", "画面の形" },
    { "Zoom", "Zoom", "Zoom", "Zoom", "Zoom", "ズーム" },
    { "Integer scales only", "Échelles entières seules", "Nur ganze Pixelskalen", "Solo scale intere", "Solo escalas enteras", "せいすうスケールのみ" },
    { "Scaling", "Mise à l'échelle", "Skalierung", "Scala", "Escalado", "スケール" },
    { "HUD size", "Taille du HUD", "HUD-Größe", "Dimensione HUD", "Tamaño del HUD", "HUDサイズ" },
    { "Fullscreen", "Plein écran", "Vollbild", "Schermo intero", "Pantalla completa", "フルスクリーン" },
    { "Fullscreen resolution", "Résolution plein écran", "Vollbild-Auflösung", "Risoluzione a schermo intero",
      "Resolución en pantalla completa", "フルスクリーン解像度" },
    { "No screen tearing", "Image sans coupures", "Bild ohne Risse", "Immagine senza strappi", "Imagen sin cortes",
      "がめんのずれをなくす" },
    { "Filter", "Filtre", "Filter", "Filtro", "Filtro", "フィルター" },
    { "TV lines", "Lignes de télé", "TV-Zeilen", "Linee TV", "Líneas de televisor", "スキャンライン" },
    /* LCD pixel grid */
    { "Screen grid", "Trame d'écran", "Bildschirmraster", "Trama dello schermo", "Trama de pantalla", "えきしょうのあみめ" },
    { "GBA screen colours", "Couleurs de l'écran GBA", "Farben wie am GBA", "Colori dello schermo GBA",
      "Colores de la pantalla GBA", "GBAカラー" },
    { "Border", "Bordure", "Rahmen", "Cornice", "Borde", "わく" },
    { "Reset to a mode's defaults", "Réglages d'un mode", "Standard eines Modus", "Predefiniti di una modalità",
      "Restablecer según el modo", "モードの初期値に戻す" },
    { "Show frames per second", "Images par seconde", "Bilder pro Sekunde", "Fotogrammi al secondo",
      "Ver imágenes por segundo", "FPS表示" },
    { "Audio", "Audio", "Audio", "Audio", "Audio", "サウンド" },
    { "Master volume", "Volume général", "Gesamtlautstärke", "Volume generale", "Volumen general", "全体の音量" },
    { "Music volume", "Volume musique", "Musiklautstärke", "Volume musica", "Volumen música", "音楽の音量" },
    { "Effects volume", "Volume effets", "Effektlautstärke", "Volume effetti", "Volumen efectos", "効果音の音量" },
    { "Japanese voices", "Voix japonaises", "Japanische Stimmen",
      "Voci giapponesi", "Voces japonesas", "日本語ボイス" },
    { "General", "Général", "Allgemein", "Generale", "General", "きほん" },
    { "Language", "Langue", "Sprache", "Lingua", "Idioma", "言語" },
    { "Save bank", "Banque de sauvegarde", "Speicherbank", "Banco di salvataggio", "Banco de partidas",
      "セーブバンク" },
    { "Discord status", "Statut Discord", "Discord-Status", "Stato Discord", "Estado en Discord", "Discordステータス" },
    { "Hide title hint", "Masquer l'aide du titre", "Titelhinweis ausblenden", "Nascondi aiuto del titolo",
      "Ocultar aviso del título", "タイトルの案内を非表示" },
    { "Hide touch controls", "Masquer les commandes tactiles", "Touch-Steuerung ausblenden",
      "Nascondi controlli touch", "Ocultar controles táctiles", "タッチボタンを非表示" },
    { "Touch button theme", "Thème des boutons tactiles", "Design der Touch-Tasten", "Tema dei tasti touch",
      "Tema de botones", "タッチボタンのテーマ" },
    { "Move touch buttons", "Déplacer les boutons tactiles", "Touch-Tasten verschieben", "Sposta i tasti touch",
      "Mover botones táctiles", "タッチボタンを移動" },
    { "HD", "HD", "HD", "HD", "HD", "HD" },
    { "HD text", "Texte HD", "HD-Text", "Testo HD", "Texto HD", "HDテキスト" },
    { "HD movies", "Vidéos HD", "HD-Videos", "Video HD", "Videos HD", "HDムービー" }, /* replacements for the cartridge movies */
    { "HD music", "Musique HD", "HD-Musik", "Musica HD", "Música HD", "HDミュージック" },
    { "HD cutscenes", "Cinématiques HD", "HD-Zwischensequenzen", "Filmati HD", "Cinemáticas HD", "HDムービー" },
    { "HD HUD", "ATH HD", "HD-HUD", "HUD HD", "HUD HD", "HD HUD" }, /* cards, battle HUD and title logo together */
    { "HD HUD (pilot)", "HUD HD (pilote)", "HD-HUD (Pilot)", "HUD HD (pilota)", "HUD HD (piloto)", "HD HUD (試験)" },
    { "HD-2D look", "Style HD-2D", "HD-2D-Optik", "Stile HD-2D", "Estilo HD-2D", "HD-2D表示" },
    { "HD movie audio", "Audio des vidéos HD", "HD-Video-Audio", "Audio video HD", "Audio de vídeos HD", "HDムービー音声" },
    { "HD text font", "Police du texte HD", "Schrift des HD-Texts", "Font del testo HD", "Fuente del texto HD", "HDテキストのフォント" },
    { "HD title and menus", "Titre et menus HD", "HD-Titel und -Menüs", "Titolo e menu HD", "Título y menús HD", "HDタイトルとメニュー" },
    { "Re:CoM mode", "Mode Re:CoM", "Re:CoM-Modus", "Modalità Re:CoM", "Modo Re:CoM", "Re:CoMモード" },
    { "Re:CoM settings", "Réglages Re:CoM", "Re:CoM-Einstellungen", "Impostazioni Re:CoM", "Ajustes Re:CoM",
      "Re:CoMオプション" },
    { "Other settings", "Autres réglages", "Weitere Einstellungen", "Altre impostazioni", "Otros ajustes", "そのほか" },
    { "Scene framing", "Cadrage des scènes", "Szenenausschnitt", "Inquadratura scene", "Encuadre de escenas", "シーンの表示" },
    { "Battle zoom", "Zoom en combat", "Kampfzoom", "Zoom battaglia", "Zoom en combate", "バトルズーム" },
    { "Audio filter", "Filtre audio", "Audiofilter", "Filtro audio", "Filtro de audio", "オーディオフィルター" },
    { "Choose the slot when saving", "Choisir l'emplacement", "Speicherplatz auswählen", "Scegli lo slot al salvataggio",
      "Elegir ranura al guardar", "セーブポイントでスロットを選択" },
    { "Moogle points notice", "Avis des points mog", "Mogry-Punkte anzeigen", "Avviso punti moguri",
      "Aviso de puntos moguri", "モーグリポイント通知" },
    { "Gold premium cards in decks", "Cartes premium dorées (decks)", "Goldene Premiumkarten (Decks)",
      "Carte premium dorate (mazzi)", "Naipes premium dorados (barajas)", "プレミアカードを金色に（デッキ）" },
    { "Return stocked cards", "Rendre les cartes en réserve", "Vorratskarten zurücknehmen",
      "Riprendi carte accumulate", "Devolver cartas acumuladas", "ストックをてふだに戻す" },
    { "Skip frames when slow", "Sauter des images si lent", "Bilder überspringen wenn langsam",
      "Salta fotogrammi se lento", "Saltar fotogramas si va lento", "遅い時はフレームを飛ばす" },
    { "More", "Plus", "Mehr", "Altro", "Más", "その他" },
    { "Controls", "Commandes", "Steuerung", "Controlli", "Controles", "コントロール" },
    { "Achievements", "Succès", "Erfolge", "Obiettivi", "Logros", "じっせき" },
    { "Achievements mode", "Mode des succès", "Erfolgsmodus", "Modalità obiettivi", "Modo de logros", "じっせきのモード" },
    { "Scenes", "Scènes", "Szenen", "Scene", "Escenas", "シーン" },
    { "Boss rematches", "Revanches de boss", "Boss-Revanchen", "Rivincite coi boss", "Revancha de jefes", "ボス再戦" },
    { "Cheats", "Codes", "Cheats", "Trucchi", "Trucos", "チート" },
    { "Back", "Retour", "Zurück", "Indietro", "Volver", "戻る" },
    { "Return to title screen", "Retour à l'écran titre", "Zurück zum Titelbildschirm",
      "Torna alla schermata del titolo", "Volver a la pantalla de título", "タイトル画面に戻る" },
    { "Quit the game", "Quitter le jeu", "Spiel beenden", "Esci dal gioco", "Salir del juego",
      "ゲームを終了" },
    { "Difficulty", "Difficulté", "Schwierigkeit", "Difficoltà", "Dificultad", "難しさ" },
    { "Fast dialogue", "Dialogues rapides", "Schnelle Dialoge", "Dialoghi veloci", "Diálogos rápidos",
      "会話を早く" },
    { "HD scenes in place of the events", "Scènes HD à la place des évènements", "HD-Szenen statt der Ereignisse",
      "Scene HD al posto degli eventi", "Reemplazar escenas por las HD", "イベントをHDシーンに置き換え" },
    { "Back", "Retour", "Zurück", "Indietro", "Volver", "戻る" },
    { "Version", "Version", "Version", "Versione", "Versión", "バージョン" },
    { "Difficulty", "Difficulté", "Schwierigkeit", "Difficoltà", "Dificultad", "難しさ" },
    { "HD text", "Texte HD", "HD-Text", "Testo HD", "Texto HD", "HDテキスト" },
    { "One-button dodge and stock", "Roulade et réserve en un bouton", "Ausweichen und Vorrat mit einer Taste",
      "Capriola e accumulo con un tasto", "Rodar y acumular con un botón", "ワンボタンそうさ" },
    { "Start", "Commencer", "Beginnen", "Inizia", "Comenzar", "はじめる" },
    { "Enter debug mode", "Entrer en mode debug", "Debug-Modus starten", "Entra in modalità debug", "Entrar al modo debug", "デバッグモード" },
    { "Unlock Riku", "Débloquer Riku", "Riku freischalten", "Sblocca Riku", "Desbloquear a Riku", "リクを解放" },
    { "Enemies fall in one hit", "Ennemis vaincus d'un coup", "Gegner fallen mit einem Treffer",
      "Nemici sconfitti con un colpo", "Enemigos caen de un golpe", "敵を一撃で倒す" },
    { "Infinite HP", "PV infinis", "Unendliche KP", "PS infiniti", "Vida infinita", "HP無限" },
    { "Quick states (F5 save, F8 load)", "États rapides (F5 sauver, F8 charger)", "Schnellstände (F5 sichern, F8 laden)",
      "Stati rapidi (F5 salva, F8 carica)", "Estados rápidos (F5 guarda, F8 carga)", "クイックステート (F5セーブ/F8ロード)" },
    { "Level 99 with every bonus", "Niveau 99 avec tous les bonus", "Stufe 99 mit allen Boni",
      "Livello 99 con tutti i bonus", "Nivel 99 con todos los bonos", "全ボーナスつきレベル99" },
    { "Every map card (9 each)", "Toutes les cartes de salle (9)", "Alle Raumkarten (je 9)",
      "Tutte le carte stanza (9)", "Todas las cartas de mapa (9 de cada una)", "全マップカード (9枚ずつ)" },
    { "Complete the journal", "Compléter le journal", "Tagebuch vervollständigen",
      "Completa il diario", "Completar el diario", "日記をすべてうめる" },
    { "Unlock all scenes", "Débloquer toutes les scènes", "Alle Szenen freischalten", "Sblocca tutte le scene",
      "Desbloquear todas las escenas", "シーンをすべてみられる" },
    { "Rebel mode", "Mode rebelle", "Rebellen-Modus", "Modalità ribelle", "Modo rebelde", "反逆モード" },
    { "Rebel mode", "Mode rebelle", "Rebellen-Modus", "Modalità ribelle", "Modo rebelde", "反逆モード" },
    { "Rebel mode achievements", "Succès du mode rebelle", "Erfolge des Rebellen-Modus", "Obiettivi modalità ribelle",
      "Logros del modo rebelde", "反逆モードのじっせき" },
    { "Debug mode", "Mode debug", "Debug-Modus", "Modalità debug", "Modo debug", "デバッグモード" },
    { "[ReKHCoM] GBA map logic", "[ReKHCoM] Logique carte GBA", "[ReKHCoM] GBA-Kartenlogik",
      "[ReKHCoM] Logica mappa GBA", "[ReKHCoM] Lógica del mapa GBA", "[ReKHCoM] GBAマップロジック" },
    { "GBA title brightness", "Luminosité du titre GBA", "GBA-Titelhelligkeit", "Luminosità titolo GBA",
      "Brillo del título GBA", "GBAタイトルの明るさ" },
    { "Back", "Retour", "Zurück", "Indietro", "Volver", "戻る" },
    { "Guard Armor", "Armure gardienne", "Panzerrüstor", "Guardia di Ferro", "Armadura", "ガードアーマー" }, /* the bosses as the cartridge's own cards name them */
    { "Trickmaster", "Maître des tours", "Stelzenknüppler", "Trickmaster", "Prestidigitador", "トリックマスター" },
    { "Jafar", "Jafar", "Dschafar", "Jafar", "Yafar", "ジャファー" },
    { "Hades", "Hadès", "Hades", "Ade", "Hades", "ハデス" },
    { "Ursula", "Ursula", "Ursula", "Ursula", "Úrsula", "アースラ" },
    { "Parasite Cage", "Parasitocage", "Parasitakel", "Parassigabbia", "Jaula parásita", "パラサイトケイジ" },
    { "Oogie Boogie", "Oogie Boogie", "Oogie Boogie", "Il Baubau", "Oogie Boogie", "ブギー" },
    { "Hook", "Crochet", "Hook", "Uncino", "Garfio", "フック" },
    { "Darkside", "Darkside", "Schattenborn", "Darkside", "Lado oscuro", "ダークサイド" },
    { "Dragon Maleficent", "Maléfique Dragon", "Malefiz-Drache", "Malefica-Drago", "Dragón", "マレフィセントドラゴン" },
    { "Riku", "Riku", "Riku", "Riku", "Riku", "リク" },
    { "Vexen", "Vexen", "Vexen", "Vexen", "Vexen", "ヴィクセン" },
    { "Battle tutorial 1", "Tutoriel de combat 1", "Kampf-Tutorial 1", "Tutorial di battaglia 1", "Tutorial de combate 1", "バトルチュートリアル1" },
    { "Battle tutorial 2", "Tutoriel de combat 2", "Kampf-Tutorial 2", "Tutorial di battaglia 2", "Tutorial de combate 2", "バトルチュートリアル2" },
    { "Back", "Retour", "Zurück", "Indietro", "Volver", "戻る" },
    /* the GBA's A, B, L, R, Start and Select, by what they do in the game */
    { "Use card / Accept", "Jouer la carte / Valider", "Karte einsetzen / OK", "Usa carta / Conferma",
      "Usar carta / Aceptar", "カードをつかう / 決定" },
    { "Jump / Back", "Sauter / Retour", "Springen / Zurück", "Salta / Indietro", "Saltar / Volver", "ジャンプ / 戻る" },
    { "Card to the left", "Carte de gauche", "Karte links", "Carta a sinistra", "Carta de la izquierda", "左のカード" },
    { "Card to the right", "Carte de droite", "Karte rechts", "Carta a destra", "Carta de la derecha", "右のカード" },
    { "Start", "Start", "Start", "Start", "Start", "スタート" },
    { "Select", "Select", "Select", "Select", "Select", "セレクト" },
    { "Up", "Haut", "Oben", "Su", "Arriba", "上" },
    { "Down", "Bas", "Unten", "Giù", "Abajo", "下" },
    { "Left", "Gauche", "Links", "Sinistra", "Izquierda", "左" },
    { "Right", "Droite", "Rechts", "Destra", "Derecha", "右" },
    { "Stock / Close deck gaps", "Stock / Combler le deck", "Stock / Decklücken schließen", "Accumula / Compatta mazzo",
      "Acumular / Compactar baraja", "ストック / デッキをつめる" },
    { "Dodge roll / Place card", "Esquive / Placer la carte", "Ausweichen / Karte einfügen", "Schiva / Inserisci carta",
      "Esquivar / Colocar carta", "ドッジ / カードをいれる" },
    { "Return cards", "Rendre les cartes", "Karten zurückgeben", "Restituisci carte", "Devolver cartas", "カードを戻す" },
    { "Restore controls", "Rétablir les commandes", "Steuerung zurücksetzen", "Ripristina controlli", "Restablecer controles", "初期値に戻す" },
    { "Nintendo controller", "Manette Nintendo", "Nintendo-Controller", "Controller Nintendo", "Mando Nintendo", "ニンテンドーのコントローラー" },
    { "Nintendo button order", "Boutons façon Nintendo", "Tasten wie bei Nintendo", "Tasti come Nintendo",
      "Botones como en Nintendo", "ニンテンドーのならび" },
    { "Button pictures", "Dessin des boutons", "Bild der Tasten", "Disegno dei tasti", "Dibujo de los botones", "ボタンのえ" },
    { "Accept and back buttons", "Boutons valider et retour", "Tasten für OK und Zurück", "Tasti conferma e indietro",
      "Botones aceptar y volver", "決定とキャンセルのボタン" },
    { "Back", "Retour", "Zurück", "Indietro", "Volver", "戻る" },
    { "Auto: as imported", "Auto : tel qu'importé", "Auto: wie importiert", "Auto: come importato", "Auto: como se importó", "自動: 取り込んだまま" },
    { "English voices", "Voix anglaises", "Englische Stimmen", "Voci inglesi", "Voces en inglés", "英語の音声" },
    { "Japanese voices", "Voix japonaises", "Japanische Stimmen", "Voci giapponesi", "Voces en japonés", "日本語の音声" },
    { "Look for voices again", "Rechercher les voix", "Stimmen neu suchen", "Cerca di nuovo le voci", "Buscar voces de nuevo", "音声を再確認" },
    { "Get the other voices (Steam)", "Autres voix (Steam)", "Andere Stimmen (Steam)", "Altre voci (Steam)", "Conseguir otras voces (Steam)", "ほかの音声（Steam）" },
    { "Back", "Retour", "Zurück", "Indietro", "Volver", "戻る" },
};
static const char* const sHdMediaHelp[LANG_COUNT] = { /* no address here: "Get the other voices" opens it */
    "The voices of the HD movies: Re:CoM's English or Japanese dub, apart from the text, subtitles and GBA Undub. Auto "
    "plays them as imported. A grey one is not imported yet: switch your PC game to that language, import its HD "
    "movies again from the launcher, then Look for voices again.",
    "Les voix des vidéos HD : doublage anglais ou japonais de Re:CoM, à part du texte, des sous-titres et de l'Undub "
    "GBA. Auto les lit telles qu'importées. Gris : pas encore importé ; passe ton jeu PC dans cette langue, réimporte "
    "ses vidéos HD depuis le lanceur, puis Rechercher les voix.",
    "Die Stimmen der HD-Videos: englische oder japanische Synchro von Re:CoM, getrennt von Text, Untertiteln und GBA-"
    "Undub. Auto spielt sie wie importiert. Grau: noch nicht importiert; stelle dein PC-Spiel auf diese Sprache, "
    "importiere seine HD-Videos im Launcher erneut, dann Stimmen neu suchen.",
    "Le voci dei video HD: doppiaggio inglese o giapponese di Re:CoM, a parte testo, sottotitoli e Undub GBA. Auto le "
    "usa come importate. Grigio: non ancora importato; passa il gioco PC a quella lingua, reimporta i video HD dal "
    "launcher, poi Cerca di nuovo le voci.",
    "Las voces de los vídeos HD: el doblaje inglés o japonés de Re:CoM, aparte del texto, los subtítulos y el Undub de "
    "GBA. Auto los usa tal como se importaron. En gris: aún no importado; pon tu juego de PC en ese idioma, vuelve a "
    "importar sus vídeos HD desde el launcher y elige Buscar voces de nuevo.",
    "HDムービーの音声です（Re:CoMの英語か日本語）。文字・じまく・GBA Undubとは別です。自動は取り込んだままです。"
    "グレーはまだ取り込まれていません。PCのゲームの言語を変えて、ランチャーでHDムービーを取り込み直し、音声を再確認してください。"
};
static const char* const sCheatsTitle[LANG_COUNT] = { "Cheats", "Codes", "Cheats", "Trucchi", "Trucos", "チート" };
static const char* const sCheatsHelp[LANG_COUNT] = {
    "Debug: title screen only. Level, cards, journal: on the map; then save.",
    "Debug : écran titre. Niveau, cartes, journal : sur la carte.",
    "Debug: nur im Titel. Stufe, Karten, Tagebuch: auf der Karte.",
    "Debug: solo dal titolo. Livello, carte, diario: sulla mappa.",
    "Debug: solo en el título. Nivel, cartas y diario: en el mapa; luego guarda.",
    "デバッグはタイトルで。レベル・カード・日記はマップ上で。セーブすると有効になります。",
};
static const char* const sRematchTitle[LANG_COUNT] = { "Boss rematches", "Revanches de boss", "Boss-Revanchen",
    "Rivincite coi boss", "Revancha de jefes", "ボス再戦" };
static const char* const sRematchHelp[LANG_COUNT] = {
    "Bosses already beaten, from a room. You come back here; nothing from the fight is kept.",
    "Boss déjà vaincus, depuis une salle. Retour ici ; rien du combat n'est gardé.",
    "Besiegte Bosse, aus einem Raum. Danach zurück hierher; nichts vom Kampf bleibt.",
    "Boss già sconfitti, da una stanza. Si torna qui; nulla del combattimento resta.",
    "Jefes ya vencidos, desde una sala. Vuelves aquí; no se conserva nada del combate.",
    "倒したボスと再戦（部屋から）。終了後ここへ戻り、戦闘の結果は残りません。",
};
static const char* const sCheatDone[LANG_COUNT] = {
    "Cheat applied", "Code appliqué", "Cheat angewendet", "Trucco applicato", "Truco aplicado", "チートを使う",
};
static const char* const sNgTitle[LANG_COUNT] = { "New game", "Nouvelle partie", "Neues Spiel", "Nuova partita",
    "Nueva partida", "ニューゲーム" };
static const char* const sVersions[2][LANG_COUNT] = {
    { "Original", "Originale", "Original", "Originale", "Original", "オリジナル" },
    { "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories",
      "Re:Chain of Memories", "Re:チェイン オブ メモリーズ" },
};
/* New game page: what the selected row means, under the list. */
static const char* const sNgDescOriginal[LANG_COUNT] = {
    "The original Game Boy Advance version, exactly as on the cartridge.",
    "La version Game Boy Advance originale, exactement comme sur la cartouche.",
    "Die originale Game-Boy-Advance-Version, genau wie auf dem Modul.",
    "La versione originale per Game Boy Advance, esattamente come sulla cartuccia.",
    "La versión original de Game Boy Advance, exactamente como en el cartucho.",
    "ゲームボーイアドバンスそのままのオリジナル。",
};
static const char* const sNgDescRecom[LANG_COUNT] = {
    "With improvements from Re:Chain of Memories (PS2): difficulty levels and faster dialogue.",
    "Avec les améliorations de Re:Chain of Memories (PS2) : niveaux de difficulté et dialogues rapides.",
    "Mit Verbesserungen aus Re:Chain of Memories (PS2): Schwierigkeitsgrade und schnellere Dialoge.",
    "Con i miglioramenti di Re:Chain of Memories (PS2): livelli di difficoltà e dialoghi più rapidi.",
    "Con mejoras de Re:Chain of Memories (PS2): niveles de dificultad y diálogos más rápidos.",
    "Re:チェイン オブ メモリーズ (PS2) の改良入り：難しさの選択と会話の高速化。",
};
static const char* const sNgDescDifficulty[3][LANG_COUNT] = {
    { "As the original: the cartridge's damage.", "Comme l'original : les dégâts de la cartouche.",
      "Wie das Original: der Schaden des Moduls.", "Come l'originale: i danni della cartuccia.",
      "Como el original: el daño del cartucho.", "オリジナルと同じダメージ。" },
    { "You take 50% damage; enemies take 125%.", "Vous subissez 50 % des dégâts ; les ennemis en subissent 125 %.",
      "Du erleidest 50 % Schaden; Gegner 125 %.", "Subisci il 50% dei danni; i nemici il 125%.",
      "Recibes un 50 % de daño; los enemigos, un 125 %.", "プレイヤーの被ダメージは50%、敵は125%。" },
    { "You take 150% damage; enemies take 80%.", "Vous subissez 150 % des dégâts ; les ennemis en subissent 80 %.",
      "Du erleidest 150 % Schaden; Gegner 80 %.", "Subisci il 150% dei danni; i nemici l'80%.",
      "Recibes un 150 % de daño; los enemigos, un 80 %.", "プレイヤーの被ダメージは150%、敵は80%。" },
};
static const char* const sNgDescHd[LANG_COUNT] = {
    "Dialogue drawn with a crisp font at the window's resolution.",
    "Dialogues tracés avec une police nette à la résolution de la fenêtre.",
    "Dialoge in einer scharfen Schrift in Fensterauflösung.",
    "Dialoghi disegnati con un carattere nitido alla risoluzione della finestra.",
    "Diálogos con una fuente nítida a la resolución de la ventana.",
    "会話をウィンドウ解像度のくっきりしたフォントで表示。",
};
static const char* const sNgDescHdMusic[LANG_COUNT] = {
    "Re:Chain of Memories' soundtrack from your KH HD 1.5+2.5 in place of the cartridge's music.",
    "La bande-son de Re:Chain of Memories de votre KH HD 1.5+2.5 à la place de la musique de la cartouche.",
    "Der Soundtrack von Re:Chain of Memories aus deinem KH HD 1.5+2.5 statt der Musik des Moduls.",
    "La colonna sonora di Re:Chain of Memories del tuo KH HD 1.5+2.5 al posto della musica della cartuccia.",
    "La banda sonora de Re:Chain of Memories de tu KH HD 1.5+2.5 en lugar de la música del cartucho.",
    "カートリッジの音楽の代わりにKH HD 1.5+2.5のRe:チェイン オブ メモリーズのサウンドトラック。",
};
static const char* const sNgDescHdMovies[LANG_COUNT] = {
    "Replaces supported GBA movies with HD versions. Credits use the GBA version.",
    "Remplace les vidéos GBA compatibles par leurs versions HD. Le générique reste celui de la GBA.",
    "Ersetzt unterstützte GBA-Videos durch HD-Versionen. Der Abspann bleibt in der GBA-Fassung.",
    "Sostituisce i filmati GBA compatibili con le versioni HD. I titoli di coda restano quelli GBA.",
    "Reemplaza los vídeos compatibles de GBA por sus versiones HD. Los créditos conservan la versión de GBA.",
    "対応するGBAのムービーをHDムービーに置き換えます。スタッフロールはGBAのままです。",
};
static const char* const sNgDescHdScenes[LANG_COUNT] = {
    "Story scenes that Re:CoM has as movies play them instead (English voices, subtitles in your language).",
    "Les scènes que Re:CoM a en vidéo les jouent à la place (voix anglaises, sous-titres dans votre langue).",
    "Szenen, die Re:CoM als Video hat, laufen stattdessen so (englische Stimmen, Untertitel in deiner Sprache).",
    "Le scene che Re:CoM ha come video vengono riprodotte così (voci inglesi, sottotitoli nella tua lingua).",
    "Las escenas que Re:CoM tiene en video se ven así (voces en inglés, subtítulos en tu idioma).",
    "Re:CoMでムービーになっている場面はそれで再生（英語音声、じまくはゲームの言語）。",
};
static const char* const sNgDescHdHud[LANG_COUNT] = {
    "The HUD is what is drawn over the game: cards, HP, battle words and the title's logo, in Re:CoM's HD art.",
    "L'ATH est ce qui s'affiche par-dessus le jeu : cartes, PV, mots de combat et logo du titre, en art HD de Re:CoM.",
    "Das HUD ist, was über dem Spiel liegt: Karten, KP, Kampfwörter und das Titellogo, in Re:CoMs HD-Grafik.",
    "L'HUD è ciò che appare sopra il gioco: carte, PV, parole di battaglia e logo del titolo, con la grafica HD di Re:CoM.",
    "El HUD es lo que se dibuja sobre el juego: cartas, vida, palabras de combate y el logo del título, con el arte HD de Re:CoM.",
    "HUDはゲームの上に表示されるもの（カード、HP、戦闘の文字、タイトルロゴ）で、Re:CoMのHDの絵になります。",
};
static const char* const sNgDescQol[LANG_COUNT] = {
    "One button for the dodge roll and for stocking cards (" B_CARD_L "+" B_CARD_R ").",
    "Un bouton pour la roulade et pour la réserve (" B_CARD_L "+" B_CARD_R ").",
    "Eine Taste für Ausweichen und Vorrat (" B_CARD_L "+" B_CARD_R ").",
    "Un tasto per la capriola e per l'accumulo (" B_CARD_L "+" B_CARD_R ").",
    "Un botón para rodar y para acumular cartas (" B_CARD_L "+" B_CARD_R ").",
    "ドッジロールとカードストック（" B_CARD_L "+" B_CARD_R "）を別のボタンで使う。",
};
static const char* const sNgDescStart[LANG_COUNT] = {
    "Everything here can be changed later with " B_START " + " B_SELECT ".",
    "Tout peut être changé plus tard avec " B_START " + " B_SELECT ".",
    "Alles lässt sich später mit " B_START " + " B_SELECT " ändern.",
    "Tutto si può cambiare in seguito con " B_START " + " B_SELECT ".",
    "Todo se puede cambiar después con " B_START " + " B_SELECT ".",
    "あとから " B_START " + " B_SELECT " で変更できます。",
};

static const char* NewGameDescription(int item, int l) {
    switch (item) {
        case ITEM_NG_VERSION: return sNgRecom ? sNgDescRecom[l] : sNgDescOriginal[l];
        case ITEM_NG_DIFFICULTY: return sNgDescDifficulty[SDL_clamp(gPortConfig.ps2Difficulty, 0, 2)][l];
        case ITEM_NG_HDTEXT: return sNgDescHd[l];
        case ITEM_NG_QOL: return sNgDescQol[l];
        default: return sNgDescStart[l];
    }
}

static const char* const sPs2Title[LANG_COUNT] = { "Re:Chain of Memories", "Re:Chain of Memories",
    "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:チェイン オブ メモリーズ" };

static const char* const sTitle[LANG_COUNT] = { "Options", "Options", "Optionen", "Opzioni", "Opciones",
    "オプション",
};
static const char* const sHelp[LANG_COUNT] = {
    B_UD " Select   " B_LR " Change   " B_NO " Back",
    B_UD " Choisir   " B_LR " Modifier   " B_NO " Retour",
    B_UD " Wählen   " B_LR " Ändern   " B_NO " Zurück",
    B_UD " Scegli   " B_LR " Cambia   " B_NO " Indietro",
    B_UD " Elegir   " B_LR " Cambiar   " B_NO " Volver",
    B_UD " 選択   " B_LR " 変更   " B_NO " 戻る",
};
static const char* const sHelpNg[LANG_COUNT] = {
    B_UD " Select   " B_LR " Change   " B_OK " Start",
    B_UD " Choisir   " B_LR " Modifier   " B_OK " Commencer",
    B_UD " Wählen   " B_LR " Ändern   " B_OK " Beginnen",
    B_UD " Scegli   " B_LR " Cambia   " B_OK " Inizia",
    B_UD " Elegir   " B_LR " Cambiar   " B_OK " Comenzar",
    B_UD " 選択   " B_LR " 変更   " B_OK " はじめる",
};
static const char* const sHelpControls[LANG_COUNT] = {
    B_LR " Controller or keyboard   " B_OK " Change   " B_NO " Back",
    B_LR " Manette ou clavier   " B_OK " Modifier   " B_NO " Retour",
    B_LR " Controller oder Tastatur   " B_OK " Ändern   " B_NO " Zurück",
    B_LR " Controller o tastiera   " B_OK " Cambia   " B_NO " Indietro",
    B_LR " Mando o teclado   " B_OK " Cambiar   " B_NO " Volver",
    B_LR " コントローラー / キーボード   " B_OK " 変更   " B_NO " 戻る",
};
static const char* const sHelpCapture[2][LANG_COUNT] = { /* while a new button is awaited: keyboard, controller */
    { "Esc: cancel   Delete: no key", "Échap : annuler   Suppr : aucune touche", "Esc: abbrechen   Entf: keine Taste",
      "Esc: annulla   Canc: nessun tasto", "Esc: cancelar   Supr: sin tecla", "Esc: やめる   Delete: なし" },
    { "Press the button you want to use", "Appuie sur le bouton à utiliser", "Drücke die gewünschte Taste",
      "Premi il tasto che vuoi usare", "Pulsa el botón que quieras usar", "つかうボタンをおしてください" },
};
static const char* const sControlsTitle[2][LANG_COUNT] = {
    { "Controls: keyboard", "Commandes : clavier", "Steuerung: Tastatur", "Controlli: tastiera", "Controles: teclado",
      "コントロール: キーボード" },
    { "Controls: controller", "Commandes : manette", "Steuerung: Controller", "Controlli: controller", "Controles: mando",
      "コントロール: コントローラー" },
};
static const char* const sTitleHint[LANG_COUNT] = { "SELECT  OPTIONS", "SELECT  OPTIONS", "SELECT  OPTIONEN",
                                                    "SELECT  OPZIONI", "SELECT  OPCIONES",
    "SELECT  オプション",
};
static const char* const sDifficulty[3][LANG_COUNT] = {
    { "Standard", "Standard", "Standard", "Standard", "Estándar", "スタンダード" },
    { "Beginner", "Débutant", "Anfänger", "Principiante", "Principiante", "ビギナー" },
    { "Proud", "Expert", "Profi", "Esperto", "Experto", "プラウド" },
};
static const char* const sTouchWithPad[LANG_COUNT] = { /* Hide touch controls: while a controller is used (#710) */
    "With controller", "Avec manette", "Mit Controller", "Con controller", "Con mando", "コントローラー使用時" };
static const char* const sOnOff[2][LANG_COUNT] = {
    { "Off", "Non", "Aus", "No", "No", "オフ" },
    { "On", "Oui", "An", "Sì", "Sí", "オン" },
};
static const char* const sGbaMapValue[3][LANG_COUNT] = {
    { "No", "Non", "Nein", "No", "No", "いいえ" },
    { "Yes", "Oui", "Ja", "Sì", "Sí", "はい" },
    { "No (Improved)", "Non (Amélioré)", "Nein (Verbessert)", "No (Migliorato)", "No (Mejorado)", "いいえ(改良)" },
};
static const char* const sViews[PORT_VIEW_COUNT][LANG_COUNT] = {
    { "Original 240x160", "Originale 240x160", "Original 240x160", "Originale 240x160", "Original 240x160", "オリジナル 240x160" },
    { "Wide 284x160", "Large 284x160", "Breit 284x160", "Panoramica 284x160", "Panorámica 284x160", "ワイド 284x160" },
    { "Extended 320x180", "Étendue 320x180", "Erweitert 320x180", "Estesa 320x180", "Ampliada 320x180", "ワイド＋ 320x180" },
    { "Maximum 384x216", "Maximale 384x216", "Maximal 384x216", "Massima 384x216", "Máxima 384x216", "いちばん広い 384x216" },
    { "Auto (fill window)", "Auto (remplir)", "Auto (füllen)", "Auto (riempi)", "Auto (llenar ventana)", "自動 (画面に合わせる)" },
    { "CRT 320x240", "CRT 320x240", "CRT 320x240", "CRT 320x240", "CRT 320x240", "CRT 320x240" },
};
static const char* const sCrtOutputs[4] = { "240p 320x240", "240p 1920x240 (x6)", "240p 2560x240 (x8)", "480p 640x480" };
static const char* const sZoomHeavy[LANG_COUNT] = {
    "Demanding: needs a fast PC for 60 fps", "Exigeant : un PC rapide pour 60 i/s",
    "Anspruchsvoll: schneller PC für 60 fps", "Impegnativo: serve un PC veloce per 60 fps",
    "Exigente: requiere un PC potente para 60 fps", "高負荷：60fpsには高性能なPCが必要",
};
static const char* const sScales[PORT_SCALE_COUNT][LANG_COUNT] = {
    { "Integer", "Entière", "Ganzzahlig", "Intera", "Entero", "ドットばい" },
    { "Fit", "Ajuster", "Einpassen", "Adatta", "Ajustar", "合わせる" },
    { "Stretch", "Étirer", "Strecken", "Allunga", "Estirar", "引きのばし" },
};
static const char* const sFilters[PORT_FILTER_COUNT][LANG_COUNT] = {
    { "Sharp", "Net", "Scharf", "Nitido", "Nítido", "シャープ" },
    { "Pixel art", "Pixel art", "Pixel-Art", "Pixel art", "Pixel art", "ドット絵" },
    { "Smooth", "Lisse", "Weich", "Morbido", "Suave", "なめらか" },
};
static const char* const sHudSizes[3][LANG_COUNT] = {
    { "Original", "Original", "Original", "Originale", "Original", "オリジナル" },
    { "Large", "Grand", "Groß", "Grande", "Grande", "おおきい" },
    { "Larger", "Plus grand", "Größer", "Più grande", "Más grande", "もっとおおきい" },
};
static const char* const sSceneFraming[3][LANG_COUNT] = {
    { "Adjusted", "Ajusté", "Angepasst", "Adattato", "Ajuste", "ちょうせい" },
    { "Extended", "Étendu", "Erweitert", "Esteso", "Extendido", "かくちょう" },
    { "Original shot", "Plan original", "Originalausschnitt", "Inquadratura originale", "Plano original", "原作のがかく" },
};
static const char* const sSceneFramingNote[3][LANG_COUNT] = {
    {
        "Close framing; honors-approved scenes use your chosen zoom. Dialogue and HUD keep their own zoom.",
        "Cadrage rapproché ; les scènes validées avec les honneurs utilisent le zoom choisi. Dialogues et interface gardent leur zoom.",
        "Naher Ausschnitt; mit Auszeichnung freigegebene Szenen nutzen den gewählten Zoom. Dialoge und HUD behalten ihren Zoom.",
        "Inquadratura ravvicinata; le scene approvate con lode usano lo zoom scelto. Dialoghi e HUD mantengono il proprio zoom.",
        "Encuadre cercano; las escenas aprobadas con honores usan el zoom elegido. Diálogos y HUD conservan su propio zoom.",
        "近いがかくで表示し、特に高くひょうかされたしょうにん済みシーンは選択したズームを使います。会話とHUDのズームは変わりません。",
    },
    {
        "Every scene uses your chosen zoom, as in gameplay.",
        "Toutes les scènes utilisent le zoom choisi, comme en jeu.",
        "Alle Szenen nutzen den gewählten Zoom, wie im Spiel.",
        "Tutte le scene usano lo zoom scelto, come durante il gioco.",
        "Todas las escenas usan el zoom elegido, como al jugar.",
        "すべてのシーンで、プレイ中と同じく選択したズームを使います。",
    },
    {
        "Close framing in every scene, including honors-approved ones. Dialogue and HUD keep their own zoom.",
        "Cadrage rapproché pour toutes les scènes, même celles validées avec les honneurs. Dialogues et interface gardent leur zoom.",
        "Naher Ausschnitt in allen Szenen, auch bei Freigabe mit Auszeichnung. Dialoge und HUD behalten ihren Zoom.",
        "Inquadratura ravvicinata per tutte le scene, anche quelle approvate con lode. Dialoghi e HUD mantengono il proprio zoom.",
        "Encuadre cercano en todas las escenas, incluidas las aprobadas con honores. Diálogos y HUD conservan su propio zoom.",
        "特に高くひょうかされたしょうにん済みシーンもふくめ、すべて近いがかくで表示します。会話とHUDのズームは変わりません。",
    },
};
static const char* const sAspect[PORT_ASPECT_COUNT][LANG_COUNT] = {
    { "Fill window", "Remplir la fenêtre", "Fenster füllen", "Riempi finestra", "Llenar ventana", "ウィンドウに合わせる" },
    { "16:9", "16:9", "16:9", "16:9", "16:9", "16:9" },
    { "21:9", "21:9", "21:9", "21:9", "21:9", "21:9" },
    { "Force 21:9", "Forcer 21:9", "21:9 erzwingen", "Forza 21:9", "Forzar 21:9", "21:9にこてい" },
    { "Force 32:9", "Forcer 32:9", "32:9 erzwingen", "Forza 32:9", "Forzar 32:9", "32:9にこてい" },
    { "4:3", "4:3", "4:3", "4:3", "4:3", "4:3" },
    { "GBA 3:2", "GBA 3:2", "GBA 3:2", "GBA 3:2", "GBA 3:2", "GBA 3:2" },
};
static const char* const sPressA[LANG_COUNT] = { B_OK " Apply", B_OK " Appliquer", B_OK " Übernehmen", B_OK " Applica",
    B_OK " Aplicar", B_OK " 決定" };
static const char* const sIntegralReference[LANG_COUNT] = { "integer", "entière", "ganzzahlig", "intera", "íntegra", "せいすう" };
static const char* const sDesktop[LANG_COUNT] = { "Desktop", "Bureau", "Desktop", "Desktop", "Escritorio",
    "デスクトップ",
};
static const char* const sAutoOnly[LANG_COUNT] = { "(Auto view)", "(vue Auto)", "(Auto-Ansicht)", "(vista Auto)",
                                                   "(vista Auto)",
    "(自動表示のみ)",
};

static const int sViewOrder[PORT_VIEW_COUNT] = { PORT_VIEW_AUTO, PORT_VIEW_ORIGINAL, PORT_VIEW_WIDE,
                                                 PORT_VIEW_EXTENDED, PORT_VIEW_MAXIMUM, PORT_VIEW_CRT };

static int sOpen;
static int sTouchEdit; /* the touch layout editor is open (PortUiTouchEdit) */
/* the game's own menu sounds as the overlay opens and closes (taken by
   port_main once the menu's sound context is set up / the game's is back):
   its field menu opens with SYS_CANSEL and closes with SYS_CLOSE */
static int sOpenSound, sCloseSound;
static int sCursor;
static int sScroll;
static int sTitleHintFrames;
static char sNotice[96];
static int sNoticeFrames;
static int sSkipPrompt;
static int sModeW[64], sModeH[64], sModeCount;

/* ---- drawing ------------------------------------------------------------------ */

static uint32_t* sFb;
static int sFbW, sFbH;

static int Lang(void) {
#ifdef VERSION_EU
    return gLanguage < LANG_COUNT ? (int)gLanguage : LANG_EN;
#elif defined(VERSION_JP)
    return LANG_JA;
#else
    return LANG_EN;
#endif
}

#ifdef VERSION_JP
/* Japanese characters: drawn from the cartridge's Shift-JIS font, 10 pixels apart. */
#define JP_CHAR 0x1000000
#define JP_ADVANCE 10
int PortCodepointToSjis(unsigned cp);
void GetSjisGlyph(uint16_t code, uint16_t* glyph, uint8_t* bank);
extern void* gMsgFontBank0Frames[];
extern void* gMsgFontBank1Frames[];
extern void* gMsgFontBank2Frames[];
extern void* gMsgFontBank3Frames[];
extern const uint8_t gMsgFontBank0Tiles[];
extern const uint8_t gMsgFontBank1Tiles[];
extern const uint8_t gMsgFontBank2Tiles[];
extern const uint8_t gMsgFontBank3Tiles[];
#endif

/* Next character of a UTF-8 string as a code of the game's Latin font. */
static int NextChar(const char** s) {
    const unsigned char* p = (const unsigned char*)*s;
    uint32_t c = *p++;

    if (c < 32 && c != '\t' && c != '\n' && c != '\r') { /* a button (B_OK...) */
        int icon = UI_ICON | (int)c;
        if (c == (uint32_t)(unsigned char)B_BOUND[0] && *p)
            icon |= 0x100 | (*p++ - '@') << 16;
        *s = (const char*)p;
        return icon;
    }
    if (c >= 0xE0 && p[0] && p[1]) {
        c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63);
        p += 2;
    } else if (c >= 0xC0 && p[0]) {
        c = ((c & 31) << 6) | (p[0] & 63);
        p += 1;
    }
    *s = (const char*)p;
    switch (c) {
        case 0x2191:
            return 0x0A;
        case 0x2193:
            return 0x0B;
        case 0x2190:
            return 0x0C;
        case 0x2192:
            return 0x0D;
        case 0x25CB:
            return 0x0E;
        case 0x153:
            return 0x9C; /* the oe letters, where Windows-1252 and the cartridge's font keep them: "Sans-coeur" read "Sans-c?ur" */
        case 0x152:
            return 0x8C;
        case 0xFF1A:
            return ':'; /* the Japanese font has no full-width colon */
    }
#ifdef VERSION_JP
    if (c >= 0x3000 || c == 0x2026) /* the ellipsis too, a full cell in that font */
        return JP_CHAR | (int)c; /* kana, kanji and full-width forms */
#endif
    return c < 256 ? (int)c : '?';
}

/* One look for every window of ours, over the title and in play: the white sheet with the light on the chosen row, its
   owner's design (v3.1.0 to v3.1.7 drew them as the field menu once the game had begun; the owner wants this one). */
static int GameLook(void) { return 0; }
#define MENU_LOOK(title, game) (GameLook() ? (game) : (title))
#define MENU_PAPER MENU_LOOK(0xFFFFFFFFu, 0xFF000000u)
#define MENU_EDGE MENU_LOOK(0xFFD8D8D8u, 0xFF101848u) /* the letters' shadow */
#define MENU_INK MENU_LOOK(0xFF080808u, 0xFFF8F8F8u)
#define MENU_GREY MENU_LOOK(0xFFB5ADADu, 0xFF2050D8u)
#define MENU_SHADE 0xFFB5B5B5u
#define MENU_RED 0xFFFF1000u
#define MENU_RED_DARK MENU_LOOK(0xFF9C1000u, 0xFFF8C848u) /* headings and arrows */
#define MENU_DIM MENU_LOOK(0xFF9C9494u, 0xFF7088B8u)
#define MENU_FRAME MENU_LOOK(0xFFB5ADADu, 0xFFA0A0A0u) /* the message window's edge */

static void Pixel(int x, int y, uint32_t c) {
    if (x >= 0 && y >= 0 && x < sFbW && y < sFbH)
        sFb[y * sFbW + x] = c;
}

static uint32_t Mix(uint32_t a, uint32_t b, int t) {
    uint32_t r = (((a >> 16) & 255) * (256 - t) + ((b >> 16) & 255) * t) >> 8;
    uint32_t g = (((a >> 8) & 255) * (256 - t) + ((b >> 8) & 255) * t) >> 8;
    uint32_t bl = ((a & 255) * (256 - t) + (b & 255) * t) >> 8;
    return 0xFF000000u | (r << 16) | (g << 8) | bl;
}

/* The port's own menus keep native layout, but rasterize their font at output
   resolution with HUD HD. Record paint order so modal panels and fades also
   cover/shade text that has already been queued. */
int PortHdWordsOn(void); /* port_config.c */
int PortPortableHdReady(void); /* the HD text's backend */
static struct { int code, x, y, alive, pw, run; uint32_t face, shadow; } sHdUiGlyphs[2048];
static int sHdUiCount, sHdUiRun, sHdUiInText;
static uint32_t* sHdUiFrame;
/* where the last queue was drawn: TextWidth measures the next one's HD letters with it */
static SDL_Renderer* sHdUiRenderer;
static float sHdUiScale;

/* The panel's picture with the HUD HD: the HD title's illustration (the poster) under the canvas where the cartridge's
   debug-menu Sora is; the canvas leaves those pixels clear (its veil over the list stays, as translucent white). */
static int sHdArt[4]; /* x, y, w, h on the canvas; w 0: no HD picture this frame */

int PortUiHdArtUnder(SDL_Renderer* renderer, float x, float y, float scale) {
    extern int PortHdTitleArtDraw(SDL_Renderer*, float, float, float, float);
    SDL_FRect r = { x + sHdArt[0] * scale, y + sHdArt[1] * scale, sHdArt[2] * scale, sHdArt[3] * scale };
    if (sHdArt[2] <= 0)
        return 0;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255); /* the panel's white, under the poster's soft edges */
    SDL_RenderFillRect(renderer, &r);
    return PortHdTitleArtDraw(renderer, r.x, r.y, r.w, r.h);
}

/* a queued glyph's HD advance; the cartridge font's (scaled) for the arrows and kana, which the HD face draws
   full-width (an em each), and where it has none; and for spaces: KHMenu's is a third of the pixel font's, which
   ran words together ("Colores LCD", "Cinemáticas HD") once each text was fitted to its box */
static float CodeAdvance(SDL_Renderer* renderer, int code, int pw, float scale) {
    extern float PortHdTextUiAdvance(SDL_Renderer*, int, float);
    extern int PortHdTextUiInk(SDL_Renderer*, int, float, int*);
    int left, ink = code == ' ' ? 0 : PortHdTextUiInk(renderer, code, scale, &left);
    float a = code > 255 || code == ' ' ? 0 : PortHdTextUiAdvance(renderer, code, scale);
    if (ink > 0) /* optical spacing: its ink and the pixel font's one-pixel gap (KHMenu's own side bearings are
                    uneven: a wide L, a tight C, "LCD" read as "L CD") */
        return ink + scale;
    return a > 0 ? a : pw * scale;
}

static float Advance(SDL_Renderer* renderer, int i, float scale) {
    return CodeAdvance(renderer, sHdUiGlyphs[i].code, sHdUiGlyphs[i].pw, scale);
}

/* where a glyph's pen goes so its ink starts at x (Advance's optical spacing) */
static float InkPen(SDL_Renderer* renderer, int i, float scale, float x) {
    extern int PortHdTextUiInk(SDL_Renderer*, int, float, int*);
    int left;
    return sHdUiGlyphs[i].code != ' ' && PortHdTextUiInk(renderer, sHdUiGlyphs[i].code, scale, &left) > 0 ? x - left : x;
}

void PortUiHdDraw(SDL_Renderer* renderer, float x, float y, float scale) {
    extern void PortHdTextUiGlyph(SDL_Renderer*, int, float, float, float, float, uint32_t, uint32_t);
    extern int PortHdMenuLightDraw(SDL_Renderer*, float, float, float, uint64_t, float, float);
    extern uint64_t PortUiMenuLightTicks(void);
    int i, j, k;
    if (!PortHdWordsOn()) return;
    sHdUiRenderer = renderer;
    sHdUiScale = scale;
    /* each text in the box its pixel letters take, spaced by KHMenu's own advances (stretched or tightened to that
       box: left and right ends where the cartridge font has them, columns stay aligned) */
    for (i = 0; i < sHdUiCount; i = j) {
        float natural = 0, pen, k0;
        int box;
        if (sHdUiGlyphs[i].code == -2) {
            extern int PortSceneGalleryPreviewDraw(SDL_Renderer*, float, float, float, float, uint32_t, uint32_t);
            if (sHdUiGlyphs[i].alive)
                PortSceneGalleryPreviewDraw(renderer, x + sHdUiGlyphs[i].x * scale, y + sHdUiGlyphs[i].y * scale,
                    sHdUiGlyphs[i].pw * scale, sHdUiGlyphs[i].run * scale, sHdUiGlyphs[i].face, sHdUiGlyphs[i].shadow);
            j = i + 1;
            continue;
        }
        if (sHdUiGlyphs[i].code == -1) {
            if (sHdUiGlyphs[i].alive) {
                float end = (sHdUiGlyphs[i].face & 255) / 255.0f;
                float white = (sHdUiGlyphs[i].shadow & 255) / 255.0f;
                float shade = white < 1 ? SDL_clamp((end - white) / (1 - white), 0.0f, 1.0f) : 0;
                PortHdMenuLightDraw(renderer, x + sHdUiGlyphs[i].x * scale, y + sHdUiGlyphs[i].y * scale,
                                     sHdUiGlyphs[i].pw * scale, PortUiMenuLightTicks(), shade, white);
            }
            j = i + 1;
            continue;
        }
        /* a text, up to a glyph drawn some other way (the arrows stay the cartridge's): what follows starts where
           the pixel text has it */
        for (j = i; j < sHdUiCount && sHdUiGlyphs[j].run == sHdUiGlyphs[i].run && sHdUiGlyphs[j].y == sHdUiGlyphs[i].y &&
                    (j == i || sHdUiGlyphs[j].x == sHdUiGlyphs[j - 1].x + sHdUiGlyphs[j - 1].pw); j++)
            natural += Advance(renderer, j, scale);
        box = sHdUiGlyphs[j - 1].x + sHdUiGlyphs[j - 1].pw - sHdUiGlyphs[i].x;
        /* stretched only: tightening moved the pens but not the glyphs, and letters ran into each other ("Zoom",
           "LCD", "HD" at k0 0.93); a text a little wider than its pixel one just ends a few pixels further */
        k0 = natural > 0 && box > 0 ? SDL_max(box * scale / natural, 1.0f) : 1.0f;
        pen = x + sHdUiGlyphs[i].x * scale;
        for (k = i; k < j; k++) {
            if (sHdUiGlyphs[k].alive)
                PortHdTextUiGlyph(renderer, sHdUiGlyphs[k].code, InkPen(renderer, k, scale, pen), y + sHdUiGlyphs[k].y * scale, scale,
                                  Advance(renderer, k, scale) * k0,
                                  sHdUiGlyphs[k].face, sHdUiGlyphs[k].shadow);
            pen += Advance(renderer, k, scale) * k0;
        }
    }
}

/* the HD letters of a rectangle, which are drawn over the canvas afterwards */
static void ShadeGlyphs(int x0, int y0, int w, int h, uint32_t color, int alpha) {
    int glyph;
    if (sFb == sHdUiFrame)
        for (glyph = 0; glyph < sHdUiCount; glyph++)
            if (sHdUiGlyphs[glyph].x + 3 >= x0 && sHdUiGlyphs[glyph].x + 3 < x0 + w &&
                sHdUiGlyphs[glyph].y + 4 >= y0 && sHdUiGlyphs[glyph].y + 4 < y0 + h) {
                sHdUiGlyphs[glyph].face = Mix(sHdUiGlyphs[glyph].face, color, alpha);
                sHdUiGlyphs[glyph].shadow = Mix(sHdUiGlyphs[glyph].shadow, color, alpha);
            }
}

static void Shade(int x0, int y0, int w, int h, uint32_t color, int alpha) {
    int x, y;
    if (alpha <= 0) return;
    alpha = SDL_min(alpha, 256);
    ShadeGlyphs(x0, y0, w, h, color, alpha);

    for (y = SDL_max(y0, 0); y < SDL_min(y0 + h, sFbH); y++)
        for (x = SDL_max(x0, 0); x < SDL_min(x0 + w, sFbW); x++) {
            uint32_t old = sFb[y * sFbW + x], a = old >> 24;
            if (a == 255) {
                sFb[y * sFbW + x] = Mix(old, color, alpha);
            } else {
                /* Source-over in straight alpha: the Options HD picture is
                   drawn below this canvas. Making its translucent veil opaque
                   on the next shade hid the picture during entrance/exit. */
                uint32_t keep = a * (256 - alpha) >> 8, outA = alpha + keep;
                uint32_t r = (((old >> 16) & 255) * keep + ((color >> 16) & 255) * alpha) / outA;
                uint32_t g = (((old >> 8) & 255) * keep + ((color >> 8) & 255) * alpha) / outA;
                uint32_t b = ((old & 255) * keep + (color & 255) * alpha) / outA;
                sFb[y * sFbW + x] = (SDL_min(outA, 255u) << 24) | r << 16 | g << 8 | b;
            }
        }
}

static void Rect(int x0, int y0, int w, int h, uint32_t c) {
    int i;

    for (i = 0; i < w; i++) {
        Pixel(x0 + i, y0, c);
        Pixel(x0 + i, y0 + h - 1, c);
    }
    for (i = 0; i < h; i++) {
        Pixel(x0, y0 + i, c);
        Pixel(x0 + w - 1, y0 + i, c);
    }
}

static int GlyphWidth(int code) {
    if (code & UI_ICON)
        return IconWidth(code);
#ifdef VERSION_JP
    if (code & JP_CHAR)
        return JP_ADVANCE;
#endif
    return PortLatinGlyphWidths()[code & 255];
}

/* In a panel drawn with the HD letters, the room they really take: KHMenu is a little wider than the pixel font, and
   its text ran past the white plate and the underline measured for the pixel one ("SELECT OPCIONES", user 23/12). */
static int HdLetters(void) {
    return sHdUiFrame && sFb == sHdUiFrame && sHdUiRenderer && sHdUiScale > 0;
}
/* one stretch of letters between buttons: the wider of its pixel font and its HD letters */
static int StretchWidth(int w, float ink) {
    return HdLetters() ? SDL_max(w, (int)SDL_ceilf(ink / sHdUiScale)) : w;
}
static int TextWidth(const char* s) {
    int total = 0, w = 0, hd = HdLetters();
    float ink = 0;

    while (*s) {
        int c = NextChar(&s), pw = GlyphWidth(c);
        if (c & UI_ICON) {
            total += StretchWidth(w, ink) + pw;
            w = 0;
            ink = 0;
            continue;
        }
        w += pw;
        if (hd)
            ink += CodeAdvance(sHdUiRenderer, c, pw, sHdUiScale);
    }
    return total + StretchWidth(w, ink);
}

#ifdef VERSION_JP
/* a Shift-JIS letter in the cartridge's own font, NULL when it is not there */
static const uint16_t* JpGlyphFrame(int sjis, const uint8_t** tiles) {
    static void** const frames[4] = { gMsgFontBank0Frames, gMsgFontBank1Frames, gMsgFontBank2Frames,
                                      gMsgFontBank3Frames };
    static const uint8_t* const banks[4] = { gMsgFontBank0Tiles, gMsgFontBank1Tiles, gMsgFontBank2Tiles,
                                             gMsgFontBank3Tiles };
    const uint16_t* frame;
    uint16_t glyph = 0;
    uint8_t bank = 0;

    if ((sjis >> 8) == 0x81) {
        /* punctuation: the table LayoutMsgGlyphsSjis uses (msg.c) */
        static const uint16_t row81[][2] = {
            { 0x41, 0xF5 }, { 0x42, 0xF6 }, { 0x43, 0xF8 }, { 0x44, 0xF7 }, { 0x45, 0xF9 }, { 0x48, 0xF1 },
            { 0x49, 0xF0 }, { 0x5B, 0xFD }, { 0x5C, 0xFC }, { 0x5E, 0xF3 }, { 0x60, 0xFE }, { 0x63, 0xFB },
            { 0x66, 0xFF }, { 0x69, 0xEC }, { 0x6A, 0xED }, { 0x75, 0xE8 }, { 0x76, 0xE9 }, { 0x77, 0xEA },
            { 0x78, 0xEB }, { 0x7B, 0xDF }, { 0x7C, 0xFC }, { 0x81, 0xEF }, { 0x93, 0xF2 }, { 0x96, 0xF4 },
        };
        size_t k;
        for (k = 0; k < sizeof(row81) / sizeof(row81[0]); k++)
            if (row81[k][0] == (sjis & 0xFF))
                break;
        if (k == sizeof(row81) / sizeof(row81[0]))
            return NULL;
        glyph = row81[k][1];
    } else {
        GetSjisGlyph((uint16_t)sjis, &glyph, &bank);
    }
    if (bank > 3)
        return NULL;
    frame = (const uint16_t*)frames[bank][glyph];
    if (frame == NULL)
        return NULL;
    *tiles = banks[bank] + (frame[3] & 0x3FF) * 32;
    return frame;
}
#endif
/* The font's glyphs occupy rows 3..12 of their 16x16 cell; y is the top of
   that band. Colour 1 is the face, colour 2 the shadow. */
static void DrawGlyph(int code, int x, int y, uint32_t face, uint32_t shadow) {
    if (sHdUiFrame && sFb == sHdUiFrame && code >= 32 && sHdUiCount < 2048) {
        int n = sHdUiCount++;
#ifdef VERSION_JP
        /* NextChar marks Unicode UI text; every Japanese HD glyph backend uses Shift-JIS,
           just like the cartridge glyph path below. Keep the queue in that encoding too. */
        sHdUiGlyphs[n].code = code & JP_CHAR ? PortCodepointToSjis((unsigned)(code & 0xffff)) : code & 0xffff;
#else
        sHdUiGlyphs[n].code = code & 0xffff;
#endif
        sHdUiGlyphs[n].x = x; sHdUiGlyphs[n].y = y;
        sHdUiGlyphs[n].face = face; sHdUiGlyphs[n].shadow = shadow;
        sHdUiGlyphs[n].alive = 1;
        sHdUiGlyphs[n].pw = GlyphWidth(code);
        sHdUiGlyphs[n].run = sHdUiInText ? sHdUiRun : ++sHdUiRun; /* a lone glyph is a text of its own */
        return;
    }
    const uint16_t* frame;
    const uint8_t* tiles;
    int px, py, top = 3, bottom = 13;

    if (code == ' ' || code <= 0)
        return;
#ifdef VERSION_JP
    if (code & JP_CHAR) {
        frame = JpGlyphFrame(PortCodepointToSjis((unsigned)(code & 0xFFFF)), &tiles);
        if (frame == NULL)
            return;
        top = 0;
        bottom = 15;
    } else
#endif
    {
        frame = (const uint16_t*)gMsgLatinFontFrames[code & 255];
        if (frame == NULL || frame[0] == 0)
            return;
        tiles = gMsgLatinFontTiles + (frame[3] & 0x3FF) * 32;
        if (code >= 0x80)
            top = 0; /* the accents of the capitals are above the band */
    }
    /* Latin glyphs use rows 3..12 of the cell, Japanese ones nearly all of it */
    for (py = top; py < bottom; py++) {
        for (px = 0; px < 16; px++) {
            int t = (py >> 3) * 2 + (px >> 3);
            uint8_t b = tiles[t * 32 + (py & 7) * 4 + ((px & 7) >> 1)];
            int v = (px & 1) ? (b >> 4) : (b & 15);
            if (v == 1)
                Pixel(x + px, y + py - 3, face);
            else if (v >= 2)
                Pixel(x + px, y + py - 3, shadow);
        }
    }
}

static int DrawText(const char* s, int x, int y, uint32_t face, uint32_t shadow) {
    int from = x, hd = HdLetters();
    float ink = 0;
    sHdUiRun++;
    sHdUiInText = 1;
    while (*s) {
        int c = NextChar(&s);
        if (!(c & UI_ICON) && hd)
            ink += CodeAdvance(sHdUiRenderer, c, GlyphWidth(c), sHdUiScale);
        if (c & UI_ICON) {
            x = from + StretchWidth(x - from, ink); /* after the letters as they are really drawn, never over the last */
            DrawIcon(c, x, y);
            from = x + GlyphWidth(c);
            ink = 0;
            sHdUiRun++; /* what follows is a text of its own */
            sHdUiInText = 1;
        } else {
            DrawGlyph(c, x, y, face, shadow);
        }
        x += GlyphWidth(c);
    }
    sHdUiInText = 0;
    return x;
}

/* for the layers drawn with the pixel font: its own width */
int PortUiTextWidth(const char* text) {
    int w = 0;
    while (*text)
        w += GlyphWidth(NextChar(&text));
    return w;
}

/* the letters stand 3 rows down: over them, the accents of the capitals */
int PortUiRenderTextLine(uint32_t* pixels, int width, int height, const char* text, uint32_t color) {
    uint32_t* previous = sFb;
    uint32_t shadow = Mix(color, 0xFFFCFBFBu, 170);
    int previousW = sFbW, previousH = sFbH, x = 0;
    if (!pixels || width <= 0 || height <= 0) return 0;
    memset(pixels, 0, (size_t)width * height * sizeof(*pixels));
    sFb = pixels; sFbW = width; sFbH = height;
    while (*text) {
        int code = NextChar(&text), advance = GlyphWidth(code);
        if (x + advance > width - 10 && *text) {
            DrawText("...", x, 3, color, shadow);
            x += 9; break;
        }
        if (code & UI_ICON) DrawIcon(code, x, 3);
        else DrawGlyph(code, x, 3, color, shadow);
        x += advance;
    }
    sFb = previous; sFbW = previousW; sFbH = previousH;
    return x;
}

/* ---- values ------------------------------------------------------------------ */

/* A key by the name written on it, in the game's language (SDL's own names are English). */
static void UiKeyName(int key, int l, char* out, size_t size) {
    static const struct { const char* sdl; const char* name[LANG_COUNT]; } names[] = {
        { "Return", { "Enter", "Entrée", "Eingabe", "Invio", "Intro", "エンター" } },
        { "Backspace", { "Backspace", "Retour arr.", "Rücktaste", "Backspace", "Retroceso", "バックスペース" } },
        { "Space", { "Space", "Espace", "Leertaste", "Spazio", "Espacio", "スペース" } },
        { "Escape", { "Esc", "Échap", "Esc", "Esc", "Esc", "Esc" } },
        { "Delete", { "Delete", "Suppr", "Entf", "Canc", "Supr", "Delete" } },
        { "Insert", { "Insert", "Inser", "Einfg", "Ins", "Insert", "Insert" } },
        { "Home", { "Home", "Début", "Pos1", "Inizio", "Inicio", "Home" } },
        { "End", { "End", "Fin", "Ende", "Fine", "Fin", "End" } },
        { "PageUp", { "Page up", "Page préc.", "Bild auf", "Pag. su", "Re Pág", "Page Up" } },
        { "PageDown", { "Page down", "Page suiv.", "Bild ab", "Pag. giù", "Av Pág", "Page Down" } },
        { "CapsLock", { "Caps Lock", "Verr. maj.", "Feststelltaste", "Bloc maiusc.", "Bloq Mayús", "Caps Lock" } },
        { "Left Shift", { "Left Shift", "Maj gauche", "Umschalt links", "Maiusc sin.", "Mayús izq.", "左シフト" } },
        { "Right Shift", { "Right Shift", "Maj droite", "Umschalt rechts", "Maiusc des.", "Mayús der.", "右シフト" } },
        { "Left Ctrl", { "Left Ctrl", "Ctrl gauche", "Strg links", "Ctrl sin.", "Ctrl izq.", "左Ctrl" } },
        { "Right Ctrl", { "Right Ctrl", "Ctrl droite", "Strg rechts", "Ctrl des.", "Ctrl der.", "右Ctrl" } },
        { "Left Alt", { "Left Alt", "Alt gauche", "Alt links", "Alt sin.", "Alt izq.", "左Alt" } },
        { "Right Alt", { "Right Alt", "Alt droite", "Alt Gr", "Alt Gr", "Alt Gr", "右Alt" } },
        { "Up", { "↑", "↑", "↑", "↑", "↑", "↑" } },
        { "Down", { "↓", "↓", "↓", "↓", "↓", "↓" } },
        { "Left", { "←", "←", "←", "←", "←", "←" } },
        { "Right", { "→", "→", "→", "→", "→", "→" } },
    };
    const char* name = key ? SDL_GetKeyName((SDL_Keycode)key) : NULL;
    size_t i;
    if (!name || !*name) {
        SDL_strlcpy(out, "-", size);
        return;
    }
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!SDL_strcmp(name, names[i].sdl))
            name = names[i].name[l];
    if (!SDL_strncmp(name, "Keypad ", 7))
        SDL_snprintf(out, size, "Num %s", name + 7);
    else
        SDL_strlcpy(out, name, size);
}

static void RefreshModes(void) {
    sModeCount = PortVideoListModes(sModeW, sModeH, 64);
}

static int ViewIndex(void) {
    int i;

    for (i = 0; i < PORT_VIEW_COUNT; i++)
        if (sViewOrder[i] == gPortConfig.viewMode)
            return i;
    return 0;
}

static int sFsPending = -1; /* resolution row: the entry being browsed, -1 none */

static int ModeIndex(void) {
    int i;

    for (i = 0; i < sModeCount; i++)
        if (sModeW[i] == gPortConfig.fullscreenWidth && sModeH[i] == gPortConfig.fullscreenHeight)
            return i + 1;
    return 0;
}

/* a row that needs something the launcher brings first (the HD mod's files, the Japanese cartridge for the voices):
   0 none, else which note the help line shows */
enum { NEED_NONE, NEED_HD, NEED_JP };
static int NeedsLauncher(int item) {
    switch (item) {
        case ITEM_HD_MOVIES: return PortAssetPresent(PORT_ASSET_HD_MOVIES) ? NEED_NONE : NEED_HD;
        case ITEM_HD_MUSIC: return PortAssetPresent(PORT_ASSET_HD_MUSIC) ? NEED_NONE : NEED_HD;
        case ITEM_HD_SCENES:
        case ITEM_PS2_HDSCENES: return PortAssetPresent(PORT_ASSET_HD_SCENES) ? NEED_NONE : NEED_HD;
        case ITEM_HD_SUBTITLES: return NEED_NONE; /* audio page also explains missing variants */
        case ITEM_HD_CARDS: return PortAssetPresent(PORT_ASSET_HD_CARDS) || PortHdHudPackPresent() ? NEED_NONE : NEED_HD;
        case ITEM_UNDUB: return PortUndubAvailable() ? NEED_NONE : NEED_JP;
        default: return NEED_NONE;
    }
}
static const char* const sModeDescHdMissing[LANG_COUNT] = { /* the standard line, in red under the description */
    "Not installed: load it from the launcher (HD mod).", "Non installé : charge-le depuis le lanceur (mod HD).",
    "Nicht installiert: im Launcher laden (HD-Mod).", "Non installato: caricalo dal launcher (mod HD).",
    "No instalado: cárgalo desde el launcher (Mod HD).", "ないです：ランチャー（HD MOD）でいれてください。",
};
static const char* const sCheatRebelNote[LANG_COUNT] = {
    "Turning it on starts Rebel mode: achievements go to a list of their own on this computer, not to RetroAchievements.",
    "L'activer lance le mode rebelle : les succès vont dans leur liste sur cet ordinateur, pas sur RetroAchievements.",
    "Einschalten startet den Rebellen-Modus: Erfolge gehen in eine eigene Liste auf diesem PC, nicht zu RetroAchievements.",
    "Attivarlo avvia la modalità ribelle: gli obiettivi vanno in una lista a parte su questo PC, non su RetroAchievements.",
    "Activarlo inicia el modo rebelde: los logros van a su propia lista en este equipo, no a RetroAchievements.",
    "オンで反逆モード: じっせきはこのPCの別リストへ。RetroAchievementsには送られません。",
};
static const char* const sBankNote[LANG_COUNT] = {
    "The save bank changes from the title screen, before loading a game.",
    "La banque se change depuis l'écran titre, avant de charger une partie.",
    "Die Speicherbank wechselt man im Titelbildschirm, vor dem Laden.",
    "Il banco si cambia dalla schermata del titolo, prima di caricare.",
    "El banco de partidas se cambia en la pantalla de título, antes de cargar una partida.",
    "セーブバンクはタイトルがめんでかえられます。",
};
static const char* const sScenesNote[LANG_COUNT] = { /* brief and plain (user 25/10) */
    "Replaces the in-engine scenes with Re:CoM's HD movies. Off keeps the originals; both can be watched again.",
    "Remplace les scènes du moteur du jeu par les vidéos HD de Re:CoM. Désactivé, les originales restent ; les deux "
    "pourront être revues.",
    "Ersetzt die Szenen der Spiel-Engine durch die HD-Videos von Re:CoM. Aus: die Originale bleiben; beide lassen "
    "sich erneut ansehen.",
    "Sostituisce le scene del motore di gioco con i video HD di Re:CoM. Spento: restano le originali; entrambe si "
    "potranno rivedere.",
    "Sustituye las escenas del motor del juego por los videos HD de Re:CoM. Desactivado, se mantienen las originales; "
    "ambas se podrán volver a ver.",
    "ゲームのシーンをRe:CoMのHDムービーにします。オフでもとのまま。どちらもあとでみなおせます。",
};
static const char* const sFontNote[LANG_COUNT] = {
    B_OK " Choose the font (KHMenu or the system's).",
    B_OK " Choisir la police (KHMenu ou système).",
    B_OK " Schrift wählen (KHMenu oder System).",
    B_OK " Scegli il font (KHMenu o sistema).",
    B_OK " Elegir la fuente (KHMenu o la del sistema).",
    B_OK " フォントをえらぶ (KHMenu かシステム)",
};
static const char* const sNeedJp[LANG_COUNT] = {
    "Not installed: add the Japanese ROM in the launcher.", "Non installé : ajoute la ROM japonaise dans le lanceur.",
    "Nicht installiert: japanische ROM im Launcher hinzufügen.", "Non installato: aggiungi la ROM giapponese dal launcher.",
    "No instalado: añade la ROM japonesa en el launcher.", "ないです：ランチャーで日本のROMを入れてください。",
};

/* a settings file copied whole in the data folder; 0 when the source is not there */
static int BankCopy(const char* from, const char* to) {
    char path[1200];
    FILE *in, *out;
    char buf[4096];
    size_t n;
    SDL_strlcpy(path, PortConfigPath(from), sizeof(path));
    in = fopen(path, "rb");
    if (!in)
        return 0;
    out = fopen(PortConfigPath(to), "wb");
    if (out) {
        while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
            fwrite(buf, 1, n, out);
        fclose(out);
    }
    fclose(in);
    return out != NULL;
}

/* Options > Experimental > gold premium cards (off): the deck menu's small premium cards get a gold frame. The
   frame is found in the card's own 32x32 picture: the colours near the edge of its shape (two pixels from a transparent
   one) that most of that edge is made of; they keep their light and dark, in gold. 0 when off or nothing was found. */
int PortGoldPremiumPalette(const void* tiles, const void* palette, uint16_t* out) {
    const uint8_t* t = (const uint8_t*)tiles;
    int edge[16] = {0}, most = 0, i, x, y, found = 0;
    if (!gPortConfig.goldPremium || !tiles || !palette)
        return 0;
    for (i = 0; i < 16; i++) /* 16 tiles of 8x8, 4 bits a pixel */
        for (y = 0; y < 8; y++)
            for (x = 0; x < 8; x++) {
                int c = (t[i * 32 + y * 4 + x / 2] >> ((x & 1) * 4)) & 15, d, near = 0;
                if (!c) continue;
                for (d = -2; d <= 2; d++) /* within two pixels of the outside, along the row */
                    if (d && x + d >= 0 && x + d < 8 && !((t[i * 32 + y * 4 + (x + d) / 2] >> (((x + d) & 1) * 4)) & 15))
                        near = 1;
                edge[c] += near;
            }
    for (i = 1; i < 16; i++) most = SDL_max(most, edge[i]);
    SDL_memcpy(out, palette, 32);
    for (i = 1; i < 16 && most > 0; i++)
        if (edge[i] * 4 >= most) {
            int c = out[i], r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
            int v = SDL_max(r, SDL_max(g, b)); /* the frame's own light and dark, as gold */
            int gr = v, gg = v * 13 / 16, gb = v / 4;
            out[i] = (uint16_t)(gr | gg << 5 | gb << 10);
            found = 1;
        }
    return found;
}

static int HdMediaSelectionEnabled(int mode) {
    return mode == 0 || (mode > 0 && mode < 3 &&
           (PortHdMediaVariantAvailable(mode, 0) || PortHdMediaVariantAvailable(mode, 1)));
}
static void HdMediaSelect(int mode) {
    if (!HdMediaSelectionEnabled(mode)) return;
    gPortConfig.hdMediaLanguage = mode;
    PortHdMediaInvalidate();
    PortConfigSave();
}
static int ItemEnabled(int item) {
    if (item == ITEM_HD_MEDIA_EN || item == ITEM_HD_MEDIA_JP)
        return HdMediaSelectionEnabled(item == ITEM_HD_MEDIA_EN ? 1 : 2);
    if (item >= ITEM_REMATCH_0 && item <= ITEM_REMATCH_LAST)
        return PortRematchAvailable(item - ITEM_REMATCH_0);
    if (NeedsLauncher(item))
        return 0;
    switch (item) {
        case ITEM_CHEAT_DEBUG: return PortDebugModeAvailable();
        /* the save bank changes only from the title, before a game is loaded (user 25/10: no bugs, no achievements
           farmed by swapping banks mid-game) */
        case ITEM_SAVEBANK: return PortDebugModeAvailable();
        case ITEM_REMATCH_MENU: return 1;
        case ITEM_CHEAT_MAXLEVEL:
        case ITEM_CHEAT_MAPCARDS:
        case ITEM_CHEAT_JOURNAL: return PortCheatActionsAvailable();
        case ITEM_BATTLE_ZOOM:
        case ITEM_ZOOM:
        case ITEM_SCENE_FRAMING:
        case ITEM_INTZOOM:
            return gPortConfig.viewMode == PORT_VIEW_AUTO;
        case ITEM_SCALE:
            return gPortConfig.viewMode != PORT_VIEW_AUTO;
        case ITEM_PS2_MENU:
            return gPortConfig.ps2Mode != 0;
        case ITEM_TOUCH_THEME: /* greyed while the touch buttons are hidden */
        case ITEM_TOUCH_EDIT:
            return gPortConfig.hideTouchControls != 1;
        default:
            return 1;
    }
}

static void ValueText(int item, char* out, size_t size) {
    int l = Lang();

    if (item >= ITEM_REMATCH_0 && item <= ITEM_REMATCH_LAST) {
        SDL_strlcpy(out, "→", size);
        return;
    }

    switch (item) {
        case ITEM_VIEW:
            SDL_strlcpy(out, sViews[gPortConfig.viewMode][l], size);
            break;
        case ITEM_CRT_OUTPUT:
            SDL_strlcpy(out, sCrtOutputs[SDL_clamp(gPortConfig.crtOutput, 0, 3)], size);
            break;
        case ITEM_BATTLE_ZOOM:
        case ITEM_ZOOM: {
            int zoom = item == ITEM_BATTLE_ZOOM ? gPortConfig.battleZoom : gPortConfig.zoom;
            if (item == ITEM_BATTLE_ZOOM && !zoom && ItemEnabled(item))
                SDL_strlcpy(out, sMainZoom[l], size);
            else if (ItemEnabled(item)) /* the step and the pixel scale it gives here */
            {
                int z = PortConfigZoomId(zoom);
                SDL_snprintf(out, size, "x%d", z / 2);
                if (PortZoomReference(z))
                    SDL_snprintf(out, size, "x%d (%s x%d)", z / 2, sIntegralReference[l], PortZoomReference(z));
                if (PortConfigZoomHeavy(zoom) || z == 12)
                    SDL_strlcat(out, "  !", size);
            }
            else
                SDL_strlcpy(out, sAutoOnly[l], size);
            break;
        }
        case ITEM_SCALE:
            SDL_strlcpy(out, sScales[gPortConfig.scaleMode][l], size);
            break;
        case ITEM_HUD:
            SDL_strlcpy(out, sHudSizes[SDL_clamp(gPortConfig.hudSize, 0, 2)][l], size);
            break;
        case ITEM_SCENE_FRAMING:
            SDL_strlcpy(out, sSceneFraming[SDL_clamp(gPortSceneFraming, 0, 2)][l], size);
            break;
        case ITEM_ASPECT:
            SDL_strlcpy(out, sAspect[SDL_clamp(gPortConfig.aspect, 0, PORT_ASPECT_COUNT - 1)][l], size);
            break;
        case ITEM_FILTER:
            SDL_strlcpy(out, sFilters[gPortConfig.filter][l], size);
            break;
        case ITEM_FULLSCREEN:
            SDL_strlcpy(out, sOnOff[gPortConfig.fullscreen != 0][l], size);
            break;
        case ITEM_FS_RES: {
            /* the resolution being browsed; A applies it */
            int idx = sFsPending >= 0 ? sFsPending : ModeIndex();
            if (idx == 0)
                SDL_strlcpy(out, sDesktop[l], size);
            else
                SDL_snprintf(out, size, "%dx%d", sModeW[idx - 1], sModeH[idx - 1]);
            if (sFsPending >= 0 && sFsPending != ModeIndex()) {
                SDL_strlcat(out, "  ", size);
                SDL_strlcat(out, sPressA[l], size);
            }
            break;
        }
        case ITEM_INTZOOM:
            SDL_strlcpy(out, sOnOff[gPortConfig.integerZoom != 0][l], size);
            break;
        case ITEM_VSYNC:
            SDL_strlcpy(out, gPortConfig.vsync==2 ? "Auto" : gPortConfig.vsync==1 ? sOnOff[1][l] : sOnOff[0][l], size);
            break;
        case ITEM_SCANLINES:
            if (gPortConfig.scanlines == 0)
                SDL_strlcpy(out, sOnOff[0][l], size);
            else
                SDL_snprintf(out, size, "%d%%", gPortConfig.scanlines);
            break;
        case ITEM_LCD_GRID:
            if (gPortConfig.lcdGrid == 0)
                SDL_strlcpy(out, sOnOff[0][l], size);
            else
                SDL_snprintf(out, size, "%d%%", gPortConfig.lcdGrid);
            break;
        case ITEM_LCD:
            SDL_strlcpy(out, sOnOff[gPortConfig.colorCorrection != 0][l], size);
            break;
        case ITEM_HDTEXT: /* on: the face too (A changes it) */
            if (gPortConfig.hdText)
                SDL_snprintf(out, size, "%s · %s", sOnOff[1][l], gPortConfig.hdFont == 2 ? (l == LANG_ES || l == LANG_IT ? "Sistema" : l == LANG_FR ? "Système" : l == LANG_JA ? "システム" : "System") : "KHMenu");
            else
                SDL_strlcpy(out, sOnOff[0][l], size);
            break;
        case ITEM_HDFONT: {
            /* KHMenu or the system's: Comic Hearts is the subtitles' (user 25/10) */
            static const char* const kSystem[LANG_COUNT] = { "System", "Système", "System", "Sistema", "Sistema", "システム" };
            SDL_strlcpy(out, gPortConfig.hdFont == 2 ? kSystem[l] : "KHMenu", size);
            break;
        }
        case ITEM_CARDS:
            if (gPortConfig.cardHudRaise == 0)
                SDL_strlcpy(out, sOnOff[0][l], size);
            else
                SDL_snprintf(out, size, "%d px", gPortConfig.cardHudRaise);
            break;
        case ITEM_HIDE_TITLE_HINT:
            SDL_strlcpy(out, sOnOff[gPortConfig.hideTitleHint != 0][l], size);
            break;
        case ITEM_FPS:
            SDL_strlcpy(out, sOnOff[gPortConfig.showFps != 0][l], size);
            break;
        case ITEM_FRAMESKIP:
            SDL_strlcpy(out, sOnOff[gPortConfig.frameSkip != 0][l], size);
            break;
        case ITEM_DISCORD:
            SDL_strlcpy(out, sOnOff[gPortConfig.discordPresence != 0][l], size);
            break;
        case ITEM_HD_MOVIES:
            SDL_strlcpy(out, sOnOff[gPortConfig.hdMovies != 0][l], size);
            break;
        case ITEM_HD_MUSIC:
            SDL_strlcpy(out, sOnOff[gPortConfig.hdMusic != 0][l], size);
            break;
        case ITEM_HD_SCENES:
        case ITEM_PS2_HDSCENES:
            SDL_strlcpy(out, sOnOff[gPortConfig.hdScenes != 0][l], size);
            break;
        case ITEM_HD_SUBTITLES:
            SDL_strlcpy(out, gPortConfig.hdMediaLanguage == 1 ? "EN \xE2\x86\x92" : gPortConfig.hdMediaLanguage == 2 ? "JP \xE2\x86\x92" : "Auto \xE2\x86\x92", size);
            break;
        case ITEM_HD_MEDIA_AUTO:
        case ITEM_HD_MEDIA_EN:
        case ITEM_HD_MEDIA_JP:
            SDL_strlcpy(out, sOnOff[gPortConfig.hdMediaLanguage == item - ITEM_HD_MEDIA_AUTO][l], size);
            break;
        case ITEM_HD_CARDS:
            SDL_strlcpy(out, sOnOff[(PortHdHudPackPresent() ? gPortConfig.hdHudPack : gPortConfig.hdCards) != 0][l], size);
            break;
        case ITEM_HD_TITLE:
            SDL_strlcpy(out, sOnOff[gPortConfig.hdTitle != 0][l], size);
            break;
        case ITEM_GBA_BORDER:
            if (gPortConfig.gbaBorder)
                SDL_snprintf(out, size, "%d", gPortConfig.gbaBorder);
            else
                SDL_strlcpy(out, sOnOff[0][l], size);
            break;
        case ITEM_MODE_RESET:
            SDL_strlcpy(out, "\xE2\x86\x92", size);
            break;
        case ITEM_DODGE:
            SDL_strlcpy(out, sOnOff[gPortConfig.dodgeButton != 0][l], size);
            break;
        case ITEM_STOCK:
            SDL_strlcpy(out, sOnOff[gPortConfig.stockButton != 0][l], size);
            break;
        case ITEM_PAD_LAYOUT:
            SDL_strlcpy(out, sOnOff[gPortConfig.padLayout == 2][l], size);
            break;
        case ITEM_CONTROLLER_PROMPTS: {
            static const char* const names[]={"Original / GBA","Auto","Nintendo","Xbox","PlayStation"};
            static const char* const handheld[]={"PlayStation","Original / GBA","Nintendo","Xbox","PlayStation"};
            SDL_strlcpy(out,(PortFixed480p()?handheld:names)[SDL_clamp(gPortConfig.controllerPrompts,0,4)],size);
            break;
        }
        case ITEM_CONTROLLER_CONFIRM_PRESET:
            SDL_strlcpy(out,PortControllerPresetFamily()==2?"Nintendo":PortControllerPresetFamily()==4?"PlayStation":
                             PortControllerPresetFamily()==3?"Xbox":"-",size);
            break;
        case ITEM_INVERT_CARD_SCROLL:
            SDL_strlcpy(out, sOnOff[gPortConfig.invertCardScroll != 0][l], size);
            break;
        case ITEM_MOOGLE_NOTICE:
            SDL_strlcpy(out, sOnOff[gPortConfig.moogleNotice != 0][l], size);
            break;
        case ITEM_GOLD_PREMIUM:
            SDL_strlcpy(out, sOnOff[gPortConfig.goldPremium != 0][l], size);
            break;
        case ITEM_CHEAT_TITLE_BRIGHTNESS:
            SDL_strlcpy(out, sOnOff[gPortConfig.titleBrightnessButton != 0][l], size);
            break;
        case ITEM_UNSTOCK:
            SDL_strlcpy(out, sOnOff[gPortConfig.unstockButton != 0][l], size);
            break;
#ifdef VERSION_EU
        case ITEM_LANGUAGE:
            SDL_strlcpy(out, sLanguageNames[LanguageChosen()], size);
            break;
#endif
        case ITEM_SAVEBANK:
            SDL_snprintf(out, size, "%d / %d", gPortConfig.saveBank, PORT_SAVE_BANKS);
            break;
        case ITEM_UNDUB:
            SDL_strlcpy(out, sOnOff[gPortConfig.undub != 0][l], size);
            break;
        case ITEM_HD2D:
            SDL_strlcpy(out, sOnOff[gPortConfig.hd2d != 0][l], size);
            break;
        case ITEM_HDHUD:
            SDL_strlcpy(out, sOnOff[gPortConfig.hdHud != 0][l], size);
            break;
        case ITEM_SMOOTHAUDIO: {
            /* two profiles (user 25/10): the cartridge's 16-bit sound smoothed and softened, or only smoothed (crisper
               next to the HD music) */
            static const char* const kProfile[2][LANG_COUNT] = {
                { "GBA (16-bit)", "GBA (16 bits)", "GBA (16 Bit)", "GBA (16 bit)", "GBA (16 bits)", "GBA (16ビット)" },
                { "HD", "HD", "HD", "HD", "HD", "HD" } };
            if (gPortConfig.smoothAudio == 1 || gPortConfig.smoothAudio == 2)
                SDL_strlcpy(out, kProfile[gPortConfig.smoothAudio - 1][l], size);
            else
                SDL_strlcpy(out, sOnOff[0][l], size);
            break;
        }
            break;
        case ITEM_SAVE_SLOT_EXPERIMENTAL:
            SDL_strlcpy(out, sOnOff[gPortConfig.savePointSlotSelect != 0][l], size);
            break;
        case ITEM_HIDE_TOUCH:
            SDL_strlcpy(out, gPortConfig.hideTouchControls == 2 ? sTouchWithPad[l] : sOnOff[gPortConfig.hideTouchControls != 0][l], size);
            break;
        case ITEM_TOUCH_THEME: {
            static const char* const names[3][LANG_COUNT] = {
                { "Clear", "Transparent", "Transparent", "Trasparente", "Transparente", "クリア" },
                { "Dark", "Sombre", "Dunkel", "Scuro", "Oscuro", "ダーク" },
                { "Color", "Couleur", "Farbe", "Colori", "Color", "カラー" } };
            SDL_strlcpy(out, names[SDL_clamp(gPortConfig.touchTheme, 0, 2)][l], size);
            break;
        }
        case ITEM_PS2_MODE:
            SDL_strlcpy(out, sOnOff[gPortConfig.ps2Mode != 0][l], size);
            break;
        case ITEM_CHEAT_RIKU:
            SDL_strlcpy(out, sOnOff[gPortConfig.cheatUnlockRiku != 0][l], size);
            break;
        case ITEM_CHEAT_ONEHIT:
            SDL_strlcpy(out, sOnOff[gPortConfig.cheatOneHit != 0][l], size);
            break;
        case ITEM_CHEAT_INFHP:
            SDL_strlcpy(out, sOnOff[gPortConfig.cheatInfiniteHp != 0][l], size);
            break;
        case ITEM_CHEAT_STATES:
            SDL_strlcpy(out, sOnOff[gPortConfig.cheatSaveStates != 0][l], size);
            break;
        case ITEM_CHEAT_GBA_MAP:
            SDL_strlcpy(out, sGbaMapValue[SDL_clamp(gPortConfig.gbaMapLogic, 0, 2)][l], size);
            break;
        case ITEM_CHEAT_MAXLEVEL:
        case ITEM_CHEAT_MAPCARDS:
        case ITEM_CHEAT_JOURNAL:
        case ITEM_CHEAT_SCENES:
        case ITEM_CHEAT_REBEL_LIST:
            SDL_strlcpy(out, "→", size);
            break;
        case ITEM_CHEAT_REBEL:
            SDL_strlcpy(out, RebelValue(l), size);
            break;
        case ITEM_ACH_MODE:
            SDL_strlcpy(out, AchModeName(l), size);
            break;
        case ITEM_CHEAT_DEBUG:
        case ITEM_CONTROL_RESET:
            SDL_strlcpy(out, "\xE2\x86\x92", size);
            break;
        case ITEM_CHEATS_MENU:
        case ITEM_REMATCH_MENU:
        case ITEM_ACHIEVEMENTS_MENU:
        case ITEM_SCENES_MENU:
        case ITEM_CONTROLS_MENU:
        case ITEM_PS2_MENU:
        case ITEM_TOUCH_EDIT:
            SDL_strlcpy(out, "\xE2\x86\x92", size);
            break;
        case ITEM_TITLE:
        case ITEM_QUIT:
            SDL_strlcpy(out, "\xE2\x86\x92", size);
            break;
        case ITEM_PS2_DIFFICULTY:
        case ITEM_NG_DIFFICULTY:
            SDL_strlcpy(out, sDifficulty[SDL_clamp(gPortConfig.ps2Difficulty, 0, 2)][l], size);
            break;
        case ITEM_NG_VERSION:
            SDL_strlcpy(out, sVersions[sNgRecom != 0][l], size);
            break;
        case ITEM_NG_HDTEXT:
            SDL_strlcpy(out, sOnOff[gPortConfig.hdText != 0][l], size);
            break;
        case ITEM_NG_QOL:
            SDL_strlcpy(out, sOnOff[PortQolButtons() != 0][l], size);
            break;
        case ITEM_PS2_FASTTEXT:
            SDL_strlcpy(out, sOnOff[gPortConfig.ps2FastText != 0][l], size);
            break;
        case ITEM_MUSIC:
            SDL_snprintf(out, size, "%d%%", gPortConfig.musicVolume);
            break;
        case ITEM_SFX:
            SDL_snprintf(out, size, "%d%%", gPortConfig.sfxVolume);
            break;
        case ITEM_MASTER:
            SDL_snprintf(out, size, "%d%%", gPortConfig.masterVolume);
            break;
        default:
            if (item >= ITEM_CONTROL_A && item <= ITEM_CONTROL_UNSTOCK) {
                int action = item - ITEM_CONTROL_A;
                static const char* const press[LANG_COUNT] = { "Press it...", "Appuie...", "Drücken...", "Premi...",
                                                               "Púlsalo...", "おしてください" };
                if (sControlCapture && item == sCursor) SDL_strlcpy(out, press[l], size);
                else if (sControlPad) {
                    int b = gPortConfig.pad[action];
                    if (b >= 0 && b < PORT_PAD_RAW_BUTTON_BASE)
                        SDL_snprintf(out, size, B_BOUND "%c", '@' + action);
                    else
                        ControlBindingName(b, l, out, size);
                } else {
                    UiKeyName(gPortConfig.keys[action][0], l, out, size);
                }
            } else {
                out[0] = 0;
            }
            break;
    }
}

static int Wrap(int v, int n) {
    return ((v % n) + n) % n;
}

/* Opt-in audits distinguish a row which is hidden/disabled from one which failed.
   No game state is changed, and ordinary sessions produce no extra logging. */
static void AuditOptions(const char* phase) {
    int item;
    if (!SDL_getenv("KHCOM_OPTIONS_AUDIT")) return;
    for (item = PageFirst(); item < PageEnd(); item++) {
        char value[128];
        if (IsHeading(item)) continue;
        ValueText(item, value, sizeof(value));
        PortLog("options-audit: phase=%s page=%d item=%d visible=%d enabled=%d value=[%s]", phase, sPage, item,
                ItemVisible(item), ItemEnabled(item), value);
    }
}

static void Close(void);

static void ResetControlBindings(void) {
    static const int keys[PORT_ACT_COUNT][2] = {
        { SDLK_X, SDLK_K }, { SDLK_Z, SDLK_J }, { SDLK_A, 0 }, { SDLK_S, 0 },
        { SDLK_RETURN, 0 }, { SDLK_BACKSPACE, SDLK_RSHIFT }, { SDLK_UP, SDLK_W },
        { SDLK_DOWN, 0 }, { SDLK_LEFT, 0 }, { SDLK_RIGHT, 0 }, { SDLK_D, 0 },
        { SDLK_C, 0 }, { SDLK_V, 0 },
    };
    static const int pad[PORT_ACT_COUNT] = {
        SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
        SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_BACK,
        SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
        SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_WEST,
        SDL_GAMEPAD_BUTTON_RIGHT_STICK,
    };
    memcpy(gPortConfig.keys, keys, sizeof(keys));
    memcpy(gPortConfig.pad, pad, sizeof(pad));
    gPortConfig.padLayout = 0; /* the default is automatic; force Nintendo stays opt-in */
    gPortConfig.controllerPrompts = 0;
    sControlCapture = 0;
    PortInputResetBindings();
    PortConfigSave();
}

static void Change(int item, int dir) {
    if (!ItemEnabled(item))
        return;
    if (item >= ITEM_REMATCH_0 && item <= ITEM_REMATCH_LAST) {
        if (dir > 0 && PortRematchStart(item - ITEM_REMATCH_0))
            Close();
        return;
    }
    switch (item) {
        case ITEM_VIEW:
            gPortConfig.viewMode = sViewOrder[Wrap(ViewIndex() + dir, PORT_VIEW_COUNT)];
            break;
        case ITEM_CRT_OUTPUT:
            gPortConfig.crtOutput = Wrap(gPortConfig.crtOutput + dir, 4);
            break;
        case ITEM_BATTLE_ZOOM:
            gPortConfig.battleZoom = PortConfigBattleZoomNext(gPortConfig.battleZoom, dir);
            break;
        case ITEM_ZOOM:
            gPortConfig.zoom = PortConfigZoomNext(gPortConfig.zoom, dir);
            break;
        case ITEM_SCENE_FRAMING:
            gPortSceneFraming = Wrap(gPortSceneFraming + dir, 3);
            break;
        case ITEM_INTZOOM:
            gPortConfig.integerZoom = !gPortConfig.integerZoom;
            gPortConfig.zoom = PortConfigZoomId(gPortConfig.zoom);
            break;
        case ITEM_SCALE:
            gPortConfig.scaleMode = Wrap(gPortConfig.scaleMode + dir, PORT_SCALE_COUNT);
            break;
        case ITEM_HUD:
            gPortConfig.hudSize = Wrap(gPortConfig.hudSize + dir, 3);
            break;
        case ITEM_ASPECT:
            gPortConfig.aspect = Wrap(gPortConfig.aspect + dir, PORT_ASPECT_COUNT);
            break;
        case ITEM_FILTER:
            gPortConfig.filter = Wrap(gPortConfig.filter + dir, PORT_FILTER_COUNT);
            break;
        case ITEM_FULLSCREEN:
            gPortConfig.fullscreen = !gPortConfig.fullscreen;
            break;
        case ITEM_FS_RES:
            /* browse only; ConfirmFsRes (A) applies */
            sFsPending = Wrap((sFsPending >= 0 ? sFsPending : ModeIndex()) + dir, sModeCount + 1);
            return;
        case ITEM_VSYNC:
            if (PortVideoVrrOptionAvailable())
                gPortConfig.vsync = Wrap(gPortConfig.vsync + dir, 3);
            else
                gPortConfig.vsync = !gPortConfig.vsync;
            break;
        case ITEM_SCANLINES:
            gPortConfig.scanlines = Wrap(gPortConfig.scanlines / 25 + dir, 5) * 25;
            break;
        case ITEM_LCD_GRID:
            gPortConfig.lcdGrid = Wrap(gPortConfig.lcdGrid / 25 + dir, 5) * 25;
            break;
        case ITEM_LCD:
            gPortConfig.colorCorrection = !gPortConfig.colorCorrection;
            break;
        case ITEM_HDTEXT:
            gPortConfig.hdText = !gPortConfig.hdText;
            break;
        case ITEM_HDFONT:
            gPortConfig.hdFont = gPortConfig.hdFont == 2 ? 0 : 2; /* two faces: either direction swaps them */
            break;
        case ITEM_CARDS:
            gPortConfig.cardHudRaise = Wrap(gPortConfig.cardHudRaise / 4 + dir, 5) * 4;
            break;
        case ITEM_FPS:
            gPortConfig.showFps = !gPortConfig.showFps;
            break;
        case ITEM_FRAMESKIP:
            gPortConfig.frameSkip = !gPortConfig.frameSkip;
            break;
        case ITEM_HIDE_TITLE_HINT:
            gPortConfig.hideTitleHint = !gPortConfig.hideTitleHint;
            break;
        case ITEM_DISCORD:
            gPortConfig.discordPresence = !gPortConfig.discordPresence;
            break;
        case ITEM_HD_MOVIES:
            gPortConfig.hdMovies = !gPortConfig.hdMovies;
            break;
        case ITEM_HD_MUSIC:
            gPortConfig.hdMusic = !gPortConfig.hdMusic;
            break;
        case ITEM_HD_SCENES:
        case ITEM_PS2_HDSCENES:
            gPortConfig.hdScenes = !gPortConfig.hdScenes;
            break;
        case ITEM_HD_SUBTITLES:
            if (dir > 0) { PortHdMediaInvalidate(); sPage = PAGE_HD_MEDIA; sCursor = sScroll = ITEM_HD_MEDIA_AUTO; }
            break;
        case ITEM_HD_MEDIA_AUTO: case ITEM_HD_MEDIA_EN: case ITEM_HD_MEDIA_JP:
            if (dir > 0) HdMediaSelect(item - ITEM_HD_MEDIA_AUTO);
            break;
        case ITEM_HD_MEDIA_RESCAN:
            if (dir > 0) PortHdMediaInvalidate();
            break;
        case ITEM_HD_MEDIA_GUIDE:
            if (dir > 0) {
#if __STDC_HOSTED__ && !defined(PORT_LINUX64_GUEST) && !defined(PORT_ANDROID64)
                SDL_OpenURL("https://help.steampowered.com/en/faqs/view/4984-C127-121D-B3F2");
#endif
                PortLog("HD media guide: https://help.steampowered.com/en/faqs/view/4984-C127-121D-B3F2");
            }
            break;
        case ITEM_HD_MEDIA_BACK:
            sPage = PAGE_MAIN; sCursor = ITEM_HD_SUBTITLES; sScroll = 0;
            break;
        case ITEM_HD_CARDS: /* HD HUD: the cards, the battle HUD and the title's logo together */
            if (PortHdHudPackPresent()) { /* a handheld's HUD pack: the battle HUD and the title's HD with it (user, 26/11) */
                gPortConfig.hdHudPack = !gPortConfig.hdHudPack;
                gPortConfig.hdTitle = gPortConfig.hdHudPack;
                break;
            }
            gPortConfig.hdCards = !gPortConfig.hdCards;
            gPortConfig.hdTitle = gPortConfig.hdCards;
            break;
        case ITEM_HD_TITLE:
            gPortConfig.hdTitle = !gPortConfig.hdTitle;
            break;
        case ITEM_GBA_BORDER:
            gPortConfig.gbaBorder = Wrap(gPortConfig.gbaBorder + (dir ? dir : 1), 4);
            break;
        case ITEM_MODE_RESET: /* a window asks which mode, then twice: its presets replace the current settings */
            if (dir > 0)
                ConfirmOpen(CONFIRM_MODE);
            return;
        case ITEM_DODGE:
            gPortConfig.dodgeButton = !gPortConfig.dodgeButton;
            break;
        case ITEM_STOCK:
            gPortConfig.stockButton = !gPortConfig.stockButton;
            break;
        case ITEM_PAD_LAYOUT:
            gPortConfig.padLayout = gPortConfig.padLayout == 2 ? 0 : 2; /* off: detect the pad */
            break;
        case ITEM_CONTROLLER_PROMPTS:
            gPortConfig.controllerPrompts=Wrap(gPortConfig.controllerPrompts%(PortFixed480p()?4:5)+(dir ? dir : 1),PortFixed480p()?4:5);
            break;
        case ITEM_CONTROLLER_CONFIRM_PRESET:
            if(dir>=0 && PortControllerPresetFamily()) {
                sPadPresetFamily=PortControllerPresetFamily();
                ConfirmOpen(CONFIRM_PAD_PRESET);
            }
            return;
        case ITEM_INVERT_CARD_SCROLL:
            gPortConfig.invertCardScroll = !gPortConfig.invertCardScroll;
            break;
        case ITEM_GOLD_PREMIUM:
            gPortConfig.goldPremium = !gPortConfig.goldPremium;
            break;
        case ITEM_MOOGLE_NOTICE:
            gPortConfig.moogleNotice = !gPortConfig.moogleNotice;
            break;
        case ITEM_UNSTOCK:
            gPortConfig.unstockButton = !gPortConfig.unstockButton;
            break;
#ifdef VERSION_EU
        case ITEM_LANGUAGE:
            gPortConfig.gameLanguage = (LanguageChosen() + (dir < 0 ? 4 : 1)) % 5 + 1;
            break;
#endif
        case ITEM_SAVEBANK: {
            /* each bank has its own settings (user 25/10): kh_com.ini is always the bank in use's, the others wait in
               kh_com_bank<N>.ini; a bank never used starts with the first start's questions */
            int from = gPortConfig.saveBank, to;
            char a[64], b[64];
            if (!PortDebugModeAvailable())
                break; /* only from the title (ItemEnabled) */
            to = Wrap(from - 1 + dir, PORT_SAVE_BANKS) + 1;
            PortConfigSave();
            SDL_snprintf(a, sizeof(a), "kh_com_bank%d.ini", from);
            BankCopy("kh_com.ini", a);
            gPortConfig.saveBank = to;
            if (!PortSramSwitchBank()) {
                static const char* const failed[LANG_COUNT] = {
                    "Save failed. Current bank retained.",
                    "Échec de sauvegarde. Banque actuelle conservée.",
                    "Speichern fehlgeschlagen. Aktuelle Bank beibehalten.",
                    "Salvataggio fallito. Banco attuale mantenuto.",
                    "No se pudo guardar. Se mantiene el banco actual.",
                    "セーブできませんでした。バンクはそのままです。"
                };
                gPortConfig.saveBank = from;
                PortUiNotice(failed[Lang()]);
                break;
            }
            SDL_snprintf(b, sizeof(b), "kh_com_bank%d.ini", to);
            if (BankCopy(b, "kh_com.ini")) {
                PortConfigLoad();
            } else {
                gPortConfig.graphicsMode = PORT_MODE_CHOOSE;
            }
            gPortConfig.saveBank = to;
            PortConfigSave();
            PortVideoApplyConfig();
            break;
        }
        case ITEM_UNDUB:
            gPortConfig.undub = !gPortConfig.undub;
            break;
        case ITEM_HD2D:
            gPortConfig.hd2d = !gPortConfig.hd2d;
            break;
        case ITEM_HDHUD:
            gPortConfig.hdHud = !gPortConfig.hdHud;
            break;
        case ITEM_SMOOTHAUDIO: /* off, GBA (16-bit), HD */
            gPortConfig.smoothAudio = Wrap(gPortConfig.smoothAudio + dir, 3);
            break;
        case ITEM_SAVE_SLOT_EXPERIMENTAL:
            gPortConfig.savePointSlotSelect = !gPortConfig.savePointSlotSelect;
            break;
        case ITEM_HIDE_TOUCH:
            gPortConfig.hideTouchControls = Wrap(gPortConfig.hideTouchControls + dir, 3);
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__) || defined(PORT_ANDROID64) || defined(PORT_TOUCH)
            PortAndroidTouchSettingsChanged();
#endif
            break;
        case ITEM_TOUCH_THEME:
            gPortConfig.touchTheme = Wrap(gPortConfig.touchTheme + dir, 3);
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__) || defined(PORT_ANDROID64) || defined(PORT_TOUCH)
            PortAndroidTouchSettingsChanged();
#endif
            break;
        case ITEM_PS2_MODE:
            gPortConfig.ps2Mode = !gPortConfig.ps2Mode;
            break;
        case ITEM_CHEATS_MENU:
            if (dir > 0) { sPage = PAGE_CHEATS; sCursor = sScroll = ITEM_CHEAT_DEBUG; }
            break;
        case ITEM_TITLE: /* asked twice in a window; unsaved progress is lost, as with A+B+Start+Select */
            if (dir > 0)
                ConfirmOpen(CONFIRM_TITLE);
            return;
        case ITEM_QUIT: /* asked twice, as the title: the game and its launcher close */
            if (dir > 0)
                ConfirmOpen(CONFIRM_QUIT);
            return;
        case ITEM_ACHIEVEMENTS_MENU:
            if (dir > 0) AchievementMenuOpen();
            return;
        case ITEM_SCENES_MENU:
            if (dir > 0) SceneMenuOpen();
            return;
        case ITEM_CHEAT_REBEL_LIST:
            if (dir > 0) RebelMenuOpen();
            return;
        case ITEM_CHEAT_REBEL:
        case ITEM_ACH_MODE: /* in Rebel mode A offers to turn it off; the other modes only explain (their sign) */
            if (dir > 0 && PortRebelActive())
                ConfirmOpen(CONFIRM_REBEL);
            return;
        case ITEM_CHEAT_SCENES:
            if (dir > 0) {
                extern void PortScenesUnlockAll(void);
                PortScenesUnlockAll();
                PortUiNotice(sCheatDone[Lang()]);
            }
            return;
        case ITEM_TOUCH_EDIT:
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__) || defined(PORT_ANDROID64) || defined(PORT_TOUCH)
            if (dir > 0 && gPortConfig.hideTouchControls != 1) {
                Close();
                sTouchEdit = 1; /* the game stays held until the editor's tick (PortUiTouchEdit(0)) */
                PortAndroidTouchEditStart();
            }
#endif
            return;
        case ITEM_REMATCH_MENU:
            if (dir > 0) { sPage = PAGE_REMATCH; sCursor = sScroll = ITEM_REMATCH_0; }
            break;
        case ITEM_REMATCH_BACK:
            sPage = PAGE_MAIN; sCursor = ITEM_REMATCH_MENU; sScroll = 0;
            break;
        case ITEM_CONTROLS_MENU:
            if (dir > 0) {
                sPage = PAGE_CONTROLS;
                sControlPad = 0;
                sCursor = sScroll = ITEM_CONTROL_A;
            }
            break;
        case ITEM_CHEAT_RIKU:
            gPortConfig.cheatUnlockRiku = !gPortConfig.cheatUnlockRiku;
            break;
        case ITEM_CHEAT_ONEHIT:
            gPortConfig.cheatOneHit = !gPortConfig.cheatOneHit;
            break;
        case ITEM_CHEAT_INFHP:
            gPortConfig.cheatInfiniteHp = !gPortConfig.cheatInfiniteHp;
            break;
        case ITEM_CHEAT_STATES: /* off at once; on only through the warning */
            if (gPortConfig.cheatSaveStates) {
                gPortConfig.cheatSaveStates = 0;
                break;
            }
            ConfirmOpen(CONFIRM_STATES);
            return;
        case ITEM_CHEAT_GBA_MAP:
            gPortConfig.gbaMapLogic = gPortConfig.gbaMapLogic == 1 ? 2 : gPortConfig.gbaMapLogic == 2 ? 0 : 1;
            break;
        case ITEM_CHEAT_TITLE_BRIGHTNESS:
            gPortConfig.titleBrightnessButton = !gPortConfig.titleBrightnessButton;
            break;
        case ITEM_CHEAT_MAXLEVEL:
        case ITEM_CHEAT_MAPCARDS:
        case ITEM_CHEAT_JOURNAL:
            /* (the battle card collection is filled from the launcher's save editor) */
            if (dir > 0 && (item == ITEM_CHEAT_MAXLEVEL ? PortCheatMaxLevel() :
                            item == ITEM_CHEAT_MAPCARDS ? PortCheatMapCards() : PortCheatJournal())) {
                Close();
                PortUiNotice(sCheatDone[Lang()]);
            }
            break;
        case ITEM_CHEAT_DEBUG:
            if (PortDebugModeAvailable()) {
                PortDebugModeEnter();
                Close();
            }
            break;
        case ITEM_CHEATS_BACK:
            sPage = PAGE_MAIN; sCursor = ITEM_CHEATS_MENU; sScroll = 0;
            break;
        case ITEM_CONTROL_A: case ITEM_CONTROL_B: case ITEM_CONTROL_L: case ITEM_CONTROL_R:
        case ITEM_CONTROL_START: case ITEM_CONTROL_SELECT: case ITEM_CONTROL_UP: case ITEM_CONTROL_DOWN:
        case ITEM_CONTROL_LEFT: case ITEM_CONTROL_RIGHT: case ITEM_CONTROL_STOCK: case ITEM_CONTROL_DODGE:
        case ITEM_CONTROL_UNSTOCK:
            if (dir) { sControlPad = !sControlPad; sControlCapture = 0; } else sControlCapture = 1;
            break;
        case ITEM_CONTROL_RESET:
            if (dir > 0) ResetControlBindings();
            break;
        case ITEM_CONTROLS_BACK:
            PortConfigSave(); sPage = PAGE_MAIN; sCursor = ITEM_CONTROLS_MENU; sScroll = 0;
            break;
        case ITEM_PS2_MENU:
            if (dir > 0 && gPortConfig.ps2Mode) {
                sPage = PAGE_PS2;
                sCursor = ITEM_PS2_DIFFICULTY;
                sScroll = ITEM_PS2_DIFFICULTY;
            }
            break;
        case ITEM_PS2_BACK:
            sPage = PAGE_MAIN;
            sCursor = ITEM_PS2_MENU;
            break;
        case ITEM_NG_VERSION:
            /* HD text and the one-button controls stay as the start's mode set them */
            sNgRecom = !sNgRecom;
            break;
        case ITEM_NG_HDTEXT:
            gPortConfig.hdText = !gPortConfig.hdText;
            break;
        case ITEM_NG_QOL:
            PortSetQolButtons(!PortQolButtons());
            break;
        case ITEM_NG_START:
            PortRecomSetActive(sNgRecom);
            Close();
            sCloseSound = 0; /* the new game begins */
            break;
        case ITEM_NG_DIFFICULTY:
        case ITEM_PS2_DIFFICULTY:
            gPortConfig.ps2Difficulty = Wrap(gPortConfig.ps2Difficulty + dir, 3);
            break;
        case ITEM_PS2_FASTTEXT:
            gPortConfig.ps2FastText = !gPortConfig.ps2FastText;
            break;
        case ITEM_MUSIC:
            gPortConfig.musicVolume = SDL_clamp(gPortConfig.musicVolume + dir * 10, 0, 100);
            break;
        case ITEM_SFX:
            gPortConfig.sfxVolume = SDL_clamp(gPortConfig.sfxVolume + dir * 10, 0, 100);
            break;
        case ITEM_MASTER:
            gPortConfig.masterVolume = SDL_clamp(gPortConfig.masterVolume + dir * 10, 0, 100);
            break;
    }
    PortVideoApplyConfig();
}

/* A on the resolution row: the browsed resolution takes effect */
static void ConfirmFsRes(void) {
    int i = sFsPending >= 0 ? sFsPending : ModeIndex();
    gPortConfig.fullscreenWidth = i ? sModeW[i - 1] : 0;
    gPortConfig.fullscreenHeight = i ? sModeH[i - 1] : 0;
    sFsPending = -1;
    PortVideoApplyConfig();
}

/* ---- public ------------------------------------------------------------------ */

static void CheckNewAssets(void);

void PortUiInit(void) {
    Uint64 start = SDL_GetPerformanceCounter();
    extern void PortHdPackCheck(void);
    PortHdPackCheck(); /* <data folder>/ReKHCoM-HD.zip, copied as one file: into hd first */
#ifdef PORT_LINUX
    {
        /* once per installation: the native Linux/Steam Deck build is an alpha; the Windows one runs through Proton
           with the GPU (user 25/10) */
        extern void PortAchievementToast(const char* title, const char* detail, const char* label, int badgeIndex);
        const char* mark = PortConfigPath("linux_alpha_notice.txt");
        FILE* f = fopen(mark, "r");
        if (f) {
            fclose(f);
        } else if ((f = fopen(mark, "w")) != NULL) {
            fputs("shown\n", f);
            fclose(f);
            static const char* const title[LANG_COUNT] = {
                "Native Linux build (alpha)", "Version Linux native (alpha)", "Native Linux-Version (Alpha)",
                "Versione Linux nativa (alpha)", "Versión nativa de Linux (alpha)", "Linux ネイティブ (アルファ)" };
            static const char* const detail[LANG_COUNT] = {
                "The Windows version also runs through Proton, with the GPU.",
                "La version Windows fonctionne aussi avec Proton, avec le GPU.",
                "Die Windows-Version läuft auch über Proton, mit der GPU.",
                "Anche la versione Windows funziona con Proton, con la GPU.",
                "La versión de Windows también funciona por Proton, con la GPU.",
                "WindowsのゲームもProtonでGPUを使って動きます。" };
            PortAchievementToast(title[Lang()], detail[Lang()],
                                 "ReKHCoM", -1);
        }
    }
#endif
    /* Asset discovery also validates the optional Japanese cartridge's CRC.
       Do that before the game starts, rather than blocking the first visible
       title frame for a full 32 MB scan (even with undub switched off).
       CheckNewAssets keeps the pending import notice for the title. */
    CheckNewAssets();
    PortLog("startup: optional assets checked in %.1f ms",
            1000.0 * (SDL_GetPerformanceCounter() - start) / SDL_GetPerformanceFrequency());
}

static int sScenePause;
int PortUiActive(void) {
    return sOpen || sScenePause || sTouchEdit; /* the scene pause and the touch layout editor hold the game too */
}

void PortUiTouchEdit(int on) {
    sTouchEdit = on;
}

/* Fades: the picture goes to black, the menu comes in from black, and the
   reverse on closing (MENU_FADE frames each way). */
#define MENU_FADE 12
#define MENU_FADE_COLOR 0xFF000000u
#define MENU_PAGE_FADE 10 /* frames a page change fades in */
static int sFade;    /* frames since the menu opened */
static int sClosing; /* frames left of the menu fading to black */
static int sReturn;  /* frames left of the black fading back to the game */
/* step of steps as a cover of 0..256, slow at both ends: no first or last jump */
static int FadeEase(int step, int steps) {
    step = SDL_clamp(step, 0, steps);
    return 256 * step * step * (3 * steps - 2 * step) / (steps * steps * steps);
}
static int sHarnessTick, sHarnessShotPending;

/* Options > Return to title screen, once the menu has closed (PortFrame resets the game). */
int PortUiTakeTitleRequest(void) {
    if (!sTitleRequest || sOpen)
        return 0;
    sTitleRequest = 0;
    return 1;
}

int PortUiMenuCanvas(void) {
    return sOpen && sFade >= MENU_FADE;
}

int PortUiSceneFade(void) {
    if (sOpen && sFade < MENU_FADE) return SDL_min(255, FadeEase(sFade + 1, MENU_FADE));
    if (!sOpen && sReturn > 0) return SDL_min(255, FadeEase(sReturn, MENU_FADE + 1));
    return 0;
}

int PortUiTakeMenuSound(int open) {
    int* flag = open ? &sOpenSound : &sCloseSound;
    int take = *flag;
    *flag = 0;
    return take;
}

/* Counts every opening of the options: an event reading a START tap ignores one held across an opening (START +
   SELECT opens them; the START released when they close is not a tap of the scene's). */
static unsigned sOpenSerial;
unsigned PortUiOpenSerial(void) {
    return sOpenSerial;
}

void PortUiOpenOptions(void) {
    extern int PortSceneGalleryActive(void);
    if (PortSceneGalleryActive()) {
        extern void PortUiOpenScenePause(int skippable);
        PortUiOpenScenePause(1); /* pause the replay; never switch banks or edit its paused original game */
        return;
    }
    if (sOpen)
        return;
    PortHdMediaInvalidate();
    sOpen = 1;
    ResetMenuAxes(); /* an already held trigger cannot confirm the newly opened menu */
    sOpenSerial++;
    sConfirm = CONFIRM_NONE;
    sOpenSound = !SDL_getenv("KHCOM_OPTIONS_SHOT");
    sCloseSound = 0;
    sFade = SDL_getenv("KHCOM_OPTIONS_SHOT") ? MENU_FADE * 2 : 0; /* test shots: no fade */
    sClosing = 0;
    sReturn = 0;
    sCursor = ITEM_DODGE; /* the first row under the first heading */
    sScroll = 0;
    sPage = PAGE_MAIN;
    sHarnessTick = 0;
    sHarnessShotPending = 0;
    if (SDL_getenv("KHCOM_OPTIONS_CURSOR")) /* test harness: shot of a lower row */
        sCursor = SDL_clamp(SDL_atoi(SDL_getenv("KHCOM_OPTIONS_CURSOR")), 0, ITEM_COUNT - 1);
    if (SDL_getenv("KHCOM_OPTIONS_FONTCHOICE")) /* test harness: the HD text font window open */
        ConfirmOpen(CONFIRM_FONT);
    if (sCursor >= ITEM_CHEAT_DEBUG && sCursor <= ITEM_CHEATS_BACK) /* a row of the Cheats page */
        sPage = PAGE_CHEATS;
    if (sCursor >= ITEM_CONTROL_A && sCursor <= ITEM_CONTROLS_BACK) /* a row of the Controls page */
        sPage = PAGE_CONTROLS;
    if (sCursor >= ITEM_HD_MEDIA_AUTO && sCursor <= ITEM_HD_MEDIA_BACK) sPage = PAGE_HD_MEDIA;
    RefreshModes();
    if (SDL_getenv("KHCOM_ACHIEVEMENTS_SHOT")) AchievementMenuOpen();
    if (SDL_getenv("KHCOM_SCENES_SHOT")) SceneMenuOpen();
    if (SDL_getenv("KHCOM_OPTIONS_AUDIT"))
        PortLog("options-lifecycle: open serial=%u frame=%u", sOpenSerial, PortFrameCount());
    AuditOptions("open");
}

/* map.c: a new game was confirmed. Original preselected; its options start as the graphics mode chosen on the first
   start (or Options since) left them, not the cartridge's (24/10: HD text turned itself off on Android). */
void PortUiOpenNewGame(void) {
    /* unattended runs (KHCOM_FAST batteries, the bot, replays) start as the
       original unless a test drives this page */
    if ((SDL_getenv("KHCOM_FAST") || SDL_getenv("KHCOM_BOT")) && !SDL_getenv("KHCOM_OPTIONS_ACTIONS") && !SDL_getenv("KHCOM_WIZARD_KEYS")) {
        PortRecomSetActive(0);
        return;
    }
    PortUiOpenOptions();
    sOpenSound = 0; /* the game's own confirm has just sounded */
    sPage = PAGE_NEWGAME;
    sNgRecom = 0;
    /* the version is always the first question */
    sWizStep = WIZ_VERSION;
    sWizCursor = 0;
    PortVideoApplyConfig();
}

/* The first start (graphics_mode=0 in kh_com.ini): which mode, before the title. Unattended runs keep the settings
   as they are unless a test drives this window (KHCOM_MODE_CHOICE). */
static int sNewAssets = -1; /* PORT_ASSET_* bits imported since the last start whose option is off (-1 not looked) */
static int sAssetPick; /* the new assets' switches: the ones to turn on */

static int AssetOptionOn(int asset) {
    switch (asset) {
        case PORT_ASSET_HD_CARDS: return gPortConfig.hdCards;
        case PORT_ASSET_HD_MUSIC: return gPortConfig.hdMusic;
        case PORT_ASSET_HD_MOVIES: return gPortConfig.hdMovies;
        case PORT_ASSET_HD_SCENES: return gPortConfig.hdScenes;
        case PORT_ASSET_HD_SUBS: return gPortConfig.hdSubtitles;
        default: return gPortConfig.undub;
    }
}

/* Once per run, after the first start's mode: what the launcher brought since the last start (the HD mod's parts, the
   Japanese ROM of the undub) is offered once; an older kh_com.ini knows nothing yet, so what is there counts as known. */
static void CheckNewAssets(void) {
    int now, i;
    if (sNewAssets >= 0)
        return;
    now = PortAssetsPresentMask();
    sNewAssets = 0;
    if (gPortConfig.assetsSeen >= 0)
        for (i = 0; i < PORT_ASSET_COUNT; i++)
            if ((now & ~gPortConfig.assetsSeen) >> i & 1 && !AssetOptionOn(i))
                sNewAssets |= 1 << i;
    if (gPortConfig.assetsSeen != now) {
        gPortConfig.assetsSeen = now;
        PortConfigSave();
    }
}

int PortUiNeedsModeChoice(void) {
    int unattended = (SDL_getenv("KHCOM_FAST") || SDL_getenv("KHCOM_BOT")) && !SDL_getenv("KHCOM_MODE_CHOICE");
    if (sOpen)
        return 0;
    if (gPortConfig.graphicsMode == PORT_MODE_CHOOSE)
        return !unattended;
    CheckNewAssets();
    return sNewAssets > 0 && !unattended;
}

static int HdAnyImported(void) {
    return PortAssetPresent(PORT_ASSET_HD_CARDS) || PortAssetPresent(PORT_ASSET_HD_MOVIES) ||
           PortAssetPresent(PORT_ASSET_HD_MUSIC);
}

static int sModeNoHd; /* nothing of the HD mod imported: the HD mode is not offered (24/10, seen on Android) */
void PortUiOpenModeChoice(void) {
    PortUiOpenOptions();
    sOpenSound = 0;
    sPage = PAGE_NEWGAME;
    sModeNoHd = !HdAnyImported();
    sWizStep = gPortConfig.graphicsMode != PORT_MODE_CHOOSE ? WIZ_ASSETS : sModeNoHd ? WIZ_MODE_GBA : WIZ_MODE;
    sWizCursor = 0;
    sAssetPick = sNewAssets; /* every switch on: the player turns off what they do not want */
}

/* The online lobby (port_lobby.c), before the link battle's menu: the public rooms, open one, enter one, or the
   cable. The game waits under it as under the options. */
static int sLobbyCursor;
static int sLobbyNaming; /* "Create room": its name is being written */
static int sLobbyOnBar, sLobbyButton, sLobbyMoved, sLobbyScroll;
static void LobbyKey(int key);
static void LobbyNameEnd(void);
static void LobbyNameAppend(const char* text);
static void LobbyNameBackspace(void);
void PortUiOpenLobby(void) {
    extern void PortLobbyRefresh(void);
    PortUiOpenOptions();
    sOpenSound = 0; /* the game's own confirm has just sounded */
    sPage = PAGE_LOBBY;
    sLobbyCursor = 0;
    sLobbyMoved = sLobbyScroll = 0;
    sLobbyOnBar = 1;
    sLobbyButton = 0;
    LobbyNameEnd();
    PortLobbyRefresh();
}

void PortUiForceClose(void) {
    extern void PortSceneGalleryPreviewCancel(void);
    PortSceneGalleryPreviewCancel();
    sOpenSound = sCloseSound = 0;
    sOpen = 0;
    sClosing = 0;
    sReturn = 0;
}

static void Close(void);

void PortUiHarnessToggle(void) {
    if (!sOpen)
        PortUiOpenOptions();
    else
        Close();
}

/* The game stays paused (sOpen) until the menu has faded out. */
static void Close(void) {
    if (sClosing > 0)
        return;
    sClosing = MENU_FADE;
    if (SDL_getenv("KHCOM_OPTIONS_AUDIT"))
        PortLog("options-lifecycle: close serial=%u frame=%u tick=%d", sOpenSerial, PortFrameCount(), sHarnessTick);
    sCloseSound = 1;
    PortConfigSave();
    PortInputSuppressUntilRelease();
}

/* The save file was damaged (port/save_guard.h): what was loaded instead, as one more sign of the title's. */
static const char* sSaveSign;
static int sSaveSignFrames;
void PortUiSaveDamaged(int recovered) {
    static const char* const text[2][LANG_COUNT] = {
        { "Damaged save kept aside", "Sauvegarde endommagée mise de côté", "Defekter Spielstand beiseitegelegt",
          "Salvataggio danneggiato messo da parte", "Partida dañada: guardada aparte", "セーブデータがこわれています" },
        { "Damaged save: previous one loaded", "Sauvegarde endommagée : copie chargée", "Spielstand defekt: Kopie geladen",
          "Salvataggio danneggiato: caricata la copia", "Partida dañada: cargada la copia", "セーブデータのコピーをロード" },
    };
    sSaveSign = text[recovered != 0][Lang()];
    sSaveSignFrames = 600; /* the logo comes first: still there at PRESS START */
}

/* A step of the main zoom from the keyboard (+/-) or Select + Up/Down, with a notice. dir < 0: closer. */
void PortUiZoomStep(int dir) {
    char text[64];
    int l = Lang();
    if (gPortConfig.viewMode != PORT_VIEW_AUTO) {
        SDL_snprintf(text, sizeof(text), "Zoom %s", sAutoOnly[l]);
    } else {
        int z = PortConfigZoomNext(gPortConfig.zoom, dir);
        if (z != gPortConfig.zoom) {
            gPortConfig.zoom = z;
            PortConfigSave();
        }
        SDL_snprintf(text, sizeof(text), "Zoom x%d", PortConfigZoomId(z) / 2);
    }
    PortUiNotice(text);
}

void PortUiNotice(const char* text) {
    static const char* const prefix[LANG_COUNT][4] = {
        { "State", "saved", "loaded", "Slot" },
        { "État", "sauvegardé", "chargé", "Emplacement" },
        { "Zustand", "gespeichert", "geladen", "Platz" },
        { "Stato", "salvato", "caricato", "Slot" },
        { "Estado", "guardado", "cargado", "Ranura" },
        { "ステート", "セーブ", "ロード", "スロット" },
    };
    int l = Lang(), n;

    /* Translate the few messages the platform layer emits. */
    if (SDL_sscanf(text, "State %d saved", &n) == 1 && SDL_strstr(text, "saved"))
        SDL_snprintf(sNotice, sizeof(sNotice), "%s %d %s", prefix[l][0], n, prefix[l][1]);
    else if (SDL_sscanf(text, "State %d loaded", &n) == 1 && SDL_strstr(text, "loaded"))
        SDL_snprintf(sNotice, sizeof(sNotice), "%s %d %s", prefix[l][0], n, prefix[l][2]);
    else if (SDL_sscanf(text, "Slot %d", &n) == 1)
        SDL_snprintf(sNotice, sizeof(sNotice), "%s %d", prefix[l][3], n);
    else
        SDL_strlcpy(sNotice, text, sizeof(sNotice));
    sNoticeFrames = 120;
}

/* src/sio/sio.c over the network: the other player has not been heard for a while; the game waits (nothing is
   cut) and goes on when the packets come back. */
void PortUiLinkWaitingNotice(int seconds, int canGiveUp) {
    static const char* const text[LANG_COUNT] = {
        "Waiting for the other player... %d s", "En attente de l'autre joueur... %d s",
        "Warte auf den anderen Spieler... %d s", "In attesa dell'altro giocatore... %d s",
        "Esperando al otro jugador... %d s", "相手を待っています... %d",
    };
    static const char* const giveUp[LANG_COUNT] = { "   (hold " B_NO ": leave)", "   (maintenir " B_NO " : quitter)",
                                                    "   (" B_NO " halten: verlassen)", "   (tieni " B_NO ": esci)",
                                                    "   (mantén " B_NO ": salir)", "   (" B_NO " 長押し: やめる)" };
    SDL_snprintf(sNotice, sizeof(sNotice), text[Lang()], seconds);
    if (canGiveUp)
        SDL_strlcat(sNotice, giveUp[Lang()], sizeof(sNotice));
    sNoticeFrames = 90;
}

/* the save states' notices (F5, F8, F6/F7), what: 0 slot, 1 saved, 2 save failed, 3 loaded, 4 other version, 5 empty */
void PortUiStateNotice(int what, int slot) {
    static const char* const text[7][LANG_COUNT] = {
        { "Slot %d", "Emplacement %d", "Platz %d", "Slot %d", "Ranura %d", "スロット %d" },
        { "State %d saved", "État %d sauvegardé", "Zustand %d gespeichert", "Stato %d salvato", "Estado %d guardado",
          "ステート%d セーブ完了" },
        { "State %d: save failed", "État %d : échec de la sauvegarde", "Zustand %d: Speichern fehlgeschlagen",
          "Stato %d: salvataggio non riuscito", "Estado %d: no se pudo guardar", "ステート%d セーブ失敗" },
        { "State %d loaded", "État %d chargé", "Zustand %d geladen", "Stato %d caricato", "Estado %d cargado",
          "ステート%d ロード完了" },
        { "State %d: other version", "État %d : autre version", "Zustand %d: andere Version", "Stato %d: altra versione",
          "Estado %d: otra versión", "ステート%d ちがうバージョン" },
        { "State %d: empty", "État %d : vide", "Zustand %d: leer", "Stato %d: vuoto", "Estado %d: vacío",
          "ステート%d データなし" },
        { "No states here: save inside the game", "Pas d'états ici : sauvegarde dans le jeu",
          "Hier keine Zustände: im Spiel speichern", "Qui niente stati: salva nel gioco",
          "Aquí no hay estados: guarda dentro del juego", "ステートなし ゲームでセーブしてください" }, /* Android, web */
    };
    char line[96];
    SDL_snprintf(line, sizeof(line), text[what][Lang()], slot);
    PortUiNotice(line);
}

/* port_steamlink.c's state on screen, in the game's language (en fr de it es ja) */
void PortUiLinkNotice(const char* const text[6], const char* name) {
    SDL_snprintf(sNotice, sizeof(sNotice), text[Lang()], name ? name : "");
    sNoticeFrames = 240;
}

/* map_tasks.c / poo.c: moogle points picked up on the field. Pickups close
   together add up in one notice: "+30 moogle points (total 1250)". */
void PortMoogleNotice(unsigned amount, unsigned total) {
    static const char* const text[LANG_COUNT] = {
        "+%u moogle points (total %u)", "+%u points mog (total %u)", "+%u Mogry-Punkte (gesamt %u)",
        "+%u punti moguri (totale %u)", "+%u puntos moguri (total %u)", "モーグリポイント +%u (合計 %u)",
    };
    static unsigned sum;
    static uint32_t last;
    uint32_t now = PortFrameCount();
    char line[96];

    if (!gPortConfig.moogleNotice)
        return;
    sum = (sNoticeFrames > 0 && now - last < 120) ? sum + amount : amount;
    last = now;
    SDL_snprintf(line, sizeof(line), text[Lang()], sum, total);
    PortUiNotice(line);
}

void PortUiTitleHint(void) {
    sTitleHintFrames = gPortConfig.hideTitleHint ? 0 : 2;
}

static void Move(int dir) {
    extern void PortMenuSoundClick(void);
    PortMenuSoundClick(); /* the debug menu's click, as its light moves */
    sFsPending = -1; /* leaving the row drops a resolution not applied */
    do {
        int first = PageFirst(), n = PageEnd() - first;
        sCursor = first + Wrap(sCursor - first + dir, n);
        while (IsHeading(sCursor))
            sCursor = first + Wrap(sCursor - first + dir, n);
    } while ((!ItemEnabled(sCursor) && !NeedsLauncher(sCursor)) || !ItemVisible(sCursor));
}

static int ScenePauseEvent(const SDL_Event* ev);
static SDL_Keycode UiMappedKey(SDL_Keycode key) {
    int action, slot;
    /* Navigation and the fixed enter/back shortcuts always remain usable. */
    switch (key) {
        case SDLK_UP: case SDLK_DOWN: case SDLK_LEFT: case SDLK_RIGHT:
        case SDLK_W: case SDLK_A: case SDLK_S: case SDLK_D:
        case SDLK_RETURN: case SDLK_SPACE: case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_F1: case SDLK_AC_BACK:
            return key;
    }
    for (action = 0; action < 2; action++)
        for (slot = 0; slot < 2; slot++)
            if (gPortConfig.keys[action][slot] && key == (SDL_Keycode)gPortConfig.keys[action][slot])
                return action ? SDLK_Z : SDLK_X;
    return key;
}
static int UiListTriggerReserved(const SDL_Event* ev) {
    return !sScenePause && (sPage == PAGE_ACHIEVEMENTS || sPage == PAGE_SCENES) &&
           ev->type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
           (ev->gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || ev->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
}

int PortUiHandleEvent(const void* p) {
    const SDL_Event* ev = (const SDL_Event*)p;
    SDL_Event mapped;

    /* Device ownership lives in the input layer, including during capture. */
    if (ev->type == SDL_EVENT_GAMEPAD_ADDED) return 0;
#ifndef PORT_SDL_BRIDGE
    if (ev->type == SDL_EVENT_GAMEPAD_REMOVED ||
        ev->type == SDL_EVENT_JOYSTICK_ADDED || ev->type == SDL_EVENT_JOYSTICK_REMOVED) return 0;
#endif

    if ((sOpen || sScenePause) && sPage == PAGE_CONTROLS && sControlCapture) {
        /* Track releases without turning the captured input into a menu key. */
        PortInputRawMenuEvent(ev, &mapped);
    } else if (sOpen || sScenePause) {
        /* List triggers remain shortcuts even when an axis is also bound to A/B. */
        int reserved = UiListTriggerReserved(ev);
        int axis = reserved ? 0 : KhPadMenuAxis(ev, gPortConfig.pad, sUiAxisHeld, &mapped);
        if (axis == 1) return 1;
        if (axis == 2) ev = &mapped;
        if ((ev->type == SDL_EVENT_KEY_DOWN || ev->type == SDL_EVENT_KEY_UP) &&
            (sScenePause || sConfirm || (sPage != PAGE_SCENES && sPage != PAGE_ACHIEVEMENTS && sPage != PAGE_LOBBY))) {
            mapped = *ev;
            mapped.key.key = UiMappedKey(ev->key.key);
            ev = &mapped;
        }
        {
            int raw = PortInputRawMenuEvent(ev, &mapped);
            if (raw == 1) return 1;
            if (raw == 2) ev = &mapped;
        }
    }

    if (sScenePause)
        return ScenePauseEvent(ev);

    if (sOpen && (sClosing > 0 || sFade < MENU_FADE)) /* fading: the menu takes no input */
        return ev->type == SDL_EVENT_KEY_DOWN || ev->type == SDL_EVENT_KEY_UP ||
               ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || ev->type == SDL_EVENT_GAMEPAD_BUTTON_UP;
    if (!sOpen) {
        if (PortInputRawMenuChord(ev)) {
            PortUiOpenOptions();
            return 1;
        }
        if (ev->type == SDL_EVENT_KEY_DOWN && !ev->key.repeat && (ev->key.key == SDLK_F1 || ev->key.key == SDLK_ESCAPE)) {
            PortUiOpenOptions();
            return 1;
        }
        /* Start + Select anywhere (the bound buttons and keys): the other one
           is read as it is now, so a release the overlay swallowed never
           leaves a half combo behind. */
        if (ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            SDL_Gamepad* pad = SDL_GetGamepadFromID(ev->gbutton.which);
            int start = gPortConfig.pad[PORT_ACT_START], select = gPortConfig.pad[PORT_ACT_SELECT];
            int b = ev->gbutton.button;
            if (b == SDL_GAMEPAD_BUTTON_GUIDE
                || (pad != NULL && b == start && select >= 0 && KhPadButtonDown(pad, select, gPortConfig.padLayout))
                || (pad != NULL && b == select && start >= 0 && KhPadButtonDown(pad, start, gPortConfig.padLayout))) {
                PortUiOpenOptions();
                return 1;
            }
        }
        if (ev->type == SDL_EVENT_KEY_DOWN && !ev->key.repeat) {
            const bool* held = SDL_GetKeyboardState(NULL);
            int i, isStart = 0, isSelect = 0, startHeld = 0, selectHeld = 0;
            for (i = 0; i < 2; i++) {
                SDL_Keycode ks = (SDL_Keycode)gPortConfig.keys[PORT_ACT_START][i];
                SDL_Keycode kl = (SDL_Keycode)gPortConfig.keys[PORT_ACT_SELECT][i];
                if (ks != 0) {
                    isStart |= ev->key.key == ks;
                    startHeld |= held[SDL_GetScancodeFromKey(ks, NULL)];
                }
                if (kl != 0) {
                    isSelect |= ev->key.key == kl;
                    selectHeld |= held[SDL_GetScancodeFromKey(kl, NULL)];
                }
            }
            if ((isStart && selectHeld) || (isSelect && startHeld)) {
                PortUiOpenOptions();
                return 1;
            }
        }
        return 0;
    }

    if (sConfirm) {
        int key = -1;
        if (ev->type == SDL_EVENT_KEY_DOWN) {
            switch (ev->key.key) {
                case SDLK_UP: case SDLK_W: key = 0; break;
                case SDLK_DOWN: case SDLK_S: key = 1; break;
                case SDLK_RETURN: case SDLK_SPACE: case SDLK_X: case SDLK_K: key = ev->key.repeat ? -1 : 2; break;
                case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_F1: case SDLK_Z: case SDLK_J:
                    key = ev->key.repeat ? -1 : 3;
                    break;
            }
        } else if (ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            switch (UiPadButton(ev)) {
                case SDL_GAMEPAD_BUTTON_DPAD_UP: key = 0; break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN: key = 1; break;
                case SDL_GAMEPAD_BUTTON_SOUTH: key = 2; break;
                case SDL_GAMEPAD_BUTTON_EAST: case SDL_GAMEPAD_BUTTON_START: case SDL_GAMEPAD_BUTTON_BACK:
                case SDL_GAMEPAD_BUTTON_GUIDE:
                    key = 3;
                    break;
            }
        }
        if (key >= 0)
            ConfirmKey(key);
        return ev->type == SDL_EVENT_KEY_DOWN || ev->type == SDL_EVENT_KEY_UP ||
               ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || ev->type == SDL_EVENT_GAMEPAD_BUTTON_UP;
    }
    if (sPage == PAGE_ACHIEVEMENTS) {
        int click = 0;
        if (ev->type == SDL_EVENT_KEY_DOWN) {
            SDL_Keycode key = ev->key.key;
            click = key == SDLK_UP || key == SDLK_DOWN || key == SDLK_LEFT || key == SDLK_RIGHT ||
                    key == SDLK_W || key == SDLK_S || key == SDLK_A || key == SDLK_D || key == '\t';
        } else if (ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            int button = ev->gbutton.button;
            click = button == SDL_GAMEPAD_BUTTON_DPAD_UP || button == SDL_GAMEPAD_BUTTON_DPAD_DOWN ||
                    button == SDL_GAMEPAD_BUTTON_DPAD_LEFT || button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT ||
                    button == SDL_GAMEPAD_BUTTON_NORTH;
        }
        if (click) { extern void PortMenuSoundClick(void); PortMenuSoundClick(); }
        return AchievementMenuInput(ev);
    }
    if (sPage == PAGE_SCENES) {
        if (ev->type == SDL_EVENT_KEY_DOWN || ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            extern void PortMenuSoundClick(void);
            PortMenuSoundClick();
        }
        return SceneMenuInput(ev);
    }
    if (sPage == PAGE_LOBBY && sLobbyNaming && (ev->type == SDL_EVENT_TEXT_INPUT || ev->type == SDL_EVENT_KEY_DOWN)) {
        if (ev->type == SDL_EVENT_TEXT_INPUT)
            LobbyNameAppend(ev->text.text);
        else if (ev->key.key == SDLK_BACKSPACE)
            LobbyNameBackspace();
        else if ((ev->key.key == SDLK_RETURN || ev->key.key == SDLK_KP_ENTER) && !ev->key.repeat)
            LobbyKey(3);
        else if (ev->key.key == SDLK_ESCAPE && !ev->key.repeat)
            LobbyKey(4);
        return 1; /* letters are the name's, not the menu's */
    }
    if (sPage == PAGE_LOBBY && (ev->type == SDL_EVENT_KEY_DOWN || ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)) {
        int key = -1;
        if (ev->type == SDL_EVENT_KEY_DOWN) {
            switch (ev->key.key) {
                case SDLK_UP: case SDLK_W: key = 0; break;
                case SDLK_DOWN: case SDLK_S: key = 1; break;
                case SDLK_LEFT: case SDLK_A: key = 5; break;
                case SDLK_RIGHT: case SDLK_D: key = 6; break;
                case SDLK_RETURN: case SDLK_SPACE: case SDLK_X: case SDLK_K: key = ev->key.repeat ? -1 : 3; break;
                case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_Z: case SDLK_J: key = ev->key.repeat ? -1 : 4; break;
            }
        } else {
            switch (UiPadButton(ev)) {
                case SDL_GAMEPAD_BUTTON_DPAD_UP: key = 0; break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN: key = 1; break;
                case SDL_GAMEPAD_BUTTON_DPAD_LEFT: key = 5; break;
                case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: key = 6; break;
                case SDL_GAMEPAD_BUTTON_SOUTH: case SDL_GAMEPAD_BUTTON_START: key = 3; break;
                case SDL_GAMEPAD_BUTTON_EAST: key = 4; break;
            }
        }
        if (key >= 0)
            LobbyKey(key);
        return 1;
    }
    if (sPage == PAGE_NEWGAME && (ev->type == SDL_EVENT_KEY_DOWN || ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)) {
        int key = -1;
        if (ev->type == SDL_EVENT_KEY_DOWN) {
            switch (ev->key.key) {
                case SDLK_UP: case SDLK_W: key = 0; break;
                case SDLK_DOWN: case SDLK_S: key = 1; break;
                case SDLK_LEFT: case SDLK_RIGHT: case SDLK_A: case SDLK_D: key = 2; break;
                case SDLK_RETURN: case SDLK_SPACE: case SDLK_X: case SDLK_K: key = 3; break;
                case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_Z: case SDLK_J: key = ev->key.repeat ? -1 : 4; break;
            }
        } else {
            switch (UiPadButton(ev)) {
                case SDL_GAMEPAD_BUTTON_DPAD_UP: key = 0; break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN: key = 1; break;
                case SDL_GAMEPAD_BUTTON_DPAD_LEFT: case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: key = 2; break;
                case SDL_GAMEPAD_BUTTON_SOUTH: case SDL_GAMEPAD_BUTTON_START: key = 3; break;
                case SDL_GAMEPAD_BUTTON_EAST: key = 4; break;
            }
        }
        if (key >= 0)
            WizKey(key);
        return 1;
    }
    if (sPage == PAGE_CONTROLS && sControlCapture && sCursor >= ITEM_CONTROL_A && sCursor <= ITEM_CONTROL_UNSTOCK) {
        int action = sCursor - ITEM_CONTROL_A;
        if (ev->type == SDL_EVENT_KEY_DOWN && !ev->key.repeat) {
            if (ev->key.key == SDLK_ESCAPE || ev->key.key == SDLK_AC_BACK) sControlCapture = 0;
            else if (!sControlPad) { gPortConfig.keys[action][0] = ev->key.key == SDLK_DELETE ? 0 : (int)ev->key.key; sControlCapture = 0; PortInputResetBindings(); PortConfigSave(); }
            else if (ev->key.key == SDLK_DELETE) { gPortConfig.pad[action] = -1; sControlCapture = 0; PortConfigSave(); }
            return 1;
        }
        if (sControlPad && ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) { gPortConfig.pad[action] = ev->gbutton.button; sControlCapture = 0; PortConfigSave(); return 1; }
        if (sControlPad && ev->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && SDL_abs(ev->gaxis.value) > 16000) { gPortConfig.pad[action] = PORT_PAD_AXIS_BASE + ev->gaxis.axis * 2 + (ev->gaxis.value < 0); sControlCapture = 0; PortConfigSave(); return 1; }
        if (sControlPad) {
            int binding = PortInputRawBinding(ev);
            if (binding >= 0) {
                gPortConfig.pad[action] = binding;
                sControlCapture = 0;
                PortInputResetRawMenu();
                PortInputResetBindings();
                PortConfigSave();
                return 1;
            }
        }
        /* waiting for a key with no keyboard (issue #37): a gamepad button, a tap or a click cancels it */
        if (!sControlPad && (ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || ev->type == SDL_EVENT_MOUSE_BUTTON_DOWN || ev->type == SDL_EVENT_FINGER_DOWN))
            sControlCapture = 0;
        return 1;
    }
    if (ev->type == SDL_EVENT_KEY_DOWN) {
        switch (ev->key.key) {
            case SDLK_UP:
            case SDLK_W:
                Move(-1);
                break;
            case SDLK_DOWN:
            case SDLK_S:
                Move(1);
                break;
            case SDLK_LEFT:
            case SDLK_A:
                if (!OpensSomething(sCursor))
                    Change(sCursor, -1);
                break;
            case SDLK_RIGHT:
            case SDLK_D:
                if (!OpensSomething(sCursor))
                    Change(sCursor, 1);
                break;
            case SDLK_RETURN:
            case SDLK_SPACE:
            case SDLK_X:
            case SDLK_K:
                if (sCursor == ITEM_HDTEXT && gPortConfig.hdText) {
                    sConfirmCursor = gPortConfig.hdFont == 2;
                    ConfirmOpen(CONFIRM_FONT);
                } else if (sCursor == ITEM_CLOSE)
                    Close();
                else if (sCursor == ITEM_FS_RES)
                    ConfirmFsRes();
                else if (sPage == PAGE_CONTROLS)
                    Change(sCursor, sCursor == ITEM_CONTROL_RESET ? 1 : 0);
                else
                    Change(sCursor, 1);
                break;
            case SDLK_ESCAPE:
            case SDLK_BACKSPACE:
            case SDLK_F1:
            case SDLK_Z:
            case SDLK_J:
                if (!ev->key.repeat) {
                    if (sPage == PAGE_NEWGAME)
                        Change(ITEM_NG_START, 1);
                    else if (sPage == PAGE_CHEATS)
                        Change(ITEM_CHEATS_BACK, 1);
                    else if (sPage == PAGE_REMATCH)
                        Change(ITEM_REMATCH_BACK, 1);
                    else if (sPage == PAGE_HD_MEDIA)
                        Change(ITEM_HD_MEDIA_BACK, 1);
                    else if (sPage == PAGE_PS2)
                        Change(ITEM_PS2_BACK, 1);
                    else if (sPage == PAGE_CONTROLS)
                        Change(ITEM_CONTROLS_BACK, 1);
                    else
                        Close();
                }
                break;
        }
        return 1;
    }
    if (ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        switch (UiPadButton(ev)) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP:
                Move(-1);
                break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
                Move(1);
                break;
            case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
                if (!OpensSomething(sCursor))
                    Change(sCursor, -1);
                break;
            case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
                if (!OpensSomething(sCursor))
                    Change(sCursor, 1);
                break;
            case SDL_GAMEPAD_BUTTON_SOUTH:
                if (sCursor == ITEM_HDTEXT && gPortConfig.hdText) {
                    sConfirmCursor = gPortConfig.hdFont == 2;
                    ConfirmOpen(CONFIRM_FONT);
                } else if (sCursor == ITEM_CLOSE)
                    Close();
                else if (sCursor == ITEM_FS_RES)
                    ConfirmFsRes();
                else if (sPage == PAGE_CONTROLS)
                    Change(sCursor, sCursor == ITEM_CONTROL_RESET ? 1 : 0);
                else
                    Change(sCursor, 1);
                break;
            case SDL_GAMEPAD_BUTTON_EAST:
                if (sPage == PAGE_NEWGAME) {
                    Change(ITEM_NG_START, 1);
                    break;
                }
                if (sPage == PAGE_CHEATS) { Change(ITEM_CHEATS_BACK, 1); break; }
                if (sPage == PAGE_REMATCH) { Change(ITEM_REMATCH_BACK, 1); break; }
                if (sPage == PAGE_HD_MEDIA) { Change(ITEM_HD_MEDIA_BACK, 1); break; }
                if (sPage == PAGE_PS2) { Change(ITEM_PS2_BACK, 1); break; }
                if (sPage == PAGE_CONTROLS) { Change(ITEM_CONTROLS_BACK, 1); break; }
                Close();
                break;
            case SDL_GAMEPAD_BUTTON_START:
            case SDL_GAMEPAD_BUTTON_BACK:
            case SDL_GAMEPAD_BUTTON_GUIDE:
                Close();
                break;
        }
        return 1;
    }
    if (ev->type == SDL_EVENT_KEY_UP || ev->type == SDL_EVENT_GAMEPAD_BUTTON_UP)
        return 1;
    return 0;
}

#define COL_TEXT 0xFFF0F4FFu
#define COL_SHADOW 0xFF202848u
#define COL_TITLE 0xFFF8D870u
#define COL_VALUE 0xFFA8D8FFu
#define COL_DIM 0xFF7880A0u
#define COL_PANEL 0xFF0C1030u
#define COL_BORDER 0xFFD8C080u
#define COL_SELECT 0xFF3050A8u

static const char* const sSkipText[LANG_COUNT] = {
    "Press again to skip the intro", "Appuyez encore pour passer l'intro", "Erneut drücken: Intro überspringen",
    "Premi di nuovo per saltare l'intro", "Pulsa otra vez para saltar la intro",
    "もう一度押すとイントロをスキップ",
};

void PortUiSkipPrompt(int visible) {
    sSkipPrompt = visible;
}

/* Copyright and logo screens (#24): A shows the prompt for 4 seconds, A again
   while it is up confirms. Called once per game frame; reset when leaving. */
static int sIntroSkipTimer;

int PortUiIntroSkip(int pressed) {
    if (pressed) {
        if (sIntroSkipTimer > 0) {
            PortUiIntroSkipReset();
            return 1;
        }
        sIntroSkipTimer = 4 * 60;
        PortUiSkipPrompt(1);
    } else if (sIntroSkipTimer > 0 && --sIntroSkipTimer == 0) {
        PortUiSkipPrompt(0);
    }
    return 0;
}

void PortUiIntroSkipReset(void) {
    sIntroSkipTimer = 0;
    PortUiSkipPrompt(0);
}

/* The handheld port's credit, part of the title (CREDITO-INTRO.md): still, in the white strip under PRESS START that only
   the 640x480 picture has, in the title bar's crimson. It follows the screen's fade. credito_intro=0 in kh_com.ini takes it away.
   The decompilation's author is credited in README.md. */
static int sTitleCreditFrames, sTitleCreditLogo;
extern uint16_t FadeGetColor(void), FadeGetPresentedAmount(void);

/* each frame the logo or the menu is up; logo: the logo's screen, not the menu that takes its place */
void PortUiTitleCredit(int logo) {
#if defined(_WIN32) || defined(PORT_LINUX) || defined(PORT_LINUX64_GUEST)
    sTitleCreditFrames = gPortConfig.introCredit ? 2 : 0;
#else
    sTitleCreditFrames = 0; /* the credit names the handheld and the PC ports only */
#endif
    sTitleCreditLogo = logo;
}

static void DrawTitleCredit(void) {
    const char* port = PortFixed480p() ? "R36S Port by MatyMeatBoy" : "PC Port by MatyMeatBoy"; /* the same in every language */
    uint32_t to = FadeGetColor() == 0x7FFF ? 0xFFFFFFFFu : 0xFF000000u;
    int fade = SDL_min(FadeGetPresentedAmount() * 256 / (31 << 8), 256);
    int x = gPortScreen.originX, y = gPortScreen.originY;
    uint32_t ink = Mix(0xFF880033u, to, fade), edge = Mix(0xFFE4D4DAu, to, fade);
    int under = sTitleCreditLogo && sSaveSignFrames <= 0; /* the damaged save's sign takes the same place */
    /* a PC window can have no strip under the picture, and without the HD letters it can be black or cut: the port's
       line under the developers' */
    if (!PortFixed480p() || !sHdUiFrame || !gPortConfig.hdText) {
        if (under)
            DrawText(port, x + 3, y + GBA_SCREEN_H - 30, ink, edge);
        return;
    }
    DrawText(port, x + 7, y + GBA_SCREEN_H - 3, ink, edge);
}

static void MenuButton(int x, int y, const char* text, int key);
static int MenuKeyWidth(int key);

/* Bottom right of the GBA picture: a debug-menu button with the text. */
static void DrawSkipPrompt(int l) {
    const char* text = sSkipText[l];
    int x = gPortScreen.originX + GBA_SCREEN_W - TextWidth(text) - 23 - MenuKeyWidth('A');
    int y = gPortScreen.originY + GBA_SCREEN_H - 15;

    MenuButton(x, y, text, 'A');
}

static int sSkipOwnLayer;

void PortUiSkipOwnLayer(int on) {
    sSkipOwnLayer = on;
}

int PortUiDrawSkipLayer(uint32_t* frame, int width, int height, int rect[4]) {
    const char* text;
    int l = Lang();

    if (!sSkipPrompt || sOpen)
        return 0;
    text = sSkipText[l];
    sFb = frame;
    sFbW = width;
    sFbH = height;
    DrawSkipPrompt(l);
    /* MenuButton's shade: from x - 3, y - 2, the text and the A key */
    rect[0] = gPortScreen.originX + GBA_SCREEN_W - TextWidth(text) - 26 - MenuKeyWidth('A');
    rect[1] = gPortScreen.originY + GBA_SCREEN_H - 17;
    rect[2] = TextWidth(text) + 26 + MenuKeyWidth('A');
    rect[3] = 14;
    return 1;
}

/* The state / slot notice, on a layer of its own above everything else (the
   presenter draws it last, at the window's scale): like the app's own HUD.
   Returns the width in GBA pixels, 0 when there is no notice. */
static char sFpsText[48];

void PortUiSetFps(float fps, float logic) {
    SDL_snprintf(sFpsText, sizeof(sFpsText), "%.1f FPS   %.1f Hz", fps, logic);
}

/* the online link's line (net_stats): round trip, input delay, the last rollback's frames */
static const char* NetLine(void) {
    extern int NetLinkStats(int* rttMs, int* delay);
    extern int PortRollbackLastDepth(void);
    static char text[64];
    int rtt, delay;
    if (!gPortConfig.netStats || !NetLinkStats(&rtt, &delay))
        return NULL;
    static const char* const line[LANG_COUNT] = {
        "Net %d ms  delay %d  rollback %d", "Réseau %d ms  délai %d  rollback %d", "Netz %d ms  Verzög. %d  Rollback %d",
        "Rete %d ms  ritardo %d  rollback %d", "Red %d ms  retardo %d  rollback %d", "通信 %d ms  おくれ %d  ロールバック %d" };
    SDL_snprintf(text, sizeof(text), line[Lang()],
                 rtt, delay, PortRollbackLastDepth());
    return text;
}

int PortUiDrawNotice(uint32_t* frame, int width, int height) {
    const char* text = sNotice;

    if (sNoticeFrames > 0)
        sNoticeFrames--;
    else if (gPortConfig.showFps)
        text = sFpsText;
    else if (!(text = NetLine()))
        return 0;
    sFb = frame;
    sFbW = width;
    sFbH = height;
    MenuButton(3, 2, text, 0);
    return SDL_min(TextWidth(text) + 26, width);
}

/* ---- the options screen, in the style of the cartridge's debug menu --------
   White, a list of bars on the left (a grey square and an underline; the
   current one black with a red square), and the debug menu's own picture of
   Sora (gDebugMenuBg*, decoded once from the ROM) at the bottom right. */

extern uint8_t gDebugMenuBgTiles[];
extern uint16_t gDebugMenuBgMap[];
extern uint16_t gDebugMenuBgPalette[];
void LZ77UnCompWram(const void* src, void* dst);

#define MENU_ART_X 114 /* the picture starts right of the debug menu's bars */
/* Japanese glyphs fill the whole 16-pixel cell (Latin ones 10 rows): the
   title and the list start a little lower. */
#ifdef VERSION_JP
#define MENU_TITLE_Y 5
#define MENU_TOP 18
#else
#define MENU_TITLE_Y 2
#define MENU_TOP 14
#endif

static uint32_t sMenuArt[GBA_SCREEN_W * GBA_SCREEN_H];
static int sMenuArtReady;

static void DecodeMenuArt(void) {
    static uint8_t tiles[32768];
    static uint16_t map[1024];
    int x, y;

#ifdef VERSION_EU
    LZ77UnCompWram(gDebugMenuBgTiles, tiles);
    LZ77UnCompWram(gDebugMenuBgMap, map);
#else
    memcpy(tiles, gDebugMenuBgTiles, 23360);
    memcpy(map, gDebugMenuBgMap, sizeof(map));
#endif
    for (y = 0; y < GBA_SCREEN_H; y++) {
        for (x = 0; x < GBA_SCREEN_W; x++) {
            uint16_t e = map[(y >> 3) * 32 + (x >> 3)];
            int tx = (e & 0x400) ? 7 - (x & 7) : (x & 7);
            int ty = (e & 0x800) ? 7 - (y & 7) : (y & 7);
            uint8_t v = tiles[(e & 0x3FF) * 64 + ty * 8 + tx];
            uint16_t c = gDebugMenuBgPalette[v];
            uint32_t r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
            sMenuArt[y * GBA_SCREEN_W + x] = v == 0 ? 0xFFFFFFFFu
                : 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (b << 3 | b >> 2);
        }
    }
    sMenuArtReady = 1;
}

static void Fill(int x0, int y0, int w, int h, uint32_t c) {
    int glyph;
    if (sFb == sHdUiFrame)
        for (glyph = 0; glyph < sHdUiCount; glyph++)
            if ((sHdUiGlyphs[glyph].code == -2 && sHdUiGlyphs[glyph].x < x0 + w &&
                 sHdUiGlyphs[glyph].x + sHdUiGlyphs[glyph].pw > x0 && sHdUiGlyphs[glyph].y < y0 + h &&
                 sHdUiGlyphs[glyph].y + sHdUiGlyphs[glyph].run > y0) ||
                (sHdUiGlyphs[glyph].x >= x0 && sHdUiGlyphs[glyph].x < x0 + w &&
                 sHdUiGlyphs[glyph].y >= y0 && sHdUiGlyphs[glyph].y < y0 + h))
                sHdUiGlyphs[glyph].alive = 0;
    int x, y;

    for (y = y0; y < y0 + h; y++)
        for (x = x0; x < x0 + w; x++)
            Pixel(x, y, c);
}

extern const uint16_t gDebugMenuCursorAnim0[];
extern const uint16_t* gDebugMenuCursorFrames[];
extern const uint8_t gDebugMenuCursorTiles[];
extern const uint16_t gDebugMenuCursorPalette[];
static Uint64 sMenuLightStart, sMenuLightDrawClock, sMenuLightClock;
static int sMenuLightFocus = -1;

/* the lights' clock: real time, but at most two ticks between two looks at it, so a stall (a busy disk, the window
   losing focus) does not jump a light from dim to full on the next frame (options-menu-idle-blink) */
static Uint64 MenuLightNow(void) {
    static Uint64 lastReal;
    Uint64 real = SDL_GetTicks() * 60 / 1000;
    if (lastReal && real > lastReal)
        sMenuLightClock += SDL_min(real - lastReal, (Uint64)2);
    lastReal = real;
    return SDL_getenv("KHCOM_MENU_FRAMECLOCK") ? sMenuLightDrawClock : sMenuLightClock;
}
uint64_t PortUiMenuLightTicks(void) { return MenuLightNow(); }

/* The cartridge's actual six-step cursor cycle (8 ticks per step), sampled
 * from its four sprite frames. Only the light's 5x5 face is copied: existing
 * square/bar/text dimensions stay unchanged. Frames and colours remain in ROM. */
static void MenuLight(int x, int y) {
    if (sHdUiFrame && sFb == sHdUiFrame && sHdUiCount < 2048) {
        /* A light uses the existing ordered glyph queue, so modals, fades
           and the gallery's saved drawing context handle it identically. */
        int n = sHdUiCount++;
        sHdUiGlyphs[n].code = -1;
        sHdUiGlyphs[n].x = x - 3; sHdUiGlyphs[n].y = y - 3;
        sHdUiGlyphs[n].pw = 11; sHdUiGlyphs[n].alive = 1;
        sHdUiGlyphs[n].face = 0xFFFFFFFFu; sHdUiGlyphs[n].shadow = 0xFF000000u;
        sHdUiGlyphs[n].run = ++sHdUiRun;
    }
    /* Keep the original pixels as a fallback, and byte-identical when HD
       menus are off. The HD light covers this entire indicator box. */
    const uint16_t* anim = gDebugMenuCursorAnim0;
    int count = anim[2], total = 0, frame = 0;
    for (int i = 0; i < count; ++i) total += anim[4 + i * 2];
    int tick = total > 0 ? (int)((MenuLightNow() - sMenuLightStart) % (unsigned)total) : 0;
    for (int i = 0; i < count; ++i) {
        frame = anim[3 + i * 2];
        if (tick < anim[4 + i * 2]) break;
        tick -= anim[4 + i * 2];
    }
    if (frame < 0 || frame > 3) return;
    const uint16_t* record = gDebugMenuCursorFrames[frame];
    for (int i = 0; i < record[0]; ++i) {
        const uint16_t* obj = record + 1 + i * 3;
        if ((obj[0] & 0xC0FF) != 0 || (obj[1] & 0xC1FF) != 0x4000) continue;
        int tile = obj[2] & 1023;
        for (int yy = 0; yy < 5; ++yy)
            for (int xx = 0; xx < 5; ++xx) {
                int sx = xx + 4, sy = yy + 3;
                if (obj[1] & 0x1000) sx = 15 - sx;
                if (obj[1] & 0x2000) sy = 15 - sy;
                int address = (tile + (sy / 8) * 2 + sx / 8) * 32 + (sy & 7) * 4 + (sx & 7) / 2;
                int index = (gDebugMenuCursorTiles[address] >> ((sx & 1) * 4)) & 15;
                uint16_t c = gDebugMenuCursorPalette[index];
                unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
                Pixel(x + xx, y + yy, 0xFF000000u | ((r << 3 | r >> 2) << 16) |
                      ((g << 3 | g >> 2) << 8) | (b << 3 | b >> 2));
            }
        return;
    }
}

extern uint8_t gMapMenuCursorTiles[];
extern uint16_t gMapMenuCursorPalette[];
extern uint16_t* gMapMenuCursorFrames[];
extern uint16_t gMapMenuCursorAnim2[];
static int sHandX, sHandY = -1, sInWindow;

/* The field menu's hand, from the cartridge's own frames and timing. Drawn last: it is taller than a row. */
static void HandDraw(void) {
    static const uint8_t shapeW[3][4] = { { 1, 2, 4, 8 }, { 2, 4, 4, 8 }, { 1, 1, 2, 4 } };
    static const uint8_t shapeH[3][4] = { { 1, 2, 4, 8 }, { 1, 1, 2, 4 }, { 2, 4, 4, 8 } };
    const uint16_t* anim = gMapMenuCursorAnim2;
    const uint16_t* record;
    int count = anim[2], total = 0, frame = 0, i, tick, px, py;

    if (sHandY < 0 || !GameLook())
        return;
    for (i = 0; i < count; i++) total += anim[4 + i * 2];
    tick = total > 0 ? (int)(MenuLightNow() % (unsigned)total) : 0;
    for (i = 0; i < count; i++) {
        frame = anim[3 + i * 2];
        if (tick < anim[4 + i * 2]) break;
        tick -= anim[4 + i * 2];
    }
    record = gMapMenuCursorFrames[frame & 3];
    for (i = 0; i < record[0]; i++) {
        const uint16_t* obj = record + 1 + i * 3;
        int shape = obj[0] >> 14, size = obj[1] >> 14, tile = obj[2] & 1023;
        int ox = obj[1] & 511, oy = obj[0] & 255, w, h;
        if (shape > 2) continue;
        w = shapeW[shape][size]; h = shapeH[shape][size];
        if (ox > 255) ox -= 512;
        if (oy > 127) oy -= 256;
        for (py = 0; py < h * 8; py++)
            for (px = 0; px < w * 8; px++) {
                int sx = obj[1] & 0x1000 ? w * 8 - 1 - px : px, sy = obj[1] & 0x2000 ? h * 8 - 1 - py : py;
                int at = (tile + (sy / 8) * w + sx / 8) * 32 + (sy & 7) * 4 + (sx & 7) / 2;
                int index = (gMapMenuCursorTiles[at] >> ((sx & 1) * 4)) & 15;
                uint16_t c = gMapMenuCursorPalette[index];
                unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
                if (index)
                    Pixel(sHandX + ox + px, sHandY + oy + py, 0xFF000000u | ((r << 3 | r >> 2) << 16) |
                          ((g << 3 | g >> 2) << 8) | (b << 3 | b >> 2));
            }
    }
    sHandY = -1;
}

/* A run of pixels where no text lies yet: Fill looks through the queued letters for the ones it covers. */
static void Line(int x, int y, int w, uint32_t c) {
    for (; w > 0; w--)
        Pixel(x++, y, c);
}

/* A field menu command: a pill with pointed ends, blue, or orange under the hand. The cartridge's own colours: the
   edge, the line inside it, then dark at the top to light at the bottom. */
static void Pill(int x, int y, int w, int h, int selected) {
    static const uint32_t body[2][8] = {
        { 0xFF000018u, 0xFF000029u, 0xFF000042u, 0xFF00005Au, 0xFF080073u, 0xFF08008Cu, 0xFF08009Cu, 0xFF0800B5u },
        { 0xFF100000u, 0xFF390000u, 0xFF630000u, 0xFF8C0000u, 0xFFB50800u, 0xFFCE1808u, 0xFFE72918u, 0xFFFF4221u },
    };
    uint32_t edge = selected ? 0xFFFF4A00u : 0xFF0010CEu, inner = selected ? 0xFFFFB500u : 0xFF185ADEu;
    int i;
    for (i = 0; i < h; i++) {
        int cut = SDL_abs(i * 2 - (h - 1)) / 2;
        Line(x + cut, y + i, w - cut * 2, edge);
        if (i == 0 || i == h - 1)
            continue;
        Line(x + cut + 1, y + i, w - cut * 2 - 2, inner);
        if (i > 1 && i < h - 2)
            Line(x + cut + 2, y + i, w - cut * 2 - 4, body[selected != 0][(i - 2) * 8 / SDL_max(1, h - 4)]);
    }
}

/* The game look's list: the cartridge's commands are 16 pixels tall, 19 apart, the capitals in their middle. */
#define ROW_PITCH 19
#define ROW_ABOVE 6   /* from a row's pill to its t (MenuBar) */
#define ROW_INSET 12  /* room for the pointed end */
#define HELP_BAR 15   /* the bar at the bottom, its line included */

/* The letters of a row. The list over the title keeps its own. */
static uint32_t RowInk(int selected, int on) {
    if (!GameLook())
        return on ? MENU_INK : MENU_DIM;
    return selected ? (on ? 0xFFFFFFFFu : 0xFFF0C0A8u) : on ? 0xFF5A94C6u : 0xFF405890u;
}
static uint32_t RowEdge(int selected) {
    return !GameLook() ? MENU_EDGE : selected ? 0xFF732108u : 0xFF31526Bu;
}

/* The screen behind the list: the field menu's bars and, over the top one, the header tab. */
static void GameBackdrop(int width, int height, int titleW) {
    int i;
    Fill(0, 0, width, height, 0xFF000000u);
    Line(0, 7, width, 0xFF0042EFu);
    Line(0, height - HELP_BAR, width, 0xFF0042EFu);
    for (i = 0; i < 7; i++)
        Line(0, i, width, 0xFF08184Au);
    for (i = height - HELP_BAR + 1; i < height; i++)
        Line(0, i, width, 0xFF08184Au);
    for (i = 0; i < 13; i++) {
        int tip = 6 - SDL_abs(i - 6);
        Line(0, i, titleW + tip + 1, 0xFFFFFFFFu);
        if (i > 0 && i < 12)
            Line(0, i, titleW + tip - 1, 0xFF00298Cu);
    }
}

/* One row: t is the top of its square, the bar runs from x to x + w. */
static void MenuBarBase(int x, int t, int w, int selected, int height) {
    if (GameLook()) {
        if (!sInWindow)
            Pill(x, t - ROW_ABOVE, w, 16, selected);
        if (selected) {
            sHandX = x - (sInWindow ? 9 : 17); /* clear of the first letter */
            sHandY = t - 7;
        }
        return;
    }
    if (!selected) {
        Fill(x, t, 10, 10, MENU_GREY);
        Fill(x, t + 8, w, 2, MENU_GREY);
        return;
    }
    Fill(x, t, 11, height, MENU_INK);
    Fill(x + 11, t, 1, height, MENU_SHADE);
    MenuLight(x + 3, t + 3);
    Fill(x, t + height - 2, w, 2, MENU_INK);
    Fill(x + 1, t + height, w, 1, MENU_SHADE);
}

static void MenuBar(int x, int t, int w, int selected) {
    /* The HD lamp is eleven rows: the bar shares the square's base, one clean black edge carried on from it, never
       starting halfway up the light (user 04/11, Atlas 7b8b7f83; as the title's Select sign, #261). GBA keeps 10. */
    MenuBarBase(x, t, w, selected, sHdUiFrame && sFb == sHdUiFrame ? 11 : 10);
}

/* One selected row on its own (the skip prompt, notices, hints): the bar
   under the text on a white plate, as the debug menu shows it. */
/* The GBA's own A/B key around a letter (user 25/10): round, violet grey, lit from the top left, a dark rim and the
   letter light. Centred on cx, cy; 13 pixels across. Other pads' keys come later. */
static int DrawPromptGlyph(int glyph,int x,int y) {
    const unsigned char* tiles=PortControllerGlyphTiles(glyph);
    if(!tiles)return 0;
    for(int yy=0;yy<10;yy++)for(int xx=0;xx<12;xx++) {
        int at=((yy/8)*2+xx/8)*32+(yy%8)*4+(xx%8)/2;
        int color=(tiles[at]>>((xx&1)*4))&15;
        if(color)Pixel(x+xx,y+yy,color==1?0xFFF4F0FCu:MENU_RED_DARK);
    }
    return 1;
}

static void GbaKey(int code, int cx, int cy) {
    const int r = 6;
    int dx, dy;
    int action=code=='A'?PORT_ACT_A:code=='B'?PORT_ACT_B:code=='L'?PORT_ACT_L:code=='R'?PORT_ACT_R:-1;
    char label[32];
    if(action>=0 && PortControllerActionLabel(action,label,sizeof(label))) {
        if(!DrawPromptGlyph(PortControllerActionGlyph(action),cx-6,cy-5))
            DrawText(label,cx-TextWidth(label)/2,cy-5,MENU_RED_DARK,MENU_EDGE);
        return;
    }

    for (dy = -r; dy <= r; dy++)
        for (dx = -r; dx <= r; dx++) {
            int d = dx * dx + dy * dy;
            uint32_t c;
            if (d > r * r + r / 2)
                continue;
            if (d > (r - 1) * (r - 1) + r / 2)
                c = 0xFF2A2338u; /* rim */
            else if (dx + dy <= -5)
                c = 0xFF9A90B6u; /* light from the top left */
            else if (dx + dy >= 5)
                c = 0xFF41385Au; /* its shade */
            else
                c = 0xFF5F5480u;
            Pixel(cx + dx, cy + dy, c);
        }
    /* The letter belongs to this raster key, including with HD menu text.
       Centre its visible face, rather than the font's advance/cell padding. */
    {
        const uint16_t* frame = gMsgLatinFontFrames[code & 255];
        const uint8_t* tiles;
        uint8_t glyph[10][16];
        int left = 16, right = -1, top = 10, bottom = -1, x, y;
        if (!frame || !frame[0]) return;
        tiles = gMsgLatinFontTiles + (frame[3] & 1023) * 32;
        for (dy = 0; dy < 10; dy++)
            for (dx = 0; dx < 16; dx++) {
                int py = dy + 3, t = (py >> 3) * 2 + (dx >> 3);
                uint8_t b = tiles[t * 32 + (py & 7) * 4 + ((dx & 7) >> 1)];
                int v = glyph[dy][dx] = (dx & 1) ? b >> 4 : b & 15;
                if (v == 1) {
                    if (dx < left) left = dx;
                    if (dx > right) right = dx;
                    if (dy < top) top = dy;
                    if (dy > bottom) bottom = dy;
                }
            }
        if (right < left) return;
        x = cx - (left + right) / 2;
        y = cy - (top + bottom) / 2;
        for (dy = 0; dy < 10; dy++)
            for (dx = 0; dx < 16; dx++) {
                int v = glyph[dy][dx];
                if (v) Pixel(x + dx, y + dy, v == 1 ? 0xFFF4F0FCu : 0xFF41385Au);
            }
    }
}

/* ---- the buttons inside the texts (B_OK...) ---------------------------------------------------------------------
   Drawn here, eleven pixels high beside capitals of eight: dark, with a light rim, so they read on the white signs and
   on the blue bars alike. Which symbol: the place of the bound button on the pad (down cross, right circle, left
   square, up triangle), not the letter its driver gives it (port_input.c PortPadPhysicalFace). */
enum { ICON_NONE, ICON_FACE, ICON_CAP, ICON_TRIGGER, ICON_DPAD, ICON_STICK, ICON_KEY, ICON_GBA, ICON_ARROWS };
typedef struct {
    int kind, face, dirs; /* dirs: 1 up, 2 down, 4 left, 8 right */
    char label[24];
} ButtonIcon;
#define ICON_RIM 0xFFA8A8B4u
#define ICON_BODY 0xFF1C1C26u
#define ICON_LIGHT 0xFFF4F4F8u

static void IconLabel(ButtonIcon* k, int kind, const char* label) {
    k->kind = kind;
    SDL_strlcpy(k->label, label, sizeof(k->label));
}

/* the icon of a pad binding (kh_com.ini pad_*) */
static void IconOfBinding(int binding, ButtonIcon* k) {
    static const char* const letters[2][4] = { { "B", "A", "Y", "X" }, { "A", "B", "X", "Y" } }; /* Nintendo, Xbox */
    static const char* const side[3][4] = { { "L1", "R1", "L2", "R2" }, { "L", "R", "ZL", "ZR" }, { "LB", "RB", "LT", "RT" } };
    int family = PortPromptSetting() == 2 ? 1 : PortPromptSetting() == 3 ? 2 : 0;
    if (binding >= 0 && binding < 4) {
        k->kind = ICON_FACE;
        k->face = PortPadPhysicalFace(binding);
        if (family)
            SDL_strlcpy(k->label, letters[family - 1][k->face], sizeof(k->label));
    } else if (binding == SDL_GAMEPAD_BUTTON_BACK) {
        IconLabel(k, ICON_CAP, "SELECT");
    } else if (binding == SDL_GAMEPAD_BUTTON_START) {
        IconLabel(k, ICON_CAP, "START");
    } else if (binding == SDL_GAMEPAD_BUTTON_LEFT_STICK || binding == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
        IconLabel(k, ICON_STICK, binding == SDL_GAMEPAD_BUTTON_LEFT_STICK ? "L" : "R");
    } else if (binding == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER || binding == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
        IconLabel(k, ICON_CAP, side[family][binding == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER]);
    } else if (binding >= SDL_GAMEPAD_BUTTON_DPAD_UP && binding <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
        k->kind = ICON_DPAD;
        k->dirs = 1 << (binding - SDL_GAMEPAD_BUTTON_DPAD_UP);
    } else if (binding >= PORT_PAD_AXIS_BASE && binding < PORT_PAD_AXIS_BASE + 12) {
        int axis = (binding - PORT_PAD_AXIS_BASE) / 2, negative = (binding - PORT_PAD_AXIS_BASE) & 1;
        if (axis >= 4) {
            IconLabel(k, ICON_TRIGGER, side[family][2 + (axis == 5)]);
        } else {
            IconLabel(k, ICON_STICK, axis < 2 ? "L" : "R");
            k->dirs = axis & 1 ? (negative ? 1 : 2) : negative ? 4 : 8;
        }
    } else if (binding >= 0) {
        char number[12];
        SDL_snprintf(number, sizeof(number), "%d", binding >= PORT_PAD_RAW_BUTTON_BASE ? binding - PORT_PAD_RAW_BUTTON_BASE + 1 : binding);
        IconLabel(k, ICON_CAP, number);
    } else {
        IconLabel(k, ICON_CAP, "-");
    }
}

static void IconOf(int code, ButtonIcon* k) {
    static const int actions[] = { PORT_ACT_A, PORT_ACT_B, PORT_ACT_L, PORT_ACT_R };
    int token = code & 31, mode = PortPromptMode(), action = -1; /* 0 keyboard, 1 pad, 2 the touch screen's buttons */
    SDL_memset(k, 0, sizeof(*k));
    if (code & 0x100) {
        IconOfBinding(gPortConfig.pad[SDL_clamp((code >> 16) & 63, 0, PORT_ACT_COUNT - 1)], k);
        return;
    }
    if (token >= 1 && token <= 4)
        action = actions[token - 1];
    else if (token == B_START[0])
        action = PORT_ACT_START;
    else if (token == B_SELECT[0])
        action = PORT_ACT_SELECT;
    if (token == B_UD[0] || token == B_LR[0]) {
        k->kind = mode ? ICON_DPAD : ICON_ARROWS;
        k->dirs = token == B_UD[0] ? 3 : 12;
    } else if (action >= 0) {
        if (mode == 1) {
            IconOfBinding(gPortConfig.pad[action], k);
        } else if (mode == 2) {
            static const char* const names[PORT_ACT_COUNT] = {
                [PORT_ACT_A] = "A", [PORT_ACT_B] = "B", [PORT_ACT_L] = "L", [PORT_ACT_R] = "R",
                [PORT_ACT_START] = "START", [PORT_ACT_SELECT] = "SELECT" };
            IconLabel(k, action == PORT_ACT_A || action == PORT_ACT_B ? ICON_GBA : ICON_CAP, names[action]);
        } else {
            int key = gPortConfig.keys[action][0] ? gPortConfig.keys[action][0] : gPortConfig.keys[action][1];
            k->kind = ICON_KEY;
            UiKeyName(key, Lang(), k->label, sizeof(k->label));
        }
    } else if (mode) {
        IconOfBinding(token == B_L1[0] ? SDL_GAMEPAD_BUTTON_LEFT_SHOULDER : token == B_R1[0] ? SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER
                    : PORT_PAD_AXIS_BASE + 2 * (token == B_L2[0] ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), k);
    } else if (token != B_R2[0]) { /* on a keyboard one key goes round what L2 and R2 do */
        IconLabel(k, ICON_KEY, token == B_L1[0] ? "Q" : token == B_R1[0] ? "E" : sPage == PAGE_SCENES ? "F2" : "Tab");
    }
}

static int IconWidth(int code) {
    ButtonIcon k;
    IconOf(code, &k);
    switch (k.kind) {
        case ICON_FACE: case ICON_DPAD: return 11;
        case ICON_STICK: return k.dirs ? 18 : 11;
        case ICON_CAP: case ICON_TRIGGER: return (int)SDL_strlen(k.label) * 4 + 5;
        case ICON_KEY: return TextWidth(k.label) + 6;
        case ICON_GBA: return 13;
        case ICON_ARROWS: return GlyphWidth(k.dirs == 3 ? 0x0A : 0x0C) + GlyphWidth(k.dirs == 3 ? 0x0B : 0x0D);
        default: return 0;
    }
}

/* Capitals of three by five pixels: rows from the top, an octal digit each. */
static void TinyText(const char* text, int x, int y, uint32_t c) {
    static const uint16_t digits[10] = { 075557, 026227, 071747, 071717, 055711, 074717, 074757, 071111, 075757, 075717 };
    static const uint16_t letters[26] = { 025755, 065656, 034443, 065556, 074647, 074644, 034553, 055755, 072227, 011152,
        055655, 044447, 057755, 065555, 025552, 065644, 025563, 065655, 034216, 072222, 055557, 055522, 055775, 055255,
        055222, 071247 };
    int row, col;
    for (; *text; text++, x += 4) {
        unsigned bits = *text >= '0' && *text <= '9' ? digits[*text - '0'] : *text >= 'A' && *text <= 'Z' ? letters[*text - 'A']
                      : *text == '-' ? 0700u : 0;
        for (row = 0; row < 5; row++)
            for (col = 0; col < 3; col++)
                if (bits >> (14 - row * 3 - col) & 1)
                    Pixel(x + col, y + row, c);
    }
}

/* A small solid arrow, 7 by 4 (up 0, down 1) or 4 by 7 (left 2, right 3). */
static void MiniArrow(int x, int y, int dir, uint32_t c) {
    int i, j;
    for (i = 0; i < 4; i++)
        for (j = 3 - i; j <= 3 + i; j++) {
            int along = dir & 1 ? 3 - i : i;
            Pixel(x + (dir < 2 ? j : along), y + (dir < 2 ? along : j), c);
        }
}

static void IconBox(int x, int y, int w, int h, int trigger) {
    int i;
    for (i = 0; i < h; i++) {
        int in = trigger ? (i == 0 ? 3 : i == 1 || i == h - 1) : i == 0 || i == h - 1;
        Line(x + in, y + i, w - in * 2, ICON_RIM);
        if (i > 0 && i < h - 1)
            Line(x + in + 1, y + i, w - in * 2 - 2, ICON_BODY);
    }
}

static void IconDisc(int x, int y) {
    int dx, dy;
    for (dy = -5; dy <= 5; dy++)
        for (dx = -5; dx <= 5; dx++) {
            int d = dx * dx + dy * dy;
            if (d <= 30)
                Pixel(x + 5 + dx, y + 5 + dy, d >= 20 ? ICON_RIM : ICON_BODY);
        }
}

/* y: where DrawText puts a text's capitals (eight rows). */
static void DrawIcon(int code, int x, int y) {
    static const uint8_t symbols[4][5] = { /* five columns a row, the left one the highest bit */
        { 0x11, 0x0A, 0x04, 0x0A, 0x11 }, { 0x0E, 0x11, 0x11, 0x11, 0x0E },
        { 0x1F, 0x11, 0x11, 0x11, 0x1F }, { 0x04, 0x0A, 0x0A, 0x11, 0x1F } };
    static const uint32_t inks[4] = { 0xFF7CB2F0u, 0xFFF06868u, 0xFFF098D8u, 0xFF58D8A0u };
    ButtonIcon k;
    int row, col, dx, dy, w = IconWidth(code);
    IconOf(code, &k);
    switch (k.kind) {
        case ICON_FACE:
            IconDisc(x, y - 2);
            if (k.label[0]) {
                TinyText(k.label, x + 4, y + 1, ICON_LIGHT);
                break;
            }
            for (row = 0; row < 5; row++)
                for (col = 0; col < 5; col++)
                    if (symbols[k.face & 3][row] >> (4 - col) & 1)
                        Pixel(x + 3 + col, y + 1 + row, inks[k.face & 3]);
            break;
        case ICON_STICK:
            IconDisc(x, y - 2);
            TinyText(k.label, x + 4, y + 1, ICON_LIGHT);
            if (k.dirs)
                MiniArrow(k.dirs < 4 ? x + 11 : x + 13, k.dirs < 4 ? y + 2 : y, k.dirs == 1 ? 0 : k.dirs == 2 ? 1 : k.dirs == 4 ? 2 : 3,
                          ICON_RIM);
            break;
        case ICON_CAP:
            IconBox(x, y - 1, w, 9, 0);
            TinyText(k.label, x + 3, y + 1, ICON_LIGHT);
            break;
        case ICON_TRIGGER:
            IconBox(x, y - 2, w, 11, 1);
            TinyText(k.label, x + 3, y + 2, ICON_LIGHT);
            break;
        case ICON_DPAD:
            for (dy = -5; dy <= 5; dy++)
                for (dx = -5; dx <= 5; dx++) {
                    int ax = SDL_abs(dx), ay = SDL_abs(dy), lit;
                    if (!((ax <= 2 && ay <= 5) || (ay <= 2 && ax <= 5)))
                        continue;
                    lit = ((k.dirs & 1) && dy <= -2) || ((k.dirs & 2) && dy >= 2) || ((k.dirs & 4) && dx <= -2) || ((k.dirs & 8) && dx >= 2);
                    Pixel(x + 5 + dx, y + 3 + dy, !((ax <= 1 && ay <= 4) || (ay <= 1 && ax <= 4)) ? ICON_RIM
                                                  : lit ? 0xFFFFC840u : ICON_BODY); /* the way to press, in the game's yellow */
                }
            break;
        case ICON_KEY:
            IconBox(x, y - 2, w, 12, 0);
            DrawText(k.label, x + 3, y, ICON_LIGHT, 0xFF50505Cu);
            break;
        case ICON_GBA:
            GbaKey(k.label[0], x + 6, y + 3);
            break;
        case ICON_ARROWS:
            DrawGlyph(k.dirs == 3 ? 0x0A : 0x0C, x, y, MENU_RED_DARK, MENU_EDGE);
            DrawGlyph(k.dirs == 3 ? 0x0B : 0x0D, x + GlyphWidth(k.dirs == 3 ? 0x0A : 0x0C), y, MENU_RED_DARK, MENU_EDGE);
            break;
    }
}

/* A text that ends before right, with "..." where it does not fit. */
static void DrawClipped(const char* text, int x, int y, int right, uint32_t ink, uint32_t edge) {
    char line[256];
    size_t n;
    if (TextWidth(text) <= right - x) {
        DrawText(text, x, y, ink, edge);
        return;
    }
    SDL_strlcpy(line, text, sizeof(line) - 4);
    while (*line && TextWidth(line) + TextWidth("...") > right - x) {
        n = SDL_strlen(line) - 1;
        while (n && ((unsigned char)line[n] & 0xC0) == 0x80) n--;
        line[n] = 0;
    }
    SDL_strlcat(line, "...", sizeof(line));
    DrawText(line, x, y, ink, edge);
}

/* The line at the bottom: what each button does. */
static void DrawHelp(const char* text, int x, int width, int height) {
    if (GameLook())
        DrawClipped(text, x, height - 11, width - 20, 0xFFB8D0F0u, 0xFF101848u);
    else
        DrawText(text, x, height - 13, MENU_DIM, MENU_PAPER);
}

/* The width of MenuButton's button or sign, with its space. */
static int MenuKeyWidth(int key) {
    return key == 'A' ? GlyphWidth(UI_ICON | B_OK[0]) + 4 : key ? GlyphWidth(key) + 4 : 0;
}

static void MenuButton(int x, int y, const char* text, int key) {
    int keyW = MenuKeyWidth(key), w = TextWidth(text) + (GameLook() ? 11 : 20) + keyW;

    if (GameLook()) {
        Fill(x - 3, y - 2, w + 6, 14, MENU_FRAME);
        Fill(x - 2, y - 1, w + 4, 12, MENU_PAPER);
        x -= 9; /* no light before the text */
    } else {
        Shade(x - 3, y - 2, w + 6, 14, MENU_PAPER, 224);
        MenuBar(x, y, w, 1);
    }
    if (key == 'A')
        DrawText(B_OK, x + 15, y, MENU_INK, MENU_EDGE);
    else if (key)
        DrawGlyph(key, x + 15, y, MENU_RED_DARK, MENU_EDGE);
    DrawText(text, x + 16 + keyW, y, MENU_INK, MENU_EDGE);
}

/* Match the title's PULSA START sign: uppercase text, eight native pixels
   after the eleven-pixel indicator, six pixels in from the edge; its plate
   and line carry on to the picture's right edge, as that sign's bar does. */
static void DrawTitleHint(int l) {
    const char* text = sTitleHint[l];
    int w = TextWidth(text) + 23;
    int x = gPortScreen.originX + GBA_SCREEN_W - 6 - w;
    int y = gPortScreen.originY + 6;
    const int toEdge = SDL_max(gPortScreen.width - x, w);
    Shade(x - 3, y - 2, toEdge + 3, 14, MENU_PAPER, 224);
    /* The HD lamp is eleven rows high. Share its bottom row with the
       underline, as Press Start does; move the ink with that baseline so
       its existing one-row clearance stays intact. GBA keeps its geometry. */
    MenuBarBase(x, y, toEdge, 1, PortHdWordsOn() ? 11 : 10);
    DrawText(text, x + 19, y - (PortHdWordsOn() ? 0 : 1), MENU_INK, MENU_EDGE);
}

/* Between the title's credits and PRESS START, over neither, with that sign's light and line. */
static void DrawSaveSign(void) {
    int w = SDL_min(TextWidth(sSaveSign) + 23, GBA_SCREEN_W - 12);
    int x = gPortScreen.originX + 6, y = gPortScreen.originY + GBA_SCREEN_H - 29;
    Shade(x - 3, y - 2, w + 6, 14, 0xFFFFFFFFu, 224);
    MenuBarBase(x, y, w, 1, PortHdWordsOn() ? 11 : 10);
    DrawText(sSaveSign, x + 19, y - (PortHdWordsOn() ? 0 : 1), MENU_INK, MENU_EDGE);
}

/* A value without its explanation in brackets, for the narrow list. */
static void ShortValue(int item, char* out, size_t size) {
    char* paren;

    ValueText(item, out, size);
    if (item == ITEM_ZOOM) return; /* Reference annotations are meaningful. */
    paren = SDL_strstr(out, " (");
    if (paren != NULL && paren != out)
        *paren = 0;
}

/* ---- the new game window: a few steps, as modern games ask on first start - */

static const char* const sWizAsk[7][LANG_COUNT] = {
    { "Which version do you want to play?", "Quelle version veux-tu jouer ?", "Welche Version möchtest du spielen?",
      "Quale versione vuoi giocare?", "¿Qué versión quieres jugar?", "どのバージョンで遊びますか？" },
    { "Difficulty", "Difficulté", "Schwierigkeit", "Difficoltà", "Dificultad", "難しさ" },
    { "Before you start", "Avant de commencer", "Bevor es losgeht", "Prima di iniziare", "Antes de empezar",
      "はじめる前に" },
    { "How do you want to play?", "Comment veux-tu jouer ?", "Wie möchtest du spielen?", "Come vuoi giocare?",
      "¿Cómo quieres jugar?", "どの見た目で遊びますか？" },
    { "Which GBA?", "Quel GBA ?", "Welcher GBA?", "Quale GBA?", "¿Qué GBA?", "どちらのGBA？" },
    { "New content ready!", "Nouveau contenu prêt !", "Neue Inhalte bereit!", "Nuovi contenuti pronti!",
      "¡Contenido nuevo listo!", "新しいコンテンツの準備ができました！" },
    { "Full screen or a window?", "Plein écran ou fenêtre ?", "Vollbild oder Fenster?", "Schermo intero o finestra?",
      "¿Pantalla completa o ventana?", "フルスクリーンかウィンドウか？" },
};
static const char* const sScreenRows[2][LANG_COUNT] = {
    { "Full screen", "Plein écran", "Vollbild", "Schermo intero", "Pantalla completa", "フルスクリーン" },
    { "Window", "Fenêtre", "Fenster", "Finestra", "Ventana", "ウィンドウ" } };
static const char* const sScreenDesc[2][LANG_COUNT] = {
    { "The whole screen, at the desktop's resolution.", "Tout l'écran, à la résolution du bureau.",
      "Der ganze Bildschirm, in der Desktop-Auflösung.", "Tutto lo schermo, alla risoluzione del desktop.",
      "Toda la pantalla, a la resolución del escritorio.", "画面ぜんたい（デスクトップの解像度）。" },
    { "A window you can move and resize.", "Une fenêtre que tu peux déplacer et redimensionner.",
      "Ein Fenster, das du verschieben und vergrößern kannst.", "Una finestra da spostare e ridimensionare.",
      "Una ventana que puedes mover y cambiar de tamaño.", "うごかせておおきさもかえられるウィンドウ。" } };
/* the graphics mode, asked once on the first start (PortUiOpenModeChoice); Options and the launcher change it later */
#include "port/jiminy_footer.inc"

static const char* const sModeDescHd[LANG_COUNT] = {
    "Re:Chain of Memories' cards, logo, faces, music and movies (imported by the launcher from your Kingdom Hearts HD "
    "1.5+2.5), HD text and every improvement.",
    "Cartes, logo, portraits, musique et vidéos de Re:Chain of Memories (importés par le lanceur depuis ton Kingdom "
    "Hearts HD 1.5+2.5), texte HD et toutes les améliorations.",
    "Karten, Logo, Porträts, Musik und Videos aus Re:Chain of Memories (vom Launcher aus deinem Kingdom Hearts HD "
    "1.5+2.5 importiert), HD-Text und alle Verbesserungen.",
    "Carte, logo, ritratti, musica e video di Re:Chain of Memories (importati dal launcher dal tuo Kingdom Hearts HD "
    "1.5+2.5), testo HD e tutti i miglioramenti.",
    "Cartas, logo, retratos, música y videos de Re:Chain of Memories (los importa el launcher desde tu Kingdom Hearts "
    "HD 1.5+2.5), texto HD y todas las mejoras.",
    "Re:Chain of Memoriesのカード・ロゴ・顔・音楽・ムービー（ランチャーがKingdom Hearts HD 1.5+2.5から取り込み）、"
    "HDテキストとすべての改善。",
};

static const char* const sModeDescGba[LANG_COUNT] = {
    "The cartridge's graphics. Then choose enhanced or classic.",
    "Les graphismes de la cartouche. Puis choisis amélioré ou classique.",
    "Die Grafik des Moduls. Danach verbessert oder klassisch wählen.",
    "La grafica della cartuccia. Poi scegli migliorato o classico.",
    "Los gráficos del cartucho. Después eliges mejorado o clásico.",
    "カートリッジのグラフィック。次に強化かクラシックを選びます。",
};
static const char* const sModeDescEnhanced[LANG_COUNT] = {
    "ReKHCoM's wide view and improvements, with the HD extras off.",
    "La vue large et les améliorations de ReKHCoM, sans les extras HD.",
    "ReKHCoMs Breitbild und Verbesserungen, ohne die HD-Extras.",
    "La vista larga e i miglioramenti di ReKHCoM, senza gli extra HD.",
    "La vista amplia y las mejoras de ReKHCoM, con los extras HD apagados.",
    "ReKHCoMのワイド表示と改善（HDの追加要素はオフ）。",
};
static const char* const sModeDescClassic[LANG_COUNT] = {
    "As on the console: the 240x160 picture at a whole scale with a decorative border, every improvement off. "
    "Almost an emulator, but native.",
    "Comme sur la console : l'image 240x160 à une échelle entière avec une bordure décorative, toutes les "
    "améliorations désactivées. Presque un émulateur, mais natif.",
    "Wie auf der Konsole: das 240x160-Bild in ganzzahliger Größe mit einem Zierrahmen, alle Verbesserungen aus. "
    "Fast ein Emulator, aber nativ.",
    "Come sulla console: l'immagine 240x160 a scala intera con una cornice decorativa, tutti i miglioramenti "
    "disattivati. Quasi un emulatore, ma nativo.",
    "Como en la consola: la imagen de 240x160 a escala entera con un borde decorativo y todas las mejoras apagadas. "
    "Casi un emulador, pero nativo.",
    "本体と同じ：240x160の画面をせいすう倍で表示し、まわりにかざりのわく。改善はすべてオフ。ほぼエミュレーター、でもネイティブ。",
};
static const char* const sWizWide[LANG_COUNT] = { "Wide view", "Vue large", "Breitbild", "Vista larga",
                                                  "Vista amplia", "ワイド表示" };
static const char* const sWizWideDesc[LANG_COUNT] = {
    "More of the world at the sides, as ReKHCoM shows it. Off: the GBA's 240x160 picture.",
    "Plus du monde sur les côtés, comme ReKHCoM le montre. Désactivé : l'image 240x160 du GBA.",
    "Mehr von der Welt an den Seiten, wie ReKHCoM sie zeigt. Aus: das 240x160-Bild des GBA.",
    "Più mondo ai lati, come lo mostra ReKHCoM. Disattivata: l'immagine 240x160 del GBA.",
    "Más mundo a los lados, como lo muestra ReKHCoM. Apagada: la imagen de 240x160 del GBA.",
    "ReKHCoMのように左右に世界を広く表示。オフ：GBAの240x160の画面。",
};
static const char* const sModeLater[LANG_COUNT] = {
    "You can change it later in Options or the launcher.", "Modifiable plus tard dans les Options ou le lanceur.",
    "Später in den Optionen oder im Launcher änderbar.", "Puoi cambiarlo poi nelle Opzioni o nel launcher.",
    "Puedes cambiarlo luego en Opciones o en el launcher.", "あとでオプションやランチャーで変更できます。",
};
/* under the version choice (user 24/10): it is only about gameplay */
static const char* const sVersionNote[LANG_COUNT] = {
    "This choice only changes gameplay. Both versions get every improvement: QoL, undub, HD scenes and the rest.",
    "Ce choix ne change que le gameplay. Les deux versions ont toutes les améliorations : confort, undub, scènes HD, etc.",
    "Diese Wahl ändert nur das Gameplay. Beide Versionen haben alle Verbesserungen: Komfort, Undub, HD-Szenen usw.",
    "Questa scelta cambia solo il gameplay. Entrambe le versioni hanno tutti i miglioramenti: comodità, undub, scene HD e altro.",
    "Esta elección solo cambia la jugabilidad. Ambas versiones tienen todas las mejoras: QoL, undub, escenas HD y demás.",
    "この選択で変わるのはゲームプレイだけです。どちらでもQoL・オリジナル音声・HDシーンなど全ての改良を使えます。",
};
static const char* const sWizConfirm[LANG_COUNT] = { "Confirm", "Confirmer", "Bestätigen", "Conferma", "Confirmar",
    "決定" };
static const char* const sWizHelp[LANG_COUNT] = {
    B_UD " Select   " B_OK " Accept   " B_NO " Back",
    B_UD " Choisir   " B_OK " Valider   " B_NO " Retour",
    B_UD " Wählen   " B_OK " OK   " B_NO " Zurück",
    B_UD " Scegli   " B_OK " Conferma   " B_NO " Indietro",
    B_UD " Elegir   " B_OK " Aceptar   " B_NO " Volver",
    B_UD " 選択   " B_OK " 決定   " B_NO " 戻る",
};

/* The first question has nothing before it: no way back. */
static const char* const sWizHelpFirst[LANG_COUNT] = {
    B_UD " Select   " B_OK " Accept",
    B_UD " Choisir   " B_OK " Valider",
    B_UD " Wählen   " B_OK " OK",
    B_UD " Scegli   " B_OK " Conferma",
    B_UD " Elegir   " B_OK " Aceptar",
    B_UD " 選択   " B_OK " 決定",
};

/* the options step: HD text, the one-button controls, then the HD mod's music, movies, scenes and HUD, then Start.
   The HD mod's rows are always there so the player knows they exist; greyed and off until the launcher imports
   them (24/10). */
enum { WOPT_WIDE, WOPT_HDTEXT, WOPT_QOL, WOPT_HDMUSIC, WOPT_HDMOVIES, WOPT_HDSCENES, WOPT_HDHUD, WOPT_START };
static int WizOptions(int* kinds) {
    int n = 0;
    /* GBA classic starts with everything off: a new game still offers the wide view */
    if (gPortConfig.graphicsMode == PORT_MODE_GBA_CLASSIC)
        kinds[n++] = WOPT_WIDE;
    kinds[n++] = WOPT_HDTEXT;
    kinds[n++] = WOPT_QOL;
    kinds[n++] = WOPT_HDMUSIC;
    kinds[n++] = WOPT_HDMOVIES;
    kinds[n++] = WOPT_HDSCENES;
    kinds[n++] = WOPT_HDHUD;
    kinds[n++] = WOPT_START;
    return n;
}

/* 0: a row of the HD mod whose files are not imported, it cannot be turned on */
static int WizOptionAvailable(int kind) {
    switch (kind) {
        case WOPT_HDMUSIC: return PortAssetPresent(PORT_ASSET_HD_MUSIC);
        case WOPT_HDMOVIES: return PortAssetPresent(PORT_ASSET_HD_MOVIES);
        case WOPT_HDSCENES: return PortAssetPresent(PORT_ASSET_HD_SCENES);
        case WOPT_HDHUD: return PortAssetPresent(PORT_ASSET_HD_CARDS) || PortHdHudPackPresent();
        default: return 1;
    }
}

/* The window after something new arrived (the HD mod's parts, the Japanese ROM of the undub): its name in the title,
   what it does, and the choice; several at once get a switch each, any combination (24/10). */
static const char* const sAssetTitle[PORT_ASSET_COUNT][LANG_COUNT] = {
    { "HD HUD loaded!", "ATH HD chargé !", "HD-HUD geladen!", "HUD HD caricato!", "¡HUD HD cargado!",
      "HD HUDを読みこみました！" },
    { "HD music loaded!", "Musique HD chargée !", "HD-Musik geladen!", "Musica HD caricata!", "¡Música HD cargada!",
      "HDミュージックを読みこみました！" },
    { "HD movies loaded!", "Vidéos HD chargées !", "HD-Videos geladen!", "Video HD caricati!", "¡Videos HD cargados!",
      "HDイントロを読みこみました！" },
    { "HD scenes loaded!", "Scènes HD chargées !", "HD-Szenen geladen!", "Scene HD caricate!", "¡Escenas HD cargadas!",
      "HDシーンを読みこみました！" },
    { "HD subtitles loaded!", "Sous-titres HD chargés !", "HD-Untertitel geladen!", "Sottotitoli HD caricati!",
      "¡Subtítulos HD cargados!", "HDじまくを読みこみました！" },
    { "Undub loaded!", "Undub chargé !", "Undub geladen!", "Undub caricato!", "¡Undub cargado!",
      "Undubを読みこみました！" },
};
static const char* const sAssetsTitleMany[LANG_COUNT] = { /* %d: how many */
    "%d new extras loaded!", "%d nouveautés chargées !", "%d neue Extras geladen!", "%d novità caricate!",
    "¡%d mejoras nuevas cargadas!", "新しい追加要素を%dつ読みこみました！",
};
static const char* const sAssetName[PORT_ASSET_COUNT][LANG_COUNT] = {
    { "HD HUD", "ATH HD", "HD-HUD", "HUD HD", "HUD HD", "HD HUD" },
    { "HD music", "Musique HD", "HD-Musik", "Musica HD", "Música HD", "HDミュージック" },
    { "HD movies", "Vidéos HD", "HD-Videos", "Video HD", "Videos HD", "HDムービー" },
    { "HD scenes", "Scènes HD", "HD-Szenen", "Scene HD", "Escenas HD", "HDシーン" },
    { "HD subtitles", "Sous-titres HD", "HD-Untertitel", "Sottotitoli HD", "Subtítulos HD", "HDじまく" },
    { "Japanese voices (Undub)", "Voix japonaises (Undub)", "Japanische Stimmen (Undub)", "Voci giapponesi (Undub)",
      "Voces japonesas (Undub)", "日本語ボイス (Undub)" },
};
static const char* const sAssetDesc[PORT_ASSET_COUNT][LANG_COUNT] = {
    { "Re:Chain of Memories' cards, faces, battle words and title logo, in HD.",
      "Les cartes, visages, mots de combat et le logo du titre de Re:Chain of Memories, en HD.",
      "Karten, Gesichter, Kampfwörter und Titellogo von Re:Chain of Memories, in HD.",
      "Carte, volti, parole di battaglia e logo del titolo di Re:Chain of Memories, in HD.",
      "Las cartas, caras, palabras de combate y el logo del título de Re:Chain of Memories, en HD.",
      "Re:チェイン オブ メモリーズのカード、顔、バトルの文字、タイトルロゴをHDで。" },
    { "Re:Chain of Memories' soundtrack in place of the cartridge's music.",
      "La bande-son de Re:Chain of Memories à la place de la musique de la cartouche.",
      "Der Soundtrack von Re:Chain of Memories statt der Musik des Moduls.",
      "La colonna sonora di Re:Chain of Memories al posto della musica della cartuccia.",
      "La banda sonora de Re:Chain of Memories en lugar de la música del cartucho.",
      "カートリッジの音楽の代わりにRe:チェイン オブ メモリーズのサウンドトラック。" },
    { "Replaces supported GBA movies with HD versions. Credits use the GBA version.",
      "Remplace les vidéos GBA compatibles par leurs versions HD. Le générique reste celui de la GBA.",
      "Ersetzt unterstützte GBA-Videos durch HD-Versionen. Der Abspann bleibt in der GBA-Fassung.",
      "Sostituisce i filmati GBA compatibili con le versioni HD. I titoli di coda restano quelli GBA.",
      "Reemplaza los vídeos compatibles de GBA por sus versiones HD. Los créditos conservan la versión de GBA.",
      "対応するGBAのムービーをHDムービーに置き換えます。スタッフロールはGBAのままです。" },
    { "The story scenes as Re:Chain of Memories' HD movies, where one matches.",
      "Les scènes de l'histoire en vidéos HD de Re:Chain of Memories, quand il y en a une.",
      "Die Story-Szenen als HD-Videos von Re:Chain of Memories, wo es eins gibt.",
      "Le scene della storia come video HD di Re:Chain of Memories, dove ce n'è uno.",
      "Las escenas de la historia con los videos HD de Re:Chain of Memories, donde hay uno.",
      "ストーリーの場面を、対応するRe:チェイン オブ メモリーズのHDムービーで。" },
    { "Subtitles in your language for the HD movies and scenes.",
      "Des sous-titres dans ta langue pour les vidéos et scènes HD.",
      "Untertitel in deiner Sprache für die HD-Videos und -Szenen.",
      "Sottotitoli nella tua lingua per i video e le scene HD.",
      "Subtítulos en tu idioma para los videos y escenas HD.",
      "HDムービーと場面に、あなたの言語のじまく。" },
    { "The original Japanese voices, with the text in your language. From the next start of the game.",
      "Les voix japonaises d'origine, avec le texte dans ta langue. Au prochain lancement du jeu.",
      "Die originalen japanischen Stimmen, mit Text in deiner Sprache. Ab dem nächsten Spielstart.",
      "Le voci giapponesi originali, con il testo nella tua lingua. Dal prossimo avvio del gioco.",
      "Las voces japonesas originales, con el texto en tu idioma. Desde el próximo inicio del juego.",
      "オリジナルの日本語ボイスに、あなたの言語の文字。次にゲームを起動したときから。" },
};
static const char* const sAssetsWellDone[2][LANG_COUNT] = { /* one, several */
    { "Well done, it's ready!", "Bravo, c'est prêt !", "Gut gemacht, alles bereit!", "Ben fatto, è pronto!",
      "¡Bien hecho, ya está listo!", "おつかれさまでした、準備完了です！" },
    { "Well done, all ready! The ones set to On turn on now.",
      "Bravo, tout est prêt ! Ceux sur Activé s'activent maintenant.",
      "Gut gemacht, alles bereit! Die auf An gestellten werden jetzt eingeschaltet.",
      "Ben fatto, è tutto pronto! Si attivano quelli impostati su Sì.",
      "¡Bien hecho, ya está todo listo! Se activan los que dejes en Sí.",
      "おつかれさまでした、準備完了です！オンにしたものが今オンになります。" },
};
static const char* const sAssetsRows[3][LANG_COUNT] = {
    { "Turn it on now", "L'activer maintenant", "Jetzt einschalten", "Attivalo ora", "Activar ahora",
      "今すぐオンにする" },
    { "Not now", "Pas maintenant", "Jetzt nicht", "Non ora", "Ahora no", "今はしない" },
    { "Confirm", "Confirmer", "Bestätigen", "Conferma", "Confirmar", "決定" },
};
static const char* const sAssetsOffDesc[2][LANG_COUNT] = { /* one, several */
    { "It stays off; turn it on whenever you like in Options.",
      "Ça reste désactivé ; active-le quand tu veux dans les Options.",
      "Bleibt aus; jederzeit in den Optionen einschaltbar.",
      "Resta spento; attivalo quando vuoi nelle Opzioni.",
      "Queda apagado; actívalo cuando quieras en Opciones.",
      "オフのままです。オプションでいつでもオンにできます。" },
    { "They all stay off; turn them on whenever you like in Options.",
      "Tout reste désactivé ; active-les quand tu veux dans les Options.",
      "Alles bleibt aus; jederzeit in den Optionen einschaltbar.",
      "Restano tutti spenti; attivali quando vuoi nelle Opzioni.",
      "Quedan todos apagados; actívalos cuando quieras en Opciones.",
      "すべてオフのままです。オプションでいつでもオンにできます。" },
};

static int AssetCount(int mask) {
    int n = 0;
    for (; mask; mask >>= 1)
        n += mask & 1;
    return n;
}

/* the i-th new asset (several: one row each, then Confirm and Not now) */
static int AssetAt(int row) {
    int i;
    for (i = 0; i < PORT_ASSET_COUNT; i++)
        if (sNewAssets >> i & 1 && row-- == 0)
            return i;
    return -1;
}

/* the new assets' window answered: the chosen ones on, never asked again for any of them */
static void AssetsChosen(int mask) {
    if (mask) {
        if (mask >> PORT_ASSET_HD_CARDS & 1 && !PortHdHudPackPresent()) /* a handheld's pack: only its own option */
            gPortConfig.hdCards = gPortConfig.hdTitle = 1;
        if (mask >> PORT_ASSET_HD_MUSIC & 1)
            gPortConfig.hdMusic = 1;
        if (mask >> PORT_ASSET_HD_MOVIES & 1)
            gPortConfig.hdMovies = 1;
        if (mask >> PORT_ASSET_HD_SCENES & 1)
            gPortConfig.hdScenes = 1;
        if (mask >> PORT_ASSET_HD_SUBS & 1)
            gPortConfig.hdSubtitles = 1;
        if (mask >> PORT_ASSET_UNDUB & 1)
            gPortConfig.undub = 1; /* the Japanese voices from the next start, as in Options */
        PortConfigSave();
        PortVideoApplyConfig();
    }
    sNewAssets = 0;
    Close();
}

static int WizRows(void) {
    int kinds[9];
    if (sWizStep == WIZ_ASSETS && AssetCount(sNewAssets) > 1)
        return AssetCount(sNewAssets) + 2;
    return sWizStep == WIZ_VERSION || sWizStep >= WIZ_MODE ? 2 : sWizStep == WIZ_DIFFICULTY ? 3 : WizOptions(kinds);
}

/* the first start: the graphics mode's presets, then the game goes on */
static void ModeChosen(int mode) {
    PortApplyGraphicsMode(mode);
    PortConfigSave();
    PortVideoApplyConfig();
#if (defined(_WIN32) || defined(PORT_LINUX)) && !defined(PORT_GBA_RELOC) /* native window-mode wizard */
    if (!PortFixedFullscreen()) {
        sWizStep = WIZ_SCREEN;
        sWizCursor = gPortConfig.fullscreen ? 0 : 1;
        return;
    }
#endif
    Close();
}

static void WizFinish(void) {
    PortRecomSetActive(sNgRecom);
    Close();
    sCloseSound = 0; /* the new game begins: not a return from a menu */
}

/* key: 0 up, 1 down, 2 left/right (toggle), 3 A, 4 B */
static void WizKey(int key) {
    extern void PortMenuSoundClick(void);
    extern void PortMenuSoundDecide(int confirm);
    int rows = WizRows();
    if (sWizStep == WIZ_OPTIONS && (key == 2 || key == 3)) { /* a row not installed: no click, nothing changes */
        int kinds[9];
        if (WizOptions(kinds) > sWizCursor && !WizOptionAvailable(kinds[sWizCursor]))
            return;
    }
    /* the menus' own sounds, as in the options: the cursor's click, a toggle's click, A and B (23/10) */
    if (key == 0 || key == 1 || (key == 2 && (sWizStep == WIZ_OPTIONS || sWizStep == WIZ_ASSETS)))
        PortMenuSoundClick();
    else if (key == 3 || (key == 4 && (sWizStep == WIZ_MODE_GBA || sWizStep == WIZ_OPTIONS || sWizStep == WIZ_DIFFICULTY ||
                                         sWizStep == WIZ_ASSETS)))
        PortMenuSoundDecide(key == 3);
    switch (key) {
        case 0: sWizCursor = (sWizCursor + rows - 1) % rows; return;
        case 1: sWizCursor = (sWizCursor + 1) % rows; return;
        case 4:
            if (sWizStep == WIZ_ASSETS) { /* not now */
                AssetsChosen(0);
                return;
            }
            if (sWizStep == WIZ_MODE_GBA && !sModeNoHd) {
                sWizStep = WIZ_MODE;
                sWizCursor = 1;
            }
            if (sWizStep == WIZ_OPTIONS) {
                sWizStep = sNgRecom ? WIZ_DIFFICULTY : WIZ_VERSION;
                sWizCursor = sNgRecom ? (gPortConfig.ps2Difficulty == 1 ? 0 : gPortConfig.ps2Difficulty == 0 ? 1 : 2) : 0;
            } else if (sWizStep == WIZ_DIFFICULTY) {
                sWizStep = WIZ_VERSION;
                sWizCursor = 1;
            }
            return;
        default:
            break;
    }
    if (sWizStep == WIZ_MODE && key == 3) {
        if (sWizCursor == 0) {
            ModeChosen(PORT_MODE_HD);
        } else {
            sWizStep = WIZ_MODE_GBA;
            sWizCursor = 0;
        }
        return;
    }
    if (sWizStep == WIZ_MODE_GBA && key == 3) {
        ModeChosen(sWizCursor == 0 ? PORT_MODE_GBA_ENHANCED : PORT_MODE_GBA_CLASSIC);
        return;
    }
    if (sWizStep == WIZ_SCREEN) {
        if (key == 3) {
            gPortConfig.fullscreen = sWizCursor == 0;
            PortConfigSave();
            PortVideoApplyConfig();
            Close();
        }
        return;
    }
    if (sWizStep == WIZ_ASSETS) {
        int asset = AssetCount(sNewAssets) > 1 ? AssetAt(sWizCursor) : -1;
        if (asset >= 0) /* a switch: left/right or A */
            sAssetPick ^= 1 << asset;
        else if (key == 3 && AssetCount(sNewAssets) > 1) /* Confirm, then Not now */
            AssetsChosen(sWizCursor == rows - 2 ? sAssetPick : 0);
        else if (key == 3)
            AssetsChosen(sWizCursor == 0 ? sNewAssets : 0);
        return;
    }
    if (sWizStep == WIZ_VERSION && key == 3) {
        sNgRecom = sWizCursor == 1;
        /* choosing Re:CoM here is what turns the Re:CoM rules on; the options below stay the start's presets */
        if (sNgRecom)
            gPortConfig.ps2Mode = 1;
        sWizStep = sNgRecom ? WIZ_DIFFICULTY : WIZ_OPTIONS;
        sWizCursor = sNgRecom ? 1 : 0; /* Standard first */
    } else if (sWizStep == WIZ_DIFFICULTY && key == 3) {
        static const int pick[3] = { 1, 0, 2 }; /* rows: Beginner, Standard, Proud */
        gPortConfig.ps2Difficulty = pick[sWizCursor];
        sWizStep = WIZ_OPTIONS;
        sWizCursor = 0;
    } else if (sWizStep == WIZ_OPTIONS) {
        int kinds[9], toggle = key == 2 || key == 3;
        WizOptions(kinds);
        if (!WizOptionAvailable(kinds[sWizCursor]))
            toggle = 0; /* not imported: greyed, stays off */
        switch (kinds[sWizCursor]) {
            case WOPT_WIDE:
                if (toggle) {
                    gPortConfig.viewMode = gPortConfig.viewMode == PORT_VIEW_ORIGINAL ? PORT_VIEW_AUTO : PORT_VIEW_ORIGINAL;
                    PortVideoApplyConfig();
                }
                break;
            case WOPT_HDTEXT:
                if (toggle) {
                    gPortConfig.hdText = !gPortConfig.hdText;
                    PortVideoApplyConfig();
                }
                break;
            case WOPT_QOL:
                if (toggle)
                    PortSetQolButtons(!PortQolButtons());
                break;
            case WOPT_HDMUSIC:
                if (toggle)
                    gPortConfig.hdMusic = !gPortConfig.hdMusic;
                break;
            case WOPT_HDMOVIES:
                if (toggle)
                    gPortConfig.hdMovies = !gPortConfig.hdMovies;
                break;
            case WOPT_HDSCENES:
                if (toggle)
                    gPortConfig.hdScenes = !gPortConfig.hdScenes;
                break;
            case WOPT_HDHUD:
                if (toggle && PortHdHudPackPresent())
                    gPortConfig.hdHudPack = !gPortConfig.hdHudPack;
                else if (toggle)
                    gPortConfig.hdTitle = gPortConfig.hdCards = !gPortConfig.hdCards;
                break;
            default:
                if (key == 3)
                    WizFinish();
                break;
        }
    }
}

/* A three-byte UTF-8 character (Japanese): a line may break before and after it, it has no spaces. */
static int WideChar(const char* s) {
    return ((unsigned char)*s & 0xF0) == 0xE0;
}

/* Japanese punctuation that never starts a line (、。）」): kept at the end of the line before. */
static int ClosingMark(const char* s) {
    return !SDL_strncmp(s, "\xE3\x80\x81", 3) || !SDL_strncmp(s, "\xE3\x80\x82", 3) ||
           !SDL_strncmp(s, "\xEF\xBC\x89", 3) || !SDL_strncmp(s, "\xE3\x80\x8D", 3);
}

/* The end of the next unit that is not broken: a word, or one Japanese character with its closing marks. */
static const char* WrapUnit(const char* q) {
    if (WideChar(q)) {
        q += 3;
        while (WideChar(q) && ClosingMark(q)) q += 3;
        return q;
    }
    while (*q && *q != ' ' && !WideChar(q)) q++;
    return q;
}

/* Text wrapped to maxW; returns the lines drawn (draw = 0: only measures). */
static int DrawWrapped(const char* text, int x, int y, int maxW, uint32_t color, int draw) {
    char line[200];
    const char* p = text;
    int lines = 0;
    while (*p) {
        const char* best = NULL;
        const char* q = p;
        int n;
        while (1) {
            const char* e = WrapUnit(q);
            n = (int)(e - p);
            if (n < (int)sizeof(line)) {
                SDL_memcpy(line, p, (size_t)n);
                line[n] = 0;
            }
            if (n >= (int)sizeof(line) || TextWidth(line) > maxW) {
                if (best == NULL) {
                    /* A word wider than the whole box still has to fit.
                       Split only at UTF-8 boundaries, retaining every byte. */
                    const char* part = p;
                    while (part < e) {
                        const char* next = part + 1;
                        while (((unsigned char)*next & 0xC0) == 0x80) next++;
                        n = (int)(next - p);
                        if (n >= (int)sizeof(line)) break;
                        SDL_memcpy(line, p, (size_t)n); line[n] = 0;
                        if (TextWidth(line) > maxW && best != NULL) break;
                        best = next;
                        part = next;
                    }
                }
                break;
            }
            best = e;
            if (!*e) break;
            q = *e == ' ' ? e + 1 : e;
        }
        if (best == NULL) best = p + SDL_strlen(p);
        n = SDL_min((int)(best - p), (int)sizeof(line) - 1);
        SDL_memcpy(line, p, (size_t)n);
        line[n] = 0;
        if (draw) DrawText(line, x, y + lines * 11, color, MENU_EDGE);
        lines++;
        p = *best == ' ' ? best + 1 : best;
    }
    return lines;
}

static void DrawWizard(int l, int width, int height) {
    const char* labels[9];
    const char* subs[9];
    const char* values[9] = { NULL };
    int dim[9] = { 0 };
    const char* missingLine[9] = { 0 }; /* red under a row's description: why it is off */
    int rows = WizRows(), i, panelW = SDL_min(width - 24, 250), x0, y0, h, y, textW, later, compact;
    static const int order[3] = { 1, 0, 2 };

    const char* ask = sWizAsk[sWizStep][l];
    static char askBuf[120];
    if (sWizStep == WIZ_ASSETS) {
        static char on[600];
        int n = AssetCount(sNewAssets), one = AssetAt(0);
        if (n == 1) {
            ask = sAssetTitle[one][l];
            SDL_snprintf(on, sizeof(on), "%s %s", sAssetsWellDone[0][l], sAssetDesc[one][l]);
            labels[0] = sAssetsRows[0][l]; subs[0] = on;
            labels[1] = sAssetsRows[1][l]; subs[1] = sAssetsOffDesc[0][l];
        } else {
            SDL_snprintf(askBuf, sizeof(askBuf), sAssetsTitleMany[l], n);
            ask = askBuf;
            for (i = 0; i < n && i < 6; i++) {
                labels[i] = sAssetName[AssetAt(i)][l]; subs[i] = sAssetDesc[AssetAt(i)][l];
                values[i] = sOnOff[sAssetPick >> AssetAt(i) & 1][l];
            }
            labels[i] = sAssetsRows[2][l]; subs[i] = sAssetsWellDone[1][l];
            labels[i + 1] = sAssetsRows[1][l]; subs[i + 1] = sAssetsOffDesc[1][l];
        }
    } else if (sWizStep == WIZ_MODE) {
        static char hd[600];
        int imported = ItemVisible(ITEM_HD_CARDS);
        SDL_snprintf(hd, sizeof(hd), "%s", sModeDescHd[l]);
        if (!imported) missingLine[0] = sModeDescHdMissing[l];
        labels[0] = sModeNames[PORT_MODE_HD][l]; subs[0] = hd;
        static const char* const gbaMode[LANG_COUNT] = { "GBA mode", "Mode GBA", "GBA-Modus", "Modalità GBA",
                                                         "Modo GBA", "GBAモード" };
        labels[1] = gbaMode[l]; subs[1] = sModeDescGba[l];
    } else if (sWizStep == WIZ_SCREEN) {
        labels[0] = sScreenRows[0][l]; subs[0] = sScreenDesc[0][l];
        labels[1] = sScreenRows[1][l]; subs[1] = sScreenDesc[1][l];
    } else if (sWizStep == WIZ_MODE_GBA) {
        labels[0] = sModeNames[PORT_MODE_GBA_ENHANCED][l]; subs[0] = sModeDescEnhanced[l];
        labels[1] = sModeNames[PORT_MODE_GBA_CLASSIC][l]; subs[1] = sModeDescClassic[l];
    } else if (sWizStep == WIZ_VERSION) {
        labels[0] = sVersions[0][l]; subs[0] = sNgDescOriginal[l];
        labels[1] = sVersions[1][l]; subs[1] = sNgDescRecom[l];
    } else if (sWizStep == WIZ_DIFFICULTY) {
        for (i = 0; i < 3; i++) {
            labels[i] = sDifficulty[order[i]][l];
            subs[i] = sNgDescDifficulty[order[i]][l];
        }
    } else {
        int kinds[9], n = WizOptions(kinds);
        for (i = 0; i < n; i++) {
            switch (kinds[i]) {
                case WOPT_WIDE:
                    labels[i] = sWizWide[l]; subs[i] = sWizWideDesc[l];
                    values[i] = sOnOff[gPortConfig.viewMode != PORT_VIEW_ORIGINAL][l];
                    break;
                case WOPT_HDTEXT:
                    labels[i] = sLabels[ITEM_NG_HDTEXT][l]; subs[i] = sNgDescHd[l];
                    values[i] = sOnOff[gPortConfig.hdText != 0][l];
                    break;
                case WOPT_QOL:
                    labels[i] = sLabels[ITEM_NG_QOL][l]; subs[i] = sNgDescQol[l];
                    values[i] = sOnOff[PortQolButtons() != 0][l];
                    break;
                case WOPT_HDMUSIC:
                    labels[i] = sLabels[ITEM_HD_MUSIC][l]; subs[i] = sNgDescHdMusic[l];
                    values[i] = sOnOff[gPortConfig.hdMusic != 0][l];
                    break;
                case WOPT_HDMOVIES:
                    labels[i] = sLabels[ITEM_HD_MOVIES][l]; subs[i] = sNgDescHdMovies[l];
                    values[i] = sOnOff[gPortConfig.hdMovies != 0][l];
                    break;
                case WOPT_HDSCENES:
                    labels[i] = sLabels[ITEM_HD_SCENES][l]; subs[i] = sNgDescHdScenes[l];
                    values[i] = sOnOff[gPortConfig.hdScenes != 0][l];
                    break;
                case WOPT_HDHUD:
                    labels[i] = sLabels[ITEM_HD_CARDS][l]; subs[i] = sNgDescHdHud[l];
                    values[i] = sOnOff[(PortHdHudPackPresent() ? gPortConfig.hdHudPack : gPortConfig.hdCards) != 0][l];
                    break;
                default:
                    labels[i] = sWizConfirm[l]; subs[i] = sNgDescStart[l];
                    break;
            }
            if (!WizOptionAvailable(kinds[i])) { /* greyed and off, with how to get it */
                dim[i] = 1;
                values[i] = sOnOff[0][l];
                missingLine[i] = sModeDescHdMissing[l];
            }
        }
    }
    textW = panelW - 30;
    /* measure, then a white window in the middle of a darkened screen; on the GBA's 160 lines (Original view) a
       window too tall shows only the chosen row's description */
    later = sWizStep >= WIZ_MODE ? DrawWrapped(sModeLater[l], 0, 0, panelW - 16, 0, 0) * 11 + 2
          : sWizStep == WIZ_VERSION ? DrawWrapped(sVersionNote[l], 0, 0, panelW - 16, 0, 0) * 11 + 2 : 0;
    for (compact = 0; compact < 2; compact++) {
        h = 22;
        for (i = 0; i < rows; i++)
            h += 14 + (compact && i != sWizCursor ? 0 : DrawWrapped(subs[i], 0, 0, textW, 0, 0) * 11 + 4 +
                                                         (missingLine[i] ? DrawWrapped(missingLine[i], 0, 0, textW, 0, 0) * 11 : 0));
        h += 14 + later;
        if (h <= height - 4)
            break;
    }
    compact = compact > 0;
    x0 = (width - panelW) / 2;
    y0 = SDL_max(2, (height - h) / 2);
    {
        /* on the wide view's row the picture shows behind the window, so the change is seen */
        int kinds[9];
        /* what the screen will look like, behind the window: 1 the wide view (HD mode, GBA enhanced, the wide view's
           row), 2 the GBA's own 240x160 screen in the middle (GBA classic) */
        int preview = sWizStep == WIZ_OPTIONS && WizOptions(kinds) > sWizCursor && kinds[sWizCursor] == WOPT_WIDE ? 1
                    : sWizStep == WIZ_MODE ? 1 : sWizStep == WIZ_MODE_GBA ? 1 + sWizCursor : 0;
        if (preview) {
            /* a night sky fills the whole screen at any shape (user 24/10), so the width shows; on GBA classic it is the
               decorative border, dimmed, around the GBA's screen where the game puts it: the hole at (72, 28) of the
               384x216 border (port_main.c), the border as large as the screen lets it */
            int yy, xx, sx = 0, sy = 0, sw = width, sh = height, dim = preview == 2;
            if (dim) {
                int bw = SDL_min(width, height * 384 / 216), bh = bw * 216 / 384;
                sw = bw * GBA_SCREEN_W / 384; sh = bh * GBA_SCREEN_H / 216;
                sx = (width - bw) / 2 + bw * 72 / 384; sy = (height - bh) / 2 + bh * 28 / 216;
            }
            for (yy = 0; yy < height; yy++) {
                int t = yy * 255 / SDL_max(1, height - 1), in = yy >= sy && yy < sy + sh;
                uint32_t c = 0xFF000000u | (uint32_t)(16 + t * 32 / 255) << 16 | (uint32_t)(16 + t * 16 / 255) << 8 |
                             (uint32_t)(56 + t * 40 / 255);
                uint32_t d = 0xFF000000u | (c >> 1 & 0x7F7F7Fu); /* the border: the same sky at half light */
                if (!dim) { Fill(0, yy, width, 1, c); continue; }
                Fill(0, yy, width, 1, d);
                if (in) Fill(sx, yy, sw, 1, c);
            }
            /* stars on a fixed grid of 24-pixel cells, one at a hashed place in each: the same density at any size */
            for (yy = 0; yy < height; yy += 24)
                for (xx = 0; xx < width; xx += 24) {
                    uint32_t hsh = (uint32_t)(xx * 73856093u ^ yy * 19349663u);
                    int px = xx + (int)(hsh % 24), py = yy + (int)(hsh / 24 % 24);
                    int in = px >= sx && px < sx + sw && py >= sy && py < sy + sh;
                    if (hsh % 3 || px >= width || py >= height) continue; /* a third of the cells */
                    Pixel(px, py, !dim || in ? 0xFFC0C8F0u : 0xFF606478u);
                }
            if (dim) { /* the frame around the GBA's screen */
                Fill(sx - 2, sy - 2, sw + 4, 2, MENU_GREY); Fill(sx - 2, sy + sh, sw + 4, 2, MENU_GREY);
                Fill(sx - 2, sy, 2, sh, MENU_GREY); Fill(sx + sw, sy, 2, sh, MENU_GREY);
            }
        } else {
            Fill(0, 0, width, height, 0xFF000000u);
        }
    }
    Fill(x0 - 2, y0 - 2, panelW + 4, h + 4, MENU_FRAME);
    Fill(x0, y0, panelW, h, MENU_PAPER);
    sInWindow = 1;
    DrawText(ask, x0 + 8, y0 + 4, MENU_RED_DARK, MENU_EDGE);
    Fill(x0 + 8, y0 + 17, panelW - 16, 1, MENU_GREY);
    y = y0 + 22;
    for (i = 0; i < rows; i++) {
        int sel = i == sWizCursor;
        MenuBar(x0 + 8, y + 2, panelW - 16, sel);
        DrawText(labels[i], x0 + 24, y, dim[i] ? MENU_DIM : MENU_INK, MENU_EDGE);
        if (values[i]) {
            int vx = x0 + panelW - 12 - TextWidth(values[i]);
            if (sel && !dim[i]) {
                vx -= 8;
                DrawText("\xE2\x86\x90", vx - 10, y, MENU_RED_DARK, MENU_EDGE);
                DrawText("\xE2\x86\x92", vx + TextWidth(values[i]) + 2, y, MENU_RED_DARK, MENU_EDGE);
            }
            DrawText(values[i], vx, y, dim[i] ? MENU_DIM : MENU_INK, MENU_EDGE);
        }
        y += 14;
        if (!compact || sel) {
            y += DrawWrapped(subs[i], x0 + 24, y, textW, sel && !dim[i] ? MENU_INK : MENU_DIM, 1) * 11 + 4;
            if (missingLine[i])
                y += DrawWrapped(missingLine[i], x0 + 24, y - 4, textW, MENU_RED_DARK, 1) * 11;
        }
    }
    if (sWizStep >= WIZ_MODE || sWizStep == WIZ_VERSION)
        DrawWrapped(sWizStep == WIZ_VERSION ? sVersionNote[l] : sModeLater[l], x0 + 8, y0 + h - 14 - later, panelW - 16,
                    MENU_DIM, 1);
    DrawText(sWizStep == WIZ_VERSION || sWizStep == WIZ_MODE || sWizStep == WIZ_ASSETS ? sWizHelpFirst[l] : sWizHelp[l],
             x0 + 8, y0 + h - 12,
             MENU_DIM, MENU_PAPER);
    sInWindow = 0;
    HandDraw();
}

#include "port_control_diagram.inc"

/* Cheats > Debug mode > GBA map logic: while it is the current row a note
   over the picture explains the ReKHCoM change it turns off, with a diagram
   of each: the wide view, the GBA's 240x160 screen dashed inside it, and a
   field Heartless in the margin (kept by ReKHCoM, gone with the GBA logic). */
static const char* const sGbaMapNote[LANG_COUNT] = {
    "ReKHCoM keeps field Heartless active while the wide view shows them. Yes: the GBA logic is back and they vanish once past the original 240x160 screen, so in the wide view they pop out of sight. No (Improved): same GBA logic and distance, but they fade out instead of popping. No: the wide view decides.",
    "ReKHCoM garde les Heartless du terrain actifs tant que la vue large les montre. Oui : la logique GBA revient et ils disparaissent hors de l'écran 240x160 d'origine, d'un coup dans la vue large. Non (Amélioré) : même logique et même distance GBA, mais ils s'estompent au lieu de disparaître d'un coup. Non : la vue large décide.",
    "ReKHCoM lässt Herzlose auf dem Feld aktiv, solange die Breitbild-Ansicht sie zeigt. Ja: die GBA-Logik kehrt zurück und sie verschwinden außerhalb des 240x160-Bildschirms, in der Breitbild-Ansicht schlagartig. Nein (Verbessert): gleiche GBA-Logik und Entfernung, aber sie blenden aus statt zu verschwinden. Nein: die Breitbild-Ansicht entscheidet.",
    "ReKHCoM mantiene attivi gli Heartless sul campo finché la vista larga li mostra. Sì: torna la logica GBA e spariscono fuori dallo schermo 240x160 originale, di colpo nella vista larga. No (Migliorato): stessa logica e distanza GBA, ma svaniscono in dissolvenza invece di sparire di colpo. No: decide la vista larga.",
    "ReKHCoM mantiene activos a los sincorazón del campo mientras la vista ancha los muestra. Sí: vuelve la lógica del GBA y desaparecen al salir de la pantalla original de 240x160, de golpe en la vista ancha. No (Mejorado): misma lógica y distancia del GBA, pero se desvanecen en vez de desaparecer de golpe. No: decide la vista ancha.",
    "ReKHCoMでは ワイド表示に見える間 フィールドのハートレスが 動き続けます。 はい: GBAのロジックに戻り 元の240x160画面の外で 突然消えます。 いいえ(改良): GBAと同じ ロジックで 同じ場所で 消えますが 突然ではなく フェードアウトします。 いいえ: ワイド表示で決まります。",
};
static const char* const sGbaMapNoteCaption[3][LANG_COUNT] = {
    { "ReKHCoM", "ReKHCoM", "ReKHCoM", "ReKHCoM", "ReKHCoM", "ReKHCoM" },
    { "GBA", "GBA", "GBA", "GBA", "GBA", "GBA" },
    { "Fade", "Fondu", "Blende", "Sfuma", "Fundido", "フェード" },
};

/* A field Heartless, 5x7 drawn at 2x: black, two yellow eyes; only a faint
   outline once it popped. */
static void NoteHeartless(int x, int y, int gone) {
    static const char* const rows[7] = { " # # ", "#####", "#o#o#", "#####", " ### ", "## ##", "#   #" };
    int r, c;
    for (r = 0; r < 7; r++)
        for (c = 0; c < 5; c++) {
            char k = rows[r][c];
            if (k == ' ')
                continue;
            if (gone == 1)
                Shade(x + c * 2, y + r * 2, 2, 2, MENU_PAPER, 120);
            else if (gone == 2) {
                Fill(x + c * 2, y + r * 2, 2, 2, k == 'o' ? 0xFFF8D020u : 0xFF181018u);
                Shade(x + c * 2, y + r * 2, 2, 2, 0xFFC8A078u, 150);
            } else
                Fill(x + c * 2, y + r * 2, 2, 2, k == 'o' ? 0xFFF8D020u : 0xFF181018u);
        }
}

static void NoteDiagram(int x, int y, int w, int h, int gba, int l) { /* gba: 0 wide, 1 pop, 2 fade */
    int gw = w * 240 / 320, gh = h * 160 / 180, gx = x + (w - gw) / 2, gy = y + (h - gh) / 2, i;
    int hx = gx + gw + (x + w - gx - gw - 10) / 2, hy = gy + gh / 2 - 7;
    Fill(x - 1, y - 1, w + 2, h + 2, MENU_GREY);
    Fill(x, y, w, h, 0xFF987050u);      /* the wide view's margins */
    Fill(gx, gy, gw, gh, 0xFFC8A078u);  /* the GBA's own picture */
    for (i = 0; i < gw; i += 4) {       /* its edge, dashed red */
        Fill(gx + i, gy, 2, 1, MENU_RED);
        Fill(gx + i, gy + gh - 1, 2, 1, MENU_RED);
    }
    for (i = 0; i < gh; i += 4) {
        Fill(gx, gy + i, 1, 2, MENU_RED);
        Fill(gx + gw - 1, gy + i, 1, 2, MENU_RED);
    }
    Fill(gx + gw / 2 - 3, gy + gh / 2 - 6, 6, 12, 0xFFC82818u); /* Sora */
    NoteHeartless(hx, hy, gba);
    if (gba == 1) { /* the pop: a small burst where it was */
        Fill(hx + 4, hy - 3, 2, 2, MENU_PAPER);
        Fill(hx - 3, hy + 6, 2, 2, MENU_PAPER);
        Fill(hx + 11, hy + 6, 2, 2, MENU_PAPER);
        Fill(hx + 4, hy + 15, 2, 2, MENU_PAPER);
    }
    DrawText(sGbaMapNoteCaption[gba][l], x + (w - TextWidth(sGbaMapNoteCaption[gba][l])) / 2, y + h + 2,
             MENU_INK, MENU_EDGE);
}

static void DrawGbaMapNote(int l, int width, int height, int left) {
    int panelW = SDL_min(190, width - left - 6), x0, y0, h, textW, dw, dh, lines, i;
    if (panelW < 120 || TextWidth(sLabels[ITEM_CHEAT_GBA_MAP][l]) > panelW - 16)
        return; /* no room beside the list: the label says enough */
    for (i = 0; i < 3; i++)
        if (TextWidth(sGbaMapNoteCaption[i][l]) > (panelW - 28) / 3 + 4)
            return;
    x0 = width - panelW - 6;
    textW = panelW - 16;
    lines = DrawWrapped(sGbaMapNote[l], 0, 0, textW, 0, 0);
    dw = (panelW - 28) / 3;
    dh = dw * 9 / 16;
    h = 22 + lines * 11 + 8 + dh + 16;
    y0 = SDL_max(MENU_TOP, (height - h) / 2 - 6);
    Fill(x0 - 2, y0 - 2, panelW + 4, h + 4, MENU_GREY);
    Fill(x0, y0, panelW, h, MENU_PAPER);
    DrawText(sLabels[ITEM_CHEAT_GBA_MAP][l], x0 + 8, y0 + 4, MENU_RED_DARK, MENU_EDGE);
    Fill(x0 + 8, y0 + 17, panelW - 16, 1, MENU_GREY);
    DrawWrapped(sGbaMapNote[l], x0 + 8, y0 + 21, textW, MENU_INK, 1);
    NoteDiagram(x0 + 8, y0 + 22 + lines * 11 + 8, dw, dh, 0, l);
    NoteDiagram(x0 + 8 + dw + 6, y0 + 22 + lines * 11 + 8, dw, dh, 1, l);
    NoteDiagram(x0 + 8 + (dw + 6) * 2, y0 + 22 + lines * 11 + 8, dw, dh, 2, l);
}
/* Beside "Force Nintendo layout": what it changes (issue #23). */
static const char* const sNintendoNote[LANG_COUNT] = {
    "Nintendo pads (Switch Pro, Joy-Con, 8BitDo in Switch mode) have A and B, X and Y the other way round from Xbox "
    "pads. ReKHCoM detects them; turn this on if yours is taken for an Xbox pad (e.g. through Steam or Lutris). On: "
    "the button labelled A is the game's A, B is B, X is X and Y is Y. Your bindings above stay as they are.",
    "Les manettes Nintendo (Switch Pro, Joy-Con, 8BitDo en mode Switch) ont A et B, X et Y inversés par rapport à "
    "Xbox. ReKHCoM les détecte ; activez ceci si la vôtre est prise pour une manette Xbox (via Steam ou Lutris). "
    "Activé : le bouton marqué A est le A du jeu, B est B, X est X et Y est Y. Vos assignations ne changent pas.",
    "Nintendo-Controller (Switch Pro, Joy-Con, 8BitDo im Switch-Modus) haben A und B, X und Y umgekehrt zu Xbox. "
    "ReKHCoM erkennt sie; schalte dies ein, wenn deiner als Xbox-Controller gilt (z. B. über Steam oder Lutris). "
    "An: die Taste mit A ist das A des Spiels, B ist B, X ist X und Y ist Y. Deine Belegung bleibt gleich.",
    "I controller Nintendo (Switch Pro, Joy-Con, 8BitDo in modalità Switch) hanno A e B, X e Y invertiti rispetto "
    "a Xbox. ReKHCoM li riconosce; attivalo se il tuo viene preso per un controller Xbox (es. con Steam o Lutris). "
    "Attivo: il tasto con la A è la A del gioco, B è B, X è X e Y è Y. Le tue assegnazioni restano uguali.",
    "Los mandos de Nintendo (Switch Pro, Joy-Con, 8BitDo en modo Switch) tienen A y B, X e Y al revés que los de "
    "Xbox. ReKHCoM los detecta; actívalo si el tuyo se toma por un mando de Xbox (por ejemplo con Steam o Lutris). "
    "Activado: el botón rotulado A es la A del juego, B es B, X es X e Y es Y. Tus asignaciones no cambian.",
    "ニンテンドーのコントローラー（Switch Pro、ジョイコン、Switchモードの8BitDo）は Xboxとくらべて AとB、XとYが逆です。 "
    "ReKHCoMは自動で判別します。 Xboxのパッドと判定される場合（SteamやLutrisを通してなど）はオンに。 "
    "オン: Aと書かれたボタンがゲームのA、BはB、XはX、YはYになります。 わりあては変わりません。",
};

static void DrawNintendoNote(int l, int width, int height, int left) {
    int panelW = SDL_min(190, width - left - 6), x0, y0, h, textW, lines;
    if (panelW < 120 || TextWidth(sLabels[ITEM_PAD_LAYOUT][l]) > panelW - 16)
        return;
    x0 = width - panelW - 6;
    textW = panelW - 16;
    lines = DrawWrapped(sNintendoNote[l], 0, 0, textW, 0, 0);
    h = 22 + lines * 11 + 6;
    y0 = SDL_max(MENU_TOP, (height - h) / 2 - 6);
    Fill(x0 - 2, y0 - 2, panelW + 4, h + 4, MENU_GREY);
    Fill(x0, y0, panelW, h, MENU_PAPER);
    DrawText(sLabels[ITEM_PAD_LAYOUT][l], x0 + 8, y0 + 4, MENU_RED_DARK, MENU_EDGE);
    Fill(x0 + 8, y0 + 17, panelW - 16, 1, MENU_GREY);
    DrawWrapped(sNintendoNote[l], x0 + 8, y0 + 21, textW, MENU_INK, 1);
}
#include "port_achievement_menu.inc"
#include "port_scene_gallery_menu.inc"

/* ---- the online lobby ---------------------------------------------------------------------------------------- */
int PortLobbyBackend(void);
int PortLobbyReady(void);
void PortLobbyRefresh(void);
void PortLobbyFrame(void);
int PortLobbyRoomCount(void);
const char* PortLobbyRoomName(int i);
int PortLobbyRoomRegion(int i);
int PortLobbyRoomLevel(int i);
int PortLobbyMyLevel(void);
int PortLobbyRegion(void);
const char* PortLobbyPlayerName(void);
void PortLobbyCreate(const char* room);
void PortLobbyJoin(int i);
void PortLobbyCable(void);
void PortLobbyCancel(void);

/* the buttons under the list */
enum { LBTN_CREATE, LBTN_FILTER, LBTN_REFRESH, LBTN_CABLE, LBTN_COUNT };
static const char* const sLobbyTitle[LANG_COUNT] = { "Online rooms", "Salles en ligne", "Online-Räume",
                                                     "Stanze online", "Salas en línea", "オンラインルーム" };
static const char* const sLobbyColumns[4][LANG_COUNT] = {
    { "Room", "Salle", "Raum", "Stanza", "Sala", "ルーム" },
    { "Level", "Niveau", "Stufe", "Livello", "Nivel", "レベル" },
    { "Region", "Région", "Region", "Regione", "Región", "地いき" },
    { "Players", "Joueurs", "Spieler", "Giocatori", "Jugadores", "人数" },
};
static const char* const sLobbyButtons[LBTN_COUNT][LANG_COUNT] = {
    { "Create room", "Créer", "Erstellen", "Crea stanza", "Crear sala", "ルーム作成" },
    { "Filter", "Filtre", "Filter", "Filtro", "Filtro", "フィルター" },
    { "Refresh", "Actualiser", "Aktualisieren", "Aggiorna", "Actualizar", "更新" },
    { "Cable", "Câble", "Kabel", "Cavo", "Cable", "ケーブル" },
};
static const char* const sLobbyFilterNames[2][LANG_COUNT] = {
    { "all regions", "toutes régions", "alle Regionen", "tutte le regioni", "todas las regiones", "すべての地いき" },
    { "my region", "ma région", "meine Region", "la mia regione", "mi región", "自分の地いき" },
};
static const char* const sLobbyShowing[LANG_COUNT] = { "%d of %d rooms, %s", "%d sur %d salles, %s",
                                                       "%d von %d Räumen, %s", "%d di %d stanze, %s",
                                                       "%d de %d salas, %s", "%d / %d ルーム、%s" };
static const char* const sLobbyLevelShort[LANG_COUNT] = { "Lv", "Niv", "St", "Liv", "Nv", "Lv" };
static const char* const sLobbyRoom[LANG_COUNT] = { "%s's room", "Salle de %s", "Raum von %s", "Stanza di %s",
                                                    "Sala de %s", "%sのルーム" };
static const char* const sLobbyLogin[LANG_COUNT] = {
    "Open Steam and sign in to play online.", "Ouvrez Steam et connectez-vous pour jouer en ligne.",
    "Öffne Steam und melde dich an, um online zu spielen.", "Apri Steam e accedi per giocare online.",
    "Abre Steam e inicia sesión para jugar en línea.", "Steamを起動してログインしてください。" };
static const char* const sLobbyNoServer[LANG_COUNT] = {
    "The room server does not answer.", "Le serveur de salles ne répond pas.", "Der Raumserver antwortet nicht.",
    "Il server delle stanze non risponde.", "El servidor de salas no responde.", "サーバーからおうとうがありません。" };
static const char* const sLobbyAsking[LANG_COUNT] = { "Looking for rooms...", "Recherche de salles...",
                                                      "Suche nach Räumen...", "Ricerca di stanze...",
                                                      "Buscando salas...", "ルームをさがしています..." };
static const char* const sLobbyEmpty[LANG_COUNT] = {
    "No public rooms right now: open one.", "Aucune salle publique : ouvrez-en une.",
    "Gerade keine öffentlichen Räume: öffne einen.", "Nessuna stanza pubblica: aprine una.",
    "No hay salas públicas ahora: abre una.", "ルームがありません。作成してください。" };
static const char* const sLobbyHelp[LANG_COUNT] = {
    B_UD " Rooms   " B_LR " Buttons   " B_OK " Enter   " B_NO " Title",
    B_UD " Salles   " B_LR " Boutons   " B_OK " Entrer   " B_NO " Titre",
    B_UD " Räume   " B_LR " Tasten   " B_OK " Betreten   " B_NO " Titel",
    B_UD " Stanze   " B_LR " Pulsanti   " B_OK " Entra   " B_NO " Titolo",
    B_UD " Salas   " B_LR " Botones   " B_OK " Entrar   " B_NO " Título",
    B_UD " ルーム   " B_LR " ボタン   " B_OK " 入る   " B_NO " タイトル",
};
static const char* const sLobbyNameTitle[LANG_COUNT] = { "Room name", "Nom de la salle", "Name des Raums",
                                                         "Nome della stanza", "Nombre de la sala", "ルーム名" };
static const char* const sLobbyNameNote[LANG_COUNT] = {
    "Type a name, or confirm this one.", "Écrivez un nom ou validez celui-ci.",
    "Gib einen Namen ein oder bestätige diesen.", "Scrivi un nome o conferma questo.",
    "Escribe un nombre o confirma este.", "名前を入力するか、このまま決定。" };
static const char* const sLobbyNameHelp[LANG_COUNT] = {
    B_OK " Open the room   " B_NO " Back",
    B_OK " Ouvrir   " B_NO " Retour",
    B_OK " Öffnen   " B_NO " Zurück",
    B_OK " Apri   " B_NO " Indietro",
    B_OK " Abrir la sala   " B_NO " Volver",
    B_OK " ルームを開く   " B_NO " 戻る",
};

/* "Open a room" asks its name: "<player>'s room" offered (Confirm takes it), the keyboard writes another. 24 bytes
   of UTF-8, as the room servers list it; letters the menu font draws (Latin-1). */
#define LOBBY_NAME_MAX 20 /* and "~<level>" after it, 24 in all */
static char sLobbyName[LOBBY_NAME_MAX + 1];
static int sLobbyNameOffered; /* still the offered name: the first letter typed replaces it */

static void LobbyNameEnd(void) {
    SDL_Window* window = SDL_GetKeyboardFocus();
    if (sLobbyNaming && window)
        SDL_StopTextInput(window);
    sLobbyNaming = 0;
}

static void LobbyNameAppend(const char* text) {
    while (*text) {
        const char* at = text;
        int c = NextChar(&text), n = (int)(text - at), len;
        if (c < 0x20 || c == 0x7F || (c >= 0x80 && c < 0xA0) || c > 0xFF)
            continue;
        if (sLobbyNameOffered) {
            sLobbyName[0] = 0;
            sLobbyNameOffered = 0;
        }
        len = (int)SDL_strlen(sLobbyName);
        if (len + n > LOBBY_NAME_MAX)
            break;
        SDL_memcpy(sLobbyName + len, at, (size_t)n);
        sLobbyName[len + n] = 0;
    }
}

static void LobbyNameBackspace(void) {
    int len = (int)SDL_strlen(sLobbyName);
    if (sLobbyNameOffered) {
        sLobbyName[0] = 0;
        sLobbyNameOffered = 0;
        return;
    }
    while (len > 0 && ((unsigned char)sLobbyName[len - 1] & 0xC0) == 0x80) /* a letter's continuation bytes */
        len--;
    if (len > 0)
        len--;
    sLobbyName[len] = 0;
}

static void LobbyNameStart(int l) {
    char room[64];
    SDL_Window* window = SDL_GetKeyboardFocus();
    const char* p;
    SDL_snprintf(room, sizeof(room), sLobbyRoom[l], PortLobbyPlayerName());
    sLobbyName[0] = 0;
    sLobbyNameOffered = 0;
    LobbyNameAppend(room); /* cut to whole letters */
    for (p = sLobbyName; *p == ' '; p++) {}
    if (!*p)
        SDL_strlcpy(sLobbyName, "ReKHCoM", sizeof(sLobbyName));
    sLobbyNameOffered = 1;
    sLobbyNaming = 1;
    if (window)
        SDL_StartTextInput(window); /* phones and the Deck show their keyboard */
}

/* The lobby's browser: the rooms in a table (name, the host's level, region, players), the buttons under it.
   The focus is a room or a button; until the player moves it, it follows the list (the first room, or Create). */
#define LOBBY_VISIBLE 8
static int sLobbyFilter; /* 1: only this cartridge's region */

/* the rooms shown, in the filter's order: indices into the lobby's list */
static int LobbyShown(int* shown) {
    int n = 0, i, count = PortLobbyReady() > 0 ? PortLobbyRoomCount() : 0;
    for (i = 0; i < count && n < 20; i++)
        if (!sLobbyFilter || PortLobbyRoomRegion(i) == PortLobbyRegion())
            shown[n++] = i;
    return n;
}

static void LobbyFocus(int n) {
    if (!sLobbyMoved) {
        sLobbyOnBar = n == 0;
        if (n > 0)
            sLobbyCursor = 0;
    }
    if (!n)
        sLobbyOnBar = 1;
    sLobbyCursor = SDL_clamp(sLobbyCursor, 0, SDL_max(n - 1, 0));
    if (sLobbyCursor < sLobbyScroll)
        sLobbyScroll = sLobbyCursor;
    if (sLobbyCursor >= sLobbyScroll + LOBBY_VISIBLE)
        sLobbyScroll = sLobbyCursor - LOBBY_VISIBLE + 1;
    sLobbyScroll = SDL_clamp(sLobbyScroll, 0, SDL_max(n - LOBBY_VISIBLE, 0));
}

/* keys: 0 up, 1 down, 3 confirm, 4 back, 5 left, 6 right */
static void LobbyKey(int key) {
    int shown[20], n = LobbyShown(shown);
    if (sLobbyNaming) {
        const char* p = sLobbyName;
        while (*p == ' ')
            p++;
        if (key == 4) {
            LobbyNameEnd();
        } else if (key == 3 && *p) {
            LobbyNameEnd();
            PortLobbyCreate(sLobbyName);
            static const char* const kOpen[LANG_COUNT] = {
                "Room \"%s\" open: waiting for a rival", "Salle \"%s\" ouverte : en attente d'un rival",
                "Raum \"%s\" offen: Warten auf einen Gegner", "Stanza \"%s\" aperta: in attesa di un rivale",
                "Sala \"%s\" abierta: esperando rival", "ルーム「%s」 相手を待っています" };
            PortUiLinkNotice(kOpen, sLobbyName);
            Close();
        }
        return;
    }
    LobbyFocus(n);
    if (key == 0 || key == 1) {
        sLobbyMoved = 1;
        if (sLobbyOnBar) {
            if (n > 0) { /* up from the buttons: the last room; down: the first */
                sLobbyOnBar = 0;
                sLobbyCursor = key == 0 ? n - 1 : 0;
            }
        } else if (key == 0 && sLobbyCursor == 0) {
            sLobbyOnBar = 1;
        } else if (key == 1 && sLobbyCursor == n - 1) {
            sLobbyOnBar = 1;
        } else {
            sLobbyCursor += key == 0 ? -1 : 1;
        }
        LobbyFocus(n);
        return;
    }
    if (key == 5 || key == 6) {
        sLobbyMoved = 1;
        if (sLobbyOnBar)
            sLobbyButton = (sLobbyButton + (key == 5 ? LBTN_COUNT - 1 : 1)) % LBTN_COUNT;
        sLobbyOnBar = 1;
        return;
    }
    if (key == 4) { /* back to the title */
        PortLobbyCancel();
        Close();
        return;
    }
    if (key != 3)
        return;
    if (!sLobbyOnBar) {
        int room = shown[sLobbyCursor];
        if (PortLobbyRoomRegion(room) == PortLobbyRegion()) {
            PortLobbyJoin(room);
            Close();
        }
        return;
    }
    switch (sLobbyButton) {
        case LBTN_CREATE:
            if (PortLobbyReady() > 0)
                LobbyNameStart(Lang());
            break;
        case LBTN_FILTER:
            sLobbyFilter = !sLobbyFilter;
            sLobbyCursor = sLobbyScroll = 0;
            break;
        case LBTN_REFRESH:
            PortLobbyRefresh();
            break;
        case LBTN_CABLE:
            PortLobbyCable();
            Close();
            break;
    }
}

/* the room's name being written: the field, a caret blinking after it */
static void DrawLobbyName(int l, int width, int height) {
    int panelW = SDL_min(width - 24, 250), x0, y0, h, y, x;
    h = 22 + DrawWrapped(sLobbyNameNote[l], 0, 0, panelW - 16, 0, 0) * 11 + 4 + 18 + 16;
    x0 = (width - panelW) / 2;
    y0 = SDL_max(2, (height - h) / 2);
    Fill(0, 0, width, height, 0xFF000000u);
    Fill(x0 - 2, y0 - 2, panelW + 4, h + 4, MENU_GREY);
    Fill(x0, y0, panelW, h, MENU_PAPER);
    DrawText(sLobbyNameTitle[l], x0 + 8, y0 + 4, MENU_RED_DARK, MENU_EDGE);
    Fill(x0 + 8, y0 + 17, panelW - 16, 1, MENU_GREY);
    y = y0 + 22;
    y += DrawWrapped(sLobbyNameNote[l], x0 + 8, y, panelW - 16, MENU_DIM, 1) * 11 + 4;
    Fill(x0 + 8, y, panelW - 16, 16, MENU_GREY);
    Fill(x0 + 9, y + 1, panelW - 18, 14, sLobbyNameOffered ? 0xFFEDEDEDu : MENU_PAPER);
    x = DrawText(sLobbyName, x0 + 13, y + 2, MENU_INK, MENU_EDGE);
    if ((SDL_GetTicks() / 500) & 1)
        Fill(x + 1, y + 3, 1, 10, MENU_INK);
    DrawText(sLobbyNameHelp[l], x0 + 8, y0 + h - 12, MENU_DIM, MENU_PAPER);
}

static void DrawLobby(int l, int width, int height) {
    static const char* const regions[3] = { "EU", "US", "JP" };
    int shown[20], n, i, panelW = SDL_min(width - 16, 400), x0, y0, h, y, x, ready, count, rowH = 13;
    int colLevel, colRegion, colPlayers, tableTop, tableH = LOBBY_VISIBLE * rowH, barW;
    char status[160], text[96];
    PortLobbyFrame();
    if (sLobbyNaming) {
        DrawLobbyName(l, width, height);
        return;
    }
    n = LobbyShown(shown);
    LobbyFocus(n);
    ready = PortLobbyReady();
    count = PortLobbyRoomCount();
    h = 22 + 12 + 13 + tableH + 6 + 16 + 6 + 12;
    x0 = (width - panelW) / 2;
    y0 = SDL_max(2, (height - h) / 2);
    /* the columns as wide as their header (the values fit under it) */
    colPlayers = x0 + panelW - 12 - TextWidth(sLobbyColumns[3][l]);
    colRegion = colPlayers - 10 - SDL_max(TextWidth(sLobbyColumns[2][l]), TextWidth("EU"));
    colLevel = colRegion - 10 - SDL_max(TextWidth(sLobbyColumns[1][l]), TextWidth("99"));
    Fill(0, 0, width, height, 0xFF000000u);
    Fill(x0 - 2, y0 - 2, panelW + 4, h + 4, MENU_GREY);
    Fill(x0, y0, panelW, h, MENU_PAPER);
    DrawText(sLobbyTitle[l], x0 + 8, y0 + 4, MENU_RED_DARK, MENU_EDGE);
    /* who plays: the name and the loaded file's level, on the title's line */
    if (PortLobbyMyLevel() > 0)
        SDL_snprintf(text, sizeof(text), "%s  %s %d", PortLobbyPlayerName(), sLobbyLevelShort[l], PortLobbyMyLevel());
    else
        SDL_strlcpy(text, PortLobbyPlayerName(), sizeof(text));
    DrawText(text, x0 + panelW - 8 - TextWidth(text), y0 + 4, MENU_DIM, MENU_PAPER);
    Fill(x0 + 8, y0 + 17, panelW - 16, 1, MENU_GREY);
    y = y0 + 21;
    /* the state line: signed out, no server, asking, or what the list holds */
    if (ready == -1)
        SDL_strlcpy(status, sLobbyLogin[l], sizeof(status));
    else if (ready == -2)
        SDL_strlcpy(status, sLobbyNoServer[l], sizeof(status));
    else if (count < 0)
        SDL_strlcpy(status, sLobbyAsking[l], sizeof(status));
    else
        SDL_snprintf(status, sizeof(status), sLobbyShowing[l], n, count, sLobbyFilterNames[sLobbyFilter][l]);
    DrawText(status, x0 + 8, y, ready < 0 ? MENU_RED_DARK : MENU_DIM, MENU_PAPER);
    y += 12;
    /* the table: its header, then the rooms */
    Fill(x0 + 8, y, panelW - 16, 12, MENU_INK);
    DrawText(sLobbyColumns[0][l], x0 + 12, y + 1, MENU_PAPER, MENU_INK);
    DrawText(sLobbyColumns[1][l], colLevel, y + 1, MENU_PAPER, MENU_INK);
    DrawText(sLobbyColumns[2][l], colRegion, y + 1, MENU_PAPER, MENU_INK);
    DrawText(sLobbyColumns[3][l], colPlayers, y + 1, MENU_PAPER, MENU_INK);
    y += 13;
    tableTop = y;
    Fill(x0 + 8, tableTop, panelW - 16, tableH, 0xFFF4F2F2u);
    for (i = 0; i < 4; i++) /* the column rules */
        Fill(i == 0 ? x0 + 8 : (i == 1 ? colLevel : i == 2 ? colRegion : colPlayers) - 4, tableTop, 1, tableH,
             MENU_GREY);
    Fill(x0 + panelW - 9, tableTop, 1, tableH, MENU_GREY);
    Fill(x0 + 8, tableTop + tableH, panelW - 16, 1, MENU_GREY);
    if (ready > 0 && n == 0 && count >= 0)
        DrawText(sLobbyEmpty[l], x0 + (panelW - TextWidth(sLobbyEmpty[l])) / 2, tableTop + tableH / 2 - 6, MENU_DIM,
                 MENU_PAPER);
    for (i = 0; i < LOBBY_VISIBLE && sLobbyScroll + i < n; i++) {
        int index = sLobbyScroll + i, room = shown[index], region = PortLobbyRoomRegion(room);
        int sel = !sLobbyOnBar && index == sLobbyCursor, other = region != PortLobbyRegion();
        uint32_t ink = sel ? MENU_PAPER : other ? MENU_DIM : MENU_INK, shade = sel ? MENU_INK : 0xFFF4F2F2u;
        int ry = tableTop + i * rowH;
        if (sel)
            Fill(x0 + 9, ry, panelW - 18, rowH, MENU_RED_DARK);
        else if (i & 1)
            Fill(x0 + 9, ry, panelW - 18, rowH, 0xFFE9E6E6u);
        if (!sel)
            for (x = 1; x < 4; x++) /* the rules again over the stripe */
                Fill((x == 1 ? colLevel : x == 2 ? colRegion : colPlayers) - 4, ry, 1, rowH, MENU_GREY);
        shade = sel ? MENU_RED_DARK : (i & 1) ? 0xFFE9E6E6u : 0xFFF4F2F2u;
        SDL_strlcpy(text, PortLobbyRoomName(room), sizeof(text));
        DrawText(text, x0 + 12, ry + 1, ink, shade);
        if (PortLobbyRoomLevel(room) > 0) {
            SDL_snprintf(text, sizeof(text), "%d", PortLobbyRoomLevel(room));
            DrawText(text, colLevel, ry + 1, ink, shade);
        }
        /* another region's room is dimmed: it cannot be entered */
        DrawText(region >= 0 && region < 3 ? regions[region] : "?", colRegion, ry + 1, ink, shade);
        DrawText("1/2", colPlayers, ry + 1, ink, shade);
    }
    if (n > LOBBY_VISIBLE) { /* the scroll bar */
        int track = tableH - 2, thumb = SDL_max(6, track * LOBBY_VISIBLE / n);
        int at = (track - thumb) * sLobbyScroll / SDL_max(1, n - LOBBY_VISIBLE);
        Fill(x0 + panelW - 13, tableTop + 1 + at, 3, thumb, MENU_GREY);
    }
    /* the buttons */
    y = tableTop + tableH + 6;
    barW = (panelW - 16 - (LBTN_COUNT - 1) * 4) / LBTN_COUNT;
    for (i = 0; i < LBTN_COUNT; i++) {
        int bx = x0 + 8 + i * (barW + 4), sel = sLobbyOnBar && i == sLobbyButton;
        int off = (i == LBTN_CREATE && ready <= 0);
        const char* label = sLobbyButtons[i][l];
        if (i == LBTN_FILTER) {
            SDL_snprintf(text, sizeof(text), "%s", sLobbyFilter ? sLobbyFilterNames[1][l] : sLobbyButtons[i][l]);
            label = text;
        }
        Fill(bx, y, barW, 16, sel ? MENU_INK : MENU_GREY);
        Fill(bx + 1, y + 1, barW - 2, 14, sel ? MENU_RED_DARK : 0xFFEDEDEDu);
        DrawText(label, bx + (barW - TextWidth(label)) / 2, y + 2, sel ? MENU_PAPER : off ? MENU_DIM : MENU_INK,
                 sel ? MENU_INK : MENU_EDGE);
    }
    DrawText(sLobbyHelp[l], x0 + 8, y0 + h - 12, MENU_DIM, MENU_PAPER);
}

/* ---- the big confirmation over Options: back to the title, or a mode's presets (asked twice) ---- */
static const char* const sConfirmTitleAsk[LANG_COUNT] = {
    "Return to the title screen?", "Retour à l'écran titre ?", "Zurück zum Titelbildschirm?",
    "Tornare alla schermata del titolo?", "¿Volver a la pantalla de título?", "タイトル画面に戻りますか？",
};
static const char* const sConfirmSure[LANG_COUNT] = {
    "Are you sure?", "Tu es sûr ?", "Bist du sicher?", "Sei sicuro?", "¿Seguro?", "本当によいですか？",
};
static const char* const sConfirmTitleWarn[2][LANG_COUNT] = {
    { "Any progress since your last save will be lost.",
      "Tout ce qui n'a pas été sauvegardé depuis ta dernière sauvegarde sera perdu.",
      "Alles, was seit dem letzten Speichern nicht gesichert wurde, geht verloren.",
      "Tutto ciò che non hai salvato dall'ultimo salvataggio andrà perso.",
      "Se perderá todo el progreso desde tu último guardado.",
      "最後にセーブしてからの進行は失われます。" },
    { "Last confirmation: unsaved progress cannot be recovered.",
      "Dernière confirmation : la progression non sauvegardée ne pourra pas être récupérée.",
      "Letzte Bestätigung: nicht gespeicherter Fortschritt lässt sich nicht wiederherstellen.",
      "Ultima conferma: i progressi non salvati non si potranno recuperare.",
      "Última confirmación: el progreso sin guardar no se podrá recuperar.",
      "最終確認：セーブしていない進行はもどせません。" },
};
static const char* const sConfirmTitleRows[2][LANG_COUNT] = {
    { "No, keep playing", "Non, continuer", "Nein, weiterspielen", "No, continua a giocare", "No, seguir jugando",
      "いいえ、つづける" },
    { "Yes, return to the title", "Oui, retour au titre", "Ja, zum Titel", "Sì, torna al titolo", "Sí, volver al título",
      "はい、タイトルへ" },
};
/* Quit the game (user 25/10): no warning unless this session played over an hour since its last save (or since the
   game was loaded, if it has not saved yet); a save loaded and left at once says nothing. */
static Uint64 sSavedAt, sPlayFrom;
void PortUiSaved(void) {
    sSavedAt = SDL_GetTicks();
}
static void QuitTrack(void) { /* once a frame: the moment a game starts from the title */
    static int wasTitle = 1;
    int title = PortDebugModeAvailable();
    if (wasTitle && !title)
        sPlayFrom = SDL_GetTicks();
    if (title)
        sPlayFrom = 0;
    wasTitle = title;
}
static int QuitUnsavedMinutes(void) {
    Uint64 from = SDL_max(sSavedAt, sPlayFrom);
    return sPlayFrom ? (int)((SDL_GetTicks() - from) / 60000) : 0;
}
static const char* const sConfirmQuitLong[LANG_COUNT] = { /* %d h %02d min */
    "You haven't saved for %d h %02d min.", "Pas de sauvegarde depuis %d h %02d min.",
    "Seit %d h %02d min nicht gespeichert.", "Non salvi da %d h %02d min.", "No guardas desde hace %d h %02d min.",
    "%d時間%02d分セーブしていません。" };
static const char* const sRebelAsk[LANG_COUNT] = {
    "Turn rebel mode off?", "Désactiver le mode rebelle ?", "Rebellen-Modus ausschalten?", "Spegnere la modalità ribelle?",
    "¿Apagar el modo rebelde?", "反逆モードをオフにしますか？" };
static const char* const sRebelWarn[LANG_COUNT] = { /* %s: the cheats that go off */
    "Turns off: %s. Official achievements count again from the next start of the game.",
    "Désactive : %s. Les succès officiels comptent de nouveau au prochain démarrage.",
    "Schaltet aus: %s. Offizielle Erfolge zählen ab dem nächsten Start wieder.",
    "Spegne: %s. Gli obiettivi ufficiali tornano a contare dal prossimo avvio.",
    "Se apagan: %s. Los logros oficiales vuelven a contar desde el próximo inicio del juego.",
    "オフにするもの: %s。つぎの起動からこうしきのじっせきがもどります。" };
static const char* const sRebelRows[2][LANG_COUNT] = {
    { "No, keep it", "Non, le garder", "Nein, behalten", "No, tienila", "No, mantenerlo", "いいえ" },
    { "Yes, turn it off", "Oui, le désactiver", "Ja, ausschalten", "Sì, spegnila", "Sí, apagarlo", "はい、オフにする" } };
static const char* const sRebelOffDone[LANG_COUNT] = {
    "Rebel mode off: restart the game for official achievements.", "Mode rebelle désactivé : redémarre le jeu.",
    "Rebellen-Modus aus: Spiel neu starten.", "Modalità ribelle spenta: riavvia il gioco.",
    "Modo rebelde apagado: reinicia el juego para los logros oficiales.", "反逆モードをオフにしました。さいきどうしてください。" };
static const char* const sConfirmQuitAsk[LANG_COUNT] = {
    "Quit the game?", "Quitter le jeu ?", "Spiel beenden?", "Uscire dal gioco?", "¿Salir del juego?", "ゲームを終了しますか？",
};
static const char* const sConfirmQuitWarn[2][LANG_COUNT] = {
    { "The game and the launcher will close. Any progress since your last save will be lost.",
      "Le jeu et son lanceur se ferment. Tout ce qui n'a pas été sauvegardé sera perdu.",
      "Spiel und Launcher werden geschlossen. Nicht Gespeichertes geht verloren.",
      "Il gioco e il launcher si chiudono. Ciò che non hai salvato andrà perso.",
      "Se cerrarán el juego y el launcher. Se perderá todo el progreso desde tu último guardado.",
      "ゲームとランチャーを閉じます。セーブしていない進行は失われます。" },
    { "Last confirmation: unsaved progress cannot be recovered.",
      "Dernière confirmation : la progression non sauvegardée ne pourra pas être récupérée.",
      "Letzte Bestätigung: nicht gespeicherter Fortschritt lässt sich nicht wiederherstellen.",
      "Ultima conferma: i progressi non salvati non si potranno recuperare.",
      "Última confirmación: el progreso sin guardar no se podrá recuperar.",
      "最終確認：セーブしていない進行はもどせません。" },
};
static const char* const sConfirmQuitRows[2][LANG_COUNT] = {
    { "No, keep playing", "Non, continuer", "Nein, weiterspielen", "No, continua a giocare", "No, seguir jugando",
      "いいえ、つづける" },
    { "Yes, quit the game", "Oui, quitter le jeu", "Ja, Spiel beenden", "Sì, esci dal gioco", "Sí, salir del juego",
      "はい、終了する" },
};
static const char* const sConfirmModeAsk[LANG_COUNT] = {
    "Which settings do you want to go back to?",
    "Revenir à quels réglages ?",
    "Zu welchen Einstellungen zurück?",
    "A quali impostazioni tornare?",
    "¿A qué ajustes quieres volver?",
    "どのモードに戻しますか？",
};
static const char* const sConfirmModeReset[LANG_COUNT] = { /* %s: the mode */
    "Reset the options to %s?", "Remettre les options en %s ?", "Optionen auf %s zurücksetzen?",
    "Riportare le opzioni a %s?", "¿Restablecer las opciones a %s?", "オプションを%sに戻しますか？",
};
static const char* const sConfirmModeWarn[3][LANG_COUNT] = {
    { "The same choices as on the first start.", "Les mêmes choix qu'au premier démarrage.",
      "Dieselbe Auswahl wie beim ersten Start.", "Le stesse scelte del primo avvio.",
      "Las mismas opciones del primer inicio.", "初回起動と同じえらびかたです。" },
    { "Your current settings will be replaced by this mode's. Your saves are not affected.",
      "Tes réglages actuels sont remplacés par ceux de ce mode. Tes sauvegardes ne sont pas touchées.",
      "Deine Einstellungen werden durch die dieses Modus ersetzt. Spielstände bleiben unberührt.",
      "Le impostazioni attuali vengono sostituite da quelle di questa modalità. I salvataggi restano intatti.",
      "Tus ajustes actuales se reemplazarán por los de este modo. Tus partidas guardadas no se modifican.",
      "今のオプションはこのモードの初期値に置き換わります。セーブデータはそのままです。" },
    { "Last confirmation: your current settings cannot be brought back.",
      "Dernière confirmation : tes réglages actuels ne pourront pas être rétablis.",
      "Letzte Bestätigung: die aktuellen Einstellungen lassen sich nicht zurückholen.",
      "Ultima conferma: le impostazioni attuali non si potranno ripristinare.",
      "Última confirmación: tus ajustes actuales no se podrán recuperar.",
      "最終確認：今のオプションにはもどせません。" },
};
static const char* const sConfirmModeRows[2][LANG_COUNT] = {
    { "No", "Non", "Nein", "No", "No", "いいえ" },
    { "Yes, reset", "Oui, rétablir", "Ja, zurücksetzen", "Sì, ripristina", "Sí, restablecer", "はい、戻す" },
};
/* Cheats > Quick states: one window, "No" first */
static const char* const sConfirmStatesAsk[LANG_COUNT] = {
    "Turn on quick states?", "Activer les états rapides ?", "Schnellstände einschalten?", "Attivare gli stati rapidi?",
    "¿Activar los estados rápidos?", "クイックステートをオンにしますか？",
};
static const char* const sConfirmStatesWarn[LANG_COUNT] = {
    "Meant for testing. While quick states are on, achievements are paused: none unlock until you turn them off.",
    "Prévu pour les tests. Tant que les états rapides sont actifs, les succès sont en pause : aucun ne se débloque.",
    "Zum Testen gedacht. Solange Schnellstände an sind, sind Erfolge pausiert: Es wird keiner freigeschaltet.",
    "Pensato per i test. Finché gli stati rapidi sono attivi, gli obiettivi sono in pausa: non se ne sblocca nessuno.",
    "Pensado para pruebas. Mientras los estados rápidos estén activos, los logros quedan en pausa: no se desbloquea ninguno.",
    "テスト用です。クイックステートがオンのあいだ、じっせきはていしし、かいじょされません。",
};
static const char* const sConfirmStatesRows[2][LANG_COUNT] = {
    { "No", "Non", "Nein", "No", "No", "いいえ" },
    { "Yes, turn them on", "Oui, activer", "Ja, einschalten", "Sì, attiva", "Sí, activarlos", "はい、オンにする" },
};
static const char* const sConfirmCancel[LANG_COUNT] = { "Cancel", "Annuler", "Abbrechen", "Annulla", "Cancelar",
                                                        "やめる" };
static const char* const sPadPresetAsk[LANG_COUNT] = {
    "Accept and back as on a %s controller?",
    "Valider et retour comme sur une manette %s ?",
    "OK und Zurück wie bei einem %s-Controller?",
    "Conferma e indietro come su un controller %s?",
    "¿Aceptar y volver como en un mando de %s?",
    "決定とキャンセルを%sとおなじにしますか？",
};
static const char* const sPadPresetWarn[LANG_COUNT] = {
    "Only these two buttons of the controller change. The rest and the keyboard stay as they are.",
    "Seuls ces deux boutons de la manette changent. Le reste et le clavier ne bougent pas.",
    "Nur diese zwei Tasten des Controllers ändern sich. Der Rest und die Tastatur bleiben.",
    "Cambiano solo questi due tasti del controller. Il resto e la tastiera restano uguali.",
    "Solo cambian esos dos botones del mando. Los demás y el teclado quedan como están.",
    "コントローラーのこの2つのボタンだけ変わります。ほかのボタンとキーボードはそのままです。",
};
static const char* const sPadPresetApply[LANG_COUNT] = { "Yes, change them", "Oui, les changer", "Ja, ändern", "Sì, cambiali",
    "Sí, cambiarlos", "はい、変更する" };

/* the mode list: the three modes and Cancel; the yes/no steps: "No" first, a reset is never one press away */
static int ConfirmRows(void) {
    return sConfirm == CONFIRM_MODE && sConfirmStep == 0 ? 4 : 2;
}

/* the HD mode without anything of the HD mod imported: greyed, as the first start does not offer it */
static int ConfirmRowOff(int row) {
    return sConfirm == CONFIRM_MODE && sConfirmStep == 0 && row == 0 && !HdAnyImported();
}

static void ConfirmOpen(int what) {
    sConfirm = what;
    sConfirmStep = 0;
    sConfirmCursor = 0;
    if (what == CONFIRM_MODE) {
        sConfirmCursor = SDL_clamp(gPortConfig.graphicsMode, PORT_MODE_HD, PORT_MODE_GBA_CLASSIC) - PORT_MODE_HD;
        if (ConfirmRowOff(sConfirmCursor))
            sConfirmCursor = 1;
    }
}

/* 0 up, 1 down, 2 A, 3 B */
static void ConfirmKey(int key) {
    extern void PortMenuSoundClick(void);
    extern void PortMenuSoundDecide(int confirm);
    int rows = ConfirmRows(), last = sConfirm == CONFIRM_MODE ? 2 : sConfirm == CONFIRM_STATES || sConfirm == CONFIRM_REBEL || sConfirm == CONFIRM_PAD_PRESET ? 0
                                   : sConfirm == CONFIRM_QUIT && QuitUnsavedMinutes() < 60 ? 0 : 1;
    if (sConfirm == CONFIRM_FONT && key >= 2) { /* one step: A takes the face under the cursor, B leaves it as it was */
        PortMenuSoundDecide(key == 2);
        if (key == 2) {
            gPortConfig.hdFont = sConfirmCursor ? 2 : 0;
            PortConfigSave();
        }
        sConfirm = CONFIRM_NONE;
        return;
    }
    if (key == 0 || key == 1) {
        int c = sConfirmCursor;
        do
            c = (c + rows + (key ? 1 : -1)) % rows;
        while (ConfirmRowOff(c));
        if (c != sConfirmCursor) {
            sConfirmCursor = c;
            PortMenuSoundClick();
        }
        return;
    }
    PortMenuSoundDecide(key == 2);
    if (key == 3) { /* back a step, or out */
        if (sConfirmStep == 0)
            sConfirm = CONFIRM_NONE;
        else if (--sConfirmStep == 0 && sConfirm == CONFIRM_MODE)
            sConfirmCursor = sConfirmMode - PORT_MODE_HD;
        else
            sConfirmCursor = 0;
        return;
    }
    if (sConfirm == CONFIRM_MODE && sConfirmStep == 0) {
        if (sConfirmCursor == 3) {
            sConfirm = CONFIRM_NONE;
        } else {
            sConfirmMode = PORT_MODE_HD + sConfirmCursor;
            sConfirmStep = 1;
            sConfirmCursor = 0;
        }
        return;
    }
    if (sConfirmCursor == 0) { /* "No" */
        sConfirm = CONFIRM_NONE;
        return;
    }
    if (sConfirmStep < last) {
        sConfirmStep++;
        sConfirmCursor = 0;
        return;
    }
    if (sConfirm == CONFIRM_REBEL) { /* the cheats that keep it on, off; the session's achievements return on a restart */
        sConfirm = CONFIRM_NONE;
        gPortConfig.cheatOneHit = gPortConfig.cheatInfiniteHp = gPortConfig.cheatUnlockRiku = 0;
        gPortConfig.cheatSaveStates = 0;
        PortConfigSave();
        PortUiNotice(sRebelOffDone[Lang()]);
        return;
    }
    if (sConfirm == CONFIRM_STATES) {
        sConfirm = CONFIRM_NONE;
        gPortConfig.cheatSaveStates = 1;
        PortConfigSave();
        return;
    }
    if(sConfirm==CONFIRM_PAD_PRESET) {
        sConfirm=CONFIRM_NONE;
        if(PortApplyControllerConfirmPreset(sPadPresetFamily)) { ResetMenuAxes();PortConfigSave(); }
        return;
    }
    if (sConfirm == CONFIRM_TITLE) {
        sConfirm = CONFIRM_NONE;
        sTitleRequest = 1;
        Close();
        return;
    }
#if QUIT_ROW
    if (sConfirm == CONFIRM_QUIT) {
        sConfirm = CONFIRM_NONE;
        PortRequestQuitAll();
        return;
    }
#endif
    sConfirm = CONFIRM_NONE;
    PortApplyGraphicsMode(sConfirmMode);
    PortConfigSave();
    PortVideoApplyConfig();
}

/* a white window in the middle of the darkened options, as the scene pause: the question, a red warning, the rows */
/* the two faces' samples (port/tools/gen_font_samples.py): KHMenu above, the system's below, 1280x160 each. Where
   the presenter draws over the menu at the screen's resolution (PortUiHdSamples, port_main.c), the menu only keeps
   their boxes: at 1080p the menu's own pixels made them blocky (user 25/10). */
static int sHdSampleRect[2][4], sHdSampleOn[2], sHdSamplesShown, sFontSampleW, sFontSampleH;
static unsigned char* sFontSampleRgba;
static const unsigned char sFontSamplesPng[] = {
#include "port/font_samples_png.inc"
};
static void DrawFontSample(int face, int x, int y, int w, int h) {
    static unsigned char* rgba;
    static int tried, sw, sh;
    int px, py;
    if (!tried) {
        int channels;
        tried = 1;
        rgba = stbi_load_from_memory(sFontSamplesPng, (int)sizeof(sFontSamplesPng), &sw, &sh, &channels, 4);
        sFontSampleRgba = rgba;
        sFontSampleW = sw;
        sFontSampleH = sh;
    }
    if (!rgba || sh < 80)
        return;
    sHdSampleRect[face][0] = x; sHdSampleRect[face][1] = y; sHdSampleRect[face][2] = w; sHdSampleRect[face][3] = h;
    sHdSampleOn[face] = 1;
    if (sHdSamplesShown)
        return;
    for (py = 0; py < h; py++)
        for (px = 0; px < w; px++) {
            int sx = px * sw / w, sy = face * (sh / 2) + py * (sh / 2) / h, X = x + px, Y = y + py;
            const unsigned char* c = rgba + ((size_t)sy * sw + sx) * 4;
            uint32_t* d;
            unsigned a = c[3];
            if (!a || X < 0 || Y < 0 || X >= sFbW || Y >= sFbH)
                continue;
            d = &sFb[Y * sFbW + X];
            *d = 0xFF000000u | ((c[0] * a + ((*d >> 16) & 255) * (255 - a)) / 255) << 16 |
                 ((c[1] * a + ((*d >> 8) & 255) * (255 - a)) / 255) << 8 | ((c[2] * a + (*d & 255) * (255 - a)) / 255);
        }
}

/* The samples drawn this frame, for the presenter: their rectangles in the menu's pixels and the sheet (two rows).
   Returns how many; the next frame's menu leaves them to the presenter. */
int PortUiHdSamples(int rects[2][4], int faces[2], const unsigned char** rgba, int* sw, int* sh) {
    int n = 0, i;
    *rgba = NULL;
    for (i = 0; i < 2; i++)
        if (sHdSampleOn[i]) {
            SDL_memcpy(rects[n], sHdSampleRect[i], sizeof(rects[n]));
            faces[n++] = i;
            sHdSampleOn[i] = 0;
        }
    if (n) {
        *rgba = sFontSampleRgba;
        *sw = sFontSampleW;
        *sh = sFontSampleH;
        sHdSamplesShown = *rgba != NULL;
    }
    return n && *rgba ? n : 0;
}

/* Options > HD text > A: the two faces side by side, as they look in the game */
static void DrawFontChoice(int l, int width, int height) {
    static const char* const kAsk[LANG_COUNT] = { "HD text font", "Police du texte HD", "Schrift des HD-Texts",
        "Font del testo HD", "Fuente del texto HD", "HDテキストのフォント" };
    static const char* const kNames[2][LANG_COUNT] = {
        { "KHMenu (default)", "KHMenu (par défaut)", "KHMenu (Standard)", "KHMenu (predefinito)", "KHMenu (predeterminada)", "KHMenu (きほん)" },
        { "System", "Système", "System", "Sistema", "Sistema", "システム" } };
    static const char* const kNote[LANG_COUNT] = { "Subtitles keep their own font.", "Les sous-titres gardent la leur.",
        "Untertitel behalten ihre Schrift.", "I sottotitoli tengono il loro.", "Los subtítulos mantienen su propia fuente.",
        "じまくはそのままです。" };
    int panelW = SDL_min(width - 24, 250), x0 = (width - panelW) / 2, rowH = 14 + 30, h = 22 + rowH * 2 + 28, y0, i, y;
    y0 = SDL_max(2, (height - h) / 2);
    Shade(0, 0, width, height, 0xFF000000u, 160);
    Fill(x0 - 2, y0 - 2, panelW + 4, h + 4, MENU_FRAME);
    Fill(x0, y0, panelW, h, MENU_PAPER);
    sInWindow = 1;
    DrawText(kAsk[l], x0 + 8, y0 + 4, MENU_RED_DARK, MENU_EDGE);
    Fill(x0 + 8, y0 + 17, panelW - 16, 1, MENU_GREY);
    for (i = 0, y = y0 + 22; i < 2; i++, y += rowH) {
        int sel = i == sConfirmCursor;
        MenuBar(x0 + 8, y, panelW - 16, sel);
        DrawText(kNames[i][l], x0 + 24, y - 2, MENU_INK, MENU_EDGE);
        Fill(x0 + 10, y + 13, panelW - 20, 26, sel ? 0xFF606878u : 0xFF8890A0u); /* a dark strip: the sample reads as in a box */
        DrawFontSample(i, x0 + 12, y + 13, panelW - 24, 26);
    }
    DrawText(kNote[l], x0 + 8, y0 + h - 26, MENU_DIM, MENU_PAPER);
    DrawText(sWizHelp[l], x0 + 8, y0 + h - 12, MENU_DIM, MENU_PAPER);
    sInWindow = 0;
    HandDraw();
}

static void DrawConfirm(int l, int width, int height) {
    const char* labels[4];
    const char* subs[4] = { NULL, NULL, NULL, NULL };
    const char* warn;
    char ask[200];
    static char hd[600];
    int rows = ConfirmRows(), i, panelW = SDL_min(width - 24, 250), textW = panelW - 30, x0, y0, h, y, warnH, compact;
    int titleH, labelH[4], badgeH = sConfirm == CONFIRM_STATES ? (height >= 200 ? 30 : 20) : 0;

    if (sConfirm == CONFIRM_FONT) {
        DrawFontChoice(l, width, height);
        return;
    }

    if (sConfirm == CONFIRM_MODE && sConfirmStep == 0) {
        int imported = HdAnyImported();
        SDL_snprintf(hd, sizeof(hd), "%s%s%s", sModeDescHd[l], imported ? "" : " ", imported ? "" : sModeDescHdMissing[l]);
        labels[0] = sModeNames[PORT_MODE_HD][l]; subs[0] = hd;
        labels[1] = sModeNames[PORT_MODE_GBA_ENHANCED][l]; subs[1] = sModeDescEnhanced[l];
        labels[2] = sModeNames[PORT_MODE_GBA_CLASSIC][l]; subs[2] = sModeDescClassic[l];
        labels[3] = sConfirmCancel[l];
        SDL_strlcpy(ask, sConfirmModeAsk[l], sizeof(ask));
        warn = sConfirmModeWarn[0][l];
    } else if (sConfirm == CONFIRM_PAD_PRESET) {
        labels[0]=sConfirmStatesRows[0][l];labels[1]=sPadPresetApply[l];
        SDL_snprintf(ask,sizeof(ask),sPadPresetAsk[l],sPadPresetFamily==2?"Nintendo":sPadPresetFamily==4?"PlayStation":"Xbox");
        warn=sPadPresetWarn[l];
    } else if (sConfirm == CONFIRM_STATES) {
        labels[0] = sConfirmStatesRows[0][l];
        labels[1] = sConfirmStatesRows[1][l];
        SDL_strlcpy(ask, sConfirmStatesAsk[l], sizeof(ask));
        warn = sConfirmStatesWarn[l];
    } else {
        int last = sConfirmStep == (sConfirm == CONFIRM_MODE ? 2 : 1);
        static char quitWarn[160];
        for (i = 0; i < 2; i++)
            labels[i] = sConfirm == CONFIRM_TITLE ? sConfirmTitleRows[i][l] : sConfirm == CONFIRM_QUIT ? sConfirmQuitRows[i][l]
                                                                                       : sConfirmModeRows[i][l];
        if (last)
            SDL_strlcpy(ask, sConfirmSure[l], sizeof(ask));
        else if (sConfirm == CONFIRM_TITLE)
            SDL_strlcpy(ask, sConfirmTitleAsk[l], sizeof(ask));
        else if (sConfirm == CONFIRM_QUIT)
            SDL_strlcpy(ask, sConfirmQuitAsk[l], sizeof(ask));
        else
            SDL_snprintf(ask, sizeof(ask), sConfirmModeReset[l], sModeNames[sConfirmMode][l]);
        warn = sConfirm == CONFIRM_TITLE ? sConfirmTitleWarn[last][l] : sConfirm == CONFIRM_QUIT ? sConfirmQuitWarn[last][l]
                                                                                           : sConfirmModeWarn[sConfirmStep][l];
        if (sConfirm == CONFIRM_REBEL) {
            static char rebelWarn[400];
            char list[240] = "";
            int k;
            const int items[4] = { ITEM_CHEAT_ONEHIT, ITEM_CHEAT_INFHP, ITEM_CHEAT_RIKU, ITEM_CHEAT_STATES };
            const int on[4] = { gPortConfig.cheatOneHit, gPortConfig.cheatInfiniteHp, gPortConfig.cheatUnlockRiku,
                                gPortConfig.cheatSaveStates };
            for (k = 0; k < 4; k++)
                if (on[k]) {
                    if (list[0])
                        SDL_strlcat(list, ", ", sizeof(list));
                    SDL_strlcat(list, sLabels[items[k]][l], sizeof(list));
                }
            labels[0] = sRebelRows[0][l];
            labels[1] = sRebelRows[1][l];
            SDL_strlcpy(ask, sRebelAsk[l], sizeof(ask));
            SDL_snprintf(rebelWarn, sizeof(rebelWarn), sRebelWarn[l], list[0] ? list : "-");
            warn = rebelWarn;
        }
        if (sConfirm == CONFIRM_QUIT) { /* one plain question; the time without saving only past an hour */
            int m = QuitUnsavedMinutes();
            if (!last)
                SDL_strlcpy(ask, sConfirmQuitAsk[l], sizeof(ask));
            if (m >= 60)
                SDL_snprintf(quitWarn, sizeof(quitWarn), sConfirmQuitLong[l], m / 60, m % 60);
            else
                quitWarn[0] = 0;
            warn = quitWarn;
        }
    }
    /* measure; on the GBA's 160 lines a window too tall shows only the chosen row's description */
    titleH = DrawWrapped(ask, 0, 0, panelW - 16, 0, 0) * 11 + 11;
    for (i = 0; i < rows; i++)
        labelH[i] = SDL_max(14, DrawWrapped(labels[i], 0, 0, textW, 0, 0) * 11 + 3);
    warnH = DrawWrapped(warn, 0, 0, panelW - 32, 0, 0) * 11 + 4;
    for (compact = 0; compact < 2; compact++) {
        h = titleH + warnH + badgeH;
        for (i = 0; i < rows; i++)
            h += labelH[i] + (subs[i] && (!compact || i == sConfirmCursor) ? DrawWrapped(subs[i], 0, 0, textW, 0, 0) * 11 + 4 : 0);
        h += 16;
        if (h <= height - 4)
            break;
    }
    compact = compact > 0;
    x0 = (width - panelW) / 2;
    y0 = SDL_max(2, (height - h) / 2);
    Shade(0, 0, width, height, 0xFF000000u, 160); /* the options stay behind */
    Fill(x0 - 2, y0 - 2, panelW + 4, h + 4, MENU_FRAME);
    Fill(x0, y0, panelW, h, MENU_PAPER);
    sInWindow = 1;
    DrawWrapped(ask, x0 + 8, y0 + 4, panelW - 16, MENU_RED_DARK, 1);
    Fill(x0 + 8, y0 + titleH - 5, panelW - 16, 1, MENU_GREY);
    y = y0 + titleH;
    if (warn[0]) DrawGlyph('!', x0 + 10, y, MENU_RED_DARK, MENU_EDGE); /* a plain question has no warning */
    DrawWrapped(warn, x0 + 24, y, panelW - 32, MENU_RED_DARK, 1);
    y += warnH;
    if (badgeH) {
        /* Finish Claude's infographic: turning quick states on changes the
           achievement mode. Use the same existing atlas at both ends. */
        static const int badges[3] = { 0, 12, 40 };
        int k, size = badgeH - 8, gap = 4, row = 3 * size + 2 * gap;
        int bx = x0 + (panelW - (2 * row + 24)) / 2;
        for (k = 0; k < 3; k++) {
            int cx = bx + row + 24 + k * (size + gap), d;
            AchievementBadgeSmall(badges[k], bx + k * (size + gap), y, size, 0);
            if (AchievementBadgeSmall(badges[k], cx, y, size, 1))
                for (d = 2; d < size - 2; d++) {
                    Fill(cx + d, y + d, 1, 1, MENU_RED_DARK);
                    Fill(cx + size - 1 - d, y + d, 1, 1, MENU_RED_DARK);
                }
        }
        DrawText(">", bx + row + 8, y + (size - 10) / 2, MENU_RED_DARK, MENU_EDGE);
        y += badgeH;
    }
    for (i = 0; i < rows; i++) {
        int sel = i == sConfirmCursor, off = ConfirmRowOff(i);
        MenuBar(x0 + 8, y + 2, panelW - 16, sel);
        DrawWrapped(labels[i], x0 + 24, y, textW, off ? MENU_DIM : MENU_INK, 1);
        y += labelH[i];
        if (subs[i] && (!compact || sel))
            y += DrawWrapped(subs[i], x0 + 24, y, textW, sel && !off ? MENU_INK : MENU_DIM, 1) * 11 + 4;
    }
    DrawText(sWizHelp[l], x0 + 8, y0 + h - 12, MENU_DIM, MENU_PAPER);
    sInWindow = 0;
    HandDraw();
}

/* beside a greyed row: a small white sign with the red "!" saying what the launcher must bring first */
static void DrawNeedNoteInk(const char* text, int width, int height, int left, int rowY, uint32_t ink) {
    int panelW = SDL_min(170, width - left - 6), x0 = left, textW, lines, h, y0;
    if (panelW < 100)
        return;
    textW = panelW - 26;
    lines = DrawWrapped(text, 0, 0, textW, 0, 0);
    h = lines * 11 + 8;
    y0 = SDL_clamp(rowY - 4, 2, height - h - 18);
    Fill(x0 - 1, y0 - 1, panelW + 2, h + 2, MENU_GREY);
    Fill(x0, y0, panelW, h, MENU_PAPER);
    Fill(x0, y0, 3, h, MENU_RED_DARK); /* a sign's edge, not a row's bar */
    DrawGlyph('!', x0 + 8, y0 + 3, MENU_RED_DARK, MENU_EDGE);
    DrawWrapped(text, x0 + 20, y0 + 3, textW, ink, 1);
}

static void DrawNeedNote(const char* text, int width, int height, int left, int rowY) {
    DrawNeedNoteInk(text, width, height, left, rowY, MENU_INK);
}

static void DrawMenu(int l, int width, int height) {
    int rows, i, x, y, labelW = 0, valueW = 0, game = GameLook(), barX = game ? 22 : 10, barW, top = game ? 22 : MENU_TOP, artX = width, selY = -1;
    int rowH = game ? ROW_PITCH : sPage == PAGE_CONTROLS && sControlPad ? 14 : 16, listEnd, room;
    const char* pageNote = sPage == PAGE_REMATCH ? sRematchHelp[l] : sPage == PAGE_CHEATS ? sCheatsHelp[l] : NULL;
    char value[64];
    int focus = sPage * 1024 + (sPage == PAGE_NEWGAME ? sWizStep * 16 + sWizCursor : sCursor);
    if (focus != sMenuLightFocus) {
        sMenuLightFocus = focus;
        sMenuLightStart = MenuLightNow();
    }

    if (sPage == PAGE_ACHIEVEMENTS) { DrawAchievementMenu(l, width, height); HandDraw(); return; }
    if (sPage == PAGE_SCENES) { DrawSceneMenu(l, width, height); HandDraw(); return; }
    if (sPage == PAGE_LOBBY) { DrawLobby(l, width, height); return; }
    if (sPage == PAGE_NEWGAME) {
        DrawWizard(l, width, height);
        return;
    }

    if (!sMenuArtReady)
        DecodeMenuArt();
    for (i = PageFirst(); i < PageEnd(); i++) {
        labelW = SDL_max(labelW, TextWidth(sLabels[i][l]));
        ShortValue(i, value, sizeof(value));
        valueW = SDL_max(valueW, TextWidth(value));
        /* Keep the menu width when battle zoom switches to a shorter numeric value. */
        if (i == ITEM_BATTLE_ZOOM)
            valueW = SDL_max(valueW, TextWidth(sMainZoom[l]));
    }
    barW = SDL_min(labelW + valueW + (game ? 60 : 40), width - barX - (game ? 8 : 6));
    /* a page that explains itself: its lines over the help, the list above them */
    listEnd = height - (game ? HELP_BAR + 2 : 14);
    if (pageNote)
        listEnd -= DrawWrapped(pageNote, 0, 0, width - barX - 12, 0, 0) * 11 + 2;
    room = listEnd - (game ? top - ROW_ABOVE - 3 : top); /* the last pill needs no gap under it */
    rows = SDL_max(1, SDL_min(VisibleBetween(PageFirst(), PageEnd()), room / rowH));
    /* Keep the pad beneath the list and above help. Compact resolutions scroll
     * the list instead of overlapping it or drawing over the character art. */
    if (sPage == PAGE_CONTROLS && sControlPad && room >= rowH + 84)
        rows = SDL_min(rows, (room - 84) / rowH);
    if (sScroll < PageFirst() || sScroll >= PageEnd())
        sScroll = PageFirst();
    if (sCursor < sScroll)
        sScroll = sCursor;
    /* rows are visible items: the hidden ones take no room */
    while (VisibleBetween(sScroll, sCursor + 1) > rows && sScroll < sCursor)
        sScroll++;

    /* white, the picture at the bottom right */
    const char* title = sPage == PAGE_HD_MEDIA ? sLabels[ITEM_HD_SUBTITLES][l] : sPage == PAGE_REMATCH ? sRematchTitle[l] : sPage == PAGE_CHEATS ? sCheatsTitle[l] : sPage == PAGE_PS2 ? sPs2Title[l] : sPage == PAGE_CONTROLS ? sControlsTitle[sControlPad != 0][l] : sPage == PAGE_NEWGAME ? sNgTitle[l] : sTitle[l];
    if (game)
        GameBackdrop(width, height, 14 + TextWidth(title));
    else
        Fill(0, 0, width, height, MENU_PAPER);
    /* the picture as tall as the screen (it was a fixed 160 lines, small on
       a large window), sampled pixel by pixel; artX/artY stay the left/top
       of an unscaled picture so the list's shading below still lines up */
    if (!game) {
        int ah = height, aw = (GBA_SCREEN_W - MENU_ART_X) * height / GBA_SCREEN_H;
        int ax0 = width - aw;
        extern int PortHdTitleArtReady(float*);
        int hd = sHdUiFrame && gPortConfig.hdTitle && PortHdTitleArtReady(NULL);
        static int fastArt = -1;
        if (fastArt < 0) fastArt = SDL_getenv("KHCOM_UI_FAST_ART") != NULL;
        if (fastArt && aw > 0 && aw <= PORT_MAX_W && ah > 0) {
            int offsets[PORT_MAX_W], left = SDL_max(0, -ax0), right = SDL_min(aw, sFbW - ax0);
            for (x = left; x < right; x++) offsets[x] = MENU_ART_X + x * GBA_SCREEN_H / ah;
            for (y = 0; y < ah && y < sFbH; y++) {
                uint32_t* row = sFb + y * sFbW;
                const uint32_t* source = sMenuArt + (y * GBA_SCREEN_H / ah) * GBA_SCREEN_W;
                for (x = left; x < right; x++) row[ax0 + x] = hd ? 0x00FFFFFFu : source[offsets[x]];
            }
        } else {
            for (y = 0; y < ah; y++)
                for (x = 0; x < aw; x++)
                    Pixel(ax0 + x, y, hd ? 0x00FFFFFFu : sMenuArt[(y * GBA_SCREEN_H / ah) * GBA_SCREEN_W + MENU_ART_X +
                                                                  x * GBA_SCREEN_H / ah]);
        }
        artX = ax0 - MENU_ART_X;
        if (hd) {
            sHdArt[0] = ax0; sHdArt[1] = 0; sHdArt[2] = aw; sHdArt[3] = ah;
        }
    }
    /* keep the list readable where it runs over the picture, the arrow under it included */
    int veilH = top + rows * rowH + (VisibleBetween(sScroll, PageEnd()) > rows ? 9 : 0);
    for (x = barX + barW - 24; !game && x < barX + barW + 16; x++)
        if (x >= artX + MENU_ART_X)
            Shade(x, 0, 1, veilH, MENU_PAPER,
                  SDL_clamp(256 - (x - (barX + barW)) * 16, 0, 230));
    if (!game && barX + barW - 24 > artX + MENU_ART_X)
        Shade(artX + MENU_ART_X, 0, barX + barW - 24 - (artX + MENU_ART_X), veilH, MENU_PAPER, 230);

    DrawText(title, game ? 8 : barX, MENU_TITLE_Y, MENU_INK, MENU_EDGE);
    if (sScroll > PageFirst() && game)
        MiniArrow(width - 14, 2, 0, MENU_RED_DARK);
    else if (sScroll > PageFirst())
        DrawText("\xE2\x86\x91", barX + barW - 8, 2, MENU_INK, MENU_EDGE);
    selY = -1;
    for (i = sScroll, y = top; y < top + rows * rowH && i < PageEnd(); i++, y += rowH) {
        int on = ItemEnabled(i), sel = i == sCursor;
        if (!ItemVisible(i)) {
            y -= rowH;
            continue;
        }
        uint32_t face = RowInk(sel, on), edge = RowEdge(sel), arrow = game ? 0xFFFFFFFFu : MENU_RED_DARK;
        int inset = game ? ROW_INSET : 4, labelRight;

        if (IsHeading(i)) {
            /* a section heading: red text and a thin line, no square */
            int end = DrawText(sLabels[i][l], barX, y - 1, MENU_RED_DARK, MENU_EDGE);
            end = SDL_max(end, barX + TextWidth(sLabels[i][l])); /* the HD letters can be wider than the cartridge's */
            Fill(end + 6, y + 4, barX + barW - end - 6, 1, MENU_GREY);
            continue;
        }
        MenuBar(barX, y, barW, sel);
        if (sel)
            selY = y;
        if (i == ITEM_CLOSE || i == ITEM_PS2_BACK || i == ITEM_CHEATS_BACK || i == ITEM_REMATCH_BACK ||
            i == ITEM_CONTROLS_BACK || i == ITEM_NG_START) {
            DrawText(sLabels[i][l], barX + 16, y - 2, face, edge);
            continue;
        }
        ShortValue(i, value, sizeof(value));
        x = barX + barW - inset - TextWidth(value);
        if (sel && on && OpensSomething(i)) {
            /* a row that opens something: the button that enters, and its arrow nudging right */
            int nudge = (int)((SDL_GetTicks() / 100) % 4); /* the real clock: the game is paused here */
            int buttonX = x - 6 - TextWidth(B_OK);
            nudge = nudge == 3 ? 1 : nudge;
            DrawClipped(sLabels[i][l], barX + 16, y - 2, buttonX - 4, face, edge);
            DrawText(B_OK, buttonX, y - 2, face, edge);
            DrawText(value, x - 2 + nudge, y - 2, face, edge);
            continue;
        }
        labelRight = x - 4;
        if (sel && on) {
            x -= 8;
            labelRight = x - 12;
            DrawText("\xE2\x86\x90", x - 10, y - 2, arrow, edge);
            DrawText("\xE2\x86\x92", x + TextWidth(value) + 2, y - 2, arrow, edge);
        }
        DrawClipped(sLabels[i][l], barX + 16, y - 2, labelRight, face, edge);
        if (i == ITEM_MASTER || i == ITEM_MUSIC || i == ITEM_SFX) {
            int amount = i == ITEM_MASTER ? gPortConfig.masterVolume :
                         i == ITEM_MUSIC ? gPortConfig.musicVolume : gPortConfig.sfxVolume;
            int end = x - (sel && on ? 20 : 4);
            int start = barX + 20 + TextWidth(sLabels[i][l]);
            int available = SDL_min(48, end - start);
            if (available >= 12) {
                int bx = end - available;
                Fill(bx, y + 1, available, 6, game ? (sel ? 0xFFFFFFFFu : 0xFF5A94C6u) : MENU_RED_DARK);
                Fill(bx + 1, y + 2, available - 2, 4, game ? 0xFF000018u : 0xFFDED8D8u);
                Fill(bx + 1, y + 2, (available - 2) * amount / 100, 4, game ? 0xFFFFB500u : MENU_RED);
                Fill(bx + 1, y + 2, (available - 2) * amount / 100, 1, game ? 0xFFFFE890u : 0xFFFFAAAAu);
            }
        }
        DrawText(value, x, y - 2, face, edge);
    }
    const char* const help = sPage == PAGE_CONTROLS ? (sControlCapture ? sHelpCapture[sControlPad != 0][l] : sHelpControls[l])
                                                    : sPage == PAGE_NEWGAME ? sHelpNg[l] : sHelp[l];
    if (VisibleBetween(i, PageEnd()) > 0 && game)
        MiniArrow(width - 14, height - 9, 1, MENU_RED_DARK);
    else if (VisibleBetween(i, PageEnd()) > 0)
        DrawText("\xE2\x86\x93", top + rows * rowH + 6 < height - 13 ? barX + barW - 8
                                 : SDL_max(barX + barW - 8, barX + TextWidth(help) + 6), /* clear of a long help line */
                 top + rows * rowH - 2, MENU_INK, MENU_EDGE);
    HandDraw();
    if (sPage == PAGE_CONTROLS && sControlPad)
        DrawControlDiagram(barX, top + rows * rowH - (game ? ROW_ABOVE : -2), barW,
                           listEnd + (game ? 0 : -1) - (top + rows * rowH - (game ? ROW_ABOVE : -2)));
    if (pageNote) { /* a veil where the line runs over the picture */
        if (!game)
            Shade(SDL_max(barX, artX + MENU_ART_X), listEnd, width, height - 14 - listEnd, MENU_PAPER, 224);
        DrawWrapped(pageNote, barX, listEnd + 2, width - barX - 12, MENU_DIM, 1);
    }
    if (sPage == PAGE_CHEATS && sCursor == ITEM_CHEAT_GBA_MAP)
        DrawGbaMapNote(l, width, height, barX + barW + 8);
    if (sPage == PAGE_CHEATS && sCursor == ITEM_CHEAT_TITLE_BRIGHTNESS && selY >= 0) {
        static const char* const note[LANG_COUNT] = {
            "Restores the title's " B_CARD_L "/" B_CARD_R " brightness control. It compensated for the original GBA screen; modern displays do not need it. Always available in GBA Original.",
            "Rétablit le réglage " B_CARD_L "/" B_CARD_R " du titre, prévu pour l'écran GBA d'origine. Inutile sur un écran moderne. Toujours disponible en mode GBA Original.",
            "Stellt die " B_CARD_L "/" B_CARD_R " Helligkeit im Titel wieder her. Sie glich den originalen GBA-Bildschirm aus; moderne Anzeigen benötigen sie nicht. Im GBA-Originalmodus immer verfügbar.",
            "Ripristina la luminosità " B_CARD_L "/" B_CARD_R " del titolo, pensata per lo schermo GBA originale. Non serve sugli schermi moderni. Sempre disponibile in GBA Originale.",
            "Restaura el brillo " B_CARD_L "/" B_CARD_R " del título. Compensaba la pantalla de la GBA original; no hace falta en pantallas modernas. Siempre disponible en GBA original.",
            "タイトルの" B_CARD_L "/" B_CARD_R "明るさボタンを復元します。元のGBA画面用で、現代の画面では不要です。GBAオリジナルでは常に使えます。"
        };
        DrawNeedNote(note[l], width, height, barX + barW + 8, selY);
    }
    /* a cheat that changes the achievements' mode: what turning it on means, before it is on (user 25/10) */
    if (sPage == PAGE_CHEATS && selY >= 0 && !PortRebelActive() &&
        ((sCursor == ITEM_CHEAT_ONEHIT && !gPortConfig.cheatOneHit) ||
         (sCursor == ITEM_CHEAT_INFHP && !gPortConfig.cheatInfiniteHp) ||
         (sCursor == ITEM_CHEAT_RIKU && !gPortConfig.cheatUnlockRiku)))
        DrawNeedNote(sCheatRebelNote[l], width, height, barX + barW + 8, selY);
    if (sCursor == ITEM_UNDUB && selY >= 0 && !NeedsLauncher(sCursor)) {
        static const char* const restart[LANG_COUNT] = {
            "Restart the game to apply voice changes.", "Relancez le jeu pour appliquer les voix.",
            "Das Spiel neu starten, um die Stimmen anzuwenden.", "Riavvia il gioco per applicare le voci.",
            "Reinicia el juego para aplicar el cambio de voces.", "ボイスの変更後はゲームを再起動してください。"
        };
        DrawNeedNote(restart[l], width, height, barX + barW + 8, selY);
    }
    if ((sPage == PAGE_HD_MEDIA || sCursor == ITEM_HD_SUBTITLES) && selY >= 0)
        DrawNeedNote(sHdMediaHelp[l], width, height, barX + barW + 8, selY);
    if (sPage == PAGE_CONTROLS && sCursor == ITEM_PAD_LAYOUT)
        DrawNintendoNote(l, width, height, barX + barW + 8);
    const char* warning = NULL;
    int zoom = sCursor == ITEM_BATTLE_ZOOM && gPortConfig.battleZoom ? gPortConfig.battleZoom : gPortConfig.zoom;
    if (NeedsLauncher(sCursor) && ItemVisible(sCursor) && selY >= 0)
        DrawNeedNoteInk(NeedsLauncher(sCursor) == NEED_JP ? sNeedJp[l] : sModeDescHdMissing[l], width, height, barX + barW + 8, selY, MENU_RED_DARK);
    else if (sPage == PAGE_MAIN && sCursor == ITEM_ACH_MODE && selY >= 0)
        DrawNeedNote(sAchModeNote[AchMode()][l], width, height, barX + barW + 8, selY);
    else if (sPage == PAGE_MAIN && sCursor == ITEM_SAVEBANK && !ItemEnabled(ITEM_SAVEBANK) && selY >= 0)
        DrawNeedNote(sBankNote[l], width, height, barX + barW + 8, selY);
    else if (sPage == PAGE_MAIN && sCursor == ITEM_HD_SCENES && selY >= 0)
        DrawNeedNote(sScenesNote[l], width, height, barX + barW + 8, selY);
    else if (sPage == PAGE_MAIN && sCursor == ITEM_SCENE_FRAMING && selY >= 0)
        DrawNeedNote(sSceneFramingNote[SDL_clamp(gPortSceneFraming, 0, 2)][l], width, height, barX + barW + 8, selY);
    else if (sPage == PAGE_MAIN && sCursor == ITEM_HDTEXT && gPortConfig.hdText && selY >= 0)
        DrawNeedNote(sFontNote[l], width, height, barX + barW + 8, selY);
    if (sPage == PAGE_MAIN && (sCursor == ITEM_ZOOM || sCursor == ITEM_BATTLE_ZOOM) &&
        ItemEnabled(sCursor) && PortConfigZoomHeavy(zoom))
        warning = sZoomHeavy[l]; /* a demanding zoom: say so where the help line is */
#ifdef VERSION_EU
    if (sPage == PAGE_MAIN && sCursor == ITEM_LANGUAGE && LanguageChosen() != (int)gLanguage) {
        /* in the language chosen: who picked it reads it */
        static const char* const next[5] = {
            "Applies the next time you start the game.", "Appliqué au prochain lancement du jeu.",
            "Gilt ab dem nächsten Spielstart.", "Attivo al prossimo avvio del gioco.",
            "Se aplica al volver a abrir el juego."
        };
        warning = next[LanguageChosen()];
    }
#endif
    if (warning && game) {
        DrawGlyph('!', barX, height - 11, MENU_RED_DARK, MENU_EDGE);
        DrawClipped(warning, barX + 8, height - 11, width - 20, MENU_RED_DARK, MENU_EDGE);
    } else if (warning) {
        MenuButton(barX, height - 15, warning, '!');
    } else {
        DrawHelp(help, barX, width, height);
    }
    if (sConfirm)
        DrawConfirm(l, width, height);
}

/* Test harness: KHCOM_OPTIONS_HOLD=n closes the menu n frames after it has
   faded in (the game is paused meanwhile, so frame-based keys cannot);
   KHCOM_FADE_SHOTS saves every frame of the fades as fade_<n>.bmp. */
static void HarnessFadeShot(int width, int height) {
    static int n;
    char name[32];
    SDL_Surface* s;

    if (!SDL_getenv("KHCOM_FADE_SHOTS"))
        return;
    s = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_XRGB8888, sFb, width * 4);
    SDL_snprintf(name, sizeof(name), "fade_%03d.bmp", n++);
    if (s) {
        SDL_SaveBMP(s, PortConfigPath(name));
        SDL_DestroySurface(s);
    }
}

/* Opt-in regression route, evaluated while the game is paused by this menu.
   KHCOM_OPTIONS_ACTIONS=tick:item:direction,... uses the same Change() as
   keyboard/controller input. Each action records its translated value and a
   rendered menu BMP; KHCOM_OPTIONS_HOLD supplies the ordinary close route.
   Tests must run in an isolated config/save directory (save bank is real). */
static int HarnessOptionsAction(void) {
    const char* route = SDL_getenv("KHCOM_OPTIONS_ACTIONS");
    int changed = 0;
    if (SDL_getenv("KHCOM_OPTIONS_SHOTS")) { /* menu frame list: the window's picture as options_<n>.bmp */
        static int frames;
        const char* t = SDL_getenv("KHCOM_OPTIONS_SHOTS");
        frames++;
        while (t && *t) {
            if (SDL_atoi(t) == frames) {
                extern void PortHarnessShot(const char* name);
                char name[32];
                SDL_snprintf(name, sizeof(name), "options_%d.bmp", frames);
                PortHarnessShot(name);
            }
            t = SDL_strchr(t, ',');
            if (t) t++;
        }
    }
    if (!route && SDL_getenv("KHCOM_OPTIONS_KEYS")) {
        const char* input = SDL_getenv("KHCOM_OPTIONS_KEYS");
        ++sHarnessTick;
        while (input && *input) {
            const char* colon = SDL_strchr(input, ':');
            const char* comma = SDL_strchr(input, ',');
            if (colon && (!comma || colon < comma) && SDL_atoi(input) == sHarnessTick) {
                SDL_Event event = {0};
                event.type = SDL_EVENT_KEY_DOWN;
                event.key.key = (SDL_Keycode)SDL_atoi(colon + 1);
                PortUiHandleEvent(&event);
                PortLog("options-input: tick=%d key=%d page=%d cursor=%d", sHarnessTick, (int)event.key.key, sPage, sCursor);
                AuditOptions("input");
                changed = 1;
            }
            input = comma ? comma + 1 : NULL;
        }
        return changed;
    }
    if (sPage == PAGE_ACHIEVEMENTS && SDL_getenv("KHCOM_ACHIEVEMENT_KEYS")) {
        const char* p = SDL_getenv("KHCOM_ACHIEVEMENT_KEYS");
        ++sHarnessTick;
        while (p && *p) {
            const char* comma = SDL_strchr(p, ',');
            const char* colon = SDL_strchr(p, ':');
            if (colon && (!comma || colon < comma) && SDL_atoi(p) == sHarnessTick) {
                SDL_Event event = {0}; int key = SDL_atoi(colon + 1);
                if (key < 0) { event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN; event.gbutton.button = -(key + 1); }
                else { event.type = SDL_EVENT_KEY_DOWN; event.key.key = (SDL_Keycode)key; }
                PortUiHandleEvent(&event); changed = 1;
                PortLog("achievement-menu-test: filter=%d choice=%d list=%d", sAchievementView, sAchievementChoice, sAchievementList);
            }
            p = comma ? comma + 1 : NULL;
        }
        return changed;
    }
    if (sPage == PAGE_LOBBY && (SDL_getenv("KHCOM_LOBBY_KEYS") || SDL_getenv("KHCOM_LOBBY_SHOTS"))) {
        const char* w = SDL_getenv("KHCOM_LOBBY_KEYS");
        const char* t = SDL_getenv("KHCOM_LOBBY_SHOTS");
        sHarnessTick++;
        while (t && *t) { /* the window as lobby_<tick>.bmp */
            if (SDL_atoi(t) == sHarnessTick) {
                extern void PortHarnessShot(const char* name);
                char name[32];
                SDL_snprintf(name, sizeof(name), "lobby_%d.bmp", sHarnessTick);
                PortHarnessShot(name);
            }
            t = SDL_strchr(t, ',');
            if (t)
                t++;
        }
        while (w && *w) {
            const char* comma = SDL_strchr(w, ',');
            const char* colon = SDL_strchr(w, ':');
            if (colon && (!comma || colon < comma) && SDL_atoi(w) == sHarnessTick) {
                PortLog("lobby-test: tick=%d cursor=%d rooms=%d key=%d", sHarnessTick, sLobbyCursor,
                        PortLobbyRoomCount(), SDL_atoi(colon + 1));
                if (SDL_atoi(colon + 1) == 9) /* the name the test writes */
                    LobbyNameAppend(SDL_getenv("KHCOM_LOBBY_TEXT") ? SDL_getenv("KHCOM_LOBBY_TEXT") : "");
                else
                    LobbyKey(SDL_atoi(colon + 1));
                changed = 1;
            }
            w = comma ? comma + 1 : NULL;
        }
        return 0;
    }
    if (sPage == PAGE_NEWGAME && SDL_getenv("KHCOM_WIZARD_KEYS")) {
        const char* w = SDL_getenv("KHCOM_WIZARD_KEYS");
        sHarnessTick++;
        while (w && *w) {
            const char* comma = SDL_strchr(w, ',');
            const char* colon = SDL_strchr(w, ':');
            if (colon && (!comma || colon < comma) && SDL_atoi(w) == sHarnessTick) {
                PortLog("wizard-test: tick=%d step=%d cursor=%d key=%d", sHarnessTick, sWizStep, sWizCursor,
                        SDL_atoi(colon + 1));
                WizKey(SDL_atoi(colon + 1));
                changed = 1;
            }
            w = comma ? comma + 1 : NULL;
        }
        if (SDL_getenv("KHCOM_WIZARD_SHOTS")) { /* tick list: the window's picture as wizard_<tick>.bmp */
            const char* t = SDL_getenv("KHCOM_WIZARD_SHOTS");
            while (t && *t) {
                if (SDL_atoi(t) == sHarnessTick) {
                    extern void PortHarnessShot(const char* name);
                    char name[32];
                    SDL_snprintf(name, sizeof(name), "wizard_%d.bmp", sHarnessTick);
                    PortHarnessShot(name);
                }
                t = SDL_strchr(t, ',');
                if (t) t++;
            }
        }
        return changed;
    }
    if (SDL_getenv("KHCOM_OPTIONS_MOVES")) { /* tick:dir moves the light, as the arrows do */
        const char* m = SDL_getenv("KHCOM_OPTIONS_MOVES");
        int tick = sHarnessTick + 1;
        while (m && *m) {
            const char* comma = SDL_strchr(m, ',');
            const char* colon = SDL_strchr(m, ':');
            if (colon && (!comma || colon < comma) && SDL_atoi(m) == tick) {
                Move(SDL_atoi(colon + 1) < 0 ? -1 : 1);
                changed = 1;
            }
            m = comma ? comma + 1 : NULL;
        }
        if (!route) {
            sHarnessTick = tick;
            return changed;
        }
    }
    if (!route)
        return 0;
    sHarnessTick++;
    if (sConfirm && SDL_getenv("KHCOM_CONFIRM_KEYS")) { /* tick:key inside the confirmation (0 up, 1 down, 2 A, 3 B) */
        const char* c = SDL_getenv("KHCOM_CONFIRM_KEYS");
        while (c && *c) {
            const char* comma = SDL_strchr(c, ',');
            const char* colon = SDL_strchr(c, ':');
            if (colon && (!comma || colon < comma) && SDL_atoi(c) == sHarnessTick) {
                ConfirmKey(SDL_atoi(colon + 1));
                PortLog("confirm-test: tick=%d what=%d step=%d cursor=%d mode=%d title=%d", sHarnessTick, sConfirm,
                        sConfirmStep, sConfirmCursor, gPortConfig.graphicsMode, sTitleRequest);
                changed = 1;
            }
            c = comma ? comma + 1 : NULL;
        }
    }
    while (route && *route) {
        const char* comma = SDL_strchr(route, ',');
        const char* item = SDL_strchr(route, ':');
        const char* dir = item ? SDL_strchr(item + 1, ':') : NULL;
        if (item && dir && (!comma || dir < comma) && SDL_atoi(route) == sHarnessTick) {
            int row = SDL_atoi(item + 1), direction = SDL_atoi(dir + 1);
            if (row >= 0 && row < ITEM_COUNT && !IsHeading(row) && row != ITEM_CLOSE) {
                char before[128], after[128];
                ValueText(row, before, sizeof(before));
                sCursor = row;
                Change(row, direction < 0 ? -1 : 1);
                ValueText(row, after, sizeof(after));
                PortLog("options-test: tick=%d item=%d enabled=%d before=[%s] after=[%s]",
                        sHarnessTick, row, ItemEnabled(row), before, after);
                AuditOptions("changed");
                if (row == ITEM_FULLSCREEN || row == ITEM_FS_RES || row == ITEM_VSYNC) {
                    int count = 0, vsync = -999, winW = 0, winH = 0;
                    SDL_Window** windows = SDL_GetWindows(&count);
                    if (windows && count > 0) {
                        SDL_SyncWindow(windows[0]);
                        const SDL_DisplayMode* mode = SDL_GetWindowFullscreenMode(windows[0]);
                        SDL_Renderer* renderer = SDL_GetRenderer(windows[0]);
                        SDL_GetWindowSizeInPixels(windows[0], &winW, &winH);
                        if (renderer)
                            SDL_GetRenderVSync(renderer, &vsync);
                        PortLog("options-video: tick=%d fullscreen=%d size=%dx%d mode=%dx%d vsync=%d driver=%s",
                                sHarnessTick, (SDL_GetWindowFlags(windows[0]) & SDL_WINDOW_FULLSCREEN) != 0,
                                winW, winH, mode ? mode->w : 0, mode ? mode->h : 0, vsync,
                                SDL_GetCurrentVideoDriver());
                    }
                    SDL_free(windows);
                }
                changed = 1;
            }
        }
        route = comma ? comma + 1 : NULL;
    }
    return changed;
}

void PortUiHarnessStep(void) {
    /* Change/ConfirmKey may resize the canvas. Match ordinary input's timing:
       never mutate video geometry from inside Present -> PortUiDraw. */
    if (sOpen && !sClosing && sFade >= MENU_FADE * 2)
        sHarnessShotPending |= HarnessOptionsAction();
}

static void HarnessOptionsShot(uint32_t* frame, int width, int height) {
    char name[64];
    SDL_Surface* surface = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_XRGB8888, frame, width * 4);
    if (!surface)
        return;
    SDL_snprintf(name, sizeof(name), "options_%04d_%02d.bmp", sHarnessTick, sCursor);
    SDL_SaveBMP(surface, PortConfigPath(name));
    SDL_DestroySurface(surface);
}

/* ---- scene pause (65) -------------------------------------------------------
   A short tap of START in a story scene (event_message.c) pauses it under a
   small window over the scene: back to the game, or skip the scene, which
   asks first and then ends it by the game's own skip (holding START). */
static const char* const sScenePauseTitle[LANG_COUNT] = { "Pause", "Pause", "Pause", "Pausa", "Pausa", "ポーズ" };
static const char* const sScenePauseRows[2][LANG_COUNT] = {
    { "Back to the game", "Retour au jeu", "Zurück zum Spiel", "Torna al gioco", "Volver al juego", "ゲームに戻る" },
    { "Skip scene", "Passer la scène", "Szene überspringen", "Salta scena", "Saltar escena", "シーンをスキップ" },
};
static const char* const sScenePauseAsk[LANG_COUNT] = {
    "Skip this scene?", "Passer cette scène ?", "Diese Szene überspringen?", "Saltare questa scena?",
    "¿Saltar esta escena?", "このシーンをスキップしますか？",
};
static const char* const sScenePauseYesNo[2][LANG_COUNT] = {
    { "Yes", "Oui", "Ja", "Sì", "Sí", "はい" },
    { "No", "Non", "Nein", "No", "No", "いいえ" },
};
/* The same pause over a cinematic (mode_movie.c, #24): START opens it. */
static const char* const sMoviePauseSkip[LANG_COUNT] = {
    "Skip cinematic", "Passer la cinématique", "Filmsequenz überspringen", "Salta filmato", "Saltar cinemática",
    "ムービーをスキップ",
};
static const char* const sMoviePauseAsk[LANG_COUNT] = {
    "Skip this cinematic?", "Passer cette cinématique ?", "Diese Filmsequenz überspringen?", "Saltare questo filmato?",
    "¿Saltar esta cinemática?", "このムービーをスキップしますか？",
};
static int sSceneSkippable, sSceneStep, sSceneCursor, sSceneMovie;
static int sGalleryPauseHarnessTick;

void PortUiOpenScenePause(int skippable) {
    if (sOpen || sScenePause)
        return;
    sScenePause = 1;
    ResetMenuAxes();
    sGalleryPauseHarnessTick = 0;
    sSceneSkippable = skippable;
    sSceneStep = 0;
    sSceneCursor = 0;
    sSceneMovie = 0;
}

void PortUiOpenMoviePause(void) {
    if (sOpen || sScenePause)
        return;
    PortUiOpenScenePause(1);
    sSceneMovie = 1;
}

/* The same pause over an imported HD movie or scene (port_hdmovie.c): skipping only stops the movie; the cartridge
   movie or the event then ends as after the movie itself. */
static int sHdMoviePause, sHdMovieSkip;

void PortUiOpenHdMoviePause(void) {
    PortUiOpenMoviePause();
    sHdMoviePause = sScenePause;
    sHdMovieSkip = 0;
}

int PortUiHdMovieSkipTaken(void) {
    int skip = sHdMovieSkip;
    sHdMovieSkip = 0;
    return skip;
}

static void ScenePauseClose(int skip) {
    extern void PortInputSuppressUntilRelease(void);
    extern void PortEventSkipScene(void);
    extern void PortMovieSkipRequest(void);
    sScenePause = 0;
    PortInputSuppressUntilRelease(); /* the closing press does not reach the scene */
    if (sHdMoviePause) {
        sHdMoviePause = 0;
        sHdMovieSkip = skip;
        return;
    }
    if (skip) {
        if (sSceneMovie)
            PortMovieSkipRequest();
        else
            PortEventSkipScene();
    }
}

/* Device loss aborts the HD movie without treating it as a user story skip. */
void PortUiCancelHdMoviePause(void) {
    if (sHdMoviePause) ScenePauseClose(0);
}

/* 0 up, 1 down, 2 confirm, 3 back, 4 START (resume) */
static void ScenePauseKey(int key) {
    extern void PortMenuSoundClick(void);
    extern void PortMenuSoundDecide(int confirm);
    if (key == 0 || key == 1) {
        int next = key == 0 ? 0 : 1;
        if (sSceneStep == 0 && next == 1 && !sSceneSkippable)
            return;
        if (next != sSceneCursor) {
            sSceneCursor = next;
            PortMenuSoundClick();
        }
    } else if (key == 2) {
        PortMenuSoundDecide(1);
        if (sSceneStep == 0) {
            if (sSceneCursor == 0)
                ScenePauseClose(0);
            else {
                sSceneStep = 1;
                sSceneCursor = 1; /* "No" first: a skip is never one press away */
            }
        } else if (sSceneCursor == 0) {
            ScenePauseClose(1);
        } else {
            sSceneStep = 0;
            sSceneCursor = 1;
        }
    } else if (key == 3) {
        PortMenuSoundDecide(0);
        if (sSceneStep == 1) {
            sSceneStep = 0;
            sSceneCursor = 1;
        } else {
            ScenePauseClose(0);
        }
    } else if (key == 4 && sSceneStep == 0) {
        ScenePauseClose(0);
    }
}

static int ScenePauseEvent(const SDL_Event* ev) {
    int key = -1;
    if (ev->type == SDL_EVENT_KEY_DOWN && !ev->key.repeat) {
        int i;
        for (i = 0; i < 2; i++)
            if (gPortConfig.keys[PORT_ACT_START][i] != 0 && ev->key.key == (SDL_Keycode)gPortConfig.keys[PORT_ACT_START][i]
                && ev->key.key != SDLK_RETURN)
                key = 4;
        switch (ev->key.key) {
            case SDLK_UP: case SDLK_W: key = 0; break;
            case SDLK_DOWN: case SDLK_S: key = 1; break;
            case SDLK_RETURN: case SDLK_SPACE: case SDLK_X: case SDLK_K: key = 2; break;
            case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_Z: case SDLK_J: key = 3; break;
        }
    } else if (ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        switch (UiPadButton(ev)) {
            case SDL_GAMEPAD_BUTTON_DPAD_UP: key = 0; break;
            case SDL_GAMEPAD_BUTTON_DPAD_DOWN: key = 1; break;
            case SDL_GAMEPAD_BUTTON_SOUTH: key = 2; break;
            case SDL_GAMEPAD_BUTTON_EAST: key = 3; break;
            case SDL_GAMEPAD_BUTTON_START: key = 4; break;
        }
    }
    if (key >= 0)
        ScenePauseKey(key);
    return ev->type == SDL_EVENT_KEY_DOWN || ev->type == SDL_EVENT_KEY_UP ||
           ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || ev->type == SDL_EVENT_GAMEPAD_BUTTON_UP;
}

/* The panel's rectangle on the frame, kept for the presenter: it draws the panel again above the HD layers (an HD
   portrait, HD text or the black an HD scene ends on covered it, and the paused game looked hung: 23/10). */
static int sScenePauseRect[4];
int PortUiScenePauseRect(int r[4]) {
    if (!sScenePause)
        return 0;
    SDL_memcpy(r, sScenePauseRect, sizeof(sScenePauseRect));
    return r[2] > 0 && r[3] > 0;
}

static void DrawScenePause(int l, int width, int height) {
    {
        extern int gPortGalleryEvent;
        const char* route = SDL_getenv("KHCOM_GALLERY_NATIVE_PAUSE");
        if (route && (gPortGalleryEvent || SDL_getenv("KHCOM_SCENEPAUSE_SHOT"))) {
            int tick = ++sGalleryPauseHarnessTick, cancel = !SDL_strcmp(route, "cancel");
            if (tick == 10) ScenePauseKey(1);
            if (tick == 20) ScenePauseKey(2);
            if (tick == 30) ScenePauseKey(cancel ? 3 : 0);
            if (tick == 40) {
                ScenePauseKey(cancel ? 3 : 2);
                PortLog("scene gallery native pause test: %s", cancel ? "cancelled skip; resumed" : "skipped");
            }
        }
    }
    const char* title = sSceneStep == 0 ? sScenePauseTitle[l] : (sSceneMovie ? sMoviePauseAsk[l] : sScenePauseAsk[l]);
    const char* rows[2];
    int i, panelW, h = 22 + 2 * 16 + 6, x0, y0, y;
    for (i = 0; i < 2; i++)
        rows[i] = sSceneStep == 0 ? sScenePauseRows[i][l] : sScenePauseYesNo[i][l];
    if (sSceneStep == 0 && sSceneMovie)
        rows[1] = sMoviePauseSkip[l];
    panelW = SDL_max(TextWidth(title) + 16, SDL_max(TextWidth(rows[0]), TextWidth(rows[1])) + 48);
    panelW = SDL_min(SDL_max(panelW, 120), width - 8);
    x0 = (width - panelW) / 2;
    y0 = (height - h) / 2;
    Shade(0, 0, width, height, 0xFF000000u, 120); /* the paused scene stays behind */
    sScenePauseRect[0] = x0 - 2;
    sScenePauseRect[1] = y0 - 2;
    sScenePauseRect[2] = panelW + 4;
    sScenePauseRect[3] = h + 4;
    Fill(x0 - 2, y0 - 2, panelW + 4, h + 4, MENU_FRAME);
    Fill(x0, y0, panelW, h, MENU_PAPER);
    DrawText(title, x0 + 8, y0 + 4, MENU_RED_DARK, MENU_EDGE);
    Fill(x0 + 8, y0 + 17, panelW - 16, 1, MENU_GREY);
    for (i = 0, y = y0 + 22; i < 2; i++, y += 16) {
        int on = sSceneStep == 1 || i == 0 || sSceneSkippable;
        MenuBar(x0 + 8, y + 2, panelW - 16, i == sSceneCursor);
        DrawText(rows[i], x0 + 24, y, on ? MENU_INK : MENU_DIM, MENU_EDGE);
    }
}

/* 1 if PortUiDraw writes on the frame this time (port_main.c presents the PPU's frame without a copy otherwise):
   the options, the scene pause, the skip prompt or the title hint. Keep in step with PortUiDraw below. */
int PortUiDrawsOnFrame(void) {
    return sScenePause || sOpen || (sSkipPrompt && !sSkipOwnLayer) || sTitleHintFrames > 0 ||
           sSaveSignFrames > 0 || sTitleCreditFrames > 0;
}

/* The menu's last picture, and the one of the page it left: PortUiDraw melts that one into the new page. */
static uint32_t *sPageLast, *sPageFrom;
static int sPageLastSize, sPageFromSize, sPageLastW, sPageFromW;

static void PageKeep(void) {
    const int size = sFbW * sFbH;
    if (size != sPageLastSize) {
        SDL_free(sPageLast);
        sPageLast = SDL_malloc(size * sizeof(uint32_t));
        sPageLastSize = sPageLast ? size : 0;
    }
    if (sPageLast) SDL_memcpy(sPageLast, sFb, size * sizeof(uint32_t));
    sPageLastW = sFbW;
}

static void PageLeave(void) {
    uint32_t* p = sPageFrom;
    const int size = sPageFromSize;
    sPageFrom = sPageLast; sPageFromSize = sPageLastSize; sPageFromW = sPageLastW;
    sPageLast = p; sPageLastSize = size;
}

/* alpha of the page before, 0..256, in the four channels: the HD picture's hole in the canvas is kept */
static void PageMelt(int alpha) {
    const int size = sFbW * sFbH, keep = 256 - alpha;
    int i;
    if (!sPageFrom || sPageFromSize != size || sPageFromW != sFbW) return;
    for (i = 0; i < size; i++) {
        const uint32_t a = sPageFrom[i], b = sFb[i];
        if (a != b)
            sFb[i] = (((a & 0xFF00FFu) * alpha + (b & 0xFF00FFu) * keep) >> 8 & 0xFF00FFu) |
                     (((a >> 8 & 0xFF00FFu) * alpha + (b >> 8 & 0xFF00FFu) * keep) & 0xFF00FF00u);
    }
    ShadeGlyphs(0, 0, sFbW, sFbH, MENU_PAPER, alpha);
}

void PortUiDraw(uint32_t* frame, int width, int height) {
    extern int PortGameLook(void); /* port_main.c: the game has begun */
    extern void PortSceneGalleryPreviewPoll(void);
    PortSceneGalleryPreviewPoll();
    int l = Lang();
    int harnessShot = 0;
    ++sMenuLightDrawClock;
    QuitTrack();

    sHdUiCount = 0;
    /* the panels and the notices over the game (SELECT Options...); without an HD face, the cartridge's letters */
    sHdUiFrame = PortHdWordsOn() && PortPortableHdReady() ? frame : NULL;
#if defined(VERSION_JP) && defined(PORT_PS5_GUEST)
    sHdUiFrame = NULL; /* no Japanese HD face in these hosts (hdtext_ps5.c) */
#endif
    sHdArt[2] = 0;
    sFb = frame;
    sFbW = width;
    sFbH = height;
    if (sScenePause) {
        static int shotStep = -1;
        DrawScenePause(l, width, height);
        if (SDL_getenv("KHCOM_SCENEPAUSE_SHOT") && shotStep != sSceneStep * 2 + sSceneCursor) {
            shotStep = sSceneStep * 2 + sSceneCursor; /* harness: one shot per state */
            sHarnessTick = 100 + shotStep;
            HarnessOptionsShot(frame, width, height);
            {
                /* and the window as presented, every layer drawn: the panel must be on top of them */
                extern void PortHarnessShot(const char* name);
                char name[48];
                SDL_snprintf(name, sizeof(name), "scenepause_out_%d.bmp", shotStep);
                PortHarnessShot(name);
            }
        }
        return;
    }

    if (sTouchEdit) { /* the touch layout editor: its hint at the top; the buttons are the touch layer's */
        static const char* const hint[LANG_COUNT] = {
            "Drag the buttons where you want them", "Faites glisser les boutons où vous voulez",
            "Ziehe die Tasten an ihren Platz", "Trascina i tasti dove vuoi", "Arrastra los botones a donde quieras",
            "ボタンを好きな位置へドラッグ" };
        MenuButton(gPortScreen.originX + (GBA_SCREEN_W - TextWidth(hint[l])) / 2 - 9, gPortScreen.originY + 22, hint[l], 0);
        return;
    }
    if (!sOpen && sReturn > 0) {
        /* The presenter fades the complete output, including HUD/text layers. */
        sReturn--;
        HarnessFadeShot(width, height);
    }
    if (!sOpen) {
        if (sSkipPrompt && !sSkipOwnLayer)
            DrawSkipPrompt(l);
        if (sTitleCreditFrames > 0) {
            sTitleCreditFrames--;
            DrawTitleCredit();
        }
        if (sTitleHintFrames > 0) {
            sTitleHintFrames--;
            if (!gPortConfig.hideTitleHint) DrawTitleHint(l);
        }
        if (sSaveSignFrames > 0) {
            sSaveSignFrames--;
            if (!PortGameLook()) DrawSaveSign();
        }
        return;
    }

    if (sClosing > 0) {
        DrawMenu(l, width, height);
        Shade(0, 0, width, height, MENU_FADE_COLOR, FadeEase(MENU_FADE - sClosing + 1, MENU_FADE));
        HarnessFadeShot(width, height);
        if (--sClosing == 0) {
            extern void PortSceneGalleryPreviewCancel(void);
            PortSceneGalleryPreviewCancel();
            sOpen = 0;
            sReturn = MENU_FADE;
        }
        return;
    }
    if (sFade < MENU_FADE) { /* the game's picture to black */
        /* Keep the original scene canvas and presentation until fully black. */
        sFade++;
        HarnessFadeShot(width, height);
        return;
    }
    if (sFade >= MENU_FADE * 2) {
        harnessShot = sHarnessShotPending;
        sHarnessShotPending = 0;
    }
    DrawMenu(l, width, height);
    if (harnessShot && !SDL_getenv("KHCOM_OPTIONS_NO_SHOTS"))
        HarnessOptionsShot(frame, width, height);
    {
        /* another page (controls, achievements, scenes...): the page before melts into it, so what both have (the
           sheet, the picture) stays still */
        static int shownPage = -1, pageFade;
        if (sPage != shownPage) {
            pageFade = shownPage >= 0 && sFade >= MENU_FADE * 2 && !SDL_getenv("KHCOM_OPTIONS_SHOT") ? MENU_PAGE_FADE : 0;
            shownPage = sPage;
            if (pageFade > 0) PageLeave();
        }
        if (sFade < MENU_FADE * 2)
            pageFade = 0;
        if (pageFade > 0) {
            PageMelt(FadeEase(pageFade, MENU_PAGE_FADE + 1));
            pageFade--;
        }
        PageKeep();
    }
    if (sFade < MENU_FADE * 2) { /* the menu in from black */
        Shade(0, 0, width, height, MENU_FADE_COLOR, FadeEase(MENU_FADE * 2 - sFade, MENU_FADE + 1));
        sFade++;
        HarnessFadeShot(width, height);
    } else if (SDL_getenv("KHCOM_OPTIONS_HOLD") && ++sFade >= MENU_FADE * 2 + SDL_atoi(SDL_getenv("KHCOM_OPTIONS_HOLD"))) {
        Close();
    }
}
