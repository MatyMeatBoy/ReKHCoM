#include <SDL3/SDL.h>
#include <string.h>
#include "port/port.h"
#include "port/port_ui.h"
#include "../achievements/toast_layout.h"
#include "../decompui/third_party/stb_image.h"

typedef struct AchievementToast { char title[128], detail[256], label[64]; int badge; } AchievementToast;
static AchievementToast sQueue[16];
static unsigned sHead, sCount;
static Uint64 sStart;
static SDL_Texture* sTexture;
static SDL_Renderer* sRenderer;
static int sWidth, sHeight;
#define TOAST_LINE 14
#define TOAST_DETAIL_LINES 6 /* the longest description, in the narrowest box */
#define TOAST_MAX_HEIGHT (48 + TOAST_LINE * TOAST_DETAIL_LINES)
static int sVisible;
static int sOutputWidth;
/* The set's badges (assets/achievements/badges.png, 10 per row, 64x64), local: no network. */
static unsigned char* sAtlas;
static int sAtlasRows, sAtlasTried;
static Uint64 sPreviewClock;

void PortAchievementToast(const char* title, const char* detail, const char* label, int badgeIndex) {
    AchievementToast* toast;
    if (sCount == 16) return;
    toast = &sQueue[(sHead + sCount) % 16];
    SDL_strlcpy(toast->title, title, sizeof(toast->title));
    SDL_strlcpy(toast->detail, detail, sizeof(toast->detail));
    SDL_strlcpy(toast->label, label, sizeof(toast->label));
    toast->badge = badgeIndex;
    ++sCount;
}

static void Fill(uint32_t* pixels, int x, int y, int w, int h, uint32_t color) {
    int i, j;
    for (j = y; j < y + h; ++j) for (i = x; i < x + w; ++i) pixels[j * 256 + i] = color;
}

static void Line(uint32_t* pixels, int y, const char* text, uint32_t color) {
    uint32_t line[256 * 17];
    int x, row, width = sWidth - 50;
    PortUiRenderTextLine(line, width, 17, text, color); /* its first 3 rows: accents of capitals */
    for (row = 0; row < 17 && row - 3 + y < sHeight - 1; ++row)
        for (x = 0; x < width; ++x) if (line[row * width + x] >> 24)
            pixels[(row - 3 + y) * 256 + x + 44] = line[row * width + x];
}

/* 32x32 box-filtered copy of the badge; returns 0 when the atlas or index is missing. */
#define TOAST_FRAMED 0x10000 /* badgeIndex flag: the Re:CoM list's gold filigree around it */
#define TOAST_FRAME_CELL 97   /* the filigree's atlas cell (recom_set.inc kRecomFrameCell) */
static int Badge(uint32_t* pixels, int index) {
    int px, py, sx, sy, framed = (index & TOAST_FRAMED) != 0;
    index &= ~TOAST_FRAMED;
    if (!sAtlasTried) {
        int w, h, channels;
        sAtlasTried = 1;
        size_t size;
        void* file = PortLoadAsset("assets/achievements/badges.png", &size);
        sAtlas = file ? stbi_load_from_memory(file, (int)size, &w, &h, &channels, 4) : NULL;
        SDL_free(file);
        if (sAtlas && (w != 640 || h % 64)) { stbi_image_free(sAtlas); sAtlas = NULL; }
        sAtlasRows = sAtlas ? h / 64 : 0;
    }
    if (!sAtlas || index < 0 || index / 10 >= sAtlasRows) return 0;
    Fill(pixels, 5, 7, 34, 34, 0xFF080808);
    for (py = 0; py < 32; ++py) for (px = 0; px < 32; ++px) {
        unsigned r = 0, g = 0, b = 0;
        for (sy = 0; sy < 2; ++sy) for (sx = 0; sx < 2; ++sx) {
            const unsigned char* p = sAtlas + (((index / 10) * 64 + py * 2 + sy) * 640 + (index % 10) * 64 + px * 2 + sx) * 4;
            r += p[0]; g += p[1]; b += p[2];
        }
        pixels[(8 + py) * 256 + 6 + px] = 0xFF000000u | (r / 4) << 16 | (g / 4) << 8 | (b / 4);
    }
    if (framed && TOAST_FRAME_CELL / 10 < sAtlasRows)
        for (py = 0; py < 40; ++py) for (px = 0; px < 40; ++px) { /* 1.25x the badge, solid where it shows */
            const unsigned char* p = sAtlas +
                (((TOAST_FRAME_CELL / 10) * 64 + py * 64 / 40) * 640 + (TOAST_FRAME_CELL % 10) * 64 + px * 64 / 40) * 4;
            if (p[3] >= 128) pixels[(4 + py) * 256 + 2 + px] = 0xFF000000u | p[0] << 16 | p[1] << 8 | p[2];
        }
    return 1;
}

