// Locates GameMaker built-in registrations inside the YYC executable and redirects them.
//
// The runner registers every built-in at startup with code of the form
//   push usage ; push argc ; push <F_Impl> ; push "<name>" ; call Function_Add
//   push <setter|0> ; push <getter> ; push "<name>" ; call Variable_BuiltIn_Add
// Compiled game code only ever reaches built-ins through the table filled by those calls,
// so rewriting the <F_Impl>/<getter>/<setter> immediates before the runner starts redirects
// every call the game makes.
#include "hooks.h"
#include "log.h"
#include <windows.h>
#include <algorithm>
#include <functional>
#include <cstdio>
#include <cstring>
#include <unordered_map>

Module g_mod;
std::vector<HookEntry*> g_hooks;
bool g_logCalls = false;

static void* g_funcThunk = nullptr;
static void* g_getThunk = nullptr;
static void* g_setThunk = nullptr;

HookEntry* AddFunc(const char* name, FuncHandler h, int logLevel) {
    for (auto* e : g_hooks) if (!e->isVar && strcmp(e->name, name) == 0) {
        if (h) e->fh = h;
        if (logLevel > e->logLevel) e->logLevel = logLevel;
        e->hook = true;
        return e;
    }
    auto* e = new HookEntry();
    e->name = name; e->fh = h; e->logLevel = logLevel;
    g_hooks.push_back(e);
    return e;
}

HookEntry* AddVar(const char* name, GetHandler g, SetHandler s, int logLevel) {
    for (auto* e : g_hooks) if (e->isVar && strcmp(e->name, name) == 0) {
        if (g) e->gh = g;
        if (s) e->sh = s;
        if (logLevel > e->logLevel) e->logLevel = logLevel;
        e->hook = true;
        return e;
    }
    auto* e = new HookEntry();
    e->name = name; e->isVar = true; e->gh = g; e->sh = s; e->logLevel = logLevel;
    g_hooks.push_back(e);
    return e;
}

HookEntry* FindOnly(const char* name, bool isVar) {
    for (auto* e : g_hooks) if (e->isVar == isVar && strcmp(e->name, name) == 0) return e;
    auto* e = new HookEntry();
    e->name = name; e->isVar = isVar; e->hook = false;
    g_hooks.push_back(e);
    return e;
}

bool InitModule(void* image) {
    g_mod.base = image ? (uint8_t*)image : (uint8_t*)GetModuleHandleW(nullptr);
    auto* dos = (IMAGE_DOS_HEADER*)g_mod.base;
    auto* nt = (IMAGE_NT_HEADERS32*)(g_mod.base + dos->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        char n[9] = {}; memcpy(n, sec->Name, 8);
        uint8_t* p = g_mod.base + sec->VirtualAddress;
        size_t sz = sec->Misc.VirtualSize;
        if (!strcmp(n, ".text")) { g_mod.text = p; g_mod.textSize = sz; }
        else if (!strcmp(n, ".rdata")) { g_mod.rdata = p; g_mod.rdataSize = sz; }
        else if (!strcmp(n, ".data")) { g_mod.data = p; g_mod.dataSize = sz; }
    }
    return g_mod.text && g_mod.rdata && g_mod.data;
}

// Find every NUL-terminated string that is also NUL-preceded inside .rdata (the runner
// often holds several copies of the same name).
static std::vector<uintptr_t> FindAllCStrings(const char* str) {
    std::vector<uintptr_t> out;
    const uint8_t* s = (const uint8_t*)str;
    size_t n = strlen(str) + 1;
    uint8_t* start = g_mod.rdata;
    uint8_t* end = g_mod.rdata + g_mod.rdataSize;
    std::boyer_moore_horspool_searcher<const uint8_t*> searcher(s, s + n);
    auto it = start;
    while (true) {
        it = std::search(it, end, searcher);
        if (it == end) break;
        out.push_back((uintptr_t)it);   // no NUL needed before it: merged string tails, "application_surface" after a double (2026-12-23); callers check the code around
        ++it;
    }
    return out;
}

