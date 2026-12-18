// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <winternl.h>
#include "core/DataLock.h"
#include "resources/resource.h"
#include "support/HostEvents.h"
#include "support/Text.h"
#include <algorithm>
#include <format>

namespace fs = std::filesystem;

namespace WN::Core::DataLock {
namespace {

constexpr DWORD kHoldersMs = 15000;  // what still holds the data then is named in the error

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

// The programs that have something in `folder` open ("explorer.exe, SearchProtocolHost.exe"), or
// nothing.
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

}  // namespace

Exclusive::Exclusive() : m_mutex(CreateMutexW(nullptr, FALSE, kDataMoveMutex)) {
    if (m_mutex) WaitForSingleObject(m_mutex.get(), INFINITE);  // an abandoned one is ours as well
}

Exclusive::~Exclusive() {
    if (m_mutex) ReleaseMutex(m_mutex.get());
}

// Each wake is one of the holders ending.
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

std::wstring InUse(const fs::path& folder, const std::wstring& error) {
    const std::wstring names = HolderNames(folder);
    return names.empty() ? error : Text::Format(IDS_MOVE_IN_USE, folder.wstring(), names);
}

bool Fence::Take(const fs::path& folder) {
    Release();
    std::vector<fs::path> disks;
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileExW((folder / L"*.vhdx").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE) return true;
    const ScopeExit close([find] { FindClose(find); });
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) disks.push_back(folder / data.cFileName);
    } while (FindNextFileW(find, &data));
    return Add(disks, false);
}

bool Fence::Add(const std::vector<fs::path>& files, bool renamable) {
    const DWORD share = FILE_SHARE_READ | (renamable ? FILE_SHARE_DELETE : 0);
    for (const fs::path& file : files) {
        FileHandle disk(CreateFileW(file.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr));
        if (!disk) {
            Release();
            return false;
        }
        m_disks.push_back(std::move(disk));
    }
    return true;
}

}  // namespace WN::Core::DataLock
