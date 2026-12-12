/* Frame interpolation ("smooth motion", GPU renderer above 1x, during missions).
 *
 * The game draws a new picture every 2-3 video frames. On the frames in between,
 * the renderer shows the newest picture drawn again with every 3D vertex moved
 * part of the way back to where it was in the picture before, so motion advances
 * a little on every video frame instead of jumping. This shows the game up to one
 * picture late (at most 2 video frames).
 *
 *  - Vertex identity: the GTE reports each projected vertex with a key naming the
 *    model vertex and an instance number (one matrix: an object or a part of it;
 *    gte.c). The renderer finds it again by the screen word the game copies into
 *    its polygons. Copies of a model (floor tiles, buildings) share keys.
 *  - Here: when a polygon is drawn, its vertices' instance is matched to an
 *    instance of the previous picture (by votes: see match_instance), and each
 *    vertex gets its position there as an offset (glr stores it with the
 *    vertex). Telling copies apart by draw order moved tiles onto their
 *    neighbours' places when the set of drawn copies changed; matching vertex by
 *    vertex sent one polygon's corners to different copies. Vertices without a
 *    match (2D, the HUD, vertices the game made itself) take the average offset
 *    of the polygon's other vertices, or stay put.
 *  - Fixed scenery (ground, walls) is not matched vertex by vertex: the camera's
 *    movement since the previous picture is worked out from the objects' matrices
 *    (solve_camera), and the replay draws scenery from a camera that far back. Each
 *    piece finding its own way opened cracks, above all near the camera, where a
 *    corner moves further than any sensible search distance.
 *    An offset is kept per screen word for the picture, so every polygon sharing
 *    a vertex moves it the same way (otherwise cracks open between them).
 *  - A picture starts when the drawing area moves to the other buffer; glr
 *    records each buffer's drawing, and on video frame j of the shown picture
 *    replays it with vertices (j + 1) / n of the way there (n: how long recent
 *    pictures were shown, on average). */
#include "hw.h"
#include <math.h>
#include "glr.h"

#include <stdio.h>
#include <stdlib.h>


int g_interp_on;           /* in effect for this video frame */
int g_track;

/* Projected vertices as the GTE reported them (a ring). A vertex's tag is its
 * number, counted from 1; generated code carries it with the screen word (recomp.h). */
#define RING_BITS 17
#define RING_MASK ((1u << RING_BITS) - 1)
typedef struct { uint32_t word, key, inst; int32_t x, y, unit; } Proj;   /* unit: size of one model unit there */
static Proj ring[1u << RING_BITS];
static uint32_t n_proj;

uint32_t interp_projected(uint32_t word, uint32_t key, uint32_t inst, int32_t x, int32_t y, int32_t unit) {
    Proj *p = &ring[n_proj++ & RING_MASK];
    p->word = word; p->key = key; p->inst = inst; p->x = x; p->y = y; p->unit = unit;
    return n_proj;
}

int interp_exact(uint32_t word, uint32_t tag, int32_t *x, int32_t *y) {
    if (!tag || n_proj - tag >= RING_MASK) return 0;
    const Proj *p = &ring[(tag - 1) & RING_MASK];
    if (p->word != word) return 0;
    *x = p->x; *y = p->y;
    return 1;
}

/* Instances (matrices) whose polygons are drawn by the routines for ACs, MTs and props. */
static uint32_t machine[4096];
void interp_mark_machine(uint32_t tag) {
    if (!tag || n_proj - tag >= RING_MASK) return;
    uint32_t i = ring[(tag - 1) & RING_MASK].inst;
    machine[i & 4095] = i;
}
int interp_machine(uint32_t tag) { uint32_t i = ring[(tag - 1) & RING_MASK].inst; return machine[i & 4095] == i; }

int32_t interp_unit(uint32_t tag) { return ring[(tag - 1) & RING_MASK].unit; }

