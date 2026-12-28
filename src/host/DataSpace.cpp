// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include "host/DataSpace.h"
#include "bluetooth/Log.h"
#include "core/DataMove.h"
#include "resources/resource.h"
#include "support/Common.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <algorithm>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>

namespace WN::Host {
namespace {

constexpr std::uint64_t kGiB = 1ull << 30;
constexpr std::uint32_t kRoomMagic = 0x4D4F4F52;  // 'R','O','O','M' (elevate/protocol.h)

// Left to Windows on the drive: its own files there, and what the disk's file takes on top of
// Android's data. With less than twice as much free Android gets half of what there is, so that it
// can still start and clean up on a drive that is almost full.
constexpr std::uint64_t kLeftToWindows = 2 * kGiB;
std::uint64_t RoomForAndroid(std::uint64_t free) { return std::max(free - std::min(free, kLeftToWindows), free / 2); }

// Told again after a change of a 128th, at least this much: always less than what is left to Windows
// on a drive that matters, and no message for every small file.
constexpr std::uint64_t kSmallestChange = 64ull << 20;

// The user is told below each of these. The first still has room for a big game or its update, the
// second is the last call.
constexpr std::uint64_t kLimits[] = {10 * kGiB, 3 * kGiB};
// How many of kLimits the user was told about (DWORD): the setting keeps it across starts, so a
// drive that is always this full does not bring the same warning every day.
constexpr wchar_t kWarnedSetting[] = L"DataSpaceWarned";

std::mutex g_lock;  // the ones below; the windows, the VM and the connection come on their own threads
std::wstring g_root;  // the drive Android's data is on; empty while Android does not run
SOCKET g_android = INVALID_SOCKET;
std::uint64_t g_told = 0;  // the room Android knows about

DWORD LimitsAbove(std::uint64_t free) {
    return static_cast<DWORD>(std::ranges::count_if(kLimits, [free](std::uint64_t limit) { return free < limit; }));
}

void WarnIfLow(std::uint64_t free) {
    const DWORD warned = std::min(Settings::ReadDword(kWarnedSetting, 0), static_cast<DWORD>(std::size(kLimits)));
    if (const DWORD now = LimitsAbove(free); now > warned) {
        if (!g_hostNoticeListener.load()) return;  // no icon to tell it with, now or by the user's choice
        const std::wstring drive = g_root.ends_with(L'\\') ? g_root.substr(0, g_root.size() - 1) : g_root;
        Bt::Log("android data: only {} free on {}, the user is told", ToUtf8(FormatBytes(free)), ToUtf8(drive));
        Settings::WriteDword(kWarnedSetting, now);
        HostNotice(Text::Get(IDS_TRAY_DATA_SPACE), Text::Format(IDS_TRAY_DATA_SPACE_TEXT, FormatBytes(free), drive), g_root);
        return;
    }
    // A warning is due again only once there is a quarter more than its limit, not at every small
    // move around it.
    if (const DWORD still = LimitsAbove(free / 5 * 4); still < warned) Settings::WriteDword(kWarnedSetting, still);
}

void TellAndroid(std::uint64_t free, bool always) {
    if (g_android == INVALID_SOCKET) return;
    const std::uint64_t room = RoomForAndroid(free);
    const std::uint64_t change = room > g_told ? room - g_told : g_told - room;
    if (!always && change < std::max(kSmallestChange, room / 128)) return;
    char message[sizeof kRoomMagic + sizeof room];
    std::memcpy(message, &kRoomMagic, sizeof kRoomMagic);
    std::memcpy(message + sizeof kRoomMagic, &room, sizeof room);
    // Twelve bytes fit in the socket's buffer: this does not wait for Android.
    if (::send(g_android, message, sizeof message, 0) == static_cast<int>(sizeof message)) g_told = room;
}

void Look(bool always) {
    ULARGE_INTEGER free{};
    // Only the drive's root is asked, not the data's folder, which WSA-Next may be about to move.
    if (g_root.empty() || !GetDiskFreeSpaceExW(g_root.c_str(), &free, nullptr, nullptr)) return;
    WarnIfLow(free.QuadPart);
    TellAndroid(free.QuadPart, always);
}

void FindDrive() {
    const auto drive = Core::DataMove::DriveRoom();
    g_root = drive ? drive->root : std::wstring();
    if (drive)
        Bt::Log("android data: on {} ({}), {} free of {}", ToUtf8(drive->root), ToUtf8(drive->system), ToUtf8(FormatBytes(drive->free)),
                ToUtf8(FormatBytes(drive->total)));
}

void CALLBACK OnForeground(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG child, DWORD, DWORD) {
    if (!window || object != OBJID_WINDOW || child != CHILDID_SELF) return;
    const std::scoped_lock guard(g_lock);
    Look(false);
}

}  // namespace

void DataSpaceAtStart() {
    const std::scoped_lock guard(g_lock);
    FindDrive();
    Look(false);
}

void DataSpaceAtEnd() {
    const std::scoped_lock guard(g_lock);
    g_root.clear();
}

DataSpaceLink::DataSpaceLink(std::uintptr_t socket) {
    const std::scoped_lock guard(g_lock);
    g_android = static_cast<SOCKET>(socket);
    if (g_root.empty()) FindDrive();  // a host started while Android runs
    Look(true);
}

DataSpaceLink::~DataSpaceLink() {
    const std::scoped_lock guard(g_lock);
    g_android = INVALID_SOCKET;
}

void RunDataSpaceWatch(std::stop_token stop) {
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // this thread's queue, before anyone posts to it
    const DWORD thread = GetCurrentThreadId();
    std::stop_callback quit(stop, [thread] { PostThreadMessageW(thread, WM_QUIT, 0, 0); });
    const HWINEVENTHOOK hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnForeground, 0, 0,
                                               WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!hook) Bt::Log("android data: cannot follow the windows (error {}): its drive is looked at only when Android starts", GetLastError());
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    if (hook) UnhookWinEvent(hook);
}

}  // namespace WN::Host
