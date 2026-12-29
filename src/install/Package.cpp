// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "install/Package.h"
#include "install/Traces.h"
#include "host/AdbRelay.h"
#include "host/Guest.h"
#include "wifi/NameServers.h"
#include "support/Common.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <Windows.h>
#include <ShlObj.h>
#include <RestartManager.h>
#include <WtsApi32.h>
#include <TlHelp32.h>
#include <winevt.h>
#include <algorithm>
#include <charconv>
#pragma comment(lib, "rstrtmgr.lib")
#pragma comment(lib, "wevtapi.lib")
#pragma comment(lib, "wtsapi32.lib")
#include <sddl.h>
#include <shellapi.h>
#include <intrin.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Management.Core.h>
#include <winrt/Windows.Management.Deployment.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.System.h>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <span>
#include <sstream>
#include <thread>
#include <vector>

#pragma comment(lib, "windowsapp.lib")

namespace WN::Install {
namespace fs = std::filesystem;
using namespace winrt::Windows::Management::Deployment;
using winrt::Windows::Foundation::Uri;
namespace {

// The architecture of the dependency packages (VCLibs, UI.Xaml): that of this build and its release.
#if defined(_M_ARM64)
constexpr auto kDependencyArch = winrt::Windows::System::ProcessorArchitecture::Arm64;
#else
constexpr auto kDependencyArch = winrt::Windows::System::ProcessorArchitecture::X64;
#endif

std::wstring VersionText(const winrt::Windows::ApplicationModel::PackageVersion& v) {
    return std::format(L"{}.{}.{}.{}", v.Major, v.Minor, v.Build, v.Revision);
}

// "1.2.3.4" -> comparable 64-bit value
std::uint64_t VersionKey(std::wstring_view text) {
    std::uint64_t key = 0;
    int parts = 0;
    std::size_t pos = 0;
    while (parts < 4) {
        std::uint64_t n = 0;
        while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9') n = n * 10 + static_cast<std::uint64_t>(text[pos++] - L'0');
        key = (key << 16) | (n & 0xFFFF);
        ++parts;
        if (pos >= text.size() || text[pos] != L'.') break;
        ++pos;
    }
    return key << (16 * (4 - parts));
}

// Waits for a deployment operation and turns its failure into an error with the system's text.
Result<> Await(const winrt::Windows::Foundation::IAsyncOperationWithProgress<DeploymentResult, DeploymentProgress>& op,
               std::wstring_view what) {
    try {
        const DeploymentResult result = op.get();
        if (FAILED(result.ExtendedErrorCode())) {
            std::wstring text = std::wstring(result.ErrorText());
            return Fail(std::format(L"{}: {} (0x{:08X})", what, text, static_cast<unsigned>(result.ExtendedErrorCode())));
        }
        return {};
    } catch (const winrt::hresult_error& e) {
        return Fail(std::format(L"{}: {} (0x{:08X})", what, std::wstring(e.message()), static_cast<unsigned>(e.code())));
    }
}

struct Dependency {
    std::wstring name, minVersion;
};

std::vector<Dependency> ReadDependencies(const fs::path& manifest) {
    std::ifstream in(manifest, std::ios::binary);
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::wstring xml = FromUtf8(buffer.str());
    std::vector<Dependency> out;
    const std::wregex dep(LR"rx(<PackageDependency\s+[^>]*Name="([^"]+)"[^>]*MinVersion="([^"]+)")rx");
    for (std::wsregex_iterator it(xml.begin(), xml.end(), dep), end; it != end; ++it) out.push_back({(*it)[1].str(), (*it)[2].str()});
    return out;
}

}  // namespace

std::optional<PackageInfo> FindWsa() {
    try {
        PackageManager manager;
        for (const auto& package : manager.FindPackagesForUser(L"")) {
            if (package.Id().FamilyName() != Config::kPackageFamily) continue;
            PackageInfo info;
            info.fullName = package.Id().FullName();
            info.version = VersionText(package.Id().Version());
            info.developmentMode = package.IsDevelopmentMode();
            try {
                info.location = std::wstring(package.InstalledLocation().Path());
            } catch (const winrt::hresult_error&) {
                // Registered from a folder that is gone: Windows keeps such a registration with an
                // empty install location. It is still WSA's registration (an empty location).
            }
            return info;
        }
    } catch (const winrt::hresult_error&) {
    }
    return std::nullopt;
}

bool RegisteredElsewhere(const fs::path& folder) {
    const auto package = FindWsa();
    std::error_code ec;
    return package && !package->location.empty() && fs::exists(package->location, ec) && !fs::equivalent(package->location, folder, ec);
}

namespace {

// The current user's SID as text ("S-1-5-21-...").
std::wstring CurrentUserSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    const KernelHandle owned(token);
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<std::byte> buffer(size);
    if (!size || !GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) return {};
    PWSTR text = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text)) return {};
    std::wstring sid(text);
    LocalFree(text);
    return sid;
}

// The account name of a SID ("Marek"); the SID itself when it has none.
std::wstring AccountName(const std::wstring& sidText) {
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(sidText.c_str(), &sid)) return sidText;
    wchar_t name[256]{}, domain[256]{};
    DWORD nameSize = 256, domainSize = 256;
    SID_NAME_USE use{};
    const bool found = LookupAccountSidW(nullptr, sid, name, &nameSize, domain, &domainSize, &use);
    LocalFree(sid);
    return found ? std::wstring(name) : sidText;
}

}  // namespace

std::optional<OtherRegistration> FindWsaOfOtherUser() {
    try {
        PackageManager manager;
        const std::wstring self = CurrentUserSid();
        std::optional<OtherRegistration> other;
        for (const auto& package : manager.FindPackages(Config::kPackageFamily)) {  // every user's
            for (const auto& user : manager.FindUsers(package.Id().FullName())) {
                const std::wstring sid(user.UserSecurityId());
                if (_wcsicmp(sid.c_str(), self.c_str()) == 0) return std::nullopt;  // the current user's too
                if (!other) {
                    std::wstring location;
                    try {
                        location = std::wstring(package.InstalledLocation().Path());
                    } catch (const winrt::hresult_error&) {
                    }
                    other = OtherRegistration{sid, AccountName(sid), location};
                }
            }
        }
        return other;
    } catch (const winrt::hresult_error&) {
        return std::nullopt;  // not an administrator: Windows lists only the current user's packages
    }
}

std::optional<TwoAccounts> FindTwoAccounts() {
    // The session's user as Windows names it (empty in session 0). Whose Explorer runs here is no
    // question to ask: another account's process shows its owner only to a debugger.
    const auto ask = [](WTS_INFO_CLASS what) {
        std::wstring answer;
        PWSTR text = nullptr;
        DWORD bytes = 0;
        if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, what, &text, &bytes)) {
            answer = text;
            WTSFreeMemory(text);
        }
        return answer;
    };
    const std::wstring user = ask(WTSUserName), domain = ask(WTSDomainName);
    if (user.empty()) return std::nullopt;
    alignas(SID) BYTE sid[SECURITY_MAX_SID_SIZE];
    wchar_t found[256]{};
    DWORD sidSize = sizeof sid, foundSize = 256;
    SID_NAME_USE use{};
    PWSTR text = nullptr;
    if (!LookupAccountNameW(nullptr, (domain.empty() ? user : domain + L"\\" + user).c_str(), sid, &sidSize, found, &foundSize, &use) ||
        !ConvertSidToStringSidW(sid, &text))
        return std::nullopt;
    const std::wstring desktop(text), mine = CurrentUserSid();
    LocalFree(text);
    if (mine.empty() || _wcsicmp(mine.c_str(), desktop.c_str()) == 0) return std::nullopt;
    return TwoAccounts{AccountName(mine), desktop, user};
}

Result<> InstallDependencies(const fs::path& folder, const LogFn& log) {
    PackageManager manager;
    for (const Dependency& dep : ReadDependencies(folder / Config::kPackageManifest)) {
        std::wstring installed;
        try {
            for (const auto& p : manager.FindPackagesForUser(L"")) {
                if (p.Id().Name() != dep.name || p.Id().Architecture() != kDependencyArch) continue;
                const std::wstring v = VersionText(p.Id().Version());
                if (VersionKey(v) > VersionKey(installed)) installed = v;
            }
        } catch (const winrt::hresult_error&) {
        }
        if (!installed.empty() && VersionKey(installed) >= VersionKey(dep.minVersion)) {
            log(Text::Format(IDS_LOG_DEP_OK, dep.name, installed));
            continue;
        }
        const fs::path appx = folder / std::format(L"{}_{}.appx", dep.name, Config::kArch);
        if (!fs::exists(appx)) return Fail(Text::Format(IDS_DEP_MISSING, dep.name, dep.minVersion));
        log(Text::Format(IDS_LOG_DEP_INSTALL, dep.name, dep.minVersion));
        auto r = Await(manager.AddPackageAsync(Uri(appx.wstring()), nullptr,
                                               DeploymentOptions::ForceApplicationShutdown | DeploymentOptions::ForceUpdateFromAnyVersion),
                       dep.name);
        if (!r) return r;
    }
    return {};
}

