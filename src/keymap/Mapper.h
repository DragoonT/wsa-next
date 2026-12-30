// WSA-Next © 2026 Marek Wesołowski - wesmar
// The keymapper's engine: keys and mouse in, fingers out. It does no input or output of its own:
// the session (keymap/Session.h) feeds it from the input hooks and sends its frames to Android.
//
// Fingers have fixed slots: 0 the joystick, 1 the mouse look, 2..9 the taps (eight at once). More
// joysticks, for games two to four people play on one keyboard (#229), take theirs from the end of
// the taps: 9, 8, 7. Each keeps its own finger, so no button pressed by one player can take the
// stick of another away; a key map with one joystick has all eight taps, as before. A
// finger that comes down first touches at its anchor (the joystick's centre, the look's start)
// and only in the next frame goes where it should be: a game sees a touch begin at the centre and
// then move, like a thumb does, which floating joysticks need. The look's finger is lifted and put
// back at its start when it reaches the edge of its area, as a thumb does on a phone; the mouse
// motion it has not made yet waits meanwhile, so a fast turn is never lost (#137).
//
// MOBA games (#148): the joystick's walk button pushes it from the hero toward the cursor. Held,
// the hero follows the cursor; let go, the hero walks on toward the point where it was let go for
// as long as the profile's walking speed says the way takes, as a click to move does on a PC. The
// joystick's keys take over at once. A skill's key puts a finger on the skill's button and drags
// it from there the way the cursor lies from the hero, further the further the cursor is (all the
// way at the skill's range); the release casts. A press shorter than a frame still aims before it
// lifts, so a short press casts at the cursor at once.
//
// Combinations (#155): a tap, a swipe or a skill can be Ctrl+Q while another is Q. A press goes
// to the bindings with the most of the held modifiers: with Ctrl down, Q is Ctrl+Q's alone (the
// joystick does not move either when Q is one of its keys). A key with no binding for what is
// held is the plain one's, so Shift held for running stops nothing. The release goes to whatever
// the press went to, whichever modifier was let go first.
#pragma once
#include <Windows.h>
#include "keymap/Pad.h"
#include "keymap/Profile.h"
#include "keymap/TouchProtocol.h"
#include <array>
#include <vector>

namespace WN::Keymap {

class Mapper {
public:
    explicit Mapper(Profile profile);

    const Profile& profile() const noexcept { return m_profile; }

    // A key or a mouse button (VK_LBUTTON...) from the hooks, with the modifiers held (kCtrl,
    // kShift, counting this key); true when the game must not see it. The toggle key turns the key
    // map on and off; while off, only the toggle key is taken.
    bool Button(unsigned key, bool down, unsigned mods = 0);
    // The session tracks Left Shift separately from chord modifiers; this never takes the key.
    void SprintHeld(bool held) noexcept { m_sprintHeld = held; }
    void Gamepad(const PadState& state);
    // Mouse movement in physical pixels; used while Looking().
    void Move(int dx, int dy);
    // The free cursor's left button over the game: a finger where it points (`at` from 0 to 1
    // across the game). It comes from the same touchscreen as the keys' fingers: Android cancels
    // a touch when another device starts one in the same window, so a click through WsaClient
    // would lift the joystick's finger.
    void Pointer(bool down, Point at);
    void PointerMove(Point at);
    // Where the cursor is over the game (0 to 1 across it): walking and skills aim at it.
    void Cursor(Point at) noexcept { m_cursor = at; }
    // The hero walks toward the cursor or a skill aims: frames must follow the cursor's moves.
    bool FollowsCursor() const noexcept;
    // The skill whose key is held (its control's index), -1 when none: the overlay shows its range.
    int AimingSkill() const noexcept;

    bool Enabled() const noexcept { return m_enabled; }
    // The mouse drives the look finger now: on, the profile has a look control, its key turned
    // the camera on, and the cursor is not freed (freeCursor held).
    bool Looking() const noexcept;
    // The camera is on, also while its free cursor is held.
    bool CameraOn() const noexcept;
    // The camera is on as the player left it, when their game comes back with a new Mapper. Its finger
    // waits for the mouse to move: at that moment Android still has the placeholder it shows without a
    // window in front above the game, and a finger put down there is lost with it.
    void KeepCamera() noexcept { m_camera = m_lookWaits = true; }

