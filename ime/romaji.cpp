// ローマ字 -> ひらがな 変換テーブルとロジック
#include "romaji.h"
#include <cstring>

namespace qwenty {
namespace {

struct Entry {
    const char* key;
    const wchar_t* val;
};

// 5 母音 (a i u e o) 行、3 拗音 (a u o) 行を展開するマクロ
#define R5(p, a, i, u, e, o) \
    {p "a", a}, {p "i", i}, {p "u", u}, {p "e", e}, {p "o", o}
#define R3(p, a, u, o) {p "a", a}, {p "u", u}, {p "o", o}
#define RY(p, a, i, u, e, o) R5(p "y", a, i, u, e, o)  // kya kyi kyu kye kyo

// 注意: 同じキーが複数ある場合は先に書いた方が優先
const Entry kTable[] = {
    // 母音
    R5("", L"あ", L"い", L"う", L"え", L"お"),
    // か行 ... わ行
    R5("k", L"か", L"き", L"く", L"け", L"こ"),
    R5("s", L"さ", L"し", L"す", L"せ", L"そ"),
    R5("t", L"た", L"ち", L"つ", L"て", L"と"),
    R5("n", L"な", L"に", L"ぬ", L"ね", L"の"),
    R5("h", L"は", L"ひ", L"ふ", L"へ", L"ほ"),
    R5("m", L"ま", L"み", L"む", L"め", L"も"),
    R5("r", L"ら", L"り", L"る", L"れ", L"ろ"),
    R5("g", L"が", L"ぎ", L"ぐ", L"げ", L"ご"),
    R5("z", L"ざ", L"じ", L"ず", L"ぜ", L"ぞ"),
    R5("d", L"だ", L"ぢ", L"づ", L"で", L"ど"),
    R5("b", L"ば", L"び", L"ぶ", L"べ", L"ぼ"),
    R5("p", L"ぱ", L"ぴ", L"ぷ", L"ぺ", L"ぽ"),
    {"ya", L"や"}, {"yu", L"ゆ"}, {"yo", L"よ"}, {"ye", L"いぇ"}, {"yi", L"い"},
    {"wa", L"わ"}, {"wi", L"うぃ"}, {"wu", L"う"}, {"we", L"うぇ"}, {"wo", L"を"},
    {"wyi", L"ゐ"}, {"wye", L"ゑ"},
    // 濁音・半濁音の別表記
    R5("v", L"ゔぁ", L"ゔぃ", L"ゔ", L"ゔぇ", L"ゔぉ"),
    // sh / ch / ts / j / f / th / dh ...
    R5("sh", L"しゃ", L"し", L"しゅ", L"しぇ", L"しょ"),
    {"sha", L"しゃ"},
    R5("ch", L"ちゃ", L"ち", L"ちゅ", L"ちぇ", L"ちょ"),
    R5("ts", L"つぁ", L"つぃ", L"つ", L"つぇ", L"つぉ"),
    R5("j", L"じゃ", L"じ", L"じゅ", L"じぇ", L"じょ"),
    R5("f", L"ふぁ", L"ふぃ", L"ふ", L"ふぇ", L"ふぉ"),
    R5("q", L"くぁ", L"くぃ", L"く", L"くぇ", L"くぉ"),
    R5("th", L"てゃ", L"てぃ", L"てゅ", L"てぇ", L"てょ"),
    R5("dh", L"でゃ", L"でぃ", L"でゅ", L"でぇ", L"でょ"),
    R5("wh", L"うぁ", L"うぃ", L"う", L"うぇ", L"うぉ"),
    R5("kw", L"くぁ", L"くぃ", L"くぅ", L"くぇ", L"くぉ"),
    R5("gw", L"ぐぁ", L"ぐぃ", L"ぐぅ", L"ぐぇ", L"ぐぉ"),
    R5("sw", L"すぁ", L"すぃ", L"すぅ", L"すぇ", L"すぉ"),
    R5("tw", L"とぁ", L"とぃ", L"とぅ", L"とぇ", L"とぉ"),
    R5("dw", L"どぁ", L"どぃ", L"どぅ", L"どぇ", L"どぉ"),
    R5("fw", L"ふぁ", L"ふぃ", L"ふぅ", L"ふぇ", L"ふぉ"),
    {"si", L"し"}, {"ti", L"ち"}, {"tu", L"つ"}, {"hu", L"ふ"}, {"zi", L"じ"},
    {"ci", L"し"}, {"ce", L"せ"}, {"ca", L"か"}, {"cu", L"く"}, {"co", L"こ"},
    // 拗音
    RY("k", L"きゃ", L"きぃ", L"きゅ", L"きぇ", L"きょ"),
    RY("g", L"ぎゃ", L"ぎぃ", L"ぎゅ", L"ぎぇ", L"ぎょ"),
    RY("s", L"しゃ", L"しぃ", L"しゅ", L"しぇ", L"しょ"),
    RY("z", L"じゃ", L"じぃ", L"じゅ", L"じぇ", L"じょ"),
    RY("j", L"じゃ", L"じぃ", L"じゅ", L"じぇ", L"じょ"),
    RY("t", L"ちゃ", L"ちぃ", L"ちゅ", L"ちぇ", L"ちょ"),
    RY("c", L"ちゃ", L"ちぃ", L"ちゅ", L"ちぇ", L"ちょ"),
    RY("d", L"ぢゃ", L"ぢぃ", L"ぢゅ", L"ぢぇ", L"ぢょ"),
    RY("n", L"にゃ", L"にぃ", L"にゅ", L"にぇ", L"にょ"),
    RY("h", L"ひゃ", L"ひぃ", L"ひゅ", L"ひぇ", L"ひょ"),
    RY("b", L"びゃ", L"びぃ", L"びゅ", L"びぇ", L"びょ"),
    RY("p", L"ぴゃ", L"ぴぃ", L"ぴゅ", L"ぴぇ", L"ぴょ"),
    RY("m", L"みゃ", L"みぃ", L"みゅ", L"みぇ", L"みょ"),
    RY("r", L"りゃ", L"りぃ", L"りゅ", L"りぇ", L"りょ"),
    RY("f", L"ふゃ", L"ふぃ", L"ふゅ", L"ふぇ", L"ふょ"),
    RY("v", L"ゔゃ", L"ゔぃ", L"ゔゅ", L"ゔぇ", L"ゔょ"),
    RY("q", L"くゃ", L"くぃ", L"くゅ", L"くぇ", L"くょ"),
    // 小書き文字 (x / l)
    R5("x", L"ぁ", L"ぃ", L"ぅ", L"ぇ", L"ぉ"),
    R5("l", L"ぁ", L"ぃ", L"ぅ", L"ぇ", L"ぉ"),
    R3("xy", L"ゃ", L"ゅ", L"ょ"),
    R3("ly", L"ゃ", L"ゅ", L"ょ"),
    {"xtu", L"っ"}, {"ltu", L"っ"}, {"xtsu", L"っ"}, {"ltsu", L"っ"},
    {"xwa", L"ゎ"}, {"lwa", L"ゎ"}, {"xka", L"ヵ"}, {"xke", L"ヶ"}, {"lka", L"ヵ"}, {"lke", L"ヶ"},
    // ん
    {"nn", L"ん"}, {"n'", L"ん"}, {"xn", L"ん"},
};
#undef R5
#undef R3
#undef RY

const size_t kTableSize = sizeof(kTable) / sizeof(kTable[0]);

const wchar_t* Lookup(const std::string& p) {
    for (size_t i = 0; i < kTableSize; ++i)
        if (p == kTable[i].key) return kTable[i].val;
    return nullptr;
}

// p を真の前置部分に持つキーがあるか
bool HasLonger(const std::string& p) {
    const size_t n = p.size();
    for (size_t i = 0; i < kTableSize; ++i) {
        const char* k = kTable[i].key;
        if (std::strlen(k) > n && std::strncmp(k, p.c_str(), n) == 0) return true;
    }
    return false;
}

bool IsConsonant(char c) {
    return c >= 'a' && c <= 'z' && c != 'a' && c != 'i' && c != 'u' && c != 'e' && c != 'o' && c != 'n';
}

void Resolve(RomajiState& st) {
    std::string& p = st.pending;
    for (int guard = 0; guard < 16 && !p.empty(); ++guard) {
        const wchar_t* exact = Lookup(p);
        const bool longer = HasLonger(p);
        if (exact && !longer) {
            st.kana += exact;
            p.clear();
            return;
        }
        if (longer) return;  // まだ続きがありうる
        // 行き止まり
        if (p.size() >= 2 && p[0] == 'n') {
            st.kana += L'ん';
            p.erase(0, 1);
        } else if (p.size() >= 2 && IsConsonant(p[0]) && (p[1] == p[0] || (p[0] == 't' && p[1] == 'c'))) {
            st.kana += L'っ';
            p.erase(0, 1);
        } else {
            st.kana += static_cast<wchar_t>(static_cast<unsigned char>(p[0]));
            p.erase(0, 1);
        }
    }
}

}  // namespace

std::wstring RomajiState::display() const {
    std::wstring s = kana;
    for (char c : pending) s += static_cast<wchar_t>(static_cast<unsigned char>(c));
    return s;
}

void RomajiFeed(RomajiState& st, char c) {
    st.pending.push_back(c);
    Resolve(st);
}

void RomajiFlush(RomajiState& st) {
    if (st.pending == "n") {
        st.kana += L'ん';
    } else {
        for (char c : st.pending) st.kana += static_cast<wchar_t>(static_cast<unsigned char>(c));
    }
    st.pending.clear();
}

void RomajiAppendLiteral(RomajiState& st, wchar_t ch) {
    RomajiFlush(st);
    st.kana += ch;
}

bool RomajiBackspace(RomajiState& st) {
    if (!st.pending.empty()) {
        st.pending.pop_back();
        return true;
    }
    if (!st.kana.empty()) {
        st.kana.pop_back();
        return true;
    }
    return false;
}

wchar_t RomajiPunctuation(wchar_t a) {
    switch (a) {
        case L'-': return L'ー';
        case L',': return L'、';
        case L'.': return L'。';
        case L'[': return L'「';
        case L']': return L'」';
        case L'/': return L'・';
        case L'?': return L'？';
        case L'!': return L'！';
        case L'~': return L'〜';
        default: return 0;
    }
}

std::wstring RomajiConvertAll(const std::string& romaji) {
    RomajiState st;
    for (char c : romaji) {
        if (c >= 'a' && c <= 'z') {
            RomajiFeed(st, c);
        } else if (c == '\'' && st.pending == "n") {
            RomajiFeed(st, c);
        } else {
            wchar_t w = static_cast<wchar_t>(static_cast<unsigned char>(c));
            wchar_t p = RomajiPunctuation(w);
            RomajiAppendLiteral(st, p ? p : w);
        }
    }
    RomajiFlush(st);
    return st.kana;
}

std::wstring HiraganaToKatakana(const std::wstring& s) {
    std::wstring r = s;
    for (auto& ch : r)
        if ((ch >= 0x3041 && ch <= 0x3096) || ch == 0x309D || ch == 0x309E) ch += 0x60;
    return r;
}

std::wstring KatakanaToHiragana(const std::wstring& s) {
    std::wstring r = s;
    for (auto& ch : r)
        if ((ch >= 0x30A1 && ch <= 0x30F6) || ch == 0x30FD || ch == 0x30FE) ch -= 0x60;
    return r;
}

}  // namespace qwenty
