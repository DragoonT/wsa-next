// WSA-Next © 2026 Marek Wesołowski - wesmar
// Standalone offline protocol test; build this file alone, not as part of WSA-Next.exe.
// Link WinUsbDevice.cpp as well as this test.
#include "../Exporter.cpp"
#include <afunix.h>
#include <thread>
#include <cassert>
#include <cstdio>
#include <string>

namespace WN::Usb {
namespace {

Header Submit(U32 seq, U32 ep, bool in, U32 size, Byte type = 0, Byte request = 0, unsigned value = 0) {
    Header h{};
    Write32(h, 0, 1);
    Write32(h, 4, seq);
    Write32(h, 8, kDevice);
    Write32(h, 12, in);
    Write32(h, 16, ep);
    Write32(h, 24, size);
    h[40] = type;
    h[41] = request;
    h[42] = static_cast<Byte>(value);
    h[43] = static_cast<Byte>(value >> 8);
    h[46] = static_cast<Byte>(size);
    h[47] = static_cast<Byte>(size >> 8);
    return h;
}

// A filesystem-local socket exercises fragmented WSU1/USB-IP frames, cancellation
// and peer exit using the real Winsock overlapped path, without any network port.
void Wire(bool cancel) {
    SOCKADDR_UN addr{};
    addr.sun_family = AF_UNIX;
    const auto filename = "wsa-usb-test-" + std::to_string(GetCurrentProcessId()) + ".sock";
    assert(strcpy_s(addr.sun_path, filename.c_str()) == 0);
    const auto endpoint = reinterpret_cast<const sockaddr*>(&addr);
    SOCKET server = socket(AF_UNIX, SOCK_STREAM, 0), client = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(server != INVALID_SOCKET && client != INVALID_SOCKET);
    assert(!bind(server, endpoint, sizeof addr) && !listen(server, 1) && !connect(client, endpoint, sizeof addr));
    SOCKET host = accept(server, nullptr, nullptr);
    assert(host != INVALID_SOCKET);
    closesocket(server);
    KernelHandle ended(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    Device d{Kind::Fido, {}, {}, {}, 0x1234, 0x5678};
    unsigned ready = 0;
    std::jthread thread([&] {
        Session s{INVALID_HANDLE_VALUE, d, [&](Bytes b) { return Send(host, ended.get(), b); }, [&] { ++ready; }};
        s.Run(host, ended.get());
        closesocket(host);
    });
    const auto receive = [&](size_t count) {
        std::vector<Byte> b(count);
        for (size_t i = 0; i < count;) {
            const int n = recv(client, reinterpret_cast<char*>(b.data() + i), static_cast<int>(count - i), 0);
            assert(n > 0);
            i += n;
        }
        return b;
    };
    constexpr Byte greeting[]{'W', 'S', 'U', '1', 0, 1, 0, 1, 0, 0, 0, 2, 0, 0, 0, 0};
    assert(std::ranges::equal(receive(16), greeting));
    const Byte ack[]{0};
    assert(Send(client, ended.get(), ack));
    const auto config = Submit(31, 0, true, 41, 0x80, 6, 0x200);
    assert(Send(client, ended.get(), Bytes(config).first(7)));
    assert(Send(client, ended.get(), Bytes(config).subspan(7)));
    auto reply = receive(89);
    assert(Read32(reply, 4) == 31 && Read32(reply, 24) == 41 && reply[49] == 2);
    assert(Send(client, ended.get(), Submit(33, 0, false, 0, 0, 9, 1)));
    assert(Read32(receive(48), 4) == 33);
    // A partial OUT payload must not pin the exporter if the VM exits or the user detaches.
    assert(Send(client, ended.get(), Submit(32, 1, false, 64)));
    assert(Send(client, ended.get(), ack));
    if (cancel) SetEvent(ended.get());
    else closesocket(client);
    assert(WaitForSingleObject(thread.native_handle(), 5000) == WAIT_OBJECT_0);
    thread.join();
    if (cancel) closesocket(client);
    assert(ready == 1);
    assert(DeleteFileA(filename.c_str()));
}

void Check() {
    // Local, disposable byte stream in place of HIDClass/usbser. The actual asynchronous
    // ReadFile/WriteFile/CancelIoEx and completion path run without touching USB.
    const auto name = L"\\\\.\\pipe\\WsaUsbExporterTest-" + std::to_wstring(GetCurrentProcessId());
    FileHandle dev(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                    PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, nullptr));
    FileHandle client(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    assert(dev && client);
    std::vector<Byte> reply;
    Device d{Kind::Fido, {}, {}, {}, 0x1234, 0x5678};
    unsigned ready = 0;
    Session s{dev.get(), d, [&](Bytes b) {
        reply.insert(reply.end(), b.begin(), b.end());
        return true;
    }, [&] { ++ready; }};
    const auto call = [&](const Header& h, Bytes data = {}) {
        reply.clear();
        assert(Valid(h) && s.Handle(h, data));
    };
    Header h = Submit(1, 0, true, 18, 0x80, 6, 0x100);
    call(h);
    assert(reply.size() == 48 + 18 && Read32(reply, 0) == 3 && Read32(reply, 4) == 1 &&
           Read32(reply, 8) == 0 && Read32(reply, 24) == 18 && Le16(reply, 56) == d.vid &&
           Le16(reply, 58) == d.pid && reply[64] == 0);
    for (auto [offset, value] : {std::pair{0, 5u}, {8, 0u}, {12, 2u}, {16, 16u}, {24, 65537u}, {32, 1u}}) {
        auto invalid = h;
        Write32(invalid, offset, value);
        assert(!Valid(invalid));
    }
    Write32(h, 32, UINT32_MAX);
    assert(Valid(h));
    call(Submit(2, 0, true, 9, 0x80, 6, 0x200));
    assert(reply.size() == 57 && Le16(reply, 50) == 41 && !ready);
    call(Submit(3, 0, true, 255, 0x80, 6, 0x200));
    assert(reply.size() == 89 && !ready && reply[62] == 3 && reply[77] == 0x81 && reply[84] == 1);
    call(Submit(4, 0, true, 100, 0x81, 6, 0x2200));
    assert(reply.size() == 48 + sizeof kReport && Le16(reply, 49) == 0xf1d0);
    call(Submit(5, 0, false, 0, 0, 9, 1));
    assert(s.configured && ready == 1);
    call(Submit(6, 1, true, 64));
    assert(reply.empty() && s.pending.size() == 1);
    std::array<Byte, 64> out{};
    out[0] = 0xaa;
    out[63] = 0x55;
    call(Submit(7, 1, false, 64), out);
    assert(s.pending.size() == 2);
    assert(WaitForSingleObject(s.pending.back().event.get(), 1000) == WAIT_OBJECT_0 && s.Complete(1));
    assert(reply.size() == 48 && Read32(reply, 4) == 7 && Read32(reply, 24) == 64);
    DWORD n{};
    std::array<Byte, 65> packet{};
    assert(ReadFile(client.get(), packet.data(), 65, &n, nullptr) && n == 65);
    assert(!packet[0] && packet[1] == 0xaa && packet[64] == 0x55);
    reply.clear();
    assert(WriteFile(client.get(), packet.data(), 65, &n, nullptr) && n == 65);
    assert(WaitForSingleObject(s.pending.front().event.get(), 1000) == WAIT_OBJECT_0 && s.Complete(0));
    assert(reply.size() == 112 && Read32(reply, 4) == 6 && reply[48] == 0xaa && reply[111] == 0x55);
    call(Submit(8, 1, true, 64));
    Header cancel = Submit(9, 0, false, 0);
    Write32(cancel, 0, 2);
    Write32(cancel, 20, 8);
    call(cancel);
    assert(s.pending.empty() && Read32(reply, 0) == 4 && Read32(reply, 20) == static_cast<U32>(kUnlinked));
    call(cancel);
    assert(Read32(reply, 20) == 0);
    call(Submit(10, 1, false, 63), Bytes(out).first(63));
    assert(Read32(reply, 20) == static_cast<U32>(kStall));
    d.kind = Kind::Serial;
    call(Submit(11, 0, true, 67, 0x80, 6, 0x200));
    assert(ready == 1 && reply.size() == 115 && reply[52] == 2 && reply[62] == 2);
    call(Submit(12, 2, true, 4096));
    assert(WriteFile(client.get(), out.data(), 7, &n, nullptr));
    assert(WaitForSingleObject(s.pending.front().event.get(), 1000) == WAIT_OBJECT_0 && s.Complete(0));
    assert(reply.size() == 55 && reply[48] == 0xaa && Read32(reply, 24) == 7);
    for (U32 i = 0; i <= kMaxPending; ++i) call(Submit(13 + i, 2, true, 64));
    assert(s.pending.size() == kMaxPending && Read32(reply, 20) == static_cast<U32>(-28));
    client.reset();
    assert(WaitForSingleObject(s.pending.front().event.get(), 1000) == WAIT_OBJECT_0 && !s.Complete(0));
}

void RawDescriptors() {
    std::array<Byte, 32> config{9,2,32,0,1,1,0,0x80,50,
                              9,4,0,0,2,0xff,0xff,0,0,
                              7,5,0x81,2,64,0,0, 7,5,0x02,3,64,0,6};
    assert(WinUsbDevice::SafeConfiguration(config));
    for (const Byte protectedClass : {Byte{2}, Byte{3}, Byte{8}, Byte{9}, Byte{0x0b}, Byte{0x0e}, Byte{0x11}, Byte{0xe0}}) {
        auto denied = config;
        denied[14] = protectedClass;
        assert(!WinUsbDevice::SafeConfiguration(denied));
    }
    config[21] = 1; // isochronous
    assert(!WinUsbDevice::SafeConfiguration(config));
    config[21] = 2;
    config[18] = 30; // runs off the descriptor buffer
    assert(!WinUsbDevice::SafeConfiguration(config));
}
}  // namespace
}  // namespace WN::Usb

int main() {
    WSADATA data{};
    assert(!WSAStartup(MAKEWORD(2, 2), &data));
    WN::Usb::Wire(false);
    WN::Usb::Wire(true);
    WSACleanup();
    WN::Usb::Check();
    WN::Usb::RawDescriptors();
    std::puts("PASS: framing, safe raw descriptors, bounded queue, HID IN/OUT, CDC short read, unlink, peer loss");
}
