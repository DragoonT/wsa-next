// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "keymap/Mapper.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace WN::Keymap {
namespace {

// The look finger is put back at its start when it gets this far from it (a fraction of the
// game's height, along either axis), or this close to the edge of the game (a fraction of its
// width or height), where its position would be cut and the motion lost.
constexpr double kLookReach = 0.35;
constexpr double kLookEdgeMargin = 0.01;
// A look control's turn limit (Control::lookLimit, game heights a second) holds the finger back;
// faster mouse motion waits for the next frames. Games read a touch's travel per frame, and some
// turn less for a long jump: Evil Lands lost a quarter of a turn when the finger crossed its whole
// reach in a frame or two, and about 5 % (the error of the measurement) at 2.6 (#207). Shooters
// feel the same limit as a crosshair trailing the mouse (#221), so it is the profile's choice and
// off by default. In time, not per frame: displays run at 60 to 240 Hz. The longest step allowed
// is that of a 20 Hz frame, so a late frame does not jump.
constexpr double kLookLongestStep = 0.05;  // seconds
// The cursor this close to the hero (a fraction of the game's height) gives no direction: the hero
// stands while the walk button is held there, and a click there walks nowhere.
constexpr double kWalkDeadZone = 0.02;

// Seconds in a QueryPerformanceCounter span.
double Seconds(LONGLONG span) noexcept {
    static const double frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart);
    }();
    return static_cast<double>(span) / frequency;
}

bool Mouse(unsigned key) noexcept {
    return key == VK_LBUTTON || key == VK_RBUTTON || key == VK_MBUTTON || key == VK_XBUTTON1 || key == VK_XBUTTON2;
}

// A position on Android's display (0..65535 across it) from physical pixels.
std::uint16_t Scale(double pixel, LONG size) {
    if (size <= 0) return 0;
    return static_cast<std::uint16_t>(std::clamp(pixel * 65536.0 / size, 0.0, static_cast<double>(Touch::kMaxCoordinate)));
}

}  // namespace

Mapper::Mapper(Profile profile) : m_profile(std::move(profile)), m_controlHeld(m_profile.controls.size(), false) {
    for (int i = 0; i < static_cast<int>(m_profile.controls.size()); ++i) {
        const Control& c = m_profile.controls[static_cast<std::size_t>(i)];
        if (c.kind == ControlKind::Joystick && m_sticks.size() < kMaxJoysticks) {
            Stick stick;
            stick.control = i;
            stick.slot = m_sticks.empty() ? kJoystick : --m_tapEnd;
            m_fingers[stick.slot].anchor = m_fingers[stick.slot].target = c.at;
            m_sticks.push_back(stick);
        }
        if (c.kind == ControlKind::Look) m_fingers[kLook].anchor = m_fingers[kLook].target = c.at;
    }
}

void Mapper::Gamepad(const PadState& state) {
    const auto changes = m_pad.buttons ^ state.buttons;
    for (unsigned i = 0; i < kPadButtonCount; ++i) {
        const auto mask = std::uint64_t{1} << i;
        if (changes & mask) Button(kPadKeyBase + i, (state.buttons & mask) != 0);
    }
    m_pad = state;
}

bool Mapper::CameraOn() const noexcept { return m_enabled && m_camera && m_profile.Looks(); }
bool Mapper::Looking() const noexcept { return CameraOn() && !m_free; }

const Control* Mapper::LookControl() const noexcept {
    for (const Control& c : m_profile.controls) {
        if (c.kind == ControlKind::Look) return &c;
    }
    return nullptr;
}

Mapper::Finger* Mapper::TapFinger(int control) {
    for (std::size_t s = kFirstTap; s < m_tapEnd; ++s) {
        if (m_fingers[s].owner == control) return &m_fingers[s];
    }
    return nullptr;
}

Mapper::Finger* Mapper::FreeTapFinger() {
    for (std::size_t s = kFirstTap; s < m_tapEnd; ++s) {
        if (m_fingers[s].owner == -1 && !m_fingers[s].down) return &m_fingers[s];
    }
    return nullptr;  // every tap's finger is down already
}

