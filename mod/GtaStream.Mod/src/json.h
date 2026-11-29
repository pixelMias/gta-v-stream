// Small JSON value with parser and writer, enough for the studio protocol (docs/mod-protokoll.md). No exceptions: a
// parse error returns false. Numbers are doubles, objects keep insertion order.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace json {

class Value {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool b) : type_(Type::Bool), bool_(b) {}
    Value(int n) : type_(Type::Number), num_(n) {}
    Value(long long n) : type_(Type::Number), num_(static_cast<double>(n)) {}
    Value(unsigned n) : type_(Type::Number), num_(n) {}
    Value(double n) : type_(Type::Number), num_(n) {}
    Value(float n) : type_(Type::Number), num_(n) {}
    Value(const char* s) : type_(Type::String), str_(s ? s : "") {}
    Value(std::string s) : type_(Type::String), str_(std::move(s)) {}

    static Value array() { Value v; v.type_ = Type::Array; return v; }
    static Value object() { Value v; v.type_ = Type::Object; return v; }

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isObject() const { return type_ == Type::Object; }
    bool isArray() const { return type_ == Type::Array; }
    bool isString() const { return type_ == Type::String; }
    bool isNumber() const { return type_ == Type::Number; }

    bool asBool(bool fallback = false) const { return type_ == Type::Bool ? bool_ : fallback; }
    double asNumber(double fallback = 0) const { return type_ == Type::Number ? num_ : fallback; }
    int asInt(int fallback = 0) const { return type_ == Type::Number ? static_cast<int>(num_) : fallback; }
    std::string asString(const std::string& fallback = "") const { return type_ == Type::String ? str_ : fallback; }

    // Object access. operator[] on a const or non-object value returns null.
    const Value& operator[](const std::string& key) const {
        if (type_ == Type::Object)
            for (auto& kv : obj_) if (kv.first == key) return kv.second;
        return nullValue();
    }
    Value& set(const std::string& key, Value v) {
        if (type_ != Type::Object) { *this = object(); }
        for (auto& kv : obj_) if (kv.first == key) { kv.second = std::move(v); return kv.second; }
        obj_.emplace_back(key, std::move(v));
        return obj_.back().second;
    }
    bool has(const std::string& key) const { return !(*this)[key].isNull(); }
    const std::vector<std::pair<std::string, Value>>& items() const { return obj_; }

    // Array access.
    Value& push(Value v) {
        if (type_ != Type::Array) { *this = array(); }
        arr_.push_back(std::move(v));
        return arr_.back();
    }
    size_t size() const { return type_ == Type::Array ? arr_.size() : type_ == Type::Object ? obj_.size() : 0; }
    const Value& at(size_t i) const { return type_ == Type::Array && i < arr_.size() ? arr_[i] : nullValue(); }

    std::string dump() const { std::string out; write(out); return out; }

    static bool parse(const std::string& text, Value& out) {
        size_t pos = 0;
        if (!parseValue(text, pos, out, 0)) return false;
        skipWs(text, pos);
        return pos == text.size();
    }

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double num_ = 0;
    std::string str_;
    std::vector<Value> arr_;
    std::vector<std::pair<std::string, Value>> obj_;

    static const Value& nullValue() { static const Value v; return v; }

    static void writeString(std::string& out, const std::string& s) {
        out += '"';
        for (unsigned char c : s) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) { char buf[8]; std::snprintf(buf, sizeof buf, "\\u%04x", c); out += buf; }
                    else out += static_cast<char>(c);
            }
        }
        out += '"';
    }

    void write(std::string& out) const {
        switch (type_) {
            case Type::Null: out += "null"; break;
            case Type::Bool: out += bool_ ? "true" : "false"; break;
            case Type::Number: {
                if (!std::isfinite(num_)) { out += "null"; break; }
                char buf[32];
                if (num_ == std::floor(num_) && std::fabs(num_) < 1e15) std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(num_));
                else std::snprintf(buf, sizeof buf, "%.6g", num_);
                out += buf;
                break;
            }
            case Type::String: writeString(out, str_); break;
            case Type::Array:
                out += '[';
                for (size_t i = 0; i < arr_.size(); i++) { if (i) out += ','; arr_[i].write(out); }
                out += ']';
                break;
            case Type::Object:
                out += '{';
                for (size_t i = 0; i < obj_.size(); i++) {
                    if (i) out += ',';
                    writeString(out, obj_[i].first);
                    out += ':';
                    obj_[i].second.write(out);
                }
                out += '}';
                break;
        }
    }

    static void skipWs(const std::string& s, size_t& p) {
        while (p < s.size() && (s[p] == ' ' || s[p] == '\n' || s[p] == '\r' || s[p] == '\t')) p++;
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) out += static_cast<char>(cp);
        else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    static bool hex4(const std::string& s, size_t p, uint32_t& v) {
        if (p + 4 > s.size()) return false;
        v = 0;
        for (size_t i = p; i < p + 4; i++) {
            char c = s[i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else return false;
        }
        return true;
    }

    static bool parseString(const std::string& s, size_t& p, std::string& out) {
        if (p >= s.size() || s[p] != '"') return false;
        p++;
        while (p < s.size()) {
            char c = s[p++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (p >= s.size()) return false;
            char e = s[p++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t cp;
                    if (!hex4(s, p, cp)) return false;
                    p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= s.size() && s[p] == '\\' && s[p + 1] == 'u') {
                        uint32_t lo;
                        if (hex4(s, p + 2, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        }
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }

    static bool parseValue(const std::string& s, size_t& p, Value& out, int depth) {
        if (depth > 32) return false;
        skipWs(s, p);
        if (p >= s.size()) return false;
        char c = s[p];
        if (c == '{') {
            out = object();
            p++;
            skipWs(s, p);
            if (p < s.size() && s[p] == '}') { p++; return true; }
            while (true) {
                skipWs(s, p);
                std::string key;
                if (!parseString(s, p, key)) return false;
                skipWs(s, p);
                if (p >= s.size() || s[p] != ':') return false;
                p++;
                Value v;
                if (!parseValue(s, p, v, depth + 1)) return false;
                out.set(key, std::move(v));
                skipWs(s, p);
                if (p < s.size() && s[p] == ',') { p++; continue; }
                if (p < s.size() && s[p] == '}') { p++; return true; }
                return false;
            }
        }
        if (c == '[') {
            out = array();
            p++;
            skipWs(s, p);
            if (p < s.size() && s[p] == ']') { p++; return true; }
            while (true) {
                Value v;
                if (!parseValue(s, p, v, depth + 1)) return false;
                out.push(std::move(v));
                skipWs(s, p);
                if (p < s.size() && s[p] == ',') { p++; continue; }
                if (p < s.size() && s[p] == ']') { p++; return true; }
                return false;
            }
        }
        if (c == '"') {
            std::string str;
            if (!parseString(s, p, str)) return false;
            out = Value(std::move(str));
            return true;
        }
        if (s.compare(p, 4, "true") == 0) { p += 4; out = Value(true); return true; }
        if (s.compare(p, 5, "false") == 0) { p += 5; out = Value(false); return true; }
        if (s.compare(p, 4, "null") == 0) { p += 4; out = Value(); return true; }
        size_t start = p;
        if (p < s.size() && (s[p] == '-' || s[p] == '+')) p++;
        while (p < s.size() && ((s[p] >= '0' && s[p] <= '9') || s[p] == '.' || s[p] == 'e' || s[p] == 'E' || s[p] == '-' || s[p] == '+')) p++;
        if (p == start) return false;
        char* end = nullptr;
        std::string num = s.substr(start, p - start);
        double d = std::strtod(num.c_str(), &end);
        if (end != num.c_str() + num.size()) return false;
        out = Value(d);
        return true;
    }
};

}  // namespace json
