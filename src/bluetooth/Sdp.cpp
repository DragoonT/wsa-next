// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "bluetooth/Sdp.h"
#include <algorithm>

namespace WN::Bt::Sdp {
namespace {

// PDU IDs and error codes (Core Vol 3 Part B 4.2 - 4.7).
enum : std::uint8_t {
    kErrorResponse = 0x01, kSearchRequest = 0x02, kSearchResponse = 0x03, kAttributeRequest = 0x04, kAttributeResponse = 0x05,
    kSearchAttributeRequest = 0x06, kSearchAttributeResponse = 0x07,
};
enum : std::uint16_t {
    kInvalidRecordHandle = 0x0002, kInvalidSyntax = 0x0003, kInvalidPduSize = 0x0004, kInvalidContinuation = 0x0005,
};
constexpr std::uint32_t kFirstHandle = 0x00010000;
constexpr std::size_t kPduHeader = 5;  // PDU ID, transaction ID, parameter length

std::uint16_t Be16(std::span<const std::uint8_t> p) { return static_cast<std::uint16_t>((p[0] << 8) | p[1]); }
std::uint32_t Be32(std::span<const std::uint8_t> p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) | (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}
void PutBe16(Bytes& out, std::size_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v));
}
void PutBe32(Bytes& out, std::size_t v) {
    PutBe16(out, (v >> 16) & 0xFFFF);
    PutBe16(out, v & 0xFFFF);
}

// A data element of `type` with a variable-length value (sequences, text).
Bytes Variable(std::uint8_t type, std::span<const std::uint8_t> content) {
    Bytes out;
    if (content.size() < 0x100) {
        out = {static_cast<std::uint8_t>((type << 3) | 5), static_cast<std::uint8_t>(content.size())};
    } else if (content.size() < 0x10000) {
        out = {static_cast<std::uint8_t>((type << 3) | 6)};
        PutBe16(out, content.size());
    } else {
        out = {static_cast<std::uint8_t>((type << 3) | 7)};
        PutBe32(out, content.size());
    }
    out.insert(out.end(), content.begin(), content.end());
    return out;
}

void CollectUuids(std::span<const std::uint8_t> data, std::vector<Uuid128>& out, int depth) {
    if (depth > 8) return;  // nesting this deep is not a real record
    while (!data.empty()) {
        const auto element = Parse(data);
        if (!element) return;
        if (const auto uuid = ToUuid(*element)) out.push_back(*uuid);
        if (element->type == 6 || element->type == 7) CollectUuids(element->value, out, depth + 1);
        data = data.subspan(element->size);
    }
}

// A protocol descriptor ("sequence: protocol UUID, parameters...") naming RFCOMM: its channel.
std::uint8_t FindRfcomm(std::span<const std::uint8_t> data, int depth) {
    if (depth > 4) return 0;
    const auto items = Items(data);
    if (!items) return 0;
    if (items->size() >= 2 && ToUuid((*items)[0]) == FromShort(kUuidRfcomm) && (*items)[1].type == 1 && (*items)[1].value.size() == 1)
        return (*items)[1].value[0];
    for (const Element& item : *items)
        if (item.type == 6 || item.type == 7)
            if (const std::uint8_t channel = FindRfcomm(item.value, depth + 1)) return channel;
    return 0;
}

// The UUIDs of a service search pattern (1 to 12 of them).
std::optional<std::vector<Uuid128>> Pattern(const Element& element) {
    if (element.type != 6) return std::nullopt;
    const auto items = Items(element.value);
    if (!items || items->empty() || items->size() > 12) return std::nullopt;
    std::vector<Uuid128> uuids;
    for (const Element& item : *items) {
        const auto uuid = ToUuid(item);
        if (!uuid) return std::nullopt;
        uuids.push_back(*uuid);
    }
    return uuids;
}

