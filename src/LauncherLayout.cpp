#include "LauncherLayout.h"

#include "AppConfig.h"
#include "MiniJson.h"

#include <Windows.h>

#include <algorithm>
#include <cwctype>
#include <functional>
#include <set>

namespace {

constexpr wchar_t kNewSectionId[] = L"new";

std::wstring ToLower(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return text;
}

std::wstring LayoutPath() {
    const std::wstring dir = AppConfig::AppDataDir();
    return dir.empty() ? std::wstring() : dir + L"\\launcher.json";
}

const wchar_t* KindName(ItemKind kind) {
    switch (kind) {
    case ItemKind::Shortcut: return L"shortcut";
    case ItemKind::Folder: return L"folder";
    case ItemKind::Website: return L"website";
    default: return L"app";
    }
}

ItemKind ParseKind(const std::wstring& text) {
    if (text == L"shortcut") return ItemKind::Shortcut;
    if (text == L"folder") return ItemKind::Folder;
    if (text == L"website") return ItemKind::Website;
    return ItemKind::App;
}

TileSize ParseSize(const std::wstring& text) {
    if (text == L"wide") return TileSize::Wide;
    if (text == L"tall") return TileSize::Tall;
    if (text == L"large") return TileSize::Large;
    return TileSize::Small;
}

json::Value ItemToJson(const LauncherItem& item) {
    json::Value v = json::Value::MakeObject();
    v.Set(L"id", json::Value::MakeString(item.id));
    v.Set(L"type", json::Value::MakeString(KindName(item.kind)));
    v.Set(L"name", json::Value::MakeString(item.name));
    if (item.customName) v.Set(L"customName", json::Value::MakeBool(true));
    if (!item.target.empty()) v.Set(L"target", json::Value::MakeString(item.target));
    if (!item.args.empty()) v.Set(L"args", json::Value::MakeString(item.args));
    v.Set(L"size", json::Value::MakeString(LauncherLayout::SizeName(item.size)));
    if (item.kind != ItemKind::Shortcut) v.Set(L"color", json::Value::MakeNumber(item.color));
    if (item.col >= 0 && item.row >= 0) {
        v.Set(L"col", json::Value::MakeNumber(item.col));
        v.Set(L"row", json::Value::MakeNumber(item.row));
    }
    if (item.gameOverride != 0) v.Set(L"game", json::Value::MakeBool(item.gameOverride == 1));
    if (item.artOff) v.Set(L"artOff", json::Value::MakeBool(true));
    if (item.artForce) v.Set(L"artForce", json::Value::MakeBool(true));
    if (item.artVariant[0] || item.artVariant[1] || item.artVariant[2]) {
        json::Value variants = json::Value::MakeArray();
        for (const int variant : item.artVariant) {
            variants.array.push_back(json::Value::MakeNumber(variant));
        }
        v.Set(L"artVariant", std::move(variants));
    }
    if (item.kind == ItemKind::Folder) {
        json::Value children = json::Value::MakeArray();
        for (const LauncherItem& child : item.children) {
            children.array.push_back(ItemToJson(child));
        }
        v.Set(L"items", std::move(children));
    }
    return v;
}

bool ItemFromJson(const json::Value& v, LauncherItem& item, bool allowFolder) {
    if (!v.IsObject()) {
        return false;
    }
    item.id = v.GetString(L"id");
    item.kind = ParseKind(v.GetString(L"type"));
    item.name = v.GetString(L"name");
    item.customName = v.GetBool(L"customName");
    item.target = v.GetString(L"target");
    item.args = v.GetString(L"args");
    item.size = ParseSize(v.GetString(L"size"));
    item.color = static_cast<uint32_t>(v.GetNumber(L"color", 0x2F3A4A));
    item.col = static_cast<int>(v.GetNumber(L"col", -1));
    item.row = static_cast<int>(v.GetNumber(L"row", -1));
    if (const json::Value* game = v.Find(L"game"); game && game->type == json::Value::Type::Bool) {
        item.gameOverride = game->boolean ? 1 : 2;
    }
    item.artOff = v.GetBool(L"artOff");
    item.artForce = v.GetBool(L"artForce");
    if (const json::Value* variants = v.Find(L"artVariant"); variants && variants->IsArray()) {
        for (size_t i = 0; i < variants->array.size() && i < 3; ++i) {
            item.artVariant[i] = static_cast<int>(variants->array[i].number);
        }
    }
    if (item.kind == ItemKind::Folder) {
        if (!allowFolder) {
            return false;  // no nested folders
        }
        if (const json::Value* children = v.Find(L"items"); children && children->IsArray()) {
            for (const json::Value& c : children->array) {
                LauncherItem child;
                if (ItemFromJson(c, child, false)) {
                    item.children.push_back(std::move(child));
                }
            }
        }
    } else if (item.target.empty()) {
        return false;
    }
    return !item.id.empty();
}

}  // namespace

int TileCellsWide(TileSize size) {
    return (size == TileSize::Wide || size == TileSize::Large) ? 2 : 1;
}

