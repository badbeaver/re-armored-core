/* Diagnostics: stall detection and the watchdog.
 *
 * Recent BIOS calls and indirect (looked-up) calls are kept in small rings.
 * When the game stops making progress, the report lists the calls it keeps
 * repeating, which is usually where it is waiting.
 *
 * - Stall (headless only): the picture has not changed for --stall N frames
 *   (default 500, 10 s) after the last scripted button press. Exits with 4.
 * - Watchdog: no frame for 10 s of real time. Headless: report and exit with 5.
 *   With a window: report once and keep going (the window may just be held
 *   by a drag or a debugger). */
#include "hw.h"

#include <SDL3/SDL.h>
#include <string.h>

#define RING 4096
typedef struct { uint32_t what, ra; } Rec;
static Rec bios_ring[RING], call_ring[RING];
static volatile uint32_t bios_n, call_n;

void diag_bios(uint32_t table, uint32_t n, uint32_t ra) { bios_ring[bios_n++ % RING] = (Rec){(table << 8) | n, ra}; }
void diag_call(uint32_t addr, uint32_t ra) { call_ring[call_n++ % RING] = (Rec){addr, ra}; }

static void top(const char *title, const Rec *ring, uint32_t n, int is_bios) {
    uint32_t count = n < RING ? n : RING;
    if (!count) { fprintf(stderr, "  %s: none\n", title); return; }
    /* count distinct (what, ra) pairs; small tables, so a linear scan is fine */
    static Rec keys[RING]; static uint32_t hits[RING]; uint32_t k = 0;
    for (uint32_t i = 0; i < count; i++) {
        Rec r = ring[(n - 1 - i) % RING];
        uint32_t j = 0;
        while (j < k && (keys[j].what != r.what || keys[j].ra != r.ra)) j++;
        if (j == k) { keys[k] = r; hits[k] = 0; k++; }
        hits[j]++;
    }
    fprintf(stderr, "  %s (last %u):\n", title, count);
    for (int shown = 0; shown < 8; shown++) {
        uint32_t best = 0, bi = UINT32_MAX;
        for (uint32_t j = 0; j < k; j++) if (hits[j] > best) { best = hits[j]; bi = j; }
        if (bi == UINT32_MAX) break;
        if (is_bios) fprintf(stderr, "    %5u x  %02X:%02X  from %08X\n", best, keys[bi].what >> 8, keys[bi].what & 0xFF, keys[bi].ra);
        else fprintf(stderr, "    %5u x  %08X  from %08X\n", best, keys[bi].what, keys[bi].ra);
        hits[bi] = 0;
    }
}

void overlay_report(void);

void diag_report(const char *reason, int frame) {
    fprintf(stderr, "\n[diag] %s at frame %d\n", reason, frame);
    if (g_cpu) fprintf(stderr, "  ra=%08X sp=%08X v0=%08X a0=%08X\n", g_cpu->r[31], g_cpu->r[29], g_cpu->r[2], g_cpu->r[4]);
    overlay_report();
    top("most frequent BIOS calls", bios_ring, bios_n, 1);
    top("most frequent indirect calls", call_ring, call_n, 0);
    fflush(stderr);
}

/* ---- stall detection (headless) ------------------------------------------------- */

int g_stall_frames = 500;
static uint64_t last_hash;
static int same_since;

/* Called once per frame with the picture just presented. quiet_from: the
 * first frame after all scripted input (stall checks start there). */
void diag_frame(const uint32_t *rgba, int n_pixels, int frame, int quiet_from) {
    if (!g_headless || !g_stall_frames) return;
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < n_pixels; i += 3) { h ^= rgba[i]; h *= 1099511628211ull; }
    if (h != last_hash || frame < quiet_from) { last_hash = h; same_since = frame; return; }
    if (frame - same_since >= g_stall_frames) {
        char msg[96];
        snprintf(msg, sizeof msg, "stalled: picture unchanged for %d frames", frame - same_since);
        diag_report(msg, frame);
        host_save_shot_now();
        exit(4);
    }
}

/* ---- watchdog -------------------------------------------------------------------- */

static volatile int frames_seen;
static volatile int watchdog_paused;
void diag_tick(int frame) { frames_seen = frame; }
void diag_pause(int paused) { watchdog_paused = paused; }

static int SDLCALL watchdog(void *arg) {
    (void)arg;
    int last = -1, still = 0, reported = 0;
    for (;;) {
        SDL_Delay(1000);
        int f = frames_seen;
        if (f != last || watchdog_paused) { last = f; still = 0; reported = 0; continue; }
        if (++still < 10 || reported) continue;
        diag_report("frozen: no frame for 10 s", f);
        if (g_headless) _Exit(5);
        reported = 1;
    }
    return 0;
}

void diag_start_watchdog(void) {
    SDL_Thread *t = SDL_CreateThread(watchdog, "watchdog", NULL);
    if (t) SDL_DetachThread(t);
}

/* ---- store watching (watch build only) ------------------------------------------ */

#ifdef RC_WATCH
/* AC_WATCH=ADDR[:LEN] (hex): print every game store that touches the range,
 * from frame AC_WATCH_FROM on (default 0), at most 2000 lines. */
void rc_watch_store(uint32_t a, int size, uint32_t v, const char *fn) {
    static int init, from, lines;
    static uint32_t lo, hi;
    if (!init) {
        init = 1;
        const char *w = getenv("AC_WATCH"), *f = getenv("AC_WATCH_FROM");
        if (w) { unsigned len = 2; lo = (uint32_t)strtoul(w, NULL, 16); const char *c = strchr(w, ':'); if (c) len = (unsigned)strtoul(c + 1, NULL, 16); hi = lo + len; lo &= 0x1FFFFFFF; hi &= 0x1FFFFFFF; }
        if (f) from = atoi(f);
    }
    uint32_t p = a & 0x1FFFFFFF;
    if (p + (uint32_t)size <= lo || p >= hi || frames_seen < from || lines >= 2000) return;
    lines++;
    fprintf(stderr, "[watch] frame %d %s wrote%d %08X = %X (ra=%08X)\n", frames_seen, fn, size * 8, a, v, g_cpu ? g_cpu->r[31] : 0);
}
#endif
