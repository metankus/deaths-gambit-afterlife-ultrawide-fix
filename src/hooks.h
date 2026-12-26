#pragma once
#include "gm.h"
#include <cstddef>
#include <string>
#include <vector>

struct HookEntry;
typedef void (*FuncHandler)(HookEntry* e, RValue* r, void* self, void* other, int argc, RValue* args);
typedef bool (*GetHandler)(HookEntry* e, void* self, int ai, RValue* out);
typedef bool (*SetHandler)(HookEntry* e, void* self, int ai, RValue* val);

enum LogLevel { LOG_NONE = 0, LOG_RARE = 1, LOG_FREQ = 2, LOG_NOISY = 3 };

struct HookEntry {
    const char* name = nullptr;
    bool isVar = false;
    bool hook = true;        // false: only resolve the original pointer, don't redirect
    int logLevel = LOG_NONE;

    FuncHandler fh = nullptr;
    GetHandler gh = nullptr;
    SetHandler sh = nullptr;

    TRoutine orig = nullptr;
    TGetVar origGet = nullptr;
    TSetVar origSet = nullptr;

    const void* user = nullptr; // handler-specific data
    bool found = false;
    std::vector<uintptr_t> nameAddrs;
    unsigned long long calls = 0;
};

struct Module {
    uint8_t* base = nullptr;
    uint8_t* text = nullptr; size_t textSize = 0;
    uint8_t* rdata = nullptr; size_t rdataSize = 0;
    uint8_t* data = nullptr; size_t dataSize = 0;
    bool InText(uintptr_t p) const { return p >= (uintptr_t)text && p < (uintptr_t)text + textSize; }
    bool InRData(uintptr_t p) const { return p >= (uintptr_t)rdata && p < (uintptr_t)rdata + rdataSize; }
    bool InData(uintptr_t p) const { return p >= (uintptr_t)data && p < (uintptr_t)data + dataSize; }
};
extern Module g_mod;

// Registration API (call before InstallHooks).
HookEntry* AddFunc(const char* name, FuncHandler h, int logLevel = LOG_NONE);
HookEntry* AddVar(const char* name, GetHandler g, SetHandler s, int logLevel = LOG_NONE);
HookEntry* FindOnly(const char* name, bool isVar = false); // resolve original, no redirect

bool InitModule(void* image = nullptr); // image: another loaded copy of the game exe (tests\host.cpp)
int InstallHooks(); // returns number of entries resolved
extern const char* g_simMissName;

// Time spent in the mod's own code ([Debug] Debug=1). Handlers run with the clock started by
// the dispatcher; calling the game's original through CallOrig pauses it, so only the mod's
// own work is counted.
extern bool g_timing;
extern long long g_modTicks, g_modT0;
extern unsigned g_hookCalls;
long long QpcNow();
struct ModTimer {
    ModTimer() { if (g_timing) g_modT0 = QpcNow(); }
    ~ModTimer() { if (g_timing) g_modTicks += QpcNow() - g_modT0; }
};

// Call the original implementation of a hooked builtin from its handler.
inline void CallOrig(HookEntry* e, RValue* r, void* self, void* other, int argc, RValue* args) {
    if (!g_timing) { e->orig(r, self, other, argc, args); return; }
    g_modTicks += QpcNow() - g_modT0;
    e->orig(r, self, other, argc, args);
    g_modT0 = QpcNow();
}
RValue CallBuiltin(HookEntry* e, std::initializer_list<double> args);
double CallBuiltinNum(HookEntry* e, std::initializer_list<double> args);

// Compiled game code by name. The table of { name, function, slot } is in the executable itself.
void InitSymbols();
uintptr_t GmlFunction(const char* name);   // 0 = not there
// Object events: void f(self, other). Every call of the event goes to g_eventHandler with `idx`;
// returns the function that runs the original, or nullptr (not found / code differs).
typedef void(__cdecl* TEvent)(void* self, void* other);
extern void (*g_eventHandler)(int idx, void* self, void* other);
TEvent HookGmlEvent(const char* name, int idx);
constexpr const char* kGmlPrologue = "55 89 e5 53 57"; // push ebp; mov ebp,esp; push ebx; push edi

// Debug helpers.
std::string CallerChain(void** esp, int maxNames);
uintptr_t FirstGmlCaller(void** esp);
std::string RawChain(void** esp, int n);
std::string SymbolFor(uintptr_t addr);
std::string FormatRV(const RValue& v);
std::string FormatArgs(int argc, const RValue* args);

extern std::vector<HookEntry*> g_hooks;
extern bool g_logCalls;

// Detour a function of the executable at a fixed RVA (this game build only). The first
// `steal` bytes must be whole, position-independent instructions and match `sigHex`
// ("??" matches any byte, e.g. relocated absolute addresses).
// Returns a trampoline that runs the original, or nullptr when the bytes do not match.
void* InlineHookRva(uintptr_t rva, const char* sigHex, size_t steal, void* detour);
