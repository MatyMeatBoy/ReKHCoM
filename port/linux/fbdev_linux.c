/*
 * Direct framebuffer output for handhelds (Anbernic and similar).
 *
 * Their GPU drivers are 64-bit only, so a 32-bit process cannot use SDL's
 * KMSDRM backend (it needs EGL/GBM). With KHCOM_FBDEV=/dev/fb0 the game
 * renders with SDL's offscreen driver and software renderer, and each frame
 * is copied to the Linux framebuffer here. Audio (ALSA) and the built-in
 * controls (evdev) still go through SDL.
 */
/* The panel's buffers are mapped at offsets above 4 GB on a 64-bit kernel: with a 32-bit off_t mmap refuses them
   (EINVAL) and the game falls back to copying over the picture on screen. */
#define _FILE_OFFSET_BITS 64
#include <SDL3/SDL.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fb.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#include "fb_fit_row.h"
#endif

#include "port/port.h"

static uint8_t* sFb;
static SDL_Surface* sRenderSurface;
static size_t sFbOffset;
static struct fb_var_screeninfo sVar;
static struct fb_fix_screeninfo sFix;
static bool sProfileFb;
static bool sAsyncFbRequested, sAsyncFbPending, sAsyncFbStopping;
static SDL_Thread* sAsyncFbThread;
static SDL_Semaphore *sAsyncFbGo, *sAsyncFbDone;
static struct {
    uint8_t* destination;
    const SDL_Surface* source;
    int height;
    size_t rowBytes;
    int kmsPage; /* >= 0: a KMS buffer, flipped (KmsSubmit) once copied */
} sAsyncFbJob;

void PortFbWaitCopy(void) {
    if (sAsyncFbPending) {
        SDL_WaitSemaphore(sAsyncFbDone);
        sAsyncFbPending = false;
    }
}

void PortFbStopCopy(void) {
    if (!sAsyncFbThread)
        return;
    PortFbWaitCopy();
    sAsyncFbStopping = true;
    SDL_SignalSemaphore(sAsyncFbGo);
    SDL_WaitThread(sAsyncFbThread, NULL);
    SDL_DestroySemaphore(sAsyncFbGo);
    SDL_DestroySemaphore(sAsyncFbDone);
    sAsyncFbThread = NULL;
    sAsyncFbGo = sAsyncFbDone = NULL;
}

static uint64_t sDrawTicks, sCopyTicks;

void PortFbStageTicks(uint64_t* draw, uint64_t* copy) {
    *draw = sDrawTicks;
    *copy = sCopyTicks;
}

/* ---- KMS presentation: tear-free page flips at the panel's refresh ----------------
 *
 * The A33's /dev/fb0 is DRM's fbdev emulation: a single scanout page, written
 * while the panel reads it, with no usable vsync. With KHCOM_FBDEV set and a
 * DRM card present, the frame goes to the panel through KMS instead:
 *
 *   - three dumb buffers (XRGB8888) are allocated on the card;
 *   - each frame, the shadow surface the renderer drew is copied into a buffer
 *     that is neither on screen nor waiting for a flip, and a page flip to it is
 *     requested; the display switches at the start of a refresh;
 *   - a worker thread reads the flip-complete events. A frame that arrives while
 *     another is still in flight waits in a "ready" slot; a newer frame takes
 *     that slot over (the stale one is never shown).
 *
 * The panel is retimed toward the GBA's 59.7275 Hz (KHCOM_KMS_HZ overrides the
 * target, 0 keeps the panel's own mode). Candidates trimming vertical blanking,
 * then horizontal blanking, then scaling the pixel clock are each measured by
 * timing real flips and taken when it measures 58.5..61.5 Hz; else the panel's own
 * mode is kept, and KMS with it unless it runs under 58.5 Hz.
 * Otherwise the original crtc is restored and /dev/fb0 is used as before.
 * A panel out of that range that lists a mode of its own inside it, with the same pixel clock, uses that one
 * (kms_listed.h).
 *
 * When the measured rate is within 0.15% of 59.7275 Hz (what the audio drift
 * correction absorbs) the panel paces the game: a present that finds a frame in
 * flight waits until that flip completes. Otherwise, or with KHCOM_KMS_PACE=0,
 * the software pacer keeps time and KMS only removes the tearing.
 *
 * Only kernel uapi structures and ioctls are used (no libdrm library). */
#if defined(PORT_LINUX) && __STDC_HOSTED__ && defined(__has_include)
#if __has_include(<libdrm/drm.h>)
#include <libdrm/drm.h>
#define KHCOM_KMS_BUILD 1
#elif __has_include(<drm/drm.h>)
#include <drm/drm.h>
#define KHCOM_KMS_BUILD 1
#endif
#endif

#ifdef KHCOM_KMS_BUILD
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <time.h>

#define KMS_TARGET_HZ 59.7275
#define KMS_MIN_HZ 58.5
#define KMS_MAX_HZ 61.5
#define KMS_PACE_TOLERANCE 0.0015 /* relative distance from 59.7275 Hz the audio rate control absorbs */
enum { KMS_BUFFERS = 3, KMS_NONE = -1, KMS_WAIT_MS = 100, KMS_GAMMA = 1024 };
#include "kms_listed.h"

typedef struct {
    uint32_t handle, fbId, pitch;
    uint64_t size;
    uint8_t* pixels;
} KmsBuffer;

static struct {
    int fd;
    bool on, panelPaces, allowWait, submitted;
    uint32_t crtcId, connectorId;
    struct drm_mode_crtc original;   /* the crtc as found: restored on exit */
    struct drm_mode_modeinfo mode;   /* the mode in use (maybe retimed) */
    unsigned gammaSize;              /* 0: the colour tables are as found */
    uint16_t gamma[3][KMS_GAMMA];    /* the tables as found */
    KmsBuffer buf[KMS_BUFFERS];
    int scanout;                     /* buffer the panel shows */
    int inflight;                    /* buffer a requested flip will show */
    int ready;                       /* finished frame waiting for the next flip */
    int lastSubmitted;               /* for captures */
    SDL_Mutex* lock;
    SDL_Condition* changed;
    SDL_Thread* worker;
    SDL_AtomicInt run;
    SDL_AtomicInt leaving;           /* the screen is being given back: no flip nor mode any more, from any thread */
    double hz;
    uint64_t periodNs, idleSinceNs, waitTicks;
    char cachePath[1024];
    struct { unsigned long presents, flips, replaced, repeated, timeouts; } stats;
} sKms = { .fd = -1, .allowWait = true, .inflight = KMS_NONE, .ready = KMS_NONE };

static uint64_t KmsClockNs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* ioctl, repeated when a signal or a busy driver interrupts it. */
static int KmsIoctl(unsigned long request, void* arg) {
    int result;
    do
        result = ioctl(sKms.fd, request, arg);
    while (result == -1 && (errno == EINTR || errno == EAGAIN));
    return result;
}

static bool KmsRequestFlip(int index) {
    struct drm_mode_crtc_page_flip request = { 0 };
    if (SDL_GetAtomicInt(&sKms.leaving))
        return false;
    request.crtc_id = sKms.crtcId;
    request.fb_id = sKms.buf[index].fbId;
    request.flags = DRM_MODE_PAGE_FLIP_EVENT;
    request.user_data = (uint64_t)(unsigned)index;
    return ioctl(sKms.fd, DRM_IOCTL_MODE_PAGE_FLIP, &request) == 0; /* EBUSY must not be retried blindly */
}

static void KmsDrain(int timeoutMs);
static bool KmsModeset(const struct drm_mode_modeinfo* mode, int index) {
    if (SDL_GetAtomicInt(&sKms.leaving))
        return false;
    if (!SDL_GetAtomicInt(&sKms.run))
        KmsDrain(250); /* a measuring flip whose completion never came */
    struct drm_mode_crtc request = { 0 };
    request.crtc_id = sKms.crtcId;
    request.fb_id = sKms.buf[index].fbId;
    request.set_connectors_ptr = (uint64_t)(uintptr_t)&sKms.connectorId;
    request.count_connectors = 1;
    request.mode = *mode;
    request.mode_valid = 1;
    return KmsIoctl(DRM_IOCTL_MODE_SETCRTC, &request) == 0;
}

/* Waits up to timeoutMs for DRM events; returns the flip completions read and
   the time of the last one (kernel timestamp, or ours when it gives none). */
static int KmsReadFlips(int timeoutMs, uint64_t* whenNs) {
    struct pollfd pfd = { .fd = sKms.fd, .events = POLLIN };
    union { struct drm_event header; uint8_t bytes[1024]; } events;
    int completions = 0;
    if (poll(&pfd, 1, timeoutMs) <= 0 || !(pfd.revents & POLLIN))
        return 0;
    const ssize_t length = read(sKms.fd, events.bytes, sizeof events.bytes);
    size_t offset = 0;
    while (length > 0 && offset + sizeof(struct drm_event) <= (size_t)length) {
        struct drm_event header;
        memcpy(&header, events.bytes + offset, sizeof header);
        if (header.length < sizeof header || offset + header.length > (size_t)length)
            break;
        if (header.type == DRM_EVENT_FLIP_COMPLETE && header.length >= sizeof(struct drm_event_vblank)) {
            struct drm_event_vblank flip;
            memcpy(&flip, events.bytes + offset, sizeof flip);
            const uint64_t stamp = (uint64_t)flip.tv_sec * 1000000000ull + (uint64_t)flip.tv_usec * 1000ull;
            *whenNs = stamp ? stamp : KmsClockNs();
            completions++;
        }
        offset += header.length;
    }
    return completions;
}

/* With no flip thread: waits for the flip under way, if any. */
static void KmsDrain(int timeoutMs) {
    const uint64_t deadline = KmsClockNs() + (uint64_t)timeoutMs * 1000000ull;
    uint64_t when = 0;
    while (sKms.inflight != KMS_NONE && KmsClockNs() < deadline)
        if (KmsReadFlips(20, &when) > 0)
            sKms.inflight = KMS_NONE;
}

/* The refresh rate the panel really runs at: flip between buffers 1 and 2
   `samples` times and average the middle half of the sorted intervals. */
static double KmsProbeRefresh(int samples) {
    enum { MAX_SAMPLES = 16 };
    uint64_t stamps[MAX_SAMPLES], intervals[MAX_SAMPLES];
    int taken = 0;
    if (samples > MAX_SAMPLES)
        samples = MAX_SAMPLES;
    for (int i = 0; i < samples; i++) {
        const int index = 1 + (i & 1);
        uint64_t when = 0;
        if (!KmsRequestFlip(index))
            break;
        sKms.inflight = index;
        if (KmsReadFlips(250, &when) <= 0)
            break; /* still under way: KmsDrain */
        sKms.inflight = KMS_NONE;
        sKms.scanout = index;
        stamps[taken++] = when;
    }
    if (taken < 6)
        return 0.0;
    const int count = taken - 1;
    for (int i = 0; i < count; i++)
        intervals[i] = stamps[i + 1] - stamps[i];
    for (int i = 1; i < count; i++) { /* insertion sort, a dozen values */
        const uint64_t value = intervals[i];
        int j = i - 1;
        for (; j >= 0 && intervals[j] > value; j--)
            intervals[j + 1] = intervals[j];
        intervals[j + 1] = value;
    }
    const int from = count / 4, to = count - count / 4;
    uint64_t sum = 0;
    for (int i = from; i < to; i++)
        sum += intervals[i];
    return sum ? 1e9 * (double)(to - from) / (double)sum : 0.0;
}

/* Sets `mode`, lets the panel settle, and measures it. */
static double KmsApplyAndProbe(const struct drm_mode_modeinfo* mode) {
    if (!KmsModeset(mode, 0))
        return -1.0;
    sKms.scanout = 0;
    (void)KmsProbeRefresh(4); /* the first refreshes after a modeset run irregular */
    return KmsProbeRefresh(14);
}

/* ---- retiming --------------------------------------------------------------------- */

/* Removes `cut` blank units (lines or columns) from a porch pair: the front
   porch first (moving the sync pulse earlier), then the back porch; each keeps
   at least one unit. */
static bool KmsTrimBlanking(uint16_t active, uint16_t* syncStart, uint16_t* syncEnd, uint16_t* total, unsigned cut) {
    const unsigned front = (unsigned)(*syncStart - active), back = (unsigned)(*total - *syncEnd);
    if (!cut || front < 1 || back < 1 || cut > (front - 1) + (back - 1))
        return false;
    const unsigned fromFront = SDL_min(cut, front - 1);
    *syncStart = (uint16_t)(*syncStart - fromFront);
    *syncEnd = (uint16_t)(*syncEnd - fromFront);
    *total = (uint16_t)(*total - cut);
    return true;
}

/* Builds the retiming candidate `kind` (0 vertical blanking, 1 horizontal
   blanking, 2 pixel clock) for a mode measured at `measured` Hz. */
static bool KmsRetimeCandidate(const struct drm_mode_modeinfo* base, double measured, double target, int kind,
                               struct drm_mode_modeinfo* out) {
    *out = *base;
    if (kind == 0) {
        const double lines = (double)base->vtotal * measured / target;
        const long keep = SDL_lround(lines);
        if (keep <= base->vdisplay || keep >= base->vtotal ||
            !KmsTrimBlanking(base->vdisplay, &out->vsync_start, &out->vsync_end, &out->vtotal,
                             (unsigned)(base->vtotal - keep)))
            return false;
    } else if (kind == 1) {
        const double columns = (double)base->htotal * measured / target;
        const long keep = SDL_lround(columns);
        if (keep <= base->hdisplay || keep >= base->htotal ||
            !KmsTrimBlanking(base->hdisplay, &out->hsync_start, &out->hsync_end, &out->htotal,
                             (unsigned)(base->htotal - keep)))
            return false;
    } else {
        out->clock = (uint32_t)SDL_lround((double)base->clock * target / measured);
        if (out->clock == base->clock)
            return false;
    }
    out->vrefresh = (uint32_t)SDL_lround(target);
    SDL_snprintf(out->name, sizeof out->name, "%ux%u-kh%.2f", out->hdisplay, out->vdisplay, target);
    return true;
}

static const char* const kKmsRetimeNames[3] = { "vertical blanking", "horizontal blanking", "pixel clock" };

/* kms-mode.txt: the retimed mode found for a given panel mode and target, so
   the next start verifies it with one probe instead of searching again. */
static bool KmsLoadCachedMode(const struct drm_mode_modeinfo* base, double target, struct drm_mode_modeinfo* out) {
    FILE* file = fopen(sKms.cachePath, "r");
    unsigned b[7], m[7];
    double savedTarget = 0;
    if (!file)
        return false;
    const int fields = fscanf(file,
                              "rekhcom-kms 1\npanel %u %u %u %u %u %u %u\ntarget %lf\nretimed %u %u %u %u %u %u %u",
                              &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &b[6], &savedTarget,
                              &m[0], &m[1], &m[2], &m[3], &m[4], &m[5], &m[6]);
    fclose(file);
    if (fields != 15 || SDL_fabs(savedTarget - target) > 0.001 || b[0] != base->clock || b[1] != base->htotal ||
        b[2] != base->hsync_start || b[3] != base->hsync_end || b[4] != base->vtotal || b[5] != base->vsync_start ||
        b[6] != base->vsync_end)
        return false;
    *out = *base;
    out->clock = m[0];
    out->htotal = (uint16_t)m[1];
    out->hsync_start = (uint16_t)m[2];
    out->hsync_end = (uint16_t)m[3];
    out->vtotal = (uint16_t)m[4];
    out->vsync_start = (uint16_t)m[5];
    out->vsync_end = (uint16_t)m[6];
    out->vrefresh = (uint32_t)SDL_lround(target);
    SDL_snprintf(out->name, sizeof out->name, "%ux%u-kh%.2f", out->hdisplay, out->vdisplay, target);
    return true;
}

static void KmsSaveCachedMode(const struct drm_mode_modeinfo* base, double target, const struct drm_mode_modeinfo* m) {
    FILE* file = fopen(sKms.cachePath, "w");
    if (!file)
        return;
    fprintf(file, "rekhcom-kms 1\npanel %u %u %u %u %u %u %u\ntarget %.4f\nretimed %u %u %u %u %u %u %u\n",
            base->clock, base->htotal, base->hsync_start, base->hsync_end, base->vtotal, base->vsync_start,
            base->vsync_end, target, m->clock, m->htotal, m->hsync_start, m->hsync_end, m->vtotal, m->vsync_start,
            m->vsync_end);
    fclose(file);
}

