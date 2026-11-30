// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <ShlObj.h>
#include "core/Backup.h"
#include "install/Package.h"
#include "resources/resource.h"
#include "support/Config.h"
#include "support/Json.h"
#include "support/Text.h"
#include <format>
#include <fstream>
#include <iterator>
#include <utility>

namespace fs = std::filesystem;

namespace WN::Core::Backup {
namespace {

std::wstring Now(bool forFileName) {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    // A file name has no colon: 21.05 there, 21:05 to read.
    if (forFileName) return std::format(L"{:04}-{:02}-{:02} {:02}.{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    return std::format(L"{:04}-{:02}-{:02} {:02}:{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
}

bool IsDataDisk(const fs::path& file) {
    const std::wstring name = file.filename().wstring();
    return file.extension() == L".vhdx" && (name.starts_with(L"userdata.") || name.starts_with(L"metadata."));
}

std::vector<fs::path> DisksIn(const fs::path& folder) {
    std::vector<fs::path> disks;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec) && IsDataDisk(it->path())) disks.push_back(it->path());
    return disks;
}

std::uint64_t SizeOf(const std::vector<fs::path>& files) {
    std::uint64_t total = 0;
    std::error_code ec;
    for (const fs::path& f : files) total += fs::file_size(f, ec);
    return total;
}

// Copies files into `to`, one progress for all of them (by bytes); a request to stop cancels.
struct CopyState {
    const ProgressSink* sink;
    Progress progress;
    std::uint64_t before = 0, all = 0;
    std::stop_token stop;
};

DWORD CALLBACK OnCopied(LARGE_INTEGER, LARGE_INTEGER transferred, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID data) {
    auto& s = *static_cast<CopyState*>(data);
    if (s.stop.stop_requested()) return PROGRESS_CANCEL;
    s.progress.done = s.before + static_cast<std::uint64_t>(transferred.QuadPart);
    const int permille = s.all ? static_cast<int>(s.progress.done * 1000 / s.all) : -1;
    if (permille != s.progress.permille) {  // a message per step of the bar, not per megabyte
        s.progress.permille = permille;
        (*s.sink)(s.progress);
    }
    return PROGRESS_CONTINUE;
}

Result<> CopyAll(const std::vector<fs::path>& files, const fs::path& to, const ProgressSink& sink, std::stop_token stop) {
    CopyState state{&sink, {}, 0, SizeOf(files), stop};
    state.progress.total = state.all;
    state.progress.steps = static_cast<int>(files.size());
    for (const fs::path& file : files) {
        ++state.progress.step;
        state.progress.phase = Text::Format(IDS_BACKUP_COPYING, file.filename().wstring());
        state.progress.permille = -2;  // the new phase shows at once
        const fs::path target = to / file.filename();
        BOOL cancel = FALSE;
        if (!CopyFileExW(file.c_str(), target.c_str(), OnCopied, &state, &cancel, COPY_FILE_NO_BUFFERING)) {
            const DWORD error = GetLastError();
            if (error == ERROR_REQUEST_ABORTED || stop.stop_requested()) return Fail(Text::Get(IDS_CANCELED));
            return Fail(ErrorText(Text::Format(IDS_BACKUP_COPYING, file.filename().wstring()), error));
        }
        std::error_code ec;
        state.before += fs::file_size(file, ec);
    }
    return {};
}

Result<> StopWsa() {
    if (Install::Stop() == Guest::VmStop::Failed) return Fail(Text::Get(IDS_STATUS_WSA_STOP_FAILED));
    return {};
}

}  // namespace

fs::path DataFolder() {
    PWSTR local = nullptr;
    fs::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
        folder = fs::path(local) / L"Packages" / Config::kPackageFamily / L"LocalCache";
    CoTaskMemFree(local);
    return folder;
}

std::vector<fs::path> DataDisks() { return DisksIn(DataFolder()); }

std::optional<Info> Read(const fs::path& folder) {
    std::ifstream file(folder / kInfoFile, std::ios::binary);
    if (!file) return std::nullopt;
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto json = Json::Parse(text);
    if (!json || !json->IsObject()) return std::nullopt;
    Info info;
    info.created = json->StringOr(L"created");
    info.release = json->StringOr(L"release");
    info.bytes = (*json)[L"bytes"].UInt().value_or(0);
    if (DisksIn(folder).empty()) return std::nullopt;
    return info;
}

Result<fs::path> Save(const fs::path& parent, const std::wstring& release, const ProgressSink& progress, std::stop_token stop) {
    const std::vector<fs::path> disks = DataDisks();
    if (disks.empty()) return Fail(Text::Get(IDS_BACKUP_NO_DATA));
    const std::uint64_t bytes = SizeOf(disks);
    ULARGE_INTEGER free{};
    if (GetDiskFreeSpaceExW(parent.c_str(), &free, nullptr, nullptr) && free.QuadPart < bytes + (256ULL << 20))
        return Fail(Text::Format(IDS_BACKUP_NO_SPACE, FormatBytes(bytes), parent.wstring()));
    const fs::path target = parent / (L"WSA-Next data " + Now(true));
    std::error_code ec;
    fs::create_directories(target, ec);
    if (ec) return Fail(ErrorText(target.wstring(), static_cast<unsigned long>(ec.value())));

    if (auto r = StopWsa(); !r) {
        fs::remove_all(target, ec);
        return std::unexpected(r.error());
    }
    if (auto r = CopyAll(disks, target, progress, stop); !r) {
        fs::remove_all(target, ec);  // half a backup is none
        return std::unexpected(r.error());
    }
    Json::Object info;
    info[L"created"] = Now(false);
    info[L"release"] = release;
    info[L"bytes"] = bytes;
    Json::Array files;
    for (const fs::path& d : disks) files.emplace_back(d.filename().wstring());
    info[L"files"] = std::move(files);
    std::ofstream out(target / kInfoFile, std::ios::binary | std::ios::trunc);
    out << Json::Write(Json::Value(std::move(info)));
    if (!out) return Fail(ErrorText((target / kInfoFile).wstring(), GetLastError()));
    return target;
}

Result<> Restore(const fs::path& folder, const ProgressSink& progress, std::stop_token stop) {
    if (!Read(folder)) return Fail(Text::Format(IDS_BACKUP_NOT_ONE, folder.wstring()));
    const std::vector<fs::path> sources = DisksIn(folder);
    const fs::path data = DataFolder();
    std::error_code ec;
    if (data.empty() || !fs::is_directory(data, ec)) return Fail(Text::Get(IDS_APK_NO_WSA));
    ULARGE_INTEGER free{};
    if (GetDiskFreeSpaceExW(data.c_str(), &free, nullptr, nullptr) && free.QuadPart < SizeOf(sources) + (256ULL << 20))
        return Fail(Text::Format(IDS_BACKUP_NO_SPACE, FormatBytes(SizeOf(sources)), data.wstring()));

    if (auto r = StopWsa(); !r) return r;
    // The current disks step aside (a rename: same folder, same volume) and come back on a failure.
    const fs::path previous = data / kPreviousFolder;
    fs::remove_all(previous, ec);
    fs::create_directories(previous, ec);
    if (ec) return Fail(ErrorText(previous.wstring(), static_cast<unsigned long>(ec.value())));
    std::vector<std::pair<fs::path, fs::path>> moved;
    auto undo = [&] {
        for (const fs::path& s : sources) fs::remove(data / s.filename(), ec);
        for (const auto& [from, to] : moved) fs::rename(to, from, ec);
    };
    for (const fs::path& disk : DataDisks()) {
        const fs::path aside = previous / disk.filename();
        fs::rename(disk, aside, ec);
        if (ec) {
            const auto error = ec.value();
            undo();
            return Fail(ErrorText(disk.wstring(), static_cast<unsigned long>(error)));
        }
        moved.emplace_back(disk, aside);
    }
    if (auto r = CopyAll(sources, data, progress, stop); !r) {
        undo();
        return r;
    }
    return {};
}

std::uint64_t PreviousBytes() {
    const fs::path previous = DataFolder() / kPreviousFolder;
    std::error_code ec;
    return fs::is_directory(previous, ec) ? SizeOf(DisksIn(previous)) : 0;
}

Result<> DiscardPrevious() {
    const fs::path previous = DataFolder() / kPreviousFolder;
    std::error_code ec;
    fs::remove_all(previous, ec);
    if (ec) return Fail(ErrorText(previous.wstring(), static_cast<unsigned long>(ec.value())));
    return {};
}

}  // namespace WN::Core::Backup
