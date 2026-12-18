/* High-level emulation of the PS1 BIOS calls the game makes (A0/B0/C0 tables
 * and syscalls), plus BIOS-style interrupt dispatch. Function numbers follow
 * the public BIOS documentation (psx-spx). */
#include "hw.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#define A0 c->r[4]
#define A1 c->r[5]
#define A2 c->r[6]
#define A3 c->r[7]
#define V0 c->r[2]
#define SP c->r[29]

static uint32_t stack_arg(Cpu *c, int n) { return mem_r32(SP + 0x10 + 4 * (n - 4)); }
static uint32_t arg(Cpu *c, int n) { return n < 4 ? c->r[4 + n] : stack_arg(c, n); }

/* ---- small helpers on emulated memory ----------------------------------------- */

static size_t ram_strlen(uint32_t a) { size_t n = 0; while (mem_r8(a + n)) n++; return n; }
static void ram_cstr(uint32_t a, char *out, size_t cap) {
    size_t i = 0;
    for (; i + 1 < cap; i++) { char ch = (char)mem_r8(a + i); if (!ch) break; out[i] = ch; }
    out[i] = 0;
}

/* ---- heap (InitHeap/malloc/free) ------------------------------------------------
 * Blocks in emulated RAM: header word = size | used bit, payload follows. */

static uint32_t heap_base, heap_end;

static void heap_init(uint32_t base, uint32_t size) {
    heap_base = (base + 3) & ~3u;
    heap_end = (base + size) & ~3u;
    mem_w32(heap_base, (heap_end - heap_base) & ~1u);
}

static uint32_t heap_alloc(uint32_t size) {
    size = (size + 7) & ~3u; /* header + rounding */
    for (uint32_t p = heap_base; p && p < heap_end;) {
        uint32_t h = mem_r32(p), len = h & ~1u;
        if (!len) break;
        if (!(h & 1)) {
            /* merge following free blocks */
            for (uint32_t q = p + len; q < heap_end && !(mem_r32(q) & 1) && (mem_r32(q) & ~1u); q = p + len)
                len += mem_r32(q) & ~1u;
            if (len >= size) {
                if (len - size >= 16) { mem_w32(p + size, len - size); len = size; }
                mem_w32(p, len | 1);
                return p + 4;
            }
            mem_w32(p, len);
        }
        p += len;
    }
    fprintf(stderr, "[bios] malloc(%u) failed\n", size);
    return 0;
}

static void heap_free(uint32_t ptr) {
    if (ptr) mem_w32(ptr - 4, mem_r32(ptr - 4) & ~1u);
}

/* ---- printf ----------------------------------------------------------------- */

static void bios_printf(Cpu *c, uint32_t fmt, int first_arg) {
    char out[1024]; size_t o = 0;
    int ai = first_arg;
    for (uint32_t p = fmt; o < sizeof out - 64;) {
        char ch = (char)mem_r8(p++);
        if (!ch) break;
        if (ch != '%') { out[o++] = ch; continue; }
        char spec[16]; int s = 0; spec[s++] = '%';
        for (;;) {
            ch = (char)mem_r8(p++);
            if (!ch) { p--; break; }
            if (s < 12 && strchr("-+ #0123456789.lh", ch)) { if (ch != 'l' && ch != 'h') spec[s++] = ch; continue; }
            break;
        }
        if (ch == '%') { out[o++] = '%'; continue; }
        spec[s++] = ch; spec[s] = 0;
        uint32_t v = arg(c, ai++);
        switch (ch) {
        case 'd': case 'i': o += snprintf(out + o, sizeof out - o, spec, (int)v); break;
        case 'u': case 'x': case 'X': case 'o': case 'c': o += snprintf(out + o, sizeof out - o, spec, v); break;
        case 'p': o += snprintf(out + o, sizeof out - o, "%08X", v); break;
        case 's': { char str[256]; ram_cstr(v, str, sizeof str); o += snprintf(out + o, sizeof out - o, spec, str); break; }
        default: ai--; break;
        }
        if (o > sizeof out - 64) o = sizeof out - 64;
    }
    out[o] = 0;
    fprintf(stderr, "[tty] %s", out);
    if (o && out[o - 1] != '\n') fputc('\n', stderr);
}

/* ---- interrupt handling --------------------------------------------------------- */