Result<> Register(const fs::path& folder, const LogFn& log) {
    PackageManager manager;
    const fs::path manifest = folder / Config::kPackageManifest;
    log(Text::Format(IDS_LOG_REGISTER, manifest.wstring()));
    auto registered = Await(manager.RegisterPackageAsync(Uri(manifest.wstring()), nullptr,
                                                         DeploymentOptions::DevelopmentMode | DeploymentOptions::ForceApplicationShutdown |
                                                             DeploymentOptions::ForceUpdateFromAnyVersion),
                            Text::Get(IDS_CTX_REGISTER));
    if (registered) RestoreAppRecords();  // kept by an earlier removal with the data kept
    return registered;
}

namespace {

// When its package is removed, Windows deletes the Start menu shortcuts, "Installed apps" entries,
// associations and icons of the Android apps, but keeps the marker that says WSA has created them
// ("pl-PL;" - the languages they were created for). KeepAppRecords keeps them for the next
// registration (#226), and the marker stays true. Without the marker WsaClient makes them again at
// its next start, but only for the apps the user installed: it drops every other app's shortcut,
// Google Play's and WSA-Next's own for Android's Settings and Files among them. So the marker goes
// only when WsaClient had no records to keep, made never or lost before.
void ForgetPopulatedApps() {
    const fs::path data = PackageDataFolder();
    std::error_code ec;
    if (!data.empty()) fs::remove(data / L"LocalState" / L"language_list_for_populated_apps", ec);
}

constexpr wchar_t kRemakingSetting[] = L"RemakingAppRecords";

}  // namespace

void RemakeAppRecords() {
    (void)KeepAppRecords();
    DropKeptConsent();
    Settings::WriteDword(kRemakingSetting, 1);
    ForgetPopulatedApps();
}

bool RemakingAppRecords() { return Settings::ReadDword(kRemakingSetting, 0) != 0; }

void AppRecordsRemade() {
    DropAppRecords();
    Settings::WriteDword(kRemakingSetting, 0);
}

Result<> Unregister(const PackageInfo& package, bool keepData) {
    PackageManager manager;
    const bool kept = keepData && KeepAppRecords();
    auto removed = Await(manager.RemovePackageAsync(package.fullName, keepData ? RemovalOptions::PreserveApplicationData : RemovalOptions::None),
                         Text::Get(IDS_CTX_UNREGISTER));
    if (removed && keepData && !kept) ForgetPopulatedApps();
    if (removed && !keepData) DropAppRecords();  // the data went: nothing to bring back
    return removed;
}

namespace {

constexpr std::string_view kLinksStart = "<uap3:Extension Category=\"windows.appUriHandler\"";
constexpr std::string_view kLinksEnd = "</uap3:Extension>";
// "<!-- WSA-Next: web links off, version 2407.40000.4.0 <uap3:Extension ...></uap3:Extension>-->":
// the package's own version comes back with the extension.
constexpr std::string_view kLinksOff = "<!-- WSA-Next: web links off, version ";
constexpr std::string_view kCommentEnd = "-->";

std::optional<std::string> ReadPackageManifest(const fs::path& folder) {
    std::ifstream in(folder / Config::kPackageManifest, std::ios::binary);
    if (!in) return std::nullopt;
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

Result<> WritePackageManifest(const fs::path& folder, const std::string& text) {
    const fs::path path = folder / Config::kPackageManifest;
    const fs::path temp = fs::path(path).concat(L".tmp");
    DWORD error = ERROR_SUCCESS;
    {
        const FileHandle file(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        DWORD written = 0;
        if (!file || !WriteFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) || !FlushFileBuffers(file.get()))
            error = GetLastError();
    }
    if (error == ERROR_SUCCESS && !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) error = GetLastError();
    if (error == ERROR_SUCCESS) return {};
    DeleteFileW(temp.c_str());
    return Fail(ErrorText(path.wstring(), error));
}

bool WebLinksIn(const std::string& manifest) {
    return manifest.contains(kLinksStart) && !manifest.contains(kLinksOff);
}

// The manifest with the web links on or off; nothing when it does not look as expected. Windows
// refuses a changed manifest under the version it has registered (0x80073CFB), so the manifest
// without the links gets a revision of its own: not the next one, which those who changed it by hand
// have given theirs (D#267).
constexpr unsigned kLinksOffRevision = 100;

std::optional<std::string> WithWebLinks(std::string text, bool enabled) {
    constexpr auto npos = std::string::npos;
    constexpr std::string_view kVersion = " Version=\"";
    if (WebLinksIn(text) == enabled) return text;
    const std::size_t identity = text.find("<Identity");
    std::size_t version = identity == npos ? npos : text.find(kVersion, identity);
    if (version == npos || version > text.find('>', identity)) return std::nullopt;
    version += kVersion.size();
    const std::string number = text.substr(version, text.find('"', version) - version);
    // The extension stands far below the package's identity: it is changed first, the version's
    // place stays the same.
    if (enabled) {
        const std::size_t start = text.find(kLinksOff);
        if (start == npos || start < version) return std::nullopt;
        const std::size_t own = start + kLinksOff.size();
        const std::size_t extension = text.find(' ', own);
        const std::size_t end = text.find(kCommentEnd, own);
        if (extension == npos || end == npos || extension > end) return std::nullopt;
        const std::string before = text.substr(own, extension - own);
        text.replace(start, end + kCommentEnd.size() - start, text.substr(extension + 1, end - extension - 1));
        return text.replace(version, number.size(), before);
    }
    const std::size_t start = text.find(kLinksStart);
    const std::size_t end = start == npos ? npos : text.find(kLinksEnd, start);
    const std::size_t dot = number.rfind('.');
    if (end == npos || start < version || dot == npos) return std::nullopt;
    const std::string extension = text.substr(start, end + kLinksEnd.size() - start);
    unsigned revision = 0;
    const char* const last = number.data() + number.size();
    if (std::from_chars(number.data() + dot + 1, last, revision).ptr != last) return std::nullopt;
    if (extension.contains("--") || revision > 0xFFFF - kLinksOffRevision) return std::nullopt;  // "--" would end the comment
    text.replace(start, extension.size(), std::format("{}{} {}{}", kLinksOff, number, extension, kCommentEnd));
    return text.replace(version, number.size(), std::format("{}.{}", number.substr(0, dot), revision + kLinksOffRevision));
}

// What starts a program with a package's identity: Windows' own class behind PowerShell's
// Invoke-CommandInDesktopPackage, in no header of the SDK. Its interface got a new id and more
// methods at the end since Windows 10; these two are the same in both.
struct __declspec(novtable) IDesktopAppXActivator : ::IUnknown {
    virtual HRESULT __stdcall Activate(PCWSTR app, PCWSTR executable, PCWSTR arguments, HANDLE* process) = 0;
    virtual HRESULT __stdcall ActivateWithOptions(PCWSTR app, PCWSTR executable, PCWSTR arguments, UINT32 options, UINT32 parent, HANDLE* process) = 0;
};
constexpr GUID kDesktopAppXActivator{0x168EB462, 0x775F, 0x42AE, {0x91, 0x11, 0xD7, 0x14, 0xB2, 0x30, 0x6C, 0x2E}};
constexpr GUID kActivatorInterfaces[] = {
    {0xF158268A, 0xD5A5, 0x45CE, {0x99, 0xCF, 0x00, 0xD6, 0xC3, 0xF3, 0xFC, 0x0A}},
    {0x72E3A5B0, 0x8FEA, 0x485C, {0x9F, 0x8B, 0x82, 0x2B, 0x16, 0xDB, 0xA1, 0x7F}},  // Windows 10
};
constexpr UINT32 kNonPackagedExe = 0x2, kNoErrorUi = 0x8;

// Windows keeps the sites WsaClient has given it even without the extension, and then asks about
// each of them which app is to open it, with the browser as the only choice. They go while the
// extension is still there.
Result<> TakeBackWebLinkSites() {
    winrt::com_ptr<IDesktopAppXActivator> activator;
    HANDLE started = nullptr;
    HRESULT hr = E_NOINTERFACE;
    for (const GUID& id : kActivatorInterfaces)
        if (hr == E_NOINTERFACE) hr = CoCreateInstance(kDesktopAppXActivator, nullptr, CLSCTX_INPROC_SERVER, id, activator.put_void());
    if (SUCCEEDED(hr))
        hr = activator->ActivateWithOptions(std::format(L"{}!App", Config::kPackageFamily).c_str(), ModulePath().c_str(), L"web-links-sites",
                                            kNonPackagedExe | kNoErrorUi, 0, &started);
    if (SUCCEEDED(hr)) {
        const KernelHandle process(started);
        DWORD code = ERROR_SUCCESS;
        if (WaitForSingleObject(process.get(), 30000) != WAIT_OBJECT_0) hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        else hr = GetExitCodeProcess(process.get(), &code) ? static_cast<HRESULT>(code) : HRESULT_FROM_WIN32(GetLastError());
    }
    return SUCCEEDED(hr) ? Result<>{} : Fail(ErrorText(Text::Get(IDS_MI_WEB_LINKS), static_cast<unsigned long>(hr)));
}

// WsaClient keeps the sites of each app in a container of its LocalSettings. When the package has a
// new version, or an app goes away, it takes the sites of that list back from Windows without asking
// whether the package still handles any (WsaClient+0xd9885): with the extension gone it crashes
// there. Without the list it has nothing to take back, and it starts no new one without the extension.
Result<> DropWebLinkSites() {
    constexpr wchar_t kSites[] = L"AppUri";
    try {
        const auto settings = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily).LocalSettings();
        if (settings.Containers().HasKey(kSites)) settings.DeleteContainer(kSites);
        return {};
    } catch (const winrt::hresult_error& e) {
        return Fail(ErrorText(kSites, static_cast<unsigned long>(e.code())));
    }
}

// Windows keeps its answer on each site for the user, and a yes outlives the extension: the link
// then goes to the package, which no longer takes it, and opens nowhere. Windows asks anew once the
// extension is back.
void ForgetWebLinkAnswers() {
    const std::wstring key = std::format(L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData\\{}\\AppUriHandlers",
                                         Config::kPackageFamily);
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
}

Result<> SetWebLinksNow(bool enabled) {
    const auto package = FindWsa();
    // The Store's package is not ours to change.
    if (!package || !package->developmentMode || package->location.empty())
        return Fail(ErrorText(Text::Get(IDS_MI_WEB_LINKS), ERROR_INSTALL_PACKAGE_NOT_FOUND));
    const auto before = ReadPackageManifest(package->location);
    if (before && WebLinksIn(*before) == enabled) return {};
    // Windows does not register a package whose files are in use.
    if (Guest::FindWsaVm() && Stop() == Guest::VmStop::Failed) return Fail(Text::Get(IDS_STATUS_WSA_STOP_FAILED));
    if (!enabled) {
        if (auto r = TakeBackWebLinkSites(); !r) return r;
        if (auto r = DropWebLinkSites(); !r) return r;
    }
    if (auto r = WriteWebLinks(package->location, enabled); !r) return r;
    if (auto r = Register(package->location, [](std::wstring) {}); !r) {
        if (before) (void)WritePackageManifest(package->location, *before);  // the registration is still the one before
        return r;
    }
    if (!enabled) ForgetWebLinkAnswers();
    return RestoreCapabilities({});
}

}  // namespace

