// ローマ字 -> ひらがな 変換 (DLL とテスト exe で共有)
#pragma once
#include <string>

namespace qwenty {

// 入力途中のローマ字状態。kana は確定済みの読み、pending は未確定のローマ字。
struct RomajiState {
    std::wstring kana;
    std::string pending;

    bool empty() const { return kana.empty() && pending.empty(); }
    // 表示用文字列 (kana + pending)
    std::wstring display() const;
    void clear() { kana.clear(); pending.clear(); }
};

// 小文字の英字または (pending=="n" のときの) アポストロフィを 1 文字投入する。
void RomajiFeed(RomajiState& st, char c);
// 記号・数字・大文字などをそのまま (または全角化して) 読みに追加する。pending は先に確定する。
void RomajiAppendLiteral(RomajiState& st, wchar_t ch);
// pending を確定する (末尾の n は「ん」)。
void RomajiFlush(RomajiState& st);
// Backspace。何か削除したら true。
bool RomajiBackspace(RomajiState& st);
// 記号キーの変換 (- , . [ ] / ? ! ~)。対象外なら 0 を返す。
wchar_t RomajiPunctuation(wchar_t ascii);

// 文字列全体を一括変換 (テスト用)。末尾の n は「ん」。
std::wstring RomajiConvertAll(const std::string& romaji);

// かな変換
std::wstring HiraganaToKatakana(const std::wstring& s);
std::wstring KatakanaToHiragana(const std::wstring& s);

}  // namespace qwenty
