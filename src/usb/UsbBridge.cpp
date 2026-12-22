// WSA-Next © 2026 Marek Wesołowski - wesmar
// USB control stays in this user's elevated desktop session. Only URBs cross Hyper-V.
#include <winsock2.h>
#include <Windows.h>
#include <sddl.h>
#include "usb/UsbBridge.h"
#include "usb/Device.h"
#include "usb/Exporter.h"
#include "host/Guest.h"
#include "support/Handle.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <thread>

namespace WN::Usb {
namespace {
constexpr std::uint32_t kPort = 0x57535542; // WSUB
enum class Op : unsigned { Query, Attach, Detach };
struct Request {
    Op op{};
    Kind kind{};
    std::uint16_t vid{}, pid{};
    wchar_t path[1024]{};
};
struct Reply {
    State state{};
    unsigned accepted{};
    wchar_t path[1024]{};
};

std::wstring PipeName() {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || !session) return {};
    return std::format(LR"(\\.\pipe\WSA-Next.USB.1.{})", session);
}

// Check both ends before sharing a device path. The client opens with identification
// only; the host never impersonates it. A non-elevated process cannot act as either end.
bool Peer(HANDLE pipe, bool server) {
    ULONG pid = 0;
    if (!(server ? GetNamedPipeServerProcessId(pipe, &pid) : GetNamedPipeClientProcessId(pipe, &pid))) return false;
    DWORD session, own;
    if (!ProcessIdToSessionId(pid, &session) || !ProcessIdToSessionId(GetCurrentProcessId(), &own) || session != own) return false;
    const KernelHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    KernelHandle token;
    if (!process || !OpenProcessToken(process.get(), TOKEN_QUERY, token.put())) return false;
    TOKEN_ELEVATION elevation{};
    DWORD bytes;
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof elevation, &bytes) || !elevation.TokenIsElevated) return false;
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE], current[sizeof user];
    return GetTokenInformation(token.get(), TokenUser, user, sizeof user, &bytes) &&
           GetTokenInformation(GetCurrentProcessToken(), TokenUser, current, sizeof current, &bytes) &&
           EqualSid(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, reinterpret_cast<TOKEN_USER*>(current)->User.Sid);
}

bool Finish(HANDLE pipe, OVERLAPPED& io, BOOL done, DWORD expected, DWORD timeout) {
    if (!done && GetLastError() != ERROR_IO_PENDING) return false;
    DWORD bytes = 0;
    if (!done && WaitForSingleObject(io.hEvent, timeout) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &io);
        GetOverlappedResult(pipe, &io, &bytes, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &io, &bytes, TRUE) && bytes == expected;
}

template<class T>
bool Transfer(HANDLE pipe, T& value, bool write) {
    const KernelHandle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) return false;
    OVERLAPPED io{};
    io.hEvent = event.get();
    const BOOL done = write ? WriteFile(pipe, &value, sizeof value, nullptr, &io) : ReadFile(pipe, &value, sizeof value, nullptr, &io);
    return Finish(pipe, io, done, sizeof value, 350);
}

Reply Call(Op op, const Device* device = nullptr) {
    Request request{op};
    if (device) {
        if (device->path.empty() || device->path.size() >= std::size(request.path)) return {};
        request.kind = device->kind;
        request.vid = device->vid;
        request.pid = device->pid;
        std::copy(device->path.begin(), device->path.end(), request.path);
    }
    const auto name = PipeName();
    if (name.empty()) return {};
    auto open = [&] {
        return CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    };
    FileHandle pipe(open());
    if (!pipe && GetLastError() == ERROR_PIPE_BUSY && WaitNamedPipeW(name.c_str(), 100)) pipe.reset(open());
    Reply reply{};
    if (!pipe || !Peer(pipe.get(), true) || !Transfer(pipe.get(), request, true) ||
        !Transfer(pipe.get(), reply, false) || reply.path[std::size(reply.path) - 1] || reply.state > State::Failed) return {};
    BYTE ack = 1;
    Transfer(pipe.get(), ack, true); // server may now discard this pipe instance
    return reply;
}

// Exactly one worker. Only the host control thread touches the selected path;
// the worker publishes progress but never retries or reattaches after unplug.
struct Session {
    std::atomic<State> state{State::Idle};
    std::wstring path;
    std::jthread worker;

