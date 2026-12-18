/* SPU: 24 ADPCM voices with ADSR envelopes, volume sweeps, noise, pitch
 * modulation, reverb, SPU RAM transfers and the CD audio (XA) input.
 * Samples are made at 44.1 kHz (one per 768 system clock cycles), in step with
 * emulated time, and handed to the host. Follows the psx-spx description. */
#include "hw.h"

#include <string.h>

#define SPU_RAM_SIZE 0x80000
#define NVOICES 24

static uint8_t ram[SPU_RAM_SIZE];
static uint16_t regs[0x200];       /* raw register file, 1F801C00-1F801FFF */
#define REG(a) regs[((a) - 0x1F801C00u) >> 1]

enum { PH_OFF, PH_ATTACK, PH_DECAY, PH_SUSTAIN, PH_RELEASE };

typedef struct {
    uint32_t addr;          /* current ADPCM block, bytes */
    uint32_t repeat;        /* loop address, bytes */
    uint32_t counter;       /* pitch counter: sample index in bits 12+, fraction below */
    int16_t buf[28];        /* decoded samples of the current block */
    int16_t hist[4];        /* last four samples (for interpolation) */
    int32_t old1, old2;     /* ADPCM filter state */
    int pos;                /* next sample in buf */
    int phase;
    int32_t level;          /* envelope, 0..7FFF */
    int32_t env_wait;
    int32_t out;            /* last output (for pitch modulation of the next voice) */
    uint8_t block_flags;
    uint8_t kind;           /* VOL_MUSIC or VOL_EFFECTS */
} Voice;
static Voice v[NVOICES];

typedef struct { int32_t level; int32_t wait; } Sweep;
static Sweep main_sweep[2], voice_sweep[NVOICES][2];

static uint32_t transfer_addr;
static uint32_t endx;
static int irq_flag;
static uint64_t last_time;
static uint32_t capture_pos;

/* noise */
static int32_t noise_timer;
static uint16_t noise_level = 1;

/* reverb */
static uint32_t rev_addr;
static int rev_odd;
static int32_t rev_out_l, rev_out_r;

/* CD audio input (XA), already resampled to 44.1 kHz stereo */
#define XA_RING 32768
static int16_t xa_ring[XA_RING][2];
static uint8_t xa_kind[XA_RING];   /* which of the player's volumes each sample follows */
static uint32_t xa_rd, xa_wr;

/* The player's volumes, applied on top of the game's own where nothing the game can read
 * sees them. Squared: loudness then follows the slider evenly. 0x8000 = unchanged. */
static int32_t gain(int kind) { return g_volume[kind] * g_volume[kind] * 0x8000 / 10000; }

/* host output */
#define OUT_CHUNK 1024
static int16_t out_buf[OUT_CHUNK * 2];
static int out_n;
void host_audio_push(const int16_t *stereo, int frames);

static int32_t clamp16(int32_t x) { return x < -0x8000 ? -0x8000 : x > 0x7FFF ? 0x7FFF : x; }

/* ---- SPU IRQ ------------------------------------------------------------------- */

static void check_irq(uint32_t addr, uint32_t len) {
    uint16_t cnt = REG(0x1F801DAA);
    if (!(cnt & 0x40) || irq_flag) return;
    uint32_t ia = (uint32_t)REG(0x1F801DA4) * 8;
    if (ia >= addr && ia < addr + len) {
        irq_flag = 1;
        irq_raise(IRQ_SPU);
    }
}

/* ---- envelopes -------------------------------------------------------------------- */

/* One tick of a psx envelope: rate = shift (0..31), step code (0..3), direction, mode. */
static void env_tick(int32_t *level, int32_t *wait, int shift, int step, int decrease, int exponential) {
    if (*wait > 0) { (*wait)--; if (*wait > 0) return; }
    int32_t cycles = 1 << (shift > 11 ? shift - 11 : 0);
    int32_t s = decrease ? -8 + step : 7 - step;
    s <<= (shift < 11 ? 11 - shift : 0);
    if (exponential && !decrease && *level > 0x6000) cycles *= 4;
    if (exponential && decrease) s = (int32_t)(((int64_t)s * *level) >> 15);
    *wait = cycles;
    *level += s;
    if (*level < 0) *level = 0;
    if (*level > 0x7FFF) *level = 0x7FFF;
}

