// WSA-Next © 2026 Marek Wesołowski - wesmar
// The editor's tuning panel: sliders for the chosen control or the MOBA hero.
#include <Windows.h>
#include "keymap/OverlayDetail.h"

namespace WN::Keymap {

using namespace OverlayDetail;

void Overlay::Impl::OpenTuning() {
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
            if (HasKeys(ctl)) {
                rows.push_back({IDS_KM_TUNE_SPRINT, &ctl.sprintRadius, 0, kMaxDragRadius, 0.005, 0, Unit::SprintPercent});
                rows.back().off = &ctl.radius;
            }
            if (ctl.walk) walk();
            break;
        case ControlKind::Look:
            name = IDS_KM_LOOK;
            rows.push_back({IDS_KM_TUNE_LOOK, &ctl.sensitivity, kMinEditorSensitivity, kMaxEditorSensitivity, 0.05,
                            kDefaultLookSensitivity, Unit::Multiplier, true});
            // Off at the left end, as the sprint's: values up to the smallest limit are stored as 0.
            rows.push_back({IDS_KM_TUNE_TURN_LIMIT, &ctl.lookLimit, 0, kMaxLookLimit, 0.1, 0, Unit::TurnLimit, true});
            rows.back().off = &kMinLookLimit;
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

void Overlay::Impl::StopSliderDrag() {
    if (!tuning || !tuning->dragging) return;
    tuning->dragging = false;
    if (GetCapture() == hwnd) ReleaseCapture();
}

void Overlay::Impl::CloseTuning() {
    StopSliderDrag();
    tuning.reset();
    Render();
}

void Overlay::Impl::DrawTuning(Canvas& c) {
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
        if (row.unit == Unit::SprintPercent || row.unit == Unit::TurnLimit)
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

bool Overlay::Impl::TuningKey(unsigned key, unsigned mods) {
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

bool Overlay::Impl::TuningMouse(UINT message, D2D1_POINT_2F p, LRESULT& result) {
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

}  // namespace WN::Keymap
