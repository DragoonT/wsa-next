// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <windowsx.h>
#include "keymap/Overlay.h"
#include "keymap/Pad.h"
#include "gui/Theme.h"
#include "resources/resource.h"
#include "support/Text.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>
#include <string>
#include <variant>
#include <vector>

namespace WN::Keymap {
namespace {

using Microsoft::WRL::ComPtr;
using Ui::Canvas;
using Ui::Font;

constexpr wchar_t kClass[] = L"WSA-Next.Keymapper";
constexpr wchar_t kEditorKeys[] = L"Ctrl+Shift+K";  // keymap/Session.cpp opens the editor with it

// Over a game, whatever the theme: dark discs, white text, the Android green for what is chosen.
constexpr D2D1_COLOR_F kGreen = Ui::Rgb(0x3DDC84);
constexpr D2D1_COLOR_F kButton = Ui::Rgb(0x2C2C2C, 0.92f);
constexpr D2D1_COLOR_F kButtonOff = Ui::Rgb(0x2C2C2C, 0.55f);
constexpr D2D1_COLOR_F kSave = Ui::Rgb(0x1F8F55);

enum class Mode { Hidden, Play, Edit };
enum class Action { AddTap, AddSwipe, AddJoystick, AddLook, AddMoba, AddSkill, AddPad, Tune, Hints, Delete, Cancel, Save };

constexpr double kMinEditorRadius = 0.03;
constexpr double kMinEditorSensitivity = 0.1, kMaxEditorSensitivity = 20.0;

bool Contains(D2D1_RECT_F r, D2D1_POINT_2F p) noexcept {
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

enum class Unit { Ms, Percent, Multiplier, SprintPercent };

// Every slider edits an existing profile field. A wider range can use a logarithmic track:
// for example 0.1 to 20 for camera look, with room to make fine changes near 1.0.
struct Slider {
    UINT label;
    std::variant<double*, int*> field;
    double min, max, step, initial;
    Unit unit;
    bool logarithmic = false;
    D2D1_RECT_F rect{};
    float trackTop = 0;

    double Value() const noexcept { return std::visit([](auto* value) { return static_cast<double>(*value); }, field); }
    void Set(double value) const noexcept {
        value = std::clamp(value, min, max);
        if (auto* real = std::get_if<double*>(&field)) **real = value;
        else *std::get<int*>(field) = static_cast<int>(value);
    }
    double Fraction() const noexcept {
        const double value = std::clamp(Value(), min, max);
        const double origin = min > 0 ? min : min + step;
        return logarithmic ? std::log1p((value - min) / origin) / std::log1p((max - min) / origin) : (value - min) / (max - min);
    }
    void Seek(double fraction) const noexcept {
        if (fraction <= 0) { Set(min); return; }
        if (fraction >= 1) { Set(max); return; }
        const double origin = min > 0 ? min : min + step;
        const double value = logarithmic ? min + origin * std::expm1(fraction * std::log1p((max - min) / origin))
                                         : std::lerp(min, max, fraction);
        Set(std::round(value / step) * step);
    }
    void Nudge(bool up) const noexcept {
        const double value = Value() / step;
        Set((up ? std::floor(value + 1e-8) + 1 : std::ceil(value - 1e-8) - 1) * step);
    }
    std::wstring Display() const {
        switch (unit) {
        case Unit::Ms: return Value() == 0 ? Text::Get(IDS_KM_HOLD) : std::format(L"{} ms", static_cast<int>(Value()));
        case Unit::SprintPercent:
            if (Value() == 0) return Text::Get(IDS_KM_TUNE_OFF);
            [[fallthrough]];
        case Unit::Percent: return std::format(L"{:.1f}%", Value() * 100);
        case Unit::Multiplier: return std::format(L"{:.2f}×", Value() / initial);
        }
        return {};
    }
};

struct TuningPanel {
    std::vector<Slider> rows;
    UINT titleName = IDS_KM_HERO;
    std::size_t active = 0;
    bool dragging = false;
    float dragOffset = 0;
    D2D1_RECT_F box{}, reset{}, close{};
};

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

struct ToolButton {
    D2D1_RECT_F rect{};
    Action action{};
    std::wstring text;
    bool enabled = true, checked = false, check = false, accent = false;
};

bool MouseKey(unsigned key) noexcept {
    return key == VK_LBUTTON || key == VK_RBUTTON || key == VK_MBUTTON || key == VK_XBUTTON1 || key == VK_XBUTTON2;
}

// The key's name in the keyboard layout's language ("Space", "Leertaste"), as Windows shows it.
std::wstring KeyLabel(unsigned key) {
    if (PadKey(key)) return KeyName(key);
    if (key == VK_XBUTTON1) return L"X1";
    if (key == VK_XBUTTON2) return L"X2";
    const UINT scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    if (scan) {
        LONG code = static_cast<LONG>((scan & 0xFF) << 16);
        if ((scan & 0xFF00) == 0xE000 || (scan & 0xFF00) == 0xE100) code |= 1 << 24;  // extended: arrows, right Ctrl...
        wchar_t name[64];
        if (const int n = GetKeyNameTextW(code, name, static_cast<int>(std::size(name))); n > 0) return std::wstring(name, static_cast<std::size_t>(n));
    }
    return KeyName(key);
}

// A tap's, a swipe's or a skill's key with its modifiers, as the keyboard names them ("Strg+Q").
std::wstring Label(const Control& ctl) {
    if (!ctl.key) return L"?";
    std::wstring label;
    if (ctl.mods & kCtrl) label += KeyLabel(VK_CONTROL) + L"+";
    if (ctl.mods & kShift) label += KeyLabel(VK_SHIFT) + L"+";
    return label + KeyLabel(ctl.key);
}

// Drawn as a small mouse: a button with no modifiers.
bool MouseIcon(const Control& ctl) noexcept {
    return !ctl.mods && (ctl.key == VK_LBUTTON || ctl.key == VK_RBUTTON || ctl.key == VK_MBUTTON);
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

struct Overlay::Impl {
    std::function<void(std::optional<Profile>)> done;
    HWND hwnd = nullptr;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<ID2D1DCRenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> brush;
    HDC dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldBitmap = nullptr;
    SIZE dibSize{};
    Ui::Fonts fonts;
    UINT fontDpi = 0;
    bool transparent = true;  // WS_EX_TRANSPARENT now

    Mode mode = Mode::Hidden;
    GameWindow game;
    // In play.
    Profile play;
    bool enabled = true, looking = false;
    POINT hold{};
    // The editor.
    std::optional<Profile> edit;
    int selected = -1;
    int assign = -1;  // the joystick key asked for: 0 up, 1 left, 2 down, 3 right; -1 none
    int dragging = -1;
    bool draggingEnd = false;  // true while dragging a Swipe control's arrow endpoint
    bool heroChosen = false;   // the hero's figure is chosen (selected is -1 then)
    bool draggingHero = false, draggingRange = false;  // the hero's figure; the chosen skill's range handle
    bool draggingSlant = false;                        // the handle of the camera's slant (Profile::perspective)
    int aiming = -1;                                   // in play: the skill whose key is held, its range shown
    POINT dragFrom{};
    Point dragOrigin, dragEndOrigin;
    bool dragMoved = false, wasSelected = false;
    std::vector<ToolButton> toolbar;
    // Slider fields point into the editor's draft. The modal panel blocks adding, deleting and
    // rebinding controls until closed, so those addresses stay valid.
    std::optional<TuningPanel> tuning;

    explicit Impl(std::function<void(std::optional<Profile>)> onDone) : done(std::move(onDone)) {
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
        hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, kClass,
                               L"WSA-Next keymapper", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    }

    ~Impl() {
        if (hwnd) DestroyWindow(hwnd);
        if (dc) {
            if (oldBitmap) SelectObject(dc, oldBitmap);
            DeleteDC(dc);
        }
        if (dib) DeleteObject(dib);
    }

    float W() const noexcept { return static_cast<float>(game.content.right - game.content.left); }
    float H() const noexcept { return static_cast<float>(game.content.bottom - game.content.top); }
    D2D1_POINT_2F Pos(const Point& p) const noexcept { return {static_cast<float>(p.x) * W(), static_cast<float>(p.y) * H()}; }
    float TapRadius() const noexcept { return fonts.F(21); }
    float JoyRadius(const Control& c) const noexcept { return static_cast<float>(c.radius) * H(); }
    const Profile& Shown() const noexcept { return mode == Mode::Edit && edit ? *edit : play; }

    ID2D1SolidColorBrush* Brush(D2D1_COLOR_F c) {
        if (!brush) target->CreateSolidColorBrush(c, brush.GetAddressOf());
        else brush->SetColor(c);
        return brush.Get();
    }

    void Ring(D2D1_POINT_2F at, float radius, D2D1_COLOR_F c, float width) {
        target->DrawEllipse(D2D1::Ellipse(at, radius, radius), Brush(c), width);
    }

    void Oval(D2D1_POINT_2F at, D2D1_SIZE_F radii, D2D1_COLOR_F c, float width) {
        target->DrawEllipse(D2D1::Ellipse(at, radii.width, radii.height), Brush(c), width);
    }

    // A tap's shape: a disc, or a pill when its key's name is long ("Space").
    D2D1_RECT_F TapRect(Canvas& c, const Control& ctl) {
        const D2D1_POINT_2F at = Pos(ctl.at);
        const float r = TapRadius();
        float half = r;
        if (ctl.key && (!MouseKey(ctl.key) || ctl.mods)) half = std::max(r, c.Width(Label(ctl), Font::Strong) / 2 + fonts.F(10));
        return {at.x - half, at.y - r, at.x + half, at.y + r};
    }

    // A small mouse with the button that is pressed filled in.
    void DrawMouse(Canvas& c, D2D1_POINT_2F at, unsigned button, float alpha) {
        const float w = fonts.F(12), h = fonts.F(17), split = fonts.F(7);
        const D2D1_RECT_F body{at.x - w / 2, at.y - h / 2, at.x + w / 2, at.y + h / 2};
        const D2D1_COLOR_F white = Ui::White(alpha);
        if (button == VK_LBUTTON) c.Fill({body.left + fonts.F(1), body.top + fonts.F(1), at.x, body.top + split}, kGreen, fonts.F(2));
        if (button == VK_RBUTTON) c.Fill({at.x, body.top + fonts.F(1), body.right - fonts.F(1), body.top + split}, kGreen, fonts.F(2));
        if (button == VK_MBUTTON) c.Fill({at.x - fonts.F(1.5f), body.top + fonts.F(2), at.x + fonts.F(1.5f), body.top + split - fonts.F(1)}, kGreen);
        target->DrawRoundedRectangle(D2D1::RoundedRect(body, w / 2, w / 2), Brush(white), fonts.F(1.4f));
        c.Line({at.x, body.top}, {at.x, body.top + split}, white, fonts.F(1.2f));
        c.Line({body.left, body.top + split}, {body.right, body.top + split}, white, fonts.F(1.2f));
    }

    void KeyDisc(Canvas& c, D2D1_POINT_2F at, float radius, unsigned key, float alpha, bool asked) {
        c.Circle(at, radius, asked ? kGreen : Ui::Black(0.55f * alpha));
        Ring(at, radius, Ui::White(0.85f * alpha), fonts.F(1.2f));
        const std::wstring label = key ? KeyLabel(key) : L"?";
        const float half = std::max(radius, c.Width(label, Font::Label) / 2 + fonts.F(4));
        c.Text(label, {at.x - half, at.y - radius, at.x + half, at.y + radius}, Font::Label, Ui::White(alpha), Ui::Align::Center);
    }

    // A tap's, a swipe's or a skill's key on its button.
    void DrawKey(Canvas& c, const Control& ctl, const D2D1_RECT_F& rect, float alpha) {
        if (MouseIcon(ctl)) DrawMouse(c, Pos(ctl.at), ctl.key, alpha);
        else c.Text(Label(ctl), rect, Font::Strong, Ui::White(alpha), Ui::Align::Center);
    }

    void DrawDurationTag(Canvas& c, D2D1_POINT_2F at, float r, int ms, float alpha) {
        const std::wstring tag = std::format(L"{} ms", ms);
        const float half = c.Width(tag, Font::Caption) / 2 + fonts.F(6);
        const D2D1_RECT_F pill{at.x - half, at.y + r + fonts.F(4), at.x + half, at.y + r + fonts.F(20)};
        c.Fill(pill, Ui::Black(0.6f * alpha), fonts.F(8));
        c.Text(tag, pill, Font::Caption, Ui::White(alpha), Ui::Align::Center);
    }

    void DrawControl(Canvas& c, const Control& ctl, float alpha, bool chosen) {
        const D2D1_POINT_2F at = Pos(ctl.at);
        const float r = TapRadius();
        const float stroke = fonts.F(chosen ? 3.0f : 1.5f);
        const D2D1_COLOR_F edge = chosen ? kGreen : Ui::White(0.85f * alpha);
        switch (ctl.kind) {
        case ControlKind::Tap: {
            const D2D1_RECT_F rect = TapRect(c, ctl);
            c.Fill(rect, Ui::Black(0.5f * alpha), r);
            target->DrawRoundedRectangle(D2D1::RoundedRect(rect, r, r), Brush(edge), stroke);
            DrawKey(c, ctl, rect, alpha);
            if (ctl.durationMs > 0) DrawDurationTag(c, at, r, ctl.durationMs, alpha);
            break;
        }
        case ControlKind::Swipe: {
            const D2D1_POINT_2F to = Pos(ctl.to);
            const float dx = to.x - at.x, dy = to.y - at.y;
            const float len = std::hypot(dx, dy);
            const float endR = fonts.F(chosen ? 8.0f : 6.0f);
            if (len > fonts.F(6)) {
                const float ux = dx / len, uy = dy / len;
                const D2D1_POINT_2F tip{to.x - ux * endR, to.y - uy * endR};
                c.Line(at, tip, edge, fonts.F(chosen ? 2.6f : 1.8f));
                const float head = fonts.F(10);
                const float px = -uy, py = ux;
                c.Line(tip, {tip.x - ux * head + px * (head * 0.55f), tip.y - uy * head + py * (head * 0.55f)}, edge, fonts.F(chosen ? 2.4f : 1.7f));
                c.Line(tip, {tip.x - ux * head - px * (head * 0.55f), tip.y - uy * head - py * (head * 0.55f)}, edge, fonts.F(chosen ? 2.4f : 1.7f));
            }
            c.Circle(to, endR, chosen ? kGreen : Ui::Black(0.55f * alpha));
            Ring(to, endR, edge, fonts.F(1.4f));
            const D2D1_RECT_F rect = TapRect(c, ctl);
            c.Fill(rect, Ui::Black(0.55f * alpha), r);
            target->DrawRoundedRectangle(D2D1::RoundedRect(rect, r, r), Brush(edge), stroke);
            DrawKey(c, ctl, rect, alpha);
            if (mode == Mode::Edit) DrawDurationTag(c, at, r, ctl.durationMs > 0 ? ctl.durationMs : kDefaultSwipeMs, alpha);
            break;
        }
        case ControlKind::Joystick: {
            const float radius = JoyRadius(ctl);
            if (mode == Mode::Edit && chosen && HasKeys(ctl) && ctl.sprintRadius > ctl.radius)
                Ring(at, static_cast<float>(ctl.sprintRadius) * H(), Ui::Rgb(0x3DDC84, 0.5f), fonts.F(1.4f));
            c.Circle(at, radius, Ui::Black(0.28f * alpha));
            Ring(at, radius, edge, stroke);
            // The walk button in the middle (MOBA): it walks the hero to the cursor.
            if (ctl.walk == VK_LBUTTON || ctl.walk == VK_RBUTTON || ctl.walk == VK_MBUTTON) DrawMouse(c, at, ctl.walk, alpha);
            else if (ctl.walk) KeyDisc(c, at, fonts.F(13), ctl.walk, alpha, false);
            else c.Circle(at, fonts.F(6), Ui::White(0.7f * alpha));
            // Its keys; a MOBA joystick may have none (the mouse walks): they show up in the editor
            // while it is chosen, where pressing keys adds them.
            if (!HasKeys(ctl) && !(mode == Mode::Edit && chosen)) break;
            const float disc = fonts.F(13);
            const unsigned keys[] = {ctl.up, ctl.left, ctl.down, ctl.right};
            const D2D1_POINT_2F spots[] = {{at.x, at.y - radius}, {at.x - radius, at.y}, {at.x, at.y + radius}, {at.x + radius, at.y}};
            for (int i = 0; i < 4; ++i) KeyDisc(c, spots[i], disc, keys[i], alpha, chosen && assign == i);
            break;
        }
        case ControlKind::PadLeft:
        case ControlKind::PadRight: {
            const float radius = JoyRadius(ctl);
            c.Circle(at, radius, Ui::Black(0.28f * alpha));
            Ring(at, radius, edge, stroke);
            c.Text(Text::Get(ctl.kind == ControlKind::PadLeft ? IDS_KM_PAD_LEFT : IDS_KM_PAD_RIGHT),
                   {at.x - radius, at.y - radius, at.x + radius, at.y + radius}, Font::Caption, Ui::White(alpha), Ui::Align::Center);
            break;
        }
        case ControlKind::Look: {
            c.Circle(at, r, Ui::Black(0.45f * alpha));
            Ring(at, r, edge, stroke);
            const float in = r * 0.45f, out = r * 0.85f;
            const D2D1_COLOR_F white = Ui::White(alpha);
            c.Line({at.x, at.y - out}, {at.x, at.y - in}, white, fonts.F(1.5f));
            c.Line({at.x, at.y + in}, {at.x, at.y + out}, white, fonts.F(1.5f));
            c.Line({at.x - out, at.y}, {at.x - in, at.y}, white, fonts.F(1.5f));
            c.Line({at.x + in, at.y}, {at.x + out, at.y}, white, fonts.F(1.5f));
            c.Circle(at, fonts.F(2.5f), white);
            KeyDisc(c, {at.x + r * 0.95f, at.y - r * 0.95f}, fonts.F(11), ctl.key, alpha, chosen);  // the camera's key
            if (mode == Mode::Play && looking) {  // how to get the cursor back
                const std::wstring hint = Text::Format(IDS_KM_FREE_CURSOR, KeyLabel(Shown().freeCursor));
                const float half = c.Width(hint, Font::Caption) / 2 + fonts.F(8);
                const D2D1_RECT_F pill{at.x - half, at.y + r + fonts.F(6), at.x + half, at.y + r + fonts.F(26)};
                c.Fill(pill, Ui::Black(0.5f * alpha), fonts.F(10));
                c.Text(hint, pill, Font::Caption, Ui::White(alpha), Ui::Align::Center);
            }
            break;
        }
        case ControlKind::Skill: {
            // Its key on the button, the ring its finger drags within, and an arrow: aimed with the mouse.
            const float reach = static_cast<float>(ctl.radius) * H();
            Ring(at, reach, Ui::White((mode == Mode::Edit ? 0.5f : 0.25f) * alpha), fonts.F(1.2f));
            const D2D1_RECT_F rect = TapRect(c, ctl);
            c.Fill(rect, Ui::Black(0.5f * alpha), r);
            target->DrawRoundedRectangle(D2D1::RoundedRect(rect, r, r), Brush(edge), stroke);
            DrawKey(c, ctl, rect, alpha);
            const float k = std::sqrt(0.5f), from = r + fonts.F(3), to = std::max(reach, r + fonts.F(16)), head = fonts.F(7);
            const D2D1_POINT_2F tip{at.x + to * k, at.y - to * k};
            c.Line({at.x + from * k, at.y - from * k}, tip, edge, fonts.F(1.6f));
            c.Line(tip, {tip.x - head * k + head * 0.55f * k, tip.y + head * k + head * 0.55f * k}, edge, fonts.F(1.6f));
            c.Line(tip, {tip.x - head * k - head * 0.55f * k, tip.y + head * k - head * 0.55f * k}, edge, fonts.F(1.6f));
            break;
        }
        }
    }

    // The hero's figure (the editor of a MOBA key map): walking and skills aim from it.
    void DrawHero(Canvas& c) {
        const D2D1_POINT_2F at = Pos(edit->hero);
        const D2D1_COLOR_F edge = heroChosen ? kGreen : Ui::White(0.9f);
        const float r = HeroRadius();
        c.Circle(at, r, Ui::Black(0.45f));
        Ring(at, r, edge, fonts.F(heroChosen ? 3.0f : 1.5f));
        c.Circle({at.x, at.y - fonts.F(7)}, fonts.F(5.5f), edge);
        c.Fill({at.x - fonts.F(9), at.y + fonts.F(1), at.x + fonts.F(9), at.y + fonts.F(13)}, edge, fonts.F(7));
        const std::wstring label = Text::Get(IDS_KM_HERO);
        const float half = c.Width(label, Font::Caption) / 2 + fonts.F(6);
        const D2D1_RECT_F pill{at.x - half, at.y + r + fonts.F(4), at.x + half, at.y + r + fonts.F(20)};
        c.Fill(pill, Ui::Black(0.6f), fonts.F(8));
        c.Text(label, pill, Font::Caption, Ui::White(1), Ui::Align::Center);
    }

    float HeroRadius() const noexcept { return fonts.F(24); }

    // A skill's range around the hero: an oval, as the camera's slant squashes the ground (#166).
    D2D1_SIZE_F RangeRadii(const Profile& p, const Control& skill) const noexcept {
        const float across = static_cast<float>(skill.range) * H();
        return {across, across * static_cast<float>(p.perspective)};
    }

    // The chosen skill's range has two handles: the green one at its side sets how far the skill
    // reaches, the white one at its top (its bottom near the top edge) the slant of every skill.
    D2D1_POINT_2F RangeHandle(const Control& skill) const noexcept {
        const D2D1_POINT_2F hero = Pos(edit->hero);
        const float across = RangeRadii(*edit, skill).width;
        return {hero.x + across <= W() - fonts.F(8) ? hero.x + across : hero.x - across, hero.y};
    }

    D2D1_POINT_2F SlantHandle(const Control& skill) const noexcept {
        const D2D1_POINT_2F hero = Pos(edit->hero);
        const float depth = RangeRadii(*edit, skill).height;
        return {hero.x, hero.y - depth >= fonts.F(8) ? hero.y - depth : hero.y + depth};
    }

    void DrawRange(Canvas& c, const Control& skill) {
        D2D1_COLOR_F green = kGreen;
        green.a = 0.8f;
        Oval(Pos(edit->hero), RangeRadii(*edit, skill), green, fonts.F(1.6f));
        const D2D1_POINT_2F handle = RangeHandle(skill), slant = SlantHandle(skill);
        c.Circle(handle, fonts.F(7), kGreen);
        Ring(handle, fonts.F(7), Ui::White(1), fonts.F(1.2f));
        c.Circle(slant, fonts.F(7), Ui::White(1));
        Ring(slant, fonts.F(7), kGreen, fonts.F(1.6f));
    }

    void LayoutToolbar(Canvas& c) {
        toolbar.clear();
        const Profile& p = *edit;
        const auto has = [&](ControlKind kind) { return std::ranges::any_of(p.controls, [kind](const Control& x) { return x.kind == kind; }); };
        toolbar.push_back({{}, Action::AddTap, L"+  " + Text::Get(IDS_KM_TAP)});
        toolbar.push_back({{}, Action::AddSwipe, L"+  " + Text::Get(IDS_KM_SWIPE)});
        toolbar.push_back({{}, Action::AddJoystick, L"+  " + Text::Get(IDS_KM_JOYSTICK), !has(ControlKind::Joystick)});
        toolbar.push_back({{}, Action::AddLook, L"+  " + Text::Get(IDS_KM_LOOK), !has(ControlKind::Look)});
        const bool walks = std::ranges::any_of(p.controls, [](const Control& x) { return x.kind == ControlKind::Joystick && x.walk != 0; });
        toolbar.push_back({{}, Action::AddMoba, L"+  " + Text::Get(IDS_KM_MOBA), !walks});
        toolbar.push_back({{}, Action::AddSkill, L"+  " + Text::Get(IDS_KM_SKILL)});
        toolbar.push_back({{}, Action::AddPad, L"+  " + Text::Get(IDS_KM_PAD), !has(ControlKind::PadLeft) || !has(ControlKind::PadRight)});
        toolbar.push_back({{}, Action::Tune, Text::Get(IDS_KM_TUNE), heroChosen || selected >= 0, tuning.has_value()});
        toolbar.push_back({{}, Action::Hints, Text::Get(IDS_KM_HINTS), true, p.hints, true});
        toolbar.push_back({{}, Action::Delete, Text::Get(IDS_KM_DELETE), selected >= 0});
        toolbar.push_back({{}, Action::Cancel, Text::Get(IDS_CANCEL)});
        toolbar.push_back({{}, Action::Save, Text::Get(IDS_KM_SAVE), true, false, false, true});
        const float pad = fonts.F(14), gap = fonts.F(6), height = fonts.F(34), box = fonts.F(14), margin = fonts.F(8);
        for (auto& b : toolbar) {
            b.rect.right = std::min(std::max(1.0f, W() - 2 * margin), c.Width(b.text, Font::Body) + 2 * pad + (b.check ? box + fonts.F(8) : 0));
        }
        const auto layRow = [&](std::size_t first, std::size_t last, float y) {
            float width = gap * static_cast<float>(last - first - 1);
            for (std::size_t i = first; i < last; ++i) width += toolbar[i].rect.right;
            float x = std::max(margin, (W() - width) / 2);
            for (std::size_t i = first; i < last; ++i) {
                const float w = toolbar[i].rect.right;
                toolbar[i].rect = {x, y, x + w, y + height};
                x += w + gap;
            }
        };
        // Wrap in small or portrait game windows instead of putting actions outside the overlay.
        float y = fonts.F(14), used = 0;
        std::size_t first = 0;
        for (std::size_t i = 0; i < toolbar.size(); ++i) {
            const float width = toolbar[i].rect.right;
            if (i > first && used + gap + width > W() - 2 * margin) {
                layRow(first, i, y);
                first = i;
                y += height + gap;
                used = 0;
            }
            used += (i > first ? gap : 0) + width;
        }
        layRow(first, toolbar.size(), y);
    }

    void DrawToolbar(Canvas& c) {
        const float box = fonts.F(14);
        for (const auto& b : toolbar) {
            c.Fill(b.rect, b.accent ? kSave : b.enabled ? kButton : kButtonOff, fonts.F(6));
            c.Stroke(b.rect, b.checked && !b.check ? kGreen : Ui::White(0.12f), fonts.F(6));
            D2D1_RECT_F text = b.rect;
            if (b.check) {
                const float left = b.rect.left + fonts.F(14), mid = (b.rect.top + b.rect.bottom) / 2;
                const D2D1_RECT_F square{left, mid - box / 2, left + box, mid + box / 2};
                if (b.checked) {
                    c.Fill(square, kSave, fonts.F(3));
                    c.Line({square.left + box * 0.22f, mid + box * 0.02f}, {square.left + box * 0.42f, mid + box * 0.22f}, Ui::White(1), fonts.F(1.6f));
                    c.Line({square.left + box * 0.42f, mid + box * 0.22f}, {square.left + box * 0.78f, mid - box * 0.2f}, Ui::White(1), fonts.F(1.6f));
                } else {
                    c.Stroke(square, Ui::White(0.7f), fonts.F(3), fonts.F(1.2f));
                }
                text.left = square.right;
            }
            c.Text(b.text, text, Font::Body, Ui::White(b.enabled ? 1.0f : 0.4f), Ui::Align::Center);
        }
    }

    std::wstring HelpText() const {
        if (heroChosen) return Text::Format(IDS_KM_HERO_HELP, std::format(L"{:.2f}", edit->walkSpeed));
        if (selected < 0) return Text::Get(IDS_KM_HELP);
        const Control& ctl = edit->controls[static_cast<std::size_t>(selected)];
        switch (ctl.kind) {
        case ControlKind::Tap:
            return Text::Format(IDS_KM_TAP_HELP, ctl.durationMs > 0 ? std::format(L"{} ms", ctl.durationMs) : Text::Get(IDS_KM_HOLD));
        case ControlKind::Swipe:
            return Text::Format(IDS_KM_SWIPE_HELP, ctl.durationMs > 0 ? ctl.durationMs : kDefaultSwipeMs);
        case ControlKind::Joystick:
            if (assign >= 0) return Text::Get(IDS_KM_PRESS_UP + static_cast<UINT>(assign));
            return Text::Get(ctl.walk ? IDS_KM_WALK_HELP : IDS_KM_JOYSTICK_HELP);
        case ControlKind::Look: return Text::Format(IDS_KM_LOOK_HELP, KeyLabel(ctl.key), std::format(L"{:.1f}", ctl.sensitivity));
        case ControlKind::Skill: return Text::Format(IDS_KM_SKILL_HELP, std::format(L"{:.2f}", ctl.radius));
        case ControlKind::PadLeft:
        case ControlKind::PadRight: return Text::Get(IDS_KM_PAD_HELP);
        }
        return {};
    }

    // More lines of help for the chosen control, under the first.
    std::vector<std::wstring> MoreHelp() const {
        if (heroChosen) return {};
        if (selected < 0) return {Text::Get(IDS_KM_TUNE_HELP)};
        const Control& ctl = edit->controls[static_cast<std::size_t>(selected)];
        std::vector<std::wstring> more;
        if (ctl.kind == ControlKind::Skill) more.push_back(Text::Format(IDS_KM_SLANT_HELP, std::format(L"{:.2f}", edit->perspective)));
        if (Keyed(ctl)) more.push_back(Text::Get(IDS_KM_CHORD_HELP));
        else if (ctl.kind == ControlKind::Joystick && ctl.walk && assign < 0)
            more.push_back(Text::Get(HasKeys(ctl) ? IDS_KM_JOYSTICK_HELP : IDS_KM_WALK_KEYS_HELP));
        return more;
    }

    void OpenTuning() {
        if (!heroChosen && selected < 0) return;
        tuning.emplace();
        auto& panel = *tuning;
        auto& rows = panel.rows;
        const auto walk = [&] {
            rows.push_back({IDS_KM_TUNE_WALK, &edit->walkSpeed, kMinWalkSpeed, kMaxWalkSpeed, 0.01, kDefaultWalkSpeed, Unit::Multiplier, true});
        };
        const auto slant = [&] {
            rows.push_back({IDS_KM_TUNE_SLANT, &edit->perspective, kMinPerspective, kMaxPerspective, 0.01, kDefaultPerspective, Unit::Percent});
        };
        UINT name = IDS_KM_HERO;
        if (heroChosen) {
            walk();
            slant();
        } else {
            Control& ctl = edit->controls[static_cast<std::size_t>(selected)];
            const auto radius = [&](UINT label, double initial) {
                rows.push_back({label, &ctl.radius, kMinEditorRadius, kMaxDragRadius, 0.005, initial, Unit::Percent});
            };
            switch (ctl.kind) {
            case ControlKind::Tap:
                name = IDS_KM_TAP;
                rows.push_back({IDS_KM_TUNE_DURATION, &ctl.durationMs, 0, kMaxDurationMs, kMinTapDurationMs, 0, Unit::Ms, true});
                break;
            case ControlKind::Swipe:
                name = IDS_KM_SWIPE;
                rows.push_back({IDS_KM_TUNE_DURATION, &ctl.durationMs, kMinSwipeDurationMs, kMaxDurationMs, 10, kDefaultSwipeMs, Unit::Ms, true});
                break;
            case ControlKind::Joystick:
                name = ctl.walk ? IDS_KM_MOBA : IDS_KM_JOYSTICK;
                radius(IDS_KM_TUNE_RADIUS, kDefaultJoystickRadius);
                if (HasKeys(ctl)) rows.push_back({IDS_KM_TUNE_SPRINT, &ctl.sprintRadius, 0, kMaxDragRadius, 0.005, 0, Unit::SprintPercent});
                if (ctl.walk) walk();
                break;
            case ControlKind::Look:
                name = IDS_KM_LOOK;
                rows.push_back({IDS_KM_TUNE_LOOK, &ctl.sensitivity, kMinEditorSensitivity, kMaxEditorSensitivity, 0.05,
                                kDefaultLookSensitivity, Unit::Multiplier, true});
                break;
            case ControlKind::Skill:
                name = IDS_KM_SKILL;
                radius(IDS_KM_TUNE_DRAG, kDefaultSkillRadius);
                rows.push_back({IDS_KM_TUNE_RANGE, &ctl.range, kMinSkillRange, kMaxSkillRange, 0.005, kDefaultSkillRange, Unit::Percent});
                slant();
                break;
            case ControlKind::PadLeft:
            case ControlKind::PadRight:
                name = ctl.kind == ControlKind::PadLeft ? IDS_KM_PAD_LEFT : IDS_KM_PAD_RIGHT;
                radius(IDS_KM_TUNE_RADIUS, kDefaultJoystickRadius);
                break;
            }
        }
        panel.titleName = name;
        Render();
    }

    void StopSliderDrag() {
        if (!tuning || !tuning->dragging) return;
        tuning->dragging = false;
        if (GetCapture() == hwnd) ReleaseCapture();
    }

    void CloseTuning() {
        StopSliderDrag();
        tuning.reset();
        Render();
    }

    float TrackLeft(const Slider& row) const noexcept { return row.rect.left + fonts.F(8); }
    float TrackRight(const Slider& row) const noexcept { return row.rect.right - fonts.F(8); }

    void DrawTuning(Canvas& c) {
        auto& panel = *tuning;
        const float margin = fonts.F(8), pad = fonts.F(14);
        const auto title = Text::Format(IDS_KM_TUNE_TITLE, Text::Get(panel.titleName));
        const auto reset = Text::Get(IDS_KM_TUNE_RESET), close = Text::Get(IDS_CLOSE);
        const float buttonGap = fonts.F(8), buttonPad = fonts.F(16);
        const float resetW = c.Width(reset, Font::Caption) + 2 * buttonPad;
        const float closeW = c.Width(close, Font::Caption) + 2 * buttonPad;
        const float valueGap = fonts.F(10), minValueW = fonts.F(55);
        struct RowText {
            std::wstring label, value;
            float valueW, headerH = 0;
        };
        std::vector<RowText> texts;
        texts.reserve(panel.rows.size());
        float inner = std::max({fonts.F(286), c.Width(title, Font::Strong), resetW + buttonGap + closeW});
        for (const auto& row : panel.rows) {
            auto label = Text::Get(row.label), value = row.Display();
            // Reserve room for words as well as numbers, so the track cannot move during a drag.
            float valueW = minValueW;
            if (row.unit == Unit::Ms && row.min == 0)
                valueW = std::max(valueW, c.Width(Text::Get(IDS_KM_HOLD), Font::Caption) + 2);
            if (row.unit == Unit::SprintPercent)
                valueW = std::max(valueW, c.Width(Text::Get(IDS_KM_TUNE_OFF), Font::Caption) + 2);
            inner = std::max(inner, c.Width(label, Font::Caption) + valueGap + valueW);
            texts.push_back({std::move(label), std::move(value), valueW});
        }
        const float width = std::min(inner + 2 * pad, W() - 2 * margin);
        if (width <= 2 * pad + fonts.F(16) || H() <= 2 * margin) {
            panel.box = panel.reset = panel.close = {};
            for (auto& row : panel.rows) row.rect = {};
            return;
        }
        inner = width - 2 * pad;
        const float titleH = std::max(fonts.F(32), c.ParagraphHeight(title, inner, Font::Strong) + fonts.F(10));
        const float footerH = fonts.F(32), trackH = fonts.F(26);
        float wantedH = titleH + footerH + 2 * pad;
        for (auto& words : texts) {
            words.valueW = std::min(words.valueW, inner / 2);
            words.headerH = std::max(fonts.F(24), c.ParagraphHeight(words.label, inner - words.valueW - valueGap, Font::Caption) + fonts.F(4));
            wantedH += words.headerH + trackH;
        }
        const float scale = std::min(1.0f, (H() - 2 * margin) / wantedH);
        const float height = wantedH * scale;
        const float left = (W() - width) / 2, top = (H() - height) / 2, right = left + width;
        panel.box = {left, top, right, top + height};
        c.Fill({0, 0, W(), H()}, Ui::Black(0.24f));
        c.Fill(panel.box, Ui::Rgb(0x252525, 0.97f), fonts.F(12));
        c.Stroke(panel.box, Ui::White(0.18f), fonts.F(12));
        const auto caption = [&](std::wstring_view value, D2D1_RECT_F rect, Font font) {
            const float span = rect.right - rect.left;
            const float textH = c.ParagraphHeight(value, span, font);
            if (c.Width(value, font) > span && textH <= rect.bottom - rect.top) {
                rect.top += (rect.bottom - rect.top - textH) / 2;
                c.Paragraph(value, rect, font, Ui::White(1));
            } else c.Text(value, rect, font, Ui::White(1));
        };
        float y = top + pad * scale;
        caption(title, {left + pad, y, right - pad, y + titleH * scale}, Font::Strong);
        y += titleH * scale;
        for (std::size_t i = 0; i < panel.rows.size(); ++i) {
            auto& row = panel.rows[i];
            const auto& words = texts[i];
            row.trackTop = y + words.headerH * scale;
            row.rect = {left + pad, y, right - pad, row.trackTop + trackH * scale};
            const float x0 = TrackLeft(row), x1 = TrackRight(row);
            const float line = std::midpoint(row.trackTop, row.rect.bottom);
            caption(words.label, {row.rect.left, y, row.rect.right - words.valueW - valueGap, row.trackTop}, Font::Caption);
            c.Text(words.value, {row.rect.right - words.valueW, y, row.rect.right, row.trackTop},
                   Font::Caption, kGreen, Ui::Align::Right);
            const float end = std::lerp(x0, x1, static_cast<float>(row.Fraction()));
            c.Line({x0, line}, {x1, line}, Ui::White(0.24f), fonts.F(3));
            c.Line({x0, line}, {end, line}, kGreen, fonts.F(3));
            c.Circle({end, line}, fonts.F(5), kGreen);
            if (i == panel.active) Ring({end, line}, fonts.F(7.5f), Ui::White(0.85f), fonts.F(1.2f));
            y = row.rect.bottom;
        }
        const float resetEnd = left + pad + (inner - buttonGap) * resetW / (resetW + closeW);
        panel.reset = {left + pad, y, resetEnd, y + footerH * scale};
        panel.close = {resetEnd + buttonGap, y, right - pad, y + footerH * scale};
        c.Fill(panel.reset, kButton, fonts.F(6));
        c.Stroke(panel.reset, Ui::White(0.18f), fonts.F(6));
        c.Text(reset, panel.reset, Font::Caption, Ui::White(1), Ui::Align::Center);
        c.Fill(panel.close, kSave, fonts.F(6));
        c.Text(close, panel.close, Font::Caption, Ui::White(1), Ui::Align::Center);
    }

    void DrawEditor(Canvas& c) {
        c.Fill({0, 0, W(), H()}, Ui::Black(0.32f));
        for (std::size_t i = 0; i < edit->controls.size(); ++i) DrawControl(c, edit->controls[i], 1.0f, static_cast<int>(i) == selected);
        if (edit->Moba()) {
            if (selected >= 0 && edit->controls[static_cast<std::size_t>(selected)].kind == ControlKind::Skill)
                DrawRange(c, edit->controls[static_cast<std::size_t>(selected)]);
            DrawHero(c);
        }
        LayoutToolbar(c);
        DrawToolbar(c);
        // What the chosen control does, maybe a second line about it, then the editor's keys.
        std::vector<std::wstring> lines{HelpText()};
        for (std::wstring& more : MoreHelp()) lines.push_back(std::move(more));
        lines.push_back(Text::Format(IDS_KM_KEYS, KeyLabel(edit->toggle), kEditorKeys));
        const float lineHeight = fonts.F(22), inset = fonts.F(12), margin = fonts.F(8);
        float width = 0;
        for (std::size_t i = 0; i < lines.size(); ++i)
            width = std::max(width, c.Width(lines[i], i == 0 ? Font::Body : Font::Caption));
        width = std::min(width + 2 * inset + fonts.F(8), W() - 2 * margin);
        const float bottom = H() - fonts.F(16), span = width - 2 * inset;
        const float room = bottom - toolbar.back().rect.bottom - fonts.F(24);
        if (span > 0 && room > 0) {
            std::vector<float> heights;
            float total = 0;
            for (std::size_t i = 0; i < lines.size(); ++i) {
                const float h = std::max(lineHeight, c.ParagraphHeight(lines[i], span, i == 0 ? Font::Body : Font::Caption) + fonts.F(4));
                heights.push_back(h);
                total += h;
            }
            if (total > room) {
                std::ranges::fill(heights, lineHeight);  // compact fallback for very short game windows
                total = lineHeight * static_cast<float>(heights.size());
            }
            if (total <= room) {
                const D2D1_RECT_F pill{(W() - width) / 2, bottom - total - fonts.F(12), (W() + width) / 2, bottom};
                c.Fill(pill, kButton, fonts.F(8));
                float y = pill.top + fonts.F(6);
                for (std::size_t i = 0; i < lines.size(); ++i) {
                    const auto font = i == 0 ? Font::Body : Font::Caption;
                    const auto color = Ui::White(i == 0 ? 1.0f : 0.75f);
                    D2D1_RECT_F row{pill.left + inset, y, pill.right - inset, y + heights[i]};
                    if (heights[i] > lineHeight) {
                        row.top += fonts.F(2);
                        c.Paragraph(lines[i], row, font, color);
                    } else c.Text(lines[i], row, font, color, Ui::Align::Center);
                    y += heights[i];
                }
            }
        }
        if (tuning) DrawTuning(c);
    }

    void DrawPlay(Canvas& c) {
        // Every pixel over the game is the overlay's (a layered window lets the mouse through where
        // it is fully clear): WsaClient sees no mouse while the key map plays, as a mouse that
        // hovers or clicks there is another input device to Android, and a new device cancels the
        // fingers of held keys (InputState::shouldCancelPreviousStream). Clicks become fingers of
        // our touchscreen instead (Session.cpp), and the cursor is hidden while the mouse looks.
        c.Fill({0, 0, W(), H()}, Ui::Black(2.0f / 255));
        if (play.hints) {
            for (const Control& ctl : play.controls) DrawControl(c, ctl, 0.6f, false);
            // The held skill's range, to compare with the circle the game draws around the hero.
            if (aiming >= 0 && static_cast<std::size_t>(aiming) < play.controls.size() &&
                play.controls[static_cast<std::size_t>(aiming)].kind == ControlKind::Skill) {
                D2D1_COLOR_F green = kGreen;
                green.a = 0.6f;
                Oval(Pos(play.hero), RangeRadii(play, play.controls[static_cast<std::size_t>(aiming)]), green, fonts.F(1.6f));
            }
        }
    }

    bool Surface(int width, int height) {
        if (dib && width <= dibSize.cx && height <= dibSize.cy) return true;
        if (!dc) dc = CreateCompatibleDC(nullptr);
        if (!dc) return false;
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), std::max<LONG>(width, dibSize.cx), -std::max<LONG>(height, dibSize.cy), 1, 32, BI_RGB};
        void* bits = nullptr;
        HBITMAP next = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!next) return false;
        HGDIOBJ previous = SelectObject(dc, next);
        if (!oldBitmap) oldBitmap = previous;
        if (dib) DeleteObject(dib);
        dib = next;
        dibSize = {info.bmiHeader.biWidth, -info.bmiHeader.biHeight};
        return true;
    }

