#pragma once

// IGA v8 archive reader for Skylanders Giants .arc/.bld files.
//
// Format (from RE of GiantsRecomp iga8_archive.h and docs/game/giants.md):
//   Header (little-endian):
//     0x00: magic "IGA\x1a"
//     0x04: version (8)
//     0x08: table of contents size
//     0x0C: file count
//     0x10: sector size (0x100)
//     0x14/0x18: hash search divider/slop
//     0x1C: name table offset
//     0x20: name table size
//     0x24/0x28/0x2C: counts of large(u32)/medium(u16)/small(u8) block tables
//
//   After header at 0x34:
//     Name hashes (u32 each), then 12-byte file entries, then block tables.
//     Name table: u32 per file (offset of name from table start).
//
//   Blocks: 0x8000-byte blocks. block_index = 0xFFFFFFFF for uncompressed.
//     Top nibble = compression (2 = LZMA). Block table entry top bit = compressed.
//     Compressed block: u16 size, 5 LZMA props, raw stream.
//
// 596 .bld files and 295 .arc files on disc.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace giants {

struct IgaFileEntry {
    std::string name;
    uint32_t offset = 0;    // in sectors
    uint32_t length = 0;    // in bytes
    uint32_t block_index = 0;
};

class IgaArchive {
public:
    static std::unique_ptr<IgaArchive> Open(const std::filesystem::path& path);

    size_t FileCount() const { return files_.size(); }
    const std::string& FileName(size_t index) const { return files_[index].name; }
    uint32_t FileLength(size_t index) const { return files_[index].length; }

    std::optional<size_t> FindFile(std::string_view name) const;
    std::optional<std::vector<uint8_t>> ReadFile(size_t index);
    bool ReadFileRange(size_t index, uint64_t offset, size_t size, uint8_t* out);

    std::vector<size_t> FindByExtension(std::string_view ext) const;

    const std::filesystem::path& path() const { return path_; }

private:
    static constexpr uint32_t kBlockSize = 0x8000;
    static constexpr uint32_t kStored = 0xFFFFFFFF;
    static constexpr uint32_t kLzma = 2;

    bool BlockEntry(uint32_t index, uint32_t length, bool* compressed, uint32_t* sector) const;
    const std::vector<uint8_t>* DecodeBlock(size_t file_index, uint32_t block);
    bool ReadRaw(uint64_t offset, size_t size, uint8_t* out);

    std::filesystem::path path_;
    std::ifstream stream_;
    uint64_t file_size_ = 0;
    uint32_t sector_size_ = 0x100;
    std::vector<IgaFileEntry> files_;
    std::vector<uint32_t> large_blocks_;
    std::vector<uint16_t> medium_blocks_;
    std::vector<uint8_t> small_blocks_;
    std::unordered_map<uint64_t, std::vector<uint8_t>> block_cache_;
};

} // namespace giants
