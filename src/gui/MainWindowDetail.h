// WSA-Next © 2026 Marek Wesołowski - wesmar
// Internal to the MainWindow*.cpp files: command identifiers, worker messages, layout constants.
#pragma once
#include "core/DataSize.h"
#include "core/Install.h"
#include "gui/AppsPanel.h"
#include "gui/Widgets.h"
#include "host/Guest.h"
#include "support/HostEvents.h"
#include "support/Text.h"
#include <Windows.h>
#include <format>
#include <memory>
#include <string>
#include <utility>

namespace WN::Ui::MainWindowDetail {

inline constexpr const wchar_t* kClassName = kMainWindowClass;
inline constexpr UINT_PTR kAnimationTimer = 1;
inline constexpr UINT_PTR kLaunchTimer = 2;  // one shot: Launch got no Android window (MainWindow::WatchLaunch)
inline constexpr UINT kLaunchWaitMs = 20000;
inline constexpr UINT_PTR kStartTimer = 3;  // the seconds of Android's start, only while it is shown (MainWindow::ShowStart)

enum : UINT {
    WM_APP_LOG = WM_APP + 1,  // lParam: LogMessage*
    WM_APP_PROGRESS,          // lParam: Core::Progress*
    WM_APP_DONE,              // lParam: DoneMessage*
    WM_APP_CONFIRM,           // lParam: const std::wstring* (sent, result 1 = yes)
    WM_APP_REFRESHED,         // lParam: RefreshMessage*
    WM_APP_HOST_CHANGED,      // the background host signaled a change (support/HostEvents.h)
    WM_APP_SCREENS_CHANGED,   // posted on a display change, once Windows has moved its windows
    WM_APP_ANDROID_SHOWN,     // an Android app's window appeared while a Launch was watched
    WM_APP_ANDROID_WINDOWS,   // Android's first window appeared or its last one went (the Launch button)
    WM_APP_CLIENT_ENDED,      // the WsaClient a Launch started has ended (MainWindow::WatchClient)
    WM_APP_SETUP_CLOSE,       // WSA-Next Setup replaces or removes WSA-Next.exe (support/HostEvents.h)
};

// Android > Memory for Android: the sizes offered, in GB, in the order of CmdMemory4 ... CmdMemory16.
inline constexpr std::uint32_t kMemorySizesGb[] = {4, 6, 8, 12, 16};

enum Command : UINT {
    CmdInstall = 1000, CmdCancel, CmdLaunch, CmdCheck, CmdOpenFolder, CmdChangeFolder, CmdExit,
    CmdSourceMenu, CmdSourceLocal, CmdSourceMirror, CmdSourceGitHub, CmdSourceCustom, CmdReleases,
    CmdVariantGapps, CmdVariantNoGapps,
    CmdViewLog, CmdCopyLog, CmdClearLog, CmdExpand,
    CmdHelpCli, CmdAbout, CmdUninstall,
    CmdBtStart, CmdBtStop, CmdBtToggle, CmdBtAutostart, CmdBtLog, CmdStopWsa, CmdElevation, CmdElevationSu, CmdTray,
    CmdNfc,
    CmdHelloRememberOff, CmdHelloRemember5, CmdHelloRemember30, CmdHelloRememberLock,  // Android > Remember Windows Hello
    CmdAndroidSettings,  // Android > Android settings (com.android.settings)
    CmdAndroidFiles,     // Android > Android files (com.android.documentsui, D#103)
    CmdRegister,  // Google Play registration: Android > menu and the button in the "This PC" card
    CmdRefreshGooglePlay,
    CmdSupport,   // the "Support" button on the menu bar's line
    CmdUpdateApp,    // Help > Update WSA-Next, and the button left of "Support" while a newer one is out
    CmdUpdateCheck,  // Help > Check for updates automatically (the background host's look, core/Update.h)
    CmdUpdateInstall,  // Help > Install updates automatically (host/AutoUpdate.h; off by default, D#299)
    CmdElevationMagisk,  // Android > Magisk: root for apps through the official Magisk (core/Magisk.h)
    CmdElevationKernelSu,  // Android > KernelSU-Next: root for apps through KernelSU-Next (core/KernelSu.h)
    CmdShareClipboard,   // Android > Windows integration > Send the clipboard's text to an Android app (D#120)
    CmdShareFolders,     // Android > Share Windows folders: WSA's "Share user folders" (/sdcard/Windows)
    CmdInstallApk,       // File > Install Android app: an .apk, .apks, .apkm or .xapk file (also dropped on the window)
    CmdOpenSharedFolder, // Android > Open the shared folder (while Windows folders are shared)
    CmdDeveloperMode,    // Android > Developer mode (adb): WSA's own option
    CmdCopyAdb,          // Android > Copy the adb address (while developer mode is on)
    CmdDebugMode,        // Android > Developer tools > Debug mode (host/DebugMode.h)
    CmdMemoryDefault, CmdMemory4, CmdMemory6, CmdMemory8, CmdMemory12, CmdMemory16,  // Android > Memory for Android
    CmdBackup,           // File > Android data > Back up (core/Backup.h)
    CmdRestore,          // ... > Restore
    CmdDiscardPrevious,  // ... > Delete the data replaced by the last restore (while there is some)
    CmdMoveData,         // ... > Move to another drive (core/DataMove.h)
    CmdDataBack,         // ... > Move back to the usual place (while it is moved)
    CmdCompactData,      // ... > Free unused space (Core::DataSize::Compact)
    CmdGles31,           // Android > OpenGL ES 3.1 (experimental, Install::Gles31)
    CmdVulkanApps,       // Android > Vulkan for Android apps (experimental, Install::VulkanForApps)
    CmdArm32,            // Android > 32-bit ARM apps (Windows on ARM only, host/Arm32.h)
    CmdThemeAuto,        // View > Theme: follow Windows / light / dark (Ui::SetThemeMode)
    CmdThemeLight,
    CmdThemeDark,
    CmdApps,             // View > Android apps and the "Apps" button: the apps panel (gui/AppsPanel.h)
    CmdAppLaunch, CmdAppSettings, CmdAppUninstall, CmdAppClear, CmdAppStore, CmdAppShortcut, CmdAppCopy, CmdAppForLaunch, CmdAppsRefresh,  // its context menu
    CmdStopWithLastWindow,  // Android > Stop WSA when the last Android window closes (host/LastWindow.h)
    CmdKeepRunning, CmdRunReady, CmdRunNeeded,  // Android > Running in the background: WSA's three modes (D#117)
    CmdKeymapper,           // Android > Keys and mouse in games > on/off (Host::SetKeymapper, keymap/Session.h)
    CmdKeymapperHelp,       // ... > How it works: the shortcuts
    CmdKeymapImport,        // ... > Import a key map (keymap/Profile.h)
    CmdKeymapFolder,        // ... > Open the key maps folder
    CmdAppsInWindows,       // Android > Android apps in the Start menu and Settings (Host::SetAppsInWindows, #51)
    CmdAppsFolder,          // Android > Start menu folder for Android apps (Host::SetAppsFolder, #53)
    CmdAndroidDrive,        // Android > Android's storage as a drive in Windows (Host::SetAndroidDrive, #90)
    CmdAndroidUnc,          // Android storage over UNC, without a drive letter (D#286)
    CmdWindowsDrives,       // Android > Windows drives in Android (Host::SetWindowsDrives, host/Folders.h)
    CmdWindowsFolderAdd,    // Android > Windows folders in Android > Add a folder (Host::AddWindowsFolder)
    CmdAndroidProxy,        // Android > Android uses the Windows proxy (Host::SetAndroidProxy, D#112)
    CmdUsbDevices,         // Android > USB devices
    CmdScreenLock,         // Android > Root and Windows Hello > Screen lock for Android (#172): help, then Android settings
    CmdScreenshotKey,      // Android > Keys and mouse in games > Screenshot key (D#216, keymap/Shortcuts.h)
    CmdMuteKey,            // ... > Mute key
    CmdScreenshotFolder,   // ... > Screenshot folder
    CmdOpenScreenshots,    // ... > Open the screenshot folder
    CmdWebLinks,           // Android > Windows integration > Open web links in Android apps (Install::SetWebLinks, D#267)
    CmdReturnMemory,       // Android > Performance > Give unused memory back to Windows (host/MemoryReturn.h)
    CmdNativeMouse,        // Android > Keys and mouse in games > Mouse for games that capture it (#140)
    CmdKeepCamera,         // ... > Remember the camera when you return to a game (keymap/Session.cpp, #317)
    CmdDataSizeFirst,      // File > Android data > Data disk size: one per Core::DataSize::kSizesGb (#129)
    CmdDataSizeLast = CmdDataSizeFirst + static_cast<UINT>(std::size(Core::DataSize::kSizesGb)) - 1,
    CmdLanguageAuto = 1150, CmdLanguageFirst,  // View > language: automatic, then one per available language
    CmdLanguageLast = 1249,
    CmdWindowsFolderFirst = 1250,  // ... > Windows folders in Android: one per folder shared (a click removes it)
    CmdWindowsFolderLast = 1313,
};
static_assert(CmdDataSizeLast < CmdLanguageAuto);
inline constexpr int kIdLog = 2001;
inline constexpr int kIdApps = 2002;

// The apps panel's context menu commands and what they do there.
inline constexpr std::pair<UINT, AppAction> kAppActions[] = {
    {CmdAppLaunch, AppAction::Launch},     {CmdAppUninstall, AppAction::Uninstall}, {CmdAppClear, AppAction::ClearData},
    {CmdAppStore, AppAction::Store},       {CmdAppShortcut, AppAction::Shortcut},   {CmdAppCopy, AppAction::CopyName},
    {CmdAppForLaunch, AppAction::ForLaunch}, {CmdAppsRefresh, AppAction::Refresh}, {CmdAppSettings, AppAction::Settings},
};

struct LogMessage {
    Level level;
    std::wstring text;
};
struct DoneMessage {
    bool ok = false, canceled = false, restart = false;
    std::wstring error;
    bool removal = false, everything = false;  // an uninstallation (Core::Uninstall) instead of Core::Run
    std::size_t leftovers = 0;                 // removal: items that could not be removed
    std::optional<Guest::VmStop> stop;         // stopping WSA (Install::Stop) instead
    bool registration = false;                 // WSA registered again (Install::RestoreCapabilities) instead
    std::optional<bool> webLinks;              // web links switched on or off (Install::SetWebLinks) instead
    bool relaunch = false;                     // webLinks: Android ran before and opens again
    bool setup = false;                        // WSA-Next's own update (Core::Update) instead
    bool magisk = false;                       // the Magisk download of Magisk mode instead
    bool kernelSu = false;                     // the manager download of KernelSU-Next mode instead
    std::wstring magiskVersion;                // magisk, kernelSu: the version downloaded
    bool refreshGooglePlay = false;
    std::optional<bool> googleAllowed;         // refreshGooglePlay: Google's answer; none from an older release
    std::uint64_t googleUntil = 0;             // allowed: until when, ms since 1970 (0 unknown)
    bool backup = false, restore = false;      // Android's data copied out or back (core/Backup.h) instead
    std::filesystem::path backupFolder;         // backup: the new backup's folder; restore: the one restored;
                                                // dataMove: where Android's data is now
    bool dataMove = false, dataBack = false;    // Android's data moved (core/DataMove.h), or moved back, instead
    std::wstring leftover;                      // dataMove: the old copy could not be deleted completely
    std::uint64_t dataSize = 0;                 // Android's data disk grown to this size (core/DataSize.h) instead
    bool compact = false;                       // the space in Android's disks given back (DataSize::Compact) instead
    std::uint64_t compactBefore = 0, compactAfter = 0;  // compact: what the disks take on their drive
};
struct RefreshMessage {
    Core::SystemInfo system;
    std::optional<Core::Manifest> manifest;
    std::wstring manifestError;
    std::uint64_t btAdapter = 0;  // address of the PC's Bluetooth adapter, 0 = none
    bool btAutostart = false;     // the bridge starts with Windows
};

// The worker hands objects to the UI thread through the message queue. If posting fails
// (window already gone) the unique_ptr still owns the object and frees it.
template <class T>
void PostOwned(HWND hwnd, UINT message, std::unique_ptr<T> payload) {
    if (PostMessageW(hwnd, message, 0, reinterpret_cast<LPARAM>(payload.get()))) (void)payload.release();
}
template <class T>
std::unique_ptr<T> TakeOwned(LPARAM lParam) {
    return std::unique_ptr<T>(reinterpret_cast<T*>(lParam));
}

inline std::wstring ProgressText(const Core::Progress& p) {
    if (p.permille < 0) return p.phase + L"\x2026";
    std::wstring text = std::format(L"{}%  \x00B7  ", p.permille / 10);
    if (p.steps > 1) text += std::format(L"{}/{}  ", p.step, p.steps);
    text += p.phase;
    if (p.total) text += std::format(L"  \x00B7  {} / {}", FormatBytes(p.done), FormatBytes(p.total));
    if (p.speed) text += std::format(L"  \x00B7  {}/s", FormatBytes(p.speed));
    if (p.eta > 0) text += L"  \x00B7  " + Text::Format(IDS_PROGRESS_LEFT, FormatDuration(static_cast<std::uint64_t>(p.eta)));
    return text;
}

// Every button of the window: command, string, look. The source "combo" gets its text at runtime.
struct ButtonSpec {
    UINT id;
    UINT text;  // string id, 0 = set later
    ButtonLook look;
};
inline const ButtonSpec kButtons[] = {
    {CmdSourceMenu, 0, {ButtonKind::Combo}},
    {CmdChangeFolder, IDS_BTN_CHANGE, {ButtonKind::Standard, Icon::Folder}},
    {CmdBtToggle, IDS_SYS_BLUETOOTH, {ButtonKind::Standard, Icon::Bluetooth, true, false, {}, Color::Bluetooth}},
    {CmdCancel, IDS_CANCEL, {ButtonKind::Standard, Icon::Cancel}},
    {CmdLaunch, IDS_BTN_LAUNCH, {ButtonKind::Standard, Icon::Play}},
    {CmdInstall, IDS_BTN_INSTALL, {ButtonKind::Accent, Icon::Download}},
    {CmdRegister, IDS_BTN_REGISTER, {ButtonKind::Standard, Icon::OpenInNew}},  // in the "This PC" card
    {CmdExpand, IDS_BTN_LOG, {ButtonKind::Expander, 0, false}},
    // On the menu bar's line, in the order they stand there (left to right), which is the Tab order.
    // The apps panel; glows while the panel is open.
    {CmdApps, IDS_BTN_APPS, {ButtonKind::Standard, Icon::AllApps, false}},
    // Shown only while a newer WSA-Next is out: left of "Support".
    {CmdUpdateApp, IDS_BTN_APP_UPDATE, {ButtonKind::Accent, Icon::Sync}},
    // Last; on the window background, a quiet button: its heart is grey like the other icons and
    // turns sponsor pink only under the mouse (green stays for actions and status).
    {CmdSupport, IDS_BTN_SUPPORT, {ButtonKind::Standard, Icon::HeartFill, false, false, {}, {}, {}, Color::Support}},
};

// Layout, in DIP (scaled with the window DPI).
inline constexpr float kMargin = 12, kPad = 14, kButtonW = 120, kButtonH = 30, kRowH = 26, kGap = 8;
// The apps panel beside the cards: this share of the window's width, within these bounds.
inline constexpr float kAppsShare = 0.31f, kAppsMinW = 320, kAppsMaxW = 440;
inline constexpr float kBarH = 28, kLogH = 180, kRadius = 8;
inline constexpr float kLogMinH = 110;  // the log's height in the smallest window that shows it
// Inside the cards.
inline constexpr float kTitleH = 30, kMetaH = 20, kHeaderH = 22, kSystemRowH = 40, kComponentRowH = 24;

}  // namespace WN::Ui::MainWindowDetail
