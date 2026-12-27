// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "bluetooth/ClassicLink.h"
#include "bluetooth/Bytes.h"
#include "bluetooth/Crypto.h"
#include "bluetooth/Log.h"
#include "bluetooth/Rfcomm.h"
#include "bluetooth/Sdp.h"
#include <winrt/Windows.Devices.Bluetooth.Rfcomm.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Networking.h>
#include <winrt/Windows.Storage.Streams.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cwchar>
#include <deque>
#include <map>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <thread>

namespace WN::Bt {
namespace {

using winrt::Windows::Devices::Bluetooth::BluetoothCacheMode;
using winrt::Windows::Devices::Bluetooth::BluetoothDevice;
using winrt::Windows::Devices::Bluetooth::BluetoothError;
using winrt::Windows::Devices::Bluetooth::BluetoothMajorClass;
using winrt::Windows::Devices::Bluetooth::Rfcomm::RfcommDeviceService;
using winrt::Windows::Devices::Bluetooth::Rfcomm::RfcommDeviceServicesResult;
using winrt::Windows::Devices::Enumeration::DeviceInformationCustomPairing;
using winrt::Windows::Devices::Enumeration::DevicePairingKinds;
using winrt::Windows::Devices::Enumeration::DevicePairingRequestedEventArgs;
using winrt::Windows::Devices::Enumeration::DevicePairingResult;
using winrt::Windows::Devices::Enumeration::DevicePairingResultStatus;
using winrt::Windows::Devices::Enumeration::DeviceUnpairingResultStatus;
using winrt::Windows::Foundation::AsyncStatus;
using winrt::Windows::Foundation::Deferral;
using winrt::Windows::Foundation::IAsyncOperation;
using winrt::Windows::Networking::Sockets::SocketProtectionLevel;
using winrt::Windows::Networking::Sockets::StreamSocket;
using winrt::Windows::Storage::Streams::DataReader;
using winrt::Windows::Storage::Streams::DataWriter;
using winrt::Windows::Storage::Streams::IBuffer;
using winrt::Windows::Storage::Streams::InputStreamOptions;

// L2CAP on BR/EDR (Core Vol 3 Part A 4): the signaling channel and its commands.
constexpr std::uint16_t kCidSignaling = 0x0001;
constexpr std::uint16_t kPsmSdp = 0x0001, kPsmRfcomm = 0x0003;
enum : std::uint8_t {
    kCommandReject = 0x01, kConnectionRequest = 0x02, kConnectionResponse = 0x03, kConfigureRequest = 0x04, kConfigureResponse = 0x05,
    kDisconnectionRequest = 0x06, kDisconnectionResponse = 0x07, kEchoRequest = 0x08, kEchoResponse = 0x09, kInformationRequest = 0x0A,
    kInformationResponse = 0x0B,
};
constexpr std::uint16_t kLocalMtu = 1017;   // the largest SDU Android may send on a channel
constexpr std::uint16_t kDefaultMtu = 672;  // Android's, until its configuration says otherwise
constexpr std::size_t kRfcommOverhead = 6;  // address, control, two length bytes, credits, FCS
constexpr std::uint32_t kReadChunk = 4096;
constexpr std::size_t kMaxChannels = 64;  // L2CAP channels of one link (SDP and RFCOMM need one each)
// What Android may have queued for a device. Its RFCOMM credits allow 32 frames of at most
// kLocalMtu bytes, so only a host that ignores them reaches this.
constexpr std::size_t kMaxQueued = 1 << 20;
// How long a device may take to list its services and to open one, when Windows' key is tried.
constexpr std::chrono::seconds kKeyCheckLimit{10};
// How long the link waits for the services of a device that is connected already.
constexpr std::chrono::seconds kServicesLimit{5};
// Windows' answers when the device no longer knows that key: ERROR_NOT_FOUND, after some tries ERROR_FILE_NOT_FOUND.
constexpr winrt::hresult kNoSuchElement{static_cast<std::int32_t>(0x80070490)}, kNoSuchFile{static_cast<std::int32_t>(0x80070002)};

// Security events (Core Vol 4 Part E 7.7) and their values.
enum : std::uint8_t {
    kEvtAuthenticationComplete = 0x06, kEvtPinCodeRequest = 0x16, kEvtLinkKeyRequest = 0x17, kEvtLinkKeyNotification = 0x18,
    kEvtIoCapabilityRequest = 0x31, kEvtIoCapabilityResponse = 0x32, kEvtUserConfirmationRequest = 0x33, kEvtSimplePairingComplete = 0x36,
    kEvtUserPasskeyNotification = 0x3B,
};
constexpr std::uint8_t kSuccess = 0x00, kAuthenticationFailure = 0x05, kKeyMissing = 0x06;
constexpr std::uint8_t kDisplayYesNo = 0x01, kKeyboardOnly = 0x02, kNoInputNoOutput = 0x03;
constexpr std::uint8_t kMitmBonding = 0x03, kNoMitmNoBonding = 0x00;
constexpr std::uint8_t kCombinationKey = 0x00, kUnauthenticatedP192 = 0x04, kAuthenticatedP192 = 0x05;

// Services Windows keeps for itself (headsets, hands-free, audio, remote control, HID, device
// ID): Android is not offered them, so it does not try to take the device's audio.
bool KeptByWindows(const winrt::guid& id) {
    static constexpr std::uint8_t kBaseTail[8] = {0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB};
    if (id.Data1 > 0xFFFF || id.Data2 != 0x0000 || id.Data3 != 0x1000 || !std::equal(std::begin(kBaseTail), std::end(kBaseTail), id.Data4)) return false;
    switch (id.Data1) {
    case 0x1108: case 0x1112: case 0x1131:                        // headset
    case 0x111E: case 0x111F:                                     // hands-free
    case 0x110A: case 0x110B: case 0x110C: case 0x110D: case 0x110E: case 0x110F:  // A2DP, AVRCP
    case 0x1124: case 0x1200:                                     // HID, device ID
        return true;
    default: return false;
    }
}

Sdp::Uuid128 ToUuid(const winrt::guid& g) {
    return {static_cast<std::uint8_t>(g.Data1 >> 24), static_cast<std::uint8_t>(g.Data1 >> 16), static_cast<std::uint8_t>(g.Data1 >> 8),
            static_cast<std::uint8_t>(g.Data1), static_cast<std::uint8_t>(g.Data2 >> 8), static_cast<std::uint8_t>(g.Data2),
            static_cast<std::uint8_t>(g.Data3 >> 8), static_cast<std::uint8_t>(g.Data3), g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
            g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]};
}

// Whether a service missing from the list is worth asking the device for again. Protocols and browse
// groups (below 0x1100) only describe services, and what Windows keeps never gets into the list: a
// headset would be asked at every connection for nothing.
bool MayAppearLater(const Sdp::Uuid128& id) {
    winrt::guid g{(std::uint32_t{id[0]} << 24) | (std::uint32_t{id[1]} << 16) | (std::uint32_t{id[2]} << 8) | id[3],
                  static_cast<std::uint16_t>((id[4] << 8) | id[5]), static_cast<std::uint16_t>((id[6] << 8) | id[7]), {}};
    std::copy_n(id.begin() + 8, 8, std::begin(g.Data4));
    if (g.Data1 < 0x1100 && g.Data2 == 0x0000 && g.Data3 == 0x1000) return false;
    return !KeptByWindows(g);
}

Sdp::Bytes Seq(std::initializer_list<Sdp::Bytes> items) { return Sdp::Sequence(std::vector<Sdp::Bytes>(items)); }

std::string GuidText(const winrt::guid& g) { return winrt::to_string(winrt::to_hstring(g)); }

std::uint32_t Number(const winrt::hstring& digits) { return static_cast<std::uint32_t>(std::wcstoul(digits.c_str(), nullptr, 10)); }

}  // namespace

