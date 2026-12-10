// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "core/ApkStore.h"
#include "core/Install.h"
#include "net/Downloader.h"
#include "support/Text.h"
#include <algorithm>
#include <cwctype>
#include <fstream>

namespace WN::Core::ApkStore {
namespace fs = std::filesystem;

bool IsHex64(const std::wstring& s) {
    return s.size() == 64 && std::ranges::all_of(s, [](wchar_t c) { return std::iswxdigit(c) != 0; });
}

fs::path Folder(const Store& store) { return HostFolder() / store.folder; }

std::optional<Stored> Verified(const Store& store) {
    const fs::path folder = Folder(store);
    std::wifstream info(folder / store.info);
    Stored stored;
    if (!(info >> stored.version >> stored.sha256) || !IsHex64(stored.sha256)) return std::nullopt;
    stored.apk = folder / store.apk;
    auto actual = Net::HashFile(stored.apk, [](std::uint64_t, std::uint64_t) {}, {});
    if (!actual || *actual != stored.sha256) return std::nullopt;
    return stored;
}

Result<> Download(const Store& store, const Source& source, const ProgressFn& progress, const LogFn& log, std::stop_token stop) {
    if (const auto stored = Verified(store); stored && stored->sha256 == source.sha256) return {};  // already here, unchanged
    std::error_code ec;
    const fs::path folder = Folder(store);
    fs::create_directories(folder, ec);
    const fs::path part = folder / (std::wstring(store.apk) + L".part");
    if (auto r = Net::Download(source.url, part, source.size, source.sha256, 3, progress, log, stop); !r) return r;
    fs::rename(part, folder / store.apk, ec);
    if (ec) return Fail(ErrorText(Text::Format(IDS_CTX_WRITE, (folder / store.apk).wstring()), static_cast<unsigned long>(ec.value())));
    std::wofstream(folder / store.info) << source.version << L' ' << source.sha256;
    return {};
}

}  // namespace WN::Core::ApkStore
