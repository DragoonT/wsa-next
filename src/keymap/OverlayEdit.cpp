// WSA-Next © 2026 Marek Wesołowski - wesmar
// The editor: choosing, dragging and binding controls, adding and removing them.
#include <Windows.h>
#include <windowsx.h>
#include "keymap/OverlayDetail.h"

namespace WN::Keymap {

using namespace OverlayDetail;

namespace {

// A button, a swipe, a skill or a joystick acts on this key.
bool UsesKey(const Control& c, unsigned key) noexcept {
    return (Keyed(c) && KeyMatches(c.key, key)) ||
           (c.kind == ControlKind::Joystick && (KeyMatches(c.walk, key) || KeyMatches(c.up, key) || KeyMatches(c.left, key) ||
                                                KeyMatches(c.down, key) || KeyMatches(c.right, key)));
}

}  // namespace

Overlay::Impl::Hit Overlay::Impl::HitControl(D2D1_POINT_2F p) {
    Canvas canvas(*target.Get(), fonts);  // measures only
    const auto within = [&p](D2D1_POINT_2F at, float reach) {
        const float dx = p.x - at.x, dy = p.y - at.y;
        return dx * dx + dy * dy <= reach * reach;
    };
    if (selected >= 0 && edit->controls[static_cast<std::size_t>(selected)].kind == ControlKind::Skill) {
        const Control& skill = edit->controls[static_cast<std::size_t>(selected)];
        if (within(RangeHandle(skill), fonts.F(11))) return {selected, false, false, true, false};
        if (within(SlantHandle(skill), fonts.F(11))) return {selected, false, false, false, true};
    }
    if (edit->Moba() && within(Pos(edit->hero), HeroRadius())) return {-1, false, true, false};
    // Check swipe arrow endpoints first so grabbing the tip always works even on short swipes.
    const float tipReach = fonts.F(13);
    for (int i = static_cast<int>(edit->controls.size()) - 1; i >= 0; --i) {
        const Control& ctl = edit->controls[static_cast<std::size_t>(i)];
        if (ctl.kind != ControlKind::Swipe) continue;
        const D2D1_POINT_2F to = Pos(ctl.to);
        const float dx = p.x - to.x, dy = p.y - to.y;
        if (dx * dx + dy * dy <= tipReach * tipReach) return {i, true};
    }
    for (int i = static_cast<int>(edit->controls.size()) - 1; i >= 0; --i) {
        const Control& ctl = edit->controls[static_cast<std::size_t>(i)];
        const D2D1_POINT_2F at = Pos(ctl.at);
        const float dx = p.x - at.x, dy = p.y - at.y;
        if (ctl.kind == ControlKind::Tap || ctl.kind == ControlKind::Swipe || ctl.kind == ControlKind::Skill) {
            const D2D1_RECT_F r = TapRect(canvas, ctl);
            if (p.x >= r.left && p.x <= r.right && p.y >= r.top && p.y <= r.bottom) return {i, false};
        } else {
            const float reach = ctl.kind == ControlKind::Joystick || AnalogStick(ctl.kind) ? JoyRadius(ctl) + fonts.F(13) : TapRadius();
            if (dx * dx + dy * dy <= reach * reach) return {i, false};
        }
    }
    return {};
}

// Where a new control goes: not on another one, nor under the hero's figure, which is drawn
// over it and takes its clicks.
Point Overlay::Impl::FreeSpot(Point from) const {
    const auto overlaps = [](const Point& a, const Point& b) { return std::abs(a.x - b.x) < 0.04 && std::abs(a.y - b.y) < 0.06; };
    const auto taken = [&](const Point& p) {
        return (edit->Moba() && overlaps(edit->hero, p)) ||
               std::ranges::any_of(edit->controls, [&](const Control& c) { return overlaps(c.at, p); });
    };
    for (int i = 0; i < 12 && taken(from); ++i) from.x = std::fmod(from.x + 0.06, 0.94) + 0.03;
    return from;
}

// The joystick + Joystick adds. The first is W, A, S, D on the left, where games keep theirs. Each
// one after it is another player's (#229): in a corner that has none yet, with the first set of keys
// nothing in the key map uses. With no set left it comes without keys, and the player presses four.
Control Overlay::Impl::NextJoystick() const {
    constexpr Point kCorners[] = {{0.16, 0.7}, {0.84, 0.7}, {0.16, 0.3}, {0.84, 0.3}};
    constexpr unsigned kSets[][4] = {{'W', 'A', 'S', 'D'},
                                     {VK_UP, VK_LEFT, VK_DOWN, VK_RIGHT},
                                     {'I', 'J', 'K', 'L'},
                                     {VK_NUMPAD8, VK_NUMPAD4, VK_NUMPAD5, VK_NUMPAD6}};
    Control c;
    c.kind = ControlKind::Joystick;
    c.at = kCorners[0];
    if (edit->Joysticks() == 0) return c;
    const auto occupied = [this](const Point& corner) {
        return std::ranges::any_of(edit->controls, [&](const Control& x) {
            return x.kind == ControlKind::Joystick && std::abs(x.at.x - corner.x) < 0.2 && std::abs(x.at.y - corner.y) < 0.2;
        });
    };
    const auto corner = std::ranges::find_if_not(kCorners, occupied);
    c.at = FreeSpot(corner == std::end(kCorners) ? Point{0.5, 0.5} : *corner);
    const auto taken = [this](unsigned key) {
        return KeyMatches(edit->toggle, key) || KeyMatches(edit->freeCursor, key) ||
               std::ranges::any_of(edit->controls, [key](const Control& x) {
                   return UsesKey(x, key) || (x.kind == ControlKind::Look && KeyMatches(x.key, key));
               });
    };
    const auto set = std::ranges::find_if(kSets, [&](const auto& keys) { return std::ranges::none_of(keys, taken); });
    const bool found = set != std::end(kSets);
    c.up = found ? (*set)[0] : 0;
    c.left = found ? (*set)[1] : 0;
    c.down = found ? (*set)[2] : 0;
    c.right = found ? (*set)[3] : 0;
    return c;
}

void Overlay::Impl::Do(Action action) {
    Profile& p = *edit;
    Control c;
    switch (action) {
    case Action::AddTap:
        c.at = FreeSpot({0.5, 0.5});
        break;
    case Action::AddSwipe:
        c.kind = ControlKind::Swipe;
        c.at = FreeSpot({0.42, 0.5});
        c.to = {std::min(0.95, c.at.x + 0.16), c.at.y};
        c.durationMs = kDefaultSwipeMs;
        break;
    case Action::AddJoystick:
        if (p.Joysticks() >= kMaxJoysticks) return;  // also here: the toolbar shows what it was when last drawn
        c = NextJoystick();
        break;
    case Action::AddLook:
        c.kind = ControlKind::Look;
        c.key = kCameraKey;
        c.at = FreeSpot({0.65, 0.45});
        break;
    case Action::AddMoba: {
        if (p.Walks()) return;
        // The right mouse button walks the hero to the cursor. A new joystick for it has no
        // keys (#155): MOBA games use letters for items and spells, and the player adds keys
        // only when the game walks with them too. A joystick there already keeps its keys and
        // gets the button. The hero's figure shows up to be put on the hero.
        heroChosen = false;
        assign = -1;
        const auto joystick = std::ranges::find_if(p.controls, [](const Control& x) { return x.kind == ControlKind::Joystick; });
        if (joystick != p.controls.end()) {
            joystick->walk = VK_RBUTTON;
            selected = static_cast<int>(joystick - p.controls.begin());
            Render();
            return;
        }
        c.kind = ControlKind::Joystick;
        c.at = {0.16, 0.7};
        c.up = c.left = c.down = c.right = 0;
        c.walk = VK_RBUTTON;
        break;
    }
    case Action::AddSkill:
        c.kind = ControlKind::Skill;
        c.at = FreeSpot({0.8, 0.72});
        c.radius = kDefaultSkillRadius;
        c.range = kDefaultSkillRange;
        break;
    case Action::AddPad: {
        const auto add = [&](ControlKind kind, Point at) {
            if (std::ranges::any_of(p.controls, [kind](const Control& x) { return x.kind == kind; })) return;
            Control stick;
            stick.kind = kind;
            stick.at = FreeSpot(at);
            p.controls.push_back(stick);
            selected = static_cast<int>(p.controls.size()) - 1;
        };
        add(ControlKind::PadLeft, {0.19, 0.73});
        add(ControlKind::PadRight, {0.81, 0.73});
        heroChosen = false;
        assign = -1;
        Render();
        return;
    }
    case Action::Tune:
        OpenTuning();
        return;
    case Action::Hints:
        p.hints = !p.hints;
        Render();
        return;
    case Action::Delete:
        if (selected >= 0) p.controls.erase(p.controls.begin() + selected);
        selected = assign = -1;
        Render();
        return;
    case Action::Cancel:
    case Action::Save:
        Finish(action == Action::Save);
        return;
    }
    p.controls.push_back(c);
    selected = static_cast<int>(p.controls.size()) - 1;
    assign = -1;
    heroChosen = false;
    Render();
}

// A key or a mouse button for the chosen control; `mods` the Ctrl and Shift held with a key,
// which a tap, a swipe or a skill takes as a combination (Ctrl+Q).
void Overlay::Impl::Bind(unsigned key, unsigned mods) {
    // Not the toggle, and only keys a key map file can name (it would not load again).
    if (selected < 0 || KeyMatches(edit->toggle, key) || KeyName(key).empty()) return;
    Control& ctl = edit->controls[static_cast<std::size_t>(selected)];
    // With a camera, its key and the free-cursor key are taken before any control
    // (Mapper::Button): another control given one of them would never act.
    const auto camera = std::ranges::find(edit->controls, ControlKind::Look, &Control::kind);
    if (camera != edit->controls.end() && &*camera != &ctl &&
        (KeyMatches(camera->key, key) || KeyMatches(edit->freeCursor, key))) return;
    if (Keyed(ctl)) {
        ctl.key = key;
        ctl.mods = MouseKey(key) || ModifierKey(key) ? 0 : mods & (kCtrl | kShift);
    } else if (ctl.kind == ControlKind::Joystick && MouseKey(key)) {
        // A mouse button walks the hero to the cursor (MOBA); the same button again stops that.
        // Not the left one: it is the cursor's. And only one joystick walks, as there is one hero.
        if (key != VK_LBUTTON && (ctl.walk || !edit->Walks())) ctl.walk = ctl.walk == key ? 0 : key;
    } else if (ctl.kind == ControlKind::Look) {
        // Left and right are the game's (fire, aim); the free-cursor key frees the cursor.
        if (key == VK_LBUTTON || key == VK_RBUTTON || KeyMatches(edit->freeCursor, key)) return;
        // Nor a key a control has: the camera's key would take it from that control.
        if (std::ranges::any_of(edit->controls, [key](const Control& c) { return UsesKey(c, key); })) return;
        ctl.key = key;
    } else if (ctl.kind == ControlKind::Joystick && !MouseKey(key)) {
        const int slot = assign < 0 ? 0 : assign;
        unsigned* const keys[] = {&ctl.up, &ctl.left, &ctl.down, &ctl.right};
        // One key moves one way (the key map takes the first direction that has it): a direction
        // that has the key already gets this one's old key, so W A S D can become E S D F key by key.
        for (unsigned* other : keys) {
            if (other != keys[slot] && KeyMatches(*other, key)) *other = *keys[slot];
        }
        *keys[slot] = key;
        assign = slot < 3 ? slot + 1 : -1;
    }
    Render();
}

void Overlay::Impl::Finish(bool save) {
    if (!edit) return;
    StopSliderDrag();
    tuning.reset();
    std::optional<Profile> result;
    if (save) {
        std::erase_if(edit->controls, [](const Control& c) {
            return (Keyed(c) && !c.key) || (c.kind == ControlKind::Joystick && !HasKeys(c) && !c.walk);
        });  // never given a key (a joystick with no keys whose walk button was turned off)
        result = std::move(*edit);
    }
    edit.reset();
    selected = assign = dragging = -1;
    draggingEnd = heroChosen = draggingHero = draggingRange = draggingSlant = false;
    if (GetCapture() == hwnd) ReleaseCapture();
    mode = Mode::Hidden;
    if (hwnd) ShowWindow(hwnd, SW_HIDE);
    done(std::move(result));
}

bool Overlay::Impl::OnMessage(UINT message, WPARAM wp, LPARAM lp, LRESULT& result) {
    switch (message) {
    case WM_MOUSEACTIVATE:  // the game stays the foreground window
        result = MA_NOACTIVATE;
        return true;
    case WM_SETCURSOR:  // none while the mouse looks around
        SetCursor(mode == Mode::Play && looking ? nullptr
                                                : LoadCursorW(nullptr, dragging >= 0 || draggingHero || draggingRange || draggingSlant ? IDC_SIZEALL : IDC_ARROW));
        result = TRUE;
        return true;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:  // the game's, in play (the hook gives the editor its own)
        if (mode != Mode::Play || !game.window) break;
        PostMessageW(game.window, message, wp, lp);
        result = 0;
        return true;
    default: break;
    }
    if (mode != Mode::Edit || !edit) return false;
    const POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    const D2D1_POINT_2F p{static_cast<float>(pt.x), static_cast<float>(pt.y)};
    if (tuning) return TuningMouse(message, p, result);
    switch (message) {
    case WM_LBUTTONDOWN: {
        for (const auto& b : toolbar) {
            if (b.enabled && p.x >= b.rect.left && p.x <= b.rect.right && p.y >= b.rect.top && p.y <= b.rect.bottom) {
                Do(b.action);
                return true;
            }
        }
        const Hit hit = target ? HitControl(p) : Hit{};
        if (hit.hero || hit.range || hit.slant) {  // the hero's figure, or the chosen skill's range: dragged
            if (hit.hero) {
                selected = assign = -1;
                heroChosen = true;
                dragOrigin = edit->hero;
            }
            draggingHero = hit.hero;
            draggingRange = hit.range;
            draggingSlant = hit.slant;
            dragFrom = pt;
            dragMoved = false;
            SetCapture(hwnd);
            Render();
            return true;
        }
        heroChosen = false;
        wasSelected = hit.index >= 0 && hit.index == selected && !hit.endHandle;
        if (hit.index != selected) assign = -1;
        selected = hit.index;
        if (hit.index >= 0) {
            dragging = hit.index;
            draggingEnd = hit.endHandle;
            dragFrom = pt;
            const Control& ctl = edit->controls[static_cast<std::size_t>(hit.index)];
            dragOrigin = ctl.at;
            dragEndOrigin = ctl.to;
            dragMoved = false;
            SetCapture(hwnd);
        }
        Render();
        return true;
    }
    case WM_MOUSEMOVE: {
        if (dragging < 0 && !draggingHero && !draggingRange && !draggingSlant) return true;
        if (!dragMoved && std::abs(pt.x - dragFrom.x) + std::abs(pt.y - dragFrom.y) < fonts.S(4)) return true;
        dragMoved = true;
        if (draggingHero) {
            edit->hero = {std::clamp(dragOrigin.x + (pt.x - dragFrom.x) / static_cast<double>(W()), 0.0, 1.0),
                          std::clamp(dragOrigin.y + (pt.y - dragFrom.y) / static_cast<double>(H()), 0.0, 1.0)};
            Render();
            return true;
        }
        if (draggingRange) {  // the range is the handle's distance from the hero on the ground
            if (selected >= 0) {
                const D2D1_POINT_2F hero = Pos(edit->hero);
                const double ground = std::hypot(p.x - hero.x, (p.y - hero.y) / edit->perspective);
                edit->controls[static_cast<std::size_t>(selected)].range =
                    std::clamp(ground / static_cast<double>(H()), kMinSkillRange, kMaxSkillRange);
            }
            Render();
            return true;
        }
        if (draggingSlant) {  // the slant is how far up the handle is, against the range across
            if (selected >= 0) {
                const double across = edit->controls[static_cast<std::size_t>(selected)].range * static_cast<double>(H());
                edit->perspective = std::clamp(std::abs(p.y - Pos(edit->hero).y) / across, kMinPerspective, kMaxPerspective);
            }
            Render();
            return true;
        }
        Control& ctl = edit->controls[static_cast<std::size_t>(dragging)];
        const double dx = (pt.x - dragFrom.x) / static_cast<double>(W());
        const double dy = (pt.y - dragFrom.y) / static_cast<double>(H());
        if (draggingEnd && ctl.kind == ControlKind::Swipe) {
            ctl.to.x = std::clamp(dragEndOrigin.x + dx, 0.0, 1.0);
            ctl.to.y = std::clamp(dragEndOrigin.y + dy, 0.0, 1.0);
        } else if (ctl.kind == ControlKind::Swipe) {
            const double minDx = std::max(-dragOrigin.x, -dragEndOrigin.x);
            const double maxDx = std::min(1.0 - dragOrigin.x, 1.0 - dragEndOrigin.x);
            const double minDy = std::max(-dragOrigin.y, -dragEndOrigin.y);
            const double maxDy = std::min(1.0 - dragOrigin.y, 1.0 - dragEndOrigin.y);
            const double cdx = std::clamp(dx, minDx, maxDx);
            const double cdy = std::clamp(dy, minDy, maxDy);
            ctl.at = {dragOrigin.x + cdx, dragOrigin.y + cdy};
            ctl.to = {dragEndOrigin.x + cdx, dragEndOrigin.y + cdy};
        } else {
            ctl.at.x = std::clamp(dragOrigin.x + dx, 0.0, 1.0);
            ctl.at.y = std::clamp(dragOrigin.y + dy, 0.0, 1.0);
        }
        Render();
        return true;
    }
    case WM_LBUTTONUP: {
        if (draggingHero || draggingRange || draggingSlant) {
            draggingHero = draggingRange = draggingSlant = false;
            ReleaseCapture();
            Render();
            return true;
        }
        if (dragging < 0) return true;
        const bool click = !dragMoved;
        const bool wasEnd = draggingEnd;
        dragging = -1;
        draggingEnd = false;
        ReleaseCapture();
        // A click on a chosen button or swipe start gives it the left mouse button.
        if (click && wasSelected && !wasEnd) {
            const ControlKind kind = edit->controls[static_cast<std::size_t>(selected)].kind;
            if (kind == ControlKind::Tap || kind == ControlKind::Swipe) {
                Bind(VK_LBUTTON);
                return true;
            }
        }
        Render();
        return true;
    }
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
    case WM_XBUTTONUP: {
        const unsigned button = message == WM_RBUTTONUP   ? VK_RBUTTON
                                : message == WM_MBUTTONUP ? VK_MBUTTON
                                : GET_XBUTTON_WPARAM(wp) == XBUTTON2 ? VK_XBUTTON2
                                                                     : VK_XBUTTON1;
        if (selected >= 0 && target && HitControl(p).index == selected) Bind(button);
        result = message == WM_XBUTTONUP ? TRUE : 0;
        return true;
    }
    default: return false;
    }
}

}  // namespace WN::Keymap
