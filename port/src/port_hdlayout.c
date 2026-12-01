/*
 * Re:CoM 1.5's 2D layouts (LAD) and sequences (SEQD), drawn the way its engine does, for the HD battle HUD
 * (HUD_HD_RECOM.md): the player's own gauge.lad / Cockpit.lad (their remastered UK_ versions, imported as hd/sprites/gHud*HdLad.lad, with their
 * whole textures as PNGs) and the logic read from Re:CoM's executable. The formats and the drawing are OpenKh's
 * (OpenKh.Kh2/Layout.cs, Sequence.cs, OpenKh.Engine/Renders/SequenceRenderer.cs: KH2 shares the engine): an
 * animation group plays its animations at a frame; each animation moves, pivots, scales, turns and tints one sprite
 * group; each sprite of a group is a rectangle of the texture with a colour per corner. Our game keeps its own rules;
 * only the pictures follow Re:CoM.
 */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>

#include "port/port.h"
#include "port/port_hdlayout.h"
#include "port/port_hdsprites.h"
#include "../decompui/third_party/stb_image.h"

/* Freestanding guests (console and x64 images) build against a reduced SDL without the software renderer's helpers:
   inert stand-ins, so those paths (they check for the software renderer, or for these calls' success) stay off. */
#if !__STDC_HOSTED__
#define SDL_SetTextureColorModFloat(t, r, g, b) ((void)(t), (void)(r), (void)(g), (void)(b), false)
#define SDL_SetTextureAlphaModFloat(t, a) ((void)(t), (void)(a), false)
#define SDL_FlushRenderer(r) ((void)(r), true)
#define SDL_GetTextureSize(t, w, h) ((void)(t), (void)(w), (void)(h), false)
#define SDL_CreateSoftwareRenderer(s) ((void)(s), (SDL_Renderer*)NULL)
#define SDL_DestroyRenderer(r) ((void)(r))
#endif

const char* PortHdSpritePath(char* file, size_t size, const char* name);

typedef struct HdLayout {
    unsigned char* data;
    int size;
    int validated; /* immutable bytes: full SEQD validation is done once at load */
} HdLayout;

typedef struct HdLayoutTexture {
    SDL_Texture* tex;
    int w, h, tried, requested;
    int texW, texH; /* the loaded picture's own size (w, h: the layout's coordinates) */
    SDL_Texture* flipped[4]; /* software renderer: the picture mirrored (1 across, 2 upside down, 3 both) */
} HdLayoutTexture;

static HdLayout sLayouts[HD_LAYOUT_COUNT];
static int sLayoutTried[HD_LAYOUT_COUNT];
static HdLayoutTexture sTextures[HD_LAYOUT_TEXTURE_COUNT];
/* the gauge cache's own renderer (SDL's software renderer on a surface) needs its own textures */
static SDL_Renderer* sCacheRenderer;
static HdLayoutTexture sCacheTextures[HD_LAYOUT_TEXTURE_COUNT];
/* software renderer: the decoded pictures (and their mirrored copies) stay, so the gauge cache's renderer gets its
   textures without decoding and mirroring them again */
static SDL_Surface* sPictures[HD_LAYOUT_TEXTURE_COUNT][4];
/* the 1.5+2.5's remastered layouts (UK_gauge.lad...): their UVs are the HD textures' own; the PS2 ones (gauge.lad)
   doubled miss the pieces the remaster moved (the ring's quarters, the bar) */
static const char* const kLayoutFiles[HD_LAYOUT_COUNT] = { "gHudGaugeHdLad", "gHudCockpitHdLad" };
static const char* const kTextureFiles[HD_LAYOUT_TEXTURE_COUNT] = { "gHudGaugeTex0", "gHudGaugeTex1",
                                                                     "gHudRikuGaugeTex0", "gHudCockpitTex" };

static int32_t I32(const unsigned char* p) { return (int32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24); }
static int16_t I16(const unsigned char* p) { return (int16_t)(p[0] | p[1] << 8); }
static float F32(const unsigned char* p) { float f; uint32_t v = (uint32_t)I32(p); memcpy(&f, &v, 4); return f; }

static int ValidateLayout(const HdLayout* l);

static const HdLayout* Layout(int which) {
    if ((unsigned)which >= HD_LAYOUT_COUNT)
        return NULL;
    if (!sLayouts[which].data && !sLayoutTried[which]) {
        char file[PORT_HD_PATH_MAX], name[64];
        size_t size = 0;
        void* data;
        sLayoutTried[which] = 1;
        SDL_snprintf(name, sizeof(name), "%s", kLayoutFiles[which]);
        {
            /* the full path (the data folder's), not `file` alone: relative, it was read from the working folder */
            const char* path = PortHdSpritePath(file, sizeof(file), name);
            if (path != file) SDL_strlcpy(file, path, sizeof(file));
        }
        /* the path helper names .png: the layout is the same name with .lad */
        if (strlen(file) > 4 && SDL_strcmp(file + strlen(file) - 4, ".png") == 0)
            memcpy(file + strlen(file) - 4, ".lad", 4);
        data = SDL_LoadFile(file, &size);
        if (data) {
            HdLayout candidate = { data, 0, 0 };
            if (size <= INT_MAX) {
                candidate.size = (int)size;
                if (ValidateLayout(&candidate)) {
                    candidate.validated = 1;
                    sLayouts[which] = candidate;
                } else {
                    SDL_free(data);
                }
            } else {
                SDL_free(data);
            }
        }
    }
    return sLayouts[which].data ? &sLayouts[which] : NULL;
}

/* The HD HUD pack's gauge pictures, decoded on a thread before the first battle (PortHdLayoutPrepare): their
   decode on the frame loop took the console a frame or more each on the title. */
static struct {
    char* path;
    unsigned char* px;
    int w, h;
    SDL_AtomicInt state; /* 0 waiting, 1 decoded, 2 failed */
} sTexPre[HD_LAYOUT_TEXTURE_COUNT];
/* freestanding guests (console/x64 images, SDL shim): no threads, no software renderer; the frame loop decodes */
#if __STDC_HOSTED__
static SDL_Thread* sTexPreThread;

static int SDLCALL TexturePreThread(void* unused) {
    int i;
    (void)unused;
    /* below the game and the PPU workers: the decode yields to the frame (4 cores, all busy on a handheld) */
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    for (i = 0; i < HD_LAYOUT_TEXTURE_COUNT; i++) {
        int n = 0;
        if (!sTexPre[i].path) continue;
        sTexPre[i].px = stbi_load(sTexPre[i].path, &sTexPre[i].w, &sTexPre[i].h, &n, 4);
        SDL_SetAtomicInt(&sTexPre[i].state, sTexPre[i].px ? 1 : 2);
    }
    return 0;
}

static void TexturePreRelease(void) {
    int i;
    if (sTexPreThread) {
        SDL_WaitThread(sTexPreThread, NULL);
        sTexPreThread = NULL;
    }
    for (i = 0; i < HD_LAYOUT_TEXTURE_COUNT; i++) {
        if (sTexPre[i].px) stbi_image_free(sTexPre[i].px);
        SDL_free(sTexPre[i].path);
        sTexPre[i].px = NULL;
        sTexPre[i].path = NULL;
    }
}
#else
static void TexturePreRelease(void) {}
#endif

static HdLayoutTexture* Texture(SDL_Renderer* renderer, int which) {
    HdLayoutTexture* t;
    if ((unsigned)which >= HD_LAYOUT_TEXTURE_COUNT)
        return NULL;
    t = renderer && renderer == sCacheRenderer ? &sCacheTextures[which] : &sTextures[which];
    if (!t->tex && !t->tried && renderer && t == &sCacheTextures[which] && sPictures[which][0]) {
        int f;
        t->tried = 1;
        t->tex = SDL_CreateTextureFromSurface(renderer, sPictures[which][0]);
        for (f = 1; f < 4; f++)
            if (sPictures[which][f]) t->flipped[f] = SDL_CreateTextureFromSurface(renderer, sPictures[which][f]);
        if (t->tex) SDL_SetTextureBlendMode(t->tex, SDL_BLENDMODE_BLEND);
        t->w = sTextures[which].w;
        t->h = sTextures[which].h;
        t->texW = sTextures[which].texW;
        t->texH = sTextures[which].texH;
    }
    if (!t->tex && !t->tried && renderer) {
        char file[PORT_HD_PATH_MAX];
        int n;
        unsigned char* px;
        t->tried = 1;
        if (t == &sTextures[which] && sTexPre[which].px && SDL_GetAtomicInt(&sTexPre[which].state) == 1) {
            px = sTexPre[which].px; /* decoded on the preload thread */
            sTexPre[which].px = NULL;
            t->w = sTexPre[which].w;
            t->h = sTexPre[which].h;
        } else {
            px = stbi_load(PortHdSpritePath(file, sizeof(file), kTextureFiles[which]), &t->w, &t->h, &n, 4);
        }
        if (px) {
            SDL_Surface* s = SDL_CreateSurfaceFrom(t->w, t->h, SDL_PIXELFORMAT_RGBA32, px, t->w * 4);
            const int keep = which != HD_LAYOUT_TEX_COCKPIT && t == &sTextures[which] &&
                             SDL_strcmp(SDL_GetRendererName(renderer), SDL_SOFTWARE_RENDERER) == 0;
            if (s) {
                t->tex = SDL_CreateTextureFromSurface(renderer, s);
                /* SDL's software renderer copies only unmirrored rectangles: the gauges' mirrored parts (the ring's
                   quarters, the bars drawn upward) went to its triangle rasteriser, ten times the cost per pixel.
                   Mirrored copies of the gauge pictures (not the cockpit's) turn them into plain copies. */
#if __STDC_HOSTED__
                if (t->tex && which != HD_LAYOUT_TEX_COCKPIT && !SDL_getenv("KHCOM_HD_GAUGE_TRIANGLES") &&
                    SDL_strcmp(SDL_GetRendererName(renderer), SDL_SOFTWARE_RENDERER) == 0) {
                    int f;
                    for (f = 1; f < 4; f++) {
                        SDL_Surface* m = SDL_DuplicateSurface(s);
                        if (!m) continue;
                        if (((f & 1) && !SDL_FlipSurface(m, SDL_FLIP_HORIZONTAL)) ||
                            ((f & 2) && !SDL_FlipSurface(m, SDL_FLIP_VERTICAL))) {
                            SDL_DestroySurface(m);
                            continue;
                        }
                        t->flipped[f] = SDL_CreateTextureFromSurface(renderer, m);
                        if (keep && !sPictures[which][f]) sPictures[which][f] = m;
                        else SDL_DestroySurface(m);
                    }
                }
                if (keep && t->tex && !sPictures[which][0]) sPictures[which][0] = SDL_DuplicateSurface(s);
#else
                (void)keep;
#endif
                SDL_DestroySurface(s);
            }
            stbi_image_free(px);
            if (t->tex)
                SDL_SetTextureBlendMode(t->tex, SDL_BLENDMODE_BLEND);
            t->texW = t->w;
            t->texH = t->h;
            {
                /* a pack pre-scaled for a small panel: the layouts address the remaster's own texture size */
                static const int kOriginal[HD_LAYOUT_TEXTURE_COUNT] = { 256, 512, 256, 1024 };
                if (t->w < kOriginal[which] && t->w == t->h) t->w = t->h = kOriginal[which];
            }
        }
    }
    return t->tex ? t : NULL;
}

int PortHdLayoutReady(int layout, int texture) {
    if ((unsigned)texture >= HD_LAYOUT_TEXTURE_COUNT || !Layout(layout))
        return 0;
    /* Game logic may request a replacement, but only the renderer uploads it.
       Keep native drawing until decode, surface creation and upload succeeded. */
    sTextures[texture].requested = 1;
    return sTextures[texture].tex != NULL;
}

int PortHdHudPack(void); /* port_hdsprites.c: the HUD-only HD pack */
static int GaugeCachePrepare(SDL_Renderer* renderer, int w, int h);

void PortHdLayoutPrepare(SDL_Renderer* renderer) {
    int i;
    if (!gPortConfig.hdCards && !PortHdHudPack())
        return;
    for (i = 0; i < HD_LAYOUT_TEXTURE_COUNT; i++)
        if (sTextures[i].requested)
            Texture(renderer, i);
    /* The HD HUD pack (handhelds) is the battle HUD alone: its gauge pictures load before the first battle, one a
       frame, and stay, with the gauge cache and its own copies of them. The first battle had stalled on their decode
       (user, 26/11: "the first battle was slow, the second better"). */
    if (PortHdHudPack() && renderer && !SDL_getenv("KHCOM_HD_HUD_NO_PRELOAD")) {
        static const int kGauge[3] = { HD_LAYOUT_TEX_GAUGE, HD_LAYOUT_TEX_GAUGE_FACES, HD_LAYOUT_TEX_RIKU_FACES };
        static uint32_t lastStep;
        static int threadTried;
        uint32_t frame = PortFrameCount();
        int ow = 0, oh = 0;
#if __STDC_HOSTED__
        if (!threadTried) {
            threadTried = 1;
            for (i = 0; i < 3; i++) {
                char file[PORT_HD_PATH_MAX];
                const char* path = PortHdSpritePath(file, sizeof(file), kTextureFiles[kGauge[i]]);
                if (!sTextures[kGauge[i]].tried && path && path[0]) sTexPre[kGauge[i]].path = SDL_strdup(path);
            }
            sTexPreThread = SDL_CreateThread(TexturePreThread, "hd-gauge-preload", NULL);
            if (!sTexPreThread) TexturePreRelease(); /* decoded on the frame loop as before */
        }
#else
        threadTried = 1;
#endif
        if (frame == lastStep)
            return;
        for (i = 0; i < 3; i++)
            if (!sTextures[kGauge[i]].tried) {
                if (sTexPre[kGauge[i]].path && SDL_GetAtomicInt(&sTexPre[kGauge[i]].state) == 0)
                    return; /* still decoding */
                lastStep = frame;
                Texture(renderer, kGauge[i]);
                PortLog("hd hud preload: %s %s", kTextureFiles[kGauge[i]], sTextures[kGauge[i]].tex ? "loaded" : "missing");
                return;
            }
        if (SDL_strcmp(SDL_GetRendererName(renderer), SDL_SOFTWARE_RENDERER) != 0 || sCacheRenderer)
            ;
        else if (SDL_GetCurrentRenderOutputSize(renderer, &ow, &oh) && ow > 0 && oh > 0) {
            lastStep = frame;
            GaugeCachePrepare(renderer, SDL_min(ow, 1024), SDL_min(oh, 768));
            return;
        }
        if (sCacheRenderer)
            for (i = 0; i < 3; i++)
                if (!sCacheTextures[kGauge[i]].tried && sTextures[kGauge[i]].tex) {
                    lastStep = frame;
                    Texture(sCacheRenderer, kGauge[i]);
                    return;
                }
    }
}