/* Joining: vertices that meet in the world but belong to different objects (two
 * tiles side by side, each with its own matrix) are projected a little apart, and a
 * gap opens between them. The first one drawn in a picture sets the place, and later
 * ones of other objects within reach move there. Reach: the size of one model unit
 * (the matrices are rounded to units), at least a quarter of a native pixel; between
 * large polygons JOIN_BIG, because the game's own terrain misses by up to a pixel
 * where pieces drawn at different scales meet (a black line on the PS1 as well).
 * Small polygons must not reach that far: distant models would lose detail. Where a
 * vertex went is remembered, so all polygons sharing it go along.
 * Only at the same depth: a corner of the player's machine often lies within a pixel of
 * a floor corner far behind it. The unit's size tells the depth; far terrain is
 * drawn at 1/8 scale, so that ratio matches too. */
#define JOIN_BITS 16
#define CELL 16            /* 16.16 >> 16: cells of one native pixel */
#define JOIN_MIN 16384
static int same_depth(int32_t a, int32_t b) {
    if (a < b) { int32_t t = a; a = b; b = t; }
    if (b <= 0) return 0;
    double q = (double)a / b;
    return q < 1.03 || fabs(q / 8 - 1) < 0.05;
}
#define JOIN_BIG 98304     /* 1.5 native pixels */
static struct { int32_t x, y, unit; uint32_t inst, gen; int big; } joint[1u << JOIN_BITS];
static struct { int32_t x, y, tx, ty; uint32_t inst, gen; } moved[1u << JOIN_BITS];
static uint32_t join_gen = 1;
void join_draw_area(int y) { static int area = -1; if (y != area) { area = y; join_gen++; } }

static inline uint32_t join_hash(int32_t a, int32_t b) {
    return ((uint32_t)a * 73856093u ^ (uint32_t)b * 19349663u) * 2654435761u >> (32 - JOIN_BITS);
}

static void join(int32_t *x, int32_t *y, uint32_t inst, int32_t unit, int big) {
    uint32_t m = join_hash(*x, *y);
    for (int p = 0; p < 16 && moved[m].gen == join_gen; p++, m = (m + 1) & ((1u << JOIN_BITS) - 1))
        if (moved[m].x == *x && moved[m].y == *y && moved[m].inst == inst) { *x = moved[m].tx; *y = moved[m].ty; return; }
    int near = unit < JOIN_MIN ? JOIN_MIN : unit > 65536 ? 65536 : unit;
    int reach = big ? JOIN_BIG : near;
    int64_t best = INT64_MAX;
    int32_t bx = *x, by = *y;
    for (int32_t cx = (*x - reach) >> CELL; cx <= (*x + reach) >> CELL; cx++)
        for (int32_t cy = (*y - reach) >> CELL; cy <= (*y + reach) >> CELL; cy++) {
            uint32_t h = join_hash(cx, cy);
            for (int p = 0; p < 32 && joint[h].gen == join_gen; p++, h = (h + 1) & ((1u << JOIN_BITS) - 1)) {
                if (joint[h].inst == inst || !same_depth(joint[h].unit, unit)) continue;
                int64_t ex = (int64_t)joint[h].x - *x, ey = (int64_t)joint[h].y - *y, d = ex * ex + ey * ey;
                int64_t r = joint[h].big ? reach : near;
                if (d <= r * r && d < best) { best = d; bx = joint[h].x; by = joint[h].y; }
            }
        }
    if (moved[m].gen != join_gen) { moved[m].gen = join_gen; moved[m].inst = inst; moved[m].x = *x; moved[m].y = *y; moved[m].tx = bx; moved[m].ty = by; }
    if (best != INT64_MAX) { *x = bx; *y = by; return; }
    uint32_t h = join_hash(*x >> CELL, *y >> CELL);
    for (int p = 0; p < 32; p++, h = (h + 1) & ((1u << JOIN_BITS) - 1))
        if (joint[h].gen != join_gen) { joint[h].gen = join_gen; joint[h].x = *x; joint[h].y = *y; joint[h].inst = inst; joint[h].unit = unit; joint[h].big = big; return; }
}

int interp_position(uint32_t word, uint32_t tag, int big, int32_t *x, int32_t *y) {
    if (!gte_precise_xy(word, tag, x, y)) return 0;
    const Proj *p = &ring[(tag - 1) & RING_MASK];
    join(x, y, p->inst, p->unit, big);
    return 1;
}

