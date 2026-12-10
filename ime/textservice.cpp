// Qwenty TSF テキストサービス本体 (DLL エントリ、COM ファクトリ、登録処理を含む)
//
// 方針:
//  * 全アプリにロードされる DLL なので、COM 境界で例外を出さない (try/catch で包む)。
//  * キーハンドラは軽く保つ。重い処理 (IFELanguage / パイプ) は Space 押下時のみ。
//  * 失敗しても composition を壊さず、可能な限り直接入力へフォールバックする。
#include <windows.h>
#include <msctf.h>
#include <olectl.h>
#include <shlwapi.h>
#include <new>
#include <string>
#include <functional>
#include <cstring>
#include <memory>
#include <vector>
#include <algorithm>
#include <inputscope.h>

#include "candidates.h"
#include "candwin.h"
#include "guids.h"
#include "romaji.h"
#include "ife.h"
#include "pipeclient.h"
#include "resource.h"

#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "user32.lib")

using namespace qwenty;

static HINSTANCE g_hInst = nullptr;
static volatile LONG g_dllRefs = 0;

// TIPCAP 系カテゴリ GUID (SDK のリンクに依存しないよう自前で定義)
static const GUID kCatImmersiveSupport = {0x13A016DF, 0x560B, 0x46CD, {0x94, 0x7A, 0x4C, 0x3A, 0xF1, 0xE0, 0xE3, 0x5D}};
static const GUID kCatSystraySupport = {0x25504FB4, 0x7BAB, 0x4BC1, {0x9C, 0x69, 0xCF, 0x81, 0x89, 0x0F, 0x0E, 0xF5}};
static const GUID kCatUIElementEnabled = {0x49D2F9CE, 0x1F5E, 0x11D7, {0xA6, 0xD3, 0x00, 0x06, 0x5B, 0x84, 0x43, 0x5C}};

// GUID_PROP_INPUTSCOPE (SDK のリンクに依存しないよう自前で定義)
static const GUID kPropInputScope = {0x1713DD5A, 0x68E7, 0x4A5B, {0x9A, 0xF6, 0x59, 0x2A, 0x59, 0x5C, 0x77, 0x8D}};

#define GUARD_BEGIN try {
#define GUARD_END(failval) \
    }                      \
    catch (...) { return (failval); }

// ---------------------------------------------------------------------------
// 編集セッション
// ---------------------------------------------------------------------------
class FuncEditSession : public ITfEditSession {
public:
    explicit FuncEditSession(std::function<HRESULT(TfEditCookie)> fn) : fn_(std::move(fn)) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_INVALIDARG;
        if (riid == IID_IUnknown || riid == __uuidof(ITfEditSession)) {
            *ppv = static_cast<ITfEditSession*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP DoEditSession(TfEditCookie ec) override {
        GUARD_BEGIN
        return fn_(ec);
        GUARD_END(E_FAIL)
    }

private:
    LONG ref_ = 1;
    std::function<HRESULT(TfEditCookie)> fn_;
};

// ---------------------------------------------------------------------------
// 表示属性
// ---------------------------------------------------------------------------
class DisplayAttrInfo : public ITfDisplayAttributeInfo {
public:
    DisplayAttrInfo(const GUID& g, const wchar_t* desc, const TF_DISPLAYATTRIBUTE& da)
        : guid_(g), desc_(desc), da_(da) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_INVALIDARG;
        if (riid == IID_IUnknown || riid == __uuidof(ITfDisplayAttributeInfo)) {
            *ppv = static_cast<ITfDisplayAttributeInfo*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP GetGUID(GUID* pguid) override {
        if (!pguid) return E_INVALIDARG;
        *pguid = guid_;
        return S_OK;
    }
    STDMETHODIMP GetDescription(BSTR* pbstr) override {
        if (!pbstr) return E_INVALIDARG;
        *pbstr = SysAllocString(desc_);
        return *pbstr ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetAttributeInfo(TF_DISPLAYATTRIBUTE* pda) override {
        if (!pda) return E_INVALIDARG;
        *pda = da_;
        return S_OK;
    }
    STDMETHODIMP SetAttributeInfo(const TF_DISPLAYATTRIBUTE*) override { return S_OK; }
    STDMETHODIMP Reset() override { return S_OK; }

private:
    LONG ref_ = 1;
    GUID guid_;
    const wchar_t* desc_;
    TF_DISPLAYATTRIBUTE da_;
};

static TF_DISPLAYATTRIBUTE MakeDA(TF_DA_LINESTYLE style, BOOL bold, TF_DA_ATTR_INFO attr) {
    TF_DISPLAYATTRIBUTE da = {};
    da.crText.type = TF_CT_NONE;
    da.crBk.type = TF_CT_NONE;
    da.lsStyle = style;
    da.fBoldLine = bold;
    da.crLine.type = TF_CT_NONE;
    da.bAttr = attr;
    return da;
}

static ITfDisplayAttributeInfo* NewDisplayAttr(int index) {
    if (index == 0)
        return new (std::nothrow)
            DisplayAttrInfo(GUID_QwentyDisplayAttrReading, L"Qwenty Reading", MakeDA(TF_LS_DOT, FALSE, TF_ATTR_INPUT));
    if (index == 1)  // 変換済み (ライブ変換の表示 / フォーカスされていない文節): 細い実線
        return new (std::nothrow) DisplayAttrInfo(GUID_QwentyDisplayAttrConverted, L"Qwenty Converted",
                                                  MakeDA(TF_LS_SOLID, FALSE, TF_ATTR_CONVERTED));
    if (index == 2)  // フォーカス中の文節 / 変換直後: 太い実線
        return new (std::nothrow) DisplayAttrInfo(GUID_QwentyDisplayAttrFocused, L"Qwenty Focused Segment",
                                                  MakeDA(TF_LS_SOLID, TRUE, TF_ATTR_TARGET_CONVERTED));
    return nullptr;
}

class EnumDisplayAttrInfo : public IEnumTfDisplayAttributeInfo {
public:
    explicit EnumDisplayAttrInfo(int idx = 0) : idx_(idx) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_INVALIDARG;
        if (riid == IID_IUnknown || riid == __uuidof(IEnumTfDisplayAttributeInfo)) {
            *ppv = static_cast<IEnumTfDisplayAttributeInfo*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP Clone(IEnumTfDisplayAttributeInfo** pp) override {
        if (!pp) return E_INVALIDARG;
        *pp = new (std::nothrow) EnumDisplayAttrInfo(idx_);
        return *pp ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP Next(ULONG count, ITfDisplayAttributeInfo** rg, ULONG* fetched) override {
        ULONG n = 0;
        while (n < count && idx_ < 3) {
            ITfDisplayAttributeInfo* p = NewDisplayAttr(idx_);
            if (!p) break;
            rg[n++] = p;
            ++idx_;
        }
        if (fetched) *fetched = n;
        return n == count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override {
        idx_ = 0;
        return S_OK;
    }
    STDMETHODIMP Skip(ULONG count) override {
        idx_ += static_cast<int>(count);
        if (idx_ > 3) idx_ = 3;
        return S_OK;
    }

private:
    LONG ref_ = 1;
    int idx_;
};

// ---------------------------------------------------------------------------
// テキストサービス
// ---------------------------------------------------------------------------
enum class Mode { Idle, Reading, Converted };
enum class Act { None, Char, Space, Enter, Esc, Back, F6, F7, Nav, Select, CommitPass };
enum class ListKind { None, Pred, Conv };

static const DWORD kLiveTimeoutMs = 120;  // ライブ変換の Qwenese 呼び出し上限 (キー全体で約 200ms 以内に収める)
static const wchar_t kPredHeader[] = L"Tab キーを押して選択します";
// ITfCandidateListUIElement の GUID (本プロジェクト用に新規生成)
static const GUID kGuidCandUI = {0x6B1D4C0E, 0x3A52, 0x4F7B, {0x9E, 0x14, 0x7D, 0x20, 0xA8, 0x5C, 0x31, 0xF2}};

// 文節表示の 1 文節ぶんの状態
struct SegState {
    std::wstring reading;
    std::wstring text;                // 現在の表示 (選択済みの候補)
    std::vector<std::wstring> cands;  // 候補リスト (サーバー由来)
    bool full = false;                // cands が完全 (Qwenese 込み) か。false なら候補ウィンドウを開くとき取得し直す
};
// 合成文字列内の [off, off+len) に表示属性 atom を付ける
struct AttrPart {
    int off;
    int len;
    TfGuidAtom atom;
};

// 参照カウント付きの単純なスマートポインタ (編集セッションのラムダに持たせる用。コピー可)
template <class T>
class ComRef {
public:
    explicit ComRef(T* p = nullptr) : p_(p) {
        if (p_) p_->AddRef();
    }
    ComRef(const ComRef& o) : p_(o.p_) {
        if (p_) p_->AddRef();
    }
    ComRef& operator=(const ComRef& o) {
        if (this != &o) {
            if (o.p_) o.p_->AddRef();
            if (p_) p_->Release();
            p_ = o.p_;
        }
        return *this;
    }
    ~ComRef() {
        if (p_) p_->Release();
    }
    T* get() const { return p_; }

private:
    T* p_;
};

// UI-less 対応: アプリが候補 UI を自前で描画できるよう、候補リストを ITfCandidateListUIElement として公開する
class CandUIElement : public ITfCandidateListUIElement {
public:
    ~CandUIElement() {
        if (dm_) dm_->Release();
    }
    void Set(const std::vector<std::wstring>& items, int sel, ITfDocumentMgr* dm) {
        items_ = items;
        sel_ = sel < 0 ? 0 : sel;
        if (dm != dm_) {
            if (dm) dm->AddRef();
            if (dm_) dm_->Release();
            dm_ = dm;
        }
    }
    void SetOnShow(std::function<void(bool)> f) { onShow_ = std::move(f); }
    void Detach() { onShow_ = nullptr; }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_INVALIDARG;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == __uuidof(ITfUIElement) || riid == __uuidof(ITfCandidateListUIElement))
            *ppv = static_cast<ITfCandidateListUIElement*>(this);
        if (!*ppv) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    // ITfUIElement
    STDMETHODIMP GetDescription(BSTR* p) override {
        if (!p) return E_INVALIDARG;
        *p = SysAllocString(L"Qwenty Candidate List");
        return *p ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetGUID(GUID* p) override {
        if (!p) return E_INVALIDARG;
        *p = kGuidCandUI;
        return S_OK;
    }
    STDMETHODIMP Show(BOOL b) override {
        shown_ = (b != FALSE);
        try {
            if (onShow_) onShow_(shown_);
        } catch (...) {
        }
        return S_OK;
    }
    STDMETHODIMP IsShown(BOOL* p) override {
        if (!p) return E_INVALIDARG;
        *p = shown_ ? TRUE : FALSE;
        return S_OK;
    }
    // ITfCandidateListUIElement
    STDMETHODIMP GetUpdatedFlags(DWORD* p) override {
        if (!p) return E_INVALIDARG;
        *p = TF_CLUIE_DOCUMENTMGR | TF_CLUIE_COUNT | TF_CLUIE_SELECTION | TF_CLUIE_STRING | TF_CLUIE_PAGEINDEX |
             TF_CLUIE_CURRENTPAGE;
        return S_OK;
    }
    STDMETHODIMP GetDocumentMgr(ITfDocumentMgr** pp) override {
        if (!pp) return E_INVALIDARG;
        *pp = dm_;
        if (!dm_) return E_FAIL;
        dm_->AddRef();
        return S_OK;
    }
    STDMETHODIMP GetCount(UINT* p) override {
        if (!p) return E_INVALIDARG;
        *p = static_cast<UINT>(items_.size());
        return S_OK;
    }
    STDMETHODIMP GetSelection(UINT* p) override {
        if (!p) return E_INVALIDARG;
        *p = static_cast<UINT>(sel_);
        return S_OK;
    }
    STDMETHODIMP GetString(UINT i, BSTR* p) override {
        if (!p) return E_INVALIDARG;
        *p = nullptr;
        if (i >= items_.size()) return E_INVALIDARG;
        *p = SysAllocStringLen(items_[i].c_str(), static_cast<UINT>(items_[i].size()));
        return *p ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetPageIndex(UINT* idx, UINT size, UINT* pageCnt) override {
        if (!pageCnt) return E_INVALIDARG;
        PageView v = PageOf(0, static_cast<int>(items_.size()));
        *pageCnt = static_cast<UINT>(v.pages);
        if (idx) {
            for (UINT i = 0; i < size && i < *pageCnt; ++i) idx[i] = i * kRowsPerPage;
        }
        return S_OK;
    }
    STDMETHODIMP SetPageIndex(UINT*, UINT) override { return S_OK; }
    STDMETHODIMP GetCurrentPage(UINT* p) override {
        if (!p) return E_INVALIDARG;
        *p = static_cast<UINT>(PageOf(sel_, static_cast<int>(items_.size())).page);
        return S_OK;
    }

private:
    LONG ref_ = 1;
    std::vector<std::wstring> items_;
    int sel_ = 0;
    ITfDocumentMgr* dm_ = nullptr;
    bool shown_ = true;
    std::function<void(bool)> onShow_;
};

class TextService : public ITfTextInputProcessorEx,
                    public ITfThreadMgrEventSink,
                    public ITfKeyEventSink,
                    public ITfCompositionSink,
                    public ITfDisplayAttributeProvider,
                    public ITfCompartmentEventSink {
public:
    TextService() {
        InterlockedIncrement(&g_dllRefs);
        cw_.SetClickHandler([this](int i) { OnCandidateClick(i); });
    }
    ~TextService() {
        cw_.SetClickHandler(nullptr);
        cw_.Destroy();
        InterlockedDecrement(&g_dllRefs);
    }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_INVALIDARG;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == __uuidof(ITfTextInputProcessor) || riid == __uuidof(ITfTextInputProcessorEx))
            *ppv = static_cast<ITfTextInputProcessorEx*>(this);
        else if (riid == __uuidof(ITfThreadMgrEventSink))
            *ppv = static_cast<ITfThreadMgrEventSink*>(this);
        else if (riid == __uuidof(ITfKeyEventSink))
            *ppv = static_cast<ITfKeyEventSink*>(this);
        else if (riid == __uuidof(ITfCompositionSink))
            *ppv = static_cast<ITfCompositionSink*>(this);
        else if (riid == __uuidof(ITfDisplayAttributeProvider))
            *ppv = static_cast<ITfDisplayAttributeProvider*>(this);
        else if (riid == __uuidof(ITfCompartmentEventSink))
            *ppv = static_cast<ITfCompartmentEventSink*>(this);
        if (!*ppv) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }

    // ITfTextInputProcessor(Ex)
    STDMETHODIMP Activate(ITfThreadMgr* ptim, TfClientId tid) override { return ActivateEx(ptim, tid, 0); }
    STDMETHODIMP ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD flags) override {
        GUARD_BEGIN
        if (!ptim) return E_INVALIDARG;
        tm_ = ptim;
        tm_->AddRef();
        tid_ = tid;
        (void)flags;

        // サーバースクリプトのパス: <install>\x64\Qwenty.dll -> <install>\server\qwenty-server.mjs
        wchar_t path[MAX_PATH * 2] = {0};
        DWORD n = GetModuleFileNameW(g_hInst, path, static_cast<DWORD>(sizeof(path) / sizeof(path[0])));
        if (n > 0 && n < sizeof(path) / sizeof(path[0])) {
            std::wstring p(path);
            for (int i = 0; i < 2; ++i) {  // ファイル名、アーキテクチャディレクトリを除去
                size_t s = p.find_last_of(L"\\/");
                if (s == std::wstring::npos) break;
                p.resize(s);
            }
            PipeSetServerScript(p + L"\\server\\qwenty-server.mjs");
        }

        HRESULT hr = S_OK;
        ITfSource* src = nullptr;
        if (SUCCEEDED(tm_->QueryInterface(__uuidof(ITfSource), reinterpret_cast<void**>(&src))) && src) {
            src->AdviseSink(__uuidof(ITfThreadMgrEventSink), static_cast<ITfThreadMgrEventSink*>(this), &tmCookie_);
            src->Release();
        }

        ITfKeystrokeMgr* ksm = nullptr;
        hr = tm_->QueryInterface(__uuidof(ITfKeystrokeMgr), reinterpret_cast<void**>(&ksm));
        if (SUCCEEDED(hr) && ksm) {
            hr = ksm->AdviseKeyEventSink(tid_, static_cast<ITfKeyEventSink*>(this), TRUE);
            keySinkAdvised_ = SUCCEEDED(hr);
            PreserveToggleKeys(ksm, true);
            ksm->Release();
        }

        ITfCategoryMgr* cat = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, __uuidof(ITfCategoryMgr),
                                       reinterpret_cast<void**>(&cat))) &&
            cat) {
            cat->RegisterGUID(GUID_QwentyDisplayAttrReading, &atomReading_);
            cat->RegisterGUID(GUID_QwentyDisplayAttrConverted, &atomConverted_);
            cat->RegisterGUID(GUID_QwentyDisplayAttrFocused, &atomFocused_);
            cat->Release();
        }

        // 開閉コンパートメント: 監視を開始し、既定で「開」にする
        ITfCompartmentMgr* cm = nullptr;
        if (SUCCEEDED(tm_->QueryInterface(__uuidof(ITfCompartmentMgr), reinterpret_cast<void**>(&cm))) && cm) {
            ITfCompartment* comp = nullptr;
            if (SUCCEEDED(cm->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &comp)) && comp) {
                ITfSource* csrc = nullptr;
                if (SUCCEEDED(comp->QueryInterface(__uuidof(ITfSource), reinterpret_cast<void**>(&csrc))) && csrc) {
                    csrc->AdviseSink(__uuidof(ITfCompartmentEventSink), static_cast<ITfCompartmentEventSink*>(this),
                                     &compCookie_);
                    csrc->Release();
                }
                VARIANT v;
                VariantInit(&v);
                v.vt = VT_I4;
                v.lVal = 1;
                comp->SetValue(tid_, &v);
                comp->Release();
            }
            cm->Release();
        }
        open_ = true;
        return S_OK;
        GUARD_END(E_FAIL)
    }

