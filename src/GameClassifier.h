#pragma once

// Decides whether a shortcut target is a game, and where its files live (so the
// launcher can tell when the game has exited).

#include <set>
#include <string>
#include <vector>

namespace GameClassifier {

struct Context {
    std::vector<std::wstring> gameFolders;   // lower-case, trailing backslash
    std::set<std::wstring> windowsGameExes;  // lower-case exe paths Windows marked as games
};

// Reads the games Windows itself detected (Game Bar's GameConfigStore).
std::set<std::wstring> LoadWindowsGameList();

// Scores the evidence (store link, game folder, Windows game list, engine files,
// graphics/controller DLLs). True means "treat as a game".
bool LooksLikeGame(const std::wstring& resolvedTarget, const Context& context);

// Folder whose processes belong to the game: for exe targets the game's install
// folder (the direct child of a game root such as C:\Games\X), for Steam games
// the Steam install dir. Empty when unknown.
std::wstring WatchFolder(const std::wstring& resolvedTarget, const Context& context);

// Folder of the exe whose windows an app tile opens (lower-case, trailing
// backslash). Explorer / shell: / ms-settings: targets map to the Windows
// folder. Empty for web links and other protocols.
std::wstring AppWatchFolder(const std::wstring& resolvedTarget, const std::wstring& command);

}  // namespace GameClassifier
