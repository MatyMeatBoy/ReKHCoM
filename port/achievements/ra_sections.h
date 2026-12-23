/* The achievement lists the game shows, one section each: which RetroAchievements set it is, the version of the game
 * it belongs to, how it is checked and where its progress is kept. The table is in ra_sections.inc (part of
 * offline_achievements.c, so every build that has the official set has it too). A set without data (its file in
 * ra_sets/ says COUNT 0) is not shown and nothing of it runs. Everything but 768 is local: never sent anywhere. */
#ifndef KH_RA_SECTIONS_H
#define KH_RA_SECTIONS_H
#include "offline_achievements.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { KH_SECTION_768, KH_SECTION_40413, KH_SECTION_RECOM_OWN, KH_SECTION_19290, KH_SECTION_25006, KH_SECTION_21479,
       KH_SECTION_COUNT };
enum { KH_MODE_GBA, KH_MODE_RECOM };
enum {
    KH_EVAL_OFFICIAL,  /* port_achievements.c: the set's own triggers, also online */
    KH_EVAL_RECOM_OWN, /* port_achievements_recom.inc: the 90 again and the mode's own; until 19290 has data */
    KH_EVAL_TRIGGERS,  /* the set's own triggers on this cartridge's memory, local */
    KH_EVAL_RULES      /* a PS2 set: our rules (ra_rules/<id>.json), its triggers read another console's memory */
};

/* What a special game must have kept since its New Game (see KhRunMeets). */
enum {
    KH_NEED_START = 1,     /* seen from New Game on, without cheats, save states or an edited save */
    KH_NEED_GBA = 2,       /* the original version */
    KH_NEED_RECOM = 4,     /* the Re:CoM version */
    KH_NEED_LEVEL1 = 8,    /* still level 1 (a level never goes down) */
    KH_NEED_PROUD = 16,    /* never below Proud */
    KH_NEED_UNDECIDED = 32 /* the set's own conditions are not read yet: nothing can count */
};

/* One rule: what is checked, with up to two numbers. ra_rules/<id>.json names them; gen_ra_section.py writes them. */
enum KhRuleKind {
    KH_RULE_NONE,
    /* events: they count when they happen */
    KH_RULE_BOSS,      /* a: battle id won */
    KH_RULE_STORY,     /* a: 0 Sora's credits, 1 Reverse/Rebirth's */
    KH_RULE_SCENE,     /* a: event id shown */
    /* state: a loaded game can prove them (then they are kept without a notice) */
    KH_RULE_WORLD,     /* a: world whose story is done */
    KH_RULE_FLOOR,     /* a: floor (0 is the first) left behind */
    KH_RULE_LEVEL,     /* a: at least */
    KH_RULE_MAXHP,     /* a: at least */
    KH_RULE_CP,        /* a: at least */
    KH_RULE_JOURNAL,   /* a..b: every journal record in the range */
    KH_RULE_SLEIGHT,   /* a..b: every sleight in the range learned */
    KH_RULE_SLEIGHTS,  /* a: at least that many sleights learned */
    KH_RULE_CARD_KIND, /* a..b: every kind of card in the range obtained */
    KH_RULE_FRIEND,    /* a: friend flags, all of them */
    KH_RULE_JOURNAL_PAGES, /* a..b: every page of the journal in the range complete (mode_jiminy.c, sJiminyEntries) */
    KH_RULE_KINDS
};
#define KH_RULE_IS_EVENT(kind) ((kind) >= KH_RULE_BOSS && (kind) <= KH_RULE_SCENE)
typedef struct KhRaRule {
    int kind, a, b;
    int who;      /* 0 Sora's story, 1 Riku's, -1 either */
    int minRank;  /* 0 any difficulty, 1 Standard or higher since New Game, 2 Proud */
    int maxLevel; /* 0 any, else the highest level it still counts at */
} KhRaRule;

typedef struct KhRaSection {
    uint32_t raId; /* 0: not a RetroAchievements set */
    const char* name[6]; /* en, fr, de, it, es, ja */
    const char* note[6]; /* what counts, one line */
    const char* authors;
    int mode, evaluator, count, cell; /* cell: its first badge in the atlas */
    const KhOfficialAchievement* set;
    const KhRaRule* rules;
    const char *file, *rebelFile; /* progress, in the data folder; NULL: no Rebel list */
    unsigned need;
} KhRaSection;

const KhRaSection* KhSectionAt(int section);
int KhSectionVisible(int section);
int KhRecomOwnRetired(void); /* 19290 has data: it replaces the Re:CoM list of before (its files stay) */

#define KH_SECTION_MAX 256
typedef struct KhSectionState {
    uint64_t when[KH_SECTION_MAX]; /* by index in the section; 0 locked, else the unlock time (1 if unknown) */
} KhSectionState;
int KhSectionLoad(int section, KhSectionState* state, const char* path);
int KhSectionSave(int section, const KhSectionState* state, const char* path);

/* ---- the mark of a game: what is known of it since its New Game ------------------------------------------------ */
enum { KH_RUN_STARTED = 1, KH_RUN_RECOM = 2, KH_RUN_BROKEN = 4 };
typedef struct KhRun {
    unsigned flags; /* 0: a game from before this mark, or from elsewhere: nothing can be proved */
    int rank;       /* the lowest difficulty so far: 0 Beginner, 1 Standard, 2 Proud */
} KhRun;
int KhRunMeets(const KhRun* run, unsigned need, int level);
/* rank and level limits of one rule */
int KhRunMeetsRule(const KhRun* run, const KhRaRule* rule, int level);

/* achievements_runs.dat: "KHRUN1", then "<print> <flags> <rank>" per save, oldest first. The print is made from the
 * saved game itself, so the mark follows a copy or an older save and never passes to another game. */
#define KH_RUNS_MAX 512
typedef struct KhRunStore {
    int count;
    struct { uint64_t print; KhRun run; } at[KH_RUNS_MAX];
} KhRunStore;
uint64_t KhRunPrint(uint64_t print, const void* data, unsigned size); /* start with print 0 */
void KhRunsLoad(KhRunStore* store, const char* path);
int KhRunsSave(const KhRunStore* store, const char* path);
KhRun KhRunFind(const KhRunStore* store, uint64_t print);
void KhRunPut(KhRunStore* store, uint64_t print, const KhRun* run);

#ifdef __cplusplus
}
#endif
#endif
