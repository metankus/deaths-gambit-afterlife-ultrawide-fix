#include "hooks.h"
#include "log.h"
#include "ultrawide.h"
#include <windows.h>
#include <dbghelp.h>
#include <string>

void LoadRealVersionDll();
void DumpCallSummary();

Config g_cfg;
static wchar_t g_gameDir[MAX_PATH];

static HookEntry* hRoomVar = nullptr;
static HookEntry* hRoomGetName = nullptr;

std::string CurrentRoomName() {
    static double lastRoom = -12345;
    static std::string lastName = "?";
    if (!hRoomVar || !hRoomVar->origGet || !hRoomGetName || !hRoomGetName->orig) return "?";
    RValue r = rv_real(-1);
    hRoomVar->origGet(nullptr, (int)0x80000000, &r);
    double room = rv_num(r);
    if (room == lastRoom) return lastName;
    lastRoom = room;
    RValue name = CallBuiltin(hRoomGetName, { room });
    lastName = FormatRV(name);
    if (lastName.size() >= 2 && lastName.front() == '"') lastName = lastName.substr(1, lastName.size() - 2);
    return lastName;
}

static void RegisterLogHooks() {
    const char* rare[] = {
        "window_set_size", "window_set_fullscreen", "window_set_position", "window_set_rectangle", "window_center",
        "window_set_min_width", "window_set_min_height", "window_set_max_width", "window_set_max_height",
        "window_set_showborder", "window_set_sizeable",
        "display_set_gui_size", "display_set_gui_maximize", "display_set_gui_maximise", "display_reset",
        "surface_resize", "application_surface_draw_enable", "application_surface_enable",
        "camera_create", "camera_create_view", "camera_destroy", "camera_set_default", "camera_set_view_size",
        "camera_set_view_border", "camera_set_view_target", "camera_set_proj_mat", "camera_set_update_script",
        "camera_set_begin_script", "camera_set_end_script", "camera_set_view_speed", "camera_set_view_angle",
        "view_set_camera", "view_set_visible", "view_set_wport", "view_set_hport", "view_set_xport", "view_set_yport",
        "view_set_surface_id", "room_set_viewport", "room_set_view_enabled", "room_set_camera", "room_set_width",
        "room_set_height", "matrix_build_projection_ortho", "room_goto", "room_goto_next", "room_goto_previous",
        "room_restart", "game_restart", "surface_create", "surface_create_ext",
        "window_mouse_set", "display_mouse_set", "window_set_cursor",
    };
    const char* freq[] = {
        "camera_set_view_pos", "camera_get_view_x", "camera_get_view_y", "camera_get_view_width",
        "camera_get_view_height", "view_get_camera", "view_get_wport", "view_get_hport", "view_get_xport",
        "view_get_yport", "display_get_gui_width", "display_get_gui_height", "display_get_width", "display_get_height",
        "window_get_width", "window_get_height", "window_get_fullscreen", "surface_get_width", "surface_get_height",
        "camera_get_active", "camera_apply", "camera_set_view_mat", "draw_surface", "draw_surface_ext",
        "draw_surface_stretched", "draw_surface_stretched_ext", "draw_surface_part", "draw_surface_part_ext",
        "draw_surface_general", "draw_surface_tiled", "draw_surface_tiled_ext", "application_surface_is_enabled",
        "window_mouse_get_x", "window_mouse_get_y", "device_mouse_x_to_gui", "device_mouse_y_to_gui",
        "display_get_dpi_x", "window_get_x", "window_get_y",
    };
    const char* noisy[] = {
        "draw_rectangle", "draw_rectangle_colour", "draw_rectangle_color", "draw_sprite_stretched",
        "draw_sprite_stretched_ext", "draw_sprite_tiled", "draw_sprite_tiled_ext", "draw_clear", "draw_clear_alpha",
        "surface_set_target", "surface_reset_target", "shader_set_uniform_f", "gpu_set_scissor",
        "draw_sprite_ext", "draw_sprite_part_ext", "draw_sprite", "draw_sprite_part", "draw_sprite_general",
        "draw_sprite_pos", "sprite_create_from_surface", "surface_copy", "surface_copy_part", "texture_set_stage",
        "shader_set", "vertex_submit", "draw_primitive_begin_texture", "draw_set_alpha", "gpu_set_blendmode",
        "draw_text", "draw_text_transformed", "draw_text_ext_transformed", "matrix_set",
    };
    for (auto n : rare) AddFunc(n, nullptr, LOG_RARE);
    for (auto n : freq) AddFunc(n, nullptr, LOG_FREQ);
    for (auto n : noisy) AddFunc(n, nullptr, LOG_NOISY);
    const char* vars[] = {
        "view_xview", "view_yview", "view_wview", "view_hview", "view_xport", "view_yport", "view_wport",
        "view_hport", "view_camera", "view_enabled", "view_visible", "view_surface_id", "application_surface",
    };
    for (auto n : vars) AddVar(n, nullptr, nullptr, LOG_FREQ);
}

