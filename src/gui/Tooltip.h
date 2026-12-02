// WSA-Next © 2026 Marek Wesołowski - wesmar
// Text a window draws cut short ("…") shows whole in a quiet tooltip: when the pointer rests on it
// for Windows' hover time, the full text appears just under it - small, in the colours of the
// menus, never taking the keyboard or a click. Canvas::Text reports what it shortens while the
// window paints (Canvas::CollectCut); the window hands its mouse messages to Handle.
#pragma once
#include "gui/Theme.h"
#include <Windows.h>
#include <string>
#include <vector>

namespace WN::Ui {

class Tooltip {
public:
    explicit Tooltip(const Fonts& fonts) : m_fonts(fonts) {}
    ~Tooltip();
    Tooltip(const Tooltip&) = delete;
    Tooltip& operator=(const Tooltip&) = delete;

    // What the window drew cut short: cleared, then filled by Canvas::CollectCut while it paints.
    [[nodiscard]] std::vector<CutText>& Cut() noexcept { return m_cut; }
    // The window's messages: pointer moves, rests and leaves; clicks, the wheel, keys and size
    // changes hide the tooltip. It never handles a message for the window.
    void Handle(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    void Hide();

private:
    static LRESULT CALLBACK Proc(HWND, UINT, WPARAM, LPARAM);
    [[nodiscard]] const CutText* At(POINT p) const;
    void Show(HWND window, const CutText& cut);

    const Fonts& m_fonts;
    std::vector<CutText> m_cut;
    HWND m_hwnd = nullptr;  // the popup, made on first use
    std::wstring m_text;    // what it shows
    D2D1_RECT_F m_from{};   // where that text is cut short in the window
    bool m_ownBorder = false;  // DWM draws no border (Windows 10): the popup draws its own
};

}  // namespace WN::Ui
