// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "thumbnail/PathData.h"
#include <charconv>
#include <cmath>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace WN::Thumbnail {
namespace {

bool IsCommand(char c) {
    switch (c) {
    case 'M': case 'm': case 'L': case 'l': case 'H': case 'h': case 'V': case 'v': case 'C': case 'c':
    case 'S': case 's': case 'Q': case 'q': case 'T': case 't': case 'A': case 'a': case 'Z': case 'z':
        return true;
    default:
        return false;
    }
}

std::size_t Arguments(char c) {
    switch (c) {
    case 'M': case 'm': case 'L': case 'l': case 'T': case 't': return 2;
    case 'H': case 'h': case 'V': case 'v': return 1;
    case 'C': case 'c': return 6;
    case 'S': case 's': case 'Q': case 'q': return 4;
    case 'A': case 'a': return 7;
    default: return 0;
    }
}

// The numbers of one command, split as PathParser does: at spaces and commas, at a '-' that does
// not follow an exponent, and at a second '.' ("1.5.5" is 1.5 and .5).
bool Numbers(std::string_view text, std::vector<float>& out) {
    out.clear();
    std::size_t p = 0;
    while (p < text.size()) {
        const char c = text[p];
        if (c == ' ' || c == ',' || c == '\t' || c == '\r' || c == '\n') {
            ++p;
            continue;
        }
        std::size_t end = p;
        bool dot = false, exponent = false;
        for (; end < text.size(); ++end) {
            const char d = text[end];
            const bool afterExponent = exponent;
            exponent = false;
            if (d == ' ' || d == ',' || d == '\t' || d == '\r' || d == '\n') break;
            if ((d == '-' || d == '+') && end != p && !afterExponent) break;
            if (d == '.') {
                if (dot) break;
                dot = true;
            } else if (d == 'e' || d == 'E') {
                exponent = true;
            }
        }
        std::size_t from = p;
        if (text[from] == '+') ++from;
        float value = 0.0f;
        const auto [last, error] = std::from_chars(text.data() + from, text.data() + end, value);
        if (error != std::errc() || last != text.data() + end || !std::isfinite(value)) return false;
        out.push_back(value);
        p = end;
    }
    return true;
}

class Builder {
public:
    explicit Builder(ID2D1GeometrySink* sink) : m_sink(sink) {}

