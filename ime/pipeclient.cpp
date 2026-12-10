#include "pipeclient.h"
#include "json.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>

namespace qwenty {
namespace {

std::wstring g_pipeName = L"\\\\.\\pipe\\qwenty-engine";
#define kPipeName (g_pipeName.c_str())
const DWORD kConnectBudgetMs = 1500;   // 接続 (サーバー起動待ち込み) の上限
const DWORD kResponseBudgetMs = 5000;  // 応答待ちの上限 (初回はエンジンのロード待ちを含む)
const DWORD kFailBackoffMs = 5000;     // 失敗後はしばらく試行しない

std::wstring g_serverScript;
std::wstring g_context;                 // 左文脈 (Zenzai 用)
volatile LONG g_launched = 0;           // プロセスごとに 1 回だけ起動を試みる
volatile LONG g_failTick = 0;           // 0 = 失敗なし
volatile LONG g_failActive = 0;
volatile LONG g_quickFailTick = 0;      // 即時モード (入力予測) 専用の失敗バックオフ
volatile LONG g_quickFailActive = 0;
const DWORD kQuickBackoffMs = 2000;

bool IsFailBackoff() {
    if (!g_failActive) return false;
    return static_cast<DWORD>(GetTickCount() - static_cast<DWORD>(g_failTick)) < kFailBackoffMs;
}
void MarkFail() {
    g_failTick = static_cast<LONG>(GetTickCount());
    g_failActive = 1;
}
void ClearFail() { g_failActive = 0; }

// node.exe を探して sidecar を起動する (非同期、待たない)
void LaunchServer() {
    if (InterlockedExchange(&g_launched, 1) != 0) return;
    if (g_serverScript.empty()) return;
    if (GetFileAttributesW(g_serverScript.c_str()) == INVALID_FILE_ATTRIBUTES) return;

    wchar_t node[MAX_PATH * 2] = {0};
    // 配布版は server\node\node.exe を同梱する: あればそれを優先する
    std::wstring bundled = g_serverScript.substr(0, g_serverScript.find_last_of(L"\\/") + 1) + L"node\\node.exe";
    DWORD n = 0;
    if (bundled.size() < MAX_PATH * 2 && GetFileAttributesW(bundled.c_str()) != INVALID_FILE_ATTRIBUTES) {
        lstrcpyW(node, bundled.c_str());
        n = static_cast<DWORD>(bundled.size());
    } else {
        n = SearchPathW(nullptr, L"node.exe", nullptr, static_cast<DWORD>(sizeof(node) / sizeof(node[0])), node, nullptr);
    }
    if (n == 0 || n >= sizeof(node) / sizeof(node[0])) {
        const wchar_t* fallback = L"C:\\Program Files\\nodejs\\node.exe";
        if (GetFileAttributesW(fallback) == INVALID_FILE_ATTRIBUTES) return;
        lstrcpyW(node, fallback);
    }

    std::wstring cmd = L"\"";
    cmd += node;
    cmd += L"\" \"";
    cmd += g_serverScript;
    cmd += L"\"";
    if (g_pipeName != L"\\\\.\\pipe\\qwenty-engine") {  // テスト用の別名パイプ
        cmd += L" \"--pipe=";
        cmd += g_pipeName;
        cmd += L"\"";
    }

    std::wstring dir = g_serverScript;
    size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir.resize(slash);

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    std::wstring mutableCmd = cmd;  // CreateProcessW は書き込み可能バッファを要求する
    DWORD flags = CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT;
    BOOL ok = CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, FALSE, flags | CREATE_BREAKAWAY_FROM_JOB, nullptr,
                             dir.c_str(), &si, &pi);
    if (!ok) {
        ok = CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, FALSE, flags, nullptr, dir.c_str(), &si, &pi);
    }
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// 接続。成功したら overlapped 用ハンドルを返す。
HANDLE ConnectPipe(std::wstring* err, DWORD budgetMs = kConnectBudgetMs, bool allowLaunch = true) {
    const DWORD start = GetTickCount();
    for (;;) {
        HANDLE h = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        DWORD e = GetLastError();
        DWORD elapsed = GetTickCount() - start;
        if (e == ERROR_ACCESS_DENIED) {  // AppContainer 等: あきらめる
            if (err) *err = L"pipe access denied";
            return INVALID_HANDLE_VALUE;
        }
        if (elapsed >= budgetMs) {
            if (err) *err = L"pipe connect timeout";
            return INVALID_HANDLE_VALUE;
        }
        if (e == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(kPipeName, std::min<DWORD>(100, budgetMs - elapsed));
        } else if (!allowLaunch) {  // 即時モード: サーバーが居なければ待たずに諦める
            if (err) *err = L"pipe not found";
            return INVALID_HANDLE_VALUE;
        } else {  // ERROR_FILE_NOT_FOUND 等
            LaunchServer();
            Sleep(40);
        }
    }
}

bool WaitIo(HANDLE h, OVERLAPPED& ov, DWORD timeoutMs, DWORD& transferred) {
    DWORD w = WaitForSingleObject(ov.hEvent, timeoutMs);
    if (w != WAIT_OBJECT_0) {
        CancelIoEx(h, &ov);
        GetOverlappedResult(h, &ov, &transferred, TRUE);
        return false;
    }
    return GetOverlappedResult(h, &ov, &transferred, FALSE) != FALSE;
}

bool Exchange(HANDLE h, const std::string& req, std::string& line, std::wstring* err, DWORD writeMs = 2000,
              DWORD responseBudgetMs = kResponseBudgetMs) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) return false;
    bool ok = false;
    do {
        OVERLAPPED ov = {};
        ov.hEvent = ev;
        DWORD done = 0;
        std::string payload = req + "\n";
        if (!WriteFile(h, payload.data(), static_cast<DWORD>(payload.size()), nullptr, &ov) &&
            GetLastError() != ERROR_IO_PENDING) {
            if (err) *err = L"write failed";
            break;
        }
        if (!WaitIo(h, ov, writeMs, done)) {
            if (err) *err = L"write timeout";
            break;
        }
        const DWORD start = GetTickCount();
        std::string buf;
        char tmp[4096];
        for (;;) {
            DWORD elapsed = GetTickCount() - start;
            if (elapsed >= responseBudgetMs) {
                if (err) *err = L"response timeout";
                break;
            }
            ResetEvent(ev);
            OVERLAPPED rov = {};
            rov.hEvent = ev;
            DWORD got = 0;
            if (!ReadFile(h, tmp, sizeof(tmp), nullptr, &rov) && GetLastError() != ERROR_IO_PENDING) {
                if (err) *err = L"read failed";
                break;
            }
            if (!WaitIo(h, rov, responseBudgetMs - elapsed, got) || got == 0) {
                if (err) *err = L"read timeout";
                break;
            }
            buf.append(tmp, got);
            size_t nl = buf.find('\n');
            if (nl != std::string::npos) {
                line = buf.substr(0, nl);
                ok = true;
                break;
            }
            if (buf.size() > (8u << 20)) break;
        }
    } while (false);
    CloseHandle(ev);
    return ok;
}

