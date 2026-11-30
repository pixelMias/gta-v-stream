// GtaStreamCore.dll: the actual mod (game logic and WebSocket server). Loaded and replaced at runtime by the small
// GtaStream.asi loader, so a new version needs no GTA restart. All three exports run on the loader's script fiber.
#include "game.h"
#include "log.h"
#include "server.h"
#include "shv.h"

namespace {
Server* g_server = nullptr;
Game* g_game = nullptr;
}  // namespace

extern "C" __declspec(dllexport) bool core_init() {
    if (!shv::load()) { logLine("Core: ScriptHookV nicht gefunden"); return false; }
    g_server = new Server();
    // A fresh core after a reload: the old one closed its port; retry a few times while Windows frees it.
    bool ok = false;
    for (int i = 0; i < 10 && !(ok = g_server->start(7777)); i++) shv::wait(300);
    g_game = new Game(*g_server);
    g_game->reset();
    logLine(ok ? "Core geladen" : "Core geladen, aber Port 7777 belegt");
    return true;
}

extern "C" __declspec(dllexport) void core_tick() {
    if (g_game) g_game->tick();
}

/// Before unloading: revert running effects, close the socket, join the network thread (not under the loader lock).
extern "C" __declspec(dllexport) void core_shutdown() {
    if (g_game) { g_game->shutdown(); delete g_game; g_game = nullptr; }
    if (g_server) { g_server->stop(); delete g_server; g_server = nullptr; }
    logLine("Core entladen");
}

BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) { return TRUE; }
