/* GPU: GP0/GP1 command processing and a software rasteriser into 1024x512
 * 15-bit VRAM. Display output is handed to the host layer at vblank. */
#include <stdio.h>
#include "hw.h"

#include <stdlib.h>
#include <string.h>

uint16_t vram[512][1024];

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
static uint32_t cmd[64];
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

static inline void plot(int x, int y, uint16_t c, int semi, int semi_mode) {
    if (x < g.da_x1 || x > g.da_x2 || y < g.da_y1 || y > g.da_y2) return;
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

typedef struct { int x, y, r, g, b, u, v; } Vtx;

typedef struct {
    int shaded, textured, raw, semi, semi_mode;
    int tpx, tpy, depth, clut_x, clut_y;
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

/* ---- primitives ------------------------------------------------------------------ */

static inline int sx11(uint32_t v) { return ((int)(v << 21)) >> 21; } /* signed 11-bit */

static Vtx vtx_xy(uint32_t w) {
    Vtx v = {0};
    v.x = sx11(w & 0xFFFF) + g.off_x;
    v.y = sx11(w >> 16) + g.off_y;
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

static void polygon(void) {
    uint32_t op = cmd[0] >> 24;
    if (g_hide_logo_shadow && is_logo_shadow()) return;
    int quad = op & 8, shaded = op & 0x10, textured = op & 4;
    int n = quad ? 4 : 3;
    Prim p = {shaded, textured, op & 1, op & 2, g.semi, 0, 0, 0, 0, 0};
    Vtx v[4];
    int i = 0;
    uint32_t color = cmd[i++] & 0xFFFFFF;
    for (int k = 0; k < n; k++) {
        if (k > 0 && shaded) color = cmd[i++] & 0xFFFFFF;
        v[k] = vtx_xy(cmd[i++]);
        set_color(&v[k], color);
        if (textured) {
            uint32_t uv = cmd[i++];
            v[k].u = uv & 255; v[k].v = (uv >> 8) & 255;
            if (k == 0) { p.clut_x = ((uv >> 16) & 63) * 16; p.clut_y = (uv >> 22) & 511; }
            if (k == 1) set_texpage(uv >> 16);
        }
    }
    if (textured) { p.tpx = g.tp_x; p.tpy = g.tp_y; p.depth = g.depth; p.semi_mode = g.semi; }
    if (textured && !shaded && p.raw) { /* raw texture ignores colour */ }
    if (textured && !p.raw && !shaded) { for (int k = 1; k < n; k++) set_color(&v[k], cmd[0] & 0xFFFFFF); }
    triangle(v[0], v[1], v[2], &p);
    if (quad) triangle(v[1], v[2], v[3], &p);
}

static void line(Vtx a, Vtx b, int shaded, int semi) {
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
}

static void fill(void) {
    uint16_t c = rgb15(cmd[0] & 255, (cmd[0] >> 8) & 255, (cmd[0] >> 16) & 255);
    int x0 = cmd[1] & 0x3F0, y0 = (cmd[1] >> 16) & 0x1FF;
    int w = ((cmd[2] & 0x3FF) + 15) & ~15, h = (cmd[2] >> 16) & 0x1FF;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) *pix(x0 + x, y0 + y) = c;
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
static int tl_frame, tl_at = -2;
static void exec(void) {
    uint32_t op = cmd[0] >> 24;
    if (tl_at == -2) { const char *e = getenv("AC_GPULOG"); tl_at = e ? atoi(e) : -1; }
    if (tl_frame == tl_at) { fprintf(stderr, "[gp0] tp=%d,%d d=%d s=%d tw=%d,%d,%d,%d da=%d,%d-%d,%d off=%d,%d |", g.tp_x, g.tp_y, g.depth, g.semi, g.tw_mask_x, g.tw_mask_y, g.tw_off_x, g.tw_off_y, g.da_x1, g.da_y1, g.da_x2, g.da_y2, g.off_x, g.off_y); for (int k = 0; k < cmd_len; k++) fprintf(stderr, " %08X", cmd[k]); fprintf(stderr, "\n"); }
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
    case 0xE3: g.da_x1 = cmd[0] & 1023; g.da_y1 = (cmd[0] >> 10) & 511; break;
    case 0xE4: g.da_x2 = cmd[0] & 1023; g.da_y2 = (cmd[0] >> 10) & 511; break;
    case 0xE5: g.off_x = sx11(cmd[0]); g.off_y = sx11(cmd[0] >> 11); break;
    case 0xE6: g.mask_set = cmd[0] & 1; g.mask_check = (cmd[0] >> 1) & 1; break;
    default: break; /* 0x00/0x01/unknown: no-op */
    }
}

static void xfer_pixel(uint16_t p) {
    uint16_t *d = pix(xfer_in.x + xfer_in.cx, xfer_in.y + xfer_in.cy);
    if (!(g.mask_check && (*d & 0x8000))) *d = p | (g.mask_set ? 0x8000 : 0);
    if (++xfer_in.cx == xfer_in.w) { xfer_in.cx = 0; if (++xfer_in.cy == xfer_in.h) xfer_in.active = 0; }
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

static void gp1(uint32_t w) {
    if (((w >> 24) & 0x3F) >= 3) TRACE("[gpu] GP1 %08X\n", w);
    uint32_t op = (w >> 24) & 0x3F;
    switch (op) {
    case 0x00:
        memset(&g, 0, sizeof g);
        g.disp_enabled = 0; g.pal = 1; g.da_x2 = 1023; g.da_y2 = 511;
        g.h1 = 0x260; g.h2 = 0xC60; g.v1 = 0x23; g.v2 = 0x123; /* PAL defaults */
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
    uint64_t line = (sys_now() / CYCLES_PER_LINE) % PAL_LINES;
    s |= (uint32_t)(g.interlace ? (g.field & 1) : (line & 1)) << 31;
    return s;
}

void gpu_write(uint32_t addr, uint32_t v) {
    if (addr & 4) gp1(v); else gpu_gp0(v);
}

int gpu_field(void) { return g.field; }

/* ---- display ------------------------------------------------------------------------ */

void host_present(const uint16_t *vram_base, const int *rows, int x, int x_skip, int x_count,
                  int w, int h, int rgb24, int enabled);

/* The picture a TV shows: the standard PAL window is lines 23h-123h and video
 * clocks 260h-C60h. The display ranges (GP1 06h/07h) place the VRAM image in
 * that window; lines and columns outside the ranges are black. */
#define VIS_LINE0 0x23
#define VIS_CLK0 0x260
void gpu_vblank(void) {
    if (tl_frame == tl_at) { FILE *f = fopen("build/vram.bin", "wb"); if (f) { fwrite(vram, 1, sizeof vram, f); fclose(f); } }
    tl_frame++;
    g.field ^= 1;
    static const int widths[8] = {256, 320, 512, 640, 368, 384, 368, 384};
    static const int dividers[8] = {10, 8, 5, 4, 7, 7, 7, 7};
    int w = widths[g.hres & 7], div = dividers[g.hres & 7];
    int inter = g.vres && g.interlace, h = inter ? 512 : 256;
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
    host_present(&vram[0][0], rows, x, skip, count, w, h, g.rgb24, g.disp_enabled);
}

void gpu_init(void) { gp1(0); }
