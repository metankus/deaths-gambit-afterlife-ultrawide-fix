// Debug audit for the usual ultrawide problems ([Debug] Debug=1, off in the release ini).
// Everything goes to ultrawide_log.txt:
//   * the time the mod spends per frame (exclusive of the game's own work) and hooked calls,
//   * GUI elements drawn outside the centred 16:9 area that now show in the side margins
//     (off-screen "parked" panels, slide-ins),
//   * world draws sized for the 16:9 view that end inside the wide view (camera overlays),
//   * instance (de)activation regions (enemies frozen or missing at the wide edges),
//   * F8 cycles test window shapes: 32:9 window, 2560x1080 window, 1920x1080 window (16:9,
//     mod inactive), back to fullscreen.
// Findings come from ultrawide.cpp through AuditFinding(); each (kind, object, sprite,
// function) is logged once per room with its extent, then counted.
#include "ultrawide.h"
#include "hooks.h"
#include "log.h"
#include <windows.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <tuple>

static HookEntry *hDispW, *hDispH, *hWinFull, *hWinSetFull, *hWinSetSize, *hWinCenter, *hWinW, *hWinH;
static HookEntry* hSprName;
static HookEntry* hObjIndexA;

struct Finding { unsigned n = 0; double l = 1e9, r = -1e9, a0 = 1e9, a1 = -1e9; };
static std::map<std::tuple<std::string, int, int, std::string>, Finding> g_found;
static std::string g_room = "?";

static std::string SpriteName(int spr) {
    if (spr < 0 || !hSprName || !hSprName->orig) return "-";
    std::string s = FormatRV(CallBuiltin(hSprName, { (double)spr }));
    if (s.size() >= 2 && s.front() == '"') s = s.substr(1, s.size() - 2);
    return s;
}

void AuditFinding(const char* kind, int obj, int spr, const char* fn, double l, double r, double a, double b) {
    Finding& f = g_found[{ kind, obj, spr, fn }];
    if (f.n++ == 0)
        LogLine("[audit] %s: %s sprite %s via %s, x %.1f..%.1f (%.1f, %.1f) in %s", kind, ObjectNameOf(obj),
            SpriteName(spr).c_str(), fn, l, r, a, b, g_room.c_str());
    f.l = std::min(f.l, l); f.r = std::max(f.r, r);
    f.a0 = std::min(f.a0, a); f.a1 = std::max(f.a1, a);
}

// Summary of the room just left: how often each finding occurred and the range of its extent
// and first extra number (for camera overlays: offset from the camera, constant = attached).
static void DumpFindings() {
    for (auto& kv : g_found) {
        const Finding& f = kv.second;
        LogLine("[audit]   %-12s %-24s %-28s %-24s n=%-6u x %.1f..%.1f  a %.1f..%.1f", std::get<0>(kv.first).c_str(),
            ObjectNameOf(std::get<1>(kv.first)), SpriteName(std::get<2>(kv.first)).c_str(), std::get<3>(kv.first).c_str(),
            f.n, f.l, f.r, f.a0, f.a1);
    }
    g_found.clear();
}

void AuditRoomChange(const char* room) {
    if (!g_cfg.debug) return;
    if (!g_found.empty()) LogLine("[audit] summary for %s:", g_room.c_str());
    DumpFindings();
    g_room = room;
}

// ---- instance (de)activation: who does it and with which region
static void H_Activation(HookEntry* e, RValue* r, void* self, void* other, int argc, RValue* args) {
    static std::map<std::string, unsigned> seen;
    unsigned& n = seen[e->name + std::string("|") + g_room];
    if (n++ < 4) {
        RValue v = rv_real(-1);
        if (hObjIndexA && hObjIndexA->origGet && self) hObjIndexA->origGet(self, INT_MIN, &v);
        LogLine("[audit] %s(%s) by %s in %s", e->name, FormatArgs(argc, args).c_str(), ObjectNameOf((int)rv_num(v)),
            g_room.c_str());
    }
    CallOrig(e, r, self, other, argc, args);
}

// ---- F8: test window shapes
static int g_winStep = 0, g_winPending = 0, g_winCheck = 0;
static double g_winW = 0, g_winH = 0;

