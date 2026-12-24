static int sAchievementChoice, sAchievementScroll, sAchievementView;
static int sAchievementList; /* 0 official, 1 Re:CoM, 2 Rebel CoM, 3 Rebel Re:CoM (from Cheats), -n section n (ra_sections.h) */
int PortRebelEarned(int index);
int PortRecomActive(void);
/* The set's badges: assets/achievements/badges.png, one atlas (10 per row in
 * set order, 64x64), decoded once when the list is first shown. */
#include "../achievements/ra_sections.h"
#include <stdio.h>
#include <stdlib.h>
#include "../decompui/third_party/stb_image.h"
enum { kMenuRecomFrame = 97 }; /* the filigree's cell (recom_set.inc kRecomFrameCell) */
static unsigned char* sAchievementAtlas;
static int sAchievementAtlasRows, sAchievementAtlasTried;
static int AchievementAtlasReady(void) {
    if (!sAchievementAtlasTried) {
        int w, h, channels;
        sAchievementAtlasTried = 1;
        size_t size;
        void* file = PortLoadAsset("assets/achievements/badges.png", &size);
        sAchievementAtlas = file ? stbi_load_from_memory(file, (int)size, &w, &h, &channels, 4) : NULL;
        SDL_free(file);
        if (sAchievementAtlas && (w != 640 || h % 64)) { stbi_image_free(sAchievementAtlas); sAchievementAtlas = NULL; }
        sAchievementAtlasRows = sAchievementAtlas ? h / 64 : 0;
    }
    return sAchievementAtlas != NULL;
}

/* A badge at size x size (nearest), in colour or in grey; 0 when the atlas is missing. */
static int AchievementBadgeSmall(int index, int x, int y, int size, int grey) {
    int px, py;
    if (!AchievementAtlasReady() || index < 0 || index / 10 >= sAchievementAtlasRows)
        return 0;
    for (py = 0; py < size; ++py) for (px = 0; px < size; ++px) {
        const unsigned char* p = sAchievementAtlas +
            (((index / 10) * 64 + py * 64 / size) * 640 + (index % 10) * 64 + px * 64 / size) * 4;
        unsigned r = p[0], g = p[1], b = p[2];
        if (grey) r = g = b = ((r * 77 + g * 150 + b * 29) >> 8) / 2 + 40;
        Pixel(x + px, y + py, 0xFF000000u | r << 16 | g << 8 | b);
    }
    return 1;
}

