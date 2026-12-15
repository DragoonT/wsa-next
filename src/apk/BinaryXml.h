// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android's binary formats (frameworks/base/libs/androidfw/include/androidfw/ResourceTypes.h):
// every chunk starts with a type (uint16), its header size (uint16) and its size (uint32).
// The shared readers: bounds-checked bytes, string pools, typed values (Res_value) and compiled XML
// files (AndroidManifest.xml, drawables, colour lists) as a tree.
#pragma once
#include "support/Common.h"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace WN::Apk::Binary {

constexpr std::uint16_t kStringPool = 0x0001, kTable = 0x0002, kXml = 0x0003;
constexpr std::uint16_t kXmlStartElement = 0x0102, kXmlEndElement = 0x0103, kXmlResourceMap = 0x0180;
constexpr std::uint16_t kTablePackage = 0x0200, kTableType = 0x0201;
constexpr std::uint32_t kNone = 0xFFFFFFFF;

// Res_value::dataType.
constexpr std::uint8_t kTypeNull = 0x00, kTypeReference = 0x01, kTypeAttribute = 0x02, kTypeString = 0x03, kTypeFloat = 0x04,
                       kTypeDimension = 0x05, kTypeFraction = 0x06, kTypeDynamicReference = 0x07, kTypeIntFirst = 0x10,
                       kTypeIntBoolean = 0x12, kTypeColorFirst = 0x1c, kTypeColorLast = 0x1f, kTypeIntLast = 0x1f;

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

// ResStringPool: UTF-16, or UTF-8 with flag 0x100. A view: the bytes must outlive it.
class StringPool {
public:
    void Load(const Bytes& b, std::size_t chunk, std::size_t size);
    [[nodiscard]] std::wstring Get(std::uint32_t index) const;
    [[nodiscard]] std::uint32_t Count() const noexcept { return m_count; }

private:
    Bytes m_bytes;
    std::uint32_t m_count = 0, m_strings = 0;
    std::size_t m_offsets = 0;
    bool m_utf8 = false;
};

// A typed value.
struct Value {
    std::uint8_t type = kTypeNull;
    std::uint32_t data = 0;

    [[nodiscard]] bool IsNull() const noexcept { return type == kTypeNull; }
    [[nodiscard]] bool IsReference() const noexcept { return type == kTypeReference || type == kTypeDynamicReference; }
    [[nodiscard]] bool IsColor() const noexcept { return type >= kTypeColorFirst && type <= kTypeColorLast; }
    [[nodiscard]] bool IsInteger() const noexcept { return type >= kTypeIntFirst && type <= kTypeIntLast; }
    // A float, or the number of a dimension or fraction (Res_value's complex format).
    [[nodiscard]] float Number() const noexcept;
    // A dimension's unit (0 px, 1 dp, 2 sp, 3 pt, 4 in, 5 mm) or a fraction's kind (0 own size, 1 parent's).
    [[nodiscard]] unsigned Unit() const noexcept { return data & 0x0F; }
};

struct XmlAttribute {
    std::uint32_t id = 0;  // the attribute's resource (0x0101xxxx for android:), 0 when it has none
    std::wstring name;
    std::wstring text;     // a string value, or the raw text aapt kept
    Value value;
};

struct XmlElement {
    std::wstring name;
    std::vector<XmlAttribute> attributes;
    std::vector<XmlElement> children;

    // The attribute with this resource id; by its name only when it has no resource id.
    [[nodiscard]] const XmlAttribute* Find(std::uint32_t id, std::wstring_view attribute) const noexcept;
};

// A compiled XML file as a tree, the root element: at most `maxElements` elements, 64 deep.
Result<XmlElement> ParseXml(std::span<const std::uint8_t> axml, std::size_t maxElements = 20000);

}  // namespace WN::Apk::Binary
