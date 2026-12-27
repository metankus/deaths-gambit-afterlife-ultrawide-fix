// Ultrawide logic for Death's Gambit: Afterlife.
//
// The game renders the world through view 0 with a 16:9 camera (size picked per area by
// scr_fixcamera -> camera_set_view_size), resizes the application surface to the resolution
// chosen in its options, and draws the HUD on a 1920x1080 GUI layer (display_set_gui_size,
// called every frame). The mod:
//   * widens every 16:9 camera to the window aspect (Hor+), unless the room is too narrow,
//   * sizes the application surface to the window aspect while the camera is wide and to
//     16:9 otherwise, so the runner pillarboxes non-widened scenes like the original game,
//   * maps the GUI to a centered 16:9 area of the window and extends full-width GUI fills
//     (fades, cinematic bars) to the screen edges.
#include "ultrawide.h"
#include "camview.h"
#include "hooks.h"
#include "log.h"
#include <windows.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <intrin.h>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

std::string CurrentRoomName();

static const double kAspect169 = 16.0 / 9.0;
static const int kNoIndex = INT_MIN;

// Originals we call ourselves.
static HookEntry *hWinW, *hWinH, *hRoom, *hRoomW, *hRoomH, *hAppSurf, *hSurfW, *hSurfH;
static HookEntry *hViewGetCam, *hCamGetW, *hCamGetH, *hCamGetX, *hCamGetY, *hCamSetPos;
static HookEntry *hGuiMax, *hEventType, *hEventNumber, *hSprW, *hSprH, *hSprXOff, *hSprYOff;
static HookEntry *hObjExists, *hObjGetName, *hInstExists;
// Hooked built-ins whose originals we also need.
static HookEntry *hCamSetSize, *hSurfResize;

struct GuiState {
    bool centered = false;
    double w = 1920, h = 1080; // virtual GUI size the game asked for
    double offX = 0, offY = 0;  // window margin expressed in GUI units
};
static GuiState g_gui;
static double g_lastRoom = -1;
static double g_reqW = 0, g_reqH = 0;     // application surface size the game asked for
static bool g_surfTouched = false;        // the mod resized the application surface itself
static double g_lastT = 0;                // target aspect of the last frame (16:9 while inactive)
static int g_stateIn = 0;                 // debug: frames until the next state line
static double g_appW = 0, g_appH = 0; // last size we gave the application surface (resize is deferred)
static unsigned g_frameNo = 0;        // counts display_set_gui_size calls (once per frame)
static unsigned g_hbFrame = ~0u;      // last frame (g_frameNo) the HealthBar HUD drew on the GUI
static void HudGateAudit();
static bool g_cine = false;           // a dialogue/cutscene is on and [Ultrawide] Dialogues=pillarbox: 16:9
static void UpdateCinematic(bool fromDraw = false);
static void TickFallback();
static void RunPart(int i, void (*fn)());
enum { P_ROOM, P_CENSUS, P_DEBUG, P_CINE, P_ASPECT, P_CAMERA, P_FALLBACK, P_GLARE, P_COUNT };
static void SyncGlare();
static void NoteCineDraw(void* self);
static void FixViewCamera(bool active, double T, bool force = false);
static void DebugSpawn();
static void DebugKill();
static bool g_simStall = false;   // [Debug] Simulate=tickstall: the frame tick does nothing from the warp on
static HookEntry *hActObj, *hRoomGoto, *hDeactObj, *hCreateDepth;
static long long g_tickQpc = 0;   // last run of the per-frame tick (QPC)
static double g_cineCam = -1, g_cineRoom = -1; // camera the pillarbox narrowed, and in which room
static void ApplySurface();
static void Census();
static void Warp();
static void DebugDeactivate();
static void CamUseLog(const char* what, void* self);
static int ObjectOf(void* self);

// ---------------------------------------------------------------------------------------

static double Num(HookEntry* e, std::initializer_list<double> a) { return (e && e->orig) ? CallBuiltinNum(e, a) : 0.0; }

static double VarNum(HookEntry* e, int ai = kNoIndex) {
    RValue r = rv_real(0);
    if (e && e->origGet) e->origGet(nullptr, ai, &r);
    return rv_num(r);
}

static void VarSet(HookEntry* e, int ai, double v) {
    RValue r = rv_real(v);
    if (e && e->origSet) e->origSet(nullptr, ai, &r);
}

static bool WindowAspect(double* T, double* W = nullptr, double* H = nullptr) {
    double w = Num(hWinW, {}), h = Num(hWinH, {});
    if (w <= 0 || h <= 0) return false;
    *T = w / h;
    if (W) *W = w;
    if (H) *H = h;
    return true;
}

static bool Active(double* T, double* W = nullptr, double* H = nullptr) {
    if (!g_cfg.enabled) return false;
    if (!WindowAspect(T, W, H)) return false;
    return *T > kAspect169 + 0.02;
}

static bool Is169(double w, double h) { return h > 0 && std::fabs(w / h - kAspect169) < 0.03; }

static bool IsWide(double w, double h, double T) { return h > 0 && std::fabs(w / h - T) < 0.03; }

// Width a camera of size w x h asked for by the game should get, or 0 if it must stay as is.
// The game only uses 16:9 cameras, but its zoom code (__view_set_internal) sets width and
// height in two calls and steps them from the current size, which it reads back already
// widened. So a size that is 16:9, wide, or keeps a wide camera's width while changing the
// height, is the game's 16:9 view of height h and gets the wide width.
static double WideWidth(double w, double h, double T, double curW, double curH) {
    if (g_cine) return 0; // dialogue/cutscene: the game's own 16:9 sizes
    bool keepsWideWidth = curW > 0 && w == curW && IsWide(curW, curH, T);
    if (!(Is169(w, h) || IsWide(w, h, T) || keepsWideWidth)) return 0;
    double nw = std::round(h * T);
    double rw = VarNum(hRoomW);
    if (rw > 0 && rw + 0.5 < nw) {
        // Room narrower than the wide view: keep it 16:9 and let it pillarbox.
        return Is169(w, h) ? 0 : std::round(h * kAspect169);
    }
    return nw;
}

static bool InGuiEvent() {
    if (!hEventType || !hEventType->origGet) return false;
    double t = VarNum(hEventType), n = VarNum(hEventNumber);
    return t == 8 && (n == 64 || n == 74 || n == 75);
}

// Draw, Draw Begin, Draw End: drawing in room coordinates through view 0.
static bool InWorldDrawEvent() {
    if (!hEventType || !hEventType->origGet) return false;
    double t = VarNum(hEventType), n = VarNum(hEventNumber);
    return t == 8 && (n == 0 || n == 72 || n == 73);
}

// The runner maps the bounding box of all view ports onto the whole application surface,
// and draws that surface into the window keeping its aspect (pillar/letterbox). So the
// application surface aspect decides everything: window aspect while view 0 shows a widened
// camera, 16:9 otherwise (title, menus, intro, too-narrow rooms) exactly like the original.
// When the mod is no longer active (the window became 16:9), a surface it widened goes back to
// the size the game asked for.
static void ApplySurface() {
    double T;
    bool active = Active(&T);
    if (!active && !g_surfTouched) return;
    double app = VarNum(hAppSurf);
    double curW = g_appW, curH = g_appH;
    if (curW <= 0 || curH <= 0) { curW = Num(hSurfW, { app }); curH = Num(hSurfH, { app }); }
    double H = g_reqH > 0 ? g_reqH : curH;
    if (H <= 0) return;
    double cam = Num(hViewGetCam, { 0 });
    double cw = Num(hCamGetW, { cam }), ch = Num(hCamGetH, { cam });
    bool wide = active && IsWide(cw, ch, T);
    double W = wide ? std::round(H * T) : (g_reqW > 0 && g_reqH > 0 ? g_reqW : std::round(H * kAspect169));
    if (W == curW && H == curH) return;
    if (hSurfResize && hSurfResize->orig) {
        CallBuiltin(hSurfResize, { app, W, H });
        g_appW = W; g_appH = H;
        g_surfTouched = true;
        LogLine("[uw] application_surface %gx%g (camera %gx%g, %s)", W, H, cw, ch,
            wide ? "wide" : active ? "16:9" : "mod inactive");
    }
}

// A new room starts with the camera size from the room data. Rooms whose camera the game
// never sizes itself (title, intro, menus) keep it and stay 16:9; gameplay rooms are
// widened when scr_fixcamera calls camera_set_view_size.
static void OnRoomChange() {
    double T;
    double cam = Num(hViewGetCam, { 0 });
    // Logged also while inactive (Enabled=0), so test scripts can follow vanilla runs.
    LogLine("[uw] room %g (%gx%g) camera %g %gx%g", g_lastRoom, VarNum(hRoomW), VarNum(hRoomH), cam,
        Num(hCamGetW, { cam }), Num(hCamGetH, { cam }));
    if (!Active(&T)) return;
    ApplySurface();
}

static void ForgetGameCam();
static void CheckRoom() {
    double room = VarNum(hRoom);
    if (room == g_lastRoom) return;
    g_lastRoom = room;
    ForgetGameCam();
    CrashFilterRearm();
    if (g_cfg.debug) AuditRoomChange(CurrentRoomName().c_str());
    OnRoomChange();
}

// ---------------------------------------------------------------------------------------
// Hooks

// Two layers: 1.3.3 runs every event that sizes the camera on a 16:9 camera of its own (RunCameraEvent below). What
// follows is the older layer in H_CamSetSize. It still handles code outside those events (room start, scripts, cutscene
// cameras) and is the fallback when an event could not be hooked.
//
// The game's zoom objects (obj_aldwynn_zoomout1 after resting at a statue, zoom blocks, boss
// arenas) step the camera "width += 2, height += 1" from its current size until the camera
// width (a global the game reads back every frame) passes the instance variable
// zoomamount (var 0x1BC4B). With the widened width the original zoom-out ends at once, at a smaller
// height. So the steps are taken in the game's 16:9 width (tracked here), the wide camera
// follows at the same height, and the zooming instance's target moves by the same
// difference, so the zoom ends at the height of the original.
static double GlobalNum(const char* name);
static struct { double cam = -1, realW = 0, realH = 0, gameW = 0, realX = NAN, gameX = 0; } g_gameCam;
static void ForgetGameCam() { g_gameCam.cam = -1; }
static void TrackGameCam(double cam, double realW, double realH, double gameW) {
    g_gameCam.cam = cam; g_gameCam.realW = realW; g_gameCam.realH = realH; g_gameCam.gameW = gameW;
    g_gameCam.realX = NAN; // position unknown (CameraScope adds it)
}
static std::set<int> g_sizers;
static const int kVarCamTarget = 0x1BC4B; // zoomamount (the zoom target width), this game build

static double GameWidth(double cam, double realW, double h) {
    if (g_gameCam.cam == cam && g_gameCam.realW == realW && std::fabs(g_gameCam.realH - h) < 0.01) return g_gameCam.gameW;
    return std::round(h * kAspect169);
}

// The camera an event of g_camEvents works on while it runs: the 16:9 view of the game (camview.h).
static struct { bool on = false, touched = false; double cam = -1; camview::View v{}; } g_scope;

// The instance variable slot the game code itself uses: CInstance vtable[1](id).
static RValue* InstVarRef(void* inst, int id) {
    typedef RValue* (__thiscall* Fn)(void*, int);
    return inst ? ((Fn)(*(void***)inst)[1])(inst, id) : nullptr;
}

static void ShiftZoomTarget(void* inst, double offset) {
    static std::map<void*, std::pair<double, double>> orig; // instance -> (original, last written)
    RValue* v = InstVarRef(inst, kVarCamTarget);
    if (!v || !rv_is_number(*v)) return;
    double cur = rv_num(*v);
    auto it = orig.find(inst);
    if (it == orig.end() || it->second.second != cur) {
        if (cur < 100 || cur > 10000) return; // not a camera width: leave it
        if (orig.size() > 256) orig.clear();
        it = orig.insert_or_assign(inst, std::make_pair(cur, cur)).first;
        LogLine("[uw] zoom %s: target width %g (game), %g (wide)", ObjectNameOf(ObjectOf(inst)), cur, cur + offset);
    }
    double t = it->second.first + offset;
    rv_set_real(*v, t);
    it->second.second = t;
}

