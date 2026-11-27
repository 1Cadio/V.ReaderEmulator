/* Minimal FAT reader (FAT12/16/32 with LFN) and FAT16 image builder */
#include "fatfs.h"

static uint16_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static void wr16(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static const uint8_t *g_mem; static uint64_t g_memlen;
static int rd_at(FILE *f, uint64_t off, void *buf, size_t n) {
    if (!f) {
        if (!g_mem || off + n > g_memlen) return -1;
        memcpy(buf, g_mem + off, n);
        return 0;
    }
    if (fseeko(f, (long long)off, SEEK_SET) != 0) return -1;
    return fread(buf, 1, n, f) == n ? 0 : -1;
}

int fatr_open(fat_vol *v, FILE *f, uint64_t base) {
    uint8_t bs[512];
    memset(v, 0, sizeof(*v));
    v->f = f; v->base = base;
    if (rd_at(f, base, bs, 512)) return -1;
    v->bps = rd16(bs + 11); v->spc = bs[13]; v->rsv = rd16(bs + 14); v->nfat = bs[16];
    v->nroot = rd16(bs + 17);
    uint32_t ts = rd16(bs + 19); if (!ts) ts = rd32(bs + 32);
    v->spf = rd16(bs + 22);
    if (v->bps != 512 || !v->spc || !v->nfat) return -1;
    if (v->spf == 0) { v->fat32 = 1; v->spf = rd32(bs + 36); v->rootclus = rd32(bs + 44); }
    v->fatoff = base + (uint64_t)v->rsv * 512;
    v->rootoff = v->fatoff + (uint64_t)v->nfat * v->spf * 512;
    v->dataoff = v->rootoff + (uint64_t)((v->nroot * 32 + 511) / 512) * 512;
    uint32_t clusters = (ts - (uint32_t)((v->dataoff - base) / 512)) / v->spc;
    v->fat12 = !v->fat32 && clusters < 4085;
    v->fat = (uint8_t *)malloc((size_t)v->spf * 512);
    if (rd_at(f, v->fatoff, v->fat, (size_t)v->spf * 512)) return -1;
    return 0;
}

int fatr_open_mem(fat_vol *v, const uint8_t *mem, uint64_t len) {
    g_mem = mem; g_memlen = len;
    return fatr_open(v, NULL, 0);
}

void fatr_close(fat_vol *v) { free(v->fat); v->fat = NULL; }

static uint32_t fat_next(fat_vol *v, uint32_t c) {
    if (v->fat32) return rd32(v->fat + c * 4) & 0x0fffffff;
    if (v->fat12) {
        uint32_t w = rd16(v->fat + c * 3 / 2);
        return (c & 1) ? (w >> 4) : (w & 0xfff);
    }
    return rd16(v->fat + c * 2);
}

static int fat_eoc(fat_vol *v, uint32_t c) {
    if (c < 2) return 1;
    if (v->fat32) return c >= 0x0ffffff8;
    if (v->fat12) return c >= 0xff8;
    return c >= 0xfff8;
}

static uint8_t *read_chain(fat_vol *v, uint32_t c, uint32_t *len, uint32_t maxlen) {
    uint32_t cs = v->spc * 512, cap = 0, n = 0;
    uint8_t *buf = NULL;
    while (!fat_eoc(v, c) && n < maxlen) {
        if (n + cs > cap) { cap = cap ? cap * 2 : cs * 8; buf = (uint8_t *)realloc(buf, cap); }
        if (rd_at(v->f, v->dataoff + (uint64_t)(c - 2) * cs, buf + n, cs)) break;
        n += cs;
        c = fat_next(v, c);
    }
    *len = n < maxlen ? n : maxlen;
    return buf;
}

static int parse_dir(const uint8_t *d, uint32_t len, fat_dirent **out) {
    int cap = 16, cnt = 0;
    fat_dirent *e = (fat_dirent *)malloc(sizeof(fat_dirent) * cap);
    uint16_t lfn[260]; int have_lfn = 0;
    memset(lfn, 0, sizeof(lfn));
    for (uint32_t i = 0; i + 32 <= len; i += 32) {
        const uint8_t *p = d + i;
        if (p[0] == 0) break;
        if (p[0] == 0xe5) { have_lfn = 0; continue; }
        if (p[11] == 0x0f) {
            int seq = (p[0] & 0x1f) - 1;
            if (p[0] & 0x40) { memset(lfn, 0, sizeof(lfn)); }
            if (seq >= 0 && seq < 20) {
                static const int offs[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                for (int k = 0; k < 13; k++) lfn[seq * 13 + k] = rd16(p + offs[k]);
            }
            have_lfn = 1;
            continue;
        }
        if (p[11] & 0x08) { have_lfn = 0; continue; }
        if (cnt == cap) { cap *= 2; e = (fat_dirent *)realloc(e, sizeof(fat_dirent) * cap); }
        fat_dirent *x = &e[cnt];
        if (have_lfn) {
            int k = 0;
            for (; k < 255 && lfn[k] && lfn[k] != 0xffff; k++) x->name[k] = lfn[k] < 128 ? (char)lfn[k] : '_';
            x->name[k] = 0;
        } else {
            char b[9], ex[4]; int bl = 0, el = 0;
            for (int k = 0; k < 8 && p[k] != ' '; k++) b[bl++] = (p[12] & 0x08) ? (char)tolower(p[k]) : (char)p[k];
            for (int k = 8; k < 11 && p[k] != ' '; k++) ex[el++] = (p[12] & 0x10) ? (char)tolower(p[k]) : (char)p[k];
            b[bl] = 0; ex[el] = 0;
            if (el) vr_snprintf(x->name, sizeof x->name, "%s.%s", b, ex); else vr_snprintf(x->name, sizeof x->name, "%s", b);
        }
        have_lfn = 0;
        x->is_dir = (p[11] & 0x10) != 0;
        x->clus = rd16(p + 26) | ((uint32_t)rd16(p + 20) << 16);
        x->size = rd32(p + 28);
        if (!strcmp(x->name, ".") || !strcmp(x->name, "..")) continue;
        cnt++;
    }
    *out = e;
    return cnt;
}

static int list_clus(fat_vol *v, uint32_t clus, int root, fat_dirent **ents) {
    uint8_t *d; uint32_t len;
    if (root && !v->fat32) {
        len = v->nroot * 32;
        d = (uint8_t *)malloc(len);
        if (rd_at(v->f, v->rootoff, d, len)) { free(d); return -1; }
    } else d = read_chain(v, root ? v->rootclus : clus, &len, 0x7fffffff);
    int n = parse_dir(d, len, ents);
    free(d);
    return n;
}

static int lookup(fat_vol *v, const char *path, fat_dirent *res) {
    fat_dirent *ents; int n;
    uint32_t clus = 0; int root = 1;
    char comp[256];
    const char *p = path;
    res->is_dir = 1; res->clus = 0;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        int l = 0;
        while (*p && *p != '/' && l < 255) comp[l++] = *p++;
        comp[l] = 0;
        n = list_clus(v, clus, root, &ents);
        int found = 0;
        for (int i = 0; i < n; i++) if (!strcasecmp(ents[i].name, comp)) { *res = ents[i]; found = 1; break; }
        free(ents);
        if (!found) return -1;
        clus = res->clus; root = 0;
    }
    return 0;
}

int fatr_list(fat_vol *v, const char *path, fat_dirent **ents) {
    fat_dirent d;
    if (lookup(v, path, &d) || !d.is_dir) return -1;
    return list_clus(v, d.clus, d.clus == 0, ents);
}

uint8_t *fatr_read_file(fat_vol *v, const char *path, uint32_t *size) {
    fat_dirent d;
    if (lookup(v, path, &d) || d.is_dir) return NULL;
    uint32_t len;
    if (d.size == 0) { *size = 0; return (uint8_t *)malloc(1); }
    uint8_t *b = read_chain(v, d.clus, &len, d.size);
    if (len < d.size) { free(b); return NULL; }
    *size = d.size;
    return b;
}

/* ------------------------------------------------------------------ */
/* FAT16 writer                                                         */
/* ------------------------------------------------------------------ */
typedef struct {
    uint8_t *img;
    uint32_t spc, cs, nclus, next_free;
    uint16_t *fat;
    uint8_t *data;   /* start of data region in img */
} fatw;

static uint32_t alloc_chain(fatw *w, uint32_t bytes) {
    uint32_t n = (bytes + w->cs - 1) / w->cs;
    if (n == 0) return 0;
    if (w->next_free + n > w->nclus + 2) return 0xffffffff;
    uint32_t first = w->next_free;
    for (uint32_t i = 0; i < n; i++) w->fat[first + i] = (i == n - 1) ? 0xffff : (uint16_t)(first + i + 1);
    w->next_free += n;
    return first;
}

static uint8_t *clus_ptr(fatw *w, uint32_t c) { return w->data + (size_t)(c - 2) * w->cs; }

static int is_83_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("!#$%&'()-@^_`{}~", c);
}

