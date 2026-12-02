// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "gui/Tooltip.h"
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace WN::Ui {
namespace {

constexpr wchar_t kClass[] = L"WSANext.Tooltip";
constexpr float kPadX = 8, kPadY = 5, kMaxWidth = 440, kGap = 3;  // DIP

bool Contains(const D2D1_RECT_F& r, POINT p) {
    const float x = static_cast<float>(p.x), y = static_cast<float>(p.y);
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

}  // namespace

Tooltip::~Tooltip() {
    if (m_hwnd) DestroyWindow(m_hwnd);
}

LRESULT CALLBACK Tooltip::Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<Tooltip*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_NCCREATE:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams));
        break;
    case WM_NCHITTEST:
        return HTTRANSPARENT;  // the pointer goes on to the window below it
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        if (self) {
            PaintScope ps(hwnd);
            RECT client{};
            GetClientRect(hwnd, &client);
            const Fonts& f = self->m_fonts;
            Ui::Paint(ps.dc(), client, f, [&](Canvas& c) {
                c.Clear(Color::Flyout);
                if (self->m_ownBorder) c.Stroke({0, 0, static_cast<float>(client.right), static_cast<float>(client.bottom)}, Color::FlyoutStroke);
                c.Paragraph(self->m_text, {f.F(kPadX), f.F(kPadY), static_cast<float>(client.right) - f.F(kPadX), static_cast<float>(client.bottom)},
                            Font::Caption, Color::Text2);
            });
            return 0;
        }
        break;
    case WM_NCDESTROY:
        if (self) self->m_hwnd = nullptr;  // destroyed with the window that owns it
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

const CutText* Tooltip::At(POINT p) const {
    for (const CutText& cut : m_cut)
        if (Contains(cut.rect, p)) return &cut;
    return nullptr;
}

void Tooltip::Handle(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_MOUSEMOVE: {
        const CutText* cut = At({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        const bool showing = m_hwnd && IsWindowVisible(m_hwnd);
        if (showing && cut && cut->text == m_text && cut->rect.left == m_from.left && cut->rect.top == m_from.top) return;  // still on it
        Hide();
        if (!cut) return;
        // Windows posts WM_MOUSEHOVER once the pointer rests (its hover time, its hover rectangle),
        // and WM_MOUSELEAVE once it leaves the window.
        TRACKMOUSEEVENT track{sizeof track, TME_HOVER | TME_LEAVE, window, HOVER_DEFAULT};
        TrackMouseEvent(&track);
        return;
    }
    case WM_MOUSEHOVER:
        if (const CutText* cut = At({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)})) Show(window, *cut);
        return;
    case WM_MOUSELEAVE:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_MOUSEWHEEL:
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_SIZE:
    case WM_CANCELMODE:
    case WM_DESTROY:
        Hide();
        return;
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE) Hide();
        return;
    default:
        return;
    }
}

void Tooltip::Hide() {
    if (m_hwnd && IsWindowVisible(m_hwnd)) ShowWindow(m_hwnd, SW_HIDE);
}

void Tooltip::Show(HWND window, const CutText& cut) {
    const Fonts& f = m_fonts;
    if (!m_hwnd) {
        WNDCLASSEXW wc{sizeof wc};
        if (!GetClassInfoExW(GetModuleHandleW(nullptr), kClass, &wc)) {
            wc.style = CS_DROPSHADOW;
            wc.lpfnWndProc = Proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = kClass;
            RegisterClassExW(&wc);
        }
        m_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, kClass, L"", WS_POPUP, 0, 0, 1, 1,
                                 GetAncestor(window, GA_ROOT), nullptr, GetModuleHandleW(nullptr), this);
        if (!m_hwnd) return;
        const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUNDSMALL;
        DwmSetWindowAttribute(m_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof corner);
    }
    const COLORREF border = ToColorRef(Color::FlyoutStroke);  // the theme may have changed since
    m_ownBorder = FAILED(DwmSetWindowAttribute(m_hwnd, DWMWA_BORDER_COLOR, &border, sizeof border));  // Windows 11 only
    m_text = cut.text;
    m_from = cut.rect;

    // As wide as the text, up to kMaxWidth (longer text wraps); its text starts where the cut one does.
    const float padX = f.F(kPadX), padY = f.F(kPadY);
    const float textWidth = std::min(std::ceil(TextWidth(f, Font::Caption, m_text)) + 1, f.F(kMaxWidth) - 2 * padX);
    const float textHeight = std::ceil(TextHeight(f, Font::Caption, m_text, textWidth));
    const int width = static_cast<int>(std::lround(textWidth + 2 * padX)), height = static_cast<int>(std::lround(textHeight + 2 * padY));
    POINT below{static_cast<LONG>(std::lround(cut.rect.left - padX)), static_cast<LONG>(std::lround(cut.rect.bottom + f.F(kGap)))};
    POINT above{below.x, static_cast<LONG>(std::lround(cut.rect.top - f.F(kGap)))};
    ClientToScreen(window, &below);
    ClientToScreen(window, &above);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromPoint(below, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& work = mi.rcWork;
    const LONG x = std::max(work.left, std::min<LONG>(below.x, work.right - width));
    const LONG y = below.y + height <= work.bottom ? below.y : std::max(work.top, above.y - height);  // under the text, or over it at the screen's foot
    SetWindowPos(m_hwnd, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

}  // namespace WN::Ui
