/* The table of ra_sections.h. Included by offline_achievements.c. */
#include "ra_sets/cells.inc"
#include "ra_sets/set_40413.inc"
#include "ra_sets/set_19290.inc"
#include "ra_sets/set_25006.inc"
#include "ra_sets/set_21479.inc"

/* The one switch: once 19290 has data, its section takes the place of the Re:CoM list of before (the official set
 * repeated on Proud and the mode's seven). Nothing deletes achievements_recom_eu.dat or achievements_recom_extra.dat. */
#define KH_RECOM_OWN_RETIRED (KH_RA_19290_COUNT > 0)
#define KH_RECOM_OWN_COUNT (KH_OFFICIAL_COUNT + 7) /* recom_set.inc RECOM_EXTRA_COUNT */

static const KhRaSection sSections[KH_SECTION_COUNT] = {
    { 768, { "Chain of Memories", "Chain of Memories", "Chain of Memories", "Chain of Memories", "Chain of Memories", "Chain of Memories" },
      { "Earned as you play, with or without a RetroAchievements account.",
        "Obtenus en jouant, avec ou sans compte RetroAchievements.",
        "Beim Spielen erhalten, mit oder ohne RetroAchievements-Konto.",
        "Si ottengono giocando, con o senza account RetroAchievements.",
        "Se consiguen al jugar, con o sin cuenta de RetroAchievements.",
        "あそぶともらえます。" },
      "", KH_MODE_GBA, KH_EVAL_OFFICIAL, KH_OFFICIAL_COUNT, 0, gKhOfficialSet, NULL,
      "achievements_official_eu.dat", "achievements_rebel_eu.dat", 0 },
    { 40413, { "CoM: Level 1", "CoM : niveau 1", "CoM: Level 1", "CoM: livello 1", "CoM: nivel 1", "CoM: Lv. 1" },
      { "Original version, at level 1 since New Game. They stay on this device.",
        "Version d'origine, au niveau 1 depuis le début. Ils restent sur cet appareil.",
        "Originalversion, von Anfang an auf Level 1. Sie bleiben auf diesem Gerät.",
        "Versione originale, a livello 1 dall'inizio. Restano su questo dispositivo.",
        "Versión original, a nivel 1 desde el principio. Se quedan en este equipo.",
        "さいしょからレベル1で。このきかいだけにのこります。" },
      KH_RA_40413_AUTHORS, KH_MODE_GBA, KH_EVAL_TRIGGERS, KH_RA_40413_COUNT, KH_RA_40413_CELL,
      gKhRa40413Set, gKhRa40413Rules, "achievements_ra_40413.dat", NULL,
      KH_NEED_START | KH_NEED_GBA | KH_NEED_LEVEL1 },
    { 0, { "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories" },
      { "From Re:CoM games: they stay on this device.",
        "Des parties Re:CoM : ils restent sur cet appareil.",
        "Aus Re:CoM-Spielen: Sie bleiben auf diesem Gerät.",
        "Delle partite Re:CoM: restano su questo dispositivo.",
        "De partidas Re:CoM: se quedan en este equipo.",
        "Re:CoMのもの。このきかいだけにのこります。" },
      "", KH_MODE_RECOM, KH_EVAL_RECOM_OWN, KH_RECOM_OWN_COUNT, 0, NULL, NULL,
      "achievements_recom_eu.dat", "achievements_rebel_recom_eu.dat", 0 },
    { 19290, { "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories", "Re:Chain of Memories" },
      { "From Re:CoM games: they stay on this device.",
        "Des parties Re:CoM : ils restent sur cet appareil.",
        "Aus Re:CoM-Spielen: Sie bleiben auf diesem Gerät.",
        "Delle partite Re:CoM: restano su questo dispositivo.",
        "De partidas Re:CoM: se quedan en este equipo.",
        "Re:CoMのもの。このきかいだけにのこります。" },
      KH_RA_19290_AUTHORS, KH_MODE_RECOM, KH_EVAL_RULES, KH_RA_19290_COUNT, KH_RA_19290_CELL,
      gKhRa19290Set, gKhRa19290Rules, "achievements_ra_19290.dat", "achievements_rebel_ra_19290.dat", 0 },
    /* what "Extreme" asks of a game is in the set: decide `need` when its data is here */
    { 25006, { "Re:CoM: Extreme", "Re:CoM : extrême", "Re:CoM: Extrem", "Re:CoM: estremo", "Re:CoM: extremo", "Re:CoM: エクストリーム" },
      { "Only games that kept its rules since New Game.",
        "Seulement les parties qui suivent ses règles depuis le début.",
        "Nur Spiele, die seine Regeln von Anfang an einhalten.",
        "Solo partite che seguono le sue regole dall'inizio.",
        "Solo partidas que cumplan sus reglas desde el principio.",
        "さいしょからルールをまもったものだけ。" },
      KH_RA_25006_AUTHORS, KH_MODE_RECOM, KH_EVAL_RULES, KH_RA_25006_COUNT, KH_RA_25006_CELL,
      gKhRa25006Set, gKhRa25006Rules, "achievements_ra_25006.dat", NULL,
      KH_NEED_START | KH_NEED_RECOM | KH_NEED_UNDECIDED },
    { 21479, { "Re:CoM: Proud, level 1", "Re:CoM : Fier, niveau 1", "Re:CoM: Stolz, Level 1", "Re:CoM: Orgoglioso, livello 1", "Re:CoM: Experto, nivel 1", "Re:CoM: プラウド Lv. 1" },
      { "Re:CoM on Proud, at level 1 since New Game.",
        "Re:CoM en Fier, au niveau 1 depuis le début.",
        "Re:CoM auf Stolz, von Anfang an auf Level 1.",
        "Re:CoM in Orgoglioso, a livello 1 dall'inizio.",
        "Re:CoM en Experto, a nivel 1 desde el principio.",
        "Re:CoM プラウドで、さいしょからレベル1。" },
      KH_RA_21479_AUTHORS, KH_MODE_RECOM, KH_EVAL_RULES, KH_RA_21479_COUNT, KH_RA_21479_CELL,
      gKhRa21479Set, gKhRa21479Rules, "achievements_ra_21479.dat", NULL,
      KH_NEED_START | KH_NEED_RECOM | KH_NEED_LEVEL1 | KH_NEED_PROUD },
};