Mapper::Stick* Mapper::StickOf(int control) noexcept {
    const auto stick = std::ranges::find(m_sticks, control, &Stick::control);
    return stick == m_sticks.end() ? nullptr : &*stick;
}

void Mapper::UpdateJoystick(const Stick& stick, const Control& control) {
    Finger& f = m_fingers[stick.slot];
    f.want = stick.Keys() || (control.walk && (m_walkHeld || m_walkReleased || m_walkUntil != 0));
    if (f.want) f.latched = true;
}

bool Mapper::FollowsCursor() const noexcept {
    if (!m_enabled) return false;
    if (m_walkHeld) return true;
    for (std::size_t s = kFirstTap; s < m_fingers.size(); ++s) {
        const Finger& f = m_fingers[s];
        if (f.aim && (f.down || f.want || f.latched)) return true;
    }
    return false;
}

int Mapper::AimingSkill() const noexcept {
    if (!m_enabled) return -1;
    for (std::size_t i = 0; i < m_profile.controls.size(); ++i) {
        if (m_profile.controls[i].kind == ControlKind::Skill && m_controlHeld[i]) return static_cast<int>(i);
    }
    return -1;
}

Mapper::Ground Mapper::ToGround(Point at, double width, double height) const noexcept {
    // The camera squashes the ground's depth on screen; stretched back, the offset is the direction
    // and the distance on the ground, which is what the game's sticks steer (#166).
    const double perspective = std::clamp(m_profile.perspective, kMinPerspective, kMaxPerspective);
    const double dx = (at.x - m_profile.hero.x) * width, dy = (at.y - m_profile.hero.y) * height / perspective;
    return {dx, dy, std::hypot(dx, dy)};
}

Point Mapper::Aim(const Control& skill, double width, double height) const noexcept {
    const Ground g = ToGround(m_cursor, width, height);
    if (g.length < 1.0 || height <= 0 || width <= 0) return skill.at;  // on the hero: the game's own aim
    const double reach = std::min(1.0, g.length / (skill.range * height)) * skill.radius * height;
    return {skill.at.x + g.x / g.length * reach / width, skill.at.y + g.y / g.length * reach / height};
}

