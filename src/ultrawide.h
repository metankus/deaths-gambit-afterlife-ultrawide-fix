#pragma once
#include <string>

#define UW_VERSION "1.3.2"

// [Debug] Simulate list contains this token (debug only).
inline bool SimHas(const std::string& tok);
void CrashFilterRearm(); // main.cpp
struct Config {
    bool enabled = true;
    double hudPos = 0.5;    // [Ultrawide] Hud: 0 = center, 0.5 = between (default), 1 = edges (share of the way out)
    double hudAspect = 0;   // [Ultrawide] HudAspect: width of the HUD area at "edges" as an aspect ratio, 0 = whole screen
    bool log = true;
    bool logCalls = false;
    bool logHud = false;    // [Debug] LogHud: which object draws where on the GUI
    bool debug = false;     // [Debug] Debug: audit for ultrawide problems + per-frame cost, F8 window shapes
    bool fakePad = false;   // [Debug] FakePad (with Debug=1): virtual gamepad on the numeric keypad for tests
    bool dialoguePillarbox = true; // [Ultrawide] Dialogues: pillarbox (default) = 16:9 during dialogues/cutscenes, wide = keep wide
    std::string pillarboxObjects;  // [Debug] PillarboxObjects: comma list replacing the built-in dialogue/cutscene objects
    bool census = false;           // [Debug] Census: log which object types appear/disappear (finds dialogue objects)
    int warpRoom = -1;             // [Debug] WarpRoom: room index to go to first (room_goto)
    int camTrace = 0;              // [Debug] CamTrace: log the first N camera_set_view_size calls (object, asked, result, game globals)
    std::string warpTo;            // [Debug] WarpTo: the player goes to this object's first instance (auto once, F7 again)
    std::string deactivate;        // [Debug] Deactivate: objects kept deactivated (enemies during tests)
    std::string simulate;          // [Debug] Simulate: fault injection, comma list - noplayer (obj_player missing when a dialogue
                                   // ends), tickstall (frame tick stops after the warp), readonly (game folder not writable),
                                   // crash (5 s after the player appears), fault:<part> (that per-frame part faults), miss:<builtin>|fastpaths
                                   // (as if a game update removed it)
    std::string kill;              // [Debug] Kill=<var,...>: first of those found on the player / GlobalVariables / global set to 0, 6 s after arriving
    std::string spawn;             // [Debug] Spawn: objects created next to the player once, 4 s after arriving
};
extern Config g_cfg;

void UltrawideRegister();
void UltrawidePostInstall();

// main.cpp: re-reads Hud / HudAspect when ultrawide.ini changed (checked every two seconds).
void ConfigPoll();
const char* HudModeName();

// Debug timing diagnostics (timing.cpp).
extern int g_debugGameSpeed;
extern bool g_debugLogTiming;
void TimingRegister();
void TimingTick();

// Debug audit (audit.cpp), [Debug] Debug=1.
void AuditRegister();
void AuditFrame();
void FakePadRegister();  // virtual gamepad hooks ([Debug] FakePad=1), also usable with Enabled=0
void FakePadFrame();
// kind: short problem class; obj: object index (-1 unknown); l..r: horizontal extent;
// a, b: extra numbers for the log line (meaning depends on kind).
void AuditFinding(const char* kind, int obj, int spr, const char* fn, double l, double r, double a, double b);
void AuditRoomChange(const char* room);
const char* ObjectNameOf(int obj);   // ultrawide.cpp

inline bool SimHas(const std::string& tok) {
    return g_cfg.debug && ("," + g_cfg.simulate + ",").find("," + tok + ",") != std::string::npos;
}
