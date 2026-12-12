/* GTE (geometry transformation engine, COP2): registers and the full command set.
 *
 * Written from the public hardware documentation (psx-spx). Results, flags and
 * saturation follow the hardware, including its known quirks (IR3 flag in RTPS,
 * the buggy far-colour MVMVA, the "garbage" matrix 3, the UNR divider), because
 * game code depends on exact values (e.g. NCLIP sign, OTZ ordering).
 *
 * Data registers (gte_d): 0 VXY0 1 VZ0 2 VXY1 3 VZ1 4 VXY2 5 VZ2 6 RGBC 7 OTZ
 *   8 IR0 9-11 IR1-3 12-14 SXY0-2 15 SXYP 16-19 SZ0-3 20-22 RGB0-2 23 RES1
 *   24 MAC0 25-27 MAC1-3 28 IRGB 29 ORGB 30 LZCS 31 LZCR
 * Control registers (gte_c): 0-4 RT 5-7 TR 8-12 L 13-15 BK 16-20 LR 21-23 FC
 *   24 OFX 25 OFY 26 H 27 DQA 28 DQB 29 ZSF3 30 ZSF4 31 FLAG */
#include "hw.h"
#include <math.h>

#define D (c->gte_d)
#define C (c->gte_c)

/* ---- register helpers ---------------------------------------------------------- */

static inline int32_t lo16(uint32_t v) { return (int16_t)(v & 0xFFFF); }
static inline int32_t hi16(uint32_t v) { return (int16_t)(v >> 16); }

static inline int32_t vx(Cpu *c, int n) { return lo16(D[n * 2]); }
static inline int32_t vy(Cpu *c, int n) { return hi16(D[n * 2]); }
static inline int32_t vz(Cpu *c, int n) { return lo16(D[n * 2 + 1]); }

static inline int32_t ir(Cpu *c, int n) { return lo16(D[8 + n]); }      /* IR0..IR3 */
static inline void set_ir(Cpu *c, int n, int32_t v) { D[8 + n] = (uint32_t)(v & 0xFFFF); }
static inline int32_t mac(Cpu *c, int n) { return (int32_t)D[24 + n]; } /* MAC0..MAC3 */

/* Matrix element (row r, column k, 0-based) of the 3x3 matrix starting at control reg base. */
static inline int32_t mat(Cpu *c, int base, int r, int k) {
    int i = r * 3 + k;
    uint32_t w = C[base + i / 2];
    return (i & 1) ? hi16(w) : lo16(w);
}

static inline int32_t sx(Cpu *c, int n) { return lo16(D[12 + n]); }
static inline int32_t sy(Cpu *c, int n) { return hi16(D[12 + n]); }
static inline uint32_t sz(Cpu *c, int n) { return D[16 + n] & 0xFFFF; }

/* ---- flags and saturation --------------------------------------------------------- */

static uint32_t flag;

static inline int64_t check_mac(int n, int64_t v) {  /* 44-bit overflow on MAC1..3 */
    if (v > 0x7FFFFFFFFFFLL) flag |= 1u << (31 - n);       /* 30, 29, 28 */
    else if (v < -0x80000000000LL) flag |= 1u << (28 - n); /* 27, 26, 25 */
    return (v << 20) >> 20;                                 /* wrap to 44 bits */
}

static inline int64_t check_mac0(int64_t v) {
    if (v > 0x7FFFFFFFLL) flag |= 1u << 16;
    else if (v < -0x80000000LL) flag |= 1u << 15;
    return v;
}

static inline int32_t lim_ir(int n, int32_t v, int lm) {  /* IR1..3 */
    int32_t lo = lm ? 0 : -0x8000;
    if (v < lo) { flag |= 1u << (25 - n); return lo; }
    if (v > 0x7FFF) { flag |= 1u << (25 - n); return 0x7FFF; }
    return v;
}

static inline uint32_t lim_color(int n, int32_t v) {  /* n = 1..3 -> R,G,B */
    if (v < 0) { flag |= 1u << (22 - n); return 0; }
    if (v > 0xFF) { flag |= 1u << (22 - n); return 0xFF; }
    return (uint32_t)v;
}

