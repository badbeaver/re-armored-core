/* GPU: GP0/GP1 command processing and a software rasteriser into 1024x512
 * 15-bit VRAM. Display output is handed to the host layer at vblank.
 *
 * Upscaling: with an internal scale S > 1 every drawing operation also goes to a
 * second, S-times larger copy of VRAM (hv). Native VRAM stays authoritative: the
 * game reads it back, textures are fetched from it, and at 1x nothing changes.
 * Polygons are rasterised again at S x resolution with their exact vertex
 * positions (sharper edges, smoother shading and texture mapping); sprites,
 * lines, fills and CPU uploads become S x S blocks; VRAM copies copy the hi-res
 * pixels too, so drawn pictures keep their resolution when the game moves them.
 * The display is shown from hv, except 24-bit (movie) frames.
 * With the GPU renderer (g_gpu_renderer, glr.c) the graphics card draws that copy
 * instead of hv; native VRAM is still drawn here. */
#include <stdio.h>
#include <math.h>
#include "hw.h"
#include "glr.h"

#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

uint16_t vram[512][1024];

static int S = 1;            /* internal resolution scale */
static uint16_t *hv;         /* (512*S) rows of hv_stride = 1024*S pixels; NULL at 1x */
static int hv_stride;
static int use_gl;           /* the hi-res copy is drawn by the graphics card (glr.c) instead of hv */
static int in_tri;           /* plot() called by a primitive that draws its own hi-res copy */
static inline uint16_t *hpix(int x, int y) { return &hv[(size_t)y * hv_stride + x]; }

/* ---- state ------------------------------------------------------------------ */

static struct {
    /* drawing */
    int tp_x, tp_y, semi, depth, dither, draw_display, tex_disable;
    int rect_flip_x, rect_flip_y;
    int tw_mask_x, tw_mask_y, tw_off_x, tw_off_y;
    int da_x1, da_y1, da_x2, da_y2;
    int off_x, off_y;
    int mask_set, mask_check;
    /* display */
    int disp_x, disp_y, disp_enabled;
    int h1, h2, v1, v2;
    int hres, vres, pal, rgb24, interlace;
    int dma_dir, irq;
    int field;
} g;

/* command FIFO for multi-word GP0 commands */
static uint32_t cmd[64], cmd_tag[64];
uint32_t g_gp0_tag;
static int cmd_len, cmd_need;
static int polyline; /* collecting a polyline */

/* VRAM transfer (CPU <-> VRAM) */
static struct { int active, x, y, w, h, cx, cy; } xfer_in, xfer_out;

/* ---- pixel helpers ------------------------------------------------------------ */

static inline uint16_t *pix(int x, int y) { return &vram[y & 511][x & 1023]; }

static inline uint16_t blend(uint16_t back, uint16_t front, int mode) {
    int br = back & 31, bg = (back >> 5) & 31, bb = (back >> 10) & 31;
    int fr = front & 31, fg = (front >> 5) & 31, fb = (front >> 10) & 31;
    int r, gg, b;
    switch (mode) {
    case 0: r = (br + fr) >> 1; gg = (bg + fg) >> 1; b = (bb + fb) >> 1; break;
    case 1: r = br + fr; gg = bg + fg; b = bb + fb; break;
    case 2: r = br - fr; gg = bg - fg; b = bb - fb; break;
    default: r = br + (fr >> 2); gg = bg + (fg >> 2); b = bb + (fb >> 2); break;
    }
    r = r < 0 ? 0 : r > 31 ? 31 : r;
    gg = gg < 0 ? 0 : gg > 31 ? 31 : gg;
    b = b < 0 ? 0 : b > 31 ? 31 : b;
    return (uint16_t)(r | (gg << 5) | (b << 10) | (front & 0x8000));
}

static inline void hi_put(uint16_t *p, uint16_t c, int semi, int semi_mode) {
    if (g.mask_check && (*p & 0x8000)) return;
    if (semi) c = blend(*p, c, semi_mode);
    *p = c | (g.mask_set ? 0x8000 : 0);
}

/* One native pixel as an S x S block of the hi-res copy (x, y already in VRAM range). */
static void hi_block(int x, int y, uint16_t c, int semi, int semi_mode) {
    for (int j = 0; j < S; j++) {
        uint16_t *p = hpix(x * S, y * S + j);
        for (int i = 0; i < S; i++) hi_put(p + i, c, semi, semi_mode);
    }
}

