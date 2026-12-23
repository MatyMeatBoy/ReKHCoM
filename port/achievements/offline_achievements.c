#include "offline_achievements.h"
#include "ra_sections.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "official_set_eu.inc"

int KhOfficialCount(void) {
    return KH_OFFICIAL_COUNT;
}

const KhOfficialAchievement* KhOfficialAt(int index) {
    return index >= 0 && index < KH_OFFICIAL_COUNT ? &gKhOfficialSet[index] : NULL;
}

const char* KhOfficialText(const KhOfficialAchievement* a, int lang, int field) {
    if (lang < 0 || lang >= KH_OFFICIAL_LANGS) lang = 0;
    if (!a->text[lang][field ? 1 : 0]) lang = 0; /* a set not translated yet: its own English */
    return a->text[lang][field ? 1 : 0];
}

int KhOfficialIndex(uint32_t id) {
    int i;
    for (i = 0; i < KH_OFFICIAL_COUNT; ++i)
        if (gKhOfficialSet[i].id == id) return i;
    return -1;
}

static FILE* Open(const char* path, const char* mode) {
#ifdef _WIN32
    wchar_t wide[1400], wmode[8];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, 1400) ||
        !MultiByteToWideChar(CP_UTF8, 0, mode, -1, wmode, 8)) return NULL;
    return _wfopen(wide, wmode);
#else
    return fopen(path, mode);
#endif
}

static int SetIndex(const KhOfficialAchievement* set, int count, uint32_t id) {
    int i;
    for (i = 0; i < count; ++i)
        if (set[i].id == id) return i;
    return -1;
}

/* "KHOFF1", then "<id> <time>" per unlock; unknown ids are skipped, so a
 * later set keeps what the player already earned */
static int ReadProgress(const char* path, const KhOfficialAchievement* set, int count, uint64_t* earned) {
    char line[96];
    FILE* file = Open(path, "r");
    if (!file) return 0;
    if (!fgets(line, sizeof(line), file) || strncmp(line, "KHOFF1", 6) != 0) {
        fclose(file);
        return 0;
    }
    while (fgets(line, sizeof(line), file)) {
        char* end;
        unsigned long id = strtoul(line, &end, 10);
        unsigned long long when = strtoull(end, NULL, 10);
        int index = end != line ? SetIndex(set, count, (uint32_t)id) : -1;
        if (index >= 0) earned[index] = when ? when : 1;
    }
    fclose(file);
    return 1;
}

int KhOfflineLoad(KhOfflineState* state, const char* path) {
    memset(state, 0, sizeof(*state));
    return ReadProgress(path, gKhOfficialSet, KH_OFFICIAL_COUNT, state->when);
}

/* the finished file takes the place of the old one */
static int Replace(const char* temp, const char* path) {
#ifdef _WIN32
    wchar_t from[1400], to[1400];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, temp, -1, from, 1400) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, to, 1400)) return 0;
    return MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return rename(temp, path) == 0;
#endif
}

static int WriteProgress(const char* path, const KhOfficialAchievement* set, int count, const uint64_t* earned) {
    char temp[1400];
    FILE* file;
    int i, ok;
    if (snprintf(temp, sizeof(temp), "%s.tmp", path) >= (int)sizeof(temp)) return 0;
    file = Open(temp, "w");
    if (!file) return 0;
    ok = fprintf(file, "KHOFF1\n") > 0;
    for (i = 0; ok && i < count; ++i)
        if (earned[i])
            ok = fprintf(file, "%lu %llu\n", (unsigned long)set[i].id, (unsigned long long)earned[i]) > 0;
    if (fclose(file) != 0) ok = 0;
    return ok && Replace(temp, path);
}

int KhOfflineSave(const KhOfflineState* state, const char* path) {
    return WriteProgress(path, gKhOfficialSet, KH_OFFICIAL_COUNT, state->when);
}

#include "ra_sections.inc"

int KhOfflineUnlockedCount(const KhOfflineState* state) {
    int i, n = 0;
    for (i = 0; i < KH_OFFICIAL_COUNT; ++i) n += state->when[i] != 0;
    return n;
}
