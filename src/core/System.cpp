// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "core/System.h"
#include "core/Release.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/Text.h"
#include "support/Wmi.h"
#include <Windows.h>
#include <format>

namespace WN::Core {
namespace {

constexpr wchar_t kCurrentVersion[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
constexpr wchar_t kAppModelUnlock[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AppModelUnlock";
constexpr wchar_t kOptionalFeatures[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Component Based Servicing\\Notifications\\OptionalFeatures";

std::wstring RegString(const wchar_t* key, const wchar_t* name) {
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS || bytes < 2) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS) return {};
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

DWORD RegDword(const wchar_t* key, const wchar_t* name, DWORD fallback) {
    DWORD value = 0, bytes = sizeof value;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes) != ERROR_SUCCESS) return fallback;
    return value;
}

// RtlGetVersion is not subject to the manifest-based version lie of GetVersionEx.
RTL_OSVERSIONINFOW RealVersion() {
    RTL_OSVERSIONINFOW info{sizeof info};
    using Fn = LONG(WINAPI*)(RTL_OSVERSIONINFOW*);
    if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (const auto fn = reinterpret_cast<Fn>(GetProcAddress(ntdll, "RtlGetVersion"))) fn(&info);
    return info;
}

// An optional feature's state. Component servicing records it as "Selection" (1 enabled, 0 disabled,
// set at once by DISM, before the restart) under Notifications\OptionalFeatures\<name>, and that
// matches Win32_OptionalFeature wherever the key exists. The WMI query enumerates every optional
// feature through servicing: a second or two, minutes on some Insider builds, and nothing cancels it
// (discussion #24, the window stalled on "Checking Windows"). WMI stays for a feature without the key.
std::optional<bool> FeatureEnabled(const wchar_t* name) {
    const std::wstring key = std::format(L"{}\\{}", kOptionalFeatures, name);
    DWORD selection = 0, bytes = sizeof selection;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"Selection", RRF_RT_REG_DWORD, nullptr, &selection, &bytes) == ERROR_SUCCESS &&
        selection <= 1)
        return selection == 1;
    const Wmi::ComScope com;
    auto svc = Wmi::Service::Connect(L"ROOT\\CIMV2");
    if (!svc) return std::nullopt;
    auto rows = svc->Query(std::format(L"SELECT InstallState FROM Win32_OptionalFeature WHERE Name = '{}'", Wmi::Quote(name)));
    if (!rows || rows->empty()) return std::nullopt;
    const auto state = Wmi::GetU32((*rows)[0].get(), L"InstallState");
    if (!state) return std::nullopt;
    return *state == 1;  // 1 enabled, 2 disabled, 3 absent
}

}  // namespace

bool SystemInfo::Supported() const { return build >= Config::kMinWindowsBuild; }
bool SystemInfo::NeedsPatch() const { return build >= Config::kPatchFromBuild && !clientPatched; }

