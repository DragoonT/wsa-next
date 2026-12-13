// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "keymap/Pad.h"
#include "support/Handle.h"
#include <Windows.h>
#include <dbt.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>

#pragma comment(lib, "dinput8.lib")
#pragma comment(lib, "dxguid.lib")

namespace WN::Keymap {
namespace {

using Microsoft::WRL::ComPtr;
constexpr wchar_t kClass[] = L"WSA-Next.Gamepad";
constexpr LONG kAxisMax = 32767;
constexpr float kDeadZone = 0.18f;
constexpr DWORD kBuffer = 128;
constexpr auto kHatMask = std::uint64_t{15} << 32;

struct Axes {
    DWORD x = 0, y = 0;
    bool present = false;
};

struct Reader {
    const std::function<void(const PadState&)>& changed;
    KernelHandle signal{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    ComPtr<IDirectInput8W> input;
    ComPtr<IDirectInputDevice8W> device;
    HWND window = nullptr;
    GUID id{};
    Axes left, right;
    PadState last;
    bool devicesChanged = true;
    bool hasHat = false;

    void Publish(PadState state) {
        if (state == last) return;
        last = state;
        changed(state);
    }

    void Drop() {
        if (device) {
            device->Unacquire();
            device->SetEventNotification(nullptr);
            device.Reset();
        }
        Publish({});
    }

    bool Open(const DIDEVICEINSTANCEW& info) {
        ComPtr<IDirectInputDevice8W> next;
        if (FAILED(input->CreateDevice(info.guidInstance, next.GetAddressOf(), nullptr)) ||
            FAILED(next->SetDataFormat(&c_dfDIJoystick2)) ||
            FAILED(next->SetCooperativeLevel(window, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE))) return false;
        DIDEVCAPS caps{sizeof caps};
        // A driver whose data format needs Poll cannot be serviced by notifications alone.
        if (FAILED(next->GetCapabilities(&caps)) || (caps.dwFlags & DIDC_POLLEDDATAFORMAT)) return false;
        const auto configure = [&](DWORD offset) {
            DIDEVICEOBJECTINSTANCEW object{sizeof object};
            if (FAILED(next->GetObjectInfo(&object, offset, DIPH_BYOFFSET))) return false;
            DIPROPRANGE range{{sizeof range, sizeof(DIPROPHEADER), offset, DIPH_BYOFFSET}, -kAxisMax, kAxisMax};
            return SUCCEEDED(next->SetProperty(DIPROP_RANGE, &range.diph));
        };
        left = {DIJOFS_X, DIJOFS_Y, configure(DIJOFS_X) && configure(DIJOFS_Y)};
        right = {DIJOFS_RX, DIJOFS_RY, configure(DIJOFS_RX) && configure(DIJOFS_RY)};
        // Different HID descriptors use different names for their second stick.
        if (!right.present) right = {DIJOFS_Z, DIJOFS_RZ, configure(DIJOFS_Z) && configure(DIJOFS_RZ)};
        if (!left.present && !right.present && caps.dwButtons == 0 && caps.dwPOVs == 0) return false;
        // The event may stand for several reports. Buffer them to keep short button presses.
        DIPROPDWORD buffer{{sizeof buffer, sizeof(DIPROPHEADER), 0, DIPH_DEVICE}, kBuffer};
        if (FAILED(next->SetProperty(DIPROP_BUFFERSIZE, &buffer.diph))) return false;
        hasHat = caps.dwPOVs != 0;
        if (FAILED(next->SetEventNotification(signal.get()))) return false;
        if (FAILED(next->Acquire())) {
            next->SetEventNotification(nullptr);
            return false;
        }
        id = info.guidInstance;
        device = std::move(next);
        return true;
    }

    static BOOL CALLBACK Visit(const DIDEVICEINSTANCEW* info, void* context) {
        auto& self = *static_cast<Reader*>(context);
        return self.Open(*info) ? DIENUM_STOP : DIENUM_CONTINUE;
    }

    void Read() {
        if (std::exchange(devicesChanged, false)) {
            if (device && input->GetDeviceStatus(id) != DI_OK) Drop();
            if (!device) input->EnumDevices(DI8DEVCLASS_GAMECTRL, Visit, this, DIEDFL_ATTACHEDONLY);
        }
        if (!device) return;
        std::array<DIDEVICEOBJECTDATA, kBuffer> buffered;
        DWORD count = kBuffer;
        HRESULT events = device->GetDeviceData(sizeof(DIDEVICEOBJECTDATA), buffered.data(), &count, 0);
        DIJOYSTATE2 raw{};
        HRESULT result = device->GetDeviceState(sizeof raw, &raw);
        if (result == DIERR_INPUTLOST || result == DIERR_NOTACQUIRED) {
            if (SUCCEEDED(device->Acquire())) {
                count = kBuffer;
                events = device->GetDeviceData(sizeof(DIDEVICEOBJECTDATA), buffered.data(), &count, 0);
                result = device->GetDeviceState(sizeof raw, &raw);
            }
        }
        if (FAILED(result)) { Drop(); return; }
        if (events == DI_OK) {
            for (DWORD i = 0; i < count; ++i) {
                const auto& change = buffered[i];
                PadState state = last;
                if (change.dwOfs >= DIJOFS_BUTTON(0) && change.dwOfs <= DIJOFS_BUTTON(31)) {
                    const auto bit = std::uint64_t{1} << (change.dwOfs - DIJOFS_BUTTON(0));
                    if (change.dwData & 0x80) state.buttons |= bit;
                    else state.buttons &= ~bit;
                } else if (hasHat && change.dwOfs == DIJOFS_POV(0)) {
                    state.buttons = (state.buttons & ~kHatMask) | PadHat(change.dwData);
                }
                Publish(state);
            }
        }
        const auto get = [&](DWORD offset) {
            LONG value = 0;
            std::memcpy(&value, reinterpret_cast<const char*>(&raw) + offset, sizeof value);
            return static_cast<float>(std::clamp(value, -kAxisMax, kAxisMax)) / static_cast<float>(kAxisMax);
        };
        PadState state;
        if (left.present) state.left = PadOffset(get(left.x), get(left.y), kDeadZone);
        if (right.present) state.right = PadOffset(get(right.x), get(right.y), kDeadZone);
        for (unsigned i = 0; i < 32; ++i)
            if (raw.rgbButtons[i] & 0x80) state.buttons |= std::uint64_t{1} << i;
        if (hasHat) state.buttons |= PadHat(raw.rgdwPOV[0]);
        Publish(state);
    }
};

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    // A hidden top-level window receives PnP's node-change broadcast. A message-only window does not.
    if (message == WM_DEVICECHANGE && wp == DBT_DEVNODES_CHANGED) {
        if (auto* reader = reinterpret_cast<Reader*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) {
            reader->devicesChanged = true;
            SetEvent(reader->signal.get());
        }
        return TRUE;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

}  // namespace

PadStick PadOffset(float x, float y, float deadZone) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y) || deadZone < 0 || deadZone >= 1) return {};
    const float magnitude = std::hypot(x, y);
    if (magnitude <= deadZone) return {};
    const float scale = (std::min(magnitude, 1.0f) - deadZone) / ((1.0f - deadZone) * magnitude);
    return {x * scale, y * scale};
}

