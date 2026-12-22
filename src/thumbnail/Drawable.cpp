// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "thumbnail/Drawable.h"
#include "thumbnail/FrameworkColors.h"
#include "thumbnail/PathData.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <tuple>

using Microsoft::WRL::ComPtr;

namespace WN::Thumbnail {

using namespace Apk::Binary;
using Apk::ResourceConfig;

namespace {

// android.R.attr (platforms/android-35/data/res/values/public-final.xml).
namespace attr {
constexpr std::uint32_t kDrawable = 0x01010199, kColor = 0x010101a5, kWidth = 0x01010159, kHeight = 0x01010155,
                        kViewportWidth = 0x01010402, kViewportHeight = 0x01010403, kAlpha = 0x0101031f, kTint = 0x01010121,
                        kPathData = 0x01010405, kFillColor = 0x01010404, kStrokeColor = 0x01010406, kStrokeWidth = 0x01010407,
                        kStrokeAlpha = 0x010104cb, kFillAlpha = 0x010104cc, kFillType = 0x0101051e, kStrokeLineCap = 0x0101040b,
                        kStrokeLineJoin = 0x0101040c, kStrokeMiterLimit = 0x0101040d, kTrimPathStart = 0x01010408,
                        kTrimPathEnd = 0x01010409, kRotation = 0x01010326, kPivotX = 0x010101b5, kPivotY = 0x010101b6,
                        kScaleX = 0x01010324, kScaleY = 0x01010325, kTranslateX = 0x0101045a, kTranslateY = 0x0101045b,
                        kType = 0x010101a1, kStartColor = 0x0101019d, kCenterColor = 0x0101020b, kEndColor = 0x0101019e,
                        kGradientRadius = 0x010101a4, kAngle = 0x010101a0, kCenterX = 0x010101a2, kCenterY = 0x010101a3,
                        kStartX = 0x01010510, kStartY = 0x01010511, kEndX = 0x01010512, kEndY = 0x01010513, kOffset = 0x01010514,
                        kTileMode = 0x01010201, kShape = 0x0101019a, kRadius = 0x010101a8, kTopLeftRadius = 0x010101a9,
                        kTopRightRadius = 0x010101aa, kBottomLeftRadius = 0x010101ab, kBottomRightRadius = 0x010101ac,
                        kInsetLeft = 0x010101b7, kInsetRight = 0x010101b8, kInsetTop = 0x010101b9, kInsetBottom = 0x010101ba,
                        kInset = 0x010104b5, kLeft = 0x010101ad, kTop = 0x010101ae, kRight = 0x010101af, kBottom = 0x010101b0,
                        kGravity = 0x010100af, kSrc = 0x01010119;
}  // namespace attr

constexpr std::uint16_t kSdk = 35;  // WSA-Next's Android 15: no -v36 resources
constexpr int kMaxDepth = 16;
constexpr ULONGLONG kMaxDrawingMs = 5000;  // an icon takes some milliseconds
constexpr std::uint64_t kMaxFile = 16ULL << 20, kMaxCache = 96ULL << 20;
// Gravity (android.view.Gravity): the horizontal axis in bits 0..2, the vertical one in bits 4..6.
constexpr int kFillHorizontal = 0x07, kFillVertical = 0x70, kLeft = 0x03, kTop = 0x30;
// AOSP's default config_icon_mask (frameworks/base/core/res/res/values/config.xml): WSA's icon shape.
constexpr wchar_t kIconMask[] =
    L"M50,0L92,0C96.42,0 100,4.58 100 8L100,92C100, 96.42 96.42 100 92 100L8 100C4.58, 100 0 96.42 0 92L0 8 C 0 4.42 4.42 0 8 0L50 0Z";

D2D1_COLOR_F Argb(std::uint32_t c) {
    return D2D1::ColorF(static_cast<float>((c >> 16) & 0xFF) / 255.0f, static_cast<float>((c >> 8) & 0xFF) / 255.0f,
                        static_cast<float>(c & 0xFF) / 255.0f, static_cast<float>(c >> 24) / 255.0f);
}

// "#RGB", "#ARGB", "#RRGGBB" or "#AARRGGBB" (text aapt left uncompiled).
bool HexColor(std::wstring_view text, D2D1_COLOR_F& out) {
    if (text.size() < 4 || text[0] != L'#') return false;
    std::uint32_t value = 0;
    for (const wchar_t c : text.substr(1)) {
        const int digit = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1;
        if (digit < 0) return false;
        value = value << 4 | static_cast<std::uint32_t>(digit);
    }
    switch (text.size() - 1) {
    case 3: case 4: {
        std::uint32_t wide = 0;
        for (int i = static_cast<int>(text.size() - 2); i >= 0; --i) {
            const std::uint32_t nibble = (value >> (4 * i)) & 0xF;
            wide = wide << 8 | nibble << 4 | nibble;
        }
        out = Argb(text.size() == 4 ? 0xFF000000u | wide : wide);
        return true;
    }
    case 6: out = Argb(0xFF000000u | value); return true;
    case 8: out = Argb(value); return true;
    default: return false;
    }
}

// An android.R.color value (kFrameworkColors).
bool FrameworkColor(std::uint32_t id, std::uint32_t& argb) {
    const auto it = std::ranges::lower_bound(kFrameworkColors, id, {}, &std::pair<std::uint32_t, std::uint32_t>::first);
    if (it == std::end(kFrameworkColors) || it->first != id) return false;
    argb = it->second;
    return true;
}

bool IsBinaryXml(const std::vector<std::uint8_t>& bytes) {
    return bytes.size() >= 8 && bytes[0] == 0x03 && bytes[1] == 0x00 && bytes[2] == 0x08 && bytes[3] == 0x00;
}

std::size_t CountElements(const XmlElement& e) {
    std::size_t n = 1;
    for (const XmlElement& c : e.children) n += CountElements(c);
    return n;
}

// The colour at `position` of gradient stops sorted by position.
D2D1_COLOR_F StopColor(const std::vector<D2D1_GRADIENT_STOP>& stops, float position) {
    if (position <= stops.front().position) return stops.front().color;
    for (std::size_t i = 1; i < stops.size(); ++i) {
        if (position > stops[i].position) continue;
        const D2D1_GRADIENT_STOP& a = stops[i - 1];
        const D2D1_GRADIENT_STOP& b = stops[i];
        const float span = b.position - a.position, t = span > 0.0f ? (position - a.position) / span : 1.0f;
        return D2D1::ColorF(a.color.r + (b.color.r - a.color.r) * t, a.color.g + (b.color.g - a.color.g) * t,
                            a.color.b + (b.color.b - a.color.b) * t, a.color.a + (b.color.a - a.color.a) * t);
    }
    return stops.back().color;
}

// Where a child of size (cw, ch) goes in `in` (android.view.Gravity.apply).
D2D1_RECT_F Place(int gravity, float cw, float ch, D2D1_RECT_F in) {
    D2D1_RECT_F out = in;
    switch (gravity & 0x07) {
    case 0x07: break;
    case 0x05: out.left = in.right - cw; break;
    case 0x01: out.left = (in.left + in.right - cw) / 2; out.right = out.left + cw; break;
    default: out.right = in.left + cw; break;
    }
    switch ((gravity >> 4) & 0x07) {
    case 0x07: break;
    case 0x05: out.top = in.bottom - ch; break;
    case 0x01: out.top = (in.top + in.bottom - ch) / 2; out.bottom = out.top + ch; break;
    default: out.bottom = in.top + ch; break;
    }
    return out;
}

}  // namespace

struct IconPainter::Paint {
    enum class Kind { None, Solid, Linear, Radial, Sweep } kind = Kind::None;
    D2D1_COLOR_F color{};
    std::vector<D2D1_GRADIENT_STOP> stops;  // sorted by position
    D2D1_POINT_2F start{}, end{};           // a linear gradient's line; the centre of the others
    float radius = 0.0f;
    D2D1_EXTEND_MODE extend = D2D1_EXTEND_MODE_CLAMP;

