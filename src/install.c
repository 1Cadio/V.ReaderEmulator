/* First-run installer: converts the VTech firmware update SD image (vreader_sd.bin)
 * into a pre-formatted virtual NAND (GNAND FTL + two FAT16 partitions), like the
 * real update process would. */
#include "fatfs.h"
#include "machine.h"

#define PAGE_RAW 2112
#define PPB 64
#define NBLK 1024
#define START_BLOCK 1                       /* first block managed by GNAND */
#define GN_BLOCKS (NBLK - START_BLOCK)      /* nBlockPerZone after driver adjustment = 1023 */
#define GN_LB (GN_BLOCKS - (GN_BLOCKS * 2 / 100 + 10))   /* nLBPerZone = 993 */
#define DISK_SECTORS ((uint32_t)(GN_LB - 1) * PPB * 4)    /* 253952 */
#define LB_BYTES (PPB * 2048)
#define OP_BLOCK 8
#define DATA_BASE 9                          /* relative pba of logical block 0 */

static void put_page(uint8_t *nand, uint32_t page, const uint8_t *data, int used) {
    uint8_t *p = nand + (size_t)page * PAGE_RAW;
    for (int s = 0; s < 4; s++) {
        memcpy(p + s * 528, data + s * 512, 512);
        uint8_t *sp = p + s * 528 + 512;
        memset(sp, 0xff, 16);
        if (used) { sp[2] = 0; sp[3] = 0; }
    }
}

static fatw_node *load_tree(fat_vol *v, const char *path, const char *name, int *err) {
    fatw_node *n = (fatw_node *)calloc(1, sizeof(fatw_node));
    vr_snprintf(n->name, sizeof n->name, "%s", name);
    n->is_dir = 1;
    fat_dirent *ents;
    int cnt = fatr_list(v, path, &ents);
    if (cnt < 0) { *err = 1; return n; }
    fatw_node **tail = &n->child;
    for (int i = 0; i < cnt; i++) {
        char sub[512];
        vr_snprintf(sub, sizeof sub, "%s/%s", path, ents[i].name);
        fatw_node *c;
        if (ents[i].is_dir) c = load_tree(v, sub, ents[i].name, err);
        else {
            c = (fatw_node *)calloc(1, sizeof(fatw_node));
            vr_snprintf(c->name, sizeof c->name, "%s", ents[i].name);
            uint32_t sz = 0;
            c->data = fatr_read_file(v, sub, &sz);
            c->size = sz;
            if (!c->data) { LOG("install: cannot read %s\n", sub); *err = 1; }
            else LOG("  %-32s %9u bytes\n", sub, sz);
        }
        *tail = c; tail = &c->next;
    }
    free(ents);
    return n;
}

static void mbr_entry(uint8_t *e, uint8_t type, uint32_t start, uint32_t size) {
    e[0] = 0x00;
    e[1] = 0xfe; e[2] = 0xff; e[3] = 0xff;
    e[4] = type;
    e[5] = 0xfe; e[6] = 0xff; e[7] = 0xff;
    e[8] = start; e[9] = start >> 8; e[10] = start >> 16; e[11] = start >> 24;
    e[12] = size; e[13] = size >> 8; e[14] = size >> 16; e[15] = size >> 24;
}

