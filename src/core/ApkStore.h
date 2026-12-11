// WSA-Next © 2026 Marek Wesołowski - wesmar
// An APK that a root mode hands to Android: Magisk (core/Magisk.h) or KernelSU-Next's manager
// (core/KernelSu.h). WSA-Next does not ship them. It downloads one from its publisher's release on
// GitHub, checks it against the SHA-256 GitHub lists for the file, and keeps it in a folder of
// %ProgramFiles%\WSA-Next, where only administrators write, with "<version> <sha256>" beside it. The
// elevated background host checks the file's SHA-256 again every time before it hands it to
// Android, so nothing else can slip in.
#pragma once
#include "support/Common.h"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>

namespace WN::Core::ApkStore {

// Where an APK comes from: its publisher's GitHub release.
struct Source {
    std::wstring version;  // "v31.1"
    std::wstring url;
    std::uint64_t size = 0;
    std::wstring sha256;   // lower-case hex, as GitHub lists it
};

struct Stored {
    std::filesystem::path apk;
    std::wstring version, sha256;
};

// What a store is called: its folder in the host's folder and its two files.
struct Store {
    const wchar_t* folder;  // L"Magisk"
    const wchar_t* apk;     // L"Magisk.apk"
    const wchar_t* info;    // L"Magisk.txt": "<version> <sha256>"
};

[[nodiscard]] std::filesystem::path Folder(const Store& store);

// The APK kept in the store, if its file still has the SHA-256 recorded with it.
[[nodiscard]] std::optional<Stored> Verified(const Store& store);

// Downloads `source` and checks it, then keeps it as the store's APK. Nothing to do when the store
// holds that very file already.
Result<> Download(const Store& store, const Source& source, const ProgressFn& progress, const LogFn& log, std::stop_token stop);

[[nodiscard]] bool IsHex64(const std::wstring& s);

}  // namespace WN::Core::ApkStore
