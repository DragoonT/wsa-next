// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "gui/Widgets.h"
#include "support/Text.h"
#include <CommCtrl.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <format>

#pragma comment(lib, "comctl32.lib")

namespace WN::Ui {
namespace {

HINSTANCE Instance() { return GetModuleHandleW(nullptr); }

// ---------------------------------------------------------------------------
// Button hover tracking. Only one control can be under the mouse, so one HWND is enough.
// ---------------------------------------------------------------------------
HWND g_hotButton = nullptr;

// A button as screen readers see it: its text as the name, a click as Invoke, and what its owner
// adds (DescribeButton). A provider of its own, so the owner can add a pressed or expanded state.
class ButtonAccess final : public Access::Content {
public:
    explicit ButtonAccess(HWND button) : m_button(button) { window.Attach(button, *this); }

    void AccessRoot(Access::Element& root) override {
        wchar_t text[256]{};
        GetWindowTextW(m_button, text, static_cast<int>(std::size(text)));
        root.role = Access::Role::Button;
        root.name = Access::Plain(text);
        root.enabled = IsWindowEnabled(m_button) != FALSE;
        root.focusable = true;
        root.invoke = true;
        if (describe) describe(root);
    }
    void AccessAction(int, Access::Action action, const std::wstring&) override {
        if (action == Access::Action::Focus) {
            SetFocus(m_button);
            return;
        }
        Access::Element root;
        AccessRoot(root);
        if ((action == Access::Action::Expand && root.expanded == true) || (action == Access::Action::Collapse && root.expanded != true)) return;
        if (!IsWindowEnabled(m_button) || !IsWindowVisible(m_button)) return;
        // What a click does, without moving the focus.
        SendMessageW(GetParent(m_button), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(m_button), BN_CLICKED), reinterpret_cast<LPARAM>(m_button));
    }

