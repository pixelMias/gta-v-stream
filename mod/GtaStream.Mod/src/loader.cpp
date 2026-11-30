// GtaStream.asi: tiny loader that stays in the game. It loads GtaStreamCore.dll (as a copy, so the original can be
// overwritten), runs it every frame, and swaps it for a new build when GtaStreamCore.dll changes on disk:
// mod updates without restarting GTA (Matthias, 30.11.).
#include <string>

#include "log.h"
#include "shv.h"

namespace {
using InitFn = bool (*)();
using TickFn = void (*)();
using ShutdownFn = void (*)();

HMODULE g_core = nullptr;
TickFn g_tick = nullptr;
ShutdownFn g_shutdown = nullptr;
FILETIME g_loadedTime{};
int g_copy = 0;

bool fileTime(const char* path, FILETIME& t) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a)) return false;
    t = a.ftLastWriteTime;
    return true;
}

void unloadCore() {
    if (!g_core) return;
    if (g_shutdown) g_shutdown();
    FreeLibrary(g_core);
    g_core = nullptr;
    g_tick = nullptr;
    g_shutdown = nullptr;
}

void loadCore() {
    FILETIME t;
    if (!fileTime("GtaStreamCore.dll", t)) { logLine("GtaStreamCore.dll fehlt"); return; }
    // Load a numbered copy: Windows locks a loaded DLL, the installer must be able to replace the original.
    std::string copy = "GtaStreamCore.loaded" + std::to_string(++g_copy % 2) + ".dll";
    if (!CopyFileA("GtaStreamCore.dll", copy.c_str(), FALSE)) { logLine("Kopie von GtaStreamCore.dll fehlgeschlagen"); return; }
    g_core = LoadLibraryA(copy.c_str());
    if (!g_core) { logLine("GtaStreamCore.dll lässt sich nicht laden"); return; }
    auto init = reinterpret_cast<InitFn>(GetProcAddress(g_core, "core_init"));
    g_tick = reinterpret_cast<TickFn>(GetProcAddress(g_core, "core_tick"));
    g_shutdown = reinterpret_cast<ShutdownFn>(GetProcAddress(g_core, "core_shutdown"));
    if (!init || !g_tick || !g_shutdown || !init()) {
        logLine("GtaStreamCore.dll unvollständig");
        FreeLibrary(g_core);
        g_core = nullptr;
        g_tick = nullptr;
        g_shutdown = nullptr;
        return;
    }
    g_loadedTime = t;
}

void scriptMain() {
    // Script Hook V restarts scripts after loading a save: start the core afresh then too.
    unloadCore();
    loadCore();
    ULONGLONG lastCheck = GetTickCount64();
    while (true) {
        if (g_tick) g_tick();
        ULONGLONG now = GetTickCount64();
        if (now - lastCheck > 2000) {
            lastCheck = now;
            FILETIME t;
            if (fileTime("GtaStreamCore.dll", t) && CompareFileTime(&t, &g_loadedTime) != 0) {
                shv::wait(500);   // let the installer finish writing
                logLine("Neue GtaStreamCore.dll: lade neu, ohne GTA-Neustart");
                unloadCore();
                loadCore();
            }
        }
        shv::wait(0);
    }
}
}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        if (!shv::load()) {
            logLine("ScriptHookV.dll nicht gefunden oder falsche Version: GtaStream bleibt aus");
            return TRUE;
        }
        logLine("GtaStream-Lader geladen");
        shv::api().scriptRegister(module, scriptMain);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (shv::api().ok) shv::api().scriptUnregister(module);
    }
    return TRUE;
}
