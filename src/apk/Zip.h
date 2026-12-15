// WSA-Next © 2026 Marek Wesołowski - wesmar
// Reading ZIP archives (an APK is one; .apks and .xapk files hold APKs): the central directory,
// ZIP64 included, and entries stored or deflated (Mark Adler's puff, third_party/puff).
#pragma once
#include "support/Common.h"
#include "support/Handle.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace WN::Apk {

struct ZipEntry {
    std::string name;          // as stored: '/' separates folders
    std::uint16_t method = 0;  // 0 stored, 8 deflated
    std::uint64_t compressedSize = 0;
    std::uint64_t size = 0;
    std::uint64_t localHeader = 0;
};

// A deflated entry is unpacked in memory: at most this much.
inline constexpr std::uint64_t kMaxInflated = 1ULL << 30;

class Zip {
public:
    // Reads `size` bytes at `offset` of an archive that is not a file of its own (the stream the
    // thumbnail handler gets); false when it cannot.
    using Reader = std::function<bool(std::uint64_t offset, void* data, std::size_t size)>;

    // A file (an APK, .apks, .xapk), or an archive stored in an entry of one (an APK inside an .xapk).
    static Result<Zip> Open(const std::filesystem::path& file);
    static Result<Zip> Open(Reader reader, std::uint64_t length);
    static Result<Zip> OpenInside(const Zip& outer, const ZipEntry& entry);

    [[nodiscard]] const std::vector<ZipEntry>& Entries() const noexcept { return m_entries; }
    [[nodiscard]] const ZipEntry* Find(std::string_view name) const noexcept;

    // The whole entry in memory (at most `limit` bytes unpacked).
    Result<std::vector<std::uint8_t>> Read(const ZipEntry& entry, std::uint64_t limit) const;
    // The entry in pieces, in order (a stored entry straight from the file); `sink` returns false
    // to stop, and this then fails with "Canceled.".
    Result<> Copy(const ZipEntry& entry, const std::function<bool(std::span<const std::uint8_t>)>& sink) const;

private:
    Zip() = default;
    Result<> ReadAt(std::uint64_t offset, void* data, std::size_t size) const;
    Result<> Load();
    Result<std::uint64_t> DataOffset(const ZipEntry& entry) const;

    std::shared_ptr<FileHandle> m_file;                    // the file, or
    std::shared_ptr<Reader> m_reader;                      // what reads the archive, or
    std::shared_ptr<std::vector<std::uint8_t>> m_memory;  // an archive unpacked in memory
    std::uint64_t m_base = 0;                              // where this archive starts in the file
    std::uint64_t m_length = 0;
    std::vector<ZipEntry> m_entries;
};

}  // namespace WN::Apk
