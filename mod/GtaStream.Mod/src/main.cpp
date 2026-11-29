// GtaStream.asi: loaded by the ASI loader (dinput8.dll) next to GTA5.exe, registers one script with Script Hook V.
#include "game.h"
#include "log.h"
#include "server.h"
#include "shv.h"

namespace {
Server g_server;
bool g_serverStarted = false;

void scriptMain() {
    // Script Hook V restarts scripts (e.g. after loading a save); the server keeps running, the game state starts over.
    if (!g_serverStarted) g_serverStarted = g_server.start(7777);
    static Game game(g_server);
    game.reset();
    while (true) {
        game.tick();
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
        logLine("GtaStream geladen");
        shv::api().scriptRegister(module, scriptMain);
    } else if (reason == DLL_PROCESS_DETACH) {
        // No thread joins here (loader lock); the process is going away anyway.
        if (shv::api().ok) shv::api().scriptUnregister(module);
    }
    return TRUE;
}