static void adsr_tick(int n) {
    Voice *vc = &v[n];
    uint16_t lo = REG(0x1F801C08 + n * 16), hi = REG(0x1F801C0A + n * 16);
    switch (vc->phase) {
    case PH_ATTACK:
        env_tick(&vc->level, &vc->env_wait, (lo >> 10) & 31, (lo >> 8) & 3, 0, lo >> 15);
        if (vc->level >= 0x7FFF) { vc->phase = PH_DECAY; vc->env_wait = 0; }
        break;
    case PH_DECAY: {
        int32_t sustain = (int32_t)(((lo & 15) + 1) * 0x800);
        env_tick(&vc->level, &vc->env_wait, (lo >> 4) & 15, 0, 1, 1);
        if (vc->level <= sustain) { vc->phase = PH_SUSTAIN; vc->env_wait = 0; }
        break;
    }
    case PH_SUSTAIN:
        env_tick(&vc->level, &vc->env_wait, (hi >> 8) & 31, (hi >> 6) & 3, (hi >> 14) & 1, hi >> 15);
        break;
    case PH_RELEASE:
        env_tick(&vc->level, &vc->env_wait, hi & 31, 0, 1, (hi >> 5) & 1);
        if (vc->level == 0) vc->phase = PH_OFF;
        break;
    default: vc->level = 0; break;
    }
    REG(0x1F801C0C + n * 16) = (uint16_t)vc->level;
}

/* Volume register: fixed (bit 15 = 0) or a sweep. Returns -8000h..7FFFh. */
static int32_t volume(uint16_t reg, Sweep *sw) {
    if (!(reg & 0x8000)) { sw->level = (int16_t)(reg << 1); return sw->level; }
    int exponential = (reg >> 14) & 1, decrease = (reg >> 13) & 1, negative = (reg >> 12) & 1;
    int32_t mag = sw->level < 0 ? -sw->level : sw->level;
    env_tick(&mag, &sw->wait, (reg >> 2) & 31, reg & 3, decrease, exponential);
    sw->level = negative ? -mag : mag;
    return sw->level;
}

/* ---- voices ---------------------------------------------------------------------- */

static const int32_t filt_pos[5] = {0, 60, 115, 98, 122};
static const int32_t filt_neg[5] = {0, 0, -52, -55, -60};

static void decode_block(Voice *vc) {
    const uint8_t *b = &ram[vc->addr & (SPU_RAM_SIZE - 16)];
    int shift = b[0] & 15, filter = (b[0] >> 4) & 7;
    if (shift > 12) shift = 9;
    if (filter > 4) filter = 4;
    vc->block_flags = b[1];
    for (int i = 0; i < 28; i++) {
        int32_t nib = (b[2 + i / 2] >> ((i & 1) * 4)) & 15;
        int32_t s = (int32_t)((int16_t)(nib << 12)) >> shift;
        s += (vc->old1 * filt_pos[filter] + vc->old2 * filt_neg[filter] + 32) >> 6;
        s = clamp16(s);
        vc->buf[i] = (int16_t)s;
        vc->old2 = vc->old1; vc->old1 = s;
    }
    check_irq(vc->addr, 16);
}

/* Menu and garage music is sequenced: its notes are SPU voices like the effects. The game's
 * sound library notes per voice which sequence plays on it, 21h for single sounds. */
#define VOICE_SEQ (GI->voice_seq)  /* main; voice_size bytes per voice */
static int voice_kind(int n) {
    uint16_t seq;
    if (!VOICE_SEQ) return VOL_EFFECTS;
    memcpy(&seq, mem_ptr(VOICE_SEQ + (uint32_t)n * GI->voice_size), 2);
    return seq == 0x21 ? VOL_EFFECTS : VOL_MUSIC;
}

static void key_on(int n) {
    Voice *vc = &v[n];
    vc->kind = (uint8_t)voice_kind(n);
    vc->addr = (uint32_t)REG(0x1F801C06 + n * 16) * 8;
    vc->repeat = (uint32_t)REG(0x1F801C0E + n * 16) * 8;
    vc->counter = 0; vc->pos = 0;
    vc->old1 = vc->old2 = 0;
    memset(vc->hist, 0, sizeof vc->hist);
    vc->phase = PH_ATTACK; vc->level = 0; vc->env_wait = 0;
    endx &= ~(1u << n);
    decode_block(vc);
    if (vc->block_flags & 4) vc->repeat = vc->addr;
}