/* The layout's sequence n: its bytes and size. Validate ranges before forming
   pointers, using division/subtraction so file-controlled products cannot wrap. */
static int TableRange(int size, int offset, int count, int stride) {
    return size >= 0 && offset >= 0 && offset <= size && count >= 0 &&
           count <= (size - offset) / stride;
}

static int IndexRange(int total, int first, int count) {
    return first >= 0 && first <= total && count >= 0 && count <= total - first;
}

static int ValidateSequence(const unsigned char* s, int size) {
    static const int stride[5] = { 44, 20, 4, 144, 36 };
    int counts[5], offsets[5], i;
    if (size < 48 || I32(s) != 0x44514553)
        return 0;
    for (i = 0; i < 5; i++) {
        counts[i] = I32(s + 8 + i * 8);
        offsets[i] = I32(s + 12 + i * 8);
        if (!TableRange(size, offsets[i], counts[i], stride[i]))
            return 0;
    }
    for (i = 0; i < counts[1]; i++) {
        int sprite = I32(s + offsets[1] + i * 20 + 16);
        if (sprite < 0 || sprite >= counts[0])
            return 0;
    }
    for (i = 0; i < counts[2]; i++) {
        const unsigned char* g = s + offsets[2] + i * 4;
        if (!IndexRange(counts[1], I16(g), I16(g + 2)))
            return 0;
    }
    for (i = 0; i < counts[3]; i++) {
        int group = I32(s + offsets[3] + i * 144 + 4);
        if (group < 0 || group >= counts[2])
            return 0;
    }
    for (i = 0; i < counts[4]; i++) {
        const unsigned char* g = s + offsets[4] + i * 36;
        if (!IndexRange(counts[3], I16(g), I16(g + 2)))
            return 0;
    }
    return 1;
}

static const unsigned char* Sequence(const HdLayout* l, int n, int* size) {
    const unsigned char* b;
    int count, table, start, end;
    if (!l || !l->data || l->size < 32)
        return NULL;
    b = l->data;
    count = I32(b + 24);
    table = I32(b + 28);
    if (n < 0 || n >= count || !TableRange(l->size, table, count, 4))
        return NULL;
    start = I32(b + table + 4 * n);
    end = n + 1 < count ? I32(b + table + 4 * (n + 1)) : l->size;
    if (start < 0 || end < start || end > l->size || end - start < 48 ||
        I32(b + start) != 0x44514553)
        return NULL;
    if (!l->validated && !ValidateSequence(b + start, end - start))
        return NULL;
    *size = end - start;
    return b + start;
}

static int ValidateLayout(const HdLayout* l) {
    int count, i, size;
    if (!l || !l->data || l->size < 32 || I32(l->data) != 0x4459414C)
        return 0;
    count = I32(l->data + 24);
    if (!TableRange(l->size, I32(l->data + 28), count, 4))
        return 0;
    for (i = 0; i < count; i++)
        if (!Sequence(l, i, &size))
            return 0;
    return 1;
}

int PortHdLayoutGroupFrames(int layout, int sequence, int group) {
    const HdLayout* l = Layout(layout);
    const unsigned char *s, *ag;
    int size, i, end = 0, count;
    if (!l || !(s = Sequence(l, sequence, &size)) || group < 0 || group >= I32(s + 40))
        return 0;
    ag = s + I32(s + 44) + group * 36;
    for (i = 0, count = I16(ag + 2); i < count; i++) {
        const unsigned char* a = s + I32(s + 36) + (I16(ag) + i) * 144;
        if (I32(a + 12) > end) end = I32(a + 12);
    }
    return end;
}

typedef struct Ctx {
    float x, y, px, py, sx, sy, rx, ry, rz;
    float c[4];
} Ctx;

static float Lerp(float t, float a, float b) { return a * (1.0f - t) + b * t; }

static void Color(uint32_t c, float* out) {
    out[0] = (c & 255) / 128.0f;
    out[1] = ((c >> 8) & 255) / 128.0f;
    out[2] = ((c >> 16) & 255) / 128.0f;
    out[3] = ((c >> 24) & 255) / 128.0f;
}

/* The polygon in (n vertices, a convex fan) cut to the rectangle clip (Sutherland-Hodgman), positions, texture
   coordinates and colours interpolated: what a mask lets through. Returns the vertices left in out (at most n + 4). */
static int ClipToRect(const SDL_Vertex* in, int n, const SDL_FRect* clip, SDL_Vertex* out) {
    SDL_Vertex a[12], b[12];
    int e, i, m = n;
    memcpy(a, in, sizeof(SDL_Vertex) * n);
    for (e = 0; e < 4 && m > 0; e++) {
        int k = 0;
        for (i = 0; i < m; i++) {
            const SDL_Vertex *p = &a[i], *q = &a[(i + 1) % m];
            float dp = e == 0 ? p->position.x - clip->x : e == 1 ? clip->x + clip->w - p->position.x
                       : e == 2 ? p->position.y - clip->y : clip->y + clip->h - p->position.y;
            float dq = e == 0 ? q->position.x - clip->x : e == 1 ? clip->x + clip->w - q->position.x
                       : e == 2 ? q->position.y - clip->y : clip->y + clip->h - q->position.y;
            if (dp >= 0)
                b[k++] = *p;
            if ((dp >= 0) != (dq >= 0) && k < 12) {
                float f = dp / (dp - dq);
                SDL_Vertex v;
                v.position.x = p->position.x + (q->position.x - p->position.x) * f;
                v.position.y = p->position.y + (q->position.y - p->position.y) * f;
                v.tex_coord.x = p->tex_coord.x + (q->tex_coord.x - p->tex_coord.x) * f;
                v.tex_coord.y = p->tex_coord.y + (q->tex_coord.y - p->tex_coord.y) * f;
                v.color.r = p->color.r + (q->color.r - p->color.r) * f;
                v.color.g = p->color.g + (q->color.g - p->color.g) * f;
                v.color.b = p->color.b + (q->color.b - p->color.b) * f;
                v.color.a = p->color.a + (q->color.a - p->color.a) * f;
                b[k++] = v;
            }
        }
        m = k;
        memcpy(a, b, sizeof(SDL_Vertex) * m);
    }
    memcpy(out, a, sizeof(SDL_Vertex) * m);
    return m;
}

/* SDL's software renderer (handhelds): an unturned quad of one colour is a scaled copy, many times cheaper than its
   triangle rasteriser (the HD gauge cost five frames' worth of instructions there). The source rectangle is clamped
   inside the texture, which SDL's own conversion did not do. Mirrored quads use mirrored copies of the picture;
   turned quads and gradients keep the triangles. */
static int SoftwareCopy(SDL_Renderer* r, const HdLayoutTexture* t, const SDL_Vertex* v, const SDL_Vertex* over,
                        int bright, const float* tu, const float* tv, int blend) {
    static int software = -1;
    SDL_Texture* tex = t->tex;
    SDL_FRect src, dst;
    float x0 = v[0].position.x, x1 = v[1].position.x, y0 = v[0].position.y, y1 = v[2].position.y, q;
    float u0 = tu[0], u1 = tu[1], w0 = tv[0], w1 = tv[2];
    int k, flip = 0;
    if (software < 0) software = SDL_strcmp(SDL_GetRendererName(r), SDL_SOFTWARE_RENDERER) == 0 && !SDL_getenv("KHCOM_HD_GAUGE_TRIANGLES");
    if (!software)
        return 0;
    /* corners 0 1 / 2 3: unturned means rows and columns share coordinates */
    if (SDL_fabsf(v[0].position.y - v[1].position.y) > 0.01f || SDL_fabsf(v[2].position.y - v[3].position.y) > 0.01f ||
        SDL_fabsf(v[0].position.x - v[2].position.x) > 0.01f || SDL_fabsf(v[1].position.x - v[3].position.x) > 0.01f)
        return 0;
    /* drawn leftward or upward: the same rectangle with its texture coordinates swapped, then a picture running the
       other way is the mirrored copy's (its coordinates 1 - u) */
    if (x1 < x0) { q = x0; x0 = x1; x1 = q; q = u0; u0 = u1; u1 = q; }
    if (y1 < y0) { q = y0; y0 = y1; y1 = q; q = w0; w0 = w1; w1 = q; }
    if (x1 - x0 < 0.01f || y1 - y0 < 0.01f)
        return 0;
    if (u1 < u0) { flip |= 1; u0 = 1.0f - u0; u1 = 1.0f - u1; }
    if (w1 < w0) { flip |= 2; w0 = 1.0f - w0; w1 = 1.0f - w1; }
    if (flip && !(tex = t->flipped[flip]))
        return 0;
    for (k = 1; k < 4; k++)
        if (v[k].color.r != v[0].color.r || v[k].color.g != v[0].color.g || v[k].color.b != v[0].color.b ||
            v[k].color.a != v[0].color.a || (bright && (over[k].color.r != over[0].color.r ||
            over[k].color.g != over[0].color.g || over[k].color.b != over[0].color.b)))
            return 0;
    src.x = SDL_clamp(u0 * t->texW, 0.0f, (float)t->texW);
    src.y = SDL_clamp(w0 * t->texH, 0.0f, (float)t->texH);
    src.w = SDL_clamp(u1 * t->texW, 0.0f, (float)t->texW) - src.x;
    src.h = SDL_clamp(w1 * t->texH, 0.0f, (float)t->texH) - src.y;
    if (src.w <= 0.0f) { src.w = 1.0f; if (src.x >= t->texW) src.x = (float)t->texW - 1.0f; } /* a stretched column */
    if (src.h <= 0.0f) { src.h = 1.0f; if (src.y >= t->texH) src.y = (float)t->texH - 1.0f; }
    dst.x = x0; dst.y = y0;
    dst.w = x1 - x0; dst.h = y1 - y0;
    SDL_SetTextureBlendMode(tex, blend == 1 ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND);
    SDL_SetTextureColorModFloat(tex, v[0].color.r, v[0].color.g, v[0].color.b);
    SDL_SetTextureAlphaModFloat(tex, v[0].color.a);
    SDL_RenderTexture(r, tex, &src, &dst);
    if (bright) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_ADD);
        SDL_SetTextureColorModFloat(tex, over[0].color.r, over[0].color.g, over[0].color.b);
        SDL_RenderTexture(r, tex, &src, &dst);
    }
    SDL_SetTextureColorModFloat(tex, 1.0f, 1.0f, 1.0f);
    SDL_SetTextureAlphaModFloat(tex, 1.0f);
    return 1;
}

static SDL_Surface* sCacheSurface;

/* A turned quad drawn straight into the gauge cache's surface (corners top-left, top-right, bottom-left,
   bottom-right: a parallelogram), nearest texel, SDL's own 8-bit blend (BLEND: c = s a + d (1 - a), alpha
   a + d (1 - a); ADD: c = s a + d). SDL's triangle rasteriser cost about 620 instructions a pixel there; the low-HP
   alarm turns four large pieces and their bright pass every frame (user, 26/11: slow again at low HP). Only one
   colour for the whole quad; otherwise 0 and SDL draws it. */
#define DIV255(x) (((x) + 1u + ((x) >> 8)) >> 8) /* exact for x <= 255 * 255 */
/* the rebuild's covered columns per row, kept by the rasteriser (sCacheSpan), so the picture need not be scanned;
   anything SDL draws into the cache instead clears sSpanTracked and the picture is scanned */
static int sSpanTracking, sSpanTracked;
static int16_t* sCacheSpan;

static unsigned ColourByte(float c) { return (unsigned)(SDL_clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f); }

/* Smooth sampling for the cache (KHCOM_HD_GAUGE_SMOOTH, user 27/11: "lo mas smooth posible para 640x480"): the
   picture premultiplied and area-filtered once to the scale the cache draws it at, per axis (the HD gauge is drawn
   at about half its texels at 640x480), then four texels of that copy weighted in 8-bit fixed point, two channels a
   multiply, with no division. The float filter of the full picture (KHCOM_HD_GAUGE_BILINEAR) cost the GA36 about
   20 more slow frames in 1000 and still aliased where the picture is drawn smaller than half. Each copy has a
   texel of border, its edge repeated, so the four reads need no clamping. */
typedef struct {
    const SDL_Surface* pic; /* the picture it was made from */
    int qu, qv;             /* texels of the picture a copy texel, in quarters (4: the picture's own) */
    int w, h, pitch;        /* the copy's size, border excluded; pitch in texels */
    uint32_t* px;           /* ARGB premultiplied, origin at the border's corner */
} GaugeMip;
#define GAUGE_MIPS 16
static GaugeMip sMips[GAUGE_MIPS];

static void GaugeMipsRelease(void) {
    int i;
    for (i = 0; i < GAUGE_MIPS; i++) SDL_free(sMips[i].px);
    memset(sMips, 0, sizeof(sMips));
}

/* texels of the picture per drawn pixel along one texture axis -> quarters, 4 (none) below 1.25 */
static int GaugeMipQuarters(float texelsPerPixel) {
    if (!(texelsPerPixel >= 1.25f)) return 4;
    return texelsPerPixel >= 8.0f ? 32 : (int)(texelsPerPixel * 4.0f + 0.5f);
}

/* one axis of the area filter: for each output texel, the source texels it covers and their weights (16.16) */
static void GaugeMipAxis(int n, int q, int on, int* first, int* count, int32_t* weight /* on * 10 */) {
    const float k = q / 4.0f;
    int o;
    for (o = 0; o < on; o++) {
        float a = o * k, b = SDL_min((o + 1) * k, (float)n);
        int s0 = (int)a, s, c = 0;
        for (s = s0; s < n && s < b && c < 10; s++, c++) {
            float lo = SDL_max(a, (float)s), hi = SDL_min(b, (float)(s + 1));
            weight[o * 10 + c] = (int32_t)((hi - lo) / (b - a) * 65536.0f + 0.5f);
        }
        first[o] = s0;
        count[o] = c;
    }
}

