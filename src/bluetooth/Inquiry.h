// WSA-Next © 2026 Marek Wesołowski - wesmar
// Classic (BR/EDR) discovery through Windows: a device watcher on Bluetooth association
// endpoints that makes the adapter run an inquiry, and also lists the devices already paired with
// Windows that are in reach (connected or seen). Android gets them as inquiry results.
#pragma once
#include "bluetooth/LatestTask.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace WN::Bt {

struct ClassicDevice {
    std::uint64_t address = 0;
    std::uint32_t classOfDevice = 0;
    std::int8_t rssi = -70;  // Windows does not always know it
    std::string name;        // UTF-8
    bool paired = false;
};

class Inquiry {
public:
    using FoundFn = std::function<void(const ClassicDevice&)>;
    explicit Inquiry(FoundFn onFound);
    ~Inquiry();
    Inquiry(const Inquiry&) = delete;
    Inquiry& operator=(const Inquiry&) = delete;

    // Both return at once, whatever Windows takes for it. No device is reported after Stop.
    void Start();
    void Stop();

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
    LatestTask m_worker;  // last: its thread ends before the rest goes away
};

}  // namespace WN::Bt