static void H_CamSetSize(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    double T;
    if (g_cfg.logCalls) CamUseLog("set_size", s);
    if (g_scope.on && argc >= 3 && rv_num(a[0]) == g_scope.cam) {
        g_scope.v.w = (float)rv_num(a[1]); g_scope.v.h = (float)rv_num(a[2]); // the runner stores floats
        g_scope.touched = true;
        rv_set_real(*r, 0);
        return;
    }
    if (argc >= 3 && Active(&T)) {
        CheckRoom();
        double w = rv_num(a[1]), h = rv_num(a[2]);
        double cam = rv_num(a[0]);
        double curW = Num(hCamGetW, { cam }), curH = Num(hCamGetH, { cam });
        double nw = 0;
        if (cam == Num(hViewGetCam, { 0 }) && IsWide(curW, curH, T) && !g_cine) {
            // A step from the current size: from the game width a sizer read, or (first step)
            // from the widened width read back. Either way a game-space width.
            double gw = GameWidth(cam, curW, curH), wg = -1;
            if (std::fabs(w - gw) <= 16) wg = w;
            else if (std::fabs(w - curW) <= 16) wg = gw + (w - curW);
            if (wg > 0) {
                nw = WideWidth(std::round(h * kAspect169), h, T, 0, 0);
                if (nw <= 0) nw = wg;
                TrackGameCam(cam, nw, h, wg);
                int obj = ObjectOf(s);
                if (obj >= 0 && g_sizers.insert(obj).second)
                    LogLine("[uw] camera zoom by %s: steps in game width", ObjectNameOf(obj));
                ShiftZoomTarget(s, nw - wg);
            }
        }
        if (nw <= 0) {
            nw = WideWidth(w, h, T, curW, curH);
            if (nw > 0 && nw != w && cam == Num(hViewGetCam, { 0 })) TrackGameCam(cam, nw, h, w);
        }
        if (nw > 0 && nw != w) {
            RValue b[3] = { a[0], a[1], a[2] };
            rv_set_real(b[1], nw);
            CallOrig(e, r, s, o, 3, b);
        } else {
            CallOrig(e, r, s, o, argc, a);
        }
        if (cam == Num(hViewGetCam, { 0 })) ApplySurface();
        if (g_cfg.camTrace > 0 && cam == Num(hViewGetCam, { 0 })) {
            static int traced = 0;
            if (traced++ < g_cfg.camTrace)
                LogLine("[camtrace] f%u %s asks %gx%g (cur %gx%g) -> %gx%g game w %g, globals view_w %g view_h %g%s", g_frameNo,
                    ObjectNameOf(ObjectOf(s)), w, h, curW, curH, Num(hCamGetW, { cam }), Num(hCamGetH, { cam }), g_gameCam.gameW,
                    GlobalNum("view_w"), GlobalNum("view_h"), g_cine ? " cine" : "");
        }
        return;
    }
    CallOrig(e, r, s, o, argc, a);
}

static void H_SurfResize(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    double T;
    if (argc >= 3 && g_cfg.enabled && rv_num(a[0]) == VarNum(hAppSurf)) {
        // Remember the game's own size even while inactive, to give it back later.
        g_reqW = rv_num(a[1]); g_reqH = rv_num(a[2]);
        CallOrig(e, r, s, o, argc, a);
        g_appW = g_reqW; g_appH = g_reqH;
        if (Active(&T)) {
            LogLine("[uw] game asks application_surface %gx%g", g_reqW, g_reqH);
            ApplySurface();
        }
        return;
    }
    CallOrig(e, r, s, o, argc, a);
}

static void H_CamSetPos(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    if (g_scope.on && argc >= 3 && rv_num(a[0]) == g_scope.cam) {
        g_scope.v.x = (float)rv_num(a[1]); g_scope.v.y = (float)rv_num(a[2]);
        g_scope.touched = true;
        rv_set_real(*r, 0);
        return;
    }
    if (g_cfg.logCalls) CamUseLog("set_pos", s);
    CallOrig(e, r, s, o, argc, a);
}

static void H_ViewSetCamera(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    CallOrig(e, r, s, o, argc, a);
    if (argc >= 1 && rv_num(a[0]) == 0) ApplySurface();
}

static int ObjectIndex(const char* name);
static void HudDump();

// Object index of obj_player, looked up once by name (-1 if missing).
static double PlayerObject() {
    static double obj = -2;
    if (obj == -2) {
        obj = ObjectIndex("obj_player");
        LogLine("[uw] obj_player index %g", obj);
    }
    return obj;
}

// The player in gameplay: obj_player, or obj_playerhorse while riding (the rider has no obj_player).
static bool PlayerPresent() {
    static double horse = -2;
    if (horse == -2) horse = ObjectIndex("obj_playerhorse");
    if (!hInstExists) return false;
    double obj = PlayerObject();
    return (obj >= 0 && Num(hInstExists, { obj }) != 0) || (horse >= 0 && Num(hInstExists, { horse }) != 0);
}


// While the player exists, the view 0 camera is the game's 16:9 view at the camera height,
// widened to the window aspect while the mod is active (16:9 in rooms narrower than the wide
// view), checked before every frame is drawn. That catches:
//   * a freshly loaded scene: it starts with the camera size from the room data and the game
//     only sizes it itself once the player moves;
//   * the game's zoom stepping while the window was 16:9 (mod inactive): it adds 2 to the
//     width and 1 to the height per frame, which leaves sizes like 902x491 (1.84) that are
//     neither 16:9 nor wide and stay after going back to fullscreen.
// Once the mod is inactive (16:9 window) but has widened something this session, a camera
// wider than 16:9 goes back to 16:9. In a session where the mod never widened anything it
// does nothing, exactly like the original game.
static void FixViewCamera(bool active, double T, bool force) {
    if (!active && !g_surfTouched) return;
    // Dialogues/cutscenes narrow a wide camera back to 16:9 also without the player (cutscene rooms);
    // force: the camera the pillarbox narrowed goes back to wide also without the player.
    if (!force && !(active && g_cine) && !PlayerPresent()) return;
    double cam = Num(hViewGetCam, { 0 });
    if (cam < 0) return;
    double cw = Num(hCamGetW, { cam }), ch = Num(hCamGetH, { cam });
    if (ch <= 0 || cw / ch < kAspect169 - 0.03) return; // narrower than 16:9: not one the game sizes
    double w169 = std::round(ch * kAspect169);
    double nw = active ? WideWidth(w169, ch, T, 0, 0) : 0;
    if (nw <= 0) nw = w169;
    bool wide = nw != w169;
    if (wide ? IsWide(cw, ch, T) : Is169(cw, ch)) return;
    double cx = Num(hCamGetX, { cam }), cy = Num(hCamGetY, { cam });
    double nx = cx - (nw - cw) / 2;
    double rw = VarNum(hRoomW);
    if (rw >= nw) nx = std::max(0.0, std::min(nx, rw - nw));
    if (active && g_cine && !wide) { g_cineCam = cam; g_cineRoom = g_lastRoom; }
    CallBuiltin(hCamSetSize, { cam, nw, ch });
    TrackGameCam(cam, nw, ch, wide ? (Is169(cw, ch) ? cw : GameWidth(cam, cw, ch)) : nw);
    CallBuiltin(hCamSetPos, { cam, nx, cy });
    // The zoom stepping while inactive comes back every frame: log it once a second at most.
    static unsigned lastLog = 0;
    if (g_frameNo - lastLog >= 60 || lastLog == 0) {
        lastLog = g_frameNo;
        LogLine("[uw] view camera %gx%g -> %gx%g at x %g (%s)", cw, ch, nw, ch, nx, wide ? "wide" : "16:9");
    }
    ApplySurface();
}

// The window aspect changed while playing (fullscreen <-> window, other resolution or
// monitor): a camera widened for the old aspect gets the new width, or the game's 16:9 width
// back when the window is no longer wider than 16:9. The game itself only resizes the camera
// on zoom or room changes, so until then it would show the old aspect squeezed into the new
// application surface.
static void CheckAspectChange() {
    double T;
    double target = Active(&T) ? T : kAspect169;
    if (g_lastT == 0 || std::fabs(target - g_lastT) < 0.005) { g_lastT = target; return; }
    double old = g_lastT;
    g_lastT = target;
    g_stateIn = 90;
    double cam = Num(hViewGetCam, { 0 });
    if (cam >= 0) {
        double cw = Num(hCamGetW, { cam }), ch = Num(hCamGetH, { cam });
        if (ch > 0 && IsWide(cw, ch, old) && !Is169(cw, ch)) {
            double w169 = std::round(ch * kAspect169);
            double nw = target > kAspect169 + 0.02 ? WideWidth(w169, ch, target, 0, 0) : 0;
            if (nw <= 0) nw = w169;
            if (nw != cw) {
                double cx = Num(hCamGetX, { cam }), cy = Num(hCamGetY, { cam });
                double nx = cx - (nw - cw) / 2;
                double rw = VarNum(hRoomW);
                if (rw >= nw) nx = std::max(0.0, std::min(nx, rw - nw));
                CallBuiltin(hCamSetSize, { cam, nw, ch });
                CallBuiltin(hCamSetPos, { cam, nx, cy });
                LogLine("[uw] window aspect %.3f -> %.3f: camera %gx%g -> %gx%g", old, target, cw, ch, nw, ch);
            }
        }
    }
    ApplySurface();
}

// [Debug] Debug=1: the state the ultrawide logic works from, every 600 frames.
static void DebugState() {
    double T = 0, W = 0, H = 0;
    bool active = Active(&T, &W, &H);
    double cam = Num(hViewGetCam, { 0 }), app = VarNum(hAppSurf);
    double obj = PlayerObject();
    LogLine("[audit] state: window %gx%g (%.3f, %s), view0 camera %g %gx%g at %g,%g, app surface %gx%g (game asked %gx%g), "
        "player %s, room %g", W, H, T, active ? "active" : "inactive", cam, Num(hCamGetW, { cam }), Num(hCamGetH, { cam }),
        Num(hCamGetX, { cam }), Num(hCamGetY, { cam }), Num(hSurfW, { app }), Num(hSurfH, { app }), g_reqW, g_reqH,
        obj >= 0 && Num(hInstExists, { obj }) != 0 ? "yes" : "no", g_lastRoom);
}

// Per-part isolation: each per-frame part runs under SEH; a part faulting 3 times within 600
// frames is switched off for the session (one log line) and the rest keeps working.
struct Part { const char* name; int faults; unsigned lastFault; bool off; };
static Part g_parts[] = { { "room" }, { "census" }, { "debug" }, { "cinematic" }, { "aspect" }, { "camera" }, { "fallback" }, { "glare" } };
static int RunPartSeh(void (*fn)(), bool inject) {
    __try {
        if (inject) RaiseException(0xE0D60001, 0, 0, nullptr);
        fn();
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return (int)GetExceptionCode();
    }
}
static void RunPart(int i, void (*fn)()) {
    Part& p = g_parts[i];
    if (p.off) return;
    // [Debug] Simulate=fault:<part>: that part faults every frame until it is switched off.
    bool inject = g_cfg.debug && !g_cfg.simulate.empty() && SimHas(std::string("fault:") + p.name);
    int code = RunPartSeh(fn, inject);
    if (!code) return;
    if (g_frameNo - p.lastFault > 600) p.faults = 0;
    p.lastFault = g_frameNo;
    if (++p.faults >= 3) { p.off = true; LogLine("[uw] part %s: fault %08X again, switched off for this session", p.name, (unsigned)code); }
    else LogLine("[uw] part %s: fault %08X caught (%d)", p.name, (unsigned)code, p.faults);
}