static inline void plot(int x, int y, uint16_t c, int semi, int semi_mode) {
    if (x < g.da_x1 || x > g.da_x2 || y < g.da_y1 || y > g.da_y2) return;
    if (!in_tri) {
        if (hv) hi_block(x & 1023, y & 511, c, semi, semi_mode);
        else if (use_gl) { glr_dirty(x, y, x, y); glr_block(x & 1023, y & 511, (c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3, semi, semi_mode); }
    }
    uint16_t *p = pix(x, y);
    if (g.mask_check && (*p & 0x8000)) return;
    if (semi) c = blend(*p, c, semi_mode);
    *p = c | (g.mask_set ? 0x8000 : 0);
}

/* Texture lookup; returns 0 for the fully transparent texel. */
static inline uint16_t texel(int u, int v, int tpx, int tpy, int depth, int clut_x, int clut_y) {
    u = (u & ~(g.tw_mask_x * 8)) | ((g.tw_off_x & g.tw_mask_x) * 8);
    v = (v & ~(g.tw_mask_y * 8)) | ((g.tw_off_y & g.tw_mask_y) * 8);
    u &= 255; v &= 255;
    switch (depth) {
    case 0: { /* 4-bit */
        uint16_t w = *pix(tpx + (u >> 2), tpy + v);
        return *pix(clut_x + ((w >> ((u & 3) * 4)) & 15), clut_y);
    }
    case 1: { /* 8-bit */
        uint16_t w = *pix(tpx + (u >> 1), tpy + v);
        return *pix(clut_x + ((w >> ((u & 1) * 8)) & 255), clut_y);
    }
    default: return *pix(tpx + u, tpy + v);
    }
}

static inline uint16_t modulate(uint16_t t, int r, int gg, int b) {
    int tr = ((t & 31) * r) >> 7, tg = (((t >> 5) & 31) * gg) >> 7, tb = (((t >> 10) & 31) * b) >> 7;
    if (tr > 31) tr = 31;
    if (tg > 31) tg = 31;
    if (tb > 31) tb = 31;
    return (uint16_t)(tr | (tg << 5) | (tb << 10) | (t & 0x8000));
}

static inline uint16_t rgb15(int r, int gg, int b) {
    return (uint16_t)((r >> 3) | ((gg >> 3) << 5) | ((b >> 3) << 10));
}

/* ---- triangle rasteriser ------------------------------------------------------- */

/* hx, hy: position in hi-res pixels (x * S unless a sub-pixel one is known) */
typedef struct { int x, y, r, g, b, u, v, hx, hy; float fx, fy, dx, dy, z, q, iz; } Vtx;   /* dx, dy, z: interp.c; q: 1 / depth, 0: unknown */

typedef struct {
    int shaded, textured, raw, semi, semi_mode;
    int tpx, tpy, depth, clut_x, clut_y;
    int seam, machine;   /* see GlrPrim */
} Prim;

static inline int64_t edge(const Vtx *a, const Vtx *b, int x, int y) {
    return (int64_t)(b->x - a->x) * (y - a->y) - (int64_t)(b->y - a->y) * (x - a->x);
}

static void triangle(Vtx v0, Vtx v1, Vtx v2, const Prim *p) {
    int64_t area = edge(&v0, &v1, v2.x, v2.y);
    if (area == 0) return;
    if (area < 0) { Vtx t = v1; v1 = v2; v2 = t; area = -area; }
    /* PS1 rejects primitives larger than 1023x511 */
    int minx = v0.x, maxx = v0.x, miny = v0.y, maxy = v0.y;
    if (v1.x < minx) minx = v1.x; if (v1.x > maxx) maxx = v1.x;
    if (v2.x < minx) minx = v2.x; if (v2.x > maxx) maxx = v2.x;
    if (v1.y < miny) miny = v1.y; if (v1.y > maxy) maxy = v1.y;
    if (v2.y < miny) miny = v2.y; if (v2.y > maxy) maxy = v2.y;
    if (maxx - minx >= 1024 || maxy - miny >= 512) return;
    if (minx < g.da_x1) minx = g.da_x1;
    if (miny < g.da_y1) miny = g.da_y1;
    if (maxx > g.da_x2) maxx = g.da_x2;
    if (maxy > g.da_y2) maxy = g.da_y2;

    /* top-left fill rule: pixels exactly on right/bottom edges are not drawn */
    int bias0 = (v2.y < v1.y || (v2.y == v1.y && v2.x > v1.x)) ? 0 : -1;
    int bias1 = (v0.y < v2.y || (v0.y == v2.y && v0.x > v2.x)) ? 0 : -1;
    int bias2 = (v1.y < v0.y || (v1.y == v0.y && v1.x > v0.x)) ? 0 : -1;

    for (int y = miny; y <= maxy; y++) {
        for (int x = minx; x <= maxx; x++) {
            int64_t w0 = edge(&v1, &v2, x, y), w1 = edge(&v2, &v0, x, y), w2 = edge(&v0, &v1, x, y);
            if (w0 + bias0 < 0 || w1 + bias1 < 0 || w2 + bias2 < 0) continue;
            int r = v0.r, gg = v0.g, b = v0.b;
            if (p->shaded) {
                r = (int)((w0 * v0.r + w1 * v1.r + w2 * v2.r) / area);
                gg = (int)((w0 * v0.g + w1 * v1.g + w2 * v2.g) / area);
                b = (int)((w0 * v0.b + w1 * v1.b + w2 * v2.b) / area);
            }
            uint16_t c;
            int semi = p->semi;
            if (p->textured) {
                int u = (int)((w0 * v0.u + w1 * v1.u + w2 * v2.u) / area);
                int v = (int)((w0 * v0.v + w1 * v1.v + w2 * v2.v) / area);
                uint16_t t = texel(u, v, p->tpx, p->tpy, p->depth, p->clut_x, p->clut_y);
                if (t == 0) continue;
                semi = semi && (t & 0x8000);
                c = p->raw ? t : modulate(t, r, gg, b);
            } else {
                c = rgb15(r, gg, b);
            }
            plot(x, y, c, semi, p->semi_mode);
        }
    }
}

typedef struct {
    Vtx v0, v1, v2;
    Prim p;
    int minx, maxx, miny, maxy;
    double inv;
    int64_t d[3], bias[3];
    double dr, dg, db, du, dv;
    uint16_t flat;
    int persp;                /* u, v are interpolated multiplied by q */
    double pu[3], pv[3], dq;
} HiJob;

static void hi_rows(const HiJob *j, int first, int step);

/* Worker pool for large hi-res triangles. A triangle's rows are cut into chunks
 * that the calling thread and any awake workers claim one at a time; the call
 * returns when every chunk is drawn. Chunks are disjoint rows, so the result is
 * the same as one thread. The calling thread never waits for a sleeping worker:
 * one that wakes late finds nothing left to claim.
 * claim = (job generation << 16) | next chunk; a claim only succeeds for the
 * job it was read for, so a late worker cannot touch the next job's rows. */
#define CHUNK_ROWS 4
static int n_workers;
static SDL_AtomicInt job_gen, claim, chunks_done, sleeping[16];
static SDL_Semaphore *wake[16];
static HiJob cur_job;
static int cur_chunks;

/* Draw chunks of the current job until none are left; returns how many this thread drew. */
static int hi_claim_rows(int gen) {
    int done = 0;
    for (;;) {
        int v = SDL_GetAtomicInt(&claim);
        if ((v >> 16) != (gen & 0x7FFF)) break;
        int c = v & 0xFFFF;
        if (c >= cur_chunks) break;
        if (!SDL_CompareAndSwapAtomicInt(&claim, v, v + 1)) continue;
        int y0 = c * CHUNK_ROWS;
        for (int r = 0; r < CHUNK_ROWS; r++) {
            int y = y0 + r;
            if (cur_job.miny + y > cur_job.maxy) break;
            hi_rows(&cur_job, y, 1 << 30);  /* one row */
        }
        SDL_AddAtomicInt(&chunks_done, 1);
        done++;
    }
    return done;
}

static int SDLCALL hi_worker(void *arg) {
    int id = (int)(intptr_t)arg, seen = 0;
    for (;;) {
        int spins = 0;
        while (SDL_GetAtomicInt(&job_gen) == seen) {
            if (++spins < 50000) { SDL_CPUPauseInstruction(); continue; }
            SDL_SetAtomicInt(&sleeping[id], 1);
            if (SDL_GetAtomicInt(&job_gen) == seen) SDL_WaitSemaphore(wake[id]);
            SDL_SetAtomicInt(&sleeping[id], 0);
            spins = 0;
        }
        seen = SDL_GetAtomicInt(&job_gen);
        hi_claim_rows(seen);
    }
    return 0;
}

static void hi_parallel(const HiJob *j) {
    int gen = (SDL_GetAtomicInt(&job_gen) + 1) & 0x7FFF;
    cur_job = *j;
    cur_chunks = (j->maxy - j->miny + 1 + CHUNK_ROWS - 1) / CHUNK_ROWS;
    SDL_SetAtomicInt(&chunks_done, 0);
    SDL_SetAtomicInt(&claim, gen << 16);
    SDL_SetAtomicInt(&job_gen, gen);
    for (int i = 0; i < n_workers; i++)
        if (SDL_GetAtomicInt(&sleeping[i])) SDL_SignalSemaphore(wake[i]);
    hi_claim_rows(gen);
    while (SDL_GetAtomicInt(&chunks_done) < cur_chunks) SDL_CPUPauseInstruction();
}

static void hi_start_workers(void) {
    if (n_workers) return;
    /* At most 4: more gave occasional slow frames in a window on a hybrid CPU
     * (i5-12600K), where the thread a frame waits for can be on a slow core.
     * The calling (game) thread runs at high priority for the same reason. */
    int n = SDL_GetNumLogicalCPUCores() - 2;
    if (n > 4) n = 4;
    if (getenv("AC_WORKERS")) n = atoi(getenv("AC_WORKERS"));   /* test aid */
    if (n > 16) n = 16;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    for (int i = 0; i < n; i++) {
        wake[i] = SDL_CreateSemaphore(0);
        if (!SDL_CreateThread(hi_worker, "gpu-hires", (void *)(intptr_t)i)) break;
        n_workers = i + 1;
    }
}

/* The same triangle at S x resolution: identical coverage rules and attribute
 * maths on vertices scaled by S, so at S = 1 it would give the native result. */
static void hi_triangle(Vtx v0, Vtx v1, Vtx v2, const Prim *p) {
    int nminx = v0.x, nmaxx = v0.x, nminy = v0.y, nmaxy = v0.y;
    if (v1.x < nminx) nminx = v1.x; if (v1.x > nmaxx) nmaxx = v1.x;
    if (v2.x < nminx) nminx = v2.x; if (v2.x > nmaxx) nmaxx = v2.x;
    if (v1.y < nminy) nminy = v1.y; if (v1.y > nmaxy) nmaxy = v1.y;
    if (v2.y < nminy) nminy = v2.y; if (v2.y > nmaxy) nmaxy = v2.y;
    if (nmaxx - nminx >= 1024 || nmaxy - nminy >= 512) return;
    v0.x = v0.hx; v0.y = v0.hy; v1.x = v1.hx; v1.y = v1.hy; v2.x = v2.hx; v2.y = v2.hy;
    int64_t area = edge(&v0, &v1, v2.x, v2.y);
    if (area == 0) return;
    if (area < 0) { Vtx t = v1; v1 = v2; v2 = t; area = -area; }
    int minx = v0.x, maxx = v0.x, miny = v0.y, maxy = v0.y;
    if (v1.x < minx) minx = v1.x; if (v1.x > maxx) maxx = v1.x;
    if (v2.x < minx) minx = v2.x; if (v2.x > maxx) maxx = v2.x;
    if (v1.y < miny) miny = v1.y; if (v1.y > maxy) maxy = v1.y;
    if (v2.y < miny) miny = v2.y; if (v2.y > maxy) maxy = v2.y;
    if (minx < g.da_x1 * S) minx = g.da_x1 * S;
    if (miny < g.da_y1 * S) miny = g.da_y1 * S;
    if (maxx > g.da_x2 * S + S - 1) maxx = g.da_x2 * S + S - 1;
    if (maxy > g.da_y2 * S + S - 1) maxy = g.da_y2 * S + S - 1;
    if (minx > maxx || miny > maxy) return;
    double inv = 1.0 / (double)area;

    int bias0 = (v2.y < v1.y || (v2.y == v1.y && v2.x > v1.x)) ? 0 : -1;
    int bias1 = (v0.y < v2.y || (v0.y == v2.y && v0.x > v2.x)) ? 0 : -1;
    int bias2 = (v1.y < v0.y || (v1.y == v0.y && v1.x > v0.x)) ? 0 : -1;
    /* edge(a, b, x, y) steps by -(b.y - a.y) per pixel in x */
    int64_t d0 = -(int64_t)(v2.y - v1.y), d1 = -(int64_t)(v0.y - v2.y), d2 = -(int64_t)(v1.y - v0.y);
    uint16_t flat = rgb15(v0.r, v0.g, v0.b);

    /* attribute planes: value(x, y) = (w0*a0 + w1*a1 + w2*a2) / area, stepping by dA per pixel */
#define PLANE(a) ((double)d0 * v0.a + (double)d1 * v1.a + (double)d2 * v2.a) * inv
    double dr = PLANE(r), dg = PLANE(g), db = PLANE(b), du = PLANE(u), dv = PLANE(v);
#undef PLANE
    HiJob j = {v0, v1, v2, *p, minx, maxx, miny, maxy, inv, {d0, d1, d2}, {bias0, bias1, bias2}, dr, dg, db, du, dv, flat};
    if (p->textured && v0.q > 0 && v1.q > 0 && v2.q > 0) {
        const Vtx *vs[3] = {&v0, &v1, &v2};
        j.persp = 1;
        for (int k = 0; k < 3; k++) { j.pu[k] = (double)vs[k]->u * vs[k]->q; j.pv[k] = (double)vs[k]->v * vs[k]->q; }
        j.du = ((double)d0 * j.pu[0] + (double)d1 * j.pu[1] + (double)d2 * j.pu[2]) * inv;
        j.dv = ((double)d0 * j.pv[0] + (double)d1 * j.pv[1] + (double)d2 * j.pv[2]) * inv;
        j.dq = ((double)d0 * v0.q + (double)d1 * v1.q + (double)d2 * v2.q) * inv;
    }
    int rows = maxy - miny + 1;
    if (n_workers && (int64_t)rows * (maxx - minx + 1) >= 4096 && rows >= 8) hi_parallel(&j);
    else hi_rows(&j, 0, 1);
}

/* Rows first, first + step, ... of a prepared triangle. */
static void hi_rows(const HiJob *j, int first, int step) {
    Vtx v0 = j->v0, v1 = j->v1, v2 = j->v2;
    const Prim *p = &j->p;
    int minx = j->minx, maxx = j->maxx;
    int64_t d0 = j->d[0], d1 = j->d[1], d2 = j->d[2], e[3];
    const int64_t *d = j->d, *bias = j->bias;
    double inv = j->inv, dr = j->dr, dg = j->dg, db = j->db, du = j->du, dv = j->dv;
    uint16_t flat = j->flat;
    for (int y = j->miny + first; y <= j->maxy; y += step) {
        e[0] = edge(&v1, &v2, minx, y); e[1] = edge(&v2, &v0, minx, y); e[2] = edge(&v0, &v1, minx, y);
        /* the span where every edge function (+ bias) is >= 0 */
        int64_t lo = minx, hi = maxx;
        for (int k = 0; k < 3; k++) {
            int64_t w = e[k] + bias[k];
            if (d[k] > 0) { if (w < 0) { int64_t t = minx + (-w + d[k] - 1) / d[k]; if (t > lo) lo = t; } }
            else if (d[k] < 0) { if (w < 0) { hi = lo - 1; break; } int64_t t = minx + w / -d[k]; if (t < hi) hi = t; }
            else if (w < 0) { hi = lo - 1; break; }
        }
        if (lo > hi) continue;
        int64_t off = lo - minx;
        double f0 = (double)(e[0] + d0 * off) * inv, f1 = (double)(e[1] + d1 * off) * inv, f2 = (double)(e[2] + d2 * off) * inv;
        double r = f0 * v0.r + f1 * v1.r + f2 * v2.r + 1e-7, gg = f0 * v0.g + f1 * v1.g + f2 * v2.g + 1e-7;
        double b = f0 * v0.b + f1 * v1.b + f2 * v2.b + 1e-7;
        double u = f0 * v0.u + f1 * v1.u + f2 * v2.u + 1e-7, v = f0 * v0.v + f1 * v1.v + f2 * v2.v + 1e-7;
        double q = 1;
        if (j->persp) {
            u = f0 * j->pu[0] + f1 * j->pu[1] + f2 * j->pu[2]; v = f0 * j->pv[0] + f1 * j->pv[1] + f2 * j->pv[2];
            q = f0 * v0.q + f1 * v1.q + f2 * v2.q;
        }
        uint16_t *row = hpix(0, y);
        for (int x = (int)lo; x <= (int)hi; x++, q += j->dq, r += dr, gg += dg, b += db, u += du, v += dv) {
            uint16_t c;
            int semi = p->semi;
            if (p->textured) {
                int tu = j->persp ? (int)(u / q + 1e-7) : (int)u, tv = j->persp ? (int)(v / q + 1e-7) : (int)v;
                uint16_t t = texel(tu, tv, p->tpx, p->tpy, p->depth, p->clut_x, p->clut_y);
                if (t == 0) continue;
                semi = semi && (t & 0x8000);
                c = p->raw ? t : p->shaded ? modulate(t, (int)r, (int)gg, (int)b) : modulate(t, v0.r, v0.g, v0.b);
            } else {
                c = p->shaded ? rgb15((int)r, (int)gg, (int)b) : flat;
            }
            hi_put(row + x, c, semi, p->semi_mode);
        }
    }
}

/* ---- primitives ------------------------------------------------------------------ */

static inline int sx11(uint32_t v) { return ((int)(v << 21)) >> 21; } /* signed 11-bit */

static Vtx vtx_xy(uint32_t w) {
    Vtx v = {0};
    v.x = sx11(w & 0xFFFF) + g.off_x;
    v.y = sx11(w >> 16) + g.off_y;
    v.hx = v.x * S; v.hy = v.y * S;
    v.fx = (float)v.hx; v.fy = (float)v.hy;
    return v;
}

static void set_color(Vtx *v, uint32_t c) { v->r = c & 255; v->g = (c >> 8) & 255; v->b = (c >> 16) & 255; }

static void set_texpage(uint32_t w) {
    g.tp_x = (w & 15) * 64;
    g.tp_y = ((w >> 4) & 1) * 256;
    g.semi = (w >> 5) & 3;
    g.depth = (w >> 7) & 3;
    g.dither = (w >> 9) & 1;
    g.draw_display = (w >> 10) & 1;
    g.tex_disable = (w >> 11) & 1;
    g.rect_flip_x = (w >> 12) & 1;
    g.rect_flip_y = (w >> 13) & 1;
}

/* The Raven's Nest logo (shown when entering the garage) is a 3D model whose
 * second layer sits behind and below-right of the front one; the game draws it
 * opaque, so it shows as an offset copy (as on real hardware). This matches
 * exactly that semi-transparent quad: its palette, texture page and corners. */
static int is_logo_shadow(void) {
    return cmd[0] >> 24 == 0x2E && cmd[2] == 0x705460BFu && cmd[4] >> 16 == 0x0085 &&
           (cmd[4] & 0xFFFF) == 0xBFBF && (cmd[6] & 0xFFFF) == 0x6060 && (cmd[8] & 0xFFFF) == 0xBF60;
}

static GlrPrim gl_prim(int textured, int raw, int shaded, int semi, int semi_mode, int tpx, int tpy, int depth, int clut_x, int clut_y) {
    GlrPrim q = {textured != 0, raw != 0, shaded != 0, semi != 0, semi_mode, tpx, tpy, depth, clut_x, clut_y,
                 g.tw_mask_x, g.tw_mask_y, g.tw_off_x, g.tw_off_y, 0, 0};
    return q;
}

/* A triangle for the graphics card: the native one's bounding box (native
 * pixels it may have changed) and size limit, then exact positions. */
static void gl_triangle(const Vtx *a, const Vtx *b, const Vtx *c, const Prim *p) {
    int minx = a->x, maxx = a->x, miny = a->y, maxy = a->y;
    const Vtx *vs[3] = {a, b, c};
    for (int i = 1; i < 3; i++) {
        if (vs[i]->x < minx) minx = vs[i]->x; if (vs[i]->x > maxx) maxx = vs[i]->x;
        if (vs[i]->y < miny) miny = vs[i]->y; if (vs[i]->y > maxy) maxy = vs[i]->y;
    }
    if (maxx - minx >= 1024 || maxy - miny >= 512) return;
    glr_dirty(minx > g.da_x1 ? minx : g.da_x1, miny > g.da_y1 ? miny : g.da_y1, maxx < g.da_x2 ? maxx : g.da_x2, maxy < g.da_y2 ? maxy : g.da_y2);
    GlrVtx o[3];
    for (int i = 0; i < 3; i++) {
        /* whole hi-res pixels, as the CPU path: with finer positions, polygons that
         * should meet can overlap by a sliver, which additive blending shows as a seam */
        o[i].fx = (float)vs[i]->hx; o[i].fy = (float)vs[i]->hy; o[i].u = vs[i]->u; o[i].v = vs[i]->v;
        o[i].r = vs[i]->r; o[i].g = vs[i]->g; o[i].b = vs[i]->b;
        o[i].dx = vs[i]->dx; o[i].dy = vs[i]->dy; o[i].z = vs[i]->z; o[i].q = vs[i]->q; o[i].iz = vs[i]->iz;
    }
    GlrPrim q = gl_prim(p->textured, p->raw, p->shaded, p->semi, p->semi_mode, p->tpx, p->tpy, p->depth, p->clut_x, p->clut_y);
    q.seam = p->seam; q.machine = p->machine;
    glr_triangle(&o[0], &o[1], &o[2], &q);
}

/* Widescreen HUD: a packet the HUD routines wrote is narrowed by 3/4 around its
 * element's anchor (see wshud.c). Not at 1x: its 4-pixel letters would lose a
 * column and become unreadable. */
static int hud_anchor(int *anchor) {
    return S > 1 && wshud_anchor(g_pkt_addr, anchor);
}
static void hud_narrow(Vtx *v, int anchor) {
    float x = (float)anchor + (float)(v->x - g.off_x - anchor) * 0.75f + (float)g.off_x;
    v->x = (int)floorf(x + 0.5f);
    v->fx = x * (float)S;
    v->hx = (int)floorf(v->fx + 0.5f);
}

/* A marker's corner (marker.c): as far from the marker's right place as the game drew it
 * from the wrong one. At 1x the size stays (see hud_anchor). */
typedef struct { int mx, my, narrow; float x, y, dx, dy; } Marker;
static int marker_of(Marker *m) {
    if (!g_pkt_addr || !marker_at(g_pkt_addr, &m->mx, &m->my, &m->x, &m->y, &m->dx, &m->dy, &m->narrow)) return 0;
    if (S <= 1) m->narrow = 0;
    if (!use_gl) { m->x = floorf(m->x + 0.5f); m->y = floorf(m->y + 0.5f); }
    return 1;
}
static void marker_move(Vtx *v, const Marker *m) {
    float x = (float)(v->x - g.off_x - m->mx) * (m->narrow ? 0.75f : 1.0f), y = (float)(v->y - g.off_y - m->my);
    x += m->x + (float)g.off_x; y += m->y + (float)g.off_y;
    v->x = (int)floorf(x + 0.5f); v->y = (int)floorf(y + 0.5f);
    v->fx = x * (float)S; v->fy = y * (float)S;
    v->hx = (int)floorf(v->fx + 0.5f); v->hy = (int)floorf(v->fy + 0.5f);
    v->dx = m->dx * (float)S; v->dy = m->dy * (float)S;
}

/* Thin borders (w hi-res pixels) along a polygon's outer edges, in the edge's own colours
 * and texels: where a neighbour's corner lies on this edge, rounding leaves a crack of a
 * pixel or so, and the border covers it. Straight up/down or sideways, whichever is
 * nearer to the edge's normal, so the border is made of whole pixels. */
static void seam_borders(const Vtx *v, int quad, int w, const Prim *p) {
    static const int tri[3] = {0, 1, 2}, qd[4] = {0, 1, 3, 2};
    const int *ring = quad ? qd : tri, n = quad ? 4 : 3;
    int cx = 0, cy = 0;
    for (int k = 0; k < n; k++) { cx += v[k].hx; cy += v[k].hy; }
    for (int k = 0; k < n; k++) {
        Vtx e[4] = {v[ring[k]], v[ring[(k + 1) % n]]};
        int dx = e[1].hx - e[0].hx, dy = e[1].hy - e[0].hy;
        if (!dx && !dy) continue;
        /* outward: away from the middle */
        int64_t side = (int64_t)dx * (cy - (int64_t)n * e[0].hy) - (int64_t)dy * (cx - (int64_t)n * e[0].hx);
        if (!side) continue;
        int ox = 0, oy = 0;
        if (abs(dx) >= abs(dy)) oy = (side > 0) == (dx > 0) ? -w : w;
        else ox = (side > 0) == (dy > 0) ? w : -w;
        e[2] = e[0]; e[3] = e[1];
        for (int i = 2; i < 4; i++) { e[i].hx += ox; e[i].hy += oy; e[i].fx += (float)ox; e[i].fy += (float)oy; }
        if (use_gl) { gl_triangle(&e[0], &e[1], &e[2], p); gl_triangle(&e[1], &e[3], &e[2], p); }
        else { hi_triangle(e[0], e[1], e[2], p); hi_triangle(e[1], e[3], e[2], p); }
    }
}

static void polygon(void) {
    uint32_t op = cmd[0] >> 24;
    if (g_hide_logo_shadow && GI->logo_shadow && is_logo_shadow()) return;
    int quad = op & 8, shaded = op & 0x10, textured = op & 4;
    int n = quad ? 4 : 3;
    Prim p = {shaded, textured, op & 1, op & 2, g.semi, 0, 0, 0, 0, 0, 0, 0};
    int machine = 0;   /* corners of a machine, at a known depth */
    Vtx v[4];
    int exact[4] = {0}, big = 0, fits = 0;
    if (hv || use_gl) {   /* large on screen: terrain, walls (see interp_position) */
        int x0 = 1 << 20, x1 = -x0, y0 = x0, y1 = -x0;
        for (int k = 0; k < n; k++) {
            Vtx t = vtx_xy(cmd[1 + k * (1 + !!shaded + !!textured)]);
            if (t.x < x0) x0 = t.x; if (t.x > x1) x1 = t.x;
            if (t.y < y0) y0 = t.y; if (t.y > y1) y1 = t.y;
        }
        big = x1 - x0 >= 24 || y1 - y0 >= 24;
        fits = x1 - x0 < 1024 && y1 - y0 < 512;   /* not skipped by the GPU */
    }
    int32_t pos[4][2];   /* exact positions (16.16, before the drawing offset) */
    int i = 0;
    uint32_t color = cmd[i++] & 0xFFFFFF;
    for (int k = 0; k < n; k++) {
        if (k > 0 && shaded) color = cmd[i++] & 0xFFFFFF;
        v[k] = vtx_xy(cmd[i]);
        if (hv || use_gl) {
            int32_t px, py;   /* 16.16, before the drawing offset */
            if (interp_position(cmd[i], cmd_tag[i], big, &px, &py)) {
                exact[k] = 1; pos[k][0] = px; pos[k][1] = py;
                int32_t unit = interp_unit(cmd_tag[i]);
                if (g_perspective) v[k].q = (float)unit;
                v[k].iz = (float)unit;
                if (unit > 0 && interp_machine(cmd_tag[i])) machine++;
                v[k].hx = (int)(((int64_t)px * S + 0x8000) >> 16) + g.off_x * S;
                v[k].hy = (int)(((int64_t)py * S + 0x8000) >> 16) + g.off_y * S;
                v[k].fx = (float)((double)px * S / 65536.0) + (float)(g.off_x * S);
                v[k].fy = (float)((double)py * S / 65536.0) + (float)(g.off_y * S);
            } else if (g_interp_on && interp_exact(cmd[i], cmd_tag[i], &px, &py)) {   /* sub-pixel off */
                exact[k] = 1;
                pos[k][0] = (v[k].x - g.off_x) * 65536; pos[k][1] = (v[k].y - g.off_y) * 65536;
            }
        }
        i++;
        set_color(&v[k], color);
        if (textured) {
            uint32_t uv = cmd[i++];
            v[k].u = uv & 255; v[k].v = (uv >> 8) & 255;
            if (k == 0) { p.clut_x = ((uv >> 16) & 63) * 16; p.clut_y = (uv >> 22) & 511; }
            if (k == 1) set_texpage(uv >> 16);
        }
    }
    if (textured) { p.tpx = g.tp_x; p.tpy = g.tp_y; p.depth = g.depth; p.semi_mode = g.semi; }
    /* Correct perspective when every corner's depth is known. The PS1 stretches textures
     * flat over each triangle, so straight lines in them bend where triangles meet. */
    float qmax = 0;
    for (int k = 0; k < n; k++) { if (v[k].q <= 0) { qmax = 0; break; } if (v[k].q > qmax) qmax = v[k].q; }
    for (int k = 0; k < n; k++) v[k].q = qmax > 0 ? v[k].q / qmax : 0;
    p.machine = g_model_depth && machine == n;
    int anchor, tint = 0;
    Marker mk;
    if (marker_of(&mk))
        for (int k = 0; k < n; k++) marker_move(&v[k], &mk);
    else if (hud_anchor(&anchor))
        for (int k = 0; k < n; k++) hud_narrow(&v[k], anchor);
    else if (g_interp_on && use_gl) {
        /* where each vertex was in the previous picture (vertices without a known
         * one move with the polygon's others) */
        /* The offset belongs to the position: decided the first time a vertex is drawn
         * there in this picture and reused by every polygon sharing it, so
         * neighbouring polygons keep meeting (no cracks). */
        int known = 0, got[4] = {0}, fixed = 0;
        float sx = 0, sy = 0, sz = 0;
        /* fixed scenery moves with the camera */
        for (int k = 0; k < n; k++)
            if (exact[k] && (v[k].z = interp_depth(cmd_tag[1 + k * (1 + !!shaded + !!textured)], pos[k][0], pos[k][1])) > 0) { fixed++; sz += 1 / v[k].z; }
        if (fixed >= n - 1) {   /* a corner the game made itself: as deep as the others */
            for (int k = 0; k < n; k++) if (v[k].z <= 0) v[k].z = (float)fixed / sz;
            known = n;
        } else for (int k = 0; k < n; k++) v[k].z = 0;
        for (int k = 0; k < n; k++) {
            if (!exact[k] || v[k].z > 0) continue;
            int c = 1 + k * (1 + !!shaded + !!textured);
            float kx, ky;
            int known_pos = interp_known(pos[k][0], pos[k][1], &kx, &ky);
            got[k] = interp_vertex(cmd[c], cmd_tag[c], S, &v[k].dx, &v[k].dy);
            /* not if it clearly moves another way: two objects that only meet on screen */
            if (known_pos && (!got[k] || fabsf(kx - v[k].dx) + fabsf(ky - v[k].dy) <= 2.0f * S)) {
                v[k].dx = kx; v[k].dy = ky; got[k] = 1;
            } else if (got[k] && !known_pos)
                interp_known_set(pos[k][0], pos[k][1], v[k].dx, v[k].dy);
            if (got[k]) { known++; sx += v[k].dx; sy += v[k].dy; }
        }
        if (v[0].z > 0) {
        } else if (known < n - 1) {
            /* 2D, or new in this picture: stays */
            for (int k = 0; k < n; k++) v[k].dx = v[k].dy = 0;
            known = 0;
        } else
            for (int k = 0; k < n; k++)
                if (!got[k]) {   /* moves with the polygon's other vertices */
                    v[k].dx = sx / known; v[k].dy = sy / known;
                    if (exact[k]) interp_known_set(pos[k][0], pos[k][1], v[k].dx, v[k].dy);
                }
        static int dbg = -1;   /* AC_INTERP_DEBUG=1: polygons with no known vertex in magenta */
        if (dbg < 0) dbg = getenv("AC_INTERP_DEBUG") != NULL;
        if (dbg && !known) tint = 1;
    }
    if (textured && !shaded && p.raw) { /* raw texture ignores colour */ }
    if (textured && !p.raw && !shaded) { for (int k = 1; k < n; k++) set_color(&v[k], cmd[0] & 0xFFFFFF); }
    if (tint) { for (int k = 0; k < n; k++) { v[k].r = 255; v[k].g = 0; v[k].b = 255; } p.raw = 0; p.textured = 0; }
    in_tri = 1;
    triangle(v[0], v[1], v[2], &p);
    if (quad) triangle(v[1], v[2], v[3], &p);
    in_tri = 0;
    /* borders: terrain and walls, solid or see-through (averaging, like water). Not on
     * machines (their corners are marked by the nocull hooks) or outside missions (the
     * garage and shop previews): their faces sit on tight texture atlases, and a border
     * painted over the next face showed the texels beside it as dark lines. */
    static int seam = -1;   /* AC_SEAM=0: none, to compare */
    if (seam < 0) { const char *e = getenv("AC_SEAM"); seam = e ? atoi(e) : 1; }
    int border = (hv || use_gl) && seam && g_subpixel && big && fits && !tint && !hud_anchor(&anchor) &&
                 !machine && aim_in_mission();
    for (int k = 0; k < n; k++) border = border && exact[k];
    /* Glowing (adding) layers only on scenery: not explosions and shots, which overlap. */
    int scenery = 0;
    if (border && p.semi && p.semi_mode != 0 && p.semi_mode != 2 && use_gl)
        for (int k = 0; k < n; k++) scenery += interp_depth(cmd_tag[1 + k * (1 + !!shaded + !!textured)], pos[k][0], pos[k][1]) > 0;
    if (border && (!p.semi || (use_gl && (p.semi_mode == 0 || scenery == n)))) {
        p.seam = p.semi ? GLR_BORDER : 0;
        /* The game's own misfits are up to a native pixel wide. Solid: as little as closes
         * nearly all, since it also widens outlines; see-through ones only fill gaps. */
        seam_borders(v, quad, scenery ? (S + 1) / 2 : p.semi ? (S * 5 + 7) / 8 : (S + 2) / 4 > 1 ? (S + 2) / 4 : 1, &p);
        p.seam = p.semi ? GLR_BODY : 0;
    }
    if (hv) {
        hi_triangle(v[0], v[1], v[2], &p);
        if (quad) hi_triangle(v[1], v[2], v[3], &p);
    }
    if (use_gl) {
        gl_triangle(&v[0], &v[1], &v[2], &p);
        if (quad) gl_triangle(&v[1], &v[2], &v[3], &p);
    }
}

static void line(Vtx a, Vtx b, int shaded, int semi) {
    int anchor;
    Marker mk;
    int marker = marker_of(&mk);
    if (marker) {
        /* drawn in native pixels: whole ones from the marker's centre, so that its shape
         * doesn't change as it moves, and the rest as a shift */
        float nx = floorf(mk.x), ny = floorf(mk.y), k = mk.narrow ? 0.75f : 1.0f;
        a.x = (int)(nx + floorf((float)(a.x - g.off_x - mk.mx) * k + 0.5f)) + g.off_x;
        b.x = (int)(nx + floorf((float)(b.x - g.off_x - mk.mx) * k + 0.5f)) + g.off_x;
        a.y += (int)ny - mk.my; b.y += (int)ny - mk.my;
        if (use_gl) glr_shift(floorf((mk.x - nx) * (float)S + 0.5f), floorf((mk.y - ny) * (float)S + 0.5f), mk.dx * (float)S, mk.dy * (float)S);
    } else if (hud_anchor(&anchor)) { hud_narrow(&a, anchor); hud_narrow(&b, anchor); }   /* the radar's square and blips */
    int dx = b.x - a.x, dy = b.y - a.y;
    int steps = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    if (abs(dx) >= 1024 || abs(dy) >= 512) return;
    for (int i = 0; i <= steps; i++) {
        int x = steps ? a.x + dx * i / steps : a.x;
        int y = steps ? a.y + dy * i / steps : a.y;
        int r = a.r, gg = a.g, bb = a.b;
        if (shaded && steps) { r += (b.r - a.r) * i / steps; gg += (b.g - a.g) * i / steps; bb += (b.b - a.b) * i / steps; }
        plot(x, y, rgb15(r, gg, bb), semi, g.semi);
    }
    if (marker && use_gl) glr_shift(0, 0, 0, 0);
}

static void rect(void) {
    uint32_t op = cmd[0] >> 24;
    int textured = op & 4, raw = op & 1, semi = op & 2;
    int size = (op >> 3) & 3;
    int i = 1;
    Vtx v = vtx_xy(cmd[i++]);
    set_color(&v, cmd[0]);
    int u0 = 0, v0 = 0, clut_x = 0, clut_y = 0;
    if (textured) {
        uint32_t uv = cmd[i++];
        u0 = uv & 255; v0 = (uv >> 8) & 255;
        clut_x = ((uv >> 16) & 63) * 16; clut_y = (uv >> 22) & 511;
    }
    int w, h;
    if (size == 0) { w = cmd[i] & 0x3FF; h = (cmd[i] >> 16) & 0x1FF; }
    else if (size == 1) w = h = 1;
    else if (size == 2) w = h = 8;
    else w = h = 16;
    if (use_gl) {
        glr_dirty(v.x, v.y, v.x + w - 1, v.y + h - 1);
        GlrPrim q = gl_prim(textured, raw, 0, semi, g.semi, g.tp_x, g.tp_y, g.depth, clut_x, clut_y);
        /* the menus' background, 5 x 4 tiles: in widescreen a column more on each side */
        int menu = op == 0x64 && w == 64 && h == 64 && cmd[2] == 0x3857C000u && g.tp_x == 448 && g.tp_y == 0 && glr_wide_begin();
        glr_rect(v.x, v.y, w, h, u0, v0, v.r, v.g, v.b, semi, &q, g.rect_flip_x, g.rect_flip_y);
        if (menu && (v.x == 0 || v.x == 256)) glr_rect(v.x ? 320 : -64, v.y, w, h, u0, v0, v.r, v.g, v.b, semi, &q, g.rect_flip_x, g.rect_flip_y);
        in_tri = 1;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint16_t c;
            int s = semi;
            if (textured) {
                int tu = g.rect_flip_x ? u0 - x : u0 + x;
                int tv = g.rect_flip_y ? v0 - y : v0 + y;
                uint16_t t = texel(tu, tv, g.tp_x, g.tp_y, g.depth, clut_x, clut_y);
                if (t == 0) continue;
                s = s && (t & 0x8000);
                c = raw ? t : modulate(t, v.r, v.g, v.b);
            } else {
                c = rgb15(v.r, v.g, v.b);
            }
            plot(v.x + x, v.y + y, c, s, g.semi);
        }
    }
    in_tri = 0;
}