struct ClassicLink::Impl : std::enable_shared_from_this<ClassicLink::Impl> {
    std::uint64_t address = 0;
    std::uint16_t handle = 0;
    SendFn sendFn;    // use Send(): frames of one link must not interleave
    EventFn eventFn;  // use Event()
    std::mutex sendLock;
    std::atomic<bool> closing{false}, shut{false};
    BluetoothDevice device{nullptr};

    // Work in order on the link's thread: L2CAP frames, the host's security commands and what
    // Windows reports about the pairing.
    std::mutex queueLock;
    std::condition_variable_any queueReady;
    std::deque<std::function<void()>> queue;
    std::jthread worker;

    // --- State of the worker thread ---------------------------------------------------------------

    struct Channel {
        std::uint16_t psm = 0, remote = 0;
        std::uint16_t peerMtu = kDefaultMtu;
        bool theirsDone = false, oursDone = false, plainConfig = false;
        std::unique_ptr<Rfcomm::Session> rfcomm;
    };
    std::map<std::uint16_t, Channel> channels;  // by our CID
    std::uint16_t nextCid = 0x0040;
    std::uint8_t nextId = 1;

    bool servicesRead = false;
    bool pairedNow = false;  // Windows paired on this link: its cached services may be from before
    std::optional<Sdp::Server> sdp;
    std::map<std::uint8_t, RfcommDeviceService> byChannel;
    std::map<std::string, std::uint8_t> channelOf;  // by the service's ID, 0 for those that stay with Windows

    // One RFCOMM data link connection carried by a Windows socket: a reader thread (device to
    // Android, waits for Android's credits) and a writer thread (Android to the device).
    struct Connection {
        std::uint8_t dlci = 0;
        Rfcomm::Session* session = nullptr;
        std::mutex lock;
        std::condition_variable_any changed;
        StreamSocket socket{nullptr};
        bool connected = false, aborted = false;
        std::deque<std::vector<std::uint8_t>> outgoing;
        std::size_t queued = 0;  // bytes in `outgoing`
        std::jthread reader, writer;  // last: joined before the members they use go away

        void Abort() {
            StreamSocket s{nullptr};
            {
                std::lock_guard guard(lock);
                aborted = true;
                s = socket;
            }
            changed.notify_all();
            reader.request_stop();
            writer.request_stop();
            try {
                if (s) s.Close();  // ends a pending connect, read or write
            } catch (const winrt::hresult_error&) {
            }
        }
        ~Connection() { Abort(); }
    };
    std::map<std::pair<std::uint16_t, std::uint8_t>, std::unique_ptr<Connection>> connections;  // by L2CAP CID and DLCI

    // Pairing: Windows' ceremony mirrored towards Android.
    enum class Step { Idle, LinkKey, Windows, IoCapability, Confirm, Pin };
    Step step = Step::Idle;
    DevicePairingKinds kind = DevicePairingKinds::None;
    winrt::hstring windowsPin;
    DeviceInformationCustomPairing custom{nullptr};
    winrt::event_token requested{};
    IAsyncOperation<DevicePairingResult> pairOperation{nullptr};
    DevicePairingRequestedEventArgs request{nullptr};
    Deferral deferral{nullptr};
    bool windowsDone = false, windowsPaired = false, androidAgreed = false, legacy = false, rejected = false;
    std::uint8_t keyType = kUnauthenticatedP192;

    // --- Plumbing -----------------------------------------------------------------------------------