/* Brings the panel to `target` Hz if it is not already in range. Returns the
   measured rate of the mode left on screen (sKms.mode). */
static double KmsRetime(double target) {
    const struct drm_mode_modeinfo panel = sKms.mode;
    struct drm_mode_modeinfo candidate;
    if (target > 1.0 && KmsLoadCachedMode(&panel, target, &candidate)) {
        const double hz = KmsApplyAndProbe(&candidate);
        if (hz >= KMS_MIN_HZ && hz <= KMS_MAX_HZ) {
            sKms.mode = candidate;
            PortLog("kms: cached retimed mode: %.3f Hz (clock %u kHz, %ux%u total)", hz, candidate.clock,
                    candidate.htotal, candidate.vtotal);
            return hz;
        }
        PortLog("kms: cached retimed mode measures %.3f Hz: discarded", hz);
        remove(sKms.cachePath);
    }
    const double own = KmsApplyAndProbe(&panel);
    PortLog("kms: panel mode \"%s\" %ux%u measures %.3f Hz (clock %u kHz, h %u/%u/%u/%u, v %u/%u/%u/%u)", panel.name,
            panel.hdisplay, panel.vdisplay, own, panel.clock, panel.hdisplay, panel.hsync_start, panel.hsync_end,
            panel.htotal, panel.vdisplay, panel.vsync_start, panel.vsync_end, panel.vtotal);
    if (own <= 1.0 || target <= 1.0 || (own >= KMS_MIN_HZ && own <= KMS_MAX_HZ &&
                                        SDL_fabs(own - target) <= target * KMS_PACE_TOLERANCE))
        return own;
    for (int kind = 0; kind < 3; kind++) {
        if (!KmsRetimeCandidate(&panel, own, target, kind, &candidate))
            continue;
        const double hz = KmsApplyAndProbe(&candidate);
        if (hz >= KMS_MIN_HZ && hz <= KMS_MAX_HZ) {
            PortLog("kms: retimed by %s to %.3f Hz (clock %u kHz, %ux%u total)", kKmsRetimeNames[kind], hz,
                    candidate.clock, candidate.htotal, candidate.vtotal);
            KmsSaveCachedMode(&panel, target, &candidate);
            sKms.mode = candidate;
            return hz;
        }
        PortLog("kms: retiming by %s %s (%.3f Hz)", kKmsRetimeNames[kind], hz < 0 ? "refused" : "measured off", hz);
    }
    /* nothing better: the panel's own mode again (it may still be in range) */
    sKms.mode = panel;
    return KmsApplyAndProbe(&panel);
}

/* ---- setup and teardown ------------------------------------------------------------ */

/* A card with a connected connector, its crtc and the mode it shows now. */
static bool KmsFindOutput(char* why, size_t whyLen, char* card, size_t cardLen) {
    for (int n = 0; n < 4; n++) {
        SDL_snprintf(card, cardLen, "/dev/dri/card%d", n);
        sKms.fd = open(card, O_RDWR | O_CLOEXEC);
        if (sKms.fd < 0) {
            if (n == 0 || errno != ENOENT)
                SDL_snprintf(why, whyLen, "%s: %s", card, strerror(errno));
            continue;
        }
        uint32_t connectors[16], crtcs[8], encoders[16];
        struct drm_mode_card_res res = { 0 };
        if (KmsIoctl(DRM_IOCTL_MODE_GETRESOURCES, &res) == 0 && res.count_connectors && res.count_crtcs) {
            res.count_fbs = 0;
            res.count_connectors = SDL_min(res.count_connectors, 16u);
            res.count_crtcs = SDL_min(res.count_crtcs, 8u);
            res.count_encoders = SDL_min(res.count_encoders, 16u);
            res.connector_id_ptr = (uint64_t)(uintptr_t)connectors;
            res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs;
            res.encoder_id_ptr = (uint64_t)(uintptr_t)encoders;
            res.fb_id_ptr = 0;
            if (KmsIoctl(DRM_IOCTL_MODE_GETRESOURCES, &res) != 0)
                res.count_connectors = 0;
        } else {
            res.count_connectors = 0;
        }
        for (uint32_t c = 0; c < SDL_min(res.count_connectors, 16u); c++) {
            struct drm_mode_modeinfo modes[32];
            struct drm_mode_get_connector conn = { .connector_id = connectors[c] };
            if (KmsIoctl(DRM_IOCTL_MODE_GETCONNECTOR, &conn) != 0 || conn.connection != 1 || !conn.count_modes)
                continue;
            const uint32_t wanted = SDL_min(conn.count_modes, 32u);
            SDL_memset(&conn, 0, sizeof conn);
            conn.connector_id = connectors[c];
            conn.count_modes = wanted;
            conn.modes_ptr = (uint64_t)(uintptr_t)modes;
            /* the mode count can grow between the two calls: only `wanted` were written */
            if (KmsIoctl(DRM_IOCTL_MODE_GETCONNECTOR, &conn) != 0 || !conn.count_modes)
                continue;
            const uint32_t modeCount = SDL_min(conn.count_modes, wanted);
            uint32_t crtcId = 0;
            struct drm_mode_get_encoder enc = { .encoder_id = conn.encoder_id };
            if (conn.encoder_id && KmsIoctl(DRM_IOCTL_MODE_GETENCODER, &enc) == 0)
                crtcId = enc.crtc_id;
            for (uint32_t k = 0; !crtcId && k < SDL_min(res.count_crtcs, 8u); k++)
                if (!conn.encoder_id || (enc.possible_crtcs & (1u << k)))
                    crtcId = crtcs[k];
            if (!crtcId)
                continue;
            sKms.connectorId = connectors[c];
            sKms.crtcId = crtcId;
            SDL_memset(&sKms.original, 0, sizeof sKms.original);
            sKms.original.crtc_id = crtcId;
            (void)KmsIoctl(DRM_IOCTL_MODE_GETCRTC, &sKms.original);
            sKms.mode = modes[0];
            for (uint32_t m = 0; m < modeCount; m++)
                if (modes[m].type & DRM_MODE_TYPE_PREFERRED) {
                    sKms.mode = modes[m];
                    break;
                }
            if (sKms.original.mode_valid)
                sKms.mode = sKms.original.mode; /* what the panel shows now */
            const int pick = KmsPickListed(&sKms.mode, modes, (int)modeCount, KMS_TARGET_HZ, KMS_MIN_HZ, KMS_MAX_HZ);
            if (pick >= 0) {
                PortLog("kms: panel at %.3f Hz: its own %.3f Hz mode while playing",
                        KmsModeHz(sKms.mode.clock, sKms.mode.htotal, sKms.mode.vtotal),
                        KmsModeHz(modes[pick].clock, modes[pick].htotal, modes[pick].vtotal));
                sKms.mode = modes[pick];
            }
            return true;
        }
        SDL_snprintf(why, whyLen, "%s: no connected output with a crtc", card);
        close(sKms.fd);
        sKms.fd = -1;
    }
    return false;
}

_Static_assert(sizeof(off_t) == 8, "KMS buffers need a 64-bit off_t");

