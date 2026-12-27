// WSA-Next © 2026 Marek Wesołowski - wesmar
// Connections from the Windows host into WSA's Android over Hyper-V sockets (vsock in the guest).
//
// Android's HALs listen on vsock ports; the bridges here connect to them as soon as WSA's VM is
// up, so nothing on either side polls. The Host Compute Service has no notification for a new
// compute system, but it writes the VM's keys into the registry while it makes it and takes them
// away as the VM ends, and Windows tells of both. While Android boots, its HAL may not listen yet:
// the connect timeout paces the attempts. Connecting needs no registration in the registry (only
// listening on the host does).
#pragma once
#include <guiddef.h>
#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>

namespace WN::Guest {

struct WsaVm {
    GUID id{};
    std::string name;
};

// The running WSA VM, if any: from the Host Compute Service (administrators, Hyper-V Administrators),
// otherwise, for a standard user, from HCS's keys in the registry and WSA's memory process (#231).
std::optional<WsaVm> FindWsaVm();

// Raw summary of all compute systems from the Host Compute Service (diagnostics).
std::wstring ComputeSystemsJson();

// Keeps a connection to the guest's vsock `port` until `stop`: connects whenever WSA runs and
// runs `session(socket, stop)` for each connection, with blocking I/O that a stop request ends
// (the socket is shut down). Reconnects when the session ends while WSA keeps running. `vm` is told
// when the VM appears while this waits for it (true: a start seen from its beginning) and when it
// is gone (false).
void Serve(std::uint32_t port, const char* peerName, const std::function<void(std::uintptr_t socket, std::stop_token)>& session,
           std::stop_token stop, const std::function<void(bool)>& vm = {});

// Waits until WSA's VM runs (true), told by the registry, or until `stop` is requested (false).
bool WaitForVm(std::stop_token stop);

// Runs `handler` once after each end of WSA's VM that Serve sees, on the thread of the first port
// that saw it end. Set once, before the bridges start.
void SetVmEndedHandler(std::function<void()> handler);

// While it lives, the log says why WSA's VM ended (discussion #58: Android that never finishes
// booting): what Hyper-V's worker process writes into the Windows event log, as it writes it. Only
// administrators may read that log; for others it does nothing.
class VmEndLog {
public:
    VmEndLog();
    ~VmEndLog();
    VmEndLog(const VmEndLog&) = delete;
    VmEndLog& operator=(const VmEndLog&) = delete;

private:
    void* m_subscription = nullptr;  // EVT_HANDLE
};

// One connection to the guest's vsock `port` (a SOCKET; INVALID_SOCKET when `stop` is requested or
// `limitMs` passes): waits for WSA's VM, told by the registry, and for Android to listen
// there, the attempts paced by the connect timeout. `start` runs once, to start Android: when the
// VM is not running, or when it runs but nothing listens on `port` yet. WSA's "partially running"
// mode keeps a VM started ahead with Android held early in its boot until an app opens, so in that
// VM Android's services never come up by themselves. The caller has called WSAStartup.
std::uintptr_t ConnectWhenReady(std::uint32_t port, std::stop_token stop, unsigned limitMs, const std::function<void()>& start);

// One connection attempt to vsock `port` of the VM `vm`, as Serve makes them: a SOCKET, or
// INVALID_SOCKET when nothing listens there (at most the connect timeout). The caller has called
// WSAStartup.
std::uintptr_t ConnectOnce(const GUID& vm, std::uint32_t port);

// Ends WSA's VM. `request` asks Android to shut down (without waiting for it); the end of the VM
// is an HCS notification. When the VM still runs after `graceMs`, `endPrograms` ends WSA's own
// programs: Android notices that and shuts itself down, and one that no longer can is terminated
// (like a power cut). A standard user, without HCS, learns the end from the registry and cannot
// terminate.
enum class VmStop { NotRunning, ShutDown, Terminated, Failed };
VmStop StopVm(const std::function<void()>& request, unsigned graceMs, const std::function<void()>& endPrograms);

// Removes the Hyper-V socket service registration that test builds of 2026-11-20 made for
// listening on the host (total removal of WSA-Next); true when there was one.
bool RemoveLegacyServiceRegistration(std::uint32_t port);

}  // namespace WN::Guest
