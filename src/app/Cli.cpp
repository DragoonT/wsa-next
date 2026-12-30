// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "app/Cli.h"
#include "app/Console.h"
#include "apk/Bundle.h"
#include "core/Backup.h"
#include "core/DataMove.h"
#include "core/DataSize.h"
#include "apk/Transfer.h"
#include "biometrics/HelloBridge.h"
#include "biometrics/WindowsHello.h"
#include "bluetooth/Bridge.h"
#include "host/AutoUpdate.h"
#include "host/Folders.h"
#include "host/Arm32.h"
#include "host/DebugMode.h"
#include "host/Host.h"
#include "proxy/ProxyBridge.h"
#include "support/Signature.h"
#include "host/Guest.h"
#include "host/Identity.h"
#include "host/Share.h"
#include "keymap/GameWindow.h"
#include "keymap/Profile.h"
#include "keymap/Session.h"
#include "keymap/Shortcuts.h"
#include "keymap/TouchLink.h"
#include "bluetooth/Log.h"
#include "core/Install.h"
#include "core/KernelSu.h"
#include "core/Magisk.h"
#include "core/Manifest.h"
#include "core/Release.h"
#include "core/System.h"
#include "core/Uninstall.h"
#include "core/Update.h"
#include "install/Package.h"
#include "install/Privacy.h"
#include "install/Setup.h"
#include "install/Traces.h"
#include "wifi/NameServers.h"
#include "support/AndroidStart.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Text.h"
#include "telephony/AtModem.h"
#include "nfc/Bridge.h"
#include "usb/Device.h"
#include "usb/DriverBinding.h"
#include "telephony/Modem.h"
#include <Windows.h>
#include <dxgi1_6.h>
#include <objbase.h>
#include <wrl/client.h>
#pragma comment(lib, "dxgi.lib")
#include <algorithm>
#include <charconv>
#include <cwchar>
#include <cwctype>
#include <format>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace WN::Cli {
namespace {
namespace fs = std::filesystem;

std::wstring Lower(std::wstring_view s) {
    std::wstring out(s);
    for (auto& c : out) c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

bool IsHelp(std::wstring_view arg) {
    static constexpr std::wstring_view kHelp[] = {L"help", L"--help", L"-help", L"-h", L"-?", L"/?", L"/h", L"/help"};
    return std::ranges::contains(kHelp, Lower(arg));
}

struct Args {
    std::wstring command;
    std::vector<std::wstring> positional;
    std::wstring source, dir, usbOp, usbId;
    bool yes = false, filesOnly = false, keepDownloads = false, noProgress = false, all = false, listVms = false,
         helloCheck = false, helloTest = false, fromSetup = false, older = false, nfcList = false,
         noGapps = false, googlePlay = false;
};

std::optional<std::wstring> Parse(std::span<wchar_t*> argv, Args& args) {
    for (std::size_t i = 0; i < argv.size(); ++i) {
        const std::wstring word(argv[i]);
        const std::wstring name = Lower(word);
        auto value = [&](std::wstring& out) -> std::optional<std::wstring> {
            if (i + 1 >= argv.size()) return std::format(L"{} needs a value", word);
            out = argv[++i];
            return std::nullopt;
        };
        if (name == L"--source") { if (auto e = value(args.source)) return e; continue; }
        if (name == L"--dir") { if (auto e = value(args.dir)) return e; continue; }
        if (name == L"--yes" || name == L"-y") { args.yes = true; continue; }
        if (name == L"--files-only") { args.filesOnly = true; continue; }
        if (name == L"--keep-downloads") { args.keepDownloads = true; continue; }
        if (name == L"--older") { args.older = true; continue; }
        if (name == L"--nogapps") { args.noGapps = true; continue; }
        if (name == L"--google-play") { args.googlePlay = true; continue; }
        if (name == L"--no-progress") { args.noProgress = true; continue; }
        if (name == L"--all") { args.all = true; continue; }
        if (name == L"--from-setup") { args.fromSetup = true; continue; }
        if (name == L"--list-vms") { args.listVms = true; continue; }
        if (name == L"--list-readers") { args.nfcList = true; continue; }
        if (args.command == L"usb" && (name == L"--list" || name == L"--status" || name == L"--detach" ||
            name == L"--attach" || name == L"--switch-driver" || name == L"--restore-driver")) {
            if (!args.usbOp.empty()) return std::wstring(L"USB takes one operation");
            args.usbOp = name;
            if (name == L"--attach" || name == L"--switch-driver" || name == L"--restore-driver") {
                if (auto e = value(args.usbId)) return e;
            }
            continue;
        }
        if (name == L"--check") { args.helloCheck = true; continue; }
        if (name == L"--test") { args.helloTest = true; continue; }
        if (name == L"--version") { args.command = L"version"; continue; }
        if (name.starts_with(L"-")) return std::format(L"unknown option {}", word);
        if (args.command.empty()) args.command = name;
        else args.positional.push_back(word);
    }
    if (args.noGapps && args.googlePlay) return std::wstring(L"use either --nogapps or --google-play, not both");
    return std::nullopt;
}

std::wstring YesNo(std::optional<bool> v) { return !v ? L"unknown" : *v ? L"yes" : L"no"; }

fs::path FolderOf(const Args& args) {
    if (!args.dir.empty()) return fs::absolute(args.dir);
    const std::wstring saved = Settings::Read(L"InstallFolder");
    return saved.empty() ? Core::DefaultFolder() : fs::path(saved);
}

std::wstring SourceOf(const Args& args) {
    if (!args.source.empty()) return SourceUrl(args.source);
    const std::wstring saved = Settings::Read(L"Source", L"github");  // the GUI's choice
    return saved == L"custom" ? Settings::Read(L"CustomManifest") : SourceUrl(saved);
}

std::wstring HelloRememberText(std::uint32_t minutes) {
    if (minutes == 0) return L"off (Windows Hello asks every time)";
    if (minutes == Host::kHelloUntilLocked) return L"until Windows is locked";
    return std::format(L"for {} minutes", minutes);
}

// Vulkan for Android apps as WSA reads it (#239): a value WSA-Next did not set is shown as it is.
std::wstring VulkanText() {
    switch (const unsigned long driver = Install::VulkanDriver()) {
    case 0: return L"off";
    case 2: return L"on (experimental)";
    case 1:
        return L"the GPU's own Vulkan driver (WSA's VulkanDriver 1, set by WSA Settings or another WSA build): on Intel Arc WSA closes "
               L"before Android starts; \"vulkan-apps on\" uses D3D12, \"off\" turns it off";
    default:
        return std::format(L"WSA's VulkanDriver {}, unknown to WSA-Next: \"vulkan-apps on\" uses D3D12, \"off\" turns it off", driver);
    }
}

// Whether updates are looked for, and what happens to those found (D#299).
std::wstring UpdatesText() {
    if (Core::Update::AutomaticInstall()) return L"install themselves while Android and WSA-Next's window are closed";
    return Core::Update::AutomaticCheck() ? L"looked for, installed with a click" : L"looked for by the window only";
}

// What the Launch button opens (#150).
std::wstring LaunchButtonText() {
    const std::wstring app = Install::LaunchButtonApp();
    if (app.empty()) return L"default (the Play Store, or Android's Settings)";
    if (!Install::AndroidAppListed(app)) return std::format(L"{} (not installed any more: the default)", app);
    return app;
}

// The PC's memory: installed, and what Windows can use (an integrated GPU keeps a part of it).
std::wstring MemoryText() {
    ULONGLONG installedKb = 0;
    MEMORYSTATUSEX status{sizeof status};
    std::wstring text;
    if (GetPhysicallyInstalledSystemMemory(&installedKb)) text = FormatBytes(installedKb * 1024) + L" installed";
    if (GlobalMemoryStatusEx(&status)) text += (text.empty() ? L"" : L", ") + FormatBytes(status.ullTotalPhys) + L" usable";
    return text.empty() ? L"unknown" : text;
}

// Where Android's data is (core/DataMove.h), and how much.
std::wstring DataPlaceText() {
    const auto place = Core::DataMove::Current();
    if (!place) return L"none yet (Android has not started for this user)";
    if (!place->reachable) return std::format(L"moved to {}, which is not there (connect that drive)", place->real.wstring());
    std::wstring size = FormatBytes(Core::DataMove::Size(*place));
    if (const auto drive = Core::DataMove::DriveRoom()) size += std::format(L", {} free on {} {}", FormatBytes(drive->free), drive->root, drive->system);
    if (place->moved) return std::format(L"{} ({}; moved, its usual place links there)", place->real.wstring(), size);
    return std::format(L"{} ({})", place->real.wstring(), size);
}

// Android's data disk (core/DataSize.h): the size Android sees, and what its file takes on the drive.
std::wstring DataDiskText() {
    const auto disk = Core::DataSize::Current();
    if (!disk) return L"none yet (Android has not started for this user)";
    return std::format(L"{}, its file takes {}", Core::DataSize::SizeText(disk->size), FormatBytes(disk->used));
}

// "256", "256GB", "1TB", "2 tb": bytes; 0 when it is none of those.
std::uint64_t ParseDiskSize(std::wstring text) {
    std::erase(text, L' ');
    std::size_t digits = 0;
    while (digits < text.size() && text[digits] >= L'0' && text[digits] <= L'9') ++digits;
    if (digits == 0 || digits > 6) return 0;
    const std::uint64_t number = std::stoull(text.substr(0, digits));
    const std::wstring unit = Lower(text.substr(digits));
    if (unit.empty() || unit == L"g" || unit == L"gb") return number << 30;
    if (unit == L"t" || unit == L"tb") return number << 40;
    return 0;
}

// The GPU WsaClient renders Android on: WSA picks it with IDXGIFactory6::EnumAdapterByGpuPreference
// from its GraphicsPreference (0 or none high performance, 1 minimum power, 2 a GPU named in WSA
// Settings), and the driver's version, which most graphics reports need.
std::wstring AndroidGpuText() {
    DWORD preference = 0, size = sizeof preference;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\WSA", L"GraphicsPreference", RRF_RT_REG_DWORD, nullptr, &preference, &size);
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return L"unknown";
    const DXGI_GPU_PREFERENCE order = preference == 1 ? DXGI_GPU_PREFERENCE_MINIMUM_POWER : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapterByGpuPreference(i, order, IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf()))); ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        std::wstring text = desc.Description;
        LARGE_INTEGER umd{};
        if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
            text += std::format(L", driver {}.{}.{}.{}", HIWORD(umd.HighPart), LOWORD(umd.HighPart), HIWORD(umd.LowPart), LOWORD(umd.LowPart));
        if (preference == 2) text += L" (WSA Settings may name another GPU)";
        return text;
    }
    return L"none (no hardware GPU)";
}

// Windows' consent for WSA's microphone or camera (install/Privacy.h): Android's own permission
// says nothing about it.
std::wstring DeviceAccessText(Install::Device device) {
    const wchar_t* page = device == Install::Device::Microphone ? L"Microphone" : L"Camera";
    switch (Install::DeviceAccess(device)) {
    case Install::Access::Allowed: return L"allowed by Windows";
    case Install::Access::Ask: return L"Windows asks when Android first uses it";
    case Install::Access::BlockedForWsa: return std::format(L"blocked by Windows for WSA (Settings > Privacy & security > {})", page);
    case Install::Access::BlockedForApps: return std::format(L"blocked by Windows for all apps (Settings > Privacy & security > {})", page);
    case Install::Access::BlockedOnPc: return std::format(L"turned off for this PC (Settings > Privacy & security > {})", page);
    case Install::Access::Unknown: break;
    }
    return L"not asked yet";
}

// How WSA runs without an Android window, as the running command names it.
struct RunningMode {
    Install::SubsystemResources mode;
    const wchar_t* name;
    const wchar_t* text;
};
constexpr RunningMode kRunningModes[] = {
    {Install::SubsystemResources::Continuous, L"always", L"Android keeps running in the background until WSA is stopped"},
    {Install::SubsystemResources::PartiallyRunning, L"ready", L"Android stops after about 10 minutes without a window, and a fresh one waits for the next app"},
    {Install::SubsystemResources::AsNeeded, L"needed", L"Android stops after about 10 minutes without a window and starts with the next app"},
};

std::wstring RunningModeText() {
    const Install::SubsystemResources now = Install::WsaSubsystemResources();
    for (const RunningMode& mode : kRunningModes)
        if (mode.mode == now)
            return std::format(L"{}{}: {}", mode.name, Install::WsaSubsystemResourcesChosen() ? L"" : L" (WSA's default on this PC)", mode.text);
    return L"unknown";
}

// Android's debug mode (host/DebugMode.h): the setting, and what the running Android says.
std::wstring DebugModeText() {
    std::wstring text = !Host::DebugModeWanted() ? L"off" : Host::DebugModeEnabled() ? L"on" : L"on (root for Android apps needs it)";
    if (const auto android = Host::DebugModeInAndroid(); android && android->now != Host::DebugModeWanted())
        text += android->now ? L", still on in Android until its next start" : L", in Android from its next start (\"stop\" restarts it now)";
    return text;
}

#if defined(_M_ARM64)
// 32-bit ARM apps (host/Arm32.h): the setting, and what the running Android says.
std::wstring Arm32Text() {
    if (!Host::Arm32Possible()) return L"not on this processor";
    const auto android = Host::Arm32InAndroid();
    const bool enabled = Host::Arm32Enabled();
    std::wstring text = enabled ? L"on" : L"off";
    if (android && android->now != enabled) text += L" from Android's next start";
    return text;
}
#endif