static bool KmsCreateBuffers(void) {
    for (int i = 0; i < KMS_BUFFERS; i++) {
        KmsBuffer* b = &sKms.buf[i];
        struct drm_mode_create_dumb create = { .width = sKms.mode.hdisplay, .height = sKms.mode.vdisplay, .bpp = 32 };
        if (KmsIoctl(DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0)
            return false;
        b->handle = create.handle;
        b->pitch = create.pitch;
        b->size = create.size;
        struct drm_mode_fb_cmd fb = { .width = create.width, .height = create.height, .pitch = create.pitch,
                                      .bpp = 32, .depth = 24, .handle = create.handle };
        if (KmsIoctl(DRM_IOCTL_MODE_ADDFB, &fb) != 0)
            return false;
        b->fbId = fb.fb_id;
        struct drm_mode_map_dumb map = { .handle = create.handle };
        if (KmsIoctl(DRM_IOCTL_MODE_MAP_DUMB, &map) != 0)
            return false;
        void* pixels = mmap(NULL, (size_t)create.size, PROT_READ | PROT_WRITE, MAP_SHARED, sKms.fd, (off_t)map.offset);
        if (pixels == MAP_FAILED)
            return false;
        b->pixels = pixels;
        SDL_memset(pixels, 0, (size_t)create.size);
    }
    const uint32_t pitch = sKms.buf[0].pitch;
    for (int i = 1; i < KMS_BUFFERS; i++)
        if (sKms.buf[i].pitch != pitch) {
            errno = EINVAL;
            return false;
        }
    if (pitch < sKms.mode.hdisplay * 4u || pitch > INT_MAX) {
        errno = EINVAL;
        return false;
    }
    return true;
}

static int KmsGammaIoctl(unsigned long request, uint16_t table[3][KMS_GAMMA]) {
    struct drm_mode_crtc_lut lut = { .crtc_id = sKms.crtcId, .gamma_size = sKms.gammaSize,
                                     .red = (uint64_t)(uintptr_t)table[0], .green = (uint64_t)(uintptr_t)table[1],
                                     .blue = (uint64_t)(uintptr_t)table[2] };
    return ioctl(sKms.fd, request, &lut);
}

/* KHCOM_KMS_TINT=red,green,blue (0.5..1): the panel's white point through the crtc's colour tables, at no cost per
   frame; the tables found are put back on exit. */
static void KmsTint(void) {
    static uint16_t table[3][KMS_GAMMA];
    const char* text = SDL_getenv("KHCOM_KMS_TINT");
    float tint[3];
    if (!text || SDL_sscanf(text, "%f,%f,%f", &tint[0], &tint[1], &tint[2]) != 3)
        return;
    const unsigned size = sKms.original.gamma_size;
    if (size < 2 || size > KMS_GAMMA) {
        PortLog("kms: tint not available (gamma table %u)", size);
        return;
    }
    sKms.gammaSize = size;
    if (KmsGammaIoctl(DRM_IOCTL_MODE_GETGAMMA, sKms.gamma) != 0 || !sKms.gamma[0][size - 1])
        for (int c = 0; c < 3; c++) /* nothing kept yet: the plain ramp */
            for (unsigned i = 0; i < size; i++)
                sKms.gamma[c][i] = (uint16_t)(i * 65535u / (size - 1));
    for (int c = 0; c < 3; c++)
        for (unsigned i = 0; i < size; i++)
            table[c][i] = (uint16_t)(sKms.gamma[c][i] * SDL_clamp(tint[c], 0.5f, 1.0f));
    const int ok = KmsGammaIoctl(DRM_IOCTL_MODE_SETGAMMA, table) == 0;
    PortLog("kms: tint %.3f,%.3f,%.3f %s (gamma table %u)", tint[0], tint[1], tint[2], ok ? "set" : strerror(errno), size);
    if (!ok)
        sKms.gammaSize = 0;
}

/* Async-signal-safe: puts back the crtc as it was found (quit, exit, crash handler). True when the panel shows it.
 * Never with a page flip under way, nor with a signal able to cut the modeset short: on the R36H's 5.10 kernel that
 * seems to drop a reference of the menu's own buffer, and the next user of the panel hangs until a reboot. */
static bool KmsGiveBack(void) {
    if (sKms.fd < 0)
        return true;
    sigset_t all, before;
    sigfillset(&all);
    const bool masked = pthread_sigmask(SIG_SETMASK, &all, &before) == 0;
    const uint64_t deadline = KmsClockNs() + 500000000ull;
    const struct timespec nap = { 0, 2000000 };
    SDL_SetAtomicInt(&sKms.leaving, 1);
    nanosleep(&nap, NULL); /* a flip another thread was asking for is noted by now */
    sKms.ready = KMS_NONE;
    while (sKms.inflight != KMS_NONE && KmsClockNs() < deadline) {
        uint64_t when = 0;
        if (SDL_GetAtomicInt(&sKms.run)) /* the flip thread reads the completion */
            nanosleep(&nap, NULL);
        else if (KmsReadFlips(20, &when) > 0)
            sKms.inflight = KMS_NONE;
    }
    if (sKms.gammaSize)
        (void)KmsGammaIoctl(DRM_IOCTL_MODE_SETGAMMA, sKms.gamma);
    bool shown = sKms.inflight == KMS_NONE;
    if (sKms.original.mode_valid && sKms.original.fb_id) {
        struct drm_mode_crtc back = sKms.original, now = { .crtc_id = sKms.crtcId };
        back.set_connectors_ptr = (uint64_t)(uintptr_t)&sKms.connectorId;
        back.count_connectors = 1;
        shown = (KmsIoctl(DRM_IOCTL_MODE_SETCRTC, &back) == 0 && KmsIoctl(DRM_IOCTL_MODE_GETCRTC, &now) == 0 &&
                now.fb_id == sKms.original.fb_id) && shown;
        const struct timespec settle = { 0, 40000000 }; /* two refreshes before our buffers go */
        nanosleep(&settle, NULL);
    }
    if (masked)
        (void)pthread_sigmask(SIG_SETMASK, &before, NULL);
    return shown;
}

void PortFbKmsRestoreFromSignal(void) {
    (void)KmsGiveBack();
}

static void KmsExitHook(void) {
    if (sKms.on)
        PortFbKmsRestoreFromSignal();
}

/* Restores the crtc and frees everything (closing the card frees the buffers). */
static void KmsTeardown(void) {
    const bool shown = KmsGiveBack();
    PortLog("kms: screen given back: %s%s", shown ? "yes" : "NO", sKms.original.fb_id ? "" : " (it showed nothing)");
    for (int i = 0; i < KMS_BUFFERS; i++) {
        if (sKms.buf[i].pixels)
            munmap(sKms.buf[i].pixels, (size_t)sKms.buf[i].size);
        SDL_memset(&sKms.buf[i], 0, sizeof sKms.buf[i]);
    }
    if (sKms.fd >= 0)
        close(sKms.fd);
    sKms.fd = -1;
    sKms.on = false;
}

/* The flip worker: on each completion the in-flight buffer becomes the
   scanout one and a ready frame, if any, is flipped to next. */
static int SDLCALL KmsWorker(void* unused) {
    (void)unused;
    while (SDL_GetAtomicInt(&sKms.run)) {
        uint64_t when = 0;
        const int completions = KmsReadFlips(KMS_WAIT_MS, &when);
        if (completions <= 0)
            continue;
        SDL_LockMutex(sKms.lock);
        sKms.stats.flips += (unsigned long)completions;
        if (sKms.inflight != KMS_NONE) {
            sKms.scanout = sKms.inflight;
            sKms.inflight = KMS_NONE;
        }
        if (sKms.ready != KMS_NONE) {
            if (KmsRequestFlip(sKms.ready))
                sKms.inflight = sKms.ready;
            else
                sKms.stats.timeouts++; /* (counted with the lost flips) */
            sKms.ready = KMS_NONE;
        }
        if (sKms.inflight == KMS_NONE)
            sKms.idleSinceNs = KmsClockNs(); /* nothing new for the next refresh */
        SDL_BroadcastCondition(sKms.changed);
        SDL_UnlockMutex(sKms.lock);
    }
    return 0;
}

/* Opens KMS for a fbW x fbH panel. On failure `why` says why and the display
   is as it was found. */
static bool KmsStart(unsigned fbW, unsigned fbH, char* why, size_t whyLen) {
    char card[32] = "/dev/dri";
    const char* hzText = SDL_getenv("KHCOM_KMS_HZ");
    const double target = hzText && *hzText ? SDL_atof(hzText) : KMS_TARGET_HZ;
    SDL_strlcpy(sKms.cachePath, PortConfigPath("kms-mode.txt"), sizeof sKms.cachePath);
    SDL_snprintf(why, whyLen, "no DRM card in /dev/dri");
    if (!KmsFindOutput(why, whyLen, card, sizeof card))
        return false;
    if (sKms.mode.hdisplay != fbW || sKms.mode.vdisplay != fbH) {
        SDL_snprintf(why, whyLen, "%s shows %ux%u, the framebuffer is %ux%u", card, sKms.mode.hdisplay,
                     sKms.mode.vdisplay, fbW, fbH);
        KmsTeardown();
        return false;
    }
    (void)ioctl(sKms.fd, DRM_IOCTL_SET_MASTER, 0); /* already master as the first opener; harmless otherwise */
    if (!KmsCreateBuffers()) {
        SDL_snprintf(why, whyLen, "%s: dumb buffers refused (%s)", card, strerror(errno));
        KmsTeardown();
        return false;
    }
    const double hz = KmsRetime(target);
    /* Any faster panel is flipped too, with the software pacer: a frame now and then stays one refresh more, which is
       better than copying over the picture on screen. A slower one would lose frames. */
    if (hz < KMS_MIN_HZ) {
        if (hz <= 0.0)
            SDL_snprintf(why, whyLen, "%s: modeset or page flips refused (%s)", card, strerror(errno));
        else
            SDL_snprintf(why, whyLen, "%s: panel at %.3f Hz after retiming, under %.1f", card, hz, KMS_MIN_HZ);
        KmsTeardown();
        return false;
    }
    sKms.hz = hz;
    sKms.periodNs = (uint64_t)(1e9 / hz);
    sKms.inflight = sKms.ready = KMS_NONE;
    sKms.lastSubmitted = sKms.scanout;
    sKms.idleSinceNs = KmsClockNs();
    sKms.lock = SDL_CreateMutex();
    sKms.changed = SDL_CreateCondition();
    SDL_SetAtomicInt(&sKms.run, 1);
    sKms.worker = sKms.lock && sKms.changed ? SDL_CreateThread(KmsWorker, "kms flips", NULL) : NULL;
    if (!sKms.worker) {
        SDL_SetAtomicInt(&sKms.run, 0);
        SDL_DestroyCondition(sKms.changed);
        SDL_DestroyMutex(sKms.lock);
        sKms.changed = NULL;
        sKms.lock = NULL;
        SDL_snprintf(why, whyLen, "no flip thread: %s", SDL_GetError());
        KmsTeardown();
        return false;
    }
    sKms.on = true;
    KmsTint();
    atexit(KmsExitHook);
    return true;
}

static void KmsStop(void) {
    if (!sKms.on)
        return;
    SDL_LockMutex(sKms.lock);
    sKms.ready = KMS_NONE; /* no new flip while leaving: KmsGiveBack waits for the one under way */
    SDL_SetAtomicInt(&sKms.run, 0);
    SDL_UnlockMutex(sKms.lock);
    SDL_WaitThread(sKms.worker, NULL);
    sKms.worker = NULL;
    PortLog("kms: %lu presents, %lu flips, %lu frames replaced unseen, %lu refreshes repeated a frame, %lu lost flips",
            sKms.stats.presents, sKms.stats.flips, sKms.stats.replaced, sKms.stats.repeated, sKms.stats.timeouts);
    KmsTeardown();
    SDL_DestroyCondition(sKms.changed);
    SDL_DestroyMutex(sKms.lock);
    sKms.changed = NULL;
    sKms.lock = NULL;
}

/* ---- per frame ----------------------------------------------------------------------- */

static bool KmsMayWait(void) {
    return sKms.panelPaces && sKms.allowWait && SDL_GetAtomicInt(&sKms.run);
}

/* A buffer to copy the next frame into: a frame still waiting in the ready
   slot is superseded (its buffer reused), else one neither shown nor in flight. */
static int KmsAcquire(void) {
    int index;
    SDL_LockMutex(sKms.lock);
    if (sKms.ready != KMS_NONE) {
        index = sKms.ready;
        sKms.ready = KMS_NONE;
        sKms.stats.replaced++;
    } else {
        for (index = 0; index == sKms.scanout || index == sKms.inflight; index++) {}
    }
    SDL_UnlockMutex(sKms.lock);
    return index;
}

/* Hands a finished buffer to the display. With the panel pacing, returns once
   the frame is on its way to the screen (flipped now, or at the next completion). */
static void KmsSubmit(int index) {
    SDL_LockMutex(sKms.lock);
    sKms.lastSubmitted = index;
    if (sKms.inflight == KMS_NONE) {
        /* the panel idles: every refresh since the last completion repeated a frame */
        const uint64_t idle = KmsClockNs() - sKms.idleSinceNs;
        if (sKms.periodNs && idle > sKms.periodNs + sKms.periodNs / 4)
            sKms.stats.repeated += (unsigned long)(idle / sKms.periodNs);
        if (KmsRequestFlip(index))
            sKms.inflight = index;
        else if (KmsModeset(&sKms.mode, index))
            sKms.scanout = index; /* flips refused: shown at once, may tear */
    } else {
        sKms.ready = index;
        while (sKms.ready == index && KmsMayWait()) {
            if (SDL_WaitConditionTimeout(sKms.changed, sKms.lock, KMS_WAIT_MS))
                continue;
            /* no completion for 100 ms (panel blanked?): the flip is taken as lost */
            if (!sKms.stats.timeouts++)
                PortLog("kms: no flip completion in %d ms: flipping the newest frame directly", KMS_WAIT_MS);
            sKms.ready = sKms.inflight = KMS_NONE;
            if (KmsRequestFlip(index))
                sKms.inflight = index;
            else if (KmsModeset(&sKms.mode, index))
                sKms.scanout = index;
        }
    }
    SDL_UnlockMutex(sKms.lock);
}
#else
void PortFbKmsRestoreFromSignal(void) {}
#endif

/* The panel paces the game: PaceBeforePresent leaves the wait to PortFbPresent. */
int PortFbKmsPaced(void) {
#ifdef KHCOM_KMS_BUILD
    return sKms.on && sKms.panelPaces;
#else
    return 0;
#endif
}

/* Whether the next PortFbPresent may wait for the panel (Present(0): the link's idle refresh may not). */
void PortFbKmsNextPaced(int paced) {
#ifdef KHCOM_KMS_BUILD
    sKms.allowWait = paced != 0;
#else
    (void)paced;
#endif
}

/* After PortFbPresent: 1 when it handed a frame to a KMS flip; *waitTicks the time it waited for the panel. */
int PortFbKmsTakePresent(uint64_t* waitTicks) {
#ifdef KHCOM_KMS_BUILD
    const int submitted = sKms.submitted;
    *waitTicks = submitted ? sKms.waitTicks : 0;
    sKms.submitted = false;
    return submitted;
#else
    *waitTicks = 0;
    return 0;
#endif
}

/* The display handed back as it was found (Quit, before SDL_Quit). */
void PortFbShutdown(void) {
#ifdef KHCOM_KMS_BUILD
    if (sKms.on) {
        KmsStop();
        sFb = NULL; /* it was a KMS buffer: nothing is drawn any more */
    }
#endif
}

/* Opens the framebuffer named by KHCOM_FBDEV; returns 0 when not in use. */
int PortFbInit(int* w, int* h) {
    const char* path = SDL_getenv("KHCOM_FBDEV");
    int fd;

    if (path == NULL || *path == '\0')
        return 0;
    fd = open(path, O_RDWR);
    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &sVar) != 0 || ioctl(fd, FBIOGET_FSCREENINFO, &sFix) != 0) {
        PortLog("fbdev: cannot open %s", path);
        if (fd >= 0)
            close(fd);
        return 0;
    }
    if (sVar.bits_per_pixel != 32 && sVar.bits_per_pixel != 16) {
        PortLog("fbdev: unsupported %u bits per pixel", sVar.bits_per_pixel);
        close(fd);
        return 0;
    }
    const unsigned bpp = sVar.bits_per_pixel / 8;
    const uint64_t widthEnd = (uint64_t)sVar.xoffset + sVar.xres;
    const uint64_t heightEnd = (uint64_t)sVar.yoffset + sVar.yres;
    const uint64_t rowEnd = widthEnd * bpp;
    /* The virtual rows describe the layout. smem_len bounds the actual aperture. */
    const uint64_t mapSize = SDL_min((uint64_t)sFix.line_length * sVar.yres_virtual, sFix.smem_len);
    if (!sVar.xres || !sVar.yres || sVar.xres > INT_MAX || sVar.yres > INT_MAX || sFix.line_length > INT_MAX ||
        widthEnd > sVar.xres_virtual || heightEnd > sVar.yres_virtual || rowEnd > sFix.line_length ||
        (heightEnd - 1) * sFix.line_length + rowEnd > mapSize) {
        PortLog("fbdev: invalid screen geometry for %s", path);
        close(fd);
        return 0;
    }
    sFbOffset = (size_t)sVar.yoffset * sFix.line_length + (size_t)sVar.xoffset * bpp;
    sFb = mmap(NULL, (size_t)mapSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (sFb == MAP_FAILED) {
        sFb = NULL;
        PortLog("fbdev: cannot map %s", path);
        return 0;
    }
    *w = (int)sVar.xres;
    *h = (int)sVar.yres;
    sProfileFb = SDL_getenv("KHCOM_FBDEV_PROFILE") != NULL;
    sAsyncFbRequested = SDL_getenv("KHCOM_FBDEV_ASYNC_COPY") != NULL;
    PortLog("fbdev: %s %ux%u, %u bpp (red at bit %u)", path, sVar.xres, sVar.yres, sVar.bits_per_pixel,
            sVar.red.offset);
    {
        /* the panel's refresh from its timing (frame pacing: the game runs at 59.7275 Hz) */
        const uint64_t htotal = (uint64_t)sVar.xres + sVar.left_margin + sVar.right_margin + sVar.hsync_len;
        const uint64_t vtotal = (uint64_t)sVar.yres + sVar.upper_margin + sVar.lower_margin + sVar.vsync_len;
        if (sVar.pixclock && htotal && vtotal)
            PortLog("fbdev: panel %.3f Hz (pixclock %u ps, %llux%llu total)",
                    1e12 / ((double)sVar.pixclock * (double)htotal * (double)vtotal), sVar.pixclock,
                    (unsigned long long)htotal, (unsigned long long)vtotal);
        else
            PortLog("fbdev: panel refresh unknown (no timing in the screen info)");
    }
#ifdef KHCOM_KMS_BUILD
    {
        const char* kms = SDL_getenv("KHCOM_KMS");
        const char* pace = SDL_getenv("KHCOM_KMS_PACE");
        char why[192];
        if (kms && kms[0] == '0') {
            PortLog("fbdev: display chosen: %s page copy, software pacing (KHCOM_KMS=0)", path);
        } else if (KmsStart(sVar.xres, sVar.yres, why, sizeof why)) {
            /* the panel paces the game only near the GBA's rate: the sound's drift correction reaches 0.15% */
            const int nearGba = SDL_fabs(sKms.hz - KMS_TARGET_HZ) <= KMS_TARGET_HZ * KMS_PACE_TOLERANCE;
            sKms.panelPaces = nearGba && !(pace && pace[0] == '0') && !SDL_getenv("KHCOM_FAST");
            munmap(sFb, (size_t)mapSize);
            sFb = sKms.buf[0].pixels;
            sFbOffset = 0;
            sVar.xoffset = sVar.yoffset = 0;
            sVar.bits_per_pixel = 32;
            sVar.red.offset = 16;
            sVar.green.offset = 8;
            sVar.blue.offset = 0;
            sFix.line_length = sKms.buf[0].pitch;
            if (sAsyncFbRequested)
                PortLog("fbdev: KHCOM_FBDEV_ASYNC_COPY ignored with KMS (the copy goes to the flip at once)");
            sAsyncFbRequested = false;
            PortLog("fbdev: display chosen: KMS page flips, %ux%u, %.3f Hz measured, %d buffers, pitch %u, %s", sVar.xres,
                    sVar.yres, sKms.hz, KMS_BUFFERS, sFix.line_length,
                    sKms.panelPaces ? "paced by the panel"
                    : !nearGba ? "software pacing (the panel is more than 0.15% from 59.7275 Hz)"
                               : "software pacing (KHCOM_KMS_PACE=0 or KHCOM_FAST)");
        } else {
            PortLog("fbdev: display chosen: %s page copy, software pacing (KMS not used: %s)", path, why);
        }
    }
#endif
    return 1;
}

int PortFbActive(void) {
    return sFb != NULL;
}

/* Rendering into our own surface avoids allocating and copying a full-size
 * SDL_RenderReadPixels surface on every frame. Keep the drawing surface in
 * 32-bit colour so SDL applies the same blending before conversion to RGB565. */
SDL_Renderer* PortFbCreateRenderer(void) {
    PortFbWaitCopy();
    if (!sFb)
        return NULL;
    sRenderSurface = SDL_CreateSurface((int)sVar.xres, (int)sVar.yres, SDL_PIXELFORMAT_XRGB8888);
    if (!sRenderSurface)
        return NULL;
    SDL_Renderer* renderer = SDL_CreateSoftwareRenderer(sRenderSurface);
    if (!renderer) {
        SDL_DestroySurface(sRenderSurface);
        sRenderSurface = NULL;
    }
    return renderer;
}

bool PortFbBeginGlyphBatch(SDL_Renderer* renderer);

/* The 720x480 picture is centred on the 640x480 handheld panel. */
bool PortFbDrawCropped3x(SDL_Renderer* renderer, const uint32_t* source, int stride) {
    SDL_Rect viewport;
    float scaleX, scaleY;
    int logicalW, logicalH;
    SDL_RendererLogicalPresentation logicalMode;
    if (!sRenderSurface || sRenderSurface->w != 640 || sRenderSurface->h != 480 ||
        sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888 ||
        SDL_MUSTLOCK(sRenderSurface) || SDL_GetRenderTarget(renderer) || SDL_RenderClipEnabled(renderer) ||
        !SDL_GetRenderViewport(renderer, &viewport) || viewport.x || viewport.y ||
        viewport.w != 640 || viewport.h != 480 ||
        !SDL_GetRenderScale(renderer, &scaleX, &scaleY) || scaleX != 1 || scaleY != 1 ||
        !SDL_GetRenderLogicalPresentation(renderer, &logicalW, &logicalH, &logicalMode) ||
        logicalMode != SDL_LOGICAL_PRESENTATION_DISABLED || !SDL_FlushRenderer(renderer))
        return false;
    const int pitch = sRenderSurface->pitch;
    uint8_t* row = sRenderSurface->pixels;
    for (int y = 0; y < 160; y++, source += stride, row += 3 * pitch) {
        uint32_t* output = (uint32_t*)row;
        /* The 40-pixel crop cuts one pixel from the first and last triples. */
        output[0] = output[1] = source[13];
        for (int x = 0; x < 212; x++) {
            const uint32_t color = source[14 + x];
            output[2 + 3 * x] = output[3 + 3 * x] = output[4 + 3 * x] = color;
        }
        output[638] = output[639] = source[226];
        memcpy(row + pitch, row, 640 * sizeof(*output));
        memcpy(row + 2 * pitch, row, 640 * sizeof(*output));
    }
    return true;
}

/* KHCOM_FBDEV_PARALLEL_PRESENT: the per-row presentation kernels are split
 * by source row among this thread and the PPU workers, idle at this point.
 * Each band writes only its own output rows and reads the finished frame,
 * so the result is the same as the single-thread loop. */
int PortPpuParallelRows(void (*fn)(void* ctx, int begin, int end), void* ctx, int count, int chunk);

static bool ParallelPresent(void) {
    static int enabled = -1;
    if (enabled < 0) {
        enabled = SDL_getenv("KHCOM_FBDEV_PARALLEL_PRESENT") != NULL;
        if (enabled) PortLog("fbdev: presentation rows on the PPU workers");
    }
    return enabled;
}

/* First output row that samples source row s or a later one, for the 16.16
 * pixel-centre walk pos(y) = first + y * step. */
static int FirstOutputRow(unsigned s, uint64_t first, uint64_t step, int outH) {
    const uint64_t target = (uint64_t)s << 16;
    if (target <= first)
        return 0;
    const uint64_t y = (target - first + step - 1) / step;
    return y < (uint64_t)outH ? (int)y : outH;
}

#ifdef __ARM_NEON
typedef struct {
    uint8_t* pixels;
    int pitch, outH, stride;
    unsigned stepY;
    const uint32_t* src;
    const uint8_t* hiddenRows;
    bool rowCopy;
} FitJob;

