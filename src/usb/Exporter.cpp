// WSA-Next © 2026 Marek Wesołowski - wesmar
// USB/IP (docs.kernel.org/usb/usbip_protocol.html) over an already connected Hyper-V socket.
// Safe HID and serial export synthesized interfaces; WinUSB exports the real descriptors
// only when every advertised interface belongs to that WinUSB function.
#include "usb/Exporter.h"
#include "usb/WinUsbDevice.h"
#include "support/Handle.h"
#include <cfgmgr32.h>
extern "C" {
#include <hidsdi.h>
}
#include <algorithm>
#include <array>
#include <cstdint>
#include <list>
#include <optional>
#include <span>
#include <vector>

#pragma comment(lib, "hid.lib")
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "ws2_32.lib")

namespace WN::Usb {
namespace {

using Byte = std::uint8_t;
using Bytes = std::span<const Byte>;
using U32 = std::uint32_t;
using Header = std::array<Byte, 48>;
constexpr U32 kDevice = 0x10001, kMaxBytes = 65536, kMaxPending = 32;
constexpr int kStall = -32, kUnlinked = -104;

U32 Read32(Bytes b, size_t offset) {
    return (U32{b[offset]} << 24) | (U32{b[offset + 1]} << 16) | (U32{b[offset + 2]} << 8) | b[offset + 3];
}
void Write32(Header& h, size_t offset, U32 value) {
    for (int i = 3; i >= 0; --i, value >>= 8) h[offset + i] = static_cast<Byte>(value);
}
unsigned Le16(Bytes b, size_t i) { return b[i] | (unsigned{b[i + 1]} << 8); }

// No report ID on the USB bus. HIDClass prepends a zero report ID to each Windows I/O.
constexpr Byte kReport[]{0x06,0xd0,0xf1, 0x09,1, 0xa1,1, 0x09,0x20, 0x15,0, 0x26,0xff,0,
                         0x75,8, 0x95,64, 0x81,2, 0x09,0x21, 0x75,8, 0x95,64, 0x91,2, 0xc0};
constexpr Byte kHid[]{
    9,2,41,0,1,1,0,0x80,50, 9,4,0,0,2,3,0,0,0,
    9,0x21,0x11,1,0,1,0x22,sizeof kReport,0,
    7,5,0x81,3,64,0,5, 7,5,1,3,64,0,5};
constexpr Byte kCdc[]{
    9,2,67,0,2,1,0,0x80,50, 9,4,0,0,1,2,2,1,0,
    5,0x24,0,0x10,1, 5,0x24,1,0,1, 4,0x24,2,2, 5,0x24,6,0,1,
    7,5,0x83,3,16,0,16, 9,4,1,0,2,0x0a,0,0,0,
    7,5,0x82,2,64,0,0, 7,5,2,2,64,0,0};
static_assert(sizeof kHid == kHid[2] && sizeof kCdc == kCdc[2]);

bool FidoCollection(HANDLE file, const Device& d) {
    HIDD_ATTRIBUTES id{sizeof id};
    PHIDP_PREPARSED_DATA parsed{};
    if (!HidD_GetAttributes(file, &id) || id.VendorID != d.vid || id.ProductID != d.pid ||
        !HidD_GetPreparsedData(file, &parsed)) return false;
    HIDP_CAPS caps{};
    const bool valid = HidP_GetCaps(parsed, &caps) == HIDP_STATUS_SUCCESS && caps.UsagePage == 0xf1d0 &&
                       caps.Usage == 1 && caps.InputReportByteLength == 65 && caps.OutputReportByteLength == 65;
    HidD_FreePreparsedData(parsed);
    return valid;
}

// One overlapped operation per direction. A partial header or payload never blocks
// device completions, cancellation or unplug. Always reap the I/O before freeing storage.
struct SocketIo {
    SOCKET socket;
    KernelHandle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    OVERLAPPED op{};
    bool pending{};

