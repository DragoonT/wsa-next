// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "apk/AppsInWindows.h"
#include "apk/Transfer.h"
#include "bluetooth/Log.h"
#include "install/Traces.h"
#include "support/Handle.h"
#include <Windows.h>
#include <ShlObj.h>
#include <array>
#include <filesystem>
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
            // WsaClient's own entries (and WSA-Next's of Android's Settings and Files, made the same way).
            if (!app.wsaAlias) continue;
            // Android's Settings and Files are WSA-Next's doors to Android: grouped with the apps,
            // never hidden.
            const bool door = app.package == Install::kAndroidSettingsPackage || app.package == Install::kAndroidFilesPackage;
            const fs::path& to = hide && !door ? hidden : shown;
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

}  // namespace WN::Apk