static inline uint32_t lim_sz(int64_t v) {
    if (v < 0) { flag |= 1u << 18; return 0; }
    if (v > 0xFFFF) { flag |= 1u << 18; return 0xFFFF; }
    return (uint32_t)v;
}

static inline int32_t lim_sxy(int bit, int64_t v) {
    if (v < -0x400) { flag |= 1u << bit; return -0x400; }
    if (v > 0x3FF) { flag |= 1u << bit; return 0x3FF; }
    return (int32_t)v;
}

static inline int32_t lim_ir0(int64_t v) {
    if (v < 0) { flag |= 1u << 12; return 0; }
    if (v > 0x1000) { flag |= 1u << 12; return 0x1000; }
    return (int32_t)v;
}

/* ---- common steps ------------------------------------------------------------------ */

static int sf_shift, lm_flag;

/* MACn = value >> shift (value already overflow-checked), IRn = saturated MACn. */
static inline void set_mac_ir(Cpu *c, int n, int64_t v) {
    int32_t m = (int32_t)(v >> sf_shift);
    D[24 + n] = (uint32_t)m;
    set_ir(c, n, lim_ir(n, m, lm_flag));
}

static void push_color(Cpu *c) {
    uint32_t code = D[6] & 0xFF000000u;
    D[20] = D[21];
    D[21] = D[22];
    D[22] = code | (lim_color(3, mac(c, 3) >> 4) << 16) | (lim_color(2, mac(c, 2) >> 4) << 8) | lim_color(1, mac(c, 1) >> 4);
}

static void push_sz(Cpu *c, uint32_t v) {
    D[16] = D[17]; D[17] = D[18]; D[18] = D[19]; D[19] = v;
}

/* Sub-pixel positions: rtp() reports the exact 16.16 position of every vertex to
 * interp.c and gets a tag for it, which travels with the screen-coordinate word
 * (recomp.h). The hi-res renderer finds polygon vertices by it, and NCLIP uses it so
 * tiny far-away triangles aren't culled by rounding. (Looking positions up by the
 * word alone, as before, confuses vertices that share a pixel.) */
static int prec_on;            /* g_subpixel and rendering above 1x, this frame */
void gte_precise_frame(void) { prec_on = g_subpixel && gpu_scale() > 1; }
int gte_precise_xy(uint32_t word, uint32_t tag, int32_t *x, int32_t *y) {
    return prec_on && interp_exact(word, tag, x, y);
}
static uint32_t dt[3];         /* tags of SXY0-2 */

/* Vertex identity (for frame interpolation, interp.c): each projected vertex is
 * reported with a key naming the model vertex (where its input came from: the
 * address lwc2 loaded VXYn from, 0 if set otherwise; and its model coordinates)
 * and an instance number, which changes when the game loads a new rotation or
 * translation (one object, or one part of it). */
static uint32_t vsrc[3];        /* lwc2 address of VXY0-2 (0: written otherwise) */
static uint32_t inst_id = 1;
static int inst_used;           /* a vertex was projected with the current matrix */
static uint32_t report_vertex(Cpu *c, uint32_t word, uint32_t src, const int32_t v[3], int64_t x, int64_t y, int32_t unit) {
    if (x < -0x3FF0000 || x >= 0x3FF0000 || y < -0x3FF0000 || y >= 0x3FF0000) return 0;
    uint32_t key = src * 2654435761u ^ (uint32_t)v[0] * 73856093u ^ (uint32_t)v[1] * 19349663u ^ (uint32_t)v[2] * 83492791u;
    key ^= key >> 15; key *= 0x2C1B3C6Du; key ^= key >> 12;
    if (!key) key = 1;
    if (!inst_used && g_track) {
        int m[9];
        for (int i = 0; i < 9; i++) m[i] = mat(c, 0, i / 3, i % 3);
        int32_t t[3] = {(int32_t)C[5], (int32_t)C[6], (int32_t)C[7]};
        interp_instance(inst_id, m, t, C[26] & 0xFFFF, (int32_t)C[24], (int32_t)C[25], g_ws_now ? 0.75f : 1.0f, src, v);
    }
    inst_used = 1;
    return interp_projected(word, key, inst_id, (int32_t)x, (int32_t)y, unit);
}

