// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android's start with a screen lock (#172). After a start Android keeps the user locked until its
// PIN, password or pattern is entered, and starts no app that is not direct-boot aware until then:
// Microsoft's SystemApp among them, without which WSA shows no Android window at all. Android's
// own lock screen can't be seen, so this host asks on Windows and has Android check the answer.
//
// In Android, wsa-elevated listens on vsock "WSLK" (device/wsa/wsa_x86_64/elevate/protocol.h,
// kLockPort): at the end of every boot it tells whether the user is locked and with which kind of
// credential, checks what the user types here as Android's lock screen does, and tells when the
// user is unlocked (Android's own lock screen then ends by itself, with no second question).
#pragma once
#include <cstdint>
#include <stop_token>

namespace WN::Host {

inline constexpr std::uint32_t kLockPort = 0x57534C4B;  // "WSLK"

// Asks for the credential each time Android starts locked, until `stop`.
void RunAndroidLock(std::stop_token stop);

}  // namespace WN::Host
