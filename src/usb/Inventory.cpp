// Native USB inventory. Only the selected interface (never the composite parent) is exported.
#include "usb/Device.h"
#include "support/Handle.h"
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <ntddser.h>
#include <hidsdi.h>
#include <algorithm>
#include <cwctype>
#include <map>
#include <string_view>

#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "hid.lib")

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

void AddFunction(std::vector<Device>& rows, const Device& parent, DEVINST function) {
    const auto service = Property(function, DEVPKEY_Device_Service);
    if (_wcsicmp(service.c_str(), L"usbser") == 0 &&
        HasId(function, DEVPKEY_Device_CompatibleIds, L"USB\\Class_02&SubClass_02")) {
        for (const auto& path : Interfaces(function, GUID_DEVINTERFACE_COMPORT)) {
            auto row = parent;
            row.path = path;
            row.kind = Kind::Serial;
            auto label = Property(function, DEVPKEY_Device_FriendlyName);
            if (!label.empty()) row.name = std::move(label);
            rows.push_back(std::move(row));
        }
    } else if (_wcsicmp(service.c_str(), L"HidUsb") == 0) {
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
                row.kind = Kind::Fido;
                rows.push_back(std::move(row));
            }
        } while (CM_Get_Sibling(&child, child, 0) == CR_SUCCESS);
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
        row.name = Property(node, DEVPKEY_Device_BusReportedDeviceDesc);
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

}  // namespace WN::Usb
