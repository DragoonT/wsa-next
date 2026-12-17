// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <winioctl.h>
#include <winternl.h>
#include <AclAPI.h>
#include "core/DataMove.h"
#include "core/Backup.h"
#include "host/Guest.h"
#include "install/Package.h"
#include "install/Traces.h"
#include "resources/resource.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include "support/Text.h"
#include <algorithm>
#include <cstring>
#include <cwctype>
#include <functional>
#include <memory>
#include <vector>

#pragma comment(lib, "advapi32.lib")

namespace fs = std::filesystem;

namespace WN::Core::DataMove {
namespace {

// LocalCache's names while it changes, next to it in the package's data folder: a copy coming back
// from another drive, and the old folder until it is deleted.
constexpr wchar_t kIncoming[] = L"LocalCache.WSA-Next incoming";
constexpr wchar_t kOutgoing[] = L"LocalCache.WSA-Next old";
constexpr std::uint64_t kSpare = 256ull << 20;   // free space left over after a copy
constexpr DWORD kChunk = 4u << 20;               // a read and write of a sparse file's data
constexpr std::uint64_t kUnbuffered = 64ull << 20;  // bigger files are copied past the file cache
constexpr DWORD kHoldersMs = 15000;  // what still holds the data then is named in the error

// REPARSE_DATA_BUFFER (ntifs.h, not in the user-mode headers): its header, then the mount point
// (junction) or the symbolic link form, then the names.
struct ReparseHeader {
    ULONG tag;
    USHORT dataLength;
    USHORT reserved;
};
struct LinkNames {
    USHORT substituteOffset, substituteLength, printOffset, printLength;
};
constexpr ULONG kSymlinkRelative = 1;  // SYMLINK_FLAG_RELATIVE

std::uint64_t Now() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
}

// "D:\a\b\" and "D:\a\.\b" as "D:\a\b"; a drive as "D:\".
fs::path Normal(const fs::path& path) {
    fs::path n = path.lexically_normal();
    while (n.has_relative_path() && !n.has_filename()) n = n.parent_path();
    return n;
}

std::wstring Folded(const fs::path& path) {
    std::wstring text = Normal(path).wstring();
    for (wchar_t& c : text) c = static_cast<wchar_t>(std::towlower(c));
    return text;
}

bool Same(const fs::path& a, const fs::path& b) { return Folded(a) == Folded(b); }

// `inner` is `outer` or inside it.
bool Within(const fs::path& inner, const fs::path& outer) {
    const std::wstring i = Folded(inner), o = Folded(outer);
    if (i.size() < o.size() || i.compare(0, o.size(), o) != 0) return false;
    return i.size() == o.size() || o.back() == L'\\' || i[o.size()] == L'\\';
}

bool IsDirectory(const fs::path& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// `path`, or the nearest folder above it that exists.
fs::path Existing(fs::path path) {
    while (!IsDirectory(path) && path.has_relative_path()) path = path.parent_path();
    return path;
}

// The volume `path` is on ("D:\", or the folder a volume is mounted at).
std::wstring VolumeRoot(const fs::path& path) {
    wchar_t root[MAX_PATH]{};
    if (!GetVolumePathNameW(Existing(path).c_str(), root, MAX_PATH)) return {};
    return root;
}

// The volume's own name, the same through every drive letter and mount point.
std::wstring VolumeName(const fs::path& path) {
    const std::wstring root = VolumeRoot(path);
    wchar_t name[64]{};
    if (root.empty() || !GetVolumeNameForVolumeMountPointW(root.c_str(), name, 64)) return root;
    return name;
}

bool IsVolumeRoot(const fs::path& path) {
    const std::wstring root = VolumeRoot(path);
    return !root.empty() && Same(root, path);
}

// Where the link `link` leads: a junction's or a directory symbolic link's target; empty for anything
// else.
fs::path LinkTarget(const fs::path& link) {
    const FileHandle file(CreateFileW(link.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file) return {};
    std::vector<std::byte> buffer(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD got = 0;
    if (!DeviceIoControl(file.get(), FSCTL_GET_REPARSE_POINT, nullptr, 0, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) ||
        got < sizeof(ReparseHeader) + sizeof(LinkNames))
        return {};
    ReparseHeader header{};
    std::memcpy(&header, buffer.data(), sizeof header);
    LinkNames names{};
    std::memcpy(&names, buffer.data() + sizeof header, sizeof names);
    std::size_t start = sizeof header + sizeof names;
    bool relative = false;
    if (header.tag == IO_REPARSE_TAG_SYMLINK) {
        ULONG flags = 0;
        if (got < start + sizeof flags) return {};
        std::memcpy(&flags, buffer.data() + start, sizeof flags);
        relative = (flags & kSymlinkRelative) != 0;
        start += sizeof flags;
    } else if (header.tag != IO_REPARSE_TAG_MOUNT_POINT) {
        return {};
    }
    const std::size_t from = start + names.substituteOffset;
    if (names.substituteLength == 0 || from + names.substituteLength > got) return {};
    std::wstring target(names.substituteLength / sizeof(wchar_t), L'\0');
    std::memcpy(target.data(), buffer.data() + from, target.size() * sizeof(wchar_t));
    // NT names: "\??\D:\folder", "\??\UNC\server\share", "\??\Volume{...}\".
    if (target.starts_with(L"\\??\\UNC\\")) target = L"\\\\" + target.substr(8);
    else if (target.starts_with(L"\\??\\") && target.size() > 6 && target[5] == L':') target = target.substr(4);
    else if (target.starts_with(L"\\??\\")) target = L"\\\\?\\" + target.substr(4);
    if (relative) return Normal(link.parent_path() / target);
    return Normal(target);
}

// A junction at the new folder `link` that leads to the folder `target` (a full path on a drive).
Result<> MakeJunction(const fs::path& link, const fs::path& target) {
    const std::wstring print = Normal(target).wstring();
    const std::wstring substitute = L"\\??\\" + print;
    const std::size_t names = (substitute.size() + 1 + print.size() + 1) * sizeof(wchar_t);
    const std::size_t dataLength = sizeof(LinkNames) + names;
    if (dataLength > MAXIMUM_REPARSE_DATA_BUFFER_SIZE - sizeof(ReparseHeader)) return Fail(ErrorText(target.wstring(), ERROR_FILENAME_EXCED_RANGE));
    std::vector<std::byte> buffer(sizeof(ReparseHeader) + dataLength);
    const ReparseHeader header{IO_REPARSE_TAG_MOUNT_POINT, static_cast<USHORT>(dataLength), 0};
    const LinkNames offsets{0, static_cast<USHORT>(substitute.size() * sizeof(wchar_t)), static_cast<USHORT>((substitute.size() + 1) * sizeof(wchar_t)),
                            static_cast<USHORT>(print.size() * sizeof(wchar_t))};
    std::byte* at = buffer.data();
    std::memcpy(at, &header, sizeof header);
    std::memcpy(at += sizeof header, &offsets, sizeof offsets);
    std::memcpy(at += sizeof offsets, substitute.c_str(), (substitute.size() + 1) * sizeof(wchar_t));
    std::memcpy(at + (substitute.size() + 1) * sizeof(wchar_t), print.c_str(), (print.size() + 1) * sizeof(wchar_t));

    const std::wstring what = Text::Format(IDS_MOVE_LINK, link.wstring(), print);
    if (!CreateDirectoryW(link.c_str(), nullptr)) return Fail(ErrorText(what, GetLastError()));
    const FileHandle file(CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    DWORD unused = 0;
    if (!file || !DeviceIoControl(file.get(), FSCTL_SET_REPARSE_POINT, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, 0, &unused, nullptr)) {
        const DWORD error = GetLastError();
        RemoveDirectoryW(link.c_str());
        return Fail(ErrorText(what, error));
    }
    return {};
}

// Deletes the folder `folder` and all in it. A link inside goes, not what it leads to; a link given
// as `folder` too. A drive is never emptied.
Result<> DeleteTree(const fs::path& folder) {
    const DWORD attributes = GetFileAttributesW(folder.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return {};
    if (IsVolumeRoot(folder)) return Fail(ErrorText(folder.wstring(), ERROR_ACCESS_DENIED));
    if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        WIN32_FIND_DATAW found{};
        const HANDLE find = FindFirstFileExW((folder / L"*").c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (find != INVALID_HANDLE_VALUE) {
            const ScopeExit close([find] { FindClose(find); });
            do {
                const std::wstring_view name = found.cFileName;
                if (name == L"." || name == L"..") continue;
                const fs::path path = folder / found.cFileName;
                const DWORD a = found.dwFileAttributes;
                if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
                if ((a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    if (auto r = DeleteTree(path); !r) return r;
                } else if (a & FILE_ATTRIBUTE_DIRECTORY) {
                    if (!RemoveDirectoryW(path.c_str())) return Fail(ErrorText(path.wstring(), GetLastError()));
                } else if (!DeleteFileW(path.c_str())) {
                    return Fail(ErrorText(path.wstring(), GetLastError()));
                }
            } while (FindNextFileW(find, &found));
        }
    }
    if (!RemoveDirectoryW(folder.c_str())) return Fail(ErrorText(folder.wstring(), GetLastError()));
    return {};
}

// FILE_PROCESS_IDS_USING_FILE_INFORMATION (ntifs.h): the processes that have a file open.
struct ProcessIdsUsingFile {
    ULONG count;
    ULONG_PTR ids[1];
};

// The other processes that have something in `folder` open, `folder` itself included. Windows keeps
// that list for every file (FileProcessIdsUsingFileInformation); an attributes-only open reads it
// whatever the others share.
std::vector<DWORD> Holders(const fs::path& folder) {
    constexpr auto kProcessIdsUsingFile = static_cast<FILE_INFORMATION_CLASS>(47);
    constexpr auto kInfoLengthMismatch = static_cast<NTSTATUS>(0xC0000004L);
    using QueryFile = NTSTATUS(NTAPI*)(HANDLE, IO_STATUS_BLOCK*, void*, ULONG, FILE_INFORMATION_CLASS);
    static const auto NtQueryInformationFile =
        reinterpret_cast<QueryFile>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationFile"));
    std::vector<DWORD> found;
    if (!NtQueryInformationFile) return found;
    std::vector<ULONG_PTR> buffer(64);
    auto look = [&](const fs::path& path) {
        const FileHandle file(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!file) return;
        for (int attempt = 0; attempt < 4; ++attempt) {
            IO_STATUS_BLOCK io{};
            const NTSTATUS status = NtQueryInformationFile(file.get(), &io, buffer.data(), static_cast<ULONG>(buffer.size() * sizeof(ULONG_PTR)),
                                                           kProcessIdsUsingFile);
            if (status == kInfoLengthMismatch) {
                buffer.resize(buffer.size() * 4);
                continue;
            }
            if (status < 0) return;
            const auto* list = reinterpret_cast<const ProcessIdsUsingFile*>(buffer.data());
            const std::size_t count = std::min<std::size_t>(list->count, buffer.size() - 1);
            for (std::size_t i = 0; i < count; ++i) found.push_back(static_cast<DWORD>(list->ids[i]));
            return;
        }
    };
    look(folder);
    std::vector<fs::path> folders{folder};
    while (!folders.empty()) {
        const fs::path current = std::move(folders.back());
        folders.pop_back();
        WIN32_FIND_DATAW data{};
        const HANDLE find = FindFirstFileExW((current / L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (find == INVALID_HANDLE_VALUE) continue;
        const ScopeExit close([find] { FindClose(find); });
        do {
            const std::wstring_view name = data.cFileName;
            if (name == L"." || name == L"..") continue;
            const fs::path path = current / data.cFileName;
            look(path);
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) folders.push_back(path);
        } while (FindNextFileW(find, &data));
    }
    std::ranges::sort(found);
    found.erase(std::unique(found.begin(), found.end()), found.end());
    std::erase(found, GetCurrentProcessId());
    return found;
}

// Until nothing else has the data open, kHoldersMs at most. As WSA's VM ends, WSA lets go of it
// within moments: WsaClient of its shared memory (some 50 ms after the end, measured), the VM's
// worker of the disks, its device host of the shared folder. Each wake is one of them ending.
void WaitForHolders(const fs::path& folder) {
    const ULONGLONG until = GetTickCount64() + kHoldersMs;
    for (;;) {
        std::vector<KernelHandle> processes;
        std::vector<HANDLE> waits;
        for (const DWORD id : Holders(folder)) {
            KernelHandle process(OpenProcess(SYNCHRONIZE, FALSE, id));
            if (!process || waits.size() == MAXIMUM_WAIT_OBJECTS) continue;
            waits.push_back(process.get());
            processes.push_back(std::move(process));
        }
        const ULONGLONG now = GetTickCount64();
        if (waits.empty() || now >= until) return;
        if (WaitForMultipleObjects(static_cast<DWORD>(waits.size()), waits.data(), FALSE, static_cast<DWORD>(until - now)) == WAIT_TIMEOUT) return;
    }
}

// The programs that have something in `folder` open ("explorer.exe, SearchProtocolHost.exe"), or
// nothing: for the error of a rename that failed.
std::wstring HolderNames(const fs::path& folder) {
    std::wstring names;
    for (const DWORD id : Holders(folder)) {
        const KernelHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id));
        wchar_t path[MAX_PATH]{};
        DWORD size = MAX_PATH;
        const std::wstring name = process && QueryFullProcessImageNameW(process.get(), 0, path, &size) ? fs::path(path).filename().wstring()
                                                                                                    : std::format(L"#{}", id);
        if (names.find(name) != std::wstring::npos) continue;
        names += (names.empty() ? L"" : L", ") + name;
    }
    return names;
}

// Android's disks in `folder` held open for reading with writes denied, for as long as they are
// copied or about to be renamed: a WSA that starts meanwhile (an Android app opened from the Start
// menu, the restart after a move that was undone) cannot open them to write, so it fails to start
// instead of changing what is being moved. Taking it fails while something writes them.
class Fence {
public:
    bool Take(const fs::path& folder) {
        Release();
        WIN32_FIND_DATAW data{};
        const HANDLE find = FindFirstFileExW((folder / L"*.vhdx").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
        if (find == INVALID_HANDLE_VALUE) return true;
        const ScopeExit close([find] { FindClose(find); });
        do {
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            FileHandle disk(CreateFileW((folder / data.cFileName).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
            if (!disk) {
                Release();
                return false;
            }
            m_disks.push_back(std::move(disk));
        } while (FindNextFileW(find, &data));
        return true;
    }
    void Release() { m_disks.clear(); }  // before a rename: open files in a folder stop it too

private:
    std::vector<FileHandle> m_disks;
};

// A failed rename of the data: with the programs that hold it, when there are any.
std::wstring InUse(const fs::path& folder, const std::wstring& error) {
    const std::wstring names = HolderNames(folder);
    return names.empty() ? error : Text::Format(IDS_MOVE_IN_USE, folder.wstring(), names);
}

// A file or folder of the data, relative to its root.
struct Item {
    fs::path relative;
    DWORD attributes = 0;
    std::uint64_t size = 0;
};

// Everything in `root`, folders before what they hold. WSA keeps no links there; one would be
// copied as what it leads to, so it stops the move.
Result<> Walk(const fs::path& root, const fs::path& relative, std::vector<Item>& items) {
    WIN32_FIND_DATAW found{};
    const HANDLE find = FindFirstFileExW((root / relative / L"*").c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) return {};
        return Fail(ErrorText((root / relative).wstring(), error));
    }
    const ScopeExit close([find] { FindClose(find); });
    do {
        const std::wstring_view name = found.cFileName;
        if (name == L"." || name == L"..") continue;
        Item item{relative / found.cFileName, found.dwFileAttributes, (static_cast<std::uint64_t>(found.nFileSizeHigh) << 32) | found.nFileSizeLow};
        if (item.attributes & FILE_ATTRIBUTE_REPARSE_POINT) return Fail(ErrorText((root / item.relative).wstring(), ERROR_REPARSE_POINT_ENCOUNTERED));
        items.push_back(item);
        if (item.attributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (auto r = Walk(root, item.relative, items); !r) return r;
        }
    } while (FindNextFileW(find, &found));
    return {};
}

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

// What copying a file writes: a sparse file's data ranges, any other file whole.
std::uint64_t Footprint(const fs::path& file, const Item& item) {
    if (!(item.attributes & FILE_ATTRIBUTE_SPARSE_FILE)) return item.size;
    const FileHandle in(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
    const auto ranges = in ? DataRanges(in.get(), static_cast<LONGLONG>(item.size)) : std::nullopt;
    if (!ranges) return item.size;
    std::uint64_t total = 0;
    for (const auto& r : *ranges) total += static_cast<std::uint64_t>(r.Length.QuadPart);
    return std::min(total, item.size);
}

// One progress for all files, by bytes written; a request to stop cancels.
struct CopyState {
    const ProgressSink* sink = nullptr;
    Progress progress;
    std::uint64_t before = 0;  // bytes of the files done
    std::stop_token stop;

    void Report(std::uint64_t inFile) {
        progress.done = before + inFile;
        const int permille = progress.total ? static_cast<int>(std::min<std::uint64_t>(progress.done, progress.total) * 1000 / progress.total) : -1;
        if (permille != progress.permille) {  // a message per step of the bar, not per megabyte
            progress.permille = permille;
            (*sink)(progress);
        }
    }
};

DWORD CALLBACK OnCopied(LARGE_INTEGER, LARGE_INTEGER transferred, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID data) {
    auto& s = *static_cast<CopyState*>(data);
    if (s.stop.stop_requested()) return PROGRESS_CANCEL;
    s.Report(static_cast<std::uint64_t>(transferred.QuadPart));
    return PROGRESS_CONTINUE;
}

// A sparse file as a sparse file: only its data ranges are read and written.
Result<> CopySparse(const fs::path& from, const fs::path& to, CopyState& s) {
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

// The user owns the copy like the data in their profile: full control for them, inherited by all
// in it (the drive's own rights stay as well).
void GrantUser(const fs::path& folder) {
    KernelHandle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put())) return;
    DWORD size = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
    std::vector<std::byte> user(size);
    if (!size || !GetTokenInformation(token.get(), TokenUser, user.data(), size, &size)) return;
    PACL old = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(folder.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old, nullptr, &descriptor) != ERROR_SUCCESS)
        return;
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = FILE_ALL_ACCESS;
    access.grfAccessMode = GRANT_ACCESS;
    access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = static_cast<LPWSTR>(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid);
    PACL updated = nullptr;
    if (SetEntriesInAclW(1, &access, old, &updated) == ERROR_SUCCESS) {
        SetNamedSecurityInfoW(const_cast<LPWSTR>(folder.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, updated, nullptr);
        LocalFree(updated);
    }
    LocalFree(descriptor);
}

// Copies the folder `from` into `to` (a new or empty folder) and checks every file's size.
Result<> CopyTree(const fs::path& from, const fs::path& to, const ProgressSink& sink, std::stop_token stop) {
    std::vector<Item> items;
    if (auto r = Walk(from, {}, items); !r) return r;
    CopyState s;
    s.sink = &sink;
    s.stop = stop;
    for (const Item& item : items) {
        if (item.attributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        s.progress.total += Footprint(from / item.relative, item);
        ++s.progress.steps;
    }
    if (!CreateDirectoryW(to.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return Fail(ErrorText(to.wstring(), GetLastError()));
    GrantUser(to);
    for (const Item& item : items) {
        const fs::path source = from / item.relative, target = to / item.relative;
        if (item.attributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!CreateDirectoryW(target.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return Fail(ErrorText(target.wstring(), GetLastError()));
            continue;
        }
        ++s.progress.step;
        s.progress.phase = Text::Format(IDS_BACKUP_COPYING, item.relative.filename().wstring());
        s.progress.permille = -2;  // the new phase shows at once
        const std::uint64_t footprint = Footprint(source, item);
        if (item.attributes & FILE_ATTRIBUTE_SPARSE_FILE) {
            if (auto r = CopySparse(source, target, s); !r) return r;
            SetFileAttributesW(target.c_str(), item.attributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_ARCHIVE));
        } else {
            BOOL cancel = FALSE;
            const DWORD flags = COPY_FILE_FAIL_IF_EXISTS | (item.size > kUnbuffered ? COPY_FILE_NO_BUFFERING : 0);
            if (!CopyFileExW(source.c_str(), target.c_str(), OnCopied, &s, &cancel, flags)) {
                const DWORD error = GetLastError();
                if (error == ERROR_REQUEST_ABORTED || stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
                return Fail(ErrorText(Text::Format(IDS_BACKUP_COPYING, item.relative.filename().wstring()), error));
            }
        }
        s.before += footprint;
        WIN32_FILE_ATTRIBUTE_DATA copied{};
        if (!GetFileAttributesExW(target.c_str(), GetFileExInfoStandard, &copied) ||
            ((static_cast<std::uint64_t>(copied.nFileSizeHigh) << 32) | copied.nFileSizeLow) != item.size)
            return Fail(Text::Format(IDS_MOVE_COPY_DIFFERS, target.wstring()));
    }
    return {};
}

// `to` can take the data: a new or empty folder on a local NTFS or ReFS drive, outside WSA's
// package data and outside the data itself.
Result<> CheckDestination(const fs::path& to, const Place& place) {
    if (!to.is_absolute() || !to.has_root_name() || IsVolumeRoot(to)) return Fail(Text::Format(IDS_MOVE_NOT_LOCAL, to.wstring()));
    const std::wstring root = VolumeRoot(to);
    wchar_t system[MAX_PATH + 1]{};
    if (root.empty() || GetDriveTypeW(root.c_str()) != DRIVE_FIXED ||
        !GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, system, MAX_PATH + 1) ||
        (_wcsicmp(system, L"NTFS") != 0 && _wcsicmp(system, L"ReFS") != 0))
        return Fail(Text::Format(IDS_MOVE_NOT_LOCAL, to.wstring()));
    if (Within(to, Install::PackageDataFolder()) || Within(to, place.real) || Within(place.real, to))
        return Fail(Text::Format(IDS_MOVE_INSIDE, to.wstring()));
    const DWORD attributes = GetFileAttributesW(to.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        std::error_code ec;
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) || !fs::is_empty(to, ec))
            return Fail(Text::Format(IDS_MOVE_NOT_EMPTY, to.wstring()));
    }
    return {};
}

// What a move to `requested` (empty: back into LocalCache) takes, found before anything changes.
struct Plan {
    Place place;
    fs::path to;              // where the data goes
    bool back = false;        // into LocalCache
    bool nothing = false;     // it is there already
    bool sameVolume = false;  // a rename, no copy
};

Result<Plan> Prepare(const fs::path& requested) {
    const auto place = Current();
    if (!place) return Fail(Text::Get(IDS_MOVE_NO_DATA));
    if (!place->reachable) return Fail(Text::Format(IDS_MOVE_DRIVE_MISSING, place->real.wstring()));
    Plan plan{*place, requested.empty() ? place->cache : Normal(requested), requested.empty()};
    plan.nothing = plan.back ? !place->moved : Same(plan.to, place->real);
    if (plan.nothing) return plan;
    if (!place->moved && Backup::DataDisks().empty()) return Fail(Text::Get(IDS_MOVE_NO_DATA));
    if (!plan.back) {
        if (auto r = CheckDestination(plan.to, *place); !r) return std::unexpected(r.error());
    }
    const fs::path into = plan.back ? place->cache.parent_path() : plan.to;
    plan.sameVolume = VolumeName(place->real) == VolumeName(into);
    if (!plan.sameVolume) {
        const std::uint64_t bytes = Size(*place);
        const fs::path where = Existing(into);
        ULARGE_INTEGER free{};
        if (GetDiskFreeSpaceExW(where.c_str(), &free, nullptr, nullptr) && free.QuadPart < bytes + kSpare)
            return Fail(Text::Format(IDS_BACKUP_NO_SPACE, FormatBytes(bytes), where.wstring()));
    }
    return plan;
}

Result<> Undo(const std::wstring& error, const std::function<void()>& back) {
    back();
    return Fail(error);
}

// The same volume: LocalCache's data is renamed into place, no copy.
Result<> Rename(const Place& place, const fs::path& to, bool back) {
    if (back) {  // the link goes, the data takes its name
        if (!RemoveDirectoryW(place.cache.c_str())) return Fail(ErrorText(place.cache.wstring(), GetLastError()));
        if (!MoveFileExW(place.real.c_str(), place.cache.c_str(), 0)) {
            const DWORD error = GetLastError();
            return Undo(ErrorText(place.real.wstring(), error), [&] { (void)MakeJunction(place.cache, place.real); });
        }
        return {};
    }
    const bool chosen = IsDirectory(to);  // an empty folder (checked) that the data takes the place of
    if (chosen && !RemoveDirectoryW(to.c_str())) return Fail(ErrorText(to.wstring(), GetLastError()));
    if (!MoveFileExW(place.real.c_str(), to.c_str(), 0)) {
        const DWORD error = GetLastError();
        return Undo(ErrorText(place.real.wstring(), error), [&] {
            if (chosen) CreateDirectoryW(to.c_str(), nullptr);
        });
    }
    if (place.moved && !RemoveDirectoryW(place.cache.c_str())) {
        const DWORD error = GetLastError();
        return Undo(ErrorText(place.cache.wstring(), error), [&] { MoveFileExW(to.c_str(), place.real.c_str(), 0); });
    }
    if (auto r = MakeJunction(place.cache, to); !r) {
        return Undo(r.error(), [&] {
            MoveFileExW(to.c_str(), place.real.c_str(), 0);
            if (place.moved) (void)MakeJunction(place.cache, place.real);
        });
    }
    return {};
}

// Another volume: the copy in `staging` takes LocalCache's place; the folder to delete afterwards.
Result<fs::path> Switch(const Place& place, const fs::path& staging, bool back) {
    if (back) {  // the copy came into the package's folder: the link goes, the copy takes its name
        if (!RemoveDirectoryW(place.cache.c_str())) return Fail(ErrorText(place.cache.wstring(), GetLastError()));
        if (!MoveFileExW(staging.c_str(), place.cache.c_str(), 0)) {
            const DWORD error = GetLastError();
            (void)MakeJunction(place.cache, place.real);
            return Fail(ErrorText(staging.wstring(), error));
        }
        return place.real;
    }
    fs::path old = place.real;
    if (place.moved) {
        if (!RemoveDirectoryW(place.cache.c_str())) return Fail(ErrorText(place.cache.wstring(), GetLastError()));
    } else {
        // A free name: an old copy that could not be deleted after an earlier move may still be there.
        old = place.cache.parent_path() / kOutgoing;
        for (int n = 2; GetFileAttributesW(old.c_str()) != INVALID_FILE_ATTRIBUTES; ++n)
            old = place.cache.parent_path() / std::format(L"{} {}", kOutgoing, n);
        if (!MoveFileExW(place.cache.c_str(), old.c_str(), 0)) return Fail(ErrorText(place.cache.wstring(), GetLastError()));
    }
    if (auto r = MakeJunction(place.cache, staging); !r) {
        if (place.moved) (void)MakeJunction(place.cache, place.real);
        else MoveFileExW(old.c_str(), place.cache.c_str(), 0);
        return std::unexpected(r.error());
    }
    return old;
}

}  // namespace

std::optional<Place> Current() {
    Place place;
    place.cache = Backup::DataFolder();
    if (place.cache.empty()) return std::nullopt;
    const DWORD attributes = GetFileAttributesW(place.cache.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return std::nullopt;
    place.real = place.cache;
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        place.real = LinkTarget(place.cache);
        if (place.real.empty()) return std::nullopt;  // another kind of reparse point, not a link to a folder
        place.moved = true;
        place.reachable = IsDirectory(place.real);
    }
    return place;
}

std::uint64_t Size(const Place& place) {
    if (!place.reachable) return 0;
    std::vector<Item> items;
    (void)Walk(place.real, {}, items);
    std::uint64_t total = 0;
    for (const Item& item : items)
        if (!(item.attributes & FILE_ATTRIBUTE_DIRECTORY)) total += Footprint(place.real / item.relative, item);
    return total;
}

fs::path Destination(const fs::path& chosen) {
    const fs::path normal = Normal(chosen);
    std::error_code ec;
    if (!IsVolumeRoot(normal) && (!fs::exists(normal, ec) || (fs::is_directory(normal, ec) && fs::is_empty(normal, ec)))) return normal;
    return normal / kFolderName;
}

Result<> Check(const fs::path& to) {
    auto plan = Prepare(to);
    if (!plan) return std::unexpected(plan.error());
    return {};
}

Result<Moved> Move(const fs::path& requested, const ProgressSink& progress, std::stop_token stop) {
    // Everything that can be checked is, before WSA stops.
    auto plan = Prepare(requested);
    if (!plan) return std::unexpected(plan.error());
    const Place& place = plan->place;
    const fs::path& to = plan->to;
    const bool back = plan->back;
    Moved moved{to, {}};
    if (plan->nothing) return moved;

    // WSA stops for the move and starts again afterwards, however the move ends, if it ran before.
    bool wasRunning = Guest::FindWsaVm().has_value();
    if (Install::Stop() == Guest::VmStop::Failed) return Fail(Text::Get(IDS_STATUS_WSA_STOP_FAILED));
    const ScopeExit restart([&wasRunning] {
        if (wasRunning) (void)Install::StartAndroid();
    });
    // The host deletes WSA's copies of verified APKs as the VM ends (host/Host.cpp): its folder open
    // in the data would fail a rename. It ends in moments; while this is held, it skips.
    const KernelHandle moving(CreateMutexW(nullptr, FALSE, kDataMoveMutex));
    if (moving) WaitForSingleObject(moving.get(), INFINITE);
    const ScopeExit release([&moving] {
        if (moving) ReleaseMutex(moving.get());
    });
    // A rename of a folder with something open in it fails with "access denied", and WSA lets go of
    // the data only after its VM has ended.
    WaitForHolders(place.real);
    // From here on WSA cannot start on the disks. One that was starting as the move began (no VM
    // yet to stop) has them open: its VM is there by now, so it stops too, and starts again after.
    Fence fence;
    if (!fence.Take(place.real)) {
        const auto stopped = Install::Stop();
        if (stopped == Guest::VmStop::Failed) return Fail(Text::Get(IDS_STATUS_WSA_STOP_FAILED));
        wasRunning = wasRunning || stopped != Guest::VmStop::NotRunning;
        WaitForHolders(place.real);
        if (!fence.Take(place.real)) return Fail(InUse(place.real, ErrorText(place.real.wstring(), ERROR_SHARING_VIOLATION)));
    }
    (void)Install::RemoveVerifiedApkCopies(Now());  // nothing to carry along

    // The folders above a new destination ("D:\New\WSA" with no D:\New yet), taken away again, as far
    // as they are empty, if the move fails.
    const fs::path above = back ? fs::path{} : to.parent_path();
    const fs::path made = above.empty() ? fs::path{} : Existing(above);
    bool done = false;
    const ScopeExit unmake([&] {
        if (done || made.empty()) return;
        for (fs::path folder = above; !Same(folder, made) && folder.has_relative_path(); folder = folder.parent_path())
            if (!RemoveDirectoryW(folder.c_str())) break;
    });
    if (!back) {
        std::error_code ec;
        fs::create_directories(above, ec);
        if (ec) return Fail(ErrorText(above.wstring(), static_cast<unsigned long>(ec.value())));
    }
    if (plan->sameVolume) {
        fence.Release();
        if (auto r = Rename(place, to, back); !r) return Fail(InUse(place.real, r.error()));
        done = true;
        return moved;
    }

    const fs::path staging = back ? place.cache.parent_path() / kIncoming : to;
    if (back) (void)DeleteTree(staging);  // what an interrupted move back left
    const bool existed = IsDirectory(staging);
    // A failure takes the copy away again; a folder that was chosen empty stays, empty.
    auto discard = [&] {
        (void)DeleteTree(staging);
        if (existed) CreateDirectoryW(staging.c_str(), nullptr);
    };
    if (auto r = CopyTree(place.real, staging, progress, stop); !r) {
        discard();
        return std::unexpected(r.error());
    }
    fence.Release();
    const auto old = Switch(place, staging, back);
    if (!old) {
        discard();
        return Fail(InUse(place.real, old.error()));
    }
    done = true;
    if (auto r = DeleteTree(*old); !r) moved.leftover = Text::Format(IDS_LOG_MOVE_DATA_LEFT, old->wstring(), r.error());
    return moved;
}

Result<> RemoveMoved() {
    const auto place = Current();
    if (!place || !place->moved) return {};
    if (place->reachable) {
        if (auto r = DeleteTree(place->real); !r) return r;
    }
    if (!RemoveDirectoryW(place->cache.c_str())) return Fail(ErrorText(place->cache.wstring(), GetLastError()));
    return {};
}

}  // namespace WN::Core::DataMove