int Status(Console& con, const Args& args) {
    const Core::SystemInfo s = Core::Inspect();
    const Signature::Origin origin = Signature::Check();
    con.Line(std::format(L"WSA-Next version          {} ({})", Config::kAppVersion, Config::kArch));
    con.Line(std::format(L"WSA-Next build            {}", origin == Signature::Origin::Official      ? L"official (publisher signature)"
                                                          : origin == Signature::Origin::Unsigned    ? L"unofficial (not signed)"
                                                          : origin == Signature::Origin::OtherSigner ? L"unofficial (signed by someone else)"
                                                                                                     : L"modified after signing"));
    con.Line(std::format(L"Windows                   {}", s.Version()));
    con.Line(std::format(L"Memory (PC)               {}", MemoryText()));
    con.Line(std::format(L"Supported                 {}", s.Supported() ? L"yes" : L"no (Windows 11 required)"));
    con.Line(std::format(L"Virtual Machine Platform  {}", YesNo(s.virtualMachinePlatform)));
    if (s.x64OnArm64) con.Line(L"Architecture              x64 build on an ARM64 PC: x64 Android cannot run here, install WSA-Next-arm64.msi");
    if (s.twoAccounts)
        con.Line(std::format(L"Windows account           {}, but {} is signed in: WSA installed from here would not start for {}", s.twoAccounts->mine,
                             s.twoAccounts->desktop, s.twoAccounts->desktop));
    if (s.virtualizationOff) con.Line(L"Virtualization            OFF in the BIOS/UEFI: turn on Intel VT-x or AMD SVM there, Android cannot start");
    con.Line(std::format(L"Developer mode            {}", s.developerMode ? L"on" : L"off"));
    if (s.NeedsPatch()) con.Line(L"WSAPatch                  needed on this build");
    if (s.package) {
        con.Line(std::format(L"WSA package               {} ({}{})", s.package->version, s.package->location.wstring(),
                             s.package->developmentMode ? L"" : L", Microsoft Store"));
        if (s.capabilitiesLost) con.Line(L"WSA registration          DAMAGED: Windows refuses to start WSA (0x800701C4); \"WSA-Next.exe launch\" or Repair registers it again");
        else if (s.proxyCopyLost) con.Line(L"WSA registration          DAMAGED: Windows has no copy of WsaProxy.dll, WSA ends right after its start; \"WSA-Next.exe launch\" or Repair registers it again");
        const std::uint64_t vm = Install::VmMemory();
        con.Line(std::format(L"Memory for Android        {}", vm ? FormatBytes(vm) : std::wstring(L"WSA's default")));
        con.Line(std::format(L"Android                   {}", Guest::FindWsaVm() ? L"running" : L"not running"));
    } else {
        con.Line(L"WSA package               not registered");
    }
    for (const auto& adapter : Wifi::WholeIpv4Adapters())
        con.Line(std::format(L"Network adapter           \"{}\" claims all of IPv4 ({}/0): WSA closes while it starts with it on (#36)", adapter.name, adapter.address));
    con.Line(std::format(L"GPU for Android           {}", AndroidGpuText()));
    con.Line(std::format(L"Microphone for Android    {}", DeviceAccessText(Install::Device::Microphone)));
    con.Line(std::format(L"Camera for Android        {}", DeviceAccessText(Install::Device::Camera)));
    const fs::path folder = FolderOf(args);
    const Core::InstalledState state = Core::ReadState(folder);
    con.Line(std::format(L"Install folder            {}", folder.wstring()));
    con.Line(std::format(L"Android data              {}", DataPlaceText()));
    con.Line(std::format(L"Android data disk         {}", DataDiskText()));
    con.Line(std::format(L"Installed release         {}", state.version.empty() ? std::wstring(L"none") : state.version));
    if (!state.version.empty()) con.Line(std::format(L"Variant                   {}", state.noGapps ? L"NoGApps" : L"Google Play"));
    con.Line(std::format(L"Updates                   {}", UpdatesText()));
    using Core::Release::State;
    const State verdict = Core::Release::HostVerdict();
    con.Line(std::format(L"Release check (host)      {}", verdict == State::Official   ? L"official release, unchanged"
                                                          : verdict == State::Checking ? L"checking the Android disks"
                                                          : verdict == State::Unsigned ? L"not an official release"
                                                          : verdict == State::Modified ? L"official release changed after installing"
                                                          : verdict == State::Missing  ? L"WSA not installed"
                                                                                       : L"not checked yet"));
    const std::string serial = Host::DeviceSerial(false);
    con.Line(std::format(L"Android serial number     {}", serial.empty() ? std::wstring(L"made at the background host's next start")
                                                                           : std::wstring(serial.begin(), serial.end())));
    // Google Play installations only: Android has handed a device ID over, or Google answered (#148). An answer kept
    // from before a switch to NoGApps would only ask for a registration that variant cannot use.
    if (!state.noGapps && (!Settings::Read(kGooglePlayIdSetting).empty() || !Settings::Read(kGooglePlayAnswerSetting).empty())) {
        const GooglePlayStatus google = ReadGooglePlayStatus();
        std::wstring text = google.state == GooglePlayState::Refused      ? L"device ID NOT allowed by Google (last refresh): register it"
                          : google.state == GooglePlayState::Registered   ? L"registered from this PC"
                          : google.state == GooglePlayState::NotRegistered ? L"not registered from this PC"
                          : google.until == 0                             ? L"device ID allowed by Google (last refresh)"
                                                                          : std::format(L"device ID allowed by Google until {} (last refresh)",
                                                                                        LocalTimeText(google.until, false));
        if (GooglePlayEndsSoon(google)) text += L": register it";  // a new ID's day without a registration
        con.Line(std::format(L"Google Play               {}", text));
    }
    if (const std::wstring drive = Host::AndroidDrivePath(); !drive.empty())
        con.Line(std::format(L"Android's storage         {}", drive));
    if (const auto shares = Host::WindowsShares(); !shares.empty()) {
        std::wstring names;
        for (const Host::WindowsShare& share : shares) names += (names.empty() ? L"" : L", ") + share.name;
        con.Line(std::format(L"Windows in Android        /sdcard/PC: {}", names));
    }
    con.Line(std::format(L"Windows Hello             {}", Bio::StatusText(Bio::CheckAvailability())));
    con.Line(std::format(L"Remember Windows Hello    {}", HelloRememberText(Host::HelloRememberMinutes())));
    con.Line(std::format(L"Root for Android apps     {}", Host::ElevationEnabled() ? L"on (confirmed with Windows Hello)" : L"off"));
    con.Line(std::format(L"Android's debug mode      {}", DebugModeText()));
#if defined(_M_ARM64)
    con.Line(std::format(L"32-bit ARM apps           {}", Arm32Text()));
#endif
    if (const DWORD seconds = Settings::ReadDword(kStartSeconds, 0)) con.Line(std::format(L"Android's last start      {} s", seconds));
    if (s.package) con.Line(std::format(L"Without a window          {}", RunningModeText()));
    if (s.package) con.Line(std::format(L"Web links in Windows      {}", Install::WebLinks(s.package->location) ? L"open in the Android apps that take them" : L"stay in Windows (your browser)"));
    con.Line(std::format(L"Stop with last window     {}", Host::StopWithLastWindowEnabled() ? L"on" : L"off"));
    con.Line(std::format(L"Mouse for games           {}", Host::NativeMouseEnabled() ? L"on (Android's own mouse while a game captures the cursor)" : L"off"));
    con.Line(std::format(L"Camera in key maps        {}", Host::KeepCameraEnabled() ? L"as you left it when you return to a game" : L"off when you return to a game"));
    con.Line(std::format(L"Memory back to Windows    {}", Host::ReturnMemoryEnabled() ? L"on (when no Android window is left on the screen, or Windows is short of memory)" : L"off"));
    {
        const std::wstring shot = Host::ScreenshotKey(), mute = Host::MuteKey();
        con.Line(std::format(L"Screenshot key            {}", shot.empty() ? L"none" : std::format(L"{} (to {})", shot, Host::ScreenshotFolder())));
        con.Line(std::format(L"Mute key                  {}", mute.empty() ? L"none" : mute));
    }
    if (!Install::LaunchButtonApp().empty()) con.Line(std::format(L"Launch button             {}", LaunchButtonText()));
    if (Install::SmartAppControlOn()) con.Line(L"Smart App Control         on: Windows starts only signed or well-known programs");
    con.Line(std::format(L"OpenGL ES                 {}", Install::Gles31() ? L"3.1 (experimental)" : L"3.0"));
    con.Line(std::format(L"Vulkan for apps           {}", VulkanText()));
    return kOk;
}

int Check(Console& con, const Args& args) {
    const std::wstring url = SourceOf(args);
    auto manifest = Core::LoadManifest(url, {});
    if (!manifest) {
        con.Status(Level::Error, manifest.error());
        return kUnavailable;
    }
    const fs::path folder = FolderOf(args);
    const Core::InstalledState state = Core::ReadState(folder);
    const bool wantNoGapps = args.noGapps ? true : args.googlePlay ? false : state.noGapps;
    const Core::Plan plan = Core::MakePlan(*manifest, state, Core::Inspect(), folder, wantNoGapps);
    con.Line(std::format(L"{} {}  {}  {}", manifest->name, manifest->version, manifest->android,
                         plan.noGapps ? L"NoGApps" : manifest->variant));
    if (wantNoGapps && !manifest->HasNoGapps()) con.Status(Level::Warning, Text::Format(IDS_NOGAPPS_UNAVAILABLE, manifest->version));
    else if (plan.noGapps) con.Line(L"Google Play also available (pass --google-play to check or install it)");
    else if (manifest->HasNoGapps()) con.Line(L"NoGApps also available (pass --nogapps to check or install without Google apps)");
    con.Line(std::format(L"Source  {}", url));
    con.Line(std::format(L"Folder  {}", folder.wstring()));
    con.Line(std::format(L"Release {}", manifest->official      ? L"official (publisher signature)"
                                        : manifest->catalog.empty() ? L"unofficial (not signed)"
                                                                    : L"unofficial (signature not valid for this manifest)"));
    if (const Core::AppRelease* app = Core::Update::NewerApp(*manifest))
        con.Line(std::format(L"Update  WSA-Next {} is available (this is {}); the window installs it: Help > Update WSA-Next", app->version,
                             Config::kAppVersion));
    if (Core::Update::AppTooOld(*manifest))
        con.Line(std::format(L"Needs   WSA-Next {} or newer to install this release", manifest->app->minimum));
    con.Line();
    for (const Core::PlanItem& item : plan.items) {
        const Core::Component& c = item.component;
        con.Line(std::format(L"  {:<11} {:<22} {:>10} -> {:>10}  {}", c.id, c.target, FormatBytes(c.packedSize), FormatBytes(c.size),
                             item.needed ? L"download" : L"installed"));
    }
    con.Line();
    if (plan.UpToDate()) con.Status(Level::Success, L"up to date");
    else if (plan.older)
        con.Status(Level::Success, std::format(L"{} is installed, newer than this source's {}: nothing to update "
                                               L"(\"install --older\" goes back to it, {} to download)",
                                               state.version, manifest->version, FormatBytes(plan.downloadBytes)));
    else con.Line(std::format(L"To download: {}, unpacked: {}", FormatBytes(plan.downloadBytes), FormatBytes(plan.diskBytes)));
    return kOk;
}

int Install(Console& con, const Args& args) {
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    const std::wstring url = SourceOf(args);
    con.Status(Level::Info, std::format(L"manifest {}", url));
    auto manifest = Core::LoadManifest(url, {});
    if (!manifest) {
        con.Status(Level::Error, manifest.error());
        return kUnavailable;
    }
    // The installed variant unless asked for the other one; Core::Install refuses NoGApps from a
    // release without it.
    const Core::InstalledState state = Core::ReadState(FolderOf(args));
    const bool wantNoGapps = args.noGapps ? true : args.googlePlay ? false : state.noGapps;
    con.set_progress_enabled(!args.noProgress);
    Core::Options options;
    options.folder = FolderOf(args);
    options.registerPackage = !args.filesOnly;
    options.keepDownloads = args.keepDownloads;
    options.allowOlder = args.older;
    options.noGapps = wantNoGapps;

    Core::Callbacks cb;
    cb.progress = [&](const Core::Progress& p) {
        if (p.permille < 0 || !p.total) return;
        std::wstring detail = std::format(L"{} / {}", FormatBytes(p.done), FormatBytes(p.total));
        if (p.speed) detail += std::format(L"  {}/s", FormatBytes(p.speed));
        con.Progress(p.phase, static_cast<double>(p.done) / static_cast<double>(p.total), detail);
    };
    cb.log = [&](Level level, std::wstring text) { con.Status(level, text); };
    cb.confirm = [&](const std::wstring& question) {
        con.Line(question);
        if (args.yes) {
            con.Line(L"  --yes: accepted");
            return true;
        }
        con.Line(L"  not accepted (add --yes to accept)");
        return false;
    };
    auto outcome = Core::Run(*manifest, options, cb, {});
    con.EndProgress();
    if (!outcome) {
        con.Status(Level::Error, outcome.error());
        return outcome.error() == Text::English(IDS_CANCELED) ? kCanceled : kFailed;
    }
    con.Status(Level::Success, std::format(L"{} {} installed in {}", manifest->name, manifest->version, options.folder.wstring()));
    if (outcome->restartNeeded) {
        con.Status(Level::Warning, L"restart Windows to finish enabling Virtual Machine Platform");
        return kRestart;
    }
    return kOk;
}

