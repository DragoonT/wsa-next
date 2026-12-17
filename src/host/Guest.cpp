// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <hvsocket.h>
#include <Windows.h>
#include <winternl.h>
#include <computecore.h>
#include <objbase.h>
#include "host/Guest.h"
#include "bluetooth/Log.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include "support/Json.h"
#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#pragma comment(lib, "computecore.lib")
#pragma comment(lib, "ntdll.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "ws2_32.lib")

namespace WN::Guest {
namespace {

// While WSA is not running: how often to look for its VM (no HCS notification exists for that).
constexpr DWORD kVmLookupMs = 5000;
// While Android boots and its HAL does not listen yet: the connect attempt waits this long.
constexpr DWORD kConnectTimeoutMs = 2000;

// The Host Compute Service answers administrators and members of Hyper-V Administrators only. A
// standard user (#231: a domain account, with WSA registered for it once) still owns WSA's VM, and
// the VM lets its owner's Hyper-V sockets in; only finding it needs another way. HCS keeps a key per
// compute system here while it exists, named by its id, which every user may read; it carries no
// owner, so WSA's VM is told apart from WSL's or Windows Sandbox's by its memory process
// "vmmemWSA", which every user sees with its start time: WSA's key is made as that process starts
// (50 ms apart on a T14).
constexpr wchar_t kComputeSystemsKey[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\HostComputeService\\VolatileStore\\ComputeSystem";
constexpr DWORD kVirtualMachineType = 2;                       // the keys' ComputeSystemType of a VM
constexpr wchar_t kWsaMemoryProcess[] = L"vmmemWSA";
constexpr ULONGLONG kStartMatch = 30ull * 10'000'000;           // 30 s, in FILETIME units
constexpr NTSTATUS kInfoLengthMismatch = static_cast<NTSTATUS>(0xC0000004L);

GUID ServiceGuid(std::uint32_t port) {
    // vsock port P of a Linux guest = Hyper-V service "PPPPPPPP-FACB-11E6-BD58-64006A7986D3".
    // NFC uses 0x57534E46 ("WSNF"), with raw NCI packets and no extra stream framing.
    return GUID{port, 0xFACB, 0x11E6, {0xBD, 0x58, 0x64, 0x00, 0x6A, 0x79, 0x86, 0xD3}};
}

std::string Utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::string GuidText(const GUID& guid) {
    wchar_t text[64]{};
    StringFromGUID2(guid, text, 64);
    return Utf8(text);
}

bool ContainsNoCase(std::wstring text, std::wstring part) {
    for (auto* s : {&text, &part})
        for (auto& c : *s) c = static_cast<wchar_t>(towlower(c));
    return text.find(part) != std::wstring::npos;
}

std::wstring BareGuid(const GUID& id) {  // HCS ids and their keys have no braces
    wchar_t text[64]{};
    StringFromGUID2(id, text, 64);
    return std::wstring(text + 1, wcslen(text) - 2);
}

// When WSA's memory process started (FILETIME units), 0 while it does not run. The system's process
// list carries the start time without opening the process, which a standard user may not.
ULONGLONG WsaMemoryProcessStart() {
    std::vector<std::byte> buffer;
    ULONG size = 1u << 20;
    NTSTATUS status = 0;
    do {
        buffer.resize(size);
        ULONG needed = 0;
        status = NtQuerySystemInformation(SystemProcessInformation, buffer.data(), size, &needed);
        size = needed + 64 * 1024;  // processes may start meanwhile
    } while (status == kInfoLengthMismatch);
    if (status < 0) return 0;
    for (std::size_t offset = 0;;) {
        const auto* process = reinterpret_cast<const SYSTEM_PROCESS_INFORMATION*>(buffer.data() + offset);
        const std::wstring_view name(process->ImageName.Buffer ? process->ImageName.Buffer : L"", process->ImageName.Length / sizeof(wchar_t));
        if (CompareStringOrdinal(name.data(), static_cast<int>(name.size()), kWsaMemoryProcess, -1, TRUE) == CSTR_EQUAL) {
            // CreateTime, which winternl.h leaves in Reserved1 (after WorkingSetPrivateSize,
            // HardFaultCount, NumberOfThreadsHighWatermark and CycleTime).
            LARGE_INTEGER created{};
            std::memcpy(&created, process->Reserved1 + 24, sizeof created);
            return static_cast<ULONGLONG>(created.QuadPart);
        }
        if (!process->NextEntryOffset) return 0;
        offset += process->NextEntryOffset;
    }
}

// WSA's VM as a standard user finds it (see kComputeSystemsKey).
std::optional<WsaVm> FindWsaVmInRegistry() {
    RegKey systems;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kComputeSystemsKey, 0, KEY_READ, systems.put()) != ERROR_SUCCESS) return std::nullopt;
    std::optional<WsaVm> found;
    ULONGLONG started = 0, closest = kStartMatch;
    for (DWORD index = 0;; ++index) {
        wchar_t name[64]{};
        DWORD length = static_cast<DWORD>(std::size(name));
        FILETIME made{};
        const LSTATUS r = RegEnumKeyExW(systems.get(), index, name, &length, nullptr, nullptr, nullptr, &made);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;  // a name too long for an id
        DWORD type = 0, size = sizeof type;
        if (RegGetValueW(systems.get(), name, L"ComputeSystemType", RRF_RT_REG_DWORD, nullptr, &type, &size) != ERROR_SUCCESS ||
            type != kVirtualMachineType)
            continue;
        GUID id{};
        if (IIDFromString((L"{" + std::wstring(name) + L"}").c_str(), &id) != S_OK) continue;
        if (!started && !(started = WsaMemoryProcessStart())) return std::nullopt;  // WSA's VM does not run
        const ULONGLONG at = (static_cast<ULONGLONG>(made.dwHighDateTime) << 32) | made.dwLowDateTime;
        const ULONGLONG apart = at > started ? at - started : started - at;
        if (apart >= closest) continue;
        closest = apart;
        found = WsaVm{id, "vmmemWSA"};
    }
    return found;
}

// Waits up to `ms` for the compute system `id` to end, without HCS: its key goes from the registry.
// Registry change notifications, armed before each look so that no change is missed.
bool WaitGoneFromRegistry(const GUID& id, DWORD ms) {
    RegKey systems;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kComputeSystemsKey, 0, KEY_READ, systems.put()) != ERROR_SUCCESS) return false;
    const KernelHandle changed(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!changed) return false;
    const std::wstring name = BareGuid(id);
    const auto gone = [&] {
        RegKey system;
        return RegOpenKeyExW(systems.get(), name.c_str(), 0, KEY_READ, system.put()) == ERROR_FILE_NOT_FOUND;
    };
    const ULONGLONG deadline = GetTickCount64() + ms;
    for (;;) {
        if (RegNotifyChangeKeyValue(systems.get(), FALSE, REG_NOTIFY_CHANGE_NAME, changed.get(), TRUE) != ERROR_SUCCESS) return gone();
        if (gone()) return true;
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline || WaitForSingleObject(changed.get(), static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) return gone();
    }
}