    static Paint Solid(const D2D1_COLOR_F& c) {
        Paint p;
        p.kind = Kind::Solid;
        p.color = c;
        return p;
    }
};

IconPainter::IconPainter(const Apk::Zip& apk, const Apk::ResourceTable& table, ID2D1Factory* d2d, IWICImagingFactory* wic, ID2D1RenderTarget* target)
    : m_apk(apk), m_table(table), m_d2d(d2d), m_wic(wic), m_target(target), m_deadline(GetTickCount64() + kMaxDrawingMs), m_budget(4'000'000), m_elements(200'000) {}

template <class Draw>
bool IconPainter::FirstThatWorks(const std::vector<Apk::ResourceValue>& values, Draw&& draw) {
    for (const Apk::ResourceValue& v : values) {
        if (!m_draw) {
            if (draw(v)) return true;
            continue;
        }
        m_draw = false;
        const bool works = draw(v);
        m_draw = true;
        if (works) return draw(v);
    }
    return false;
}

// The values Android 15 could pick, best first: without other qualifiers, not -night, the default
// language, then -anydpi (adaptive icons, vectors), the highest density, the highest -vNN.
std::vector<Apk::ResourceValue> IconPainter::Best(std::uint32_t id) const {
    std::vector<Apk::ResourceValue> values;
    if ((id >> 24) == 0) return values;
    for (const Apk::ResourceValue& v : m_table.Values(id))
        if (!v.bag && v.config.sdk <= kSdk) values.push_back(v);
    auto rank = [](const ResourceConfig& c) {
        const int density = c.density == ResourceConfig::kAnyDensity ? 100000
                            : c.density == ResourceConfig::kNoDensity ? 600
                            : c.density == 0                          ? 160
                                                                      : c.density;
        return std::tuple(!c.other, !c.night, c.language[0] == 0, density, c.sdk);
    };
    std::ranges::stable_sort(values, [&](const Apk::ResourceValue& a, const Apk::ResourceValue& b) { return rank(a.config) > rank(b.config); });
    return values;
}

std::shared_ptr<const std::vector<std::uint8_t>> IconPainter::File(const Apk::Zip& zip, const std::wstring& path) {
    const bool own = &zip == &m_apk;
    if (own)
        if (const auto it = m_files.find(path); it != m_files.end()) return it->second;
    std::shared_ptr<const std::vector<std::uint8_t>> data;
    const Apk::ZipEntry* entry = zip.Find(ToUtf8(path));
    // Deflate never grows data by more than a few bytes in 16 KiB: a larger packed size is a lie.
    if (entry && entry->size <= kMaxFile && entry->compressedSize <= entry->size + entry->size / 256 + 1024)
        if (auto bytes = zip.Read(*entry, kMaxFile)) data = std::make_shared<const std::vector<std::uint8_t>>(std::move(*bytes));
    if (own && (!data || m_cached + data->size() <= kMaxCache)) {
        m_files[path] = data;
        if (data) m_cached += data->size();
    }
    return data;
}

const IconPainter::Element* IconPainter::Xml(const std::wstring& path) {
    if (const auto it = m_xml.find(path); it != m_xml.end()) return it->second.get();
    std::unique_ptr<Element> element;
    if (const auto bytes = File(m_apk, path); bytes && IsBinaryXml(*bytes) && m_elements > 0) {
        if (auto parsed = ParseXml(*bytes, std::min<std::size_t>(m_elements, 20000))) {
            m_elements -= std::min(m_elements, CountElements(*parsed));
            element = std::make_unique<Element>(std::move(*parsed));
        }
    }
    if (m_xml.size() >= 1024) return nullptr;  // that many files: no icon reads them
    return m_xml.emplace(path, std::move(element)).first->second.get();
}

bool IconPainter::Icon(std::uint32_t id, float size) {
    if (m_depth >= kMaxDepth || Late()) return false;
    ++m_depth;
    const bool drawn = FirstThatWorks(Best(id), [&](const Apk::ResourceValue& v) { return IconValue(v, size); });
    --m_depth;
    return drawn;
}

bool IconPainter::Image(const Apk::Zip& zip, std::string_view name, float size) {
    const std::wstring path = FromUtf8(name);
    const Rect all{0.0f, 0.0f, size, size};
    m_draw = false;
    const bool works = ImageFile(zip, path, all);
    m_draw = true;
    return works && ImageFile(zip, path, all);
}

// The icon itself: an adaptive icon is masked, anything else covers the square (legacy icons were
// drawn for 48 dp).
bool IconPainter::IconValue(const Apk::ResourceValue& v, float size) {
    const Rect all{0.0f, 0.0f, size, size};
    if (v.value.IsReference()) return v.value.data != 0 && Icon(v.value.data, size);
    if (v.value.IsColor()) return FillColor(all, Argb(v.value.data));
    if (v.value.type != kTypeString) return false;
    const std::wstring path = m_table.String(v.value.data);
    const auto bytes = File(m_apk, path);
    if (!bytes) return false;
    if (!IsBinaryXml(*bytes)) return ImageFile(m_apk, path, all);
    const Element* root = Xml(path);
    if (!root) return false;
    return root->name == L"adaptive-icon" ? Adaptive(*root, all) : DrawElement(*root, all, size / 48.0f);
}

bool IconPainter::DrawResource(std::uint32_t id, Rect r, float dp) {
    if ((id >> 24) == 0) return true;  // @null: nothing to draw
    if (std::uint32_t argb = 0; (id >> 24) == 0x01) return FrameworkColor(id, argb) && FillColor(r, Argb(argb));  // only android:color
    if (m_depth >= kMaxDepth || Late()) return false;
    ++m_depth;
    const bool drawn = FirstThatWorks(Best(id), [&](const Apk::ResourceValue& v) { return DrawValue(v, r, dp); });
    --m_depth;
    return drawn;
}

bool IconPainter::DrawValue(const Apk::ResourceValue& v, Rect r, float dp) {
    if (v.value.IsReference()) return DrawResource(v.value.data, r, dp);
    if (v.value.IsColor()) return FillColor(r, Argb(v.value.data));
    if (v.value.type == kTypeString) return DrawFile(m_table.String(v.value.data), r, dp);
    return v.value.IsNull();
}

// A file of the APK by its content: compiled XML or an image (shrunk APKs drop the extensions).
bool IconPainter::DrawFile(const std::wstring& path, Rect r, float dp) {
    const auto bytes = File(m_apk, path);
    if (!bytes) return false;
    if (!IsBinaryXml(*bytes)) return ImageFile(m_apk, path, r);
    const Element* root = Xml(path);
    return root && DrawElement(*root, r, dp);
}

// What an element holds: its android:drawable, or its first child element.
bool IconPainter::DrawableOrChild(const Element& e, Rect r, float dp) {
    if (const Attribute* a = e.Find(attr::kDrawable, L"drawable")) {
        if (a->value.IsReference()) return DrawResource(a->value.data, r, dp);
        if (a->value.IsColor()) return FillColor(r, Argb(a->value.data));
        return false;
    }
    if (!e.children.empty()) return DrawElement(e.children.front(), r, dp);
    return true;
}

bool IconPainter::DrawElement(const Element& e, Rect r, float dp) {
    if (m_depth >= kMaxDepth || Late()) return false;
    ++m_depth;
    bool drawn = false;
    const std::wstring& name = e.name;
    if (name == L"vector") {
        drawn = Vector(e, r);
    } else if (name == L"adaptive-icon") {
        drawn = Adaptive(e, r);
    } else if (name == L"shape") {
        drawn = Shape(e, r, dp);
    } else if (name == L"inset") {
        drawn = Inset(e, r, dp);
    } else if (name == L"layer-list") {
        drawn = LayerList(e, r, dp);
    } else if (name == L"bitmap" || name == L"nine-patch") {
        drawn = BitmapElement(e, r, dp);
    } else if (name == L"color") {
        D2D1_COLOR_F color{};
        drawn = Color(e.Find(attr::kColor, L"color"), color) && FillColor(r, color);
    } else if (name == L"animated-vector") {
        drawn = DrawableOrChild(e, r, dp);
    } else if (name == L"selector" || name == L"animated-selector" || name == L"level-list" || name == L"transition") {
        const Element* item = Chosen(e);
        drawn = item && DrawableOrChild(*item, r, dp);
    }
    --m_depth;
    return drawn;
}

// The item a list shows for a drawable in no state: the first whose state_* attributes are all false.
const IconPainter::Element* IconPainter::Chosen(const Element& e) {
    for (const Element& item : e.children) {
        if (item.name != L"item") continue;
        const bool matches = std::ranges::none_of(item.attributes, [](const Attribute& a) { return a.name.starts_with(L"state_") && a.value.data != 0; });
        if (matches) return &item;
    }
    return nullptr;
}

// AdaptiveIconDrawable: layers 1.5 times the icon's bounds around their centre (108 dp of which
// 72 show), drawn under the mask scaled to the bounds.
bool IconPainter::Adaptive(const Element& e, Rect r) {
    const float w = r.right - r.left, h = r.bottom - r.top;
    const Rect layer{r.left - w / 4, r.top - h / 4, r.right + w / 4, r.bottom + h / 4};
    const float dp = w * 1.5f / 108.0f;
    const Element* background = nullptr;
    const Element* foreground = nullptr;
    for (const Element& c : e.children) {
        if (c.name == L"background") background = &c;
        else if (c.name == L"foreground") foreground = &c;
    }
    if (!background && !foreground) return false;
    const ComPtr<ID2D1PathGeometry> mask = ParsePath(m_d2d, kIconMask, D2D1_FILL_MODE_WINDING, m_budget);
    if (!mask) return false;
    if (m_draw)
        m_target->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), mask.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                  Matrix::Scale(w / 100.0f, h / 100.0f) * Matrix::Translation(r.left, r.top)),
                            nullptr);
    const bool drawn = (!background || DrawableOrChild(*background, layer, dp)) && (!foreground || DrawableOrChild(*foreground, layer, dp));
    if (m_draw) m_target->PopLayer();
    return drawn;
}