static const GaugeMip* GaugeMipGet(const SDL_Surface* pic, int qu, int qv) {
    GaugeMip* m = NULL;
    const unsigned char* src = (const unsigned char*)pic->pixels;
    int i, x, y, w, h, pitch, *fx = NULL, *cx = NULL, *fy = NULL, *cy = NULL;
    int32_t *wx = NULL, *wy = NULL;
    uint32_t* row = NULL; /* one source row filtered across, 4 channels 8.8 */
    Uint64 t0 = SDL_GetPerformanceCounter();
    for (i = 0; i < GAUGE_MIPS; i++)
        if (sMips[i].px && sMips[i].pic == pic && sMips[i].qu == qu && sMips[i].qv == qv)
            return &sMips[i];
    for (i = 0; i < GAUGE_MIPS && !m; i++)
        if (!sMips[i].px) m = &sMips[i];
    if (!m) { /* all made (an animation's many scales): the closest copy of this picture */
        const GaugeMip* best = NULL;
        int bestD = INT_MAX;
        for (i = 0; i < GAUGE_MIPS; i++) {
            const int d = SDL_abs(sMips[i].qu - qu) + SDL_abs(sMips[i].qv - qv);
            if (sMips[i].pic == pic && d < bestD) { best = &sMips[i]; bestD = d; }
        }
        return best;
    }
    w = (pic->w * 4 + qu - 1) / qu;
    h = (pic->h * 4 + qv - 1) / qv;
    pitch = w + 2;
    m->px = (uint32_t*)SDL_malloc(sizeof(uint32_t) * (size_t)pitch * (size_t)(h + 2));
    fx = (int*)SDL_malloc(sizeof(int) * (size_t)(w + h) * 2);
    wx = (int32_t*)SDL_malloc(sizeof(int32_t) * 10 * (size_t)(w + h));
    row = (uint32_t*)SDL_malloc(sizeof(uint32_t) * 4 * (size_t)w * (size_t)pic->h);
    if (!m->px || !fx || !wx || !row) {
        SDL_free(m->px); SDL_free(fx); SDL_free(wx); SDL_free(row);
        m->px = NULL;
        return NULL;
    }
    cx = fx + w; fy = cx + w; cy = fy + h;
    wy = wx + 10 * w;
    GaugeMipAxis(pic->w, qu, w, fx, cx, wx);
    GaugeMipAxis(pic->h, qv, h, fy, cy, wy);
    /* across: premultiplied (8.8 per channel after the weights) */
    for (y = 0; y < pic->h; y++) {
        const unsigned char* s = src + (size_t)y * pic->pitch;
        for (x = 0; x < w; x++) {
            uint32_t r = 0, g = 0, b = 0, a = 0;
            int c;
            for (c = 0; c < cx[x]; c++) {
                const unsigned char* p = s + (size_t)(fx[x] + c) * 4;
                const uint32_t wt = (uint32_t)wx[x * 10 + c], pa = p[3];
                r += DIV255(p[0] * pa) * wt; g += DIV255(p[1] * pa) * wt; b += DIV255(p[2] * pa) * wt; a += pa * wt;
            }
            row[((size_t)y * w + x) * 4 + 0] = (r + 128) >> 8; row[((size_t)y * w + x) * 4 + 1] = (g + 128) >> 8;
            row[((size_t)y * w + x) * 4 + 2] = (b + 128) >> 8; row[((size_t)y * w + x) * 4 + 3] = (a + 128) >> 8;
        }
    }
    /* down, into the copy inside its border */
    for (y = 0; y < h; y++) {
        uint32_t* d = m->px + (size_t)(y + 1) * pitch + 1;
        for (x = 0; x < w; x++) {
            uint64_t ch[4] = { 0, 0, 0, 0 };
            int c, k;
            for (c = 0; c < cy[y]; c++) {
                const uint32_t* p = row + ((size_t)(fy[y] + c) * w + x) * 4;
                const uint64_t wt = (uint32_t)wy[y * 10 + c];
                for (k = 0; k < 4; k++) ch[k] += p[k] * wt;
            }
            for (k = 0; k < 4; k++) ch[k] = SDL_min((ch[k] + (1u << 23)) >> 24, 255u);
            ch[0] = SDL_min(ch[0], ch[3]); ch[1] = SDL_min(ch[1], ch[3]); ch[2] = SDL_min(ch[2], ch[3]);
            d[x] = (uint32_t)(ch[3] << 24 | ch[0] << 16 | ch[1] << 8 | ch[2]);
        }
        d[-1] = d[0];
        d[w] = d[w - 1];
    }
    memcpy(m->px, m->px + pitch, sizeof(uint32_t) * (size_t)pitch);
    memcpy(m->px + (size_t)(h + 1) * pitch, m->px + (size_t)h * pitch, sizeof(uint32_t) * (size_t)pitch);
    SDL_free(fx); SDL_free(wx); SDL_free(row);
    m->pic = pic;
    m->qu = qu;
    m->qv = qv;
    m->w = w;
    m->h = h;
    m->pitch = pitch;
    PortLog("gauge cache: smooth copy %dx%d of %dx%d (%.2f x %.2f texels a texel) in %.2f ms", w, h, pic->w, pic->h,
            qu / 4.0f, qv / 4.0f, (SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)SDL_GetPerformanceFrequency());
    return m;
}

/* four premultiplied texels around (U, V) (16.16 in the copy's texels, its border excluded), 8-bit weights */
static uint32_t GaugeMipSample(const GaugeMip* m, int32_t U, int32_t V) {
    const int32_t uu = U - 32768 + 65536, vv = V - 32768 + 65536; /* + the border */
    const int ax = SDL_min(uu >> 16, m->w), ay = SDL_min(vv >> 16, m->h);
    const uint32_t* p = m->px + (size_t)ay * m->pitch + ax;
    const uint32_t fx = ((uint32_t)uu >> 8) & 255u, fy = ((uint32_t)vv >> 8) & 255u;
    const uint32_t w11 = (fx * fy + 128) >> 8, w10 = fx - w11, w01 = fy - w11, w00 = 256 - fx - fy + w11;
    const uint32_t p00 = p[0], p10 = p[1], p01 = p[m->pitch], p11 = p[m->pitch + 1];
    /* each lane stays under 255 x 256: the weights add to 256 */
    const uint32_t rb = (p00 & 0x00FF00FFu) * w00 + (p10 & 0x00FF00FFu) * w10 + (p01 & 0x00FF00FFu) * w01 +
                        (p11 & 0x00FF00FFu) * w11;
    const uint32_t ag = ((p00 >> 8) & 0x00FF00FFu) * w00 + ((p10 >> 8) & 0x00FF00FFu) * w10 +
                        ((p01 >> 8) & 0x00FF00FFu) * w01 + ((p11 >> 8) & 0x00FF00FFu) * w11;
    return ((rb >> 8) & 0x00FF00FFu) | (ag & 0xFF00FF00u);
}

/* A quad drawn straight into the gauge cache's surface (corners top-left, top-right, bottom-left, bottom-right: a
   parallelogram), nearest texel, SDL's own 8-bit blend (BLEND: c = s a + d (1 - a), alpha a + d (1 - a); ADD:
   c = s a + d), and the PS2's bright second pass (ADD, `over`) on the same texel in the same walk. Each row walks
   only the columns inside the quad, in 16.16 fixed point. SDL's colour-modulated copies and triangles cost the
   console 11-34 ms a rebuild (GA36 RC 0.8.6 diagnostic, user 26/11). One colour a quad; otherwise 0 and SDL draws
   it. */
static int CacheRasterQuad(const HdLayoutTexture* t, const SDL_Vertex* v, const SDL_Vertex* over, const SDL_FRect* clip,
                           int add) {
    const SDL_Surface* pic;
    const unsigned char* tex;
    int which = (int)(t - sCacheTextures), x0, y0, x1, y1, y, k, tw, th, tpitch, pitch;
    float ex = v[1].position.x - v[0].position.x, ey = v[1].position.y - v[0].position.y;
    float fx = v[2].position.x - v[0].position.x, fy = v[2].position.y - v[0].position.y, det, minx, miny, maxx, maxy;
    float ia, ib, ic, id, dua, dub, dva, dvb;
    unsigned cr, cg, cb, ca, orr = 0, og = 0, ob = 0;
    uint32_t* dst;
    if (!sCacheSurface || which < 0 || which >= HD_LAYOUT_TEXTURE_COUNT || !(pic = sPictures[which][0]))
        return 0;
    for (k = 1; k < 4; k++)
        if (v[k].color.r != v[0].color.r || v[k].color.g != v[0].color.g || v[k].color.b != v[0].color.b ||
            v[k].color.a != v[0].color.a || (over && (over[k].color.r != over[0].color.r ||
            over[k].color.g != over[0].color.g || over[k].color.b != over[0].color.b)))
            return 0;
    det = ex * fy - ey * fx;
    if (det > -0.01f && det < 0.01f)
        return 1; /* no area */
    if (SDL_fabsf(v[3].position.x - (v[1].position.x + fx)) > 0.5f || SDL_fabsf(v[3].position.y - (v[1].position.y + fy)) > 0.5f)
        return 0; /* not a parallelogram */
    SDL_FlushRenderer(sCacheRenderer); /* what SDL queued before goes under */
    minx = maxx = v[0].position.x;
    miny = maxy = v[0].position.y;
    for (k = 1; k < 4; k++) {
        minx = SDL_min(minx, v[k].position.x); maxx = SDL_max(maxx, v[k].position.x);
        miny = SDL_min(miny, v[k].position.y); maxy = SDL_max(maxy, v[k].position.y);
    }
    if (clip) {
        minx = SDL_max(minx, clip->x); miny = SDL_max(miny, clip->y);
        maxx = SDL_min(maxx, clip->x + clip->w); maxy = SDL_min(maxy, clip->y + clip->h);
    }
    x0 = SDL_max(0, (int)SDL_floorf(minx)); y0 = SDL_max(0, (int)SDL_floorf(miny));
    x1 = SDL_min(sCacheSurface->w, (int)SDL_ceilf(maxx)); y1 = SDL_min(sCacheSurface->h, (int)SDL_ceilf(maxy));
    if (x0 >= x1 || y0 >= y1)
        return 1;
    /* pixel centre -> (a, b) across the two edges, and the texture point there */
    ia = fy / det; ib = -fx / det; ic = -ey / det; id = ex / det;
    dua = v[1].tex_coord.x - v[0].tex_coord.x; dub = v[2].tex_coord.x - v[0].tex_coord.x;
    dva = v[1].tex_coord.y - v[0].tex_coord.y; dvb = v[2].tex_coord.y - v[0].tex_coord.y;
    tw = pic->w; th = pic->h; tpitch = pic->pitch;
    tex = (const unsigned char*)pic->pixels;
    cr = ColourByte(v[0].color.r); cg = ColourByte(v[0].color.g); cb = ColourByte(v[0].color.b); ca = ColourByte(v[0].color.a);
    if (over) { orr = ColourByte(over[0].color.r); og = ColourByte(over[0].color.g); ob = ColourByte(over[0].color.b); }
    pitch = sCacheSurface->pitch / 4;
    dst = (uint32_t*)sCacheSurface->pixels;
    /* Opt-in (KHCOM_HD_GAUGE_BILINEAR=1): its rebuilds during a hit's animation cost the GA36 about 20 more slow
       frames in 1000 against Riku in HD (27/11, three runs each). */
    static int bilinear = -1;
    static int smooth = -1;
    if (bilinear < 0) bilinear = SDL_getenv("KHCOM_HD_GAUGE_BILINEAR") != NULL && SDL_getenv("KHCOM_HD_GAUGE_NEAREST") == NULL;
    if (smooth < 0) smooth = SDL_getenv("KHCOM_HD_GAUGE_SMOOTH") != NULL && SDL_getenv("KHCOM_HD_GAUGE_NEAREST") == NULL;
    {
        /* per pixel step in x, 16.16: (a, b) and texels */
        const float sa_ = ia, sb_ = ic;
        const float su = (dua * ia + dub * ic) * tw, sv = (dva * ia + dvb * ic) * th;
        const int32_t dA = (int32_t)(sa_ * 65536.0f), dB = (int32_t)(sb_ * 65536.0f);
        const int32_t dU = (int32_t)(su * 65536.0f), dV = (int32_t)(sv * 65536.0f);
        const GaugeMip* mip = NULL;
        float mu = 1.0f, mv = 1.0f;
        int32_t dMU = 0, dMV = 0;
        uint32_t kr = 0, kg = 0, kb = 0, kor = 0, kog = 0, kob = 0;
        if (smooth) {
            /* texels of the picture per pixel along u and v: the length of each one's gradient over the screen */
            const float uy = (dua * ib + dub * id) * tw, vy = (dva * ib + dvb * id) * th;
            const int qu = GaugeMipQuarters(SDL_sqrtf(su * su + uy * uy)), qv = GaugeMipQuarters(SDL_sqrtf(sv * sv + vy * vy));
            if ((mip = GaugeMipGet(pic, qu, qv)) != NULL) {
                mu = 4.0f / mip->qu; mv = 4.0f / mip->qv; /* its own: a full table gives the closest */
                dMU = (int32_t)(su * mu * 65536.0f); dMV = (int32_t)(sv * mv * 65536.0f);
                /* premultiplied texel times the vertex colour and alpha: one multiply a channel */
                kr = DIV255(cr * ca); kg = DIV255(cg * ca); kb = DIV255(cb * ca);
                kor = DIV255(orr * ca); kog = DIV255(og * ca); kob = DIV255(ob * ca);
            }
        }
        for (y = y0; y < y1; y++) {
            float py = y + 0.5f - v[0].position.y, pxs = x0 + 0.5f - v[0].position.x;
            float a = ia * pxs + ib * py, b = ic * pxs + id * py, lo = (float)x0, hi = (float)x1;
            int xs, xe, x, first = -1, last = -1;
            int32_t A, B, U, V;
            uint32_t* line;
            /* the columns where 0 <= a < 1 and 0 <= b < 1 (a pixel of margin: the fixed-point test decides) */
            if (ia > 1e-6f) { lo = SDL_max(lo, x0 - a / ia - 1); hi = SDL_min(hi, x0 + (1 - a) / ia + 1); }
            else if (ia < -1e-6f) { lo = SDL_max(lo, x0 + (1 - a) / ia - 1); hi = SDL_min(hi, x0 - a / ia + 1); }
            else if (a < 0 || a >= 1) continue;
            if (ic > 1e-6f) { lo = SDL_max(lo, x0 - b / ic - 1); hi = SDL_min(hi, x0 + (1 - b) / ic + 1); }
            else if (ic < -1e-6f) { lo = SDL_max(lo, x0 + (1 - b) / ic - 1); hi = SDL_min(hi, x0 - b / ic + 1); }
            else if (b < 0 || b >= 1) continue;
            xs = SDL_max(x0, (int)SDL_floorf(lo));
            xe = SDL_min(x1, (int)SDL_ceilf(hi));
            if (xs >= xe) continue;
            a += ia * (xs - x0);
            b += ic * (xs - x0);
            A = (int32_t)(a * 65536.0f); B = (int32_t)(b * 65536.0f);
            U = (int32_t)((v[0].tex_coord.x + a * dua + b * dub) * tw * 65536.0f);
            V = (int32_t)((v[0].tex_coord.y + a * dva + b * dvb) * th * 65536.0f);
            line = dst + (size_t)y * pitch;
            if (mip) {
                int32_t MU = (int32_t)((v[0].tex_coord.x + a * dua + b * dub) * tw * mu * 65536.0f);
                int32_t MV = (int32_t)((v[0].tex_coord.y + a * dva + b * dvb) * th * mv * 65536.0f);
                for (x = xs; x < xe; x++, A += dA, B += dB, U += dU, V += dV, MU += dMU, MV += dMV) {
                    uint32_t p, d, sa, pr, pg, pb, dr, dg, db, da;
                    if ((uint32_t)A >= 65536u || (uint32_t)B >= 65536u || (uint32_t)U >= (uint32_t)tw << 16 ||
                        (uint32_t)V >= (uint32_t)th << 16 || MU < 0 || MV < 0)
                        continue;
                    p = GaugeMipSample(mip, MU, MV);
                    if (p < 0x01000000u)
                        continue; /* no coverage */
                    sa = DIV255((p >> 24) * ca);
                    if (!sa)
                        continue;
                    pr = (p >> 16) & 255; pg = (p >> 8) & 255; pb = p & 255;
                    d = line[x];
                    dr = (d >> 16) & 255; dg = (d >> 8) & 255; db = d & 255; da = d >> 24;
                    if (add) {
                        dr = SDL_min(dr + DIV255(pr * kr), 255u); dg = SDL_min(dg + DIV255(pg * kg), 255u);
                        db = SDL_min(db + DIV255(pb * kb), 255u);
                    } else if (sa == 255) {
                        dr = DIV255(pr * kr); dg = DIV255(pg * kg); db = DIV255(pb * kb); da = 255;
                    } else {
                        const uint32_t inv = 255 - sa;
                        dr = DIV255(pr * kr) + DIV255(dr * inv); dg = DIV255(pg * kg) + DIV255(dg * inv);
                        db = DIV255(pb * kb) + DIV255(db * inv); da = sa + DIV255(da * inv);
                        dr = SDL_min(dr, 255u); dg = SDL_min(dg, 255u); db = SDL_min(db, 255u);
                    }
                    if (over) { /* the bright pass: ADD of the texel times the excess colour */
                        dr = SDL_min(dr + DIV255(pr * kor), 255u); dg = SDL_min(dg + DIV255(pg * kog), 255u);
                        db = SDL_min(db + DIV255(pb * kob), 255u);
                    }
                    line[x] = (da << 24) | (dr << 16) | (dg << 8) | db;
                    if (first < 0) first = x;
                    last = x;
                }
            } else
            for (x = xs; x < xe; x++, A += dA, B += dB, U += dU, V += dV) {
                const unsigned char* sp;
                unsigned char smooth[4];
                unsigned sa, sr, sg, sb;
                uint32_t d;
                int tx, ty;
                if ((uint32_t)A >= 65536u || (uint32_t)B >= 65536u)
                    continue;
                tx = U >> 16; ty = V >> 16;
                if ((unsigned)tx >= (unsigned)tw || (unsigned)ty >= (unsigned)th)
                    continue;
                sp = tex + (size_t)ty * tpitch + (size_t)tx * 4;
                if (bilinear) {
                    /* the four texels around the sample point, weighted (1/16 of a texel), colour averaged over their
                       coverage: the gauge is drawn here only when it changes, so smoothing costs no steady frame (the
                       nearest texel left its ring and bars stepped at 640x480, user 27/11) */
                    const int32_t uu = U - 32768, vv = V - 32768;
                    const int ax = SDL_clamp(uu >> 16, 0, tw - 1), ay = SDL_clamp(vv >> 16, 0, th - 1);
                    const int bx = SDL_min(ax + 1, tw - 1), by = SDL_min(ay + 1, th - 1);
                    const unsigned wx = uu < 0 ? 0u : ((uint32_t)uu >> 12) & 15u, wy = vv < 0 ? 0u : ((uint32_t)vv >> 12) & 15u;
                    const unsigned w[4] = { (16 - wx) * (16 - wy), wx * (16 - wy), (16 - wx) * wy, wx * wy };
                    const unsigned char* q[4] = { tex + (size_t)ay * tpitch + (size_t)ax * 4, tex + (size_t)ay * tpitch + (size_t)bx * 4,
                                                  tex + (size_t)by * tpitch + (size_t)ax * 4, tex + (size_t)by * tpitch + (size_t)bx * 4 };
                    unsigned pa = 0, pr = 0, pg = 0, pb = 0, i4;
                    for (i4 = 0; i4 < 4; i4++) {
                        const unsigned wa = q[i4][3] * w[i4];
                        pa += wa; pr += q[i4][0] * wa; pg += q[i4][1] * wa; pb += q[i4][2] * wa;
                    }
                    if (pa < 256u)
                        continue; /* under one level of coverage */
                    {
                        const float inv = 1.0f / (float)pa;
                        smooth[0] = (unsigned char)(pr * inv + 0.5f); smooth[1] = (unsigned char)(pg * inv + 0.5f);
                        smooth[2] = (unsigned char)(pb * inv + 0.5f); smooth[3] = (unsigned char)((pa + 128) >> 8);
                    }
                    sp = smooth;
                }
                if (!sp[3])
                    continue;
                sa = DIV255(sp[3] * ca);
                if (!sa)
                    continue;
                d = line[x];
                {
                    unsigned dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255, da = d >> 24;
                    sr = DIV255(sp[0] * cr); sg = DIV255(sp[1] * cg); sb = DIV255(sp[2] * cb);
                    if (add) {
                        dr = SDL_min(dr + DIV255(sr * sa), 255u); dg = SDL_min(dg + DIV255(sg * sa), 255u);
                        db = SDL_min(db + DIV255(sb * sa), 255u);
                    } else if (sa == 255) {
                        dr = sr; dg = sg; db = sb; da = 255;
                    } else {
                        unsigned inv = 255 - sa;
                        dr = DIV255(sr * sa + dr * inv); dg = DIV255(sg * sa + dg * inv); db = DIV255(sb * sa + db * inv);
                        da = sa + DIV255(da * inv);
                    }
                    if (over) { /* the bright pass: ADD of the texel times the excess colour */
                        dr = SDL_min(dr + DIV255(DIV255(sp[0] * orr) * sa), 255u);
                        dg = SDL_min(dg + DIV255(DIV255(sp[1] * og) * sa), 255u);
                        db = SDL_min(db + DIV255(DIV255(sp[2] * ob) * sa), 255u);
                    }
                    line[x] = (da << 24) | (dr << 16) | (dg << 8) | db;
                }
                if (first < 0) first = x;
                last = x;
            }
            if (sSpanTracking && first >= 0) {
                int16_t* span = sCacheSpan + y * 2;
                if (span[0] < 0 || first < span[0]) span[0] = (int16_t)first;
                if (last > span[1]) span[1] = (int16_t)last;
            }
        }
    }
    return 1;
}

