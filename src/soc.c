/* Nuvoton W55VA91 SoC peripherals: bus, AIC, timers, GPIO, ADC, UART, LCD, misc */
#include "soc.h"
#include "arm.h"

uint8_t *ram;
uint8_t sram[SRAM_SIZE];
uint64_t next_event = ~0ull;
int log_level = 1;
void (*uart_tx_hook)(int ch);

#define IO_BASE 0xFFF00000u
#define IO_PAGES 0x90
static uint32_t regs[IO_PAGES][1024];     /* backing store for simple registers */
static uint8_t reg_seen[IO_PAGES][1024];

uint64_t emu_cycles(void) { return cpu.cycles; }

/* ------------------------------------------------------------------ */
/* Event scheduling                                                     */
/* ------------------------------------------------------------------ */
static uint64_t timer_next[2];
static uint64_t adc_next = ~0ull;
static uint64_t vsync_next = ~0ull;
uint64_t apu_next = ~0ull;

void sched_update(void) {
    uint64_t n = ~0ull;
    if (timer_next[0] < n) n = timer_next[0];
    if (timer_next[1] < n) n = timer_next[1];
    if (adc_next < n) n = adc_next;
    if (vsync_next < n) n = vsync_next;
    if (apu_next < n) n = apu_next;
    next_event = n;
    if (n < cpu.stop_at) cpu.stop_at = n;
}

void sched_set(uint64_t *slot, uint64_t when) {
    *slot = when;
    sched_update();
}

/* ------------------------------------------------------------------ */
/* AIC                                                                  */
/* ------------------------------------------------------------------ */
static uint32_t aic_raw, aic_sw, aic_mask, aic_scr[32];
uint64_t aic_hist[32];

static void aic_update(void) {
    uint32_t pend = (aic_raw | aic_sw) & aic_mask & ~1u;
    uint32_t fiq = 0;
    for (uint32_t p = pend; p; p &= p - 1) {
        int i = __builtin_ctz(p);
        if ((aic_scr[i] & 7) == 0) fiq |= 1u << i;
    }
    cpu.irq_line = (pend & ~fiq) != 0;
    cpu.fiq_line = fiq != 0;
}

void aic_set_line(int irq, int level) {
    uint32_t b = 1u << irq;
    uint32_t old = aic_raw;
    if (level) aic_raw |= b; else aic_raw &= ~b;
    if (old != aic_raw) aic_update();
}

static uint32_t aic_highest(void) {
    uint32_t pend = (aic_raw | aic_sw) & aic_mask & ~1u;
    if (!pend) return 0;
    /* highest priority = lowest level number; ties -> lowest irq number */
    int best = -1, bestp = 99;
    for (uint32_t p = pend; p; p &= p - 1) {
        int i = __builtin_ctz(p);
        int pr = aic_scr[i] & 7;
        if (pr < bestp) { bestp = pr; best = i; }
    }
    return (uint32_t)best;
}

static uint32_t aic_read(uint32_t off) {
    switch (off) {
    case 0x100: return aic_raw | aic_sw;
    case 0x104: return aic_raw | aic_sw;
    case 0x108: return (aic_raw | aic_sw) & aic_mask;
    case 0x10c: return aic_highest() << 2;
    case 0x110: { uint32_t h = aic_highest(); aic_hist[h]++; return h; }
    case 0x114: return aic_mask;
    case 0x118: return (cpu.fiq_line ? 1 : 0) | (cpu.irq_line ? 2 : 0);
    default:
        if (off < 0x80) return aic_scr[off >> 2];
        return regs[0x83][off >> 2];
    }
}

static void aic_write(uint32_t off, uint32_t v) {
    switch (off) {
    case 0x120: aic_mask |= v; break;
    case 0x124: aic_mask &= ~v; break;
    case 0x128: aic_sw |= v; break;
    case 0x12c: aic_sw &= ~v; break;
    case 0x130: break; /* EOSCR */
    default:
        if (off < 0x80) { aic_scr[off >> 2] = v; break; }
        regs[0x83][off >> 2] = v;
        return;
    }
    aic_update();
}

/* ------------------------------------------------------------------ */
/* Timers (27 MHz input)                                                */
/* ------------------------------------------------------------------ */
#define TMR_CLK 27000000ull
static uint32_t tcsr[2], ticr[2], tisr, wtcr;
static uint64_t tstart[2];       /* cycle at which current period started */
static uint64_t tperiod[2];      /* period in cpu cycles */

