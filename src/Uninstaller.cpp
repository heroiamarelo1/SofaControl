#include "Uninstaller.h"

#include "ArtworkProvider.h"  // SteamAppId
#include "ShellLaunch.h"

#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cwctype>

namespace {

constexpr ULONGLONG kSilentTimeoutMs = 30ULL * 60 * 1000;
constexpr ULONGLONG kSettleMs = 60ULL * 1000;           // after the uninstaller exits
constexpr ULONGLONG kHandedOffTimeoutMs = 30ULL * 60 * 1000;

std::wstring ToLower(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return text;
}

bool StartsWith(const std::wstring& text, const std::wstring& prefix) {
    return !prefix.empty() && text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

std::wstring WithSlash(std::wstring path) {
    if (!path.empty() && path.back() != L'\\') {
        path.push_back(L'\\');
    }
    return path;
}

std::wstring WithoutSlash(std::wstring path) {
    while (path.size() > 3 && path.back() == L'\\') {
        path.pop_back();
    }
    return path;
}

bool FileExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool DirExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(WithoutSlash(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring ParentDir(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
}

std::wstring Expand(const std::wstring& text) {
    wchar_t out[2048]{};
    const DWORD n = ExpandEnvironmentStringsW(text.c_str(), out, ARRAYSIZE(out));
    return (n > 0 && n <= ARRAYSIZE(out)) ? std::wstring(out) : text;
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)) && raw) {
        result = WithSlash(ToLower(raw));
    }
    CoTaskMemFree(raw);
    return result;
}

// "C:\x\unins000.exe" /SILENT  ->  C:\x\unins000.exe
std::wstring ExeFromCommand(const std::wstring& command) {
    std::wstring cmd = command;
    while (!cmd.empty() && cmd.front() == L' ') cmd.erase(cmd.begin());
    if (!cmd.empty() && cmd.front() == L'"') {
        const size_t close = cmd.find(L'"', 1);
        return close == std::wstring::npos ? cmd.substr(1) : cmd.substr(1, close - 1);
    }
    const size_t exe = ToLower(cmd).find(L".exe");
    if (exe != std::wstring::npos) {
        return cmd.substr(0, exe + 4);
    }
    const size_t space = cmd.find(L' ');
    return space == std::wstring::npos ? cmd : cmd.substr(0, space);
}

enum class InstallerType { Unknown, Inno, Nsis };

InstallerType DetectInstaller(const std::wstring& exe) {
    const std::wstring name = ToLower(exe.substr(exe.find_last_of(L"\\/") + 1));
    HANDLE file = CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    std::string bytes;
    if (file != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size{};
        GetFileSizeEx(file, &size);
        bytes.resize(static_cast<size_t>((std::min)(size.QuadPart, 6LL * 1024 * 1024)));
        DWORD read = 0;
        ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
        bytes.resize(read);
        CloseHandle(file);
    }
    if (bytes.find("Inno Setup") != std::string::npos || StartsWith(name, L"unins0")) {
        return InstallerType::Inno;
    }
    if (bytes.find("Nullsoft") != std::string::npos || bytes.find("NSIS") != std::string::npos) {
        return InstallerType::Nsis;
    }
    return InstallerType::Unknown;
}

struct RegistryEntry {
    std::wstring key;
    std::wstring installLocation;
    std::wstring uninstall;
    std::wstring quiet;
    std::wstring displayIcon;
    bool msi = false;
};

std::wstring RegString(HKEY key, const wchar_t* sub, const wchar_t* name) {
    wchar_t buffer[2048]{};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(key, sub, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, buffer, &size) !=
        ERROR_SUCCESS) {
        return {};
    }
    return Expand(buffer);
}