    ~SocketIo() {
        if (!pending) return;
        CancelIoEx(reinterpret_cast<HANDLE>(socket), &op);
        DWORD bytes{}, flags{};
        WSAGetOverlappedResult(socket, &op, &bytes, TRUE, &flags);
    }
    bool Start(Byte* data, size_t size, bool write) {
        if (!event) return false;
        ResetEvent(event.get());
        op = {};
        op.hEvent = event.get();
        WSABUF buf{static_cast<ULONG>(size), reinterpret_cast<char*>(data)};
        DWORD flags{};
        const int result = write ? WSASend(socket, &buf, 1, nullptr, 0, &op, nullptr)
                                 : WSARecv(socket, &buf, 1, nullptr, &flags, &op, nullptr);
        pending = result == 0 || WSAGetLastError() == WSA_IO_PENDING;
        return pending;
    }
    DWORD Finish() {
        DWORD bytes{}, flags{};
        pending = false;
        return WSAGetOverlappedResult(socket, &op, &bytes, FALSE, &flags) ? bytes : 0;
    }
};

bool Send(SOCKET socket, HANDLE stop, Bytes data) {
    SocketIo io{socket};
    const HANDLE events[]{stop, io.event.get()};
    while (!data.empty()) {
        if (!io.Start(const_cast<Byte*>(data.data()), data.size(), true) ||
            WaitForMultipleObjects(2, events, FALSE, 5000) != WAIT_OBJECT_0 + 1) return false;
        const DWORD n = io.Finish();
        if (!n) return false;
        data = data.subspan(n);
    }
    return true;
}

// PnP removal must end even an idle serial session with no reads outstanding.
struct Removal {
    HCMNOTIFICATION registration{};
    ~Removal() { if (registration) CM_Unregister_Notification(registration); }
    static DWORD CALLBACK Changed(HCMNOTIFICATION, PVOID context, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA, DWORD) {
        if (action == CM_NOTIFY_ACTION_DEVICEQUERYREMOVE || action == CM_NOTIFY_ACTION_DEVICEREMOVEPENDING ||
            action == CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE) SetEvent(static_cast<HANDLE>(context));
        return ERROR_SUCCESS;
    }
    bool Watch(HANDLE file, HANDLE stop) {
        CM_NOTIFY_FILTER filter{};
        filter.cbSize = sizeof filter;
        filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
        filter.u.DeviceHandle.hTarget = file;
        return CM_Register_Notification(&filter, stop, Changed, &registration) == CR_SUCCESS;
    }
};

struct SerialSettings {
    HANDLE file;
    DCB saved{sizeof(DCB)};
    COMMTIMEOUTS timeouts{};
    bool changed{};
    ~SerialSettings() {
        if (changed) {
            SetCommState(file, &saved);
            SetCommTimeouts(file, &timeouts);
        }
    }
    bool Init() {
        if (!GetCommState(file, &saved) || !GetCommTimeouts(file, &timeouts)) return false;
        // Wait for the first byte, then deliver a short read after a 2 ms inter-byte gap.
        COMMTIMEOUTS active{2, 0, 0, 0, 5000};
        changed = SetCommTimeouts(file, &active) != FALSE;
        return changed;
    }
};

struct Transfer {
    HANDLE file;
    U32 seq;
    bool input;
    KernelHandle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    OVERLAPPED op{};
    std::vector<Byte> data;
    bool pending{};
    WINUSB_INTERFACE_HANDLE winusb{};
    std::uint8_t pipe{};
    std::optional<WINUSB_SETUP_PACKET> setup;

