// 候補ウィンドウ: Win11 標準 IME 風 (システムのライト/ダークに追従、角丸、アクセント色の選択行)
#include "candwin.h"
#include <d2d1.h>
#include <dwrite.h>
#include <algorithm>
#include <cwchar>

#ifndef D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
#define D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT static_cast<D2D1_DRAW_TEXT_OPTIONS>(0x4)
#endif

namespace qwenty {
namespace {

HINSTANCE g_mod = nullptr;
volatile LONG g_classRefs = 0;
const wchar_t kClassName[] = L"QwentyCandidateWindow";

template <class T>
void SafeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

bool ReadDword(const wchar_t* sub, const wchar_t* name, DWORD& v) {
    DWORD size = sizeof(v), type = 0;
    return RegGetValueW(HKEY_CURRENT_USER, sub, name, RRF_RT_REG_DWORD, &type, &v, &size) == ERROR_SUCCESS;
}

COLORREF Mix(COLORREF a, COLORREF b, int pctB) {
    auto m = [&](int x, int y) { return static_cast<BYTE>((x * (100 - pctB) + y * pctB) / 100); };
    return RGB(m(GetRValue(a), GetRValue(b)), m(GetGValue(a), GetGValue(b)), m(GetBValue(a), GetBValue(b)));
}

D2D1_COLOR_F ToF(COLORREF c) {
    return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, 1.0f);
}

int DpiOfWindow(HWND h) {
    typedef UINT(WINAPI * Fn)(HWND);
    static Fn fn = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    if (fn && h) {
        UINT d = fn(h);
        if (d) return static_cast<int>(d);
    }
    HDC dc = GetDC(nullptr);
    int d = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(nullptr, dc);
    return d > 0 ? d : 96;
}

std::wstring Num(int n) { return std::to_wstring(n); }

}  // namespace

void CandidateWindow::SetModule(HINSTANCE h) { g_mod = h; }

CandidateWindow::CandidateWindow() {}
CandidateWindow::~CandidateWindow() { Destroy(); }

// ---------------------------------------------------------------------------
// ウィンドウ
// ---------------------------------------------------------------------------
bool CandidateWindow::EnsureWindow() {
    if (hwnd_ && IsWindow(hwnd_)) return true;
    hwnd_ = nullptr;
    if (InterlockedIncrement(&g_classRefs) == 1 || true) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DROPSHADOW;
        wc.lpfnWndProc = &CandidateWindow::WndProc;
        wc.hInstance = g_mod;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            InterlockedDecrement(&g_classRefs);
            return false;
        }
    }
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kClassName, L"Qwenty Candidates",
                            WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, g_mod, this);
    if (!hwnd_) {
        if (InterlockedDecrement(&g_classRefs) == 0) UnregisterClassW(kClassName, g_mod);
        return false;
    }
    // Windows 11: 角丸 (DWMWA_WINDOW_CORNER_PREFERENCE = 33, DWMWCP_ROUND = 2)。無ければ Place() で領域クリップ
    dwmRound_ = false;
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm) {
        typedef HRESULT(WINAPI * Fn)(HWND, DWORD, LPCVOID, DWORD);
        Fn fn = reinterpret_cast<Fn>(GetProcAddress(dwm, "DwmSetWindowAttribute"));
        if (fn) {
            DWORD pref = 2;
            dwmRound_ = SUCCEEDED(fn(hwnd_, 33, &pref, sizeof(pref)));
        }
        FreeLibrary(dwm);
    }
    return true;
}

void CandidateWindow::Destroy() {
    visible_ = false;
    ReleaseD2D();
    ReleaseGdi();
    if (hwnd_) {
        HWND h = hwnd_;
        hwnd_ = nullptr;
        if (IsWindow(h) && GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) {
            DestroyWindow(h);
            if (InterlockedDecrement(&g_classRefs) == 0) UnregisterClassW(kClassName, g_mod);
        }
    }
}

