/* Cartridge support: V.Reader cartridges are mask ROMs holding a FAT16 volume.
 * The firmware only mounts writable NAND cards, so the cartridge's files are
 * repacked into a GNAND-formatted image of a 64 MB small-page NAND
 * (Samsung K9F1208 style, ID EC 76: 4096 blocks x 32 pages x (512+16)). */
#include "fatfs.h"
#include "machine.h"

#define C_PAGE 528
#define C_PPB 32
#define C_NBLK 4096
#define C_START 1                                       /* driver: ECC NAND -> start block >= 1 */
#define C_GNBLK (C_NBLK - C_START)                      /* 4095 */
#define C_LB (C_GNBLK - (C_NBLK * 2 / 100 + 10))        /* nLBPerZone = 4004 */
#define C_SECTORS ((uint32_t)(C_LB - 1) * C_PPB)         /* 128096 */
#define C_OP 8
#define C_DATA 9

static void cput(uint8_t *raw, uint32_t page, const uint8_t *data) {
    uint8_t *p = raw + (size_t)page * C_PAGE;
    memcpy(p, data, 512);
    memset(p + 512, 0xff, 16);
    p[514] = 0; p[515] = 0;                             /* used-page mark */
}

/* logical: plain FAT image (sector data). returns malloc'd raw NAND image or NULL */
uint8_t *cart_build_nand(const uint8_t *logical, uint64_t len, char *err, int errlen) {
    fat_vol v;
    if (fatr_open_mem(&v, logical, len)) { vr_snprintf(err, errlen, "The cartridge image does not contain a FAT file system."); return NULL; }
    /* load the whole tree */
    struct stk { fatw_node *n; char path[512]; };
    fatw_node *root = (fatw_node *)calloc(1, sizeof(fatw_node));
    root->is_dir = 1;
    /* folders still to list; grows as needed so no folder is ever skipped */
    int cap = 64, sp = 0;
    struct stk *st = (struct stk *)malloc(sizeof(struct stk) * cap);
    st[sp].n = root; st[sp].path[0] = 0; sp++;
    while (sp) {
        struct stk cur = st[--sp];
        fat_dirent *e; int n = fatr_list(&v, cur.path, &e);
        if (n < 0) continue;
        fatw_node **tail = &cur.n->child;
        for (int i = 0; i < n; i++) {
            fatw_node *c = (fatw_node *)calloc(1, sizeof(fatw_node));
            vr_snprintf(c->name, sizeof c->name, "%s", e[i].name);
            char sub[512];
            vr_snprintf(sub, sizeof sub, "%s%s%s", cur.path, cur.path[0] ? "/" : "", e[i].name);
            if (e[i].is_dir) {
                c->is_dir = 1;
                if (sp == cap) { cap *= 2; st = (struct stk *)realloc(st, sizeof(struct stk) * cap); }
                st[sp].n = c; vr_snprintf(st[sp].path, sizeof st[sp].path, "%s", sub); sp++;
            }
            else { uint32_t sz = 0; c->data = fatr_read_file(&v, sub, &sz); c->size = sz; if (!c->data) { c->data = (uint8_t *)calloc(1, 1); c->size = 0; } }
            *tail = c; tail = &c->next;
        }
        free(e);
    }
    free(st);
    fatr_close(&v);

    uint8_t *disk = (uint8_t *)malloc((size_t)C_SECTORS * 512);
    memset(disk, 0xff, (size_t)C_SECTORS * 512);
    int too_big = fatw_build(disk, C_SECTORS, 0, "CARTRIDGE", root);
    fatw_free(root);                     /* file data has been copied into disk */
    if (too_big) {
        free(disk); vr_snprintf(err, errlen, "The cartridge contents are too large to fit."); return NULL;
    }
    size_t rawsz = (size_t)C_NBLK * C_PPB * C_PAGE;
    uint8_t *raw = (uint8_t *)malloc(rawsz);
    memset(raw, 0xff, rawsz);
    uint16_t *p2lm = (uint16_t *)malloc(C_GNBLK * 4 + 1024);
    memset(p2lm, 0xff, C_GNBLK * 4 + 1024);
    p2lm[C_OP * 2] = 0xffaa;
    uint32_t lbbytes = C_PPB * 512;
    for (uint32_t lb = 0; lb < C_LB - 1; lb++) {
        const uint8_t *src = disk + (size_t)lb * lbbytes;
        int any = 0;
        for (uint32_t i = 0; i < lbbytes; i++) if (src[i] != 0xff) { any = 1; break; }
        if (!any) continue;
        uint32_t pba = C_DATA + lb;
        p2lm[pba * 2] = (uint16_t)lb; p2lm[pba * 2 + 1] = 0;
        for (int pg = 0; pg < C_PPB; pg++) cput(raw, (C_START + pba) * C_PPB + pg, src + pg * 512);
    }
    free(disk);
    /* P2LN header; the table (16380 bytes) spans pages 1-31 of block 0 and page 1 of block 1 */
    uint8_t page[512];
    memset(page, 0xff, sizeof page);
    memcpy(page, "GNAND", 6);
    memcpy(page + 8, "V1.00", 6);
    memcpy(page + 16, "20080225_1", 11);
    page[0x20] = C_OP; page[0x21] = 0;
    page[0x22] = C_OP; page[0x23] = 0;
    page[0x24] = 0; page[0x25] = 0;
    page[0x26] = 1; page[0x27] = 0;                     /* second P2LN block = 1 */
    page[0x28] = C_GNBLK & 0xff; page[0x29] = C_GNBLK >> 8; page[0x2a] = 0; page[0x2b] = 0;
    cput(raw, (C_START + 0) * C_PPB, page);
    uint32_t tb = C_GNBLK * 4, tp = (tb + 511) / 512, k = 0;
    for (uint32_t i = 1; i < C_PPB && k < tp; i++, k++) cput(raw, (C_START + 0) * C_PPB + i, (uint8_t *)p2lm + k * 512);
    for (uint32_t i = 1; i < C_PPB && k < tp; i++, k++) cput(raw, (C_START + 1) * C_PPB + i, (uint8_t *)p2lm + k * 512);
    free(p2lm);
    return raw;
}