static void AchievementMenuBadge(const PortAchievementInfo* info, int index, int x, int y) {
    int px, py;
    AchievementAtlasReady();
    if (!sAchievementAtlas || index < 0 || index / 10 >= sAchievementAtlasRows) {
        DrawText("?", x + 28, y + 24, MENU_DIM, MENU_PAPER);
        return;
    }
    for (py = 0; py < 64; ++py) for (px = 0; px < 64; ++px) {
        const unsigned char* p = sAchievementAtlas + (((index / 10) * 64 + py) * 640 + (index % 10) * 64 + px) * 4;
        unsigned r = p[0], g = p[1], b = p[2];
        if (info->state != 1) r = g = b = (r * 77 + g * 150 + b * 29) >> 8;
        Pixel(x + px, y + py, 0xFF000000u | r << 16 | g << 8 | b);
    }
    if ((sAchievementList > 0 || PortSectionIsRecom(-sAchievementList)) && kMenuRecomFrame / 10 < sAchievementAtlasRows) {
        /* the Re:CoM list's gold filigree around the badge: its cell drawn at 80 px (1.25x), solid where it shows */
        for (py = 0; py < 80; ++py) for (px = 0; px < 80; ++px) {
            const unsigned char* p = sAchievementAtlas +
                (((kMenuRecomFrame / 10) * 64 + py * 64 / 80) * 640 + (kMenuRecomFrame % 10) * 64 + px * 64 / 80) * 4;
            if (p[3] < 128) continue;
            if (sAchievementList >= 2) { /* Rebel mode: the same filigree in black, its light kept as dark greys */
                unsigned v = ((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8) / 4;
                Pixel(x - 8 + px, y - 8 + py, 0xFF000000u | v << 16 | v << 8 | v);
            } else {
                Pixel(x - 8 + px, y - 8 + py, 0xFF000000u | p[0] << 16 | p[1] << 8 | p[2]);
            }
        }
    }
}
/* Read-only, portable list inside Options. Account controls stay in launcher. */
/* the list shown, row i: its text and badge (-1 none) */
static int AchievementMenuCount(void) {
    if (sAchievementList < 0) return PortSectionListCount(-sAchievementList);
    return (sAchievementList == 1 || sAchievementList == 3) ? PortRecomListCount() : PortAchievementsListCount();
}
static int AchievementMenuGet(int i, PortAchievementInfo* info, int* badge) {
    if (sAchievementList < 0) return PortSectionListGet(-sAchievementList, i, info, badge);
    if (sAchievementList == 1) return PortRecomListGet(i, info, badge);
    if (sAchievementList >= 2) { /* the official set, as Rebel mode earned it */
        int ok = sAchievementList == 3 ? PortRebelRecomListGet(i, info, badge) : PortAchievementsListGet(i, info);
        if (badge && sAchievementList == 2) *badge = i;
        if (ok) {
            static const char* const kIn[6] = { "In Rebel mode: ", "En mode rebelle : ", "Im Rebellen-Modus: ",
                "In modalità ribelle: ", "En modo rebelde: ", "反逆モードで: " };
            char text[sizeof(info->description)];
            int l = Lang();
            if (l < 0 || l > 5) l = 0;
            SDL_snprintf(text, sizeof(text), "%s%s", kIn[l], info->description);
            SDL_strlcpy(info->description, text, sizeof(info->description));
            if (sAchievementList == 2) info->state = PortRebelEarned(i);
        }
        return ok;
    }
    if (badge) *badge = i;
    return PortAchievementsListGet(i, info);
}
static int AchievementMenuRows(int* indices, int* earned) {
    PortAchievementInfo info;
    int i, count = 0;
    *earned = 0;
    for (i = 0; i < AchievementMenuCount(); ++i) {
        if (!AchievementMenuGet(i, &info, NULL)) continue;
        *earned += info.state == 1;
        if ((sAchievementView == 1 && info.state != 0) || (sAchievementView == 2 && info.state != 1)) continue;
        indices[count++] = i;
    }
    return count;
}
static int sAchievementTriggerHeld[2];
static void AchievementMenuOpen(void) {
    PortAchievementsListRefresh();
    sPage = PAGE_ACHIEVEMENTS;
    sAchievementChoice = sAchievementScroll = sAchievementView = 0;
    sAchievementList = PortRecomActive() && PortRecomListCount() > 0; /* a Re:CoM game opens its own list */
    sAchievementTriggerHeld[0] = sAchievementTriggerHeld[1] = 0;
    sMenuLightStart = MenuLightNow();
}
static void RebelMenuOpen(void) {
    AchievementMenuOpen();
    sAchievementList = PortRecomActive() && PortRecomListCount() > 0 ? 3 : 2;
}
static int AchievementMenuInput(const SDL_Event* ev) {
    int move = 0, filter = 0, back = 0, list = 0, indices[256], earned, count;
    if (ev->type == SDL_EVENT_KEY_DOWN) {
        switch (ev->key.key) {
        case SDLK_UP: case SDLK_W: move = -1; break;
        case SDLK_DOWN: case SDLK_S: move = 1; break;
        case SDLK_LEFT: case SDLK_A: move = -5; break;
        case SDLK_RIGHT: case SDLK_D: move = 5; break;
        case SDLK_Q: case SDLK_PAGEUP: filter = -1; break;
        case SDLK_E: case SDLK_PAGEDOWN: filter = 1; break;
        case SDLK_TAB: case SDLK_X: list = 1; break;
        case SDLK_ESCAPE: case SDLK_BACKSPACE: case SDLK_F1: case SDLK_Z: case SDLK_J: back = !ev->key.repeat; break;
        }
    } else if (ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        switch (UiPadButton(ev)) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: move = -1; break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: move = 1; break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: move = -5; break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: move = 5; break;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: filter = -1; break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: filter = 1; break;
        case SDL_GAMEPAD_BUTTON_NORTH: list = 1; break;
        case SDL_GAMEPAD_BUTTON_EAST: back = 1; break;
        case SDL_GAMEPAD_BUTTON_START: case SDL_GAMEPAD_BUTTON_BACK: case SDL_GAMEPAD_BUTTON_GUIDE: Close(); return 1;
        }
    } else if (ev->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (ev->gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ||
                                                             ev->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) {
        /* L2 / R2 change the list too (user 25/10): once per press */
        int t = ev->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, was = sAchievementTriggerHeld[t];
        sAchievementTriggerHeld[t] = KhPadAxisHeld(ev->gaxis.value, 0, was);
        if (sAchievementTriggerHeld[t] && !was) list = t ? 1 : -1;
    }
    if (back && sAchievementList >= 2) { sPage = PAGE_CHEATS; sCursor = ITEM_CHEAT_REBEL_LIST; sScroll = 0; return 1; }
    if (back) { sPage = PAGE_MAIN; sCursor = ITEM_ACHIEVEMENTS_MENU; sScroll = 0; return 1; }
    if (list && PortRecomListCount() > 0) {
        sAchievementList = PortAchievementListStep(sAchievementList, list);
        sAchievementChoice = sAchievementScroll = 0;
    }
    if (filter) { sAchievementView = Wrap(sAchievementView + filter, 3); sAchievementChoice = sAchievementScroll = 0; }
    count = AchievementMenuRows(indices, &earned);
    if (move && count) {
        /* single steps wrap; a 5-row jump stops at the first or last row */
        if (move == 1 || move == -1) sAchievementChoice = Wrap(sAchievementChoice + move, count);
        else sAchievementChoice = SDL_clamp(sAchievementChoice + move, 0, count - 1);
    }
    if (move || filter || list) sMenuLightStart = MenuLightNow();
    return 1;
}
/* KHCOM_ACHIEVEMENT_AUDIT=1: every list in every language of this build, measured as the menu and the notice draw it.
   A letter the font lacks, a title cut in its row or a description past its box goes to the log. */
static int AuditMissing(const char* text) {
    int missing = 0;
    while (*text) {
        const char* at = text;
        int c = NextChar(&text);
        if (c & UI_ICON) continue;
#ifdef VERSION_JP
        if (c & JP_CHAR) {
            const uint8_t* tiles;
            if (c != (JP_CHAR | 0x3000) && !JpGlyphFrame(PortCodepointToSjis((unsigned)(c & 0xffff)), &tiles)) {
                ++missing;
                PortLog("achievement audit: no glyph U+%04X", (unsigned)(c & 0xffff));
            }
            continue;
        }
#endif
        missing += (c == '?' && *at != '?') || (c > ' ' && (!gMsgLatinFontFrames[c & 255] || !*(const uint16_t*)gMsgLatinFontFrames[c & 255] || !GlyphWidth(c)));
    }
    return missing;
}
static void AchievementAudit(int titleRoom, int width, int height, int badgeY, int badgeX, int x) {
    extern int PortAchievementToastWrap(const char* text, int width, char lines[][256], int max);
    int section, i, l, texts = 0, faults = 0, toast = SDL_min(256, width * 2 - 16);
#ifdef VERSION_JP
    int first = 5, last = 5;
#else
    int first = 0, last = 4;
#endif
    for (section = 0; section < KH_SECTION_COUNT; ++section) {
        const KhRaSection* s = KhSectionAt(section);
        int frame = section ? 8 : 0;
        for (i = 0; s->set && i < s->count; ++i) for (l = first; l <= last; ++l) {
            const char* title = KhOfficialText(&s->set[i], l, 0), *detail = KhOfficialText(&s->set[i], l, 1);
            int missing = AuditMissing(title) + AuditMissing(detail), wide = TextWidth(title) - titleRoom;
            int lines = DrawWrapped(detail, 0, 0, badgeX - frame * 2 - 8 - x, 0, 0), notice = PortAchievementToastWrap(detail, toast - 60, NULL, 99),
                names = PortAchievementToastWrap(title, toast - 60, NULL, 99);
            int english = l && !SDL_strcmp(detail, KhOfficialText(&s->set[i], 0, 1));
            ++texts;
            if (missing || wide > 0 || lines * 11 > height - HELP_BAR - 2 - (badgeY - frame) || notice > 6 || names > 2 || english) {
                ++faults;
                PortLog("achievement audit: set %u id %u lang %d: missing %d, title over %d, lines %d, notice lines %d and title %d, english %d: %s",
                    (unsigned)s->raId, (unsigned)s->set[i].id, l, missing, wide, lines, notice, names, english, title);
            }
        }
    }
    PortLog("achievement audit: %d texts, %d faults, menu %dx%d, title room %d, notice %d", texts, faults, width, height, titleRoom, toast);
}
static void AchievementMenuText(const char* text, int x, int y, int right, uint32_t colour, uint32_t edge) {
    DrawClipped(text, x, y, right, colour, edge);
}
static void DrawAchievementMenu(int l, int width, int height) {
    static const char* const kFilters[3][LANG_COUNT] = {
        { "All", "Tous", "Alle", "Tutti", "Todos", "すべて" },
        { "Still to earn", "À obtenir", "Noch offen", "Da ottenere", "Por conseguir", "まだ" },
        { "Earned", "Obtenus", "Erhalten", "Ottenuti", "Conseguidos", "クリア" } };
    static const char* const kStates[2][LANG_COUNT] = {
        { "Not yet", "Pas encore", "Noch nicht", "Non ancora", "Pendiente", "まだ" },
        { "Earned", "Obtenu", "Erhalten", "Ottenuto", "Conseguido", "クリア" } };
    static const char* const kLists[4][LANG_COUNT] = {
        { "Chain of Memories", "Chain of Memories", "Chain of Memories", "Chain of Memories", "Chain of Memories", "Chain of Memories" },
        { "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories" },
        { "Rebel mode: CoM", "Mode rebelle : CoM", "Rebellen-Modus: CoM", "Modalità ribelle: CoM", "Modo rebelde: CoM", "反逆モード: CoM" },
        { "Rebel mode: Re:CoM", "Mode rebelle : Re:CoM", "Rebellen-Modus: Re:CoM", "Modalità ribelle: Re:CoM", "Modo rebelde: Re:CoM", "反逆モード: Re:CoM" } };
    static const char* const kEmpty[LANG_COUNT] = { "None here", "Aucun ici", "Hier keine", "Nessuno qui", "No hay ninguno", "ありません" };
    static const char* const kHelp[LANG_COUNT] = { B_UD " Select   " B_NO " Back", B_UD " Choisir   " B_NO " Retour",
        B_UD " Wählen   " B_NO " Zurück", B_UD " Scegli   " B_NO " Indietro", B_UD " Elegir   " B_NO " Volver",
        B_UD " 選択   " B_NO " 戻る" };
    static const char* const kNoteCheats[LANG_COUNT] = { "Earned with cheats: they stay on this device.",
        "Obtenus avec des codes : ils restent sur cet appareil.", "Mit Cheats erhalten: Sie bleiben auf diesem Gerät.",
        "Ottenuti con i trucchi: restano su questo dispositivo.", "Con trucos: se quedan en este equipo.",
        "チートつき。このきかいだけにのこります。" };
    static const char* const kNoteRecom[LANG_COUNT] = { "From Re:CoM games: they stay on this device.",
        "Des parties Re:CoM : ils restent sur cet appareil.", "Aus Re:CoM-Spielen: Sie bleiben auf diesem Gerät.",
        "Delle partite Re:CoM: restano su questo dispositivo.", "De partidas Re:CoM: se quedan en este equipo.",
        "Re:CoMのもの。このきかいだけにのこります。" };
#ifdef VERSION_EU
    static const char* const kNoteSet[LANG_COUNT] = { "Earned as you play, with or without a RetroAchievements account.",
        "Obtenus en jouant, avec ou sans compte RetroAchievements.", "Beim Spielen erhalten, mit oder ohne RetroAchievements-Konto.",
        "Si ottengono giocando, con o senza account RetroAchievements.", "Se consiguen al jugar, con o sin cuenta de RetroAchievements.",
        "あそぶともらえます。" };
#else
    static const char* const kNoteSet[LANG_COUNT] = { "The official set is for the European version.",
        "La liste officielle est celle de la version européenne.", "Die offizielle Liste gilt für die europäische Version.",
        "La lista ufficiale è per la versione europea.", "La lista oficial es de la versión europea.",
        "こうしきのリストはヨーロッパばんのものです。" };
#endif
    int indices[256], earned, count = AchievementMenuRows(indices, &earned), game = GameLook(), lists = PortRecomListCount() > 0;
    int x = game ? 22 : 10, right = width - (game ? 8 : 10), pitch = game ? ROW_PITCH : 16, above = game ? ROW_ABOVE : 0;
    int inset = game ? ROW_INSET : 4, line1 = game ? 18 : MENU_TOP + 2, line2 = line1 + 13, top = line2 + (game ? 19 : 15);
    /* the badge at the bottom right, over the help's line; the other lists' badges carry a frame eight pixels wider */
    int frame = sAchievementList > 0 || PortSectionIsRecom(-sAchievementList) ? 8 : 0, badgeX = right - 64 - frame, badgeY = height - HELP_BAR - 3 - 64 - frame;
    int rows = SDL_max(1, (badgeY - frame - 3 - (top - above) + (pitch - 16)) / pitch), i, y;
    PortAchievementInfo info;
    char text[160];
    if (game) GameBackdrop(width, height, 14 + TextWidth(sLabels[ITEM_ACHIEVEMENTS_MENU][l]));
    else Fill(0, 0, width, height, MENU_PAPER);
    DrawText(sLabels[ITEM_ACHIEVEMENTS_MENU][l], game ? 8 : x, MENU_TITLE_Y, MENU_INK, MENU_EDGE);
    /* which list and which of its rows: each between the two buttons that change it */
    SDL_snprintf(text, sizeof(text), lists ? B_L2 " %s " B_R2 : "%s", sAchievementList < 0 ? PortSectionName(-sAchievementList, l) : kLists[sAchievementList][l]);
    DrawText(text, x, line1, MENU_INK, MENU_EDGE);
    SDL_snprintf(text, sizeof(text), B_L1 " %s " B_R1, kFilters[sAchievementView][l]);
    DrawText(text, x, line2, MENU_INK, MENU_EDGE);
    SDL_snprintf(text, sizeof(text), "%d/%d", earned, AchievementMenuCount());
    DrawText(text, right - inset - TextWidth(text), line2, MENU_RED_DARK, MENU_EDGE);
    if (sAchievementChoice >= count) sAchievementChoice = SDL_max(0, count - 1);
    if (sAchievementChoice < sAchievementScroll) sAchievementScroll = sAchievementChoice;
    if (sAchievementChoice >= sAchievementScroll + rows) sAchievementScroll = sAchievementChoice - rows + 1;
    if (game && sAchievementScroll > 0) MiniArrow(width - 14, 2, 0, MENU_RED_DARK);
    if (game && sAchievementScroll + rows < count) MiniArrow(width - 14, height - 9, 1, MENU_RED_DARK);
    {
        static int audited;
        if (!audited && SDL_getenv("KHCOM_ACHIEVEMENT_AUDIT")) {
            audited = 1;
            for (i = 0; i < 2; ++i) { /* as it is now, and the handheld's 320x240 */
                int w = i ? 320 : width, h = i ? 240 : height, r = right - width + w;
                AchievementAudit(r - inset - SDL_max(TextWidth(kStates[0][l]), TextWidth(kStates[1][l])) - 8 - (x + 16), w, h,
                                 h - HELP_BAR - 3 - 64, r - 64, x);
            }
        }
    }
    for (i = sAchievementScroll, y = top; i < count && i < sAchievementScroll + rows; ++i, y += pitch) {
        int selected = i == sAchievementChoice, on, stateX;
        const char* state;
        AchievementMenuGet(indices[i], &info, NULL);
        on = info.state == 1;
        state = kStates[info.state != 0][l];
        MenuBar(x, y, right - x, selected);
        if (!game) /* a filled red mark denotes earned; grey remains locked/unknown */
            Fill(x + 2, y + 1, 7, 7, on ? MENU_RED : MENU_GREY);
        stateX = right - inset - TextWidth(state);
        DrawText(state, stateX, y - 2, on && !(game && selected) ? MENU_RED_DARK : RowInk(selected, on), RowEdge(selected));
        AchievementMenuText(info.title, x + 16, y - 2, stateX - 8, RowInk(selected, on), RowEdge(selected));
    }
    if (!count) DrawText(kEmpty[l], x + 16, top, MENU_DIM, MENU_PAPER);
    if (count) {
        const char* note = sAchievementList < 0 ? PortSectionNote(-sAchievementList, l) : sAchievementList >= 2 ? kNoteCheats[l] : sAchievementList ? kNoteRecom[l] : kNoteSet[l];
        int badge, room = badgeX - frame - 8 - x, noteH, textH;
        AchievementMenuGet(indices[sAchievementChoice], &info, &badge);
        AchievementMenuBadge(&info, badge, badgeX, badgeY);
        textH = DrawWrapped(info.description, x, badgeY, room, MENU_INK, 1) * 11;
        noteH = DrawWrapped(note, 0, 0, room, 0, 0) * 11;
        if (textH + noteH <= height - HELP_BAR - 2 - badgeY)
            DrawWrapped(note, x, height - HELP_BAR - 2 - noteH, room, MENU_DIM, 1);
    }
    DrawHelp(kHelp[l], x, width, height);
}
