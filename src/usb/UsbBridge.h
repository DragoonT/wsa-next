// WSA-Next © 2026 Marek Wesołowski - wesmar
#pragma once
#include <stop_token>

namespace WN::Usb {
// Runs only in the verified background host. No attachment survives host stop.
void Run(std::stop_token stop);
}