static void fill(void) {
    uint16_t c = rgb15(cmd[0] & 255, (cmd[0] >> 8) & 255, (cmd[0] >> 16) & 255);
    int x0 = cmd[1] & 0x3F0, y0 = (cmd[1] >> 16) & 0x1FF;
    int w = ((cmd[2] & 0x3FF) + 15) & ~15, h = (cmd[2] >> 16) & 0x1FF;
    static int gaps = -1;   /* AC_GAPS=1: missions start from magenta, so gaps between polygons show */
    if (gaps < 0) gaps = getenv("AC_GAPS") != NULL;
    if (gaps && aim_in_mission() && w >= 320 && h >= 200) c = 0x7C1F;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) *pix(x0 + x, y0 + y) = c;
    if (use_gl) { glr_dirty(x0, y0, x0 + w - 1, y0 + h - 1); glr_fill(x0, y0, w, h, c); 
        if (g_map == 2) glr_wide_begin();   /* the area map, like a menu */
    }
    if (hv)
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int nx = (x0 + x) & 1023, ny = (y0 + y) & 511;
                for (int j = 0; j < S; j++) {
                    uint16_t *q = hpix(nx * S, ny * S + j);
                    for (int i = 0; i < S; i++) q[i] = c;
                }
            }
}

static void copy_vram(void) {
    int sx = cmd[1] & 1023, sy = (cmd[1] >> 16) & 511, dx = cmd[2] & 1023, dy = (cmd[2] >> 16) & 511;
    int w = ((cmd[3] - 1) & 1023) + 1, h = (((cmd[3] >> 16) - 1) & 511) + 1;
    static uint16_t line_buf[1024];
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) line_buf[x] = *pix(sx + x, sy + y);
        for (int x = 0; x < w; x++) {
            uint16_t *p = pix(dx + x, dy + y);
            if (g.mask_check && (*p & 0x8000)) continue;
            *p = line_buf[x] | (g.mask_set ? 0x8000 : 0);
        }
    }
    if (use_gl) { glr_dirty(dx, dy, dx + w - 1, dy + h - 1); glr_copy(sx, sy, dx, dy, w, h); }
    if (hv) {
        /* one native row (S hi-res rows) at a time through a buffer, as above */
        static uint16_t *buf;
        static int buf_n;
        if (buf_n < 1024 * S * S) { free(buf); buf_n = 1024 * S * S; buf = malloc((size_t)buf_n * 2); }
        for (int y = 0; y < h; y++) {
            int ny = (sy + y) & 511, my = (dy + y) & 511;
            for (int j = 0; j < S; j++)
                for (int x = 0; x < w; x++)
                    memcpy(buf + ((size_t)j * w + x) * S, hpix(((sx + x) & 1023) * S, ny * S + j), (size_t)S * 2);
            for (int j = 0; j < S; j++)
                for (int x = 0; x < w; x++) {
                    uint16_t *d = hpix(((dx + x) & 1023) * S, my * S + j), *src = buf + ((size_t)j * w + x) * S;
                    for (int i = 0; i < S; i++) {
                        if (g.mask_check && (d[i] & 0x8000)) continue;
                        d[i] = src[i] | (g.mask_set ? 0x8000 : 0);
                    }
                }
        }
    }
}

