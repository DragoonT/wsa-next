// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "usb/WinUsbDevice.h"
#include <algorithm>

#pragma comment(lib, "winusb.lib")

namespace WN::Usb {
namespace {

using Byte = std::uint8_t;
using Bytes = std::span<const Byte>;
constexpr Byte kDevice = 1, kConfiguration = 2, kInterface = 4, kEndpoint = 5;

unsigned Le16(Bytes bytes, std::size_t offset) {
    return bytes[offset] | (unsigned{bytes[offset + 1]} << 8);
}

bool BlockClass(Byte cls) {
    // All raw HID (keyboard/mouse included), storage, hubs, CDC/network, cameras and
    // wireless controllers are out of scope. Safe HID and serial have narrow backends.
    return cls == 0x02 || cls == 0x03 || cls == 0x08 || cls == 0x09 || cls == 0x0a ||
           cls == 0x0b || cls == 0x0e || cls == 0x11 || cls == 0xe0;  // 0x11: USB-C Billboard
}

template<class Fn>
bool Descriptors(Bytes config, Fn consume) {
    while (!config.empty()) {
        if (config.size() < 2 || config[0] < 2 || config[0] > config.size()) return false;
        const auto d = config.first(config[0]);
        if (!consume(d)) return false;
        config = config.subspan(d.size());
    }
    return true;
}

bool ReadDescriptor(WINUSB_INTERFACE_HANDLE handle, Byte type, std::vector<Byte>& out) {
    ULONG done = 0;
    return WinUsb_GetDescriptor(handle, type, 0, 0, out.data(), static_cast<ULONG>(out.size()), &done) &&
           done == out.size() && out[1] == type;
}

}  // namespace

WinUsbDevice::~WinUsbDevice() {
    for (auto it = m_interfaces.rbegin(); it != m_interfaces.rend(); ++it) {
        if (it->alternate != it->initial) WinUsb_SetCurrentAlternateSetting(it->handle, it->initial);
        WinUsb_Free(it->handle);
    }
}

bool WinUsbDevice::SafeConfiguration(Bytes config) {
    if (config.size() < 9 || config[0] != 9 || config[1] != kConfiguration || Le16(config, 2) != config.size() ||
        !config[4] || !config[5]) return false;
    bool inInterface = false;
    std::array<bool, 256> seen{};
    unsigned interfaces = 0;
    return Descriptors(config.subspan(9), [&](Bytes d) {
        switch (d[1]) {
        case kInterface:
            if (d.size() < 9 || BlockClass(d[5])) return false;
            inInterface = true;
            if (!d[3]) {
                if (seen[d[2]]) return false;
                seen[d[2]] = true;
                ++interfaces;
            }
            return true;
        case kEndpoint: {
            if (!inInterface || d.size() < 7 || !(d[2] & 15) || (d[2] & 0x70)) return false;
            const auto type = d[3] & 3;
            return type == 2 || type == 3;  // reject raw isochronous devices before exposing them
        }
        case kDevice: case kConfiguration: return false;
        default: return true;
        }
    }) && interfaces == config[4];
}

bool WinUsbDevice::Open(HANDLE file, std::uint16_t vid, std::uint16_t pid) {
    WINUSB_INTERFACE_HANDLE primary = nullptr;
    if (!WinUsb_Initialize(file, &primary)) return false;
    m_interfaces.push_back({primary, 0, 0, 0});
    m_device.resize(18);
    if (!ReadDescriptor(primary, kDevice, m_device) || m_device[0] != 18 || BlockClass(m_device[4]) ||
        Le16(m_device, 8) != vid || Le16(m_device, 10) != pid || m_device[17] != 1) return false;

    m_config.resize(9);
    if (!ReadDescriptor(primary, kConfiguration, m_config) || Le16(m_config, 2) < m_config.size()) return false;
    m_config.resize(Le16(m_config, 2));
    if (!ReadDescriptor(primary, kConfiguration, m_config) || !SafeConfiguration(m_config)) return false;
    for (unsigned index = 0; index + 1 < m_config[4]; ++index) {
        WINUSB_INTERFACE_HANDLE handle = nullptr;
        if (!WinUsb_GetAssociatedInterface(primary, static_cast<UCHAR>(index), &handle)) return false;
        m_interfaces.push_back({handle, 0, 0, 0});
    }
    std::array<bool, 256> seen{};
    for (auto& i : m_interfaces) {
        USB_INTERFACE_DESCRIPTOR d{};
        if (!WinUsb_QueryInterfaceSettings(i.handle, 0, &d) || seen[d.bInterfaceNumber] ||
            !WinUsb_GetCurrentAlternateSetting(i.handle, &i.initial)) return false;
        i.alternate = i.initial;
        if (i.alternate && !WinUsb_SetCurrentAlternateSetting(i.handle, 0)) return false;
        i.alternate = 0;
        i.number = d.bInterfaceNumber;
        seen[i.number] = true;
    }
    if (!Descriptors(Bytes(m_config).subspan(9), [&](Bytes d) { return d[1] != kInterface || seen[d[2]]; })) return false;
    ULONG length = sizeof m_speed;
    if (!WinUsb_QueryDeviceInformation(primary, DEVICE_SPEED, &length, &m_speed) || length != sizeof m_speed) return false;
    if (m_speed == 4) m_speed = 5;  // WinUSB SuperSpeed -> Linux USB_SPEED_SUPER
    if (m_speed != 2 && m_speed != 3 && m_speed != 5) return false;
    return UpdatePipes();
}

WINUSB_INTERFACE_HANDLE WinUsbDevice::InterfaceAt(Byte number) const {
    const auto i = std::ranges::find(m_interfaces, number, &Interface::number);
    return i == m_interfaces.end() ? nullptr : i->handle;
}

bool WinUsbDevice::UpdatePipes() {
    m_pipes.fill(nullptr);
    WINUSB_INTERFACE_HANDLE current = nullptr;
    return Descriptors(Bytes(m_config).subspan(9), [&](Bytes d) {
        if (d[1] == kInterface) {
            const auto i = std::ranges::find(m_interfaces, d[2], &Interface::number);
            current = i != m_interfaces.end() && i->alternate == d[3] ? i->handle : nullptr;
        } else if (d[1] == kEndpoint && current) {
            if (m_pipes[d[2]]) return false;
            m_pipes[d[2]] = current;
        }
        return true;
    });
}

WINUSB_INTERFACE_HANDLE WinUsbDevice::ControlTarget(WINUSB_SETUP_PACKET setup) const {
    if (m_interfaces.empty()) return nullptr;
    const auto recipient = setup.RequestType & 31;
    if (recipient == 1) return InterfaceAt(static_cast<Byte>(setup.Index));
    if (recipient == 2) {
        const auto endpoint = static_cast<Byte>(setup.Index);
        return (endpoint & 15) == 0 ? m_interfaces.front().handle : Pipe(endpoint);
    }
    return recipient == 0 || recipient == 3 ? m_interfaces.front().handle : nullptr;
}

bool WinUsbDevice::SetAlternate(Byte iface, Byte alternate) {
    const auto i = std::ranges::find(m_interfaces, iface, &Interface::number);
    if (i == m_interfaces.end()) return false;
    bool known = false;
    Descriptors(Bytes(m_config).subspan(9), [&](Bytes d) {
        if (d[1] == kInterface && d[2] == iface && d[3] == alternate) known = true;
        return true;
    });
    if (!known || !WinUsb_SetCurrentAlternateSetting(i->handle, alternate)) return false;
    i->alternate = alternate;
    return UpdatePipes();
}

bool WinUsbDevice::ResetPipe(Byte endpoint) {
    const auto handle = Pipe(endpoint);
    return handle && WinUsb_ResetPipe(handle, endpoint);
}

}  // namespace WN::Usb