bool IconPainter::Vector(const Element& e, Rect r) {
    const float vw = Number(e.Find(attr::kViewportWidth, L"viewportWidth"), 0.0f);
    const float vh = Number(e.Find(attr::kViewportHeight, L"viewportHeight"), 0.0f);
    if (!(vw > 0.0f && vh > 0.0f && vw < 1e6f && vh < 1e6f)) return false;
    const float alpha = std::clamp(Number(e.Find(attr::kAlpha, L"alpha"), 1.0f), 0.0f, 1.0f);
    D2D1_COLOR_F tint{};
    const Attribute* tinted = e.Find(attr::kTint, L"tint");
    if (tinted && !Color(tinted, tint)) return false;
    const Matrix m = Matrix::Scale((r.right - r.left) / vw, (r.bottom - r.top) / vh) * Matrix::Translation(r.left, r.top);
    const bool layer = m_draw && alpha < 1.0f;
    if (layer)
        m_target->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), alpha),
                            nullptr);
    const bool drawn = Group(e, m, tinted ? &tint : nullptr);
    if (layer) m_target->PopLayer();
    return drawn;
}

// A <group>'s children in order; a <clip-path> clips the siblings after it.
bool IconPainter::Group(const Element& e, const Matrix& m, const D2D1_COLOR_F* tint) {
    int clips = 0;
    bool drawn = true;
    for (const Element& c : e.children) {
        if (c.name == L"group") {
            const float px = Number(c.Find(attr::kPivotX, L"pivotX"), 0.0f), py = Number(c.Find(attr::kPivotY, L"pivotY"), 0.0f);
            const float sx = Number(c.Find(attr::kScaleX, L"scaleX"), 1.0f), sy = Number(c.Find(attr::kScaleY, L"scaleY"), 1.0f);
            const float tx = Number(c.Find(attr::kTranslateX, L"translateX"), 0.0f), ty = Number(c.Find(attr::kTranslateY, L"translateY"), 0.0f);
            const float rotation = Number(c.Find(attr::kRotation, L"rotation"), 0.0f);
            // VectorDrawable's VGroup: to the pivot, scale, rotate, back and translate.
            const Matrix local = Matrix::Translation(-px, -py) * Matrix::Scale(sx, sy) * Matrix::Rotation(rotation) *
                                 Matrix::Translation(tx + px, ty + py);
            drawn = Group(c, local * m, tint);
        } else if (c.name == L"path") {
            drawn = Path(c, m, tint);
        } else if (c.name == L"clip-path") {
            const std::wstring data = Text(c.Find(attr::kPathData, L"pathData"));
            if (data.empty()) break;  // clips everything after it away
            const ComPtr<ID2D1PathGeometry> clip = ParsePath(m_d2d, data, D2D1_FILL_MODE_WINDING, m_budget);
            if (!clip) {
                drawn = false;
            } else {
                if (m_draw) m_target->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, m), nullptr);
                ++clips;
            }
        }
        if (!drawn) break;
    }
    if (m_draw)
        while (clips-- > 0) m_target->PopLayer();
    return drawn;
}