    STDMETHODIMP Deactivate() override {
        GUARD_BEGIN
        if (comp_ && compCtx_) CommitCurrent(compCtx_);
        ForceDropComposition();
        HideCandidates();
        cw_.Destroy();

        if (tm_) {
            ITfSource* src = nullptr;
            if (tmCookie_ != TF_INVALID_COOKIE &&
                SUCCEEDED(tm_->QueryInterface(__uuidof(ITfSource), reinterpret_cast<void**>(&src))) && src) {
                src->UnadviseSink(tmCookie_);
                src->Release();
            }
            tmCookie_ = TF_INVALID_COOKIE;

            ITfKeystrokeMgr* ksm = nullptr;
            if (SUCCEEDED(tm_->QueryInterface(__uuidof(ITfKeystrokeMgr), reinterpret_cast<void**>(&ksm))) && ksm) {
                PreserveToggleKeys(ksm, false);
                if (keySinkAdvised_) ksm->UnadviseKeyEventSink(tid_);
                ksm->Release();
            }
            keySinkAdvised_ = false;

            ITfCompartmentMgr* cm = nullptr;
            if (compCookie_ != TF_INVALID_COOKIE &&
                SUCCEEDED(tm_->QueryInterface(__uuidof(ITfCompartmentMgr), reinterpret_cast<void**>(&cm))) && cm) {
                ITfCompartment* comp = nullptr;
                if (SUCCEEDED(cm->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &comp)) && comp) {
                    ITfSource* csrc = nullptr;
                    if (SUCCEEDED(comp->QueryInterface(__uuidof(ITfSource), reinterpret_cast<void**>(&csrc))) && csrc) {
                        csrc->UnadviseSink(compCookie_);
                        csrc->Release();
                    }
                    comp->Release();
                }
                cm->Release();
            }
            compCookie_ = TF_INVALID_COOKIE;

            tm_->Release();
            tm_ = nullptr;
        }
        ife_.Release();
        tid_ = TF_CLIENTID_NULL;
        return S_OK;
        GUARD_END(E_FAIL)
    }

    // ITfThreadMgrEventSink
    STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr*) override { return S_OK; }
    STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr*) override { return S_OK; }
    STDMETHODIMP OnSetFocus(ITfDocumentMgr*, ITfDocumentMgr*) override {
        GUARD_BEGIN
        HideCandidates();
        return S_OK;
        GUARD_END(S_OK)
    }
    STDMETHODIMP OnPushContext(ITfContext*) override { return S_OK; }
    STDMETHODIMP OnPopContext(ITfContext*) override { return S_OK; }

    // ITfCompositionSink
    STDMETHODIMP OnCompositionTerminated(TfEditCookie, ITfComposition* pComp) override {
        GUARD_BEGIN
        if (pComp == comp_) ForceDropComposition();
        return S_OK;
        GUARD_END(S_OK)
    }

    // ITfCompartmentEventSink
    STDMETHODIMP OnChange(REFGUID rguid) override {
        GUARD_BEGIN
        if (!IsEqualGUID(rguid, GUID_COMPARTMENT_KEYBOARD_OPENCLOSE) || !tm_) return S_OK;
        ITfCompartmentMgr* cm = nullptr;
        if (FAILED(tm_->QueryInterface(__uuidof(ITfCompartmentMgr), reinterpret_cast<void**>(&cm))) || !cm) return S_OK;
        ITfCompartment* comp = nullptr;
        if (SUCCEEDED(cm->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &comp)) && comp) {
            VARIANT v;
            VariantInit(&v);
            if (SUCCEEDED(comp->GetValue(&v)) && v.vt == VT_I4) {
                bool open = v.lVal != 0;
                if (!open && open_ && comp_ && compCtx_) {
                    CommitCurrent(compCtx_);  // 閉じるときは現在の表示をそのまま確定
                    ForceDropComposition();
                }
                open_ = open;
                if (!open) HideCandidates();
            }
            VariantClear(&v);
            comp->Release();
        }
        cm->Release();
        return S_OK;
        GUARD_END(S_OK)
    }

    // ITfDisplayAttributeProvider
    STDMETHODIMP EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) override {
        if (!ppEnum) return E_INVALIDARG;
        *ppEnum = new (std::nothrow) EnumDisplayAttrInfo();
        return *ppEnum ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo** ppInfo) override {
        if (!ppInfo) return E_INVALIDARG;
        *ppInfo = nullptr;
        if (IsEqualGUID(guid, GUID_QwentyDisplayAttrReading)) *ppInfo = NewDisplayAttr(0);
        else if (IsEqualGUID(guid, GUID_QwentyDisplayAttrConverted)) *ppInfo = NewDisplayAttr(1);
        else if (IsEqualGUID(guid, GUID_QwentyDisplayAttrFocused)) *ppInfo = NewDisplayAttr(2);
        else return E_INVALIDARG;
        return *ppInfo ? S_OK : E_OUTOFMEMORY;
    }

    // ITfKeyEventSink
    STDMETHODIMP OnSetFocus(BOOL fForeground) override {
        GUARD_BEGIN
        if (!fForeground) HideCandidates();
        return S_OK;
        GUARD_END(S_OK)
    }
    STDMETHODIMP OnTestKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override {
        GUARD_BEGIN
        if (!pfEaten) return E_INVALIDARG;
        wchar_t ch = 0;
        *pfEaten = Decide(wParam, lParam, ch, pic) != Act::None;
        return S_OK;
        GUARD_END(E_FAIL)
    }
    STDMETHODIMP OnTestKeyUp(ITfContext*, WPARAM, LPARAM, BOOL* pfEaten) override {
        if (!pfEaten) return E_INVALIDARG;
        *pfEaten = FALSE;
        return S_OK;
    }
    STDMETHODIMP OnKeyUp(ITfContext*, WPARAM, LPARAM, BOOL* pfEaten) override {
        if (!pfEaten) return E_INVALIDARG;
        *pfEaten = FALSE;
        return S_OK;
    }
    STDMETHODIMP OnKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override {
        GUARD_BEGIN
        if (!pfEaten) return E_INVALIDARG;
        *pfEaten = FALSE;
        wchar_t ch = 0;
        Act act = Decide(wParam, lParam, ch, pic);
        if (act == Act::None || !pic) return S_OK;
        *pfEaten = (act != Act::CommitPass);
        keyTick_ = GetTickCount();
        if (!Execute(pic, act, ch)) {  // 失敗したら状態を捨てて、キーはアプリに渡す
            ForceDropComposition();
            *pfEaten = FALSE;
        }
        return S_OK;
        GUARD_END(E_FAIL)
    }
    STDMETHODIMP OnPreservedKey(ITfContext* pic, REFGUID rguid, BOOL* pfEaten) override {
        GUARD_BEGIN
        if (!pfEaten) return E_INVALIDARG;
        *pfEaten = FALSE;
        if (IsEqualGUID(rguid, GUID_QwentyPreservedKanji) || IsEqualGUID(rguid, GUID_QwentyPreservedOemAuto) ||
            IsEqualGUID(rguid, GUID_QwentyPreservedOemEnlw) || IsEqualGUID(rguid, GUID_QwentyPreservedAltBackquote)) {
            ToggleOpen(pic);
            *pfEaten = TRUE;
        }
        return S_OK;
        GUARD_END(E_FAIL)
    }

