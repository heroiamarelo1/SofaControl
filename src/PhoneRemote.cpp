// winsock2.h must come before Windows.h (pulled in by the headers below).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "PhoneRemote.h"

#include "KeyboardInput.h"
#include "resource.h"

#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace {

constexpr wchar_t kFirewallRuleName[] = L"SofaControl Phone Remote";
constexpr size_t kMaxHeaderBytes = 16 * 1024;
constexpr size_t kMaxMessageBytes = 256 * 1024;
constexpr size_t kMaxTextChars = 20000;

std::atomic_int g_activeClients{0};

bool IsPrivateAddress(const sockaddr_in& address) {
    const uint32_t ip = ntohl(address.sin_addr.s_addr);
    return (ip >> 24) == 10 ||                 // 10.0.0.0/8
           (ip >> 20) == ((172u << 4) | 1) ||  // 172.16.0.0/12
           (ip >> 16) == ((192u << 8) | 168) ||  // 192.168.0.0/16
           (ip >> 16) == ((169u << 8) | 254) ||  // link-local
           (ip >> 24) == 127;                  // this PC
}

bool SendAll(SOCKET s, const char* data, size_t length) {
    while (length > 0) {
        const int sent = send(s, data, static_cast<int>((std::min)(length, size_t(64 * 1024))), 0);
        if (sent <= 0) {
            return false;
        }
        data += sent;
        length -= static_cast<size_t>(sent);
    }
    return true;
}

bool SendAll(SOCKET s, const std::string& text) {
    return SendAll(s, text.data(), text.size());
}

bool RecvExact(SOCKET s, unsigned char* buffer, size_t length) {
    while (length > 0) {
        const int got = recv(s, reinterpret_cast<char*>(buffer), static_cast<int>(length), 0);
        if (got <= 0) {
            return false;
        }
        buffer += got;
        length -= static_cast<size_t>(got);
    }
    return true;
}

std::string ToLower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// Value of an HTTP header (case-insensitive name), trimmed; empty if missing.
std::string HeaderValue(const std::string& headers, const char* name) {
    const std::string lower = ToLower(headers);
    const std::string needle = std::string("\r\n") + name + ":";
    const size_t at = lower.find(needle);
    if (at == std::string::npos) {
        return {};
    }
    size_t start = at + needle.size();
    const size_t end = headers.find("\r\n", start);
    while (start < end && headers[start] == ' ') ++start;
    std::string value = headers.substr(start, end - start);
    while (!value.empty() && value.back() == ' ') value.pop_back();
    return value;
}

std::string QueryParam(const std::string& query, const char* name) {
    const std::string prefix = std::string(name) + "=";
    size_t start = 0;
    while (start <= query.size()) {
        const size_t end = query.find('&', start);
        const std::string part = query.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.compare(0, prefix.size(), prefix) == 0) {
            return part.substr(prefix.size());
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return {};
}

bool ConstantTimeEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

std::string Base64(const unsigned char* data, size_t length) {
    static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < length; i += 3) {
        const uint32_t n = (uint32_t(data[i]) << 16) | (i + 1 < length ? uint32_t(data[i + 1]) << 8 : 0) |
                           (i + 2 < length ? uint32_t(data[i + 2]) : 0);
        out.push_back(kTable[(n >> 18) & 63]);
        out.push_back(kTable[(n >> 12) & 63]);
        out.push_back(i + 1 < length ? kTable[(n >> 6) & 63] : '=');
        out.push_back(i + 2 < length ? kTable[n & 63] : '=');
    }
    return out;
}

// Sec-WebSocket-Accept = base64(SHA-1(key + magic GUID)), per RFC 6455.
std::string WebSocketAccept(const std::string& clientKey) {
    const std::string input = clientKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char hash[20]{};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA1_ALGORITHM, nullptr, 0) == 0) {
        BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(input.data())),
                   static_cast<ULONG>(input.size()), hash, sizeof(hash));
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    return Base64(hash, sizeof(hash));
}

std::string LoadPage() {
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PHONE_HTML), RT_RCDATA);
    HGLOBAL handle = resource ? LoadResource(nullptr, resource) : nullptr;
    const void* data = handle ? LockResource(handle) : nullptr;
    return data ? std::string(static_cast<const char*>(data), SizeofResource(nullptr, resource)) : std::string();
}

