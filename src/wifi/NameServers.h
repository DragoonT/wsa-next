// WSA-Next © 2026 Marek Wesołowski - wesmar
// The DNS servers Windows uses now, for Android while WSA mirrors Windows' network into it (WSA
// Settings, Local network access). WSA's network device answers Android's DHCP with the network Windows
// had when WSA started, for as long as WSA runs: after Windows moved to another network, Android
// kept asking the old network's DNS server, and apps had no Internet until WSA was started again.
#pragma once
#include "support/Handle.h"
#include <Windows.h>
#include <cstdint>
#include <vector>

namespace WN::Wifi {

// IPv4 addresses in network byte order, at most kMaxNameServers: those of the interface Windows
// reaches the Internet through, or when it has none Android could use, of the next best interface
// with a gateway. Empty without a network. A resolver on Windows' own 127.0.0.1 is left out, Android
// cannot reach it.
[[nodiscard]] std::vector<std::uint32_t> NameServers();

// Events that tell when NameServers() may have changed, both set at the start. To be used by one
// thread: the registry ends a notification with the thread that asked for it.
class NameServerWatch {
public:
    NameServerWatch();
    ~NameServerWatch();
    NameServerWatch(const NameServerWatch&) = delete;
    NameServerWatch& operator=(const NameServerWatch&) = delete;

    [[nodiscard]] HANDLE Network() const { return m_network.get(); }    // routes and interfaces
    [[nodiscard]] HANDLE Settings() const { return m_settings.get(); }  // the interfaces' TCP/IP settings (DNS servers)
    // Asks for the next change of the settings; to be called after either event, before reading.
    void Arm();

private:
    const KernelHandle m_network{CreateEventW(nullptr, FALSE, TRUE, nullptr)};
    const KernelHandle m_settings{CreateEventW(nullptr, TRUE, TRUE, nullptr)};  // manual reset: Arm() looks at it
    RegKey m_interfaces;
    HANDLE m_routes = nullptr, m_addresses = nullptr;
};

}  // namespace WN::Wifi
