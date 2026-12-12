// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <newdev.h>
#include <setupapi.h>
#include "usb/DriverBinding.h"
#include "support/Handle.h"
#include "support/Text.h"
#include <algorithm>
#include <array>
#include <span>

#pragma comment(lib, "newdev.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")

namespace WN::Usb {
namespace {

constexpr wchar_t kBackup[] = L"Software\\KVC\\WSA-Next\\UsbDrivers\\";

bool Equal(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

std::wstring Slot(const Device& device) {
    Device physical{};
    physical.instance = device.instance;
    return kBackup + PublicId(physical);
}

std::wstring Read(HKEY key, const wchar_t* name) {
    DWORD size = 0;
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS ||
        size < sizeof(wchar_t) || size > 4096) return {};
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS) return {};
    value.resize(wcslen(value.c_str()));
    return value;
}

bool Write(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                          static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

std::wstring Property(DEVINST node, const DEVPROPKEY& property) {
    std::array<wchar_t, 512> value{};
    ULONG size = sizeof value;
    DEVPROPTYPE type = 0;
    return CM_Get_DevNode_PropertyW(node, &property, &type, reinterpret_cast<BYTE*>(value.data()),
                                   &size, 0) == CR_SUCCESS && type == DEVPROP_TYPE_STRING && value.back() == 0
         ? std::wstring(value.data()) : std::wstring();
}

struct Binding {
    std::wstring instance, inf, section, service;
    explicit operator bool() const { return !instance.empty() && !inf.empty() && !section.empty() && !service.empty(); }
};

Binding Backup(const Device& device) {
    HKEY key = nullptr;
    if (device.instance.empty() || RegOpenKeyExW(HKEY_LOCAL_MACHINE, Slot(device).c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return {};
    ScopeExit close([&] { RegCloseKey(key); });
    Binding saved{Read(key, L"Instance"), Read(key, L"Inf"), Read(key, L"Section"), Read(key, L"Service")};
    return Equal(saved.instance, device.instance) ? std::move(saved) : Binding{};
}

bool Save(const Device& device, const Binding& binding) {
    HKEY key = nullptr;
    DWORD disposition = 0;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, Slot(device).c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE,
                        nullptr, &key, &disposition) != ERROR_SUCCESS) return false;
    ScopeExit close([&] { RegCloseKey(key); });
    if (disposition != REG_CREATED_NEW_KEY) return false;  // never overwrite an original binding
    // Write Instance last. An incomplete record cannot be used to bind a device.
    if (Write(key, L"Inf", binding.inf) && Write(key, L"Section", binding.section) &&
        Write(key, L"Service", binding.service) && Write(key, L"Instance", binding.instance) &&
        RegFlushKey(key) == ERROR_SUCCESS) return true;
    // Remove the incomplete record, or the next switch would refuse this device for good.
    RegDeleteKeyW(HKEY_LOCAL_MACHINE, Slot(device).c_str());
    return false;
}

std::wstring InfName(const wchar_t* path) {
    const wchar_t* slash = wcsrchr(path, L'\\');
    return slash ? slash + 1 : path;
}

// Only the driver candidates that SetupAPI itself considers compatible are eligible. In particular
// the inbox winusb.inf normally needs a WINUSB compatible ID. Never synthesize one, force an
// incompatible driver, or add a new package. Preserve the existing package in the driver store.
std::optional<SP_DRVINFO_DATA_W> Candidate(HDEVINFO set, SP_DEVINFO_DATA& device, const Binding& binding, bool restore) {
    if (!SetupDiBuildDriverInfoList(set, &device, SPDIT_COMPATDRIVER)) return std::nullopt;
    for (DWORD i = 0;; ++i) {
        SP_DRVINFO_DATA_W info{sizeof info};
        if (!SetupDiEnumDriverInfoW(set, &device, SPDIT_COMPATDRIVER, i, &info)) return std::nullopt;
        DWORD needed = 0;
        SetupDiGetDriverInfoDetailW(set, &device, &info, nullptr, 0, &needed);
        if (needed < sizeof(SP_DRVINFO_DETAIL_DATA_W) || needed > 65536) continue;
        std::vector<std::uint8_t> bytes(needed);
        auto* detail = reinterpret_cast<SP_DRVINFO_DETAIL_DATA_W*>(bytes.data());
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDriverInfoDetailW(set, &device, &info, detail, needed, nullptr)) continue;
        const auto inf = InfName(detail->InfFileName);
        if ((!restore && Equal(inf, L"winusb.inf")) ||
            (restore && Equal(inf, binding.inf) && Equal(detail->SectionName, binding.section))) return info;
    }
}

Result<> Change(const Device& selected, bool restore) {
    if (!IsElevated() || selected.instance.empty()) return Fail(Text::Get(IDS_USB_FAILED));
    const auto session = Query();
    if (session.state == State::Connecting || session.state == State::Connected) return Fail(Text::Get(IDS_USB_FAILED));
    const auto devices = Enumerate();
    const auto actual = std::ranges::find_if(devices, [&](const Device& row) {
        return Equal(row.instance, selected.instance) && row.vid == selected.vid && row.pid == selected.pid;
    });
    if (actual == devices.end() || (!restore && actual->kind != Kind::NeedsDriver) ||
        (restore && actual->kind != Kind::WinUsb && actual->kind != Kind::Blocked))
        return Fail(Text::Get(IDS_USB_FAILED));
    auto backedUp = Backup(*actual);
    if (restore && !backedUp) return Fail(Text::Get(IDS_USB_FAILED));

    const HDEVINFO set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (set == INVALID_HANDLE_VALUE) return Fail(ErrorText(Text::Get(IDS_USB_FAILED), GetLastError()));
    ScopeExit close([&] { SetupDiDestroyDeviceInfoList(set); });
    SP_DEVINFO_DATA device{sizeof device};
    if (!SetupDiOpenDeviceInfoW(set, actual->instance.c_str(), nullptr, 0, &device)) return Fail(Text::Get(IDS_USB_FAILED));
    SP_DEVINSTALL_PARAMS_W params{sizeof params};
    if (!SetupDiGetDeviceInstallParamsW(set, &device, &params)) return Fail(Text::Get(IDS_USB_FAILED));
    params.Flags |= DI_QUIETINSTALL;
    if (!SetupDiSetDeviceInstallParamsW(set, &device, &params)) return Fail(Text::Get(IDS_USB_FAILED));

    Binding current{actual->instance, Property(device.DevInst, DEVPKEY_Device_DriverInfPath),
                    Property(device.DevInst, DEVPKEY_Device_DriverInfSection),
                    Property(device.DevInst, DEVPKEY_Device_Service)};
    if (restore && !Equal(current.service, L"WinUSB")) return Fail(Text::Get(IDS_USB_FAILED));
    if (!restore && (!current || Equal(current.service, L"WinUSB"))) return Fail(Text::Get(IDS_USB_FAILED));
    const auto driver = Candidate(set, device, backedUp, restore);
    if (!driver) return Fail(Text::Get(restore ? IDS_USB_FAILED : IDS_USB_INBOX_UNAVAILABLE));
    if (!restore && !backedUp && !Save(*actual, current)) return Fail(Text::Get(IDS_USB_FAILED));
    if (!restore && backedUp && (!Equal(backedUp.inf, current.inf) || !Equal(backedUp.section, current.section)))
        return Fail(Text::Get(IDS_USB_FAILED));

    auto selectedDriver = *driver;
    BOOL reboot = FALSE;
    if (!DiInstallDevice(nullptr, set, &device, &selectedDriver, 0, &reboot))
        return Fail(ErrorText(Text::Get(IDS_USB_FAILED), GetLastError()));
    NotifyChanged();
    if (reboot) return Fail(Text::Get(IDS_USB_DRIVER_RESTART));  // do not reboot Windows
    auto instance = actual->instance;
    DEVINST currentNode = 0;
    if (CM_Locate_DevNodeW(&currentNode, instance.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
        return Fail(Text::Get(IDS_USB_FAILED));
    const auto service = Property(currentNode, DEVPKEY_Device_Service);
    if (!Equal(service, restore ? backedUp.service : L"WinUSB")) return Fail(Text::Get(IDS_USB_FAILED));
    if (restore) {
        if (!Equal(Property(currentNode, DEVPKEY_Device_DriverInfPath), backedUp.inf) ||
            !Equal(Property(currentNode, DEVPKEY_Device_DriverInfSection), backedUp.section) ||
            RegDeleteKeyW(HKEY_LOCAL_MACHINE, Slot(*actual).c_str()) != ERROR_SUCCESS) return Fail(Text::Get(IDS_USB_FAILED));
    }
    return {};
}

}  // namespace

bool HasDriverBackup(const Device& device) { return static_cast<bool>(Backup(device)); }
Result<> SwitchDriver(const Device& device) { return Change(device, false); }
Result<> RestoreDriver(const Device& device) { return Change(device, true); }

}  // namespace WN::Usb
