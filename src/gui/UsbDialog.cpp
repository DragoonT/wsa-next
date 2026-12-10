// In-process USB device selection. Device identities stay in memory only.
#include "gui/UsbDialog.h"
#include "gui/Dialogs.h"
#include "gui/Widgets.h"
#include "host/Guest.h"
#include "support/Common.h"
#include "support/Handle.h"
#include "support/Signature.h"
#include "support/Text.h"
#include <CommCtrl.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <algorithm>
#include <filesystem>
#include <format>
#include <regex>
#include <bit>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "uxtheme.lib")

namespace WN::Ui {
namespace {

using Text::Get;
constexpr UINT_PTR kTimer = 1;

struct Device {
    std::wstring bus, hardware, state, label, identity;
    std::wstring Name() const {
        std::wstring text = label;
        if (bus != L"-") text += L"   ·   " + bus;
        if (hardware != L"0000:0000") text += L"   ·   " + hardware;
        return text;
    }
};

// list returns TSV. Only validated, whitespace-free fields may go back to the module.
// The helper compares the identity again at attach, including after the UAC prompt.
bool ParseDevice(const std::wstring& row, Device& device) {
    static const std::wregex pattern(
        LR"((-|[1-9][0-9]?-[1-9][0-9]?)\t([0-9a-fA-F]{4}:[0-9a-fA-F]{4})\t(available|busy|blocked)\t([^\t\r\n]*)\t([0-9a-f]{64}))");
    std::wsmatch fields;
    if (row.size() > 2048 || !std::regex_match(row, fields, pattern)) return false;
    device = {fields[1], fields[2], fields[3], fields[4], fields[5]};
    if (device.bus == L"-" || device.hardware == L"0000:0000") device.state = L"blocked";
    if (device.label.empty()) device.label = Get(IDS_UNKNOWN);
    return true;
}

using Emit = void (__cdecl*)(void*, const wchar_t*);
using Run = int (__cdecl*)(const wchar_t*, const wchar_t*, const wchar_t*, const wchar_t*, Emit, void*);

std::filesystem::path UsbModule() {
    return std::filesystem::path(ModulePath()).parent_path() / L"USB/WsaUsb.dll";
}

// Keep NativeAOT loaded until process exit, including between device refreshes.
// Signed WSA-Next releases accept only their own publisher's module.
Result<Run> LoadUsb() {
    const auto path = UsbModule();
    FileHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!file) return Fail(Get(IDS_USB_ABSENT));
    if (Signature::Official() && Signature::CheckFile(path.c_str(), file.get()) != Signature::Origin::Official)
        return Fail(Get(IDS_USB_UNTRUSTED));
    const auto module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return Fail(ErrorText(Get(IDS_USB_FAILED), GetLastError()));
    auto entry = GetProcAddress(module, "WsaUsbRun");
    if (!entry) return Fail(Get(IDS_USB_FAILED));
    return std::bit_cast<Run>(entry);
}

int Invoke(const wchar_t* action, const Device& d, Emit emit, void* context) {
    static const auto run = LoadUsb();
    if (!run) {
        emit(context, (L"ERROR\t" + run.error()).c_str());
        return 1;
    }
    return (*run)(action, d.bus.c_str(), d.hardware.c_str(), d.identity.c_str(), emit, context);
}

// Nothing on the worker thread calls window APIs. Its state outlives a closed
// inventory window. A connection stays owned until the worker finishes cleanup.
struct Job {
    struct Reply {
        std::mutex lock;
        std::vector<std::wstring> rows;
        bool connected = false;
        std::optional<int> code;
        std::wstring failure;
    };
    std::shared_ptr<Reply> active;
    std::vector<std::wstring> rows;
    std::wstring error;
    bool connected = false;

    static void __cdecl EmitLine(void* context, const wchar_t* value) noexcept {
        auto& reply = *static_cast<Reply*>(context);
        std::lock_guard guard(reply.lock);
        const std::wstring_view line(value ? value : L"");
        if (line == L"CONNECTED") reply.connected = true;
        else if (line.starts_with(L"ERROR\t")) reply.failure = line.substr(6);
        else reply.rows.emplace_back(line);
    }

    void Start(const wchar_t* action, Device device = {}) {
        active = std::make_shared<Reply>();
        connected = false;
        rows.clear();
        error.clear();
        std::thread([action, d = std::move(device), result = active] {
            const auto code = Invoke(action, d, EmitLine, result.get());
            std::lock_guard guard(result->lock);
            result->code = code;
        }).detach();
    }

