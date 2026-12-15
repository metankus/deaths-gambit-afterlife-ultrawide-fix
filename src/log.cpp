#include "log.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <share.h>

static FILE* g_file = nullptr;
static CRITICAL_SECTION g_cs;
static bool g_csInit = false;
static DWORD g_t0 = 0;

bool LogOpen(const wchar_t* path) {
    if (!g_csInit) { InitializeCriticalSection(&g_cs); g_csInit = true; }
    g_file = _wfsopen(path, L"w", _SH_DENYWR);
    g_t0 = GetTickCount();
    return g_file != nullptr;
}

void LogLine(const char* fmt, ...) {
    if (!g_file) return;
    EnterCriticalSection(&g_cs);
    fprintf(g_file, "%8.3f ", (GetTickCount() - g_t0) / 1000.0);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_file, fmt, ap);
    va_end(ap);
    fputc('\n', g_file);
    fflush(g_file);
    LeaveCriticalSection(&g_cs);
}

void LogClose() {
    if (!g_file) return;
    EnterCriticalSection(&g_cs);
    fclose(g_file);
    g_file = nullptr;
    LeaveCriticalSection(&g_cs);
}