    std::function<void(Access::Element&)> describe;
    Access::Window window;

private:
    HWND m_button;
};

LRESULT CALLBACK ButtonProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    auto* access = reinterpret_cast<ButtonAccess*>(data);
    if (LRESULT result = 0; access && access->window.Handle(message, wParam, lParam, result)) return result;
    switch (message) {
    case WM_MOUSEMOVE:
        if (g_hotButton != hwnd) {
            if (HWND old = std::exchange(g_hotButton, hwnd)) InvalidateRect(old, nullptr, FALSE);
            TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (g_hotButton == hwnd) {
            g_hotButton = nullptr;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_LBUTTONDBLCLK:
        // Owner-drawn buttons turn a quick second click into BN_DOUBLECLICKED; treat it as a click
        // so "Move up" pressed twice quickly moves twice.
        return DefSubclassProc(hwnd, WM_LBUTTONDOWN, wParam, lParam);
    case WM_ERASEBKGND:
        return 1;
    case WM_ENABLE:
        if (!wParam && g_hotButton == hwnd) g_hotButton = nullptr;
        break;
    case WM_NCDESTROY:
        if (g_hotButton == hwnd) g_hotButton = nullptr;
        RemoveWindowSubclass(hwnd, ButtonProc, id);
        delete access;  // detaches from UI Automation
        break;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

ButtonAccess* AccessOf(HWND button) {
    DWORD_PTR data = 0;
    return button && GetWindowSubclass(button, ButtonProc, 1, &data) ? reinterpret_cast<ButtonAccess*>(data) : nullptr;
}

D2D1_COLOR_F Mix(D2D1_COLOR_F c, float alpha) { return {c.r, c.g, c.b, c.a * alpha}; }

}  // namespace

float WheelStep(const Fonts& f, float rowHeight) {
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    if (lines == WHEEL_PAGESCROLL) lines = 10;
    return std::max(rowHeight, f.F(18)) * static_cast<float>(std::max(lines, 1u)) / 2.0f;
}

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------
HWND CreateButton(HWND parent, int id, const wchar_t* text) {
    // WS_CLIPSIBLINGS: the apps panel slides over the window's buttons; one repainting under it
    // (hover, a new text) must not draw over the panel.
    HWND b = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | BS_OWNERDRAW, 0, 0, 10, 10, parent,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), Instance(), nullptr);
    if (b) SetWindowSubclass(b, ButtonProc, 1, reinterpret_cast<DWORD_PTR>(new ButtonAccess(b)));
    return b;
}

void DescribeButton(HWND button, std::function<void(Access::Element&)> describe) {
    if (ButtonAccess* access = AccessOf(button)) access->describe = std::move(describe);
}

const Access::Window* ButtonAccessibility(HWND button) {
    const ButtonAccess* access = AccessOf(button);
    return access ? &access->window : nullptr;
}

void DrawListSelection(Canvas& c, D2D1_RECT_F box, bool selected, bool focused, bool hot, D2D1_COLOR_F accent) {
    const auto& f = c.fonts();
    if (selected) c.Fill(box, focused ? Color::Selected : Color::Hover, f.F(4));
    else if (hot) c.Fill(box, Color::Hover, f.F(4));
    if (!selected) return;
    const float mid = (box.top + box.bottom) / 2;
    c.Fill({box.left, mid - f.F(8), box.left + f.F(3), mid + f.F(8)}, accent, f.F(1.5f));
}

void DrawButton(const DRAWITEMSTRUCT& dis, const Fonts& f, const ButtonLook& look) {
    const bool disabled = dis.itemState & ODS_DISABLED;
    const bool pressed = (dis.itemState & ODS_SELECTED) && !disabled;
    const bool focus = (dis.itemState & ODS_FOCUS) && !(dis.itemState & ODS_NOFOCUSRECT);
    const bool hot = g_hotButton == dis.hwndItem && !disabled;
    wchar_t label[160]{};
    GetWindowTextW(dis.hwndItem, label, static_cast<int>(std::size(label)));
    const std::wstring_view text(label);
    auto& g = Graphics::Get();

    Paint(dis.hDC, dis.rcItem, f, [&](Canvas& c) {
        const D2D1_RECT_F r = ToF(dis.rcItem);
        c.Clear(look.onCard ? g.Surface(Color::Card) : g.Base());
        const float radius = f.F(4);
        D2D1_COLOR_F fg = disabled ? Color::TextDisabled : pressed ? Color::Text2 : Color::Text;

        switch (look.kind) {
        case ButtonKind::Accent: {
            const D2D1_COLOR_F fill = disabled ? Color::ControlDisabled : pressed ? Color::AccentPressed : hot ? Color::AccentHot : Color::Accent;
            c.Fill(r, fill, radius);
            if (disabled) c.Stroke(r, Color::ControlStroke, radius);
            else fg = pressed ? Color::OnAccentPressed : Color::OnAccent;
            break;
        }
        case ButtonKind::Expander:
        case ButtonKind::Icon:
            if (hot || pressed) c.Fill(r, pressed ? Color::ControlPressed : Color::Hover, radius);
            break;
        default:
            if (!disabled && look.glowColor) {
                const D2D1_COLOR_F& gl = *look.glowColor;
                c.Fill(r, Mix(gl, pressed ? 0.14f : hot ? 0.28f : 0.20f), radius);
                c.Stroke(Inset(r, f.F(1.0f), f.F(1.0f)), Mix(gl, 0.22f), radius, f.F(2.5f));
                c.Stroke(r, Mix(gl, hot ? 0.90f : 0.72f), radius);
            } else {
                c.Fill(r, disabled ? Color::ControlDisabled : pressed ? Color::ControlPressed : hot ? Color::ControlHot : Color::Control, radius);
                c.Stroke(r, Color::ControlStroke, radius);
            }
            break;
        }

        const float pad = f.F(10);
        if (look.kind == ButtonKind::Combo) {
            c.Text(text, {r.left + pad, r.top, r.right - f.F(30), r.bottom}, Font::Body, fg);
            c.Text(std::wstring(1, Icon::ChevronDown), {r.right - f.F(28), r.top, r.right - f.F(8), r.bottom}, Font::IconSmall,
                   disabled ? Color::TextDisabled : Color::Text2, Align::Center);
        } else if (look.kind == ButtonKind::Expander) {
            const wchar_t chevron = look.expanded ? Icon::ChevronDown : Icon::ChevronRight;
            c.Text(std::wstring(1, chevron), {r.left + f.F(4), r.top, r.left + f.F(20), r.bottom}, Font::IconSmall, Color::Text2,
                   Align::Center);
            const float tw = c.Width(text, Font::Strong);
            c.Text(text, {r.left + f.F(24), r.top, r.right, r.bottom}, Font::Strong, fg);
            if (!look.badge.empty()) {
                const float bw = c.Width(look.badge, Font::Label) + f.F(12);
                const D2D1_RECT_F b{r.left + f.F(30) + tw, r.top + f.F(6), r.left + f.F(30) + tw + bw, r.bottom - f.F(6)};
                c.Fill(b, Mix(Color::Accent, 0.9f), (b.bottom - b.top) / 2);
                c.Text(look.badge, b, Font::Label, Color::OnAccent, Align::Center);
            }
        } else if (look.kind == ButtonKind::Icon) {
            c.Text(std::wstring(1, look.icon), r, Font::Icon, fg, Align::Center);
        } else {
            // Icon + label, centred as one group.
            const float iconW = look.icon ? f.F(14) + f.F(8) : 0;
            const float tw = std::min(c.Width(text, Font::Body), r.right - r.left - 2 * pad - iconW);
            float x = r.left + (r.right - r.left - iconW - tw) / 2;
            if (look.icon) {
                const D2D1_COLOR_F iconFg = disabled                                          ? fg
                                            : look.iconHotColor && (hot || pressed || focus) ? *look.iconHotColor
                                            : look.iconColor                                  ? *look.iconColor
                                            : look.kind == ButtonKind::Accent                 ? fg
                                                                                              : Color::Text2;
                c.Text(std::wstring(1, look.icon), {x, r.top, x + f.F(14), r.bottom}, Font::Icon, iconFg, Align::Center);
                x += iconW;
            }
            c.Text(text, {x, r.top, x + tw + 1, r.bottom}, Font::Body, fg);
        }
        if (focus) c.Stroke(r, Color::Text, radius, f.F(1.5f));
    });
}

// ---------------------------------------------------------------------------
// Scroller
// ---------------------------------------------------------------------------
void Scroller::Clamp() { offset = std::clamp(offset, 0.0f, Max()); }

void Scroller::EnsureVisible(float top, float bottom) {
    if (top < offset) offset = top;
    else if (bottom > offset + view) offset = bottom - view;
    Clamp();
}

D2D1_RECT_F Scroller::Track(const RECT& client, const Fonts& f) const {
    return {static_cast<float>(client.right) - f.F(9), static_cast<float>(client.top) + f.F(3),
            static_cast<float>(client.right) - f.F(2), static_cast<float>(client.bottom) - f.F(3)};
}

D2D1_RECT_F Scroller::Thumb(const RECT& client, const Fonts& f) const {
    const D2D1_RECT_F t = Track(client, f);
    const float h = t.bottom - t.top;
    const float thumb = std::max(f.F(24), h * (content > 0 ? view / content : 1.0f));
    const float y = t.top + (Max() > 0 ? (h - thumb) * offset / Max() : 0);
    return {t.left, y, t.right, y + thumb};
}

void Scroller::Draw(Canvas& c, const RECT& client) const {
    if (!Visible()) return;
    const auto& f = c.fonts();
    D2D1_RECT_F t = Thumb(client, f);
    const float w = (hot || dragging) ? f.F(6) : f.F(3);
    t.left = t.right - w;
    c.Fill(t, hot || dragging ? Color::ThumbHot : Color::Thumb, w / 2);
}

bool Scroller::MouseDown(POINT p, const RECT& client, const Fonts& f) {
    if (!Visible()) return false;
    const D2D1_RECT_F t = Track(client, f);
    if (static_cast<float>(p.x) < t.left - f.F(3)) return false;
    const D2D1_RECT_F thumb = Thumb(client, f);
    const float y = static_cast<float>(p.y);
    if (y < thumb.top) offset -= view;
    else if (y > thumb.bottom) offset += view;
    Clamp();
    dragging = true;
    grabY = y;
    grabOffset = offset;
    return true;
}

bool Scroller::MouseMove(POINT p, const RECT& client, const Fonts& f) {
    if (dragging) {
        const D2D1_RECT_F t = Track(client, f), thumb = Thumb(client, f);
        const float range = (t.bottom - t.top) - (thumb.bottom - thumb.top);
        const float before = offset;
        if (range > 0) offset = grabOffset + (static_cast<float>(p.y) - grabY) * Max() / range;
        Clamp();
        return offset != before;
    }
    const bool now = Visible() && static_cast<float>(p.x) >= Track(client, f).left - f.F(3);
    if (now == hot) return false;
    hot = now;
    return true;
}

bool Scroller::Wheel(int delta, float step) {
    const float before = offset;
    offset -= static_cast<float>(delta) / WHEEL_DELTA * step;
    Clamp();
    return offset != before;
}

// ---------------------------------------------------------------------------
// Child window classes
// ---------------------------------------------------------------------------
namespace {
constexpr wchar_t kLogClass[] = L"WSANext.LogView";

void RegisterClassOnce(const wchar_t* name, WNDPROC proc) {
    WNDCLASSEXW wc{sizeof wc};
    if (GetClassInfoExW(Instance(), name, &wc)) return;
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = proc;
    wc.hInstance = Instance();
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = name;
    RegisterClassExW(&wc);
}

template <class T>
T* FromWindow(HWND hwnd, UINT message, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<T*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return self;
    }
    return reinterpret_cast<T*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}
}  // namespace

