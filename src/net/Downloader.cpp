// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include "net/Downloader.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/Sha256.h"
#include "support/Text.h"
#include <Windows.h>
#include <winhttp.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cwctype>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace WN::Net {
namespace fs = std::filesystem;
namespace {

struct InternetCloser {
    void operator()(HINTERNET h) const noexcept { if (h) WinHttpCloseHandle(h); }
};
using Internet = std::unique_ptr<std::remove_pointer_t<HINTERNET>, InternetCloser>;

bool SameAddress(const SOCKADDR_INET& a, const SOCKADDR_INET& b) {
    if (a.si_family != b.si_family) return false;
    if (a.si_family == AF_INET) return a.Ipv4.sin_addr.s_addr == b.Ipv4.sin_addr.s_addr;
    return a.si_family == AF_INET6 && std::memcmp(&a.Ipv6.sin6_addr, &b.Ipv6.sin6_addr, sizeof(IN6_ADDR)) == 0;
}

// Ends a blocked WinHTTP call at once when waiting on is pointless: the user cancels, or the address
// the connection goes out from leaves this PC (Wi-Fi switched to a mobile network, a cable pulled).
// WinHTTP notices neither until its receive timeout. Another thread ends a blocked synchronous call
// by closing its request handle (WinHttpCloseHandle); the owner then gives the handle up instead of
// closing it again (Disarm). Windows reports the network through notifications: nothing polls.
class Watch {
public:
    // `network`: also watch the network (downloads; a short request needs only Cancel).
    Watch(std::stop_token stop, bool network) : m_stop(stop) {
        if (network) {
            NL_NETWORK_CONNECTIVITY_HINT hint{};
            if (GetNetworkConnectivityHint(&hint) == NO_ERROR) m_level = hint.ConnectivityLevel;
            if (NotifyNetworkConnectivityHintChange(&Watch::OnHint, this, FALSE, &m_hintNotify) != NO_ERROR) m_hintNotify = nullptr;
            if (NotifyUnicastIpAddressChange(AF_UNSPEC, &Watch::OnAddress, this, FALSE, &m_addressNotify) != NO_ERROR) m_addressNotify = nullptr;
        }
        m_onStop.emplace(m_stop, [this] {
            std::lock_guard lock(m_mutex);
            CloseLocked();
        });
    }
    ~Watch() {
        // Both wait for a notification that is running (CancelMibChangeNotify2, ~stop_callback).
        if (m_addressNotify) CancelMibChangeNotify2(m_addressNotify);
        if (m_hintNotify) CancelMibChangeNotify2(m_hintNotify);
        m_onStop.reset();
    }
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;

    // The request of the running attempt, closed at once if Cancel came first.
    void Arm(HINTERNET request) {
        std::lock_guard lock(m_mutex);
        m_request = request;
        m_closed = m_lost = false;
        m_local = {};
        if (m_stop.stop_requested()) CloseLocked();
    }

    // The request is sent: the local address of its connection is known now.
    void Connected() {
        std::lock_guard lock(m_mutex);
        if (!m_request || m_closed) return;
        WINHTTP_CONNECTION_INFO info{};
        info.cbSize = sizeof info;
        DWORD size = sizeof info;
        if (!WinHttpQueryOption(m_request, WINHTTP_OPTION_CONNECTION_INFO, &info, &size)) return;
        if (info.LocalAddress.ss_family == AF_INET) {
            std::memcpy(&m_local.Ipv4, &info.LocalAddress, sizeof m_local.Ipv4);
        } else if (info.LocalAddress.ss_family == AF_INET6) {
            sockaddr_in6 v6{};
            std::memcpy(&v6, &info.LocalAddress, sizeof v6);
            const unsigned char* b = v6.sin6_addr.u.Byte;
            const bool mapped = std::all_of(b, b + 10, [](unsigned char x) { return x == 0; }) && b[10] == 0xff && b[11] == 0xff;
            if (mapped) {  // IPv4 through a dual-stack socket: Windows reports it as IPv4
                m_local.si_family = AF_INET;
                std::memcpy(&m_local.Ipv4.sin_addr, b + 12, 4);
            } else {
                m_local.Ipv6 = v6;
            }
        }
    }

