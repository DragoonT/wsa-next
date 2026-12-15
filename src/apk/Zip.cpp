// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "apk/Zip.h"
#include "resources/resource.h"
#include "support/Text.h"
#include <algorithm>
#include <cstring>

extern "C" {
#include "puff.h"
}

namespace WN::Apk {
namespace {

constexpr std::uint32_t kEndSignature = 0x06054b50;
constexpr std::uint32_t kEnd64Signature = 0x06064b50;
constexpr std::uint32_t kEnd64LocatorSignature = 0x07064b50;
constexpr std::uint32_t kCentralSignature = 0x02014b50;
constexpr std::uint32_t kLocalSignature = 0x04034b50;
constexpr std::size_t kEndSize = 22, kLocatorSize = 20, kEnd64Size = 56, kCentralSize = 46, kLocalSize = 30;
constexpr std::size_t kMaxEntries = 200000;

std::uint16_t U16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | p[1] << 8); }
std::uint32_t U32(const std::uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24; }
std::uint64_t U64(const std::uint8_t* p) { return U32(p) | static_cast<std::uint64_t>(U32(p + 4)) << 32; }

std::wstring Damaged() { return Text::Get(IDS_APK_BAD_ZIP); }

}  // namespace

Result<Zip> Zip::Open(const std::filesystem::path& file) {
    Zip zip;
    zip.m_file = std::make_shared<FileHandle>(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!*zip.m_file) return Fail(ErrorText(Text::Format(IDS_APK_CTX_READ, file.filename().wstring()), GetLastError()));
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(zip.m_file->get(), &size)) return Fail(ErrorText(Text::Format(IDS_APK_CTX_READ, file.filename().wstring()), GetLastError()));
    zip.m_length = static_cast<std::uint64_t>(size.QuadPart);
    if (auto r = zip.Load(); !r) return std::unexpected(r.error());
    return zip;
}

Result<Zip> Zip::Open(Reader reader, std::uint64_t length) {
    Zip zip;
    zip.m_reader = std::make_shared<Reader>(std::move(reader));
    zip.m_length = length;
    if (auto r = zip.Load(); !r) return std::unexpected(r.error());
    return zip;
}

Result<Zip> Zip::OpenInside(const Zip& outer, const ZipEntry& entry) {
    Zip zip;
    if (entry.method == 0) {
        auto offset = outer.DataOffset(entry);
        if (!offset) return std::unexpected(offset.error());
        zip.m_file = outer.m_file;
        zip.m_reader = outer.m_reader;
        zip.m_memory = outer.m_memory;
        zip.m_base = outer.m_base + *offset;
        zip.m_length = entry.size;
    } else {
        auto data = outer.Read(entry, kMaxInflated);
        if (!data) return std::unexpected(data.error());
        zip.m_memory = std::make_shared<std::vector<std::uint8_t>>(std::move(*data));
        zip.m_length = zip.m_memory->size();
    }
    if (auto r = zip.Load(); !r) return std::unexpected(r.error());
    return zip;
}

const ZipEntry* Zip::Find(std::string_view name) const noexcept {
    for (const ZipEntry& e : m_entries)
        if (e.name == name) return &e;
    return nullptr;
}

Result<> Zip::ReadAt(std::uint64_t offset, void* data, std::size_t size) const {
    if (offset > m_length || size > m_length - offset) return Fail(Damaged());
    if (m_reader && !m_memory) {
        if (!(*m_reader)(m_base + offset, data, size)) return Fail(Damaged());
        return {};
    }
    if (m_file && !m_memory) {
        auto* out = static_cast<std::uint8_t*>(data);
        std::uint64_t at = m_base + offset;
        while (size) {
            OVERLAPPED position{};
            position.Offset = static_cast<DWORD>(at);
            position.OffsetHigh = static_cast<DWORD>(at >> 32);
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size, 1u << 24));
            DWORD read = 0;
            if (!ReadFile(m_file->get(), out, chunk, &read, &position) || read == 0) return Fail(Damaged());
            out += read;
            at += read;
            size -= read;
        }
        return {};
    }
    std::memcpy(data, m_memory->data() + m_base + offset, size);
    return {};
}

