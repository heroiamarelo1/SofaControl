#include "ArtworkProvider.h"

#include "AppConfig.h"
#include "MiniJson.h"

#include <wincodec.h>
#include <winhttp.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kSteamGridDbApi[] = L"https://www.steamgriddb.com/api/v2";
constexpr wchar_t kSteamCdn[] = L"https://cdn.cloudflare.steamstatic.com/steam/apps/";
constexpr UINT kMaxImageSide = 960;
constexpr UINT kMaxHeroSide = 1920;  // full-screen background
constexpr int kMaxAttempts = 3;

std::wstring Utf8ToWide(const std::string& bytes) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    if (n > 0) {
        MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), out.data(), n);
    }
    return out;
}

std::string WideToUtf8(const std::wstring& text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    if (n > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    }
    return out;
}

std::wstring UrlEncode(const std::wstring& text) {
    static const char kHex[] = "0123456789ABCDEF";
    std::wstring out;
    for (const unsigned char c : WideToUtf8(text)) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<wchar_t>(c));
        } else {
            out.push_back(L'%');
            out.push_back(static_cast<wchar_t>(kHex[c >> 4]));
            out.push_back(static_cast<wchar_t>(kHex[c & 15]));
        }
    }
    return out;
}

// "Call of Duty®: Modern Warfare" -> "callofdutymodernwarfare"
std::wstring Normalize(const std::wstring& name) {
    std::wstring out;
    for (const wchar_t c : name) {
        if (std::iswalnum(c)) {
            out.push_back(static_cast<wchar_t>(std::towlower(c)));
        }
    }
    return out;
}

std::wstring HashName(const std::wstring& text) {
    uint64_t hash = 1469598103934665603ULL;  // FNV-1a
    for (const wchar_t c : text) {
        hash ^= static_cast<uint64_t>(c);
        hash *= 1099511628211ULL;
    }
    wchar_t buf[24]{};
    swprintf_s(buf, L"%016llx", static_cast<unsigned long long>(hash));
    return buf;
}

const wchar_t* KindTag(ArtKind kind) {
    switch (kind) {
    case ArtKind::Landscape: return L"landscape";
    case ArtKind::Icon: return L"icon";
    case ArtKind::Hero: return L"hero";
    default: return L"portrait";
    }
}

bool HttpGet(const std::wstring& url, const std::wstring& headers, std::string& body, DWORD& status) {
    body.clear();
    status = 0;

    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = ARRAYSIZE(host);
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = ARRAYSIZE(path);
    wchar_t extra[2048]{};
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = ARRAYSIZE(extra);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) {
        return false;
    }

    HINTERNET session = WinHttpOpen(L"SofaControl", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        return false;
    }
    WinHttpSetTimeouts(session, 8000, 8000, 10000, 15000);
    HINTERNET connection = WinHttpConnect(session, host, parts.nPort, 0);
    const std::wstring object = std::wstring(path) + extra;
    HINTERNET request = connection
        ? WinHttpOpenRequest(connection, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES,
                             parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
        : nullptr;

    bool ok = false;
    if (request &&
        WinHttpSendRequest(request, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                           headers.empty() ? 0 : static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
        DWORD size = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
        ok = true;
        for (;;) {
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(request, &available)) {
                ok = false;
                break;
            }
            if (available == 0) {
                break;
            }
            const size_t offset = body.size();
            body.resize(offset + available);
            DWORD read = 0;
            if (!WinHttpReadData(request, body.data() + offset, available, &read)) {
                ok = false;
                break;
            }
            body.resize(offset + read);
            if (body.size() > 20 * 1024 * 1024) {
                ok = false;  // not an image we want
                break;
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return ok;
}

bool ReadBinary(const std::wstring& path, std::string& out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    out.assign(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = out.empty() || ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &read, nullptr);
    CloseHandle(file);
    return ok && read == out.size();
}

void WriteBinary(const std::wstring& path, const std::string& data) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
    CloseHandle(file);
}

// Decodes JPEG/PNG/... into premultiplied BGRA, scaled down to maxSide.
std::shared_ptr<const IconImage> Decode(const std::string& data, UINT maxSide) {
    if (data.empty()) {
        return nullptr;
    }
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
        return nullptr;
    }
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(data.data())),
                                            static_cast<DWORD>(data.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return nullptr;
    }
    // .ico files hold several sizes: use the largest, not the first (often 16 px).
    UINT frames = 1;
    decoder->GetFrameCount(&frames);
    UINT bestArea = 0;
    for (UINT i = 0; i < frames && i < 16; ++i) {
        ComPtr<IWICBitmapFrameDecode> candidate;
        UINT cw = 0, ch = 0;
        if (SUCCEEDED(decoder->GetFrame(i, &candidate)) && SUCCEEDED(candidate->GetSize(&cw, &ch)) &&
            cw * ch > bestArea) {
            bestArea = cw * ch;
            frame = candidate;
        }
    }
    if (!frame) {
        return nullptr;
    }

    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0) {
        return nullptr;
    }
    ComPtr<IWICBitmapSource> source = frame;
    const UINT longest = (std::max)(w, h);
    if (longest > maxSide) {
        const double k = static_cast<double>(maxSide) / longest;
        const UINT sw = (std::max)(1u, static_cast<UINT>(w * k));
        const UINT sh = (std::max)(1u, static_cast<UINT>(h * k));
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame.Get(), sw, sh, WICBitmapInterpolationModeFant))) {
            source = scaler;
            w = sw;
            h = sh;
        }
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }

    auto image = std::make_shared<IconImage>();
    image->width = w;
    image->height = h;
    image->pixels.resize(static_cast<size_t>(w) * h * 4);
    if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(image->pixels.size()), image->pixels.data()))) {
        return nullptr;
    }

    // Average colour (darkened) for the tile background behind letterboxing.
    double r = 0.0, g = 0.0, b = 0.0, n = 0.0;
    for (size_t i = 0; i < image->pixels.size(); i += 16) {
        b += image->pixels[i];
        g += image->pixels[i + 1];
        r += image->pixels[i + 2];
        n += 1.0;
    }
    if (n > 0.0) {
        const auto channel = [n](double sum) { return static_cast<uint32_t>((std::min)(255.0, sum / n * 0.45 + 18.0)); };
        image->tileColor = (channel(r) << 16) | (channel(g) << 8) | channel(b);
    }
    return image;
}

}  // namespace

