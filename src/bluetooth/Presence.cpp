// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "bluetooth/Presence.h"
#include "bluetooth/Log.h"
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <algorithm>
#include <cwctype>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string_view>

namespace WN::Bt {
using namespace winrt::Windows::Devices::Enumeration;
using winrt::Windows::Devices::Bluetooth::BluetoothDevice;

namespace {

constexpr wchar_t kAddress[] = L"System.Devices.Aep.DeviceAddress";
constexpr wchar_t kConnected[] = L"System.Devices.Aep.IsConnected";
constexpr wchar_t kMajor[] = L"System.Devices.Aep.Bluetooth.Cod.Major";
constexpr wchar_t kAudio[] = L"System.Devices.Aep.Bluetooth.Cod.Services.Audio";
constexpr std::uint16_t kMajorAudioVideo = 0x04;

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

struct Presence::Impl {
    ChangedFn onChanged;
    std::mutex lock;               // Start / Stop
    std::shared_mutex delivering;  // held by callbacks: Stop waits for the ones in flight
    bool running = false;
    DeviceWatcher watcher{nullptr};
    winrt::event_token added{}, updated{}, removed{}, completed{};
    mutable std::mutex devicesLock;
    std::map<winrt::hstring, DeviceInformation> devices;  // by ID, updated in place
    std::vector<std::uint64_t> connected;                  // the last set reported
    bool enumerated = false;                               // the first full list is in

    std::vector<std::uint64_t> Compute() const {
        std::vector<std::uint64_t> set;
        for (const auto& [id, info] : devices) {
            if (!Property<bool>(info, kConnected).value_or(false)) continue;
            const bool audio = (Property<std::uint16_t>(info, kMajor).value_or(0) & 0x1F) == kMajorAudioVideo ||
                               Property<bool>(info, kAudio).value_or(false);
            if (!audio) continue;
            const auto text = Property<winrt::hstring>(info, kAddress);
            if (const std::uint64_t address = text ? ParseAddress(*text) : 0) set.push_back(address);
        }
        std::sort(set.begin(), set.end());
        return set;
    }

    // Called with devicesLock held; reports outside it.
    void Changed(std::unique_lock<std::mutex>& devicesGuard) {
        if (!enumerated) return;
        std::vector<std::uint64_t> now = Compute();
        if (now == connected) return;
        connected = now;
        devicesGuard.unlock();
        onChanged(now);
    }
};

Presence::Presence(ChangedFn onChanged) : m_impl(std::make_shared<Impl>()) { m_impl->onChanged = std::move(onChanged); }

Presence::~Presence() { Stop(); }

std::vector<std::uint64_t> Presence::Connected() const {
    const std::lock_guard devices(m_impl->devicesLock);
    return m_impl->connected;
}

void Presence::Start() {
    std::lock_guard guard(m_impl->lock);
    if (m_impl->running) return;
    try {
        const std::vector<winrt::hstring> properties{kAddress, kConnected, kMajor, kAudio};
        m_impl->watcher = DeviceInformation::CreateWatcher(BluetoothDevice::GetDeviceSelectorFromPairingState(true), properties,
                                                           DeviceInformationKind::AssociationEndpoint);
        const std::weak_ptr<Impl> weak = m_impl;
        m_impl->added = m_impl->watcher.Added([weak](const DeviceWatcher&, const DeviceInformation& info) {
            const auto self = weak.lock();
            if (!self) return;
            const std::shared_lock running(self->delivering);
            if (!self->running) return;
            std::unique_lock devices(self->devicesLock);
            self->devices.insert_or_assign(info.Id(), info);
            self->Changed(devices);
        });
        m_impl->updated = m_impl->watcher.Updated([weak](const DeviceWatcher&, const DeviceInformationUpdate& update) {
            const auto self = weak.lock();
            if (!self) return;
            const std::shared_lock running(self->delivering);
            if (!self->running) return;
            std::unique_lock devices(self->devicesLock);
            const auto it = self->devices.find(update.Id());
            if (it == self->devices.end()) return;
            it->second.Update(update);
            self->Changed(devices);
        });
        m_impl->removed = m_impl->watcher.Removed([weak](const DeviceWatcher&, const DeviceInformationUpdate& update) {
            const auto self = weak.lock();
            if (!self) return;
            const std::shared_lock running(self->delivering);
            if (!self->running) return;
            std::unique_lock devices(self->devicesLock);
            self->devices.erase(update.Id());
            self->Changed(devices);
        });
        m_impl->completed = m_impl->watcher.EnumerationCompleted([weak](const DeviceWatcher&, const auto&) {
            const auto self = weak.lock();
            if (!self) return;
            const std::shared_lock running(self->delivering);
            if (!self->running) return;
            std::unique_lock devices(self->devicesLock);
            self->enumerated = true;
            self->connected.clear();
            std::vector<std::uint64_t> now = self->Compute();
            self->connected = now;
            devices.unlock();
            self->onChanged(now);
        });
        {
            std::unique_lock delivering(m_impl->delivering);
            m_impl->running = true;
        }
        m_impl->watcher.Start();
    } catch (const winrt::hresult_error& e) {
        {
            std::unique_lock delivering(m_impl->delivering);
            m_impl->running = false;
        }
        m_impl->watcher = nullptr;
        Log("presence: cannot watch Windows' connections: 0x{:08X} {}", static_cast<unsigned>(e.code()), winrt::to_string(e.message()));
    }
}

void Presence::Stop() {
    std::lock_guard guard(m_impl->lock);
    if (!m_impl->running) return;
    {
        std::unique_lock delivering(m_impl->delivering);  // nothing is reported after this
        m_impl->running = false;
    }
    try {
        m_impl->watcher.Added(m_impl->added);
        m_impl->watcher.Updated(m_impl->updated);
        m_impl->watcher.Removed(m_impl->removed);
        m_impl->watcher.EnumerationCompleted(m_impl->completed);
        const auto status = m_impl->watcher.Status();
        if (status == DeviceWatcherStatus::Started || status == DeviceWatcherStatus::EnumerationCompleted) m_impl->watcher.Stop();
    } catch (const winrt::hresult_error&) {
    }
    m_impl->watcher = nullptr;
    const std::lock_guard devices(m_impl->devicesLock);
    m_impl->devices.clear();
    m_impl->connected.clear();
    m_impl->enumerated = false;
}

}  // namespace WN::Bt
