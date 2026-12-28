// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include "host/AndroidLock.h"
#include "bluetooth/Log.h"
#include "host/DataSpace.h"
#include "host/Guest.h"
#include "install/Package.h"
#include "resources/resource.h"
#include "support/AndroidStart.h"
#include "support/Common.h"
#include "support/Config.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <atomic>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace WN::Host {
namespace {

// android/device/wsa/wsa_x86_64/elevate/protocol.h
constexpr char kUnlocked = 'U', kLocked = 'L', kPin = 'P', kPassword = 'W', kPattern = 'T', kVerify = 'V';
constexpr char kVerified = 'O', kWrong = 'X', kThrottled = 'R', kBooted = 'B', kBootComplete = 'C';
constexpr std::size_t kMaxCredential = 256;

constexpr UINT WM_ANDROID = WM_APP + 1;  // wParam: a byte from Android; lParam 1: the connection ended
enum : int { IdIcon = 100, IdText, IdInput, IdMessage };

// A dialog template built in memory: DLGTEMPLATE, then each DLGITEMTEMPLATE on a DWORD boundary.
class DialogTemplate {
public:
    DialogTemplate(DWORD style, DWORD exStyle, short cx, short cy, std::wstring_view title) {
        Dword(style | DS_SETFONT);
        Dword(exStyle);
        m_words.push_back(0);  // cdit, counted by Item
        for (const short v : {short{0}, short{0}, cx, cy}) m_words.push_back(static_cast<WORD>(v));
        m_words.push_back(0);  // no menu
        m_words.push_back(0);  // the dialog class
        String(title);
        m_words.push_back(9);  // points
        String(L"Segoe UI");
    }
    void Item(DWORD style, short x, short y, short cx, short cy, int id, WORD atom, std::wstring_view text) {
        if (m_words.size() % 2) m_words.push_back(0);
        Dword(style | WS_CHILD | WS_VISIBLE);
        Dword(0);
        for (const short v : {x, y, cx, cy}) m_words.push_back(static_cast<WORD>(v));
        m_words.push_back(static_cast<WORD>(id));
        m_words.push_back(0xFFFF);
        m_words.push_back(atom);
        String(text);
        m_words.push_back(0);  // no creation data
        ++m_words[4];
    }
    LPCDLGTEMPLATEW Get() const { return reinterpret_cast<LPCDLGTEMPLATEW>(m_words.data()); }

private:
    void Dword(DWORD v) {
        m_words.push_back(LOWORD(v));
        m_words.push_back(HIWORD(v));
    }
    void String(std::wstring_view text) {
        m_words.insert(m_words.end(), text.begin(), text.end());
        m_words.push_back(0);
    }
    std::vector<WORD> m_words;
};

constexpr WORD kButton = 0x0080, kEdit = 0x0081, kStatic = 0x0082;

// WsaClient ends a session whose Android sends no heartbeat for two minutes (LifetimeRedirector),
// and the heartbeat comes from Microsoft's SystemApp, which starts at the very end of the boot and
// only once the user is unlocked. A slow PC needs longer than that: Android was shut down seconds
// before it was ready, at every start (#181, #203, #225), and a locked Android waits for its user (#172).
// WsaClient's switch for a kernel debugger, HKCU\Software\Microsoft\WSA KGDBEnabled, makes it
// wait instead. It reads it when the time is up, and at a VM's start only to add a debug port
// that nothing waits on (that takes KGDBWaitEnabled too); a time it let pass starts again. So it is
// set from the VM's appearance until SystemApp is initialized or the VM ends, and only when nobody
// had set it.
// A marker in WSA-Next's key lets the next host take it away after a crash.
constexpr wchar_t kWsaClientKey[] = L"Software\\Microsoft\\WSA";
constexpr wchar_t kKgdbEnabled[] = L"KGDBEnabled";
constexpr wchar_t kHeartbeatHold[] = L"HeartbeatHold";  // in Config::kRegKey

class HeartbeatHold {
public:
    HeartbeatHold() {
        if (RegGetValueW(HKEY_CURRENT_USER, kWsaClientKey, kKgdbEnabled, RRF_RT_ANY, nullptr, nullptr, nullptr) != ERROR_FILE_NOT_FOUND)
            return;  // someone debugs Android's kernel: theirs
        Settings::WriteDword(kHeartbeatHold, 1);  // first, so that a crash in between is recovered
        const DWORD on = 1;
        const LSTATUS status = RegSetKeyValueW(HKEY_CURRENT_USER, kWsaClientKey, kKgdbEnabled, REG_DWORD, &on, sizeof on);
        if (status != ERROR_SUCCESS) {
            Bt::Log("android lock: WsaClient's heartbeat check could not be held ({})", status);
            Remove();
            return;
        }
        m_held = true;
    }
    HeartbeatHold(const HeartbeatHold&) = delete;
    HeartbeatHold& operator=(const HeartbeatHold&) = delete;
    ~HeartbeatHold() { Release(); }