static void key_off(int n) {
    if (v[n].phase != PH_OFF) { v[n].phase = PH_RELEASE; v[n].env_wait = 0; }
}

/* Advance one sample within the voice's ADPCM stream. */
static void next_sample(int n) {
    Voice *vc = &v[n];
    vc->hist[0] = vc->hist[1]; vc->hist[1] = vc->hist[2]; vc->hist[2] = vc->hist[3];
    vc->hist[3] = vc->buf[vc->pos];
    if (++vc->pos < 28) return;
    vc->pos = 0;
    uint8_t f = vc->block_flags;
    if (f & 1) {                      /* loop end */
        endx |= 1u << n;
        vc->addr = vc->repeat;
        if (!(f & 2)) { vc->phase = PH_OFF; vc->level = 0; }
    } else {
        vc->addr = (vc->addr + 16) & (SPU_RAM_SIZE - 1);
    }
    decode_block(vc);
    if (vc->block_flags & 4) vc->repeat = vc->addr;
}

/* 4-point cubic (Catmull-Rom) interpolation of hist[0..3], at t in 0..0xFFF between 1 and 2. */
static int32_t interpolate(const int16_t *h, uint32_t t) {
    float x = (float)t / 4096.0f;
    float p0 = h[0], p1 = h[1], p2 = h[2], p3 = h[3];
    float r = p1 + 0.5f * x * (p2 - p0 + x * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + x * (3.0f * (p1 - p2) + p3 - p0)));
    return clamp16((int32_t)r);
}

static void noise_tick(void) {
    uint16_t cnt = REG(0x1F801DAA);
    int step = ((cnt >> 8) & 3) + 4, shift = (cnt >> 10) & 15;
    noise_timer -= step;
    int parity = ((noise_level >> 15) ^ (noise_level >> 12) ^ (noise_level >> 11) ^ (noise_level >> 10) ^ 1) & 1;
    if (noise_timer < 0) {
        noise_level = (uint16_t)(noise_level * 2 + parity);
        noise_timer += 0x20000 >> shift;
        if (noise_timer < 0) noise_timer += 0x10000 >> shift;
    }
}

/* ---- reverb ------------------------------------------------------------------------ */

static uint32_t rev_base(void) { return (uint32_t)REG(0x1F801DA2) * 8; }

static uint32_t rev_wrap(uint32_t off) {
    uint32_t base = rev_base(), size = SPU_RAM_SIZE - base;
    if (!size) return base;
    return base + ((rev_addr - base + off) % size);
}
static int32_t rr(uint32_t off) { uint32_t a = rev_wrap(off) & ~1u; return (int16_t)(ram[a] | (ram[a + 1] << 8)); }
static void rw(uint32_t off, int32_t val) {
    if (!(REG(0x1F801DAA) & 0x80)) return;
    uint32_t a = rev_wrap(off) & ~1u; val = clamp16(val);
    ram[a] = (uint8_t)val; ram[a + 1] = (uint8_t)(val >> 8);
}
#define RG(i) REG(0x1F801DC0u + (i) * 2)
#define RS(i) ((int32_t)(int16_t)RG(i))
#define RA(i) ((uint32_t)RG(i) * 8)
static int32_t mul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 15); }

