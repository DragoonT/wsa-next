// WSA-Next © 2026 Marek Wesołowski - wesmar
// The Windows side of WSA-Next's Android integration: one background process of the user's
// session, "WSA-Next.exe host --background", running
//   the Windows Hello bridge   always: Android's fingerprint sensor (src/biometrics); it answers
//                              "not available" while Windows Hello is not set up
//   the Bluetooth bridge       while Bluetooth for Android is on (setting "Bluetooth", src/bluetooth)
//   the elevation bridge       while root for Android apps is on (setting "Elevation"): every
//                              request confirmed with Windows Hello (src/biometrics)
//   the look for updates       a newer WSA-Next or Android release (host/Updates.h): a dot on the
//                              notification-area icon
//   the look at the drive      free space where Android's data is (host/DataSpace.h): Android keeps
//                              to it, and the user is warned before it runs out
//   the last-window watch      while "Stop WSA when the last Android window closes" is on
//                              (setting "StopWithLastWindow", host/LastWindow.h)
//   the keymapper              while it is on (setting "Keymapper", on by default; src/keymap): keys
//                              and the mouse as fingers for games that have a key map; and while
//                              a screenshot or mute key is set, those keys (keymap/Shortcuts.h)
//   Android apps out of Windows while "AppsInWindows" is off (on by default; apk/AppsInWindows.h):
//                              WsaClient's Start menu shortcuts and Settings > Apps entries hidden;
//                              or, with "AppsFolder" set, the shortcuts kept in that Start menu folder
// One instance per session (named mutex). The window and the command line control it through
// named events (stop, reload settings); the Task Scheduler task "WSA-Next" starts it at logon with
// the highest privileges (both bridges need administrator rights). Closing the window does not
// stop it: Android keeps its Bluetooth and fingerprint.
#pragma once
#include "support/Common.h"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace WN::Install {
enum class SubsystemResources;
}

