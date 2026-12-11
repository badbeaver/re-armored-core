/* Frame interpolation ("smooth motion", GPU renderer above 1x, during missions).
 *
 * The game draws a new picture every 2-3 video frames. On the frames in between,
 * the renderer shows the newest picture drawn again with every 3D vertex moved
 * part of the way back to where it was in the picture before, so motion advances
 * a little on every video frame instead of jumping. This shows the game up to one
 * picture late (at most 2 video frames).
 *
 *  - Vertex identity: the GTE gives each projected vertex a key (gte.c), found
 *    again by the screen word the game copies into its polygons.
 *  - Here: per picture, a table key -> position. When a polygon is drawn, each
 *    vertex with a key known in the previous picture gets that position as an
 *    offset (glr stores it with the vertex). Vertices without one (2D, the HUD,
 *    vertices the game made itself) take the average offset of the polygon's
 *    other vertices, or stay put. Large jumps (cuts, respawns) are not smoothed.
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

#define POS_BITS 16
typedef struct { uint32_t key, gen; int x, y; } Pos;
static Pos tab[2][1u << POS_BITS];
static uint32_t gen_of[2], gen_next = 1;
static int cur;            /* table of the picture being drawn */
static int last_area_y = -1;
static long st_all, st_key, st_prev, st_jump, st_pics;   /* AC_INTERP_STATS=1 */

static Pos *slot(int t, uint32_t key, int make) {
    uint32_t i = (key * 2654435761u) >> (32 - POS_BITS);
    for (int probe = 0; probe < 8; probe++, i = (i + 1) & ((1u << POS_BITS) - 1)) {
        Pos *p = &tab[t][i];
        if (p->gen != gen_of[t]) {
            if (!make) return NULL;
            p->gen = gen_of[t]; p->key = key;
            return p;
        }
        if (p->key == key) return p;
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
    glr_record(y);
}

int interp_offset(uint32_t key, int x, int y, int limit, float *dx, float *dy) {
    st_all++;
    if (!key) return 0;
    st_key++;
    Pos *p = slot(cur, key, 1);
    if (p) { p->x = x; p->y = y; }
    Pos *q = slot(cur ^ 1, key, 0);
    if (!q) return 0;
    st_prev++;
    int ox = q->x - x, oy = q->y - y;
    if (abs(ox) > limit || abs(oy) > limit) { *dx = *dy = 0; st_jump++; return 2; }   /* a jump: shown as is */
    *dx = (float)ox; *dy = (float)oy;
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