bool WebLinks(const fs::path& folder) {
    const auto manifest = ReadPackageManifest(folder);
    return !manifest || WebLinksIn(*manifest);
}

Result<> WriteWebLinks(const fs::path& folder, bool enabled) {
    const auto manifest = ReadPackageManifest(folder);
    const auto changed = manifest ? WithWebLinks(*manifest, enabled) : std::nullopt;
    if (!changed) return Fail(ErrorText((folder / Config::kPackageManifest).wstring(), manifest ? ERROR_INVALID_DATA : ERROR_FILE_NOT_FOUND));
    return *changed == *manifest ? Result<>{} : WritePackageManifest(folder, *changed);
}

int RunWebLinkSites() {
    using winrt::Windows::System::AppUriHandlerHost;
    try {
        winrt::init_apartment();
        // WsaClient's names: its handler in the manifest, and the one site it leaves there itself.
        // Windows takes an empty list for no change.
        const auto handler = winrt::Windows::System::AppUriHandlerRegistrationManager::GetDefault().TryGetRegistration(L"WsaAppUriHandler");
        if (handler && handler.GetAppAddedHostsAsync().get().Size() > 0)
            handler.SetAppAddedHostsAsync(std::vector{AppUriHandlerHost(L"WindowsSubsystemForAndroid.microsoft.com")}).get();
        return S_OK;
    } catch (const winrt::hresult_error& e) {
        return e.code();
    }
}

Result<> SetWebLinks(bool enabled) {
    // As in RestoreCapabilities below: the package manager is waited for in an apartment of its own.
    Result<> result;
    std::thread([&] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            result = SetWebLinksNow(enabled);
        } catch (const winrt::hresult_error& e) {
            result = Fail(ErrorText(Text::Get(IDS_MI_WEB_LINKS), static_cast<unsigned long>(e.code())));
        }
        if (SUCCEEDED(com)) CoUninitialize();
    }).join();
    return result;
}

bool CapabilitiesLost(const PackageInfo& package) {
    RegKey records, own;
    // No such place in this Windows, or no right to read it: nothing can be said about the package.
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\SecurityManager\\CapAuthz\\ApplicationsEx", 0,
                      KEY_READ | KEY_WOW64_64KEY, records.put()) != ERROR_SUCCESS)
        return false;
    return RegOpenKeyExW(records.get(), package.fullName.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, own.put()) == ERROR_FILE_NOT_FOUND;
}

namespace {

// Where Windows keeps what it knows about each registered package, one folder for each.
fs::path PackageRepository() {
    PWSTR data = nullptr;
    fs::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &data)))
        folder = fs::path(data) / L"Microsoft" / L"Windows" / L"AppRepository" / L"Packages";
    CoTaskMemFree(data);
    return folder;
}

constexpr wchar_t kNoProxyCopySetting[] = L"NoProxyCopy";  // a new registration did not bring the copy

}  // namespace

bool ProxyCopyLost(const PackageInfo& package) {
    std::error_code ec;
    const fs::path repository = PackageRepository();
    const fs::path own = repository / package.fullName;
    // No right to look into the folder: nothing can be said about the copy.
    if (repository.empty() || fs::directory_iterator(own, ec) == fs::directory_iterator() || ec) return false;
    // Anywhere below: Windows may keep one for each architecture.
    const fs::path copies = own / L"PackagedCom";
    const bool any = fs::exists(copies, ec);
    if (ec) return false;
    if (any) {
        fs::recursive_directory_iterator file(copies, ec);
        for (; !ec && file != fs::recursive_directory_iterator(); file.increment(ec)) {
            if (_wcsicmp(file->path().filename().c_str(), L"WsaProxy.dll") != 0) continue;
            TryProxyCopyAgain();  // it is there now
            return false;
        }
        if (ec) return false;
    }
    if (Settings::ReadDword(kNoProxyCopySetting, 0) != 0) return false;
    const auto manifest = ReadPackageManifest(package.location);
    if (!manifest || manifest->find("<com:ProxyStub") == std::string::npos) return false;  // none to expect
    // Another package with such a copy: this Windows makes them.
    const auto has = [](const fs::path& folder) {
        std::error_code none;
        return fs::is_directory(folder / L"PackagedCom", none);
    };
    fs::directory_iterator other(repository, ec);
    for (; !ec && other != fs::directory_iterator(); other.increment(ec))
        if (has(other->path())) return true;
    if (!ec) return false;
    // A standard user may not list them all, only look into those of their own packages.
    try {
        PackageManager manager;
        for (const auto& mine : manager.FindPackagesForUser(L""))
            if (has(repository / std::wstring_view(mine.Id().FullName()))) return true;
    } catch (const winrt::hresult_error&) {
    }
    return false;
}

bool ProxyCopyRepairable(const PackageInfo& package) {
    return package.developmentMode && !package.location.empty() && ProxyCopyLost(package) && !Guest::FindWsaVm();
}

void TryProxyCopyAgain() {
    if (Settings::ReadDword(kNoProxyCopySetting, 0) != 0) Settings::WriteDword(kNoProxyCopySetting, 0);
}

namespace {

Result<> RestoreCapabilitiesNow(const LogFn& log) {
    const auto package = FindWsa();
    if (!package) return {};
    const bool refused = CapabilitiesLost(*package);
    // Android running, or a package that is not ours: WSA starts all the same, the copy can wait.
    if (!refused && !ProxyCopyRepairable(*package)) return {};
    auto failed = [&](const std::wstring& why = {}) {
        if (!refused) {
            Settings::WriteDword(kNoProxyCopySetting, 1);  // the next start goes ahead without it
            return Fail(why.empty() ? Text::Get(IDS_LOG_START_PROXY) : why);
        }
        return Fail(why.empty() ? Text::Get(IDS_CAPS_FAILED) : std::format(L"{} ({})", Text::Get(IDS_CAPS_FAILED), why));
    };
    // The Store's package is not ours to register, and a running VM holds the package's files.
    if (!package->developmentMode || package->location.empty() || Guest::FindWsaVm()) return failed();
    log(Text::Get(refused ? IDS_LOG_CAPS_LOST : IDS_LOG_PROXY_LOST));
    auto back = [&] {
        const auto now = FindWsa();
        return now && !CapabilitiesLost(*now);
    };
    auto whole = [&] {
        const auto now = FindWsa();
        return now && !CapabilitiesLost(*now) && !ProxyCopyLost(*now);
    };
    // In place first: a standard user may do that too, and Windows keeps the user's answers about the
    // microphone, the camera and the location. The record comes back that way, the copy not always
    // (#246). Then WSA is removed and registered anew, which a package with a service needs an
    // administrator for.
    const bool restored = Register(package->location, log) && whole();
    if (!restored && !IsElevated()) {
        if (!refused || !back()) return failed();
    } else if (!restored) {
        if (auto r = Unregister(*package, true); !r) return failed(r.error());
        if (auto r = Register(package->location, log); !r) return failed(r.error());
        if (!back()) return failed();
        if (!whole()) Settings::WriteDword(kNoProxyCopySetting, 1);  // not tried at every start
    }
    log(Text::Get(IDS_LOG_CAPS_BACK));
    return {};
}

}  // namespace

