// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "core/KernelSu.h"
#include "core/Release.h"
#include "install/Package.h"
#include "net/Downloader.h"
#include "support/Json.h"
#include "support/Text.h"
#include <algorithm>
#include <cwctype>
#include <format>

namespace WN::Core::KernelSu {
namespace fs = std::filesystem;
namespace {

constexpr ApkStore::Store kStore{L"KernelSU-Next", L"KernelSU-Next.apk", L"KernelSU-Next.txt"};
constexpr wchar_t kReleases[] = L"https://github.com/KernelSU-Next/KernelSU-Next/releases/download/";

// The release WSA-Next was tested with, as GitHub lists it: for when the API refuses (#80).
constexpr wchar_t kKnownTag[] = L"v3.4.2";
constexpr std::uint32_t kKnownVersion = 33355;
constexpr std::uint64_t kKnownSize = 16682167;
constexpr wchar_t kKnownSha256[] = L"774a5511f7034a4930e881114e202319cbdc34c5aaaa5c7c6b6d2902364e4c58";

// The manager as KernelSU-Next names it in its releases. Only this one: not the "spoofed" build.
std::wstring ApkName(const KernelSuRelease& release) { return std::format(L"KernelSU_Next_{}_{}-release.apk", release.tag, release.version); }
std::wstring ApkUrl(const KernelSuRelease& release) { return kReleases + release.tag + L"/" + ApkName(release); }

}  // namespace

fs::path Folder() { return ApkStore::Folder(kStore); }

std::optional<KernelSuRelease> Installed() {
    const auto package = Install::FindWsa();
    if (!package) return std::nullopt;
    const auto manifest = Release::Installed(package->location);
    if (!manifest) return std::nullopt;
    return manifest->kernelsu;
}

Result<Manager> Find(const KernelSuRelease& release, std::stop_token stop) {
    const std::wstring name = ApkName(release);
    auto body = Net::FetchText(L"https://api.github.com/repos/KernelSU-Next/KernelSU-Next/releases/tags/" + release.tag, 1u << 20, stop);
    if (!body) {
        if (stop.stop_requested()) return Fail(body.error());
        // Download keeps a stored APK with the same SHA-256 as it is.
        if (const auto stored = Verified(); stored && stored->version == release.tag) {
            std::error_code ec;
            const std::uint64_t size = fs::file_size(stored->apk, ec);
            return Manager{release.tag, ApkUrl(release), ec ? 0 : size, stored->sha256};
        }
        if (release.tag == kKnownTag && release.version == kKnownVersion) return Manager{release.tag, ApkUrl(release), kKnownSize, kKnownSha256};
        return Fail(Text::Format(IDS_KERNELSU_NO_RELEASE, release.tag, body.error()));
    }
    auto json = Json::Parse(*body);
    if (!json || !json->IsObject()) return Fail(Text::Format(IDS_KERNELSU_NO_RELEASE, release.tag, L"JSON"));
    Manager manager{release.tag};
    for (const Json::Value& asset : (*json)[L"assets"].Items()) {
        if (asset.StringOr(L"name") != name) continue;
        manager.url = asset.StringOr(L"browser_download_url");
        manager.size = asset[L"size"].UInt().value_or(0);
        std::wstring digest = asset.StringOr(L"digest");  // "sha256:<hex>"
        if (digest.starts_with(L"sha256:")) manager.sha256 = digest.substr(7);
        std::ranges::transform(manager.sha256, manager.sha256.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        break;
    }
    // Only the manager from KernelSU-Next's own release on GitHub, with the digest GitHub keeps for it.
    if (manager.url != ApkUrl(release) || !manager.size || !ApkStore::IsHex64(manager.sha256))
        return Fail(Text::Format(IDS_KERNELSU_NO_RELEASE, release.tag, name));
    return manager;
}

Result<> Download(const Manager& manager, const ProgressFn& progress, const LogFn& log, std::stop_token stop) {
    return ApkStore::Download(kStore, manager, progress, log, stop);
}

std::optional<ApkStore::Stored> Verified() { return ApkStore::Verified(kStore); }

}  // namespace WN::Core::KernelSu