    // False once the link is closing: the worker has drained the queue or is about to, so the item
    // would never run.
    bool Post(std::function<void()> item) {
        {
            std::lock_guard guard(queueLock);
            if (closing) return false;
            queue.push_back(std::move(item));
        }
        queueReady.notify_one();
        return true;
    }

    void Run(std::stop_token stop) {
        for (;;) {
            std::function<void()> item;
            {
                std::unique_lock guard(queueLock);
                if (!queueReady.wait(guard, stop, [this] { return !queue.empty(); })) return;
                item = std::move(queue.front());
                queue.pop_front();
            }
            try {
                item();
            } catch (const winrt::hresult_error& e) {
                Log("classic {:012X}: 0x{:08X} {}", address, static_cast<unsigned>(e.code()), winrt::to_string(e.message()));
            } catch (const std::exception& e) {
                Log("classic {:012X}: {}", address, e.what());
            }
        }
    }

    void Send(std::uint16_t cid, std::vector<std::uint8_t> payload) {
        std::lock_guard guard(sendLock);
        if (!closing) sendFn(cid, std::move(payload));
    }

    void Event(std::uint8_t code, std::vector<std::uint8_t> params) {
        if (!closing) eventFn(code, std::move(params));
    }

    // --- L2CAP ----------------------------------------------------------------------------------------

    void Frame(std::uint16_t cid, const std::vector<std::uint8_t>& payload) {
        if (cid == kCidSignaling) return Signaling(payload);
        const auto it = channels.find(cid);
        if (it == channels.end()) return;
        if (it->second.psm == kPsmSdp) {
            ReadServices();
            if (std::ranges::any_of(sdp->Missing(payload), MayAppearLater)) RefreshServices();
            Send(it->second.remote, sdp->Handle(payload, it->second.peerMtu));
        } else if (it->second.rfcomm) {
            it->second.rfcomm->OnPdu(payload);
        }
    }

    void Signal(std::uint8_t code, std::uint8_t id, std::vector<std::uint8_t> data) {
        Send(kCidSignaling, Bytes().u8(code).u8(id).u16(static_cast<std::uint16_t>(data.size())).raw(data).take());
    }

    void Signaling(const std::vector<std::uint8_t>& frame) {
        std::span<const std::uint8_t> rest(frame);
        while (rest.size() >= 4) {
            const std::uint8_t code = rest[0], id = rest[1];
            const std::size_t length = static_cast<std::size_t>(rest[2] | (rest[3] << 8));
            if (rest.size() < 4 + length) break;
            const auto data = rest.subspan(4, length);
            rest = rest.subspan(4 + length);
            try {
                Command(code, id, data);
            } catch (const std::out_of_range&) {
                Signal(kCommandReject, id, Bytes().u16(0x0000).take());  // not understood
            }
        }
    }

    void Command(std::uint8_t code, std::uint8_t id, std::span<const std::uint8_t> data) {
        Reader r(data);
        switch (code) {
        case kConnectionRequest: {
            const std::uint16_t psm = r.u16(), source = r.u16();
            if (psm != kPsmSdp && psm != kPsmRfcomm) {
                Log("l2cap {:012X}: PSM 0x{:04X} is not bridged", address, psm);
                Signal(kConnectionResponse, id, Bytes().u16(0).u16(source).u16(0x0002).u16(0).take());  // PSM not supported
                return;
            }
            if (channels.size() >= kMaxChannels) {
                Signal(kConnectionResponse, id, Bytes().u16(0).u16(source).u16(0x0004).u16(0).take());  // no resources
                return;
            }
            std::uint16_t local = nextCid;
            while (channels.contains(local)) local = static_cast<std::uint16_t>(local >= 0xFFFE ? 0x0040 : local + 1);
            nextCid = static_cast<std::uint16_t>(local >= 0xFFFE ? 0x0040 : local + 1);
            channels[local] = Channel{.psm = psm, .remote = source};
            Signal(kConnectionResponse, id, Bytes().u16(local).u16(source).u16(0).u16(0).take());
            Signal(kConfigureRequest, NextId(), Bytes().u16(source).u16(0).u8(0x01).u8(2).u16(kLocalMtu).take());
            return;
        }
        case kConfigureRequest: {
            const std::uint16_t local = r.u16(), flags = r.u16();
            const auto it = channels.find(local);
            if (it == channels.end()) {
                Signal(kCommandReject, id, Bytes().u16(0x0002).u16(local).u16(0).take());  // invalid CID
                return;
            }
            Channel& channel = it->second;
            while (r.left() >= 2) {
                const std::uint8_t type = r.u8(), size = r.u8();
                const auto value = r.bytes(size);
                if ((type & 0x7F) == 0x01 && size == 2)
                    channel.peerMtu = std::max<std::uint16_t>(48, static_cast<std::uint16_t>(value[0] | (value[1] << 8)));
            }
            Signal(kConfigureResponse, id, Bytes().u16(channel.remote).u16(flags & 0x0001).u16(0).take());
            if (!(flags & 0x0001)) {
                channel.theirsDone = true;
                Ready(local, channel);
            }
            return;
        }
        case kConfigureResponse: {
            const std::uint16_t local = r.u16();
            (void)r.u16();  // flags
            const std::uint16_t result = r.u16();
            const auto it = channels.find(local);
            if (it == channels.end()) return;
            if (result == 0 || it->second.plainConfig) {
                it->second.oursDone = true;
                Ready(local, it->second);
            } else {  // our MTU was not accepted: Android's default it is
                it->second.plainConfig = true;
                Signal(kConfigureRequest, NextId(), Bytes().u16(it->second.remote).u16(0).take());
            }
            return;
        }
        case kDisconnectionRequest: {
            const std::uint16_t local = r.u16(), remote = r.u16();
            Signal(kDisconnectionResponse, id, Bytes().u16(local).u16(remote).take());
            CloseChannel(local);
            return;
        }
        case kEchoRequest: Signal(kEchoResponse, id, {data.begin(), data.end()}); return;
        case kInformationRequest: {
            const std::uint16_t type = r.u16();
            if (type == 0x0002) Signal(kInformationResponse, id, Bytes().u16(type).u16(0).le(0, 4).take());  // no extended features: basic mode
            else if (type == 0x0003) Signal(kInformationResponse, id, Bytes().u16(type).u16(0).le(0x02, 8).take());  // the signaling channel
            else Signal(kInformationResponse, id, Bytes().u16(type).u16(0x0001).take());  // not supported
            return;
        }
        case kCommandReject:
        case kConnectionResponse:
        case kDisconnectionResponse:
        case kEchoResponse:
        case kInformationResponse: return;
        default: Signal(kCommandReject, id, Bytes().u16(0x0000).take()); return;
        }
    }

