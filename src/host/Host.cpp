// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include <shellapi.h>
#include <ShlObj.h>
#include "host/Host.h"
#include "usb/UsbBridge.h"
#include "host/AdbRelay.h"
#include "host/Folders.h"
#include "keymap/Session.h"
#include "keymap/Shortcuts.h"
#include "host/DataSpace.h"
#include "host/Arm32.h"
#include "host/DebugMode.h"
#include "host/Guest.h"
#include "host/AndroidLock.h"
#include "host/Identity.h"
#include "host/LastWindow.h"
#include "host/MemoryReturn.h"
#include "host/Registration.h"
#include "host/Share.h"
#include "host/Tray.h"
#include "host/Updates.h"
#include "apk/AppsInWindows.h"
#include "apk/Transfer.h"
#include "biometrics/ElevationBridge.h"
#include "biometrics/HelloBridge.h"
#include "core/Install.h"
#include "core/KernelSu.h"
#include "core/Magisk.h"
#include "core/Release.h"
#include "install/Package.h"
#include "install/Privacy.h"
#include "install/Traces.h"
#include "bluetooth/Bridge.h"
#include "bluetooth/Log.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Signature.h"
#include "support/Text.h"
#include "telephony/ModemBridge.h"
#include "nfc/Bridge.h"
#include "proxy/ProxyBridge.h"
#include "wifi/WifiBridge.h"
#include <objbase.h>
#include <taskschd.h>
#define SECURITY_WIN32
#include <security.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <format>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "oleaut32.lib")

namespace WN::Host {
using Microsoft::WRL::ComPtr;
namespace {

constexpr wchar_t kMutex[] = L"Local\\WSA-Next.Host";
constexpr wchar_t kStopEvent[] = L"Local\\WSA-Next.Host.Stop";
constexpr wchar_t kReloadEvent[] = L"Local\\WSA-Next.Host.Reload";
constexpr wchar_t kBluetoothSetting[] = L"Bluetooth";
constexpr wchar_t kNfcSetting[] = L"Nfc";
constexpr wchar_t kNfcReaderSetting[] = L"NfcReader";
constexpr wchar_t kElevationSetting[] = L"Elevation";
constexpr wchar_t kElevationSuSetting[] = L"ElevationSu";
constexpr wchar_t kDebugModeSetting[] = L"DebugMode";
constexpr wchar_t kArm32Setting[] = L"Arm32";
constexpr wchar_t kMagiskSetting[] = L"ElevationMagisk";
constexpr wchar_t kMagiskOffPendingSetting[] = L"MagiskOffPending";
constexpr wchar_t kMagiskInAndroidSetting[] = L"MagiskInAndroid";  // as Android last confirmed
constexpr std::uint32_t kMagiskUnconfirmed = 2;                     // changed since: Android has not said yet
constexpr wchar_t kKernelSuSetting[] = L"ElevationKernelSu";
constexpr wchar_t kKernelSuOffPendingSetting[] = L"KernelSuOffPending";
constexpr wchar_t kKernelSuInAndroidSetting[] = L"KernelSuInAndroid";  // as Android last confirmed
constexpr wchar_t kTraySetting[] = L"Tray";
constexpr wchar_t kStopWithLastWindowSetting[] = L"StopWithLastWindow";
constexpr wchar_t kReturnMemorySetting[] = L"ReturnMemory";
constexpr wchar_t kKeymapperSetting[] = L"Keymapper";
constexpr wchar_t kScreenshotKeySetting[] = L"ScreenshotKey";
constexpr wchar_t kMuteKeySetting[] = L"MuteKey";
constexpr wchar_t kNativeMouseSetting[] = L"NativeMouse";
constexpr wchar_t kKeepCameraSetting[] = L"KeepCamera";
constexpr wchar_t kScreenshotFolderSetting[] = L"ScreenshotFolder";
constexpr wchar_t kAndroidDriveSetting[] = L"AndroidDrive";
constexpr wchar_t kAndroidDriveUnc[] = L"unc";  // its value for the path without a letter
constexpr ULONGLONG kDriveReleaseMs = 20000;  // how long a drive that is turned off may wait for the last file to close
constexpr ULONGLONG kDriveAnswerMs = kDriveReleaseMs + 3000;
constexpr wchar_t kUncHost[] = L"Local\\WSA-Next.Host.AndroidDrive.UNC";  // there while a host runs that knows it
constexpr wchar_t kAndroidProxySetting[] = L"AndroidProxy";
constexpr wchar_t kWindowsDrivesSetting[] = L"WindowsDrives";
constexpr wchar_t kWindowsFoldersSetting[] = L"WindowsFolders";
constexpr wchar_t kAppsInWindowsSetting[] = L"AppsInWindows";
constexpr wchar_t kAppsHidden[] = L"|hidden";  // the host's place of hidden apps (never a path: '|')
constexpr wchar_t kHelloRememberSetting[] = L"HelloRemember";
constexpr wchar_t kOldAutostartTask[] = L"WSA-Next Bluetooth";  // before the host process (2026-11-20)

// The path without a letter is text: a WSA-Next from before that mode takes every number but 0 for a
// drive letter, and reads text as off. 0.6.3 wrote it as the number 2.
void SaveAndroidDriveMode(AndroidDriveMode mode) {
    if (mode == AndroidDriveMode::Unc) Settings::Write(kAndroidDriveSetting, kAndroidDriveUnc);
    else Settings::WriteDword(kAndroidDriveSetting, static_cast<DWORD>(mode));
}

void Signal(const wchar_t* name) {
    const KernelHandle event(OpenEventW(EVENT_MODIFY_STATE, FALSE, name));
    if (event) SetEvent(event.get());
}

// A bridge on its own thread, in the multithreaded apartment its WinRT calls need.
template <class Bridge>
std::jthread StartBridge(Bridge bridge) {
    return std::jthread([bridge](std::stop_token stop) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bridge(stop);
        if (SUCCEEDED(com)) CoUninitialize();
    });
}

// The APK of a root mode that is on, fetched again when it is not here or is of another release
// than the installed images want (the host loop starts this once).
void RefetchRootApks(std::stop_token stop) {
    const auto quiet = [](std::uint64_t, std::uint64_t) {};
    const auto log = [](std::wstring text) { Bt::Log("root mode: {}", ToUtf8(text)); };
    auto report = [](const char* what, const std::wstring& version, const Result<>& r) {
        if (r) Bt::Log("root mode: {} {} fetched again and checked; Android gets it at its next connection", what, ToUtf8(version));
        else Bt::Log("root mode: {} could not be fetched again: {}", what, ToUtf8(r.error()));
    };
    if (MagiskEnabled() && !Core::Magisk::Verified()) {
        Bt::Log("root mode: Magisk mode is on, but its APK is not here");
        const auto release = Core::Magisk::Latest(stop);
        report("Magisk", release ? release->version : std::wstring(L"?"),
               release ? Core::Magisk::Download(*release, quiet, log, stop) : Result<>(Fail(release.error())));
    }
    if (KernelSuEnabled() && !stop.stop_requested()) {
        const auto wanted = Core::KernelSu::Installed();
        const auto stored = Core::KernelSu::Verified();
        if (wanted && (!stored || stored->version != wanted->tag)) {
            Bt::Log("root mode: KernelSU-Next mode is on, but the manager of {} is not here", ToUtf8(wanted->tag));
            const auto manager = Core::KernelSu::Find(*wanted, stop);
            report("the KernelSU-Next manager", wanted->tag,
                   manager ? Core::KernelSu::Download(*manager, quiet, log, stop) : Result<>(Fail(manager.error())));
        }
    }
}

// BSTR owner for the Task Scheduler interfaces.
class Bstr {
public:
    explicit Bstr(const std::wstring& text) : m_value(SysAllocStringLen(text.data(), static_cast<UINT>(text.size()))) {}
    ~Bstr() { SysFreeString(m_value); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    operator BSTR() const { return m_value; }

private:
    BSTR m_value;
};

std::wstring XmlEscape(std::wstring_view text) {
    std::wstring out;
    for (wchar_t c : text) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        default: out += c; break;
        }
    }
    return out;
}

