// WSA-Next © 2026 Marek Wesołowski - wesmar
// PC/SC delivers card and reader changes on one thread. The vsock thread owns the card handle,
// NCI state, and socket: card removal cannot race a transmit or reorder NCI notifications.
#include <winsock2.h>
#include <Windows.h>
#include <winscard.h>
#include "nfc/Bridge.h"
#include "NciController.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "support/Common.h"
#include "support/Handle.h"
#include "support/Text.h"
#include <algorithm>
#include <array>
#include <cwctype>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#pragma comment(lib, "winscard.lib")
#pragma comment(lib, "ws2_32.lib")

namespace WN::Nfc {
namespace {

constexpr wchar_t kPlugAndPlay[] = LR"(\\?PnP?\Notification)";
constexpr DWORD kAbsent = SCARD_STATE_EMPTY | SCARD_STATE_UNKNOWN | SCARD_STATE_UNAVAILABLE |
                          SCARD_STATE_MUTE | SCARD_STATE_EXCLUSIVE;

struct Context {
    SCARDCONTEXT value = 0;
    LONG Open() { return SCardEstablishContext(SCARD_SCOPE_USER, nullptr, nullptr, &value); }
    ~Context() { if (value) SCardReleaseContext(value); }
    Context() = default;
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
};

ReaderKind Kind(const std::wstring& name) {
    auto lower = name;
    std::ranges::transform(lower, lower.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    for (const auto* word : {L"uicc", L"sim", L"virtual", L"windows hello"}) {
        if (lower.contains(word)) return ReaderKind::Excluded;
    }
    for (const auto* word : {L"contactless", L"nfc", L"picc", L"acr122", L"rfid"}) {
        if (lower.contains(word)) return ReaderKind::Contactless;
    }
    // Match "CL" as a word, not the "cl" in e.g. "class".
    for (auto i = lower.find(L"cl"); i != std::wstring::npos; i = lower.find(L"cl", i + 2)) {
        const auto alnum = [](wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9'); };
        if ((i == 0 || !alnum(lower[i - 1])) && (i + 2 == lower.size() || !alnum(lower[i + 2]))) {
            return ReaderKind::Contactless;
        }
    }
    return ReaderKind::Manual;
}

LONG Enumerate(SCARDCONTEXT context, std::vector<Reader>& readers) {
    readers.clear();
    LPWSTR names = nullptr;
    DWORD size = SCARD_AUTOALLOCATE;
    const LONG r = SCardListReadersW(context, nullptr, reinterpret_cast<LPWSTR>(&names), &size);
    if (r == SCARD_E_NO_READERS_AVAILABLE) return SCARD_S_SUCCESS;
    if (r != SCARD_S_SUCCESS) return r;
    for (const wchar_t* name = names; name && *name; name += std::char_traits<wchar_t>::length(name) + 1) {
        readers.push_back({name, Kind(name)});
    }
    if (names) SCardFreeMemory(context, names);
    std::ranges::sort(readers, {}, &Reader::name);
    return SCARD_S_SUCCESS;
}

struct Observation {
    std::wstring reader;
    DWORD insertions = 0;
    bool operator==(const Observation&) const = default;
};

class ReaderWatch {
public:
    explicit ReaderWatch(std::wstring selection)
        : m_changed(CreateEventW(nullptr, FALSE, FALSE, nullptr)), m_selection(std::move(selection)) {
        if (m_changed) m_thread = std::jthread([this](std::stop_token stop) { Run(stop); });
    }
    HANDLE Changed() const { return m_changed.get(); }
    Observation Current() {
        std::lock_guard guard(m_lock);
        return m_current;
    }

private:
    void Publish(Observation now) {
        std::lock_guard guard(m_lock);
        if (now == m_current) return;
        m_current = std::move(now);
        SetEvent(m_changed.get());
    }

    LONG Watch(SCARDCONTEXT context, std::stop_token stop) {
        std::vector<Reader> readers;
        std::vector<SCARD_READERSTATEW> states;
        Observation previous;
        bool enumerate = true, vanished = false;
        DWORD plug = SCARD_STATE_UNAWARE;
        while (!stop.stop_requested()) {
            if (enumerate) {
                if (const LONG r = Enumerate(context, readers); r != SCARD_S_SUCCESS) return r;
                states.clear();
                SCARD_READERSTATEW pnp{};
                pnp.szReader = kPlugAndPlay;
                pnp.dwCurrentState = plug;
                states.push_back(pnp);
                for (const auto& reader : readers) {
                    if (reader.kind == ReaderKind::Excluded) continue;
                    if (m_selection.empty() ? reader.kind != ReaderKind::Contactless : reader.name != m_selection) continue;
                    SCARD_READERSTATEW state{};
                    state.szReader = reader.name.c_str();
                    states.push_back(state);
                }
            }
            const LONG r = SCardGetStatusChangeW(context, INFINITE, states.data(), static_cast<DWORD>(states.size()));
            // A reader unplugged between the listing and the wait: list again, once. A second
            // failure in a row ends the watch as before, so this never spins.
            if ((r == SCARD_E_UNKNOWN_READER || r == SCARD_E_READER_UNAVAILABLE) && !vanished && !stop.stop_requested()) {
                vanished = enumerate = true;
                continue;
            }
            if (r != SCARD_S_SUCCESS) return r;
            vanished = false;
            if (stop.stop_requested()) break;
            plug = states.front().dwEventState & ~static_cast<DWORD>(SCARD_STATE_CHANGED);
            enumerate = (states.front().dwEventState & SCARD_STATE_CHANGED) != 0;
            Observation now;
            for (auto& state : std::span(states).subspan(1)) {
                state.dwCurrentState = state.dwEventState & ~static_cast<DWORD>(SCARD_STATE_CHANGED);
                if ((state.dwEventState & (SCARD_STATE_PRESENT | kAbsent)) != SCARD_STATE_PRESENT) continue;
                if (now.reader.empty() || state.szReader == previous.reader) {
                    now = {state.szReader, state.dwEventState >> 16};
                }
            }
            previous = now;
            Publish(std::move(now));
        }
        return SCARD_E_CANCELLED;
    }

    void Run(std::stop_token stop) {
        const KernelHandle canceled(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!canceled) return;
        const std::stop_callback wake(stop, [event = canceled.get()] { SetEvent(event); });
        while (!stop.stop_requested()) {
            Context context;
            LONG result = context.Open();
            if (result == SCARD_S_SUCCESS) {
                // This context owns only the watch. Releasing it after cancellation invalidates
                // the handle even if stop landed just before the blocking API entered PC/SC.
                const auto handle = std::exchange(context.value, 0);
                bool released = false;
                {
                    const std::stop_callback cancel(stop, [handle, &released] {
                        SCardCancel(handle);
                        SCardReleaseContext(handle);
                        released = true;
                    });
                    result = Watch(handle, stop);
                }
                if (!released) SCardReleaseContext(handle);
                Publish({});
            }
            if (stop.stop_requested()) return;
            if (result != SCARD_E_NO_SERVICE && result != SCARD_E_SERVICE_STOPPED) {
                Bt::Log("nfc: PC/SC reader watch ended (0x{:08X})", static_cast<unsigned long>(result));
                return;
            }
            const HANDLE started = SCardAccessStartedEvent();
            if (!started) return;
            const HANDLE events[]{canceled.get(), started};
            const auto wait = WaitForMultipleObjects(2, events, FALSE, INFINITE);
            SCardReleaseStartedEvent();
            if (wait != WAIT_OBJECT_0 + 1) return;
        }
    }

    KernelHandle m_changed;
    const std::wstring m_selection;
    std::mutex m_lock;
    Observation m_current;
    std::jthread m_thread;
};

// PC/SC Part 3: storage-card ATRs have the PC/SC RID in historical bytes. Accept known
// Ultralight/NTAG encodings, not MIFARE Classic, ISO 15693, or FeliCa. ISO-DEP uses
// the reader's APDU protocol, not the storage-card pseudo APDUs.
std::optional<Protocol> ProtocolOf(std::span<const std::uint8_t> atr) {
    constexpr std::array<std::uint8_t, 7> rid{0x80, 0x4f, 0x0c, 0xa0, 0, 0, 3};
    constexpr std::array<std::uint8_t, 2> ridEnd{0x06, 0x03};  // PC/SC RID end, ISO 14443 Type A part 3
    const auto match = std::ranges::search(atr, rid);
    if (atr.size() < 2 || (atr[0] != 0x3b && atr[0] != 0x3f)) return std::nullopt;
    if (match.empty()) return Protocol::IsoDep;
    const auto tail = atr.subspan(static_cast<std::size_t>(match.end() - atr.begin()));
    // Card names (PC/SC Part 3 supplement): 00 03 MIFARE Ultralight (readers report NTAG21x
    // the same way), 00 3A MIFARE Ultralight C. Both are NFC Forum Type 2.
    if (tail.size() >= 4 && tail[0] == ridEnd[0] && tail[1] == ridEnd[1] && tail[2] == 0 &&
        (tail[3] == 0x03 || tail[3] == 0x3a)) return Protocol::Type2;
    return std::nullopt;
}

class Card {
public:
    ~Card() { Close(); }
    void Close() {
        if (m_card) SCardDisconnect(std::exchange(m_card, 0), SCARD_LEAVE_CARD);
    }

    std::optional<Tag> Open(const std::wstring& reader) {
        Close();
        if (reader.empty() || Kind(reader) == ReaderKind::Excluded) return std::nullopt;
        if (!m_context.value && m_context.Open() != SCARD_S_SUCCESS) return std::nullopt;
        const auto connect = [&] {
            return SCardConnectW(m_context.value, reader.c_str(), SCARD_SHARE_SHARED,
                                 SCARD_PROTOCOL_T0 | SCARD_PROTOCOL_T1, &m_card, &m_protocol);
        };
        auto result = connect();
        if (result == SCARD_E_INVALID_HANDLE || result == SCARD_E_SERVICE_STOPPED) {
            SCardReleaseContext(std::exchange(m_context.value, 0));
            if (m_context.Open() == SCARD_S_SUCCESS) result = connect();
        }
        if (result != SCARD_S_SUCCESS) return std::nullopt;
        m_contact = Kind(reader) != ReaderKind::Contactless;
        std::array<std::uint8_t, 36> atr{};  // same bound as SCARD_READERSTATEW::rgbAtr
        DWORD atrSize = static_cast<DWORD>(atr.size());
        if (SCardGetAttrib(m_card, SCARD_ATTR_ATR_STRING, atr.data(), &atrSize) != SCARD_S_SUCCESS || atrSize > atr.size()) {
            Close();
            return std::nullopt;
        }
        const auto type = ProtocolOf(std::span(atr).first(atrSize));
        if (!type) {
            Close();
            return std::nullopt;
        }
        Bytes uid;
        if (Kind(reader) == ReaderKind::Contactless) {
            constexpr std::array<std::uint8_t, 5> getUid{0xff, 0xca, 0, 0, 0};
            if (auto r = Transmit(getUid); r && (r->size() == 6 || r->size() == 9 || r->size() == 12) &&
                (*r)[r->size() - 2] == 0x90 && r->back() == 0) {
                r->resize(r->size() - 2);
                uid = std::move(*r);
            }
        }
        return Tag{*type, std::move(uid)};
    }

    std::optional<Bytes> Transmit(std::span<const std::uint8_t> apdu) {
        if (!m_card || apdu.size() > kMaxApdu) return std::nullopt;
        // A tag is held to a phone for a moment, but a card stays in a contact slot, where every
        // app with Android's NFC permission (granted at install) could reach it. Keep its PIN out
        // of their reach: VERIFY, CHANGE REFERENCE DATA, DISABLE/ENABLE VERIFICATION REQUIREMENT
        // and RESET RETRY COUNTER (ISO 7816-4; EMV uses the same INS) never reach the card, so
        // wrong tries cannot block it. The app gets "security status not satisfied".
        if (m_contact && apdu.size() >= 2 && PinCommand(apdu[1])) return Bytes{0x69, 0x82};
        const auto* pci = m_protocol == SCARD_PROTOCOL_T0 ? SCARD_PCI_T0 : SCARD_PCI_T1;
        Bytes result(258);  // short APDU: up to 256 bytes plus SW1/SW2
        DWORD size = static_cast<DWORD>(result.size());
        if (SCardTransmit(m_card, pci, apdu.data(), static_cast<DWORD>(apdu.size()), nullptr, result.data(), &size) != SCARD_S_SUCCESS ||
            size < 2 || size > result.size()) return std::nullopt;
        result.resize(size);
        return result;
    }

private:
    static constexpr bool PinCommand(std::uint8_t ins) {
        switch (ins) {
        case 0x20: case 0x21: case 0x24: case 0x25: case 0x26: case 0x28: case 0x2c: case 0x2d: return true;
        default: return false;
        }
    }

    Context m_context;
    SCARDHANDLE m_card = 0;
    DWORD m_protocol = 0;
    bool m_contact = false;
};

void Session(SOCKET socket, std::stop_token stop, const std::wstring& selection) {
    const KernelHandle wake(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(stop, [event = wake.get()] { SetEvent(event); });
    // A socket event makes reads and writes nonblocking. Put card changes and the stop event
    // ahead of socket work so an active guest cannot starve the PC/SC watcher or shutdown.
    const std::unique_ptr<void, decltype(&WSACloseEvent)> network(WSACreateEvent(), &WSACloseEvent);
    if (!wake || !network || WSAEventSelect(socket, network.get(), FD_READ | FD_WRITE | FD_CLOSE) == SOCKET_ERROR) return;
    const auto deselect = [socket](void*) { WSAEventSelect(socket, nullptr, 0); };
    const std::unique_ptr<void, decltype(deselect)> subscription(network.get(), deselect);
    ReaderWatch watch(selection);
    if (!watch.Changed()) return;
    Card card;
    Observation last;
    Bytes input;
    std::deque<Bytes> output;
    std::size_t sent = 0;
    bool overflow = false;
    Controller controller([&](Bytes frame) {
        if (output.size() >= 128) overflow = true;
        else output.push_back(std::move(frame));
    }, [&](auto apdu) { return card.Transmit(apdu); });
    const HANDLE events[]{wake.get(), watch.Changed(), network.get()};
    for (;;) {
        if (stop.stop_requested() || overflow) return;
        while (!output.empty()) {
            const auto& frame = output.front();
            const int n = send(socket, reinterpret_cast<const char*>(frame.data() + sent), static_cast<int>(frame.size() - sent), 0);
            if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) break;
            if (n <= 0) return;
            sent += static_cast<std::size_t>(n);
            if (sent == frame.size()) {
                sent = 0;
                output.pop_front();
            }
        }
        const auto event = WaitForMultipleObjects(3, events, FALSE, INFINITE);
        if (event == WAIT_OBJECT_0 + 1) {
            const auto now = watch.Current();
            if (now != last) {
                last = now;
                controller.Card(card.Open(now.reader));
            }
        } else if (event == WAIT_OBJECT_0 + 2) {
            WSANETWORKEVENTS ready{};
            if (WSAEnumNetworkEvents(socket, network.get(), &ready) == SOCKET_ERROR) return;
            if (ready.lNetworkEvents & FD_CLOSE) return;
            if (ready.lNetworkEvents & FD_READ) {
                std::array<std::uint8_t, kMaxPacket> bytes{};
                const int n = recv(socket, reinterpret_cast<char*>(bytes.data()), static_cast<int>(bytes.size()), 0);
                if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) continue;
                if (n <= 0) return;
                input.insert(input.end(), bytes.begin(), bytes.begin() + n);
                std::size_t used = 0;
                while (input.size() - used >= kHeaderSize) {
                    const auto size = kHeaderSize + input[used + 2];
                    if (input.size() - used < size) break;
                    controller.Packet(std::span(input).subspan(used, size));
                    used += size;
                }
                input.erase(input.begin(), input.begin() + static_cast<std::ptrdiff_t>(used));
            }
        } else {
            return;
        }
    }
}

}  // namespace

Result<std::vector<Reader>> ListReaders() {
    Context context;
    LONG result = context.Open();
    std::vector<Reader> readers;
    if (result == SCARD_S_SUCCESS) result = Enumerate(context.value, readers);
    if (result == SCARD_E_NO_SERVICE || result == SCARD_E_SERVICE_STOPPED) return readers;
    if (result != SCARD_S_SUCCESS) return Fail(ErrorText(Text::Get(IDS_MI_NFC), static_cast<unsigned long>(result)));
    return readers;
}

void RunBridge(std::stop_token stop, const std::wstring& reader) {
    if (!IsElevated()) return;  // Host Compute Service
    Guest::Serve(kBridgePort, "Android NFC HAL", [&](auto socket, auto token) {
        Session(static_cast<SOCKET>(socket), token, reader);
    }, stop);
}

}  // namespace WN::Nfc
