// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include "host/DebugMode.h"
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

constexpr wchar_t kInAndroidSetting[] = L"DebugInAndroid";  // Android's last answer (DWORD), 0 without one

// elevate/protocol.h
constexpr std::uint32_t kDebugMagic = 0x47554244;  // 'D','B','U','G'
constexpr std::uint8_t kDebugState = 0x40, kDebugNow = 0x01, kDebugNext = 0x02;

std::mutex g_lock;  // the two below: the host's main thread and the connection's
SOCKET g_android = INVALID_SOCKET;
std::optional<bool> g_told;  // what Android heard on this connection

void Tell() {
    const bool wanted = DebugModeWanted();
    if (g_android == INVALID_SOCKET || g_told == wanted) return;
    char message[sizeof kDebugMagic + 1];
    std::memcpy(message, &kDebugMagic, sizeof kDebugMagic);
    message[sizeof kDebugMagic] = wanted ? 1 : 0;
    // Five bytes fit in the socket's buffer: this does not wait for Android.
    if (::send(g_android, message, sizeof message, 0) == static_cast<int>(sizeof message)) g_told = wanted;
}

}  // namespace

bool DebugModeWanted() { return DebugModeEnabled() || ElevationEnabled(); }

std::optional<DebugModeState> DebugModeInAndroid() {
    const DWORD answer = Settings::ReadDword(kInAndroidSetting, 0);
    if ((answer & kDebugState) == 0) return std::nullopt;
    return DebugModeState{(answer & kDebugNow) != 0, (answer & kDebugNext) != 0};
}

void DebugModeFollow() {
    const std::scoped_lock guard(g_lock);
    // Without a connection there is no answer either: one from a host that ended in between is dropped.
    if (g_android == INVALID_SOCKET && Settings::ReadDword(kInAndroidSetting, 0) != 0) Settings::WriteDword(kInAndroidSetting, 0);
    Tell();
}

DebugModeLink::DebugModeLink(std::uintptr_t socket) {
    const std::scoped_lock guard(g_lock);
    g_android = static_cast<SOCKET>(socket);
    g_told.reset();
    Tell();
}

DebugModeLink::~DebugModeLink() {
    {
        const std::scoped_lock guard(g_lock);
        g_android = INVALID_SOCKET;
        Settings::WriteDword(kInAndroidSetting, 0);
    }
    NotifyHostChanged();
}

void DebugModeLink::Heard(std::uint8_t answer) {
    if ((answer & kDebugState) == 0) return;
    Settings::WriteDword(kInAndroidSetting, answer);
    const bool now = (answer & kDebugNow) != 0, next = (answer & kDebugNext) != 0;
    Bt::Log("android debug mode: {}{}", now ? "on" : "off", now == next ? "" : next ? ", on from the next start" : ", off from the next start");
    NotifyHostChanged();
    // An open window restarts Android after its own switch and otherwise says it in its log. Going
    // off needs no notice: root for apps is refused at once in any case.
    if (next && !now && DebugModeWanted() && !FindWindowW(kMainWindowClass, nullptr))
        HostNotice(Text::Get(IDS_DEBUG_MODE_HEADING), Text::Get(IDS_LOG_DEBUG_MODE_NEXT));
}

}  // namespace WN::Host
