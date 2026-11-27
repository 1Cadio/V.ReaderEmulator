/* W55VA91 FMI: NAND flash controller + emulated 128MB SLC NAND (Samsung K9F1G08 style).
 * Physical page layout used by the controller: 4 x (512 data + 16 spare) = 2112 bytes. */
#include "soc.h"
#include "arm.h"

#define NAND_PAGE_RAW 2112
#define NAND_PPB      64
#define NAND_BLOCKS   1024
#define NAND_PAGES    (NAND_PPB * NAND_BLOCKS)
#define NAND_SIZE     ((size_t)NAND_PAGES * NAND_PAGE_RAW)

uint8_t *nand_data;            /* raw contents */
static uint8_t nand_dirty[NAND_BLOCKS];
static FILE *nand_file;
static int nand_any_dirty;

/* Two chips share the bus: chip 0 = on-board NAND (GPE15 high),
 * chip 1 = cartridge, a Macronix XtraROM mask ROM with 512+16 byte pages (GPE15 low). */
typedef struct {
    const uint8_t *id;
    int page_raw;          /* bytes per raw page incl. spare */
    int small;             /* 512-byte page protocol */
    uint32_t npages;
    uint8_t *data;
    int readonly;
} nand_chip;

static const uint8_t nand_id[5] = {0xEC, 0xF1, 0x00, 0x95, 0x40};
static const uint8_t cart_id[5] = {0xEC, 0x76, 0x5A, 0x3F, 0x00};
uint8_t *cart_build_nand(const uint8_t *logical, uint64_t len, char *err, int errlen);
static nand_chip chips[2];
static int cart_present;
#define CART_PAGES (4096u * 32u)
#define CART_RAW 528

/* chip state */
static nand_chip *cur;
static uint32_t cmd, addr_cycles[8], naddr, col, row;
static int reading_id, reading_status;
static uint8_t pagebuf[NAND_PAGE_RAW];
static int status_fail;

/* controller registers */
static uint32_t fmicr, fmiier, fmiisr, smcsr, smtcr, smier, smisr, smra[64];
static uint32_t dmaccsr, dmacsar2, dmacbcr, dmacier, dmacisr;
static uint32_t sdcr, sdier, sdisr, sdarg, sdblen;
static uint32_t fmiregs[1024];

static int chip_selected(void) {
    /* NAND0 (on board) is selected by GPE15 high; the cartridge by GPE15 low */
    uint32_t omd = bus_read(0xFFF84040, 4), dout = bus_read(0xFFF84048, 4);
    int sel = (!(omd & 0x8000) || (dout & 0x8000)) ? 0 : 1;
    if (sel == 1 && !cart_present) return 0;
    cur = &chips[sel];
    return 1;
}

void cart_eject(void) {
    if (!cart_present) return;
    cart_present = 0;
    gpio_set_input(2, 6, 1);          /* card detect: high = no card */
}

/* load a cartridge dump: raw 528-byte pages (as dumped from the ROM) or a plain FAT image */
int cart_insert(const char *path, char *err, int errlen) {
    FILE *f = fopen(path, "rb");
    if (!f) { vr_snprintf(err, errlen, "Cannot open %s", path); return -1; }
    fseeko(f, 0, SEEK_END);
    long long sz = ftello(f);
    fseeko(f, 0, SEEK_SET);
    if (sz <= 4096 || sz > 512ll * 1024 * 1024) { fclose(f); vr_snprintf(err, errlen, "Unrecognized cartridge image (%lld bytes).", sz); return -1; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(buf); vr_snprintf(err, errlen, "Read error on %s", path); return -1; }
    fclose(f);
    uint64_t len = (uint64_t)sz;
    /* raw dump with 16 spare bytes after every 512-byte page? (boot sector at 0, next sector at 528) */
    if (sz % 528 == 0 && buf[510] == 0x55 && buf[511] == 0xaa) {
        int raw = (sz % 512 != 0);
        if (!raw) { /* both multiples: check whether the spare at 512..527 looks like spare and FAT starts at 528 */
            uint8_t fb = buf[528];
            raw = (buf[512] == 0xff && buf[513] == 0xff && (fb == 0xf8 || fb == 0xf0) && buf[527] == 0xff);
        }
        if (raw) {
            uint64_t n = len / 528;
            for (uint64_t p = 0; p < n; p++) memmove(buf + p * 512, buf + p * 528, 512);
            len = n * 512;
        }
    }
    uint8_t *nand = cart_build_nand(buf, len, err, errlen);
    free(buf);
    if (!nand) return -1;
    cart_eject();
    free(chips[1].data);
    chips[1].data = nand;
    chips[1].id = cart_id; chips[1].page_raw = CART_RAW; chips[1].small = 1;
    chips[1].npages = CART_PAGES; chips[1].readonly = 0;
    cart_present = 1;
    gpio_set_input(2, 6, 0);          /* card detect low = inserted */
    return 0;
}
int cart_inserted(void) { return cart_present; }

