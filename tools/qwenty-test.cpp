// Qwenty 非 TSF 部分のテスト exe: ローマ字表 / IFELanguage / パイプクライアント
// 何も登録しない。使い方: qwenty-test.exe [server\qwenty-server.mjs のパス] [--no-pipe]
#include <windows.h>
#include <objbase.h>
#include <cstdio>
#include <string>
#include "../ime/romaji.h"
#include "../ime/ife.h"
#include "../ime/pipeclient.h"
#include "../ime/candidates.h"
#include "../ime/json.h"
#include <vector>

using namespace qwenty;

static int g_fail = 0, g_pass = 0;

static void PrintW(const wchar_t* prefix, const std::wstring& s) {
    // コンソールコードページに依存しないよう UTF-8 で書き出す
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    std::wstring line = std::wstring(prefix) + s + L"\n";
    int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), &u[0], n, nullptr, nullptr);
    DWORD w;
    WriteFile(h, u.data(), (DWORD)u.size(), &w, nullptr);
}

static void Check(bool ok, const std::wstring& name, const std::wstring& detail = L"") {
    if (ok) ++g_pass; else ++g_fail;
    PrintW(ok ? L"[PASS] " : L"[FAIL] ", name + (detail.empty() ? L"" : L"  " + detail));
}

static void Romaji(const char* in, const wchar_t* expect) {
    std::wstring got = RomajiConvertAll(in);
    std::wstring name = std::wstring(in, in + strlen(in)) + L" -> " + expect;
    Check(got == expect, name, got == expect ? L"" : L"got: " + got);
}

static std::string ToUtf8(const std::wstring& w) { return WideToUtf8(w); }