std::vector<RegistryEntry> ReadUninstallEntries() {
    std::vector<RegistryEntry> entries;
    const struct { HKEY root; REGSAM view; } roots[] = {
        {HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY},
        {HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY},
        {HKEY_CURRENT_USER, 0},
    };
    for (const auto& root : roots) {
        HKEY uninstall = nullptr;
        if (RegOpenKeyExW(root.root, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0,
                          KEY_READ | root.view, &uninstall) != ERROR_SUCCESS) {
            continue;
        }
        wchar_t name[256];
        for (DWORD i = 0;; ++i) {
            DWORD length = ARRAYSIZE(name);
            if (RegEnumKeyExW(uninstall, i, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
                break;
            }
            RegistryEntry entry;
            entry.key = name;
            entry.installLocation = RegString(uninstall, name, L"InstallLocation");
            entry.uninstall = RegString(uninstall, name, L"UninstallString");
            entry.quiet = RegString(uninstall, name, L"QuietUninstallString");
            entry.displayIcon = RegString(uninstall, name, L"DisplayIcon");
            DWORD msi = 0;
            DWORD size = sizeof(msi);
            entry.msi = RegGetValueW(uninstall, name, L"WindowsInstaller", RRF_RT_REG_DWORD, nullptr, &msi, &size) ==
                            ERROR_SUCCESS && msi == 1;
            if (!entry.uninstall.empty() || !entry.quiet.empty()) {
                entries.push_back(std::move(entry));
            }
        }
        RegCloseKey(uninstall);
    }
    return entries;
}

// How sure we are that a registry entry belongs to the game in `folder`.
int MatchScore(const RegistryEntry& entry, const std::wstring& folder) {
    const std::wstring location = WithSlash(ToLower(entry.installLocation));
    if (!entry.installLocation.empty()) {
        if (location == folder) return 3;
        if (StartsWith(location, folder)) return 2;  // installed into a subfolder of it
    }
    if (StartsWith(ToLower(ExeFromCommand(entry.uninstall)), folder)) return 2;
    if (StartsWith(ToLower(ExeFromCommand(entry.displayIcon)), folder)) return 1;
    return 0;
}

std::wstring Quote(const std::wstring& path) {
    return L"\"" + path + L"\"";
}

// Builds the silent command for an uninstaller exe, or empty if we don't know how.
std::wstring SilentCommand(const std::wstring& exe, std::wstring& description) {
    switch (DetectInstaller(exe)) {
    case InstallerType::Inno:
        description = L"Inno Setup uninstaller, silent";
        return Quote(exe) + L" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART";
    case InstallerType::Nsis:
        // _?= keeps the uninstaller in place so we can wait for it to finish.
        description = L"NSIS uninstaller, silent";
        return Quote(exe) + L" /S _?=" + WithoutSlash(ParentDir(exe));
    default:
        return {};
    }
}

bool IsSafeToRecycle(const std::wstring& folder, const std::vector<std::wstring>& gameRoots) {
    if (folder.size() < 4 || folder[1] != L':' || folder[2] != L'\\' || !DirExists(folder)) {
        return false;
    }
    // At least two levels deep (C:\Games\X\), never a library root or a system folder.
    if (std::count(folder.begin() + 3, folder.end(), L'\\') < 2) {
        return false;
    }
    std::vector<std::wstring> protectedFolders = gameRoots;
    for (REFKNOWNFOLDERID id : {FOLDERID_Windows, FOLDERID_ProgramFiles, FOLDERID_ProgramFilesX86,
                                FOLDERID_ProgramData, FOLDERID_UserProfiles, FOLDERID_Profile,
                                FOLDERID_Desktop, FOLDERID_Documents, FOLDERID_Downloads}) {
        protectedFolders.push_back(KnownFolder(id));
    }
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring selfDir = ToLower(ParentDir(self));
    for (const std::wstring& p : protectedFolders) {
        if (!p.empty() && (folder == p || StartsWith(p, folder))) {
            return false;  // is, or contains, something we must not touch
        }
    }
    if (StartsWith(selfDir, folder) || StartsWith(folder, KnownFolder(FOLDERID_Windows))) {
        return false;  // SofaControl itself, or anything inside Windows
    }
    return true;
}

}  // namespace