private:
    // ---- 予約キー ----
    void PreserveToggleKeys(ITfKeystrokeMgr* ksm, bool on) {
        struct K {
            const GUID* g;
            UINT vk;
            UINT mod;
        } keys[] = {
            {&GUID_QwentyPreservedKanji, VK_KANJI, TF_MOD_IGNORE_ALL_MODIFIER},
            {&GUID_QwentyPreservedOemAuto, 0xF3, TF_MOD_IGNORE_ALL_MODIFIER},
            {&GUID_QwentyPreservedOemEnlw, 0xF4, TF_MOD_IGNORE_ALL_MODIFIER},
            {&GUID_QwentyPreservedAltBackquote, VK_OEM_3, TF_MOD_ALT},
        };
        for (const K& k : keys) {
            TF_PRESERVEDKEY pk = {k.vk, k.mod};
            if (on)
                ksm->PreserveKey(tid_, *k.g, &pk, L"Qwenty On/Off", 13);
            else {
                ksm->UnpreserveKey(*k.g, &pk);
            }
        }
    }

    void ToggleOpen(ITfContext* pic) {
        (void)pic;
        if (!tm_) return;
        bool newOpen = !open_;
        ITfCompartmentMgr* cm = nullptr;
        if (SUCCEEDED(tm_->QueryInterface(__uuidof(ITfCompartmentMgr), reinterpret_cast<void**>(&cm))) && cm) {
            ITfCompartment* comp = nullptr;
            if (SUCCEEDED(cm->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &comp)) && comp) {
                if (!newOpen && comp_ && compCtx_) {
                    CommitCurrent(compCtx_);
                    ForceDropComposition();
                }
                VARIANT v;
                VariantInit(&v);
                v.vt = VT_I4;
                v.lVal = newOpen ? 1 : 0;
                comp->SetValue(tid_, &v);  // OnChange で open_ も更新される
                comp->Release();
            }
            cm->Release();
        }
        open_ = newOpen;
    }

    // ---- キー判定 ----
    static wchar_t KeyToChar(WPARAM vk, LPARAM lParam) {
        BYTE state[256] = {0};
        if (!GetKeyboardState(state)) return 0;
        state[VK_SHIFT] = (GetKeyState(VK_SHIFT) & 0x8000) ? 0x80 : 0;
        state[VK_CAPITAL] = static_cast<BYTE>(GetKeyState(VK_CAPITAL) & 1);
        state[VK_CONTROL] = 0;
        state[VK_MENU] = 0;
        WCHAR buf[8] = {0};
        UINT scan = (lParam >> 16) & 0xFF;
        int r = ToUnicodeEx(static_cast<UINT>(vk), scan, state, buf, 8, 0x4, GetKeyboardLayout(0));
        if (r == 1) return buf[0];
        return 0;
    }

    Act Decide(WPARAM vk, LPARAM lParam, wchar_t& ch, ITfContext* pic) {
        ch = 0;
        if (!open_) return Act::None;
        const bool composing = mode_ != Mode::Idle;
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        const bool win = (GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000);
        if (ctrl || alt || win) return composing ? Act::CommitPass : Act::None;
        switch (vk) {
            case VK_SPACE:
            case VK_CONVERT: return composing ? Act::Space : Act::None;
            case VK_RETURN: return composing ? Act::Enter : Act::None;
            case VK_ESCAPE: return composing ? Act::Esc : Act::None;
            case VK_BACK: return composing ? Act::Back : Act::None;
            case VK_F6: return composing ? Act::F6 : Act::None;
            case VK_F7: return composing ? Act::F7 : Act::None;
            case VK_LEFT:
            case VK_RIGHT:
            case VK_UP:
            case VK_DOWN:
            case VK_HOME:
            case VK_END:
            case VK_PRIOR:
            case VK_NEXT:
            case VK_DELETE:
            case VK_TAB:
                if (!composing) return Act::None;
                navVk_ = static_cast<UINT>(vk);
                navShift_ = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                return Act::Nav;
            default: break;
        }
        if (vk >= VK_F1 && vk <= VK_F24) return Act::None;
        if (vk == VK_PACKET || vk == VK_PROCESSKEY) return Act::None;
        wchar_t c = KeyToChar(vk, lParam);
        if (c < 0x21 || c > 0x7e) return Act::None;
        if ((candOpen_ || predFocus_) && c >= L'1' && c <= L'9') {
            ch = c;
            return Act::Select;
        }
        if (!composing) {
            const bool letter = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
            if (!letter && RomajiPunctuation(c) == 0) return Act::None;
            if (IsPasswordContext(pic)) return Act::None;  // パスワード欄では合成を始めない
        }
        ch = c;
        return Act::Char;
    }

    // ---- 実行 ----
    bool Execute(ITfContext* pic, Act act, wchar_t ch) {
        switch (act) {
            case Act::Char: {
                if (mode_ == Mode::Converted) {
                    if (!CommitCurrent(pic)) return false;
                    ForceDropComposition();
                }
                if (mode_ == Mode::Idle) {
                    predEnabled_ = ReadPredictionEnabled();
                    liveEnabled_ = ReadLiveConversion();
                    qwOnCommit_ = ReadQweneseOnCommit();
                    liveSeed_ = RandomSeed();  // 合成ごとに固定 (キーごとにちらつかない)
                    liveStrength_ = ReadStrength();
                    PipeSetContext(ReadLeftContext(pic));  // Zenzai 用の左文脈 (この合成の間は固定)
                    if (liveEnabled_ || predEnabled_) PipeWarmup();
                }
                predFocus_ = false;
                liveSuppressed_ = false;
                if (ch >= L'a' && ch <= L'z') RomajiFeed(rs_, static_cast<char>(ch));
                else if (ch == L'\'' && rs_.pending == "n") RomajiFeed(rs_, '\'');
                else if (ch >= L'A' && ch <= L'Z') RomajiAppendLiteral(rs_, ch);
                else {
                    wchar_t p = RomajiPunctuation(ch);
                    RomajiAppendLiteral(rs_, p ? p : ch);
                }
                mode_ = Mode::Reading;
                if (!ShowReading(pic)) return false;
                UpdatePrediction(pic);
                return true;
            }
            case Act::Space: {
                if (candOpen_) return SelectCandidate(pic, MoveIndex(candSel_, static_cast<int>(cands_.size()), 1));
                if (mode_ == Mode::Converted && segMode_) return OpenSegCandidates(pic);  // 文節の候補ウィンドウ
                if (mode_ == Mode::Reading) {
                    HideCandidates();  // 予測ウィンドウを閉じる
                    RomajiFlush(rs_);
                    reading_ = rs_.kana;
                    if (reading_.empty()) return true;
                } else if (mode_ == Mode::Converted && !fixedKana_) {
                    return OpenCandidates(pic);  // (フォールバック経路) 2 回目の Space: 全体の候補ウィンドウ
                }
                fixedKana_ = false;
                // サーバー (Mozc 辞書の Viterbi 変換) で文節に分けて変換する。失敗したら IFELanguage にフォールバック
                int seg = BeginSegments(pic);
                if (seg != 0) return seg > 0;
                kanji_.clear();
                if (!ife_.Convert(reading_, kanji_) || kanji_.empty()) kanji_ = reading_;
                // Qwenese 変換 (失敗時は漢字かな混じり文のまま)
                std::wstring q;
                qwOk_ = PipeTranslate(kanji_, liveStrength_, liveSeed_, q) && !q.empty();
                convText_ = qwOk_ ? q : kanji_;
                mode_ = Mode::Converted;
                segMode_ = false;
                return ShowText(pic, convText_, atomFocused_);
            }
            case Act::Enter: {
                bool ok = CommitCurrent(pic);
                ForceDropComposition();
                return ok;
            }
            case Act::Esc:
            case Act::Back: {
                if (mode_ == Mode::Converted) {
                    if (candOpen_ && act == Act::Esc) {  // 候補ウィンドウだけ閉じて変換直後の表示に戻す
                        HideCandidates();
                        if (segMode_ && segFocus_ >= 0 && segFocus_ < static_cast<int>(segs_.size())) {
                            segs_[segFocus_].text = segBaseText_;
                            return ShowSegments(pic);
                        }
                        convText_ = convBase_;
                        return ShowText(pic, convText_, atomFocused_);
                    }
                    // 読みに戻る
                    HideCandidates();
                    ClearSegments();
                    rs_.clear();
                    rs_.kana = reading_;
                    mode_ = Mode::Reading;
                    fixedKana_ = false;
                    // ライブ変換中の Esc は素のかな表示に戻す (Back は再変換して表示)
                    liveSuppressed_ = liveEnabled_ && act == Act::Esc;
                    if (!ShowReading(pic)) return false;
                    UpdatePrediction(pic);
                    return true;
                }
                if (act == Act::Esc) {
                    if (predFocus_) {  // 予測リストから抜ける
                        predFocus_ = false;
                        if (!ShowReading(pic)) return false;
                        ShowListWindow(pic, pred_, -1, kPredHeader, ListKind::Pred);
                        return true;
                    }
                    if (liveEnabled_ && !liveSuppressed_ && !rs_.kana.empty()) {  // 素のかな読みに戻す
                        HideCandidates();
                        liveSuppressed_ = true;
                        return ShowReading(pic);
                    }
                    bool ok = CancelComposition(pic);
                    ForceDropComposition();
                    return ok;
                }
                predFocus_ = false;
                liveSuppressed_ = false;
                RomajiBackspace(rs_);
                if (rs_.empty()) {
                    bool ok = CancelComposition(pic);
                    ForceDropComposition();
                    return ok;
                }
                if (!ShowReading(pic)) return false;
                UpdatePrediction(pic);
                return true;
            }
            case Act::F6:
            case Act::F7: {
                HideCandidates();
                if (mode_ == Mode::Reading) {
                    RomajiFlush(rs_);
                    reading_ = rs_.kana;
                }
                if (reading_.empty()) return true;
                convText_ = (act == Act::F7) ? HiraganaToKatakana(reading_) : KatakanaToHiragana(reading_);
                fixedKana_ = true;
                ClearSegments();
                mode_ = Mode::Converted;
                return ShowText(pic, convText_, atomFocused_);
            }
            case Act::Nav: return HandleNav(pic);
            case Act::Select: return HandleSelect(pic, ch);
            case Act::CommitPass: {
                bool ok = CommitCurrent(pic);
                ForceDropComposition();
                return ok;
            }
            default: return true;
        }
    }

    // ---- 候補 / 予測 ----
    bool HandleNav(ITfContext* pic) {
        const UINT vk = navVk_;
        const bool shift = navShift_;
        if (mode_ == Mode::Converted && segMode_) return HandleSegNav(pic, vk, shift);
        if (candOpen_) {
            const int total = static_cast<int>(cands_.size());
            int ni = candSel_;
            switch (vk) {
                case VK_DOWN: ni = MoveIndex(candSel_, total, 1); break;
                case VK_TAB: ni = MoveIndex(candSel_, total, shift ? -1 : 1); break;
                case VK_UP: ni = MoveIndex(candSel_, total, -1); break;
                case VK_PRIOR: ni = MovePage(candSel_, total, -1); break;
                case VK_NEXT: ni = MovePage(candSel_, total, 1); break;
                default: return true;
            }
            return SelectCandidate(pic, ni);
        }
        if (mode_ == Mode::Converted) {
            if (vk == VK_DOWN && !fixedKana_) return OpenCandidates(pic);
            return true;
        }
        if (mode_ == Mode::Reading) {
            if (!predFocus_) {
                if (vk == VK_TAB && !shift && listKind_ == ListKind::Pred && !pred_.empty()) {
                    predFocus_ = true;
                    return SelectPrediction(pic, 0);
                }
                if (vk == VK_DOWN && liveEnabled_) return Execute(pic, Act::Space, 0);  // ↓ = Space (文節表示へ)
                return true;
            }
            const int total = static_cast<int>(pred_.size());
            int ni = predSel_;
            switch (vk) {
                case VK_DOWN: ni = MoveIndex(predSel_, total, 1); break;
                case VK_TAB: ni = MoveIndex(predSel_, total, shift ? -1 : 1); break;
                case VK_UP: ni = MoveIndex(predSel_, total, -1); break;
                case VK_PRIOR: ni = MovePage(predSel_, total, -1); break;
                case VK_NEXT: ni = MovePage(predSel_, total, 1); break;
                default: return true;
            }
            return SelectPrediction(pic, ni);
        }
        return true;
    }

    // 数字キー 1-9: その行を選んで即確定
    bool HandleSelect(ITfContext* pic, wchar_t ch) {
        const int total = static_cast<int>(candOpen_ ? cands_.size() : pred_.size());
        const int cur = candOpen_ ? candSel_ : predSel_;
        const int idx = RowToIndex(cur, total, ch - L'0');
        if (idx < 0) return true;
        if (candOpen_ && segMode_) {  // 文節の候補を選ぶ (ウィンドウを閉じて、確定は Enter)
            return PickSegCandidate(pic, idx);
        }
        if (candOpen_) {
            candSel_ = idx;
            convText_ = cands_[idx];
        } else {
            predSel_ = idx;
        }
        bool ok = CommitCurrent(pic);
        ForceDropComposition();
        return ok;
    }

    bool SelectCandidate(ITfContext* pic, int i) {
        if (i < 0 || i >= static_cast<int>(cands_.size())) return true;
        candSel_ = i;
        if (segMode_ && segFocus_ >= 0 && segFocus_ < static_cast<int>(segs_.size())) {
            segs_[segFocus_].text = cands_[i];
            if (!ShowSegments(pic)) return false;
        } else {
            convText_ = cands_[i];
            if (!ShowText(pic, convText_, atomFocused_)) return false;
        }
        ShowListWindow(pic, cands_, candSel_, L"", ListKind::Conv);
        return true;
    }

    bool SelectPrediction(ITfContext* pic, int i) {
        if (i < 0 || i >= static_cast<int>(pred_.size())) return true;
        predSel_ = i;
        if (!ShowText(pic, pred_[i], atomFocused_)) return false;
        ShowListWindow(pic, pred_, predSel_, kPredHeader, ListKind::Pred);
        return true;
    }

    // 変換後 (Converted) の 2 回目の Space / ↓: Qwenese 変種 + 漢字 + ひらがな + カタカナ のウィンドウを開く
    bool OpenCandidates(ITfContext* pic) {
        convBase_ = convText_;
        std::vector<std::wstring> variants;
        if (qwOk_) {
            variants.push_back(convText_);
            const int strength = ReadStrength();
            const std::wstring src = kanji_;
            CollectOptions opt;  // 既定: 9 件 / 12 回 / 300 ms
            CollectVariants(variants, opt, [&](DWORD rem, std::wstring& out) {
                return PipeTranslateQuick(src, strength, RandomSeed(), std::min<DWORD>(rem, 300), false, out);
            });
        }
        cands_ = BuildConversionList(variants, kanji_, reading_);
        if (cands_.empty()) return true;
        candOpen_ = true;
        return SelectCandidate(pic, 0);
    }

    // ---- ライブ変換 ----
    // kana を IFELanguage -> Qwenese (合成ごとに固定の seed、即時モード) で変換して live* に保存する。
    // IFE 失敗ならかな、Qwenese 失敗/遅延なら漢字かな混じりのまま。
    // 打ち終わり (Enter) で Qwenese 化するか。HKCU\Software\Qwenty\QweneseOnCommit (DWORD, 既定 1)。
    // 1 なら入力中は漢字だけを表示し、確定時に一度だけ Qwenese 化する。0 なら従来どおり入力中から Qwenese を表示。
    static bool ReadQweneseOnCommit() {
        DWORD v = 1, size = sizeof(v), type = 0;
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Qwenty", L"QweneseOnCommit", RRF_RT_REG_DWORD, &type, &v, &size) != ERROR_SUCCESS) return true;
        return v != 0;
    }

    void ComputeLive(const std::wstring& kana, DWORD timeoutMs, int zenzWaitMs = -1, bool forCommit = false) {
        const bool showQw = forCommit || !qwOnCommit_;
        liveKana_ = forCommit ? std::wstring() : kana;  // 確定用の計算は入力中の表示キャッシュに残さない
        liveQwOk_ = false;
        liveMs_ = 0;
        liveSrv_ = false;
        {   // 第一選択: サーバーの Viterbi 変換 (Mozc 辞書) + Qwenese。Qwenese が付かなければ漢字の最良パス。
            const DWORD ts = GetTickCount();
            ConvResult r;
            if (PipeConvertQuick(kana, liveStrength_, liveSeed_, nullptr, timeoutMs, r, nullptr, false, zenzWaitMs)) {
                liveRes_ = std::move(r);
                liveSrv_ = true;
                liveKanji_ = liveRes_.best;
                liveQwOk_ = showQw && liveRes_.hasQwenese;
                liveText_ = liveQwOk_ ? liveRes_.qwenese : liveRes_.best;
                liveMs_ = GetTickCount() - ts;
                return;
            }
        }
        // フォールバック (サーバー不通 / 辞書読み込み中): IFELanguage -> Qwenese
        std::wstring kanji;
        if (!ife_.Convert(kana, kanji) || kanji.empty()) {
            liveKanji_ = kana;
            liveText_ = kana;
            return;
        }
        liveKanji_ = kanji;
        liveText_ = kanji;
        // 文全体をそのまま translate する経路は助詞・助動詞まで置き換えて意味が崩れる (ます→мас など) ので、
        // Qwenese を表示しない設定では使わない
        if (!showQw || forCommit) return;
        const DWORD t0 = GetTickCount();
        std::wstring q;
        if (PipeTranslateQuick(kanji, liveStrength_, liveSeed_, timeoutMs, true, q) && !q.empty()) {
            liveText_ = q;
            liveQwOk_ = true;
        }
        liveMs_ = GetTickCount() - t0;
    }

    bool LiveActive() const { return liveEnabled_ && !liveSuppressed_ && mode_ == Mode::Reading && !rs_.kana.empty(); }

    // 読み状態の表示: ライブ変換が有効なら 変換結果 + 末尾の未確定ローマ字、そうでなければ素の読み
    bool ShowReading(ITfContext* pic) {
        if (!LiveActive()) return ShowText(pic, rs_.display(), atomReading_);
        if (liveKana_ != rs_.kana) ComputeLive(rs_.kana, kLiveTimeoutMs);
        std::wstring s = liveText_;
        for (char c : rs_.pending) s += static_cast<wchar_t>(static_cast<unsigned char>(c));
        return ShowText(pic, s, atomConverted_);
    }

    // ---- 文節 (サーバーの Viterbi 変換) ----
    void ClearSegments() {
        segMode_ = false;
        segs_.clear();
        cuts_.clear();
        segFocus_ = 0;
        segBaseText_.clear();
        anchorLen_ = 0;
    }

    void JoinSegText() {
        convText_.clear();
        for (const SegState& s : segs_) convText_ += s.text;
    }

    // サーバー結果から文節状態を作る。old があれば、読みと位置が同じ文節の選択済みテキストを引き継ぐ。
    void InstallSegments(const ConvResult& r, const std::vector<SegState>* old, const std::vector<Span>* oldSpans) {
        std::vector<SegState> ns;
        for (size_t i = 0; i < r.segs.size(); ++i) {
            SegState s;
            s.reading = r.segs[i].reading;
            for (const SegCand& c : r.segs[i].cands) s.cands.push_back(c.text);
            s.full = !r.segs[i].partial;
            s.text = r.hasQwenese ? r.qwSegs[i] : r.bestSegs[i];
            if (s.text.empty()) s.text = r.segs[i].cands[0].text;
            if (old && oldSpans) {
                for (size_t k = 0; k < old->size() && k < oldSpans->size(); ++k) {
                    if ((*oldSpans)[k].start == r.segs[i].start && (*old)[k].reading == s.reading) {
                        s.text = (*old)[k].text;
                        break;
                    }
                }
            }
            ns.push_back(std::move(s));
        }
        segs_ = std::move(ns);
        cuts_ = r.cuts;
        qwOk_ = r.hasQwenese;
        kanji_ = r.best;
        JoinSegText();
    }

    // Space (読み / F6 F7 からの再変換): 1 = 文節表示にした, 0 = サーバー不通 (フォールバックへ), -1 = 編集失敗
    int BeginSegments(ITfContext* pic) {
        ConvResult r;
        if (liveSrv_ && liveKana_ == reading_ && !liveRes_.zenzPending) r = liveRes_;
        else if (!PipeConvert(reading_, liveStrength_, liveSeed_, nullptr, 1000, r)) return 0;
        InstallSegments(r, nullptr, nullptr);
        segFocus_ = 0;
        segMode_ = true;
        mode_ = Mode::Converted;
        fixedKana_ = false;
        return ShowSegments(pic) ? 1 : -1;
    }

    // 文節ごとに表示属性を分けて表示する (フォーカス中 = 太線、他 = 細線)
    bool ShowSegments(ITfContext* pic) {
        JoinSegText();
        if (convText_.empty()) {
            bool ok = CancelComposition(pic);
            ForceDropComposition();
            return ok;
        }
        std::vector<std::wstring> texts;
        for (const SegState& s : segs_) texts.push_back(s.text);
        std::vector<Span> spans = TextSpans(texts);
        std::vector<AttrPart> parts;
        for (size_t i = 0; i < segs_.size(); ++i) {
            if (spans[i].end <= spans[i].start) continue;
            parts.push_back({spans[i].start, spans[i].end - spans[i].start,
                             static_cast<int>(i) == segFocus_ ? atomFocused_ : atomConverted_});
        }
        if (segFocus_ >= 0 && segFocus_ < static_cast<int>(spans.size())) {
            anchorOff_ = spans[segFocus_].start;
            anchorLen_ = spans[segFocus_].end - spans[segFocus_].start;
        }
        const std::wstring text = convText_;
        return DoEdit(pic, [this, pic, text, parts](TfEditCookie ec) -> HRESULT {
            return SetCompositionInEdit(ec, pic, text, atomFocused_, &parts);
        });
    }

    // フォーカス中の文節の候補ウィンドウを開く (サーバーから完全な候補リストを取得)
    bool OpenSegCandidates(ITfContext* pic) {
        if (segFocus_ < 0 || segFocus_ >= static_cast<int>(segs_.size())) return true;
        SegState& s = segs_[segFocus_];
        if (!s.full) {
            std::vector<SegCand> c;
            if (PipeSegCandidates(reading_, liveStrength_, liveSeed_, &cuts_, segFocus_, 1000, c)) {
                s.cands.clear();
                for (const SegCand& x : c) s.cands.push_back(x.text);
                s.full = true;
            }
        }
        cands_ = s.cands;
        if (cands_.empty()) cands_.push_back(s.text);
        segBaseText_ = s.text;
        candSel_ = EnsureCurrent(cands_, s.text);
        candOpen_ = true;
        return SelectCandidate(pic, candSel_);
    }

    // 数字キー / クリック: 候補を文節に適用してウィンドウを閉じる (フォーカスはそのまま。確定は Enter)
    bool PickSegCandidate(ITfContext* pic, int idx) {
        if (idx < 0 || idx >= static_cast<int>(cands_.size()) || segFocus_ < 0 || segFocus_ >= static_cast<int>(segs_.size()))
            return true;
        segs_[segFocus_].text = cands_[idx];
        HideCandidates();
        return ShowSegments(pic);
    }

    bool MoveSegFocus(ITfContext* pic, int to) {
        if (segs_.empty()) return true;
        if (to < 0) to = 0;
        if (to >= static_cast<int>(segs_.size())) to = static_cast<int>(segs_.size()) - 1;
        if (to == segFocus_) return true;
        segFocus_ = to;
        return ShowSegments(pic);
    }

    // Shift+←/→: フォーカス中の文節を縮める / 伸ばして、サーバーで再変換する
    bool ResizeFocused(ITfContext* pic, int delta) {
        std::vector<int> nc;
        if (!ResizeSegment(cuts_, static_cast<int>(reading_.size()), segFocus_, delta, nc)) return true;
        ConvResult r;
        if (!PipeConvert(reading_, liveStrength_, liveSeed_, &nc, 1000, r)) return true;  // 失敗したら今の表示のまま
        std::vector<SegState> old = segs_;
        std::vector<Span> oldSpans = SegmentSpans(cuts_, static_cast<int>(reading_.size()));
        InstallSegments(r, &old, &oldSpans);
        if (segFocus_ >= static_cast<int>(segs_.size())) segFocus_ = static_cast<int>(segs_.size()) - 1;
        return ShowSegments(pic);
    }

    // 変換後 (文節表示) のカーソルキー
    bool HandleSegNav(ITfContext* pic, UINT vk, bool shift) {
        if (vk == VK_LEFT || vk == VK_RIGHT) {
            if (candOpen_) {  // 選択を採用してウィンドウを閉じる (Shift 付きは文節の伸縮、結果で上書き)
                if (!shift) HideCandidates();
                else {
                    HideCandidates();
                    segs_[segFocus_].text = segBaseText_;
                }
            }
            if (shift) return ResizeFocused(pic, vk == VK_RIGHT ? 1 : -1);
            return MoveSegFocus(pic, segFocus_ + (vk == VK_RIGHT ? 1 : -1));
        }
        if (candOpen_) {
            const int total = static_cast<int>(cands_.size());
            int ni = candSel_;
            switch (vk) {
                case VK_DOWN: ni = MoveIndex(candSel_, total, 1); break;
                case VK_TAB: ni = MoveIndex(candSel_, total, shift ? -1 : 1); break;
                case VK_UP: ni = MoveIndex(candSel_, total, -1); break;
                case VK_PRIOR: ni = MovePage(candSel_, total, -1); break;
                case VK_NEXT: ni = MovePage(candSel_, total, 1); break;
                default: return true;
            }
            return SelectCandidate(pic, ni);
        }
        switch (vk) {
            case VK_DOWN: return OpenSegCandidates(pic);
            case VK_TAB: return MoveSegFocus(pic, segFocus_ + (shift ? -1 : 1));
            case VK_HOME: return MoveSegFocus(pic, 0);
            case VK_END: return MoveSegFocus(pic, static_cast<int>(segs_.size()) - 1);
            default: return true;
        }
    }

    // 読みを 2 文字以上入力している間の予測ウィンドウ (入力のたびに更新。読みが変わらなければ再取得しない)
    void UpdatePrediction(ITfContext* pic) {
        try {
            if (!predEnabled_ || mode_ != Mode::Reading || (liveEnabled_ && liveSuppressed_)) {
                HideCandidates();
                return;
            }
            const std::wstring kana = rs_.kana;
            if (kana.size() < 2) {
                pred_.clear();
                predReading_.clear();
                HideCandidates();
                return;
            }
            if (liveEnabled_ && kana != predReading_) {
                // ライブ変換: 表示中の結果 + 別 seed の変種 -> 漢字 -> かな (ライブ呼び出しが遅かった場合は変種を省略)
                if (liveKana_ != kana) ComputeLive(kana, kLiveTimeoutMs);
                std::vector<std::wstring> q;
                if (liveQwOk_) {
                    q.push_back(liveText_);
                    const DWORD elapsed = GetTickCount() - keyTick_;
                    if (liveMs_ <= 100 && elapsed < 180) {
                        CollectOptions opt;
                        opt.targetSize = 3;
                        opt.maxAttempts = 3;
                        opt.budgetMs = std::min<DWORD>(150, 200 - elapsed);
                        const std::wstring src = liveKanji_;
                        CollectVariants(q, opt, [&](DWORD rem, std::wstring& out) {
                            return PipeTranslateQuick(src, liveStrength_, RandomSeed(), std::min<DWORD>(rem, 100), true,
                                                      out);
                        });
                    }
                }
                pred_ = BuildLivePredictionList(q, liveKanji_, kana);
                predReading_ = kana;
            } else if (!liveEnabled_ && kana != predReading_) {
                pred_.clear();
                std::wstring kanji;
                if (ife_.Convert(kana, kanji) && !kanji.empty()) {
                    std::vector<std::wstring> list;
                    list.push_back(kanji);
                    CollectOptions opt;
                    opt.targetSize = 1 + kMaxPredictVariants;
                    opt.maxAttempts = 3;
                    opt.budgetMs = 300;
                    const int strength = ReadStrength();
                    CollectVariants(list, opt, [&](DWORD rem, std::wstring& out) {
                        return PipeTranslateQuick(kanji, strength, RandomSeed(), std::min<DWORD>(rem, 150), true, out);
                    });
                    pred_ = BuildPredictionList(kanji, std::vector<std::wstring>(list.begin() + 1, list.end()));
                }
                predReading_ = kana;
            }
            if (pred_.empty()) {
                HideCandidates();
                return;
            }
            ShowListWindow(pic, pred_, -1, kPredHeader, ListKind::Pred);
        } catch (...) {
            HideCandidates();
        }
    }

    // 合成文字列の画面矩形 (ITfContextView::GetTextExt)。取れなければキャレット位置。
    bool GetAnchorRect(ITfContext* pic, RECT& out) {
        struct RectResult {
            bool ok = false;
            RECT rc = {};
        };
        ITfContext* ctx = compCtx_ ? compCtx_ : pic;
        auto res = std::make_shared<RectResult>();
        if (ctx && comp_ && tid_ != TF_CLIENTID_NULL) {
            ComRef<ITfComposition> c(comp_);
            ComRef<ITfContext> x(ctx);
            const int aOff = segMode_ ? anchorOff_ : 0, aLen = segMode_ ? anchorLen_ : 0;
            const int aTotal = static_cast<int>(convText_.size());
            FuncEditSession* s = new (std::nothrow) FuncEditSession([c, x, res, aOff, aLen, aTotal](TfEditCookie ec) -> HRESULT {
                ITfRange* r = nullptr;
                if (FAILED(c.get()->GetRange(&r)) || !r) return E_FAIL;
                if (aLen > 0 && aOff >= 0 && aOff + aLen <= aTotal) {  // フォーカス中の文節だけを基準にする
                    ITfRange* sub = nullptr;
                    LONG moved = 0;
                    if (SUCCEEDED(r->Clone(&sub)) && sub) {
                        if (SUCCEEDED(sub->ShiftStart(ec, aOff, &moved, nullptr)) &&
                            SUCCEEDED(sub->ShiftEnd(ec, -(aTotal - aOff - aLen), &moved, nullptr))) {
                            r->Release();
                            r = sub;
                        } else {
                            sub->Release();
                        }
                    }
                }
                ITfContextView* v = nullptr;
                HRESULT hr = x.get()->GetActiveView(&v);
                if (SUCCEEDED(hr) && v) {
                    RECT rc = {};
                    BOOL clipped = FALSE;
                    hr = v->GetTextExt(ec, r, &rc, &clipped);
                    if (SUCCEEDED(hr) && !(rc.left == 0 && rc.right == 0 && rc.top == 0 && rc.bottom == 0)) {
                        res->rc = rc;
                        res->ok = true;
                    }
                    v->Release();
                }
                r->Release();
                return S_OK;
            });
            if (s) {
                HRESULT hrs = E_FAIL;
                ctx->RequestEditSession(tid_, s, TF_ES_SYNC | TF_ES_READ, &hrs);
                s->Release();
            }
        }
        if (res->ok) {
            out = res->rc;
            return true;
        }
        GUITHREADINFO gti = {};
        gti.cbSize = sizeof(gti);
        if (GetGUIThreadInfo(0, &gti) && gti.hwndCaret) {
            POINT a = {gti.rcCaret.left, gti.rcCaret.top};
            POINT b = {gti.rcCaret.right, gti.rcCaret.bottom};
            ClientToScreen(gti.hwndCaret, &a);
            ClientToScreen(gti.hwndCaret, &b);
            out.left = a.x;
            out.top = a.y;
            out.right = b.x;
            out.bottom = b.y;
            return true;
        }
        return false;
    }

    void ShowListWindow(ITfContext* pic, const std::vector<std::wstring>& items, int sel, const wchar_t* header,
                        ListKind kind) {
        RECT anchor = {};
        if (GetAnchorRect(pic, anchor)) {
            lastAnchor_ = anchor;
            haveAnchor_ = true;
        } else if (haveAnchor_) {
            anchor = lastAnchor_;
        } else {
            POINT p = {};
            GetCursorPos(&p);
            anchor.left = anchor.right = p.x;
            anchor.top = p.y;
            anchor.bottom = p.y + 20;
        }
        listKind_ = kind;
        UiSync(pic, items, sel);
        if (uiShowOwn_) cw_.Show(items, sel, header, anchor, kRowsPerPage);
        else cw_.Hide();
    }

    // ITfUIElementMgr への通知。BeginUIElement が bShow=FALSE を返したら自前ウィンドウは出さない。
    void UiSync(ITfContext* pic, const std::vector<std::wstring>& items, int sel) {
        if (!tm_) {
            uiShowOwn_ = true;
            return;
        }
        ITfDocumentMgr* dm = nullptr;
        ITfContext* ctx = compCtx_ ? compCtx_ : pic;
        if (ctx) ctx->GetDocumentMgr(&dm);
        ITfUIElementMgr* mgr = nullptr;
        if (FAILED(tm_->QueryInterface(__uuidof(ITfUIElementMgr), reinterpret_cast<void**>(&mgr))) || !mgr) {
            if (dm) dm->Release();
            uiShowOwn_ = true;
            return;
        }
        if (!uiElem_) {
            CandUIElement* e = new (std::nothrow) CandUIElement();
            if (e) {
                e->Set(items, sel, dm);
                BOOL show = TRUE;
                DWORD id = TF_INVALID_UIELEMENTID;
                if (SUCCEEDED(mgr->BeginUIElement(e, &show, &id))) {
                    uiElem_ = e;
                    uiId_ = id;
                    uiShowOwn_ = (show != FALSE);
                    e->SetOnShow([this](bool b) {
                        uiShowOwn_ = b;
                        if (b) cw_.Resume();
                        else cw_.Hide();
                    });
                } else {
                    e->Release();
                    uiShowOwn_ = true;
                }
            } else {
                uiShowOwn_ = true;
            }
        } else {
            uiElem_->Set(items, sel, dm);
            mgr->UpdateUIElement(uiId_);
        }
        mgr->Release();
        if (dm) dm->Release();
    }

    void UiEnd() {
        if (uiElem_) {
            ITfUIElementMgr* mgr = nullptr;
            if (tm_ && uiId_ != TF_INVALID_UIELEMENTID &&
                SUCCEEDED(tm_->QueryInterface(__uuidof(ITfUIElementMgr), reinterpret_cast<void**>(&mgr))) && mgr) {
                mgr->EndUIElement(uiId_);
                mgr->Release();
            }
            uiElem_->Detach();
            uiElem_->Release();
            uiElem_ = nullptr;
        }
        uiId_ = TF_INVALID_UIELEMENTID;
        uiShowOwn_ = true;
    }

    // 候補 / 予測ウィンドウと関連状態をすべて閉じる (合成文字列には触らない)
    void HideCandidates() {
        cw_.Hide();
        UiEnd();
        candOpen_ = false;
        predFocus_ = false;
        listKind_ = ListKind::None;
    }

    void OnCandidateClick(int idx) {
        try {
            if (!comp_ || !compCtx_) return;
            if (listKind_ == ListKind::Conv && candOpen_ && segMode_) {  // 文節の候補をクリック: 適用してウィンドウを閉じる
                if (!PickSegCandidate(compCtx_, idx)) ForceDropComposition();
                return;
            }
            if (listKind_ == ListKind::Conv && candOpen_) {
                if (idx < 0 || idx >= static_cast<int>(cands_.size())) return;
                candSel_ = idx;
                convText_ = cands_[idx];
            } else if (listKind_ == ListKind::Pred && mode_ == Mode::Reading) {
                if (idx < 0 || idx >= static_cast<int>(pred_.size())) return;
                predSel_ = idx;
                predFocus_ = true;
            } else {
                return;
            }
            ITfContext* ctx = compCtx_;
            ctx->AddRef();
            CommitCurrent(ctx);
            ForceDropComposition();
            ctx->Release();
        } catch (...) {
        }
    }

    // InputScope が IS_PASSWORD なら true (パスワード欄では合成も予測もしない)
    bool IsPasswordContext(ITfContext* pic) {
        if (!pic || tid_ == TF_CLIENTID_NULL) return false;
        const DWORD now = GetTickCount();
        if (pwCtx_ == pic && now - pwTick_ < 300) return pwCached_;
        auto res = std::make_shared<bool>(false);
        ComRef<ITfContext> x(pic);
        FuncEditSession* s = new (std::nothrow) FuncEditSession([x, res](TfEditCookie ec) -> HRESULT {
            ITfContext* c = x.get();
            TF_SELECTION sel = {};
            ULONG n = 0;
            if (FAILED(c->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &n)) || n == 0 || !sel.range) return S_OK;
            ITfProperty* prop = nullptr;
            if (SUCCEEDED(c->GetProperty(kPropInputScope, &prop)) && prop) {
                VARIANT v;
                VariantInit(&v);
                if (SUCCEEDED(prop->GetValue(ec, sel.range, &v)) && v.vt == VT_UNKNOWN && v.punkVal) {
                    ITfInputScope* is = nullptr;
                    if (SUCCEEDED(v.punkVal->QueryInterface(IID_ITfInputScope, reinterpret_cast<void**>(&is))) && is) {
                        InputScope* scopes = nullptr;
                        UINT cnt = 0;
                        if (SUCCEEDED(is->GetInputScopes(&scopes, &cnt)) && scopes) {
                            for (UINT i = 0; i < cnt; ++i)
                                if (scopes[i] == IS_PASSWORD) *res = true;
                            CoTaskMemFree(scopes);
                        }
                        is->Release();
                    }
                }
                VariantClear(&v);
                prop->Release();
            }
            sel.range->Release();
            return S_OK;
        });
        if (s) {
            HRESULT hrs = E_FAIL;
            pic->RequestEditSession(tid_, s, TF_ES_SYNC | TF_ES_READ, &hrs);
            s->Release();
        }
        pwCtx_ = pic;
        pwTick_ = now;
        pwCached_ = *res;
        return pwCached_;
    }

    // カーソル直前の最大 20 文字 (Zenzai の左文脈)。読み取り専用の同期編集セッション。取れなければ空。
    // パスワード欄では呼ばない (合成の開始前に IsPasswordContext で除外済み)。
    std::wstring ReadLeftContext(ITfContext* pic) {
        if (!pic || tid_ == TF_CLIENTID_NULL) return std::wstring();
        auto res = std::make_shared<std::wstring>();
        ComRef<ITfContext> x(pic);
        FuncEditSession* s = new (std::nothrow) FuncEditSession([x, res](TfEditCookie ec) -> HRESULT {
            ITfContext* c = x.get();
            TF_SELECTION sel = {};
            ULONG n = 0;
            if (FAILED(c->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &n)) || n == 0 || !sel.range) return S_OK;
            ITfRange* r = nullptr;
            if (SUCCEEDED(sel.range->Clone(&r)) && r) {
                if (SUCCEEDED(r->Collapse(ec, TF_ANCHOR_START))) {
                    LONG moved = 0;
                    if (SUCCEEDED(r->ShiftStart(ec, -20, &moved, nullptr)) && moved < 0) {
                        wchar_t buf[32] = {};
                        ULONG got = 0;
                        if (SUCCEEDED(r->GetText(ec, 0, buf, 20, &got)) && got > 0 && got <= 20) res->assign(buf, got);
                    }
                }
                r->Release();
            }
            sel.range->Release();
            return S_OK;
        });
        if (s) {
            HRESULT hrs = E_FAIL;
            pic->RequestEditSession(tid_, s, TF_ES_SYNC | TF_ES_READ, &hrs);
            s->Release();
        }
        std::wstring out;
        for (wchar_t ch : *res) {
            if (ch == L'\t') out.push_back(L' ');
            else if (ch >= 0x20) out.push_back(ch);
        }
        return out;
    }

    // 現在表示中の文字列を確定する
    bool CommitCurrent(ITfContext* pic) {
        std::wstring text;
        if (predFocus_ && predSel_ >= 0 && predSel_ < static_cast<int>(pred_.size())) {
            text = pred_[predSel_];
            // 打ち終わりで Qwenese 化する設定なら、予測から選んだ漢字の候補も確定時に Qwenese 化する
            // (ひらがな・カタカナの候補はユーザーがかなを選んだのでそのまま)
            if (qwOnCommit_ && liveEnabled_ && !rs_.kana.empty() && text == liveKanji_) {
                ComputeLive(rs_.kana, 1500, 500, true);
                if (!liveText_.empty()) text = liveText_;
            }
        } else if (mode_ == Mode::Converted) {
            text = convText_;
        } else {
            RomajiFlush(rs_);
            text = rs_.kana;
            if (liveEnabled_ && !liveSuppressed_ && !rs_.kana.empty() && qwOnCommit_) {
                // 打ち終わり: ここで一度だけ Qwenese 化 (Zenzai も待つ)。間に合わなければ漢字のまま確定。
                ComputeLive(rs_.kana, 1500, 500, true);
                text = liveText_;
            } else if (liveEnabled_ && !liveSuppressed_ && !rs_.kana.empty()) {  // 表示中のライブ変換結果を確定
                if (liveKana_ != rs_.kana) ComputeLive(rs_.kana, kLiveTimeoutMs);
                else if (liveSrv_ && liveRes_.zenzPending) ComputeLive(rs_.kana, 400, 300);  // Zenzai が間に合っていなかった: 確定前にもう一度
                text = liveText_;
            }
        }
        ComRef<ITfComposition> c(comp_);
        ComRef<ITfContext> x(compCtx_);
        return DoEdit(pic, [c, x, text](TfEditCookie ec) -> HRESULT {
            return CommitInEditFor(ec, x.get(), c.get(), text);
        });
    }

    bool CancelComposition(ITfContext* pic) {
        return DoEdit(pic, [this](TfEditCookie ec) -> HRESULT {
            if (!comp_) return S_OK;
            ITfRange* range = nullptr;
            if (SUCCEEDED(comp_->GetRange(&range)) && range) {
                range->SetText(ec, 0, L"", 0);
                range->Release();
            }
            comp_->EndComposition(ec);
            return S_OK;
        });
    }

    bool ShowText(ITfContext* pic, const std::wstring& text, TfGuidAtom atom) {
        if (text.empty()) {
            bool ok = CancelComposition(pic);
            ForceDropComposition();
            return ok;
        }
        return DoEdit(pic, [this, pic, text, atom](TfEditCookie ec) -> HRESULT {
            return SetCompositionInEdit(ec, pic, text, atom);
        });
    }

    bool DoEdit(ITfContext* pic, std::function<HRESULT(TfEditCookie)> fn) {
        ITfContext* ctx = compCtx_ ? compCtx_ : pic;
        if (!ctx || tid_ == TF_CLIENTID_NULL) return false;
        FuncEditSession* s = new (std::nothrow) FuncEditSession(std::move(fn));
        if (!s) return false;
        HRESULT hrSession = E_FAIL;
        HRESULT hr = ctx->RequestEditSession(tid_, s, TF_ES_SYNC | TF_ES_READWRITE, &hrSession);
        if (SUCCEEDED(hr) && hrSession == TF_E_SYNCHRONOUS) {
            hr = ctx->RequestEditSession(tid_, s, TF_ES_ASYNC | TF_ES_READWRITE, &hrSession);
            hrSession = S_OK;
        }
        s->Release();
        return SUCCEEDED(hr) && SUCCEEDED(hrSession);
    }

    HRESULT SetCompositionInEdit(TfEditCookie ec, ITfContext* pic, const std::wstring& text, TfGuidAtom atom,
                                 const std::vector<AttrPart>* parts = nullptr) {
        ITfRange* range = nullptr;
        HRESULT hr;
        if (!comp_) {
            ITfInsertAtSelection* ias = nullptr;
            hr = pic->QueryInterface(__uuidof(ITfInsertAtSelection), reinterpret_cast<void**>(&ias));
            if (FAILED(hr) || !ias) return FAILED(hr) ? hr : E_FAIL;
            hr = ias->InsertTextAtSelection(ec, TF_IAS_QUERYONLY, nullptr, 0, &range);
            ias->Release();
            if (FAILED(hr) || !range) return FAILED(hr) ? hr : E_FAIL;
            ITfContextComposition* cc = nullptr;
            hr = pic->QueryInterface(__uuidof(ITfContextComposition), reinterpret_cast<void**>(&cc));
            if (SUCCEEDED(hr) && cc) {
                ITfComposition* c = nullptr;
                hr = cc->StartComposition(ec, range, static_cast<ITfCompositionSink*>(this), &c);
                cc->Release();
                if (SUCCEEDED(hr) && c) {
                    comp_ = c;
                    compCtx_ = pic;
                    compCtx_->AddRef();
                }
            }
            range->Release();
            range = nullptr;
            if (!comp_) return FAILED(hr) ? hr : E_FAIL;
        }
        hr = comp_->GetRange(&range);
        if (FAILED(hr) || !range) return FAILED(hr) ? hr : E_FAIL;
        hr = range->SetText(ec, 0, text.c_str(), static_cast<LONG>(text.size()));
        if (SUCCEEDED(hr)) {
            if (parts && !parts->empty()) {
                ClearDisplayAttr(ec, compCtx_, range);
                const LONG total = static_cast<LONG>(text.size());
                for (const AttrPart& p : *parts) {
                    if (p.len <= 0 || p.off < 0 || p.off + p.len > total) continue;
                    ITfRange* sub = nullptr;
                    if (FAILED(range->Clone(&sub)) || !sub) continue;
                    LONG moved = 0;
                    bool okSub = SUCCEEDED(sub->ShiftStart(ec, p.off, &moved, nullptr));
                    if (okSub) okSub = SUCCEEDED(sub->ShiftEnd(ec, -(total - p.off - p.len), &moved, nullptr));
                    if (okSub) SetDisplayAttr(ec, compCtx_, sub, p.atom);
                    sub->Release();
                }
            } else {
                SetDisplayAttr(ec, compCtx_, range, atom);
            }
            MoveSelectionToEnd(ec, compCtx_, range);
        }
        range->Release();
        return hr;
    }

    // composition / context を引数で受ける (非同期編集セッションや ForceDropComposition 後でも安全に確定できる)
    static HRESULT CommitInEditFor(TfEditCookie ec, ITfContext* ctx, ITfComposition* comp, const std::wstring& text) {
        if (!comp) return S_OK;
        if (text.empty()) {
            ITfRange* r = nullptr;
            if (SUCCEEDED(comp->GetRange(&r)) && r) {
                r->SetText(ec, 0, L"", 0);
                r->Release();
            }
            comp->EndComposition(ec);
            return S_OK;
        }
        ITfRange* range = nullptr;
        HRESULT hr = comp->GetRange(&range);
        if (FAILED(hr) || !range) return FAILED(hr) ? hr : E_FAIL;
        hr = range->SetText(ec, 0, text.c_str(), static_cast<LONG>(text.size()));
        if (SUCCEEDED(hr)) {
            ClearDisplayAttr(ec, ctx, range);
            MoveSelectionToEnd(ec, ctx, range);
        }
        range->Release();
        comp->EndComposition(ec);
        return hr;
    }

    static void SetDisplayAttr(TfEditCookie ec, ITfContext* ctx, ITfRange* range, TfGuidAtom atom) {
        if (!ctx || atom == TF_INVALID_GUIDATOM) return;
        ITfProperty* prop = nullptr;
        if (SUCCEEDED(ctx->GetProperty(GUID_PROP_ATTRIBUTE, &prop)) && prop) {
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_I4;
            v.lVal = static_cast<LONG>(atom);
            prop->SetValue(ec, range, &v);
            prop->Release();
        }
    }
    static void ClearDisplayAttr(TfEditCookie ec, ITfContext* ctx, ITfRange* range) {
        if (!ctx) return;
        ITfProperty* prop = nullptr;
        if (SUCCEEDED(ctx->GetProperty(GUID_PROP_ATTRIBUTE, &prop)) && prop) {
            prop->Clear(ec, range);
            prop->Release();
        }
    }
    static void MoveSelectionToEnd(TfEditCookie ec, ITfContext* ctx, ITfRange* range) {
        if (!ctx) return;
        ITfRange* end = nullptr;
        if (SUCCEEDED(range->Clone(&end)) && end) {
            end->Collapse(ec, TF_ANCHOR_END);
            TF_SELECTION sel = {};
            sel.range = end;
            sel.style.ase = TF_AE_NONE;
            sel.style.fInterimChar = FALSE;
            ctx->SetSelection(ec, 1, &sel);
            end->Release();
        }
    }

    void ResetState() {
        mode_ = Mode::Idle;
        rs_.clear();
        reading_.clear();
        kanji_.clear();
        convText_.clear();
        fixedKana_ = false;
        qwOk_ = false;
        liveKana_.clear();
        liveKanji_.clear();
        liveText_.clear();
        liveQwOk_ = false;
        liveSuppressed_ = false;
        liveMs_ = 0;
        convBase_.clear();
        cands_.clear();
        ClearSegments();
        liveSrv_ = false;
        liveRes_ = ConvResult();
        PipeSetContext(std::wstring());
        pred_.clear();
        predReading_.clear();
        haveAnchor_ = false;
        HideCandidates();
    }

    // composition オブジェクトと入力状態を破棄する (テキスト自体は触らない)
    void ForceDropComposition() {
        if (comp_) {
            comp_->Release();
            comp_ = nullptr;
        }
        if (compCtx_) {
            compCtx_->Release();
            compCtx_ = nullptr;
        }
        ResetState();
    }

    LONG ref_ = 1;
    ITfThreadMgr* tm_ = nullptr;
    TfClientId tid_ = TF_CLIENTID_NULL;
    DWORD tmCookie_ = TF_INVALID_COOKIE;
    DWORD compCookie_ = TF_INVALID_COOKIE;
    bool keySinkAdvised_ = false;
    bool open_ = true;
    TfGuidAtom atomReading_ = TF_INVALID_GUIDATOM;
    TfGuidAtom atomConverted_ = TF_INVALID_GUIDATOM;
    TfGuidAtom atomFocused_ = TF_INVALID_GUIDATOM;

    ITfComposition* comp_ = nullptr;
    ITfContext* compCtx_ = nullptr;

    Mode mode_ = Mode::Idle;
    RomajiState rs_;
    std::wstring reading_;   // 変換対象の読み (ひらがな)
    std::wstring kanji_;     // IFELanguage の結果 (Qwenese 変換の入力)
    std::wstring convText_;  // 表示中の変換結果
    bool fixedKana_ = false; // F6/F7 による固定表示
    IfeConverter ife_;

    // 候補 / 予測
    CandidateWindow cw_;
    CandUIElement* uiElem_ = nullptr;
    DWORD uiId_ = TF_INVALID_UIELEMENTID;
    bool uiShowOwn_ = true;  // false = アプリが候補 UI を描画する (bShow=FALSE)
    ListKind listKind_ = ListKind::None;
    bool qwOk_ = false;      // convText_ が Qwenese 結果か
    std::wstring convBase_;  // 候補ウィンドウを開く前の表示 (Esc で戻す)
    bool candOpen_ = false;
    std::vector<std::wstring> cands_;
    int candSel_ = 0;
    // 文節 (サーバーの Viterbi 変換の結果)
    bool segMode_ = false;              // Converted が文節表示のとき true (false = F6/F7 またはフォールバックの全体表示)
    std::vector<SegState> segs_;
    std::vector<int> cuts_;             // 文節の境界 (読みの内側)
    int segFocus_ = 0;
    std::wstring segBaseText_;          // 候補ウィンドウを開く前のフォーカス文節のテキスト (Esc で戻す)
    int anchorOff_ = 0, anchorLen_ = 0; // 候補ウィンドウの基準にするフォーカス文節の範囲 (合成文字列内)
    bool liveSrv_ = false;              // live* がサーバーの変換結果 (liveRes_) か
    ConvResult liveRes_;
    // ライブ変換
    bool liveEnabled_ = true;
    bool liveSuppressed_ = false;  // Esc で素のかな表示にしている間 true (次の入力で解除)
    uint32_t liveSeed_ = 0;        // 合成ごとに固定
    int liveStrength_ = 80;
    std::wstring liveKana_;        // live* を計算した読み
    std::wstring liveKanji_;       // その IFELanguage 結果 (失敗時は読み)
    std::wstring liveText_;        // 表示するテキスト (Qwenese / 漢字 / かな)
    bool liveQwOk_ = false;
    bool qwOnCommit_ = true;  // 打ち終わり (Enter) で Qwenese 化する
    DWORD liveMs_ = 0;             // Qwenese 呼び出しにかかった時間
    DWORD keyTick_ = 0;            // 現在のキー処理の開始時刻
    bool predEnabled_ = true;
    bool predFocus_ = false;
    std::vector<std::wstring> pred_;
    std::wstring predReading_;
    int predSel_ = 0;
    UINT navVk_ = 0;
    bool navShift_ = false;
    RECT lastAnchor_ = {};
    bool haveAnchor_ = false;
    ITfContext* pwCtx_ = nullptr;  // InputScope 判定のキャッシュ (比較専用。参照は持たない)
    DWORD pwTick_ = 0;
    bool pwCached_ = false;
};

