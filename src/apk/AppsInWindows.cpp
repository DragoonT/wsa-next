// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "apk/AppsInWindows.h"
#include "apk/Transfer.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "install/Package.h"
#include "install/Traces.h"
#include "resources/resource.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <Windows.h>
#include <ShlObj.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace WN::Apk {
namespace fs = std::filesystem;
namespace {

// Shortcuts are read through the shell; the background host's main thread and the command line
// have no apartment of their own. Another apartment already on the thread serves as well.
class ComForShortcuts {
public:
    ComForShortcuts() noexcept : m_hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ComForShortcuts(const ComForShortcuts&) = delete;
    ComForShortcuts& operator=(const ComForShortcuts&) = delete;
    ~ComForShortcuts() { if (SUCCEEDED(m_hr)) CoUninitialize(); }

private:
    HRESULT m_hr;
};

fs::path StartMenuFolder() {
    PWSTR raw = nullptr;
    fs::path path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &raw))) path = raw;
    CoTaskMemFree(raw);
    return path;
}

bool SameFolder(const fs::path& a, const fs::path& b) {
    return !a.empty() && !b.empty() && _wcsicmp(a.lexically_normal().c_str(), b.lexically_normal().c_str()) == 0;
}

// Moves `lnk` into the folder `to`. A shortcut of the same name already there stays when it is
// newer (WsaClient wrote it again meanwhile), and `lnk` goes. False while its writer still has it
// open: the next change notification tries again.
bool PlaceShortcut(const fs::path& lnk, const fs::path& to) {
    const fs::path target = to / lnk.filename();
    std::error_code there, here;
    const auto targetTime = fs::last_write_time(target, there);
    const auto lnkTime = fs::last_write_time(lnk, here);
    if (!there && !here && targetTime >= lnkTime) {
        if (!fs::remove(lnk, here)) return false;
        SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, lnk.c_str(), nullptr);
        return true;
    }
    std::error_code ec;
    fs::create_directories(to, ec);
    if (!MoveFileExW(lnk.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) return false;
    SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, lnk.c_str(), nullptr);
    SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW, target.c_str(), nullptr);
    return true;
}

// WsaClient's record that it made the Android apps' entries, for the languages in it. Its last
// write time, under this value of WSA-Next's settings, says which making the host has answered.
constexpr wchar_t kPopulatedMarker[] = L"language_list_for_populated_apps";
constexpr wchar_t kPopulatedSeenSetting[] = L"PopulatedAppsSeen";

struct ChangeFindTraits {  // FindFirstChangeNotification reports failure as INVALID_HANDLE_VALUE
    using Type = HANDLE;
    static Type Invalid() noexcept { return INVALID_HANDLE_VALUE; }
    static void Close(Type h) noexcept { FindCloseChangeNotification(h); }
};
using ChangeFind = Unique<ChangeFindTraits>;

// Set by WsaVmEnded, for RunSystemAppShortcuts.
HANDLE VmEndedEvent() {
    static const KernelHandle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    return event.get();
}

// The marker's last write, as text; empty while there is none.
std::wstring MarkerTime(const fs::path& localState) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW((localState / kPopulatedMarker).c_str(), GetFileExInfoStandard, &data)) return {};
    return std::to_wstring((std::uint64_t{data.ftLastWriteTime.dwHighDateTime} << 32) | data.ftLastWriteTime.dwLowDateTime);
}

// WSA-Next's entries for Android's Settings and Files that WSA-Next made and that are now nowhere:
// not in the Start menu, the apps' folder or the hidden folder. How many were made again.
unsigned MakeSystemAppShortcutsAgain(const fs::path& iconFile) {
    struct Entry {
        const wchar_t* package;
        const wchar_t* setting;
        DWORD made;  // the setting's value when it is missing
        UINT name;
        int icon;
    };
    static constexpr Entry kEntries[] = {
        {Install::kAndroidSettingsPackage, Config::kSettingsShortcutSetting, 1, IDS_START_ANDROID_SETTINGS, 1},
        {Install::kAndroidFilesPackage, Config::kFilesShortcutSetting, 0, IDS_START_ANDROID_FILES, 2},
    };
    unsigned made = 0;
    for (const Entry& entry : kEntries) {
        if (Settings::ReadDword(entry.setting, entry.made) == 0 || Install::HasSystemAppShortcut(entry.package)) continue;
        if (Install::CreateSystemAppShortcut(entry.package, Text::Get(entry.name), iconFile, entry.icon)) ++made;
    }
    return made;
}

}  // namespace

