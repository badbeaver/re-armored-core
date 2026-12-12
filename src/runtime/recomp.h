/* Interface between recompiled game code and the runtime.
 *
 * Every recompiled MIPS function becomes `void name(Cpu *c)`. Registers live in
 * the Cpu struct; memory accesses go through the inline helpers below, which
 * take a fast path for main RAM and the scratchpad and call into the runtime
 * for hardware registers. Calls whose target is not known at recompile time
 * (function pointers, calls into swappable overlays, BIOS calls) go through
 * recomp_call / recomp_jump, which look the address up in the function tables
 * of the modules that are currently loaded.
 */
#pragma once
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Cpu {
    uint32_t r[32];      /* general purpose registers; r[0] is always 0 */
    uint32_t hi, lo;
    uint32_t cop0[32];   /* system control coprocessor */
    uint32_t gte_d[32];  /* GTE data registers */
    uint32_t gte_c[32];  /* GTE control registers */
    uint32_t t[32];      /* tags of r[]: see "tags" below */
    uint64_t cycles;     /* instructions executed (approximate CPU time) */
    uint64_t next_event; /* cycles value at which recomp_event must run */
} Cpu;

/* Used by generated code: account time per basic block, and let hardware
 * events (vblank, timers, CD, DMA) happen at loop back-edges. */
#define RC_CYCLES(n) (c->cycles += (n))
#define RC_CHECK() do { if (c->cycles >= c->next_event) recomp_event(c); } while (0)

/* Runtime hooks: called on entry to the game functions listed in config/hooks.txt
 * (ids in the generated recomp_hooks.h). The hook's global is `arg` when ind is
 * FFFFFFFF, otherwise the word at `arg` plus `ind`. */
void rc_hook(Cpu *c, int id, uint32_t arg, uint32_t ind);
/* For hooks marked "exit": called when the function returns to its caller. */
void rc_hook_exit(Cpu *c, int id);

typedef void (*RecompFunc)(Cpu *c);

typedef struct RecompFuncEntry {
    uint32_t addr;
    RecompFunc fn;
} RecompFuncEntry;

typedef struct RecompSig {
    uint32_t addr, word;
} RecompSig;

/* One recompiled module (main exe or an overlay), listed in recomp_modules.c. */
typedef struct RecompModule {
    const char *name;
    int resident;
    const RecompFuncEntry *funcs;
    const unsigned *count;
    const RecompSig *sig;
    const unsigned *sig_count;
} RecompModule;
extern const RecompModule recomp_modules[];
extern const unsigned recomp_module_count;

/* ---- memory ------------------------------------------------------------ */

#define PSX_RAM_SIZE     0x200000u  /* 2 MB, mirrored over the first 8 MB */
/* The last mirror is memory of its own here, which no PS1 had: the runtime puts buffers
 * there that the game made too small (hook "packets"). */
#define PSX_RAM_EXTRA    0x600000u
#define PSX_RAM_SPAN     0x800000u
static inline uint32_t ram_index(uint32_t p) { return p < PSX_RAM_EXTRA ? p & (PSX_RAM_SIZE - 1) : p; }   /* p < PSX_RAM_SPAN */
#define PSX_SCRATCH_BASE 0x1F800000u
#define PSX_SCRATCH_SIZE 0x400u

extern uint8_t psx_ram[PSX_RAM_SPAN];
extern uint8_t psx_scratch[PSX_SCRATCH_SIZE];

/* Hardware registers, BIOS ROM, expansion areas: handled by the runtime. */
uint32_t io_read(uint32_t addr, int size);
void io_write(uint32_t addr, uint32_t value, int size);

static inline uint8_t *mem_ptr(uint32_t addr) {
    uint32_t p = addr & 0x1FFFFFFFu; /* drop KUSEG/KSEG0/KSEG1 bits */
    if (p < PSX_RAM_SPAN) return &psx_ram[ram_index(p)];
    if ((p & ~(PSX_SCRATCH_SIZE - 1)) == PSX_SCRATCH_BASE) return &psx_scratch[p & (PSX_SCRATCH_SIZE - 1)];
    return 0;
}

static inline uint32_t mem_r32(uint32_t a) {
    uint8_t *p = mem_ptr(a); uint32_t v;
    if (!p) return io_read(a, 4);
    memcpy(&v, p, 4); return v;
}
static inline uint32_t mem_r16(uint32_t a) {
    uint8_t *p = mem_ptr(a); uint16_t v;
    if (!p) return io_read(a, 2) & 0xFFFF;
    memcpy(&v, p, 2); return v;
}
static inline uint32_t mem_r8(uint32_t a) {
    uint8_t *p = mem_ptr(a);
    return p ? *p : (io_read(a, 1) & 0xFF);
}
static inline void mem_w32(uint32_t a, uint32_t v) {
    uint8_t *p = mem_ptr(a);
    if (p) memcpy(p, &v, 4); else io_write(a, v, 4);
}
static inline void mem_w16(uint32_t a, uint32_t v) {
    uint8_t *p = mem_ptr(a); uint16_t h = (uint16_t)v;
    if (p) memcpy(p, &h, 2); else io_write(a, v & 0xFFFF, 2);
}
static inline void mem_w8(uint32_t a, uint32_t v) {
    uint8_t *p = mem_ptr(a);
    if (p) *p = (uint8_t)v; else io_write(a, v & 0xFF, 1);
}

/* Tags: which GTE projection a screen-coordinate word came from (interp.c). The GTE
 * numbers every vertex it projects; generated code moves the number along with the
 * word through registers, RAM and the scratchpad, so the renderer knows exactly
 * which vertex each word of a polygon is. Only word loads, word stores and moves
 * carry tags: any other write leaves an old tag behind, which is harmless because a
 * tag counts only while the word still equals the one projected. */