/* A description in lines of at most `width`: broken at the last space that fits, or after any full-width letter
   (Japanese has no spaces). Returns the lines; `lines` may be NULL. */
int PortAchievementToastWrap(const char* text, int width, char lines[][256], int max) {
    int count = 0;
    while (*text && count < max) {
        char part[256];
        size_t i = 0, fit = 0;
        while (text[i] && i < sizeof(part) - 4) {
            size_t next = i + 1;
            while (((unsigned char)text[next] & 0xC0) == 0x80) ++next;
            SDL_strlcpy(part, text, next + 1);
            if (text[i] != ' ' && PortUiTextWidth(part) > width) break;
            i = next;
            /* never a line that begins with a closing mark */
            if (!text[i] || text[i] == ' ' || ((unsigned char)text[i - 1] >= 0x80 && (unsigned char)text[i] >= 0xE3 &&
                SDL_strncmp(text + i, "\xE3\x80\x82", 3) && SDL_strncmp(text + i, "\xE3\x80\x81", 3) &&
                SDL_strncmp(text + i, "\xEF\xBC\x89", 3) && SDL_strncmp(text + i, "\xE3\x83\xBC", 3)))
                fit = i;
        }
        if (!fit) fit = i ? i : 1;
        if (lines) SDL_strlcpy(lines[count], text, fit + 1);
        ++count;
        text += fit;
        while (*text == ' ') ++text;
    }
    return count;
}

static int Prepare(SDL_Renderer* renderer, int outputWidth) {
    static uint32_t pixels[256 * TOAST_MAX_HEIGHT];
    static char lines[TOAST_DETAIL_LINES][256], titles[2][256];
    int count, names, y, i;
    const AchievementToast* toast = &sQueue[sHead];
    sWidth = SDL_max(PortUiTextWidth(toast->title), PortUiTextWidth(toast->detail)) + 54;
    sWidth = SDL_clamp(sWidth, 196, 256);
    if (sWidth > outputWidth - 16) sWidth = outputWidth - 16;
    /* 10 less: PortUiRenderTextLine keeps that for its dots */
    count = PortAchievementToastWrap(toast->detail, sWidth - 60, lines, TOAST_DETAIL_LINES);
    names = PortAchievementToastWrap(toast->title, sWidth - 60, titles, 2);
    sHeight = SDL_max(48, (toast->label[0] ? 20 : 6) + TOAST_LINE * (names + count));
    memset(pixels, 0, sizeof(pixels));
    Fill(pixels, 0, 0, sWidth, sHeight, 0xFFB5ADAD);
    Fill(pixels, 1, 1, sWidth - 2, sHeight - 2, 0xFFFCFBFB);
    Fill(pixels, 1, 1, 2, sHeight - 2, 0xFFFF1000);
    if (!Badge(pixels, toast->badge)) {
        /* No badge (preview, missing atlas): the cursor-square emblem of the options and launcher. */
        Fill(pixels, 10, 16, 21, 21, 0xFF080808);
        Fill(pixels, 15, 21, 11, 11, 0xFFFF1000);
        Fill(pixels, 15, 21, 1, 11, 0xFF9C1000);
    }
    y = toast->label[0] || count + names > 2 ? 5 : 11;
    if (toast->label[0]) { Line(pixels, y, toast->label, 0xFF6B6565); y += TOAST_LINE; }
    for (i = 0; i < names; ++i, y += TOAST_LINE) Line(pixels, y, titles[i], 0xFF080808);
    y -= TOAST_LINE;
    if (!toast->label[0] && count + names <= 2) ++y; /* no label line: the name and the description sit centred */
    for (i = 0; i < count; ++i) Line(pixels, y += TOAST_LINE, lines[i], 0xFF6B6565);
    if (!sTexture || sRenderer != renderer) {
        if (sTexture) SDL_DestroyTexture(sTexture);
        sTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 256, TOAST_MAX_HEIGHT);
        sRenderer = renderer;
        if (!sTexture) return 0;
        SDL_SetTextureScaleMode(sTexture, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(sTexture, SDL_BLENDMODE_BLEND);
    }
    return SDL_UpdateTexture(sTexture, NULL, pixels, 256 * 4);
}

