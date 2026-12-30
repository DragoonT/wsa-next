// WSA-Next © 2026 Marek Wesołowski - wesmar
// The key map's overlay: its window over the game and the calls Session.cpp makes.
#include <Windows.h>
#include "keymap/OverlayDetail.h"

namespace WN::Keymap {

using namespace OverlayDetail;

namespace {

constexpr wchar_t kClass[] = L"WSA-Next.Keymapper";

int StepDurationMs(int current, bool up, bool allowZero) noexcept {
    if (up) {
        if (current <= 0) return kMinSwipeDurationMs;
        const int step = current < 200 ? 10 : current < 500 ? 20 : 50;
        return std::min(kMaxDurationMs, ((current / step) + 1) * step);
    }
    if (current <= kMinSwipeDurationMs) return allowZero ? 0 : kMinSwipeDurationMs;
    const int step = current > 500 ? 50 : current > 200 ? 20 : 10;
    const int next = ((current - 1) / step) * step;
    return next < kMinSwipeDurationMs ? (allowZero ? 0 : kMinSwipeDurationMs) : next;
}

bool SameControl(const Control& a, const Control& b) noexcept {
    return a.kind == b.kind && a.at.x == b.at.x && a.at.y == b.at.y && a.to.x == b.to.x && a.to.y == b.to.y &&
           a.key == b.key && a.mods == b.mods && a.up == b.up && a.left == b.left && a.down == b.down && a.right == b.right &&
           a.walk == b.walk && a.radius == b.radius && a.sprintRadius == b.sprintRadius && a.range == b.range && a.sensitivity == b.sensitivity &&
           a.durationMs == b.durationMs;
}

bool SameProfile(const Profile& a, const Profile& b) noexcept {
    return a.package == b.package && a.toggle == b.toggle && a.freeCursor == b.freeCursor && a.hints == b.hints &&
           a.hero.x == b.hero.x && a.hero.y == b.hero.y && a.walkSpeed == b.walkSpeed && a.perspective == b.perspective &&
           std::ranges::equal(a.controls, b.controls, SameControl);
}

LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wp, LPARAM lp);

}  // namespace

Overlay::Impl::Impl(std::function<void(std::optional<Profile>)> onDone) : done(std::move(onDone)) {
    static const bool registered = [] {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = OverlayProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kClass;  // no class cursor: WM_SETCURSOR decides (none while the mouse looks around)
        return RegisterClassExW(&wc) != 0;
    }();
    (void)registered;
    D2D1_FACTORY_OPTIONS options{};
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &options, reinterpret_cast<void**>(d2d.GetAddressOf()));
    Window();
}

// The overlay's window, made again if it was destroyed: the host runs for days, and without it the
// editor and the hints would only exist in the logic, with nothing on the screen.
bool Overlay::Impl::Window() {
    if (hwnd) return true;
    hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, kClass,
                           L"WSA-Next keymapper", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    transparent = true;
    return hwnd != nullptr;
}

Overlay::Impl::~Impl() {
    if (hwnd) DestroyWindow(hwnd);
    if (dc) {
        if (oldBitmap) SelectObject(dc, oldBitmap);
        DeleteDC(dc);
    }
    if (dib) DeleteObject(dib);
}

namespace {

LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    }
    if (message == WM_CLOSE) return 0;  // only its owner ends it, not a close sent to every window of the process
    auto* self = reinterpret_cast<Overlay::Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCDESTROY) {
        if (self && self->hwnd == window) self->hwnd = nullptr;  // Render makes it again
        return DefWindowProcW(window, message, wp, lp);
    }
    if (self) {
        LRESULT result = 0;
        if (self->OnMessage(message, wp, lp, result)) return result;
    }
    return DefWindowProcW(window, message, wp, lp);
}

}  // namespace

Overlay::Overlay(std::function<void(std::optional<Profile>)> done) : m(std::make_unique<Impl>(std::move(done))) {}

Overlay::~Overlay() = default;

void Overlay::Play(const GameWindow& game, const Profile& profile, bool enabled, bool looking, POINT hold, int aiming, bool cameraOff) {
    if (!profile.hints || !profile.Moba()) aiming = -1;  // nothing would show it
    if (!profile.hints) cameraOff = false;
    if (m->mode == Mode::Play && m->game == game && m->enabled == enabled && m->looking == looking && m->aiming == aiming &&
        m->cameraOff == cameraOff &&
        (!looking || (m->hold.x == hold.x && m->hold.y == hold.y)) && SameProfile(m->play, profile))
        return;  // nothing that shows changed
    const bool cursorChanged = m->looking != looking;
    m->mode = Mode::Play;
    m->game = game;
    m->play = profile;
    m->enabled = enabled;
    m->looking = looking;
    m->hold = hold;
    m->aiming = aiming;
    m->cameraOff = cameraOff;
    m->Render();
    // The cursor rests on the overlay and the hook keeps it still: no WM_SETCURSOR would come.
    if (cursorChanged && enabled) SetCursor(looking ? nullptr : LoadCursorW(nullptr, IDC_ARROW));
}

