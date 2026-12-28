// WSA-Next © 2026 Marek Wesołowski - wesmar
// Installing an Android app from Windows, without developer mode or adb:
//
//   WSA-Next.exe (the user's, not elevated) --named pipe--> background host (elevated)
//     --Hyper-V socket, vsock port "WSAP"--> wsa-elevated in Android --> the package manager
//
// The background host only relays: it finds the VM (starting Android when it is not running),
// connects, and passes the bytes both ways. It never opens a file for the client: the client
// reads the app itself and sends its bytes. Elevated and without a host (an unsigned build), the
// client connects to Android itself. The protocol: android/device/wsa/wsa_x86_64/elevate/protocol.h.
#pragma once
#include "apk/Bundle.h"
#include "support/Common.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <vector>

namespace WN::Apk {

inline constexpr std::uint32_t kInstallPort = 0x57534150;  // "WSAP"

enum class Stage { Connecting, StartingAndroid, Sending, Installing };
using StageFn = std::function<void(Stage stage, std::uint64_t done, std::uint64_t total)>;

// Installs (or updates) the app; the package manager's message when it is installed.
Result<std::wstring> Install(const Bundle& bundle, const StageFn& progress, std::stop_token stop);

struct InstalledVersion {
    std::uint64_t code = 0;
    std::wstring name;
};

// The version of `package` installed in Android, asked only while Android runs (WSA is not
// started for it) and without waiting for another installation. `known` false: no answer
// (Android off or starting, an older release without the query); true and nullopt: not installed.
std::optional<InstalledVersion> QueryInstalled(const std::wstring& package, bool& known);

// The user's apps (not the image's), for WSA-Next.exe apps / uninstall-apk / clear-data and the
// apps panel. Android is started when it is not running, as for an installation - unless
// `startAndroid` is false (the panel): then an Android that does not run is an error.
struct AppEntry {
    std::wstring package;
    std::uint64_t versionCode = 0;
    std::wstring label;  // from WSA's Start menu shortcut of the app, else as Android names it
};
Result<std::vector<AppEntry>> ListApps(std::stop_token stop, bool startAndroid = true);

// The apps WSA put in the Start menu (WsaClient writes "<label>.lnk" running "WsaClient /launch
// wsa://<package>" for every app with a launcher entry, built in or not), and those WSA-Next moved
// out of it (apk/AppsInWindows.h). Read without Android.
struct LauncherApp {
    std::wstring package, label;
    std::filesystem::path shortcut;
    std::filesystem::path icon;  // the shortcut's icon file
    int iconIndex = 0;
    bool wsaAlias = false;
};
std::vector<LauncherApp> LauncherApps();
// The same, read from one folder only.
std::vector<LauncherApp> LauncherAppsIn(const std::filesystem::path& folder);
// The apps Android can open, its own included, by package name with Android's name for them (empty
// when it has none), whether WsaClient made a shortcut or not (#312). Asked only while Android runs;
// nothing when it does not say (still starting or locked, or an image from before the question).
std::optional<std::map<std::wstring, std::wstring>> LaunchableApps(std::stop_token stop);
// Every installed package, Android's own included; nothing when Android does not run or the answer
// is not the whole one.
std::optional<std::set<std::wstring>> InstalledPackages(std::stop_token stop);
// While Android runs, remove WSA shortcuts and WsaClient's other records (Install::AndroidAppTraces)
// whose packages are absent from its complete package list.
void ReconcileLauncherApps(std::vector<LauncherApp>& apps, std::stop_token stop);
// The package manager's message ("Success").
Result<std::wstring> UninstallApp(const std::wstring& package, std::stop_token stop);
Result<std::wstring> ClearAppData(const std::wstring& package, std::stop_token stop);
// Text or a link to an app as Android's Share does it (D#120), Android started first when it does not
// run. A link goes to an app that takes no shared text as one to open.
inline constexpr std::size_t kMaxSharedText = 64 * 1024;  // bytes of UTF-8
Result<> ShareText(const std::wstring& package, const std::wstring& text, std::stop_token stop);
// Google's answer for this device's ID at the check-in a refresh starts.
struct GoogleAnswer {
    std::wstring id;          // the device ID that checked in; empty from an Android release that does not tell
    bool allowed = false;     // Google lets the ID in now
    std::uint64_t until = 0;  // allowed: until when, ms since 1970 (0 unknown); short without a registration
};
// Has Play services check in with Google at once, then stops Google Play Store and Play services
// and clears only their local compliance verdicts. Remembers Google's answer for the Google Play
// row of the window and of `status` (kGooglePlayAnswerSetting).
Result<GoogleAnswer> RefreshGooglePlay(std::stop_token stop);

// WSA's developer mode applied to a running Android at once, as WSA's own switch does it
// (Developer options and adb; adbd listens on vsock 5555). False when Android does not run or is
// still starting, or its release has no such request: WSA applies the setting at Android's start.
bool ApplyDeveloperMode(bool enabled);

// Whether the background host of this session takes installations (its pipe exists).
[[nodiscard]] bool HostListening();

// The background host's side: serves the pipe of its session until `stop`.
void RunRelay(std::stop_token stop);

}  // namespace WN::Apk
