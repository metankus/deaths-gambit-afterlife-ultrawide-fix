// version.dll proxy: forwards every export to the real system version.dll.
#include <windows.h>
#include <intrin.h>

static HMODULE g_real = nullptr;
extern "C" FARPROC g_procs[17] = {};

static const char* const g_names[17] = {
    "GetFileVersionInfoA", "GetFileVersionInfoByHandle", "GetFileVersionInfoExA", "GetFileVersionInfoExW",
    "GetFileVersionInfoSizeA", "GetFileVersionInfoSizeExA", "GetFileVersionInfoSizeExW", "GetFileVersionInfoSizeW",
    "GetFileVersionInfoW", "VerFindFileA", "VerFindFileW", "VerInstallFileA", "VerInstallFileW",
    "VerLanguageNameA", "VerLanguageNameW", "VerQueryValueA", "VerQueryValueW",
};

void LoadRealVersionDll() {
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n > MAX_PATH - 20) return;
    lstrcatW(path, L"\\version.dll");
    HMODULE self = nullptr;
    g_real = LoadLibraryW(path);
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&g_procs, &self);
    if (g_real && g_real == self) { // Windows' developer setting DevOverrideEnable: the DLL of the game folder is taken even for a full path
        BYTE* params = *(BYTE**)((BYTE*)__readfsdword(0x30) + 0x10); // PEB -> ProcessParameters -> Flags
        DWORD& flags = *(DWORD*)(params + 8);
        const DWORD old = flags;
        flags &= ~0x1000u; // RTL_USER_PROC_DLL_REDIRECTION_LOCAL
        g_real = LoadLibraryW(path);
        flags = old;
        if (g_real == self) { g_real = nullptr; return; } // no version functions rather than an endless loop
    }
    if (!g_real) return;
    for (int i = 0; i < 17; i++) g_procs[i] = GetProcAddress(g_real, g_names[i]);
}

#define STUB(i, name) \
    extern "C" __declspec(naked) void Proxy_##name() { __asm { jmp dword ptr [g_procs + (i) * 4] } }

STUB(0, GetFileVersionInfoA)
STUB(1, GetFileVersionInfoByHandle)
STUB(2, GetFileVersionInfoExA)
STUB(3, GetFileVersionInfoExW)
STUB(4, GetFileVersionInfoSizeA)
STUB(5, GetFileVersionInfoSizeExA)
STUB(6, GetFileVersionInfoSizeExW)
STUB(7, GetFileVersionInfoSizeW)
STUB(8, GetFileVersionInfoW)
STUB(9, VerFindFileA)
STUB(10, VerFindFileW)
STUB(11, VerInstallFileA)
STUB(12, VerInstallFileW)
STUB(13, VerLanguageNameA)
STUB(14, VerLanguageNameW)
STUB(15, VerQueryValueA)
STUB(16, VerQueryValueW)
