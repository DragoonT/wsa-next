// WSA-Next © 2026 Marek Wesołowski - wesmar
// What WSA leaves in Windows outside its package registration. Removing the package takes its own
// registry and files with it, but WsaClient also writes, per user and on its own:
//   - a Start menu shortcut for every Android app (WsaClient.exe /launch wsa://<app>)
//   - an "Installed apps" entry for every Android app (HKCU ...\Uninstall\<app>), its
//     RegisteredApplications value and its file and link associations (HKCU\Software\Classes\wsa.*)
//   - notification settings of every Android app (<family>!<app>)
// and Windows keeps per-app records of its own (tiles, window sizes, privacy consent, the resource
// cache of the install folder, compatibility and "friendly name" caches of its executables).
// RemoveTraces touches none of them while a WSA package is still registered: they belong to it.
// RemoveAndroidAppTraces takes only those of one app that Android no longer has.
#pragma once
#include "support/Common.h"
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace WN::Install {

struct TraceReport {
    unsigned shortcuts = 0;  // .lnk files deleted
    unsigned keys = 0;       // registry keys deleted (with their subkeys)
    unsigned values = 0;     // registry values deleted
};

// Removes the per-user traces listed above. `folder` is the install folder (Windows caches entries
// under its path). Never fails as a whole: what cannot be removed is reported through `log`.
TraceReport RemoveTraces(const std::filesystem::path& folder, const LogFn& log);

// %LOCALAPPDATA%\Packages\<family>: the Android data disk (apps, accounts, files) and WSA's state.
std::filesystem::path PackageDataFolder();

// WSA's copies of the APKs it verified. At an app install or update that Android verifies (Google
// Play's, Android's package installer), Microsoft's UserApp copies each APK of it to
// LocalCache\SharedTemp\quarantine ("qua*.tmp") for WsaClient to check. WsaClient deletes the copy
// of an app in one APK, but leaves every copy of an app in several (split APKs, nearly all apps from
// Google Play): 79 files for one app, 1847 files and 10.6 GB in two weeks on a test PC (D#235).
// Deletes the ones made before `before` (FILETIME units), a time when WSA's VM did not run, so that
// no check can still read them; one in use stays. Returns how many went and their size.
struct ApkCopies {
    unsigned files = 0;
    std::uint64_t bytes = 0;
};
ApkCopies RemoveVerifiedApkCopies(std::uint64_t before);

// Android's own apps that WsaClient leaves out of the Android apps it lists, and WSA-Next puts in
// the Start menu: Settings, and Files, Android's file manager (D#103).
inline constexpr wchar_t kAndroidSettingsPackage[] = L"com.android.settings";
inline constexpr wchar_t kAndroidFilesPackage[] = L"com.android.documentsui";

// A Start menu entry for one of them: this user's, in the same form as WsaClient's entries
// (execution alias, "/launch wsa://<package>", AppUserModelID <package>). `name` is the entry's
// name; the icon is `iconFile`, icon number `iconIndex`. An earlier entry for the package (another
// language) is replaced. Removed by RemoveSystemAppShortcut, found by its target, whatever its name.
Result<> CreateSystemAppShortcut(const std::wstring& package, const std::wstring& name, const std::filesystem::path& iconFile, int iconIndex);
void RemoveSystemAppShortcut(const std::wstring& package);
// Whether this user has such an entry: in the Start menu, the folder of Android apps or among the
// hidden ones.
[[nodiscard]] bool HasSystemAppShortcut(const std::wstring& package);

// "Send to > <name>" for this user (#93): `exe` share, to which Explorer adds the selected files, all
// of them in one process; WSA-Next then asks for the Android app (gui/ShareMenu.h). An earlier entry
// (another language) is replaced. Removed by RemoveSendToShortcut, found by target and arguments.
Result<> CreateSendToShortcut(const std::wstring& name, const std::filesystem::path& exe);
void RemoveSendToShortcut();

// The Android apps WsaClient keeps records of in Windows (an "Installed apps" entry, a link or file
// association, an icon in WSA's package data): their package names, read without Android.
std::vector<std::wstring> AndroidAppTraces();
// `text` can be an Android package name: letters, digits, '_', two or more parts between single dots.
[[nodiscard]] bool AndroidPackageName(std::wstring_view text);
// An Android app that WSA can open by its package name, read without Android: one with WsaClient's
// "Installed apps" entry (it writes one for every app with a launcher entry, hidden from Settings or
// not, #51), or Android's Settings or Files, which WSA-Next gives Start menu entries of their own.
[[nodiscard]] bool AndroidAppListed(const std::wstring& package);
// Removes WsaClient's records of the Android app `package`: its "Installed apps" entry with its
// RegisteredApplications value, its link and file associations (wsa.* ProgIDs and the "Open with"
// references to them), its notification settings and its icons in WSA's package data. WsaClient
// leaves them behind when an app is removed (#40); call it only for a package Android does not have.
void RemoveAndroidAppTraces(const std::wstring& package);

// Android apps kept out of Windows (setting "AppsInWindows" off, Apk::RunAppsHiding; #51).
// %LOCALAPPDATA%\WSA-Next\Hidden apps: WsaClient's Start menu shortcuts moved out of the Start menu
// (WSA-Next's apps panel still lists and starts them from here).
std::filesystem::path HiddenShortcutsFolder();
// The Start menu folder chosen for the shortcuts of Android apps (setting "AppsFolder", #53): the
// Start menu's Programs folder \ <name>. Empty when there is none (they stay in the Start menu).
std::filesystem::path AppsStartMenuFolder();
// A usable name for it: one folder name without the characters Windows refuses in file names,
// not "." or "..", without a leading or trailing space or a trailing dot, at most 80 characters,
// and not the Startup folder.
bool IsAppsFolderName(std::wstring_view name);
// `hide`: WsaClient's "Installed apps" entries of Android apps get SystemComponent=1, which hides
// an entry from Settings > Apps and Programs and Features, and their RegisteredApplications values
// (Settings > Default apps) move under WSA-Next's settings. False puts back only what an earlier
// call took. Returns how many entries and values changed.
unsigned HideAndroidAppEntries(bool hide);

// Removing WSA's package takes WsaClient's records of the Android apps with it, also when the data
// stays: Windows deletes what a packaged app wrote (the Start menu shortcuts, "Installed apps"
// entries, link and file associations, the apps' icons in the package data) and the package's
// privacy consent (microphone, camera, location). Told to (ForgetPopulatedApps), WsaClient writes
// them again only for the apps the user installed, not for Android's own such as Google Play
// (#226). KeepAppRecords copies them under WSA-Next's settings and to %LOCALAPPDATA%\WSA-Next\Kept
// apps before such a removal; RestoreAppRecords puts back what is missing after the next
// registration and drops the copies; DropAppRecords drops them when the data goes too.
// KeepAppRecords says whether WsaClient had made "Installed apps" entries, a sign it had made the
// other records too.
bool KeepAppRecords();
// `installed`: only the records of these packages (nullptr: of all). `drop` false: the copies stay.
void RestoreAppRecords(const std::set<std::wstring>* installed = nullptr, bool drop = true);
void DropAppRecords();
// The privacy consent among the copies goes, the rest stays: for copies made while the package keeps
// its consent, which the user may change before they are put back.
void DropKeptConsent();
// Total size of the files below `folder` (0 when it does not exist).
std::uint64_t FolderSize(const std::filesystem::path& folder);

// Deletes `path` (file or folder tree). Disks of a VM that has just stopped may stay locked for a
// few seconds, so locked files are retried for up to `seconds`.
Result<> DeleteWithRetry(const std::filesystem::path& path, int seconds = 20);

}  // namespace WN::Install
