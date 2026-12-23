// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "bluetooth/Scanner.h"
#include "bluetooth/Log.h"
#include "bluetooth/Hci.h"
#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <algorithm>
#include <chrono>
#include <mutex>
#include <shared_mutex>

#pragma comment(lib, "windowsapp.lib")

namespace WN::Bt {
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::Advertisement;

namespace {

std::uint8_t EventType(BluetoothLEAdvertisementReceivedEventArgs const& a) {
    switch (a.AdvertisementType()) {
    case BluetoothLEAdvertisementType::ConnectableUndirected: return Hci::kAdvInd;
    case BluetoothLEAdvertisementType::ConnectableDirected: return Hci::kAdvDirectInd;
    case BluetoothLEAdvertisementType::ScannableUndirected: return Hci::kAdvScanInd;
    case BluetoothLEAdvertisementType::NonConnectableUndirected: return Hci::kAdvNonconnInd;
    case BluetoothLEAdvertisementType::ScanResponse: return Hci::kScanRsp;
    default:  // extended advertising, reported as the closest legacy type
        return a.IsConnectable() ? Hci::kAdvInd : a.IsScannable() ? Hci::kAdvScanInd : Hci::kAdvNonconnInd;
    }
}

// WinRT hands out the parsed AD structures; HCI wants them as sent: length, type, value.
// Legacy reports carry at most 31 bytes, so whole structures that do not fit are dropped.
std::vector<std::uint8_t> AdvertisingData(BluetoothLEAdvertisement const& advertisement) {
    std::vector<std::uint8_t> out;
    for (auto const& section : advertisement.DataSections()) {
        const auto buffer = section.Data();
        const std::uint32_t length = buffer.Length();
        if (length > 29 || out.size() + 2 + length > 31) continue;
        out.push_back(static_cast<std::uint8_t>(length + 1));
        out.push_back(section.DataType());
        out.insert(out.end(), buffer.data(), buffer.data() + length);
    }
    return out;
}

}  // namespace

struct Scanner::Impl {
    ReportFn onReport;
    std::shared_mutex delivering;  // held by callbacks: Stop waits for the ones in flight
    bool open = false;             // under delivering: Android scans
    // The worker's own.
    BluetoothLEAdvertisementWatcher watcher{nullptr};
    winrt::event_token received{};
    bool active = false;

    void Begin(const std::weak_ptr<Impl>& weak, bool wantActive);
    void Halt();
};

void Scanner::Impl::Begin(const std::weak_ptr<Impl>& weak, bool wantActive) {
    const auto since = std::chrono::steady_clock::now();
    try {
        // Stopped and started again before the worker got to it: the scan goes on, unless Windows
        // ended it (its radio was off) or the other kind is wanted.
        if (watcher && active == wantActive && watcher.Status() == BluetoothLEAdvertisementWatcherStatus::Started) return;
        Halt();
        watcher = BluetoothLEAdvertisementWatcher();
        watcher.ScanningMode(wantActive ? BluetoothLEScanningMode::Active : BluetoothLEScanningMode::Passive);
        received = watcher.Received([weak](auto const&, BluetoothLEAdvertisementReceivedEventArgs const& a) {
            const auto self = weak.lock();
            if (!self) return;
            Advertisement report;
            report.address = a.BluetoothAddress();
            report.randomAddress = a.BluetoothAddressType() == BluetoothAddressType::Random;
            report.eventType = EventType(a);
            report.rssi = static_cast<std::int8_t>(std::clamp<int>(a.RawSignalStrengthInDBm(), -127, 20));
            report.data = AdvertisingData(a.Advertisement());
            const std::shared_lock guard(self->delivering);
            if (self->open) self->onReport(report);
        });
        active = wantActive;
        watcher.Start();
        Log("scan: started ({}){}", active ? "active" : "passive", Slow(since));
    } catch (winrt::hresult_error const& e) {
        watcher = nullptr;
        Log("scan: cannot start: 0x{:08X} {}", static_cast<unsigned>(e.code()), winrt::to_string(e.message()));
    }
}

void Scanner::Impl::Halt() {
    if (!watcher) return;
    const auto since = std::chrono::steady_clock::now();
    try {
        watcher.Received(received);
        watcher.Stop();
    } catch (winrt::hresult_error const&) {
    }
    watcher = nullptr;
    Log("scan: stopped{}", Slow(since));
}

Scanner::Scanner(ReportFn onReport) : m_impl(std::make_shared<Impl>()) { m_impl->onReport = std::move(onReport); }

Scanner::~Scanner() { Stop(); }

void Scanner::Start(bool active) {
    {
        const std::unique_lock delivering(m_impl->delivering);
        m_impl->open = true;
    }
    m_worker.Post([impl = m_impl, active] { impl->Begin(impl, active); });
}

void Scanner::Stop() {
    {
        const std::unique_lock delivering(m_impl->delivering);  // no report is delivered after this
        m_impl->open = false;
    }
    m_worker.Post([impl = m_impl] { impl->Halt(); });
}

std::uint64_t Scanner::AdapterAddress() {
    try {
        const auto adapter = BluetoothAdapter::GetDefaultAsync().get();
        return adapter ? adapter.BluetoothAddress() : 0;
    } catch (winrt::hresult_error const&) {
        return 0;
    }
}

}  // namespace WN::Bt