void CandidateWindow::Hide() {
    visible_ = false;
    if (hwnd_ && IsWindow(hwnd_)) ShowWindow(hwnd_, SW_HIDE);
}

void CandidateWindow::Resume() {
    if (items_.empty()) return;
    Show(items_, sel_, header_, anchor_, perPage_);
}

bool CandidateWindow::Show(const std::vector<std::wstring>& items, int selected, const std::wstring& header,
                           const RECT& anchor, int perPage) {
    if (items.empty()) {
        Hide();
        return false;
    }
    if (!EnsureWindow()) return false;
    items_ = items;
    sel_ = selected;
    header_ = header;
    perPage_ = perPage > 0 ? perPage : kRowsPerPage;
    anchor_ = anchor;
    // 先にアンカー位置へ移し、そのモニタの DPI を取得する
    SetWindowPos(hwnd_, nullptr, anchor.left, anchor.bottom, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    int dpi = DpiOfWindow(hwnd_);
    if (dpi != dpi_) {
        dpi_ = dpi;
        scale_ = dpi / 96.0f;
    }
    if (!themeValid_) LoadTheme();
    LoadFont();
    EnsureFormats();
    Layout();
    Place();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
    visible_ = true;
    return true;
}

// ---------------------------------------------------------------------------
// テーマ / フォント
// ---------------------------------------------------------------------------
void CandidateWindow::LoadTheme() {
    DWORD light = 1;
    ReadDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", light);
    dark_ = (light == 0);
    COLORREF accent = RGB(0x00, 0x78, 0xD4);
    DWORD a = 0;
    if (ReadDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", a)) {
        accent = RGB(a & 0xFF, (a >> 8) & 0xFF, (a >> 16) & 0xFF);  // ABGR
    }
    cAccent_ = accent;
    if (dark_) {
        cBg_ = RGB(0x2C, 0x2C, 0x2C);
        cText_ = RGB(0xFF, 0xFF, 0xFF);
        cMuted_ = RGB(0x9D, 0x9D, 0x9D);
        cBorder_ = RGB(0x4A, 0x4A, 0x4A);
        cHi_ = Mix(cBg_, accent, 30);
    } else {
        cBg_ = RGB(0xF9, 0xF9, 0xF9);
        cText_ = RGB(0x1A, 0x1A, 0x1A);
        cMuted_ = RGB(0x6B, 0x6B, 0x6B);
        cBorder_ = RGB(0xD0, 0xD0, 0xD0);
        cHi_ = Mix(cBg_, accent, 18);
    }
    themeValid_ = true;
}

void CandidateWindow::LoadFont() {
    std::wstring face;
    typedef BOOL(WINAPI * Fn)(UINT, UINT, PVOID, UINT, UINT);
    static Fn fn = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SystemParametersInfoForDpi"));
    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);
    bool ok = false;
    if (fn) ok = fn(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, static_cast<UINT>(dpi_)) != FALSE;
    if (!ok) ok = SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0) != FALSE;
    if (ok && ncm.lfMessageFont.lfFaceName[0]) face = ncm.lfMessageFont.lfFaceName;
    if (face.empty()) face = L"Yu Gothic UI";
    face_ = face;

    if (gdiMain_ && gdiDpi_ == dpi_ && gdiFace_ == face_) return;
    ReleaseGdi();
    LOGFONTW lf = {};
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    lf.lfWeight = FW_NORMAL;
    wcsncpy_s(lf.lfFaceName, face_.c_str(), _TRUNCATE);
    lf.lfHeight = -Sc(16);
    gdiMain_ = CreateFontIndirectW(&lf);
    lf.lfHeight = -Sc(13);
    gdiSmall_ = CreateFontIndirectW(&lf);
    gdiDpi_ = dpi_;
    gdiFace_ = face_;
}

void CandidateWindow::ReleaseGdi() {
    if (gdiMain_) DeleteObject(gdiMain_);
    if (gdiSmall_) DeleteObject(gdiSmall_);
    gdiMain_ = gdiSmall_ = nullptr;
    gdiDpi_ = 0;
}