/* The gauge cache's dry run: what would be drawn goes into a hash instead of the renderer. */
static int sGeoDry;
static uint32_t sGeoHash;
static float sGeoX0, sGeoY0, sGeoX1, sGeoY1; /* the dry run's box (the enemy cache's size) */
static void GeoMix(const void* p, size_t n) {
    const unsigned char* b = (const unsigned char*)p;
    while (n--) sGeoHash = (sGeoHash ^ *b++) * 16777619u;
}

/* One sprite of a part. A sprite with no texture at all (its UVs one point) is a mask: its box is returned in mask
   (1) and limits what the group draws after it, the way the gauge's ring shows only the turned quarters' part inside
   the box (the remaster's gauge.lad: groups 27-29). */
/* The player gauge's face backdrop (gauge.lad and its remastered UK_ version, sequence 1, sprite 12: four quarters of
   a half translucent dark disc, radius 27) stops short of the ring's inner outline (37). Over CoM's bright rooms the
   floor showed through that band as a bright crescent between the face and the ring, widest at the ring's end (user
   27/11). Under the ring it is drawn out to the outline, with Re:CoM's colour; the quarter the ring leaves open keeps
   Re:CoM's size (the user preferred it to a full larger disc). KHCOM_HD_GAUGE_BACKDROP_ORIGINAL keeps Re:CoM's. */
static int GaugeBackdropSprite(const HdLayoutTexture* t, const unsigned char* s, const unsigned char* sp) {
    static int original = -1;
    if (original < 0) original = SDL_getenv("KHCOM_HD_GAUGE_BACKDROP_ORIGINAL") != NULL;
    if (original || (t != &sTextures[HD_LAYOUT_TEX_GAUGE] && t != &sCacheTextures[HD_LAYOUT_TEX_GAUGE]))
        return 0;
    return sp == s + I32(s + 12) + 12 * 44 && I32(s + 8) > 12 && (uint32_t)I32(sp + 28) == 0x40808080u &&
           ((I32(sp + 4) == 180 && I32(sp + 8) == 4) || (I32(sp + 4) == 360 && I32(sp + 8) == 8)); /* gauge.lad, UK_ */
}

static int DrawSprite(SDL_Renderer* r, const HdLayoutTexture* t, const unsigned char* s, const Ctx* c,
                      const unsigned char* part, float uvScale, float ox, float oy, float scale, int blend,
                      const SDL_FRect* clip, SDL_FRect* mask) {
    static const int kIndex[6] = { 0, 1, 2, 1, 3, 2 };
    const unsigned char* sp = s + I32(s + 12) + I32(part + 16) * 44; /* sprites: count at 8, offset at 12 */
    float L = (float)I32(part), T = (float)I32(part + 4), R = (float)I32(part + 8), B = (float)I32(part + 12);
    float cx[4] = { L, R, L, R }, cy[4] = { T, T, B, B };
    /* a zero-wide (or zero-tall) source is one texel column (row) stretched over the part: the gauge's bars */
    int su0 = I32(sp + 4), sv0 = I32(sp + 8), su1 = I32(sp + 12), sv1 = I32(sp + 16);
    float u0 = (su0 == su1 ? su0 + 0.5f : (float)su0) * uvScale / t->w, v0 = (sv0 == sv1 ? sv0 + 0.5f : (float)sv0) * uvScale / t->h;
    float u1 = (su0 == su1 ? su1 + 0.5f : (float)su1) * uvScale / t->w, v1 = (sv0 == sv1 ? sv1 + 0.5f : (float)sv1) * uvScale / t->h;
    float tu[4] = { u0, u1, u0, u1 }, tv[4] = { v0, v0, v1, v1 };
    float cr = SDL_cosf(-c->rz), sr = SDL_sinf(-c->rz), crx = SDL_cosf(-c->rx), cry = SDL_cosf(-c->ry);
    SDL_Vertex v[4], over[4];
    int bright = 0, backdrop = GaugeBackdropSprite(t, s, sp);
    int k;
    if (backdrop && !(L > 0.0f && T < 0.0f)) /* the three quarters the ring covers, out to its inner outline (sprite
                                                    13's quarters, 37 from the centre); the open one stays Re:CoM's */
        for (k = 0; k < 4; k++) {
            cx[k] *= 36.5f / 27.0f;
            cy[k] *= 36.5f / 27.0f;
        }
    for (k = 0; k < 4; k++) {
        float col[4], x = cx[k] + c->px, y = cy[k] + c->py, nx;
        x *= c->sx;
        y *= c->sy;
        y *= crx; /* a turn about X or Y, seen flat: the picture narrows */
        x *= cry;
        nx = x * cr - y * sr;
        y = x * sr + y * cr;
        x = nx + c->x;
        y += c->y;
        Color((uint32_t)I32(sp + 28 + 4 * k), col);
        v[k].position.x = ox + x * scale;
        v[k].position.y = oy + y * scale;
        v[k].color.r = SDL_min(1.0f, col[0] * c->c[0]);
        v[k].color.g = SDL_min(1.0f, col[1] * c->c[1]);
        v[k].color.b = SDL_min(1.0f, col[2] * c->c[2]);
        v[k].color.a = SDL_min(1.0f, col[3] * c->c[3]);
        /* the PS2's modulate goes to twice the texel (0x80 is 1.0, 0xFF nearly 2.0): what a vertex colour asks past
           1.0 is added in a second pass (the enemy gauge's green is 1.16/1.81/0.06 at the top) */
        over[k].position = v[k].position;
        over[k].color.r = SDL_max(0.0f, col[0] * c->c[0] - 1.0f);
        over[k].color.g = SDL_max(0.0f, col[1] * c->c[1] - 1.0f);
        over[k].color.b = SDL_max(0.0f, col[2] * c->c[2] - 1.0f);
        over[k].color.a = v[k].color.a;
        bright |= over[k].color.r > 0.0f || over[k].color.g > 0.0f || over[k].color.b > 0.0f;
        v[k].tex_coord.x = over[k].tex_coord.x = tu[k];
        v[k].tex_coord.y = over[k].tex_coord.y = tv[k];
    }
    if (sGeoDry) {
        for (k = 0; k < 4; k++) {
            sGeoX0 = SDL_min(sGeoX0, v[k].position.x); sGeoX1 = SDL_max(sGeoX1, v[k].position.x);
            sGeoY0 = SDL_min(sGeoY0, v[k].position.y); sGeoY1 = SDL_max(sGeoY1, v[k].position.y);
        }
        GeoMix(v, sizeof(v));
        GeoMix(&bright, sizeof(bright));
        GeoMix(&blend, sizeof(blend));
        GeoMix(&t, sizeof(t));
        if (clip) GeoMix(clip, sizeof(*clip));
    }
    if (su0 == su1 && sv0 == sv1) {
        float x0 = v[0].position.x, y0 = v[0].position.y, x1 = x0, y1 = y0;
        for (k = 1; k < 4; k++) {
            x0 = SDL_min(x0, v[k].position.x);
            y0 = SDL_min(y0, v[k].position.y);
            x1 = SDL_max(x1, v[k].position.x);
            y1 = SDL_max(y1, v[k].position.y);
        }
        mask->x = x0;
        mask->y = y0;
        mask->w = x1 - x0;
        mask->h = y1 - y0;
        return 1;
    }
    if (sGeoDry)
        return 0;
    /* every piece the cache draws: the console (GA36 RC 0.8.6 diagnostic) took 11-14 ms a rebuild, 25-34 ms in a
       hit's flash, through SDL's colour-modulated scaled copies */
    if (r == sCacheRenderer && r && !SDL_getenv("KHCOM_HD_GAUGE_SDL_TURNED") &&
        CacheRasterQuad(t, v, bright ? over : NULL, clip, blend == 1))
        return 0;
    if (r == sCacheRenderer)
        sSpanTracked = 0; /* SDL draws this one: the rebuild scans its picture */
    SDL_SetTextureBlendMode(t->tex, blend == 1 ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND);
    if (clip) {
        /* the quad as a fan (top-left, top-right, bottom-right, bottom-left), cut to the mask */
        SDL_Vertex quad[4] = { v[0], v[1], v[3], v[2] }, out[8];
        int idx[18], n = ClipToRect(quad, 4, clip, out), i;
        if (n < 3)
            return 0;
        for (i = 0; i < n - 2; i++) {
            idx[i * 3] = 0;
            idx[i * 3 + 1] = i + 1;
            idx[i * 3 + 2] = i + 2;
        }
        out[1].position.x += 0.01f; /* off SDL's software copy path, as below */
        SDL_RenderGeometry(r, t->tex, out, n, idx, (n - 2) * 3);
        if (bright) {
            SDL_Vertex quad2[4] = { over[0], over[1], over[3], over[2] };
            if ((n = ClipToRect(quad2, 4, clip, out)) >= 3) {
                out[1].position.x += 0.01f;
                SDL_SetTextureBlendMode(t->tex, SDL_BLENDMODE_ADD);
                SDL_RenderGeometry(r, t->tex, out, n, idx, (n - 2) * 3);
            }
        }
        return 0;
    }
    if (SoftwareCopy(r, t, v, over, bright, tu, tv, blend))
        return 0;
    /* SDL's software renderer turns an axis-aligned quad into a copy that reads past the texture (port_hdsprites.c,
       Quad): a hundredth of a pixel keeps it on the triangle path */
    v[1].position.x += 0.01f;
    v[1].position.y += 0.01f;
    SDL_RenderGeometry(r, t->tex, v, 4, kIndex, 6);
    if (bright) {
        over[1].position = v[1].position;
        SDL_SetTextureBlendMode(t->tex, SDL_BLENDMODE_ADD);
        SDL_RenderGeometry(r, t->tex, over, 4, kIndex, 6);
    }
    return 0;
}

