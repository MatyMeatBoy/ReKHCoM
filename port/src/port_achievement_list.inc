/* The official set as the Options menu lists it: this game's own unlocks
   (achievements_official_eu.dat) and, when the launcher has read the account,
   the account's (cache/achievement-unlocks.dat: public ids only). */
#include "port/port_achievement_list.h"
static unsigned char sAccountUnlocked[KH_OFFLINE_MAX];
static int AchievementReadU32(FILE* file, uint32_t* value) {
    unsigned char b[4];
    if (fread(b, 1, 4, file) != 4) return 0;
    *value = b[0] | (uint32_t)b[1]<<8 | (uint32_t)b[2]<<16 | (uint32_t)b[3]<<24;
    return 1;
}
void PortAchievementsListRefresh(void) {
    FILE* file;
    char signature[8];
    uint32_t count, known, id;
    int i, index;
    memset(sAccountUnlocked, 0, sizeof(sAccountUnlocked));
    file = fopen(PortConfigPath("cache/achievement-unlocks.dat"), "rb");
    if (!file) return;
    if (fread(signature, 1, 8, file) == 8 && !memcmp(signature, "KHRAPRG1", 8) &&
        AchievementReadU32(file, &known) && known == 1 && AchievementReadU32(file, &count) && count <= 2000)
        for (i = 0; i < (int)count && AchievementReadU32(file, &id); ++i)
            if ((index = KhOfficialIndex(id)) >= 0) sAccountUnlocked[index] = 1;
    fclose(file);
}
int PortAchievementsListCount(void) { return KhOfficialCount(); }
int PortAchievementsListGet(int index, PortAchievementInfo* out) {
    const KhOfficialAchievement* a = KhOfficialAt(index);
    if (!out || !a) return 0;
    SDL_strlcpy(out->title, KhOfficialText(a, ACHIEVEMENT_TEXT_LANGUAGE, 0), sizeof(out->title));
    SDL_strlcpy(out->description, KhOfficialText(a, ACHIEVEMENT_TEXT_LANGUAGE, 1), sizeof(out->description));
    if (SDL_strlen(a->badge) < sizeof(out->badge)) SDL_strlcpy(out->badge, a->badge, sizeof(out->badge));
    else out->badge[0] = 0;
    out->points = a->points;
    out->state = sAccountUnlocked[index];
#ifdef KH_OFFLINE_EVAL
    out->state |= sOffline.when[index] != 0;
#endif
    return 1;
}
/* The Re:CoM list: the official set as earned in Re:CoM games (Proud noted where it is needed), then the mode's own */
#ifdef KH_OFFLINE_EVAL
static int SectionListGet(int section, int bank, int index, PortAchievementInfo* out, int* badgeIndex) {
    const KhRaSection* s = KhSectionAt(section);
    const KhOfficialAchievement* a;
    int l = ACHIEVEMENT_TEXT_LANGUAGE;
    if (!out || !s || !SectionChecked(section) || index < 0 || index >= s->count) return 0;
    a = &s->set[index];
    memset(out, 0, sizeof(*out));
    SDL_strlcpy(out->title, KhOfficialText(a, l, 0), sizeof(out->title));
    SDL_strlcpy(out->description, KhOfficialText(a, l, 1), sizeof(out->description));
    out->points = a->points;
    out->state = SectionUnlocked(section, bank, index);
    if (badgeIndex) *badgeIndex = s->cell + index;
    return 1;
}
#endif
/* The other lists of ra_sections.h, by section number. */
int PortSectionListCount(int section) {
#ifdef KH_OFFLINE_EVAL
    return section > 0 && section < KH_SECTION_COUNT && SectionChecked(section) ? KhSectionAt(section)->count : 0;
#else
    (void)section;
    return 0;
#endif
}
int PortSectionListGet(int section, int index, PortAchievementInfo* out, int* badgeIndex) {
#ifdef KH_OFFLINE_EVAL
    return SectionListGet(section, 0, index, out, badgeIndex);
#else
    (void)section; (void)index; (void)out; (void)badgeIndex;
    return 0;
#endif
}
const char* PortSectionName(int section, int language) { return KhSectionAt(section) ? KhSectionAt(section)->name[language >= 0 && language < 6 ? language : 0] : ""; }
const char* PortSectionNote(int section, int language) { return KhSectionAt(section) ? KhSectionAt(section)->note[language >= 0 && language < 6 ? language : 0] : ""; }
int PortSectionIsRecom(int section) { return KhSectionAt(section) && KhSectionAt(section)->mode == KH_MODE_RECOM; }