/* Same grouping as the serial fit loop, started at a source-row boundary. */
static void FitRowsBand(void* ctx, int begin, int end) {
    const FitJob* job = ctx;
    int y = FirstOutputRow((unsigned)begin, job->stepY / 2, job->stepY, job->outH);
    unsigned posY = job->stepY / 2 + (unsigned)y * job->stepY;
    while (y < job->outH) {
        const unsigned row = posY >> 16;
        if ((int)row >= end)
            break;
        uint32_t* rows[3];
        int count = 0;
        do {
            rows[count++] = (uint32_t*)(job->pixels + (size_t)y * job->pitch);
            y++;
            posY += job->stepY;
        } while (count < 3 && y < job->outH && (posY >> 16) == row);
        if (job->hiddenRows && job->hiddenRows[row])
            continue;
        if (job->rowCopy)
            FbFitRows240To640Copy(rows, count, job->src + (size_t)row * job->stride);
        else
            FbFitRow240To640(rows, count, job->src + (size_t)row * job->stride);
    }
}

typedef struct {
    uint8_t* row;
    int pitch, stride;
    const uint32_t* src;
} Allmap2xJob;

static void Allmap2xBand(void* ctx, int begin, int end) {
    const Allmap2xJob* job = ctx;
    for (int y = begin; y < end; y++) {
        uint8_t* row = job->row + (size_t)(2 * y) * job->pitch;
        FbDoubleRow((uint32_t*)row, job->src + (size_t)y * job->stride, 240);
        memcpy(row + job->pitch, row, 480 * sizeof(uint32_t));
    }
}
#endif

/* The handheld's opaque nearest 2x case can write the software renderer's
 * surface directly. Other geometry and renderer paths stay with SDL. */
static int DrawNearest2x(SDL_Renderer* renderer, const uint32_t* src, int w, int h, int stride, int outY, int outH, const SDL_Rect* cover, const uint8_t* hiddenRows) {
#ifdef __ARM_NEON
    SDL_Rect viewport;
    float scaleX, scaleY;
    int logicalW, logicalH;
    SDL_RendererLogicalPresentation logicalMode;
    const bool fractionalFit = sRenderSurface && sRenderSurface->w == 640 && w == 240 && h == 160 &&
                               (outY == 26 || outY == 8) && outH == 426 && !cover;
    if (!sRenderSurface || w <= 0 || (w & 3) || h <= 0 ||
        (!fractionalFit && sRenderSurface->w / 2 != w) || outY < 0 || outH <= 0 || outH > sRenderSurface->h - outY ||
        (sRenderSurface->w & 1) ||
        SDL_MUSTLOCK(sRenderSurface) || SDL_GetRenderTarget(renderer) || SDL_RenderClipEnabled(renderer) ||
        !SDL_GetRenderViewport(renderer, &viewport) || viewport.x || viewport.y ||
        viewport.w != sRenderSurface->w || viewport.h != sRenderSurface->h ||
        !SDL_GetRenderScale(renderer, &scaleX, &scaleY) || scaleX != 1 || scaleY != 1 ||
        !SDL_GetRenderLogicalPresentation(renderer, &logicalW, &logicalH, &logicalMode) ||
        logicalMode != SDL_LOGICAL_PRESENTATION_DISABLED || !SDL_FlushRenderer(renderer))
        return 0;
    const int pitch = sRenderSurface->pitch;
    uint8_t* pixels = (uint8_t*)sRenderSurface->pixels + (size_t)outY * pitch;
    if (fractionalFit) {
        const unsigned stepX = (240u << 16) / 640u;
        const unsigned stepY = (160u << 16) / 426u;
        unsigned posY = stepY / 2;
        unsigned previous = 160;
        static int fitNeon = -1;
        if (fitNeon < 0) {
            fitNeon = SDL_getenv("KHCOM_FBDEV_FIT_NEON") != NULL;
            if (fitNeon) PortLog("fbdev: NEON fit rows active");
        }
        if (fitNeon) {
            static int rowCopy = -1;
            if (rowCopy < 0) {
                rowCopy = SDL_getenv("KHCOM_FBDEV_FIT_ROWCOPY") != NULL;
                if (rowCopy) PortLog("fbdev: fit rows copied in sequence");
            }
            if (ParallelPresent()) {
                FitJob job = { pixels, pitch, outH, stride, stepY, src, hiddenRows, rowCopy != 0 };
                if (PortPpuParallelRows(FitRowsBand, &job, 160, 16))
                    return 1;
            }
            /* Each source row feeds two or three output rows: store them
             * together instead of reading the first one back. */
            for (int y = 0; y < outH;) {
                const unsigned row = posY >> 16;
                uint32_t* rows[3];
                int count = 0;
                do {
                    rows[count++] = (uint32_t*)(pixels + (size_t)y * pitch);
                    y++;
                    posY += stepY;
                } while (count < 3 && y < outH && (posY >> 16) == row);
                if (hiddenRows && hiddenRows[row])
                    continue;
                if (rowCopy)
                    FbFitRows240To640Copy(rows, count, src + (size_t)row * stride);
                else
                    FbFitRow240To640(rows, count, src + (size_t)row * stride);
            }
            return 1;
        }
        for (int y = 0; y < outH; y++, posY += stepY) {
            const unsigned row = posY >> 16;
            uint32_t* dest = (uint32_t*)(pixels + (size_t)y * pitch);
            if (hiddenRows && hiddenRows[row])
                continue;
            if (row == previous) {
                memcpy(dest, (uint8_t*)dest - pitch, 640 * sizeof(*dest));
            } else {
                const uint32_t* input = src + row * stride;
                unsigned posX = stepX / 2;
                for (int x = 0; x < 640; x++, posX += stepX)
                    dest[x] = input[posX >> 16];
            }
            previous = row;
        }
        return 1;
    }
    if (h != outH / 2 || (outH & 1)) {
        /* SDL's nearest scaler samples the pixel centres with a 16.16 step. */
        const uint64_t step = ((uint64_t)h << 16) / outH;
        uint64_t pos = step / 2;
        int previous = -1;
        bool previousCovered = false;
        for (int y = 0; y < outH; y++, pos += step) {
            const int row = (int)(pos >> 16);
            uint32_t* dst = (uint32_t*)(pixels + (size_t)y * pitch);
            const bool covered = cover && y >= cover->y && y < cover->y + cover->h;
            const int left = covered ? cover->x / 2 : w;
            const int right = covered ? (cover->x + cover->w) / 2 : w;
            if (row == previous && covered == previousCovered) {
                memcpy(dst, (const uint8_t*)dst - pitch, (size_t)left * 2 * sizeof(*dst));
                if (right < w)
                    memcpy(dst + 2 * right, (const uint8_t*)(dst + 2 * right) - pitch,
                           (size_t)(w - right) * 2 * sizeof(*dst));
                continue;
            }
            const uint32_t* input = src + (size_t)row * stride;
            for (int x = 0; x < w; x += 4) {
                if (covered && x == left) {
                    x = right;
                    if (x == w)
                        break;
                }
                const uint32x4_t colors = vld1q_u32(input + x);
                const uint32x4x2_t doubled = vzipq_u32(colors, colors);
                vst1q_u32(dst + 2 * x, doubled.val[0]);
                vst1q_u32(dst + 2 * x + 4, doubled.val[1]);
            }
            previous = row;
            previousCovered = covered;
        }
        return 1;
    }
    static int rowCopy2x = -1;
    if (rowCopy2x < 0) {
        rowCopy2x = SDL_getenv("KHCOM_FBDEV_2X_ROWCOPY") != NULL;
        if (rowCopy2x) PortLog("fbdev: 2x rows copied in sequence");
    }
    if (rowCopy2x) {
        for (int y = 0; y < h; y++, src += stride) {
            uint32_t* upper = (uint32_t*)(pixels + (size_t)(2 * y) * pitch);
            FbDoubleRow(upper, src, w);
            memcpy((uint8_t*)upper + pitch, upper, (size_t)w * 2 * sizeof(*upper));
        }
        return 1;
    }
    for (int y = 0; y < h; y++) {
        uint32_t* upper = (uint32_t*)(pixels + (size_t)(2 * y) * pitch);
        uint32_t* lower = (uint32_t*)((uint8_t*)upper + pitch);
        for (int x = 0; x < w; x += 4) {
            uint32x4_t colors = vld1q_u32(src + x);
            uint32x4x2_t doubled = vzipq_u32(colors, colors);
            vst1q_u32(upper + 2 * x, doubled.val[0]);
            vst1q_u32(upper + 2 * x + 4, doubled.val[1]);
            vst1q_u32(lower + 2 * x, doubled.val[0]);
            vst1q_u32(lower + 2 * x + 4, doubled.val[1]);
        }
        src += stride;
    }
    return 1;
#else
    (void)renderer; (void)src; (void)w; (void)h; (void)stride; (void)outY; (void)outH; (void)cover; (void)hiddenRows;
    return 0;
#endif
}

int PortFbDrawNearest2x(SDL_Renderer* renderer, const uint32_t* src, int w, int h, int outH, const SDL_Rect* cover) {
    return sRenderSurface && sRenderSurface->h == outH && DrawNearest2x(renderer, src, w, h, w, 0, outH, cover, NULL);
}

int PortFbDrawFit2x(SDL_Renderer* renderer, const uint32_t* src, int w, int h, const SDL_FRect* dest) {
    return sRenderSurface && sRenderSurface->w == 640 && sRenderSurface->h == 480 &&
           dest->x == 0 && dest->w == 640 &&
           DrawNearest2x(renderer, src, w, h, w, (int)dest->y, (int)dest->h, NULL, NULL);
}

int PortFbDrawWorldInspectFit(SDL_Renderer* renderer, const uint32_t* src, int stride) {
    int drawn = sRenderSurface && sRenderSurface->w == 640 && sRenderSurface->h == 480 &&
                DrawNearest2x(renderer, src, 240, 160, stride, 26, 426, NULL, NULL);
    if (drawn) {
        static bool logged;
        if (!logged) { PortLog("fbdev: world inspect fit active"); logged = true; }
    }
    return drawn;
}

/* The 4:3 world map at exactly 2x, centred: 480x320 at (80, 80). */
int PortFbDrawAllmap2x(SDL_Renderer* renderer, const uint32_t* src, int stride) {
#ifdef __ARM_NEON
    if (!PortFbBeginGlyphBatch(renderer) || sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return 0;
    const int pitch = sRenderSurface->pitch;
    uint8_t* row = (uint8_t*)sRenderSurface->pixels + 80 * pitch + 80 * sizeof(uint32_t);
    Allmap2xJob job = { row, pitch, stride, src };
    if (!ParallelPresent() || !PortPpuParallelRows(Allmap2xBand, &job, 160, 16))
        Allmap2xBand(&job, 0, 160);
    static bool logged;
    if (!logged) { PortLog("fbdev: allmap direct 2x active"); logged = true; }
    return 1;
#else
    (void)renderer; (void)src; (void)stride;
    return 0;
#endif
}

/* Any GBA-size menu picture fitted to the 640x480 panel's width. */
/* Rows of the 640x480 panel moved, repeated or filled in place (the world
   map's header and footer, after the menu fit drew its picture). Call after
   PortFbBeginGlyphBatch. */
void PortFbMoveRows(int dstY, int srcY, int count) {
    const int pitch = sRenderSurface->pitch;
    uint8_t* base = sRenderSurface->pixels;
    if (count <= 0 || dstY == srcY || dstY < 0 || srcY < 0 || dstY + count > 480 || srcY + count > 480)
        return;
    if (dstY > srcY)
        for (int i = count - 1; i >= 0; i--) memcpy(base + (size_t)(dstY + i) * pitch, base + (size_t)(srcY + i) * pitch, 640 * 4);
    else
        for (int i = 0; i < count; i++) memcpy(base + (size_t)(dstY + i) * pitch, base + (size_t)(srcY + i) * pitch, 640 * 4);
}

void PortFbRepeatRow(int srcY, int dstY, int count) {
    const int pitch = sRenderSurface->pitch;
    uint8_t* base = sRenderSurface->pixels;
    for (int i = 0; i < count && srcY >= 0 && srcY < 480; i++)
        if (dstY + i >= 0 && dstY + i < 480 && dstY + i != srcY)
            memcpy(base + (size_t)(dstY + i) * pitch, base + (size_t)srcY * pitch, 640 * 4);
}

void PortFbFillRect(int x, int y, int w, int h, uint32_t color) {
    const int left = SDL_max(x, 0), right = SDL_min(x + w, 640), top = SDL_max(y, 0), bottom = SDL_min(y + h, 480);
    for (int row = top; row < bottom; row++) {
        uint32_t* dst = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)row * sRenderSurface->pitch);
        for (int col = left; col < right; col++) dst[col] = color;
    }
}

int PortFbDrawMenuFit(SDL_Renderer* renderer, const uint32_t* src, int stride, const uint8_t* hiddenRows) {
    int drawn = sRenderSurface && sRenderSurface->w == 640 && sRenderSurface->h == 480 &&
                DrawNearest2x(renderer, src, 240, 160, stride, 26, 426, NULL, hiddenRows);
    if (drawn) {
        static bool logged;
        if (!logged) { PortLog("fbdev: menu fit active"); logged = true; }
    }
    return drawn;
}

int PortFbDrawJournalFit(SDL_Renderer* renderer, const uint32_t* src, int stride) {
    return sRenderSurface && sRenderSurface->w == 640 && sRenderSurface->h == 480 &&
           DrawNearest2x(renderer, src, 240, 160, stride, 8, 426, NULL, NULL);
}

#ifdef __ARM_NEON
static uint8x8_t BlendOverlayChannels(uint8x8_t source, uint8x8_t dest, uint8x8_t srcAlpha, uint8x8_t dstAlpha) {
    uint16x8_t sum = vmlal_u8(vmull_u8(source, srcAlpha), dest, dstAlpha);
    /* Exact floor(sum / 255), including the range endpoints. */
    sum = vaddq_u16(sum, vdupq_n_u16(1));
    return vshrn_n_u16(vaddq_u16(sum, vshrq_n_u16(sum, 8)), 8);
}
#endif

static uint32_t ScaleGlyphRgb(uint32_t rgb, unsigned factor);

/* Output rows that sample the same source row are blended together: one
 * alpha test per source pixel for the group, transparent quads skipped at once
 * and opaque spans expanded once and copied. Same arithmetic as the row loops. */
typedef struct {
    const uint32_t* source;
    const uint16_t* first;
    int width, outH, pitch;
    uint8_t* base;
    uint64_t dy;
} OverlayGroupsJob;

static void OverlayGroupsBand(void* ctx, int begin, int end);

static void BlendOverlayRowGroups(const uint32_t* source, int width, int height, const SDL_Rect* dest) {
    uint16_t first[241]; /* first output column of each source column */
    const uint64_t dx = ((uint64_t)width << 16) / dest->w, dy = ((uint64_t)height << 16) / dest->h;
    uint64_t pos = dx / 2;
    for (int sx = 0, x = 0; sx <= width; sx++) {
        while (x < dest->w && (int)(pos >> 16) < sx) { x++; pos += dx; }
        first[sx] = (uint16_t)x;
    }
    static bool logged;
    if (!logged) { PortLog("fbdev: overlay row groups active"); logged = true; }
    OverlayGroupsJob job = { source, first, width, dest->h, sRenderSurface->pitch,
        (uint8_t*)sRenderSurface->pixels + dest->y * sRenderSurface->pitch + 4 * dest->x, dy };
    if (!ParallelPresent() || !PortPpuParallelRows(OverlayGroupsBand, &job, height, 8))
        OverlayGroupsBand(&job, 0, height);
}

static void OverlayGroupsBand(void* ctx, int begin, int end) {
    const OverlayGroupsJob* job = ctx;
    const uint32_t* source = job->source;
    const uint16_t* first = job->first;
    const int width = job->width, pitch = job->pitch;
    const uint64_t dy = job->dy;
    uint8_t* base = job->base;
    int y = FirstOutputRow((unsigned)begin, dy / 2, dy, job->outH);
    uint64_t py = dy / 2 + (uint64_t)y * dy;
    while (y < job->outH) {
        const int sy = (int)(py >> 16);
        if (sy >= end)
            break;
        uint32_t* rows[4];
        int count = 0;
        do {
            rows[count++] = (uint32_t*)(base + (size_t)y * pitch);
            y++;
            py += dy;
        } while (count < 4 && y < job->outH && (int)(py >> 16) == sy);
        const uint32_t* src = source + sy * width;
        for (int sx = 0; sx < width;) {
            if (sx + 4 <= width && !((src[sx] | src[sx + 1] | src[sx + 2] | src[sx + 3]) >> 24)) {
                sx += 4;
                continue;
            }
            const uint32_t pixel = src[sx];
            const unsigned alpha = pixel >> 24;
            if (alpha == 255) {
                const int start = first[sx];
                int x = start;
                do {
                    const uint32_t color = src[sx];
                    while (x < first[sx + 1]) rows[0][x++] = color;
                    sx++;
                } while (sx < width && (src[sx] >> 24) == 255);
                for (int r = 1; r < count; r++)
                    memcpy(rows[r] + start, rows[0] + start, (size_t)(x - start) * sizeof(**rows));
                continue;
            }
            if (alpha) {
                const uint32_t fg = ScaleGlyphRgb(pixel, alpha);
                for (int r = 0; r < count; r++)
                    for (int x = first[sx]; x < first[sx + 1]; x++) {
                        const uint32_t under = rows[r][x];
                        rows[r][x] = (under & 0x00FFFFFFu) ? fg + ScaleGlyphRgb(under, 255 - alpha) : fg;
                    }
            }
            sx++;
        }
    }
}

