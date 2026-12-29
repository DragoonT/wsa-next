// WSA-Next © 2026 Marek Wesołowski - wesmar
// The WSA package in Windows: finding it, its dependencies, registering the unpacked folder,
// shutting WSA down and starting it. Calls block; run them on a worker thread (not the UI's STA).
#pragma once
#include "host/Guest.h"
#include "support/Common.h"
#include "support/Handle.h"
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace WN::Install {

struct PackageInfo {
    std::wstring fullName;
    std::wstring version;            // "2407.40000.4.0"
    std::filesystem::path location;  // folder the package was registered from; empty: that folder is gone
    bool developmentMode = false;    // registered from a folder (ours or another unpacked build)
};

// The WSA package of the current user, if any.
std::optional<PackageInfo> FindWsa();
// WSA is registered, from a folder that exists and is not `folder`.
[[nodiscard]] bool RegisteredElsewhere(const std::filesystem::path& folder);

// WSA registered for another Windows user of this PC and not for the current one: that user's
// account name and the folder it was registered from. Windows lets one user at a time register
// an unpacked package (a second one gets 0x80073CFB). Administrator; nullopt without the right.
struct OtherRegistration {
    std::wstring sid;   // "S-1-5-21-..."
    std::wstring user;
    std::filesystem::path location;
};
std::optional<OtherRegistration> FindWsaOfOtherUser();

// Two Windows accounts in one session: a standard user approved the UAC prompt with an administrator's
// password, so this process is the administrator's while the desktop is the user's. WSA registered here
// would be the administrator's and could not start on this desktop (#69, #291). nullopt when they are
// the same account, or without a desktop (a service, ssh).
struct TwoAccounts {
    std::wstring mine;         // the account this process runs as
    std::wstring desktopSid;   // the one signed in
    std::wstring desktop;
};
std::optional<TwoAccounts> FindTwoAccounts();

// Installs the dependency packages named in <folder>\AppxManifest.xml (VCLibs, UI.Xaml) from the
// "<Name>_<arch>.appx" files next to it (Config::kArch), when the installed version is older than required.
Result<> InstallDependencies(const std::filesystem::path& folder, const LogFn& log);

// Registers <folder>\AppxManifest.xml in development mode (the package keeps Microsoft's identity;
// an existing registration is updated in place and the user's data stays).
Result<> Register(const std::filesystem::path& folder, const LogFn& log);

// Web links in Windows (#135, D#267). WsaClient hands Windows the sites the installed Android apps
// open (youtube.com, google.com...: 146 on one PC), and Windows then opens every such link in WSA
// without asking, also with WSA turned off in Settings > Apps > Apps for websites, which knows only
// the package's one fixed host. All of them hang on one extension of the package's manifest
// (windows.appUriHandler): off puts it in a comment of <folder>\AppxManifest.xml, and Windows knows
// no app for these sites. The file is the setting, so an update asks it before its own manifest
// replaces it. True without a manifest.
[[nodiscard]] bool WebLinks(const std::filesystem::path& folder);
// Only the file, for the installer, which registers the package after it.
Result<> WriteWebLinks(const std::filesystem::path& folder, bool enabled);
// The file and the registration of the WSA in use, and for off what Windows and WsaClient remember of
// the sites; WSA is stopped first. Needs an administrator.
Result<> SetWebLinks(bool enabled);
// "WSA-Next.exe web-links-sites", which SetWebLinks(false) starts with the package's identity: Windows
// lets nobody else change the package's list of sites. The exit code is an HRESULT.
int RunWebLinkSites();

// Defaults for a WSA that has no settings yet (a new installation); a choice already made in
// WSA's settings stays:
//  - developer mode off, as in the Microsoft Store version (WSA Settings showed it on);
//  - optional diagnostic data off: WSA waits at its first start until the user answers that
//    question, and with nothing left to send it to (WSA is discontinued) "no" is the answer
//    that changes nothing - it can be turned on in WSA's settings.
void DefaultWsaSettings();

// Removes the package registration (`keepData`: the Android data disk in LocalCache stays, and WSA
// creates the Windows entries of the Android apps again at its next start).
Result<> Unregister(const PackageInfo& package, bool keepData);

// WsaClient makes its records of the Android apps (Start menu, "Installed apps", links, icons) once
// and then only for an app that is installed or removed while it runs. After the Android data was
// exchanged (a restored backup, #308), or when apps have no records at all, this has it make them
// anew at its next start. It drops those of Android's own apps then: the copies made here bring them
// back (the background host, Apk::RunSystemAppShortcuts), for the packages Android has.
void RemakeAppRecords();
// RemakeAppRecords was called and the host has not finished with the copies.
[[nodiscard]] bool RemakingAppRecords();
void AppRecordsRemade();

// When Windows registers a package it also writes down which capabilities the package may use, in a
// place of its own. Without that record it refuses to start the package's programs (0x800701C4,
// "The application has not been provisioned"), while everything else says that WSA is registered.
// A registration that failed half way can leave it so (#246).
[[nodiscard]] bool CapabilitiesLost(const PackageInfo& package);

// Windows also keeps a copy of WsaProxy.dll of its own, from which programs outside the package load
// it. A registration over an existing one can leave without that copy, and WsaClient then ends a few
// seconds after its start (E_NOINTERFACE, #246). Told only where other packages have such copies, so
// where this Windows makes them, and no longer once a new registration has not brought it.
[[nodiscard]] bool ProxyCopyLost(const PackageInfo& package);
// Lost, and RestoreCapabilities can do something about it now: WSA is ours and its VM does not run.
[[nodiscard]] bool ProxyCopyRepairable(const PackageInfo& package);
// Repair and Update may try once more after a registration that did not bring the copy.
void TryProxyCopyAgain();

// Brings both back: the package is registered again in place and, where that is not enough, removed
// with the Android data kept and registered anew (administrators only). Nothing to do when both are
// there; fails while WSA's VM runs. A copy that does not come back is no failure: WSA may start
// without it. Takes a few seconds; any thread may call it, the UI's STA too.
Result<> RestoreCapabilities(const LogFn& log);

// Other packages of the current user registered in development mode (they need developer mode).
std::vector<std::wstring> OtherDevelopmentPackages();

// Waits until no program in `folder` runs any more (WSA's own processes: a WsaClient for each
// Android window, which keeps the package's DLLs open a moment after Android has shut down), and
// ends those still running after 20 s: their files are about to be replaced. WSA-Next.exe itself
// (this installer, the background host) is left alone.
void ReleaseFolder(const std::filesystem::path& folder);

// Windows deletes files at the next start by their names (PendingFileRenameOperations). A deletion
// of a file of `folder` that exists now (left by the removal of an older WSA-Next, or by Windows
// Installer for a file that was in use) would take the program installed since: such entries go.
// Administrator.
void CancelPendingDeletions(const std::filesystem::path& folder);

// Stops WSA without removing anything, to free what its VM holds (memory, CPU): Android shuts
// down the way WSA's own settings do it, the VM's end is awaited as a notification; a VM still
// running after 30 s is terminated, and so is a WsaClient that hangs with no VM left. WSA starts
// again with the next Android app. Administrator.
Guest::VmStop Stop();

// Starts Android and shows its first app: the app chosen for the Launch button while WSA still
// has it, else the Play Store on the Google Play variant and Android's Settings otherwise. Opening
// WSA Settings would not start Android, and Windows learns of the Android apps (Start menu,
// installed apps) only once Android has run. `log`: what had to be repaired first.
// `client`, when given, receives the WsaClient process that was started (see ClientWatch).
Result<> LaunchAndroid(const LogFn& log = {}, KernelHandle* client = nullptr);
// Windows can start WsaClient and WsaClient end again a second later, before Android shows anything
// (#46: it aborts with 0xc0000409). The process a Launch starts only wakes the one that runs Android
// (`WsaClient -Embedding`, started by COM), hands the link over and ends after some 300 ms, so a start
// is followed from the first to the second.
struct ClientWatch {
    KernelHandle process;     // wait on this; null: nothing left to follow
    bool handedOver = false;  // it is the one that runs Android
};
// Once `watch.process` has ended: moves the watch on to the WsaClient that took over, or ends it. A
// text when none did and Android did not start; empty also when WSA was stopped on purpose.
[[nodiscard]] std::wstring ClientEnded(ClientWatch& watch);
// What Windows says about a WSA start that failed (#225, #234, #246), as log lines: the package's
// CapAuthz record missing, and WSA's errors from the last 10 minutes in the event logs
// (AppModel-Runtime/Admin, Application events 1000/1001). Empty when Windows says nothing.
std::vector<std::wstring> StartupDiagnostics();
// One log line for every network adapter that claims all of IPv4, with which WSA closes while it
// starts (#36, Wifi::WholeIpv4Adapters). Said before a start while WSA's VM is not running: WsaClient
// ends a few seconds in, after WSA-Next has handed the start over.
std::vector<std::wstring> NetworkWarnings();
// The app chosen for the Launch button and "WSA-Next.exe launch" (setting "LaunchApp", #150): any
// app WSA can open, a launcher such as Lawnchair too (its home screen opens in a window, the apps
// started from it in windows of their own). Empty when none is chosen.
[[nodiscard]] std::wstring LaunchButtonApp();
// Chooses it; empty: none (the default again). False for a name that is no package name.
bool SetLaunchButtonApp(const std::wstring& package);
// Android's own Settings app (com.android.settings: networks, the SIM, apps, storage...), which WSA
// labels "Windows Subsystem for Android Settings" and lists nowhere else; starts Android if needed.
Result<> LaunchAndroidSettings();
// Android's own file manager (com.android.documentsui: Downloads, the shared storage, the drives
// and folders of Windows in /sdcard/PC), which WSA lists nowhere either (D#103); starts Android if
// needed.
Result<> LaunchAndroidFiles();
Result<> OpenUri(const std::wstring& uri);  // also an Android app: "wsa://<package>"
// Hands Windows files to the Android app `package` as Android shares files (#93): WsaClient /share
// sends it content:// URIs with read access in ACTION_SEND (or SEND_MULTIPLE); starts Android if
// needed. WsaClient itself tells the user about files of a type the app does not take.
Result<> ShareWithAndroidApp(const std::wstring& package, const std::vector<std::filesystem::path>& files);

// Smart App Control enforces (Windows starts only signed or well-known programs; WSA's own
// binaries are unsigned files inside the package, #30).
[[nodiscard]] bool SmartAppControlOn();
// The processor's virtualization (Intel VT-x, AMD-V) is switched off in the BIOS/UEFI, so no
// virtual machine, WSA's included, can start. Always false on Windows on ARM.
[[nodiscard]] bool VirtualizationOffInFirmware();
// This x64 WSA-Next runs emulated on an ARM64 PC, where an x64 Android cannot run (#183).
[[nodiscard]] bool X64BuildOnArm64();
// An Android app by its package name (starts Android first when it is not running).
Result<> LaunchApp(const std::wstring& package);
// Opens Android's App info for a package, starting Android if needed.
Result<> OpenAppSettings(const std::wstring& package);
// Starts Android without showing an app ("wsa://system"), for work that needs it running.
Result<> StartAndroid();

// WSA's "Share user folders" (WSA Settings > Advanced settings > Experimental features, off by
// default): Windows shares the user's profile folder with Android (virtiofs tag "windows_user"),
// which shows it as /sdcard/Windows. Read by WSA when the VM starts, so a change takes effect at
// Android's next start. The same value WSA Settings writes (LocalSettings "UserFolderSharingEnabled").
[[nodiscard]] bool UserFolderSharing();
Result<> SetUserFolderSharing(bool enabled);
// The folder it shares: the one chosen in WSA Settings ("Change folder"), else the user's profile.
[[nodiscard]] std::filesystem::path SharedUserFolder();

// WSA's "Developer mode" (WSA Settings > Advanced settings; off in WSA-Next by default): adb reaches
// Android at kAdbAddress. SetDeveloperMode writes the setting, which WSA reads when Android starts;
// Host::SetDeveloperMode also applies it to a running Android and relays adb (host/AdbRelay.h).
// WSA Settings switches the same setting through WsaClient's private COM interface, which only it
// can use; OpenWsaDeveloperSettings opens that page.
inline constexpr wchar_t kAdbAddress[] = L"127.0.0.1:58526";
[[nodiscard]] bool DeveloperMode();
Result<> SetDeveloperMode(bool enabled);
Result<> OpenWsaDeveloperSettings();

// WSA's "Memory allocated to Windows Subsystem for Android" (WSA Settings > System): the VM's
// memory in bytes (LocalSettings "VMMemoryAllocation", UInt64), 0 for WSA's own default (no value).
// Read when the VM starts.
[[nodiscard]] std::uint64_t VmMemory();
Result<> SetVmMemory(std::uint64_t bytes);

// WSA's "Subsystem resources" (WSA Settings > Advanced settings > Memory and performance). WsaClient
// goes by the package's LocalSettings value "VMLifeCycleMode" (D#117): Continuous keeps the VM
// running while no app has a window, As needed stops it 600 s after the last one, Partially running
// keeps it ready with minimal resources. Two startup tasks of the package follow it, and WsaClient
// sets them to match the value when it starts: ContinuousVirtualMachine (WsaClient /restart 0 at
// sign-in) and PartiallyRunningVirtualMachine (/partiallyrunning). No value: WsaClient's default,
// Partially running on a PC with 16 GB of memory or more, As needed on one with less.
// Partially running stops Android 600 s after the last window too, and WsaClient then starts a VM
// anew whose Android waits early in its boot for the next app.
enum class SubsystemResources { AsNeeded, PartiallyRunning, Continuous };
[[nodiscard]] SubsystemResources WsaSubsystemResources();
[[nodiscard]] bool WsaSubsystemResourcesChosen();  // false: WsaClient's default, nobody chose one
Result<> SetWsaSubsystemResources(SubsystemResources resources);

// "Keep Android running in the background" (D#117): WSA's "Continuous" resources, so apps without
// a window go on working until WSA is stopped. Turning it on remembers the resources it replaced
// (setting "KeepRunningBefore") and turning it off puts them back.
[[nodiscard]] bool KeepAndroidRunning();
Result<> SetKeepAndroidRunning(bool enabled);

// OpenGL ES 3.1 for Android (#8, experimental, off by default): OpenGL ES runs on the Vulkan backend
// of WSA-Next's ANGLE (WSA-Next's setting GraphicsBackend = "vulkan"; D3D11 and OpenGL ES 3.0
// otherwise, and also where the GPU's Vulkan driver cannot import gfxstream's textures). Read when
// Android starts.
[[nodiscard]] bool Gles31();
Result<> SetGles31(bool enabled);

// Vulkan for Android apps (#8, experimental, off by default): WSA's own D3D12 path through
// WSA-Next's Dozen, WSA's "Vulkan driver" (WSA Settings > Advanced settings > Experimental features)
// set to D3D12, which WsaClient reads from HKCU\Software\Microsoft\WSA VulkanDriver (0 none; 1
// system default; 2 D3D12) when Android starts. Off writes 0: without a value there WsaClient takes
// WSA Settings' own choice from the package's LocalSettings, so a Vulkan driver once chosen in
// Microsoft's WSA stayed on. Separate from OpenGL ES 3.1: with Vulkan present Chrome draws through
// it on every GPU but Intel's, and its videos stay black through Dozen, so Vulkan is for the games
// and benchmarks that need it.
[[nodiscard]] bool VulkanForApps();
Result<> SetVulkanForApps(bool enabled);
// Uninstall: WSA-Next's own value (0 or 2) goes, so WSA reads WSA Settings' choice again.
void ResetVulkanDriver();

// WSA's Vulkan driver as WsaClient reads it: HKCU first, then WSA Settings' value in the package's
// LocalSettings, 0 when neither has one. WSA-Next sets only 0 or 2; 1 ("system default", the
// GPU's own Vulkan driver) comes from WSA Settings or another WSA build. On Intel Arc WsaClient then
// closes before Android starts (#239: gfxstream finds no memory type for its color buffers on
// Intel's driver), on NVIDIA it works. So it is shown as it is and warned about, never changed
// without asking.
[[nodiscard]] unsigned long VulkanDriver();
// A value WSA-Next did not set: anything but none and D3D12.
[[nodiscard]] bool VulkanDriverForeign();

}  // namespace WN::Install