static void push_sxy(Cpu *c, int32_t x, int32_t y) {
    D[12] = D[13]; D[13] = D[14];
    dt[0] = dt[1]; dt[1] = dt[2]; dt[2] = 0;
    D[14] = ((uint32_t)y << 16) | ((uint32_t)x & 0xFFFF);
}

/* res = TR/BK/FC(<<12) + M * v, per row, with 44-bit checks after each add. */
static void mat_vec(Cpu *c, int mbase, const int32_t t[3], const int32_t v[3], int64_t out[3]) {
    for (int r = 0; r < 3; r++) {
        int64_t acc = (int64_t)t[r] << 12;
        acc = check_mac(r + 1, acc + (int64_t)mat(c, mbase, r, 0) * v[0]);
        acc = check_mac(r + 1, acc + (int64_t)mat(c, mbase, r, 1) * v[1]);
        acc = check_mac(r + 1, acc + (int64_t)mat(c, mbase, r, 2) * v[2]);
        out[r] = acc;
    }
}

static const int32_t ZERO3[3] = {0, 0, 0};

/* ---- UNR division (H / SZ3), as the hardware does it -------------------------------- */

static uint8_t unr_table[257];

static void init_unr_table(void) {
    for (int i = 0; i < 257; i++) {
        int v = (0x40000 / (i + 0x100) + 1) / 2 - 0x101;
        unr_table[i] = (uint8_t)(v < 0 ? 0 : v);
    }
}

static uint32_t unr_divide(uint32_t h, uint32_t z) {
    if (h >= z * 2) { flag |= 1u << 17; return 0x1FFFF; }
    int shift = 0;
    while (shift < 16 && !(z & (0x8000u >> shift))) shift++;
    uint64_t n = (uint64_t)h << shift;
    uint32_t d = z << shift;
    uint32_t u = unr_table[(d - 0x7FC0) >> 7] + 0x101;
    d = (uint32_t)((0x2000080 - (uint64_t)d * u) >> 8);
    d = (uint32_t)((0x0000080 + (uint64_t)d * u) >> 8);
    uint64_t q = (n * d + 0x8000) >> 16;
    return q > 0x1FFFF ? 0x1FFFF : (uint32_t)q;
}

/* ---- commands ---------------------------------------------------------------------- */

static void rtp(Cpu *c, int n, int last) {
    int32_t tr[3] = {(int32_t)C[5], (int32_t)C[6], (int32_t)C[7]};
    int32_t v[3] = {vx(c, n), vy(c, n), vz(c, n)};
    int64_t res[3];
    mat_vec(c, 0, tr, v, res);
    set_mac_ir(c, 1, res[0]);
    set_mac_ir(c, 2, res[1]);
    /* IR3: saturated from MAC3, but with sf=0 its flag follows MAC3 >> 12. */
    int32_t m3 = (int32_t)(res[2] >> sf_shift);
    D[27] = (uint32_t)m3;
    {
        int32_t lo = lm_flag ? 0 : -0x8000;
        int32_t v3 = m3 < lo ? lo : (m3 > 0x7FFF ? 0x7FFF : m3);
        int32_t t = (int32_t)(res[2] >> 12);
        if (t < -0x8000 || t > 0x7FFF) flag |= 1u << 22;
        set_ir(c, 3, v3);
    }
    push_sz(c, lim_sz(res[2] >> 12));
    uint32_t div = unr_divide(C[26] & 0xFFFF, sz(c, 3));
    /* Widescreen hack: projected X is narrowed to 3/4 around the screen centre,
     * and the host shows the picture 16:9, so 3D keeps its proportions. Only
     * while a mission runs (ACs being updated): menus draw their boxes through
     * the GTE too, and would be squeezed away from their text. */
    int64_t px = (int64_t)div * ir(c, 1);
    if (g_ws_now) px = px * 3 / 4;
    int64_t x = check_mac0(px + (int32_t)C[24]);
    int64_t y = check_mac0((int64_t)div * ir(c, 2) + (int32_t)C[25]);
    push_sxy(c, lim_sxy(14, x >> 16), lim_sxy(13, y >> 16));
    if (prec_on || g_track) {
        /* The position without the GTE's rounding: it divides whole units, and near the
         * camera one unit is several pixels. unit: that size (16.16 pixels). */
        int64_t ex = x, ey = y;
        int32_t unit = 0;
        double zz = (double)res[2] / 4096.0, h = (double)(C[26] & 0xFFFF);
        if (sf_shift == 12 && zz * 2 > h && zz < 65535.0) {
            double f = h / zz, dx = (double)res[0] / 4096.0 * f, dy = (double)res[1] / 4096.0 * f;
            if (g_ws_now) dx *= 0.75;
            unit = (int32_t)(f * 65536.0);
            double tx = dx * 65536.0 + (int32_t)C[24], ty = dy * 65536.0 + (int32_t)C[25];
            /* not where the GTE clamped something */
            if (fabs(tx - (double)x) <= unit * 1.5 + 65536.0 && fabs(ty - (double)y) <= unit * 1.5 + 65536.0) { ex = (int64_t)tx; ey = (int64_t)ty; }
        }
        dt[2] = report_vertex(c, D[14], vsrc[n], v, ex, ey, unit);
    }
    D[24] = (uint32_t)(int32_t)y;
    if (last) {
        int64_t m0 = check_mac0((int64_t)div * lo16(C[27]) + (int32_t)C[28]);
        D[24] = (uint32_t)(int32_t)m0;
        set_ir(c, 0, lim_ir0(m0 >> 12));
    }
}