const KhRaSection* KhSectionAt(int section) {
    return section >= 0 && section < KH_SECTION_COUNT ? &sSections[section] : NULL;
}
int KhRecomOwnRetired(void) { return KH_RECOM_OWN_RETIRED; }
int KhSectionVisible(int section) {
    const KhRaSection* s = KhSectionAt(section);
    if (!s || s->count <= 0) return 0;
    return s->evaluator != KH_EVAL_RECOM_OWN || !KH_RECOM_OWN_RETIRED;
}

int KhSectionLoad(int section, KhSectionState* state, const char* path) {
    const KhRaSection* s = KhSectionAt(section);
    memset(state, 0, sizeof(*state));
    return s && s->set && s->count <= KH_SECTION_MAX && ReadProgress(path, s->set, s->count, state->when);
}
int KhSectionSave(int section, const KhSectionState* state, const char* path) {
    const KhRaSection* s = KhSectionAt(section);
    return s && s->set && s->count <= KH_SECTION_MAX && WriteProgress(path, s->set, s->count, state->when);
}

int KhRunMeets(const KhRun* run, unsigned need, int level) {
    if (!need) return 1;
    if (need & KH_NEED_UNDECIDED) return 0;
    if (!(run->flags & KH_RUN_STARTED) || (run->flags & KH_RUN_BROKEN)) return 0;
    if ((need & KH_NEED_GBA) && (run->flags & KH_RUN_RECOM)) return 0;
    if ((need & KH_NEED_RECOM) && !(run->flags & KH_RUN_RECOM)) return 0;
    if ((need & KH_NEED_LEVEL1) && level != 1) return 0;
    return !(need & KH_NEED_PROUD) || run->rank >= 2;
}
int KhRunMeetsRule(const KhRun* run, const KhRaRule* rule, int level) {
    if (rule->maxLevel && level > rule->maxLevel) return 0;
    return !rule->minRank || (KhRunMeets(run, KH_NEED_START, level) && run->rank >= rule->minRank);
}

uint64_t KhRunPrint(uint64_t print, const void* data, unsigned size) {
    const unsigned char* p = (const unsigned char*)data;
    if (!print) print = 14695981039346656037ull; /* FNV-1a */
    while (size--) print = (print ^ *p++) * 1099511628211ull;
    return print;
}

void KhRunsLoad(KhRunStore* store, const char* path) {
    char line[96];
    FILE* file = Open(path, "r");
    memset(store, 0, sizeof(*store));
    if (!file) return;
    if (fgets(line, sizeof(line), file) && !strncmp(line, "KHRUN1", 6))
        while (store->count < KH_RUNS_MAX && fgets(line, sizeof(line), file)) {
            char *end, *next;
            KhRun run;
            unsigned long long print = strtoull(line, &end, 16);
            if (end == line) continue;
            run.flags = (unsigned)strtoul(end, &next, 10);
            if (next == end) continue; /* a line cut short proves nothing */
            run.rank = (int)strtol(next, &end, 10);
            if (end == next || run.rank < 0 || run.rank > 2) continue;
            store->at[store->count].print = print;
            store->at[store->count++].run = run;
        }
    fclose(file);
}

int KhRunsSave(const KhRunStore* store, const char* path) {
    char temp[1400];
    FILE* file;
    int i, ok;
    if (snprintf(temp, sizeof(temp), "%s.tmp", path) >= (int)sizeof(temp)) return 0;
    file = Open(temp, "w");
    if (!file) return 0;
    ok = fprintf(file, "KHRUN1\n") > 0;
    for (i = 0; ok && i < store->count; ++i)
        ok = fprintf(file, "%llx %u %d\n", (unsigned long long)store->at[i].print, store->at[i].run.flags,
                     store->at[i].run.rank) > 0;
    if (fclose(file) != 0) ok = 0;
    return ok && Replace(temp, path);
}

KhRun KhRunFind(const KhRunStore* store, uint64_t print) {
    KhRun none = { 0, 0 };
    int i;
    for (i = store->count; i-- > 0;)
        if (store->at[i].print == print) return store->at[i].run;
    return none;
}

void KhRunPut(KhRunStore* store, uint64_t print, const KhRun* run) {
    KhRun kept = *run;
    int i;
    for (i = 0; i < store->count && store->at[i].print != print; ++i) {}
    if (i < store->count) {
        /* two games saved in the very same state: only what holds for both is known */
        KhRun* old = &store->at[i].run;
        if (!(old->flags & KH_RUN_STARTED) || !(kept.flags & KH_RUN_STARTED) ||
            ((old->flags ^ kept.flags) & KH_RUN_RECOM)) kept.flags = 0;
        else kept.flags |= old->flags;
        if (old->rank < kept.rank) kept.rank = old->rank;
    } else if (i == KH_RUNS_MAX) {
        i = 0; /* full: the oldest goes */
    } else {
        store->count++;
    }
    if (i + 1 < store->count)
        memmove(&store->at[i], &store->at[i + 1], sizeof(store->at[0]) * (size_t)(store->count - 1 - i));
    store->at[store->count - 1].print = print;
    store->at[store->count - 1].run = kept;
}
