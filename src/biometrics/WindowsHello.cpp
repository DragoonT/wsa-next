// WSA-Next © 2026 Marek Wesołowski - wesmar
// Windows Hello user verification through WinRT UserConsentVerifier.
#include "biometrics/WindowsHello.h"
#include "support/Common.h"
#include <Windows.h>
#include <UserConsentVerifierInterop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Security.Credentials.UI.h>
#include <atomic>
#include <format>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>

#pragma comment(lib, "windowsapp.lib")

namespace WN::Bio {
using namespace winrt::Windows::Security::Credentials::UI;

HelloStatus CheckAvailability() {
    try {
        switch (UserConsentVerifier::CheckAvailabilityAsync().get()) {
        case UserConsentVerifierAvailability::Available: return HelloStatus::Available;
        case UserConsentVerifierAvailability::DeviceNotPresent: return HelloStatus::DeviceNotPresent;
        case UserConsentVerifierAvailability::NotConfiguredForUser: return HelloStatus::NotConfigured;
        case UserConsentVerifierAvailability::DisabledByPolicy: return HelloStatus::DisabledByPolicy;
        case UserConsentVerifierAvailability::DeviceBusy: return HelloStatus::DeviceBusy;
        default: return HelloStatus::Error;
        }
    } catch (...) {
        return HelloStatus::Error;
    }
}

std::wstring StatusText(HelloStatus status) {
    switch (status) {
    case HelloStatus::Available: return L"available (fingerprint / Windows Hello ready)";
    case HelloStatus::DeviceNotPresent: return L"no biometric / Windows Hello device present";
    case HelloStatus::NotConfigured: return L"not configured for this Windows user (set up Windows Hello PIN/fingerprint in Settings)";
    case HelloStatus::DisabledByPolicy: return L"disabled by Windows policy";
    case HelloStatus::DeviceBusy: return L"biometric device is busy";
    default: return L"unavailable (WinRT check failed)";
    }
}

namespace {

// A desktop process has no CoreWindow: Windows Hello wants a window to own its dialog
// (IUserConsentVerifierInterop). The background host has none either, so a small invisible
// top-level window serves as the owner, centred on the primary monitor.
class OwnerWindow {
public:
    OwnerWindow() {
        const int x = GetSystemMetrics(SM_CXSCREEN) / 2, y = GetSystemMetrics(SM_CYSCREEN) / 2;
        m_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, L"STATIC", L"WSA-Next", WS_POPUP, x, y, 1, 1,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (m_hwnd) {
            SetLayeredWindowAttributes(m_hwnd, 0, 0, LWA_ALPHA);  // fully transparent
            ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
            SetForegroundWindow(m_hwnd);
        }
    }
    ~OwnerWindow() {
        if (m_hwnd) DestroyWindow(m_hwnd);
    }
    OwnerWindow(const OwnerWindow&) = delete;
    OwnerWindow& operator=(const OwnerWindow&) = delete;
    [[nodiscard]] HWND get() const { return m_hwnd; }

private:
    HWND m_hwnd = nullptr;
};

bool IsWsaClientWindow(HWND window) {
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(window, &pid) || pid == 0) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t path[MAX_PATH] = {};
    DWORD size = MAX_PATH;
    const bool named = QueryFullProcessImageNameW(process, 0, path, &size) != 0;
    CloseHandle(process);
    if (!named) return false;
    const std::wstring_view image(path, size);
    constexpr std::wstring_view kClient = L"\\WsaClient.exe";
    return image.size() >= kClient.size() && _wcsicmp(image.substr(image.size() - kClient.size()).data(), kClient.data()) == 0;
}

// The topmost visible window of WSA: Android's prompt that asked for Windows Hello. WSA shows
// Android's system dialogs as windows of their own, always on top and not activated, and the
// biometric prompt covered two thirds of a Windows Hello dialog owned by the invisible window below,
// and also of one owned by the app's window in front (#13): the PIN was typed blind. A dialog owned
// by the prompt's window stays above it, centred on it. EnumWindows goes from the top of the Z order.
HWND WsaWindowOnTop() {
    HWND found = nullptr;
    EnumWindows(
        [](HWND window, LPARAM param) -> BOOL {
            RECT r{};
            if (!IsWindowVisible(window) || IsIconic(window) || !GetWindowRect(window, &r) || r.right <= r.left || r.bottom <= r.top ||
                !IsWsaClientWindow(window))
                return TRUE;
            *reinterpret_cast<HWND*>(param) = window;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

// Waits for the dialog's answer; `cancel` closes the dialog (the answer is then "canceled").
UserConsentVerificationResult Verify(const winrt::hstring& prompt, std::stop_token cancel) {
    winrt::Windows::Foundation::IAsyncOperation<UserConsentVerificationResult> operation;
    const auto interop = winrt::get_activation_factory<UserConsentVerifier, IUserConsentVerifierInterop>();
    const auto request = [&](HWND owner) {
        return interop->RequestVerificationForWindowAsync(owner, static_cast<HSTRING>(winrt::get_abi(prompt)),
                                                          winrt::guid_of<decltype(operation)>(), winrt::put_abi(operation));
    };
    // Owned by WSA's topmost window; else, or if Windows Hello refuses that window, by an invisible
    // window of this process.
    std::unique_ptr<OwnerWindow> fallback;
    const HWND wsa = WsaWindowOnTop();
    if (!wsa || FAILED(request(wsa))) {
        operation = nullptr;
        fallback = std::make_unique<OwnerWindow>();
        if (fallback->get()) winrt::check_hresult(request(fallback->get()));
        else operation = UserConsentVerifier::RequestVerificationAsync(prompt);
    }
    const std::stop_callback onCancel(cancel, [operation] { operation.Cancel(); });
    // The owner window lives on this thread: keep its messages flowing until Windows Hello answers.
    // The completion handler owns the event too, so it never signals a closed (or reused) handle.
    const auto done = std::make_shared<winrt::handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!*done) winrt::throw_last_error();
    operation.Completed([done](auto&&, auto&&) { SetEvent(done->get()); });
    for (;;) {
        const HANDLE events[] = {done->get()};
        const DWORD wait = MsgWaitForMultipleObjects(1, events, FALSE, INFINITE, QS_ALLINPUT);
        if (wait == WAIT_OBJECT_0) break;
        if (wait == WAIT_FAILED) winrt::throw_last_error();
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (operation.Status() == winrt::Windows::Foundation::AsyncStatus::Canceled) return UserConsentVerificationResult::Canceled;
    return operation.GetResults();
}

// The dialog shown by this process.
VerifyResult VerifyHere(std::wstring_view message, std::stop_token cancel) {
    try {
        const winrt::hstring prompt = message.empty() ? winrt::hstring(L"Android (WSA-Next) requests Windows Hello verification")
                                                      : winrt::hstring(message);
        switch (Verify(prompt, cancel)) {
        case UserConsentVerificationResult::Verified: return VerifyResult::Verified;
        case UserConsentVerificationResult::Canceled: return VerifyResult::Canceled;
        case UserConsentVerificationResult::DeviceNotPresent:
        case UserConsentVerificationResult::NotConfiguredForUser:
        case UserConsentVerificationResult::DisabledByPolicy: return VerifyResult::NotAvailable;
        case UserConsentVerificationResult::DeviceBusy: return VerifyResult::Busy;
        default: return VerifyResult::Failed;
        }
    } catch (...) {
        return VerifyResult::Failed;
    }
}

bool SameUser(HANDLE a, HANDLE b) {
    alignas(TOKEN_USER) BYTE bufferA[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)];
    alignas(TOKEN_USER) BYTE bufferB[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)];
    DWORD size = 0;
    if (!GetTokenInformation(a, TokenUser, bufferA, sizeof bufferA, &size) || !GetTokenInformation(b, TokenUser, bufferB, sizeof bufferB, &size))
        return false;
    return EqualSid(reinterpret_cast<TOKEN_USER*>(bufferA)->User.Sid, reinterpret_cast<TOKEN_USER*>(bufferB)->User.Sid) != FALSE;
}

// The user's own token without elevation: the shell's, when it runs as this user and is not elevated
// itself (with UAC off it is, and a helper would gain nothing).
winrt::handle UserToken() {
    const HWND shell = GetShellWindow();
    DWORD pid = 0;
    if (!shell || !GetWindowThreadProcessId(shell, &pid) || pid == 0) return {};
    const winrt::handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process) return {};
    winrt::handle token;
    if (!OpenProcessToken(process.get(), TOKEN_DUPLICATE | TOKEN_QUERY, token.put()) || !SameUser(token.get(), GetCurrentProcessToken())) return {};
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof elevation, &size) || elevation.TokenIsElevated) return {};
    winrt::handle primary;
    if (!DuplicateTokenEx(token.get(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
                          nullptr, SecurityImpersonation, TokenPrimary, primary.put()))
        return {};
    return primary;
}