std::wstring CurrentUser() {
    ULONG size = 0;
    GetUserNameExW(NameSamCompatible, nullptr, &size);
    std::wstring name(size, L'\0');
    if (!GetUserNameExW(NameSamCompatible, name.data(), &size)) return {};
    name.resize(size);
    return name;
}

Result<ComPtr<ITaskFolder>> RootFolder() {
    const auto fail = [](HRESULT hr) { return Fail(ErrorText(Text::Get(IDS_CTX_BT_TASK), static_cast<unsigned long>(hr))); };
    ComPtr<ITaskService> service;
    HRESULT hr = CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(service.GetAddressOf()));
    if (FAILED(hr)) return fail(hr);
    VARIANT empty;
    VariantInit(&empty);
    if (FAILED(hr = service->Connect(empty, empty, empty, empty))) return fail(hr);
    ComPtr<ITaskFolder> root;
    if (FAILED(hr = service->GetFolder(Bstr(L"\\"), root.GetAddressOf()))) return fail(hr);
    return root;
}

// Session 0 holds services and ssh logons, not a user's desktop. Its Local\ namespace is its own, so
// the host's mutex there does not see the user's host, and a second host would take Android's
// connections from the first, and the first from it, without end.
bool InSessionZero() {
    DWORD session = 0;
    return ProcessIdToSessionId(GetCurrentProcessId(), &session) && session == 0;
}

// WSA-Next Setup registers .apk, .apks and .xapk as registry values, which Explorer does not
// watch, and its own actions run in session 0, out of Explorer's reach. Setup starts this host in
// the user's session right after it: once for every WSA-Next.exe it installs, the host tells
// Explorer, so that the files' icons and "Open with" are current at once.
void NotifyFileTypes(const std::filesystem::path& exe) {
    constexpr wchar_t kNotified[] = L"FileTypesNotified";
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &data)) return;
    const DWORD stamp = data.ftLastWriteTime.dwLowDateTime ^ data.ftLastWriteTime.dwHighDateTime ^ data.nFileSizeLow;
    if (Settings::ReadDword(kNotified, 0) == stamp) return;
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    Settings::WriteDword(kNotified, stamp);
}

// "WSA-Next 0.5.7, Windows 26100.4061, 2026-12-22": what a log somebody sends with a report leaves open.
std::string StartDetails() {
    constexpr wchar_t kCurrentVersion[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    wchar_t build[16]{};
    DWORD size = sizeof build, revision = 0, revisionSize = sizeof revision;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kCurrentVersion, L"CurrentBuildNumber", RRF_RT_REG_SZ, nullptr, build, &size) != ERROR_SUCCESS) build[0] = 0;
    (void)RegGetValueW(HKEY_LOCAL_MACHINE, kCurrentVersion, L"UBR", RRF_RT_REG_DWORD, nullptr, &revision, &revisionSize);
    SYSTEMTIME now{};
    GetLocalTime(&now);
    return std::format("WSA-Next {}, Windows {}.{}, {:04}-{:02}-{:02}", ToUtf8(Config::kAppVersion), ToUtf8(build), revision, now.wYear, now.wMonth, now.wDay);
}

// WSA's copies of the APKs it verified (Install::RemoveVerifiedApkCopies), while its VM does not run:
// those made before now.
void RemoveVerifiedApkCopies() {
    // Not while Android's data moves (kDataMoveMutex): the move deletes them itself.
    const KernelHandle moving(CreateMutexW(nullptr, FALSE, kDataMoveMutex));
    if (moving && WaitForSingleObject(moving.get(), 0) == WAIT_TIMEOUT) return;
    const ScopeExit release([&moving] {
        if (moving) ReleaseMutex(moving.get());
    });
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const auto removed = Install::RemoveVerifiedApkCopies((static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime);
    if (removed.files)
        Bt::Log("host: removed {} copies of verified APKs that WSA left behind ({} MB)", removed.files, (removed.bytes + (1u << 19)) >> 20);
}

}  // namespace