/* the frame PortHdLayoutDraw shows for a counter that keeps rising (a looping group repeats), for the gauge's key */
static int LayoutEffFrame(int layout, int sequence, int group, int frame) {
    const HdLayout* l = Layout(layout);
    const unsigned char* s;
    const unsigned char* ag;
    int size, loopStart, loopEnd;
    if (!l || !(s = Sequence(l, sequence, &size)) || group < 0 || group >= I32(s + 40))
        return frame;
    ag = s + I32(s + 44) + group * 36;
    loopStart = I32(ag + 8);
    loopEnd = I32(ag + 12);
    if (!(frame & HD_LAYOUT_HOLD(0)) && I16(ag + 4) == 0) {
        if (loopEnd == 0)
            loopEnd = PortHdLayoutGroupFrames(layout, sequence, group);
        if (loopEnd > loopStart && frame >= loopEnd)
            frame = loopStart + (frame - loopStart) % (loopEnd - loopStart);
    }
    return frame;
}

int PortHdLayoutDraw(SDL_Renderer* renderer, int layout, int texture, int sequence, int group, int frame, float x,
                     float y, float scale, float alpha, const float* tint) {
    const HdLayout* l = Layout(layout);
    HdLayoutTexture* t = Texture(renderer, texture);
    const unsigned char *s, *ag;
    int size, i, count, loopStart, loopEnd, masked = 0;
    SDL_FRect clip = { 0, 0, 0, 0 };
    if (!l || !t || !(s = Sequence(l, sequence, &size)) || group < 0 || group >= I32(s + 40))
        return 0;
    ag = s + I32(s + 44) + group * 36;
    count = I16(ag + 2);
    loopStart = I32(ag + 8);
    loopEnd = I32(ag + 12);
    if (frame & HD_LAYOUT_HOLD(0)) {
        frame &= ~HD_LAYOUT_HOLD(0); /* held: the gauge's full length is its last frame, not its loop's start */
    } else if (I16(ag + 4) == 0) { /* looping: from LoopStart to LoopEnd (or the last frame) */
        if (loopEnd == 0)
            loopEnd = PortHdLayoutGroupFrames(layout, sequence, group);
        if (loopEnd > loopStart && frame >= loopEnd)
            frame = loopStart + (frame - loopStart) % (loopEnd - loopStart);
    }
    for (i = 0; i < count; i++) {
        const unsigned char* a = s + I32(s + 36) + (I16(ag) + i) * 144;
        int flags = I32(a), f0 = I32(a + 8), f1 = I32(a + 12), sg = I32(a + 4), p;
        SDL_FRect box;
        const unsigned char* g;
        float delta, tt, c0[4], c1[4];
        Ctx c;
        if (frame < f0 || frame > f1)
            continue;
        delta = f1 > f0 ? (float)(frame - f0) / (f1 - f0) : 0.0f;
        tt = (flags & 1) ? delta : (SDL_sinf(delta * SDL_PI_F - SDL_PI_F / 2) + 1.0f) / 2.0f;
        memset(&c, 0, sizeof(c));
        c.x = (flags & 0x1000) ? (float)I32(a + 16) : Lerp(tt, (float)I32(a + 16), (float)I32(a + 20));
        c.y = (flags & 0x1000) ? (float)I32(a + 24) : Lerp(tt, (float)I32(a + 24), (float)I32(a + 28));
        if (!(flags & 0x40)) {
            float sc = Lerp(tt, F32(a + 72), F32(a + 76));
            c.sx = sc * Lerp(tt, F32(a + 80), F32(a + 84));
            c.sy = sc * Lerp(tt, F32(a + 88), F32(a + 92));
        } else {
            c.sx = c.sy = 1.0f;
        }
        c.c[0] = c.c[1] = c.c[2] = 1.0f;
        c.c[3] = alpha;
        if (tint)
            for (p = 0; p < 4; p++) c.c[p] *= tint[p];
        if (!(flags & 0x400)) {
            Color((uint32_t)I32(a + 136), c0);
            Color((uint32_t)I32(a + 140), c1);
            for (p = 0; p < 4; p++)
                c.c[p] *= (flags & 0x80) ? c0[p] : Lerp(tt, c0[p], c1[p]);
        }
        if (!(flags & 0x20)) {
            c.rx = Lerp(tt, F32(a + 48), F32(a + 52));
            c.ry = Lerp(tt, F32(a + 56), F32(a + 60));
            c.rz = Lerp(tt, F32(a + 64), F32(a + 68));
        }
        if (!(flags & 0x4000)) {
            c.px = Lerp(tt, (float)I32(a + 32), (float)I32(a + 36));
            c.py = Lerp(tt, (float)I32(a + 40), (float)I32(a + 44));
        }
        if (!(flags & 0x10)) {
            float bx = SDL_sinf(delta * I16(a + 128) * SDL_PI_F), by = SDL_sinf(delta * I16(a + 130) * SDL_PI_F);
            c.x += bx * Lerp(tt, F32(a + 112), F32(a + 116));
            c.y += by * Lerp(tt, F32(a + 120), F32(a + 124));
        }
        if (sg < 0 || sg >= I32(s + 24))
            continue;
        g = s + I32(s + 28) + sg * 4;
        for (p = 0; p < I16(g + 2); p++)
            if (DrawSprite(renderer, t, s, &c, s + I32(s + 20) + (I16(g) + p) * 20, 1.0f, x, y, scale, I32(a + 132),
                           masked ? &clip : NULL, &box)) {
                clip = box; /* the latest mask limits what follows */
                masked = 1;
            }
    }
    SDL_SetTextureBlendMode(t->tex, SDL_BLENDMODE_BLEND);
    return 1;
}

#if __STDC_HOSTED__ || defined(SDL_BRIDGE_GPU_TARGETS)
static void GaugeTargetsRelease(void);
#endif

static void GaugeCacheRelease(void);

void PortHdLayoutShutdown(void) {
    int i;
    for (i = 0; i < HD_LAYOUT_TEXTURE_COUNT; i++) {
        int f;
        if (sTextures[i].tex)
            SDL_DestroyTexture(sTextures[i].tex);
        for (f = 1; f < 4; f++)
            if (sTextures[i].flipped[f])
                SDL_DestroyTexture(sTextures[i].flipped[f]);
        memset(&sTextures[i], 0, sizeof(sTextures[i]));
    }
#if __STDC_HOSTED__ || defined(SDL_BRIDGE_GPU_TARGETS)
    GaugeTargetsRelease();
#endif
    GaugeCacheRelease();
    GaugeMipsRelease();
    TexturePreRelease();
    for (i = 0; i < HD_LAYOUT_TEXTURE_COUNT; i++) {
        int f;
        for (f = 0; f < 4; f++) {
            if (sPictures[i][f]) SDL_DestroySurface(sPictures[i][f]);
            sPictures[i][f] = NULL;
        }
    }
}

/* ---- the player's HP gauge (Gauge::CPlayerGauge, read from Re:CoM's executable, HUD_HD_RECOM.md) ---------------
   gauge.lad's group "gauge:01" (layout group 1, at 60,60) has five places: 0 the gauge's state (14 appearing, 15
   normal, 10 low HP, 11..13 a hit), 1 the track (group 7), 2 the red trail (8), 3 the green HP (9), and "gauge:00"'s
   face (sequence 0: 3 normal, 1 hurt, 0 low, 2 down). The lengths are frames: value / 560 x 470. A hit drops the
   green at once; the trail waits 1.5 s, then closes a tenth of the gap and one more each step; healing moves both.
   Low HP is 25 % of the maximum. Only the picture is Re:CoM's: the HP and its rules are the game's own. */
#define GAUGE_LEN(v) ((int)((float)SDL_clamp((v), 0, 560) / 560.0f * 470.0f))
#define HD_GAUGE_HOLD_FRAMES 4u /* frames an HD gauge stays drawn without its task (a frame skip) */
static struct {
    int active, frame, hp, maxHp, trail, delayMs, hurtMs, riku, started;
    int stateAnim, stateFrame, faceAnim, faceFrame;
} sGauge;

static void GaugeSet(int* anim, int* frame, int value) {
    if (*anim != value) {
        *anim = value;
        *frame = 0;
    }
}

int PortHdGauge(int hp, int maxHp, int riku) {
    int msPerFrame = 17;
    int i, bodyReady, faceReady;
    static const int groups[] = { 7, 8, 9, 10, 13, 14, 15 };
    if (!gPortConfig.hdCards && !PortHdHudPack())
        return 0;
    /* Structurally valid imports may still lack this gauge's animations. */
    for (i = 0; i < (int)(sizeof(groups) / sizeof(groups[0])); i++)
        if (!PortHdLayoutGroupFrames(HD_LAYOUT_GAUGE, 1, groups[i]))
            return 0;
    for (i = 0; i < 4; i++)
        if (!PortHdLayoutGroupFrames(HD_LAYOUT_GAUGE, 0, i))
            return 0;
    bodyReady = PortHdLayoutReady(HD_LAYOUT_GAUGE, HD_LAYOUT_TEX_GAUGE);
    faceReady = PortHdLayoutReady(HD_LAYOUT_GAUGE, riku ? HD_LAYOUT_TEX_RIKU_FACES : HD_LAYOUT_TEX_GAUGE_FACES);
    if (!bodyReady || !faceReady)
        return 0;
    {
        /* harness: KHCOM_HD_GAUGE_TEST_HP=n shows at most n HP (the low-HP alarm without losing a battle) */
        static int testHp = -2;
        if (testHp == -2) {
            const char* v = SDL_getenv("KHCOM_HD_GAUGE_TEST_HP");
            testHp = v ? SDL_atoi(v) : -1;
        }
        if (testHp >= 0) hp = SDL_min(hp, testHp);
    }
    hp = SDL_clamp(hp, 0, 560);
    maxHp = SDL_clamp(maxHp, 1, 560);
    /* a new battle (or the gauge was away): it appears, full as the game has it. A frame or two the HUD task skipped
       (a spell's load, the frame skip) is not "away": restarting there replayed its entry and it flickered (27/11) */
    if (!sGauge.started || (unsigned)((int)PortFrameCount() - sGauge.frame - 1) > HD_GAUGE_HOLD_FRAMES || sGauge.riku != riku) {
        memset(&sGauge, 0, sizeof(sGauge));
        sGauge.started = 1;
        sGauge.riku = riku;
        sGauge.hp = sGauge.trail = hp;
        sGauge.stateAnim = 14;
        sGauge.faceAnim = 3;
    }
    sGauge.frame = (int)PortFrameCount();
    sGauge.maxHp = maxHp;
    if (hp != sGauge.hp) {
        if (hp < sGauge.hp) { /* a hit: the trail waits, the gauge and the face react */
            sGauge.delayMs = 1500;
            sGauge.hurtMs = 3000;
            GaugeSet(&sGauge.stateAnim, &sGauge.stateFrame, 13);
            GaugeSet(&sGauge.faceAnim, &sGauge.faceFrame, 1);
        }
        sGauge.hp = hp;
        if (sGauge.trail < hp) {
            sGauge.trail = hp;
            sGauge.delayMs = 0;
        }
    }
    if (sGauge.trail > sGauge.hp) {
        if (sGauge.delayMs <= 0) {
            sGauge.trail -= (sGauge.trail - sGauge.hp) / 10 + 1;
            if (sGauge.trail < sGauge.hp)
                sGauge.trail = sGauge.hp;
        }
        sGauge.delayMs -= msPerFrame;
    }
    if (sGauge.hurtMs > 0) {
        sGauge.hurtMs -= msPerFrame;
        /* the hit's ring animation (13) plays once, 60 frames, and draws nothing after them: the face's backdrop and
           the ring's flash vanished for the rest of the hurt face's 3 s (user 27/11). The ring goes back to its HP's
           state there; the face keeps hurting. */
        if (sGauge.stateAnim == 13 && sGauge.stateFrame >= PortHdLayoutGroupFrames(HD_LAYOUT_GAUGE, 1, 13))
            GaugeSet(&sGauge.stateAnim, &sGauge.stateFrame, hp == 0 ? 15 : hp <= maxHp * 25 / 100 ? 10 : 15);
    } else if (sGauge.stateAnim != 14 || sGauge.stateFrame >= PortHdLayoutGroupFrames(HD_LAYOUT_GAUGE, 1, 14)) {
        if (hp == 0) {
            GaugeSet(&sGauge.stateAnim, &sGauge.stateFrame, 15);
            GaugeSet(&sGauge.faceAnim, &sGauge.faceFrame, 2);
        } else if (hp <= maxHp * 25 / 100) {
            GaugeSet(&sGauge.stateAnim, &sGauge.stateFrame, 10);
            GaugeSet(&sGauge.faceAnim, &sGauge.faceFrame, 0);
        } else {
            GaugeSet(&sGauge.stateAnim, &sGauge.stateFrame, 15);
            GaugeSet(&sGauge.faceAnim, &sGauge.faceFrame, 3);
        }
    }
    sGauge.stateFrame++;
    sGauge.faceFrame++;
    sGauge.active = 1;
    return 1;
}

static void GaugeParts(SDL_Renderer* renderer, float x, float y, float s, const float* tint);
static void GaugeLayerParts(SDL_Renderer* renderer, int layer, float x, float y, float s, const float* tint);

/* The gauge drawn supersampled (23/10, the player: its face's and its bar's cut edges were jagged): its pieces go on
   a texture at GAUGE_SS times the output, which comes down to the output in halves with linear filtering (each half a
   2x2 box), premultiplied all the way; then the masks' hard cuts and the ring's edges are smooth. The consoles and
   Android, with less memory and fill rate, use at most 2. Optional RGBA targets
   are capped at 32 MiB on desktop and 12 MiB on constrained hosted builds:
   SS4 holds 21 base-resolution surfaces' worth of pixels, SS2 holds 5. These
   are scratch-cache limits, not total GPU-memory estimates or an OOM claim. */
