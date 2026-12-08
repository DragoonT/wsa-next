// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <iphlpapi.h>
#include <winhttp.h>
#include "proxy/ProxyBridge.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "proxy/Protocol.h"
#include "support/Common.h"
#include "support/Handle.h"
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>
#include <vector>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ws2_32.lib")

namespace WN::Proxy {
namespace {

constexpr std::size_t kBufferSize = 64 * 1024;
constexpr wchar_t kInternetSettings[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
constexpr wchar_t kProbeUrl[] = L"https://www.google.com/";

struct InternetCloser {
    void operator()(HINTERNET h) const noexcept { if (h) WinHttpCloseHandle(h); }
};
using Internet = std::unique_ptr<std::remove_pointer_t<HINTERNET>, InternetCloser>;

struct GlobalFreer {
    void operator()(wchar_t* p) const noexcept { if (p) GlobalFree(p); }
};
using GlobalText = std::unique_ptr<wchar_t, GlobalFreer>;

// "host:port", "[v6]:port" or "http://host:port/" (WinINet's lists); the port is 80 when missing.
std::optional<Target> ParseServer(std::wstring_view text) {
    if (const auto scheme = text.find(L"://"); scheme != std::wstring_view::npos) {
        if (text.substr(0, scheme) != L"http") return std::nullopt;  // socks:// and the like
        text.remove_prefix(scheme + 3);
    }
    if (const auto slash = text.find(L'/'); slash != std::wstring_view::npos) text = text.substr(0, slash);
    std::wstring_view host = text, port;
    if (text.starts_with(L'[')) {
        const auto close = text.find(L']');
        if (close == std::wstring_view::npos) return std::nullopt;
        host = text.substr(1, close - 1);
        if (close + 1 < text.size() && text[close + 1] == L':') port = text.substr(close + 2);
    } else if (const auto colon = text.rfind(L':'); colon != std::wstring_view::npos) {
        host = text.substr(0, colon);
        port = text.substr(colon + 1);
    }
    unsigned value = port.empty() ? 80 : 0;
    for (const wchar_t c : port) {
        if (c < L'0' || c > L'9' || (value = value * 10 + (c - L'0')) > 65535) return std::nullopt;
    }
    if (host.empty() || value == 0) return std::nullopt;
    return Target{ToUtf8(host), static_cast<std::uint16_t>(value)};
}

// WinINet's proxy list: "server" for every scheme, or "http=a;https=b;socks=c". Android's global
// proxy takes one HTTP proxy for everything (plain requests and CONNECT), so the one for every
// scheme comes first, then the one for https, then the one for http. SOCKS is not an HTTP proxy.
std::optional<Target> PickFromList(std::wstring_view list) {
    std::optional<Target> all, https, http;
    while (!list.empty()) {
        const auto end = list.find_first_of(L"; \t");
        const std::wstring_view entry = list.substr(0, end);
        list = end == std::wstring_view::npos ? std::wstring_view{} : list.substr(end + 1);
        if (entry.empty()) continue;
        const auto equals = entry.find(L'=');
        if (equals == std::wstring_view::npos) {
            if (!all) all = ParseServer(entry);
            continue;
        }
        const std::wstring_view scheme = entry.substr(0, equals);
        if (scheme == L"https" && !https) https = ParseServer(entry.substr(equals + 1));
        if (scheme == L"http" && !http) http = ParseServer(entry.substr(equals + 1));
    }
    return all ? all : https ? https : http;
}

// What the proxy script or automatic detection picks for kProbeUrl: a proxy, "none" (DIRECT; an
// empty Target), or nothing when it could not be worked out (then the proxy set by hand counts).
std::optional<Target> FromScript(const WINHTTP_CURRENT_USER_IE_PROXY_CONFIG& config) {
    const Internet session(WinHttpOpen(L"WSA-Next", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return std::nullopt;
    WINHTTP_AUTOPROXY_OPTIONS options{};
    if (config.lpszAutoConfigUrl) {
        options.dwFlags |= WINHTTP_AUTOPROXY_CONFIG_URL;
        options.lpszAutoConfigUrl = config.lpszAutoConfigUrl;
    }
    if (config.fAutoDetect) {
        options.dwFlags |= WINHTTP_AUTOPROXY_AUTO_DETECT;
        options.dwAutoDetectFlags = WINHTTP_AUTO_DETECT_TYPE_DHCP | WINHTTP_AUTO_DETECT_TYPE_DNS_A;
    }
    options.fAutoLogonIfChallenged = TRUE;
    WINHTTP_PROXY_INFO info{};
    if (!WinHttpGetProxyForUrl(session.get(), kProbeUrl, &options, &info)) return std::nullopt;
    const GlobalText proxy(info.lpszProxy), bypass(info.lpszProxyBypass);
    if (info.dwAccessType != WINHTTP_ACCESS_TYPE_NAMED_PROXY || !proxy) return Target{};
    // A script's answer is a list to try in turn ("a:80;b:80"): its first HTTP proxy.
    auto picked = PickFromList(proxy.get());
    return picked ? picked : Target{};
}

// The control session: tells wsa-proxy whether Windows uses a proxy and takes every connection
// it hands over to that proxy.
class Session {
public:
    Session(SOCKET control, const GUID& vm) : m_control(control), m_vm(vm) {}

    void Run() {
        std::jthread watch([this](std::stop_token stop) { Watch(stop); });
        ReadFrames();
        // Android or the bridge went: connections still being made are given up, and what is
        // still joined ends now.
        SetEvent(m_ending.get());
        watch.request_stop();
        watch.join();
        std::unique_lock lock(m_mutex);
        for (const SOCKET s : m_open) {
            shutdown(s, SD_BOTH);
            CancelIoEx(reinterpret_cast<HANDLE>(s), nullptr);
        }
        m_idle.wait(lock, [this] { return m_threads == 0; });
    }

private:
    // Follows Windows' proxy settings and the network (a proxy script can pick another proxy on
    // another network) and sends wsa-proxy a Config whenever "a proxy or none" changes.
    void Watch(std::stop_token stop) {
        const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        const KernelHandle settingsEvent(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        const KernelHandle networkEvent(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!stopEvent || !settingsEvent || !networkEvent) return;
        const std::stop_callback onStop(stop, [event = stopEvent.get()] { SetEvent(event); });
        RegKey settings;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kInternetSettings, 0, KEY_NOTIFY, settings.put()) != ERROR_SUCCESS) settings.reset();
        OVERLAPPED network{};
        network.hEvent = networkEvent.get();
        HANDLE networkHandle = nullptr;
        bool settingsArmed = false, networkArmed = false;
        bool sent = false, enabled = false;
        while (!stop.stop_requested()) {
            // Armed (again, once fired) before reading, so that a change while reading is not missed.
            if (settings && !settingsArmed) {
                settingsArmed = RegNotifyChangeKeyValue(settings.get(), TRUE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_NAME,
                                                        settingsEvent.get(), TRUE) == ERROR_SUCCESS;
            }
            if (!networkArmed) networkArmed = NotifyAddrChange(&networkHandle, &network) == ERROR_IO_PENDING;
            const std::optional<Target> target = WindowsProxy();
            {
                const std::lock_guard lock(m_mutex);
                if (target != m_target) {
                    if (target) {
                        Bt::Log("proxy: Windows uses {}:{}", target->host, target->port);
                    } else {
                        Bt::Log("proxy: Windows uses no HTTP proxy");
                    }
                }
                m_target = target;
            }
            if (!sent || enabled != target.has_value()) {
                enabled = target.has_value();
                const Header header{kMagic, kConfig, kVersion, sizeof(Config)};
                const Config config{static_cast<std::uint8_t>(enabled ? 1 : 0), {}};
                char frame[sizeof header + sizeof config];
                std::memcpy(frame, &header, sizeof header);
                std::memcpy(frame + sizeof header, &config, sizeof config);
                if (!SendAll(m_control, frame, sizeof frame)) break;  // ReadFrames sees the end too
                sent = true;
            }
            const HANDLE events[] = {stopEvent.get(), settingsEvent.get(), networkEvent.get()};
            const DWORD woke = WaitForMultipleObjects(networkArmed ? 3 : 2, events, FALSE, INFINITE);
            if (woke == WAIT_OBJECT_0 + 1) settingsArmed = false;  // fired: armed again above
            if (woke == WAIT_OBJECT_0 + 2) networkArmed = false;
        }
        if (networkArmed) CancelIPChangeNotify(&network);
    }

    void ReadFrames() {
        for (;;) {
            Header header{};
            if (!RecvAll(m_control, &header, sizeof header)) return;
            if (header.magic != kMagic || header.version != kVersion || header.length > kMaxPayload) {
                Bt::Log("proxy: wsa-proxy speaks another protocol (version {})", header.version);
                return;
            }
            std::uint8_t payload[kMaxPayload];
            if (header.length && !RecvAll(m_control, payload, header.length)) return;
            if (header.type == kOpen && header.length == sizeof(std::uint32_t)) {
                std::uint32_t id;
                std::memcpy(&id, payload, sizeof id);
                Open(id);
            }
        }
    }

    // One app connection: the proxy Windows uses on one side, wsa-proxy's data port on the other.
    void Open(std::uint32_t id) {
        {
            const std::lock_guard lock(m_mutex);
            ++m_threads;
        }
        std::thread([this, id] {
            const std::optional<Target> target = [this] {
                const std::lock_guard lock(m_mutex);
                return m_target;
            }();
            const SOCKET proxy = target ? ConnectTcp(*target) : INVALID_SOCKET;
            const int connectError = WSAGetLastError();
            const bool ending = WaitForSingleObject(m_ending.get(), 0) != WAIT_TIMEOUT;
            if (proxy == INVALID_SOCKET && target && !ending) Bt::Log("proxy: cannot reach {}:{} ({})", target->host, target->port, connectError);
            const SOCKET data = ending ? INVALID_SOCKET : static_cast<SOCKET>(Guest::ConnectOnce(m_vm, kDataPort));
            if (data != INVALID_SOCKET) {
                // Without a proxy the hello alone tells wsa-proxy to close the app's connection.
                const DataHello hello{kDataMagic, id};
                if (proxy != INVALID_SOCKET && SendAll(data, &hello, sizeof hello)) {
                    Join(proxy, data);
                } else {
                    (void)SendAll(data, &hello, sizeof hello);
                }
            }
            if (proxy != INVALID_SOCKET) closesocket(proxy);
            if (data != INVALID_SOCKET) closesocket(data);
            const std::lock_guard lock(m_mutex);
            if (--m_threads == 0) m_idle.notify_all();
        }).detach();
    }

    // Copies both ways until both ends are done; the end of one direction is passed on as a
    // half close. A failed direction ends the other one at once.
    void Join(SOCKET proxy, SOCKET data) {
        {
            const std::lock_guard lock(m_mutex);
            m_open.insert(proxy);
            m_open.insert(data);
        }
        std::thread down([this, proxy, data] { Copy(proxy, data); });
        Copy(data, proxy);
        down.join();
        const std::lock_guard lock(m_mutex);
        m_open.erase(proxy);
        m_open.erase(data);
    }

    void Copy(SOCKET from, SOCKET to) {
        const auto buffer = std::make_unique<char[]>(kBufferSize);
        for (;;) {
            const int n = recv(from, buffer.get(), static_cast<int>(kBufferSize), 0);
            if (n == 0) {
                shutdown(to, SD_SEND);
                return;
            }
            if (n < 0 || !SendAll(to, buffer.get(), static_cast<std::size_t>(n))) {
                for (const SOCKET s : {from, to}) {
                    shutdown(s, SD_BOTH);
                    CancelIoEx(reinterpret_cast<HANDLE>(s), nullptr);
                }
                return;
            }
        }
    }

    // The proxy Windows uses, or INVALID_SOCKET (WSAGetLastError says why). A proxy that does not
    // answer can keep a connect waiting for some 20 seconds: the attempt waits for "connected"
    // (FD_CONNECT) or for the end of the session, whichever comes first, so a session never waits
    // for it to end. The socket is blocking again when returned, for Copy.
    SOCKET ConnectTcp(const Target& target) const {
        addrinfo hints{};
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        addrinfo* found = nullptr;
        if (getaddrinfo(target.host.c_str(), std::to_string(target.port).c_str(), &hints, &found) != 0) return INVALID_SOCKET;
        const KernelHandle connected(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        SOCKET s = INVALID_SOCKET;
        int error = WSAEADDRNOTAVAIL;
        for (const addrinfo* a = found; a && s == INVALID_SOCKET && error != WSAEINTR; a = a->ai_next) {
            s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
            if (s == INVALID_SOCKET) {
                error = WSAGetLastError();
                continue;
            }
            error = connected && WSAEventSelect(s, connected.get(), FD_CONNECT) == 0 ? 0 : WSAGetLastError();
            if (error == 0 && connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen)) != 0) {
                error = WSAGetLastError();
                if (error == WSAEWOULDBLOCK) {
                    const HANDLE events[] = {connected.get(), m_ending.get()};
                    WSANETWORKEVENTS what{};
                    if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0) {
                        error = WSAEINTR;  // the session ends
                    } else {
                        error = WSAEnumNetworkEvents(s, connected.get(), &what) == 0 ? what.iErrorCode[FD_CONNECT_BIT] : WSAGetLastError();
                    }
                }
            }
            u_long blocking = 0;
            if (error == 0 && (WSAEventSelect(s, nullptr, 0) != 0 || ioctlsocket(s, FIONBIO, &blocking) != 0)) error = WSAGetLastError();
            if (error != 0) {
                closesocket(s);
                s = INVALID_SOCKET;
            }
        }
        freeaddrinfo(found);
        if (s == INVALID_SOCKET) WSASetLastError(error);
        if (s != INVALID_SOCKET) {
            const BOOL on = TRUE;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
        }
        return s;
    }

    static bool RecvAll(SOCKET s, void* data, std::size_t size) {
        auto* p = static_cast<char*>(data);
        while (size) {
            const int n = recv(s, p, static_cast<int>(size), 0);
            if (n <= 0) return false;
            p += n;
            size -= static_cast<std::size_t>(n);
        }
        return true;
    }

    static bool SendAll(SOCKET s, const void* data, std::size_t size) {
        auto* p = static_cast<const char*>(data);
        while (size) {
            const int n = send(s, p, static_cast<int>(size), 0);
            if (n <= 0) return false;
            p += n;
            size -= static_cast<std::size_t>(n);
        }
        return true;
    }

    const SOCKET m_control;
    const GUID m_vm;
    const KernelHandle m_ending{CreateEventW(nullptr, TRUE, FALSE, nullptr)};  // set when the session ends
    std::mutex m_mutex;
    std::condition_variable m_idle;
    std::optional<Target> m_target;
    std::set<SOCKET> m_open;  // joined connections, ended when the session ends
    unsigned m_threads = 0;
};

void RunSession(std::uintptr_t socket, std::stop_token) {
    const auto vm = Guest::FindWsaVm();
    if (!vm) return;
    Session(static_cast<SOCKET>(socket), vm->id).Run();
}

}  // namespace

std::optional<Target> WindowsProxy() {
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG config{};
    if (!WinHttpGetIEProxyConfigForCurrentUser(&config)) return std::nullopt;
    const GlobalText script(config.lpszAutoConfigUrl), proxy(config.lpszProxy), bypass(config.lpszProxyBypass);
    // As Windows does: the proxy script or automatic detection first, the proxy set by hand when
    // they find nothing.
    if (config.fAutoDetect || script) {
        if (auto found = FromScript(config)) return found->host.empty() ? std::nullopt : found;
    }
    return proxy ? PickFromList(proxy.get()) : std::nullopt;
}

std::wstring Describe(const std::optional<Target>& target) {
    if (!target) return {};
    const std::wstring host = FromUtf8(target->host);
    return host.find(L':') != std::wstring::npos ? std::format(L"[{}]:{}", host, target->port)
                                                  : std::format(L"{}:{}", host, target->port);
}

void RunBridge(std::stop_token stop) { Guest::Serve(kControlPort, "Android proxy service", RunSession, stop); }

}  // namespace WN::Proxy