bool Mapper::Button(unsigned key, bool down, unsigned mods) {
    if (KeyMatches(m_profile.toggle, key)) {
        if (down && !m_toggleHeld) {  // not the key's auto-repeat
            m_enabled = !m_enabled;
            if (!m_enabled) Reset();
        }
        m_toggleHeld = down;
        return true;
    }
    const Control* look = LookControl();
    // Let go also while the key map is off, or the camera key's next press counted as its auto-repeat.
    if (look && !down && KeyMatches(look->key, key)) m_cameraHeld = false;
    if (!m_enabled) return false;
    if (look && KeyMatches(m_profile.freeCursor, key)) {
        m_free = down;
        return false;  // Windows still sees it: Alt+Tab works while the mouse looks around
    }
    // The camera has its own key: the cursor is free when the game comes to the front, so its
    // menus can be clicked, and the player turns the camera on when the match starts. With the
    // setting on, a game that was only left for a moment finds it as it was (Session.cpp).
    if (look && KeyMatches(look->key, key)) {
        if (down && !m_cameraHeld) {
            m_camera = !m_camera;
            m_lookWaits = false;
        }
        m_cameraHeld = down;
        return true;
    }
    // While the cursor is free in a game with a camera, the mouse buttons are the cursor's: menus
    // need clicks. Without a camera, a button given to a control is that control's. Only presses:
    // a button pressed while the camera looked and let go after the cursor was freed (Alt, the
    // camera's key) still lifts its finger. Ignored, the finger stayed down and the control's next
    // press was taken for the old one. A free click's release reaches no control (none holds it).
    if (Mouse(key) && look && !Looking() && down) return false;

    // The bindings a press goes to: those of the key with the most of the held modifiers (Ctrl+Q
    // over Q while Ctrl is down; Q alone when there is no Ctrl+Q). -1: none.
    int chord = -1;
    if (down) {
        for (const Control& c : m_profile.controls) {
            if (Keyed(c) && KeyMatches(c.key, key) && (c.mods & ~mods) == 0) chord = std::max(chord, std::popcount(c.mods));
        }
    }
    // A keyed control this key event is for: the press of its combination, the release of its press.
    const auto mine = [&](const Control& c, std::size_t idx) {
        if (!KeyMatches(c.key, key)) return false;
        return down ? (c.mods & ~mods) == 0 && std::popcount(c.mods) == chord : static_cast<bool>(m_controlHeld[idx]);
    };

    bool taken = false;
    for (int i = 0; i < static_cast<int>(m_profile.controls.size()); ++i) {
        const Control& c = m_profile.controls[static_cast<std::size_t>(i)];
        const auto idx = static_cast<std::size_t>(i);
        if (Keyed(c) && !down && KeyMatches(c.key, key)) taken = true;  // its press was the key map's (or reached nobody)
        if (c.kind == ControlKind::Joystick) {
            if (down && chord > 0) continue;  // a combination took the key (or the button)
            Stick* const stick = StickOf(i);
            if (!stick) continue;
            if (c.walk && KeyMatches(c.walk, key)) {
                if (down) {
                    m_walkHeld = true;
                    m_walkReleased = false;
                    m_walkUntil = 0;  // a new walk replaces the last click's
                } else if (m_walkHeld) {
                    m_walkHeld = false;
                    m_walkReleased = true;
                    m_walkTo = m_cursor;
                }
                UpdateJoystick(*stick, c);
                taken = true;
                continue;
            }
            bool* state = nullptr;
            if (KeyMatches(c.up, key)) state = &stick->up;
            else if (KeyMatches(c.left, key)) state = &stick->left;
            else if (KeyMatches(c.down, key)) state = &stick->down;
            else if (KeyMatches(c.right, key)) state = &stick->right;
            if (!state) continue;
            *state = down;
            if (down && c.walk) {  // the keys take over from a click's walk
                m_walkReleased = false;
                m_walkUntil = 0;
            }
            UpdateJoystick(*stick, c);
            taken = true;
        } else if (c.kind == ControlKind::Tap && mine(c, idx)) {
            taken = true;
            if (c.durationMs > 0) {
                if (down && !m_controlHeld[idx]) {
                    Finger* f = TapFinger(i);
                    if (!f) {
                        f = FreeTapFinger();
                        if (!f) {
                            m_controlHeld[idx] = true;
                            continue;
                        }
                        f->owner = i;
                    }
                    f->relift = f->down;
                    f->anchor = f->target = c.at;
                    f->timed = true;
                    f->swipe = false;
                    f->arrived = false;
                    f->startedAt = 0;
                    f->durationMs = static_cast<std::uint64_t>(c.durationMs);
                    f->want = f->latched = true;
                }
                m_controlHeld[idx] = down;
            } else {
                m_controlHeld[idx] = down;
                Finger* f = TapFinger(i);
                if (down) {
                    if (!f) {
                        f = FreeTapFinger();
                        if (!f) continue;
                        f->owner = i;
                        f->anchor = f->target = c.at;
                    }
                    f->timed = f->swipe = f->arrived = false;
                    f->want = f->latched = true;
                } else if (f) {
                    f->want = false;
                }
            }
        } else if (c.kind == ControlKind::Swipe && mine(c, idx)) {
            taken = true;
            if (down && !m_controlHeld[idx]) {
                Finger* f = TapFinger(i);
                if (!f) {
                    f = FreeTapFinger();
                    if (!f) {
                        m_controlHeld[idx] = true;
                        continue;
                    }
                    f->owner = i;
                }
                f->relift = f->down;
                f->anchor = f->target = c.at;
                f->swipeEnd = c.to;
                f->timed = true;
                f->swipe = true;
                f->arrived = false;
                f->startedAt = 0;
                f->durationMs = static_cast<std::uint64_t>(c.durationMs > 0 ? c.durationMs : kDefaultSwipeMs);
                f->want = f->latched = true;
            }
            m_controlHeld[idx] = down;
        } else if (c.kind == ControlKind::Skill && mine(c, idx)) {
            taken = true;
            if (down && !m_controlHeld[idx]) {  // not the key's auto-repeat
                Finger* f = TapFinger(i);
                if (!f) {
                    f = FreeTapFinger();
                    if (!f) {
                        m_controlHeld[idx] = true;
                        continue;
                    }
                    f->owner = i;
                }
                f->relift = f->down;  // the last cast's finger has not lifted yet: lift it first
                f->anchor = f->target = c.at;
                f->timed = f->swipe = f->arrived = false;
                f->aim = true;
                f->aimed = false;
                f->want = f->latched = true;
            } else if (!down) {
                if (Finger* f = TapFinger(i)) f->want = false;  // casts once its aim went out
            }
            m_controlHeld[idx] = down;
        }
    }
    return taken;
}

