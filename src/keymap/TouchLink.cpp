// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include "keymap/TouchLink.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "support/Handle.h"
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace WN::Keymap {

struct TouchLink::State {
    std::mutex lock;
    std::deque<std::vector<std::uint8_t>> queue;  // whole messages, oldest first
    KernelHandle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    KernelHandle ready{CreateEventW(nullptr, TRUE, FALSE, nullptr)};  // set while connected
    std::atomic<bool> connected{false};
    std::uint32_t version = 0;  // the daemon's protocol; under `lock`
    std::string target;         // the app in front; under `lock`

    void Push(std::vector<std::uint8_t> message) {
        {
            const std::lock_guard guard(lock);
            if (!connected) return;
            PushLocked(std::move(message));
        }
        SetEvent(wake.get());
    }

    void PushLocked(std::vector<std::uint8_t> message) {
        // Android reads as fast as it comes; a queue this long means the connection is stuck.
        if (queue.size() >= 512) queue.pop_front();
        queue.push_back(std::move(message));
    }
};

namespace {

bool SendAll(SOCKET s, const void* src, std::size_t size) {
    const auto* in = static_cast<const char*>(src);
    std::size_t done = 0;
    while (done < size) {
        const int n = ::send(s, in + done, static_cast<int>(size - done), 0);
        if (n <= 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
}

bool RecvExact(SOCKET s, void* dst, std::size_t size) {
    auto* out = static_cast<char*>(dst);
    std::size_t done = 0;
    while (done < size) {
        const int n = recv(s, out + done, static_cast<int>(size - done), 0);
        if (n <= 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
}

std::vector<std::uint8_t> Message(std::uint8_t op, std::uint8_t count, const void* payload, std::size_t length) {
    Touch::Frame frame;
    frame.op = op;
    frame.count = count;
    frame.length = static_cast<std::uint16_t>(length);
    std::vector<std::uint8_t> message(sizeof frame + length);
    std::memcpy(message.data(), &frame, sizeof frame);
    if (length) std::memcpy(message.data() + sizeof frame, payload, length);
    return message;
}

std::vector<std::uint8_t> TargetMessage(const std::string& package) {
    return Message(Touch::kOpTarget, 0, package.data(), package.size());
}

void RunSession(TouchLink::State& state, SOCKET s, std::stop_token stop) {
    const std::uint32_t version = Touch::kVersion;
    const auto hello = Message(Touch::kOpHello, 0, &version, sizeof version);
    Touch::Frame answer;
    Touch::HelloAnswer info;
    if (!SendAll(s, hello.data(), hello.size()) || !RecvExact(s, &answer, sizeof answer) || answer.magic != Touch::kMagic ||
        answer.op != Touch::kOpHello || answer.length < sizeof info || !RecvExact(s, &info, sizeof info)) {
        Bt::Log("keymapper: Android's touchscreen did not answer");
        return;
    }
    for (std::uint16_t rest = static_cast<std::uint16_t>(answer.length - sizeof info); rest; --rest) {
        char skipped;
        if (!RecvExact(s, &skipped, 1)) return;
    }
    Bt::Log("keymapper: Android's touchscreen is ready (protocol {}, {} fingers)", info.version, info.slots);

    // Android sends nothing more: a read that ends tells that it went away. Our own end of the
    // session cancels the read (a Hyper-V socket's shutdown alone does not end it).
    const KernelHandle closed(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const KernelHandle stopped(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(stop, [event = stopped.get()] { SetEvent(event); });
    std::jthread reader([s, event = closed.get()] {
        char buffer[64];
        while (recv(s, buffer, sizeof buffer, 0) > 0) {
        }
        SetEvent(event);
    });
    {
        const std::lock_guard guard(state.lock);
        state.queue.clear();
        state.version = info.version;
        if (info.version >= 2 && !state.target.empty()) state.PushLocked(TargetMessage(state.target));
        state.connected = true;
    }
    SetEvent(state.ready.get());
    SetEvent(state.wake.get());
    for (;;) {
        const HANDLE events[] = {state.wake.get(), closed.get(), stopped.get()};
        if (WaitForMultipleObjects(3, events, FALSE, INFINITE) != WAIT_OBJECT_0) break;
        std::deque<std::vector<std::uint8_t>> batch;
        {
            const std::lock_guard guard(state.lock);
            batch.swap(state.queue);
        }
        bool sent = true;
        for (const auto& message : batch) {
            if (!(sent = SendAll(s, message.data(), message.size()))) break;
        }
        if (!sent) break;
    }
    ResetEvent(state.ready.get());
    {
        const std::lock_guard guard(state.lock);
        state.connected = false;
        state.queue.clear();
    }
    shutdown(s, SD_BOTH);
    CancelIoEx(reinterpret_cast<HANDLE>(s), nullptr);
    reader.join();
    Bt::Log("keymapper: Android's touchscreen disconnected");
}

}  // namespace

TouchLink::TouchLink() : m_state(std::make_shared<State>()) {
    m_thread = std::jthread([state = m_state](std::stop_token stop) {
        Guest::Serve(
            Touch::kPort, "Android touchscreen (keymapper)",
            [state](std::uintptr_t socket, std::stop_token session) { RunSession(*state, static_cast<SOCKET>(socket), session); }, stop);
    });
}

TouchLink::~TouchLink() {
    m_thread.request_stop();
    if (m_thread.joinable()) m_thread.join();
}

void TouchLink::Send(std::span<const Touch::Contact> contacts) {
    // Android takes at most kSlots contacts a message; a frame with more (a finger lifted and down
    // again in one frame, Mapper::Frame) goes in order, in more messages.
    while (!contacts.empty()) {
        const auto part = contacts.first(std::min<std::size_t>(contacts.size(), Touch::kSlots));
        m_state->Push(Message(Touch::kOpContacts, static_cast<std::uint8_t>(part.size()), part.data(), part.size_bytes()));
        contacts = contacts.subspan(part.size());
    }
}

void TouchLink::ReleaseAll() { m_state->Push(Message(Touch::kOpRelease, 0, nullptr, 0)); }

void TouchLink::SetTarget(std::wstring_view package) {
    // A package name is ASCII (letters, digits, '_', '.'); anything else is no Android app's window.
    std::string name;
    for (const wchar_t c : package) {
        if (c >= 0x80) return;
        name += static_cast<char>(c);
    }
    if (name.empty() || name.size() > Touch::kMaxPackage) return;
    State& state = *m_state;
    {
        const std::lock_guard guard(state.lock);
        if (name == state.target) return;
        state.target = std::move(name);
        if (!state.connected || state.version < 2) return;
        state.PushLocked(TargetMessage(state.target));
    }
    SetEvent(state.wake.get());
}

bool TouchLink::Connected() const noexcept { return m_state->connected; }

void* TouchLink::ConnectedEvent() const noexcept { return m_state->ready.get(); }

}  // namespace WN::Keymap
