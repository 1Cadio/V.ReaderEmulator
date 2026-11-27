/* Win32 file I/O (replaces msvcrt FILE functions, which vary between Windows versions) */
#include "common.h"
#include "win32.h"
struct wfile { HANDLE h; };
#define INVALID_HANDLE_VALUE ((HANDLE)(long long)-1)
FILE *w_fopen(const char *path, const char *mode) {
    DWORD acc = 0x80000000u /*GENERIC_READ*/, disp = 3 /*OPEN_EXISTING*/;
    if (mode[0] == 'w') { acc = 0x40000000u; disp = 2; /*CREATE_ALWAYS*/ }
    if (strchr(mode, '+')) acc = 0xC0000000u;
    HANDLE h = CreateFileA(path, acc, 1 | 2 /*share read|write*/, NULL, disp, 0x80, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    FILE *f = (FILE *)malloc(sizeof(FILE));
    if (!f) { CloseHandle(h); return NULL; }
    f->h = h;
    return f;
}
int w_fclose(FILE *f) { CloseHandle(f->h); free(f); return 0; }
size_t w_fread(void *buf, size_t sz, size_t n, FILE *f) {
    size_t total = sz * n, done = 0;
    while (done < total) {
        DWORD chunk = (DWORD)((total - done) > 0x40000000 ? 0x40000000 : (total - done)), got = 0;
        if (!ReadFile(f->h, (char *)buf + done, chunk, &got, NULL) || got == 0) break;
        done += got;
    }
    return sz ? done / sz : 0;
}
size_t w_fwrite(const void *buf, size_t sz, size_t n, FILE *f) {
    size_t total = sz * n, done = 0;
    while (done < total) {
        DWORD chunk = (DWORD)((total - done) > 0x40000000 ? 0x40000000 : (total - done)), put = 0;
        if (!WriteFile(f->h, (const char *)buf + done, chunk, &put, NULL) || put == 0) break;
        done += put;
    }
    return sz ? done / sz : 0;
}
int w_fseek(FILE *f, long long off, int whence) {
    LARGE_INTEGER li; li.QuadPart = off;
    return SetFilePointerEx(f->h, li, NULL, (DWORD)whence) ? 0 : -1;
}
long long w_ftell(FILE *f) {
    LARGE_INTEGER z, pos; z.QuadPart = 0;
    if (!SetFilePointerEx(f->h, z, &pos, 1)) return -1;
    return pos.QuadPart;
}
int w_fflush(FILE *f) { FlushFileBuffers(f->h); return 0; }

int plat_listdir(const char *path, void (*cb)(const char *, int, void *), void *ctx) {
    char pat[2048];
    vr_snprintf(pat, sizeof pat, "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    do { cb(fd.cFileName, (fd.dwFileAttributes & 0x10) != 0, ctx); } while (FindNextFileA(h, &fd));
    FindClose(h);
    return 0;
}