    bool Finished(int& code) {
        const auto result = active;
        std::lock_guard guard(result->lock);
        connected = result->connected;
        if (!result->code) return false;
        code = *result->code;
        rows = std::move(result->rows);
        error = result->failure.empty() ? Get(IDS_USB_FAILED) : std::move(result->failure);
        active.reset();
        return true;
    }
};

// UI-thread state. The worker owns only Reply, never a dialog or HWND.
struct Transfer {
    Job job;
    std::wstring name;
};
Transfer backgroundTransfer;

enum class Mode { Listing, Incompatible, Missing, Installing, Ready, Connecting, Connected, Releasing, Failed };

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
            const std::wstring labels[]{Get(IDS_USB_DESCRIPTION), Get(IDS_USB_PORT), L"VID:PID", Get(IDS_USB_STATE)};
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
    bool running = false;
    std::wstring hint;
    Mode mode = Mode::Listing;
    Job job, stop;
    Gdi<HBRUSH> background;
    bool table = false;
    std::vector<Device> devices;
    bool closing = false, returned = false;
    std::wstring activeName;

    const Device* Selected() const {
        const int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        if (row < 0 || static_cast<size_t>(row) >= devices.size() || devices[row].state != L"available") return nullptr;
        return &devices[row];
    }

    void Detail(const std::wstring& text) {
        note = text;
        InvalidateRect(window, nullptr, FALSE);
    }

    void Selection() {
        if (mode != Mode::Ready) return;
        const int i = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        EnableWindow(GetDlgItem(window, IDOK), running && Selected());
        caution = !running;
        if (!running) return Detail(Get(IDS_USB_START_WSA));
        Detail(i >= 0 && static_cast<size_t>(i) < devices.size() ? devices[i].Name() : hint);
    }

