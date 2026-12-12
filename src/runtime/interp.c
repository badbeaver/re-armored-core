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
#include "glr.h"

#include <stdio.h>
#include <stdlib.h>


int g_interp_on;           /* in effect for this video frame */

/* Projected vertices as the GTE reported them (a ring), and the screen word ->
 * projection map (a word two different vertices share in one list is dropped). */
#define RING_BITS 17
#define RING_MASK ((1u << RING_BITS) - 1)
typedef struct { uint32_t word, key, inst; int32_t x, y; } Proj;
static Proj ring[1u << RING_BITS];
static uint32_t n_proj, list_gen = 1;
#define MAP_BITS 18
#define AMBIG 0xFFFFFFFFu
static struct { uint32_t word, gen, idx; } wmap[1u << MAP_BITS];

void interp_list(void) { list_gen++; }

void interp_projected(uint32_t word, uint32_t key, uint32_t inst, int32_t x, int32_t y) {
    uint32_t idx = n_proj++;
    Proj *p = &ring[idx & RING_MASK];
    p->word = word; p->key = key; p->inst = inst; p->x = x; p->y = y;
    uint32_t h = (word * 2654435761u) >> (32 - MAP_BITS);
    if (wmap[h].word == word && wmap[h].gen == list_gen && wmap[h].idx != AMBIG && n_proj - 1 - wmap[h].idx <= RING_MASK &&
        (ring[wmap[h].idx & RING_MASK].key != key || ring[wmap[h].idx & RING_MASK].inst != inst))
        wmap[h].idx = AMBIG;
    else if (!(wmap[h].word == word && wmap[h].gen == list_gen && wmap[h].idx == AMBIG)) {
        wmap[h].word = word; wmap[h].gen = list_gen; wmap[h].idx = idx;
    }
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

int interp_vertex(uint32_t word, int scale, float *dx, float *dy) {
    st_all++;
    uint32_t h = (word * 2654435761u) >> (32 - MAP_BITS);
    if (wmap[h].word != word || list_gen - wmap[h].gen > 4 || wmap[h].idx == AMBIG || n_proj - wmap[h].idx > RING_MASK) return 0;
    uint32_t idx = wmap[h].idx;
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

/* offsets given to screen words in the picture being drawn */
#define WORD_BITS 15
static struct { uint32_t word, gen; float dx, dy; } words[1u << WORD_BITS];

int interp_word(uint32_t word, float *dx, float *dy) {
    uint32_t i = (word * 2654435761u) >> (32 - WORD_BITS);
    for (int probe = 0; probe < 8; probe++, i = (i + 1) & ((1u << WORD_BITS) - 1)) {
        if (words[i].gen != gen_of[cur]) return 0;
        if (words[i].word == word) { *dx = words[i].dx; *dy = words[i].dy; return 1; }
    }
    return 0;
}

void interp_word_set(uint32_t word, float dx, float dy) {
    uint32_t i = (word * 2654435761u) >> (32 - WORD_BITS);
    for (int probe = 0; probe < 8; probe++, i = (i + 1) & ((1u << WORD_BITS) - 1))
        if (words[i].gen != gen_of[cur] || words[i].word == word) {
            words[i].word = word; words[i].gen = gen_of[cur]; words[i].dx = dx; words[i].dy = dy;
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
