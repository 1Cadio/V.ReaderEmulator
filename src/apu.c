/* W55VA91 APU: audio DAC fed by DMA from a RAM ring buffer with two
 * threshold interrupts (half / end).  Samples are pushed into a host
 * queue which the frontend drains at 44.1 kHz with linear resampling. */
#include "soc.h"
#include "arm.h"

static uint32_t apucon, parcon, volcon, apuint, rambsad, thad1, thad2, curad;
static uint32_t apuregs[64];
int audio_rate = 44100;

#define Q_SIZE 65536            /* stereo frames, power of two */
static int16_t q[Q_SIZE * 2];
static uint32_t q_wr, q_rd;     /* frame indices */
static double q_frac;           /* resampler position */
static uint32_t src_rate = 22050;
#define CHUNK 64                /* frames per emulated DMA step */

static uint32_t sample_rate(void) {
    uint32_t p = bus_read(0xFFF0000C, 4);           /* PLLCON */
    uint32_t div = bus_read(0xFFF00014, 4) & 0x3ff; /* CLKSEL.ADOCKDIV */
    uint64_t pll = 27000000ull * (((p >> 7) & 0x1ff) + 2) / ((p & 0x1f) + 2);
    pll >>= (((p >> 5) & 3) + 1) >> 1;
    uint64_t r = pll / 256 / (div + 1);
    if (r < 4000) r = 4000;
    if (r > 96000) r = 96000;
    /* the hardware divider is coarse; snap to the standard rate the driver asked for */
    static const uint32_t std[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000};
    uint32_t best = (uint32_t)r; uint64_t bd = ~0ull;
    for (unsigned i = 0; i < sizeof std / sizeof std[0]; i++) {
        uint64_t d = r > std[i] ? r - std[i] : std[i] - r;
        if (d * 20 <= std[i] && d < bd) { bd = d; best = std[i]; }
    }
    return best;
}

static void irq_update(void) {
    int lvl = ((apuint & 1) && (apuint & (1u << 16))) || ((apuint & 2) && (apuint & (1u << 17)));
    aic_set_line(IRQ_APU, lvl);
}

static void schedule(void) {
    if (apucon & 1) {
        src_rate = sample_rate();
        sched_set(&apu_next, cpu.cycles + CPU_HZ * CHUNK / src_rate);
    } else sched_set(&apu_next, ~0ull);
}

void apu_reset(void) {
    apucon = parcon = volcon = apuint = rambsad = thad1 = thad2 = curad = 0;
    memset(apuregs, 0, sizeof(apuregs));
    q_wr = q_rd = 0; q_frac = 0;
    apu_next = ~0ull;
}

uint32_t apu_read(uint32_t off) {
    switch (off) {
    case 0x00: return apucon;
    case 0x04: return parcon;
    case 0x08: return volcon;
    case 0x0c: return apuint;
    case 0x10: return rambsad;
    case 0x14: return thad1;
    case 0x18: return thad2;
    case 0x1c: return curad;
    }
    return apuregs[(off >> 2) & 63];
}

void apu_write(uint32_t off, uint32_t v) {
    switch (off) {
    case 0x00: {
        uint32_t was = apucon & 1;
        apucon = v & ~(1u << 16);
        if ((apucon & 1) && !was) curad = rambsad;
        schedule();
        return;
    }
    case 0x04: parcon = v; return;
    case 0x08: volcon = v; return;
    case 0x0c: apuint = v; irq_update(); return;
    case 0x10: rambsad = v; curad = v; return;
    case 0x14: thad1 = v; return;
    case 0x18: thad2 = v; return;
    case 0x1c: curad = v; return;
    }
    apuregs[(off >> 2) & 63] = v;
}

static int16_t vol_apply(int32_t s, uint32_t vol) {
    /* 0 = mute, 31 = full scale; roughly 1.5 dB steps */
    static const uint16_t tab[32] = {0, 260, 310, 368, 437, 520, 618, 734, 873, 1037, 1233, 1465, 1742, 2070, 2460,
                                     2924, 3475, 4130, 4909, 5834, 6934, 8241, 9795, 11641, 13836, 16444, 19544,
                                     23229, 27608, 32813, 39000, 46350};
    int32_t r = (int32_t)((s * (int32_t)tab[vol & 31]) >> 15);
    if (r > 32767) r = 32767;
    if (r < -32768) r = -32768;
    return (int16_t)r;
}

void apu_event(void) {
    if (!(apucon & 1) || thad2 <= rambsad) { schedule(); return; }
    int mono = parcon & 1;
    uint32_t fbytes = mono ? 2 : 4;
    uint32_t lv = (volcon >> 8) & 31, rv = volcon & 31;
    int pd = (volcon & 0x03ff0000u) == 0x03ff0000u;   /* DAC fully powered down */
    for (int i = 0; i < CHUNK; i++) {
        int16_t l = 0, r = 0;
        uint8_t *h = bus_host_page(curad);
        if (h) {
            uint8_t *p = h + (curad & 0xfff);
            l = *(int16_t *)p;
            r = mono ? l : *(int16_t *)(p + 2);
        }
        if (pd) l = r = 0;
        uint32_t old = curad;
        curad += fbytes;
        if (old < thad1 && curad >= thad1) apuint |= 1;
        if (curad >= thad2) { apuint |= 2; curad = rambsad; }
        if (q_wr - q_rd < Q_SIZE) {
            q[(q_wr & (Q_SIZE - 1)) * 2] = vol_apply(l, lv);
            q[(q_wr & (Q_SIZE - 1)) * 2 + 1] = vol_apply(r, rv);
            q_wr++;
        }
    }
    irq_update();
    schedule();
}

/* frontend: produce `frames` stereo frames at audio_rate */
int audio_pull(int16_t *out, int frames) {
    double step = (double)src_rate / audio_rate;
    for (int i = 0; i < frames; i++) {
        uint32_t avail = q_wr - q_rd;
        if (avail < 2) { out[i * 2] = out[i * 2 + 1] = 0; continue; }
        int16_t *a = &q[(q_rd & (Q_SIZE - 1)) * 2], *b = &q[((q_rd + 1) & (Q_SIZE - 1)) * 2];
        out[i * 2] = (int16_t)(a[0] + (b[0] - a[0]) * q_frac);
        out[i * 2 + 1] = (int16_t)(a[1] + (b[1] - a[1]) * q_frac);
        q_frac += step;
        while (q_frac >= 1.0) { q_frac -= 1.0; q_rd++; }
    }
    /* keep latency bounded */
    uint32_t maxq = src_rate / 4;
    if (q_wr - q_rd > maxq) q_rd = q_wr - maxq / 2;
    return frames;
}