static uint64_t tmr_cycles(int n, uint32_t count) {
    uint64_t pre = (tcsr[n] & 0xff) + 1;
    return (uint64_t)count * pre * CPU_HZ / TMR_CLK;
}

static void tmr_start(int n) {
    if ((tcsr[n] & (1u << 30)) && ticr[n]) {
        tperiod[n] = tmr_cycles(n, ticr[n]);
        if (tperiod[n] < 16) tperiod[n] = 16;
        tstart[n] = cpu.cycles;
        timer_next[n] = cpu.cycles + tperiod[n];
    } else timer_next[n] = ~0ull;
    sched_update();
}

static void tmr_expire(int n) {
    tisr |= 1u << n;
    if (tcsr[n] & (1u << 29)) aic_set_line(IRQ_TIMER0 + 0, 1);
    uint32_t mode = (tcsr[n] >> 27) & 3;
    if (mode == 0) { /* one shot */
        tcsr[n] &= ~(1u << 30);
        timer_next[n] = ~0ull;
    } else {
        tstart[n] += tperiod[n];
        if (tstart[n] + tperiod[n] < cpu.cycles) tstart[n] = cpu.cycles; /* catch-up */
        timer_next[n] = tstart[n] + tperiod[n];
    }
}

static uint32_t tmr_read(uint32_t off) {
    switch (off) {
    case 0x00: case 0x04: {
        int n = off >> 2;
        return (tcsr[n] & ~(1u << 25)) | ((timer_next[n] != ~0ull) ? (1u << 25) : 0);
    }
    case 0x08: case 0x0c: return ticr[(off - 8) >> 2];
    case 0x10: case 0x14: {
        int n = (off - 0x10) >> 2;
        if (timer_next[n] == ~0ull) return 0;
        uint64_t rem = timer_next[n] > cpu.cycles ? timer_next[n] - cpu.cycles : 0;
        uint64_t pre = (tcsr[n] & 0xff) + 1;
        return (uint32_t)(rem * TMR_CLK / CPU_HZ / pre);
    }
    case 0x18: return tisr;
    case 0x1c: return wtcr;
    }
    return 0;
}

static void tmr_write(uint32_t off, uint32_t v) {
    switch (off) {
    case 0x00: case 0x04: {
        int n = off >> 2;
        tcsr[n] = v;
        if (v & (1u << 26)) { tcsr[n] &= ~((1u << 26) | (1u << 30)); timer_next[n] = ~0ull; sched_update(); }
        else tmr_start(n);
        break;
    }
    case 0x08: case 0x0c: ticr[(off - 8) >> 2] = v & 0xffffff; tmr_start((off - 8) >> 2); break;
    case 0x18:
        tisr &= ~v;
        if (!(tisr & 3)) aic_set_line(IRQ_TIMER0, 0);
        break;
    case 0x1c: wtcr = v & ~1u; break;    /* watchdog: never fires */
    }
}

/* ------------------------------------------------------------------ */
/* GPIO + keypad matrix                                                 */
/* ------------------------------------------------------------------ */
static uint32_t gp_omd[5], gp_puen[5], gp_dout[5], gp_in[5];
static uint32_t irqsrc[4], irqen[4], irqlhsel, irqlh[4], tgsrc[2], dbnce;
static uint16_t key_matrix[6];       /* bit j set: key at (drive i, sense j) pressed */
static uint32_t last_pin[5];

static uint32_t gpio_pin(int p) {
    uint32_t in = gp_in[p];
    if (p == 4) {
        /* sense lines E4..E13: pulled up, pulled low by a pressed key on an active-low drive line */
        uint32_t low = 0;
        for (int i = 0; i < 6; i++) {
            int port = i < 4 ? 3 : 2, bit = i;
            int driven_low = (gp_omd[port] >> bit & 1) && !(gp_dout[port] >> bit & 1);
            if (driven_low) low |= (uint32_t)key_matrix[i] << 4;
        }
        in &= ~low;
    }
    return (gp_dout[p] & gp_omd[p]) | (in & ~gp_omd[p]);
}

