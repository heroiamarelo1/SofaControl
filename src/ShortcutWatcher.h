#pragma once

// Watches the user's and the public desktop for .lnk / .url shortcuts and
// extracts a large icon for each one. Scanning and icon extraction run on a
// background thread; the UI thread polls TakeResult().

#include <Windows.h>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Premultiplied BGRA pixels, top-down rows, ready for Direct2D.
struct IconImage {
    UINT width = 0;
    UINT height = 0;
    std::vector<uint8_t> pixels;
    uint32_t tileColor = 0x2F3A4A;  // 0xRRGGBB, a darkened average of the icon
};

struct DesktopShortcut {
    std::wstring path;            // the .lnk / .url file itself (what we launch)
    std::wstring name;            // file name without extension
    std::wstring resolvedTarget;  // exe/folder/URL it points to (may be empty)
    FILETIME created{};
    std::shared_ptr<const IconImage> icon;
};

class ShortcutWatcher {
public:
    ShortcutWatcher() = default;
    ~ShortcutWatcher();
    ShortcutWatcher(const ShortcutWatcher&) = delete;
    ShortcutWatcher& operator=(const ShortcutWatcher&) = delete;

    void Start();
    void Stop();

    // Returns true (and fills `out`, newest first) when a fresh scan is available.
    bool TakeResult(std::vector<DesktopShortcut>& out);

private:
    struct CachedIcon {
        FILETIME lastWrite{};
        std::shared_ptr<const IconImage> icon;
    };

    void ThreadMain();
    std::vector<DesktopShortcut> Scan();
    void Publish(std::vector<DesktopShortcut> shortcuts);

    std::thread thread_;
    HANDLE stopEvent_ = nullptr;
    std::vector<std::wstring> folders_;
    std::map<std::wstring, CachedIcon> iconCache_;  // background thread only

    std::mutex mutex_;
    std::vector<DesktopShortcut> result_;
    bool hasResult_ = false;
};