// ---------------------------------------------------------------------------
// クラスファクトリ / DLL エクスポート
// ---------------------------------------------------------------------------
class ClassFactory : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_INVALIDARG;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        GUARD_BEGIN
        if (!ppv) return E_INVALIDARG;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        TextService* ts = new (std::nothrow) TextService();
        if (!ts) return E_OUTOFMEMORY;
        HRESULT hr = ts->QueryInterface(riid, ppv);
        ts->Release();
        return hr;
        GUARD_END(E_FAIL)
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&g_dllRefs);
        else InterlockedDecrement(&g_dllRefs);
        return S_OK;
    }

private:
    LONG ref_ = 1;
};

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hInst = hInst;
        CandidateWindow::SetModule(hInst);
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() { return g_dllRefs == 0 ? S_OK : S_FALSE; }

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    GUARD_BEGIN
    if (!ppv) return E_INVALIDARG;
    *ppv = nullptr;
    if (!IsEqualCLSID(rclsid, CLSID_QwentyTextService)) return CLASS_E_CLASSNOTAVAILABLE;
    ClassFactory* f = new (std::nothrow) ClassFactory();
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
    GUARD_END(E_FAIL)
}

// ---------------------------------------------------------------------------
// 登録 / 解除
// ---------------------------------------------------------------------------
static std::wstring GuidToString(const GUID& g) {
    wchar_t buf[64] = {0};
    StringFromGUID2(g, buf, 64);
    return buf;
}

