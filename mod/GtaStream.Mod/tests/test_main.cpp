// Unit tests for the portable parts of the mod (JSON, WebSocket wire format). Plain g++, no framework:
//   g++ -std=c++20 -Wall -I src tests/test_main.cpp -o /tmp/modtests && /tmp/modtests
#include <cstdio>
#include <string>

#include "json.h"
#include "wsproto.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static std::string hex(const std::string& s) {
    static const char* d = "0123456789abcdef";
    std::string out;
    for (unsigned char c : s) { out += d[c >> 4]; out += d[c & 15]; }
    return out;
}

int main() {
    // SHA-1 and the RFC 6455 handshake example.
    CHECK(hex(ws::sha1("abc")) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(hex(ws::sha1("")) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(ws::base64("hello") == "aGVsbG8=");
    CHECK(ws::acceptKey("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    CHECK(ws::header("GET /agent HTTP/1.1\r\nHost: x\r\nsec-websocket-key:  abc== \r\n\r\n", "Sec-WebSocket-Key") == "abc==");
    CHECK(ws::header("GET / HTTP/1.1\r\n\r\n", "Sec-WebSocket-Key").empty());

    // A masked client frame "Hello" (RFC 6455, 5.7) plus the start of a second frame.
    std::string buf = std::string("\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58", 11) + std::string("\x81", 1);
    ws::Frame f;
    CHECK(ws::take(buf, f) == 1);
    CHECK(f.fin && f.op == ws::Text && f.payload == "Hello");
    CHECK(buf.size() == 1);
    CHECK(ws::take(buf, f) == 0);

    // Server frames round-trip through the parser, also with 16-bit and 64-bit lengths.
    for (size_t n : {5u, 300u, 70000u}) {
        std::string payload(n, 'x');
        std::string fr = ws::frame(ws::Text, payload);
        ws::Frame g;
        CHECK(ws::take(fr, g) == 1);
        CHECK(g.payload == payload && fr.empty());
    }
    std::string tooBig = ws::frame(ws::Text, std::string(2000, 'y'));
    CHECK(ws::take(tooBig, f, 1000) == -1);

    // JSON: parse what the studio host sends, write what the mod sends.
    json::Value m;
    CHECK(json::Value::parse(R"({"v":1,"type":"command","id":"c-1","body":{"cmd":"goto","target":{"place":"pier"},"timeoutS":240,"ok":true,"n":null,"a":[1,2.5,-3e2]}})", m));
    CHECK(m["type"].asString() == "command");
    CHECK(m["body"]["target"]["place"].asString() == "pier");
    CHECK(m["body"]["timeoutS"].asInt() == 240);
    CHECK(m["body"]["ok"].asBool());
    CHECK(m["body"]["n"].isNull());
    CHECK(m["body"]["a"].size() == 3 && m["body"]["a"].at(2).asNumber() == -300);
    CHECK(m["missing"]["deeper"].isNull());
    CHECK(json::Value::parse(R"("Straße 😀")", m) && m.asString() == "Straße \xF0\x9F\x98\x80");
    CHECK(!json::Value::parse("{\"a\":}", m));
    CHECK(!json::Value::parse("[1,2", m));
    CHECK(!json::Value::parse("{} x", m));

    json::Value o = json::Value::object();
    o.set("name", "Grove \"Street\"\n");
    o.set("n", 42);
    o.set("f", 0.25);
    o.set("b", false);
    o.set("z", nullptr);
    json::Value arr = json::Value::array();
    arr.push(1); arr.push("x");
    o.set("arr", arr);
    CHECK(o.dump() == R"({"name":"Grove \"Street\"\n","n":42,"f":0.25,"b":false,"z":null,"arr":[1,"x"]})");
    json::Value back;
    CHECK(json::Value::parse(o.dump(), back) && back["name"].asString() == "Grove \"Street\"\n");

    std::printf(failures ? "%d Fehler\n" : "alle Tests ok\n", failures);
    return failures ? 1 : 0;
}