/* number of words a GP0 command needs (0 = variable, handled separately) */
static int cmd_words(uint32_t w) {
    uint32_t op = w >> 24;
    if (op >= 0x20 && op < 0x40) {
        int n = (op & 8) ? 4 : 3;
        return 1 + n * (1 + ((op & 4) ? 1 : 0)) + ((op & 0x10) ? n - 1 : 0);
    }
    if (op >= 0x40 && op < 0x60) {
        if (op & 8) return 0; /* polyline */
        return (op & 0x10) ? 4 : 3;
    }
    if (op >= 0x60 && op < 0x80) return 2 + ((op & 4) ? 1 : 0) + (((op >> 3) & 3) == 0 ? 1 : 0);
    if (op == 0x02) return 3;
    if (op >= 0x80 && op < 0xA0) return 4;
    if (op >= 0xA0 && op < 0xE0) return 3;
    return 1;
}

/* Debug aid: AC_GPULOG=N logs every GP0 command of video frame N to stderr and
 * saves VRAM to build/vram.bin at its end. */
uint32_t g_pkt_addr;   /* the linked-list packet being sent (0: none) */
static int tl_frame, tl_at = -2, tl_n = 1;   /* AC_GPULOG=FRAME[:COUNT] */
unsigned g_gpu_cmds;   /* GP0 commands that draw, so far (host.c: did the game draw this frame?) */