    void MoveTo(float x, float y) {
        EndOpen();
        m_x = m_startX = x;
        m_y = m_startY = y;
    }
    void LineTo(float x, float y) {
        Begin();
        m_sink->AddLine({x, y});
        m_x = x;
        m_y = y;
    }
    void CubicTo(float x1, float y1, float x2, float y2, float x, float y) {
        Begin();
        m_sink->AddBezier({{x1, y1}, {x2, y2}, {x, y}});
        m_x = x;
        m_y = y;
    }
    void QuadTo(float x1, float y1, float x, float y) {
        Begin();
        m_sink->AddQuadraticBezier({{x1, y1}, {x, y}});
        m_x = x;
        m_y = y;
    }
    // SVG's endpoint arc; radii too small for the endpoints grow as SVG says (F.6.6).
    void ArcTo(float rx, float ry, float angle, bool large, bool sweep, float x, float y) {
        if (x == m_x && y == m_y) return;
        rx = std::fabs(rx);
        ry = std::fabs(ry);
        if (rx == 0.0f || ry == 0.0f) return LineTo(x, y);
        const double phi = angle * 3.14159265358979323846 / 180.0, cosPhi = std::cos(phi), sinPhi = std::sin(phi);
        const double dx = (m_x - x) / 2.0, dy = (m_y - y) / 2.0;
        const double x1 = cosPhi * dx + sinPhi * dy, y1 = -sinPhi * dx + cosPhi * dy;
        const double lambda = x1 * x1 / (static_cast<double>(rx) * rx) + y1 * y1 / (static_cast<double>(ry) * ry);
        if (lambda > 1.0) {
            const double grow = std::sqrt(lambda) * 1.000001;
            rx = static_cast<float>(rx * grow);
            ry = static_cast<float>(ry * grow);
        }
        Begin();
        m_sink->AddArc({{x, y}, {rx, ry}, angle, sweep ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                        large ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
        m_x = x;
        m_y = y;
    }
    void Close() {
        if (m_open) {
            m_sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            m_open = false;
        }
        m_x = m_startX;
        m_y = m_startY;
    }
    void EndOpen() {
        if (m_open) m_sink->EndFigure(D2D1_FIGURE_END_OPEN);
        m_open = false;
    }

    float m_x = 0.0f, m_y = 0.0f;

private:
    void Begin() {
        if (m_open) return;
        m_sink->BeginFigure({m_x, m_y}, D2D1_FIGURE_BEGIN_FILLED);
        m_open = true;
    }

    ID2D1GeometrySink* m_sink;
    float m_startX = 0.0f, m_startY = 0.0f;
    bool m_open = false;
};

}  // namespace

ComPtr<ID2D1PathGeometry> ParsePath(ID2D1Factory* factory, std::wstring_view data, D2D1_FILL_MODE fill, std::size_t& budget) {
    if (data.size() > (4u << 20)) return nullptr;
    std::string text(data.size(), ' ');
    for (std::size_t i = 0; i < data.size(); ++i) {
        if (data[i] > 0x7E) return nullptr;
        text[i] = static_cast<char>(data[i]);
    }
    ComPtr<ID2D1PathGeometry> geometry;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(factory->CreatePathGeometry(geometry.GetAddressOf())) || FAILED(geometry->Open(sink.GetAddressOf()))) return nullptr;
    sink->SetFillMode(fill);
    Builder path(sink.Get());
    std::vector<float> n;
    char previous = 0;
    float controlX = 0.0f, controlY = 0.0f;  // the last control point, for S and T
    std::size_t p = 0;
    while (p < text.size() && !IsCommand(text[p])) {
        if (text[p] != ' ' && text[p] != ',' && text[p] != '\t' && text[p] != '\r' && text[p] != '\n') return nullptr;
        ++p;
    }
    while (p < text.size()) {
        char command = text[p];
        std::size_t end = p + 1;
        while (end < text.size() && !IsCommand(text[end])) ++end;
        if (!Numbers(std::string_view(text).substr(p + 1, end - p - 1), n)) return nullptr;
        p = end;
        const std::size_t count = Arguments(command);
        if (count == 0) {
            if (!n.empty()) return nullptr;
            if (budget == 0) return nullptr;
            --budget;
            path.Close();
            previous = command;
            continue;
        }
        if (n.empty() || n.size() % count) return nullptr;
        for (std::size_t k = 0; k < n.size(); k += count) {
            if (budget == 0) return nullptr;
            --budget;
            const float* a = &n[k];
            const bool relative = command >= 'a';
            const float ox = relative ? path.m_x : 0.0f, oy = relative ? path.m_y : 0.0f;
            switch (command) {
            case 'M': case 'm':
                path.MoveTo(ox + a[0], oy + a[1]);
                command = relative ? 'l' : 'L';  // more pairs are lines
                break;
            case 'L': case 'l': path.LineTo(ox + a[0], oy + a[1]); break;
            case 'H': case 'h': path.LineTo(ox + a[0], path.m_y); break;
            case 'V': case 'v': path.LineTo(path.m_x, oy + a[0]); break;
            case 'C': case 'c':
                path.CubicTo(ox + a[0], oy + a[1], ox + a[2], oy + a[3], ox + a[4], oy + a[5]);
                controlX = ox + a[2];
                controlY = oy + a[3];
                break;
            case 'S': case 's': {
                const bool smooth = previous == 'C' || previous == 'c' || previous == 'S' || previous == 's';
                const float x1 = smooth ? 2 * path.m_x - controlX : path.m_x, y1 = smooth ? 2 * path.m_y - controlY : path.m_y;
                path.CubicTo(x1, y1, ox + a[0], oy + a[1], ox + a[2], oy + a[3]);
                controlX = ox + a[0];
                controlY = oy + a[1];
                break;
            }
            case 'Q': case 'q':
                path.QuadTo(ox + a[0], oy + a[1], ox + a[2], oy + a[3]);
                controlX = ox + a[0];
                controlY = oy + a[1];
                break;
            case 'T': case 't': {
                const bool smooth = previous == 'Q' || previous == 'q' || previous == 'T' || previous == 't';
                const float x1 = smooth ? 2 * path.m_x - controlX : path.m_x, y1 = smooth ? 2 * path.m_y - controlY : path.m_y;
                path.QuadTo(x1, y1, ox + a[0], oy + a[1]);
                controlX = x1;
                controlY = y1;
                break;
            }
            case 'A': case 'a':
                path.ArcTo(a[0], a[1], a[2], a[3] != 0.0f, a[4] != 0.0f, ox + a[5], oy + a[6]);
                break;
            default:
                return nullptr;
            }
            previous = command;
        }
    }
    path.EndOpen();
    if (FAILED(sink->Close())) return nullptr;
    return geometry;
}

}  // namespace WN::Thumbnail