static uint32_t int_chain[4];       /* SysEnqIntRP priority lists (RAM pointers) */
static uint32_t custom_exit;        /* SetCustomExitFromException buffer */
static int clear_rcnt[4] = {1, 1, 1, 1};
static int clear_pad = 1;
static jmp_buf irq_jb;
static int irq_jb_valid;

/* Events (OpenEvent etc.) */
#define MAX_EVENTS 32
typedef struct { int used; uint32_t cls, spec, mode, func; int enabled, ready; } Event;
static Event events[MAX_EVENTS];

static void deliver_event(Cpu *c, uint32_t cls, uint32_t spec) {
    for (int i = 0; i < MAX_EVENTS; i++) {
        Event *e = &events[i];
        if (!e->used || !e->enabled || e->cls != cls || e->spec != spec) continue;
        if (e->mode == 0x1000 && e->func) {
            Cpu saved = *c;
            recomp_call(c, e->func);
            uint64_t cyc = c->cycles; *c = saved; c->cycles = cyc;
        } else {
            e->ready = 1;
        }
    }
}

static void call_saved(Cpu *c, uint32_t fn) {
    c->r[31] = 0; /* returning to 0 just ends the call */
    recomp_call(c, fn);
}

void bios_take_irq(Cpu *c) {
    Cpu saved = *c;
    uint32_t stat = irq_read(0x1F801070) & irq_read(0x1F801074);

    /* BIOS root counter / vblank handling (EnqueueTimerAndVblankIrqs). */
    static const int rc_irq[4] = {IRQ_TIMER0, IRQ_TIMER1, IRQ_TIMER2, IRQ_VBLANK};
    for (int n = 0; n < 4; n++) {
        if (!(stat & (1u << rc_irq[n]))) continue;
        deliver_event(c, 0xF2000000u + n, 2);
        if (clear_rcnt[n]) irq_write(0x1F801070, ~(1u << rc_irq[n]));
    }

    /* Priority chains: entry = {next, func2, func1, 0}; func1 checks, func2 handles. */
    for (int prio = 0; prio < 4; prio++) {
        for (uint32_t e = int_chain[prio], guard = 0; e && guard < 32; e = mem_r32(e), guard++) {
            uint32_t f1 = mem_r32(e + 8), f2 = mem_r32(e + 4);
            if (!f1) continue;
            call_saved(c, f1);
            if (V0 && f2) { A0 = V0; call_saved(c, f2); }
        }
    }

    /* The game's own handler (PsyQ installs one with SetCustomExitFromException).
     * It ends with ReturnFromException, which longjmps back here. */
    if (custom_exit) {
        uint32_t b = custom_exit;
        uint32_t pc = mem_r32(b);
        SP = mem_r32(b + 4);
        c->r[30] = mem_r32(b + 8);
        for (int i = 0; i < 8; i++) c->r[16 + i] = mem_r32(b + 12 + 4 * i);
        c->r[28] = mem_r32(b + 44);
        c->r[31] = 0;
        c->r[2] = 1; /* setjmp "returns" 1 */
        irq_jb_valid = 1;
        if (setjmp(irq_jb) == 0) recomp_call(c, pc);
        irq_jb_valid = 0;
    }
    uint64_t cyc = c->cycles;
    *c = saved;
    c->cycles = cyc;
}

/* ---- kernel function tables -----------------------------------------------------
 * Some libraries read the BIOS tables (GetB0Table etc.) and patch kernel code
 * found through them. Under HLE the tables live at their usual addresses and
 * point at an unused kernel area; calls into that area are routed back here. */
#define KTAB_A0 0x0200u
#define KTAB_B0 0x0874u
#define KTAB_C0 0x0674u
#define KDEV 0x7000u         /* the device table, then its name */
#define KFAKE_BASE 0x4000u   /* fake function bodies: KFAKE_BASE + table*0x1000 + n*8 */