static void exec(void) {
    uint32_t op = cmd[0] >> 24;
    /* Pictures sent beside the screens (x < 320) are textures, and those of one line palettes:
     * after an Arena fight the game loads some for seconds while the last picture stays up. */
    if (op == 0x02 || (op >= 0x20 && op < 0xA0) ||
        (op >= 0xA0 && op < 0xC0 && (cmd[1] & 1023) < 320 && cmd[2] >> 16 != 1)) g_gpu_cmds++;
    if (tl_at == -2) { const char *e = getenv("AC_GPULOG"); tl_at = e ? atoi(e) : -1; const char *c = e ? strchr(e, ':') : NULL; if (c) tl_n = atoi(c + 1); }
    if (tl_frame >= tl_at && tl_frame < tl_at + tl_n) { fprintf(stderr, "[gp0] f%d @%06X tp", tl_frame, g_pkt_addr); fprintf(stderr, "=%d,%d d=%d s=%d tw=%d,%d,%d,%d da=%d,%d-%d,%d off=%d,%d |", g.tp_x, g.tp_y, g.depth, g.semi, g.tw_mask_x, g.tw_mask_y, g.tw_off_x, g.tw_off_y, g.da_x1, g.da_y1, g.da_x2, g.da_y2, g.off_x, g.off_y); for (int k = 0; k < cmd_len; k++) fprintf(stderr, " %08X", cmd[k]); fprintf(stderr, "\n"); }
    if (op >= 0x20 && op < 0x40) { polygon(); return; }
    if (op >= 0x40 && op < 0x60) {
        Vtx a = vtx_xy(cmd[1]), b;
        set_color(&a, cmd[0]);
        if (op & 0x10) { b = vtx_xy(cmd[3]); set_color(&b, cmd[2]); }
        else { b = vtx_xy(cmd[2]); set_color(&b, cmd[0]); }
        line(a, b, op & 0x10, op & 2);
        return;
    }
    if (op >= 0x60 && op < 0x80) { rect(); return; }
    if (op >= 0x80 && op < 0xA0) { copy_vram(); return; }
    if (op >= 0xA0 && op < 0xC0) {
        xfer_in.x = cmd[1] & 1023; xfer_in.y = (cmd[1] >> 16) & 511;
        xfer_in.w = ((cmd[2] - 1) & 1023) + 1; xfer_in.h = (((cmd[2] >> 16) - 1) & 511) + 1;
        xfer_in.cx = xfer_in.cy = 0; xfer_in.active = 1;
        return;
    }
    if (op >= 0xC0 && op < 0xE0) {
        xfer_out.x = cmd[1] & 1023; xfer_out.y = (cmd[1] >> 16) & 511;
        xfer_out.w = ((cmd[2] - 1) & 1023) + 1; xfer_out.h = (((cmd[2] >> 16) - 1) & 511) + 1;
        xfer_out.cx = xfer_out.cy = 0; xfer_out.active = 1;
        return;
    }
    switch (op) {
    case 0x02: fill(); break;
    case 0x1F: g.irq = 1; irq_raise(IRQ_GPU); break;
    case 0xE1: set_texpage(cmd[0]); break;
    case 0xE2:
        g.tw_mask_x = cmd[0] & 31; g.tw_mask_y = (cmd[0] >> 5) & 31;
        g.tw_off_x = (cmd[0] >> 10) & 31; g.tw_off_y = (cmd[0] >> 15) & 31;
        break;
    case 0xE3: g.da_x1 = cmd[0] & 1023; g.da_y1 = (cmd[0] >> 10) & 511; g_draw_area[0] = g.da_x1; g_draw_area[1] = g.da_y1; join_draw_area(g.da_y1); if (use_gl) interp_draw_area(g.da_y1); break;
    case 0xE4: g.da_x2 = cmd[0] & 1023; g.da_y2 = (cmd[0] >> 10) & 511; g_draw_area[2] = g.da_x2; g_draw_area[3] = g.da_y2; break;
    case 0xE5: g.off_x = sx11(cmd[0]); g.off_y = sx11(cmd[0] >> 11); break;
    case 0xE6: g.mask_set = cmd[0] & 1; g.mask_check = (cmd[0] >> 1) & 1; break;
    default: break; /* 0x00/0x01/unknown: no-op */
    }
}

