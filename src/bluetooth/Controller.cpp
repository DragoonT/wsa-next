// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "bluetooth/Controller.h"
#include "bluetooth/Log.h"
#include "bluetooth/Bytes.h"
#include "bluetooth/Crypto.h"
#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <thread>


namespace WN::Bt {
namespace {

// Identity: a dual-mode Bluetooth 4.2 controller. LMP feature page 0 is the one of a real 4.2
// dual-mode controller as recorded in RootCanal's CSR_RCK_PTS_DONGLE preset (Apache 2.0); LE
// features: encryption, connection parameters request, extended reject, peripheral-initiated
// feature exchange, LE ping (no extended advertising: legacy scanning and reports).
constexpr std::uint8_t kHciVersion = 0x08;  // 4.2
constexpr std::uint16_t kHciRevision = 0x0001;
constexpr std::uint8_t kLmpVersion = 0x08;
constexpr std::uint16_t kCompany = 0xFFFF;  // "for internal use": not a real chip vendor
constexpr std::uint16_t kLmpSubversion = 0x0001;
constexpr std::uint64_t kLmpFeaturesPage0 = 0x875b1fd87e8fffffULL;
constexpr std::uint64_t kLmpFeaturesPage2 = 0x0300;  // secure connections (controller), ping
constexpr std::uint64_t kLeFeatures = 0x1F;
constexpr std::uint64_t kLeSupportedStates = 0x3ffffffffffULL;
constexpr std::uint16_t kAclLength = 1021, kAclCount = 8;
constexpr std::uint8_t kScoLength = 64;
constexpr std::uint16_t kScoCount = 8;
constexpr std::uint16_t kLeAclLength = 251;
constexpr std::uint8_t kLeAclCount = 8;
constexpr std::uint8_t kAcceptListSize = 16;
constexpr std::uint8_t kMemoryCapacityExceeded = 0x07;
// LE Create Connection through the accept list with a scan interval up to this is a direct
// connection (Android: 0x0060 fast); background connections scan slowly (0x0800).
constexpr std::uint16_t kDirectConnectScanInterval = 0x0100;

constexpr std::uint16_t kInquiry = 0x0401, kInquiryCancel = 0x0402;
constexpr std::uint16_t kLeCreateConnection = 0x200D, kDisconnect = 0x0406, kLeReadRemoteFeatures = 0x2016, kReadRemoteVersion = 0x041D,
                        kLeConnectionUpdate = 0x2013, kLeStartEncryption = 0x2019;
constexpr std::uint8_t kEvtEncryptionChange = 0x08;
constexpr std::uint16_t kRemoteNameRequest = 0x0419, kRemoteNameRequestCancel = 0x041A;
constexpr std::uint8_t kEvtRemoteNameRequestComplete = 0x07, kPageTimeout = 0x04;

// Classic (BR/EDR) commands: connections, security, per-connection settings.
constexpr std::uint16_t kCreateConnection = 0x0405, kCreateConnectionCancel = 0x0408, kLinkKeyReply = 0x040B, kLinkKeyNegativeReply = 0x040C,
                        kPinCodeReply = 0x040D, kPinCodeNegativeReply = 0x040E, kChangePacketType = 0x040F, kAuthenticationRequested = 0x0411,
                        kSetEncryption = 0x0413, kReadRemoteFeatures = 0x041B, kReadRemoteExtendedFeatures = 0x041C, kReadClockOffset = 0x041F,
                        kIoCapabilityReply = 0x042B, kUserConfirmationReply = 0x042C, kUserConfirmationNegativeReply = 0x042D,
                        kUserPasskeyReply = 0x042E, kUserPasskeyNegativeReply = 0x042F, kIoCapabilityNegativeReply = 0x0434, kSniffMode = 0x0803,
                        kExitSniffMode = 0x0804, kRoleDiscovery = 0x0809, kReadLinkPolicy = 0x080C, kWriteLinkPolicy = 0x080D,
                        kSniffSubrating = 0x0811, kWriteFlushTimeout = 0x0C28, kReadSupervisionTimeout = 0x0C36,
                        kWriteSupervisionTimeout = 0x0C37, kReadEncryptionKeySize = 0x1408;
constexpr std::uint8_t kEvtInquiryResult = 0x02, kEvtConnectionComplete = 0x03, kEvtReadRemoteFeaturesComplete = 0x0B, kEvtModeChange = 0x14,
                       kEvtReadClockOffsetComplete = 0x1C, kEvtPacketTypeChanged = 0x1D, kEvtInquiryResultWithRssi = 0x22,
                       kEvtReadRemoteExtendedFeaturesComplete = 0x23, kEvtExtendedInquiryResult = 0x2F;
constexpr std::uint8_t kConnectionExists = 0x0B, kEvtRemoteHostFeaturesNotification = 0x3D;
// The remote device's host features (LMP page 1): Secure Simple Pairing.
constexpr std::uint64_t kRemoteHostFeatures = 0x01;

// The device name in advertising data (Complete or Shortened Local Name), empty when absent.
std::string AdvertisedName(std::span<const std::uint8_t> data) {
    std::string shortened;
    for (std::size_t i = 0; i + 1 < data.size();) {
        const std::size_t length = data[i];
        if (length == 0 || i + 1 + length > data.size()) break;
        const std::uint8_t type = data[i + 1];
        const auto value = data.subspan(i + 2, length - 1);
        if (type == 0x09) return {value.begin(), value.end()};
        if (type == 0x08) shortened.assign(value.begin(), value.end());
        i += 1 + length;
    }
    return shortened;
}

// Events and status codes of connections.
constexpr std::uint8_t kEvtDisconnectionComplete = 0x05, kEvtReadRemoteVersionComplete = 0x0C, kEvtNumberOfCompletedPackets = 0x13;
constexpr std::uint8_t kLeConnectionComplete = 0x01, kLeConnectionUpdateComplete = 0x03, kLeReadRemoteFeaturesComplete = 0x04;
constexpr std::uint8_t kUnknownConnection = 0x02, kHardwareFailure = 0x03, kLocalHostTerminated = 0x16, kConnectionTimeout = 0x08;

// Commands answered with Command Status (the result follows as its own event).
bool ExpectsStatus(std::uint16_t opcode) {
    const std::uint16_t ogf = opcode >> 10;
    if (ogf == 0x01) {  // link control: all but the "cancel" and "reply" commands
        static constexpr std::uint16_t kComplete[] = {0x0402, 0x0404, 0x0408, 0x040B, 0x040C, 0x040D, 0x040E, 0x0412,
                                                      0x041A, 0x041B, 0x042B, 0x042C, 0x042D, 0x042E, 0x0434, 0x0443};
        return std::ranges::find(kComplete, opcode) == std::end(kComplete);
    }
    static constexpr std::uint16_t kLeStatus[] = {0x200D, 0x2013, 0x2016, 0x2019, 0x2025, 0x2026, 0x2032, 0x2043, 0x2044};
    return std::ranges::find(kLeStatus, opcode) != std::end(kLeStatus);
}


// A command handler's way to fail with a specific HCI status.
struct HciStatus {
    std::uint8_t code;
};

}  // namespace

Controller::Controller(SendFn send, std::uint64_t address)
    : m_send(std::move(send)),
      m_address(address),
      m_scanner([this](const Advertisement& a) { OnAdvertisement(a); }),
      m_inquirer([this](const ClassicDevice& d) { OnClassicDevice(d); }),
      m_presence([this](const std::vector<std::uint64_t>& connected) {
          std::string list;
          for (const std::uint64_t address : connected) list += std::format("{}{:012X}", list.empty() ? "" : " ", address);
          Log("presence: Windows has connected {}", list.empty() ? std::string("no audio device") : list);
          SendPresence(connected);
      }) {
    BuildCommandTable();
    m_presence.Start();
}

Controller::~Controller() {
    m_presence.Stop();
    m_scanner.Stop();
    StopInquiry();
    CancelConnect();
    m_classicCancel = true;
    if (m_connector.joinable()) m_connector.join();
    if (m_classicConnector.joinable()) m_classicConnector.join();
    std::map<std::uint16_t, Link> links;
    std::map<std::uint16_t, ClassicEntry> classic;
    {
        std::lock_guard guard(m_linksLock);
        links.swap(m_links);
        classic.swap(m_classic);
    }
    for (auto& [handle, link] : links) link.link->Close();  // the host is gone: release the devices
    for (auto& [handle, link] : classic) link.link->Close();
    // Links closing on their own threads may still call back: wait until they are closed.
    std::unique_lock guard(m_retiringLock);
    m_retired.wait(guard, [this] { return m_retiring == 0; });
}

void Controller::CancelConnect() {
    {
        std::lock_guard guard(m_connectLock);
        m_connectCancel = true;
    }
    m_connectChanged.notify_all();
}

void Controller::BuildCommandTable() {
    const Handler ok = &Controller::Ok;
    struct Row {
        std::uint16_t opcode;
        Handler handler;
    };
    const Row rows[] = {
        // Link policy
        {0x080E, &Controller::ReadDefaultLinkPolicy},
        {0x080F, ok},  // write default link policy settings
        // Controller and baseband
        {0x0C01, ok},  // set event mask
        {0x0C03, &Controller::Reset},
        {0x0C05, ok},  // set event filter
        {0x0C12, &Controller::DeleteStoredLinkKey},
        {0x0C13, &Controller::WriteLocalName},
        {0x0C14, &Controller::ReadLocalName},
        {0x0C16, ok},  // write connection accept timeout
        {0x0C18, ok},  // write page timeout
        {0x0C19, &Controller::ReadScanEnable},
        {0x0C1A, ok},  // write scan enable
        {0x0C1C, ok},  // write page scan activity
        {0x0C1E, ok},  // write inquiry scan activity
        {0x0C20, ok},  // write authentication enable (Windows authenticates the real link)
        {0x0C23, &Controller::ReadClassOfDevice},
        {0x0C24, ok},  // write class of device
        {0x0C25, &Controller::ReadVoiceSetting},
        {0x0C26, ok},  // write voice setting
        {0x0C33, ok},  // host buffer size
        {0x0C38, &Controller::ReadNumberOfSupportedIac},
        {0x0C39, &Controller::ReadCurrentIacLap},
        {0x0C3A, ok},  // write current IAC LAP
        {0x0C43, ok},  // write inquiry scan type
        {0x0C44, &Controller::ReadInquiryMode},
        {0x0C45, &Controller::WriteInquiryMode},
        {0x0C47, ok},  // write page scan type
        {0x0C52, ok},  // write extended inquiry response
        {0x0C56, ok},  // write simple pairing mode
        {0x0C58, &Controller::ReadInquiryResponseTxPower},
        {0x0C63, ok},  // set event mask page 2
        {0x0C6C, &Controller::ReadLeHostSupport},
        {0x0C6D, ok},  // write LE host support
        {0x0C7A, ok},  // write secure connections host support
        // Informational
        {0x1001, &Controller::ReadLocalVersion},
        {0x1002, &Controller::ReadLocalCommands},
        {0x1003, &Controller::ReadLocalFeatures},
        {0x1004, &Controller::ReadLocalExtendedFeatures},
        {0x1005, &Controller::ReadBufferSize},
        {0x1009, &Controller::ReadBdAddr},
        // LE
        {0x2001, ok},  // LE set event mask
        {0x2002, &Controller::LeReadBufferSize},
        {0x2003, &Controller::LeReadLocalFeatures},
        {0x2005, &Controller::LeSetRandomAddress},
        {0x2006, ok},  // LE set advertising parameters
        {0x2007, &Controller::LeReadAdvertisingTxPower},
        {0x2008, ok},  // LE set advertising data
        {0x2009, ok},  // LE set scan response data
        {0x200A, ok},  // LE set advertising enable
        {0x200B, &Controller::LeSetScanParameters},
        {0x200C, &Controller::LeSetScanEnable},
        {0x200F, &Controller::LeReadAcceptListSize},
        {0x2010, &Controller::LeClearAcceptList},
        {0x2011, &Controller::LeAddToAcceptList},
        {0x2012, &Controller::LeRemoveFromAcceptList},
        {0x2017, &Controller::LeEncrypt},
        {0x2018, &Controller::LeRand},
        {0x201C, &Controller::LeReadSupportedStates},
        {0x200E, &Controller::LeCreateConnectionCancel},
        {0x1405, &Controller::ReadRssi},
    };
    auto mark = [this](std::uint16_t opcode) {
        if (const Hci::OpcodeInfo* info = Hci::FindOpcode(opcode)) m_supportedCommands[info->octet] |= static_cast<std::uint8_t>(1u << info->bit);
    };
    for (const Row& row : rows) {
        m_commands.emplace(row.opcode, Entry{row.handler});
        mark(row.opcode);
    }
    mark(kInquiry);
    mark(kInquiryCancel);
    for (std::uint16_t opcode : {kLeCreateConnection, kDisconnect, kLeReadRemoteFeatures, kReadRemoteVersion, kLeConnectionUpdate, kLeStartEncryption,
                                 kRemoteNameRequest, kRemoteNameRequestCancel})
        mark(opcode);
    for (std::uint16_t opcode :
         {kCreateConnection, kCreateConnectionCancel, kLinkKeyReply, kLinkKeyNegativeReply, kPinCodeReply, kPinCodeNegativeReply, kChangePacketType,
          kAuthenticationRequested, kSetEncryption, kReadRemoteFeatures, kReadRemoteExtendedFeatures, kReadClockOffset, kIoCapabilityReply,
          kUserConfirmationReply, kUserConfirmationNegativeReply, kUserPasskeyReply, kUserPasskeyNegativeReply, kIoCapabilityNegativeReply,
          kSniffMode, kExitSniffMode, kRoleDiscovery, kReadLinkPolicy, kWriteLinkPolicy, kSniffSubrating, kWriteFlushTimeout,
          kReadSupervisionTimeout, kWriteSupervisionTimeout, kReadEncryptionKeySize})
        mark(opcode);
}

// ---------------------------------------------------------------------------------------------
// Packets from the host
// ---------------------------------------------------------------------------------------------

void Controller::OnCommand(std::span<const std::uint8_t> packet) {
    if (packet.size() < 3) return;
    const auto opcode = static_cast<std::uint16_t>(packet[0] | (packet[1] << 8));
    const auto params = packet.subspan(3, std::min<std::size_t>(packet[2], packet.size() - 3));

    if (opcode == kInquiry) {
        CommandStatus(opcode, Hci::kSuccess);
        StartInquiry(params);
        return;
    }
    if (opcode == kInquiryCancel) {
        StopInquiry();
        CommandComplete(opcode, Hci::kSuccess, {});
        return;
    }

    try {
        if (OnClassicCommand(opcode, params)) return;
        if (OnConnectionCommand(opcode, params)) return;
    } catch (const std::out_of_range&) {
        CommandStatus(opcode, Hci::kInvalidParameters);
        return;
    }

    const auto it = m_commands.find(opcode);
    if (it == m_commands.end()) {
        Log("hci: unsupported command 0x{:04X} {} params {}", opcode, Hci::OpcodeName(opcode), Hex(params.data(), params.size()));
        if (ExpectsStatus(opcode)) {
            Bytes status;
            status.u8(Hci::kEvtCommandStatus).u8(4).u8(Hci::kUnknownCommand).u8(1).u16(opcode);
            m_send(Hci::PacketType::Event, status.take());
        } else {
            CommandComplete(opcode, Hci::kUnknownCommand, {});
        }
        return;
    }
    std::vector<std::uint8_t> result;
    std::uint8_t status = Hci::kSuccess;
    try {
        result = (this->*(it->second.handler))(params);
    } catch (const std::out_of_range&) {
        status = Hci::kInvalidParameters;
        result.clear();
    } catch (const HciStatus& error) {
        status = error.code;
        result.clear();
    } catch (const std::exception& e) {
        Log("hci: command 0x{:04X} failed: {}", opcode, e.what());
        status = kHardwareFailure;
        result.clear();
    }
    CommandComplete(opcode, status, result);
    // A reset starts Android's stack (again): it learns what Windows has connected right away.
    if (opcode == 0x0C03) SendPresence(m_presence.Connected());
}

void Controller::SendPresence(const std::vector<std::uint64_t>& connected) {
    constexpr std::uint8_t kVendorEvent = 0xFF;
    constexpr std::size_t kMost = 40;  // an event holds at most 255 parameter bytes
    const std::size_t count = std::min(connected.size(), kMost);
    Bytes params;
    params.u8('W').u8('S').u8('A').u8('C').u8(1).u8(static_cast<std::uint8_t>(count));
    for (std::size_t i = 0; i < count; ++i) params.le(connected[i], 6);
    Event(kVendorEvent, params.data());
}

void Controller::OnAcl(std::span<const std::uint8_t> packet) {
    const std::uint16_t handle = AclHandle(packet);
    if (handle == 0xFFFF) return;
    // The packet is "transmitted" at once: give the host its buffer credit back.
    Event(kEvtNumberOfCompletedPackets, Bytes().u8(1).u16(handle).u16(1).data());
    std::lock_guard guard(m_linksLock);
    if (const auto it = m_links.find(handle); it != m_links.end()) {
        if (auto frame = it->second.reassembler.Feed(packet)) it->second.link->OnFrame(frame->cid, std::move(frame->payload));
    } else if (const auto classic = m_classic.find(handle); classic != m_classic.end()) {
        if (auto frame = classic->second.reassembler.Feed(packet)) classic->second.link->OnFrame(frame->cid, std::move(frame->payload));
    }
}

// ---------------------------------------------------------------------------------------------
// Connections
// ---------------------------------------------------------------------------------------------

bool Controller::OnConnectionCommand(std::uint16_t opcode, std::span<const std::uint8_t> params) {
    switch (opcode) {
    case kLeCreateConnection: LeCreateConnection(params); return true;
    case kDisconnect: Disconnect(params); return true;
    case kLeReadRemoteFeatures: {
        Reader r(params);
        const std::uint16_t handle = static_cast<std::uint16_t>(r.u16() & 0x0FFF);  // 12-bit connection handle
        if (!HasLink(handle)) {
            CommandStatus(opcode, kUnknownConnection);
            return true;
        }
        CommandStatus(opcode, Hci::kSuccess);
        LeMeta(kLeReadRemoteFeaturesComplete, Bytes().u8(Hci::kSuccess).u16(handle).le(kLeFeatures, 8).data());
        return true;
    }
    case kReadRemoteVersion: {
        Reader r(params);
        const std::uint16_t handle = static_cast<std::uint16_t>(r.u16() & 0x0FFF);  // 12-bit connection handle
        if (!HasLink(handle)) {
            CommandStatus(opcode, kUnknownConnection);
            return true;
        }
        CommandStatus(opcode, Hci::kSuccess);
        Event(kEvtReadRemoteVersionComplete, Bytes().u8(Hci::kSuccess).u16(handle).u8(kLmpVersion).u16(kCompany).u16(0).data());
        return true;
    }
    case kRemoteNameRequest: {
        // Answered from what the devices advertise or the inquiry found, else from what Windows
        // knows of the device (a paired one).
        Reader r(params);
        const std::uint64_t peer = r.le(6);
        std::string name;
        {
            std::lock_guard guard(m_lock);
            if (const auto it = m_names.find(peer); it != m_names.end()) name = it->second;
        }
        CommandStatus(opcode, Hci::kSuccess);
        auto answer = [this, peer](const std::string& found) {
            // A name request pages the device over BR/EDR, which tells the host its host features
            // (Secure Simple Pairing): without them Android falls back to legacy PIN pairing. This
            // holds for a dual-mode device Android saw only over LE as well.
            if (!found.empty()) Event(kEvtRemoteHostFeaturesNotification, Bytes().le(peer, 6).le(kRemoteHostFeatures, 8).data());
            Bytes complete;
            complete.u8(found.empty() ? kPageTimeout : Hci::kSuccess).le(peer, 6);
            std::vector<std::uint8_t> field(248, 0);
            std::copy_n(found.begin(), std::min<std::size_t>(found.size(), 247), field.begin());
            complete.raw(field);
            Event(kEvtRemoteNameRequestComplete, complete.data());
        };
        if (!name.empty()) {
            answer(name);
        } else {
            Background([this, peer, answer] {
                const std::string found = ClassicLink::WindowsName(peer);
                if (!found.empty()) {
                    std::lock_guard guard(m_lock);
                    m_names[peer] = found;
                }
                answer(found);
            });
        }
        return true;
    }
    case kRemoteNameRequestCancel: {
        Reader r(params);
        const std::uint64_t peer = r.le(6);
        CommandComplete(opcode, Hci::kSuccess, Bytes().le(peer, 6).data());
        return true;
    }
    case kLeStartEncryption: {
        // Android encrypts with the key of its bond (or the pairing's STK). The radio link is
        // Windows' and is encrypted by Windows when the device needs it: report success.
        Reader r(params);
        const std::uint16_t handle = static_cast<std::uint16_t>(r.u16() & 0x0FFF);  // 12-bit connection handle
        LeLink* link = nullptr;
        {
            std::lock_guard guard(m_linksLock);
            if (const auto it = m_links.find(handle); it != m_links.end()) link = it->second.link.get();
            if (!link) {
                CommandStatus(opcode, kUnknownConnection);
                return true;
            }
            CommandStatus(opcode, Hci::kSuccess);
            Event(kEvtEncryptionChange, Bytes().u8(Hci::kSuccess).u16(handle).u8(0x01).data());
            link->OnEncrypted();
        }
        return true;
    }
    case kLeConnectionUpdate: {
        // Windows chooses the connection parameters with the device; report the request as done.
        Reader r(params);
        const std::uint16_t handle = static_cast<std::uint16_t>(r.u16() & 0x0FFF), minInterval = r.u16(), maxInterval = r.u16(), latency = r.u16(), timeout = r.u16();
        (void)minInterval;
        if (!HasLink(handle)) {
            CommandStatus(opcode, kUnknownConnection);
            return true;
        }
        CommandStatus(opcode, Hci::kSuccess);
        LeMeta(kLeConnectionUpdateComplete, Bytes().u8(Hci::kSuccess).u16(handle).u16(maxInterval).u16(latency).u16(timeout).data());
        return true;
    }
    default: return false;
    }
}

void Controller::LeCreateConnection(std::span<const std::uint8_t> params) {
    Reader r(params);
    const std::uint16_t scanInterval = r.u16();
    (void)r.u16();  // scan window
    const std::uint8_t filterPolicy = r.u8();
    std::uint8_t peerType = r.u8();
    std::uint64_t peer = r.le(6);
    const std::uint8_t ownType = r.u8();  // 0 public, 1 random (2/3: controller-generated RPAs, not offered)
    const std::uint16_t interval = r.u16();
    (void)r.u16();  // maximum interval
    const std::uint16_t latency = r.u16(), timeout = r.u16();

    if (m_connecting.exchange(true)) {
        CommandStatus(kLeCreateConnection, Hci::kCommandDisallowed);
        return;
    }
    m_connectCancel = false;
    CommandStatus(kLeCreateConnection, Hci::kSuccess);
    bool acceptList = filterPolicy != 0;
    if (acceptList && scanInterval <= kDirectConnectScanInterval) {
        // Android 15 makes even an app's direct GATT connection (BluetoothDevice.connectGatt) through
        // the Filter Accept List, with the peer address left empty and fast scan parameters. A
        // controller connects to the first listed device it hears; the bridge takes the listed one
        // Windows has seen advertising, or the only one listed. Background connections (slow scan,
        // to bonded devices) keep waiting: Windows connects those itself.
        std::lock_guard guard(m_lock);
        const auto seen = std::ranges::find_if(m_acceptList, [this](const auto& entry) { return m_lastRssi.contains(entry.second); });
        const auto chosen = seen != m_acceptList.end() ? seen : (m_acceptList.size() == 1 ? m_acceptList.begin() : m_acceptList.end());
        if (chosen != m_acceptList.end()) {
            peerType = chosen->first;
            peer = chosen->second;
            acceptList = false;
            Log("le: direct connection through the accept list ({} listed): {:012X}", m_acceptList.size(), peer);
        }
    }
    if (m_connector.joinable()) m_connector.join();  // the previous attempt has reported already
    const unsigned generation = m_generation;
    m_connector = std::jthread([this, generation, acceptList, ownType, peerType, peer, interval, latency, timeout](std::stop_token) {
        std::uint8_t status = kUnknownConnection;
        std::unique_ptr<LeLink> link;
        std::uint16_t handle = 0;
        if (acceptList) {
            // Background connections to bonded devices come with pairing; until then the request
            // waits for its cancellation.
            std::unique_lock guard(m_connectLock);
            m_connectChanged.wait(guard, [this] { return m_connectCancel.load(); });
        } else {
            handle = NewHandle();
            Log("le: connecting to {:012X}", peer);
            auto send = [this, handle](std::uint16_t cid, std::vector<std::uint8_t> payload) {
                for (auto& packet : AclPackets(handle, cid, payload, kLeAclLength)) m_send(Hci::PacketType::Acl, std::move(packet));
            };
            const LinkAddresses addresses{.own = (ownType & 0x01) ? m_randomAddress.load() : m_address,
                                          .ownRandom = (ownType & 0x01) != 0,
                                          .peer = peer,
                                          .peerRandom = (peerType & 0x01) != 0};
            link = LeLink::Connect(addresses, send, [this, handle](std::uint8_t reason) { OnLinkClosed(handle, reason); }, status);
            if (link && m_connectCancel) {
                DestroyLater(std::move(link));
                status = kUnknownConnection;
            }
        }
        if (generation != m_generation) {  // a reset came in between: nobody waits for this
            if (link) DestroyLater(std::move(link));
            m_connecting = false;
            return;
        }
        Bytes complete;
        complete.u8(status).u16(link ? handle : 0).u8(0x00 /* central */).u8(peerType & 0x01).le(peer, 6);
        complete.u16(link ? interval : 0).u16(link ? latency : 0).u16(link ? timeout : 0).u8(0x00);
        std::unique_ptr<LeLink> lost;  // the device left before the link was listed
        if (link) {
            std::lock_guard guard(m_linksLock);
            if (link->Closed()) {
                // Its OnLinkClosed found no handle; under the lock a later one finds it listed.
                lost = std::move(link);
            } else {
                m_links[handle] = Link{std::move(link), {}, peer};
            }
            Log("le: connected to {:012X} as handle 0x{:04X}", peer, handle);
        } else {
            Log("le: connection to {:012X} not established (status 0x{:02X})", peer, status);
        }
        LeMeta(kLeConnectionComplete, complete.data());
        {
            std::lock_guard guard(m_linksLock);
            if (const auto listed = m_links.find(handle); handle && listed != m_links.end() && listed->second.link) listed->second.link->OnAnnounced();
        }
        if (lost) {
            DestroyLater(std::move(lost));
            Event(kEvtDisconnectionComplete, Bytes().u8(Hci::kSuccess).u16(handle).u8(kConnectionTimeout).data());
        }
        m_connecting = false;
    });
}

// LE Filter Accept List: address type (0 public, 1 random; 0xFF anonymous advertisers) and address.
std::vector<std::uint8_t> Controller::LeClearAcceptList(std::span<const std::uint8_t>) {
    std::lock_guard guard(m_lock);
    m_acceptList.clear();
    return {};
}

std::vector<std::uint8_t> Controller::LeAddToAcceptList(std::span<const std::uint8_t> params) {
    Reader r(params);
    const std::uint8_t type = r.u8();
    const std::uint64_t address = r.le(6);
    if (type > 1) return {};  // anonymous advertisers: nobody to connect to
    std::lock_guard guard(m_lock);
    if (std::ranges::find(m_acceptList, std::pair{type, address}) != m_acceptList.end()) return {};
    if (m_acceptList.size() >= kAcceptListSize) throw HciStatus{kMemoryCapacityExceeded};
    m_acceptList.emplace_back(type, address);
    Log("le: accept list + {:012X}{}", address, type ? " (random)" : "");
    return {};
}

std::vector<std::uint8_t> Controller::LeRemoveFromAcceptList(std::span<const std::uint8_t> params) {
    Reader r(params);
    const std::uint8_t type = r.u8();
    const std::uint64_t address = r.le(6);
    std::lock_guard guard(m_lock);
    if (std::erase(m_acceptList, std::pair{type, address})) Log("le: accept list - {:012X}", address);
    return {};
}

std::vector<std::uint8_t> Controller::LeCreateConnectionCancel(std::span<const std::uint8_t>) {
    if (!m_connecting) throw HciStatus{Hci::kCommandDisallowed};
    CancelConnect();
    return {};
}

void Controller::Disconnect(std::span<const std::uint8_t> params) {
    Reader r(params);
    const std::uint16_t handle = static_cast<std::uint16_t>(r.u16() & 0x0FFF);
    const std::uint8_t reason = params.size() >= 3 ? params[2] : 0;
    std::shared_ptr<void> link;
    {
        std::lock_guard guard(m_linksLock);
        if (const auto it = m_links.find(handle); it != m_links.end()) {
            link = std::move(it->second.link);
            m_links.erase(it);
        } else if (const auto classic = m_classic.find(handle); classic != m_classic.end()) {
            link = std::move(classic->second.link);
            m_classic.erase(classic);
        }
    }
    if (!link) {
        CommandStatus(kDisconnect, kUnknownConnection);
        return;
    }
    CommandStatus(kDisconnect, Hci::kSuccess);
    Log("hci: disconnecting handle 0x{:04X} (reason 0x{:02X})", handle, reason);
    DestroyLater(std::move(link));
    Event(kEvtDisconnectionComplete, Bytes().u8(Hci::kSuccess).u16(handle).u8(kLocalHostTerminated).data());
}

void Controller::OnLinkClosed(std::uint16_t handle, std::uint8_t reason) {
    std::unique_ptr<LeLink> link;
    {
        std::lock_guard guard(m_linksLock);
        if (const auto it = m_links.find(handle); it != m_links.end()) {
            link = std::move(it->second.link);
            m_links.erase(it);
        }
    }
    if (!link) return;  // the host disconnected first
    DestroyLater(std::move(link));
    Event(kEvtDisconnectionComplete, Bytes().u8(Hci::kSuccess).u16(handle).u8(reason).data());
}

// Closing a link waits for its threads and WinRT; never do that on the HCI or a WinRT thread.
// (An LeLink or a ClassicLink: its own destructor closes it.)
void Controller::DestroyLater(std::shared_ptr<void> link) {
    if (!link) return;
    Background([link = std::move(link)]() mutable {
        link.reset();  // after this the link never calls back
    });
}

// Work that may block on Windows (and calls back into the controller) on a thread of its own;
// the destructor waits for it.
void Controller::Background(std::function<void()> work) {
    {
        std::lock_guard guard(m_retiringLock);
        ++m_retiring;
    }
    std::thread([this, work = std::move(work)]() mutable {
        work();
        work = nullptr;
        // Notified under the lock: the destructor cannot return (and free the lock) before.
        std::lock_guard guard(m_retiringLock);
        if (--m_retiring == 0) m_retired.notify_all();
    }).detach();
}

bool Controller::HasLink(std::uint16_t handle) {
    std::lock_guard guard(m_linksLock);
    return m_links.contains(handle & 0x0FFF) || m_classic.contains(handle & 0x0FFF);
}

std::uint16_t Controller::NewHandle() {
    std::lock_guard guard(m_linksLock);
    std::uint16_t handle = m_nextHandle;
    while (m_links.contains(handle) || m_classic.contains(handle)) handle = static_cast<std::uint16_t>(handle >= 0x0EFF ? 0x0040 : handle + 1);
    m_nextHandle = static_cast<std::uint16_t>(handle >= 0x0EFF ? 0x0040 : handle + 1);
    return handle;
}

std::vector<std::uint8_t> Controller::ReadRssi(std::span<const std::uint8_t> params) {
    Reader r(params);
    const std::uint16_t handle = static_cast<std::uint16_t>(r.u16() & 0x0FFF);  // 12-bit connection handle
    std::uint64_t address = 0;
    {
        std::lock_guard guard(m_linksLock);
        if (const auto it = m_links.find(handle); it != m_links.end()) address = it->second.address;
        else if (const auto classic = m_classic.find(handle); classic != m_classic.end()) address = classic->second.address;
        else throw HciStatus{kUnknownConnection};
    }
    std::lock_guard guard(m_lock);
    const auto rssi = m_lastRssi.find(address);
    return Bytes().u16(handle).u8(static_cast<std::uint8_t>(rssi != m_lastRssi.end() ? rssi->second : -60)).take();
}

// ---------------------------------------------------------------------------------------------
// Classic (BR/EDR)
// ---------------------------------------------------------------------------------------------

void Controller::StartInquiry(std::span<const std::uint8_t> params) {
    // LAP (3), length in 1.28 s units, the number of responses (0: unlimited).
    const std::uint8_t length = params.size() >= 4 ? params[3] : 8;
    const std::size_t limit = params.size() >= 5 ? params[4] : 0;
    StopInquiry();  // a new inquiry replaces one still running
    {
        std::lock_guard guard(m_lock);
        m_inquiring = true;
        m_inquiryLimit = limit;
        m_inquiryReported.clear();
    }
    m_inquirer.Start();
    const auto duration = std::chrono::milliseconds(std::clamp<int>(length, 1, 0x30) * 1280);
    m_inquiry = std::jthread([this, duration](std::stop_token stop) {
        // The inquiry length is the protocol's own timeout; a cancellation ends the wait at once.
        std::mutex lock;
        std::condition_variable_any nothing;
        std::unique_lock guard(lock);
        (void)nothing.wait_for(guard, stop, duration, [] { return false; });
        if (stop.stop_requested()) return;
        m_inquirer.Stop();
        {
            std::lock_guard state(m_lock);
            m_inquiring = false;
        }
        Event(Hci::kEvtInquiryComplete, Bytes().u8(Hci::kSuccess).data());
    });
}

void Controller::StopInquiry() {
    m_inquiry.request_stop();
    if (m_inquiry.joinable()) m_inquiry.join();
    m_inquirer.Stop();
    std::lock_guard guard(m_lock);
    m_inquiring = false;
}

void Controller::OnClassicDevice(const ClassicDevice& device) {
    std::uint8_t mode = 0;
    {
        std::lock_guard guard(m_lock);
        m_lastRssi[device.address] = device.rssi;
        if (!device.name.empty()) m_names[device.address] = device.name;
        if (!m_inquiring || !m_inquiryReported.insert(device.address).second) return;
        if (m_inquiryLimit && m_inquiryReported.size() > m_inquiryLimit) return;
        mode = m_inquiryMode;
    }
    Log("inquiry: {:012X} \"{}\" class 0x{:06X}{}", device.address, device.name, device.classOfDevice, device.paired ? " (paired with Windows)" : "");
    constexpr std::uint8_t kPageScanR1 = 0x01;
    Bytes result;
    result.u8(1).le(device.address, 6).u8(kPageScanR1);
    if (mode == 0) {
        result.u8(0).u8(0).le(device.classOfDevice, 3).u16(0);
        Event(kEvtInquiryResult, result.data());
        return;
    }
    result.u8(0).le(device.classOfDevice, 3).u16(0).u8(static_cast<std::uint8_t>(device.rssi));
    if (mode == 1) {
        Event(kEvtInquiryResultWithRssi, result.data());
        return;
    }
    // Extended inquiry response: the complete local name, zero-padded to 240 bytes.
    std::vector<std::uint8_t> eir(240, 0);
    const std::size_t nameLength = std::min<std::size_t>(device.name.size(), 238);
    if (nameLength) {
        eir[0] = static_cast<std::uint8_t>(nameLength + 1);
        eir[1] = 0x09;
        std::copy_n(device.name.begin(), nameLength, eir.begin() + 2);
    }
    result.raw(eir);
    Event(kEvtExtendedInquiryResult, result.data());
}

void Controller::CreateConnection(std::span<const std::uint8_t> params) {
    Reader r(params);
    const std::uint64_t peer = r.le(6);  // the packet types, page scan mode and clock offset do not matter to Windows
    {
        std::lock_guard guard(m_linksLock);
        for (const auto& [handle, entry] : m_classic)
            if (entry.address == peer) {
                CommandStatus(kCreateConnection, kConnectionExists);
                return;
            }
    }
    if (m_classicConnecting.exchange(true)) {
        CommandStatus(kCreateConnection, Hci::kCommandDisallowed);
        return;
    }
    m_classicCancel = false;
    m_classicPeer = peer;
    CommandStatus(kCreateConnection, Hci::kSuccess);
    if (m_classicConnector.joinable()) m_classicConnector.join();  // the previous attempt has reported already
    const unsigned generation = m_generation;
    m_classicConnector = std::jthread([this, generation, peer](std::stop_token) {
        const std::uint16_t handle = NewHandle();
        Log("classic: connecting to {:012X}", peer);
        auto send = [this, handle](std::uint16_t cid, std::vector<std::uint8_t> payload) {
            for (auto& packet : AclPackets(handle, cid, payload, kAclLength)) m_send(Hci::PacketType::Acl, std::move(packet));
        };
        auto event = [this](std::uint8_t code, std::vector<std::uint8_t> eventParams) { Event(code, eventParams); };
        std::uint8_t status = kPageTimeout;
        std::unique_ptr<ClassicLink> link = ClassicLink::Connect(peer, handle, send, event, status);
        if (link && m_classicCancel) {
            DestroyLater(std::move(link));
            status = kUnknownConnection;
        }
        if (generation != m_generation) {  // a reset came in between: nobody waits for this
            DestroyLater(std::move(link));
            m_classicConnecting = false;
            return;
        }
        const bool connected = link != nullptr;
        if (connected) {
            std::lock_guard guard(m_linksLock);
            m_classic[handle] = ClassicEntry{std::move(link), {}, peer};
            Log("classic: connected to {:012X} as handle 0x{:04X}", peer, handle);
        } else {
            Log("classic: connection to {:012X} not established (status 0x{:02X})", peer, status);
        }
        Event(kEvtConnectionComplete, Bytes().u8(status).u16(connected ? handle : 0).le(peer, 6).u8(0x01 /* ACL */).u8(0x00).data());
        m_classicConnecting = false;
    });
}

bool Controller::OnClassicCommand(std::uint16_t opcode, std::span<const std::uint8_t> params) {
    Reader r(params);
    // The link of a connection handle or a device address; called with m_linksLock held.
    auto byHandle = [this](std::uint16_t handle) -> ClassicLink* {
        const auto it = m_classic.find(handle & 0x0FFF);
        return it == m_classic.end() ? nullptr : it->second.link.get();
    };
    auto byAddress = [this](std::uint64_t address) -> ClassicLink* {
        for (auto& [handle, entry] : m_classic)
            if (entry.address == address) return entry.link.get();
        return nullptr;
    };
    // Replies to the controller's security questions: Command Complete with the address, then
    // the link carries on.
    auto reply = [&](auto&& action) {
        const std::uint64_t peer = r.le(6);
        CommandComplete(opcode, Hci::kSuccess, Bytes().le(peer, 6).data());
        std::lock_guard guard(m_linksLock);
        if (ClassicLink* link = byAddress(peer)) action(*link);
        return true;
    };
    // A command answered with Command Status and then its own event, for a classic handle.
    auto withLink = [&](std::uint16_t handle, auto&& eventOf) {
        bool known = false;
        {
            std::lock_guard guard(m_linksLock);
            known = byHandle(handle) != nullptr;
        }
        CommandStatus(opcode, known ? Hci::kSuccess : kUnknownConnection);
        if (known) eventOf();
        return true;
    };
    // A per-connection setting answered with Command Complete: status, handle (and `extra`).
    auto setting = [&](std::uint16_t handle, std::vector<std::uint8_t> extra) {
        bool known = false;
        {
            std::lock_guard guard(m_linksLock);
            known = byHandle(handle) != nullptr || m_links.contains(handle & 0x0FFF);
        }
        Bytes answer;
        answer.u16(handle);
        if (known) answer.raw(extra);
        Bytes event;
        event.u8(Hci::kEvtCommandComplete).u8(static_cast<std::uint8_t>(4 + answer.size())).u8(1).u16(opcode).u8(known ? Hci::kSuccess : kUnknownConnection).raw(answer.data());
        m_send(Hci::PacketType::Event, event.take());
        return true;
    };

    switch (opcode) {
    case kCreateConnection: CreateConnection(params); return true;
    case kCreateConnectionCancel: {
        const std::uint64_t peer = r.le(6);
        const bool pending = m_classicConnecting && m_classicPeer == peer;
        if (pending) m_classicCancel = true;
        Bytes event;
        event.u8(Hci::kEvtCommandComplete).u8(10).u8(1).u16(opcode).u8(pending ? Hci::kSuccess : kUnknownConnection).le(peer, 6);
        m_send(Hci::PacketType::Event, event.take());
        return true;
    }
    case kAuthenticationRequested: {
        const std::uint16_t handle = r.u16();
        std::lock_guard guard(m_linksLock);
        ClassicLink* link = byHandle(handle);
        CommandStatus(opcode, link ? Hci::kSuccess : kUnknownConnection);
        if (link) link->Authenticate();
        return true;
    }
    case kSetEncryption: {
        // The radio link is Windows'; Windows encrypts it with the device. Report what Android asked.
        const std::uint16_t handle = r.u16();
        const std::uint8_t enable = r.u8();
        return withLink(handle, [&] { Event(kEvtEncryptionChange, Bytes().u8(Hci::kSuccess).u16(handle & 0x0FFF).u8(enable ? 0x01 : 0x00).data()); });
    }
    case kLinkKeyReply: return reply([](ClassicLink& link) { link.LinkKeyReply(true); });
    case kLinkKeyNegativeReply: return reply([](ClassicLink& link) { link.LinkKeyReply(false); });
    case kIoCapabilityReply: return reply([](ClassicLink& link) { link.IoCapabilityReply(true); });
    case kIoCapabilityNegativeReply: return reply([](ClassicLink& link) { link.IoCapabilityReply(false); });
    case kUserConfirmationReply: return reply([](ClassicLink& link) { link.UserConfirmation(true); });
    case kUserConfirmationNegativeReply: return reply([](ClassicLink& link) { link.UserConfirmation(false); });
    case kUserPasskeyReply:
    case kUserPasskeyNegativeReply: return reply([](ClassicLink&) {});  // never asked: Windows' passkeys come as PIN requests
    case kPinCodeReply: {
        const std::uint64_t peer = r.le(6);
        const std::size_t length = std::min<std::size_t>(r.u8(), 16);
        const auto pin = r.bytes(16);
        CommandComplete(opcode, Hci::kSuccess, Bytes().le(peer, 6).data());
        std::lock_guard guard(m_linksLock);
        if (ClassicLink* link = byAddress(peer)) link->PinCode(std::string(pin.begin(), pin.begin() + static_cast<std::ptrdiff_t>(length)));
        return true;
    }
    case kPinCodeNegativeReply: return reply([](ClassicLink& link) { link.PinCode(std::nullopt); });
    case kReadRemoteFeatures: {
        const std::uint16_t handle = r.u16();
        return withLink(handle, [&] { Event(kEvtReadRemoteFeaturesComplete, Bytes().u8(Hci::kSuccess).u16(handle & 0x0FFF).le(kLmpFeaturesPage0, 8).data()); });
    }
    case kReadRemoteExtendedFeatures: {
        const std::uint16_t handle = r.u16();
        const std::uint8_t page = r.u8();
        const std::uint64_t features = page == 0 ? kLmpFeaturesPage0 : page == 1 ? kRemoteHostFeatures : 0;
        return withLink(handle, [&] {
            Event(kEvtReadRemoteExtendedFeaturesComplete, Bytes().u8(Hci::kSuccess).u16(handle & 0x0FFF).u8(page).u8(1).le(features, 8).data());
        });
    }
    case kReadClockOffset: {
        const std::uint16_t handle = r.u16();
        return withLink(handle, [&] { Event(kEvtReadClockOffsetComplete, Bytes().u8(Hci::kSuccess).u16(handle & 0x0FFF).u16(0).data()); });
    }
    case kChangePacketType: {
        const std::uint16_t handle = r.u16(), types = r.u16();
        return withLink(handle, [&] { Event(kEvtPacketTypeChanged, Bytes().u8(Hci::kSuccess).u16(handle & 0x0FFF).u16(types).data()); });
    }
    case kSniffMode: {
        const std::uint16_t handle = r.u16(), maxInterval = r.u16();
        return withLink(handle, [&] { Event(kEvtModeChange, Bytes().u8(Hci::kSuccess).u16(handle & 0x0FFF).u8(0x02).u16(maxInterval).data()); });
    }
    case kExitSniffMode: {
        const std::uint16_t handle = r.u16();
        return withLink(handle, [&] { Event(kEvtModeChange, Bytes().u8(Hci::kSuccess).u16(handle & 0x0FFF).u8(0x00).u16(0).data()); });
    }
    case kRoleDiscovery: return setting(r.u16(), {0x00});  // central
    case kReadLinkPolicy: return setting(r.u16(), Bytes().u16(0x0005).take());  // role switch, sniff
    case kReadSupervisionTimeout: return setting(r.u16(), Bytes().u16(0x7D00).take());
    case kReadEncryptionKeySize: return setting(r.u16(), {16});
    case kWriteLinkPolicy:
    case kSniffSubrating:
    case kWriteFlushTimeout:
    case kWriteSupervisionTimeout: return setting(r.u16(), {});
    default: return false;
    }
}

// The controller keeps no link keys (Android's stack holds them): nothing to delete.
std::vector<std::uint8_t> Controller::DeleteStoredLinkKey(std::span<const std::uint8_t>) { return Bytes().u16(0).take(); }

std::vector<std::uint8_t> Controller::ReadInquiryMode(std::span<const std::uint8_t>) {
    std::lock_guard guard(m_lock);
    return {m_inquiryMode};
}

std::vector<std::uint8_t> Controller::WriteInquiryMode(std::span<const std::uint8_t> params) {
    Reader r(params);
    const std::uint8_t mode = r.u8();
    if (mode > 2) throw HciStatus{Hci::kInvalidParameters};
    std::lock_guard guard(m_lock);
    m_inquiryMode = mode;
    return {};
}

// ---------------------------------------------------------------------------------------------
// Events to the host
// ---------------------------------------------------------------------------------------------

void Controller::CommandComplete(std::uint16_t opcode, std::uint8_t status, std::span<const std::uint8_t> params) {
    // Unsuccessful commands return only the status; "unknown command" has nothing else to say.
    const bool withParams = status == Hci::kSuccess;
    Bytes event;
    event.u8(Hci::kEvtCommandComplete).u8(static_cast<std::uint8_t>(4 + (withParams ? params.size() : 0)));
    event.u8(1).u16(opcode).u8(status);
    if (withParams) event.raw(params);
    m_send(Hci::PacketType::Event, event.take());
}

void Controller::CommandStatus(std::uint16_t opcode, std::uint8_t status) {
    Bytes event;
    event.u8(Hci::kEvtCommandStatus).u8(4).u8(status).u8(1).u16(opcode);
    m_send(Hci::PacketType::Event, event.take());
}

void Controller::Event(std::uint8_t code, std::span<const std::uint8_t> params) {
    Bytes event;
    event.u8(code).u8(static_cast<std::uint8_t>(params.size())).raw(params);
    m_send(Hci::PacketType::Event, event.take());
}

void Controller::LeMeta(std::uint8_t subevent, std::span<const std::uint8_t> params) {
    Bytes event;
    event.u8(Hci::kEvtLeMeta).u8(static_cast<std::uint8_t>(1 + params.size())).u8(subevent).raw(params);
    m_send(Hci::PacketType::Event, event.take());
}

void Controller::OnAdvertisement(const Advertisement& report) {
    {
        std::lock_guard guard(m_lock);
        m_lastRssi[report.address] = report.rssi;
        if (std::string name = AdvertisedName(report.data); !name.empty()) m_names[report.address] = std::move(name);
        if (!m_scanning) return;
        if (!m_activeScan && report.eventType == Hci::kScanRsp) return;
        if (m_filterDuplicates) {
            auto& last = m_reported[{report.address, report.eventType}];
            if (last == report.data && !last.empty()) return;
            last = report.data;
        }
    }
    Bytes params;
    params.u8(1)  // one report
        .u8(report.eventType)
        .u8(report.randomAddress ? 0x01 : 0x00)
        .le(report.address, 6)
        .u8(static_cast<std::uint8_t>(report.data.size()))
        .raw(report.data)
        .u8(static_cast<std::uint8_t>(report.rssi));
    LeMeta(Hci::kLeAdvertisingReport, params.data());
}

// ---------------------------------------------------------------------------------------------
// Command handlers: the Command Complete parameters after the status
// ---------------------------------------------------------------------------------------------

std::vector<std::uint8_t> Controller::Ok(std::span<const std::uint8_t>) { return {}; }

std::vector<std::uint8_t> Controller::Reset(std::span<const std::uint8_t>) {
    m_scanner.Stop();
    StopInquiry();
    // Connections end with a reset (the HAL sends one when Bluetooth is turned off); a connection
    // attempt in progress is dropped without an event (its generation is gone).
    ++m_generation;
    CancelConnect();
    m_classicCancel = true;
    {
        std::lock_guard guard(m_linksLock);
        for (auto& entry : m_links) DestroyLater(std::move(entry.second.link));
        for (auto& entry : m_classic) DestroyLater(std::move(entry.second.link));
        m_links.clear();
        m_classic.clear();
    }
    std::lock_guard guard(m_lock);
    m_scanning = false;
    m_filterDuplicates = false;
    m_activeScan = true;
    m_reported.clear();
    m_inquiryMode = 0;
    Log("hci: reset");
    return {};
}

std::vector<std::uint8_t> Controller::ReadLocalName(std::span<const std::uint8_t>) {
    std::lock_guard guard(m_lock);
    std::vector<std::uint8_t> name(248, 0);
    std::copy_n(m_localName.begin(), std::min<std::size_t>(m_localName.size(), 247), name.begin());
    return name;
}

std::vector<std::uint8_t> Controller::WriteLocalName(std::span<const std::uint8_t> params) {
    Reader r(params);
    const auto bytes = r.bytes(std::min<std::size_t>(248, params.size()));
    std::lock_guard guard(m_lock);
    m_localName.assign(bytes.begin(), std::ranges::find(bytes, std::uint8_t{0}));
    Log("hci: local name \"{}\"", m_localName);
    return {};
}

std::vector<std::uint8_t> Controller::ReadScanEnable(std::span<const std::uint8_t>) { return {0x00}; }

std::vector<std::uint8_t> Controller::ReadClassOfDevice(std::span<const std::uint8_t>) {
    return Bytes().le(0x0C010C, 3).take();  // computer, laptop
}

std::vector<std::uint8_t> Controller::ReadVoiceSetting(std::span<const std::uint8_t>) { return Bytes().u16(0x0060).take(); }

std::vector<std::uint8_t> Controller::ReadNumberOfSupportedIac(std::span<const std::uint8_t>) { return {0x01}; }

std::vector<std::uint8_t> Controller::ReadCurrentIacLap(std::span<const std::uint8_t>) {
    return Bytes().u8(1).le(0x9E8B33, 3).take();  // general inquiry access code
}

std::vector<std::uint8_t> Controller::ReadInquiryResponseTxPower(std::span<const std::uint8_t>) { return {0x00}; }

std::vector<std::uint8_t> Controller::ReadLeHostSupport(std::span<const std::uint8_t>) { return {0x01, 0x00}; }

std::vector<std::uint8_t> Controller::ReadDefaultLinkPolicy(std::span<const std::uint8_t>) { return Bytes().u16(0x0005).take(); }

std::vector<std::uint8_t> Controller::ReadLocalVersion(std::span<const std::uint8_t>) {
    return Bytes().u8(kHciVersion).u16(kHciRevision).u8(kLmpVersion).u16(kCompany).u16(kLmpSubversion).take();
}

std::vector<std::uint8_t> Controller::ReadLocalCommands(std::span<const std::uint8_t>) {
    return {m_supportedCommands.begin(), m_supportedCommands.end()};
}

std::vector<std::uint8_t> Controller::ReadLocalFeatures(std::span<const std::uint8_t>) { return Bytes().le(kLmpFeaturesPage0, 8).take(); }

std::vector<std::uint8_t> Controller::ReadLocalExtendedFeatures(std::span<const std::uint8_t> params) {
    Reader r(params);
    const std::uint8_t page = r.u8();
    // Page 1 holds the host's features (the host sets them through its own commands).
    const std::uint64_t features = page == 0 ? kLmpFeaturesPage0 : page == 1 ? 0x0F : page == 2 ? kLmpFeaturesPage2 : 0;
    return Bytes().u8(page).u8(2).le(features, 8).take();
}

std::vector<std::uint8_t> Controller::ReadBufferSize(std::span<const std::uint8_t>) {
    return Bytes().u16(kAclLength).u8(kScoLength).u16(kAclCount).u16(kScoCount).take();
}

std::vector<std::uint8_t> Controller::ReadBdAddr(std::span<const std::uint8_t>) { return Bytes().le(m_address, 6).take(); }

std::vector<std::uint8_t> Controller::LeReadBufferSize(std::span<const std::uint8_t>) {
    return Bytes().u16(kLeAclLength).u8(kLeAclCount).take();
}

std::vector<std::uint8_t> Controller::LeReadLocalFeatures(std::span<const std::uint8_t>) { return Bytes().le(kLeFeatures, 8).take(); }

std::vector<std::uint8_t> Controller::LeReadAdvertisingTxPower(std::span<const std::uint8_t>) { return {0x00}; }

std::vector<std::uint8_t> Controller::LeSetScanParameters(std::span<const std::uint8_t> params) {
    Reader r(params);
    const std::uint8_t type = r.u8();
    std::lock_guard guard(m_lock);
    m_activeScan = type == 0x01;
    return {};
}

std::vector<std::uint8_t> Controller::LeSetScanEnable(std::span<const std::uint8_t> params) {
    Reader r(params);
    const bool enable = r.u8() != 0;
    const bool filter = r.u8() != 0;
    bool active = true;
    {
        std::lock_guard guard(m_lock);
        m_scanning = enable;
        m_filterDuplicates = filter;
        m_reported.clear();
        active = m_activeScan;
    }
    if (enable) m_scanner.Start(active);
    else m_scanner.Stop();
    return {};
}

std::vector<std::uint8_t> Controller::LeReadAcceptListSize(std::span<const std::uint8_t>) { return {kAcceptListSize}; }

std::vector<std::uint8_t> Controller::LeEncrypt(std::span<const std::uint8_t> params) {
    Reader r(params);
    Block key, plaintext;
    std::ranges::copy(r.bytes(16), key.begin());
    std::ranges::copy(r.bytes(16), plaintext.begin());
    const Block result = SecurityE(key, plaintext);
    return {result.begin(), result.end()};
}

std::vector<std::uint8_t> Controller::LeRand(std::span<const std::uint8_t>) {
    std::vector<std::uint8_t> random(8);
    RandomBytes(random);
    return random;
}

std::vector<std::uint8_t> Controller::LeSetRandomAddress(std::span<const std::uint8_t> params) {
    Reader r(params);
    m_randomAddress = r.le(6);
    return {};
}

std::vector<std::uint8_t> Controller::LeReadSupportedStates(std::span<const std::uint8_t>) {
    return Bytes().le(kLeSupportedStates, 8).take();
}

}  // namespace WN::Bt
