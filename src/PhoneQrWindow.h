#pragma once

// Pop-up with the QR code (and address) the phone scans to open the remote.
// Closes on click, Esc, right click (B in mouse mode) or once a phone connects.

#include <Windows.h>

#include <string>
#include <vector>

class PhoneQrWindow {
public:
    bool Initialize(HINSTANCE instance);
    ~PhoneQrWindow();

    void Show(const std::wstring& url);
    void Close();
    bool IsOpen() const { return hwnd_ != nullptr && IsWindowVisible(hwnd_); }

private:
    static constexpr int kWidth = 560;
    static constexpr int kHeight = 760;

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void Paint(HDC dc, const RECT& client) const;

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HFONT titleFont_ = nullptr;
    HFONT textFont_ = nullptr;
    HFONT smallFont_ = nullptr;
    std::wstring url_;
    int qrSize_ = 0;
    std::vector<bool> qrModules_;  // qrSize_ x qrSize_, row-major
};