void PortAchievementToastDraw(void* opaqueRenderer, int width, int height) {
    SDL_Renderer* renderer = (SDL_Renderer*)opaqueRenderer;
    Uint64 now = SDL_GetTicks();
    KhToastLayout box;
    SDL_FRect dst, src, shadow;
    unsigned elapsed;
    if (!sCount || width < 96 || height < 64) return;
    /* Only the explicitly labelled preview harness may use deterministic
     * frame time, so video encoding speed cannot change its captured motion. */
    const char* preview;
    const char* frameClock;
    PORT_ENV_ONCE(preview, SDL_getenv, "KHCOM_ACHIEVEMENT_PREVIEW");
    PORT_ENV_ONCE(frameClock, SDL_getenv, "KHCOM_TOAST_FRAMECLOCK");
    if (preview && frameClock)
        now = (++sPreviewClock * 1000) / 60;
    if (sVisible && sOutputWidth != width) {
        if (!Prepare(renderer, width)) return;
    }
    sOutputWidth = width;
    if (!sVisible) {
        if (!Prepare(renderer, width)) return;
        sStart = now; sVisible = 1;
    }
    elapsed = (unsigned)(now - sStart);
    if (elapsed >= 4500) { --sCount; sHead = (sHead + 1) % 16; sVisible = 0; return; }
    box = KhAchievementToastLayout(elapsed, width, height, sWidth, sHeight);
    dst.x = box.x; dst.y = box.y; dst.w = box.width; dst.h = box.height;
    shadow = dst; shadow.x += box.scale; shadow.y += box.scale * 2;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, (Uint8)(55 * box.alpha));
    SDL_RenderFillRect(renderer, &shadow);
    SDL_SetTextureAlphaMod(sTexture, (Uint8)(255 * box.alpha));
    src.x = src.y = 0; src.w = (float)sWidth; src.h = (float)sHeight;
    SDL_RenderTexture(renderer, sTexture, &src, &dst);
}

void PortAchievementToastInvalidate(void) {
    if (sTexture) SDL_DestroyTexture(sTexture);
    sTexture = NULL;
    sRenderer = NULL;
    sVisible = 0; /* rebuild the current queued toast without dropping it */
}

void PortAchievementToastShutdown(void) {
    if (sTexture) SDL_DestroyTexture(sTexture);
    sTexture = NULL; sRenderer = NULL; sCount = sHead = 0; sStart = 0; sVisible = 0;
    sPreviewClock = 0;
    if (sAtlas) stbi_image_free(sAtlas);
    sAtlas = NULL; sAtlasRows = sAtlasTried = 0;
}