/* port index for irq grouping regs: A=0 B=1 C=2 E=3 ; tgsrc: A,B in [0], C,E in [1] */
static void gpio_check_irq(int p) {
    uint32_t now = gpio_pin(p);
    uint32_t chg = now ^ last_pin[p];
    last_pin[p] = now;
    if (!chg || p == 3) return;
    int gi = p == 4 ? 3 : p;
    uint32_t fall = chg & ~now & irqen[gi] & 0xffff;
    uint32_t rise = chg & now & (irqen[gi] >> 16);
    uint32_t trig = (fall | rise) & 0xffff;
    if (!trig) return;
    int ti = (p <= 1) ? 0 : 1;
    int sh = (p == 1 || p == 4) ? 16 : 0;
    tgsrc[ti] |= trig << sh;
    for (uint32_t t = trig; t; t &= t - 1) {
        int b = __builtin_ctz(t);
        int grp = (irqsrc[gi] >> (b * 2)) & 3;
        aic_set_line(IRQ_IRQ0 + grp, 1);
    }
}

static void gpio_update_irq_lines(void) {
    /* recompute nIRQ0-3 from latched trigger sources */
    int lvl[4] = {0, 0, 0, 0};
    for (int ti = 0; ti < 2; ti++) {
        for (uint32_t t = tgsrc[ti]; t; t &= t - 1) {
            int b = __builtin_ctz(t);
            int p = ti == 0 ? (b < 16 ? 0 : 1) : (b < 16 ? 2 : 4);
            int gi = p == 4 ? 3 : p;
            int grp = (irqsrc[gi] >> ((b & 15) * 2)) & 3;
            lvl[grp] = 1;
        }
    }
    for (int g = 0; g < 4; g++) aic_set_line(IRQ_IRQ0 + g, lvl[g]);
}

void keypad_set(int drive, int sense, int pressed) {
    if (drive < 0 || drive > 5 || sense < 0 || sense > 9) return;
    if (pressed) key_matrix[drive] |= 1u << sense; else key_matrix[drive] &= ~(1u << sense);
    gpio_check_irq(4);
}

void gpio_set_input(int port, int bit, int level) {
    if (level) gp_in[port] |= 1u << bit; else gp_in[port] &= ~(1u << bit);
    gpio_check_irq(port);
}

static uint32_t gpio_read(uint32_t off) {
    if (off < 0x50) {
        int p = off >> 4;
        switch (off & 15) {
        case 0: return gp_omd[p];
        case 4: return gp_puen[p];
        case 8: return gp_dout[p];
        default: return gpio_pin(p);
        }
    }
    switch (off) {
    case 0x70: return dbnce;
    case 0x80: case 0x84: case 0x88: case 0x8c: return irqsrc[(off - 0x80) >> 2];
    case 0x90: case 0x94: case 0x98: case 0x9c: return irqen[(off - 0x90) >> 2];
    case 0xa0: return irqlhsel;
    case 0xa4: case 0xa8: case 0xac: case 0xb0: return irqlh[(off - 0xa4) >> 2];
    case 0xb4: return tgsrc[0];
    case 0xb8: return tgsrc[1];
    }
    return regs[0x84][off >> 2];
}

static void gpio_write(uint32_t off, uint32_t v) {
    if (off < 0x50) {
        int p = off >> 4;
        switch (off & 15) {
        case 0: gp_omd[p] = v; break;
        case 4: gp_puen[p] = v; break;
        case 8: gp_dout[p] = v; break;
        default: return;
        }
        /* drive lines changing can change port E inputs; don't raise irqs for scanning */
        last_pin[4] = gpio_pin(4);
        last_pin[p] = gpio_pin(p);
        return;
    }
    switch (off) {
    case 0x70: dbnce = v; return;
    case 0x80: case 0x84: case 0x88: case 0x8c: irqsrc[(off - 0x80) >> 2] = v; return;
    case 0x90: case 0x94: case 0x98: case 0x9c: irqen[(off - 0x90) >> 2] = v; last_pin[(off - 0x90) >> 2 == 3 ? 4 : (off - 0x90) >> 2] = gpio_pin((off - 0x90) >> 2 == 3 ? 4 : (off - 0x90) >> 2); return;
    case 0xa0: irqlhsel = v; return;
    case 0xb4: tgsrc[0] &= ~v; gpio_update_irq_lines(); return;
    case 0xb8: tgsrc[1] &= ~v; gpio_update_irq_lines(); return;
    }
    regs[0x84][off >> 2] = v;
}

/* ------------------------------------------------------------------ */
/* ADC / touch / battery                                                */
/* ------------------------------------------------------------------ */
int battery_level = 0x3a0;
static uint32_t adc_con, adc_tsc, adc_dly, adc_x, adc_y;
static int touch_down, touch_x, touch_y;