void Overlay::Hide() {
    m->StopSliderDrag();
    m->mode = Mode::Hidden;
    m->looking = false;
    if (m->hwnd && IsWindowVisible(m->hwnd)) ShowWindow(m->hwnd, SW_HIDE);
}

void Overlay::Edit(const GameWindow& game, Profile profile) {
    m->StopSliderDrag();
    m->tuning.reset();
    profile.package = game.package;
    m->edit = std::move(profile);
    m->selected = m->assign = m->dragging = -1;
    m->draggingEnd = m->heroChosen = m->draggingHero = m->draggingRange = m->draggingSlant = false;
    m->game = game;
    m->mode = Mode::Edit;
    m->looking = false;
    m->Render();
}

void Overlay::Follow(const GameWindow& game) {
    if (!m->edit || game.package != m->edit->package) return;
    if (m->mode == Mode::Edit && m->game == game) return;
    m->game = game;
    m->mode = Mode::Edit;
    m->Render();
}

void Overlay::RefreshLabels() {
    if (m->mode != Mode::Edit) return;
    m->StopSliderDrag();
    m->Render();
}

bool Overlay::Editing() const noexcept { return m->edit.has_value(); }

std::wstring Overlay::EditedPackage() const { return m->edit ? m->edit->package : std::wstring(); }

void Overlay::Finish(bool save) { m->Finish(save); }

bool Overlay::EditorKey(unsigned key, bool down, unsigned mods) {
    if (!m->edit || m->mode != Mode::Edit) return false;
    if (!down) return true;
    if (m->tuning) return m->TuningKey(key, mods);
    switch (key) {
    case VK_ESCAPE: m->Finish(false); break;
    case VK_RETURN: m->Finish(true); break;
    case VK_DELETE:
        if (m->selected >= 0) m->Do(Action::Delete);
        break;
    default: m->Bind(key, mods); break;
    }
    return true;
}

void Overlay::EditorPad(unsigned key) {
    if (m->mode != Mode::Edit || !m->edit || m->tuning || m->selected < 0 || !PadKey(key)) return;
    if (Keyed(m->edit->controls[static_cast<std::size_t>(m->selected)])) m->Bind(key);
}

bool Overlay::EditorWheel(POINT screen, int delta) {
    if (!m->edit || m->mode != Mode::Edit || !PtInRect(&m->game.content, screen)) return false;
    if (m->tuning) {
        auto& panel = *m->tuning;
        const D2D1_POINT_2F p{static_cast<float>(screen.x - m->game.content.left), static_cast<float>(screen.y - m->game.content.top)};
        if (delta && !panel.dragging) {
            for (std::size_t i = 0; i < panel.rows.size(); ++i) {
                if (!Contains(panel.rows[i].rect, p)) continue;
                panel.active = i;
                panel.rows[i].Nudge(delta > 0);
                m->Render();
                break;
            }
        }
        return true;
    }
    const double step = delta > 0 ? 1.08 : 1 / 1.08;
    if (m->heroChosen) {  // the hero's walking speed: how long a click walks
        m->edit->walkSpeed = std::clamp(m->edit->walkSpeed * step, kMinWalkSpeed, kMaxWalkSpeed);
        m->Render();
    } else if (m->selected >= 0) {
        Control& ctl = m->edit->controls[static_cast<std::size_t>(m->selected)];
        if (ctl.kind == ControlKind::Tap) ctl.durationMs = StepDurationMs(ctl.durationMs, delta > 0, true);
        if (ctl.kind == ControlKind::Swipe)
            ctl.durationMs = StepDurationMs(ctl.durationMs > 0 ? ctl.durationMs : kDefaultSwipeMs, delta > 0, false);
        if (ctl.kind == ControlKind::Joystick || ctl.kind == ControlKind::Skill || AnalogStick(ctl.kind))
            ctl.radius = std::clamp(ctl.radius * step, kMinEditorRadius, kMaxDragRadius);
        if (ctl.kind == ControlKind::Look) ctl.sensitivity = std::clamp(ctl.sensitivity * step, kMinEditorSensitivity, kMaxEditorSensitivity);
        m->Render();
    }
    return true;
}

}  // namespace WN::Keymap