// An attribute ID list: single IDs (uint16) and ranges (uint32: first << 16 | last).
std::optional<std::vector<std::pair<std::uint16_t, std::uint16_t>>> AttributeRanges(const Element& element) {
    if (element.type != 6) return std::nullopt;
    const auto items = Items(element.value);
    if (!items || items->empty()) return std::nullopt;
    std::vector<std::pair<std::uint16_t, std::uint16_t>> ranges;
    for (const Element& item : *items) {
        if (item.type != 1) return std::nullopt;
        if (item.value.size() == 2) {
            const std::uint16_t id = Be16(item.value);
            ranges.emplace_back(id, id);
        } else if (item.value.size() == 4) {
            const std::uint32_t range = Be32(item.value);
            ranges.emplace_back(static_cast<std::uint16_t>(range >> 16), static_cast<std::uint16_t>(range));
        } else {
            return std::nullopt;
        }
    }
    return ranges;
}

bool Matches(const Record& record, const std::vector<Uuid128>& pattern) {
    const std::vector<Uuid128> uuids = record.Uuids();
    return std::ranges::all_of(pattern, [&](const Uuid128& u) { return std::ranges::find(uuids, u) != uuids.end(); });
}

// The record's attributes in the ranges, as an attribute list (sequence of ID, value pairs).
Bytes AttributeList(const Record& record, const std::vector<std::pair<std::uint16_t, std::uint16_t>>& ranges) {
    Bytes content;
    for (const auto& [id, value] : record.attributes) {
        if (!std::ranges::any_of(ranges, [id](const auto& r) { return id >= r.first && id <= r.second; })) continue;
        const Bytes idElement = UInt16(id);
        content.insert(content.end(), idElement.begin(), idElement.end());
        content.insert(content.end(), value.begin(), value.end());
    }
    return Variable(6, content);
}

Bytes Response(std::uint8_t pdu, std::uint16_t transaction, const Bytes& params) {
    Bytes out{pdu};
    PutBe16(out, transaction);
    PutBe16(out, params.size());
    out.insert(out.end(), params.begin(), params.end());
    return out;
}

Bytes Error(std::uint16_t transaction, std::uint16_t code) {
    Bytes params;
    PutBe16(params, code);
    return Response(kErrorResponse, transaction, params);
}

// Continuation state of this server: four bytes, the offset (or index) to go on from, so any size
// of answer fits. kContinuationRoom is its length byte and the offset.
constexpr std::size_t kContinuationRoom = 5;

std::optional<std::size_t> Continuation(std::span<const std::uint8_t> rest) {
    if (rest.empty()) return std::nullopt;
    if (rest[0] == 0) return 0;
    if (rest[0] != 4 || rest.size() < kContinuationRoom) return std::nullopt;
    return Be32(rest.subspan(1));
}

void PutContinuation(Bytes& out, std::size_t next, std::size_t total) {
    if (next >= total) {
        out.push_back(0);
        return;
    }
    out.push_back(4);
    PutBe32(out, next);
}

}  // namespace

Uuid128 FromShort(std::uint32_t value) {
    Uuid128 u{0, 0, 0, 0, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB};
    u[0] = static_cast<std::uint8_t>(value >> 24);
    u[1] = static_cast<std::uint8_t>(value >> 16);
    u[2] = static_cast<std::uint8_t>(value >> 8);
    u[3] = static_cast<std::uint8_t>(value);
    return u;
}

Bytes UInt8(std::uint8_t value) { return {0x08, value}; }
Bytes UInt16(std::uint16_t value) { return {0x09, static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)}; }
Bytes UInt32(std::uint32_t value) {
    Bytes out{0x0A};
    PutBe32(out, value);
    return out;
}
Bytes UuidShort(std::uint16_t value) { return {0x19, static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value)}; }
Bytes Uuid(const Uuid128& value) {
    Bytes out{0x1C};
    out.insert(out.end(), value.begin(), value.end());
    return out;
}
Bytes Text(std::string_view value) {
    return Variable(4, std::span(reinterpret_cast<const std::uint8_t*>(value.data()), value.size()));
}
Bytes Sequence(std::span<const Bytes> items) {
    Bytes content;
    for (const Bytes& item : items) content.insert(content.end(), item.begin(), item.end());
    return Variable(6, content);
}