static void build_kernel_tables(void) {
    for (uint32_t n = 0; n < 0xC0; n++) mem_w32(KTAB_A0 + 4 * n, KFAKE_BASE + 0x0000 + n * 8);
    for (uint32_t n = 0; n < 0x60; n++) mem_w32(KTAB_B0 + 4 * n, KFAKE_BASE + 0x1000 + n * 8);
    for (uint32_t n = 0; n < 0x20; n++) mem_w32(KTAB_C0 + 4 * n, KFAKE_BASE + 0x2000 + n * 8);
    /* The device table (address at 0x150, size at 0x154; 0x50 bytes a device: name at 0,
     * firstfile at 0x34), with the memory cards. Project Phantasma's library looks its
     * "bu" up before firstfile, to hook it, and reports no files without it. */
    mem_w32(0x150, KDEV); mem_w32(0x154, 0x50);
    for (uint32_t i = 0; i < 0x50; i += 4) mem_w32(KDEV + i, 0);
    mem_w32(KDEV, KDEV + 0x50);
    mem_w8(KDEV + 0x50, 'b'); mem_w8(KDEV + 0x51, 'u'); mem_w8(KDEV + 0x52, 0);
    mem_w32(KDEV + 0x34, KFAKE_BASE + 0x1000 + 0x42 * 8);
}

int bios_fake_call(Cpu *c, uint32_t addr) {
    uint32_t a = addr & 0x1FFFFFFFu;
    if (a < KFAKE_BASE || a >= KFAKE_BASE + 0x3000) return 0;
    static const uint32_t tables[3] = {0xA0, 0xB0, 0xC0};
    uint32_t t = (a - KFAKE_BASE) >> 12;
    c->r[9] = ((a - KFAKE_BASE) & 0xFFF) / 8;
    bios_call(c, tables[t]);
    return 1;
}

/* ---- controllers (InitPad/StartPad) ------------------------------------------------ */

static uint32_t pad_buf[2], pad_len[2];
static int pad_started;
uint16_t host_pad_buttons(int port);   /* active-low PS1 button bits, 0xFFFF = nothing pressed */

/* Events posted by devices (memory card) are delivered a few frames later. */
#define MAX_POSTED 16
static struct { uint32_t cls, spec; int frames; } posted[MAX_POSTED];
static int n_posted;

void bios_post_event(uint32_t cls, uint32_t spec, int delay_frames) {
    if (n_posted == MAX_POSTED) return;
    posted[n_posted].cls = cls; posted[n_posted].spec = spec; posted[n_posted].frames = delay_frames;
    n_posted++;
}

static void deliver_posted(void) {
    for (int i = 0; i < n_posted;) {
        if (--posted[i].frames > 0) { i++; continue; }
        uint32_t cls = posted[i].cls, spec = posted[i].spec;
        memmove(&posted[i], &posted[i + 1], sizeof posted[0] * (size_t)(n_posted - i - 1));
        n_posted--;
        TRACE("[bios] deliver %08X:%04X\n", cls, spec);
        deliver_event(g_cpu, cls, spec);
    }
}

void bios_vblank(void) {
    deliver_posted();
    if (!pad_started) return;
    for (int p = 0; p < 2; p++) {
        if (!pad_buf[p] || pad_len[p] < 4) continue;
        if (p == 0) {
            uint16_t b = host_pad_buttons(0);
            mem_w8(pad_buf[p] + 0, 0x00);      /* ok */
            mem_w8(pad_buf[p] + 1, 0x41);      /* digital pad */
            mem_w8(pad_buf[p] + 2, b & 0xFF);
            mem_w8(pad_buf[p] + 3, b >> 8);
        } else {
            mem_w8(pad_buf[p] + 0, 0xFF);      /* nothing connected */
        }
    }
}

/* ---- syscalls ------------------------------------------------------------------- */

void bios_syscall(Cpu *c) {
    TRACE("[bios] syscall %u ra=%08X\n", A0, c->r[31]);
    switch (A0) {
    case 0: break;
    /* The real BIOS changes SR bits 0x404 from inside the syscall exception,
     * where IEc has been shifted to IEp; called directly the bits are IEc|IM2. */
    case 1: /* EnterCriticalSection */
        V0 = (c->cop0[12] & 0x401) == 0x401;
        c->cop0[12] &= ~0x401u;
        break;
    case 2: /* ExitCriticalSection */
        c->cop0[12] |= 0x401;
        c->next_event = 0; /* pending interrupts may now be taken */
        break;
    default:
        fprintf(stderr, "[bios] syscall %u not implemented\n", A0);
    }
}

/* ---- the call tables --------------------------------------------------------------- */