bool IconPainter::Path(const Element& e, const Matrix& m, const D2D1_COLOR_F* tint) {
    if (Late()) return false;
    const std::wstring data = Text(e.Find(attr::kPathData, L"pathData"));
    if (data.empty()) return true;
    Paint fill, stroke;
    if (!PaintOf(e.Find(attr::kFillColor, L"fillColor"), fill) || !PaintOf(e.Find(attr::kStrokeColor, L"strokeColor"), stroke)) return false;
    const float strokeWidth = Number(e.Find(attr::kStrokeWidth, L"strokeWidth"), 0.0f);
    const float fillAlpha = std::clamp(Number(e.Find(attr::kFillAlpha, L"fillAlpha"), 1.0f), 0.0f, 1.0f);
    const float strokeAlpha = std::clamp(Number(e.Find(attr::kStrokeAlpha, L"strokeAlpha"), 1.0f), 0.0f, 1.0f);
    // A trimmed path is only drawn whole or not at all: launcher icons trim to hide a path that an
    // animation shows later.
    if (Number(e.Find(attr::kTrimPathEnd, L"trimPathEnd"), 1.0f) <= Number(e.Find(attr::kTrimPathStart, L"trimPathStart"), 0.0f)) return true;
    // android:tint (SRC_IN): the tint's colour where the path paints.
    if (tint) {
        if (fill.kind != Paint::Kind::None) fill = Paint::Solid(*tint);
        if (stroke.kind != Paint::Kind::None) stroke = Paint::Solid(*tint);
    }
    const bool evenOdd = static_cast<int>(Number(e.Find(attr::kFillType, L"fillType"), 0.0f)) == 1;
    const ComPtr<ID2D1PathGeometry> geometry = ParsePath(m_d2d, data, evenOdd ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING, m_budget);
    if (!geometry) return false;
    if (!Fill(geometry.Get(), m, fill, fillAlpha)) return false;
    if (stroke.kind == Paint::Kind::None || strokeWidth <= 0.0f) return true;
    if (stroke.kind == Paint::Kind::Sweep) return false;
    if (!m_draw) return true;
    static constexpr D2D1_CAP_STYLE kCaps[] = {D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_SQUARE};
    static constexpr D2D1_LINE_JOIN kJoins[] = {D2D1_LINE_JOIN_MITER_OR_BEVEL, D2D1_LINE_JOIN_ROUND, D2D1_LINE_JOIN_BEVEL};
    const int cap = std::clamp(static_cast<int>(Number(e.Find(attr::kStrokeLineCap, L"strokeLineCap"), 0.0f)), 0, 2);
    const int join = std::clamp(static_cast<int>(Number(e.Find(attr::kStrokeLineJoin, L"strokeLineJoin"), 0.0f)), 0, 2);
    const float miter = std::max(1.0f, Number(e.Find(attr::kStrokeMiterLimit, L"strokeMiterLimit"), 4.0f));
    ComPtr<ID2D1StrokeStyle> style;
    const ComPtr<ID2D1Brush> brush = Brush(stroke, strokeAlpha);
    if (!brush || FAILED(m_d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(kCaps[cap], kCaps[cap], D2D1_CAP_STYLE_FLAT, kJoins[join], miter),
                                                  nullptr, 0, style.GetAddressOf())))
        return false;
    m_target->SetTransform(m);
    m_target->DrawGeometry(geometry.Get(), brush.Get(), strokeWidth, style.Get());
    m_target->SetTransform(D2D1::IdentityMatrix());
    return true;
}