static void mark_dirty(uint32_t page) {
    nand_dirty[page / NAND_PPB] = 1;
    nand_any_dirty = 1;
}

void nand_flush(void) {
    if (!nand_file || !nand_any_dirty) return;
    for (int b = 0; b < NAND_BLOCKS; b++) {
        if (!nand_dirty[b]) continue;
        size_t bs = (size_t)NAND_PPB * NAND_PAGE_RAW;
        fseeko(nand_file, (long long)b * bs, SEEK_SET);
        fwrite(nand_data + (size_t)b * bs, 1, bs, nand_file);
        nand_dirty[b] = 0;
    }
    fflush(nand_file);
    nand_any_dirty = 0;
}

int nand_open(const char *path) {
    if (!nand_data) nand_data = (uint8_t *)malloc(NAND_SIZE);
    chips[0].id = nand_id; chips[0].page_raw = NAND_PAGE_RAW; chips[0].small = 0;
    chips[0].npages = NAND_PAGES; chips[0].data = nand_data; chips[0].readonly = 0;
    cur = &chips[0];
    if (nand_file) { fclose(nand_file); nand_file = NULL; }
    nand_file = fopen(path, "r+b");
    if (!nand_file) return -1;
    size_t n = fread(nand_data, 1, NAND_SIZE, nand_file);
    if (n != NAND_SIZE) { LOG("nand: short read (%u)\n", (unsigned)n); memset(nand_data + n, 0xff, NAND_SIZE - n); }
    return 0;
}

static void irq_update(void) {
    int lvl = 0;
    if ((smisr & 1) && (smier & 1)) lvl = 1;
    if ((smisr & 0x400) && (smier & 0x400)) lvl = 1;
    if ((sdisr & 1) && (sdier & 1)) lvl = 1;
    aic_set_line(IRQ_FMI, lvl);
}

static void op_done(void) {
    smisr |= 0x400;   /* R/B rising edge */
    irq_update();
}

static void load_page(void) {
    if (row < cur->npages) memcpy(pagebuf, cur->data + (size_t)row * cur->page_raw, cur->page_raw);
    else memset(pagebuf, 0xff, sizeof pagebuf);
}

static void nand_command(uint32_t c) {
    reading_id = reading_status = 0;
    if (c == 0x00 || c == 0x01 || c == 0x50 || c == 0x80 || c == 0x60 || c == 0x90 || c == 0xff)
        memset(addr_cycles, 0, sizeof addr_cycles);
    switch (c) {
    case 0xff: cmd = 0; naddr = 0; op_done(); break;
    case 0x90: cmd = 0x90; naddr = 0; break;
    case 0x70: reading_status = 1; break;
    case 0x00: case 0x01: case 0x50: cmd = c; naddr = 0; break;
    case 0x30: { /* read confirm (large page) */
        row = addr_cycles[2] | (addr_cycles[3] << 8) | (addr_cycles[4] << 16);
        col = addr_cycles[0] | (addr_cycles[1] << 8);
        load_page();
        cmd = 0x30;
        op_done();
        break;
    }
    case 0x80: cmd = 0x80; naddr = 0; memset(pagebuf, 0xff, NAND_PAGE_RAW); break;
    case 0x10: { /* program */
        status_fail = 0;
        if (row < cur->npages && !cur->readonly) {
            uint8_t *p = cur->data + (size_t)row * cur->page_raw;
            for (int i = 0; i < cur->page_raw; i++) p[i] &= pagebuf[i];
            if (cur == &chips[0]) mark_dirty(row);
        } else status_fail = 1;
        cmd = 0;
        op_done();
        break;
    }
    case 0x60: cmd = 0x60; naddr = 0; break;
    case 0xd0: { /* erase */
        uint32_t r = addr_cycles[0] | (addr_cycles[1] << 8) | (addr_cycles[2] << 16);
        uint32_t ppb = cur->small ? 32 : NAND_PPB;
        uint32_t blk = r / ppb;
        status_fail = 0;
        if (blk * ppb < cur->npages && !cur->readonly) {
            memset(cur->data + (size_t)blk * ppb * cur->page_raw, 0xff, (size_t)ppb * cur->page_raw);
            if (cur == &chips[0]) mark_dirty(blk * ppb);
        } else status_fail = 1;
        cmd = 0;
        op_done();
        break;
    }
    default:
        LOG("nand: unknown command %02x\n", c);
        break;
    }
}