// Debug only ([Debug] NoGamepad=1): hide connected gamepads so scripted keyboard input
// reaches gameplay during automated tests.
static void H_NoPad(HookEntry*, RValue* r, void*, void*, int, RValue*) { rv_set_real(*r, 0); }
static bool g_noPad = false;

static wchar_t g_iniPath[MAX_PATH];
static FILETIME g_iniTime;

static FILETIME IniWriteTime() {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(g_iniPath, GetFileExInfoStandard, &fa)) return fa.ftLastWriteTime;
    return FILETIME{};
}

const char* HudModeName() { return g_cfg.hudPos >= 1 ? "edges" : g_cfg.hudPos > 0 ? "between" : "center"; }

// Hud and HudAspect, the settings that may change while the game runs.
static void ReadHudConfig() {
    const wchar_t* ini = g_iniPath;
    wchar_t buf[64];
    GetPrivateProfileStringW(L"Ultrawide", L"Hud", L"between", buf, 64, ini);
    // Hud: center | between (default) | edges
    if (_wcsicmp(buf, L"center") == 0 || _wcsicmp(buf, L"centre") == 0 || wcscmp(buf, L"0") == 0) g_cfg.hudPos = 0;
    else if (_wcsicmp(buf, L"edges") == 0 || _wcsicmp(buf, L"edge") == 0 || wcscmp(buf, L"1") == 0) g_cfg.hudPos = 1;
    else g_cfg.hudPos = 0.5;
    // HudAspect: "21:9", "2.39" or empty/0 for the whole screen width.
    GetPrivateProfileStringW(L"Ultrawide", L"HudAspect", L"0", buf, 64, ini);
    double a = 0, b = 0;
    if (swscanf(buf, L"%lf:%lf", &a, &b) == 2 && b > 0) g_cfg.hudAspect = a / b;
    else if (swscanf(buf, L"%lf", &a) == 1 && a > 0) g_cfg.hudAspect = a;
    else g_cfg.hudAspect = 0;
}

