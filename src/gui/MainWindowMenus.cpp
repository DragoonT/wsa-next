// WSA-Next © 2026 Marek Wesołowski - wesmar
// Main window: menu bar, context menus, accelerators and the enabled / checked state of items.
#include "gui/MainWindow.h"
#include "gui/MainWindowDetail.h"
#include "core/Update.h"
#include "host/Arm32.h"
#include "host/DebugMode.h"
#include "host/Folders.h"
#include "host/Host.h"
#include "install/Package.h"
#include "support/Config.h"
#include "support/Text.h"
#include <algorithm>
#include <format>

namespace WN::Ui {
using namespace MainWindowDetail;

void MainWindow::BuildMenus() {
    auto& m = m_menu;
    auto item = [&m](HMENU menu, UINT id, UINT text, const wchar_t* shortcut = L"", bool radio = false) {
        m.AddItem(menu, id, Text::Get(text), shortcut, radio);
    };

    HMENU file = m.AddMenu(Text::Get(IDS_MENU_FILE));
    item(file, CmdInstall, IDS_MI_INSTALL, L"Ctrl+I");
    item(file, CmdCancel, IDS_CANCEL, L"Esc");
    item(file, CmdCheck, IDS_MI_CHECK, L"F5");
    m.AddSeparator(file);
    item(file, CmdLaunch, IDS_MI_LAUNCH, L"Ctrl+R");
    item(file, CmdStopWsa, IDS_MI_STOP_WSA, L"Ctrl+Shift+R");
    item(file, CmdInstallApk, IDS_MI_INSTALL_APK, L"Ctrl+O");
    item(file, CmdOpenFolder, IDS_MI_OPEN_FOLDER);
    item(file, CmdChangeFolder, IDS_MI_CHANGE_FOLDER);
    m.AddSeparator(file);
    // Android's data, one submenu: copies of it, where it is, its disk.
    HMENU data = m.AddSubmenu(file, Text::Get(IDS_MI_GROUP_DATA));
    item(data, CmdBackup, IDS_MI_BACKUP);
    item(data, CmdRestore, IDS_MI_RESTORE);
    item(data, CmdDiscardPrevious, IDS_MI_DISCARD_PREVIOUS);
    m.AddSeparator(data);
    item(data, CmdMoveData, IDS_MI_MOVE_DATA);
    item(data, CmdDataBack, IDS_MI_DATA_BACK);
    m.AddSeparator(data);
    m_dataSizeMenu = m.AddSubmenu(data, Text::Get(IDS_MI_DATA_SIZE));
    for (std::size_t i = 0; i < std::size(Core::DataSize::kSizesGb); ++i)
        m.AddItem(m_dataSizeMenu, static_cast<UINT>(CmdDataSizeFirst + i), Core::DataSize::SizeText(std::uint64_t{Core::DataSize::kSizesGb[i]} << 30), {},
                  true);
    item(data, CmdCompactData, IDS_MI_COMPACT);
    m.AddSeparator(file);
    item(file, CmdUninstall, IDS_MI_UNINSTALL);
    m.AddSeparator(file);
    item(file, CmdExit, IDS_MI_EXIT, L"Ctrl+Q");

    m_sourceMenu = m.AddMenu(Text::Get(IDS_MENU_SOURCE));
    item(m_sourceMenu, CmdSourceGitHub, IDS_MI_SRC_GITHUB, L"", true);
    item(m_sourceMenu, CmdSourceMirror, IDS_MI_SRC_MIRROR, L"", true);
    item(m_sourceMenu, CmdSourceLocal, IDS_MI_SRC_LOCAL, L"", true);
    item(m_sourceMenu, CmdSourceCustom, IDS_MI_SRC_CUSTOM, L"Ctrl+E", true);
    m.AddSeparator(m_sourceMenu);
    item(m_sourceMenu, CmdVariantGapps, IDS_MI_VARIANT_GAPPS, L"", true);
    item(m_sourceMenu, CmdVariantNoGapps, IDS_MI_VARIANT_NOGAPPS, L"", true);
    m.AddSeparator(m_sourceMenu);
    item(m_sourceMenu, CmdReleases, IDS_MI_RELEASES);

    HMENU bluetooth = m.AddMenu(Text::Get(IDS_MENU_BLUETOOTH));
    item(bluetooth, CmdBtStart, IDS_MI_BT_START, L"Ctrl+B");
    item(bluetooth, CmdBtStop, IDS_MI_BT_STOP);
    m.AddSeparator(bluetooth);
    item(bluetooth, CmdBtAutostart, IDS_MI_BT_AUTOSTART);
    m.AddSeparator(bluetooth);
    item(bluetooth, CmdBtLog, IDS_MI_BT_LOG);

    // Android: the two things opened most often, then one submenu per subject.
    HMENU android = m.AddMenu(Text::Get(IDS_MENU_ANDROID));
    item(android, CmdAndroidSettings, IDS_MI_ANDROID_SETTINGS);
    item(android, CmdAndroidFiles, IDS_MI_ANDROID_FILES);
    m.AddItem(android, CmdUsbDevices, Text::Get(IDS_USB_TITLE) + L"…", L"Ctrl+U");
    m.AddSeparator(android);

    HMENU play = m.AddSubmenu(android, L"Google Play");  // a product name, the same in every language
    item(play, CmdRegister, IDS_TRAY_REGISTER);
    item(play, CmdRefreshGooglePlay, IDS_MI_REFRESH_GOOGLE_PLAY);

    HMENU files = m.AddSubmenu(android, Text::Get(IDS_MI_GROUP_FILES));
    item(files, CmdShareFolders, IDS_MI_SHARE_FOLDERS);
    item(files, CmdOpenSharedFolder, IDS_MI_OPEN_SHARED);
    m.AddSeparator(files);
    item(files, CmdWindowsDrives, IDS_MI_WINDOWS_DRIVES);
    m_foldersMenu = m.AddSubmenu(files, Text::Get(IDS_MI_WINDOWS_FOLDERS));
    item(m_foldersMenu, CmdWindowsFolderAdd, IDS_MI_WINDOWS_FOLDER_ADD);  // the folders go above it as it opens
    m.AddSeparator(files);
    item(files, CmdAndroidDrive, IDS_MI_ANDROID_DRIVE);
    item(files, CmdAndroidUnc, IDS_MI_ANDROID_UNC);

    HMENU integration = m.AddSubmenu(android, Text::Get(IDS_MI_GROUP_WINDOWS));
    item(integration, CmdAppsInWindows, IDS_MI_APPS_IN_WINDOWS);
    item(integration, CmdAppsFolder, IDS_MI_APPS_FOLDER);
    item(integration, CmdWebLinks, IDS_MI_WEB_LINKS);
    m.AddSeparator(integration);
    item(integration, CmdShareClipboard, IDS_MI_SHARE_CLIPBOARD);
    item(integration, CmdAndroidProxy, IDS_MI_ANDROID_PROXY);
    m.AddSeparator(android);

    HMENU performance = m.AddSubmenu(android, Text::Get(IDS_MI_GROUP_PERFORMANCE));
    HMENU memory = m.AddSubmenu(performance, Text::Get(IDS_MI_MEMORY));
    item(memory, CmdMemoryDefault, IDS_MI_MEMORY_DEFAULT, L"", true);
    for (std::size_t i = 0; i < std::size(kMemorySizesGb); ++i)
        m.AddItem(memory, static_cast<UINT>(CmdMemory4 + i), Text::Format(IDS_MI_MEMORY_GB, kMemorySizesGb[i]), {}, true);
    m.AddSeparator(performance);
    item(performance, CmdGles31, IDS_MI_GLES31);  // built on WSA-Next's own host graphics libraries
    item(performance, CmdVulkanApps, IDS_MI_VULKAN_APPS);
#if defined(_M_ARM64)
    item(performance, CmdArm32, IDS_MI_ARM32);
#endif
    m.AddSeparator(performance);
    item(performance, CmdReturnMemory, IDS_MI_RETURN_MEMORY);

    HMENU keymapper = m.AddSubmenu(android, Text::Get(IDS_MI_KEYMAPPER));
    item(keymapper, CmdKeymapper, IDS_MI_KEYMAPPER_ON);
    item(keymapper, CmdKeymapperHelp, IDS_MI_KEYMAPPER_HELP);
    item(keymapper, CmdNativeMouse, IDS_MI_NATIVE_MOUSE);
    item(keymapper, CmdKeepCamera, IDS_MI_KEEP_CAMERA);
    m.AddSeparator(keymapper);
    item(keymapper, CmdKeymapImport, IDS_MI_KEYMAP_IMPORT);
    item(keymapper, CmdKeymapFolder, IDS_MI_KEYMAP_FOLDER);
    m.AddSeparator(keymapper);
    // The keys in the shortcut column; the menus are built anew when one changes (EditShortcutKey).
    item(keymapper, CmdScreenshotKey, IDS_MI_SCREENSHOT_KEY, Host::ScreenshotKey().c_str());
    item(keymapper, CmdMuteKey, IDS_MI_MUTE_KEY, Host::MuteKey().c_str());
    item(keymapper, CmdScreenshotFolder, IDS_MI_SCREENSHOT_FOLDER);
    item(keymapper, CmdOpenScreenshots, IDS_MI_OPEN_SCREENSHOTS);

    HMENU background = m.AddSubmenu(android, Text::Get(IDS_MI_GROUP_BACKGROUND));
    item(background, CmdKeepRunning, IDS_MI_KEEP_RUNNING, L"", true);
    item(background, CmdRunReady, IDS_MI_RUN_READY, L"", true);
    item(background, CmdRunNeeded, IDS_MI_RUN_NEEDED, L"", true);
    m.AddSeparator(background);
    item(background, CmdStopWithLastWindow, IDS_MI_STOP_WITH_LAST_WINDOW);
    m.AddSeparator(background);
    item(background, CmdBtAutostart, IDS_MI_BT_AUTOSTART);  // also in the Bluetooth menu
    item(background, CmdTray, IDS_MI_TRAY);
    m.AddSeparator(android);

    HMENU hardware = m.AddSubmenu(android, Text::Get(IDS_MI_GROUP_HARDWARE));
    item(hardware, CmdBtToggle, IDS_SYS_BLUETOOTH);
    item(hardware, CmdNfc, IDS_MI_NFC);

    HMENU root = m.AddSubmenu(android, Text::Get(IDS_MI_GROUP_SECURITY));
    item(root, CmdElevation, IDS_MI_ELEVATION);
    item(root, CmdElevationSu, IDS_MI_ELEVATION_SU);
    item(root, CmdElevationMagisk, IDS_MI_ELEVATION_MAGISK);
    item(root, CmdElevationKernelSu, IDS_MI_ELEVATION_KERNELSU);
    m.AddSeparator(root);
    item(root, CmdScreenLock, IDS_MI_SCREEN_LOCK);
    HMENU remember = m.AddSubmenu(root, Text::Get(IDS_MI_HELLO_REMEMBER));
    item(remember, CmdHelloRememberOff, IDS_MI_HELLO_REMEMBER_OFF, L"", true);
    item(remember, CmdHelloRemember5, IDS_MI_HELLO_REMEMBER_5, L"", true);
    item(remember, CmdHelloRemember30, IDS_MI_HELLO_REMEMBER_30, L"", true);
    item(remember, CmdHelloRememberLock, IDS_MI_HELLO_REMEMBER_LOCK, L"", true);

    HMENU developer = m.AddSubmenu(android, Text::Get(IDS_MI_GROUP_DEVELOPER));
    item(developer, CmdDeveloperMode, IDS_MI_DEV_MODE);
    item(developer, CmdCopyAdb, IDS_MI_COPY_ADB);
    m.AddSeparator(developer);
    item(developer, CmdDebugMode, IDS_MI_DEBUG_MODE);

    HMENU view = m.AddMenu(Text::Get(IDS_MENU_VIEW));
    item(view, CmdApps, IDS_MI_APPS, L"Ctrl+P");
    m.AddSeparator(view);
    item(view, CmdViewLog, IDS_MI_LOG, L"Ctrl+L");
    item(view, CmdCopyLog, IDS_MI_COPY_LOG);
    item(view, CmdClearLog, IDS_MI_CLEAR_LOG);
    m.AddSeparator(view);
    HMENU theme = m.AddSubmenu(view, Text::Get(IDS_MI_THEME));
    item(theme, CmdThemeAuto, IDS_MI_THEME_AUTO, L"", true);
    item(theme, CmdThemeLight, IDS_MI_THEME_LIGHT, L"", true);
    item(theme, CmdThemeDark, IDS_MI_THEME_DARK, L"", true);
    // Language: follow Windows, or English (built in) / one of the language files, each named in itself
    // and with its coverage, so a half-done translation is visible. A long list is shared evenly
    // among columns (kRows at most each) laid out as a grid: every column starts with two rows -
    // "Windows language" and a line in the first, an empty row and a line in the others - so the
    // languages stand row by row.
    HMENU language = m.AddSubmenu(view, Text::Get(IDS_MI_LANGUAGE));
    m_languages = Text::Available();
    const std::size_t count = std::min<std::size_t>(m_languages.size(), CmdLanguageLast - CmdLanguageFirst + 1);
    constexpr std::size_t kRows = 12;
    const std::size_t columns = std::max<std::size_t>(1, (count + kRows - 1) / kRows);
    const std::size_t rows = std::max<std::size_t>(1, (count + columns - 1) / columns);
    m.AddItem(language, CmdLanguageAuto, Text::Format(IDS_LANGUAGE_AUTO, LanguageName(Text::Detect())), {}, true);
    m.AddSeparator(language);
    for (std::size_t i = 0; i < count; ++i) {
        if (i > 0 && i % rows == 0) {
            m.AddSeparator(language, true, true);
            m.AddSeparator(language);
        }
        const Text::Language& l = m_languages[i];
        m.AddItem(language, static_cast<UINT>(CmdLanguageFirst + i), l.name, l.code == L"en" ? std::wstring() : std::format(L"{}%", l.Coverage()),
                  true);
    }

    HMENU help = m.AddMenu(Text::Get(IDS_MENU_HELP));
    item(help, CmdUpdateApp, IDS_MI_UPDATE_APP);
    item(help, CmdUpdateCheck, IDS_MI_UPDATE_CHECK);
    item(help, CmdUpdateInstall, IDS_MI_UPDATE_INSTALL);
    m.AddSeparator(help);
    item(help, CmdHelpCli, IDS_MI_HELP_CLI, L"F1");
    item(help, CmdAbout, IDS_MI_ABOUT);

    m_logMenu = m.CreatePopup();
    item(m_logMenu, CmdCopyLog, IDS_MI_COPY_LOG, L"Ctrl+C");
    item(m_logMenu, CmdClearLog, IDS_MI_CLEAR_LOG);

    // An app in the apps panel: its "More" button, a right click, Shift+F10.
    m_appMenu = m.CreatePopup();
    item(m_appMenu, CmdAppLaunch, IDS_MI_APP_LAUNCH, L"Enter");
    item(m_appMenu, CmdAppSettings, IDS_MI_APP_SETTINGS);
    item(m_appMenu, CmdAppForLaunch, IDS_MI_APP_FOR_LAUNCH);
    item(m_appMenu, CmdAppStore, IDS_MI_APP_STORE);
    item(m_appMenu, CmdAppShortcut, IDS_MI_APP_SHORTCUT);
    item(m_appMenu, CmdAppCopy, IDS_MI_APP_COPY);
    m.AddSeparator(m_appMenu);
    item(m_appMenu, CmdAppClear, IDS_MI_APP_CLEAR);
    item(m_appMenu, CmdAppUninstall, IDS_MI_APP_UNINSTALL, L"Del");
    m.AddSeparator(m_appMenu);
    item(m_appMenu, CmdAppsRefresh, IDS_MI_APPS_REFRESH);

    RECT client{};
    GetClientRect(m_hwnd, &client);
    if (client.right > 0) Layout();  // the menu bar width depends on the language
}

void MainWindow::BuildAccelerators() {
    ACCEL keys[] = {
        {FVIRTKEY | FCONTROL, 'I', CmdInstall}, {FVIRTKEY, VK_F5, CmdCheck},          {FVIRTKEY | FCONTROL, 'R', CmdLaunch},
        {FVIRTKEY | FCONTROL, 'O', CmdInstallApk}, {FVIRTKEY | FCONTROL, 'P', CmdApps},
        {FVIRTKEY | FCONTROL, 'Q', CmdExit},    {FVIRTKEY | FCONTROL, 'E', CmdSourceCustom}, {FVIRTKEY | FCONTROL, 'L', CmdViewLog},
        {FVIRTKEY | FCONTROL, 'U', CmdUsbDevices},
        {FVIRTKEY, VK_F1, CmdHelpCli},          {FVIRTKEY | FCONTROL, 'B', CmdBtStart},      {FVIRTKEY | FCONTROL | FSHIFT, 'R', CmdStopWsa},
    };
    m_accel.reset(CreateAcceleratorTableW(keys, static_cast<int>(std::size(keys))));
}

// Android > Windows folders in Android: the folders added, each with the place it has in Android, then
// "Add a folder". A click on a folder removes it.
void MainWindow::FillWindowsFolders() {
    m_menu.Clear(m_foldersMenu);
    m_folderItems = Host::WindowsFolders();
    if (m_folderItems.size() > CmdWindowsFolderLast - CmdWindowsFolderFirst + 1) m_folderItems.resize(CmdWindowsFolderLast - CmdWindowsFolderFirst + 1);
    const std::vector<Host::WindowsShare> shares = Host::WindowsShares();
    for (std::size_t i = 0; i < m_folderItems.size(); ++i) {
        std::wstring where;
        for (const Host::WindowsShare& share : shares)
            if (_wcsicmp(share.path.c_str(), m_folderItems[i].c_str()) == 0) where = L"PC/" + share.name;
        m_menu.AddItem(m_foldersMenu, static_cast<UINT>(CmdWindowsFolderFirst + i), m_folderItems[i], where);
    }
    if (!m_folderItems.empty()) m_menu.AddSeparator(m_foldersMenu);
    m_menu.AddItem(m_foldersMenu, CmdWindowsFolderAdd, Text::Get(IDS_MI_WINDOWS_FOLDER_ADD));
}

// Enabled / checked state of every item of `menu`, from the same rules as the buttons.
void MainWindow::ApplyMenuState(HMENU menu) const {
    const std::wstring source = SourceKey();
    const bool automatic = Text::Automatic();
    const std::wstring language = Text::Current();
    const std::uint32_t remember = Host::HelloRememberMinutes();
    const std::uint64_t memory = Install::VmMemory();
    const Install::SubsystemResources running = Install::WsaSubsystemResources();
    const ThemeMode theme = GetThemeMode();
    if (menu == m_dataSizeMenu) m_dataDisk = Core::DataSize::Current();  // a read of the disk's header, WSA running or not
    for (int i = 0; i < GetMenuItemCount(menu); ++i) {
        const UINT id = GetMenuItemID(menu, i);
        if (id == static_cast<UINT>(-1) || id == 0) continue;  // separator or submenu
        EnableMenuItem(menu, id, MF_BYCOMMAND | (Can(id) ? MF_ENABLED : MF_GRAYED));
        bool checked = false;
        if (id == CmdLanguageAuto) {
            checked = automatic;
        } else if (id >= CmdWindowsFolderFirst && id <= CmdWindowsFolderLast) {
            checked = true;  // shared: a click removes it
        } else if (id >= CmdDataSizeFirst && id <= CmdDataSizeLast) {
            checked = m_dataDisk && m_dataDisk->size == std::uint64_t{Core::DataSize::kSizesGb[id - CmdDataSizeFirst]} << 30;
        } else if (id >= CmdLanguageFirst && id <= CmdLanguageLast) {
            const std::size_t index = id - CmdLanguageFirst;
            checked = !automatic && index < m_languages.size() && m_languages[index].code == language;
        } else {
            switch (id) {
            case CmdUpdateCheck: checked = Core::Update::AutomaticCheck(); break;
            case CmdUpdateInstall: checked = Core::Update::AutomaticInstall(); break;
            case CmdSourceGitHub: checked = source == L"github"; break;
            case CmdSourceMirror: checked = source == L"mirror"; break;
            case CmdSourceLocal: checked = source == L"local"; break;
            case CmdSourceCustom: checked = source == L"custom"; break;
            case CmdVariantGapps: checked = !WantNoGapps(); break;
            case CmdVariantNoGapps: checked = WantNoGapps(); break;
            case CmdViewLog: checked = m_logVisible; break;
            case CmdApps: checked = m_apps.IsOpen(); break;
            case CmdAppForLaunch: checked = m_apps.SelectedIsLaunchButtonApp(); break;
            case CmdBtAutostart: checked = m_btAutostart; break;
            case CmdBtToggle: checked = m_btRunning; break;
            case CmdNfc: checked = Host::NfcEnabled(); break;
            case CmdElevation: checked = Host::ElevationEnabled(); break;
            case CmdElevationSu: checked = Host::ElevationSuEnabled() && !Host::MagiskEnabled() && !Host::KernelSuEnabled(); break;
            case CmdElevationMagisk: checked = Host::MagiskEnabled(); break;
            case CmdElevationKernelSu: checked = Host::KernelSuEnabled(); break;
            case CmdShareFolders: checked = Install::UserFolderSharing(); break;
            case CmdDeveloperMode: checked = Install::DeveloperMode(); break;
            case CmdDebugMode: checked = Host::DebugModeWanted(); break;  // root for apps has it on, too
            case CmdGles31: checked = Install::Gles31(); break;
            case CmdWebLinks: checked = m_system && m_system->package && Install::WebLinks(m_system->package->location); break;
            case CmdVulkanApps: checked = Install::VulkanForApps(); break;
            case CmdArm32: checked = Host::Arm32Enabled(); break;
            case CmdThemeAuto: checked = theme == ThemeMode::Automatic; break;
            case CmdThemeLight: checked = theme == ThemeMode::Light; break;
            case CmdThemeDark: checked = theme == ThemeMode::Dark; break;
            case CmdMemoryDefault: checked = memory == 0; break;
            case CmdMemory4: case CmdMemory6: case CmdMemory8: case CmdMemory12: case CmdMemory16:
                checked = memory == std::uint64_t{kMemorySizesGb[id - CmdMemory4]} << 30;
                break;
            case CmdTray: checked = Host::TrayEnabled(); break;
            case CmdStopWithLastWindow: checked = Host::StopWithLastWindowEnabled(); break;
            case CmdReturnMemory: checked = Host::ReturnMemoryEnabled(); break;
            case CmdKeepRunning: checked = running == Install::SubsystemResources::Continuous; break;
            case CmdRunReady: checked = running == Install::SubsystemResources::PartiallyRunning; break;
            case CmdRunNeeded: checked = running == Install::SubsystemResources::AsNeeded; break;
            case CmdKeymapper: checked = Host::KeymapperEnabled(); break;
            case CmdNativeMouse: checked = Host::NativeMouseEnabled(); break;
            case CmdKeepCamera: checked = Host::KeepCameraEnabled(); break;
            case CmdAppsInWindows: checked = Host::AppsInWindowsEnabled(); break;
            case CmdAppsFolder: checked = !Host::AppsFolder().empty(); break;
            case CmdAndroidDrive: checked = Host::GetAndroidDriveMode() == Host::AndroidDriveMode::Letter; break;
            case CmdAndroidUnc: checked = Host::GetAndroidDriveMode() == Host::AndroidDriveMode::Unc; break;
            case CmdAndroidProxy: checked = Host::AndroidProxyEnabled(); break;
            case CmdWindowsDrives: checked = Host::WindowsDrivesEnabled(); break;
            case CmdHelloRememberOff: checked = remember == 0; break;
            case CmdHelloRemember5: checked = remember == 5; break;
            case CmdHelloRemember30: checked = remember == 30; break;
            case CmdHelloRememberLock: checked = remember == Host::kHelloUntilLocked; break;
            default: continue;
            }
        }
        CheckMenuItem(menu, id, MF_BYCOMMAND | (checked ? MF_CHECKED : MF_UNCHECKED));
    }
}

void MainWindow::ShowContextMenu(HWND target, POINT screen) {
    if (target == m_log.hwnd()) m_menu.TrackContext(m_hwnd, m_logMenu, screen);
}

}  // namespace WN::Ui
