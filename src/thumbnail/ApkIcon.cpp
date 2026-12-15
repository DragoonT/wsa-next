// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "thumbnail/ApkIcon.h"
#include "apk/AppManifest.h"
#include "apk/Resources.h"
#include "apk/Zip.h"
#include "thumbnail/Drawable.h"
#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <optional>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

namespace WN::Thumbnail {
namespace {

// The file is anyone's: limits on what is read of it.
constexpr std::uint64_t kMaxManifest = 4ULL << 20, kMaxResources = 64ULL << 20, kMaxInnerApk = 512ULL << 20;
constexpr int kMaxApksTried = 16;

Apk::Zip::Reader StreamReader(IStream* stream) {
    return [keep = ComPtr<IStream>(stream)](std::uint64_t offset, void* data, std::size_t size) {
        if (offset > static_cast<std::uint64_t>(INT64_MAX)) return false;
        LARGE_INTEGER at{};
        at.QuadPart = static_cast<LONGLONG>(offset);
        if (FAILED(keep->Seek(at, STREAM_SEEK_SET, nullptr))) return false;
        auto* out = static_cast<BYTE*>(data);
        while (size) {
            const ULONG chunk = static_cast<ULONG>(std::min<std::size_t>(size, 1u << 24));
            ULONG read = 0;
            if (FAILED(keep->Read(out, chunk, &read)) || read == 0) return false;
            out += read;
            size -= read;
        }
        return true;
    };
}

// Deflate never grows data by more than a few bytes in 16 KiB: a larger packed size is a lie.
bool Plausible(const Apk::ZipEntry& e, std::uint64_t limit) {
    return e.size <= limit && e.compressedSize <= e.size + e.size / 256 + 1024;
}

bool EndsWithNoCase(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) return false;
    return std::equal(suffix.begin(), suffix.end(), text.end() - static_cast<std::ptrdiff_t>(suffix.size()),
                      [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
}

struct App {
    Apk::Zip zip;
    Apk::ManifestInfo manifest;
};

std::optional<App> ReadApk(const Apk::Zip& zip) {
    const Apk::ZipEntry* entry = zip.Find("AndroidManifest.xml");
    if (!entry || !Plausible(*entry, kMaxManifest)) return std::nullopt;
    auto bytes = zip.Read(*entry, kMaxManifest);
    if (!bytes) return std::nullopt;
    auto manifest = Apk::ParseManifest(*bytes);
    if (!manifest) return std::nullopt;
    return App{zip, std::move(*manifest)};
}

// The base APK: the file itself, or the APK of a container that has no split name. Names with
// "base" (base.apk, splits/base-master.apk) and then the largest are tried first: an .xapk names its
// base APK after the package.
std::optional<App> FindBase(const Apk::Zip& file) {
    if (file.Find("AndroidManifest.xml")) return ReadApk(file);
    std::vector<const Apk::ZipEntry*> apks;
    for (const Apk::ZipEntry& e : file.Entries())
        if (EndsWithNoCase(e.name, ".apk") && !e.name.starts_with("standalones/")) apks.push_back(&e);
    std::ranges::stable_sort(apks, [](const Apk::ZipEntry* a, const Apk::ZipEntry* b) {
        const bool baseA = a->name.find("base") != std::string::npos, baseB = b->name.find("base") != std::string::npos;
        return baseA != baseB ? baseA : a->size > b->size;
    });
    int tried = 0;
    for (const Apk::ZipEntry* e : apks) {
        if (++tried > kMaxApksTried) break;
        if (e->method != 0 && !Plausible(*e, kMaxInnerApk)) continue;  // a stored one is read in place
        auto inner = Apk::Zip::OpenInside(file, *e);
        if (!inner) continue;
        auto app = ReadApk(*inner);
        if (app && app->manifest.split.empty()) return app;
    }
    return std::nullopt;
}

}  // namespace

std::vector<std::uint8_t> RenderIcon(IStream* stream, UINT size) {
    STATSTG stat{};
    if (!stream || FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return {};
    auto file = Apk::Zip::Open(StreamReader(stream), stat.cbSize.QuadPart);
    if (!file) return {};

    ComPtr<IWICImagingFactory> wic;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1RenderTarget> target;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf()))) ||
        FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())) ||
        FAILED(wic->CreateBitmap(size, size, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, bitmap.GetAddressOf())) ||
        FAILED(d2d->CreateWicBitmapRenderTarget(
            bitmap.Get(),
            D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f),
            target.GetAddressOf())))
        return {};
    target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    target->BeginDraw();
    target->Clear(D2D1::ColorF(0, 0.0f));

    const float side = static_cast<float>(size);
    bool drawn = false;
    if (const std::optional<App> app = FindBase(*file)) {
        // android:icon is what WSA shows; android:roundIcon only when there is no other.
        const std::uint32_t icon = app->manifest.iconResource, round = app->manifest.roundIconResource;
        const Apk::ZipEntry* entry = app->zip.Find("resources.arsc");
        if ((icon || round) && entry && Plausible(*entry, kMaxResources)) {
            if (auto arsc = app->zip.Read(*entry, kMaxResources)) {
                const Apk::ResourceTable table(*arsc);
                if (table.Valid()) {
                    IconPainter painter(app->zip, table, d2d.Get(), wic.Get(), target.Get());
                    drawn = (icon && painter.Icon(icon, side)) || (round && round != icon && painter.Icon(round, side));
                }
            }
        }
    }
    if (!drawn && !file->Find("AndroidManifest.xml") && file->Find("icon.png")) {
        const Apk::ResourceTable none({});
        IconPainter painter(*file, none, d2d.Get(), wic.Get(), target.Get());
        drawn = painter.Image(*file, "icon.png", side);
    }
    if (FAILED(target->EndDraw()) || !drawn) return {};

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size) * size * 4);
    if (FAILED(bitmap->CopyPixels(nullptr, size * 4, static_cast<UINT>(pixels.size()), pixels.data()))) return {};
    // Direct2D draws premultiplied; a thumbnail's alpha is straight (WTSAT_ARGB, like an icon's).
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        const unsigned alpha = pixels[i + 3];
        if (alpha == 0 || alpha == 255) continue;
        for (std::size_t c = 0; c < 3; ++c) pixels[i + c] = static_cast<std::uint8_t>(std::min(255u, (pixels[i + c] * 255u + alpha / 2) / alpha));
    }
    return pixels;
}

}  // namespace WN::Thumbnail