static void adc_irq_update(void) {
    int lvl = 0;
    if ((adc_con & (1u << 18)) && (adc_con & (1u << 21))) lvl = 1;
    if ((adc_con & (1u << 20)) && (adc_con & (1u << 23))) lvl = 1;
    aic_set_line(IRQ_ADC, lvl);
}

static void adc_event(void) {
    adc_next = ~0ull;
    uint32_t mode = (adc_con >> 14) & 3;
    if (mode == 0) {
        uint32_t ch = (adc_con >> 9) & 7;
        adc_x = ch == 7 ? (uint32_t)battery_level : 0x200;
    } else if (mode == 2 || mode == 1) {
        adc_x = (uint32_t)(touch_x * 1024 / LCD_W);
        adc_y = (uint32_t)(touch_y * 1024 / LCD_H);
    }
    adc_con &= ~(1u << 13);
    adc_con |= 1u << 18;
    adc_irq_update();
}

void touch_set(int down, int x, int y) {
    touch_x = LCD_W - x; touch_y = y;
    if (down && !touch_down && ((adc_con >> 14) & 3) == 3) { adc_con |= 1u << 20; adc_irq_update(); }
    touch_down = down;
}

static uint32_t adc_read(uint32_t off) {
    switch (off) {
    case 0x00: return adc_con;
    case 0x04: return (adc_tsc & ~1u) | (touch_down ? 1 : 0);
    case 0x08: return adc_dly;
    case 0x0c: return adc_x;
    case 0x10: return adc_y;
    }
    return regs[0x85][off >> 2];
}

static void adc_write(uint32_t off, uint32_t v) {
    switch (off) {
    case 0x00:
        adc_con = v;
        if (v & (1u << 13)) sched_set(&adc_next, cpu.cycles + CPU_HZ / 20000);
        if (((v >> 14) & 3) == 3 && touch_down) adc_con |= 1u << 20;
        adc_irq_update();
        return;
    case 0x04: adc_tsc = v; return;
    case 0x08: adc_dly = v; return;
    }
    regs[0x85][off >> 2] = v;
}

/* ------------------------------------------------------------------ */
/* UART                                                                 */
/* ------------------------------------------------------------------ */
static uint32_t uart_read(uint32_t off) {
    switch (off) {
    case 0x14: return 0x60;  /* LSR: THRE | TEMT */
    case 0x18: return 0xb0;  /* MSR */
    case 0x08: return 0xc1;  /* IIR: no interrupt */
    }
    return regs[0x80][off >> 2];
}
static void uart_write(uint32_t off, uint32_t v) {
    if (off == 0 && !(regs[0x80][0x0c >> 2] & 0x80)) {
        if (uart_tx_hook) uart_tx_hook((int)(v & 0xff));
        return;
    }
    regs[0x80][off >> 2] = v;
}

/* ------------------------------------------------------------------ */
/* LCD (VPOST)                                                          */
/* ------------------------------------------------------------------ */
uint32_t lcd_fb_addr(void) {
    uint32_t a = regs[0x06][0x50 >> 2];
    if (a == 0 || a >= RAM_SIZE) a = 0x580000;
    return a;
}
int lcd_enabled(void) { return 1; }

static uint32_t lcd_read(uint32_t off) {
    switch (off) {
    case 0x20: return regs[0x06][off >> 2] & ~0x04000000u;  /* MPU cmd busy bit clear */
    case 0x08: return regs[0x06][off >> 2];
    }
    return regs[0x06][off >> 2];
}
static void lcd_write(uint32_t off, uint32_t v) {
    regs[0x06][off >> 2] = v;
    if (off == 0x08) {
        aic_set_line(IRQ_VPOST, (v & 0x02) != 0);
        /* LCDCInt: bits written 1 to low byte clear status */
        if ((v & 0x20000) && vsync_next == ~0ull) sched_set(&vsync_next, cpu.cycles + CPU_HZ / 60);
    }
}

static void vsync_event(void) {
    uint32_t *r = &regs[0x06][0x08 >> 2];
    if (*r & 0x20000) {
        *r |= 0x02;   /* VIN flag */
        aic_set_line(IRQ_VPOST, 1);
        vsync_next = cpu.cycles + CPU_HZ / 60;
    } else vsync_next = ~0ull;
}

