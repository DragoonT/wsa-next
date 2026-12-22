// WSA-Next © 2026 Marek Wesołowski - wesmar
// Native USB inventory. Only the selected interface (never the composite parent) is exported.
#include "usb/Device.h"
#include "support/Handle.h"
#include "support/Text.h"
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <ntddser.h>
#include <usbiodef.h>
#include <objbase.h>
#include <hidsdi.h>
#include <algorithm>
#include <array>
#include <cwctype>
#include <map>
#include <format>
#include <string_view>

#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "ole32.lib")

namespace WN::Usb {
namespace {

std::wstring Id(DEVINST node) {
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    return CM_Get_Device_IDW(node, id, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS ? id : L"";
}

// Both PnP and interface lists can grow between the two calls during hot-plug.
template<class Size, class Read>
std::vector<std::wstring> List(Size size, Read read) {
    std::vector<std::wstring> result;
    for (int attempt = 0; attempt < 3; ++attempt) {
        ULONG chars = 0;
        if (size(&chars) != CR_SUCCESS || !chars) break;
        std::vector<wchar_t> buffer(static_cast<size_t>(chars) + 2);
        const auto rc = read(buffer.data(), chars);
        if (rc == CR_BUFFER_SMALL) continue;
        if (rc == CR_SUCCESS) {
            for (auto p = buffer.data(); *p; p += wcslen(p) + 1) result.emplace_back(p);
        }
        break;
    }
    return result;
}

std::vector<std::wstring> Interfaces(DEVINST node, GUID guid) {
    auto id = Id(node);
    if (id.empty()) return {};
    return List([&](ULONG* n) { return CM_Get_Device_Interface_List_SizeW(n, &guid, id.data(), CM_GET_DEVICE_INTERFACE_LIST_PRESENT); },
                [&](wchar_t* p, ULONG n) { return CM_Get_Device_Interface_ListW(&guid, id.data(), p, n, CM_GET_DEVICE_INTERFACE_LIST_PRESENT); });
}

std::wstring Property(DEVINST node, const DEVPROPKEY& key, DEVPROPTYPE expected = DEVPROP_TYPE_STRING) {
    DEVPROPTYPE type{};
    ULONG bytes = 0;
    if (CM_Get_DevNode_PropertyW(node, &key, &type, nullptr, &bytes, 0) != CR_BUFFER_SMALL ||
        type != expected || bytes < sizeof(wchar_t) || bytes % sizeof(wchar_t)) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (CM_Get_DevNode_PropertyW(node, &key, &type, reinterpret_cast<BYTE*>(value.data()), &bytes, 0) != CR_SUCCESS ||
        type != expected || value.back() != 0) return {};
    value.pop_back();
    return value;
}

bool HasId(DEVINST node, const DEVPROPKEY& key, const wchar_t* wanted) {
    const auto values = Property(node, key, DEVPROP_TYPE_STRING_LIST);
    for (auto p = values.c_str(); p < values.c_str() + values.size() && *p; p += wcslen(p) + 1) {
        if (_wcsicmp(p, wanted) == 0) return true;
    }
    return false;
}

bool Same(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool RawEligible(DEVINST node) {
    // Unknown functions, composites, internal devices, hubs, storage, keyboards and network
    // adapters are never offered for a raw driver change. A raw session also checks descriptors.
    const auto service = Property(node, DEVPKEY_Device_Service);
    for (const auto* excluded : {L"USBHUB", L"USBHUB3", L"USBCCGP", L"USBSTOR", L"UASPStor", L"HidUsb", L"BTHUSB"}) {
        if (Same(service, excluded)) return false;
    }
    constexpr std::wstring_view classes[]{L"Keyboard", L"Mouse", L"DiskDrive", L"Volume", L"Net", L"HIDClass",
                                         L"Bluetooth", L"SmartCardReader", L"Image", L"Camera", L"Media"};
    const auto cls = Property(node, DEVPKEY_Device_Class);
    if (std::ranges::any_of(classes, [&](auto name) { return Same(name, cls); })) return false;
    DEVINST child{};
    if (CM_Get_Child(&child, node, 0) == CR_SUCCESS) return false;
    ULONG removal = 0, bytes = sizeof removal;
    DEVPROPTYPE type = 0;
    if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_RemovalPolicy, &type,
            reinterpret_cast<BYTE*>(&removal), &bytes, 0) != CR_SUCCESS ||
        type != DEVPROP_TYPE_UINT32 || removal != CM_REMOVAL_POLICY_EXPECT_SURPRISE_REMOVAL) return false;
    // Driver changes are opt-in for vendor-specific and USB Test & Measurement devices only.
    // Do not guess from a friendly name. A compatible-ID entry can include subclass and protocol.
    const auto ids = Property(node, DEVPKEY_Device_CompatibleIds, DEVPROP_TYPE_STRING_LIST);
    bool allowed = false;
    for (auto p = ids.c_str(); p < ids.c_str() + ids.size() && *p; p += wcslen(p) + 1) {
        const auto id = std::wstring_view(p);
        if (id.size() < 12 || !Same(id.substr(0, 10), L"USB\\Class_")) continue;
        const auto code = id.substr(10, 2);
        if (Same(code, L"03") || Same(code, L"08") || Same(code, L"09") || Same(code, L"02") ||
            Same(code, L"0A") || Same(code, L"0E") || Same(code, L"11") || Same(code, L"E0")) return false;
        if (Same(code, L"FF") || (id.size() >= 24 && Same(id.substr(0, 24), L"USB\\Class_FE&SubClass_03"))) allowed = true;
    }
    return allowed || Same(service, L"WinUSB");
}

std::vector<std::wstring> RawInterfaces(DEVINST node) {
    auto generic = Interfaces(node, GUID_DEVINTERFACE_USB_DEVICE);
    std::vector<std::wstring> paths;
    HKEY key = nullptr;
    if (CM_Open_DevNode_Key(node, KEY_QUERY_VALUE, 0, RegDisposition_OpenExisting, &key, CM_REGISTRY_HARDWARE) != CR_SUCCESS) return generic;
    ScopeExit close([&] { RegCloseKey(key); });
    for (const auto* name : {L"DeviceInterfaceGUIDs", L"DeviceInterfaceGUID"}) {
        std::array<wchar_t, 4096> value{};
        DWORD bytes = sizeof value;
        if (RegGetValueW(key, nullptr, name, RRF_RT_REG_MULTI_SZ | RRF_RT_REG_SZ, nullptr,
                         value.data(), &bytes) != ERROR_SUCCESS) continue;
        for (auto p = value.data(); p < value.data() + value.size() && *p; p += wcslen(p) + 1) {
            GUID guid{};
            if (CLSIDFromString(p, &guid) != S_OK) continue;
            auto next = Interfaces(node, guid);
            paths.insert(paths.end(), std::make_move_iterator(next.begin()), std::make_move_iterator(next.end()));
        }
    }
    // Prefer a WinUSB interface registered by its driver over the generic USB device interface.
    for (auto& path : generic) {
        if (std::ranges::find(paths, path) == paths.end()) paths.push_back(std::move(path));
    }
    return paths;
}

bool IsFido(const std::wstring& path) {
    // Metadata only. Do not claim a device, read a report or send a feature request here.
    FileHandle file(CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
    PHIDP_PREPARSED_DATA data{};
    if (!file || !HidD_GetPreparsedData(file.get(), &data)) return false;
    ScopeExit freeData([&] { HidD_FreePreparsedData(data); });
    HIDP_CAPS caps{};
    return HidP_GetCaps(data, &caps) == HIDP_STATUS_SUCCESS && caps.UsagePage == 0xf1d0 && caps.Usage == 1 &&
           caps.InputReportByteLength == 65 && caps.OutputReportByteLength == 65;
}

bool ParseIds(std::wstring_view part, Device& row) {
    unsigned vid{}, pid{};
    if (part.size() < 17 || part.substr(0, 4) != L"VID_" || part.substr(8, 5) != L"&PID_" ||
        (part.size() > 17 && part[17] != L'&')) return false;
    constexpr std::wstring_view hex = L"0123456789ABCDEF";
    for (size_t i = 0; i < 4; ++i) {
        const auto v = hex.find(part[i + 4]), p = hex.find(part[i + 13]);
        if (v == hex.npos || p == hex.npos) return false;
        vid = vid * 16 + static_cast<unsigned>(v);
        pid = pid * 16 + static_cast<unsigned>(p);
    }
    row.vid = static_cast<std::uint16_t>(vid);
    row.pid = static_cast<std::uint16_t>(pid);
    return vid != 0;
}

void AddSerial(std::vector<Device>& rows, const Device& parent, DEVINST function, unsigned depth) {
    for (const auto& path : Interfaces(function, GUID_DEVINTERFACE_COMPORT)) {
        if (std::ranges::any_of(rows, [&](const Device& row) { return Same(row.path, path); })) continue;
        const auto cls = Property(function, DEVPKEY_Device_Class);
        if (Same(cls, L"Modem") || Same(cls, L"Net")) continue;
        auto row = parent;
        row.path = path;
        row.instance = Id(function);
        row.kind = Kind::Serial;
        auto label = Property(function, DEVPKEY_Device_FriendlyName);
        if (!label.empty()) row.name = std::move(label);
        rows.push_back(std::move(row));
    }
    // FTDI's COM device is a child on FTDIBUS rather than a USB-enumerator node.
    DEVINST child{};
    if (depth && CM_Get_Child(&child, function, 0) == CR_SUCCESS) {
        do AddSerial(rows, parent, child, depth - 1);
        while (CM_Get_Sibling(&child, child, 0) == CR_SUCCESS);
    }
}

void AddFunction(std::vector<Device>& rows, const Device& parent, DEVINST function) {
    const auto service = Property(function, DEVPKEY_Device_Service);
    const auto before = rows.size();
    AddSerial(rows, parent, function, 4);
    // CH340/CH341, CP210x and PL2303 drivers put the COM port on the USB node itself, which is
    // vendor-specific too. It already works through its own driver: never list it again for a
    // driver change, which would take the COM port away from Windows.
    if (rows.size() != before) return;
    if (Same(service, L"HidUsb")) {
        GUID hid{};
        HidD_GetHidGuid(&hid);
        DEVINST child{};
        if (CM_Get_Child(&child, function, 0) != CR_SUCCESS) return;
        do {
            if (!HasId(child, DEVPKEY_Device_HardwareIds, L"HID_DEVICE_UP:F1D0_U:0001")) continue;
            for (const auto& path : Interfaces(child, hid)) {
                if (!IsFido(path)) continue;
                auto row = parent;
                row.path = path;
                row.instance = Id(child);
                row.kind = Kind::Fido;
                rows.push_back(std::move(row));
            }
        } while (CM_Get_Sibling(&child, child, 0) == CR_SUCCESS);
    } else if (Id(function) == parent.instance && RawEligible(function)) {
        auto row = parent;
        if (Same(service, L"WinUSB")) {
            const auto paths = RawInterfaces(function);
            if (paths.empty()) return;
            row.kind = Kind::WinUsb;
            row.path = paths.front();
        } else {
            row.kind = Kind::NeedsDriver;
            row.path = row.instance;
        }
        rows.push_back(std::move(row));
    }
}

}  // namespace

std::vector<Device> Enumerate() {
    constexpr ULONG flags = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    auto ids = List([](ULONG* n) { return CM_Get_Device_ID_List_SizeW(n, L"USB", flags); },
                    [](wchar_t* p, ULONG n) { return CM_Get_Device_ID_ListW(L"USB", p, n, flags); });
    std::map<DEVINST, Device> parents;
    std::multimap<DEVINST, DEVINST> functions;
    for (auto& id : ids) {
        DEVINST node{};
        if (CM_Locate_DevNodeW(&node, id.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) continue;
        const auto end = id.find(L'\\', 4);
        if (end == id.npos) continue;
        // PnP IDs are case-insensitive. Never use the instance suffix (often a serial) for display.
        for (size_t i = 0; i < end; ++i) id[i] = static_cast<wchar_t>(std::towupper(id[i]));
        if (!id.starts_with(L"USB\\")) continue;
        const std::wstring_view part(id.data() + 4, end - 4);
        if (part.contains(L"&MI_")) {
            DEVINST parent{};
            if (CM_Get_Parent(&parent, node, 0) == CR_SUCCESS) functions.emplace(parent, node);
            continue;
        }
        auto& row = parents[node];
        row.instance = Id(node);
        row.manufacturer = Property(node, DEVPKEY_Device_Manufacturer);
        row.name = Property(node, DEVPKEY_Device_BusReportedDeviceDesc);
        row.product = row.name;
        if (row.name.empty()) row.name = Property(node, DEVPKEY_Device_FriendlyName);
        if (row.name.empty()) row.name = Property(node, DEVPKEY_Device_DeviceDesc);
        if (row.name.empty()) row.name = part;
        row.location = Property(node, DEVPKEY_Device_LocationInfo);
        if (ParseIds(part, row)) functions.emplace(node, node);
    }
    std::vector<Device> rows;
    for (auto& [node, row] : parents) {
        const auto before = rows.size();
        if (row.vid) {
            const auto [first, last] = functions.equal_range(node);
            for (auto it = first; it != last; ++it) AddFunction(rows, row, it->second);
        }
        if (before == rows.size()) rows.push_back(std::move(row));
    }
    std::ranges::sort(rows, {}, &Device::name);
    return rows;
}

std::wstring PublicId(const Device& device) {
    std::uint64_t id = 0xcbf29ce484222325ull;
    const bool physical = device.kind == Kind::WinUsb || device.kind == Kind::NeedsDriver || device.path.empty();
    for (wchar_t c : physical ? device.instance : device.path) {
        id ^= static_cast<std::uint16_t>(std::towupper(c));
        id *= 0x100000001b3ull;
    }
    return std::format(L"{:016X}", id);
}

unsigned Label(Kind kind) {
    switch (kind) {
    case Kind::WinUsb: return IDS_USB_WINUSB;
    case Kind::NeedsDriver: return IDS_USB_NEEDS_DRIVER;
    case Kind::Fido: return IDS_USB_FIDO;
    case Kind::Serial: return IDS_USB_SERIAL;
    default: return IDS_USB_BLOCKED;
    }
}

}  // namespace WN::Usb
