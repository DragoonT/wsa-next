// WSA-Next © 2026 Marek Wesołowski - wesmar
// A game's key map: which keys and mouse buttons touch where. One JSON file per Android package in
// %LOCALAPPDATA%\WSA-Next\keymaps (<package>.json), removed with "Remove everything":
//
//   { "package": "com.example.game", "toggle": "F12", "freeCursor": "LAlt", "hints": true,
//     "controls": [
//       { "type": "joystick", "x": 0.15, "y": 0.75, "radius": 0.09, "keys": ["W", "A", "S", "D"] },
//       { "type": "look", "x": 0.65, "y": 0.45, "sensitivity": 1.0 },
//       { "type": "tap", "key": "Space", "x": 0.92, "y": 0.80 },
//       { "type": "tap", "key": "A", "x": 0.20, "y": 0.80, "duration": 50 },
//       { "type": "swipe", "key": "E", "x": 0.50, "y": 0.70, "toX": 0.50, "toY": 0.35, "duration": 120 } ] }
//
// Positions are fractions of the game's part of the window (0 to 1 across and down), so they
// follow it when the window is moved or resized; a joystick's radius is a fraction of its height.
#pragma once
#include "support/Common.h"
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace WN::Keymap {

struct Point {
    double x = 0.5, y = 0.5;
};

enum class ControlKind {
    Tap,       // a key or mouse button holds a finger down at one point (or taps for durationMs)
    Swipe,     // a key or mouse button swipes a finger from `at` to `to` over durationMs
    Joystick,  // four keys move a finger around a centre (diagonals with two keys)
    Look,      // the mouse drags a finger (camera); the cursor is captured meanwhile
};

// The look control's key until the player picks another: the key left of 1 on most keyboards.
constexpr unsigned kCameraKey = 0xC0;  // VK_OEM_3
constexpr int kDefaultSwipeMs = 120;
constexpr int kMinTapDurationMs = 10;
constexpr int kMinSwipeDurationMs = 20;
constexpr int kMaxDurationMs = 2000;

struct Control {
    ControlKind kind = ControlKind::Tap;
    Point at;                                     // tap/swipe: start point; joystick: centre; look: where a drag starts
    Point to{0.66, 0.5};                          // swipe: end point
    unsigned key = 0;                             // tap/swipe: virtual key (mouse buttons too: VK_LBUTTON...); look: turns the camera on and off
    unsigned up = 'W', left = 'A', down = 'S', right = 'D';  // joystick
    double radius = 0.09;                         // joystick
    double sensitivity = 1.0;                     // look: 1 = the finger moves as far as the mouse would move the cursor
    int durationMs = 0;                           // tap: 0 = hold while key down, >0 = short press ms; swipe: gesture duration ms
};

struct Profile {
    std::wstring package;
    unsigned toggle = 0x7B;      // VK_F12: turns the key map on and off for the game
    unsigned freeCursor = 0xA4;  // VK_LMENU: held, frees the cursor while the mouse looks around
    bool hints = true;           // the controls are drawn over the game
    std::vector<Control> controls;

    bool Looks() const noexcept;  // has a Look control
};

// %LOCALAPPDATA%\WSA-Next\keymaps
std::filesystem::path ProfileFolder();

Result<Profile> ParseProfile(std::string_view utf8);
std::string WriteProfile(const Profile& profile);

// The package's profile; an error when there is none or it cannot be read (the message says which).
Result<Profile> LoadProfile(std::wstring_view package);
Result<> SaveProfile(const Profile& profile);

// Key names as profiles write them ("W", "Space", "LButton", "F12", "LAlt"); 0 / empty when unknown.
unsigned KeyFromName(std::wstring_view name);
std::wstring KeyName(unsigned key);

// Whether a key from the keyboard hook (which tells left from right) is the profile's `key`
// ("Shift" matches both shift keys, "LShift" only the left one).
bool KeyMatches(unsigned profileKey, unsigned hookKey) noexcept;

}  // namespace WN::Keymap
