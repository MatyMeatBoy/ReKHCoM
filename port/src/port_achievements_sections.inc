/* The lists of achievements/ra_sections.h beyond the first two, for port_achievements.c:
 *  - the mark of the game being played: was it seen from New Game on, which version, its lowest difficulty, whether
 *    anything spoiled it. Kept beside the saves in achievements_runs.dat (never inside them), by a print of the saved
 *    game. A game without its mark proves nothing: special lists stay pending for it;
 *  - the sets' own triggers on this cartridge's memory (40413) and our rules for the PS2 sets, whose triggers read
 *    another console's memory. Only local; nothing here is sent anywhere.
 * A list without data costs nothing: none of it is shown or checked. */
#include "../achievements/ra_sections.h"

/* ---- the mark of the game -------------------------------------------------------------------------------------- */
static KhRun sRun;
static int sRunFresh; /* a game was just loaded or begun: what it already proves is kept without a notice */
static KhRunStore sRunStore;
static int sRunStoreLoaded;

static KhRunStore* RunStore(void) {
    if (!sRunStoreLoaded) {
        sRunStoreLoaded = 1;
        KhRunsLoad(&sRunStore, PortConfigPath("achievements_runs.dat"));
    }
    return &sRunStore;
}

/* What the cartridge's save keeps as it is, the same just after saving and just after loading. */
static uint64_t RunPrint(void) {
    uint64_t print = KhRunPrint(0, &gGameState.progression, sizeof(gGameState.progression));
    print = KhRunPrint(print, &gGameState.playTime, sizeof(gGameState.playTime));
    return KhRunPrint(print, &gGameState.availableWorlds, sizeof(gGameState.availableWorlds));
}

/* port_ps2qol.c: New Game, once its version and difficulty are chosen. */
void PortRunStarted(int recom, int rank) {
    sRun.flags = KH_RUN_STARTED | (recom ? KH_RUN_RECOM : 0);
    sRun.rank = rank;
    sRunFresh = 1;
}

/* port_ps2qol.c: the game was written to a save file, or read from one. */
void PortRunSaved(void) {
    uint64_t print = RunPrint();
    if (sInvalidated) sRun.flags |= KH_RUN_BROKEN;
    if (!sRun.flags && !KhRunFind(RunStore(), print).flags) return; /* nothing is known of it */
    KhRunPut(RunStore(), print, &sRun);
    if (!KhRunsSave(RunStore(), PortConfigPath("achievements_runs.dat")))
        PortLog("achievements: could not save the mark of this game");
}
void PortRunLoaded(void) {
    sRun = KhRunFind(RunStore(), RunPrint());
    sRunFresh = 1;
    PortLog("achievements: this game %s (mark %u, rank %d)",
            sRun.flags & KH_RUN_STARTED ? "is known since New Game" : "cannot prove how it was played", sRun.flags, sRun.rank);
}

static void RunFrame(void) {
    extern int PortRecomRankNow(void);
    static Mode* last;
    if (gCurrentMode == &gModeTitle && last != &gModeTitle) { /* only on the way in: Resume loads from the title itself */
        sRun.flags = 0;
        sRun.rank = 0;
    }
    last = gCurrentMode;
    if (!sRun.flags) return;
    if (sInvalidated) sRun.flags |= KH_RUN_BROKEN; /* cheats, save states, rematches, an edited save */
    if (sRun.flags & KH_RUN_RECOM) sRun.rank = SDL_min(sRun.rank, PortRecomRankNow());
}

/* ---- the lists ------------------------------------------------------------------------------------------------- */
#ifdef KH_OFFLINE_EVAL
extern Mode gModeEvent, gModeMapFix;
int PortBattleId(void);                       /* mode_battle.c */
unsigned PortFloorFlags(int floor, int* world); /* map_runtime.c */

typedef struct SectionProgress {
    KhSectionState state;
    char path[1200];
    rc_runtime_t runtime;
    int ready, counting;
    uint64_t notices[(KH_SECTION_MAX + 63) / 64];
} SectionProgress;
static SectionProgress sSection[KH_SECTION_COUNT][2]; /* normal, Rebel */
static int sSectionNow, sSectionBank;                 /* the one a trigger belongs to */
static int sWonBattle = -1, sStoryEnd = -1;           /* what happened since the last frame */

static int SectionChecked(int section) {
    const KhRaSection* s = KhSectionAt(section);
    return (s->evaluator == KH_EVAL_TRIGGERS || s->evaluator == KH_EVAL_RULES) && KhSectionVisible(section);
}

static void SectionSave(int section, int bank) {
    SectionProgress* p = &sSection[section][bank];
    if (!KhSectionSave(section, &p->state, p->path)) PortLog("achievements: could not save progress of a list");
#ifdef __EMSCRIPTEN__
    else EM_ASM({ if (Module.persistSoon) Module.persistSoon(); });
#endif
}