// Signals `event` when the compute system ends (HCS notification). Without access to the system
// (watching() false) the caller looks at the VM list instead.
class VmExitWatch {
public:
    VmExitWatch(const GUID& id, HANDLE event) : m_event(event) {
        if (FAILED(HcsOpenComputeSystem(BareGuid(id).c_str(), GENERIC_ALL, &m_system))) {
            m_system = nullptr;
            return;
        }
        if (FAILED(HcsSetComputeSystemCallback(m_system, HcsEventOptionNone, this, &VmExitWatch::OnEvent))) {
            HcsCloseComputeSystem(m_system);
            m_system = nullptr;
        }
    }
    ~VmExitWatch() {
        if (m_system) HcsCloseComputeSystem(m_system);  // also ends the callbacks
    }
    VmExitWatch(const VmExitWatch&) = delete;
    VmExitWatch& operator=(const VmExitWatch&) = delete;
    [[nodiscard]] bool watching() const { return m_system != nullptr; }

    // What HCS said about the end, once the event is set: "exited" with the notification's
    // SystemExitStatus document (Status as an HRESULT, ExitType, Attribution such as a worker process
    // exit, a guest crash or a failed operation), or the compute service's disconnection.
    [[nodiscard]] std::wstring ExitDetail() const {
        const std::scoped_lock guard(m_lock);
        return m_detail;
    }