static void WindowKeys() {
    static bool was = false;
    bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (down && !was && hWinSetFull && hWinSetFull->orig) {
        g_winStep = (g_winStep + 1) % 4;
        double dw = CallBuiltinNum(hDispW, {}), dh = CallBuiltinNum(hDispH, {});
        if (g_winStep == 0) {
            CallBuiltin(hWinSetFull, { 1 });
            g_winW = dw; g_winH = dh;
        } else {
            CallBuiltin(hWinSetFull, { 0 });
            if (g_winStep == 1) { g_winW = dw; g_winH = std::round(dw * 9 / 32); }   // 32:9
            else if (g_winStep == 2) { g_winW = 2560; g_winH = 1080; }             // 21:9
            else { g_winW = 1920; g_winH = 1080; }                                 // 16:9: mod inactive
            g_winPending = 10; // leaving fullscreen takes a few frames before a size sticks
        }
        g_winCheck = 60;
        LogLine("[audit] F8: window step %d -> %gx%g", g_winStep, g_winW, g_winH);
    }
    was = down;
    // F10: summary of the findings so far in this room (offset ranges tell attached overlays).
    static bool was10 = false;
    bool down10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    if (down10 && !was10) { LogLine("[audit] F10 summary for %s:", g_room.c_str()); DumpFindings(); }
    was10 = down10;
    if (g_winPending > 0 && --g_winPending == 0) {
        CallBuiltin(hWinSetSize, { g_winW, g_winH });
        CallBuiltin(hWinCenter, {});
    }
    if (g_winCheck > 0 && --g_winCheck == 0)
        LogLine("[audit] window now %gx%g, fullscreen %g", CallBuiltinNum(hWinW, {}), CallBuiltinNum(hWinH, {}),
            CallBuiltinNum(hWinFull, {}));
}

// ---- FakePad=1: a virtual gamepad on device 0, driven by the numeric keypad, so scripted
// tests reach the game's gamepad menus (selection boxes, pad prompts). A real pad is ignored.
// Num8/2/4/6 = d-pad, Num0 = A, Num. = B, Num1 = X, Num3 = Y, Num7/9 = LB/RB, Num/ and Num* =
// LT/RT, Num- = select, Num+ = start (opens the menu), left stick = Home/End/Delete/PageDown.
// Buttons are sampled once per frame (pressed = new this frame).
struct PadKey { int btn; int vk; };
static const PadKey kPadKeys[] = {
    { 32769, VK_NUMPAD0 }, { 32770, VK_DECIMAL }, { 32771, VK_NUMPAD1 }, { 32772, VK_NUMPAD3 },
    { 32773, VK_NUMPAD7 }, { 32774, VK_NUMPAD9 }, { 32775, VK_DIVIDE }, { 32776, VK_MULTIPLY },
    { 32777, VK_SUBTRACT }, { 32778, VK_ADD }, { 32781, VK_NUMPAD8 }, { 32782, VK_NUMPAD2 },
    { 32783, VK_NUMPAD4 }, { 32784, VK_NUMPAD6 },
};
static unsigned g_padCur = 0, g_padPrev = 0;
static long long g_padSampled = 0;

void FakePadFrame() {
    g_padSampled = QpcNow();
    g_padPrev = g_padCur;
    g_padCur = 0;
    for (int i = 0; i < (int)(sizeof(kPadKeys) / sizeof(kPadKeys[0])); i++)
        if (GetAsyncKeyState(kPadKeys[i].vk) & 0x8000) g_padCur |= 1u << i;
}

static int PadBit(double btn) {
    for (int i = 0; i < (int)(sizeof(kPadKeys) / sizeof(kPadKeys[0])); i++)
        if (kPadKeys[i].btn == (int)btn) return i;
    return -1;
}

