// The background host owns the transfer. This dialog only reads its state and sends requests.
#include "gui/UsbDialog.h"
#include "gui/Dialogs.h"
#include "gui/Widgets.h"
#include "host/Guest.h"
#include "support/Handle.h"
#include "support/Text.h"
#include "usb/Device.h"
#include <CommCtrl.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <format>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "uxtheme.lib")

namespace WN::Ui {
namespace {
using Text::Get;
using Usb::Device;
using Usb::State;
constexpr UINT_PTR kTimer = 1;

bool Supported(const Device& d) {
    return !d.path.empty() && (d.kind == Usb::Kind::Fido || d.kind == Usb::Kind::Serial);
}

std::array<std::wstring, 4> Columns() {
    return {Get(IDS_USB_DESCRIPTION), Get(IDS_USB_PORT), L"VID:PID", Get(IDS_USB_TYPE)};
}

std::array<std::wstring, 4> Cells(const Device& d) {
    return {d.name.empty() ? Get(IDS_UNKNOWN) : d.name, d.location.empty() ? L"—" : d.location,
            d.vid ? std::format(L"{:04X}:{:04X}", d.vid, d.pid) : L"—",
            Get(!Supported(d) ? IDS_USB_BLOCKED : d.kind == Usb::Kind::Fido ? IDS_USB_FIDO : IDS_USB_SERIAL)};
}

// Windows owns keyboard navigation, hit testing and accessibility. Draw the
// header and checkbox on the same Mica surface as the standard dialog.
LRESULT CALLBACK PaintControl(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
    if (msg == WM_ERASEBKGND) return TRUE;
    if (msg != WM_PAINT && msg != WM_PRINTCLIENT) return DefSubclassProc(hwnd, msg, w, l);
    const auto& f = *reinterpret_cast<const Fonts*>(data);
    RECT bounds{};
    GetClientRect(hwnd, &bounds);
    auto render = [&](HDC dc) {
        Paint(dc, bounds, f, [&](Canvas& c) {
            c.Clear(Graphics::Get().Base());
            const auto r = ToF(bounds);
            if (id == IDC_USB_SHOW_ALL) {
                const bool checked = SendMessageW(hwnd, BM_GETCHECK, 0, 0) == BST_CHECKED;
                const float y = (r.bottom - f.F(15)) / 2;
                const D2D1_RECT_F box{1, y, 1 + f.F(15), y + f.F(15)};
                c.Fill(box, checked ? Color::Accent : Color::Control, f.F(4));
                c.Stroke(box, checked ? Color::Accent : Color::Text3, f.F(4));
                if (checked) c.Text(std::wstring(1, Icon::Check), box, Font::IconSmall, Color::OnAccent, Align::Center);
                c.Text(Get(IDS_USB_SHOW_ALL), {f.F(23), 0, r.right, r.bottom}, Font::Body, Color::Text);
                if (GetFocus() == hwnd && !(SendMessageW(hwnd, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
                    c.Stroke(Inset(r, 1, 1), Color::Text2, f.F(4));
                return;
            }
            c.Fill(r, Color::Card);
            const auto labels = Columns();
            for (int i = 0; i < 4; ++i) {
                RECT cell{};
                Header_GetItemRect(hwnd, i, &cell);
                cell.left += f.S(i ? 6 : 15);
                c.Text(labels[i], ToF(cell), Font::Strong, Color::Text2);
            }
            c.Line({0, r.bottom - 1}, {r.right, r.bottom - 1}, Color::CardStroke);
        });
    };
    if (msg == WM_PAINT) {
        PaintScope scope(hwnd);
        render(scope.dc());
    } else render(reinterpret_cast<HDC>(w));
    return 0;
}

struct Session final : DialogBody {
    HWND window = nullptr, list = nullptr;
    HWND filter = nullptr;
    Fonts fonts;
    std::vector<Device> inventory, devices;
    Gdi<HBRUSH> background;
    Usb::Status status;
    bool populating = false, running = false, failed = false;
    int vmTicks = 0;

    const Device* Selected() const {
        const int i = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        return i >= 0 && static_cast<size_t>(i) < devices.size() && Supported(devices[i]) ? &devices[i] : nullptr;
    }

    void Update() {
        const bool connected = status.state == State::Connected;
        const bool pending = status.state == State::Connecting;
        const bool idle = status.state == State::Idle || status.state == State::Failed;
        const bool active = connected || pending;
        EnableWindow(list, !active);
        EnableWindow(filter, !active);
        HWND action = GetDlgItem(window, IDOK);
        SetWindowTextW(action, Get(active ? IDS_USB_DISCONNECT : IDS_USB_CONNECT).c_str());
        EnableWindow(action, active || (idle && Selected() && running));
        caution = failed || status.state == State::Failed || status.state == State::Offline || !running;
        if (failed) note = Get(IDS_USB_FAILED);
        else if (active) {
            note = Get(connected ? IDS_USB_CONNECTED : IDS_APK_CONNECTING);
            for (const auto& d : inventory) {
                if (!d.path.empty() && d.path == status.path) {
                    note = Cells(d)[0] + L"\n" + note;
                    break;
                }
            }
        } else if (!running) note = Get(IDS_USB_START_WSA);
        else if (status.state == State::Offline) note = Get(IDS_USB_OFFLINE);
        else if (status.state == State::Failed) note = Get(IDS_USB_FAILED);
        else if (devices.empty()) note = Get(IDS_USB_EMPTY);
        else if (const auto* d = Selected()) {
            const auto cells = Cells(*d);
            note = cells[0] + L"   ·   " + cells[1] + L"   ·   " + cells[2];
        } else note.clear();
        InvalidateRect(window, nullptr, FALSE);
    }

    void Populate() {
        const auto* prior = Selected();
        const std::wstring path = prior ? prior->path : L"";
        populating = true;
        ListView_DeleteAllItems(list);
        devices.clear();
        const bool all = IsDlgButtonChecked(window, IDC_USB_SHOW_ALL) == BST_CHECKED;
        for (const auto& d : inventory) {
            if (!all && !Supported(d)) continue;
            auto cells = Cells(d);
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(devices.size());
            item.pszText = cells[0].data();
            const int i = ListView_InsertItem(list, &item);
            if (i < 0) continue;
            devices.push_back(d);
            for (int j = 1; j < 4; ++j) ListView_SetItemText(list, i, j, cells[j].data());
            if (Supported(d) && d.path == path)
                ListView_SetItemState(list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
        populating = false;
        Update();
    }

    void Refresh() {
        running = Guest::FindWsaVm().has_value();
        status = Usb::Query();
        inventory = Usb::Enumerate();
        std::stable_partition(inventory.begin(), inventory.end(), Supported);
        failed = false;
        Populate();
    }

    void Poll() {
        auto next = Usb::Query();
        const bool changed = status.state != next.state || status.path != next.path;
        // The host can stay idle across a VM start or shutdown. Check HCS every
        // three seconds even if the bridge status itself has not changed.
        if (!changed && ++vmTicks < 4) return;
        vmTicks = 0;
        const bool up = Guest::FindWsaVm().has_value();
        if (!changed && up == running) return;
        status = std::move(next);
        failed = false;
        running = up;
        Update();
    }

    void Action() {
        if (status.state == State::Connected || status.state == State::Connecting) {
            failed = !Usb::Disconnect();
        } else {
            const auto* selected = Selected();
            if (!selected || status.state == State::Offline) return;
            const auto d = *selected;  // The confirmation runs a nested message loop.
            const auto cells = Cells(d);
            if (!Guest::FindWsaVm()) return Refresh();
            if (!Confirm(window, Get(IDS_USB_CONFIRM), cells[0] + L"\n" + cells[1] + L"   ·   " + cells[2] +
                         L"\n\n" + Get(IDS_USB_NOTICE), Get(IDS_USB_CONNECT))) return;
            if (!Guest::FindWsaVm()) return Refresh();
            failed = !Usb::Connect(d);
        }
        status = Usb::Query();
        Update();
    }

    void Layout(RECT r, HFONT font) override {
        if (!height) return;
        const UINT dpi = GetDpiForWindow(window);
        fonts.Create(dpi);
        const int width = r.right - r.left;
        const int h = MulDiv(24, dpi, 96);
        for (HWND control : {list, ListView_GetHeader(list), filter})
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        RECT header{};
        GetWindowRect(ListView_GetHeader(list), &header);
        const int listHeight = std::min<int>(r.bottom - r.top - h - fonts.S(6),
                                             header.bottom - header.top + 6 * fonts.S(27));
        MoveWindow(list, r.left, r.top, width, listHeight, TRUE);
        const int diameter = fonts.S(16);  // 8 DIP radius, as on the main cards
        if (HRGN corners = CreateRoundRectRgn(0, 0, width + 1, listHeight + 1, diameter, diameter))
            if (!SetWindowRgn(list, corners, TRUE)) DeleteObject(corners);
        const int filterWidth = static_cast<int>(TextWidth(fonts, Font::Body, Get(IDS_USB_SHOW_ALL))) + fonts.S(32);
        MoveWindow(filter, r.left, r.bottom - h, std::min(width, filterWidth), h, TRUE);
        const int available = width - GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) - 2;
        constexpr int weights[]{41, 21, 15, 23};
        for (int i = 0; i < 4; ++i) ListView_SetColumnWidth(list, i, available * weights[i] / 100);
    }

    void Build(HWND dialog) override {
        window = dialog;
        fonts.Create(GetDpiForWindow(dialog));
        const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
        DwmSetWindowAttribute(dialog, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);
        list = CreateWindowExW(0, WC_LISTVIEWW, Get(IDS_USB_TITLE).c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDRAWFIXED | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER,
            0, 0, 1, 1, dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_USB_LIST)), GetModuleHandleW(nullptr), nullptr);
        filter = CreateWindowExW(0, L"BUTTON", Get(IDS_USB_SHOW_ALL).c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 1, 1, dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_USB_SHOW_ALL)), GetModuleHandleW(nullptr), nullptr);
        controls = {list, filter};
        background.reset(CreateSolidBrush(ToColorRef(Color::OpaqueBase)));
        const bool dark = DarkTheme();
        SetWindowTheme(filter, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        SetWindowTheme(list, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        SetWindowTheme(ListView_GetHeader(list), dark ? L"DarkMode_ItemsView" : L"Explorer", nullptr);
        SetWindowSubclass(ListView_GetHeader(list), PaintControl, IDC_USB_LIST, reinterpret_cast<DWORD_PTR>(&fonts));
        SetWindowSubclass(filter, PaintControl, IDC_USB_SHOW_ALL, reinterpret_cast<DWORD_PTR>(&fonts));
        const auto surface = Graphics::Get().GdiSurface(Color::Card);
        ListView_SetBkColor(list, surface);
        ListView_SetTextBkColor(list, surface);
        ListView_SetTextColor(list, ToColorRef(Color::Text));
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
        auto columns = Columns();
        for (int i = 0; i < 4; ++i) {
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT;
            column.pszText = columns[i].data();
            ListView_InsertColumn(list, i, &column);
        }
        Refresh();
        SetTimer(window, kTimer, 750, nullptr);
    }

    std::optional<LRESULT> Handle(UINT message, WPARAM wParam, LPARAM lParam) override {
        switch (message) {
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            if (reinterpret_cast<HWND>(lParam) != filter) return std::nullopt;
            const auto dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, ToColorRef(Color::Text));
            SetBkColor(dc, ToColorRef(Color::OpaqueBase));
            return reinterpret_cast<LRESULT>(background.get());
        }
        case WM_TIMER:
            if (wParam == kTimer) Poll();
            return 0;
        case WM_MEASUREITEM:
            if (wParam != IDC_USB_LIST) return std::nullopt;
            reinterpret_cast<MEASUREITEMSTRUCT*>(lParam)->itemHeight = static_cast<UINT>(fonts.S(27));
            return TRUE;
        case WM_DRAWITEM: {
            if (wParam != IDC_USB_LIST) return std::nullopt;
            const auto& draw = *reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (draw.itemID >= devices.size()) return TRUE;
            const auto& d = devices[draw.itemID];
            const bool available = Supported(d);
            const bool selected = (draw.itemState & ODS_SELECTED) != 0;
            const bool hot = ListView_GetHotItem(list) == static_cast<int>(draw.itemID);
            const auto values = Cells(d);
            RECT row = draw.rcItem, client{};
            GetClientRect(list, &client);
            row.right = client.right;
            Paint(draw.hDC, row, fonts, [&](Canvas& c) {
                c.Clear(Graphics::Get().Base());
                c.Fill(ToF(row), Color::Card);
                DrawListSelection(c, Inset(ToF(row), fonts.F(5), fonts.F(1)), selected, GetFocus() == list,
                                  hot, available ? Color::AccentText : Color::Text3);
                RECT cell = row;
                for (int i = 0; i < 4; ++i) {
                    cell.right = cell.left + ListView_GetColumnWidth(list, i);
                    auto box = ToF(cell);
                    box.left += fonts.F(i ? 6.0f : 15.0f);
                    box.right -= fonts.F(4);
                    c.Text(values[i], box, i == 0 ? Font::Body : Font::Caption,
                           !available ? Color::Text2 : i == 3 ? Color::AccentText : i == 0 ? Color::Text : Color::Text2);
                    cell.left = cell.right;
                }
            });
            return TRUE;
        }
        case WM_NOTIFY: {
            const auto* header = reinterpret_cast<NMHDR*>(lParam);
            if (header->hwndFrom == list && header->code == LVN_ITEMCHANGED && !populating) Update();
            return std::nullopt;
        }
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
            case IDC_USB_SHOW_ALL:
                if (HIWORD(wParam) == BN_CLICKED) {
                    Populate();
                    SetFocus(filter);
                }
                return 0;
            case kDialogExtra: Refresh(); return 0;
            case IDOK: if (IsWindowEnabled(GetDlgItem(window, IDOK))) Action(); return 0;
            }
        }
        return std::nullopt;
    }
};
}  // namespace

void ShowUsbDialog(HWND owner) {
    Session session;
    INITCOMMONCONTROLSEX controls{sizeof controls, ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);
    session.height = 224;
    DialogSpec spec;
    spec.heading = Get(IDS_USB_TITLE);
    spec.message = Get(IDS_USB_HINT);
    spec.extra = Get(IDS_USB_REFRESH);
    spec.ok = Get(IDS_USB_CONNECT);
    spec.cancel = Get(IDS_CLOSE);
    spec.width = 720;
    spec.body = &session;
    RunDialog(owner, spec);
}
}  // namespace WN::Ui
