// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android's debug mode. The Android images are a user build, as Microsoft's were: no root, no
// "adb root", ro.debuggable=0. They carry the SELinux policy of a debuggable build as well, and
// Android's init takes that one, with ro.debuggable=1, at a start for which the switch is on
// (android/device/wsa/wsa_x86_64/elevate/protocol.h, kDebugMagic). So root for apps, Magisk and
// KernelSU-Next, and work on Android itself, need no image of their own, and an Android without them
// is an ordinary one.
//
// Wanted while root for apps is on (Host::ElevationEnabled) or the debug mode itself (the setting
// "DebugMode", for developers). Android hears it on the connection of host/Identity.h, at every start and
// at every change, and answers with what it is now and what it will be from its next start: only a start
// changes it. When the two differ, the window restarts Android after its own switch; otherwise the user
// is told. Images from before this are all debuggable and answer nothing.
#pragma once
#include <cstdint>
#include <optional>

namespace WN::Host {

[[nodiscard]] bool DebugModeEnabled();  // the setting; Host::SetDebugModeEnabled changes it
[[nodiscard]] bool DebugModeWanted();   // the setting, or root for apps, which needs it

struct DebugModeState {
    bool now = false;   // this start of Android has it
    bool next = false;  // the next one will
};
// As the running Android last answered; nothing without one, or from an image without the switch.
[[nodiscard]] std::optional<DebugModeState> DebugModeInAndroid();

// The background host: the settings were read again, Android is told when that changed what is wanted.
void DebugModeFollow();

// The connection Android hears it on, while this lives.
class DebugModeLink {
public:
    explicit DebugModeLink(std::uintptr_t socket);
    ~DebugModeLink();
    DebugModeLink(const DebugModeLink&) = delete;
    DebugModeLink& operator=(const DebugModeLink&) = delete;

    void Heard(std::uint8_t answer);  // a byte from Android on that connection
};

}  // namespace WN::Host
