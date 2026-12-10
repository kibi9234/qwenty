// 候補ウィンドウ (Win32 ポップアップ。Direct2D + DirectWrite で描画し、失敗時は GDI にフォールバック)
// TSF には依存しない。生成したスレッド (TIP の UI スレッド) からのみ操作すること。
#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <vector>
#include "candidates.h"

struct ID2D1Factory;
struct ID2D1HwndRenderTarget;
struct ID2D1SolidColorBrush;
struct IDWriteFactory;
struct IDWriteTextFormat;

namespace qwenty {

class CandidateWindow {
public:
    CandidateWindow();
    ~CandidateWindow();
    CandidateWindow(const CandidateWindow&) = delete;
    CandidateWindow& operator=(const CandidateWindow&) = delete;

    // DLL の HINSTANCE (ウィンドウクラス登録用)。DllMain で一度設定する。
    static void SetModule(HINSTANCE h);

    // 行クリック時 (全体での要素番号)。UI スレッドの WndProc から呼ばれる。
    void SetClickHandler(std::function<void(int)> fn) { onClick_ = std::move(fn); }

    // 内容を更新して anchor (画面座標、合成文字列の矩形) の直下に表示する。
    // selected < 0 は選択なし。header が空ならヘッダ行なし。
    bool Show(const std::vector<std::wstring>& items, int selected, const std::wstring& header, const RECT& anchor,
              int perPage = kRowsPerPage);
    void Hide();
    void Resume();   // 直前の内容で再表示 (アプリが bShow=TRUE に戻したとき)
    void Destroy();  // ウィンドウ・D2D/DWrite/GDI リソースをすべて解放
    bool IsVisible() const { return visible_; }

private:
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT OnMessage(HWND, UINT, WPARAM, LPARAM);
    bool EnsureWindow();
    void LoadTheme();
    void LoadFont();
    bool EnsureD2D();
    bool EnsureFormats();
    void ReleaseTarget();
    void ReleaseD2D();
    void ReleaseGdi();
    float MeasureText(const std::wstring& s, bool smallFont);
    void Layout();
    void Place();
    void Paint();
    bool PaintD2D();
    void PaintGdi(HDC hdc);
    int Sc(int v) const { return static_cast<int>(v * scale_ + 0.5f); }

    HWND hwnd_ = nullptr;
    bool visible_ = false;
    bool dwmRound_ = false;
    std::function<void(int)> onClick_;

    // 内容
    std::vector<std::wstring> items_;
    int sel_ = -1;
    std::wstring header_;
    int perPage_ = kRowsPerPage;
    RECT anchor_ = {};

    // DPI / フォント / テーマ
    int dpi_ = 96;
    float scale_ = 1.0f;
    std::wstring face_;
    bool themeValid_ = false;
    bool dark_ = false;
    COLORREF cBg_ = 0, cText_ = 0, cMuted_ = 0, cBorder_ = 0, cHi_ = 0, cAccent_ = 0;

    // レイアウト (px)
    int w_ = 0, h_ = 0, pad_ = 0, headerH_ = 0, rowH_ = 0, footerH_ = 0, numX_ = 0, numW_ = 0, textX_ = 0, rows_ = 0;
    PageView pv_;

    // Direct2D / DirectWrite (動的ロード)
    HMODULE hD2d_ = nullptr, hDw_ = nullptr;
    bool d2dFailed_ = false;
    ID2D1Factory* d2d_ = nullptr;
    IDWriteFactory* dw_ = nullptr;
    ID2D1HwndRenderTarget* rt_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;
    IDWriteTextFormat* fMain_ = nullptr;
    IDWriteTextFormat* fSmall_ = nullptr;
    IDWriteTextFormat* fSmallR_ = nullptr;
    int fmtDpi_ = 0;
    std::wstring fmtFace_;

    // GDI フォールバック
    HFONT gdiMain_ = nullptr, gdiSmall_ = nullptr;
    int gdiDpi_ = 0;
    std::wstring gdiFace_;
};

}  // namespace qwenty