static void SectionUnlock(int section, int bank, int index, int notice) {
    SectionProgress* p = &sSection[section][bank];
    uint64_t now = 1;
#ifdef KH_WALL_CLOCK
    now = (uint64_t)time(NULL);
#endif
    p->state.when[index] = now ? now : 1;
    if (notice) p->notices[index / 64] |= 1ull << (index % 64);
    PortLog("achievement: %s%u/%u %s", bank ? "rebel " : "", (unsigned)KhSectionAt(section)->raId,
            (unsigned)KhSectionAt(section)->set[index].id, notice ? "unlocked" : "already earned by this game");
}

static void SectionEvent(const rc_runtime_event_t* event) {
    const KhRaSection* s = KhSectionAt(sSectionNow);
    SectionProgress* p = &sSection[sSectionNow][sSectionBank];
    int i;
    if (event->type != RC_RUNTIME_EVENT_ACHIEVEMENT_TRIGGERED) return;
    rc_runtime_deactivate_achievement(&p->runtime, event->id);
    for (i = 0; i < s->count; ++i)
        if (s->set[i].id == event->id && !p->state.when[i]) {
            SectionUnlock(sSectionNow, sSectionBank, i, 1);
            SectionSave(sSectionNow, sSectionBank);
        }
}

static void SectionsInit(void) {
    int n, bank, i;
    for (n = 0; n < KH_SECTION_COUNT; ++n) {
        const KhRaSection* s = KhSectionAt(n);
        if (!SectionChecked(n)) continue;
        for (bank = 0; bank < (s->rebelFile ? 2 : 1); ++bank) {
            SectionProgress* p = &sSection[n][bank];
            snprintf(p->path, sizeof(p->path), "%s", PortConfigPath(bank ? s->rebelFile : s->file));
            KhSectionLoad(n, &p->state, p->path);
            if (s->evaluator != KH_EVAL_TRIGGERS) continue;
            rc_runtime_init(&p->runtime);
            for (i = 0; i < s->count; ++i)
                if (!p->state.when[i] &&
                    rc_runtime_activate_achievement(&p->runtime, s->set[i].id, s->set[i].definition, NULL, 0) == RC_OK)
                    p->ready++;
        }
        PortLog("achievements: list %u, %d achievements", (unsigned)s->raId, s->count);
    }
}

u8 PortJiminyPageComplete(u32 page); /* mode_jiminy.c */
static int RuleRange(const KhRaRule* r, u8 (*has)(u32)) {
    int i;
    for (i = r->a; i <= r->b; ++i)
        if (!has((u32)i)) return 0;
    return 1;
}

/* Is it so now? Events are true only on the frame after they happened. */
static int RuleHolds(const KhRaRule* r) {
    int riku = (gGameState.flags & GAME_FLAG_RIKU) != 0, i, n, world;
    if (r->who >= 0 && r->who != riku) return 0;
    switch (r->kind) {
    case KH_RULE_BOSS: return sWonBattle >= 0 && sWonBattle == r->a;
    case KH_RULE_STORY: return sStoryEnd >= 0 && sStoryEnd == r->a;
    case KH_RULE_SCENE: return PortEventId() == r->a;
    case KH_RULE_WORLD:
        for (i = 0; i < 13; ++i)
            if ((PortFloorFlags(i, &world) & (FLOOR_FLAG_EXIT_UNLOCKED | FLOOR_FLAG_CLEARED)) && world == r->a) return 1;
        return 0;
    case KH_RULE_FLOOR: return (PortFloorFlags(r->a, &world) & FLOOR_FLAG_CLEARED) != 0;
    case KH_RULE_LEVEL: return gGameState.progression.level >= r->a;
    case KH_RULE_MAXHP: return gGameState.progression.maxHp >= r->a;
    case KH_RULE_CP: return gGameState.progression.cp >= r->a;
    case KH_RULE_JOURNAL: return RuleRange(r, IsJiminyFlagSet);
    case KH_RULE_SLEIGHT: return RuleRange(r, IsStockLearned);
    case KH_RULE_SLEIGHTS:
        for (i = n = 0; i <= LEARNED_STOCK_SLEIGHT_68; ++i) n += IsStockLearned((u32)i) != 0;
        return n >= r->a;
    case KH_RULE_CARD_KIND:
        for (i = r->a; i <= r->b; ++i)
            if (!IsCardKindObtained(i)) return 0;
        return 1;
    case KH_RULE_JOURNAL_PAGES: return RuleRange(r, PortJiminyPageComplete);
    case KH_RULE_FRIEND: return (gGameState.progression.friendFlags & r->a) == r->a;
    }
    return 0;
}