static void H_GuiSize(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    double T, W, H;
    // The frame tick belongs to GlobalVariables' Pre-Draw call. obj_controller_ripple sets the size twice
    // more while it draws (Draw GUI Begin): no frame of its own, or "drew last frame" checks fail.
    if (!g_simStall && !InGuiEvent()) {
    HudGateAudit();
    g_frameNo++;
    g_tickQpc = QpcNow();
    if (g_cfg.debug && (g_frameNo % 600 == 300 || (g_stateIn > 0 && --g_stateIn == 0))) DebugState();
    AuditFrame();
    ConfigPoll();
    TimingTick();
    if (SimHas("crash")) { static unsigned n = 0; if (PlayerPresent() && ++n == 300) { LogLine("[simulate] crash"); *(volatile int*)nullptr = 1; } }
    RunPart(P_ROOM, [] { CheckRoom(); });
    RunPart(P_CENSUS, [] { Census(); });
    if (g_cfg.debug) RunPart(P_DEBUG, [] { Warp(); DebugDeactivate(); DebugSpawn(); DebugKill(); });
    if (g_cfg.enabled) {
        RunPart(P_CINE, [] { UpdateCinematic(); });
        RunPart(P_ASPECT, [] { CheckAspectChange(); });
        RunPart(P_CAMERA, [] { double T; bool active = Active(&T); FixViewCamera(active, T); });
        RunPart(P_GLARE, SyncGlare);
    }
    HudDump();
    }
    if (argc >= 2 && Active(&T, &W, &H) && hGuiMax && hGuiMax->orig) {
        double gw = rv_num(a[0]), gh = rv_num(a[1]);
        if (gw > 0 && gh > 0) {
            double sc = std::min(W / gw, H / gh);
            double ox = std::floor((W - gw * sc) / 2), oy = std::floor((H - gh * sc) / 2);
            CallBuiltin(hGuiMax, { sc, sc, ox, oy });
            static double seen[8][2];
            static int nSeen = 0;
            bool known = false;
            for (int i = 0; i < nSeen; i++) known |= seen[i][0] == gw && seen[i][1] == gh;
            if (!known && nSeen < 8) { seen[nSeen][0] = gw; seen[nSeen][1] = gh; nSeen++; }
            if (!known)
                LogLine("[uw] gui %gx%g centered, scale %.4f offset %g,%g", gw, gh, sc, ox, oy);
            g_gui.centered = true;
            g_gui.w = gw; g_gui.h = gh;
            g_gui.offX = ox / sc; g_gui.offY = oy / sc;
            rv_set_real(*r, 0);
            return;
        }
    }
    g_gui.centered = false;
    CallOrig(e, r, s, o, argc, a);
}

static void H_GuiMaximize(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    g_gui.centered = false;
    CallOrig(e, r, s, o, argc, a);
}

static void H_GuiGetW(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    if (g_gui.centered) { rv_set_real(*r, g_gui.w); return; }
    CallOrig(e, r, s, o, argc, a);
}

static void H_GuiGetH(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    if (g_gui.centered) { rv_set_real(*r, g_gui.h); return; }
    CallOrig(e, r, s, o, argc, a);
}

static void H_CamQuery(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    if (g_scope.on && e != hViewGetCam && argc >= 1 && rv_num(a[0]) == g_scope.cam) {
        rv_set_real(*r, e == hCamGetW ? g_scope.v.w : e == hCamGetH ? g_scope.v.h : e == hCamGetX ? g_scope.v.x : g_scope.v.y);
        return;
    }
    CheckRoom();
    CallOrig(e, r, s, o, argc, a);
    if (g_cfg.logCalls) CamUseLog(e == hCamGetW ? "get_w" : e == hCamGetX ? "get_x" : e == hCamGetH ? "get_h" : "get_y", s);
}

// Debug (LogCalls): which object's code uses the view camera, per object and call kind: the
// first use, then a count every 600 frames.
static void CamUseLog(const char* what, void* self) {
    static std::map<std::pair<std::string, int>, unsigned> counts;
    static unsigned next = 600;
    int obj = ObjectOf(self);
    auto key = std::make_pair(std::string(what), obj);
    if (counts[key]++ == 0) LogLine("[camuse] frame %u first %s by %s", g_frameNo, what, ObjectNameOf(obj));
    if (g_frameNo >= next) {
        next = g_frameNo + 600;
        std::string s;
        for (auto& kv : counts) { char b[160]; snprintf(b, sizeof b, " %s/%s=%u", kv.first.first.c_str(), ObjectNameOf(kv.first.second), kv.second); s += b; }
        LogLine("[camuse] frame %u:%s", g_frameNo, s.c_str());
    }
}

// ---------------------------------------------------------------------------------------
// GUI drawing. While a GUI event draws on the centered GUI, every draw built-in (and the
// YYC fast paths that skip the built-in table) goes through here:
//   * full-width fills (fades, backdrops) are extended over the side margins,
//   * HUD elements are moved towards the screen edges ([Ultrawide] Hud=edges),
//   * [Debug] LogHud=1 records which object draws where.

static HookEntry* hObjIndex;
static HookEntry* hSprGetName;
static HookEntry *hSprPartExt, *hSurfPartExt;   // draw_sprite_part_ext, draw_surface_part_ext

static double VisibleGuiWidth() { return g_gui.w + 2 * g_gui.offX; }
// A draw over the whole 16:9 GUI width, to be widened over the side margins. Never while
// pillarboxed (dialogue/cutscene): the margins are the black bars then, as in the original.
static bool SpansGuiWidth(double x1, double x2) { return !g_cine && x1 <= 0.5 && x2 >= g_gui.w - 1.5; }

static bool FillRect(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    if (argc < 4) return false;
    double x1 = rv_num(a[0]), x2 = rv_num(a[2]);
    bool swapped = x1 > x2;
    if (swapped) std::swap(x1, x2);
    if (!SpansGuiWidth(x1, x2)) return false;
    RValue b[16];
    for (int i = 0; i < argc && i < 16; i++) b[i] = a[i];
    rv_set_real(b[swapped ? 2 : 0], -g_gui.offX - 2);
    rv_set_real(b[swapped ? 0 : 2], g_gui.w + g_gui.offX + 2);
    CallOrig(e, r, s, o, argc, b);
    return true;
}

// draw_sprite_stretched(_ext)(spr, sub, x, y, w, h, ...): only small "fill" sprites.
static bool FillSprStretched(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    if (argc < 6) return false;
    double x = rv_num(a[2]), w = rv_num(a[4]);
    if (!(w > 0 && SpansGuiWidth(x, x + w) && Num(hSprW, { rv_num(a[0]) }) <= 16)) return false;
    RValue b[16];
    for (int i = 0; i < argc && i < 16; i++) b[i] = a[i];
    rv_set_real(b[2], -g_gui.offX - 2);
    rv_set_real(b[4], VisibleGuiWidth() + 4);
    CallOrig(e, r, s, o, argc, b);
    return true;
}

// A sprite drawn over the whole 16:9 GUI as a solid fill or a dimmer: a tiny sprite scaled up,
// or any sprite stretched far wider than the screen (the "exit without confirming?" dimmer is
// spr_ability_cd at x -1500..2100, which ends 150 units short of the right edge at 21:9).
// Returns the new x scale and left edge that cover the visible width as well.
static bool FillCover(double sw, double left, double width, double* nxs, double* nleft, bool any = false) {
    if (!(sw > 0 && SpansGuiWidth(left, left + width))) return false;
    if (!any && sw > 16 && width < 1.5 * g_gui.w) return false;
    double nl = std::min(left, -g_gui.offX - 2), nr = std::max(left + width, g_gui.w + g_gui.offX + 2);
    *nxs = (nr - nl) / sw;
    *nleft = nl;
    return true;
}

// draw_sprite_ext(spr, sub, x, y, xs, ys, rot, col, alpha): fills and dimmers (FillCover).
static bool FillSprExt(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    if (argc < 9 || rv_num(a[6]) != 0 || rv_num(a[4]) < 8) return false;
    double spr = rv_num(a[0]), xs = rv_num(a[4]);
    double sw = Num(hSprW, { spr });
    double xo = Num(hSprXOff, { spr });
    double left = rv_num(a[2]) - xo * xs, nxs, nl;
    if (!FillCover(sw, left, sw * xs, &nxs, &nl)) return false;
    RValue b[16];
    for (int i = 0; i < argc && i < 16; i++) b[i] = a[i];
    rv_set_real(b[4], nxs);
    rv_set_real(b[2], nl + xo * nxs);
    CallOrig(e, r, s, o, argc, b);
    return true;
}

// --- objects -------------------------------------------------------------------------------

static std::vector<std::string> g_objNames; // object index -> name, filled once

static void LoadObjectNames() {
    if (!g_objNames.empty() || !hObjExists || !hObjExists->orig || !hObjGetName || !hObjGetName->orig) return;
    for (int i = 0; i < 20000; i++) {
        if (Num(hObjExists, { (double)i }) == 0) break;
        std::string n = FormatRV(CallBuiltin(hObjGetName, { (double)i }));
        if (n.size() >= 2 && n.front() == '"') n = n.substr(1, n.size() - 2);
        g_objNames.push_back(n);
    }
    LogLine("[uw] %u objects", (unsigned)g_objNames.size());
}

static int ObjectIndex(const char* name) {
    LoadObjectNames();
    for (size_t i = 0; i < g_objNames.size(); i++) if (g_objNames[i] == name) return (int)i;
    return -1;
}

static int ObjectOf(void* self) {
    if (!self || !hObjIndex || !hObjIndex->origGet) return -1;
    RValue v = rv_real(-1);
    hObjIndex->origGet(self, kNoIndex, &v);
    return (int)rv_num(v);
}

const char* ObjectNameOf(int obj) {
    LoadObjectNames();
    return obj >= 0 && obj < (int)g_objNames.size() ? g_objNames[obj].c_str() : "-";
}

// --- dialogues and cutscenes: pillarbox ----------------------------------------------------
// While one of these objects exists (tick) or draws on the GUI (NoteCineDraw: dialogues stop the tick) the game shows a dialogue or cutscene, staged for 16:9
// (black bars and boxes sized to the 16:9 view). [Ultrawide] Dialogues=pillarbox (default)
// then gives the game back its 16:9 view: camera and application surface 16:9 (the runner
// pillarboxes), GUI as the original (no widened fills) except the HUD, which keeps its place.
static const char* const kPillarboxObjects[] = {
    "obj_dialogue_master",     // NPC dialogue: draws the 16:9 frame (verified 2026-12-13, Blightlands camp)
    "obj_cutscene_fadeborder", // the same frame fading out for ~20 frames after a dialogue
    "obj_cutscene_bars", "obj_cutscene_blackbars",
};
static std::vector<int> g_cineObjs;

static std::vector<char> g_isCineObj;   // object index -> listed
static ULONGLONG g_cineDrawTick = 0;     // last GUI draw by a listed object

static void BuildCineObjs() {
    static bool built = false;
    if (built) return;
    built = true;
    std::vector<std::string> names;
    if (!g_cfg.pillarboxObjects.empty()) {
        std::string s = g_cfg.pillarboxObjects + ",";
        size_t a = 0;
        for (size_t b; (b = s.find(',', a)) != std::string::npos; a = b + 1) {
            std::string n = s.substr(a, b - a);
            while (!n.empty() && n.front() == ' ') n.erase(0, 1);
            while (!n.empty() && n.back() == ' ') n.pop_back();
            if (!n.empty()) names.push_back(n);
        }
    } else {
        for (auto n : kPillarboxObjects) names.push_back(n);
    }
    for (auto& n : names) {
        int i = ObjectIndex(n.c_str());
        if (i >= 0) {
            g_cineObjs.push_back(i);
            if ((int)g_isCineObj.size() <= i) g_isCineObj.resize(i + 1, 0);
            g_isCineObj[i] = 1;
        } else LogLine("[uw] pillarbox object %s not found", n.c_str());
    }
}

static void SetCine(bool cine, const char* why) {
    if (cine == g_cine) return;
    g_cine = cine;
    double simPl = -1;
    if (!cine && SimHas("noplayer") && hDeactObj && hDeactObj->orig) {
        simPl = PlayerObject();
        CallBuiltin(hDeactObj, { simPl });
        LogLine("[simulate] obj_player deactivated as the dialogue ends");
    }
    bool present = PlayerPresent();
    if (cine) LogLine("[uw] dialogue/cutscene on: pillarbox (%s)", why);
    else LogLine("[uw] dialogue/cutscene off (player %s, %s)", present ? "yes" : "no", why);
    double T;
    bool active = Active(&T);
    // Off: the camera the pillarbox narrowed goes back to wide at once, also when the player is
    // missing right now (it stayed 16:9 until the next room otherwise, 2026-12-15 user report).
    double cam = Num(hViewGetCam, { 0 });
    FixViewCamera(active, T, !cine && cam == g_cineCam && g_lastRoom == g_cineRoom);
    ApplySurface();
    if (simPl >= 0 && hActObj && hActObj->orig) CallBuiltin(hActObj, { simPl });
}

