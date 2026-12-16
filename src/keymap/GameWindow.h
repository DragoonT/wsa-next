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

// Follows the foreground window on the calling thread until `stop` (WinEvent notifications, no
// polling): `changed` runs on that thread first with the window in the foreground now, then each
// time another one comes to the foreground, the foreground window is shown (WsaClient can bring
// an app's new window to the front before it shows it), or the game window is moved, resized,
// minimized or restored (std::nullopt: no Android app in the foreground). The caption is asked without waiting
// for WsaClient: a window that has not told it yet is the game already, with the caption it had
// before it was resized (or none), and `changed` runs again once the answer comes.
void RunGameWindowWatch(std::stop_token stop, const std::function<void(const std::optional<GameWindow>&)>& changed,
                        const std::function<void(const MSG&)>& posted = {});

// `window` as a game window, its caption measured at once: the same questions as the watch asks,
// but waiting for each answer (at most a second). For a command, never for the watch's thread.
// The calling thread must be per-monitor DPI aware. nullopt: not an Android app's window, minimized,
// or WsaClient did not answer.
std::optional<GameWindow> MeasureGameWindow(HWND window);

}  // namespace WN::Keymap