static int install_build(fatw_node *t1, fatw_node *t2, uint8_t *key, uint32_t keysz, const char *nand_path, const char *key_path, const char *kernel_path, char *errmsg, int errlen) {
    if (!key || keysz < 16352) { vr_snprintf(errmsg, errlen, "The firmware is missing Loader/UniqueKey.bin"); return -1; }
    {   /* pre-seed touchscreen calibration (identity) so first boot does not stop in ts_calibrate */
        static const char cal[] = "65536 0 0 0 65536 0 65536";
        fatw_node *c = (fatw_node *)calloc(1, sizeof(fatw_node));
        strcpy(c->name, "touch_cali_data");
        c->data = (const uint8_t *)cal; c->size = sizeof cal;
        c->next = t2->child; t2->child = c;
    }

    /* ---- logical disk ---- */
    uint8_t *disk = (uint8_t *)malloc((size_t)DISK_SECTORS * 512);
    memset(disk, 0xff, (size_t)DISK_SECTORS * 512);
    uint32_t p1s = 64, p1n = 131072;                 /* NAND1-1: 64 MB */
    uint32_t es = p1s + p1n, en = DISK_SECTORS - es;  /* extended */
    uint32_t p5s = es + 64, p5n = DISK_SECTORS - p5s; /* NAND1-2 (sda5) */
    memset(disk, 0, 512);
    mbr_entry(disk + 0x1be, 0x06, p1s, p1n);
    mbr_entry(disk + 0x1ce, 0x05, es, en);
    disk[510] = 0x55; disk[511] = 0xaa;
    uint8_t *ebr = disk + (size_t)es * 512;
    memset(ebr, 0, 512);
    mbr_entry(ebr + 0x1be, 0x06, 64, p5n);
    ebr[510] = 0x55; ebr[511] = 0xaa;
    if (fatw_build(disk + (size_t)p1s * 512, p1n, p1s, "NAND1-1", t1) ||
        fatw_build(disk + (size_t)p5s * 512, p5n, p5s, "NAND1-2", t2)) {
        free(disk); vr_snprintf(errmsg, errlen, "Failed to build NAND file systems (too large?)"); return -1;
    }

    /* ---- raw NAND with GNAND layout ---- */
    size_t nsz = (size_t)NBLK * PPB * PAGE_RAW;
    uint8_t *nand = (uint8_t *)malloc(nsz);
    memset(nand, 0xff, nsz);
    uint8_t page[2048];

    /* block 0: boot area info page (image list + "first access done" mark) */
    memset(page, 0xff, sizeof page);
    uint32_t hdr[4] = {0x574255aa, 1, 0xffffffff, 0x57425963};
    memcpy(page, hdr, sizeof hdr);
    memcpy(page + 2048 - 6, "550091", 6);
    put_page(nand, PPB - 1, page, 1);

    /* P2LM table */
    uint16_t *p2lm = (uint16_t *)malloc(GN_BLOCKS * 4 + 4096);
    memset(p2lm, 0xff, GN_BLOCKS * 4 + 4096);
    p2lm[OP_BLOCK * 2] = 0xffaa;

    uint32_t mapped = 0;
    for (uint32_t lb = 0; lb < GN_LB - 1; lb++) {
        uint8_t *src = disk + (size_t)lb * LB_BYTES;
        int any = 0;
        for (size_t i = 0; i < LB_BYTES; i++) if (src[i] != 0xff) { any = 1; break; }
        if (!any) continue;
        uint32_t pba = DATA_BASE + lb;
        p2lm[pba * 2] = (uint16_t)lb;
        p2lm[pba * 2 + 1] = 0;
        uint32_t phys = START_BLOCK + pba;
        for (int pg = 0; pg < PPB; pg++) put_page(nand, phys * PPB + pg, src + pg * 2048, 1);
        mapped++;
    }
    /* P2LN header (relative pba 0) */
    memset(page, 0xff, sizeof page);
    memcpy(page, "GNAND", 6);
    memcpy(page + 8, "V1.00", 6);
    memcpy(page + 16, "20080225_1", 11);
    page[0x20] = OP_BLOCK; page[0x21] = 0;     /* op_block */
    page[0x22] = OP_BLOCK; page[0x23] = 0;     /* old_op_block */
    page[0x24] = 0; page[0x25] = 0;            /* old_p2ln = self */
    page[0x27] = 0;
    page[0x28] = GN_BLOCKS & 0xff; page[0x29] = GN_BLOCKS >> 8; page[0x2a] = 0; page[0x2b] = 0;
    put_page(nand, START_BLOCK * PPB + 0, page, 1);
    uint32_t tbytes = GN_BLOCKS * 4, tpages = (tbytes + 2047) / 2048;
    for (uint32_t i = 0; i < tpages; i++)
        put_page(nand, START_BLOCK * PPB + 1 + i, (uint8_t *)p2lm + i * 2048, 1);
    free(p2lm);
    free(disk);
    LOG("install: %u logical blocks mapped\n", mapped);

    FILE *o = fopen(nand_path, "wb");
    if (!o) { free(nand); vr_snprintf(errmsg, errlen, "Cannot create %s", nand_path); return -1; }
    size_t wr = fwrite(nand, 1, nsz, o);
    fclose(o);
    free(nand);
    if (wr != nsz) { vr_snprintf(errmsg, errlen, "Write error on %s (disk full?)", nand_path); return -1; }
    o = fopen(key_path, "wb");
    if (!o) { vr_snprintf(errmsg, errlen, "Cannot create %s", key_path); return -1; }
    fwrite(key, 1, keysz, o);
    fclose(o);
    for (fatw_node *c = t1->child; c; c = c->next) {
        if (!c->is_dir && !strcasecmp(c->name, "linux_kernel.bin")) {
            o = fopen(kernel_path, "wb");
            if (!o) { vr_snprintf(errmsg, errlen, "Cannot create %s", kernel_path); return -1; }
            fwrite(c->data, 1, c->size, o);
            fclose(o);
            return 0;
        }
    }
    vr_snprintf(errmsg, errlen, "linux_kernel.bin not found in the SD image");
    return -1;
}

