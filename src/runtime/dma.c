/* DMA controller: channels 0/1 (MDEC in/out), 2 (GPU), 3 (CD-ROM), 4 (SPU), 6 (ordering table clear).
 * Transfers complete instantly; the completion interrupt is raised shortly after. */
#include "hw.h"

typedef struct { uint32_t madr, bcr, chcr; } Chan;
static Chan ch[7];
static uint32_t dpcr = 0x07654321, dicr;
static uint32_t irq_due; /* channels whose completion IRQ is pending */

static void update_master_flag(void) {
    uint32_t force = (dicr >> 15) & 1;
    uint32_t en = (dicr >> 16) & 0x7F, flags = (dicr >> 24) & 0x7F;
    uint32_t master = force || (((dicr >> 23) & 1) && (en & flags));
    dicr = (dicr & 0x7FFFFFFFu) | (master << 31);
}

static void finish(int n) {
    ch[n].chcr &= ~0x11000000u;
    irq_due |= 1u << n;
    sched_set(EV_DMA, sys_now() + 64);
}

void dma_event(void) {
    uint32_t was = dicr >> 31;
    for (int n = 0; n < 7; n++) {
        if (!(irq_due & (1u << n))) continue;
        if (dicr & (1u << (16 + n))) dicr |= 1u << (24 + n);
    }
    irq_due = 0;
    update_master_flag();
    if (!was && (dicr >> 31)) irq_raise(IRQ_DMA);
}

static uint32_t words_in_block(int n) {
    uint32_t bs = ch[n].bcr & 0xFFFF, ba = ch[n].bcr >> 16;
    uint32_t sync = (ch[n].chcr >> 9) & 3;
    if (sync == 0) return bs ? bs : 0x10000;
    return (bs ? bs : 0x10000) * (ba ? ba : 1);
}

static void run(int n) {
    Chan *d = &ch[n];
    /* MDEC output waits until the decoder has produced enough words. */
    if (n == 1 && mdec_out_available() < words_in_block(1) && mdec_busy()) return;
    uint32_t sync = (d->chcr >> 9) & 3, from_ram = d->chcr & 1;
    int step = (d->chcr & 2) ? -4 : 4;
    uint32_t addr = d->madr & (PSX_RAM_SPAN - 4);
    TRACE("[dma] ch%d madr=%08X bcr=%08X chcr=%08X\n", n, d->madr, d->bcr, d->chcr);

    if (n == 6) { /* OTC: reverse-linked empty ordering table */
        uint32_t count = words_in_block(n);
        for (uint32_t i = 0; i < count; i++) {
            mem_w32(addr, i == count - 1 ? 0xFFFFFF : ((addr - 4) & (PSX_RAM_SPAN - 1)));
            addr -= 4;
        }
        finish(n);
        return;
    }
    if (n == 2 && sync == 2) { /* GPU linked list */
        for (int guard = 0; guard < 0x40000; guard++) {
            uint32_t hdr = mem_r32(addr), len = hdr >> 24;
            g_pkt_addr = addr;
            for (uint32_t i = 1; i <= len; i++) { g_gp0_tag = rc_tag(addr + 4 * i); gpu_gp0(mem_r32(addr + 4 * i)); }
            if (hdr & 0x800000) break;
            addr = hdr & (PSX_RAM_SPAN - 4);
        }
        g_pkt_addr = 0; g_gp0_tag = 0;
        finish(n);
        return;
    }
    uint32_t count = words_in_block(n);
    uint32_t start = ram_index(addr);
    for (uint32_t i = 0; i < count; i++, addr = (addr + step) & (PSX_RAM_SPAN - 4)) {
        if (n == 2) {
            if (from_ram) { g_gp0_tag = rc_tag(addr); gpu_gp0(mem_r32(addr)); g_gp0_tag = 0; } else mem_w32(addr, gpu_gpuread());
        } else if (n == 3) {
            mem_w32(addr, cdrom_dma_word());
        } else if (n == 4) {
            if (from_ram) spu_dma_write(mem_r32(addr)); else mem_w32(addr, spu_dma_read());
        } else if (n == 0) {
            if (from_ram) mdec_data_in(mem_r32(addr));
        } else if (n == 1) {
            if (!from_ram) mem_w32(addr, mdec_data_out());
        } else {
            if (!from_ram) mem_w32(addr, 0);
        }
    }
    if (!from_ram) overlay_ram_written(0x80000000u | start, count * 4);
    if (sync == 1) d->madr = addr; /* block mode advances MADR */
    finish(n);
}

uint32_t dma_read(uint32_t addr) {
    uint32_t off = addr & 0x7F;
    if (off == 0x70) return dpcr;
    if (off == 0x74) return dicr;
    int n = (int)(off >> 4);
    switch (off & 0xF) {
    case 0: return ch[n].madr;
    case 4: return ch[n].bcr;
    case 8: return ch[n].chcr;
    }
    return 0;
}

void dma_write(uint32_t addr, uint32_t v) {
    uint32_t off = addr & 0x7F;
    if (off == 0x70) { dpcr = v; return; }
    if (off == 0x74) {
        uint32_t ack = v & 0x7F000000u;
        dicr = (dicr & ~0x00FF803Fu & ~ack) | (v & 0x00FF803Fu);
        update_master_flag();
        return;
    }
    int n = (int)(off >> 4);
    switch (off & 0xF) {
    case 0: ch[n].madr = v & 0xFFFFFF; break;
    case 4: ch[n].bcr = v; break;
    case 8:
        ch[n].chcr = v;
        if (v & 0x01000000u) {
            uint32_t sync = (v >> 9) & 3;
            if (sync != 0 || (v & 0x10000000u) || n == 6) run(n);
        }
        break;
    }
}

/* Called by the MDEC when new output is ready: resume a waiting channel 1 transfer. */
void dma_mdec_output_ready(void) {
    if (ch[1].chcr & 0x01000000u) run(1);
}