/* Per picture: the vertices of every instance drawn, by key (copies of one
 * model share keys), and which instance of the previous picture each matched. */
#define HEAD_BITS 15
#define MAX_ENTRIES 65536
typedef struct { uint32_t key, inst; int32_t x, y; int next; } Entry;
typedef struct { uint32_t key, gen; int first; } Head;
static Head heads[2][1u << HEAD_BITS];
static Entry entries[2][MAX_ENTRIES];
static int n_entries[2];
#define INST_BITS 14
static struct { uint32_t inst, gen, match; } insts[1u << INST_BITS];
static long pic_matched, pic_jumps;   /* in the picture being drawn */
static uint32_t gen_of[2], gen_next = 1;
static int cur;            /* table of the picture being drawn */
static int last_area_y = -1;
static long st_cam, st_fixed;
static long st_all, st_key, st_prev, st_jump, st_pics;   /* AC_INTERP_STATS=1 */

static Head *head(int t, uint32_t key, int make) {
    uint32_t i = (key * 2654435761u) >> (32 - HEAD_BITS);
    for (int probe = 0; probe < 16; probe++, i = (i + 1) & ((1u << HEAD_BITS) - 1)) {
        Head *h = &heads[t][i];
        if (h->gen != gen_of[t]) {
            if (!make) return NULL;
            h->gen = gen_of[t]; h->key = key; h->first = -1;
            return h;
        }
        if (h->key == key) return h;
    }
    return NULL;
}

/* ---- the camera's movement ---------------------------------------------------------
 * Every instance's matrix is camera * object. For an object that stands still,
 * previous matrix = D * current matrix, with the same D (the camera's movement) for all
 * of them. The game draws near ground from vertices it assembles in the scratchpad, with
 * the bare camera rotation: that gives D's rotation. D's translation is the one most
 * scenery agrees on. Far objects are drawn at a fraction of the size (1/4, 1/8), which
 * their matrix's length tells. The scratchpad ground is at 1/4 without that showing in its
 * matrix; its size is measured against the other scenery's movement. All matrices of a picture are set before its drawing
 * starts, so D is known when its polygons arrive. */
typedef struct {
    uint32_t inst, src, model;   /* model: names the first vertex */
    float r[9], t[3], s;         /* full size; s: the fraction it was drawn at */
    float h, ofx, ofy, xscale;
    uint32_t pic;                /* picture number in which fixed was decided */
    int fixed, ground;           /* ground: in the space of the scratchpad ground */
} Inst;
#define INFO 8192
static Inst info[INFO];
static uint32_t last_inst;               /* the newest instance reported */
static uint32_t pic_lo[2], pic_hi[2];    /* instances of the current [0] and previous [1] picture */
static uint32_t pic_no;
static float cam_r[9];                   /* the current picture's camera rotation */
static GlrCamera cam;                    /* D */
static float ground = 4;                 /* scratchpad ground: 1 / its size */

void interp_instance(uint32_t inst, const int r[9], const int32_t t[3], int h, int32_t ofx, int32_t ofy, float xscale,
                     uint32_t src, const int32_t v[3]) {
    Inst *i = &info[inst % INFO];
    double n = 0;
    for (int k = 0; k < 9; k++) n += (double)r[k] * r[k];
    n = sqrt(n / 3) / 4096;
    /* only the sizes scenery is drawn at; anything else (a flattened shadow) is not scenery */
    double s = fabs(n - 1) < 0.01 ? 1 : fabs(n * 2 - 1) < 0.02 ? 0.5 : fabs(n * 4 - 1) < 0.02 ? 0.25 : fabs(n * 8 - 1) < 0.02 ? 0.125 : 0;
    double size = s;
    i->ground = (src & 0xFFFFFC00u) == 0x1F800000u;
    if (i->ground) s /= ground;
    i->inst = inst; i->src = src; i->s = (float)s; i->fixed = 0; i->pic = 0;
    i->model = (src * 2654435761u) ^ (uint32_t)v[0] * 73856093u ^ (uint32_t)v[1] * 19349663u ^ (uint32_t)v[2] * 83492791u;
    for (int k = 0; k < 9; k++) i->r[k] = s > 0 ? (float)(r[k] / (4096 * size)) : 0;   /* 0.2% off a pure rotation, which counts: the translation is made with it */
    for (int k = 0; k < 3; k++) i->t[k] = s > 0 ? (float)(t[k] / s) : 0;
    i->h = (float)h; i->ofx = (float)ofx / 65536.0f; i->ofy = (float)ofy / 65536.0f; i->xscale = xscale;
    last_inst = inst;
}

