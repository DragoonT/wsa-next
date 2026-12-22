// WSA-Next © 2026 Marek Wesołowski - wesmar
// The background host owns the transfer. This dialog only reads its state and sends requests.
#include "gui/UsbDialog.h"
#include "gui/Dialogs.h"
#include "gui/Widgets.h"
#include "host/Guest.h"
#include "support/Handle.h"
#include "support/Text.h"
#include "usb/Device.h"
#include "usb/DriverBinding.h"
#include <CommCtrl.h>
#include <dbt.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <format>
#include <mutex>
#include <thread>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "uxtheme.lib")

namespace WN::Ui {
namespace {
using Text::Get;
using Usb::Device;
using Usb::State;
constexpr UINT kChanged = WM_APP + 51, kProbeDone = WM_APP + 52;

bool Supported(const Device& d) {
    return !d.path.empty() && Usb::CanAttach(d.kind);
}

std::array<std::wstring, 4> Columns() {
    return {Get(IDS_USB_DESCRIPTION), Get(IDS_USB_PORT), L"VID:PID", Get(IDS_USB_TYPE)};
}

std::array<std::wstring, 4> Cells(const Device& d) {
    return {d.name.empty() ? Get(IDS_UNKNOWN) : d.name, d.location.empty() ? L"—" : d.location,
            d.vid ? std::format(L"{:04X}:{:04X}", d.vid, d.pid) : L"—",
            Get(Usb::Label(d.kind))};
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

// The list view's own GDI background shows white on Mica. Paint the part without rows the way
// the rows are painted.
LRESULT CALLBACK PaintListBackground(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
    if (msg != WM_ERASEBKGND) return DefSubclassProc(hwnd, msg, w, l);
    RECT bounds{};
    GetClientRect(hwnd, &bounds);
    Paint(reinterpret_cast<HDC>(w), bounds, *reinterpret_cast<const Fonts*>(data), [&](Canvas& c) {
        c.Clear(Graphics::Get().Base());
        c.Fill(ToF(bounds), Color::Card);
    });
    return TRUE;
}

struct Session final : DialogBody {
    HWND window = nullptr, list = nullptr;
    HWND filter = nullptr, driver = nullptr;
    Fonts fonts;
    std::vector<Device> inventory, devices;
    Gdi<HBRUSH> background;
    Usb::Status status;
    bool populating = false, running = false, failed = false;
    bool busy = false, again = false;
    KernelHandle changed;
    HANDLE wait = nullptr;
    HDEVNOTIFY pnp = nullptr;
    struct Probe {
        std::vector<Device> devices;
        Usb::Status status;
        bool running;
        std::wstring error;
    };
    std::wstring error;
    std::mutex mailboxLock;
    std::optional<Probe> mailbox;
    std::function<std::wstring()> queued;
    std::jthread probe;

    ~Session() {
        if (wait) UnregisterWaitEx(wait, INVALID_HANDLE_VALUE);
        if (pnp) UnregisterDeviceNotification(pnp);
    }

    static void CALLBACK OnChanged(void* context, BOOLEAN) {
        PostMessageW(static_cast<HWND>(context), kChanged, 0, 0);
    }

    const Device* Selected() const {
        const int i = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        return i >= 0 && static_cast<size_t>(i) < devices.size() ? &devices[i] : nullptr;
    }

    void Update() {
        const bool connected = status.state == State::Connected;
        const bool pending = status.state == State::Connecting;
        const bool idle = status.state == State::Idle || status.state == State::Failed;
        const bool active = connected || pending;
        const auto* d = Selected();
        const bool restore = d && Usb::HasDriverBackup(*d);
        const bool driverAction = d && (d->kind == Usb::Kind::NeedsDriver || restore);
        EnableWindow(list, !active && !busy);
        EnableWindow(filter, !active && !busy);
        ShowWindow(driver, driverAction ? SW_SHOWNA : SW_HIDE);
        SetWindowTextW(driver, Get(restore ? IDS_USB_RESTORE_DRIVER : IDS_USB_SWITCH_DRIVER).c_str());
        EnableWindow(driver, driverAction && !active && !busy);
        HWND action = GetDlgItem(window, IDOK);
        SetWindowTextW(action, Get(active ? IDS_USB_DISCONNECT : IDS_USB_CONNECT).c_str());
        EnableWindow(action, !busy && (active || (idle && d && Supported(*d) && running)));
        caution = failed || status.state == State::Failed || status.state == State::Offline || !running;
        if (busy) note = Get(IDS_SYS_READING);
        else if (failed) note = error.empty() ? Get(IDS_USB_FAILED) : error;
        else if (active) {
            note = Get(connected ? IDS_USB_CONNECTED : IDS_APK_CONNECTING);
            for (const auto& attached : inventory) {
                if (!attached.path.empty() && attached.path == status.path) {
                    note = Cells(attached)[0] + L"\n" + note;
                    break;
                }
            }
        } else if (!running) note = Get(IDS_USB_START_WSA);
        else if (status.state == State::Offline) note = Get(IDS_USB_OFFLINE);
        else if (status.state == State::Failed) note = Get(IDS_USB_FAILED);
        else if (devices.empty()) note = Get(IDS_USB_EMPTY);
        else if (d) {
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
            if (!all && !Supported(d) && d.kind != Usb::Kind::NeedsDriver && !Usb::HasDriverBackup(d)) continue;
            auto cells = Cells(d);
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(devices.size());
            item.pszText = cells[0].data();
            const int i = ListView_InsertItem(list, &item);
            if (i < 0) continue;
            devices.push_back(d);
            for (int j = 1; j < 4; ++j) ListView_SetItemText(list, i, j, cells[j].data());
            if (!path.empty() && d.path == path)
                ListView_SetItemState(list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
        populating = false;
        Update();
    }

    void Work(std::function<std::wstring()> operation = {}) {
        if (busy) {
            // Closing the confirmation activates this window, and activation starts a refresh:
            // Connect or a driver switch must run right after it, not get lost.
            if (operation) queued = std::move(operation);
            else again = true;
            return;
        }
        busy = true;
        failed = false;
        Update();
        const auto target = window;
        probe = std::jthread([this, target, operation = std::move(operation)] {
            Probe data{{}, {}, false, operation ? operation() : std::wstring()};
            data.status = Usb::Query();
            data.running = Guest::FindWsaVm().has_value();
            data.devices = Usb::Enumerate();
            std::stable_partition(data.devices.begin(), data.devices.end(), Supported);
            {
                std::lock_guard lock(mailboxLock);
                mailbox = std::move(data);
            }
            PostMessageW(target, kProbeDone, 0, 0);
        });
    }

    void Complete() {
        std::optional<Probe> data;
        {
            std::lock_guard lock(mailboxLock);
            data = std::exchange(mailbox, {});
        }
        if (!data) return;
        busy = false;
        running = data->running;
        status = std::move(data->status);
        inventory = std::move(data->devices);
        error = std::move(data->error);
        failed = !error.empty();
        Populate();
        if (auto next = std::exchange(queued, {})) {
            again = false;
            Work(std::move(next));
        } else if (std::exchange(again, false) && !failed) Work();
    }

    void Action() {
        if (busy) return;
        if (status.state == State::Connected || status.state == State::Connecting) {
            Work([] { return Usb::Disconnect() ? std::wstring() : Get(IDS_USB_FAILED); });
        } else {
            const auto* selected = Selected();
            if (!selected || !Supported(*selected) || !running || status.state == State::Offline) return;
            const auto d = *selected;  // The confirmation runs a nested message loop.
            const auto cells = Cells(d);
            if (!Confirm(window, Get(IDS_USB_CONFIRM), cells[0] + L"\n" + cells[1] + L"   ·   " + cells[2] +
                         L"\n\n" + Get(IDS_USB_NOTICE), Get(IDS_USB_CONNECT))) return;
            Work([d] { return Usb::Connect(d) ? std::wstring() : Get(IDS_USB_FAILED); });
        }
    }

    void DriverAction() {
        const auto* selected = Selected();
        if (!selected || busy || status.state == State::Connecting || status.state == State::Connected) return;
        const auto d = *selected;
        const bool restore = Usb::HasDriverBackup(d);
        if (!restore && d.kind != Usb::Kind::NeedsDriver) return;
        const auto title = Get(restore ? IDS_USB_RESTORE_DRIVER : IDS_USB_SWITCH_DRIVER);
        if (!Confirm(window, title, d.name + L"\n\n" + Get(IDS_USB_DRIVER_NOTICE), title)) return;
        Work([d, restore] {
            auto result = restore ? Usb::RestoreDriver(d) : Usb::SwitchDriver(d);
            return result ? std::wstring() : std::move(result.error());
        });
    }

    void Layout(RECT r, HFONT font) override {
        if (!height) return;
        const UINT dpi = GetDpiForWindow(window);
        fonts.Create(dpi);
        const int width = r.right - r.left;
        const int h = MulDiv(24, dpi, 96);
        for (HWND control : {list, ListView_GetHeader(list), filter, driver})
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
        const int driverWidth = std::max(static_cast<int>(TextWidth(fonts, Font::Body, Get(IDS_USB_SWITCH_DRIVER))),
                                         static_cast<int>(TextWidth(fonts, Font::Body, Get(IDS_USB_RESTORE_DRIVER)))) + fonts.S(30);
        MoveWindow(driver, r.right - driverWidth, r.bottom - h, driverWidth, h, TRUE);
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
        driver = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 1, 1,
            dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_USB_DRIVER)), GetModuleHandleW(nullptr), nullptr);
        controls = {list, filter, driver};
        background.reset(CreateSolidBrush(ToColorRef(Color::OpaqueBase)));
        const bool dark = DarkTheme();
        SetWindowTheme(filter, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        SetWindowTheme(list, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        SetWindowTheme(ListView_GetHeader(list), dark ? L"DarkMode_ItemsView" : L"Explorer", nullptr);
        SetWindowSubclass(ListView_GetHeader(list), PaintControl, IDC_USB_LIST, reinterpret_cast<DWORD_PTR>(&fonts));
        SetWindowSubclass(filter, PaintControl, IDC_USB_SHOW_ALL, reinterpret_cast<DWORD_PTR>(&fonts));
        SetWindowSubclass(list, PaintListBackground, IDC_USB_LIST, reinterpret_cast<DWORD_PTR>(&fonts));
        const auto surface = Graphics::Get().GdiSurface(Color::Card);
        ListView_SetBkColor(list, surface);
        ListView_SetTextBkColor(list, surface);
        ListView_SetTextColor(list, ToColorRef(Color::Text));
        // No LVS_EX_DOUBLEBUFFER: the buffered paint fills the background itself, never asking
        // WM_ERASEBKGND. Rows and background both go through Paint, which buffers already.
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_LABELTIP);
        auto columns = Columns();
        for (int i = 0; i < 4; ++i) {
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT;
            column.pszText = columns[i].data();
            ListView_InsertColumn(list, i, &column);
        }
        changed.reset(CreateEventW(nullptr, FALSE, FALSE, Usb::kUsbChangedEvent));
        if (changed) RegisterWaitForSingleObject(&wait, changed.get(), &OnChanged, window, INFINITE, WT_EXECUTEDEFAULT);
        DEV_BROADCAST_DEVICEINTERFACE_W notification{};
        notification.dbcc_size = sizeof notification;
        notification.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        pnp = RegisterDeviceNotificationW(window, &notification, DEVICE_NOTIFY_WINDOW_HANDLE | DEVICE_NOTIFY_ALL_INTERFACE_CLASSES);
        Work();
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
        case kChanged: Work(); return 0;
        case kProbeDone: Complete(); return 0;
        case WM_DEVICECHANGE:
            if (wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE || wParam == DBT_DEVNODES_CHANGED) Work();
            return std::nullopt;
        case WM_ACTIVATE:
            if (LOWORD(wParam) != WA_INACTIVE && list) Work();
            return std::nullopt;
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
            case kDialogExtra: Work(); return 0;
            case IDC_USB_DRIVER: if (HIWORD(wParam) == BN_CLICKED) DriverAction(); return 0;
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
