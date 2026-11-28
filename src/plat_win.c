/* V.Reader emulator - Windows frontend (Win32 GDI + waveOut, no C runtime startup) */
#include "common.h"
#include "win32.h"
#include "machine.h"
#include "soc.h"
#include "arm.h"

int _fltused = 0;

static HWND hwnd;
static HMENU hmenu, hview, cartmenu;
static int scale = 1;          /* 1x on first launch; the chosen size is saved in vreader_data\view.txt */
static uint32_t pixels[LCD_W * LCD_H];
static char exedir[1024], datadir[1100];
static char p_nand[1200], p_key[1200], p_kernel[1200];
static int running, paused, turbo;
static LARGE_INTEGER qpf;

/* ---------------- platform layer ---------------- */
static HANDLE logh;
void plat_log(const char *s) {
    OutputDebugStringA(s);
    if (logh) { DWORD w; WriteFile(logh, s, (DWORD)strlen(s), &w, NULL); }
}
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep) {
    char b[512];
    HMODULE base = GetModuleHandleA(NULL);
    EXCEPTION_RECORD *r = ep->ExceptionRecord;
    vr_snprintf(b, sizeof b, "CRASH: code=%08x addr=%p (exe+%x) info=%llx,%llx  guest pc=%08x cycles=%u\n",
                (unsigned)r->ExceptionCode, r->ExceptionAddress, (unsigned)((char *)r->ExceptionAddress - (char *)base),
                r->ExceptionInformation[0], r->ExceptionInformation[1], cpu.cur_pc, (unsigned)cpu.cycles);
    plat_log(b);
    MessageBoxA(NULL, b, "V.Reader Emulator crashed", MB_OK | MB_ICONERROR);
    return 1;
}
uint64_t plat_time_us(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (uint64_t)(t.QuadPart * 1000000.0 / qpf.QuadPart); }
void plat_sleep_us(uint32_t us) { Sleep(us / 1000); }
void plat_fatal(const char *m) { MessageBoxA(hwnd, m, "V.Reader Emulator", MB_OK | MB_ICONERROR); ExitProcess(1); }

/* ---------------- keypad mapping ---------------- */
static const uint16_t key_map[60] = {
    0x0082, 0x0081, 0x008E, 0x0084, 0x0085, 0x0086, 0x0087, 0x0083, 0x0088, 0x007F,
    0x0030, 0x0039, 0x0038, 0x0037, 0x0036, 0x0035, 0x0034, 0x0033, 0x0032, 0x0031,
    0x0070, 0x006F, 0x0069, 0x0075, 0x0079, 0x0074, 0x0072, 0x0065, 0x0077, 0x0071,
    0x0008, 0x006C, 0x006B, 0x006A, 0x0068, 0x0067, 0x0066, 0x0064, 0x0073, 0x0061,
    0x000D, 0x00BE, 0x006D, 0x006E, 0x0062, 0x0076, 0x0063, 0x0078, 0x007A, 0x0014,
    0x0089, 0x008D, 0x0027, 0x0025, 0x0080, 0x0020, 0x0091, 0x008C, 0x008B, 0x0090};

static int code_index(int code) {
    for (int i = 0; i < 60; i++) if (key_map[i] == code) return i;
    return -1;
}

/* PC virtual key -> V.Reader key code */
static int vk_to_code(int vk) {
    if (vk >= 'A' && vk <= 'Z') return vk + 32;
    if (vk >= '0' && vk <= '9') return vk;
    switch (vk) {
    case VK_LEFT: return 0x25;
    case VK_RIGHT: return 0x27;
    case VK_UP: return 0x8B;
    case VK_DOWN: return 0x8C;
    case VK_RETURN: return 0x0D;
    case VK_SPACE: return 0x20;
    case VK_BACK: return 0x08;
    case VK_ESCAPE: return 0x83;        /* Exit */
    case VK_HOME: return 0x82;          /* Home */
    case VK_F1: return 0x81;            /* Help */
    case VK_F1 + 1: return 0x80;
    case VK_F1 + 2: return 0x8D;
    case VK_F1 + 3: return 0x14;
    case VK_F1 + 4: return 0x84;        /* F5 play/pause */
    case VK_F1 + 5: return 0x86;        /* F6 repeat */
    case VK_F1 + 6: return 0x7F;
    case VK_F1 + 7: return 0x85;
    case VK_F1 + 8: return 0x87;
    case VK_F1 + 9: return 0x8E;
    case VK_PRIOR: return 0x88;         /* previous */
    case VK_NEXT: return 0x89;          /* next */
    case VK_ADD: case VK_OEM_PLUS: return 0x90;      /* volume up */
    case VK_SUBTRACT: case VK_OEM_MINUS: return 0x91; /* volume down */
    case VK_OEM_PERIOD: return 0xBE;
    }
    return -1;
}

