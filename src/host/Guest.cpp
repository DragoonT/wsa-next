// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <hvsocket.h>
#include <Windows.h>
#include <winternl.h>
#include <computecore.h>
#include <objbase.h>
#include <winevt.h>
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
#pragma comment(lib, "wevtapi.lib")
#pragma comment(lib, "ws2_32.lib")

namespace WN::Guest {
namespace {

// How often to look again at a VM that turns this user away, and for WSA's VM where Windows has no
// key to tell of it (VmListWatch).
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
constexpr wchar_t kComputeServiceKey[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\HostComputeService";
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

// Tells when the VM `id` is gone: HCS takes its key away (kComputeSystemsKey) as the VM ends. HCS has
// a notification of its own for that, but only for whoever holds the VM open, and nobody but WSA may
// hold it for long: WSA makes its VM with ShouldTerminateOnLastHandleClosed, so that Windows ends it
// when WSA's own programs are gone, however they went. With a handle kept here such a VM ran on, with
// all its memory, for as long as this process did.
class VmGoneWatch {
public:
    explicit VmGoneWatch(const GUID& id) : m_name(BareGuid(id)), m_changed(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
        if (!m_changed || RegOpenKeyExW(HKEY_LOCAL_MACHINE, kComputeSystemsKey, 0, KEY_READ, m_systems.put()) != ERROR_SUCCESS) return;
        m_watching = !Missing();
    }
    // False: Windows has no key for this VM, so the caller looks at the list of VMs instead.
    [[nodiscard]] bool watching() const { return m_watching; }

    bool Gone() {
        if (!m_watching) return false;
        // Asked for before the look, so that no change is missed.
        if (!m_armed) m_armed = RegNotifyChangeKeyValue(m_systems.get(), FALSE, REG_NOTIFY_CHANGE_NAME, m_changed.get(), TRUE) == ERROR_SUCCESS;
        return Missing();
    }
    // Waits until the VM is gone (true), `stop` is set (it may be null) or `ms` pass.
    bool Wait(HANDLE stop, DWORD ms) {
        const HANDLE events[] = {m_changed.get(), stop};
        const ULONGLONG deadline = GetTickCount64() + ms;
        for (;;) {
            if (Gone()) return true;
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) return false;
            if (WaitForMultipleObjects(stop ? 2 : 1, events, FALSE, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) return Gone();
            m_armed = false;  // some VM came or went
        }
    }

private:
    [[nodiscard]] bool Missing() const {
        RegKey system;
        const LSTATUS r = RegOpenKeyExW(m_systems.get(), m_name.c_str(), 0, KEY_QUERY_VALUE, system.put());
        return r == ERROR_FILE_NOT_FOUND || r == ERROR_KEY_DELETED;
    }
    std::wstring m_name;
    KernelHandle m_changed;
    RegKey m_systems;  // closed first: that ends a notification still asked for
    bool m_watching = false, m_armed = false;
};

// Tells when a VM may have come. HCS has no notification for that, but it writes a VM's keys (see
// kComputeSystemsKey) while it makes it: the first one within milliseconds, when its list has the VM
// already, the last ones after the VM's memory process started, which is what a standard user looks
// for. The service's own key stays across restarts of Windows; the ones below it are made anew.
class VmListWatch {
public:
    VmListWatch() : m_changed(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    // Before each look at the VMs, so that one made meanwhile is not missed.
    void Arm() {
        if (m_armed || !m_changed) return;
        if (!m_service && RegOpenKeyExW(HKEY_LOCAL_MACHINE, kComputeServiceKey, 0, KEY_NOTIFY, m_service.put()) != ERROR_SUCCESS) return;
        m_armed = RegNotifyChangeKeyValue(m_service.get(), TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET, m_changed.get(),
                                          TRUE) == ERROR_SUCCESS;
    }
    // After a look that found nothing: until the next change, `stop`, or `limitMs`. Only without
    // the key (Virtual Machine Platform is off) the look is repeated every kVmLookupMs.
    void Wait(HANDLE stop, DWORD limitMs = INFINITE) {
        const HANDLE events[] = {stop, m_changed.get()};
        const DWORD wait = WaitForMultipleObjects(m_armed ? 2 : 1, events, FALSE, m_armed ? limitMs : std::min(limitMs, kVmLookupMs));
        if (wait == WAIT_OBJECT_0 + 1) m_armed = false;
    }

private:
    KernelHandle m_changed;
    RegKey m_service;  // closed first: that ends a notification still asked for
    bool m_armed = false;
};

// Signals `event` when the compute system ends (HCS notification) and can end it. For StopVm only: it
// holds the VM open (see VmGoneWatch). Without access to the system watching() is false.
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
        SetEvent(static_cast<VmExitWatch*>(context)->m_event);
    }
    HCS_SYSTEM m_system = nullptr;
    HANDLE m_event;
};

std::mutex g_servedLock;
GUID g_servedVm{};  // WSA's VM as Serve found it last

// What Hyper-V's worker process says about the end of a VM (or a reset, a crash of its kernel).
struct VmEvent {
    unsigned id;
    const char* text;
};
constexpr VmEvent kVmEvents[] = {
    {18502, "turned off"},
    {18504, "shut down by Windows"},
    {18508, "shut down by Android"},
    {18512, "reset by Windows"},
    {18514, "reset by Android"},
    {18560, "reset after a triple fault"},
    {18590, "Android's kernel crashed"},
    {18602, "Android's kernel crashed, with a dump"},
    {18604, "Android's kernel crashed, without a dump"},
};

DWORD WINAPI OnVmEvent(EVT_SUBSCRIBE_NOTIFY_ACTION action, void*, EVT_HANDLE event) {
    if (action != EvtSubscribeActionDeliver) return ERROR_SUCCESS;
    DWORD needed = 0, properties = 0;
    EvtRender(nullptr, event, EvtRenderEventXml, 0, nullptr, &needed, &properties);
    if (needed == 0 || needed > (64u << 10)) return ERROR_SUCCESS;
    std::wstring xml(needed / sizeof(wchar_t), L'\0');
    if (!EvtRender(nullptr, event, EvtRenderEventXml, needed, xml.data(), &needed, &properties)) return ERROR_SUCCESS;
    const auto element = [&xml](std::wstring_view open, std::wstring_view close) -> std::wstring {
        const std::size_t at = xml.find(open);
        const std::size_t end = at == std::wstring::npos ? at : xml.find(close, at);
        return end == std::wstring::npos ? std::wstring() : xml.substr(at + open.size(), end - at - open.size());
    };
    GUID served{};
    {
        const std::scoped_lock guard(g_servedLock);
        served = g_servedVm;
    }
    if (_wcsicmp(element(L"<VmId>", L"</VmId>").c_str(), BareGuid(served).c_str()) != 0) return ERROR_SUCCESS;  // another VM
    const unsigned long id = std::wcstoul(element(L"<EventID>", L"</EventID>").c_str(), nullptr, 10);
    const auto known = std::ranges::find(kVmEvents, id, &VmEvent::id);
    // After the VM's name and id come the codes a crashed kernel left.
    std::wstring codes;
    const std::wstring rest = element(L"</VmId>", L"</VmlEventLog>");
    for (std::size_t at = 0; at < rest.size();) {
        const std::size_t close = rest.find(L'>', at);
        if (close == std::wstring::npos) break;
        const std::size_t next = std::min(rest.find(L'<', close), rest.size());
        if (next > close + 1) codes += (codes.empty() ? L", " : L" ") + rest.substr(close + 1, next - close - 1);
        at = next;
    }
    Bt::Log("host: WSA VM {} {} (Hyper-V event {}{})", GuidText(served), known != std::end(kVmEvents) ? known->text : "ended", id, Utf8(codes));
    return ERROR_SUCCESS;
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
           std::stop_token stop, const std::function<void(bool)>& vmChanged) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(stop, [event = stopEvent.get()] { SetEvent(event); });
    VmListWatch vms;
    bool waitingLogged = false;
    while (!stop.stop_requested()) {
        vms.Arm();
        const auto vm = FindWsaVm();
        if (!vm) {
            if (!waitingLogged) Bt::Log("host: waiting for WSA to start ({})", peerName);
            waitingLogged = true;
            vms.Wait(stopEvent.get());
            continue;
        }
        const bool seenStarting = std::exchange(waitingLogged, false);
        VmGoneWatch watch(vm->id);
        {
            const std::scoped_lock guard(g_servedLock);
            g_servedVm = vm->id;
        }
        Bt::Log("host: WSA VM {} ({}), connecting to vsock port 0x{:08X}", GuidText(vm->id), vm->name, port);
        if (seenStarting && vmChanged) vmChanged(true);
        NotifyHostChanged();  // Android is up (the window and the icon show it)

        bool foreignLogged = false;
        while (!stop.stop_requested() && !watch.Gone()) {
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
                if (watch.Wait(stopEvent.get(), spent < pace ? static_cast<DWORD>(pace - spent) : 0)) break;
                if (!watch.watching()) {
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
            VmEnded(vm->id);
        }
        if (vmChanged) vmChanged(false);
        NotifyHostChanged();
    }
    WSACleanup();
}

VmEndLog::VmEndLog() {
    std::wstring query = L"*[System[";
    for (const VmEvent& event : kVmEvents) query += (query.ends_with(L'[') ? L"EventID=" : L" or EventID=") + std::to_wstring(event.id);
    query += L"]]";
    m_subscription = EvtSubscribe(nullptr, nullptr, L"Microsoft-Windows-Hyper-V-Worker-Admin", query.c_str(), nullptr, nullptr, &OnVmEvent,
                                  EvtSubscribeToFutureEvents);
}

VmEndLog::~VmEndLog() {
    if (m_subscription) EvtClose(m_subscription);  // waits for a callback that runs
}

void SetVmEndedHandler(std::function<void()> handler) {
    const std::scoped_lock guard(g_endedLock);
    g_vmEnded = std::move(handler);
}

bool WaitForVm(std::stop_token stop) {
    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stopEvent) return false;
    const std::stop_callback onStop(stop, [event = stopEvent.get()] { SetEvent(event); });
    VmListWatch vms;
    while (!stop.stop_requested()) {
        vms.Arm();
        if (FindWsaVm()) return true;
        vms.Wait(stopEvent.get());
    }
    return false;
}

std::uintptr_t ConnectOnce(const GUID& vm, std::uint32_t port) { return static_cast<std::uintptr_t>(Connect(vm, port)); }

std::uintptr_t ConnectWhenReady(std::uint32_t port, std::stop_token stop, unsigned limitMs, const std::function<void()>& start) {
    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(stop, [event = stopEvent.get()] { SetEvent(event); });
    const ULONGLONG deadline = GetTickCount64() + limitMs;
    VmListWatch vms;
    bool told = false;
    for (ULONGLONG now = GetTickCount64(); !stop.stop_requested() && now < deadline; now = GetTickCount64()) {
        vms.Arm();
        const auto vm = FindWsaVm();
        if (!vm) {
            if (!told && start) start();
            told = true;
            now = GetTickCount64();  // `start` may have taken a while
            if (now < deadline) vms.Wait(stopEvent.get(), static_cast<DWORD>(deadline - now));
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

VmStop StopVm(const std::function<void()>& request, unsigned graceMs, const std::function<void()>& endPrograms) {
    constexpr DWORD kWithoutProgramsMs = 5000;  // Android needs 1 to 3 s to shut down without WSA
    const auto vm = FindWsaVm();
    if (!vm) return VmStop::NotRunning;
    const KernelHandle exited(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!exited) return VmStop::Failed;
    VmExitWatch watch(vm->id, exited.get());
    if (!watch.watching()) {
        // A standard user: Android is asked to shut down and the registry tells when the VM ends;
        // such a user cannot cut a VM off, but Windows ends one that WSA's programs left behind.
        VmGoneWatch gone(vm->id);
        request();
        if (gone.Wait(nullptr, graceMs)) return VmStop::ShutDown;
        endPrograms();
        return gone.Wait(nullptr, 2 * kWithoutProgramsMs) ? VmStop::Terminated : VmStop::Failed;
    }
    request();
    if (WaitForSingleObject(exited.get(), graceMs) == WAIT_OBJECT_0) return VmStop::ShutDown;
    // WsaClient takes a VM cut off under it for a crash and starts WSA again: its programs go first.
    endPrograms();
    if (WaitForSingleObject(exited.get(), kWithoutProgramsMs) == WAIT_OBJECT_0) return VmStop::Terminated;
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
