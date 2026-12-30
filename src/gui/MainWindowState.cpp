// WSA-Next © 2026 Marek Wesołowski - wesmar
// Main window: what is known about Windows and the release, what is possible right now,
// status and log.
#include "install/Package.h"
#include "install/Privacy.h"
#include "gui/Dialogs.h"
#include "gui/MainWindow.h"
#include "gui/MainWindowDetail.h"
#include "app/Cli.h"
#include "bluetooth/Bridge.h"
#include "bluetooth/Log.h"
#include "core/Backup.h"
#include "core/DataMove.h"
#include "core/Release.h"
#include "core/Update.h"
#include "support/Signature.h"
#include "bluetooth/Scanner.h"
#include "host/Arm32.h"
#include "host/DebugMode.h"
#include "host/Host.h"
#include "host/Share.h"
#include "core/Uninstall.h"
#include "support/Config.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <objbase.h>
#include <algorithm>
#include <format>

namespace WN::Ui {
using namespace MainWindowDetail;

namespace {
// A standard Windows user's window (main.cpp, #231): what changes Program Files or the Windows
// package for everyone needs an administrator and is off here.
bool StandardUser() {
    static const bool standard = !IsElevated();
    return standard;
}
}  // namespace

std::wstring MainWindow::SourceKey() const {
    const std::wstring key = Settings::Read(L"Source", L"github");
    return key == L"local" || key == L"mirror" || key == L"custom" ? key : std::wstring(L"github");
}

std::wstring MainWindow::SourceUrl() const {
    const std::wstring key = SourceKey();
    return key == L"custom" ? Settings::Read(L"CustomManifest") : Cli::SourceUrl(key);
}

std::wstring MainWindow::SourceSummary() const {
    const std::wstring key = SourceKey();
    if (key == L"local") return Text::Format(IDS_SOURCE_LOCAL, Config::kLocalManifest);
    if (key == L"mirror") return Text::Format(IDS_SOURCE_MIRROR, Config::kMirrorManifest);
    if (key == L"custom") return Text::Format(IDS_SOURCE_CUSTOM, Settings::Read(L"CustomManifest"));
    return Text::Format(IDS_SOURCE_GITHUB, Config::kGitHubRepo);
}

std::wstring MainWindow::ComponentName(const Core::Component& c) const {
    static constexpr std::pair<std::wstring_view, UINT> kNames[] = {
        {L"system", IDS_COMPNAME_SYSTEM}, {L"system_ext", IDS_COMPNAME_SYSTEM_EXT}, {L"product", IDS_COMPNAME_PRODUCT},
        {L"vendor", IDS_COMPNAME_VENDOR}, {L"kernel", IDS_COMPNAME_KERNEL},         {L"initrd", IDS_COMPNAME_INITRD},
        {L"windows", IDS_COMPNAME_WINDOWS}, {L"wsapatch", IDS_COMPNAME_WSAPATCH},
    };
    for (const auto& [id, text] : kNames)
        if (c.id == id) return Text::Get(text);
    return c.id;
}

// Windows and the manifest are read on a worker (WMI, package manager and the network block).
// After a job the bar keeps showing its result; otherwise it slides while reading.
void MainWindow::Refresh(bool keepResult) {
    if (m_busy || m_refreshing) return;
    m_refreshing = true;
    if (!keepResult) m_progress = {};
    m_animStart = GetTickCount64();
    StartAnimation();
    SetStatus(Level::Info, Text::Get(IDS_STATUS_READING));
    UpdateControls();
    if (m_worker.joinable()) m_worker.join();
    HWND hwnd = m_hwnd;
    const std::wstring url = SourceUrl();
    m_worker = std::jthread([hwnd, url](std::stop_token stop) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto msg = std::make_unique<RefreshMessage>();
        msg->system = Core::Inspect();
        msg->btAdapter = Bt::Scanner::AdapterAddress();
        msg->btAutostart = Host::AutostartEnabled();
        if (url.empty()) {
            msg->manifestError = Text::Get(IDS_CUSTOM_INVALID);
        } else if (auto m = Core::LoadManifest(url, stop)) {
            msg->manifest = std::move(*m);
        } else {
            msg->manifestError = m.error();
        }
        if (SUCCEEDED(com)) CoUninitialize();
        PostOwned(hwnd, WM_APP_REFRESHED, std::move(msg));
    });
}

