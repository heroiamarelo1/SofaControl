#pragma once

// Tracks a game launched from the launcher: it has ended once no process runs
// from the game's folder for a few seconds. Handles games that start through a
// small launcher exe which then starts the real game and exits.

#include <Windows.h>

#include <set>
#include <string>
#include <vector>

class GameSession {
public:
    // watchFolder: lower-case path with trailing backslash; empty = can't track.
    void Start(const std::wstring& watchFolder);
    void Stop();
    bool IsActive() const { return active_; }

    // Call often; it only scans processes every couple of seconds. Returns true
    // once, when the game has ended.
    bool Poll();

private:
    static constexpr ULONGLONG kPollIntervalMs = 2000;
    static constexpr ULONGLONG kGoneGraceMs = 5000;      // all processes gone for this long = ended
    static constexpr ULONGLONG kStartTimeoutMs = 120000; // never saw it start: stop watching

    bool AnyProcessInFolder() const;

    std::wstring folder_;
    bool active_ = false;
    bool seen_ = false;
    ULONGLONG startMs_ = 0;
    ULONGLONG lastSeenMs_ = 0;
    ULONGLONG lastPollMs_ = 0;
};

// Tracks an app launched from the launcher by its windows: windows of that app
// that already existed at launch are ignored (Chrome, Explorer, ... are often
// already running); it has ended once every new window is closed.
class AppWindowSession {
public:
    // appFolder: lower-case folder of the app's exe, with trailing backslash.
    // The first new window is brought to the front. focusOnly: stop right after
    // that (used for games, whose end is tracked by GameSession).
    void Start(const std::wstring& appFolder, bool focusOnly = false);
    void Stop();
    bool IsActive() const { return active_; }

    // Returns true once, when the app's new windows are all gone.
    bool Poll();

private:
    static constexpr ULONGLONG kPollIntervalMs = 700;
    static constexpr ULONGLONG kGoneGraceMs = 2000;      // covers splash -> main window
    static constexpr ULONGLONG kStartTimeoutMs = 60000;  // no window ever appeared

    std::vector<HWND> AppWindows() const;

    std::wstring folder_;
    bool active_ = false;
    bool seen_ = false;
    bool focusOnly_ = false;
    bool focused_ = false;
    std::set<HWND> baseline_;
    std::set<HWND> tracked_;
    ULONGLONG startMs_ = 0;
    ULONGLONG lastAliveMs_ = 0;
    ULONGLONG lastPollMs_ = 0;
};
