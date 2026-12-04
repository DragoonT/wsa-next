// WSA-Next © 2026 Marek Wesołowski - wesmar
// The keymapper's fingers: Hyper-V socket ("WSKM") to wsa-touch in Android, which plays them through
// a uinput touchscreen (keymap/TouchProtocol.h).
#pragma once
#include "keymap/TouchProtocol.h"
#include <atomic>
#include <memory>
#include <span>
#include <string_view>
#include <thread>

namespace WN::Keymap {

// Keeps the connection while WSA runs, from construction to destruction. Send and ReleaseAll may
// be called from any thread, also from low-level input hooks, which must not block: they queue the
// message and return at once; a thread of their own writes it. Nothing is queued while Android's
// touchscreen is not connected (fingers of a past connection mean nothing to the next one).
class TouchLink {
public:
    TouchLink();
    ~TouchLink();
    TouchLink(const TouchLink&) = delete;
    TouchLink& operator=(const TouchLink&) = delete;

    // These contacts as one input frame in Android.
    void Send(std::span<const Touch::Contact> contacts);
    // Lifts every finger.
    void ReleaseAll();
    // The Android app in front on Windows (its package): Android ties the touchscreen to the
    // display that shows it. Kept, and told again to each new connection; sent only when it changes.
    void SetTarget(std::wstring_view package);
    bool Connected() const noexcept;
    // A manual-reset event (HANDLE), signaled while Android's touchscreen is connected.
    void* ConnectedEvent() const noexcept;

    struct State;

private:
    std::shared_ptr<State> m_state;
    std::jthread m_thread;
};

}  // namespace WN::Keymap