Result<> RestoreCapabilities(const LogFn& log) {
    // The package manager's operations are waited for, which a single-threaded apartment must not do.
    Result<> result;
    std::thread([&] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            result = RestoreCapabilitiesNow(log ? log : LogFn([](std::wstring) {}));
        } catch (const winrt::hresult_error& e) {
            result = Fail(std::format(L"{} ({}, 0x{:08X})", Text::Get(IDS_CAPS_FAILED), std::wstring(e.message()), static_cast<unsigned>(e.code())));
        }
        if (SUCCEEDED(com)) CoUninitialize();
    }).join();
    return result;
}

std::vector<std::wstring> OtherDevelopmentPackages() {
    std::vector<std::wstring> names;
    try {
        PackageManager manager;
        for (const auto& package : manager.FindPackagesForUser(L""))
            if (package.IsDevelopmentMode() && package.Id().FamilyName() != Config::kPackageFamily) names.emplace_back(package.Id().Name());
    } catch (const winrt::hresult_error&) {
    }
    return names;
}

namespace {

// WSA's own way of shutting Android down: "WsaClient /shutdown", through the package's app
// execution alias. Started as a plain file, WsaClient runs outside the package and does not find
// the DLLs of the package root (gfxstream_backend.dll) - Windows then shows "system error" instead
// of shutting anything down. No alias: WSA is not registered. Returns the WsaClient process.
fs::path WsaClientAlias() {
    PWSTR local = nullptr;
    fs::path client;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
        client = fs::path(local) / L"Microsoft" / L"WindowsApps" / Config::kPackageFamily / L"WsaClient.exe";
    CoTaskMemFree(local);
    std::error_code ec;
    if (client.empty() || !fs::exists(fs::symlink_status(client, ec))) return {};
    return client;
}

KernelHandle StartShutdown(const fs::path& folder) {
    const fs::path client = WsaClientAlias();
    if (client.empty()) return {};
    std::error_code ec;
    std::wstring command = std::format(L"\"{}\" /shutdown", client.wstring());
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    const wchar_t* directory = !folder.empty() && fs::is_directory(folder, ec) ? folder.c_str() : nullptr;
    if (!CreateProcessW(client.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, directory, &si, &pi)) return {};
    CloseHandle(pi.hThread);
    return KernelHandle(pi.hProcess);
}

// This user's WsaClient processes: the one that shows Android's windows and owns the VM, and one
// that still waits for a shutdown.
std::vector<KernelHandle> WsaClients() {
    std::vector<KernelHandle> clients;
    const FileHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));  // INVALID_HANDLE_VALUE on failure
    if (!snapshot) return clients;
    PROCESSENTRY32W entry{sizeof entry};
    for (BOOL more = Process32FirstW(snapshot.get(), &entry); more; more = Process32NextW(snapshot.get(), &entry)) {
        if (_wcsicmp(entry.szExeFile, L"WsaClient.exe") != 0) continue;
        KernelHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, entry.th32ProcessID));
        KernelHandle token;
        if (!process || !OpenProcessToken(process.get(), TOKEN_QUERY, token.put()) || !SameUser(token.get())) continue;
        clients.push_back(std::move(process));
    }
    return clients;
}

void EndWsaClients() {
    std::vector<KernelHandle> clients = WsaClients();
    std::erase_if(clients, [](const KernelHandle& process) { return !TerminateProcess(process.get(), ERROR_PROCESS_ABORTED); });
    for (const KernelHandle& process : clients) WaitForSingleObject(process.get(), 5000);
}

// Without a VM a WsaClient only closes, in about ten seconds. True when one is still there after
// `graceMs`: it hangs, Windows hands it every later start of WSA, and nothing opens any more.
bool WsaClientStays(DWORD graceMs) {
    const std::vector<KernelHandle> clients = WsaClients();
    const ULONGLONG until = GetTickCount64() + graceMs;
    for (const KernelHandle& process : clients) {
        const ULONGLONG now = GetTickCount64();
        if (WaitForSingleObject(process.get(), now < until ? static_cast<DWORD>(until - now) : 0) == WAIT_TIMEOUT) return true;
    }
    return false;
}

}  // namespace

void CancelPendingDeletions(const fs::path& folder) {
    constexpr wchar_t kKey[] = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager";
    constexpr wchar_t kValue[] = L"PendingFileRenameOperations";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(key, kValue, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || type != REG_MULTI_SZ || size < sizeof(wchar_t)) {
        RegCloseKey(key);
        return;
    }
    std::wstring data(size / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(key, kValue, nullptr, &type, reinterpret_cast<BYTE*>(data.data()), &size) != ERROR_SUCCESS) {
        RegCloseKey(key);
        return;
    }
    data.resize(size / sizeof(wchar_t));
    std::error_code ec;
    std::wstring prefix = fs::absolute(folder, ec).lexically_normal().wstring();
    while (!prefix.empty() && (prefix.back() == L'\\' || prefix.back() == L'/')) prefix.pop_back();
    prefix += L'\\';
    auto inside = [&](std::wstring_view path) {
        return path.size() > prefix.size() &&
               CompareStringOrdinal(path.data(), static_cast<int>(prefix.size()), prefix.data(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
    };
    // Pairs of strings: the file, then where it goes (empty: deleted). The list ends with an empty name.
    std::wstring kept;
    bool changed = false;
    std::size_t pos = 0;
    while (pos < data.size()) {
        const std::size_t sourceEnd = data.find(L'\0', pos);
        if (sourceEnd == std::wstring::npos || sourceEnd == pos) break;
        const std::wstring source = data.substr(pos, sourceEnd - pos);
        const std::size_t targetEnd = data.find(L'\0', sourceEnd + 1);
        if (targetEnd == std::wstring::npos) break;
        const std::wstring target = data.substr(sourceEnd + 1, targetEnd - sourceEnd - 1);
        pos = targetEnd + 1;
        const std::wstring path = source.starts_with(L"\\??\\") ? source.substr(4) : source;
        if (target.empty() && inside(path) && fs::exists(path, ec)) {
            changed = true;  // a file of ours that is there now: it stays
            continue;
        }
        kept += source;
        kept += L'\0';
        kept += target;
        kept += L'\0';
    }
    if (changed) {
        if (kept.empty()) {
            RegDeleteValueW(key, kValue);
        } else {
            kept += L'\0';
            RegSetValueExW(key, kValue, 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(kept.data()), static_cast<DWORD>(kept.size() * sizeof(wchar_t)));
        }
    }
    RegCloseKey(key);
}

void ReleaseFolder(const fs::path& folder) {
    std::error_code ec;
    // Windows compares file names ordinally without case (its own upper-case table), whatever
    // the locale: so do these.
    auto same = [](std::wstring_view a, std::wstring_view b) {
        return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
    };
    const fs::path root = fs::absolute(folder, ec).lexically_normal();
    std::wstring prefix = root.wstring();
    while (!prefix.empty() && (prefix.back() == L'\\' || prefix.back() == L'/')) prefix.pop_back();  // "C:\...\WSA-Next\"
    prefix += L'\\';
    const std::wstring self = prefix + Config::kExeName;
    auto inside = [&](std::wstring_view path) { return path.size() > prefix.size() && same(path.substr(0, prefix.size()), prefix); };

    // The package's programs, libraries and disks: what a process can hold so that it cannot be
    // replaced. Not only WSA's own processes hold them: the Hyper-V worker process of the VM
    // (System32) loads the package's lxutil.dll and wsldevicehost.dll.
    std::vector<std::wstring> files;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::wstring path = it->path().wstring();
        const std::wstring extension = it->path().extension().wstring();
        if ((same(extension, L".dll") || same(extension, L".exe") || same(extension, L".vhdx")) && !same(path, self)) files.push_back(path);
    }
    std::vector<DWORD> ids;
    DWORD session = 0;
    wchar_t key[CCH_RM_SESSION_KEY + 1]{};
    if (!files.empty() && RmStartSession(&session, 0, key) == ERROR_SUCCESS) {
        std::vector<LPCWSTR> names;
        for (const auto& f : files) names.push_back(f.c_str());
        UINT needed = 0, count = 0;
        DWORD reasons = 0;
        if (RmRegisterResources(session, static_cast<UINT>(names.size()), names.data(), 0, nullptr, 0, nullptr) == ERROR_SUCCESS &&
            RmGetList(session, &needed, &count, nullptr, &reasons) == ERROR_MORE_DATA && needed) {
            std::vector<RM_PROCESS_INFO> info(needed);
            count = needed;
            if (RmGetList(session, &needed, &count, info.data(), &reasons) == ERROR_SUCCESS)
                for (UINT i = 0; i < count; ++i) ids.push_back(info[i].Process.dwProcessId);
        }
        RmEndSession(session);
    }

    // Each holder is awaited; only WSA's own programs (in the folder) are ended when they stay.
    struct Holder {
        KernelHandle process;
        bool ours;
    };
    std::vector<Holder> holders;
    for (const DWORD id : ids) {
        if (id == GetCurrentProcessId() || holders.size() >= MAXIMUM_WAIT_OBJECTS) continue;
        KernelHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE, FALSE, id));
        if (!process) process.reset(OpenProcess(SYNCHRONIZE, FALSE, id));  // a system process: awaited only
        if (!process) continue;
        wchar_t image[32768];
        DWORD size = static_cast<DWORD>(std::size(image));
        const bool known = QueryFullProcessImageNameW(process.get(), 0, image, &size) != FALSE;
        const std::wstring path = known ? std::wstring(image, size) : std::wstring();
        if (known && same(fs::path(path).filename().wstring(), Config::kExeName)) continue;  // this program, the host
        holders.push_back({std::move(process), known && inside(path)});
    }
    if (holders.empty()) return;
    std::vector<HANDLE> handles;
    for (const auto& h : holders) handles.push_back(h.process.get());
    const DWORD count = static_cast<DWORD>(handles.size());
    if (WaitForMultipleObjects(count, handles.data(), TRUE, 20000) != WAIT_TIMEOUT) return;
    for (const auto& h : holders)
        if (h.ours && WaitForSingleObject(h.process.get(), 0) == WAIT_TIMEOUT) TerminateProcess(h.process.get(), ERROR_PROCESS_ABORTED);
    WaitForMultipleObjects(count, handles.data(), TRUE, 10000);
}