static uint8_t* FindCString(const char* str) {
    auto v = FindAllCStrings(str);
    return v.empty() ? nullptr : (uint8_t*)v.front();
}

// ---------------------------------------------------------------------------------------
// Thunks: each hooked built-in gets a 10-byte stub "mov eax, idx ; jmp Common*Thunk".

extern "C" void __cdecl DispatchFunc(int idx, void** esp, RValue* r, void* self, void* other, int argc, RValue* args);
extern "C" bool __cdecl DispatchGet(int idx, void* self, int ai, RValue* out);
extern "C" bool __cdecl DispatchSet(int idx, void* self, int ai, RValue* val);

__declspec(naked) static void CommonFuncThunk() {
    __asm {
        mov ecx, esp
        push dword ptr [esp + 20]   // args
        push dword ptr [esp + 20]   // argc
        push dword ptr [esp + 20]   // other
        push dword ptr [esp + 20]   // self
        push dword ptr [esp + 20]   // result
        push ecx                    // esp at entry
        push eax                    // hook index
        call DispatchFunc
        add esp, 28
        ret
    }
}

__declspec(naked) static void CommonGetThunk() {
    __asm {
        push dword ptr [esp + 12]   // out
        push dword ptr [esp + 12]   // arrayIndex
        push dword ptr [esp + 12]   // self
        push eax
        call DispatchGet
        add esp, 16
        ret
    }
}

__declspec(naked) static void CommonSetThunk() {
    __asm {
        push dword ptr [esp + 12]
        push dword ptr [esp + 12]
        push dword ptr [esp + 12]
        push eax
        call DispatchSet
        add esp, 16
        ret
    }
}

static uint8_t* g_stubMem = nullptr;
static size_t g_stubUsed = 0;

static void* MakeStub(int idx, void* target) {
    if (!g_stubMem) {
        g_stubMem = (uint8_t*)VirtualAlloc(nullptr, 64 * 1024, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        g_stubUsed = 0;
    }
    uint8_t* p = g_stubMem + g_stubUsed;
    g_stubUsed += 16;
    p[0] = 0xB8; *(int32_t*)(p + 1) = idx;
    p[5] = 0xE9; *(int32_t*)(p + 6) = (int32_t)((uint8_t*)target - (p + 10));
    return p;
}

static void PatchImm(uint32_t* imm, uint32_t value) {
    DWORD old;
    VirtualProtect(imm, 4, PAGE_EXECUTE_READWRITE, &old);
    *imm = value;
    VirtualProtect(imm, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), imm, 4);
}

struct Site {
    uint8_t* at;           // address of the "68 X 68 N E8" pattern
    uintptr_t callTarget;
};

const char* g_simMissName = nullptr; // [Debug] Simulate=miss:<builtin>: resolve it as if a game update removed it

