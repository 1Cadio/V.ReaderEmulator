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
