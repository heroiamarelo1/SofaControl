#include "RenamePrompt.h"

#include <commctrl.h>

namespace {

constexpr wchar_t kClassName[] = L"SofaControlRenamePrompt";
constexpr COLORREF kColBg = RGB(28, 30, 40);
constexpr COLORREF kColEdit = RGB(16, 17, 23);
constexpr COLORREF kColText = RGB(232, 236, 244);
constexpr COLORREF kColDim = RGB(150, 158, 176);
constexpr COLORREF kColBorder = RGB(78, 138, 236);

}  // namespace

RenamePrompt::~RenamePrompt() {
    if (titleFont_) DeleteObject(titleFont_);
    if (editFont_) DeleteObject(editFont_);
    if (bgBrush_) DeleteObject(bgBrush_);
    if (editBrush_) DeleteObject(editBrush_);
}

bool RenamePrompt::Initialize(HINSTANCE instance) {
    instance_ = instance;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    titleFont_ = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    editFont_ = CreateFontW(-24, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    bgBrush_ = CreateSolidBrush(kColBg);
    editBrush_ = CreateSolidBrush(kColEdit);

    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClassName, L"SofaControl Rename",
                            WS_POPUP | WS_BORDER, 0, 0, kWidth, kHeight, nullptr, nullptr, instance, this);
    if (!hwnd_) {
        return false;
    }
    edit_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                            18, 52, kWidth - 36, 40, hwnd_, nullptr, instance, nullptr);
    SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
    SendMessageW(edit_, EM_SETLIMITTEXT, 100, 0);
    SetWindowSubclass(edit_, EditProc, 1, reinterpret_cast<DWORD_PTR>(this));
    return edit_ != nullptr;
}

LRESULT CALLBACK RenamePrompt::EditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                        UINT_PTR /*id*/, DWORD_PTR data) {
    auto* self = reinterpret_cast<RenamePrompt*>(data);
    if (msg == WM_KEYDOWN && (wParam == VK_RETURN || wParam == VK_ESCAPE)) {
        if (wParam == VK_RETURN) {
            self->Confirm();
        } else {
            self->Cancel();
        }
        return 0;
    }
    if (msg == WM_CHAR && (wParam == L'\r' || wParam == 27)) {
        return 0;  // no beep
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void RenamePrompt::Open(const std::wstring& title, const std::wstring& initial, const RECT& monitor,
                        DoneHandler onDone, const std::wstring& hint) {
    if (!hwnd_) {
        return;
    }
    title_ = title;
    hint_ = hint;
    onDone_ = std::move(onDone);
    SetWindowTextW(edit_, initial.c_str());
    SendMessageW(edit_, EM_SETSEL, 0, -1);  // typing replaces the old name

    const int x = monitor.left + ((monitor.right - monitor.left) - kWidth) / 2;
    const int y = monitor.top + (monitor.bottom - monitor.top) / 5;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, kWidth, kHeight, SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    SetFocus(edit_);
    InvalidateRect(hwnd_, nullptr, TRUE);
    isOpen_ = true;
}

void RenamePrompt::Confirm() {
    if (!isOpen_) {
        return;
    }
    wchar_t text[128]{};
    GetWindowTextW(edit_, text, 128);
    std::wstring value = text;
    while (!value.empty() && value.back() == L' ') value.pop_back();
    while (!value.empty() && value.front() == L' ') value.erase(value.begin());

    DoneHandler done = std::move(onDone_);
    Hide();
    if (done && !value.empty()) {
        done(value);
    }
}

void RenamePrompt::Cancel() {
    onDone_ = nullptr;
    Hide();
}

void RenamePrompt::Hide() {
    isOpen_ = false;
    if (hwnd_) {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

LRESULT CALLBACK RenamePrompt::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    RenamePrompt* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = static_cast<RenamePrompt*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<RenamePrompt*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT RenamePrompt::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, bgBrush_);
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        SetBkMode(dc, TRANSPARENT);
        HFONT old = static_cast<HFONT>(SelectObject(dc, titleFont_));
        SetTextColor(dc, kColText);
        RECT titleRect{18, 12, kWidth - 18, 40};
        DrawTextW(dc, title_.c_str(), -1, &titleRect, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        SetTextColor(dc, kColDim);
        DrawTextW(dc, hint_.c_str(), -1, &titleRect, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
        SelectObject(dc, old);

        HBRUSH border = CreateSolidBrush(kColBorder);
        RECT editFrame{16, 50, kWidth - 16, 94};
        FrameRect(dc, &editFrame, border);
        DeleteObject(border);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, kColText);
        SetBkColor(dc, kColEdit);
        return reinterpret_cast<LRESULT>(editBrush_);
    }
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE && edit_) {
            SetFocus(edit_);
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}
