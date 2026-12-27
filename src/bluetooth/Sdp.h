// WSA-Next © 2026 Marek Wesołowski - wesmar
// SDP (Bluetooth Core Vol 3 Part B) for classic links: the remote device's service records, as
// Windows read them from the device, served to Android's SDP client. Attribute values stay in
// their encoded form (data elements, header included); the server answers Service Search,
// Service Attribute and Service Search Attribute requests and splits long answers with
// continuation states.
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace WN::Bt::Sdp {

using Bytes = std::vector<std::uint8_t>;
using Uuid128 = std::array<std::uint8_t, 16>;  // most significant byte first, as SDP sends it

// A 16- or 32-bit UUID on the Bluetooth base UUID.
Uuid128 FromShort(std::uint32_t value);

// Well-known attribute IDs and UUIDs.
inline constexpr std::uint16_t kRecordHandle = 0x0000, kServiceClassIdList = 0x0001, kProtocolDescriptorList = 0x0004,
                               kBrowseGroupList = 0x0005, kServiceName = 0x0100;
inline constexpr std::uint16_t kUuidL2cap = 0x0100, kUuidRfcomm = 0x0003, kUuidPublicBrowseRoot = 0x1002;

// Data elements, encoded with their header.
Bytes UInt8(std::uint8_t value);
Bytes UInt16(std::uint16_t value);
Bytes UInt32(std::uint32_t value);
Bytes UuidShort(std::uint16_t value);
Bytes Uuid(const Uuid128& value);
Bytes Text(std::string_view value);
Bytes Sequence(std::span<const Bytes> items);

// One parsed data element: its type (0 nil, 1 uint, 2 int, 3 UUID, 4 text, 5 bool, 6 sequence,
// 7 alternative, 8 URL), its value bytes and the size of the whole element.
struct Element {
    std::uint8_t type = 0;
    std::span<const std::uint8_t> value;
    std::size_t size = 0;
};
std::optional<Element> Parse(std::span<const std::uint8_t> data);
// The elements of a sequence's value; nullopt when one is malformed.
std::optional<std::vector<Element>> Items(std::span<const std::uint8_t> value);
// A UUID element's value as 128 bits.
std::optional<Uuid128> ToUuid(const Element& element);

struct Record {
    std::map<std::uint16_t, Bytes> attributes;  // attribute ID -> encoded value

    // Every UUID in the record's values (what a service search pattern is matched against).
    [[nodiscard]] std::vector<Uuid128> Uuids() const;
    // The RFCOMM server channel of its protocol descriptor list, 0 when it has none.
    [[nodiscard]] std::uint8_t RfcommChannel() const;
};

class Server {
public:
    // Handles are assigned here (0x00010000 upwards) and written as attribute 0x0000.
    explicit Server(std::vector<Record> records);

    // One SDP request PDU; returns the response PDU. `mtu` is the client's L2CAP MTU: no answer
    // is longer.
    [[nodiscard]] Bytes Handle(std::span<const std::uint8_t> request, std::size_t mtu) const;

    // The UUIDs a service search asks for when no record has them; empty for any other request.
    [[nodiscard]] std::vector<Uuid128> Missing(std::span<const std::uint8_t> request) const;

private:
    std::vector<Record> m_records;
};

}  // namespace WN::Bt::Sdp