static void unimpl(Cpu *c, uint32_t t, uint32_t n) {
    static uint8_t seen[3][256];
    int ti = t == 0xA0 ? 0 : t == 0xB0 ? 1 : 2;
    if (!seen[ti][n & 0xFF]++)
        fprintf(stderr, "[bios] %02X:%02X not implemented (a0=%08X a1=%08X ra=%08X)\n", t, n, A0, A1, c->r[31]);
    V0 = 0;
}

static uint32_t rand_seed = 1;

static void call_a0(Cpu *c, uint32_t n) {
    switch (n) {
    case 0x13: { /* setjmp */
        uint32_t b = A0;
        mem_w32(b, c->r[31]); mem_w32(b + 4, SP); mem_w32(b + 8, c->r[30]);
        for (int i = 0; i < 8; i++) mem_w32(b + 12 + 4 * i, c->r[16 + i]);
        mem_w32(b + 44, c->r[28]);
        V0 = 0; break;
    }
    case 0x15: { uint32_t d = A0 + (uint32_t)ram_strlen(A0), s = A1; uint8_t ch; do { ch = (uint8_t)mem_r8(s++); mem_w8(d++, ch); } while (ch); V0 = A0; break; } /* strcat */
    case 0x17: { uint32_t a = A0, b = A1; int r; for (;; a++, b++) { int x = mem_r8(a), y = mem_r8(b); r = x - y; if (r || !x) break; } V0 = (uint32_t)r; break; } /* strcmp */
    case 0x18: { uint32_t a = A0, b = A1, n2 = A2; int r = 0; for (; n2; a++, b++, n2--) { int x = mem_r8(a), y = mem_r8(b); r = x - y; if (r || !x) break; } V0 = (uint32_t)r; break; } /* strncmp */
    case 0x19: { uint32_t d = A0, s = A1; uint8_t ch; do { ch = (uint8_t)mem_r8(s++); mem_w8(d++, ch); } while (ch); V0 = A0; break; } /* strcpy */
    case 0x1A: { uint32_t d = A0, s = A1, n2 = A2; uint8_t ch = 1; for (; n2; n2--) { if (ch) ch = (uint8_t)mem_r8(s++); mem_w8(d++, ch); } V0 = A0; break; } /* strncpy */
    case 0x1B: V0 = (uint32_t)ram_strlen(A0); break; /* strlen */
    case 0x25: V0 = (A0 >= 'a' && A0 <= 'z') ? A0 - 32 : A0; break; /* toupper */
    case 0x26: V0 = (A0 >= 'A' && A0 <= 'Z') ? A0 + 32 : A0; break; /* tolower */
    case 0x27: for (uint32_t i = 0; i < A2; i++) mem_w8(A1 + i, mem_r8(A0 + i)); break; /* bcopy(src,dst,n) */
    case 0x28: for (uint32_t i = 0; i < A1; i++) mem_w8(A0 + i, 0); break; /* bzero */
    case 0x2A: for (uint32_t i = 0; i < A2; i++) mem_w8(A0 + i, mem_r8(A1 + i)); V0 = A0; break; /* memcpy */
    case 0x2B: for (uint32_t i = 0; i < A2; i++) mem_w8(A0 + i, A1); V0 = A0; break; /* memset */
    case 0x2C: /* memmove */
        if (A0 < A1) for (uint32_t i = 0; i < A2; i++) mem_w8(A0 + i, mem_r8(A1 + i));
        else for (uint32_t i = A2; i; i--) mem_w8(A0 + i - 1, mem_r8(A1 + i - 1));
        V0 = A0; break;
    case 0x2D: { int r = 0; for (uint32_t i = 0; i < A2 && !r; i++) r = (int)mem_r8(A0 + i) - (int)mem_r8(A1 + i); V0 = (uint32_t)r; break; } /* memcmp */
    case 0x2F: rand_seed = rand_seed * 1103515245u + 12345u; V0 = (rand_seed >> 16) & 0x7FFF; break; /* rand */
    case 0x30: rand_seed = A0; break; /* srand */
    case 0x33: V0 = heap_alloc(A0); break; /* malloc */
    case 0x34: heap_free(A0); break; /* free */
    case 0x37: { uint32_t n2 = A0 * A1; V0 = heap_alloc(n2); for (uint32_t i = 0; V0 && i < n2; i++) mem_w8(V0 + i, 0); break; } /* calloc */
    case 0x39: heap_init(A0, A1); break; /* InitHeap */
    case 0x3C: fputc((int)A0, stderr); break; /* putchar */
    case 0x3E: { char s[512]; ram_cstr(A0, s, sizeof s); fprintf(stderr, "[tty] %s\n", s); break; } /* puts */
    case 0x3F: bios_printf(c, A0, 1); break; /* printf */
    case 0x44: overlay_ram_written(0, 0); break; /* FlushCache: code may have been loaded */
    case 0x49: gpu_write(0x1F801814, A0); break; /* GPU_cw (GP1) */
    case 0x4D: V0 = gpu_read(0x1F801814); break; /* GetGPUStatus */
    case 0x56: case 0x72: break; /* CdRemove / _96_remove */
    case 0x55: case 0x70: V0 = 1; break; /* _bu_init (memory card file system) */
    case 0xAB: case 0xAC: memcard_info(A0); V0 = 1; break; /* _card_info / _card_load */
    case 0xAD: V0 = 0; break;                              /* _card_auto */
    case 0x96: case 0x97: case 0x98: case 0x99: break; /* Add*Device */
    case 0x9F: break; /* SetMem */
    default: unimpl(c, 0xA0, n);
    }
}

