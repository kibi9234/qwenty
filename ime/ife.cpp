#include "ife.h"
#include <windows.h>
#include <objbase.h>
#include <initguid.h>  // msime.h の DEFINE_GUID (IID_IFELanguage) をこの翻訳単位で実体化する
#include <msime.h>

namespace qwenty {

bool IfeConverter::EnsureOpen() {
    if (ife_) return true;
    if (failed_ && GetTickCount() - failTick_ < 10000) return false;  // 10 秒は再試行しない
    CLSID clsid;
    HRESULT hr = CLSIDFromProgID(L"MSIME.Japan", &clsid);
    if (SUCCEEDED(hr)) {
        IFELanguage* p = nullptr;
        hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_IFELanguage, reinterpret_cast<void**>(&p));
        if (SUCCEEDED(hr) && p) {
            hr = p->Open();
            if (SUCCEEDED(hr)) {
                ife_ = p;
                failed_ = false;
                return true;
            }
            p->Release();
        }
    }
    failed_ = true;
    failTick_ = GetTickCount();
    return false;
}

void IfeConverter::Release() {
    if (ife_) {
        ife_->Close();
        ife_->Release();
        ife_ = nullptr;
    }
}

bool IfeConverter::Convert(const std::wstring& reading, std::wstring& out) {
    if (reading.empty() || reading.size() > 4000) return false;
    if (!EnsureOpen()) return false;
    MORRSLT* res = nullptr;
    DWORD mode = FELANG_CMODE_HIRAGANAOUT | FELANG_CMODE_PRECONV | FELANG_CMODE_PHRASEPREDICT;
    HRESULT hr = ife_->GetJMorphResult(FELANG_REQ_CONV, mode, static_cast<INT>(reading.size()), reading.c_str(),
                                       nullptr, &res);
    if (FAILED(hr) || !res) return false;
    bool ok = false;
    if (res->pwchOutput && res->cchOutput > 0) {
        out.assign(res->pwchOutput, res->cchOutput);
        ok = true;
    }
    CoTaskMemFree(res);
    return ok;
}

}  // namespace qwenty