Guest::VmStop Stop() {
    const auto package = FindWsa();
    if (!package) return Guest::VmStop::NotRunning;
    KernelHandle client;
    auto stopVm = [&] {
        return Guest::StopVm(
            [&] {
                Adb::ForgetInAdbServer();  // its reconnection would start Android again at once
                client = StartShutdown(package->location);
            },
            30000, EndWsaClients);
    };
    const Guest::VmStop result = stopVm();
    if (result != Guest::VmStop::NotRunning || !WsaClientStays(30000)) return result;
    if (Guest::FindWsaVm()) return stopVm();  // it was starting, not closing
    EndWsaClients();
    return Guest::VmStop::Terminated;
}

void DefaultWsaSettings() {
    // WSA Settings' own names, in the package's LocalSettings (Settings\settings.dat).
    constexpr const wchar_t* kOffByDefault[] = {L"DeveloperModeEnabled", L"OptionalDiagnosticDataEnabled"};
    try {
        const auto data = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily);
        auto values = data.LocalSettings().Values();
        for (const wchar_t* name : kOffByDefault)
            if (!values.HasKey(name)) values.Insert(name, winrt::box_value(false));
    } catch (const winrt::hresult_error&) {
        // no data store yet: WSA keeps its own defaults
    }
}

namespace {
constexpr wchar_t kUserFolderSharing[] = L"UserFolderSharingEnabled";  // WSA Settings' own names
constexpr wchar_t kCustomSharedFolder[] = L"CustomSharedUserFolderPath";
}

fs::path SharedUserFolder() {
    try {
        const auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                                .LocalSettings()
                                .Values();
        if (values.HasKey(kCustomSharedFolder)) {
            const winrt::hstring custom = winrt::unbox_value_or<winrt::hstring>(values.Lookup(kCustomSharedFolder), {});
            if (!custom.empty()) return fs::path(std::wstring(custom));
        }
    } catch (const winrt::hresult_error&) {
        // no data store yet: the default below
    }
    PWSTR profile = nullptr;
    fs::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile))) folder = profile;
    CoTaskMemFree(profile);
    return folder;
}

bool UserFolderSharing() {
    try {
        const auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                                .LocalSettings()
                                .Values();
        return values.HasKey(kUserFolderSharing) && winrt::unbox_value_or<bool>(values.Lookup(kUserFolderSharing), false);
    } catch (const winrt::hresult_error&) {
        return false;  // WSA not installed for this user: its default
    }
}

Result<> SetUserFolderSharing(bool enabled) {
    try {
        auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                          .LocalSettings()
                          .Values();
        values.Insert(kUserFolderSharing, winrt::box_value(enabled));
        return {};
    } catch (const winrt::hresult_error& e) {
        return Fail(ErrorText(Text::Get(IDS_CTX_FOLDER_SHARING), static_cast<unsigned long>(e.code())));
    }
}

bool DeveloperMode() {
    try {
        const auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                                .LocalSettings()
                                .Values();
        return values.HasKey(L"DeveloperModeEnabled") && winrt::unbox_value_or<bool>(values.Lookup(L"DeveloperModeEnabled"), false);
    } catch (const winrt::hresult_error&) {
        return false;
    }
}

Result<> SetDeveloperMode(bool enabled) {
    try {
        auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                          .LocalSettings()
                          .Values();
        values.Insert(L"DeveloperModeEnabled", winrt::box_value(enabled));
        return {};
    } catch (const winrt::hresult_error& e) {
        return Fail(ErrorText(Text::Get(IDS_MI_DEV_MODE), static_cast<unsigned long>(e.code())));
    }
}

Result<> OpenWsaDeveloperSettings() { return OpenUri(L"wsa-settings:developers"); }

std::uint64_t VmMemory() {
    try {
        const auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                                .LocalSettings()
                                .Values();
        return values.HasKey(L"VMMemoryAllocation") ? winrt::unbox_value_or<std::uint64_t>(values.Lookup(L"VMMemoryAllocation"), 0) : 0;
    } catch (const winrt::hresult_error&) {
        return 0;
    }
}

Result<> SetVmMemory(std::uint64_t bytes) {
    try {
        auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                          .LocalSettings()
                          .Values();
        if (bytes == 0) values.Remove(L"VMMemoryAllocation");  // WSA's default
        else values.Insert(L"VMMemoryAllocation", winrt::box_value(bytes));
        return {};
    } catch (const winrt::hresult_error& e) {
        return Fail(ErrorText(Text::Get(IDS_MI_MEMORY), static_cast<unsigned long>(e.code())));
    }
}

namespace {
// WsaClient's own record of "Subsystem resources", the one it goes by (D#117): the package's
// LocalSettings value "VMLifeCycleMode", Int32: 0 Continuous, 1 As needed, 2 Partially running.
// Missing, WsaClient takes its default (DefaultLifeCycleMode).
// Its idle check stops the VM 600 s after the last app window unless the mode is Continuous, and
// when it starts it sets the two startup tasks below to match the mode.
constexpr wchar_t kLifeCycleMode[] = L"VMLifeCycleMode";

// The startup tasks behind it (AppxManifest.xml): the continuous one starts WSA at sign-in. The key
// in which Windows keeps their states, StartupTaskState: 0 disabled, 1 disabled by the user, 2
// enabled, 3 and 4 the same by policy. WSA Settings writes 2 for the one chosen (with
// UserEnabledStartupOnce 1) and 0 for the other.
constexpr wchar_t kContinuousTask[] = L"ContinuousVirtualMachine";
constexpr wchar_t kPartiallyRunningTask[] = L"PartiallyRunningVirtualMachine";
constexpr wchar_t kKeepRunningBefore[] = L"KeepRunningBefore";  // WSA-Next's: "as-needed", "partially-running", "wsa-default"

winrt::Windows::Foundation::Collections::IPropertySet WsaLocalSettings() {
    return winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily).LocalSettings().Values();
}

// Nothing when WsaClient goes by its default (or the value is one it would not know either).
std::optional<SubsystemResources> LifeCycleMode() {
    try {
        const auto values = WsaLocalSettings();
        if (!values.HasKey(kLifeCycleMode)) return std::nullopt;
        switch (winrt::unbox_value_or<std::int32_t>(values.Lookup(kLifeCycleMode), -1)) {
        case 0: return SubsystemResources::Continuous;
        case 1: return SubsystemResources::AsNeeded;
        case 2: return SubsystemResources::PartiallyRunning;
        default: return std::nullopt;
        }
    } catch (const winrt::hresult_error&) {
        return std::nullopt;
    }
}