/* make the 8.3 entry name; returns 1 if LFN needed. case bits in *ntcase */
static int make_short(const char *name, uint8_t sn[11], uint8_t *ntcase, int seq) {
    memset(sn, ' ', 11);
    *ntcase = 0;
    const char *dot = strrchr(name, '.');
    int bl = dot ? (int)(dot - name) : (int)strlen(name);
    int el = dot ? (int)strlen(dot + 1) : 0;
    int ok = bl >= 1 && bl <= 8 && el <= 3 && (!dot || el > 0);
    int blow = 0, bup = 0, elow = 0, eup = 0;
    for (int i = 0; i < bl && ok; i++) {
        char c = name[i];
        if (c >= 'a' && c <= 'z') { blow = 1; c -= 32; } else if (c >= 'A' && c <= 'Z') bup = 1;
        if (!is_83_char(c)) ok = 0;
    }
    for (int i = 0; i < el && ok; i++) {
        char c = dot[1 + i];
        if (c >= 'a' && c <= 'z') { elow = 1; c -= 32; } else if (c >= 'A' && c <= 'Z') eup = 1;
        if (!is_83_char(c)) ok = 0;
    }
    if (ok && !(blow && bup) && !(elow && eup)) {
        for (int i = 0; i < bl; i++) sn[i] = (uint8_t)toupper(name[i]);
        for (int i = 0; i < el; i++) sn[8 + i] = (uint8_t)toupper(dot[1 + i]);
        if (blow) *ntcase |= 0x08;
        if (elow) *ntcase |= 0x10;
        return 0;
    }
    /* generate NAME~N.EXT */
    int k = 0;
    for (int i = 0; i < bl && k < 6; i++) {
        char c = (char)toupper(name[i]);
        if (c == ' ' || c == '.') continue;
        sn[k++] = is_83_char(c) ? (uint8_t)c : '_';
    }
    sn[k++] = '~';
    sn[k++] = (uint8_t)('0' + (seq % 10));
    for (int i = 0, j = 8; i < el && j < 11; i++) {
        char c = (char)toupper(dot[1 + i]);
        sn[j++] = is_83_char(c) ? (uint8_t)c : '_';
    }
    return 1;
}

