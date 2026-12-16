// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "keymap/GameWindow.h"
#include "bluetooth/Log.h"
#include "host/LastWindow.h"
#include <algorithm>
#include <iterator>

namespace WN::Keymap {

bool GameWindow::operator==(const GameWindow& other) const noexcept {
    return window == other.window && package == other.package && EqualRect(&content, &other.content) &&
           EqualRect(&client, &other.client) && EqualRect(&monitor, &other.monitor) && dpi == other.dpi;
}

namespace {

// `window` as a game window, if it is an Android app's window that is not minimized; its content
// is the whole client area, the caption is the watch's to take away.
std::optional<GameWindow> Describe(HWND window) {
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
    return game;
}

// WsaClient's caption over one window at one size and DPI: its rows at the top of the client area.
struct Caption {
    HWND window = nullptr;
    int width = 0, height = 0;
    unsigned dpi = 0;
    int rows = 0;

    [[nodiscard]] bool Of(const GameWindow& game) const noexcept {
        return window == game.window && dpi == game.dpi && width == game.client.right - game.client.left &&
               height == game.client.bottom - game.client.top;
    }
};

// The caption is measured by asking the window which rows hit-test as client (WM_NCHITTEST): the
// frame's top edge, then the caption, then client to the bottom, so the first client row is looked
// for in the upper half (a caption is never taller), some ten questions. They go out one at a time
// with SendMessageCallbackW and the answers come back through this thread's messages: the thread
// never waits for WsaClient. It also serves the keymapper's low-level hooks, which Windows removes
// without a word when they do not answer in time, and a busy WsaClient used to make a measurement
// that waited give the game up, the keyboard unhooked until the window moved again (#177).
struct Measure {
    enum class Step { Top, Middle, Search };
    Caption of;              // what is measured (rows unused)
    ULONG_PTR id = 0;        // the questions' tag: answers to an older measurement are dropped
    Step step = Step::Top;
    int low = 0, high = 0;   // the search: low is not client, high is
    int row = 0;             // the row asked now
    ULONGLONG started = 0;   // for the log, when WsaClient was slow
    bool running = false;
};

// The watch's state: WinEvent callbacks and the caption's answers come on the watch's thread,
// through its messages.
struct Watch {
    std::optional<GameWindow> current;
    HWND front = nullptr;  // the foreground window, a game or not, as the last refresh saw it
    HWINEVENTHOOK moves = nullptr, visibility = nullptr, focus = nullptr;  // of WsaClient, while one of its windows is in front
    DWORD followed = 0;
    bool pending = false;  // a refresh is posted
    Caption caption;       // the last one measured
    Measure measure;
    ULONG_PTR lastId = 0;
};
thread_local Watch* t_watch = nullptr;

void QueueRefresh(Watch& watch) {
    // A drag brings a burst of notices: one refresh after everything queued so far.
    if (watch.pending) return;
    watch.pending = PostThreadMessageW(GetCurrentThreadId(), WM_APP, 0, 0) != FALSE;
}

void CALLBACK OnHit(HWND, UINT, ULONG_PTR id, LRESULT hit);

void Ask(Watch& watch, int row) {
    Measure& m = watch.measure;
    RECT client{};
    POINT origin{};
    if (!GetClientRect(m.of.window, &client) || !ClientToScreen(m.of.window, &origin) || client.right != m.of.width ||
        client.bottom != m.of.height) {
        m.running = false;  // gone, or resized: the refresh that follows the change measures anew
        return;
    }
    m.row = row;
    const int x = origin.x + client.right / 2;  // clear of the caption buttons
    if (!SendMessageCallbackW(m.of.window, WM_NCHITTEST, 0, MAKELPARAM(x, origin.y + row), OnHit, m.id)) m.running = false;
}

void Done(Watch& watch, int rows) {
    Measure& m = watch.measure;
    m.running = false;
    watch.caption = m.of;
    watch.caption.rows = rows;
    const ULONGLONG took = GetTickCount64() - m.started;
    if (took >= 250) Bt::Log("keymapper: WsaClient's window took {} ms to tell its caption ({} rows)", took, rows);
    QueueRefresh(watch);
}

void Answer(Watch& watch, bool client) {
    Measure& m = watch.measure;
    switch (m.step) {
    case Measure::Step::Top:  // client at the top: no caption at all (full screen)
        if (client) return Done(watch, 0);
        m.step = Measure::Step::Middle;
        return Ask(watch, m.high);
    case Measure::Step::Middle:  // not client half way down: nothing that looks like a caption, all of it is Android's
        if (!client) return Done(watch, 0);
        m.step = Measure::Step::Search;
        break;
    case Measure::Step::Search:
        (client ? m.high : m.low) = m.row;
        break;
    }
    if (m.high - m.low <= 1) return Done(watch, m.high);
    Ask(watch, m.low + (m.high - m.low) / 2);
}

void CALLBACK OnHit(HWND, UINT, ULONG_PTR id, LRESULT hit) {
    if (!t_watch || !t_watch->measure.running || id != t_watch->measure.id) return;
    Answer(*t_watch, hit == HTCLIENT);
}

void StartMeasure(Watch& watch, const GameWindow& game) {
    Measure& m = watch.measure;
    if (m.running && m.of.Of(game)) return;  // asked already, the answer is on its way
    const ULONGLONG now = GetTickCount64();
    if (m.running && now - m.started >= 250)
        Bt::Log("keymapper: WsaClient's window did not tell its caption in {} ms, asking again", now - m.started);
    m = {};
    m.of = {game.window, game.client.right - game.client.left, game.client.bottom - game.client.top, game.dpi, 0};
    m.id = ++watch.lastId;
    m.high = m.of.height / 2;
    m.started = now;
    m.running = true;
    Ask(watch, 0);
}

void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child, DWORD, DWORD) {
    if (!t_watch) return;
    // Of the foreground window only: its moves, and its showing. WsaClient can make an app's new
    // window the foreground one before it shows it, and that window, still hidden, was no game
    // until something else came to the front (#177).
    if ((event == EVENT_OBJECT_LOCATIONCHANGE || event == EVENT_OBJECT_SHOW || event == EVENT_OBJECT_HIDE) &&
        (object != OBJID_WINDOW || child != CHILDID_SELF || window != t_watch->front))
        return;
    if (event == EVENT_OBJECT_FOCUS && window != t_watch->front && GetAncestor(window, GA_ROOT) != t_watch->front) return;
    QueueRefresh(*t_watch);
}

// Moves and showing in WsaClient's process while one of its windows is in front, a game window
// or one that is about to be (hidden yet, or without its size).
void FollowFront(Watch& watch, HWND window) {
    DWORD process = 0;
    if (window && Host::OfWsaClient(window)) GetWindowThreadProcessId(window, &process);
    if (process == watch.followed) return;
    if (watch.moves) UnhookWinEvent(watch.moves);
    if (watch.visibility) UnhookWinEvent(watch.visibility);
    if (watch.focus) UnhookWinEvent(watch.focus);
    watch.moves = watch.visibility = watch.focus = nullptr;
    watch.followed = process;
    if (!process) return;
    watch.moves = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, OnWinEvent, process, 0,
                                  WINEVENT_OUTOFCONTEXT);
    watch.visibility = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE, nullptr, OnWinEvent, process, 0, WINEVENT_OUTOFCONTEXT);
    watch.focus = SetWinEventHook(EVENT_OBJECT_FOCUS, EVENT_OBJECT_FOCUS, nullptr, OnWinEvent, process, 0, WINEVENT_OUTOFCONTEXT);
    if (!watch.moves || !watch.visibility || !watch.focus)
        Bt::Log("keymapper: cannot follow all WsaClient window events (error {})", GetLastError());
}

}  // namespace