static void ReadConfig() {
    lstrcpyW(g_iniPath, g_gameDir);
    lstrcatW(g_iniPath, L"ultrawide.ini");
    const wchar_t* ini = g_iniPath;
    g_iniTime = IniWriteTime();
    g_cfg.enabled = GetPrivateProfileIntW(L"Ultrawide", L"Enabled", 1, ini) != 0;
    g_cfg.logCalls = GetPrivateProfileIntW(L"Debug", L"LogCalls", 0, ini) != 0;
    g_cfg.log = GetPrivateProfileIntW(L"Debug", L"Log", 1, ini) != 0;
    g_cfg.debug = GetPrivateProfileIntW(L"Debug", L"Debug", 0, ini) != 0;
    g_cfg.fakePad = g_cfg.debug && GetPrivateProfileIntW(L"Debug", L"FakePad", 0, ini) != 0;
    g_noPad = GetPrivateProfileIntW(L"Debug", L"NoGamepad", 0, ini) != 0;
    g_cfg.logHud = GetPrivateProfileIntW(L"Debug", L"LogHud", 0, ini) != 0;
    g_debugLogTiming = GetPrivateProfileIntW(L"Debug", L"LogTiming", 0, ini) != 0;
    g_debugGameSpeed = GetPrivateProfileIntW(L"Debug", L"GameSpeed", 0, ini);
    g_cfg.census = g_cfg.debug && GetPrivateProfileIntW(L"Debug", L"Census", 0, ini) != 0;
    wchar_t buf[1024];
    GetPrivateProfileStringW(L"Ultrawide", L"Dialogues", L"pillarbox", buf, 64, ini);
    g_cfg.dialoguePillarbox = _wcsicmp(buf, L"wide") != 0;
    g_cfg.warpTo.clear();
    g_cfg.deactivate.clear();
    g_cfg.spawn.clear();
    g_cfg.kill.clear();
    g_cfg.simulate.clear();
    g_cfg.pillarboxObjects.clear();
    g_cfg.warpRoom = g_cfg.debug ? GetPrivateProfileIntW(L"Debug", L"WarpRoom", -1, ini) : -1;
    g_cfg.camTrace = g_cfg.debug ? GetPrivateProfileIntW(L"Debug", L"CamTrace", 0, ini) : 0;
    if (g_cfg.debug) {
        GetPrivateProfileStringW(L"Debug", L"WarpTo", L"", buf, 1024, ini);
        for (const wchar_t* p = buf; *p; p++) g_cfg.warpTo += (char)*p;
        GetPrivateProfileStringW(L"Debug", L"Deactivate", L"", buf, 1024, ini);
        for (const wchar_t* p = buf; *p; p++) g_cfg.deactivate += (char)*p;
        GetPrivateProfileStringW(L"Debug", L"Simulate", L"", buf, 1024, ini);
        for (const wchar_t* p = buf; *p; p++) g_cfg.simulate += (char)*p;
        GetPrivateProfileStringW(L"Debug", L"Spawn", L"", buf, 1024, ini);
        for (const wchar_t* p = buf; *p; p++) g_cfg.spawn += (char)*p;
        GetPrivateProfileStringW(L"Debug", L"Kill", L"", buf, 1024, ini);
        for (const wchar_t* p = buf; *p; p++) g_cfg.kill += (char)*p;
    }
    GetPrivateProfileStringW(L"Debug", L"PillarboxObjects", L"", buf, 1024, ini);
    for (const wchar_t* p = buf; *p; p++) g_cfg.pillarboxObjects += (char)*p;
    ReadHudConfig();
}

void ConfigPoll() {
    static DWORD next = 0;
    DWORD now = GetTickCount();
    if ((int)(now - next) < 0) return;
    next = now + 2000;
    FILETIME t = IniWriteTime();
    if (CompareFileTime(&t, &g_iniTime) == 0) return;
    g_iniTime = t;
    ReadHudConfig();
    LogLine("ultrawide.ini reloaded: hud %s (aspect %g)", HudModeName(), g_cfg.hudAspect);
}

// Enabled=0 with debug tools (GameSpeed / LogTiming / FakePad): a bare per-frame tick that
// changes nothing on screen, so the vanilla game can be measured (uncapped FPS), driven with
// the virtual pad and followed by the test scripts (room lines).
static void BareRoomCheck() {
    static double lastRoom = -1;
    RValue v = rv_real(-1);
    if (hRoomVar && hRoomVar->origGet) hRoomVar->origGet(nullptr, (int)0x80000000, &v);
    if (rv_num(v) != lastRoom) { lastRoom = rv_num(v); LogLine("[uw] room %g (mod off)", lastRoom); }
}

static void H_BareRoom(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    BareRoomCheck(); // the intro and title rooms have no GUI tick yet
    CallOrig(e, r, s, o, argc, a);
}