// v2 の JSON / 文節計算 (サーバー不要)
static void TestV2Pure() {
    typedef std::vector<std::wstring> V;
    typedef std::vector<int> I;
    wprintf(L"== json ==\n");
    {
        JsonValue v;
        Check(JsonParse(u8"{\"a\":[1,2.5,-3e2],\"s\":\"x\\ty\\u3042\\ud83d\\ude00\\\"\",\"b\":true,\"n\":null,\"o\":{}}", v) && v.type == JsonValue::Obj,
              L"json: object parses");
        const JsonValue* s = v.Get("s");
        Check(s && s->IsStr() && s->s == std::wstring(L"x\ty\u3042") + L"\xD83D\xDE00" + L"\"", L"json: escapes, \\u, surrogate pair");
        const JsonValue* a = v.Get("a");
        Check(a && a->IsArr() && a->a.size() == 3 && a->a[1].n == 2.5 && a->a[2].n == -300, L"json: numbers");
        Check(v.Get("b") && v.Get("b")->b && v.Get("n") && v.Get("n")->type == JsonValue::Null && !v.Get("zzz"), L"json: bool/null/missing");
        JsonValue d;
        Check(JsonParse(u8"{\"t\":\"今日は快晴\"}", d) && d.Get("t") && d.Get("t")->s == L"今日は快晴", L"json: raw UTF-8");
        JsonValue bad;
        Check(!JsonParse("{\"a\":", bad) && !JsonParse("[1,2", bad) && !JsonParse("{\"a\" 1}", bad) && !JsonParse("{} x", bad) &&
                  !JsonParse("\"unterminated", bad) && !JsonParse("", bad) && !JsonParse("{\"a\":\"\\q\"}", bad),
              L"json: malformed input rejected");
        std::string deep(100, '[');
        Check(!JsonParse(deep, bad), L"json: excessive nesting rejected");
        Check(JsonEscapeUtf8(L"a\"b\\c\n\t\x01") == "a\\\"b\\\\c\\n\\t\\u0001", L"json: escape helper");
    }

    wprintf(L"== v2 request / response ==\n");
    {
        std::string r = BuildConvertRequestJson("convert", L"かいせい\"", 120, 7, nullptr);
        Check(r == u8"{\"op\":\"convert\",\"reading\":\"かいせい\\\"\",\"strength\":120,\"seed\":7}", L"convert request json", std::wstring(r.begin(), r.end()));
        I cuts = {4, 8};
        r = BuildConvertRequestJson("candidates", L"あ", 300, 1, &cuts, 2, false);
        Check(r == "{\"op\":\"candidates\",\"reading\":\"\xE3\x81\x82\",\"strength\":200,\"seed\":1,\"boundaries\":[4,8],\"index\":2,\"qcand\":false}",
              L"candidates request json (clamped strength, boundaries, index, qcand:false)");
        I none;
        r = BuildConvertRequestJson("convert", L"あ", 0, 1, &none);
        Check(r.find("\"boundaries\":[]") != std::string::npos, L"empty boundaries array is sent");
        // Zenzai: 左文脈と待ち時間
        PipeSetContext(L"私の名前は\"");
        r = BuildConvertRequestJson("convert", L"みわです", 120, 1, nullptr, -1, true, 500);
        Check(r.find(u8"\"context\":\"私の名前は\\\"\"") != std::string::npos && r.find("\"zenzWaitMs\":500") != std::string::npos,
              L"convert request carries context and zenzWaitMs");
        PipeSetContext(std::wstring());
        r = BuildConvertRequestJson("convert", L"みわです", 120, 1, nullptr);
        Check(r.find("context") == std::string::npos && r.find("zenzWaitMs") == std::string::npos, L"no context / wait when unset");
        {
            ConvResult zr;
            std::wstring zerr;
            const char* zp = u8"{\"ok\":true,\"segments\":[{\"reading\":\"あ\",\"candidates\":[{\"text\":\"亜\",\"kind\":\"kanji\"}]}],\"best\":\"亜\",\"zenz\":\"pending\"}";
            Check(ParseConvertResponse(zp, zr, zerr) && zr.zenzPending, L"parse convert: zenz pending flag");
            const char* za = u8"{\"ok\":true,\"segments\":[{\"reading\":\"あ\",\"candidates\":[{\"text\":\"亜\",\"kind\":\"kanji\"}]}],\"best\":\"亜\",\"zenz\":\"aligned\"}";
            Check(ParseConvertResponse(za, zr, zerr) && !zr.zenzPending, L"parse convert: zenz aligned is not pending");
        }

        const char* ok =
            u8"{\"ok\":true,\"reading\":\"かいせいです\",\"cuts\":[],\"segments\":[{\"reading\":\"かいせいです\",\"start\":0,\"end\":6,"
            u8"\"candidates\":[{\"text\":\"改正です\",\"kind\":\"kanji\"},{\"text\":\"快晴です\",\"kind\":\"kanji\"},"
            u8"{\"text\":\"sunnyです\",\"kind\":\"qwenese\"},{\"text\":\"かいせいです\",\"kind\":\"hiragana\"},"
            u8"{\"text\":\"カイセイデス\",\"kind\":\"katakana\"}]}],\"best\":\"改正です\",\"bestSegments\":[\"改正です\"],"
            u8"\"qwenese\":\"correctionです\",\"qweneseSegments\":[\"correctionです\"],\"ms\":1.2}";
        ConvResult cr;
        std::wstring err;
        bool p = ParseConvertResponse(ok, cr, err);
        Check(p && cr.segs.size() == 1 && cr.segs[0].cands.size() == 5 && cr.segs[0].cands[0].text == L"改正です", L"parse convert: segments/candidates", err);
        Check(p && cr.segs[0].cands[2].kind == SegKind::Qwenese && cr.segs[0].cands[3].kind == SegKind::Hiragana &&
                  cr.segs[0].cands[4].kind == SegKind::Katakana && cr.segs[0].cands[1].kind == SegKind::Kanji,
              L"parse convert: kinds");
        Check(p && cr.hasQwenese && cr.qwenese == L"correctionです" && cr.qwSegs.size() == 1 && cr.best == L"改正です" && cr.cuts.empty(),
              L"parse convert: best / qwenese / cuts");

        const char* ok2 =
            u8"{\"ok\":true,\"reading\":\"きょうのてんき\",\"cuts\":[4],\"segments\":[{\"reading\":\"きょうの\",\"candidates\":[{\"text\":\"今日の\",\"kind\":\"kanji\"}],\"partial\":true},"
            u8"{\"reading\":\"てんき\",\"candidates\":[{\"text\":\"天気\",\"kind\":\"kanji\"}]}],\"best\":\"今日の天気\"}";
        p = ParseConvertResponse(ok2, cr, err);
        Check(p && cr.segs.size() == 2 && cr.segs[0].partial && !cr.segs[1].partial && cr.segs[1].start == 4 && cr.segs[1].end == 7 &&
                  cr.cuts == I({4}) && !cr.hasQwenese && cr.bestSegs == V({L"今日の", L"天気"}),
              L"parse convert: two segments, partial flag, no qwenese, offsets");
        // 不整合な qweneseSegments (数が合わない) は無視して qwenese なし扱い
        const char* mism =
            u8"{\"ok\":true,\"segments\":[{\"reading\":\"あ\",\"candidates\":[{\"text\":\"亜\",\"kind\":\"kanji\"}]}],\"best\":\"亜\","
            u8"\"qwenese\":\"x\",\"qweneseSegments\":[\"x\",\"y\"]}";
        Check(ParseConvertResponse(mism, cr, err) && !cr.hasQwenese && cr.qwSegs.empty(), L"parse convert: mismatched qweneseSegments ignored");
        Check(!ParseConvertResponse("{\"ok\":false,\"error\":\"loading\"}", cr, err) && err == L"loading", L"parse convert: loading error surfaced", err);
        Check(!ParseConvertResponse("{\"ok\":true,\"text\":\"\"}", cr, err), L"parse convert: old (v1-only) server answer rejected");
        Check(!ParseConvertResponse("garbage", cr, err) && !ParseConvertResponse("{\"ok\":true,\"segments\":[]}", cr, err) &&
                  !ParseConvertResponse("{\"ok\":true,\"segments\":[{\"reading\":\"あ\",\"candidates\":[]}]}", cr, err),
              L"parse convert: malformed / empty rejected");
        std::vector<SegCand> sc;
        Check(ParseCandidatesResponse(u8"{\"ok\":true,\"index\":0,\"candidates\":[{\"text\":\"a\",\"kind\":\"kanji\"},{\"text\":\"b\",\"kind\":\"qwenese\"}]}", sc, err) &&
                  sc.size() == 2 && sc[1].kind == SegKind::Qwenese,
              L"parse candidates");
        Check(!ParseCandidatesResponse("{\"ok\":false,\"error\":\"bad index\"}", sc, err) && err == L"bad index", L"parse candidates: error");
    }

    wprintf(L"== segment boundary math ==\n");
    {
        typedef std::vector<Span> S;
        Check(SegmentSpans(I{4, 8}, 14) == S({{0, 4}, {4, 8}, {8, 14}}), L"spans from cuts");
        Check(SegmentSpans(I{}, 5) == S({{0, 5}}) && SegmentSpans(I{}, 0).empty(), L"spans: single / empty");
        Check(SegmentSpans(I{9, 0, 4, 4, 20, -1}, 8) == S({{0, 4}, {4, 8}}), L"spans: cuts normalized");
        I out;
        // Shift+→ (伸ばす)
        Check(ResizeSegment(I{4, 8}, 14, 0, +1, out) && out == I({5, 8}), L"extend first segment");
        Check(ResizeSegment(I{4, 8}, 14, 1, +1, out) && out == I({4, 9}), L"extend middle segment");
        Check(!ResizeSegment(I{4, 8}, 14, 2, +1, out), L"cannot extend last segment");
        // 次が 1 文字なら統合
        Check(ResizeSegment(I{4, 5}, 9, 0, +1, out) && out == I({5}), L"extend swallowing a 1-char middle segment merges it");
        Check(ResizeSegment(I{3, 4}, 9, 1, +1, out) && out == I({3, 5}), L"extend middle by one char");
        Check(ResizeSegment(I{3, 8}, 9, 1, +1, out) && out == I({3}), L"extend swallowing a 1-char last segment merges it");
        Check(ResizeSegment(I{3}, 9, 0, +1, out) && out == I({4}), L"extend with two segments");
        // Shift+← (縮める)
        Check(ResizeSegment(I{4, 8}, 14, 0, -1, out) && out == I({3, 8}), L"shrink first segment");
        Check(ResizeSegment(I{4, 8}, 14, 1, -1, out) && out == I({4, 7}), L"shrink middle segment");
        Check(ResizeSegment(I{4, 8}, 14, 2, -1, out) && out == I({4, 8, 13}), L"shrink last segment creates a new one");
        Check(ResizeSegment(I{}, 5, 0, -1, out) && out == I({4}), L"shrink the only segment splits it");
        Check(!ResizeSegment(I{1, 8}, 14, 0, -1, out), L"cannot shrink a 1-char segment");
        Check(!ResizeSegment(I{4}, 5, 1, -1, out), L"cannot shrink a 1-char last segment");
        Check(!ResizeSegment(I{4}, 9, 5, 1, out) && !ResizeSegment(I{4}, 9, -1, 1, out) && !ResizeSegment(I{4}, 9, 0, 0, out), L"bad index / delta");
        Check(TextSpans(V({L"今日の", L"天気", L"sunnyです"})) == S({{0, 3}, {3, 5}, {5, 12}}), L"text spans");
        V list = {L"改正", L"快晴"};
        Check(EnsureCurrent(list, L"快晴") == 1 && list.size() == 2, L"EnsureCurrent: found");
        Check(EnsureCurrent(list, L" sunny") == 0 && list.size() == 3 && list[0] == L" sunny", L"EnsureCurrent: inserted at front");
        Check(EnsureCurrent(list, L"sunny") == 0 && list.size() == 3, L"EnsureCurrent: matches ignoring surrounding spaces");
    }
}