Result<> Zip::Load() {
    // The end record is within the last 64 KiB (its comment) and 22 bytes.
    const std::size_t tail = static_cast<std::size_t>(std::min<std::uint64_t>(m_length, 65535 + kEndSize));
    if (tail < kEndSize) return Fail(Damaged());
    std::vector<std::uint8_t> buffer(tail);
    if (auto r = ReadAt(m_length - tail, buffer.data(), tail); !r) return r;
    // The record whose comment reaches exactly the end of the file: the signature may also appear
    // inside a comment.
    auto isEnd = [&](std::size_t at) { return U32(&buffer[at]) == kEndSignature && U16(&buffer[at + 20]) == tail - at - kEndSize; };
    std::size_t end = tail - kEndSize + 1;
    do {
        --end;
        if (isEnd(end)) break;
    } while (end > 0);
    if (!isEnd(end)) return Fail(Damaged());
    const std::uint64_t endOffset = m_length - tail + end;
    std::uint64_t count = U16(&buffer[end + 10]);
    std::uint64_t directorySize = U32(&buffer[end + 12]);
    std::uint64_t directory = U32(&buffer[end + 16]);
    if (count == 0xFFFF || directorySize == 0xFFFFFFFF || directory == 0xFFFFFFFF) {
        std::uint8_t locator[kLocatorSize];
        if (endOffset < kLocatorSize) return Fail(Damaged());
        if (auto r = ReadAt(endOffset - kLocatorSize, locator, sizeof locator); !r) return r;
        if (U32(locator) != kEnd64LocatorSignature) return Fail(Damaged());
        std::uint8_t end64[kEnd64Size];
        if (auto r = ReadAt(U64(locator + 8), end64, sizeof end64); !r) return r;
        if (U32(end64) != kEnd64Signature) return Fail(Damaged());
        count = U64(end64 + 32);
        directorySize = U64(end64 + 40);
        directory = U64(end64 + 48);
    }
    if (count > kMaxEntries || directorySize > 256ULL << 20) return Fail(Damaged());
    std::vector<std::uint8_t> central(static_cast<std::size_t>(directorySize));
    if (auto r = ReadAt(directory, central.data(), central.size()); !r) return r;
    m_entries.clear();
    m_entries.reserve(static_cast<std::size_t>(count));
    std::size_t p = 0;
    for (std::uint64_t i = 0; i < count; ++i) {
        if (central.size() - p < kCentralSize || U32(&central[p]) != kCentralSignature) return Fail(Damaged());
        const std::uint8_t* h = &central[p];
        const std::size_t nameLength = U16(h + 28), extraLength = U16(h + 30), commentLength = U16(h + 32);
        if (central.size() - p - kCentralSize < nameLength + extraLength + commentLength) return Fail(Damaged());
        ZipEntry e;
        e.name.assign(reinterpret_cast<const char*>(h + kCentralSize), nameLength);
        e.method = U16(h + 10);
        e.compressedSize = U32(h + 20);
        e.size = U32(h + 24);
        e.localHeader = U32(h + 42);
        const bool encrypted = (U16(h + 8) & 1) != 0;
        // ZIP64: the sizes and offset that do not fit 32 bits are in extra field 0x0001, in this order.
        const std::uint8_t* extra = h + kCentralSize + nameLength;
        for (std::size_t x = 0; x + 4 <= extraLength;) {
            const std::uint16_t id = U16(extra + x), length = U16(extra + x + 2);
            if (x + 4 + length > extraLength) break;
            if (id == 0x0001) {
                const std::uint8_t* field = extra + x + 4;
                std::size_t at = 0;
                auto take = [&](std::uint64_t& value) {
                    if (value != 0xFFFFFFFF || at + 8 > length) return;
                    value = U64(field + at);
                    at += 8;
                };
                take(e.size);
                take(e.compressedSize);
                take(e.localHeader);
            }
            x += 4 + length;
        }
        p += kCentralSize + nameLength + extraLength + commentLength;
        if (encrypted || (e.method != 0 && e.method != 8)) continue;  // nothing an APK needs
        m_entries.push_back(std::move(e));
    }
    return {};
}

