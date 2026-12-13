/* CD-ROM controller, reading sectors from the user's .cue/.bin image. */
#include "hw.h"

#include <stdlib.h>
#include <string.h>

#define SECTOR_RAW 2352

static FILE *disc;
static uint32_t disc_sectors;

/* registers */
static int index_reg;
static uint8_t params[16]; static int nparams;
static uint8_t resp[16]; static int resp_len, resp_pos;
static uint8_t int_enable = 0x1F, int_flag; /* the BIOS leaves all CD interrupts enabled */

/* drive */
static uint8_t stat = 0x02;     /* motor on */
static uint8_t mode;
static uint32_t setloc_lba, read_lba;
static int setloc_pending;
static int reading, busy;
static uint8_t sector[SECTOR_RAW];
static uint8_t data_buf[SECTOR_RAW]; static int data_len, data_pos;
static int sector_ready;            /* cur_sector holds the sector of the last INT1 */
static uint8_t cur_sector[SECTOR_RAW];

/* Data sectors read but not yet announced with INT1. The drive buffers a few;
 * when the game falls behind, the oldest are lost, as on hardware. Each INT1
 * hands over exactly one sector, so a late acknowledge can't mix them up. */
#define SECQ 4
static uint8_t secq[SECQ][SECTOR_RAW];
static int secq_head, secq_n;
static uint8_t last_header[8];

/* XA-ADPCM audio */
static uint8_t filter_file, filter_chan, muted;
static uint8_t vol_pending[4] = {0x80, 0, 0x80, 0}, vol[4] = {0x80, 0, 0x80, 0}; /* LL LR RR RL */
static int32_t xa_hist[2][2];

static const int32_t xa_k0[4] = {0, 60, 115, 98}, xa_k1[4] = {0, 0, -52, -55};

#define MOVIES_LBA 130930

/* Decode one Form 2 XA audio sector (18 sound groups) and hand it to the SPU. */
static void xa_decode(const uint8_t *s, uint32_t lba) {
    uint8_t coding = s[19];
    int stereo = coding & 1, rate = (coding & 4) ? 18900 : 37800, eight = (coding & 0x10) != 0;
    if (eight) return; /* 8-bit XA: not used by this game */
    static int16_t mono[18 * 8 * 28], out[18 * 8 * 28 * 2];
    int n = 0;
    for (int g = 0; g < 18; g++) {
        const uint8_t *grp = s + 24 + g * 128;
        for (int u = 0; u < 8; u++) {
            uint8_t p = grp[4 + u];
            int shift = p & 15, filter = (p >> 4) & 3, ch = stereo ? (u & 1) : 0;
            if (shift > 12) shift = 9;
            int32_t *h = xa_hist[ch];
            for (int j = 0; j < 28; j++) {
                int32_t nib = (grp[16 + j * 4 + u / 2] >> ((u & 1) * 4)) & 15;
                int32_t v = ((int32_t)(int16_t)(nib << 12)) >> shift;
                v += (h[0] * xa_k0[filter] + h[1] * xa_k1[filter] + 32) >> 6;
                if (v > 32767) v = 32767; if (v < -32768) v = -32768;
                h[1] = h[0]; h[0] = v;
                if (stereo) {
                    /* units 0,2,4,6 left, 1,3,5,7 right; 28 samples each, paired in order */
                    int frame = g * 112 + (u / 2) * 28 + j;
                    out[frame * 2 + ch] = (int16_t)v;
                } else {
                    mono[n++] = (int16_t)v;
                }
            }
        }
    }
    int frames = stereo ? 18 * 4 * 28 : n;
    if (!stereo) for (int i = 0; i < n; i++) out[i * 2] = out[i * 2 + 1] = mono[i];
    if (muted) memset(out, 0, (size_t)frames * 4);
    for (int i = 0; i < frames; i++) {
        int32_t l = out[i * 2], r = out[i * 2 + 1];
        int32_t ol = (l * vol[0] + r * vol[3]) >> 7, or_ = (r * vol[2] + l * vol[1]) >> 7;
        out[i * 2] = (int16_t)(ol > 32767 ? 32767 : ol < -32768 ? -32768 : ol);
        out[i * 2 + 1] = (int16_t)(or_ > 32767 ? 32767 : or_ < -32768 ? -32768 : or_);
    }
    /* on this disc all music is stereo and all speech mono; the movies (GG/STR) lie behind both */
    spu_xa_push(out, frames, rate, lba >= MOVIES_LBA ? VOL_ALL : stereo ? VOL_MUSIC : VOL_VOICES);
}

/* queued interrupts: delivered one at a time, each after the previous is acked */
typedef struct { uint8_t type; uint8_t bytes[16]; int len; uint64_t delay; } Pending;
static Pending queue[8]; static int qlen;
static uint64_t next_read_time;

static uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
static int unbcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }

int cdrom_open(const char *cue_path) {
    char bin[1024];
    FILE *cue = fopen(cue_path, "rb");
    if (!cue) return 0;
    if (disc) { fclose(disc); disc = NULL; }
    char text[4096]; size_t n = fread(text, 1, sizeof text - 1, cue); fclose(cue); text[n] = 0;
    /* directory of the cue */
    char dir[1024]; strncpy(dir, cue_path, sizeof dir - 1); dir[sizeof dir - 1] = 0;
    char *slash = strrchr(dir, '\\'); char *slash2 = strrchr(dir, '/');
    if (slash2 > slash) slash = slash2;
    if (slash) slash[1] = 0; else dir[0] = 0;
    char *q = strstr(text, "FILE \"");
    if (q) {
        q += 6; char *e = strchr(q, '"');
        if (e) { *e = 0; snprintf(bin, sizeof bin, "%s%s", dir, q); disc = fopen(bin, "rb"); }
    }
    if (!disc) {
        /* the .bin was renamed: try the cue name with .bin */
        snprintf(bin, sizeof bin, "%s", cue_path);
        char *dot = strrchr(bin, '.');
        if (dot) strcpy(dot, ".bin");
        disc = fopen(bin, "rb");
    }
    if (!disc) return 0;
    fseek(disc, 0, SEEK_END);
    disc_sectors = (uint32_t)(ftell(disc) / SECTOR_RAW);
    fprintf(stderr, "[cdrom] %s: %u sectors\n", bin, disc_sectors);
    return 1;
}

static void read_sector(uint32_t lba) {
    memset(sector, 0, sizeof sector);
    if (disc && lba < disc_sectors) {
        fseek(disc, (long)lba * SECTOR_RAW, SEEK_SET);
        if (fread(sector, 1, SECTOR_RAW, disc) != SECTOR_RAW) memset(sector, 0, sizeof sector);
    }
    memcpy(last_header, sector + 12, 8);
}

/* Read a file in the root folder of the disc (ISO 9660) into buf; returns its size, 0 if
 * it is not there or larger than max. Used to load the game's program at start-up. */
uint32_t cdrom_load_file(const char *name, uint8_t *buf, uint32_t max) {
    size_t len = strlen(name);
    uint32_t dir, size;
    read_sector(16);                                   /* primary volume descriptor */
    const uint8_t *d = sector + 24;
    if (memcmp(d + 1, "CD001", 5) != 0) return 0;
    memcpy(&dir, d + 156 + 2, 4); memcpy(&size, d + 156 + 10, 4);
    for (uint32_t s = 0; s < (size + 2047) / 2048 && s < 64; s++) {
        read_sector(dir + s);
        for (int p = 0; p + 33 < 2048 && d[p]; p += d[p]) {
            uint32_t lba, bytes;
            if (d[p + 32] < len || p + 33 + len > 2048 || memcmp(d + p + 33, name, len) != 0) continue;
            if (d[p + 32] > len && d[p + 33 + len] != ';') continue;
            memcpy(&lba, d + p + 2, 4); memcpy(&bytes, d + p + 10, 4);
            if (bytes > max) return 0;
            for (uint32_t o = 0; o < bytes; o += 2048) {
                read_sector(lba + o / 2048);
                memcpy(buf + o, d, bytes - o < 2048 ? bytes - o : 2048);
            }
            return bytes;
        }
    }
    return 0;
}

static uint64_t read_period(void) { return (mode & 0x80) ? SYSCLK / 150 : SYSCLK / 75; }

static void update_irq(void) {
    if (int_flag & int_enable & 7) irq_raise(IRQ_CDROM);
}

static void push(uint8_t type, const uint8_t *bytes, int len, uint64_t delay) {
    if (qlen == 8) return;
    Pending *p = &queue[qlen++];
    p->type = type; p->len = len; p->delay = delay;
    memcpy(p->bytes, bytes, (size_t)len);
}

static uint64_t deliver_at;

static uint64_t data_int_at;

static void schedule(void) {
    uint64_t t = UINT64_MAX;
    if (qlen && (int_flag & 7) == 0) t = deliver_at;
    else if (secq_n && (int_flag & 7) == 0 && data_int_at < t) t = data_int_at;
    if (reading && next_read_time < t) t = next_read_time;
    if (t != UINT64_MAX) sched_set(EV_CDROM, t);
    else sched_clear(EV_CDROM);
}

static void deliver_next(void) {
    Pending p = queue[0];
    memmove(queue, queue + 1, sizeof(Pending) * (size_t)(--qlen));
    memcpy(resp, p.bytes, (size_t)p.len); resp_len = p.len; resp_pos = 0;
    int_flag = (int_flag & ~7) | p.type;
    busy = 0;
    TRACE("[cdrom] INT%d (%d bytes) stat=%02X\n", p.type, p.len, stat);
    update_irq();
    if (qlen) deliver_at = sys_now() + queue[0].delay;
}

