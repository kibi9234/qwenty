// IFELanguage (MS-IME) によるかな漢字変換ラッパー
#pragma once
#include <string>

struct IFELanguage;

namespace qwenty {

class IfeConverter {
public:
    IfeConverter() = default;
    ~IfeConverter() { Release(); }
    IfeConverter(const IfeConverter&) = delete;
    IfeConverter& operator=(const IfeConverter&) = delete;

    // 読み(ひらがな)を漢字かな混じり文に変換。失敗時は false (out は変更しない)。
    // 呼び出しスレッドは COM 初期化済みであること。
    bool Convert(const std::wstring& reading, std::wstring& out);
    void Release();

private:
    bool EnsureOpen();
    IFELanguage* ife_ = nullptr;
    bool failed_ = false;       // 一度失敗したら当面あきらめる
    unsigned long failTick_ = 0;
};

}  // namespace qwenty
