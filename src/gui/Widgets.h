// WSA-Next © 2026 Marek Wesołowski - wesmar
// Controls drawn with the Direct2D canvas: owner-drawn push buttons and the log view. All of them are real child windows, so Tab, focus and keyboard work as usual.
#pragma once
#include "gui/Accessibility.h"
#include "gui/Theme.h"
#include "support/Common.h"
#include <Windows.h>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace WN::Ui {

// ---------------------------------------------------------------------------
// Buttons (BS_OWNERDRAW, drawn from the parent's WM_DRAWITEM)
// ---------------------------------------------------------------------------
enum class ButtonKind { Standard, Accent, Combo, Expander, Icon };

struct ButtonLook {
    ButtonKind kind = ButtonKind::Standard;
    wchar_t icon = 0;        // Segoe Fluent Icons code point
    bool onCard = true;      // sits on a card layer (else directly on the window background)
    bool expanded = false;   // Expander
    std::wstring badge;      // Expander: small count next to the label
    std::optional<D2D1_COLOR_F> iconColor;  // override icon colour when enabled
    std::optional<D2D1_COLOR_F> glowColor;  // active glow tint + border when enabled
    std::optional<D2D1_COLOR_F> iconHotColor;  // icon colour under the mouse, pressed or focused
};

// Shared selection treatment for the apps panel and device picker.
void DrawListSelection(Canvas& c, D2D1_RECT_F box, bool selected, bool focused, bool hot, D2D1_COLOR_F accent);

HWND CreateButton(HWND parent, int id, const wchar_t* text);
void DrawButton(const DRAWITEMSTRUCT& dis, const Fonts& fonts, const ButtonLook& look);
// Screen readers: what a button says besides its text (a note, pressed or expanded), set by its owner.
void DescribeButton(HWND button, std::function<void(Access::Element&)> describe);
// The button's UI Automation side, for the events of what DescribeButton adds (element 0: the button).
[[nodiscard]] const Access::Window* ButtonAccessibility(HWND button);

// Common icon code points (Segoe Fluent Icons / Segoe MDL2 Assets).
namespace Icon {
inline constexpr wchar_t ChevronDown = 0xE70D, ChevronUp = 0xE70E, ChevronRight = 0xE76C;
inline constexpr wchar_t ArrowUp = 0xE74A, ArrowDown = 0xE74B, Delete = 0xE74D, Add = 0xE710;
inline constexpr wchar_t Play = 0xE768, Stop = 0xE71A, Pin = 0xE718, Download = 0xE896, Cancel = 0xE711;
inline constexpr wchar_t Folder = 0xE8B7, Check = 0xE73E, Refresh = 0xE72C, Power = 0xE7E8;
inline constexpr wchar_t Sync = 0xE895, Repair = 0xE90F, Rocket = 0xF3B3, OpenInNew = 0xE8A7, Undo = 0xE7A7;
inline constexpr wchar_t StatusOk = 0xE930, StatusWarn = 0xE7BA, StatusError = 0xEA39, Info = 0xE946;
inline constexpr wchar_t Bluetooth = 0xE702, Heart = 0xEB51, HeartFill = 0xEB52;
inline constexpr wchar_t AllApps = 0xE71D, Search = 0xE721, More = 0xE712, Close = 0xE8BB, Upload = 0xE898;
}  // namespace Icon

// ---------------------------------------------------------------------------
// Vertical scrolling shared by the list and the log.
// ---------------------------------------------------------------------------
struct Scroller {
    float offset = 0, content = 0, view = 0;
    bool dragging = false, hot = false;
    float grabY = 0, grabOffset = 0;

    [[nodiscard]] float Max() const { return content > view ? content - view : 0; }
    [[nodiscard]] bool Visible() const { return content > view + 0.5f; }
    void Clamp();
    void ScrollTo(float y) { offset = y; Clamp(); }
    void EnsureVisible(float top, float bottom);
    [[nodiscard]] D2D1_RECT_F Track(const RECT& client, const Fonts& f) const;
    [[nodiscard]] D2D1_RECT_F Thumb(const RECT& client, const Fonts& f) const;
    void Draw(Canvas& c, const RECT& client) const;
    bool MouseDown(POINT p, const RECT& client, const Fonts& f);  // true = handled (capture)
    bool MouseMove(POINT p, const RECT& client, const Fonts& f);  // true = offset changed
    bool Wheel(int delta, float step);                              // true = offset changed
};

// ---------------------------------------------------------------------------
// Log view: timestamped, coloured, wrapped lines. Ctrl+C / context menu copy the whole log.
// The keyboard moves a line cursor (marked while the log has the focus); screen readers read the
// line under it, and a new line as it arrives while the cursor is on the last one.
// ---------------------------------------------------------------------------
class LogView : private Access::Content {
public:
    explicit LogView(const Fonts& fonts) : m_fonts(fonts) {}
    LogView(const LogView&) = delete;
    LogView& operator=(const LogView&) = delete;

    HWND Create(HWND parent, int id);
    [[nodiscard]] HWND hwnd() const noexcept { return m_hwnd; }

    void Append(Level level, std::wstring text);
    void Clear();
    [[nodiscard]] std::wstring Text() const;
    [[nodiscard]] std::size_t Count() const noexcept { return m_lines.size(); }
    void Relayout();  // DPI or language changed

private:
    struct Line {
        std::wstring time, text;
        Level level;
        float height = 0;  // cached for m_measuredWidth
    };
    static LRESULT CALLBACK Proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(UINT, WPARAM, LPARAM);
    void Measure(Canvas* c);
    void Paint();
    [[nodiscard]] float LineHeight(const Line& line) const;
    [[nodiscard]] float LineTop(std::size_t index) const;  // in the scrolled content
    [[nodiscard]] std::ptrdiff_t LineAt(float y) const;    // client y, -1: none
    void MoveCursor(std::ptrdiff_t to);                     // a line (clamped), shown and read out

    // Screen readers: the log is a list of its lines.
    void AccessRoot(Access::Element& root) override;
    void AccessElements(std::vector<Access::Element>& out) override;
    int AccessFocus() override;
    void AccessAction(int id, Access::Action action, const std::wstring& value) override;

    const Fonts& m_fonts;
    HWND m_hwnd = nullptr;
    std::vector<Line> m_lines;
    float m_measuredWidth = -1;
    bool m_follow = true;  // stay at the bottom while new lines arrive
    Scroller m_scroll;
    std::ptrdiff_t m_cursor = -1;  // the line under the keyboard cursor
    int m_firstId = 2;             // screen readers' id of m_lines[0] (1: the "empty" text)
    Access::Window m_access;
};

// Copies text to the clipboard (CF_UNICODETEXT).
bool CopyToClipboard(HWND owner, const std::wstring& text);

// How far one wheel notch scrolls a list of rows `rowHeight` high (Windows' "lines per notch").
[[nodiscard]] float WheelStep(const Fonts& f, float rowHeight);

}  // namespace WN::Ui
