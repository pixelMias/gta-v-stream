// Local WebSocket server for the studio host (ws://127.0.0.1:7777/agent). One client at a time; a new connection
// replaces the old one. The network runs on its own thread; the script fiber takes messages with poll() and sends
// with send(), so no native is ever called off the script thread.
#pragma once
#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

class Server {
public:
    bool start(unsigned short port);
    void stop();
    bool connected() const { return connected_.load(); }
    /// Next text message from the client, if any.
    bool poll(std::string& message);
    /// Sends a text frame; false if no client is connected or the send failed.
    bool send(const std::string& text);
    /// Number of the current connection; changes on every new client so the game can send hello again.
    int generation() const { return generation_.load(); }

private:
    void acceptLoop();
    void serve(uintptr_t client);
    bool sendRaw(const std::string& bytes);

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<int> generation_{0};
    std::mutex inMutex_, sockMutex_;
    std::deque<std::string> inbox_;
    uintptr_t listen_ = ~uintptr_t(0);
    uintptr_t client_ = ~uintptr_t(0);
};
