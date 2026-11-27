/* ARM926EJ-S interpreter: ARMv5TE ARM + Thumb, CP15, MMU (v5 page tables) */
#include "arm.h"

arm_cpu cpu;

#define TLB_INVALID 2u

/* ------------------------------------------------------------------ */
/* CPSR / modes                                                        */
/* ------------------------------------------------------------------ */
static int bank_index(uint32_t mode) {
    switch (mode & 0x1f) {
    case MODE_FIQ: return 1;
    case MODE_IRQ: return 2;
    case MODE_SVC: return 3;
    case MODE_ABT: return 4;
    case MODE_UND: return 5;
    default: return 0;
    }
}

uint32_t arm_get_cpsr(arm_cpu *c) {
    return ((c->nf >> 31) << 31) | ((c->zf == 0) << 30) | (c->cf << 29) | (c->vf << 28) |
           (c->qf << 27) | (c->thumb << 5) | (c->cpsr_rest & ~0x20u);
}

static void switch_mode(arm_cpu *c, uint32_t newmode) {
    uint32_t oldmode = c->cpsr_rest & 0x1f;
    newmode &= 0x1f;
    if (oldmode == newmode) return;
    int ob = bank_index(oldmode), nb = bank_index(newmode);
    if (ob != nb) {
        c->bank_sp[ob] = c->r[13];
        c->bank_lr[ob] = c->r[14];
        c->bank_spsr[ob] = c->spsr;
        if (ob == 1 || nb == 1) {
            if (ob == 1) { memcpy(c->fiq_r8_12, &c->r[8], 20); memcpy(&c->r[8], c->usr_r8_12, 20); }
            else { memcpy(c->usr_r8_12, &c->r[8], 20); memcpy(&c->r[8], c->fiq_r8_12, 20); }
        }
        c->r[13] = c->bank_sp[nb];
        c->r[14] = c->bank_lr[nb];
        c->spsr = c->bank_spsr[nb];
    }
    c->cpsr_rest = (c->cpsr_rest & ~0x1fu) | newmode;
    c->user = (newmode == MODE_USR);
}

static void set_cpsr(arm_cpu *c, uint32_t v, uint32_t mask) {
    uint32_t cur = arm_get_cpsr(c);
    if (c->user) mask &= 0xff000000u;     /* user can only change flags */
    uint32_t nv = (cur & ~mask) | (v & mask);
    if (mask & 0xff) switch_mode(c, nv & 0x1f);
    c->nf = nv & 0x80000000u;
    c->zf = !(nv & 0x40000000u);
    c->cf = (nv >> 29) & 1;
    c->vf = (nv >> 28) & 1;
    c->qf = (nv >> 27) & 1;
    c->thumb = (nv >> 5) & 1;
    c->cpsr_rest = nv & 0x07ffffdfu;
    c->user = (nv & 0x1f) == MODE_USR;
}

void arm_reset(arm_cpu *c) {
    memset(c, 0, sizeof(*c));
    c->cpsr_rest = MODE_SVC | 0xc0;
    c->user = 0;
    c->zf = 1;
    c->c1 = 0x00050078;
    arm_tlb_flush(c);
}

void arm_tlb_flush(arm_cpu *c) {
    for (unsigned i = 0; i < TLB_SIZE; i++) {
        c->tlb_r[i].tag = TLB_INVALID;
        c->tlb_w[i].tag = TLB_INVALID;
        c->tlb_x[i].tag = TLB_INVALID;
    }
    c->fetch_tag = TLB_INVALID;
}

static void tlb_flush_va(arm_cpu *c, uint32_t va) {
    unsigned i = (va >> 12) & (TLB_SIZE - 1);
    c->tlb_r[i].tag = TLB_INVALID;
    c->tlb_w[i].tag = TLB_INVALID;
    c->tlb_x[i].tag = TLB_INVALID;
    c->fetch_tag = TLB_INVALID;
}

/* ------------------------------------------------------------------ */
/* Exceptions                                                          */
/* ------------------------------------------------------------------ */
enum { EXC_NONE, EXC_DABT, EXC_PABT };
int sys_trace; static uint32_t sys_ret_pc, sys_nr; static int sys_pending;
static int pending_abort;

static void take_exception(arm_cpu *c, uint32_t mode, uint32_t vec, uint32_t lr, int dis_fiq) {
    uint32_t old = arm_get_cpsr(c);
    switch_mode(c, mode);
    c->spsr = old;
    c->r[14] = lr;
    c->cpsr_rest |= 0x80;
    if (dis_fiq) c->cpsr_rest |= 0x40;
    c->thumb = 0;
    c->next_pc = ((c->c1 & (1u << 13)) ? 0xffff0000u : 0) + vec;
}

int exc_trace = 0;
static void exc_undef(arm_cpu *c) {
    if (exc_trace) { uint32_t i = 0; arm_debug_read(c, c->cur_pc & ~3u, &i); { uint32_t pa=0; arm_virt_to_phys(c,c->cur_pc,&pa); LOG("UNDEF at %08x insn=%08x pa=%08x ram=%08x thumb=%d mode=%x lr=%08x cyc=%llu\n", c->cur_pc, i, pa, *(uint32_t*)(ram+(pa&0x1fffffc)), c->thumb, c->cpsr_rest & 0x1f, c->r[14], (unsigned long long)c->cycles); if (exc_trace>2) exit(0);} }
    take_exception(c, MODE_UND, 0x04, c->cur_pc + (c->thumb ? 2 : 4), 0);
}

static void read_str(arm_cpu *c, uint32_t va, char *out, int n) {
    int i = 0;
    for (; i < n - 1; i++) { uint32_t w; if (!arm_debug_read(c, (va + i) & ~3u, &w)) break; char ch = (char)(w >> (((va + i) & 3) * 8)); if (!ch) break; out[i] = ch; }
    out[i] = 0;
}
static void exc_swi(arm_cpu *c) {
    if (sys_trace && c->user) { sys_pending = 1; sys_ret_pc = c->cur_pc + 4; sys_nr = c->r[7]; }
    if (sys_trace && c->user) {
        uint32_t nr = c->r[7]; char s[128] = "";
        if (nr == 5 || nr == 11 || nr == 39 || nr == 10 || nr == 21 || nr == 195 || nr == 106 || nr == 33) read_str(c, c->r[0], s, sizeof s);
        if (nr == 21) { char t[64]; read_str(c, c->r[1], t, sizeof t); strcat(s, " -> "); strcat(s, t); }
        if (nr == 4 && c->r[0] <= 2) { read_str(c, c->r[1], s, c->r[2] + 1 < 100 ? c->r[2] + 1 : 100); }
        if (sys_trace > 1 || nr == 5 || nr == 11 || nr == 21 || nr == 4 || nr == 1 || nr == 248 || nr == 54)
            LOG("[sys] ctx=%x nr=%u r0=%08x r1=%08x r2=%08x r3=%08x %s\n", c->ttb, nr, c->r[0], c->r[1], c->r[2], c->r[3], s);
    }
    take_exception(c, MODE_SVC, 0x08, c->cur_pc + (c->thumb ? 2 : 4), 0);
}

NOINLINE static void data_abort(arm_cpu *c, uint32_t va, uint32_t fsr) {
    c->far = va;
    c->dfsr = fsr;
    pending_abort = EXC_DABT;
    LONGJMP(c->abort_jmp);
}

NOINLINE static void prefetch_abort(arm_cpu *c, uint32_t va, uint32_t fsr) {
    c->ifsr = fsr;
    (void)va;
    pending_abort = EXC_PABT;
    LONGJMP(c->abort_jmp);
}

