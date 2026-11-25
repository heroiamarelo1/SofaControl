#include "GameClassifier.h"

#include "ArtworkProvider.h"  // SteamAppId

#include <Windows.h>
#include <dbghelp.h>
#include <shlwapi.h>

#include <algorithm>
#include <cwctype>
#include <string>

namespace {

constexpr int kGameThreshold = 3;

std::wstring ToLower(std::wstring text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return text;
}

bool StartsWith(const std::wstring& text, const std::wstring& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring ParentDir(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1);
}

bool AnyFileMatches(const std::wstring& pattern) {
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return false;
    }
    FindClose(find);
    return true;
}

// <dir>\<Project>\Content\Paks\*.pak
bool HasUnrealPaks(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((dir + L"*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool found = false;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.') {
            found = AnyFileMatches(dir + fd.cFileName + L"\\Content\\Paks\\*.pak");
        }
    } while (!found && FindNextFileW(find, &fd));
    FindClose(find);
    return found;
}

bool IsStoreLink(const std::wstring& lowerTarget) {
    static const wchar_t* kSchemes[] = {
        L"steam://", L"com.epicgames.launcher://", L"goggalaxy://", L"uplay://", L"origin://",
        L"origin2://", L"eadm://", L"heroic://", L"itch://", L"xbox://", L"ms-xbl-",
    };
    for (const wchar_t* scheme : kSchemes) {
        if (StartsWith(lowerTarget, scheme)) {
            return true;
        }
    }
    return false;
}

// Looks at the exe's real import table (not strings: Chromium/Electron apps
// mention xinput and d3d12 but only load them on demand).
int ImportScore(const std::wstring& exePath) {
    HMODULE image = LoadLibraryExW(exePath.c_str(), nullptr,
                                   LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE);
    if (!image) {
        return 0;
    }
    // Data-file handles have flag bits in the low bits of the address.
    auto* base = reinterpret_cast<BYTE*>(reinterpret_cast<ULONG_PTR>(image) & ~static_cast<ULONG_PTR>(3));
    int score = 0;
    ULONG size = 0;
    auto* imports = static_cast<IMAGE_IMPORT_DESCRIPTOR*>(
        ImageDirectoryEntryToData(base, TRUE, IMAGE_DIRECTORY_ENTRY_IMPORT, &size));
    bool xinput = false;
    bool modernGraphics = false;
    for (; imports && imports->Name != 0 && size >= sizeof(IMAGE_IMPORT_DESCRIPTOR); ++imports) {
        std::string dll(reinterpret_cast<const char*>(base + imports->Name));
        std::transform(dll.begin(), dll.end(), dll.begin(),
                       [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); });
        xinput |= dll.rfind("xinput", 0) == 0;
        modernGraphics |= dll == "d3d12.dll" || dll == "vulkan-1.dll";
    }
    FreeLibrary(image);
    if (xinput) score += 2;  // reads a game controller
    if (modernGraphics) score += 1;
    return score;
}

std::wstring ReadRegString(HKEY root, const wchar_t* path, const wchar_t* name) {
    wchar_t buffer[1024]{};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(root, path, name, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS) {
        return {};
    }
    return buffer;
}

// Minimal VDF reading: the value after `"key"` on the same line, with \\ unescaped.
std::wstring VdfValue(const std::wstring& line, const wchar_t* key) {
    const std::wstring quotedKey = std::wstring(L"\"") + key + L"\"";
    const size_t at = ToLower(line).find(quotedKey);
    if (at == std::wstring::npos) {
        return {};
    }
    const size_t open = line.find(L'"', at + quotedKey.size());
    const size_t close = open == std::wstring::npos ? std::wstring::npos : line.find(L'"', open + 1);
    if (close == std::wstring::npos) {
        return {};
    }
    std::wstring value = line.substr(open + 1, close - open - 1);
    std::wstring unescaped;
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == L'\\' && i + 1 < value.size() && value[i + 1] == L'\\') {
            ++i;
        }
        unescaped.push_back(value[i]);
    }
    return unescaped;
}

std::vector<std::wstring> ReadLines(const std::wstring& path) {
    std::vector<std::wstring> lines;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return lines;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    std::string bytes(static_cast<size_t>((std::min)(size.QuadPart, 4LL * 1024 * 1024)), '\0');
    DWORD read = 0;
    ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    bytes.resize(read);
    const int n = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    std::wstring text(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), n);
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) end = text.size();
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

std::wstring SteamInstallDir(const std::wstring& appId) {
    std::wstring steamPath = ReadRegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (steamPath.empty()) {
        return {};
    }
    std::replace(steamPath.begin(), steamPath.end(), L'/', L'\\');

    std::vector<std::wstring> libraries{steamPath};
    for (const std::wstring& line : ReadLines(steamPath + L"\\steamapps\\libraryfolders.vdf")) {
        const std::wstring path = VdfValue(line, L"path");
        if (!path.empty()) {
            libraries.push_back(path);
        }
    }
    for (const std::wstring& library : libraries) {
        const std::wstring manifest = library + L"\\steamapps\\appmanifest_" + appId + L".acf";
        for (const std::wstring& line : ReadLines(manifest)) {
            const std::wstring installDir = VdfValue(line, L"installdir");
            if (!installDir.empty()) {
                return ToLower(library + L"\\steamapps\\common\\" + installDir + L"\\");
            }
        }
    }
    return {};
}

}  // namespace

