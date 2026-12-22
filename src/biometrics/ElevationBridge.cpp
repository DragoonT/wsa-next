// WSA-Next © 2026 Marek Wesołowski - wesmar
// Elevation bridge: Android's elevation daemon in WSA <-> Hyper-V socket ("WSEV") <-> Windows Hello.
#include <winsock2.h>
#include <Windows.h>
#include <objbase.h>
#include "biometrics/ElevationBridge.h"
#include "biometrics/ElevationProtocol.h"
#include "biometrics/WindowsHello.h"
#include "bluetooth/Log.h"
#include "core/KernelSu.h"
#include "core/Magisk.h"
#include "host/Guest.h"
#include "host/Host.h"
#include "support/Common.h"
#include "support/HostEvents.h"
#include "support/Sha256.h"
#include "support/Text.h"
#include <atomic>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace WN::Bio::Elevation {
namespace {

constexpr std::size_t kShownPackage = 200, kShownCommand = 300;

bool RecvExact(SOCKET s, void* dst, std::size_t size) {
    auto* out = static_cast<char*>(dst);
    std::size_t done = 0;
    while (done < size) {
        const int n = recv(s, out + done, static_cast<int>(size - done), 0);
        if (n <= 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
}

bool SendAll(SOCKET s, const void* src, std::size_t size) {
    const auto* in = static_cast<const char*>(src);
    std::size_t done = 0;
    while (done < size) {
        const int n = ::send(s, in + done, static_cast<int>(size - done), 0);
        if (n <= 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
}

struct Request {
    std::uint32_t id = 0, uid = 0;
    std::string package, command;
};

std::optional<Request> ParseRequest(std::span<const std::uint8_t> p) {
    std::size_t at = 0;
    auto u32 = [&](std::uint32_t& v) {
        if (p.size() - at < 4) return false;
        v = p[at] | (p[at + 1] << 8) | (p[at + 2] << 16) | (static_cast<std::uint32_t>(p[at + 3]) << 24);
        at += 4;
        return true;
    };
    auto text = [&](std::string& v) {
        if (p.size() - at < 2) return false;
        const std::size_t n = p[at] | (p[at + 1] << 8);
        at += 2;
        if (p.size() - at < n) return false;
        v.assign(reinterpret_cast<const char*>(p.data() + at), n);
        at += n;
        return true;
    };
    Request r;
    if (!u32(r.id) || !u32(r.uid) || !text(r.package) || !text(r.command)) return std::nullopt;
    return r;
}

// What the guest says is shown, but tamed: package names keep their own alphabet, a command loses
// control and direction-changing characters (which could make it read as something else).
std::wstring ShownPackage(const std::string& package) {
    std::wstring out;
    for (const char c : package.substr(0, kShownPackage)) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == ',' || c == ':' || c == '-';
        out += plain ? static_cast<wchar_t>(c) : L'?';
    }
    return out;
}

std::wstring ShownCommand(const std::string& command) {
    std::wstring out;
    for (const wchar_t c : FromUtf8(command)) {
        // C0/C1 controls, zero-width and direction marks, line/paragraph separators, BOM.
        const bool hidden = c < 0x20 || (c >= 0x7F && c <= 0x9F) || c == 0x061C || (c >= 0x200B && c <= 0x200F) || c == 0x2028 ||
                            c == 0x2029 || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069) || c == 0xFEFF;
        out += hidden ? L'?' : c;
        if (out.size() >= kShownCommand) {
            out += L"…";
            break;
        }
    }
    return out;
}

// For the log: one line per entry, whatever the guest sent.
std::string OneLine(std::string text) {
    for (char& c : text)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = '?';
    return text;
}

// Who asks and for what, as the dialog and the notification name them.
std::wstring ShownApp(const Request& r) {
    if (r.uid == 0) return L"root";
    if (r.uid == 2000) return L"adb shell";
    if (!r.package.empty()) return ShownPackage(r.package);
    return Text::Get(IDS_ELEVATE_APP_UID);
}

std::wstring ShownWhat(const Request& r) {
    return r.command.empty() ? Text::Get(IDS_ELEVATE_SHELL) : L"“" + ShownCommand(r.command) + L"”";
}

Status MapVerify(VerifyResult result) {
    switch (result) {
    case VerifyResult::Verified: return Status::Granted;
    case VerifyResult::NotAvailable: return Status::NotAvailable;
    case VerifyResult::Busy: return Status::Busy;
    default: return Status::Denied;
    }
}

const char* StatusName(Status s) {
    switch (s) {
    case Status::Granted: return "granted";
    case Status::NotAvailable: return "refused (Windows Hello is not set up)";
    case Status::Busy: return "refused (busy)";
    default: return "denied";
    }
}

// The APK of Magisk mode or KernelSU-Next mode, sent before the switch so that Android has it when
// the switch comes: exactly the bytes whose SHA-256 matches the one recorded when it was downloaded.
void SendApk(SOCKET socket, Op op, const char* what, const std::optional<Core::ApkStore::Stored>& stored) {
    if (!stored) {
        Bt::Log("elevate: {} mode is on, but there is no verified APK for it", what);
        return;
    }
    std::ifstream in(stored->apk, std::ios::binary);
    const std::vector<char> data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    Sha256 hash;
    if (data.empty() || data.size() > kMaxApk || !hash.ok() || !hash.Update(data.data(), data.size()) || hash.Finish() != stored->sha256) {
        Bt::Log("elevate: the {} APK changed since it was checked; not sent", what);
        return;
    }
    const FrameHeader frame{kMagic, static_cast<std::uint8_t>(op), 0, 0};
    const auto length = static_cast<std::uint32_t>(data.size());
    if (SendAll(socket, &frame, sizeof frame) && SendAll(socket, &length, sizeof length) && SendAll(socket, data.data(), data.size()))
        Bt::Log("elevate: {} {} sent to Android ({} bytes)", what, OneLine(ToUtf8(stored->version)), data.size());
}

void RunSession(std::uintptr_t handle, Mode mode) {
    const auto socket = static_cast<SOCKET>(handle);
    std::mutex sendLock;
    // Bits 7 and 6 only when a root mode matters: Android images before Magisk mode take exactly 0
    // or 1. Both together, so that a daemon that knows only Magisk still answers (and so says that
    // it has no KernelSU-Next); Magisk and KernelSU-Next are never both on.
    const bool modes = mode.magisk || mode.kernelSu || mode.cleanupOnly || Host::MagiskOffPending() || Host::KernelSuOffPending();
    {
        std::uint8_t status = mode.su && !mode.magisk && !mode.kernelSu ? kConfigSu : 0;
        if (modes) {
            status |= kConfigKnowsMagisk | kConfigKnowsKernelSu;
            if (mode.magisk) status |= kConfigMagisk;
            else if (mode.kernelSu) status |= kConfigKernelSu;
        }
        if (mode.magisk) SendApk(socket, Op::MagiskApk, "Magisk", Core::Magisk::Verified());
        else if (mode.kernelSu) SendApk(socket, Op::KernelSuApk, "KernelSU-Next", Core::KernelSu::Verified());
        const FrameHeader config{kMagic, static_cast<std::uint8_t>(Op::Config), status, 0};
        SendAll(socket, &config, sizeof config);
    }
    auto answer = [&](Status status, std::uint32_t id) {
        // One message, one buffer: header and the request id.
        std::uint8_t message[sizeof(FrameHeader) + 4];
        const FrameHeader frame{kMagic, static_cast<std::uint8_t>(Op::Answer), static_cast<std::uint8_t>(status), 4};
        std::memcpy(message, &frame, sizeof frame);
        for (int i = 0; i < 4; ++i) message[sizeof frame + i] = static_cast<std::uint8_t>(id >> (8 * i));
        std::lock_guard guard(sendLock);
        SendAll(socket, message, sizeof message);
    };

    std::atomic<bool> deciding{false};
    std::atomic<std::uint32_t> current{0};
    std::stop_source cancel;
    std::jthread decider;
    for (;;) {
        FrameHeader frame{};
        if (!RecvExact(socket, &frame, sizeof frame)) break;
        if (frame.magic != kMagic || frame.payloadLen > kMaxPayload) {
            Bt::Log("elevate: invalid frame (magic=0x{:08X}, len={}), dropping the connection", frame.magic, frame.payloadLen);
            break;
        }
        std::vector<std::uint8_t> payload(frame.payloadLen);
        if (!payload.empty() && !RecvExact(socket, payload.data(), payload.size())) break;

        if (static_cast<Op>(frame.op) == Op::Config) {
            if (frame.status & kConfigKnowsMagisk) {
                const bool on = (frame.status & kConfigMagisk) != 0;
                Bt::Log("elevate: Magisk mode is {} in Android (from its next start)", on ? "on" : "off");
                Host::ConfirmMagisk(on);
            }
            if (frame.status & kConfigKnowsKernelSu) {
                const bool on = (frame.status & kConfigKernelSu) != 0;
                Bt::Log("elevate: KernelSU-Next mode is {} in Android (from its next start)", on ? "on" : "off");
                Host::ConfirmKernelSu(on);
            } else if (modes) {
                // Android without KernelSU-Next's module: nothing of it can be on there.
                if (mode.kernelSu) Bt::Log("elevate: this Android image has no KernelSU-Next module");
                Host::ConfirmKernelSu(false);
            }
            continue;
        }
        if (static_cast<Op>(frame.op) == Op::MagiskApk || static_cast<Op>(frame.op) == Op::KernelSuApk) {
            Bt::Log("elevate: Android {} the {} APK", frame.status == kApkStored ? "stored" : "could not store",
                    static_cast<Op>(frame.op) == Op::MagiskApk ? "Magisk" : "KernelSU-Next");
            continue;
        }
        if (static_cast<Op>(frame.op) == Op::Request) {
            const auto request = ParseRequest(payload);
            if (!request) {
                Bt::Log("elevate: malformed request, dropping the connection");
                break;
            }
            if (mode.cleanupOnly) {  // root for apps is off: the bridge runs only to turn a mode off
                answer(Status::Denied, request->id);
                continue;
            }
            if (deciding.exchange(true)) {
                answer(Status::Busy, request->id);
                continue;
            }
            if (decider.joinable()) decider.join();  // the previous request has been answered
            cancel = std::stop_source();
            current = request->id;
            decider = std::jthread([&, r = *request, token = cancel.get_token()](std::stop_token) {
                const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                const std::wstring app = ShownApp(r), what = ShownWhat(r);
                const std::wstring prompt = Text::Format(IDS_ELEVATE_PROMPT, app, r.uid, what);
                Bt::Log("elevate: {} (uid {}) asks for root: {}", OneLine(r.package.empty() ? "?" : r.package), r.uid,
                        r.command.empty() ? std::string("<interactive shell>") : OneLine(r.command));
                const Status status = MapVerify(RequestVerification(prompt, token));
                Bt::Log("elevate: request {} {}", r.id, StatusName(status));
                deciding = false;  // before the answer: the next request may follow it at once, and joins this thread
                answer(status, r.id);
                // Every grant shows on Windows afterwards too (the host's icon), not only in the log.
                if (status == Status::Granted) HostNotice(Text::Get(IDS_TRAY_ROOT_GRANTED), Text::Format(IDS_TRAY_ROOT_GRANTED_TEXT, app, r.uid, what));
                if (SUCCEEDED(com)) CoUninitialize();
            });
        } else if (static_cast<Op>(frame.op) == Op::Cancel && payload.size() >= 4) {
            const std::uint32_t id = payload[0] | (payload[1] << 8) | (payload[2] << 16) | (static_cast<std::uint32_t>(payload[3]) << 24);
            if (deciding && id == current) cancel.request_stop();
        }
    }
    cancel.request_stop();  // the daemon is gone: close a dialog that is still open
}

}  // namespace

void RunBridge(std::stop_token stop, Mode mode) {
    // A standard user's host serves Android too (Guest::FindWsaVm finds the VM without HCS, #231).
    const char* modeName = mode.magisk ? "Magisk" : mode.kernelSu ? "KernelSU-Next" : mode.cleanupOnly ? "turning off" : "none";
    Bt::Log("elevation bridge ready (vsock port 0x{:08X}, su for root apps {}, root mode {})", kBridgePort,
            mode.su && !mode.magisk && !mode.kernelSu ? "on" : "off", modeName);
    Guest::Serve(kBridgePort, "Android elevation daemon", [mode](std::uintptr_t socket, std::stop_token) { RunSession(socket, mode); }, stop);
    Bt::Log("elevation bridge stopped");
}

}  // namespace WN::Bio::Elevation