int RunBackground() {
    if (InSessionZero()) {
        Bt::Log("host: not started in session 0 (a service or an ssh logon): the host runs in the user's session");
        return 0;
    }
    // The events come before the mutex: whoever finds the mutex (Running) finds them too, so a Stop
    // right after the start is not lost. For the same reason the stop event is cleared when a host
    // ends, while it still holds the mutex, and not when one starts.
    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, kStopEvent));
    const KernelHandle reloadEvent(CreateEventW(nullptr, FALSE, FALSE, kReloadEvent));
    const KernelHandle mutex(CreateMutexW(nullptr, TRUE, kMutex));
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) return 0;  // another instance serves this session
    if (!stopEvent || !reloadEvent) return 1;
    const ScopeExit clearStop([&] { ResetEvent(stopEvent.get()); });
    // WSA-Next Setup's request to end this process (support/HostEvents.h) is a Stop.
    const KernelHandle closeEvent(CreateEventW(nullptr, TRUE, FALSE, (L"Local\\" + CloseEventName(GetCurrentProcessId())).c_str()));
    HANDLE closeWait = nullptr;
    if (closeEvent)
        RegisterWaitForSingleObject(
            &closeWait, closeEvent.get(), [](void* stop, BOOLEAN) { SetEvent(static_cast<HANDLE>(stop)); }, stopEvent.get(), INFINITE,
            WT_EXECUTEONLYONCE);
    const ScopeExit endCloseWait([&] {
        if (closeWait) UnregisterWaitEx(closeWait, INVALID_HANDLE_VALUE);  // before stopEvent closes
    });
    // Run from the installed copy: a deletion at the next start that an older WSA-Next scheduled for
    // these files (removed, then installed again before a restart) must not take them.
    bool installedCopy = false;
    {
        std::error_code ec;
        const std::filesystem::path folder = Core::HostFolder();
        if (std::filesystem::equivalent(ModulePath(), folder / Config::kExeName, ec)) {
            installedCopy = true;
            Install::CancelPendingDeletions(folder);
            NotifyFileTypes(folder / Config::kExeName);
            // "Send to > Android app" (#93) once for this user: WSA-Next Setup, which brings app
            // updates, works in session 0 and cannot make it; one the user deleted stays deleted.
            if (Settings::ReadDword(Config::kSendToSetting, 0) == 0) {
                const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                if (Install::CreateSendToShortcut(Text::Get(IDS_SENDTO_ANDROID_APP), folder / Config::kExeName))
                    Settings::WriteDword(Config::kSendToSetting, 1);
                if (SUCCEEDED(com)) CoUninitialize();
            }
            // Android's Files in the Start menu (D#103), likewise once, for installations made
            // before WSA-Next had it.
            if (Settings::ReadDword(Config::kFilesShortcutSetting, 0) == 0) {
                const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                if (Install::CreateSystemAppShortcut(Install::kAndroidFilesPackage, Text::Get(IDS_START_ANDROID_FILES), folder / Config::kExeName, 2))
                    Settings::WriteDword(Config::kFilesShortcutSetting, 1);
                if (SUCCEEDED(com)) CoUninitialize();
            }
        }
    }
    // A Vulkan driver WSA-Next did not set (#239), said by any build since it can keep WSA from
    // starting; never changed here (on NVIDIA it works).
    if (Install::VulkanDriverForeign())
        Bt::Log("host: WSA's Vulkan driver is {} (VulkanDriver, from HKCU\\Software\\Microsoft\\WSA or WSA Settings), set by WSA "
                "Settings or another WSA build, not WSA-Next: 1 is the GPU's own driver, with which WsaClient closes before Android "
                "starts on Intel Arc. \"WSA-Next.exe vulkan-apps off\" turns it off, \"on\" uses D3D12; no administrator needed",
                Install::VulkanDriver());
    if (!Signature::OfficialFeatures()) {
        Bt::Log("host: this WSA-Next.exe is not an official build (no publisher signature): "
                "Bluetooth and Windows Hello for Android are not available");
        return 3;
    }
    Bt::Log("host: started ({})", StartDetails());
    // WSA-Next's entries for Android's Settings and Files, again whenever WsaClient makes the
    // Android apps' entries anew and takes them away (apk/AppsInWindows.h).
    std::jthread systemShortcuts;
    if (installedCopy)
        systemShortcuts = StartBridge([icon = Core::HostFolder() / Config::kExeName](std::stop_token stop) { Apk::RunSystemAppShortcuts(stop, icon); });
    const Guest::VmEndLog endLog;
    // WSA's copies of verified APKs go when its VM is not running: now, and after each end of it.
    // adb's server forgets Android then too: it would connect again within seconds and start it.
    if (!Guest::FindWsaVm()) RemoveVerifiedApkCopies();
    Guest::SetVmEndedHandler([] {
        Adb::ForgetInAdbServer();
        RemoveVerifiedApkCopies();
        Apk::WsaVmEnded();
        RequestUpdateLook();  // Android is off: an automatic update may go on
    });

    // The bridges serve an official WSA-Next release only, as published: the WSA package's folder
    // must hold the publisher-signed manifest and every Android disk with the digest listed in it.
    // Digests are remembered per file, so this reads the disks only after they changed.
    using Core::Release::State;
    Core::Release::SetHostVerdict(State::Checking);
    NotifyHostChanged();
    const auto package = Install::FindWsa();
    const State verdict = Core::Release::VerifyInstalled(package ? package->location : std::filesystem::path(),
                                                         [&] { return WaitForSingleObject(stopEvent.get(), 0) == WAIT_OBJECT_0; });
    Core::Release::SetHostVerdict(verdict);
    NotifyHostChanged();
    if (verdict == State::Unknown) return 0;  // stopped while checking
    if (verdict != State::Official) {
        // Nothing at all is served then: no Bluetooth or Windows Hello, no key maps, no memory return,
        // no stop with the last window (a Debug build goes on, to test with images not yet signed).
        Bt::Log("host: the installed Android is {} - the background services do not run for it",
                verdict == State::Modified  ? "an official release changed after installing"
                : verdict == State::Missing ? "missing"
                                            : "not an official WSA-Next release");
#ifndef _DEBUG
        return 4;
#endif
    }

    // Debug can exercise USB without signing the host, but the installed guest is still verified.
    std::jthread usb;
    if (verdict == State::Official && Signature::OfficialFeatures()) usb = StartBridge(Usb::Run);
    std::jthread hello = StartBridge([](std::stop_token stop) { (void)Bio::RunBridge(stop); });
    // Google Play registration of a new installation: offered in a Windows notification
    // (host/Registration.h); a click on Android's own notification does not come back to Android.
    // The window and the command line ask for it through kHostRegisterEvent.
    const KernelHandle registerEvent(CreateEventW(nullptr, FALSE, FALSE, kHostRegisterEvent));
    const KernelHandle uncHost(CreateEventW(nullptr, TRUE, FALSE, kUncHost));
    if (Settings::ReadDword(kAndroidDriveSetting, 0) == static_cast<DWORD>(AndroidDriveMode::Unc))
        SaveAndroidDriveMode(AndroidDriveMode::Unc);  // what 0.6.3 wrote as a number (GetAndroidDriveMode)
    Settings::WriteDword(kGooglePlayIdKnownSetting, 0);  // until Android hands the ID to this host
    std::jthread registration = StartBridge([](std::stop_token stop) { RunRegistration(stop); });
    // This installation's own serial number for Android (host/Identity.h): DPAPI keeps its seed.
    std::jthread identity = StartBridge([](std::stop_token stop) { RunIdentity(stop); });
    // Android started with a screen lock shows no window until its PIN is entered: asked on
    // Windows (host/AndroidLock.h).
    std::jthread androidLock = StartBridge([](std::stop_token stop) { RunAndroidLock(stop); });
    // The PC's modem as Android's SIM, network and SMS (ends at once on a PC without one).
    std::jthread modem = StartBridge([](std::stop_token stop) { Tel::RunBridge(stop); });
    // The PC's Wi-Fi connection for Android's WifiManager (wifi/WifiBridge.h); read only.
    std::jthread wifi = StartBridge([](std::stop_token stop) { Wifi::RunBridge(stop); });
    // Windows' consent for WSA's microphone and camera: each change is a change notice, on which
    // the icon tells once that Windows blocks a device (install/Privacy.h).
    std::jthread privacy = StartBridge([](std::stop_token stop) { Install::WatchDeviceAccess(stop); });
    // Room for Android's data on its Windows drive: Android keeps to it, and the user is told before
    // it runs out (host/DataSpace.h).
    std::jthread dataSpace = StartBridge([](std::stop_token stop) { RunDataSpaceWatch(stop); });
    // Android apps installed from Windows (a double click on an .apk): this host relays them.
    std::jthread apps = StartBridge([](std::stop_token stop) { Apk::RunRelay(stop); });
    // A newer WSA-Next or Android release: the icon's dot (host/Updates.h).
    std::jthread updates = StartBridge([](std::stop_token stop) { RunUpdateCheck(stop); });
    std::atomic<bool> adbEnded{false};
    bool appsShown = false;  // Android apps were put back in the Start menu since this host started
    std::wstring appsPlace;  // where appsPlacing keeps them: kAppsHidden, a Start menu folder, or empty
    std::jthread bluetooth, nfc, elevation, adb, lastWindow, memoryReturn, keymapper, appsPlacing, androidDrive, windowsFolders, proxy;
    bool keymapperMapping = false;  // what the running keymapper was started with
    AndroidDriveMode driveMode = AndroidDriveMode::Off;
    ULONGLONG driveAsked = 0;  // since when a drive that is turned off waits for the last file to close
    std::wstring nfcReader;
    std::unique_ptr<Tray> tray;
    NotifyHostChanged();
    // A bridge that follows its setting: started when turned on, stopped (and joined) when off.
    auto follow = [](std::jthread& bridge, bool wanted, auto run) {
        if (wanted && !bridge.joinable()) {
            bridge = StartBridge(run);
        } else if (!wanted && bridge.joinable()) {
            bridge.request_stop();
            bridge.join();
            bridge = {};
        }
    };
    // The elevation bridge and what it tells Android: "su for root apps", Magisk mode or KernelSU-Next
    // mode, or - with root off but a mode Android has not dropped yet - only that it is off.
    // KernelSU-Next mode only for images that have its module: an older daemon would read the
    // manager APK as frames and drop the connection.
    auto bridgeMode = [] {
        const bool root = ElevationEnabled();
        const bool kernelSu = root && KernelSuEnabled() && Core::KernelSu::Installed().has_value();
        return Bio::Elevation::Mode{root && ElevationSuEnabled(), root && MagiskEnabled(), kernelSu,
                                    !root && (MagiskOffPending() || KernelSuOffPending())};
    };
    Bio::Elevation::Mode mode = bridgeMode();
    // A mode that is on whose APK is not here any more (an uninstall that kept Android's data takes
    // the folder): fetched again in the background, once per start of this host. Android keeps its
    // own copy meanwhile; the bridge hands it the new one at the next connection.
    std::jthread refetch;
    bool refetched = false;
    for (;;) {
        if (!refetched && ElevationEnabled() && (MagiskEnabled() || KernelSuEnabled())) {
            refetched = true;
            refetch = std::jthread([](std::stop_token stop) { RefetchRootApks(stop); });
        }
        follow(bluetooth, BluetoothEnabled(), [](std::stop_token stop) { (void)Bt::RunBridge(stop); });
        const auto reader = NfcReader();
        if (reader != nfcReader) {
            nfc.request_stop();
            if (nfc.joinable()) nfc.join();
            nfc = {};
            nfcReader = reader;
        }
        follow(nfc, NfcEnabled(), [reader](std::stop_token stop) { Nfc::RunBridge(stop, reader); });
        follow(lastWindow, StopWithLastWindowEnabled(), [](std::stop_token stop) { RunLastWindowWatch(stop); });
        follow(memoryReturn, ReturnMemoryEnabled(), [](std::stop_token stop) { RunMemoryReturn(stop); });
        // The keymapper also for the screenshot and mute keys alone, and for Android's mouse; started
        // anew when key maps are turned on or off, told when the keys or the mouse change.
        if (const bool mapping = KeymapperEnabled(); mapping != keymapperMapping) {
            follow(keymapper, false, [](std::stop_token) {});
            keymapperMapping = mapping;
        }
        follow(keymapper, keymapperMapping || !ScreenshotKey().empty() || !MuteKey().empty() || NativeMouseEnabled(),
               [mapping = keymapperMapping](std::stop_token stop) { Keymap::RunKeymapper(stop, mapping); });
        if (keymapper.joinable()) Keymap::NotifyKeysChanged(GetThreadId(keymapper.native_handle()));
        // Switching between drive letter and UNC must finish the old mapping first. While a program has
        // a file open there the drive stays, and the setting with it.
        const auto wantedDrive = GetAndroidDriveMode();
        if (wantedDrive == driveMode) driveAsked = 0;
        else {
            const DriveRelease released = ReleaseAndroidDrive();
            if (!driveAsked) driveAsked = GetTickCount64();
            if (released == DriveRelease::Gone) {
                follow(androidDrive, false, [](std::stop_token) {});
                driveMode = wantedDrive;
                driveAsked = 0;
            } else if (released == DriveRelease::Busy || GetTickCount64() - driveAsked >= kDriveReleaseMs) {
                driveAsked = 0;
                Bt::Log("android drive: a program uses it, it stays on");
                SaveAndroidDriveMode(driveMode);
                HostNotice(Text::Get(driveMode == AndroidDriveMode::Unc ? IDS_MI_ANDROID_UNC : IDS_MI_ANDROID_DRIVE), Text::Get(IDS_ERR_DRIVE_IN_USE));
            }
        }
        follow(androidDrive, driveMode != AndroidDriveMode::Off && AndroidDriveSupported(),
               [driveMode](std::stop_token stop) { RunAndroidDrive(stop, driveMode == AndroidDriveMode::Unc); });
        follow(windowsFolders, WindowsDrivesEnabled() || !WindowsFolders().empty(), [](std::stop_token stop) { RunWindowsFolders(stop); });
        follow(proxy, AndroidProxyEnabled(), [](std::stop_token stop) { Proxy::RunBridge(stop); });
        WindowsFoldersChanged();  // a running bridge sends Android a changed list
        // Android apps kept out of the Start menu and Settings while the setting is off, or kept in
        // their own Start menu folder (#53); back at once when neither is wanted any more (and at
        // the start, for what an earlier host left hidden).
        {
            const bool hide = !AppsInWindowsEnabled();
            const std::wstring place = hide ? std::wstring(kAppsHidden) : Install::AppsStartMenuFolder().wstring();
            if (appsPlacing.joinable() && place != appsPlace) {
                appsPlacing.request_stop();
                appsPlacing.join();
                appsPlacing = {};
            }
            if (!place.empty() && !appsPlacing.joinable()) {
                appsPlacing = StartBridge([hide](std::stop_token stop) { Apk::RunAppsPlacing(stop, hide); });
            } else if (place.empty() && (place != appsPlace || !appsShown)) {
                if (const unsigned n = Apk::PlaceAndroidApps(false)) Bt::Log("apps in Windows: {} shortcuts, entries or registrations shown again", n);
                appsShown = true;
            }
            appsPlace = place;
        }
        // adb on 127.0.0.1:58526 while WSA's developer mode is on. The relay ends at once while WSA's
        // own WsaClient holds the port (it serves adb itself then), and at the next adb client once
        // WSA Settings turned the mode off: each reload tries again.
        if (adbEnded.exchange(false) && adb.joinable()) {
            adb.join();
            adb = {};
        }
        follow(adb, Install::DeveloperMode(), [&adbEnded](std::stop_token stop) {
            Adb::RunRelay(stop);
            adbEnded = true;
        });
        if (const Bio::Elevation::Mode now = bridgeMode(); now != mode) {
            mode = now;
            if (elevation.joinable()) {  // reconnects below with the new settings
                elevation.request_stop();
                elevation.join();
                elevation = {};
            }
        }
        DebugModeFollow();
        Arm32Follow();
        follow(elevation, ElevationEnabled() || mode.cleanupOnly, [mode](std::stop_token stop) { Bio::Elevation::RunBridge(stop, mode); });
        if (TrayEnabled() && !tray) tray = std::make_unique<Tray>(stopEvent.get());
        else if (!TrayEnabled()) tray.reset();
        NotifyHostChanged();
        HANDLE events[4] = {stopEvent.get(), reloadEvent.get()};
        DWORD count = 2;
        if (registerEvent) events[count++] = registerEvent.get();
        const DWORD traffic = count;
        if (driveAsked) events[count++] = AndroidDriveTraffic();
        auto next = [&] {
            for (;;) {
                const ULONGLONG spent = driveAsked ? GetTickCount64() - driveAsked : 0;
                const DWORD left = !driveAsked ? INFINITE : spent < kDriveReleaseMs ? static_cast<DWORD>(kDriveReleaseMs - spent) : 0;
                const DWORD wait = WaitForMultipleObjects(count, events, FALSE, left);
                if (!driveAsked || wait != WAIT_OBJECT_0 + traffic || ReleaseAndroidDrive() != DriveRelease::Later) return wait;
            }
        };
        DWORD wait = next();
        while (registerEvent && wait == WAIT_OBJECT_0 + 2) {
            // The browser is opened through Explorer's COM objects: this thread needs COM.
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            RequestRegistration();
            if (SUCCEEDED(com)) CoUninitialize();
            wait = next();
        }
        if (driveAsked && (wait == WAIT_TIMEOUT || wait == WAIT_OBJECT_0 + traffic)) continue;  // the drive again, above
        if (wait != WAIT_OBJECT_0 + 1) break;
        const auto oldLanguage = Text::Current();
        Text::UseSaved();
        if (keymapper.joinable() && Text::Current() != oldLanguage)
            Keymap::NotifyLanguageChanged(GetThreadId(keymapper.native_handle()));
    }
    Bt::Log("host: stopping");
    // All are asked first and waited for after that: a bridge whose connection attempt is under way
    // (Android still boots) needs seconds to end, and one after the other they took longer than the
    // ten seconds Stop() and WSA-Next Setup give this process.
    for (std::jthread* bridge : {&usb, &hello, &registration, &identity, &androidLock, &modem, &wifi, &privacy, &dataSpace, &apps, &updates, &bluetooth,
                                 &nfc, &elevation, &adb, &lastWindow, &memoryReturn, &keymapper, &appsPlacing, &androidDrive, &windowsFolders,
                                 &proxy, &refetch, &systemShortcuts})
        bridge->request_stop();
    usb = {};
    tray.reset();
    keymapper = {};
    windowsFolders = {};
    lastWindow = {};
    memoryReturn = {};
    updates = {};
    elevation = {};  // stops and joins the bridges
    bluetooth = {};
    modem = {};
    apps = {};
    registration = {};
    hello = {};
    androidDrive = {};
    FinishDriveNotices();
    NotifyHostChanged();
    return 0;
}

