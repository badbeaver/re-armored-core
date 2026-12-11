/* Runtime core: RAM, function lookup across modules and overlays, start-up. */
#include "hw.h"
#include "main_funcs.h"
#include "ov205_funcs.h"

#include <stdlib.h>
#include <string.h>

uint8_t psx_ram[PSX_RAM_SIZE];
uint8_t psx_scratch[PSX_SCRATCH_SIZE];
int g_trace;

/* ---- modules ------------------------------------------------------------------- */

typedef struct Module {
    const char *name;
    const RecompFuncEntry *funcs;
    const unsigned *count;
    const RecompSig *sig;
    const unsigned *sig_count;
} Module;

static const Module mod_main = {"main", main_funcs, &main_funcs_count, main_sig, &main_sig_count};

/* Candidates for the engine overlay slot at 0x8004B418 (FDAT.T entries 205-208).
 * Only 205 is recompiled so far. */
static const Module engine_candidates[] = {
    {"ov205", ov205_funcs, &ov205_funcs_count, ov205_sig, &ov205_sig_count},
};
#define ENGINE_LO 0x8004B418u
#define ENGINE_HI 0x800D0418u

static const Module *engine;     /* identified overlay, or NULL */
static int engine_dirty = 1;

void overlay_ram_written(uint32_t addr, uint32_t len) {
    if (len == 0 || (addr < ENGINE_HI && addr + len > ENGINE_LO)) engine_dirty = 1;
}

static int sig_matches(const Module *m) {
    for (unsigned i = 0; i < *m->sig_count; i++)
        if (mem_r32(m->sig[i].addr) != m->sig[i].word) return 0;
    return 1;
}

static void identify_engine(void) {
    engine_dirty = 0;
    const Module *found = NULL;
    for (size_t i = 0; i < sizeof engine_candidates / sizeof engine_candidates[0]; i++)
        if (sig_matches(&engine_candidates[i])) { found = &engine_candidates[i]; break; }
    if (found != engine)
        fprintf(stderr, "[overlay] engine slot now holds %s\n", found ? found->name : "unknown code");
    engine = found;
}

static RecompFunc find_in(const Module *m, uint32_t addr) {
    unsigned lo = 0, hi = *m->count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (m->funcs[mid].addr < addr) lo = mid + 1;
        else hi = mid;
    }
    return (lo < *m->count && m->funcs[lo].addr == addr) ? m->funcs[lo].fn : 0;
}

static RecompFunc lookup(uint32_t addr) {
    addr = (addr & 0x1FFFFFFFu) | 0x80000000u; /* KUSEG/KSEG1 -> KSEG0 */
    if (addr >= ENGINE_LO && addr < ENGINE_HI) {
        if (engine_dirty) identify_engine();
        return engine ? find_in(engine, addr) : 0;
    }
    return find_in(&mod_main, addr);
}

/* ---- services for generated code ------------------------------------------------ */

static void fatal(void) {
    fflush(stdout);
    fflush(stderr);
    exit(3);
}

void recomp_call(Cpu *c, uint32_t addr) {
    uint32_t a = addr & 0x1FFFFFFFu;
    if (a == 0xA0 || a == 0xB0 || a == 0xC0) { bios_call(c, a); return; }
    if (addr == 0) return; /* return address 0 marks the end of a runtime-made call */
    if (bios_fake_call(c, addr)) return;
    RecompFunc f = lookup(addr);
    if (!f) {
        fprintf(stderr, "[recomp] call to unknown address %08X (ra=%08X)\n", addr, c->r[31]);
        fatal();
    }
    f(c);
}

void recomp_jump(Cpu *c, uint32_t addr) { recomp_call(c, addr); }

void recomp_syscall(Cpu *c, uint32_t pc) { (void)pc; bios_syscall(c); }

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

void cop0_mtc0(Cpu *c, int reg, uint32_t v) {
    c->cop0[reg] = v;
    if (reg == 12) c->next_event = 0; /* interrupt enable may have changed */
}

void cop0_rfe(Cpu *c) {
    uint32_t sr = c->cop0[12];
    c->cop0[12] = (sr & ~0xFu) | ((sr >> 2) & 0xFu);
}

/* ---- start-up ----------------------------------------------------------------------- */

static Cpu cpu;

int runtime_function_count(void) {
    unsigned n = main_funcs_count;
    for (size_t i = 0; i < sizeof engine_candidates / sizeof engine_candidates[0]; i++) n += *engine_candidates[i].count;
    return (int)n;
}

void runtime_init(void) {
    g_cpu = &cpu;
    memset(&cpu, 0, sizeof cpu);
    bios_init();
    gpu_init();
    gte_reset(&cpu);
    sched_set(EV_VBLANK, CYCLES_PER_FRAME);
}

/* Load a PS-X EXE into RAM and run it. */
int runtime_boot(const char *exe_path, const char *cue_path) {
    if (cue_path && !cdrom_open(cue_path)) fprintf(stderr, "[cdrom] cannot open %s\n", cue_path);
    FILE *f = fopen(exe_path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", exe_path); return 1; }
    uint8_t hdr[0x800];
    if (fread(hdr, 1, sizeof hdr, f) != sizeof hdr || memcmp(hdr, "PS-X EXE", 8) != 0) {
        fprintf(stderr, "%s is not a PS-X EXE\n", exe_path); fclose(f); return 1;
    }
    uint32_t pc, gp, taddr, tsize, sp;
    memcpy(&pc, hdr + 0x10, 4); memcpy(&gp, hdr + 0x14, 4);
    memcpy(&taddr, hdr + 0x18, 4); memcpy(&tsize, hdr + 0x1C, 4); memcpy(&sp, hdr + 0x30, 4);
    size_t got = fread(mem_ptr(taddr), 1, tsize, f);
    fclose(f);
    fprintf(stderr, "[boot] loaded %zu bytes at %08X, entry %08X\n", got, taddr, pc);
    cpu.r[28] = gp;
    cpu.r[29] = sp ? sp : 0x801FFFF0u;
    cpu.r[30] = cpu.r[29];
    recomp_call(&cpu, pc);
    fprintf(stderr, "[boot] entry point returned\n");
    return 0;
}