// GradientDrawable: a rectangle (corners) or an oval, filled and outlined inside its bounds.
bool IconPainter::Shape(const Element& e, Rect r, float dp) {
    const int type = static_cast<int>(Number(e.Find(attr::kShape, L"shape"), 0.0f));
    if (type != 0 && type != 1) return false;  // lines and rings are not icon backgrounds
    const float w = r.right - r.left, h = r.bottom - r.top;
    Paint fill, stroke;
    float strokeWidth = 0.0f;
    std::array<float, 4> radii{};  // top left, top right, bottom right, bottom left
    for (const Element& c : e.children) {
        if (c.name == L"solid") {
            D2D1_COLOR_F color{};
            if (!Color(c.Find(attr::kColor, L"color"), color)) return false;
            fill = Paint::Solid(color);
        } else if (c.name == L"gradient") {
            if (!ShapeGradient(c, r, dp, fill)) return false;
        } else if (c.name == L"corners") {
            const float all = Dimension(c.Find(attr::kRadius, L"radius"), 0.0f, dp, 0.0f);
            radii = {Dimension(c.Find(attr::kTopLeftRadius, L"topLeftRadius"), 0.0f, dp, all),
                     Dimension(c.Find(attr::kTopRightRadius, L"topRightRadius"), 0.0f, dp, all),
                     Dimension(c.Find(attr::kBottomRightRadius, L"bottomRightRadius"), 0.0f, dp, all),
                     Dimension(c.Find(attr::kBottomLeftRadius, L"bottomLeftRadius"), 0.0f, dp, all)};
        } else if (c.name == L"stroke") {
            D2D1_COLOR_F color{};
            strokeWidth = Dimension(c.Find(attr::kWidth, L"width"), 0.0f, dp, 0.0f);
            if (strokeWidth > 0.0f && !Color(c.Find(attr::kColor, L"color"), color)) return false;
            stroke = Paint::Solid(color);
        }
    }
    auto outline = [&](float inset) -> ComPtr<ID2D1Geometry> {
        const Rect in{r.left + inset, r.top + inset, r.right - inset, r.bottom - inset};
        const float iw = in.right - in.left, ih = in.bottom - in.top;
        if (iw <= 0.0f || ih <= 0.0f) return nullptr;
        ComPtr<ID2D1Geometry> geometry;
        if (type == 1) {
            ComPtr<ID2D1EllipseGeometry> ellipse;
            if (SUCCEEDED(m_d2d->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F((in.left + in.right) / 2, (in.top + in.bottom) / 2), iw / 2, ih / 2),
                                                       ellipse.GetAddressOf())))
                geometry = ellipse;
            return geometry;
        }
        std::array<float, 4> k = radii;
        for (float& radius : k) radius = std::clamp(radius - inset, 0.0f, std::min(iw, ih) / 2);
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(m_d2d->CreatePathGeometry(path.GetAddressOf())) || FAILED(path->Open(sink.GetAddressOf()))) return nullptr;
        auto corner = [&](float x, float y, float radius) {
            if (radius > 0.0f) sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(x, y), D2D1::SizeF(radius, radius), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        };
        sink->BeginFigure(D2D1::Point2F(in.left + k[0], in.top), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(in.right - k[1], in.top));
        corner(in.right, in.top + k[1], k[1]);
        sink->AddLine(D2D1::Point2F(in.right, in.bottom - k[2]));
        corner(in.right - k[2], in.bottom, k[2]);
        sink->AddLine(D2D1::Point2F(in.left + k[3], in.bottom));
        corner(in.left, in.bottom - k[3], k[3]);
        sink->AddLine(D2D1::Point2F(in.left, in.top + k[0]));
        corner(in.left + k[0], in.top, k[0]);
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (FAILED(sink->Close())) return nullptr;
        geometry = path;
        return geometry;
    };
    if (w <= 0.0f || h <= 0.0f) return true;
    if (fill.kind != Paint::Kind::None) {
        const ComPtr<ID2D1Geometry> body = outline(0.0f);
        if (!body || !Fill(body.Get(), Matrix::Identity(), fill, 1.0f)) return false;
    }
    if (strokeWidth > 0.0f && m_draw) {
        const ComPtr<ID2D1Geometry> line = outline(strokeWidth / 2);
        const ComPtr<ID2D1Brush> brush = Brush(stroke, 1.0f);
        if (line && brush) m_target->DrawGeometry(line.Get(), brush.Get(), strokeWidth);
    }
    return true;
}