/* ------------------------------------------------------------------ */
/* GDMA (2 channels, memory to memory)                                  */
/* ------------------------------------------------------------------ */
static void gdma_write(uint32_t off, uint32_t v) {
    regs[0x03][off >> 2] = v;
    int ch = off >= 0x20 ? 1 : 0;
    uint32_t base = ch * 0x20;
    if (off == base && (v & 1)) {
        uint32_t src = regs[0x03][(base + 4) >> 2], dst = regs[0x03][(base + 8) >> 2];
        uint32_t cnt = regs[0x03][(base + 0xc) >> 2];
        uint32_t tw = (v >> 12) & 3;                  /* transfer width: 0=8,1=16,2=32 bit */
        uint32_t unit = tw == 2 ? 4 : tw == 1 ? 2 : 1;
        if (v & 0x200) unit *= 8;                     /* burst (8 beats) */
        uint64_t n = (uint64_t)cnt * unit;
        int sfix = (v >> 4) & 1 ? 0 : 1, dfix = (v >> 5) & 1 ? 0 : 1;  /* address direction ignored */
        (void)sfix; (void)dfix;
        if (src < RAM_SIZE && dst < RAM_SIZE && n <= RAM_SIZE - (src > dst ? src : dst))
            memmove(ram + dst, ram + src, (size_t)n);
        regs[0x03][off >> 2] = v & ~1u;
        regs[0x03][(base + 0x0c) >> 2] = 0;
        if (v & 0x4) aic_set_line(IRQ_GDMA0 + ch, 1);
    }
    if (off == 0x40) aic_set_line(IRQ_GDMA0, 0), aic_set_line(IRQ_GDMA1, 0);
}

/* ------------------------------------------------------------------ */
/* GCR (system)                                                         */
/* ------------------------------------------------------------------ */
static uint32_t gcr_read(uint32_t off) {
    switch (off) {
    case 0x00: return 0x29550091;  /* PDID */
    }
    return regs[0x00][off >> 2];
}
static void gcr_write(uint32_t off, uint32_t v) {
    if (off == 0x00) return;
    if (off == 0x18) {   /* RSTCON: IP reset bits self-clear */
        if (v & 1) LOG("GCR: chip reset requested (RSTCON=%08x)\n", v);
        regs[0x00][off >> 2] = 0;
        return;
    }
    regs[0x00][off >> 2] = v;
}

/* ------------------------------------------------------------------ */
/* Bus                                                                  */
/* ------------------------------------------------------------------ */
uint8_t *bus_host_page(uint32_t pa) {
    if (pa < 0x10000000u) return ram + (pa & (RAM_SIZE - 1) & ~0xfffu);
    if ((pa & 0x7fffffffu) < 0x10000000u) return ram + (pa & (RAM_SIZE - 1) & ~0xfffu);
    if (pa >= SRAM_BASE && pa < SRAM_BASE + SRAM_SIZE) return sram + ((pa - SRAM_BASE) & ~0xfffu);
    return NULL;
}

static void unk_log(const char *what, uint32_t pa, uint32_t v) {
    uint32_t p = (pa - IO_BASE) >> 12, o = (pa & 0xfff) >> 2;
    if (p < IO_PAGES) {
        if (reg_seen[p][o] & (what[0] == 'R' ? 1 : 2)) return;
        reg_seen[p][o] |= what[0] == 'R' ? 1 : 2;
    }
    LOG("[io] %s %08x = %08x (pc=%08x)\n", what, pa, v, cpu.cur_pc);
}

uint32_t bus_read(uint32_t pa, int size) {
    if (pa >= IO_BASE && pa < IO_BASE + (IO_PAGES << 12)) {
        uint32_t page = (pa - IO_BASE) >> 12, off = pa & 0xffc;
        uint32_t v;
        switch (page) {
        case 0x00: v = gcr_read(off); break;
        case 0x06: v = lcd_read(off); break;
        case 0x03: v = regs[0x03][off >> 2]; break;
        case 0x09: v = fmi_read(off); break;
        case 0x0a: v = apu_read(off); break;
        case 0x80: v = uart_read(off); break;
        case 0x81: v = tmr_read(off); break;
        case 0x83: v = aic_read(off); break;
        case 0x84: v = gpio_read(off); break;
        case 0x85: v = adc_read(off); break;
        default:
            v = regs[page][off >> 2];
            if (log_level > 0) unk_log("R", pa, v);
            break;
        }
        if (size == 1) return (v >> ((pa & 3) * 8)) & 0xff;
        if (size == 2) return (v >> ((pa & 2) * 8)) & 0xffff;
        return v;
    }
    if (log_level > 0) LOG("[bus] read unmapped %08x size %d pc=%08x\n", pa, size, cpu.cur_pc);
    return 0;
}