unsigned PlaceAndroidApps(bool hide) {
    const ComForShortcuts com;
    const fs::path start = StartMenuFolder();
    const fs::path group = Install::AppsStartMenuFolder();
    const fs::path hidden = Install::HiddenShortcutsFolder();
    const fs::path shown = group.empty() ? start : group;
    unsigned changed = 0;
    for (const fs::path& from : {start, group, hidden}) {
        if (from.empty()) continue;
        for (const auto& app : LauncherAppsIn(from)) {
            // WsaClient's own entries, and WSA-Next's of Android's Settings and Files, made the same
            // way: hidden with the apps too (#138), WSA-Next's Android menu and apps panel open them.
            if (!app.wsaAlias) continue;
            const fs::path& to = hide ? hidden : shown;
            if (to.empty() || SameFolder(from, to)) continue;
            if (PlaceShortcut(app.shortcut, to)) ++changed;
        }
    }
    return changed + Install::HideAndroidAppEntries(hide);
}

void ReleaseAppsFolder(const fs::path& folder) {
    const ComForShortcuts com;
    const fs::path start = StartMenuFolder();
    if (folder.empty() || start.empty() || SameFolder(folder, start)) return;
    for (const auto& app : LauncherAppsIn(folder))
        if (app.wsaAlias) PlaceShortcut(app.shortcut, start);
    std::error_code ec;
    if (fs::remove(folder, ec)) SHChangeNotify(SHCNE_RMDIR, SHCNF_PATHW, folder.c_str(), nullptr);  // only when empty
}

