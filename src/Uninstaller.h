#pragma once

// Uninstalls a game from the launcher: finds its official uninstaller (Windows'
// "Installed apps" registry), runs it silently when the installer type allows
// it (Inno Setup, NSIS, MSI), asks Steam for Steam games, and as a last resort
// moves the game folder to the Recycle Bin. Runs on a background thread.

#include <Windows.h>

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

struct UninstallPlan {
    enum class Kind {
        None,         // nothing we can do safely
        Silent,       // run `command`, no windows
        Interactive,  // run `command`; the user clicks through it (mouse mode)
        Steam,        // steam://uninstall/<steamAppId>; Steam asks for confirmation
        RecycleOnly,  // no uninstaller: move `folder` to the Recycle Bin
    };
    Kind kind = Kind::None;
    std::wstring command;
    std::wstring steamAppId;
    std::wstring folder;       // install folder, lower-case, trailing backslash
    std::wstring description;  // for the confirmation, e.g. "Inno Setup uninstaller, silent"
    bool canRecycleFolder = false;  // folder passed the safety checks
};

// gameRoots: lower-case game library roots (C:\Games\) that must never be recycled.
UninstallPlan PlanUninstall(const std::wstring& resolvedTarget, const std::wstring& installFolder,
                            const std::vector<std::wstring>& gameRoots);

enum class UninstallOutcome {
    Running,
    Removed,      // folder gone (or nothing left but empty dirs)
    Leftovers,    // uninstaller finished but files remain (maybe saves)
    Failed,       // couldn't start, or it failed and the game is still there
    HandedOff,    // Steam / interactive uninstaller is now in the user's hands
};

class UninstallJob {
public:
    // shortcutPath: the desktop shortcut to delete once the game is gone.
    UninstallJob(UninstallPlan plan, std::wstring shortcutPath, std::wstring gameExe);
    ~UninstallJob();
    UninstallJob(const UninstallJob&) = delete;
    UninstallJob& operator=(const UninstallJob&) = delete;

    // recycleOnly: skip the uninstaller and send the folder to the Recycle Bin.
    void Start(bool recycleOnly);
    void SetOwnerWindow(HWND owner) { owner_ = owner; }
    bool IsDone() const { return done_.load(); }
    UninstallOutcome Outcome() const { return outcome_; }
    DWORD ExitCode() const { return exitCode_; }
    bool Recycled() const { return recycled_; }  // this job moved the folder to the Recycle Bin
    const UninstallPlan& Plan() const { return plan_; }

private:
    void Run(bool recycleOnly);
    void WaitForRemoval(ULONGLONG timeoutMs);
    void WaitUntilSettled(ULONGLONG timeoutMs);
    void Finish(UninstallOutcome outcome);

    UninstallPlan plan_;
    std::wstring shortcutPath_;
    std::wstring gameExe_;
    std::thread thread_;
    std::atomic_bool done_{false};
    std::atomic_bool cancel_{false};
    UninstallOutcome outcome_ = UninstallOutcome::Running;
    DWORD exitCode_ = 0;
    bool recycled_ = false;
    HWND owner_ = nullptr;
};

// Moves a folder to the Recycle Bin (only if it passed PlanUninstall's checks).
// owner: window that any Windows prompt should appear above.
bool RecycleFolder(const std::wstring& folder, HWND owner = nullptr);
