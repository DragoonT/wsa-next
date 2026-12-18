// WSA-Next © 2026 Marek Wesołowski - wesmar
// A bigger Android data disk (#129). WSA keeps /data in userdata.<n>.vhdx in the package's LocalCache
// (or where core/DataMove.h moved it): a dynamic VHDX of 128 GB, the file NTFS sparse and often
// compressed, which Hyper-V's Resize-VHD refuses. Grow makes the virtual disk bigger through the
// virtual disk API, which opens such files when asked to, and Android grows its ext4 file system to
// the disk as it mounts /data (system/core patch 0004). The file on Windows still grows only as
// Android stores more; the disk cannot get smaller again. Administrator (stopping WSA).
#pragma once
#include "core/Install.h"
#include "support/Common.h"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>

namespace WN::Core::DataSize {

// The sizes File > Size of the Android data disk offers, in GB; WSA's own disk is the first.
inline constexpr std::uint32_t kSizesGb[] = {128, 256, 512, 1024, 2048};
// Android's ext4 on WSA's disk numbers its 4 KB blocks in 32 bits.
inline constexpr std::uint64_t kMaxBytes = 16ull << 40;

struct Disk {
    std::filesystem::path file;  // userdata.<n>.vhdx
    std::uint64_t size = 0;      // the disk Android sees
    std::uint64_t used = 0;      // what the file takes on its drive
};
// Android's data disk and its size, read while WSA runs too; nullopt while there is none (Android
// never started for this user) or its file is not a VHDX that can be read.
[[nodiscard]] std::optional<Disk> Current();

// "256 GB", "2 TB" (binary units, as Windows shows disks).
[[nodiscard]] std::wstring SizeText(std::uint64_t bytes);

// Makes Android's data disk `bytes` big, more than now and kMaxBytes at most. WSA stops for it
// and starts again afterwards if it was running.
Result<> Grow(std::uint64_t bytes);

// What Android's disks take on their drive before and after Compact.
struct Compacted {
    std::uint64_t before = 0, after = 0;
};
// Gives back the space in Android's disks that holds only zeros (FileCopy::PunchZeros): nothing in
// Android changes. Android already gives back what it deletes as it deletes it (/data is mounted
// with discard), so a disk that kept its holes frees little, about 1 GB of 38 on a PC used for
// weeks; one that lost them in a copy frees all of them. WSA stops for it and starts again
// afterwards if it was running; a request to stop ends it early, the space freed by then staying.
Result<Compacted> Compact(const ProgressSink& progress, std::stop_token stop);

}  // namespace WN::Core::DataSize
