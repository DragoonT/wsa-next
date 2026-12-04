// WSA-Next © 2026 Marek Wesołowski - wesmar
// The keymapper's game window: the Android app's window in the foreground and the part of it that
// is Android's.
//
// WSA gives every monitor an Android display of its own, which covers it one to one: Android's
// display pixels are the monitor's physical pixels from its top left corner (an app whose client
// area starts at 291,161 on the primary monitor draws at 291,206 in Android, below WsaClient's
// 45-pixel caption at 144 DPI; one at 2411,300 on a second monitor that starts at 1920,0 draws at
// 491,345 on display 2). WsaClient moves the app's task to the display of the monitor its window
// is on; the touchscreen follows (TouchLink::SetTarget). WsaClient draws that caption itself,
// inside the client area; Android's part starts at the first row that hit-tests as client, which
// is asked of the window (WM_NCHITTEST), not assumed: its height depends on DPI, on whether the
// window is maximized, and is 0 in full screen.
#pragma once
#include <Windows.h>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>

namespace WN::Keymap {

struct GameWindow {
    HWND window = nullptr;
    std::wstring package;  // the window's class
    RECT content{};        // Android's part, in physical screen pixels (less monitor's corner = Android's)
    RECT client{};         // the whole client area, the same way
    // The monitor the window is on, the same way: WSA gives every monitor an Android display of
    // its own (WsaTaskManager moves the task between them), the size of the monitor in pixels.
    RECT monitor{};
    unsigned dpi = 96;

    bool operator==(const GameWindow& other) const noexcept;
};

// `window` as a game window, if it is an Android app's window that is not minimized. `previous`
// (the same window a moment ago) spares asking for the caption again while only the position changed.
std::optional<GameWindow> DescribeGameWindow(HWND window, const GameWindow* previous = nullptr);

// Follows the foreground window on the calling thread until `stop` (WinEvent notifications, no
// polling): `changed` runs on that thread first with the window in the foreground now, then each
// time another one comes to the foreground or the game window is moved, resized, minimized or
// restored (std::nullopt: no Android app in the foreground).
void RunGameWindowWatch(std::stop_token stop, const std::function<void(const std::optional<GameWindow>&)>& changed);

}  // namespace WN::Keymap
