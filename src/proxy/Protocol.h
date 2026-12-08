// WSA-Next © 2026 Marek Wesołowski - wesmar
// The Windows proxy bridge between WSA-Next.exe and wsa-proxy in Android (D#112). Kept in step with
// android/device/wsa/wsa_x86_64/proxy/protocol.h, which describes the exchange.
#pragma once
#include <cstdint>

namespace WN::Proxy {

inline constexpr std::uint32_t kControlPort = 0x57535058;  // "WSPX"
inline constexpr std::uint32_t kDataPort = 0x57535044;     // "WSPD"
inline constexpr std::uint32_t kMagic = 0x58505357;        // "WSPX" as bytes on the wire
inline constexpr std::uint32_t kDataMagic = 0x44505357;    // "WSPD" as bytes on the wire
inline constexpr std::uint16_t kVersion = 1;
inline constexpr std::uint32_t kMaxPayload = 64;
inline constexpr std::uint16_t kLocalPort = 41080;  // Android's global proxy: 127.0.0.1 there

enum Type : std::uint16_t { kConfig = 1, kOpen = 2 };

#pragma pack(push, 1)
struct Header {
    std::uint32_t magic;
    std::uint16_t type;
    std::uint16_t version;
    std::uint32_t length;  // bytes after the header
};
struct Config {
    std::uint8_t enabled;  // 1: Windows uses a proxy the host can hand connections to
    std::uint8_t reserved[3];
};
struct DataHello {
    std::uint32_t magic;  // kDataMagic
    std::uint32_t id;     // from kOpen
};
#pragma pack(pop)
static_assert(sizeof(Header) == 12 && sizeof(Config) == 4 && sizeof(DataHello) == 8);

}  // namespace WN::Proxy