static void key_event(int vk, int down) {
    if (vk == VK_END) { gpio_set_input(2, 0, !down); return; }   /* power button (GPC0, active low) */
    int code = vk_to_code(vk);
    if (code < 0) return;
    int idx = code_index(code);
    if (idx < 0) return;
    keypad_set(idx / 10, idx % 10, down);
}

/* ---------------- audio ---------------- */
#define NBUF 4
#define BUF_FRAMES 1024
static HWAVEOUT wave;
static WAVEHDR whdr[NBUF];
static int16_t wbuf[NBUF][BUF_FRAMES * 2];

static void audio_init(void) {
    WAVEFORMATEX f;
    memset(&f, 0, sizeof f);
    f.wFormatTag = WAVE_FORMAT_PCM; f.nChannels = 2; f.nSamplesPerSec = 44100;
    f.wBitsPerSample = 16; f.nBlockAlign = 4; f.nAvgBytesPerSec = 44100 * 4;
    audio_rate = 44100;
    if (waveOutOpen(&wave, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != 0) { wave = NULL; return; }
    for (int i = 0; i < NBUF; i++) {
        memset(&whdr[i], 0, sizeof whdr[i]);
        whdr[i].lpData = (char *)wbuf[i];
        whdr[i].dwBufferLength = BUF_FRAMES * 4;
        waveOutPrepareHeader(wave, &whdr[i], sizeof(WAVEHDR));
        memset(wbuf[i], 0, sizeof wbuf[i]);
        waveOutWrite(wave, &whdr[i], sizeof(WAVEHDR));
    }
}

static void audio_pump(void) {
    if (!wave) return;
    for (int i = 0; i < NBUF; i++) {
        if (whdr[i].dwFlags & WHDR_DONE) {
            if (paused) memset(wbuf[i], 0, sizeof wbuf[i]);
            else audio_pull(wbuf[i], BUF_FRAMES);
            whdr[i].dwFlags &= ~WHDR_DONE;
            waveOutWrite(wave, &whdr[i], sizeof(WAVEHDR));
        }
    }
}

/* ---------------- video ---------------- */
static void render(void) {
    uint32_t fb = lcd_fb_addr();
    for (int y = 0; y < LCD_H; y++) {
        const uint16_t *src = (const uint16_t *)(ram + ((fb + (uint32_t)y * LCD_STRIDE * 2) & (RAM_SIZE - 1)));
        uint32_t *dst = pixels + y * LCD_W;
        for (int x = 0; x < LCD_W; x++) {
            uint32_t p = src[x];
            uint32_t r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
            dst[x] = ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
        }
    }
}

static void paint(HDC dc) {
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = LCD_W; bi.bmiHeader.biHeight = -LCD_H;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    RECT rc; GetClientRect(hwnd, &rc);
    int cw = rc.right, ch = rc.bottom;
    int w = cw, h = cw * LCD_H / LCD_W;
    if (h > ch) { h = ch; w = ch * LCD_W / LCD_H; }
    int x0 = (cw - w) / 2, y0 = (ch - h) / 2;
    HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RECT r;
    r.left = 0; r.top = 0; r.right = cw; r.bottom = y0; FillRect(dc, &r, black);
    r.top = y0 + h; r.bottom = ch; FillRect(dc, &r, black);
    r.top = y0; r.bottom = y0 + h; r.right = x0; FillRect(dc, &r, black);
    r.left = x0 + w; r.right = cw; FillRect(dc, &r, black);
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, x0, y0, w, h, 0, 0, LCD_W, LCD_H, pixels, &bi, DIB_RGB_COLORS, SRCCOPY);
}

