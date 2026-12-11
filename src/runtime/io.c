/* Memory-mapped hardware register dispatch. */
#include "hw.h"

static uint32_t memctl[16], ram_size, cache_ctl;
static uint16_t spu_regs[0x200];
static uint32_t sio_stat = 0x7; /* TX ready, RX not empty off */

static uint32_t spu_read(uint32_t addr) {
    uint32_t off = (addr - 0x1F801C00) >> 1;
    if (addr == 0x1F801DAE) return spu_regs[(0x1F801DAA - 0x1F801C00) >> 1] & 0x3F; /* SPUSTAT mirrors SPUCNT */
    return off < 0x200 ? spu_regs[off] : 0;
}

uint32_t io_read(uint32_t addr, int size) {
    uint32_t a = addr & 0x1FFFFFFF;
    uint32_t v = 0;
    if (a >= 0x1F801000 && a < 0x1F801024) v = memctl[(a - 0x1F801000) >> 2];
    else if (a >= 0x1F801040 && a < 0x1F801060) v = (a & 0xF) == 4 ? sio_stat : (a & 0xF) == 0 ? 0xFF : 0;
    else if (a == 0x1F801060) v = ram_size;
    else if (a == 0x1F801070 || a == 0x1F801074) v = irq_read(a);
    else if (a >= 0x1F801080 && a < 0x1F801100) v = dma_read(a);
    else if (a >= 0x1F801100 && a < 0x1F801130) v = timer_read(a);
    else if (a >= 0x1F801800 && a < 0x1F801804) v = cdrom_read(a);
    else if (a == 0x1F801810 || a == 0x1F801814) v = gpu_read(a);
    else if (a == 0x1F801824) v = 0x80040000; /* MDEC status: FIFO empty, idle */
    else if (a >= 0x1F801C00 && a < 0x1F802000) {
        v = spu_read(a & ~1u);
        if (size == 4) v |= spu_read((a & ~1u) + 2) << 16;
        if (size == 1) return (v >> ((a & 1) * 8)) & 0xFF;
        return v; /* already aligned to the requested halfword */
    }
    else if (a >= 0x1FC00000 && a < 0x1FC80000) v = 0; /* BIOS ROM: not used under HLE */
    else if (a == 0x1FFE0130) v = cache_ctl;
    else if (a >= 0x1F000000 && a < 0x1F800000) v = 0xFFFFFFFF; /* expansion 1: nothing there */
    else TRACE("[io] read%d %08X (unmapped)\n", size * 8, addr);
    if (a >= 0x1F801800 && a < 0x1F801804) return v; /* byte registers */
    if (size == 1) return (v >> ((a & 3) * 8)) & 0xFF;
    if (size == 2) return (v >> ((a & 2) * 8)) & 0xFFFF;
    return v;
}

void io_write(uint32_t addr, uint32_t v, int size) {
    uint32_t a = addr & 0x1FFFFFFF;
    if (a >= 0x1F801000 && a < 0x1F801024) memctl[(a - 0x1F801000) >> 2] = v;
    else if (a >= 0x1F801040 && a < 0x1F801060) { /* SIO: controllers not connected yet */ }
    else if (a == 0x1F801060) ram_size = v;
    else if (a == 0x1F801070 || a == 0x1F801074) irq_write(a, v);
    else if (a >= 0x1F801080 && a < 0x1F801100) dma_write(a, v);
    else if (a >= 0x1F801100 && a < 0x1F801130) timer_write(a, v);
    else if (a >= 0x1F801800 && a < 0x1F801804) cdrom_write(a, v);
    else if (a == 0x1F801810 || a == 0x1F801814) gpu_write(a, v);
    else if (a == 0x1F801820 || a == 0x1F801824) { /* MDEC: FMV decoding later */ }
    else if (a >= 0x1F801C00 && a < 0x1F802000) {
        uint32_t off = ((a & ~1u) - 0x1F801C00) >> 1;
        if (off < 0x200) spu_regs[off] = (uint16_t)v;
        if (size == 4 && off + 1 < 0x200) spu_regs[off + 1] = (uint16_t)(v >> 16);
    }
    else if (a >= 0x1F802000 && a < 0x1F803000) { /* expansion 2 (debug LEDs/serial) */ }
    else if (a == 0x1FFE0130) cache_ctl = v;
    else TRACE("[io] write%d %08X = %08X (unmapped)\n", size * 8, addr, v);
}