static uint8_t lfn_sum(const uint8_t sn[11]) {
    uint8_t s = 0;
    for (int i = 0; i < 11; i++) s = (uint8_t)(((s & 1) << 7) + (s >> 1) + sn[i]);
    return s;
}

/* write entries for node into dir buffer at *pos; returns 0 or -1 on overflow */
static int put_entry(uint8_t *dir, uint32_t cap, uint32_t *pos, fatw_node *n, int seq) {
    uint8_t sn[11], nc;
    int need_lfn = make_short(n->name, sn, &nc, seq);
    if (need_lfn) {
        int len = (int)strlen(n->name);
        int ne = (len + 12) / 13;
        uint8_t sum = lfn_sum(sn);
        for (int e = ne; e >= 1; e--) {
            if (*pos + 32 > cap) return -1;
            uint8_t *p = dir + *pos;
            memset(p, 0xff, 32);
            p[0] = (uint8_t)(e | (e == ne ? 0x40 : 0));
            p[11] = 0x0f; p[12] = 0; p[13] = sum; p[26] = 0; p[27] = 0;
            static const int offs[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
            for (int k = 0; k < 13; k++) {
                int ci = (e - 1) * 13 + k;
                uint16_t ch = ci < len ? (uint8_t)n->name[ci] : (ci == len ? 0 : 0xffff);
                wr16(p + offs[k], ch);
            }
            *pos += 32;
        }
    }
    if (*pos + 32 > cap) return -1;
    uint8_t *p = dir + *pos;
    memset(p, 0, 32);
    memcpy(p, sn, 11);
    p[11] = n->is_dir ? 0x10 : 0x20;
    p[12] = nc;
    wr16(p + 14, 0x6000); wr16(p + 16, 0x3d3a);   /* 2010-09-26 12:00 */
    wr16(p + 18, 0x3d3a);
    wr16(p + 22, 0x6000); wr16(p + 24, 0x3d3a);
    wr16(p + 26, n->clus & 0xffff);
    wr32(p + 28, n->is_dir ? 0 : n->size);
    *pos += 32;
    return 0;
}

static uint32_t dir_bytes(fatw_node *dir) {
    uint32_t b = 64;  /* . and .. */
    for (fatw_node *c = dir->child; c; c = c->next) b += 32 * (1 + (strlen(c->name) + 12) / 13);
    return b;
}

static int build_dir(fatw *w, fatw_node *dir, uint8_t *buf, uint32_t cap, uint32_t self_clus, uint32_t parent_clus, int is_root) {
    uint32_t pos = 0;
    memset(buf, 0, cap);
    if (!is_root) {
        fatw_node dot = {0}; strcpy(dot.name, "."); dot.is_dir = 1; dot.clus = self_clus;
        uint8_t *p = buf;
        memset(p, ' ', 11); p[0] = '.'; p[11] = 0x10; wr16(p + 26, self_clus); pos += 32;
        p = buf + pos; memset(p, ' ', 11); p[0] = '.'; p[1] = '.'; p[11] = 0x10; wr16(p + 26, parent_clus); pos += 32;
    }
    /* allocate clusters for children first */
    for (fatw_node *c = dir->child; c; c = c->next) {
        if (c->is_dir) c->clus = alloc_chain(w, dir_bytes(c));
        else c->clus = c->size ? alloc_chain(w, c->size) : 0;
        if (c->clus == 0xffffffff) return -1;
    }
    int seq = 1;
    for (fatw_node *c = dir->child; c; c = c->next) {
        if (put_entry(buf, cap, &pos, c, seq++)) return -1;
    }
    for (fatw_node *c = dir->child; c; c = c->next) {
        if (c->is_dir) {
            uint32_t need = dir_bytes(c);
            uint32_t ncl = (need + w->cs - 1) / w->cs;
            uint8_t *tmp = (uint8_t *)malloc((size_t)ncl * w->cs);
            if (build_dir(w, c, tmp, ncl * w->cs, c->clus, is_root ? 0 : self_clus, 0)) { free(tmp); return -1; }
            for (uint32_t i = 0; i < ncl; i++) memcpy(clus_ptr(w, c->clus + i), tmp + (size_t)i * w->cs, w->cs);
            free(tmp);
        } else if (c->size) {
            uint32_t ncl = (c->size + w->cs - 1) / w->cs;
            for (uint32_t i = 0; i < ncl; i++) {
                uint32_t n = c->size - i * w->cs; if (n > w->cs) n = w->cs;
                uint8_t *dst = clus_ptr(w, c->clus + i);
                memcpy(dst, c->data + (size_t)i * w->cs, n);
                if (n < w->cs) memset(dst + n, 0, w->cs - n);
            }
        }
    }
    return 0;
}

int fatw_build(uint8_t *img, uint32_t nsect, uint32_t hidden, const char *label, fatw_node *root) {
    uint32_t spc = 4;
    while ((nsect / spc) > 65000) spc *= 2;
    uint32_t rsv = 1, nroot = 512, nfat = 2;
    uint32_t rootsec = nroot * 32 / 512;
    /* solve FAT size */
    uint32_t spf = 1;
    for (;;) {
        uint32_t data = nsect - rsv - nfat * spf - rootsec;
        uint32_t ncl = data / spc;
        uint32_t need = ((ncl + 2) * 2 + 511) / 512;
        if (need <= spf) break;
        spf = need;
    }
    uint32_t datastart = rsv + nfat * spf + rootsec;
    uint32_t nclus = (nsect - datastart) / spc;
    if (nclus < 4085) return -1;

    uint8_t *bs = img;
    memset(bs, 0, 512);
    bs[0] = 0xeb; bs[1] = 0x3c; bs[2] = 0x90;
    memcpy(bs + 3, "MSDOS5.0", 8);
    wr16(bs + 11, 512); bs[13] = (uint8_t)spc; wr16(bs + 14, rsv); bs[16] = (uint8_t)nfat;
    wr16(bs + 17, nroot);
    if (nsect < 65536) wr16(bs + 19, nsect); else wr32(bs + 32, nsect);
    bs[21] = 0xf8; wr16(bs + 22, spf); wr16(bs + 24, 32); wr16(bs + 26, 64); wr32(bs + 28, hidden);
    bs[36] = 0x80; bs[38] = 0x29; wr32(bs + 39, 0x20100926 + hidden);
    char lb[11]; memset(lb, ' ', 11);
    for (int i = 0; i < 11 && label[i]; i++) lb[i] = label[i];
    memcpy(bs + 43, lb, 11);
    memcpy(bs + 54, "FAT16   ", 8);
    bs[510] = 0x55; bs[511] = 0xaa;

    fatw w;
    w.img = img; w.spc = spc; w.cs = spc * 512; w.nclus = nclus; w.next_free = 2;
    w.fat = (uint16_t *)calloc(nclus + 2, 2);
    w.fat[0] = 0xfff8; w.fat[1] = 0xffff;
    w.data = img + (size_t)datastart * 512;

    uint8_t *rootbuf = img + (size_t)(rsv + nfat * spf) * 512;
    if (build_dir(&w, root, rootbuf, rootsec * 512, 0, 0, 1)) { free(w.fat); return -1; }
    /* volume label entry: append after last used entry */
    for (uint32_t i = 0; i < nroot; i++) {
        uint8_t *p = rootbuf + i * 32;
        if (p[0] == 0) { memcpy(p, lb, 11); p[11] = 0x08; break; }
    }
    for (uint32_t f = 0; f < nfat; f++) {
        uint8_t *fp = img + (size_t)(rsv + f * spf) * 512;
        memset(fp, 0, (size_t)spf * 512);
        for (uint32_t c = 0; c < nclus + 2; c++) wr16(fp + c * 2, w.fat[c]);
    }
    free(w.fat);
    return 0;
}

void fatw_free(fatw_node *n) {
    while (n) {
        fatw_node *next = n->next;
        fatw_free(n->child);
        free((void *)n->data);
        free(n);
        n = next;
    }
}
