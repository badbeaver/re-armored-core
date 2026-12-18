/* Widescreen HUD: keep the cockpit HUD's proportions when the picture is shown 16:9.
 *
 * The widescreen hack narrows the 3D (GTE projection) to 3/4 and the host shows
 * the 4:3 frame stretched to 16:9, so 2D drawing comes out 4/3 too wide. The HUD
 * routines (hooks "hud", "hudmsg" and "hudmid", entry and exit) write its GPU packets one after another
 * from the game's packet allocator; on exit they are read back, grouped into
 * elements (packets whose rectangles overlap), and each element is given an anchor
 * by where its centre is: the left third keeps its left edge's place relative to
 * the left of the screen, the right third relative to the right, the middle
 * relative to the centre. When the GPU draws those packets it narrows x around
 * the anchor by 3/4 (in hi-res pixels, so nothing is lost above 1x). The packets
 * in RAM are not changed.
 */
#include <stdint.h>
#include <string.h>
#include "hw.h"

#define MAX_PKTS 512
typedef struct {
    uint32_t lo, hi;               /* address range of the packets */
    int n, age;
    uint32_t addr[MAX_PKTS];
    int16_t anchor[MAX_PKTS];      /* screen x (before the drawing offset) */
} HudList;
#define LISTS 16                 /* a few frames of HUD, message and caption passes */
static HudList lists[LISTS];
static int next_list;
static uint32_t alloc_ptr_addr, start;
static int centre;               /* this pass: everything goes by the centre */
static int since_hud = 1000;     /* vblanks since the HUD routine last ran */

typedef struct { int x0, y0, x1, y1; } Box;

static uint32_t cur_alloc(void) { return mem_r32(mem_r32(alloc_ptr_addr) + 8) & (PSX_RAM_SPAN - 1); }

void wshud_begin(uint32_t alloc_ptr) {
    if (start) wshud_end();        /* the HUD, called by a routine with a pass of its own */
    alloc_ptr_addr = alloc_ptr;
    since_hud = 0;
    start = g_ws_now ? cur_alloc() : 0;
    centre = 0;
}

/* After wshud_begin (hook "hudmid"): captions spread over the middle, letter by letter, which
 * the thirds would pull apart, and labels the game places over an AC as in a 4:3 picture.
 * Whatever fills the width (fades) is left alone. */
void wshud_centre(void) { centre = 1; }

static int sx11(uint32_t v) { v &= 0x7FF; return v >= 0x400 ? (int)v - 0x800 : (int)v; }

/* The bounding box of the drawing commands in one packet; 0 if none. */
static int packet_box(uint32_t p, uint32_t len, Box *b) {
    int found = 0;
    b->x0 = b->y0 = 1 << 20; b->x1 = b->y1 = -(1 << 20);
#define ADD(w) do { int x_ = sx11(w), y_ = sx11((w) >> 16); \
        if (x_ < b->x0) b->x0 = x_; if (x_ > b->x1) b->x1 = x_; \
        if (y_ < b->y0) b->y0 = y_; if (y_ > b->y1) b->y1 = y_; found = 1; } while (0)
    uint32_t i = 0;
    while (i < len) {
        uint32_t c0 = mem_r32(p + 4 + 4 * i), op = c0 >> 24, n;
        if (op >= 0x20 && op < 0x40) {
            int verts = (op & 8) ? 4 : 3, tex = (op & 4) ? 1 : 0, sh = (op & 0x10) ? 1 : 0;
            n = sh ? (uint32_t)(verts * (2 + tex)) : (uint32_t)(1 + verts * (1 + tex));
            if (i + n > len) break;
            for (int k = 0; k < verts; k++) {
                uint32_t idx = sh ? 1 + (uint32_t)(k * (2 + tex)) : 1 + (uint32_t)(k * (1 + tex));
                ADD(mem_r32(p + 4 + 4 * (i + idx)));
            }
        } else if (op >= 0x60 && op < 0x80) {
            int tex = (op & 4) ? 1 : 0, sz = (op >> 3) & 3;
            n = 2 + tex + (sz == 0);
            if (i + n > len) break;
            uint32_t xy = mem_r32(p + 4 + 4 * (i + 1));
            int w = sz == 1 ? 1 : sz == 2 ? 8 : sz == 3 ? 16 : (int)(mem_r32(p + 4 + 4 * (i + 2 + tex)) & 0x3FF);
            int h = sz == 1 ? 1 : sz == 2 ? 8 : sz == 3 ? 16 : (int)((mem_r32(p + 4 + 4 * (i + 2 + tex)) >> 16) & 0x1FF);
            ADD(xy);
            ADD((uint32_t)((sx11(xy) + w - 1) & 0x7FF) | ((uint32_t)((sx11(xy >> 16) + h - 1) & 0x7FF) << 16));
        } else if (op >= 0x40 && op < 0x60) {
            int sh = (op & 0x10) ? 1 : 0;
            if (op & 8) {                            /* polyline (the radar's view square, blips) */
                uint32_t j = i + 1;
                while (j < len) {
                    uint32_t w = mem_r32(p + 4 + 4 * j);
                    if (j > i + 1 && (w & 0xF000F000u) == 0x50005000u) { j++; break; }
                    ADD(w);
                    j += 1 + (uint32_t)sh;               /* xy, then the next vertex's colour */
                }
                i = j;
                continue;
            }
            n = sh ? 4 : 3;
            if (i + n > len) break;
            ADD(mem_r32(p + 4 + 4 * (i + 1)));
            ADD(mem_r32(p + 4 + 4 * (i + n - 1)));
        } else if (op == 0x02) n = 3;                /* fill: not narrowed (left as drawn) */
        else if (op >= 0x80) break;                  /* copies, uploads: nothing to narrow */
        else n = 1;                                  /* settings (E1-E6), nops */
        i += n;
    }
