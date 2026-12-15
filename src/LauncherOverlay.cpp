#include "LauncherOverlay.h"

#include "ShellLaunch.h"
#include "SoundFx.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cwchar>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kClassName[] = L"SofaControlLauncher";
constexpr UINT_PTR kAnimationTimerId = 1;
constexpr UINT kAnimationIntervalMs = 16;

constexpr uint32_t kColBackground = 0x0F1117;
constexpr uint32_t kColText = 0xE8ECF4;
constexpr uint32_t kColDim = 0x969EB0;
constexpr uint32_t kColAccent = 0x4E8AEC;
constexpr uint32_t kColPanel = 0x1C1E28;
constexpr uint32_t kColPanelBorder = 0x30334A;
constexpr uint32_t kColFolder = 0x343A4A;
constexpr uint32_t kColHintPill = 0x3A3F52;

float CenterX(const D2D1_RECT_F& r) { return (r.left + r.right) * 0.5f; }
float CenterY(const D2D1_RECT_F& r) { return (r.top + r.bottom) * 0.5f; }

std::wstring ToLower(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return text;
}

// The rest of SofaControl is DPI-unaware; the launcher window opts into
// per-monitor DPI so text stays sharp on scaled 4K TVs. Every call that
// creates or positions it must run inside this scope.
class PerMonitorDpiScope {
public:
    PerMonitorDpiScope()
        : previous_(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {}
    ~PerMonitorDpiScope() {
        if (previous_) {
            SetThreadDpiAwarenessContext(previous_);
        }
    }
    PerMonitorDpiScope(const PerMonitorDpiScope&) = delete;
    PerMonitorDpiScope& operator=(const PerMonitorDpiScope&) = delete;

private:
    DPI_AWARENESS_CONTEXT previous_;
};

}  // namespace

LauncherOverlay::LauncherOverlay() = default;

LauncherOverlay::~LauncherOverlay() {
    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
    }
}

// ---------------------------------------------------------------------------
// Setup, open/close
// ---------------------------------------------------------------------------

bool LauncherOverlay::Initialize(HINSTANCE instance) {
    instance_ = instance;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = nullptr;  // hidden over the launcher (see WM_SETCURSOR)
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf()))) {
        return false;
    }
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
        return false;
    }

    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    perfFrequency_ = static_cast<double>(frequency.QuadPart);

    layout_.LoadOrCreateDefault();
    SoundFx::SetEnabled(layout_.sounds);
    watcher_.Start();
    artwork_.Start();
    return true;
}