static const Inst *inst_info(uint32_t inst) { const Inst *i = &info[inst % INFO]; return i->inst == inst && i->s > 0 ? i : NULL; }
static int scratch(const Inst *i) { return i->ground; }
static int same_rot(const float *a, const float *b, float tol) {
    for (int k = 0; k < 9; k++) if (fabsf(a[k] - b[k]) > tol) return 0;
    return 1;
}
static void rot_mul(float *o, const float *a, const float *b) {   /* o = a * b */
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) {
        o[i * 3 + j] = 0;
        for (int k = 0; k < 3; k++) o[i * 3 + j] += a[i * 3 + k] * b[k * 3 + j];
    }
}
static int rot_inverse(float *o, const float *m) {
    float c0 = m[4] * m[8] - m[5] * m[7], c1 = m[5] * m[6] - m[3] * m[8], c2 = m[3] * m[7] - m[4] * m[6];
    float d = m[0] * c0 + m[1] * c1 + m[2] * c2;
    if (fabsf(d) < 0.5f) return 0;
    o[0] = c0 / d; o[1] = (m[2] * m[7] - m[1] * m[8]) / d; o[2] = (m[1] * m[5] - m[2] * m[4]) / d;
    o[3] = c1 / d; o[4] = (m[0] * m[8] - m[2] * m[6]) / d; o[5] = (m[2] * m[3] - m[0] * m[5]) / d;
    o[6] = c2 / d; o[7] = (m[1] * m[6] - m[0] * m[7]) / d; o[8] = (m[0] * m[4] - m[1] * m[3]) / d;
    return 1;
}
/* turned by whole quarter turns against the world, as scenery is */
static int aligned(const Inst *i) {
    float m[9];
    for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) {
        m[a * 3 + b] = 0;
        for (int k = 0; k < 3; k++) m[a * 3 + b] += cam_r[k * 3 + a] * i->r[k * 3 + b];
    }
    for (int k = 0; k < 9; k++) { float e = fabsf(m[k]); if (e > 0.02f && e < 0.98f) return 0; }
    return 1;
}
/* the camera's rotation: the one most scratchpad instances have */
static const Inst *camera_of(int p) {
    const Inst *best = NULL;
    int most = 0;
    for (uint32_t a = pic_lo[p]; a <= pic_hi[p]; a++) {
        const Inst *i = inst_info(a);
        if (!i || !scratch(i) || (best && same_rot(i->r, best->r, 1e-4f))) continue;
        int n = 0;
        for (uint32_t b = a; b <= pic_hi[p]; b++) { const Inst *j = inst_info(b); n += j && scratch(j) && same_rot(i->r, j->r, 1e-4f); }
        if (n > most) { most = n; best = i; }
    }
    return best;
}
/* matrix rounding: whole units of translation, 1/4096 of rotation (at the size drawn, so
 * coarse for far objects: 40 units at 10000, seen when a tile switches to its near form) */
static float slack(const Inst *i) {
    float d = fabsf(i->t[0]) + fabsf(i->t[1]) + fabsf(i->t[2]);
    return 1 / i->s + 1 + d / (i->ground || i->s == 1 ? 6000 : 2500 * i->s);
}
static void cam_apply(const float *t, float *o) {
    for (int k = 0; k < 3; k++) o[k] = cam.r[k * 3] * t[0] + cam.r[k * 3 + 1] * t[1] + cam.r[k * 3 + 2] * t[2] + cam.t[k];
}

