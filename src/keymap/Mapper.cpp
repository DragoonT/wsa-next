// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "keymap/Mapper.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace WN::Keymap {
namespace {

// The look finger is put back at its start when it gets this far from it (a fraction of the
// game's height, along either axis), or this close to the edge of the game (a fraction of its
// width or height), where its position would be cut and the motion lost.
constexpr double kLookReach = 0.35;
constexpr double kLookEdgeMargin = 0.01;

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
    for (const Control& c : m_profile.controls) {
        if (c.kind == ControlKind::Joystick) m_fingers[kJoystick].anchor = m_fingers[kJoystick].target = c.at;
        if (c.kind == ControlKind::Look) m_fingers[kLook].anchor = m_fingers[kLook].target = c.at;
    }
}

bool Mapper::Looking() const noexcept { return m_enabled && m_camera && !m_free && m_profile.Looks(); }

const Control* Mapper::LookControl() const noexcept {
    for (const Control& c : m_profile.controls) {
        if (c.kind == ControlKind::Look) return &c;
    }
    return nullptr;
}

Mapper::Finger* Mapper::TapFinger(int control) {
    for (std::size_t s = kFirstTap; s < m_fingers.size(); ++s) {
        if (m_fingers[s].owner == control) return &m_fingers[s];
    }
    return nullptr;
}

Mapper::Finger* Mapper::FreeTapFinger() {
    for (std::size_t s = kFirstTap; s < m_fingers.size(); ++s) {
        if (m_fingers[s].owner == -1 && !m_fingers[s].down) return &m_fingers[s];
    }
    return nullptr;  // eight fingers down already
}

void Mapper::UpdateJoystick() {
    Finger& f = m_fingers[kJoystick];
    f.want = (m_up != m_down) || (m_left != m_right);
    if (f.want) f.latched = true;
}

bool Mapper::Button(unsigned key, bool down) {
    if (KeyMatches(m_profile.toggle, key)) {
        if (down && !m_toggleHeld) {  // not the key's auto-repeat
            m_enabled = !m_enabled;
            if (!m_enabled) Reset();
        }
        m_toggleHeld = down;
        return true;
    }
    if (!m_enabled) return false;
    const Control* look = LookControl();
    if (look && KeyMatches(m_profile.freeCursor, key)) {
        m_free = down;
        return false;  // Windows still sees it: Alt+Tab works while the mouse looks around
    }
    // The camera has its own key: the cursor is free when the game comes to the front, so its
    // menus can be clicked, and the player turns the camera on when the match starts.
    if (look && KeyMatches(look->key, key)) {
        if (down && !m_cameraHeld) m_camera = !m_camera;
        m_cameraHeld = down;
        return true;
    }
    // While the cursor is free in a game with a camera, the mouse buttons are the cursor's: menus
    // need clicks. Without a camera, a button given to a control is that control's.
    if (Mouse(key) && look && !Looking()) return false;

    bool taken = false;
    for (int i = 0; i < static_cast<int>(m_profile.controls.size()); ++i) {
        const Control& c = m_profile.controls[static_cast<std::size_t>(i)];
        if (c.kind == ControlKind::Joystick) {
            bool* state = nullptr;
            if (KeyMatches(c.up, key)) state = &m_up;
            else if (KeyMatches(c.left, key)) state = &m_left;
            else if (KeyMatches(c.down, key)) state = &m_down;
            else if (KeyMatches(c.right, key)) state = &m_right;
            if (!state) continue;
            *state = down;
            UpdateJoystick();
            taken = true;
        } else if (c.kind == ControlKind::Tap && KeyMatches(c.key, key)) {
            taken = true;
            const auto idx = static_cast<std::size_t>(i);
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
        } else if (c.kind == ControlKind::Swipe && KeyMatches(c.key, key)) {
            taken = true;
            const auto idx = static_cast<std::size_t>(i);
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
        }
    }
    return taken;
}

void Mapper::Move(int dx, int dy) {
    if (!Looking()) return;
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
    if (width <= 0 || height <= 0) return frame;

    // Where the joystick and the look finger should be now.
    for (const Control& c : m_profile.controls) {
        if (c.kind == ControlKind::Joystick) {
            double x = (m_right ? 1.0 : 0.0) - (m_left ? 1.0 : 0.0), y = (m_down ? 1.0 : 0.0) - (m_up ? 1.0 : 0.0);
            if (x != 0 && y != 0) x *= std::sqrt(0.5), y *= std::sqrt(0.5);
            m_fingers[kJoystick].target = {c.at.x + x * c.radius * height / width, c.at.y + y * c.radius};
        } else if (c.kind == ControlKind::Look) {
            Finger& f = m_fingers[kLook];
            f.want = Looking();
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
                const double part = std::clamp(std::min(room(m_lookAtX, m_lookX, left, right), room(m_lookAtY, m_lookY, top, bottom)), 0.0, 1.0);
                m_lookAtX += m_lookX * part;
                m_lookAtY += m_lookY * part;
                m_lookX -= m_lookX * part;
                m_lookY -= m_lookY * part;
                m_lookEdge = part < 1.0;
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

    const std::uint64_t now = GetTickCount64();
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
        } else if (f.down && ((!f.want && !f.latched) || f.relift)) {  // lift, where it is
            place(f.sent);
            f.down = f.relift = false;
            frame.push_back(contact);
        } else if (!f.down && (f.want || f.latched)) {  // down at the anchor; the target in the next frame
            contact.flags = Touch::kDown;
            place(f.anchor);
            f.down = true;
            f.latched = false;
            if (f.timed) {
                f.startedAt = now;
                f.arrived = false;
            }
            frame.push_back(contact);
        } else if (f.down && (f.target.x != f.sent.x || f.target.y != f.sent.y)) {
            contact.flags = Touch::kDown;
            place(f.target);
            f.latched = false;
            frame.push_back(contact);
        } else {
            f.latched = false;
        }
        if (s >= kFirstTap && !f.down && !f.want && !f.latched) {  // the tap's slot is free again
            f.owner = -1;
            f.timed = f.swipe = f.arrived = false;
        }
    }
    return frame;
}

bool Mapper::Busy() const noexcept {
    return std::ranges::any_of(m_fingers, [](const Finger& f) { return f.down || f.want || f.latched; });
}

void Mapper::Reset() {
    for (Finger& f : m_fingers) f.want = f.latched = f.timed = f.swipe = f.arrived = false;
    std::ranges::fill(m_controlHeld, false);
    m_up = m_left = m_down = m_right = false;
    m_free = m_camera = false;
    m_lookX = m_lookY = 0;
    m_lookAtX = m_lookAtY = 0;
    m_lookEdge = false;
}

}  // namespace WN::Keymap
