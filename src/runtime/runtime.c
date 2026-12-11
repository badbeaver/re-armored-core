/* Minimal runtime for M1: memory, function lookup, and logging stubs for the
 * hardware the game talks to. Enough to link the recompiled code; the real
 * GPU/SPU/CD/GTE/BIOS implementations come in M2. */
#include "recomp.h"
#include "main_funcs.h"
#include "ov205_funcs.h"

#include <stdio.h>
#include <stdlib.h>

uint8_t psx_ram[PSX_RAM_SIZE];
uint8_t psx_scratch[PSX_SCRATCH_SIZE];

/* ---- function lookup ----------------------------------------------------- */

typedef struct Module {
    const char *name;
    const RecompFuncEntry *funcs;
    unsigned count;
} Module;

static const Module module_main = {"main", main_funcs, 0};
static Module modules[2];
static int module_count;

/* The engine overlay slot at 0x8004B418 holds one of FDAT.T entries 205-208. */
static const Module *overlay_engine;

void runtime_init(void) {
    modules[0] = module_main;
    modules[0].count = main_funcs_count;
    module_count = 1;
    static Module ov205;
    ov205.name = "ov205";
    ov205.funcs = ov205_funcs;
    ov205.count = ov205_funcs_count;
    overlay_engine = &ov205;
}

static RecompFunc find_in(const Module *m, uint32_t addr) {
    unsigned lo = 0, hi = m->count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (m->funcs[mid].addr < addr) lo = mid + 1;
        else hi = mid;
    }
    return (lo < m->count && m->funcs[lo].addr == addr) ? m->funcs[lo].fn : 0;
}

static RecompFunc lookup(uint32_t addr) {
    addr = (addr & 0x1FFFFFFFu) | 0x80000000u; /* normalise KUSEG/KSEG1 to KSEG0 */
    for (int i = 0; i < module_count; i++) {
        RecompFunc f = find_in(&modules[i], addr);
        if (f) return f;
    }
    if (overlay_engine) {
        RecompFunc f = find_in(overlay_engine, addr);
        if (f) return f;
    }
    return 0;
}

/* abort() opens a dialog in Debug builds on Windows; exit cleanly instead. */
static void fatal(void) {
    fflush(stdout);
    fflush(stderr);
    exit(3);
}

static void bios_call(Cpu *c, uint32_t table) {
    fprintf(stderr, "[bios] %02X:%02X not implemented\n", table, c->r[9] & 0xFF);
    c->r[2] = 0;
}

void recomp_call(Cpu *c, uint32_t addr) {
    uint32_t a = addr & 0x1FFFFFFFu;
    if (a == 0xA0 || a == 0xB0 || a == 0xC0) { bios_call(c, a); return; }
    RecompFunc f = lookup(addr);
    if (!f) {
        fprintf(stderr, "[recomp] call to unknown address %08X (ra=%08X)\n", addr, c->r[31]);
        fatal();
    }
    f(c);
}

void recomp_jump(Cpu *c, uint32_t addr) { recomp_call(c, addr); }

void recomp_syscall(Cpu *c, uint32_t pc) {
    fprintf(stderr, "[recomp] syscall %u at %08X not implemented\n", c->r[4], pc);
}
void recomp_break(Cpu *c, uint32_t pc, uint32_t code) {
    (void)c;
    fprintf(stderr, "[recomp] break %X at %08X\n", code, pc);
    fatal();
}
void recomp_invalid(Cpu *c, uint32_t pc, uint32_t word) {
    (void)c;
    fprintf(stderr, "[recomp] invalid instruction %08X at %08X\n", word, pc);
    fatal();
}

/* ---- hardware stubs -------------------------------------------------------- */

uint32_t io_read(uint32_t addr, int size) {
    fprintf(stderr, "[io] read%d %08X\n", size * 8, addr);
    return 0;
}
void io_write(uint32_t addr, uint32_t value, int size) {
    fprintf(stderr, "[io] write%d %08X = %08X\n", size * 8, addr, value);
}

void cop0_mtc0(Cpu *c, int reg, uint32_t v) { c->cop0[reg] = v; }
void cop0_rfe(Cpu *c) {
    uint32_t sr = c->cop0[12];
    c->cop0[12] = (sr & ~0xFu) | ((sr >> 2) & 0xFu);
}

uint32_t gte_mfc2(Cpu *c, int reg) { return c->gte_d[reg]; }
uint32_t gte_cfc2(Cpu *c, int reg) { return c->gte_c[reg]; }
void gte_mtc2(Cpu *c, int reg, uint32_t v) { c->gte_d[reg] = v; }
void gte_ctc2(Cpu *c, int reg, uint32_t v) { c->gte_c[reg] = v; }
void gte_cmd(Cpu *c, uint32_t op) {
    (void)c;
    fprintf(stderr, "[gte] command %07X not implemented\n", op);
}

int runtime_function_count(void) {
    return (int)(main_funcs_count + ov205_funcs_count);
}