// Dialogues deactivate the game's instances like the pause menu does, so the per-frame tick
// (GlobalVariables) stops while one is open and can't see it. The dialogue's own GUI draws
// still come through the draw hooks: a listed object drawing switches to pillarbox at once and
// keeps the camera narrowed while the dialogue zooms.
static void NoteCineDraw(void* self) {
    RunPart(P_FALLBACK, TickFallback);
    if (!g_cfg.enabled || !g_cfg.dialoguePillarbox) return;
    BuildCineObjs();
    int obj = ObjectOf(self);
    if (obj < 0 || obj >= (int)g_isCineObj.size() || !g_isCineObj[obj]) return;
    ULONGLONG now = GetTickCount64();
    bool fresh = now - g_cineDrawTick > 8;
    g_cineDrawTick = now;
    if (!g_cine) SetCine(true, g_objNames[obj].c_str());
    else if (fresh) { double T; bool act = Active(&T); FixViewCamera(act, T); }
}

static void UpdateCinematic(bool fromDraw) {
    BuildCineObjs();
    bool cine = false;
    const char* who = "";
    if (g_cfg.dialoguePillarbox && hInstExists && hInstExists->orig)
        for (int i : g_cineObjs) if (Num(hInstExists, { (double)i }) != 0) { cine = true; who = g_objNames[i].c_str(); break; }
    if (!cine && g_cfg.dialoguePillarbox && g_cineDrawTick && GetTickCount64() - g_cineDrawTick < 300) cine = true;
    SetCine(cine, cine ? who : fromDraw ? "from draw hooks, frame tick stalled" : "frame tick");
}

// The frame tick runs in GlobalVariables' Pre-Draw. Dialogues and pause deactivate it on purpose,
// but some cutscenes may leave it inactive into gameplay (reactivating only instances near the
// view): then the GUI draw hooks keep the camera right, every 10 ms at most.
static void TickFallback() {
    if (!g_cfg.enabled || !g_tickQpc) return;
    static long long freq = 0, last = 0;
    static bool logged = false;
    if (!freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); freq = f.QuadPart; }
    long long now = QpcNow();
    if (now - g_tickQpc < freq / 10) { logged = false; return; }
    if (now - last < freq / 100) return;
    last = now;
    if (!logged && !g_cine && now - g_tickQpc > freq && PlayerPresent()) { // 1 s: room changes skip a few ticks
        logged = true;
        LogLine("[uw] frame tick stalled in gameplay (room %g): camera kept from the draw hooks", g_lastRoom);
    }
    UpdateCinematic(true);
    double T;
    bool act = Active(&T);
    FixViewCamera(act, T);
}

// [Debug] Census=1: object types that appear or disappear, every 10 frames (the first check
// after a room change only takes a new baseline). Finds the objects of dialogues and events.
// Debug ([Debug] WarpTo=<object name>): F7 puts the player 40 px left of the first instance
// of that object (NPCs, merchants, bosses), to reach a screen without playing to it.
static HookEntry *hVarInstGet, *hVarInstSet;
static double InstVar(double inst, const char* name) {
    RefString n = { name, 1 << 28, (int)strlen(name) };
    RValue a[2] = { rv_real(inst), rv_real(0) };
    a[1].rstr = &n; a[1].kind = VALUE_STRING;
    RValue r = rv_real(NAN);
    if (hVarInstGet && hVarInstGet->orig) hVarInstGet->orig(&r, nullptr, nullptr, 2, a);
    return rv_is_number(r) ? rv_num(r) : NAN;
}
static void SetInstVar(double inst, const char* name, double v) {
    RefString n = { name, 1 << 28, (int)strlen(name) };
    RValue a[3] = { rv_real(inst), rv_real(0), rv_real(v) };
    a[1].rstr = &n; a[1].kind = VALUE_STRING;
    RValue r = rv_real(0);
    if (hVarInstSet && hVarInstSet->orig) hVarInstSet->orig(&r, nullptr, nullptr, 3, a);
}

// Global variables by name (variable_global_get/set): NaN when missing or not a number.
static HookEntry *hGlobGet, *hGlobSet;
static double GlobalNum(const char* name) {
    RefString n = { name, 1 << 28, (int)strlen(name) };
    RValue a[1] = { rv_real(0) };
    a[0].rstr = &n; a[0].kind = VALUE_STRING;
    RValue r = rv_real(NAN);
    if (hGlobGet && hGlobGet->orig) hGlobGet->orig(&r, nullptr, nullptr, 1, a);
    return rv_is_number(r) ? rv_num(r) : NAN;
}
static void SetGlobalNum(const char* name, double v) {
    RefString n = { name, 1 << 28, (int)strlen(name) };
    RValue a[2] = { rv_real(0), rv_real(v) };
    a[0].rstr = &n; a[0].kind = VALUE_STRING;
    RValue r = rv_real(0);
    if (hGlobSet && hGlobSet->orig) hGlobSet->orig(&r, nullptr, nullptr, 2, a);
}

// Glare lighting (obj_glare_controller: Aldwynn sewers, Garde Tum, Journey's End, Blightlands cave...).
// glr_init stores the light map size GLR_WIDTH x GLR_HEIGHT from the view once, at the controller's
// Create; every frame glr_render draws the light map for the whole current view (globals view_x/y/w/h,
// which obj_game_init copies from the camera in Begin Step), and glr_draw (controller Draw) stretches
// it to GLR_WIDTH x GLR_HEIGHT at the view corner (draw_surface_stretched). A 16:9 size stored before
// the camera was widened squeezes the darkness into the left 16:9 part: it ends short of the right
// edge (2026-12-15 user report, sewers). So GLR keeps the game's height and gets the aspect of the
// view glr_render uses, but only between 16:9 and the wide aspect (other mismatches are the game's).
static void SyncGlare() {
    static double obj = -2, lastSet = 0, lastWide = 0;
    if (obj == -2) {
        obj = ObjectIndex("obj_glare_controller");
        if (obj < 0) LogLine("[uw] obj_glare_controller not found: glare light map left as is");
    }
    if (obj < 0 || !hGlobGet || !hGlobGet->orig || !hGlobSet || !hGlobSet->orig || Num(hInstExists, { obj }) == 0) return;
    double gw = GlobalNum("GLR_WIDTH"), gh = GlobalNum("GLR_HEIGHT");
    double vw = GlobalNum("view_w"), vh = GlobalNum("view_h");
    if (!(gw > 0 && gh > 0 && vw > 0 && vh > 0)) return; // NaN (missing / not a number) fails too
    double T;
    if (Active(&T)) lastWide = T; // also after the window went 16:9, a wide size stored earlier goes back
    auto ours = [&](double a) {
        return std::fabs(a - kAspect169) < 0.03 || (lastWide > 0 && std::fabs(a - lastWide) < 0.03) ||
            (lastSet > 0 && std::fabs(a - lastSet) < 0.03);
    };
    double ga = gw / gh, va = vw / vh;
    if (std::fabs(ga - va) < 0.005 || !ours(ga) || !ours(va)) return;
    double nw = std::round(gh * va);
    if (nw == gw) return;
    SetGlobalNum("GLR_WIDTH", nw);
    lastSet = va;
    LogLine("[uw] glare light map %gx%g -> %gx%g (view %gx%g)", gw, gh, nw, gh, vw, vh);
}

// ---------------------------------------------------------------------------------------
// Events that size the camera

// Every object event of this game build that sets the view size (recon\gaian_zoom\camsweep.py; what is left out and
// why: recon\gaian_zoom\README.md). SPLIT: spells that cut the screen into columns.
enum { CAM_SIZE, CAM_SPLIT };
static struct CamEvent { const char* name; int kind; TEvent orig; bool logged; } g_camEvents[] = {
    { "obj_Amulvaro_Step_1" }, { "obj_aldwynn_zoomin1_Step_0" }, { "obj_aldwynn_zoomin1_speed_Step_2" },
    { "obj_aldwynn_zoomout1_Step_0" }, { "obj_aldwynn_zoomout1_varspeed_Step_0" },
    { "obj_avatar_2nd_vados_fight_Other_4" }, { "obj_avatar_mouth_Step_0" }, { "obj_camzoomer_Step_0" },
    { "obj_crow_boss_Step_1" }, { "obj_death_soulsteal_Step_2" }, { "obj_death_zoomin_Step_0" }, { "obj_door_zoomin_Step_0" },
    { "obj_fg_zoomin_Step_0" }, { "obj_finalboss_Step_0" }, { "obj_foursplit_creator_Destroy_0" },
    { "obj_gaian_head_zoomout_Step_0" }, { "obj_gaian_head_zoomout_Destroy_0" },
    { "obj_gardetum_hub_zoomout_Step_0" }, { "obj_gardetum_hub_zoomout_Destroy_0" },
    { "obj_humanoid_Step_0" }, { "obj_humanoid_Step_2" }, { "obj_intro6_controller_Step_0" },
    { "obj_intro_horseriding_controller_Step_0" }, { "obj_levelup_UI_Create_0" }, { "obj_levelup_UI_Step_0" },
    { "obj_levelup_UI_Destroy_0" }, { "obj_phoenix_phase2_Step_0" }, { "obj_player_horse_startscene_Step_0" },
    { "obj_player_horse_startscene_Destroy_0" }, { "obj_targetcamcontroller_Step_0" }, { "obj_vados_pan_end_Alarm_0" },
    { "obj_vados_pan_end_Alarm_2" }, { "obj_vados_zoom_fix_Other_10" }, { "obj_yummenikki_teleport_Step_0" },
    { "obj_zoomin_template_Step_0" }, { "obj_zoomout_template_Step_0" },
    { "obj_splitscreen_Step_0", CAM_SPLIT }, { "obj_foursplit_creator_Step_0", CAM_SPLIT },
    { "obj_foursplitspell_creator_Step_0", CAM_SPLIT }, { "obj_clonespell_creator_Step_0", CAM_SPLIT },
};

static camview::View RealView(double cam) {
    return { Num(hCamGetX, { cam }), Num(hCamGetY, { cam }), Num(hCamGetW, { cam }), Num(hCamGetH, { cam }) };
}
static const char* const kViewGlobals[4] = { "view_x", "view_y", "view_w", "view_h" };
static void SetViewGlobals(const double v[4]) { for (int i = 0; i < 4; i++) SetGlobalNum(kViewGlobals[i], v[i]); }

struct CameraScope {
    const CamEvent& ev;
    double T, cam;
    camview::View real, game;
    double globals[4];      // as the event found them
    bool on = false;

    explicit CameraScope(const CamEvent& e) : ev(e) {
        ModTimer t;
        // Dialogues are shown in 16:9 anyway; an event started by another one shares its view.
        if (g_scope.on || !Active(&T) || !hGlobSet || !hGlobSet->orig) return;
        CheckRoom();
        if (g_cine) return;
        cam = Num(hViewGetCam, { 0 });
        real = RealView(cam);
        if (cam < 0 || !(real.w > 0 && real.h > 0)) return;
        for (int i = 0; i < 4; i++) if (std::isnan(globals[i] = GlobalNum(kViewGlobals[i]))) return;
        bool tracked = g_gameCam.cam == cam && g_gameCam.realW == real.w && std::fabs(g_gameCam.realH - real.h) < 0.01;
        double gameW = tracked ? g_gameCam.gameW : IsWide(real.w, real.h, T) ? std::round(real.h * kAspect169) : real.w;
        game = camview::ToGame(real, gameW);
        // At a room edge the wide picture is pushed inside; the game's own position is the one it left.
        if (tracked && g_gameCam.realX == real.x) game.x = g_gameCam.gameX;
        const double g[4] = { game.x, game.y, game.w, game.h };
        SetViewGlobals(g);
        g_scope.v = game; g_scope.cam = cam; g_scope.touched = false; g_scope.on = on = true;
    }

    ~CameraScope() {
        if (!on) return;
        ModTimer t;
        g_scope.on = false;
        const camview::View v = g_scope.v;
        if (!g_scope.touched || !(v.w > 0 && v.h > 0)) { SetViewGlobals(globals); return; }
        // A step that ends where it began must not move the camera (rounding).
        camview::View n = v.x == game.x && v.y == game.y && v.w == game.w && v.h == game.h ? real
            : camview::ToReal(v, T, VarNum(hRoomW));
        if (n.w != real.w || n.h != real.h) CallBuiltin(hCamSetSize, { cam, n.w, n.h });
        if (n.x != real.x || n.y != real.y) CallBuiltin(hCamSetPos, { cam, n.x, n.y });
        n = RealView(cam); // as stored
        TrackGameCam(cam, n.w, n.h, v.w);
        g_gameCam.realX = n.x; g_gameCam.gameX = v.x;
        const double g[4] = { n.x, n.y, n.w, n.h };
        SetViewGlobals(g);
        ApplySurface();
        if (!ev.logged) { const_cast<CamEvent&>(ev).logged = true; LogLine("[uw] camera sized by %s: 16:9 view for it, wide picture", ev.name); }
        if (g_cfg.camTrace > 0) {
            static int traced = 0;
            if (traced++ < g_cfg.camTrace)
                LogLine("[camtrace] f%u %s: game %gx%g -> %gx%g, camera %gx%g -> %gx%g at %g,%g", g_frameNo, ev.name,
                    game.w, game.h, v.w, v.h, real.w, real.h, n.w, n.h, n.x, n.y);
        }
    }
    CameraScope(const CameraScope&) = delete;
};

