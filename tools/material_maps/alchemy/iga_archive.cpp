#include "giants/iga_archive.h"
#include "giants/lzma_decoder.h"
#include <algorithm>
#include <cstring>
#include <cstdio>

namespace giants {

static uint32_t read_u32_le(const uint8_t* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24);
}

static uint16_t read_u16_le(const uint8_t* p) {
    return p[0] | (p[1] << 8);
}

std::unique_ptr<IgaArchive> IgaArchive::Open(const std::filesystem::path& path) {
    auto arc = std::unique_ptr<IgaArchive>(new IgaArchive());
    arc->path_ = path;

    arc->stream_.open(path, std::ios::binary);
    if (!arc->stream_.is_open()) {
        fprintf(stderr, "[IGA] Cannot open: %s\n", path.string().c_str());
        return nullptr;
    }

    arc->stream_.seekg(0, std::ios::end);
    arc->file_size_ = arc->stream_.tellg();
    arc->stream_.seekg(0);

    // Read header
    uint8_t header[0x34];
    if (arc->file_size_ < sizeof(header)) {
        fprintf(stderr, "[IGA] File too small: %s\n", path.string().c_str());
        return nullptr;
    }
    arc->stream_.read(reinterpret_cast<char*>(header), sizeof(header));

    // Check magic "IGA\x1a"
    if (header[0] != 'I' || header[1] != 'G' || header[2] != 'A' || header[3] != 0x1a) {
        fprintf(stderr, "[IGA] Bad magic in %s\n", path.string().c_str());
        return nullptr;
    }

    uint32_t version = read_u32_le(header + 0x04);
    if (version != 8) {
        fprintf(stderr, "[IGA] Version %u (expected 8) in %s\n", version, path.string().c_str());
        return nullptr;
    }

    uint32_t file_count = read_u32_le(header + 0x0C);
    arc->sector_size_ = read_u32_le(header + 0x10);
    uint32_t name_table_offset = read_u32_le(header + 0x1C);
    uint32_t name_table_size = read_u32_le(header + 0x20);
    uint32_t large_count = read_u32_le(header + 0x24);
    uint32_t medium_count = read_u32_le(header + 0x28);
    uint32_t small_count = read_u32_le(header + 0x2C);

    // Read name hashes (skip), file entries, block tables
    // After header: file_count * 4 bytes of hashes
    uint64_t entries_offset = 0x34 + file_count * 4;

    // Read file entries (12 bytes each)
    arc->files_.resize(file_count);
    for (uint32_t i = 0; i < file_count; i++) {
        uint8_t entry[12];
        arc->stream_.seekg(entries_offset + i * 12);
        arc->stream_.read(reinterpret_cast<char*>(entry), 12);

        arc->files_[i].offset = read_u32_le(entry + 0);
        arc->files_[i].length = read_u32_le(entry + 4);
        arc->files_[i].block_index = read_u32_le(entry + 8);
    }

    // Read block tables
    uint64_t block_offset = entries_offset + file_count * 12;
    if (large_count > 0) {
        arc->large_blocks_.resize(large_count);
        arc->stream_.seekg(block_offset);
        arc->stream_.read(reinterpret_cast<char*>(arc->large_blocks_.data()), large_count * 4);
        block_offset += large_count * 4;
    }
    if (medium_count > 0) {
        arc->medium_blocks_.resize(medium_count);
        arc->stream_.seekg(block_offset);
        arc->stream_.read(reinterpret_cast<char*>(arc->medium_blocks_.data()), medium_count * 2);
        block_offset += medium_count * 2;
    }
    if (small_count > 0) {
        arc->small_blocks_.resize(small_count);
        arc->stream_.seekg(block_offset);
        arc->stream_.read(reinterpret_cast<char*>(arc->small_blocks_.data()), small_count);
    }

    // Read name table — offsets are from start of name table, not from string area
    if (name_table_size > 0 && name_table_offset > 0) {
        std::vector<uint8_t> name_data(name_table_size);
        arc->stream_.seekg(name_table_offset);
        arc->stream_.read(reinterpret_cast<char*>(name_data.data()), name_table_size);

        for (uint32_t i = 0; i < file_count && (i * 4 + 4) <= name_table_size; i++) {
            uint32_t str_offset = read_u32_le(name_data.data() + i * 4);
            if (str_offset < name_table_size) {
                for (size_t at = str_offset; at < name_table_size && name_data[at]; ++at) {
                    arc->files_[i].name.push_back(char(name_data[at]));
                }
            }
        }
    }

    fprintf(stderr, "[IGA] Opened %s: %u files, sector=%u\n",
           path.filename().string().c_str(), file_count, arc->sector_size_);
    return arc;
}

std::optional<size_t> IgaArchive::FindFile(std::string_view name) const {
    // Case-insensitive tail match (like original)
    for (size_t i = 0; i < files_.size(); i++) {
        const auto& fn = files_[i].name;
        if (fn.size() < name.size()) continue;

        // Compare from end
        bool match = true;
        for (size_t j = 0; j < name.size(); j++) {
            char a = static_cast<char>(tolower(fn[fn.size() - name.size() + j]));
            char b = static_cast<char>(tolower(name[j]));
            if (a != b) { match = false; break; }
        }
        if (match) return i;
    }
    return std::nullopt;
}