static int find_event(uint32_t h) {
    int i = (int)(h & 0xFFFF);
    return ((h & 0xFFFF0000u) == 0xF1000000u && i < MAX_EVENTS && events[i].used) ? i : -1;
}

static void call_b0(Cpu *c, uint32_t n) {
    switch (n) {
    case 0x07: deliver_event(c, A0, A1); break; /* DeliverEvent */
    case 0x08: { /* OpenEvent(class, spec, mode, func) */
        int i = 0;
        while (i < MAX_EVENTS && events[i].used) i++;
        if (i == MAX_EVENTS) { V0 = 0xFFFFFFFFu; break; }
        events[i] = (Event){1, A0, A1, A2, A3, 0, 0};
        V0 = 0xF1000000u | (uint32_t)i;
        break;
    }
    case 0x09: { int i = find_event(A0); if (i >= 0) events[i].used = 0; V0 = 1; break; } /* CloseEvent */
    case 0x0A: /* WaitEvent: we cannot block here; report ready */
    case 0x0B: { /* TestEvent */
        int i = find_event(A0);
        V0 = (i >= 0 && events[i].ready) ? 1 : 0;
        if (i >= 0 && events[i].ready) events[i].ready = 0;
        if (n == 0x0A) V0 = 1;
        break;
    }
    case 0x0C: { int i = find_event(A0); if (i >= 0) events[i].enabled = 1; V0 = 1; break; } /* EnableEvent */
    case 0x0D: { int i = find_event(A0); if (i >= 0) events[i].enabled = 0; V0 = 1; break; } /* DisableEvent */
    case 0x17: /* ReturnFromException */
        if (irq_jb_valid) longjmp(irq_jb, 1);
        break;
    case 0x18: custom_exit = 0; break; /* SetDefaultExitFromException */
    case 0x19: custom_exit = A0; break; /* SetCustomExitFromException */
    case 0x20: { for (int i = 0; i < MAX_EVENTS; i++) if (events[i].used && events[i].cls == A0 && events[i].spec == A1) events[i].ready = 0; break; } /* UnDeliverEvent */
    case 0x32: { /* open(name, mode): memory cards only ("bu00:", "bu10:") */
        char name[64]; ram_cstr(A0, name, sizeof name);
        V0 = (uint32_t)memcard_open(name, A1);
        TRACE("[bios] open(\"%s\", %X) -> %d\n", name, A1, (int32_t)V0);
        break;
    }
    case 0x33: V0 = (uint32_t)memcard_lseek(A0, (int32_t)A1, A2); break;  /* lseek */
    case 0x34: V0 = (uint32_t)memcard_rw(A0, A1, A2, 0); break;            /* read */
    case 0x35: /* write */
        if (A0 == 1) { for (uint32_t i = 0; i < A2; i++) fputc(mem_r8(A1 + i), stderr); V0 = A2; }
        else V0 = (uint32_t)memcard_rw(A0, A1, A2, 1);
        break;
    case 0x36: V0 = (uint32_t)memcard_close(A0); break;                     /* close */
    case 0x37: V0 = 0xFFFFFFFFu; break;                                     /* ioctl */
    case 0x41: { char d[64]; ram_cstr(A0, d, sizeof d); V0 = (uint32_t)memcard_format(d); break; } /* format */
    case 0x42: { char d[64]; ram_cstr(A0, d, sizeof d); V0 = memcard_firstfile(d, A1); break; }   /* firstfile */
    case 0x43: V0 = memcard_nextfile(A0); break;                                                  /* nextfile */
    case 0x44: { char a[64], b[64]; ram_cstr(A0, a, sizeof a); ram_cstr(A1, b, sizeof b); V0 = (uint32_t)memcard_rename(a, b); break; } /* rename */
    case 0x45: { char d[64]; ram_cstr(A0, d, sizeof d); V0 = (uint32_t)memcard_erase(d); break; } /* erase */
    case 0x4E: memcard_sector(A0, A1, A2, 1); V0 = 1; break;               /* _card_write */
    case 0x4F: memcard_sector(A0, A1, A2, 0); V0 = 1; break;               /* _card_read */
    case 0x50: break;                                                       /* _new_card */
    case 0x54: case 0x55: V0 = 0; break;                                    /* _get_errno / _get_error */
    case 0x5C: case 0x5D: V0 = 1; break;                                    /* _card_status / _card_wait */
    case 0x47: case 0x48: V0 = 1; break; /* AddDrv / DelDrv */
    case 0x3D: fputc((int)A0, stderr); break; /* putchar */
    case 0x3F: { char s[512]; ram_cstr(A0, s, sizeof s); fprintf(stderr, "[tty] %s\n", s); break; } /* puts */
    case 0x5B: clear_pad = (int)A0; break; /* ChangeClearPad */
    case 0x12: /* InitPad(buf1, size1, buf2, size2) */
        pad_buf[0] = A0; pad_len[0] = A1; pad_buf[1] = A2; pad_len[1] = A3;
        V0 = 1; break;
    case 0x13: pad_started = 1; V0 = 1; break;   /* StartPad */
    case 0x14: pad_started = 0; break;           /* StopPad */
    case 0x4A: case 0x4B: case 0x4C: V0 = 1; break; /* InitCard / StartCard / StopCard */
    case 0x56: V0 = KTAB_C0; break;              /* GetC0Table */
    case 0x57: V0 = KTAB_B0; break;              /* GetB0Table */
    default: unimpl(c, 0xB0, n);
    }
}