static void H_BareTick(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    BareRoomCheck();
    TimingTick();
    if (g_cfg.fakePad) FakePadFrame();
    CallOrig(e, r, s, o, argc, a);
}

// Init only inside the game exe (other programs may load a version.dll from this folder too) and
// only once per process.
static bool HostOk() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t* n = wcsrchr(exe, L'\\');
    n = n ? n + 1 : exe;
    if (_wcsicmp(n, L"deathsgambit397.exe") != 0) return false;
    wchar_t name[64];
    wsprintfW(name, L"Local\\DeathsGambitUltrawide_%lu", GetCurrentProcessId());
    HANDLE m = CreateMutexW(nullptr, FALSE, name);
    return !(m && GetLastError() == ERROR_ALREADY_EXISTS);
}

// Files the mod writes (log, crash dump) go to the game folder, or to
// %LOCALAPPDATA%\DeathsGambitUltrawide when that is not writable.
static wchar_t g_outDir[MAX_PATH];
static bool g_outFallback = false;
static void UseFallbackDir() {
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", g_outDir, MAX_PATH - 40);
    if (!n || n >= MAX_PATH - 40) { g_outDir[0] = 0; return; }
    lstrcatW(g_outDir, L"\\DeathsGambitUltrawide");
    CreateDirectoryW(g_outDir, nullptr);
    lstrcatW(g_outDir, L"\\");
    g_outFallback = true;
}

// Crash dump: any crash of the game process leaves ultrawide_crash.dmp and a log line, then the
// game's own handling continues (previous filter).
static LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
static LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    static volatile LONG once = 0;
    if (InterlockedExchange(&once, 1) == 0) {
        void* addr = ep->ExceptionRecord->ExceptionAddress;
        HMODULE m = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &m);
        wchar_t mod[MAX_PATH] = L"?";
        if (m) GetModuleFileNameW(m, mod, MAX_PATH);
        const wchar_t* mn = wcsrchr(mod, L'\\');
        LogLine("[crash] exception %08X at %p (%ls+%X), writing ultrawide_crash.dmp", ep->ExceptionRecord->ExceptionCode, addr,
            mn ? mn + 1 : mod, (unsigned)((uintptr_t)addr - (uintptr_t)m));
        typedef BOOL(WINAPI* TDump)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
            PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
        HMODULE dh = LoadLibraryW(L"dbghelp.dll");
        TDump dump = dh ? (TDump)GetProcAddress(dh, "MiniDumpWriteDump") : nullptr;
        wchar_t path[MAX_PATH];
        lstrcpyW(path, g_outDir);
        lstrcatW(path, L"ultrawide_crash.dmp");
        HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (dump && f != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION mei = { GetCurrentThreadId(), ep, FALSE };
            BOOL ok = dump(GetCurrentProcess(), GetCurrentProcessId(), f, MiniDumpNormal, &mei, nullptr, nullptr);
            LogLine("[crash] dump %s", ok ? "written" : "failed");
        }
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    }
    return g_prevFilter ? g_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

// The runner (and overlays) install their own filter after start-up: re-arm ours on room changes,
// chaining to whatever was there.
void CrashFilterRearm() {
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(CrashFilter);
    if (prev != CrashFilter) {
        g_prevFilter = prev;
        static int n = 0;
        if (n++ < 4) LogLine("crash handler re-armed (replaced %p)", (void*)prev);
    }
}

// [Debug] the game's own show_debug_message output in the mod log (capped).
static void H_DebugMsg(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    static int n = 0;
    if (argc >= 1 && n < 2000) { n++; LogLine("[game] %s", FormatRV(a[0]).c_str()); }
    CallOrig(e, r, s, o, argc, a);
}

