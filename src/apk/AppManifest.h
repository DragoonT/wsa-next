// WSA-Next © 2026 Marek Wesołowski - wesmar
// What an APK says about itself: AndroidManifest.xml in Android's binary XML, and the app's name
// from resources.arsc when the manifest names a string resource.
#pragma once
#include "support/Common.h"
#include <cstdint>
#include <span>
#include <string>

namespace WN::Apk {

struct ManifestInfo {
    std::wstring package;      // <manifest package>
    std::wstring split;        // <manifest split>: empty for the base APK
    std::wstring versionName;  // android:versionName
    std::uint64_t versionCode = 0;  // android:versionCode, android:versionCodeMajor above 32 bits
    std::wstring label;        // <application android:label>, when it is text
    std::uint32_t labelResource = 0;  // or the string resource that holds it
};

Result<ManifestInfo> ParseManifest(std::span<const std::uint8_t> axml);

// A string resource (0x7fTTEEEE) from resources.arsc: the default configuration, else English,
// else the first there is; empty when there is none.
std::wstring ResourceString(std::span<const std::uint8_t> arsc, std::uint32_t id);

}  // namespace WN::Apk