static void reverb(int32_t in_l, int32_t in_r) {
    /* register indices from 1F801DC0 */
    uint32_t dAPF1 = RA(0), dAPF2 = RA(1);
    int32_t vIIR = RS(2), vCOMB1 = RS(3), vCOMB2 = RS(4), vCOMB3 = RS(5), vCOMB4 = RS(6), vWALL = RS(7);
    int32_t vAPF1 = RS(8), vAPF2 = RS(9);
    uint32_t mLSAME = RA(10), mRSAME = RA(11), mLCOMB1 = RA(12), mRCOMB1 = RA(13), mLCOMB2 = RA(14), mRCOMB2 = RA(15);
    uint32_t dLSAME = RA(16), dRSAME = RA(17), mLDIFF = RA(18), mRDIFF = RA(19), mLCOMB3 = RA(20), mRCOMB3 = RA(21);
    uint32_t mLCOMB4 = RA(22), mRCOMB4 = RA(23), dLDIFF = RA(24), dRDIFF = RA(25);
    uint32_t mLAPF1 = RA(26), mRAPF1 = RA(27), mLAPF2 = RA(28), mRAPF2 = RA(29);
    int32_t vLIN = RS(30), vRIN = RS(31);

    int32_t l = mul(in_l, vLIN), r = mul(in_r, vRIN);
    rw(mLSAME, mul(l + mul(rr(dLSAME), vWALL) - rr(mLSAME - 2), vIIR) + rr(mLSAME - 2));
    rw(mRSAME, mul(r + mul(rr(dRSAME), vWALL) - rr(mRSAME - 2), vIIR) + rr(mRSAME - 2));
    rw(mLDIFF, mul(l + mul(rr(dRDIFF), vWALL) - rr(mLDIFF - 2), vIIR) + rr(mLDIFF - 2));
    rw(mRDIFF, mul(r + mul(rr(dLDIFF), vWALL) - rr(mRDIFF - 2), vIIR) + rr(mRDIFF - 2));
    int32_t lo = mul(vCOMB1, rr(mLCOMB1)) + mul(vCOMB2, rr(mLCOMB2)) + mul(vCOMB3, rr(mLCOMB3)) + mul(vCOMB4, rr(mLCOMB4));
    int32_t ro = mul(vCOMB1, rr(mRCOMB1)) + mul(vCOMB2, rr(mRCOMB2)) + mul(vCOMB3, rr(mRCOMB3)) + mul(vCOMB4, rr(mRCOMB4));
    lo = clamp16(lo); ro = clamp16(ro);
    lo = clamp16(lo - mul(vAPF1, rr(mLAPF1 - dAPF1))); rw(mLAPF1, lo); lo = clamp16(mul(lo, vAPF1) + rr(mLAPF1 - dAPF1));
    ro = clamp16(ro - mul(vAPF1, rr(mRAPF1 - dAPF1))); rw(mRAPF1, ro); ro = clamp16(mul(ro, vAPF1) + rr(mRAPF1 - dAPF1));
    lo = clamp16(lo - mul(vAPF2, rr(mLAPF2 - dAPF2))); rw(mLAPF2, lo); lo = clamp16(mul(lo, vAPF2) + rr(mLAPF2 - dAPF2));
    ro = clamp16(ro - mul(vAPF2, rr(mRAPF2 - dAPF2))); rw(mRAPF2, ro); ro = clamp16(mul(ro, vAPF2) + rr(mRAPF2 - dAPF2));
    rev_out_l = mul(lo, (int16_t)REG(0x1F801D84));
    rev_out_r = mul(ro, (int16_t)REG(0x1F801D86));
    uint32_t base = rev_base();
    rev_addr = (rev_addr + 2) & (SPU_RAM_SIZE - 2);
    if (rev_addr < base) rev_addr = base;
}

/* ---- mixing -------------------------------------------------------------------------- */

static void capture(uint32_t region, int32_t s) {
    uint32_t a = region + capture_pos * 2;
    ram[a] = (uint8_t)s; ram[a + 1] = (uint8_t)(s >> 8);
    check_irq(a, 2);
}

