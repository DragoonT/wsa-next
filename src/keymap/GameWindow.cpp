// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "keymap/GameWindow.h"
#include "bluetooth/Log.h"
#include "host/LastWindow.h"
#include <iterator>

namespace WN::Keymap {
namespace {

// Rows of the client area above Android's part (WsaClient's caption); nullopt when the window
// does not answer (hung, or gone).
std::optional<int> CaptionHeight(HWND window, const RECT& client) {
    const int x = client.left + (client.right - client.left) / 2;  // clear of the caption buttons
    const auto isClient = [&](int row) -> std::optional<bool> {
        DWORD_PTR hit = 0;
        if (!SendMessageTimeoutW(window, WM_NCHITTEST, 0, MAKELPARAM(x, client.top + row), SMTO_ABORTIFHUNG, 250, &hit))
            return std::nullopt;
        return hit == HTCLIENT;
    };
    // Rows hit-test as the frame's top edge, then the caption, then client to the bottom: the
    // first client row, looked for in the upper half (a caption is never taller).
    int low = 0, high = (client.bottom - client.top) / 2;
    const auto top = isClient(low);
    if (!top) return std::nullopt;
    if (*top) return 0;
    const auto middle = isClient(high);
    if (!middle) return std::nullopt;
    if (!*middle) return 0;  // nothing that looks like a caption: take the whole client area
    while (high - low > 1) {  // low is not client, high is
        const int row = low + (high - low) / 2;
        const auto at = isClient(row);
        if (!at) return std::nullopt;
        (*at ? high : low) = row;
    }
    return high;
}

}  // namespace

bool GameWindow::operator==(const GameWindow& other) const noexcept {
    return window == other.window && package == other.package && EqualRect(&content, &other.content) &&
           EqualRect(&client, &other.client) && EqualRect(&monitor, &other.monitor) && dpi == other.dpi;
}

std::optional<GameWindow> DescribeGameWindow(HWND window, const GameWindow* previous) {
    if (!window || IsIconic(window) || !Host::AndroidWindow(window)) return std::nullopt;
    GameWindow game;
    game.window = window;
    wchar_t name[256];
    const int length = GetClassNameW(window, name, static_cast<int>(std::size(name)));
    game.package.assign(name, static_cast<std::size_t>(length > 0 ? length : 0));
    POINT origin{};
    if (!GetClientRect(window, &game.client) || !ClientToScreen(window, &origin)) return std::nullopt;
    OffsetRect(&game.client, origin.x, origin.y);
    if (IsRectEmpty(&game.client)) return std::nullopt;
    game.dpi = GetDpiForWindow(window);
    MONITORINFO monitor{sizeof monitor};
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return std::nullopt;
    game.monitor = monitor.rcMonitor;

    game.content = game.client;
    const auto width = [](const RECT& r) { return r.right - r.left; };
    const auto height = [](const RECT& r) { return r.bottom - r.top; };
    if (previous && previous->window == window && previous->dpi == game.dpi && width(previous->client) == width(game.client) &&
        height(previous->client) == height(game.client)) {
        game.content.top += previous->content.top - previous->client.top;  // only moved
    } else {
        const auto caption = CaptionHeight(window, game.client);
        if (!caption) return std::nullopt;
        game.content.top += *caption;
    }
    return game;
}

namespace {

// The watch's state: WinEvent callbacks come on the watch's thread, through its messages.
struct Watch {
    std::optional<GameWindow> current;
    HWINEVENTHOOK moves = nullptr;  // location changes in the game window's process only
    DWORD movesProcess = 0;
    bool pending = false;  // a refresh is posted
};
thread_local Watch* t_watch = nullptr;

void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child, DWORD, DWORD) {
    if (!t_watch) return;
    if (event == EVENT_OBJECT_LOCATIONCHANGE &&
        (object != OBJID_WINDOW || child != CHILDID_SELF || !t_watch->current || window != t_watch->current->window))
        return;
    // A drag brings a burst of these: one refresh after everything queued so far.
    if (t_watch->pending) return;
    t_watch->pending = true;
    PostThreadMessageW(GetCurrentThreadId(), WM_APP, 0, 0);
}

void FollowMoves(Watch& watch, HWND window) {
    DWORD process = 0;
    if (window) GetWindowThreadProcessId(window, &process);
    if (process == watch.movesProcess) return;
    if (watch.moves) UnhookWinEvent(watch.moves);
    watch.moves = process ? SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, OnWinEvent, process,
                                            0, WINEVENT_OUTOFCONTEXT)
                          : nullptr;
    watch.movesProcess = watch.moves ? process : 0;
}

}  // namespace

void RunGameWindowWatch(std::stop_token stop, const std::function<void(const std::optional<GameWindow>&)>& changed) {
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // this thread's queue, before anyone posts to it
    const DWORD thread = GetCurrentThreadId();
    std::stop_callback quit(stop, [thread] { PostThreadMessageW(thread, WM_QUIT, 0, 0); });
    // Physical pixels, whatever the process's awareness: Android's display pixels.
    const DPI_AWARENESS_CONTEXT awareness = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Watch watch;
    t_watch = &watch;
    const HWINEVENTHOOK foreground = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnWinEvent, 0, 0,
                                                     WINEVENT_OUTOFCONTEXT);
    const HWINEVENTHOOK minimize = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, OnWinEvent, 0, 0,
                                                   WINEVENT_OUTOFCONTEXT);
    if (!foreground || !minimize) {
        Bt::Log("keymapper: cannot follow the foreground window (error {})", GetLastError());
    } else {
        const auto refresh = [&](bool first) {
            auto now = DescribeGameWindow(GetForegroundWindow(), watch.current ? &*watch.current : nullptr);
            FollowMoves(watch, now ? now->window : nullptr);
            if (!first && now == watch.current) return;
            watch.current = std::move(now);
            changed(watch.current);  // the first time also when there is no game window
        };
        refresh(true);
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_APP && msg.hwnd == nullptr) {
                watch.pending = false;
                refresh(false);
                continue;
            }
            DispatchMessageW(&msg);
        }
    }
    FollowMoves(watch, nullptr);
    if (minimize) UnhookWinEvent(minimize);
    if (foreground) UnhookWinEvent(foreground);
    t_watch = nullptr;
    if (awareness) SetThreadDpiAwarenessContext(awareness);
}

}  // namespace WN::Keymap
