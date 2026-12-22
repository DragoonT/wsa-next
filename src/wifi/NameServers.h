// WSA-Next © 2026 Marek Wesołowski - wesmar
// The DNS servers Windows uses now, for Android while WSA mirrors Windows' network into it (WSA
// Settings, Local network access). WSA's network device answers Android's DHCP with the network Windows
// had when WSA started, for as long as WSA runs: after Windows moved to another network, Android
// kept asking the old network's DNS server, and apps had no Internet until WSA was started again.
#pragma once
#include "support/Handle.h"
#include <Windows.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace WN::Wifi {

// IPv4 addresses in network byte order, at most kMaxNameServers: those of the interface Windows
// reaches the Internet through, or when it has none Android could use, of the next best interface
// with a gateway. Empty without a network. A resolver on Windows' own 127.0.0.1 is left out, Android
// cannot reach it.
struct HostRoute {
    std::uint64_t adapter;
    std::uint32_t source;
    std::uint32_t gateway;
    bool operator==(const HostRoute&) const = default;
};

struct HostNetwork {
    std::vector<std::uint32_t> servers;
    std::optional<HostRoute> route;  // an up interface with a usable IPv4 source on the best route
    bool internet = false;           // Windows' connectivity hint, not required for LAN access
};

[[nodiscard]] HostNetwork ReadHostNetwork();

// Adapters that are up and claim all of IPv4: an address with a /0 prefix, as the "Topaz Loopback"
// adapter of the security module many Brazilian banks require. Windows' network service (HNS) then
// finds no free address range for WSA's network ("Pool is FULL"), and WsaClient ends while WSA
// starts (#36). A network WSA got earlier lasts until Windows restarts.
struct WholeIpv4Adapter {
    std::wstring name;     // as Windows' network settings show it
    std::wstring address;  // "54.232.189.113"
};
[[nodiscard]] std::vector<WholeIpv4Adapter> WholeIpv4Adapters();

// Events that tell when ReadHostNetwork() may have changed. To be used by one
// thread: the registry ends a notification with the thread that asked for it.
class NameServerWatch {
public:
    NameServerWatch();
    ~NameServerWatch();
    NameServerWatch(const NameServerWatch&) = delete;
    NameServerWatch& operator=(const NameServerWatch&) = delete;

    [[nodiscard]] HANDLE Network() const { return m_network.get(); }    // route, interface, address and connectivity changes
    [[nodiscard]] HANDLE Settings() const { return m_settings.get(); }  // the interfaces' TCP/IP settings (DNS servers)
    [[nodiscard]] HANDLE Resume() const { return m_resume.get(); }
    // Asks for the next change of the settings; to be called after either event, before reading.
    void Arm();

private:
    const KernelHandle m_network{CreateEventW(nullptr, FALSE, TRUE, nullptr)};
    const KernelHandle m_settings{CreateEventW(nullptr, TRUE, TRUE, nullptr)};  // manual reset: Arm() looks at it
    const KernelHandle m_resume{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    RegKey m_interfaces;
    HANDLE m_routes = nullptr, m_ipInterfaces = nullptr, m_addresses = nullptr, m_hint = nullptr;
    HPOWERNOTIFY m_power = nullptr;
};

}  // namespace WN::Wifi
