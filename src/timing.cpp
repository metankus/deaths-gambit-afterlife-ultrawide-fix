// Debug only: how the game measures time.
//   [Debug] LogTiming=1  - log who reads delta_time / fps / current_time / get_timer etc.
//   [Debug] GameSpeed=N  - force game_set_speed(N) to see whether gameplay scales with FPS.
#include "hooks.h"
#include "log.h"
#include "ultrawide.h"
#include <windows.h>
#include <climits>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <utility>

int g_debugGameSpeed = 0;
bool g_debugLogTiming = false;

static HookEntry *hObjIndex, *hObjGetName, *hViewGetCam, *hCamGetX, *hCamGetY;
static HookEntry *hGameGetSpeed, *hGameSetSpeed, *hFps, *hFpsReal, *hDelta;
static std::map<std::pair<const char*, int>, unsigned> g_counts;
static std::map<int, std::string> g_names;
static DWORD g_lastDump = 0, g_lastCam = 0;
static unsigned g_frames = 0;
static double g_camX = 0, g_camY = 0;
static double g_lastDelta = -1;

static int ObjOf(void* self) {
    if (!self || !hObjIndex || !hObjIndex->origGet) return -1;
    RValue v = rv_real(-1);
    hObjIndex->origGet(self, INT_MIN, &v);
    return (int)rv_num(v);
}

static const char* ObjName(int i) {
    if (i < 0) return "-";
    auto it = g_names.find(i);
    if (it != g_names.end()) return it->second.c_str();
    std::string n = hObjGetName && hObjGetName->orig ? FormatRV(CallBuiltin(hObjGetName, { (double)i })) : "?";
    if (n.size() >= 2 && n.front() == '"') n = n.substr(1, n.size() - 2);
    return (g_names[i] = n).c_str();
}

static double GetVar(HookEntry* e) {
    RValue v = rv_real(-1);
    if (e && e->origGet) e->origGet(nullptr, INT_MIN, &v);
    return rv_num(v);
}

// x of the first obj_player instance, NAN when there is none.
static HookEntry *hObjExists, *hInstExists, *hVarInstGet;
static double PlayerX() {
    static int obj = -2;
    if (obj == -2) {
        obj = -1;
        for (int i = 0; i < 20000 && hObjExists && hObjExists->orig; i++) {
            if (CallBuiltinNum(hObjExists, { (double)i }) == 0) break;
            if (strcmp(ObjName(i), "obj_player") == 0) { obj = i; break; }
        }
    }
    if (obj < 0 || !hInstExists || !hInstExists->orig || !hVarInstGet || !hVarInstGet->orig) return NAN;
    if (CallBuiltinNum(hInstExists, { (double)obj }) == 0) return NAN;
    static RefString name = { "x", 1 << 28, 1 };
    RValue a[2] = { rv_real(obj), rv_real(0) };
    a[1].rstr = &name;
    a[1].kind = VALUE_STRING;
    RValue r = rv_real(NAN);
    hVarInstGet->orig(&r, nullptr, nullptr, 2, a);
    return rv_is_number(r) ? rv_num(r) : NAN;
}

static bool G_Count(HookEntry* e, void* self, int ai, RValue* out) {
    if (g_debugLogTiming) g_counts[{ e->name, ObjOf(self) }]++;
    bool ok = e->origGet(self, ai, out);
    if (e == hDelta) g_lastDelta = rv_num(*out);
    return ok;
}

static bool g_forcing = false; // F9 toggles between the game's speed and GameSpeed

static bool S_RoomSpeed(HookEntry* e, void* self, int ai, RValue* val) {
    static double last = -1;
    if (g_forcing) rv_set_real(*val, g_debugGameSpeed);
    double v = rv_num(*val);
    if (v != last) { LogLine("[time] %s = %g by %s", e->name, v, ObjName(ObjOf(self))); last = v; }
    return e->origSet ? e->origSet(self, ai, val) : false;
}