namespace WN::Host {

inline constexpr wchar_t kAutostartTask[] = L"WSA-Next";

// Body of "host --background". Returns at once when another instance already runs.
int RunBackground();

[[nodiscard]] bool Running();
Result<> Start();    // starts it unless it runs (the caller is elevated, so is the child)
void Stop();         // asks it to stop and waits until it has
Result<> Restart();  // from the installed WSA-Next.exe (after an update of it)
void Reload();       // the running host reads its settings again (and its icon redraws)

// The WSA-Next.exe the host and its logon task run: the installed copy in %ProgramFiles%\WSA-Next
// (only administrators may change it) when there is one, otherwise this executable.
[[nodiscard]] std::wstring Executable();

// Bluetooth for Android: the setting, applied to the running host (started if needed).
[[nodiscard]] bool BluetoothEnabled();
Result<> SetBluetoothEnabled(bool enabled);

// NFC for Android: reader/writer, off by default. An empty reader name selects contactless readers.
[[nodiscard]] bool NfcEnabled();
std::wstring NfcReader();
Result<> SetNfcEnabled(bool enabled);
void SetNfcReader(const std::wstring& reader);

// WSA's developer mode (adb) from WSA-Next, without restarting Android: the setting WSA reads at
// Android's start (DeveloperModeEnabled, the one WSA Settings switches), applied to a running
// Android at once, and this host's adb relay on 127.0.0.1:58526, which follows the setting.
// True when a running Android took it at once.
Result<bool> SetDeveloperMode(bool enabled);

// Root for Android apps, each request confirmed with Windows Hello (setting "Elevation", off by
// default): applied to the running host like Bluetooth.
[[nodiscard]] bool ElevationEnabled();
Result<> SetElevationEnabled(bool enabled);

// Android's debug mode (host/DebugMode.h; setting "DebugMode", off by default): "adb root" and
// debuggable apps for developers. Root for apps has it on by itself. Applied to the running host.
Result<> SetDebugModeEnabled(bool enabled);

// 32-bit ARM apps on Windows on ARM (host/Arm32.h; setting "Arm32", off by default), from Android's next
// start. Applied to the running host.
Result<> SetArm32Enabled(bool enabled);

// "su for root apps" (setting "ElevationSu", off): while root is on, Android also offers apps the
// name su (a link to 0) - root apps work, and root checks of other apps see it too.
[[nodiscard]] bool ElevationSuEnabled();
Result<> SetElevationSuEnabled(bool enabled);

// Magisk mode (setting "ElevationMagisk", off; core/Magisk.h): with root for apps on, Android
// starts the official Magisk before zygote - su for the apps granted in Magisk, Zygisk, modules. The
// bridge hands Android the APK and the switch; it takes effect at Android's next start. Turning
// it off (or root as a whole) is kept as pending until Android confirms the flag is gone, and the
// bridge keeps running for that alone (answering every root request with "denied").
[[nodiscard]] bool MagiskEnabled();
Result<> SetMagiskEnabled(bool enabled);
[[nodiscard]] bool MagiskOffPending();
void ConfirmMagisk(bool onInAndroid);  // the bridge, with the state Android reports
// Android's last confirmation: Magisk at its next start or not; nullopt while a change waits for it.
[[nodiscard]] std::optional<bool> MagiskInAndroid();

// KernelSU-Next mode (setting "ElevationKernelSu", off; core/KernelSu.h), the same way: with root for
// apps on, Android loads its kernelsu.ko and starts the official manager's ksud before zygote. One
// of Magisk and KernelSU-Next at a time: turning one on turns the other off.
[[nodiscard]] bool KernelSuEnabled();
Result<> SetKernelSuEnabled(bool enabled);
[[nodiscard]] bool KernelSuOffPending();
void ConfirmKernelSu(bool onInAndroid);
[[nodiscard]] std::optional<bool> KernelSuInAndroid();

// How long a Windows Hello verification is remembered for Android apps that ask for a fingerprint
// (setting "HelloRemember", in minutes; 0 = ask every time, the default; kHelloUntilLocked = until
// Windows is locked). Locking Windows, signing out or disconnecting always forgets it. Read by the
// Windows Hello bridge for every request; root for Android apps (the elevation bridge) always asks.
inline constexpr std::uint32_t kHelloUntilLocked = 0xFFFFFFFF;
[[nodiscard]] std::uint32_t HelloRememberMinutes();
void SetHelloRememberMinutes(std::uint32_t minutes);

// Stop WSA when the last Android window closes (setting "StopWithLastWindow", off by default;
// host/LastWindow.h): applied to the running host like Bluetooth.
[[nodiscard]] bool StopWithLastWindowEnabled();
Result<> SetStopWithLastWindow(bool enabled);

// Unused memory back to Windows (setting "ReturnMemory", on by default; host/MemoryReturn.h):
// applied to the running host like Bluetooth.
[[nodiscard]] bool ReturnMemoryEnabled();
Result<> SetReturnMemory(bool enabled);

// Keep Android running in the background (D#117, WSA's "Continuous" resources,
// Install::KeepAndroidRunning). It and stopping WSA with the last window exclude each other:
// turning one on turns the other off.
[[nodiscard]] bool KeepAndroidRunningEnabled();
Result<> SetKeepAndroidRunning(bool enabled);
// One of WSA's three modes (Install::SubsystemResources); Continuous is SetKeepAndroidRunning(true).
Result<> SetRunningMode(Install::SubsystemResources mode);

// The keymapper for games (setting "Keymapper", on by default; src/keymap/Session.h): applied to
// the running host like Bluetooth. It does nothing for an app without a key map.
[[nodiscard]] bool KeymapperEnabled();
Result<> SetKeymapper(bool enabled);

// Android's own mouse for games that capture it (#140, setting "NativeMouse", off by default;
// keymap/Session.cpp): Android gets a relative mouse device, and while an app there has pointer
// capture the Windows cursor is held in its window and the mouse goes to Android as a mouse.
// Off by default: games that see a mouse can switch their controls. Applied to the running host.
[[nodiscard]] bool NativeMouseEnabled();
Result<> SetNativeMouse(bool enabled);
// The key map's camera is as it was left when a game comes back to the front (keymap/Session.cpp).
[[nodiscard]] bool KeepCameraEnabled();
void SetKeepCamera(bool enabled);

// Two keys over the Android app in front (D#216, keymap/Shortcuts.h), with the keymapper on or off:
// a screenshot of the app (setting "ScreenshotKey", Ctrl+Shift+S by default) and WSA's sound off
// and on in Windows ("MuteKey", Ctrl+Shift+M). A key is named as key maps name it, alone or with
// Ctrl and Shift; empty: no key. Applied to the running host like Bluetooth. Setting one checks
// it can be such a key and is not the other one's.
inline constexpr wchar_t kDefaultScreenshotKey[] = L"Ctrl+Shift+S";
inline constexpr wchar_t kDefaultMuteKey[] = L"Ctrl+Shift+M";
[[nodiscard]] std::wstring ScreenshotKey();
Result<> SetScreenshotKey(const std::wstring& key);
[[nodiscard]] std::wstring MuteKey();
Result<> SetMuteKey(const std::wstring& key);
// Where the screenshots go (setting "ScreenshotFolder"; by default Windows' Screenshots folder,
// Pictures\Screenshots). Empty sets the default again; another folder is made if missing.
[[nodiscard]] std::wstring ScreenshotFolder();
Result<> SetScreenshotFolder(const std::wstring& folder);

// Android storage in Windows (setting "AndroidDrive", off by default, see host/Share.h),
// applied to the running host like Bluetooth. Needs Windows 11 24H2 (Host::AndroidDriveSupported).
enum class AndroidDriveMode : std::uint32_t { Off = 0, Letter = 1, Unc = 2 };
[[nodiscard]] AndroidDriveMode GetAndroidDriveMode();
Result<> SetAndroidDrive(AndroidDriveMode mode);
// For the command line, after SetAndroidDrive: waits until the running host has let go of the drive that
// was at `before`. False: a program has a file open there, and the host put the setting back.
[[nodiscard]] bool AndroidDriveTaken(AndroidDriveMode mode, const std::wstring& before);
Result<> ToggleAndroidDrive(AndroidDriveMode mode);

// Android follows the proxy Windows uses (setting "AndroidProxy", off by default; proxy/ProxyBridge.h,
// D#112): applied to the running host like Bluetooth.
[[nodiscard]] bool AndroidProxyEnabled();
Result<> SetAndroidProxy(bool enabled);

// Windows drives and folders in Android, at /sdcard/PC (host/Folders.h): every local drive (setting
// "WindowsDrives", off by default) and the folders added (setting "WindowsFolders", none by default),
// applied to the running host like Bluetooth. A folder is added by its full path once; adding one
// that does not exist is an error.
[[nodiscard]] bool WindowsDrivesEnabled();
Result<> SetWindowsDrives(bool enabled);
[[nodiscard]] std::vector<std::wstring> WindowsFolders();
Result<> AddWindowsFolder(const std::wstring& path);
Result<> RemoveWindowsFolder(const std::wstring& path);

// Android apps in the Start menu and in Settings > Apps (setting "AppsInWindows", on by default;
// apk/AppsInWindows.h, #51). Off: the host keeps them out as WsaClient writes them (it is started
// for that); on again: back at once, also without a running host. The apps stay in Android.
[[nodiscard]] bool AppsInWindowsEnabled();
Result<> SetAppsInWindows(bool shown);

// The Start menu folder of Android apps (setting "AppsFolder", none by default; #53): the host moves
// WsaClient's shortcuts of Android apps (and Android's Settings) into the Start menu's Programs
// folder \ `name` as WsaClient writes them. Empty: none, the shortcuts go back to the Start menu
// itself and the folder goes once nothing else is in it. A name Install::IsAppsFolderName refuses
// is an error.
[[nodiscard]] std::wstring AppsFolder();
Result<> SetAppsFolder(const std::wstring& name);

// The host's icon in the notification area (setting "Tray", on by default; src/host/Tray.h).
[[nodiscard]] bool TrayEnabled();
Result<> SetTrayEnabled(bool enabled);

// Start with Windows: the logon task for the current user. A task the user disabled in Windows' Task
// Scheduler counts as off, so an update leaves it alone.
[[nodiscard]] bool AutostartEnabled();
Result<> SetAutostart(bool enable);

}  // namespace WN::Host