static bool UseOverlayRowGroups(int width, const SDL_Rect* dest) {
    static int enabled = -1;
    if (enabled < 0) enabled = SDL_getenv("KHCOM_FBDEV_OVERLAY_ROW_GROUPS") != NULL;
    return enabled && width == 240 && dest->w == 640;
}

/* Four adjacent output pixels from one ARGB source pixel, over an XRGB
 * surface. The caller has already clipped to complete source pixels. */
bool PortFbBlendOverlay4x(SDL_Renderer* renderer, const uint32_t* source, int pitch, const SDL_Rect* dest) {
#ifdef __ARM_NEON
    SDL_Rect viewport;
    float scaleX, scaleY;
    int logicalW, logicalH;
    SDL_RendererLogicalPresentation logicalMode;
    if (!sRenderSurface || sRenderSurface->w != 640 || sRenderSurface->h != 480 ||
        dest->x < 0 || dest->y < 0 || dest->w <= 0 || dest->h <= 0 ||
        dest->w > 640 - dest->x || dest->h > 480 - dest->y ||
        ((dest->w | dest->h) & 3) || SDL_MUSTLOCK(sRenderSurface) ||
        SDL_GetRenderTarget(renderer) || SDL_RenderClipEnabled(renderer) ||
        !SDL_GetRenderViewport(renderer, &viewport) || viewport.x || viewport.y ||
        viewport.w != 640 || viewport.h != 480 ||
        !SDL_GetRenderScale(renderer, &scaleX, &scaleY) || scaleX != 1 || scaleY != 1 ||
        !SDL_GetRenderLogicalPresentation(renderer, &logicalW, &logicalH, &logicalMode) ||
        logicalMode != SDL_LOGICAL_PRESENTATION_DISABLED || !SDL_FlushRenderer(renderer))
        return false;

    uint8_t* const surface = sRenderSurface->pixels;
    const int targetPitch = sRenderSurface->pitch;
    for (int y = 0; y < dest->h / 4; y++) {
        uint8_t* rows = surface + (dest->y + 4 * y) * targetPitch + 4 * dest->x;
        for (int x = 0; x < dest->w / 4; x++) {
            const uint32_t pixel = source[x];
            const uint8_t alpha = (uint8_t)(pixel >> 24);
            if (!alpha)
                continue;
            const uint32x4_t repeated = vdupq_n_u32(pixel);
            for (int row = 0; row < 4; row++) {
                uint32_t* target = (uint32_t*)(rows + row * targetPitch) + 4 * x;
                if (alpha == 255) {
                    vst1q_u32(target, repeated);
                } else {
                    const uint8x16_t old = vreinterpretq_u8_u32(vld1q_u32(target));
                    const uint8x8_t color = vget_low_u8(vreinterpretq_u8_u32(repeated));
                    const uint8x8_t alphaIn = vdup_n_u8(alpha);
                    const uint8x8_t alphaOut = vdup_n_u8(255 - alpha);
                    const uint8x8_t lo = BlendOverlayChannels(color, vget_low_u8(old), alphaIn, alphaOut);
                    const uint8x8_t hi = BlendOverlayChannels(color, vget_high_u8(old), alphaIn, alphaOut);
                    vst1q_u32(target, vreinterpretq_u32_u8(vcombine_u8(lo, hi)));
                }
            }
        }
        source += pitch;
    }
    return true;
#else
    (void)renderer;
    (void)source;
    (void)pitch;
    (void)dest;
    return false;
#endif
}

bool PortFbBeginGlyphBatch(SDL_Renderer* renderer) {
    SDL_Rect viewport;
    float sx, sy;
    int logicalW, logicalH;
    SDL_RendererLogicalPresentation logicalMode;
    return sRenderSurface && sRenderSurface->w == 640 && sRenderSurface->h == 480 &&
        !SDL_MUSTLOCK(sRenderSurface) && !SDL_GetRenderTarget(renderer) && !SDL_RenderClipEnabled(renderer) &&
        SDL_GetRenderViewport(renderer, &viewport) && !viewport.x && !viewport.y &&
        viewport.w == 640 && viewport.h == 480 &&
        SDL_GetRenderScale(renderer, &sx, &sy) && sx == 1.f && sy == 1.f &&
        SDL_GetRenderLogicalPresentation(renderer, &logicalW, &logicalH, &logicalMode) &&
        logicalMode == SDL_LOGICAL_PRESENTATION_DISABLED && SDL_FlushRenderer(renderer);
}

/* A premultiplied ARGB picture's covered spans (first/last column per row, -1 none) over the framebuffer at (x, y):
   c = s + d (1 - a). The HD gauge's cache: SDL's premultiplied copies of its row bands cost more than the blend. */
bool PortFbBlendPremultipliedSpans(SDL_Renderer* renderer, const uint32_t* src, int pitch, const int16_t* spans,
                                   int x, int y, int w, int h) {
    if (!src || !spans || !PortFbBeginGlyphBatch(renderer) || sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    for (int r = 0; r < h; r++) {
        const int sy = y + r;
        int first = spans[r * 2], last = spans[r * 2 + 1];
        if (first < 0 || sy < 0 || sy >= sRenderSurface->h) continue;
        if (x + first < 0) first = -x;
        if (x + last >= sRenderSurface->w) last = sRenderSurface->w - 1 - x;
        if (last >= w) last = w - 1;
        const uint32_t* in = src + (size_t)r * pitch;
        uint32_t* out = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)sy * sRenderSurface->pitch) + x;
        for (int c = first; c <= last; c++) {
            const uint32_t p = in[c];
            const unsigned a = p >> 24;
            if (!p) continue;
            if (a == 255) { out[c] = p; continue; }
            const uint32_t d = out[c];
            const unsigned inv = 255 - a;
            unsigned rr = ((d >> 16) & 255) * inv, gg = ((d >> 8) & 255) * inv, bb = (d & 255) * inv;
            rr = ((rr + 1 + (rr >> 8)) >> 8) + ((p >> 16) & 255);
            gg = ((gg + 1 + (gg >> 8)) >> 8) + ((p >> 8) & 255);
            bb = ((bb + 1 + (bb >> 8)) >> 8) + (p & 255);
            out[c] = 0xFF000000u | (SDL_min(rr, 255u) << 16) | (SDL_min(gg, 255u) << 8) | SDL_min(bb, 255u);
        }
    }
    return true;
}

/* The same from a cached picture's packed spans (only the covered columns of each row, one after another). */
bool PortFbBlendPremultipliedPacked(SDL_Renderer* renderer, const uint32_t* in, const int16_t* spans, int x, int y, int w,
                                    int h) {
    if (!in || !spans || !PortFbBeginGlyphBatch(renderer) || sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    for (int r = 0; r < h; r++) {
        const int first = spans[r * 2], last = spans[r * 2 + 1];
        if (first < 0) continue;
        const int n = last - first + 1, sy = y + r;
        const uint32_t* px = in;
        in += n;
        if (sy < 0 || sy >= sRenderSurface->h || x + first < 0 || x + last >= sRenderSurface->w || last >= w) continue;
        uint32_t* out = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)sy * sRenderSurface->pitch) + x + first;
        for (int c = 0; c < n; c++) {
            const uint32_t p = px[c];
            const unsigned a = p >> 24;
            if (!p) continue;
            if (a == 255) { out[c] = p; continue; }
            const uint32_t d = out[c];
            const unsigned inv = 255 - a;
            unsigned rr = ((d >> 16) & 255) * inv, gg = ((d >> 8) & 255) * inv, bb = (d & 255) * inv;
            rr = ((rr + 1 + (rr >> 8)) >> 8) + ((p >> 16) & 255);
            gg = ((gg + 1 + (gg >> 8)) >> 8) + ((p >> 8) & 255);
            bb = ((bb + 1 + (bb >> 8)) >> 8) + (p & 255);
            out[c] = 0xFF000000u | (SDL_min(rr, 255u) << 16) | (SDL_min(gg, 255u) << 8) | SDL_min(bb, 255u);
        }
    }
    return true;
}

/* A sparse ARGB layer (straight alpha) scaled by nearest pixel to a box that may reach past the 640x480 framebuffer
   and need not sit on whole pixels (the HD title: the 320x240 canvas at 2.67x, from -107,-81): only the box's part on
   the screen, rows and columns of the layer that hold nothing skipped. SDL scaled the whole box, about 11 million
   instructions a frame on GA36 (QEMU). */
bool PortFbBlendOverlayNearestClipped(SDL_Renderer* renderer, const uint32_t* src, int w, int h, float bx, float by,
                                      float bw, float bh) {
    static int16_t first[1024], last[1024];
    static int16_t colOf[640];
    if (!src || w <= 0 || h <= 0 || w > 1024 || h > 1024 || bw <= 0 || bh <= 0 || !PortFbBeginGlyphBatch(renderer) ||
        sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    int any = 0;
    for (int r = 0; r < h; r++) {
        const uint32_t* row = src + (size_t)r * w;
        int a = 0, b = w - 1;
        while (a < w && !(row[a] >> 24)) a++;
        if (a == w) { first[r] = -1; continue; }
        while (!(row[b] >> 24)) b--;
        first[r] = (int16_t)a; last[r] = (int16_t)b; any = 1;
    }
    if (!any) return true;
    const float sx = w / bw, sy = h / bh;
    const int W = sRenderSurface->w, H = sRenderSurface->h;
    /* a pixel takes the layer pixel under its centre, as SDL's nearest copy does */
    for (int x = 0; x < W && x < 640; x++) {
        const float u = (x + 0.5f - bx) * sx;
        colOf[x] = (int16_t)(u < 0 ? -1 : u >= w ? -1 : (int)u);
    }
    for (int y = 0; y < H; y++) {
        const float v = (y + 0.5f - by) * sy;
        if (v < 0 || v >= h) continue;
        const int r = (int)v;
        if (first[r] < 0) continue;
        /* the output columns of the row's covered span */
        int x0 = (int)SDL_floorf(bx + first[r] / sx), x1 = (int)SDL_ceilf(bx + (last[r] + 1) / sx);
        x0 = SDL_max(x0 - 1, 0); x1 = SDL_min(x1 + 1, SDL_min(W, 640));
        const uint32_t* in = src + (size_t)r * w;
        uint32_t* out = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)y * sRenderSurface->pitch);
        for (int x = x0; x < x1; x++) {
            const int c = colOf[x];
            if (c < 0) continue;
            const uint32_t p = in[c];
            const unsigned a = p >> 24;
            if (!a) continue;
            if (a == 255) { out[x] = p | 0xFF000000u; continue; }
            const uint32_t d = out[x];
            const unsigned inv = 255 - a;
            unsigned rr = ((p >> 16) & 255) * a + ((d >> 16) & 255) * inv, gg = ((p >> 8) & 255) * a + ((d >> 8) & 255) * inv,
                     bb = (p & 255) * a + (d & 255) * inv;
            rr = (rr + 1 + (rr >> 8)) >> 8; gg = (gg + 1 + (gg >> 8)) >> 8; bb = (bb + 1 + (bb >> 8)) >> 8;
            out[x] = 0xFF000000u | (rr << 16) | (gg << 8) | bb;
        }
    }
    return true;
}

/* One row of XRGB colours copied into framebuffer rows y0..y1-1 from column x (the HD title's smooth bar). */
bool PortFbFillRows(SDL_Renderer* renderer, const uint32_t* row, int x, int w, int y0, int y1) {
    if (!row || !PortFbBeginGlyphBatch(renderer) || sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    if (x < 0) { row -= x; w += x; x = 0; }
    if (x + w > sRenderSurface->w) w = sRenderSurface->w - x;
    y0 = SDL_max(y0, 0);
    y1 = SDL_min(y1, sRenderSurface->h);
    for (int y = y0; y < y1 && w > 0; y++)
        memcpy((uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)y * sRenderSurface->pitch) + x, row, (size_t)w * 4);
    return true;
}

/* An upright RGBA picture (straight alpha) scaled by nearest texel into the box (x0, y0)-(x1, y1) (whole pixels, on
   the screen), texture coordinates u0..u1, v0..v1, with SDL's 8-bit colour/alpha modulation: a column table per
   call, no edge tests per pixel. The HD title's poster while it zooms covered the screen through the general
   rasteriser: 20 ms a frame on GA36. */
