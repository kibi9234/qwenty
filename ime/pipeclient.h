// Qwenty エンジンサーバー (名前付きパイプ) クライアント
#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <cstdint>

namespace qwenty {

// サーバースクリプト (qwenty-server.mjs) の絶対パス。DLL 側は DllMain 後に設定する。
void PipeSetServerScript(const std::wstring& path);

// パイプ名の変更 (テスト用。既定は \\.\pipe\qwenty-engine)。短い名前でも完全パスでもよい。
void PipeSetName(const std::wstring& nameOrPath);

// ---- プロトコル v1 ----
// text を Qwenese 変換する。成功時 true。サーバーが無ければ一度だけ起動を試みる。
// 失敗しても例外は投げない。短時間の失敗キャッシュあり (連続して待たされないように)。
bool PipeTranslate(const std::wstring& text, int strength, uint32_t seed, std::wstring& out,
                   std::wstring* error = nullptr);

// 即時モード: サーバーを起動せず、接続+応答合計 timeoutMs で打ち切る (入力予測・候補収集用)。
// useBackoff=true なら失敗後 2 秒は試行しない (通常変換のバックオフには影響しない)。
bool PipeTranslateQuick(const std::wstring& text, int strength, uint32_t seed, DWORD timeoutMs, bool useBackoff,
                        std::wstring& out, std::wstring* error = nullptr);

// ---- プロトコル v2 (かな漢字変換) ----
enum class SegKind { Kanji, Qwenese, Hiragana, Katakana };
struct SegCand {
    std::wstring text;
    SegKind kind = SegKind::Kanji;
};
struct ConvSegment {
    std::wstring reading;
    int start = 0, end = 0;          // 読み全体の中での位置 (UTF-16 単位)
    std::vector<SegCand> cands;      // 先頭が最良。サーバーが時間切れの場合 qwenese を含まない (partial)
    bool partial = false;
};
struct ConvResult {
    std::wstring reading;
    std::vector<ConvSegment> segs;
    std::vector<std::wstring> bestSegs;  // 文節ごとの最良 (漢字) 候補
    std::vector<std::wstring> qwSegs;    // 文節ごとのライブ Qwenese 表示 (hasQwenese のときのみ)
    std::wstring best;                   // bestSegs の連結
    std::wstring qwenese;                // qwSegs の連結
    bool hasQwenese = false;
    bool zenzPending = false;            // Zenzai の結果が間に合わず Mozc の結果を返した (サーバー側で計算は継続中)
    std::vector<int> cuts;               // 文節の境界 (内側のみ)
};

// 要求 JSON の組み立て (op = "convert" / "candidates")。cuts は null なら自動区切り。index < 0 は省略。
std::string BuildConvertRequestJson(const char* op, const std::wstring& reading, int strength, uint32_t seed,
                                    const std::vector<int>* cuts, int index = -1, bool qcand = true,
                                    int zenzWaitMs = -1);
// 左文脈 (カーソル直前の最大 20 文字)。以降の convert / candidates 要求に "context" として付く (空で解除)。Zenzai が使う。
void PipeSetContext(const std::wstring& ctx);
// 応答の解析 (ok:false / 壊れた応答は false と error)。
bool ParseConvertResponse(const std::string& line, ConvResult& out, std::wstring& error);
bool ParseCandidatesResponse(const std::string& line, std::vector<SegCand>& out, std::wstring& error);

// 通常モード: サーバーが無ければ起動を試み、辞書の読み込み ("loading") 中は timeoutMs まで待つ。
bool PipeConvert(const std::wstring& reading, int strength, uint32_t seed, const std::vector<int>* cuts, DWORD timeoutMs,
                 ConvResult& out, std::wstring* error = nullptr);
// 即時モード: 起動も待機もしない。失敗時は短時間 (2 秒 / loading は 0.4 秒) 試行しない。
bool PipeConvertQuick(const std::wstring& reading, int strength, uint32_t seed, const std::vector<int>* cuts,
                      DWORD timeoutMs, ConvResult& out, std::wstring* error = nullptr, bool qcand = false,
                      int zenzWaitMs = -1);
// 1 文節の完全な候補リスト (Qwenese 含む)
bool PipeSegCandidates(const std::wstring& reading, int strength, uint32_t seed, const std::vector<int>* cuts, int index,
                       DWORD timeoutMs, std::vector<SegCand>& out, std::wstring* error = nullptr);
// 生の JSON 1 行を送って応答 1 行を受け取る (テスト用)
bool PipeSendRaw(const std::string& json, std::string& responseLine, DWORD timeoutMs, std::wstring* error = nullptr);

// HKCU\Software\Qwenty の Prediction (DWORD, 既定 1 = 有効)
bool ReadPredictionEnabled();
// HKCU\Software\Qwenty の LiveConversion (DWORD, 既定 1 = 有効)
bool ReadLiveConversion();
// サーバーが居なければ (一度だけ) 非同期に起動する。待たない。
void PipeWarmup();

// HKCU\Software\Qwenty の Strength (DWORD, 既定 120, 0-200 にクランプ)
int ReadStrength();

// 乱数 seed
uint32_t RandomSeed();

// JSON ヘルパ (テスト用に公開)
std::string BuildRequestJson(const std::wstring& text, int strength, uint32_t seed);
bool ParseResponseJson(const std::string& line, std::wstring& text, std::wstring& error);

}  // namespace qwenty
