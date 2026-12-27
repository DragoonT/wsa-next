// WSA-Next © 2026 Marek Wesołowski - wesmar
// Named events between the background host (src/host) and the window, instead of polling:
// the host and its bridges signal "something changed" (Bluetooth bridge started or stopped,
// Android connected or gone, WSA's VM up or down, host ending); the window waits for it and
// reads the state again. Inside the host, its notification-area icon listens the same way.
#pragma once
#include <Windows.h>
#include "support/Settings.h"
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <format>
#include <string>
#include <string_view>

namespace WN {

// Auto-reset; created by the window (the only waiter). Signaling it without a window is a no-op.
inline constexpr wchar_t kHostChangedEvent[] = L"Local\\WSA-Next.Host.Changed";

// The class of WSA-Next's window: there is one window at most in a session.
inline constexpr wchar_t kMainWindowClass[] = L"WSANext.MainWindow";

// Auto-reset; created by the host for its look for updates (host/Updates.h). Set when something that
// kept an automatic update waiting is over: WSA's VM ended, the window closed, the setting changed.
inline constexpr wchar_t kHostUpdateEvent[] = L"Local\\WSA-Next.Host.Update";

inline void RequestUpdateLook() {
    if (const HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, kHostUpdateEvent)) {
        SetEvent(event);
        CloseHandle(event);
    }
}

// Mutex; held while Android's data moves (core/DataMove.h) and while the host deletes the copies of
// verified APKs in it as WSA's VM ends: the host's open folder there would make the move's rename
// fail. The host skips its cleanup while a move holds it (the move cleans them itself).
inline constexpr wchar_t kDataMoveMutex[] = L"Local\\WSA-Next.DataMove";

// Manual-reset; each long-running WSA-Next process (the background host, the window) creates the one
// for its own process id, as "Local\" + this name. WSA-Next Setup sets it before Windows Installer
// replaces or removes WSA-Next.exe (app/SetupActions.cpp): the host stops as on its Stop event, the
// window closes without questions. Setup ends at once a copy without it (a command still running),
// and after 10 s one that has not ended.
inline std::wstring CloseEventName(DWORD process) { return std::format(L"WSA-Next.Close.{}", process); }

// In-process listeners of the background host (its icon): set while it exists.
inline std::atomic<void (*)()> g_hostChangedListener{nullptr};
inline std::atomic<void (*)(const std::wstring& title, const std::wstring& text, const std::wstring& open)> g_hostNoticeListener{nullptr};

inline void NotifyHostChanged() {
    if (const HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, kHostChangedEvent)) {
        SetEvent(event);
        CloseHandle(event);
    }
    if (const auto listener = g_hostChangedListener.load()) listener();
}

inline std::atomic<bool (*)()> g_hostRegistrationListener{nullptr};

// Something the user should see happen (a root grant, a screenshot saved): a notification from the
// host's icon. `open`: a file or page a click on it opens (with the desktop's rights).
inline void HostNotice(const std::wstring& title, const std::wstring& text, const std::wstring& open = {}) {
    if (const auto listener = g_hostNoticeListener.load()) listener(title, text, open);
}

// "Register this PC with Google Play" from the host's icon (host/Registration.h); false without
// the icon.
inline bool HostRegistrationNotice() {
    const auto listener = g_hostRegistrationListener.load();
    return listener && listener();
}

// Auto-reset; created by the host. The window and the command line set it to have the host copy
// the Google Play device ID and open Google's registration page (host/Registration.h) - at once
// when Android has handed the ID over, otherwise as soon as it does. False: no host running.
inline constexpr wchar_t kHostRegisterEvent[] = L"Local\\WSA-Next.Host.Register";

inline bool RequestHostRegistration() {
    const HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, kHostRegisterEvent);
    if (!event) return false;
    AllowSetForegroundWindow(ASFW_ANY);  // the browser window the host opens may come to the front
    SetEvent(event);
    CloseHandle(event);
    return true;
}

