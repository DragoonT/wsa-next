// WSA-Next © 2026 Marek Wesołowski - wesmar
// A copy of Android's data and its return: the disks WSA keeps per user in the package's
// LocalCache (userdata.<n>.vhdx - apps, accounts, files - and metadata.<n>.vhdx), copied while WSA
// is stopped. For a new PC, a reinstallation, or before an experiment (Magisk, a test release).
// WSA 2407's layout does not encrypt /data, so a copy also starts on another PC; apps that keep
// keys in Android's keystore may ask to sign in again there. Administrator (stopping WSA).
#pragma once
#include "core/Install.h"
#include "support/Common.h"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace WN::Core::Backup {

inline constexpr wchar_t kInfoFile[] = L"backup.json";
// The data that a restoration replaced, kept in LocalCache until the next restoration.
inline constexpr wchar_t kPreviousFolder[] = L"WSA-Next data before restore";

// The package's LocalCache folder and the Android disks in it now.
[[nodiscard]] std::filesystem::path DataFolder();
[[nodiscard]] std::vector<std::filesystem::path> DataDisks();

struct Info {
    std::wstring created;   // local time, "2026-11-30 21:05"
    std::wstring release;   // the Android release installed when it was made
    std::uint64_t bytes = 0;
};
// A backup folder's backup.json; nullopt when the folder holds no backup.
std::optional<Info> Read(const std::filesystem::path& folder);

// Stops WSA and copies its data disks into a new folder "WSA-Next data <date>" inside `parent`;
// that folder. `release`: the installed Android release, recorded.
Result<std::filesystem::path> Save(const std::filesystem::path& parent, const std::wstring& release, const ProgressSink& progress,
                                   std::stop_token stop);

// Stops WSA and puts the backup in `folder` in place of the data disks; the current ones move to
// LocalCache\kPreviousFolder (replacing what an earlier restoration left there).
Result<> Restore(const std::filesystem::path& folder, const ProgressSink& progress, std::stop_token stop);

// The data a restoration replaced (kept as a safety net, see kPreviousFolder): its size, 0 when
// there is none, and its removal once the restored Android has proven itself.
[[nodiscard]] std::uint64_t PreviousBytes();
Result<> DiscardPrevious();

}  // namespace WN::Core::Backup