static void call_c0(Cpu *c, uint32_t n) {
    switch (n) {
    case 0x02: { /* SysEnqIntRP(prio, entry) */
        uint32_t p = A0 & 3;
        mem_w32(A1, int_chain[p]);
        int_chain[p] = A1;
        V0 = 1; break;
    }
    case 0x03: { /* SysDeqIntRP(prio, entry) */
        uint32_t p = A0 & 3, prev = 0;
        for (uint32_t e = int_chain[p]; e; prev = e, e = mem_r32(e)) {
            if (e != A1) continue;
            if (prev) mem_w32(prev, mem_r32(e)); else int_chain[p] = mem_r32(e);
            break;
        }
        V0 = 1; break;
    }
    case 0x0A: /* ChangeClearRCnt(t, flag): returns old flag */
        V0 = (uint32_t)clear_rcnt[A0 & 3];
        clear_rcnt[A0 & 3] = (int)A1;
        break;
    default: unimpl(c, 0xC0, n);
    }
}

void bios_call(Cpu *c, uint32_t table) {
    uint32_t n = c->r[9] & 0xFF;
    TRACE("[bios] %02X:%02X a0=%08X a1=%08X ra=%08X\n", table, n, A0, A1, c->r[31]);
    diag_bios(table, n, c->r[31]);
    if (table == 0xA0) call_a0(c, n);
    else if (table == 0xB0) call_b0(c, n);
    else call_c0(c, n);
}

void bios_init(void) {
    memset(events, 0, sizeof events);
    int_chain[0] = int_chain[1] = int_chain[2] = int_chain[3] = 0;
    custom_exit = 0;
    build_kernel_tables();
}