static const GUID* const kCategories[] = {
    &GUID_TFCAT_TIP_KEYBOARD,
    &GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
    &kCatImmersiveSupport,
    &kCatSystraySupport,
    &kCatUIElementEnabled,
};

STDAPI DllRegisterServer() {
    GUARD_BEGIN
    wchar_t path[MAX_PATH * 2] = {0};
    DWORD n = GetModuleFileNameW(g_hInst, path, static_cast<DWORD>(sizeof(path) / sizeof(path[0])));
    if (n == 0 || n >= sizeof(path) / sizeof(path[0])) return E_FAIL;

    std::wstring clsid = GuidToString(CLSID_QwentyTextService);
    std::wstring keyPath = L"SOFTWARE\\Classes\\CLSID\\" + clsid;
    HKEY hk = nullptr;
    LSTATUS r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, keyPath.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr);
    if (r != ERROR_SUCCESS) return SELFREG_E_CLASS;
    const wchar_t* name = QWENTY_TIP_NAME;
    RegSetValueExW(hk, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(name),
                   static_cast<DWORD>((wcslen(name) + 1) * sizeof(wchar_t)));
    HKEY hk2 = nullptr;
    r = RegCreateKeyExW(hk, L"InprocServer32", 0, nullptr, 0, KEY_WRITE, nullptr, &hk2, nullptr);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS) return SELFREG_E_CLASS;
    RegSetValueExW(hk2, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(path),
                   static_cast<DWORD>((wcslen(path) + 1) * sizeof(wchar_t)));
    const wchar_t* tm = L"Apartment";
    RegSetValueExW(hk2, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE*>(tm),
                   static_cast<DWORD>((wcslen(tm) + 1) * sizeof(wchar_t)));
    RegCloseKey(hk2);

    HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool coInit = SUCCEEDED(coHr);
    HRESULT result = S_OK;

    ITfInputProcessorProfileMgr* pm = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(ITfInputProcessorProfileMgr), reinterpret_cast<void**>(&pm));
    if (SUCCEEDED(hr) && pm) {
        hr = pm->RegisterProfile(CLSID_QwentyTextService, QWENTY_LANGID, GUID_QwentyProfile, QWENTY_TIP_NAME,
                                 static_cast<ULONG>(wcslen(QWENTY_TIP_NAME)), path, static_cast<ULONG>(wcslen(path)),
                                 static_cast<ULONG>(-IDI_QWENTY), nullptr, 0, TRUE, 0);
        pm->Release();
    }
    if (FAILED(hr)) result = hr;

    if (SUCCEEDED(result)) {
        ITfCategoryMgr* cat = nullptr;
        hr = CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, __uuidof(ITfCategoryMgr),
                              reinterpret_cast<void**>(&cat));
        if (SUCCEEDED(hr) && cat) {
            for (const GUID* g : kCategories) {
                hr = cat->RegisterCategory(CLSID_QwentyTextService, *g, CLSID_QwentyTextService);
                if (FAILED(hr)) result = hr;
            }
            cat->Release();
        } else {
            result = FAILED(hr) ? hr : E_FAIL;
        }
    }
    if (coInit) CoUninitialize();
    return result;
    GUARD_END(E_FAIL)
}

STDAPI DllUnregisterServer() {
    GUARD_BEGIN
    HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool coInit = SUCCEEDED(coHr);

    ITfCategoryMgr* cat = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, __uuidof(ITfCategoryMgr),
                                   reinterpret_cast<void**>(&cat))) &&
        cat) {
        for (const GUID* g : kCategories) cat->UnregisterCategory(CLSID_QwentyTextService, *g, CLSID_QwentyTextService);
        cat->Release();
    }
    ITfInputProcessorProfileMgr* pm = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                   __uuidof(ITfInputProcessorProfileMgr), reinterpret_cast<void**>(&pm))) &&
        pm) {
        pm->UnregisterProfile(CLSID_QwentyTextService, QWENTY_LANGID, GUID_QwentyProfile, 0);
        pm->Release();
    }
    std::wstring keyPath = L"SOFTWARE\\Classes\\CLSID\\" + GuidToString(CLSID_QwentyTextService);
    SHDeleteKeyW(HKEY_LOCAL_MACHINE, keyPath.c_str());
    if (coInit) CoUninitialize();
    return S_OK;
    GUARD_END(E_FAIL)
}


