#include "json.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>

namespace qwenty {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {  // invalid UTF-8: fall back to lenient decoding (U+FFFD for bad bytes)
        n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) return std::wstring();
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
        return w;
    }
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

std::string JsonEscapeUtf8(const std::wstring& w) {
    std::string u = WideToUtf8(w), j;
    j.reserve(u.size() + 8);
    for (unsigned char c : u) {
        switch (c) {
            case '"': j += "\\\""; break;
            case '\\': j += "\\\\"; break;
            case '\n': j += "\\n"; break;
            case '\r': j += "\\r"; break;
            case '\t': j += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof(b), "\\u%04x", c);
                    j += b;
                } else {
                    j.push_back(static_cast<char>(c));
                }
        }
    }
    return j;
}

const JsonValue* JsonValue::Get(const char* key) const {
    if (type != Obj) return nullptr;
    for (const auto& kv : o)
        if (kv.first == key) return &kv.second;
    return nullptr;
}

namespace {

struct Parser {
    const std::string& t;
    size_t p = 0;
    explicit Parser(const std::string& s) : t(s) {}

    void Ws() {
        while (p < t.size() && (t[p] == ' ' || t[p] == '\t' || t[p] == '\n' || t[p] == '\r')) ++p;
    }
    bool Lit(const char* lit) {
        size_t n = std::char_traits<char>::length(lit);
        if (t.compare(p, n, lit) != 0) return false;
        p += n;
        return true;
    }
    static int Hex(char h) {
        if (h >= '0' && h <= '9') return h - '0';
        if (h >= 'a' && h <= 'f') return h - 'a' + 10;
        if (h >= 'A' && h <= 'F') return h - 'A' + 10;
        return -1;
    }
    bool Hex4(unsigned& code) {
        if (p + 4 > t.size()) return false;
        code = 0;
        for (int i = 0; i < 4; ++i) {
            int h = Hex(t[p++]);
            if (h < 0) return false;
            code = (code << 4) | static_cast<unsigned>(h);
        }
        return true;
    }
    bool String(std::string& rawUtf8, std::wstring* wide) {
        // t[p] == '"'
        ++p;
        std::string raw;
        std::wstring w;
        auto flushRaw = [&]() {
            if (wide && !raw.empty()) {
                w += Utf8ToWide(raw);
                raw.clear();
            }
        };
        while (p < t.size()) {
            unsigned char c = static_cast<unsigned char>(t[p++]);
            if (c == '"') {
                flushRaw();
                if (wide) *wide = w;
                else rawUtf8 = raw;
                return true;
            }
            if (c < 0x20) return false;
            if (c != '\\') {
                raw.push_back(static_cast<char>(c));
                continue;
            }
            if (p >= t.size()) return false;
            char e = t[p++];
            if (e == 'u') {
                unsigned code = 0;
                if (!Hex4(code)) return false;
                flushRaw();
                wchar_t hi = static_cast<wchar_t>(code);
                if (code >= 0xD800 && code <= 0xDBFF) {
                    if (p + 6 <= t.size() && t[p] == '\\' && t[p + 1] == 'u') {
                        size_t save = p;
                        p += 2;
                        unsigned lo = 0;
                        if (Hex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                            if (wide) {
                                w.push_back(hi);
                                w.push_back(static_cast<wchar_t>(lo));
                            }
                        } else {
                            p = save;  // lone high surrogate: drop it
                        }
                    }
                } else if (code >= 0xDC00 && code <= 0xDFFF) {
                    // lone low surrogate: drop
                } else if (wide) {
                    w.push_back(hi);
                } else {
                    raw += WideToUtf8(std::wstring(1, hi));
                }
                continue;
            }
            switch (e) {
                case 'n': raw.push_back('\n'); break;
                case 'r': raw.push_back('\r'); break;
                case 't': raw.push_back('\t'); break;
                case 'b': raw.push_back('\b'); break;
                case 'f': raw.push_back('\f'); break;
                case '"': case '\\': case '/': raw.push_back(e); break;
                default: return false;
            }
        }
        return false;
    }
    bool Value(JsonValue& v, int depth) {
        if (depth > 32) return false;
        Ws();
        if (p >= t.size()) return false;
        char c = t[p];
        if (c == '{') {
            ++p;
            v.type = JsonValue::Obj;
            Ws();
            if (p < t.size() && t[p] == '}') { ++p; return true; }
            for (;;) {
                Ws();
                if (p >= t.size() || t[p] != '"') return false;
                std::string key;
                if (!String(key, nullptr)) return false;
                Ws();
                if (p >= t.size() || t[p] != ':') return false;
                ++p;
                JsonValue child;
                if (!Value(child, depth + 1)) return false;
                v.o.emplace_back(std::move(key), std::move(child));
                Ws();
                if (p >= t.size()) return false;
                if (t[p] == ',') { ++p; continue; }
                if (t[p] == '}') { ++p; return true; }
                return false;
            }
        }
        if (c == '[') {
            ++p;
            v.type = JsonValue::Arr;
            Ws();
            if (p < t.size() && t[p] == ']') { ++p; return true; }
            for (;;) {
                JsonValue child;
                if (!Value(child, depth + 1)) return false;
                v.a.push_back(std::move(child));
                Ws();
                if (p >= t.size()) return false;
                if (t[p] == ',') { ++p; continue; }
                if (t[p] == ']') { ++p; return true; }
                return false;
            }
        }
        if (c == '"') {
            v.type = JsonValue::Str;
            std::string unused;
            return String(unused, &v.s);
        }
        if (Lit("true")) { v.type = JsonValue::Bool; v.b = true; return true; }
        if (Lit("false")) { v.type = JsonValue::Bool; v.b = false; return true; }
        if (Lit("null")) { v.type = JsonValue::Null; return true; }
        // number
        size_t start = p;
        if (p < t.size() && (t[p] == '-' || t[p] == '+')) ++p;
        while (p < t.size() && ((t[p] >= '0' && t[p] <= '9') || t[p] == '.' || t[p] == 'e' || t[p] == 'E' || t[p] == '-' || t[p] == '+')) ++p;
        if (p == start) return false;
        v.type = JsonValue::Num;
        v.n = std::strtod(t.substr(start, p - start).c_str(), nullptr);
        return true;
    }
};

}  // namespace

bool JsonParse(const std::string& utf8, JsonValue& out) {
    try {
        Parser ps(utf8);
        JsonValue v;
        if (!ps.Value(v, 0)) return false;
        ps.Ws();
        if (ps.p != utf8.size()) return false;
        out = std::move(v);
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace qwenty
