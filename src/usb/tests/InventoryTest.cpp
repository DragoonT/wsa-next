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
                                       L"HID\\keyboard"};
std::wstring deviceList() {
    std::wstring r;
    for (int i = 0; i < 9; i++)
        r += ids[i] + L'\0';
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
    *p = n == 2 ? 9 : n == 3 ? 10 : 11;
    return CR_SUCCESS;
}
auto sibling(DEVINST *, DEVINST, ULONG) {
    return CR_NO_SUCH_DEVNODE;
}
auto prop(DEVINST n, const DEVPROPKEY *key, DEVPROPTYPE *t, BYTE *p, ULONG *c, ULONG) {
    std::wstring v;
    *t = DEVPROP_TYPE_STRING;
    if (*key == DEVPKEY_Device_Service)
        v = (n == 2 || n == 3 || n == 5) ? L"HidUsb" : (n == 4 || n == 6) ? L"usbser" : L"other";
    if (*key == DEVPKEY_Device_HardwareIds) {
        *t = DEVPROP_TYPE_STRING_LIST;
        v = n == 10 ? L"HID\\test\0HID_DEVICE_UP:F1D0_U:0001\0"s : L"HID_DEVICE_UP:0001_U:0006\0"s;
    }
    if (*key == DEVPKEY_Device_CompatibleIds) {
        *t = DEVPROP_TYPE_STRING_LIST;
        v = n == 6 ? L"USB\\Class_01&SubClass_02\0"s : L"USB\\Class_02&SubClass_02\0"s;
    }
    if (v.empty())
        return CR_NO_SUCH_VALUE;
    *c = static_cast<ULONG>((v.size() + 1) * 2);
    if (!p)
        return CR_BUFFER_SMALL;
    memcpy(p, v.c_str(), *c);
    return CR_SUCCESS;
}
auto ifsize(ULONG *n, GUID *, wchar_t *, ULONG) {
    *n = 20;
    return CR_SUCCESS;
}
auto iflist(GUID *g, wchar_t *s, wchar_t *p, ULONG n, ULONG) {
    if (*g == GUID_DEVINTERFACE_COMPORT) {
        assert(ids[4] == s);
        wcscpy_s(p, n, L"test-com");
    } else {
        assert(ids[10] == s);
        wcscpy_s(p, n, L"test-fido");
    }
    return CR_SUCCESS;
}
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
        assert(rows.size() == 7);
        int serial = 0, fido = 0;
        for (auto &d : rows) {
            assert(!d.name.contains(L"\\"));
            if (d.kind == Kind::Serial) {
                ++serial;
                assert(d.path == L"test-com");
            } else if (d.kind == Kind::Fido) {
                ++fido;
                assert(d.path == L"test-fido");
            } else
                assert(d.kind == Kind::Blocked && d.path.empty());
        }
        assert(serial == 1 && fido == !wrong);
    }
    std::puts("PASS fake PnP: composite FIDO vs OTP, reject malformed caps, USB CDC vs wrong class/service, keyboard, "
              "storage, hub, hidden serial suffix");
}
