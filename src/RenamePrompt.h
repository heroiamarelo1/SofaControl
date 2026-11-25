#pragma once

// Small top-most text box used by the launcher to name sections, folders and
// tiles. SofaControl's on-screen keyboard types into its edit control;
// ControllerWindow confirms with START and cancels with X.

#include <Windows.h>

#include <functional>
#include <string>

class RenamePrompt {
public:
    using DoneHandler = std::function<void(const std::wstring& text)>;

    bool Initialize(HINSTANCE instance);
    ~RenamePrompt();

    // Shows the prompt near the top of the given monitor rectangle. Enter/Esc on a
    // physical keyboard also save/cancel.
    void Open(const std::wstring& title, const std::wstring& initial, const RECT& monitor, DoneHandler onDone,
              const std::wstring& hint = L"START  save     X  cancel");
    void Confirm();
    void Cancel();

    bool IsOpen() const { return isOpen_; }
    HWND WindowHandle() const { return hwnd_; }
    HWND EditHandle() const { return edit_; }

private:
    static constexpr int kWidth = 560;
    static constexpr int kHeight = 116;

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK EditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                     UINT_PTR id, DWORD_PTR data);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void Hide();

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND edit_ = nullptr;
    HFONT titleFont_ = nullptr;
    HFONT editFont_ = nullptr;
    HBRUSH bgBrush_ = nullptr;
    HBRUSH editBrush_ = nullptr;
    bool isOpen_ = false;
    std::wstring title_;
    std::wstring hint_;
    DoneHandler onDone_;
};
