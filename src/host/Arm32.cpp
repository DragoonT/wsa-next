// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include "host/Arm32.h"
#include "bluetooth/Log.h"
#include "host/Host.h"
#include "resources/resource.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <cstring>
#include <mutex>

namespace WN::Host {
namespace {

constexpr wchar_t kInAndroidSetting[] = L"Arm32InAndroid";  // Android's last answer (DWORD), 0 without one

// elevate/protocol.h
constexpr std::uint8_t kDebugState = 0x40, kDebugThenArm32 = 0x10;
constexpr std::uint32_t kArm32Magic = 0x32334D52;  // 'R','M','3','2'
constexpr std::uint8_t kArm32State = 0x80, kArm32Now = 0x01, kArm32Next = 0x02, kArm32Unsupported = 0x04, kArm32Failed = 0x08;

std::mutex g_lock;  // the three below: the host's main thread and the connection's
SOCKET g_android = INVALID_SOCKET;
bool g_understands = false;  // this Android knows the message
std::optional<bool> g_told;  // what it heard on this connection

void Tell() {
    const bool wanted = Arm32Enabled();
    if (g_android == INVALID_SOCKET || !g_understands || g_told == wanted) return;
    char message[sizeof kArm32Magic + 1];
    std::memcpy(message, &kArm32Magic, sizeof kArm32Magic);
    message[sizeof kArm32Magic] = wanted ? 1 : 0;
    // Five bytes fit in the socket's buffer: this does not wait for Android.
    if (::send(g_android, message, sizeof message, 0) == static_cast<int>(sizeof message)) g_told = wanted;
}

}  // namespace

std::optional<Arm32State> Arm32InAndroid() {
    const DWORD answer = Settings::ReadDword(kInAndroidSetting, 0);
    if ((answer & kArm32State) == 0) return std::nullopt;
    return Arm32State{(answer & kArm32Now) != 0, (answer & kArm32Next) != 0, (answer & kArm32Unsupported) != 0};
}

bool Arm32Possible() {
    if (const auto android = Arm32InAndroid()) return !android->unsupported;
    // ID_AA64PFR0_EL1 of the first core, as Windows keeps it. EL0, its lowest four bits: 1 runs 64-bit programs only,
    // 2 runs 32-bit ones, too.
    ULONGLONG features = 0;
    DWORD size = sizeof features;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"CP 4020", RRF_RT_REG_QWORD, nullptr, &features,
                     &size) != ERROR_SUCCESS)
        return true;  // not said: Android's kernel knows
    return (features & 0xF) == 2;
}

void Arm32Follow() {
    const std::scoped_lock guard(g_lock);
    // Without a connection there is no answer either: one from a host that ended in between is dropped.
    if (g_android == INVALID_SOCKET && Settings::ReadDword(kInAndroidSetting, 0) != 0) Settings::WriteDword(kInAndroidSetting, 0);
    Tell();
}

Arm32Link::Arm32Link(std::uintptr_t socket) {
    const std::scoped_lock guard(g_lock);
    g_android = static_cast<SOCKET>(socket);
    g_understands = false;
    g_told.reset();
}

Arm32Link::~Arm32Link() {
    {
        const std::scoped_lock guard(g_lock);
        g_android = INVALID_SOCKET;
        Settings::WriteDword(kInAndroidSetting, 0);
    }
    NotifyHostChanged();
}

void Arm32Link::Heard(std::uint8_t answer) {
    if ((answer & kDebugState) != 0) {  // the debug mode's, which says whether Android knows this, too
        if ((answer & kDebugThenArm32) == 0) {
            if (Arm32Enabled()) Bt::Log("android 32-bit ARM apps: this Android image does not have them");
            return;
        }
        const std::scoped_lock guard(g_lock);
        g_understands = true;
        Tell();
        return;
    }
    if ((answer & kArm32State) == 0) return;
    Settings::WriteDword(kInAndroidSetting, answer);
    const bool now = (answer & kArm32Now) != 0, next = (answer & kArm32Next) != 0;
    const bool unsupported = (answer & kArm32Unsupported) != 0, failed = (answer & kArm32Failed) != 0;
    Bt::Log("android 32-bit ARM apps: {}{}", now ? "on" : "off",
            unsupported ? ", not on this processor" : failed ? ", two starts with them failed" : now == next ? "" : next ? ", on from the next start" : ", off from the next start");
    // Android does without them: so does the setting, and turning it on again is another try.
    if ((unsupported || failed) && Arm32Enabled()) {
        (void)SetArm32Enabled(false);
        HostNotice(Text::Get(IDS_ARM32_HEADING), Text::Get(unsupported ? IDS_LOG_ARM32_UNSUPPORTED : IDS_LOG_ARM32_FAILED));
        const std::scoped_lock guard(g_lock);
        Tell();
    }
    NotifyHostChanged();
}

}  // namespace WN::Host
