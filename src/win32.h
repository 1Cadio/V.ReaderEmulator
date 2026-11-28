/* Minimal hand-written Win32 API declarations (x64) - no SDK required */
#ifndef WIN32_MINI_H
#define WIN32_MINI_H
#define WINAPI __stdcall
typedef void *HANDLE, *HWND, *HINSTANCE, *HMENU, *HDC, *HICON, *HCURSOR, *HBRUSH, *HMODULE, *HWAVEOUT, *HGDIOBJ, *HFONT;
typedef unsigned int UINT;
typedef unsigned long DWORD;
typedef int BOOL;
typedef unsigned short WORD;
typedef unsigned char BYTE;
typedef long LONG;
typedef long long LONGLONG;
typedef unsigned long long WPARAM;
typedef long long LPARAM;
typedef long long LRESULT;
typedef LRESULT (WINAPI *WNDPROC)(HWND, UINT, WPARAM, LPARAM);

typedef struct { UINT style; WNDPROC lpfnWndProc; int cbClsExtra, cbWndExtra; HINSTANCE hInstance; HICON hIcon; HCURSOR hCursor; HBRUSH hbrBackground; const char *lpszMenuName; const char *lpszClassName; } WNDCLASSA;
typedef struct { LONG x, y; } POINT;
typedef struct { HWND hwnd; UINT message; WPARAM wParam; LPARAM lParam; DWORD time; POINT pt; DWORD lPrivate; } MSG;
typedef struct { LONG left, top, right, bottom; } RECT;
typedef struct { HDC hdc; BOOL fErase; RECT rcPaint; BOOL fRestore, fIncUpdate; BYTE rgbReserved[32]; } PAINTSTRUCT;
typedef struct { DWORD biSize; LONG biWidth, biHeight; WORD biPlanes, biBitCount; DWORD biCompression, biSizeImage; LONG biXPelsPerMeter, biYPelsPerMeter; DWORD biClrUsed, biClrImportant; } BITMAPINFOHEADER;
typedef struct { BITMAPINFOHEADER bmiHeader; DWORD bmiColors[3]; } BITMAPINFO;
typedef union { struct { DWORD LowPart; LONG HighPart; } s; LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { WORD wFormatTag, nChannels; DWORD nSamplesPerSec, nAvgBytesPerSec; WORD nBlockAlign, wBitsPerSample, cbSize; } WAVEFORMATEX;
typedef struct wavehdr_tag { char *lpData; DWORD dwBufferLength, dwBytesRecorded; unsigned long long dwUser; DWORD dwFlags, dwLoops; struct wavehdr_tag *lpNext; unsigned long long reserved; } WAVEHDR;
typedef struct { DWORD lStructSize; HWND hwndOwner; HINSTANCE hInstance; const char *lpstrFilter; char *lpstrCustomFilter; DWORD nMaxCustFilter, nFilterIndex; char *lpstrFile; DWORD nMaxFile; char *lpstrFileTitle; DWORD nMaxFileTitle; const char *lpstrInitialDir, *lpstrTitle; DWORD Flags; WORD nFileOffset, nFileExtension; const char *lpstrDefExt; LPARAM lCustData; void *lpfnHook; const char *lpTemplateName; void *pvReserved; DWORD dwReserved, FlagsEx; } OPENFILENAMEA;
typedef struct { DWORD cb; char *lpReserved, *lpDesktop, *lpTitle; DWORD dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags; WORD wShowWindow, cbReserved2; BYTE *lpReserved2; HANDLE hStdInput, hStdOutput, hStdError; } STARTUPINFOA;
typedef struct { HANDLE hProcess, hThread; DWORD dwProcessId, dwThreadId; } PROCESS_INFORMATION;

#define CS_HREDRAW 2
#define CS_VREDRAW 1
#define WS_OVERLAPPEDWINDOW 0x00CF0000
#define WS_VISIBLE 0x10000000
#define CW_USEDEFAULT ((int)0x80000000)
#define WM_DESTROY 0x0002
#define WM_SIZE 0x0005
#define WM_PAINT 0x000F
#define WM_CLOSE 0x0010
#define WM_QUIT 0x0012
#define WM_ERASEBKGND 0x0014
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_SYSKEYDOWN 0x0104
#define WM_SYSKEYUP 0x0105
#define WM_COMMAND 0x0111
#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_LBUTTONUP 0x0202
#define WM_KILLFOCUS 0x0008
#define PM_REMOVE 1
#define SW_SHOW 5
#define IDC_ARROW ((const char *)32512)
#define IDI_APPLICATION ((const char *)32512)
#define DIB_RGB_COLORS 0
#define SRCCOPY 0x00CC0020
#define BI_RGB 0
#define MB_OK 0
#define MB_ICONERROR 0x10
#define MB_ICONINFORMATION 0x40
#define MB_YESNO 4
#define MB_ICONQUESTION 0x20
#define IDYES 6
#define MF_STRING 0
#define MF_POPUP 0x10
#define MF_SEPARATOR 0x800
#define MF_CHECKED 8
#define MF_UNCHECKED 0
#define MF_BYCOMMAND 0
#define WAVE_MAPPER ((UINT)-1)
#define WAVE_FORMAT_PCM 1
#define WHDR_DONE 1
#define CALLBACK_NULL 0
#define OFN_FILEMUSTEXIST 0x1000
#define OFN_PATHMUSTEXIST 0x800
#define OFN_NOCHANGEDIR 8
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define CREATE_NO_WINDOW 0x08000000
#define INFINITE 0xFFFFFFFF
#define COLOR_WINDOW 5
#define HALFTONE 4
#define COLORONCOLOR 3
#define BLACK_BRUSH 4
#define SM_CXSCREEN 0
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_DELETE 0x2E
#define VK_ADD 0x6B
#define VK_SUBTRACT 0x6D
#define VK_F1 0x70
#define VK_OEM_PLUS 0xBB
#define VK_OEM_MINUS 0xBD
#define VK_OEM_PERIOD 0xBE

#define IMPORT __declspec(dllimport)
IMPORT HMODULE WINAPI GetModuleHandleA(const char *);
IMPORT DWORD WINAPI GetModuleFileNameA(HMODULE, char *, DWORD);
IMPORT void WINAPI ExitProcess(UINT);
IMPORT void WINAPI Sleep(DWORD);
IMPORT BOOL WINAPI QueryPerformanceCounter(LARGE_INTEGER *);
IMPORT BOOL WINAPI QueryPerformanceFrequency(LARGE_INTEGER *);
IMPORT void WINAPI OutputDebugStringA(const char *);
IMPORT DWORD WINAPI GetFileAttributesA(const char *);
IMPORT BOOL WINAPI CreateDirectoryA(const char *, void *);
IMPORT BOOL WINAPI DeleteFileA(const char *);
IMPORT BOOL WINAPI CreateProcessA(const char *, char *, void *, void *, BOOL, DWORD, void *, const char *, STARTUPINFOA *, PROCESS_INFORMATION *);
IMPORT DWORD WINAPI WaitForSingleObject(HANDLE, DWORD);
IMPORT BOOL WINAPI GetExitCodeProcess(HANDLE, DWORD *);
IMPORT BOOL WINAPI CloseHandle(HANDLE);
IMPORT char *WINAPI GetCommandLineA(void);
IMPORT DWORD WINAPI GetLastError(void);

IMPORT WORD WINAPI RegisterClassA(const WNDCLASSA *);
IMPORT HWND WINAPI CreateWindowExA(DWORD, const char *, const char *, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, void *);
IMPORT LRESULT WINAPI DefWindowProcA(HWND, UINT, WPARAM, LPARAM);
IMPORT BOOL WINAPI PeekMessageA(MSG *, HWND, UINT, UINT, UINT);
IMPORT BOOL WINAPI TranslateMessage(const MSG *);
IMPORT LRESULT WINAPI DispatchMessageA(const MSG *);
IMPORT void WINAPI PostQuitMessage(int);
IMPORT BOOL WINAPI ShowWindow(HWND, int);
IMPORT BOOL WINAPI UpdateWindow(HWND);
IMPORT BOOL WINAPI InvalidateRect(HWND, const RECT *, BOOL);
IMPORT HDC WINAPI GetDC(HWND);
IMPORT int WINAPI ReleaseDC(HWND, HDC);
IMPORT HDC WINAPI BeginPaint(HWND, PAINTSTRUCT *);
IMPORT BOOL WINAPI EndPaint(HWND, const PAINTSTRUCT *);
IMPORT BOOL WINAPI GetClientRect(HWND, RECT *);
IMPORT BOOL WINAPI AdjustWindowRect(RECT *, DWORD, BOOL);
IMPORT BOOL WINAPI SetWindowPos(HWND, HWND, int, int, int, int, UINT);
IMPORT BOOL WINAPI SetWindowTextA(HWND, const char *);
IMPORT int WINAPI MessageBoxA(HWND, const char *, const char *, UINT);
IMPORT HCURSOR WINAPI LoadCursorA(HINSTANCE, const char *);
IMPORT HICON WINAPI LoadIconA(HINSTANCE, const char *);
IMPORT HMENU WINAPI CreateMenu(void);
IMPORT HMENU WINAPI CreatePopupMenu(void);
IMPORT BOOL WINAPI AppendMenuA(HMENU, UINT, unsigned long long, const char *);
IMPORT BOOL WINAPI SetMenu(HWND, HMENU);
IMPORT DWORD WINAPI CheckMenuItem(HMENU, UINT, UINT);
IMPORT BOOL WINAPI DestroyWindow(HWND);
IMPORT int WINAPI FillRect(HDC, const RECT *, HBRUSH);
typedef struct { DWORD cbSize; RECT rcMonitor, rcWork; DWORD dwFlags; } MONITORINFO;
IMPORT LONG WINAPI SetWindowLongA(HWND, int, LONG);
IMPORT BOOL WINAPI GetWindowRect(HWND, RECT *);
IMPORT HANDLE WINAPI MonitorFromWindow(HWND, DWORD);
IMPORT BOOL WINAPI GetMonitorInfoA(HANDLE, MONITORINFO *);

IMPORT int WINAPI StretchDIBits(HDC, int, int, int, int, int, int, int, int, const void *, const BITMAPINFO *, UINT, DWORD);
IMPORT int WINAPI SetStretchBltMode(HDC, int);
IMPORT HGDIOBJ WINAPI GetStockObject(int);

IMPORT UINT WINAPI timeBeginPeriod(UINT);
IMPORT UINT WINAPI waveOutOpen(HWAVEOUT *, UINT, const WAVEFORMATEX *, unsigned long long, unsigned long long, DWORD);
IMPORT UINT WINAPI waveOutPrepareHeader(HWAVEOUT, WAVEHDR *, UINT);
IMPORT UINT WINAPI waveOutUnprepareHeader(HWAVEOUT, WAVEHDR *, UINT);
IMPORT UINT WINAPI waveOutWrite(HWAVEOUT, WAVEHDR *, UINT);
IMPORT UINT WINAPI waveOutReset(HWAVEOUT);
IMPORT UINT WINAPI waveOutClose(HWAVEOUT);

IMPORT BOOL WINAPI GetOpenFileNameA(OPENFILENAMEA *);
#endif
IMPORT HANDLE WINAPI CreateFileA(const char *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
IMPORT BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
IMPORT BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
IMPORT BOOL WINAPI SetFilePointerEx(HANDLE, LARGE_INTEGER, LARGE_INTEGER *, DWORD);
IMPORT BOOL WINAPI FlushFileBuffers(HANDLE);
typedef struct { DWORD ExceptionCode, ExceptionFlags; void *ExceptionRecord; void *ExceptionAddress; DWORD NumberParameters; unsigned long long ExceptionInformation[15]; } EXCEPTION_RECORD;
typedef struct { EXCEPTION_RECORD *ExceptionRecord; void *ContextRecord; } EXCEPTION_POINTERS;
typedef LONG (WINAPI *TOP_LEVEL_EXCEPTION_FILTER)(EXCEPTION_POINTERS *);
IMPORT TOP_LEVEL_EXCEPTION_FILTER WINAPI SetUnhandledExceptionFilter(TOP_LEVEL_EXCEPTION_FILTER);
typedef DWORD (WINAPI *THREAD_START)(void *);
IMPORT HANDLE WINAPI CreateThread(void *, size_t, THREAD_START, void *, DWORD, DWORD *);
#define WM_DROPFILES 0x0233
IMPORT void WINAPI DragAcceptFiles(HWND, BOOL);
IMPORT UINT WINAPI DragQueryFileA(HANDLE, UINT, char *, UINT);
IMPORT void WINAPI DragFinish(HANDLE);
typedef struct { DWORD dwFileAttributes; DWORD ftCreationTime[2], ftLastAccessTime[2], ftLastWriteTime[2]; DWORD nFileSizeHigh, nFileSizeLow, dwReserved0, dwReserved1; char cFileName[260]; char cAlternateFileName[14]; } WIN32_FIND_DATAA;
IMPORT HANDLE WINAPI FindFirstFileA(const char *, WIN32_FIND_DATAA *);
IMPORT BOOL WINAPI FindNextFileA(HANDLE, WIN32_FIND_DATAA *);
IMPORT BOOL WINAPI FindClose(HANDLE);
