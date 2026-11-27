/* Machine setup: high-level emulation of the boot ROM + loaders */
#include "machine.h"
#include "soc.h"
#include "arm.h"

uint8_t *load_file(const char *path, uint32_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    long long n = -1;
    if (fseeko(f, 0, SEEK_END) == 0) n = ftello(f);
    if (n < 0 || n > 0xffffffffll || fseeko(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *b = (uint8_t *)malloc((size_t)n + 1);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *size = (uint32_t)n;
    return b;
}

/* kernel log scraping state (see machine_dump_log) */
#define KLOG_LEN 16384
static uint32_t logbuf, logpos;
static int log_wrapped;

int machine_boot(const char *nand_path, const char *key_path, const char *kernel_path, char *errmsg, int errlen) {
    uint32_t ksz, keysz;
    logbuf = logpos = 0; log_wrapped = 0;   /* RAM is cleared below; find the log again */
    uint8_t *k = load_file(kernel_path, &ksz);
    if (!k) { vr_snprintf(errmsg, errlen, "Cannot load %s", kernel_path); return -1; }
    uint8_t *key = load_file(key_path, &keysz);
    if (!key) { free(k); vr_snprintf(errmsg, errlen, "Cannot load %s", key_path); return -1; }
    if (nand_open(nand_path)) { free(k); free(key); vr_snprintf(errmsg, errlen, "Cannot open %s", nand_path); return -1; }
    soc_init();
    memset(ram, 0, RAM_SIZE);
    memset(sram, 0, SRAM_SIZE);
    if (ksz > 0x00500000) ksz = 0x00500000;
    memcpy(ram, k, ksz);                  /* kernel image is linked at physical 0 */
    if (keysz > 16352 + 4) keysz = 16352 + 4;
    memcpy(sram + 0x6000, key, keysz);    /* ramfs (keys) at 0xFFE76000, as left by FATLoader */
    memset(sram + 0x6000 + 16352, 0, 4);  /* options word */
    free(k); free(key);
    arm_reset(&cpu);
    cpu.r[0] = 0;
    cpu.r[1] = 1860;                      /* MACH_TYPE_W55VA91 */
    cpu.r[2] = 0;
    cpu.next_pc = 0;
    /* find the kernel idle loop: blx r4; ldr r3,[r5]; tst r3,#4; beq <blx> */
    static const uint32_t sig[4] = {0xe12fff34, 0xe5953000, 0xe3130004, 0x0afffffb};
    cpu.idle_pc = 0;
    for (uint32_t a = 0x8000; a < 0x400000; a += 4)
        if (!memcmp(ram + a, sig, sizeof sig)) { cpu.idle_pc = 0xc0000000u + a + 4; break; }
    return 0;
}

void machine_shutdown(void) { nand_flush(); }

uint32_t machine_find_logbuf(void) {
    static const char pat[] = "<5>Linux version";
    for (uint32_t a = 0; a + 32 < RAM_SIZE; a += 4) {
        if (ram[a] == '<' && !memcmp(ram + a, pat, sizeof pat - 1)) return a;
    }
    return 0;
}

/* Prints new lines from the kernel's log_buf. The buffer is a ring; without the
 * kernel's log_end index we can't follow it once it wraps, so say so once. */
void machine_dump_log(void) {
    if (log_wrapped) return;
    if (!logbuf) { logbuf = machine_find_logbuf(); logpos = logbuf; if (!logbuf) return; }
    char line[256]; int n = 0;
    while (logpos < logbuf + KLOG_LEN && ram[logpos]) {
        char c = (char)ram[logpos++];
        if (c == '\n') { line[n] = 0; LOG("[kernel] %s\n", line); n = 0; continue; }
        line[n++] = c;
        if (n == 250) { line[n] = 0; LOG("[kernel] %s\n", line); n = 0; }   /* split long lines, keep every char */
    }
    if (logpos >= logbuf + KLOG_LEN) {
        if (n) { line[n] = 0; LOG("[kernel] %s\n", line); n = 0; }
        log_wrapped = 1;
        LOG("[kernel] (log buffer wrapped; later kernel messages are not shown)\n");
    }
    logpos -= n;                          /* re-read an unfinished line next time */
}