bool Running() {
    const KernelHandle mutex(OpenMutexW(SYNCHRONIZE, FALSE, kMutex));
    return static_cast<bool>(mutex);
}

std::wstring Executable() {
    const std::filesystem::path installed = Core::HostFolder() / Config::kExeName;
    std::error_code ec;
    return std::filesystem::exists(installed, ec) ? installed.wstring() : ModulePath();
}

Result<> Start() {
    if (Running()) return {};
    if (InSessionZero()) {
        // From session 0 the host starts as WSA-Next Setup starts it: through the logon task, in the
        // user's session (a task whose host already runs ignores the request). A user who is not
        // logged on gets the host at the next logon.
        auto root = RootFolder();
        if (!root) return Fail(root.error());
        ComPtr<IRegisteredTask> task;
        if (FAILED((*root)->GetTask(Bstr(kAutostartTask), task.GetAddressOf()))) return {};
        VARIANT empty;
        VariantInit(&empty);
        ComPtr<IRunningTask> running;
        (void)task->Run(empty, running.GetAddressOf());
        return {};
    }
    const std::wstring exe = Executable();
    std::wstring command = std::format(L"\"{}\" host --background", exe);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    // The host outlives whatever starts it. The installer or the window may run in a job object
    // (a terminal's, a launcher's) that ends its processes with it, so the host leaves that job
    // where the job allows it, and stays in it only where the job refuses.
    constexpr DWORD kFlags = CREATE_NO_WINDOW | DETACHED_PROCESS;
    BOOL started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, kFlags | CREATE_BREAKAWAY_FROM_JOB, nullptr,
                                  nullptr, &si, &pi);
    if (!started && GetLastError() == ERROR_ACCESS_DENIED)
        started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, kFlags, nullptr, nullptr, &si, &pi);
    if (!started) return Fail(ErrorText(Text::Get(IDS_CTX_BT_START), GetLastError()));
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return {};
}