// A shape's <gradient>: by angle across the bounds, or around a centre given as fractions of them.
bool IconPainter::ShapeGradient(const Element& e, Rect r, float dp, Paint& out) {
    D2D1_COLOR_F start{}, centre{}, end{};
    const Attribute* startColor = e.Find(attr::kStartColor, L"startColor");
    const Attribute* centreColor = e.Find(attr::kCenterColor, L"centerColor");
    const Attribute* endColor = e.Find(attr::kEndColor, L"endColor");
    if ((startColor && !Color(startColor, start)) || (centreColor && !Color(centreColor, centre)) || (endColor && !Color(endColor, end))) return false;
    const float w = r.right - r.left, h = r.bottom - r.top;
    const float cx = Number(e.Find(attr::kCenterX, L"centerX"), 0.5f), cy = Number(e.Find(attr::kCenterY, L"centerY"), 0.5f);
    out = {};
    out.stops.push_back({0.0f, start});
    if (centreColor) out.stops.push_back({std::clamp(cx != 0.5f ? cx : cy, 0.0f, 1.0f), centre});
    out.stops.push_back({1.0f, end});
    const int type = static_cast<int>(Number(e.Find(attr::kType, L"type"), 0.0f));
    out.start = D2D1::Point2F(r.left + w * cx, r.top + h * cy);
    if (type == 0) {
        const float angle = Number(e.Find(attr::kAngle, L"angle"), 0.0f) * std::numbers::pi_v<float> / 180.0f;
        const float dx = std::cos(angle), dy = -std::sin(angle), half = (std::fabs(w * dx) + std::fabs(h * dy)) / 2;
        const D2D1_POINT_2F middle = D2D1::Point2F((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        out.kind = Paint::Kind::Linear;
        out.start = D2D1::Point2F(middle.x - dx * half, middle.y - dy * half);
        out.end = D2D1::Point2F(middle.x + dx * half, middle.y + dy * half);
        return true;
    }
    if (type == 1) {
        const Attribute* radius = e.Find(attr::kGradientRadius, L"gradientRadius");
        if (!radius) return false;
        out.kind = Paint::Kind::Radial;
        out.radius = radius->value.type == kTypeFraction ? radius->value.Number() * std::min(w, h) : Dimension(radius, 0.0f, dp, 0.0f);
        return out.radius > 0.0f;
    }
    if (type == 2) {
        out.kind = Paint::Kind::Sweep;
        return true;
    }
    return false;
}

bool IconPainter::Inset(const Element& e, Rect r, float dp) {
    const float w = r.right - r.left, h = r.bottom - r.top;
    const Attribute* all = e.Find(attr::kInset, L"inset");
    auto side = [&](std::uint32_t id, std::wstring_view name, float base) {
        const Attribute* a = e.Find(id, name);
        return Dimension(a ? a : all, base, dp, 0.0f);
    };
    const Rect in{r.left + side(attr::kInsetLeft, L"insetLeft", w), r.top + side(attr::kInsetTop, L"insetTop", h),
                  r.right - side(attr::kInsetRight, L"insetRight", w), r.bottom - side(attr::kInsetBottom, L"insetBottom", h)};
    if (in.right <= in.left || in.bottom <= in.top) return true;
    return DrawableOrChild(e, in, dp);
}

// LayerDrawable: each item in the bounds less its offsets, sized and placed by its gravity.
bool IconPainter::LayerList(const Element& e, Rect r, float dp) {
    for (const Element& item : e.children) {
        if (item.name != L"item") continue;
        const Rect in{r.left + Dimension(item.Find(attr::kLeft, L"left"), 0.0f, dp, 0.0f), r.top + Dimension(item.Find(attr::kTop, L"top"), 0.0f, dp, 0.0f),
                      r.right - Dimension(item.Find(attr::kRight, L"right"), 0.0f, dp, 0.0f),
                      r.bottom - Dimension(item.Find(attr::kBottom, L"bottom"), 0.0f, dp, 0.0f)};
        const float width = Dimension(item.Find(attr::kWidth, L"width"), 0.0f, dp, -1.0f);
        const float height = Dimension(item.Find(attr::kHeight, L"height"), 0.0f, dp, -1.0f);
        int gravity = static_cast<int>(Number(item.Find(attr::kGravity, L"gravity"), 0.0f));
        if (!(gravity & kFillHorizontal)) gravity |= width < 0 ? kFillHorizontal : kLeft;
        if (!(gravity & kFillVertical)) gravity |= height < 0 ? kFillVertical : kTop;
        D2D1_SIZE_F intrinsic{-1.0f, -1.0f};
        if (width < 0 || height < 0) {
            if (const Attribute* a = item.Find(attr::kDrawable, L"drawable"); a && a->value.IsReference()) intrinsic = IntrinsicResource(a->value.data, dp, 0);
            else if (!item.children.empty()) intrinsic = IntrinsicOf(item.children.front(), dp, 0);
        }
        if (width < 0 && intrinsic.width < 0) gravity |= kFillHorizontal;
        if (height < 0 && intrinsic.height < 0) gravity |= kFillVertical;
        const Rect placed = Place(gravity, width >= 0 ? width : intrinsic.width, height >= 0 ? height : intrinsic.height, in);
        if (placed.right <= placed.left || placed.bottom <= placed.top) continue;
        if (!DrawableOrChild(item, placed, dp)) return false;
    }
    return true;
}

bool IconPainter::BitmapElement(const Element& e, Rect r, float dp) {
    const Attribute* src = e.Find(attr::kSrc, L"src");
    if (!src || !src->value.IsReference()) return false;
    const int gravity = static_cast<int>(Number(e.Find(attr::kGravity, L"gravity"), static_cast<float>(kFillHorizontal | kFillVertical)));
    if ((gravity & (kFillHorizontal | kFillVertical)) == (kFillHorizontal | kFillVertical)) return DrawResource(src->value.data, r, dp);
    const D2D1_SIZE_F size = IntrinsicResource(src->value.data, dp, 0);
    if (size.width <= 0 || size.height <= 0) return DrawResource(src->value.data, r, dp);
    return DrawResource(src->value.data, Place(gravity, size.width, size.height, r), dp);
}

bool IconPainter::ImageFile(const Apk::Zip& zip, const std::wstring& path, Rect r) {
    if (Late()) return false;
    const auto bytes = File(zip, path);
    if (!bytes || bytes->empty() || bytes->size() > kMaxFile) return false;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT width = 0, height = 0;
    if (FAILED(m_wic->CreateStream(stream.GetAddressOf())) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes->data()), static_cast<DWORD>(bytes->size()))) ||
        FAILED(m_wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf())) ||
        FAILED(decoder->GetFrame(0, frame.GetAddressOf())) || FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0 ||
        width > 8192 || height > 8192)
        return false;
    if (!m_draw) return true;
    const float rw = r.right - r.left, rh = r.bottom - r.top;
    if (rw < 0.5f || rh < 0.5f) return true;
    // Converted first, then scaled: premultiplied pixels scale without dark fringes.
    const UINT tw = static_cast<UINT>(std::clamp(std::lround(rw), 1L, 8192L)), th = static_cast<UINT>(std::clamp(std::lround(rh), 1L, 8192L));
    ComPtr<IWICFormatConverter> converter;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(m_wic->CreateFormatConverter(converter.GetAddressOf())) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    IWICBitmapSource* source = converter.Get();
    if (tw != width || th != height) {
        if (FAILED(m_wic->CreateBitmapScaler(scaler.GetAddressOf())) ||
            FAILED(scaler->Initialize(converter.Get(), tw, th, WICBitmapInterpolationModeHighQualityCubic)))
            return false;
        source = scaler.Get();
    }
    if (FAILED(m_target->CreateBitmapFromWicBitmap(source, nullptr, bitmap.GetAddressOf()))) return false;
    m_target->DrawBitmap(bitmap.Get(), r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    return true;
}

bool IconPainter::FillColor(Rect r, const D2D1_COLOR_F& color) {
    if (!m_draw) return true;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(m_target->CreateSolidColorBrush(color, brush.GetAddressOf()))) return false;
    m_target->FillRectangle(r, brush.Get());
    return true;
}

bool IconPainter::Fill(ID2D1Geometry* geometry, const Matrix& m, const Paint& paint, float opacity) {
    if (paint.kind == Paint::Kind::None || !m_draw) return true;
    if (paint.kind == Paint::Kind::Sweep) {
        FillSweep(geometry, m, paint, opacity);
        return true;
    }
    const ComPtr<ID2D1Brush> brush = Brush(paint, opacity);
    if (!brush) return false;
    m_target->SetTransform(m);
    m_target->FillGeometry(geometry, brush.Get());
    m_target->SetTransform(D2D1::IdentityMatrix());
    return true;
}