// One command-line argument as CommandLineToArgvW reads it back.
std::wstring Quote(std::wstring_view text) {
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t c : text) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        out += c;
        slashes = 0;
    }
    out.append(slashes * 2, L'\\');
    out += L'"';
    return out;
}

// #27: Windows Hello Face answers "failed" to an elevated caller (the background host and the window
// run elevated), PIN and fingerprint do not mind. The dialog then comes from a helper started with the
// user's own token; a stop request sets the helper's event, which closes its dialog. Nothing when the
// helper cannot be started: the caller shows the dialog itself.
std::optional<VerifyResult> VerifyAsUser(std::wstring_view message, std::stop_token cancel) {
    const winrt::handle token = UserToken();
    if (!token) return std::nullopt;
    wchar_t exe[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return std::nullopt;
    static std::atomic<unsigned> serial{0};
    const std::wstring event = std::format(L"Local\\WSA-Next.Hello.{}.{}", GetCurrentProcessId(), serial++);
    std::wstring command = std::format(L"{} hello-verify {} {}", Quote(exe), Quote(event), Quote(message));
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION info{};
    if (!CreateProcessWithTokenW(token.get(), 0, exe, command.data(), 0, nullptr, nullptr, &startup, &info)) return std::nullopt;
    const winrt::handle process(info.hProcess);
    CloseHandle(info.hThread);
    {
        const std::stop_callback onCancel(cancel, [&] {
            // Before the helper has made its event, the helper itself goes (its dialog with it).
            if (const winrt::handle e(OpenEventW(EVENT_MODIFY_STATE, FALSE, event.c_str())); e) SetEvent(e.get());
            else TerminateProcess(process.get(), static_cast<UINT>(VerifyResult::Canceled));
        });
        WaitForSingleObject(process.get(), INFINITE);
    }
    DWORD code = 0;
    if (!GetExitCodeProcess(process.get(), &code) || code > static_cast<DWORD>(VerifyResult::Failed)) return VerifyResult::Failed;
    return static_cast<VerifyResult>(code);
}

}  // namespace

bool VerifiesThroughHelper() { return IsElevated() && UserToken(); }

VerifyResult RequestVerification(std::wstring_view message, std::stop_token cancel) {
    if (IsElevated())
        if (const std::optional<VerifyResult> r = VerifyAsUser(message, cancel)) return *r;
    return VerifyHere(message, cancel);
}

int RunVerifyHelper(std::wstring_view cancelEvent, std::wstring_view message) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const winrt::handle canceled(CreateEventW(nullptr, TRUE, FALSE, std::wstring(cancelEvent).c_str()));
    const winrt::handle finished(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::stop_source stop;
    VerifyResult result = VerifyResult::Failed;
    {
        std::jthread watcher;
        if (canceled && finished)
            watcher = std::jthread([&] {
                const HANDLE events[] = {canceled.get(), finished.get()};
                if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0) stop.request_stop();
            });
        result = VerifyHere(message, stop.get_token());
        if (finished) SetEvent(finished.get());
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return static_cast<int>(result);
}

}  // namespace WN::Bio
