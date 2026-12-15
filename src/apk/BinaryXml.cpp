// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "apk/BinaryXml.h"
#include "resources/resource.h"
#include "support/Text.h"
#include <bit>

namespace WN::Apk::Binary {

void StringPool::Load(const Bytes& b, std::size_t chunk, std::size_t size) {
    *this = {};
    if (!b.Has(chunk, size)) return;
    m_bytes = Bytes{b.data.subspan(chunk, size)};
    m_count = m_bytes.U32(8);
    m_utf8 = (m_bytes.U32(16) & 0x100) != 0;
    m_strings = m_bytes.U32(20);
    m_offsets = m_bytes.U16(2);
    if (!m_bytes.Has(m_offsets, static_cast<std::size_t>(m_count) * 4)) m_count = 0;
}

// Lengths take one unit, or two with the high bit.
std::wstring StringPool::Get(std::uint32_t index) const {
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

float Value::Number() const noexcept {
    if (type == kTypeFloat) return std::bit_cast<float>(data);
    if (type == kTypeDimension || type == kTypeFraction) {
        // A signed 24-bit mantissa (bits 8..31) with a radix in bits 4..5: 23p0, 16p7, 8p15, 0p23.
        static constexpr float kRadix[] = {1.0f / (1 << 8), 1.0f / (1 << 15), 1.0f / (1 << 23), 1.0f / (1u << 31)};
        return static_cast<float>(static_cast<std::int32_t>(data & 0xFFFFFF00u)) * kRadix[(data >> 4) & 3];
    }
    if (IsInteger()) return static_cast<float>(static_cast<std::int32_t>(data));
    return 0.0f;
}

const XmlAttribute* XmlElement::Find(std::uint32_t id, std::wstring_view attribute) const noexcept {
    for (const XmlAttribute& a : attributes)
        if (a.id ? a.id == id : a.name == attribute) return &a;
    return nullptr;
}

Result<XmlElement> ParseXml(std::span<const std::uint8_t> axml, std::size_t maxElements) {
    const Bytes b{axml};
    auto bad = [] { return Fail(Text::Get(IDS_APK_BAD_MANIFEST)); };
    if (b.U16(0) != kXml || b.U32(4) > axml.size()) return bad();
    StringPool strings;
    std::vector<std::uint32_t> resourceIds;
    std::vector<XmlElement> open;  // the elements started and not yet ended, outermost first
    std::size_t elements = 0;
    for (std::size_t p = b.U16(2); b.Has(p, 8);) {
        const std::uint16_t type = b.U16(p), header = b.U16(p + 2);
        const std::uint32_t size = b.U32(p + 4);
        if (size < 8 || !b.Has(p, size)) break;
        if (type == kStringPool) {
            strings.Load(b, p, size);
        } else if (type == kXmlResourceMap) {
            for (std::size_t i = p + header; i + 4 <= p + size && resourceIds.size() < 65536; i += 4) resourceIds.push_back(b.U32(i));
        } else if (type == kXmlStartElement) {
            if (++elements > maxElements || open.size() >= 64) return bad();
            const std::size_t ext = p + header;
            XmlElement element;
            element.name = strings.Get(b.U32(ext + 4));
            const std::size_t start = ext + b.U16(ext + 8), step = b.U16(ext + 10), count = b.U16(ext + 12);
            for (std::size_t i = 0; i < count && step >= 20; ++i) {
                const std::size_t a = start + i * step;
                if (!b.Has(a, 20) || a + 20 > p + size) return bad();
                XmlAttribute attribute;
                const std::uint32_t nameIndex = b.U32(a + 4), raw = b.U32(a + 8);
                attribute.id = nameIndex < resourceIds.size() ? resourceIds[nameIndex] : 0;
                attribute.name = strings.Get(nameIndex);
                attribute.value = {b.U8(a + 15), b.U32(a + 16)};
                if (attribute.value.type == kTypeString) attribute.text = strings.Get(attribute.value.data);
                else if (raw != kNone) attribute.text = strings.Get(raw);
                element.attributes.push_back(std::move(attribute));
            }
            open.push_back(std::move(element));
        } else if (type == kXmlEndElement) {
            if (open.empty()) return bad();
            XmlElement done = std::move(open.back());
            open.pop_back();
            if (open.empty()) return done;
            open.back().children.push_back(std::move(done));
        }
        p += size;
    }
    return bad();
}

}  // namespace WN::Apk::Binary