    std::uint8_t NextId() {
        const std::uint8_t id = nextId;
        nextId = static_cast<std::uint8_t>(nextId == 0xFF ? 1 : nextId + 1);
        return id;
    }

    // Both configurations are done: an RFCOMM channel gets its multiplexer.
    void Ready(std::uint16_t local, Channel& channel) {
        if (!channel.theirsDone || !channel.oursDone || channel.psm != kPsmRfcomm || channel.rfcomm) return;
        const std::uint16_t remote = channel.remote;
        channel.rfcomm = std::make_unique<Rfcomm::Session>(
            Rfcomm::Session::Callbacks{
                [this, remote](std::vector<std::uint8_t> pdu) { Send(remote, std::move(pdu)); },
                [this, local](std::uint8_t serverChannel, std::uint8_t dlci) { OpenDlc(local, serverChannel, dlci); },
                [this, local](std::uint8_t dlci, std::vector<std::uint8_t> bytes) { ToDevice(local, dlci, std::move(bytes)); },
                [this, local](std::uint8_t dlci) { RemoveConnection(local, dlci, nullptr); },
            },
            static_cast<std::size_t>(channel.peerMtu) - kRfcommOverhead);
    }

    void CloseChannel(std::uint16_t local) {
        const auto it = channels.find(local);
        if (it == channels.end()) return;
        if (it->second.rfcomm) it->second.rfcomm->Shutdown();
        std::erase_if(connections, [local](const auto& entry) { return entry.first.first == local; });  // joins their threads
        channels.erase(it);
    }

    // --- SDP: the device's RFCOMM services as Windows knows them -----------------------------------------

    void ReadServices() {
        if (servicesRead) return;
        servicesRead = true;
        try {
            auto result = device.GetRfcommServicesAsync(pairedNow ? BluetoothCacheMode::Uncached : BluetoothCacheMode::Cached).get();
            if (result.Error() != BluetoothError::Success || result.Services().Size() == 0) {
                Log("sdp {:012X}: no records {}", address, pairedNow ? "from the device, taking Windows' cache" : "in Windows' cache, asking the device");
                result = device.GetRfcommServicesAsync(pairedNow ? BluetoothCacheMode::Cached : BluetoothCacheMode::Uncached).get();
            }
            if (result.Error() != BluetoothError::Success) Log("sdp {:012X}: Windows cannot read the services (error {})", address, static_cast<int>(result.Error()));
            return PublishServices(result);
        } catch (const winrt::hresult_error& e) {
            Log("sdp {:012X}: cannot read the services: 0x{:08X} {}", address, static_cast<unsigned>(e.code()), winrt::to_string(e.message()));
        }
        sdp.emplace(std::vector<Sdp::Record>{});
    }

    // Android asks for a service the list does not have. A device may offer it only now (a Galaxy Watch
    // does so in the middle of its setup), so the device itself is asked, as a phone would.
    void RefreshServices() {
        try {
            const auto query = device.GetRfcommServicesAsync(BluetoothCacheMode::Uncached);
            if (Await(query, kServicesLimit) != AsyncStatus::Completed) return;
            if (const auto result = query.GetResults(); result.Error() == BluetoothError::Success && result.Services().Size() > 0) PublishServices(result);
        } catch (const winrt::hresult_error& e) {
            Log("sdp {:012X}: cannot ask the device for its services: 0x{:08X}", address, static_cast<unsigned>(e.code()));
        }
    }

