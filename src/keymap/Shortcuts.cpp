// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wincodec.h>
#include "keymap/Shortcuts.h"
#include "bluetooth/Log.h"
#include "host/Host.h"
#include "host/LastWindow.h"
#include "keymap/Pad.h"
#include "resources/resource.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include "support/Text.h"
#include <wrl/client.h>
#include <algorithm>
#include <deque>
#include <format>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace WN::Keymap {
namespace {

using Microsoft::WRL::ComPtr;

// COM for the calling thread; one that runs it already (the window's) keeps its model.
class Com {
public:
    Com() : m_uninit(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {}
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() {
        if (m_uninit) CoUninitialize();
    }

private:
    bool m_uninit;
};

// Physical pixels on the calling thread while it lives (the game's rectangles are in them).
class PhysicalPixels {
public:
    PhysicalPixels() : m_old(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {}
    PhysicalPixels(const PhysicalPixels&) = delete;
    PhysicalPixels& operator=(const PhysicalPixels&) = delete;
    ~PhysicalPixels() {
        if (m_old) SetThreadDpiAwarenessContext(m_old);
    }

private:
    DPI_AWARENESS_CONTEXT m_old;
};

// A file name from the window's title: what Windows does not allow in one becomes a space.
std::wstring FileStem(HWND window, const std::wstring& package) {
    wchar_t title[256]{};
    GetWindowTextW(window, title, static_cast<int>(std::size(title)));
    std::wstring name = title;
    for (wchar_t& c : name)
        if (c < L' ' || wcschr(L"<>:\"/\\|?*", c)) c = L' ';
    name.erase(0, name.find_first_not_of(L' '));
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    return name.empty() ? package : name;
}

bool IsWsaClient(DWORD process) {
    const KernelHandle handle(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process));
    wchar_t path[MAX_PATH * 2];
    DWORD size = static_cast<DWORD>(std::size(path));
    if (!handle || !QueryFullProcessImageNameW(handle.get(), 0, path, &size)) return false;
    const wchar_t* name = wcsrchr(path, L'\\');
    return _wcsicmp(name ? name + 1 : path, L"WsaClient.exe") == 0;
}

// WsaClient's audio sessions on every playback device; with `managers`, also the session managers of
// those devices (for news of sessions opened later).
std::vector<ComPtr<ISimpleAudioVolume>> WsaSessions(IMMDeviceEnumerator* devices, std::vector<ComPtr<IAudioSessionManager2>>* managers) {
    std::vector<ComPtr<ISimpleAudioVolume>> found;
    ComPtr<IMMDeviceCollection> all;
    UINT count = 0;
    if (FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, all.GetAddressOf())) || FAILED(all->GetCount(&count))) return found;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessions;
        int n = 0;
        // A manager tells of new sessions only once its enumerator was asked for.
        if (FAILED(all->Item(i, device.GetAddressOf())) ||
            FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(manager.GetAddressOf()))) ||
            FAILED(manager->GetSessionEnumerator(sessions.GetAddressOf())) || FAILED(sessions->GetCount(&n)))
            continue;
        if (managers) managers->push_back(manager);
        for (int j = 0; j < n; ++j) {
            ComPtr<IAudioSessionControl> control;
            ComPtr<IAudioSessionControl2> owner;
            ComPtr<ISimpleAudioVolume> volume;
            DWORD process = 0;
            // S_OK only: AUDCLNT_S_NO_SINGLE_PROCESS is a session of several processes.
            if (FAILED(sessions->GetSession(j, control.GetAddressOf())) || FAILED(control.As(&owner)) || owner->GetProcessId(&process) != S_OK ||
                !IsWsaClient(process) || FAILED(control.As(&volume)))
                continue;
            found.push_back(std::move(volume));
        }
    }
    return found;
}

bool AnyPlaying(const std::vector<ComPtr<ISimpleAudioVolume>>& sessions) {
    return std::ranges::any_of(sessions, [](const ComPtr<ISimpleAudioVolume>& session) {
        BOOL muted = FALSE;
        return SUCCEEDED(session->GetMute(&muted)) && !muted;
    });
}

void Mute(const std::vector<ComPtr<ISimpleAudioVolume>>& sessions, bool muted) {
    for (const auto& session : sessions) session->SetMute(muted ? TRUE : FALSE, nullptr);
}

// News of a new audio session: the worker mutes it if it is WsaClient's (never in the callback,
// which runs on the audio service's thread).
class SessionNews final : public IAudioSessionNotification {
public:
    explicit SessionNews(HANDLE created) {
        HANDLE copy = nullptr;
        if (DuplicateHandle(GetCurrentProcess(), created, GetCurrentProcess(), &copy, EVENT_MODIFY_STATE, FALSE, 0)) m_created.reset(copy);
    }
    IFACEMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IAudioSessionNotification)) {
            *out = static_cast<IAudioSessionNotification*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_refs)); }
    IFACEMETHODIMP_(ULONG) Release() override {
        const auto refs = static_cast<ULONG>(InterlockedDecrement(&m_refs));
        if (!refs) delete this;
        return refs;
    }
    IFACEMETHODIMP OnSessionCreated(IAudioSessionControl*) override {
        if (m_created) SetEvent(m_created.get());
        return S_OK;
    }

