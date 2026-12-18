// WSA-Next © 2026 Marek Wesołowski - wesmar
// Copying Android's data files: a move to another drive (core/DataMove.h), a backup and its return
// (core/Backup.h). WSA's disks are sparse files: a 128 GB userdata.vhdx may hold a few GB, the rest
// reading as zeros and taking no space. CopyFileExW writes those zeros out (a backup of 10.5 GB for
// 3 GB of data), so a sparse file is copied as one: only its data ranges are read and written.
#pragma once
#include "core/Install.h"
#include "support/Common.h"
#include <cstdint>
#include <filesystem>
#include <stop_token>

namespace WN::Core::FileCopy {

// One progress for several files, by bytes written; a request to stop cancels.
struct State {
    const ProgressSink* sink = nullptr;
    Progress progress;
    std::uint64_t before = 0;  // bytes written for the files done
    std::stop_token stop;

    void Report(std::uint64_t inFile);
};

// The drive of `folder` (an existing one) keeps sparse files: NTFS and ReFS do, FAT32 and exFAT
// (a USB stick) do not, and a sparse file copied there is written whole, zeros and all.
[[nodiscard]] bool KeepsSparse(const std::filesystem::path& folder);

// What copying `file` writes: a sparse file's data ranges, any other file whole (and every file
// whole when `sparseTarget` is false, see KeepsSparse). `attributes` and `size` as the caller found
// them.
[[nodiscard]] std::uint64_t Footprint(const std::filesystem::path& file, unsigned long attributes, std::uint64_t size,
                                      bool sparseTarget = true);
[[nodiscard]] std::uint64_t Footprint(const std::filesystem::path& file, bool sparseTarget = true);

// Copies `from` to `to`, a new file: a sparse file as a sparse file when the target drive keeps
// them, any other with CopyFileExW (past the file cache when it is bigger than 64 MB). Reports
// into `s` and adds the bytes written to s.before when done; a request to stop ends it with
// IDS_CANCELED. The caller deletes a part left behind by a failure.
Result<> Copy(const std::filesystem::path& from, const std::filesystem::path& to, State& s);

// Turns every 64 KB stretch of `file` that holds only zeros into a hole, as WSA does for what
// Android frees: the file reads the same byte for byte and takes only what holds data. An Android
// disk that lost its holes in a copy (Explorer, robocopy, a restore before WSA-Next 0.5.1) gets them
// back, and one that kept them gives back the zeros inside its blocks. `file` is a handle with read
// and write access that nothing else shares; `name` names it in errors. Reports into `s` by bytes
// read and adds them to s.before when done; a request to stop ends it with IDS_CANCELED, the holes
// made by then staying.
Result<> PunchZeros(void* file, const std::wstring& name, State& s);

}  // namespace WN::Core::FileCopy