std::set<std::wstring> GameClassifier::LoadWindowsGameList() {
    std::set<std::wstring> exes;
    HKEY children = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"System\\GameConfigStore\\Children", 0, KEY_READ, &children) != ERROR_SUCCESS) {
        return exes;
    }
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD nameLength = ARRAYSIZE(name);
        if (RegEnumKeyExW(children, i, name, &nameLength, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        const std::wstring exe = ReadRegString(children, name, L"MatchedExeFullPath");
        if (!exe.empty()) {
            exes.insert(ToLower(exe));
        }
    }
    RegCloseKey(children);
    return exes;
}

bool GameClassifier::LooksLikeGame(const std::wstring& resolvedTarget, const Context& context) {
    const std::wstring target = ToLower(resolvedTarget);
    if (target.empty()) {
        return false;
    }
    if (IsStoreLink(target)) {
        return true;
    }

    int score = 0;
    for (const std::wstring& folder : context.gameFolders) {
        if (StartsWith(target, folder)) {
            score += 3;
            break;
        }
    }
    if (context.windowsGameExes.count(target) != 0) {
        score += 3;
    }
    if (score >= kGameThreshold) {
        return true;
    }

    const std::wstring dir = ParentDir(target);
    if (dir.empty() || !FileExists(target)) {
        return false;
    }
    // Engine fingerprints next to the exe.
    static const wchar_t* kEngineFiles[] = {
        L"unityplayer.dll", L"gameassembly.dll", L"steam_api64.dll", L"steam_api.dll",
        L"eossdk-win64-shipping.dll", L"galaxy64.dll",
    };
    for (const wchar_t* file : kEngineFiles) {
        if (FileExists(dir + file)) {
            score += 2;
            break;
        }
    }
    // Unreal layout: <game>\Binaries\Win64\x.exe or <game>\<Project>\Content\Paks next to it.
    // (Plain *.pak files alone don't count: Electron apps ship resources.pak.)
    if (target.find(L"\\binaries\\win64\\") != std::wstring::npos || HasUnrealPaks(dir)) {
        score += 2;
    }
    if (score < kGameThreshold && (target.size() > 4 && target.compare(target.size() - 4, 4, L".exe") == 0)) {
        score += ImportScore(target);
    }
    return score >= kGameThreshold;
}

std::wstring GameClassifier::WatchFolder(const std::wstring& resolvedTarget, const Context& context) {
    const std::wstring steamId = ArtworkProvider::SteamAppId(resolvedTarget);
    if (!steamId.empty()) {
        return SteamInstallDir(steamId);
    }
    const std::wstring target = ToLower(resolvedTarget);
    if (target.empty() || IsStoreLink(target) || target.find(L"://") != std::wstring::npos) {
        return {};
    }
    // Under a game root: the whole game folder (C:\Games\X\), whatever exe runs.
    for (const std::wstring& root : context.gameFolders) {
        if (StartsWith(target, root)) {
            const size_t next = target.find(L'\\', root.size());
            return next == std::wstring::npos ? std::wstring() : target.substr(0, next + 1);
        }
    }
    std::wstring dir = ParentDir(target);
    // Unreal games run from <game>\Binaries\Win64: watch the game folder above it.
    const size_t binaries = dir.find(L"\\binaries\\win64\\");
    if (binaries != std::wstring::npos) {
        const size_t gameRoot = dir.find_last_of(L'\\', binaries - 1);
        if (gameRoot != std::wstring::npos) {
            dir = dir.substr(0, gameRoot + 1);
        }
    }
    return dir;
}

std::wstring GameClassifier::AppWatchFolder(const std::wstring& resolvedTarget, const std::wstring& command) {
    const std::wstring target = ToLower(resolvedTarget.empty() ? command : resolvedTarget);
    if (target.empty()) {
        return {};
    }
    // Explorer windows, shell folders and Settings all live under C:\Windows.
    if (StartsWith(target, L"shell:") || StartsWith(target, L"ms-settings:") || target == L"explorer.exe" ||
        target.find(L"\\explorer.exe") != std::wstring::npos) {
        wchar_t windowsDir[MAX_PATH]{};
        GetWindowsDirectoryW(windowsDir, MAX_PATH);
        return ToLower(std::wstring(windowsDir) + L"\\");
    }
    if (StartsWith(target, L"http://") || StartsWith(target, L"https://")) {
        // Web page: whatever the default browser is.
        wchar_t browser[MAX_PATH]{};
        DWORD size = ARRAYSIZE(browser);
        if (SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_EXECUTABLE, L"https", L"open", browser, &size))) {
            return ParentDir(ToLower(browser));
        }
        return {};
    }
    if (target.find(L"://") != std::wstring::npos || target.find(L':') == target.size() - 1) {
        return {};  // other protocols: we can't tell which app handles it
    }
    if (FileExists(target)) {
        return ParentDir(target);
    }
    // Bare names like "notepad.exe": look them up like the shell would.
    wchar_t found[MAX_PATH]{};
    if (SearchPathW(nullptr, target.c_str(), L".exe", MAX_PATH, found, nullptr) > 0) {
        return ParentDir(ToLower(found));
    }
    return {};
}