    // Ends the compute system at once (like a power cut); its end is then notified as usual.
    bool Terminate() {
        const HCS_OPERATION operation = HcsCreateOperation(nullptr, nullptr);
        if (!operation) return false;
        HRESULT hr = HcsTerminateComputeSystem(m_system, operation, nullptr);
        if (SUCCEEDED(hr)) {
            PWSTR result = nullptr;
            hr = HcsWaitForOperationResult(operation, 15000, &result);
            if (result) LocalFree(result);
        }
        HcsCloseOperation(operation);
        return SUCCEEDED(hr);
    }

private:
    static void CALLBACK OnEvent(HCS_EVENT* event, void* context) {
        if (event->Type != HcsEventSystemExited && event->Type != HcsEventServiceDisconnect) return;
        auto* self = static_cast<VmExitWatch*>(context);
        {
            const std::scoped_lock guard(self->m_lock);
            if (self->m_detail.empty()) {  // the first one is the cause
                self->m_detail = event->Type == HcsEventSystemExited ? L"exited" : L"lost: the compute service disconnected";
                if (event->EventData && *event->EventData) self->m_detail.append(L", ").append(event->EventData);
            }
        }
        SetEvent(self->m_event);
    }
    HCS_SYSTEM m_system = nullptr;
    HANDLE m_event;
    mutable std::mutex m_lock;
    std::wstring m_detail;
};

// Why WSA's VM ended, in the log (discussion #58: Android that never finishes booting). Each port's
// thread sees the same end, so it is written once per VM.
void LogVmExit(const GUID& vm, const VmExitWatch& watch) {
    const std::wstring detail = watch.ExitDetail();
    // A port without HCS's notification (it could not open the compute system) logs nothing, so it
    // never hides the status another port got.
    if (detail.empty()) return;
    static std::mutex lock;
    static GUID logged{};
    const std::scoped_lock guard(lock);
    if (IsEqualGUID(logged, vm)) return;
    logged = vm;
    Bt::Log("host: WSA VM {} {}", GuidText(vm), Utf8(detail));
}

std::mutex g_endedLock;
std::function<void()> g_vmEnded;
GUID g_endedVm{};

// SetVmEndedHandler's handler, once per VM: each port's thread sees the same end.
void VmEnded(const GUID& vm) {
    std::function<void()> handler;
    {
        const std::scoped_lock guard(g_endedLock);
        if (!g_vmEnded || IsEqualGUID(g_endedVm, vm)) return;
        g_endedVm = vm;
        handler = g_vmEnded;
    }
    handler();
}

// One connection attempt to the guest's port (blocking, at most kConnectTimeoutMs).
SOCKET Connect(const GUID& vm, std::uint32_t port) {
    SOCKET s = socket(AF_HYPERV, SOCK_STREAM, HV_PROTOCOL_RAW);
    if (s == INVALID_SOCKET) return s;
    const DWORD timeout = kConnectTimeoutMs;
    setsockopt(s, HV_PROTOCOL_RAW, HVSOCKET_CONNECT_TIMEOUT, reinterpret_cast<const char*>(&timeout), sizeof timeout);
    SOCKADDR_HV address{};
    address.Family = AF_HYPERV;
    address.VmId = vm;
    address.ServiceId = ServiceGuid(port);
    if (connect(s, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0) {
        const int error = WSAGetLastError();  // WSAEACCES: the VM of another Windows user
        closesocket(s);
        WSASetLastError(error);
        return INVALID_SOCKET;
    }
    return s;
}

}  // namespace