bool PortFbBlendRgbaScaled(SDL_Renderer* renderer, const unsigned char* tex, int tw, int th, float u0, float v0, float u1,
                           float v1, int x0, int y0, int x1, int y1, unsigned cr, unsigned cg, unsigned cb, unsigned ca,
                           int white) {
    static int32_t col[640];
    if (!tex || tw <= 0 || th <= 0 || !PortFbBeginGlyphBatch(renderer) || sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    x0 = SDL_max(x0, 0); y0 = SDL_max(y0, 0);
    x1 = SDL_min(x1, SDL_min(sRenderSurface->w, 640)); y1 = SDL_min(y1, sRenderSurface->h);
    if (x1 <= x0 || y1 <= y0) return true;
    const float bw = (float)(x1 - x0), bh = (float)(y1 - y0);
    for (int x = x0; x < x1; x++) {
        int t = (int)((u0 + (x - x0 + 0.5f) / bw * (u1 - u0)) * tw);
        col[x] = SDL_clamp(t, 0, tw - 1) * 4;
    }
    const int plain = !white && cr == 255 && cg == 255 && cb == 255 && ca == 255;
    for (int y = y0; y < y1; y++) {
        int ty = (int)((v0 + (y - y0 + 0.5f) / bh * (v1 - v0)) * th);
        ty = SDL_clamp(ty, 0, th - 1);
        const unsigned char* row = tex + (size_t)ty * tw * 4;
        uint32_t* out = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)y * sRenderSurface->pitch);
        for (int x = x0; x < x1; x++) {
            const unsigned char* sp = row + col[x];
            unsigned sa = sp[3];
            if (!sa) continue;
            unsigned sr = white ? 255u : sp[0], sg = white ? 255u : sp[1], sb = white ? 255u : sp[2];
            if (!plain) {
                sa = sa * ca; sa = (sa + 1 + (sa >> 8)) >> 8;
                if (!sa) continue;
                sr *= cr; sr = (sr + 1 + (sr >> 8)) >> 8; sg *= cg; sg = (sg + 1 + (sg >> 8)) >> 8; sb *= cb; sb = (sb + 1 + (sb >> 8)) >> 8;
            }
            if (sa == 255) { out[x] = 0xFF000000u | (sr << 16) | (sg << 8) | sb; continue; }
            const uint32_t d = out[x];
            const unsigned inv = 255 - sa;
            unsigned r = sr * sa + ((d >> 16) & 255) * inv, g = sg * sa + ((d >> 8) & 255) * inv, b = sb * sa + (d & 255) * inv;
            r = (r + 1 + (r >> 8)) >> 8; g = (g + 1 + (g >> 8)) >> 8; b = (b + 1 + (b >> 8)) >> 8;
            out[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
    return true;
}

/* A premultiplied ARGB layer in runs (port_hdsprites.c the title's part cache): runs of uint16 (kind << 14 | length),
   0 clear, 1 opaque (copied), 2 translucent (c = s + d (1 - a)), w x h at (x, y), whole rows of the layer. */
bool PortFbBlendPremulRuns(SDL_Renderer* renderer, const uint32_t* argb, const uint16_t* runs, const uint32_t* rowStart,
                           int w, int h, int x, int y, unsigned shade /* 256: as is; less: the game's darkening */) {
    if (!argb || !runs || !rowStart || !PortFbBeginGlyphBatch(renderer) || sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    if (x < 0 || y < 0 || x + w > sRenderSurface->w || y + h > sRenderSurface->h)
        return false; /* the cache is cut to the screen when made */
    for (int r = 0; r < h; r++) {
        const uint16_t* run = runs + rowStart[r];
        const uint32_t* in = argb + (size_t)r * w;
        uint32_t* out = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)(y + r) * sRenderSurface->pitch) + x;
        int c = 0;
        while (c < w) {
            const int kind = *run >> 14, len = *run & 0x3FFF;
            run++;
            if (kind == 1 && shade >= 256) memcpy(out + c, in + c, (size_t)len * 4);
            else if (kind == 1)
                for (int k = c; k < c + len; k++) {
                    const uint32_t p = in[k];
                    out[k] = 0xFF000000u | ((((p >> 16) & 255) * shade >> 8) << 16) | ((((p >> 8) & 255) * shade >> 8) << 8) |
                             ((p & 255) * shade >> 8);
                }
            else if (kind == 2)
                for (int k = c; k < c + len; k++) {
                    const uint32_t p = shade >= 256 ? in[k]
                        : (in[k] & 0xFF000000u) | ((((in[k] >> 16) & 255) * shade >> 8) << 16) |
                          ((((in[k] >> 8) & 255) * shade >> 8) << 8) | ((in[k] & 255) * shade >> 8);
                    const uint32_t d = out[k];
                    const unsigned inv = 255 - (p >> 24);
                    unsigned rr = ((d >> 16) & 255) * inv, gg = ((d >> 8) & 255) * inv, bb = (d & 255) * inv;
                    rr = ((rr + 1 + (rr >> 8)) >> 8) + ((p >> 16) & 255);
                    gg = ((gg + 1 + (gg >> 8)) >> 8) + ((p >> 8) & 255);
                    bb = ((bb + 1 + (bb >> 8)) >> 8) + (p & 255);
                    out[k] = 0xFF000000u | (SDL_min(rr, 255u) << 16) | (SDL_min(gg, 255u) << 8) | SDL_min(bb, 255u);
                }
            c += len;
        }
    }
    return true;
}

/* An upright picture prepared in runs (port_hdsprites.c PackRuns): ARGB pixels (straight alpha) and, per row, runs
   of uint16 (kind << 14 | length): 0 nothing, 1 opaque (copied as they are), 2 translucent (blended). w x h from
   (sx, sy) to (x, y), 1:1, no colour change. The HD title's poster: a third clear, a third opaque, a third soft. */
bool PortFbBlendArgbRuns(SDL_Renderer* renderer, const uint32_t* argb, int pitch, const uint16_t* runs,
                         const uint32_t* rowStart, int sx, int sy, int w, int h, int x, int y) {
    if (!argb || !runs || !rowStart || !PortFbBeginGlyphBatch(renderer) || sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    if (x < 0) { sx -= x; w += x; x = 0; }
    if (y < 0) { sy -= y; h += y; y = 0; }
    if (x + w > sRenderSurface->w) w = sRenderSurface->w - x;
    if (y + h > sRenderSurface->h) h = sRenderSurface->h - y;
    if (w <= 0 || h <= 0) return true;
    const int ex = sx + w;
    for (int r = 0; r < h; r++) {
        const uint16_t* run = runs + rowStart[sy + r];
        const uint32_t* in = argb + (size_t)(sy + r) * pitch;
        uint32_t* out = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)(y + r) * sRenderSurface->pitch) + (x - sx);
        int c = 0;
        while (c < ex) {
            const int kind = *run >> 14, len = *run & 0x3FFF;
            run++;
            int a = SDL_max(c, sx), b = SDL_min(c + len, ex);
            c += len;
            if (a >= b || kind == 0) continue;
            if (kind == 1) { memcpy(out + a, in + a, (size_t)(b - a) * 4); continue; }
#ifdef __ARM_NEON
            /* eight at a time, the same rounding as below: (x + 1 + (x >> 8)) >> 8 */
            for (; a + 8 <= b; a += 8) {
                const uint8x8x4_t s = vld4_u8((const uint8_t*)(in + a));
                uint8x8x4_t d = vld4_u8((const uint8_t*)(out + a));
                const uint8x8_t al = s.val[3], inv = vmvn_u8(al);
                const uint16x8_t one = vdupq_n_u16(1);
                for (int ch = 0; ch < 3; ch++) {
                    uint16x8_t x = vmlal_u8(vmull_u8(s.val[ch], al), d.val[ch], inv);
                    x = vaddq_u16(vsraq_n_u16(x, x, 8), one);
                    d.val[ch] = vshrn_n_u16(x, 8);
                }
                d.val[3] = vdup_n_u8(255);
                vst4_u8((uint8_t*)(out + a), d);
            }
#endif
            for (; a < b; a++) {
                const uint32_t p = in[a], d = out[a];
                const unsigned al = p >> 24, inv = 255 - al;
                unsigned rr = ((p >> 16) & 255) * al + ((d >> 16) & 255) * inv, gg = ((p >> 8) & 255) * al + ((d >> 8) & 255) * inv,
                         bb = (p & 255) * al + (d & 255) * inv;
                rr = (rr + 1 + (rr >> 8)) >> 8; gg = (gg + 1 + (gg >> 8)) >> 8; bb = (bb + 1 + (bb >> 8)) >> 8;
                out[a] = 0xFF000000u | (rr << 16) | (gg << 8) | bb;
            }
        }
    }
    return true;
}

typedef struct RgbaBlend {
    const unsigned char* src;
    int pitch, sx, sy, w, x, y, white;
    unsigned cr, cg, cb, ca;
} RgbaBlend;
static void BlendRgbaBand(void* ctx, int begin, int end) {
    const RgbaBlend* job = (const RgbaBlend*)ctx;
    const unsigned char* src = job->src;
    const int pitch = job->pitch, sx = job->sx, sy = job->sy, w = job->w, x = job->x, y = job->y, white = job->white;
    const unsigned cr = job->cr, cg = job->cg, cb = job->cb, ca = job->ca;
    const int plain = !white && cr == 255 && cg == 255 && cb == 255 && ca == 255;
    for (int r = begin; r < end; r++) {
        const unsigned char* in = src + ((size_t)(sy + r) * pitch + sx) * 4;
        uint32_t* out = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)(y + r) * sRenderSurface->pitch) + x;
        if (plain) {
            for (int c = 0; c < w; c++, in += 4) {
                const unsigned a = in[3];
                if (!a) continue;
                if (a == 255) { out[c] = 0xFF000000u | ((uint32_t)in[0] << 16) | ((uint32_t)in[1] << 8) | in[2]; continue; }
                const uint32_t d = out[c];
                const unsigned inv = 255 - a;
                unsigned rr = in[0] * a + ((d >> 16) & 255) * inv, gg = in[1] * a + ((d >> 8) & 255) * inv,
                         bb = in[2] * a + (d & 255) * inv;
                rr = (rr + 1 + (rr >> 8)) >> 8; gg = (gg + 1 + (gg >> 8)) >> 8; bb = (bb + 1 + (bb >> 8)) >> 8;
                out[c] = 0xFF000000u | (rr << 16) | (gg << 8) | bb;
            }
            continue;
        }
        int c = 0;
#ifdef __ARM_NEON
        /* eight at a time, the same rounding as below: (x + 1 + (x >> 8)) >> 8, exact in 16 bits */
        const uint8x8_t mod[4] = { vdup_n_u8((uint8_t)cr), vdup_n_u8((uint8_t)cg), vdup_n_u8((uint8_t)cb), vdup_n_u8((uint8_t)ca) };
        const uint16x8_t one = vdupq_n_u16(1);
        for (; c + 8 <= w; c += 8, in += 32) {
            uint8x8x4_t s = vld4_u8(in);
            if (!vget_lane_u64(vreinterpret_u64_u8(s.val[3]), 0)) continue;
            if (white) s.val[0] = s.val[1] = s.val[2] = vdup_n_u8(255);
            for (int ch = 0; ch < 4; ch++) {
                const uint16x8_t m = vmull_u8(s.val[ch], mod[ch]);
                s.val[ch] = vshrn_n_u16(vaddq_u16(vsraq_n_u16(m, m, 8), one), 8);
            }
            uint8x8x4_t d = vld4_u8((const uint8_t*)(out + c)); /* B, G, R, X */
            const uint8x8_t inv = vmvn_u8(s.val[3]);
            for (int ch = 0; ch < 3; ch++) {
                const uint16x8_t m = vmlal_u8(vmull_u8(s.val[ch], s.val[3]), d.val[2 - ch], inv);
                d.val[2 - ch] = vshrn_n_u16(vaddq_u16(vsraq_n_u16(m, m, 8), one), 8);
            }
            d.val[3] = vdup_n_u8(255);
            vst4_u8((uint8_t*)(out + c), d);
        }
#endif
        for (; c < w; c++, in += 4) {
            if (!in[3]) continue;
            unsigned sa = in[3] * ca, sr = (white ? 255u : in[0]) * cr, sg = (white ? 255u : in[1]) * cg,
                     sb = (white ? 255u : in[2]) * cb;
            sa = (sa + 1 + (sa >> 8)) >> 8;
            if (!sa) continue;
            sr = (sr + 1 + (sr >> 8)) >> 8; sg = (sg + 1 + (sg >> 8)) >> 8; sb = (sb + 1 + (sb >> 8)) >> 8;
            const uint32_t d = out[c];
            if (sa == 255) { out[c] = 0xFF000000u | (sr << 16) | (sg << 8) | sb; continue; }
            const unsigned inv = 255 - sa;
            unsigned rr = sr * sa + ((d >> 16) & 255) * inv, gg = sg * sa + ((d >> 8) & 255) * inv, bb = sb * sa + (d & 255) * inv;
            rr = (rr + 1 + (rr >> 8)) >> 8; gg = (gg + 1 + (gg >> 8)) >> 8; bb = (bb + 1 + (bb >> 8)) >> 8;
            out[c] = 0xFF000000u | (rr << 16) | (gg << 8) | bb;
        }
    }
}

/* An upright RGBA picture (straight alpha) copied 1:1 into the framebuffer: w x h from (sx, sy) of a picture pitch
   pixels wide, to (x, y), with SDL's 8-bit colour/alpha modulation (white: its colour taken as white). The HD title's
   poster and words at the size they are drawn (port_hdsprites.c CpuFit). */