/* The menu's lists: 0 the official set, 1 Re:CoM's, 2 and 3 the same in Rebel mode, -n section n. The one after (or
   before) `list`; with only 0 and 1 it goes from one to the other. */
int PortAchievementListStep(int list, int dir) {
    static const int kOrder[] = { 0, -KH_SECTION_40413, 1, -KH_SECTION_25006, -KH_SECTION_21479 };
    int shown[5], count = 0, at = 0, i;
    if (list >= 2) return list == 2 ? 3 : 2;
    for (i = 0; i < 5; ++i) {
        if (kOrder[i] < 0 && !PortSectionListCount(-kOrder[i])) continue;
        if (kOrder[i] == list) at = count;
        shown[count++] = kOrder[i];
    }
    return shown[(at + (dir < 0 ? count - 1 : 1)) % count];
}

int PortRecomListCount(void) {
#ifdef KH_OFFLINE_EVAL
    if (KhRecomOwnRetired()) return PortSectionListCount(KH_SECTION_19290);
    return KhOfficialCount() + PortRecomExtraCount();
#else
    return 0;
#endif
}
static int RecomListGet(int index, PortAchievementInfo* out, int* badgeIndex, int rebel) {
#ifdef KH_OFFLINE_EVAL
    int l = ACHIEVEMENT_TEXT_LANGUAGE;
    if (KhRecomOwnRetired()) return SectionListGet(KH_SECTION_19290, rebel, index, out, badgeIndex);
    if (!out || index < 0 || index >= PortRecomListCount()) return 0;
    if (l < 0 || l > 5) l = 0;
    memset(out, 0, sizeof(*out));
    if (index < KhOfficialCount()) {
        const KhOfficialAchievement* a = KhOfficialAt(index);
        SDL_strlcpy(out->title, KhOfficialText(a, l, 0), sizeof(out->title));
        SDL_snprintf(out->description, sizeof(out->description), "%s%s", KhOfficialText(a, l, 1),
                     PortRecomNeedsProud(index) ? kRecomProudNote[l] : "");
        out->points = a->points;
        out->state = rebel ? PortRebelRecomUnlocked(index) : PortRecomUnlocked(index);
        if (badgeIndex) *badgeIndex = index;
    } else {
        int e = index - KhOfficialCount();
        SDL_strlcpy(out->title, PortRecomExtraText(e, l, 0), sizeof(out->title));
        SDL_strlcpy(out->description, PortRecomExtraText(e, l, 1), sizeof(out->description));
        out->state = rebel ? PortRebelRecomExtraUnlocked(e) : PortRecomExtraUnlocked(e);
        if (badgeIndex) *badgeIndex = kRecomBadgeCell + e; /* the mode's own art, row 9 of the atlas */
    }
    return 1;
#else
    (void)index; (void)out; (void)badgeIndex; (void)rebel;
    return 0;
#endif
}

int PortRecomListGet(int index, PortAchievementInfo* out, int* badgeIndex) {
    return RecomListGet(index, out, badgeIndex, 0);
}
int PortRebelRecomListGet(int index, PortAchievementInfo* out, int* badgeIndex) {
    return RecomListGet(index, out, badgeIndex, 1);
}
