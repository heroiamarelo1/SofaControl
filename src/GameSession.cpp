#include "GameSession.h"

#include <TlHelp32.h>
#include <dwmapi.h>

#include <algorithm>
#include <cwctype>
#include <map>

void GameSession::Start(const std::wstring& watchFolder) {
    folder_ = watchFolder;
    active_ = !folder_.empty();
    seen_ = false;
    startMs_ = GetTickCount64();
    lastSeenMs_ = 0;
    lastPollMs_ = 0;
}

void GameSession::Stop() {
    active_ = false;
    folder_.clear();
}

bool GameSession::Poll() {
    if (!active_) {
        return false;
    }
    const ULONGLONG now = GetTickCount64();
    if (now - lastPollMs_ < kPollIntervalMs) {
        return false;
    }
    lastPollMs_ = now;

    if (AnyProcessInFolder()) {
        seen_ = true;
        lastSeenMs_ = now;
        return false;
    }
    if (seen_ && now - lastSeenMs_ >= kGoneGraceMs) {
        Stop();
        return true;  // the game closed
    }
    if (!seen_ && now - startMs_ >= kStartTimeoutMs) {
        Stop();  // never found it (unknown folder layout): leave the mode alone
    }
    return false;
}

bool GameSession::AnyProcessInFolder() const {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return true;  // can't tell: assume still running
    }
    bool found = false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok && !found; ok = Process32NextW(snapshot, &entry)) {
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        if (!process) {
            continue;
        }
        wchar_t path[MAX_PATH * 2]{};
        DWORD length = ARRAYSIZE(path);
        if (QueryFullProcessImageNameW(process, 0, path, &length)) {
            std::wstring lower(path, length);
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            found = lower.compare(0, folder_.size(), folder_) == 0;
        }
        CloseHandle(process);
    }
    CloseHandle(snapshot);
    return found;
}

// ---------------------------------------------------------------------------
// AppWindowSession
// ---------------------------------------------------------------------------

namespace {

struct WindowScan {
    std::wstring folder;
    DWORD selfPid = 0;
    std::map<DWORD, bool> pidMatches;  // process path lookups, once per scan
    std::vector<HWND> windows;
};

BOOL CALLBACK CollectAppWindow(HWND hwnd, LPARAM lParam) {
    auto* scan = reinterpret_cast<WindowScan*>(lParam);
    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != nullptr ||
        (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) || GetWindowTextLengthW(hwnd) == 0) {
        return TRUE;  // only real app windows (what Alt+Tab would show)
    }
    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return TRUE;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == scan->selfPid) {
        return TRUE;
    }
    auto found = scan->pidMatches.find(pid);
    if (found == scan->pidMatches.end()) {
        bool matches = false;
        if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            wchar_t path[MAX_PATH * 2]{};
            DWORD length = ARRAYSIZE(path);
            if (QueryFullProcessImageNameW(process, 0, path, &length)) {
                std::wstring lower(path, length);
                std::transform(lower.begin(), lower.end(), lower.begin(),
                               [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
                matches = lower.compare(0, scan->folder.size(), scan->folder) == 0;
            }
            CloseHandle(process);
        }
        found = scan->pidMatches.emplace(pid, matches).first;
    }
    if (found->second) {
        scan->windows.push_back(hwnd);
    }
    return TRUE;
}

// Brings a window of another process to the front despite Windows' focus lock.
void BringToFront(HWND hwnd) {
    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    if (GetForegroundWindow() == hwnd) {
        return;
    }
    if (SetForegroundWindow(hwnd) && GetForegroundWindow() == hwnd) {
        return;
    }
    // Borrow the current foreground thread's input state for a moment.
    HWND foreground = GetForegroundWindow();
    const DWORD foregroundThread = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD ourThread = GetCurrentThreadId();
    const bool attached = foregroundThread != 0 && foregroundThread != ourThread &&
                          AttachThreadInput(ourThread, foregroundThread, TRUE);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    if (attached) {
        AttachThreadInput(ourThread, foregroundThread, FALSE);
    }
}

}  // namespace

std::vector<HWND> AppWindowSession::AppWindows() const {
    WindowScan scan;
    scan.folder = folder_;
    scan.selfPid = GetCurrentProcessId();
    EnumWindows(CollectAppWindow, reinterpret_cast<LPARAM>(&scan));
    return scan.windows;
}

void AppWindowSession::Start(const std::wstring& appFolder, bool focusOnly) {
    folder_ = appFolder;
    active_ = !folder_.empty();
    seen_ = false;
    focusOnly_ = focusOnly;
    focused_ = false;
    tracked_.clear();
    baseline_.clear();
    if (active_) {
        for (HWND hwnd : AppWindows()) {
            baseline_.insert(hwnd);  // already open before we launched: not ours
        }
    }
    startMs_ = GetTickCount64();
    lastAliveMs_ = startMs_;
    lastPollMs_ = 0;
}

void AppWindowSession::Stop() {
    active_ = false;
    folder_.clear();
    baseline_.clear();
    tracked_.clear();
}

bool AppWindowSession::Poll() {
    if (!active_) {
        return false;
    }
    const ULONGLONG now = GetTickCount64();
    if (now - lastPollMs_ < kPollIntervalMs) {
        return false;
    }
    lastPollMs_ = now;

    bool alive = false;
    for (HWND hwnd : AppWindows()) {
        if (baseline_.count(hwnd) == 0 && tracked_.insert(hwnd).second && !focused_) {
            // The first new window of the app we launched: make sure it's in front.
            focused_ = true;
            BringToFront(hwnd);
            if (focusOnly_) {
                Stop();
                return false;
            }
        }
        if (tracked_.count(hwnd) != 0) {
            alive = true;
        }
    }
    if (alive) {
        seen_ = true;
        lastAliveMs_ = now;
        return false;
    }
    if (seen_ && now - lastAliveMs_ >= kGoneGraceMs) {
        Stop();
        return true;
    }
    if (!seen_ && now - startMs_ >= kStartTimeoutMs) {
        Stop();
    }
    return false;
}
