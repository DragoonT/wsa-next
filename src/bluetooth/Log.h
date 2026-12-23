// WSA-Next © 2026 Marek Wesołowski - wesmar
// Timestamped log lines to the console and to %LOCALAPPDATA%\WSA-Next\bluetooth.log; past 2 MB it
// becomes bluetooth.old.log and a new one starts. Thread-safe; the bridge logs from the socket
// thread and from WinRT callbacks.
#pragma once
#include <chrono>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

namespace WN::Bt {

void LogLine(std::string_view text);

// %LOCALAPPDATA%\WSA-Next: the bridge's log (removed by "Remove everything").
std::filesystem::path LogFolder();

template <class... Args>
void Log(std::format_string<Args...> format, Args&&... args) {
    LogLine(std::format(format, std::forward<Args>(args)...));
}

// ", Windows took N ms" when a call begun at `since` took a second or longer, otherwise nothing.
std::string Slow(std::chrono::steady_clock::time_point since);

// "Hex dump" of a packet, at most `limit` bytes.
std::string Hex(const void* data, std::size_t size, std::size_t limit = 48);

}  // namespace WN::Bt