/* Palettes the game sends into the screen itself: in Reclaim Oil Facility it turns 13 colours
 * at 1, 507, near the bottom of every other picture: a short black line, which a TV's frame
 * hid. The hi-res copy, only looked at, goes without them. */
static int stray_palette(void) {
    return xfer_in.h == 1 && xfer_in.x + xfer_in.w <= 320 && aim_in_mission();
}

static void xfer_pixel(uint16_t p) {
    if (hv && !stray_palette()) {
        int nx = (xfer_in.x + xfer_in.cx) & 1023, ny = (xfer_in.y + xfer_in.cy) & 511;
        for (int j = 0; j < S; j++) {
            uint16_t *q = hpix(nx * S, ny * S + j);
            for (int i = 0; i < S; i++) hi_put(q + i, p, 0, 0);
        }
    }
    uint16_t *d = pix(xfer_in.x + xfer_in.cx, xfer_in.y + xfer_in.cy);
    if (!(g.mask_check && (*d & 0x8000))) *d = p | (g.mask_set ? 0x8000 : 0);
    if (++xfer_in.cx == xfer_in.w) {
        xfer_in.cx = 0;
        if (++xfer_in.cy == xfer_in.h) {
            xfer_in.active = 0;
            if (use_gl) { glr_dirty(xfer_in.x, xfer_in.y, xfer_in.x + xfer_in.w - 1, xfer_in.y + xfer_in.h - 1); if (!stray_palette()) glr_upload(xfer_in.x, xfer_in.y, xfer_in.w, xfer_in.h); }
        }
    }
}

