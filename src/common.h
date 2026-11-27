/* Common definitions for the V.Reader emulator.
 * The core only depends on a tiny subset of the C runtime so that the
 * Windows build can link directly against msvcrt.dll without an SDK. */
#ifndef COMMON_H
#define COMMON_H

#ifdef _WIN32
typedef unsigned char uint8_t;
typedef signed char int8_t;
typedef unsigned short uint16_t;
typedef short int16_t;
typedef unsigned int uint32_t;
typedef int int32_t;
typedef unsigned long long uint64_t;
typedef long long int64_t;
typedef unsigned long long size_t;
typedef long long intptr_t;
typedef unsigned long long uintptr_t;
typedef __builtin_va_list va_list;
#define va_start __builtin_va_start
#define va_end __builtin_va_end
#define va_arg __builtin_va_arg
#define NULL ((void*)0)
typedef struct wfile FILE;
void *malloc(size_t);
void *calloc(size_t, size_t);
void *realloc(void *, size_t);
void free(void *);
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);
char *strcpy(char *, const char *);
char *strcat(char *, const char *);
char *strchr(const char *, int);
char *strrchr(const char *, int);
int _stricmp(const char *, const char *);
#define strcasecmp _stricmp
int _vsnprintf(char *, size_t, const char *, va_list);
int sprintf(char *, const char *, ...);
FILE *w_fopen(const char *, const char *);
#define fopen w_fopen
int w_fclose(FILE *);
#define fclose w_fclose
size_t w_fread(void *, size_t, size_t, FILE *);
#define fread w_fread
size_t w_fwrite(const void *, size_t, size_t, FILE *);
#define fwrite w_fwrite

int w_fseek(FILE *, long long, int);
long long w_ftell(FILE *);
int w_fflush(FILE *);
#define fflush w_fflush
long atol(const char *);
int atoi(const char *);
void exit(int);
int toupper(int);
int tolower(int);
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define fseeko w_fseek
#define ftello w_ftell
#else
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <ctype.h>
#endif

#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define INLINE static inline __attribute__((always_inline))
#define NOINLINE __attribute__((noinline))

/* setjmp/longjmp without the C runtime (hand-written for x86-64, see jmp.c) */
typedef void *jmp_buf[32];
int vr_setjmp(jmp_buf b) __attribute__((returns_twice));
void vr_longjmp(jmp_buf b) __attribute__((noreturn));
#define SETJMP(b)  vr_setjmp(b)
#define LONGJMP(b) vr_longjmp(b)

/* ---- Platform layer (implemented in plat_*.c) ---- */
void plat_log(const char *s);           /* debug log line */
uint64_t plat_time_us(void);            /* monotonic microseconds */
void plat_sleep_us(uint32_t us);
void plat_fatal(const char *msg);
/* list a directory: cb(name, is_dir, ctx) per entry; returns -1 if it can't be opened */
int plat_listdir(const char *path, void (*cb)(const char *name, int is_dir, void *ctx), void *ctx);

/* ---- Logging ---- */
void vr_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
void vr_snprintf(char *buf, size_t n, const char *fmt, ...);
void logf_(const char *fmt, ...);
extern int log_level;
#define LOG(...) logf_(__VA_ARGS__)
#define DBG(...) do { if (log_level > 1) logf_(__VA_ARGS__); } while (0)

/* ---- System bus (soc.c) ---- */
#define RAM_SIZE   (32u * 1024 * 1024)
#define SRAM_BASE  0xFFE70000u
#define SRAM_SIZE  0x10000u
extern uint8_t *ram;
extern uint8_t sram[SRAM_SIZE];

uint8_t *bus_host_page(uint32_t pa);   /* host pointer for a 4KB RAM page, or NULL for I/O */
uint32_t bus_read(uint32_t pa, int size);
void bus_write(uint32_t pa, uint32_t val, int size);

/* emulated time */
#define CPU_HZ 162000000ull          /* nominal instruction rate */
uint64_t emu_cycles(void);
void sched_update(void);              /* recompute next event deadline */
extern uint64_t next_event;

#endif
