// WSA-Next © 2026 Marek Wesołowski - wesmar
// Offline lifecycle test. No real VM, pipe listener or device is opened.
// cl /std:c++latest /EHsc /W4 /WX /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Isrc src\usb\tests\HostTest.cpp advapi32.lib ws2_32.lib
#include "../UsbBridge.cpp"
#include <cassert>
#include <chrono>
#include <cstdio>

namespace WN::Guest {
std::optional<WsaVm> FindWsaVm() { return WsaVm{}; }
std::uintptr_t ConnectOnce(const GUID&, std::uint32_t port) {
    assert(port == 0x57535542);
    return socket(AF_UNIX, SOCK_STREAM, 0); // unconnected stand-in; never bound
}
}

namespace WN::Usb {
std::atomic<bool> removed{};
std::atomic<int> opens{};
std::vector<Device> Enumerate() { return {{Kind::Fido, L"test-key", {}, {}, 1, 2}}; }
bool Serve(std::stop_token stop, SOCKET, const Device& device, std::function<void()> ready) {
    assert(device.path == L"test-key");
    ++opens;
    ready();
    while (!stop.stop_requested() && !removed) Sleep(1);
    --opens;
    return true;
}

void Test() {
    Session session;
    auto wait = [&](State target) {
        const auto deadline = GetTickCount64() + 3000;
        while (session.Handle({}).state != target) {
            assert(GetTickCount64() < deadline);
            Sleep(1);
        }
    };
    Request request{Op::Attach, Kind::Blocked, 1, 2, L"test-key"};
    assert(!session.Handle(request).accepted);
    request.kind = Kind::Fido;
    request.pid = 3;
    assert(session.Handle(request).accepted);
    wait(State::Failed);
    assert(!opens);
    request.pid = 2;
    for (int i = 0; i < 3; ++i) {
        assert(session.Handle(request).accepted);
        wait(State::Connected);
        assert(opens == 1 && !session.Handle(request).accepted);
        // No UI owner: a new query must still identify the active interface.
        assert(std::wstring(session.Handle({}).path) == request.path);
        if (i == 2) break; // host shutdown joins the active worker
        if (i == 0) assert(session.Handle({Op::Detach}).accepted);
        else removed = true;
        wait(State::Idle);
        assert(!opens && !session.Handle({}).path[0]);
        removed = false;
    }
}
}

int main() {
    WSADATA data{};
    assert(!WSAStartup(MAKEWORD(2, 2), &data));
    WN::Usb::Test();
    assert(!WN::Usb::opens);
    WSACleanup();
    std::puts("PASS: identity mismatch, retry, duplicate, reopen, detach, peer loss and host stop");
}