    // Makes the services the ones Android sees. A service keeps its channel for as long as the link lives.
    void PublishServices(const RfcommDeviceServicesResult& result) {
        std::vector<Sdp::Record> records;
        byChannel.clear();
        try {
            std::uint8_t spare = 30;  // channels for records without a readable one
            const auto taken = [this](std::uint8_t channel) {
                return byChannel.contains(channel) || std::ranges::any_of(channelOf, [channel](const auto& known) { return known.second == channel; });
            };
            for (const RfcommDeviceService& service : result.Services()) {
                const winrt::guid id = service.ServiceId().Uuid();
                const std::string name = GuidText(id);
                const auto known = channelOf.find(name);
                if (KeptByWindows(id)) {
                    if (channelOf.emplace(name, std::uint8_t{0}).second) Log("sdp {:012X}: service {} stays with Windows", address, name);
                    continue;
                }
                Sdp::Record record;
                try {
                    for (const auto& attribute : service.GetSdpRawAttributesAsync(BluetoothCacheMode::Cached).get()) {
                        if (attribute.Key() > 0xFFFF) continue;
                        const IBuffer value = attribute.Value();
                        std::vector<std::uint8_t> bytes(value.data(), value.data() + value.Length());
                        const auto element = Sdp::Parse(bytes);
                        if (element && element->size == bytes.size()) record.attributes[static_cast<std::uint16_t>(attribute.Key())] = std::move(bytes);
                    }
                } catch (const winrt::hresult_error&) {
                    // The record is rebuilt from the service's ID below.
                }
                record.attributes.erase(Sdp::kRecordHandle);
                if (!record.attributes.contains(Sdp::kServiceClassIdList)) record.attributes[Sdp::kServiceClassIdList] = Seq({Sdp::Uuid(ToUuid(id))});
                const bool again = known != channelOf.end() && !byChannel.contains(known->second);
                const std::uint8_t own = record.RfcommChannel();
                std::uint8_t channel = again ? known->second : own;
                if (!again && (!channel || taken(channel))) {
                    while (spare > 0 && taken(spare)) --spare;
                    if (!spare) continue;
                    channel = spare;
                }
                if (channel != own) {
                    record.attributes[Sdp::kProtocolDescriptorList] =
                        Seq({Seq({Sdp::UuidShort(Sdp::kUuidL2cap)}), Seq({Sdp::UuidShort(Sdp::kUuidRfcomm), Sdp::UInt8(channel)})});
                }
                if (!record.attributes.contains(Sdp::kBrowseGroupList)) record.attributes[Sdp::kBrowseGroupList] = Seq({Sdp::UuidShort(Sdp::kUuidPublicBrowseRoot)});
                byChannel.emplace(channel, service);
                if (channelOf.emplace(name, channel).second) Log("sdp {:012X}: service {} on channel {} ({} attributes)", address, name, channel, record.attributes.size());
                records.push_back(std::move(record));
            }
        } catch (const winrt::hresult_error& e) {
            Log("sdp {:012X}: cannot read the services: 0x{:08X} {}", address, static_cast<unsigned>(e.code()), winrt::to_string(e.message()));
        }
        sdp.emplace(std::move(records));
    }

    // --- RFCOMM data link connections through Windows ------------------------------------------------

    void OpenDlc(std::uint16_t local, std::uint8_t serverChannel, std::uint8_t dlci) {
        ReadServices();
        const auto channel = channels.find(local);
        if (channel == channels.end() || !channel->second.rfcomm) return;
        Rfcomm::Session* session = channel->second.rfcomm.get();
        const auto service = byChannel.find(serverChannel);
        if (service == byChannel.end()) {
            Log("rfcomm {:012X}: no service on channel {}", address, serverChannel);
            session->Opened(dlci, false);
            return;
        }
        RemoveConnection(local, dlci, nullptr);
        auto connection = std::make_unique<Connection>();
        Connection* raw = connection.get();
        raw->dlci = dlci;
        raw->session = session;
        raw->socket = StreamSocket();
        connections[{local, dlci}] = std::move(connection);
        raw->writer = std::jthread([this, raw](std::stop_token stop) { WriteToDevice(*raw, stop); });
        raw->reader = std::jthread([this, raw, local, target = service->second](std::stop_token stop) { ReadFromDevice(*raw, target, local, stop); });
    }

    // Removes the DLC's connection (only `expected` when given: a newer one on the DLCI stays).
    void RemoveConnection(std::uint16_t local, std::uint8_t dlci, const Connection* expected) {
        const auto it = connections.find({local, dlci});
        if (it == connections.end() || (expected && it->second.get() != expected)) return;
        const std::unique_ptr<Connection> ending = std::move(it->second);
        connections.erase(it);
    }

    void ToDevice(std::uint16_t local, std::uint8_t dlci, std::vector<std::uint8_t> bytes) {
        const auto it = connections.find({local, dlci});
        if (it == connections.end()) return;
        Connection& c = *it->second;
        bool full = false;
        {
            std::lock_guard guard(c.lock);
            full = c.queued + bytes.size() > kMaxQueued;
            if (!full) {
                c.queued += bytes.size();
                c.outgoing.push_back(std::move(bytes));
            }
        }
        if (full) {  // Android ignores the credits it was given: the DLC goes
            Log("rfcomm {:012X}: channel {}: Android sends far more than the device takes, closing it", address, dlci >> 1);
            c.session->Close(dlci);
            RemoveConnection(local, dlci, nullptr);
            return;
        }
        c.changed.notify_all();
    }

    void ReadFromDevice(Connection& c, const RfcommDeviceService& service, std::uint16_t local, std::stop_token stop) {
        StreamSocket socket{nullptr};
        {
            std::lock_guard guard(c.lock);
            socket = c.socket;
        }
        const int serverChannel = c.dlci >> 1;
        bool connected = false;
        try {
            socket.ConnectAsync(service.ConnectionHostName(), service.ConnectionServiceName(), SocketProtectionLevel::BluetoothEncryptionAllowNullAuthentication).get();
            connected = true;
        } catch (const winrt::hresult_error& e) {
            if (!stop.stop_requested())
                Log("rfcomm {:012X}: channel {} not connected: 0x{:08X} {}", address, serverChannel, static_cast<unsigned>(e.code()), winrt::to_string(e.message()));
        }
        if (stop.stop_requested()) return;
        if (!c.session->Opened(c.dlci, connected) || !connected) {
            Post([this, local, dlci = c.dlci, raw = &c] { RemoveConnection(local, dlci, raw); });
            return;
        }
        Log("rfcomm {:012X}: channel {} connected", address, serverChannel);
        {
            std::lock_guard guard(c.lock);
            c.connected = true;
        }
        c.changed.notify_all();
        try {
            DataReader reader(socket.InputStream());
            reader.InputStreamOptions(InputStreamOptions::Partial);
            for (;;) {
                const std::uint32_t count = reader.LoadAsync(kReadChunk).get();
                if (count == 0 || stop.stop_requested()) break;
                std::vector<std::uint8_t> bytes(count);
                reader.ReadBytes(bytes);
                if (!c.session->Write(c.dlci, bytes, stop)) break;
            }
        } catch (const winrt::hresult_error& e) {
            if (!stop.stop_requested())
                Log("rfcomm {:012X}: channel {}: 0x{:08X} {}", address, serverChannel, static_cast<unsigned>(e.code()), winrt::to_string(e.message()));
        }
        if (stop.stop_requested()) return;
        Log("rfcomm {:012X}: channel {} closed", address, serverChannel);
        c.session->Close(c.dlci);
        Post([this, local, dlci = c.dlci, raw = &c] { RemoveConnection(local, dlci, raw); });
    }

