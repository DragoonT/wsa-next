// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android's binary formats (frameworks/base/libs/androidfw/include/androidfw/ResourceTypes.h):
// every chunk starts with a type (uint16), its header size (uint16) and its size (uint32).
#include "apk/AppManifest.h"
#include "resources/resource.h"
#include "support/Text.h"
#include <algorithm>
#include <vector>

namespace WN::Apk {
namespace {

constexpr std::uint16_t kStringPool = 0x0001, kTable = 0x0002, kXml = 0x0003;
constexpr std::uint16_t kXmlStartElement = 0x0102, kXmlEndElement = 0x0103, kXmlResourceMap = 0x0180;
constexpr std::uint16_t kTablePackage = 0x0200, kTableType = 0x0201;
constexpr std::uint8_t kTypeReference = 0x01, kTypeString = 0x03, kTypeIntFirst = 0x10, kTypeIntLast = 0x1f;
constexpr std::uint32_t kAttrLabel = 0x01010001, kAttrVersionCode = 0x0101021b, kAttrVersionName = 0x0101021c,
                        kAttrVersionCodeMajor = 0x01010576;
constexpr std::uint32_t kNone = 0xFFFFFFFF;

// Bounds-checked little-endian reads: 0 past the end (callers check sizes first where it matters).
struct Bytes {
    std::span<const std::uint8_t> data;
    [[nodiscard]] bool Has(std::size_t at, std::size_t size) const { return at <= data.size() && size <= data.size() - at; }
    [[nodiscard]] std::uint8_t U8(std::size_t at) const { return Has(at, 1) ? data[at] : 0; }
    [[nodiscard]] std::uint16_t U16(std::size_t at) const { return Has(at, 2) ? static_cast<std::uint16_t>(data[at] | data[at + 1] << 8) : 0; }
    [[nodiscard]] std::uint32_t U32(std::size_t at) const {
        return Has(at, 4) ? data[at] | data[at + 1] << 8 | data[at + 2] << 16 | static_cast<std::uint32_t>(data[at + 3]) << 24 : 0;
    }
};

// ResStringPool: UTF-16, or UTF-8 with flag 0x100. Lengths take one unit, or two with the high bit.
class StringPool {
public:
    void Load(const Bytes& b, std::size_t chunk, std::size_t size) {
        m_bytes = Bytes{b.data.subspan(chunk, size)};
        m_count = m_bytes.U32(8);
        m_utf8 = (m_bytes.U32(16) & 0x100) != 0;
        m_strings = m_bytes.U32(20);
        m_offsets = m_bytes.U16(2);
        if (!m_bytes.Has(m_offsets, static_cast<std::size_t>(m_count) * 4)) m_count = 0;
    }