#define MAX_STEP 2000   /* further between two pictures is a cut, or copies of a piece mistaken for each other */
static void solve_camera(void) {
    typedef struct { float t[3], slack; const Inst *i; } Vote;
    static Vote votes[1024];
    int n = 0;
    cam.on = 0;
    if (pic_hi[0] - pic_lo[0] >= INFO / 2 || pic_hi[1] - pic_lo[1] >= INFO / 2) return;
    const Inst *now = camera_of(0), *was = camera_of(1);
    if (!now || !was || now->h != was->h) return;
    memcpy(cam_r, now->r, sizeof cam_r);
    float inv[9];
    if (!rot_inverse(inv, cam_r)) return;
    rot_mul(cam.r, was->r, inv);
    /* other models drawn with the ground's very matrix are in its space too */
    for (uint32_t a = pic_lo[0]; a <= pic_hi[0]; a++) {
        Inst *i = &info[a % INFO];
        if (i->inst != a || i->s != 1 || i->ground || !same_rot(i->r, now->r, 1e-4f)) continue;
        if (fabsf(i->t[0] - now->t[0] * now->s) + fabsf(i->t[1] - now->t[1] * now->s) + fabsf(i->t[2] - now->t[2] * now->s) > 0.5f) continue;
        for (int k = 0; k < 3; k++) i->t[k] /= now->s;
        i->s = now->s; i->ground = 1;
    }
    cam.t[0] = cam.t[1] = cam.t[2] = 0;
    for (uint32_t a = pic_lo[0]; a <= pic_hi[0]; a++) {
        const Inst *i = inst_info(a);
        if (!i || !aligned(i)) continue;
        int seen = 0;   /* the same matrix again: the same object, one vote */
        for (int k = 0; k < n && !seen; k++) seen = !memcmp(votes[k].i->t, i->t, sizeof i->t) && same_rot(votes[k].i->r, i->r, 1e-4f);
        if (seen) continue;
        float r[9], t[3];
        rot_mul(r, cam.r, i->r);
        cam_apply(i->t, t);
        for (uint32_t b = pic_lo[1]; b <= pic_hi[1]; b++) {
            const Inst *j = inst_info(b);
            if (!j || (scratch(i) ? !scratch(j) : j->model != i->model) || !same_rot(r, j->r, 0.01f)) continue;
            Vote v = {{j->t[0] - t[0], j->t[1] - t[1], j->t[2] - t[2]}, slack(i) + slack(j), i};
            if (v.t[0] * v.t[0] + v.t[1] * v.t[1] + v.t[2] * v.t[2] > (float)MAX_STEP * MAX_STEP) continue;
            int dup = 0;
            for (int k = n - 1; k >= 0 && votes[k].i == i && !dup; k--) dup = !memcmp(votes[k].t, v.t, sizeof v.t);
            if (!dup && n < 1024) votes[n++] = v;
        }
    }
    int best = -1, most = 0;
    float best_d = 0;
    /* The ground is certainly scenery: where it has a vote, the result agrees with one.
     * (Parts of the player's machine facing a wall squarely agree among themselves too.) */
    int grounds = 0;
    for (int k = 0; k < n; k++) grounds += votes[k].i->ground;
    for (int k = 0; k < n; k++) {
        if (grounds && !votes[k].i->ground) continue;
        int c = 0;
        const Inst *counted = NULL;   /* votes of one instance are in a row */
        for (int m = 0; m < n; m++) {
            if (votes[m].i == counted) continue;
            float e = votes[k].slack + votes[m].slack;
            if (fabsf(votes[m].t[0] - votes[k].t[0]) < e && fabsf(votes[m].t[1] - votes[k].t[1]) < e && fabsf(votes[m].t[2] - votes[k].t[2]) < e) { c++; counted = votes[m].i; }
        }
        /* equal: the most exact, then the smallest step */
        float d = votes[k].slack * 1000 + fabsf(votes[k].t[0]) + fabsf(votes[k].t[1]) + fabsf(votes[k].t[2]);
        if (c > most || (c == most && d < best_d)) { most = c; best = k; best_d = d; }
    }
    if (best < 0) return;
    /* of the more exact ones (drawn at full size, near), the one that agrees best */
    const Vote *w = &votes[best];
    float closest = w->slack;
    for (int k = 0; k < n; k++) {
        const Vote *v = &votes[k];
        float e = fabsf(v->t[0] - votes[best].t[0]) + fabsf(v->t[1] - votes[best].t[1]) + fabsf(v->t[2] - votes[best].t[2]);
        if (v->slack < votes[best].slack && e < closest) { closest = e; w = v; }
    }
    memcpy(cam.t, w->t, sizeof cam.t);
    /* the ground's size, when the other scenery moved enough to tell */
    static float guess;
    static int times;
    const Vote *o = NULL, *g = NULL;
    for (int k = 0; k < n; k++) {
        float e = votes[best].slack + votes[k].slack;
        if (scratch(votes[k].i)) { if (same_rot(votes[k].i->r, cam_r, 1e-4f)) g = &votes[k]; }
        else if ((!o || votes[k].slack < o->slack) && fabsf(votes[k].t[0] - cam.t[0]) < e && fabsf(votes[k].t[1] - cam.t[1]) < e && fabsf(votes[k].t[2] - cam.t[2]) < e) o = &votes[k];
    }
    if (o && g && most >= 3) {
        float gg = g->t[0] * g->t[0] + g->t[1] * g->t[1] + g->t[2] * g->t[2], og = g->t[0] * o->t[0] + g->t[1] * o->t[1] + g->t[2] * o->t[2];
        float oo = o->t[0] * o->t[0] + o->t[1] * o->t[1] + o->t[2] * o->t[2];
        float size = gg > 0 ? ground * og / gg : 0;
        if (oo > 16 * o->slack * o->slack && gg > 0 && og * og > 0.9f * oo * gg)
            for (float f = 1; f <= 8; f *= 2) {
                if (fabsf(size / f - 1) >= 0.2f) continue;
                times = f == ground ? 0 : guess == f ? times + 1 : 1;
                guess = f;
                if (times >= 3) { ground = f; times = 0; }   /* three pictures running */
                break;
            }
    }
    cam.h = now->h; cam.xscale = now->xscale; cam.ofx = now->ofx; cam.ofy = now->ofy;
    cam.on = 1;
}

