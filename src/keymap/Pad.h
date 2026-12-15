// WSA-Next © 2026 Marek Wesołowski - wesmar
// Local game-controller input for the touch keymapper. This does not emulate a Windows device.
#pragma once
#include <cstdint>
#include <functional>
#include <stop_token>

namespace WN::Keymap {

struct PadStick {
    float x = 0, y = 0;  // +x right, +y down; radial range 0 to 1 after the dead zone
    bool operator==(const PadStick&) const = default;
};

struct PadState {
    PadStick left, right;
    // Bits 0 to 31 are the device's first 32 buttons. Bits 32 to 35 are the first hat's
    // up, right, down and left directions; a diagonal presses both adjacent directions. Bits 36
    // and 37 are the left and right trigger of an Xbox-style pad, which DirectInput reports on one
    // shared axis rather than as buttons.
    std::uint64_t buttons = 0;
    bool operator==(const PadState&) const = default;
};

inline constexpr unsigned kPadLeftTrigger = 36, kPadRightTrigger = 37;
inline constexpr unsigned kPadButtonCount = 38;
// Outside the virtual-key range: these IDs never pass through a Windows keyboard hook.
inline constexpr unsigned kPadKeyBase = 256;
inline constexpr bool PadKey(unsigned key) noexcept { return key >= kPadKeyBase && key < kPadKeyBase + kPadButtonCount; }
PadStick PadOffset(float x, float y, float deadZone) noexcept;
std::uint64_t PadHat(unsigned hundredthsOfDegree) noexcept;

// Blocks on controller or device-change notifications and `stop`, without polling. A missing
// controller does not produce input. A disconnect clears the last state before another device is
// selected. The callback runs on the calling thread, not in an input hook.
void RunPad(std::stop_token stop, const std::function<void(const PadState&)>& changed);

}  // namespace WN::Keymap