static void mouse_touch(LPARAM lp, int down) {
    RECT rc; GetClientRect(hwnd, &rc);
    int cw = rc.right, ch = rc.bottom;
    int w = cw, h = cw * LCD_H / LCD_W;
    if (h > ch) { h = ch; w = ch * LCD_W / LCD_H; }
    int x0 = (cw - w) / 2, y0 = (ch - h) / 2;
    int mx = (short)(lp & 0xffff), my = (short)((lp >> 16) & 0xffff);
    int x = (mx - x0) * LCD_W / (w ? w : 1), y = (my - y0) * LCD_H / (h ? h : 1);
    if (x < 0) x = 0; if (x >= LCD_W) x = LCD_W - 1;
    if (y < 0) y = 0; if (y >= LCD_H) y = LCD_H - 1;
    touch_set(down, x, y);
}

/* ---------------- menu ---------------- */
enum { ID_CART_IN = 90, ID_CART_OUT, ID_RESET = 100, ID_REINSTALL, ID_EXIT, ID_PAUSE, ID_TURBO, ID_X1, ID_X2, ID_X3, ID_X4, ID_KEYS, ID_ABOUT, ID_FULLSCREEN };

/* Fixed-size window: no resize border (WS_THICKFRAME) and no maximize button, so the
 * client area is always exactly LCD size x scale and no black bars appear.
 * Use View > Size to change the size, View > Fullscreen (Alt+Enter) for fullscreen. */
#define WIN_STYLE (WS_OVERLAPPEDWINDOW & ~(0x00040000u /*WS_THICKFRAME*/ | 0x00010000u /*WS_MAXIMIZEBOX*/))

static int fullscreen;
static RECT win_rect;          /* window position/size to restore when leaving fullscreen */
static char p_viewcfg[1200];

static void save_view_cfg(void) {
    FILE *f = fopen(p_viewcfg, "wb");
    if (f) { char c = (char)('0' + scale); fwrite(&c, 1, 1, f); fclose(f); }
}

/* Fullscreen = borderless popup covering the whole monitor, menu hidden.
 * paint() keeps the 480x272 aspect ratio, so very slim bars can remain on
 * monitors that aren't exactly 30:17. */
static void set_fullscreen(int on) {
    if (on == fullscreen) return;
    fullscreen = on;
    if (on) {
        GetWindowRect(hwnd, &win_rect);
        MONITORINFO mi;
        memset(&mi, 0, sizeof mi);
        mi.cbSize = sizeof mi;
        GetMonitorInfoA(MonitorFromWindow(hwnd, 2 /*MONITOR_DEFAULTTONEAREST*/), &mi);
        SetMenu(hwnd, NULL);
        SetWindowLongA(hwnd, -16 /*GWL_STYLE*/, (LONG)(0x80000000u /*WS_POPUP*/ | WS_VISIBLE));
        SetWindowPos(hwnd, NULL, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     0x0004 | 0x0020 /*NOZORDER|FRAMECHANGED*/);
    } else {
        SetWindowLongA(hwnd, -16 /*GWL_STYLE*/, (LONG)(WIN_STYLE | WS_VISIBLE));
        SetMenu(hwnd, hmenu);
        SetWindowPos(hwnd, NULL, win_rect.left, win_rect.top,
                     win_rect.right - win_rect.left, win_rect.bottom - win_rect.top,
                     0x0004 | 0x0020 /*NOZORDER|FRAMECHANGED*/);
    }
    CheckMenuItem(hview, ID_FULLSCREEN, on ? MF_CHECKED : MF_UNCHECKED);
    InvalidateRect(hwnd, NULL, 0);
}

static void set_scale(int s) {
    set_fullscreen(0);
    scale = s;
    save_view_cfg();
    RECT r = {0, 0, LCD_W * s, LCD_H * s};
    AdjustWindowRect(&r, WIN_STYLE, 1);
    SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, 0x0002 | 0x0004);  /* NOMOVE|NOZORDER */
    for (int i = 1; i <= 4; i++) CheckMenuItem(hview, ID_X1 + i - 1, i == s ? MF_CHECKED : MF_UNCHECKED);
}

