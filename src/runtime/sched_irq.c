/* Scheduler, interrupt controller and root counters (timers). */
#include "hw.h"

Cpu *g_cpu;

uint64_t sys_now(void) { return g_cpu->cycles * CPI; }

/* ---- scheduler ------------------------------------------------------------ */

static uint64_t ev_time[EV_COUNT];
static int ev_on[EV_COUNT];

void sched_set(int ev, uint64_t when) { ev_time[ev] = when; ev_on[ev] = 1; sched_update(); }
void sched_clear(int ev) { ev_on[ev] = 0; sched_update(); }

void sched_update(void) {
    uint64_t next = UINT64_MAX;
    for (int i = 0; i < EV_COUNT; i++)
        if (ev_on[i] && ev_time[i] < next) next = ev_time[i];
    if (irq_pending()) next = 0; /* deliver at the next check */
    g_cpu->next_event = next == UINT64_MAX ? UINT64_MAX : next / CPI;
}

static int in_irq;

void recomp_event(Cpu *c) {
    uint64_t now = sys_now();
    for (int guard = 0; guard < 64; guard++) {
        int due = -1;
        for (int i = 0; i < EV_COUNT; i++)
            if (ev_on[i] && ev_time[i] <= now && (due < 0 || ev_time[i] < ev_time[due])) due = i;
        if (due < 0) break;
        ev_on[due] = 0;
        switch (due) {
        case EV_VBLANK: {
            /* reschedule first: handlers may read the time */
            ev_time[EV_VBLANK] += CYCLES_PER_FRAME; ev_on[EV_VBLANK] = 1;
            timers_vblank();
            bios_vblank();
            gpu_vblank();
            irq_raise(IRQ_VBLANK);
            if (host_poll()) { fprintf(stderr, "window closed\n"); exit(0); }
            break;
        }
        case EV_TIMER0: case EV_TIMER1: case EV_TIMER2: timer_event(due - EV_TIMER0); break;
        case EV_CDROM: cdrom_event(); break;
        case EV_DMA: dma_event(); break;
        case EV_SIO: sio_event(); break;
        }
    }
    sched_update();
    /* Interrupts are taken when enabled in COP0 SR (IEc and IM2). */
    if (!in_irq && irq_pending() && (c->cop0[12] & 0x401) == 0x401) {
        in_irq = 1;
        TRACE("[irq] taking interrupt stat=%03X mask=%03X\n", irq_read(0x1F801070), irq_read(0x1F801074));
        bios_take_irq(c);
        in_irq = 0;
        sched_update();
        if (irq_pending()) c->next_event = c->cycles + 64; /* still pending: retry a little later */
    }
}

/* ---- interrupt controller --------------------------------------------------- */

static uint32_t i_stat, i_mask;

int irq_pending(void) { return (i_stat & i_mask) != 0; }

void irq_raise(int bit) {
    i_stat |= 1u << bit;
    if (g_cpu && irq_pending()) g_cpu->next_event = 0;
}

uint32_t irq_read(uint32_t addr) { return (addr & 4) ? i_mask : i_stat; }

void irq_write(uint32_t addr, uint32_t v) {
    TRACE("[irq] %s %08X (stat=%03X mask=%03X)\n", (addr & 4) ? "mask =" : "ack", v, i_stat, i_mask);
    if (addr & 4) i_mask = v & 0x7FF;
    else i_stat &= v; /* writing 0 acknowledges */
    if (g_cpu) sched_update();
}

/* ---- root counters -------------------------------------------------------------
 * Counter 0: system clock (dot clock not modelled). Counter 1: system clock or
 * hblank. Counter 2: system clock or system clock / 8. */

typedef struct {
    uint32_t mode, target;
    uint64_t base;      /* system time when the counter was last 0 (in its own units, scaled) */
    uint32_t value_at_base;
} Timer;
static Timer tm[3];

static uint32_t timer_div(int n) {
    uint32_t src = (tm[n].mode >> 8) & 3;
    if (n == 1 && (src & 1)) return CYCLES_PER_LINE;
    if (n == 2 && (src & 2)) return 8;
    return 1;
}

static uint32_t timer_value(int n) {
    uint64_t ticks = (sys_now() - tm[n].base) / timer_div(n) + tm[n].value_at_base;
    uint32_t wrap = (tm[n].mode & 8) && tm[n].target ? tm[n].target + 1 : 0x10000;
    return (uint32_t)(ticks % wrap);
}

static void timer_schedule(int n) {
    int irq_target = tm[n].mode & 0x10, irq_wrap = tm[n].mode & 0x20;
    if (!irq_target && !irq_wrap) { sched_clear(EV_TIMER0 + n); return; }
    uint32_t v = timer_value(n);
    uint32_t wrap = (tm[n].mode & 8) && tm[n].target ? tm[n].target + 1 : 0x10000;
    uint32_t goal = irq_target && tm[n].target > v ? tm[n].target : wrap;
    sched_set(EV_TIMER0 + n, sys_now() + (uint64_t)(goal - v) * timer_div(n));
}

void timer_event(int n) {
    tm[n].mode |= 0x800; /* "reached target" flag (overflow flag not distinguished) */
    irq_raise(IRQ_TIMER0 + n);
    timer_schedule(n);
}

void timers_vblank(void) { /* hblank-synchronised modes are not modelled */ }

uint32_t timer_read(uint32_t addr) {
    int n = (addr >> 4) & 3;
    if (n > 2) return 0;
    switch (addr & 0xF) {
    case 0: return timer_value(n);
    case 4: { uint32_t m = tm[n].mode; tm[n].mode &= ~0x1800u; return m | 0x400; }
    case 8: return tm[n].target;
    }
    return 0;
}

void timer_write(uint32_t addr, uint32_t v) {
    int n = (addr >> 4) & 3;
    if (n > 2) return;
    switch (addr & 0xF) {
    case 0: tm[n].base = sys_now(); tm[n].value_at_base = v & 0xFFFF; break;
    case 4: tm[n].mode = v & 0x3FF; tm[n].base = sys_now(); tm[n].value_at_base = 0; break;
    case 8: tm[n].target = v & 0xFFFF; break;
    }
    timer_schedule(n);
}
