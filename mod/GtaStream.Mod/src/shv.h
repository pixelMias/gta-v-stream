// Binding to Script Hook V (dev-c.com). ScriptHookV.dll exports C++ functions with MSVC-mangled names; this mod looks
// them up at runtime with GetProcAddress, so it needs neither the SDK's import library nor its headers. Natives may
// only be called from the script fiber (the function passed to scriptRegister), never from another thread.
#pragma once
#include <cstdint>
#include <cstring>
#include <type_traits>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
using HMODULE = void*;
#define TRUE 1
#define FALSE 0
#endif

#ifndef _WIN32
using BOOL = int;
#endif
using Hash = uint32_t;
using Ped = int;
using Player = int;
using Vehicle = int;
using Entity = int;
using Object = int;
using Blip = int;

// Natives pass Vector3 with 8-byte slots (float + padding), exactly as the SDK's main.h declares it.
#pragma pack(push, 1)
struct Vector3 {
    float x; uint32_t _px;
    float y; uint32_t _py;
    float z; uint32_t _pz;
};
#pragma pack(pop)
static_assert(sizeof(Vector3) == 24, "Vector3 layout");

namespace shv {

struct Api {
    void (*scriptRegister)(HMODULE, void (*)()) = nullptr;
    void (*scriptUnregister)(HMODULE) = nullptr;
    void (*scriptWait)(unsigned long) = nullptr;
    void (*nativeInit)(uint64_t) = nullptr;
    void (*nativePush64)(uint64_t) = nullptr;
    uint64_t* (*nativeCall)() = nullptr;
    int (*worldGetAllVehicles)(int*, int) = nullptr;
    int (*worldGetAllPeds)(int*, int) = nullptr;
    int (*worldGetAllPickups)(int*, int) = nullptr;   // optional
    int (*getGameVersion)() = nullptr;
    bool ok = false;
};

inline Api& api() { static Api a; return a; }

#ifdef _WIN32
template <typename F>
inline bool bind(HMODULE m, F& fn, const char* mangled) {
    fn = reinterpret_cast<F>(GetProcAddress(m, mangled));
    return fn != nullptr;
}

/// Looks up the exports of ScriptHookV.dll (names as dumped from version 3889.0). LoadLibrary, not GetModuleHandle:
/// the ASI loader may load this mod before any other script has pulled ScriptHookV.dll in.
inline bool load() {
    HMODULE m = GetModuleHandleA("ScriptHookV.dll");
    if (!m) m = LoadLibraryA("ScriptHookV.dll");
    if (!m) return false;
    auto& a = api();
    a.ok = bind(m, a.scriptRegister, "?scriptRegister@@YAXPEAUHINSTANCE__@@P6AXXZ@Z")
        && bind(m, a.scriptUnregister, "?scriptUnregister@@YAXPEAUHINSTANCE__@@@Z")
        && bind(m, a.scriptWait, "?scriptWait@@YAXK@Z")
        && bind(m, a.nativeInit, "?nativeInit@@YAX_K@Z")
        && bind(m, a.nativePush64, "?nativePush64@@YAX_K@Z")
        && bind(m, a.nativeCall, "?nativeCall@@YAPEA_KXZ")
        && bind(m, a.worldGetAllVehicles, "?worldGetAllVehicles@@YAHPEAHH@Z")
        && bind(m, a.worldGetAllPeds, "?worldGetAllPeds@@YAHPEAHH@Z");
    bind(m, a.getGameVersion, "?getGameVersion@@YA?AW4eGameVersion@@XZ");
    bind(m, a.worldGetAllPickups, "?worldGetAllPickups@@YAHPEAHH@Z");
    return a.ok;
}
#endif

template <typename T>
inline void push(T value) {
    uint64_t slot = 0;
    if constexpr (std::is_same_v<T, float>) {
        std::memcpy(&slot, &value, sizeof(float));
    } else if constexpr (std::is_pointer_v<T>) {
        slot = reinterpret_cast<uint64_t>(value);
    } else if constexpr (std::is_same_v<T, Vector3>) {
        push(value.x); push(value.y); push(value.z);
        return;
    } else {
        slot = static_cast<uint64_t>(static_cast<int64_t>(value));
    }
    api().nativePush64(slot);
}

template <typename R, typename... Args>
inline R invoke(uint64_t hash, Args... args) {
    api().nativeInit(hash);
    (push(args), ...);
    uint64_t* result = api().nativeCall();
    if constexpr (std::is_void_v<R>) {
        (void)result;
    } else {
        R value;
        std::memcpy(&value, result, sizeof(R));
        return value;
    }
}

inline void wait(unsigned long ms) { api().scriptWait(ms); }

}  // namespace shv