Result<std::uint64_t> Zip::DataOffset(const ZipEntry& entry) const {
    std::uint8_t local[kLocalSize];
    if (auto r = ReadAt(entry.localHeader, local, sizeof local); !r) return std::unexpected(r.error());
    if (U32(local) != kLocalSignature) return Fail(Damaged());
    const std::uint64_t data = entry.localHeader + kLocalSize + U16(local + 26) + U16(local + 28);
    if (data > m_length || entry.compressedSize > m_length - data) return Fail(Damaged());
    return data;
}

Result<std::vector<std::uint8_t>> Zip::Read(const ZipEntry& entry, std::uint64_t limit) const {
    if (entry.size > limit) return Fail(Text::Format(IDS_APK_TOO_BIG, FromUtf8(entry.name)));
    auto offset = DataOffset(entry);
    if (!offset) return std::unexpected(offset.error());
    if (entry.method == 0) {
        if (entry.compressedSize != entry.size) return Fail(Damaged());
        std::vector<std::uint8_t> data(static_cast<std::size_t>(entry.size));
        if (auto r = ReadAt(*offset, data.data(), data.size()); !r) return std::unexpected(r.error());
        return data;
    }
    if (entry.compressedSize > kMaxInflated || entry.size > 0xFFFFFFFFULL) return Fail(Text::Format(IDS_APK_TOO_BIG, FromUtf8(entry.name)));
    std::vector<std::uint8_t> packed(static_cast<std::size_t>(entry.compressedSize));
    if (auto r = ReadAt(*offset, packed.data(), packed.size()); !r) return std::unexpected(r.error());
    std::vector<std::uint8_t> data(static_cast<std::size_t>(entry.size));
    unsigned long dataLength = static_cast<unsigned long>(data.size()), packedLength = static_cast<unsigned long>(packed.size());
    // puff needs a non-null destination even for an empty entry.
    std::uint8_t empty = 0;
    if (puff(data.empty() ? &empty : data.data(), &dataLength, packed.data(), &packedLength) != 0 || dataLength != data.size()) return Fail(Damaged());
    return data;
}

Result<> Zip::Copy(const ZipEntry& entry, const std::function<bool(std::span<const std::uint8_t>)>& sink) const {
    if (entry.method != 0) {
        auto data = Read(entry, kMaxInflated);
        if (!data) return std::unexpected(data.error());
        for (std::size_t at = 0; at < data->size();) {
            const std::size_t chunk = std::min<std::size_t>(data->size() - at, 1u << 18);
            if (!sink(std::span<const std::uint8_t>(data->data() + at, chunk))) return Fail(Text::Get(IDS_CANCELED));
            at += chunk;
        }
        return {};
    }
    auto offset = DataOffset(entry);
    if (!offset) return std::unexpected(offset.error());
    if (entry.compressedSize != entry.size) return Fail(Damaged());
    std::vector<std::uint8_t> buffer(1u << 18);
    for (std::uint64_t at = 0; at < entry.size;) {
        const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(entry.size - at, buffer.size()));
        if (auto r = ReadAt(*offset + at, buffer.data(), chunk); !r) return r;
        if (!sink(std::span<const std::uint8_t>(buffer.data(), chunk))) return Fail(Text::Get(IDS_CANCELED));
        at += chunk;
    }
    return {};
}

}  // namespace WN::Apk