/* Does this instance stand still? Its model was where the camera's movement puts it, or
 * it is turned like scenery and was not drawn anywhere near (just came into view, or
 * switched between its near and far form). */
static int is_fixed(Inst *i) {
    if (!cam.on || i->inst < pic_lo[0] || i->inst > pic_hi[0] || i->s <= 0 || i->h != cam.h || i->xscale != cam.xscale || i->ofx != cam.ofx || i->ofy != cam.ofy) return 0;
    if (i->pic == pic_no) return i->fixed;
    i->pic = pic_no;
    int al = aligned(i);
    if (scratch(i) && al) return i->fixed = 1;
    float r[9], t[3], near = 1e30f;
    rot_mul(r, cam.r, i->r);
    cam_apply(i->t, t);
    int moved_on = fabsf(i->t[0] - t[0]) + fabsf(i->t[1] - t[1]) + fabsf(i->t[2] - t[2]) > 2;
    for (uint32_t b = pic_lo[1]; b <= pic_hi[1]; b++) {
        const Inst *j = inst_info(b);
        if (!j) continue;
        if (moved_on && !memcmp(j->t, i->t, sizeof i->t)) near = 0;   /* the sky: goes along with the camera */
        if (j->model != i->model) continue;
        float d = fabsf(j->t[0] - t[0]) + fabsf(j->t[1] - t[1]) + fabsf(j->t[2] - t[2]);
        if (d < slack(i) + slack(j) && same_rot(r, j->r, 0.01f)) return i->fixed = 1;
        if (d < near) near = d;
    }
    return i->fixed = al && near > MAX_STEP;
}

static uint32_t match_instance(uint32_t idx);
/* Depth given to positions in the picture being drawn: pieces meeting there share it. */
float interp_depth(uint32_t tag, int32_t x, int32_t y) {
    const Proj *p = &ring[(tag - 1) & RING_MASK];
    Inst *i = &info[p->inst % INFO];
    if (i->inst != p->inst || !is_fixed(i)) return 0;
    match_instance(tag - 1);   /* files its vertices, should it start to move */
    st_fixed++; pic_matched++;
    /* unit 0: closer than the GTE can project; it draws those as if at half of H */
    float z = p->unit > 0 ? (float)(cam.h * 65536.0 / p->unit) : cam.h / 2;
    z /= i->s;
    float kz, unused;
    if (interp_known(x ^ 0x55555555, y, &kz, &unused) && fabsf(kz - z) < 0.05f * z) return kz;
    interp_known_set(x ^ 0x55555555, y, z, 0);
    return z;
}