    void WriteToDevice(Connection& c, std::stop_token stop) {
        DataWriter writer{nullptr};
        for (;;) {
            std::vector<std::uint8_t> bytes;
            {
                std::unique_lock guard(c.lock);
                if (!c.changed.wait(guard, stop, [&c] { return c.aborted || (c.connected && !c.outgoing.empty()); }) || c.aborted) return;
                bytes = std::move(c.outgoing.front());
                c.outgoing.pop_front();
                c.queued -= bytes.size();
                if (!writer) writer = DataWriter(c.socket.OutputStream());
            }
            try {
                writer.WriteBytes(bytes);
                writer.StoreAsync().get();
            } catch (const winrt::hresult_error& e) {
                if (!stop.stop_requested())
                    Log("rfcomm {:012X}: writing to channel {}: 0x{:08X}", address, c.dlci >> 1, static_cast<unsigned>(e.code()));
                return;  // the reader sees the socket fail as well and closes the DLC
            }
            c.session->Delivered(c.dlci);
        }
    }

    // --- Pairing --------------------------------------------------------------------------------------

    bool WindowsPaired() {
        try {
            return device.DeviceInformation().Pairing().IsPaired();
        } catch (const winrt::hresult_error&) {
            return false;
        }
    }

    // Waits for a Windows operation on the link's thread; Shutdown() cancels it.
    template <typename Operation>
    AsyncStatus Await(const Operation& operation, std::chrono::seconds limit) {
        const std::stop_callback cancel(worker.get_stop_token(), [&operation] { operation.Cancel(); });
        const AsyncStatus status = operation.wait_for(limit);
        if (status == AsyncStatus::Started) operation.Cancel();
        return status;
    }

    // Android pairs a device that Windows has paired before. A device that was reset has forgotten that
    // key and refuses its services, while Windows and then Android go on calling it paired (seen with a
    // Galaxy Watch). So a service Android may use is opened with that key to find out, one the device
    // has just listed. Any other answer keeps the pairing (a good key gave "connected", "in use" and
    // "no such service"), and so does a device out of reach. Headphones and speakers are never tried:
    // Windows plays through them.
    bool WindowsKeyRefused() {
        try {
            if (device.ClassOfDevice().MajorClass() == BluetoothMajorClass::AudioVideo) return false;
            const auto query = device.GetRfcommServicesAsync(BluetoothCacheMode::Uncached);
            if (Await(query, kKeyCheckLimit) != AsyncStatus::Completed) return false;
            const auto result = query.GetResults();
            if (result.Error() != BluetoothError::Success) return false;
            for (const RfcommDeviceService& service : result.Services()) {
                if (KeptByWindows(service.ServiceId().Uuid())) continue;
                const StreamSocket socket;
                const auto connect = socket.ConnectAsync(service.ConnectionHostName(), service.ConnectionServiceName(),
                                                         SocketProtectionLevel::BluetoothEncryptionAllowNullAuthentication);
                const AsyncStatus status = Await(connect, kKeyCheckLimit);
                const winrt::hresult error = status == AsyncStatus::Error ? connect.ErrorCode() : winrt::hresult{};
                socket.Close();
                Log("pairing {:012X}: Windows' key tried on service {}: {} 0x{:08X}", address, GuidText(service.ServiceId().Uuid()),
                    status == AsyncStatus::Completed ? "accepted" : status == AsyncStatus::Error ? "not connected" : "no answer",
                    static_cast<unsigned>(error));
                return error == kNoSuchElement || error == kNoSuchFile;
            }
        } catch (const winrt::hresult_error& e) {
            Log("pairing {:012X}: Windows' key could not be tried: 0x{:08X}", address, static_cast<unsigned>(e.code()));
        }
        return false;
    }

    // Removes Windows' pairing the device no longer knows, so that Windows can pair with it again.
    bool ForgetInWindows() {
        try {
            const auto status = device.DeviceInformation().Pairing().UnpairAsync().get().Status();
            Log("pairing {:012X}: the device was reset, Windows' old pairing removed (result {})", address, static_cast<int>(status));
            if (status != DeviceUnpairingResultStatus::Unpaired && status != DeviceUnpairingResultStatus::AlreadyUnpaired) return false;
            const BluetoothDevice again = BluetoothDevice::FromBluetoothAddressAsync(address).get();
            if (!again) return false;
            device = again;
            byChannel.clear();
            channelOf.clear();
            sdp.reset();
            servicesRead = false;
            return true;
        } catch (const winrt::hresult_error& e) {
            Log("pairing {:012X}: Windows' old pairing not removed: 0x{:08X}", address, static_cast<unsigned>(e.code()));
            return false;
        }
    }

