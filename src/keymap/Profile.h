// WSA-Next © 2026 Marek Wesołowski - wesmar
// A game's key map: which keys and mouse buttons touch where. One JSON file per Android package in
// %LOCALAPPDATA%\WSA-Next\keymaps (<package>.json), removed with "Remove everything":
//
//   { "package": "com.example.game", "toggle": "F12", "freeCursor": "LAlt", "hints": true,
//     "controls": [
//       { "type": "joystick", "x": 0.15, "y": 0.75, "radius": 0.09, "sprintRadius": 0.18, "keys": ["W", "A", "S", "D"] },
//       { "type": "look", "x": 0.65, "y": 0.45, "sensitivity": 1.0 },
//       { "type": "tap", "key": "Space", "x": 0.92, "y": 0.80 },
//       { "type": "tap", "key": "F", "x": 0.20, "y": 0.80, "duration": 50 },
//       { "type": "swipe", "key": "E", "x": 0.50, "y": 0.70, "toX": 0.50, "toY": 0.35, "duration": 120 } ] }
//
// A tap's, a swipe's or a skill's key can be a combination with Ctrl, Shift or both (#155):
// "Ctrl+Q", "Shift+1", "Ctrl+Shift+E". While Ctrl is held, Q is Ctrl+Q's when there is one.
//
// MOBA games (#148) add the hero, where the game keeps the player's character on screen, a mouse
// button that walks the hero to the cursor, and skills aimed with the mouse. Their joystick has no
// keys unless the player gives it some ("keys": [] or none of them; "" for one that is not there):
//
//   { ..., "heroX": 0.5, "heroY": 0.5, "walkSpeed": 0.5, "perspective": 0.6,
//     "controls": [
//       { "type": "joystick", "x": 0.15, "y": 0.75, "radius": 0.09, "keys": [], "walk": "RButton" },
//       { "type": "skill", "key": "Q", "x": 0.80, "y": 0.85, "radius": 0.1, "range": 0.4 },
//       { "type": "tap", "key": "Ctrl+Q", "x": 0.78, "y": 0.70, "duration": 50 } ] }
//
// Positions are fractions of the game's part of the window (0 to 1 across and down), so they
// follow it when the window is moved or resized; a joystick's or a skill's radius and a skill's
// range are fractions of its height, the walking speed is in game heights a second.
// Up to four joysticks (kMaxJoysticks) play side by side, each with its own keys and finger, for
// games several people play on one keyboard (#229). Only one of them can walk with the mouse.
// Optional sprintRadius extends the joystick's key-driven drag while Left Shift is held (#194).
// Absent or 0 leaves sprint off. It never shortens the normal radius or changes mouse walking.
//
// A MOBA's camera looks at the ground at a slant, so a circle on the ground is an oval on screen:
// "perspective" is its height over its width (1: seen from straight above). Skills and walking aim
// on the ground through it, so a skill lands under the cursor and not off to the side (#166).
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
    Skill,     // a key holds a skill's button and drags it from the hero toward the cursor; the release casts
    PadLeft,   // the gamepad's left analog stick drives a touch joystick
    PadRight,  // the gamepad's right analog stick drives a second touch joystick
};

inline constexpr bool AnalogStick(ControlKind kind) noexcept { return kind == ControlKind::PadLeft || kind == ControlKind::PadRight; }