int install_from_sd(const char *sd_path, const char *nand_path, const char *key_path, const char *kernel_path, char *errmsg, int errlen) {
    FILE *f = fopen(sd_path, "rb");
    if (!f) { vr_snprintf(errmsg, errlen, "Cannot open SD image:\n%s", sd_path); return -1; }
    uint8_t mbr[512];
    if (fread(mbr, 1, 512, f) != 512 || mbr[510] != 0x55 || mbr[511] != 0xaa) {
        fclose(f); vr_snprintf(errmsg, errlen, "Not a valid SD card image (no MBR):\n%s", sd_path); return -1;
    }
    uint32_t pstart = mbr[0x1c6] | (mbr[0x1c7] << 8) | (mbr[0x1c8] << 16) | ((uint32_t)mbr[0x1c9] << 24);
    fat_vol v;
    if (fatr_open(&v, f, (uint64_t)pstart * 512)) {
        fclose(f); vr_snprintf(errmsg, errlen, "SD image has no FAT partition"); return -1;
    }
    LOG("Installing firmware from %s\n", sd_path);
    int err = 0;
    fatw_node *t1 = load_tree(&v, "NAND1-1", "", &err);
    fatw_node *t2 = load_tree(&v, "NAND1-2", "", &err);
    uint32_t keysz = 0;
    uint8_t *key = fatr_read_file(&v, "Loader/UniqueKey.bin", &keysz);
    fatr_close(&v);
    fclose(f);
    if (err || !t1->child) { vr_snprintf(errmsg, errlen, "SD image does not contain the V.Reader firmware (NAND1-1 folder missing)"); return -1; }
    return install_build(t1, t2, key, keysz, nand_path, key_path, kernel_path, errmsg, errlen);
}

/* ---- install from an extracted firmware folder (NAND1-1, NAND1-2, Loader/UniqueKey.bin) ---- */
struct dl_ctx { const char *dir; fatw_node **tail; int err; };
static fatw_node *load_dir(const char *dir, const char *name, int *err);
static void dl_cb(const char *name, int is_dir, void *vctx) {
    struct dl_ctx *x = (struct dl_ctx *)vctx;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return;
    char sub[1024];
    vr_snprintf(sub, sizeof sub, "%s/%s", x->dir, name);
    fatw_node *c;
    if (is_dir) c = load_dir(sub, name, &x->err);
    else {
        c = (fatw_node *)calloc(1, sizeof(fatw_node));
        vr_snprintf(c->name, sizeof c->name, "%s", name);
        uint32_t sz = 0;
        c->data = load_file(sub, &sz);
        c->size = sz;
        if (!c->data) { LOG("install: cannot read %s\n", sub); x->err = 1; c->data = (uint8_t *)calloc(1, 1); c->size = 0; }
    }
    *x->tail = c; x->tail = &c->next;
}
static fatw_node *load_dir(const char *dir, const char *name, int *err) {
    fatw_node *n = (fatw_node *)calloc(1, sizeof(fatw_node));
    vr_snprintf(n->name, sizeof n->name, "%s", name);
    n->is_dir = 1;
    struct dl_ctx x = {dir, &n->child, 0};
    if (plat_listdir(dir, dl_cb, &x) < 0) *err = 1;
    if (x.err) *err = 1;
    return n;
}

/* find a directory entry case-insensitively; writes dir/<actual name> into out */
struct ci_ctx { const char *want; char found[256]; };
static void ci_cb(const char *name, int is_dir, void *v) {
    struct ci_ctx *c = (struct ci_ctx *)v; (void)is_dir;
    if (!strcasecmp(name, c->want)) vr_snprintf(c->found, sizeof c->found, "%s", name);
}
static void ci_path(const char *dir, const char *name, char *out, int outlen) {
    struct ci_ctx c; c.want = name; c.found[0] = 0;
    plat_listdir(dir, ci_cb, &c);
    vr_snprintf(out, outlen, "%s/%s", dir, c.found[0] ? c.found : name);
}

int install_from_dir(const char *dir, const char *nand_path, const char *key_path, const char *kernel_path, char *errmsg, int errlen) {
    char p1[1024], p2[1024], pl[1024], pk[1100];
    ci_path(dir, "NAND1-1", p1, sizeof p1);
    ci_path(dir, "NAND1-2", p2, sizeof p2);
    ci_path(dir, "Loader", pl, sizeof pl);
    ci_path(pl, "UniqueKey.bin", pk, sizeof pk);
    int err = 0;
    LOG("Installing firmware from folder %s\n", dir);
    fatw_node *t1 = load_dir(p1, "", &err);
    fatw_node *t2 = load_dir(p2, "", &err);
    uint32_t keysz = 0;
    uint8_t *key = load_file(pk, &keysz);
    if (err || !t1->child) { vr_snprintf(errmsg, errlen, "The firmware folder is incomplete:\n%s", dir); return -1; }
    return install_build(t1, t2, key, keysz, nand_path, key_path, kernel_path, errmsg, errlen);
}

/* extract the kernel image from the SD image */
uint8_t *sd_read_file(const char *sd_path, const char *file, uint32_t *size) {
    FILE *f = fopen(sd_path, "rb");
    if (!f) return NULL;
    uint8_t mbr[512];
    if (fread(mbr, 1, 512, f) != 512) { fclose(f); return NULL; }
    uint32_t pstart = mbr[0x1c6] | (mbr[0x1c7] << 8) | (mbr[0x1c8] << 16) | ((uint32_t)mbr[0x1c9] << 24);
    fat_vol v;
    uint8_t *d = NULL;
    if (!fatr_open(&v, f, (uint64_t)pstart * 512)) {
        d = fatr_read_file(&v, file, size);
        fatr_close(&v);
    }
    fclose(f);
    return d;
}