UninstallPlan PlanUninstall(const std::wstring& resolvedTarget, const std::wstring& installFolder,
                            const std::vector<std::wstring>& gameRoots) {
    UninstallPlan plan;
    plan.folder = WithSlash(ToLower(installFolder));

    const std::wstring steamId = ArtworkProvider::SteamAppId(resolvedTarget);
    if (!steamId.empty()) {
        plan.kind = UninstallPlan::Kind::Steam;
        plan.steamAppId = steamId;
        plan.description = L"Steam will ask you to confirm";
        return plan;
    }
    if (plan.folder.empty() || !DirExists(plan.folder)) {
        return plan;  // None
    }
    plan.canRecycleFolder = IsSafeToRecycle(plan.folder, gameRoots);

    // 1) Windows' list of installed apps.
    const RegistryEntry* best = nullptr;
    int bestScore = 0;
    const std::vector<RegistryEntry> entries = ReadUninstallEntries();
    for (const RegistryEntry& entry : entries) {
        const int score = MatchScore(entry, plan.folder);
        if (score > bestScore) {
            bestScore = score;
            best = &entry;
        }
    }
    if (best) {
        // Inno Setup's registered quiet command is only /SILENT (progress window,
        // possible prompts): use the fully silent switches instead.
        const std::wstring registeredExe = ExeFromCommand(best->quiet.empty() ? best->uninstall : best->quiet);
        if (FileExists(registeredExe) && DetectInstaller(registeredExe) == InstallerType::Inno) {
            plan.kind = UninstallPlan::Kind::Silent;
            plan.command = Quote(registeredExe) + L" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART";
            plan.description = L"Inno Setup uninstaller, silent";
            return plan;
        }
        if (!best->quiet.empty()) {
            plan.kind = UninstallPlan::Kind::Silent;
            plan.command = best->quiet;
            plan.description = L"official uninstaller, silent";
            return plan;
        }
        const bool msi = best->msi || ToLower(best->uninstall).find(L"msiexec") != std::wstring::npos;
        if (msi && best->key.size() == 38 && best->key.front() == L'{') {
            plan.kind = UninstallPlan::Kind::Silent;
            plan.command = L"msiexec.exe /x " + best->key + L" /qn /norestart";
            plan.description = L"Windows Installer, silent";
            return plan;
        }
        const std::wstring exe = ExeFromCommand(best->uninstall);
        std::wstring description;
        const std::wstring silent = FileExists(exe) ? SilentCommand(exe, description) : std::wstring();
        if (!silent.empty()) {
            plan.kind = UninstallPlan::Kind::Silent;
            plan.command = silent;
            plan.description = description;
            return plan;
        }
        plan.kind = UninstallPlan::Kind::Interactive;
        plan.command = best->uninstall;
        plan.description = L"the game's own uninstaller (use the controller as a mouse)";
        return plan;
    }

    // 2) An uninstaller sitting in the game folder (unins000.exe, uninstall.exe, ...).
    for (const wchar_t* pattern : {L"unins*.exe", L"uninstall*.exe", L"uninst*.exe"}) {
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW((plan.folder + pattern).c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) {
            continue;
        }
        FindClose(find);
        const std::wstring exe = plan.folder + fd.cFileName;
        std::wstring description;
        const std::wstring silent = SilentCommand(exe, description);
        plan.kind = silent.empty() ? UninstallPlan::Kind::Interactive : UninstallPlan::Kind::Silent;
        plan.command = silent.empty() ? Quote(exe) : silent;
        plan.description = silent.empty() ? L"the game's own uninstaller (use the controller as a mouse)"
                                          : description;
        return plan;
    }

    // 3) Nothing: the folder can go to the Recycle Bin (if it's safe to).
    if (plan.canRecycleFolder) {
        plan.kind = UninstallPlan::Kind::RecycleOnly;
        plan.description = L"no uninstaller found";
    }
    return plan;
}

bool RecycleFolder(const std::wstring& folder, HWND owner) {
    std::wstring from = WithoutSlash(folder);
    from.push_back(L'\0');  // SHFileOperation wants a double-null-terminated list
    SHFILEOPSTRUCTW op{};
    op.hwnd = owner;
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    // FOF_WANTNUKEWARNING: if something can't go to the Recycle Bin (too big,
    // bin disabled), Windows asks instead of silently deleting it for good.
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

// ---------------------------------------------------------------------------
// UninstallJob
// ---------------------------------------------------------------------------

UninstallJob::UninstallJob(UninstallPlan plan, std::wstring shortcutPath, std::wstring gameExe)
    : plan_(std::move(plan)), shortcutPath_(std::move(shortcutPath)), gameExe_(std::move(gameExe)) {}

UninstallJob::~UninstallJob() {
    cancel_ = true;
    if (thread_.joinable()) {
        thread_.join();
    }
}

void UninstallJob::Start(bool recycleOnly) {
    thread_ = std::thread([this, recycleOnly]() { Run(recycleOnly); });
}

void UninstallJob::Finish(UninstallOutcome outcome) {
    outcome_ = outcome;
    done_ = true;
}

void UninstallJob::WaitForRemoval(ULONGLONG timeoutMs) {
    const ULONGLONG start = GetTickCount64();
    while (!cancel_ && GetTickCount64() - start < timeoutMs) {
        const bool exeGone = gameExe_.empty() ? !DirExists(plan_.folder) : !FileExists(gameExe_);
        if (exeGone || !DirExists(plan_.folder)) {
            return;
        }
        Sleep(1000);
    }
}

void UninstallJob::WaitUntilSettled(ULONGLONG timeoutMs) {
    // File count + total size of the folder tree.
    const auto signature = [](const std::wstring& root) {
        unsigned long long count = 0;
        unsigned long long bytes = 0;
        std::vector<std::wstring> stack{WithoutSlash(root)};
        while (!stack.empty() && count < 200000) {
            const std::wstring dir = stack.back();
            stack.pop_back();
            WIN32_FIND_DATAW fd{};
            HANDLE find = FindFirstFileW((dir + L"\\*").c_str(), &fd);
            if (find == INVALID_HANDLE_VALUE) {
                continue;
            }
            do {
                if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) {
                    continue;
                }
                ++count;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                        stack.push_back(dir + L"\\" + fd.cFileName);
                    }
                } else {
                    bytes += (static_cast<unsigned long long>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                }
            } while (FindNextFileW(find, &fd));
            FindClose(find);
        }
        return std::make_pair(count, bytes);
    };

    constexpr ULONGLONG kStableForMs = 8000;
    const ULONGLONG start = GetTickCount64();
    auto last = signature(plan_.folder);
    ULONGLONG stableSince = GetTickCount64();
    while (!cancel_ && DirExists(plan_.folder) && GetTickCount64() - start < timeoutMs) {
        Sleep(1000);
        const auto now = signature(plan_.folder);
        if (now != last) {
            last = now;
            stableSince = GetTickCount64();
        } else if (GetTickCount64() - stableSince >= kStableForMs) {
            return;
        }
    }
}