static void sample(void) {
    uint16_t cnt = REG(0x1F801DAA);
    uint32_t pmon = (REG(0x1F801D90) | ((uint32_t)REG(0x1F801D92) << 16)) & ~1u;
    uint32_t non = REG(0x1F801D94) | ((uint32_t)REG(0x1F801D96) << 16);
    uint32_t eon = REG(0x1F801D98) | ((uint32_t)REG(0x1F801D9A) << 16);
    int32_t sum_l = 0, sum_r = 0, rev_l = 0, rev_r = 0, all = gain(VOL_ALL);
    const int32_t note[2] = {gain(VOL_MUSIC), gain(VOL_EFFECTS)};
    noise_tick();

    for (int n = 0; n < NVOICES; n++) {
        Voice *vc = &v[n];
        int32_t s = 0;
        if (vc->phase != PH_OFF) {
            s = (non >> n) & 1 ? (int16_t)noise_level : interpolate(vc->hist, vc->counter & 0xFFF);
            s = mul(s, vc->level);
        }
        vc->out = s;
        int32_t vl = volume(REG(0x1F801C00 + n * 16), &voice_sweep[n][0]);
        int32_t vr = volume(REG(0x1F801C02 + n * 16), &voice_sweep[n][1]);
        REG(0x1F801E00 + n * 4) = (uint16_t)vl; REG(0x1F801E02 + n * 4) = (uint16_t)vr;
        int32_t own = note[vc->kind == VOL_EFFECTS], l = mul(mul(s, vl), own), r = mul(mul(s, vr), own);
        sum_l += l; sum_r += r;
        if ((eon >> n) & 1) { rev_l += l; rev_r += r; }
        if (n == 1) capture(0x800, s);
        if (n == 3) capture(0xC00, s);

        /* advance */
        uint32_t step = REG(0x1F801C04 + n * 16);
        if ((pmon >> n) & 1) {
            int32_t f = v[n - 1].out + 0x8000;
            step = (uint32_t)(((int32_t)(int16_t)step * f) >> 15) & 0xFFFF;
        }
        if (step > 0x3FFF) step = 0x4000;
        if (vc->phase != PH_OFF) {
            vc->counter += step;
            while (vc->counter >= 0x1000) { vc->counter -= 0x1000; next_sample(n); }
        }
        adsr_tick(n);
    }

    /* CD audio */
    int32_t cd_l = 0, cd_r = 0, cd_gain = 0x8000;
    if (xa_rd != xa_wr) {
        int kind = xa_kind[xa_rd % XA_RING];
        if (kind != VOL_ALL) cd_gain = gain(kind);
        cd_l = xa_ring[xa_rd % XA_RING][0]; cd_r = xa_ring[xa_rd % XA_RING][1];
        xa_rd++;
    }
    capture(0x000, cd_l);
    capture(0x400, cd_r);
    if (cnt & 1) {
        int32_t l = mul(cd_l, (int16_t)REG(0x1F801DB0)), r = mul(cd_r, (int16_t)REG(0x1F801DB2));
        l = mul(l, cd_gain); r = mul(r, cd_gain);
        sum_l += l; sum_r += r;
        if (cnt & 4) { rev_l += l; rev_r += r; }
    }
    capture_pos = (capture_pos + 1) & 0x1FF;

    /* reverb runs at 22.05 kHz */
    if (rev_odd ^= 1) reverb(clamp16(rev_l), clamp16(rev_r));
    if (cnt & 0x80) { sum_l += rev_out_l; sum_r += rev_out_r; }

    int32_t ml = volume(REG(0x1F801D80), &main_sweep[0]), mr = volume(REG(0x1F801D82), &main_sweep[1]);
    REG(0x1F801DB8) = (uint16_t)ml; REG(0x1F801DBA) = (uint16_t)mr;
    int32_t out_l = mul(clamp16(sum_l), ml), out_r = mul(clamp16(sum_r), mr);
    if (!(cnt & 0x4000)) out_l = out_r = 0;     /* mute */
    if (!(cnt & 0x8000)) out_l = out_r = 0;     /* SPU disabled */

    out_buf[out_n * 2] = (int16_t)clamp16(mul(out_l, all));
    out_buf[out_n * 2 + 1] = (int16_t)clamp16(mul(out_r, all));
    if (++out_n == OUT_CHUNK) { host_audio_push(out_buf, out_n); out_n = 0; }
}

/* Make every sample due up to now. */
void spu_catch_up(void) {
    uint64_t now = sys_now();
    if (now < last_time) { last_time = now; return; }
    uint64_t due = (now - last_time) / 768;
    if (due > 44100) { last_time = now; due = 0; }   /* clock jumped: don't stall */
    last_time += due * 768;
    while (due--) sample();
}

void spu_flush(void) {
    if (out_n) { host_audio_push(out_buf, out_n); out_n = 0; }
}

/* ---- XA input ------------------------------------------------------------------------- */

