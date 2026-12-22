// WSA-Next © 2026 Marek Wesołowski - wesmar
// Synthetic PnP tree. All discovery calls below are local substitutes; no physical USB access.
#include "support/Handle.h"
#include <cfgmgr32.h>

#include <devpkey.h>
#include <ntddser.h>
#include <hidsdi.h>
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>
#include <algorithm>
using namespace std::literals;
namespace fake {
const std::vector<std::wstring> ids = {L"USB\\ROOT_HUB30\\secret",
                                       L"USB\\VID_1050&PID_0407\\private",
                                       L"USB\\VID_1050&PID_0407&MI_01\\otp",
                                       L"USB\\VID_1050&PID_0407&MI_02\\fido",
                                       L"USB\\VID_0101&PID_0102\\serial",
                                       L"USB\\VID_3303&PID_0404\\keyboard",
                                       L"USB\\VID_0505&PID_0606\\wrongclass",
                                       L"USB\\VID_0707&PID_0808\\wrongservice",
                                       L"USB\\VID_0909&PID_0A0A\\storage",
                                       L"HID\\otp",
                                       L"HID\\fido",
                                       L"HID\\keyboard", L"FTDIBUS\\serial-port",
                                       L"USB\\VID_1A86&PID_5523\\ch341"};
std::wstring deviceList() {
    std::wstring r;
    for (int i = 0; i < 9; i++)
        r += ids[i] + L'\0';
    r += ids[13] + L'\0';  // CH341 UART: COM port on the USB node itself
    return r;
}
auto size(ULONG *n, const wchar_t *, ULONG) {
    *n = static_cast<ULONG>(deviceList().size() + 1);
    return CR_SUCCESS;
}
auto list(const wchar_t *, wchar_t *p, ULONG n, ULONG) {
    memcpy(p, deviceList().c_str(), n * 2);
    return CR_SUCCESS;
}
auto locate(DEVINST *n, wchar_t *s, ULONG) {
    *n = static_cast<ULONG>(std::ranges::find(ids, s) - ids.begin());
    return CR_SUCCESS;
}
auto id(DEVINST n, wchar_t *s, ULONG c, ULONG) {
    wcscpy_s(s, c, ids[n].c_str());
    return CR_SUCCESS;
}
auto parent(DEVINST *p, DEVINST n, ULONG) {
    assert(n == 2 || n == 3);
    *p = 1;
    return CR_SUCCESS;
}
auto child(DEVINST *p, DEVINST n, ULONG) {
    if (n != 2 && n != 3 && n != 4 && n != 5) return CR_NO_SUCH_DEVNODE;
    *p = n == 2 ? 9 : n == 3 ? 10 : n == 4 ? 12 : 11;
    return CR_SUCCESS;
}
auto sibling(DEVINST *, DEVINST, ULONG) {
    return CR_NO_SUCH_DEVNODE;
}
auto prop(DEVINST n, const DEVPROPKEY *key, DEVPROPTYPE *t, BYTE *p, ULONG *c, ULONG) {
    std::wstring v;
    *t = DEVPROP_TYPE_STRING;
    if (*key == DEVPKEY_Device_Service)
        v = (n == 2 || n == 3 || n == 5) ? L"HidUsb" : n == 4 ? L"FTDIBUS" : n == 6 ? L"WinUSB" : n == 13 ? L"CH341SER_A64" : L"other";
    if (*key == DEVPKEY_Device_Class && n == 8) v = L"DiskDrive";
    if (*key == DEVPKEY_Device_RemovalPolicy && (n == 6 || n == 8 || n == 13)) {
        *t = DEVPROP_TYPE_UINT32;
        *c = sizeof(ULONG);
        const ULONG removal = CM_REMOVAL_POLICY_EXPECT_SURPRISE_REMOVAL;
        memcpy(p, &removal, sizeof removal);
        return CR_SUCCESS;
    }
    if (*key == DEVPKEY_Device_HardwareIds) {
        *t = DEVPROP_TYPE_STRING_LIST;
        v = n == 10 ? L"HID\\test\0HID_DEVICE_UP:F1D0_U:0001\0"s : L"HID_DEVICE_UP:0001_U:0006\0"s;
    }
    if (*key == DEVPKEY_Device_CompatibleIds) {
        *t = DEVPROP_TYPE_STRING_LIST;
        v = n == 6 || n == 13 ? L"USB\\Class_FF&SubClass_00\0"s : L"USB\\Class_02&SubClass_02\0"s;
    }
    if (v.empty())
        return CR_NO_SUCH_VALUE;
    *c = static_cast<ULONG>((v.size() + 1) * 2);
    if (!p)
        return CR_BUFFER_SMALL;
    memcpy(p, v.c_str(), *c);
    return CR_SUCCESS;
}
auto ifsize(ULONG *n, GUID *guid, wchar_t *s, ULONG) {
    *n = (*guid == GUID_DEVINTERFACE_COMPORT && (ids[12] == s || ids[13] == s)) ||
         (guid->Data1 == 0xa5dcbf10 && ids[6] == s) ||
         (*guid != GUID_DEVINTERFACE_COMPORT && ids[10] == s) ? 20 : 0;
    return CR_SUCCESS;
}
auto iflist(GUID *g, wchar_t *s, wchar_t *p, ULONG n, ULONG) {
    if (*g == GUID_DEVINTERFACE_COMPORT) {
        assert(ids[12] == s || ids[13] == s);
        wcscpy_s(p, n, ids[12] == s ? L"test-com" : L"test-ch341");
    } else if (g->Data1 == 0xa5dcbf10) {
        assert(ids[6] == s);
        wcscpy_s(p, n, L"test-winusb");
    } else {
        assert(ids[10] == s);
        wcscpy_s(p, n, L"test-fido");
    }
    return CR_SUCCESS;
}
auto noKey(DEVINST, REGSAM, ULONG, REGDISPOSITION, PHKEY, ULONG) { return CR_NO_SUCH_REGISTRY_KEY; }
bool wrong = false;
HANDLE open(const wchar_t *p, DWORD access, DWORD, void *, DWORD, DWORD, HANDLE) {
    assert(!access && std::wstring(p) == L"test-fido");
    return CreateEventW(nullptr, FALSE, FALSE, nullptr);
}
BOOLEAN get(HANDLE, PHIDP_PREPARSED_DATA *) {
    return TRUE;
}
BOOLEAN drop(PHIDP_PREPARSED_DATA) {
    return TRUE;
}
auto caps(PHIDP_PREPARSED_DATA, HIDP_CAPS *p) {
    p->UsagePage = 0xf1d0;
    p->Usage = 1;
    p->InputReportByteLength = 65;
    p->OutputReportByteLength = wrong ? 32 : 65;
    return HIDP_STATUS_SUCCESS;
}
} // namespace fake
#define CM_Get_Device_ID_List_SizeW fake::size
#define CM_Get_Device_ID_ListW fake::list
#define CM_Locate_DevNodeW fake::locate
#define CM_Get_Device_IDW fake::id
#define CM_Get_Parent fake::parent
#define CM_Get_Child fake::child
#define CM_Get_Sibling fake::sibling
#define CM_Get_DevNode_PropertyW fake::prop
#define CM_Get_Device_Interface_List_SizeW fake::ifsize
#define CM_Get_Device_Interface_ListW fake::iflist
#define CM_Open_DevNode_Key fake::noKey
#define CreateFileW fake::open
#define HidD_GetPreparsedData fake::get
#define HidD_FreePreparsedData fake::drop
#define HidP_GetCaps fake::caps
#include "../Inventory.cpp"
using namespace WN::Usb;
int main() {
    for (bool wrong : {false, true}) {
        fake::wrong = wrong;
        auto rows = Enumerate();
        assert(rows.size() == 8);
        int serial = 0, fido = 0, raw = 0;
        for (auto &d : rows) {
            assert(!d.name.contains(L"\\"));
            if (d.kind == Kind::Serial) {
                ++serial;
                assert(d.path == L"test-com" || d.path == L"test-ch341");
            } else if (d.kind == Kind::Fido) {
                ++fido;
                assert(d.path == L"test-fido");
            } else if (d.kind == Kind::WinUsb) {
                ++raw;
                assert(d.path == L"test-winusb" && !PublicId(d).contains(L"\\"));
            } else
                assert(d.kind == Kind::Blocked && d.path.empty());
        }
        assert(serial == 2 && fido == !wrong && raw == 1);
    }
    std::puts("PASS fake PnP: FTDIBUS child, CH341 COM listed once, WinUSB, composite FIDO vs OTP, reject malformed caps, protected devices");
}