void MainWindow::OnRefreshed(Core::SystemInfo system, std::optional<Core::Manifest> manifest, std::wstring error) {
    m_refreshing = false;
    m_system = std::move(system);
    m_manifest = std::move(manifest);
    m_manifestError = std::move(error);
    m_state = Core::ReadState(m_folder);
    if (m_manifest) {
        Log(Level::Info, Text::Format(IDS_LOG_MANIFEST, m_manifest->version, m_manifest->android, m_manifest->variant, m_manifest->source));
    } else {
        Log(Level::Error, Text::Format(IDS_STATUS_NO_MANIFEST, m_manifestError));
    }
    // A newer WSA-Next: the button left of "Support". What was found also goes to the background
    // host's icon (its dot), which reads it from the settings.
    m_appUpdate.clear();
    if (m_manifest) {
        if (const Core::AppRelease* app = Core::Update::NewerApp(*m_manifest)) {
            m_appUpdate = app->version;
            Log(Level::Info, Text::Format(IDS_TRAY_APP_AVAILABLE, app->version));
        }
        if (Core::Update::Record(*m_manifest, m_folder)) Host::Reload();
    }
    Log(Level::Info, Text::Format(IDS_LOG_WINDOWS, m_system->Version()));
    UpdatePlan();
    StatusFromPlan();
    Layout();  // the components card grows with the release
    UpdateControls();
    m_access.ChildrenChanged();
    // Nothing starts without the processor's virtualization: said once, with how to turn it on.
    if (m_system->virtualizationOff && !m_virtualizationTold) {
        m_virtualizationTold = true;
        Inform(m_hwnd, Text::Get(IDS_VIRT_OFF_TITLE), Text::Get(IDS_VIRT_OFF));
    }
    WarnVulkanDriver();
}

