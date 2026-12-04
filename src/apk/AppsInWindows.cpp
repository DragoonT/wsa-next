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

fs::path StartMenuFolder() {
    PWSTR raw = nullptr;
    fs::path path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &raw))) path = raw;
    CoTaskMemFree(raw);
    return path;
}

// False while its writer still has it open: the next change notification tries again.
bool MoveShortcut(const fs::path& from, const fs::path& to) {
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) return false;
    SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, from.c_str(), nullptr);
    SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW, to.c_str(), nullptr);
    return true;
}

bool SameFolder(const fs::path& a, const fs::path& b) {
    return !a.empty() && !b.empty() && _wcsicmp(a.lexically_normal().c_str(), b.lexically_normal().c_str()) == 0;
}

}  // namespace

unsigned HideAndroidApps() {
    unsigned changed = 0;
    const fs::path hidden = Install::HiddenShortcutsFolder();
    std::error_code ec;
    if (!hidden.empty()) fs::create_directories(hidden, ec);
    if (!hidden.empty() && fs::is_directory(hidden, ec)) {
        for (const auto& app : LauncherApps()) {
            // WsaClient's own entries only. Android's Settings is WSA-Next's door to Android, not an app.
            if (!app.wsaAlias || app.package == L"com.android.settings" || SameFolder(app.shortcut.parent_path(), hidden)) continue;
            if (MoveShortcut(app.shortcut, hidden / app.shortcut.filename())) ++changed;
        }
    }
    return changed + Install::HideAndroidAppEntries(true);
}

unsigned ShowAndroidApps() {
    unsigned changed = 0;
    const fs::path hidden = Install::HiddenShortcutsFolder();
    const fs::path start = StartMenuFolder();
    std::error_code ec;
    if (!hidden.empty() && !start.empty() && fs::is_directory(hidden, ec)) {
        std::vector<fs::path> shortcuts;
        for (fs::directory_iterator it(hidden, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
            if (_wcsicmp(it->path().extension().c_str(), L".lnk") == 0) shortcuts.push_back(it->path());
        for (const auto& lnk : shortcuts) {
            // WsaClient may have written the app's shortcut again meanwhile: its own is newer.
            std::error_code e;
            if (fs::exists(start / lnk.filename(), e)) {
                fs::remove(lnk, e);
                ++changed;
            } else if (MoveShortcut(lnk, start / lnk.filename())) {
                ++changed;
            }
        }
    }
    return changed + Install::HideAndroidAppEntries(false);
}

void RunAppsHiding(std::stop_token stop) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // shortcuts are read through the shell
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
        if (const unsigned n = HideAndroidApps()) Bt::Log("apps in Windows: {} shortcuts, entries or registrations of Android apps hidden", n);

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
    if (SUCCEEDED(com)) CoUninitialize();
}

}  // namespace WN::Apk
