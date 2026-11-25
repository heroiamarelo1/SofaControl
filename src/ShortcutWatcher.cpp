#include "ShortcutWatcher.h"

#include <KnownFolders.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace {

constexpr DWORD kDebounceMs = 700;
constexpr int kIconRequestSize = 256;

std::wstring ToLower(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return text;
}

bool EndsWith(const std::wstring& text, const wchar_t* suffix) {
    const size_t n = wcslen(suffix);
    return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)) && raw) {
        result = raw;
    }
    CoTaskMemFree(raw);
    return result;
}

std::wstring ResolveLnk(const std::wstring& path) {
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        return {};
    }
    ComPtr<IPersistFile> file;
    if (FAILED(link.As(&file)) || FAILED(file->Load(path.c_str(), STGM_READ))) {
        return {};
    }
    wchar_t raw[MAX_PATH]{};
    if (FAILED(link->GetPath(raw, MAX_PATH, nullptr, SLGP_RAWPATH)) || raw[0] == L'\0') {
        return {};  // e.g. advertised (MSI) shortcuts or shell items without a path
    }
    wchar_t expanded[MAX_PATH]{};
    const DWORD n = ExpandEnvironmentStringsW(raw, expanded, MAX_PATH);
    return (n > 0 && n <= MAX_PATH) ? std::wstring(expanded) : std::wstring(raw);
}

std::wstring ResolveUrl(const std::wstring& path) {
    wchar_t url[2048]{};
    GetPrivateProfileStringW(L"InternetShortcut", L"URL", L"", url, 2048, path.c_str());
    return url;
}

// "Cemu.exe - Atalho" -> "Cemu": drop the "- Shortcut" suffix Windows adds
// (in any of the common languages) and a trailing ".exe".
std::wstring CleanDisplayName(std::wstring name) {
    static const wchar_t* kShortcutSuffixes[] = {
        L" - shortcut", L" - atalho", L" - acceso directo", L" - raccourci",
        L" - verknüpfung", L" - collegamento",
    };
    for (const wchar_t* suffix : kShortcutSuffixes) {
        if (EndsWith(ToLower(name), suffix)) {
            name.erase(name.size() - wcslen(suffix));
            break;
        }
    }
    if (EndsWith(ToLower(name), L".exe")) {
        name.erase(name.size() - 4);
    }
    while (!name.empty() && name.back() == L' ') {
        name.pop_back();
    }
    return name;
}

// Uninstallers, readmes and manuals don't belong on a TV home screen.
bool ShouldIgnore(const std::wstring& name, const std::wstring& target) {
    static const wchar_t* kNameWords[] = {
        L"uninstall", L"desinstal", L"readme", L"read me", L"leia-me", L"leiame", L"manual",
    };
    const std::wstring lowerName = ToLower(name);
    for (const wchar_t* word : kNameWords) {
        if (lowerName.find(word) != std::wstring::npos) {
            return true;
        }
    }

    const std::wstring lowerTarget = ToLower(target);
    const size_t slash = lowerTarget.find_last_of(L"\\/");
    const std::wstring targetFile = slash == std::wstring::npos ? lowerTarget : lowerTarget.substr(slash + 1);
    if (targetFile.rfind(L"unins", 0) == 0 || targetFile.find(L"uninstall") != std::wstring::npos) {
        return true;
    }
    static const wchar_t* kDocumentExts[] = {L".txt", L".pdf", L".chm", L".rtf"};
    for (const wchar_t* ext : kDocumentExts) {
        if (EndsWith(targetFile, ext)) {
            return true;
        }
    }
    return false;
}

std::shared_ptr<const IconImage> ExtractIcon(const std::wstring& path) {
    ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory)))) {
        return nullptr;
    }
    HBITMAP bitmap = nullptr;
    if (FAILED(factory->GetImage(SIZE{kIconRequestSize, kIconRequestSize},
                                 SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &bitmap)) || !bitmap) {
        return nullptr;
    }

    BITMAP info{};
    GetObjectW(bitmap, sizeof(info), &info);
    auto image = std::make_shared<IconImage>();
    image->width = static_cast<UINT>(info.bmWidth);
    image->height = static_cast<UINT>(info.bmHeight);
    image->pixels.resize(static_cast<size_t>(image->width) * image->height * 4);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = info.bmWidth;
    bi.bmiHeader.biHeight = -info.bmHeight;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(nullptr);
    const int rows = GetDIBits(dc, bitmap, 0, image->height, image->pixels.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    DeleteObject(bitmap);
    if (rows <= 0 || image->width == 0 || image->height == 0) {
        return nullptr;
    }

    // Normalise to premultiplied alpha (Direct2D's format) whatever the shell gave us.
    bool hasAlpha = false;
    bool premultiplied = true;
    auto& px = image->pixels;
    for (size_t i = 0; i < px.size(); i += 4) {
        const uint8_t a = px[i + 3];
        hasAlpha |= a != 0;
        if (px[i] > a || px[i + 1] > a || px[i + 2] > a) {
            premultiplied = false;
        }
    }
    double sumR = 0.0, sumG = 0.0, sumB = 0.0, weight = 0.0;
    for (size_t i = 0; i < px.size(); i += 4) {
        if (!hasAlpha) {
            px[i + 3] = 255;
        } else if (!premultiplied) {
            const unsigned a = px[i + 3];
            px[i] = static_cast<uint8_t>(px[i] * a / 255);
            px[i + 1] = static_cast<uint8_t>(px[i + 1] * a / 255);
            px[i + 2] = static_cast<uint8_t>(px[i + 2] * a / 255);
        }
        // Average colour of the opaque part (premultiplied sums divide out by alpha).
        const double a = px[i + 3];
        if (a > 128) {
            sumB += px[i];
            sumG += px[i + 1];
            sumR += px[i + 2];
            weight += a;
        }
    }
    if (weight > 0.0) {
        // Darken so white text and the icon itself stay readable on top.
        const double k = 255.0 / weight * 0.45;
        const auto channel = [k](double sum) {
            return static_cast<uint32_t>((std::min)(255.0, sum * k + 18.0));
        };
        image->tileColor = (channel(sumR) << 16) | (channel(sumG) << 8) | channel(sumB);
    }
    return image;
}

}  // namespace

