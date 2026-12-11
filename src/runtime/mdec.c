/* MDEC (motion decoder): turns run-length coded DCT blocks into pixels for the
 * intro and mission movies. Written from the public hardware documentation
 * (psx-spx). Commands and their parameters arrive on 1F801820 or DMA channel 0;
 * decoded pixels leave through 1F801820 or DMA channel 1. Decoding happens all
 * at once when a command's last parameter arrives. */
#include "hw.h"

#include <string.h>

static const uint8_t zigzag[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

static uint8_t qt_luma[64], qt_chroma[64];
static int16_t scale[64];

/* Input: the current command and its parameters. */
static uint32_t cmd, params_left;
static uint32_t *in_buf;
static uint32_t in_len, in_cap;

/* Output FIFO of decoded words. */
static uint32_t *out_buf;
static uint32_t out_len, out_pos, out_cap;

static uint32_t control; /* bit 30: data-in DMA enabled, bit 29: data-out DMA enabled */

static void out_push(uint32_t w) {
    if (out_len == out_cap) {
        out_cap = out_cap ? out_cap * 2 : 65536;
        out_buf = realloc(out_buf, out_cap * sizeof *out_buf);
        if (!out_buf) { fprintf(stderr, "[mdec] out of memory\n"); exit(3); }
    }
    out_buf[out_len++] = w;
}

/* ---- block decoding ---------------------------------------------------------------- */

typedef struct { const uint16_t *p, *end; } Stream;

static void idct(int32_t blk[64]) {
    int32_t tmp[64];
    int32_t *src = blk, *dst = tmp;
    for (int pass = 0; pass < 2; pass++) {
        for (int x = 0; x < 8; x++)
            for (int y = 0; y < 8; y++) {
                int64_t sum = 0;
                for (int z = 0; z < 8; z++) sum += (int64_t)src[y + z * 8] * (scale[x + z * 8] / 8);
                dst[x + y * 8] = (int32_t)((sum + 0xFFF) / 0x2000);
            }
        int32_t *t = src; src = dst; dst = t;
    }
    /* After two passes the result is back in blk. */
}

/* Decode one 8x8 block. Returns 0 when the stream ran out. */
static int decode_block(Stream *s, const uint8_t *qt, int32_t blk[64]) {
    memset(blk, 0, 64 * sizeof blk[0]);
    while (s->p < s->end && *s->p == 0xFE00) s->p++; /* padding between blocks */
    if (s->p >= s->end) return 0;
    uint16_t h = *s->p++;
    int q = h >> 10;
    int32_t dc = (int32_t)(h << 22) >> 22;
    int32_t v = q == 0 ? dc * 2 : dc * qt[0];
    blk[0] = v < -0x400 ? -0x400 : (v > 0x3FF ? 0x3FF : v);
    int k = 0;
    while (s->p < s->end) {
        h = *s->p++;
        if (h == 0xFE00) break;
        k += (h >> 10) + 1;
        if (k > 63) break;
        int32_t ac = (int32_t)(h << 22) >> 22;
        v = q == 0 ? ac * 2 : (ac * qt[k] * q + 4) / 8;
        blk[zigzag[k]] = v < -0x400 ? -0x400 : (v > 0x3FF ? 0x3FF : v);
    }
    idct(blk);
    return 1;
}

static inline int32_t clamp_s8(int32_t v) { return v < -128 ? -128 : (v > 127 ? 127 : v); }

static void decode_macroblocks(void) {
    int depth = (cmd >> 27) & 3, is_signed = (cmd >> 26) & 1, bit15 = (cmd >> 25) & 1;
    Stream s = {(const uint16_t *)in_buf, (const uint16_t *)(in_buf + in_len)};
    int32_t cr[64], cb[64], y[4][64];
    int32_t bias = is_signed ? 0 : 128;

    if (depth <= 1) { /* monochrome: one Y block per 8x8 */
        int32_t blk[64];
        while (decode_block(&s, qt_luma, blk)) {
            if (depth == 1) {
                for (int i = 0; i < 64; i += 4) {
                    uint32_t w = 0;
                    for (int j = 0; j < 4; j++) w |= (uint32_t)((clamp_s8(blk[i + j]) + bias) & 0xFF) << (j * 8);
                    out_push(w);
                }
            } else {
                for (int i = 0; i < 64; i += 8) {
                    uint32_t w = 0;
                    for (int j = 0; j < 8; j++) w |= (uint32_t)(((clamp_s8(blk[i + j]) + bias) >> 4) & 0xF) << (j * 4);
                    out_push(w);
                }
            }
        }
        return;
    }

    for (;;) {
        if (!decode_block(&s, qt_chroma, cr) || !decode_block(&s, qt_chroma, cb)) return;
        for (int b = 0; b < 4; b++)
            if (!decode_block(&s, qt_luma, y[b])) return;

        /* 16x16 pixels: Y blocks are top-left, top-right, bottom-left, bottom-right. */
        uint8_t rgb[16 * 16][3];
        for (int py = 0; py < 16; py++)
            for (int px = 0; px < 16; px++) {
                int32_t Y = y[(py >> 3) * 2 + (px >> 3)][(py & 7) * 8 + (px & 7)];
                int ci = (py >> 1) * 8 + (px >> 1);
                int32_t R = Y + ((1436 * cr[ci]) >> 10);                  /* 1.402 */
                int32_t G = Y - ((352 * cb[ci] + 731 * cr[ci]) >> 10);    /* 0.344, 0.714 */
                int32_t B = Y + ((1815 * cb[ci]) >> 10);                  /* 1.772 */
                uint8_t *o = rgb[py * 16 + px];
                o[0] = (uint8_t)(clamp_s8(R) + bias);
                o[1] = (uint8_t)(clamp_s8(G) + bias);
                o[2] = (uint8_t)(clamp_s8(B) + bias);
            }

        if (depth == 2) { /* 24-bit: bytes packed R,G,B,R,G,B... */
            const uint8_t *b = &rgb[0][0];
            for (int i = 0; i < 16 * 16 * 3; i += 4)
                out_push((uint32_t)b[i] | ((uint32_t)b[i + 1] << 8) | ((uint32_t)b[i + 2] << 16) | ((uint32_t)b[i + 3] << 24));
        } else {          /* 15-bit */
            for (int i = 0; i < 256; i += 2) {
                uint32_t w = 0;
                for (int j = 0; j < 2; j++) {
                    const uint8_t *o = rgb[i + j];
                    uint32_t p = (uint32_t)(o[0] >> 3) | ((uint32_t)(o[1] >> 3) << 5) | ((uint32_t)(o[2] >> 3) << 10) | ((uint32_t)bit15 << 15);
                    w |= p << (j * 16);
                }
                out_push(w);
            }
        }
    }
}

/* ---- command interface --------------------------------------------------------------- */

static void execute(void) {
    uint32_t before = out_len;
    switch (cmd >> 29) {
    case 1: decode_macroblocks(); break;
    case 2: {
        const uint8_t *b = (const uint8_t *)in_buf;
        memcpy(qt_luma, b, 64);
        if (cmd & 1) memcpy(qt_chroma, b + 64, 64);
        break;
    }
    case 3: memcpy(scale, in_buf, sizeof scale); break;
    default: break;
    }
    TRACE("[mdec] cmd %08X params=%u -> %u words out\n", cmd, in_len, out_len - before);
    in_len = 0;
}

void mdec_data_in(uint32_t w) {
    if (params_left == 0) {
        cmd = w;
        switch (cmd >> 29) {
        case 1: params_left = cmd & 0xFFFF; break;
        case 2: params_left = (cmd & 1) ? 32 : 16; break;
        case 3: params_left = 32; break;
        default: params_left = 0; break;
        }
        in_len = 0;
        if (params_left == 0) execute();
        return;
    }
    if (in_len == in_cap) {
        in_cap = in_cap ? in_cap * 2 : 65536;
        in_buf = realloc(in_buf, in_cap * sizeof *in_buf);
        if (!in_buf) { fprintf(stderr, "[mdec] out of memory\n"); exit(3); }
    }
    in_buf[in_len++] = w;
    if (--params_left == 0) {
        /* A new decode replaces output nobody read. */
        if (out_pos >= out_len) out_len = out_pos = 0;
        execute();
        dma_mdec_output_ready();
    }
}

uint32_t mdec_out_available(void) { return out_len - out_pos; }
/* Still expecting parameters for a command (more output may come). When idle,
 * reads past the decoded data return 0 (black) instead of stalling: some
 * streams end with fewer macroblocks than the game asks for. */
int mdec_busy(void) { return params_left != 0; }

uint32_t mdec_data_out(void) {
    if (out_pos >= out_len) return 0;
    uint32_t w = out_buf[out_pos++];
    if (out_pos >= out_len) out_len = out_pos = 0;
    return w;
}

uint32_t mdec_read(uint32_t addr) {
    if (addr == 0x1F801820) return mdec_data_out();
    uint32_t st = 0;
    int empty = out_pos >= out_len;
    if (empty) st |= 1u << 31;
    if (params_left) st |= 1u << 29;                         /* busy receiving a command */
    if ((control & (1u << 30)) && params_left) st |= 1u << 28;
    if ((control & (1u << 29)) && !empty) st |= 1u << 27;
    st |= ((cmd >> 25) & 0xF) << 23;                          /* depth, signed, bit15 */
    st |= (params_left - 1) & 0xFFFF;                         /* FFFF when idle */
    return st;
}

void mdec_write(uint32_t addr, uint32_t v) {
    if (addr == 0x1F801820) { mdec_data_in(v); return; }
    if (v & 0x80000000u) { params_left = 0; in_len = 0; out_len = out_pos = 0; cmd = 0; }
    control = v;
}
