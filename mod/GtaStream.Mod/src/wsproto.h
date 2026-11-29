// WebSocket wire format (RFC 6455) without sockets: handshake key, frame encoding and decoding. Kept free of Windows
// headers so the unit tests run with a plain g++ on Linux (tests/test_main.cpp).
#pragma once
#include <cctype>
#include <cstdint>
#include <string>

namespace ws {

inline std::string sha1(const std::string& msg) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string m = msg;
    uint64_t bits = static_cast<uint64_t>(msg.size()) * 8;
    m += static_cast<char>(0x80);
    while (m.size() % 64 != 56) m += '\0';
    for (int i = 7; i >= 0; i--) m += static_cast<char>((bits >> (i * 8)) & 0xFF);
    auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
    for (size_t chunk = 0; chunk < m.size(); chunk += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t(uint8_t(m[chunk + 4 * i])) << 24) | (uint32_t(uint8_t(m[chunk + 4 * i + 1])) << 16) |
                   (uint32_t(uint8_t(m[chunk + 4 * i + 2])) << 8) | uint32_t(uint8_t(m[chunk + 4 * i + 3]));
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    std::string out;
    for (uint32_t v : h)
        for (int i = 3; i >= 0; i--) out += static_cast<char>((v >> (i * 8)) & 0xFF);
    return out;
}

inline std::string base64(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        uint32_t n = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8) | uint8_t(in[i + 2]);
        out += t[(n >> 18) & 63]; out += t[(n >> 12) & 63]; out += t[(n >> 6) & 63]; out += t[n & 63];
    }
    if (i + 1 == in.size()) {
        uint32_t n = uint8_t(in[i]) << 16;
        out += t[(n >> 18) & 63]; out += t[(n >> 12) & 63]; out += "==";
    } else if (i + 2 == in.size()) {
        uint32_t n = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8);
        out += t[(n >> 18) & 63]; out += t[(n >> 12) & 63]; out += t[(n >> 6) & 63]; out += '=';
    }
    return out;
}

/// Sec-WebSocket-Accept for a client's Sec-WebSocket-Key.
inline std::string acceptKey(const std::string& key) {
    return base64(sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
}

/// Header value from an HTTP request, case-insensitive name, trimmed; empty if missing.
inline std::string header(const std::string& request, const std::string& name) {
    auto lower = [](std::string s) { for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c))); return s; };
    std::string req = lower(request), n = lower(name) + ":";
    size_t p = 0;
    while ((p = req.find(n, p)) != std::string::npos) {
        if (p == 0 || req[p - 1] == '\n') {
            size_t start = p + n.size(), end = request.find("\r\n", start);
            std::string v = request.substr(start, end == std::string::npos ? std::string::npos : end - start);
            size_t a = v.find_first_not_of(" \t"), b = v.find_last_not_of(" \t");
            return a == std::string::npos ? "" : v.substr(a, b - a + 1);
        }
        p += n.size();
    }
    return "";
}

enum Opcode : uint8_t { Continuation = 0, Text = 1, Binary = 2, Close = 8, Ping = 9, Pong = 10 };

/// Server-to-client frame: never masked, always final.
inline std::string frame(Opcode op, const std::string& payload) {
    std::string f;
    f += static_cast<char>(0x80 | op);
    size_t n = payload.size();
    if (n < 126) f += static_cast<char>(n);
    else if (n < 65536) { f += static_cast<char>(126); f += static_cast<char>(n >> 8); f += static_cast<char>(n & 0xFF); }
    else { f += static_cast<char>(127); for (int i = 7; i >= 0; i--) f += static_cast<char>((uint64_t(n) >> (i * 8)) & 0xFF); }
    return f + payload;
}

struct Frame {
    bool fin = false;
    Opcode op = Text;
    std::string payload;
};

/// Takes one complete frame off the front of buf. Returns 1 if a frame was taken, 0 if more bytes are needed,
/// -1 if the frame is invalid or larger than maxSize (the connection should be closed).
inline int take(std::string& buf, Frame& out, size_t maxSize = 1 << 20) {
    if (buf.size() < 2) return 0;
    uint8_t b0 = uint8_t(buf[0]), b1 = uint8_t(buf[1]);
    bool masked = (b1 & 0x80) != 0;
    uint64_t len = b1 & 0x7F;
    size_t pos = 2;
    if (len == 126) {
        if (buf.size() < 4) return 0;
        len = (uint64_t(uint8_t(buf[2])) << 8) | uint8_t(buf[3]);
        pos = 4;
    } else if (len == 127) {
        if (buf.size() < 10) return 0;
        len = 0;
        for (int i = 0; i < 8; i++) len = (len << 8) | uint8_t(buf[2 + i]);
        pos = 10;
    }
    if (len > maxSize) return -1;
    uint8_t mask[4] = {0, 0, 0, 0};
    if (masked) {
        if (buf.size() < pos + 4) return 0;
        for (int i = 0; i < 4; i++) mask[i] = uint8_t(buf[pos + i]);
        pos += 4;
    }
    if (buf.size() < pos + len) return 0;
    out.fin = (b0 & 0x80) != 0;
    out.op = static_cast<Opcode>(b0 & 0x0F);
    out.payload.assign(buf, pos, static_cast<size_t>(len));
    if (masked)
        for (size_t i = 0; i < out.payload.size(); i++) out.payload[i] = static_cast<char>(out.payload[i] ^ mask[i % 4]);
    buf.erase(0, pos + static_cast<size_t>(len));
    return 1;
}

}  // namespace ws
