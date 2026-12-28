// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android's data on another drive (D#235). WSA keeps it per user in the package's LocalCache
// (userdata.<n>.vhdx - apps, accounts, files - metadata.<n>.vhdx and WSA's shared folders), on the
// system drive. Move copies that folder to a chosen one while WSA is stopped and leaves a junction (a
// directory mount point) in its place, so WSA, Windows and WSA-Next's backups find the data as before.
// A junction rather than a hard link: hard links join files, and only on one volume. A link made by
// hand (mklink /J, or a directory symbolic link) counts as moved too. Administrator (stopping WSA).
#pragma once
#include "core/Install.h"
#include "support/Common.h"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>

namespace WN::Core::DataMove {

// The folder Move makes inside a chosen folder that is not empty, or that is a drive.
inline constexpr wchar_t kFolderName[] = L"WSA-Next Android data";

struct Place {
    std::filesystem::path cache;  // the package's LocalCache
    std::filesystem::path real;   // where the data is: `cache` itself, or where its link leads
    bool moved = false;           // `cache` is a link
    bool reachable = true;        // `real` is there (a moved one may be on a drive that is not)
};
// Where Android's data is now; nullopt while there is none (Android never started for this user).
[[nodiscard]] std::optional<Place> Current();

// The drive Android's data is really on, through every link on the way to it; nullopt while there is
// no data, or its drive is not there.
struct Drive {
    std::wstring root;        // "F:\\", or the folder the volume is mounted at
    std::wstring system;      // "NTFS"
    std::uint64_t free = 0, total = 0;
};
[[nodiscard]] std::optional<Drive> DriveRoom();

// The size of the data in `place`, as it takes on a drive (sparse files without their holes).
[[nodiscard]] std::uint64_t Size(const Place& place);

// The folder Move puts the data in for the folder `chosen`: `chosen` itself while it does not exist
// or is empty, otherwise (and for a drive) kFolderName inside it.
[[nodiscard]] std::filesystem::path Destination(const std::filesystem::path& chosen);

// Whether Move(`to`) can go ahead, checked without changing anything: the data is there, `to` is a
// new or empty folder on a local NTFS or ReFS drive outside the data and WSA's package data, with
// room for a copy. Empty `to`: back into LocalCache.
Result<> Check(const std::filesystem::path& to);

struct Moved {
    std::filesystem::path folder;  // where the data is now
    std::wstring leftover;         // the old copy could not be deleted completely: why (empty: it is gone)
};
// Moves Android's data to the folder `to` (Destination's), or back into LocalCache when `to` is
// empty. WSA stops first and starts again afterwards if it was running. The data is copied (moved
// at once on the same volume) and checked before LocalCache changes, so a failure or a cancel
// leaves it where it was; the old copy is deleted last.
Result<Moved> Move(const std::filesystem::path& to, const ProgressSink& progress, std::stop_token stop);

// Uninstall with Android's data: deletes moved data and its link (removing the package takes
// LocalCache's own folder). Nothing to do while the data was not moved.
Result<> RemoveMoved();

}  // namespace WN::Core::DataMove