// What WsaClient takes without a value of its own: the PC's (HKLM\Software\Microsoft\WSA
// VMLifeCycleMode), else by the installed memory, rounded up to whole gigabytes.
SubsystemResources DefaultLifeCycleMode() {
    DWORD mode = 0;
    DWORD size = sizeof mode;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\WSA", kLifeCycleMode, RRF_RT_DWORD, nullptr, &mode, &size) == ERROR_SUCCESS)
        return mode == 0 ? SubsystemResources::Continuous : mode == 2 ? SubsystemResources::PartiallyRunning : SubsystemResources::AsNeeded;
    MEMORYSTATUSEX memory{sizeof memory};
    constexpr DWORDLONG kGb = 1ULL << 30;
    const bool large = GlobalMemoryStatusEx(&memory) && (memory.ullTotalPhys + kGb - 1) / kGb >= 16;
    return large ? SubsystemResources::PartiallyRunning : SubsystemResources::AsNeeded;
}

std::int32_t LifeCycleValue(SubsystemResources resources) {
    switch (resources) {
    case SubsystemResources::Continuous: return 0;
    case SubsystemResources::PartiallyRunning: return 2;
    case SubsystemResources::AsNeeded: break;
    }
    return 1;
}

std::wstring StartupTaskKey(const wchar_t* task) {
    return std::wstring(L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\SystemAppData\\") +
           Config::kPackageFamily + L'\\' + task;
}

LSTATUS SetStartupTask(const wchar_t* task, bool enabled) {
    const std::wstring key = StartupTaskKey(task);
    const DWORD state = enabled ? 2 : 0;
    LSTATUS status = RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"State", REG_DWORD, &state, sizeof state);
    if (status == ERROR_SUCCESS && enabled) {
        const DWORD once = 1;
        status = RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"UserEnabledStartupOnce", REG_DWORD, &once, sizeof once);
    }
    return status;
}

Result<> SetStartupTasks(SubsystemResources resources) {
    // The task that goes off first: a failure in between leaves "As needed", never both on.
    const bool continuous = resources == SubsystemResources::Continuous;
    const bool partially = resources == SubsystemResources::PartiallyRunning;
    LSTATUS status = SetStartupTask(continuous ? kPartiallyRunningTask : kContinuousTask, false);
    if (status == ERROR_SUCCESS) status = SetStartupTask(continuous ? kContinuousTask : kPartiallyRunningTask, continuous || partially);
    if (status != ERROR_SUCCESS) return Fail(ErrorText(Text::Get(IDS_MI_KEEP_RUNNING), static_cast<unsigned long>(status)));
    return {};
}

// Back to WsaClient's default: the value removed, and the tasks as that default has them.
Result<> ResetWsaSubsystemResources() {
    try {
        if (auto values = WsaLocalSettings(); values.HasKey(kLifeCycleMode)) values.Remove(kLifeCycleMode);
    } catch (const winrt::hresult_error& e) {
        return Fail(ErrorText(Text::Get(IDS_MI_KEEP_RUNNING), static_cast<unsigned long>(e.code())));
    }
    return SetStartupTasks(DefaultLifeCycleMode());
}
}  // namespace

SubsystemResources WsaSubsystemResources() {
    const auto mode = LifeCycleMode();
    return mode ? *mode : DefaultLifeCycleMode();
}

bool WsaSubsystemResourcesChosen() { return LifeCycleMode().has_value(); }

Result<> SetWsaSubsystemResources(SubsystemResources resources) {
    // The value WsaClient goes by first, then the tasks it would set to match it at its next start.
    try {
        WsaLocalSettings().Insert(kLifeCycleMode, winrt::box_value(LifeCycleValue(resources)));
    } catch (const winrt::hresult_error& e) {
        return Fail(ErrorText(Text::Get(IDS_MI_KEEP_RUNNING), static_cast<unsigned long>(e.code())));
    }
    return SetStartupTasks(resources);
}

bool KeepAndroidRunning() { return LifeCycleMode() == SubsystemResources::Continuous; }

Result<> SetKeepAndroidRunning(bool enabled) {
    const std::optional<SubsystemResources> mode = LifeCycleMode();
    const bool continuous = mode == SubsystemResources::Continuous;
    if (enabled) {
        if (continuous) return {};
        Settings::Write(kKeepRunningBefore, !mode                                         ? L"wsa-default"
                                            : *mode == SubsystemResources::PartiallyRunning ? L"partially-running"
                                                                                            : L"as-needed");
        return SetWsaSubsystemResources(SubsystemResources::Continuous);
    }
    if (!continuous) return {};
    // What it replaced; chosen in WSA Settings rather than here (nothing remembered): WsaClient's default.
    const std::wstring before = Settings::Read(kKeepRunningBefore);
    if (before == L"partially-running") return SetWsaSubsystemResources(SubsystemResources::PartiallyRunning);
    if (before == L"as-needed") return SetWsaSubsystemResources(SubsystemResources::AsNeeded);
    return ResetWsaSubsystemResources();
}

namespace {
constexpr wchar_t kWsaClientKey[] = L"Software\\Microsoft\\WSA";  // WsaClient's own settings (HKCU)
constexpr wchar_t kVulkanDriver[] = L"VulkanDriver";  // the same name in HKCU and in WSA Settings' store
constexpr DWORD kVulkanDriverOff = 0;
constexpr DWORD kVulkanDriverD3D12 = 2;
constexpr wchar_t kGraphicsBackend[] = L"GraphicsBackend";  // read by WSA-Next's libGLESv2.dll

std::optional<DWORD> WsaClientVulkanDriver() {
    DWORD driver = 0;
    DWORD size = sizeof driver;
    if (RegGetValueW(HKEY_CURRENT_USER, kWsaClientKey, kVulkanDriver, RRF_RT_REG_DWORD, nullptr, &driver, &size) != ERROR_SUCCESS)
        return std::nullopt;
    return driver;
}
}  // namespace

bool Gles31() { return _wcsicmp(Settings::Read(kGraphicsBackend).c_str(), L"vulkan") == 0; }

Result<> SetGles31(bool enabled) {
    const std::wstring backend = enabled ? L"vulkan" : L"d3d11";
    const LSTATUS status = RegSetKeyValueW(HKEY_CURRENT_USER, Config::kRegKey, kGraphicsBackend, REG_SZ,
                                           backend.c_str(), static_cast<DWORD>((backend.size() + 1) * sizeof(wchar_t)));
    if (status != ERROR_SUCCESS) return Fail(ErrorText(Text::Get(IDS_MI_GLES31), static_cast<unsigned long>(status)));
    return {};
}

// WsaClient (RVA 0x155d0) reads HKCU first and, without a value there, WSA Settings' choice from the
// package's LocalSettings (an Int32). A PC that once had Vulkan chosen in Microsoft's WSA keeps it
// there for years: the XPS still had D3D12 from 2025, so "off" was not off.
unsigned long VulkanDriver() {
    if (const auto driver = WsaClientVulkanDriver()) return *driver;
    try {
        const auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                                .LocalSettings()
                                .Values();
        if (values.HasKey(kVulkanDriver))
            return static_cast<unsigned long>(winrt::unbox_value_or<int32_t>(values.Lookup(kVulkanDriver), 0));
    } catch (const winrt::hresult_error&) {
        // WSA not installed for this user: nothing chosen
    }
    return kVulkanDriverOff;
}

bool VulkanDriverForeign() {
    const unsigned long driver = VulkanDriver();
    return driver != kVulkanDriverOff && driver != kVulkanDriverD3D12;
}

bool VulkanForApps() { return VulkanDriver() == kVulkanDriverD3D12; }

Result<> SetVulkanForApps(bool enabled) {
    // Off is an explicit 0: a missing value lets WSA Settings' old choice through (see VulkanDriver).
    const DWORD driver = enabled ? kVulkanDriverD3D12 : kVulkanDriverOff;
    const LSTATUS status = RegSetKeyValueW(HKEY_CURRENT_USER, kWsaClientKey, kVulkanDriver, REG_DWORD, &driver, sizeof driver);
    if (status != ERROR_SUCCESS) return Fail(ErrorText(Text::Get(IDS_MI_VULKAN_APPS), static_cast<unsigned long>(status)));
    return {};
}

void ResetVulkanDriver() {
    const auto driver = WsaClientVulkanDriver();
    if (driver && (*driver == kVulkanDriverOff || *driver == kVulkanDriverD3D12))
        (void)RegDeleteKeyValueW(HKEY_CURRENT_USER, kWsaClientKey, kVulkanDriver);
}

bool SmartAppControlOn() {
    // 0 off, 1 on, 2 evaluation (Windows only watches then); written by Windows Security.
    DWORD state = 0, size = sizeof state;
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\CI\\Policy", L"VerifiedAndReputablePolicyState",
                        RRF_RT_REG_DWORD, nullptr, &state, &size) == ERROR_SUCCESS &&
           state == 1;
}

bool X64BuildOnArm64() {
#if defined(_M_X64)
    USHORT process = 0, native = 0;
    return IsWow64Process2(GetCurrentProcess(), &process, &native) && native == IMAGE_FILE_MACHINE_ARM64;
#else
    return false;
#endif
}