#undef ADD
    return found;
}

static int find(int *parent, int i) { while (parent[i] != i) i = parent[i] = parent[parent[i]]; return i; }

void wshud_end(void) {
    if (!start || !g_ws_now) { start = 0; return; }
    uint32_t end = cur_alloc();
    HudList *L = &lists[next_list];
    next_list = (next_list + 1) % LISTS;
    int w = gpu_display_width();
    L->n = 0; L->age = 0; L->lo = start; L->hi = end;
    static Box box[MAX_PKTS];
    static int parent[MAX_PKTS];
    for (uint32_t p = start; p < end && L->n < MAX_PKTS;) {
        uint32_t len = mem_r32(p) >> 24;
        Box b;
        if (packet_box(p, len, &b) && !(centre && b.x1 - b.x0 >= w - 1)) { L->addr[L->n] = p; box[L->n] = b; parent[L->n] = L->n; L->n++; }
        p += 4 + 4 * len;
    }
    start = 0;
    /* elements: packets whose boxes overlap (just touching is not enough: the energy
     * number, compass and timer meet edge to edge). Splitting an element is harmless
     * as long as its parts get the same anchor; joining two is not. */
    for (int i = 0; i < L->n; i++)
        for (int j = i + 1; j < L->n; j++) {
            Box *a = &box[i], *b = &box[j];
            if (a->x0 < b->x1 && b->x0 < a->x1 && a->y0 < b->y1 && b->y0 < a->y1) {
                int ri = find(parent, i), rj = find(parent, j);
                if (ri != rj) parent[ri] = rj;
            }
        }
    static Box elem[MAX_PKTS];
    for (int i = 0; i < L->n; i++) elem[i] = (Box){1 << 20, 0, -(1 << 20), 0};
    for (int i = 0; i < L->n; i++) {
        Box *e = &elem[find(parent, i)];
        if (box[i].x0 < e->x0) e->x0 = box[i].x0;
        if (box[i].x1 > e->x1) e->x1 = box[i].x1;
    }
    for (int i = 0; i < L->n; i++) {
        Box *e = &elem[find(parent, i)];
        int cx2 = e->x0 + e->x1;                     /* twice the centre */
        L->anchor[i] = (int16_t)(centre ? w / 2 : cx2 * 3 < w * 2 ? 0 : cx2 * 3 > w * 4 ? w : w / 2);
    }
}

void wshud_vblank(void) { for (int k = 0; k < LISTS; k++) lists[k].age++; if (since_hud < 1000) since_hud++; }

/* The mission HUD was drawn lately: also true on the pause screen, where the ACs
 * are not updated. */
int wshud_recent(void) { return since_hud < 10; }

/* A command sent straight to the GPU (hook "drawprim", 0 on exit): the word PAUSE, a single
 * polygon on the stack. In the middle, so by the centre; what fills the width stays. */
static int prim, prim_anchor;
void wshud_prim(uint32_t pkt) {
    Box b;
    int w = gpu_display_width();
    prim = pkt && g_ws_now && packet_box(pkt, mem_r32(pkt) >> 24, &b) && b.x1 - b.x0 < w - 1;
    prim_anchor = w / 2;
}

int wshud_anchor(uint32_t pkt, int *anchor) {
    if (!pkt) { *anchor = prim_anchor; return prim; }
    pkt &= PSX_RAM_SPAN - 1;
    /* the newest pass whose packets cover this address (buffers get reused) */
    HudList *L = NULL;
    for (int k = 0; k < LISTS; k++) {
        HudList *c = &lists[k];
        if (c->age <= 3 && pkt >= c->lo && pkt < c->hi && (!L || c->age < L->age)) L = c;
    }
    if (!L) return 0;
    int lo = 0, hi = L->n - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (L->addr[m] == pkt) { *anchor = L->anchor[m]; return 1; }
        if (L->addr[m] < pkt) lo = m + 1; else hi = m - 1;
    }
    return 0;
}
