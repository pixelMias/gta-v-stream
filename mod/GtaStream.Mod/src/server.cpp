#include "server.h"

#include "log.h"
#include "wsproto.h"

#pragma comment(lib, "ws2_32.lib")

static constexpr SOCKET kNone = INVALID_SOCKET;

bool Server::start(unsigned short port) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { logLine("WSAStartup fehlgeschlagen"); return false; }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNone) { logLine("socket() fehlgeschlagen"); return false; }
    BOOL yes = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);   // only this machine, never the LAN
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(s, 2) != 0) {
        logLine("Port " + std::to_string(port) + " belegt oder nicht erlaubt (Fehler " + std::to_string(WSAGetLastError()) + ")");
        closesocket(s);
        return false;
    }
    listen_ = s;
    running_ = true;
    thread_ = std::thread([this] { acceptLoop(); });
    logLine("WebSocket wartet auf ws://127.0.0.1:" + std::to_string(port) + "/agent");
    return true;
}

void Server::stop() {
    running_ = false;
    if (listen_ != kNone) { closesocket(static_cast<SOCKET>(listen_)); listen_ = kNone; }
    {
        std::lock_guard<std::mutex> lock(sockMutex_);
        if (client_ != kNone) { closesocket(static_cast<SOCKET>(client_)); client_ = kNone; }
    }
    if (thread_.joinable()) thread_.join();
    WSACleanup();
}

bool Server::poll(std::string& message) {
    std::lock_guard<std::mutex> lock(inMutex_);
    if (inbox_.empty()) return false;
    message = std::move(inbox_.front());
    inbox_.pop_front();
    return true;
}

bool Server::sendRaw(const std::string& bytes) {
    std::lock_guard<std::mutex> lock(sockMutex_);
    if (client_ == kNone) return false;
    size_t sent = 0;
    while (sent < bytes.size()) {
        int n = ::send(static_cast<SOCKET>(client_), bytes.data() + sent, static_cast<int>(bytes.size() - sent), 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool Server::send(const std::string& text) {
    if (!connected_) return false;
    return sendRaw(ws::frame(ws::Text, text));
}

void Server::acceptLoop() {
    while (running_) {
        SOCKET c = accept(static_cast<SOCKET>(listen_), nullptr, nullptr);
        if (c == kNone) { if (running_) Sleep(200); continue; }
        // A slow or stuck client must never stall the game: sends give up after 250 ms.
        DWORD timeout = 250;
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        BOOL nodelay = TRUE;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof nodelay);
        {
            std::lock_guard<std::mutex> lock(sockMutex_);
            if (client_ != kNone) closesocket(static_cast<SOCKET>(client_));   // the newer studio host wins
            client_ = c;
        }
        // One client at a time, served on this thread: a second connect waits in the backlog until this one ends,
        // which is fine for a single studio host that reconnects after a crash.
        serve(c);
        std::lock_guard<std::mutex> lock(sockMutex_);
        if (client_ == c) { closesocket(c); client_ = kNone; }
        connected_ = false;
    }
}

void Server::serve(uintptr_t sock) {
    SOCKET c = static_cast<SOCKET>(sock);
    std::string buf;
    char chunk[8192];
    // Handshake: read up to the blank line.
    while (buf.find("\r\n\r\n") == std::string::npos) {
        int n = recv(c, chunk, sizeof chunk, 0);
        if (n <= 0 || buf.size() > 16384) return;
        buf.append(chunk, n);
    }
    std::string request = buf.substr(0, buf.find("\r\n\r\n") + 4);
    buf.erase(0, request.size());
    std::string key = ws::header(request, "Sec-WebSocket-Key");
    if (request.rfind("GET ", 0) != 0 || key.empty()) {
        std::string body = "GtaStream mod: WebSocket only (ws://127.0.0.1:7777/agent)\n";
        sendRaw("HTTP/1.1 400 Bad Request\r\nContent-Type: text/plain\r\nContent-Length: " + std::to_string(body.size()) +
                "\r\nConnection: close\r\n\r\n" + body);
        return;
    }
    if (!sendRaw("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                 ws::acceptKey(key) + "\r\n\r\n"))
        return;
    {
        std::lock_guard<std::mutex> lock(inMutex_);
        inbox_.clear();
    }
    generation_++;
    connected_ = true;
    logLine("Studio-Host verbunden");

    std::string message;
    while (running_) {
        ws::Frame f;
        int r;
        while ((r = ws::take(buf, f)) == 1) {
            switch (f.op) {
                case ws::Text:
                case ws::Continuation:
                    message += f.payload;
                    if (f.fin) {
                        std::lock_guard<std::mutex> lock(inMutex_);
                        if (inbox_.size() < 500) inbox_.push_back(std::move(message));
                        message.clear();
                    }
                    break;
                case ws::Ping: sendRaw(ws::frame(ws::Pong, f.payload)); break;
                case ws::Close:
                    sendRaw(ws::frame(ws::Close, ""));
                    logLine("Studio-Host getrennt");
                    return;
                default: break;
            }
        }
        if (r < 0) { logLine("ungültiger WebSocket-Frame, Verbindung zu"); return; }
        int n = recv(c, chunk, sizeof chunk, 0);
        if (n <= 0) { logLine("Studio-Host getrennt"); return; }
        buf.append(chunk, n);
    }
}
