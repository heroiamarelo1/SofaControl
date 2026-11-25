#pragma once

// Cover art for launcher tiles. Steam games use Steam's own CDN (no key);
// everything else is looked up on SteamGridDB (needs the user's free API key).
// Downloads, decoding and caching run on a background thread; images are cached
// in %APPDATA%\SofaControl\artwork and only downloaded once.

#include "ShortcutWatcher.h"  // IconImage

#include <Windows.h>

#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

enum class ArtKind {
    Portrait = 0,   // box art, 600x900 (tall tiles)
    Landscape = 1,  // banner, 920x430 (wide and large tiles)
    Icon = 2,       // square icon (small tiles)
    Hero = 3,       // wide background art for the selected game
};
constexpr int kArtKindCount = 4;
constexpr int kTileArtKindCount = 3;  // kinds a tile can show (have a user-chosen variant)

struct ArtRequest {
    std::wstring itemId;
    std::wstring name;
    std::wstring target;  // resolved shortcut target (steam://rungameid/<id> etc.)
    ArtKind kind = ArtKind::Portrait;
    int variant = 0;
    bool acceptLooseMatch = false;  // true: take the best search result even if the name isn't exact
};

struct ArtResult {
    std::wstring itemId;
    ArtKind kind = ArtKind::Portrait;
    int variant = 0;
    int variantCount = 0;  // how many alternatives exist (0 = nothing found)
    std::shared_ptr<const IconImage> image;  // null when nothing was found
};

class ArtworkProvider {
public:
    ArtworkProvider() = default;
    ~ArtworkProvider();
    ArtworkProvider(const ArtworkProvider&) = delete;
    ArtworkProvider& operator=(const ArtworkProvider&) = delete;

    void Start();
    void Stop();
    void SetApiKey(const std::wstring& key);
    void Request(const ArtRequest& request);
    bool TakeResults(std::vector<ArtResult>& out);

    // "steam://rungameid/123" / "steam://run/123" -> "123", otherwise empty.
    static std::wstring SteamAppId(const std::wstring& target);

private:
    void ThreadMain();
    ArtResult Process(const ArtRequest& request);
    std::vector<std::wstring> CandidateUrls(const ArtRequest& request);
    int FindSteamGridDbGame(const ArtRequest& request, const std::wstring& steamAppId);
    std::vector<std::wstring> SteamGridDbUrls(int gameId, ArtKind kind);
    std::vector<std::wstring> WebsiteIconUrls(const std::wstring& pageUrl);
    std::shared_ptr<const IconImage> FetchImage(const std::wstring& url, ArtKind kind);
    void LoadIndex();
    void SaveIndex();

    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    std::wstring apiKey_;
    std::deque<ArtRequest> queue_;
    std::vector<ArtResult> results_;

    // Background-thread state, persisted in artwork\index.json.
    std::wstring cacheDir_;
    std::map<std::wstring, int> gameIds_;  // search key -> SteamGridDB game id (-1 = none)
    std::map<std::wstring, std::vector<std::wstring>> urlLists_;  // "id:kind" -> image URLs
};
