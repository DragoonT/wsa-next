// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "install/Thumbnails.h"
#include "support/Handle.h"
#include <Windows.h>
#include <RestartManager.h>
#include <ShlObj.h>
#include <iterator>
#include <string>
#include <vector>

#pragma comment(lib, "rstrtmgr.lib")
#pragma comment(lib, "advapi32.lib")

namespace WN::Install {
namespace {

// The handler's class, as src\thumbnail\Provider.cpp and build_msi.ps1 have it. Never change it.
constexpr wchar_t kClsid[] = L"{CA11E3D6-E5D2-4BE0-9016-48CC0FAC7624}";
constexpr wchar_t kName[] = L"WSA-Next thumbnails of Android apps";
constexpr wchar_t kClassKey[] = L"Software\\Classes\\CLSID\\{CA11E3D6-E5D2-4BE0-9016-48CC0FAC7624}";
constexpr wchar_t kApproved[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved";
constexpr const wchar_t* kTypes[] = {L".apk", L".apks", L".apkm", L".xapk"};

// Software\Classes\<type>\ShellEx and its IThumbnailProvider entry.
std::wstring ShellEx(const wchar_t* type) { return std::wstring(L"Software\\Classes\\") + type + L"\\ShellEx"; }
constexpr wchar_t kThumbnailEntry[] = L"{E357FCCD-A995-4576-B01F-234630154E96}";

bool SetString(const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, REG_SZ, value.c_str(),
                           static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

std::wstring GetString(const std::wstring& key, const wchar_t* name) {
    wchar_t value[MAX_PATH * 2]{};
    DWORD size = sizeof value - sizeof(wchar_t);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS) return {};
    return value;
}

// `key` deleted when nothing is left in it: no values, no subkeys. A file type's key may hold
// another program's association.
void DeleteIfEmpty(const std::wstring& key) {
    RegKey open;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, KEY_READ, open.put()) != ERROR_SUCCESS) return;
    DWORD keys = 1, values = 1;
    RegQueryInfoKeyW(open.get(), nullptr, nullptr, nullptr, &keys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
    open.reset();
    if (keys == 0 && values == 0) RegDeleteKeyW(HKEY_LOCAL_MACHINE, key.c_str());
}

}  // namespace

bool RegisterThumbnails(const std::filesystem::path& dll) {
    bool ok = SetString(kClassKey, nullptr, kName) && SetString(std::wstring(kClassKey) + L"\\InprocServer32", nullptr, dll.wstring()) &&
              SetString(std::wstring(kClassKey) + L"\\InprocServer32", L"ThreadingModel", L"Apartment") &&
              SetString(kApproved, kClsid, kName);
    for (const wchar_t* type : kTypes) ok = SetString(ShellEx(type) + L"\\" + kThumbnailEntry, nullptr, kClsid) && ok;
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}

void UnregisterThumbnails(const std::filesystem::path& dll) {
    const std::wstring server = GetString(std::wstring(kClassKey) + L"\\InprocServer32", nullptr);
    std::error_code ec;
    if (server.empty() || !std::filesystem::equivalent(server, dll, ec)) return;
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, kClassKey);
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, kClassKey);
    RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, kApproved, kClsid);
    for (const wchar_t* type : kTypes) {
        const std::wstring entry = ShellEx(type) + L"\\" + kThumbnailEntry;
        if (_wcsicmp(GetString(entry, nullptr).c_str(), kClsid) != 0) continue;  // another handler, not ours
        RegDeleteKeyW(HKEY_LOCAL_MACHINE, entry.c_str());
        DeleteIfEmpty(ShellEx(type));
        DeleteIfEmpty(std::wstring(L"Software\\Classes\\") + type);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    ReleaseThumbnailHandler(dll);
}

void ReleaseThumbnailHandler(const std::filesystem::path& dll) {
    DWORD session = 0;
    WCHAR key[CCH_RM_SESSION_KEY + 1]{};
    if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return;
    std::vector<RM_PROCESS_INFO> users;
    LPCWSTR files[] = {dll.c_str()};
    if (RmRegisterResources(session, 1, files, 0, nullptr, 0, nullptr) == ERROR_SUCCESS) {
        UINT needed = 0, count = 0;
        DWORD reasons = 0;
        if (RmGetList(session, &needed, &count, nullptr, &reasons) == ERROR_MORE_DATA && needed) {
            users.resize(needed);
            count = needed;
            users.resize(RmGetList(session, &needed, &count, users.data(), &reasons) == ERROR_SUCCESS ? count : 0);
        }
    }
    RmEndSession(session);
    for (const RM_PROCESS_INFO& user : users) {
        const KernelHandle process(OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, user.Process.dwProcessId));
        FILETIME created{}, exited{}, kernel{}, usermode{};
        wchar_t image[1024];
        DWORD length = static_cast<DWORD>(std::size(image));
        // The process Restart Manager saw (not a new one with its id), and a surrogate.
        if (!process || !GetProcessTimes(process.get(), &created, &exited, &kernel, &usermode) ||
            CompareFileTime(&created, &user.Process.ProcessStartTime) != 0 || !QueryFullProcessImageNameW(process.get(), 0, image, &length) ||
            _wcsicmp(std::filesystem::path(image).filename().c_str(), L"dllhost.exe") != 0)
            continue;
        if (TerminateProcess(process.get(), 0)) WaitForSingleObject(process.get(), 5000);
    }
}

}  // namespace WN::Install
