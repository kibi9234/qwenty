// Minimal JSON parser (UTF-8 in, UTF-16 strings out) for the server's v2 responses. No exceptions escape.
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace qwenty {

struct JsonValue {
    enum Type { Null, Bool, Num, Str, Arr, Obj };
    Type type = Null;
    bool b = false;
    double n = 0;
    std::wstring s;
    std::vector<JsonValue> a;
    std::vector<std::pair<std::string, JsonValue>> o;

    const JsonValue* Get(const char* key) const;  // object member or nullptr
    bool IsStr() const { return type == Str; }
    bool IsArr() const { return type == Arr; }
};

// Parses one JSON document. Returns false on any syntax error / excessive nesting (depth > 32) / invalid UTF-8.
bool JsonParse(const std::string& utf8, JsonValue& out);

// JSON string escaping helper: wide string -> escaped UTF-8 (without surrounding quotes).
std::string JsonEscapeUtf8(const std::wstring& w);

std::wstring Utf8ToWide(const std::string& s);
std::string WideToUtf8(const std::wstring& w);

}  // namespace qwenty