IMPORT short WINAPI GetKeyState(int);
static const char keys_help[] =
    "V.Reader buttons on the PC keyboard:\n\n"
    "  Left / Right arrows\tD-pad left / right\n"
    "  Up / Down arrows\tD-pad up / down\n"
    "  Enter\t\tOK\n"
    "  Esc\t\tExit\n"
    "  Home\t\tHome\n"
    "  F1\t\tHelp\n"
    "  + / -\t\tVolume up / down\n"
    "  Page Up / Page Down\tPrevious / Next\n"
    "  F5\t\tPlay / Pause\n"
    "  F6\t\tRepeat\n"
    "  End\t\tPower button\n"
    "  A-Z, 0-9, Space, Backspace\tKeyboard keys\n"
    "  F2-F4, F7-F10\tOther console keys\n\n"
    "The mouse acts as the touch screen.\n"
    "Cartridges: Console > Insert cartridge (Ctrl+O), or drag a cartridge .bin onto the window.\n"
    "Emulator: F11 = pause, Tab (hold) = fast forward, Alt+Enter = fullscreen.";

static int do_install(const char *sd);
static void set_title(const char *s);
static int boot(void);
static char p_cartcfg[1200], cart_path[1024];

IMPORT BOOL WINAPI EnableMenuItem(HMENU, UINT, UINT);
static void update_cart_menu(void) {
    if (cartmenu) EnableMenuItem(cartmenu, ID_CART_OUT, cart_inserted() ? 0 : 1 /*MF_GRAYED*/);
}
static void save_cart_cfg(void) {
    FILE *f = fopen(p_cartcfg, "wb");
    if (f) { fwrite(cart_path, 1, strlen(cart_path), f); fclose(f); }
}
static int insert_cart(const char *path, int quiet) {
    char err[600];
    set_title("V.Reader Emulator - loading cartridge ...");
    if (cart_insert(path, err, sizeof err)) {
        if (!quiet) MessageBoxA(hwnd, err, "Cartridge", MB_OK | MB_ICONERROR);
        set_title("V.Reader Emulator");
        return -1;
    }
    vr_snprintf(cart_path, sizeof cart_path, "%s", path);
    save_cart_cfg();
    update_cart_menu();
    return 0;
}
static void eject_cart(void) {
    cart_eject();
    cart_path[0] = 0;
    save_cart_cfg();
    update_cart_menu();
}
static void choose_cart(void) {
    char fn[1024] = "";
    OPENFILENAMEA o;
    memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o; o.hwndOwner = hwnd;
    o.lpstrFilter = "V.Reader cartridge ROM (*.bin)\0*.bin;*.img\0All files\0*.*\0";
    o.lpstrFile = fn; o.nMaxFile = sizeof fn;
    o.lpstrTitle = "Insert V.Reader cartridge";
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameA(&o)) insert_cart(fn, 0);
}

