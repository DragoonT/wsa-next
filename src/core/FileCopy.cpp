// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <winioctl.h>
#include "core/FileCopy.h"
#include "resources/resource.h"
#include "support/Handle.h"
#include "support/Text.h"
#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

namespace fs = std::filesystem;

namespace WN::Core::FileCopy {
namespace {

constexpr DWORD kChunk = 4u << 20;                  // a read and write of a sparse file's data
constexpr DWORD kUnit = 64u << 10;                  // NTFS frees a sparse file's space in such units
constexpr std::uint64_t kUnbuffered = 64ull << 20;  // bigger files are copied past the file cache

// The parts of a sparse file that hold data (the rest reads as zeros and takes no space).
std::optional<std::vector<FILE_ALLOCATED_RANGE_BUFFER>> DataRanges(HANDLE file, LONGLONG size) {
    std::vector<FILE_ALLOCATED_RANGE_BUFFER> ranges, chunk(512);
    FILE_ALLOCATED_RANGE_BUFFER query{};
    query.Length.QuadPart = size;
    while (query.Length.QuadPart > 0) {
        DWORD got = 0;
        const BOOL ok = DeviceIoControl(file, FSCTL_QUERY_ALLOCATED_RANGES, &query, sizeof query, chunk.data(),
                                        static_cast<DWORD>(chunk.size() * sizeof chunk[0]), &got, nullptr);
        if (!ok && GetLastError() != ERROR_MORE_DATA) return std::nullopt;
        const std::size_t n = got / sizeof chunk[0];
        ranges.insert(ranges.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n));
        if (ok || n == 0) break;
        const FILE_ALLOCATED_RANGE_BUFFER& last = ranges.back();
        query.FileOffset.QuadPart = last.FileOffset.QuadPart + last.Length.QuadPart;
        query.Length.QuadPart = size - query.FileOffset.QuadPart;
    }
    return ranges;
}

DWORD CALLBACK OnCopied(LARGE_INTEGER, LARGE_INTEGER transferred, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID data) {
    auto& s = *static_cast<State*>(data);
    if (s.stop.stop_requested()) return PROGRESS_CANCEL;
    s.Report(static_cast<std::uint64_t>(transferred.QuadPart));
    return PROGRESS_CONTINUE;
}

// A sparse file as a sparse file: only its data ranges are read and written.
Result<> CopySparse(const fs::path& from, const fs::path& to, State& s) {
    const std::wstring what = Text::Format(IDS_BACKUP_COPYING, from.filename().wstring());
    const FileHandle in(CreateFileW(from.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!in) return Fail(ErrorText(what, GetLastError()));
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(in.get(), &size)) return Fail(ErrorText(what, GetLastError()));
    const auto ranges = DataRanges(in.get(), size.QuadPart);
    if (!ranges) return Fail(ErrorText(what, GetLastError()));
    const FileHandle out(CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!out) return Fail(ErrorText(what, GetLastError()));
    DWORD unused = 0;
    FILE_END_OF_FILE_INFO end{size};
    if (!DeviceIoControl(out.get(), FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &unused, nullptr) ||
        !SetFileInformationByHandle(out.get(), FileEndOfFileInfo, &end, sizeof end))
        return Fail(ErrorText(what, GetLastError()));
    const auto buffer = std::make_unique_for_overwrite<std::byte[]>(kChunk);
    std::uint64_t written = 0;
    for (const FILE_ALLOCATED_RANGE_BUFFER& range : *ranges) {
        LONGLONG at = range.FileOffset.QuadPart;
        const LONGLONG stop = std::min(range.FileOffset.QuadPart + range.Length.QuadPart, size.QuadPart);
        while (at < stop) {
            if (s.stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
            OVERLAPPED position{};
            position.Offset = static_cast<DWORD>(at);
            position.OffsetHigh = static_cast<DWORD>(at >> 32);
            DWORD read = 0, wrote = 0;
            if (!ReadFile(in.get(), buffer.get(), static_cast<DWORD>(std::min<LONGLONG>(stop - at, kChunk)), &read, &position))
                return Fail(ErrorText(what, GetLastError()));
            if (read == 0) break;
            if (!WriteFile(out.get(), buffer.get(), read, &wrote, &position) || wrote != read) return Fail(ErrorText(what, GetLastError()));
            at += read;
            written += read;
            s.Report(written);
        }
    }
    FILETIME created{}, accessed{}, changed{};
    if (GetFileTime(in.get(), &created, &accessed, &changed)) SetFileTime(out.get(), &created, &accessed, &changed);
    return {};
}

// The block holds only zeros.
bool AllZero(const std::byte* data, std::size_t size) {
    return size == 0 || (data[0] == std::byte{0} && std::memcmp(data, data + 1, size - 1) == 0);
}

}  // namespace

void State::Report(std::uint64_t inFile) {
    progress.done = before + inFile;
    const int permille = progress.total ? static_cast<int>(std::min<std::uint64_t>(progress.done, progress.total) * 1000 / progress.total) : -1;
    if (permille != progress.permille) {  // a message per step of the bar, not per megabyte
        progress.permille = permille;
        (*sink)(progress);
    }
}

bool KeepsSparse(const fs::path& folder) {
    wchar_t root[MAX_PATH]{};
    DWORD flags = 0;
    if (!GetVolumePathNameW(folder.c_str(), root, MAX_PATH) || !GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0))
        return false;  // written whole: right on any drive
    return (flags & FILE_SUPPORTS_SPARSE_FILES) != 0;
}

