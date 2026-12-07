// The few OS calls the game logic needs. On Linux they are stubs, so game.cpp can be syntax-checked with a plain g++.
#pragma once
#include <cstdint>

#ifdef _WIN32
#include "shv.h"   // windows.h with WIN32_LEAN_AND_MEAN
inline uint64_t nowMs() { return GetTickCount64(); }
inline bool keyDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
inline long long epochMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return static_cast<long long>((u.QuadPart - 116444736000000000ULL) / 10000ULL);
}
#else
inline uint64_t nowMs() { return 0; }
inline bool keyDown(int) { return false; }
inline long long epochMs() { return 0; }
#endif

constexpr int kKeyToggleDriver = 0x78;   // F9: AI <-> human
constexpr int kKeyTogglePause = 0x79;    // F10: pause on/off
constexpr int kKeyToggleRecord = 0x7A;   // F11: recording of the own playthrough on/off
constexpr int kKeyMark = 0x77;           // F8: mark in the recording
