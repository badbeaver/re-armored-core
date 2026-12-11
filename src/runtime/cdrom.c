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
        if (!is_audio) {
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
    case 0x0B: case 0x0C: case 0x0D: r[0] = stat; push(3, r, 1, 0); break;     /* Mute, Demute, Setfilter */
    case 0x0E: mode = params[0]; r[0] = stat; push(3, r, 1, 0); break;         /* Setmode */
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
    default: break; /* audio volume registers */
    }
}

uint32_t cdrom_dma_word(void) {
    uint32_t w = 0;
    for (int i = 0; i < 4; i++) w |= (uint32_t)(data_pos < data_len ? data_buf[data_pos++] : 0) << (8 * i);
    return w;
}
