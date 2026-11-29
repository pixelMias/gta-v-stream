// Log file GtaStream.log next to GTA5.exe (the working directory of the game), one timestamped line per call.
#pragma once
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>

inline void logLine(const std::string& text) {
    static std::mutex m;
    std::lock_guard<std::mutex> lock(m);
    static FILE* f = std::fopen("GtaStream.log", "w");
    if (!f) return;
    std::time_t t = std::time(nullptr);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%H:%M:%S", std::localtime(&t));
    std::fprintf(f, "[%s] %s\n", stamp, text.c_str());
    std::fflush(f);
}
