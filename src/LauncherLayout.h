#pragma once

// The launcher's editable layout: sections (columns of tiles), folders and
// tiles, persisted in %APPDATA%\SofaControl\launcher.json. Desktop shortcuts
// are merged in from ShortcutWatcher scans.

#include "ShortcutWatcher.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

enum class TileSize {
    Small,  // 1x1
    Wide,   // 2x1
    Tall,   // 1x2 (box-art covers)
    Large,  // 2x2
};

enum class ItemKind {
    Shortcut,  // a desktop .lnk/.url (tracked: disappears when the file does)
    App,       // a fixed command (explorer.exe, ms-settings:, ...)
    Folder,    // a group of tiles
    Website,   // a web address opened in the default browser
};

struct LauncherItem {
    std::wstring id;
    ItemKind kind = ItemKind::App;
    std::wstring name;
    bool customName = false;  // renamed by the user: don't overwrite from the shortcut
    std::wstring target;      // shortcut path or command
    std::wstring args;
    TileSize size = TileSize::Small;
    uint32_t color = 0x2F3A4A;
    int col = -1;  // grid position in its section/folder; -1 = place automatically
    int row = -1;
    int gameOverride = 0;  // 0 = detect, 1 = user says game, 2 = user says app
    std::vector<LauncherItem> children;  // folders only (tiles, never folders)

    // Cover art choices.
    bool artOff = false;    // user picked "Use icon"
    bool artForce = false;  // user picked "Find cover" (accept a loose name match)
    int artVariant[3] = {0, 0, 0};  // chosen alternative per ArtKind (portrait, landscape, icon)

    // Runtime only.
    std::shared_ptr<const IconImage> icon;
    std::wstring resolvedTarget;  // what the shortcut points to (exe, steam://...)
    bool autoGame = false;        // GameClassifier's verdict

    bool IsGame() const { return gameOverride == 1 || (gameOverride == 0 && autoGame); }
};

// Places every tile of one section/folder on a grid with `rows` rows: tiles keep
// their stored position when it's free; new or displaced tiles take the nearest
// free spot. `pinnedId` (optional) wins any overlap. Positions are written back.
void ResolveGridPositions(std::vector<LauncherItem>& items, int rows, const std::wstring& pinnedId);
int TileCellsWide(TileSize size);
int TileCellsTall(TileSize size);

struct LauncherSection {
    std::wstring id;
    std::wstring name;
    bool fixed = false;  // the "New" section: receives new shortcuts, can't be renamed or deleted
    std::vector<LauncherItem> items;
};

class LauncherLayout {
public:
    std::vector<LauncherSection> sections;
    std::vector<std::wstring> hiddenShortcuts;  // removed by the user (lower-case paths)
    bool sounds = true;                         // UI sound effects

    void LoadOrCreateDefault();
    void Save() const;

    // Applies a desktop scan: removes tiles whose shortcut is gone, refreshes
    // names/icons, adds new shortcuts to the front of "New". Returns true when
    // the structure changed (and was saved).
    bool MergeScan(const std::vector<DesktopShortcut>& scan);

    // The section that receives new desktop shortcuts (always exists after load).
    LauncherSection& NewSection();

    std::wstring NewId();
    std::wstring NextSectionName() const;

    static const wchar_t* SizeName(TileSize size);

private:
    void CreateDefault();
    int counter_ = 0;
};