// "key": "..." の文字列値を取り出す (JSON エスケープ解除)
bool ExtractString(const std::string& json, const char* key, std::string& value) {
    std::string pat = std::string("\"") + key + "\":\"";
    size_t p = json.find(pat);
    if (p == std::string::npos) return false;
    p += pat.size();
    std::wstring w;
    std::string raw;
    while (p < json.size()) {
        char c = json[p++];
        if (c == '"') {
            value = raw;
            return true;
        }
        if (c != '\\') {
            raw.push_back(c);
            continue;
        }
        if (p >= json.size()) break;
        char e = json[p++];
        switch (e) {
            case 'n': raw.push_back('\n'); break;
            case 'r': raw.push_back('\r'); break;
            case 't': raw.push_back('\t'); break;
            case 'b': raw.push_back('\b'); break;
            case 'f': raw.push_back('\f'); break;
            case 'u': {
                if (p + 4 > json.size()) return false;
                unsigned code = 0;
                for (int i = 0; i < 4; ++i) {
                    char h = json[p++];
                    code <<= 4;
                    if (h >= '0' && h <= '9') code |= h - '0';
                    else if (h >= 'a' && h <= 'f') code |= h - 'a' + 10;
                    else if (h >= 'A' && h <= 'F') code |= h - 'A' + 10;
                    else return false;
                }
                // UTF-16 単位 -> UTF-8 は後段でまとめるため、一旦サロゲートも含めて WTF-8 風に積む
                wchar_t wc = static_cast<wchar_t>(code);
                std::string tmp = WideToUtf8(std::wstring(1, wc));
                if (tmp.empty()) {  // 孤立サロゲートは捨てる (ペアは下で救済)
                    if (code >= 0xD800 && code <= 0xDBFF && p + 6 <= json.size() && json[p] == '\\' && json[p + 1] == 'u') {
                        unsigned lo = 0;
                        bool good = true;
                        for (int i = 0; i < 4; ++i) {
                            char h = json[p + 2 + i];
                            lo <<= 4;
                            if (h >= '0' && h <= '9') lo |= h - '0';
                            else if (h >= 'a' && h <= 'f') lo |= h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') lo |= h - 'A' + 10;
                            else good = false;
                        }
                        if (good && lo >= 0xDC00 && lo <= 0xDFFF) {
                            p += 6;
                            std::wstring pair;
                            pair.push_back(static_cast<wchar_t>(code));
                            pair.push_back(static_cast<wchar_t>(lo));
                            raw += WideToUtf8(pair);
                        }
                    }
                } else {
                    raw += tmp;
                }
                break;
            }
            default: raw.push_back(e); break;  // " \ /
        }
    }
    return false;
}

}  // namespace

