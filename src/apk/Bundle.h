// WSA-Next © 2026 Marek Wesołowski - wesmar
// An Android app as a file on Windows: an APK, an .apks or .apkm (split APKs: bundletool, SAI, APKMirror) or an .xapk
// (APKPure: split APKs and expansion files with a manifest.json). Recognized by its content.
#pragma once
#include "apk/Zip.h"
#include "support/Common.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace WN::Apk {

struct Part {
    bool obb = false;          // an expansion file (Android/obb/<package>), else an APK
    std::wstring name;         // as Android receives it: base.apk, split_config.x86_64.apk, main.12.<package>.obb
    std::string entry;         // its entry in the container; empty: the whole file (a plain APK)
    std::uint64_t size = 0;
};

class Bundle {
public:
    static Result<Bundle> Open(const std::filesystem::path& file);

    std::filesystem::path file;
    std::wstring label;        // the app's name (its package name when it has none)
    std::wstring package;
    std::wstring versionName;
    std::uint64_t versionCode = 0;
    std::vector<Part> parts;   // the base APK first
    [[nodiscard]] std::uint64_t TotalBytes() const;
    [[nodiscard]] std::size_t ApkCount() const;
    [[nodiscard]] std::size_t ObbCount() const { return parts.size() - ApkCount(); }

    // The part's bytes, in pieces; `sink` returns false to stop.
    Result<> Copy(const Part& part, const std::function<bool(std::span<const std::uint8_t>)>& sink) const;

private:
    std::optional<Zip> m_zip;  // the file itself as an archive
};

}  // namespace WN::Apk
