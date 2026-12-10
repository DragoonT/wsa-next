// WSA-Next © 2026 Marek Wesołowski - wesmar
// Bluetooth bridge: Android's HCI HAL in WSA <-> Hyper-V socket <-> emulated controller <-> WinRT.
#include <winsock2.h>
#include <Windows.h>
#include "bluetooth/Bridge.h"
#include "bluetooth/Log.h"
#include "bluetooth/Controller.h"
#include "bluetooth/H4.h"
#include "host/Guest.h"
#include "bluetooth/Scanner.h"
#include "support/Common.h"
#include "support/HostEvents.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace WN::Bt {
namespace {

// Signaled while Android's HAL is connected (shown by the window, which hears of the change).
class ConnectedSignal {
public:
    ConnectedSignal() : m_event(CreateEventW(nullptr, TRUE, FALSE, kConnectedEvent)) {
        if (m_event) SetEvent(m_event);
        NotifyHostChanged();
    }
    ~ConnectedSignal() {
        if (m_event) {
            ResetEvent(m_event);
            CloseHandle(m_event);
        }
        NotifyHostChanged();
    }
    ConnectedSignal(const ConnectedSignal&) = delete;
    ConnectedSignal& operator=(const ConnectedSignal&) = delete;

private:
    HANDLE m_event;
};

constexpr std::uint8_t kLeDirectedAdvertisingReport = 0x0B;
constexpr std::uint8_t kLeExtendedAdvertisingReport = 0x0D;
constexpr std::uint16_t kLeSetScanEnable = 0x200C;
constexpr std::uint16_t kLeSetExtendedScanEnable = 0x2042;
constexpr std::size_t kMaxQueuedReports = 128;
constexpr std::size_t kMaxQueuedBytes = 16u << 20;  // events and ACL data Android has not read yet

bool IsAdvertisingReport(Hci::PacketType type, std::span<const std::uint8_t> packet) {
    return type == Hci::PacketType::Event && packet.size() >= 3 && packet[0] == Hci::kEvtLeMeta &&
           (packet[2] == Hci::kLeAdvertisingReport || packet[2] == kLeDirectedAdvertisingReport || packet[2] == kLeExtendedAdvertisingReport);
}

// Command Complete of LE Set (Extended) Scan Enable: event, length, credits, opcode.
bool EndsScanCommand(Hci::PacketType type, std::span<const std::uint8_t> packet) {
    if (type != Hci::PacketType::Event || packet.size() < 5 || packet[0] != Hci::kEvtCommandComplete) return false;
    const auto opcode = static_cast<std::uint16_t>(packet[3] | packet[4] << 8);
    return opcode == kLeSetScanEnable || opcode == kLeSetExtendedScanEnable;
}

// Everything for Android goes out through one writer thread, so nothing that hands a packet over
// waits for Android to read. A WinRT callback that waited in send() held its device's delivery
// lock, the command that stops scanning waited for that lock, and Android's stack aborted on the
// HCI timeout of LE_SET_SCAN_ENABLE (10 s). Advertising reports are lossy in Bluetooth anyway:
// while Android is behind, at most kMaxQueuedReports wait and the oldest are dropped. Events,
// command answers and ACL data are never dropped and never wait behind reports; reports from
// before the answer to a scan (en|dis)able are dropped with it, as a controller sends none after.
class Outbox {
public:
    explicit Outbox(SOCKET socket) : m_socket(socket), m_writer([this] { Run(); }) {}
    ~Outbox() { Close(); }
    Outbox(const Outbox&) = delete;
    Outbox& operator=(const Outbox&) = delete;

    void Send(Hci::PacketType type, std::vector<std::uint8_t> packet) {
        const bool report = IsAdvertisingReport(type, packet);
        const bool scanAnswer = !report && EndsScanCommand(type, packet);
        std::vector<std::uint8_t> frame = H4Frame(type, packet);
        {
            const std::lock_guard guard(m_lock);
            if (m_closing || m_failed) return;
            if (report) {
                if (m_reports.size() >= kMaxQueuedReports) {
                    m_reports.pop_front();
                    if (m_dropped++ == 0) Log("hci: Android reads slower than advertising reports come, the oldest are dropped");
                }
                m_reports.push_back(std::move(frame));
            } else {
                if (scanAnswer) {
                    m_dropped += m_reports.size();
                    m_reports.clear();
                }
                if (m_bytes + frame.size() > kMaxQueuedBytes) {
                    // Android stopped reading altogether: a new connection is better than memory
                    // growing without end.
                    Log("hci: Android has not read {} MB, dropping the connection", kMaxQueuedBytes >> 20);
                    Fail();
                    return;
                }
                m_bytes += frame.size();
                m_urgent.push_back(std::move(frame));
            }
        }
        m_ready.notify_one();
    }