// ---------------------------------------------------------------------------
// Direct2D / DirectWrite
// ---------------------------------------------------------------------------
bool CandidateWindow::EnsureD2D() {
    if (d2dFailed_) return false;
    if (d2d_ && dw_) return true;
    try {
        if (!hD2d_) hD2d_ = LoadLibraryExW(L"d2d1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!hDw_) hDw_ = LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!hD2d_ || !hDw_) throw 1;
        typedef HRESULT(WINAPI * PD2D)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
        typedef HRESULT(WINAPI * PDW)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
        PD2D cd = reinterpret_cast<PD2D>(GetProcAddress(hD2d_, "D2D1CreateFactory"));
        PDW cw = reinterpret_cast<PDW>(GetProcAddress(hDw_, "DWriteCreateFactory"));
        if (!cd || !cw) throw 2;
        if (!d2d_ && FAILED(cd(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr,
                               reinterpret_cast<void**>(&d2d_))))
            throw 3;
        if (!dw_ && FAILED(cw(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                              reinterpret_cast<IUnknown**>(&dw_))))
            throw 4;
        return true;
    } catch (...) {
    }
    d2dFailed_ = true;
    ReleaseD2D();
    return false;
}

bool CandidateWindow::EnsureFormats() {
    if (!EnsureD2D()) return false;
    if (fMain_ && fSmall_ && fSmallR_ && fmtDpi_ == dpi_ && fmtFace_ == face_) return true;
    SafeRelease(fMain_);
    SafeRelease(fSmall_);
    SafeRelease(fSmallR_);
    auto make = [&](float px, DWRITE_TEXT_ALIGNMENT align, IDWriteTextFormat*& out) -> bool {
        HRESULT hr = dw_->CreateTextFormat(face_.c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                           DWRITE_FONT_STRETCH_NORMAL, px, L"ja-JP", &out);
        if (FAILED(hr) || !out) return false;
        out->SetTextAlignment(align);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING t = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        IDWriteInlineObject* sign = nullptr;
        if (SUCCEEDED(dw_->CreateEllipsisTrimmingSign(out, &sign)) && sign) {
            out->SetTrimming(&t, sign);
            sign->Release();
        }
        return true;
    };
    bool ok = make(16.0f * scale_, DWRITE_TEXT_ALIGNMENT_LEADING, fMain_) &&
              make(13.0f * scale_, DWRITE_TEXT_ALIGNMENT_LEADING, fSmall_) &&
              make(13.0f * scale_, DWRITE_TEXT_ALIGNMENT_TRAILING, fSmallR_);
    if (!ok) {
        d2dFailed_ = true;
        ReleaseD2D();
        return false;
    }
    fmtDpi_ = dpi_;
    fmtFace_ = face_;
    return true;
}

void CandidateWindow::ReleaseTarget() {
    SafeRelease(brush_);
    SafeRelease(rt_);
}

void CandidateWindow::ReleaseD2D() {
    ReleaseTarget();
    SafeRelease(fMain_);
    SafeRelease(fSmall_);
    SafeRelease(fSmallR_);
    SafeRelease(dw_);
    SafeRelease(d2d_);
    if (hD2d_) {
        FreeLibrary(hD2d_);
        hD2d_ = nullptr;
    }
    if (hDw_) {
        FreeLibrary(hDw_);
        hDw_ = nullptr;
    }
    fmtDpi_ = 0;
}

// ---------------------------------------------------------------------------
// レイアウト
// ---------------------------------------------------------------------------
float CandidateWindow::MeasureText(const std::wstring& s, bool smallFont) {
    if (s.empty()) return 0;
    if (fMain_ && dw_) {
        IDWriteTextLayout* l = nullptr;
        if (SUCCEEDED(dw_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), smallFont ? fSmall_ : fMain_, 4000.0f,
                                            static_cast<float>(rowH_ > 0 ? rowH_ : 32), &l)) &&
            l) {
            DWRITE_TEXT_METRICS m = {};
            float w = SUCCEEDED(l->GetMetrics(&m)) ? m.widthIncludingTrailingWhitespace : -1.0f;
            l->Release();
            if (w >= 0) return w;
        }
    }
    HDC dc = GetDC(nullptr);
    float w = static_cast<float>(s.size()) * 16.0f * scale_;
    if (dc) {
        HGDIOBJ old = SelectObject(dc, smallFont ? gdiSmall_ : gdiMain_);
        SIZE sz = {};
        if (GetTextExtentPoint32W(dc, s.c_str(), static_cast<int>(s.size()), &sz)) w = static_cast<float>(sz.cx);
        SelectObject(dc, old);
        ReleaseDC(nullptr, dc);
    }
    return w;
}

