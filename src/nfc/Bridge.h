// WSA-Next © 2026 Marek Wesołowski - wesmar
#pragma once
#include "support/Common.h"
#include <cstdint>
#include <stop_token>
#include <string>
#include <vector>

namespace WN::Nfc {

inline constexpr std::uint32_t kBridgePort = 0x57534e46;  // "WSNF", raw NCI packets over a stream

enum class ReaderKind { Contactless, Manual, Excluded };
struct Reader {
    std::wstring name;
    ReaderKind kind;
};
Result<std::vector<Reader>> ListReaders();
void RunBridge(std::stop_token stop, const std::wstring& reader);

}  // namespace WN::Nfc