bool PortFbBlendRgba(SDL_Renderer* renderer, const unsigned char* src, int pitch, int sx, int sy, int w, int h, int x,
                     int y, unsigned cr, unsigned cg, unsigned cb, unsigned ca, int white) {
    if (!src || !PortFbBeginGlyphBatch(renderer) || sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    if (x < 0) { sx -= x; w += x; x = 0; }
    if (y < 0) { sy -= y; h += y; y = 0; }
    if (x + w > sRenderSurface->w) w = sRenderSurface->w - x;
    if (y + h > sRenderSurface->h) h = sRenderSurface->h - y;
    if (w <= 0 || h <= 0) return true;
    RgbaBlend job = { src, pitch, sx, sy, w, x, y, white, cr, cg, cb, ca };
    /* a large one over the PPU workers, each row on one of them: the title's fade from white draws its poster and logo
       twice a frame (the picture and its white copy) */
    if (w * h < 32 * 1024 || !ParallelPresent() || !PortPpuParallelRows(BlendRgbaBand, &job, h, 16))
        BlendRgbaBand(&job, 0, h);
    return true;
}

/* A turned HD sprite (a card spinning as it is played) drawn straight into the framebuffer: a parallelogram (corners
   top-left, top-right, bottom-right, bottom-left), nearest texel, SDL's 8-bit blend over the opaque picture. SDL's
   triangle rasteriser cost about 620 instructions a pixel there. RGBA texels, one colour for the quad. */
bool PortFbRasterQuad(SDL_Renderer* renderer, const unsigned char* tex, int tw, int th, const SDL_Vertex* v,
                      unsigned cr, unsigned cg, unsigned cb, unsigned ca, int white) {
    if (!tex || tw <= 0 || th <= 0 || !PortFbBeginGlyphBatch(renderer) ||
        sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    const float ex = v[1].position.x - v[0].position.x, ey = v[1].position.y - v[0].position.y;
    const float fx = v[3].position.x - v[0].position.x, fy = v[3].position.y - v[0].position.y;
    const float det = ex * fy - ey * fx;
    if (det > -0.01f && det < 0.01f)
        return true;
    if (SDL_fabsf(v[2].position.x - (v[1].position.x + fx)) > 0.5f || SDL_fabsf(v[2].position.y - (v[1].position.y + fy)) > 0.5f)
        return false; /* not a parallelogram */
    float minx = v[0].position.x, maxx = minx, miny = v[0].position.y, maxy = miny;
    for (int k = 1; k < 4; k++) {
        minx = SDL_min(minx, v[k].position.x); maxx = SDL_max(maxx, v[k].position.x);
        miny = SDL_min(miny, v[k].position.y); maxy = SDL_max(maxy, v[k].position.y);
    }
    const int x0 = SDL_max(0, (int)SDL_floorf(minx)), y0 = SDL_max(0, (int)SDL_floorf(miny));
    const int x1 = SDL_min(sRenderSurface->w, (int)SDL_ceilf(maxx)), y1 = SDL_min(sRenderSurface->h, (int)SDL_ceilf(maxy));
    const float ia = fy / det, ib = -fx / det, ic = -ey / det, id = ex / det;
    const float dua = v[1].tex_coord.x - v[0].tex_coord.x, dub = v[3].tex_coord.x - v[0].tex_coord.x;
    const float dva = v[1].tex_coord.y - v[0].tex_coord.y, dvb = v[3].tex_coord.y - v[0].tex_coord.y;
    const int32_t dA = (int32_t)(ia * 65536.0f), dB = (int32_t)(ic * 65536.0f);
    const int32_t dU = (int32_t)((dua * ia + dub * ic) * tw * 65536.0f), dV = (int32_t)((dva * ia + dvb * ic) * th * 65536.0f);
    for (int y = y0; y < y1; y++) {
        const float py = y + 0.5f - v[0].position.y;
        float a = ia * (x0 + 0.5f - v[0].position.x) + ib * py, b = ic * (x0 + 0.5f - v[0].position.x) + id * py;
        float lo = (float)x0, hi = (float)x1;
        if (ia > 1e-6f) { lo = SDL_max(lo, x0 - a / ia - 1); hi = SDL_min(hi, x0 + (1 - a) / ia + 1); }
        else if (ia < -1e-6f) { lo = SDL_max(lo, x0 + (1 - a) / ia - 1); hi = SDL_min(hi, x0 - a / ia + 1); }
        else if (a < 0 || a >= 1) continue;
        if (ic > 1e-6f) { lo = SDL_max(lo, x0 - b / ic - 1); hi = SDL_min(hi, x0 + (1 - b) / ic + 1); }
        else if (ic < -1e-6f) { lo = SDL_max(lo, x0 + (1 - b) / ic - 1); hi = SDL_min(hi, x0 - b / ic + 1); }
        else if (b < 0 || b >= 1) continue;
        const int xs = SDL_max(x0, (int)SDL_floorf(lo)), xe = SDL_min(x1, (int)SDL_ceilf(hi));
        if (xs >= xe) continue;
        a += ia * (xs - x0);
        b += ic * (xs - x0);
        int32_t A = (int32_t)(a * 65536.0f), B = (int32_t)(b * 65536.0f);
        int32_t U = (int32_t)((v[0].tex_coord.x + a * dua + b * dub) * tw * 65536.0f);
        int32_t V = (int32_t)((v[0].tex_coord.y + a * dva + b * dvb) * th * 65536.0f);
        uint32_t* line = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (size_t)y * sRenderSurface->pitch);
        for (int x = xs; x < xe; x++, A += dA, B += dB, U += dU, V += dV) {
            if ((uint32_t)A >= 65536u || (uint32_t)B >= 65536u) continue;
            const int tx = U >> 16, ty = V >> 16;
            if ((unsigned)tx >= (unsigned)tw || (unsigned)ty >= (unsigned)th) continue;
            const unsigned char* sp = tex + ((size_t)ty * tw + tx) * 4;
            if (!sp[3]) continue;
            unsigned sa = sp[3] * ca, sr = (white ? 255u : sp[0]) * cr, sg = (white ? 255u : sp[1]) * cg,
                     sb = (white ? 255u : sp[2]) * cb;
            sa = (sa + 1 + (sa >> 8)) >> 8;
            if (!sa) continue;
            sr = (sr + 1 + (sr >> 8)) >> 8; sg = (sg + 1 + (sg >> 8)) >> 8; sb = (sb + 1 + (sb >> 8)) >> 8;
            const uint32_t d = line[x];
            if (sa == 255) { line[x] = 0xFF000000u | (sr << 16) | (sg << 8) | sb; continue; }
            const unsigned inv = 255 - sa;
            unsigned r = sr * sa + ((d >> 16) & 255) * inv, g = sg * sa + ((d >> 8) & 255) * inv, bl = sb * sa + (d & 255) * inv;
            r = (r + 1 + (r >> 8)) >> 8; g = (g + 1 + (g >> 8)) >> 8; bl = (bl + 1 + (bl >> 8)) >> 8;
            line[x] = 0xFF000000u | (r << 16) | (g << 8) | bl;
        }
    }
    return true;
}

/* The fixed 480p dialogue plane already fits the viewport at integer 2x. */
bool PortFbBlendOverlay2x(SDL_Renderer* renderer, const uint32_t* source, int stride, const SDL_Rect* dest) {
#ifdef __ARM_NEON
    if (dest->x < 0 || dest->y < 0 || dest->w <= 0 || dest->h <= 0 ||
        dest->w > 640 - dest->x || dest->h > 480 - dest->y || ((dest->w | dest->h) & 1) ||
        !PortFbBeginGlyphBatch(renderer))
        return false;

    uint8_t* pixels = sRenderSurface->pixels;
    const int pitch = sRenderSurface->pitch;
    for (int y = 0; y < dest->h / 2; y++, source += stride) {
        uint32_t* upper = (uint32_t*)(pixels + (dest->y + y * 2) * pitch) + dest->x;
        uint32_t* lower = (uint32_t*)((uint8_t*)upper + pitch);
        for (int x = 0; x < dest->w / 2; x++) {
            const uint32_t pixel = source[x];
            const unsigned alpha = pixel >> 24;
            if (!alpha)
                continue;
            const uint32x2_t color = vdup_n_u32(pixel);
            if (alpha == 255) {
                vst1_u32(upper + x * 2, color);
                vst1_u32(lower + x * 2, color);
            } else {
                const uint8x8_t rgb = vreinterpret_u8_u32(color);
                const uint8x8_t in = vdup_n_u8((uint8_t)alpha), out = vmvn_u8(in);
                const uint8x8_t a = vreinterpret_u8_u32(vld1_u32(upper + x * 2));
                const uint8x8_t b = vreinterpret_u8_u32(vld1_u32(lower + x * 2));
                vst1_u32(upper + x * 2, vreinterpret_u32_u8(BlendOverlayChannels(rgb, a, in, out)));
                vst1_u32(lower + x * 2, vreinterpret_u32_u8(BlendOverlayChannels(rgb, b, in, out)));
            }
        }
    }
    return true;
#else
    (void)renderer; (void)source; (void)stride; (void)dest;
    return false;
#endif
}

static uint32_t ScaleGlyphRgb(uint32_t rgb, unsigned factor) {
    const uint32_t rb = 0x00FF00FFu;
    uint32_t redBlue = (rgb & rb) * factor + 0x00010001u;
    uint32_t green = ((rgb >> 8) & 255u) * factor + 1;
    redBlue += (redBlue >> 8) & rb;
    green += green >> 8;
    return ((redBlue >> 8) & rb) | (green & 0xFF00u);
}

static uint32_t BlendGlyphPixel(uint32_t rgb, uint32_t dst, unsigned opacity) {
    /* The software blitter rounds each term separately when tinting.
       White glyphs take its unmodulated, combined-sum blend instead. */
    if (rgb != 0x00FFFFFFu)
        return ScaleGlyphRgb(rgb, opacity) + ScaleGlyphRgb(dst, 255 - opacity);
    const uint32_t rb = 0x00FF00FFu;
    const uint32_t inv = 255 - opacity;
    uint32_t redBlue = (rgb & rb) * opacity + (dst & rb) * inv + 0x00010001u;
    uint32_t green = ((rgb >> 8) & 255u) * opacity + ((dst >> 8) & 255u) * inv + 1;
    redBlue += (redBlue >> 8) & rb;
    green += green >> 8;
    return ((redBlue >> 8) & rb) | (green & 0xFF00u);
}

/* Candidate for the handheld's fractional menu overlay. SDL's software
   nearest blitter uses 16.16 pixel-centre sampling and separately rounded
   source/destination alpha terms. Keep the same calculation here. */
bool PortFbBlendOverlayScaled(SDL_Renderer* renderer, const uint32_t* source, int width, int height,
                              const SDL_Rect* dest) {
    uint16_t xMap[640];
    uint8_t repeats[240];
    static int grouped = -1;
    if (grouped < 0) grouped = SDL_getenv("KHCOM_FBDEV_OVERLAY_240_RUNS") != NULL;
    if (!source || width <= 0 || height <= 0 || dest->x < 0 || dest->y < 0 ||
        dest->w <= 0 || dest->h <= 0 || dest->x + dest->w > 640 || dest->y + dest->h > 480 ||
        !PortFbBeginGlyphBatch(renderer)) return false;
    static bool logged;
    if (!logged) { PortLog("fbdev: direct fractional overlay active"); logged = true; }
    if (UseOverlayRowGroups(width, dest)) {
        BlendOverlayRowGroups(source, width, height, dest);
        return true;
    }
    const uint64_t dx = ((uint64_t)width << 16) / dest->w, dy = ((uint64_t)height << 16) / dest->h;
    uint64_t pos = dx / 2, py = dy / 2;
    for (int x = 0; x < dest->w; x++, pos += dx) xMap[x] = (uint16_t)(pos >> 16);
    bool runs = grouped && width == 240 && dest->w == 640;
    if (runs) {
        memset(repeats, 0, sizeof(repeats));
        for (int x = 0; x < dest->w; x++) repeats[xMap[x]]++;
        for (int x = 0; x < 240; x++) if (repeats[x] < 2 || repeats[x] > 3) runs = false;
        if (runs) { static bool logged; if (!logged) { PortLog("fbdev: overlay 240 runs active"); logged = true; } }
    }
    for (int y = 0; y < dest->h; y++, py += dy) {
        const uint32_t* src = source + (py >> 16) * width;
        uint32_t* dst = (uint32_t*)((uint8_t*)sRenderSurface->pixels + (dest->y + y) * sRenderSurface->pitch) + dest->x;
        if (runs) {
            int x = 0;
            for (int sx = 0; sx < 240; sx++) {
                const uint32_t pixel = src[sx];
                const unsigned alpha = pixel >> 24, count = repeats[sx];
                if (alpha == 255) {
                    dst[x] = dst[x + 1] = pixel;
                    if (count == 3) dst[x + 2] = pixel;
                } else if (alpha) {
                    const uint32_t fg = ScaleGlyphRgb(pixel, alpha);
                    for (unsigned j = 0; j < count; j++) dst[x + j] = fg + ScaleGlyphRgb(dst[x + j], 255 - alpha);
                }
                x += (int)count;
            }
            continue;
        }
        for (int x = 0; x < dest->w; x++) {
            const uint32_t pixel = src[xMap[x]];
            const unsigned alpha = pixel >> 24;
            if (alpha == 255) dst[x] = pixel;
            else if (alpha) dst[x] = ScaleGlyphRgb(pixel, alpha) + ScaleGlyphRgb(dst[x], 255 - alpha);
        }
    }
    return true;
}

typedef struct {
    const uint32_t* source;
    const uint16_t* xMap;
    const uint16_t* first; /* NULL: per-output-pixel loop */
    int width, outW, outH, outX;
    uint8_t* base;
    int pitch;
    uint64_t dy;
} SparseJob;

static void SparseBand(void* ctx, int bandBegin, int bandEnd);

/* Preserve SDL's pixel-centre mapping and alpha arithmetic, but avoid
 * visiting transparent ends (and entire empty rows) of sparse menu layers. */
bool PortFbBlendOverlayScaledSparse(SDL_Renderer* renderer, const uint32_t* source, int width, int height,
                                    const SDL_Rect* dest) {
    uint16_t xMap[640];
    if (!source || width <= 0 || height <= 0 || dest->x < 0 || dest->y < 0 ||
        dest->w <= 0 || dest->h <= 0 || dest->x + dest->w > 640 || dest->y + dest->h > 480 ||
        !PortFbBeginGlyphBatch(renderer)) return false;
    if (UseOverlayRowGroups(width, dest)) {
        BlendOverlayRowGroups(source, width, height, dest);
        return true;
    }
    const uint64_t dx = ((uint64_t)width << 16) / dest->w, dy = ((uint64_t)height << 16) / dest->h;
    uint64_t pos = dx / 2;
    for (int x = 0; x < dest->w; x++, pos += dx) xMap[x] = (uint16_t)(pos >> 16);
    /* Optionally walk source pixels: one alpha test and one scaled foreground
     * per output run, and no destination term over black. */
    static int grouped = -1;
    if (grouped < 0) grouped = SDL_getenv("KHCOM_FBDEV_SPARSE_RUNS") != NULL;
    uint16_t first[641]; /* first output column of each source column */
    const bool runs = grouped && width <= 640;
    if (runs) {
        static bool logged;
        if (!logged) { PortLog("fbdev: sparse overlay runs active"); logged = true; }
        for (int sx = 0, x = 0; sx <= width; sx++) {
            while (x < dest->w && xMap[x] < sx) x++;
            first[sx] = (uint16_t)x;
        }
    }
    SparseJob job = { source, xMap, runs ? first : NULL, width, dest->w, dest->h, dest->x,
        (uint8_t*)sRenderSurface->pixels + dest->y * sRenderSurface->pitch, sRenderSurface->pitch, dy };
    if (!ParallelPresent() || !PortPpuParallelRows(SparseBand, &job, height, 8))
        SparseBand(&job, 0, height);
    return true;
}

static void SparseBand(void* ctx, int bandBegin, int bandEnd) {
    const SparseJob* job = ctx;
    const uint32_t* source = job->source;
    const uint16_t* xMap = job->xMap;
    const uint16_t* first = job->first;
    const bool runs = first != NULL;
    const int width = job->width;
    const uint64_t dy = job->dy;
    int previous = -1, begin = 0, end = 0;
    int sourceLeft = 0, sourceRight = 0;
    int y = FirstOutputRow((unsigned)bandBegin, dy / 2, dy, job->outH);
    uint64_t py = dy / 2 + (uint64_t)y * dy;
    for (; y < job->outH; y++, py += dy) {
        const int sy = (int)(py >> 16);
        if (sy >= bandEnd)
            break;
        const uint32_t* src = source + sy * width;
        if (sy != previous) {
            int left = 0, right = width, lo, hi;
            while (left < right && !(src[left] >> 24)) left++;
            while (right > left && !(src[right - 1] >> 24)) right--;
            lo = 0; hi = job->outW;
            while (lo < hi) { int mid = (lo + hi) / 2; if (xMap[mid] < left) lo = mid + 1; else hi = mid; }
            begin = lo;
            lo = begin; hi = job->outW;
            while (lo < hi) { int mid = (lo + hi) / 2; if (xMap[mid] < right) lo = mid + 1; else hi = mid; }
            end = lo;
            sourceLeft = left;
            sourceRight = right;
            previous = sy;
        }
        uint32_t* dst = (uint32_t*)(job->base + (size_t)y * job->pitch) + job->outX;
        if (runs) {
            for (int sx = sourceLeft; sx < sourceRight; sx++) {
                const uint32_t pixel = src[sx];
                const unsigned alpha = pixel >> 24;
                if (!alpha) continue;
                const int stop = first[sx + 1];
                if (alpha == 255) {
                    for (int x = first[sx]; x < stop; x++) dst[x] = pixel;
                } else {
                    const uint32_t fg = ScaleGlyphRgb(pixel, alpha);
                    for (int x = first[sx]; x < stop; x++) {
                        const uint32_t under = dst[x];
                        dst[x] = (under & 0x00FFFFFFu) ? fg + ScaleGlyphRgb(under, 255 - alpha) : fg;
                    }
                }
            }
            continue;
        }
        for (int x = begin; x < end; x++) {
            const uint32_t pixel = src[xMap[x]];
            const unsigned alpha = pixel >> 24;
            if (alpha == 255) dst[x] = pixel;
            else if (alpha) dst[x] = ScaleGlyphRgb(pixel, alpha) + ScaleGlyphRgb(dst[x], 255 - alpha);
        }
    }
}

void PortFbDrawGlyphMaskClipped(const uint8_t* alpha, int x, int y, int w, int h, uint32_t rgb, const SDL_Rect* clip) {
    const int left = SDL_max(SDL_max(x, 0), clip ? clip->x : 0);
    const int right = SDL_min(SDL_min(x + w, 640), clip ? clip->x + clip->w : 640);
    const int top = SDL_max(SDL_max(y, 0), clip ? clip->y : 0);
    const int bottom = SDL_min(SDL_min(y + h, 480), clip ? clip->y + clip->h : 480);
    if (left >= right || top >= bottom)
        return;
    static bool logged;
    if (!logged) {
        PortLog("hd-text: direct alpha glyph active");
        logged = true;
    }
    rgb &= 0x00FFFFFFu;
    for (int row = top; row < bottom; row++) {
        uint32_t* dst = (uint32_t*)((uint8_t*)sRenderSurface->pixels + row * sRenderSurface->pitch);
        const uint8_t* coverage = alpha + (row - y) * w + left - x;
        for (int col = left; col < right; col++) {
            const unsigned opacity = *coverage++;
            if (opacity)
                dst[col] = opacity == 255 ? rgb : BlendGlyphPixel(rgb, dst[col], opacity);
        }
    }
}

void PortFbDrawGlyphMask(const uint8_t* alpha, int x, int y, int w, int h, uint32_t rgb) {
    PortFbDrawGlyphMaskClipped(alpha, x, y, w, h, rgb, NULL);
}

static void CopyRows(uint8_t* dst, const SDL_Surface* src, int h, size_t rowBytes) {
    /* The visible region is contiguous only when neither surface has row padding. */
    if (rowBytes == sFix.line_length && rowBytes == (size_t)src->pitch) {
        memcpy(dst, src->pixels, (size_t)h * rowBytes);
        return;
    }
    for (int y = 0; y < h; y++)
        memcpy(dst + (size_t)y * sFix.line_length, (const uint8_t*)src->pixels + (size_t)y * src->pitch, rowBytes);
}

static int SDLCALL FbCopyWorker(void* unused) {
    (void)unused;
    for (;;) {
        SDL_WaitSemaphore(sAsyncFbGo);
        if (sAsyncFbStopping)
            return 0;
        CopyRows(sAsyncFbJob.destination, sAsyncFbJob.source, sAsyncFbJob.height, sAsyncFbJob.rowBytes);
#ifdef KHCOM_KMS_BUILD
        if (sAsyncFbJob.kmsPage >= 0)
            KmsSubmit(sAsyncFbJob.kmsPage); /* with the panel pacing, waits here for its refresh */
#endif
        SDL_SignalSemaphore(sAsyncFbDone);
    }
}

static bool StartFbCopyWorker(void) {
    if (sAsyncFbThread)
        return true;
    sAsyncFbGo = SDL_CreateSemaphore(0);
    sAsyncFbDone = SDL_CreateSemaphore(0);
    if (sAsyncFbGo && sAsyncFbDone)
        sAsyncFbThread = SDL_CreateThread(FbCopyWorker, "fbdev copy", NULL);
    if (!sAsyncFbThread) {
        SDL_DestroySemaphore(sAsyncFbGo);
        SDL_DestroySemaphore(sAsyncFbDone);
        sAsyncFbGo = sAsyncFbDone = NULL;
        sAsyncFbRequested = false;
        return false;
    }
    PortLog("fbdev: asynchronous panel copy active");
    return true;
}

static SDL_PixelFormat FbFormat(void) {
    if (sVar.bits_per_pixel == 16)
        return SDL_PIXELFORMAT_RGB565;
    return sVar.red.offset == 0 ? SDL_PIXELFORMAT_XBGR8888 : SDL_PIXELFORMAT_XRGB8888;
}

/* Sample the visible aperture before the next frame overwrites it. */
bool PortFbCapturePair(const char* framebufferName, const char* rendererName) {
    PortFbWaitCopy();
    if (!sFb || !sRenderSurface)
        return false;
    const SDL_PixelFormat format = FbFormat();
    SDL_Surface* snapshot = SDL_CreateSurface((int)sVar.xres, (int)sVar.yres, format);
    if (!snapshot)
        return false;
    const unsigned rowBytes = sVar.xres * (sVar.bits_per_pixel / 8);
    const uint8_t* shown = sFb + sFbOffset;
#ifdef KHCOM_KMS_BUILD
    if (sKms.on)
        shown = sKms.buf[sKms.lastSubmitted].pixels; /* the buffer last presented */
#endif
    for (int y = 0; y < snapshot->h; y++)
        memcpy((uint8_t*)snapshot->pixels + (size_t)y * snapshot->pitch,
               shown + (size_t)y * sFix.line_length, rowBytes);
    const bool saved = SDL_SaveBMP(snapshot, PortConfigPath(framebufferName));
    SDL_DestroySurface(snapshot);
    if (!saved || !SDL_SaveBMP(sRenderSurface, PortConfigPath(rendererName)))
        PortLog("fbdev: could not save paired capture: %s", SDL_GetError());
    return true;
}

static void WriteFrameTo(SDL_Surface* frame, uint8_t* dst) {
    const SDL_PixelFormat format = FbFormat();
    const int w = SDL_min(frame->w, (int)sVar.xres);
    const int h = SDL_min(frame->h, (int)sVar.yres);
    const unsigned bpp = sVar.bits_per_pixel / 8;
    if (w <= 0 || h <= 0)
        return;
    if (frame->pixels && !SDL_MUSTLOCK(frame) && SDL_GetSurfaceColorspace(frame) == SDL_COLORSPACE_SRGB &&
        !SDL_SurfaceHasColorKey(frame)) {
        if (frame->format == format) {
            /* SDL_ConvertPixels can copy the full pitch for equal formats. */
            CopyRows(dst, frame, h, (size_t)w * bpp);
            return;
        }
        /* Common software readback formats can go straight to aligned fbdev rows. */
        const bool packed = frame->format == SDL_PIXELFORMAT_RGB565 ||
            (SDL_ISPIXELFORMAT_PACKED(frame->format) && SDL_PIXELLAYOUT(frame->format) == SDL_PACKEDLAYOUT_8888);
        if (packed && !(sFix.line_length % bpp) &&
            SDL_ConvertPixels(w, h, frame->format, frame->pixels, frame->pitch, format, dst, (int)sFix.line_length))
            return;
    }
    SDL_Surface* conv = SDL_ConvertSurface(frame, format);
    if (conv) {
        CopyRows(dst, conv, h, (size_t)w * bpp);
        SDL_DestroySurface(conv);
    }
}

static void WriteFrame(SDL_Surface* frame) {
    WriteFrameTo(frame, sFb + sFbOffset);
}

#ifdef KHCOM_KMS_BUILD
/* The frame into a free KMS buffer, then to the flip (waiting for the panel when it paces the game). */
/* The frame into a KMS buffer on the PPU's workers: done on the main thread alone, the 1.2 MB copy cost GA36 about
   2 ms a frame more than the old /dev/fb0 copy (v0.10: 12 slow frames in 1000 against Riku). Bands of 32 rows. */
typedef struct { const uint8_t* src; uint8_t* dst; size_t srcPitch, dstPitch, rowBytes; } KmsCopyJob;
static void KmsCopyBand(void* ctx, int begin, int end) {
    const KmsCopyJob* j = (const KmsCopyJob*)ctx;
    for (int y = begin; y < end; y++)
        memcpy(j->dst + (size_t)y * j->dstPitch, j->src + (size_t)y * j->srcPitch, j->rowBytes);
}
static bool KmsCopyParallel(SDL_Surface* frame, uint8_t* dst) {
    static int off = -1;
    if (off < 0) off = SDL_getenv("KHCOM_KMS_SERIAL_COPY") != NULL;
    if (off || frame != sRenderSurface || frame->format != FbFormat() || SDL_MUSTLOCK(frame) ||
        frame->w != (int)sVar.xres || frame->h != (int)sVar.yres)
        return false;
    KmsCopyJob job = { (const uint8_t*)frame->pixels, dst, (size_t)frame->pitch, sFix.line_length,
                       (size_t)frame->w * (sVar.bits_per_pixel / 8) };
    return PortPpuParallelRows(KmsCopyBand, &job, frame->h, 32) != 0;
}

static void KmsPresent(SDL_Renderer* renderer) {
    static int logEvery = -1;
    const uint64_t start = SDL_GetPerformanceCounter();
    SDL_Surface* frame = NULL;
    SDL_Surface* read = NULL;
    sKms.submitted = false;
    sKms.waitTicks = 0;
    PortFbWaitCopy(); /* the previous frame copied and handed to the panel */
    if (sRenderSurface) {
        if (SDL_FlushRenderer(renderer))
            frame = sRenderSurface;
    } else {
        frame = read = SDL_RenderReadPixels(renderer, NULL);
    }
    if (!frame)
        return;
    const uint64_t ready = SDL_GetPerformanceCounter();
    {
        /* The copy into the KMS buffer and the wait for the panel go to the copy thread: they overlap the next frame's
           game logic instead of adding to this frame (2 ms of copy bound by memory, v0.10: about 12 slow frames in
           1000 against Riku). The next Present waits for it (PortFbWaitCopy), so the panel still paces the game.
           Opt-in (KHCOM_KMS_ASYNC_COPY=1): on the GA36 the copy then competes with the PPU workers for memory, and
           against Riku in HD slow frames rose from 5-10 to 27-28 in 1000 (27/11, three runs each). */
        static int sync = -1;
        if (sync < 0) sync = SDL_getenv("KHCOM_KMS_ASYNC_COPY") == NULL || SDL_getenv("KHCOM_KMS_SYNC_COPY") != NULL;
        if (!sync && frame == sRenderSurface && frame->format == FbFormat() && !SDL_MUSTLOCK(frame) &&
            frame->w == (int)sVar.xres && frame->h == (int)sVar.yres && StartFbCopyWorker()) {
            const int page = KmsAcquire();
            sAsyncFbJob.destination = sKms.buf[page].pixels;
            sAsyncFbJob.source = frame;
            sAsyncFbJob.height = frame->h;
            sAsyncFbJob.rowBytes = (size_t)frame->w * (sVar.bits_per_pixel / 8);
            sAsyncFbJob.kmsPage = page;
            sAsyncFbPending = true;
            SDL_SignalSemaphore(sAsyncFbGo);
            sKms.submitted = true;
            sKms.stats.presents++;
            if (sProfileFb) sDrawTicks = ready - start;
            return;
        }
    }
    const int page = KmsAcquire();
    const uint64_t copyStart = SDL_GetPerformanceCounter();
    if (!KmsCopyParallel(frame, sKms.buf[page].pixels))
        WriteFrameTo(frame, sKms.buf[page].pixels);
    const uint64_t copied = SDL_GetPerformanceCounter();
    KmsSubmit(page);
    const uint64_t end = SDL_GetPerformanceCounter();
    SDL_DestroySurface(read);
    sKms.submitted = true;
    sKms.waitTicks = (copyStart - ready) + (end - copied);
    sKms.stats.presents++;
    if (sProfileFb) {
        sDrawTicks = ready - start;
        sCopyTicks = copied - copyStart;
    }
    /* KHCOM_KMS_LOG, KHCOM_PIECE_LOG or KHCOM_FRAMELOG: the flip counters every 600 presents */
    if (logEvery < 0)
        logEvery = SDL_getenv("KHCOM_KMS_LOG") || SDL_getenv("KHCOM_PIECE_LOG") || SDL_getenv("KHCOM_FRAMELOG");
    if (logEvery && sKms.stats.presents % 600 == 0)
        PortLog("kms: presents %lu flips %lu replaced %lu repeated %lu lost %lu (last wait %.3f ms)", sKms.stats.presents,
                sKms.stats.flips, sKms.stats.replaced, sKms.stats.repeated, sKms.stats.timeouts,
                sKms.waitTicks * 1000.0 / (double)SDL_GetPerformanceFrequency());
}
#endif

/* The HD title's still layers (port_main.c TitleStillBegin): the whole frame as drawn up to the logo's parts, kept
   and copied back on the next frames while what made it is unchanged. Rows split over the PPU workers (memory bound). */
#define STILL_SLOTS 4 /* port_main.c keeps as many */
static uint32_t* sStillLayers[STILL_SLOTS];
typedef struct { uint32_t* to; const uint32_t* from; int toPitch, fromPitch; } StillCopy;
static void StillCopyBand(void* ctx, int begin, int end) {
    const StillCopy* c = (const StillCopy*)ctx;
    for (int y = begin; y < end; y++)
        memcpy(c->to + (size_t)y * c->toPitch, c->from + (size_t)y * c->fromPitch, 640 * 4);
}
static bool StillCopyRows(SDL_Renderer* renderer, int slot, int save) {
    if (slot < 0 || slot >= STILL_SLOTS || !PortFbBeginGlyphBatch(renderer) ||
        sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return false;
    uint32_t** layer = &sStillLayers[slot];
    if (!*layer && !(save && (*layer = (uint32_t*)SDL_malloc((size_t)640 * 480 * 4)) != NULL))
        return false;
    uint32_t* const sStillLayer = *layer;
    uint32_t* surface = (uint32_t*)sRenderSurface->pixels;
    const int pitch = sRenderSurface->pitch / 4;
    StillCopy c = { save ? sStillLayer : surface, save ? surface : sStillLayer, save ? 640 : pitch, save ? pitch : 640 };
    if (!ParallelPresent() || !PortPpuParallelRows(StillCopyBand, &c, 480, 32))
        StillCopyBand(&c, 0, 480);
    return true;
}
bool PortFbStillSave(SDL_Renderer* renderer, int slot) { return StillCopyRows(renderer, slot, 1); }
bool PortFbStillRestore(SDL_Renderer* renderer, int slot) { return StillCopyRows(renderer, slot, 0); }
/* KHCOM_GA36_TITLE_STILL_CHECK: pixels of the frame as drawn that differ from the kept layer (-1: no layer), outside
   skip (x0, y0, x1, y1: the press-start bar, drawn over the layer each frame) */
int PortFbStillCompare(SDL_Renderer* renderer, int slot, const int* skip) {
    const uint32_t* sStillLayer = slot >= 0 && slot < STILL_SLOTS ? sStillLayers[slot] : NULL;
    if (!sStillLayer || !PortFbBeginGlyphBatch(renderer) || sRenderSurface->format != SDL_PIXELFORMAT_XRGB8888)
        return -1;
    int differ = 0;
    for (int y = 0; y < 480; y++) {
        const uint32_t* a = (const uint32_t*)((const uint8_t*)sRenderSurface->pixels + (size_t)y * sRenderSurface->pitch);
        const uint32_t* b = sStillLayer + (size_t)y * 640;
        if (memcmp(a, b, 640 * 4))
            for (int x = 0; x < 640; x++)
                differ += (a[x] & 0xFFFFFFu) != (b[x] & 0xFFFFFFu) &&
                          !(x >= skip[0] && x < skip[2] && y >= skip[1] && y < skip[3]);
    }
    return differ;
}

/* KHCOM_TEAR_LOG=1: which line the panel was reading when each copy into the picture it shows began and ended. A copy
   the panel crosses is a torn frame; page flips never copy into the shown buffer.
   KHCOM_TEAR_BARS=1: moving vertical bars over the picture, to see it. */
static struct { int fd, tried; unsigned long frames, torn, shownWrites; int first, last; } sTear = { .fd = -1 };
static int TearLine(void) {
#ifdef KHCOM_KMS_BUILD
    if (!sTear.tried) {
        sTear.tried = 1;
        sTear.fd = sKms.on ? sKms.fd : open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    }
    union drm_wait_vblank v = { .request = { .type = _DRM_VBLANK_RELATIVE, .sequence = 0 } };
    static uint64_t before;
    static double period = 1e9 / 77.378;
    if (sTear.fd < 0 || ioctl(sTear.fd, DRM_IOCTL_WAIT_VBLANK, &v) != 0)
        return -1;
    const uint64_t at = (uint64_t)v.reply.tval_sec * 1000000000ull + (uint64_t)v.reply.tval_usec * 1000ull;
    static unsigned sequence;
    if (before && v.reply.sequence > sequence && v.reply.sequence - sequence < 4)
        period = (double)(at - before) / (v.reply.sequence - sequence);
    before = at;
    sequence = v.reply.sequence;
    return (int)((double)(KmsClockNs() - at) / period * 1000.0); /* thousandths of a refresh, from the blanking on */
#else
    return -1;
#endif
}
static bool TearLog(void) {
    static int on = -1;
    if (on < 0) on = SDL_getenv("KHCOM_TEAR_LOG") != NULL;
    return on != 0;
}
static void TearCopy(int begin, int end, bool shown) {
    if (!TearLog()) return;
    sTear.frames++;
    sTear.shownWrites += shown;
    /* the copy runs down the picture as the panel does: whole only if it stays ahead of it from the first line on */
    if (shown && (begin > 60 || end < begin || end > 900)) sTear.torn++;
    if (sTear.frames % 300 == 0)
        PortLog("tear: %lu copies, %lu into the shown picture, %lu cut by the panel; last from %d to %d thousandths",
                sTear.frames, sTear.shownWrites, sTear.torn, begin, end);
}
static void TearBars(SDL_Renderer* renderer) {
    static int on = -1, step;
    if (on < 0) on = SDL_getenv("KHCOM_TEAR_BARS") != NULL;
    if (!on || !sRenderSurface) return;
    PortFbWaitCopy();
    if (!SDL_FlushRenderer(renderer)) return;
    step = (step + 8) % 160;
    for (int x = step - 160; x < sRenderSurface->w; x += 160) {
        const SDL_Rect bar = { x, 0, 40, sRenderSurface->h };
        SDL_FillSurfaceRect(sRenderSurface, &bar, 0xFFFFFFFF);
    }
}

/* Copies the renderer's frame to the framebuffer (call before presenting). */
void PortFbPresent(SDL_Renderer* renderer) {
    sDrawTicks = sCopyTicks = 0;
    if (!sFb)
        return;
    TearBars(renderer);
#ifdef KHCOM_KMS_BUILD
    if (sKms.on) {
        KmsPresent(renderer);
        TearCopy(0, 0, false);
        return;
    }
#endif
    uint64_t start = sProfileFb ? SDL_GetPerformanceCounter() : 0;
    if (sRenderSurface) {
        PortFbWaitCopy();
        if (SDL_FlushRenderer(renderer)) {
            uint64_t ready = sProfileFb ? SDL_GetPerformanceCounter() : 0;
            if (sAsyncFbRequested && !TearLog() && sRenderSurface->format == FbFormat() &&
                sRenderSurface->w == (int)sVar.xres && sRenderSurface->h == (int)sVar.yres &&
                !SDL_MUSTLOCK(sRenderSurface) && StartFbCopyWorker()) {
                sAsyncFbJob.destination = sFb + sFbOffset;
                sAsyncFbJob.source = sRenderSurface;
                sAsyncFbJob.height = sRenderSurface->h;
                sAsyncFbJob.rowBytes = (size_t)sRenderSurface->w * (sVar.bits_per_pixel / 8);
                sAsyncFbJob.kmsPage = -1;
                sAsyncFbPending = true;
                SDL_SignalSemaphore(sAsyncFbGo);
                if (sProfileFb)
                    sDrawTicks = ready - start;
                return;
            }
            {
                const int from = TearLog() ? TearLine() : 0;
                WriteFrame(sRenderSurface);
                if (TearLog()) TearCopy(from, TearLine(), true);
            }
            if (sProfileFb) {
                sDrawTicks = ready - start;
                sCopyTicks = SDL_GetPerformanceCounter() - ready;
            }
        }
        return;
    }
    SDL_Surface* frame = SDL_RenderReadPixels(renderer, NULL);
    if (frame) {
        uint64_t ready = sProfileFb ? SDL_GetPerformanceCounter() : 0;
        WriteFrame(frame);
        if (sProfileFb) {
            sDrawTicks = ready - start;
            sCopyTicks = SDL_GetPerformanceCounter() - ready;
        }
        SDL_DestroySurface(frame);
    }
}