    Transfer(HANDLE f, U32 id, bool in, size_t size) : file(f), seq(id), input(in), data(size) {}
    ~Transfer() {
        if (!pending) return;
        CancelIoEx(file, &op);
        DWORD bytes{};
        if (winusb) WinUsb_GetOverlappedResult(winusb, &op, &bytes, TRUE);
        else GetOverlappedResult(file, &op, &bytes, TRUE);
    }
    bool Start() {
        if (!event) return false;
        op.hEvent = event.get();
        const DWORD size = static_cast<DWORD>(data.size());
        BOOL ok;
        if (setup) {
            ok = WinUsb_ControlTransfer(winusb, *setup, data.data(), size, nullptr, &op);
        } else if (winusb) {
            ok = input ? WinUsb_ReadPipe(winusb, pipe, data.data(), size, nullptr, &op)
                       : WinUsb_WritePipe(winusb, pipe, data.data(), size, nullptr, &op);
        } else {
            ok = input ? ReadFile(file, data.data(), size, nullptr, &op)
                       : WriteFile(file, data.data(), size, nullptr, &op);
        }
        pending = ok || GetLastError() == ERROR_IO_PENDING;
        return pending;
    }
};

bool Valid(const Header& h) {
    if (Read32(h, 8) != kDevice || Read32(h, 12) > 1 || Read32(h, 16) > 15) return false;
    if (Read32(h, 0) == 2) return Read32(h, 16) == 0;
    const U32 packets = Read32(h, 32);
    return Read32(h, 0) == 1 && Read32(h, 24) <= kMaxBytes && (!packets || packets == UINT32_MAX);
}

// All completions and replies are serialized by one event loop. Unlink reaps the
// targeted operation before RET_UNLINK; no second RET_SUBMIT is sent for that URB.
struct Session {
    HANDLE file;
    const Device& device;
    std::function<bool(Bytes)> send;
    std::function<void()> ready;
    std::list<Transfer> pending;
    WinUsbDevice* raw = nullptr;
    bool announced{}, configured{};
    bool serialStateSent{};
    U32 notification{};  // One waiting CDC SERIAL_STATE interrupt, no device read.
    bool waiting{};

    bool Reply(U32 seq, int status, Bytes data = {}, U32 written = 0, bool unlink = false) const {
        Header reply{};
        Write32(reply, 0, unlink ? 4 : 3);
        Write32(reply, 4, seq);
        Write32(reply, 20, static_cast<U32>(status));
        Write32(reply, 24, written + static_cast<U32>(data.size()));
        return send(reply) && (data.empty() || send(data));
    }

    bool Configure(U32 seq, bool active) {
        if (!pending.empty() || !Reply(seq, 0)) return false;
        configured = active;
        if (configured && !announced) {
            announced = true;
            ready();
        }
        return true;
    }

    bool Start(U32 seq, bool input, U32 size, Bytes payload, WINUSB_INTERFACE_HANDLE iface = nullptr,
               Byte pipe = 0, std::optional<WINUSB_SETUP_PACKET> setup = {}) {
        if (pending.size() >= kMaxPending) return Reply(seq, -28);  // ENOSPC
        const bool hid = device.kind == Kind::Fido;
        auto& t = pending.emplace_back(file, seq, input, hid ? 65 : size);
        t.winusb = iface;
        t.pipe = pipe;
        t.setup = setup;
        if (!input) std::ranges::copy(payload, t.data.begin() + (hid ? 1 : 0));
        if (t.Start()) return true;
        const auto error = GetLastError();
        pending.pop_back();
        return error != ERROR_DEVICE_NOT_CONNECTED && error != ERROR_INVALID_HANDLE && Reply(seq, kStall);
    }

    bool RawControl(const Header& h, Bytes payload) {
        const U32 seq = Read32(h, 4), size = Read32(h, 24);
        const auto input = Read32(h, 12) != 0;
        const WINUSB_SETUP_PACKET setup{h[40], h[41], static_cast<USHORT>(Le16(h, 42)),
                                      static_cast<USHORT>(Le16(h, 44)), static_cast<USHORT>(Le16(h, 46))};
        if (setup.Length != size || (size && (setup.RequestType >> 7) != static_cast<unsigned>(input)))
            return Reply(seq, kStall);
        const auto sendDescriptor = [&](Bytes desc) { return Reply(seq, 0, desc.first(std::min<size_t>(size, desc.size()))); };
        if (setup.RequestType == 0x80 && setup.Request == 6) {
            if (setup.Value == 0x0100) return sendDescriptor(raw->Descriptor());
            if (setup.Value == 0x0200) return sendDescriptor(raw->ConfigDescriptor());
        }
        if (setup.RequestType == 0 && !size) {
            if (setup.Request == 5 && setup.Value <= 127 && !setup.Index) return Reply(seq, 0); // virtual address only
            if (setup.Request == 9 && !setup.Index &&
                (setup.Value == 0 || setup.Value == raw->Configuration())) {
                if (!pending.empty()) return Reply(seq, -16);  // EBUSY
                // WinUSB owns the hardware's first configuration. Do not send a bus reset.
                return Configure(seq, setup.Value != 0);
            }
        }
        if (setup.RequestType == 0x80 && setup.Request == 8) {
            const Byte value[] = {static_cast<Byte>(configured ? raw->Configuration() : 0)};
            return sendDescriptor(value);
        }
        if (setup.RequestType == 1 && setup.Request == 11 && !size) {
            if (!configured || setup.Value > 255 || setup.Index > 255 || !pending.empty()) return Reply(seq, kStall);
            return Reply(seq, raw->SetAlternate(static_cast<Byte>(setup.Index), static_cast<Byte>(setup.Value)) ? 0 : kStall);
        }
        if (setup.RequestType == 2 && setup.Request == 1 && !size && !setup.Value && setup.Index <= 255) {
            return Reply(seq, raw->ResetPipe(static_cast<Byte>(setup.Index)) ? 0 : kStall);
        }
        // The guest may use vendor/class control requests, but never changes its own device's
        // physical address, configuration or interface through an unhandled standard request.
        if ((setup.RequestType & 0x60) == 0 &&
            (setup.Request == 5 || setup.Request == 9 || setup.Request == 11)) return Reply(seq, kStall);
        const auto iface = raw->ControlTarget(setup);
        return iface ? Start(seq, input, size, payload, iface, 0, setup) : Reply(seq, kStall);
    }