static void nand_address(uint32_t v) {
    if (naddr < 8) addr_cycles[naddr++] = v & 0xff;
    if (cmd == 0x90) col = 0;
    if (!(v & 0x80000000u)) return;
    if (cur->small) {
        /* small page: 1 column cycle + row cycles; reads start without a confirm command */
        uint32_t c0 = addr_cycles[0];
        row = addr_cycles[1] | (addr_cycles[2] << 8) | (addr_cycles[3] << 16);
        if (naddr < 4) row &= 0xffff;
        col = c0 + (cmd == 0x01 ? 256 : cmd == 0x50 ? 512 : 0);
        if (cmd == 0x00 || cmd == 0x01 || cmd == 0x50) { load_page(); op_done(); }
        else if (cmd == 0x80) memset(pagebuf, 0xff, sizeof pagebuf);
        return;
    }
    if (cmd == 0x80) {
        col = addr_cycles[0] | (addr_cycles[1] << 8);
        row = addr_cycles[2] | (addr_cycles[3] << 8) | (addr_cycles[4] << 16);
    }
}

static uint32_t nand_data_read(void) {
    if (!chip_selected()) return 0xff;
    if (reading_status) return status_fail ? 0xc1 : 0xc0;
    if (cmd == 0x90) { uint32_t v = col < 5 ? cur->id[col] : 0; col++; return v; }
    if (col < (uint32_t)cur->page_raw) return pagebuf[col++];
    return 0xff;
}

static void nand_data_write(uint32_t v) {
    if (cmd == 0x80 && col < (uint32_t)cur->page_raw) pagebuf[col++] = (uint8_t)v;
}

static int page_bytes(void) {
    if (smcsr & 0x10000) return 4096;
    return (smcsr & 0x8) ? 2048 : 512;
}

/* DMA transfer between page register and memory (interleaved spare handling) */
static void dma_read(void) {
    int n = page_bytes() / 512;
    uint32_t dst = dmacsar2;
    for (int s = 0; s < n; s++) {
        uint32_t base = (uint32_t)(s * 528) + col;
        for (int i = 0; i < 512; i++) {
            uint32_t a = dst + s * 512 + i;
            uint8_t *h = bus_host_page(a);
            uint8_t b = (base + i) < (uint32_t)cur->page_raw ? pagebuf[base + i] : 0xff;
            if (h) h[a & 0xfff] = b;
        }
        for (int i = 0; i < 4; i++) {
            uint32_t o = base + 512 + i * 4;
            uint32_t w = 0xffffffff;
            if (o + 3 < (uint32_t)cur->page_raw) w = pagebuf[o] | (pagebuf[o + 1] << 8) | (pagebuf[o + 2] << 16) | ((uint32_t)pagebuf[o + 3] << 24);
            if (s * 4 + i < 64) smra[s * 4 + i] = w;
        }
    }
    smcsr &= ~0x2u;
    smisr |= 1;
    dmacbcr = 0;
    irq_update();
}