int InstallHooks() {
    // 1) Resolve every wanted name string.
    std::unordered_map<uintptr_t, std::vector<HookEntry*>> byName;
    for (auto* e : g_hooks) {
        e->nameAddrs = FindAllCStrings(e->name);
        for (auto a : e->nameAddrs) byName[a].push_back(e);
        if (e->nameAddrs.empty()) LogLine("[scan] name string not found: %s", e->name);
    }
    // Anchors to identify Function_Add / Variable_BuiltIn_Add.
    auto anchorF = FindAllCStrings("camera_set_view_size");
    auto anchorV = FindAllCStrings("view_wview");
    auto isIn = [](const std::vector<uintptr_t>& v, uintptr_t x) { return std::find(v.begin(), v.end(), x) != v.end(); };

    // 2) One pass over .text collecting "68 X 68 N E8 rel32" sites for wanted names.
    std::unordered_map<uintptr_t, std::vector<Site>> sites;
    uintptr_t funcAdd = 0, varAdd = 0;
    uint8_t* p = g_mod.text;
    uint8_t* end = g_mod.text + g_mod.textSize - 16;
    for (; p < end; p++) {
        if (p[0] != 0x68 || p[5] != 0x68 || p[10] != 0xE8) continue;
        uintptr_t n = *(uint32_t*)(p + 6);
        uintptr_t tgt = (uintptr_t)(p + 15) + *(int32_t*)(p + 11);
        if (isIn(anchorF, n)) funcAdd = tgt;
        if (isIn(anchorV, n)) varAdd = tgt;
        if (byName.count(n)) sites[n].push_back({ p, tgt });
    }
    LogLine("[scan] Function_Add=%p Variable_BuiltIn_Add=%p", (void*)funcAdd, (void*)varAdd);
    if (!funcAdd || !varAdd) return 0;

    // 3) Patch.
    int resolved = 0;
    for (size_t idx = 0; idx < g_hooks.size(); idx++) {
        HookEntry* e = g_hooks[idx];
        if (g_simMissName && strcmp(e->name, g_simMissName) == 0) { LogLine("[simulate] %s treated as not found", e->name); LogLine("[scan] could not resolve %s", e->name); continue; }
        std::vector<Site> cands;
        for (auto a : e->nameAddrs) { auto it = sites.find(a); if (it != sites.end()) cands.insert(cands.end(), it->second.begin(), it->second.end()); }
        if (cands.empty()) { LogLine("[scan] no registration for %s", e->name); continue; }
        for (auto& site : cands) {
            uint32_t* xImm = (uint32_t*)(site.at + 1);
            if (!e->isVar && site.callTarget == funcAdd) {
                if (!g_mod.InText(*xImm)) continue;
                e->orig = (TRoutine)(uintptr_t)*xImm;
                e->found = true;
                if (e->hook) PatchImm(xImm, (uint32_t)(uintptr_t)MakeStub((int)idx, CommonFuncThunk));
                break;
            }
            if (e->isVar && site.callTarget == varAdd) {
                if (!g_mod.InText(*xImm)) continue;
                e->origGet = (TGetVar)(uintptr_t)*xImm;
                uint32_t* sImm = nullptr;
                if (site.at[-5] == 0x68 && g_mod.InText(*(uint32_t*)(site.at - 4))) {
                    sImm = (uint32_t*)(site.at - 4);
                    e->origSet = (TSetVar)(uintptr_t)*sImm;
                }
                e->found = true;
                if (e->hook) {
                    PatchImm(xImm, (uint32_t)(uintptr_t)MakeStub((int)idx, CommonGetThunk));
                    if (sImm) PatchImm(sImm, (uint32_t)(uintptr_t)MakeStub((int)idx, CommonSetThunk));
                }
                break;
            }
        }
        if (e->found) resolved++;
        else LogLine("[scan] could not resolve %s", e->name);
    }
    return resolved;
}

RValue CallBuiltin(HookEntry* e, std::initializer_list<double> args) {
    RValue a[8];
    int n = 0;
    for (double d : args) { if (n < 8) a[n++] = rv_real(d); }
    RValue r = rv_real(0);
    if (e && e->orig) e->orig(&r, nullptr, nullptr, n, a);
    return r;
}

double CallBuiltinNum(HookEntry* e, std::initializer_list<double> args) {
    RValue r = CallBuiltin(e, args);
    return rv_num(r);
}

// ---------------------------------------------------------------------------------------
// Symbols: the YYC executable carries a table { name, func, slot } for every
// compiled script/event, which lets us name the caller of a built-in.

static std::vector<std::pair<uintptr_t, const char*>> g_syms;
static uintptr_t g_gmlLo = 0, g_gmlHi = 0;

void InitSymbols() {
    if (!g_syms.empty()) return;
    uint8_t* anchor = FindCString("gml_Script_window_resizeViewToWindow");
    if (!anchor) { LogLine("[sym] anchor not found"); return; }
    uint32_t* d = (uint32_t*)g_mod.data;
    size_t n = g_mod.dataSize / 4 - 3;
    auto valid = [&](uint32_t* q) {
        if (q < (uint32_t*)g_mod.data || q + 3 > (uint32_t*)(g_mod.data + g_mod.dataSize)) return false;
        return g_mod.InRData(q[0]) && strncmp((const char*)(uintptr_t)q[0], "gml_", 4) == 0 && g_mod.InText(q[1]);
    };
    for (size_t i = 0; i < n; i++) {
        if (d[i] != (uint32_t)(uintptr_t)anchor) continue;
        uint32_t* q = d + i;
        if (!valid(q) || !g_mod.InData(q[2])) continue;
        while (valid(q - 3)) q -= 3;
        while (valid(q)) { g_syms.push_back({ q[1], (const char*)(uintptr_t)q[0] }); q += 3; }
        break;
    }
    std::sort(g_syms.begin(), g_syms.end());
    if (!g_syms.empty()) { g_gmlLo = g_syms.front().first; g_gmlHi = g_syms.back().first + 0x10000; }
    LogLine("[sym] %u gml symbols", (unsigned)g_syms.size());
}