    bool Control(const Header& h, Bytes payload) {
        if (raw) return RawControl(h, payload);
        const U32 seq = Read32(h, 4), size = Read32(h, 24);
        const unsigned type = h[40], request = h[41], value = Le16(h, 42), index = Le16(h, 44);
        const bool hid = device.kind == Kind::Fido;
        if (size != Le16(h, 46) || (size && (type >> 7) != Read32(h, 12))) return Reply(seq, kStall);
        const auto get = [&](Bytes b) { return Reply(seq, 0, b.first(std::min<size_t>(size, b.size()))); };
        const auto& product = device.product.empty() ? device.name : device.product;
        if (request == 6 && type == 0x80 && value == 0x100) {
            const Byte desc[]{18,1,0,2,static_cast<Byte>(hid ? 0 : 2),0,0,64,
                              static_cast<Byte>(device.vid),static_cast<Byte>(device.vid >> 8),
                              static_cast<Byte>(device.pid),static_cast<Byte>(device.pid >> 8),0,1,
                              static_cast<Byte>(device.manufacturer.empty() ? 0 : 1),
                              static_cast<Byte>(product.empty() ? 0 : 2),0,1};
            return get(desc);
        }
        if (request == 6 && type == 0x80 && value == 0x200) {
            const Bytes config = hid ? Bytes(kHid) : Bytes(kCdc);
            return get(config);
        }
        if (request == 6 && type == 0x80 && (value >> 8) == 3) {
            if (value == 0x0300) {
                constexpr Byte lang[]{4, 3, 0x09, 0x04};
                return get(lang);
            }
            if (value == 0x0301 || value == 0x0302) {
                const auto& text = value == 0x0301 ? device.manufacturer : product;
                if (text.empty()) return Reply(seq, kStall);
                const auto count = std::min<std::size_t>(text.size(), 126);
                std::vector<Byte> descriptor{static_cast<Byte>(2 + 2 * count), 3};
                for (auto c : std::wstring_view(text).substr(0, count)) {
                    descriptor.push_back(static_cast<Byte>(c));
                    descriptor.push_back(static_cast<Byte>(c >> 8));
                }
                return get(descriptor);
            }
        }
        if (request == 6 && type == 0x81 && hid && !index) {
            if (value == 0x2200) return get(kReport);
            if (value == 0x2100) return get(Bytes(kHid).subspan(18, 9));
        }
        if (type == 0 && request == 9 && value <= 1 && !size) { // SET_CONFIGURATION
            if (!pending.empty()) return Reply(seq, -16);
            return Configure(seq, value == 1);
        }
        if (type == 0x80 && request == 8) {
            const Byte state[]{static_cast<Byte>(configured)};
            return get(state);
        }
        constexpr Byte zeros[]{0,0};
        if (type >= 0x80 && type <= 0x82 && request == 0) return get(zeros); // GET_STATUS
        if (type == 0x81 && request == 10) return get(Bytes(zeros).first(1));
        if (!size && ((type == 1 && request == 11 && !value) || (type == 2 && request == 1 && !value) ||
                      (type == 0 && request == 5) || (hid && type == 0x21 && request == 10))) return Reply(seq, 0);
        if (!hid && !index) {
            DCB dcb{sizeof(DCB)};
            if (type == 0xa1 && request == 0x21 && GetCommState(file, &dcb)) {
                const Byte coding[]{static_cast<Byte>(dcb.BaudRate), static_cast<Byte>(dcb.BaudRate >> 8),
                                    static_cast<Byte>(dcb.BaudRate >> 16), static_cast<Byte>(dcb.BaudRate >> 24),
                                    dcb.StopBits, dcb.Parity, dcb.ByteSize};
                return get(coding);
            }
            if (type == 0x21 && request == 0x20 && payload.size() == 7 && GetCommState(file, &dcb)) {
                dcb.BaudRate = Le16(payload, 0) | (Le16(payload, 2) << 16);
                dcb.StopBits = payload[4];
                dcb.Parity = payload[5];
                dcb.ByteSize = payload[6];
                dcb.fParity = dcb.Parity != NOPARITY;
                dcb.fBinary = TRUE;
                dcb.fOutX = dcb.fInX = dcb.fNull = dcb.fOutxCtsFlow = dcb.fOutxDsrFlow = FALSE;
                if (SetCommState(file, &dcb)) return Reply(seq, 0, {}, 7);
            }
            if (type == 0x21 && request == 0x22 && !size && value <= 3 && GetCommState(file, &dcb)) {
                dcb.fDtrControl = value & 1 ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE;
                dcb.fRtsControl = value & 2 ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE;
                if (SetCommState(file, &dcb) && EscapeCommFunction(file, value & 1 ? SETDTR : CLRDTR) &&
                    EscapeCommFunction(file, value & 2 ? SETRTS : CLRRTS)) return Reply(seq, 0);
            }
            if (type == 0x21 && request == 0x23 && !size) {  // CDC SEND_BREAK
                if (value == 0xffff && SetCommBreak(file)) return Reply(seq, 0);
                if (value == 0 && ClearCommBreak(file)) return Reply(seq, 0);
            }
        }
        return Reply(seq, kStall);
    }