// Set by the host while Android has handed it the device ID (DWORD 1), 0 otherwise.
inline constexpr wchar_t kGooglePlayIdKnownSetting[] = L"GooglePlayIdKnown";
// A digest of the ID registered from Windows last (host/Registration.cpp); absent = never.
inline constexpr wchar_t kGooglePlayRegisteredSetting[] = L"GooglePlayRegistered";
// A digest of the ID Android handed over last, kept between runs. Android's data reset or a new
// installation gives a new ID, and the registration of the old one does not cover it (#70).
inline constexpr wchar_t kGooglePlayIdSetting[] = L"GooglePlayId";
// Google's own answer at the check-in of the last refresh (Apk::RefreshGooglePlay): the digest of
// the ID it was for, 1 (Google lets the ID in) or 0 (it does not, #148), and until when (ms since
// 1970, 0 unknown), with spaces between. Cleared when the ID is registered again.
inline constexpr wchar_t kGooglePlayAnswerSetting[] = L"GooglePlayAnswer";
// Google lets a new ID nobody registered in for about a day, a registered one for about 75 days
// (measured 2026-12-09). Less than this left: register the ID (again).
inline constexpr std::uint64_t kGooglePlayShortMs = 7ull * 24 * 60 * 60 * 1000;

inline std::uint64_t UnixMsNow() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return ((static_cast<std::uint64_t>(now.dwHighDateTime) << 32 | now.dwLowDateTime) - 116444736000000000ull) / 10000;
}

// `ms` since 1970 in local time: the user's short date and time (or the date alone), or
// "2027-02-15 14:47" for the command line.
inline std::wstring LocalTimeText(std::uint64_t ms, bool userFormat, bool withTime = true) {
    const std::uint64_t ticks = ms * 10000 + 116444736000000000ull;
    const FILETIME utc{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    SYSTEMTIME u{}, t{};
    if (!FileTimeToSystemTime(&utc, &u) || !SystemTimeToTzSpecificLocalTime(nullptr, &u, &t)) return {};
    if (!userFormat) return std::format(L"{:04}-{:02}-{:02} {:02}:{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    wchar_t date[80]{}, time[80]{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &t, nullptr, date, 80, nullptr);
    if (!withTime) return date;
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &t, nullptr, time, 80);
    return std::format(L"{} {}", date, time);
}

// How the settings above keep an ID: FNV-1a, 64 bits, stable between runs; never the ID itself.
inline std::wstring GooglePlayIdDigest(std::wstring_view id) {
    std::uint64_t hash = 0xCBF29CE484222325ull;
    for (const wchar_t c : id) {
        hash ^= static_cast<std::uint8_t>(c);
        hash *= 0x100000001B3ull;
    }
    return std::format(L"{:016X}", hash);
}

// The Google Play row of the window and of `status`: Google's answer at the last refresh when it
// was for the ID Android handed over last (its time up since: not let in any more), else whether
// that ID was registered from this PC. Before Android has handed any ID over, either counts for
// whatever ID it will have.
enum class GooglePlayState { NotRegistered, Registered, Allowed, Refused };

struct GooglePlayStatus {
    GooglePlayState state = GooglePlayState::NotRegistered;
    std::uint64_t until = 0;  // Allowed: until when, ms since 1970; 0 unknown
    bool operator==(const GooglePlayStatus&) const = default;
};

inline GooglePlayStatus ReadGooglePlayStatus() {
    const std::wstring current = Settings::Read(kGooglePlayIdSetting);
    const std::wstring answer = Settings::Read(kGooglePlayAnswerSetting);  // "<digest> <1|0> <until>"
    if (const std::size_t space = answer.find(L' ');
        space != std::wstring::npos && space > 0 && (current.empty() || answer.compare(0, space, current) == 0)) {
        const bool allowed = answer.compare(space + 1, 1, L"1") == 0;
        const std::size_t gap = answer.find(L' ', space + 1);
        const std::uint64_t until = gap == std::wstring::npos ? 0 : std::wcstoull(answer.c_str() + gap + 1, nullptr, 10);
        if (allowed && (until == 0 || until > UnixMsNow())) return {GooglePlayState::Allowed, until};
        return {GooglePlayState::Refused, 0};
    }
    const std::wstring registered = Settings::Read(kGooglePlayRegisteredSetting);
    return {!registered.empty() && (current.empty() || current == registered) ? GooglePlayState::Registered
                                                                              : GooglePlayState::NotRegistered};
}

// Allowed, but for less than kGooglePlayShortMs: a new ID's day, or a registration running out.
inline bool GooglePlayEndsSoon(const GooglePlayStatus& status) {
    return status.state == GooglePlayState::Allowed && status.until != 0 && status.until < UnixMsNow() + kGooglePlayShortMs;
}

}  // namespace WN
