#pragma once

// Optional full-screen "TV home screen": sections of tiles navigated with the
// controller. Opened by holding LB when enabled in the settings.
//
// Phase 3: editable layout (sections, folders, tile sizes, move mode, START
// options menu) persisted in launcher.json; the "New" section receives desktop
// shortcuts. Cover art and game handling come later (docs/LAUNCHER_PLAN.md).

#include "ArtworkProvider.h"
#include "GameClassifier.h"
#include "LauncherLayout.h"
#include "ShortcutWatcher.h"
#include "Uninstaller.h"

#include <Windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct LauncherInput {
    float stickX = 0.0f;
    float stickY = 0.0f;  // stick up = negative (same as XboxController::LeftStickY)
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
    bool accept = false;       // A
    bool back = false;         // B: close menu / leave folder / cancel move
    bool menu = false;         // START: options for the selected tile
    bool lbDown = false;       // held state: tap = previous section, hold = exit
    bool nextSection = false;  // RB pressed
};

class LauncherOverlay {
public:
    // Asks the host to show a text prompt; onDone receives the confirmed text.
    using RenameHandler = std::function<void(const std::wstring& title, const std::wstring& initial,
                                             std::function<void(const std::wstring&)> onDone)>;

    LauncherOverlay();
    ~LauncherOverlay();

    bool Initialize(HINSTANCE instance);
    void SetOwnerWindow(HWND ownerWindow) { ownerWindow_ = ownerWindow; }
    void SetRenameHandler(RenameHandler handler) { renameHandler_ = std::move(handler); }
    // SteamGridDB key (may be empty) and semicolon-separated game install folders.
    void SetArtworkSettings(const std::wstring& apiKey, const std::wstring& gameFolders);

    // Called right before a tile is launched. Games: the folder whose processes
    // belong to the game. Apps: the folder of the exe whose windows it opens.
    // Empty when unknown.
    using LaunchHandler = std::function<void(bool isGame, const std::wstring& watchFolder)>;
    void SetLaunchHandler(LaunchHandler handler) { launchHandler_ = std::move(handler); }
    // Shows the phone remote's QR code (START > Section > "Phone remote").
    void SetPhoneHandler(std::function<void()> handler) { phoneHandler_ = std::move(handler); }

    void Open();
    void Close();
    bool IsOpen() const { return isOpen_; }
    HWND WindowHandle() const { return hwnd_; }

    // Called every controller frame (~16 ms) while open.
    void Update(const LauncherInput& input);

private:
    // One column group on screen: a layout section, or the open folder's contents.
    struct ViewSection {
        int section = 0;
        std::wstring name;
        std::vector<LauncherItem>* items = nullptr;
        std::wstring emptyHint;
    };
    struct PlacedTile {
        int view = 0;
        int index = 0;  // index into the view's items; -1 = empty-view placeholder
        D2D1_RECT_F rect{};  // world coordinates (before horizontal scroll)
    };
    struct SectionLayout {
        float x = 0.0f;
        float width = 0.0f;
    };
    struct MenuEntry {
        std::wstring label;
        std::function<void()> action;
        bool submenu = false;
        bool checked = false;
    };
    struct Menu {
        std::wstring title;
        std::vector<MenuEntry> entries;
        int selected = 0;
    };
    // Where an item lives in the layout.
    struct ItemLocation {
        std::vector<LauncherItem>* list = nullptr;
        int index = -1;
        int section = -1;
        std::wstring folderId;  // non-empty when inside a folder
        LauncherItem* Item() const { return list ? &(*list)[static_cast<size_t>(index)] : nullptr; }
    };

    static constexpr int kRows = 3;
    static constexpr float kStickThreshold = 0.5f;
    static constexpr float kStickNeutral = 0.3f;
    static constexpr UINT kStickFirstRepeatFrames = 12;  // ~200 ms before auto-repeat
    static constexpr UINT kStickRepeatFrames = 5;        // then ~12 steps per second
    static constexpr double kAnimTimeConstant = 0.032;   // seconds (selection glide / scroll)
    static constexpr ULONGLONG kExitHoldMs = 1000;

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    // Layout / scan
    bool ApplyShortcutScan();
    void BuildViews();
    void RebuildLayout();
    void Commit(const std::wstring& selectKey);  // save + relayout + reselect
    ItemLocation Locate(const std::wstring& id);
    LauncherItem* OpenFolder();
    std::wstring SelectedKey() const;
    void SelectKey(const std::wstring& key);
    const LauncherItem* SelectedItem() const;

    // Navigation
    bool ReadDirection(const LauncherInput& input, int& dx, int& dy);
    int FindNeighbor(int from, int dx, int dy) const;
    void MoveSelection(int dx, int dy);
    void JumpSection(int direction);
    void ActivateSelected();
    void EnterFolder(const std::wstring& folderId);
    void LeaveFolder();
    void UpdateScrollTarget();
    void SnapAnimation();
    bool StepAnimation();

    // Options menu and editing
    void OpenItemMenu();
    void PushSizeMenu(const std::wstring& id);
    void PushFolderMenu(const std::wstring& id);
    void PushSectionMenu(int section);
    void HandleMenuInput(const LauncherInput& input, int dx, int dy);
    void BeginMove();
    void HandleMoveInput(const LauncherInput& input, int dx, int dy, bool lbPressed);
    void MoveCursor(int dx, int dy);
    void ApplyMovePreview();
    int ColumnsWithoutMoving(int view) const;
    D2D1_RECT_F MoveCursorRect() const;
    void RequestRenameItem(const std::wstring& id);
    void RequestRenameSection(const std::wstring& sectionId);
    void RemoveItem(const std::wstring& id);
    void NewFolderWith(const std::wstring& id);
    void AddToFolder(const std::wstring& id, const std::wstring& folderId);
    void MoveOutOfFolder(const std::wstring& id);
    void NewSectionAfter(int section);
    void AddWebsite(const std::wstring& sectionId);
    void DeleteSection(int section);
    void MoveSection(int section, int direction);