#define LIMIT (64 << 16)   /* 16.16: further than 64 pixels is a jump or another copy */

/* The previous picture's instance that instance `inst` (around ring index idx) is:
 * each of its vertices votes for the instance of the nearest vertex with its key;
 * the most voted wins. Matching vertices one by one instead sent the corners of
 * one polygon to different copies of a floor tile. Also files the instance's
 * vertices for the next picture. */
static uint32_t match_instance(uint32_t idx) {
    uint32_t inst = ring[idx & RING_MASK].inst;
    uint32_t h = (inst * 2654435761u) >> (32 - INST_BITS);
    for (int probe = 0; probe < 8; probe++, h = (h + 1) & ((1u << INST_BITS) - 1)) {
        if (insts[h].gen == gen_of[cur] && insts[h].inst == inst) return insts[h].match;
        if (insts[h].gen != gen_of[cur]) break;
    }
    uint32_t lo = idx, hi = idx;
    while (lo > 0 && n_proj - lo < RING_MASK && idx - lo < 4096 && ring[(lo - 1) & RING_MASK].inst == inst) lo--;
    while (hi + 1 < n_proj && hi - idx < 4096 && ring[(hi + 1) & RING_MASK].inst == inst) hi++;
    uint32_t cand[8] = {0}, votes[8] = {0};
    for (uint32_t i = lo; i <= hi; i++) {
        const Proj *p = &ring[i & RING_MASK];
        Head *e = head(cur, p->key, 1);
        if (e && n_entries[cur] < MAX_ENTRIES) {
            Entry *n = &entries[cur][n_entries[cur]];
            n->key = p->key; n->inst = inst; n->x = p->x; n->y = p->y; n->next = e->first;
            e->first = n_entries[cur]++;
        }
        Head *q = head(cur ^ 1, p->key, 0);
        if (!q) continue;
        int64_t best = (int64_t)LIMIT * LIMIT + 1;
        uint32_t who = 0;
        for (int k = q->first; k >= 0; k = entries[cur ^ 1][k].next) {
            const Entry *o = &entries[cur ^ 1][k];
            int64_t ex = (int64_t)o->x - p->x, ey = (int64_t)o->y - p->y, d = ex * ex + ey * ey;
            if (d < best) { best = d; who = o->inst; }
        }
        if (!who) continue;
        for (int c = 0; c < 8; c++) {
            if (cand[c] == who) { votes[c]++; break; }
            if (!cand[c]) { cand[c] = who; votes[c] = 1; break; }
        }
    }
    uint32_t match = 0, most = 0;
    for (int c = 0; c < 8; c++) if (votes[c] > most) { most = votes[c]; match = cand[c]; }
    h = (inst * 2654435761u) >> (32 - INST_BITS);
    for (int probe = 0; probe < 8; probe++, h = (h + 1) & ((1u << INST_BITS) - 1))
        if (insts[h].gen != gen_of[cur] || probe == 7) {
            insts[h].inst = inst; insts[h].gen = gen_of[cur]; insts[h].match = match;
            break;
        }
    return match;
}

int interp_vertex(uint32_t word, uint32_t tag, int scale, float *dx, float *dy) {
    st_all++;
    int32_t ex, ey;
    if (!interp_exact(word, tag, &ex, &ey)) return 0;
    uint32_t idx = tag - 1;
    st_key++;
    uint32_t match = match_instance(idx);
    if (!match) return 0;
    const Proj *p = &ring[idx & RING_MASK];
    Head *q = head(cur ^ 1, p->key, 0);
    if (!q) return 0;
    int64_t best = (int64_t)LIMIT * LIMIT + 1, bx = 0, by = 0;
    for (int k = q->first; k >= 0; k = entries[cur ^ 1][k].next) {
        const Entry *o = &entries[cur ^ 1][k];
        if (o->inst != match) continue;
        int64_t ex = (int64_t)o->x - p->x, ey = (int64_t)o->y - p->y, d = ex * ex + ey * ey;
        if (d < best) { best = d; bx = ex; by = ey; }
    }
    if (best > (int64_t)LIMIT * LIMIT) { st_jump++; pic_jumps++; return 0; }   /* a jump */
    st_prev++;
    pic_matched++;
    *dx = (float)((double)bx * scale / 65536.0);
    *dy = (float)((double)by * scale / 65536.0);
    return 1;
}

