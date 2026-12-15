// WSA-Next © 2026 Marek Wesołowski - wesmar
// An APK's resource table (resources.arsc): the values one resource (0xPPTTEEEE) has in each
// configuration it is defined for, and the configurations' qualifiers that matter here.
#pragma once
#include "apk/BinaryXml.h"
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace WN::Apk {

struct ResourceConfig {
    // Density in dpi (120 ldpi ... 640 xxxhdpi), 0 none, kAnyDensity (-anydpi), kNoDensity (-nodpi).
    static constexpr std::uint16_t kAnyDensity = 0xFFFE, kNoDensity = 0xFFFF;
    std::uint16_t density = 0;
    std::uint16_t sdk = 0;  // -vNN, 0 none
    char language[2]{};     // "en", none: zero
    bool night = false;     // -night
    bool other = false;     // any other qualifier (country, mcc, screen size, orientation, UI type ...)
};

struct ResourceValue {
    ResourceConfig config;
    Binary::Value value;
    bool bag = false;  // a style or an array: no single value
};

// A view of resources.arsc: the bytes must outlive it.
class ResourceTable {
public:
    explicit ResourceTable(std::span<const std::uint8_t> arsc);

    [[nodiscard]] bool Valid() const noexcept { return m_valid; }
    // The values of `id`, in the table's order.
    [[nodiscard]] std::vector<ResourceValue> Values(std::uint32_t id) const;
    // A string of the table's value pool (a kTypeString value: text, or a file path in the APK).
    [[nodiscard]] std::wstring String(std::uint32_t index) const { return m_strings.Get(index); }

private:
    struct TypeChunk {
        std::uint32_t package = 0;
        std::uint8_t type = 0;
        std::size_t offset = 0, size = 0;
    };
    Binary::Bytes m_bytes;
    Binary::StringPool m_strings;
    std::vector<TypeChunk> m_types;
    bool m_valid = false;
};

}  // namespace WN::Apk