    // Uninstall (games)
    void PushUninstallMenu(const std::wstring& id);
    void StartUninstall(bool recycleOnly);
    bool CheckUninstallJob();  // shows the result once the job is done; true if something changed
    void DrawBusy();

    // Cover art
    struct ItemArt {
        std::shared_ptr<const IconImage> image[kArtKindCount];
        bool requested[kArtKindCount] = {};
        int requestedVariant[kArtKindCount] = {};
        int variantCount[kArtKindCount] = {};
    };
    static ArtKind KindForSize(TileSize size);
    bool WantsArt(const LauncherItem& item) const;
    bool LooksLikeGame(const LauncherItem& item) const;
    const IconImage* ArtFor(const LauncherItem& item, ArtKind kind) const;
    int ArtVariantCount(const LauncherItem& item, ArtKind kind) const;
    void RequestArt();
    bool ApplyArtResults();
    void ResetArt(const std::wstring& id);
    // Background art of the selected game; cross-fades. Returns true while animating.
    bool UpdateHero();
    void DrawBackdrop(const IconImage& image, float opacity);

    // Rendering
    void DrawCover(const IconImage& image, const D2D1_RECT_F& rect, float radius);
    bool CreateDeviceResources();
    void DiscardDeviceResources();
    void CreateTextFormats();
    void Render();
    void DrawTile(const PlacedTile& placed, bool selected);
    void DrawIcon(const IconImage& icon, const D2D1_RECT_F& rect);
    void DrawMenu();
    float DrawHint(float x, float y, const wchar_t* glyph, uint32_t glyphColor, const wchar_t* label);
    void DrawLabel(const std::wstring& text, IDWriteTextFormat* format, const D2D1_RECT_F& rect,
                   uint32_t color, float alpha = 1.0f);
    ID2D1Bitmap* IconBitmap(const IconImage& icon);

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND ownerWindow_ = nullptr;
    bool isOpen_ = false;
    RenameHandler renameHandler_;

    LauncherLayout layout_;
    ShortcutWatcher watcher_;
    std::vector<DesktopShortcut> lastScan_;
    bool scanApplied_ = false;  // art waits for the first scan (it needs shortcut targets)
    ArtworkProvider artwork_;
    std::unordered_map<std::wstring, ItemArt> art_;  // by item id
    std::shared_ptr<const IconImage> heroCurrent_;
    std::shared_ptr<const IconImage> heroPrevious_;
    float heroAlpha_ = 0.0f;
    float heroPrevAlpha_ = 0.0f;
    std::vector<std::wstring> gameFolders_;  // lower-case, with trailing backslash
    GameClassifier::Context classifier_;
    std::unordered_map<std::wstring, bool> gameVerdicts_;  // by resolved target (classifying reads files)
    LaunchHandler launchHandler_;
    std::function<void()> phoneHandler_;

    // Uninstall state.
    UninstallPlan pendingPlan_;         // shown in the confirmation
    std::wstring pendingName_;
    std::wstring pendingShortcut_;
    std::wstring pendingExe_;
    std::unique_ptr<UninstallJob> job_;
    std::wstring jobName_;
    bool jobBlocking_ = false;   // silent uninstall running: show progress, ignore input
    bool jobReported_ = true;
    std::wstring openFolderId_;  // empty = home view

    std::vector<ViewSection> views_;
    std::vector<PlacedTile> placed_;
    std::vector<SectionLayout> sectionLayouts_;
    int selected_ = -1;  // index into placed_

    std::vector<Menu> menus_;  // stack: back pops a submenu

    // Move mode: the tile follows a grid cursor cell by cell; the layout is
    // re-previewed from the pre-move snapshot at every step.
    bool moving_ = false;
    std::wstring movingId_;
    LauncherItem movingItem_;
    std::vector<LauncherSection> moveSnapshot_;
    int moveView_ = 0;
    int moveCol_ = 0;
    int moveRow_ = 0;
    std::wstring pinnedId_;  // tile that wins overlaps in the next RebuildLayout
    // While moving, a cursor over a folder parks the tile there: A drops it inside.
    std::wstring hoverFolderId_;

    // Metrics (pixels), recomputed on resize.
    float width_ = 0.0f;
    float height_ = 0.0f;
    float cell_ = 0.0f;
    float gap_ = 0.0f;
    float gridTop_ = 0.0f;
    float sidePad_ = 0.0f;

    // Animation state.
    LONGLONG lastAnimCounter_ = 0;
    double perfFrequency_ = 1.0;
    float scrollX_ = 0.0f;
    float scrollTarget_ = 0.0f;
    D2D1_RECT_F selRect_{};

    int stickDirX_ = 0;
    int stickDirY_ = 0;
    UINT stickCooldown_ = 0;
    int lastClockMinute_ = -1;

    bool lbArmed_ = false;
    bool lbWasDown_ = false;
    bool lbHoldTriggered_ = false;
    bool lbPrevDown_ = false;
    ULONGLONG lbDownSinceMs_ = 0;

    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> target_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    std::unordered_map<const IconImage*, Microsoft::WRL::ComPtr<ID2D1Bitmap>> iconBitmaps_;
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> backdropShade_;
    std::unordered_map<std::wstring, float> hintWidths_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> clockFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> dateFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> brandFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> sectionFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tileFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tileBigFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> initialFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> hintFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> glyphFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> emptyFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> menuTitleFormat_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> menuFormat_;
};