void arm_update_irq(arm_cpu *c) { (void)c; }

/* ------------------------------------------------------------------ */
/* MMU                                                                 */
/* ------------------------------------------------------------------ */
static inline uint32_t phys_rd32(uint32_t pa) {
    uint8_t *p = bus_host_page(pa);
    if (p) return *(uint32_t *)(p + (pa & 0xfff));
    return bus_read(pa & ~3u, 4);
}

/* AP check: returns 1 if allowed */
static int ap_ok(arm_cpu *c, uint32_t ap, int write, int user) {
    switch (ap) {
    case 0: {
        int s = (c->c1 >> 8) & 1, r = (c->c1 >> 9) & 1;
        if (write) return 0;
        if (s && !r) return !user;
        if (!s && r) return 1;
        return 0;
    }
    case 1: return !user;
    case 2: return !user || !write;
    default: return 1;
    }
}

/* Translate. access: 0 read, 1 write, 2 exec.
 * Returns physical address; on fault: fsr set and returns 0xffffffff with *fault=1
 * *cacheable set if result can be cached for the full 4KB page. */
static uint32_t translate(arm_cpu *c, uint32_t va, int access, int user, int *fault, uint32_t *fsr_out, int *cache4k) {
    *fault = 0;
    *cache4k = 1;
    if (!c->mmu_on) return va;
    if (va < 0x02000000u) va |= c->fcse_pid;
    uint32_t l1 = phys_rd32((c->ttb & 0xffffc000u) | ((va >> 20) << 2));
    uint32_t domain = (l1 >> 5) & 15;
    uint32_t dac = (c->dacr >> (domain * 2)) & 3;
    uint32_t pa, ap;
    int write = access == 1;
    switch (l1 & 3) {
    case 0:
        *fault = 1; *fsr_out = 0x5; return 0;  /* section translation fault, domain unknown */
    case 2: /* section */
        if (dac == 0 || dac == 2) { *fault = 1; *fsr_out = (domain << 4) | 0x9; return 0; }
        pa = (l1 & 0xfff00000u) | (va & 0x000fffffu);
        if (dac == 1) {
            ap = (l1 >> 10) & 3;
            if (!ap_ok(c, ap, write, user)) { *fault = 1; *fsr_out = (domain << 4) | 0xd; return 0; }
        }
        return pa;
    case 1: /* coarse */ {
        uint32_t l2 = phys_rd32((l1 & 0xfffffc00u) | (((va >> 12) & 0xff) << 2));
        uint32_t t = l2 & 3;
        if (t == 0 || t == 3) { *fault = 1; *fsr_out = (domain << 4) | 0x7; return 0; }
        if (dac == 0 || dac == 2) { *fault = 1; *fsr_out = (domain << 4) | 0xb; return 0; }
        uint32_t sub;
        if (t == 1) { pa = (l2 & 0xffff0000u) | (va & 0xffff); sub = (va >> 14) & 3; }
        else { pa = (l2 & 0xfffff000u) | (va & 0xfff); sub = (va >> 10) & 3; }
        if (dac == 1) {
            ap = (l2 >> (4 + sub * 2)) & 3;
            uint32_t aps = (l2 >> 4) & 0xff;
            if (aps != (ap * 0x55u)) *cache4k = 0;
            if (!ap_ok(c, ap, write, user)) { *fault = 1; *fsr_out = (domain << 4) | 0xf; return 0; }
        }
        return pa;
    }
    case 3: /* fine */ {
        uint32_t l2 = phys_rd32((l1 & 0xfffff000u) | (((va >> 10) & 0x3ff) << 2));
        uint32_t t = l2 & 3;
        if (t == 0) { *fault = 1; *fsr_out = (domain << 4) | 0x7; return 0; }
        if (dac == 0 || dac == 2) { *fault = 1; *fsr_out = (domain << 4) | 0xb; return 0; }
        uint32_t sub = 0;
        if (t == 1) { pa = (l2 & 0xffff0000u) | (va & 0xffff); sub = (va >> 14) & 3; ap = (l2 >> (4 + sub * 2)) & 3; if (((l2 >> 4) & 0xff) != ap * 0x55u) *cache4k = 0; }
        else if (t == 2) { pa = (l2 & 0xfffff000u) | (va & 0xfff); sub = (va >> 10) & 3; ap = (l2 >> (4 + sub * 2)) & 3; if (((l2 >> 4) & 0xff) != ap * 0x55u) *cache4k = 0; }
        else { pa = (l2 & 0xfffffc00u) | (va & 0x3ff); ap = (l2 >> 4) & 3; *cache4k = 0; }
        if (dac == 1 && !ap_ok(c, ap, write, user)) { *fault = 1; *fsr_out = (domain << 4) | 0xf; return 0; }
        return pa;
    }
    }
    return 0;
}

int arm_virt_to_phys(arm_cpu *c, uint32_t va, uint32_t *pa) {
    int f, c4; uint32_t fsr;
    uint32_t p = translate(c, va, 0, 0, &f, &fsr, &c4);
    if (f) return 0;
    *pa = p;
    return 1;
}

int arm_debug_read(arm_cpu *c, uint32_t va, uint32_t *val) {
    uint32_t pa;
    if (!arm_virt_to_phys(c, va, &pa)) return 0;
    uint8_t *p = bus_host_page(pa);
    if (!p) return 0;
    *val = *(uint32_t *)(p + (pa & 0xffc));
    return 1;
}

/* fill TLB entry (for RAM pages). returns pa */
static uint32_t tlb_fill(arm_cpu *c, uint32_t va, int access, int user, uint8_t **host) {
    int fault, c4; uint32_t fsr;
    uint32_t pa = translate(c, va, access, user, &fault, &fsr, &c4);
    if (fault) {
        if (access == 2) prefetch_abort(c, va, fsr);
        data_abort(c, va, fsr);
    }
    uint8_t *h = bus_host_page(pa);
    *host = h;
    if (h && c4) {
        tlbe_t *t = access == 0 ? c->tlb_r : access == 1 ? c->tlb_w : c->tlb_x;
        tlbe_t *e = &t[(va >> 12) & (TLB_SIZE - 1)];
        e->tag = (va & ~0xfffu) | (uint32_t)user;
        e->host = h;
    }
    return pa;
}

/* ------------------------------------------------------------------ */
/* Memory access                                                       */
/* ------------------------------------------------------------------ */
NOINLINE static uint32_t ld_slow(arm_cpu *c, uint32_t va, int size, int user) {
    if (va & (size - 1)) {
        if (c->align_chk) data_abort(c, va, 0x1);
        if (size == 4) {
            uint32_t v = ld_slow(c, va & ~3u, 4, user);
            int rot = (va & 3) * 8;
            return (v >> rot) | (v << (32 - rot));
        }
        va &= ~1u;
    }
    uint8_t *h;
    uint32_t pa = tlb_fill(c, va, 0, user, &h);
    if (h) {
        uint8_t *p = h + (pa & 0xfff);
        if (size == 4) return *(uint32_t *)p;
        if (size == 2) return *(uint16_t *)p;
        return *p;
    }
    return bus_read(pa, size);
}