static int nocull_once, machine_next;
void gte_machine_next(void) { machine_next = 1; }
/* The model being drawn is one the game counts as distant (set by the lod hook).
 * Only those are drawn two-sided: there is no depth buffer, so on near models the
 * back faces could be sorted in front of the faces that should hide them. */
static int far_object;
void gte_nocull_next(void) { nocull_once = 1; }
void gte_far_object(int far) { far_object = far; }

static void nclip_body(Cpu *c);
static void nclip(Cpu *c) {
    nclip_body(c);
    if (machine_next) { machine_next = 0; for (int i = 0; i < 3; i++) interp_mark_machine(dt[i]); }
    if (nocull_once) {
        nocull_once = 0;
        int32_t v = (int32_t)D[24];
        if (v < 0 && far_object) D[24] = (uint32_t)(v == INT32_MIN ? INT32_MAX : -v);
    }
}
static void nclip_body(Cpu *c) {
    int32_t px[3], py[3];
    if (prec_on && gte_precise_xy(D[12], dt[0], &px[0], &py[0]) && gte_precise_xy(D[13], dt[1], &px[1], &py[1]) &&
        gte_precise_xy(D[14], dt[2], &px[2], &py[2])) {
        /* the same sum with exact positions; games test its sign */
        double x0 = px[0] / 65536.0, y0 = py[0] / 65536.0, x1 = px[1] / 65536.0, y1 = py[1] / 65536.0;
        double x2 = px[2] / 65536.0, y2 = py[2] / 65536.0;
        double v = x0 * y1 + x1 * y2 + x2 * y0 - x0 * y2 - x1 * y0 - x2 * y1;
        int64_t iv = v > 0 ? (int64_t)ceil(v) : v < 0 ? (int64_t)floor(v) : 0;
        D[24] = (uint32_t)(int32_t)check_mac0(iv);
        return;
    }
    int64_t v = (int64_t)sx(c, 0) * sy(c, 1) + (int64_t)sx(c, 1) * sy(c, 2) + (int64_t)sx(c, 2) * sy(c, 0)
              - (int64_t)sx(c, 0) * sy(c, 2) - (int64_t)sx(c, 1) * sy(c, 0) - (int64_t)sx(c, 2) * sy(c, 1);
    D[24] = (uint32_t)(int32_t)check_mac0(v);
}

static void op_cross(Cpu *c) {
    int32_t d1 = lo16(C[0]), d2 = lo16(C[2]), d3 = lo16(C[4]);
    int32_t i1 = ir(c, 1), i2 = ir(c, 2), i3 = ir(c, 3);
    set_mac_ir(c, 1, check_mac(1, (int64_t)i3 * d2 - (int64_t)i2 * d3));
    set_mac_ir(c, 2, check_mac(2, (int64_t)i1 * d3 - (int64_t)i3 * d1));
    set_mac_ir(c, 3, check_mac(3, (int64_t)i2 * d1 - (int64_t)i1 * d2));
}