    void Release() {
        if (m_held.exchange(false)) Remove();
    }
    // What a host that ended while holding it left behind.
    static void Recover() {
        if (Settings::Exists(kHeartbeatHold)) Remove();
    }

private:
    static void Remove() {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kWsaClientKey, kKgdbEnabled);
        RegDeleteKeyValueW(HKEY_CURRENT_USER, Config::kRegKey, kHeartbeatHold);
    }
    std::atomic<bool> m_held{false};
};

// An Android that never gets to the end of its boot is WsaClient's again after kLongestStartSeconds,
// or its window would say "Starting" forever. A locked one has no limit: it waits for its user.
class StartLimit {
public:
    explicit StartLimit(HeartbeatHold& hold) : m_timer(CreateThreadpoolTimer(&StartLimit::Passed, &hold, nullptr)) {
        ULARGE_INTEGER due{};
        due.QuadPart = static_cast<ULONGLONG>(-(static_cast<LONGLONG>(kLongestStartSeconds) * 10'000'000));  // relative, in 100 ns
        FILETIME time{due.LowPart, due.HighPart};
        if (m_timer) SetThreadpoolTimer(m_timer, &time, 0, 0);
    }
    StartLimit(const StartLimit&) = delete;
    StartLimit& operator=(const StartLimit&) = delete;
    ~StartLimit() {
        if (!m_timer) return;
        SetThreadpoolTimer(m_timer, nullptr, 0, 0);
        WaitForThreadpoolTimerCallbacks(m_timer, TRUE);
        CloseThreadpoolTimer(m_timer);
    }

private:
    static void CALLBACK Passed(PTP_CALLBACK_INSTANCE, void* hold, PTP_TIMER) {
        Bt::Log("android start: not finished after {} minutes, WsaClient checks its heartbeat again", kLongestStartSeconds / 60);
        static_cast<HeartbeatHold*>(hold)->Release();
    }
    PTP_TIMER m_timer = nullptr;
};

// Android's start for the window (support/AndroidStart.h), when this host saw it from the beginning.
void TellStart(StartStep step) {
    Settings::WriteDword(kStartStep, static_cast<DWORD>(step));
    NotifyHostChanged();
}

void StartReady() {
    const DWORD seconds = (static_cast<DWORD>(GetTickCount64()) - Settings::ReadDword(kStartBegan, 0)) / 1000;
    Bt::Log("android start: ready after {} s", seconds);
    if (seconds <= kLongestStartSeconds) Settings::WriteDword(kStartSeconds, seconds);
    TellStart(StartStep::Ready);
}

struct Prompt {
    SOCKET socket = INVALID_SOCKET;
    HeartbeatHold* hold = nullptr;
    std::atomic<HWND> window{nullptr};
    HICON big = nullptr, small = nullptr;
    std::thread reader;  // started with the window, so nothing Android sends is missed
};