#if defined(PORT_GBA_RELOC) || defined(PORT_ANDROID64) || defined(__ANDROID__)
#define GAUGE_SS 2
#define GAUGE_TARGET_BUDGET (12ull * 1024 * 1024)
#else
#define GAUGE_SS 4
#define GAUGE_TARGET_BUDGET (32ull * 1024 * 1024)
#endif
#if __STDC_HOSTED__ || defined(SDL_BRIDGE_GPU_TARGETS) /* optional bridge hosts negotiate target support; old hosts return no maximum */
static SDL_Texture* sGaugeTarget[3];
static int sGaugeTargetW[3], sGaugeTargetH[3];
static int sGaugeTargetScale;
static int sGaugeRestorePending, sGaugeRestoreClipped;
static SDL_Texture* sGaugeRestoreTarget;
static SDL_Renderer* sGaugeRestoreRenderer;
static SDL_Rect sGaugeRestoreViewport, sGaugeRestoreClip;

/* A failed destination restore must not turn the following copy into feedback.
   Keep the original destination alive, and retry before any further gauge work. */
static int GaugeRestoreOutput(void) {
    SDL_Texture* retained;
    if (!sGaugeRestorePending) return 1;
    if (!SDL_SetRenderTarget(sGaugeRestoreRenderer, sGaugeRestoreTarget)) return 0;
    SDL_SetRenderViewport(sGaugeRestoreRenderer, &sGaugeRestoreViewport);
    SDL_SetRenderClipRect(sGaugeRestoreRenderer, sGaugeRestoreClipped ? &sGaugeRestoreClip : NULL);
    retained = sGaugeRestoreTarget;
    sGaugeRestoreTarget = NULL;
    sGaugeRestorePending = 0;
    if (retained) SDL_DestroyTexture(retained); /* release our failure-recovery reference */
    return 1;
}

static void GaugeTargetsRelease(void) {
    int i;
    if (!GaugeRestoreOutput()) return;
    for (i = 0; i < 3; i++) {
        if (sGaugeTarget[i]) SDL_DestroyTexture(sGaugeTarget[i]);
        sGaugeTarget[i] = NULL;
        sGaugeTargetW[i] = sGaugeTargetH[i] = 0;
    }
    sGaugeTargetScale = 0;
}

static SDL_Texture* GaugeTarget(SDL_Renderer* renderer, int i, int w, int h) {
    if (sGaugeTarget[i] && (sGaugeTargetW[i] != w || sGaugeTargetH[i] != h)) {
        SDL_DestroyTexture(sGaugeTarget[i]);
        sGaugeTarget[i] = NULL;
    }
    if (!sGaugeTarget[i]) {
        sGaugeTarget[i] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, w, h);
        if (!sGaugeTarget[i])
            return NULL;
        sGaugeTargetW[i] = w;
        sGaugeTargetH[i] = h;
        SDL_SetTextureScaleMode(sGaugeTarget[i], (SDL_ScaleMode)PortSmoothScaleMode());
    }
    return sGaugeTarget[i];
}

/* Reserve the complete downsample chain before drawing. Release the old chain
   before resize so old and new allocations cannot overlap above the budget. */
static int GaugeTargetsPrepare(SDL_Renderer* renderer, float width, float height, int* w0, int* h0) {
    double w = (double)SDL_ceilf(width), h = (double)SDL_ceilf(height);
    int64_t maxSize = SDL_GetNumberProperty(SDL_GetRendererProperties(renderer),
                                          SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER, 0);
    int k, first = GAUGE_SS;
    if (!(w > 0 && h > 0 && w <= INT_MAX && h <= INT_MAX) || maxSize <= 0) {
        GaugeTargetsRelease();
        return 0;
    }
    *w0 = (int)w;
    *h0 = (int)h;
    /* Once an allocation fell back to SS2, retain that usable chain for the
       same geometry instead of retrying the rejected larger allocation. */
    if (sGaugeTargetScale && sGaugeTarget[0] &&
        sGaugeTargetW[0] / sGaugeTargetScale == *w0 && sGaugeTargetH[0] / sGaugeTargetScale == *h0)
        first = sGaugeTargetScale;
    for (k = first; k >= 2; k /= 2) {
        int tw[3], th[3], count = k == 4 ? 3 : 2, i, fits = 1, cached = 1;
        uint64_t bytes = 0;
        if (*w0 > INT_MAX / k || *h0 > INT_MAX / k)
            continue;
        for (i = 0; i < count; i++) {
            uint64_t size;
            tw[i] = *w0 * (k >> i);
            th[i] = *h0 * (k >> i);
            size = (uint64_t)tw[i] * (uint64_t)th[i] * 4;
            if (tw[i] > maxSize || th[i] > maxSize || size > GAUGE_TARGET_BUDGET - bytes) {
                fits = 0;
                break;
            }
            bytes += size;
        }
        if (!fits)
            continue;
        for (i = 0; i < 3; i++) {
            if (i < count) {
                if (!sGaugeTarget[i] || sGaugeTargetW[i] != tw[i] || sGaugeTargetH[i] != th[i]) cached = 0;
            } else if (sGaugeTarget[i]) cached = 0;
        }
        if (cached)
            return k;
        GaugeTargetsRelease();
        for (i = 0; i < count; i++)
            if (!GaugeTarget(renderer, i, tw[i], th[i]))
                break;
        if (i == count) {
            sGaugeTargetScale = k;
            return k;
        }
        GaugeTargetsRelease();
    }
    GaugeTargetsRelease();
    return 0; /* Direct HD geometry needs no scratch textures. */
}

#endif

/* SDL's software renderer (handhelds): the gauge drawn piece by piece cost 3.3 million instructions a frame
   (QEMU, GA36), while its picture changes only on a hit or a heal. It is drawn once into a surface of its own
   (premultiplied: the pieces over transparency, then that over the screen, is the same picture) and copied while
   nothing it draws changes; the copy is cut to the rows' covered spans, since the ring and the bar leave most of the
   box empty. A hit's animation rebuilds it at most every third frame. KHCOM_HD_GAUGE_NO_CACHE draws it directly. */
static SDL_Texture* sCacheTexture;
static SDL_Renderer* sCacheOwner;
static int sCacheW, sCacheH, sCacheFailed; /* sCacheW/H: the surface's size, the box may be smaller */

/* Pictures the gauge has shown, by their geometry hash: the low-HP alarm and the faces loop, so after one round
   every frame of the loop is a copy (user, 26/11: "at low HP it went slow again"). Only the rows' covered spans are
   kept. Least recently shown goes first past the budget. */
#define GAUGE_FRAMES 224
#define GAUGE_FRAME_BUDGET (6u * 1024 * 1024)
typedef struct {
    uint32_t hash, used, key;
    int w, h;
    int16_t* span;
    uint32_t* px;
    size_t bytes;
} GaugeFrame;
static GaugeFrame sFrames[GAUGE_FRAMES];
static size_t sFrameBytes;
/* The gauge is two layers cached apart: the ring and bars (the state loop, 40 frames low, 60 normal), and the face over
   them (59). Each has its own cycle; together they would not repeat in thousands of frames. Premultiplied pictures
   compose in any grouping, so each is blended from its own entry. A layer's key is its state (which skips the dry
   run); its rebuilds go one a frame and at most every third frame. */


typedef struct {
    int valid;
    uint32_t hash, key, built;
    GaugeFrame* shown; /* the entry on screen (valid implies one) */
} GaugeLayer;
static GaugeLayer sLayer[3]; /* 2: the enemy's bar (EnemyCached) */
/* the enemy bar's pieces this frame (PortHdEnemyGaugeDraw): each place's frame, -1 not drawn */
static int sEnemyPlan[7];
static const int kEnemyPlaceGroup[7];
static uint32_t sLayerBuilt; /* frame of the latest rebuild, any layer */

static void GaugeFrameDrop(GaugeFrame* e) {
    int li;
    for (li = 0; li < 3; li++)
        if (sLayer[li].shown == e) { sLayer[li].shown = NULL; sLayer[li].valid = 0; }
    SDL_free(e->span);
    SDL_free(e->px);
    sFrameBytes -= e->bytes;
    memset(e, 0, sizeof(*e));
}


static GaugeFrame* GaugeFrameFindKey(uint32_t key, int w, int h) {
    int i;
    for (i = 0; i < GAUGE_FRAMES; i++)
        if (sFrames[i].px && sFrames[i].key == key && sFrames[i].w == w && sFrames[i].h == h)
            return &sFrames[i];
    return NULL;
}

static GaugeFrame* GaugeFrameFind(uint32_t hash, int w, int h) {
    int i;
    for (i = 0; i < GAUGE_FRAMES; i++)
        if (sFrames[i].px && sFrames[i].hash == hash && sFrames[i].w == w && sFrames[i].h == h)
            return &sFrames[i];
    return NULL;
}

/* the surface's box (with sCacheSpan) into a new entry */
static void GaugeFrameStore(uint32_t hash, uint32_t key, int w, int h, uint32_t frame) {
    const uint32_t* src = (const uint32_t*)sCacheSurface->pixels;
    int pitch = sCacheSurface->pitch / 4, row, i, slot = -1;
    size_t count = 0, bytes;
    uint32_t* out;
    for (row = 0; row < h; row++)
        if (sCacheSpan[row * 2] >= 0) count += (size_t)(sCacheSpan[row * 2 + 1] - sCacheSpan[row * 2] + 1);
    bytes = count * 4 + sizeof(int16_t) * 2 * (size_t)h;
    if (bytes > GAUGE_FRAME_BUDGET / 4)
        return;
    for (;;) {
        int oldest = -1;
        slot = -1;
        for (i = 0; i < GAUGE_FRAMES; i++) {
            if (!sFrames[i].px) { if (slot < 0) slot = i; continue; }
            if (oldest < 0 || sFrames[i].used < sFrames[oldest].used) oldest = i;
        }
        if (slot >= 0 && sFrameBytes + bytes <= GAUGE_FRAME_BUDGET)
            break;
        if (oldest < 0)
            return;
        GaugeFrameDrop(&sFrames[oldest]);
    }
    sFrames[slot].span = (int16_t*)SDL_malloc(sizeof(int16_t) * 2 * (size_t)h);
    sFrames[slot].px = (uint32_t*)SDL_malloc(count ? count * 4 : 4);
    if (!sFrames[slot].span || !sFrames[slot].px) {
        SDL_free(sFrames[slot].span);
        SDL_free(sFrames[slot].px);
        memset(&sFrames[slot], 0, sizeof(sFrames[slot]));
        return;
    }
    memcpy(sFrames[slot].span, sCacheSpan, sizeof(int16_t) * 2 * (size_t)h);
    out = sFrames[slot].px;
    for (row = 0; row < h; row++)
        if (sCacheSpan[row * 2] >= 0) {
            int n = sCacheSpan[row * 2 + 1] - sCacheSpan[row * 2] + 1;
            memcpy(out, src + (size_t)row * pitch + sCacheSpan[row * 2], (size_t)n * 4);
            out += n;
        }
    sFrames[slot].hash = hash;
    sFrames[slot].key = key;
    sFrames[slot].used = frame;
    sFrames[slot].w = w;
    sFrames[slot].h = h;
    sFrames[slot].bytes = bytes;
    sFrameBytes += bytes;
}

/* an entry back into the surface (its old spans cleared) and the copy */
static int GaugeFrameShow(GaugeFrame* e, int w, int h) {
    uint32_t* dst = (uint32_t*)sCacheSurface->pixels;
    const uint32_t* in = e->px;
    int pitch = sCacheSurface->pitch / 4, row;
    SDL_Rect area = { 0, 0, w, h };
    for (row = 0; row < h; row++) {
        uint32_t* line = dst + (size_t)row * pitch;
        if (sCacheSpan[row * 2] >= 0)
            memset(line + sCacheSpan[row * 2], 0, (size_t)(sCacheSpan[row * 2 + 1] - sCacheSpan[row * 2] + 1) * 4);
        if (e->span[row * 2] >= 0) {
            int n = e->span[row * 2 + 1] - e->span[row * 2] + 1;
            memcpy(line + e->span[row * 2], in, (size_t)n * 4);
            in += n;
        }
    }
    memcpy(sCacheSpan, e->span, sizeof(int16_t) * 2 * (size_t)h);
    (void)area;
    return 1;
}

static void GaugeCacheRelease(void) {
    int i;
    for (i = 0; i < GAUGE_FRAMES; i++)
        if (sFrames[i].px || sFrames[i].span) GaugeFrameDrop(&sFrames[i]);
    for (i = 0; i < HD_LAYOUT_TEXTURE_COUNT; i++) {
        int f;
        if (sCacheTextures[i].tex) SDL_DestroyTexture(sCacheTextures[i].tex);
        for (f = 1; f < 4; f++)
            if (sCacheTextures[i].flipped[f]) SDL_DestroyTexture(sCacheTextures[i].flipped[f]);
        memset(&sCacheTextures[i], 0, sizeof(sCacheTextures[i]));
    }
    if (sCacheRenderer) SDL_DestroyRenderer(sCacheRenderer);
    if (sCacheSurface) SDL_DestroySurface(sCacheSurface);
    if (sCacheTexture) SDL_DestroyTexture(sCacheTexture);
    SDL_free(sCacheSpan);
    sCacheRenderer = NULL;
    sCacheSurface = NULL;
    sCacheTexture = NULL;
    sCacheSpan = NULL;
    sCacheOwner = NULL;
    sCacheW = sCacheH = 0;
    memset(sLayer, 0, sizeof(sLayer));
}

/* The cache's surface, renderer and copy for boxes up to w x h (made before the first battle when preloading). */
static int GaugeCachePrepare(SDL_Renderer* renderer, int w, int h) {
    GaugeCacheRelease();
    sCacheSurface = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    sCacheRenderer = sCacheSurface ? SDL_CreateSoftwareRenderer(sCacheSurface) : NULL;
    sCacheTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
    sCacheSpan = (int16_t*)SDL_malloc(sizeof(int16_t) * 2 * (size_t)h);
    if (!sCacheRenderer || !sCacheTexture || !sCacheSpan ||
        !SDL_SetTextureBlendMode(sCacheTexture, SDL_BLENDMODE_BLEND_PREMULTIPLIED)) {
        PortLog("gauge cache: unavailable (%s)", SDL_GetError());
        GaugeCacheRelease();
        sCacheFailed = 1;
        return 0;
    }
    SDL_SetTextureScaleMode(sCacheTexture, SDL_SCALEMODE_NEAREST);
    sCacheOwner = renderer;
    sCacheW = w;
    sCacheH = h;
    PortLog("gauge cache: %dx%d", w, h);
    return 1;
}