static int g_splitDepth = 0;

static void RunCameraEvent(int idx, void* self, void* other) {
    const CamEvent& ev = g_camEvents[idx];
    if (ev.kind == CAM_SPLIT) {
        struct Depth { Depth() { g_splitDepth++; } ~Depth() { g_splitDepth--; } } d;
        ev.orig(self, other);
        return;
    }
    CameraScope scope(ev);
    ev.orig(self, other);
}

// __view_set(property, view, value) stores the ASKED value in the global view_w. The split-screen spells ask for a
// width of 1000 or 1100, then the height, and cut view_w into columns, while the column pictures are cut from the
// wide surface: they need the width the camera really got, once both are set.
typedef RValue* (__cdecl* TScript)(void* self, void* other, RValue* res, int argc, RValue** args);
static TScript g_viewSet;
static RValue* __cdecl D_ViewSet(void* self, void* other, RValue* res, int argc, RValue** args) {
    bool height = g_splitDepth > 0 && argc >= 3 && args && rv_num(*args[0]) == 3 && rv_num(*args[1]) == 0; // e__VW.HView, view 0
    RValue* r = g_viewSet(self, other, res, argc, args);
    double T;
    if (height && !g_scope.on && !g_cine && Active(&T)) {
        double cam = Num(hViewGetCam, { 0 }), w = Num(hCamGetW, { cam });
        if (IsWide(w, Num(hCamGetH, { cam }), T)) SetGlobalNum("view_w", w);
    }
    return r;
}

static void InstallCameraEvents() {
    if (SimHas("miss:camevents")) { LogLine("[simulate] camera events treated as changed by a game update"); return; }
    InitSymbols();
    g_eventHandler = RunCameraEvent;
    int n = 0, all = (int)(sizeof g_camEvents / sizeof *g_camEvents);
    for (int i = 0; i < all; i++) {
        g_camEvents[i].orig = HookGmlEvent((std::string("gml_Object_") + g_camEvents[i].name).c_str(), i);
        if (g_camEvents[i].orig) n++;
    }
    uintptr_t vs = GmlFunction("gml_Script___view_set");
    g_viewSet = vs ? (TScript)InlineHookRva(vs - (uintptr_t)g_mod.base, kGmlPrologue, 5, (void*)D_ViewSet) : nullptr;
    LogLine("[uw] camera events: %d of %d hooked, split screen %s", n, all, g_viewSet ? "ok" : "NOT hooked");
}

// Debug ([Debug] Spawn=obj,obj): creates those objects next to the player once, 4 s after the
// player is in the WarpRoom (or the first room): screens normally reached only by story events.
// Debug ([Debug] Kill=<variable>): 6 s after arriving, sets that variable of the player to 0 (or
// of global when the player has none) to reach the death screen without a fight.
static void DebugKill() {
    static bool done = false;
    static unsigned since = 0;
    static double room = -1;
    if (done || g_cfg.kill.empty()) return;
    double pl = PlayerObject();
    if (room != g_lastRoom) { room = g_lastRoom; since = 0; }
    if (pl < 0 || Num(hInstExists, { pl }) == 0 || (g_cfg.warpRoom >= 0 && g_lastRoom != g_cfg.warpRoom)) { since = 0; return; }
    if (!since) since = g_frameNo;
    if (g_frameNo - since < 360) return;
    done = true;
    // Comma list of names; each is looked up on the player, the GlobalVariables object and global.
    // The first one found is set to 0.
    static double gv = -2; if (gv == -2) gv = ObjectIndex("GlobalVariables");
    std::string list = g_cfg.kill + ",";
    bool set = false;
    for (size_t p = 0, q; (q = list.find(',', p)) != std::string::npos; p = q + 1) {
        std::string v = list.substr(p, q - p);
        if (v.empty()) continue;
        double where[3] = { pl, gv, -5 };
        const char* names[3] = { "player", "GlobalVariables", "global" };
        for (int i = 0; i < 3; i++) {
            if (where[i] == -1) continue;
            double val = InstVar(where[i], v.c_str());
            LogLine("[kill] %s.%s = %g%s", names[i], v.c_str(), val, !set && !std::isnan(val) ? " -> 0" : "");
            if (!set && !std::isnan(val)) { SetInstVar(where[i], v.c_str(), 0); set = true; }
        }
    }
}

static void DebugSpawn() {
    static bool done = false;
    static unsigned since = 0;
    static double room = -1;
    if (done || g_cfg.spawn.empty() || !hCreateDepth || !hCreateDepth->orig) return;
    double pl = PlayerObject();
    if (room != g_lastRoom) { room = g_lastRoom; since = 0; }
    if (pl < 0 || Num(hInstExists, { pl }) == 0 || (g_cfg.warpRoom >= 0 && g_lastRoom != g_cfg.warpRoom)) { since = 0; return; }
    if (!since) since = g_frameNo;
    if (g_frameNo - since < 240) return;
    done = true;
    double x = InstVar(pl, "x"), y = InstVar(pl, "y");
    std::string list = g_cfg.spawn + ",";
    for (size_t p = 0, q; (q = list.find(',', p)) != std::string::npos; p = q + 1) {
        std::string name = list.substr(p, q - p);
        double obj = name.empty() ? -1 : ObjectIndex(name.c_str());
        if (obj < 0) { if (!name.empty()) LogLine("[spawn] %s: no such object", name.c_str()); continue; }
        double id = Num(hCreateDepth, { x, y - 40, -15000, obj });
        double vis = InstVar(id, "visible");
        LogLine("[spawn] %s at %g,%g -> instance %g (visible %g)", name.c_str(), x, y - 40, id, vis);
    }
}

// Debug ([Debug] Deactivate=obj,obj): keeps those objects deactivated (enemies that would kill
// the player while a test script reaches an NPC). Every 10 frames.
static void DebugDeactivate() {
    if (g_cfg.deactivate.empty() || g_frameNo % 10 || !hDeactObj || !hDeactObj->orig) return;
    std::string list = g_cfg.deactivate + ",";
    for (size_t p = 0, q; (q = list.find(',', p)) != std::string::npos; p = q + 1) {
        std::string name = list.substr(p, q - p);
        double obj = name.empty() ? -1 : ObjectIndex(name.c_str());
        if (obj >= 0 && Num(hInstExists, { obj }) != 0) CallBuiltin(hDeactObj, { obj });
    }
}
static void Warp() {
    static bool was = false, roomDone = false, autoDone = false;
    static unsigned playerSince = 0;
    static double room = -1;
    if (g_cfg.warpTo.empty() && g_cfg.warpRoom < 0) return;
    double pl = PlayerObject();
    bool hasPlayer = pl >= 0 && Num(hInstExists, { pl }) != 0;
    if (room != g_lastRoom) { room = g_lastRoom; playerSince = 0; }
    if (!hasPlayer) playerSince = 0; else if (!playerSince) playerSince = g_frameNo;
    bool f7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    bool press = f7 && !was;
    was = f7;
    if (!playerSince || g_frameNo - playerSince <= 120) { if (!press) return; }
    else if (!roomDone && g_cfg.warpRoom >= 0) {
        roomDone = true;
        if (g_lastRoom != g_cfg.warpRoom) {
            LogLine("[warp] room_goto(%d) from room %g", g_cfg.warpRoom, g_lastRoom);
            CallBuiltin(hRoomGoto, { (double)g_cfg.warpRoom });
            return;
        }
    } else if (!autoDone) { autoDone = true; press = true; }
    if (!press || !hasPlayer) return;
    // WarpTo is a comma list: the first object with an instance in this room.
    std::string list = g_cfg.warpTo + ",";
    for (size_t p = 0, q; (q = list.find(',', p)) != std::string::npos; p = q + 1) {
        std::string name = list.substr(p, q - p);
        double target = name.empty() ? -1 : ObjectIndex(name.c_str());
        // The game deactivates instances far from the view (room 59: the Gaian boss trigger while
        // the player arrives at the other end), and instance_exists skips deactivated ones.
        if (target >= 0 && hActObj && hActObj->orig) CallBuiltin(hActObj, { target });
        if (target < 0 || Num(hInstExists, { target }) == 0) { LogLine("[warp] %s: no instance in room %g", name.c_str(), g_lastRoom); continue; }
        double x = InstVar(target, "x"), y = InstVar(target, "y");
        LogLine("[warp] player %g,%g -> %s at %g,%g", InstVar(pl, "x"), InstVar(pl, "y"), name.c_str(), x, y);
        if (std::isnan(x) || std::isnan(y)) return;
        SetInstVar(pl, "x", x - 40);
        SetInstVar(pl, "y", y);
        if (SimHas("tickstall")) { g_simStall = true; LogLine("[simulate] frame tick stopped (as if GlobalVariables stayed inactive)"); }
        return;
    }
}

static void Census() {
    static std::vector<char> had;
    static double room = -1;
    static unsigned next = 0;
    if (!g_cfg.census || g_frameNo < next || !hInstExists || !hInstExists->orig) return;
    next = g_frameNo + 10;
    LoadObjectNames();
    size_t n = g_objNames.size();
    std::vector<char> now(n, 0);
    for (size_t i = 0; i < n; i++) now[i] = Num(hInstExists, { (double)i }) != 0;
    bool baseline = had.size() != n || room != g_lastRoom;
    room = g_lastRoom;
    if (baseline) {
        unsigned c = 0;
        for (char v : now) c += v;
        LogLine("[census] frame %u room %g: %u object types", g_frameNo, g_lastRoom, c);
    } else {
        std::string add, del;
        for (size_t i = 0; i < n; i++) {
            if (now[i] && !had[i]) add += " +" + g_objNames[i];
            if (!now[i] && had[i]) del += " -" + g_objNames[i];
        }
        if (!add.empty() || !del.empty()) LogLine("[census] frame %u:%s%s", g_frameNo, add.c_str(), del.c_str());
    }
    had.swap(now);
}

// --- HUD placement -------------------------------------------------------------------------

// Gameplay HUD objects and the side of the screen they belong to. Everything else (menus,
// interaction prompts, boss bars, notifications) stays where the game puts it on the
// centered 16:9 GUI.
enum : signed char { SIDE_NONE = 0, SIDE_LEFT = -1, SIDE_RIGHT = 1, SIDE_SPLIT = 2 };
struct HudObject { const char* name; signed char side; };
static const HudObject kHudObjects[] = {
    { "HealthBar", SIDE_LEFT },         // health / stamina / soul bars, top left
    { "GlobalVariables", SIDE_SPLIT },  // abilities bottom left, items bottom right, status icons
    { "obj_buffui", SIDE_SPLIT },
    { "obj_currency_ui", SIDE_SPLIT },
    { "obj_autosave_ui", SIDE_SPLIT },
    // New-ability tutorial popups: draw the ability icon at its HUD slot, so they move with it.
    { "obj_abilityicon_tutorial", SIDE_SPLIT },
    { "obj_abilityicon_tutorial2", SIDE_SPLIT },
    // Found by the GUI-object sweep (tools\gm_static\guiobjs.js + yycx86scan.js, 1.3.1):
    // the soul-energy tutorial arrow points at the energy meter (spr_tutorial_arrow2 at 400,176),
    // and the saving icon sits in the top right corner (spr_save_icon at 1700,100).
    { "obj_energymeter_tutorial", SIDE_SPLIT },
    { "obj_save_ui", SIDE_SPLIT },
};
static std::vector<signed char> g_objSide; // object index -> SIDE_*