    bool Handle(const Header& h, Bytes payload) {
        const U32 seq = Read32(h, 4), ep = Read32(h, 16), length = Read32(h, 24);
        const bool input = Read32(h, 12) != 0, hid = device.kind == Kind::Fido;
        if (Read32(h, 0) == 2) {
            const U32 target = Read32(h, 20);
            const auto it = std::ranges::find(pending, target, &Transfer::seq);
            const bool interrupt = waiting && notification == target;
            const bool found = interrupt || it != pending.end();
            if (interrupt) waiting = false;
            if (it != pending.end()) pending.erase(it);
            return Reply(seq, found ? kUnlinked : 0, {}, 0, true);
        }
        if ((waiting && notification == seq) || std::ranges::find(pending, seq, &Transfer::seq) != pending.end()) return false;
        if (!ep) return Control(h, payload);
        if (!configured) return Reply(seq, kStall);
        if (raw) {
            const auto pipe = static_cast<Byte>(ep | (input ? 0x80 : 0));
            const auto iface = raw->Pipe(pipe);
            return iface ? Start(seq, input, length, payload, iface, pipe) : Reply(seq, kStall);
        }
        if (!hid && ep == 3 && input && length >= 10 && !waiting) {
            if (!serialStateSent) {
                // Report the actual modem status once. Leave further interrupts pending until unlink.
                DWORD modem{};
                GetCommModemStatus(file, &modem);
                const Byte state[]{0xa1,0x20,0,0,0,0,2,0,
                    static_cast<Byte>(((modem & MS_RLSD_ON) ? 1 : 0) | ((modem & MS_DSR_ON) ? 2 : 0)),0};
                serialStateSent = true;
                return Reply(seq, 0, state);
            }
            waiting = true;
            notification = seq;
            return true;
        }
        if (hid ? (ep != 1 || (input ? length < 64 : length != 64)) : ep != 2) return Reply(seq, kStall);
        if (!length) return Reply(seq, 0);
        return Start(seq, input, length, payload);
    }