/* Depth cue: interpolate the (unshifted) MAC values towards the far colour by IR0. */
static void depth_cue(Cpu *c, const int64_t m[3]) {
    int32_t i0 = ir(c, 0);
    for (int n = 1; n <= 3; n++) {
        int64_t fc = (int64_t)(int32_t)C[20 + n] << 12;
        int64_t t = check_mac(n, fc - m[n - 1]);
        int32_t irv = lim_ir(n, (int32_t)(t >> sf_shift), 0);
        int64_t r = check_mac(n, (int64_t)irv * i0 + m[n - 1]);
        set_mac_ir(c, n, r);
    }
    push_color(c);
}

static void color_from_rgbc_ir(Cpu *c, int64_t m[3]) {  /* (RGBC.rgb * IR) << 4 */
    uint32_t rgbc = D[6];
    m[0] = check_mac(1, ((int64_t)(rgbc & 0xFF) * ir(c, 1)) << 4);
    m[1] = check_mac(2, ((int64_t)((rgbc >> 8) & 0xFF) * ir(c, 2)) << 4);
    m[2] = check_mac(3, ((int64_t)((rgbc >> 16) & 0xFF) * ir(c, 3)) << 4);
}

static void dpcs(Cpu *c, uint32_t rgb) {
    int64_t m[3] = {(int64_t)(rgb & 0xFF) << 16, (int64_t)((rgb >> 8) & 0xFF) << 16, (int64_t)((rgb >> 16) & 0xFF) << 16};
    depth_cue(c, m);
}

static void intpl(Cpu *c) {
    int64_t m[3] = {(int64_t)ir(c, 1) << 12, (int64_t)ir(c, 2) << 12, (int64_t)ir(c, 3) << 12};
    depth_cue(c, m);
}

static void dcpl(Cpu *c) {
    int64_t m[3];
    color_from_rgbc_ir(c, m);
    depth_cue(c, m);
}

static void light_normal(Cpu *c, int n) {  /* IR = L * V[n] */
    int32_t v[3] = {vx(c, n), vy(c, n), vz(c, n)};
    int64_t res[3];
    mat_vec(c, 8, ZERO3, v, res);
    for (int k = 0; k < 3; k++) set_mac_ir(c, k + 1, res[k]);
}

static void light_color(Cpu *c) {  /* IR = BK + LR * IR */
    int32_t bk[3] = {(int32_t)C[13], (int32_t)C[14], (int32_t)C[15]};
    int32_t v[3] = {ir(c, 1), ir(c, 2), ir(c, 3)};
    int64_t res[3];
    mat_vec(c, 16, bk, v, res);
    for (int k = 0; k < 3; k++) set_mac_ir(c, k + 1, res[k]);
}

static void ncs_tail(Cpu *c) { push_color(c); }  /* colour = IR as computed */

static void ncc_tail(Cpu *c) {
    int64_t m[3];
    color_from_rgbc_ir(c, m);
    for (int k = 0; k < 3; k++) set_mac_ir(c, k + 1, m[k]);
    push_color(c);
}

static void ncd_tail(Cpu *c) {
    int64_t m[3];
    color_from_rgbc_ir(c, m);
    depth_cue(c, m);
}