bool VirtualizationOffInFirmware() {
#if defined(_M_X64)
    // Under emulation on an ARM64 PC the CPUID below describes no real processor (#183).
    if (X64BuildOnArm64()) return false;
    // With Hyper-V running (Virtual Machine Platform on), Windows itself is Hyper-V's root
    // partition and the processor feature reads false, so the root partition's own right to
    // create partitions counts as virtualization on.
    int r[4]{};
    __cpuid(r, 1);
    if (static_cast<unsigned>(r[2]) & 0x80000000u) {  // Windows runs on a hypervisor
        __cpuid(r, 0x40000000);
        const bool hyperV = r[1] == 0x7263694D && r[2] == 0x666F736F && r[3] == 0x76482074;  // "Microsoft Hv"
        if (hyperV && static_cast<unsigned>(r[0]) >= 0x40000003u) {
            __cpuid(r, 0x40000003);
            if (r[1] & 1) return false;  // CreatePartitions: the root partition
        }
    }
    return !IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED);
#else
    return false;
#endif
}

namespace {

// Why WsaClient did not start: Windows' error, and a text where there is more to say than that.
struct Refusal {
    DWORD error = ERROR_SUCCESS;
    std::wstring text;
};

// Starts WsaClient through its execution alias, in the package folder when `folder` names it;
// nullopt: it started. A code integrity policy that refuses WsaClient.exe (Smart App Control:
// unsigned files without a reputation) is said as such (#30). When Windows refuses it for a lost
// capability record (#246), the record is brought back first and WsaClient started then.
std::optional<Refusal> StartClient(std::wstring_view arguments, const fs::path& folder, const LogFn& log, KernelHandle* client = nullptr) {
    std::error_code ec;
    const wchar_t* directory = !folder.empty() && fs::is_directory(folder, ec) ? folder.c_str() : nullptr;
    auto start = [&]() -> DWORD {
        const fs::path alias = WsaClientAlias();
        if (alias.empty()) return ERROR_FILE_NOT_FOUND;
        std::wstring command = std::format(L"\"{}\" {}", alias.wstring(), arguments);
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(alias.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, directory, &si, &pi)) return GetLastError();
        CloseHandle(pi.hThread);
        KernelHandle process(pi.hProcess);
        if (client) *client = std::move(process);
        return ERROR_SUCCESS;
    };
    DWORD error = start();
    if (error == ERROR_SUCCESS) return std::nullopt;
    if (error == ERROR_SYSTEM_INTEGRITY_POLICY_VIOLATION) return Refusal{error, Text::Get(IDS_SAC_BLOCKED)};
    if (const auto package = FindWsa(); package && CapabilitiesLost(*package)) {
        if (auto r = RestoreCapabilities(log); !r) return Refusal{error, r.error()};
        error = start();
        if (error == ERROR_SUCCESS) return std::nullopt;
    }
    return Refusal{error, {}};
}

// A link of WSA's, opened by WsaClient itself; the shell's URI handler is the fallback. Where the
// reason is known, the handler would only add "no application is associated" (1155) on top.
Result<> LaunchWsaUri(const fs::path& folder, std::wstring_view verb, const std::wstring& uri, const LogFn& log = {}, KernelHandle* client = nullptr) {
    if (X64BuildOnArm64()) return Fail(Text::Get(IDS_X64_ON_ARM64));
    if (VirtualizationOffInFirmware()) return Fail(Text::Get(IDS_VIRT_OFF));  // WsaClient would only spin
    const auto refused = StartClient(std::format(L"{} {}", verb, uri), folder, log, client);
    if (!refused) return {};
    if (!refused->text.empty()) return Fail(refused->text);
    auto opened = OpenUri(uri);
    if (!opened && SmartAppControlOn()) return Fail(Text::Get(IDS_SAC_BLOCKED));
    return opened;
}

Result<> LaunchAndroidApp(const fs::path& folder, const std::wstring& package, const LogFn& log = {}, KernelHandle* client = nullptr) {
    return LaunchWsaUri(folder, L"/launch", L"wsa://" + package, log, client);
}

}  // namespace

namespace {
constexpr wchar_t kLaunchButtonApp[] = L"LaunchApp";
}  // namespace

std::wstring LaunchButtonApp() {
    std::wstring package = Settings::Read(kLaunchButtonApp);
    return AndroidPackageName(package) ? package : std::wstring();
}

bool SetLaunchButtonApp(const std::wstring& package) {
    if (!package.empty() && !AndroidPackageName(package)) return false;
    Settings::Write(kLaunchButtonApp, package);
    return true;
}

Result<> LaunchAndroid(const LogFn& log, KernelHandle* client) {
    // Check wsa-next.json first so a NoGApps install opens Android Settings even though the shared
    // release.json still carries "variant": "Google Play".
    bool googlePlay = false;
    fs::path folder;
    if (const auto package = FindWsa()) {
        folder = package->location;
        static const std::regex kVariant(R"re("variant"\s*:\s*"([^"]*)")re");
        auto readVariant = [&](const wchar_t* name) -> std::optional<std::string> {
            std::ifstream file(folder / name, std::ios::binary);
            if (!file) return std::nullopt;
            const std::string raw((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            std::smatch m;
            if (std::regex_search(raw, m, kVariant)) return m[1].str();
            return std::nullopt;
        };
        if (const auto v = readVariant(Config::kStateFile)) {
            googlePlay = _stricmp(v->c_str(), "nogapps") != 0;
        } else if (const auto r = readVariant(L"release.json")) {
            googlePlay = r->find("Google") != std::string::npos;
        }
    }
    if (const std::wstring chosen = LaunchButtonApp(); !chosen.empty() && AndroidAppListed(chosen)) return LaunchAndroidApp(folder, chosen, log, client);
    return LaunchAndroidApp(folder, googlePlay ? L"com.android.vending" : L"com.android.settings", log, client);
}

namespace {

struct EvtDeleter {
    void operator()(EVT_HANDLE h) const noexcept {
        if (h) EvtClose(h);
    }
};
using EvtPtr = std::unique_ptr<void, EvtDeleter>;

std::wstring FormatEvent(EVT_HANDLE event) {
    DWORD needed = 0;
    EvtRender(nullptr, event, EvtRenderEventXml, 0, nullptr, &needed, nullptr);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed == 0 || needed > (128u << 10)) return {};
    std::wstring xml(needed / sizeof(wchar_t), L'\0');
    DWORD props = 0;
    if (!EvtRender(nullptr, event, EvtRenderEventXml, needed, xml.data(), &needed, &props)) return {};
    while (!xml.empty() && xml.back() == L'\0') xml.pop_back();
    if (xml.find(L"WsaClient") == std::wstring::npos && xml.find(L"WindowsSubsystemForAndroid") == std::wstring::npos) return {};

    // The text of the element that starts at `at` (<Name attributes...>text</Name>), XML escapes undone.
    auto text = [&](std::size_t at, std::wstring_view close, std::size_t* end = nullptr) -> std::wstring {
        const std::size_t gt = xml.find(L'>', at);
        if (gt == std::wstring::npos || xml[gt - 1] == L'/') return {};  // <Data Name='x'/> is empty
        const std::size_t stop = xml.find(close, gt + 1);
        if (stop == std::wstring::npos) return {};
        if (end) *end = stop + close.size();
        std::wstring out;
        for (std::size_t i = gt + 1; i < stop; ++i) {
            static constexpr std::pair<std::wstring_view, wchar_t> kEscapes[] = {
                {L"&amp;", L'&'}, {L"&lt;", L'<'}, {L"&gt;", L'>'}, {L"&apos;", L'\''}, {L"&quot;", L'"'}};
            const auto escape = std::ranges::find_if(kEscapes, [&](const auto& e) { return xml.compare(i, e.first.size(), e.first) == 0; });
            if (xml[i] == L'&' && escape != std::end(kEscapes)) {
                out += escape->second;
                i += escape->first.size() - 1;
            } else {
                out += xml[i];
            }
        }
        return out;
    };
    std::wstring eventId;  // <EventID> or <EventID Qualifiers='...'>
    if (const std::size_t id = xml.find(L"<EventID"); id != std::wstring::npos) eventId = text(id, L"</EventID>");
    std::wstring provider;
    if (const std::size_t p = xml.find(L"Provider Name='"); p != std::wstring::npos) {
        const std::size_t end = xml.find(L'\'', p + 15);
        if (end != std::wstring::npos) provider = xml.substr(p + 15, end - p - 15);
    }
    std::vector<std::wstring> fields;
    for (std::size_t pos = xml.find(L"<Data"); pos != std::wstring::npos; pos = xml.find(L"<Data", pos + 1)) {
        std::size_t end = pos;
        fields.push_back(text(pos, L"</Data>", &end));
        pos = std::max(pos, end - 1);
    }
    // A crash: the program, the module with its version, the exception code and the offset. Error
    // reporting: the kind of report and its signature P1 to P10. Anything else: the first few fields.
    static constexpr std::size_t kCrash[] = {0, 3, 4, 6, 7};
    static constexpr std::size_t kReport[] = {2, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
    std::span<const std::size_t> wanted;
    if (provider == L"Application Error" && eventId == L"1000") wanted = kCrash;
    if (provider == L"Windows Error Reporting" && eventId == L"1001") wanted = kReport;
    std::wstring detail;
    int taken = 0;
    auto take = [&](const std::wstring& value) {
        if (value.empty() || value.size() > 120) return;
        if (!detail.empty()) detail += L", ";
        detail += value;
        ++taken;
    };
    for (const std::size_t i : wanted)
        if (i < fields.size()) take(fields[i]);
    for (std::size_t i = 0; wanted.empty() && taken < 4 && i < fields.size(); ++i) take(fields[i]);
    if (provider.empty() && eventId.empty()) return {};
    return detail.empty() ? std::format(L"{} #{}", provider, eventId) : std::format(L"{} #{}: {}", provider, eventId, detail);
}

// Up to `limit` of the newest events of `channel` matching `query` that concern WSA.
void AppendRecentEvents(std::vector<std::wstring>& out, const wchar_t* channel, const wchar_t* query, int limit) {
    const EvtPtr results(EvtQuery(nullptr, channel, query, EvtQueryChannelPath | EvtQueryReverseDirection));
    if (!results) return;
    int kept = 0;
    for (int scanned = 0; scanned < 40 && kept < limit; ++scanned) {
        EVT_HANDLE raw = nullptr;
        DWORD got = 0;
        if (!EvtNext(results.get(), 1, &raw, 500, 0, &got) || got == 0) break;
        const EvtPtr ev(raw);
        if (std::wstring line = FormatEvent(ev.get()); !line.empty()) {
            out.push_back(std::move(line));
            ++kept;
        }
    }
}

}  // namespace

std::vector<std::wstring> NetworkWarnings() {
    std::vector<std::wstring> lines;
    for (const auto& adapter : Wifi::WholeIpv4Adapters()) lines.push_back(Text::Format(IDS_LOG_WHOLE_IPV4_ADAPTER, adapter.name, adapter.address));
    return lines;
}

std::vector<std::wstring> StartupDiagnostics() {
    std::vector<std::wstring> lines;
    if (const auto wsa = FindWsa()) {
        if (CapabilitiesLost(*wsa)) lines.push_back(Text::Format(IDS_LOG_START_CAPAUTHZ, wsa->fullName));
        else if (ProxyCopyLost(*wsa)) lines.push_back(Text::Get(IDS_LOG_START_PROXY));
    }
    // The last 10 minutes only: older entries belong to other starts.
    std::vector<std::wstring> events;
    AppendRecentEvents(events, L"Microsoft-Windows-AppModel-Runtime/Admin",
                       L"*[System[(Level=1 or Level=2 or Level=3) and TimeCreated[timediff(@SystemTime) <= 600000]]]", 2);
    AppendRecentEvents(events, L"Application",
                       L"*[System[(EventID=1000 or EventID=1001) and TimeCreated[timediff(@SystemTime) <= 600000]]]", 2);
    for (const std::wstring& e : events) lines.push_back(Text::Format(IDS_LOG_START_EVENT, e));
    return lines;
}

namespace {

// A WsaClient of this user that has not ended (a process someone still holds a handle to is listed
// after its end too, so its state decides); null: none.
KernelHandle RunningWsaClient() {
    const FileHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));  // INVALID_HANDLE_VALUE on failure
    if (!snapshot) return {};
    PROCESSENTRY32W entry{sizeof entry};
    for (BOOL more = Process32FirstW(snapshot.get(), &entry); more; more = Process32NextW(snapshot.get(), &entry)) {
        if (_wcsicmp(entry.szExeFile, L"WsaClient.exe") != 0) continue;
        KernelHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.th32ProcessID));
        KernelHandle token;
        if (!process || !OpenProcessToken(process.get(), TOKEN_QUERY, token.put()) || !SameUser(token.get())) continue;
        if (WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT) return process;
    }
    return {};
}

}  // namespace