void bus_write(uint32_t pa, uint32_t v, int size) {
    if (pa >= IO_BASE && pa < IO_BASE + (IO_PAGES << 12)) {
        uint32_t page = (pa - IO_BASE) >> 12, off = pa & 0xffc;
        if (size != 4) {
            /* merge sub-word writes into the register */
            uint32_t sh = (pa & 3) * 8, mask = size == 1 ? 0xffu : 0xffffu;
            uint32_t cur = bus_read(pa & ~3u, 4);
            v = (cur & ~(mask << sh)) | ((v & mask) << sh);
        }
        switch (page) {
        case 0x00: gcr_write(off, v); return;
        case 0x06: lcd_write(off, v); return;
        case 0x03: gdma_write(off, v); return;
        case 0x0c: if (off == 0x18) v &= ~0x10000u; regs[0x0c][off >> 2] = v; return;  /* USBD: reset bit self-clears */
        case 0x09: fmi_write(off, v); return;
        case 0x0a: apu_write(off, v); return;
        case 0x80: uart_write(off, v); return;
        case 0x81: tmr_write(off, v); return;
        case 0x83: aic_write(off, v); return;
        case 0x84: gpio_write(off, v); return;
        case 0x85: adc_write(off, v); return;
        default:
            if (log_level > 0) unk_log("W", pa, v);
            regs[page][off >> 2] = v;
            return;
        }
    }
    if (log_level > 0) LOG("[bus] write unmapped %08x = %08x size %d pc=%08x\n", pa, v, size, cpu.cur_pc);
}

/* ------------------------------------------------------------------ */
/* Init / main event loop                                               */
/* ------------------------------------------------------------------ */
void soc_reset(void) {
    memset(regs, 0, sizeof(regs));
    aic_raw = aic_sw = aic_mask = 0;
    memset(aic_hist, 0, sizeof(aic_hist));
    for (int i = 0; i < 32; i++) aic_scr[i] = 0x47;
    memset(tcsr, 0, sizeof(tcsr)); memset(ticr, 0, sizeof(ticr)); tisr = 0;
    timer_next[0] = timer_next[1] = ~0ull;
    adc_next = vsync_next = ~0ull;
    memset(gp_omd, 0, sizeof(gp_omd)); memset(gp_dout, 0, sizeof(gp_dout)); memset(gp_puen, 0, sizeof(gp_puen));
    memset(irqsrc, 0, sizeof(irqsrc)); memset(irqen, 0, sizeof(irqen)); memset(irqlh, 0, sizeof(irqlh));
    irqlhsel = 0; tgsrc[0] = tgsrc[1] = 0; dbnce = 0; wtcr = 0;
    adc_tsc = adc_dly = adc_x = adc_y = 0; touch_down = 0;
    for (int p = 0; p < 5; p++) gp_in[p] = 0xffff;
    memset(key_matrix, 0, sizeof(key_matrix));
    for (int p = 0; p < 5; p++) last_pin[p] = gpio_pin(p);
    adc_con = 0;
    regs[0x00][0x04 >> 2] = 0x00000428;   /* PWRON */
    regs[0x00][0x0c >> 2] = (62u << 7) | 7u; /* PLLCON: 27 MHz * 64 / 9 = 192 MHz, as set up by the boot loader */
    regs[0x06][0x50 >> 2] = 0x580000;     /* LCD frame buffer */
    regs[0x06][0x00 >> 2] = 0x00010003;   /* LCD enabled, RGB565 */
    fmi_reset();
    apu_reset();
    aic_update();
    sched_update();
}

void soc_init(void) {
    if (!ram) ram = (uint8_t *)calloc(1, RAM_SIZE);
    soc_reset();
}

void soc_process_events(void) {
    uint64_t now = cpu.cycles;
    if (timer_next[0] <= now) tmr_expire(0);
    if (timer_next[1] <= now) tmr_expire(1);
    if (adc_next <= now) adc_event();
    if (vsync_next <= now) vsync_event();
    if (apu_next <= now) apu_event();
    sched_update();
}

void emu_run_cycles(uint64_t n) {
    uint64_t target = cpu.cycles + n;
    while (cpu.cycles < target) {
        uint64_t stop = target < next_event ? target : next_event;
        if (stop > cpu.cycles) arm_run(&cpu, stop);
        if (cpu.cycles >= next_event) soc_process_events();
    }
}