    // The next input frame for Android, only what changed (empty: nothing to send). `content` is
    // the game's part of its window and `display` Android's display, both in physical pixels.
    std::vector<Touch::Contact> Frame(const RECT& content, SIZE display);
    // A finger is down, or a change waits for a frame: frames must keep coming.
    bool Busy() const noexcept;
    // The last frame put a non-camera finger down: its move must wait a whole display frame, so the game
    // sees the touch begin where it should (a skill's button) before it moves.
    bool Began() const noexcept { return m_began; }
    // Lifts every finger in the next frames (the key map is turned off).
    void Reset();

private:
    struct Finger {
        bool want = false;     // should be down
        bool latched = false;  // was asked for since the last frame (a tap shorter than a frame still touches)
        bool down = false;     // as last sent
        bool relift = false;   // lift for one frame, then down again at the anchor
        bool timed = false;    // lifts automatically after durationMs (short tap or swipe)
        bool swipe = false;    // interpolates from anchor to swipeEnd over durationMs
        bool arrived = false;  // swipe reached swipeEnd; lift on the next frame
        bool aim = false;      // a skill: the target follows the cursor
        bool aimed = false;    // the skill's aim went out since it came down: it may lift
        Point anchor, target, sent, swipeEnd;
        std::uint64_t startedAt = 0;
        std::uint64_t durationMs = 0;
        int owner = -1;        // tap slots: the control holding it, or kPointer
    };
    // A joystick's keys that are down, and its finger.
    struct Stick {
        int control = -1;  // its control's index
        std::size_t slot = 0;
        bool up = false, left = false, down = false, right = false;
        bool Keys() const noexcept { return (up != down) || (left != right); }
    };
    static constexpr std::size_t kJoystick = 0, kLook = 1, kFirstTap = 2;
    static_assert(kFirstTap + kMaxJoysticks <= Touch::kSlots);  // a tap is left with every joystick there
    static constexpr int kPointer = -2;  // the owner of the cursor's finger
    static constexpr int kPadLeft = -3, kPadRight = -4;

    Finger* TapFinger(int control);
    Finger* FreeTapFinger();
    const Control* LookControl() const noexcept;
    Stick* StickOf(int control) noexcept;
    void UpdateJoystick(const Stick& stick, const Control& control);
    // A point's offset from the hero on the ground, in pixels, the depth stretched back by the
    // profile's perspective; `length` is its distance.
    struct Ground {
        double x = 0, y = 0, length = 0;
    };
    Ground ToGround(Point at, double width, double height) const noexcept;
    // Where a skill's finger goes for the cursor now, in a game `width` x `height` physical pixels.
    Point Aim(const Control& skill, double width, double height) const noexcept;

    Profile m_profile;
    PadState m_pad;
    std::array<Finger, Touch::kSlots> m_fingers{};
    std::vector<Stick> m_sticks;            // one per joystick, at most kMaxJoysticks
    std::size_t m_tapEnd = Touch::kSlots;   // the taps' slots end here: the joysticks after the first have the rest
    std::vector<bool> m_controlHeld;  // per control: its key went down for it and is not up yet (auto-repeat is no new press)
    bool m_enabled = true;
    bool m_toggleHeld = false;
    bool m_free = false;        // the cursor is freed (freeCursor held)
    bool m_camera = false;      // the look control's key turned the camera on
    bool m_cameraHeld = false;  // that key is down (its auto-repeat does not toggle again)
    bool m_lookWaits = false;   // the look finger comes down with the mouse's first move (KeepCamera)
    bool m_sprintHeld = false;
    double m_lookX = 0, m_lookY = 0;      // mouse motion the look finger has not made yet, physical pixels
    double m_lookAtX = 0, m_lookAtY = 0;  // the look finger's offset from its start, physical pixels
    bool m_lookEdge = false;              // it reached the edge of its reach: lift it in the next frame
    LONGLONG m_lookTime = 0;              // QueryPerformanceCounter of its last step; 0: it has not moved yet
    Point m_cursor{0.5, 0.5};             // over the game, 0 to 1
    bool m_walkHeld = false;              // the walk button is down: the hero follows the cursor
    bool m_walkReleased = false;          // it was let go at m_walkTo: the next frame starts the walk there
    Point m_walkTo;
    double m_walkX = 0, m_walkY = 0;      // the walk's direction (a unit vector in physical pixels)
    std::uint64_t m_walkUntil = 0;        // the walk after a release lasts until then (GetTickCount64); 0: none
    bool m_began = false;                 // the last frame put a non-camera finger down
};

}  // namespace WN::Keymap