// Direct2D has no sweep gradient: thin wedges around the centre, clipped to the geometry.
void IconPainter::FillSweep(ID2D1Geometry* geometry, const Matrix& m, const Paint& paint, float opacity) {
    D2D1_RECT_F bounds{};
    ComPtr<ID2D1SolidColorBrush> brush;
    if (paint.stops.empty() || FAILED(geometry->GetBounds(nullptr, &bounds)) ||
        FAILED(m_target->CreateSolidColorBrush(paint.stops.front().color, brush.GetAddressOf())))
        return;
    const D2D1_POINT_2F c = paint.start;
    float radius = 1.0f;
    for (const D2D1_POINT_2F corner : {D2D1::Point2F(bounds.left, bounds.top), D2D1::Point2F(bounds.right, bounds.top),
                                       D2D1::Point2F(bounds.left, bounds.bottom), D2D1::Point2F(bounds.right, bounds.bottom)})
        radius = std::max(radius, std::hypot(corner.x - c.x, corner.y - c.y) + 1.0f);
    m_target->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), geometry, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, m, opacity), nullptr);
    m_target->SetTransform(m);
    m_target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    constexpr int kSteps = 360;
    constexpr float kTurn = 2.0f * std::numbers::pi_v<float>;
    for (int i = 0; i < kSteps; ++i) {
        const float a0 = kTurn * static_cast<float>(i) / kSteps, a1 = kTurn * (static_cast<float>(i) + 1.5f) / kSteps;
        ComPtr<ID2D1PathGeometry> wedge;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(m_d2d->CreatePathGeometry(wedge.GetAddressOf())) || FAILED(wedge->Open(sink.GetAddressOf()))) break;
        sink->BeginFigure(c, D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(c.x + radius * std::cos(a0), c.y + radius * std::sin(a0)));
        sink->AddLine(D2D1::Point2F(c.x + radius * std::cos(a1), c.y + radius * std::sin(a1)));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (FAILED(sink->Close())) break;
        brush->SetColor(StopColor(paint.stops, (static_cast<float>(i) + 0.5f) / kSteps));
        m_target->FillGeometry(wedge.Get(), brush.Get());
    }
    m_target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    m_target->SetTransform(D2D1::IdentityMatrix());
    m_target->PopLayer();
}

ComPtr<ID2D1Brush> IconPainter::Brush(const Paint& paint, float opacity) {
    ComPtr<ID2D1Brush> brush;
    if (paint.kind == Paint::Kind::Solid) {
        ComPtr<ID2D1SolidColorBrush> solid;
        if (SUCCEEDED(m_target->CreateSolidColorBrush(paint.color, D2D1::BrushProperties(opacity), solid.GetAddressOf()))) brush = solid;
        return brush;
    }
    ComPtr<ID2D1GradientStopCollection> stops;
    if (paint.stops.empty() || FAILED(m_target->CreateGradientStopCollection(paint.stops.data(), static_cast<UINT32>(paint.stops.size()), D2D1_GAMMA_2_2,
                                                                             paint.extend, stops.GetAddressOf())))
        return brush;
    if (paint.kind == Paint::Kind::Linear) {
        ComPtr<ID2D1LinearGradientBrush> linear;
        if (SUCCEEDED(m_target->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(paint.start, paint.end), D2D1::BrushProperties(opacity),
                                                          stops.Get(), linear.GetAddressOf())))
            brush = linear;
    } else if (paint.kind == Paint::Kind::Radial) {
        ComPtr<ID2D1RadialGradientBrush> radial;
        if (SUCCEEDED(m_target->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(paint.start, D2D1::Point2F(), paint.radius, paint.radius),
                                                          D2D1::BrushProperties(opacity), stops.Get(), radial.GetAddressOf())))
            brush = radial;
    }
    return brush;
}

bool IconPainter::Color(const Attribute* a, D2D1_COLOR_F& out, int depth) {
    return a && Color(a->value, a->text, out, depth);
}

// A colour value, a colour resource, or a colour list (<selector>) resource's colour for no state.
// Theme attributes (?attr/...) need a theme: not here.
bool IconPainter::Color(const Value& v, const std::wstring& text, D2D1_COLOR_F& out, int depth) {
    if (depth > 8 || Late()) return false;
    if (v.IsColor()) {
        out = Argb(v.data);
        return true;
    }
    if (v.IsReference()) {
        if (std::uint32_t argb = 0; (v.data >> 24) == 0x01) {
            if (!FrameworkColor(v.data, argb)) return false;
            out = Argb(argb);
            return true;
        }
        for (const Apk::ResourceValue& c : Best(v.data)) {
            if (c.value.type == kTypeString) {
                const Element* root = Xml(m_table.String(c.value.data));
                if (root && root->name == L"selector" && ColorList(*root, out, depth + 1)) return true;
            } else if (Color(c.value, {}, out, depth + 1)) {
                return true;
            }
        }
        return false;
    }
    return HexColor(text, out);
}

bool IconPainter::ColorList(const Element& e, D2D1_COLOR_F& out, int depth) {
    const Element* item = Chosen(e);
    if (!item || !Color(item->Find(attr::kColor, L"color"), out, depth)) return false;
    const Attribute* alpha = item->Find(attr::kAlpha, L"alpha");
    if (!alpha)
        for (const Attribute& a : item->attributes)
            if (a.name == L"alpha") alpha = &a;  // app:alpha (AndroidX)
    if (alpha) out.a *= std::clamp(Number(alpha, 1.0f), 0.0f, 1.0f);
    return true;
}

// A vector path's colour: a colour, a colour list, or a <gradient> (aapt makes an inline
// <aapt:attr> gradient a resource of its own).
bool IconPainter::PaintOf(const Attribute* a, Paint& out) {
    out = {};
    if (!a) return true;
    if (a->value.IsReference() && (a->value.data >> 24) != 0x01) {
        if ((a->value.data >> 24) == 0) return true;  // @null
        for (const Apk::ResourceValue& c : Best(a->value.data)) {
            D2D1_COLOR_F color{};
            if (c.value.type == kTypeString) {
                const Element* root = Xml(m_table.String(c.value.data));
                if (!root) continue;
                if (root->name == L"gradient" && Gradient(*root, out, 1)) return true;
                if (root->name == L"selector" && ColorList(*root, color, 1)) {
                    out = Paint::Solid(color);
                    return true;
                }
            } else if (Color(c.value, {}, color, 1)) {
                out = Paint::Solid(color);
                return true;
            }
        }
        return false;
    }
    D2D1_COLOR_F color{};
    if (!Color(a, color)) return false;
    out = Paint::Solid(color);
    return true;
}