NOINLINE static void st_slow(arm_cpu *c, uint32_t va, uint32_t v, int size, int user) {
    if (va & (size - 1)) {
        if (c->align_chk) data_abort(c, va, 0x1);
        va &= ~(uint32_t)(size - 1);
    }
    uint8_t *h;
    uint32_t pa = tlb_fill(c, va, 1, user, &h);
    if (h) {
        uint8_t *p = h + (pa & 0xfff);
        if (size == 4) *(uint32_t *)p = v;
        else if (size == 2) *(uint16_t *)p = (uint16_t)v;
        else *p = (uint8_t)v;
        return;
    }
    bus_write(pa, v, size);
}

#define TLB_HIT(t, va, u) ((t)[((va) >> 12) & (TLB_SIZE - 1)].tag == (((va) & ~0xfffu) | (u)))
#define TLB_PTR(t, va) ((t)[((va) >> 12) & (TLB_SIZE - 1)].host + ((va) & 0xfff))

INLINE uint32_t ld32u(arm_cpu *c, uint32_t va, int u) {
    if (likely(!(va & 3) && TLB_HIT(c->tlb_r, va, u))) return *(uint32_t *)TLB_PTR(c->tlb_r, va);
    return ld_slow(c, va, 4, u);
}
INLINE uint32_t ld16u(arm_cpu *c, uint32_t va, int u) {
    if (likely(!(va & 1) && TLB_HIT(c->tlb_r, va, u))) return *(uint16_t *)TLB_PTR(c->tlb_r, va);
    return ld_slow(c, va, 2, u);
}
INLINE uint32_t ld8u(arm_cpu *c, uint32_t va, int u) {
    if (likely(TLB_HIT(c->tlb_r, va, u))) return *TLB_PTR(c->tlb_r, va);
    return ld_slow(c, va, 1, u);
}
INLINE void st32u(arm_cpu *c, uint32_t va, uint32_t v, int u) {
    if (likely(!(va & 3) && TLB_HIT(c->tlb_w, va, u))) { *(uint32_t *)TLB_PTR(c->tlb_w, va) = v; return; }
    st_slow(c, va, v, 4, u);
}
INLINE void st16u(arm_cpu *c, uint32_t va, uint32_t v, int u) {
    if (likely(!(va & 1) && TLB_HIT(c->tlb_w, va, u))) { *(uint16_t *)TLB_PTR(c->tlb_w, va) = (uint16_t)v; return; }
    st_slow(c, va, v, 2, u);
}
INLINE void st8u(arm_cpu *c, uint32_t va, uint32_t v, int u) {
    if (likely(TLB_HIT(c->tlb_w, va, u))) { *TLB_PTR(c->tlb_w, va) = (uint8_t)v; return; }
    st_slow(c, va, v, 1, u);
}
#define ld32(c, a) ld32u(c, a, (c)->user)
#define ld16(c, a) ld16u(c, a, (c)->user)
#define ld8(c, a) ld8u(c, a, (c)->user)
#define st32(c, a, v) st32u(c, a, v, (c)->user)
#define st16(c, a, v) st16u(c, a, v, (c)->user)
#define st8(c, a, v) st8u(c, a, v, (c)->user)

/* word load for LDR (with rotation for unaligned when no alignment check) */
INLINE uint32_t ldr_word(arm_cpu *c, uint32_t va, int u) {
    return ld32u(c, va, u);
}

NOINLINE static void fetch_refill(arm_cpu *c, uint32_t pc) {
    int fault, c4; uint32_t fsr;
    uint32_t pa = translate(c, pc, 2, c->user, &fault, &fsr, &c4);
    if (fault) {
        c->ifsr = fsr;
        pending_abort = EXC_PABT;
        LONGJMP(c->abort_jmp);
    }
    uint8_t *h = bus_host_page(pa);
    if (!h) {
        LOG("Instruction fetch from non-RAM pa=%08x va=%08x\n", pa, pc);
        c->ifsr = 0x8;
        pending_abort = EXC_PABT;
        LONGJMP(c->abort_jmp);
    }
    (void)c4;
    c->fetch_host = h;
    c->fetch_tag = (pc & ~0xfffu) | (uint32_t)c->user;
}

INLINE uint8_t *fetch_ptr(arm_cpu *c, uint32_t pc) {
    if (unlikely(((pc & ~0xfffu) | (uint32_t)c->user) != c->fetch_tag)) fetch_refill(c, pc);
    return c->fetch_host + (pc & 0xfff);
}

/* ------------------------------------------------------------------ */
/* Condition codes                                                      */
/* ------------------------------------------------------------------ */
static uint16_t cond_table[16];

static void init_cond_table(void) {
    for (int cond = 0; cond < 16; cond++) {
        uint16_t m = 0;
        for (int f = 0; f < 16; f++) {
            int n = (f >> 3) & 1, z = (f >> 2) & 1, cc = (f >> 1) & 1, v = f & 1, r = 0;
            switch (cond) {
            case 0: r = z; break; case 1: r = !z; break;
            case 2: r = cc; break; case 3: r = !cc; break;
            case 4: r = n; break; case 5: r = !n; break;
            case 6: r = v; break; case 7: r = !v; break;
            case 8: r = cc && !z; break; case 9: r = !cc || z; break;
            case 10: r = n == v; break; case 11: r = n != v; break;
            case 12: r = !z && n == v; break; case 13: r = z || n != v; break;
            case 14: r = 1; break; case 15: r = 1; break;
            }
            if (r) m |= 1 << f;
        }
        cond_table[cond] = m;
    }
}

INLINE int cond_pass(arm_cpu *c, uint32_t cond) {
    uint32_t f = ((c->nf >> 28) & 8) | ((c->zf == 0) << 2) | (c->cf << 1) | c->vf;
    return (cond_table[cond] >> f) & 1;
}

INLINE void set_nz(arm_cpu *c, uint32_t v) { c->nf = v; c->zf = v; }

INLINE uint32_t add_flags(arm_cpu *c, uint32_t a, uint32_t b, uint32_t carry) {
    uint64_t r = (uint64_t)a + b + carry;
    uint32_t res = (uint32_t)r;
    c->cf = (uint32_t)(r >> 32);
    c->vf = ((~(a ^ b) & (a ^ res)) >> 31) & 1;
    set_nz(c, res);
    return res;
}

/* ------------------------------------------------------------------ */
/* Branch helpers                                                       */
/* ------------------------------------------------------------------ */
INLINE void write_pc_arm(arm_cpu *c, uint32_t v) { c->next_pc = v & ~3u; }
INLINE void bx(arm_cpu *c, uint32_t v) {
    if (v & 1) { c->thumb = 1; c->next_pc = v & ~1u; }
    else { c->thumb = 0; c->next_pc = v & ~3u; }
}

/* exception return: CPSR = SPSR */
static void restore_spsr(arm_cpu *c) {
    if ((c->cpsr_rest & 0x1f) == MODE_USR || (c->cpsr_rest & 0x1f) == MODE_SYS) return;
    set_cpsr(c, c->spsr, 0xffffffffu);
    if (sys_pending && c->user && sys_trace > 1) { sys_pending = 0; LOG("[ret] nr=%u r0=%08x\n", sys_nr, c->r[0]); }
}

/* ------------------------------------------------------------------ */
/* CP15                                                                 */
/* ------------------------------------------------------------------ */
static void cp15_update(arm_cpu *c) {
    c->mmu_on = c->c1 & 1;
    c->align_chk = (c->c1 >> 1) & 1;
    arm_tlb_flush(c);
}