private:
    ~SessionNews() = default;
    LONG m_refs = 1;
    KernelHandle m_created;
};

}  // namespace

std::optional<GameWindow> TopAndroidWindow() {
    const PhysicalPixels pixels;
    HWND found = GetForegroundWindow();
    if (!found || !Host::AndroidWindow(found) || IsIconic(found)) {
        found = nullptr;
        EnumWindows(  // from the top of the z-order down
            [](HWND window, LPARAM result) -> BOOL {
                if (!Host::AndroidWindow(window) || IsIconic(window)) return TRUE;
                *reinterpret_cast<HWND*>(result) = window;
                return FALSE;
            },
            reinterpret_cast<LPARAM>(&found));
    }
    return found ? MeasureGameWindow(found) : std::nullopt;
}

Result<std::filesystem::path> SaveScreenshot(const GameWindow& game, const std::filesystem::path& folder) {
    const PhysicalPixels pixels;
    const Com com;
    RECT client{};
    if (!IsWindow(game.window) || !GetClientRect(game.window, &client) || IsRectEmpty(&client)) return Fail(Text::Get(IDS_SCREENSHOT_GONE));
    // Android's part: below WsaClient's caption, as the keymapper measured it.
    const int top = std::clamp(static_cast<int>(game.content.top - game.client.top), 0, static_cast<int>(client.bottom) - 1);
    const UINT width = static_cast<UINT>(client.right), height = static_cast<UINT>(client.bottom - top);
    const UINT stride = width * 4;

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = client.right;
    info.bmiHeader.biHeight = -client.bottom;  // top-down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    const WindowDc screen(nullptr);
    const Gdi<HBITMAP> bitmap(CreateDIBSection(screen.get(), &info, DIB_RGB_COLORS, &bits, nullptr, 0));
    const MemoryDc dc(CreateCompatibleDC(screen.get()));
    if (!bitmap || !dc || !bits) return Fail(ErrorText(Text::Get(IDS_SCREENSHOT_CAPTURE), GetLastError()));
    {
        const SelectGuard select(dc.get(), bitmap.get());
        // PW_RENDERFULLCONTENT: what WsaClient draws with DirectComposition, too.
        if (!PrintWindow(game.window, dc.get(), PW_CLIENTONLY | PW_RENDERFULLCONTENT)) return Fail(Text::Get(IDS_SCREENSHOT_CAPTURE));
    }
    GdiFlush();

    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (!std::filesystem::is_directory(folder, ec)) return Fail(Text::Format(IDS_ERR_SCREENSHOT_FOLDER, folder.wstring()));
    SYSTEMTIME now{};
    GetLocalTime(&now);
    const std::wstring stem = std::format(L"{} {:04}-{:02}-{:02} {:02}-{:02}-{:02}", FileStem(game.window, game.package), now.wYear, now.wMonth,
                                          now.wDay, now.wHour, now.wMinute, now.wSecond);
    std::filesystem::path file = folder / (stem + L".png");
    for (int n = 2; std::filesystem::exists(file, ec); ++n) file = folder / std::format(L"{} ({}).png", stem, n);

    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> picture;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf()));
    // 32bppBGR: the alpha byte DirectComposition leaves behind is not looked at.
    if (SUCCEEDED(hr))
        hr = wic->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGR, stride, stride * height,
                                         static_cast<BYTE*>(bits) + static_cast<std::size_t>(top) * stride, picture.GetAddressOf());
    bool created = false;
    {
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        if (SUCCEEDED(hr)) hr = wic->CreateStream(stream.GetAddressOf());
        if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE);
        created = SUCCEEDED(hr);
        if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
        if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
        if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
        if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
        if (SUCCEEDED(hr)) hr = frame->SetSize(width, height);
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
        if (SUCCEEDED(hr)) hr = frame->WriteSource(picture.Get(), nullptr);  // converts to the format agreed on
        if (SUCCEEDED(hr)) hr = frame->Commit();
        if (SUCCEEDED(hr)) hr = encoder->Commit();
    }  // the file is closed here
    if (FAILED(hr)) {
        if (created) DeleteFileW(file.c_str());
        return Fail(ErrorText(Text::Format(IDS_SCREENSHOT_WRITE, file.wstring()), static_cast<unsigned long>(hr)));
    }
    return file;
}

Result<bool> SetWsaMuted(std::optional<bool> muted) {
    const Com com;
    ComPtr<IMMDeviceEnumerator> devices;
    if (const HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(devices.GetAddressOf())); FAILED(hr))
        return Fail(ErrorText(L"MMDeviceEnumerator", static_cast<unsigned long>(hr)));
    const auto sessions = WsaSessions(devices.Get(), nullptr);
    if (sessions.empty()) return Fail(Text::Get(IDS_MUTE_NO_SESSION));
    const bool now = muted.value_or(AnyPlaying(sessions));
    Mute(sessions, now);
    return now;
}