    // The owner closes the request: true = it is closed already (the handle is only given up).
    bool Disarm() {
        std::lock_guard lock(m_mutex);
        const bool closed = m_closed;
        m_request = nullptr;
        m_closed = false;
        return closed;
    }

    // Network changes so far (addresses added or removed, connectivity).
    std::uint64_t Changes() {
        std::lock_guard lock(m_mutex);
        return m_changes;
    }

    // The last request was closed because its address left this PC.
    bool Lost() {
        std::lock_guard lock(m_mutex);
        return m_lost;
    }

    // Windows reports no network at all.
    bool Offline() {
        std::lock_guard lock(m_mutex);
        return m_level == NetworkConnectivityLevelHintNone;
    }

    // Between attempts: up to `pause`, ended early by a network change; while Windows reports no
    // network at all, until there is one. Cancel ends both.
    void Pause(std::chrono::milliseconds pause) {
        std::unique_lock lock(m_mutex);
        const std::uint64_t seen = m_changes;
        m_changed.wait_for(lock, m_stop, pause, [&] { return m_changes != seen; });
        m_changed.wait(lock, m_stop, [&] { return m_level != NetworkConnectivityLevelHintNone; });
    }

private:
    void CloseLocked() {
        if (m_request && !m_closed) {
            m_closed = true;
            WinHttpCloseHandle(m_request);
        }
    }

    static void NETIOAPI_API_ OnHint(void* context, NL_NETWORK_CONNECTIVITY_HINT hint) {
        auto& self = *static_cast<Watch*>(context);
        {
            std::lock_guard lock(self.m_mutex);
            self.m_level = hint.ConnectivityLevel;
            ++self.m_changes;
        }
        self.m_changed.notify_all();
    }

    static void NETIOAPI_API_ OnAddress(void* context, MIB_UNICASTIPADDRESS_ROW* row, MIB_NOTIFICATION_TYPE type) {
        if (!row || (type != MibAddInstance && type != MibDeleteInstance)) return;
        auto& self = *static_cast<Watch*>(context);
        {
            std::lock_guard lock(self.m_mutex);
            ++self.m_changes;
            if (type == MibDeleteInstance && self.m_request && !self.m_closed && SameAddress(self.m_local, row->Address)) {
                self.m_lost = true;
                self.CloseLocked();
            }
        }
        self.m_changed.notify_all();
    }

