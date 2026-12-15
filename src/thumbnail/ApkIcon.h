// WSA-Next © 2026 Marek Wesołowski - wesmar
// The picture Explorer shows for an Android app file (.apk, .apks, .apkm, .xapk): the app's icon as
// WSA shows it once installed (thumbnail/Drawable.h), from the base APK's resources; a container's
// own icon.png when the base APK has none that can be drawn.
#pragma once
#include <Windows.h>
#include <objidl.h>
#include <cstdint>
#include <vector>

namespace WN::Thumbnail {

// `size` x `size` pixels, BGRA with straight alpha, top row first; empty when there is no icon.
std::vector<std::uint8_t> RenderIcon(IStream* stream, UINT size);

}  // namespace WN::Thumbnail