std::wstring ComputeSystemsJson() {
    HCS_OPERATION operation = HcsCreateOperation(nullptr, nullptr);
    if (!operation) return {};
    PWSTR result = nullptr;
    HRESULT hr = HcsEnumerateComputeSystems(nullptr, operation);
    if (SUCCEEDED(hr)) hr = HcsWaitForOperationResult(operation, 10000, &result);
    HcsCloseOperation(operation);
    std::wstring json = SUCCEEDED(hr) && result ? std::wstring(result) : std::wstring();
    if (result) LocalFree(result);
    return json;
}

std::optional<WsaVm> FindWsaVm() {
    const std::wstring text = ComputeSystemsJson();
    if (text.empty()) return FindWsaVmInRegistry();  // HCS did not answer: a standard user
    const auto json = Json::Parse(Utf8(text));
    if (!json) return std::nullopt;

    // An array of compute system summaries: {"Id":..., "SystemType":..., "Owner":..., "State":...}.
    // WSA's VM has no name; its owner is WSA's localized product name ("Windows Subsystem for
    // Android™", "Podsystem Windows dla systemu Android™" ...): "Android" is in every language.
    // Hyper-V Manager's VMs are owned by "VMMS", whatever their name.
    for (const Json::Value& system : json->Items()) {
        const std::wstring owner = system.StringOr(L"Owner"), state = system.StringOr(L"State");
        if (!ContainsNoCase(owner, L"android") || system.StringOr(L"SystemType") != L"VirtualMachine") continue;
        if (!state.empty() && state != L"Running") continue;
        const std::wstring id = L"{" + system.StringOr(L"Id") + L"}";
        WsaVm vm;
        if (IIDFromString(id.c_str(), &vm.id) != S_OK) continue;
        vm.name = Utf8(owner);
        return vm;
    }
    return std::nullopt;
}

void Serve(std::uint32_t port, const char* peerName, const std::function<void(std::uintptr_t, std::stop_token)>& session,
           std::stop_token stop) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(stop, [event = stopEvent.get()] { SetEvent(event); });
    const KernelHandle vmExited(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    bool waitingLogged = false;
    while (!stop.stop_requested()) {
        const auto vm = FindWsaVm();
        if (!vm) {
            if (!waitingLogged) Bt::Log("host: waiting for WSA to start ({})", peerName);
            waitingLogged = true;
            WaitForSingleObject(stopEvent.get(), kVmLookupMs);
            continue;
        }
        waitingLogged = false;
        ResetEvent(vmExited.get());
        const VmExitWatch exitWatch(vm->id, vmExited.get());
        Bt::Log("host: WSA VM {} ({}), connecting to vsock port 0x{:08X}", GuidText(vm->id), vm->name, port);
        NotifyHostChanged();  // Android is up (the window and the icon show it)

        bool foreignLogged = false;
        while (!stop.stop_requested() && WaitForSingleObject(vmExited.get(), 0) != WAIT_OBJECT_0) {
            const ULONGLONG attempt = GetTickCount64();
            const SOCKET s = Connect(vm->id, port);
            if (s == INVALID_SOCKET) {
                // Android is booting (its HAL does not listen yet) or WSA is ending. A refusal can
                // come at once: wait out the rest of the attempt so retries stay paced. A VM that
                // turns this user away runs WSA for another Windows user (a standard user's host
                // finds it in the registry, #231): looked at again only as often as an absent one.
                const bool foreign = WSAGetLastError() == WSAEACCES;
                if (foreign && !foreignLogged) Bt::Log("host: WSA VM {} runs for another Windows user ({})", GuidText(vm->id), peerName);
                foreignLogged = foreignLogged || foreign;
                const DWORD pace = foreign ? kVmLookupMs : kConnectTimeoutMs;
                const ULONGLONG spent = GetTickCount64() - attempt;
                if (spent < pace) {
                    const HANDLE events[] = {stopEvent.get(), vmExited.get()};
                    WaitForMultipleObjects(2, events, FALSE, static_cast<DWORD>(pace - spent));
                }
                if (!exitWatch.watching()) {
                    const auto now = FindWsaVm();
                    if (!now || !IsEqualGUID(now->id, vm->id)) break;
                }
                continue;
            }
            Bt::Log("host: {} connected", peerName);
            {
                // Ends the session's blocking reads when stopping. A Hyper-V socket's shutdown only
                // tells Android; a read blocked here returns once Android closes its end, which a
                // HAL that reads only after asking (fingerprint, registration) never does. Cancelling
                // the socket's I/O ends that read at once (WSA_OPERATION_ABORTED).
                const std::stop_callback cancel(stop, [s] {
                    shutdown(s, SD_BOTH);
                    CancelIoEx(reinterpret_cast<HANDLE>(s), nullptr);
                });
                session(static_cast<std::uintptr_t>(s), stop);
            }
            closesocket(s);
            Bt::Log("host: {} disconnected", peerName);
        }
        if (!stop.stop_requested()) {
            Bt::Log("host: WSA VM ended ({})", peerName);
            LogVmExit(vm->id, exitWatch);
            VmEnded(vm->id);
        }
        NotifyHostChanged();
    }
    WSACleanup();
}

