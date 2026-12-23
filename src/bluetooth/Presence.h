// WSA-Next © 2026 Marek Wesołowski - wesmar
// The classic audio devices that Windows has connected (#12): a lasting device watcher on the
// Bluetooth association endpoints paired with Windows reports their set whenever a connection comes
// or goes (System.Devices.Aep.IsConnected), event-driven. The controller hands the set to Android,
// whose A2DP service counts the ones bonded with Android as connected, so that companion apps
// (Sennheiser Smart Control and the like) find their headphones; the audio stays with Windows.
#pragma once
#include "bluetooth/LatestTask.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace WN::Bt {

class Presence {
public:
    using ChangedFn = std::function<void(const std::vector<std::uint64_t>&)>;
    explicit Presence(ChangedFn onChanged);
    ~Presence();
    Presence(const Presence&) = delete;
    Presence& operator=(const Presence&) = delete;

    // Both return at once, whatever Windows takes for it. Nothing is reported after Stop.
    void Start();
    void Stop();
    // The addresses of the audio devices Windows has connected now, in ascending order.
    [[nodiscard]] std::vector<std::uint64_t> Connected() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
    LatestTask m_worker;  // last: its thread ends before the rest goes away
};

}  // namespace WN::Bt
