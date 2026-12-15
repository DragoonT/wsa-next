// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "apk/Resources.h"
#include <algorithm>

namespace WN::Apk {

using namespace Binary;

ResourceTable::ResourceTable(std::span<const std::uint8_t> arsc) : m_bytes{arsc} {
    const Bytes& b = m_bytes;
    if (b.U16(0) != kTable) return;
    bool pool = false;
    for (std::size_t p = b.U16(2); b.Has(p, 8);) {
        const std::uint16_t type = b.U16(p);
        const std::uint32_t size = b.U32(p + 4);
        if (size < 8 || !b.Has(p, size)) break;
        if (type == kStringPool && !pool) {
            m_strings.Load(b, p, size);
            pool = true;
        } else if (type == kTablePackage) {
            const std::uint32_t package = b.U32(p + 8);
            for (std::size_t q = p + b.U16(p + 2); q + 8 <= p + size;) {
                const std::uint32_t chunkSize = b.U32(q + 4);
                if (chunkSize < 8 || q + chunkSize > p + size) break;
                if (b.U16(q) == kTableType && m_types.size() < 1000000) m_types.push_back({package, b.U8(q + 8), q, chunkSize});
                q += chunkSize;
            }
        }
        p += size;
    }
    m_valid = true;
}

std::vector<ResourceValue> ResourceTable::Values(std::uint32_t id) const {
    const Bytes& b = m_bytes;
    const std::uint32_t packageId = id >> 24, typeId = (id >> 16) & 0xFF, entryIndex = id & 0xFFFF;
    std::vector<ResourceValue> found;
    for (const TypeChunk& t : m_types) {
        if (t.package != packageId || t.type != typeId) continue;
        const std::size_t q = t.offset;
        const std::uint8_t flags = b.U8(q + 9);
        const std::uint32_t count = b.U32(q + 12), entries = b.U32(q + 16);
        const std::size_t offsets = q + b.U16(q + 2);
        std::uint32_t offset = kNone;
        if (flags & 0x01) {  // sparse: (index, offset / 4) pairs, sorted
            // As many pairs as the chunk holds, whatever its count says.
            const std::size_t end = q + t.size, pairs = offsets < end ? std::min<std::size_t>(count, (end - offsets) / 4) : 0;
            for (std::size_t i = 0; i < pairs; ++i)
                if (b.U16(offsets + i * 4) == entryIndex) {
                    offset = b.U16(offsets + i * 4 + 2) * 4u;
                    break;
                }
        } else if (entryIndex < count) {
            if (flags & 0x02) {  // 16-bit offsets / 4
                const std::uint16_t v = b.U16(offsets + entryIndex * 2);
                if (v != 0xFFFF) offset = v * 4u;
            } else {
                offset = b.U32(offsets + entryIndex * 4);
            }
        }
        if (offset == kNone) continue;
        ResourceValue r;
        const std::size_t entry = q + entries + offset;
        const std::uint16_t entryFlags = b.U16(entry + 2);
        if (entryFlags & 0x0008) {  // compact: the value is in the entry
            r.value = {static_cast<std::uint8_t>(entryFlags >> 8), b.U32(entry + 4)};
        } else if (entryFlags & 0x0001) {
            r.bag = true;
        } else {
            const std::size_t value = entry + b.U16(entry);
            r.value = {b.U8(value + 3), b.U32(value + 4)};
        }
        // ResTable_config: only the fields its size covers are there.
        const std::size_t c = q + 20;
        const std::uint32_t configSize = std::min<std::uint32_t>(b.U32(c), static_cast<std::uint32_t>(t.size > 20 ? t.size - 20 : 0));
        auto u8 = [&](std::size_t at) { return at < configSize ? b.U8(c + at) : std::uint8_t{0}; };
        auto u16 = [&](std::size_t at) { return at + 1 < configSize ? b.U16(c + at) : std::uint16_t{0}; };
        r.config.language[0] = static_cast<char>(u8(8));
        r.config.language[1] = static_cast<char>(u8(9));
        r.config.density = u16(14);
        r.config.sdk = u16(24);
        const std::uint8_t uiMode = u8(29);
        r.config.night = (uiMode & 0x30) == 0x20;
        r.config.other = u16(4) || u16(6) || u16(10) || u8(12) || u8(13) || u8(16) || u8(17) || u8(18) || u16(20) || u16(22) ||
                         u8(28) || (uiMode & 0x0F) || u16(30) || u16(32) || u16(34) || u8(48) || u8(49);
        found.push_back(r);
    }
    return found;
}

}  // namespace WN::Apk