static void H_FakePad(HookEntry* e, RValue* r, void* self, void* other, int argc, RValue* args) {
    static std::map<std::pair<const char*, int>, bool> seen; // first query per (function, button/axis)
    bool& s = seen[{ e->name, argc >= 2 ? (int)rv_num(args[1]) : -1 }];
    if (!s) { s = true; LogLine("[audit] pad: %s(%s)", e->name, FormatArgs(argc, args).c_str()); }
    // Dialogues deactivate GlobalVariables and with it the per-frame tick: sample here then
    // (at most every 20 ms, so "pressed" still lasts a whole frame).
    { static long long freq = 0; if (!freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); freq = f.QuadPart; }
      if (QpcNow() - g_padSampled > freq / 50) FakePadFrame(); }
    double dev = argc >= 1 ? rv_num(args[0]) : -1;
    const char* n = e->name;
    double v = 0;
    auto held = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) ? 1.0 : 0.0; };
    if (strcmp(n, "gamepad_is_connected") == 0) v = dev == 0;
    else if (strcmp(n, "gamepad_get_device_count") == 0) { CallOrig(e, r, self, other, argc, args); return; }
    else if (strcmp(n, "gamepad_axis_value") == 0) {
        // Left stick on separate keys (the menus read the stick and the d-pad, so sharing the
        // keypad arrows moved every selection twice): Home/End = up/down, Delete/PageDown = left/right.
        int axis = argc >= 2 ? (int)rv_num(args[1]) : 0;
        if (dev == 0 && axis == 32785) v = held(VK_NEXT) - held(VK_DELETE);
        else if (dev == 0 && axis == 32786) v = held(VK_END) - held(VK_HOME);
    } else if (dev == 0 && argc >= 2) {
        int b = PadBit(rv_num(args[1]));
        bool cur = b >= 0 && (g_padCur >> b & 1), prev = b >= 0 && (g_padPrev >> b & 1);
        if (strcmp(n, "gamepad_button_check_pressed") == 0) v = cur && !prev;
        else if (strcmp(n, "gamepad_button_check_released") == 0) v = !cur && prev;
        else v = cur; // gamepad_button_check, gamepad_button_value
    }
    rv_set_real(*r, v);
}

// ---- per-frame cost
void AuditFrame() {
    if (!g_cfg.debug) return;
    static long long lastQpc = 0, lastMod = 0, freq = 0;
    static unsigned lastCalls = 0, frames = 0;
    static double sumMs = 0, maxMs = 0, sumFrame = 0, sumCalls = 0;
    if (!freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); freq = f.QuadPart; }
    long long now = QpcNow();
    if (lastQpc) {
        double ms = (g_modTicks - lastMod) * 1000.0 / freq;
        sumMs += ms; maxMs = std::max(maxMs, ms);
        sumFrame += (now - lastQpc) * 1000.0 / freq;
        sumCalls += g_hookCalls - lastCalls;
        if (++frames == 600) {
            LogLine("[audit] mod cost per frame: avg %.3f ms, max %.2f ms, %.0f hooked calls/frame, frame %.2f ms (%.1f fps)",
                sumMs / frames, maxMs, sumCalls / frames, sumFrame / frames, 1000.0 * frames / sumFrame);
            frames = 0; sumMs = maxMs = sumFrame = sumCalls = 0;
        }
    }
    lastQpc = now; lastMod = g_modTicks; lastCalls = g_hookCalls;
    WindowKeys();
    if (g_cfg.fakePad) FakePadFrame();
}

void FakePadRegister() {
    const char* pad[] = { "gamepad_is_connected", "gamepad_get_device_count", "gamepad_button_check",
        "gamepad_button_check_pressed", "gamepad_button_check_released", "gamepad_button_value",
        "gamepad_axis_value" };
    for (auto n : pad) AddFunc(n, H_FakePad);
    LogLine("[audit] fake gamepad on the numeric keypad");
}

void AuditRegister() {
    g_timing = true;
    hDispW = FindOnly("display_get_width");
    hDispH = FindOnly("display_get_height");
    hWinFull = FindOnly("window_get_fullscreen");
    hWinSetFull = FindOnly("window_set_fullscreen");
    hWinSetSize = FindOnly("window_set_size");
    hWinCenter = FindOnly("window_center");
    hWinW = FindOnly("window_get_width");
    hWinH = FindOnly("window_get_height");
    hSprName = FindOnly("sprite_get_name");
    hObjIndexA = FindOnly("object_index", true);
    const char* act[] = { "instance_deactivate_region", "instance_activate_region", "instance_deactivate_all",
        "instance_activate_all", "instance_deactivate_object", "instance_activate_object",
        "instance_deactivate_layer", "instance_activate_layer" };
    for (auto n : act) AddFunc(n, H_Activation);
    if (g_cfg.fakePad) FakePadRegister();
    LogLine("[audit] debug audit on: F8 cycles 32:9 / 2560x1080 / 1920x1080 windows / fullscreen");
}