static uint32_t cp15_read(arm_cpu *c, uint32_t crn, uint32_t crm, uint32_t op1, uint32_t op2) {
    (void)op1;
    switch (crn) {
    case 0:
        if (op2 == 1) return 0x1d152152;   /* cache type: 16K I/D */
        if (op2 == 2) return 0;            /* TCM */
        return 0x41069265;                 /* ARM926EJ-S r0p5 */
    case 1: return c->c1;
    case 2: return c->ttb;
    case 3: return c->dacr;
    case 5: return op2 == 1 ? c->ifsr : c->dfsr;
    case 6: return c->far;
    case 7:
        if ((crm == 10 || crm == 14) && op2 == 3) return 0x40000000; /* test & clean: clean */
        return 0;
    case 13: return op2 == 1 ? c->ctx_id : c->fcse_pid;
    default: return 0;
    }
}

static void cp15_write(arm_cpu *c, uint32_t crn, uint32_t crm, uint32_t op1, uint32_t op2, uint32_t v) {
    (void)op1;
    switch (crn) {
    case 1:
        v = (v & ~0x80u) | 0x50078u;   /* force little endian, SBO bits */
        c->c1 = v;
        cp15_update(c);
        break;
    case 2: c->ttb = v; arm_tlb_flush(c); break;
    case 3: c->dacr = v; arm_tlb_flush(c); break;
    case 5: if (op2 == 1) c->ifsr = v; else c->dfsr = v; break;
    case 6: c->far = v; break;
    case 7:
        if (crm == 0 && op2 == 4) c->halted = 1;     /* wait for interrupt */
        else if (crm == 5 || crm == 7) c->fetch_tag = TLB_INVALID; /* I-cache inval */
        break;
    case 8:
        if (op2 == 1) tlb_flush_va(c, v); else arm_tlb_flush(c);
        break;
    case 13:
        if (op2 == 1) c->ctx_id = v;
        else { c->fcse_pid = v & 0xfe000000u; arm_tlb_flush(c); }
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* ARM shifter                                                          */
/* ------------------------------------------------------------------ */
INLINE uint32_t shift_imm(arm_cpu *c, uint32_t v, uint32_t type, uint32_t amt, uint32_t *carry) {
    switch (type) {
    case 0: /* LSL */
        if (amt == 0) { *carry = c->cf; return v; }
        *carry = (v >> (32 - amt)) & 1; return v << amt;
    case 1: /* LSR */
        if (amt == 0) { *carry = v >> 31; return 0; }
        *carry = (v >> (amt - 1)) & 1; return v >> amt;
    case 2: /* ASR */
        if (amt == 0) { *carry = v >> 31; return (uint32_t)((int32_t)v >> 31); }
        *carry = ((int32_t)v >> (amt - 1)) & 1; return (uint32_t)((int32_t)v >> amt);
    default: /* ROR / RRX */
        if (amt == 0) { *carry = v & 1; return (c->cf << 31) | (v >> 1); }
        *carry = (v >> (amt - 1)) & 1; return (v >> amt) | (v << (32 - amt));
    }
}

INLINE uint32_t shift_reg(arm_cpu *c, uint32_t v, uint32_t type, uint32_t amt, uint32_t *carry) {
    amt &= 0xff;
    if (amt == 0) { *carry = c->cf; return v; }
    switch (type) {
    case 0:
        if (amt < 32) { *carry = (v >> (32 - amt)) & 1; return v << amt; }
        *carry = amt == 32 ? (v & 1) : 0; return 0;
    case 1:
        if (amt < 32) { *carry = (v >> (amt - 1)) & 1; return v >> amt; }
        *carry = amt == 32 ? (v >> 31) : 0; return 0;
    case 2:
        if (amt < 32) { *carry = ((int32_t)v >> (amt - 1)) & 1; return (uint32_t)((int32_t)v >> amt); }
        *carry = v >> 31; return (uint32_t)((int32_t)v >> 31);
    default:
        amt &= 31;
        if (amt == 0) { *carry = v >> 31; return v; }
        *carry = (v >> (amt - 1)) & 1; return (v >> amt) | (v << (32 - amt));
    }
}

/* saturation helpers */
INLINE int32_t sat_add(arm_cpu *c, int32_t a, int32_t b) {
    int64_t r = (int64_t)a + b;
    if (r > 0x7fffffff) { c->qf = 1; return 0x7fffffff; }
    if (r < -0x7fffffffll - 1) { c->qf = 1; return (int32_t)0x80000000; }
    return (int32_t)r;
}
INLINE int32_t sat_sub(arm_cpu *c, int32_t a, int32_t b) {
    int64_t r = (int64_t)a - b;
    if (r > 0x7fffffff) { c->qf = 1; return 0x7fffffff; }
    if (r < -0x7fffffffll - 1) { c->qf = 1; return (int32_t)0x80000000; }
    return (int32_t)r;
}

/* ------------------------------------------------------------------ */
/* ARM instruction execution                                            */
/* ------------------------------------------------------------------ */
static void arm_dataproc(arm_cpu *c, uint32_t insn) {
    uint32_t op = (insn >> 21) & 15;
    uint32_t s = (insn >> 20) & 1;
    uint32_t rn = (insn >> 16) & 15, rd = (insn >> 12) & 15;
    uint32_t op2, carry, a;

    if (insn & (1u << 25)) {
        uint32_t imm = insn & 0xff, rot = ((insn >> 8) & 15) * 2;
        op2 = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
        carry = rot ? op2 >> 31 : c->cf;
        a = c->r[rn];
    } else {
        uint32_t rm = insn & 15, type = (insn >> 5) & 3;
        if (insn & 0x10) {
            uint32_t rs = (insn >> 8) & 15;
            uint32_t vm = c->r[rm] + (rm == 15 ? 4 : 0);
            op2 = shift_reg(c, vm, type, c->r[rs], &carry);
            a = c->r[rn] + (rn == 15 ? 4 : 0);
        } else {
            op2 = shift_imm(c, c->r[rm], type, (insn >> 7) & 31, &carry);
            a = c->r[rn];
        }
    }

    uint32_t res;
    switch (op) {
    case 0: res = a & op2; if (s) { set_nz(c, res); c->cf = carry; } break;           /* AND */
    case 1: res = a ^ op2; if (s) { set_nz(c, res); c->cf = carry; } break;           /* EOR */
    case 2: if (s) res = add_flags(c, a, ~op2, 1); else res = a - op2; break;          /* SUB */
    case 3: if (s) res = add_flags(c, op2, ~a, 1); else res = op2 - a; break;          /* RSB */
    case 4: if (s) res = add_flags(c, a, op2, 0); else res = a + op2; break;           /* ADD */
    case 5: if (s) res = add_flags(c, a, op2, c->cf); else res = a + op2 + c->cf; break; /* ADC */
    case 6: if (s) res = add_flags(c, a, ~op2, c->cf); else res = a - op2 - !c->cf; break; /* SBC */
    case 7: if (s) res = add_flags(c, op2, ~a, c->cf); else res = op2 - a - !c->cf; break; /* RSC */
    case 8: res = a & op2; set_nz(c, res); c->cf = carry; goto test;                   /* TST */
    case 9: res = a ^ op2; set_nz(c, res); c->cf = carry; goto test;                   /* TEQ */
    case 10: add_flags(c, a, ~op2, 1); goto test;                                       /* CMP */
    case 11: add_flags(c, a, op2, 0); goto test;                                        /* CMN */
    case 12: res = a | op2; if (s) { set_nz(c, res); c->cf = carry; } break;          /* ORR */
    case 13: res = op2; if (s) { set_nz(c, res); c->cf = carry; } break;              /* MOV */
    case 14: res = a & ~op2; if (s) { set_nz(c, res); c->cf = carry; } break;         /* BIC */
    default: res = ~op2; if (s) { set_nz(c, res); c->cf = carry; } break;             /* MVN */
    }
    if (rd == 15) {
        if (s) {
            restore_spsr(c);
            if (c->thumb) c->next_pc = res & ~1u; else c->next_pc = res & ~3u;
        } else write_pc_arm(c, res);
        return;
    }
    c->r[rd] = res;
    return;
test:
    if (rd == 15 && s) { /* TSTP etc: legacy, update CPSR from SPSR flags */ }
}

static void arm_multiply(arm_cpu *c, uint32_t insn) {
    uint32_t rd = (insn >> 16) & 15, rn = (insn >> 12) & 15, rs = (insn >> 8) & 15, rm = insn & 15;
    uint32_t s = (insn >> 20) & 1;
    switch ((insn >> 21) & 7) {
    case 0: { uint32_t r = c->r[rm] * c->r[rs]; c->r[rd] = r; if (s) set_nz(c, r); break; }
    case 1: { uint32_t r = c->r[rm] * c->r[rs] + c->r[rn]; c->r[rd] = r; if (s) set_nz(c, r); break; }
    case 4: { uint64_t r = (uint64_t)c->r[rm] * c->r[rs]; c->r[rn] = (uint32_t)r; c->r[rd] = (uint32_t)(r >> 32);
              if (s) { c->nf = (uint32_t)(r >> 32); c->zf = (r != 0); } break; }
    case 5: { uint64_t r = (uint64_t)c->r[rm] * c->r[rs] + (((uint64_t)c->r[rd] << 32) | c->r[rn]);
              c->r[rn] = (uint32_t)r; c->r[rd] = (uint32_t)(r >> 32);
              if (s) { c->nf = (uint32_t)(r >> 32); c->zf = (r != 0); } break; }
    case 6: { int64_t r = (int64_t)(int32_t)c->r[rm] * (int32_t)c->r[rs]; c->r[rn] = (uint32_t)r; c->r[rd] = (uint32_t)((uint64_t)r >> 32);
              if (s) { c->nf = (uint32_t)((uint64_t)r >> 32); c->zf = (r != 0); } break; }
    case 7: { int64_t r = (int64_t)(int32_t)c->r[rm] * (int32_t)c->r[rs] + (int64_t)(((uint64_t)c->r[rd] << 32) | c->r[rn]);
              c->r[rn] = (uint32_t)r; c->r[rd] = (uint32_t)((uint64_t)r >> 32);
              if (s) { c->nf = (uint32_t)((uint64_t)r >> 32); c->zf = (r != 0); } break; }
    default: exc_undef(c); break;
    }
}

/* halfword / signed / doubleword transfers */
static void arm_halfword(arm_cpu *c, uint32_t insn) {
    uint32_t p = (insn >> 24) & 1, u = (insn >> 23) & 1, w = (insn >> 21) & 1, l = (insn >> 20) & 1;
    uint32_t rn = (insn >> 16) & 15, rd = (insn >> 12) & 15, sh = (insn >> 5) & 3;
    uint32_t off = (insn & (1u << 22)) ? (((insn >> 4) & 0xf0) | (insn & 15)) : c->r[insn & 15];
    uint32_t base = c->r[rn];
    uint32_t addr = p ? (u ? base + off : base - off) : base;
    uint32_t wb = u ? base + off : base - off;
    int dowb = !p || w;

    if (l) {
        uint32_t v;
        switch (sh) {
        case 1: v = ld16(c, addr); break;
        case 2: v = (uint32_t)(int32_t)(int8_t)ld8(c, addr); break;
        default: v = (uint32_t)(int32_t)(int16_t)ld16(c, addr); break;
        }
        if (dowb && rn != rd) c->r[rn] = wb;
        if (rd == 15) write_pc_arm(c, v); else c->r[rd] = v;
    } else {
        if (sh == 1) {
            uint32_t v = c->r[rd] + (rd == 15 ? 4 : 0);
            st16(c, addr, v);
            if (dowb) c->r[rn] = wb;
        } else if (sh == 2) { /* LDRD */
            if (rd & 1) { exc_undef(c); return; }
            uint32_t v0 = ld32(c, addr), v1 = ld32(c, addr + 4);
            if (dowb) c->r[rn] = wb;
            c->r[rd] = v0;
            if (rd + 1 == 15) write_pc_arm(c, v1); else c->r[rd + 1] = v1;
        } else { /* STRD */
            if (rd & 1) { exc_undef(c); return; }
            st32(c, addr, c->r[rd]);
            st32(c, addr + 4, c->r[rd + 1]);
            if (dowb) c->r[rn] = wb;
        }
    }
}

static void arm_ldrstr(arm_cpu *c, uint32_t insn) {
    uint32_t p = (insn >> 24) & 1, u = (insn >> 23) & 1, b = (insn >> 22) & 1, w = (insn >> 21) & 1, l = (insn >> 20) & 1;
    uint32_t rn = (insn >> 16) & 15, rd = (insn >> 12) & 15;
    uint32_t off;
    if (insn & (1u << 25)) {
        uint32_t carry;
        off = shift_imm(c, c->r[insn & 15], (insn >> 5) & 3, (insn >> 7) & 31, &carry);
    } else off = insn & 0xfff;
    uint32_t base = c->r[rn];
    uint32_t addr = p ? (u ? base + off : base - off) : base;
    uint32_t wb = u ? base + off : base - off;
    int usr = (!p && w) ? 1 : c->user;   /* LDRT/STRT */
    int dowb = !p || w;
    if (l) {
        uint32_t v = b ? ld8u(c, addr, usr) : ldr_word(c, addr, usr);
        if (dowb && rn != rd) c->r[rn] = wb;
        if (rd == 15) bx(c, v); else c->r[rd] = v;
    } else {
        uint32_t v = c->r[rd] + (rd == 15 ? 4 : 0);
        if (b) st8u(c, addr, v, usr); else st32u(c, addr, v, usr);
        if (dowb) c->r[rn] = wb;
    }
}

static void arm_ldmstm(arm_cpu *c, uint32_t insn) {
    uint32_t p = (insn >> 24) & 1, u = (insn >> 23) & 1, s = (insn >> 22) & 1, w = (insn >> 21) & 1, l = (insn >> 20) & 1;
    uint32_t rn = (insn >> 16) & 15, list = insn & 0xffff;
    uint32_t n = __builtin_popcount(list);
    uint32_t base = c->r[rn];
    uint32_t start, wb;
    if (n == 0) { /* unpredictable; ARMv5: transfer r15, base +/- 0x40 */
        list = 0x8000; n = 16;
    }
    if (u) { start = base + (p ? 4 : 0); wb = base + n * 4; }
    else { start = base - n * 4 + (p ? 0 : 4); wb = base - n * 4; }
    uint32_t addr = start;
    if (l) {
        uint32_t vals[16];
        int userbank = s && !(list & 0x8000);
        for (int i = 0; i < 16; i++) if (list & (1u << i)) { vals[i] = ld32(c, addr); addr += 4; }
        if (w) c->r[rn] = wb;
        if (userbank) {
            uint32_t mode = c->cpsr_rest & 0x1f;
            switch_mode(c, MODE_USR); c->user = 0;
            for (int i = 0; i < 15; i++) if (list & (1u << i)) c->r[i] = vals[i];
            switch_mode(c, mode);
        } else {
            for (int i = 0; i < 15; i++) if (list & (1u << i)) c->r[i] = vals[i];
            if (list & 0x8000) {
                if (s) { restore_spsr(c); c->next_pc = vals[15] & (c->thumb ? ~1u : ~3u); }
                else bx(c, vals[15]);
            }
        }
    } else {
        if (s) {
            uint32_t mode = c->cpsr_rest & 0x1f;
            switch_mode(c, MODE_USR); c->user = 0;
            for (int i = 0; i < 16; i++) if (list & (1u << i)) {
                uint32_t v = i == 15 ? c->r[15] + 4 : c->r[i];
                st32(c, addr, v); addr += 4;
            }
            switch_mode(c, mode);
        } else {
            int first = 1;
            for (int i = 0; i < 16; i++) if (list & (1u << i)) {
                uint32_t v = i == 15 ? c->r[15] + 4 : c->r[i];
                if (i == (int)rn && !first) v = wb;
                st32(c, addr, v); addr += 4;
                first = 0;
            }
        }
        if (w) c->r[rn] = wb;
    }
}

static void arm_misc(arm_cpu *c, uint32_t insn) {
    /* bits 27-23 = 00010, bit20 = 0, bit 7..4 various */
    uint32_t op = (insn >> 21) & 3;
    uint32_t b74 = (insn >> 4) & 15;
    if (b74 == 0) {
        if (op == 0 || op == 2) { /* MRS */
            uint32_t rd = (insn >> 12) & 15;
            c->r[rd] = (insn & (1u << 22)) ? c->spsr : arm_get_cpsr(c);
        } else { /* MSR reg */
            uint32_t v = c->r[insn & 15];
            uint32_t mask = 0;
            if (insn & (1u << 16)) mask |= 0xff;
            if (insn & (1u << 17)) mask |= 0xff00;
            if (insn & (1u << 18)) mask |= 0xff0000;
            if (insn & (1u << 19)) mask |= 0xff000000;
            if (insn & (1u << 22)) {
                int b = bank_index(c->cpsr_rest);
                if (b) c->spsr = (c->spsr & ~mask) | (v & mask);
            } else set_cpsr(c, v, mask);
        }
        return;
    }
    if (b74 == 1) {
        if (op == 1) { bx(c, c->r[insn & 15]); return; }                  /* BX */
        if (op == 3) {                                                    /* CLZ */
            uint32_t v = c->r[insn & 15];
            c->r[(insn >> 12) & 15] = v ? __builtin_clz(v) : 32;
            return;
        }
    }
    if (b74 == 2 && op == 1) { bx(c, c->r[insn & 15]); return; }         /* BXJ -> BX */
    if (b74 == 3 && op == 1) {                                            /* BLX reg */
        uint32_t t = c->r[insn & 15];
        c->r[14] = c->cur_pc + 4;
        bx(c, t);
        return;
    }
    if (b74 == 5) {                                                       /* QADD etc */
        uint32_t rm = insn & 15, rd = (insn >> 12) & 15, rn = (insn >> 16) & 15;
        int32_t a = (int32_t)c->r[rm], b = (int32_t)c->r[rn];
        switch (op) {
        case 0: c->r[rd] = (uint32_t)sat_add(c, a, b); break;
        case 1: c->r[rd] = (uint32_t)sat_sub(c, a, b); break;
        case 2: c->r[rd] = (uint32_t)sat_add(c, a, sat_add(c, b, b)); break;
        case 3: c->r[rd] = (uint32_t)sat_sub(c, a, sat_add(c, b, b)); break;
        }
        return;
    }
    if (b74 == 7 && op == 1) {                                            /* BKPT */
        take_exception(c, MODE_ABT, 0x0c, c->cur_pc + 4, 0);
        return;
    }
    if ((b74 & 9) == 8) {                                                 /* signed multiplies */
        uint32_t rd = (insn >> 16) & 15, rn = (insn >> 12) & 15, rs = (insn >> 8) & 15, rm = insn & 15;
        int x = (insn >> 5) & 1, y = (insn >> 6) & 1;
        int32_t vm = x ? (int16_t)(c->r[rm] >> 16) : (int16_t)c->r[rm];
        int32_t vs = y ? (int16_t)(c->r[rs] >> 16) : (int16_t)c->r[rs];
        switch (op) {
        case 0: { /* SMLAxy */
            int32_t prod = vm * vs;
            int64_t r = (int64_t)prod + (int32_t)c->r[rn];
            if (r != (int32_t)r) c->qf = 1;
            c->r[rd] = (uint32_t)r;
            break; }
        case 1: { /* SMLAWy / SMULWy */
            int64_t prod = ((int64_t)(int32_t)c->r[rm] * vs) >> 16;
            if (!x) { int64_t r = prod + (int32_t)c->r[rn]; if (r != (int32_t)r) c->qf = 1; c->r[rd] = (uint32_t)r; }
            else c->r[rd] = (uint32_t)prod;
            break; }
        case 2: { /* SMLALxy */
            int64_t acc = (int64_t)(((uint64_t)c->r[rd] << 32) | c->r[rn]);
            acc += (int64_t)(vm * vs);
            c->r[rn] = (uint32_t)acc; c->r[rd] = (uint32_t)((uint64_t)acc >> 32);
            break; }
        case 3: c->r[rd] = (uint32_t)(vm * vs); break; /* SMULxy */
        }
        return;
    }
    exc_undef(c);
}

static void arm_coproc(arm_cpu *c, uint32_t insn) {
    uint32_t cp = (insn >> 8) & 15;
    if ((insn & 0x0f000010) == 0x0e000010 && cp == 15) {
        uint32_t op1 = (insn >> 21) & 7, crn = (insn >> 16) & 15, rd = (insn >> 12) & 15, crm = insn & 15, op2 = (insn >> 5) & 7;
        if (c->user) { exc_undef(c); return; }
        if (insn & (1u << 20)) {
            uint32_t v = cp15_read(c, crn, crm, op1, op2);
            if (rd == 15) { c->nf = v; c->zf = !(v & 0x40000000u); c->cf = (v >> 29) & 1; c->vf = (v >> 28) & 1; }
            else c->r[rd] = v;
        } else {
            cp15_write(c, crn, crm, op1, op2, c->r[rd] + (rd == 15 ? 4 : 0));
        }
        return;
    }
    exc_undef(c);
}

static void arm_exec(arm_cpu *c, uint32_t insn) {
    uint32_t cond = insn >> 28;
    if (cond != 14) {
        if (cond == 15) {
            /* unconditional space */
            if ((insn & 0x0e000000) == 0x0a000000) { /* BLX imm */
                int32_t off = ((int32_t)(insn << 8) >> 6) | ((insn >> 23) & 2);
                c->r[14] = c->cur_pc + 4;
                c->thumb = 1;
                c->next_pc = c->cur_pc + 8 + off;
                return;
            }
            if ((insn & 0x0d70f000) == 0x0550f000) return; /* PLD */
            exc_undef(c);
            return;
        }
        if (!cond_pass(c, cond)) return;
    }
    switch ((insn >> 25) & 7) {
    case 0:
        if ((insn & 0x90) == 0x90) {
            if ((insn & 0x60) == 0) {
                if ((insn & 0x0f800000) == 0x01000000) { /* SWP / SWPB */
                    uint32_t rn = (insn >> 16) & 15, rd = (insn >> 12) & 15, rm = insn & 15;
                    uint32_t addr = c->r[rn];
                    if (insn & (1u << 22)) {
                        uint32_t t = ld8(c, addr); st8(c, addr, c->r[rm]); c->r[rd] = t;
                    } else {
                        uint32_t t = ldr_word(c, addr, c->user); st32(c, addr, c->r[rm]); c->r[rd] = t;
                    }
                    return;
                }
                if ((insn & 0x0f000000) == 0) { arm_multiply(c, insn); return; }
                exc_undef(c); return;
            }
            arm_halfword(c, insn);
            return;
        }
        if ((insn & 0x01900000) == 0x01000000) { arm_misc(c, insn); return; }
        arm_dataproc(c, insn);
        return;
    case 1:
        if ((insn & 0x01900000) == 0x01000000) {
            if (insn & (1u << 21)) { /* MSR imm */
                uint32_t imm = insn & 0xff, rot = ((insn >> 8) & 15) * 2;
                uint32_t v = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
                uint32_t mask = 0;
                if (insn & (1u << 16)) mask |= 0xff;
                if (insn & (1u << 17)) mask |= 0xff00;
                if (insn & (1u << 18)) mask |= 0xff0000;
                if (insn & (1u << 19)) mask |= 0xff000000;
                if (insn & (1u << 22)) { if (bank_index(c->cpsr_rest)) c->spsr = (c->spsr & ~mask) | (v & mask); }
                else set_cpsr(c, v, mask);
                return;
            }
            exc_undef(c); return;
        }
        arm_dataproc(c, insn);
        return;
    case 2:
        arm_ldrstr(c, insn);
        return;
    case 3:
        if (insn & 0x10) { exc_undef(c); return; }
        arm_ldrstr(c, insn);
        return;
    case 4:
        arm_ldmstm(c, insn);
        return;
    case 5: {
        int32_t off = (int32_t)(insn << 8) >> 6;
        if (insn & (1u << 24)) c->r[14] = c->cur_pc + 4;
        c->next_pc = c->cur_pc + 8 + off;
        return;
    }
    case 6:
        exc_undef(c);  /* LDC/STC/MCRR */
        return;
    default:
        if (insn & (1u << 24)) { exc_swi(c); return; }
        arm_coproc(c, insn);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Thumb                                                                */
/* ------------------------------------------------------------------ */
static void thumb_exec(arm_cpu *c, uint32_t i) {
    uint32_t pc = c->cur_pc + 4;
    switch (i >> 11) {
    case 0: case 1: case 2: { /* shift imm */
        uint32_t rd = i & 7, rm = (i >> 3) & 7, amt = (i >> 6) & 31, carry;
        uint32_t r = shift_imm(c, c->r[rm], i >> 11, amt, &carry);
        c->r[rd] = r; set_nz(c, r); c->cf = carry;
        return;
    }
    case 3: { /* add/sub */
        uint32_t rd = i & 7, rn = (i >> 3) & 7;
        uint32_t v = (i & 0x400) ? ((i >> 6) & 7) : c->r[(i >> 6) & 7];
        if (i & 0x200) c->r[rd] = add_flags(c, c->r[rn], ~v, 1);
        else c->r[rd] = add_flags(c, c->r[rn], v, 0);
        return;
    }
    case 4: { uint32_t rd = (i >> 8) & 7, v = i & 0xff; c->r[rd] = v; set_nz(c, v); return; }
    case 5: { uint32_t rd = (i >> 8) & 7; add_flags(c, c->r[rd], ~(i & 0xff), 1); return; }
    case 6: { uint32_t rd = (i >> 8) & 7; c->r[rd] = add_flags(c, c->r[rd], i & 0xff, 0); return; }
    case 7: { uint32_t rd = (i >> 8) & 7; c->r[rd] = add_flags(c, c->r[rd], ~(i & 0xff), 1); return; }
    case 8:
        if (!(i & 0x400)) { /* ALU */
            uint32_t rd = i & 7, rm = (i >> 3) & 7, a = c->r[rd], b = c->r[rm], r, carry;
            switch ((i >> 6) & 15) {
            case 0: r = a & b; c->r[rd] = r; set_nz(c, r); break;
            case 1: r = a ^ b; c->r[rd] = r; set_nz(c, r); break;
            case 2: r = shift_reg(c, a, 0, b, &carry); c->r[rd] = r; set_nz(c, r); c->cf = carry; break;
            case 3: r = shift_reg(c, a, 1, b, &carry); c->r[rd] = r; set_nz(c, r); c->cf = carry; break;
            case 4: r = shift_reg(c, a, 2, b, &carry); c->r[rd] = r; set_nz(c, r); c->cf = carry; break;
            case 5: c->r[rd] = add_flags(c, a, b, c->cf); break;
            case 6: c->r[rd] = add_flags(c, a, ~b, c->cf); break;
            case 7: r = shift_reg(c, a, 3, b, &carry); c->r[rd] = r; set_nz(c, r); c->cf = carry; break;
            case 8: set_nz(c, a & b); break;
            case 9: c->r[rd] = add_flags(c, 0, ~b, 1); break;
            case 10: add_flags(c, a, ~b, 1); break;
            case 11: add_flags(c, a, b, 0); break;
            case 12: r = a | b; c->r[rd] = r; set_nz(c, r); break;
            case 13: r = a * b; c->r[rd] = r; set_nz(c, r); break;
            case 14: r = a & ~b; c->r[rd] = r; set_nz(c, r); break;
            default: r = ~b; c->r[rd] = r; set_nz(c, r); break;
            }
            return;
        } else { /* hi register ops / BX */
            uint32_t rd = (i & 7) | ((i >> 4) & 8), rm = (i >> 3) & 15;
            uint32_t vm = rm == 15 ? pc : c->r[rm];
            switch ((i >> 8) & 3) {
            case 0: {
                uint32_t vd = rd == 15 ? pc : c->r[rd];
                uint32_t r = vd + vm;
                if (rd == 15) c->next_pc = r & ~1u; else c->r[rd] = r;
                return; }
            case 1: { uint32_t vd = rd == 15 ? pc : c->r[rd]; add_flags(c, vd, ~vm, 1); return; }
            case 2:
                if (rd == 15) c->next_pc = vm & ~1u; else c->r[rd] = vm;
                return;
            default:
                if (i & 0x80) c->r[14] = (c->cur_pc + 2) | 1;  /* BLX */
                bx(c, vm);
                return;
            }
        }
    case 9: { /* LDR pc-rel */
        uint32_t rd = (i >> 8) & 7;
        c->r[rd] = ld32(c, (pc & ~3u) + (i & 0xff) * 4);
        return;
    }
    case 10: case 11: { /* load/store reg offset */
        uint32_t rd = i & 7, rn = (i >> 3) & 7, rm = (i >> 6) & 7;
        uint32_t addr = c->r[rn] + c->r[rm];
        switch ((i >> 9) & 7) {
        case 0: st32(c, addr, c->r[rd]); break;
        case 1: st16(c, addr, c->r[rd]); break;
        case 2: st8(c, addr, c->r[rd]); break;
        case 3: c->r[rd] = (uint32_t)(int32_t)(int8_t)ld8(c, addr); break;
        case 4: c->r[rd] = ldr_word(c, addr, c->user); break;
        case 5: c->r[rd] = ld16(c, addr); break;
        case 6: c->r[rd] = ld8(c, addr); break;
        default: c->r[rd] = (uint32_t)(int32_t)(int16_t)ld16(c, addr); break;
        }
        return;
    }
    case 12: { uint32_t rd = i & 7, rn = (i >> 3) & 7; st32(c, c->r[rn] + ((i >> 6) & 31) * 4, c->r[rd]); return; }
    case 13: { uint32_t rd = i & 7, rn = (i >> 3) & 7; c->r[rd] = ldr_word(c, c->r[rn] + ((i >> 6) & 31) * 4, c->user); return; }
    case 14: { uint32_t rd = i & 7, rn = (i >> 3) & 7; st8(c, c->r[rn] + ((i >> 6) & 31), c->r[rd]); return; }
    case 15: { uint32_t rd = i & 7, rn = (i >> 3) & 7; c->r[rd] = ld8(c, c->r[rn] + ((i >> 6) & 31)); return; }
    case 16: { uint32_t rd = i & 7, rn = (i >> 3) & 7; st16(c, c->r[rn] + ((i >> 6) & 31) * 2, c->r[rd]); return; }
    case 17: { uint32_t rd = i & 7, rn = (i >> 3) & 7; c->r[rd] = ld16(c, c->r[rn] + ((i >> 6) & 31) * 2); return; }
    case 18: { uint32_t rd = (i >> 8) & 7; st32(c, c->r[13] + (i & 0xff) * 4, c->r[rd]); return; }
    case 19: { uint32_t rd = (i >> 8) & 7; c->r[rd] = ldr_word(c, c->r[13] + (i & 0xff) * 4, c->user); return; }
    case 20: { uint32_t rd = (i >> 8) & 7; c->r[rd] = (pc & ~3u) + (i & 0xff) * 4; return; }
    case 21: { uint32_t rd = (i >> 8) & 7; c->r[rd] = c->r[13] + (i & 0xff) * 4; return; }
    case 22: case 23: {
        uint32_t op = (i >> 8) & 15;
        if (op == 0) { /* add/sub sp */
            uint32_t v = (i & 0x7f) * 4;
            if (i & 0x80) c->r[13] -= v; else c->r[13] += v;
            return;
        }
        if (op == 4 || op == 5) { /* PUSH */
            uint32_t list = i & 0xff, n = __builtin_popcount(list) + ((i >> 8) & 1);
            uint32_t addr = c->r[13] - n * 4;
            uint32_t a = addr;
            for (int k = 0; k < 8; k++) if (list & (1u << k)) { st32(c, a, c->r[k]); a += 4; }
            if (i & 0x100) st32(c, a, c->r[14]);
            c->r[13] = addr;
            return;
        }
        if (op == 12 || op == 13) { /* POP */
            uint32_t list = i & 0xff;
            uint32_t a = c->r[13];
            uint32_t vals[9];
            for (int k = 0; k < 8; k++) if (list & (1u << k)) { vals[k] = ld32(c, a); a += 4; }
            if (i & 0x100) { vals[8] = ld32(c, a); a += 4; }
            for (int k = 0; k < 8; k++) if (list & (1u << k)) c->r[k] = vals[k];
            c->r[13] = a;
            if (i & 0x100) bx(c, vals[8]);
            return;
        }
        if (op == 14) { take_exception(c, MODE_ABT, 0x0c, c->cur_pc + 4, 0); return; } /* BKPT */
        exc_undef(c);
        return;
    }
    case 24: { /* STMIA */
        uint32_t rn = (i >> 8) & 7, list = i & 0xff, a = c->r[rn];
        uint32_t n = __builtin_popcount(list);
        int first = 1;
        for (int k = 0; k < 8; k++) if (list & (1u << k)) {
            uint32_t v = c->r[k];
            if (k == (int)rn && !first) v = c->r[rn] + n * 4;
            st32(c, a, v); a += 4; first = 0;
        }
        c->r[rn] = a;
        return;
    }
    case 25: { /* LDMIA */
        uint32_t rn = (i >> 8) & 7, list = i & 0xff, a = c->r[rn];
        uint32_t vals[8];
        for (int k = 0; k < 8; k++) if (list & (1u << k)) { vals[k] = ld32(c, a); a += 4; }
        c->r[rn] = a;
        for (int k = 0; k < 8; k++) if (list & (1u << k)) c->r[k] = vals[k];
        return;
    }
    case 26: case 27: {
        uint32_t cond = (i >> 8) & 15;
        if (cond == 15) { exc_swi(c); return; }
        if (cond == 14) { exc_undef(c); return; }
        if (cond_pass(c, cond)) c->next_pc = pc + ((int32_t)(int8_t)(i & 0xff) << 1);
        return;
    }
    case 28: c->next_pc = pc + ((int32_t)(i << 21) >> 20); return;
    case 29: { /* BLX suffix */
        if (i & 1) { exc_undef(c); return; }
        uint32_t t = c->r[14] + ((i & 0x7ff) << 1);
        c->r[14] = (c->cur_pc + 2) | 1;
        c->thumb = 0;
        c->next_pc = t & ~3u;
        return;
    }
    case 30: c->r[14] = pc + ((int32_t)(i << 21) >> 9); return;
    default: { /* BL suffix */
        uint32_t t = c->r[14] + ((i & 0x7ff) << 1);
        c->r[14] = (c->cur_pc + 2) | 1;
        c->next_pc = t;
        return;
    }
    }
}

/* ------------------------------------------------------------------ */
/* Main loop                                                            */
/* ------------------------------------------------------------------ */
static int cond_init;

static void check_interrupts(arm_cpu *c) {
    if (c->fiq_line && !(c->cpsr_rest & 0x40)) {
        take_exception(c, MODE_FIQ, 0x1c, c->next_pc + 4, 1);
    } else if (c->irq_line && !(c->cpsr_rest & 0x80)) {
        take_exception(c, MODE_IRQ, 0x18, c->next_pc + 4, 0);
    }
}

void arm_run(arm_cpu *c, uint64_t until) {
    if (!cond_init) { init_cond_table(); cond_init = 1; }
    c->stop_at = until;
    if (SETJMP(c->abort_jmp)) {
        /* returned from an abort */
        if (exc_trace > 1) LOG("%s at pc=%08x far=%08x fsr=%x\n", pending_abort == EXC_DABT ? "DABT" : "PABT", c->cur_pc, c->far, pending_abort == EXC_DABT ? c->dfsr : c->ifsr);
        if (pending_abort == EXC_DABT) take_exception(c, MODE_ABT, 0x10, c->cur_pc + 8, 0);
        else take_exception(c, MODE_ABT, 0x0c, c->cur_pc + 4, 0);
        pending_abort = EXC_NONE;
        c->cycles++;
    }
    while (c->cycles < c->stop_at) {
        if (unlikely(c->halted)) {
            if (c->irq_line || c->fiq_line) c->halted = 0;
            else { c->cycles = c->stop_at; break; }
        }
        if (unlikely(c->irq_line | c->fiq_line)) check_interrupts(c);
        uint32_t pc = c->next_pc;
        if (unlikely(pc == c->idle_pc) && !c->irq_line && !c->fiq_line && !c->user) {
            uint32_t fl = 4;
            if (arm_debug_read(c, c->r[5], &fl) && !(fl & 4) && !(c->cpsr_rest & 0x80)) { c->halted = 1; c->cycles = c->stop_at; break; }
        }
        c->cur_pc = pc;
        if (c->thumb) {
            uint32_t insn = *(uint16_t *)fetch_ptr(c, pc);
            c->r[15] = pc + 4;
            c->next_pc = pc + 2;
            thumb_exec(c, insn);
        } else {
            uint32_t insn = *(uint32_t *)fetch_ptr(c, pc);
            c->r[15] = pc + 8;
            c->next_pc = pc + 4;
            arm_exec(c, insn);
        }
        c->cycles++;
    }
}
