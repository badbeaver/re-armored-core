/* GTE (geometry coprocessor). Register access only for now; the command set
 * (RTPS/RTPT/NCLIP/...) is implemented next. */
#include "hw.h"

uint32_t gte_mfc2(Cpu *c, int reg) { return c->gte_d[reg]; }
uint32_t gte_cfc2(Cpu *c, int reg) { return c->gte_c[reg]; }
void gte_mtc2(Cpu *c, int reg, uint32_t v) { c->gte_d[reg] = v; }
void gte_ctc2(Cpu *c, int reg, uint32_t v) { c->gte_c[reg] = v; }

void gte_cmd(Cpu *c, uint32_t op) {
    (void)c;
    static int warned[64];
    if (!warned[op & 63]++) fprintf(stderr, "[gte] command %02X not implemented yet\n", op & 63);
}

void gte_reset(Cpu *c) { (void)c; }