std::optional<Element> Parse(std::span<const std::uint8_t> data) {
    if (data.empty()) return std::nullopt;
    const std::uint8_t type = data[0] >> 3, index = data[0] & 0x07;
    if (type > 8) return std::nullopt;
    std::size_t header = 1, size = 0;
    if (type == 0) {
        if (index != 0) return std::nullopt;
    } else if (index <= 4) {
        size = std::size_t{1} << index;
    } else if (index == 5) {
        if (data.size() < 2) return std::nullopt;
        header = 2;
        size = data[1];
    } else if (index == 6) {
        if (data.size() < 3) return std::nullopt;
        header = 3;
        size = Be16(data.subspan(1));
    } else {
        if (data.size() < 5) return std::nullopt;
        header = 5;
        size = Be32(data.subspan(1));
    }
    if (size > data.size() - header) return std::nullopt;
    return Element{type, data.subspan(header, size), header + size};
}

std::optional<std::vector<Element>> Items(std::span<const std::uint8_t> value) {
    std::vector<Element> items;
    while (!value.empty()) {
        const auto element = Parse(value);
        if (!element) return std::nullopt;
        items.push_back(*element);
        value = value.subspan(element->size);
    }
    return items;
}

std::optional<Uuid128> ToUuid(const Element& element) {
    if (element.type != 3) return std::nullopt;
    if (element.value.size() == 2) return FromShort(Be16(element.value));
    if (element.value.size() == 4) return FromShort(Be32(element.value));
    if (element.value.size() != 16) return std::nullopt;
    Uuid128 u;
    std::ranges::copy(element.value, u.begin());
    return u;
}

std::vector<Uuid128> Record::Uuids() const {
    std::vector<Uuid128> out;
    for (const auto& [id, value] : attributes) CollectUuids(value, out, 0);
    return out;
}

std::uint8_t Record::RfcommChannel() const {
    const auto it = attributes.find(kProtocolDescriptorList);
    if (it == attributes.end()) return 0;
    const auto element = Parse(it->second);
    if (!element || (element->type != 6 && element->type != 7)) return 0;
    return FindRfcomm(element->value, 0);
}

Server::Server(std::vector<Record> records) : m_records(std::move(records)) {
    std::uint32_t handle = kFirstHandle;
    for (Record& record : m_records) record.attributes[kRecordHandle] = UInt32(handle++);
}

std::vector<Uuid128> Server::Missing(std::span<const std::uint8_t> request) const {
    if (request.size() < kPduHeader || (request[0] != kSearchRequest && request[0] != kSearchAttributeRequest)) return {};
    const auto element = Parse(request.subspan(kPduHeader));
    auto pattern = element ? Pattern(*element) : std::nullopt;
    if (!pattern || std::ranges::any_of(m_records, [&](const Record& record) { return Matches(record, *pattern); })) return {};
    return *std::move(pattern);
}

