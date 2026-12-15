// WSA-Next © 2026 Marek Wesołowski - wesmar
// The manifest's few attributes WSA-Next needs, read from Android's binary XML (apk/BinaryXml.h).
#include "apk/AppManifest.h"
#include "apk/BinaryXml.h"
#include "apk/Resources.h"
#include "resources/resource.h"
#include "support/Text.h"
#include <algorithm>
#include <vector>

namespace WN::Apk {

using namespace Binary;

namespace {

constexpr std::uint32_t kAttrLabel = 0x01010001, kAttrIcon = 0x01010002, kAttrVersionCode = 0x0101021b, kAttrVersionName = 0x0101021c,
                        kAttrRoundIcon = 0x0101052c, kAttrVersionCodeMajor = 0x01010576;

std::wstring ResourceString(const ResourceTable& table, std::uint32_t id, int depth) {
    if (depth > 4) return {};
    std::wstring best;
    int bestScore = 0;
    for (const ResourceValue& r : table.Values(id)) {
        std::wstring text;
        if (r.value.type == kTypeString) text = table.String(r.value.data);
        else if (r.value.type == kTypeReference && r.value.data != id) text = ResourceString(table, r.value.data, depth + 1);
        // The configuration's language: none (the default) first, then English.
        const char l0 = r.config.language[0], l1 = r.config.language[1];
        const int score = l0 == 0 && l1 == 0 ? 3 : l0 == 'e' && l1 == 'n' ? 2 : 1;
        if (!text.empty() && score > bestScore) {
            best = std::move(text);
            bestScore = score;
            if (score == 3) return best;
        }
    }
    return best;
}

}  // namespace

Result<ManifestInfo> ParseManifest(std::span<const std::uint8_t> axml) {
    const Bytes b{axml};
    if (b.U16(0) != kXml || b.U32(4) > axml.size()) return Fail(Text::Get(IDS_APK_BAD_MANIFEST));
    StringPool strings;
    std::vector<std::uint32_t> resourceIds;
    ManifestInfo info;
    std::uint64_t versionMajor = 0;
    int depth = 0;
    bool sawManifest = false;
    for (std::size_t p = b.U16(2); b.Has(p, 8);) {
        const std::uint16_t type = b.U16(p), header = b.U16(p + 2);
        const std::uint32_t size = b.U32(p + 4);
        if (size < 8 || !b.Has(p, size)) break;
        if (type == kStringPool) strings.Load(b, p, size);
        else if (type == kXmlResourceMap) {
            for (std::size_t i = p + header; i + 4 <= p + size; i += 4) resourceIds.push_back(b.U32(i));
        } else if (type == kXmlEndElement) {
            --depth;
        } else if (type == kXmlStartElement) {
            ++depth;
            const std::size_t ext = p + header;
            const std::wstring element = strings.Get(b.U32(ext + 4));
            const bool manifest = depth == 1 && element == L"manifest", application = depth == 2 && element == L"application";
            if (manifest || application) {
                const std::size_t start = ext + b.U16(ext + 8), step = b.U16(ext + 10), count = b.U16(ext + 12);
                for (std::size_t i = 0; i < count && step >= 20; ++i) {
                    const std::size_t a = start + i * step;
                    const std::uint32_t nameIndex = b.U32(a + 4), raw = b.U32(a + 8), data = b.U32(a + 16);
                    const std::uint8_t dataType = b.U8(a + 15);
                    const std::uint32_t id = nameIndex < resourceIds.size() ? resourceIds[nameIndex] : 0;
                    const std::wstring name = strings.Get(nameIndex);
                    auto text = [&] { return dataType == kTypeString ? strings.Get(data) : raw != kNone ? strings.Get(raw) : std::wstring(); };
                    const bool number = dataType >= kTypeIntFirst && dataType <= kTypeIntLast;
                    if (manifest) {
                        if (id == 0 && name == L"package") info.package = text();
                        else if (id == 0 && name == L"split") info.split = text();
                        else if (id == kAttrVersionCode || (id == 0 && name == L"versionCode")) info.versionCode = number ? data : 0;
                        else if (id == kAttrVersionCodeMajor) versionMajor = number ? data : 0;
                        else if (id == kAttrVersionName || (id == 0 && name == L"versionName")) info.versionName = text();
                        sawManifest = true;
                    } else if (id == kAttrLabel || (id == 0 && name == L"label")) {
                        if (dataType == kTypeReference) info.labelResource = data;
                        else info.label = text();
                    } else if (dataType == kTypeReference && (id == kAttrIcon || (id == 0 && name == L"icon"))) {
                        info.iconResource = data;
                    } else if (dataType == kTypeReference && (id == kAttrRoundIcon || (id == 0 && name == L"roundIcon"))) {
                        info.roundIconResource = data;
                    }
                }
            }
            if (application) break;  // all that is needed
        }
        p += size;
    }
    if (!sawManifest || info.package.empty()) return Fail(Text::Get(IDS_APK_BAD_MANIFEST));
    info.versionCode |= versionMajor << 32;
    return info;
}

std::wstring ResourceString(std::span<const std::uint8_t> arsc, std::uint32_t id) {
    const ResourceTable table(arsc);
    return table.Valid() ? ResourceString(table, id, 0) : std::wstring();
}

}  // namespace WN::Apk