    void OnAuthenticate() {
        if (step != Step::Idle) return;
        step = Step::LinkKey;
        Event(kEvtLinkKeyRequest, Bytes().le(address, 6).take());
    }

    void OnLinkKey(bool known) {
        if (step != Step::LinkKey) return;
        if (known) {  // Android's bond stands while Windows' does
            step = Step::Idle;
            const bool paired = WindowsPaired();
            if (!paired) Log("pairing {:012X}: Android's key is no longer backed by a Windows pairing", address);
            Event(kEvtAuthenticationComplete, Bytes().u8(paired ? kSuccess : kKeyMissing).u16(handle).take());
            return;
        }
        kind = DevicePairingKinds::None;
        windowsPin = {};
        windowsDone = windowsPaired = androidAgreed = legacy = rejected = false;
        keyType = kUnauthenticatedP192;
        step = Step::Windows;
        if (WindowsPaired() && WindowsKeyRefused() && !ForgetInWindows()) return Finish(kAuthenticationFailure);
        const auto pairing = device.DeviceInformation().Pairing();
        if (pairing.IsPaired()) {
            windowsDone = windowsPaired = true;
            kind = DevicePairingKinds::ConfirmOnly;
            AskAndroid();
            return;
        }
        // Also when CanPair() is false: Windows then says why it cannot, and Android is told it failed.
        Log("pairing {:012X}: pairing in Windows", address);
        custom = pairing.Custom();
        const std::weak_ptr<Impl> weak = weak_from_this();
        requested = custom.PairingRequested([weak](const DeviceInformationCustomPairing&, const DevicePairingRequestedEventArgs& args) {
            const auto self = weak.lock();
            if (!self) return;  // not accepted: Windows declines the pairing
            const Deferral wait = args.GetDeferral();
            if (!self->Post([raw = self.get(), args, wait] { raw->OnWindowsRequest(args, wait); })) wait.Complete();
        });
        pairOperation = custom.PairAsync(DevicePairingKinds::ConfirmOnly | DevicePairingKinds::DisplayPin | DevicePairingKinds::ProvidePin |
                                         DevicePairingKinds::ConfirmPinMatch);
        pairOperation.Completed([weak](const IAsyncOperation<DevicePairingResult>& operation, AsyncStatus status) {
            const auto self = weak.lock();
            if (!self) return;
            DevicePairingResultStatus result = DevicePairingResultStatus::Failed;
            try {
                if (status == AsyncStatus::Completed) result = operation.GetResults().Status();
            } catch (const winrt::hresult_error&) {
            }
            self->Post([raw = self.get(), result] { raw->OnWindowsDone(result); });
        });
    }

    void OnWindowsRequest(const DevicePairingRequestedEventArgs& args, const Deferral& wait) {
        if (step != Step::Windows || request) {  // the pairing is over: Windows' question goes unanswered
            wait.Complete();
            return;
        }
        request = args;
        deferral = wait;
        kind = args.PairingKind();
        windowsPin = args.Pin();
        Log("pairing {:012X}: Windows asks for ceremony {}", address, static_cast<unsigned>(kind));
        AskAndroid();
    }

    void AskAndroid() {
        if (kind == DevicePairingKinds::ProvidePin) {  // a PIN (or the passkey the device shows) typed in Android
            legacy = true;
            step = Step::Pin;
            Event(kEvtPinCodeRequest, Bytes().le(address, 6).take());
        } else {
            step = Step::IoCapability;
            Event(kEvtIoCapabilityRequest, Bytes().le(address, 6).take());
        }
    }

    void OnIoCapability(bool accepted) {
        if (step != Step::IoCapability) return;
        if (!accepted) return Reject();
        const bool compare = kind == DevicePairingKinds::ConfirmPinMatch, display = kind == DevicePairingKinds::DisplayPin;
        const std::uint8_t capability = compare ? kDisplayYesNo : display ? kKeyboardOnly : kNoInputNoOutput;
        Event(kEvtIoCapabilityResponse, Bytes().le(address, 6).u8(capability).u8(0x00).u8(compare || display ? kMitmBonding : kNoMitmNoBonding).take());
        if (display) {  // the user types Windows' number on the device; Android only shows it
            keyType = kAuthenticatedP192;
            Event(kEvtUserPasskeyNotification, Bytes().le(address, 6).le(Number(windowsPin), 4).take());
            Agreed();
            return;
        }
        keyType = compare ? kAuthenticatedP192 : kUnauthenticatedP192;
        step = Step::Confirm;
        Event(kEvtUserConfirmationRequest, Bytes().le(address, 6).le(compare ? Number(windowsPin) : 0, 4).take());
    }

    void OnUserConfirmation(bool accepted) {
        if (step != Step::Confirm) return;
        if (!accepted) return Reject();
        Agreed();
    }

    void OnPinCode(const std::optional<std::string>& pin) {
        if (step != Step::Pin) return;
        if (!pin || pin->empty()) return Reject();
        keyType = kCombinationKey;
        Agreed(winrt::to_hstring(*pin));
    }

    // Android's user agreed: Windows gets the answer; the pairing ends when Windows has paired.
    void Agreed(const std::optional<winrt::hstring>& pin = std::nullopt) {
        androidAgreed = true;
        step = Step::Windows;
        if (request) {
            if (pin) request.Accept(*pin);
            else request.Accept();
            deferral.Complete();
            request = nullptr;
            deferral = nullptr;
        }
        if (windowsDone) Finish(windowsPaired ? kSuccess : kAuthenticationFailure);
    }

    void Reject() {
        rejected = true;
        step = Step::Windows;
        if (request) {  // completed without an answer: Windows ends its pairing
            deferral.Complete();
            request = nullptr;
            deferral = nullptr;
        }
        if (!pairOperation || windowsDone) Finish(kAuthenticationFailure);
    }