    [[nodiscard]] std::wstring Get(std::uint32_t index) const {
        if (index >= m_count) return {};
        std::size_t at = static_cast<std::size_t>(m_strings) + m_bytes.U32(m_offsets + static_cast<std::size_t>(index) * 4);
        if (m_utf8) {
            auto length8 = [&](std::size_t& p) {
                std::size_t n = m_bytes.U8(p++);
                if (n & 0x80) n = (n & 0x7F) << 8 | m_bytes.U8(p++);
                return n;
            };
            (void)length8(at);  // characters
            const std::size_t bytes = length8(at);
            if (!m_bytes.Has(at, bytes)) return {};
            return FromUtf8(std::string_view(reinterpret_cast<const char*>(m_bytes.data.data() + at), bytes));
        }
        std::size_t length = m_bytes.U16(at);
        at += 2;
        if (length & 0x8000) {
            length = (length & 0x7FFF) << 16 | m_bytes.U16(at);
            at += 2;
        }
        if (!m_bytes.Has(at, length * 2)) return {};
        std::wstring text(length, L'\0');
        for (std::size_t i = 0; i < length; ++i) text[i] = static_cast<wchar_t>(m_bytes.U16(at + i * 2));
        return text;
    }

private:
    Bytes m_bytes;
    std::uint32_t m_count = 0, m_strings = 0;
    std::size_t m_offsets = 0;
    bool m_utf8 = false;
};

std::wstring ResourceString(const Bytes& b, std::uint32_t id, int depth) {
    if (depth > 4 || b.U16(0) != kTable) return {};
    StringPool values;
    const std::uint32_t packageId = id >> 24, typeId = (id >> 16) & 0xFF, entryIndex = id & 0xFFFF;
    std::wstring best;
    int bestScore = 0;
    for (std::size_t p = b.U16(2); b.Has(p, 8);) {
        const std::uint16_t type = b.U16(p);
        const std::uint32_t size = b.U32(p + 4);
        if (size < 8 || !b.Has(p, size)) break;
        if (type == kStringPool) values.Load(b, p, size);
        if (type == kTablePackage && b.U32(p + 8) == packageId) {
            for (std::size_t q = p + b.U16(p + 2); q + 8 <= p + size;) {
                const std::uint32_t chunkSize = b.U32(q + 4);
                if (chunkSize < 8 || q + chunkSize > p + size) break;
                if (b.U16(q) == kTableType && b.U8(q + 8) == typeId) {
                    const std::uint8_t flags = b.U8(q + 9);
                    const std::uint32_t count = b.U32(q + 12), entries = b.U32(q + 16);
                    const std::size_t offsets = q + b.U16(q + 2);
                    std::uint32_t offset = kNone;
                    if (flags & 0x01) {  // sparse: (index, offset / 4) pairs, sorted
                        // As many pairs as the chunk holds, whatever its count says.
                        const std::size_t end = q + chunkSize, pairs = offsets < end ? std::min<std::size_t>(count, (end - offsets) / 4) : 0;
                        for (std::size_t i = 0; i < pairs; ++i)
                            if (b.U16(offsets + i * 4) == entryIndex) {
                                offset = b.U16(offsets + i * 4 + 2) * 4u;
                                break;
                            }
                    } else if (entryIndex < count) {
                        if (flags & 0x02) {  // 16-bit offsets / 4
                            const std::uint16_t v = b.U16(offsets + entryIndex * 2);
                            if (v != 0xFFFF) offset = v * 4u;
                        } else {
                            offset = b.U32(offsets + entryIndex * 4);
                        }
                    }
                    if (offset != kNone) {
                        const std::size_t entry = q + entries + offset;
                        const std::uint16_t entryFlags = b.U16(entry + 2);
                        std::uint8_t dataType = 0;
                        std::uint32_t data = 0;
                        if (entryFlags & 0x0008) {  // compact: the value is in the entry
                            dataType = static_cast<std::uint8_t>(entryFlags >> 8);
                            data = b.U32(entry + 4);
                        } else if (!(entryFlags & 0x0001)) {  // not a bag
                            const std::size_t value = entry + b.U16(entry);
                            dataType = b.U8(value + 3);
                            data = b.U32(value + 4);
                        }
                        std::wstring text;
                        if (dataType == kTypeString) text = values.Get(data);
                        else if (dataType == kTypeReference && data != id) text = ResourceString(b, data, depth + 1);
                        // The configuration's language: none (the default) first, then English.
                        const std::size_t config = q + 20;
                        const char l0 = static_cast<char>(b.U8(config + 8)), l1 = static_cast<char>(b.U8(config + 9));
                        const int score = l0 == 0 && l1 == 0 ? 3 : l0 == 'e' && l1 == 'n' ? 2 : 1;
                        if (!text.empty() && score > bestScore) {
                            best = std::move(text);
                            bestScore = score;
                            if (score == 3) return best;
                        }
                    }
                }
                q += chunkSize;
            }
        }
        p += size;
    }
    return best;
}

}  // namespace

Result<ManifestInfo> ParseManifest(std::span<const std::uint8_t> axml) {
    const Bytes b{axml};
    if (b.U16(0) != kXml || b.U32(4) > axml.size()) return Fail(Text::Get(IDS_APK_BAD_MANIFEST));
    StringPool strings;
    std::vector<std::uint32_t> resourceIds;
    ManifestInfo info;
    std::uint64_t versionMajor = 0;
    int depth = 0;
    bool sawManifest = false;
    for (std::size_t p = b.U16(2); b.Has(p, 8);) {
        const std::uint16_t type = b.U16(p), header = b.U16(p + 2);
        const std::uint32_t size = b.U32(p + 4);
        if (size < 8 || !b.Has(p, size)) break;
        if (type == kStringPool) strings.Load(b, p, size);
        else if (type == kXmlResourceMap) {
            for (std::size_t i = p + header; i + 4 <= p + size; i += 4) resourceIds.push_back(b.U32(i));
        } else if (type == kXmlEndElement) {
            --depth;
        } else if (type == kXmlStartElement) {
            ++depth;
            const std::size_t ext = p + header;
            const std::wstring element = strings.Get(b.U32(ext + 4));
            const bool manifest = depth == 1 && element == L"manifest", application = depth == 2 && element == L"application";
            if (manifest || application) {
                const std::size_t start = ext + b.U16(ext + 8), step = b.U16(ext + 10), count = b.U16(ext + 12);
                for (std::size_t i = 0; i < count && step >= 20; ++i) {
                    const std::size_t a = start + i * step;
                    const std::uint32_t nameIndex = b.U32(a + 4), raw = b.U32(a + 8), data = b.U32(a + 16);
                    const std::uint8_t dataType = b.U8(a + 15);
                    const std::uint32_t id = nameIndex < resourceIds.size() ? resourceIds[nameIndex] : 0;
                    const std::wstring name = strings.Get(nameIndex);
                    auto text = [&] { return dataType == kTypeString ? strings.Get(data) : raw != kNone ? strings.Get(raw) : std::wstring(); };
                    const bool number = dataType >= kTypeIntFirst && dataType <= kTypeIntLast;
                    if (manifest) {
                        if (id == 0 && name == L"package") info.package = text();
                        else if (id == 0 && name == L"split") info.split = text();
                        else if (id == kAttrVersionCode || (id == 0 && name == L"versionCode")) info.versionCode = number ? data : 0;
                        else if (id == kAttrVersionCodeMajor) versionMajor = number ? data : 0;
                        else if (id == kAttrVersionName || (id == 0 && name == L"versionName")) info.versionName = text();
                        sawManifest = true;
                    } else if (id == kAttrLabel || (id == 0 && name == L"label")) {
                        if (dataType == kTypeReference) info.labelResource = data;
                        else info.label = text();
                    }
                }
            }
            if (application) break;  // all that is needed
        }
        p += size;
    }
    if (!sawManifest || info.package.empty()) return Fail(Text::Get(IDS_APK_BAD_MANIFEST));
    info.versionCode |= versionMajor << 32;
    return info;
}

std::wstring ResourceString(std::span<const std::uint8_t> arsc, std::uint32_t id) { return ResourceString(Bytes{arsc}, id, 0); }

}  // namespace WN::Apk
