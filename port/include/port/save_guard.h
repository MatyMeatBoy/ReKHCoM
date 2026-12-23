#ifndef PORT_SAVE_GUARD_H
#define PORT_SAVE_GUARD_H
/*
 * The save file against a cut: switching a handheld off, a full card, a file left empty.
 *
 *  - the bytes reach the card before the new file takes the old one's name (without it, exFAT and FAT32 can leave
 *    the right name with no contents);
 *  - the save each session started from stays beside it as "<save>.bak";
 *  - a save that is empty, cut short or all zeros is not loaded as a blank card and then written over: it is kept as
 *    "<save>.damaged" and the ".bak" is loaded in its place.
 *
 * Included after stdio.h and string.h by the files that own the SRAM (port_memory*.c); the tests include it as is.
 */
#ifdef _WIN32
#include <io.h>
#define SaveGuardSync(f) (_commit(_fileno(f)) == 0)
#else
#include <unistd.h>
int fileno(FILE* f);
int fsync(int fd);
#define SaveGuardSync(f) (fsync(fileno(f)) == 0)
#endif
#ifndef SAVE_GUARD_REPLACE
#define SAVE_GUARD_REPLACE(from, to) (rename(from, to) == 0)
#endif

static uint8_t sSaveGuardFirst[GBA_SRAM_SIZE]; /* the save this session started from */
static int sSaveGuardPending;                  /* it still has to be put beside as .bak */
static int sSaveGuardNotice;                   /* 1 the .bak was loaded, 2 there was none: told once on screen */

/* A complete file under another name, on the card, and then in its place. */
static int SaveGuardWrite(const char* path, const uint8_t* data) {
    char tmp[MAX_PATH + 16];
    FILE* f;
    int written, closed;

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (f == NULL)
        return 0;
    /* Always close exactly once, including failed writes / failed close. */
    written = fwrite(data, 1, GBA_SRAM_SIZE, f) == GBA_SRAM_SIZE && fflush(f) == 0 && SaveGuardSync(f);
    closed = fclose(f) == 0;
    return written && closed && SAVE_GUARD_REPLACE(tmp, path);
}

/* The session's first write leaves the previous save as .bak. A .bak that cannot be written does not stop the save. */
static int SaveGuardStore(const char* path, const uint8_t* data) {
    if (sSaveGuardPending) {
        char bak[MAX_PATH + 8];
        snprintf(bak, sizeof(bak), "%s.bak", path);
        if (SaveGuardWrite(bak, sSaveGuardFirst))
            sSaveGuardPending = 0;
    }
    return SaveGuardWrite(path, data);
}

/* 1 a whole save, 0 no file, -1 damaged. 32 KiB files (other emulators') are whole: the rest of the chip stays erased. */
static int SaveGuardRead(const char* path, uint8_t* out) {
    FILE* f = fopen(path, "rb");
    size_t n, i;

    memset(out, 0xFF, GBA_SRAM_SIZE);
    if (f == NULL)
        return 0;
    n = fread(out, 1, GBA_SRAM_SIZE, f);
    fclose(f);
    for (i = 0; i < n && out[i] == 0; i++) {
    }
    return (n == GBA_SRAM_SIZE || n == GBA_SRAM_SIZE / 2) && i < n ? 1 : -1;
}

static int SaveGuardLoad(const char* path, uint8_t* sram) {
    int state = SaveGuardRead(path, sram);

    if (state < 0) {
        char side[MAX_PATH + 16];
        snprintf(side, sizeof(side), "%s.damaged", path);
        (void)SAVE_GUARD_REPLACE(path, side);
        snprintf(side, sizeof(side), "%s.bak", path);
        state = SaveGuardRead(side, sram) > 0 ? 1 : 0;
        if (state)
            (void)SaveGuardWrite(path, sram); /* a session closed without saving must find it again */
        else
            memset(sram, 0xFF, GBA_SRAM_SIZE);
        sSaveGuardNotice = state ? 1 : 2;
        PortLog("Save: %s was damaged and is kept as .damaged; %s", path, state ? "loaded its .bak" : "no .bak to load");
    }
    sSaveGuardPending = state > 0;
    memcpy(sSaveGuardFirst, sram, GBA_SRAM_SIZE);
    return state;
}

/* Called with the once-a-second sync: the player is told at the title, where there is time to read it. */
static void SaveGuardTell(void) {
    extern int PortTitleShown(void);
    extern void PortUiSaveDamaged(int recovered);
    if (sSaveGuardNotice && PortTitleShown()) {
        PortUiSaveDamaged(sSaveGuardNotice == 1);
        sSaveGuardNotice = 0;
    }
}
#endif
