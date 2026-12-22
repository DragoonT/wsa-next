// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android drawables drawn with Direct2D, as WSA shows an app's icon: an adaptive icon's layers
// (108 dp, the middle 72 dp seen) under AOSP's default config_icon_mask - the square with corners
// of 8/100 that WsaClient's Start menu icons have - and any other drawable over the whole square.
//
// Read: <adaptive-icon>, <vector> (groups, clip paths, solid and gradient fills, strokes), <shape>
// (rectangle, oval, solid, gradient, corners, stroke), <inset>, <layer-list>, <bitmap>,
// <nine-patch>, <color>, <selector>, <level-list>, <transition>, <animated-vector>,
// <animated-selector>; PNG, WebP, JPEG through WIC (WebP needs Microsoft's WebP Image Extensions).
// Every value is tried dry first (resolved, parsed, decoded, nothing drawn): one Android cannot be
// read here - a theme attribute, a ripple - moves on to the resource's next configuration, the
// next density's bitmap, and never leaves half a picture.
#pragma once
#include "apk/BinaryXml.h"
#include "apk/Resources.h"
#include "apk/Zip.h"
#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace WN::Thumbnail {

class IconPainter {
public:
    IconPainter(const Apk::Zip& apk, const Apk::ResourceTable& table, ID2D1Factory* d2d, IWICImagingFactory* wic, ID2D1RenderTarget* target);

    // The icon resource (android:icon) over the target's `size` square. False: nothing drawn.
    bool Icon(std::uint32_t id, float size);
    // An image file of `zip` over the whole square (an .xapk's icon.png). False: nothing drawn.
    bool Image(const Apk::Zip& zip, std::string_view name, float size);

private:
    struct Paint;
    using Rect = D2D1_RECT_F;
    using Matrix = D2D1::Matrix3x2F;
    using Element = Apk::Binary::XmlElement;
    using Attribute = Apk::Binary::XmlAttribute;
    using Value = Apk::Binary::Value;

    template <class Draw>
    bool FirstThatWorks(const std::vector<Apk::ResourceValue>& values, Draw&& draw);
    [[nodiscard]] std::vector<Apk::ResourceValue> Best(std::uint32_t id) const;
    const Element* Xml(const std::wstring& path);
    std::shared_ptr<const std::vector<std::uint8_t>> File(const Apk::Zip& zip, const std::wstring& path);

    bool IconValue(const Apk::ResourceValue& v, float size);
    bool DrawResource(std::uint32_t id, Rect r, float dp);
    bool DrawValue(const Apk::ResourceValue& v, Rect r, float dp);
    bool DrawFile(const std::wstring& path, Rect r, float dp);
    bool DrawableOrChild(const Element& e, Rect r, float dp);
    bool DrawElement(const Element& e, Rect r, float dp);
    bool Adaptive(const Element& e, Rect r);
    bool Vector(const Element& e, Rect r);
    bool Group(const Element& e, const Matrix& m, const D2D1_COLOR_F* tint);
    bool Path(const Element& e, const Matrix& m, const D2D1_COLOR_F* tint);
    bool Shape(const Element& e, Rect r, float dp);
    bool ShapeGradient(const Element& e, Rect r, float dp, Paint& out);
    bool Inset(const Element& e, Rect r, float dp);
    bool LayerList(const Element& e, Rect r, float dp);
    bool BitmapElement(const Element& e, Rect r, float dp);
    bool ImageFile(const Apk::Zip& zip, const std::wstring& path, Rect r);
    bool FillColor(Rect r, const D2D1_COLOR_F& color);
    bool Fill(ID2D1Geometry* geometry, const Matrix& m, const Paint& paint, float opacity);
    void FillSweep(ID2D1Geometry* geometry, const Matrix& m, const Paint& paint, float opacity);
    Microsoft::WRL::ComPtr<ID2D1Brush> Brush(const Paint& paint, float opacity);

    bool Color(const Attribute* a, D2D1_COLOR_F& out, int depth = 0);
    bool Color(const Value& v, const std::wstring& text, D2D1_COLOR_F& out, int depth);
    bool PaintOf(const Attribute* a, Paint& out);
    bool ColorList(const Element& e, D2D1_COLOR_F& out, int depth);
    bool Gradient(const Element& e, Paint& out, int depth);
    std::wstring Text(const Attribute* a);
    float Dimension(const Attribute* a, float base, float dp, float fallback);
    float Dimension(const Value& v, float base, float dp, float fallback, int depth);
    float Number(const Attribute* a, float fallback);
    float Number(const Value& v, float fallback, int depth);
    D2D1_SIZE_F IntrinsicOf(const Element& e, float dp, int depth);
    D2D1_SIZE_F IntrinsicResource(std::uint32_t id, float dp, int depth);
    static const Element* Chosen(const Element& e);

    const Apk::Zip& m_apk;
    const Apk::ResourceTable& m_table;
    ID2D1Factory* m_d2d;
    IWICImagingFactory* m_wic;
    ID2D1RenderTarget* m_target;
    bool m_draw = true;         // false: the dry run
    int m_depth = 0;            // references followed now
    // The file is anyone's, and a drawable may show another one many times, which shows another one
    // many times: a few kilobytes can ask for more drawing than a PC does in a year. Past this time
    // nothing more is drawn and the icon fails.
    [[nodiscard]] bool Late() const { return GetTickCount64() > m_deadline; }

    ULONGLONG m_deadline;
    std::size_t m_budget;       // path commands left
    std::size_t m_elements;     // XML elements left to parse
    std::size_t m_cached = 0;   // bytes of files kept
    std::map<std::wstring, std::unique_ptr<Element>> m_xml;
    std::map<std::wstring, std::shared_ptr<const std::vector<std::uint8_t>>> m_files;
};

}  // namespace WN::Thumbnail
