// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <powrprof.h>
#include "wifi/NameServers.h"
#include "wifi/Protocol.h"
#include <algorithm>
#include <cstddef>
#include <memory>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "powrprof.lib")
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
void CALLBACK OnAddress(PVOID context, PMIB_UNICASTIPADDRESS_ROW, MIB_NOTIFICATION_TYPE) { SetEvent(static_cast<HANDLE>(context)); }
void CALLBACK OnHint(PVOID context, NL_NETWORK_CONNECTIVITY_HINT) { SetEvent(static_cast<HANDLE>(context)); }
ULONG CALLBACK OnPower(PVOID context, ULONG type, PVOID) {
    if (type == PBT_APMRESUMEAUTOMATIC) SetEvent(static_cast<HANDLE>(context));
    return ERROR_SUCCESS;
}

}  // namespace

std::vector<WholeIpv4Adapter> WholeIpv4Adapters() {
    std::vector<WholeIpv4Adapter> found;
    constexpr ULONG kFlags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 32 * 1024;
    std::unique_ptr<std::byte[]> buffer;
    for (int attempt = 0; attempt < 4; ++attempt) {  // the list can grow between two calls
        buffer = std::make_unique<std::byte[]>(size);
        const ULONG error = GetAdaptersAddresses(AF_INET, kFlags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.get()), &size);
        if (error == ERROR_SUCCESS) break;
        buffer.reset();
        if (error != ERROR_BUFFER_OVERFLOW) break;
    }
    if (!buffer) return found;
    for (auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.get()); adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) continue;
        for (const auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
            const sockaddr* address = unicast->Address.lpSockaddr;
            if (!address || address->sa_family != AF_INET || unicast->OnLinkPrefixLength != 0) continue;
            const in_addr& ipv4 = reinterpret_cast<const sockaddr_in*>(address)->sin_addr;
            if (ipv4.s_net == 127) continue;  // loopback, never WSA's concern
            wchar_t text[INET_ADDRSTRLEN]{};
            InetNtopW(AF_INET, &ipv4, text, std::size(text));
            found.push_back({adapter->FriendlyName ? adapter->FriendlyName : L"", text});
            break;
        }
    }
    return found;
}

HostNetwork ReadHostNetwork() {
    const auto buffer = Adapters();
    if (!buffer) return {};
    SOCKADDR_INET destination{}, source{};
    destination.Ipv4.sin_family = AF_INET;
    destination.Ipv4.sin_addr.s_addr = kInternetAddress;
    DWORD best = 0;
    if (GetBestInterfaceEx(reinterpret_cast<sockaddr*>(&destination.Ipv4), &best) != NO_ERROR) return {};
    MIB_IPFORWARD_ROW2 route{};
    const bool routed = GetBestRoute2(nullptr, best, nullptr, &destination, 0, &route, &source) == NO_ERROR;

    HostNetwork result;
    NL_NETWORK_CONNECTIVITY_HINT hint{};
    result.internet = GetNetworkConnectivityHint(&hint) == NO_ERROR &&
                      hint.ConnectivityLevel == NetworkConnectivityLevelHintInternetAccess;
    const auto address = source.Ipv4.sin_addr.s_addr;
    const auto first = source.Ipv4.sin_addr.S_un.S_un_b.s_b1;
    const auto second = source.Ipv4.sin_addr.S_un.S_un_b.s_b2;

    std::vector<const IP_ADAPTER_ADDRESSES*> candidates;
    for (const auto* a = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.get()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        if (a->IfIndex == best || a->FirstGatewayAddress) candidates.push_back(a);
        if (routed && a->IfIndex == best && source.si_family == AF_INET && first != 0 && first != 127 && first < 224 &&
            !(first == 169 && second == 254)) {
            const auto gateway = route.NextHop.si_family == AF_INET ? route.NextHop.Ipv4.sin_addr.s_addr : 0u;
            result.route = HostRoute{route.InterfaceLuid.Value, address, gateway};
        }
    }
    std::ranges::sort(candidates, [best](const auto* a, const auto* b) {
        if ((a->IfIndex == best) != (b->IfIndex == best)) return a->IfIndex == best;
        return a->Ipv4Metric < b->Ipv4Metric;
    });
    for (const auto* adapter : candidates) {
        result.servers = ServersOf(*adapter);
        if (!result.servers.empty()) break;
    }
    return result;
}

NameServerWatch::NameServerWatch() {
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kInterfaces, 0, KEY_NOTIFY, m_interfaces.put()) != ERROR_SUCCESS) m_interfaces.reset();
    if (m_network) {
        if (NotifyRouteChange2(AF_INET, OnRoute, m_network.get(), FALSE, &m_routes) != NO_ERROR) m_routes = nullptr;
        if (NotifyIpInterfaceChange(AF_INET, OnInterface, m_network.get(), FALSE, &m_ipInterfaces) != NO_ERROR) m_ipInterfaces = nullptr;
        if (NotifyUnicastIpAddressChange(AF_INET, OnAddress, m_network.get(), FALSE, &m_addresses) != NO_ERROR) m_addresses = nullptr;
        if (NotifyNetworkConnectivityHintChange(OnHint, m_network.get(), FALSE, &m_hint) != NO_ERROR) m_hint = nullptr;
    }
    if (m_resume) {
        DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS request{OnPower, m_resume.get()};
        if (PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK, &request, &m_power) != ERROR_SUCCESS) m_power = nullptr;
    }
}

NameServerWatch::~NameServerWatch() {
    if (m_power) (void)PowerUnregisterSuspendResumeNotification(m_power);
    // CancelMibChangeNotify2 waits for a callback that is running.
    if (m_routes) (void)CancelMibChangeNotify2(m_routes);
    if (m_ipInterfaces) (void)CancelMibChangeNotify2(m_ipInterfaces);
    if (m_addresses) (void)CancelMibChangeNotify2(m_addresses);
    if (m_hint) (void)CancelMibChangeNotify2(m_hint);
}

void NameServerWatch::Arm() {
    if (WaitForSingleObject(m_settings.get(), 0) != WAIT_OBJECT_0) return;  // still asked for
    ResetEvent(m_settings.get());
    // Without the key only routes and interfaces tell of changes.
    if (m_interfaces)
        (void)RegNotifyChangeKeyValue(m_interfaces.get(), TRUE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_NAME, m_settings.get(), TRUE);
}

}  // namespace WN::Wifi