// The split objects also draw parts of the menus: GlobalVariables draws the inventory's
// selection frame and the "Currently Equipped" comparison panel (sprite + texts) on top of the
// menu. Those must stay where the game puts them, or the frame lands beside the items. The game
// keeps the HUD objects alive in menus and just skips their drawing, so whether the gameplay HUD
// is up in this frame comes from the draw order (measured: in gameplay obj_player draws on the
// GUI first, then GlobalVariables, then HealthBar; in the inventory inv_character_info and
// oInventory draw first, then GlobalVariables; the rest menu draws no HUD object at all):
//   * a menu object drew earlier in this frame, or a split object drew a menu sprite: menu;
//   * obj_player drew earlier in this frame, or HealthBar drew in the previous frame: HUD.
// This is right in the very frame a menu opens or closes (no HUD jump for one frame).
enum : signed char { ROLE_NONE = 0, ROLE_HUD = 1, ROLE_MENU = 2 };
static const struct { const char* name; signed char role; } kSignalObjects[] = {
    { "obj_player", ROLE_HUD },
    { "inv_character_info", ROLE_MENU },
    { "oInventory", ROLE_MENU },
};
static std::vector<signed char> g_objRole; // object index -> ROLE_*
static int g_hbObj = -1;
static unsigned g_hudFrame = ~0u, g_menuFrame = ~0u; // last frame a ROLE_HUD / ROLE_MENU object drew

static void BuildHudTable() {
    static bool built = false;
    if (built) return;
    built = true;
    LoadObjectNames();
    g_objSide.assign(g_objNames.size(), 0);
    g_objRole.assign(g_objNames.size(), 0);
    for (const auto& h : kHudObjects) {
        int i = ObjectIndex(h.name);
        if (i >= 0) g_objSide[i] = h.side;
        else LogLine("[uw] hud object %s not found", h.name);
    }
    for (const auto& o : kSignalObjects) {
        int i = ObjectIndex(o.name);
        if (i >= 0) g_objRole[i] = o.role;
        else LogLine("[uw] hud signal object %s not found", o.name);
    }
    g_hbObj = ObjectIndex("HealthBar");
}

// Debug: the decision of the frame's first split draw, checked against whether HealthBar drew
// in that frame (a mismatch is a frame with the HUD in the wrong place, e.g. a one-frame jump).
static unsigned g_gateFrame = ~0u;
static bool g_gateHud = false;

static void HudGateAudit() {
    static unsigned frames = 0, bad = 0;
    if (!g_cfg.debug || g_gateFrame != g_frameNo) return;
    bool hb = g_hbFrame == g_frameNo;
    frames++;
    if (hb != g_gateHud && ++bad <= 20)
        LogLine("[audit] hud gate: frame %u split HUD %s, HealthBar %s", g_frameNo, g_gateHud ? "moved" : "kept",
            hb ? "drew" : "did not draw");
    if (frames % 3600 == 0) LogLine("[audit] hud gate: %u mismatches in %u frames", bad, frames);
}

static bool SplitHudShown() {
    if (g_menuFrame == g_frameNo) return false;
    return g_hudFrame == g_frameNo || (g_hbFrame != ~0u && g_frameNo - g_hbFrame <= 1);
}

// Sprites of the split objects that tell what is on screen: menu parts never move; the HUD's
// ability bar and item panel are only used by the debug audit (drawn but kept = a gameplay HUD
// the gate missed).
// Scene pictures of the 16:9 GUI size: SPR_BAND = a dark band, stretched over the whole width;
// SPR_SIDES = a picture with solid edges, kept as it is and continued over the side margins.
enum : signed char { SPR_OTHER = 0, SPR_MENU = 1, SPR_HUD = 2, SPR_BAND = 3, SPR_SIDES = 4 };
static const char* const kMenuSprites[] = { "spr_NEW_inventory_highlight", "spr_compare_items" };
static const char* const kHudSprites[] = { "spr_NEWabilitybar1", "spr_NEW_itemui" };
static const char* const kBandSprites[] = { "spr_title_back" };                    // behind an area's name
static const char* const kSidesSprites[] = { "spr_scoutingeye_fg",                 // vignette of the scouting eye
    "spr_nightmare_scenes", "spr_nightmare_scenes2" };                             // obj_creepyart2
static std::vector<signed char> g_sprClass; // sprite index -> SPR_*, -1 not looked up yet

static int SpriteClass(int spr) {
    if (spr < 0 || spr > 65535 || !hSprGetName || !hSprGetName->orig) return SPR_OTHER;
    if ((size_t)spr >= g_sprClass.size()) g_sprClass.resize(spr + 1, -1);
    signed char& c = g_sprClass[spr];
    if (c < 0) {
        std::string n = FormatRV(CallBuiltin(hSprGetName, { (double)spr }));
        if (n.size() >= 2 && n.front() == '"') n = n.substr(1, n.size() - 2);
        c = SPR_OTHER;
        for (auto m : kMenuSprites) if (n == m) c = SPR_MENU;
        for (auto m : kHudSprites) if (n == m) c = SPR_HUD;
        for (auto m : kBandSprites) if (n == m) c = SPR_BAND;
        for (auto m : kSidesSprites) if (n == m) c = SPR_SIDES;
    }
    return c;
}

// How far HUD elements move towards their edge, in GUI units: the full way out to the edges
// (or to the HudAspect width) for Hud=edges, half of it for Hud=between.
// Also while pillarboxed (dialogue/cutscene): the HUD keeps its place over the black bars
// instead of jumping into the 16:9 picture and back ~1 s after the dialogue ends (the
// fade-out frame + the 300 ms draw grace keep g_cine on; user report 2026-12-15).
static double HudOffset() {
    double visW = VisibleGuiWidth();
    double hudW = g_cfg.hudAspect > 0 ? std::min(visW, g_gui.h * g_cfg.hudAspect) : visW;
    return std::round(std::max(0.0, (hudW - g_gui.w) / 2) * g_cfg.hudPos);
}

// spr: the sprite drawn, -1 for text and shapes.
static int HudSideOf(void* self, int spr) {
    if (g_cfg.hudPos <= 0) return SIDE_NONE;
    BuildHudTable();
    int obj = ObjectOf(self);
    if (obj < 0 || obj >= (int)g_objSide.size()) return SIDE_NONE;
    int side = g_objSide[obj];
    if (obj == g_hbObj) g_hbFrame = g_frameNo;
    else if (g_objRole[obj] == ROLE_HUD) g_hudFrame = g_frameNo;
    else if (g_objRole[obj] == ROLE_MENU) g_menuFrame = g_frameNo;
    else if (side == SIDE_SPLIT) {
        int cls = SpriteClass(spr);
        if (cls == SPR_MENU) g_menuFrame = g_frameNo; // and what follows it in this frame
        bool shown = cls != SPR_MENU && SplitHudShown();
        if (g_gateFrame != g_frameNo) { g_gateFrame = g_frameNo; g_gateHud = shown; }
        if (!shown && cls == SPR_HUD && g_cfg.debug) AuditFinding("hud-kept", obj, spr, "split gate", 0, 0, 0, 0);
        if (!shown) return SIDE_NONE;
    }
    return side;
}

// SIDE_SPLIT objects draw elements for both sides: an element (horizontal extent l..r in GUI
// units) moves only when it clearly sits in the outer part of one half; anything reaching
// towards the middle stays, so panels and centered text keep together.
static int SplitSide(double l, double r) {
    if (l > r) std::swap(l, r);
    double w = g_gui.w;
    if (l < w * 0.30 && r < w * 0.45) return SIDE_LEFT;
    if (r > w * 0.70 && l > w * 0.55) return SIDE_RIGHT;
    return SIDE_NONE;
}

static double ShiftFor(int side) { return side == SIDE_LEFT || side == SIDE_RIGHT ? side * HudOffset() : 0; }

static void SpriteExtent(double spr, double x, double xs, double* l, double* r) {
    double w = Num(hSprW, { spr }), xo = Num(hSprXOff, { spr });
    *l = x - xo * xs;
    *r = *l + w * xs;
}

// Horizontal extent l..r of a table draw call (x coordinates only for shapes and text).
static void DrawExtent(const char* n, int argc, const RValue* a, const signed char* xs, double* l, double* r) {
    auto arg = [&](int i) { return i < argc ? rv_num(a[i]) : 0.0; };
    *l = 1e9; *r = -1e9;
    if (strcmp(n, "draw_sprite") == 0) SpriteExtent(arg(0), arg(2), 1, l, r);
    else if (strcmp(n, "draw_sprite_ext") == 0) SpriteExtent(arg(0), arg(2), arg(4), l, r);
    else if (strncmp(n, "draw_sprite_stretched", 21) == 0) { *l = arg(2); *r = *l + arg(4); }
    else if (strcmp(n, "draw_sprite_part") == 0) { *l = arg(6); *r = *l + arg(4); }
    else if (strcmp(n, "draw_sprite_part_ext") == 0 || strcmp(n, "draw_sprite_general") == 0) {
        *l = arg(6); *r = *l + arg(4) * arg(8);
    } else if (strcmp(n, "draw_surface") == 0) { *l = arg(1); *r = *l + Num(hSurfW, { arg(0) }); }
    else if (strcmp(n, "draw_surface_ext") == 0) { *l = arg(1); *r = *l + Num(hSurfW, { arg(0) }) * arg(3); }
    else if (strncmp(n, "draw_surface_stretched", 22) == 0) { *l = arg(1); *r = *l + arg(3); }
    else if (strcmp(n, "draw_surface_part") == 0) { *l = arg(5); *r = *l + arg(3); }
    else if (strcmp(n, "draw_surface_part_ext") == 0 || strcmp(n, "draw_surface_general") == 0) {
        *l = arg(5); *r = *l + arg(3) * arg(7);
    } else {
        for (int k = 0; k < 4 && xs[k] >= 0; k++) { *l = std::min(*l, arg(xs[k])); *r = std::max(*r, arg(xs[k])); }
    }
    if (*l > *r) std::swap(*l, *r);
}

// --- debug audit checks ([Debug] Debug=1, see audit.cpp) -------------------------------------

// A GUI element (extent before any HUD shift) that lies outside the centred 16:9 GUI but
// inside the visible window: off-screen parked UI that now shows in the side margins. Elements
// spanning the full 16:9 width are 16:9 images that stay pillarboxed.
static void AuditGui(void* self, const char* fn, int spr, double l, double r, double y) {
    if (l < -1 || r > g_gui.w + 1) {
        if (r > -g_gui.offX && l < g_gui.w + g_gui.offX) AuditFinding("gui-margin", ObjectOf(self), spr, fn, l, r, y, 0);
    } else if (SpansGuiWidth(l, r) && r - l > 4) {
        AuditFinding("gui-16:9-img", ObjectOf(self), spr, fn, l, r, y, 0);
    }
}

// A world draw about as wide as the 16:9 view that ends inside the wide view: an overlay sized
// for the original camera. a = offset from the camera's left edge (constant while the camera
// moves = attached to the camera), b = width.
static void AuditWorld(void* self, const char* fn, int spr, double l, double r) {
    static unsigned camFrame = ~0u;
    static double cx, cw, ch;
    if (camFrame != g_frameNo) {
        camFrame = g_frameNo;
        double cam = Num(hViewGetCam, { 0 });
        cx = Num(hCamGetX, { cam }); cw = Num(hCamGetW, { cam }); ch = Num(hCamGetH, { cam });
    }
    double w169 = ch * kAspect169, ext = r - l;
    if (ch <= 0 || cw < w169 + 2 || ext < 0.85 * w169 || ext > 1.15 * w169) return;
    if (r <= cx || l >= cx + cw || (l <= cx + 1 && r >= cx + cw - 1)) return;
    AuditFinding("cam-overlay", ObjectOf(self), spr, fn, l, r, l - cx, ext);
}

// --- diagnostics -----------------------------------------------------------------------------

// Per (object, event, sprite or -1 for other draws): call count, position range, functions
// used and for text one sample string.
struct HudStat { unsigned n = 0; double x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9; std::string funcs, text; };
static std::map<std::tuple<int, int, int>, HudStat> g_hudStats;
static DWORD g_hudDumpTick = 0;

static void HudRecord(void* self, const char* fn, double x, double y, int spr = -1, const RValue* text = nullptr) {
    int ev = (int)VarNum(hEventNumber);
    HudStat& st = g_hudStats[{ ObjectOf(self), ev, spr }];
    st.n++;
    st.x0 = std::min(st.x0, x); st.x1 = std::max(st.x1, x);
    st.y0 = std::min(st.y0, y); st.y1 = std::max(st.y1, y);
    if (st.funcs.find(fn) == std::string::npos && st.funcs.size() < 200) { st.funcs += fn; st.funcs += ' '; }
    if (text && st.text.empty()) st.text = FormatRV(*text);
}