// The look control's key until the player picks another: the key left of 1 on most keyboards.
constexpr unsigned kCameraKey = 0xC0;  // VK_OEM_3
constexpr int kDefaultSwipeMs = 120;
constexpr int kMinTapDurationMs = 10;
constexpr int kMinSwipeDurationMs = 20;
constexpr int kMaxDurationMs = 2000;
constexpr double kDefaultJoystickRadius = 0.09;
constexpr std::size_t kMaxJoysticks = 4;  // four players at one keyboard; six fingers are left for the rest
constexpr double kMaxDragRadius = 0.5;
constexpr unsigned kSprintKey = 0xA0;  // VK_LSHIFT
constexpr double kDefaultLookSensitivity = 1.0;  // the finger moves as far as the mouse would move the cursor
// A look control's turn limit in game heights a second (Control::lookLimit; 0: none, the default).
// Evil Lands needs about 2.6 (#207); a shooter wants none (#221).
constexpr double kMinLookLimit = 0.5, kMaxLookLimit = 20.0;
constexpr double kDefaultSkillRadius = 0.1;  // how far a skill's finger drags at most
constexpr double kDefaultSkillRange = 0.4;   // how far from the hero the cursor drags a skill all the way
constexpr double kDefaultWalkSpeed = 0.5;    // game heights a second: how long a click walks the hero
constexpr double kMinWalkSpeed = 0.05, kMaxWalkSpeed = 5.0;
constexpr double kMinSkillRange = 0.05, kMaxSkillRange = 1.5;
// Honor of Kings measured from #166's screenshots (a cursor at 49 degrees cast at 33); mobile MOBAs
// tilt their cameras alike. Profiles from before #166 get it too: they aimed as if seen from above.
constexpr double kDefaultPerspective = 0.6;
constexpr double kMinPerspective = 0.3, kMaxPerspective = 1.0;
// The modifiers a tap's, a swipe's or a skill's key is pressed with (Control::mods).
constexpr unsigned kCtrl = 1, kShift = 2;

struct Control {
    ControlKind kind = ControlKind::Tap;
    Point at;                                     // tap/swipe/skill: start point; joystick: centre; look: where a drag starts
    Point to{0.66, 0.5};                          // swipe: end point
    unsigned key = 0;                             // tap/swipe/skill: virtual key (mouse buttons too: VK_LBUTTON...); look: turns the camera on and off
    unsigned mods = 0;                            // tap/swipe/skill: kCtrl, kShift held with the key (Ctrl+Q)
    unsigned up = 'W', left = 'A', down = 'S', right = 'D';  // joystick (0: no key)
    unsigned walk = 0;                            // joystick: a mouse button that walks the hero to the cursor (0: none)
    double radius = kDefaultJoystickRadius;       // joystick; skill: how far its finger drags at most
    double sprintRadius = 0;                     // joystick keys with Left Shift held (0: disabled)
    double range = kDefaultSkillRange;            // skill: the cursor this far from the hero drags it all the way
    double sensitivity = kDefaultLookSensitivity;  // look: finger speed relative to the mouse
    double lookLimit = 0;                         // look: at most this many game heights a second (0: no limit)
    int durationMs = 0;                           // tap: 0 = hold while key down, >0 = short press ms; swipe: gesture duration ms
};

struct Profile {
    std::wstring package;
    unsigned toggle = 0x7B;      // VK_F12: turns the key map on and off for the game
    unsigned freeCursor = 0xA4;  // VK_LMENU: held, frees the cursor while the mouse looks around
    bool hints = true;           // the controls are drawn over the game
    Point hero{0.5, 0.5};        // where the game keeps the player's hero: walking and skills aim from it
    double walkSpeed = kDefaultWalkSpeed;
    double perspective = kDefaultPerspective;  // a ground circle's height over its width on screen
    std::vector<Control> controls;

    bool Looks() const noexcept;  // has a Look control
    bool Moba() const noexcept;   // walks to the cursor or has a skill: the hero counts
    std::size_t Joysticks() const noexcept;
    bool Walks() const noexcept;  // a joystick walks the hero to the cursor
};

// A tap's, a swipe's or a skill's key: these take combinations with Ctrl and Shift.
bool Keyed(const Control& control) noexcept;
// A joystick that has keys (a MOBA one may walk with the mouse only).
bool HasKeys(const Control& joystick) noexcept;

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
// A key with its modifiers ("Ctrl+Q", "Shift+1", "Q"); the key 0 when the name is not one.
struct Chord {
    unsigned key = 0, mods = 0;
};
Chord ChordFromName(std::wstring_view name);
std::wstring ChordName(unsigned key, unsigned mods);
// Ctrl and Shift, either side: they make combinations and bind on their own only when let go.
bool ModifierKey(unsigned key) noexcept;

// Whether a key from the keyboard hook (which tells left from right) is the profile's `key`
// ("Shift" matches both shift keys, "LShift" only the left one).
bool KeyMatches(unsigned profileKey, unsigned hookKey) noexcept;

}  // namespace WN::Keymap
