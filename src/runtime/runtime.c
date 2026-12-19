/* Runtime core: RAM, function lookup across modules and overlays, start-up. */
#include "hw.h"
#include <stdlib.h>
#include <string.h>

uint8_t psx_ram[PSX_RAM_SPAN];
const GameInfo *g_game;   /* the disc running (game.h): set by main.c before runtime_init */
uint32_t g_video_fps = 50, g_video_lines = 314;   /* hw.h */
uint32_t rc_tag_ram[PSX_RAM_SPAN / 4], rc_tag_scratch[PSX_SCRATCH_SIZE / 4];
uint8_t psx_scratch[PSX_SCRATCH_SIZE];
int g_trace;

/* ---- modules and overlay slots ---------------------------------------------------- */

/* Overlays share load addresses, so each slot is identified from RAM (by the
 * modules' fingerprints) whenever something was written into it. */
typedef struct Slot {
    const char *name;
    uint32_t lo, hi;
    const RecompModule *current;
    int dirty;
    const RecompModule *other;   /* a second match elsewhere in the slot (see identify) */
} Slot;
static Slot slots[] = {   /* where: game.h, set by runtime_init */
    {"engine", 0, 0, NULL, 1}, /* FDAT.T 205-208 */
    {"scene", 0, 0, NULL, 1},  /* FDAT.T scene modules */
    {"small", 0, 0, NULL, 1},  /* Project Phantasma only: FDAT.T 100-197 */
};
#define NSLOTS (sizeof slots / sizeof slots[0])
static const RecompModule *resident;

void overlay_ram_written(uint32_t addr, uint32_t len) {
    for (size_t i = 0; i < NSLOTS; i++)
        if (len == 0 || (addr < slots[i].hi && addr + len > slots[i].lo)) slots[i].dirty = 1;
}

static int sig_matches(const RecompModule *m) {
    for (unsigned i = 0; i < *m->sig_count; i++)
        if (mem_r32(m->sig[i].addr) != m->sig[i].word) return 0;
    return 1;
}

/* In Project Phantasma the mission slot lies inside the engine slot: the menu engine fills
 * all of it, the mission engines stop short and a mission module goes after them. So a
 * module belongs to the last slot that holds its first function. */
static Slot *slot_of(uint32_t addr) {
    for (size_t i = NSLOTS; i-- > 0;)
        if (addr >= slots[i].lo && addr < slots[i].hi) return &slots[i];
    return NULL;
}

static void identify(Slot *s) {
    s->dirty = 0;
    const RecompModule *found = NULL, *other = NULL;
    for (unsigned i = 0; i < *GI->module_count; i++) {
        const RecompModule *m = &GI->modules[i];
        if (m->resident || !*m->count || slot_of(m->funcs[0].addr) != s) continue;
        if (!sig_matches(m)) continue;
        if (!found) found = m;
        /* small modules load at one of several addresses: one from before can remain */
        else if (!other && m->funcs[0].addr != found->funcs[0].addr) other = m;
        else fprintf(stderr, "[overlay] %s slot: both %s and %s match\n", s->name, found->name, m->name);
    }
    s->other = other;
    if (found != s->current)
        fprintf(stderr, "[overlay] %s slot now holds %s\n", s->name, found ? found->name : "unknown code");
    s->current = found;
}

void overlay_report(void) {
    for (size_t i = 0; i < NSLOTS; i++)
        fprintf(stderr, "  %s slot: %s\n", slots[i].name, slots[i].current ? slots[i].current->name : "(none identified)");
}

static RecompFunc find_in(const RecompModule *m, uint32_t addr) {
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
    int in_slot = 0;
    for (size_t i = NSLOTS; i-- > 0;) {   /* the inner slot first (see slot_of) */
        Slot *s = &slots[i];
        if (addr < s->lo || addr >= s->hi) continue;
        in_slot = 1;
        if (s->dirty) identify(s);
        RecompFunc f = s->current ? find_in(s->current, addr) : 0;
        if (!f && s->other) f = find_in(s->other, addr);
        if (f) return f;
    }
    if (in_slot) return 0;
    if (!resident)
        for (unsigned i = 0; i < *GI->module_count; i++)
            if (GI->modules[i].resident) resident = &GI->modules[i];
    return resident ? find_in(resident, addr) : 0;
}

