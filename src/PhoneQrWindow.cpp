#include "PhoneQrWindow.h"

#include "../third_party/qrcodegen/qrcodegen.hpp"

namespace {

constexpr wchar_t kClassName[] = L"SofaControlPhoneQr";
constexpr UINT_PTR kAutoCloseTimer = 1;
constexpr UINT kAutoCloseMs = 3 * 60 * 1000;

constexpr COLORREF kColBg = RGB(22, 24, 32);
constexpr COLORREF kColText = RGB(233, 237, 245);
constexpr COLORREF kColDim = RGB(150, 158, 176);
constexpr COLORREF kColAccent = RGB(78, 138, 236);

HFONT MakeFont(int height, int weight) {
    return CreateFontW(height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

}  // namespace

PhoneQrWindow::~PhoneQrWindow() {
    if (titleFont_) DeleteObject(titleFont_);
    if (textFont_) DeleteObject(textFont_);
    if (smallFont_) DeleteObject(smallFont_);
}

bool PhoneQrWindow::Initialize(HINSTANCE instance) {
    instance_ = instance;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    titleFont_ = MakeFont(-30, FW_BOLD);
    textFont_ = MakeFont(-19, FW_NORMAL);
    smallFont_ = MakeFont(-15, FW_NORMAL);
    return true;
}

void PhoneQrWindow::Show(const std::wstring& url) {
    url_ = url;

    // Encode the address (ASCII) as a QR code, medium error correction.
    std::string ascii;
    for (const wchar_t c : url) {
        ascii.push_back(static_cast<char>(c));  // the URL is plain ASCII
    }
    try {
        const qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(ascii.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
        qrSize_ = qr.getSize();
        qrModules_.assign(static_cast<size_t>(qrSize_) * qrSize_, false);
        for (int y = 0; y < qrSize_; ++y) {
            for (int x = 0; x < qrSize_; ++x) {
                qrModules_[static_cast<size_t>(y) * qrSize_ + x] = qr.getModule(x, y);
            }
        }
    } catch (...) {
        qrSize_ = 0;
        qrModules_.clear();
    }

    if (!hwnd_) {
        hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClassName, L"SofaControl phone remote",
                                WS_POPUP | WS_BORDER, 0, 0, kWidth, kHeight, nullptr, nullptr, instance_, this);
        if (!hwnd_) {
            return;
        }
    }
    // Centre on the screen the user is looking at.
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY), &info);
    const RECT& m = info.rcWork;
    const int x = m.left + ((m.right - m.left) - kWidth) / 2;
    const int y = m.top + ((m.bottom - m.top) - kHeight) / 2;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, kWidth, kHeight, SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    InvalidateRect(hwnd_, nullptr, TRUE);
    SetTimer(hwnd_, kAutoCloseTimer, kAutoCloseMs, nullptr);
}

void PhoneQrWindow::Close() {
    if (hwnd_) {
        KillTimer(hwnd_, kAutoCloseTimer);
        ShowWindow(hwnd_, SW_HIDE);
    }
}

LRESULT CALLBACK PhoneQrWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PhoneQrWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = static_cast<PhoneQrWindow*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<PhoneQrWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT PhoneQrWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT client{};
        GetClientRect(hwnd, &client);
        // Double-buffered to avoid flicker.
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
        HGDIOBJ old = SelectObject(mem, bitmap);
        Paint(mem, client);
        BitBlt(dc, 0, 0, client.right, client.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bitmap);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:  // B in mouse mode
    case WM_TIMER:
        Close();
        return 0;
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE || wParam == VK_RETURN) {
            Close();
        }
        return 0;
    case WM_CLOSE:
        Close();
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void PhoneQrWindow::Paint(HDC dc, const RECT& client) const {
    HBRUSH background = CreateSolidBrush(kColBg);
    FillRect(dc, &client, background);
    DeleteObject(background);
    SetBkMode(dc, TRANSPARENT);

    const int margin = 32;
    RECT title{margin, 26, client.right - margin, 70};
    SelectObject(dc, titleFont_);
    SetTextColor(dc, kColText);
    DrawTextW(dc, L"Phone remote", -1, &title, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    RECT subtitle{margin, 70, client.right - margin, 100};
    SelectObject(dc, textFont_);
    SetTextColor(dc, kColDim);
    DrawTextW(dc, L"Type, dictate and use your phone as a touchpad", -1, &subtitle, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    // QR code on a white square (with the 4-module quiet zone scanners need).
    const int boxSize = 400;
    const int boxLeft = (client.right - boxSize) / 2;
    const int boxTop = 118;
    RECT box{boxLeft, boxTop, boxLeft + boxSize, boxTop + boxSize};
    HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
    FillRect(dc, &box, white);
    DeleteObject(white);
    if (qrSize_ > 0) {
        const int total = qrSize_ + 8;
        const int module = boxSize / total;
        const int offset = (boxSize - module * qrSize_) / 2;
        HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
        for (int y = 0; y < qrSize_; ++y) {
            for (int x = 0; x < qrSize_; ++x) {
                if (qrModules_[static_cast<size_t>(y) * qrSize_ + x]) {
                    RECT cell{boxLeft + offset + x * module, boxTop + offset + y * module,
                              boxLeft + offset + (x + 1) * module, boxTop + offset + (y + 1) * module};
                    FillRect(dc, &cell, black);
                }
            }
        }
        DeleteObject(black);
    }

    int y = boxTop + boxSize + 22;
    const wchar_t* steps[] = {
        L"1.  Connect the phone to the same Wi-Fi as this PC",
        L"2.  Scan the code with the phone's camera",
        L"3.  Open the link: text and touchpad are ready",
    };
    SetTextColor(dc, kColText);
    for (const wchar_t* step : steps) {
        RECT line{margin, y, client.right - margin, y + 28};
        DrawTextW(dc, step, -1, &line, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        y += 30;
    }

    SelectObject(dc, smallFont_);
    SetTextColor(dc, kColAccent);
    RECT address{margin, y + 6, client.right - margin, y + 30};
    DrawTextW(dc, url_.c_str(), -1, &address, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    SetTextColor(dc, kColDim);
    RECT note{margin, y + 32, client.right - margin, client.bottom - 12};
    DrawTextW(dc,
              L"Not connecting? In Windows, the Wi-Fi network must be set to Private.\n"
              L"Click or press B to close.",
              -1, &note, DT_LEFT | DT_WORDBREAK);
}