uintptr_t GmlFunction(const char* name) {
    for (auto& s : g_syms) if (strcmp(s.second, name) == 0) return s.first;
    return 0;
}

void (*g_eventHandler)(int idx, void* self, void* other) = nullptr;
extern "C" void __cdecl DispatchEvent(int idx, void* self, void* other) { g_eventHandler(idx, self, other); }

__declspec(naked) static void CommonEventThunk() {
    __asm {
        push dword ptr [esp + 8]    // other
        push dword ptr [esp + 8]    // self
        push eax                    // event index
        call DispatchEvent
        add esp, 12
        ret
    }
}

TEvent HookGmlEvent(const char* name, int idx) {
    uintptr_t f = GmlFunction(name);
    if (!f) { LogLine("[hook] %s not found", name); return nullptr; }
    return (TEvent)InlineHookRva(f - (uintptr_t)g_mod.base, kGmlPrologue, 5, MakeStub(idx, CommonEventThunk));
}

std::string SymbolFor(uintptr_t addr) {
    if (g_syms.empty() || addr < g_gmlLo || addr >= g_gmlHi) return "?";
    auto it = std::upper_bound(g_syms.begin(), g_syms.end(), std::make_pair(addr, (const char*)nullptr),
        [](const auto& a, const auto& b) { return a.first < b.first; });
    if (it == g_syms.begin()) return "?";
    --it;
    char buf[300];
    snprintf(buf, sizeof buf, "%s+%x", it->second, (unsigned)(addr - it->first));
    return buf;
}

uintptr_t FirstGmlCaller(void** esp) {
    if (!g_gmlLo) return 0;
    for (int i = 1; i < 256; i++) {
        uintptr_t v = (uintptr_t)esp[i];
        if (v >= g_gmlLo && v < g_gmlHi) return v;
    }
    return 0;
}

std::string CallerChain(void** esp, int maxNames) {
    std::string out;
    if (!g_gmlLo) return out;
    std::string last;
    int found = 0;
    for (int i = 1; i < 1024 && found < maxNames; i++) {
        uintptr_t v = (uintptr_t)esp[i];
        if (v < g_gmlLo || v >= g_gmlHi) continue;
        std::string s = SymbolFor(v);
        std::string base = s.substr(0, s.find('+'));
        if (base == last) continue;
        last = base;
        if (!out.empty()) out += " < ";
        out += s;
        found++;
    }
    return out;
}

static int SafeStrCopy(const char* src, char* dst, int cap) {
    __try {
        int i = 0;
        for (; i < cap - 1 && src[i]; i++) dst[i] = src[i];
        dst[i] = 0;
        return i;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        dst[0] = 0;
        return -1;
    }
}

static void SafeRefStrCopy(RefString* rs, char* dst, int cap) {
    const char* src = nullptr;
    __try { src = rs->str; } __except (EXCEPTION_EXECUTE_HANDLER) { src = nullptr; }
    if (src) SafeStrCopy(src, dst, cap);
}

