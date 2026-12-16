// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include "host/MemoryReturn.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "host/LastWindow.h"
#include "support/Handle.h"
#include <cstdint>
#include <cstdlib>
#include <set>
#include <string>
#include <string_view>
#include <thread>

namespace WN::Host {
namespace {

// Must match device/wsa/wsa_x86_64/elevate/protocol.h.
constexpr std::uint32_t kMemoryPort = 0x57534D52;  // "WSMR"
constexpr char kReturn = 'R';
constexpr char kReturned = 'O';

bool ReadAll(SOCKET socket, char* data, int size) {
    while (size > 0) {
        const int n = ::recv(socket, data, size, 0);
        if (n <= 0) return false;
        data += n;
        size -= n;
    }
    return true;
}

// One of Android's answers - status, uint16 length, text - into the log; false when the connection
// ended.
bool LogAnswer(SOCKET socket) {
    char head[3];
    if (!ReadAll(socket, head, 3)) return false;
    std::string text(static_cast<std::size_t>(static_cast<unsigned char>(head[1]) | static_cast<unsigned char>(head[2]) << 8), '\0');
    if (!text.empty() && !ReadAll(socket, text.data(), static_cast<int>(text.size()))) return false;
    if (head[0] != kReturned) {
        Bt::Log("memory: Android could not free its cache: {}", text);
        return true;
    }
    // "name=<kB>\n" lines.
    const auto megabytes = [&text](std::string_view name) -> long long {
        const std::size_t at = text.find(std::string(name) + "=");
        return at == std::string::npos ? -1 : std::strtoll(text.c_str() + at + name.size() + 1, nullptr, 10) / 1024;
    };
    Bt::Log("memory: Android freed its file cache and compacted its memory ({} MB free before, {} MB after); Windows takes the free memory back",
            megabytes("free_kb_before"), megabytes("free_kb_after"));
    return true;
}

// The watch's state: WinEvent callbacks come on its thread, through its messages.
struct Watch {
    std::set<HWND> shown;  // Android windows on the screen: shown and not minimized
    bool emptied = false;
};
thread_local Watch* t_watch = nullptr;

void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child, DWORD, DWORD) {
    if (!t_watch || !window || object != OBJID_WINDOW || child != CHILDID_SELF) return;
    if (event == EVENT_OBJECT_SHOW || event == EVENT_SYSTEM_MINIMIZEEND) {
        // A window being restored may still count as minimized when this comes.
        if (AndroidWindow(window) && (event == EVENT_SYSTEM_MINIMIZEEND || !IsIconic(window))) t_watch->shown.insert(window);
    } else if (t_watch->shown.erase(window) && t_watch->shown.empty()) {  // hidden, minimized or destroyed
        t_watch->emptied = true;
        // This callback runs inside GetMessage, which then goes on waiting: wake the loop.
        PostThreadMessageW(GetCurrentThreadId(), WM_APP, 0, 0);
    }
}

std::set<HWND> AndroidWindowsOnScreen() {
    std::set<HWND> found;
    EnumWindows(
        [](HWND window, LPARAM param) -> BOOL {
            if (AndroidWindow(window) && !IsIconic(window)) reinterpret_cast<std::set<HWND>*>(param)->insert(window);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

// One connection per start of WSA: Android answers each request once its boot has ended (requests
// that queue up get one answer). Requests go out from their own thread; this one reads the answers
// until the connection ends (WSA stopped, or a stop shut the socket down).
void Session(SOCKET socket, HANDLE wanted) {
    ResetEvent(wanted);  // windows that went away before this start of WSA
    const KernelHandle ended(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::jthread requests([socket, wanted, ended = ended.get()] {
        const HANDLE events[] = {ended, wanted};
        while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
            if (::send(socket, &kReturn, 1, 0) != 1) return;
    });
    while (LogAnswer(socket)) {
    }
    SetEvent(ended.get());
}

}  // namespace

void RunMemoryReturn(std::stop_token stop) {
    const KernelHandle wanted(CreateEventW(nullptr, FALSE, FALSE, nullptr));  // no Android window left on the screen
    std::jthread link([stop, wanted = wanted.get()] {
        Guest::Serve(
            kMemoryPort, "Android memory", [wanted](std::uintptr_t socket, std::stop_token) { Session(static_cast<SOCKET>(socket), wanted); },
            stop);
    });

    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // this thread's queue, before anyone posts to it
    const DWORD thread = GetCurrentThreadId();
    std::stop_callback quit(stop, [thread] { PostThreadMessageW(thread, WM_QUIT, 0, 0); });
    Watch watch;
    t_watch = &watch;
    const HWINEVENTHOOK shown = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, nullptr, OnWinEvent, 0, 0,
                                                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    const HWINEVENTHOOK minimized = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, OnWinEvent, 0, 0,
                                                    WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!shown || !minimized) Bt::Log("memory: cannot follow Android's windows (error {}): memory goes back only after a start", GetLastError());
    watch.shown = AndroidWindowsOnScreen();
    // Handles what is queued; false once the thread is asked to end.
    const auto drain = [&msg] {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return false;
            DispatchMessageW(&msg);
        }
        return true;
    };
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        DispatchMessageW(&msg);
        if (!watch.emptied) continue;
        watch.emptied = false;
        // The notices come after the fact: what is on screen decides (an app may have swapped one
        // window for another).
        if (!drain()) break;
        watch.shown = AndroidWindowsOnScreen();
        if (watch.shown.empty()) SetEvent(wanted.get());
    }
    if (shown) UnhookWinEvent(shown);
    if (minimized) UnhookWinEvent(minimized);
    t_watch = nullptr;
    link = {};  // the stop ended Serve's connection; joins
}

}  // namespace WN::Host