bool SendAll(SOCKET socket, const char* data, std::size_t size) {
    for (std::size_t done = 0; done < size;) {
        const int n = ::send(socket, data + done, static_cast<int>(size - done), 0);
        if (n <= 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
}

bool ReceiveByte(SOCKET socket, char& byte) { return ::recv(socket, &byte, 1, 0) == 1; }

// Every byte Android sends goes to the window while it is open; the end of the connection too.
// SystemApp's start comes after the window, and ends the hold on WsaClient's heartbeat check.
void ReadAndroid(Prompt& prompt) {
    char byte = 0;
    while (ReceiveByte(prompt.socket, byte)) {
        if (byte == kBooted) {
            Bt::Log("android lock: SystemApp is initialized, WsaClient gets its heartbeat again");
            prompt.hold->Release();
            continue;
        }
        if (const HWND window = prompt.window.load()) PostMessageW(window, WM_ANDROID, static_cast<unsigned char>(byte), 0);
    }
    if (const HWND window = prompt.window.load()) PostMessageW(window, WM_ANDROID, 0, 1);
}

void SetMessage(HWND window, UINT id) { SetDlgItemTextW(window, IdMessage, id ? Text::Get(id).c_str() : L""); }

void Checking(HWND window, bool checking) {
    EnableWindow(GetDlgItem(window, IdInput), !checking);
    EnableWindow(GetDlgItem(window, IDOK), !checking);
    if (!checking) SetFocus(GetDlgItem(window, IdInput));
}

// Sends what the user typed for Android to check; nothing of it stays here.
void Verify(HWND window, Prompt& prompt) {
    const HWND input = GetDlgItem(window, IdInput);
    std::wstring typed(static_cast<std::size_t>(GetWindowTextLengthW(input)) + 1, L'\0');
    typed.resize(static_cast<std::size_t>(GetWindowTextW(input, typed.data(), static_cast<int>(typed.size()))));
    std::string credential = ToUtf8(typed);
    SecureZeroMemory(typed.data(), typed.size() * sizeof(wchar_t));
    if (credential.empty() || credential.size() > kMaxCredential) {
        SecureZeroMemory(credential.data(), credential.size());
        MessageBeep(MB_ICONWARNING);
        return;
    }
    std::string request(1, kVerify);
    request += static_cast<char>(credential.size() & 0xFF);
    request += static_cast<char>(credential.size() >> 8);
    request += credential;
    const bool sent = SendAll(prompt.socket, request.data(), request.size());
    SecureZeroMemory(request.data(), request.size());
    SecureZeroMemory(credential.data(), credential.size());
    if (!sent) return;  // the connection ended: the reader closes the window
    Checking(window, true);
    SetMessage(window, IDS_LOCK_CHECKING);
}

INT_PTR CALLBACK PromptProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* prompt = reinterpret_cast<Prompt*>(GetWindowLongPtrW(window, DWLP_USER));
    switch (message) {
    case WM_INITDIALOG: {
        prompt = reinterpret_cast<Prompt*>(lParam);
        SetWindowLongPtrW(window, DWLP_USER, lParam);
        const UINT dpi = GetDpiForWindow(window);
        const HINSTANCE module = GetModuleHandleW(nullptr);
        prompt->big = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetricsForDpi(SM_CXICON, dpi),
                                                    GetSystemMetricsForDpi(SM_CYICON, dpi), LR_DEFAULTCOLOR));
        prompt->small = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                                                      GetSystemMetricsForDpi(SM_CYSMICON, dpi), LR_DEFAULTCOLOR));
        SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(prompt->big));
        SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(prompt->small));
        SendDlgItemMessageW(window, IdIcon, STM_SETICON, reinterpret_cast<WPARAM>(prompt->big), 0);
        SendDlgItemMessageW(window, IdInput, EM_LIMITTEXT, kMaxCredential / 4, 0);
        prompt->window.store(window);
        prompt->reader = std::thread([prompt] { ReadAndroid(*prompt); });
        // WsaClient has the foreground (an app is starting): this window may only flash.
        if (!SetForegroundWindow(window)) {
            FLASHWINFO flash{sizeof flash, window, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0};
            FlashWindowEx(&flash);
        }
        SetFocus(GetDlgItem(window, IdInput));
        return FALSE;  // the focus is set
    }
    case WM_ANDROID:
        if (lParam == 1) {
            EndDialog(window, IDABORT);  // WSA or this host ended
            return TRUE;
        }
        switch (static_cast<char>(wParam)) {
        case kVerified:
        case kUnlocked:
            Bt::Log("android lock: unlocked");
            EndDialog(window, IDOK);
            break;
        case kWrong:
            Bt::Log("android lock: wrong credential");
            SetDlgItemTextW(window, IdInput, L"");
            SetMessage(window, IDS_LOCK_WRONG);
            Checking(window, false);
            break;
        case kThrottled:
            Bt::Log("android lock: too many wrong credentials, Android makes the user wait");
            SetMessage(window, IDS_LOCK_THROTTLED);
            Checking(window, false);
            break;
        default:
            Bt::Log("android lock: Android could not check the credential");
            SetMessage(window, IDS_LOCK_ERROR);
            Checking(window, false);
            break;
        }
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK && prompt) {
            Verify(window, *prompt);
            return TRUE;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            EndDialog(window, IDCANCEL);
            return TRUE;
        }
        break;
    case WM_DESTROY:
        if (prompt) prompt->window.store(nullptr);
        break;
    }
    return FALSE;
}

