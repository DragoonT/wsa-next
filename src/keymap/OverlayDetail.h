// WSA-Next © 2026 Marek Wesołowski - wesmar
// Internal to the Overlay*.cpp files: the overlay's state and the types its parts share.
// Overlay.cpp: the window and the public calls; OverlayDraw.cpp: what is drawn over the game;
// OverlayTuning.cpp: the tuning panel's sliders; OverlayEdit.cpp: the editor's mouse and keys.
#pragma once
#include <Windows.h>
#include "keymap/Overlay.h"
#include "keymap/Pad.h"
#include "gui/Theme.h"
#include "resources/resource.h"
#include "support/Text.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace WN::Keymap::OverlayDetail {

using Microsoft::WRL::ComPtr;
using Ui::Canvas;
using Ui::Font;

// Over a game, whatever the theme: dark discs, white text, the Android green for what is chosen.
constexpr D2D1_COLOR_F kGreen = Ui::Rgb(0x3DDC84);
constexpr D2D1_COLOR_F kButton = Ui::Rgb(0x2C2C2C, 0.92f);
constexpr D2D1_COLOR_F kButtonOff = Ui::Rgb(0x2C2C2C, 0.55f);
constexpr D2D1_COLOR_F kSave = Ui::Rgb(0x1F8F55);

enum class Mode { Hidden, Play, Edit };
enum class Action { AddTap, AddSwipe, AddJoystick, AddLook, AddMoba, AddSkill, AddPad, Tune, Hints, Delete, Cancel, Save };

constexpr double kMinEditorRadius = 0.03;
constexpr double kMinEditorSensitivity = 0.1, kMaxEditorSensitivity = 20.0;