void LauncherOverlay::SetArtworkSettings(const std::wstring& apiKey, const std::wstring& gameFolders) {
    artwork_.SetApiKey(apiKey);
    gameFolders_.clear();
    size_t start = 0;
    while (start <= gameFolders.size()) {
        const size_t end = gameFolders.find(L';', start);
        std::wstring folder = ToLower(gameFolders.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start));
        while (!folder.empty() && folder.front() == L' ') folder.erase(folder.begin());
        while (!folder.empty() && folder.back() == L' ') folder.pop_back();
        if (!folder.empty()) {
            if (folder.back() != L'\\') folder.push_back(L'\\');
            gameFolders_.push_back(folder);
        }
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    classifier_.gameFolders = gameFolders_;
    gameVerdicts_.clear();

    // Retry everything that found nothing before (the key may be new).
    for (auto& entry : art_) {
        for (int k = 0; k < kArtKindCount; ++k) {
            if (!entry.second.image[k]) {
                entry.second.requested[k] = false;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Cover art
// ---------------------------------------------------------------------------

ArtKind LauncherOverlay::KindForSize(TileSize size) {
    switch (size) {
    case TileSize::Tall: return ArtKind::Portrait;
    case TileSize::Wide:
    case TileSize::Large: return ArtKind::Landscape;
    default: return ArtKind::Icon;
    }
}

bool LauncherOverlay::LooksLikeGame(const LauncherItem& item) const {
    return item.IsGame();  // classifier verdict, or the user's "Treat as game/app"
}

bool LauncherOverlay::WantsArt(const LauncherItem& item) const {
    if (item.kind == ItemKind::Folder || item.artOff) {
        return false;
    }
    // Desktop shortcuts get covers when they're (or match) a game; websites get
    // their site icon; fixed apps only on request.
    return item.kind == ItemKind::Shortcut || item.kind == ItemKind::Website || item.artForce;
}

const IconImage* LauncherOverlay::ArtFor(const LauncherItem& item, ArtKind kind) const {
    if (item.artOff) {
        return nullptr;
    }
    const auto found = art_.find(item.id);
    return found == art_.end() ? nullptr : found->second.image[static_cast<int>(kind)].get();
}

int LauncherOverlay::ArtVariantCount(const LauncherItem& item, ArtKind kind) const {
    const auto found = art_.find(item.id);
    return found == art_.end() ? 0 : found->second.variantCount[static_cast<int>(kind)];
}

void LauncherOverlay::RequestArt() {
    if (!scanApplied_) {
        return;
    }
    for (const PlacedTile& placed : placed_) {
        if (placed.index < 0) {
            continue;
        }
        const LauncherItem& item = (*views_[placed.view].items)[placed.index];
        if (!WantsArt(item)) {
            continue;
        }
        const bool website = item.kind == ItemKind::Website;
        const ArtKind kind = website ? ArtKind::Icon : KindForSize(item.size);
        const int k = static_cast<int>(kind);
        ItemArt& art = art_[item.id];
        const int variant = item.artVariant[k];
        if (art.requested[k] && art.requestedVariant[k] == variant) {
            continue;
        }
        art.requested[k] = true;
        art.requestedVariant[k] = variant;

        ArtRequest request;
        request.itemId = item.id;
        request.name = item.name;
        request.target = website ? item.target : item.resolvedTarget;
        request.kind = kind;
        request.variant = variant;
        request.acceptLooseMatch = item.artForce || LooksLikeGame(item);
        artwork_.Request(request);
    }
}

bool LauncherOverlay::ApplyArtResults() {
    std::vector<ArtResult> results;
    if (!artwork_.TakeResults(results)) {
        return false;
    }
    for (ArtResult& result : results) {
        ItemArt& art = art_[result.itemId];
        const int k = static_cast<int>(result.kind);
        art.variantCount[k] = result.variantCount;
        if (result.image) {
            if (art.image[k]) {
                iconBitmaps_.erase(art.image[k].get());  // the address may be reused
            }
            art.image[k] = std::move(result.image);
        }
    }
    return true;
}

bool LauncherOverlay::UpdateHero() {
    // Which background do we want? The selected game's hero art, if any.
    std::shared_ptr<const IconImage> wanted;
    const LauncherItem* item = (menus_.empty() && !moving_) ? SelectedItem() : nullptr;
    if (item && item->IsGame() && WantsArt(*item) && scanApplied_) {
        ItemArt& art = art_[item->id];
        const int k = static_cast<int>(ArtKind::Hero);
        if (!art.requested[k]) {
            art.requested[k] = true;
            ArtRequest request;
            request.itemId = item->id;
            request.name = item->name;
            request.target = item->resolvedTarget;
            request.kind = ArtKind::Hero;
            request.acceptLooseMatch = true;
            artwork_.Request(request);
        }
        wanted = art.image[k];
    } else if (item == nullptr && (!menus_.empty() || moving_)) {
        wanted = heroCurrent_;  // keep the backdrop steady behind menus / while moving
    }

    if (wanted != heroCurrent_) {
        if (heroPrevious_ && heroPrevious_ != heroCurrent_) {
            iconBitmaps_.erase(heroPrevious_.get());
        }
        heroPrevious_ = heroCurrent_;
        heroPrevAlpha_ = heroAlpha_;
        heroCurrent_ = wanted;
        heroAlpha_ = 0.0f;
    }

    bool animating = false;
    if (heroCurrent_ && heroAlpha_ < 1.0f) {
        heroAlpha_ = (std::min)(1.0f, heroAlpha_ + 0.12f);  // ~130 ms fade in
        animating = true;
    }
    if (heroPrevious_) {
        heroPrevAlpha_ -= 0.15f;
        animating = true;
        if (heroPrevAlpha_ <= 0.0f) {
            heroPrevAlpha_ = 0.0f;
            heroPrevious_.reset();
        }
    }
    return animating;
}

void LauncherOverlay::DrawBackdrop(const IconImage& image, float opacity) {
    ID2D1Bitmap* bitmap = IconBitmap(image);
    if (!bitmap || opacity <= 0.0f || image.width == 0 || image.height == 0) {
        return;
    }
    // Cover-fit the whole screen.
    const float imageW = static_cast<float>(image.width);
    const float imageH = static_cast<float>(image.height);
    D2D1_RECT_F source{0.0f, 0.0f, imageW, imageH};
    if (imageW / imageH > width_ / height_) {
        const float cropW = imageH * width_ / height_;
        source.left = (imageW - cropW) * 0.5f;
        source.right = source.left + cropW;
    } else {
        const float cropH = imageW * height_ / width_;
        source.top = (imageH - cropH) * 0.3f;  // keep more of the top (faces, logos)
        source.bottom = source.top + cropH;
    }
    target_->DrawBitmap(bitmap, D2D1_RECT_F{0.0f, 0.0f, width_, height_}, opacity,
                        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, source);
}

void LauncherOverlay::ResetArt(const std::wstring& id) {
    const auto found = art_.find(id);
    if (found == art_.end()) {
        return;
    }
    for (const auto& image : found->second.image) {
        if (image) {
            iconBitmaps_.erase(image.get());
        }
    }
    art_.erase(found);
}

void LauncherOverlay::Open() {
    if (!d2dFactory_ || !dwriteFactory_) {
        return;
    }

    PerMonitorDpiScope dpiScope;

    // Open on the monitor the user is looking at (the TV, usually).
    HMONITOR monitor = MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) {
        return;
    }
    const RECT& r = info.rcMonitor;
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;

    if (!hwnd_) {
        hwnd_ = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClassName, L"SofaControl Launcher", WS_POPUP,
            r.left, r.top, w, h, nullptr, nullptr, instance_, this);
        if (!hwnd_) {
            return;
        }
    }

    isOpen_ = true;
    openFolderId_.clear();
    menus_.clear();
    SetWindowPos(hwnd_, HWND_TOPMOST, r.left, r.top, w, h, SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);

    // WM_SIZE only fires when the size changed, so refresh the layout explicitly.
    RECT client{};
    GetClientRect(hwnd_, &client);
    width_ = static_cast<float>(client.right - client.left);
    height_ = static_cast<float>(client.bottom - client.top);
    const std::wstring key = SelectedKey();
    ApplyShortcutScan();
    RebuildLayout();
    CreateTextFormats();
    SelectKey(key);
    if (selected_ >= 0 && placed_[selected_].index < 0) {
        // Prefer the first real tile over an empty section's placeholder.
        for (int i = 0; i < static_cast<int>(placed_.size()); ++i) {
            if (placed_[i].index >= 0) {
                selected_ = i;
                break;
            }
        }
    }

    // The LB that opened the launcher is still held: ignore it until released,
    // otherwise the same hold would immediately close it again.
    lbArmed_ = false;
    lbWasDown_ = false;
    lbHoldTriggered_ = false;
    lbPrevDown_ = true;
    stickDirX_ = 0;
    stickDirY_ = 0;
    stickCooldown_ = 0;
    lastClockMinute_ = -1;
    UpdateScrollTarget();
    SnapAnimation();

    CheckUninstallJob();  // a result that finished while the launcher was closed

    SetTimer(hwnd_, kAnimationTimerId, kAnimationIntervalMs, nullptr);
    InvalidateRect(hwnd_, nullptr, FALSE);
    SoundFx::Play(SoundFx::Sound::Open);
}

void LauncherOverlay::Close() {
    if (!isOpen_) {
        return;
    }
    if (moving_) {
        layout_.sections = std::move(moveSnapshot_);
        moveSnapshot_.clear();
        moving_ = false;
    }
    hoverFolderId_.clear();
    menus_.clear();
    const std::wstring key = SelectedKey();
    openFolderId_.clear();
    RebuildLayout();
    SelectKey(key);

    isOpen_ = false;
    if (hwnd_) {
        KillTimer(hwnd_, kAnimationTimerId);
        ShowWindow(hwnd_, SW_HIDE);
    }
}

// ---------------------------------------------------------------------------
// Layout and selection
// ---------------------------------------------------------------------------

bool LauncherOverlay::ApplyShortcutScan() {
    if (moving_) {
        return false;  // don't reshuffle under the user's hands; picked up after the move
    }
    std::vector<DesktopShortcut> scan;
    if (!watcher_.TakeResult(scan)) {
        return false;
    }
    const std::wstring key = SelectedKey();
    lastScan_ = std::move(scan);
    layout_.MergeScan(lastScan_);

    // Game or app? Cached per target: classifying may read the exe.
    classifier_.windowsGameExes = GameClassifier::LoadWindowsGameList();
    std::function<void(std::vector<LauncherItem>&)> classify = [&](std::vector<LauncherItem>& items) {
        for (LauncherItem& item : items) {
            if (item.kind == ItemKind::Folder) {
                classify(item.children);
            } else if (item.kind == ItemKind::Shortcut) {
                const auto found = gameVerdicts_.find(item.resolvedTarget);
                if (found != gameVerdicts_.end()) {
                    item.autoGame = found->second;
                } else {
                    item.autoGame = GameClassifier::LooksLikeGame(item.resolvedTarget, classifier_);
                    gameVerdicts_[item.resolvedTarget] = item.autoGame;
                }
            }
        }
    };
    for (LauncherSection& section : layout_.sections) {
        classify(section.items);
    }
    scanApplied_ = true;
    iconBitmaps_.clear();  // icon objects changed; rebuilt lazily
    RebuildLayout();
    SelectKey(key);
    return true;
}

LauncherOverlay::ItemLocation LauncherOverlay::Locate(const std::wstring& id) {
    ItemLocation loc;
    if (id.empty()) {
        return loc;
    }
    for (int s = 0; s < static_cast<int>(layout_.sections.size()); ++s) {
        auto& items = layout_.sections[s].items;
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            if (items[i].id == id) {
                loc.list = &items;
                loc.index = i;
                loc.section = s;
                return loc;
            }
            if (items[i].kind == ItemKind::Folder) {
                auto& children = items[i].children;
                for (int c = 0; c < static_cast<int>(children.size()); ++c) {
                    if (children[c].id == id) {
                        loc.list = &children;
                        loc.index = c;
                        loc.section = s;
                        loc.folderId = items[i].id;
                        return loc;
                    }
                }
            }
        }
    }
    return loc;
}

LauncherItem* LauncherOverlay::OpenFolder() {
    if (openFolderId_.empty()) {
        return nullptr;
    }
    LauncherItem* folder = Locate(openFolderId_).Item();
    return (folder && folder->kind == ItemKind::Folder) ? folder : nullptr;
}

void LauncherOverlay::BuildViews() {
    views_.clear();
    if (!openFolderId_.empty()) {
        const ItemLocation loc = Locate(openFolderId_);
        LauncherItem* folder = loc.Item();
        if (folder && folder->kind == ItemKind::Folder) {
            views_.push_back({loc.section, folder->name, &folder->children, L"This folder is empty"});
            return;
        }
        openFolderId_.clear();
    }
    for (int s = 0; s < static_cast<int>(layout_.sections.size()); ++s) {
        LauncherSection& section = layout_.sections[s];
        views_.push_back({s, section.name, &section.items,
                          section.fixed ? L"Shortcuts on your desktop will appear here"
                                        : L"Empty section. Use START › Move to bring tiles here"});
    }
}

void LauncherOverlay::RebuildLayout() {
    BuildViews();
    placed_.clear();
    sectionLayouts_.clear();
    if (width_ < 100.0f || height_ < 100.0f) {
        selected_ = -1;
        return;
    }

    sidePad_ = std::round(height_ * 0.07f);
    gridTop_ = std::round(height_ * 0.25f);
    gap_ = (std::max)(8.0f, std::round(height_ * 0.016f));
    const float gridHeight = height_ * 0.56f;
    cell_ = std::floor((gridHeight - gap_ * (kRows - 1)) / kRows);
    const float sectionGap = std::round(cell_ * 0.55f);
    const float step = cell_ + gap_;

    float x = sidePad_;
    for (int v = 0; v < static_cast<int>(views_.size()); ++v) {
        // Every tile has a stored grid position; new/displaced ones get the
        // nearest free spot (the tile being moved or resized wins overlaps).
        auto& items = *views_[v].items;
        ResolveGridPositions(items, kRows, pinnedId_);

        int columns = 0;
        for (int t = 0; t < static_cast<int>(items.size()); ++t) {
            const LauncherItem& item = items[t];
            const int w = TileCellsWide(item.size);
            const int h = TileCellsTall(item.size);
            columns = (std::max)(columns, item.col + w);
            PlacedTile placed;
            placed.view = v;
            placed.index = t;
            placed.rect.left = x + item.col * step;
            placed.rect.top = gridTop_ + item.row * step;
            placed.rect.right = placed.rect.left + w * cell_ + (w - 1) * gap_;
            placed.rect.bottom = placed.rect.top + h * cell_ + (h - 1) * gap_;
            placed_.push_back(placed);
        }
        if (moving_ && v == moveView_) {
            // Leave room for the cursor when it hovers past the last column.
            columns = (std::max)(columns, moveCol_ + TileCellsWide(movingItem_.size));
        }

        const float sectionWidth = columns > 0 ? columns * cell_ + (columns - 1) * gap_ : 2 * cell_ + gap_;
        sectionLayouts_.push_back({x, sectionWidth});

        if (items.empty()) {
            // Selectable placeholder so LB/RB and the d-pad can reach empty sections.
            PlacedTile placeholder;
            placeholder.view = v;
            placeholder.index = -1;
            placeholder.rect = D2D1_RECT_F{x, gridTop_, x + sectionWidth, gridTop_ + cell_};
            placed_.push_back(placeholder);
        }
        x += sectionWidth + sectionGap;
    }

    if (selected_ >= static_cast<int>(placed_.size())) {
        selected_ = placed_.empty() ? -1 : static_cast<int>(placed_.size()) - 1;
    }
}

void LauncherOverlay::Commit(const std::wstring& selectKey) {
    layout_.Save();
    RebuildLayout();
    SelectKey(selectKey);
    UpdateScrollTarget();
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

std::wstring LauncherOverlay::SelectedKey() const {
    if (selected_ < 0 || selected_ >= static_cast<int>(placed_.size()) || views_.empty()) {
        return {};
    }
    const PlacedTile& placed = placed_[selected_];
    const ViewSection& view = views_[placed.view];
    if (placed.index < 0) {
        return L"#" + layout_.sections[view.section].id;
    }
    return (*view.items)[placed.index].id;
}

void LauncherOverlay::SelectKey(const std::wstring& key) {
    if (!key.empty()) {
        for (int i = 0; i < static_cast<int>(placed_.size()); ++i) {
            const PlacedTile& placed = placed_[i];
            const ViewSection& view = views_[placed.view];
            const std::wstring candidate = placed.index < 0 ? L"#" + layout_.sections[view.section].id
                                                            : (*view.items)[placed.index].id;
            if (candidate == key) {
                selected_ = i;
                return;
            }
        }
    }
    // Not found (e.g. removed): keep the same slot, which now shows a neighbour.
    if (placed_.empty()) {
        selected_ = -1;
    } else {
        selected_ = (std::clamp)(selected_, 0, static_cast<int>(placed_.size()) - 1);
    }
}

const LauncherItem* LauncherOverlay::SelectedItem() const {
    if (selected_ < 0 || selected_ >= static_cast<int>(placed_.size())) {
        return nullptr;
    }
    const PlacedTile& placed = placed_[selected_];
    return placed.index < 0 ? nullptr : &(*views_[placed.view].items)[placed.index];
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

void LauncherOverlay::Update(const LauncherInput& input) {
    if (!isOpen_) {
        return;
    }

    const bool lbPressed = input.lbDown && !lbPrevDown_;
    lbPrevDown_ = input.lbDown;
    int dx = 0;
    int dy = 0;
    const bool hasDirection = ReadDirection(input, dx, dy);
    if (!hasDirection) {
        dx = 0;
        dy = 0;
    }
    if (jobBlocking_) {
        return;  // a silent uninstall is running: the progress panel owns the screen
    }

    if (!menus_.empty()) {
        HandleMenuInput(input, dx, dy);
        return;
    }
    if (moving_) {
        HandleMoveInput(input, dx, dy, lbPressed);
        return;
    }

    if (input.menu) {
        OpenItemMenu();
        return;
    }
    if (input.accept) {
        ActivateSelected();
        return;
    }
    if (input.back) {
        if (!openFolderId_.empty()) {
            LeaveFolder();
        }
        return;
    }

    // LB: short tap = previous section, hold = leave the launcher (the same
    // gesture that opened it).
    if (!input.lbDown) {
        if (lbArmed_ && lbWasDown_ && !lbHoldTriggered_) {
            JumpSection(-1);
        }
        lbArmed_ = true;
        lbWasDown_ = false;
        lbHoldTriggered_ = false;
    } else if (lbArmed_) {
        const ULONGLONG now = GetTickCount64();
        if (!lbWasDown_) {
            lbWasDown_ = true;
            lbDownSinceMs_ = now;
        } else if (!lbHoldTriggered_ && now - lbDownSinceMs_ >= kExitHoldMs) {
            lbHoldTriggered_ = true;
            SoundFx::Play(SoundFx::Sound::Close);
            Close();
            return;
        }
    }

    if (input.nextSection) {
        JumpSection(1);
    }
    if (hasDirection) {
        MoveSelection(dx, dy);
    }
}

bool LauncherOverlay::ReadDirection(const LauncherInput& input, int& dx, int& dy) {
    dx = 0;
    dy = 0;
    if (input.up) { dy = -1; return true; }
    if (input.down) { dy = 1; return true; }
    if (input.left) { dx = -1; return true; }
    if (input.right) { dx = 1; return true; }

    const float ax = std::fabs(input.stickX);
    const float ay = std::fabs(input.stickY);
    const float magnitude = (std::max)(ax, ay);
    if (magnitude < kStickNeutral) {
        stickDirX_ = 0;
        stickDirY_ = 0;
        stickCooldown_ = 0;
        return false;
    }
    if (magnitude < kStickThreshold) {
        return false;  // hysteresis band
    }
    if (ax >= ay) {
        dx = input.stickX > 0.0f ? 1 : -1;
    } else {
        dy = input.stickY > 0.0f ? 1 : -1;
    }

    if (dx == stickDirX_ && dy == stickDirY_) {
        if (stickCooldown_ > 0) {
            --stickCooldown_;
            return false;
        }
        stickCooldown_ = kStickRepeatFrames;
        return true;
    }
    stickDirX_ = dx;
    stickDirY_ = dy;
    stickCooldown_ = kStickFirstRepeatFrames;
    return true;
}

int LauncherOverlay::FindNeighbor(int from, int dx, int dy) const {
    if (from < 0 || from >= static_cast<int>(placed_.size())) {
        return -1;
    }
    // Spatial navigation: nearest tile whose centre lies in the requested
    // direction, penalising sideways drift. Works with mixed tile sizes and
    // across section boundaries.
    const D2D1_RECT_F& current = placed_[from].rect;
    const float cx = CenterX(current);
    const float cy = CenterY(current);

    int best = -1;
    float bestScore = FLT_MAX;
    for (int i = 0; i < static_cast<int>(placed_.size()); ++i) {
        if (i == from) {
            continue;
        }
        const float ddx = CenterX(placed_[i].rect) - cx;
        const float ddy = CenterY(placed_[i].rect) - cy;
        const float primary = dx != 0 ? ddx * static_cast<float>(dx) : ddy * static_cast<float>(dy);
        const float secondary = dx != 0 ? std::fabs(ddy) : std::fabs(ddx);
        if (primary <= 1.0f) {
            continue;
        }
        const float score = primary + secondary * 2.0f;
        if (score < bestScore) {
            bestScore = score;
            best = i;
        }
    }
    return best;
}

void LauncherOverlay::MoveSelection(int dx, int dy) {
    const int next = FindNeighbor(selected_, dx, dy);
    if (next >= 0) {
        selected_ = next;
        UpdateScrollTarget();
        SoundFx::Play(SoundFx::Sound::Move);
    }
}

void LauncherOverlay::JumpSection(int direction) {
    if (selected_ < 0 || selected_ >= static_cast<int>(placed_.size())) {
        return;
    }
    const int currentView = placed_[selected_].view;
    const float cy = CenterY(placed_[selected_].rect);
    const int viewCount = static_cast<int>(views_.size());

    for (int v = currentView + direction; v >= 0 && v < viewCount; v += direction) {
        int best = -1;
        float bestScore = FLT_MAX;
        for (int i = 0; i < static_cast<int>(placed_.size()); ++i) {
            if (placed_[i].view != v) {
                continue;
            }
            // Same height as before, as far left in the section as possible.
            const float score = std::fabs(CenterY(placed_[i].rect) - cy) +
                                (placed_[i].rect.left - sectionLayouts_[v].x) * 0.5f;
            if (score < bestScore) {
                bestScore = score;
                best = i;
            }
        }
        if (best >= 0) {
            selected_ = best;
            UpdateScrollTarget();
            SoundFx::Play(SoundFx::Sound::Move);
            return;
        }
    }
}

void LauncherOverlay::ActivateSelected() {
    const LauncherItem* item = SelectedItem();
    if (!item) {
        return;
    }
    if (item->kind == ItemKind::Folder) {
        SoundFx::Play(SoundFx::Sound::Select);
        EnterFolder(item->id);
        return;
    }
    const std::wstring target = item->target;
    const std::wstring args = item->args;
    const bool isGame = item->IsGame();
    const std::wstring watchFolder = isGame ? GameClassifier::WatchFolder(item->resolvedTarget, classifier_)
                                            : GameClassifier::AppWatchFolder(item->resolvedTarget, item->target);
    // We're the foreground process right now: let whatever starts next take the
    // foreground, otherwise Windows' focus lock opens it behind other windows.
    AllowSetForegroundWindow(ASFW_ANY);
    SoundFx::Play(SoundFx::Sound::Launch);
    Close();
    if (launchHandler_) {
        // Before launching: a game needs game mode before it looks for a
        // controller; an app's existing windows must be noted first.
        launchHandler_(isGame, watchFolder);
    }
    if (!ShellLaunch::LaunchAsDesktopUser(target, args)) {
        SoundFx::Play(SoundFx::Sound::Error);
    }
}

void LauncherOverlay::EnterFolder(const std::wstring& folderId) {
    openFolderId_ = folderId;
    RebuildLayout();
    selected_ = placed_.empty() ? -1 : 0;
    scrollTarget_ = 0.0f;
    SnapAnimation();
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void LauncherOverlay::LeaveFolder() {
    SoundFx::Play(SoundFx::Sound::Back);
    const std::wstring folderId = openFolderId_;
    openFolderId_.clear();
    RebuildLayout();
    SelectKey(folderId);
    UpdateScrollTarget();
    SnapAnimation();
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void LauncherOverlay::UpdateScrollTarget() {
    if (selected_ < 0 || selected_ >= static_cast<int>(placed_.size())) {
        scrollTarget_ = 0.0f;
        return;
    }

    const PlacedTile& placed = placed_[selected_];
    float left = placed.rect.left;
    const SectionLayout& section = sectionLayouts_[placed.view];
    if (left - section.x < cell_) {
        left = section.x;  // keep the section title in view at its first column
    }

    const float viewLeft = sidePad_;
    const float viewRight = width_ - sidePad_;
    float target = scrollTarget_;
    if (left - target < viewLeft) {
        target = left - viewLeft;
    }
    if (placed.rect.right - target > viewRight) {
        target = placed.rect.right - viewRight;
    }
    scrollTarget_ = (std::max)(0.0f, target);
}

void LauncherOverlay::SnapAnimation() {
    scrollX_ = scrollTarget_;
    if (selected_ >= 0 && selected_ < static_cast<int>(placed_.size())) {
        selRect_ = placed_[selected_].rect;
    }
}

bool LauncherOverlay::StepAnimation() {
    // Time-based easing: the same speed whatever the frame rate (a 4K TV may
    // render slower than the 16 ms timer). ~90% of the way in about 75 ms.
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    double dt = lastAnimCounter_ ? static_cast<double>(now.QuadPart - lastAnimCounter_) / perfFrequency_ : 0.016;
    lastAnimCounter_ = now.QuadPart;
    dt = (std::min)(dt, 0.1);
    const float k = static_cast<float>(1.0 - std::exp(-dt / kAnimTimeConstant));

    bool moving = false;
    auto approach = [&moving, k](float& value, float target) {
        const float delta = target - value;
        if (delta == 0.0f) {
            return;
        }
        moving = true;
        if (std::fabs(delta) < 0.5f) {
            value = target;
        } else {
            value += delta * k;
        }
    };

    approach(scrollX_, scrollTarget_);
    if (selected_ >= 0 && selected_ < static_cast<int>(placed_.size())) {
        const D2D1_RECT_F& target = placed_[selected_].rect;
        approach(selRect_.left, target.left);
        approach(selRect_.top, target.top);
        approach(selRect_.right, target.right);
        approach(selRect_.bottom, target.bottom);
    }
    return moving;
}

// ---------------------------------------------------------------------------
// Options menu (START)
// ---------------------------------------------------------------------------

void LauncherOverlay::OpenItemMenu() {
    if (selected_ < 0 || selected_ >= static_cast<int>(placed_.size())) {
        return;
    }
    lbArmed_ = false;
    const PlacedTile placed = placed_[selected_];
    const int section = views_[placed.view].section;

    Menu menu;
    if (placed.index >= 0) {
        const LauncherItem& item = (*views_[placed.view].items)[placed.index];
        const std::wstring id = item.id;
        const bool isFolder = item.kind == ItemKind::Folder;
        const bool isWebsite = item.kind == ItemKind::Website;
        menu.title = item.name;
        menu.entries.push_back({isFolder ? L"Open folder" : L"Open", [this]() { ActivateSelected(); }});
        menu.entries.push_back({L"Move", [this]() { BeginMove(); }});
        menu.entries.push_back({L"Size", [this, id]() { PushSizeMenu(id); }, true});
        menu.entries.push_back({L"Rename", [this, id]() { RequestRenameItem(id); }});
        if (!isFolder && !isWebsite) {  // websites show their own site icon, no covers
            const ArtKind kind = KindForSize(item.size);
            const bool hasArt = ArtFor(item, kind) != nullptr;
            if (item.artOff) {
                menu.entries.push_back({L"Use cover", [this, id]() {
                    if (LauncherItem* target = Locate(id).Item()) {
                        target->artOff = false;
                        ResetArt(id);
                        Commit(id);
                    }
                }});
            } else if (hasArt) {
                if (ArtVariantCount(item, kind) > 1) {
                    menu.entries.push_back({L"Next cover", [this, id, kind]() {
                        if (LauncherItem* target = Locate(id).Item()) {
                            const int k = static_cast<int>(kind);
                            const int count = (std::max)(1, ArtVariantCount(*target, kind));
                            target->artVariant[k] = (target->artVariant[k] + 1) % count;
                            Commit(id);  // the timer requests the new variant
                        }
                    }});
                }
                menu.entries.push_back({L"Use icon", [this, id]() {
                    if (LauncherItem* target = Locate(id).Item()) {
                        target->artOff = true;
                        Commit(id);
                    }
                }});
            } else {
                menu.entries.push_back({L"Find cover", [this, id]() {
                    if (LauncherItem* target = Locate(id).Item()) {
                        target->artForce = true;
                        target->artOff = false;
                        ResetArt(id);
                        Commit(id);
                    }
                }});
            }
        }
        if (!isFolder && item.kind == ItemKind::Shortcut && item.IsGame()) {
            menu.entries.push_back({L"Uninstall", [this, id]() { PushUninstallMenu(id); }, true});
        }
        if (!isFolder && !isWebsite) {
            const bool game = item.IsGame();
            menu.entries.push_back({game ? L"Treat as app (no game mode)" : L"Treat as game (game mode)",
                                    [this, id, game]() {
                                        if (LauncherItem* target = Locate(id).Item()) {
                                            target->gameOverride = game ? 2 : 1;
                                            ResetArt(id);  // games may search covers more loosely
                                            Commit(id);
                                        }
                                    }});
        }
        if (!isFolder) {
            if (openFolderId_.empty()) {
                menu.entries.push_back({L"Add to folder", [this, id]() { PushFolderMenu(id); }, true});
            } else {
                menu.entries.push_back({L"Move out of folder", [this, id]() { MoveOutOfFolder(id); }});
            }
        }
        menu.entries.push_back({isFolder ? L"Ungroup folder" : L"Remove from launcher",
                                [this, id]() { RemoveItem(id); }});
    } else {
        menu.title = views_[placed.view].name;
    }
    if (openFolderId_.empty()) {
        menu.entries.push_back({L"Section", [this, section]() { PushSectionMenu(section); }, true});
    }
    menu.entries.push_back({layout_.sounds ? L"Sounds: on" : L"Sounds: off", [this]() {
        layout_.sounds = !layout_.sounds;
        SoundFx::SetEnabled(layout_.sounds);
        layout_.Save();
        SoundFx::Play(SoundFx::Sound::Select);  // audible confirmation when turned on
    }});
    if (menu.entries.empty()) {
        return;
    }
    menus_.assign(1, std::move(menu));
    SoundFx::Play(SoundFx::Sound::MenuOpen);
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void LauncherOverlay::PushSizeMenu(const std::wstring& id) {
    const LauncherItem* item = Locate(id).Item();
    if (!item) {
        return;
    }
    static const TileSize kSizes[] = {TileSize::Small, TileSize::Wide, TileSize::Tall, TileSize::Large};
    static const wchar_t* kLabels[] = {L"Small  (1×1)", L"Wide  (2×1)", L"Tall  (1×2)",
                                       L"Large  (2×2)"};
    Menu menu;
    menu.title = L"Size";
    for (int i = 0; i < 4; ++i) {
        const TileSize size = kSizes[i];
        menu.entries.push_back({kLabels[i],
                                [this, id, size]() {
                                    if (LauncherItem* target = Locate(id).Item()) {
                                        target->size = size;
                                        pinnedId_ = id;  // the resized tile stays; neighbours make room
                                        Commit(id);
                                        pinnedId_.clear();
                                    }
                                },
                                false, item->size == size});
        if (item->size == size) {
            menu.selected = i;
        }
    }
    menus_.push_back(std::move(menu));
}

void LauncherOverlay::PushFolderMenu(const std::wstring& id) {
    const ItemLocation loc = Locate(id);
    if (!loc.list || loc.section < 0) {
        return;
    }
    Menu menu;
    menu.title = L"Add to folder";
    menu.entries.push_back({L"New folder", [this, id]() { NewFolderWith(id); }});
    for (const LauncherItem& item : layout_.sections[loc.section].items) {
        if (item.kind == ItemKind::Folder) {
            const std::wstring folderId = item.id;
            menu.entries.push_back({item.name, [this, id, folderId]() { AddToFolder(id, folderId); }});
        }
    }
    menus_.push_back(std::move(menu));
}

void LauncherOverlay::PushSectionMenu(int section) {
    if (section < 0 || section >= static_cast<int>(layout_.sections.size())) {
        return;
    }
    const LauncherSection& s = layout_.sections[section];
    const std::wstring sid = s.id;
    auto indexOf = [this](const std::wstring& sectionId) {
        for (int i = 0; i < static_cast<int>(layout_.sections.size()); ++i) {
            if (layout_.sections[i].id == sectionId) {
                return i;
            }
        }
        return -1;
    };

    Menu menu;
    menu.title = s.name;
    menu.entries.push_back({L"Add website", [this, sid]() { AddWebsite(sid); }});
    if (phoneHandler_) {
        menu.entries.push_back({L"Phone remote (QR code)", [this]() { phoneHandler_(); }});
    }
    menu.entries.push_back({L"New section", [this, sid, indexOf]() { NewSectionAfter(indexOf(sid)); }});
    if (!s.fixed) {
        menu.entries.push_back({L"Rename section", [this, sid]() { RequestRenameSection(sid); }});
    }
    if (section > 0) {
        menu.entries.push_back({L"Move section left", [this, sid, indexOf]() { MoveSection(indexOf(sid), -1); }});
    }
    if (section + 1 < static_cast<int>(layout_.sections.size())) {
        menu.entries.push_back({L"Move section right", [this, sid, indexOf]() { MoveSection(indexOf(sid), 1); }});
    }
    if (!s.fixed) {
        menu.entries.push_back({L"Delete section", [this, sid, indexOf]() { DeleteSection(indexOf(sid)); }});
    }
    if (!layout_.hiddenShortcuts.empty()) {
        menu.entries.push_back({L"Show removed shortcuts (" + std::to_wstring(layout_.hiddenShortcuts.size()) + L")",
                                [this]() {
                                    const std::wstring key = SelectedKey();
                                    layout_.hiddenShortcuts.clear();
                                    layout_.MergeScan(lastScan_);
                                    iconBitmaps_.clear();
                                    Commit(key);
                                }});
    }
    menus_.push_back(std::move(menu));
}

void LauncherOverlay::HandleMenuInput(const LauncherInput& input, int /*dx*/, int dy) {
    Menu& menu = menus_.back();
    if (input.back) {
        menus_.pop_back();
        SoundFx::Play(SoundFx::Sound::Back);
    } else if (input.menu) {
        menus_.clear();
        SoundFx::Play(SoundFx::Sound::Back);
    } else if (dy != 0 && !menu.entries.empty()) {
        const int n = static_cast<int>(menu.entries.size());
        menu.selected = (menu.selected + dy + n) % n;
        SoundFx::Play(SoundFx::Sound::Move);
    } else if (input.accept && menu.selected >= 0 && menu.selected < static_cast<int>(menu.entries.size())) {
        SoundFx::Play(SoundFx::Sound::Select);  // an action may follow with its own sound
        const MenuEntry entry = menu.entries[menu.selected];  // copy: the action may change menus_
        if (!entry.submenu) {
            menus_.clear();
        }
        if (entry.action) {
            entry.action();
        }
    }
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

// ---------------------------------------------------------------------------
// Editing
// ---------------------------------------------------------------------------

void LauncherOverlay::BeginMove() {
    const LauncherItem* item = SelectedItem();
    if (!item || selected_ < 0) {
        return;
    }
    moving_ = true;
    movingId_ = item->id;
    movingItem_ = *item;
    moveSnapshot_ = layout_.sections;
    moveView_ = placed_[selected_].view;
    moveCol_ = (std::max)(0, item->col);
    moveRow_ = (std::max)(0, item->row);
    hoverFolderId_.clear();
    lbArmed_ = false;
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void LauncherOverlay::HandleMoveInput(const LauncherInput& input, int dx, int dy, bool lbPressed) {
    if (input.back) {
        SoundFx::Play(SoundFx::Sound::Back);
        layout_.sections = std::move(moveSnapshot_);
        moveSnapshot_.clear();
        moving_ = false;
        hoverFolderId_.clear();
        RebuildLayout();
        SelectKey(movingId_);
        UpdateScrollTarget();
    } else if (input.accept || input.menu) {
        SoundFx::Play(SoundFx::Sound::Select);
        moving_ = false;
        moveSnapshot_.clear();
        if (!hoverFolderId_.empty()) {
            const std::wstring folderId = hoverFolderId_;
            hoverFolderId_.clear();
            if (LauncherItem* folder = Locate(folderId).Item()) {
                LauncherItem item = movingItem_;
                item.col = -1;
                item.row = -1;
                folder->children.push_back(std::move(item));
            }
            Commit(folderId);
        } else {
            Commit(movingId_);
        }
    } else if ((input.nextSection || lbPressed) && openFolderId_.empty()) {
        const int target = moveView_ + (input.nextSection ? 1 : -1);
        if (target >= 0 && target < static_cast<int>(views_.size())) {
            moveView_ = target;
            moveCol_ = 0;
            ApplyMovePreview();
            SoundFx::Play(SoundFx::Sound::Move);
        }
    } else if (dx != 0 || dy != 0) {
        MoveCursor(dx, dy);
    }
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

int LauncherOverlay::ColumnsWithoutMoving(int view) const {
    if (view < 0 || view >= static_cast<int>(views_.size())) {
        return 0;
    }
    int columns = 0;
    for (const LauncherItem& item : *views_[view].items) {
        if (item.id != movingId_) {
            columns = (std::max)(columns, item.col + TileCellsWide(item.size));
        }
    }
    return columns;
}

void LauncherOverlay::MoveCursor(int dx, int dy) {
    const int h = TileCellsTall(movingItem_.size);
    int col = moveCol_ + dx;
    const int row = (std::clamp)(moveRow_ + dy, 0, kRows - h);
    const bool home = openFolderId_.empty();

    if (col < 0) {
        if (home && moveView_ > 0) {
            --moveView_;  // into the previous section, after its last column
            col = ColumnsWithoutMoving(moveView_);
        } else {
            col = 0;
        }
    } else if (col > ColumnsWithoutMoving(moveView_)) {
        if (home && moveView_ + 1 < static_cast<int>(views_.size())) {
            ++moveView_;  // into the next section, at its start
            col = 0;
        } else {
            col = ColumnsWithoutMoving(moveView_);
        }
    }
    moveCol_ = col;
    moveRow_ = row;
    ApplyMovePreview();
    SoundFx::Play(SoundFx::Sound::Move);
}

void LauncherOverlay::ApplyMovePreview() {
    // Always start from the arrangement before the move, so tiles the cursor
    // passes over go back to their place once it moves on.
    layout_.sections = moveSnapshot_;
    const ItemLocation from = Locate(movingId_);
    if (from.list) {
        from.list->erase(from.list->begin() + from.index);
    }
    BuildViews();
    if (views_.empty()) {
        return;
    }
    moveView_ = (std::clamp)(moveView_, 0, static_cast<int>(views_.size()) - 1);
    std::vector<LauncherItem>& list = *views_[moveView_].items;

    // Over a folder: park there (A drops the tile inside) instead of displacing it.
    hoverFolderId_.clear();
    if (movingItem_.kind != ItemKind::Folder && openFolderId_.empty()) {
        for (const LauncherItem& item : list) {
            if (item.kind == ItemKind::Folder && moveCol_ >= item.col &&
                moveCol_ < item.col + TileCellsWide(item.size) && moveRow_ >= item.row &&
                moveRow_ < item.row + TileCellsTall(item.size)) {
                hoverFolderId_ = item.id;
                break;
            }
        }
    }
    if (hoverFolderId_.empty()) {
        LauncherItem item = movingItem_;
        item.col = moveCol_;
        item.row = moveRow_;
        list.push_back(std::move(item));
        pinnedId_ = movingId_;
    }
    RebuildLayout();
    pinnedId_.clear();
    SelectKey(hoverFolderId_.empty() ? movingId_ : hoverFolderId_);
    UpdateScrollTarget();
}

D2D1_RECT_F LauncherOverlay::MoveCursorRect() const {
    const float step = cell_ + gap_;
    const float x = moveView_ < static_cast<int>(sectionLayouts_.size()) ? sectionLayouts_[moveView_].x : sidePad_;
    const int w = TileCellsWide(movingItem_.size);
    const int h = TileCellsTall(movingItem_.size);
    D2D1_RECT_F r;
    r.left = x + moveCol_ * step;
    r.top = gridTop_ + moveRow_ * step;
    r.right = r.left + w * cell_ + (w - 1) * gap_;
    r.bottom = r.top + h * cell_ + (h - 1) * gap_;
    return r;
}

void LauncherOverlay::RequestRenameItem(const std::wstring& id) {
    const LauncherItem* item = Locate(id).Item();
    if (!item || !renameHandler_) {
        return;
    }
    renameHandler_(item->kind == ItemKind::Folder ? L"Folder name" : L"Tile name", item->name,
                   [this, id](const std::wstring& text) {
                       if (LauncherItem* target = Locate(id).Item()) {
                           target->name = text;
                           target->customName = true;
                           Commit(id);
                       }
                   });
}

void LauncherOverlay::RequestRenameSection(const std::wstring& sectionId) {
    if (!renameHandler_) {
        return;
    }
    for (const LauncherSection& section : layout_.sections) {
        if (section.id == sectionId && !section.fixed) {
            renameHandler_(L"Section name", section.name, [this, sectionId](const std::wstring& text) {
                for (LauncherSection& s : layout_.sections) {
                    if (s.id == sectionId) {
                        s.name = text;
                    }
                }
                Commit(SelectedKey());
            });
            return;
        }
    }
}

void LauncherOverlay::RemoveItem(const std::wstring& id) {
    const ItemLocation loc = Locate(id);
    LauncherItem* item = loc.Item();
    if (!item) {
        return;
    }
    if (item->kind == ItemKind::Folder) {
        // Ungroup: the folder's tiles take its place.
        std::vector<LauncherItem> children = std::move(item->children);
        const int folderCol = item->col;
        for (LauncherItem& child : children) {
            child.col = folderCol;  // nearest free spots from where the folder was
            child.row = -1;
        }
        loc.list->erase(loc.list->begin() + loc.index);
        const std::wstring firstId = children.empty() ? std::wstring() : children.front().id;
        loc.list->insert(loc.list->begin() + loc.index, std::make_move_iterator(children.begin()),
                         std::make_move_iterator(children.end()));
        Commit(firstId);
        return;
    }
    if (item->kind == ItemKind::Shortcut) {
        // Remember it so the next desktop scan doesn't bring it back.
        layout_.hiddenShortcuts.push_back(ToLower(item->target));
    }
    loc.list->erase(loc.list->begin() + loc.index);
    Commit(std::wstring());
}

void LauncherOverlay::NewFolderWith(const std::wstring& id) {
    const ItemLocation loc = Locate(id);
    LauncherItem* item = loc.Item();
    if (!item || !loc.folderId.empty()) {
        return;
    }
    LauncherItem folder;
    folder.id = layout_.NewId();
    folder.kind = ItemKind::Folder;
    folder.name = L"Folder";
    folder.color = kColFolder;
    folder.size = TileSize::Small;
    folder.col = item->col;  // the folder takes the tile's spot
    folder.row = item->row;
    const std::wstring folderId = folder.id;
    item->col = -1;
    item->row = -1;
    folder.children.push_back(std::move(*item));
    (*loc.list)[static_cast<size_t>(loc.index)] = std::move(folder);
    Commit(folderId);
    RequestRenameItem(folderId);
}

void LauncherOverlay::AddToFolder(const std::wstring& id, const std::wstring& folderId) {
    const ItemLocation loc = Locate(id);
    if (!loc.list || id == folderId) {
        return;
    }
    LauncherItem moving = std::move(*loc.Item());
    loc.list->erase(loc.list->begin() + loc.index);
    LauncherItem* folder = Locate(folderId).Item();
    if (!folder) {
        loc.list->insert(loc.list->begin() + loc.index, std::move(moving));  // shouldn't happen
        return;
    }
    moving.col = -1;
    moving.row = -1;
    folder->children.push_back(std::move(moving));
    Commit(folderId);
}

void LauncherOverlay::MoveOutOfFolder(const std::wstring& id) {
    const ItemLocation loc = Locate(id);
    if (!loc.list || loc.folderId.empty()) {
        return;
    }
    LauncherItem moving = std::move(*loc.Item());
    loc.list->erase(loc.list->begin() + loc.index);
    const ItemLocation folder = Locate(loc.folderId);
    if (!folder.list) {
        return;
    }
    moving.col = (*folder.list)[static_cast<size_t>(folder.index)].col;  // nearest free spot after the folder
    moving.row = -1;
    folder.list->insert(folder.list->begin() + folder.index + 1, std::move(moving));
    Commit(std::wstring());
}

namespace {

// "youtube.com/feed" -> "https://youtube.com/feed"; empty if it doesn't look like an address.
std::wstring NormalizeWebAddress(std::wstring text) {
    while (!text.empty() && text.front() == L' ') text.erase(text.begin());
    while (!text.empty() && text.back() == L' ') text.pop_back();
    if (text.empty() || text.find(L' ') != std::wstring::npos) {
        return {};
    }
    if (text.find(L"://") == std::wstring::npos) {
        text = L"https://" + text;
    }
    const std::wstring lower = ToLower(text);
    if (lower.rfind(L"http://", 0) != 0 && lower.rfind(L"https://", 0) != 0) {
        return {};  // only web pages: nothing that could run a program
    }
    const size_t hostStart = text.find(L"://") + 3;
    const std::wstring host = text.substr(hostStart, text.find_first_of(L"/?#", hostStart) - hostStart);
    if (host.empty() || (host.find(L'.') == std::wstring::npos && ToLower(host).rfind(L"localhost", 0) != 0)) {
        return {};
    }
    return text;
}

// "https://www.youtube.com/feed" -> "Youtube"
std::wstring SuggestWebsiteName(const std::wstring& url) {
    const size_t hostStart = url.find(L"://") + 3;
    std::wstring host = url.substr(hostStart, url.find_first_of(L"/?#:", hostStart) - hostStart);
    if (ToLower(host).rfind(L"www.", 0) == 0) {
        host = host.substr(4);
    }
    std::wstring name = host.substr(0, host.find(L'.'));
    if (!name.empty()) {
        name[0] = static_cast<wchar_t>(std::towupper(name[0]));
    }
    return name.empty() ? host : name;
}

}  // namespace

void LauncherOverlay::AddWebsite(const std::wstring& sectionId) {
    if (!renameHandler_) {
        return;
    }
    // Two prompts in a row: the address, then a name (pre-filled from the address).
    renameHandler_(L"Website address", L"", [this, sectionId](const std::wstring& text) {
        const std::wstring url = NormalizeWebAddress(text);
        if (url.empty()) {
            SoundFx::Play(SoundFx::Sound::Error);
            return;
        }
        renameHandler_(L"Website name", SuggestWebsiteName(url), [this, sectionId, url](const std::wstring& name) {
            LauncherItem item;
            item.id = layout_.NewId();
            item.kind = ItemKind::Website;
            item.name = name;
            item.target = url;
            item.color = 0x2F5D9E;
            const std::wstring id = item.id;
            LauncherSection* section = &layout_.NewSection();
            for (LauncherSection& s : layout_.sections) {
                if (s.id == sectionId) {
                    section = &s;
                }
            }
            section->items.push_back(std::move(item));  // first free spot in that section
            Commit(id);
            SoundFx::Play(SoundFx::Sound::Select);
        });
    });
}

void LauncherOverlay::NewSectionAfter(int section) {
    if (section < 0) {
        return;
    }
    LauncherSection fresh;
    fresh.id = layout_.NewId();
    fresh.name = layout_.NextSectionName();
    const std::wstring sid = fresh.id;
    const int at = (std::min)(section + 1, static_cast<int>(layout_.sections.size()));
    layout_.sections.insert(layout_.sections.begin() + at, std::move(fresh));
    Commit(L"#" + sid);
    RequestRenameSection(sid);
}

void LauncherOverlay::DeleteSection(int section) {
    if (section < 0 || section >= static_cast<int>(layout_.sections.size()) || layout_.sections[section].fixed) {
        return;
    }
    // Its tiles go back to "New" rather than disappearing.
    auto& fresh = layout_.NewSection().items;
    auto& items = layout_.sections[section].items;
    for (LauncherItem& item : items) {
        item.col = -1;  // re-placed in the free spots of "New"
        item.row = -1;
    }
    fresh.insert(fresh.end(), std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
    layout_.sections.erase(layout_.sections.begin() + section);
    Commit(std::wstring());
}

void LauncherOverlay::PushUninstallMenu(const std::wstring& id) {
    const LauncherItem* item = Locate(id).Item();
    if (!item) {
        return;
    }
    const std::wstring folder = GameClassifier::WatchFolder(item->resolvedTarget, classifier_);
    pendingPlan_ = PlanUninstall(item->resolvedTarget, folder, gameFolders_);
    pendingName_ = item->name;
    pendingShortcut_ = item->target;
    pendingExe_ = item->resolvedTarget.find(L"://") == std::wstring::npos ? item->resolvedTarget : std::wstring();

    Menu menu;
    switch (pendingPlan_.kind) {
    case UninstallPlan::Kind::None: {
        const DWORD attributes = folder.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(folder.c_str());
        if (!folder.empty() && attributes == INVALID_FILE_ATTRIBUTES) {
            // Already gone (uninstalled or moved elsewhere): only the shortcut is left.
            menu.title = pendingName_ + L" isn't installed anymore (its folder is gone). Delete the shortcut?";
            const std::wstring shortcut = pendingShortcut_;
            menu.entries.push_back({L"Delete shortcut", [shortcut]() {
                DeleteFileW(shortcut.c_str());  // the desktop watcher then drops the tile
            }});
            menu.entries.push_back({L"Cancel", nullptr});
            menu.selected = 1;
        } else {
            menu.title = L"Can't uninstall " + pendingName_ +
                         L" from here. Use Windows Settings › Apps › Installed apps.";
            menu.entries.push_back({L"OK", nullptr});
        }
        break;
    }
    case UninstallPlan::Kind::RecycleOnly:
        menu.title = L"No uninstaller found for " + pendingName_ + L". Move its folder to the Recycle Bin?\n" +
                     pendingPlan_.folder;
        menu.entries.push_back({L"Move to Recycle Bin", [this]() { StartUninstall(true); }});
        menu.entries.push_back({L"Cancel", nullptr});
        menu.selected = 1;  // the safe choice first
        break;
    default:
        menu.title = L"Uninstall " + pendingName_ + L"?\n" + pendingPlan_.description;
        menu.entries.push_back({L"Yes, uninstall", [this]() { StartUninstall(false); }});
        menu.entries.push_back({L"Cancel", nullptr});
        menu.selected = 1;
        break;
    }
    menus_.push_back(std::move(menu));
}

void LauncherOverlay::StartUninstall(bool recycleOnly) {
    job_.reset();  // a previous Steam/interactive watcher stops here
    job_ = std::make_unique<UninstallJob>(pendingPlan_, pendingShortcut_, pendingExe_);
    job_->SetOwnerWindow(hwnd_);  // any Windows prompt shows above the launcher
    jobName_ = pendingName_;
    jobReported_ = false;
    const bool handsOff = !recycleOnly && (pendingPlan_.kind == UninstallPlan::Kind::Steam ||
                                           pendingPlan_.kind == UninstallPlan::Kind::Interactive);
    if (handsOff) {
        // Steam's dialog / the uninstaller's wizard need the mouse: get out of the way.
        AllowSetForegroundWindow(ASFW_ANY);
        jobBlocking_ = false;
        job_->Start(recycleOnly);
        Close();
        return;
    }
    jobBlocking_ = true;
    job_->Start(recycleOnly);
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

bool LauncherOverlay::CheckUninstallJob() {
    if (!job_ || jobReported_ || !job_->IsDone()) {
        return false;
    }
    jobReported_ = true;
    jobBlocking_ = false;

    Menu menu;
    switch (job_->Outcome()) {
    case UninstallOutcome::Removed:
        SoundFx::Play(SoundFx::Sound::Select);
        menu.title = job_->Recycled() ? jobName_ + L": the folder was moved to the Recycle Bin."
                                      : jobName_ + L" was uninstalled.";
        menu.entries.push_back({L"OK", nullptr});
        break;
    case UninstallOutcome::Leftovers:
        menu.title = jobName_ + L" was uninstalled, but some files were left behind (maybe saved games):\n" +
                     job_->Plan().folder;
        if (job_->Plan().canRecycleFolder) {
            pendingPlan_ = job_->Plan();
            pendingName_ = jobName_;
            pendingShortcut_.clear();
            pendingExe_.clear();
            menu.entries.push_back({L"Keep them", nullptr});
            menu.entries.push_back({L"Move them to the Recycle Bin", [this]() { StartUninstall(true); }});
        } else {
            menu.entries.push_back({L"OK", nullptr});
        }
        break;
    case UninstallOutcome::Failed:
        SoundFx::Play(SoundFx::Sound::Error);
        menu.title = job_->Recycled()
            ? L"Couldn't move " + jobName_ + L"'s folder to the Recycle Bin (a file may be in use):\n" +
                  job_->Plan().folder
            : L"Couldn't uninstall " + jobName_ +
                  (job_->ExitCode() ? L" (error " + std::to_wstring(job_->ExitCode()) + L")." : L".");
        menu.entries.push_back({L"OK", nullptr});
        break;
    default:
        return true;  // handed off to Steam / the uninstaller: nothing to report
    }
    menus_.assign(1, std::move(menu));
    return true;
}

void LauncherOverlay::MoveSection(int section, int direction) {
    const int target = section + direction;
    if (section < 0 || target < 0 || target >= static_cast<int>(layout_.sections.size())) {
        return;
    }
    std::swap(layout_.sections[section], layout_.sections[target]);
    Commit(SelectedKey());
}

// ---------------------------------------------------------------------------
// Window
// ---------------------------------------------------------------------------

LRESULT CALLBACK LauncherOverlay::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LauncherOverlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<LauncherOverlay*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<LauncherOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT LauncherOverlay::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_SIZE: {
        width_ = static_cast<float>(LOWORD(lParam));
        height_ = static_cast<float>(HIWORD(lParam));
        if (target_) {
            target_->Resize(D2D1::SizeU(LOWORD(lParam), HIWORD(lParam)));
        }
        backdropShade_.Reset();  // its gradient spans the old height
        const std::wstring key = SelectedKey();
        RebuildLayout();
        CreateTextFormats();
        SelectKey(key);
        UpdateScrollTarget();
        SnapAnimation();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_TIMER:
        if (wParam == kAnimationTimerId && isOpen_) {
            bool dirty = false;
            if (ApplyShortcutScan()) {
                UpdateScrollTarget();  // a shortcut was added/removed while open
                dirty = true;
            }
            RequestArt();  // cheap: only tiles without a pending/served request
            dirty |= ApplyArtResults();
            dirty |= CheckUninstallJob();
            dirty |= UpdateHero();
            dirty |= jobBlocking_;  // animate the progress dots
            dirty |= StepAnimation();
            SYSTEMTIME now{};
            GetLocalTime(&now);
            if (now.wMinute != lastClockMinute_) {
                lastClockMinute_ = now.wMinute;
                dirty = true;
            }
            if (dirty) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        Render();
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_DISPLAYCHANGE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            SetCursor(nullptr);
            return TRUE;
        }
        break;

    case WM_KEYDOWN: {
        // Keyboard fallback (also works when no controller is connected).
        LauncherInput input;
        input.lbDown = lbPrevDown_;  // keep LB state unchanged
        switch (wParam) {
        case VK_LEFT:   input.left = true; break;
        case VK_RIGHT:  input.right = true; break;
        case VK_UP:     input.up = true; break;
        case VK_DOWN:   input.down = true; break;
        case VK_NEXT:   input.nextSection = true; break;
        case VK_RETURN: input.accept = true; break;
        case VK_APPS:
        case VK_F10:    input.menu = true; break;
        case VK_BACK:   input.back = true; break;
        case VK_ESCAPE:
            if (menus_.empty() && !moving_ && openFolderId_.empty()) {
                Close();
                return 0;
            }
            input.back = true;
            break;
        default:
            return 0;
        }
        Update(input);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_CLOSE:
        Close();
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

bool LauncherOverlay::CreateDeviceResources() {
    if (target_) {
        return true;
    }
    RECT rc{};
    GetClientRect(hwnd_, &rc);

    // 96 DPI so one Direct2D unit is one physical pixel; the layout is computed
    // in pixels from the window size.
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96.0f, 96.0f);
    const D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(
        hwnd_, D2D1::SizeU(static_cast<UINT32>(rc.right - rc.left), static_cast<UINT32>(rc.bottom - rc.top)));

    if (FAILED(d2dFactory_->CreateHwndRenderTarget(props, hwndProps, target_.GetAddressOf()))) {
        return false;
    }
    target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), brush_.GetAddressOf()))) {
        DiscardDeviceResources();
        return false;
    }
    return true;
}

void LauncherOverlay::DiscardDeviceResources() {
    iconBitmaps_.clear();
    backdropShade_.Reset();
    brush_.Reset();
    target_.Reset();
}

void LauncherOverlay::CreateTextFormats() {
    if (!dwriteFactory_ || height_ < 100.0f || cell_ <= 0.0f) {
        return;
    }

    auto make = [this](float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align,
                       DWRITE_PARAGRAPH_ALIGNMENT para, bool singleLine) {
        ComPtr<IDWriteTextFormat> format;
        if (FAILED(dwriteFactory_->CreateTextFormat(
                L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                size, L"", format.GetAddressOf()))) {
            return format;
        }
        format->SetTextAlignment(align);
        format->SetParagraphAlignment(para);
        if (singleLine) {
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            ComPtr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(format.Get(), ellipsis.GetAddressOf()))) {
                format->SetTrimming(&trimming, ellipsis.Get());
            }
        }
        return format;
    };

    hintWidths_.clear();  // measured with the old fonts
    const float h = height_;
    clockFormat_ = make(h * 0.05f, DWRITE_FONT_WEIGHT_SEMI_LIGHT, DWRITE_TEXT_ALIGNMENT_TRAILING,
                        DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    dateFormat_ = make(h * 0.022f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING,
                       DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    brandFormat_ = make(h * 0.026f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                        DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
    sectionFormat_ = make(h * 0.03f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                          DWRITE_PARAGRAPH_ALIGNMENT_FAR, true);
    tileFormat_ = make(h * 0.024f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                       DWRITE_PARAGRAPH_ALIGNMENT_FAR, true);
    tileBigFormat_ = make(h * 0.032f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                          DWRITE_PARAGRAPH_ALIGNMENT_FAR, true);
    initialFormat_ = make(cell_ * 0.42f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER,
                          DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    hintFormat_ = make(h * 0.022f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                       DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    glyphFormat_ = make(h * 0.018f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER,
                        DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    emptyFormat_ = make(h * 0.022f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER,
                        DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
    menuTitleFormat_ = make(h * 0.024f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING,
                            DWRITE_PARAGRAPH_ALIGNMENT_NEAR, false);  // wraps: confirmations can be long
    menuFormat_ = make(h * 0.03f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                       DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
}

ID2D1Bitmap* LauncherOverlay::IconBitmap(const IconImage& icon) {
    const auto found = iconBitmaps_.find(&icon);
    if (found != iconBitmaps_.end()) {
        return found->second.Get();
    }
    ComPtr<ID2D1Bitmap> bitmap;
    const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(target_->CreateBitmap(D2D1::SizeU(icon.width, icon.height), icon.pixels.data(),
                                     icon.width * 4, props, bitmap.GetAddressOf()))) {
        bitmap.Reset();
    }
    iconBitmaps_[&icon] = bitmap;  // cache failures too, so we don't retry every frame
    return bitmap.Get();
}

void LauncherOverlay::DrawLabel(const std::wstring& text, IDWriteTextFormat* format,
                                const D2D1_RECT_F& rect, uint32_t color, float alpha) {
    if (!format || text.empty()) {
        return;
    }
    brush_->SetColor(D2D1::ColorF(color, alpha));
    target_->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format, rect, brush_.Get(),
                      D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void LauncherOverlay::DrawIcon(const IconImage& icon, const D2D1_RECT_F& rect) {
    if (ID2D1Bitmap* bitmap = IconBitmap(icon)) {
        target_->DrawBitmap(bitmap, rect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
}

void LauncherOverlay::DrawTile(const PlacedTile& placed, bool selected) {
    const ViewSection& view = views_[placed.view];
    if (placed.index < 0) {
        const float radius = cell_ * 0.07f;
        brush_->SetColor(D2D1::ColorF(0xFFFFFF, selected ? 0.35f : 0.18f));
        target_->DrawRoundedRectangle(D2D1::RoundedRect(placed.rect, radius, radius), brush_.Get(), 2.0f);
        const float inset = cell_ * 0.12f;
        const D2D1_RECT_F hintRect{placed.rect.left + inset, placed.rect.top + inset,
                                   placed.rect.right - inset, placed.rect.bottom - inset};
        DrawLabel(view.emptyHint, emptyFormat_.Get(), hintRect, kColDim);
        return;
    }

    const LauncherItem& item = (*view.items)[placed.index];
    const bool lifted = moving_ && item.id == movingId_;

    D2D1_RECT_F r = placed.rect;
    if (selected) {
        const float grow = cell_ * (lifted ? 0.07f : 0.035f);
        r.left -= grow;
        r.top -= grow;
        r.right += grow;
        r.bottom += grow;
    }
    const float radius = cell_ * 0.07f;
    const float tileW = r.right - r.left;
    const float tileH = r.bottom - r.top;

    brush_->SetColor(D2D1::ColorF(item.color, selected ? 1.0f : 0.9f));
    target_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get());
    if (lifted && !selected) {
        // Parked over a folder: keep the tile being moved visibly marked.
        brush_->SetColor(D2D1::ColorF(kColAccent));
        target_->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get(),
                                      (std::max)(3.0f, height_ * 0.005f));
    }

    const ArtKind artKind = KindForSize(item.size);
    const bool website = item.kind == ItemKind::Website;
    const IconImage* art = (item.kind == ItemKind::Folder || website) ? nullptr : ArtFor(item, artKind);
    if (art) {
        // Art fills the whole tile (1x1 icons too); the title is already on the
        // art, so the name only appears (over a shade) on the focused tile.
        DrawCover(*art, r, radius);
        if (lifted && !selected) {
            brush_->SetColor(D2D1::ColorF(kColAccent));
            target_->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get(),
                                          (std::max)(3.0f, height_ * 0.005f));
        }
        if (selected) {
            const float shadeTop = r.bottom - (std::min)(tileH * 0.4f, cell_ * 0.55f);
            const D2D1_GRADIENT_STOP stops[] = {
                {0.0f, D2D1::ColorF(0x000000, 0.0f)},
                {1.0f, D2D1::ColorF(0x000000, 0.8f)},
            };
            ComPtr<ID2D1GradientStopCollection> stopCollection;
            ComPtr<ID2D1LinearGradientBrush> shade;
            if (SUCCEEDED(target_->CreateGradientStopCollection(stops, 2, stopCollection.GetAddressOf())) &&
                SUCCEEDED(target_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(r.left, shadeTop), D2D1::Point2F(r.left, r.bottom)),
                    stopCollection.Get(), shade.GetAddressOf()))) {
                const D2D1_RECT_F shadeRect{r.left, shadeTop, r.right, r.bottom};
                target_->FillRoundedRectangle(D2D1::RoundedRect(shadeRect, radius, radius), shade.Get());
            }
            const float pad = cell_ * 0.09f;
            const bool big = item.size != TileSize::Small;
            DrawLabel(item.name, big ? tileBigFormat_.Get() : tileFormat_.Get(),
                      D2D1_RECT_F{r.left + pad, r.top + pad, r.right - pad, r.bottom - pad * 0.8f}, 0xFFFFFF);
        }
        return;
    }
    // Websites: the site's own icon, centred like an app icon (not stretched).
    const IconImage* iconImage = website ? ArtFor(item, ArtKind::Icon) : item.icon.get();

    if (item.kind == ItemKind::Folder) {
        // Folder art: a 2x2 preview of its first tiles.
        const float pad = cell_ * 0.12f;
        const float areaH = tileH * 0.68f - pad;
        const float areaW = tileW - pad * 2.0f;
        const float side = (std::min)(areaW, areaH);
        const float spacing = side * 0.08f;
        const float mini = (side - spacing) * 0.5f;
        const float left = r.left + (tileW - side) * 0.5f;
        const float top = r.top + pad;
        for (int i = 0; i < 4; ++i) {
            const float x = left + (i % 2) * (mini + spacing);
            const float y = top + (i / 2) * (mini + spacing);
            const D2D1_RECT_F slot{x, y, x + mini, y + mini};
            if (i < static_cast<int>(item.children.size())) {
                const LauncherItem& child = item.children[i];
                brush_->SetColor(D2D1::ColorF(child.color));
                target_->FillRoundedRectangle(D2D1::RoundedRect(slot, mini * 0.12f, mini * 0.12f), brush_.Get());
                if (child.icon) {
                    const float inset = mini * 0.15f;
                    DrawIcon(*child.icon, D2D1_RECT_F{slot.left + inset, slot.top + inset,
                                                      slot.right - inset, slot.bottom - inset});
                }
            } else {
                brush_->SetColor(D2D1::ColorF(0xFFFFFF, 0.08f));
                target_->FillRoundedRectangle(D2D1::RoundedRect(slot, mini * 0.12f, mini * 0.12f), brush_.Get());
            }
        }
    } else if (iconImage) {
        // Icon centred in the space above the name.
        const float side = (std::min)(tileW, tileH) * 0.5f;
        const float cx = (r.left + r.right) * 0.5f;
        const float cy = r.top + tileH * 0.42f;
        DrawIcon(*iconImage, D2D1_RECT_F{cx - side * 0.5f, cy - side * 0.5f, cx + side * 0.5f, cy + side * 0.5f});
    } else if (!item.name.empty()) {
        // No icon: a big faint initial as placeholder art.
        const std::wstring initial(1, static_cast<wchar_t>(std::towupper(item.name[0])));
        D2D1_RECT_F initialRect = r;
        initialRect.bottom -= tileH * 0.15f;
        DrawLabel(initial, initialFormat_.Get(), initialRect, 0xFFFFFF, 0.22f);
    }

    const float pad = cell_ * 0.09f;
    const bool big = item.size == TileSize::Large || item.size == TileSize::Tall;
    const D2D1_RECT_F nameRect{r.left + pad, r.top + pad, r.right - pad, r.bottom - pad * 0.8f};
    DrawLabel(item.name, big ? tileBigFormat_.Get() : tileFormat_.Get(), nameRect, 0xFFFFFF);
}

void LauncherOverlay::DrawCover(const IconImage& image, const D2D1_RECT_F& rect, float radius) {
    ID2D1Bitmap* bitmap = IconBitmap(image);
    if (!bitmap || image.width == 0 || image.height == 0) {
        return;
    }
    // "Cover" fit: crop the image's centre to the tile's aspect ratio.
    const float tileW = rect.right - rect.left;
    const float tileH = rect.bottom - rect.top;
    const float imageW = static_cast<float>(image.width);
    const float imageH = static_cast<float>(image.height);
    D2D1_RECT_F source{0.0f, 0.0f, imageW, imageH};
    if (imageW / imageH > tileW / tileH) {
        const float cropW = imageH * tileW / tileH;
        source.left = (imageW - cropW) * 0.5f;
        source.right = source.left + cropW;
    } else {
        const float cropH = imageW * tileH / tileW;
        source.top = (imageH - cropH) * 0.5f;
        source.bottom = source.top + cropH;
    }

    // Clip to the tile's rounded corners.
    ComPtr<ID2D1RoundedRectangleGeometry> clip;
    if (FAILED(d2dFactory_->CreateRoundedRectangleGeometry(D2D1::RoundedRect(rect, radius, radius),
                                                           clip.GetAddressOf()))) {
        target_->DrawBitmap(bitmap, rect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, source);
        return;
    }
    target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), nullptr);
    target_->DrawBitmap(bitmap, rect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, source);
    target_->PopLayer();
}

float LauncherOverlay::DrawHint(float x, float y, const wchar_t* glyph, uint32_t glyphColor,
                                const wchar_t* label) {
    const float h = height_ * 0.04f;
    const size_t glyphLength = std::wcslen(glyph);
    const float glyphWidth = glyphLength > 1 ? h * 0.6f + glyphLength * h * 0.3f : h;
    const D2D1_RECT_F glyphRect{x, y, x + glyphWidth, y + h};
    brush_->SetColor(D2D1::ColorF(glyphColor));
    target_->FillRoundedRectangle(D2D1::RoundedRect(glyphRect, h * 0.5f, h * 0.5f), brush_.Get());
    DrawLabel(glyph, glyphFormat_.Get(), glyphRect, 0xFFFFFF);

    float labelWidth = h * 4.0f;
    const auto cached = hintWidths_.find(label);
    if (cached != hintWidths_.end()) {
        labelWidth = cached->second;  // measuring text every frame is surprisingly costly
    } else {
        ComPtr<IDWriteTextLayout> layout;
        if (hintFormat_ && SUCCEEDED(dwriteFactory_->CreateTextLayout(
                label, static_cast<UINT32>(std::wcslen(label)), hintFormat_.Get(), width_, h,
                layout.GetAddressOf()))) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics))) {
                labelWidth = metrics.widthIncludingTrailingWhitespace + 2.0f;
            }
        }
        hintWidths_[label] = labelWidth;
    }
    const float labelLeft = glyphRect.right + h * 0.35f;
    DrawLabel(label, hintFormat_.Get(), D2D1_RECT_F{labelLeft, y, labelLeft + labelWidth, y + h}, 0xC8CEDA);
    return labelLeft + labelWidth + h * 1.1f;
}

void LauncherOverlay::DrawBusy() {
    brush_->SetColor(D2D1::ColorF(0x000000, 0.6f));
    target_->FillRectangle(D2D1_RECT_F{0.0f, 0.0f, width_, height_}, brush_.Get());

    const float panelW = (std::max)(width_ * 0.3f, height_ * 0.7f);
    const float panelH = height_ * 0.16f;
    const float x = (width_ - panelW) * 0.5f;
    const float y = (height_ - panelH) * 0.5f;
    const float radius = height_ * 0.012f;
    const D2D1_RECT_F panel{x, y, x + panelW, y + panelH};
    brush_->SetColor(D2D1::ColorF(kColPanel));
    target_->FillRoundedRectangle(D2D1::RoundedRect(panel, radius, radius), brush_.Get());
    brush_->SetColor(D2D1::ColorF(kColPanelBorder));
    target_->DrawRoundedRectangle(D2D1::RoundedRect(panel, radius, radius), brush_.Get(), 2.0f);

    const int dots = static_cast<int>((GetTickCount64() / 400) % 4);
    const std::wstring text = L"Uninstalling " + jobName_ + std::wstring(static_cast<size_t>(dots), L'.');
    const float pad = height_ * 0.03f;
    DrawLabel(text, menuFormat_.Get(), D2D1_RECT_F{x + pad, y, x + panelW - pad, y + panelH * 0.62f}, 0xFFFFFF);
    DrawLabel(L"This can take a minute. You'll see the result here.", hintFormat_.Get(),
              D2D1_RECT_F{x + pad, y + panelH * 0.5f, x + panelW - pad, y + panelH - pad * 0.5f}, kColDim);
}

void LauncherOverlay::DrawMenu() {
    if (menus_.empty()) {
        return;
    }
    const Menu& menu = menus_.back();

    brush_->SetColor(D2D1::ColorF(0x000000, 0.55f));
    target_->FillRectangle(D2D1_RECT_F{0.0f, 0.0f, width_, height_}, brush_.Get());

    const float rowH = height_ * 0.058f;
    const float pad = height_ * 0.02f;
    const float panelW = (std::max)(width_ * 0.26f, height_ * 0.6f);
    // The title may wrap (confirmations, results): measure it.
    float titleH = rowH * 1.1f;
    ComPtr<IDWriteTextLayout> titleLayout;
    if (menuTitleFormat_ &&
        SUCCEEDED(dwriteFactory_->CreateTextLayout(menu.title.c_str(), static_cast<UINT32>(menu.title.size()),
                                                   menuTitleFormat_.Get(), panelW - pad * 3.0f, height_,
                                                   titleLayout.GetAddressOf()))) {
        DWRITE_TEXT_METRICS metrics{};
        if (SUCCEEDED(titleLayout->GetMetrics(&metrics))) {
            titleH = (std::max)(titleH, metrics.height + pad * 1.2f);
        }
    }
    const float panelH = pad * 2.0f + titleH + rowH * static_cast<float>(menu.entries.size());
    const float x = (width_ - panelW) * 0.5f;
    const float y = (height_ - panelH) * 0.5f;
    const D2D1_RECT_F panel{x, y, x + panelW, y + panelH};
    const float radius = height_ * 0.012f;

    brush_->SetColor(D2D1::ColorF(kColPanel));
    target_->FillRoundedRectangle(D2D1::RoundedRect(panel, radius, radius), brush_.Get());
    brush_->SetColor(D2D1::ColorF(kColPanelBorder));
    target_->DrawRoundedRectangle(D2D1::RoundedRect(panel, radius, radius), brush_.Get(), 2.0f);

    DrawLabel(menu.title, menuTitleFormat_.Get(),
              D2D1_RECT_F{x + pad * 1.5f, y + pad, x + panelW - pad * 1.5f, y + pad + titleH}, kColDim);

    for (int i = 0; i < static_cast<int>(menu.entries.size()); ++i) {
        const MenuEntry& entry = menu.entries[i];
        const float rowTop = y + pad + titleH + rowH * static_cast<float>(i);
        const D2D1_RECT_F row{x + pad * 0.6f, rowTop, x + panelW - pad * 0.6f, rowTop + rowH};
        if (i == menu.selected) {
            brush_->SetColor(D2D1::ColorF(kColAccent));
            target_->FillRoundedRectangle(D2D1::RoundedRect(row, radius * 0.7f, radius * 0.7f), brush_.Get());
        }
        std::wstring label = (entry.checked ? L"✓  " : L"     ") + entry.label;
        if (entry.submenu) {
            label += L"  ›";
        }
        DrawLabel(label, menuFormat_.Get(), D2D1_RECT_F{row.left + pad, row.top, row.right - pad, row.bottom},
                  0xFFFFFF);
    }
}

void LauncherOverlay::Render() {
    if (!hwnd_ || !CreateDeviceResources()) {
        return;
    }

    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    target_->Clear(D2D1::ColorF(kColBackground));

    // Background art of the selected game, dimmed, fading towards the bottom
    // so tiles and hints stay readable.
    constexpr float kBackdropStrength = 0.42f;
    if (heroPrevious_) {
        DrawBackdrop(*heroPrevious_, heroPrevAlpha_ * kBackdropStrength);
    }
    if (heroCurrent_) {
        DrawBackdrop(*heroCurrent_, heroAlpha_ * kBackdropStrength);
    }
    if (heroCurrent_ || heroPrevious_) {
        if (!backdropShade_) {  // created once per device/size, not every frame
            const D2D1_GRADIENT_STOP stops[] = {
                {0.0f, D2D1::ColorF(kColBackground, 0.15f)},
                {0.55f, D2D1::ColorF(kColBackground, 0.55f)},
                {1.0f, D2D1::ColorF(kColBackground, 0.92f)},
            };
            ComPtr<ID2D1GradientStopCollection> stopCollection;
            if (SUCCEEDED(target_->CreateGradientStopCollection(stops, 3, stopCollection.GetAddressOf()))) {
                target_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, height_)),
                    stopCollection.Get(), backdropShade_.GetAddressOf());
            }
        }
        if (backdropShade_) {
            target_->FillRectangle(D2D1_RECT_F{0.0f, 0.0f, width_, height_}, backdropShade_.Get());
        }
    }

    if (clockFormat_ && cell_ > 0.0f) {
        // ---- Header: brand (left), clock and date (right) ----
        SYSTEMTIME now{};
        GetLocalTime(&now);
        wchar_t clock[16]{};
        swprintf_s(clock, L"%02u:%02u", now.wHour, now.wMinute);
        wchar_t date[128]{};
        GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &now, L"dddd, d MMMM", date, 128, nullptr);

        const float top = height_ * 0.06f;
        const D2D1_RECT_F clockRect{width_ - sidePad_ - width_ * 0.4f, top, width_ - sidePad_, top + height_ * 0.07f};
        DrawLabel(clock, clockFormat_.Get(), clockRect, 0xFFFFFF);
        const D2D1_RECT_F dateRect{clockRect.left, clockRect.bottom, clockRect.right, clockRect.bottom + height_ * 0.04f};
        DrawLabel(date, dateFormat_.Get(), dateRect, kColDim);
        const D2D1_RECT_F brandRect{sidePad_, top + height_ * 0.015f, sidePad_ + width_ * 0.4f, top + height_ * 0.06f};
        DrawLabel(openFolderId_.empty() ? L"SofaControl" : L"SofaControl  ›  Folder", brandFormat_.Get(),
                  brandRect, kColAccent);

        // ---- Sections (scrolled horizontally) ----
        target_->SetTransform(D2D1::Matrix3x2F::Translation(-scrollX_, 0.0f));

        for (int v = 0; v < static_cast<int>(views_.size()) && v < static_cast<int>(sectionLayouts_.size()); ++v) {
            const SectionLayout& layout = sectionLayouts_[v];
            const D2D1_RECT_F titleRect{layout.x, gridTop_ - height_ * 0.075f,
                                        layout.x + (std::max)(layout.width, cell_ * 2.0f), gridTop_ - gap_};
            DrawLabel(views_[v].name, sectionFormat_.Get(), titleRect, kColText);
        }

        for (int i = 0; i < static_cast<int>(placed_.size()); ++i) {
            if (i != selected_) {
                DrawTile(placed_[i], false);
            }
        }
        if (selected_ >= 0 && selected_ < static_cast<int>(placed_.size())) {
            DrawTile(placed_[selected_], true);

            // Focus ring follows the selection with a short glide; blue while moving.
            const float outset = cell_ * (moving_ ? 0.07f : 0.035f) + gap_ * 0.35f;
            const D2D1_RECT_F ring{selRect_.left - outset, selRect_.top - outset,
                                   selRect_.right + outset, selRect_.bottom + outset};
            const float radius = cell_ * 0.07f + outset * 0.6f;
            brush_->SetColor(D2D1::ColorF(moving_ ? kColAccent : 0xFFFFFF));
            target_->DrawRoundedRectangle(D2D1::RoundedRect(ring, radius, radius), brush_.Get(),
                                          (std::max)(3.0f, height_ * (moving_ ? 0.007f : 0.004f)));
        }

        if (moving_ && !hoverFolderId_.empty()) {
            // The tile being moved floats over the folder it would drop into.
            const D2D1_RECT_F cursor = MoveCursorRect();
            const float inset = cell_ * 0.12f;
            const D2D1_RECT_F floating{cursor.left + inset, cursor.top + inset, cursor.right - inset,
                                       cursor.bottom - inset};
            const float radius = cell_ * 0.06f;
            brush_->SetColor(D2D1::ColorF(movingItem_.color, 0.92f));
            target_->FillRoundedRectangle(D2D1::RoundedRect(floating, radius, radius), brush_.Get());
            const IconImage* icon = ArtFor(movingItem_, ArtKind::Icon);
            if (!icon) {
                icon = movingItem_.icon.get();
            }
            if (icon) {
                const float side = (std::min)(floating.right - floating.left, floating.bottom - floating.top) * 0.6f;
                const float cx = (floating.left + floating.right) * 0.5f;
                const float cy = (floating.top + floating.bottom) * 0.5f;
                DrawIcon(*icon, D2D1_RECT_F{cx - side * 0.5f, cy - side * 0.5f, cx + side * 0.5f, cy + side * 0.5f});
            }
            brush_->SetColor(D2D1::ColorF(kColAccent));
            target_->DrawRoundedRectangle(D2D1::RoundedRect(floating, radius, radius), brush_.Get(),
                                          (std::max)(3.0f, height_ * 0.005f));
        }

        // ---- Footer: button hints for the current state ----
        target_->SetTransform(D2D1::Matrix3x2F::Identity());
        const float footerY = height_ - height_ * 0.09f;
        float x = sidePad_;
        if (!menus_.empty()) {
            x = DrawHint(x, footerY, L"A", 0x1EB870, L"Select");
            DrawHint(x, footerY, L"B", 0xE45656, L"Back");
        } else if (moving_) {
            x = DrawHint(x, footerY, L"D-pad", kColHintPill, L"Move");
            if (openFolderId_.empty()) {
                x = DrawHint(x, footerY, L"LB  RB", kColHintPill, L"Other section");
            }
            x = DrawHint(x, footerY, L"A", 0x1EB870, hoverFolderId_.empty() ? L"Drop" : L"Drop into folder");
            DrawHint(x, footerY, L"B", 0xE45656, L"Cancel");
        } else {
            x = DrawHint(x, footerY, L"A", 0x1EB870, L"Open");
            x = DrawHint(x, footerY, L"START", kColHintPill, L"Options");
            if (openFolderId_.empty()) {
                x = DrawHint(x, footerY, L"LB  RB", kColHintPill, L"Section");
            } else {
                x = DrawHint(x, footerY, L"B", 0xE45656, L"Back");
            }
            DrawHint(x, footerY, L"Hold LB", kColHintPill, L"Exit");
        }

        DrawMenu();
        if (jobBlocking_) {
            DrawBusy();
        }
    }

    if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
        DiscardDeviceResources();
    }
}
