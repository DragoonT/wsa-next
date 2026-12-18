// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include "host/LastWindow.h"
#include "bluetooth/Log.h"
#include "install/Package.h"
#include "support/Handle.h"
#include <cwctype>
#include <iterator>
#include <set>
#include <string_view>

namespace WN::Host {
namespace {

// An Android app's window class: its package name, letters, digits and _ in two or more parts.
bool PackageLike(std::wstring_view name) {
    if (name.empty() || !std::iswalpha(name.front()) || name.back() == L'.') return false;
    bool dot = false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const wchar_t c = name[i];
        if (c == L'.') {
            if (name[i - 1] == L'.') return false;
            dot = true;
        } else if (!(std::iswalnum(c) || c == L'_') || c > 0x7F) {
            return false;
        }
    }
    return dot;
}

}  // namespace

bool OfWsaClient(HWND window) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    const KernelHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) return false;
    wchar_t image[MAX_PATH * 4];
    DWORD size = static_cast<DWORD>(std::size(image));
    if (!QueryFullProcessImageNameW(process.get(), 0, image, &size)) return false;
    const std::wstring_view path(image, size);
    const std::wstring_view name = path.substr(path.find_last_of(L'\\') + 1);
    return name.size() == 13 && _wcsnicmp(name.data(), L"WsaClient.exe", 13) == 0;
}

bool AndroidWindow(HWND window) {
    if (!window || !IsWindowVisible(window) || GetAncestor(window, GA_PARENT) != GetDesktopWindow()) return false;
    wchar_t name[256];
    const int length = GetClassNameW(window, name, static_cast<int>(std::size(name)));
    return length > 0 && PackageLike(std::wstring_view(name, static_cast<std::size_t>(length))) && OfWsaClient(window);
}

namespace {

// The watch's state: WinEvent callbacks come on this thread, through its messages.
struct Watch {
    std::set<HWND> windows;  // Android windows shown now
    bool lastClosed = false;
};
thread_local Watch* t_watch = nullptr;

void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child, DWORD, DWORD) {
    if (!t_watch || !window || object != OBJID_WINDOW || child != CHILDID_SELF) return;
    if (event == EVENT_OBJECT_SHOW) {
        if (AndroidWindow(window)) t_watch->windows.insert(window);
    } else if (t_watch->windows.erase(window) && t_watch->windows.empty()) {  // hidden or destroyed
        t_watch->lastClosed = true;
        // This callback runs inside GetMessage, which then goes on waiting: wake the loop.
        PostThreadMessageW(GetCurrentThreadId(), WM_APP, 0, 0);
    }
}

std::set<HWND> AndroidWindowsNow() {
    std::set<HWND> found;
    EnumWindows(
        [](HWND window, LPARAM param) -> BOOL {
            if (AndroidWindow(window)) reinterpret_cast<std::set<HWND>*>(param)->insert(window);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

}  // namespace

void RunLastWindowWatch(std::stop_token stop) {
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // this thread's queue, before anyone posts to it
    const DWORD thread = GetCurrentThreadId();
    std::stop_callback quit(stop, [thread] { PostThreadMessageW(thread, WM_QUIT, 0, 0); });
    Watch watch;
    t_watch = &watch;
    const HWINEVENTHOOK hook = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, nullptr, OnWinEvent, 0, 0,
                                               WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!hook) {
        Bt::Log("host: cannot follow Android's windows (error {}): WSA is not stopped with the last one", GetLastError());
        t_watch = nullptr;
        return;
    }
    watch.windows = AndroidWindowsNow();
    Bt::Log("host: WSA stops when the last Android window closes ({} open now)", watch.windows.size());
    // Handles what is queued; false once the thread is asked to end.
    const auto drain = [&msg] {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return false;
            DispatchMessageW(&msg);
        }
        return true;
    };
    bool running = true;
    while (running && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        DispatchMessageW(&msg);
        if (!watch.lastClosed) continue;
        watch.lastClosed = false;
        // The notices come after the fact: an app that swapped one window for another may already
        // show the new one, its notice still queued. What is on screen decides.
        running = drain();
        if (!running) break;
        watch.windows = AndroidWindowsNow();
        if (!watch.windows.empty()) continue;
        Bt::Log("host: the last Android window closed - stopping WSA");
        // Up to half a minute; the notices wait in the queue. How it ended goes to the log: a virtual
        // machine that does not end after Android shut down keeps its memory until Windows restarts,
        // and the next start of an app runs into it (#238).
        switch (Install::Stop()) {
            case Guest::VmStop::ShutDown: Bt::Log("host: WSA shut down"); break;
            case Guest::VmStop::Terminated: Bt::Log("host: WSA did not shut down in time and was stopped at once"); break;
            case Guest::VmStop::NotRunning: Bt::Log("host: WSA was not running any more"); break;
            case Guest::VmStop::Failed: Bt::Log("host: WSA could not be stopped - its virtual machine still runs"); break;
        }
    }
    UnhookWinEvent(hook);
    t_watch = nullptr;
}

}  // namespace WN::Host