inline bool Contains(D2D1_RECT_F r, D2D1_POINT_2F p) noexcept {
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

enum class Unit { Ms, Percent, Multiplier, SprintPercent, TurnLimit };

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
    // The sprint's radius does nothing up to the joystick's (the key map takes the larger): the
    // track starts there, its left end is "off" (0), and values up to it are stored as 0.
    const double* off = nullptr;

    double Value() const noexcept { return std::visit([](auto* value) { return static_cast<double>(*value); }, field); }
    bool Off() const noexcept { return off && Value() <= *off + 1e-9; }
    double Low() const noexcept { return off ? std::clamp(*off, min, max) : min; }  // the track's left end
    void Set(double value) const noexcept {
        value = std::clamp(value, min, max);
        if (off && value <= *off + 1e-9) value = 0;
        if (auto* real = std::get_if<double*>(&field)) **real = value;
        else *std::get<int*>(field) = static_cast<int>(value);
    }
    double Fraction() const noexcept {
        const double low = Low();
        if (max <= low) return 0;
        const double value = std::clamp(Value(), low, max);
        const double origin = low > 0 ? low : low + step;
        return logarithmic ? std::log1p((value - low) / origin) / std::log1p((max - low) / origin) : (value - low) / (max - low);
    }
    void Seek(double fraction) const noexcept {
        if (fraction <= 0) { Set(min); return; }
        if (fraction >= 1) { Set(max); return; }
        const double low = Low();
        const double origin = low > 0 ? low : low + step;
        const double value = logarithmic ? low + origin * std::expm1(fraction * std::log1p((max - low) / origin))
                                         : std::lerp(low, max, fraction);
        Set(std::round(value / step) * step);
    }
    void Nudge(bool up) const noexcept {
        // Up from "off" goes to the first step that does something.
        const double value = (up && Off() ? *off : Value()) / step;
        Set((up ? std::floor(value + 1e-8) + 1 : std::ceil(value - 1e-8) - 1) * step);
    }
    std::wstring Display() const {
        switch (unit) {
        case Unit::Ms: return Value() == 0 ? Text::Get(IDS_KM_HOLD) : std::format(L"{} ms", static_cast<int>(Value()));
        case Unit::SprintPercent:
            if (Value() == 0 || Off()) return Text::Get(IDS_KM_TUNE_OFF);
            [[fallthrough]];
        case Unit::Percent: return std::format(L"{:.1f}%", Value() * 100);
        case Unit::Multiplier: return std::format(L"{:.2f}×", Value() / initial);
        case Unit::TurnLimit: return Value() == 0 || Off() ? Text::Get(IDS_KM_TUNE_OFF) : std::format(L"{:.1f}", Value());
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

struct ToolButton {
    D2D1_RECT_F rect{};
    Action action{};
    std::wstring text;
    bool enabled = true, checked = false, check = false, accent = false;
};

inline bool MouseKey(unsigned key) noexcept {
    return key == VK_LBUTTON || key == VK_RBUTTON || key == VK_MBUTTON || key == VK_XBUTTON1 || key == VK_XBUTTON2;
}

}  // namespace WN::Keymap::OverlayDetail

namespace WN::Keymap {

struct Overlay::Impl {
    template <class T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;
    using Canvas = Ui::Canvas;
    using Mode = OverlayDetail::Mode;
    using Action = OverlayDetail::Action;
    using Slider = OverlayDetail::Slider;
    using TuningPanel = OverlayDetail::TuningPanel;
    using ToolButton = OverlayDetail::ToolButton;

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
    bool cameraOff = false;                            // in play: the line about the camera's key is shown
    POINT dragFrom{};
    Point dragOrigin, dragEndOrigin;
    bool dragMoved = false, wasSelected = false;
    std::vector<ToolButton> toolbar;
    // Slider fields point into the editor's draft. The modal panel blocks adding, deleting and
    // rebinding controls until closed, so those addresses stay valid.
    std::optional<TuningPanel> tuning;

    float W() const noexcept { return static_cast<float>(game.content.right - game.content.left); }
    float H() const noexcept { return static_cast<float>(game.content.bottom - game.content.top); }
    D2D1_POINT_2F Pos(const Point& p) const noexcept { return {static_cast<float>(p.x) * W(), static_cast<float>(p.y) * H()}; }
    float TapRadius() const noexcept { return fonts.F(21); }
    float JoyRadius(const Control& c) const noexcept { return static_cast<float>(c.radius) * H(); }
    const Profile& Shown() const noexcept { return mode == Mode::Edit && edit ? *edit : play; }
    float HeroRadius() const noexcept { return fonts.F(24); }
    float TrackLeft(const Slider& row) const noexcept { return row.rect.left + fonts.F(8); }
    float TrackRight(const Slider& row) const noexcept { return row.rect.right - fonts.F(8); }

    // What a click in the editor is on.
    struct Hit {
        int index = -1;
        bool endHandle = false;
        bool hero = false;   // the hero's figure (index -1)
        bool range = false;  // the chosen skill's range handle (index: the skill)
        bool slant = false;  // the chosen skill's slant handle (index: the skill)
    };

    // Overlay.cpp
    explicit Impl(std::function<void(std::optional<Profile>)> onDone);
    ~Impl();
    bool Window();

    // OverlayDraw.cpp
    ID2D1SolidColorBrush* Brush(D2D1_COLOR_F c);
    void Ring(D2D1_POINT_2F at, float radius, D2D1_COLOR_F c, float width);
    void Oval(D2D1_POINT_2F at, D2D1_SIZE_F radii, D2D1_COLOR_F c, float width);
    D2D1_RECT_F TapRect(Canvas& c, const Control& ctl);
    void DrawMouse(Canvas& c, D2D1_POINT_2F at, unsigned button, float alpha);
    void KeyDisc(Canvas& c, D2D1_POINT_2F at, float radius, unsigned key, float alpha, bool asked);
    void DrawKey(Canvas& c, const Control& ctl, const D2D1_RECT_F& rect, float alpha);
    void DrawDurationTag(Canvas& c, D2D1_POINT_2F at, float r, int ms, float alpha);
    void DrawControl(Canvas& c, const Control& ctl, float alpha, bool chosen);
    void DrawHero(Canvas& c);
    D2D1_SIZE_F RangeRadii(const Profile& p, const Control& skill) const noexcept;
    D2D1_POINT_2F RangeHandle(const Control& skill) const noexcept;
    D2D1_POINT_2F SlantHandle(const Control& skill) const noexcept;
    void DrawRange(Canvas& c, const Control& skill);
    void LayoutToolbar(Canvas& c);
    void DrawToolbar(Canvas& c);
    std::wstring HelpText() const;
    std::vector<std::wstring> MoreHelp() const;
    void DrawEditor(Canvas& c);
    void DrawPlay(Canvas& c);
    void DrawCameraOff(Canvas& c);
    bool Surface(int width, int height);
    void SetTransparent(bool on);
    void Render();

    // OverlayTuning.cpp
    void OpenTuning();
    void StopSliderDrag();
    void CloseTuning();
    void DrawTuning(Canvas& c);
    bool TuningKey(unsigned key, unsigned mods);
    bool TuningMouse(UINT message, D2D1_POINT_2F p, LRESULT& result);

    // OverlayEdit.cpp
    Hit HitControl(D2D1_POINT_2F p);
    Point FreeSpot(Point from) const;
    Control NextJoystick() const;
    void Do(Action action);
    void Bind(unsigned key, unsigned mods = 0);
    void Finish(bool save);
    bool OnMessage(UINT message, WPARAM wp, LPARAM lp, LRESULT& result);
};

}  // namespace WN::Keymap