static void Init() {
    GetModuleFileNameW(nullptr, g_gameDir, MAX_PATH);
    wchar_t* slash = wcsrchr(g_gameDir, L'\\');
    if (slash) slash[1] = 0;
    ReadConfig();
    lstrcpyW(g_outDir, g_gameDir);
    bool simReadOnly = SimHas("readonly");
    if (g_cfg.log || g_cfg.logCalls) {
        wchar_t logPath[MAX_PATH];
        lstrcpyW(logPath, g_gameDir);
        lstrcatW(logPath, L"ultrawide_log.txt");
        // Keep the previous session's log (a relaunch overwrote the 12-15 Gaian fight log).
        wchar_t prevPath[MAX_PATH];
        lstrcpyW(prevPath, g_gameDir);
        lstrcatW(prevPath, L"ultrawide_log_prev.txt");
        if (!simReadOnly) MoveFileExW(logPath, prevPath, MOVEFILE_REPLACE_EXISTING);
        if (simReadOnly || !LogOpen(logPath)) {
            UseFallbackDir();
            lstrcpyW(logPath, g_outDir);
            lstrcatW(logPath, L"ultrawide_log.txt");
            LogOpen(logPath);
        }
    }
    LogLine("Death's Gambit: Afterlife ultrawide fix v" UW_VERSION ", enabled=%d debug=%d", g_cfg.enabled, g_cfg.debug);
    {
        auto* dos = (IMAGE_DOS_HEADER*)GetModuleHandleW(nullptr);
        auto* nt = (IMAGE_NT_HEADERS*)((BYTE*)dos + dos->e_lfanew);
        LogLine("host deathsgambit397.exe pid %lu, exe timestamp %08X, screen %dx%d%s", GetCurrentProcessId(),
            nt->FileHeader.TimeDateStamp, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
            g_outFallback ? ", files in %LOCALAPPDATA%\\DeathsGambitUltrawide (game folder not writable)" : "");
    }
    if (g_cfg.debug) {
        static std::string missName;
        std::string list = g_cfg.simulate + ",";
        for (size_t p = 0, q; (q = list.find(',', p)) != std::string::npos; p = q + 1)
            if (list.compare(p, 5, "miss:") == 0 && list.substr(p, q - p) != "miss:fastpaths") missName = list.substr(p + 5, q - p - 5);
        if (!missName.empty()) g_simMissName = missName.c_str();
    }
    g_prevFilter = SetUnhandledExceptionFilter(CrashFilter);
    if (!InitModule()) { LogLine("module sections not found, mod disabled"); return; }

    hRoomVar = FindOnly("room", true);
    hRoomGetName = FindOnly("room_get_name");
    if (g_cfg.enabled) UltrawideRegister();
    if (g_cfg.logCalls) RegisterLogHooks();
    if (g_debugLogTiming || g_debugGameSpeed > 0) TimingRegister();
    if (g_cfg.enabled && g_cfg.debug) AuditRegister();
    if (g_cfg.debug) AddFunc("show_debug_message", H_DebugMsg);
    if (!g_cfg.enabled && (g_debugLogTiming || g_debugGameSpeed > 0 || g_cfg.fakePad)) {
        AddFunc("display_set_gui_size", H_BareTick);
        AddFunc("view_get_camera", H_BareRoom);
        if (g_cfg.fakePad) FakePadRegister();
    }
    if (g_noPad && !g_cfg.fakePad) {
        AddFunc("gamepad_is_connected", H_NoPad);
        AddFunc("gamepad_get_device_count", H_NoPad);
        LogLine("debug: gamepads hidden");
    }

    DWORD t = GetTickCount();
    int n = InstallHooks();
    LogLine("resolved %d/%u builtins in %u ms", n, (unsigned)g_hooks.size(), GetTickCount() - t);
    if (g_cfg.enabled) UltrawidePostInstall();
    if (g_cfg.logCalls) { InitSymbols(); g_logCalls = true; }
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        LoadRealVersionDll();
        if (HostOk()) Init();
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_logCalls) DumpCallSummary();
        LogClose();
    }
    return TRUE;
}
