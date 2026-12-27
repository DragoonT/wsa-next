// WSA-Next © 2026 Marek Wesołowski - wesmar
// What this Windows offers WSA: version, the Virtual Machine Platform feature, developer mode
// (needed to register an unpacked package) and the WSA package already registered, if any.
#pragma once
#include "core/Manifest.h"
#include "install/Package.h"
#include "support/Common.h"
#include <cstdint>
#include <optional>
#include <string>

namespace WN::Core {

struct SystemInfo {
    std::uint32_t build = 0, revision = 0;  // 26100.4061
    std::wstring edition;                    // "Windows 11 Pro"
    std::wstring displayVersion;             // "24H2"
    std::optional<bool> virtualMachinePlatform;  // nullopt: could not be read
    bool virtualizationOff = false;              // the processor's virtualization is off in the BIOS/UEFI
    bool x64OnArm64 = false;                     // this x64 build runs emulated on an ARM64 PC (#183)
    bool developerMode = false;
    std::optional<Install::PackageInfo> package;
    // Without a package of its own: WSA registered for another Windows user (one user at a time).
    std::optional<Install::OtherRegistration> otherUser;
    // This process belongs to another account than the desktop, and WSA is not the desktop's yet.
    std::optional<Install::TwoAccounts> twoAccounts;
    // Windows refuses to start the registered package until it is registered again (#246).
    bool capabilitiesLost = false;
    // Windows has no copy of the package's WsaProxy.dll, and WsaClient ends right after its start.
    bool proxyCopyLost = false;
    // The registered package's WsaClient.exe carries WSAPatch (WSA-Next's releases ship it so).
    bool clientPatched = false;
    // The installed release's KernelSU-Next (core/KernelSu.h): KernelSU-Next mode is offered only then.
    std::optional<KernelSuRelease> kernelsu;
    // The installed release's Android grows /data to a bigger disk (core/DataSize.h).
    bool growsData = false;

    [[nodiscard]] bool Supported() const;      // Windows 11
    [[nodiscard]] bool NeedsPatch() const;     // build >= Config::kPatchFromBuild and the client not patched
    [[nodiscard]] std::wstring Version() const;  // "Windows 11 Pro 24H2 (26100.4061)"
};

// Reads everything above. Blocking (WMI, package manager): call it on a worker thread.
SystemInfo Inspect();

// Whether WsaClient\WsaClient.exe in `folder` carries the 26H1 WSAPatch bytes (x64 or ARM64, WSA 2407.40000.4.0).
bool WsaClientPatched(const std::filesystem::path& folder);

// Turns developer mode on (HKLM AppModelUnlock, administrator).
Result<> EnableDeveloperMode();

// Enables the Virtual Machine Platform feature with DISM; true = Windows must restart.
Result<bool> EnableVirtualMachinePlatform(const LogFn& log);

// The reverse, for a total removal of what WSA-Next turned on.
Result<> DisableDeveloperMode();
Result<bool> DisableVirtualMachinePlatform(const LogFn& log);

// WSL 2 distributions registered for the current user: they need Virtual Machine Platform
// (WSL 1 ones do not).
unsigned Wsl2Distributions();

}  // namespace WN::Core