void gpu_gp0(uint32_t w) {
    if (xfer_in.active) {
        xfer_pixel((uint16_t)w);
        if (xfer_in.active) xfer_pixel((uint16_t)(w >> 16));
        return;
    }
    if (polyline) {
        /* Layout: cmd[0] = command + colour of vertex 0, cmd[1] = xy0, then per
         * vertex [colour if shaded] xy. After each segment only the last vertex
         * is kept, as vertex 0. A 0x5xxx5xxx word ends the line. */
        int shaded = (cmd[0] >> 24) & 0x10;
        if ((w & 0xF000F000u) == 0x50005000u && cmd_len >= 2) { polyline = 0; cmd_len = 0; return; }
        cmd[cmd_len++] = w;
        if (cmd_len == (shaded ? 4 : 3)) {
            if (tl_frame >= tl_at && tl_frame < tl_at + tl_n) { fprintf(stderr, "[gp0] f%d polyline @%06X |", tl_frame, g_pkt_addr); for (int k = 0; k < cmd_len; k++) fprintf(stderr, " %08X", cmd[k]); fprintf(stderr, "\n"); }
            Vtx a = vtx_xy(cmd[1]), b = vtx_xy(cmd[cmd_len - 1]);
            uint32_t cb = shaded ? cmd[2] : cmd[0];
            set_color(&a, cmd[0]);
            set_color(&b, cb);
            line(a, b, shaded, (cmd[0] >> 24) & 2);
            cmd[0] = (cmd[0] & 0xFF000000u) | (cb & 0xFFFFFF);
            cmd[1] = cmd[cmd_len - 1];
            cmd_len = 2;
        }
        return;
    }
    if (cmd_len == 0) {
        cmd_need = cmd_words(w);
        if (cmd_need == 0) { /* polyline */
            polyline = 1;
            cmd[cmd_len++] = w;
            return;
        }
    }
    cmd_tag[cmd_len] = g_gp0_tag;
    cmd[cmd_len++] = w;
    if (cmd_len >= cmd_need) { exec(); cmd_len = 0; }
}

uint32_t gpu_gpuread(void) {
    if (!xfer_out.active) return 0;
    uint32_t out = 0;
    for (int k = 0; k < 2 && xfer_out.active; k++) {
        out |= (uint32_t)*pix(xfer_out.x + xfer_out.cx, xfer_out.y + xfer_out.cy) << (16 * k);
        if (++xfer_out.cx == xfer_out.w) { xfer_out.cx = 0; if (++xfer_out.cy == xfer_out.h) xfer_out.active = 0; }
    }
    return out;
}

/* The picture a TV shows: the standard window is lines 23h-123h (PAL, 256 lines) or
 * 10h-100h (NTSC, 240), video clocks 260h-C60h. The display ranges (GP1 06h/07h) place
 * the VRAM image in that window; lines and columns outside the ranges are black. */
#define VIS_LINE0 (GI->pal ? 0x23 : 0x10)
#define VIS_LINES (GI->pal ? 256 : 240)
#define VIS_CLK0 0x260

