/* The controller port (SIO0, 1F801040-1F80104E): a digital pad on port 1, nothing on port 2.
 *
 * Games that read the pad through the BIOS (InitPad/StartPad, as Armored Core does) never
 * get here: bios.c fills their buffers at vblank. Project Phantasma's library talks to the
 * port itself: it selects a port, sends a byte, reads the reply and waits for the device's
 * acknowledge interrupt (IRQ 7) before sending the next one.
 *
 * Digital pad: 01 -> FF, 42 -> 41 (its ID), 00 -> 5A, 00 -> buttons low, 00 -> buttons
 * high (no acknowledge after the last byte). Memory cards (81 ...) are left to the BIOS
 * calls (memcard.c), so the port answers them as empty. */
#include "hw.h"

uint16_t host_pad_buttons(int port);   /* active-low button bits (host.c) */

#define BYTE_TIME 1100u   /* system clock cycles for one byte at the usual rate (baud 0x88) */
#define ACK_DELAY 120u    /* then the device pulls /ACK */
#define ACK_PULSE 100u    /* for this long */

static uint16_t ctrl, mode, baud = 0x88;
static uint8_t rx;
static int rx_full, irq_req, step, ack_pending;
static uint16_t buttons;
static uint64_t ack_end;   /* /ACK is held low (status bit 7) until then */

static int port2(void) { return (ctrl >> 13) & 1; }
static int selected(void) { return (ctrl >> 1) & 1; }

/* The selected device's reply to one byte, and whether it acknowledges. */
static uint8_t exchange(uint8_t tx, int *ack) {
    *ack = 0;
    if (port2() || !selected()) return 0xFF;
    switch (step) {
    case 0:
        if (tx != 0x01) { step = 5; return 0xFF; }   /* memory card or other: not here */
        step = 1; *ack = 1; return 0xFF;
    case 1:
        step = 2; *ack = 1;
        buttons = host_pad_buttons(0);
        return 0x41;                                  /* digital pad, 1 halfword of data */
    case 2: step = 3; *ack = 1; return 0x5A;
    case 3: step = 4; *ack = 1; return (uint8_t)(buttons & 0xFF);
    case 4: step = 5; return (uint8_t)(buttons >> 8);
    default: return 0xFF;
    }
}

void sio_event(void) {
    if (!ack_pending) return;
    ack_pending = 0;
    irq_req = 1;
    ack_end = sys_now() + ACK_PULSE;
    if (ctrl & 0x1000) irq_raise(IRQ_PAD);   /* acknowledge interrupt enabled */
}

/* The word at a & ~3 (io.c picks the byte or halfword asked for). */
uint32_t sio_read(uint32_t a) {
    switch (a & 0xC) {
    case 0x0: {
        uint8_t v = rx_full ? rx : 0xFF;
        if ((a & 3) == 0) rx_full = 0;
        return v;
    }
    case 0x4:   /* TX ready (both), RX not empty, /ACK, IRQ */
        return 0x5u | (rx_full ? 0x2u : 0) | (sys_now() < ack_end ? 0x80u : 0) | (irq_req ? 0x200u : 0);
    case 0x8: return mode | (uint32_t)ctrl << 16;
    case 0xC: return (uint32_t)baud << 16;
    }
    return 0;
}

void sio_write(uint32_t a, uint32_t v) {
    switch (a & 0xF) {
    case 0x0: {
        int ack;
        rx = exchange((uint8_t)v, &ack);
        rx_full = 1;
        if (ack) {
            ack_pending = 1;
            sched_set(EV_SIO, sys_now() + BYTE_TIME + ACK_DELAY);
        }
        break;
    }
    case 0x8: mode = (uint16_t)v; break;
    case 0xA:
        if (v & 0x40) {   /* reset */
            ctrl = 0; rx_full = 0; irq_req = 0; ack_pending = 0; step = 0;
            sched_clear(EV_SIO);
            break;
        }
        if (v & 0x10) irq_req = 0;   /* acknowledge the interrupt */
        if (!(v & 2) || ((v ^ ctrl) & 0x2000)) step = 0;   /* deselected or other port: next command */
        ctrl = (uint16_t)(v & ~0x50u);
        break;
    case 0xE: baud = (uint16_t)v; break;
    }
}