    bool ShowAll() const { return IsDlgButtonChecked(window, IDC_USB_SHOW_ALL) == BST_CHECKED; }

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
        constexpr int weights[]{54, 13, 17, 16};
        for (int i = 0; i < 4; ++i) ListView_SetColumnWidth(list, i, available * weights[i] / 100);
    }

    void Page(Mode next, UINT heading, std::wstring message, const std::wstring& detail = {}) {
        mode = next;
        const bool ready = mode == Mode::Ready;
        const bool install = mode == Mode::Missing;
        const bool connected = mode == Mode::Connected;
        const bool idle = ready || install || mode == Mode::Incompatible || mode == Mode::Failed;
        table = ready || install || mode == Mode::Incompatible;
        const int wanted = table || mode == Mode::Listing ? 224 : 0;
        if (height != wanted) {
            height = wanted;
            PostMessageW(window, kDialogRelayout, 0, 0);
        }
        ShowWindow(list, table ? SW_SHOW : SW_HIDE);
        ShowWindow(filter, table ? SW_SHOW : SW_HIDE);
        hint = message == Get(IDS_USB_HINT) ? L"" : message;
        caution = mode == Mode::Failed || mode == Mode::Incompatible;
        if (ready) Selection();
        else if (connected) Detail(Get(heading) + L"  " + message + L"\n" + detail);
        else Detail(Get(heading) + (message.empty() ? L"" : L"  " + message) + (detail.empty() ? L"" : L"  " + detail));
        ShowWindow(GetDlgItem(window, kDialogExtra), idle ? SW_SHOW : SW_HIDE);
        EnableWindow(GetDlgItem(window, IDCANCEL), mode != Mode::Installing && mode != Mode::Releasing);
        SetDlgItemTextW(window, IDOK, Get(install ? IDS_USB_INSTALL : connected ? IDS_USB_DISCONNECT : IDS_USB_CONNECT).c_str());
        ShowWindow(GetDlgItem(window, IDOK), ready || install || connected ? SW_SHOW : SW_HIDE);
        EnableWindow(GetDlgItem(window, IDOK), install || connected || (ready && running && Selected()));
        if (table) InvalidateRect(filter, nullptr, FALSE);
        if (ready && !devices.empty()) SetFocus(list);
        else if (idle || connected) SetFocus(GetDlgItem(window, connected || install ? IDOK : IDCANCEL));
    }

    void Fail(const std::wstring& why) {
        closing = false;
        Page(Mode::Failed, IDS_USB_ERROR, {}, why);
    }

    void Refresh(bool afterSession = false) {
        running = Guest::FindWsaVm().has_value();
        returned = afterSession;
        devices.clear();
        ListView_DeleteAllItems(list);
        Page(Mode::Listing, IDS_USB_LOADING, {});
        // Inventory labels follow the app language, not necessarily the Windows one.
        job.Start(L"list", Device{Text::Current()});
    }

    void Populate() {
        if (job.rows.empty()) return Fail(job.error);
        const auto* prior = Selected();
        const std::wstring identity = prior ? prior->identity : L"";
        table = false;
        ListView_DeleteAllItems(list);
        devices.clear();
        const bool all = ShowAll();
        const bool missing = job.rows.front() == L"MISSING";
        constexpr std::wstring_view prefix = L"INCOMPATIBLE\t";
        const bool incompatible = job.rows.front().starts_with(prefix);
        if (!missing && !incompatible && job.rows.front() != L"OK") return Fail(job.error);
        for (size_t index = 1; index < job.rows.size(); ++index) {
            Device device;
            if (!ParseDevice(job.rows[index], device)) return Fail(job.error);
            if (missing || incompatible) device.state = L"blocked";
            if (all || device.state == L"available") devices.push_back(std::move(device));
        }
        std::stable_partition(devices.begin(), devices.end(), [](const auto& d) { return d.state == L"available"; });
        for (auto& d : devices) {
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = ListView_GetItemCount(list);
            item.pszText = d.label.data();
            const int i = ListView_InsertItem(list, &item);
            auto status = Get(d.state == L"available" ? IDS_USB_AVAILABLE : d.state == L"busy" ? IDS_USB_BUSY : IDS_USB_BLOCKED);
            std::wstring dash = L"—";
            ListView_SetItemText(list, i, 1, d.bus == L"-" ? dash.data() : d.bus.data());
            ListView_SetItemText(list, i, 2, d.hardware == L"0000:0000" ? dash.data() : d.hardware.data());
            ListView_SetItemText(list, i, 3, status.data());
        }
        if (incompatible) return Page(Mode::Incompatible, IDS_USB_ERROR, job.rows.front().substr(prefix.size()));
        if (missing) return Page(Mode::Missing, IDS_USB_MISSING, Get(IDS_USB_DRIVER));
        const UINT hintId = devices.empty() ? (job.rows.size() > 1 ? IDS_USB_NONE_AVAILABLE : IDS_USB_EMPTY)
                                          : returned ? IDS_USB_RETURNED : IDS_USB_HINT;
        Page(Mode::Ready, IDS_USB_CHOOSE, Get(hintId));
        if (!identity.empty()) {
            for (int i = 0; i < static_cast<int>(devices.size()); ++i) {
                if (devices[i].identity != identity || devices[i].state != L"available") continue;
                ListView_SetItemState(list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                ListView_EnsureVisible(list, i, FALSE);
                break;
            }
        }
    }

    void Disconnect() {
        if (stop.active || mode == Mode::Releasing) return;
        stop.Start(L"disconnect");
        Page(Mode::Releasing, IDS_USB_RELEASING, {});
    }

    void Action() {
        if (mode == Mode::Connected) return Disconnect();
        if (mode == Mode::Missing) {
            Page(Mode::Installing, IDS_USB_INSTALLING, {});
            job.Start(L"install");
        } else if (mode == Mode::Ready) {
            const auto* d = Selected();
            if (!d) return;
            if (!Guest::FindWsaVm()) { running = false; return Selection(); }
            activeName = d->Name();
            if (!Confirm(window, Get(IDS_USB_CONFIRM), activeName + L"\n\n" + Get(IDS_USB_NOTICE), Get(IDS_USB_CONNECT))) return;
            if (!Guest::FindWsaVm()) { running = false; return Selection(); }
            Page(Mode::Connecting, IDS_USB_CONNECTING, activeName);
            job.Start(L"connect", *d);
        }
    }

    void Tick() {
        int code = 0;
        if (stop.active && stop.Finished(code) && code && job.active) {
            // Keep watching the original connection worker even on a failed stop request.
            closing = false;
            Page(Mode::Connected, IDS_USB_CONNECTED, stop.error, Get(IDS_USB_LOCAL));
        }
        if (!job.active) return;
        if (job.Finished(code)) {
            if (code) return Fail(job.error);
            if (closing) { mode = Mode::Ready; PostMessageW(window, WM_CLOSE, 0, 0); return; }
            if (mode == Mode::Listing) return Populate();
            if (mode == Mode::Installing) return Refresh();
            if (mode == Mode::Connecting) return Fail(job.error);
            return Refresh(true);
        }
        if (mode == Mode::Connecting && job.connected) {
            Page(Mode::Connected, IDS_USB_CONNECTED, activeName, Get(IDS_USB_ACTIVE));
            if (closing) return Disconnect();
        }
    }

    void Build(HWND dialog) override {
        window = dialog;
        fonts.Create(GetDpiForWindow(dialog));
        const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
        DwmSetWindowAttribute(dialog, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);
        list = CreateWindowExW(0, WC_LISTVIEWW, Get(IDS_USB_TITLE).c_str(),
            WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_OWNERDRAWFIXED | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER,
            0, 0, 1, 1, dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_USB_LIST)), GetModuleHandleW(nullptr), nullptr);
        filter = CreateWindowExW(0, L"BUTTON", Get(IDS_USB_SHOW_ALL).c_str(),
            WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 1, 1, dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_USB_SHOW_ALL)), GetModuleHandleW(nullptr), nullptr);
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
        std::wstring columns[]{Get(IDS_USB_DESCRIPTION), Get(IDS_USB_PORT), L"VID:PID", Get(IDS_USB_STATE)};
        for (int i = 0; i < 4; ++i) {
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT;
            column.pszText = columns[i].data();
            ListView_InsertColumn(list, i, &column);
        }
        SetTimer(dialog, kTimer, 150, nullptr);
        if (backgroundTransfer.job.active) {
            job = std::move(backgroundTransfer.job);
            activeName = std::move(backgroundTransfer.name);
            Page(Mode::Connected, IDS_USB_CONNECTED, activeName, Get(IDS_USB_ACTIVE));
            Tick();
        } else Refresh();
    }

    std::optional<LRESULT> Handle(UINT message, WPARAM wParam, LPARAM lParam) override {
        if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wParam) == IDCANCEL)) {
            if (mode == Mode::Installing || mode == Mode::Releasing) return 0;
            if (mode != Mode::Connecting) return std::nullopt;
            closing = true;
            return 0;
        }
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
            if (wParam == kTimer) Tick();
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
            const bool available = d.state == L"available";
            const bool selected = (draw.itemState & ODS_SELECTED) != 0;
            const bool hot = ListView_GetHotItem(list) == static_cast<int>(draw.itemID);
            const std::wstring values[]{d.label, d.bus == L"-" ? L"—" : d.bus,
                d.hardware == L"0000:0000" ? L"—" : d.hardware,
                Get(available ? IDS_USB_AVAILABLE : d.state == L"busy" ? IDS_USB_BUSY : IDS_USB_BLOCKED)};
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
            if (header->hwndFrom == list && header->code == LVN_ITEMCHANGED && table) Selection();
            return std::nullopt;
        }
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
            case IDC_USB_SHOW_ALL:
                if (HIWORD(wParam) == BN_CLICKED && !job.active && table) {
                    Populate();
                    SetFocus(filter);
                }
                return 0;
            case kDialogExtra: if (!job.active) Refresh(); return 0;
            case IDOK: if (IsWindowEnabled(GetDlgItem(window, IDOK))) Action(); return 0;
            }
        }
        return std::nullopt;
    }
};
}  // namespace