/* Announce the oldest buffered data sector with INT1. */
static void deliver_data(void) {
    memcpy(cur_sector, secq[secq_head], SECTOR_RAW);
    secq_head = (secq_head + 1) % SECQ; secq_n--;
    sector_ready = 1;
    resp[0] = stat; resp_len = 1; resp_pos = 0;
    int_flag = (int_flag & ~7) | 1;
    update_irq();
}

void cdrom_event(void) {
    uint64_t now = sys_now();
    if (qlen && (int_flag & 7) == 0 && now >= deliver_at) deliver_next();
    if (reading && now >= next_read_time) {
        next_read_time = now + read_period();
        read_sector(read_lba);
        int is_audio = (mode & 0x40) && (sector[18] & 0x04); /* XA audio goes to the SPU */
        read_lba++;
        if (is_audio) {
            int match = !(mode & 0x08) || (sector[16] == filter_file && sector[17] == filter_chan);
            if (match) xa_decode(sector, read_lba - 1);
        } else {
            stat = 0x22;
            if (secq_n == SECQ) { secq_head = (secq_head + 1) % SECQ; secq_n--; } /* overrun */
            memcpy(secq[(secq_head + secq_n) % SECQ], sector, SECTOR_RAW);
            secq_n++;
            if (secq_n == 1) data_int_at = now;
        }
    }
    if (secq_n && qlen == 0 && (int_flag & 7) == 0 && now >= data_int_at) deliver_data();
    schedule();
}

static void command(uint8_t c) {
    uint8_t r[8];
    uint64_t first = 25000; /* ~ time to the first response, system clock */
    TRACE("[cdrom] cmd %02X params=%d\n", c, nparams);
    busy = 1;
    switch (c) {
    case 0x01: r[0] = stat; push(3, r, 1, 0); break;                            /* Getstat */
    case 0x02:                                                                  /* Setloc */
        setloc_lba = (uint32_t)((unbcd(params[0]) * 60 + unbcd(params[1])) * 75 + unbcd(params[2])) - 150;
        setloc_pending = 1;
        r[0] = stat; push(3, r, 1, 0); break;
    case 0x06: case 0x1B:                                                       /* ReadN / ReadS */
        if (setloc_pending) { read_lba = setloc_lba; setloc_pending = 0; }
        reading = 1; stat = 0x22; sector_ready = 0; secq_n = 0;
        r[0] = stat; push(3, r, 1, 0);
        next_read_time = sys_now() + first + read_period();
        break;
    case 0x07: r[0] = stat; push(3, r, 1, 0); stat = 0x02; r[0] = stat; push(2, r, 1, 100000); break; /* MotorOn */
    case 0x08: r[0] = stat; push(3, r, 1, 0); reading = 0; secq_n = 0; stat = 0x00; r[0] = stat; push(2, r, 1, 100000); break; /* Stop */
    case 0x09:                                                                  /* Pause */
        r[0] = stat; push(3, r, 1, 0);
        reading = 0; secq_n = 0; stat = 0x02;
        r[0] = stat; push(2, r, 1, 70000);
        break;
    case 0x0A:                                                                  /* Init */
        mode = 0; reading = 0; secq_n = 0; stat = 0x02;
        r[0] = stat; push(3, r, 1, 0); push(2, r, 1, 80000);
        break;
    case 0x0B: muted = 1; r[0] = stat; push(3, r, 1, 0); break;                 /* Mute */
    case 0x0C: muted = 0; r[0] = stat; push(3, r, 1, 0); break;                 /* Demute */
    case 0x0D:                                                                  /* Setfilter */
        filter_file = params[0]; filter_chan = params[1];
        r[0] = stat; push(3, r, 1, 0); break;
    case 0x0E: mode = params[0]; r[0] = stat; push(3, r, 1, 0); break; /* Setmode */
    case 0x0F: r[0] = stat; r[1] = mode; r[2] = 0; r[3] = 0; r[4] = 0; push(3, r, 5, 0); break; /* Getparam */
    case 0x10: push(3, last_header, 8, 0); break;                              /* GetlocL */
    case 0x11: {                                                                /* GetlocP */
        uint32_t l = read_lba + 150;
        uint8_t m = bcd((int)(l / 4500)), s = bcd((int)(l / 75 % 60)), f = bcd((int)(l % 75));
        uint8_t p[8] = {1, 1, m, bcd(((int)(l / 75 % 60))), f, m, s, f};
        push(3, p, 8, 0); break;
    }
    case 0x13: r[0] = stat; r[1] = 1; r[2] = 1; push(3, r, 3, 0); break;       /* GetTN: one track */
    case 0x14: {                                                                /* GetTD */
        uint32_t l = params[0] == 0 ? disc_sectors + 150 : 150;
        r[0] = stat; r[1] = bcd((int)(l / 4500)); r[2] = bcd((int)(l / 75 % 60));
        push(3, r, 3, 0); break;
    }
    case 0x15: case 0x16:                                                       /* SeekL / SeekP */
        if (setloc_pending) { read_lba = setloc_lba; setloc_pending = 0; }
        reading = 0; secq_n = 0; stat = 0x42; r[0] = stat; push(3, r, 1, 0);
        stat = 0x02; r[0] = stat; push(2, r, 1, 150000);
        break;
    case 0x19:                                                                  /* Test */
        if (params[0] == 0x20) { uint8_t v[4] = {0x94, 0x09, 0x19, 0xC0}; push(3, v, 4, 0); }
        else { r[0] = stat; push(3, r, 1, 0); }
        break;
    case 0x1A: {                                                                /* GetID: licensed Europe disc */
        r[0] = stat; push(3, r, 1, 0);
        uint8_t id[8] = {0x02, 0x00, 0x20, 0x00, 'S', 'C', 'E', 'E'};
        push(2, id, 8, 30000);
        break;
    }
    case 0x1E: r[0] = stat; push(3, r, 1, 0); push(2, r, 1, 200000); break;   /* ReadTOC */
    default:
        fprintf(stderr, "[cdrom] command %02X not implemented\n", c);
        { uint8_t e[2] = {(uint8_t)(stat | 1), 0x40}; push(5, e, 2, 0); }
    }
    nparams = 0;
    if ((int_flag & 7) == 0 && qlen) deliver_at = sys_now() + first;
    schedule();
}