void RunAppsPlacing(std::stop_token stop, bool hide) {
    const ComForShortcuts com;
    const KernelHandle stopped(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(stop, [event = stopped.get()] { SetEvent(event); });

    // WsaClient writes "<label>.lnk" in the Start menu's Programs folder, its "Installed apps" entry
    // below Uninstall, and the entry's Default apps registration in RegisteredApplications.
    const fs::path start = StartMenuFolder();
    const FileHandle folder(start.empty() ? INVALID_HANDLE_VALUE
                                          : CreateFileW(start.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr));
    const KernelHandle folderChanged(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    OVERLAPPED overlapped{};
    overlapped.hEvent = folderChanged.get();
    alignas(DWORD) std::array<std::byte, 4096> changes{};  // not read: any change means a new pass

    RegKey entries, defaults;
    RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, KEY_NOTIFY, entries.put());
    RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", 0, KEY_NOTIFY, defaults.put());
    const KernelHandle entriesChanged(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    const KernelHandle defaultsChanged(CreateEventW(nullptr, FALSE, FALSE, nullptr));

    bool folderArmed = false, entriesArmed = false, defaultsArmed = false;
    for (;;) {
        // Armed before each pass, so that nothing written during it is missed. Our own changes wake
        // the loop once more; a pass that finds nothing changes nothing, and the loop rests.
        if (!folderArmed && folder) {
            ResetEvent(folderChanged.get());
            folderArmed = ReadDirectoryChangesW(folder.get(), changes.data(), static_cast<DWORD>(changes.size()), FALSE,
                                                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE, nullptr, &overlapped, nullptr) != FALSE;
        }
        if (!entriesArmed && entries)
            entriesArmed = RegNotifyChangeKeyValue(entries.get(), TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC,
                                                   entriesChanged.get(), TRUE) == ERROR_SUCCESS;
        if (!defaultsArmed && defaults)
            defaultsArmed = RegNotifyChangeKeyValue(defaults.get(), FALSE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC,
                                                    defaultsChanged.get(), TRUE) == ERROR_SUCCESS;
        if (const unsigned n = PlaceAndroidApps(hide); n && hide)
            Bt::Log("apps in Windows: {} shortcuts, entries or registrations of Android apps hidden", n);
        else if (n)
            Bt::Log("apps in Windows: {} shortcuts of Android apps moved to their Start menu folder", n);

        const HANDLE events[] = {stopped.get(), folderChanged.get(), entriesChanged.get(), defaultsChanged.get()};
        const DWORD wait = WaitForMultipleObjects(static_cast<DWORD>(std::size(events)), events, FALSE, INFINITE);
        if (wait == WAIT_OBJECT_0 + 1) {
            DWORD bytes = 0;
            GetOverlappedResult(folder.get(), &overlapped, &bytes, FALSE);
            folderArmed = false;
        } else if (wait == WAIT_OBJECT_0 + 2) {
            entriesArmed = false;
        } else if (wait == WAIT_OBJECT_0 + 3) {
            defaultsArmed = false;
        } else {
            break;  // stopped (or the wait failed)
        }
    }
    if (folderArmed) {
        CancelIoEx(folder.get(), &overlapped);
        DWORD bytes = 0;
        GetOverlappedResult(folder.get(), &overlapped, &bytes, TRUE);
    }
}

void RunSystemAppShortcuts(std::stop_token stop, const fs::path& iconFile) {
    const ComForShortcuts com;
    const KernelHandle stopped(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const HANDLE vmEnded = VmEndedEvent();
    if (!stopped || !vmEnded) return;
    const std::stop_callback onStop(stop, [event = stopped.get()] { SetEvent(event); });
    const fs::path data = Install::PackageDataFolder();
    const fs::path start = StartMenuFolder();
    if (data.empty() || start.empty()) return;
    const fs::path localState = data / L"LocalState";
    // From a making until the end of that VM: WsaClient goes over its entries again while the new
    // Android settles (seen half a minute after the making) and takes WSA-Next's away each time.
    bool guarding = false;
    // WsaClient was told to make every app's entries (Install::RemakeAppRecords): it has made those
    // of the user's apps, and the copies bring back the ones of Android's own, for the packages this
    // Android has. Until that VM ends, as above: WsaClient takes some away again.
    bool remade = false;
    std::optional<std::set<std::wstring>> installed;
    auto bringBack = [&](bool last) {
        if (auto now = InstalledPackages(stop)) installed = std::move(now);
        if (installed || last) Install::RestoreAppRecords(installed ? &*installed : nullptr, false);
    };
    for (;;) {
        // The nearest of LocalState, the package's data folder and Packages that is there: a new
        // registration makes them at WSA's first start. Armed before anything is read, so that
        // nothing written meanwhile is missed.
        std::error_code ec;
        fs::path watched = localState;
        DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE;
        if (!fs::is_directory(watched, ec)) {
            watched = data;
            filter = FILE_NOTIFY_CHANGE_DIR_NAME;
        }
        if (!fs::is_directory(watched, ec)) watched = data.parent_path();
        const ChangeFind changed(FindFirstChangeNotificationW(watched.c_str(), FALSE, filter));
        if (!changed) return;
        const bool guarded = guarding;  // the Start menu is watched in this round (its watch may fail: a folder on a server)
        const ChangeFind entries(guarded ? FindFirstChangeNotificationW(start.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME) : INVALID_HANDLE_VALUE);

        unsigned made = 0;
        const std::wstring marker = MarkerTime(localState);
        if (!Settings::Exists(kPopulatedSeenSetting)) {
            // The first look of this host: a marker already there is from a making nobody answered,
            // and an entry missing then may be one the user deleted. No marker yet: the next is new.
            Settings::Write(kPopulatedSeenSetting, marker);
        } else if (!marker.empty() && marker != Settings::Read(kPopulatedSeenSetting)) {
            Settings::Write(kPopulatedSeenSetting, marker);
            made = MakeSystemAppShortcutsAgain(iconFile);
            guarding = Guest::FindWsaVm().has_value();
            if (Install::RemakingAppRecords()) {
                remade = true;
                Bt::Log("apps in Windows: WSA made the Android apps' entries anew, those of Android's own come back from the copies");
                bringBack(!guarding);
            }
        } else if (guarding) {
            made = MakeSystemAppShortcutsAgain(iconFile);
            if (remade) bringBack(false);
        }
        if (remade && !guarding) {
            Install::AppRecordsRemade();
            remade = false;
        }
        if (made)
            Bt::Log("apps in Windows: WSA made the Android apps' entries anew and took {} of WSA-Next's away (Android Settings, "
                    "Android Files); made again",
                    made);
        if (guarding && !guarded) continue;  // armed again, with the Start menu

        const HANDLE events[] = {stopped.get(), vmEnded, changed.get(), entries.get()};
        const DWORD wait = WaitForMultipleObjects(entries ? 4 : 3, events, FALSE, INFINITE);  // no handle twice
        if (wait == WAIT_OBJECT_0 + 1) {
            if (remade) bringBack(true);
            guarding = false;
        }
        else if (wait != WAIT_OBJECT_0 + 2 && wait != WAIT_OBJECT_0 + 3) break;  // stopped, or the wait failed
    }
}

void WsaVmEnded() {
    if (const HANDLE event = VmEndedEvent()) SetEvent(event);
}

}  // namespace WN::Apk