// ---------------------------------------------------------------------------
// LogView
// ---------------------------------------------------------------------------
HWND LogView::Create(HWND parent, int id) {
    RegisterClassOnce(kLogClass, Proc);
    m_hwnd = CreateWindowExW(0, kLogClass, Text::Get(IDS_BTN_LOG).c_str(), WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS, 0, 0, 10, 10, parent,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), Instance(), this);
    if (m_hwnd) m_access.Attach(m_hwnd, *this);
    return m_hwnd;
}

LRESULT CALLBACK LogView::Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* self = FromWindow<LogView>(hwnd, message, lParam);
    if (message == WM_NCCREATE && self) self->m_hwnd = hwnd;
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (self) self->m_hwnd = nullptr;
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return self ? self->Handle(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
}

void LogView::Append(Level level, std::wstring text) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    constexpr std::size_t kMaxLines = 5000, kDrop = kMaxLines / 10;
    const bool cursorAtEnd = m_cursor >= 0 && static_cast<std::size_t>(m_cursor) + 1 == m_lines.size();
    if (m_lines.size() >= kMaxLines) {
        m_lines.erase(m_lines.begin(), m_lines.begin() + kDrop);
        m_firstId += static_cast<int>(kDrop);
        if (m_cursor >= 0) m_cursor = std::max<std::ptrdiff_t>(0, m_cursor - static_cast<std::ptrdiff_t>(kDrop));
    }
    m_lines.push_back({std::format(L"{:02}:{:02}:{:02}", t.wHour, t.wMinute, t.wSecond), std::move(text), level});
    if (m_hwnd && IsWindowVisible(m_hwnd)) InvalidateRect(m_hwnd, nullptr, FALSE);
    m_access.ChildrenChanged();
    if (cursorAtEnd) {  // the cursor stays on the newest line; a screen reader in the log reads it
        m_cursor = static_cast<std::ptrdiff_t>(m_lines.size()) - 1;
        m_access.FocusChanged();
    }
}

