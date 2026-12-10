#include "candidates.h"
#include "romaji.h"
#include <algorithm>

namespace qwenty {

bool AddUnique(std::vector<std::wstring>& list, const std::wstring& s) {
    if (s.empty()) return false;
    if (std::find(list.begin(), list.end(), s) != list.end()) return false;
    list.push_back(s);
    return true;
}

std::vector<std::wstring> BuildConversionList(const std::vector<std::wstring>& qwenese, const std::wstring& kanji,
                                              const std::wstring& reading, size_t maxQwenese) {
    std::vector<std::wstring> out;
    size_t n = 0;
    for (const std::wstring& q : qwenese) {
        if (n >= maxQwenese) break;
        if (AddUnique(out, q)) ++n;
    }
    AddUnique(out, kanji);
    AddUnique(out, KatakanaToHiragana(reading));
    AddUnique(out, HiraganaToKatakana(reading));
    return out;
}

std::vector<std::wstring> BuildLivePredictionList(const std::vector<std::wstring>& qwenese, const std::wstring& kanji,
                                                  const std::wstring& reading, size_t maxQwenese) {
    std::vector<std::wstring> out;
    size_t n = 0;
    for (const std::wstring& q : qwenese) {
        if (n >= maxQwenese) break;
        if (AddUnique(out, q)) ++n;
    }
    AddUnique(out, kanji);
    AddUnique(out, KatakanaToHiragana(reading));
    return out;
}

std::vector<std::wstring> BuildPredictionList(const std::wstring& kanji, const std::vector<std::wstring>& qwenese,
                                              size_t maxVariants) {
    std::vector<std::wstring> out;
    AddUnique(out, kanji);
    size_t n = 0;
    for (const std::wstring& q : qwenese) {
        if (n >= maxVariants) break;
        if (AddUnique(out, q)) ++n;
    }
    return out;
}

int CollectVariants(std::vector<std::wstring>& list, const CollectOptions& opt, const TranslateFn& translate,
                    const std::function<DWORD()>& nowFn) {
    auto now = [&]() -> DWORD { return nowFn ? nowFn() : GetTickCount(); };
    const DWORD start = now();
    int attempts = 0;
    while (attempts < opt.maxAttempts && list.size() < opt.targetSize) {
        DWORD elapsed = now() - start;
        if (elapsed >= opt.budgetMs) break;
        ++attempts;
        std::wstring s;
        bool ok = false;
        try {
            ok = translate(opt.budgetMs - elapsed, s);
        } catch (...) {
            ok = false;
        }
        if (!ok) break;
        AddUnique(list, s);
    }
    return attempts;
}

std::vector<int> NormalizeCuts(const std::vector<int>& cuts, int total) {
    std::vector<int> out;
    for (int c : cuts)
        if (c > 0 && c < total) out.push_back(c);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::vector<Span> SegmentSpans(const std::vector<int>& cuts, int total) {
    std::vector<Span> spans;
    if (total <= 0) return spans;
    int start = 0;
    for (int c : NormalizeCuts(cuts, total)) {
        spans.push_back({start, c});
        start = c;
    }
    spans.push_back({start, total});
    return spans;
}

bool ResizeSegment(const std::vector<int>& cuts, int total, int index, int delta, std::vector<int>& out) {
    std::vector<Span> sp = SegmentSpans(cuts, total);
    if (index < 0 || index >= static_cast<int>(sp.size()) || delta == 0) return false;
    std::vector<int> c = NormalizeCuts(cuts, total);
    const bool last = index == static_cast<int>(sp.size()) - 1;
    if (delta > 0) {
        if (last) return false;
        // 次の文節から delta 文字もらう (使い切ったら統合)
        int newEnd = sp[index].end + delta;
        if (newEnd >= sp[index + 1].end) c.erase(c.begin() + index);  // 次の文節が無くなる
        else c[index] = newEnd;
        out = c;
        return true;
    }
    int len = sp[index].end - sp[index].start;
    int shrink = -delta;
    if (len <= shrink) return false;
    int newEnd = sp[index].end - shrink;
    if (last) c.push_back(newEnd);
    else c[index] = newEnd;
    out = c;
    return true;
}

std::vector<Span> TextSpans(const std::vector<std::wstring>& texts) {
    std::vector<Span> out;
    int pos = 0;
    for (const std::wstring& t : texts) {
        out.push_back({pos, pos + static_cast<int>(t.size())});
        pos += static_cast<int>(t.size());
    }
    return out;
}

static std::wstring TrimSpaces(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && s[a] == L' ') ++a;
    while (b > a && s[b - 1] == L' ') --b;
    return s.substr(a, b - a);
}

int EnsureCurrent(std::vector<std::wstring>& list, const std::wstring& current) {
    if (current.empty()) return 0;
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i] == current) return static_cast<int>(i);
    const std::wstring t = TrimSpaces(current);
    for (size_t i = 0; i < list.size(); ++i)
        if (TrimSpaces(list[i]) == t) return static_cast<int>(i);
    list.insert(list.begin(), current);
    return 0;
}

PageView PageOf(int index, int total, int perPage) {
    PageView v;
    if (total <= 0 || perPage <= 0) return v;
    if (index < 0) index = 0;
    if (index >= total) index = total - 1;
    v.pages = (total + perPage - 1) / perPage;
    v.page = index / perPage;
    v.first = v.page * perPage;
    v.count = std::min(perPage, total - v.first);
    return v;
}

int MoveIndex(int index, int total, int delta) {
    if (total <= 0) return -1;
    long long i = static_cast<long long>(index) + delta;
    long long m = ((i % total) + total) % total;
    return static_cast<int>(m);
}

int MovePage(int index, int total, int dir, int perPage) {
    if (total <= 0 || perPage <= 0) return -1;
    PageView v = PageOf(index, total, perPage);
    int row = (index < 0 ? 0 : std::min(index, total - 1)) - v.first;
    int np = MoveIndex(v.page, v.pages, dir < 0 ? -1 : 1);
    int ni = np * perPage + row;
    if (ni >= total) ni = total - 1;
    return ni;
}

int RowToIndex(int index, int total, int row, int perPage) {
    if (total <= 0 || perPage <= 0 || row < 1 || row > perPage) return -1;
    PageView v = PageOf(index, total, perPage);
    if (row > v.count) return -1;
    return v.first + row - 1;
}

}  // namespace qwenty
