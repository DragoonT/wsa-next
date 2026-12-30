// WSA-Next © 2026 Marek Wesołowski - wesmar
// What the overlay draws: the controls in play and in the editor, the toolbar and the help.
#include <Windows.h>
#include "keymap/OverlayDetail.h"

namespace WN::Keymap {

using namespace OverlayDetail;

namespace {

constexpr wchar_t kEditorKeys[] = L"Ctrl+Shift+K";  // keymap/Session.cpp opens the editor with it

// The key's name in the keyboard layout's language ("Space", "Leertaste"), as Windows shows it.
std::wstring KeyLabel(unsigned key) {
    if (PadKey(key)) return KeyName(key);
    if (key == VK_XBUTTON1) return L"X1";
    if (key == VK_XBUTTON2) return L"X2";
    const UINT scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    if (scan) {
        LONG code = static_cast<LONG>((scan & 0xFF) << 16);
        // Extended: right Ctrl, right Alt, Num /... Windows gives the arrows and the block above them
        // the keypad's scan codes without the E0 prefix, which names them "Num 6", "Num 0" (#219).
        const bool navigation = (key >= VK_PRIOR && key <= VK_DOWN) || key == VK_INSERT || key == VK_DELETE;
        if (navigation || (scan & 0xFF00) == 0xE000 || (scan & 0xFF00) == 0xE100) code |= 1 << 24;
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

}  // namespace

ID2D1SolidColorBrush* Overlay::Impl::Brush(D2D1_COLOR_F c) {
    if (!brush) target->CreateSolidColorBrush(c, brush.GetAddressOf());
    else brush->SetColor(c);
    return brush.Get();
}

void Overlay::Impl::Ring(D2D1_POINT_2F at, float radius, D2D1_COLOR_F c, float width) {
    target->DrawEllipse(D2D1::Ellipse(at, radius, radius), Brush(c), width);
}

void Overlay::Impl::Oval(D2D1_POINT_2F at, D2D1_SIZE_F radii, D2D1_COLOR_F c, float width) {
    target->DrawEllipse(D2D1::Ellipse(at, radii.width, radii.height), Brush(c), width);
}

// A tap's shape: a disc, or a pill when its key's name is long ("Space").
D2D1_RECT_F Overlay::Impl::TapRect(Canvas& c, const Control& ctl) {
    const D2D1_POINT_2F at = Pos(ctl.at);
    const float r = TapRadius();
    float half = r;
    if (ctl.key && (!MouseKey(ctl.key) || ctl.mods)) half = std::max(r, c.Width(Label(ctl), Font::Strong) / 2 + fonts.F(10));
    return {at.x - half, at.y - r, at.x + half, at.y + r};
}

// A small mouse with the button that is pressed filled in.
void Overlay::Impl::DrawMouse(Canvas& c, D2D1_POINT_2F at, unsigned button, float alpha) {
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

void Overlay::Impl::KeyDisc(Canvas& c, D2D1_POINT_2F at, float radius, unsigned key, float alpha, bool asked) {
    c.Circle(at, radius, asked ? kGreen : Ui::Black(0.55f * alpha));
    Ring(at, radius, Ui::White(0.85f * alpha), fonts.F(1.2f));
    const std::wstring label = key ? KeyLabel(key) : L"?";
    const float half = std::max(radius, c.Width(label, Font::Label) / 2 + fonts.F(4));
    c.Text(label, {at.x - half, at.y - radius, at.x + half, at.y + radius}, Font::Label, Ui::White(alpha), Ui::Align::Center);
}

// A tap's, a swipe's or a skill's key on its button.
void Overlay::Impl::DrawKey(Canvas& c, const Control& ctl, const D2D1_RECT_F& rect, float alpha) {
    if (MouseIcon(ctl)) DrawMouse(c, Pos(ctl.at), ctl.key, alpha);
    else c.Text(Label(ctl), rect, Font::Strong, Ui::White(alpha), Ui::Align::Center);
}

void Overlay::Impl::DrawDurationTag(Canvas& c, D2D1_POINT_2F at, float r, int ms, float alpha) {
    const std::wstring tag = std::format(L"{} ms", ms);
    const float half = c.Width(tag, Font::Caption) / 2 + fonts.F(6);
    const D2D1_RECT_F pill{at.x - half, at.y + r + fonts.F(4), at.x + half, at.y + r + fonts.F(20)};
    c.Fill(pill, Ui::Black(0.6f * alpha), fonts.F(8));
    c.Text(tag, pill, Font::Caption, Ui::White(alpha), Ui::Align::Center);
}

void Overlay::Impl::DrawControl(Canvas& c, const Control& ctl, float alpha, bool chosen) {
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
void Overlay::Impl::DrawHero(Canvas& c) {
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

// A skill's range around the hero: an oval, as the camera's slant squashes the ground (#166).
D2D1_SIZE_F Overlay::Impl::RangeRadii(const Profile& p, const Control& skill) const noexcept {
    const float across = static_cast<float>(skill.range) * H();
    return {across, across * static_cast<float>(p.perspective)};
}

// The chosen skill's range has two handles: the green one at its side sets how far the skill
// reaches, the white one at its top (its bottom near the top edge) the slant of every skill.
D2D1_POINT_2F Overlay::Impl::RangeHandle(const Control& skill) const noexcept {
    const D2D1_POINT_2F hero = Pos(edit->hero);
    const float across = RangeRadii(*edit, skill).width;
    return {hero.x + across <= W() - fonts.F(8) ? hero.x + across : hero.x - across, hero.y};
}

D2D1_POINT_2F Overlay::Impl::SlantHandle(const Control& skill) const noexcept {
    const D2D1_POINT_2F hero = Pos(edit->hero);
    const float depth = RangeRadii(*edit, skill).height;
    return {hero.x, hero.y - depth >= fonts.F(8) ? hero.y - depth : hero.y + depth};
}

void Overlay::Impl::DrawRange(Canvas& c, const Control& skill) {
    D2D1_COLOR_F green = kGreen;
    green.a = 0.8f;
    Oval(Pos(edit->hero), RangeRadii(*edit, skill), green, fonts.F(1.6f));
    const D2D1_POINT_2F handle = RangeHandle(skill), slant = SlantHandle(skill);
    c.Circle(handle, fonts.F(7), kGreen);
    Ring(handle, fonts.F(7), Ui::White(1), fonts.F(1.2f));
    c.Circle(slant, fonts.F(7), Ui::White(1));
    Ring(slant, fonts.F(7), kGreen, fonts.F(1.6f));
}

void Overlay::Impl::LayoutToolbar(Canvas& c) {
    toolbar.clear();
    const Profile& p = *edit;
    const auto has = [&](ControlKind kind) { return std::ranges::any_of(p.controls, [kind](const Control& x) { return x.kind == kind; }); };
    toolbar.push_back({{}, Action::AddTap, L"+  " + Text::Get(IDS_KM_TAP)});
    toolbar.push_back({{}, Action::AddSwipe, L"+  " + Text::Get(IDS_KM_SWIPE)});
    toolbar.push_back({{}, Action::AddJoystick, L"+  " + Text::Get(IDS_KM_JOYSTICK), p.Joysticks() < kMaxJoysticks});
    toolbar.push_back({{}, Action::AddLook, L"+  " + Text::Get(IDS_KM_LOOK), !has(ControlKind::Look)});
    toolbar.push_back({{}, Action::AddMoba, L"+  " + Text::Get(IDS_KM_MOBA), !p.Walks()});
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

void Overlay::Impl::DrawToolbar(Canvas& c) {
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

std::wstring Overlay::Impl::HelpText() const {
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
std::vector<std::wstring> Overlay::Impl::MoreHelp() const {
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

void Overlay::Impl::DrawEditor(Canvas& c) {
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

void Overlay::Impl::DrawPlay(Canvas& c) {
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
    if (cameraOff) DrawCameraOff(c);
}

// The game came to the front and its camera is off: until a click or the camera's key, which key
// turns it on. Without it the mouse seems to have gone back to swiping by itself (#317).
void Overlay::Impl::DrawCameraOff(Canvas& c) {
    const auto look = std::ranges::find(play.controls, ControlKind::Look, &Control::kind);
    if (look == play.controls.end() || !look->key) return;
    std::wstring key = KeyLabel(look->key);
    if (key == L"`") key += L" (~)";  // alone it looks like a speck, and the key has both on it
    const std::wstring text = Text::Format(IDS_KM_CAMERA_OFF, key);
    const float margin = fonts.F(8), inset = fonts.F(12);
    const float width = std::min(c.Width(text, Font::Body) + 2 * inset + fonts.F(8), W() - 2 * margin), span = width - 2 * inset;
    if (span <= 0) return;
    const float height = std::max(fonts.F(22), c.ParagraphHeight(text, span, Font::Body) + fonts.F(4));
    const D2D1_RECT_F pill{(W() - width) / 2, margin, (W() + width) / 2, margin + height + fonts.F(8)};
    if (pill.bottom > H() / 2) return;  // no room in a very small window
    c.Fill(pill, kButton, fonts.F(8));
    const D2D1_RECT_F row{pill.left + inset, pill.top + fonts.F(4), pill.right - inset, pill.bottom - fonts.F(4)};
    if (height > fonts.F(22)) c.Paragraph(text, {row.left, row.top + fonts.F(2), row.right, row.bottom}, Font::Body, Ui::White(1.0f));
    else c.Text(text, row, Font::Body, Ui::White(1.0f), Ui::Align::Center);
}

bool Overlay::Impl::Surface(int width, int height) {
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

void Overlay::Impl::SetTransparent(bool on) {
    if (on == transparent) return;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, on ? (style | WS_EX_TRANSPARENT) : (style & ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT)));
    transparent = on;
}

void Overlay::Impl::Render() {
    const int width = game.content.right - game.content.left, height = game.content.bottom - game.content.top;
    const bool visible = mode == Mode::Edit || (mode == Mode::Play && enabled);
    if (!visible || width <= 0 || height <= 0 || !Window() || !d2d || !Surface(width, height)) {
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

}  // namespace WN::Keymap