int ReadStrength() {
    // 既定 120: 80 だと短い文の 4 割ほどが無変換になり「Qwenese にならない」と感じるため
    DWORD v = 120, size = sizeof(v), type = 0;
    LSTATUS r = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Qwenty", L"Strength", RRF_RT_REG_DWORD, &type, &v, &size);
    if (r != ERROR_SUCCESS) return 120;
    if (v > 200) v = 200;
    return static_cast<int>(v);
}

void PipeSetServerScript(const std::wstring& path) { g_serverScript = path; }

uint32_t RandomSeed() {
    static volatile LONG counter = 0;
    LARGE_INTEGER q = {};
    QueryPerformanceCounter(&q);
    uint32_t x = static_cast<uint32_t>(q.LowPart) ^ (GetCurrentProcessId() * 2654435761u) ^
                 (static_cast<uint32_t>(InterlockedIncrement(&counter)) * 0x9E3779B9u) ^ GetTickCount();
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

std::string BuildRequestJson(const std::wstring& text, int strength, uint32_t seed) {
    std::string u = WideToUtf8(text);
    std::string j = "{\"text\":\"";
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
    char tail[64];
    std::snprintf(tail, sizeof(tail), "\",\"strength\":%d,\"seed\":%u}", strength, static_cast<unsigned>(seed));
    j += tail;
    return j;
}

bool ParseResponseJson(const std::string& line, std::wstring& text, std::wstring& error) {
    if (line.find("\"ok\":true") != std::string::npos) {
        std::string t;
        if (!ExtractString(line, "text", t)) return false;
        text = Utf8ToWide(t);
        return true;
    }
    std::string e;
    if (ExtractString(line, "error", e)) error = Utf8ToWide(e);
    return false;
}

bool PipeTranslate(const std::wstring& text, int strength, uint32_t seed, std::wstring& out, std::wstring* error) {
    if (text.empty()) return false;
    if (IsFailBackoff()) {
        if (error) *error = L"server unavailable (backoff)";
        return false;
    }
    if (strength < 0) strength = 0;
    if (strength > 200) strength = 200;

    std::wstring err;
    HANDLE h = ConnectPipe(&err);
    if (h == INVALID_HANDLE_VALUE) {
        MarkFail();
        if (error) *error = err;
        return false;
    }
    std::string line;
    bool ok = Exchange(h, BuildRequestJson(text, strength, seed), line, &err);
    CloseHandle(h);
    if (!ok) {
        MarkFail();
        if (error) *error = err;
        return false;
    }
    std::wstring result, serr;
    if (!ParseResponseJson(line, result, serr)) {
        if (error) *error = serr.empty() ? L"bad response" : serr;
        return false;  // サーバーは生きているので backoff はしない
    }
    ClearFail();
    out = result;
    return true;
}

bool PipeTranslateQuick(const std::wstring& text, int strength, uint32_t seed, DWORD timeoutMs, bool useBackoff,
                        std::wstring& out, std::wstring* error) {
    if (text.empty() || timeoutMs == 0) return false;
    if (IsFailBackoff()) {  // 通常変換が不調なら即時モードも試さない
        if (error) *error = L"server unavailable (backoff)";
        return false;
    }
    if (useBackoff && g_quickFailActive &&
        static_cast<DWORD>(GetTickCount() - static_cast<DWORD>(g_quickFailTick)) < kQuickBackoffMs) {
        if (error) *error = L"quick backoff";
        return false;
    }
    if (strength < 0) strength = 0;
    if (strength > 200) strength = 200;
    const DWORD start = GetTickCount();
    std::wstring err;
    bool ok = false;
    std::string line;
    HANDLE h = ConnectPipe(&err, timeoutMs, false);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD used = GetTickCount() - start;
        DWORD left = used >= timeoutMs ? 1 : timeoutMs - used;
        ok = Exchange(h, BuildRequestJson(text, strength, seed), line, &err, left, left);
        CloseHandle(h);
    }
    std::wstring result, serr;
    if (ok && ParseResponseJson(line, result, serr)) {
        out = result;
        g_quickFailActive = 0;
        return true;
    }
    if (error) *error = serr.empty() ? err : serr;
    if (useBackoff) {
        g_quickFailTick = static_cast<LONG>(GetTickCount());
        g_quickFailActive = 1;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Protocol v2 (convert / candidates)
// ---------------------------------------------------------------------------
void PipeSetContext(const std::wstring& ctx) {
    g_context = ctx.size() > 40 ? ctx.substr(ctx.size() - 40) : ctx;  // サーバー側でも 20 文字に切る
}

void PipeSetName(const std::wstring& nameOrPath) {
    if (nameOrPath.empty()) return;
    if (nameOrPath.compare(0, 9, L"\\\\.\\pipe\\") == 0) g_pipeName = nameOrPath;
    else g_pipeName = L"\\\\.\\pipe\\" + nameOrPath;
}

std::string BuildConvertRequestJson(const char* op, const std::wstring& reading, int strength, uint32_t seed,
                                    const std::vector<int>* cuts, int index, bool qcand, int zenzWaitMs) {
    if (strength < 0) strength = 0;
    if (strength > 200) strength = 200;
    std::string j = "{\"op\":\"";
    j += op;
    j += "\",\"reading\":\"";
    j += JsonEscapeUtf8(reading);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "\",\"strength\":%d,\"seed\":%u", strength, static_cast<unsigned>(seed));
    j += buf;
    if (cuts) {
        j += ",\"boundaries\":[";
        for (size_t i = 0; i < cuts->size(); ++i) {
            if (i) j += ",";
            j += std::to_string((*cuts)[i]);
        }
        j += "]";
    }
    if (index >= 0) j += ",\"index\":" + std::to_string(index);
    if (!qcand) j += ",\"qcand\":false";
    if (!g_context.empty()) j += ",\"context\":\"" + JsonEscapeUtf8(g_context) + "\"";
    if (zenzWaitMs >= 0) j += ",\"zenzWaitMs\":" + std::to_string(zenzWaitMs);
    j += "}";
    return j;
}

namespace {
bool KindFromString(const std::wstring& s, SegKind& k) {
    if (s == L"kanji") k = SegKind::Kanji;
    else if (s == L"qwenese") k = SegKind::Qwenese;
    else if (s == L"hiragana") k = SegKind::Hiragana;
    else if (s == L"katakana") k = SegKind::Katakana;
    else return false;
    return true;
}

bool ParseCandArray(const JsonValue* arr, std::vector<SegCand>& out) {
    if (!arr || !arr->IsArr()) return false;
    out.clear();
    for (const JsonValue& c : arr->a) {
        const JsonValue* t = c.Get("text");
        const JsonValue* k = c.Get("kind");
        if (!t || !t->IsStr()) return false;
        SegCand sc;
        sc.text = t->s;
        if (k && k->IsStr()) {
            if (!KindFromString(k->s, sc.kind)) sc.kind = SegKind::Kanji;
        }
        if (sc.text.empty()) continue;
        out.push_back(std::move(sc));
    }
    return true;
}

bool ParseStrArray(const JsonValue* arr, std::vector<std::wstring>& out) {
    if (!arr || !arr->IsArr()) return false;
    out.clear();
    for (const JsonValue& v : arr->a) {
        if (!v.IsStr()) return false;
        out.push_back(v.s);
    }
    return true;
}

bool ResponseOk(const JsonValue& root, std::wstring& error) {
    if (root.type != JsonValue::Obj) {
        error = L"bad response";
        return false;
    }
    const JsonValue* ok = root.Get("ok");
    if (!ok || ok->type != JsonValue::Bool || !ok->b) {
        const JsonValue* e = root.Get("error");
        error = (e && e->IsStr()) ? e->s : L"error";
        return false;
    }
    return true;
}
}  // namespace

bool ParseConvertResponse(const std::string& line, ConvResult& out, std::wstring& error) {
    JsonValue root;
    if (!JsonParse(line, root)) {
        error = L"bad json";
        return false;
    }
    if (!ResponseOk(root, error)) return false;
    ConvResult r;
    const JsonValue* segs = root.Get("segments");
    if (!segs || !segs->IsArr() || segs->a.empty() || segs->a.size() > 200) {
        error = L"no segments";
        return false;
    }
    int pos = 0;
    for (const JsonValue& s : segs->a) {
        ConvSegment cs;
        const JsonValue* rd = s.Get("reading");
        if (!rd || !rd->IsStr() || rd->s.empty()) {
            error = L"bad segment";
            return false;
        }
        cs.reading = rd->s;
        cs.start = pos;
        pos += static_cast<int>(cs.reading.size());
        cs.end = pos;
        if (!ParseCandArray(s.Get("candidates"), cs.cands) || cs.cands.empty()) {
            error = L"bad candidates";
            return false;
        }
        const JsonValue* part = s.Get("partial");
        cs.partial = part && part->type == JsonValue::Bool && part->b;
        r.segs.push_back(std::move(cs));
    }
    const JsonValue* b = root.Get("best");
    if (b && b->IsStr()) r.best = b->s;
    if (!ParseStrArray(root.Get("bestSegments"), r.bestSegs) || r.bestSegs.size() != r.segs.size()) {
        r.bestSegs.clear();
        for (const ConvSegment& s : r.segs) r.bestSegs.push_back(s.cands[0].text);
    }
    if (r.best.empty()) {
        for (const std::wstring& s : r.bestSegs) r.best += s;
    }
    const JsonValue* q = root.Get("qwenese");
    if (q && q->IsStr() && ParseStrArray(root.Get("qweneseSegments"), r.qwSegs) && r.qwSegs.size() == r.segs.size()) {
        r.qwenese = q->s;
        r.hasQwenese = !r.qwenese.empty();
    } else {
        r.qwSegs.clear();
    }
    const JsonValue* zs = root.Get("zenz");
    r.zenzPending = zs && zs->IsStr() && zs->s == L"pending";
    const JsonValue* rdg = root.Get("reading");
    if (rdg && rdg->IsStr()) r.reading = rdg->s;
    else for (const ConvSegment& s : r.segs) r.reading += s.reading;
    for (size_t i = 1; i < r.segs.size(); ++i) r.cuts.push_back(r.segs[i].start);
    out = std::move(r);
    return true;
}

bool ParseCandidatesResponse(const std::string& line, std::vector<SegCand>& out, std::wstring& error) {
    JsonValue root;
    if (!JsonParse(line, root)) {
        error = L"bad json";
        return false;
    }
    if (!ResponseOk(root, error)) return false;
    std::vector<SegCand> c;
    if (!ParseCandArray(root.Get("candidates"), c) || c.empty()) {
        error = L"bad candidates";
        return false;
    }
    out = std::move(c);
    return true;
}

namespace {
volatile LONG g_loadingUntil = 0;  // 読み込み中 (loading) を受けたら短時間は問い合わせない
volatile LONG g_loadingActive = 0;
volatile LONG g_cqFailTick = 0;
volatile LONG g_cqFailActive = 0;

bool ExchangeV2(const std::string& req, std::string& line, DWORD timeoutMs, bool allowLaunch, std::wstring* err) {
    const DWORD start = GetTickCount();
    HANDLE h = ConnectPipe(err, std::min<DWORD>(timeoutMs, kConnectBudgetMs), allowLaunch);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD used = GetTickCount() - start;
    DWORD left = used >= timeoutMs ? 1 : timeoutMs - used;
    bool ok = Exchange(h, req, line, err, std::min<DWORD>(left, 2000), left);
    CloseHandle(h);
    return ok;
}
}  // namespace

bool PipeConvert(const std::wstring& reading, int strength, uint32_t seed, const std::vector<int>* cuts, DWORD timeoutMs,
                 ConvResult& out, std::wstring* error) {
    if (reading.empty()) return false;
    if (IsFailBackoff()) {
        if (error) *error = L"server unavailable (backoff)";
        return false;
    }
    const std::string req = BuildConvertRequestJson("convert", reading, strength, seed, cuts, -1, true, 500);
    const DWORD start = GetTickCount();
    std::wstring err;
    for (;;) {
        DWORD elapsed = GetTickCount() - start;
        if (elapsed >= timeoutMs) {
            if (error) *error = err.empty() ? L"timeout" : err;
            return false;
        }
        std::string line;
        if (!ExchangeV2(req, line, timeoutMs - elapsed, true, &err)) {
            MarkFail();
            if (error) *error = err;
            return false;
        }
        std::wstring perr;
        if (ParseConvertResponse(line, out, perr)) {
            ClearFail();
            g_loadingActive = 0;
            return true;
        }
        err = perr;
        if (perr == L"loading") {  // 辞書の読み込み中: 少し待って再試行
            Sleep(40);
            continue;
        }
        if (error) *error = perr;
        return false;  // サーバーは生きているので backoff はしない
    }
}

bool PipeConvertQuick(const std::wstring& reading, int strength, uint32_t seed, const std::vector<int>* cuts,
                      DWORD timeoutMs, ConvResult& out, std::wstring* error, bool qcand, int zenzWaitMs) {
    if (reading.empty() || timeoutMs == 0) return false;
    const DWORD now = GetTickCount();
    if (IsFailBackoff()) {
        if (error) *error = L"server unavailable (backoff)";
        return false;
    }
    if (g_loadingActive && static_cast<DWORD>(now - static_cast<DWORD>(g_loadingUntil)) > 0x7fffffffu) {
        if (error) *error = L"loading";
        return false;
    }
    if (g_cqFailActive && static_cast<DWORD>(now - static_cast<DWORD>(g_cqFailTick)) < kQuickBackoffMs) {
        if (error) *error = L"quick backoff";
        return false;
    }
    std::string line;
    std::wstring err;
    bool ok = ExchangeV2(BuildConvertRequestJson("convert", reading, strength, seed, cuts, -1, qcand, zenzWaitMs), line, timeoutMs, false,
                         &err);
    if (ok) {
        std::wstring perr;
        if (ParseConvertResponse(line, out, perr)) {
            g_cqFailActive = 0;
            g_loadingActive = 0;
            return true;
        }
        if (perr == L"loading") {
            g_loadingUntil = static_cast<LONG>(GetTickCount() + 400);
            g_loadingActive = 1;
        }
        if (error) *error = perr;
        return false;
    }
    g_cqFailTick = static_cast<LONG>(GetTickCount());
    g_cqFailActive = 1;
    if (error) *error = err;
    return false;
}

bool PipeSegCandidates(const std::wstring& reading, int strength, uint32_t seed, const std::vector<int>* cuts, int index,
                       DWORD timeoutMs, std::vector<SegCand>& out, std::wstring* error) {
    if (reading.empty() || index < 0) return false;
    if (IsFailBackoff()) {
        if (error) *error = L"server unavailable (backoff)";
        return false;
    }
    std::string line;
    std::wstring err;
    if (!ExchangeV2(BuildConvertRequestJson("candidates", reading, strength, seed, cuts, index, true, 500), line, timeoutMs, true, &err)) {
        MarkFail();
        if (error) *error = err;
        return false;
    }
    std::wstring perr;
    if (ParseCandidatesResponse(line, out, perr)) return true;
    if (error) *error = perr;
    return false;
}

bool PipeSendRaw(const std::string& json, std::string& responseLine, DWORD timeoutMs, std::wstring* error) {
    return ExchangeV2(json, responseLine, timeoutMs, true, error);
}

bool ReadLiveConversion() {
    DWORD v = 1, size = sizeof(v), type = 0;
    LSTATUS r = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Qwenty", L"LiveConversion", RRF_RT_REG_DWORD, &type, &v, &size);
    if (r != ERROR_SUCCESS) return true;
    return v != 0;
}

void PipeWarmup() {
    if (g_serverScript.empty()) return;
    if (!WaitNamedPipeW(kPipeName, 1) && GetLastError() == ERROR_FILE_NOT_FOUND) LaunchServer();
}

bool ReadPredictionEnabled() {
    DWORD v = 1, size = sizeof(v), type = 0;
    LSTATUS r = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Qwenty", L"Prediction", RRF_RT_REG_DWORD, &type, &v, &size);
    if (r != ERROR_SUCCESS) return true;
    return v != 0;
}

}  // namespace qwenty