/* offsets given to positions (joined ones: interp_position) in the picture being drawn */
#define POS_BITS 15
static struct { int32_t x, y; uint32_t gen; float dx, dy; } offs[1u << POS_BITS];
static inline uint32_t pos_hash(int32_t x, int32_t y) { return ((uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u) * 2654435761u >> (32 - POS_BITS); }

int interp_known(int32_t x, int32_t y, float *dx, float *dy) {
    uint32_t i = pos_hash(x, y);
    for (int probe = 0; probe < 8; probe++, i = (i + 1) & ((1u << POS_BITS) - 1)) {
        if (offs[i].gen != gen_of[cur]) return 0;
        if (offs[i].x == x && offs[i].y == y) { *dx = offs[i].dx; *dy = offs[i].dy; return 1; }
    }
    return 0;
}

void interp_known_set(int32_t x, int32_t y, float dx, float dy) {
    uint32_t i = pos_hash(x, y);
    for (int probe = 0; probe < 8; probe++, i = (i + 1) & ((1u << POS_BITS) - 1))
        if (offs[i].gen != gen_of[cur] || (offs[i].x == x && offs[i].y == y)) {
            offs[i].x = x; offs[i].y = y; offs[i].gen = gen_of[cur]; offs[i].dx = dx; offs[i].dy = dy;
            return;
        }
}

void interp_draw_area(int y) {
    if (y == last_area_y) return;
    last_area_y = y;
    /* the picture just drawn: when many vertices jumped (a camera snap, a cut;
     * normally under 2%, at a snap 15-30%) it is shown as it is: in-between
     * positions would tear the scene apart */
    if (pic_jumps * 12 > pic_matched + pic_jumps) glr_record_cancel();   /* over 8% jumped */
    pic_jumps = pic_matched = 0;
    if (!g_track) { cam.on = 0; glr_record(-1, NULL); return; }
    st_pics++;
    cur ^= 1;
    gen_of[cur] = ++gen_next;
    n_entries[cur] = 0;
    pic_no++;
    pic_lo[1] = pic_lo[0]; pic_hi[1] = pic_hi[0];
    pic_lo[0] = pic_hi[0] + 1; pic_hi[0] = last_inst;
    solve_camera();
    if (cam.on) st_cam++;
    glr_record(g_interp_on ? y : -1, &cam);
}

void interp_vblank(int usable, int shown_y) {
    static int last_shown = -1, since;
    static float est = 2.0f;   /* video frames per picture, averaged (the game alternates 2 and 3) */
    g_track = usable && aim_in_mission();
    g_interp_on = g_interp && g_track;
    if (shown_y != last_shown) {
        if (last_shown >= 0) est = est * 0.75f + (float)(since + 1 > 4 ? 4 : since + 1) * 0.25f;
        since = 0;
        last_shown = shown_y;
    } else since++;
    static int stats = -1, vb;
    if (stats < 0) stats = getenv("AC_INTERP_STATS") != NULL;
    if (stats && ++vb % 100 == 0 && st_all) {
        fprintf(stderr, "[interp] camera known in %ld of %ld pictures, %ld vertices of scenery, %ld others: %.1f%% keyed, %.1f%% matched, %.2f%% jumps\n", st_cam, st_pics, st_fixed, st_all,
                100.0 * st_key / st_all, 100.0 * st_prev / st_all, 100.0 * st_jump / st_all);
        st_cam = st_fixed = st_all = st_key = st_prev = st_jump = st_pics = 0;
    }
    glr_interp(g_interp_on ? (float)(since + 1) / est : 1.0f);
}