std::string FormatRV(const RValue& v) {
    char buf[160];
    switch (rv_kind(v)) {
    case VALUE_REAL: snprintf(buf, sizeof buf, "%.6g", v.real); break;
    case VALUE_INT32: snprintf(buf, sizeof buf, "%di", v.i32); break;
    case VALUE_INT64: snprintf(buf, sizeof buf, "%lldL", v.i64); break;
    case VALUE_BOOL: snprintf(buf, sizeof buf, "%s", v.real != 0 ? "true" : "false"); break;
    case VALUE_UNDEFINED: return "undefined";
    case VALUE_PTR: snprintf(buf, sizeof buf, "ptr:%p", v.ptr); break;
    case VALUE_ARRAY: return "[array]";
    case VALUE_OBJECT: return "{struct}";
    case VALUE_STRING: {
        char s[96] = "?";
        if (v.rstr) SafeRefStrCopy(v.rstr, s, sizeof s);
        snprintf(buf, sizeof buf, "\"%s\"", s);
        break;
    }
    default: snprintf(buf, sizeof buf, "kind%u", rv_kind(v)); break;
    }
    return buf;
}

std::string FormatArgs(int argc, const RValue* args) {
    std::string s;
    for (int i = 0; i < argc && i < 16; i++) {
        if (i) s += ", ";
        s += FormatRV(args[i]);
    }
    return s;
}

// ---------------------------------------------------------------------------------------
// Dispatch + rate-limited call logging.

struct CallStats { unsigned long long count = 0; unsigned logged = 0; unsigned changes = 0; uint64_t lastHash = 0; };
static std::unordered_map<uint64_t, CallStats> g_stats;

static uint64_t HashArgs(int argc, const RValue* args) {
    uint64_t h = 1469598103934665603ull ^ (uint64_t)argc;
    for (int i = 0; i < argc && i < 16; i++) {
        uint64_t v = rv_is_number(args[i]) ? (uint64_t)(int64_t)(rv_num(args[i]) * 16.0) : (uint64_t)args[i].kind;
        h = (h ^ v) * 1099511628211ull;
    }
    return h;
}

static bool ShouldLog(HookEntry* e, int idx, uintptr_t caller, uint64_t argHash) {
    uint64_t key = ((uint64_t)idx << 32) | (uint32_t)caller;
    CallStats& st = g_stats[key];
    st.count++;
    bool changed = st.count > 1 && argHash != st.lastHash;
    st.lastHash = argHash;
    bool log = false;
    switch (e->logLevel) {
    case LOG_RARE:
        log = st.logged < 300 || (st.count % 500) == 0;
        break;
    case LOG_FREQ:
        if (st.count <= 3) log = true;
        else if (changed && st.changes < 12) { st.changes++; log = true; }
        else log = (st.count % 3000) == 0;
        break;
    case LOG_NOISY:
        log = st.count <= 2 || (st.count % 20000) == 0;
        break;
    }
    if (log) st.logged++;
    return log;
}

extern std::string CurrentRoomName();

bool g_timing = false;
long long g_modTicks = 0, g_modT0 = 0;
unsigned g_hookCalls = 0;

long long QpcNow() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

extern "C" void __cdecl DispatchFunc(int idx, void** esp, RValue* r, void* self, void* other, int argc, RValue* args) {
    HookEntry* e = g_hooks[idx];
    e->calls++;
    g_hookCalls++;
    if (g_timing && e->fh && !g_logCalls) {
        ModTimer t;
        e->fh(e, r, self, other, argc, args);
        return;
    }
    bool log = false;
    std::string argStr;
    uintptr_t caller = 0;
    if (g_logCalls && e->logLevel) {
        caller = FirstGmlCaller(esp);
        log = ShouldLog(e, idx, caller, HashArgs(argc, args));
        if (log) argStr = FormatArgs(argc, args);
    }
    if (e->fh) e->fh(e, r, self, other, argc, args);
    else e->orig(r, self, other, argc, args);
    if (log) {
        LogLine("[%s] %s(%s) -> %s   @ %s", CurrentRoomName().c_str(), e->name, argStr.c_str(), FormatRV(*r).c_str(),
            CallerChain(esp, 3).c_str());
    }
}