    std::stop_token m_stop;
    std::mutex m_mutex;
    std::condition_variable_any m_changed;
    HINTERNET m_request = nullptr;  // the running attempt's request, not owned
    bool m_closed = false;          // m_request was closed here
    bool m_lost = false;            // ... because its address left
    SOCKADDR_INET m_local{};        // the address its connection goes out from, once known
    std::uint64_t m_changes = 0;
    NL_NETWORK_CONNECTIVITY_LEVEL_HINT m_level = NetworkConnectivityLevelHintUnknown;
    HANDLE m_hintNotify = nullptr, m_addressNotify = nullptr;
    std::optional<std::stop_callback<std::function<void()>>> m_onStop;  // last: gone first
};

// A request watched by a Watch: closed here unless the Watch has closed it already.
struct RequestCloser {
    Watch* watch = nullptr;
    void operator()(HINTERNET h) const noexcept {
        if (h && !(watch && watch->Disarm())) WinHttpCloseHandle(h);
    }
};
using Request = std::unique_ptr<std::remove_pointer_t<HINTERNET>, RequestCloser>;

struct Http {
    Internet session, connection;
    Request request;  // closed first
    DWORD status = 0;
};

bool IsLoopback(std::wstring host) {
    std::ranges::transform(host, host.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return host == L"localhost" || host == L"127.0.0.1" || host == L"[::1]" || host == L"::1";
}

// Sends one request, watched by `watch`. `from` > 0 asks for the bytes from that offset on (Range).
// `http2` false: HTTP/1.1 only.
Result<Http> Open(const std::wstring& url, const wchar_t* verb, std::uint64_t from, DWORD connectMs, DWORD ioMs, bool http2, Watch& watch) {
    wchar_t host[256]{}, path[2048]{}, extra[2048]{};
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;     uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;      uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra;   uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return Fail(ErrorText(Text::Get(IDS_CTX_INVALID_URL), GetLastError()));
    const bool secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
    if (!secure && !(uc.nScheme == INTERNET_SCHEME_HTTP && IsLoopback(host))) return Fail(Text::Get(IDS_HTTPS_ONLY));
    const std::wstring target = std::wstring(path) + extra;

    Http http;
    const std::wstring agent = std::format(L"WSA-Next/{}", Config::kAppVersion);
    http.session.reset(WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                   WINHTTP_NO_PROXY_BYPASS, 0));
    if (!http.session) return Fail(ErrorText(L"WinHttpOpen", GetLastError()));
    WinHttpSetTimeouts(http.session.get(), static_cast<int>(connectMs), static_cast<int>(connectMs), static_cast<int>(ioMs),
                       static_cast<int>(ioMs));
    // IPv6 fast fallback (Happy Eyeballs): on a network whose IPv6 leads nowhere the connection goes
    // over IPv4 at once instead of after the connect time-out (#66). Windows 10 refuses the option.
    BOOL fastFallback = TRUE;
    WinHttpSetOption(http.session.get(), WINHTTP_OPTION_IPV6_FAST_FALLBACK, &fastFallback, sizeof fastFallback);
    if (http2) {
        DWORD protocols = WINHTTP_PROTOCOL_FLAG_HTTP2;  // GitHub's CDN speaks HTTP/2
        WinHttpSetOption(http.session.get(), WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &protocols, sizeof protocols);
    }

    http.connection.reset(WinHttpConnect(http.session.get(), host, uc.nPort, 0));
    if (!http.connection) return Fail(ErrorText(Text::Get(IDS_CTX_CONNECT), GetLastError()));
    http.request = Request(WinHttpOpenRequest(http.connection.get(), verb, target.c_str(), nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0),
                           RequestCloser{&watch});
    if (!http.request) return Fail(ErrorText(L"WinHttpOpenRequest", GetLastError()));
    watch.Arm(http.request.get());
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(http.request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof redirectPolicy);

    const std::wstring range = from ? std::format(L"Range: bytes={}-\r\n", from) : std::wstring();
    if (!WinHttpSendRequest(http.request.get(), range.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : range.c_str(),
                            range.empty() ? 0 : static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        return Fail(ErrorText(Text::Get(IDS_CTX_REQUEST), GetLastError()));
    watch.Connected();  // sent: the connection and its local address exist while the answer is awaited
    if (!WinHttpReceiveResponse(http.request.get(), nullptr)) return Fail(ErrorText(Text::Get(IDS_CTX_REQUEST), GetLastError()));
    DWORD size = sizeof http.status;
    if (!WinHttpQueryHeaders(http.request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &http.status, &size, WINHTTP_NO_HEADER_INDEX))
        return Fail(ErrorText(Text::Get(IDS_CTX_STATUS), GetLastError()));
    return http;
}

// Reads the response body in chunks; `sink` returns false to stop with an error already set.
Result<> ReadBody(HINTERNET request, std::stop_token stop, const std::function<Result<>(const char*, DWORD)>& sink) {
    std::vector<char> buffer(1u << 20);
    for (;;) {
        if (stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) return Fail(ErrorText(Text::Get(IDS_CTX_DOWNLOADING), GetLastError()));
        if (!available) return {};
        DWORD read = 0;
        if (!WinHttpReadData(request, buffer.data(), std::min<DWORD>(available, static_cast<DWORD>(buffer.size())), &read))
            return Fail(ErrorText(Text::Get(IDS_CTX_DOWNLOADING), GetLastError()));
        if (!read) return {};
        if (auto r = sink(buffer.data(), read); !r) return r;
    }
}

// Hashes the bytes already in `file` (a resumed download continues the same digest).
Result<> HashExisting(const fs::path& file, std::uint64_t bytes, Sha256& hash, std::stop_token stop) {
    FileHandle in(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!in) return Fail(ErrorText(Text::Format(IDS_CTX_OPEN, file.wstring()), GetLastError()));
    std::vector<char> buffer(1u << 20);
    while (bytes) {
        if (stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
        DWORD read = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::uint64_t>(bytes, buffer.size()));
        if (!ReadFile(in.get(), buffer.data(), want, &read, nullptr) || read != want)
            return Fail(ErrorText(Text::Format(IDS_CTX_READ, file.wstring()), GetLastError()));
        hash.Update(buffer.data(), read);
        bytes -= read;
    }
    return {};
}

// One attempt: continues `part` from its current size.
Result<> Attempt(const std::wstring& url, const fs::path& part, std::uint64_t expectedSize, std::unique_ptr<Sha256>& hash, std::uint64_t& done,
                 const ProgressFn& progress, std::stop_token stop, bool http2, Watch& watch) {
    auto http = Open(url, L"GET", done, 15000, 60000, http2, watch);
    if (!http) return Fail(http.error());
    if (done && http->status == 200) {  // server ignored the range: start over
        done = 0;
        hash = std::make_unique<Sha256>();
    } else if (done && http->status == 416) {  // nothing left to send
        return {};
    } else if (http->status != (done ? 206u : 200u)) {
        return Fail(Text::Format(IDS_HTTP_STATUS, http->status));
    }

    FileHandle file(CreateFileW(part.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return Fail(ErrorText(Text::Format(IDS_CTX_CREATE, part.wstring()), GetLastError()));
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(done);
    if (!SetFilePointerEx(file.get(), position, nullptr, FILE_BEGIN) || !SetEndOfFile(file.get()))
        return Fail(ErrorText(Text::Format(IDS_CTX_WRITE, part.wstring()), GetLastError()));

    progress(done, expectedSize);
    return ReadBody(http->request.get(), stop, [&](const char* data, DWORD n) -> Result<> {
        if (done + n > expectedSize) return Fail(Text::Get(IDS_DOWNLOAD_TOO_LARGE));
        DWORD written = 0;
        if (!WriteFile(file.get(), data, n, &written, nullptr) || written != n)
            return Fail(ErrorText(Text::Format(IDS_CTX_WRITE, part.wstring()), GetLastError()));
        hash->Update(data, n);
        done += n;
        progress(done, expectedSize);
        return {};
    });
}

// One request for FetchText. `network` false: the server answered (a status, a body too large),
// so trying again changes nothing.
Result<std::string> FetchOnce(const std::wstring& url, std::size_t limit, std::stop_token stop, DWORD connectMs, DWORD ioMs, bool http2,
                              Watch& watch, bool& network) {
    network = true;
    auto http = Open(url, L"GET", 0, connectMs, ioMs, http2, watch);
    if (stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
    if (!http) return Fail(http.error());
    if (http->status != 200) {
        network = false;
        return Fail(Text::Format(IDS_HTTP_STATUS_URL, http->status, url));
    }
    std::string body;
    auto r = ReadBody(http->request.get(), stop, [&](const char* data, DWORD n) -> Result<> {
        if (body.size() + n > limit) {
            network = false;
            return Fail(Text::Get(IDS_DOWNLOAD_TOO_LARGE));
        }
        body.append(data, n);
        return {};
    });
    if (!r) return Fail(r.error());
    return body;
}

}  // namespace

Result<std::string> FetchText(const std::wstring& url, std::size_t limit, std::stop_token stop, DWORD connectMs, DWORD ioMs) {
    Watch watch(stop, false);
    // After a network error once more over HTTP/1.1: filtering proxies and security software on some
    // networks break HTTP/2, and the request only times out (WinHTTP 12002, #66).
    bool network = false;
    auto body = FetchOnce(url, limit, stop, connectMs, ioMs, true, watch, network);
    if (!body && network && !stop.stop_requested()) body = FetchOnce(url, limit, stop, connectMs, ioMs, false, watch, network);
    return body;
}

Result<> Download(const std::wstring& url, const fs::path& part, std::uint64_t expectedSize, const std::wstring& expectedSha256,
                  int attempts, const ProgressFn& progress, const LogFn& log, std::stop_token stop) {
    std::error_code ec;
    fs::create_directories(part.parent_path(), ec);
    auto hash = std::make_unique<Sha256>();
    if (!hash->ok()) return Fail(Text::Get(IDS_SHA_UNAVAILABLE));

    std::uint64_t done = fs::exists(part, ec) ? fs::file_size(part, ec) : 0;
    if (ec || done > expectedSize) done = 0;
    if (done) {
        log(Text::Format(IDS_LOG_RESUME, FormatBytes(done), FormatBytes(expectedSize)));
        if (auto r = HashExisting(part, done, *hash, stop); !r) return r;
    }

    // An attempt during which the network changed is not counted: it goes on where it stopped, at
    // once when its own address went away, and once there is a network again when there was none.
    Watch watch(stop, true);
    Result<> last;
    bool http2 = true;
    for (int attempt = 1;;) {
        if (done == expectedSize) { last = {}; break; }
        const std::uint64_t changes = watch.Changes();
        last = Attempt(url, part, expectedSize, hash, done, progress, stop, http2, watch);
        if (stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
        if (last && done == expectedSize) break;
        if (last) last = Fail(Text::Get(IDS_INCOMPLETE));
        if (watch.Changes() != changes) {
            log(Text::Get(IDS_LOG_NETWORK_CHANGED));
            if (watch.Lost() && !watch.Offline()) continue;
        } else {
            if (attempt >= attempts) break;
            log(Text::Format(IDS_LOG_RETRY, attempt, attempts, last.error()));
            ++attempt;
            http2 = !http2;  // the next attempt over the other protocol: some networks break HTTP/2 (#66)
        }
        if (watch.Offline()) log(Text::Get(IDS_LOG_NETWORK_WAIT));
        watch.Pause(std::chrono::seconds(2) * attempt);
        if (stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
    }
    if (!last) return last;

    const std::wstring actual = hash->Finish();
    if (actual != expectedSha256) {
        fs::remove(part, ec);  // a damaged file must not be resumed
        return Fail(Text::Format(IDS_SHA_MISMATCH, expectedSha256, actual));
    }
    return {};
}

Result<std::wstring> HashFile(const fs::path& file, const ProgressFn& progress, std::stop_token stop) {
    std::error_code ec;
    const std::uint64_t size = fs::file_size(file, ec);
    if (ec) return Fail(ErrorText(Text::Format(IDS_CTX_OPEN, file.wstring()), static_cast<unsigned long>(ec.value())));
    Sha256 hash;
    if (!hash.ok()) return Fail(Text::Get(IDS_SHA_UNAVAILABLE));
    FileHandle in(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!in) return Fail(ErrorText(Text::Format(IDS_CTX_OPEN, file.wstring()), GetLastError()));
    std::vector<char> buffer(1u << 20);
    std::uint64_t done = 0;
    for (;;) {
        if (stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
        DWORD read = 0;
        if (!ReadFile(in.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
            return Fail(ErrorText(Text::Format(IDS_CTX_READ, file.wstring()), GetLastError()));
        if (!read) break;
        hash.Update(buffer.data(), read);
        done += read;
        progress(done, size);
    }
    return hash.Finish();
}

}  // namespace WN::Net