static void gp1(uint32_t w) {
    if (((w >> 24) & 0x3F) >= 3) TRACE("[gpu] GP1 %08X\n", w);
    uint32_t op = (w >> 24) & 0x3F;
    switch (op) {
    case 0x00:
        memset(&g, 0, sizeof g);
        g.disp_enabled = 0; g.pal = GI->pal; g.da_x2 = 1023; g.da_y2 = 511;
        g.h1 = 0x260; g.h2 = 0xC60; g.v1 = VIS_LINE0; g.v2 = VIS_LINE0 + VIS_LINES;   /* the console's defaults */
        g_draw_area[0] = g_draw_area[1] = 0; g_draw_area[2] = 1023; g_draw_area[3] = 511;
        cmd_len = 0; polyline = 0; xfer_in.active = xfer_out.active = 0;
        break;
    case 0x01: cmd_len = 0; polyline = 0; xfer_in.active = 0; break;
    case 0x02: g.irq = 0; break;
    case 0x03: g.disp_enabled = !(w & 1); break;
    case 0x04: g.dma_dir = w & 3; break;
    case 0x05: g.disp_x = w & 0x3FE; g.disp_y = (w >> 10) & 0x1FF; break;
    case 0x06: g.h1 = w & 0xFFF; g.h2 = (w >> 12) & 0xFFF; break;
    case 0x07: g.v1 = w & 0x3FF; g.v2 = (w >> 10) & 0x3FF; break;
    case 0x08:
        g.hres = (w & 3) | (((w >> 6) & 1) << 2);
        g.vres = (w >> 2) & 1; g.pal = (w >> 3) & 1; g.rgb24 = (w >> 4) & 1; g.interlace = (w >> 5) & 1;
        break;
    default: break;
    }
}

uint32_t gpu_read(uint32_t addr) {
    if (!(addr & 4)) return gpu_gpuread();
    uint32_t s = 0;
    s |= (uint32_t)(g.tp_x / 64) | ((uint32_t)(g.tp_y / 256) << 4) | ((uint32_t)g.semi << 5) | ((uint32_t)g.depth << 7);
    s |= ((uint32_t)g.dither << 9) | ((uint32_t)g.draw_display << 10) | ((uint32_t)g.mask_set << 11) | ((uint32_t)g.mask_check << 12);
    s |= (uint32_t)(g.field & 1) << 13;
    s |= ((uint32_t)g.tex_disable << 15);
    s |= ((uint32_t)(g.hres >> 2) << 16) | ((uint32_t)(g.hres & 3) << 17) | ((uint32_t)g.vres << 19) | ((uint32_t)g.pal << 20);
    s |= ((uint32_t)g.rgb24 << 21) | ((uint32_t)g.interlace << 22) | ((uint32_t)!g.disp_enabled << 23) | ((uint32_t)g.irq << 24);
    s |= 1u << 26 | 1u << 27 | 1u << 28; /* always ready */
    s |= (uint32_t)g.dma_dir << 29;
    if (g.dma_dir == 1 || g.dma_dir == 2 || g.dma_dir == 3) s |= 1u << 25;
    /* odd/even line: toggles with the scanline position */
    uint64_t line = (sys_now() / CYCLES_PER_LINE) % g_video_lines;
    s |= (uint32_t)(g.interlace ? (g.field & 1) : (line & 1)) << 31;
    return s;
}

void gpu_write(uint32_t addr, uint32_t v) {
    if (addr & 4) gp1(v); else gpu_gp0(v);
}

int gpu_field(void) { return g.field; }

/* ---- display ------------------------------------------------------------------------ */

void host_present(const uint16_t *base, int stride, const int *rows, int x, int x_skip, int x_count,
                  int w, int h, int rgb24, int enabled);

void gpu_vblank(void) {
    gte_precise_frame();
    if (tl_frame == tl_at) { FILE *f = fopen("build/vram.bin", "wb"); if (f) { fwrite(vram, 1, sizeof vram, f); fclose(f); } }
    tl_frame++;
    wshud_vblank();
    marker_vblank();
    g.field ^= 1;
    static const int widths[8] = {256, 320, 512, 640, 368, 384, 368, 384};
    static const int dividers[8] = {10, 8, 5, 4, 7, 7, 7, 7};
    int w = widths[g.hres & 7], div = dividers[g.hres & 7];
    int inter = g.vres && g.interlace, h = inter ? VIS_LINES * 2 : VIS_LINES;
    static int rows[512];
    for (int j = 0; j < h; j++) {
        int line = VIS_LINE0 + (inter ? j / 2 : j);
        if (line < g.v1 || line >= g.v2) { rows[j] = -1; continue; }
        int k = line - g.v1;
        rows[j] = inter ? g.disp_y + k * 2 + (j & 1) : g.disp_y + k;
    }
    int x = g.disp_x, skip = 0;
    int h1 = g.h1, h2 = g.h2;
    if (h2 <= h1) { h1 = VIS_CLK0; h2 = VIS_CLK0 + w * div; }
    if (h1 >= VIS_CLK0) skip = (h1 - VIS_CLK0) / div;
    else x += (VIS_CLK0 - h1) / div;
    int count = (h2 - (h1 > VIS_CLK0 ? h1 : VIS_CLK0)) / div;
    if (count > w - skip) count = w - skip;
    if (count < 0) count = 0;
    for (int j = 0; j < h; j++) if (rows[j] >= 0) rows[j] &= 511;
    g_gl_frame = 0;
    if (use_gl && !g.rgb24) {
        /* the shown lines are consecutive VRAM rows (also interlaced: both fields) */
        int j0 = 0, n = 0;
        while (j0 < h && rows[j0] < 0) j0++;
        while (j0 + n < h && rows[j0 + n] >= 0 && rows[j0 + n] == rows[j0] + n) n++;
        int cx = x & 1023, cn = count;
        if (cx + cn > 1024) cn = 1024 - cx;
        if (g.disp_enabled) glr_frame_vram(cx, n ? rows[j0] : 0, cn, n, skip, j0, w, h);
        else glr_frame_vram(0, 0, 0, 0, 0, 0, w, h);
        interp_vblank(S > 1 && g.disp_enabled && n > 0, n ? rows[j0] : -1);
        g_gl_frame = 1;
    }
    if (!hv || g.rgb24) {
        host_present(&vram[0][0], 1024, rows, x, skip, count, w, h, g.rgb24, g.disp_enabled);
        return;
    }
    static int *hrows;
    static int hrows_n;
    if (hrows_n < h * S) { free(hrows); hrows_n = h * S; hrows = malloc(sizeof(int) * (size_t)hrows_n); }
    for (int j = 0; j < h * S; j++) hrows[j] = rows[j / S] < 0 ? -1 : rows[j / S] * S + j % S;
    host_present(hv, hv_stride, hrows, (x & 1023) * S, skip * S, count * S, w * S, h * S, 0, g.disp_enabled);
}

/* Change the internal resolution; the hi-res copy starts as native VRAM enlarged. */
void gpu_set_scale(int scale) {
    if (scale < 1) scale = 1;
    if (scale > 8) scale = 8;
    int want_gl = g_gpu_renderer && glr_ready();
    static int cur_aa;
    if (scale == S && want_gl == use_gl && (hv != NULL) == (scale > 1 && !want_gl) && (!use_gl || cur_aa == g_antialias)) return;
    cur_aa = g_antialias;
    free(hv);
    hv = NULL;
    if (glr_ready()) glr_set_scale(0, 0);
    use_gl = 0;
    S = scale;
    if (want_gl && S > 1) {
        int got = glr_set_scale(S, g_antialias);
        if (got > 1) { S = got; use_gl = 1; return; }
        S = 1;
        return;
    }
    hv_stride = 1024 * S;
    if (S == 1) return;
    hv = malloc((size_t)hv_stride * 512 * S * 2);
    if (S >= 2 && !getenv("AC_HIRES_1T")) hi_start_workers();
    if (!hv) { fprintf(stderr, "[gpu] no memory for %dx resolution\n", S); S = 1; return; }
    for (int y = 0; y < 512 * S; y++)
        for (int x = 0; x < hv_stride; x++) *hpix(x, y) = vram[y / S][x / S];
}

int gpu_scale(void) { return S; }
int gpu_display_width(void) { static const int widths[8] = {256, 320, 512, 640, 368, 384, 368, 384}; return widths[g.hres & 7]; }

int g_gl_frame;   /* this frame's picture is in the graphics card's hi-res copy */

void gpu_init(void) { gp1(0); }
