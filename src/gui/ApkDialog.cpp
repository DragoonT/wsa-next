// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <CommCtrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <Shlwapi.h>
#include <wrl/client.h>
#include "gui/ApkDialog.h"
#include "apk/Bundle.h"
#include "apk/Transfer.h"
#include "install/Package.h"
#include "resources/resource.h"
#include "support/Config.h"
#include "support/Text.h"
#include "thumbnail/ApkIcon.h"
#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shlwapi.lib")

namespace WN::Ui {
namespace {

constexpr int kInstallButton = 100, kOpenButton = 101;
constexpr UINT kProgressMessage = WM_APP + 1, kDoneMessage = WM_APP + 2;
constexpr UINT_PTR kSubclassId = 1;

// What the file is to the app installed in Android: not installed (or Android not running), a
// newer version, the same one, an older one (which Android refuses).
enum class Kind { New, Update, Same, Older };

std::wstring VersionText(const std::wstring& name, std::uint64_t code) {
    return name.empty() ? std::to_wstring(code) : Text::Format(IDS_APK_VERSION, name, code);
}

struct Session {
    Apk::Bundle bundle;
    Kind kind = Kind::New;
    HICON icon = nullptr;
    std::atomic<HWND> window{nullptr};
    std::jthread worker;
    // Written by the worker, read on the dialog's thread.
    std::mutex lock;
    Apk::Stage stage = Apk::Stage::Connecting;
    std::uint64_t done = 0, total = 0;
    std::optional<Result<std::wstring>> result;
    // Shown by the dialog: they live as long as it.
    std::wstring title, instruction, content, installText, openText;
    Apk::Stage shownStage = Apk::Stage::Connecting;
    int shownPercent = -1;
    bool installed = false;
    bool started = false;  // the worker ran (the dialog's thread only)
    TASKDIALOG_BUTTON buttons[1]{};
    TASKDIALOGCONFIG page{};
};

HRESULT CALLBACK OnEvent(HWND window, UINT notification, WPARAM wParam, LPARAM, LONG_PTR data);

void Base(Session& s, TASKDIALOGCONFIG& page) {
    page = {};
    page.cbSize = sizeof page;
    page.hInstance = GetModuleHandleW(nullptr);
    page.dwFlags = TDF_USE_HICON_MAIN | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_SIZE_TO_CONTENT;
    page.hMainIcon = s.icon;
    page.pszWindowTitle = s.title.c_str();
    page.pfCallback = OnEvent;
    page.lpCallbackData = reinterpret_cast<LONG_PTR>(&s);
}

void ShowProgressPage(Session& s, HWND window) {
    Base(s, s.page);
    s.instruction = Text::Format(s.kind == Kind::Update ? IDS_APK_UPDATING : IDS_APK_INSTALLING, s.bundle.label);
    s.content = Text::Get(IDS_APK_CONNECTING);
    s.page.dwFlags |= TDF_SHOW_MARQUEE_PROGRESS_BAR;
    s.page.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    s.page.pszMainInstruction = s.instruction.c_str();
    s.page.pszContent = s.content.c_str();
    SendMessageW(window, TDM_NAVIGATE_PAGE, 0, reinterpret_cast<LPARAM>(&s.page));
}

void ShowResultPage(Session& s, HWND window) {
    Base(s, s.page);
    const Result<std::wstring>& result = *s.result;
    s.installed = result.has_value();
    if (s.installed) {
        s.instruction = Text::Format(s.kind == Kind::Update ? IDS_APK_UPDATED : IDS_APK_DONE, s.bundle.label);
        s.content = Text::Get(IDS_APK_DONE_TEXT);
        s.buttons[0] = {kOpenButton, s.openText.c_str()};
        s.page.cButtons = 1;
        s.page.pButtons = s.buttons;
        s.page.nDefaultButton = kOpenButton;
    } else {
        s.page.dwFlags &= ~TDF_USE_HICON_MAIN;
        s.page.pszMainIcon = TD_ERROR_ICON;
        s.instruction = Text::Format(IDS_APK_FAILED, s.bundle.label);
        s.content = result.error();
    }
    s.page.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    s.page.pszMainInstruction = s.instruction.c_str();
    s.page.pszContent = s.content.c_str();
    SendMessageW(window, TDM_NAVIGATE_PAGE, 0, reinterpret_cast<LPARAM>(&s.page));
}

// The worker's news, on the dialog's thread.
void ShowProgress(Session& s, HWND window) {
    Apk::Stage stage;
    std::uint64_t done = 0, total = 0;
    {
        std::lock_guard guard(s.lock);
        stage = s.stage;
        done = s.done;
        total = s.total;
    }
    const bool newStage = stage != s.shownStage;
    s.shownStage = stage;
    if (stage == Apk::Stage::Sending) {
        const int percent = total ? static_cast<int>(done * 100 / total) : 0;
        if (newStage) {
            SendMessageW(window, TDM_SET_MARQUEE_PROGRESS_BAR, FALSE, 0);
            SendMessageW(window, TDM_SET_PROGRESS_BAR_RANGE, 0, MAKELPARAM(0, 100));
        }
        if (percent == s.shownPercent && !newStage) return;
        s.shownPercent = percent;
        SendMessageW(window, TDM_SET_PROGRESS_BAR_POS, percent, 0);
        s.content = Text::Format(IDS_APK_SENDING, FormatBytes(done), FormatBytes(total));
    } else {
        if (!newStage) return;
        SendMessageW(window, TDM_SET_MARQUEE_PROGRESS_BAR, TRUE, 0);
        SendMessageW(window, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 0);
        s.content = Text::Get(stage == Apk::Stage::StartingAndroid ? IDS_APK_STARTING : stage == Apk::Stage::Installing ? IDS_APK_PM : IDS_APK_CONNECTING);
    }
    SendMessageW(window, TDM_SET_ELEMENT_TEXT, TDE_CONTENT, reinterpret_cast<LPARAM>(s.content.c_str()));
}

LRESULT CALLBACK Subclass(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR data) {
    auto& s = *reinterpret_cast<Session*>(data);
    if (message == kProgressMessage) {
        ShowProgress(s, window);
        return 0;
    }
    if (message == kDoneMessage) {
        if (s.worker.joinable()) s.worker.join();
        ShowResultPage(s, window);
        return 0;
    }
    return DefSubclassProc(window, message, wParam, lParam);
}

void Start(Session& s) {
    s.worker = std::jthread([&s](std::stop_token stop) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto result = Apk::Install(
            s.bundle,
            [&s](Apk::Stage stage, std::uint64_t done, std::uint64_t total) {
                {
                    std::lock_guard guard(s.lock);
                    s.stage = stage;
                    s.done = done;
                    s.total = total;
                }
                if (const HWND w = s.window.load()) PostMessageW(w, kProgressMessage, 0, 0);
            },
            stop);
        {
            std::lock_guard guard(s.lock);
            s.result = std::move(result);
        }
        if (SUCCEEDED(com)) CoUninitialize();
        if (const HWND w = s.window.load(); w && !stop.stop_requested()) PostMessageW(w, kDoneMessage, 0, 0);
    });
}

HRESULT CALLBACK OnEvent(HWND window, UINT notification, WPARAM wParam, LPARAM, LONG_PTR data) {
    auto& s = *reinterpret_cast<Session*>(data);
    switch (notification) {
    case TDN_CREATED:
        s.window = window;
        SetWindowSubclass(window, Subclass, kSubclassId, reinterpret_cast<DWORD_PTR>(&s));
        break;
    case TDN_DESTROYED:
        s.window = nullptr;
        RemoveWindowSubclass(window, Subclass, kSubclassId);
        break;
    case TDN_NAVIGATED:
        if (!s.started) {  // the progress page; the result page comes later
            s.started = true;
            SendMessageW(window, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 0);
            Start(s);
        }
        break;
    case TDN_BUTTON_CLICKED:
        if (wParam == kInstallButton) {
            ShowProgressPage(s, window);
            return S_FALSE;
        }
        if (wParam == kOpenButton) (void)Install::LaunchApp(s.bundle.package);
        if (wParam == IDCANCEL && s.worker.joinable()) s.worker.request_stop();  // the dialog closes; joined below
        break;
    default:
        break;
    }
    return S_OK;
}

void ShowError(const std::wstring& title, const std::wstring& instruction, const std::wstring& text) {
    TASKDIALOGCONFIG page{};
    page.cbSize = sizeof page;
    page.hInstance = GetModuleHandleW(nullptr);
    page.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;  // Esc and the title bar's X close it too
    page.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    page.pszWindowTitle = title.c_str();
    page.pszMainIcon = TD_ERROR_ICON;
    page.pszMainInstruction = instruction.c_str();
    page.pszContent = text.c_str();
    TaskDialogIndirect(&page, nullptr, nullptr, nullptr);
}

// The app's own icon, drawn as Explorer's thumbnail of the file (thumbnail/ApkIcon.h) and as WSA
// shows the app once installed; nullptr when the file has none that can be drawn.
HICON AppIcon(const std::wstring& file, int size) {
    Microsoft::WRL::ComPtr<IStream> stream;
    if (size <= 0 || FAILED(SHCreateStreamOnFileEx(file.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE,
                                                   nullptr, stream.GetAddressOf())))
        return nullptr;
    const std::vector<std::uint8_t> pixels = Thumbnail::RenderIcon(stream.Get(), static_cast<UINT>(size));
    if (pixels.empty()) return nullptr;
    // An icon with an alpha channel: the colours top row first, as RenderIcon gives them (straight
    // alpha), and an empty mask, which an icon with alpha does not use.
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB};
    void* bits = nullptr;
    const HBITMAP color = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    const std::vector<BYTE> empty(static_cast<std::size_t>((size + 15) / 16 * 2) * static_cast<std::size_t>(size));
    const HBITMAP mask = CreateBitmap(size, size, 1, 1, empty.data());
    HICON icon = nullptr;
    if (color && mask && bits) {
        std::memcpy(bits, pixels.data(), pixels.size());
        ICONINFO parts{TRUE, 0, 0, mask, color};
        icon = CreateIconIndirect(&parts);
    }
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    return icon;
}