    bool Complete(size_t i) {
        auto it = std::next(pending.begin(), static_cast<std::ptrdiff_t>(i));
        DWORD n{};
        const bool ok = (it->winusb ? WinUsb_GetOverlappedResult(it->winusb, &it->op, &n, FALSE)
                                    : GetOverlappedResult(file, &it->op, &n, FALSE)) != FALSE;
        it->pending = false;
        if (!ok) {
            const auto error = GetLastError();
            const auto seq = it->seq;
            const bool rawTransfer = it->winusb != nullptr;
            pending.erase(it);
            return rawTransfer && error != ERROR_DEVICE_NOT_CONNECTED && error != ERROR_INVALID_HANDLE && Reply(seq, kStall);
        }
        if (n > it->data.size()) return false;
        const bool hid = device.kind == Kind::Fido;
        if (hid && (n != 65 || it->data[0] != 0)) return false;
        const Bytes result = Bytes(it->data).first(n).subspan(hid ? 1 : 0);
        const bool sent = it->input ? Reply(it->seq, 0, result) : Reply(it->seq, 0, {}, static_cast<U32>(result.size()));
        pending.erase(it);
        return sent;
    }

    void Run(SOCKET socket, HANDLE stop) {
        Header h{};
        std::vector<Byte> payload;
        SocketIo rx{socket};
        Byte ack{};
        const Byte greeting[]{'W', 'S', 'U', '1', 0, 1, 0, 1, 0, 0, 0, raw ? raw->Speed() : Byte{2}, 0, 0, 0, 0};
        if (!send(greeting) || !rx.Start(&ack, 1, false)) return;
        const HANDLE handshake[]{stop, rx.event.get()};
        if (WaitForMultipleObjects(2, handshake, FALSE, 5000) != WAIT_OBJECT_0 + 1 || rx.Finish() != 1 || ack != 0) return;
        const ULONGLONG deadline = GetTickCount64() + 15000;
        size_t done = 0;
        while (true) {
            auto buf = payload.empty() ? std::span<Byte>(h) : std::span<Byte>(payload);
            if (!rx.pending && !rx.Start(buf.data() + done, buf.size() - done, false)) return;
            std::array<HANDLE, 2 + kMaxPending> events{stop};
            DWORD count = 1;
            for (const auto& t : pending) events[count++] = t.event.get();
            events[count++] = rx.event.get();
            const auto now = GetTickCount64();
            if (!announced && now >= deadline) return;
            const DWORD timeout = announced ? INFINITE : static_cast<DWORD>(deadline - now);
            const DWORD index = WaitForMultipleObjects(count, events.data(), FALSE, timeout) - WAIT_OBJECT_0;
            if (!index || index >= count) return;
            if (index != count - 1) {
                if (!Complete(index - 1)) return;
                continue;
            }
            const DWORD n = rx.Finish();
            if (!n) return;
            done += n;
            if (done < buf.size()) continue;
            done = 0;
            if (payload.empty()) {
                if (!Valid(h)) return;
                if (Read32(h, 0) == 1 && !Read32(h, 12) && Read32(h, 24)) {
                    payload.resize(Read32(h, 24));
                    continue;
                }
            }
            if (!Handle(h, payload)) return;
            payload.clear();
        }
    }
};

}  // namespace

bool Serve(std::stop_token stop, SOCKET socket, const Device& device, std::function<void()> ready) {
    if (stop.stop_requested() || !CanAttach(device.kind)) return false;
    const bool hid = device.kind == Kind::Fido;
    FileHandle file(CreateFileW(device.path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
    if (!file || (hid && !FidoCollection(file.get(), device))) return false;
    SerialSettings serial{file.get()};
    WinUsbDevice raw;
    if (device.kind == Kind::Serial && !serial.Init()) return false;
    if (device.kind == Kind::WinUsb && !raw.Open(file.get(), device.vid, device.pid)) return false;
    KernelHandle ended(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    Removal removal;
    if (!ended || !removal.Watch(file.get(), ended.get())) return false;
    const std::stop_callback cancel(stop, [&] { SetEvent(ended.get()); });
    Session bridge{file.get(), device, [&](Bytes b) { return Send(socket, ended.get(), b); }, std::move(ready)};
    if (device.kind == Kind::WinUsb) bridge.raw = &raw;
    bridge.Run(socket, ended.get());
    return bridge.announced;
}

}  // namespace WN::Usb