void CandidateWindow::Layout() {
    const int total = static_cast<int>(items_.size());
    pad_ = Sc(6);
    rowH_ = Sc(32);
    headerH_ = header_.empty() ? 0 : Sc(30);
    pv_ = PageOf(sel_ < 0 ? 0 : sel_, total, perPage_);
    rows_ = std::min(total, perPage_);
    footerH_ = pv_.pages > 1 ? Sc(28) : 0;
    numX_ = pad_ + Sc(14);
    numW_ = Sc(14);
    textX_ = numX_ + numW_ + Sc(10);
    float maxText = 0;
    for (const std::wstring& it : items_) maxText = std::max(maxText, MeasureText(it, false));
    int w = textX_ + static_cast<int>(maxText + 0.5f) + Sc(16) + pad_;
    if (!header_.empty()) w = std::max(w, static_cast<int>(MeasureText(header_, true)) + 2 * (pad_ + Sc(10)));
    if (footerH_) w = std::max(w, Sc(140));
    w_ = std::min(std::max(w, Sc(200)), Sc(560));
    h_ = pad_ + headerH_ + rows_ * rowH_ + footerH_ + pad_;
}

void CandidateWindow::Place() {
    RECT a = anchor_;
    HMONITOR mon = MonitorFromRect(&a, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (mon && GetMonitorInfoW(mon, &mi)) work = mi.rcWork;
    int x = a.left;
    int y = a.bottom + Sc(2);
    if (y + h_ > work.bottom) y = a.top - h_ - Sc(2);  // 下にはみ出すなら上に出す
    if (y < work.top) y = work.top;
    if (x + w_ > work.right) x = work.right - w_;
    if (x < work.left) x = work.left;
    if (rt_) rt_->Resize(D2D1::SizeU(static_cast<UINT32>(w_), static_cast<UINT32>(h_)));
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w_, h_, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!dwmRound_) {
        int r = Sc(8) * 2;
        HRGN rgn = CreateRoundRectRgn(0, 0, w_ + 1, h_ + 1, r, r);
        if (rgn && !SetWindowRgn(hwnd_, rgn, TRUE)) DeleteObject(rgn);
    }
}

// ---------------------------------------------------------------------------
// 描画
// ---------------------------------------------------------------------------
void CandidateWindow::Paint() {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd_, &ps);
    bool done = false;
    if (fMain_ && !d2dFailed_) {
        try {
            done = PaintD2D();
        } catch (...) {
            done = false;
        }
    }
    if (!done && hdc) PaintGdi(hdc);
    EndPaint(hwnd_, &ps);
}