void MainWindow::UpdatePlan() {
    m_plan = m_manifest && m_system ? Core::MakePlan(*m_manifest, m_state, *m_system, m_folder, WantNoGapps()) : Core::Plan{};
    const bool installedBefore = !m_state.components.empty();
    const bool upToDate = installedBefore && m_plan.UpToDate();
    // An older release from the source is no update: nothing to do unless asked for (Roll back).
    const bool older = installedBefore && m_plan.older;
    const UINT label = !installedBefore ? IDS_BTN_INSTALL : older ? IDS_BTN_ROLLBACK : upToDate ? IDS_BTN_REINSTALL : IDS_BTN_UPDATE;
    SetWindowTextW(GetDlgItem(m_hwnd, CmdInstall), Text::Get(label).c_str());
    m_looks[CmdInstall].icon = label == IDS_BTN_REINSTALL ? Icon::Repair
                               : label == IDS_BTN_UPDATE  ? Icon::Sync
                               : label == IDS_BTN_ROLLBACK ? Icon::Undo
                                                           : Icon::Download;
    m_looks[CmdInstall].kind = upToDate || older ? ButtonKind::Standard : ButtonKind::Accent;
    m_launchAccent = upToDate || older;
    InvalidateRect(GetDlgItem(m_hwnd, CmdInstall), nullptr, FALSE);
    ShowLaunchButton();
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

// Launch, or Stop while Android shows a window (D#241). Android running in the background without
// one (keep running, or WSA idling before it stops on its own) keeps Launch: it opens the Play Store
// or the app chosen for the button (#150), as before. Stop is never the green button.
void MainWindow::ShowLaunchButton() {
    HWND button = GetDlgItem(m_hwnd, CmdLaunch);
    SetWindowTextW(button, Text::Get(m_androidShown ? IDS_BTN_STOP : IDS_BTN_LAUNCH).c_str());
    m_looks[CmdLaunch].icon = m_androidShown ? Icon::Stop : Icon::Play;
    m_looks[CmdLaunch].kind = m_launchAccent && !m_androidShown ? ButtonKind::Accent : ButtonKind::Standard;
    InvalidateRect(button, nullptr, FALSE);
}

void MainWindow::StatusFromPlan() {
    if (m_system && !m_system->Supported()) {
        SetStatus(Level::Error, Text::Format(IDS_STATUS_UNSUPPORTED, Text::Get(IDS_SYS_UNSUPPORTED)));
    } else if (!m_manifest) {
        SetStatus(Level::Error, Text::Get(IDS_STATUS_NO_RELEASE));  // the reason is shown in the card
    } else if (Core::Update::AppTooOld(*m_manifest)) {
        SetStatus(Level::Warning, Text::Format(IDS_APP_TOO_OLD, m_manifest->version, m_manifest->app->minimum));
    } else if (NoGappsUnavailable()) {
        SetStatus(Level::Warning, Text::Format(IDS_NOGAPPS_UNAVAILABLE, m_manifest->version));
    } else if (m_plan.UpToDate()) {
        SetStatus(Level::Success, Text::Format(IDS_STATUS_UPTODATE, m_manifest->version));
    } else if (!m_state.components.empty() && m_plan.older) {
        SetStatus(Level::Success, Text::Format(IDS_STATUS_NEWER, m_state.version, m_manifest->version));
    } else if (m_state.components.empty()) {
        SetStatus(Level::Info, Text::Format(IDS_STATUS_READY, m_manifest->version, FormatBytes(m_plan.downloadBytes)));
    } else {
        SetStatus(Level::Info, Text::Format(IDS_STATUS_UPDATE, m_manifest->version, FormatBytes(m_plan.downloadBytes)));
    }
}

bool MainWindow::Can(UINT command) const {
    const bool idle = !m_busy && !m_refreshing;
    if (command >= CmdDataSizeFirst && command <= CmdDataSizeLast) {
        // Bigger sizes only: the disk cannot get smaller. m_dataDisk is read as the submenu opens.
        const std::uint64_t size = std::uint64_t{Core::DataSize::kSizesGb[command - CmdDataSizeFirst]} << 30;
        return !m_busy && !StandardUser() && m_system && m_system->package && m_dataDisk && size > m_dataDisk->size;
    }
    switch (command) {
    case CmdInstall:
        return idle && !StandardUser() && m_manifest && m_system && m_system->Supported() && !Core::Update::AppTooOld(*m_manifest) &&
               !NoGappsUnavailable();
    case CmdUpdateApp: return idle && !StandardUser() && !m_appUpdate.empty();  // Setup is downloaded into Program Files
    case CmdUpdateCheck: return Signature::OfficialFeatures();  // the background host looks
    case CmdUpdateInstall: return !StandardUser() && Signature::OfficialFeatures();  // it writes into Program Files
    case CmdCancel: return m_busy ? !m_removing : m_startStep != StartStep::None;  // or Android's start
    case CmdUninstall: return idle && !StandardUser() && m_system && Core::Removable(m_folder, *m_system);
    case CmdBtStart: return !m_removing && m_btAdapter && !m_btRunning && Signature::OfficialFeatures();
    case CmdBtStop: return m_btRunning;
    case CmdBtToggle: return !m_removing && m_btAdapter != 0 && Signature::OfficialFeatures();
    case CmdBtLog: { std::error_code ec; return std::filesystem::exists(Bt::LogFolder() / L"bluetooth.log", ec); }
    case CmdNfc: return !m_removing && Signature::OfficialFeatures();
    case CmdElevation: return !m_removing && Signature::OfficialFeatures();
    case CmdBtAutostart:  // the background host as a whole, also on a PC without Bluetooth (#271)
    case CmdTray:
    case CmdStopWithLastWindow:
    case CmdReturnMemory:  // the background host asks Android
    case CmdKeymapper:  // the background host plays key maps
    case CmdNativeMouse:  // and gives Android its mouse
    case CmdKeepCamera:
    case CmdAppsInWindows:  // and keeps Android apps out of Windows
    case CmdAppsFolder: return !m_removing && Signature::OfficialFeatures();  // or in their Start menu folder
    case CmdAndroidUnc:
    case CmdAndroidDrive: return !m_removing && Signature::OfficialFeatures() && Host::AndroidDriveSupported();  // SMB on its own port
    case CmdWindowsDrives:
    case CmdWindowsFolderAdd:  // the background host serves them
    case CmdAndroidProxy: return !m_removing && Signature::OfficialFeatures();  // and takes Android's connections to the proxy
    case CmdHelloRememberOff: case CmdHelloRemember5: case CmdHelloRemember30: case CmdHelloRememberLock:
        return !m_removing && Signature::OfficialFeatures();
    // Magisk and KernelSU-Next bring their own su: the link to 0 stays off while one of them is on.
    case CmdElevationSu:
        return !m_removing && Signature::OfficialFeatures() && Host::ElevationEnabled() && !Host::MagiskEnabled() && !Host::KernelSuEnabled();
    // Turning Magisk or KernelSU-Next on downloads its APK into Program Files (core/ApkStore.h): an
    // administrator's; off works for everyone.
    case CmdElevationMagisk: return !m_busy && Signature::OfficialFeatures() && Host::ElevationEnabled() && (Host::MagiskEnabled() || !StandardUser());
    // Only with an installed release that has KernelSU-Next's module (its manifest names it); off works always.
    case CmdElevationKernelSu:
        return !m_busy && Signature::OfficialFeatures() && Host::ElevationEnabled() &&
               (Host::KernelSuEnabled() || (!StandardUser() && m_system && m_system->kernelsu));
    case CmdShareFolders: return !m_busy && m_system && m_system->package;  // WSA's own option: any build
    case CmdScreenLock: return m_system && m_system->package;  // Android's own setting: any build
    case CmdInstallApk: return !m_busy && m_system && m_system->package;
    case CmdBackup:
    case CmdRestore: return !m_busy && !StandardUser() && m_system && m_system->package;
    case CmdDiscardPrevious: return !m_busy && !StandardUser() && Core::Backup::PreviousBytes() > 0;
    case CmdCompactData: return !m_busy && !StandardUser() && m_system && m_system->package && !Core::Backup::DataDisks().empty();
    case CmdMoveData:
    case CmdDataBack: {
        if (m_busy || StandardUser() || !m_system || !m_system->package) return false;
        const auto place = Core::DataMove::Current();
        return place && place->reachable && (command == CmdMoveData || place->moved);
    }
    case CmdOpenSharedFolder: return m_system && m_system->package && Install::UserFolderSharing();
    case CmdDeveloperMode: return !m_busy && m_system && m_system->package;
    // Root for apps needs it: on while that is on, and switched off with it.
    case CmdDebugMode: return !m_removing && Signature::OfficialFeatures() && !Host::ElevationEnabled();
    case CmdCopyAdb: return m_system && m_system->package && Install::DeveloperMode();
    case CmdMemoryDefault: return !m_busy && m_system && m_system->package;
    case CmdWebLinks: return !m_busy && !StandardUser() && m_system && m_system->package && m_system->package->developmentMode;
    // Grey on a processor without 32-bit ARM code; one that has it on can always turn it off.
    case CmdArm32: return !m_removing && (Host::Arm32Enabled() || Host::Arm32Possible());
    case CmdGles31:
    case CmdVulkanApps: return !m_busy && m_system && m_system->package;
    case CmdMemory4: case CmdMemory6: case CmdMemory8: case CmdMemory12: case CmdMemory16: {
        // Windows keeps 4 GB for itself.
        MEMORYSTATUSEX status{sizeof status};
        const std::uint64_t size = std::uint64_t{kMemorySizesGb[command - CmdMemory4]} << 30;
        return !m_busy && m_system && m_system->package && GlobalMemoryStatusEx(&status) && size + (4ULL << 30) <= status.ullTotalPhys;
    }
    case CmdRegister: return !m_busy && ShowsGooglePlay() && Signature::OfficialFeatures();  // the host does it
    case CmdRefreshGooglePlay: return !m_busy && ShowsGooglePlay() && m_system && m_system->package;
    case CmdCheck: return idle;
    case CmdLaunch: return !m_busy && m_system && m_system->package;
    case CmdUsbDevices: return !m_busy && !m_removing;  // inventory has no guest prerequisite
    case CmdAndroidSettings:
    case CmdAndroidFiles: return !m_busy && m_system && m_system->package;
    case CmdKeepRunning: case CmdRunReady: case CmdRunNeeded:
        return !m_removing && m_system && m_system->package;  // WSA's own setting
    case CmdShareClipboard: return !m_busy && m_system && m_system->package && IsClipboardFormatAvailable(CF_UNICODETEXT);
    case CmdStopWsa: return !m_busy && m_system && m_system->package;
    case CmdOpenFolder: { std::error_code ec; return std::filesystem::exists(m_folder, ec); }
    case CmdChangeFolder:
    case CmdSourceMenu:
    case CmdSourceLocal: case CmdSourceMirror: case CmdSourceGitHub: case CmdSourceCustom: return idle;
    case CmdVariantGapps: return idle;
    case CmdVariantNoGapps: return idle && m_manifest && m_manifest->HasNoGapps();
    case CmdCopyLog: case CmdClearLog: return m_log.Count() > 0;
    case CmdApps: return !m_removing;
    case CmdAppLaunch: case CmdAppUninstall: case CmdAppClear: case CmdAppStore: case CmdAppShortcut: case CmdAppCopy:
    case CmdAppForLaunch: case CmdAppsRefresh: case CmdAppSettings:
        for (const auto& [id, action] : kAppActions)
            if (id == command) return !m_removing && m_apps.Can(action);
        return false;
    default: return true;
    }
}

void MainWindow::UpdateControls() {
    for (UINT id : {CmdInstall, CmdCancel, CmdLaunch, CmdChangeFolder, CmdSourceMenu, CmdBtToggle, CmdRegister, CmdUpdateApp}) {
        HWND b = GetDlgItem(m_hwnd, static_cast<int>(id));
        const bool enable = Can(id);
        if ((IsWindowEnabled(b) != FALSE) != enable) {
            // Never disable the control that has the focus without moving the focus first.
            if (!enable && GetFocus() == b) SendMessageW(m_hwnd, WM_NEXTDLGCTL, 0, FALSE);
            EnableWindow(b, enable);
        }
    }
    if (auto it = m_looks.find(CmdBtToggle); it != m_looks.end()) {
        const std::optional<D2D1_COLOR_F> glow = m_btRunning ? std::optional<D2D1_COLOR_F>(Color::Bluetooth) : std::nullopt;
        if (it->second.glowColor.has_value() != glow.has_value()) {
            it->second.glowColor = glow;
            InvalidateRect(GetDlgItem(m_hwnd, CmdBtToggle), nullptr, FALSE);
        }
    }
}

void MainWindow::SetStatus(Level level, std::wstring text, bool announce) {
    if (announce && (text != m_status || level != m_statusLevel)) Announce(level, text);
    m_statusLevel = level;
    m_status = std::move(text);
    const RECT r{static_cast<LONG>(m_statusRect.left), static_cast<LONG>(m_statusRect.top), static_cast<LONG>(m_statusRect.right),
                 static_cast<LONG>(m_statusRect.bottom)};
    InvalidateRect(m_hwnd, &r, FALSE);
}

void MainWindow::Log(Level level, std::wstring text) {
    m_log.Append(level, std::move(text));
    if (!m_logVisible) {
        ++m_unread;
        m_looks[CmdExpand].badge = m_unread > 99 ? std::wstring(L"99+") : std::to_wstring(m_unread);
        InvalidateRect(GetDlgItem(m_hwnd, CmdExpand), nullptr, FALSE);
    }
}

void MainWindow::SetTaskbar(TBPFLAG state, int permille) {
    if (!m_taskbar) return;
    m_taskbar->SetProgressState(m_hwnd, state);
    if (state == TBPF_NORMAL || state == TBPF_ERROR) m_taskbar->SetProgressValue(m_hwnd, static_cast<ULONGLONG>(std::max(permille, 0)), 1000);
}

void MainWindow::StartAnimation() { SetTimer(m_hwnd, kAnimationTimer, 15, nullptr); }

// Windows' consent for WSA's microphone and camera (install/Privacy.h): Android shows its own
// permission as allowed while Windows blocks the device. Said once while blocked, again after it
// was allowed in between; the host's change notice comes with every change of the consent.
void MainWindow::LogBlockedDevices() {
    static constexpr struct {
        Install::Device device;
        UINT text;
    } kDevices[] = {{Install::Device::Microphone, IDS_LOG_MIC_BLOCKED}, {Install::Device::Camera, IDS_LOG_CAMERA_BLOCKED}};
    for (std::size_t i = 0; i < std::size(kDevices); ++i) {
        const bool blocked = Install::Blocked(Install::DeviceAccess(kDevices[i].device));
        if (blocked && !m_deviceBlocked[i]) Log(Level::Warning, Text::Get(kDevices[i].text));
        m_deviceBlocked[i] = blocked;
    }
}

void MainWindow::UpdateBluetoothRunning() {
    LogBlockedDevices();
    const bool running = Host::Running() && Host::BluetoothEnabled();
    const bool connected = running && Bt::AndroidConnected();
    const Core::Release::State release = Core::Release::HostVerdict();
    // Google Play registration (host/Registration.cpp): Google's answer at the last refresh or
    // registered from this PC, for the ID Android handed over last (a data reset or a new
    // installation gives a new ID, #70), and - after the button started Android - whether the
    // host has the ID now and opened Google's page.
    const GooglePlayStatus google = ReadGooglePlayStatus();
    bool waiting = m_googleWaiting;
    if (waiting && Settings::ReadDword(kGooglePlayIdKnownSetting, 0) != 0) {
        waiting = false;
        SetStatus(Level::Info, Text::Get(IDS_STATUS_REGISTER));
    }
    // Magisk or KernelSU-Next mode changed here: Android takes it at its next start, so once Android
    // confirms it has the new state of both (the elevation bridge, Host::ConfirmMagisk and
    // ConfirmKernelSu), it restarts and opens again. A release without KernelSU-Next never has it on.
    // The same for root as a whole and the debug mode it needs (host/DebugMode.h), when this start of
    // Android is not what was chosen; a release from before the debug mode's switch says nothing.
    const bool root = Host::ElevationEnabled();
    const auto settled = [](std::optional<bool> inAndroid, bool wanted) { return inAndroid && *inAndroid == wanted; };
    const bool kernelSuSettled = !(m_system && m_system->kernelsu) ? Host::KernelSuInAndroid() != true
                                                                   : settled(Host::KernelSuInAndroid(), root && Host::KernelSuEnabled());
    const auto debug = Host::DebugModeInAndroid();
    const bool debugSettled = !debug || debug->next == Host::DebugModeWanted();
    const bool otherStart = debug && debugSettled && debug->now != debug->next;
    if (m_rootModeRestart != RootModeRestart::None && !m_busy && settled(Host::MagiskInAndroid(), root && Host::MagiskEnabled()) && kernelSuSettled &&
        debugSettled) {
        const RootModeRestart changed = m_rootModeRestart;
        if (changed != RootModeRestart::Debug || otherStart) {
            m_relaunchAfterStop = true;
            Log(Level::Info, Text::Get(changed == RootModeRestart::KernelSu ? IDS_LOG_KERNELSU_RESTART
                                       : changed == RootModeRestart::Magisk ? IDS_LOG_MAGISK_RESTART
                                                                            : IDS_LOG_DEBUG_MODE_RESTART));
            m_rootModeRestart = RootModeRestart::None;
            StopWsa();
        } else if (debug) {
            m_rootModeRestart = RootModeRestart::None;  // this start of Android has it already
        }
    } else if (m_rootModeRestart == RootModeRestart::None && otherStart && debug->next && !m_debugModeSaid) {
        // Switched elsewhere (the command line, before Android started): the user restarts it.
        Log(Level::Info, Text::Get(IDS_LOG_DEBUG_MODE_NEXT));
        m_debugModeSaid = true;
    }
    if (!otherStart) m_debugModeSaid = false;
    FollowArm32();
    if (running == m_btRunning && connected == m_btConnected && release == m_release && google == m_google &&
        waiting == m_googleWaiting)
        return;
    const bool toggled = running != m_btRunning;
    m_btRunning = running;
    m_btConnected = connected;
    m_release = release;
    m_google = google;
    m_googleWaiting = waiting;
    UpdateControls();
    InvalidateRect(GetDlgItem(m_hwnd, CmdBtToggle), nullptr, FALSE);
    if (toggled) ButtonStateChanged(CmdBtToggle);
    m_access.ChildrenChanged();  // the rows of "This PC" (Bluetooth's among them)
    const RECT r{static_cast<LONG>(m_systemCard.left), static_cast<LONG>(m_systemCard.top), static_cast<LONG>(m_systemCard.right),
                 static_cast<LONG>(m_systemCard.bottom)};
    InvalidateRect(m_hwnd, &r, FALSE);
}

}  // namespace WN::Ui