    void OnWindowsDone(DevicePairingResultStatus result) {
        if (step == Step::Idle || windowsDone) return;
        windowsDone = true;
        windowsPaired = result == DevicePairingResultStatus::Paired || result == DevicePairingResultStatus::AlreadyPaired;
        Log("pairing {:012X}: Windows pairing result {}", address, static_cast<int>(result));
        if (!windowsPaired || rejected) return Finish(kAuthenticationFailure);
        pairedNow = true;
        if (androidAgreed) return Finish(kSuccess);
        if (step == Step::Windows && !request) {  // Windows paired without a question: "Just Works" towards Android
            kind = DevicePairingKinds::ConfirmOnly;
            AskAndroid();
        }
    }

    void Finish(std::uint8_t status) {
        if (step == Step::Idle) return;
        if (!legacy) Event(kEvtSimplePairingComplete, Bytes().u8(status).le(address, 6).take());
        if (status == kSuccess) {
            std::array<std::uint8_t, 16> key{};  // Android's half of the bond; the real key is Windows'
            RandomBytes(key);
            Event(kEvtLinkKeyNotification, Bytes().le(address, 6).raw(key).u8(keyType).take());
        }
        Event(kEvtAuthenticationComplete, Bytes().u8(status).u16(handle).take());
        Log("pairing {:012X}: {}", address, status == kSuccess ? "bonded with Android" : "failed");
        EndPairing();
    }

    void EndPairing() {
        step = Step::Idle;
        if (deferral) deferral.Complete();
        request = nullptr;
        deferral = nullptr;
        try {
            if (pairOperation && !windowsDone) pairOperation.Cancel();
            if (custom) custom.PairingRequested(requested);
        } catch (const winrt::hresult_error&) {
        }
        pairOperation = nullptr;
        custom = nullptr;
    }

    // --- Lifetime -------------------------------------------------------------------------------------

    void Shutdown() {
        if (shut.exchange(true)) return;
        {
            std::lock_guard guard(queueLock);  // no Post after this, and the worker drains the queue
            closing = true;
        }
        worker.request_stop();
        if (worker.joinable() && worker.get_id() != std::this_thread::get_id()) worker.join();
        // The worker has stopped: what it owned is cleaned up here.
        try {
            EndPairing();
        } catch (const winrt::hresult_error&) {
        }
        for (auto& [cid, channel] : channels)
            if (channel.rfcomm) channel.rfcomm->Shutdown();
        connections.clear();  // joins the socket threads
        channels.clear();
        byChannel.clear();
        sdp.reset();
        try {
            if (device) device.Close();
        } catch (const winrt::hresult_error&) {
        }
        device = nullptr;
    }
};

ClassicLink::ClassicLink(std::shared_ptr<Impl> impl) : m_impl(std::move(impl)) {}

ClassicLink::~ClassicLink() { Close(); }

std::unique_ptr<ClassicLink> ClassicLink::Connect(std::uint64_t address, std::uint16_t handle, SendFn send, EventFn event, std::uint8_t& status) {
    auto impl = std::make_shared<Impl>();
    impl->address = address;
    impl->handle = handle;
    impl->sendFn = std::move(send);
    impl->eventFn = std::move(event);
    status = 0x04;  // page timeout: the device cannot be reached
    try {
        impl->device = BluetoothDevice::FromBluetoothAddressAsync(address).get();
        if (!impl->device) {
            Log("classic {:012X}: Windows does not know the device", address);
            return nullptr;
        }
        Log("classic {:012X}: \"{}\"", address, winrt::to_string(impl->device.Name()));
    } catch (const winrt::hresult_error& e) {
        Log("classic {:012X}: cannot reach the device: 0x{:08X} {}", address, static_cast<unsigned>(e.code()), winrt::to_string(e.message()));
        return nullptr;
    }
    impl->worker = std::jthread([raw = impl.get()](std::stop_token stop) { raw->Run(stop); });
    status = 0x00;
    return std::unique_ptr<ClassicLink>(new ClassicLink(std::move(impl)));
}

std::string ClassicLink::WindowsName(std::uint64_t address) {
    try {
        const BluetoothDevice device = BluetoothDevice::FromBluetoothAddressAsync(address).get();
        if (!device) return {};
        std::string name = winrt::to_string(device.Name());
        device.Close();
        return name;
    } catch (const winrt::hresult_error&) {
        return {};
    }
}

void ClassicLink::OnFrame(std::uint16_t cid, std::vector<std::uint8_t> payload) {
    m_impl->Post([raw = m_impl.get(), cid, payload = std::move(payload)] { raw->Frame(cid, payload); });
}

void ClassicLink::Authenticate() {
    m_impl->Post([raw = m_impl.get()] { raw->OnAuthenticate(); });
}

void ClassicLink::LinkKeyReply(bool known) {
    m_impl->Post([raw = m_impl.get(), known] { raw->OnLinkKey(known); });
}

void ClassicLink::IoCapabilityReply(bool accepted) {
    m_impl->Post([raw = m_impl.get(), accepted] { raw->OnIoCapability(accepted); });
}

void ClassicLink::UserConfirmation(bool accepted) {
    m_impl->Post([raw = m_impl.get(), accepted] { raw->OnUserConfirmation(accepted); });
}

void ClassicLink::PinCode(std::optional<std::string> pin) {
    m_impl->Post([raw = m_impl.get(), pin = std::move(pin)] { raw->OnPinCode(pin); });
}

void ClassicLink::Close() {
    if (m_impl) m_impl->Shutdown();
}

}  // namespace WN::Bt
