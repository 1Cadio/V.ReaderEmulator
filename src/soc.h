#ifndef SOC_H
#define SOC_H
#include "common.h"

/* IRQ numbers */
enum {
    IRQ_WDT = 1, IRQ_IRQ0 = 2, IRQ_IRQ1 = 3, IRQ_IRQ2 = 4, IRQ_IRQ3 = 5, IRQ_USBH = 6,
    IRQ_APU = 7, IRQ_VPOST = 8, IRQ_ADC = 9, IRQ_UART0 = 10, IRQ_TIMER0 = 11,
    IRQ_USBD = 18, IRQ_GDMA0 = 20, IRQ_GDMA1 = 21, IRQ_FMI = 22, IRQ_JPEG = 23, IRQ_RTC = 26
};

void soc_init(void);
void soc_reset(void);
void aic_set_line(int irq, int level);
void soc_process_events(void);
void emu_run_cycles(uint64_t n);

/* frontend interface */
#define LCD_W 480
#define LCD_H 272
#define LCD_STRIDE 640   /* pixels per line in memory (fb is 640x272, panel shows 480) */
uint32_t lcd_fb_addr(void);
int lcd_enabled(void);
void keypad_set(int drive, int sense, int pressed);
void gpio_set_input(int port, int bit, int level);
void touch_set(int down, int x, int y);
extern int battery_level;   /* raw ADC value for AIN7 */

/* audio (apu.c) */
void apu_reset(void);
uint32_t apu_read(uint32_t off);
void apu_write(uint32_t off, uint32_t v);
void apu_event(void);
extern uint64_t apu_next;
int audio_pull(int16_t *out, int frames);  /* frontend pulls stereo frames */
extern int audio_rate;

/* NAND / FMI (fmi.c) */
void fmi_reset(void);
uint32_t fmi_read(uint32_t off);
void fmi_write(uint32_t off, uint32_t v);
int nand_open(const char *path);
void nand_flush(void);
int sd_open(const char *path);
int cart_insert(const char *path, char *err, int errlen);
void cart_eject(void);
int cart_inserted(void);

/* event scheduling */
void sched_set(uint64_t *slot, uint64_t when);

/* UART output hook */
extern void (*uart_tx_hook)(int ch);

#endif