bool HasUsbHelper() {
    std::error_code ec;
    return std::filesystem::is_regular_file(UsbModule(), ec);
}

int UsbMaintenance(bool uninstall) {
    if (!IsElevated()) return ERROR_ELEVATION_REQUIRED;
    return Invoke(uninstall ? L"uninstall-local" : L"install-elevated", {}, [](void*, const wchar_t*) {}, nullptr);
}

bool UsbInBackground() {
    return backgroundTransfer.job.active != nullptr;
}

void CheckUsbBackground(HWND owner) {
    if (!UsbInBackground()) return;
    int code = 0;
    if (!backgroundTransfer.job.Finished(code)) return;
    KillTimer(owner, kUsbBackgroundTimer);
    backgroundTransfer.name.clear();
    if (code) {
        ShowWindow(owner, SW_SHOW);
        Inform(owner, Get(IDS_USB_ERROR), backgroundTransfer.job.error);
    } else if (!IsWindowVisible(owner)) {
        PostMessageW(owner, WM_CLOSE, 0, 0);
    }
}

void ShowUsbDialog(HWND owner) {
    KillTimer(owner, kUsbBackgroundTimer);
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
    spec.width = 680;
    spec.body = &session;
    RunDialog(owner, spec);
    if (session.mode == Mode::Connected && session.job.active)
        backgroundTransfer = {std::move(session.job), std::move(session.activeName)};
    if (UsbInBackground()) SetTimer(owner, kUsbBackgroundTimer, 500, nullptr);
}
}  // namespace WN::Ui