bool WsaClientPatched(const std::filesystem::path& folder) {
    // WSAPatch for WSA 2407.40000.4.0:
    //   x64:   0xC943 75 -> EB (jne -> jmp), 0x81EE7 78 26 -> 90 90 (js -> nop nop)
    //   ARM64: 0x5614 E1 00 00 54 -> 07 00 00 14 (b.ne +0x1c -> b +0x1c),
    //          0x8B1D4 E0 00 F8 37 -> 1F 20 03 D5 (tbnz w0,#31 -> nop)
    // Any other client (another WSA version, the clean one) counts as not patched.
    const FileHandle file(CreateFileW((folder / L"WsaClient" / L"WsaClient.exe").c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return false;

    auto readAt = [&](LONG offset, void* out, DWORD bytes) -> bool {
        DWORD got = 0;
        return SetFilePointer(file.get(), offset, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
               ReadFile(file.get(), out, bytes, &got, nullptr) && got == bytes;
    };

    IMAGE_DOS_HEADER dos{};
    DWORD peSig = 0;
    WORD machine = 0;
    if (!readAt(0, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
        !readAt(dos.e_lfanew, &peSig, sizeof peSig) || peSig != IMAGE_NT_SIGNATURE ||
        !readAt(dos.e_lfanew + static_cast<LONG>(sizeof peSig), &machine, sizeof machine))
        return false;

    struct Byte {
        LONG offset;
        BYTE value;
    };
    static constexpr Byte kX64[] = {{0xC943, 0xEB}, {0x81EE7, 0x90}, {0x81EE8, 0x90}};
    static constexpr Byte kArm64[] = {
        {0x5614, 0x07},  {0x5615, 0x00},  {0x5616, 0x00},  {0x5617, 0x14},
        {0x8B1D4, 0x1F}, {0x8B1D5, 0x20}, {0x8B1D6, 0x03}, {0x8B1D7, 0xD5},
    };
    const Byte* patch = nullptr;
    size_t count = 0;
    if (machine == IMAGE_FILE_MACHINE_AMD64) {
        patch = kX64;
        count = std::size(kX64);
    } else if (machine == IMAGE_FILE_MACHINE_ARM64) {
        patch = kArm64;
        count = std::size(kArm64);
    } else {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        BYTE value = 0;
        if (!readAt(patch[i].offset, &value, 1) || value != patch[i].value) return false;
    }
    return true;
}

std::wstring SystemInfo::Version() const {
    std::wstring name = edition.empty() ? std::wstring(L"Windows") : edition;
    // The registry still says "Windows 10" in ProductName on Windows 11.
    if (build >= 22000 && name.starts_with(L"Windows 10")) name.replace(8, 2, L"11");
    if (!displayVersion.empty()) name += L" " + displayVersion;
    return std::format(L"{} ({}.{})", name, build, revision);
}

SystemInfo Inspect() {
    SystemInfo info;
    const RTL_OSVERSIONINFOW v = RealVersion();
    info.build = v.dwBuildNumber;
    info.revision = RegDword(kCurrentVersion, L"UBR", 0);
    info.edition = RegString(kCurrentVersion, L"ProductName");
    info.displayVersion = RegString(kCurrentVersion, L"DisplayVersion");
    info.virtualMachinePlatform = FeatureEnabled(L"VirtualMachinePlatform");
    info.virtualizationOff = Install::VirtualizationOffInFirmware();
    info.x64OnArm64 = Install::X64BuildOnArm64();
    info.developerMode = RegDword(kAppModelUnlock, L"AllowDevelopmentWithoutDevLicense", 0) != 0;
    info.package = Install::FindWsa();
    if (!info.package) info.otherUser = Install::FindWsaOfOtherUser();
    info.twoAccounts = Install::FindTwoAccounts();
    if (info.twoAccounts && info.otherUser && _wcsicmp(info.otherUser->sid.c_str(), info.twoAccounts->desktopSid.c_str()) == 0)
        info.twoAccounts.reset();  // already registered for the desktop's user: an update works from here
    info.capabilitiesLost = info.package && Install::CapabilitiesLost(*info.package);
    info.proxyCopyLost = info.package && Install::ProxyCopyLost(*info.package);
    if (info.build >= Config::kPatchFromBuild && info.package && !info.package->location.empty())
        info.clientPatched = WsaClientPatched(info.package->location);
    if (info.package)
        if (const auto release = Release::Installed(info.package->location)) {
            info.kernelsu = release->kernelsu;
            info.growsData = release->growsData;
        }
    return info;
}

Result<> EnableDeveloperMode() {
    const DWORD one = 1;
    const LSTATUS s = RegSetKeyValueW(HKEY_LOCAL_MACHINE, kAppModelUnlock, L"AllowDevelopmentWithoutDevLicense", REG_DWORD, &one, sizeof one);
    if (s != ERROR_SUCCESS) return Fail(ErrorText(Text::Get(IDS_CTX_DEVMODE), static_cast<unsigned long>(s)));
    return {};
}

Result<> DisableDeveloperMode() {
    const DWORD zero = 0;
    const LSTATUS s = RegSetKeyValueW(HKEY_LOCAL_MACHINE, kAppModelUnlock, L"AllowDevelopmentWithoutDevLicense", REG_DWORD, &zero, sizeof zero);
    if (s != ERROR_SUCCESS) return Fail(ErrorText(Text::Get(IDS_CTX_DEVMODE), static_cast<unsigned long>(s)));
    return {};
}

namespace {

// "dism.exe /online /<verb>-feature /featurename:VirtualMachinePlatform"; true = Windows must restart.
Result<bool> VirtualMachinePlatform(bool enable, const LogFn& log) {
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring dism = std::format(L"{}\\dism.exe", system);
    std::wstring command = std::format(L"\"{}\" /online /{}-feature /featurename:VirtualMachinePlatform{} /norestart /quiet", dism,
                                       enable ? L"enable" : L"disable", enable ? L" /all" : L"");
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    log(Text::Get(enable ? IDS_LOG_ENABLE_VMP : IDS_LOG_DISABLE_VMP));
    if (!CreateProcessW(dism.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return Fail(ErrorText(Text::Get(IDS_CTX_VMP), GetLastError()));
    const KernelHandle process(pi.hProcess), thread(pi.hThread);
    WaitForSingleObject(process.get(), INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process.get(), &code);
    if (code == ERROR_SUCCESS_REBOOT_REQUIRED) return true;
    if (code != 0) {  // DISM's own reason is only in its log: a policy, a security program, a damaged component store
        std::wstring error = ErrorText(Text::Get(IDS_CTX_VMP), code);
        return Fail(enable ? error + L" " + Text::Get(IDS_VMP_BY_HAND) : error);
    }
    return false;
}

}  // namespace

Result<bool> EnableVirtualMachinePlatform(const LogFn& log) { return VirtualMachinePlatform(true, log); }
Result<bool> DisableVirtualMachinePlatform(const LogFn& log) { return VirtualMachinePlatform(false, log); }

unsigned Wsl2Distributions() {
    HKEY raw = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Lxss", 0, KEY_READ, &raw) != ERROR_SUCCESS) return 0;
    const RegKey key(raw);
    unsigned count = 0;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD length = static_cast<DWORD>(std::size(name));
        const LSTATUS status = RegEnumKeyExW(key.get(), i, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS) continue;
        // WSL 2 runs a distribution in a virtual machine: bit 0x8 of its "Flags" (7 = WSL 1, 15 = WSL 2;
        // "Version" is the distribution's format, 2 for both). Without "Flags" it counts as WSL 2.
        constexpr DWORD kVmMode = 0x8;
        DWORD flags = kVmMode, size = sizeof(flags);
        (void)RegGetValueW(key.get(), name, L"Flags", RRF_RT_REG_DWORD, nullptr, &flags, &size);
        if (flags & kVmMode) ++count;
    }
    return count;
}

}  // namespace WN::Core