    // Ends the writer; a packet handed over later is dropped.
    void Close() {
        {
            const std::lock_guard guard(m_lock);
            m_closing = true;
        }
        m_ready.notify_one();
        Abort();
        if (m_writer.joinable()) m_writer.join();
    }

private:
    void Run() {
        std::unique_lock guard(m_lock);
        for (;;) {
            m_ready.wait(guard, [this] { return m_closing || m_failed || !m_urgent.empty() || !m_reports.empty(); });
            if (m_closing || m_failed) return;
            const bool urgent = !m_urgent.empty();
            auto& queue = urgent ? m_urgent : m_reports;
            std::vector<std::uint8_t> frame = std::move(queue.front());
            queue.pop_front();
            if (urgent) m_bytes -= frame.size();
            const std::uint64_t dropped = m_urgent.empty() && m_reports.empty() ? std::exchange(m_dropped, 0) : 0;
            guard.unlock();
            if (dropped) Log("hci: {} advertising reports dropped while Android was behind", dropped);
            const ULONGLONG started = GetTickCount64();
            bool written = true;
            for (std::size_t done = 0; written && done < frame.size();) {
                const int n = ::send(m_socket, reinterpret_cast<const char*>(frame.data() + done), static_cast<int>(frame.size() - done), 0);
                if (n <= 0) written = false;
                else done += static_cast<std::size_t>(n);
            }
            if (const ULONGLONG took = GetTickCount64() - started; took >= 1000)
                Log("hci: Android read nothing for {} ms", took);
            guard.lock();
            if (!written) {
                m_failed = true;
                return;
            }
        }
    }

    // Under m_lock.
    void Fail() {
        m_failed = true;
        m_urgent.clear();
        m_reports.clear();
        m_bytes = 0;
        Abort();
    }

    // A Hyper-V socket's shutdown only tells Android; cancelling its I/O ends a send that waits
    // (as Guest::Serve does for reads).
    void Abort() {
        shutdown(m_socket, SD_BOTH);
        CancelIoEx(reinterpret_cast<HANDLE>(m_socket), nullptr);
    }

    SOCKET m_socket;
    std::mutex m_lock;
    std::condition_variable m_ready;
    std::deque<std::vector<std::uint8_t>> m_urgent;   // events, command answers, ACL data
    std::deque<std::vector<std::uint8_t>> m_reports;  // advertising reports
    std::size_t m_bytes = 0;                          // in m_urgent
    std::uint64_t m_dropped = 0;                      // reports dropped since the queue was last empty
    bool m_closing = false;
    bool m_failed = false;
    std::thread m_writer;  // last: starts once everything above exists
};

// One connection of the Android HAL: H4 in, H4 out, until either side closes. Blocking reads;
// a stop request shuts the socket down (Guest::Serve), which ends them.
void RunSession(std::uintptr_t handle, std::uint64_t address, std::stop_token) {
    const ConnectedSignal connected;
    const auto socket = static_cast<SOCKET>(handle);
    Outbox outbox(socket);
    Controller controller([&outbox](Hci::PacketType type, std::vector<std::uint8_t> packet) { outbox.Send(type, std::move(packet)); }, address);
    H4Reader reader([&](Hci::PacketType type, std::span<const std::uint8_t> packet) {
        switch (type) {
        case Hci::PacketType::Command: {
            // Android's stack gives a command 2 s (some 10 s) before it aborts: a slow one is
            // worth a line, with the opcode, when looking for the next timeout.
            const ULONGLONG started = GetTickCount64();
            controller.OnCommand(packet);
            if (const ULONGLONG took = GetTickCount64() - started; took >= 200 && packet.size() >= 2)
                Log("hci: command 0x{:04X} took {} ms", packet[0] | packet[1] << 8, took);
            break;
        }
        case Hci::PacketType::Acl: controller.OnAcl(packet); break;
        default: Log("hci: packet type {} ignored ({} bytes)", static_cast<int>(type), packet.size()); break;
        }
    });
    std::vector<std::uint8_t> buffer(64 * 1024);
    for (;;) {
        const int n = recv(socket, reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()), 0);
        if (n <= 0) break;
        if (!reader.Feed(std::span<const std::uint8_t>(buffer.data(), static_cast<std::size_t>(n)))) {
            Log("hci: broken H4 framing, dropping the connection");
            break;
        }
    }
}

}  // namespace

bool AndroidConnected() {
    const HANDLE event = OpenEventW(SYNCHRONIZE, FALSE, kConnectedEvent);
    if (!event) return false;
    const bool connected = WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
    CloseHandle(event);
    return connected;
}

BridgeResult RunBridge(std::stop_token stop) {
    Log("Bluetooth bridge {}", kBridgeVersion);
    if (!IsElevated()) {
        Log("administrator rights are required (Host Compute Service, Hyper-V socket registration)");
        return BridgeResult::NotElevated;
    }
    const std::uint64_t address = Scanner::AdapterAddress();
    if (!address) {
        Log("no Bluetooth adapter is available in Windows");
        return BridgeResult::NoAdapter;
    }
    Log("adapter {:012X}", address);
    Guest::Serve(kBridgePort, "Android Bluetooth stack", [address](std::uintptr_t socket, std::stop_token s) { RunSession(socket, address, s); },
                 stop);
    Log("bridge stopped");
    return BridgeResult::Stopped;
}

}  // namespace WN::Bt
