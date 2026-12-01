// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include "host/AdbRelay.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "install/Package.h"
#include <algorithm>
#include <atomic>
#include <list>
#include <memory>
#include <mutex>
#include <thread>

#pragma comment(lib, "ws2_32.lib")

namespace WN::Adb {
namespace {

// How long a connection waits for adbd: Android started for it (a cold boot), or already running.
constexpr unsigned kBootLimitMs = 180000, kRunningLimitMs = 10000;
constexpr std::size_t kMaxSessions = 32;

// Copies `from` to `to` until either side ends, then ends the sending direction.
void Pump(SOCKET from, SOCKET to) {
    char buffer[64 * 1024];
    for (;;) {
        const int n = recv(from, buffer, sizeof buffer, 0);
        if (n <= 0) break;
        for (int done = 0; done < n;) {
            const int sent = send(to, buffer + done, n - done, 0);
            if (sent <= 0) {
                shutdown(from, SD_BOTH);
                return;
            }
            done += sent;
        }
    }
    shutdown(to, SD_SEND);
}

// One adb client: adbd in Android, then both directions. A stop request shuts both sockets down,
// which ends the blocking calls.
void Session(SOCKET client, std::stop_token stop) {
    const bool running = Guest::FindWsaVm().has_value();
    const auto vm = static_cast<SOCKET>(Guest::ConnectWhenReady(kAdbdPort, stop, running ? kRunningLimitMs : kBootLimitMs, [] {
        (void)Install::StartAndroid();  // "adb connect" starts Android as an app would
    }));
    if (vm == INVALID_SOCKET) {
        closesocket(client);
        return;
    }
    {
        const std::stop_callback end(stop, [client, vm] {
            shutdown(client, SD_BOTH);
            shutdown(vm, SD_BOTH);
        });
        std::jthread back([client, vm] { Pump(vm, client); });
        Pump(client, vm);
    }
    closesocket(vm);
    closesocket(client);
}

}  // namespace

void RunRelay(std::stop_token stop) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(kPort);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // Not exclusive: WsaClient's binding of the same port on every address keeps working.
    if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 ||
        listen(listener, SOMAXCONN) != 0) {
        const int error = WSAGetLastError();
        if (error == WSAEACCES || error == WSAEADDRINUSE) Bt::Log("adb: WSA's WsaClient holds port {} and serves adb itself", kPort);
        else Bt::Log("adb: cannot listen on 127.0.0.1:{} (error {})", kPort, error);
        if (listener != INVALID_SOCKET) closesocket(listener);
        WSACleanup();
        return;
    }
    Bt::Log("adb: 127.0.0.1:{} relays to Android", kPort);
    std::atomic<bool> closed{false};
    auto closeListener = [&closed, listener] {
        if (!closed.exchange(true)) closesocket(listener);
    };
    {
        struct Running {
            std::jthread thread;
            std::shared_ptr<std::atomic<bool>> done;
        };
        std::list<Running> sessions;
        const std::stop_callback close(stop, closeListener);  // ends accept
        for (;;) {
            const SOCKET client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                if (stop.stop_requested() || WSAGetLastError() != WSAECONNRESET) break;
                continue;
            }
            // Turned off in WSA Settings, which tells Android at once but not this host: nothing
            // to relay to, and the port goes back to WsaClient for WSA's own switch.
            if (!Install::DeveloperMode()) {
                closesocket(client);
                Bt::Log("adb: developer mode was turned off in WSA Settings");
                break;
            }
            std::erase_if(sessions, [](const Running& s) { return s.done->load(); });  // joins the finished ones
            if (sessions.size() >= kMaxSessions) {  // adb needs one per device: a flood is turned away
                closesocket(client);
                continue;
            }
            auto done = std::make_shared<std::atomic<bool>>(false);
            sessions.push_back({std::jthread([client, done](std::stop_token s) {
                                    Session(client, s);
                                    *done = true;
                                }),
                                done});
        }
        // Leaving the scope stops and joins the sessions.
    }
    closeListener();
    Bt::Log("adb: relay stopped");
    WSACleanup();
}

}  // namespace WN::Adb