std::wstring ClientEnded(ClientWatch& watch) {
    DWORD code = 0;
    const bool known = watch.process && GetExitCodeProcess(watch.process.get(), &code);
    const bool handedOver = watch.handedOver;
    watch = {RunningWsaClient(), true};
    if (watch.process || !known) return {};
    // Stopped on purpose: by EndWsaClients, or the one that ran Android left in order.
    if (code == ERROR_PROCESS_ABORTED || (handedOver && code == 0)) return {};
    return Text::Format(IDS_LOG_CLIENT_ENDED, std::format(L"0x{:08X}", code));
}

Result<> LaunchApp(const std::wstring& package) {
    fs::path folder;
    if (const auto wsa = FindWsa()) folder = wsa->location;
    return LaunchAndroidApp(folder, package);
}

Result<> OpenAppSettings(const std::wstring& package) {
    if (!AndroidPackageName(package)) return Fail(Text::Get(IDS_UNKNOWN_ERROR));
    const auto wsa = FindWsa();
    if (!wsa) return Fail(Text::Get(IDS_APK_NO_WSA));
    // Stock WSA Settings uses this link. WsaClient starts Android if needed and opens App info,
    // including for packages without a launcher activity. No developer mode or adb is needed.
    return LaunchWsaUri(wsa->location, L"/deeplink", L"wsa-client://app-settings?package=" + package);
}

Result<> StartAndroid() {
    if (X64BuildOnArm64()) return Fail(Text::Get(IDS_X64_ON_ARM64));
    if (VirtualizationOffInFirmware()) return Fail(Text::Get(IDS_VIRT_OFF));
    if (WsaClientAlias().empty()) return Fail(Text::Get(IDS_APK_NO_WSA));
    if (const auto refused = StartClient(L"/launch wsa://system", {}, {}))
        return Fail(refused->text.empty() ? ErrorText(Text::Format(IDS_CTX_OPEN, L"wsa://system"), refused->error) : refused->text);
    return {};
}

Result<> ShareWithAndroidApp(const std::wstring& package, const std::vector<fs::path>& files) {
    // A package name only (letters, digits, '_' and single dots): it goes on WsaClient's command line.
    const bool valid = !package.empty() && package.size() <= 255 && package.front() != L'.' && package.back() != L'.' &&
                       package.find(L"..") == std::wstring::npos && std::ranges::all_of(package, [](wchar_t c) {
                           return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'_' || c == L'.';
                       });
    if (!valid || files.empty()) return Fail(Text::Get(IDS_UNKNOWN_ERROR));
    if (X64BuildOnArm64()) return Fail(Text::Get(IDS_X64_ON_ARM64));
    if (VirtualizationOffInFirmware()) return Fail(Text::Get(IDS_VIRT_OFF));
    const fs::path client = WsaClientAlias();
    if (client.empty()) return Fail(Text::Get(IDS_APK_NO_WSA));
    // WsaClient /share <package> <file>...: Android gets content://com.microsoft.windows.content.provider
    // URIs with read access in ACTION_SEND (ACTION_SEND_MULTIPLE for several), WSA's own file sharing;
    // WsaClient asks the app which file types it takes and tells the user about the ones it does not.
    std::wstring arguments = L"/share " + package;
    for (const fs::path& file : files) {
        std::error_code ec;
        const fs::path full = fs::absolute(file, ec);
        if (ec || !fs::is_regular_file(full, ec)) return Fail(ErrorText(file.wstring(), ERROR_FILE_NOT_FOUND));
        arguments += std::format(L" \"{}\"", full.wstring());  // file names hold no quotes
    }
    // The whole command line: the quoted alias, a space and the arguments.
    if (client.native().size() + arguments.size() + 3 >= 32767) return Fail(ErrorText(Text::Format(IDS_CTX_OPEN, L"/share"), ERROR_FILENAME_EXCED_RANGE));
    if (const auto refused = StartClient(arguments, {}, {}))
        return Fail(refused->text.empty() ? ErrorText(Text::Format(IDS_CTX_OPEN, L"/share"), refused->error) : refused->text);
    return {};
}

Result<> LaunchAndroidSettings() {
    fs::path folder;
    if (const auto package = FindWsa()) folder = package->location;
    return LaunchAndroidApp(folder, kAndroidSettingsPackage);
}

Result<> LaunchAndroidFiles() {
    fs::path folder;
    if (const auto package = FindWsa()) folder = package->location;
    return LaunchAndroidApp(folder, kAndroidFilesPackage);
}

Result<> OpenUri(const std::wstring& uri) {
    SHELLEXECUTEINFOW info{sizeof info};
    info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"open";
    info.lpFile = uri.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) return Fail(ErrorText(Text::Format(IDS_CTX_OPEN, uri), GetLastError()));
    return {};
}

}  // namespace WN::Install