std::uint64_t Footprint(const fs::path& file, unsigned long attributes, std::uint64_t size, bool sparseTarget) {
    if (!sparseTarget || !(attributes & FILE_ATTRIBUTE_SPARSE_FILE)) return size;
    const FileHandle in(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
    const auto ranges = in ? DataRanges(in.get(), static_cast<LONGLONG>(size)) : std::nullopt;
    if (!ranges) {
        // Held by a running WSA: what the file system has allocated for it, close enough for a size.
        DWORD high = 0;
        const DWORD low = GetCompressedFileSizeW(file.c_str(), &high);
        if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return size;
        return std::min((static_cast<std::uint64_t>(high) << 32) | low, size);
    }
    std::uint64_t total = 0;
    for (const auto& r : *ranges) total += static_cast<std::uint64_t>(r.Length.QuadPart);
    return std::min(total, size);
}

std::uint64_t Footprint(const fs::path& file, bool sparseTarget) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data)) return 0;
    return Footprint(file, data.dwFileAttributes, (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow,
                     sparseTarget);
}

Result<> Copy(const fs::path& from, const fs::path& to, State& s) {
    WIN32_FILE_ATTRIBUTE_DATA source{};
    if (!GetFileAttributesExW(from.c_str(), GetFileExInfoStandard, &source))
        return Fail(ErrorText(Text::Format(IDS_BACKUP_COPYING, from.filename().wstring()), GetLastError()));
    const std::uint64_t size = (static_cast<std::uint64_t>(source.nFileSizeHigh) << 32) | source.nFileSizeLow;
    const bool sparse = (source.dwFileAttributes & FILE_ATTRIBUTE_SPARSE_FILE) && KeepsSparse(to.parent_path());
    const std::uint64_t footprint = Footprint(from, source.dwFileAttributes, size, sparse);
    if (sparse) {
        if (auto r = CopySparse(from, to, s); !r) return r;
        SetFileAttributesW(to.c_str(), source.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_ARCHIVE));
    } else {
        BOOL cancel = FALSE;
        const DWORD flags = COPY_FILE_FAIL_IF_EXISTS | (size > kUnbuffered ? COPY_FILE_NO_BUFFERING : 0);
        if (!CopyFileExW(from.c_str(), to.c_str(), OnCopied, &s, &cancel, flags)) {
            const DWORD error = GetLastError();
            if (error == ERROR_REQUEST_ABORTED || s.stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
            return Fail(ErrorText(Text::Format(IDS_BACKUP_COPYING, from.filename().wstring()), error));
        }
    }
    s.before += footprint;
    WIN32_FILE_ATTRIBUTE_DATA copied{};
    if (!GetFileAttributesExW(to.c_str(), GetFileExInfoStandard, &copied) ||
        ((static_cast<std::uint64_t>(copied.nFileSizeHigh) << 32) | copied.nFileSizeLow) != size)
        return Fail(Text::Format(IDS_MOVE_COPY_DIFFERS, to.wstring()));
    return {};
}

Result<> PunchZeros(void* handle, const std::wstring& name, State& s) {
    const HANDLE file = static_cast<HANDLE>(handle);
    const std::wstring what = Text::Format(IDS_COMPACT_CHECKING, name);
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) return Fail(ErrorText(what, GetLastError()));
    DWORD unused = 0;
    FILE_SET_SPARSE_BUFFER sparse{TRUE};
    if (!DeviceIoControl(file, FSCTL_SET_SPARSE, &sparse, sizeof sparse, nullptr, 0, &unused, nullptr)) return Fail(ErrorText(what, GetLastError()));
    const auto ranges = DataRanges(file, size.QuadPart);
    if (!ranges) return Fail(ErrorText(what, GetLastError()));
    // Only whole units are given back: each range's ends are rounded inwards to kUnit.
    auto punch = [&](LONGLONG from, LONGLONG to) {
        if (to <= from) return true;
        FILE_ZERO_DATA_INFORMATION zero{};
        zero.FileOffset.QuadPart = from;
        zero.BeyondFinalZero.QuadPart = to;
        return DeviceIoControl(file, FSCTL_SET_ZERO_DATA, &zero, sizeof zero, nullptr, 0, &unused, nullptr) != FALSE;
    };
    const auto buffer = std::make_unique_for_overwrite<std::byte[]>(kChunk);
    std::uint64_t read = 0;
    for (const FILE_ALLOCATED_RANGE_BUFFER& range : *ranges) {
        const LONGLONG first = (range.FileOffset.QuadPart + kUnit - 1) / kUnit * kUnit;
        const LONGLONG end = std::min(range.FileOffset.QuadPart + range.Length.QuadPart, size.QuadPart) / kUnit * kUnit;
        LONGLONG zeros = -1;  // where the stretch of zeros being read began
        LONGLONG at = first;
        while (at < end) {
            if (s.stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
            OVERLAPPED position{};
            position.Offset = static_cast<DWORD>(at);
            position.OffsetHigh = static_cast<DWORD>(at >> 32);
            DWORD got = 0;
            if (!ReadFile(file, buffer.get(), static_cast<DWORD>(std::min<LONGLONG>(end - at, kChunk)), &got, &position))
                return Fail(ErrorText(what, GetLastError()));
            got = got / kUnit * kUnit;
            if (got == 0) break;
            for (DWORD i = 0; i < got; i += kUnit) {
                const bool zero = AllZero(buffer.get() + i, kUnit);
                if (zero && zeros < 0) zeros = at + i;
                if (!zero && zeros >= 0) {
                    if (!punch(zeros, at + i)) return Fail(ErrorText(what, GetLastError()));
                    zeros = -1;
                }
            }
            at += got;
            read += got;
            s.Report(read);
        }
        // Up to what was read, not to the range's end: a read that came back short proves nothing beyond it.
        if (zeros >= 0 && !punch(zeros, at)) return Fail(ErrorText(what, GetLastError()));
    }
    s.before += read;
    return {};
}

}  // namespace WN::Core::FileCopy