// GradientColor: in the path's coordinates, with <item> stops or start, centre and end colours.
bool IconPainter::Gradient(const Element& e, Paint& out, int depth) {
    out = {};
    for (const Element& item : e.children) {
        if (item.name != L"item") continue;
        D2D1_COLOR_F color{};
        if (!Color(item.Find(attr::kColor, L"color"), color, depth + 1)) return false;
        out.stops.push_back({std::clamp(Number(item.Find(attr::kOffset, L"offset"), 0.0f), 0.0f, 1.0f), color});
    }
    if (out.stops.empty()) {
        D2D1_COLOR_F start{}, centre{}, end{};
        const Attribute* centreColor = e.Find(attr::kCenterColor, L"centerColor");
        if (!Color(e.Find(attr::kStartColor, L"startColor"), start, depth + 1) || !Color(e.Find(attr::kEndColor, L"endColor"), end, depth + 1) ||
            (centreColor && !Color(centreColor, centre, depth + 1)))
            return false;
        out.stops.push_back({0.0f, start});
        if (centreColor) out.stops.push_back({0.5f, centre});
        out.stops.push_back({1.0f, end});
    }
    std::ranges::stable_sort(out.stops, {}, &D2D1_GRADIENT_STOP::position);
    static constexpr D2D1_EXTEND_MODE kModes[] = {D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_MIRROR};
    out.extend = kModes[std::clamp(static_cast<int>(Number(e.Find(attr::kTileMode, L"tileMode"), 0.0f)), 0, 2)];
    const int type = static_cast<int>(Number(e.Find(attr::kType, L"type"), 0.0f));
    if (type == 0) {
        out.kind = Paint::Kind::Linear;
        out.start = D2D1::Point2F(Number(e.Find(attr::kStartX, L"startX"), 0.0f), Number(e.Find(attr::kStartY, L"startY"), 0.0f));
        out.end = D2D1::Point2F(Number(e.Find(attr::kEndX, L"endX"), 0.0f), Number(e.Find(attr::kEndY, L"endY"), 0.0f));
        return true;
    }
    out.start = D2D1::Point2F(Number(e.Find(attr::kCenterX, L"centerX"), 0.0f), Number(e.Find(attr::kCenterY, L"centerY"), 0.0f));
    if (type == 1) {
        out.kind = Paint::Kind::Radial;
        out.radius = Number(e.Find(attr::kGradientRadius, L"gradientRadius"), 0.0f);
        return out.radius > 0.0f;
    }
    out.kind = Paint::Kind::Sweep;
    return type == 2;
}

// A string attribute: its text, or the string resource it points to (path data kept in strings).
std::wstring IconPainter::Text(const Attribute* a) {
    if (!a) return {};
    if (!a->value.IsReference()) return a->text;
    for (const Apk::ResourceValue& c : Best(a->value.data))
        if (c.value.type == kTypeString) return m_table.String(c.value.data);
    return {};
}

float IconPainter::Dimension(const Attribute* a, float base, float dp, float fallback) {
    return a ? Dimension(a->value, base, dp, fallback, 0) : fallback;
}

// Pixels of a dimension (px counts as dp: an icon has no screen density), a fraction of `base`,
// or a plain number in dp.
float IconPainter::Dimension(const Value& v, float base, float dp, float fallback, int depth) {
    static constexpr float kUnits[] = {1.0f, 1.0f, 1.0f, 160.0f / 72.0f, 160.0f, 160.0f / 25.4f};
    if (v.type == kTypeDimension) return v.Number() * (v.Unit() < 6 ? kUnits[v.Unit()] : 1.0f) * dp;
    if (v.type == kTypeFraction) return v.Number() * base;
    if (v.type == kTypeFloat || v.IsInteger()) return v.Number() * dp;
    if (v.IsReference() && depth < 8)
        if (const std::vector<Apk::ResourceValue> values = Best(v.data); !values.empty()) return Dimension(values.front().value, base, dp, fallback, depth + 1);
    return fallback;
}

float IconPainter::Number(const Attribute* a, float fallback) { return a ? Number(a->value, fallback, 0) : fallback; }

float IconPainter::Number(const Value& v, float fallback, int depth) {
    if (v.type == kTypeFloat || v.type == kTypeDimension || v.type == kTypeFraction || v.IsInteger()) {
        const float n = v.Number();
        return std::isfinite(n) ? n : fallback;
    }
    if (v.IsReference() && depth < 8)
        if (const std::vector<Apk::ResourceValue> values = Best(v.data); !values.empty()) return Number(values.front().value, fallback, depth + 1);
    return fallback;
}

// A drawable's own size in pixels, -1 where it has none (it then fills).
D2D1_SIZE_F IconPainter::IntrinsicOf(const Element& e, float dp, int depth) {
    constexpr D2D1_SIZE_F kNoSize{-1.0f, -1.0f};
    if (depth > 8) return kNoSize;
    if (e.name == L"vector") return {Dimension(e.Find(attr::kWidth, L"width"), 0.0f, dp, -1.0f), Dimension(e.Find(attr::kHeight, L"height"), 0.0f, dp, -1.0f)};
    if (e.name == L"shape") {
        for (const Element& c : e.children)
            if (c.name == L"size") return {Dimension(c.Find(attr::kWidth, L"width"), 0.0f, dp, -1.0f), Dimension(c.Find(attr::kHeight, L"height"), 0.0f, dp, -1.0f)};
        return kNoSize;
    }
    if (e.name == L"bitmap" || e.name == L"nine-patch") {
        const Attribute* src = e.Find(attr::kSrc, L"src");
        return src && src->value.IsReference() ? IntrinsicResource(src->value.data, dp, depth + 1) : kNoSize;
    }
    return kNoSize;
}

D2D1_SIZE_F IconPainter::IntrinsicResource(std::uint32_t id, float dp, int depth) {
    constexpr D2D1_SIZE_F kNoSize{-1.0f, -1.0f};
    const std::vector<Apk::ResourceValue> values = Best(id);
    if (depth > 8 || values.empty()) return kNoSize;
    const Apk::ResourceValue& v = values.front();
    if (v.value.IsReference()) return IntrinsicResource(v.value.data, dp, depth + 1);
    if (v.value.type != kTypeString) return kNoSize;
    const std::wstring path = m_table.String(v.value.data);
    const auto bytes = File(m_apk, path);
    if (!bytes) return kNoSize;
    if (IsBinaryXml(*bytes)) {
        const Element* root = Xml(path);
        return root ? IntrinsicOf(*root, dp, depth + 1) : kNoSize;
    }
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT width = 0, height = 0;
    if (FAILED(m_wic->CreateStream(stream.GetAddressOf())) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes->data()), static_cast<DWORD>(bytes->size()))) ||
        FAILED(m_wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf())) ||
        FAILED(decoder->GetFrame(0, frame.GetAddressOf())) || FAILED(frame->GetSize(&width, &height)))
        return kNoSize;
    // A bitmap's dp: its pixels at its folder's density (mdpi without one).
    const std::uint16_t density = v.config.density;
    const float scale = density == 0 || density >= ResourceConfig::kAnyDensity ? 1.0f : 160.0f / density;
    return {static_cast<float>(width) * scale * dp, static_cast<float>(height) * scale * dp};
}

}  // namespace WN::Thumbnail
