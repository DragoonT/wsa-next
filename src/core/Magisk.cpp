// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "core/Magisk.h"
#include "net/Downloader.h"
#include "support/Json.h"
#include "support/Text.h"
#include <algorithm>
#include <cwctype>

namespace WN::Core::Magisk {
namespace fs = std::filesystem;
namespace {

constexpr wchar_t kLatestRelease[] = L"https://api.github.com/repos/topjohnwu/Magisk/releases/latest";
constexpr ApkStore::Store kStore{L"Magisk", L"Magisk.apk", L"Magisk.txt"};

// The release WSA-Next was tested with, as GitHub lists it: for when the API refuses (#80).
constexpr wchar_t kKnownVersion[] = L"v31.1";
constexpr wchar_t kKnownUrl[] = L"https://github.com/topjohnwu/Magisk/releases/download/v31.1/Magisk-v31.1.apk";
constexpr std::uint64_t kKnownSize = 10679283;
constexpr wchar_t kKnownSha256[] = L"89cefac0a318afa39fb3880c45c87b036c05bc1ebf02a7a715b7f8d7c26ac6e7";

// "Magisk-v31.1.apk", not the debug build or anything else of the release.
bool IsReleaseApk(const std::wstring& name) {
    return name.starts_with(L"Magisk-v") && name.ends_with(L".apk") && name.find(L"debug") == std::wstring::npos;
}

}  // namespace

fs::path Folder() { return ApkStore::Folder(kStore); }

Result<Release> Latest(std::stop_token stop) {
    auto body = Net::FetchText(kLatestRelease, 1u << 20, stop);
    if (!body) {
        if (stop.stop_requested()) return Fail(body.error());
        // Download keeps a stored APK with the same SHA-256 as it is.
        if (const auto stored = Verified()) {
            std::error_code ec;
            const std::uint64_t size = fs::file_size(stored->apk, ec);
            return Release{stored->version, kKnownUrl, ec ? 0 : size, stored->sha256};
        }
        return Release{kKnownVersion, kKnownUrl, kKnownSize, kKnownSha256};
    }
    auto json = Json::Parse(*body);
    if (!json || !json->IsObject()) return Fail(Text::Format(IDS_MAGISK_NO_RELEASE, L"JSON"));
    Release release;
    release.version = json->StringOr(L"tag_name");
    for (const Json::Value& asset : (*json)[L"assets"].Items()) {
        if (!IsReleaseApk(asset.StringOr(L"name"))) continue;
        release.url = asset.StringOr(L"browser_download_url");
        release.size = asset[L"size"].UInt().value_or(0);
        std::wstring digest = asset.StringOr(L"digest");  // "sha256:<hex>"
        if (digest.starts_with(L"sha256:")) release.sha256 = digest.substr(7);
        std::ranges::transform(release.sha256, release.sha256.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        break;
    }
    // Only an APK from topjohnwu's own release on GitHub, with the digest GitHub keeps for it.
    if (release.url.empty() || !release.url.starts_with(L"https://github.com/topjohnwu/Magisk/releases/download/") || !release.size ||
        !ApkStore::IsHex64(release.sha256))
        return Fail(Text::Format(IDS_MAGISK_NO_RELEASE, release.version.empty() ? std::wstring(L"?") : release.version));
    return release;
}

Result<> Download(const Release& release, const ProgressFn& progress, const LogFn& log, std::stop_token stop) {
    return ApkStore::Download(kStore, release, progress, log, stop);
}

std::optional<Stored> Verified() { return ApkStore::Verified(kStore); }

}  // namespace WN::Core::Magisk
