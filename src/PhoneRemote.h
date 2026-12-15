#pragma once

// Phone remote: a tiny HTTP + WebSocket server on the home network. A phone
// opens the page (via the QR code), types or dictates text that is typed into
// the PC's active text box, and uses a touchpad to move the mouse.
//
// Security: every request must carry the random pairing key (?k=...), and only
// private network addresses (and localhost) are accepted.

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class PhoneRemote {
public:
    PhoneRemote() = default;
    ~PhoneRemote();
    PhoneRemote(const PhoneRemote&) = delete;
    PhoneRemote& operator=(const PhoneRemote&) = delete;

    // Starts listening on `port` (on a background thread, after making sure the
    // firewall lets the home network in). notifyMessage is posted to
    // notifyWindow whenever a phone connects.
    bool Start(unsigned short port, const std::string& key, HWND notifyWindow, UINT notifyMessage);
    void Stop();
    bool IsRunning() const { return running_; }

    // http://<this PC's LAN address>:<port>/?k=<key>
    std::wstring Url() const;

    static std::string NewKey();
    static std::wstring LocalIPv4();
    static void RemoveFirewallRule();

private:
    // SOCKET without dragging winsock2.h into every file that includes this
    // header (it must come before Windows.h, which most files include first).
    using Socket = std::uintptr_t;
    static constexpr Socket kNoSocket = ~static_cast<Socket>(0);

    void ServerThread();
    void HandleClient(Socket client);
    void HandleWebSocket(Socket client);
    void HandleMessage(const std::string& message);

    std::string key_;
    std::string page_;
    unsigned short port_ = 0;
    HWND notifyWindow_ = nullptr;
    UINT notifyMessage_ = 0;

    std::atomic_bool running_{false};
    std::atomic_bool stopping_{false};
    std::atomic<Socket> listener_{kNoSocket};
    std::thread serverThread_;
    std::mutex clientsMutex_;
    std::vector<Socket> clientSockets_;
    std::mutex inputMutex_;
    std::vector<std::thread> clientThreads_;

    // Sub-pixel mouse movement carried between messages.
    float carryX_ = 0.0f;
    float carryY_ = 0.0f;
};