bool CandidateWindow::PaintD2D() {
    if (!d2d_ || !dw_ || !fMain_ || !fSmall_ || !fSmallR_) return false;
    if (!rt_) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
        props.dpiX = 96.0f;  // 以後の座標はすべて物理ピクセル
        props.dpiY = 96.0f;
        D2D1_HWND_RENDER_TARGET_PROPERTIES hp =
            D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(static_cast<UINT32>(w_), static_cast<UINT32>(h_)));
        if (FAILED(d2d_->CreateHwndRenderTarget(props, hp, &rt_)) || !rt_) {
            rt_ = nullptr;
            return false;
        }
        if (FAILED(rt_->CreateSolidColorBrush(ToF(cText_), &brush_)) || !brush_) {
            ReleaseTarget();
            return false;
        }
    }
    // 既定のアンチエイリアス = システム設定 (ClearType / グレースケール) に従う
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_DEFAULT);
    rt_->BeginDraw();
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    rt_->Clear(ToF(cBg_));
    const float W = static_cast<float>(w_), H = static_cast<float>(h_);
    auto fillRR = [&](float l, float t, float r, float b, float rad, COLORREF c) {
        brush_->SetColor(ToF(c));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l, t, r, b), rad, rad), brush_);
    };
    auto text = [&](const std::wstring& s, IDWriteTextFormat* f, float l, float t, float r, float b, COLORREF c) {
        brush_->SetColor(ToF(c));
        rt_->DrawText(s.c_str(), static_cast<UINT32>(s.size()), f, D2D1::RectF(l, t, r, b), brush_,
                      D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP,
                      DWRITE_MEASURING_MODE_NATURAL);
    };
    if (!dwmRound_) {
        brush_->SetColor(ToF(cBorder_));
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), static_cast<float>(Sc(8)), static_cast<float>(Sc(8))), brush_,
                                  1.0f);
    }
    if (headerH_) {
        text(header_, fSmall_, static_cast<float>(pad_ + Sc(10)), static_cast<float>(pad_), W - pad_ - Sc(10),
             static_cast<float>(pad_ + headerH_), cMuted_);
    }
    const int y0 = pad_ + headerH_;
    for (int r = 0; r < pv_.count; ++r) {
        const int idx = pv_.first + r;
        const float y = static_cast<float>(y0 + r * rowH_);
        if (idx == sel_) {
            fillRR(static_cast<float>(pad_), y + Sc(2), W - pad_, y + rowH_ - Sc(2), static_cast<float>(Sc(4)), cHi_);
            const float ph = static_cast<float>(Sc(16));
            const float py = y + (rowH_ - ph) / 2;
            fillRR(static_cast<float>(pad_ + Sc(3)), py, static_cast<float>(pad_ + Sc(6)), py + ph, Sc(2) * 0.75f,
                   cAccent_);
        }
        text(Num(r + 1), fSmall_, static_cast<float>(numX_), y, static_cast<float>(numX_ + numW_ + Sc(4)), y + rowH_,
             cMuted_);
        text(items_[idx], fMain_, static_cast<float>(textX_), y, W - pad_ - Sc(8), y + rowH_, cText_);
    }
    if (footerH_) {
        const float y = static_cast<float>(y0 + rows_ * rowH_);
        const std::wstring f = L"▲▼  " + Num(sel_ < 0 ? 1 : sel_ + 1) + L" / " + Num(static_cast<int>(items_.size()));
        text(f, fSmallR_, static_cast<float>(pad_), y, W - pad_ - Sc(10), y + footerH_, cMuted_);
    }
    HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        ReleaseTarget();  // デバイスロスト: 次の WM_PAINT で作り直す
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }
    return SUCCEEDED(hr);
}

