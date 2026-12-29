// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android storage in Windows, with or without a drive letter (discussions #90 and #286). Setting
// "AndroidDrive", off by default, applied to the running host like Bluetooth: 1 for a drive letter, the
// text "unc" for the path alone.
//
// In Android, wsa-smbd hands /sdcard (/data/media/0) to the kernel's SMB server, which listens on
// Android's loopback only (device/wsa/wsa_x86_64/smb). While the setting is on and WSA runs, this
// host:
// - turns the drive on in Android over vsock "WSSM" with the NT hash of its password. The password
//   is derived from the seed DPAPI keeps for this Windows user (host/Identity.h): nobody types it,
//   and it is not stored anywhere;
// - listens on 127.0.0.1 on a port Windows picks once and that it keeps (Windows' SMB client reaches no other loopback
//   address: 127.0.0.2 fails with 1231 before it connects), and relays each connection to Android
//   over vsock. The drive does not depend on WSA's network mode or Android's
//   address, and nothing outside this PC reaches it;
// - connects \\127.0.0.1\Android with or without a drive letter in the user's logon session (this host runs
//   elevated, Explorer does not) with that port, and removes the mapping when WSA or the setting
//   ends. It writes down each mapping it makes and removes no other. SMB on a port other than 445 needs Windows 11 24H2 (build 26100).
#pragma once
#include <Windows.h>
#include <cstdint>
#include <stop_token>
#include <string>

namespace WN::Host {

inline constexpr std::uint32_t kSharePort = 0x5753534D;  // "WSSM"

// Windows maps SMB shares on a port other than 445 (Windows 11 24H2, build 26100, and later).
[[nodiscard]] bool AndroidDriveSupported();

// The drive letter or UNC path while connected. Empty otherwise.
[[nodiscard]] std::wstring AndroidDrivePath();

// Lets the running drive go of its mappings, before it is stopped because the user turned it off.
// Taken away by force, the drive would lose what Windows had not written out of an open file yet.
enum class DriveRelease {
    Gone,
    Busy,   // a program has a file open there; the drive stays as it was
    Later,  // something is open by the path without a letter, or was read a moment ago (Windows keeps
            // such a file open for 13 s more): try again after AndroidDriveTraffic
};
[[nodiscard]] DriveRelease ReleaseAndroidDrive();

// For this host's end, after RunAndroidDrive: lets Explorer take the notices still queued for it. A shell
// that does not answer holds this up for a second at most.
void FinishDriveNotices();

// Set (auto-reset) when Windows sends something to the drive, as it does when a file closes.
[[nodiscard]] HANDLE AndroidDriveTraffic();

// Keeps the drive while WSA runs, until `stop`.
void RunAndroidDrive(std::stop_token stop, bool unc);

}  // namespace WN::Host
