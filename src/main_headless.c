/* Headless test harness (Linux host) */
#include "machine.h"
#include "soc.h"
#include "arm.h"
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void plat_log(const char *s) { fputs(s, stdout); fflush(stdout); }
uint64_t plat_time_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000ull + t.tv_nsec / 1000; }
void plat_sleep_us(uint32_t us) { usleep(us); }
void plat_fatal(const char *m) { fprintf(stderr, "FATAL: %s\n", m); exit(1); }

static void dump_screen(const char *path) {
    FILE *f = fopen(path, "wb");
    fprintf(f, "P6\n%d %d\n255\n", LCD_W, LCD_H);
    uint32_t fb = lcd_fb_addr();
    for (int y = 0; y < LCD_H; y++) for (int x = 0; x < LCD_W; x++) {
        uint16_t p = *(uint16_t *)(ram + fb + (y * LCD_STRIDE + x) * 2);
        uint8_t rgb[3] = {(uint8_t)((p >> 11) << 3), (uint8_t)(((p >> 5) & 63) << 2), (uint8_t)((p & 31) << 3)};
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static void uart_out(int c) { putchar(c); }

int main(int argc, char **argv) {
    const char *sd = argc > 1 ? argv[1] : "vreader_sd.bin";
    double secs = argc > 2 ? atof(argv[2]) : 10;
    char err[512];
    struct stat st;
    if (stat("nand.bin", &st)) {
        uint64_t t0 = plat_time_us();
        struct stat sst;
        int isdir = stat(sd, &sst) == 0 && S_ISDIR(sst.st_mode);
        if ((isdir ? install_from_dir : install_from_sd)(sd, "nand.bin", "key.bin", "kernel.bin", err, sizeof err)) { printf("install failed: %s\n", err); return 1; }
        printf("install took %.2fs\n", (plat_time_us() - t0) / 1e6);
    }
    if (machine_boot("nand.bin", "key.bin", "kernel.bin", err, sizeof err)) { printf("boot failed: %s\n", err); return 1; }
    uart_tx_hook = uart_out;
    if (getenv("CART")) { if (cart_insert(getenv("CART"), err, sizeof err)) { printf("cart: %s\n", err); return 1; } }
    { extern int exc_trace; char *e = getenv("EXC"); exc_trace = e ? atoi(e) : 0; extern int sys_trace; e = getenv("SYS"); sys_trace = e ? atoi(e) : 0; }
    uint64_t t0 = plat_time_us();
    uint64_t total = (uint64_t)(secs * CPU_HZ);
    uint64_t step = CPU_HZ / 10;
    int shot = 0;
    if (getenv("PROF")) {
        double from = atof(getenv("PROF"));
        emu_run_cycles((uint64_t)(from * CPU_HZ));
        static uint32_t pcs[200000]; int n = 0;
        while (n < 200000 && cpu.cycles < total) { emu_run_cycles(CPU_HZ / 10000); pcs[n++] = cpu.cur_pc | (cpu.user ? 1 : 0); }
        FILE *f = fopen("prof.txt", "w"); for (int i = 0; i < n; i++) fprintf(f, "%08x\n", pcs[i]); fclose(f);
        { FILE*g=fopen("ram.bin","wb"); fwrite(ram,1,RAM_SIZE,g); fclose(g); }
        return 0;
    }
    /* KEYS="t:code,..." (seconds : hex V.Reader key code) or "t:Tx/y" (touch at x,y) */
    static double kt[64]; static int kc[64], tx[64], ty[64]; int nk = 0, ki = 0;
    if (getenv("KEYS")) {
        char *p = getenv("KEYS");
        while (*p && nk < 64) {
            kt[nk] = atof(p); p = strchr(p, ':') + 1;
            if (*p == 'T') { p++; tx[nk] = (int)strtol(p, &p, 10); p++; ty[nk] = (int)strtol(p, &p, 10); kc[nk] = -1; }
            else kc[nk] = (int)strtol(p, &p, 16);
            nk++;
            if (*p == ',') p++;
        }
    }
    static const uint16_t km[60] = {0x82,0x81,0x8E,0x84,0x85,0x86,0x87,0x83,0x88,0x7F,0x30,0x39,0x38,0x37,0x36,0x35,0x34,0x33,0x32,0x31,0x70,0x6F,0x69,0x75,0x79,0x74,0x72,0x65,0x77,0x71,0x08,0x6C,0x6B,0x6A,0x68,0x67,0x66,0x64,0x73,0x61,0x0D,0xBE,0x6D,0x6E,0x62,0x76,0x63,0x78,0x7A,0x14,0x89,0x8D,0x27,0x25,0x80,0x20,0x91,0x8C,0x8B,0x90};
    step = CPU_HZ / 20;
    for (uint64_t done = 0; done < total; done += step) {
        double t = (double)cpu.cycles / CPU_HZ;
        while (ki < nk && t >= kt[ki]) {
            if (kc[ki] < 0) { touch_set(1, tx[ki], ty[ki]); emu_run_cycles(CPU_HZ / 5); touch_set(0, tx[ki], ty[ki]); printf("[touch] %.1f %d,%d\n", t, tx[ki], ty[ki]); }
            else {
                int idx = -1; for (int j = 0; j < 60; j++) if (km[j] == kc[ki]) idx = j;
                if (idx >= 0) { keypad_set(idx / 10, idx % 10, 1); emu_run_cycles(CPU_HZ / 6); keypad_set(idx / 10, idx % 10, 0); printf("[key] %.1f %02x\n", t, kc[ki]); }
            }
            ki++;
            char pth[64]; sprintf(pth, "key%02d.ppm", ki); emu_run_cycles(CPU_HZ); dump_screen(pth);
        }
        emu_run_cycles(step);
        if (getenv("PCS") && cpu.cycles > (uint64_t)(atof(getenv("PCS")) * CPU_HZ)) printf("[pc] %08x mode=%x ttb=%x halted=%d irqmask=%d\n", cpu.cur_pc, arm_get_cpsr(&cpu)&0x1f, cpu.ttb, cpu.halted, (arm_get_cpsr(&cpu)>>7)&1);
        if ((done / step) % 20 == 19) { char p[64]; sprintf(p, "screen%02d.ppm", shot++); dump_screen(p); }
    }
    if (getenv("RESET")) {
        dump_screen("before_reset.ppm");
        nand_flush();
        if (machine_boot("nand.bin", "key.bin", "kernel.bin", err, sizeof err)) { printf("reboot failed: %s\n", err); return 1; }
        printf("== reset ==\n");
        for (int i = 0; i < 60 * 20; i++) { emu_run_cycles(CPU_HZ / 20); if (i % 20 == 0 && i > 400) printf("[rpc] %08x mode=%x\n", cpu.cur_pc, arm_get_cpsr(&cpu) & 0x1f); }
        dump_screen("after_reset.ppm");
    }
    double el = (plat_time_us() - t0) / 1e6;
    printf("\nemulated %.1fs in %.1fs (%.1f MIPS) pc=%08x mode=%x\n", secs, el, cpu.cycles / el / 1e6, cpu.next_pc, arm_get_cpsr(&cpu) & 0x1f);
    { extern uint64_t aic_hist[32]; for (int i=0;i<32;i++) if (aic_hist[i]) printf("irq %d: %llu\n", i, (unsigned long long)aic_hist[i]); }
    dump_screen("screen.ppm");
    { FILE*f=fopen("ram.bin","wb"); fwrite(ram,1,RAM_SIZE,f); fclose(f); }
    machine_shutdown();
    return 0;
}
