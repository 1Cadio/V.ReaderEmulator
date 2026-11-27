#include "common.h"
void vr_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) {
#ifdef _WIN32
    _vsnprintf(buf, n, fmt, ap); buf[n-1] = 0;
#else
    vsnprintf(buf, n, fmt, ap);
#endif
}
void vr_snprintf(char *buf, size_t n, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vr_vsnprintf(buf, n, fmt, ap); va_end(ap); }
void logf_(const char *fmt, ...) { char b[1024]; va_list ap; va_start(ap, fmt); vr_vsnprintf(b, sizeof b, fmt, ap); va_end(ap); plat_log(b); }

#ifndef _WIN32
#include <dirent.h>
#include <sys/stat.h>
int plat_listdir(const char *path, void (*cb)(const char *, int, void *), void *ctx) {
    DIR *d = opendir(path);
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d))) {
        char p[2048]; struct stat st;
        snprintf(p, sizeof p, "%s/%s", path, e->d_name);
        int isdir = stat(p, &st) == 0 && S_ISDIR(st.st_mode);
        cb(e->d_name, isdir, ctx);
    }
    closedir(d);
    return 0;
}
#endif
