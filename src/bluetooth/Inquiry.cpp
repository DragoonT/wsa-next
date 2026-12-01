// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "bluetooth/Inquiry.h"
#include "bluetooth/Log.h"
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <algorithm>
#include <cwctype>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <vector>

namespace WN::Bt {
using namespace winrt::Windows::Devices::Enumeration;
using winrt::Windows::Devices::Bluetooth::BluetoothDevice;
using winrt::Windows::Foundation::IInspectable;

namespace {

constexpr wchar_t kAddress[] = L"System.Devices.Aep.DeviceAddress";
constexpr wchar_t kConnected[] = L"System.Devices.Aep.IsConnected";
constexpr wchar_t kPresent[] = L"System.Devices.Aep.IsPresent";
constexpr wchar_t kSignal[] = L"System.Devices.Aep.SignalStrength";
constexpr wchar_t kMajor[] = L"System.Devices.Aep.Bluetooth.Cod.Major";
constexpr wchar_t kMinor[] = L"System.Devices.Aep.Bluetooth.Cod.Minor";
// The service class bits of the class of device, by bit position.
constexpr std::pair<int, const wchar_t*> kServices[] = {
    {13, L"System.Devices.Aep.Bluetooth.Cod.Services.LimitedDiscovery"}, {16, L"System.Devices.Aep.Bluetooth.Cod.Services.Positioning"},
    {17, L"System.Devices.Aep.Bluetooth.Cod.Services.Networking"},       {18, L"System.Devices.Aep.Bluetooth.Cod.Services.Rendering"},
    {19, L"System.Devices.Aep.Bluetooth.Cod.Services.Capturing"},        {20, L"System.Devices.Aep.Bluetooth.Cod.Services.ObjectXfer"},
    {21, L"System.Devices.Aep.Bluetooth.Cod.Services.Audio"},            {22, L"System.Devices.Aep.Bluetooth.Cod.Services.Telephony"},
    {23, L"System.Devices.Aep.Bluetooth.Cod.Services.Information"},
};

// "24:d3:37:65:60:a3" -> 0x24D3376560A3 (0 when it is not an address).
std::uint64_t ParseAddress(std::wstring_view text) {
    std::uint64_t value = 0;
    int digits = 0;
    for (const wchar_t c : text) {
        if (c == L':' || c == L'-') continue;
        if (!std::iswxdigit(c)) return 0;
        value = (value << 4) | static_cast<std::uint64_t>(c <= L'9' ? c - L'0' : (std::towlower(c) - L'a' + 10));
        ++digits;
    }
    return digits == 12 ? value : 0;
}

template <class T>
std::optional<T> Property(const DeviceInformation& info, const wchar_t* name) {
    const auto value = info.Properties().TryLookup(name);
    if (!value) return std::nullopt;
    if (const auto typed = value.try_as<winrt::Windows::Foundation::IReference<T>>()) return typed.Value();
    return std::nullopt;
}

}  // namespace

struct Inquiry::Impl {
    FoundFn onFound;
    std::mutex lock;               // Start / Stop
    std::shared_mutex delivering;  // held by callbacks: Stop waits for the ones in flight
    bool running = false;
    DeviceWatcher watcher{nullptr};
    winrt::event_token added{}, updated{}, removed{};
    std::mutex devicesLock;
    std::map<winrt::hstring, DeviceInformation> devices;  // by ID, updated in place

