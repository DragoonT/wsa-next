// WSA-Next © 2026 Marek Wesołowski - wesmar
// 32-bit ARM apps on Windows on ARM. The ARM64 images carry Android's 32-bit part, for older apps that
// have no 64-bit code. A Snapdragon 8cx runs it, a Snapdragon X has no 32-bit mode at all, so Android
// starts 64-bit only unless the user turned this on (the setting "Arm32", off by default) and Android's
// kernel says that the processor runs 32-bit programs. Android decides, at each of its starts
// (android/patches/system/core/0008): two starts with it that do not get to the end, and it goes back.
//
// Android hears the setting on the connection of host/Identity.h, once it has said that it knows the
// message (an image from before this would stop listening), and answers with what it is now and what it will
// be from its next start (android/device/wsa/wsa_x86_64/elevate/protocol.h, kArm32Magic).
#pragma once
#include "support/Common.h"
#include <cstdint>
#include <optional>

namespace WN::Host {

[[nodiscard]] bool Arm32Enabled();  // the setting; Host::SetArm32Enabled changes it

struct Arm32State {
    bool now = false;          // this start of Android runs 32-bit apps
    bool next = false;         // the next one will
    bool unsupported = false;  // Android's kernel: this processor does not run 32-bit programs
};
// As the running Android last answered; nothing without one, or from an image without 32-bit ARM code.
[[nodiscard]] std::optional<Arm32State> Arm32InAndroid();

// False when the processor is known not to run 32-bit ARM code, from the running Android or from Windows.
[[nodiscard]] bool Arm32Possible();

// The background host: the settings were read again, Android is told when this one changed.
void Arm32Follow();

// The connection Android hears it on, while this lives.
class Arm32Link {
public:
    explicit Arm32Link(std::uintptr_t socket);
    ~Arm32Link();
    Arm32Link(const Arm32Link&) = delete;
    Arm32Link& operator=(const Arm32Link&) = delete;

    void Heard(std::uint8_t answer);  // a byte from Android on that connection
};

}  // namespace WN::Host