std::uint64_t PadHat(unsigned value) noexcept {
    if (value >= 36000) return 0;
    const unsigned octant = ((value + 2250) / 4500) % 8;
    const unsigned direction = octant / 2;
    const auto bit = [](unsigned index) { return std::uint64_t{1} << (32 + index); };
    return bit(direction) | (octant % 2 ? bit((direction + 1) % 4) : 0);
}

void RunPad(std::stop_token stop, const std::function<void(const PadState&)>& changed) {
    Reader reader{changed};
    const KernelHandle stopped(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!reader.signal || !stopped) return;
    const std::stop_callback onStop(stop, [&] { SetEvent(stopped.get()); });
    if (stop.stop_requested()) return;
    if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W,
                                  reinterpret_cast<void**>(reader.input.GetAddressOf()), nullptr))) return;
    static const ATOM windowClass = [] {
        WNDCLASSW cls{};
        cls.lpfnWndProc = WindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = kClass;
        return RegisterClassW(&cls);
    }();
    if (!windowClass) return;
    reader.window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kClass, L"", WS_POPUP, 0, 0, 0, 0,
                                    nullptr, nullptr, GetModuleHandleW(nullptr), &reader);
    if (!reader.window) return;
    SetEvent(reader.signal.get());  // enumerate once when starting, then only on a device-change wake
    const HANDLE handles[] = {stopped.get(), reader.signal.get()};
    for (;;) {
        const DWORD wait = MsgWaitForMultipleObjectsEx(2, handles, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (wait == WAIT_OBJECT_0 + 1) reader.Read();
        else if (wait == WAIT_OBJECT_0 + 2) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                DispatchMessageW(&msg);
                if (stop.stop_requested()) break;
            }
        } else break;
    }
    reader.Drop();
    DestroyWindow(reader.window);
}

}  // namespace WN::Keymap