int wmain(int argc, wchar_t** argv) {
    bool noPipe = false, installedPipe = false;
    std::wstring script;
    for (int i = 1; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"--no-pipe") noPipe = true;
        else if (std::wstring(argv[i]) == L"--installed-pipe") installedPipe = true;  // 既定のパイプ (インストール済みサーバー) を使う
        else script = argv[i];
    }
    TestV2Pure();
    wprintf(L"== romaji ==\n");
    Romaji("kyouhaiitenkidesune", L"きょうはいいてんきですね");
    Romaji("kitte", L"きって");
    Romaji("konnnichiha", L"こんにちは");
    Romaji("nn", L"ん");
    Romaji("n'", L"ん");
    Romaji("n", L"ん");
    Romaji("kannna", L"かんな");  // nn は「ん」を消費するので n を 3 つ打つ
    Romaji("kana", L"かな");
    Romaji("kan'i", L"かんい");
    Romaji("shashushosha", L"しゃしゅしょしゃ");
    Romaji("chotto", L"ちょっと");
    Romaji("matchi", L"まっち");
    Romaji("fain", L"ふぁいん");
    Romaji("tsukue", L"つくえ");
    Romaji("xtu", L"っ");
    Romaji("ltsu", L"っ");
    Romaji("xyaxyuxyo", L"ゃゅょ");
    Romaji("kyakyukyo", L"きゃきゅきょ");
    Romaji("ji-ra-", L"じーらー");
    Romaji("a,b.c[d]", L"あ、b。c「d」");
    Romaji("2026nenn", L"2026ねん");
    Romaji("wo", L"を");
    Romaji("ka-do", L"かーど");
    Check(HiraganaToKatakana(L"きょう") == L"キョウ", L"hira->kata");
    Check(KatakanaToHiragana(L"キョウ") == L"きょう", L"kata->hira");
    {   // 逐次入力 + Backspace
        RomajiState st;
        RomajiFeed(st, 'k'); RomajiFeed(st, 'y');
        Check(st.display() == L"ky", L"incremental pending shown");
        RomajiBackspace(st);
        RomajiFeed(st, 'a');
        Check(st.display() == L"かa" || st.display() == L"か", L"backspace then a", st.display());
    }

    wprintf(L"== candidate list ==\n");
    {
        typedef std::vector<std::wstring> V;
        // 変換候補: Qwenese (重複除去) -> 漢字 -> ひらがな -> カタカナ
        V q = {L"A", L"B", L"A", L"", L"C"};
        V l = BuildConversionList(q, L"今日", L"きょう");
        Check(l == V({L"A", L"B", L"C", L"今日", L"きょう", L"キョウ"}), L"conv list order+dedupe", std::to_wstring(l.size()));
        // Qwenese が漢字と同一 -> Qwenese 位置に 1 つだけ残る
        l = BuildConversionList(V{L"今日"}, L"今日", L"きょう");
        Check(l == V({L"今日", L"きょう", L"キョウ"}), L"conv list kanji==qwenese deduped");
        // 読みが漢字と同一 (変換結果なし) / 空の漢字
        l = BuildConversionList(V{}, L"きょう", L"きょう");
        Check(l == V({L"きょう", L"キョウ"}), L"conv list kanji==reading deduped");
        l = BuildConversionList(V{}, L"", L"あ");
        Check(l == V({L"あ", L"ア"}), L"conv list empty kanji skipped");
        // Qwenese は最大 9 件
        V many;
        for (int i = 0; i < 15; ++i) many.push_back(L"v" + std::to_wstring(i));
        l = BuildConversionList(many, L"漢", L"か");
        Check(l.size() == 9 + 3 && l[8] == L"v8" && l[9] == L"漢" && l[10] == L"か" && l[11] == L"カ",
              L"conv list caps qwenese at 9", std::to_wstring(l.size()));
        // 予測: 漢字 -> Qwenese 最大 2 件
        V p = BuildPredictionList(L"今日", V{L"今日", L"X", L"Y", L"Z"});
        Check(p == V({L"今日", L"X", L"Y"}), L"prediction list order/dedupe/cap");
        p = BuildPredictionList(L"", V{L"X"});
        Check(p == V({L"X"}), L"prediction list empty kanji");

        // ライブ変換の予測: Qwenese 変種 (最大 3) -> 漢字 -> ひらがな (カタカナなし)、重複除去
        p = BuildLivePredictionList(V{L"Q1", L"Q2", L"Q1", L"Q3", L"Q4"}, L"今日", L"きょう");
        Check(p == V({L"Q1", L"Q2", L"Q3", L"今日", L"きょう"}), L"live prediction: qwenese, kanji, kana");
        p = BuildLivePredictionList(V{}, L"きょう", L"きょう");
        Check(p == V({L"きょう"}), L"live prediction: no qwenese, kanji==kana");
        p = BuildLivePredictionList(V{L"今日"}, L"今日", L"きょう");
        Check(p == V({L"今日", L"きょう"}), L"live prediction: qwenese==kanji deduped");

        // 変種の収集 (偽の translate / 偽の時計)
        {
            V list = {L"first"};
            int n = 0;
            CollectOptions opt;  // 既定 9 件 / 12 回 / 300ms
            int att = CollectVariants(list, opt, [&](DWORD, std::wstring& o) {
                o = L"v" + std::to_wstring(n++ % 4);  // 4 種類を繰り返す -> 重複は捨てられる
                return true;
            });
            Check(att == 12 && list.size() == 5, L"collect stops at 12 attempts, dedupes",
                  std::to_wstring(att) + L"/" + std::to_wstring(list.size()));
            V list2;
            n = 0;
            att = CollectVariants(list2, opt, [&](DWORD, std::wstring& o) { o = L"u" + std::to_wstring(n++); return true; });
            Check(list2.size() == 9 && att == 9, L"collect stops at target size 9");
            V list3 = {L"k"};
            att = CollectVariants(list3, opt, [&](DWORD, std::wstring&) { return false; });
            Check(att == 1 && list3.size() == 1, L"collect stops on first failure");
            DWORD fake = 0;
            V list4;
            n = 0;
            att = CollectVariants(list4, opt,
                                  [&](DWORD rem, std::wstring& o) {
                                      o = L"t" + std::to_wstring(n++);
                                      fake += 100;  // 1 回 100ms
                                      return rem > 0;
                                  },
                                  [&]() { return fake; });
            Check(att == 3 && list4.size() == 3, L"collect stops at 300ms budget", std::to_wstring(att));
            CollectOptions o2;
            o2.targetSize = 3;
            o2.maxAttempts = 3;
            V list5 = {L"kanji"};
            n = 0;
            att = CollectVariants(list5, o2, [&](DWORD, std::wstring& o) { o = n++ == 0 ? L"kanji" : L"q" + std::to_wstring(n); return true; });
            Check(list5.size() == 3 && att == 3, L"collect skips results equal to existing", std::to_wstring(list5.size()));
        }

        // ページ計算 (9 件 / ページ)
        PageView v = PageOf(0, 12);
        Check(v.first == 0 && v.count == 9 && v.page == 0 && v.pages == 2, L"page of 0/12");
        v = PageOf(9, 12);
        Check(v.first == 9 && v.count == 3 && v.page == 1 && v.pages == 2, L"page of 9/12");
        v = PageOf(8, 9);
        Check(v.pages == 1 && v.count == 9, L"exactly one page");
        v = PageOf(0, 0);
        Check(v.pages == 0 && v.count == 0, L"empty page");
        Check(MoveIndex(11, 12, 1) == 0 && MoveIndex(0, 12, -1) == 11 && MoveIndex(3, 12, 1) == 4, L"MoveIndex wraps");
        Check(MoveIndex(0, 0, 1) == -1, L"MoveIndex empty");
        Check(MovePage(2, 12, 1) == 11, L"MovePage next clamps to last item");
        Check(MovePage(10, 12, -1) == 1, L"MovePage prev keeps row");
        Check(MovePage(2, 12, -1) == 11, L"MovePage prev from first page wraps to last (clamped)");
        Check(MovePage(10, 12, 1) == 1, L"MovePage next from last page wraps");
        Check(MovePage(4, 5, 1) == 4, L"MovePage single page stays");
        Check(RowToIndex(0, 12, 1) == 0 && RowToIndex(0, 12, 9) == 8, L"RowToIndex page 1");
        Check(RowToIndex(10, 12, 1) == 9 && RowToIndex(10, 12, 3) == 11, L"RowToIndex page 2");
        Check(RowToIndex(10, 12, 4) == -1 && RowToIndex(0, 12, 0) == -1 && RowToIndex(0, 12, 10) == -1,
              L"RowToIndex out of range");
        Check(RowToIndex(0, 3, 4) == -1 && RowToIndex(0, 3, 3) == 2, L"RowToIndex short list");
    }

    wprintf(L"== IFELanguage ==\n");
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::wstring kanji;
    {
        IfeConverter ife;
        bool ok = ife.Convert(L"きょうはいいてんきですね", kanji);
        Check(ok, L"IFELanguage conversion succeeded", kanji);
        if (ok) Check(kanji.find(L'今') != std::wstring::npos && kanji.find(L'天') != std::wstring::npos,
                      L"contains kanji 今/天", kanji);
        std::wstring k2;
        bool ok2 = ife.Convert(L"とうきょうのくうきときょうのてんき。", k2);
        Check(ok2, L"IFELanguage 2nd conversion", k2);
        ife.Release();
    }
    if (SUCCEEDED(co)) CoUninitialize();

    if (!noPipe) {
        wprintf(L"== pipe client ==\n");
        if (script.empty()) {
            wchar_t p[MAX_PATH] = {0};
            GetModuleFileNameW(nullptr, p, MAX_PATH);
            std::wstring dir = p;
            dir.resize(dir.find_last_of(L'\\'));
            // dist\x64 -> ..\..\server または インストール先 ..\server
            const wchar_t* rels[] = {L"\\..\\server\\qwenty-server.mjs", L"\\..\\..\\server\\qwenty-server.mjs"};
            for (auto r : rels) {
                std::wstring c = dir + r;
                if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) { script = c; break; }
            }
        }
        if (!script.empty()) {
            wchar_t full[MAX_PATH] = {0};
            if (GetFullPathNameW(script.c_str(), MAX_PATH, full, nullptr)) script = full;
        }
        PipeSetServerScript(script);
        PrintW(L"server script: ", script);
        std::wstring cacheDir;
        if (!installedPipe) {  // インストール済みサーバーに触れないよう、専用の名前のパイプ・キャッシュで試験用サーバーを起動する
            wchar_t tmp[MAX_PATH] = {0};
            GetTempPathW(MAX_PATH, tmp);
            std::wstring id = std::to_wstring(GetCurrentProcessId());
            cacheDir = std::wstring(tmp) + L"qwenty-test-cache-" + id;
            SetEnvironmentVariableW(L"QWENTY_CACHE", cacheDir.c_str());
            SetEnvironmentVariableW(L"QWENTY_ALLOW_QUIT", L"1");
            PipeSetName(L"qwenty-test-" + id);
            PrintW(L"private test pipe: qwenty-test-", id);
        }
        std::wstring out, err;
        DWORD t0 = GetTickCount();
        bool ok = PipeTranslate(L"東京の空気と今日の天気。", 80, 123, out, &err);
        DWORD t1 = GetTickCount();
        Check(ok, L"pipe round-trip (first call, may launch server)", ok ? out : err);
        wchar_t ms[64];
        swprintf(ms, 64, L"  %lu ms\n", t1 - t0);
        wprintf(L"%s", ms);
        if (ok) {
            std::wstring out2;
            DWORD t2 = GetTickCount();
            bool ok2 = PipeTranslate(L"東京の空気と今日の天気。", 200, 7, out2, &err);
            Check(ok2 && !out2.empty(), L"pipe round-trip (strength 200)", ok2 ? out2 : err);
            swprintf(ms, 64, L"  %lu ms\n", GetTickCount() - t2);
            wprintf(L"%s", ms);
            // JSON エスケープ往復
            std::wstring out3;
            bool ok3 = PipeTranslate(L"\"引用\"\\とタブ\t改行\n", 80, 1, out3, &err);
            Check(ok3, L"pipe round-trip with escapes", ok3 ? out3 : err);
            // 即時モード (サーバー起動済みなので成功するはず)
            std::wstring out4;
            DWORD t4 = GetTickCount();
            bool ok4 = PipeTranslateQuick(L"東京の空気と今日の天気。", 200, 9, 1000, false, out4, &err);
            Check(ok4 && !out4.empty(), L"pipe quick mode round-trip", ok4 ? out4 : err);
            swprintf(ms, 64, L"  %lu ms\n", GetTickCount() - t4);
            wprintf(L"%s", ms);
        }

        // ---- プロトコル v2 ----
        wprintf(L"== pipe client v2 (convert) ==\n");
        {
            typedef std::vector<int> I;
            ConvResult r;
            std::wstring e2;
            DWORD tc = GetTickCount();
            bool okc = PipeConvert(L"きょうのてんきはかいせいです", 120, 1, nullptr, 5000, r, &e2);
            DWORD dc = GetTickCount() - tc;
            Check(okc && r.segs.size() >= 2, L"PipeConvert: sentence converts into segments", okc ? L"" : e2);
            if (okc) {
                std::wstring line = L"segments:";
                for (auto& s : r.segs) line += L" [" + s.reading + L"]";
                PrintW(L"  ", line);
                PrintW(L"  best: ", r.best);
                PrintW(L"  qwenese: ", r.qwenese);
                for (size_t i = 0; i < r.segs.size(); ++i) {
                    std::wstring c = r.segs[i].reading + L" =>";
                    for (size_t k = 0; k < r.segs[i].cands.size() && k < 9; ++k)
                        c += L" " + r.segs[i].cands[k].text + (r.segs[i].cands[k].kind == SegKind::Qwenese ? L"*" : L"");
                    PrintW(L"  ", c);
                }
                Check(r.best.find(L"今日の天気は") == 0, L"PipeConvert: best path starts with 今日の天気は", r.best);
                Check(r.hasQwenese && !r.qwenese.empty() && r.qwSegs.size() == r.segs.size(), L"PipeConvert: qwenese + per-segment pieces");
                std::wstring joined;
                for (auto& s : r.qwSegs) joined += s;
                Check(joined == r.qwenese, L"PipeConvert: qweneseSegments concatenate to qwenese");
                Check(r.segs.back().reading == L"かいせいです", L"PipeConvert: last segment reading かいせいです");
                bool has = false;
                for (auto& c : r.segs.back().cands) has = has || c.text == L"快晴です";
                Check(has, L"PipeConvert: 快晴です is among the last segment's candidates");
                swprintf(ms, 64, L"  first convert incl. server start: %lu ms\n", dc);
                wprintf(L"%s", ms);

                // 再変換 (Shift+→ 相当): 最初の文節を 1 文字伸ばす
                I nc;
                bool rs = ResizeSegment(r.cuts, static_cast<int>(r.reading.size()), 0, +1, nc);
                ConvResult r2;
                DWORD tr = GetTickCount();
                bool ok2 = rs && PipeConvert(r.reading, 120, 1, &nc, 2000, r2, &e2);
                DWORD dr = GetTickCount() - tr;
                Check(ok2 && r2.segs.size() == r.segs.size() && r2.segs[0].reading.size() == r.segs[0].reading.size() + 1 &&
                          r2.cuts == nc,
                      L"PipeConvert with boundaries (Shift+Right resize) follows the new cut", ok2 ? L"" : e2);
                swprintf(ms, 64, L"  resize round-trip: %lu ms\n", dr);
                wprintf(L"%s", ms);

                // 文節の完全候補
                std::vector<SegCand> sc;
                bool okp = PipeSegCandidates(r.reading, 120, 1, &r.cuts, static_cast<int>(r.segs.size()) - 1, 2000, sc, &e2);
                // 快晴 には意味の近い Qwenese 候補が無いので (意味の足切り)、Qwenese 候補は先頭の文節 (今日の天気は) で確かめる
                bool hasKaisei = false;
                for (auto& c : sc) hasKaisei = hasKaisei || c.text == L"快晴です";
                std::vector<SegCand> sc0;
                bool okp0 = PipeSegCandidates(r.reading, 120, 1, &r.cuts, 0, 2000, sc0, &e2);
                bool hasQ = false;
                for (auto& c : sc0) hasQ = hasQ || c.kind == SegKind::Qwenese;
                Check(okp && okp0 && hasQ && hasKaisei, L"PipeSegCandidates: full list with Qwenese entries", okp ? L"" : e2);

                // 即時モード (起動済み)
                ConvResult r3;
                DWORD tq = GetTickCount();
                bool ok3 = PipeConvertQuick(L"きょうはいいてんきです", 120, 1, nullptr, 1000, r3, &e2);
                Check(ok3 && r3.best == L"今日はいい天気です", L"PipeConvertQuick: 今日はいい天気です", ok3 ? r3.best : e2);
                swprintf(ms, 64, L"  quick convert: %lu ms\n", GetTickCount() - tq);
                wprintf(L"%s", ms);
            }
            ConvResult kk;
            bool okk = PipeConvert(L"かいせい", 120, 3, nullptr, 2000, kk, &e2);
            bool h1 = false, h2 = false;
            if (okk) for (auto& c : kk.segs[0].cands) { h1 = h1 || c.text == L"快晴"; h2 = h2 || c.text == L"改正"; }
            Check(okk && h1 && h2, L"PipeConvert: かいせい offers 快晴 and 改正");
            ConvResult bad;
            Check(!PipeConvert(L"", 120, 1, nullptr, 500, bad), L"PipeConvert: empty reading rejected client-side");
            if (!installedPipe) {
                std::string resp;
                bool q = PipeSendRaw("{\"op\":\"quit\"}", resp, 1000);
                Check(q && resp.find("\"ok\":true") != std::string::npos, L"test server shut down", q ? L"" : L"no answer");
                Sleep(300);
                if (!cacheDir.empty()) {
                    std::wstring dd = cacheDir + L"\\mozc-dict.bin";
                    DeleteFileW(dd.c_str());
                    RemoveDirectoryW(cacheDir.c_str());
                }
            }
        }
    }

    wprintf(L"\nresult: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}