extern uint32_t rc_tag_ram[PSX_RAM_SPAN / 4], rc_tag_scratch[PSX_SCRATCH_SIZE / 4];
static inline uint32_t rc_tag(uint32_t a) {
    uint32_t p = a & 0x1FFFFFFFu;
    if (p < PSX_RAM_SPAN) return rc_tag_ram[ram_index(p) >> 2];
    if ((p & ~(PSX_SCRATCH_SIZE - 1)) == PSX_SCRATCH_BASE) return rc_tag_scratch[(p & (PSX_SCRATCH_SIZE - 1)) >> 2];
    return 0;
}
static inline void rc_tag_set(uint32_t a, uint32_t tag) {
    uint32_t p = a & 0x1FFFFFFFu;
    if (p < PSX_RAM_SPAN) rc_tag_ram[ram_index(p) >> 2] = tag;
    else if ((p & ~(PSX_SCRATCH_SIZE - 1)) == PSX_SCRATCH_BASE) rc_tag_scratch[(p & (PSX_SCRATCH_SIZE - 1)) >> 2] = tag;
}

/* Unaligned word access (lwl/lwr/swl/swr), little-endian R3000 semantics. */
#ifdef RC_WATCH
/* Watch build: report stores (diag.c) with the recompiled function's name,
 * which carries the original MIPS address. */
void rc_watch_store(uint32_t a, int size, uint32_t v, const char *fn);
/* Wrappers evaluate each argument once (values may come from hardware reads). */
static inline void mem_w32_watch(uint32_t a, uint32_t v, const char *fn) { rc_watch_store(a, 4, v, fn); mem_w32(a, v); }
static inline void mem_w16_watch(uint32_t a, uint32_t v, const char *fn) { rc_watch_store(a, 2, v, fn); mem_w16(a, v); }
static inline void mem_w8_watch(uint32_t a, uint32_t v, const char *fn) { rc_watch_store(a, 1, v, fn); mem_w8(a, v); }
#define mem_w32(a, v) mem_w32_watch((a), (v), __func__)
#define mem_w16(a, v) mem_w16_watch((a), (v), __func__)
#define mem_w8(a, v) mem_w8_watch((a), (v), __func__)
#endif

static inline uint32_t mem_lwl(uint32_t a, uint32_t rt) {
    uint32_t w = mem_r32(a & ~3u), sh = (3 - (a & 3)) * 8;
    return (rt & (0x00FFFFFFu >> (24 - sh))) | (w << sh);
}
static inline uint32_t mem_lwr(uint32_t a, uint32_t rt) {
    uint32_t w = mem_r32(a & ~3u), sh = (a & 3) * 8;
    return (rt & ~(0xFFFFFFFFu >> sh)) | (w >> sh);
}
static inline void mem_swl(uint32_t a, uint32_t rt) {
    uint32_t w = mem_r32(a & ~3u), sh = (3 - (a & 3)) * 8;
    mem_w32(a & ~3u, (w & ~(0xFFFFFFFFu >> sh)) | (rt >> sh));
}
static inline void mem_swr(uint32_t a, uint32_t rt) {
    uint32_t w = mem_r32(a & ~3u), sh = (a & 3) * 8;
    mem_w32(a & ~3u, (w & ~(0xFFFFFFFFu << sh)) | (rt << sh));
}

/* ---- arithmetic with MIPS-defined edge cases ----------------------------- */

static inline void cpu_div(Cpu *c, uint32_t a, uint32_t b) {
    int32_t n = (int32_t)a, d = (int32_t)b;
    if (d == 0) { c->lo = n >= 0 ? 0xFFFFFFFFu : 1u; c->hi = a; }
    else if (n == INT32_MIN && d == -1) { c->lo = 0x80000000u; c->hi = 0; }
    else { c->lo = (uint32_t)(n / d); c->hi = (uint32_t)(n % d); }
}
static inline void cpu_divu(Cpu *c, uint32_t a, uint32_t b) {
    if (b == 0) { c->lo = 0xFFFFFFFFu; c->hi = a; }
    else { c->lo = a / b; c->hi = a % b; }
}

/* ---- runtime services called by generated code -------------------------- */

void recomp_event(Cpu *c);                 /* run due hardware events, maybe an IRQ */
void recomp_call(Cpu *c, uint32_t addr);   /* call by address (returns) */
void recomp_jump(Cpu *c, uint32_t addr);   /* jump by address (tail position) */
void recomp_syscall(Cpu *c, uint32_t pc);
void recomp_break(Cpu *c, uint32_t pc, uint32_t code);
void recomp_invalid(Cpu *c, uint32_t pc, uint32_t word);

void cop0_mtc0(Cpu *c, int reg, uint32_t v);
void cop0_rfe(Cpu *c);

uint32_t gte_mfc2(Cpu *c, int reg);
uint32_t gte_cfc2(Cpu *c, int reg);
void gte_mtc2(Cpu *c, int reg, uint32_t v);
void gte_mtc2t(Cpu *c, int reg, uint32_t v, uint32_t tag);   /* SXY registers (12-15) */
uint32_t gte_tag(Cpu *c, int reg);                             /* their tags */
void gte_lwc2(Cpu *c, int reg, uint32_t addr);
void gte_ctc2(Cpu *c, int reg, uint32_t v);
void gte_cmd(Cpu *c, uint32_t op);

#ifdef __cplusplus
}
#endif
