/* Frame interpolation ("smooth motion", GPU renderer above 1x, during missions).
 *
 * The game draws a new picture every 2-3 video frames. On the frames in between,
 * the renderer shows the newest picture drawn again with every 3D vertex moved
 * part of the way back to where it was in the picture before, so motion advances
 * a little on every video frame instead of jumping. This shows the game up to one
 * picture late (at most 2 video frames).
 *
 *  - Vertex identity: the GTE gives each projected vertex a key naming the model
 *    vertex (gte.c), found again by the screen word the game copies into its
 *    polygons. Copies of a model (floor tiles, buildings) share keys.
 *  - Here: per picture, every keyed vertex's position. When a polygon is drawn,
 *    each vertex is matched to the nearest vertex with its key in the previous
 *    picture (within 64 native pixels: further is a jump or a new copy), and
 *    gets that position as an offset (glr stores it with the vertex). Matching by
 *    draw order instead moved tiles onto their neighbours' places whenever the set
 *    of drawn copies changed. Vertices without a match (2D, the HUD, vertices the
 *    game made itself) take the average offset of the polygon's other vertices,
 *    or stay put.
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

/* Per picture: every keyed vertex drawn, by key (copies of one model share a key). */
#define HEAD_BITS 15
#define MAX_ENTRIES 65536
typedef struct { uint32_t key; int x, y, next; } Entry;
typedef struct { uint32_t key, gen; int first; } Head;
static Head heads[2][1u << HEAD_BITS];
static Entry entries[2][MAX_ENTRIES];
static int n_entries[2];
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
    if (!g_interp_on) { glr_record(-1); return; }
    st_pics++;
    cur ^= 1;
    gen_of[cur] = ++gen_next;
    n_entries[cur] = 0;
    glr_record(y);
}

int interp_offset(uint32_t key, int x, int y, int limit, float *dx, float *dy) {
    st_all++;
    if (!key) return 0;
    st_key++;
    Head *h = head(cur, key, 1);
    if (h && n_entries[cur] < MAX_ENTRIES) {
        Entry *e = &entries[cur][n_entries[cur]];
        e->key = key; e->x = x; e->y = y; e->next = h->first;
        h->first = n_entries[cur]++;
    }
    /* the nearest copy of this vertex in the previous picture */
    Head *q = head(cur ^ 1, key, 0);
    if (!q) return 0;
    int64_t best = (int64_t)limit * limit + 1;
    int bx = 0, by = 0;
    for (int k = q->first; k >= 0; k = entries[cur ^ 1][k].next) {
        const Entry *e = &entries[cur ^ 1][k];
        int64_t ex = e->x - x, ey = e->y - y, d = ex * ex + ey * ey;
        if (d < best) { best = d; bx = (int)ex; by = (int)ey; }
    }
    if (best > (int64_t)limit * limit) { st_jump++; return 0; }   /* none near: a jump or a new copy */
    st_prev++;
    *dx = (float)bx; *dy = (float)by;
    return 1;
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