static LRESULT WINAPI wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_DESTROY: running = 0; PostQuitMessage(0); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); paint(dc); EndPaint(h, &ps); return 0; }
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (wp == 0x7A) { if (!(lp & (1 << 30))) { paused = !paused; CheckMenuItem(hmenu, ID_PAUSE, paused ? MF_CHECKED : MF_UNCHECKED); } return 0; }
        if (wp == VK_TAB) { turbo = 1; return 0; }
        if (wp == VK_RETURN && m == WM_SYSKEYDOWN) { if (!(lp & (1 << 30))) set_fullscreen(!fullscreen); return 0; }  /* Alt+Enter */
        if (wp == 'O' && (GetKeyState(VK_CONTROL) & 0x8000)) { choose_cart(); return 0; }
        if (!(lp & (1 << 30))) key_event((int)wp, 1);
        if (m == WM_SYSKEYDOWN && wp != 0x79) break;   /* keep Alt+F4 */
        return 0;
    case 0x0106: /* WM_SYSCHAR: swallow Alt+Enter so Windows doesn't beep */
        if (wp == '\r') return 0;
        break;
    case WM_KEYUP: case WM_SYSKEYUP:
        if (wp == VK_TAB) { turbo = 0; return 0; }
        if (wp == VK_RETURN && m == WM_SYSKEYUP) return 0;
        key_event((int)wp, 0);
        if (m == WM_SYSKEYUP) break;
        return 0;
    case WM_KILLFOCUS:
        for (int i = 0; i < 60; i++) keypad_set(i / 10, i % 10, 0);
        turbo = 0;
        break;
    case WM_LBUTTONDOWN: mouse_touch(lp, 1); return 0;
    case WM_MOUSEMOVE: if (wp & 1) mouse_touch(lp, 1); return 0;
    case WM_LBUTTONUP: mouse_touch(lp, 0); return 0;
    case WM_DROPFILES: {
        char fn[1024];
        if (DragQueryFileA((HANDLE)wp, 0, fn, sizeof fn)) insert_cart(fn, 0);
        DragFinish((HANDLE)wp);
        return 0;
    }
    case WM_COMMAND:
        switch (wp & 0xffff) {
        case ID_CART_IN: choose_cart(); return 0;
        case ID_CART_OUT: eject_cart(); return 0;
        case ID_RESET: nand_flush(); boot(); return 0;
        case ID_REINSTALL:
            if (MessageBoxA(h, "Reinstall the firmware from the SD card image?\n\nThis erases the virtual V.Reader's internal memory (saved profile, settings and downloaded books) and restores the factory firmware.",
                            "Reinstall firmware", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                nand_flush();
                DeleteFileA(p_nand);
                if (do_install(NULL) == 0) boot();
            }
            return 0;
        case ID_EXIT: DestroyWindow(h); return 0;
        case ID_PAUSE: paused = !paused; CheckMenuItem(hmenu, ID_PAUSE, paused ? MF_CHECKED : MF_UNCHECKED); return 0;
        case ID_X1: case ID_X2: case ID_X3: case ID_X4: set_scale((int)(wp & 0xffff) - ID_X1 + 1); return 0;
        case ID_FULLSCREEN: set_fullscreen(!fullscreen); return 0;
        case ID_KEYS: MessageBoxA(h, keys_help, "Controls", MB_OK | MB_ICONINFORMATION); return 0;
        case ID_ABOUT:
            MessageBoxA(h, "V.Reader Emulator\n\nEmulates the VTech V.Reader (Nuvoton W55VA91, ARM926EJ-S) and runs the original firmware from VTech's GPL release:\nLinux 2.6.17, GNAND flash, Flash Lite player and the system menu.",
                        "About", MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        break;
    }
    return DefWindowProcA(h, m, wp, lp);
}

/* ---------------- file helpers ---------------- */
static int file_exists(const char *p) { return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

static int run_wait(char *cmdline, const char *cwd) {
    STARTUPINFOA si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    memset(&pi, 0, sizeof pi);
    if (!CreateProcessA(NULL, cmdline, NULL, NULL, 0, CREATE_NO_WINDOW, NULL, cwd, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}

static void set_title(const char *s) { SetWindowTextA(hwnd, s); }

/* find or obtain vreader_sd.bin */
static int locate_sd(char *out, int outlen) {
    static const char *names[] = {"vreader_sd.bin", "4d200110-83ad-4b20-abe0-45e8d576c0ca\\vreader_sd.bin", NULL};
    char p[1400];
    for (int i = 0; names[i]; i++) {
        vr_snprintf(p, sizeof p, "%s%s", exedir, names[i]);
        if (file_exists(p)) { vr_snprintf(out, outlen, "%s", p); return 0; }
        vr_snprintf(p, sizeof p, "%s%s", datadir, names[i]);
        if (file_exists(p)) { vr_snprintf(out, outlen, "%s", p); return 0; }
    }
    /* a .tar.gz next to the exe? unpack it with Windows' built-in tar.exe */
    static const char *tgz[] = {"vreader_sd.tar.gz", "4d200110-83ad-4b20-abe0-45e8d576c0ca\\vreader_sd.tar.gz", NULL};
    for (int i = 0; tgz[i]; i++) {
        vr_snprintf(p, sizeof p, "%s%s", exedir, tgz[i]);
        if (file_exists(p)) {
            char cmd[3000];
            set_title("V.Reader Emulator - unpacking vreader_sd.tar.gz ...");
            vr_snprintf(cmd, sizeof cmd, "tar.exe -xzf \"%s\"", p);
            run_wait(cmd, datadir);
            vr_snprintf(p, sizeof p, "%svreader_sd.bin", datadir);
            if (file_exists(p)) { vr_snprintf(out, outlen, "%s", p); return 0; }
        }
    }
    /* ask the user */
    char fn[1024] = "";
    OPENFILENAMEA o;
    memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o; o.hwndOwner = hwnd;
    o.lpstrFilter = "V.Reader SD image (vreader_sd.bin, vreader_sd.tar.gz)\0vreader_sd.bin;vreader_sd.tar.gz;*.bin;*.tar.gz\0All files\0*.*\0";
    o.lpstrFile = fn; o.nMaxFile = sizeof fn;
    o.lpstrTitle = "Select the V.Reader firmware SD image (vreader_sd.bin or vreader_sd.tar.gz)";
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameA(&o)) return -1;
    size_t l = strlen(fn);
    if (l > 7 && !strcasecmp(fn + l - 7, ".tar.gz")) {
        char cmd[3000];
        set_title("V.Reader Emulator - unpacking SD image ...");
        vr_snprintf(cmd, sizeof cmd, "tar.exe -xzf \"%s\"", fn);
        run_wait(cmd, datadir);
        vr_snprintf(p, sizeof p, "%svreader_sd.bin", datadir);
        if (!file_exists(p)) { MessageBoxA(hwnd, "Could not unpack the archive (tar.exe needs Windows 10 or newer).\nPlease extract vreader_sd.bin manually and select it.", "V.Reader Emulator", MB_OK | MB_ICONERROR); return -1; }
        vr_snprintf(out, outlen, "%s", p);
        return 0;
    }
    vr_snprintf(out, outlen, "%s", fn);
    return 0;
}

static int do_install(const char *sd) {
    char sdp[1400], err[600];
    if (!sd) {
        /* bundled firmware folder next to the exe (firmware\NAND1-1, NAND1-2, Loader\UniqueKey.bin) */
        char fw[1200], chk[1300];
        vr_snprintf(fw, sizeof fw, "%sfirmware", exedir);
        vr_snprintf(chk, sizeof chk, "%s\\nand1-1\\linux_kernel.bin", fw);
        if (file_exists(chk)) {
            set_title("V.Reader Emulator - installing firmware into virtual NAND ...");
            if (install_from_dir(fw, p_nand, p_key, p_kernel, err, sizeof err) == 0) return 0;
            MessageBoxA(hwnd, err, "Firmware install failed", MB_OK | MB_ICONERROR);
        }
        if (locate_sd(sdp, sizeof sdp)) return -1;
        sd = sdp;
    }
    set_title("V.Reader Emulator - installing firmware into virtual NAND ...");
    if (install_from_sd(sd, p_nand, p_key, p_kernel, err, sizeof err)) {
        MessageBoxA(hwnd, err, "Firmware install failed", MB_OK | MB_ICONERROR);
        return -1;
    }
    return 0;
}

static int boot(void) {
    char err[600];
    if (machine_boot(p_nand, p_key, p_kernel, err, sizeof err)) {
        MessageBoxA(hwnd, err, "V.Reader Emulator", MB_OK | MB_ICONERROR);
        return -1;
    }
    gpio_set_input(2, 0, 1);
    set_title("V.Reader Emulator");
    return 0;
}

/* ---------------- diagnostics watchdog ---------------- */
static volatile int main_alive;
static DWORD WINAPI watchdog(void *arg) {
    (void)arg;
    for (int i = 0; ; i++) {
        Sleep(2000);
        char b[200];
        vr_snprintf(b, sizeof b, "[wd] t=%ds guest pc=%08x cycles=%u Mcyc halted=%d irq=%d loop=%d\n", i * 2 + 2, cpu.cur_pc,
                    (unsigned)(cpu.cycles / 1000000), cpu.halted, cpu.irq_line, main_alive);
        main_alive = 0;
        if (i < 30 || i % 15 == 0) plat_log(b);
    }
    return 0;
}

/* ---------------- main ---------------- */
static int app_main(void) {
    QueryPerformanceFrequency(&qpf);
    timeBeginPeriod(1);
    GetModuleFileNameA(NULL, exedir, sizeof exedir);
    char *sl = strrchr(exedir, '\\');
    if (sl) sl[1] = 0; else strcpy(exedir, ".\\");
    vr_snprintf(datadir, sizeof datadir, "%svreader_data\\", exedir);
    CreateDirectoryA(datadir, NULL);
    {   char lp[1200]; vr_snprintf(lp, sizeof lp, "%slog.txt", datadir);
        logh = CreateFileA(lp, 0x40000000u, 1, NULL, 2, 0x80, NULL);
        if (logh == (HANDLE)(long long)-1) logh = NULL; }
    SetUnhandledExceptionFilter(crash_filter);
    LOG("V.Reader Emulator starting\n");
    vr_snprintf(p_nand, sizeof p_nand, "%snand.bin", datadir);
    vr_snprintf(p_key, sizeof p_key, "%skey.bin", datadir);
    vr_snprintf(p_kernel, sizeof p_kernel, "%skernel.bin", datadir);
    vr_snprintf(p_cartcfg, sizeof p_cartcfg, "%scartridge.txt", datadir);
    vr_snprintf(p_viewcfg, sizeof p_viewcfg, "%sview.txt", datadir);
    {   /* window size chosen last time (View > Size); 1x if never set */
        FILE *f = fopen(p_viewcfg, "rb");
        if (f) { char c = 0; if (fread(&c, 1, 1, f) == 1 && c >= '1' && c <= '4') scale = c - '0'; fclose(f); }
    }

    HINSTANCE hi = GetModuleHandleA(NULL);
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW; wc.lpfnWndProc = wndproc; wc.hInstance = hi;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW); wc.hIcon = LoadIconA(hi, (const char *)1);
    wc.lpszClassName = "VReaderEmu";
    RegisterClassA(&wc);

    hmenu = CreateMenu();
    HMENU fm = CreatePopupMenu();
    cartmenu = fm;
    AppendMenuA(fm, MF_STRING, ID_CART_IN, "&Insert cartridge...\tCtrl+O");
    AppendMenuA(fm, MF_STRING, ID_CART_OUT, "E&ject cartridge");
    AppendMenuA(fm, MF_SEPARATOR, 0, NULL);
    AppendMenuA(fm, MF_STRING, ID_RESET, "&Reset console");
    AppendMenuA(fm, MF_STRING, ID_PAUSE, "&Pause\tF11");
    AppendMenuA(fm, MF_SEPARATOR, 0, NULL);
    AppendMenuA(fm, MF_STRING, ID_REINSTALL, "Reinstall &firmware from SD image...");
    AppendMenuA(fm, MF_SEPARATOR, 0, NULL);
    AppendMenuA(fm, MF_STRING, ID_EXIT, "E&xit");
    AppendMenuA(hmenu, MF_POPUP, (unsigned long long)fm, "&Console");
    hview = CreatePopupMenu();
    AppendMenuA(hview, MF_STRING, ID_X1, "Size &1x");
    AppendMenuA(hview, MF_STRING, ID_X2, "Size &2x");
    AppendMenuA(hview, MF_STRING, ID_X3, "Size &3x");
    AppendMenuA(hview, MF_STRING, ID_X4, "Size &4x");
    AppendMenuA(hview, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hview, MF_STRING, ID_FULLSCREEN, "&Fullscreen\tAlt+Enter");
    AppendMenuA(hmenu, MF_POPUP, (unsigned long long)hview, "&View");
    HMENU hm = CreatePopupMenu();
    AppendMenuA(hm, MF_STRING, ID_KEYS, "&Controls...");
    AppendMenuA(hm, MF_STRING, ID_ABOUT, "&About...");
    AppendMenuA(hmenu, MF_POPUP, (unsigned long long)hm, "&Help");

    RECT r = {0, 0, LCD_W * scale, LCD_H * scale};
    AdjustWindowRect(&r, WIN_STYLE, 1);
    hwnd = CreateWindowExA(0, "VReaderEmu", "V.Reader Emulator", WIN_STYLE | WS_VISIBLE,
                           CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, hmenu, hi, NULL);
    set_scale(scale);
    UpdateWindow(hwnd);

    if (!file_exists(p_nand) || !file_exists(p_key) || !file_exists(p_kernel)) {
        MSG msg; while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        if (do_install(NULL)) return 1;
    }
    LOG("booting\n");
    if (boot()) return 1;
    {   /* cartridge: command line / drag-onto-exe argument, else the last one used */
        char arg[1024] = "";
        const char *cl = GetCommandLineA();
        if (*cl == '"') { cl++; while (*cl && *cl != '"') cl++; if (*cl) cl++; } else { while (*cl && *cl != ' ') cl++; }
        while (*cl == ' ') cl++;
        int n = 0;
        if (*cl == '"') { cl++; while (*cl && *cl != '"' && n < 1023) arg[n++] = *cl++; } else { while (*cl && n < 1023) arg[n++] = *cl++; }
        while (n > 0 && arg[n - 1] == ' ') n--;
        arg[n] = 0;
        if (!arg[0]) {
            FILE *f = fopen(p_cartcfg, "rb");
            if (f) { size_t r = fread(arg, 1, sizeof arg - 1, f); arg[r] = 0; fclose(f); }
        }
        if (arg[0] && file_exists(arg)) insert_cart(arg, 1);
        update_cart_menu();
        set_title("V.Reader Emulator");
    }
    DragAcceptFiles(hwnd, 1);
    LOG("boot ok, idle_pc=%08x\n", cpu.idle_pc);
    audio_init();
    LOG("audio ok\n");
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);

    running = 1;
    uint64_t last = plat_time_us(), last_frame = 0, last_save = last, fps_t = last;
    uint64_t emu_start_cycles = cpu.cycles;
    double debt = 0;
    while (running) {
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { running = 0; break; }
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (!running) break;
        main_alive++;
        uint64_t now = plat_time_us();
        uint64_t dt = now - last;
        last = now;
        if (dt > 100000) dt = 100000;
        if (!paused) {
            debt += (double)dt * CPU_HZ / 1e6 * (turbo ? 8.0 : 1.0);
            /* run in 4 ms chunks, never more than ~40 ms of host time per loop */
            uint64_t t0 = plat_time_us();
            while (debt > 0 && plat_time_us() - t0 < 40000) {
                uint64_t n = CPU_HZ / 250;
                emu_run_cycles(n);
                debt -= (double)n;
                audio_pump();
            }
            if (debt > CPU_HZ / 10) debt = CPU_HZ / 10;   /* host too slow: drop time */
        }
        audio_pump();
        if (now - last_frame >= 16000) {
            last_frame = now;
            render();
            HDC dc = GetDC(hwnd); paint(dc); ReleaseDC(hwnd, dc);
        }
        if (now - fps_t >= 1000000) {
            double speed = cpu.cycles >= emu_start_cycles ? (double)(cpu.cycles - emu_start_cycles) / CPU_HZ / ((now - fps_t) / 1e6) * 100.0 : 0;
            if (speed < 0 || speed > 10000) speed = 0;
            char t[128];
            vr_snprintf(t, sizeof t, "V.Reader Emulator - %d%%%s", (int)(speed + 0.5), paused ? " (paused)" : turbo ? " (fast forward)" : "");
            set_title(t);
            emu_start_cycles = cpu.cycles; fps_t = now;
        }
        if (now - last_save > 10000000) { nand_flush(); last_save = now; }
        if (debt <= 0 || paused) Sleep(1);
    }
    nand_flush();
    if (wave) { waveOutReset(wave); waveOutClose(wave); }
    return 0;
}

void WinMainCRTStartup(void) {
    ExitProcess((UINT)app_main());
}
