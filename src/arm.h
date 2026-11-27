/* ARM926EJ-S (ARMv5TE) CPU core for the V.Reader emulator */
#ifndef ARM_H
#define ARM_H
#include "common.h"

#define TLB_BITS 10
#define TLB_SIZE (1u << TLB_BITS)

typedef struct {
    uint32_t tag;      /* (va & ~0xfff) | user  ; 1 = invalid marker (odd) handled by using 0xffffffff */
    uint8_t *host;     /* host pointer to start of 4KB page */
} tlbe_t;

enum { MODE_USR = 0x10, MODE_FIQ = 0x11, MODE_IRQ = 0x12, MODE_SVC = 0x13,
       MODE_ABT = 0x17, MODE_UND = 0x1b, MODE_SYS = 0x1f };

typedef struct arm_cpu {
    uint32_t r[16];
    uint32_t nf, zf, cf, vf;   /* flags: nf=bit31 of value, zf: value==0 means Z set */
    uint32_t qf;
    uint32_t cpsr_rest;        /* mode, T, I, F bits (flags stored separately) */
    uint32_t spsr;
    uint32_t bank_sp[6], bank_lr[6], bank_spsr[6];
    uint32_t usr_r8_12[5], fiq_r8_12[5];
    int thumb;
    int user;                  /* 1 if in user mode */
    uint32_t next_pc;
    uint32_t cur_pc;

    /* CP15 */
    uint32_t c1, ttb, dacr, dfsr, ifsr, far, fcse_pid, ctx_id;
    int mmu_on, align_chk;

    tlbe_t tlb_r[TLB_SIZE];
    tlbe_t tlb_w[TLB_SIZE];
    tlbe_t tlb_x[TLB_SIZE];

    /* instruction fetch cache */
    uint32_t fetch_tag;
    uint8_t *fetch_host;

    volatile int irq_line, fiq_line;
    int halted;                /* waiting for interrupt */
    uint32_t idle_pc;          /* kernel idle-poll loop address (0 = none) */

    uint64_t cycles;           /* executed instructions */
    uint64_t stop_at;          /* run until cycles >= stop_at */

    jmp_buf abort_jmp;
    int in_run;

    /* debugging */
    int trace;
} arm_cpu;

extern arm_cpu cpu;

void arm_reset(arm_cpu *c);
void arm_run(arm_cpu *c, uint64_t until);
uint32_t arm_get_cpsr(arm_cpu *c);
void arm_tlb_flush(arm_cpu *c);
void arm_update_irq(arm_cpu *c);
/* virtual memory access helpers for debugging (no faults; returns 0 on failure) */
int arm_debug_read(arm_cpu *c, uint32_t va, uint32_t *val);
int arm_virt_to_phys(arm_cpu *c, uint32_t va, uint32_t *pa);

#endif