void RunHidden(std::wstring commandLine) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                       &pi)) {
        WaitForSingleObject(pi.hProcess, 15000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

std::wstring NetshPath() {
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    return std::wstring(L"\"") + system + L"\\netsh.exe\"";
}

// Allow inbound connections to SofaControl on this port from private (home)
// and domain networks, so Windows doesn't block the phone (or pop up a prompt
// that would need a mouse). Public networks stay blocked.
void EnsureFirewallRule(unsigned short port) {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    RunHidden(NetshPath() + L" advfirewall firewall delete rule name=\"" + kFirewallRuleName + L"\"");
    RunHidden(NetshPath() + L" advfirewall firewall add rule name=\"" + kFirewallRuleName +
              L"\" dir=in action=allow protocol=TCP localport=" + std::to_wstring(port) + L" program=\"" + exe +
              L"\" profile=private,domain");
}

}  // namespace

// ---------------------------------------------------------------------------

PhoneRemote::~PhoneRemote() {
    Stop();
}

std::string PhoneRemote::NewKey() {
    static const char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    unsigned char random[24]{};
    BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    std::string key;
    for (const unsigned char byte : random) {
        key.push_back(kAlphabet[byte % (sizeof(kAlphabet) - 1)]);
    }
    return key;
}

std::wstring PhoneRemote::LocalIPv4() {
    // The address of the adapter that has a default gateway (the home network).
    ULONG size = 16 * 1024;
    std::vector<unsigned char> buffer(size);
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG result = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                        adapters, &size);
    if (result == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        result = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                      adapters, &size);
    }
    if (result != NO_ERROR) {
        return L"127.0.0.1";
    }
    std::wstring fallback;
    for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
            continue;
        }
        for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
            const auto* address = reinterpret_cast<sockaddr_in*>(unicast->Address.lpSockaddr);
            if (!IsPrivateAddress(*address) || (ntohl(address->sin_addr.s_addr) >> 24) == 127) {
                continue;
            }
            wchar_t text[INET_ADDRSTRLEN]{};
            InetNtopW(AF_INET, &address->sin_addr, text, INET_ADDRSTRLEN);
            if (adapter->FirstGatewayAddress) {
                return text;  // preferred: the network with internet access
            }
            if (fallback.empty()) {
                fallback = text;
            }
        }
    }
    return fallback.empty() ? L"127.0.0.1" : fallback;
}

void PhoneRemote::RemoveFirewallRule() {
    RunHidden(NetshPath() + L" advfirewall firewall delete rule name=\"" + kFirewallRuleName + L"\"");
}

std::wstring PhoneRemote::Url() const {
    return L"http://" + LocalIPv4() + L":" + std::to_wstring(port_) + L"/?k=" +
           std::wstring(key_.begin(), key_.end());
}

bool PhoneRemote::Start(unsigned short port, const std::string& key, HWND notifyWindow, UINT notifyMessage) {
    if (running_) {
        return true;
    }
    page_ = LoadPage();
    if (page_.empty() || key.empty()) {
        return false;
    }
    key_ = key;
    port_ = port;
    notifyWindow_ = notifyWindow;
    notifyMessage_ = notifyMessage;
    stopping_ = false;
    running_ = true;
    serverThread_ = std::thread([this]() { ServerThread(); });
    return true;
}

void PhoneRemote::Stop() {
    if (!running_) {
        return;
    }
    stopping_ = true;
    const Socket listener = listener_.exchange(kNoSocket);
    if (listener != kNoSocket) {
        closesocket(static_cast<SOCKET>(listener));  // wakes accept()
    }
    if (serverThread_.joinable()) {
        serverThread_.join();
    }
    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        for (const Socket s : clientSockets_) {
            shutdown(static_cast<SOCKET>(s), SD_BOTH);  // wakes recv(); the client thread closes it
        }
    }
    for (int i = 0; i < 300 && g_activeClients.load() > 0; ++i) {
        Sleep(10);
    }
    WSACleanup();
    running_ = false;
}