    void Start(Request request) {
        path = request.path;
        state = State::Connecting;
        NotifyChanged();
        worker = std::jthread([this, request](std::stop_token stop) {
            const auto run = [&] {
                const auto devices = Enumerate();
                auto found = std::ranges::find_if(devices, [&](const Device& d) {
                    return d.kind == request.kind && d.path == request.path && d.vid == request.vid && d.pid == request.pid;
                });
                if (found == devices.end() || stop.stop_requested()) return;
                const auto vm = Guest::FindWsaVm();
                if (!vm || stop.stop_requested()) return;
                const SOCKET s = Guest::ConnectOnce(vm->id, kPort);
                if (s == INVALID_SOCKET) return;
                {
                    const std::stop_callback cancel(stop, [s] { shutdown(s, SD_BOTH); });
                    if (!stop.stop_requested()) Serve(stop, s, *found, [this] {
                        state = State::Connected;
                        NotifyChanged();
                    });
                }
                closesocket(s);
            };
            run();
            state = stop.stop_requested() || state == State::Connected ? State::Idle : State::Failed;
            NotifyChanged();
        });
    }

    Reply Handle(const Request& request) {
        Reply reply{};
        const State before = state.load();
        const bool active = before == State::Connecting || before == State::Connected;
        switch (request.op) {
        case Op::Query: reply.accepted = 1; break;
        case Op::Attach:
            if (!active && request.path[0] && !request.path[std::size(request.path) - 1] &&
                CanAttach(request.kind)) {
                Start(request);
                reply.accepted = 1;
            }
            break;
        case Op::Detach:
            if (active) worker.request_stop();
            reply.accepted = 1;
            break;
        }
        reply.state = state.load();
        if (reply.state == State::Connecting || reply.state == State::Connected)
            std::copy(path.begin(), path.end(), reply.path);
        return reply;
    }
};
}  // namespace

Status Query() {
    const auto reply = Call(Op::Query);
    return {reply.state, reply.path};
}
bool Connect(const Device& device) { return Call(Op::Attach, &device).accepted != 0; }
bool Disconnect() { return Call(Op::Detach).accepted != 0; }

void NotifyChanged() {
    const KernelHandle changed(OpenEventW(EVENT_MODIFY_STATE, FALSE, kUsbChangedEvent));
    if (changed) SetEvent(changed.get());
}

void Run(std::stop_token stop) {
    const auto name = PipeName();
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (name.empty() || !ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;BA)S:(ML;;NW;;;HI)", SDDL_REVISION_1, &sd, nullptr)) return;
    SECURITY_ATTRIBUTES attributes{sizeof attributes, sd, FALSE};
    const FileHandle pipe(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, sizeof(Reply), sizeof(Request), 0, &attributes));
    LocalFree(sd);
    const KernelHandle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const KernelHandle quit(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    WSADATA wsa{};
    if (!pipe || !event || !quit || WSAStartup(MAKEWORD(2, 2), &wsa)) return;
    NotifyChanged();
    {
        Session session;
        const std::stop_callback cancel(stop, [&] { SetEvent(quit.get()); });
        while (!stop.stop_requested()) {
            OVERLAPPED io{};
            io.hEvent = event.get();
            ResetEvent(io.hEvent);
            if (!ConnectNamedPipe(pipe.get(), &io)) {
                const DWORD error = GetLastError();
                if (error == ERROR_IO_PENDING) {
                    const HANDLE waits[]{quit.get(), io.hEvent};
                    DWORD bytes;
                    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
                        CancelIoEx(pipe.get(), &io);
                        GetOverlappedResult(pipe.get(), &io, &bytes, TRUE);
                        break;
                    }
                    if (!GetOverlappedResult(pipe.get(), &io, &bytes, FALSE)) {
                        DisconnectNamedPipe(pipe.get());
                        continue;
                    }
                } else if (error == ERROR_NO_DATA) {
                    DisconnectNamedPipe(pipe.get());
                    continue;
                } else if (error != ERROR_PIPE_CONNECTED) break;
            }
            Request request{};
            if (!stop.stop_requested() && Peer(pipe.get(), false) && Transfer(pipe.get(), request, false)) {
                auto reply = session.Handle(request);
                BYTE ack{};
                if (Transfer(pipe.get(), reply, true)) Transfer(pipe.get(), ack, false);
            }
            DisconnectNamedPipe(pipe.get());
        }
    }
    WSACleanup();
    NotifyChanged();
}
}  // namespace WN::Usb