// The question, until Android is unlocked, or the user shuts Android down, or WSA ends.
void Ask(SOCKET socket, char kind, HeartbeatHold& hold) {
    Prompt prompt;
    prompt.socket = socket;
    prompt.hold = &hold;
    const UINT text = kind == kPin ? IDS_LOCK_PIN : kind == kPattern ? IDS_LOCK_PATTERN : IDS_LOCK_PASSWORD;
    DialogTemplate dialog(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER, WS_EX_TOPMOST | WS_EX_APPWINDOW, 250, 124,
                          Text::Get(IDS_LOCK_TITLE));
    dialog.Item(SS_ICON, 10, 10, 21, 20, IdIcon, kStatic, L"");
    dialog.Item(SS_LEFT | SS_NOPREFIX, 40, 10, 200, 48, IdText, kStatic, Text::Get(text));
    dialog.Item(ES_PASSWORD | ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP | (kind == kPassword ? 0 : ES_NUMBER), 40, 62, 200, 14, IdInput,
                kEdit, L"");
    dialog.Item(SS_LEFT | SS_NOPREFIX, 40, 80, 200, 18, IdMessage, kStatic, L"");
    dialog.Item(BS_DEFPUSHBUTTON | WS_TABSTOP, 96, 102, 70, 14, IDOK, kButton, Text::Get(IDS_LOCK_UNLOCK));
    dialog.Item(BS_PUSHBUTTON | WS_TABSTOP, 170, 102, 70, 14, IDCANCEL, kButton, Text::Get(IDS_LOCK_SHUT_DOWN));

    const INT_PTR result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), dialog.Get(), nullptr, PromptProc, reinterpret_cast<LPARAM>(&prompt));
    if (prompt.big) DestroyIcon(prompt.big);
    if (prompt.small) DestroyIcon(prompt.small);
    if (result == IDCANCEL) {
        // Locked, Android can do nothing: WSA stops, and the next app starts it and asks again.
        Bt::Log("android lock: the user shut Android down instead of unlocking it");
        (void)Install::Stop();
    } else if (result == -1) {
        Bt::Log("android lock: the window could not be shown ({})", GetLastError());
    }
    if (prompt.reader.joinable()) prompt.reader.join();  // until WSA or this host ends the connection
}

}  // namespace

void RunAndroidLock(std::stop_token stop) {
    HeartbeatHold::Recover();
    TellStart(StartStep::None);  // what a host that was ended left
    // This thread's: the sessions and the VM's changes run on it.
    bool starting = false;
    std::optional<HeartbeatHold> hold;
    std::optional<StartLimit> limit;
    Guest::Serve(
        kLockPort, "Android lock",
        [&](std::uintptr_t handle, std::stop_token) {
            const SOCKET socket = static_cast<SOCKET>(handle);
            if (starting) TellStart(StartStep::Services);
            if (!hold) {  // a host started while Android boots, or a VM that WSA had started ahead
                hold.emplace();
                limit.emplace(*hold);
            }
            char state = 0, kind = 0;
            if (!ReceiveByte(socket, state)) return;
            if (state == kBootComplete) {
                if (starting) TellStart(StartStep::Apps);
                if (!ReceiveByte(socket, state)) return;
            }
            limit.reset();
            const bool seen = std::exchange(starting, false);  // from here on it is up, also for a new connection
            if (state == kLocked && ReceiveByte(socket, kind)) {
                Bt::Log("android lock: Android started locked, its credential is asked for on Windows");
                if (seen) TellStart(StartStep::Locked);
                Ask(socket, kind, *hold);
                hold.reset();
                return;
            }
            hold.reset();
            if (seen) StartReady();
            // Unlocked: kept open until WSA or this host ends, as a closed one would be connected again.
            char rest;
            while (ReceiveByte(socket, rest)) {
            }
        },
        stop,
        [&](bool up) {
            starting = up;
            limit.reset();
            hold.reset();
            if (up) {
                Settings::WriteDword(kStartBegan, static_cast<DWORD>(GetTickCount64()));
                hold.emplace();
                limit.emplace(*hold);
            }
            TellStart(up ? StartStep::System : StartStep::None);
            if (up) DataSpaceAtStart();
            else DataSpaceAtEnd();
        });
}

}  // namespace WN::Host
