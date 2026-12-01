// WSA-Next © 2026 Marek Wesołowski - wesmar
// One classic (BR/EDR) connection to a remote device, carried by Windows.
//
// Android's stack sees an ACL link and talks L2CAP over it; ClassicLink answers for the device:
//  - L2CAP signaling for the two channels it serves: SDP (PSM 1) and RFCOMM (PSM 3);
//  - SDP from the device's own service records, read by Windows (RfcommDeviceService and its raw
//    SDP attributes); audio and HID services stay with Windows and are not listed;
//  - RFCOMM: each data link connection becomes a Windows RFCOMM socket to the same service of the
//    real device (Rfcomm::Session keeps the multiplexer and the credits);
//  - pairing: Windows pairs with the device for real; towards Android the link plays Secure
//    Simple Pairing with the same ceremony - the number to compare, the PIN to type - so Android
//    asks the user what Windows would, and the answer goes to Windows.
//
// Everything of the link runs in order on its own thread; RFCOMM sockets have their own threads.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace WN::Bt {

class ClassicLink {
public:
    using SendFn = std::function<void(std::uint16_t cid, std::vector<std::uint8_t> payload)>;  // L2CAP to the host
    using EventFn = std::function<void(std::uint8_t code, std::vector<std::uint8_t> params)>;  // HCI event to the host

    // Finds the device in Windows (blocking: call it on a worker thread). On failure returns
    // nullptr and sets `status` to an HCI error code.
    static std::unique_ptr<ClassicLink> Connect(std::uint64_t address, std::uint16_t handle, SendFn send, EventFn event, std::uint8_t& status);
    // The name Windows knows for a classic device, empty when it knows none (blocking).
    static std::string WindowsName(std::uint64_t address);
    ~ClassicLink();
    ClassicLink(const ClassicLink&) = delete;
    ClassicLink& operator=(const ClassicLink&) = delete;

    // An L2CAP frame from the host on this link.
    void OnFrame(std::uint16_t cid, std::vector<std::uint8_t> payload);

    // The host's security commands for this device (the controller has answered them already).
    void Authenticate();                                     // Authentication Requested
    void LinkKeyReply(bool known);                           // Link Key Request (Negative) Reply
    void IoCapabilityReply(bool accepted);                   // IO Capability Request (Negative) Reply
    void UserConfirmation(bool accepted);                    // User Confirmation Request (Negative) Reply
    void PinCode(std::optional<std::string> pin);            // PIN Code Request (Negative) Reply

    // The host disconnects. Returns once nothing of the link runs any more: after Close the link
    // never calls `send` or `event` again.
    void Close();

    struct Impl;

private:
    explicit ClassicLink(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> m_impl;
};

}  // namespace WN::Bt