static void HudDump() {
    if (!g_cfg.logHud || GetTickCount() - g_hudDumpTick < 4000) return;
    g_hudDumpTick = GetTickCount();
    if (g_hudStats.empty()) return;
    LoadObjectNames();
    LogLine("[hud] ---- %s", CurrentRoomName().c_str());
    for (auto& kv : g_hudStats) {
        int obj = std::get<0>(kv.first), spr = std::get<2>(kv.first);
        const char* name = obj >= 0 && obj < (int)g_objNames.size() ? g_objNames[obj].c_str() : "?";
        std::string sname = spr >= 0 && hSprGetName && hSprGetName->orig
            ? FormatRV(CallBuiltin(hSprGetName, { (double)spr })) : "";
        const HudStat& st = kv.second;
        LogLine("[hud] %-22s ev%d %-28s n=%-5u x %7.1f..%-7.1f y %6.1f..%-6.1f %s%s", name, std::get<1>(kv.first),
            sname.c_str(), st.n, st.x0, st.x1, st.y0, st.y1, st.funcs.c_str(), st.text.c_str());
    }
    g_hudStats.clear();
}

// --- pictures of the 16:9 GUI size ------------------------------------------------------------

// Continues a picture (sw x sh, drawn from left,top with xs,ys) over the side margins with its own
// edge: two columns just inside the edge, stretched outwards. Same colour and alpha, no overlap.
static void DrawSides(HookEntry* part, void* s, void* o, double id, double sub, double sw, double sh, double left, double top,
    double xs, double ys, double col, double alpha) {
    if (!part || !part->orig || sw < 8) return;
    double right = left + sw * xs, visL = -g_gui.offX - 2, visR = g_gui.w + g_gui.offX + 2;
    for (int i = 0; i < 2; i++) {
        double from = i ? right : visL, to = i ? visR : left;
        if (to - from <= 0) continue;
        double v[12] = { id, sub, i ? sw - 4 : 2, 0, 2, sh, from, top, (to - from) / 2, ys, col, alpha };
        RValue a[12], r = rv_real(0);
        int n = 0;
        for (int k = 0; k < 12; k++) if (k != 1 || part == hSprPartExt) a[n++] = rv_real(v[k]);   // surfaces have no sub-image
        CallOrig(part, &r, s, o, n, a);
    }
}

// The whole game picture drawn on the GUI by a glitch effect, sized and placed for a 16:9 picture:
//   obj_glitch_effect1 (Citadel source, Chamber boss intro): scale = GUI width / picture width from
//     0,0, too small for a wide picture -> it fills the height and is centred;
//   obj_glitch_effect_constant1 (terminals): unscaled from -50,-50 -> its 16:9 middle stays there.
// The terminal's own 16:9 screen goes on over the sides.
static bool FillGamePicture(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    static int once = -1, constant = -1, terminal = -1;
    static bool looked = false;
    if (argc < 3 || argc > 16) return false;
    int obj = ObjectOf(s);
    if (obj < 0) return false;
    if (!looked) {
        once = ObjectIndex("obj_glitch_effect1");
        constant = ObjectIndex("obj_glitch_effect_constant1");
        terminal = ObjectIndex("obj_pcterminal");
        looked = !g_objNames.empty();
    }
    if (obj != once && obj != constant && obj != terminal) return false;
    double id = rv_num(a[0]), sw = Num(hSurfW, { id }), sh = Num(hSurfH, { id });
    if (!(sw > 0 && sh > 0)) return false;
    if (obj == terminal) {
        if (argc < 8 || rv_num(a[5]) != 0) return false;
        double x = rv_num(a[1]), xs = rv_num(a[3]);
        if (xs > 0 && SpansGuiWidth(x, x + sw * xs))
            DrawSides(hSurfPartExt, s, o, id, 0, sw, sh, x, rv_num(a[2]), xs, rv_num(a[4]), rv_num(a[6]), rv_num(a[7]));
        return false;
    }
    if (id != VarNum(hAppSurf)) return false;
    RValue b[16];
    for (int i = 0; i < argc; i++) b[i] = a[i];
    if (obj == once) {
        if (argc < 5) return false;
        double k = g_gui.h / sh, kw = (VisibleGuiWidth() + 2) / sw;
        if (kw > k && kw < k * 1.01) k = kw;   // the wide picture's rounding must not leave a line at the sides
        rv_set_real(b[1], (g_gui.w - sw * k) / 2);
        rv_set_real(b[2], (g_gui.h - sh * k) / 2);
        rv_set_real(b[3], k);
        rv_set_real(b[4], k);
    } else {
        rv_set_real(b[1], rv_num(a[1]) - std::max(0.0, (sw - sh * 16 / 9) / 2));
    }
    CallOrig(e, r, s, o, argc, b);
    return true;
}

// --- table built-ins -------------------------------------------------------------------------

typedef bool (*FillFn)(HookEntry*, RValue*, void*, void*, int, RValue*);
struct DrawDesc { const char* name; signed char x[4]; signed char y; FillFn fill; };

#define X1(a) { a, -1, -1, -1 }
#define X2(a, b) { a, b, -1, -1 }
static const DrawDesc kDraws[] = {
    { "draw_sprite", X1(2), 3, nullptr },
    { "draw_sprite_ext", X1(2), 3, FillSprExt },
    { "draw_sprite_part", X1(6), 7, nullptr },
    { "draw_sprite_part_ext", X1(6), 7, nullptr },
    { "draw_sprite_stretched", X1(2), 3, FillSprStretched },
    { "draw_sprite_stretched_ext", X1(2), 3, FillSprStretched },
    { "draw_sprite_general", X1(6), 7, nullptr },
    { "draw_sprite_pos", { 2, 4, 6, 8 }, 3, nullptr },
    { "draw_text", X1(0), 1, nullptr },
    { "draw_text_ext", X1(0), 1, nullptr },
    { "draw_text_colour", X1(0), 1, nullptr },
    { "draw_text_color", X1(0), 1, nullptr },
    { "draw_text_ext_colour", X1(0), 1, nullptr },
    { "draw_text_ext_color", X1(0), 1, nullptr },
    { "draw_text_transformed", X1(0), 1, nullptr },
    { "draw_text_ext_transformed", X1(0), 1, nullptr },
    { "draw_text_transformed_colour", X1(0), 1, nullptr },
    { "draw_text_transformed_color", X1(0), 1, nullptr },
    { "draw_text_ext_transformed_colour", X1(0), 1, nullptr },
    { "draw_text_ext_transformed_color", X1(0), 1, nullptr },
    { "draw_rectangle", X2(0, 2), 1, FillRect },
    { "draw_rectangle_colour", X2(0, 2), 1, FillRect },
    { "draw_rectangle_color", X2(0, 2), 1, FillRect },
    { "draw_roundrect", X2(0, 2), 1, nullptr },
    { "draw_roundrect_ext", X2(0, 2), 1, nullptr },
    { "draw_roundrect_colour", X2(0, 2), 1, nullptr },
    { "draw_roundrect_color", X2(0, 2), 1, nullptr },
    { "draw_roundrect_colour_ext", X2(0, 2), 1, nullptr },
    { "draw_roundrect_color_ext", X2(0, 2), 1, nullptr },
    { "draw_healthbar", X2(0, 2), 1, nullptr },
    { "draw_line", X2(0, 2), 1, nullptr },
    { "draw_line_width", X2(0, 2), 1, nullptr },
    { "draw_line_colour", X2(0, 2), 1, nullptr },
    { "draw_line_color", X2(0, 2), 1, nullptr },
    { "draw_line_width_colour", X2(0, 2), 1, nullptr },
    { "draw_line_width_color", X2(0, 2), 1, nullptr },
    { "draw_triangle", { 0, 2, 4, -1 }, 1, nullptr },
    { "draw_triangle_colour", { 0, 2, 4, -1 }, 1, nullptr },
    { "draw_triangle_color", { 0, 2, 4, -1 }, 1, nullptr },
    { "draw_circle", X1(0), 1, nullptr },
    { "draw_circle_colour", X1(0), 1, nullptr },
    { "draw_circle_color", X1(0), 1, nullptr },
    { "draw_ellipse", X2(0, 2), 1, nullptr },
    { "draw_ellipse_colour", X2(0, 2), 1, nullptr },
    { "draw_ellipse_color", X2(0, 2), 1, nullptr },
    { "draw_point", X1(0), 1, nullptr },
    { "draw_point_colour", X1(0), 1, nullptr },
    { "draw_point_color", X1(0), 1, nullptr },
    { "draw_vertex", X1(0), 1, nullptr },
    { "draw_vertex_colour", X1(0), 1, nullptr },
    { "draw_vertex_color", X1(0), 1, nullptr },
    { "draw_vertex_texture", X1(0), 1, nullptr },
    { "draw_vertex_texture_colour", X1(0), 1, nullptr },
    { "draw_vertex_texture_color", X1(0), 1, nullptr },
    { "draw_surface", X1(1), 2, FillGamePicture },
    { "draw_surface_ext", X1(1), 2, FillGamePicture },
    { "draw_surface_stretched", X1(1), 2, nullptr },
    { "draw_surface_stretched_ext", X1(1), 2, nullptr },
    { "draw_surface_part", X1(5), 6, nullptr },
    { "draw_surface_part_ext", X1(5), 6, nullptr },
    { "draw_surface_general", X1(5), 6, nullptr },
};
#undef X1
#undef X2

// Parked UI net (checklist row 4): a non-HUD GUI element lying wholly outside the 16:9 GUI is
// off-screen in the original game; here the side margins are visible, so it is not drawn.
static bool ParkedOutside(void* self, int spr, double l, double r) {
    if (!(r <= 0.5 || l >= g_gui.w - 0.5) || r - l > g_gui.w) return false;
    static std::set<std::pair<int, int>> seen;
    int obj = ObjectOf(self);
    if (seen.size() < 64 && seen.insert({ obj, spr }).second) {
        LoadObjectNames();
        LogLine("[uw] parked GUI element not drawn: %s sprite %d x %g..%g",
            obj >= 0 && obj < (int)g_objNames.size() ? g_objNames[obj].c_str() : "?", spr, l, r);
    }
    return true;
}

static void H_GuiDraw(HookEntry* e, RValue* r, void* s, void* o, int argc, RValue* a) {
    const DrawDesc* d = (const DrawDesc*)e->user;
    if (!d || argc > 16) { CallOrig(e, r, s, o, argc, a); return; }
    bool sprite = strncmp(d->name, "draw_sprite", 11) == 0;
    if (!g_gui.centered || !InGuiEvent()) {
        if (g_cfg.debug && g_gui.centered && InWorldDrawEvent()) {
            double l, rr;
            DrawExtent(d->name, argc, a, d->x, &l, &rr);
            AuditWorld(s, d->name, sprite ? (int)rv_num(a[0]) : -1, l, rr);
        }
        CallOrig(e, r, s, o, argc, a);
        return;
    }
    NoteCineDraw(s);
    if (d->fill && d->fill(e, r, s, o, argc, a)) return;
    if (g_cfg.logHud && d->x[0] < argc && d->y < argc) {
        bool text = strncmp(d->name, "draw_text", 9) == 0;
        HudRecord(s, d->name, rv_num(a[d->x[0]]), rv_num(a[d->y]), sprite ? (int)rv_num(a[0]) : -1,
            text && argc > 2 ? &a[2] : nullptr);
    }
    int side = HudSideOf(s, sprite ? (int)rv_num(a[0]) : -1);
    if (side == SIDE_SPLIT || g_cfg.debug) {
        double l, rr;
        DrawExtent(d->name, argc, a, d->x, &l, &rr);
        if (g_cfg.debug) AuditGui(s, d->name, sprite ? (int)rv_num(a[0]) : -1, l, rr, d->y < argc ? rv_num(a[d->y]) : 0);
        if (side == SIDE_SPLIT) side = SplitSide(l, rr);
    }
    double shift = ShiftFor(side);
    if (side == SIDE_NONE && d->x[0] < argc && (sprite || d->x[1] >= 0 || strncmp(d->name, "draw_surface", 12) == 0)) {
        double ax = rv_num(a[d->x[0]]);
        if (ax < 0 || ax > g_gui.w) {
            double l, rr;
            DrawExtent(d->name, argc, a, d->x, &l, &rr);
            if (ParkedOutside(s, sprite ? (int)rv_num(a[0]) : -1, l, rr)) return;
        }
    }
    if (shift == 0) { CallOrig(e, r, s, o, argc, a); return; }
    RValue b[16];
    for (int i = 0; i < argc; i++) b[i] = a[i];
    for (int k = 0; k < 4 && d->x[k] >= 0; k++)
        if (d->x[k] < argc && rv_is_number(b[d->x[k]])) rv_set_real(b[d->x[k]], rv_num(b[d->x[k]]) + shift);
    CallOrig(e, r, s, o, argc, b);
}

