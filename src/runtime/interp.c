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
    if (!g_interp_on) { glr_record(-1); return; }
    st_pics++;
    cur ^= 1;
    gen_of[cur] = ++gen_next;
    n_entries[cur] = 0;
    glr_record(y);
}

void interp_vblank(int usable, int shown_y) {
    static int last_shown = -1, since;
    static float est = 2.0f;   /* video frames per picture, averaged (the game alternates 2 and 3) */
    g_interp_on = g_interp && usable && aim_in_mission();
    if (shown_y != last_shown) {
        if (last_shown >= 0) est = est * 0.75f + (float)(since + 1 > 4 ? 4 : since + 1) * 0.25f;
        since = 0;
        last_shown = shown_y;
    } else since++;
    static int stats = -1, vb;
    if (stats < 0) stats = getenv("AC_INTERP_STATS") != NULL;
    if (stats && ++vb % 100 == 0 && st_all) {
        fprintf(stderr, "[interp] %ld pictures, %ld vertices: %.1f%% keyed, %.1f%% matched, %.2f%% jumps\n", st_pics, st_all,
                100.0 * st_key / st_all, 100.0 * st_prev / st_all, 100.0 * st_jump / st_all);
        st_all = st_key = st_prev = st_jump = st_pics = 0;
    }
    glr_interp(g_interp_on ? (float)(since + 1) / est : 1.0f);
}
