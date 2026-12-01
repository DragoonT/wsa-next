// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "bluetooth/Rfcomm.h"
#include <algorithm>
#include <array>

namespace WN::Bt::Rfcomm {
namespace {

// Multiplexer control message types (the type byte without EA and C/R).
enum : std::uint8_t {
    kPn = 0x20, kPsc = 0x10, kCld = 0x30, kTest = 0x08, kFcOn = 0x28, kFcOff = 0x18, kMsc = 0x38, kNsc = 0x04, kRpn = 0x24, kRls = 0x14,
};

// Credit-based flow control: what Android may send before its first credits come back, the
// window kept open afterwards and the level at which credits are returned.
constexpr std::uint8_t kInitialCredits = 7;
constexpr std::uint32_t kWindow = 32, kLowWater = 8;

// The modem status the device side reports: ready to communicate, ready to receive, data valid.
constexpr std::uint8_t kModemSignals = 0x8D;

constexpr std::array<std::uint8_t, 256> MakeCrcTable() {
    std::array<std::uint8_t, 256> table{};
    for (unsigned i = 0; i < 256; ++i) {
        unsigned crc = i;
        for (int bit = 0; bit < 8; ++bit) crc = (crc & 1) ? (crc >> 1) ^ 0xE0 : crc >> 1;  // x^8 + x^2 + x + 1, reflected
        table[i] = static_cast<std::uint8_t>(crc);
    }
    return table;
}
constexpr std::array<std::uint8_t, 256> kCrcTable = MakeCrcTable();

std::uint8_t Address(std::uint8_t dlci, bool commandResponse) {
    return static_cast<std::uint8_t>((dlci << 2) | (commandResponse ? 0x02 : 0x00) | 0x01);
}

// A multiplexer message (UIH on DLCI 0) from the responder: C/R 0 in the address, the message's
// own C/R bit telling command (1) from response (0).
std::vector<std::uint8_t> MuxFrame(std::uint8_t type, bool command, std::span<const std::uint8_t> value) {
    std::vector<std::uint8_t> info{static_cast<std::uint8_t>((type << 2) | (command ? 0x02 : 0x00) | 0x01)};
    if (value.size() <= 127) {
        info.push_back(static_cast<std::uint8_t>((value.size() << 1) | 1));
    } else {
        info.push_back(static_cast<std::uint8_t>(value.size() << 1));
        info.push_back(static_cast<std::uint8_t>(value.size() >> 7));
    }
    info.insert(info.end(), value.begin(), value.end());
    return BuildFrame(0, false, kUih, false, info);
}

}  // namespace

std::uint8_t Fcs(std::span<const std::uint8_t> bytes) {
    std::uint8_t fcs = 0xFF;
    for (const std::uint8_t b : bytes) fcs = kCrcTable[fcs ^ b];
    return static_cast<std::uint8_t>(0xFF - fcs);
}

std::optional<Frame> ParseFrame(std::span<const std::uint8_t> pdu) {
    if (pdu.size() < 4 || !(pdu[0] & 0x01)) return std::nullopt;
    Frame frame;
    frame.dlci = static_cast<std::uint8_t>(pdu[0] >> 2);
    frame.commandResponse = (pdu[0] & 0x02) != 0;
    frame.type = static_cast<std::uint8_t>(pdu[1] & ~kPf);
    frame.pf = (pdu[1] & kPf) != 0;
    std::size_t header = 3;
    std::size_t length = pdu[2] >> 1;
    if (!(pdu[2] & 0x01)) {
        if (pdu.size() < 5) return std::nullopt;
        length |= static_cast<std::size_t>(pdu[3]) << 7;
        header = 4;
    }
    frame.header.assign(pdu.begin(), pdu.begin() + static_cast<std::ptrdiff_t>(header));
    frame.body = pdu.subspan(header, pdu.size() - header - 1);
    const bool uih = frame.type == kUih;
    // UIH frames may carry one credit byte besides the information field.
    if (frame.body.size() != length && !(uih && frame.pf && frame.body.size() == length + 1)) return std::nullopt;
    frame.fcsOk = Fcs(uih ? std::span<const std::uint8_t>(frame.header).first(2) : std::span<const std::uint8_t>(frame.header)) == pdu.back();
    return frame;
}

std::vector<std::uint8_t> BuildFrame(std::uint8_t dlci, bool commandResponse, std::uint8_t type, bool pf, std::span<const std::uint8_t> info,
                                     std::optional<std::uint8_t> credits) {
    std::vector<std::uint8_t> out{Address(dlci, commandResponse), static_cast<std::uint8_t>(type | ((pf || credits) ? kPf : 0))};
    if (info.size() <= 127) {
        out.push_back(static_cast<std::uint8_t>((info.size() << 1) | 1));
    } else {
        out.push_back(static_cast<std::uint8_t>(info.size() << 1));
        out.push_back(static_cast<std::uint8_t>(info.size() >> 7));
    }
    const std::size_t header = out.size();
    if (credits) out.push_back(*credits);
    out.insert(out.end(), info.begin(), info.end());
    out.push_back(Fcs(std::span<const std::uint8_t>(out).first(type == kUih ? 2 : header)));
    return out;
}

Session::Session(Callbacks callbacks, std::size_t maxFrame) : m_cb(std::move(callbacks)), m_maxFrame(std::max<std::size_t>(maxFrame, 23)) {}

Session::~Session() { Shutdown(); }

void Session::SendLocked(std::vector<std::uint8_t> pdu) {
    if (!m_shut) m_cb.send(std::move(pdu));
}

void Session::OnPdu(std::span<const std::uint8_t> pdu) {
    const auto frame = ParseFrame(pdu);
    if (!frame || !frame->fcsOk) return;  // a damaged frame is dropped, as on the air
    std::vector<std::function<void()>> after;  // callbacks run outside the lock
    {
        std::lock_guard guard(m_lock);
        if (m_shut) return;
        const std::uint8_t dlci = frame->dlci;
        switch (frame->type) {
        case kSabm:
            if (dlci == 0) {
                m_started = true;
                SendLocked(BuildFrame(0, true, kUa, true, {}));
            } else if (!m_started || dlci == 1 || dlci > 61) {
                SendLocked(BuildFrame(dlci, true, kDm, true, {}));
            } else {
                Dlc& dlc = m_dlcs[dlci];  // without parameter negotiation: the defaults
                if (dlc.open) {
                    SendLocked(BuildFrame(dlci, true, kUa, true, {}));
                } else if (!dlc.opening) {
                    dlc.opening = true;
                    after.emplace_back([this, dlci] { m_cb.open(static_cast<std::uint8_t>(dlci >> 1), dlci); });
                }
            }
            break;
        case kDisc:
            SendLocked(BuildFrame(dlci, true, kUa, frame->pf, {}));
            if (dlci == 0) {
                m_started = false;
                for (const auto& [d, dlc] : m_dlcs)
                    if (dlc.open || dlc.opening) after.emplace_back([this, d] { m_cb.closed(d); });
                m_dlcs.clear();
            } else if (const auto it = m_dlcs.find(dlci); it != m_dlcs.end()) {
                if (it->second.open || it->second.opening) after.emplace_back([this, dlci] { m_cb.closed(dlci); });
                m_dlcs.erase(it);
            }
            m_credits.notify_all();
            break;
        case kDm:
            if (const auto it = m_dlcs.find(dlci); it != m_dlcs.end()) {
                if (it->second.open || it->second.opening) after.emplace_back([this, dlci] { m_cb.closed(dlci); });
                m_dlcs.erase(it);
                m_credits.notify_all();
            }
            break;
        case kUa: break;  // Android confirms our DISC: the DLC was removed when it was sent
        case kUih: {
            if (dlci == 0) {
                Mux(frame->body);
                break;
            }
            const auto it = m_dlcs.find(dlci);
            if (it == m_dlcs.end() || !it->second.open) break;
            Dlc& dlc = it->second;
            auto body = frame->body;
            if (frame->pf && dlc.creditFlow && !body.empty()) {
                dlc.txCredits += body[0];
                body = body.subspan(1);
                m_credits.notify_all();
            }
            if (!body.empty()) {
                if (dlc.rxCredits > 0) --dlc.rxCredits;
                after.emplace_back([this, dlci, data = std::vector<std::uint8_t>(body.begin(), body.end())]() mutable { m_cb.data(dlci, std::move(data)); });
            }
            break;
        }
        default: break;
        }
    }
    for (auto& action : after) action();
}

void Session::Mux(std::span<const std::uint8_t> info) {
    if (info.size() < 2) return;
    const std::uint8_t typeByte = info[0];
    const std::uint8_t type = static_cast<std::uint8_t>(typeByte >> 2);
    const bool command = (typeByte & 0x02) != 0;
    std::size_t length = info[1] >> 1, header = 2;
    if (!(info[1] & 0x01)) {
        if (info.size() < 3) return;
        length |= static_cast<std::size_t>(info[2]) << 7;
        header = 3;
    }
    if (info.size() < header + length) return;
    const auto value = info.subspan(header, length);
    if (!command) return;  // answers to our own messages (modem status): nothing to do

    switch (type) {
    case kPn: {
        if (value.size() < 8) return;
        const std::uint8_t dlci = value[0] & 0x3F;
        if (dlci == 0 || dlci > 61) return;
        Dlc& dlc = m_dlcs[dlci];
        const std::size_t proposed = static_cast<std::size_t>(value[4] | (value[5] << 8));
        dlc.frameSize = std::clamp<std::size_t>(proposed ? proposed : 127, 23, m_maxFrame);
        dlc.creditFlow = (value[1] >> 4) == 0x0F;
        if (dlc.creditFlow) {
            dlc.txCredits = value[7] & 0x07;
            dlc.rxCredits = kInitialCredits;
        }
        const std::uint8_t answer[8] = {dlci,
                                        static_cast<std::uint8_t>(dlc.creditFlow ? 0xE0 : 0x00),
                                        value[2],
                                        0,
                                        static_cast<std::uint8_t>(dlc.frameSize),
                                        static_cast<std::uint8_t>(dlc.frameSize >> 8),
                                        0,
                                        static_cast<std::uint8_t>(dlc.creditFlow ? kInitialCredits : 0)};
        SendLocked(MuxFrame(kPn, false, answer));
        break;
    }
    case kMsc:
    case kRls:
    case kTest:
        SendLocked(MuxFrame(type, false, value));
        break;
    case kRpn:
        if (value.size() == 1) {  // a query: the default port settings (9600 baud, 8 data bits, no parity, 1 stop bit)
            const std::uint8_t settings[8] = {value[0], 0x03, 0x03, 0x00, 0x11, 0x13, 0x00, 0x00};
            SendLocked(MuxFrame(kRpn, false, settings));
        } else {
            SendLocked(MuxFrame(kRpn, false, value));  // the settings are accepted
        }
        break;
    case kFcOn:
    case kFcOff:
    case kPsc:
        SendLocked(MuxFrame(type, false, {}));
        break;
    case kCld:
        SendLocked(MuxFrame(kCld, false, {}));
        break;
    default: {
        const std::uint8_t unknown[1] = {typeByte};
        SendLocked(MuxFrame(kNsc, false, unknown));
        break;
    }
    }
}

bool Session::Opened(std::uint8_t dlci, bool connected) {
    std::lock_guard guard(m_lock);
    const auto it = m_dlcs.find(dlci);
    if (m_shut || it == m_dlcs.end() || !it->second.opening) return false;
    Dlc& dlc = it->second;
    dlc.opening = false;
    if (!connected) {
        SendLocked(BuildFrame(dlci, true, kDm, true, {}));
        m_dlcs.erase(it);
        return true;
    }
    dlc.open = true;
    SendLocked(BuildFrame(dlci, true, kUa, true, {}));
    const std::uint8_t status[2] = {static_cast<std::uint8_t>((dlci << 2) | 0x03), kModemSignals};
    SendLocked(MuxFrame(kMsc, true, status));
    if (dlc.creditFlow && dlc.rxCredits < kWindow) {
        const auto more = static_cast<std::uint8_t>(kWindow - dlc.rxCredits);
        dlc.rxCredits += more;
        SendLocked(BuildFrame(dlci, false, kUih, true, {}, more));
    }
    return true;
}

bool Session::Write(std::uint8_t dlci, std::span<const std::uint8_t> data, std::stop_token stop) {
    std::unique_lock guard(m_lock);
    std::size_t offset = 0;
    while (offset < data.size()) {
        const bool ready = m_credits.wait(guard, stop, [&] {
            if (m_shut) return true;
            const auto it = m_dlcs.find(dlci);
            return it == m_dlcs.end() || !it->second.open || !it->second.creditFlow || it->second.txCredits > 0;
        });
        const auto it = m_dlcs.find(dlci);
        if (!ready || m_shut || it == m_dlcs.end() || !it->second.open) return false;
        Dlc& dlc = it->second;
        const std::size_t count = std::min(dlc.frameSize, data.size() - offset);
        std::optional<std::uint8_t> credits;
        if (dlc.creditFlow) {
            --dlc.txCredits;
            if (dlc.toGrant > 0) {  // returned credits travel with the data
                credits = static_cast<std::uint8_t>(std::min<std::uint32_t>(dlc.toGrant, 255));
                dlc.toGrant -= *credits;
                dlc.rxCredits += *credits;
            }
        }
        SendLocked(BuildFrame(dlci, false, kUih, false, data.subspan(offset, count), credits));
        offset += count;
    }
    return true;
}

void Session::Grant(std::uint8_t dlci, Dlc& dlc) {
    const auto credits = static_cast<std::uint8_t>(std::min<std::uint32_t>(dlc.toGrant, 255));
    dlc.toGrant -= credits;
    dlc.rxCredits += credits;
    SendLocked(BuildFrame(dlci, false, kUih, true, {}, credits));
}

void Session::Delivered(std::uint8_t dlci) {
    std::lock_guard guard(m_lock);
    const auto it = m_dlcs.find(dlci);
    if (m_shut || it == m_dlcs.end() || !it->second.open || !it->second.creditFlow) return;
    Dlc& dlc = it->second;
    ++dlc.toGrant;
    if (dlc.rxCredits <= kLowWater || dlc.toGrant >= kWindow / 2) Grant(dlci, dlc);
}

void Session::Close(std::uint8_t dlci) {
    std::lock_guard guard(m_lock);
    const auto it = m_dlcs.find(dlci);
    if (it == m_dlcs.end()) return;
    if (it->second.open) SendLocked(BuildFrame(dlci, false, kDisc, true, {}));
    m_dlcs.erase(it);
    m_credits.notify_all();
}

void Session::Shutdown() {
    std::lock_guard guard(m_lock);
    m_shut = true;
    m_dlcs.clear();
    m_credits.notify_all();
}

}  // namespace WN::Bt::Rfcomm