// --- YYC fast paths --------------------------------------------------------------------------
// YYC calls a few draw functions straight into the runner instead of through the table:
//   YYGML_draw_sprite(CInstance* self, int spr, int sub, float x, float y)
//   YYGML_draw_sprite_ext(CInstance* self, int spr, int sub, float x, float y,
//                         float xs, float ys, float rot, int col, float alpha)
//   draw_rectangle(float x1, float y1, float x2, float y2, int outline)   (current colour)
// The addresses are for this game build; each detour checks the code bytes first.
typedef int(__cdecl* TDrawSprFast)(void*, int, int, float, float);
typedef int(__cdecl* TDrawSprExtFast)(void*, int, int, float, float, float, float, float, int, float);
typedef int(__cdecl* TDrawRectFast)(float, float, float, float, int);
static TDrawSprFast g_drawSprFast = nullptr;
static TDrawSprExtFast g_drawSprExtFast = nullptr;
static TDrawRectFast g_drawRectFast = nullptr;

static int __cdecl D_DrawSprFast(void* self, int spr, int sub, float x, float y) {
    g_hookCalls++;
    {
        ModTimer t;
        if (g_gui.centered && InGuiEvent()) {
            NoteCineDraw(self);
            if (g_cfg.logHud) HudRecord(self, "draw_sprite*", x, y, spr);
            int side = HudSideOf(self, spr);
            if (side == SIDE_SPLIT || g_cfg.debug) {
                double l, r;
                SpriteExtent(spr, x, 1, &l, &r);
                if (g_cfg.debug) AuditGui(self, "draw_sprite*", spr, l, r, y);
                if (side == SIDE_SPLIT) side = SplitSide(l, r);
            }
            if (side == SIDE_NONE && (x < 0 || x > g_gui.w)) {
                double l, r;
                SpriteExtent(spr, x, 1, &l, &r);
                if (ParkedOutside(self, spr, l, r)) return 0;
            }
            x += (float)ShiftFor(side);
        } else if (g_cfg.debug && g_gui.centered && InWorldDrawEvent()) {
            double l, r;
            SpriteExtent(spr, x, 1, &l, &r);
            AuditWorld(self, "draw_sprite*", spr, l, r);
        }
    }
    return g_drawSprFast(self, spr, sub, x, y);
}

static int __cdecl D_DrawSprExtFast(void* self, int spr, int sub, float x, float y, float xs, float ys, float rot,
    int col, float alpha) {
    g_hookCalls++;
    ModTimer t;
    if (g_gui.centered && !InGuiEvent()) {
        if (g_cfg.debug && rot == 0 && InWorldDrawEvent()) {
            double l, r;
            SpriteExtent(spr, x, xs, &l, &r);
            if (l > r) std::swap(l, r);
            AuditWorld(self, "draw_sprite_ext*", spr, l, r);
        }
    } else if (g_gui.centered) {
        NoteCineDraw(self);
        bool filled = false;
        if (rot == 0 && xs > 0 && ys > 0) {
            double sw = Num(hSprW, { (double)spr });
            double xo = Num(hSprXOff, { (double)spr });
            double left = x - xo * xs;
            if (sw > 0 && SpansGuiWidth(left, left + sw * xs)) {
                double sh = Num(hSprH, { (double)spr });
                double yo = Num(hSprYOff, { (double)spr });
                double visW = VisibleGuiWidth();
                static int lastLogged = -1;
                if (g_cfg.logCalls && spr != lastLogged) {
                    lastLogged = spr;
                    LogLine("[uw] gui sprite %d %gx%g at %g,%g scale %g,%g", spr, sw, sh, x, y, xs, ys);
                }
                double nxs, nl;
                int cls = SpriteClass(spr);
                if (cls == SPR_SIDES) {
                    if (alpha > 0) DrawSides(hSprPartExt, self, self, spr, sub, sw, sh, left, y - yo * ys, xs, ys, col, alpha);
                    filled = true;
                } else if (FillCover(sw, left, sw * xs, &nxs, &nl, cls == SPR_BAND)) {
                    // Solid fill or dimmer: widen it over the side margins.
                    x = (float)(nl + xo * nxs);
                    xs = (float)nxs;
                    filled = true;
                } else if (sh > 0 && std::fabs(sw / sh - visW / g_gui.h) < 0.03 && std::fabs(sw * xs - g_gui.w) < 4) {
                    // Wide screen capture (pause/menu backdrop) fitted to the 16:9 width: fill the
                    // whole visible width instead, keeping its aspect.
                    double k = visW / (sw * xs);
                    double top = y - yo * ys, h = sh * ys;
                    double nys = ys * k, nxs = xs * k;
                    double ntop = top <= 0.5 ? top : (top + h / 2) - sh * nys / 2;
                    x = (float)(-g_gui.offX + xo * nxs);
                    y = (float)(ntop + yo * nys);
                    xs = (float)nxs;
                    ys = (float)nys;
                    filled = true;
                }
            }
        }
        if (!filled) {
            if (g_cfg.logHud) HudRecord(self, "draw_sprite_ext*", x, y, spr);
            int side = HudSideOf(self, spr);
            if (side == SIDE_SPLIT || g_cfg.debug) {
                double l, r;
                SpriteExtent(spr, x, xs, &l, &r);
                if (l > r) std::swap(l, r);
                if (g_cfg.debug) AuditGui(self, "draw_sprite_ext*", spr, l, r, y);
                if (side == SIDE_SPLIT) side = SplitSide(l, r);
            }
            if (side == SIDE_NONE && rot == 0 && (x < 0 || x > g_gui.w)) {
                double l, r;
                SpriteExtent(spr, x, xs, &l, &r);
                if (l > r) std::swap(l, r);
                if (ParkedOutside(self, spr, l, r)) return 0;
            }
            x += (float)ShiftFor(side);
        }
    }
    g_modTicks += g_timing ? QpcNow() - g_modT0 : 0;
    int ret = g_drawSprExtFast(self, spr, sub, x, y, xs, ys, rot, col, alpha);
    if (g_timing) g_modT0 = QpcNow();
    return ret;
}

static int __cdecl D_DrawRectFast(float x1, float y1, float x2, float y2, int outline) {
    g_hookCalls++;
    {
        ModTimer t;
        if (g_gui.centered && InGuiEvent()) {
            float lo = std::min(x1, x2), hi = std::max(x1, x2);
            if (SpansGuiWidth(lo, hi)) {
                float nl = (float)(-g_gui.offX - 2), nh = (float)(g_gui.w + g_gui.offX + 2);
                if (x1 <= x2) { x1 = nl; x2 = nh; } else { x1 = nh; x2 = nl; }
            } else if (ParkedOutside(nullptr, -1, lo, hi)) {
                // Off-screen in the original: obj_controller_ripple paints black strips at -200..0
                // and 1920..2120 when the game runs in a window.
                return 0;
            } else {
                // No instance argument, so the drawing object is unknown: never moved with the
                // HUD (the gameplay HUD does not use it).
                if (g_cfg.logHud) HudRecord(nullptr, "draw_rectangle*", x1, y1);
                if (g_cfg.debug) AuditGui(nullptr, "draw_rectangle*", -1, lo, hi, y1);
            }
        } else if (g_cfg.debug && g_gui.centered && InWorldDrawEvent()) {
            AuditWorld(nullptr, "draw_rectangle*", -1, std::min(x1, x2), std::max(x1, x2));
        }
    }
    return g_drawRectFast(x1, y1, x2, y2, outline);
}

void UltrawideRegister() {
    hWinW = FindOnly("window_get_width");
    hWinH = FindOnly("window_get_height");
    hRoom = FindOnly("room", true);
    hRoomW = FindOnly("room_width", true);
    hRoomH = FindOnly("room_height", true);
    hAppSurf = FindOnly("application_surface", true);
    hSurfW = FindOnly("surface_get_width");
    hSurfH = FindOnly("surface_get_height");
    hCamSetPos = AddFunc("camera_set_view_pos", H_CamSetPos);
    hGuiMax = FindOnly("display_set_gui_maximize");
    hEventType = FindOnly("event_type", true);
    hEventNumber = FindOnly("event_number", true);
    hSprW = FindOnly("sprite_get_width");
    hSprXOff = FindOnly("sprite_get_xoffset");
    hSprH = FindOnly("sprite_get_height");
    hSprYOff = FindOnly("sprite_get_yoffset");
    hObjExists = FindOnly("object_exists");
    hObjGetName = FindOnly("object_get_name");
    hInstExists = FindOnly("instance_exists");
    hVarInstGet = FindOnly("variable_instance_get");
    hRoomGoto = FindOnly("room_goto");
    hDeactObj = FindOnly("instance_deactivate_object");
    hCreateDepth = FindOnly("instance_create_depth");
    hActObj = FindOnly("instance_activate_object");
    hVarInstSet = FindOnly("variable_instance_set");
    hGlobGet = FindOnly("variable_global_get");
    hGlobSet = FindOnly("variable_global_set");
    hObjIndex = FindOnly("object_index", true);
    hSprGetName = FindOnly("sprite_get_name");

    hCamSetSize = AddFunc("camera_set_view_size", H_CamSetSize);
    hSurfResize = AddFunc("surface_resize", H_SurfResize);
    AddFunc("view_set_camera", H_ViewSetCamera);
    AddFunc("display_set_gui_size", H_GuiSize);
    AddFunc("display_set_gui_maximize", H_GuiMaximize);
    AddFunc("display_set_gui_maximise", H_GuiMaximize);
    AddFunc("display_get_gui_width", H_GuiGetW);
    AddFunc("display_get_gui_height", H_GuiGetH);
    hViewGetCam = AddFunc("view_get_camera", H_CamQuery);
    hCamGetW = AddFunc("camera_get_view_width", H_CamQuery);
    hCamGetH = AddFunc("camera_get_view_height", H_CamQuery);
    hCamGetX = AddFunc("camera_get_view_x", H_CamQuery);
    hCamGetY = AddFunc("camera_get_view_y", H_CamQuery);
    for (const auto& d : kDraws) {
        HookEntry* h = AddFunc(d.name, H_GuiDraw);
        h->user = &d;
        if (!strcmp(d.name, "draw_sprite_part_ext")) hSprPartExt = h;
        if (!strcmp(d.name, "draw_surface_part_ext")) hSurfPartExt = h;
    }
}

void UltrawidePostInstall() {
    InstallCameraEvents();
    if (SimHas("miss:fastpaths")) {
        LogLine("[simulate] fast paths treated as changed by a game update");
        LogLine("[uw] fast paths: draw_sprite NOT hooked, draw_sprite_ext NOT hooked, draw_rectangle NOT hooked");
        return;
    }
    g_drawSprFast = (TDrawSprFast)InlineHookRva(0xBE50120, "56 8b 74 24 10 85 f6 79 13 8b 4c 24 08 e8", 5,
        (void*)D_DrawSprFast);
    g_drawSprExtFast = (TDrawSprExtFast)InlineHookRva(0xBE50190, "56 8b 74 24 10 85 f6 79 13 8b 4c 24", 5,
        (void*)D_DrawSprExtFast);
    g_drawRectFast = (TDrawRectFast)InlineHookRva(0xBE52190,
        "ff 74 24 14 a1 ?? ?? ?? ?? f3 0f 10 44 24 14 50 50 50 50", 9, (void*)D_DrawRectFast);
    LogLine("[uw] fast paths: draw_sprite %s, draw_sprite_ext %s, draw_rectangle %s",
        g_drawSprFast ? "hooked" : "NOT hooked", g_drawSprExtFast ? "hooked" : "NOT hooked",
        g_drawRectFast ? "hooked" : "NOT hooked");
    LogLine("[uw] event_type var %s, gui maximize %s, hud %s (aspect %g)",
        (hEventType && hEventType->found) ? "ok" : "missing", (hGuiMax && hGuiMax->found) ? "ok" : "missing",
        HudModeName(), g_cfg.hudAspect);
}
