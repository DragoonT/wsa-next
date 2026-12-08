// WSA-Next © 2026 Marek Wesołowski - wesmar
// The proxy Windows uses, for Android (D#112; setting "AndroidProxy", off by default). Android's own
// connections went around a proxy set in Windows, so apps could not reach what only the proxy reaches
// (behind a firewall that blocks Google, or a company's proxy). While the setting is on and WSA runs,
// this bridge tells wsa-proxy in Android (android/device/wsa/wsa_x86_64/proxy) whether Windows uses
// a proxy, again whenever Windows' proxy settings change; Android then has 127.0.0.1:41080 as its
// global proxy, and every connection an app makes there arrives here over vsock and is taken to the
// proxy Windows uses. The proxy is reached as Windows reaches it, whatever WSA's network mode, also
// when it listens only on Windows' own 127.0.0.1 (Clash, v2rayN...). Its own rules decide what goes
// direct. HTTP proxies only, as Android's global proxy is one.
#pragma once
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>

namespace WN::Proxy {

struct Target {
    std::string host;
    std::uint16_t port = 0;
    bool operator==(const Target&) const = default;
};

// The HTTP proxy Windows uses for this user now: the one set by hand, else the one its proxy script
// or automatic detection picks for https://www.google.com/ (resolving it can take a few seconds).
// None when Windows connects directly or only through a SOCKS proxy.
[[nodiscard]] std::optional<Target> WindowsProxy();

// "host:port", or empty.
[[nodiscard]] std::wstring Describe(const std::optional<Target>& target);

// Serves wsa-proxy until `stop` (connects whenever WSA runs).
void RunBridge(std::stop_token stop);

}  // namespace WN::Proxy