ArtworkProvider::~ArtworkProvider() {
    Stop();
}

std::wstring ArtworkProvider::SteamAppId(const std::wstring& target) {
    std::wstring lower = target;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    for (const wchar_t* prefix : {L"steam://rungameid/", L"steam://run/", L"steam://launch/"}) {
        const size_t n = wcslen(prefix);
        if (lower.compare(0, n, prefix) == 0) {
            std::wstring id;
            for (size_t i = n; i < lower.size() && std::iswdigit(lower[i]); ++i) {
                id.push_back(lower[i]);
            }
            return id;
        }
    }
    return {};
}

void ArtworkProvider::Start() {
    if (thread_.joinable()) {
        return;
    }
    stop_ = false;
    thread_ = std::thread([this]() { ThreadMain(); });
}

void ArtworkProvider::Stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void ArtworkProvider::SetApiKey(const std::wstring& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    apiKey_ = key;
}

void ArtworkProvider::Request(const ArtRequest& request) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(request);
    }
    wake_.notify_one();
}

bool ArtworkProvider::TakeResults(std::vector<ArtResult>& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (results_.empty()) {
        return false;
    }
    out = std::move(results_);
    results_.clear();
    return true;
}

void ArtworkProvider::ThreadMain() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const std::wstring appData = AppConfig::AppDataDir();
    if (!appData.empty()) {
        cacheDir_ = appData + L"\\artwork";
        CreateDirectoryW(cacheDir_.c_str(), nullptr);
    }
    LoadIndex();

    for (;;) {
        ArtRequest request;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this]() { return stop_ || !queue_.empty(); });
            if (stop_) {
                break;
            }
            request = std::move(queue_.front());
            queue_.pop_front();
        }
        ArtResult result = Process(request);
        std::lock_guard<std::mutex> lock(mutex_);
        results_.push_back(std::move(result));
    }

    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
}

ArtResult ArtworkProvider::Process(const ArtRequest& request) {
    ArtResult result;
    result.itemId = request.itemId;
    result.kind = request.kind;
    result.variant = request.variant;

    const std::vector<std::wstring> urls = CandidateUrls(request);
    result.variantCount = static_cast<int>(urls.size());
    if (urls.empty()) {
        return result;
    }
    // Try the chosen variant, then the next ones if a download fails.
    const int count = static_cast<int>(urls.size());
    const int start = ((request.variant % count) + count) % count;
    for (int attempt = 0; attempt < (std::min)(kMaxAttempts, count); ++attempt) {
        const int index = (start + attempt) % count;
        if (auto image = FetchImage(urls[static_cast<size_t>(index)], request.kind)) {
            result.variant = index;
            result.image = std::move(image);
            break;
        }
    }
    return result;
}