void CandidateWindow::PaintGdi(HDC hdc) {
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = mem ? CreateCompatibleBitmap(hdc, w_, h_) : nullptr;
    if (!mem || !bmp) {
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
        return;
    }
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    HBRUSH bg = CreateSolidBrush(cBg_);
    RECT all = {0, 0, w_, h_};
    FillRect(mem, &all, bg);
    DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);
    if (!dwmRound_) {
        HPEN pen = CreatePen(PS_SOLID, 1, cBorder_);
        HGDIOBJ op = SelectObject(mem, pen);
        HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
        RoundRect(mem, 0, 0, w_, h_, Sc(16), Sc(16));
        SelectObject(mem, ob);
        SelectObject(mem, op);
        DeleteObject(pen);
    }
    const UINT fl = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
    auto text = [&](const std::wstring& s, HFONT f, int l, int t, int r, int b, COLORREF c, UINT extra) {
        HGDIOBJ o = SelectObject(mem, f);
        SetTextColor(mem, c);
        RECT rc = {l, t, r, b};
        DrawTextW(mem, s.c_str(), static_cast<int>(s.size()), &rc, fl | extra);
        SelectObject(mem, o);
    };
    if (headerH_) text(header_, gdiSmall_, pad_ + Sc(10), pad_, w_ - pad_ - Sc(10), pad_ + headerH_, cMuted_, 0);
    const int y0 = pad_ + headerH_;
    for (int r = 0; r < pv_.count; ++r) {
        const int idx = pv_.first + r;
        const int y = y0 + r * rowH_;
        if (idx == sel_) {
            HBRUSH hb = CreateSolidBrush(cHi_);
            HGDIOBJ ob = SelectObject(mem, hb);
            HGDIOBJ op = SelectObject(mem, GetStockObject(NULL_PEN));
            RoundRect(mem, pad_, y + Sc(2), w_ - pad_ + 1, y + rowH_ - Sc(2) + 1, Sc(8), Sc(8));
            SelectObject(mem, op);
            SelectObject(mem, ob);
            DeleteObject(hb);
            HBRUSH ab = CreateSolidBrush(cAccent_);
            HGDIOBJ ob2 = SelectObject(mem, ab);
            HGDIOBJ op2 = SelectObject(mem, GetStockObject(NULL_PEN));
            const int py = y + (rowH_ - Sc(16)) / 2;
            RoundRect(mem, pad_ + Sc(3), py, pad_ + Sc(6) + 1, py + Sc(16) + 1, Sc(3), Sc(3));
            SelectObject(mem, op2);
            SelectObject(mem, ob2);
            DeleteObject(ab);
        }
        text(Num(r + 1), gdiSmall_, numX_, y, numX_ + numW_ + Sc(4), y + rowH_, cMuted_, 0);
        text(items_[idx], gdiMain_, textX_, y, w_ - pad_ - Sc(8), y + rowH_, cText_, 0);
    }
    if (footerH_) {
        const int y = y0 + rows_ * rowH_;
        const std::wstring f = L"▲▼  " + Num(sel_ < 0 ? 1 : sel_ + 1) + L" / " + Num(static_cast<int>(items_.size()));
        text(f, gdiSmall_, pad_, y, w_ - pad_ - Sc(10), y + footerH_, cMuted_, DT_RIGHT);
    }
    BitBlt(hdc, 0, 0, w_, h_, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

// ---------------------------------------------------------------------------
// メッセージ
// ---------------------------------------------------------------------------
LRESULT CALLBACK CandidateWindow::WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    CandidateWindow* self = nullptr;
    if (m == WM_NCCREATE) {
        CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(l);
        self = cs ? static_cast<CandidateWindow*>(cs->lpCreateParams) : nullptr;
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<CandidateWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    }
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (!self) return DefWindowProcW(h, m, w, l);
    try {
        return self->OnMessage(h, m, w, l);
    } catch (...) {
        return DefWindowProcW(h, m, w, l);
    }
}

LRESULT CandidateWindow::OnMessage(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: Paint(); return 0;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        case WM_LBUTTONUP: {
            int y = static_cast<short>(HIWORD(l));
            int x = static_cast<short>(LOWORD(l));
            int row = (y - pad_ - headerH_);
            if (row >= 0 && x >= 0 && x < w_ && rowH_ > 0) {
                row /= rowH_;
                if (row < pv_.count && onClick_) onClick_(pv_.first + row);
            }
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (l && wcscmp(reinterpret_cast<const wchar_t*>(l), L"ImmersiveColorSet") == 0) {
                themeValid_ = false;
                if (visible_) {
                    LoadTheme();
                    InvalidateRect(h, nullptr, FALSE);
                }
            }
            return 0;
        default: break;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace qwenty