/* what a layer draws is a function of these (and of the layout, fixed once loaded) */
static uint32_t GaugeKey(int layer, float lx, float ly, float s, const float* tint, int w, int h) {
    uint32_t k = 2166136261u;
    int v[8];
    float f[7] = { lx, ly, s, tint[0], tint[1], tint[2], tint[3] };
    const unsigned char* b = (const unsigned char*)v;
    size_t n;
    memset(v, 0, sizeof(v));
    v[0] = layer;
    v[6] = w;
    v[7] = h;
    if (layer == 2) {
        /* the plan, mixed in below */
    } else if (layer == 0) {
        v[1] = sGauge.stateAnim;
        v[2] = LayoutEffFrame(HD_LAYOUT_GAUGE, 1, sGauge.stateAnim, sGauge.stateFrame);
        v[3] = GAUGE_LEN(sGauge.maxHp);
        v[4] = GAUGE_LEN(sGauge.trail);
        v[5] = GAUGE_LEN(sGauge.hp);
    } else {
        v[1] = sGauge.faceAnim;
        v[2] = LayoutEffFrame(HD_LAYOUT_GAUGE, 0, sGauge.faceAnim, sGauge.faceFrame);
        v[3] = sGauge.riku;
    }
    for (n = 0; n < sizeof(v); n++) k = (k ^ b[n]) * 16777619u;
    b = (const unsigned char*)f;
    for (n = 0; n < sizeof(f); n++) k = (k ^ b[n]) * 16777619u;
    if (layer == 2) {
        b = (const unsigned char*)sEnemyPlan;
        for (n = 0; n < sizeof(sEnemyPlan); n++) k = (k ^ b[n]) * 16777619u;
    }
    return k ? k : 1;
}

/* the surface (a layer just built that has no entry, or an entry shown into it) onto the screen */
static int GaugeSurfaceDraw(SDL_Renderer* renderer, float rx, float ry, int w, int h) {
    SDL_Rect area = { 0, 0, w, h };
    int row;
#if defined(PORT_LINUX) && __STDC_HOSTED__
    {
        extern bool PortFbBlendPremultipliedSpans(SDL_Renderer*, const uint32_t*, int, const int16_t*, int, int, int, int);
        static int sdlCopy = -1;
        if (sdlCopy < 0) sdlCopy = SDL_getenv("KHCOM_HD_GAUGE_SDL_COPY") != NULL;
        if (!sdlCopy && PortFbBlendPremultipliedSpans(renderer, (const uint32_t*)sCacheSurface->pixels,
                                                      sCacheSurface->pitch / 4, sCacheSpan, (int)rx, (int)ry, w, h))
            return 1;
    }
#endif
    if (!SDL_UpdateTexture(sCacheTexture, &area, sCacheSurface->pixels, sCacheSurface->pitch))
        return 0;
    /* bands of 8 rows, each cut to its covered columns */
    for (row = 0; row < h; row += 8) {
        int r, first = INT_MAX, last = -1, bh = SDL_min(8, h - row);
        for (r = row; r < row + bh; r++)
            if (sCacheSpan[r * 2] >= 0) {
                first = SDL_min(first, sCacheSpan[r * 2]);
                last = SDL_max(last, sCacheSpan[r * 2 + 1]);
            }
        if (last >= 0) {
            SDL_FRect src = { (float)first, (float)row, (float)(last - first + 1), (float)bh };
            SDL_FRect dst = { rx + first, ry + row, src.w, src.h };
            SDL_RenderTexture(renderer, sCacheTexture, &src, &dst);
        }
    }
    return 1;
}

static double sRebuildMs, sRebuildMaxMs; /* KHCOM_GAUGE_STATS: the rebuilds' time, all and the longest */

static int GaugeLayerShow(SDL_Renderer* renderer, int li, float rx, float ry, float lx, float ly, float s,
                          const float* tint, int w, int h, uint32_t frame) {
    GaugeLayer* L = &sLayer[li];
    uint32_t key = GaugeKey(li, lx, ly, s, tint, w, h), hash = 0;
    GaugeFrame* e = NULL;
    int dry = 0, built = 0, row;
    static int stats = -1;
    if (stats < 0) stats = SDL_getenv("KHCOM_GAUGE_STATS") != NULL;
    if (L->valid && key == L->key) {
        hash = L->hash;
    } else if ((e = GaugeFrameFindKey(key, w, h)) != NULL) {
        hash = e->hash;
    } else {
        sGeoDry = 1;
        sGeoHash = 2166136261u;
        GeoMix(&li, sizeof(li));
        GeoMix(tint, sizeof(float) * 4);
        GaugeLayerParts(sCacheRenderer, li, lx, ly, s, tint);
        sGeoDry = 0;
        hash = sGeoHash;
        e = GaugeFrameFind(hash, w, h);
        dry = 1;
    }
    if (L->valid && hash == L->hash) {
        L->key = key;
    } else if (e) {
        e->used = frame;
        if (!e->key) e->key = key;
        L->shown = e;
        L->hash = hash;
        L->key = key;
        L->valid = 1;
    } else if (!L->valid || (frame - L->built >= 3 && sLayerBuilt != frame)) {
        const uint32_t* px;
        int pitch, xx;
        SDL_FRect box = { 0, 0, (float)w, (float)h };
        const Uint64 t0 = stats ? SDL_GetPerformanceCounter() : 0;
        SDL_SetRenderDrawColor(sCacheRenderer, 0, 0, 0, 0);
        SDL_SetRenderDrawBlendMode(sCacheRenderer, SDL_BLENDMODE_NONE);
        SDL_RenderFillRect(sCacheRenderer, &box);
        for (row = 0; row < h; row++) {
            sCacheSpan[row * 2] = -1;
            sCacheSpan[row * 2 + 1] = -1;
        }
        sSpanTracking = sSpanTracked = 1;
        GaugeLayerParts(sCacheRenderer, li, lx, ly, s, tint);
        sSpanTracking = 0;
        if (!SDL_FlushRenderer(sCacheRenderer)) {
            L->valid = 0;
            return 0;
        }
        px = (const uint32_t*)sCacheSurface->pixels;
        pitch = sCacheSurface->pitch / 4;
        for (row = 0; row < h && !sSpanTracked; row++) {
            const uint32_t* p = px + (size_t)row * pitch;
            int first = -1, last = -1;
            for (xx = 0; xx < w; xx++)
                if (p[xx]) { /* any colour or coverage: ADD leaves colour at alpha 0 */
                    if (first < 0) first = xx;
                    last = xx;
                }
            sCacheSpan[row * 2] = (int16_t)first;
            sCacheSpan[row * 2 + 1] = (int16_t)last;
        }
        if (stats) {
            const double ms = (SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)SDL_GetPerformanceFrequency();
            sRebuildMs += ms;
            sRebuildMaxMs = SDL_max(sRebuildMaxMs, ms);
        }
        GaugeFrameStore(hash, key, w, h, frame);
        e = GaugeFrameFind(hash, w, h);
        L->built = sLayerBuilt = frame;
        built = 1;
        if (e) {
            L->shown = e;
            L->hash = hash;
            L->key = key;
            L->valid = 1;
        } else { /* no room for it: drawn from the surface now, rebuilt next time */
            L->valid = 0;
            return GaugeSurfaceDraw(renderer, rx, ry, w, h);
        }
    }
    if (stats) {
        static int calls, dryruns, rebuilds;
        calls++;
        dryruns += dry;
        rebuilds += built;
        if (calls % 200 == 0) {
            int used = 0, q;
            for (q = 0; q < GAUGE_FRAMES; q++) used += sFrames[q].px != NULL;
            PortLog("gauge stats frame %u layercalls %d rebuilds %d dryruns %d entries %d bytes %u hp %d state %d rebuild ms "
                    "total %.2f max %.2f", (unsigned)frame, calls, rebuilds, dryruns, used, (unsigned)sFrameBytes, sGauge.hp,
                    sGauge.stateAnim, sRebuildMs, sRebuildMaxMs);
        }
    }
    if (!L->valid || !L->shown)
        return 1; /* nothing to show (never built yet) */
    L->shown->used = frame;
#if defined(PORT_LINUX) && __STDC_HOSTED__
    {
        extern bool PortFbBlendPremultipliedPacked(SDL_Renderer*, const uint32_t*, const int16_t*, int, int, int, int);
        static int sdlCopy = -1;
        if (sdlCopy < 0) sdlCopy = SDL_getenv("KHCOM_HD_GAUGE_SDL_COPY") != NULL;
        if (!sdlCopy && PortFbBlendPremultipliedPacked(renderer, L->shown->px, L->shown->span, (int)rx, (int)ry, w, h))
            return 1;
    }
#endif
    if (!GaugeFrameShow(L->shown, w, h)) { L->valid = 0; return 0; }
    return GaugeSurfaceDraw(renderer, rx, ry, w, h);
}

static int GaugeCached(SDL_Renderer* renderer, float x, float y, float s, const float* tint) {
    /* the box of every frame the gauge has (PortHdGaugeDraw's measured bounds) */
    const float ux0 = -92.0f, uy0 = -92.0f, ux1 = 206.0f, uy1 = 92.0f;
    float rx = SDL_floorf(x + ux0 * s), ry = SDL_floorf(y + uy0 * s), lx = x - rx, ly = y - ry;
    int w = (int)SDL_ceilf((ux1 - ux0) * s) + 2, h = (int)SDL_ceilf((uy1 - uy0) * s) + 2, li;
    uint32_t frame = PortFrameCount();
    static int disabled = -1;
    if (disabled < 0) disabled = SDL_getenv("KHCOM_HD_GAUGE_NO_CACHE") != NULL;
    if (disabled || sCacheFailed || w <= 0 || h <= 0 || w > 2048 || h > 2048)
        return 0;
    if (renderer != sCacheOwner || w > sCacheW || h > sCacheH) {
        /* the surface is shared with the enemy's bar: never smaller than what either asked */
        if (!GaugeCachePrepare(renderer, renderer == sCacheOwner ? SDL_max(w, sCacheW) : w,
                               renderer == sCacheOwner ? SDL_max(h, sCacheH) : h))
            return 0;
    }
    {
        static int lastW, lastH;
        if (w != lastW || h != lastH) memset(sLayer, 0, 2 * sizeof(sLayer[0])); /* another box: rebuild */
        lastW = w;
        lastH = h;
    }
    for (li = 0; li < 2; li++)
        if (!GaugeLayerShow(renderer, li, rx, ry, lx, ly, s, tint, w, h, frame))
            return li ? 1 : 0; /* a failed face leaves the bars drawn */
    return 1;
}

/* The enemy's bar from the cache: its box, every frame it can draw (all places full, a bar counter shown), measured once
   by a dry run in its own units. */
static int EnemyCached(SDL_Renderer* renderer, float x, float y, float s, const float* tint) {
    static int measured, disabled = -1, lastW, lastH;
    static float ux0, uy0, ux1, uy1;
    if (disabled < 0) disabled = SDL_getenv("KHCOM_HD_GAUGE_NO_CACHE") != NULL || SDL_getenv("KHCOM_HD_ENEMY_NO_CACHE") != NULL;
    if (disabled || sCacheFailed)
        return 0;
    if (!measured) {
        int plan[7], i;
        memcpy(plan, sEnemyPlan, sizeof(plan));
        for (i = 0; i < 7; i++) sEnemyPlan[i] = i < 4 ? HD_LAYOUT_HOLD(i == 0 ? 0 : 200) : HD_LAYOUT_HOLD(1);
        sGeoX0 = sGeoY0 = 1e9f; sGeoX1 = sGeoY1 = -1e9f;
        sGeoDry = 1;
        sGeoHash = 2166136261u;
        GaugeLayerParts(renderer, 2, 0.0f, 0.0f, 1.0f, tint);
        sGeoDry = 0;
        memcpy(sEnemyPlan, plan, sizeof(plan));
        if (sGeoX1 < sGeoX0 || sGeoY1 < sGeoY0) { disabled = 1; return 0; }
        /* a margin for the hit's glow and the filter's reach */
        ux0 = sGeoX0 - 8.0f; uy0 = sGeoY0 - 8.0f; ux1 = sGeoX1 + 8.0f; uy1 = sGeoY1 + 8.0f;
        measured = 1;
        PortLog("gauge cache: enemy bar box %.1f,%.1f to %.1f,%.1f", ux0, uy0, ux1, uy1);
    }
    float rx = SDL_floorf(x + ux0 * s), ry = SDL_floorf(y + uy0 * s), lx = x - rx, ly = y - ry;
    int w = (int)SDL_ceilf((ux1 - ux0) * s) + 2, h = (int)SDL_ceilf((uy1 - uy0) * s) + 2;
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048)
        return 0;
    if (renderer != sCacheOwner || w > sCacheW || h > sCacheH) {
        if (!GaugeCachePrepare(renderer, renderer == sCacheOwner ? SDL_max(w, sCacheW) : w,
                               renderer == sCacheOwner ? SDL_max(h, sCacheH) : h))
            return 0;
    }
    if (w != lastW || h != lastH) memset(&sLayer[2], 0, sizeof(sLayer[2]));
    lastW = w;
    lastH = h;
    return GaugeLayerShow(renderer, 2, rx, ry, lx, ly, s, tint, w, h, PortFrameCount());
}