static void mvmva(Cpu *c, uint32_t op) {
    int mx = (op >> 17) & 3, vsel = (op >> 15) & 3, cv = (op >> 13) & 3;
    int32_t v[3];
    if (vsel < 3) { v[0] = vx(c, vsel); v[1] = vy(c, vsel); v[2] = vz(c, vsel); }
    else { v[0] = ir(c, 1); v[1] = ir(c, 2); v[2] = ir(c, 3); }
    int32_t m[3][3];
    if (mx == 3) {  /* hardware "garbage" matrix */
        int32_t r = (int32_t)(D[6] & 0xFF);
        m[0][0] = -(r << 4); m[0][1] = r << 4; m[0][2] = ir(c, 0);
        m[1][0] = m[1][1] = m[1][2] = lo16(C[1]);  /* RT13 */
        m[2][0] = m[2][1] = m[2][2] = lo16(C[2]);  /* RT22 */
    } else {
        int base = mx == 0 ? 0 : (mx == 1 ? 8 : 16);
        for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) m[r][k] = mat(c, base, r, k);
    }
    int32_t t[3] = {0, 0, 0};
    if (cv < 3) { int tb = cv == 0 ? 5 : (cv == 1 ? 13 : 21); t[0] = (int32_t)C[tb]; t[1] = (int32_t)C[tb + 1]; t[2] = (int32_t)C[tb + 2]; }
    for (int r = 0; r < 3; r++) {
        int64_t acc;
        if (cv == 2) {
            /* Far-colour translation is broken in hardware: the first term only sets flags. */
            int64_t first = check_mac(r + 1, ((int64_t)t[r] << 12) + (int64_t)m[r][0] * v[0]);
            lim_ir(r + 1, (int32_t)(first >> sf_shift), 0);
            acc = check_mac(r + 1, (int64_t)m[r][1] * v[1]);
            acc = check_mac(r + 1, acc + (int64_t)m[r][2] * v[2]);
        } else {
            acc = (int64_t)t[r] << 12;
            acc = check_mac(r + 1, acc + (int64_t)m[r][0] * v[0]);
            acc = check_mac(r + 1, acc + (int64_t)m[r][1] * v[1]);
            acc = check_mac(r + 1, acc + (int64_t)m[r][2] * v[2]);
        }
        set_mac_ir(c, r + 1, acc);
    }
}

static void sqr(Cpu *c) {
    for (int n = 1; n <= 3; n++) set_mac_ir(c, n, check_mac(n, (int64_t)ir(c, n) * ir(c, n)));
}

static void avsz(Cpu *c, int four) {
    int64_t v = four ? (int64_t)lo16(C[30]) * (sz(c, 0) + sz(c, 1) + sz(c, 2) + sz(c, 3))
                     : (int64_t)lo16(C[29]) * (sz(c, 1) + sz(c, 2) + sz(c, 3));
    v = check_mac0(v);
    D[24] = (uint32_t)(int32_t)v;
    D[7] = lim_sz(v >> 12);
}

static void gpf(Cpu *c) {
    for (int n = 1; n <= 3; n++) set_mac_ir(c, n, check_mac(n, (int64_t)ir(c, 0) * ir(c, n)));
    push_color(c);
}

static void gpl(Cpu *c) {
    for (int n = 1; n <= 3; n++) {
        int64_t base = (int64_t)mac(c, n) << sf_shift;
        set_mac_ir(c, n, check_mac(n, base + (int64_t)ir(c, 0) * ir(c, n)));
    }
    push_color(c);
}

void gte_cmd(Cpu *c, uint32_t op) {
    static int inited;
    if (!inited) { init_unr_table(); inited = 1; }
    flag = 0;
    sf_shift = (op & (1u << 19)) ? 12 : 0;
    lm_flag = (op >> 10) & 1;
    switch (op & 0x3F) {
    case 0x01: rtp(c, 0, 1); break;                                   /* RTPS */
    case 0x30: rtp(c, 0, 0); rtp(c, 1, 0); rtp(c, 2, 1); break;       /* RTPT */
    case 0x06: nclip(c); break;                                       /* NCLIP */
    case 0x0C: op_cross(c); break;                                    /* OP */
    case 0x10: dpcs(c, D[6]); break;                                  /* DPCS */
    case 0x2A: for (int i = 0; i < 3; i++) dpcs(c, D[20]); break;     /* DPCT */
    case 0x11: intpl(c); break;                                       /* INTPL */
    case 0x12: mvmva(c, op); break;                                   /* MVMVA */
    case 0x13: light_normal(c, 0); light_color(c); ncd_tail(c); break;/* NCDS */
    case 0x16: for (int i = 0; i < 3; i++) { light_normal(c, i); light_color(c); ncd_tail(c); } break; /* NCDT */
    case 0x14: light_color(c); ncd_tail(c); break;                    /* CDP */
    case 0x1B: light_normal(c, 0); light_color(c); ncc_tail(c); break;/* NCCS */
    case 0x3F: for (int i = 0; i < 3; i++) { light_normal(c, i); light_color(c); ncc_tail(c); } break; /* NCCT */
    case 0x1C: light_color(c); ncc_tail(c); break;                    /* CC */
    case 0x1E: light_normal(c, 0); light_color(c); ncs_tail(c); break;/* NCS */
    case 0x20: for (int i = 0; i < 3; i++) { light_normal(c, i); light_color(c); ncs_tail(c); } break; /* NCT */
    case 0x28: sqr(c); break;                                         /* SQR */
    case 0x29: dcpl(c); break;                                        /* DCPL */
    case 0x2D: avsz(c, 0); break;                                     /* AVSZ3 */
    case 0x2E: avsz(c, 1); break;                                     /* AVSZ4 */
    case 0x3D: gpf(c); break;                                         /* GPF */
    case 0x3E: gpl(c); break;                                         /* GPL */
    default: {
        static int warned[64];
        if (!warned[op & 63]++) fprintf(stderr, "[gte] unknown command %02X\n", op & 63);
    }
    }
    if (flag & 0x7F87E000u) flag |= 0x80000000u;
    C[31] = flag;
}