    void SetTransparent(bool on) {
        if (on == transparent) return;
        const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, on ? (style | WS_EX_TRANSPARENT) : (style & ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT)));
        transparent = on;
    }

    void Render() {
        const int width = game.content.right - game.content.left, height = game.content.bottom - game.content.top;
        const bool visible = mode == Mode::Edit || (mode == Mode::Play && enabled);
        if (!hwnd || !d2d || !visible || width <= 0 || height <= 0 || !Surface(width, height)) {
            if (hwnd && IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
            return;
        }
        if (fontDpi != game.dpi) {
            fonts.Create(game.dpi);
            fontDpi = game.dpi;
        }
        if (!target) {
            const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
            if (FAILED(d2d->CreateDCRenderTarget(&props, target.GetAddressOf()))) return;
            target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);  // ClearType has no alpha
            brush.Reset();
        }
        const RECT bounds{0, 0, width, height};
        if (FAILED(target->BindDC(dc, &bounds))) return;
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0, 0, 0, 0));
        {
            Canvas canvas(*target.Get(), fonts);
            if (mode == Mode::Edit) DrawEditor(canvas);
            else DrawPlay(canvas);
        }
        if (target->EndDraw() == D2DERR_RECREATE_TARGET) {
            target.Reset();
            brush.Reset();
        }
        GdiFlush();
        POINT position{game.content.left, game.content.top}, source{};
        SIZE size{width, height};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(hwnd, nullptr, &position, &size, dc, &source, 0, &blend, ULW_ALPHA);
        SetTransparent(false);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    // The editor.

    struct Hit {
        int index = -1;
        bool endHandle = false;
        bool hero = false;   // the hero's figure (index -1)
        bool range = false;  // the chosen skill's range handle (index: the skill)
        bool slant = false;  // the chosen skill's slant handle (index: the skill)
    };

    Hit HitControl(D2D1_POINT_2F p) {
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
    Point FreeSpot(Point from) const {
        const auto overlaps = [](const Point& a, const Point& b) { return std::abs(a.x - b.x) < 0.04 && std::abs(a.y - b.y) < 0.06; };
        const auto taken = [&](const Point& p) {
            return (edit->Moba() && overlaps(edit->hero, p)) ||
                   std::ranges::any_of(edit->controls, [&](const Control& c) { return overlaps(c.at, p); });
        };
        for (int i = 0; i < 12 && taken(from); ++i) from.x = std::fmod(from.x + 0.06, 0.94) + 0.03;
        return from;
    }

    void Do(Action action) {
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
            c.kind = ControlKind::Joystick;
            c.at = {0.16, 0.7};
            break;
        case Action::AddLook:
            c.kind = ControlKind::Look;
            c.key = kCameraKey;
            c.at = FreeSpot({0.65, 0.45});
            break;
        case Action::AddMoba: {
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
    void Bind(unsigned key, unsigned mods = 0) {
        // Not the toggle, and only keys a key map file can name (it would not load again).
        if (selected < 0 || KeyMatches(edit->toggle, key) || KeyName(key).empty()) return;
        Control& ctl = edit->controls[static_cast<std::size_t>(selected)];
        if (Keyed(ctl)) {
            ctl.key = key;
            ctl.mods = MouseKey(key) || ModifierKey(key) ? 0 : mods & (kCtrl | kShift);
        } else if (ctl.kind == ControlKind::Joystick && MouseKey(key)) {
            // A mouse button walks the hero to the cursor (MOBA); the same button again stops that.
            // Not the left one: it is the cursor's.
            if (key != VK_LBUTTON) ctl.walk = ctl.walk == key ? 0 : key;
        } else if (ctl.kind == ControlKind::Look) {
            // Left and right are the game's (fire, aim); the free-cursor key frees the cursor.
            if (key == VK_LBUTTON || key == VK_RBUTTON || KeyMatches(edit->freeCursor, key)) return;
            ctl.key = key;
        } else if (ctl.kind == ControlKind::Joystick && !MouseKey(key)) {
            const int slot = assign < 0 ? 0 : assign;
            unsigned* const keys[] = {&ctl.up, &ctl.left, &ctl.down, &ctl.right};
            *keys[slot] = key;
            assign = slot < 3 ? slot + 1 : -1;
        }
        Render();
    }

    void Finish(bool save) {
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

    bool TuningKey(unsigned key, unsigned mods) {
        auto& panel = *tuning;
        auto& row = panel.rows[panel.active];
        switch (key) {
        case VK_ESCAPE:
        case VK_RETURN: CloseTuning(); return true;
        case VK_TAB:
            StopSliderDrag();
            panel.active = (panel.active + ((mods & kShift) ? panel.rows.size() - 1 : 1)) % panel.rows.size();
            break;
        case VK_LEFT:
        case VK_DOWN: row.Nudge(false); break;
        case VK_RIGHT:
        case VK_UP: row.Nudge(true); break;
        case VK_HOME: row.Set(row.min); break;
        case VK_END: row.Set(row.max); break;
        default: return true;  // never bind keys to a control underneath the panel
        }
        Render();
        return true;
    }

    bool TuningMouse(UINT message, D2D1_POINT_2F p, LRESULT& result) {
        auto& panel = *tuning;
        const auto seek = [&](const Slider& row) {
            const float length = TrackRight(row) - TrackLeft(row);
            if (length > 0) row.Seek((p.x - panel.dragOffset - TrackLeft(row)) / length);
        };
        switch (message) {
        case WM_LBUTTONDOWN:
            if (Contains(panel.close, p)) {
                CloseTuning();
            } else if (Contains(panel.reset, p)) {
                for (const auto& row : panel.rows) row.Set(row.initial);
                Render();
            } else {
                for (std::size_t i = 0; i < panel.rows.size(); ++i) {
                    const auto& row = panel.rows[i];
                    if (!Contains(row.rect, p)) continue;
                    panel.active = i;
                    // Clicking a label just selects the slider. Grabbing a thumb doesn't jump.
                    if (p.y >= row.trackTop) {
                        const float thumb = std::lerp(TrackLeft(row), TrackRight(row), static_cast<float>(row.Fraction()));
                        panel.dragOffset = std::abs(p.x - thumb) <= fonts.F(8) ? p.x - thumb : 0;
                        if (std::abs(p.x - thumb) > fonts.F(8)) seek(row);
                        SetCapture(hwnd);
                        panel.dragging = GetCapture() == hwnd;
                    }
                    Render();
                    break;
                }
            }
            return true;
        case WM_MOUSEMOVE:
            if (panel.dragging) {
                seek(panel.rows[panel.active]);
                Render();
            }
            return true;
        case WM_LBUTTONUP:
        case WM_CANCELMODE:
            StopSliderDrag();
            return true;
        case WM_CAPTURECHANGED:
            panel.dragging = false;
            return true;
        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
        case WM_MOUSEHWHEEL:
            return true;
        case WM_XBUTTONUP:
            result = TRUE;
            return true;
        default: return false;
        }
    }

    bool OnMessage(UINT message, WPARAM wp, LPARAM lp, LRESULT& result) {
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
};

namespace {

LRESULT CALLBACK OverlayProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    }
    if (auto* self = reinterpret_cast<Overlay::Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
        LRESULT result = 0;
        if (self->OnMessage(message, wp, lp, result)) return result;
    }
    return DefWindowProcW(window, message, wp, lp);
}

}  // namespace

Overlay::Overlay(std::function<void(std::optional<Profile>)> done) : m(std::make_unique<Impl>(std::move(done))) {}

Overlay::~Overlay() = default;

void Overlay::Play(const GameWindow& game, const Profile& profile, bool enabled, bool looking, POINT hold, int aiming) {
    if (!profile.hints || !profile.Moba()) aiming = -1;  // nothing would show it
    if (m->mode == Mode::Play && m->game == game && m->enabled == enabled && m->looking == looking && m->aiming == aiming &&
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