void PortHdGaugeDraw(SDL_Renderer* renderer, float ox, float oy, float scale, float shade) {
    /* gauge:01 sits at (60, 60) of Re:CoM's 640-wide screen: the GBA HUD's 240 gives 0.375 of a GBA pixel a unit */
    const float unit = 240.0f / 640.0f;
    float x = ox + 60.0f * unit * scale, y = oy + 60.0f * unit * scale, s = unit * scale;
    float tint[4] = { shade, shade, shade, 1.0f };
#if __STDC_HOSTED__ || defined(SDL_BRIDGE_GPU_TARGETS)
    if (!GaugeRestoreOutput()) return;
#endif
    /* drawn from its last state for a few frames the game's HUD task did not run (a spell's effects load the CPU and
       the frame skip leaves out draw tasks; the cartridge's gauge, a sprite, stays in OAM): it flickered (user, 27/11) */
    if (!sGauge.active || (unsigned)((int)PortFrameCount() - sGauge.frame) > HD_GAUGE_HOLD_FRAMES)
        return;
    if (PortHdDrawLogged())
        PortLog("hd gauge %u hp %d/%d trail %d state %d face %d", (unsigned)PortFrameCount(), sGauge.hp, sGauge.maxHp,
                sGauge.trail, sGauge.stateAnim, sGauge.faceAnim);
#if __STDC_HOSTED__ || defined(SDL_BRIDGE_GPU_TARGETS)
    /* not on SDL's software renderer (the tests' offscreen window): restoring the window as the target crashed
       inside it */
    if (!SDL_getenv("KHCOM_GAUGE_NO_SS") && SDL_strcmp(SDL_GetRendererName(renderer), SDL_SOFTWARE_RENDERER) != 0) {
        /* Conservative emitted geometry of the imported HD gauge, measured
           with the real layout drawer across every HP/state/face frame:
           x[-89.521,202.010], y[-89.521,89.521] (legacy x reaches203.010).
           Keep padding and one stable crop: no HP-driven cache resizing.
           The old -60 lower bound also cut off the low-HP alarm's glow.
           test_hd_gauge_visible_bounds.py checks private LAD imports. */
        const float ux0 = -92.0f, uy0 = -92.0f, ux1 = 206.0f, uy1 = 92.0f;
        float rx = x + ux0 * s, ry = y + uy0 * s, rw = (ux1 - ux0) * s, rh = (uy1 - uy0) * s;
        int w0 = 0, h0 = 0, level = 0, k = GaugeTargetsPrepare(renderer, rw, rh, &w0, &h0);
        SDL_Texture* big = k ? sGaugeTarget[0] : NULL;
        static int reported = -1;
        if (reported != k) {
            reported = k;
            PortLog("gauge-aa: %s scale=%d renderer=%s", k ? "GPU targets" : "direct (targets unavailable or allocation limit)",
                    k, SDL_GetRendererName(renderer));
        }
        if (big) {
            SDL_Texture* prev = SDL_GetRenderTarget(renderer);
            SDL_Rect viewport, clip;
            int clipped = SDL_RenderClipEnabled(renderer);
            SDL_FRect src, dst;
            SDL_Texture* cur = big;
            int cw = w0 * k, ch = h0 * k;
            SDL_GetRenderViewport(renderer, &viewport);
            SDL_GetRenderClipRect(renderer, &clip);
            if (!SDL_SetRenderTarget(renderer, big)) {
                if (!SDL_SetRenderTarget(renderer, prev)) return;
                GaugeTargetsRelease();
                PortLog("gauge-aa: direct (target bind failed) renderer=%s", SDL_GetRendererName(renderer));
                GaugeParts(renderer, x, y, s, tint);
                return;
            }
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
            SDL_RenderClear(renderer);
            GaugeParts(renderer, (x - rx) * k, (y - ry) * k, s * k, tint);
            /* down in halves: each a 2x2 box of premultiplied pixels */
            while (cw > w0) {
                int nw = SDL_max(cw / 2, w0), nh = SDL_max(ch / 2, h0);
                SDL_Texture* next = GaugeTarget(renderer, 1 + (level & 1), nw, nh);
                if (!next)
                    break;
                if (!SDL_SetRenderTarget(renderer, next)) break;
                SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
                SDL_RenderClear(renderer);
                SDL_SetTextureBlendMode(cur, SDL_BLENDMODE_NONE);
                src.x = src.y = 0;
                src.w = (float)cw;
                src.h = (float)ch;
                dst.x = dst.y = 0;
                dst.w = (float)nw;
                dst.h = (float)nh;
                SDL_RenderTexture(renderer, cur, &src, &dst);
                cur = next;
                cw = nw;
                ch = nh;
                level++;
            }
            if (!SDL_SetRenderTarget(renderer, prev)) {
                sGaugeRestorePending = 1;
                sGaugeRestoreTarget = prev;
                sGaugeRestoreRenderer = renderer;
                sGaugeRestoreViewport = viewport;
                sGaugeRestoreClip = clip;
                sGaugeRestoreClipped = clipped;
                if (prev) prev->refcount++;
                PortLog("gauge-aa: destination restore failed; copy skipped until recovery");
                return;
            }
            SDL_SetRenderViewport(renderer, &viewport);
            SDL_SetRenderClipRect(renderer, clipped ? &clip : NULL);
            SDL_SetTextureBlendMode(cur, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
            src.x = src.y = 0;
            src.w = (float)cw;
            src.h = (float)ch;
            dst.x = rx;
            dst.y = ry;
            dst.w = (float)w0;
            dst.h = (float)h0;
            SDL_RenderTexture(renderer, cur, &src, &dst);
            return;
        }
    } else {
        GaugeTargetsRelease();
        if (SDL_strcmp(SDL_GetRendererName(renderer), SDL_SOFTWARE_RENDERER) == 0 && GaugeCached(renderer, x, y, s, tint))
            return;
    }
#endif
    GaugeParts(renderer, x, y, s, tint);
}

static void GaugeLayerParts(SDL_Renderer* renderer, int layer, float x, float y, float s, const float* tint) {
    if (layer == 2) { /* the enemy's bar: its planned places */
        int i;
        for (i = 0; i < 7; i++)
            if (sEnemyPlan[i] >= 0)
                PortHdLayoutDraw(renderer, HD_LAYOUT_GAUGE, HD_LAYOUT_TEX_GAUGE, 1, kEnemyPlaceGroup[i], sEnemyPlan[i], x, y, s,
                                 1.0f, tint);
        return;
    }
    if (layer == 0) {
        PortHdLayoutDraw(renderer, HD_LAYOUT_GAUGE, HD_LAYOUT_TEX_GAUGE, 1, sGauge.stateAnim, sGauge.stateFrame, x, y, s, 1.0f, tint);
        PortHdLayoutDraw(renderer, HD_LAYOUT_GAUGE, HD_LAYOUT_TEX_GAUGE, 1, 7, HD_LAYOUT_HOLD(GAUGE_LEN(sGauge.maxHp)), x, y, s,
                         1.0f, tint);
        PortHdLayoutDraw(renderer, HD_LAYOUT_GAUGE, HD_LAYOUT_TEX_GAUGE, 1, 8, HD_LAYOUT_HOLD(GAUGE_LEN(sGauge.trail)), x, y, s,
                         1.0f, tint);
        PortHdLayoutDraw(renderer, HD_LAYOUT_GAUGE, HD_LAYOUT_TEX_GAUGE, 1, 9, HD_LAYOUT_HOLD(GAUGE_LEN(sGauge.hp)), x, y, s,
                         1.0f, tint);
    } else {
        PortHdLayoutDraw(renderer, HD_LAYOUT_GAUGE, sGauge.riku ? HD_LAYOUT_TEX_RIKU_FACES : HD_LAYOUT_TEX_GAUGE_FACES, 0,
                         sGauge.faceAnim, sGauge.faceFrame, x, y, s, 1.0f, tint);
    }
}

static void GaugeParts(SDL_Renderer* renderer, float x, float y, float s, const float* tint) {
    GaugeLayerParts(renderer, 0, x, y, s, tint);
    GaugeLayerParts(renderer, 1, x, y, s, tint);
}

/* ---- the enemy HP gauge (Gauge::CEnemyGauge, read from Re:CoM's executable, HUD_HD_RECOM.md) ------------------
   gauge.lad's layout group 0 has seven places in sequence 1. Re:CoM's rules: a hit drops the green at once and holds
   the trail 1.5 s, then closes a tenth of the gap and one more each step; healing moves both. Its bars hold 200 HP
   each; here a bar
   is the cartridge's own 560 (its gauge's layers: green, blue, yellow, red), so the HP and its layers stay the game's.
   The gauge sits where the cartridge's is, its right end on the cartridge bar's.
   The imported sequence's groups are value controls, not elapsed animations:
   0 the length/tip, 1 red, 2 constant overlay, 3 green, 4..6 layer-count pieces. */
#define ENEMY_LAYER 560
static const int kEnemyPlaceGroup[7] = { 2, 0, 1, 3, 4, 5, 6 };
static struct {
    int active, frame, hp, maxHp, trail, delayMs, started;
    const void* who;
} sEnemy;

/* Re:CoM's enemy gauge was drawn this frame or the last. */
int PortHdEnemyGaugeShown(void) {
    return sEnemy.active && (unsigned)((int)PortFrameCount() - sEnemy.frame) <= 8u;
}

int PortHdEnemyGauge(int visible, int hp, int maxHp, const void* who) {
    int i;
    if (!gPortConfig.hdCards && !PortHdHudPack())
        return 0;
    for (i = 0; i < 7; i++)
        if (!PortHdLayoutGroupFrames(HD_LAYOUT_GAUGE, 1, kEnemyPlaceGroup[i]))
            return 0;
    if (!PortHdLayoutReady(HD_LAYOUT_GAUGE, HD_LAYOUT_TEX_GAUGE))
        return 0;
    if (!visible || !who) {
        sEnemy.active = 0;
        sEnemy.started = 0;
        return 1; /* nothing shown, as the cartridge then shows nothing */
    }
    hp = SDL_max(hp, 0);
    sEnemy.maxHp = maxHp;
    /* a skipped frame or two keeps the trail's animation (it restarted, and the trail jumped) */
    if (!sEnemy.started || sEnemy.who != who || (unsigned)((int)PortFrameCount() - sEnemy.frame - 1) > HD_GAUGE_HOLD_FRAMES) {
        memset(&sEnemy, 0, sizeof(sEnemy));
        sEnemy.started = 1;
        sEnemy.who = who;
        sEnemy.hp = sEnemy.trail = hp;
    }
    sEnemy.frame = (int)PortFrameCount();
    sEnemy.maxHp = maxHp;
    if (hp != sEnemy.hp) {
        if (hp < sEnemy.hp)
            sEnemy.delayMs = 1500;
        sEnemy.hp = hp;
        if (sEnemy.trail < hp) {
            sEnemy.trail = hp;
            sEnemy.delayMs = 0;
        }
    }
    if (sEnemy.trail > sEnemy.hp) {
        if (sEnemy.delayMs <= 0) {
            sEnemy.trail -= (sEnemy.trail - sEnemy.hp) / 10 + 1;
            if (sEnemy.trail < sEnemy.hp)
                sEnemy.trail = sEnemy.hp;
        }
        sEnemy.delayMs -= 17;
    }
    sEnemy.active = 1;
    return 1;
}

/* Sora's or the enemy's HD gauge would be drawn this frame (PortHdGaugeDraw, PortHdEnemyGaugeDraw) */
int PortHdGaugesDrawn(void) {
    return (sGauge.active && (unsigned)((int)PortFrameCount() - sGauge.frame) <= HD_GAUGE_HOLD_FRAMES) ||
           (sEnemy.active && (unsigned)((int)PortFrameCount() - sEnemy.frame) <= HD_GAUGE_HOLD_FRAMES);
}

/* Stock sums use a 16px GBA sprite with ink beginning at local y5.
 * With an imported HP bar active, anchor9 puts the full plate below its
 * y12 lower edge; otherwise preserve the cartridge's authored anchor4. */
/* Re:CoM's player gauge was drawn within the last few frames (the cards may draw before the gauge's task, and a
   frame skip leaves out the draw tasks of skipped frames: on PC the gauge's frame lagged and nothing moved). */
int PortHdGaugeShown(void) {
    return sGauge.active && (unsigned)((int)PortFrameCount() - sGauge.frame) <= 8u;
}

int PortHdStockValueTop(int opponent) {
    if (!gPortConfig.hdCards && !PortHdHudPack()) return 0;
    /* the stocks' place holds across a skipped HUD frame (it jumped up and back) */
    return opponent ? (sEnemy.active && (unsigned)((int)PortFrameCount() - sEnemy.frame) <= HD_GAUGE_HOLD_FRAMES ? 9 : 0)
                    : (sGauge.active && (unsigned)((int)PortFrameCount() - sGauge.frame) <= HD_GAUGE_HOLD_FRAMES ? 9 : 0);
}

float gPortHdEnemyGaugeZoom = 1.0f; /* port_hdsprites.c: larger on a small panel's shared canvas */

void PortHdEnemyGaugeDraw(SDL_Renderer* renderer, float ox, float oy, float scale, float shade) {
    const float unit = 240.0f / 640.0f;
    const float zoom = gPortHdEnemyGaugeZoom > 0 ? gPortHdEnemyGaugeZoom : 1.0f;
    float s = unit * scale * zoom, tint[4] = { shade, shade, shade, 1.0f };
    /* Re:CoM's bar ends at x 495 of its 640; the cartridge's at 236 of its 240, which the HUD keeps from its right */
    float x = ox + ((float)(gPortHudW - GBA_SCREEN_W) + 236.0f - 495.0f * unit * zoom) * scale, y = oy;
    int layer, layers, hpFrame, trailFrame, trailLayer, backFrame, top, i;
    if (!sEnemy.active || (unsigned)((int)PortFrameCount() - sEnemy.frame) > HD_GAUGE_HOLD_FRAMES)
        return; /* as Sora's (PortHdGaugeDraw) */
    layer = sEnemy.hp > 0 ? (sEnemy.hp - 1) / ENEMY_LAYER : 0;
    trailLayer = sEnemy.trail > 0 ? (sEnemy.trail - 1) / ENEMY_LAYER : 0;
    /* Re:CoM's frames are absolute HP (CEnemyGauge: 200 a whole bar; its background is the maximum, or what of it is
       left in the top bar), never HP over the maximum. A bar holds 560 HP, the scale of Sora's gauge, so a weak
       enemy gets a short whole bar and both grow with their maximum HP (user 27/10). */
    hpFrame = (sEnemy.hp - layer * ENEMY_LAYER) * 200 / ENEMY_LAYER;
    trailFrame = trailLayer > layer ? 200 : (sEnemy.trail - layer * ENEMY_LAYER) * 200 / ENEMY_LAYER;
    top = sEnemy.maxHp > 0 ? (sEnemy.maxHp - 1) / ENEMY_LAYER : 0;
    backFrame = layer >= top ? (sEnemy.maxHp - top * ENEMY_LAYER) * 200 / ENEMY_LAYER : 200;
    layers = layer;
    if (PortHdDrawLogged())
        PortLog("hd enemy gauge %u hp %d trail %d layer %d", (unsigned)PortFrameCount(), sEnemy.hp, sEnemy.trail, layer);
    for (i = 0; i < 7; i++) {
        int frame;
        sEnemyPlan[i] = -1;
        if (i >= 4 && layers <= 0)
            continue; /* the bars' counter: only with bars left */
        if (i == 0 && (top <= 0 || layer < top))
            continue; /* place 0 (the full-length overlay): Re:CoM plays it only on the top of several bars (FUN_14020d270) */
        /* Green/red already normalize the current layer to 0..200. Hold the
           matching full-length border; playing group 0 grows and wraps it.
           Every counter piece must use the layer count, never a frame clock. */
        frame = i == 0 ? HD_LAYOUT_HOLD(0)
              : i == 1 ? HD_LAYOUT_HOLD(SDL_clamp(backFrame, 0, 200))
              : i == 2 ? HD_LAYOUT_HOLD(SDL_clamp(trailFrame, 0, 200))
              : i == 3 ? HD_LAYOUT_HOLD(SDL_clamp(hpFrame, 0, 200))
              : HD_LAYOUT_HOLD(layers);
        sEnemyPlan[i] = frame;
    }
#if __STDC_HOSTED__
    /* SDL's software renderer (handhelds): drawn piece by piece it cost GA36 6.4 ms a frame (USBdiag, 26/11, Riku);
       cached like Sora's gauge, a third layer with a box of its own */
    if (SDL_strcmp(SDL_GetRendererName(renderer), SDL_SOFTWARE_RENDERER) == 0 && EnemyCached(renderer, x, y, s, tint))
        return;
#endif
    GaugeLayerParts(renderer, 2, x, y, s, tint);
}
