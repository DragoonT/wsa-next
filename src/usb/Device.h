// WSA-Next © 2026 Marek Wesołowski - wesmar
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace WN::Usb {

enum class Kind { Blocked, Fido, Serial, WinUsb, NeedsDriver };
struct Device {
    Kind kind{};
    std::wstring path, name, location;
    std::uint16_t vid{}, pid{};
    std::wstring instance, manufacturer, product;
};
std::vector<Device> Enumerate();
std::wstring PublicId(const Device& device);  // never display a path that may contain a serial number
constexpr bool CanAttach(Kind kind) { return kind == Kind::Fido || kind == Kind::Serial || kind == Kind::WinUsb; }
unsigned Label(Kind kind);

enum class State { Offline, Idle, Connecting, Connected, Failed };
struct Status {
    State state{};
    std::wstring path;
};
Status Query();
bool Connect(const Device& device);
bool Disconnect();
inline constexpr wchar_t kUsbChangedEvent[] = L"Local\\WSA-Next.Usb.Changed";
void NotifyChanged();

}  // namespace WN::Usb
