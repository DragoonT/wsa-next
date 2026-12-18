// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <winioctl.h>
#include <virtdisk.h>
#include "core/DataSize.h"
#include "core/Backup.h"
#include "core/DataLock.h"
#include "core/DataMove.h"
#include "core/FileCopy.h"
#include "host/Guest.h"
#include "install/Package.h"
#include "resources/resource.h"
#include "support/Handle.h"
#include "support/Text.h"
#include <algorithm>
#include <cstring>
#include <expected>
#include <vector>

#pragma comment(lib, "virtdisk.lib")

namespace fs = std::filesystem;

namespace WN::Core::DataSize {
namespace {

// VHDX (MS-VHDX): the region table at 192 KB (a copy at 256 KB) points to the metadata region,
// whose table holds the virtual disk size.
constexpr std::uint64_t kRegionTables[] = {192 * 1024, 256 * 1024};
constexpr GUID kMetadataRegion = {0x8B7CA206, 0x4790, 0x4B9A, {0xB8, 0xFE, 0x57, 0x5F, 0x05, 0x0F, 0x88, 0x6E}};
constexpr GUID kVirtualDiskSize = {0x2FA54224, 0xCD1B, 0x4876, {0xB2, 0x11, 0x5D, 0xBE, 0xD8, 0x3B, 0xF4, 0xB8}};
constexpr GUID kVendorMicrosoft = {0xEC984AEC, 0xA0F9, 0x47E9, {0x90, 0x1F, 0x71, 0x41, 0x5A, 0x66, 0x34, 0x5B}};
constexpr std::uint32_t kRegionEntries = 2047;  // what 64 KB holds
constexpr std::uint16_t kMetadataEntries = 2047;

bool ReadAt(HANDLE file, std::uint64_t offset, void* data, DWORD size) {
    OVERLAPPED at{};
    at.Offset = static_cast<DWORD>(offset);
    at.OffsetHigh = static_cast<DWORD>(offset >> 32);
    DWORD read = 0;
    return ReadFile(file, data, size, &read, &at) && read == size;
}

template <class T>
T Field(const std::byte* data, std::size_t offset) {
    T value{};
    std::memcpy(&value, data + offset, sizeof value);
    return value;
}

std::optional<std::uint64_t> VirtualSize(const fs::path& vhdx) {
    const FileHandle file(CreateFileW(vhdx.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!file) return std::nullopt;
    char signature[8]{};
    if (!ReadAt(file.get(), 0, signature, sizeof signature) || std::memcmp(signature, "vhdxfile", 8) != 0) return std::nullopt;
    std::vector<std::byte> table(64 * 1024);
    for (const std::uint64_t at : kRegionTables) {
        if (!ReadAt(file.get(), at, table.data(), static_cast<DWORD>(table.size())) || std::memcmp(table.data(), "regi", 4) != 0) continue;
        const std::uint32_t entries = std::min(Field<std::uint32_t>(table.data(), 8), kRegionEntries);
        for (std::uint32_t i = 0; i < entries; ++i) {
            const std::byte* entry = table.data() + 16 + i * 32;
            if (std::memcmp(entry, &kMetadataRegion, sizeof(GUID)) != 0) continue;
            const auto region = Field<std::uint64_t>(entry, 16);
            std::vector<std::byte> metadata(64 * 1024);
            if (!ReadAt(file.get(), region, metadata.data(), static_cast<DWORD>(metadata.size())) || std::memcmp(metadata.data(), "metadata", 8) != 0)
                return std::nullopt;
            const std::uint16_t items = std::min(Field<std::uint16_t>(metadata.data(), 10), kMetadataEntries);
            for (std::uint16_t j = 0; j < items; ++j) {
                const std::byte* item = metadata.data() + 32 + j * 32;
                if (std::memcmp(item, &kVirtualDiskSize, sizeof(GUID)) != 0) continue;
                std::uint64_t size = 0;
                if (!ReadAt(file.get(), region + Field<std::uint32_t>(item, 16), &size, sizeof size)) return std::nullopt;
                return size;
            }
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::uint64_t Allocated(const fs::path& file) {
    DWORD high = 0;
    const DWORD low = GetCompressedFileSizeW(file.c_str(), &high);
    if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return 0;
    return (static_cast<std::uint64_t>(high) << 32) | low;
}

// The virtual disk opened to change it. The virtual disk API refuses compressed and sparse files
// unless asked to accept them (Windows 11); a Windows that does not know those flags gets
// ERROR_INVALID_PARAMETER.
std::expected<KernelHandle, DWORD> Open(const fs::path& vhdx, bool plainFile) {
    VIRTUAL_STORAGE_TYPE type{VIRTUAL_STORAGE_TYPE_DEVICE_VHDX, kVendorMicrosoft};
    OPEN_VIRTUAL_DISK_PARAMETERS parameters{};
    parameters.Version = OPEN_VIRTUAL_DISK_VERSION_2;
    DWORD flags = OPEN_VIRTUAL_DISK_FLAG_NO_PARENTS;
    if (!plainFile) flags |= OPEN_VIRTUAL_DISK_FLAG_SUPPORT_COMPRESSED_VOLUMES | OPEN_VIRTUAL_DISK_FLAG_SUPPORT_SPARSE_FILES_ANY_FS;
    HANDLE disk = nullptr;
    const DWORD error = OpenVirtualDisk(&type, vhdx.c_str(), VIRTUAL_DISK_ACCESS_NONE, static_cast<OPEN_VIRTUAL_DISK_FLAG>(flags), &parameters, &disk);
    if (error != ERROR_SUCCESS) return std::unexpected(error);
    return KernelHandle(disk);
}

// What the virtual disk API answers for a compressed or sparse file it was not told to accept.
constexpr DWORD kVirtualDiskLimitation = 0xC03A001A;

DWORD Resize(HANDLE disk, std::uint64_t bytes) {
    RESIZE_VIRTUAL_DISK_PARAMETERS resize{};
    resize.Version = RESIZE_VIRTUAL_DISK_VERSION_1;
    resize.Version1.NewSize = bytes;
    return ResizeVirtualDisk(disk, RESIZE_VIRTUAL_DISK_FLAG_NONE, &resize, nullptr);
}

// For a Windows whose virtual disk API takes only plain files: the file's NTFS compression and
// sparseness go (the data is decompressed, holes in it are filled).
DWORD MakePlain(const fs::path& vhdx) {
    const FileHandle file(CreateFileW(vhdx.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!file) return GetLastError();
    USHORT none = COMPRESSION_FORMAT_NONE;
    FILE_SET_SPARSE_BUFFER dense{FALSE};
    DWORD unused = 0;
    if (!DeviceIoControl(file.get(), FSCTL_SET_COMPRESSION, &none, sizeof none, nullptr, 0, &unused, nullptr) ||
        !DeviceIoControl(file.get(), FSCTL_SET_SPARSE, &dense, sizeof dense, nullptr, 0, &unused, nullptr))
        return GetLastError();
    return ERROR_SUCCESS;
}

}  // namespace

std::optional<Disk> Current() {
    std::optional<Disk> found;
    FILETIME newest{};
    std::error_code ec;
    for (fs::directory_iterator it(Backup::DataFolder(), ec), end; !ec && it != end; it.increment(ec)) {
        const std::wstring name = it->path().filename().wstring();
        if (!it->is_regular_file(ec) || !name.starts_with(L"userdata.") || it->path().extension() != L".vhdx") continue;
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!GetFileAttributesExW(it->path().c_str(), GetFileExInfoStandard, &data)) continue;
        if (found && CompareFileTime(&data.ftLastWriteTime, &newest) <= 0) continue;  // the one WSA uses
        const auto size = VirtualSize(it->path());
        if (!size) continue;
        found = Disk{it->path(), *size, Allocated(it->path())};
        newest = data.ftLastWriteTime;
    }
    return found;
}

std::wstring SizeText(std::uint64_t bytes) {
    if (bytes >= (1ull << 40) && bytes % (1ull << 40) == 0) return Text::Format(IDS_MI_SIZE_TB, bytes >> 40);
    if (bytes % (1ull << 30) == 0) return Text::Format(IDS_MI_MEMORY_GB, bytes >> 30);
    return FormatBytes(bytes);
}

Result<> Grow(std::uint64_t bytes) {
    const auto disk = Current();
    if (!disk) return Fail(Text::Get(IDS_DATA_SIZE_NO_DISK));
    if (bytes > kMaxBytes) return Fail(Text::Format(IDS_DATA_SIZE_LIMIT, SizeText(kMaxBytes)));
    if (bytes <= disk->size) return Fail(Text::Format(IDS_DATA_SIZE_NOT_BIGGER, SizeText(disk->size)));
    // The folder the data is really in, past a link left by a move to another drive.
    const auto place = DataMove::Current();
    const fs::path folder = place ? place->real : disk->file.parent_path();
    const fs::path file = folder / disk->file.filename();
    const std::wstring what = file.wstring();

    // WSA stops for it and starts again afterwards, however it ends, if it ran before.
    bool wasRunning = Guest::FindWsaVm().has_value();
    if (Install::Stop() == Guest::VmStop::Failed) return Fail(Text::Get(IDS_STATUS_WSA_STOP_FAILED));
    const ScopeExit restart([&wasRunning] {
        if (wasRunning) (void)Install::StartAndroid();
    });
    const DataLock::Exclusive alone;  // not while another WSA-Next moves or restores the data
    DataLock::WaitForHolders(folder);
    auto opened = Open(file, false);
    if (!opened && opened.error() == ERROR_SHARING_VIOLATION) {
        // A WSA that was starting as this began (no VM yet to stop) has the disk open by now.
        const auto stopped = Install::Stop();
        if (stopped == Guest::VmStop::Failed) return Fail(Text::Get(IDS_STATUS_WSA_STOP_FAILED));
        wasRunning = wasRunning || stopped != Guest::VmStop::NotRunning;
        DataLock::WaitForHolders(folder);
        opened = Open(file, false);
    }
    if (!opened && opened.error() != ERROR_INVALID_PARAMETER) return Fail(DataLock::InUse(folder, ErrorText(what, opened.error())));
    DWORD error = opened ? Resize(opened->get(), bytes) : ERROR_INVALID_PARAMETER;
    if (error == ERROR_INVALID_PARAMETER || error == kVirtualDiskLimitation) {
        // A Windows that does not know the flags, or refuses the file all the same: a plain file then.
        // A full drive stops that with an error; the file stays a good disk either way.
        if (opened) opened->reset();
        if (const DWORD plain = MakePlain(file); plain != ERROR_SUCCESS) return Fail(ErrorText(what, plain));
        const auto again = Open(file, true);
        if (!again) return Fail(ErrorText(what, again.error()));
        error = Resize(again->get(), bytes);
    }
    if (error != ERROR_SUCCESS) return Fail(ErrorText(what, error));
    return {};
}

Result<Compacted> Compact(const ProgressSink& progress, std::stop_token stop) {
    // The folder the data is really in, past a link left by a move to another drive.
    const auto place = DataMove::Current();
    const fs::path folder = place ? place->real : Backup::DataFolder();
    std::vector<fs::path> disks;
    for (const fs::path& disk : Backup::DataDisks()) disks.push_back(folder / disk.filename());
    if (disks.empty()) return Fail(Text::Get(IDS_DATA_SIZE_NO_DISK));
    if (!FileCopy::KeepsSparse(folder)) return Fail(ErrorText(folder.wstring(), ERROR_NOT_SUPPORTED));

    bool wasRunning = Guest::FindWsaVm().has_value();
    if (Install::Stop() == Guest::VmStop::Failed) return Fail(Text::Get(IDS_STATUS_WSA_STOP_FAILED));
    const ScopeExit restart([&wasRunning] {
        if (wasRunning) (void)Install::StartAndroid();
    });
    const DataLock::Exclusive alone;  // not while another WSA-Next moves or restores the data
    DataLock::WaitForHolders(folder);

    Compacted sizes;
    FileCopy::State s;
    s.sink = &progress;
    s.stop = stop;
    s.progress.steps = static_cast<int>(disks.size());
    for (const fs::path& disk : disks) {
        sizes.before += Allocated(disk);
        s.progress.total += FileCopy::Footprint(disk);
    }
    // Each disk held for itself alone, which also keeps a WSA that starts meanwhile from opening it.
    std::vector<FileHandle> held;
    auto hold = [&]() -> DWORD {
        held.clear();
        for (const fs::path& disk : disks) {
            FileHandle file(CreateFileW(disk.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
            if (!file) return GetLastError();
            held.push_back(std::move(file));
        }
        return ERROR_SUCCESS;
    };
    DWORD error = hold();
    if (error == ERROR_SHARING_VIOLATION) {
        // A WSA that was starting as this began (no VM yet to stop) has the disks open by now.
        const auto stopped = Install::Stop();
        if (stopped == Guest::VmStop::Failed) return Fail(Text::Get(IDS_STATUS_WSA_STOP_FAILED));
        wasRunning = wasRunning || stopped != Guest::VmStop::NotRunning;
        DataLock::WaitForHolders(folder);
        error = hold();
    }
    if (error != ERROR_SUCCESS) return Fail(DataLock::InUse(folder, ErrorText(folder.wstring(), error)));
    for (std::size_t i = 0; i < disks.size(); ++i) {
        ++s.progress.step;
        s.progress.phase = Text::Format(IDS_COMPACT_CHECKING, disks[i].filename().wstring());
        s.progress.permille = -2;  // the new phase shows at once
        if (auto r = FileCopy::PunchZeros(held[i].get(), disks[i].filename().wstring(), s); !r) return std::unexpected(r.error());
    }
    held.clear();
    for (const fs::path& disk : disks) sizes.after += Allocated(disk);
    return sizes;
}

}  // namespace WN::Core::DataSize