// The keys' thread: pictures and the mute, one after another; and while WSA is muted, the news of
// new audio sessions.
struct Shortcuts::Worker {
    struct Job {
        bool mute = false;
        GameWindow game;
    };
    std::mutex lock;
    std::deque<Job> jobs;  // under lock
    KernelHandle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    KernelHandle stop{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    KernelHandle created{CreateEventW(nullptr, FALSE, FALSE, nullptr)};  // a new audio session somewhere
    std::jthread thread;

    // The thread's own.
    bool muted = false;
    ComPtr<IMMDeviceEnumerator> devices;
    std::vector<ComPtr<IAudioSessionManager2>> watched;
    IAudioSessionNotification* news = nullptr;

    Worker() {
        thread = std::jthread([this] { Run(); });
    }
    ~Worker() {
        SetEvent(stop.get());
        thread = {};  // joins
    }

    void Queue(Job job) {
        {
            const std::lock_guard guard(lock);
            jobs.push_back(std::move(job));
        }
        SetEvent(wake.get());
    }

    void Run() {
        const PhysicalPixels pixels;
        const Com com;
        for (;;) {
            const HANDLE events[] = {stop.get(), wake.get(), created.get()};
            const DWORD woke = WaitForMultipleObjects(static_cast<DWORD>(std::size(events)), events, FALSE, INFINITE);
            if (woke == WAIT_OBJECT_0 + 2) {
                if (muted && devices) Mute(WsaSessions(devices.Get(), nullptr), true);
                continue;
            }
            if (woke != WAIT_OBJECT_0 + 1) break;
            std::deque<Job> taken;
            {
                const std::lock_guard guard(lock);
                taken.swap(jobs);
            }
            for (const Job& job : taken) job.mute ? ToggleMute() : Screenshot(job.game);
        }
        Unwatch();
    }

    void Screenshot(const GameWindow& game) {
        const auto saved = SaveScreenshot(game, Host::ScreenshotFolder());
        if (!saved) {
            Bt::Log("keymapper: no screenshot of {}: {}", ToUtf8(game.package), ToUtf8(saved.error()));
            HostNotice(Text::Get(IDS_TRAY_SCREENSHOT_FAILED), saved.error());
            return;
        }
        Bt::Log("keymapper: screenshot of {} saved: {}", ToUtf8(game.package), ToUtf8(saved->wstring()));
        HostNotice(Text::Get(IDS_TRAY_SCREENSHOT), Text::Format(IDS_TRAY_SCREENSHOT_TEXT, saved->filename().wstring()), saved->wstring());
    }

    // Muted when any of WsaClient's sessions plays, otherwise on again. With no session yet (Android
    // has played nothing), it turns the other way too: the first session comes muted.
    void ToggleMute() {
        if (!devices) {
            if (const HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(devices.GetAddressOf()));
                FAILED(hr)) {
                Bt::Log("keymapper: no audio devices to mute (0x{:08X})", static_cast<unsigned long>(hr));
                return;
            }
        }
        std::vector<ComPtr<IAudioSessionManager2>> managers;
        const auto sessions = WsaSessions(devices.Get(), &managers);
        muted = sessions.empty() ? !muted : AnyPlaying(sessions);
        Mute(sessions, muted);
        Unwatch();
        if (muted) Watch(managers);
        Bt::Log("keymapper: WSA {} ({} audio sessions)", muted ? "muted" : "sound on again", sessions.size());
        const std::wstring key = Host::MuteKey();
        HostNotice(Text::Get(muted ? IDS_TRAY_MUTED : IDS_TRAY_UNMUTED), Text::Format(muted ? IDS_TRAY_MUTED_TEXT : IDS_TRAY_UNMUTED_TEXT, key));
    }

    void Watch(const std::vector<ComPtr<IAudioSessionManager2>>& managers) {
        news = new SessionNews(created.get());
        for (const auto& manager : managers)
            if (SUCCEEDED(manager->RegisterSessionNotification(news))) watched.push_back(manager);
    }

    void Unwatch() {
        for (const auto& manager : watched) manager->UnregisterSessionNotification(news);
        watched.clear();
        if (news) news->Release();
        news = nullptr;
    }
};

Shortcuts::Shortcuts() : m_worker(std::make_unique<Worker>()) {}
Shortcuts::~Shortcuts() = default;

void Shortcuts::Screenshot(const GameWindow& game) { m_worker->Queue({false, game}); }
void Shortcuts::ToggleMute() { m_worker->Queue({true, {}}); }

Chord ShortcutChord(std::wstring_view name) {
    const Chord chord = ChordFromName(name);
    const unsigned key = chord.key;
    const bool usable = key && !PadKey(key) && !ModifierKey(key) && key != VK_MENU && key != VK_LMENU && key != VK_RMENU &&
                        key != VK_LBUTTON && key != VK_RBUTTON && key != VK_MBUTTON && key != VK_XBUTTON1 && key != VK_XBUTTON2 &&
                        !(key == 'K' && chord.mods == (kCtrl | kShift));  // the key map editor's
    return usable ? chord : Chord{};
}

}  // namespace WN::Keymap
