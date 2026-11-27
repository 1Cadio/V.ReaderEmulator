#ifndef MACHINE_H
#define MACHINE_H
#include "common.h"
int install_from_sd(const char *sd_path, const char *nand_path, const char *key_path, const char *kernel_path, char *errmsg, int errlen);
int install_from_dir(const char *dir, const char *nand_path, const char *key_path, const char *kernel_path, char *errmsg, int errlen);
uint8_t *sd_read_file(const char *sd_path, const char *file, uint32_t *size);
/* load files from data dir and reset the machine. returns 0 or -1 with message */
int machine_boot(const char *nand_path, const char *key_path, const char *kernel_path, char *errmsg, int errlen);
void machine_shutdown(void);
uint32_t machine_find_logbuf(void);
void machine_dump_log(void);
uint8_t *load_file(const char *path, uint32_t *size);
#endif
