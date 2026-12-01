// WSA-Next © 2026 Marek Wesołowski - wesmar
// RFCOMM (Bluetooth RFCOMM 1.2 over TS 07.10) as the remote device's side of one session:
// Android's stack is the initiator, the bridge answers for the device. Each data link connection
// (DLC, one per server channel) is carried by Windows through its own RFCOMM socket to the real
// device; this class keeps the multiplexer - frames, FCS, parameter negotiation, modem status and
// credit-based flow control - between Android and those sockets.
//
// Threads: OnPdu runs on the link's thread; Write is called by the socket reader threads and
// waits for Android's credits; Delivered by the socket writer threads. All state is under one lock.
#pragma once
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <vector>

namespace WN::Bt::Rfcomm {

// Frame types (control field without the P/F bit) and the P/F bit.
enum : std::uint8_t { kSabm = 0x2F, kUa = 0x63, kDm = 0x0F, kDisc = 0x43, kUih = 0xEF, kPf = 0x10 };

// TS 07.10 frame check sequence over `bytes` (address and control; for frames other than UIH,
// the length field too).
std::uint8_t Fcs(std::span<const std::uint8_t> bytes);

struct Frame {
    std::uint8_t dlci = 0;
    bool commandResponse = false;  // the C/R bit of the address field
    std::uint8_t type = 0;         // control field without P/F
    bool pf = false;
    std::vector<std::uint8_t> header;  // address, control, length (what the FCS covers for non-UIH)
    std::span<const std::uint8_t> body;  // after the length field, FCS excluded
    bool fcsOk = false;
};
std::optional<Frame> ParseFrame(std::span<const std::uint8_t> pdu);

// An encoded frame. `credits` (UIH only): the credit byte after the length, with P/F set.
std::vector<std::uint8_t> BuildFrame(std::uint8_t dlci, bool commandResponse, std::uint8_t type, bool pf,
                                     std::span<const std::uint8_t> info, std::optional<std::uint8_t> credits = std::nullopt);

class Session {
public:
    struct Callbacks {
        std::function<void(std::vector<std::uint8_t> pdu)> send;                  // an RFCOMM frame to Android
        std::function<void(std::uint8_t channel, std::uint8_t dlci)> open;        // connect the DLC; answer with Opened
        std::function<void(std::uint8_t dlci, std::vector<std::uint8_t> data)> data;  // data from Android for the device
        std::function<void(std::uint8_t dlci)> closed;                            // Android closed the DLC (or the session)
    };
    // `maxFrame`: the largest information field the L2CAP channel carries to Android.
    Session(Callbacks callbacks, std::size_t maxFrame);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    void OnPdu(std::span<const std::uint8_t> pdu);

    // The answer to `open`: the device's channel is connected (UA, modem status, credits) or not (DM).
    // False when Android no longer waits for it (it closed the DLC meanwhile): drop the connection.
    bool Opened(std::uint8_t dlci, bool connected);
    // Data from the device to Android, split into frames; waits for credits. False once the DLC is
    // closed or `stop` is requested.
    bool Write(std::uint8_t dlci, std::span<const std::uint8_t> data, std::stop_token stop);
    // One data frame from Android has been written to the device: its credit can go back.
    void Delivered(std::uint8_t dlci);
    // The device closed its channel: Android is told (DISC).
    void Close(std::uint8_t dlci);
    // Ends every DLC (the L2CAP channel is gone): writers return, nothing is sent any more.
    void Shutdown();

private:
    struct Dlc {
        std::size_t frameSize = 127;  // N1, the default without parameter negotiation
        bool creditFlow = false;
        bool open = false;
        bool opening = false;
        std::uint32_t txCredits = 0;  // frames we may still send
        std::uint32_t rxCredits = 0;  // frames Android may still send
        std::uint32_t toGrant = 0;    // delivered frames whose credits have not gone back yet
    };

    void Mux(std::span<const std::uint8_t> info);
    void SendLocked(std::vector<std::uint8_t> pdu);
    void Grant(std::uint8_t dlci, Dlc& dlc);

    Callbacks m_cb;
    std::size_t m_maxFrame;
    std::mutex m_lock;
    std::condition_variable_any m_credits;
    bool m_started = false;  // DLCI 0 is up
    bool m_shut = false;
    std::map<std::uint8_t, Dlc> m_dlcs;
};

}  // namespace WN::Bt::Rfcomm
