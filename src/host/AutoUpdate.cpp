// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "host/AutoUpdate.h"
#include "bluetooth/Log.h"
#include "core/Install.h"
#include "core/Manifest.h"
#include "core/Update.h"
#include "host/Guest.h"
#include "host/Host.h"
#include "host/Updates.h"
#include "install/Package.h"
#include "install/Setup.h"
#include "support/Config.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Signature.h"
#include "support/Text.h"
#include <objbase.h>
#include <chrono>
#include <cwchar>
#include <filesystem>
#include <format>
#include <iterator>
#include <stop_token>
#include <thread>

namespace WN::Host::AutoUpdate {
namespace fs = std::filesystem;
namespace {

// Across the sessions of the PC: an installation over ssh runs in session 0.
constexpr wchar_t kMutex[] = L"Global\\WSA-Next.Install";
constexpr wchar_t kStopEvent[] = L"Global\\WSA-Next.AutoUpdate.Stop";  // exists while an automatic update runs

// Settings: the version whose automatic update failed last and when ("0.6.3 1767225600000"), why,
// and what was installed and not said yet.
constexpr wchar_t kAppFailedSetting[] = L"UpdateAppFailed";
constexpr wchar_t kReleaseFailedSetting[] = L"UpdateReleaseFailed";
constexpr wchar_t kErrorSetting[] = L"UpdateError";
constexpr wchar_t kInstalledSetting[] = L"UpdateInstalled";
constexpr wchar_t kAppName[] = L"WSA-Next ";
constexpr wchar_t kReleaseName[] = L"Android ";

constexpr unsigned long kConnectMs = 5000, kIoMs = 8000;

bool Acquired(DWORD wait) { return wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED; }

// A version that failed waits as long as the look for updates does, so that a PC on which it
// cannot work does not download it again and again.
bool FailedLately(const wchar_t* setting, const std::wstring& version) {
    const std::wstring text = Settings::Read(setting);
    const std::size_t space = text.find(L' ');
    if (space == std::wstring::npos || text.compare(0, space, version) != 0) return false;
    const std::uint64_t at = std::wcstoull(text.c_str() + space + 1, nullptr, 10), now = UnixMsNow();
    const auto wait = static_cast<std::uint64_t>(std::chrono::milliseconds(Core::Update::kCheckInterval).count());
    return at <= now && now - at < wait;
}

void SetFailed(const wchar_t* setting, const std::wstring& version) { Settings::Write(setting, std::format(L"{} {}", version, UnixMsNow())); }

void Failed(const wchar_t* setting, const std::wstring& what, const std::wstring& version, const std::wstring& error) {
    SetFailed(setting, version);
    Settings::Write(kErrorSetting, std::format(L"{}{}: {}", what, version, error));
    Bt::Log("update: {}{} was not installed: {}", ToUtf8(what), ToUtf8(version), ToUtf8(error));
}

// The install folder held open so that it cannot be renamed or replaced meanwhile. None when the
// path goes through a junction or a link: this process has an administrator's rights, and nobody
// confirms where it writes.
FileHandle HoldFolder(const fs::path& folder) {
    FileHandle handle(CreateFileW(folder.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!handle) return {};
    std::wstring path(32768, L'\0');
    const DWORD size = GetFinalPathNameByHandleW(handle.get(), path.data(), static_cast<DWORD>(path.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (size == 0 || size >= path.size()) return {};
    path.resize(size);
    if (path.starts_with(L"\\\\?\\")) path.erase(0, 4);
    std::wstring wanted = folder.lexically_normal().wstring();
    while (wanted.size() > 3 && wanted.back() == L'\\') wanted.pop_back();
    if (_wcsicmp(path.c_str(), wanted.c_str()) != 0) return {};
    return handle;
}

// WSA-Next itself, through Setup. True when Setup has started: it ends this process and the host,
// and starts the new host, whose first look goes on with Android.
bool UpdateApp(const Core::AppRelease& app, std::stop_token stop) {
    Bt::Log("update: WSA-Next {} is downloaded and installed", ToUtf8(app.version));
    Settings::Write(kInstalledSetting, kAppName + app.version);  // said by the new version only
    SetFailed(kAppFailedSetting, app.version);                   // stands if Setup leaves the old one
    const auto log = [](std::wstring text) { Bt::Log("update: {}", ToUtf8(text)); };
    const auto result = Core::Update::DownloadAndStartSetup(app, [](std::uint64_t, std::uint64_t) {}, log, stop, true);
    if (result) return true;
    Settings::Write(kInstalledSetting, {});
    if (stop.stop_requested() || !Idle() || !Online()) Settings::Write(kAppFailedSetting, {});  // only put off
    else Failed(kAppFailedSetting, kAppName, app.version, result.error());
    return false;
}

void UpdateRelease(const Core::Manifest& manifest, const fs::path& folder, std::stop_token stop) {
    // Only the WSA this user has registered from the folder chosen in the window.
    const auto package = Install::FindWsa();
    std::error_code ec;
    if (!package || !package->developmentMode || !fs::equivalent(package->location, folder, ec)) return;
    const FileHandle held = HoldFolder(folder);
    if (!held) {
        Failed(kReleaseFailedSetting, kReleaseName, manifest.version, L"the install folder is behind a link, or not accessible");
        return;
    }
    Core::Options options;
    options.folder = folder;
    options.noGapps = Core::ReadState(folder).noGapps;
    options.automatic = true;
    Core::Callbacks cb;
    cb.progress = [](const Core::Progress&) {};
    cb.log = [](Level, std::wstring text) { Bt::Log("update: {}", ToUtf8(text)); };
    cb.confirm = [](const std::wstring& question) {  // nobody is here to answer
        Bt::Log("update: this needs an answer, in WSA-Next's window: {}", ToUtf8(question));
        return false;
    };
    Bt::Log("update: Android {} is downloaded and installed", ToUtf8(manifest.version));
    const auto outcome = Core::Run(manifest, options, cb, stop);
    if (!outcome && !stop.stop_requested() && !Online()) {
        Bt::Log("update: put off, the Internet connection is gone; what was downloaded stays");  // its return wakes the look
    } else if (!outcome && !stop.stop_requested()) {
        Failed(kReleaseFailedSetting, kReleaseName, manifest.version, outcome.error());
    } else if (!outcome || outcome->postponed) {
        Bt::Log("update: put off, something else uses WSA now; what was downloaded stays");
    } else {
        Settings::Write(kErrorSetting, {});
        Settings::Write(kInstalledSetting, kReleaseName + manifest.version);
        Bt::Log("update: Android {} is installed", ToUtf8(manifest.version));
        Reload();  // the new host says it
        NotifyHostChanged();
    }
}

}  // namespace

bool Idle() { return !Guest::FindWsaVm() && !FindWindowW(kMainWindowClass, nullptr); }

void Start() {
    if (!Core::Update::AutomaticInstall() || !IsElevated() || !Idle()) return;
    const Core::Update::Pending pending = Core::Update::Available(Core::Update::SavedFolder());
    const bool app = !pending.app.empty() && !FailedLately(kAppFailedSetting, pending.app) && Install::SetupProduct();
    const bool release = !pending.release.empty() && !FailedLately(kReleaseFailedSetting, pending.release);
    if (!app && !release) return;
    if (const KernelHandle running(OpenMutexW(SYNCHRONIZE, FALSE, kMutex)); running) return;
    const std::wstring exe = ModulePath();
    std::wstring command = std::format(L"\"{}\" auto-update --background", exe);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) {
        Bt::Log("update: not started, error {}", GetLastError());
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

int Run() {
    if (!IsElevated() || !Signature::OfficialFeatures() || !Core::Update::AutomaticInstall()) return 1;
    // The event comes before the mutex: whoever finds the mutex taken by this process finds the event.
    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, kStopEvent));
    const KernelHandle closeEvent(CreateEventW(nullptr, TRUE, FALSE, (L"Local\\" + CloseEventName(GetCurrentProcessId())).c_str()));
    const KernelHandle done(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const KernelHandle mutex(CreateMutexW(nullptr, FALSE, kMutex));
    if (!stopEvent || !closeEvent || !done || !mutex) return 1;
    if (!Acquired(WaitForSingleObject(mutex.get(), 0))) return 0;  // a person installs or removes something
    const ScopeExit release([&] { ReleaseMutex(mutex.get()); });
    if (!Idle()) return 0;

    std::stop_source stop;
    std::jthread onRequest([&] {
        const HANDLE events[] = {done.get(), stopEvent.get(), closeEvent.get()};
        if (WaitForMultipleObjects(static_cast<DWORD>(std::size(events)), events, FALSE, INFINITE) != WAIT_OBJECT_0) stop.request_stop();
    });
    const ScopeExit finished([&] { SetEvent(done.get()); });
    // Android in use goes first: the network and the disk are its own again.
    std::jthread onAndroid([&stop](std::stop_token end) {
        if (Guest::WaitForVm(end)) stop.request_stop();
    });

    // The package manager's asynchronous operations block: a multithreaded apartment.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const ScopeExit endCom([com] {
        if (SUCCEEDED(com)) CoUninitialize();
    });
    const fs::path folder = Core::Update::SavedFolder();
    const auto manifest = Core::LoadManifest(Core::Update::SavedSourceUrl(), stop.get_token(), kConnectMs, kIoMs);
    if (!manifest || !manifest->official) return 1;  // the next look tries again
    Core::Update::Record(*manifest, folder);
    if (const Core::AppRelease* app = Core::Update::NewerApp(*manifest);
        app && Install::SetupProduct() && !FailedLately(kAppFailedSetting, app->version) && UpdateApp(*app, stop.get_token()))
        return 0;
    if (stop.stop_requested()) return 0;
    const std::wstring version = Core::Update::Available(folder).release;
    if (version.empty() || FailedLately(kReleaseFailedSetting, version)) return 0;
    if (Core::Update::AppTooOld(*manifest)) {
        Failed(kReleaseFailedSetting, kReleaseName, version, Text::Format(IDS_APP_TOO_OLD, version, manifest->app->minimum));
        return 1;
    }
    UpdateRelease(*manifest, folder, stop.get_token());
    return 0;
}

std::wstring TakeInstalled() {
    std::wstring what = Settings::Read(kInstalledSetting);
    if (what.empty() || (what.starts_with(kAppName) && what != kAppName + std::wstring(Config::kAppVersion))) return {};
    Settings::Write(kInstalledSetting, {});
    return what;
}

std::wstring LastError() { return Settings::Read(kErrorSetting); }

Turn::Turn() : m_mutex(CreateMutexW(nullptr, FALSE, kMutex)) {
    if (!m_mutex) return;
    DWORD limit = 0;  // another installation by a person: side by side with it, as ever
    if (const KernelHandle stop(OpenEventW(EVENT_MODIFY_STATE, FALSE, kStopEvent)); stop) {
        SetEvent(stop.get());
        limit = INFINITE;
    }
    m_held = Acquired(WaitForSingleObject(m_mutex.get(), limit));
}

Turn::~Turn() {
    if (m_held) ReleaseMutex(m_mutex.get());
}

}  // namespace WN::Host::AutoUpdate