Bytes Server::Handle(std::span<const std::uint8_t> request, std::size_t mtu) const {
    if (request.size() < kPduHeader) return Error(0, kInvalidPduSize);
    const std::uint8_t pdu = request[0];
    const std::uint16_t transaction = Be16(request.subspan(1));
    const std::size_t length = Be16(request.subspan(3));
    if (length > request.size() - kPduHeader) return Error(transaction, kInvalidPduSize);
    std::span<const std::uint8_t> params = request.subspan(kPduHeader, length);
    mtu = std::max<std::size_t>(mtu, 48);  // L2CAP's minimum MTU

    auto element = [&params]() -> std::optional<Element> {
        auto e = Parse(params);
        if (e) params = params.subspan(e->size);
        return e;
    };
    auto u16 = [&params]() -> std::optional<std::uint16_t> {
        if (params.size() < 2) return std::nullopt;
        const std::uint16_t v = Be16(params);
        params = params.subspan(2);
        return v;
    };

    if (pdu == kSearchRequest) {
        const auto patternElement = element();
        const auto pattern = patternElement ? Pattern(*patternElement) : std::nullopt;
        const auto maxCount = u16();
        const auto offset = Continuation(params);
        if (!pattern || !maxCount || !offset) return Error(transaction, kInvalidSyntax);
        std::vector<std::uint32_t> handles;
        for (std::size_t i = 0; i < m_records.size(); ++i)
            if (Matches(m_records[i], *pattern)) handles.push_back(kFirstHandle + static_cast<std::uint32_t>(i));
        if (handles.size() > *maxCount) handles.resize(*maxCount);
        if (*offset > handles.size()) return Error(transaction, kInvalidContinuation);
        const std::size_t perAnswer = std::max<std::size_t>((mtu - kPduHeader - 4 - kContinuationRoom) / 4, 1);
        const std::size_t count = std::min(perAnswer, handles.size() - *offset);
        Bytes out;
        PutBe16(out, handles.size());
        PutBe16(out, count);
        for (std::size_t i = 0; i < count; ++i) PutBe32(out, handles[*offset + i]);
        PutContinuation(out, *offset + count, handles.size());
        return Response(kSearchResponse, transaction, out);
    }

    if (pdu != kAttributeRequest && pdu != kSearchAttributeRequest) return Error(transaction, kInvalidSyntax);

    Bytes full;
    if (pdu == kAttributeRequest) {
        if (params.size() < 4) return Error(transaction, kInvalidSyntax);
        const std::uint32_t handle = Be32(params);
        params = params.subspan(4);
        const auto maxBytes = u16();
        const auto rangesElement = element();
        const auto ranges = rangesElement ? AttributeRanges(*rangesElement) : std::nullopt;
        if (!maxBytes || !ranges) return Error(transaction, kInvalidSyntax);
        if (handle < kFirstHandle || handle - kFirstHandle >= m_records.size()) return Error(transaction, kInvalidRecordHandle);
        full = AttributeList(m_records[handle - kFirstHandle], *ranges);
        const auto offset = Continuation(params);
        if (!offset || *offset > full.size()) return Error(transaction, kInvalidContinuation);
        const std::size_t room = std::min<std::size_t>(std::max<std::uint16_t>(*maxBytes, 7), mtu - kPduHeader - 2 - kContinuationRoom);
        const std::size_t count = std::min(room, full.size() - *offset);
        Bytes out;
        PutBe16(out, count);
        out.insert(out.end(), full.begin() + static_cast<std::ptrdiff_t>(*offset), full.begin() + static_cast<std::ptrdiff_t>(*offset + count));
        PutContinuation(out, *offset + count, full.size());
        return Response(kAttributeResponse, transaction, out);
    }

    const auto patternElement = element();
    const auto pattern = patternElement ? Pattern(*patternElement) : std::nullopt;
    const auto maxBytes = u16();
    const auto rangesElement = element();
    const auto ranges = rangesElement ? AttributeRanges(*rangesElement) : std::nullopt;
    if (!pattern || !maxBytes || !ranges) return Error(transaction, kInvalidSyntax);
    Bytes lists;
    for (const Record& record : m_records) {
        if (!Matches(record, *pattern)) continue;
        const Bytes list = AttributeList(record, *ranges);
        if (list.size() > 2) lists.insert(lists.end(), list.begin(), list.end());  // records without such attributes are left out
    }
    full = Variable(6, lists);
    const auto offset = Continuation(params);
    if (!offset || *offset > full.size()) return Error(transaction, kInvalidContinuation);
    const std::size_t room = std::min<std::size_t>(std::max<std::uint16_t>(*maxBytes, 7), mtu - kPduHeader - 2 - kContinuationRoom);
    const std::size_t count = std::min(room, full.size() - *offset);
    Bytes out;
    PutBe16(out, count);
    out.insert(out.end(), full.begin() + static_cast<std::ptrdiff_t>(*offset), full.begin() + static_cast<std::ptrdiff_t>(*offset + count));
    PutContinuation(out, *offset + count, full.size());
    return Response(kSearchAttributeResponse, transaction, out);
}

}  // namespace WN::Bt::Sdp
