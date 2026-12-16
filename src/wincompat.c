/* Windows (MinGW-w64) compatibility - see wincompat.h. Built into mw2 only on Windows. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* system() replacement: run the command line directly (no cmd.exe, no console window) and wait for it.
 * Returns the program's exit code, or -1 if it could not be started. The child inherits this process's
 * environment, which is how the shell passes the simulation its paths. */
int mw2_system(const char *cmdline)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = (DWORD)-1;
    char *line;
    size_t n;
    if (!cmdline) return 1;   /* "is a command processor available" */
    n = strlen(cmdline) + 1;
    if (!(line = (char *)malloc(n))) return -1;
    memcpy(line, cmdline, n);   /* CreateProcessA may write to its command line */
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    memset(&pi, 0, sizeof pi);
    if (!CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "mw2_system: could not start %s (error %lu)\n", cmdline, (unsigned long)GetLastError());
        free(line);
        return -1;
    }
    free(line);
    WaitForSingleObject(pi.hProcess, INFINITE);
    if (!GetExitCodeProcess(pi.hProcess, &code)) code = (DWORD)-1;
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}

FILE *mw2_fmemopen(void *buf, size_t size, const char *mode)
{
    char dir[MAX_PATH], path[MAX_PATH];
    FILE *f;
    (void)mode;   /* only "r" is used */
    if (!GetTempPathA(sizeof dir, dir) || !GetTempFileNameA(dir, "mw2", 0, path)) return NULL;
    if (!(f = fopen(path, "w+bTD"))) return NULL;   /* T: keep in cache, D: delete on close */
    if (size && fwrite(buf, 1, size, f) != size) { fclose(f); return NULL; }
    rewind(f);
    return f;
}

void mw2_exe_path(char *out, size_t n)
{
    DWORD k = GetModuleFileNameA(NULL, out, (DWORD)n);
    if (k == 0 || k >= n) { if (n) out[0] = 0; }
}

int mw2_pick_folder(const char *title, char *out, size_t n)
{
    BROWSEINFOW bi;
    LPITEMIDLIST pidl;
    WCHAR wt[256], wp[MAX_PATH];
    BOOL lost = FALSE;
    int r = 0;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);   /* BIF_NEWDIALOGSTYLE needs COM */
    if (!MultiByteToWideChar(CP_ACP, 0, title, -1, wt, 256)) wt[0] = 0;
    memset(&bi, 0, sizeof bi);
    bi.lpszTitle = wt;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    if ((pidl = SHBrowseForFolderW(&bi))) {
        if (SHGetPathFromIDListW(pidl, wp) && WideCharToMultiByte(CP_ACP, 0, wp, -1, out, (int)n, NULL, &lost) > 0 && !lost) r = 1;
        CoTaskMemFree(pidl);
    }
    if (SUCCEEDED(hr)) CoUninitialize();
    return r;
}

int mw2_pick_disc_image(char *out, size_t n)
{
    WCHAR path[MAX_PATH] = L"";
    OPENFILENAMEW dialog = {0};
    dialog.lStructSize = sizeof dialog;
    dialog.lpstrTitle = L"Select your MechWarrior 2 disc image";
    dialog.lpstrFilter = L"Disc images (*.cue, *.bin, *.iso)\0*.cue;*.bin;*.iso\0";
    dialog.lpstrFile = path;
    dialog.nMaxFile = MAX_PATH;
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog)) return CommDlgExtendedError() ? -1 : 0;
    BOOL lost = FALSE;
    return WideCharToMultiByte(CP_ACP, 0, path, -1, out, (int)n, NULL, &lost) > 0 && !lost ? 1 : -1;
}

#ifdef MW2_LEGACY_XP
/* ---- the legacy build (Windows XP SP3): calls whose usual implementations need Windows Vista */
int mw2_setenv(const char *k, const char *v, int overwrite)
{
    size_t n;
    char *kv;
    int r;
    if (!overwrite && getenv(k)) return 0;
    n = strlen(k) + strlen(v ? v : "") + 2;
    if (!(kv = (char *)malloc(n))) return -1;
    snprintf(kv, n, "%s=%s", k, v ? v : "");
    r = _putenv(kv) == 0 ? 0 : -1;   /* (MSVCRT copies the string; an empty value removes the variable) */
    free(kv);
    return r;
}

/* The MinGW-w64 GCC 13 runtime's thread primitives (libgcc gthr-win32.o: once, mutexes) and C++ static-initialisation
 * guards (libstdc++ guard.o -> gthr-win32-cond.o) import GetThreadId and the condition-variable calls, Vista's. The
 * MT-32 emulator's C++ needs only these: defined here with Windows 2000 / XP calls, the linker takes them instead of
 * the archives' (the layouts: GCC 13's bits/gthr-default.h - a mutex is a CRITICAL_SECTION, once is {done, started}) */
typedef struct { int done; long started; } mw2_gthread_once;
int __gthr_win32_once(mw2_gthread_once *o, void (*f)(void));
int __gthr_win32_once(mw2_gthread_once *o, void (*f)(void))
{
    if (!o || !f) return 22;   /* EINVAL */
    if (!o->done) {
        if (InterlockedIncrement(&o->started) == 0) { f(); o->done = 1; }
        else while (!o->done) Sleep(0);   /* (another thread runs it) */
    }
    return 0;
}
void __gthr_win32_mutex_init_function(CRITICAL_SECTION *m);
void __gthr_win32_mutex_destroy(CRITICAL_SECTION *m);
int __gthr_win32_mutex_lock(CRITICAL_SECTION *m);
int __gthr_win32_mutex_unlock(CRITICAL_SECTION *m);
void __gthr_win32_mutex_init_function(CRITICAL_SECTION *m) { InitializeCriticalSection(m); }
void __gthr_win32_mutex_destroy(CRITICAL_SECTION *m) { DeleteCriticalSection(m); }
int __gthr_win32_mutex_lock(CRITICAL_SECTION *m) { EnterCriticalSection(m); return 0; }
int __gthr_win32_mutex_unlock(CRITICAL_SECTION *m) { LeaveCriticalSection(m); return 0; }

/* the Itanium C++ ABI's guards for function-local statics (the first byte set: initialised), under one recursive lock */
static CRITICAL_SECTION g_guard_cs;
static volatile LONG g_guard_state;   /* 0 none, 1 being made, 2 ready */
static void guard_lock(void)
{
    if (g_guard_state != 2) {
        if (InterlockedCompareExchange(&g_guard_state, 1, 0) == 0) { InitializeCriticalSection(&g_guard_cs); InterlockedExchange(&g_guard_state, 2); }
        else while (g_guard_state != 2) Sleep(0);
    }
    EnterCriticalSection(&g_guard_cs);
}
int __cxa_guard_acquire(long long *g);
void __cxa_guard_release(long long *g);
void __cxa_guard_abort(long long *g);
int __cxa_guard_acquire(long long *g)
{
    if (*(volatile char *)g) return 0;
    guard_lock();
    if (*(volatile char *)g) { LeaveCriticalSection(&g_guard_cs); return 0; }
    return 1;   /* (the lock held until release / abort) */
}
void __cxa_guard_release(long long *g) { *(volatile char *)g = 1; LeaveCriticalSection(&g_guard_cs); }
void __cxa_guard_abort(long long *g) { (void)g; LeaveCriticalSection(&g_guard_cs); }
#endif
#else
typedef int mw2_wincompat_unused;   /* ISO C: a translation unit must not be empty */
#endif