/* ---- register transfers ------------------------------------------------------------ */

static uint32_t irgb_from_ir(Cpu *c) {
    uint32_t out = 0;
    for (int n = 1; n <= 3; n++) {
        int32_t v = ir(c, n) >> 7;
        if (v < 0) v = 0;
        if (v > 0x1F) v = 0x1F;
        out |= (uint32_t)v << ((n - 1) * 5);
    }
    return out;
}

uint32_t gte_mfc2(Cpu *c, int reg) {
    switch (reg) {
    case 1: case 3: case 5: case 8: case 9: case 10: case 11:
        return (uint32_t)lo16(D[reg]);
    case 7: case 16: case 17: case 18: case 19:
        return D[reg] & 0xFFFF;
    case 15: return D[14];
    case 28: case 29: return irgb_from_ir(c);
    default: return D[reg];
    }
}

uint32_t gte_tag(Cpu *c, int reg) { (void)c; return dt[reg == 15 ? 2 : reg - 12]; }

void gte_mtc2t(Cpu *c, int reg, uint32_t v, uint32_t tag) {
    gte_mtc2(c, reg, v);
    if (reg == 15) { dt[0] = dt[1]; dt[1] = dt[2]; dt[2] = tag; }
    else dt[reg - 12] = tag;
}

void gte_mtc2(Cpu *c, int reg, uint32_t v) {
    if (reg == 0 || reg == 2 || reg == 4) vsrc[reg / 2] = 0;
    switch (reg) {
    case 15: D[12] = D[13]; D[13] = D[14]; D[14] = v; D[15] = v; break;
    case 28:
        D[28] = v & 0x7FFF;
        set_ir(c, 1, (int32_t)((v & 0x1F) << 7));
        set_ir(c, 2, (int32_t)(((v >> 5) & 0x1F) << 7));
        set_ir(c, 3, (int32_t)(((v >> 10) & 0x1F) << 7));
        break;
    case 29: break; /* ORGB is read-only */
    case 30: {
        D[30] = v;
        uint32_t x = (v & 0x80000000u) ? ~v : v;
        uint32_t n = 0;
        while (n < 32 && !(x & (0x80000000u >> n))) n++;
        D[31] = n;
        break;
    }
    case 31: break; /* LZCR is read-only */
    default: D[reg] = v; break;
    }
}

void gte_lwc2(Cpu *c, int reg, uint32_t addr) {
    if (reg >= 12 && reg <= 15) { gte_mtc2t(c, reg, mem_r32(addr), rc_tag(addr)); return; }
    gte_mtc2(c, reg, mem_r32(addr));
    if (reg == 0 || reg == 2 || reg == 4) vsrc[reg / 2] = addr;
}

uint32_t gte_cfc2(Cpu *c, int reg) {
    switch (reg) {
    case 4: case 12: case 20: case 26: case 27: case 29: case 30:
        return (uint32_t)lo16(C[reg]);
    default: return C[reg];
    }
}

void gte_ctc2(Cpu *c, int reg, uint32_t v) {
    if (reg < 8 && inst_used) { inst_id++; inst_used = 0; }   /* new matrix: new instance */
    if (reg == 31) {
        v &= 0x7FFFF000u;
        if (v & 0x7F87E000u) v |= 0x80000000u;
    }
    C[reg] = v;
}

void gte_reset(Cpu *c) { (void)c; }