void Mapper::Move(int dx, int dy) {
    if (!Looking()) return;
    m_lookWaits = false;
    const Control* look = LookControl();
    m_lookX += dx * look->sensitivity;
    m_lookY += dy * look->sensitivity;
}

void Mapper::Pointer(bool down, Point at) {
    Finger* f = TapFinger(kPointer);
    if (!down) {
        if (f) f->want = false;
        return;
    }
    if (!m_enabled) return;
    if (!f) {
        f = FreeTapFinger();
        if (!f) return;
        f->owner = kPointer;
    }
    f->relift = f->down;  // the last click's finger is still down: lift it before this one
    f->anchor = f->target = at;
    f->want = f->latched = true;
}

void Mapper::PointerMove(Point at) {
    if (Finger* f = TapFinger(kPointer); f && f->want) f->target = at;  // a drag
}

std::vector<Touch::Contact> Mapper::Frame(const RECT& content, SIZE display) {
    const double width = content.right - content.left, height = content.bottom - content.top;
    std::vector<Touch::Contact> frame;
    m_began = false;
    if (width <= 0 || height <= 0) return frame;

    const std::uint64_t now = GetTickCount64();
    // Where the joysticks, the look finger and the skills' fingers should be now.
    for (int i = 0; i < static_cast<int>(m_profile.controls.size()); ++i) {
        const Control& c = m_profile.controls[static_cast<std::size_t>(i)];
        if (c.kind == ControlKind::Joystick) {
            const Stick* const stick = StickOf(i);
            if (!stick) continue;
            double x = (stick->right ? 1.0 : 0.0) - (stick->left ? 1.0 : 0.0), y = (stick->down ? 1.0 : 0.0) - (stick->up ? 1.0 : 0.0);
            if (x != 0 && y != 0) x *= std::sqrt(0.5), y *= std::sqrt(0.5);
            double radius = c.radius;
            if (stick->Keys()) {
                if (c.walk) {  // the keys walk; a walk button let go meanwhile is forgotten
                    m_walkReleased = false;
                    m_walkUntil = 0;
                }
                if (m_sprintHeld) radius = std::max(radius, c.sprintRadius);
            } else if (c.walk) {
                if (m_walkReleased) {
                    // A click, or the end of a held walk: on toward that point, as long as the way takes.
                    m_walkReleased = false;
                    const Ground g = ToGround(m_walkTo, width, height);
                    if (g.length >= kWalkDeadZone * height) {
                        m_walkX = g.x / g.length;
                        m_walkY = g.y / g.length;
                        const double seconds = g.length / height / std::max(m_profile.walkSpeed, kMinWalkSpeed);
                        m_walkUntil = std::max<std::uint64_t>(now + static_cast<std::uint64_t>(seconds * 1000.0), 1);
                    }
                }
                if (m_walkHeld) {
                    const Ground g = ToGround(m_cursor, width, height);
                    if (g.length >= kWalkDeadZone * height) x = g.x / g.length, y = g.y / g.length;  // otherwise the hero stands
                } else if (m_walkUntil != 0 && now >= m_walkUntil) {
                    m_walkUntil = 0;  // there
                } else if (m_walkUntil != 0) {
                    x = m_walkX, y = m_walkY;
                }
            }
            Finger& f = m_fingers[stick->slot];
            f.want = stick->Keys() || (c.walk && (m_walkHeld || m_walkUntil != 0));
            f.target = {c.at.x + x * radius * height / width, c.at.y + y * radius};
        } else if (AnalogStick(c.kind)) {
            const bool left = c.kind == ControlKind::PadLeft;
            const int owner = left ? kPadLeft : kPadRight;
            const PadStick stick = left ? m_pad.left : m_pad.right;
            const bool moving = m_enabled && (stick.x != 0 || stick.y != 0);
            Finger* f = TapFinger(owner);
            if (!f && moving) {
                f = FreeTapFinger();
                if (f) {
                    *f = Finger{};
                    f->owner = owner;
                    f->anchor = c.at;
                }
            }
            if (f) {
                f->want = moving;
                f->target = {c.at.x + stick.x * c.radius * height / width, c.at.y + stick.y * c.radius};
            }
        } else if (c.kind == ControlKind::Look) {
            Finger& f = m_fingers[kLook];
            f.want = Looking() && !m_lookWaits;
            LARGE_INTEGER tick;
            QueryPerformanceCounter(&tick);
            const double elapsed = m_lookTime ? std::clamp(Seconds(tick.QuadPart - m_lookTime), 0.0, kLookLongestStep) : kLookLongestStep;
            m_lookTime = f.want ? tick.QuadPart : 0;
            if (!f.want) {
                m_lookX = m_lookY = 0;  // nothing waits once the mouse stops looking around
                m_lookAtX = m_lookAtY = 0;
                m_lookEdge = false;
            } else if (!f.down || f.relift) {
                m_lookAtX = m_lookAtY = 0;  // it comes down at its start; the motion meanwhile waits
            } else if (m_lookEdge) {
                // At the edge since the last frame: lifted there and down at the start again, both
                // in this frame (below), so the camera misses no frame; it moves on in the next.
                f.relift = true;
                m_lookAtX = m_lookAtY = 0;
                m_lookEdge = false;
            } else if (m_lookX != 0 || m_lookY != 0) {
                // The waiting motion, as far as the finger can go: it stops on the edge of its reach
                // (a square around its start, cut by the edges of the game) and the rest waits for
                // the next drag. A fast turn used to throw the motion away there, so the camera
                // stood still (#137).
                const double reach = kLookReach * height;
                const double right = std::min(reach, (1.0 - kLookEdgeMargin - c.at.x) * width);
                const double left = -std::min(reach, (c.at.x - kLookEdgeMargin) * width);
                const double bottom = std::min(reach, (1.0 - kLookEdgeMargin - c.at.y) * height);
                const double top = -std::min(reach, (c.at.y - kLookEdgeMargin) * height);
                const auto room = [](double at, double step, double low, double high) {
                    return step > 0 ? (high - at) / step : step < 0 ? (low - at) / step : 1.0;
                };
                const double edge = std::clamp(std::min(room(m_lookAtX, m_lookX, left, right), room(m_lookAtY, m_lookY, top, bottom)), 0.0, 1.0);
                // No faster than the profile's limit: the rest of a fast turn waits for the next frames.
                const double pace = c.lookLimit > 0 ? std::min(1.0, c.lookLimit * height * elapsed / std::hypot(m_lookX, m_lookY)) : 1.0;
                const double part = std::min(edge, pace);
                m_lookAtX += m_lookX * part;
                m_lookAtY += m_lookY * part;
                m_lookX -= m_lookX * part;
                m_lookY -= m_lookY * part;
                m_lookEdge = edge < 1.0 && edge <= pace;
                // At most one drag's worth waits. More piled up during a long fast turn, and the
                // camera kept turning after the mouse had stopped (#143).
                if (const double most = std::max(std::abs(m_lookX), std::abs(m_lookY)); most > reach) {
                    m_lookX *= reach / most;
                    m_lookY *= reach / most;
                }
            }
            f.target = {c.at.x + m_lookAtX / width, c.at.y + m_lookAtY / height};
        }
    }
    for (std::size_t s = kFirstTap; s < m_fingers.size(); ++s) {
        Finger& f = m_fingers[s];
        if (f.aim && f.owner >= 0 && static_cast<std::size_t>(f.owner) < m_profile.controls.size())
            f.target = Aim(m_profile.controls[static_cast<std::size_t>(f.owner)], width, height);
    }

    for (std::size_t s = 0; s < m_fingers.size(); ++s) {
        Finger& f = m_fingers[s];
        if (s >= kFirstTap && f.down && !f.relift && f.timed) {
            if (f.swipe) {
                if (f.arrived) {
                    f.want = false;
                } else {
                    const double elapsed = static_cast<double>(now - f.startedAt);
                    const double t = f.durationMs > 0 ? std::clamp(elapsed / static_cast<double>(f.durationMs), 0.0, 1.0) : 1.0;
                    f.target = {f.anchor.x + (f.swipeEnd.x - f.anchor.x) * t, f.anchor.y + (f.swipeEnd.y - f.anchor.y) * t};
                    if (t >= 1.0) {
                        f.target = f.swipeEnd;
                        f.arrived = true;
                    }
                }
            } else if (now - f.startedAt >= f.durationMs) {
                f.want = false;
            }
        }
        Touch::Contact contact;
        contact.slot = static_cast<std::uint8_t>(s);
        const auto place = [&](const Point& p) {
            contact.x = Scale(content.left + std::clamp(p.x, 0.0, 1.0) * width, display.cx);
            contact.y = Scale(content.top + std::clamp(p.y, 0.0, 1.0) * height, display.cy);
            f.sent = p;
        };
        if (s == kLook && f.down && f.relift && f.want) {
            // Lifted where it is and down at its start in one frame: Android sees the touch end
            // and a new one begin at once (touch.cpp writes them in order). The move follows in
            // the next frame, as after every touch that begins.
            place(f.sent);
            frame.push_back(contact);
            contact.flags = Touch::kDown;
            place(f.anchor);
            f.relift = false;
            frame.push_back(contact);
        } else if (f.down && ((!f.want && !f.latched && (!f.aim || f.aimed)) || f.relift)) {  // lift, where it is (a skill casts)
            place(f.sent);
            f.down = f.relift = false;
            frame.push_back(contact);
        } else if (!f.down && (f.want || f.latched)) {  // down at the anchor; the target in the next frame
            contact.flags = Touch::kDown;
            place(f.anchor);
            f.down = true;
            f.latched = false;
            // The camera is already anchored by this frame. Its first move follows on the
            // very next tick, just like a re-anchor during a turn. Skills still need a full
            // display interval between their button and a quick aim/cast.
            if (s != kLook) m_began = true;
            if (f.timed) {
                f.startedAt = now;
                f.arrived = false;
            }
            frame.push_back(contact);
        } else if (f.down && (f.target.x != f.sent.x || f.target.y != f.sent.y)) {
            contact.flags = Touch::kDown;
            place(f.target);
            f.latched = false;
            f.aimed = f.aim;
            frame.push_back(contact);
        } else {
            f.latched = false;
            if (f.down) f.aimed = f.aim;  // a skill aimed where it came down (the cursor on the hero)
        }
        if (s >= kFirstTap && !f.down && !f.want && !f.latched) {  // the tap's slot is free again
            f.owner = -1;
            f.timed = f.swipe = f.arrived = f.aim = f.aimed = false;
        }
    }
    return frame;
}

bool Mapper::Busy() const noexcept {
    return std::ranges::any_of(m_fingers, [](const Finger& f) { return f.down || f.want || f.latched; });
}

void Mapper::Reset() {
    for (Finger& f : m_fingers) f.want = f.latched = f.timed = f.swipe = f.arrived = false;
    for (Finger& f : m_fingers) f.aimed = true;  // a skill that aims lifts in the next frame too
    std::ranges::fill(m_controlHeld, false);
    for (Stick& stick : m_sticks) stick.up = stick.left = stick.down = stick.right = false;
    m_sprintHeld = false;
    m_pad = {};
    m_walkHeld = m_walkReleased = false;
    m_walkUntil = 0;
    m_free = m_camera = false;
    m_lookX = m_lookY = 0;
    m_lookAtX = m_lookAtY = 0;
    m_lookEdge = false;
    m_lookTime = 0;
}

}  // namespace WN::Keymap