int TileCellsTall(TileSize size) {
    return (size == TileSize::Tall || size == TileSize::Large) ? 2 : 1;
}

void ResolveGridPositions(std::vector<LauncherItem>& items, int rows, const std::wstring& pinnedId) {
    std::vector<std::vector<bool>> used;  // used[col][row]
    auto isFree = [&](int col, int row, int w, int h) {
        if (col < 0 || row < 0 || row + h > rows) {
            return false;
        }
        for (int c = col; c < col + w; ++c) {
            for (int r = row; r < row + h; ++r) {
                if (c < static_cast<int>(used.size()) && used[c][r]) {
                    return false;
                }
            }
        }
        return true;
    };
    auto mark = [&](int col, int row, int w, int h) {
        while (static_cast<int>(used.size()) < col + w) {
            used.emplace_back(rows, false);
        }
        for (int c = col; c < col + w; ++c) {
            for (int r = row; r < row + h; ++r) {
                used[c][r] = true;
            }
        }
    };

    std::vector<LauncherItem*> pending;
    auto placeStored = [&](LauncherItem& item, bool force) {
        const int w = TileCellsWide(item.size);
        const int h = TileCellsTall(item.size);
        if (item.col >= 0 && item.row >= 0) {
            item.row = (std::min)(item.row, rows - h);  // a resize may push it off the bottom
            if (force || isFree(item.col, item.row, w, h)) {
                mark(item.col, item.row, w, h);
                return;
            }
        }
        pending.push_back(&item);
    };

    // 1) the pinned tile (being moved/resized) keeps its spot no matter what
    for (LauncherItem& item : items) {
        if (!pinnedId.empty() && item.id == pinnedId) {
            placeStored(item, true);
        }
    }
    // 2) everyone else keeps their spot if it's still free
    for (LauncherItem& item : items) {
        if (pinnedId.empty() || item.id != pinnedId) {
            placeStored(item, false);
        }
    }
    // 3) new or displaced tiles: first free spot, scanning from where they were
    for (LauncherItem* item : pending) {
        const int w = TileCellsWide(item->size);
        const int h = TileCellsTall(item->size);
        const int startCol = (std::max)(0, item->col);
        bool placed = false;
        for (int col = startCol; !placed; ++col) {
            for (int row = 0; row + h <= rows && !placed; ++row) {
                if (isFree(col, row, w, h)) {
                    item->col = col;
                    item->row = row;
                    mark(col, row, w, h);
                    placed = true;
                }
            }
        }
    }
}

const wchar_t* LauncherLayout::SizeName(TileSize size) {
    switch (size) {
    case TileSize::Wide: return L"wide";
    case TileSize::Tall: return L"tall";
    case TileSize::Large: return L"large";
    default: return L"small";
    }
}

std::wstring LauncherLayout::NewId() {
    wchar_t buf[48]{};
    swprintf_s(buf, L"i%llx%x", GetTickCount64(), static_cast<unsigned>(++counter_));
    return buf;
}

std::wstring LauncherLayout::NextSectionName() const {
    for (int n = static_cast<int>(sections.size());; ++n) {
        const std::wstring candidate = L"Section " + std::to_wstring(n);
        const bool taken = std::any_of(sections.begin(), sections.end(),
                                       [&](const LauncherSection& s) { return s.name == candidate; });
        if (!taken) {
            return candidate;
        }
    }
}

void LauncherLayout::CreateDefault() {
    sections.clear();
    hiddenShortcuts.clear();

    LauncherSection fresh;
    fresh.id = kNewSectionId;
    fresh.name = L"New";
    fresh.fixed = true;
    sections.push_back(std::move(fresh));

    LauncherSection system;
    system.id = NewId();
    system.name = L"System";
    const struct { const wchar_t* name; const wchar_t* target; uint32_t color; } apps[] = {
        {L"File Explorer", L"explorer.exe", 0xB8862F},
        {L"Downloads", L"shell:Downloads", 0x2F6E5A},
        {L"Settings", L"ms-settings:", 0x4A4F63},
    };
    for (const auto& app : apps) {
        LauncherItem item;
        item.id = NewId();
        item.kind = ItemKind::App;
        item.name = app.name;
        item.target = app.target;
        item.color = app.color;
        system.items.push_back(std::move(item));
    }
    sections.push_back(std::move(system));
}

void LauncherLayout::LoadOrCreateDefault() {
    std::wstring text;
    json::Value root;
    const std::wstring path = LayoutPath();
    if (path.empty() || !json::ReadFileUtf8(path, text) || !json::Parse(text, root) || !root.IsObject()) {
        CreateDefault();
        return;
    }

    sections.clear();
    hiddenShortcuts.clear();
    if (const json::Value* list = root.Find(L"sections"); list && list->IsArray()) {
        for (const json::Value& s : list->array) {
            if (!s.IsObject()) {
                continue;
            }
            LauncherSection section;
            section.id = s.GetString(L"id");
            section.name = s.GetString(L"name");
            section.fixed = section.id == kNewSectionId;
            if (section.id.empty()) {
                section.id = NewId();
            }
            if (const json::Value* items = s.Find(L"items"); items && items->IsArray()) {
                for (const json::Value& i : items->array) {
                    LauncherItem item;
                    if (ItemFromJson(i, item, true)) {
                        section.items.push_back(std::move(item));
                    }
                }
            }
            sections.push_back(std::move(section));
        }
    }
    sounds = root.GetBool(L"sounds", true);
    if (const json::Value* hidden = root.Find(L"hidden"); hidden && hidden->IsArray()) {
        for (const json::Value& h : hidden->array) {
            if (h.type == json::Value::Type::String) {
                hiddenShortcuts.push_back(ToLower(h.string));
            }
        }
    }

    NewSection();  // make sure "New" exists (it may be anywhere in the order)
}