static void dma_write(void) {
    int n = page_bytes() / 512;
    uint32_t src = dmacsar2;
    for (int s = 0; s < n; s++) {
        uint32_t base = (uint32_t)(s * 528) + col;
        for (int i = 0; i < 512; i++) {
            uint32_t a = src + s * 512 + i;
            uint8_t *h = bus_host_page(a);
            if ((base + i) < (uint32_t)cur->page_raw) pagebuf[base + i] = h ? h[a & 0xfff] : 0xff;
        }
        for (int i = 0; i < 4; i++) {
            uint32_t o = base + 512 + i * 4;
            uint32_t w = smra[s * 4 + i];
            if (o + 3 < (uint32_t)cur->page_raw) { pagebuf[o] = w; pagebuf[o + 1] = w >> 8; pagebuf[o + 2] = w >> 16; pagebuf[o + 3] = w >> 24; }
        }
    }
    smcsr &= ~0x4u;
    smisr |= 1;
    dmacbcr = 0;
    irq_update();
}

void fmi_reset(void) {
    cmd = naddr = col = row = 0;
    reading_id = reading_status = status_fail = 0;
    memset(addr_cycles, 0, sizeof addr_cycles);
    fmicr = fmiier = fmiisr = smcsr = smtcr = smier = 0;
    smisr = 0x40000;   /* R/B ready */
    memset(smra, 0xff, sizeof(smra));
    dmaccsr = dmacsar2 = dmacbcr = dmacier = dmacisr = 0;
    sdcr = sdier = sdisr = 0;
    memset(fmiregs, 0, sizeof(fmiregs));
    if (chips[0].data) cur = &chips[0];
    if (cart_present) gpio_set_input(2, 6, 0);
}

uint32_t fmi_read(uint32_t off) {
    if (off >= 0x900 && off < 0x900 + 0xd8 + 4 && off >= 0x900 + 0x100 - 0x100) { /* fallthrough */ }
    switch (off) {
    case 0x400: return dmaccsr & ~0x200u;
    case 0x408: return dmacsar2;
    case 0x40c: return dmacbcr;
    case 0x410: return dmacier;
    case 0x414: return dmacisr;
    case 0x800: return fmicr;
    case 0x804: return fmiier;
    case 0x808: return fmiisr;
    case 0x820: return sdcr;
    case 0x824: return sdarg;
    case 0x828: return sdier;
    case 0x82c: return sdisr | (1u << 16) | (1u << 8) ; /* card removed (CD bit), no busy */
    case 0x838: return sdblen;
    case 0x8a0: return smcsr;
    case 0x8a4: return smtcr;
    case 0x8a8: return smier;
    case 0x8ac: return smisr | 0x40000;
    case 0x8b8: return nand_data_read();
    }
    if (off >= 0x900 && off < 0xa00) return smra[(off - 0x900) >> 2];
    return fmiregs[off >> 2];
}

void fmi_write(uint32_t off, uint32_t v) {
    switch (off) {
    case 0x400: dmaccsr = v & ~0x2u; return;   /* SW reset bit self clears */
    case 0x408: dmacsar2 = v; return;
    case 0x40c: dmacbcr = v; return;
    case 0x410: dmacier = v; return;
    case 0x414: dmacisr &= ~v; return;
    case 0x800: fmicr = v & ~1u; return;
    case 0x804: fmiier = v; return;
    case 0x808: fmiisr &= ~v; return;
    case 0x820: sdcr = v & ~0x7fu; if (v & 0x7f) { sdisr |= 1; irq_update(); } return;
    case 0x824: sdarg = v; return;
    case 0x828: sdier = v; irq_update(); return;
    case 0x82c: sdisr &= ~v; irq_update(); return;
    case 0x838: sdblen = v; return;
    case 0x8a0:
        if (v & 1) { /* SW reset of NAND engine */
            smcsr = v & ~1u & ~0x6u;
            return;
        }
        smcsr = v;
        if (v & 0x2) dma_read();
        if (v & 0x4) dma_write();
        return;
    case 0x8a4: smtcr = v; return;
    case 0x8a8: smier = v; irq_update(); return;
    case 0x8ac: smisr &= ~(v & ~0x40000u); irq_update(); return;
    case 0x8b0: if (chip_selected()) nand_command(v & 0xff); else if ((v & 0xff) == 0x70 || (v & 0xff) == 0xff) { reading_status = (v & 0xff) == 0x70; op_done(); } return;
    case 0x8b4: nand_address(v); return;
    case 0x8b8: nand_data_write(v); return;
    }
    if (off >= 0x900 && off < 0xa00) { smra[(off - 0x900) >> 2] = v; return; }
    fmiregs[off >> 2] = v;
}