    void Report(const DeviceInformation& info) {
        const auto addressText = Property<winrt::hstring>(info, kAddress);
        const std::uint64_t address = addressText ? ParseAddress(*addressText) : 0;
        if (!address) return;
        const bool paired = info.Pairing().IsPaired();
        const bool connected = Property<bool>(info, kConnected).value_or(false);
        const bool present = Property<bool>(info, kPresent).value_or(false);
        const auto signal = Property<std::int32_t>(info, kSignal);
        // A device paired with Windows is listed whether or not it is in reach; Android sees only
        // the ones Windows reaches (connected, or found by this inquiry).
        if (paired && !connected && !present && !signal) {
            Log("inquiry: {:012X} \"{}\" is paired with Windows but not in reach", address, winrt::to_string(info.Name()));
            return;
        }
        ClassicDevice device;
        device.address = address;
        device.paired = paired;
        device.classOfDevice = (static_cast<std::uint32_t>(Property<std::uint16_t>(info, kMajor).value_or(0) & 0x1F) << 8) |
                               (static_cast<std::uint32_t>(Property<std::uint16_t>(info, kMinor).value_or(0) & 0x3F) << 2);
        for (const auto& [bit, name] : kServices)
            if (Property<bool>(info, name).value_or(false)) device.classOfDevice |= 1u << bit;
        if (signal) device.rssi = static_cast<std::int8_t>(std::clamp(*signal, -127, 20));
        device.name = winrt::to_string(info.Name());
        onFound(device);
    }
};

Inquiry::Inquiry(FoundFn onFound) : m_impl(std::make_shared<Impl>()) { m_impl->onFound = std::move(onFound); }

Inquiry::~Inquiry() { Stop(); }

void Inquiry::Start() {
    std::lock_guard guard(m_impl->lock);
    if (m_impl->running) return;
    try {
        // Paired and unpaired classic devices; the unpaired selector makes Windows run an inquiry.
        const std::wstring selector = L"(" + std::wstring(BluetoothDevice::GetDeviceSelectorFromPairingState(true)) + L") OR (" +
                                      std::wstring(BluetoothDevice::GetDeviceSelectorFromPairingState(false)) + L")";
        std::vector<winrt::hstring> properties{kAddress, kConnected, kPresent, kSignal, kMajor, kMinor};
        for (const auto& [bit, name] : kServices) properties.emplace_back(name);
        m_impl->watcher = DeviceInformation::CreateWatcher(selector, properties, DeviceInformationKind::AssociationEndpoint);
        const std::weak_ptr<Impl> weak = m_impl;
        m_impl->added = m_impl->watcher.Added([weak](const DeviceWatcher&, const DeviceInformation& info) {
            const auto self = weak.lock();
            if (!self) return;
            const std::shared_lock running(self->delivering);
            if (!self->running) return;
            const std::lock_guard devices(self->devicesLock);
            self->devices.insert_or_assign(info.Id(), info);
            self->Report(info);
        });
        m_impl->updated = m_impl->watcher.Updated([weak](const DeviceWatcher&, const DeviceInformationUpdate& update) {
            const auto self = weak.lock();
            if (!self) return;
            const std::shared_lock running(self->delivering);
            if (!self->running) return;
            const std::lock_guard devices(self->devicesLock);
            const auto it = self->devices.find(update.Id());
            if (it == self->devices.end()) return;
            it->second.Update(update);
            self->Report(it->second);
        });
        m_impl->removed = m_impl->watcher.Removed([weak](const DeviceWatcher&, const DeviceInformationUpdate& update) {
            const auto self = weak.lock();
            if (!self) return;
            const std::shared_lock running(self->delivering);
            if (!self->running) return;
            const std::lock_guard devices(self->devicesLock);
            self->devices.erase(update.Id());
        });
        {
            std::unique_lock delivering(m_impl->delivering);
            m_impl->running = true;
        }
        m_impl->watcher.Start();
        Log("inquiry: started");
    } catch (const winrt::hresult_error& e) {
        {
            std::unique_lock delivering(m_impl->delivering);
            m_impl->running = false;
        }
        m_impl->watcher = nullptr;
        Log("inquiry: cannot start: 0x{:08X} {}", static_cast<unsigned>(e.code()), winrt::to_string(e.message()));
    }
}

void Inquiry::Stop() {
    std::lock_guard guard(m_impl->lock);
    if (!m_impl->running) return;
    {
        std::unique_lock delivering(m_impl->delivering);  // no device is reported after this
        m_impl->running = false;
    }
    {
        const std::lock_guard devices(m_impl->devicesLock);
        m_impl->devices.clear();
    }
    try {
        m_impl->watcher.Added(m_impl->added);
        m_impl->watcher.Updated(m_impl->updated);
        m_impl->watcher.Removed(m_impl->removed);
        const auto status = m_impl->watcher.Status();
        if (status == DeviceWatcherStatus::Started || status == DeviceWatcherStatus::EnumerationCompleted) m_impl->watcher.Stop();
    } catch (const winrt::hresult_error&) {
    }
    m_impl->watcher = nullptr;
    Log("inquiry: stopped");
}

}  // namespace WN::Bt