bool IgaArchive::BlockEntry(uint32_t index, uint32_t length,
                            bool* compressed, uint32_t* sector) const {
    // Table selection depends on max sectors a file can span
    if (uint64_t(0x7F) * sector_size_ < length) {
        if (uint64_t(0x7FFF) * sector_size_ < length) {
            if (index >= large_blocks_.size()) return false;
            *compressed = large_blocks_[index] >> 31;
            *sector = large_blocks_[index] & 0x7FFFFFFF;
        } else {
            if (index >= medium_blocks_.size()) return false;
            *compressed = medium_blocks_[index] >> 15;
            *sector = medium_blocks_[index] & 0x7FFF;
        }
    } else {
        if (index >= small_blocks_.size()) return false;
        *compressed = small_blocks_[index] >> 7;
        *sector = small_blocks_[index] & 0x7F;
    }
    return true;
}

const std::vector<uint8_t>* IgaArchive::DecodeBlock(size_t file_index, uint32_t block) {
    const uint64_t key = (uint64_t(file_index) << 20) | block;
    if (auto it = block_cache_.find(key); it != block_cache_.end())
        return &it->second;

    const auto& f = files_[file_index];
    if ((f.block_index >> 28) != kLzma) return nullptr;

    bool compressed = false;
    uint32_t sector = 0;
    if (!BlockEntry((f.block_index & 0x0FFFFFFF) + block, f.length, &compressed, &sector))
        return nullptr;

    const uint32_t want = std::min(kBlockSize, f.length - block * kBlockSize);
    const uint64_t at = uint64_t(f.offset) + uint64_t(sector) * sector_size_;

    std::vector<uint8_t> data;
    if (!compressed) {
        data.resize(want);
        if (!ReadRaw(at, want, data.data())) return nullptr;
    } else {
        uint8_t size_bytes[2];
        if (!ReadRaw(at, 2, size_bytes)) return nullptr;
        uint16_t packed_size = size_bytes[0] | (size_bytes[1] << 8);
        std::vector<uint8_t> packed(size_t(packed_size) + 5);
        if (!ReadRaw(at + 2, packed.size(), packed.data())) return nullptr;
        auto decoded = LzmaDecode(packed.data(), packed.size(), want);
        if (!decoded) return nullptr;
        data = std::move(*decoded);
    }
    return &block_cache_.emplace(key, std::move(data)).first->second;
}

std::optional<std::vector<uint8_t>> IgaArchive::ReadFile(size_t index) {
    if (index >= files_.size()) return std::nullopt;

    const auto& f = files_[index];
    if (f.length == 0) return std::vector<uint8_t>{};

    if (f.block_index == kStored) {
        std::vector<uint8_t> data(f.length);
        if (!ReadRaw(uint64_t(f.offset), f.length, data.data()))
            return std::nullopt;
        return data;
    }

    // Block-based read (LZMA compressed)
    std::vector<uint8_t> out(f.length);
    uint64_t offset = 0;
    size_t remaining = f.length;
    while (remaining) {
        uint32_t block = uint32_t(offset / kBlockSize);
        const std::vector<uint8_t>* data = DecodeBlock(index, block);
        if (!data) return std::nullopt;
        size_t in_block = size_t(offset % kBlockSize);
        size_t n = std::min(remaining, data->size() - std::min(in_block, data->size()));
        if (!n) return std::nullopt;
        std::memcpy(out.data() + offset, data->data() + in_block, n);
        offset += n;
        remaining -= n;
    }
    return out;
}

bool IgaArchive::ReadFileRange(size_t index, uint64_t offset, size_t size, uint8_t* out) {
    if (index >= files_.size()) return false;
    const auto& f = files_[index];
    if (offset + size > f.length) return false;

    if (f.block_index == kStored) {
        return ReadRaw(uint64_t(f.offset) + offset, size, out);
    }

    // Block-based range read
    while (size) {
        uint32_t block = uint32_t(offset / kBlockSize);
        const std::vector<uint8_t>* data = DecodeBlock(index, block);
        if (!data) return false;
        size_t in_block = size_t(offset % kBlockSize);
        size_t n = std::min(size, data->size() - std::min(in_block, data->size()));
        if (!n) return false;
        std::memcpy(out, data->data() + in_block, n);
        out += n;
        offset += n;
        size -= n;
    }
    return true;
}

std::vector<size_t> IgaArchive::FindByExtension(std::string_view ext) const {
    std::vector<size_t> result;
    for (size_t i = 0; i < files_.size(); i++) {
        const auto& name = files_[i].name;
        if (name.size() >= ext.size()) {
            bool match = true;
            for (size_t j = 0; j < ext.size(); j++) {
                if (tolower(name[name.size() - ext.size() + j]) != tolower(ext[j])) {
                    match = false;
                    break;
                }
            }
            if (match) result.push_back(i);
        }
    }
    return result;
}

bool IgaArchive::ReadRaw(uint64_t offset, size_t size, uint8_t* out) {
    if (offset + size > file_size_) return false;
    stream_.seekg(offset);
    stream_.read(reinterpret_cast<char*>(out), size);
    return stream_.good();
}

} // namespace giants