void LogView::Clear() {
    m_firstId += static_cast<int>(m_lines.size());
    m_lines.clear();
    m_scroll = {};
    m_follow = true;
    m_cursor = -1;
    if (m_hwnd) InvalidateRect(m_hwnd, nullptr, FALSE);
    m_access.ChildrenChanged();
    m_access.FocusChanged();
}

float LogView::LineHeight(const Line& line) const { return line.height > 0 ? line.height : m_fonts.F(17); }

float LogView::LineTop(std::size_t index) const {
    float y = m_fonts.F(6);
    for (std::size_t i = 0; i < index && i < m_lines.size(); ++i) y += LineHeight(m_lines[i]);
    return y;
}

std::ptrdiff_t LogView::LineAt(float y) const {
    float top = m_fonts.F(6) - m_scroll.offset;
    for (std::size_t i = 0; i < m_lines.size(); ++i) {
        const float h = LineHeight(m_lines[i]);
        if (y >= top && y < top + h) return static_cast<std::ptrdiff_t>(i);
        top += h;
    }
    return -1;
}

void LogView::MoveCursor(std::ptrdiff_t to) {
    if (m_lines.empty()) return;
    m_cursor = std::clamp<std::ptrdiff_t>(to, 0, static_cast<std::ptrdiff_t>(m_lines.size()) - 1);
    const float top = LineTop(static_cast<std::size_t>(m_cursor));
    m_scroll.EnsureVisible(top - m_fonts.F(4), top + LineHeight(m_lines[static_cast<std::size_t>(m_cursor)]) + m_fonts.F(4));
    m_follow = m_scroll.offset >= m_scroll.Max() - 1;
    InvalidateRect(m_hwnd, nullptr, FALSE);
    m_access.FocusChanged();
}

void LogView::AccessRoot(Access::Element& root) {
    root.role = Access::Role::List;
    root.name = Text::Get(IDS_BTN_LOG);
}