void PhoneRemote::ServerThread() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return;
    }
    EnsureFirewallRule(port_);
    if (stopping_) {
        return;
    }

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        return;
    }
    BOOL exclusive = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port_);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || listen(listener, 8) != 0) {
        closesocket(listener);
        return;
    }
    listener_ = static_cast<Socket>(listener);
    if (stopping_) {  // Stop() ran while we were binding
        if (listener_.exchange(kNoSocket) != kNoSocket) closesocket(listener);
        return;
    }

    while (!stopping_) {
        sockaddr_in peer{};
        int peerSize = sizeof(peer);
        SOCKET client = accept(listener, reinterpret_cast<sockaddr*>(&peer), &peerSize);
        if (client == INVALID_SOCKET) {
            if (stopping_) break;
            Sleep(50);
            continue;
        }
        if (!IsPrivateAddress(peer)) {
            closesocket(client);  // only the home network
            continue;
        }
        BOOL noDelay = TRUE;  // small mouse messages must not wait for Nagle
        setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));

        std::lock_guard<std::mutex> lock(clientsMutex_);
        clientSockets_.push_back(static_cast<Socket>(client));
        ++g_activeClients;
        std::thread([this, client]() {
            HandleClient(static_cast<Socket>(client));
            {
                std::lock_guard<std::mutex> inner(clientsMutex_);
                clientSockets_.erase(std::remove(clientSockets_.begin(), clientSockets_.end(), static_cast<Socket>(client)),
                                     clientSockets_.end());
            }
            closesocket(client);
            --g_activeClients;
        }).detach();
    }
}