void Stop() {
    // Waiting for the host's mutex returns when the host has ended (it is then abandoned); release
    // and close it at once so that a new host can create it.
    const KernelHandle mutex(OpenMutexW(SYNCHRONIZE, FALSE, kMutex));
    if (!mutex) return;
    Signal(kStopEvent);
    const DWORD wait = WaitForSingleObject(mutex.get(), 10000);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) ReleaseMutex(mutex.get());
}

Result<> Restart() {
    Stop();
    return Start();
}

void Reload() {
    if (Running()) Signal(kReloadEvent);
}

bool BluetoothEnabled() { return Settings::ReadDword(kBluetoothSetting, 0) != 0; }

Result<> SetBluetoothEnabled(bool enabled) {
    Settings::WriteDword(kBluetoothSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return Start();
}

bool NfcEnabled() { return Settings::ReadDword(kNfcSetting, 0) != 0; }

std::wstring NfcReader() { return Settings::Read(kNfcReaderSetting); }

Result<> SetNfcEnabled(bool enabled) {
    if (enabled && !Signature::OfficialFeatures()) return Fail(Text::Get(IDS_SYS_BT_UNOFFICIAL));
    Settings::WriteDword(kNfcSetting, enabled ? 1 : 0);
    if (Running()) Reload();
    else if (enabled) return Start();
    return {};
}

void SetNfcReader(const std::wstring& reader) {
    Settings::Write(kNfcReaderSetting, reader);
    Reload();
}

Result<bool> SetDeveloperMode(bool enabled) {
    if (auto r = Install::SetDeveloperMode(enabled); !r) return std::unexpected(r.error());
    const bool live = Apk::ApplyDeveloperMode(enabled);
    if (Running()) Signal(kReloadEvent);  // the adb relay follows the setting
    else if (enabled) (void)Start();
    return live;
}

namespace {

// Magisk mode and KernelSU-Next mode keep the same three values each: the setting, an "off"
// Android has not confirmed yet, and the state Android last confirmed.
struct RootMode {
    const wchar_t* setting;
    const wchar_t* offPending;
    const wchar_t* inAndroid;  // 0 off, 1 on, kMagiskUnconfirmed
};
constexpr RootMode kMagiskMode{kMagiskSetting, kMagiskOffPendingSetting, kMagiskInAndroidSetting};
constexpr RootMode kKernelSuMode{kKernelSuSetting, kKernelSuOffPendingSetting, kKernelSuInAndroidSetting};

bool ModeEnabled(const RootMode& mode) { return Settings::ReadDword(mode.setting, 0) != 0; }

void SetMode(const RootMode& mode, bool enabled) {
    if (!enabled && ModeEnabled(mode)) Settings::WriteDword(mode.offPending, 1);
    if (enabled) Settings::WriteDword(mode.offPending, 0);
    Settings::WriteDword(mode.inAndroid, kMagiskUnconfirmed);
    Settings::WriteDword(mode.setting, enabled ? 1 : 0);
}

// Root as a whole on or off: a mode that is on follows it in Android, which has to confirm.
void FollowRoot(const RootMode& mode, bool root) {
    if (!ModeEnabled(mode)) return;
    if (!root) Settings::WriteDword(mode.offPending, 1);
    Settings::WriteDword(mode.inAndroid, kMagiskUnconfirmed);
}

void Confirm(const RootMode& mode, bool onInAndroid) {
    Settings::WriteDword(mode.inAndroid, onInAndroid ? 1 : 0);
    if (!onInAndroid && Settings::ReadDword(mode.offPending, 0) != 0) {
        Settings::WriteDword(mode.offPending, 0);
        Signal(kReloadEvent);  // a bridge that ran only to say so stops
    }
    NotifyHostChanged();  // the window restarts Android once Android has what it needs
}

std::optional<bool> InAndroid(const RootMode& mode) {
    const std::uint32_t state = Settings::ReadDword(mode.inAndroid, 0);
    if (state == kMagiskUnconfirmed) return std::nullopt;
    return state != 0;
}

Result<> ApplyRootModes() {
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return Start();
}

}  // namespace

bool ElevationEnabled() { return Settings::ReadDword(kElevationSetting, 0) != 0; }

Result<> SetElevationEnabled(bool enabled) {
    // Root off also turns Magisk or KernelSU-Next mode off in Android: the bridge stays until
    // Android confirms.
    FollowRoot(kMagiskMode, enabled);
    FollowRoot(kKernelSuMode, enabled);
    Settings::WriteDword(kElevationSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return Start();
}

bool DebugModeEnabled() { return Settings::ReadDword(kDebugModeSetting, 0) != 0; }

Result<> SetDebugModeEnabled(bool enabled) {
    Settings::WriteDword(kDebugModeSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return Start();
}

bool Arm32Enabled() { return Settings::ReadDword(kArm32Setting, 0) != 0; }

Result<> SetArm32Enabled(bool enabled) {
    Settings::WriteDword(kArm32Setting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return Start();
}

bool ElevationSuEnabled() { return Settings::ReadDword(kElevationSuSetting, 0) != 0; }

Result<> SetElevationSuEnabled(bool enabled) {
    Settings::WriteDword(kElevationSuSetting, enabled ? 1 : 0);
    if (Running()) Signal(kReloadEvent);
    return {};
}

bool MagiskEnabled() { return ModeEnabled(kMagiskMode); }

Result<> SetMagiskEnabled(bool enabled) {
    if (enabled && ModeEnabled(kKernelSuMode)) SetMode(kKernelSuMode, false);  // one of the two at a time
    SetMode(kMagiskMode, enabled);
    return ApplyRootModes();
}

bool MagiskOffPending() { return Settings::ReadDword(kMagiskOffPendingSetting, 0) != 0; }
void ConfirmMagisk(bool onInAndroid) { Confirm(kMagiskMode, onInAndroid); }
std::optional<bool> MagiskInAndroid() { return InAndroid(kMagiskMode); }

bool KernelSuEnabled() { return ModeEnabled(kKernelSuMode); }

Result<> SetKernelSuEnabled(bool enabled) {
    if (enabled && ModeEnabled(kMagiskMode)) SetMode(kMagiskMode, false);  // one of the two at a time
    SetMode(kKernelSuMode, enabled);
    return ApplyRootModes();
}

bool KernelSuOffPending() { return Settings::ReadDword(kKernelSuOffPendingSetting, 0) != 0; }
void ConfirmKernelSu(bool onInAndroid) { Confirm(kKernelSuMode, onInAndroid); }
std::optional<bool> KernelSuInAndroid() { return InAndroid(kKernelSuMode); }

std::uint32_t HelloRememberMinutes() { return Settings::ReadDword(kHelloRememberSetting, 0); }

void SetHelloRememberMinutes(std::uint32_t minutes) { Settings::WriteDword(kHelloRememberSetting, minutes); }

bool StopWithLastWindowEnabled() { return Settings::ReadDword(kStopWithLastWindowSetting, 0) != 0; }

Result<> SetStopWithLastWindow(bool enabled) {
    if (enabled)
        if (auto r = Install::SetKeepAndroidRunning(false); !r) return r;
    Settings::WriteDword(kStopWithLastWindowSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return enabled ? Start() : Result<>{};
}

bool ReturnMemoryEnabled() { return Settings::ReadDword(kReturnMemorySetting, 1) != 0; }

Result<> SetReturnMemory(bool enabled) {
    Settings::WriteDword(kReturnMemorySetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return enabled ? Start() : Result<>{};
}

bool KeepAndroidRunningEnabled() { return Install::KeepAndroidRunning(); }

Result<> SetKeepAndroidRunning(bool enabled) {
    if (auto r = Install::SetKeepAndroidRunning(enabled); !r) return r;
    return enabled && StopWithLastWindowEnabled() ? SetStopWithLastWindow(false) : Result<>{};
}

Result<> SetRunningMode(Install::SubsystemResources mode) {
    if (mode == Install::SubsystemResources::Continuous) return SetKeepAndroidRunning(true);
    return Install::SetWsaSubsystemResources(mode);
}

bool AndroidProxyEnabled() { return Settings::ReadDword(kAndroidProxySetting, 0) != 0; }

Result<> SetAndroidProxy(bool enabled) {
    Settings::WriteDword(kAndroidProxySetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return enabled ? Start() : Result<>{};
}

AndroidDriveMode GetAndroidDriveMode() {
    const DWORD value = Settings::ReadDword(kAndroidDriveSetting, 0);
    if (value == static_cast<DWORD>(AndroidDriveMode::Letter)) return AndroidDriveMode::Letter;
    return value == static_cast<DWORD>(AndroidDriveMode::Unc) || Settings::Read(kAndroidDriveSetting) == kAndroidDriveUnc ? AndroidDriveMode::Unc
                                                                                                                        : AndroidDriveMode::Off;
}

Result<> SetAndroidDrive(AndroidDriveMode mode) {
    // An older host would read the path without a letter as off: the one that runs beside this WSA-Next,
    // or the installed one, which Start() prefers.
    std::error_code ec;
    if (mode == AndroidDriveMode::Unc && !(Running() ? static_cast<bool>(KernelHandle(OpenEventW(SYNCHRONIZE, FALSE, kUncHost)))
                                                     : std::filesystem::equivalent(Executable(), ModulePath(), ec)))
        return Fail(Text::Get(IDS_ERR_DRIVE_HOST));
    const AndroidDriveMode before = GetAndroidDriveMode();
    SaveAndroidDriveMode(mode);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    if (mode == AndroidDriveMode::Off) return {};
    auto started = Start();
    if (!started) SaveAndroidDriveMode(before);  // nothing shares the storage: the setting says so
    return started;
}

bool AndroidDriveTaken(AndroidDriveMode mode, const std::wstring& before) {
    HKEY key = nullptr;
    const KernelHandle changed(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (before.empty() || RegOpenKeyExW(HKEY_CURRENT_USER, Config::kRegKey, 0, KEY_NOTIFY, &key) != ERROR_SUCCESS) return true;
    bool taken = true;
    const ULONGLONG begun = GetTickCount64();
    for (;;) {
        // Asked for before the values are read, so that no change between the two is missed.
        const LSTATUS armed = RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_LAST_SET, changed.get(), TRUE);
        taken = GetAndroidDriveMode() == mode;
        const ULONGLONG spent = GetTickCount64() - begun;
        if (!taken || AndroidDrivePath() != before || armed != ERROR_SUCCESS || spent >= kDriveAnswerMs) break;
        WaitForSingleObject(changed.get(), static_cast<DWORD>(kDriveAnswerMs - spent));
    }
    RegCloseKey(key);
    return taken;
}

Result<> ToggleAndroidDrive(AndroidDriveMode mode) {
    return SetAndroidDrive(GetAndroidDriveMode() == mode ? AndroidDriveMode::Off : mode);
}

bool WindowsDrivesEnabled() { return Settings::ReadDword(kWindowsDrivesSetting, 0) != 0; }

namespace {

// The host follows the shares: told when it runs, started when something is shared now.
Result<> ApplyWindowsShares() {
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return WindowsDrivesEnabled() || !WindowsFolders().empty() ? Start() : Result<>{};
}

}  // namespace

Result<> SetWindowsDrives(bool enabled) {
    Settings::WriteDword(kWindowsDrivesSetting, enabled ? 1 : 0);
    return ApplyWindowsShares();
}

std::vector<std::wstring> WindowsFolders() { return Settings::ReadList(kWindowsFoldersSetting); }

Result<> AddWindowsFolder(const std::wstring& path) {
    std::error_code ec;
    std::filesystem::path folder = std::filesystem::absolute(path, ec).lexically_normal();
    if (ec || !std::filesystem::is_directory(folder, ec)) return Fail(Text::Format(IDS_ERR_WINDOWS_FOLDER, path));
    std::wstring text = folder.wstring();
    if (text.size() > 3 && (text.back() == L'\\' || text.back() == L'/')) text.pop_back();  // "C:\Data\" -> "C:\Data"; "C:\" stays
    std::vector<std::wstring> folders = WindowsFolders();
    if (std::ranges::none_of(folders, [&](const std::wstring& f) { return _wcsicmp(f.c_str(), text.c_str()) == 0; })) {
        folders.push_back(text);
        Settings::WriteList(kWindowsFoldersSetting, folders);
    }
    return ApplyWindowsShares();
}

Result<> RemoveWindowsFolder(const std::wstring& path) {
    std::error_code ec;
    std::wstring normalized = std::filesystem::absolute(path, ec).lexically_normal().wstring();
    if (ec) normalized = path;
    while (normalized.size() > 3 && (normalized.back() == L'\\' || normalized.back() == L'/')) normalized.pop_back();
    std::vector<std::wstring> folders = WindowsFolders();
    std::erase_if(folders, [&](const std::wstring& f) {
        return _wcsicmp(f.c_str(), path.c_str()) == 0 || _wcsicmp(f.c_str(), normalized.c_str()) == 0;
    });
    Settings::WriteList(kWindowsFoldersSetting, folders);
    return ApplyWindowsShares();
}

bool KeymapperEnabled() { return Settings::ReadDword(kKeymapperSetting, 1) != 0; }

Result<> SetKeymapper(bool enabled) {
    Settings::WriteDword(kKeymapperSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return enabled ? Start() : Result<>{};
}

bool NativeMouseEnabled() { return Settings::ReadDword(kNativeMouseSetting, 0) != 0; }

Result<> SetNativeMouse(bool enabled) {
    Settings::WriteDword(kNativeMouseSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return enabled ? Start() : Result<>{};
}

bool KeepCameraEnabled() { return Settings::ReadDword(kKeepCameraSetting, 0) != 0; }

void SetKeepCamera(bool enabled) {
    Settings::WriteDword(kKeepCameraSetting, enabled ? 1 : 0);
    if (Running()) Signal(kReloadEvent);
}

namespace {

// A shortcut's key from the setting, in its canonical name; a name that cannot be one counts as none.
std::wstring ShortcutKey(const wchar_t* setting, const wchar_t* fallback) {
    const Keymap::Chord chord = Keymap::ShortcutChord(Settings::Read(setting, fallback));
    return chord.key ? Keymap::ChordName(chord.key, chord.mods) : std::wstring();
}

Result<> SetShortcutKey(const wchar_t* setting, const std::wstring& key, const std::wstring& other) {
    std::wstring name;
    if (!key.empty()) {
        const Keymap::Chord chord = Keymap::ShortcutChord(key);
        if (!chord.key) return Fail(Text::Format(IDS_ERR_SHORTCUT_KEY, key));
        name = Keymap::ChordName(chord.key, chord.mods);
        if (_wcsicmp(name.c_str(), other.c_str()) == 0) return Fail(Text::Format(IDS_ERR_SHORTCUT_TAKEN, name));
    }
    Settings::Write(setting, name);  // empty: no key (the default is only for no setting at all)
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return name.empty() ? Result<>{} : Start();
}

}  // namespace

std::wstring ScreenshotKey() { return ShortcutKey(kScreenshotKeySetting, kDefaultScreenshotKey); }
std::wstring MuteKey() { return ShortcutKey(kMuteKeySetting, kDefaultMuteKey); }
Result<> SetScreenshotKey(const std::wstring& key) { return SetShortcutKey(kScreenshotKeySetting, key, MuteKey()); }
Result<> SetMuteKey(const std::wstring& key) { return SetShortcutKey(kMuteKeySetting, key, ScreenshotKey()); }

namespace {

// A known folder's path, also before it exists (the first screenshot makes it); empty on failure.
std::wstring KnownFolderPath(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    std::wstring folder;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &path))) folder = path;
    CoTaskMemFree(path);
    return folder;
}

}  // namespace

std::wstring ScreenshotFolder() {
    if (std::wstring chosen = Settings::Read(kScreenshotFolderSetting); !chosen.empty()) return chosen;
    if (std::wstring folder = KnownFolderPath(FOLDERID_Screenshots); !folder.empty()) return folder;
    const std::wstring pictures = KnownFolderPath(FOLDERID_Pictures);
    return pictures.empty() ? std::wstring() : (std::filesystem::path(pictures) / L"Screenshots").wstring();
}

Result<> SetScreenshotFolder(const std::wstring& folder) {
    if (folder.empty()) {
        Settings::Write(kScreenshotFolderSetting, {});
        return {};
    }
    std::error_code ec;
    const std::filesystem::path chosen = std::filesystem::absolute(folder, ec).lexically_normal();
    if (!ec) std::filesystem::create_directories(chosen, ec);
    if (!std::filesystem::is_directory(chosen, ec)) return Fail(Text::Format(IDS_ERR_SCREENSHOT_FOLDER, folder));
    Settings::Write(kScreenshotFolderSetting, chosen.wstring());
    return {};
}

bool AppsInWindowsEnabled() { return Settings::ReadDword(kAppsInWindowsSetting, 1) != 0; }

Result<> SetAppsInWindows(bool shown) {
    Settings::WriteDword(kAppsInWindowsSetting, shown ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    if (!shown || !Install::AppsStartMenuFolder().empty()) return Start();  // the host keeps them out, or in their folder
    Apk::PlaceAndroidApps(false);                                           // nothing has to run for that
    return {};
}

std::wstring AppsFolder() {
    const std::wstring name = Settings::Read(Config::kAppsFolderSetting);
    return Install::IsAppsFolderName(name) ? name : std::wstring();
}

Result<> SetAppsFolder(const std::wstring& name) {
    if (!name.empty() && !Install::IsAppsFolderName(name)) return Fail(Text::Get(IDS_APPS_FOLDER_BAD));
    const std::filesystem::path before = Install::AppsStartMenuFolder();
    Settings::Write(Config::kAppsFolderSetting, name);
    // The folder chosen before gives its shortcuts back to the Start menu (the host takes them on to
    // the new folder) and goes once it is empty. Only the letter case changed: the same folder.
    if (const std::filesystem::path now = Install::AppsStartMenuFolder();
        !before.empty() && _wcsicmp(before.c_str(), now.c_str()) != 0)
        Apk::ReleaseAppsFolder(before);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    if (!name.empty() && AppsInWindowsEnabled()) return Start();  // the host moves them as WsaClient writes them
    return {};
}

bool TrayEnabled() { return Settings::ReadDword(kTraySetting, 1) != 0; }

Result<> SetTrayEnabled(bool enabled) {
    Settings::WriteDword(kTraySetting, enabled ? 1 : 0);
    if (Running()) Signal(kReloadEvent);
    return {};
}

bool AutostartEnabled() {
    auto root = RootFolder();
    if (!root) return false;
    ComPtr<IRegisteredTask> task;
    if (FAILED((*root)->GetTask(Bstr(kAutostartTask), task.GetAddressOf()))) return false;
    // Turned off in Windows' Task Scheduler, the task is still there: the whole of it disabled, or
    // its logon trigger disabled or deleted (#271).
    VARIANT_BOOL enabled = VARIANT_FALSE;
    if (FAILED(task->get_Enabled(&enabled)) || enabled == VARIANT_FALSE) return false;
    ComPtr<ITaskDefinition> definition;
    ComPtr<ITriggerCollection> triggers;
    LONG count = 0;
    if (FAILED(task->get_Definition(definition.GetAddressOf())) || FAILED(definition->get_Triggers(triggers.GetAddressOf())) ||
        FAILED(triggers->get_Count(&count)))
        return true;  // enabled, as far as Windows says
    for (LONG i = 1; i <= count; ++i) {
        ComPtr<ITrigger> trigger;
        if (SUCCEEDED(triggers->get_Item(i, trigger.GetAddressOf())) && SUCCEEDED(trigger->get_Enabled(&enabled)) && enabled != VARIANT_FALSE)
            return true;
    }
    return false;
}

Result<> SetAutostart(bool enable) {
    auto root = RootFolder();
    if (!root) return Fail(root.error());
    (void)(*root)->DeleteTask(Bstr(kOldAutostartTask), 0);
    if (!enable) {
        const HRESULT hr = (*root)->DeleteTask(Bstr(kAutostartTask), 0);
        if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND))
            return Fail(ErrorText(Text::Get(IDS_CTX_BT_TASK), static_cast<unsigned long>(hr)));
        return {};
    }
    const std::wstring user = XmlEscape(CurrentUser());
    const std::wstring xml = std::format(
        LR"(<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.4" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo><Description>Starts WSA-Next's background host at logon: Bluetooth, Windows Hello, the clipboard, files and the rest for Android. To turn it off for good, also across updates: WSA-Next, Android, Running in the background, Start with Windows.</Description></RegistrationInfo>
  <Triggers><LogonTrigger><Enabled>true</Enabled><UserId>{0}</UserId></LogonTrigger></Triggers>
  <Principals><Principal id="Author"><UserId>{0}</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <AllowStartOnDemand>true</AllowStartOnDemand>
    <Priority>7</Priority>
  </Settings>
  <Actions Context="Author"><Exec><Command>"{1}"</Command><Arguments>host --background</Arguments></Exec></Actions>
</Task>
)",
        user, XmlEscape(Executable()));
    VARIANT empty;
    VariantInit(&empty);
    ComPtr<IRegisteredTask> task;
    const HRESULT hr = (*root)->RegisterTask(Bstr(kAutostartTask), Bstr(xml), TASK_CREATE_OR_UPDATE, empty, empty,
                                             TASK_LOGON_INTERACTIVE_TOKEN, empty, task.GetAddressOf());
    if (FAILED(hr)) return Fail(ErrorText(Text::Get(IDS_CTX_BT_TASK), static_cast<unsigned long>(hr)));
    return {};
}

}  // namespace WN::Host
