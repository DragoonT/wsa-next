// WSA-Next © 2026 Marek Wesołowski - wesmar
// USB/IP stream for one selected USB interface. The host owns the connected Hyper-V socket.
#pragma once
#include <winsock2.h>
#include "usb/Device.h"
#include <functional>
#include <stop_token>

namespace WN::Usb {

// ready fires once after the guest selects configuration 1; the return value
// distinguishes a session which reached that point from a failed initial connection.
bool Serve(std::stop_token stop, SOCKET socket, const Device& device, std::function<void()> ready);

}  // namespace WN::Usb
