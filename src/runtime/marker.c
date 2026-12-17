/* Markers on a target: LOCK brackets with their label, the locked missiles' boxes, lamps' glow.
 *
 * The game does not draw these in 3D: it works out where the target is on the screen and
 * draws there. Two things made them stray from it (hooks "marker", "markdot", "flare"):
 *  - Widescreen narrows the 3D picture (gte.c), not this calculation, so they were a third
 *    too far from the screen's centre, and too wide.
 *  - The game moves a lock marker only a quarter of the remaining way per picture (about 20
 *    a second), so it trails behind whenever the view turns. That is the original's doing
 *    and stays unless smooth motion is on, which shows the target moving on every video
 *    frame: then the marker is put exactly on the target and moves with it.
 *
 * On exit from such a routine the packets it wrote are noted with where the target is and
 * where it was in the previous picture; the GPU asks for that when it draws them. */
#include <math.h>
#include "hw.h"

typedef struct {
    uint32_t lo, hi;       /* its packets */
    uint32_t key;          /* whose marker it is */
    int32_t world[3];
    int at;                /* vblank count */
    int mx, my;            /* where the game drew its centre */
    float x, y;            /* where that should be */
    float dx, dy;          /* from there to its place in the previous picture */
    int narrow;
} Mark;
#define MARKS 64           /* a few pictures of them */
static Mark marks[MARKS];
static int next_mark, now;

static struct { uint32_t key, vec, start; int smoothed; } cur;

static uint32_t alloc_at(uint32_t ptr) { return mem_r32(mem_r32(ptr) + 8) & (PSX_RAM_SPAN - 1); }

/* Where the game's calculation puts a point: whole units, then whole pixels from the
 * screen's centre. ex, ey: the same without rounding. 0: behind the camera. */
static int project(Cpu *c, const int32_t w[3], int *sx, int *sy, float *ex, float *ey) {
    const uint32_t *C = c->gte_c;
    int64_t m[3];
    for (int i = 0; i < 3; i++) {
        m[i] = (int64_t)(int32_t)C[5 + i] * 4096;
        for (int k = 0; k < 3; k++) {
            uint32_t e = C[(i * 3 + k) / 2];
            m[i] += (int64_t)(int16_t)((i * 3 + k) & 1 ? e >> 16 : e) * w[k];
        }
    }
    int h = (int)(C[26] & 0xFFFF);
    int32_t z = (int32_t)(m[2] >> 12);
    if (z <= 0 || !h) return 0;
    *sx = (int32_t)(m[0] >> 12) * h / z;
    *sy = (int32_t)(m[1] >> 12) * h / z;
    *ex = (float)((double)m[0] * h / (double)m[2]);
    *ey = (float)((double)m[1] * h / (double)m[2]);
    return abs(*sx) < 1024 && abs(*sy) < 1024;
}

static void read_vec(uint32_t a, int32_t w[3]) { for (int i = 0; i < 3; i++) w[i] = (int16_t)mem_r16(a + 2 * (uint32_t)i); }

/* key: its record; vec: the target's position; smoothed: the record keeps the trailing
 * place on the screen (+0xC, +0xE); alloc: the pointer to the packet allocator. */
void marker_begin(Cpu *c, uint32_t key, uint32_t vec, int smoothed, uint32_t alloc) {
    cur.key = key; cur.vec = vec; cur.smoothed = smoothed;
    cur.start = alloc ? alloc_at(alloc) : 0;
    int32_t w[3];
    int sx, sy;
    float ex, ey;
    if (!smoothed || !g_interp_on || !mem_r32(key)) return;
    read_vec(vec, w);
    if (!project(c, w, &sx, &sy, &ex, &ey)) return;
    mem_w16(key + 0xC, (uint32_t)sx);   /* already there: nothing left to catch up */
    mem_w16(key + 0xE, (uint32_t)sy);
}

void marker_end(Cpu *c, uint32_t alloc) {
    uint32_t end = cur.start && alloc ? alloc_at(alloc) : 0;
    if (end <= cur.start) return;       /* nothing drawn */
    Mark m = {cur.start, end, cur.key};
    float ex, ey;
    read_vec(cur.vec, m.world);
    if (!project(c, m.world, &m.mx, &m.my, &ex, &ey)) return;
    if (cur.smoothed) { m.mx = (int16_t)mem_r16(cur.key + 0xC); m.my = (int16_t)mem_r16(cur.key + 0xE); }
    if (!g_interp_on) { ex = (float)m.mx; ey = (float)m.my; }
    /* the screen's centre: engine 208 (two players) draws half-size views */
    int half = (c->gte_c[26] & 0xFFFF) < 240, cx = half ? 79 : 160, cy = half ? 60 : (GI->pal ? 128 : 120);
    m.narrow = g_ws_now;
    m.x = (float)cx + (m.narrow ? ex * 0.75f : ex);
    m.y = (float)cy + ey;
    m.mx += cx; m.my += cy;
    m.at = now;
    if (g_interp_on) {
        const Mark *p = NULL;
        for (int i = 0; i < MARKS; i++)
            if (marks[i].hi && marks[i].key == m.key && marks[i].narrow == m.narrow && now - marks[i].at <= 5 && (!p || marks[i].at > p->at)) p = &marks[i];
        if (p) {
            float dx = p->x - m.x, dy = p->y - m.y;
            int far = 0;                /* another target */
            for (int i = 0; i < 3; i++) far |= abs(p->world[i] - m.world[i]) > 1000;
            if (!far && dx * dx + dy * dy < 64.0f * 64.0f) { m.dx = dx; m.dy = dy; }   /* (interp.c LIMIT) */
        }
    }
    marks[next_mark] = m;
    next_mark = (next_mark + 1) % MARKS;
}

void marker_vblank(void) { now++; }

/* Is this packet part of a marker that needs moving? *mx, *my: the game's centre; *x, *y:
 * the right one; *dx, *dy: from there to the previous picture's (all native pixels, before
 * the drawing offset); *narrow: 3/4 as wide. */
int marker_at(uint32_t pkt, int *mx, int *my, float *x, float *y, float *dx, float *dy, int *narrow) {
    pkt &= PSX_RAM_SPAN - 1;
    const Mark *m = NULL;
    for (int i = 0; i < MARKS; i++)
        if (pkt >= marks[i].lo && pkt < marks[i].hi && now - marks[i].at <= 4 && (!m || marks[i].at > m->at)) m = &marks[i];
    if (!m || (!m->narrow && m->x == (float)m->mx && m->y == (float)m->my && m->dx == 0 && m->dy == 0)) return 0;
    *mx = m->mx; *my = m->my; *x = m->x; *y = m->y; *dx = m->dx; *dy = m->dy; *narrow = m->narrow;
    return 1;
}
