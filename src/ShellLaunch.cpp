#include "ShellLaunch.h"

#include <Windows.h>
#include <exdisp.h>
#include <servprov.h>
#include <shellapi.h>
#include <shldisp.h>
#include <shlguid.h>
#include <shlobj.h>
#include <wrl/client.h>

// Note: shellapi.h maps ShellExecute -> ShellExecuteW before shldisp.h declares
// IShellDispatch2, so the method call below is renamed consistently with it.

using Microsoft::WRL::ComPtr;

namespace {

struct ComScope {
    HRESULT hr;
    ComScope() : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ComScope() {
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    }
};

struct VariantHolder {
    VARIANT v;
    VariantHolder() { VariantInit(&v); }
    explicit VariantHolder(const std::wstring& text) {
        VariantInit(&v);
        if (!text.empty()) {
            v.vt = VT_BSTR;
            v.bstrVal = SysAllocString(text.c_str());
        }
    }
    ~VariantHolder() { VariantClear(&v); }
    VariantHolder(const VariantHolder&) = delete;
    VariantHolder& operator=(const VariantHolder&) = delete;
};

// Walks Explorer's desktop window to its IShellDispatch2 automation object.
bool GetDesktopShellDispatch(ComPtr<IShellDispatch2>& out) {
    ComPtr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows)))) {
        return false;
    }

    VariantHolder empty;
    long desktopHwnd = 0;
    ComPtr<IDispatch> dispatch;
    if (windows->FindWindowSW(&empty.v, &empty.v, SWC_DESKTOP, &desktopHwnd,
                              SWFO_NEEDDISPATCH, &dispatch) != S_OK || !dispatch) {
        return false;
    }

    ComPtr<IServiceProvider> provider;
    if (FAILED(dispatch.As(&provider))) {
        return false;
    }
    ComPtr<IShellBrowser> browser;
    if (FAILED(provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser)))) {
        return false;
    }
    ComPtr<IShellView> view;
    if (FAILED(browser->QueryActiveShellView(&view))) {
        return false;
    }
    ComPtr<IDispatch> background;
    if (FAILED(view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&background)))) {
        return false;
    }
    ComPtr<IShellFolderViewDual> folderView;
    if (FAILED(background.As(&folderView))) {
        return false;
    }
    ComPtr<IDispatch> application;
    if (FAILED(folderView->get_Application(&application))) {
        return false;
    }
    return SUCCEEDED(application.As(&out));
}

}  // namespace

bool ShellLaunch::LaunchAsDesktopUser(const std::wstring& file,
                                      const std::wstring& args,
                                      const std::wstring& workingDir) {
    if (file.empty()) {
        return false;
    }

    ComScope com;
    ComPtr<IShellDispatch2> shell;
    if (GetDesktopShellDispatch(shell)) {
        BSTR fileBstr = SysAllocString(file.c_str());
        VariantHolder vArgs(args);
        VariantHolder vDir(workingDir);
        VariantHolder vOperation(L"open");
        VariantHolder vShow;
        vShow.v.vt = VT_I4;
        vShow.v.lVal = SW_SHOWNORMAL;
        const HRESULT hr = shell->ShellExecute(fileBstr, vArgs.v, vDir.v, vOperation.v, vShow.v);
        SysFreeString(fileBstr);
        if (SUCCEEDED(hr)) {
            return true;
        }
    }

    const HINSTANCE result = ShellExecuteW(
        nullptr, L"open", file.c_str(),
        args.empty() ? nullptr : args.c_str(),
        workingDir.empty() ? nullptr : workingDir.c_str(),
        SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}