void LogView::AccessElements(std::vector<Access::Element>& out) {
    RECT client{};
    GetClientRect(m_hwnd, &client);
    if (m_lines.empty()) {
        Access::Element empty;
        empty.id = 1;
        empty.name = Text::Get(IDS_LOG_EMPTY);
        empty.bounds = client;
        out.push_back(std::move(empty));
        return;
    }
    out.reserve(m_lines.size());
    float top = m_fonts.F(6) - m_scroll.offset;
    const LONG right = client.right - m_fonts.S(14);
    for (std::size_t i = 0; i < m_lines.size(); ++i) {
        const Line& l = m_lines[i];
        const float h = LineHeight(l);
        Access::Element e;
        e.id = m_firstId + static_cast<int>(i);
        e.role = Access::Role::ListItem;
        e.name = l.text;
        e.help = l.time;
        e.position = static_cast<int>(i) + 1;
        e.count = static_cast<int>(m_lines.size());
        e.focusable = true;
        e.bounds = {m_fonts.S(4), static_cast<LONG>(top), right, static_cast<LONG>(top + h)};
        e.offscreen = top + h <= 0 || top >= static_cast<float>(client.bottom);
        out.push_back(std::move(e));
        top += h;
    }
}

int LogView::AccessFocus() {
    return m_cursor >= 0 && static_cast<std::size_t>(m_cursor) < m_lines.size() ? m_firstId + static_cast<int>(m_cursor) : 0;
}

void LogView::AccessAction(int id, Access::Action action, const std::wstring&) {
    const std::ptrdiff_t index = static_cast<std::ptrdiff_t>(id) - m_firstId;
    if (index < 0 || index >= static_cast<std::ptrdiff_t>(m_lines.size())) return;
    if (action == Access::Action::Focus || action == Access::Action::Select || action == Access::Action::ScrollIntoView) MoveCursor(index);
    if (action == Access::Action::Focus) SetFocus(m_hwnd);  // after: the focus lands on that line
}

std::wstring LogView::Text() const {
    std::wstring out;
    for (const auto& l : m_lines) out += std::format(L"{}  {}\r\n", l.time, l.text);
    return out;
}