// Without the background host, Android is reached only as administrator (an unsigned build runs
// no host): this file again, after a UAC prompt.
bool RelaunchElevated(const std::wstring& file) {
    const std::wstring self = ModulePath(), arguments = std::format(L"open-apk \"{}\"", file);
    SHELLEXECUTEINFOW info{sizeof info};
    info.fMask = SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = self.c_str();
    info.lpParameters = arguments.c_str();
    info.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&info) != FALSE;
}

}  // namespace

int InstallApkDialog(const std::wstring& file) {
    const std::wstring title = Text::Get(IDS_APK_TITLE);
    auto bundle = Apk::Bundle::Open(file);
    if (!bundle) {
        ShowError(title, Text::Format(IDS_APK_UNREADABLE, std::filesystem::path(file).filename().wstring()), bundle.error());
        return 1;
    }
    if (!IsElevated() && !Apk::HostListening()) return RelaunchElevated(file) ? 0 : 1;

    Session s;
    s.bundle = std::move(*bundle);
    s.title = title;
    s.installText = Text::Get(IDS_APK_INSTALL);
    s.openText = Text::Get(IDS_APK_OPEN);
    // The app's icon; WSA-Next's when the file has none.
    s.icon = AppIcon(file, GetSystemMetrics(SM_CXICON));
    if (!s.icon) LoadIconWithScaleDown(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP), GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), &s.icon);
    s.content = Text::Format(IDS_APK_DETAILS, s.bundle.package, VersionText(s.bundle.versionName, s.bundle.versionCode), FormatBytes(s.bundle.TotalBytes()));
    if (s.bundle.ApkCount() > 1) s.content += L"\n" + Text::Format(IDS_APK_SPLITS, s.bundle.ApkCount() - 1);  // beside the base APK
    if (s.bundle.ObbCount() > 0) s.content += L"\n" + Text::Format(IDS_APK_OBB, s.bundle.ObbCount());

    // Already installed? Asked only while Android runs; otherwise the question stays a plain one.
    bool known = false;
    const auto installed = Apk::QueryInstalled(s.bundle.package, known);
    if (installed) {
        s.content += L"\n" + Text::Format(IDS_APK_INSTALLED_VERSION, VersionText(installed->name, installed->code));
        s.kind = s.bundle.versionCode > installed->code ? Kind::Update : s.bundle.versionCode == installed->code ? Kind::Same : Kind::Older;
    }
    Base(s, s.page);
    s.page.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    switch (s.kind) {
    case Kind::New: s.instruction = Text::Format(IDS_APK_QUESTION, s.bundle.label); break;
    case Kind::Update:
        s.instruction = Text::Format(IDS_APK_UPDATE_QUESTION, s.bundle.label);
        s.installText = Text::Get(IDS_APK_UPDATE);
        break;
    case Kind::Same:
        s.instruction = Text::Format(IDS_APK_SAME_QUESTION, s.bundle.label);
        s.installText = Text::Get(IDS_APK_REINSTALL);
        break;
    case Kind::Older:
        // Android refuses it (a lower version code): nothing is sent.
        s.instruction = Text::Format(IDS_APK_OLDER_QUESTION, s.bundle.label);
        s.content += L"\n\n" + Text::Get(IDS_APK_OLDER_TEXT);
        s.page.dwFlags &= ~TDF_USE_HICON_MAIN;
        s.page.pszMainIcon = TD_WARNING_ICON;
        s.page.dwCommonButtons = TDCBF_CLOSE_BUTTON;
        break;
    }
    if (s.kind != Kind::Older) {
        s.buttons[0] = {kInstallButton, s.installText.c_str()};
        s.page.cButtons = 1;
        s.page.pButtons = s.buttons;
        s.page.nDefaultButton = kInstallButton;
    }
    s.page.pszMainInstruction = s.instruction.c_str();
    s.page.pszContent = s.content.c_str();
    int button = 0;
    const HRESULT shown = TaskDialogIndirect(&s.page, &button, nullptr, nullptr);
    if (s.worker.joinable()) {
        s.worker.request_stop();
        s.worker.join();
    }
    if (s.icon) DestroyIcon(s.icon);
    if (FAILED(shown)) return 1;
    return s.installed ? 0 : s.result ? 1 : 4;
}

}  // namespace WN::Ui