/* ---- services for generated code ------------------------------------------------ */

static void fatal(void) {
    fflush(stdout);
    fflush(stderr);
    host_error("The game ran into a problem and has to close.\nWhat happened is in acrecomp.log.");
    exit(3);
}

void recomp_call(Cpu *c, uint32_t addr) {
    uint32_t a = addr & 0x1FFFFFFFu;
    if (a == 0xA0 || a == 0xB0 || a == 0xC0) { bios_call(c, a); return; }
    if (addr == 0) return; /* return address 0 marks the end of a runtime-made call */
    if (bios_fake_call(c, addr)) return;
    diag_call(addr, c->r[31]);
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
    unsigned n = 0;
    for (unsigned i = 0; i < *GI->module_count; i++) n += *GI->modules[i].count;
    return (int)n;
}

/* Run this disc's code (one of recomp_games). Before runtime_boot. */
static void use_game(const GameInfo *game) {
    g_game = game;
    g_video_fps = game->pal ? 50 : 60;
    g_video_lines = game->pal ? 314 : 263;
    resident = NULL;
    slots[0].lo = GI->engine_lo; slots[0].hi = GI->engine_hi;
    slots[1].lo = GI->scene_lo; slots[1].hi = GI->scene_hi;
    slots[2].lo = GI->small_lo; slots[2].hi = GI->small_hi;
    for (size_t i = 0; i < NSLOTS; i++) { slots[i].current = NULL; slots[i].dirty = 1; }
}

int game_has_language_menu(void) { return GI->lang_pad_ra != 0; }
const char *game_title(void) { return GI->title; }
int game_can_import(void) { return GI->import_saves != NULL; }
int game_has_logo_copy(void) { return GI->logo_shadow != 0; }
int game_screen_lines(void) { return GI->pal ? 256 : 240; }

void runtime_select_game(const GameInfo *game) {
    fprintf(stderr, "[boot] disc: %s (%s, %s)\n", game->title, game->region, game->volume);
    use_game(game);
}

void runtime_init(void) {
    if (!g_game) use_game(recomp_games[0]);   /* until main.c has seen the disc */
    g_cpu = &cpu;
    memset(&cpu, 0, sizeof cpu);
    bios_init();
    gpu_init();
    gte_reset(&cpu);
    sched_set(EV_VBLANK, CYCLES_PER_FRAME);
}

/* Load a PS-X EXE into RAM and run it. Without exe_path it is read from the disc. */
int runtime_boot(const char *exe_path, const char *cue_path) {
    static uint8_t image[0x200000];
    size_t size;
    if (cue_path && !cdrom_open(cue_path)) fprintf(stderr, "[cdrom] cannot open %s\n", cue_path);
    if (exe_path) {
        FILE *f = fopen(exe_path, "rb");
        if (!f) { fprintf(stderr, "cannot open %s\n", exe_path); return 1; }
        size = fread(image, 1, sizeof image, f);
        fclose(f);
    } else {
        exe_path = GAME_EXE;
        size = cdrom_load_file(GAME_EXE, image, sizeof image);
    }
    const uint8_t *hdr = image;
    if (size < 0x800 || memcmp(hdr, "PS-X EXE", 8) != 0) {
        fprintf(stderr, "%s is not a PS-X EXE\n", exe_path); return 1;
    }
    uint32_t pc, gp, taddr, tsize, sp;
    memcpy(&pc, hdr + 0x10, 4); memcpy(&gp, hdr + 0x14, 4);
    memcpy(&taddr, hdr + 0x18, 4); memcpy(&tsize, hdr + 0x1C, 4); memcpy(&sp, hdr + 0x30, 4);
    size_t got = size - 0x800 < tsize ? size - 0x800 : tsize;
    memcpy(mem_ptr(taddr), image + 0x800, got);
    fprintf(stderr, "[boot] loaded %zu bytes at %08X, entry %08X\n", got, taddr, pc);
    cpu.r[28] = gp;
    cpu.r[29] = sp ? sp : 0x801FFFF0u;
    cpu.r[30] = cpu.r[29];
    recomp_call(&cpu, pc);
    fprintf(stderr, "[boot] entry point returned\n");
    return 0;
}