void LogView::Relayout() {
    m_measuredWidth = -1;
    if (!m_hwnd) return;
    SetWindowTextW(m_hwnd, Text::Get(IDS_BTN_LOG).c_str());
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

void LogView::Measure(Canvas* c) {
    RECT client{};
    GetClientRect(m_hwnd, &client);
    const float width = static_cast<float>(client.right) - m_fonts.F(84);
    const bool all = width != m_measuredWidth;
    m_measuredWidth = width;
    float total = m_fonts.F(6);
    const float minimum = m_fonts.F(17);
    for (auto& l : m_lines) {
        if (all || l.height <= 0) l.height = std::max(minimum, c->ParagraphHeight(l.text, width, Font::Mono) + m_fonts.F(2));
        total += l.height;
    }
    m_scroll.content = total + m_fonts.F(6);
    m_scroll.view = static_cast<float>(client.bottom);
    if (m_follow) m_scroll.offset = m_scroll.Max();
    m_scroll.Clamp();
}

void LogView::Paint() {
    PaintScope ps(m_hwnd);
    RECT client{};
    GetClientRect(m_hwnd, &client);
    Ui::Paint(ps.dc(), client, m_fonts, [&](Canvas& c) {
        c.Clear(Graphics::Get().Surface(Color::Card));
        Measure(&c);
        if (m_lines.empty()) {
            c.Text(Text::Get(IDS_LOG_EMPTY), ToF(client), Font::Caption, Color::Text3, Align::Center);
            return;
        }
        const auto& f = m_fonts;
        const float right = static_cast<float>(client.right) - f.F(14);
        float y = f.F(6) - m_scroll.offset;
        const bool focused = GetFocus() == m_hwnd;
        c.PushClip(ToF(client));
        for (std::size_t i = 0; i < m_lines.size(); ++i) {
            const Line& l = m_lines[i];
            if (y + l.height >= 0 && y <= static_cast<float>(client.bottom)) {
                if (focused && static_cast<std::ptrdiff_t>(i) == m_cursor) c.Fill({f.F(4), y, right + f.F(4), y + l.height}, Color::Selected, f.F(4));
                const D2D1_COLOR_F color = l.level == Level::Error     ? Color::Critical
                                           : l.level == Level::Warning ? Color::Caution
                                           : l.level == Level::Success ? Color::Success
                                                                       : Color::Text2;
                c.Text(l.time, {f.F(10), y, f.F(70), y + f.F(17)}, Font::Mono, Color::Text3);
                c.Paragraph(l.text, {f.F(70), y + f.F(1), right, y + l.height}, Font::Mono, color);
            }
            y += l.height;
        }
        c.PopClip();
        m_scroll.Draw(c, client);
    });
}

LRESULT LogView::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
    RECT client{};
    GetClientRect(m_hwnd, &client);
    auto changed = [&] {
        m_follow = m_scroll.offset >= m_scroll.Max() - 1;
        InvalidateRect(m_hwnd, nullptr, FALSE);
    };
    if (LRESULT result = 0; m_access.Handle(message, wParam, lParam, result)) return result;
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        Paint();
        return 0;
    case WM_SIZE:
        InvalidateRect(m_hwnd, nullptr, FALSE);
        return 0;
    case WM_SETFOCUS:
        if (m_cursor < 0 && !m_lines.empty()) m_cursor = static_cast<std::ptrdiff_t>(m_lines.size()) - 1;  // the newest line
        InvalidateRect(m_hwnd, nullptr, FALSE);  // UI Automation asks which line has the focus itself
        return 0;
    case WM_KILLFOCUS:
        InvalidateRect(m_hwnd, nullptr, FALSE);
        return 0;
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;
    case WM_KEYDOWN: {
        if (wParam == 'C' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            CopyToClipboard(m_hwnd, Text());
            return 0;
        }
        const std::ptrdiff_t page = std::max<std::ptrdiff_t>(1, static_cast<std::ptrdiff_t>(m_scroll.view / m_fonts.F(17)) - 1);
        const std::ptrdiff_t last = static_cast<std::ptrdiff_t>(m_lines.size()) - 1;
        const std::ptrdiff_t at = m_cursor < 0 ? last : m_cursor;
        switch (wParam) {
        case VK_UP: MoveCursor(at - 1); break;
        case VK_DOWN: MoveCursor(at + 1); break;
        case VK_PRIOR: MoveCursor(at - page); break;
        case VK_NEXT: MoveCursor(at + page); break;
        case VK_HOME: MoveCursor(0); break;
        case VK_END: MoveCursor(last); break;
        default: return DefWindowProcW(m_hwnd, message, wParam, lParam);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(m_hwnd);
        const POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (m_scroll.MouseDown(p, client, m_fonts)) {
            SetCapture(m_hwnd);
            changed();
        } else if (const std::ptrdiff_t line = LineAt(static_cast<float>(p.y)); line >= 0) {
            MoveCursor(line);
        }
        return 0;
    }
    case WM_DESTROY:
        m_access.Detach();
        return 0;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, m_hwnd, 0};
        TrackMouseEvent(&tme);
        if (m_scroll.MouseMove({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}, client, m_fonts)) changed();
        return 0;
    }
    case WM_MOUSELEAVE:
        if (m_scroll.hot) {
            m_scroll.hot = false;
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (m_scroll.dragging) {
            m_scroll.dragging = false;
            ReleaseCapture();
            changed();
        }
        return 0;
    case WM_CAPTURECHANGED:
        m_scroll.dragging = false;
        return 0;
    case WM_MOUSEWHEEL:
        if (m_scroll.Wheel(GET_WHEEL_DELTA_WPARAM(wParam), WheelStep(m_fonts, m_fonts.F(17)))) changed();
        return 0;
    }
    return DefWindowProcW(m_hwnd, message, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Clipboard
// ---------------------------------------------------------------------------
bool CopyToClipboard(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return false;
    const ScopeExit close([] { CloseClipboard(); });
    EmptyClipboard();
    const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    struct GlobalFreer {
        void operator()(void* h) const noexcept { GlobalFree(h); }
    };
    std::unique_ptr<void, GlobalFreer> memory(GlobalAlloc(GMEM_MOVEABLE, bytes));
    if (!memory) return false;
    if (void* p = GlobalLock(memory.get())) {
        std::memcpy(p, text.c_str(), bytes);
        GlobalUnlock(memory.get());
    } else {
        return false;
    }
    if (!SetClipboardData(CF_UNICODETEXT, memory.get())) return false;
    memory.release();  // owned by the clipboard now
    return true;
}

}  // namespace WN::Ui