/* Stereo 16-bit samples at `rate` Hz, resampled (linear) to 44.1 kHz. */
void spu_xa_push(const int16_t *lr, int frames, int rate, int kind) {
    static uint32_t phase;          /* 16.16 position */
    static int16_t prev[2];
    uint32_t step = (uint32_t)(((uint64_t)rate << 16) / 44100);
    for (int i = 0; i < frames;) {
        if (xa_wr - xa_rd >= XA_RING - 1) xa_rd++;  /* overrun: drop the oldest */
        uint32_t f = phase & 0xFFFF;
        for (int c = 0; c < 2; c++)
            xa_ring[xa_wr % XA_RING][c] = (int16_t)(prev[c] + (((int32_t)lr[i * 2 + c] - prev[c]) * (int32_t)f >> 16));
        xa_kind[xa_wr % XA_RING] = (uint8_t)kind;
        xa_wr++;
        phase += step;
        while (phase >= 0x10000 && i < frames) { prev[0] = lr[i * 2]; prev[1] = lr[i * 2 + 1]; i++; phase -= 0x10000; }
    }
}

void spu_xa_reset(void) { xa_rd = xa_wr; }

/* ---- registers and transfers -------------------------------------------------------- */

static void ram_write16(uint16_t val) {
    uint32_t a = transfer_addr & (SPU_RAM_SIZE - 2);
    check_irq(a, 2);
    ram[a] = (uint8_t)val; ram[a + 1] = (uint8_t)(val >> 8);
    transfer_addr = (a + 2) & (SPU_RAM_SIZE - 1);
}

uint16_t spu_read16(uint32_t addr) {
    spu_catch_up();
    addr &= ~1u;
    if (addr == 0x1F801DAE) {
        uint16_t cnt = REG(0x1F801DAA);
        return (uint16_t)((cnt & 0x3F) | (irq_flag << 6) | ((cnt & 0x20) << 2) | ((capture_pos >= 0x100) << 11));
    }
    if (addr == 0x1F801D9C) return (uint16_t)endx;
    if (addr == 0x1F801D9E) return (uint16_t)(endx >> 16);
    if (addr == 0x1F801DA6) return (uint16_t)(transfer_addr >> 3);
    if (addr >= 0x1F801C00 && addr < 0x1F802000) return REG(addr);
    return 0;
}

void spu_write16(uint32_t addr, uint16_t val) {
    spu_catch_up();
    addr &= ~1u;
    if (addr < 0x1F801C00 || addr >= 0x1F802000) return;
    REG(addr) = val;
    switch (addr) {
    case 0x1F801D88: for (int n = 0; n < 16; n++) if (val & (1u << n)) key_on(n); break;
    case 0x1F801D8A: for (int n = 0; n < 8; n++) if (val & (1u << n)) key_on(16 + n); break;
    case 0x1F801D8C: for (int n = 0; n < 16; n++) if (val & (1u << n)) key_off(n); break;
    case 0x1F801D8E: for (int n = 0; n < 8; n++) if (val & (1u << n)) key_off(16 + n); break;
    case 0x1F801DA2: rev_addr = (uint32_t)val * 8; break;
    case 0x1F801DA6: transfer_addr = (uint32_t)val * 8; break;
    case 0x1F801DA8: ram_write16(val); break;
    case 0x1F801DAA: if (!(val & 0x40)) irq_flag = 0; break;
    default:
        /* the repeat address may be set while a voice plays */
        if (addr < 0x1F801D80 && (addr & 15) == 0xE) v[(addr - 0x1F801C00) >> 4].repeat = (uint32_t)val * 8;
        if (addr < 0x1F801D80 && (addr & 15) == 0xC) v[(addr - 0x1F801C00) >> 4].level = (int16_t)val;
        break;
    }
}

/* DMA channel 4. */
void spu_dma_write(uint32_t w) { ram_write16((uint16_t)w); ram_write16((uint16_t)(w >> 16)); }
uint32_t spu_dma_read(void) {
    uint32_t a = transfer_addr & (SPU_RAM_SIZE - 4);
    uint32_t w = ram[a] | (ram[a + 1] << 8) | (ram[a + 2] << 16) | ((uint32_t)ram[a + 3] << 24);
    check_irq(a, 4);
    transfer_addr = (a + 4) & (SPU_RAM_SIZE - 1);
    return w;
}