uint32_t cdrom_read(uint32_t addr) {
    switch (addr & 3) {
    case 0: {
        uint8_t s = (uint8_t)index_reg;
        if (nparams == 0) s |= 0x08;
        if (nparams < 16) s |= 0x10;
        if (resp_pos < resp_len) s |= 0x20;
        if (data_pos < data_len) s |= 0x40;
        if (busy) s |= 0x80;
        return s;
    }
    case 1: return resp_pos < resp_len ? resp[resp_pos++] : 0;
    case 2: return data_pos < data_len ? data_buf[data_pos++] : 0;
    case 3: return (index_reg & 1) ? (0xE0u | int_flag) : (0xE0u | int_enable);
    }
    return 0;
}

void cdrom_write(uint32_t addr, uint32_t v) {
    uint8_t b = (uint8_t)v;
    int reg = (int)(addr & 3);
    if (reg) TRACE("[cdrom] write idx%d reg%d = %02X\n", index_reg, reg, b);
    if (reg == 0) { index_reg = b & 3; return; }
    switch (index_reg * 4 + reg) {
    case 0 * 4 + 1: command(b); break;
    case 0 * 4 + 2: if (nparams < 16) params[nparams++] = b; break;
    case 0 * 4 + 3: /* request register */
        if (b & 0x80) {
            if (sector_ready && data_pos >= data_len) {
                if (mode & 0x20) { memcpy(data_buf, cur_sector + 12, 0x924); data_len = 0x924; }
                else { memcpy(data_buf, cur_sector + 24, 0x800); data_len = 0x800; }
                data_pos = 0;
                sector_ready = 0;
            }
        } else {
            data_len = data_pos = 0;
        }
        break;
    case 1 * 4 + 2: int_enable = b & 0x1F; update_irq(); break;
    case 1 * 4 + 3:
        int_flag &= (uint8_t)~(b & 0x1F);
        if (b & 0x40) nparams = 0;
        if ((int_flag & 7) == 0) {
            resp_len = resp_pos = 0;
            if (qlen) deliver_at = sys_now() + 2000;
            else if (secq_n) data_int_at = sys_now() + 2000;
        }
        schedule();
        break;
    case 2 * 4 + 2: vol_pending[0] = b; break;   /* left -> left */
    case 2 * 4 + 3: vol_pending[1] = b; break;   /* left -> right */
    case 3 * 4 + 1: vol_pending[2] = b; break;   /* right -> right */
    case 3 * 4 + 2: vol_pending[3] = b; break;   /* right -> left */
    case 3 * 4 + 3: if (b & 0x20) memcpy(vol, vol_pending, 4); break; /* apply */
    default: break;
    }
}

uint32_t cdrom_dma_word(void) {
    uint32_t w = 0;
    for (int i = 0; i < 4; i++) w |= (uint32_t)(data_pos < data_len ? data_buf[data_pos++] : 0) << (8 * i);
    return w;
}
