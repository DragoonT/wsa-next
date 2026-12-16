// WSA-Next © 2026 Marek Wesołowski - wesmar
// The keymapper's touch protocol between WSA-Next.exe and wsa-touch in Android
// (android/device/wsa/wsa_x86_64/touch/protocol.h, kept identical). Little-endian, over the
// Hyper-V socket "WSKM"; the host connects.
//
// Every message is a Frame followed by `length` bytes of payload.
//   host -> daemon  kOpHello     payload: uint32 protocol version
//   daemon -> host  kOpHello     payload: HelloAnswer
//   host -> daemon  kOpContacts  `count` contacts, payload: Contact[count]; one input frame in
//                                Android (one SYN_REPORT), so fingers that move together arrive together
//   host -> daemon  kOpRelease   lifts every finger (no payload); also done when the host goes away
//   host -> daemon  kOpTarget    payload: the package name of the Android app in front on Windows
//                                (ASCII, no terminator, at most kMaxPackage bytes); since version 2.
//                                WSA gives every monitor an Android display of its own: Android ties
//                                the touchscreen to the display that shows this app.
//   host -> daemon  kOpMouseDevice  payload: uint8, 1 for the relative mouse device, 0 for none;
//                                since version 3. Android sees a mouse only while the host wants one
//                                (the user's setting): games that see a mouse can change their controls.
//   host -> daemon  kOpMouse     payload: MouseReport, one frame of the relative mouse; since
//                                version 3, only while an app has pointer capture.
//   daemon -> host  kOpCapture   payload: uint8, 1 while an app has pointer capture, 0 otherwise
//                                (sys.wsa.mouse.capture, frameworks/base 0019); to hosts of version 3
//                                and later, after the hello answer and at each change.
#pragma once
#include <cstdint>

namespace WN::Keymap::Touch {

inline constexpr std::uint32_t kPort = 0x57534B4D;   // "WSKM"
inline constexpr std::uint32_t kMagic = 0x4D4B5357;  // 'W','S','K','M' in memory
inline constexpr std::uint32_t kVersion = 3;

inline constexpr std::uint8_t kOpHello = 1, kOpContacts = 2, kOpRelease = 3, kOpTarget = 4, kOpMouseDevice = 5,
                               kOpMouse = 6, kOpCapture = 7;

inline constexpr std::uint8_t kSlots = 10;                // fingers at once
inline constexpr std::uint16_t kMaxCoordinate = 0xFFFF;  // x and y: 0..65535 across the touchscreen's display

struct Frame {
    std::uint32_t magic = kMagic;
    std::uint8_t op = 0;
    std::uint8_t count = 0;
    std::uint16_t length = 0;
};
static_assert(sizeof(Frame) == 8);

// One finger. A slot is down from the first contact with kDown until one without it.
inline constexpr std::uint8_t kDown = 0x01;
struct Contact {
    std::uint8_t slot = 0;
    std::uint8_t flags = 0;
    std::uint16_t x = 0;
    std::uint16_t y = 0;
    std::uint16_t reserved = 0;
};
static_assert(sizeof(Contact) == 8);

struct HelloAnswer {
    std::uint32_t version = kVersion;
    std::uint8_t slots = kSlots;
    std::uint8_t reserved[3] = {};
};
static_assert(sizeof(HelloAnswer) == 8);

// One frame of the relative mouse: the movement in mouse counts, the wheels in notches (positive:
// away from the user, and right), and the buttons held now.
inline constexpr std::uint8_t kMouseLeft = 0x01, kMouseRight = 0x02, kMouseMiddle = 0x04, kMouseBack = 0x08,
                              kMouseForward = 0x10;
struct MouseReport {
    std::int16_t dx = 0;
    std::int16_t dy = 0;
    std::int8_t wheel = 0;
    std::int8_t hwheel = 0;
    std::uint8_t buttons = 0;
    std::uint8_t reserved = 0;
};
static_assert(sizeof(MouseReport) == 8);

// A system property's value at most (PROP_VALUE_MAX - 1): the daemon publishes the package in one.
inline constexpr std::uint16_t kMaxPackage = 91;

// Version 1 daemons take at most kSlots contacts (80 bytes): the host sends kOpTarget only to
// version 2 and later.
inline constexpr std::uint16_t kMaxPayload = 96;
static_assert(kMaxPayload >= kSlots * sizeof(Contact) && kMaxPayload >= kMaxPackage);

}  // namespace WN::Keymap::Touch
