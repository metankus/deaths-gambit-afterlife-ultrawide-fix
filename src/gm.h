// Minimal GameMaker (2.3+ YYC, x86) runtime types used by the mod.
#pragma once
#include <cstdint>

enum RVKind : uint32_t {
    VALUE_REAL = 0,
    VALUE_STRING = 1,
    VALUE_ARRAY = 2,
    VALUE_PTR = 3,
    VALUE_VEC3 = 4,
    VALUE_UNDEFINED = 5,
    VALUE_OBJECT = 6,
    VALUE_INT32 = 7,
    VALUE_VEC4 = 8,
    VALUE_VEC44 = 9,
    VALUE_INT64 = 10,
    VALUE_ACCESSOR = 11,
    VALUE_NULL = 12,
    VALUE_BOOL = 13,
    VALUE_ITERATOR = 14,
    VALUE_REF = 15,
};
constexpr uint32_t KIND_MASK = 0x00ffffff;

struct RefString {
    const char* str;
    int refCount;
    int size;
};

struct RValue {
    union {
        double real;
        int64_t i64;
        int32_t i32;
        void* ptr;
        RefString* rstr;
    };
    uint32_t flags;
    uint32_t kind;
};
static_assert(sizeof(RValue) == 16, "RValue must be 16 bytes");

// Built-in function: void F(RValue& result, CInstance* self, CInstance* other, int argc, RValue* args)
typedef void(__cdecl* TRoutine)(RValue* result, void* self, void* other, int argc, RValue* args);
// Built-in variable accessors.
typedef bool(__cdecl* TGetVar)(void* self, int arrayIndex, RValue* out);
typedef bool(__cdecl* TSetVar)(void* self, int arrayIndex, RValue* val);

inline uint32_t rv_kind(const RValue& v) { return v.kind & KIND_MASK; }

inline bool rv_is_number(const RValue& v) {
    switch (rv_kind(v)) {
    case VALUE_REAL: case VALUE_BOOL: case VALUE_INT32: case VALUE_INT64: return true;
    default: return false;
    }
}

inline double rv_num(const RValue& v) {
    switch (rv_kind(v)) {
    case VALUE_REAL: case VALUE_BOOL: return v.real;
    case VALUE_INT32: return (double)v.i32;
    case VALUE_INT64: return (double)v.i64;
    default: return 0.0;
    }
}

inline RValue rv_real(double d) {
    RValue r;
    r.i64 = 0;
    r.real = d;
    r.flags = 0;
    r.kind = VALUE_REAL;
    return r;
}

inline void rv_set_real(RValue& r, double d) {
    r.real = d;
    r.flags = 0;
    r.kind = VALUE_REAL;
}
