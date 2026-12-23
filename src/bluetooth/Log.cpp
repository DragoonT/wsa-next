// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "bluetooth/Log.h"
#include "bluetooth/Bridge.h"
#include <Windows.h>
#include <ShlObj.h>
#include <io.h>
#include <share.h>
#include <cstdio>
#include <filesystem>
#include <mutex>

namespace WN::Bt {
namespace {

std::mutex g_lock;
std::function<void(std::string_view)> g_sink;

// The host runs for weeks: past this size the log becomes bluetooth.old.log (the one before is
// dropped) and a new one starts.
constexpr long long kRotateBytes = 2LL * 1024 * 1024;
std::FILE* g_file = nullptr;
long long g_size = 0;
bool g_opened = false;

std::FILE* OpenLog() {
    const std::filesystem::path folder = LogFolder();
    std::error_code ec;
    if (folder.empty() || (std::filesystem::create_directories(folder, ec), ec)) return nullptr;
    // Shared: the window opens the log while the bridge writes it.
    std::FILE* file = _wfsopen((folder / L"bluetooth.log").c_str(), L"ab", _SH_DENYNO);
    g_size = file ? _filelengthi64(_fileno(file)) : 0;
    return file;
}

std::FILE* LogFile() {
    if (!g_opened) {
        g_opened = true;
        g_file = OpenLog();
    }
    return g_file;
}

// Under g_lock. Another process may hold the log open (the window, a second host while one
// starts): then the rename fails and this one writes on, trying again after another kRotateBytes.
void Rotate() {
    std::fclose(g_file);
    const std::filesystem::path folder = LogFolder();
    const bool moved = MoveFileExW((folder / L"bluetooth.log").c_str(), (folder / L"bluetooth.old.log").c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = OpenLog();
    if (!moved) g_size = 0;
}

}  // namespace

std::filesystem::path LogFolder() {
    PWSTR local = nullptr;
    std::filesystem::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) folder = std::filesystem::path(local) / L"WSA-Next";
    CoTaskMemFree(local);
    return folder;
}

void SetLogSink(std::function<void(std::string_view)> sink) {
    std::lock_guard guard(g_lock);
    g_sink = std::move(sink);
}

void LogLine(std::string_view text) {
    std::lock_guard guard(g_lock);
    SYSTEMTIME t{};
    GetLocalTime(&t);  // under the lock: the lines stay in the order of their times
    const std::string line = std::format("[{:02}:{:02}:{:02}.{:03}] {}\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, text);
    if (g_sink) {
        g_sink(std::string_view(line).substr(0, line.size() - 1));
    } else {
        std::fwrite(line.data(), 1, line.size(), stdout);
        std::fflush(stdout);
    }
    if (std::FILE* f = LogFile()) {
        // The lines carry the time only: the host says the date when it starts, and here when it changes.
        static WORD day = 0;
        if (day && day != t.wDay) {
            const std::string date = std::format("---- {:04}-{:02}-{:02} ----\n", t.wYear, t.wMonth, t.wDay);
            std::fwrite(date.data(), 1, date.size(), f);
            g_size += static_cast<long long>(date.size());
        }
        day = t.wDay;
        std::fwrite(line.data(), 1, line.size(), f);
        std::fflush(f);
        g_size += static_cast<long long>(line.size());
        if (g_size > kRotateBytes) Rotate();
    }
}

std::string Slow(std::chrono::steady_clock::time_point since) {
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - since);
    return took >= std::chrono::seconds(1) ? std::format(", Windows took {} ms", took.count()) : std::string();
}

std::string Hex(const void* data, std::size_t size, std::size_t limit) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    std::string out;
    for (std::size_t i = 0; i < size && i < limit; ++i) out += std::format("{:02x}", bytes[i]);
    if (size > limit) out += std::format("... ({} bytes)", size);
    return out;
}

}  // namespace WN::Bt