LauncherSection& LauncherLayout::NewSection() {
    for (LauncherSection& section : sections) {
        if (section.fixed) {
            return section;
        }
    }
    LauncherSection section;
    section.id = kNewSectionId;
    section.name = L"New";
    section.fixed = true;
    sections.insert(sections.begin(), std::move(section));
    return sections.front();
}

void LauncherLayout::Save() const {
    const std::wstring path = LayoutPath();
    if (path.empty()) {
        return;
    }
    json::Value root = json::Value::MakeObject();
    root.Set(L"version", json::Value::MakeNumber(1));
    json::Value list = json::Value::MakeArray();
    for (const LauncherSection& section : sections) {
        json::Value s = json::Value::MakeObject();
        s.Set(L"id", json::Value::MakeString(section.id));
        s.Set(L"name", json::Value::MakeString(section.name));
        json::Value items = json::Value::MakeArray();
        for (const LauncherItem& item : section.items) {
            items.array.push_back(ItemToJson(item));
        }
        s.Set(L"items", std::move(items));
        list.array.push_back(std::move(s));
    }
    root.Set(L"sections", std::move(list));
    json::Value hidden = json::Value::MakeArray();
    for (const std::wstring& h : hiddenShortcuts) {
        hidden.array.push_back(json::Value::MakeString(h));
    }
    root.Set(L"hidden", std::move(hidden));
    root.Set(L"sounds", json::Value::MakeBool(sounds));
    json::WriteFileAtomic(path, json::Write(root));
}

bool LauncherLayout::MergeScan(const std::vector<DesktopShortcut>& scan) {
    std::map<std::wstring, const DesktopShortcut*> byPath;
    for (const DesktopShortcut& shortcut : scan) {
        byPath.emplace(ToLower(shortcut.path), &shortcut);
    }

    bool changed = false;
    std::set<std::wstring> placed;

    // Drop tiles whose shortcut file is gone; refresh names and icons of the rest.
    std::function<void(std::vector<LauncherItem>&)> refresh = [&](std::vector<LauncherItem>& items) {
        for (auto it = items.begin(); it != items.end();) {
            if (it->kind == ItemKind::Folder) {
                refresh(it->children);
                ++it;
                continue;
            }
            if (it->kind != ItemKind::Shortcut) {
                ++it;
                continue;
            }
            const std::wstring key = ToLower(it->target);
            const auto found = byPath.find(key);
            if (found == byPath.end() || placed.count(key) != 0) {
                it = items.erase(it);
                changed = true;
                continue;
            }
            placed.insert(key);
            const DesktopShortcut& shortcut = *found->second;
            if (!it->customName && it->name != shortcut.name) {
                it->name = shortcut.name;
                changed = true;
            }
            it->icon = shortcut.icon;
            it->resolvedTarget = shortcut.resolvedTarget;
            if (shortcut.icon) {
                it->color = shortcut.icon->tileColor;
            }
            ++it;
        }
    };
    for (LauncherSection& section : sections) {
        refresh(section.items);
    }

    // Forget hidden entries whose shortcut no longer exists, so a reinstall shows up again.
    const size_t hiddenBefore = hiddenShortcuts.size();
    hiddenShortcuts.erase(std::remove_if(hiddenShortcuts.begin(), hiddenShortcuts.end(),
                                         [&](const std::wstring& h) { return byPath.count(h) == 0; }),
                          hiddenShortcuts.end());
    changed |= hiddenShortcuts.size() != hiddenBefore;
    const std::set<std::wstring> hidden(hiddenShortcuts.begin(), hiddenShortcuts.end());

    // New shortcuts go to the front of "New"; scan is newest-first, so insert oldest first.
    std::vector<LauncherItem>& fresh = NewSection().items;
    for (auto it = scan.rbegin(); it != scan.rend(); ++it) {
        const std::wstring key = ToLower(it->path);
        if (placed.count(key) != 0 || hidden.count(key) != 0) {
            continue;
        }
        LauncherItem item;
        item.id = NewId();
        item.kind = ItemKind::Shortcut;
        item.name = it->name;
        item.target = it->path;
        item.icon = it->icon;
        item.resolvedTarget = it->resolvedTarget;
        item.color = it->icon ? it->icon->tileColor : 0x2F3A4A;
        fresh.insert(fresh.begin(), std::move(item));
        placed.insert(key);
        changed = true;
    }

    if (changed) {
        Save();
    }
    return changed;
}