ShortcutWatcher::~ShortcutWatcher() {
    Stop();
}

void ShortcutWatcher::Start() {
    if (thread_.joinable()) {
        return;
    }
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([this]() { ThreadMain(); });
}

void ShortcutWatcher::Stop() {
    if (!thread_.joinable()) {
        return;
    }
    SetEvent(stopEvent_);
    thread_.join();
    CloseHandle(stopEvent_);
    stopEvent_ = nullptr;
}

bool ShortcutWatcher::TakeResult(std::vector<DesktopShortcut>& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!hasResult_) {
        return false;
    }
    out = std::move(result_);
    result_.clear();
    hasResult_ = false;
    return true;
}

void ShortcutWatcher::Publish(std::vector<DesktopShortcut> shortcuts) {
    std::lock_guard<std::mutex> lock(mutex_);
    result_ = std::move(shortcuts);
    hasResult_ = true;
}

void ShortcutWatcher::ThreadMain() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // FOLDERID_Desktop follows OneDrive redirection automatically.
    for (const std::wstring& folder : {KnownFolder(FOLDERID_Desktop), KnownFolder(FOLDERID_PublicDesktop)}) {
        if (!folder.empty()) {
            folders_.push_back(folder);
        }
    }

    Publish(Scan());

    std::vector<HANDLE> waits{stopEvent_};
    for (const std::wstring& folder : folders_) {
        HANDLE change = FindFirstChangeNotificationW(
            folder.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
        if (change != INVALID_HANDLE_VALUE) {
            waits.push_back(change);
        }
    }

    const DWORD count = static_cast<DWORD>(waits.size());
    for (;;) {
        const DWORD signaled = WaitForMultipleObjects(count, waits.data(), FALSE, INFINITE);
        if (signaled == WAIT_OBJECT_0 || signaled == WAIT_FAILED) {
            break;
        }
        FindNextChangeNotification(waits[signaled - WAIT_OBJECT_0]);

        // Installers often write several files in a burst: wait until it settles.
        bool stop = false;
        for (;;) {
            const DWORD again = WaitForMultipleObjects(count, waits.data(), FALSE, kDebounceMs);
            if (again == WAIT_TIMEOUT) {
                break;
            }
            if (again == WAIT_OBJECT_0 || again == WAIT_FAILED) {
                stop = true;
                break;
            }
            FindNextChangeNotification(waits[again - WAIT_OBJECT_0]);
        }
        if (stop) {
            break;
        }
        Publish(Scan());
    }

    for (size_t i = 1; i < waits.size(); ++i) {
        FindCloseChangeNotification(waits[i]);
    }
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
}

std::vector<DesktopShortcut> ShortcutWatcher::Scan() {
    std::vector<DesktopShortcut> shortcuts;
    std::map<std::wstring, CachedIcon> freshCache;

    for (const std::wstring& folder : folders_) {
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW((folder + L"\\*").c_str(), &fd);
        if (find == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) {
                continue;
            }
            const std::wstring fileName = fd.cFileName;
            const std::wstring lowerName = ToLower(fileName);
            const bool isLnk = EndsWith(lowerName, L".lnk");
            const bool isUrl = EndsWith(lowerName, L".url");
            if (!isLnk && !isUrl) {
                continue;
            }

            DesktopShortcut shortcut;
            shortcut.path = folder + L"\\" + fileName;
            shortcut.name = CleanDisplayName(fileName.substr(0, fileName.size() - 4));
            if (shortcut.name.empty()) {
                shortcut.name = fileName.substr(0, fileName.size() - 4);
            }
            shortcut.resolvedTarget = isLnk ? ResolveLnk(shortcut.path) : ResolveUrl(shortcut.path);
            shortcut.created = fd.ftCreationTime;
            if (ShouldIgnore(shortcut.name, shortcut.resolvedTarget)) {
                continue;
            }

            // Re-extract the icon only when the shortcut file changed.
            const auto cached = iconCache_.find(shortcut.path);
            if (cached != iconCache_.end() && CompareFileTime(&cached->second.lastWrite, &fd.ftLastWriteTime) == 0) {
                shortcut.icon = cached->second.icon;
            } else {
                shortcut.icon = ExtractIcon(shortcut.path);
            }
            freshCache[shortcut.path] = CachedIcon{fd.ftLastWriteTime, shortcut.icon};
            shortcuts.push_back(std::move(shortcut));
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }

    iconCache_ = std::move(freshCache);

    // Newest first: freshly installed games show up at the front of "New".
    std::sort(shortcuts.begin(), shortcuts.end(), [](const DesktopShortcut& a, const DesktopShortcut& b) {
        return CompareFileTime(&a.created, &b.created) > 0;
    });
    return shortcuts;
}
