// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android's path data (android:pathData of vector drawables, config_icon_mask): SVG's path syntax
// as frameworks/base/libs/hwui/PathParser.cpp reads it, made a Direct2D geometry.
#pragma once
#include <d2d1.h>
#include <wrl/client.h>
#include <cstddef>
#include <string_view>

namespace WN::Thumbnail {

// Null when the data is malformed or has more commands than `budget` still allows (the budget is
// shared by all paths of one thumbnail and goes down by the commands read).
Microsoft::WRL::ComPtr<ID2D1PathGeometry> ParsePath(ID2D1Factory* factory, std::wstring_view data, D2D1_FILL_MODE fill, std::size_t& budget);

}  // namespace WN::Thumbnail