extern "C" bool __cdecl DispatchGet(int idx, void* self, int ai, RValue* out) {
    HookEntry* e = g_hooks[idx];
    e->calls++;
    bool ok = e->gh ? e->gh(e, self, ai, out) : e->origGet(self, ai, out);
    if (g_logCalls && e->logLevel) {
        void** esp = (void**)_AddressOfReturnAddress();
        uintptr_t caller = FirstGmlCaller(esp);
        if (ShouldLog(e, idx, caller, HashArgs(1, out)))
            LogLine("[%s] get %s[%d] -> %s   @ %s", CurrentRoomName().c_str(), e->name, ai, FormatRV(*out).c_str(), CallerChain(esp, 3).c_str());
    }
    return ok;
}

extern "C" bool __cdecl DispatchSet(int idx, void* self, int ai, RValue* val) {
    HookEntry* e = g_hooks[idx];
    e->calls++;
    if (g_logCalls && e->logLevel) {
        void** esp = (void**)_AddressOfReturnAddress();
        uintptr_t caller = FirstGmlCaller(esp);
        if (ShouldLog(e, idx, caller, HashArgs(1, val)))
            LogLine("[%s] set %s[%d] = %s   @ %s", CurrentRoomName().c_str(), e->name, ai, FormatRV(*val).c_str(), CallerChain(esp, 3).c_str());
    }
    return e->sh ? e->sh(e, self, ai, val) : (e->origSet ? e->origSet(self, ai, val) : false);
}

void DumpCallSummary() {
    LogLine("===== call summary =====");
    for (size_t i = 0; i < g_hooks.size(); i++) {
        HookEntry* e = g_hooks[i];
        if (!e->calls) continue;
        LogLine("%-40s %llu", e->name, e->calls);
        std::vector<std::pair<unsigned long long, uintptr_t>> callers;
        for (auto& kv : g_stats) if ((kv.first >> 32) == i) callers.push_back({ kv.second.count, (uintptr_t)(uint32_t)kv.first });
        std::sort(callers.rbegin(), callers.rend());
        for (size_t k = 0; k < callers.size() && k < 12; k++)
            LogLine("      %10llu  %s", callers[k].first, SymbolFor(callers[k].second).c_str());
    }
}

void* InlineHookRva(uintptr_t rva, const char* sigHex, size_t steal, void* detour) {
    uint8_t* target = g_mod.base + rva;
    if (!g_mod.InText((uintptr_t)target)) return nullptr;
    uint8_t sig[64];
    bool any[64];
    size_t n = 0;
    for (const char* p = sigHex; *p && n < sizeof sig;) {
        if (*p == ' ') { p++; continue; }
        any[n] = p[0] == '?';
        unsigned v = 0;
        if (!any[n] && sscanf(p, "%2x", &v) != 1) return nullptr;
        sig[n++] = (uint8_t)v;
        p += 2;
    }
    bool match = n >= steal;
    for (size_t i = 0; match && i < n; i++) match = any[i] || target[i] == sig[i];
    if (!match) {
        LogLine("[hook] signature mismatch at rva %x", (unsigned)rva);
        return nullptr;
    }
    uint8_t* tramp = (uint8_t*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return nullptr;
    memcpy(tramp, target, steal);
    tramp[steal] = 0xE9;
    *(int32_t*)(tramp + steal + 1) = (int32_t)((target + steal) - (tramp + steal + 5));
    DWORD old;
    VirtualProtect(target, steal, PAGE_EXECUTE_READWRITE, &old);
    target[0] = 0xE9;
    *(int32_t*)(target + 1) = (int32_t)((uint8_t*)detour - (target + 5));
    for (size_t i = 5; i < steal; i++) target[i] = 0x90;
    VirtualProtect(target, steal, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, steal);
    return tramp;
}

// Debug: the first n values on the stack that point into the gml code, as RVAs (call sites,
// plus stale values), to tell apart which game code made a call.
std::string RawChain(void** esp, int n) {
    std::string out;
    if (!g_gmlLo) return out;
    char buf[16];
    for (int i = 1, found = 0; i < 512 && found < n; i++) {
        uintptr_t v = (uintptr_t)esp[i];
        if (v < g_gmlLo || v >= g_gmlHi) continue;
        snprintf(buf, sizeof buf, "%s%x", found ? "<" : "", (unsigned)(v - (uintptr_t)g_mod.base));
        out += buf;
        found++;
    }
    return out;
}