void RunGameWindowWatch(std::stop_token stop, const std::function<void(const std::optional<GameWindow>&)>& changed,
                        const std::function<void(const MSG&)>& posted) {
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
            watch.front = GetForegroundWindow();
            // Subscribe before checking visibility and size. Otherwise the window can be shown
            // after Describe rejects it but before the show callback is registered.
            FollowFront(watch, watch.front);
            auto now = Describe(watch.front);
            if (now) {
                if (watch.caption.Of(*now)) {
                    now->content.top += watch.caption.rows;
                } else {
                    // The game is in front already: until WsaClient tells, the caption is the one
                    // the window had before it was resized, or none.
                    if (watch.caption.window == now->window && watch.caption.dpi == now->dpi)
                        now->content.top += std::min(watch.caption.rows, static_cast<int>(now->client.bottom - now->client.top) / 2);
                    StartMeasure(watch, *now);
                }
            }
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
            if (!msg.hwnd && posted) posted(msg);
            DispatchMessageW(&msg);
        }
    }
    FollowFront(watch, nullptr);
    if (minimize) UnhookWinEvent(minimize);
    if (foreground) UnhookWinEvent(foreground);
    t_watch = nullptr;
    if (awareness) SetThreadDpiAwarenessContext(awareness);
}

std::optional<GameWindow> MeasureGameWindow(HWND window) {
    auto game = Describe(window);
    if (!game) return std::nullopt;
    const int height = game->client.bottom - game->client.top;
    const int x = game->client.left + (game->client.right - game->client.left) / 2;  // clear of the caption buttons
    // nullopt: no answer in time.
    const auto client = [&](int row) -> std::optional<bool> {
        DWORD_PTR hit = 0;
        if (!SendMessageTimeoutW(window, WM_NCHITTEST, 0, MAKELPARAM(x, game->client.top + row), SMTO_ABORTIFHUNG, 1000, &hit))
            return std::nullopt;
        return hit == HTCLIENT;
    };
    // As Measure: client at the top is full screen, not client half way down is no caption at all.
    int low = 0, high = height / 2;
    const auto first = client(0);
    if (!first) return std::nullopt;
    if (!*first) {
        const auto middle = client(high);
        if (!middle) return std::nullopt;
        if (!*middle) high = 0;
        while (high - low > 1) {
            const int row = low + (high - low) / 2;
            const auto answer = client(row);
            if (!answer) return std::nullopt;
            (*answer ? high : low) = row;
        }
        game->content.top += high;
    }
    return game;
}

}  // namespace WN::Keymap
