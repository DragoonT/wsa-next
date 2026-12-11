#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace WN::Usb {

enum class Kind { Blocked, Fido, Serial };
struct Device {
    Kind kind{};
    std::wstring path, name, location;
    std::uint16_t vid{}, pid{};
};
std::vector<Device> Enumerate();

enum class State { Offline, Idle, Connecting, Connected, Failed };
struct Status {
    State state{};
    std::wstring path;
};
Status Query();
bool Connect(const Device& device);
bool Disconnect();

}  // namespace WN::Usb