void PhoneRemote::HandleClient(Socket clientHandle) {
    const SOCKET client = static_cast<SOCKET>(clientHandle);
    DWORD timeout = 10000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

    std::string request;
    char chunk[2048];
    while (request.find("\r\n\r\n") == std::string::npos) {
        const int got = recv(client, chunk, sizeof(chunk), 0);
        if (got <= 0 || request.size() > kMaxHeaderBytes) {
            return;
        }
        request.append(chunk, static_cast<size_t>(got));
    }

    // "GET /path?query HTTP/1.1"
    const size_t lineEnd = request.find("\r\n");
    const std::string line = request.substr(0, lineEnd);
    const size_t firstSpace = line.find(' ');
    const size_t secondSpace = line.find(' ', firstSpace + 1);
    if (firstSpace == std::string::npos || secondSpace == std::string::npos || line.compare(0, firstSpace, "GET") != 0) {
        SendAll(client, "HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return;
    }
    const std::string target = line.substr(firstSpace + 1, secondSpace - firstSpace - 1);
    const size_t question = target.find('?');
    const std::string path = target.substr(0, question);
    const std::string query = question == std::string::npos ? std::string() : target.substr(question + 1);

    if (path == "/favicon.ico") {
        SendAll(client, "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n");
        return;
    }
    if (!ConstantTimeEquals(QueryParam(query, "k"), key_)) {
        const std::string body = "This link has expired. Scan the QR code in SofaControl again.";
        SendAll(client, "HTTP/1.1 403 Forbidden\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        return;
    }

    if (path == "/" || path == "/index.html") {
        SendAll(client, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                        "Content-Length: " + std::to_string(page_.size()) + "\r\nConnection: close\r\n\r\n");
        SendAll(client, page_);
        return;
    }
    if (path == "/ws") {
        const std::string clientKey = HeaderValue(request, "sec-websocket-key");
        if (ToLower(HeaderValue(request, "upgrade")) != "websocket" || clientKey.empty()) {
            SendAll(client, "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            return;
        }
        SendAll(client, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        "Sec-WebSocket-Accept: " + WebSocketAccept(clientKey) + "\r\n\r\n");
        HandleWebSocket(clientHandle);
        return;
    }
    SendAll(client, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
}

void PhoneRemote::HandleWebSocket(Socket clientHandle) {
    const SOCKET client = static_cast<SOCKET>(clientHandle);
    DWORD noTimeout = 0;  // an idle phone stays connected
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));
    BOOL keepAlive = TRUE;
    setsockopt(client, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&keepAlive), sizeof(keepAlive));
    if (notifyWindow_) {
        PostMessageW(notifyWindow_, notifyMessage_, 0, 0);  // e.g. close the QR code
    }

    std::string message;
    while (!stopping_) {
        unsigned char header[2];
        if (!RecvExact(client, header, 2)) {
            return;
        }
        const bool fin = (header[0] & 0x80) != 0;
        const int opcode = header[0] & 0x0F;
        const bool masked = (header[1] & 0x80) != 0;
        uint64_t length = header[1] & 0x7F;
        if (length == 126) {
            unsigned char ext[2];
            if (!RecvExact(client, ext, 2)) return;
            length = (uint64_t(ext[0]) << 8) | ext[1];
        } else if (length == 127) {
            unsigned char ext[8];
            if (!RecvExact(client, ext, 8)) return;
            length = 0;
            for (const unsigned char b : ext) length = (length << 8) | b;
        }
        if (!masked || length > kMaxMessageBytes) {
            return;  // browsers always mask; refuse anything odd or huge
        }
        unsigned char mask[4];
        if (!RecvExact(client, mask, 4)) return;
        std::string payload(static_cast<size_t>(length), '\0');
        if (length && !RecvExact(client, reinterpret_cast<unsigned char*>(payload.data()), payload.size())) return;
        for (size_t i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<char>(payload[i] ^ mask[i % 4]);
        }

        switch (opcode) {
        case 0x0:  // continuation
        case 0x1:  // text
            message += payload;
            if (message.size() > kMaxMessageBytes) return;
            if (fin) {
                HandleMessage(message);
                message.clear();
            }
            break;
        case 0x8: {  // close
            const unsigned char close[2] = {0x88, 0x00};
            SendAll(client, reinterpret_cast<const char*>(close), 2);
            return;
        }
        case 0x9: {  // ping -> pong
            if (payload.size() < 126) {
                std::string pong;
                pong.push_back(static_cast<char>(0x8A));
                pong.push_back(static_cast<char>(payload.size()));
                pong += payload;
                SendAll(client, pong);
            }
            break;
        }
        default:
            break;  // binary / pong: ignored
        }
    }
}

void PhoneRemote::HandleMessage(const std::string& message) {
    if (message.size() < 1) {
        return;
    }
    std::lock_guard<std::mutex> lock(inputMutex_);  // several phones: one at a time
    const char type = message[0];
    const std::string args = message.size() > 2 ? message.substr(2) : std::string();

    auto sendMouse = [](DWORD flags, LONG dx = 0, LONG dy = 0, DWORD data = 0) {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = flags;
        input.mi.dx = dx;
        input.mi.dy = dy;
        input.mi.mouseData = data;
        SendInput(1, &input, sizeof(INPUT));
    };
    auto buttonFlags = [](char b, bool down) -> DWORD {
        switch (b) {
        case 'r': return down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
        case 'm': return down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
        default:  return down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
        }
    };

    switch (type) {
    case 'm': {  // "m dx dy": relative move (fractions carried over)
        float dx = 0.0f, dy = 0.0f;
        if (sscanf_s(args.c_str(), "%f %f", &dx, &dy) != 2) return;
        carryX_ += (std::max)(-2000.0f, (std::min)(2000.0f, dx));
        carryY_ += (std::max)(-2000.0f, (std::min)(2000.0f, dy));
        const LONG ix = static_cast<LONG>(carryX_);
        const LONG iy = static_cast<LONG>(carryY_);
        carryX_ -= static_cast<float>(ix);
        carryY_ -= static_cast<float>(iy);
        if (ix || iy) sendMouse(MOUSEEVENTF_MOVE, ix, iy);
        break;
    }
    case 's': {  // "s units": wheel, 120 = one notch
        const int units = (std::max)(-2400, (std::min)(2400, std::atoi(args.c_str())));
        if (units) sendMouse(MOUSEEVENTF_WHEEL, 0, 0, static_cast<DWORD>(units));
        break;
    }
    case 'c':  // "c l|r|m": click
        if (!args.empty()) {
            sendMouse(buttonFlags(args[0], true));
            sendMouse(buttonFlags(args[0], false));
        }
        break;
    case 'd':  // press and hold (drag)
    case 'u':  // release
        if (!args.empty()) sendMouse(buttonFlags(args[0], type == 'd'));
        break;
    case 'k': {  // "k enter|backspace|tab|escape|left|right|up|down"
        static const struct { const char* name; WORD vk; } kKeys[] = {
            {"enter", VK_RETURN}, {"backspace", VK_BACK}, {"tab", VK_TAB}, {"escape", VK_ESCAPE},
            {"left", VK_LEFT}, {"right", VK_RIGHT}, {"up", VK_UP}, {"down", VK_DOWN},
        };
        KeyboardInput keyboard;
        for (const auto& k : kKeys) {
            if (args == k.name) keyboard.TapKey(k.vk);
        }
        break;
    }
    case 't': {  // "t <utf-8 text>": type it into the focused window
        const int n = MultiByteToWideChar(CP_UTF8, 0, args.data(), static_cast<int>(args.size()), nullptr, 0);
        std::wstring text(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, args.data(), static_cast<int>(args.size()), text.data(), n);
        if (text.size() > kMaxTextChars) text.resize(kMaxTextChars);
        KeyboardInput keyboard;
        for (const wchar_t c : text) {
            if (c == L'\r') continue;
            if (c == L'\n') {
                keyboard.Enter();
            } else {
                keyboard.TypeUnicode(c);
            }
        }
        break;
    }
    default:
        break;
    }
}