void SetVmEndedHandler(std::function<void()> handler) {
    const std::scoped_lock guard(g_endedLock);
    g_vmEnded = std::move(handler);
}

std::uintptr_t ConnectOnce(const GUID& vm, std::uint32_t port) { return static_cast<std::uintptr_t>(Connect(vm, port)); }

std::uintptr_t ConnectWhenReady(std::uint32_t port, std::stop_token stop, unsigned limitMs, const std::function<void()>& start) {
    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(stop, [event = stopEvent.get()] { SetEvent(event); });
    const ULONGLONG deadline = GetTickCount64() + limitMs;
    bool told = false;
    for (ULONGLONG now = GetTickCount64(); !stop.stop_requested() && now < deadline; now = GetTickCount64()) {
        const auto vm = FindWsaVm();
        if (!vm) {
            if (!told && start) start();
            told = true;
            WaitForSingleObject(stopEvent.get(), static_cast<DWORD>(std::min<ULONGLONG>(kVmLookupMs, deadline - now)));
            continue;
        }
        const SOCKET s = Connect(vm->id, port);
        if (s != INVALID_SOCKET) return static_cast<std::uintptr_t>(s);
        // Nothing listens yet: Android boots, or it waits in a "partially running" VM for an app to
        // open. Starting it continues that boot (and changes nothing in one already starting).
        if (!told && start) start();
        told = true;
        // The rest of the attempt, so that retries stay paced.
        const ULONGLONG spent = GetTickCount64() - now;
        if (spent < kConnectTimeoutMs) WaitForSingleObject(stopEvent.get(), static_cast<DWORD>(kConnectTimeoutMs - spent));
    }
    return static_cast<std::uintptr_t>(INVALID_SOCKET);
}

VmStop StopVm(const std::function<void()>& request, unsigned graceMs) {
    const auto vm = FindWsaVm();
    if (!vm) return VmStop::NotRunning;
    const KernelHandle exited(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!exited) return VmStop::Failed;
    VmExitWatch watch(vm->id, exited.get());
    if (!watch.watching()) {
        // A standard user: Android is asked to shut down and the registry tells when the VM ends;
        // such a user cannot cut a VM off that does not.
        request();
        return WaitGoneFromRegistry(vm->id, graceMs) ? VmStop::ShutDown : VmStop::Failed;
    }
    request();
    if (WaitForSingleObject(exited.get(), graceMs) == WAIT_OBJECT_0) return VmStop::ShutDown;
    if (!watch.Terminate()) return VmStop::Failed;
    return WaitForSingleObject(exited.get(), 15000) == WAIT_OBJECT_0 ? VmStop::Terminated : VmStop::Failed;
}

bool RemoveLegacyServiceRegistration(std::uint32_t port) {
    wchar_t guid[64]{};
    StringFromGUID2(ServiceGuid(port), guid, 64);
    const std::wstring key = std::wstring(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Virtualization\\GuestCommunicationServices\\") + guid;
    if (RegDeleteTreeW(HKEY_LOCAL_MACHINE, key.c_str()) != ERROR_SUCCESS) return false;
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, key.c_str());
    return true;
}

}  // namespace WN::Guest