std::vector<std::wstring> ArtworkProvider::CandidateUrls(const ArtRequest& request) {
    std::vector<std::wstring> urls;

    // Websites: the site's own icons, straight from the site (no third party).
    const std::wstring lowerTarget = [&]() {
        std::wstring t = request.target;
        std::transform(t.begin(), t.end(), t.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        return t;
    }();
    if (lowerTarget.rfind(L"http://", 0) == 0 || lowerTarget.rfind(L"https://", 0) == 0) {
        return request.kind == ArtKind::Icon ? WebsiteIconUrls(request.target) : urls;
    }
    const std::wstring steamAppId = SteamAppId(request.target);

    // Steam's own art first for Steam games (no key needed).
    if (!steamAppId.empty()) {
        const std::wstring base = std::wstring(kSteamCdn) + steamAppId + L"/";
        if (request.kind == ArtKind::Portrait) {
            urls.push_back(base + L"library_600x900_2x.jpg");
            urls.push_back(base + L"library_600x900.jpg");  // older games only have this one
        } else if (request.kind == ArtKind::Landscape) {
            urls.push_back(base + L"header.jpg");
        } else if (request.kind == ArtKind::Hero) {
            urls.push_back(base + L"library_hero.jpg");
        }
    }

    const int gameId = FindSteamGridDbGame(request, steamAppId);
    if (gameId > 0) {
        for (const std::wstring& url : SteamGridDbUrls(gameId, request.kind)) {
            urls.push_back(url);
        }
    }
    return urls;
}

std::vector<std::wstring> ArtworkProvider::WebsiteIconUrls(const std::wstring& pageUrl) {
    const size_t hostEnd = pageUrl.find_first_of(L"/?#", pageUrl.find(L"://") + 3);
    const std::wstring origin = pageUrl.substr(0, hostEnd);
    const std::wstring scheme = pageUrl.substr(0, pageUrl.find(L"://"));
    const std::wstring listKey = L"site:" + origin;
    if (const auto found = urlLists_.find(listKey); found != urlLists_.end()) {
        return found->second;
    }

    // Icons the page itself declares: <link rel="icon|apple-touch-icon" href sizes>.
    struct Candidate { int size; std::wstring url; };
    std::vector<Candidate> declared;
    std::string body;
    DWORD status = 0;
    if (HttpGet(pageUrl, std::wstring(), body, status) && status == 200) {
        const std::wstring html = Utf8ToWide(body.substr(0, 512 * 1024));
        std::wstring lower = html;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        auto attribute = [&](size_t tagStart, size_t tagEnd, const wchar_t* name) {
            const std::wstring key = std::wstring(name) + L"=";
            size_t at = lower.find(key, tagStart);
            while (at != std::wstring::npos && at < tagEnd && at > 0 && std::iswalnum(lower[at - 1])) {
                at = lower.find(key, at + 1);  // e.g. "data-href=" isn't "href="
            }
            if (at == std::wstring::npos || at >= tagEnd) {
                return std::wstring();
            }
            size_t start = at + key.size();
            wchar_t quote = html[start];
            size_t end;
            if (quote == L'"' || quote == L'\'') {
                ++start;
                end = html.find(quote, start);
            } else {
                end = html.find_first_of(L" >", start);
            }
            return (end == std::wstring::npos || end > tagEnd) ? std::wstring() : html.substr(start, end - start);
        };
        for (size_t tag = lower.find(L"<link"); tag != std::wstring::npos; tag = lower.find(L"<link", tag + 5)) {
            const size_t tagEnd = lower.find(L'>', tag);
            if (tagEnd == std::wstring::npos) {
                break;
            }
            const std::wstring rel = attribute(tag, tagEnd, L"rel");
            std::wstring href = attribute(tag, tagEnd, L"href");
            std::wstring relLower = rel;
            std::transform(relLower.begin(), relLower.end(), relLower.begin(),
                           [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            if (relLower.find(L"icon") == std::wstring::npos || href.empty() || relLower.find(L"mask") != std::wstring::npos) {
                continue;
            }
            for (size_t amp; (amp = href.find(L"&amp;")) != std::wstring::npos;) {
                href.replace(amp, 5, L"&");
            }
            std::wstring hrefLower = href;
            std::transform(hrefLower.begin(), hrefLower.end(), hrefLower.begin(),
                           [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            if (hrefLower.find(L".svg") != std::wstring::npos || hrefLower.rfind(L"data:", 0) == 0) {
                continue;  // WIC can't decode SVG
            }
            int size = relLower.find(L"apple-touch-icon") != std::wstring::npos ? 180 : 32;
            const std::wstring sizes = attribute(tag, tagEnd, L"sizes");
            if (!sizes.empty()) {
                size = (std::max)(size, _wtoi(sizes.c_str()));  // "192x192" -> 192
            }
            std::wstring url;
            if (hrefLower.rfind(L"http://", 0) == 0 || hrefLower.rfind(L"https://", 0) == 0) {
                url = href;
            } else if (href.rfind(L"//", 0) == 0) {
                url = scheme + L":" + href;
            } else if (!href.empty() && href[0] == L'/') {
                url = origin + href;
            } else {
                url = origin + L"/" + href;
            }
            declared.push_back({size, url});
        }
    }
    std::stable_sort(declared.begin(), declared.end(),
                     [](const Candidate& a, const Candidate& b) { return a.size > b.size; });

    std::vector<std::wstring> urls;
    for (const Candidate& c : declared) {
        if (std::find(urls.begin(), urls.end(), c.url) == urls.end() && urls.size() < 4) {
            urls.push_back(c.url);
        }
    }
    // Conventional locations as a fallback.
    for (const wchar_t* path : {L"/apple-touch-icon.png", L"/favicon.ico"}) {
        const std::wstring url = origin + path;
        if (std::find(urls.begin(), urls.end(), url) == urls.end()) {
            urls.push_back(url);
        }
    }
    urlLists_[listKey] = urls;
    SaveIndex();
    return urls;
}

int ArtworkProvider::FindSteamGridDbGame(const ArtRequest& request, const std::wstring& steamAppId) {
    std::wstring key;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        key = apiKey_;
    }
    const std::wstring normalized = Normalize(request.name);
    const std::wstring cacheKey = !steamAppId.empty() ? L"steam:" + steamAppId
                                : (request.acceptLooseMatch ? L"loose:" : L"exact:") + normalized;
    if (const auto found = gameIds_.find(cacheKey); found != gameIds_.end()) {
        return found->second;
    }
    if (key.empty() || (steamAppId.empty() && normalized.empty())) {
        return -1;  // not cached: retried once a key is set
    }

    const std::wstring headers = L"Authorization: Bearer " + key + L"\r\n";
    std::string body;
    DWORD status = 0;
    int gameId = -1;
    const std::wstring url = !steamAppId.empty()
        ? std::wstring(kSteamGridDbApi) + L"/games/steam/" + steamAppId
        : std::wstring(kSteamGridDbApi) + L"/search/autocomplete/" + UrlEncode(request.name);
    if (!HttpGet(url, headers, body, status) || status == 401 || status >= 500) {
        return -1;  // network/key problem: don't cache, try again later
    }

    json::Value root;
    if (status == 200 && json::Parse(Utf8ToWide(body), root) && root.GetBool(L"success")) {
        const json::Value* data = root.Find(L"data");
        if (data && data->IsObject()) {
            gameId = static_cast<int>(data->GetNumber(L"id", -1));  // /games/steam
        } else if (data && data->IsArray()) {
            for (const json::Value& game : data->array) {
                if (Normalize(game.GetString(L"name")) == normalized) {
                    gameId = static_cast<int>(game.GetNumber(L"id", -1));
                    break;
                }
            }
            if (gameId <= 0 && request.acceptLooseMatch && !data->array.empty()) {
                gameId = static_cast<int>(data->array.front().GetNumber(L"id", -1));
            }
        }
    }
    gameIds_[cacheKey] = gameId;
    SaveIndex();
    return gameId;
}

std::vector<std::wstring> ArtworkProvider::SteamGridDbUrls(int gameId, ArtKind kind) {
    const std::wstring listKey = std::to_wstring(gameId) + L":" + KindTag(kind);
    if (const auto found = urlLists_.find(listKey); found != urlLists_.end()) {
        return found->second;
    }
    std::wstring key;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        key = apiKey_;
    }
    if (key.empty()) {
        return {};
    }

    std::wstring url = std::wstring(kSteamGridDbApi);
    const std::wstring filters = L"types=static&nsfw=false&humor=false&epilepsy=false";
    switch (kind) {
    case ArtKind::Portrait:
        url += L"/grids/game/" + std::to_wstring(gameId) + L"?dimensions=600x900&" + filters;
        break;
    case ArtKind::Landscape:
        url += L"/grids/game/" + std::to_wstring(gameId) + L"?dimensions=920x430,460x215&" + filters;
        break;
    case ArtKind::Icon:
        url += L"/icons/game/" + std::to_wstring(gameId) + L"?" + filters;
        break;
    case ArtKind::Hero:
        url += L"/heroes/game/" + std::to_wstring(gameId) + L"?" + filters;
        break;
    }

    std::string body;
    DWORD status = 0;
    if (!HttpGet(url, L"Authorization: Bearer " + key + L"\r\n", body, status) || status != 200) {
        return {};
    }
    std::vector<std::wstring> urls;
    json::Value root;
    if (json::Parse(Utf8ToWide(body), root)) {
        if (const json::Value* data = root.Find(L"data"); data && data->IsArray()) {
            for (const json::Value& entry : data->array) {
                const std::wstring imageUrl = entry.GetString(L"url");
                if (!imageUrl.empty()) {
                    urls.push_back(imageUrl);
                }
                if (urls.size() >= 12) {
                    break;
                }
            }
        }
    }
    urlLists_[listKey] = urls;
    SaveIndex();
    return urls;
}

std::shared_ptr<const IconImage> ArtworkProvider::FetchImage(const std::wstring& url, ArtKind kind) {
    const UINT maxSide = kind == ArtKind::Hero ? kMaxHeroSide : kMaxImageSide;
    const std::wstring file = cacheDir_.empty() ? std::wstring()
                                                : cacheDir_ + L"\\" + KindTag(kind) + L"_" + HashName(url) + L".img";
    std::string data;
    if (!file.empty() && ReadBinary(file, data)) {
        if (auto image = Decode(data, maxSide)) {
            return image;
        }
    }
    DWORD status = 0;
    if (!HttpGet(url, std::wstring(), data, status) || status != 200) {
        return nullptr;
    }
    auto image = Decode(data, maxSide);
    if (image && !file.empty()) {
        WriteBinary(file, data);
    }
    return image;
}

void ArtworkProvider::LoadIndex() {
    if (cacheDir_.empty()) {
        return;
    }
    std::wstring text;
    json::Value root;
    if (!json::ReadFileUtf8(cacheDir_ + L"\\index.json", text) || !json::Parse(text, root)) {
        return;
    }
    if (const json::Value* games = root.Find(L"games"); games && games->IsObject()) {
        for (const auto& entry : games->object) {
            if (entry.second.type == json::Value::Type::Number && entry.second.number > 0) {
                gameIds_[entry.first] = static_cast<int>(entry.second.number);  // misses are retried
            }
        }
    }
    if (const json::Value* lists = root.Find(L"images"); lists && lists->IsObject()) {
        for (const auto& entry : lists->object) {
            std::vector<std::wstring> urls;
            for (const json::Value& url : entry.second.array) {
                if (url.type == json::Value::Type::String) {
                    urls.push_back(url.string);
                }
            }
            if (!urls.empty()) {
                urlLists_[entry.first] = std::move(urls);
            }
        }
    }
}

void ArtworkProvider::SaveIndex() {
    if (cacheDir_.empty()) {
        return;
    }
    json::Value root = json::Value::MakeObject();
    json::Value games = json::Value::MakeObject();
    for (const auto& entry : gameIds_) {
        games.object.emplace_back(entry.first, json::Value::MakeNumber(entry.second));
    }
    root.Set(L"games", std::move(games));
    json::Value lists = json::Value::MakeObject();
    for (const auto& entry : urlLists_) {
        json::Value urls = json::Value::MakeArray();
        for (const std::wstring& url : entry.second) {
            urls.array.push_back(json::Value::MakeString(url));
        }
        lists.object.emplace_back(entry.first, std::move(urls));
    }
    root.Set(L"images", std::move(lists));
    json::WriteFileAtomic(cacheDir_ + L"\\index.json", json::Write(root));
}
