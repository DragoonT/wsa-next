// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "keymap/Mapper.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace WN::Keymap {
namespace {

// The look finger is put back at its start when it would go further than this from it (a
// fraction of the game's height).
constexpr double kLookReach = 0.25;

bool Mouse(unsigned key) noexcept {
    return key == VK_LBUTTON || key == VK_RBUTTON || key == VK_MBUTTON || key == VK_XBUTTON1 || key == VK_XBUTTON2;
}

// A position on Android's display (0..65535 across it) from physical pixels.
std::uint16_t Scale(double pixel, LONG size) {
    if (size <= 0) return 0;
    return static_cast<std::uint16_t>(std::clamp(pixel * 65536.0 / size, 0.0, static_cast<double>(Touch::kMaxCoordinate)));
}

}  // namespace

Mapper::Mapper(Profile profile) : m_profile(std::move(profile)) {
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
            Finger* f = TapFinger(i);
            if (down) {
                if (!f) {
                    f = FreeTapFinger();
                    if (!f) continue;
                    f->owner = i;
                    f->anchor = f->target = c.at;
                }
                f->want = f->latched = true;
            } else if (f) {
                f->want = false;
            }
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
            if (!f.want || !f.down) {
                m_lookX = m_lookY = 0;  // a new drag starts at the start
            } else if (std::abs(m_lookX) > kLookReach * height || std::abs(m_lookY) > kLookReach * height) {
                f.relift = true;  // out of reach: lift, then start again from the start
                m_lookX = m_lookY = 0;
            }
            f.target = {c.at.x + m_lookX / width, c.at.y + m_lookY / height};
        }
    }

    for (std::size_t s = 0; s < m_fingers.size(); ++s) {
        Finger& f = m_fingers[s];
        Touch::Contact contact;
        contact.slot = static_cast<std::uint8_t>(s);
        const auto place = [&](const Point& p) {
            contact.x = Scale(content.left + std::clamp(p.x, 0.0, 1.0) * width, display.cx);
            contact.y = Scale(content.top + std::clamp(p.y, 0.0, 1.0) * height, display.cy);
            f.sent = p;
        };
        if (f.down && ((!f.want && !f.latched) || f.relift)) {  // lift, where it is
            place(f.sent);
            f.down = f.relift = false;
            frame.push_back(contact);
        } else if (!f.down && (f.want || f.latched)) {  // down at the anchor; the target in the next frame
            contact.flags = Touch::kDown;
            place(f.anchor);
            f.down = true;
            f.latched = false;
            frame.push_back(contact);
        } else if (f.down && (f.target.x != f.sent.x || f.target.y != f.sent.y)) {
            contact.flags = Touch::kDown;
            place(f.target);
            f.latched = false;
            frame.push_back(contact);
        } else {
            f.latched = false;
        }
        if (s >= kFirstTap && !f.down && !f.want && !f.latched) f.owner = -1;  // the tap's slot is free again
    }
    return frame;
}

bool Mapper::Busy() const noexcept {
    return std::ranges::any_of(m_fingers, [](const Finger& f) { return f.down || f.want || f.latched; });
}

void Mapper::Reset() {
    for (Finger& f : m_fingers) f.want = f.latched = false;
    m_up = m_left = m_down = m_right = false;
    m_free = m_camera = false;
    m_lookX = m_lookY = 0;
}

}  // namespace WN::Keymap