static void F_Count(HookEntry* e, RValue* r, void* self, void* other, int argc, RValue* args) {
    if (g_debugLogTiming) g_counts[{ e->name, ObjOf(self) }]++;
    if (e == hGameSetSpeed)
        LogLine("[time] game_set_speed(%s) by %s", FormatArgs(argc, args).c_str(), ObjName(ObjOf(self)));
    CallOrig(e, r, self, other, argc, args);
}

// Called once per frame (from the display_set_gui_size hook).
void TimingTick() {
    if (!g_debugLogTiming && !g_debugGameSpeed) return;
    g_frames++;
    static bool f9Was = false;
    bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (g_debugGameSpeed > 0 && f9 && !f9Was) {
        g_forcing = !g_forcing;
        LogLine("[time] F9: forcing speed %s", g_forcing ? "on" : "off");
        if (!g_forcing) CallBuiltin(hGameSetSpeed, { 60, 0 });
    }
    f9Was = f9;
    if (g_forcing && hGameGetSpeed && hGameGetSpeed->orig && hGameSetSpeed && hGameSetSpeed->orig) {
        double cur = CallBuiltinNum(hGameGetSpeed, { 0 });
        if (cur != g_debugGameSpeed) CallBuiltin(hGameSetSpeed, { (double)g_debugGameSpeed, 0 });
    }
    DWORD now = GetTickCount();
    if (!g_lastDump) { g_lastDump = g_lastCam = now; return; }

    if (now - g_lastCam >= 1000) {
        double secs = (now - g_lastCam) / 1000.0;
        double cam = CallBuiltinNum(hViewGetCam, { 0 });
        double x = CallBuiltinNum(hCamGetX, { cam }), y = CallBuiltinNum(hCamGetY, { cam });
        static double lastPx = NAN;
        double px = PlayerX();
        LogLine("[time] %u frames/%.2fs = %.1f fps (fps %g, fps_real %.0f, speed %g, delta_time %g), camera %.0f,%.0f (%+.0f px/s), player x %.1f (%+.1f px/s)",
            g_frames, secs, g_frames / secs, GetVar(hFps), GetVar(hFpsReal),
            hGameGetSpeed && hGameGetSpeed->orig ? CallBuiltinNum(hGameGetSpeed, { 0 }) : -1, g_lastDelta,
            x, y, (x - g_camX) / secs, px, (px - lastPx) / secs);
        lastPx = px;
        g_camX = x; g_camY = y;
        g_frames = 0;
        g_lastCam = now;
    }
    if (g_debugLogTiming && now - g_lastDump >= 4000) {
        double secs = (now - g_lastDump) / 1000.0;
        for (auto& kv : g_counts)
            LogLine("[time]   %-14s by %-28s %7.1f/s", kv.first.first, ObjName(kv.first.second), kv.second / secs);
        g_counts.clear();
        g_lastDump = now;
    }
}

void TimingRegister() {
    hObjIndex = FindOnly("object_index", true);
    hObjGetName = FindOnly("object_get_name");
    hObjExists = FindOnly("object_exists");
    hInstExists = FindOnly("instance_exists");
    hVarInstGet = FindOnly("variable_instance_get");
    hViewGetCam = FindOnly("view_get_camera");
    hCamGetX = FindOnly("camera_get_view_x");
    hCamGetY = FindOnly("camera_get_view_y");
    hGameGetSpeed = AddFunc("game_get_speed", F_Count);
    hGameSetSpeed = AddFunc("game_set_speed", F_Count);
    AddFunc("get_timer", F_Count);
    hDelta = AddVar("delta_time", G_Count, nullptr);
    hFps = AddVar("fps", G_Count, nullptr);
    hFpsReal = AddVar("fps_real", G_Count, nullptr);
    AddVar("current_time", G_Count, nullptr);
    AddVar("room_speed", G_Count, S_RoomSpeed);
    LogLine("[time] timing debug: log=%d forced speed=%d", g_debugLogTiming, g_debugGameSpeed);
}
