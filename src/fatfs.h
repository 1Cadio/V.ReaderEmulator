#ifndef FATFS_H
#define FATFS_H
#include "common.h"

/* ---- read-only FAT12/16/32 reader over an image file ---- */
typedef struct {
    FILE *f;
    const uint8_t *mem;         /* alternatively: in-memory image */
    uint64_t memlen;
    uint64_t base;              /* byte offset of the volume */
    uint32_t bps, spc, rsv, nfat, nroot, spf, rootclus, fat32, fat12;
    uint64_t fatoff, rootoff, dataoff;
    uint8_t *fat;
} fat_vol;

typedef struct {
    char name[256];
    int is_dir;
    uint32_t clus, size;
} fat_dirent;

int fatr_open(fat_vol *v, FILE *f, uint64_t base);
int fatr_open_mem(fat_vol *v, const uint8_t *mem, uint64_t len);
void fatr_close(fat_vol *v);
/* list directory: path like "NAND1-1/FONTS" ("" = root). returns count, fills ents (malloc'd) */
int fatr_list(fat_vol *v, const char *path, fat_dirent **ents);
uint8_t *fatr_read_file(fat_vol *v, const char *path, uint32_t *size);

/* ---- FAT16 writer into a memory image ---- */
typedef struct fatw_node {
    char name[256];
    int is_dir;
    const uint8_t *data;   /* file data */
    uint32_t size;
    struct fatw_node *child, *next;
    uint32_t clus;         /* assigned first cluster */
} fatw_node;

/* build a FAT16 volume of nsect sectors into img (must be nsect*512 bytes, prefilled 0xff);
 * hidden = LBA offset of the partition. returns 0 on success */
int fatw_build(uint8_t *img, uint32_t nsect, uint32_t hidden, const char *label, fatw_node *root);
/* free a node tree whose nodes and file data were all malloc'd */
void fatw_free(fatw_node *n);

#endif