void UninstallJob::Run(bool recycleOnly) {
    const auto deleteShortcut = [this]() {
        const std::wstring lower = ToLower(shortcutPath_);
        if (lower.size() > 4 && (lower.compare(lower.size() - 4, 4, L".lnk") == 0 ||
                                 lower.compare(lower.size() - 4, 4, L".url") == 0)) {
            DeleteFileW(shortcutPath_.c_str());  // the desktop watcher then drops the tile
        }
    };
    const auto gameGone = [this]() {
        if (!DirExists(plan_.folder)) return true;
        return !gameExe_.empty() && !FileExists(gameExe_);
    };

    if (recycleOnly || plan_.kind == UninstallPlan::Kind::RecycleOnly) {
        recycled_ = true;
        if (plan_.canRecycleFolder) {
            // SHFileOperation's return code isn't reliable here (it can report an
            // error after succeeding), so judge by whether the folder is gone.
            RecycleFolder(plan_.folder, owner_);
            for (int i = 0; i < 10 && DirExists(plan_.folder); ++i) {
                Sleep(500);
            }
        }
        if (!DirExists(plan_.folder)) {
            deleteShortcut();
            Finish(UninstallOutcome::Removed);
        } else {
            Finish(UninstallOutcome::Failed);
        }
        return;
    }

    if (plan_.kind == UninstallPlan::Kind::Steam) {
        // Steam shows its own confirmation; we just watch for the files to go.
        ShellLaunch::LaunchAsDesktopUser(L"steam://uninstall/" + plan_.steamAppId);
        Finish(UninstallOutcome::HandedOff);
        WaitForRemoval(kHandedOffTimeoutMs);
        if (!plan_.folder.empty() && !DirExists(plan_.folder)) {
            deleteShortcut();
        }
        return;
    }

    if (plan_.kind != UninstallPlan::Kind::Silent && plan_.kind != UninstallPlan::Kind::Interactive) {
        Finish(UninstallOutcome::Failed);
        return;
    }

    std::wstring commandLine = plan_.command;  // CreateProcess may modify it
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const std::wstring workDir = WithoutSlash(plan_.folder);
    if (!CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE,
                        plan_.kind == UninstallPlan::Kind::Silent ? CREATE_NO_WINDOW : 0, nullptr,
                        DirExists(workDir) ? workDir.c_str() : nullptr, &si, &pi)) {
        exitCode_ = GetLastError();
        Finish(UninstallOutcome::Failed);
        return;
    }
    CloseHandle(pi.hThread);

    if (plan_.kind == UninstallPlan::Kind::Interactive) {
        CloseHandle(pi.hProcess);
        Finish(UninstallOutcome::HandedOff);
        WaitForRemoval(kHandedOffTimeoutMs);
        if (gameGone()) {
            deleteShortcut();
        }
        return;
    }

    // Silent: wait for it, then give self-relaunching uninstallers (Inno copies
    // itself to %TEMP%) a moment to finish removing files.
    const ULONGLONG start = GetTickCount64();
    while (!cancel_ && WaitForSingleObject(pi.hProcess, 1000) == WAIT_TIMEOUT) {
        if (GetTickCount64() - start > kSilentTimeoutMs) {
            break;
        }
    }
    GetExitCodeProcess(pi.hProcess, &exitCode_);
    CloseHandle(pi.hProcess);
    WaitForRemoval(kSettleMs);
    // The uninstaller may still be deleting from a copy of itself in %TEMP%
    // (Inno does this): wait until the folder is gone or stops changing.
    WaitUntilSettled(kSettleMs);

    if (!DirExists(plan_.folder)) {
        deleteShortcut();
        Finish(UninstallOutcome::Removed);
    } else if (gameGone()) {
        deleteShortcut();
        Finish(UninstallOutcome::Leftovers);  // e.g. saved games, configs, logs
    } else {
        Finish(UninstallOutcome::Failed);
    }
}