static void SectionRules(int section, int bank) {
    const KhRaSection* s = KhSectionAt(section);
    SectionProgress* p = &sSection[section][bank];
    int i, level = gGameState.progression.level, changed = 0;
    KhRun run = sRun;
    if (bank) run.flags &= ~KH_RUN_BROKEN; /* the Rebel list is the one earned with cheats */
    if (level < 1 || !KhRunMeets(&run, s->need, level)) return;
    for (i = 0; i < s->count; ++i) {
        const KhRaRule* r = &s->rules[i];
        if (p->state.when[i]) continue;
        if (!KH_RULE_IS_EVENT(r->kind) && !sRunFresh && (sPreviewFrame & 15)) continue; /* four times a second is enough */
        if (s->need & KH_NEED_START) {
            if (!KhRunMeetsRule(&run, r, level)) continue;
        } else if ((r->maxLevel && level > r->maxLevel) || (r->minRank && PortRecomRunRank() < r->minRank)) {
            continue; /* the save itself keeps its lowest difficulty (port_ps2qol.c): games from before the mark count too */
        }
        if (!RuleHolds(r)) continue;
        SectionUnlock(section, bank, i, !sRunFresh || KH_RULE_IS_EVENT(r->kind));
        changed = 1;
    }
    if (changed) SectionSave(section, bank);
}

static void SectionTriggers(int section, int bank, int counts) {
    SectionProgress* p = &sSection[section][bank];
    if (!p->ready) return;
    if (!counts || !KhRunMeets(&sRun, KhSectionAt(section)->need, gGameState.progression.level)) {
        if (p->counting) rc_runtime_reset(&p->runtime); /* nothing counted so far may serve another game */
        p->counting = 0;
        return;
    }
    p->counting = 1;
    sSectionNow = section;
    sSectionBank = bank;
    rc_runtime_do_frame(&p->runtime, SectionEvent, OfflinePeek, NULL, NULL);
}

/* A battle is won when the game goes from it to a scene or the map (ExitBattle) without its own "not won" mark (lost,
   fled); Continue, the title or a reset are none. Asked once the next screen is up. */
static void SectionBattleFrame(void) {
    static int fought = -1, ended;
    int now = PortBattleId();
    if (now >= 0) {
        fought = now;
        ended = 0;
    } else if (fought >= 0) {
        ended = 1;
    }
    if (!ended || gCurrentMode == &gModeBattle) return;
    if ((gCurrentMode == &gModeEvent || gCurrentMode == &gModeMapFld || gCurrentMode == &gModeMapFix) &&
        !(gGameState.flags & GAME_FLAG_BATTLE_NOT_WON))
        sWonBattle = fought;
    fought = -1;
    ended = 0;
}

/* credits: 4 Sora's story, 5 Reverse/Rebirth (PortAchievementsMovie) */
static void SectionStoryEnded(int movieId) {
    sStoryEnd = movieId - 4;
}

static void SectionsFrame(int evaluate, int rebel, int recom) {
    int n;
    SectionBattleFrame();
    for (n = 0; n < KH_SECTION_COUNT; ++n) {
        const KhRaSection* s = KhSectionAt(n);
        int mine = (s->mode == KH_MODE_RECOM) == (recom != 0);
        if (!SectionChecked(n)) continue;
        if (s->evaluator == KH_EVAL_TRIGGERS) SectionTriggers(n, 0, mine && evaluate);
        else if (mine && sStarted && evaluate) SectionRules(n, 0);
        else if (mine && sStarted && rebel && s->rebelFile) SectionRules(n, 1);
    }
    if (sStarted) sRunFresh = 0;
    sWonBattle = sStoryEnd = -1;
}

static void SectionsNoticesFrame(void) {
    static const char* const kLabel[6] = { "ACHIEVEMENT UNLOCKED", "SUCCÈS DÉBLOQUÉ", "ERFOLG FREIGESCHALTET",
        "OBIETTIVO SBLOCCATO", "LOGRO DESBLOQUEADO", "実績解除" };
    static const char* const kRebelLabel[6] = { "REBEL RE:COM", "RE:COM REBELLE", "REBEL RE:COM", "RE:COM RIBELLE",
        "RE:COM REBELDE", "反逆 Re:CoM" };
    int n, bank, i, l = ACHIEVEMENT_TEXT_LANGUAGE;
    if (l < 0 || l > 5) l = 0;
    for (n = 0; n < KH_SECTION_COUNT; ++n) {
        const KhRaSection* s = KhSectionAt(n);
        if (!SectionChecked(n)) continue;
        for (bank = 0; bank < 2; ++bank)
            for (i = 0; i < s->count; ++i) {
                uint64_t bit = 1ull << (i % 64);
                if (!(sSection[n][bank].notices[i / 64] & bit)) continue;
                sSection[n][bank].notices[i / 64] &= ~bit;
                PortAchievementToast(KhOfficialText(&s->set[i], l, 0), KhOfficialText(&s->set[i], l, 1),
                                     bank ? kRebelLabel[l] : kLabel[l],
                                     (s->cell + i) | (s->mode == KH_MODE_RECOM ? 0x10000 /* TOAST_FRAMED */ : 0));
            }
    }
}

static int SectionUnlocked(int section, int bank, int index) {
    return index >= 0 && index < KH_SECTION_MAX && sSection[section][bank].state.when[index] != 0;
}
#endif
