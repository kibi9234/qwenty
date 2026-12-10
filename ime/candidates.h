// 候補リストの組み立てとページ計算 (TSF / ウィンドウ非依存。DLL とテスト exe で共有)
#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <vector>

namespace qwenty {

constexpr int kRowsPerPage = 9;         // 1 ページの行数 (数字キー 1-9)
constexpr size_t kMaxQwenese = 9;       // 変換候補に並べる Qwenese 変種の最大数
constexpr int kMaxAttempts = 12;        // 変種収集の最大試行回数
constexpr DWORD kCollectBudgetMs = 300; // 変種収集の合計時間上限
constexpr size_t kMaxPredictVariants = 2;

// 重複 (完全一致) と空文字列を除いて末尾に追加する。追加したら true。
bool AddUnique(std::vector<std::wstring>& list, const std::wstring& s);

// 変換候補ウィンドウの内容:
//   Qwenese 変種 (重複除去、最大 maxQwenese 件) -> 漢字かな混じり (IFELanguage) -> ひらがな -> カタカナ
//   全体を通して重複除去 (先に出たものを残す)。空文字列は入れない。
std::vector<std::wstring> BuildConversionList(const std::vector<std::wstring>& qwenese, const std::wstring& kanji,
                                              const std::wstring& reading, size_t maxQwenese = kMaxQwenese);

// ライブ変換中の予測ウィンドウ: Qwenese 変種 (重複除去、最大 maxQwenese 件) -> 漢字 -> ひらがな。重複除去。
std::vector<std::wstring> BuildLivePredictionList(const std::vector<std::wstring>& qwenese, const std::wstring& kanji,
                                                  const std::wstring& reading, size_t maxQwenese = 3);

// 入力予測ウィンドウの内容: 漢字変換結果 -> Qwenese 変種 (最大 maxVariants 件)。重複除去。
std::vector<std::wstring> BuildPredictionList(const std::wstring& kanji, const std::vector<std::wstring>& qwenese,
                                              size_t maxVariants = kMaxPredictVariants);

// 変種の収集。list (既に入っている要素と重複するものは捨てる) が targetSize 件になるか、
// 試行回数 / 時間が尽きるか、translate が失敗するまで繰り返す。使った試行回数を返す。
// translate(残り時間ms, 結果) は失敗したら false (サーバー不通など。その時点で打ち切る)。
typedef std::function<bool(DWORD remainingMs, std::wstring& out)> TranslateFn;
struct CollectOptions {
    size_t targetSize = kMaxQwenese;
    int maxAttempts = kMaxAttempts;
    DWORD budgetMs = kCollectBudgetMs;
};
int CollectVariants(std::vector<std::wstring>& list, const CollectOptions& opt, const TranslateFn& translate,
                    const std::function<DWORD()>& nowFn = std::function<DWORD()>());

// ---- 文節の境界計算 (cuts = 読みの内側の区切り位置, 昇順) ----
struct Span {
    int start = 0;
    int end = 0;
    bool operator==(const Span& o) const { return start == o.start && end == o.end; }
};
// 範囲外・重複を除いて昇順にそろえる。
std::vector<int> NormalizeCuts(const std::vector<int>& cuts, int total);
// cuts と読みの長さ total から各文節の [start,end) を求める。total <= 0 なら空。
std::vector<Span> SegmentSpans(const std::vector<int>& cuts, int total);
// 文節 index の終端を delta (+1 = 伸ばす / -1 = 縮める) だけ動かした cuts を out に返す。
// 伸ばす: 次の文節から 1 文字もらう (次が 1 文字ならその文節は消える)。最後の文節は伸ばせない。
// 縮める: 1 文字を次の文節へ渡す (最後の文節なら新しい文節ができる)。1 文字の文節は縮められない。
// 動かせなければ false。
bool ResizeSegment(const std::vector<int>& cuts, int total, int index, int delta, std::vector<int>& out);
// 文節ごとの表示文字列を連結したとき、各文節が占める範囲
std::vector<Span> TextSpans(const std::vector<std::wstring>& texts);

// list 内の current (前後の空白を無視) の位置を返す。無ければ先頭に挿入して 0 を返す。current が空なら 0。
int EnsureCurrent(std::vector<std::wstring>& list, const std::wstring& current);

// ---- ページ計算 ----
struct PageView {
    int first = 0;   // ページ先頭の要素番号
    int count = 0;   // ページ内の要素数
    int page = 0;    // 0 始まりのページ番号
    int pages = 0;   // 総ページ数
};
PageView PageOf(int index, int total, int perPage = kRowsPerPage);
// index を delta だけ動かす (端で循環)。total <= 0 なら -1。
int MoveIndex(int index, int total, int delta);
// ページ送り (dir = +1 / -1、循環)。ページ内の位置を保ち、最終ページで足りなければ末尾に丸める。
int MovePage(int index, int total, int dir, int perPage = kRowsPerPage);
// 現在 index のページ内の row (1 始まり) -> 要素番号。範囲外なら -1。
int RowToIndex(int index, int total, int row, int perPage = kRowsPerPage);

}  // namespace qwenty
