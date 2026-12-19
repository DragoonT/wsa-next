// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include "wifi/NameServers.h"
#include "wifi/Protocol.h"
#include <algorithm>
#include <cstddef>
#include <memory>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

namespace WN::Wifi {
namespace {

constexpr wchar_t kInterfaces[] = L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces";
constexpr std::uint32_t kInternetAddress = 0x08080808;  // only routed to, never contacted

// Every adapter with its DNS servers and gateways.
std::unique_ptr<std::byte[]> Adapters() {
    constexpr ULONG kFlags =
        GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_FRIENDLY_NAME | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG size = 32 * 1024;
    for (int attempt = 0; attempt < 4; ++attempt) {  // the list can grow between two calls
        auto buffer = std::make_unique<std::byte[]>(size);
        const ULONG error = GetAdaptersAddresses(AF_UNSPEC, kFlags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.get()), &size);
        if (error == ERROR_SUCCESS) return buffer;
        if (error != ERROR_BUFFER_OVERFLOW) break;
    }
    return nullptr;
}

std::vector<std::uint32_t> ServersOf(const IP_ADAPTER_ADDRESSES& adapter) {
    std::vector<std::uint32_t> servers;
    for (const auto* dns = adapter.FirstDnsServerAddress; dns && servers.size() < kMaxNameServers; dns = dns->Next) {
        if (dns->Address.lpSockaddr->sa_family != AF_INET) continue;  // Android has no IPv6 there
        const std::uint32_t address = reinterpret_cast<const sockaddr_in*>(dns->Address.lpSockaddr)->sin_addr.s_addr;
        const std::uint8_t first = static_cast<std::uint8_t>(address & 0xFF);
        if (first == 0 || first == 127 || first >= 224) continue;
        if (std::ranges::find(servers, address) == servers.end()) servers.push_back(address);
    }
    return servers;
}

void CALLBACK OnRoute(PVOID context, PMIB_IPFORWARD_ROW2, MIB_NOTIFICATION_TYPE) { SetEvent(static_cast<HANDLE>(context)); }
void CALLBACK OnInterface(PVOID context, PMIB_IPINTERFACE_ROW, MIB_NOTIFICATION_TYPE) { SetEvent(static_cast<HANDLE>(context)); }

}  // namespace

std::vector<std::uint32_t> NameServers() {
    const auto buffer = Adapters();
    if (!buffer) return {};
    sockaddr_in internet{};
    internet.sin_family = AF_INET;
    internet.sin_addr.s_addr = kInternetAddress;
    DWORD best = 0;
    if (GetBestInterfaceEx(reinterpret_cast<sockaddr*>(&internet), &best) != NO_ERROR) return {};

    std::vector<const IP_ADAPTER_ADDRESSES*> candidates;
    for (const auto* a = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.get()); a; a = a->Next)
        if (a->OperStatus == IfOperStatusUp && (a->IfIndex == best || a->FirstGatewayAddress)) candidates.push_back(a);
    std::ranges::sort(candidates, [best](const auto* a, const auto* b) {
        if ((a->IfIndex == best) != (b->IfIndex == best)) return a->IfIndex == best;
        return a->Ipv4Metric < b->Ipv4Metric;
    });
    for (const auto* adapter : candidates)
        if (auto servers = ServersOf(*adapter); !servers.empty()) return servers;
    return {};
}

NameServerWatch::NameServerWatch() {
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kInterfaces, 0, KEY_NOTIFY, m_interfaces.put()) != ERROR_SUCCESS) m_interfaces.reset();
    if (NotifyRouteChange2(AF_INET, OnRoute, m_network.get(), FALSE, &m_routes) != NO_ERROR) m_routes = nullptr;
    if (NotifyIpInterfaceChange(AF_INET, OnInterface, m_network.get(), FALSE, &m_addresses) != NO_ERROR) m_addresses = nullptr;
}

NameServerWatch::~NameServerWatch() {
    // Both wait for a callback that is running, so none touches the events afterwards.
    if (m_routes) (void)CancelMibChangeNotify2(m_routes);
    if (m_addresses) (void)CancelMibChangeNotify2(m_addresses);
}

void NameServerWatch::Arm() {
    if (WaitForSingleObject(m_settings.get(), 0) != WAIT_OBJECT_0) return;  // still asked for
    ResetEvent(m_settings.get());
    // Without the key only routes and interfaces tell of changes.
    if (m_interfaces)
        (void)RegNotifyChangeKeyValue(m_interfaces.get(), TRUE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_NAME, m_settings.get(), TRUE);
}

}  // namespace WN::Wifi
