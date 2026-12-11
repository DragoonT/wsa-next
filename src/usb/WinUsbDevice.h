// WSA-Next © 2026 Marek Wesołowski - wesmar
#pragma once
#include <Windows.h>
#include <winusb.h>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace WN::Usb {

// Only the pipes belonging to the selected WinUSB function. The actual USB descriptors
// must describe exactly those interfaces, not an inaccessible sibling of a composite.
class WinUsbDevice {
public:
    WinUsbDevice() = default;
    ~WinUsbDevice();
    WinUsbDevice(const WinUsbDevice&) = delete;
    WinUsbDevice& operator=(const WinUsbDevice&) = delete;

    bool Open(HANDLE file, std::uint16_t vid, std::uint16_t pid);
    std::uint8_t Speed() const { return m_speed; }
    std::uint8_t Configuration() const { return m_config[5]; }
    std::span<const std::uint8_t> Descriptor() const { return m_device; }
    std::span<const std::uint8_t> ConfigDescriptor() const { return m_config; }
    WINUSB_INTERFACE_HANDLE ControlTarget(WINUSB_SETUP_PACKET setup) const;
    WINUSB_INTERFACE_HANDLE Pipe(std::uint8_t endpoint) const { return m_pipes[endpoint]; }
    bool SetAlternate(std::uint8_t iface, std::uint8_t alternate);
    bool ResetPipe(std::uint8_t endpoint);
    static bool SafeConfiguration(std::span<const std::uint8_t> config);

private:
    struct Interface {
        WINUSB_INTERFACE_HANDLE handle;
        std::uint8_t number, alternate, initial;
    };

    bool UpdatePipes();
    WINUSB_INTERFACE_HANDLE InterfaceAt(std::uint8_t number) const;
    std::vector<Interface> m_interfaces;
    std::array<WINUSB_INTERFACE_HANDLE, 256> m_pipes{};
    std::vector<std::uint8_t> m_device, m_config;
    std::uint8_t m_speed{};
};

}  // namespace WN::Usb
