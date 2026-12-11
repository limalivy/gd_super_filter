#pragma once
// 轻量纯 C++17 JSON 解析与序列化工具（零第三方库、零平台头依赖）
// 供 native/src/vm/ 内的编译器、语法前端、AST 桥接与模拟器共用。

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace gdsf {
namespace vm {

struct JVal {
    enum class Kind { Null, Bool, Number, String, Array, Object } kind = Kind::Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<JVal> arr;
    std::map<std::string, JVal> obj;

    const JVal* get(const char* key) const {
        if (kind != Kind::Object) return nullptr;
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }

    // 大小写不敏感查找（兼容桌面端可能发送的 PascalCase / camelCase 字段）
    const JVal* getCi(const char* key) const {
        if (kind != Kind::Object) return nullptr;
        auto exact = obj.find(key);
        if (exact != obj.end()) return &exact->second;
        const size_t klen = std::strlen(key);
        for (const auto& kv : obj) {
            if (kv.first.size() != klen) continue;
            bool same = true;
            for (size_t i = 0; i < klen; ++i) {
                if (std::tolower(static_cast<unsigned char>(kv.first[i])) !=
                    std::tolower(static_cast<unsigned char>(key[i]))) {
                    same = false;
                    break;
                }
            }
            if (same) return &kv.second;
        }
        return nullptr;
    }

    bool isNull() const { return kind == Kind::Null; }

    int32_t asI32(int32_t def = 0) const {
        if (kind == Kind::Number && std::isfinite(num)) return static_cast<int32_t>(std::llround(num));
        if (kind == Kind::String && !str.empty()) {
            char* end = nullptr;
            long v = std::strtol(str.c_str(), &end, 10);
            if (end && end != str.c_str()) return static_cast<int32_t>(v);
        }
        return def;
    }

    double asNum(double def = 0.0) const {
        if (kind == Kind::Number && std::isfinite(num)) return num;
        if (kind == Kind::String && !str.empty()) {
            char* end = nullptr;
            double v = std::strtod(str.c_str(), &end);
            if (end && end != str.c_str() && std::isfinite(v)) return v;
        }
        return def;
    }

    bool asBool(bool def = false) const {
        if (kind == Kind::Bool) return b;
        if (kind == Kind::Number) return num != 0.0;
        return def;
    }

    std::string asStr(const std::string& def = {}) const {
        return kind == Kind::String ? str : def;
    }
};

struct MiniJsonParser {
    const char* s = nullptr;
    size_t len = 0;
    size_t pos = 0;

    void skipWs() {
        while (pos < len) {
            const char c = s[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
                continue;
            }
            if (c == '/' && pos + 1 < len && s[pos + 1] == '/') {
                pos += 2;
                while (pos < len && s[pos] != '\n') ++pos;
                continue;
            }
            if (c == '/' && pos + 1 < len && s[pos + 1] == '*') {
                pos += 2;
                while (pos + 1 < len && !(s[pos] == '*' && s[pos + 1] == '/')) ++pos;
                if (pos + 1 < len) pos += 2;
                continue;
            }
            break;
        }
    }

    bool parse(JVal& out) {
        skipWs();
        if (pos >= len) return false;
        const char c = s[pos];
        if (c == '{') return parseObject(out);
        if (c == '[') return parseArray(out);
        if (c == '"') {
            out = JVal{};
            out.kind = JVal::Kind::String;
            return parseString(out.str);
        }
        if (c == 't' && pos + 4 <= len && std::memcmp(s + pos, "true", 4) == 0) {
            pos += 4;
            out = JVal{};
            out.kind = JVal::Kind::Bool;
            out.b = true;
            return true;
        }
        if (c == 'f' && pos + 5 <= len && std::memcmp(s + pos, "false", 5) == 0) {
            pos += 5;
            out = JVal{};
            out.kind = JVal::Kind::Bool;
            out.b = false;
            return true;
        }
        if (c == 'n' && pos + 4 <= len && std::memcmp(s + pos, "null", 4) == 0) {
            pos += 4;
            out = JVal{};
            out.kind = JVal::Kind::Null;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            char* endPtr = nullptr;
            const double val = std::strtod(s + pos, &endPtr);
            if (endPtr == s + pos) return false;
            pos = static_cast<size_t>(endPtr - s);
            out = JVal{};
            out.kind = JVal::Kind::Number;
            out.num = val;
            return true;
        }
        return false;
    }

    bool parseString(std::string& out) {
        if (pos >= len || s[pos] != '"') return false;
        ++pos;
        out.clear();
        while (pos < len) {
            const char c = s[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= len) return false;
                const char e = s[pos++];
                switch (e) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos + 4 > len) return false;
                        unsigned code = 0;
                        for (int i = 0; i < 4; ++i) {
                            const char h = s[pos++];
                            code <<= 4;
                            if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
                            else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
                            else return false;
                        }
                        // 支持 UTF-16 代理对 (\uD800..\uDBFF + \uDC00..\uDFFF)
                        if (code >= 0xD800 && code <= 0xDBFF && pos + 6 <= len &&
                            s[pos] == '\\' && s[pos + 1] == 'u') {
                            unsigned low = 0;
                            bool okLow = true;
                            for (int i = 0; i < 4; ++i) {
                                const char h = s[pos + 2 + i];
                                low <<= 4;
                                if (h >= '0' && h <= '9') low |= static_cast<unsigned>(h - '0');
                                else if (h >= 'a' && h <= 'f') low |= static_cast<unsigned>(h - 'a' + 10);
                                else if (h >= 'A' && h <= 'F') low |= static_cast<unsigned>(h - 'A' + 10);
                                else { okLow = false; break; }
                            }
                            if (okLow && low >= 0xDC00 && low <= 0xDFFF) {
                                pos += 6;
                                code = 0x10000u + (((code - 0xD800u) << 10) | (low - 0xDC00u));
                            }
                        }
                        if (code < 0x80u) {
                            out.push_back(static_cast<char>(code));
                        } else if (code < 0x800u) {
                            out.push_back(static_cast<char>(0xC0u | (code >> 6)));
                            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                        } else if (code < 0x10000u) {
                            out.push_back(static_cast<char>(0xE0u | (code >> 12)));
                            out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                        } else {
                            out.push_back(static_cast<char>(0xF0u | (code >> 18)));
                            out.push_back(static_cast<char>(0x80u | ((code >> 12) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                        }
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parseArray(JVal& out) {
        ++pos;
        out = JVal{};
        out.kind = JVal::Kind::Array;
        skipWs();
        if (pos < len && s[pos] == ']') { ++pos; return true; }
        while (pos < len) {
            JVal elem;
            if (!parse(elem)) return false;
            out.arr.push_back(std::move(elem));
            skipWs();
            if (pos < len && s[pos] == ',') {
                ++pos;
                skipWs();
                if (pos < len && s[pos] == ']') { ++pos; return true; }
                continue;
            }
            if (pos < len && s[pos] == ']') { ++pos; return true; }
            return false;
        }
        return false;
    }

    bool parseObject(JVal& out) {
        ++pos;
        out = JVal{};
        out.kind = JVal::Kind::Object;
        skipWs();
        if (pos < len && s[pos] == '}') { ++pos; return true; }
        while (pos < len) {
            skipWs();
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (pos >= len || s[pos] != ':') return false;
            ++pos;
            JVal val;
            if (!parse(val)) return false;
            out.obj[std::move(key)] = std::move(val);
            skipWs();
            if (pos < len && s[pos] == ',') {
                ++pos;
                skipWs();
                if (pos < len && s[pos] == '}') { ++pos; return true; }
                continue;
            }
            if (pos < len && s[pos] == '}') { ++pos; return true; }
            return false;
        }
        return false;
    }
};

inline bool parseMiniJson(std::string_view text, JVal& out) {
    MiniJsonParser p{text.data(), text.size(), 0};
    return p.parse(out);
}

inline void appendJsonEscaped(std::string& out, std::string_view s) {
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
}

inline void appendJsonString(std::string& out, std::string_view s) {
    out.push_back('"');
    appendJsonEscaped(out, s);
    out.push_back('"');
}

inline std::string formatJsonDouble(double d) {
    if (!std::isfinite(d)) return "0";
    if (d == 0.0) return "0";
    const double tr = std::trunc(d);
    if (tr == d && std::fabs(d) < 9e15) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(tr));
        return std::string(buf);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.17g", d);
    return std::string(buf);
}

}  // namespace vm
}  // namespace gdsf
