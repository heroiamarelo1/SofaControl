#pragma once

// Persistent settings stored in %APPDATA%\SofaControl\config.ini.

#include <string>

enum class SelectAction {
    None = 0,
    Sleep = 1,
    Shutdown = 2,
};

enum class ControllerBackend {
    Native = 0,       // Real controller revealed via HidHide in game mode
    Emulated360 = 1,  // Real controller hidden; ViGEm virtual Xbox 360 mirrors it
};

class AppConfig {
public:
    void Load();
    void Save() const;

    // Directory %APPDATA%\SofaControl (created if missing). Empty on failure.
    static std::wstring AppDataDir();

    int SensitivityPercent() const { return sensitivityPercent_; }
    void SetSensitivityPercent(int value) { sensitivityPercent_ = value; }

    SelectAction GetSelectAction() const { return selectAction_; }
    void SetSelectAction(SelectAction value) { selectAction_ = value; }

    bool WakeEnabled() const { return wakeEnabled_; }
    void SetWakeEnabled(bool value) { wakeEnabled_ = value; }

    bool StartupEnabled() const { return startupEnabled_; }
    void SetStartupEnabled(bool value) { startupEnabled_ = value; }

    ControllerBackend GetBackend() const { return backend_; }
    void SetBackend(ControllerBackend value) { backend_ = value; }

    bool PreArmEnabled() const { return preArmEnabled_; }
    void SetPreArmEnabled(bool value) { preArmEnabled_ = value; }

    bool CombosEnabled() const { return combosEnabled_; }
    void SetCombosEnabled(bool value) { combosEnabled_ = value; }

    // Optional TV-style launcher (hold LB to open). Off by default.
    bool LauncherEnabled() const { return launcherEnabled_; }
    void SetLauncherEnabled(bool value) { launcherEnabled_ = value; }

    // Launcher cover art: SteamGridDB API key (empty = Steam covers only) and the
    // folders where games are installed (semicolon-separated).
    const std::wstring& SteamGridDbKey() const { return steamGridDbKey_; }
    void SetSteamGridDbKey(const std::wstring& value) { steamGridDbKey_ = value; }
    const std::wstring& GameFolders() const { return gameFolders_; }

    // Phone remote (web page on the home network). The key is the pairing secret in the QR code.
    bool PhoneRemoteEnabled() const { return phoneRemoteEnabled_; }
    void SetPhoneRemoteEnabled(bool value) { phoneRemoteEnabled_ = value; }
    const std::string& PhoneKey() const { return phoneKey_; }
    void SetPhoneKey(const std::string& value) { phoneKey_ = value; }

    bool ShowOnNextLaunch() const { return showOnNextLaunch_; }
    void SetShowOnNextLaunch(bool value) { showOnNextLaunch_ = value; }

    // Donation reminder bookkeeping.
    long long FirstRunUnix() const { return firstRunUnix_; }
    void SetFirstRunUnix(long long value) { firstRunUnix_ = value; }

    // 0 = waiting for 14 days, 1 = waiting for 30, 2 = waiting for 45,
    // 3 = finished (no more reminders), 4 = user clicked (thanked, never again).
    int DonateStage() const { return donateStage_; }
    void SetDonateStage(int value) { donateStage_ = value; }

private:
    static std::wstring ConfigPath();

    int sensitivityPercent_ = 100;
    SelectAction selectAction_ = SelectAction::None;
    bool wakeEnabled_ = false;
    bool startupEnabled_ = true;
    ControllerBackend backend_ = ControllerBackend::Native;
    bool preArmEnabled_ = false;
    bool combosEnabled_ = true;
    bool launcherEnabled_ = false;
    std::wstring steamGridDbKey_;
    std::wstring gameFolders_ = L"C:\\Games";
    bool phoneRemoteEnabled_ = false;
    std::string phoneKey_;
    bool showOnNextLaunch_ = false;
    long long firstRunUnix_ = 0;
    int donateStage_ = 0;
};