int Uninstall(Console& con, const Args& args) {
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    const fs::path folder = FolderOf(args);
    const fs::path data = Install::PackageDataFolder();
    if (!args.yes) {
        if (args.all)
            con.Line(std::format(L"uninstall --all removes WSA-Next ({}) and everything WSA left in Windows, including the Android apps, "
                                 L"their data and the Google account sign-in ({} in {}).",
                                 folder.wstring(), FormatBytes(Install::FolderSize(data)), data.wstring()));
        else
            con.Line(std::format(L"uninstall removes WSA-Next ({}); the Android apps and their data stay in {} for the next installation.",
                                 folder.wstring(), data.wstring()));
        con.Line(L"  not done (add --yes to confirm)");
        return kCanceled;
    }
    // Installed with WSA-Next Setup: Windows Installer removes WSA-Next, and calls back here
    // (--from-setup) before it removes its own files.
    if (!args.fromSetup) {
        if (const auto product = Install::SetupProduct()) {
            // A copy outside the folder Setup removes waits for the end, as `uninstall --yes`
            // followed by `install` in a script needs; the installed copy has to end first.
            std::error_code ec;
            const bool wait = !fs::equivalent(fs::path(ModulePath()).parent_path(), Core::HostFolder(), ec);
            if (!wait) con.Status(Level::Info, std::format(L"WSA-Next Setup ({}) removes WSA-Next now", *product));
            if (auto r = Install::RemoveThroughSetup(*product, args.all, wait); !r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            if (wait) con.Status(Level::Success, Text::Get(args.all ? IDS_STATUS_REMOVED_ALL : IDS_STATUS_REMOVED));
            return kOk;
        }
    }
    Core::Callbacks cb;
    cb.progress = [](const Core::Progress&) {};
    cb.log = [&](Level level, std::wstring text) { con.Status(level, text); };
    cb.confirm = [](const std::wstring&) { return true; };
    auto outcome = Core::Uninstall(folder, args.all ? Core::Removal::Everything : Core::Removal::KeepData, cb);
    if (!outcome) {
        con.Status(Level::Error, outcome.error());
        return kFailed;
    }
    if (!outcome->leftovers.empty()) {
        con.Status(Level::Warning, std::format(L"{} item(s) could not be removed (see above)", outcome->leftovers.size()));
        return kFailed;
    }
    con.Status(Level::Success, Text::Get(args.all ? IDS_STATUS_REMOVED_ALL : IDS_STATUS_REMOVED));
    if (outcome->restartNeeded) {
        con.Status(Level::Warning, L"restart Windows to finish disabling Virtual Machine Platform");
        return kRestart;
    }
    return kOk;
}

// Ctrl+C or Ctrl+Break during work on Android's data (backup, restore, data-folder, compact): canceled
// like the window's Cancel, so that no half copy stays behind.
std::stop_source g_copyStop;

BOOL WINAPI StopCopy(DWORD type) {
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    g_copyStop.request_stop();
    return TRUE;
}

struct CopyCancel {
    CopyCancel() { SetConsoleCtrlHandler(StopCopy, TRUE); }
    ~CopyCancel() { SetConsoleCtrlHandler(StopCopy, FALSE); }
    CopyCancel(const CopyCancel&) = delete;
    CopyCancel& operator=(const CopyCancel&) = delete;
    [[nodiscard]] std::stop_token token() const { return g_copyStop.get_token(); }
};

std::stop_source g_bluetoothStop;

BOOL WINAPI StopBluetooth(DWORD) {
    g_bluetoothStop.request_stop();
    return TRUE;
}

// The Bluetooth bridge in the foreground: the PC's adapter for Android until Ctrl+C.
int Bluetooth(Console& con, const Args& args) {
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    if (args.listVms) {
        con.Line(Guest::ComputeSystemsJson());
        return kOk;
    }
    if (!Signature::OfficialFeatures()) {
        con.Status(Level::Error, L"Bluetooth for Android is only in the official (signed) WSA-Next");
        return kUnavailable;
    }
    if (Host::Running() && Host::BluetoothEnabled()) {
        con.Status(Level::Warning, L"the WSA-Next background host already serves Bluetooth (turn it off in the window's Bluetooth menu first)");
        return kUnavailable;
    }
    Bt::SetLogSink([&con](std::string_view line) { con.Line(FromUtf8(line)); });
    SetConsoleCtrlHandler(StopBluetooth, TRUE);
    const Bt::BridgeResult result = Bt::RunBridge(g_bluetoothStop.get_token());
    SetConsoleCtrlHandler(StopBluetooth, FALSE);
    Bt::SetLogSink(nullptr);
    return result == Bt::BridgeResult::Stopped ? kOk : kUnavailable;
}

#ifdef _DEBUG
std::stop_source g_touchStop;

BOOL WINAPI StopTouch(DWORD) {
    g_touchStop.request_stop();
    return TRUE;
}

// Debug builds, the keymapper's parts:
//   touch tap <x> <y>  one tap through the keymapper's touchscreen in Android, x and y from 0 to 1
//                      across Android's display
//   touch watch        the game window in the foreground, as it changes, until Ctrl+C
//   touch play         the keymapper with the key maps in %LOCALAPPDATA%\WSA-Next\keymaps, until Ctrl+C
//   touch mouse <dx> <dy> <times>
//                      Android's relative mouse (#140): waits until an app captures it, sends
//                      <times> moves of <dx>, <dy> mouse counts, then shows capture's changes until
//                      Ctrl+C. Its connection takes wsa-touch from the background host: stop that first.
int MouseTest(Console& con, const Args& args) {
    auto number = [](const std::wstring& text) -> std::optional<int> {
        wchar_t* end = nullptr;
        const long v = std::wcstol(text.c_str(), &end, 10);
        if (end == text.c_str() || *end || v < -32767 || v > 32767) return std::nullopt;
        return static_cast<int>(v);
    };
    const auto dx = args.positional.size() == 4 ? number(args.positional[1]) : std::nullopt;
    const auto dy = args.positional.size() == 4 ? number(args.positional[2]) : std::nullopt;
    const auto times = args.positional.size() == 4 ? number(args.positional[3]) : std::nullopt;
    if (!dx || !dy || !times || *times < 0) {
        con.Err(L"touch mouse <dx> <dy> <times>\n");
        return kUsage;
    }
    Bt::SetLogSink([&con](std::string_view line) { con.Line(FromUtf8(line)); });
    const KernelHandle captured(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const KernelHandle stopped(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(g_touchStop.get_token(), [event = stopped.get()] { SetEvent(event); });
    SetConsoleCtrlHandler(StopTouch, TRUE);
    {
        Keymap::TouchLink link([&con, event = captured.get()](bool on) {
            con.Line(on ? L"pointer capture on" : L"pointer capture off");
            if (on) SetEvent(event);
            else ResetEvent(event);
        });
        link.SetMouseDevice(true);
        con.Line(L"waiting for an app to capture the mouse (Ctrl+C ends)");
        const HANDLE waits[] = {captured.get(), stopped.get()};
        // A test, not the keymapper: a second for Android to open a mouse device made just now
        // (events written before its input reader opened it are lost).
        if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0 && WaitForSingleObject(stopped.get(), 1000) == WAIT_TIMEOUT) {
            for (int i = 0; i < *times; ++i) {
                Keymap::Touch::MouseReport report;
                report.dx = static_cast<std::int16_t>(*dx);
                report.dy = static_cast<std::int16_t>(*dy);
                link.SendMouse(report);
            }
            con.Status(Level::Success, std::format(L"{} moves of {}, {} sent", *times, *dx, *dy));
            WaitForSingleObject(stopped.get(), INFINITE);
        }
    }
    SetConsoleCtrlHandler(StopTouch, FALSE);
    Bt::SetLogSink(nullptr);
    return kOk;
}

int TouchTest(Console& con, const Args& args) {
    if (!args.positional.empty() && Lower(args.positional[0]) == L"mouse") return MouseTest(con, args);
    if (!args.positional.empty() && Lower(args.positional[0]) == L"play") {
        if (!IsElevated()) {
            con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
            return kUnavailable;
        }
        con.Line(std::format(L"key maps: {}", Keymap::ProfileFolder().wstring()));
        Bt::SetLogSink([&con](std::string_view line) { con.Line(FromUtf8(line)); });
        SetConsoleCtrlHandler(StopTouch, TRUE);
        Keymap::RunKeymapper(g_touchStop.get_token(), true);
        SetConsoleCtrlHandler(StopTouch, FALSE);
        Bt::SetLogSink(nullptr);
        return kOk;
    }
    if (!args.positional.empty() && Lower(args.positional[0]) == L"watch") {
        SetConsoleCtrlHandler(StopTouch, TRUE);
        Keymap::RunGameWindowWatch(g_touchStop.get_token(), [&con](const std::optional<Keymap::GameWindow>& game) {
            if (!game) {
                con.Line(L"no Android app in the foreground");
                return;
            }
            const RECT& c = game->content;
            con.Line(std::format(L"{}  Android {},{} - {},{} ({}x{}), caption {}, dpi {}", game->package, c.left, c.top, c.right, c.bottom,
                                 c.right - c.left, c.bottom - c.top, c.top - game->client.top, game->dpi));
        });
        SetConsoleCtrlHandler(StopTouch, FALSE);
        return kOk;
    }
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    auto fraction = [](const std::wstring& text) -> std::optional<double> {
        wchar_t* end = nullptr;
        const double v = std::wcstod(text.c_str(), &end);
        if (end == text.c_str() || *end || v < 0.0 || v > 1.0) return std::nullopt;
        return v;
    };
    const auto x = args.positional.size() == 3 ? fraction(args.positional[1]) : std::nullopt;
    const auto y = args.positional.size() == 3 ? fraction(args.positional[2]) : std::nullopt;
    if (args.positional.empty() || Lower(args.positional[0]) != L"tap" || !x || !y) {
        con.Err(L"touch tap <x> <y>   (0 to 1 across Android's display)\ntouch watch\ntouch play\ntouch mouse <dx> <dy> <times>\n");
        return kUsage;
    }
    Bt::SetLogSink([&con](std::string_view line) { con.Line(FromUtf8(line)); });
    int result = kOk;
    {
        Keymap::TouchLink link;
        if (WaitForSingleObject(link.ConnectedEvent(), 60'000) != WAIT_OBJECT_0) {
            con.Status(Level::Error, L"Android's touchscreen did not connect within a minute (is wsa-touch running?)");
            result = kUnavailable;
        } else {
            Keymap::Touch::Contact finger;
            finger.flags = Keymap::Touch::kDown;
            finger.x = static_cast<std::uint16_t>(*x * Keymap::Touch::kMaxCoordinate + 0.5);
            finger.y = static_cast<std::uint16_t>(*y * Keymap::Touch::kMaxCoordinate + 0.5);
            link.Send({&finger, 1});
            finger.flags = 0;
            link.Send({&finger, 1});
            con.Status(Level::Success, std::format(L"tap at {}, {} sent", finger.x, finger.y));
        }
    }
    Bt::SetLogSink(nullptr);
    return result;
}
#endif

std::stop_source g_helloStop;

BOOL WINAPI StopHello(DWORD) {
    g_helloStop.request_stop();
    return TRUE;
}

// hello remember [off|5|30|lock]: how long a Windows Hello verification lets Android apps in.
int HelloRemember(Console& con, const Args& args) {
    if (args.positional.empty()) {
        con.Line(std::format(L"Remember Windows Hello  {}", HelloRememberText(Host::HelloRememberMinutes())));
        return kOk;
    }
    const std::wstring value = Lower(args.positional[0]);
    const std::uint32_t minutes = value == L"off" ? 0u : value == L"5" ? 5u : value == L"30" ? 30u : value == L"lock" ? Host::kHelloUntilLocked : 1u;
    if (minutes == 1u) {
        con.Err(L"hello remember: off, 5, 30 or lock\n");
        return kUsage;
    }
    if (minutes != 0 && !args.yes) {
        con.Line(L"After one Windows Hello confirmation, Android apps that ask for a fingerprint (a bank or a broker,\n"
                 L"for example) get in without asking again; so does anyone using this PC meanwhile. Locking Windows,\n"
                 L"sleep with a sign-in and signing out end it; root for Android apps still asks every time.");
        con.Status(Level::Warning, L"add --yes to accept this at your own responsibility");
        return kCanceled;
    }
    Host::SetHelloRememberMinutes(minutes);
    con.Status(Level::Success, std::format(L"Remember Windows Hello: {}", HelloRememberText(minutes)));
    return kOk;
}

// Windows Hello bridge (or availability/prompt self-test) for Android biometrics.
int Hello(Console& con, const Args& args) {
    if (!args.positional.empty() && Lower(args.positional[0]) == L"remember") {
        Args rest = args;
        rest.positional.erase(rest.positional.begin());
        return HelloRemember(con, rest);
    }
    if (args.helloCheck) {
        const Bio::HelloStatus status = Bio::CheckAvailability();
        con.Line(std::format(L"Windows Hello  {}", Bio::StatusText(status)));
        return status == Bio::HelloStatus::Available ? kOk : kUnavailable;
    }
    if (args.helloTest) {
        const Bio::HelloStatus status = Bio::CheckAvailability();
        con.Line(std::format(L"Windows Hello  {}", Bio::StatusText(status)));
        if (status != Bio::HelloStatus::Available) return kUnavailable;
        con.Line(Bio::VerifiesThroughHelper() ? L"Asked by       a helper with your own token (this prompt is elevated)"
                                              : L"Asked by       this process");
        const Bio::VerifyResult r = Bio::RequestVerification(L"WSA-Next Windows Hello test");
        const wchar_t* text = r == Bio::VerifyResult::Verified ? L"verified"
                              : r == Bio::VerifyResult::Canceled ? L"canceled"
                              : r == Bio::VerifyResult::Busy ? L"busy"
                              : r == Bio::VerifyResult::NotAvailable ? L"not available"
                                                                     : L"failed";
        con.Status(r == Bio::VerifyResult::Verified ? Level::Success : Level::Warning, std::format(L"Result: {}", text));
        return r == Bio::VerifyResult::Verified ? kOk : r == Bio::VerifyResult::Canceled ? kCanceled : kFailed;
    }
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    if (!Signature::OfficialFeatures()) {
        con.Status(Level::Error, L"Windows Hello for Android is only in the official (signed) WSA-Next");
        return kUnavailable;
    }
    if (Host::Running()) {
        con.Status(Level::Warning, L"the WSA-Next background host already serves Windows Hello (see the log in %LOCALAPPDATA%\\WSA-Next)");
        return kUnavailable;
    }
    Bt::SetLogSink([&con](std::string_view line) { con.Line(FromUtf8(line)); });
    SetConsoleCtrlHandler(StopHello, TRUE);
    const Bio::BridgeResult result = Bio::RunBridge(g_helloStop.get_token());
    SetConsoleCtrlHandler(StopHello, FALSE);
    Bt::SetLogSink(nullptr);
    return result == Bio::BridgeResult::Stopped ? kOk : kUnavailable;
}

// What the store's SMS-DELIVER PDU (hex, with the service centre part) is: the service centre's
// time stamp ("YYYY-MM-DD hh:mm:ss") and its kind from the user data header - "text", "MMS
// notice" (WAP push to port 2948), "port N", with "part i/n" for a piece of a longer one. Empty
// for other PDUs. Neither the sender nor the text is read.
struct DeliverInfo {
    std::wstring time, kind;
};

DeliverInfo Describe(const std::string& hex) {
    std::vector<unsigned> octets;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        unsigned value = 0;
        std::from_chars(hex.data() + i, hex.data() + i + 2, value, 16);
        octets.push_back(value);
    }
    auto at = [&](std::size_t i) { return i < octets.size() ? octets[i] : 0u; };
    std::size_t pos = 1 + at(0);  // past the service centre
    const unsigned first = at(pos);
    if ((first & 0x03) != 0) return {};  // not an SMS-DELIVER
    pos += 1;
    pos += 2 + (at(pos) + 1) / 2;  // the sender: its length in digits, its type, its digits
    pos += 2;                      // protocol identifier, data coding
    if (pos + 8 > octets.size()) return {};
    auto field = [&](std::size_t i) { const unsigned o = at(pos + i); return (o & 0x0F) * 10 + (o >> 4); };  // swapped semi-octets
    DeliverInfo info;
    info.time = std::format(L"20{:02}-{:02}-{:02} {:02}:{:02}:{:02}", field(0), field(1), field(2), field(3), field(4), field(5));
    pos += 7 + 1;  // the time stamp, the user data length
    info.kind = L"text";
    if (first & 0x40) {  // a user data header: information elements (23.040 9.2.3.24)
        const std::size_t end = pos + 1 + at(pos);
        std::wstring part;
        for (std::size_t ie = pos + 1; ie + 1 < end && ie + 1 < octets.size(); ie += 2 + at(ie + 1)) {
            const unsigned id = at(ie);
            if (id == 0x00) part = std::format(L" part {}/{}", at(ie + 4), at(ie + 3));       // 8-bit reference
            else if (id == 0x08) part = std::format(L" part {}/{}", at(ie + 5), at(ie + 4));  // 16-bit reference
            else if (id == 0x05) {
                const unsigned port = at(ie + 2) << 8 | at(ie + 3);
                info.kind = port == 2948 ? L"MMS notice" : std::format(L"port {}", port);
            } else if (id == 0x04) {
                info.kind = std::format(L"port {}", at(ie + 2));
            }
        }
        info.kind += part;
    }
    return info;
}

int NfcCommand(Console& con, const Args& args) {
    if (args.nfcList && args.positional.empty()) {
        const auto readers = Nfc::ListReaders();
        if (!readers) { con.Status(Level::Error, readers.error()); return kFailed; }
        if (readers->empty()) con.Line(L"No PC/SC readers.");
        for (const auto& reader : *readers) {
            const auto* kind = reader.kind == Nfc::ReaderKind::Contactless ? L"contactless"
                             : reader.kind == Nfc::ReaderKind::Excluded ? L"excluded" : L"explicit selection only";
            con.Line(std::format(L"{} ({})", reader.name, kind));
        }
        return kOk;
    }
    if (!args.nfcList) {
        const auto action = args.positional.empty() ? std::wstring() : Lower(args.positional.front());
        if (args.positional.size() == 2 && action == L"reader") {
            const auto& name = args.positional[1];
            if (Lower(name) == L"auto") {
                Host::SetNfcReader({});
            } else {
                const auto readers = Nfc::ListReaders();
                if (!readers) { con.Status(Level::Error, readers.error()); return kFailed; }
                const auto found = std::ranges::find(*readers, name, &Nfc::Reader::name);
                if (found == readers->end() || found->kind == Nfc::ReaderKind::Excluded) {
                    con.Status(Level::Error, L"Reader not found or excluded. Use nfc --list-readers.");
                    return kFailed;
                }
                Host::SetNfcReader(found->name);
                // The user's call (#115); WSA-Next only says what it means once, when it is made.
                if (found->kind != Nfc::ReaderKind::Contactless)
                    con.Status(Level::Warning, L"this is a contact reader: every Android app with NFC access can send any "
                                               L"command to the card in its slot, PIN checks too, and wrong PINs can block "
                                               L"the card. Leave only a card you want to use in Android there.");
            }
        } else if (args.positional.size() == 1 && (action == L"on" || action == L"off")) {
            if (auto result = Host::SetNfcEnabled(action == L"on"); !result) {
                con.Status(Level::Error, result.error());
                return kFailed;
            }
        } else if (!args.positional.empty()) {
            con.Err(L"Usage: nfc [on|off|--list-readers|reader auto|\"reader name\"]\n");
            return kUsage;
        }
        const auto reader = Host::NfcReader();
        con.Line(std::format(L"NFC for Android: {} ({})", Host::NfcEnabled() ? L"on" : L"off",
                             reader.empty() ? L"automatic contactless reader" : reader));
        return kOk;
    }
    con.Err(L"Usage: nfc --list-readers\n");
    return kUsage;
}

int UsbCommand(Console& con, const Args& args) {
    const auto& op = args.usbOp;
    if (!args.positional.empty() || (args.all && op != L"--list") || op.empty()) {
        con.Err(L"Usage: usb --list [--all] | --status | --attach <id> | --detach | --switch-driver <id> | --restore-driver <id>\n");
        return kUsage;
    }
    if (op == L"--list") {
        for (const auto& device : Usb::Enumerate()) {
            if (device.kind == Usb::Kind::Blocked && !args.all && !Usb::HasDriverBackup(device)) continue;
            con.Line(std::format(L"{}  {:04X}:{:04X}  {}  {}", Usb::PublicId(device), device.vid, device.pid,
                                 Text::Get(Usb::Label(device.kind)), device.name));
        }
        return kOk;
    }
    if (op == L"--status") {
        const auto status = Usb::Query();
        const auto* label = L"offline";
        switch (status.state) {
        case Usb::State::Offline: break;
        case Usb::State::Idle: label = L"idle"; break;
        case Usb::State::Connecting: label = L"connecting"; break;
        case Usb::State::Connected: label = L"connected"; break;
        case Usb::State::Failed: label = L"failed"; break;
        }
        con.Line(std::format(L"USB: {}", label));
        return status.state == Usb::State::Offline ? kFailed : kOk;
    }
    if (!IsElevated()) {
        con.Status(Level::Error, L"USB attachment and driver changes require an elevated WSA-Next.");
        return kFailed;
    }
    if (op == L"--detach") {
        if (Usb::Disconnect()) return kOk;
        con.Status(Level::Error, Text::Get(IDS_USB_FAILED));
        return kFailed;
    }
    const auto devices = Usb::Enumerate();
    const auto id = Lower(args.usbId);
    const auto selected = std::ranges::find_if(devices, [&](const Usb::Device& d) { return Lower(Usb::PublicId(d)) == id; });
    if (selected == devices.end() || std::ranges::find_if(std::ranges::subrange(std::next(selected), devices.end()),
            [&](const Usb::Device& d) { return Lower(Usb::PublicId(d)) == id; }) != devices.end()) {
        con.Status(Level::Error, L"USB device ID not found or ambiguous. Use usb --list --all.");
        return kFailed;
    }
    if (op == L"--attach") {
        if (Usb::CanAttach(selected->kind) && Usb::Connect(*selected)) {
            con.Line(L"USB attach requested. Use usb --status to check it.");
            return kOk;
        }
        con.Status(Level::Error, Text::Get(IDS_USB_FAILED));
        return kFailed;
    }
    auto result = op == L"--restore-driver" ? Usb::RestoreDriver(*selected) : Usb::SwitchDriver(*selected);
    if (result) return kOk;
    con.Status(Level::Error, result.error());
    return kFailed;
}

// The PC's modem as Android's RIL sees it: the answers to its first questions (diagnostics; the
// card's and the device's numbers are not shown).
int ModemCheck(Console& con) {
    const auto modem = Tel::Modem::Open();
    if (!modem) {
        con.Line(L"Modem  none (no mobile broadband modem on this PC): Android shows no SIM");
        return kUnavailable;
    }
    // The message store, as the bridge sees it when Android connects (no sender, no text).
    modem->Start({});
    if (const auto stored = modem->ReadStore(false, 15'000)) {
        con.Line(std::format(L"Messages in the modem  {}", stored->size()));
        for (const Tel::StoredMessage& message : *stored) {
            static constexpr const wchar_t* kStatus[] = {L"unread", L"read", L"draft", L"sent"};
            const DeliverInfo info = Describe(message.pdu);
            con.Line(std::format(L"  #{:<3} {:<7} {:<19}  {:>3} octets  {}", message.index, kStatus[static_cast<int>(message.status)],
                                 info.time.empty() ? std::wstring(L"-") : info.time, message.pdu.size() / 2, info.kind));
        }
    } else {
        con.Line(L"Messages in the modem  no answer from the message store");
    }
    modem->Stop();
    con.Line(std::format(L"The SIM card's number  {}",
                         modem->State().number.empty() ? L"not known to Windows: Android shows it as unknown" : L"known to Windows, Android gets it"));
    Tel::AtModem at(*modem);
    for (const char* command : {"AT+CPIN?", "AT+COPS=3,0;+COPS?;+COPS=3,2;+COPS?", "AT+CREG=2", "AT+CREG?", "AT+CSQ", "AT+CSCA?",
                                "AT+CRSM=192,28589,0,0,15", "AT+CRSM=176,28589,0,0,4", "ATD123;"}) {
        const Tel::AtModem::Reply reply = at.Command(command);
        std::wstring answer;
        for (const std::string& line : reply.lines) answer += (answer.empty() ? L"" : L" | ") + FromUtf8(line);
        con.Line(std::format(L"{:<40} {}", FromUtf8(command), answer));
    }
    return kOk;
}

#if defined(_M_ARM64)
// 32-bit ARM apps (host/Arm32.h), from Android's next start.
int Arm32(Console& con, const Args& args) {
    if (args.positional.empty()) {
        con.Line(std::format(L"32-bit ARM apps  {}", Arm32Text()));
        return kOk;
    }
    const std::wstring value = Lower(args.positional[0]);
    if (value != L"on" && value != L"off") {
        con.Err(L"arm32: on or off\n");
        return kUsage;
    }
    const bool enable = value == L"on";
    if (enable && !Host::Arm32Possible()) {
        con.Status(Level::Error, L"this processor does not run 32-bit ARM code");
        return kUnavailable;
    }
    if (auto r = Host::SetArm32Enabled(enable); !r) {
        con.Status(Level::Error, r.error());
        return kFailed;
    }
    con.Status(Level::Success, enable ? L"32-bit ARM apps are on from Android's next start (\"stop\" restarts a running one)"
                                      : L"32-bit ARM apps are off from Android's next start (\"stop\" restarts a running one)");
    return kOk;
}
#endif

// After a switch: the running Android gets it at its next start.
void SayDebugModeNextStart(Console& con) {
    if (const auto android = Host::DebugModeInAndroid(); android && android->now != Host::DebugModeWanted())
        con.Status(Level::Info, std::format(L"Android {} its debug mode at its next start (\"stop\" restarts it now)", android->now ? L"leaves" : L"takes"));
}

int DebugMode(Console& con, const Args& args) {
    if (args.positional.empty()) {
        con.Line(std::format(L"Android's debug mode  {}", DebugModeText()));
        return kOk;
    }
    const std::wstring value = Lower(args.positional[0]);
    if (value != L"on" && value != L"off") {
        con.Err(L"debug-mode: on or off\n");
        return kUsage;
    }
    const bool enable = value == L"on";
    if (enable && !Signature::OfficialFeatures()) {
        con.Status(Level::Error, L"Android's debug mode is only in the official (signed) WSA-Next");
        return kUnavailable;
    }
    if (auto r = Host::SetDebugModeEnabled(enable); !r) {
        con.Status(Level::Error, r.error());
        return kFailed;
    }
    con.Status(Level::Success, enable ? L"Android's debug mode is on: \"adb root\" works, and debuggers can attach to every app"
                                      : L"Android's debug mode is off");
    if (!enable && Host::ElevationEnabled()) con.Status(Level::Warning, L"root for Android apps is on and needs it: it stays until that is off");
    SayDebugModeNextStart(con);
    return kOk;
}

// Root for Android apps (every request confirmed with Windows Hello): show or switch the setting.
int Elevation(Console& con, const Args& args) {
    if (args.positional.empty()) {
        con.Line(std::format(L"Root for Android apps  {}", Host::ElevationEnabled() ? L"on (every request is confirmed with Windows Hello)" : L"off"));
        con.Line(std::format(L"Android's debug mode   {}", DebugModeText()));
        con.Line(std::format(L"su for root apps       {}", Host::ElevationSuEnabled() ? L"on (apps see su, a link to 0)" : L"off"));
        const auto stored = Core::Magisk::Verified();
        con.Line(std::format(L"Magisk mode            {}{}", Host::MagiskEnabled() ? L"on" : L"off",
                             stored ? L" (Magisk " + stored->version + L" kept for Android)" : std::wstring()));
        const std::optional<bool> inAndroid = Host::MagiskInAndroid();
        con.Line(std::format(L"Magisk in Android      {}", !inAndroid ? L"waiting for Android to confirm the change" : *inAndroid ? L"on from its next start" : L"off"));
        const auto release = Core::KernelSu::Installed();
        const auto manager = Core::KernelSu::Verified();
        con.Line(std::format(L"KernelSU-Next mode     {}{}", Host::KernelSuEnabled() ? L"on" : L"off",
                             !release ? std::wstring(L" (the installed release does not have it)")
                             : manager ? L" (manager " + manager->version + L" kept for Android)" : std::wstring()));
        const std::optional<bool> ksuInAndroid = Host::KernelSuInAndroid();
        con.Line(std::format(L"KernelSU-Next in Android {}", !ksuInAndroid ? L"waiting for Android to confirm the change" : *ksuInAndroid ? L"on from its next start" : L"off"));
        return kOk;
    }
    if (Lower(args.positional[0]) == L"kernelsu") {
        const std::wstring value = args.positional.size() > 1 ? Lower(args.positional[1]) : std::wstring();
        if (value != L"on" && value != L"off") {
            con.Err(L"elevation kernelsu: on or off\n");
            return kUsage;
        }
        if (value == L"on") {
            if (!Signature::OfficialFeatures()) {
                con.Status(Level::Error, L"KernelSU-Next mode is only in the official (signed) WSA-Next");
                return kUnavailable;
            }
            const auto release = Core::KernelSu::Installed();
            if (!release) {
                con.Status(Level::Error, L"the installed Android release does not have KernelSU-Next (an official release that lists it is needed)");
                return kUnavailable;
            }
            auto manager = Core::KernelSu::Find(*release, {});
            if (!manager) {
                con.Status(Level::Error, manager.error());
                return kUnavailable;
            }
            const auto stored = Core::KernelSu::Verified();
            const bool kept = stored && stored->sha256 == manager->sha256;  // Download skips it
            const std::wstring phase = std::format(L"KernelSU-Next {}", manager->version);
            con.set_progress_enabled(!args.noProgress);
            auto r = Core::KernelSu::Download(
                *manager,
                [&](std::uint64_t done, std::uint64_t total) {
                    if (total)
                        con.Progress(phase, static_cast<double>(done) / static_cast<double>(total),
                                     std::format(L"{} / {}", FormatBytes(done), FormatBytes(total)));
                },
                [&](std::wstring text) { con.Status(Level::Info, text); }, {});
            con.EndProgress();
            if (!r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            con.Status(Level::Success, std::format(L"KernelSU-Next manager {} {} (SHA-256 {})", manager->version,
                                                   kept ? L"is already here, checked" : L"downloaded from GitHub and checked", manager->sha256));
        }
        const bool magiskWasOn = Host::MagiskEnabled();
        if (auto r = Host::SetKernelSuEnabled(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        if (value == L"on" && magiskWasOn) con.Status(Level::Info, L"Magisk mode is off now: one of Magisk and KernelSU-Next at a time");
        if (value == L"on" && !Host::ElevationEnabled()) con.Status(Level::Warning, L"root for Android apps is off: KernelSU-Next mode starts once it is on");
        con.Status(Level::Success, value == L"on" ? L"KernelSU-Next mode is on: Android loads it from its next start (\"stop\" restarts it now)"
                                                  : L"KernelSU-Next mode is off: Android drops it at its next start (\"stop\" restarts it now)");
        return kOk;
    }
    if (Lower(args.positional[0]) == L"magisk") {
        const std::wstring value = args.positional.size() > 1 ? Lower(args.positional[1]) : std::wstring();
        if (value != L"on" && value != L"off") {
            con.Err(L"elevation magisk: on or off\n");
            return kUsage;
        }
        if (value == L"on") {
            if (!Signature::OfficialFeatures()) {
                con.Status(Level::Error, L"Magisk mode is only in the official (signed) WSA-Next");
                return kUnavailable;
            }
            auto release = Core::Magisk::Latest({});
            if (!release) {
                con.Status(Level::Error, release.error());
                return kUnavailable;
            }
            const auto stored = Core::Magisk::Verified();
            const bool kept = stored && stored->sha256 == release->sha256;  // Download skips it
            const std::wstring phase = std::format(L"Magisk {}", release->version);
            con.set_progress_enabled(!args.noProgress);
            auto r = Core::Magisk::Download(
                *release,
                [&](std::uint64_t done, std::uint64_t total) {
                    if (total)
                        con.Progress(phase, static_cast<double>(done) / static_cast<double>(total),
                                     std::format(L"{} / {}", FormatBytes(done), FormatBytes(total)));
                },
                [&](std::wstring text) { con.Status(Level::Info, text); }, {});
            con.EndProgress();
            if (!r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            con.Status(Level::Success, std::format(L"Magisk {} {} (SHA-256 {})", release->version,
                                                   kept ? L"is already here, checked" : L"downloaded from GitHub and checked", release->sha256));
        }
        const bool kernelSuWasOn = Host::KernelSuEnabled();
        if (auto r = Host::SetMagiskEnabled(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        if (value == L"on" && kernelSuWasOn) con.Status(Level::Info, L"KernelSU-Next mode is off now: one of Magisk and KernelSU-Next at a time");
        if (value == L"on" && !Host::ElevationEnabled()) con.Status(Level::Warning, L"root for Android apps is off: Magisk mode starts once it is on");
        con.Status(Level::Success, value == L"on" ? L"Magisk mode is on: Android starts Magisk from its next start (\"stop\" restarts it now)"
                                                  : L"Magisk mode is off: Android drops Magisk at its next start (\"stop\" restarts it now)");
        return kOk;
    }
    if (Lower(args.positional[0]) == L"su") {
        const std::wstring value = args.positional.size() > 1 ? Lower(args.positional[1]) : std::wstring();
        if (value != L"on" && value != L"off") {
            con.Err(L"elevation su: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetElevationSuEnabled(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"su for root apps is on (while root for Android apps is on)" : L"su for root apps is off");
        return kOk;
    }
    const std::wstring value = Lower(args.positional[0]);
    if (value != L"on" && value != L"off") {
        con.Err(L"elevation: on or off\n");
        return kUsage;
    }
    const bool enable = value == L"on";
    if (enable && !Signature::OfficialFeatures()) {
        con.Status(Level::Error, L"root for Android apps is only in the official (signed) WSA-Next");
        return kUnavailable;
    }
    if (enable && Bio::CheckAvailability() != Bio::HelloStatus::Available)
        con.Status(Level::Warning, L"Windows Hello is not set up for this account: requests will be refused until it is");
    if (auto r = Host::SetElevationEnabled(enable); !r) {
        con.Status(Level::Error, r.error());
        return kFailed;
    }
    con.Status(Level::Success, enable ? L"root for Android apps is on: apps ask with the command 0, Windows Hello decides"
                                      : L"root for Android apps is off");
    SayDebugModeNextStart(con);
    return kOk;
}

}  // namespace

std::wstring SourceUrl(const std::wstring& source) {
    const std::wstring s = Lower(source);
    if (s == L"github") return std::format(L"https://github.com/{}/releases/download/{}/{}", Config::kGitHubRepo, Config::kComponentsTag, Config::kManifestAsset);
    if (s == L"mirror") return Config::kMirrorManifest;
    if (s == L"local" || s.empty()) return Config::kLocalManifest;
    return source;
}

std::vector<HelpRow> HelpRows() {
    using Kind = HelpRow::Kind;
    const auto title = [](std::wstring text) { return HelpRow{Kind::Title, {}, std::move(text)}; };
    const auto heading = [](std::wstring text) { return HelpRow{Kind::Heading, {}, std::move(text)}; };
    const auto line = [](std::wstring text) { return HelpRow{Kind::Text, {}, std::move(text)}; };
    const auto command = [](std::wstring name, std::wstring text) { return HelpRow{Kind::Command, std::move(name), std::move(text)}; };
    return {
        title(std::format(L"{} {} - Windows Subsystem for Android with Android 15", Config::kAppTitle, Config::kAppVersion)),
        line(std::format(L"Usage: {} <command> [options]   (no command: graphical interface)", Config::kExeName)),

        heading(L"Installation"),
        command(L"status", L"Windows, Virtual Machine Platform, developer mode, installed WSA"),
        command(L"check", L"read the release manifest and show what would be downloaded"),
        command(L"install", L"download, verify, unpack and register WSA-Next (administrator)"),
        command(L"auto-update [on|off]",
                L"install new WSA-Next and Android releases without a click (off by default): the background host does it "
                L"while Android and WSA-Next's window are closed, after the same signature checks; Android's apps and data "
                L"stay. Without on or off it shows the setting, what waits and why the last one failed"),
        command(L"verify [folder]", L"check that the installed Android is an official release, unchanged"),
        command(L"uninstall", L"remove WSA-Next; Android apps and data stay for the next installation"),
        command(L"uninstall --all",
                L"remove everything: also Android apps and data, their Start menu entries and associations, WSA-Next's "
                L"settings; developer mode and Virtual Machine Platform are turned off again if WSA-Next turned them on "
                L"(administrator). Installed with WSA-Next Setup (WSA-Next.msi): Windows Installer removes it"),
        command(L"version", L"print the version"),

        heading(L"Android"),
        command(L"launch", L"start Android with the app chosen for it (launch-app), else the Play Store or Android's Settings"),
        command(L"launch-app [<package>|default]",
                L"the app that launch and the Launch button open: any app WSA can open (see the apps panel), a launcher "
                L"such as Lawnchair too (its home screen opens in a window, the apps started from it in windows of their "
                L"own; leave Microsoft's home app Android's default). default: the Play Store, or Android's Settings. "
                L"In the window: right-click an app in the apps panel > Use for the Launch button"),
        command(L"settings", L"open Android's own settings (networks, the SIM, apps, storage)"),
        command(L"files", L"open Android's own file manager (Downloads, shared storage, the PC's drives and folders in /sdcard/PC)"),
        command(L"stop", L"stop WSA and free its memory, nothing is removed; it starts again with the next Android app (administrator)"),
        command(L"native-mouse [on|off]",
                L"Android gets a mouse of its own (off by default, #140): when a game asks for the cursor (pointer "
                L"capture, like shooters and remote desktops), Windows holds the cursor in the game's window and the "
                L"mouse's movement, buttons and wheel go to the game as a mouse instead of as touches; hold Left Alt "
                L"to get the cursor back for a moment"),
        command(L"keep-camera [on|off]",
                L"when you return to a game, its key map's camera is as you left it (off by default: the camera is off "
                L"after every return, so you have the cursor for the game's menus); a game you start again always "
                L"begins with the camera off"),
        command(L"return-memory [on|off]",
                L"Android gives the memory it does not use back to Windows (on by default): whenever no Android window "
                L"is left on the screen (all closed or minimized), and while Windows is short of memory, it drops its file "
                L"cache and compacts its memory, so vmmemWSA shrinks; apps in use keep theirs"),
        command(L"running [always|ready|needed]",
                L"how WSA runs without an Android window (WSA's own \"Subsystem resources\"). always: Android goes on until WSA "
                L"is stopped; ready: Android stops after about 10 minutes, then a fresh one waits early in its start, so apps "
                L"open quicker (about 0.7 GB of memory); both start WSA with Windows. needed: Android stops after about 10 "
                L"minutes and starts with the next app. WSA's default is ready from 16 GB of memory, needed below"),
        command(L"keep-running [on|off]",
                L"the same as running always, and off goes back to the mode it replaced; turns auto-stop off"),
        command(L"auto-stop [on|off]",
                L"stop WSA as soon as the last Android window closes (off by default: WSA stops on its own after a while; "
                L"music and Bluetooth audio from apps without a window would end too)"),
        command(L"memory [default|<GB>]", L"the memory of WSA's VM (WSA's own setting), from Android's next start"),
        command(L"developer-mode [on|off|settings]",
                L"WSA's developer mode (adb at 127.0.0.1:58526): on/off from Android's next start; settings opens WSA "
                L"Settings' page, which switches it at once"),
        command(L"debug-mode [on|off]",
                L"Android's debug mode (off by default; from Android's next start): the same Android as a debuggable one, so "
                L"\"adb root\" works and debuggers attach to every app. For developers: some apps, banks above all, do not "
                L"run on it. Root for Android apps has it on by itself"),
#if defined(_M_ARM64)
        command(L"arm32 [on|off]",
                L"32-bit ARM apps (off by default; from Android's next start): older apps without 64-bit code. Only where the "
                L"processor runs them: a Snapdragon 8cx does, a Snapdragon X does not. Two starts of Android with it that do "
                L"not finish turn it off again"),
#endif
        command(L"proxy [on|off]",
                L"Android follows the proxy Windows uses (off by default): while Windows uses an HTTP proxy (set by hand, "
                L"by a script or detected), Android's connections go through it; the status shows the proxy found now"),
        command(L"register",
                L"register this PC with Google Play: the background host copies the device ID and opens Google's page "
                L"(Android is started first when it has not handed the ID over yet); Google Play variant only"),
        command(L"refresh-google-play",
                L"have Android check in with Google at once, say until when Google allows the device ID, and clear the "
                L"cached verdict (exit code 1: not allowed); Google Play variant only"),

        heading(L"Android apps"),
        command(L"apps", L"the apps installed by the user: name, package, version code"),
        command(L"install-apk <file>",
                L"install or update an Android app from an .apk, .apks or .apkm (split APKs) or .xapk file (with its OBB "
                L"game data) through the background host: no developer mode, no adb; Android is started when it is not running"),
        command(L"apk-info <file>", L"what install-apk would install from that file: the app, its APKs and OBBs"),
        command(L"uninstall-apk <package> --yes", L"remove such an app (with its data)"),
        command(L"clear-data <package> --yes", L"clear an app's data, as Android's Settings > Apps > Storage does"),
        command(L"share [--package <package>] <file>...",
                L"hand files to an Android app as Android shares files (a menu of the apps without --package; Explorer: "
                L"Send to > Android app)"),
        command(L"share [--package <package>] --text <text>",
                L"the same with a link or other text; --clipboard instead of --text takes it from the Windows clipboard. An "
                L"app that takes no shared text but opens such links (YouTube) opens the link"),
        command(L"apps-in-windows [on|off]",
                L"Android apps in the Start menu and in Settings > Apps (on by default; off: they stay installed in Android "
                L"and in WSA-Next's apps panel)"),
        command(L"apps-folder [<name>|off]",
                L"keep the Start menu entries of Android apps in one Start menu folder (none by default; off: back in the "
                L"Start menu itself)"),
        command(L"web-links [on|off]",
                L"web links in Windows open in the Android apps that take them, such as YouTube (on by default, as in "
                L"Microsoft's WSA; off: they stay in your browser). Android is stopped for the change; needs an administrator"),

        heading(L"Files, drives and backups"),
        command(L"share-folders [on|off]",
                L"WSA's Share user folders: Android shows your Windows user folder as /sdcard/Windows (off by default; "
                L"from Android's next start)"),
        command(L"windows-folders [drives on|off | add <folder> | remove <folder>]",
                L"Windows drives and folders in Android while WSA runs: every local drive (off by default) at /sdcard/PC/C, "
                L"/sdcard/PC/D..., and the folders added at /sdcard/PC/<name>, with your rights but not an administrator's"),
        command(L"android-drive [on|unc|off]",
                L"Android's storage (/sdcard) as a drive (on) or \\\\127.0.0.1\\Android without a drive letter (unc) "
                L"while WSA runs (off by default, Windows 11 24H2 or later)"),
        command(L"backup <folder>",
                L"copy Android's data (apps, accounts, files) into a new folder there; WSA stops while its disks are copied "
                L"(administrator)"),
        command(L"restore <folder> --yes",
                L"put such a backup in place of Android's data; the replaced data stays in LocalCache\\WSA-Next data before "
                L"restore until the next restore (administrator)"),
        command(L"discard-previous --yes", L"delete that replaced data once the restored Android works"),
        command(L"data-size [<size> --yes]",
                L"the size of Android's data disk; with a size (\"256\" GB, \"1TB\"), make it that big. The file on the drive "
                L"grows only as Android stores more, and the disk cannot get smaller again. WSA stops for a moment and starts "
                L"again if it ran (administrator)"),
        command(L"compact",
                L"give back the space in Android's data disk that holds only zeros, nothing in Android changes. Little on a "
                L"disk WSA kept, a lot on one that lost its holes in a copy (Explorer, robocopy, a restore before 0.5.1). WSA "
                L"stops for it and starts again if it ran; Ctrl+C ends it early (administrator)"),
        command(L"data-folder [<folder>|default]",
                L"where Android's data is; with a folder, move it there (another drive too), leaving a link in its usual "
                L"place that WSA follows; default moves it back. WSA stops while it is copied and starts again if it ran "
                L"(administrator)"),

        heading(L"Devices"),
        command(L"bluetooth", L"give Android the PC's Bluetooth adapter until Ctrl+C (administrator)"),
        command(L"bluetooth --list-vms", L"what the Host Compute Service reports (diagnostics)"),
        command(L"nfc [on|off|--list-readers]", L"give Android the PC's NFC reader (off by default)"),
        command(L"nfc reader <auto|name>", L"select a PC/SC reader by its full name"),
        command(L"usb --list [--all]", L"the PC's USB devices and their ids (--all: also the blocked ones)"),
        command(L"usb --status", L"whether a USB device is in Android now"),
        command(L"usb --attach <id>", L"give Android that USB device (administrator)"),
        command(L"usb --detach", L"give it back to Windows (administrator)"),
        command(L"usb --switch-driver <id>",
                L"change a compatible USB driver explicitly; --restore-driver <id> puts the previous one back (administrator)"),
        command(L"hello", L"bridge Windows Hello (fingerprint/PIN) to Android until Ctrl+C (administrator)"),
        command(L"hello --check", L"check whether Windows Hello is configured for this Windows account"),
        command(L"hello --test", L"prompt Windows Hello right now to verify the reader/PIN"),
        command(L"hello remember [off|5|30|lock] [--yes]",
                L"let Android apps that ask for a fingerprint in without asking again for 5 or 30 minutes, or until Windows "
                L"is locked, after one Windows Hello confirmation (off by default; locking Windows always ends it; root "
                L"still asks every time)"),
        command(L"modem", L"the PC's modem as Android sees it: SIM, network, signal, SMS centre (diagnostics)"),
        command(L"keymapper [on|off]",
                L"keys and the mouse as fingers for games that have a key map (on by default; F12 in the game turns its key "
                L"map on and off)"),
        command(L"screenshot",
                L"a picture of the Android app in front, or of the topmost Android window, at Android's own resolution "
                L"without WSA's title bar: a PNG file in the screenshot folder"),
        command(L"screenshot-key [<key>|none|default]",
                L"the key that takes it while an Android window is in front, with the keymapper on or off (Ctrl+Shift+S by "
                L"default): a key alone or with Ctrl and Shift, named as in key maps (F11, Ctrl+P); the app does not get it"),
        command(L"screenshot-folder [<folder>|default]", L"where the screenshots go (Windows' Screenshots folder, Pictures\\Screenshots, by default)"),
        command(L"mute [on|off]", L"WSA's sound in Windows off or on again (alone: the other way round); Android's own volume stays"),
        command(L"mute-key [<key>|none|default]", L"the key that does it while an Android window is in front (Ctrl+Shift+M by default)"),

        heading(L"Root"),
        command(L"elevation [on|off]",
                L"root for Android apps: an app runs \"0 [command]\" (root is uid 0) and Windows Hello confirms every "
                L"request on this PC (off by default). Android restarts for it: it needs the debug mode"),
        command(L"elevation su on|off", L"also offer root apps the name they look for, su (a link to 0)"),
        command(L"elevation magisk on|off",
                L"root through the official Magisk instead (downloaded from topjohnwu's GitHub releases and checked): su "
                L"for the apps granted in Magisk, Zygisk, modules"),
        command(L"elevation kernelsu on|off",
                L"root through KernelSU-Next instead of Magisk (releases that list it): its kernel module is in the signed "
                L"images, its official manager comes from its GitHub release, checked; su for the apps granted in the "
                L"manager, modules"),

        heading(L"Graphics"),
        command(L"gles31 [on|off]",
                L"OpenGL ES 3.1 for Android apps (experimental, off by default; from Android's next start): OpenGL ES on "
                L"ANGLE's Vulkan backend"),
        command(L"vulkan-apps [on|off]",
                L"Vulkan for Android apps (experimental, off by default; from Android's next start), on WSA's own D3D12 path "
                L"(WSA's Vulkan driver option); for games and benchmarks: Chrome then draws through it too, and on "
                L"non-Intel GPUs its videos stay black. Without on or off it shows the setting, also a \"system default\" "
                L"driver that WSA Settings or another WSA build left, which closes WSA on Intel Arc; off removes that"),

        heading(L"Translations and Setup"),
        command(L"lng-export <file>", L"write the English strings (start of a translation)"),
        command(L"lng-check [file]", L"coverage and placeholder check of language files"),
        command(L"msi stop-hosts | msi uninstall <SID> [--all] | msi associations-changed",
                L"used by WSA-Next Setup: end the running copies of the installed WSA-Next.exe (asked first) and release the thumbnail handler; remove "
                L"WSA-Next as the user who removes Setup, without a second UAC prompt; tell Explorer the file types changed"),

        heading(L"Options"),
        command(L"--source <s>", L"local (http://localhost/wsa-next), mirror (kvc.pl), github, or the URL of a manifest.json"),
        command(L"--dir <folder>", std::format(L"install folder (default {})", Core::DefaultFolder().wstring())),
        command(L"--files-only", L"install: files only, do not touch the Windows registration"),
        command(L"--keep-downloads", L"install: keep the compressed downloads"),
        command(L"--older",
                L"install: go back to the source's release when it is older than the installed one (without it, an older "
                L"release is not installed)"),
        command(L"--nogapps", L"check/install: use the Google-free NoGApps variant (AOSP WebView) when the release offers it"),
        command(L"--google-play", L"check/install: switch back to the Google Play variant"),
        command(L"--yes",
                L"install: accept the questions (developer mode, Virtual Machine Platform, replacing WSA from the Microsoft "
                L"Store); uninstall: confirm"),
        command(L"--no-progress", L"no progress bar"),

        line(L"Exit codes: 0 ok, 1 failed, 2 usage, 3 unavailable, 4 canceled, 5 restart Windows to finish"),
    };
}

namespace {

// Greedy word wrap into lines of at most `width` characters; a longer word gets a line of its own.
std::vector<std::wstring_view> WrapWords(std::wstring_view text, std::size_t width) {
    std::vector<std::wstring_view> lines;
    std::size_t start = 0;
    while (true) {
        while (start < text.size() && text[start] == L' ') ++start;
        if (start >= text.size()) break;
        std::size_t end = start, next = start;
        while (true) {
            const std::size_t space = text.find(L' ', next);
            const std::size_t wordEnd = space == std::wstring_view::npos ? text.size() : space;
            if (wordEnd - start > width && end > start) break;  // the word goes to the next line
            end = wordEnd;
            if (space == std::wstring_view::npos || wordEnd - start > width) break;
            next = space + 1;
        }
        lines.push_back(text.substr(start, end - start));
        start = end;
    }
    return lines;
}

// A wrapped line justified to `width`: its spaces spread out, the left gaps taking the extra ones.
// A line of one word stays as it is.
std::wstring Justify(std::wstring_view line, std::size_t width) {
    std::vector<std::wstring_view> words;
    std::size_t letters = 0;
    for (std::size_t i = 0; i < line.size();) {
        const std::size_t end = std::min(line.find(L' ', i), line.size());
        if (end > i) {
            words.push_back(line.substr(i, end - i));
            letters += end - i;
        }
        i = end + 1;
    }
    if (words.size() < 2 || letters + words.size() - 1 >= width) return std::wstring(line);
    const std::size_t gaps = words.size() - 1, spaces = width - letters;
    std::wstring out;
    for (std::size_t i = 0; i < words.size(); ++i) {
        out.append(words[i]);
        if (i < gaps) out.append(spaces / gaps + (i < spaces % gaps ? 1 : 0), L' ');
    }
    return out;
}

}  // namespace

std::wstring HelpText(int width, bool color) {
    // The descriptions start at one column whatever the width; the last column of a console stays
    // empty, so the console never wraps a line on its own and breaks the indent.
    constexpr std::size_t kIndent = 2, kColumn = 28;
    const std::size_t columns = static_cast<std::size_t>(std::clamp(width, 40, 120)) - 1;
    const bool narrow = columns < 72;  // descriptions always below their command
    const std::size_t at = narrow ? kIndent + 4 : kColumn;
    const std::wstring_view reset = color ? L"\x1b[0m" : L"", bold = color ? L"\x1b[1m" : L"";
    const std::wstring_view name = color ? L"\x1b[38;2;61;220;132m" : L"";   // Android green, as in the GUI
    const std::wstring_view args = color ? L"\x1b[38;2;150;205;170m" : L"";  // the arguments, dimmer
    std::wstring out;
    for (const HelpRow& row : HelpRows()) {
        switch (row.kind) {
        case HelpRow::Kind::Title:
            out.append(bold).append(row.text).append(reset).append(L"\n");
            break;
        case HelpRow::Kind::Heading:
            out.append(L"\n").append(bold).append(row.text).append(L":").append(reset).append(L"\n");
            break;
        case HelpRow::Kind::Text:
            out.append(L"\n");
            for (std::wstring_view part : WrapWords(row.text, columns)) out.append(part).append(L"\n");
            break;
        case HelpRow::Kind::Command: {
            const std::size_t split = std::min(row.command.find(L' '), row.command.size());
            out.append(kIndent, L' ').append(name).append(row.command, 0, split);
            out.append(args).append(row.command, split).append(reset);
            // The description is justified, all but its last line.
            const std::vector<std::wstring_view> lines = WrapWords(row.text, columns - at);
            const auto shown = [&](std::size_t i) {
                return i + 1 < lines.size() ? Justify(lines[i], columns - at) : std::wstring(lines[i]);
            };
            std::size_t i = 0;
            const std::size_t used = kIndent + row.command.size();
            if (!narrow && used + 2 <= at && !lines.empty()) {  // room beside the command
                out.append(at - used, L' ').append(shown(0));
                i = 1;
            }
            out.append(L"\n");
            for (; i < lines.size(); ++i) out.append(at, L' ').append(shown(i)).append(L"\n");
            break;
        }
        }
    }
    return out;
}

namespace {

// --help on a console: laid out for its width, in colour. A file or a pipe gets 100 columns, plain.
void PrintHelp(Console& con) {
    const int columns = con.Columns();
    con.Out(HelpText(columns > 0 ? columns : 100, con.color()));
}

}  // namespace

// An Android app from an .apk, .apks, .apkm or .xapk file, through the background host (or, elevated,
// straight to Android).
int InstallApk(Console& con, const Args& args) {
    auto bundle = Apk::Bundle::Open(args.positional[0]);
    if (!bundle) {
        con.Status(Level::Error, bundle.error());
        return kFailed;
    }
    con.Line(std::format(L"{}  {}  {} ({})", bundle->label, bundle->package, bundle->versionName, bundle->versionCode));
    con.Line(std::format(L"{} APK file(s), {} expansion file(s), {}", bundle->ApkCount(), bundle->ObbCount(), FormatBytes(bundle->TotalBytes())));
    if (!IsElevated() && !Apk::HostListening()) {
        con.Status(Level::Error, Text::Get(IDS_APK_NO_HOST));
        return kUnavailable;
    }
    bool known = false;
    if (const auto installed = Apk::QueryInstalled(bundle->package, known)) {
        con.Line(Text::Format(IDS_APK_INSTALLED_VERSION, std::format(L"{} ({})", installed->name, installed->code)));
        if (bundle->versionCode < installed->code) {
            con.Status(Level::Error, Text::Get(IDS_APK_OLDER_TEXT));
            return kFailed;
        }
    }
    con.set_progress_enabled(!args.noProgress);
    bool bar = false;
    std::optional<Apk::Stage> last;
    auto result = Apk::Install(
        *bundle,
        [&](Apk::Stage stage, std::uint64_t done, std::uint64_t total) {
            if (stage == Apk::Stage::Sending && total) {
                con.Progress(L"Sending", static_cast<double>(done) / static_cast<double>(total), std::format(L"{} / {}", FormatBytes(done), FormatBytes(total)));
                bar = true;
            } else if (stage != last) {
                if (bar) con.EndProgress();
                bar = false;
                con.Status(Level::Info, Text::Get(stage == Apk::Stage::StartingAndroid ? IDS_APK_STARTING
                                                  : stage == Apk::Stage::Installing   ? IDS_APK_PM
                                                                                      : IDS_APK_CONNECTING));
            }
            last = stage;
        },
        {});
    if (bar) con.EndProgress();
    if (!result) {
        con.Status(Level::Error, result.error());
        return kFailed;
    }
    con.Status(Level::Success, Text::Format(IDS_APK_DONE, bundle->label));
    return kOk;
}

int Run(int argc, wchar_t** argv) {
    Console con;
    Text::Use(L"en");
    Args args;
    if (argc > 1 && IsHelp(argv[1])) {
        PrintHelp(con);
        return kOk;
    }
    if (auto error = Parse(std::span<wchar_t*>(argv + 1, static_cast<std::size_t>(argc - 1)), args)) {
        con.Err(*error + L"\n\n");
        PrintHelp(con);
        return kUsage;
    }
    // Package manager and WMI calls need COM (multithreaded: their async operations block).
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct ComExit {
        HRESULT hr;
        ~ComExit() { if (SUCCEEDED(hr)) CoUninitialize(); }
    } comExit{com};

    if (args.command == L"version") {
        con.Line(std::format(L"{} {}", Config::kAppTitle, Config::kAppVersion));
        return kOk;
    }
    if (args.command == L"status") return Status(con, args);
    if (args.command == L"check") return Check(con, args);
    if (args.command == L"install") return Install(con, args);
    if (args.command == L"uninstall") return Uninstall(con, args);
    if (args.command == L"bluetooth") return Bluetooth(con, args);
    if (args.command == L"nfc") return NfcCommand(con, args);
    if (args.command == L"usb") return UsbCommand(con, args);
#ifdef _DEBUG
    if (args.command == L"touch") return TouchTest(con, args);
#endif
    if (args.command == L"hello") return Hello(con, args);
    if (args.command == L"elevation") return Elevation(con, args);
    if (args.command == L"debug-mode") return DebugMode(con, args);
#if defined(_M_ARM64)
    if (args.command == L"arm32") return Arm32(con, args);
#endif
    if (args.command == L"native-mouse") {
        // keymap/Session.cpp
        if (args.positional.empty()) {
            con.Line(std::format(L"Mouse for games  {}", Host::NativeMouseEnabled() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"native-mouse: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetNativeMouse(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Get(value == L"on" ? IDS_LOG_NATIVE_MOUSE_ON : IDS_LOG_NATIVE_MOUSE_OFF));
        return kOk;
    }
    if (args.command == L"keep-camera") {
        // keymap/Session.cpp
        if (args.positional.empty()) {
            con.Line(std::format(L"Remember the camera  {}", Host::KeepCameraEnabled() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"keep-camera: on or off\n");
            return kUsage;
        }
        Host::SetKeepCamera(value == L"on");
        con.Status(Level::Success, Text::Get(value == L"on" ? IDS_LOG_KEEP_CAMERA_ON : IDS_LOG_KEEP_CAMERA_OFF));
        return kOk;
    }
    if (args.command == L"return-memory") {
        // host/MemoryReturn.h
        if (args.positional.empty()) {
            con.Line(std::format(L"Memory back to Windows  {}", Host::ReturnMemoryEnabled() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"return-memory: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetReturnMemory(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Get(value == L"on" ? IDS_LOG_RETURN_MEMORY_ON : IDS_LOG_RETURN_MEMORY_OFF));
        return kOk;
    }
    if (args.command == L"running") {
        if (args.positional.empty()) {
            con.Line(std::format(L"Running in the background  {}", RunningModeText()));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        for (const RunningMode& mode : kRunningModes) {
            if (value != mode.name) continue;
            if (auto r = Host::SetRunningMode(mode.mode); !r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            con.Status(Level::Success, mode.text);
            return kOk;
        }
        con.Err(L"running: always, ready or needed\n");
        return kUsage;
    }
    if (args.command == L"keep-running") {
        if (args.positional.empty()) {
            con.Line(std::format(L"Keep Android running in the background  {}", Host::KeepAndroidRunningEnabled() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"keep-running: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetKeepAndroidRunning(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"Android keeps running in the background until WSA is stopped, and WSA starts with Windows"
                                                  : L"WSA runs again as it did before (see running)");
        return kOk;
    }
    if (args.command == L"auto-stop") {
        // Stop WSA when the last Android window closes: the background host follows Android's windows.
        if (args.positional.empty()) {
            con.Line(std::format(L"Stop WSA with the last Android window  {}", Host::StopWithLastWindowEnabled() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"auto-stop: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetStopWithLastWindow(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"WSA stops when the last Android window closes (the background host follows them)"
                                                  : L"WSA stops on its own again (\"As needed\": after a while without activity)");
        return kOk;
    }
    if (args.command == L"keymapper") {
        if (args.positional.empty()) {
            con.Line(std::format(L"Keymapper for games  {}  (key maps: {})", Host::KeymapperEnabled() ? L"on" : L"off",
                                 Keymap::ProfileFolder().wstring()));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"keymapper: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetKeymapper(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"keys and the mouse play games that have a key map" : L"the keymapper is off");
        return kOk;
    }
    if (args.command == L"screenshot-key" || args.command == L"mute-key") {
        // D#216: keymap/Shortcuts.h.
        const bool shot = args.command == L"screenshot-key";
        const auto current = [shot] { return shot ? Host::ScreenshotKey() : Host::MuteKey(); };
        if (args.positional.empty()) {
            con.Line(std::format(L"{}  {}", shot ? L"Screenshot key" : L"Mute key", current().empty() ? L"none" : current()));
            return kOk;
        }
        if (args.positional.size() != 1) {
            con.Err(std::format(L"{}: one key (Ctrl+Shift+S, F11), none or default\n", args.command));
            return kUsage;
        }
        std::wstring key = args.positional[0];
        if (const std::wstring word = Lower(key); word == L"none" || word == L"off") key.clear();
        else if (word == L"default") key = shot ? Host::kDefaultScreenshotKey : Host::kDefaultMuteKey;
        if (auto r = shot ? Host::SetScreenshotKey(key) : Host::SetMuteKey(key); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        const std::wstring now = current();
        if (now.empty()) con.Status(Level::Success, shot ? L"no screenshot key" : L"no mute key");
        else con.Status(Level::Success, std::format(L"{} {} while an Android window is in front", now,
                                                    shot ? L"saves a screenshot of the app" : L"turns WSA's sound off and on"));
        return kOk;
    }
    if (args.command == L"screenshot-folder") {
        if (args.positional.size() > 1) {
            con.Err(L"screenshot-folder: one folder, or default\n");
            return kUsage;
        }
        if (!args.positional.empty()) {
            const std::wstring folder = Lower(args.positional[0]) == L"default" ? std::wstring() : args.positional[0];
            if (auto r = Host::SetScreenshotFolder(folder); !r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
        }
        con.Line(std::format(L"Screenshots go to  {}", Host::ScreenshotFolder()));
        return kOk;
    }
    if (args.command == L"screenshot") {
        if (!args.positional.empty()) {
            con.Err(L"screenshot: no arguments (screenshot-folder sets where it goes)\n");
            return kUsage;
        }
        const auto game = Keymap::TopAndroidWindow();
        if (!game) {
            con.Status(Level::Error, Text::Get(IDS_SCREENSHOT_NO_WINDOW));
            return kFailed;
        }
        const auto saved = Keymap::SaveScreenshot(*game, Host::ScreenshotFolder());
        if (!saved) {
            con.Status(Level::Error, saved.error());
            return kFailed;
        }
        con.Status(Level::Success, saved->wstring());
        return kOk;
    }
    if (args.command == L"mute") {
        std::optional<bool> muted;
        if (!args.positional.empty()) {
            const std::wstring value = Lower(args.positional[0]);
            if (args.positional.size() != 1 || (value != L"on" && value != L"off")) {
                con.Err(L"mute: on, off, or nothing to turn it the other way\n");
                return kUsage;
            }
            muted = value == L"on";
        }
        const auto now = Keymap::SetWsaMuted(muted);
        if (!now) {
            con.Status(Level::Error, now.error());
            return kFailed;
        }
        con.Status(Level::Success, *now ? L"WSA is muted" : L"WSA's sound is on");
        return kOk;
    }
    if (args.command == L"proxy") {
        // D#112: Android follows the proxy Windows uses (proxy/ProxyBridge.h).
        if (args.positional.empty()) {
            const std::wstring now = Proxy::Describe(Proxy::WindowsProxy());
            con.Line(std::format(L"Android uses the Windows proxy  {}", Host::AndroidProxyEnabled() ? L"on" : L"off"));
            con.Line(std::format(L"Windows proxy now               {}", now.empty() ? L"none (direct)" : now));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"proxy: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetAndroidProxy(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"Android follows the proxy Windows uses" : L"Android connects directly again");
        return kOk;
    }
    if (args.command == L"android-drive") {
        using Mode = Host::AndroidDriveMode;
        if (args.positional.empty()) {
            const auto mode = Host::GetAndroidDriveMode();
            const std::wstring path = Host::AndroidDrivePath();
            con.Line(std::format(L"Android's storage in Windows  {}{}", mode == Mode::Unc ? L"unc" : mode == Mode::Letter ? L"on" : L"off",
                                 path.empty() ? std::wstring() : L"  (" + path + L")"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (args.positional.size() != 1 || (value != L"on" && value != L"unc" && value != L"off")) {
            con.Err(L"android-drive: on, unc or off\n");
            return kUsage;
        }
        const auto mode = value == L"unc" ? Mode::Unc : value == L"on" ? Mode::Letter : Mode::Off;
        if (mode != Mode::Off && !Host::AndroidDriveSupported()) {
            con.Status(Level::Error, L"Sharing Android's storage needs Windows 11 24H2 or later (SMB on a port of its own)");
            return kFailed;
        }
        const std::wstring before = mode == Host::GetAndroidDriveMode() ? std::wstring() : Host::AndroidDrivePath();
        if (auto r = Host::SetAndroidDrive(mode); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        if (!Host::AndroidDriveTaken(mode, before)) {
            con.Status(Level::Error, Text::Get(IDS_ERR_DRIVE_IN_USE));
            return kFailed;
        }
        con.Status(Level::Success, mode == Mode::Unc ? L"Android's storage is at \\\\127.0.0.1\\Android while WSA runs"
                                  : mode == Mode::Letter ? L"Android's storage is a drive in Windows while WSA runs"
                                                         : L"Android's drive is off");
        return kOk;
    }
    if (args.command == L"windows-folders") {
        // The other direction of #90: Windows drives and folders in Android (host/Folders.h).
        const std::wstring action = args.positional.empty() ? std::wstring() : Lower(args.positional[0]);
        if (action.empty()) {
            con.Line(std::format(L"Windows drives in Android  {}", Host::WindowsDrivesEnabled() ? L"on" : L"off"));
            for (const Host::WindowsShare& share : Host::WindowsShares())
                con.Line(std::format(L"  /sdcard/PC/{}  =  {}", share.name, share.path));
            return kOk;
        }
        Result<> r;
        std::wstring done;
        const std::wstring value = args.positional.size() == 2 ? Lower(args.positional[1]) : std::wstring();
        if (action == L"drives" && (value == L"on" || value == L"off")) {
            r = Host::SetWindowsDrives(value == L"on");
            done = value == L"on" ? L"the PC's drives are in Android at /sdcard/PC while WSA runs" : L"the PC's drives are no longer in Android";
        } else if (action == L"add" && args.positional.size() == 2) {
            r = Host::AddWindowsFolder(args.positional[1]);
            done = args.positional[1] + L" is in Android at /sdcard/PC while WSA runs";
        } else if (action == L"remove" && args.positional.size() == 2) {
            r = Host::RemoveWindowsFolder(args.positional[1]);
            done = args.positional[1] + L" is no longer in Android";
        } else {
            con.Err(L"windows-folders: drives on|off, add <folder> or remove <folder>\n");
            return kUsage;
        }
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, done);
        return kOk;
    }
    if (args.command == L"apps-in-windows") {
        // #51: Android apps in the Start menu and Settings > Apps, or kept out by the background host.
        if (args.positional.empty()) {
            con.Line(std::format(L"Android apps in the Start menu and Settings  {}", Host::AppsInWindowsEnabled() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"apps-in-windows: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetAppsInWindows(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"Android apps are in the Start menu and Settings again"
                                                  : L"Android apps stay out of the Start menu and Settings (still installed in Android, "
                                                    L"and in WSA-Next's apps panel)");
        return kOk;
    }
    if (args.command == L"apps-folder") {
        // #53: the Start menu entries of Android apps in a folder of their own.
        if (args.positional.empty()) {
            const std::wstring name = Host::AppsFolder();
            con.Line(std::format(L"Start menu folder of Android apps  {}", name.empty() ? std::wstring(L"none") : name));
            return kOk;
        }
        std::wstring name;  // a name with spaces may come quoted or as several words
        for (const auto& word : args.positional) name += (name.empty() ? L"" : L" ") + word;
        if (Lower(name) == L"off") name.clear();
        if (auto r = Host::SetAppsFolder(name); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, name.empty() ? std::wstring(L"the Start menu entries of Android apps are in the Start menu itself again")
                                                : std::format(L"the Start menu entries of Android apps go to the folder \"{}\"", name));
        return kOk;
    }
    if (args.command == L"share-folders") {
        if (args.positional.empty()) {
            con.Line(std::format(L"Share user folders  {}", Install::UserFolderSharing() ? L"on (Android shows them as /sdcard/Windows)" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"share-folders: on or off\n");
            return kUsage;
        }
        if (auto r = Install::SetUserFolderSharing(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"Windows user folders are shared with Android from its next start (\"stop\" restarts it now)"
                                                  : L"Windows user folders are no longer shared from Android's next start (\"stop\" restarts it now)");
        return kOk;
    }
    if (args.command == L"discard-previous") {
        const std::uint64_t bytes = Core::Backup::PreviousBytes();
        if (bytes == 0) {
            con.Status(Level::Info, L"no data from before a restore is kept");
            return kOk;
        }
        if (!args.yes) {
            con.Status(Level::Error, std::format(L"{} from before the last restore is kept in {}: add --yes to delete it", FormatBytes(bytes),
                                                 (Core::Backup::DataFolder() / Core::Backup::kPreviousFolder).wstring()));
            return kUsage;
        }
        if (auto r = Core::Backup::DiscardPrevious(); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Format(IDS_LOG_DISCARDED, FormatBytes(bytes)));
        return kOk;
    }
    if (args.command == L"data-size") {
        if (args.positional.empty()) {
            con.Line(std::format(L"Android data disk: {}", DataDiskText()));
            return kOk;
        }
        const std::uint64_t bytes = ParseDiskSize(args.positional[0]);
        const auto disk = Core::DataSize::Current();
        if (bytes == 0) {
            con.Err(std::format(L"{} is not a size: give it in GB (\"256\") or TB (\"1TB\")\n", args.positional[0]));
            return kUsage;
        }
        if (!disk) {
            con.Status(Level::Error, Text::Get(IDS_DATA_SIZE_NO_DISK));
            return kFailed;
        }
        if (bytes <= disk->size || bytes > Core::DataSize::kMaxBytes) {
            con.Status(Level::Error, bytes > Core::DataSize::kMaxBytes ? Text::Format(IDS_DATA_SIZE_LIMIT, Core::DataSize::SizeText(Core::DataSize::kMaxBytes))
                                                                       : Text::Format(IDS_DATA_SIZE_NOT_BIGGER, Core::DataSize::SizeText(disk->size)));
            return kUsage;
        }
        if (!IsElevated()) {
            con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
            return kUnavailable;
        }
        const auto package = Install::FindWsa();
        const auto release = package ? Core::Release::Installed(package->location) : std::nullopt;
        if (!args.yes) {
            con.Status(Level::Error, std::format(L"Android's data disk would grow from {} to {}, and it cannot get smaller again: add --yes to do it",
                                                 Core::DataSize::SizeText(disk->size), Core::DataSize::SizeText(bytes)));
            return kUsage;
        }
        con.Line(Text::Get(IDS_LOG_DATA_SIZE_START));
        if (auto r = Core::DataSize::Grow(bytes); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Format(IDS_LOG_DATA_SIZE_DONE, Core::DataSize::SizeText(bytes)));
        if (!release || !release->growsData) con.Status(Level::Warning, Text::Get(IDS_DATA_SIZE_OLD_ANDROID));
        return kOk;
    }
    if (args.command == L"compact") {
        if (!IsElevated()) {
            con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
            return kUnavailable;
        }
        con.set_progress_enabled(!args.noProgress);
        const auto progress = [&](const Core::Progress& p) {
            if (p.total) con.Progress(p.phase, static_cast<double>(p.done) / static_cast<double>(p.total), std::format(L"{} / {}", FormatBytes(p.done), FormatBytes(p.total)));
        };
        con.Line(Text::Get(IDS_LOG_COMPACT_START));
        const CopyCancel cancel;
        auto r = Core::DataSize::Compact(progress, cancel.token());
        con.EndProgress();
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Format(IDS_LOG_COMPACT_DONE, FormatBytes(r->after), FormatBytes(r->before > r->after ? r->before - r->after : 0)));
        return kOk;
    }
    if (args.command == L"data-folder") {
        if (args.positional.empty()) {
            con.Line(std::format(L"Android data: {}", DataPlaceText()));
            return kOk;
        }
        if (!IsElevated()) {
            con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
            return kUnavailable;
        }
        const bool back = Lower(args.positional[0]) == L"default";
        std::error_code ec;
        const fs::path to = back ? fs::path() : Core::DataMove::Destination(fs::absolute(args.positional[0], ec));
        if (!back) con.Line(std::format(L"Moving Android's data to {}", to.wstring()));
        con.set_progress_enabled(!args.noProgress);
        const auto progress = [&](const Core::Progress& p) {
            if (p.total) con.Progress(p.phase, static_cast<double>(p.done) / static_cast<double>(p.total), std::format(L"{} / {}", FormatBytes(p.done), FormatBytes(p.total)));
        };
        const CopyCancel cancel;
        auto r = Core::DataMove::Move(to, progress, cancel.token());
        con.EndProgress();
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Format(back ? IDS_LOG_DATA_BACK_DONE : IDS_LOG_MOVE_DATA_DONE, r->folder.wstring()));
        if (!r->leftover.empty()) con.Status(Level::Warning, r->leftover);
        return kOk;
    }
    if (args.command == L"backup" || args.command == L"restore") {
        const bool restore = args.command == L"restore";
        if (args.positional.size() != 1) {
            con.Err(std::format(L"{} needs a folder\n", args.command));
            return kUsage;
        }
        if (!IsElevated()) {
            con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
            return kUnavailable;
        }
        if (restore) {
            const auto info = Core::Backup::Read(args.positional[0]);
            if (!info) {
                con.Status(Level::Error, Text::Format(IDS_BACKUP_NOT_ONE, args.positional[0]));
                return kFailed;
            }
            con.Line(std::format(L"Backup of {} (Android {}, {})", info->created, info->release, FormatBytes(info->bytes)));
            if (!args.yes) {
                con.Status(Level::Error, L"restoring replaces Android's data: add --yes to confirm");
                return kUsage;
            }
        }
        con.set_progress_enabled(!args.noProgress);
        const auto progress = [&](const Core::Progress& p) {
            if (p.total) con.Progress(p.phase, static_cast<double>(p.done) / static_cast<double>(p.total), std::format(L"{} / {}", FormatBytes(p.done), FormatBytes(p.total)));
        };
        if (restore) {
            const CopyCancel cancel;
            auto r = Core::Backup::Restore(args.positional[0], progress, cancel.token());
            con.EndProgress();
            if (!r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            con.Status(Level::Success, Text::Format(IDS_LOG_RESTORE_DONE, (Core::Backup::DataFolder() / Core::Backup::kPreviousFolder).wstring()));
            return kOk;
        }
        const Core::InstalledState state = Core::ReadState(FolderOf(args));
        const CopyCancel cancel;
        auto r = Core::Backup::Save(args.positional[0], state.version, progress, cancel.token());
        con.EndProgress();
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        const auto info = Core::Backup::Read(*r);
        con.Status(Level::Success, Text::Format(IDS_LOG_BACKUP_DONE, r->wstring(), FormatBytes(info ? info->bytes : 0)));
        return kOk;
    }
    if (args.command == L"developer-mode") {
        // WSA's developer mode (adb at 127.0.0.1:58526): shown, switched without restarting Android
        // (the setting, applied to a running Android at once, adb relayed by the background host), or
        // WSA Settings' developer page opened (WSA's own switch, on the same setting).
        if (args.positional.empty()) {
            con.Line(std::format(L"Developer mode (adb {}): {}", Install::kAdbAddress, Install::DeveloperMode() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value == L"settings") {
            if (auto r = Install::OpenWsaDeveloperSettings(); !r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            return kOk;
        }
        if (value != L"on" && value != L"off") {
            con.Err(L"developer-mode takes on, off or settings\n");
            return kUsage;
        }
        const bool enable = value == L"on";
        const auto r = Host::SetDeveloperMode(enable);
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, enable ? Text::Format(IDS_LOG_DEV_MODE_ON, Install::kAdbAddress) : Text::Get(IDS_LOG_DEV_MODE_OFF));
        if (!*r && Guest::FindWsaVm()) con.Line(L"Android takes it at its next start (it is still starting, or its release predates the switch).");
        return kOk;
    }
    if (args.command == L"memory") {
        // WSA's VM memory: shown, or set in GB ("default": WSA's own choice).
        if (args.positional.empty()) {
            const std::uint64_t bytes = Install::VmMemory();
            con.Line(std::format(L"Memory for Android: {}", bytes ? FormatBytes(bytes) : std::wstring(L"WSA's default")));
            return kOk;
        }
        const std::wstring value = args.positional[0];
        std::uint64_t bytes = 0;
        if (value != L"default") {
            wchar_t* end = nullptr;
            const unsigned long long gb = std::wcstoull(value.c_str(), &end, 10);
            MEMORYSTATUSEX status{sizeof status};
            if (!end || *end || gb < 2 || !GlobalMemoryStatusEx(&status) || (gb << 30) + (4ULL << 30) > status.ullTotalPhys) {
                con.Err(L"memory takes \"default\" or a size in GB that leaves Windows 4 GB\n");
                return kUsage;
            }
            bytes = gb << 30;
        }
        if (auto r = Install::SetVmMemory(bytes); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, bytes ? Text::Format(IDS_LOG_MEMORY, FormatBytes(bytes)) : Text::Get(IDS_LOG_MEMORY_DEFAULT));
        return kOk;
    }
    if (args.command == L"web-links") {
        const auto package = Install::FindWsa();
        if (!package) {
            con.Status(Level::Error, L"WSA is not installed");
            return kFailed;
        }
        const auto show = [&] { con.Line(std::format(L"Web links in Windows  {}", Install::WebLinks(package->location) ? L"on (Android apps)" : L"off (your browser)")); };
        if (args.positional.empty()) {
            show();
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"web-links: on or off\n");
            return kUsage;
        }
        if (!IsElevated()) {
            con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
            return kUnavailable;
        }
        if (auto r = Install::SetWebLinks(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Get(value == L"on" ? IDS_LOG_WEB_LINKS_ON : IDS_LOG_WEB_LINKS_OFF));
        return kOk;
    }
    if (args.command == L"auto-update") {
        // Updates that install themselves (host/AutoUpdate.h): shown, or switched.
        if (args.positional.empty()) {
            con.Line(std::format(L"Updates  {}", UpdatesText()));
            const Core::Update::Pending pending = Core::Update::Available(Core::Update::SavedFolder());
            if (!pending.app.empty()) con.Line(std::format(L"Waiting  WSA-Next {}", pending.app));
            if (!pending.release.empty()) con.Line(std::format(L"Waiting  Android {}", pending.release));
            if (const std::wstring error = Host::AutoUpdate::LastError(); !error.empty() && pending.Any()) con.Line(std::format(L"Failed   {}", error));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"auto-update: on or off\n");
            return kUsage;
        }
        const bool on = value == L"on";
        if (on && !CanElevate() && !IsElevated()) {
            con.Status(Level::Error, L"only an administrator's background host can install updates");
            return kUnavailable;
        }
        Core::Update::SetAutomaticInstall(on);
        if (on)
            if (auto r = Host::Start(); !r) con.Status(Level::Warning, r.error());
        con.Status(Level::Success, Text::Get(on ? IDS_LOG_UPDATE_INSTALL_ON : IDS_LOG_UPDATE_INSTALL_OFF));
        return kOk;
    }
    if (args.command == L"gles31" || args.command == L"vulkan-apps") {
        // OpenGL ES 3.1 / Vulkan for Android apps (experimental): shown, or switched from Android's
        // next start ("stop" restarts it now; the window restarts a running Android itself).
        const bool gles = args.command == L"gles31";
        if (args.positional.empty()) {
            if (gles) con.Line(std::format(L"OpenGL ES  {}", Install::Gles31() ? L"3.1 (experimental)" : L"3.0"));
            else con.Line(std::format(L"Vulkan for apps  {}", VulkanText()));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(std::format(L"{}: on or off\n", args.command));
            return kUsage;
        }
        const bool on = value == L"on";
        if (auto r = gles ? Install::SetGles31(on) : Install::SetVulkanForApps(on); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Get(gles ? (on ? IDS_LOG_GLES31_ON : IDS_LOG_GLES31_OFF)
                                                  : (on ? IDS_LOG_VULKAN_APPS_ON : IDS_LOG_VULKAN_APPS_OFF)));
        if (Guest::FindWsaVm()) con.Line(L"Android is running: \"stop\" restarts it now.");
        return kOk;
    }
    if (args.command == L"apps") {
        if (!IsElevated() && !Apk::HostListening()) {
            con.Status(Level::Error, Text::Get(IDS_APK_NO_HOST));
            return kUnavailable;
        }
        auto apps = Apk::ListApps({});
        if (!apps) {
            con.Status(Level::Error, apps.error());
            return kFailed;
        }
        for (const Apk::AppEntry& app : *apps)
            con.Line(std::format(L"{:<32} {:<48} {}", app.label.empty() ? L"-" : app.label, app.package, app.versionCode));
        con.Line(std::format(L"{} app(s) installed by the user", apps->size()));
        // Android runs now: the Start menu and "Installed apps" lose what WsaClient left of removed apps (#40).
        auto launcher = Apk::LauncherApps();
        Apk::ReconcileLauncherApps(launcher, {});
        return kOk;
    }
    if (args.command == L"uninstall-apk" || args.command == L"clear-data") {
        const bool clear = args.command == L"clear-data";
        if (args.positional.size() != 1) {
            con.Err(std::format(L"{} needs a package name (see: apps)\n", args.command));
            return kUsage;
        }
        if (!args.yes) {
            con.Status(Level::Error, std::format(L"{} {}: add --yes to confirm", clear ? L"clearing the data of" : L"removing", args.positional[0]));
            return kUsage;
        }
        if (!IsElevated() && !Apk::HostListening()) {
            con.Status(Level::Error, Text::Get(IDS_APK_NO_HOST));
            return kUnavailable;
        }
        auto r = clear ? Apk::ClearAppData(args.positional[0], {}) : Apk::UninstallApp(args.positional[0], {});
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, std::format(L"{}: {}", args.positional[0], *r));
        return kOk;
    }
    if (args.command == L"apk-info") {
        if (args.positional.size() != 1) {
            con.Err(L"apk-info needs an .apk, .apks, .apkm or .xapk file\n");
            return kUsage;
        }
        auto bundle = Apk::Bundle::Open(args.positional[0]);
        if (!bundle) {
            con.Status(Level::Error, bundle.error());
            return kFailed;
        }
        con.Line(std::format(L"Name      {}\nPackage   {}\nVersion   {} ({})", bundle->label, bundle->package, bundle->versionName, bundle->versionCode));
        for (const Apk::Part& part : bundle->parts)
            con.Line(std::format(L"  {:<40} {:>12}  {}", part.name, FormatBytes(part.size), part.entry.empty() ? L"(the file)" : FromUtf8(part.entry)));
        return kOk;
    }
    if (args.command == L"install-apk") {
        if (args.positional.size() != 1) {
            con.Err(L"install-apk needs an .apk, .apks, .apkm or .xapk file\n");
            return kUsage;
        }
        return InstallApk(con, args);
    }
    if (args.command == L"modem") return ModemCheck(con);
    if (args.command == L"verify") {
        // The background host's check, run here: the WSA package folder (or the given one).
        fs::path folder;
        if (!args.positional.empty()) folder = args.positional[0];
        else if (const auto package = Install::FindWsa()) folder = package->location;
        using Core::Release::State;
        const State state = Core::Release::VerifyInstalled(folder, {});
        con.Line(std::format(L"Folder  {}", folder.empty() ? std::wstring(L"(WSA not installed)") : folder.wstring()));
        switch (state) {
        case State::Official: con.Status(Level::Success, L"official WSA-Next release, unchanged"); return kOk;
        case State::Modified: con.Status(Level::Error, L"official release, but its Android files were changed after installing"); return kFailed;
        case State::Missing: con.Status(Level::Error, L"WSA is not installed"); return kUnavailable;
        default: con.Status(Level::Error, L"not an official WSA-Next release (no valid publisher signature)"); return kFailed;
        }
    }
    if (args.command == L"stop") {  // a standard user too: Android is asked, the registry tells the end (#231)
        switch (Install::Stop()) {
        case Guest::VmStop::ShutDown: con.Status(Level::Success, Text::Get(IDS_STATUS_WSA_STOPPED)); return kOk;
        case Guest::VmStop::Terminated: con.Status(Level::Warning, Text::Get(IDS_STATUS_WSA_TERMINATED)); return kOk;
        case Guest::VmStop::NotRunning: con.Status(Level::Info, Text::Get(IDS_STATUS_WSA_NOT_RUNNING)); return kOk;
        case Guest::VmStop::Failed: break;
        }
        con.Status(Level::Error, Text::Get(IDS_STATUS_WSA_STOP_FAILED));
        return kFailed;
    }
    if (args.command == L"share") {  // with files, main.cpp runs it without a console (gui/ShareMenu.h)
        con.Err(L"share needs files or text: share [--package <package>] <file>... | --text <text> | --clipboard\n");
        return kUsage;
    }
    if (args.command == L"launch-app") {
        if (args.positional.empty()) {
            con.Line(std::format(L"Launch button             {}", LaunchButtonText()));
            return kOk;
        }
        const std::wstring& value = args.positional[0];
        if (Lower(value) == L"default") {
            Install::SetLaunchButtonApp({});
            con.Status(Level::Success, L"launch and the Launch button start Android as before (the Play Store, or Android's Settings)");
            return kOk;
        }
        if (!Install::AndroidPackageName(value)) {
            con.Err(L"launch-app: a package name (see apps, or the apps panel) or default\n");
            return kUsage;
        }
        if (!Install::AndroidAppListed(value)) {
            con.Status(Level::Error, std::format(L"WSA has no app {} to open (not installed, or an app without a launcher entry)", value));
            return kFailed;
        }
        Install::SetLaunchButtonApp(value);
        con.Status(Level::Success, std::format(L"launch and the Launch button open {} now", value));
        return kOk;
    }
    if (args.command == L"launch") {
        const bool running = Guest::FindWsaVm().has_value();
        if (!running)
            for (const std::wstring& warning : Install::NetworkWarnings()) con.Status(Level::Warning, warning);
        KernelHandle client;
        auto failed = [&](const std::wstring& error) {
            con.Status(Level::Error, error);
            for (const std::wstring& detail : Install::StartupDiagnostics()) con.Status(Level::Warning, detail);
            return kFailed;
        };
        const auto log = [&](std::wstring text) { con.Status(Level::Info, text); };
        if (const auto wsa = Install::FindWsa(); wsa && Install::ProxyCopyRepairable(*wsa))
            if (auto r = Install::RestoreCapabilities(log); !r) con.Status(Level::Warning, r.error());
        if (auto r = Install::LaunchAndroid(log, &client); !r) return failed(r.error());
        // A cold start: WsaClient may end again before Android runs, about a second in (#46) or a few
        // (#36). The wait ends with the process; one that lives past it is starting Android.
        Install::ClientWatch watch{std::move(client)};
        for (const ULONGLONG until = GetTickCount64() + 8000; !running && watch.process;) {
            const ULONGLONG now = GetTickCount64();
            if (WaitForSingleObject(watch.process.get(), now < until ? static_cast<DWORD>(until - now) : 0) != WAIT_OBJECT_0) break;
            if (const std::wstring ended = Install::ClientEnded(watch); !ended.empty()) return failed(ended);
        }
        return kOk;
    }
    if (args.command == L"settings") {
        if (auto r = Install::LaunchAndroidSettings(); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        return kOk;
    }
    if (args.command == L"files") {
        if (auto r = Install::LaunchAndroidFiles(); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        return kOk;
    }
    if ((args.command == L"refresh-google-play" || args.command == L"register") && args.positional.empty() &&
        Core::ReadState(FolderOf(args)).noGapps) {
        con.Status(Level::Error, Text::Get(IDS_NOGAPPS_NO_GOOGLE_PLAY));  // Android would never hand a device ID over
        return kFailed;
    }
    if (args.command == L"refresh-google-play") {
        if (!args.positional.empty()) return kUsage;
        const auto result = Apk::RefreshGooglePlay({});
        if (!result) {
            con.Status(Level::Error, result.error());
            return kFailed;
        }
        // Google's answer at the check-in (#148): none from an older release.
        if (result->id.empty() || (result->allowed && result->until == 0)) {
            con.Status(Level::Success, Text::Get(IDS_STATUS_GOOGLE_PLAY_REFRESHED));
            return kOk;
        }
        if (!result->allowed) {
            con.Status(Level::Warning, Text::Get(IDS_STATUS_GOOGLE_REFUSED));
            con.Line(L"Register the device ID with Google: WSA-Next.exe register");
            return kFailed;
        }
        const bool soon = GooglePlayEndsSoon({GooglePlayState::Allowed, result->until});
        con.Status(soon ? Level::Warning : Level::Success,
                   Text::Format(soon ? IDS_STATUS_GOOGLE_SHORT : IDS_STATUS_GOOGLE_ALLOWED, LocalTimeText(result->until, false)));
        return kOk;
    }
    if (args.command == L"register") {
        if (!RequestHostRegistration()) {
            con.Status(Level::Error, Text::Get(IDS_STATUS_REGISTER_NOHOST));
            return kFailed;
        }
        if (Settings::ReadDword(kGooglePlayIdKnownSetting, 0) != 0) {
            con.Status(Level::Success, Text::Get(IDS_STATUS_REGISTER));
            return kOk;
        }
        con.Status(Level::Info, Text::Get(IDS_STATUS_REGISTER_WAIT));
        if (auto r = Install::LaunchAndroid(); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        return kOk;
    }
    if (args.command == L"lng-export") {
        if (args.positional.size() != 1) {
            con.Err(L"lng-export needs a file name\n");
            return kUsage;
        }
        return Text::ExportTemplate(args.positional[0]) ? kOk : kFailed;
    }
    if (args.command == L"lng-check") {
        const auto reports = Text::Check(args.positional.empty() ? std::wstring() : args.positional[0]);
        int worst = kOk;
        for (const auto& r : reports) {
            con.Line(std::format(L"{} ({}): {}% translated, {} missing, {} unknown, {} broken placeholders", r.file, r.language.name,
                                 r.language.Coverage(), r.missing.size(), r.unknown.size(), r.placeholders.size()));
            if (!r.placeholders.empty() || !r.unknown.empty()) worst = kFailed;
        }
        return worst;
    }
    con.Err(std::format(L"unknown command {}\n\n", args.command));
    PrintHelp(con);
    return kUsage;
}

}  // namespace WN::Cli
