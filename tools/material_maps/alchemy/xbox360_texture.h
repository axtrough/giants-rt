#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace giants {

// Xbox 360 texture tiling offset calculation (from rexglue-sdk)
inline uint32_t TiledOffset2DRow(uint32_t y, uint32_t width, uint32_t log2_bpp) {
    uint32_t macro = ((y / 32) * (width / 32)) << (log2_bpp + 7);
    uint32_t micro = ((y & 6) << 2) << log2_bpp;
    return macro + ((micro & ~0xFu) << 1) + (micro & 0xF) + ((y & 8) << (3 + log2_bpp)) +
           ((y & 1) << 4);
}

inline uint32_t TiledOffset2DColumn(uint32_t x, uint32_t y, uint32_t log2_bpp,
                                     uint32_t base_offset) {
    uint32_t macro = (x / 32) << (log2_bpp + 7);
    uint32_t micro = (x & 7) << log2_bpp;
    uint32_t offset = base_offset + (macro + ((micro & ~0xFu) << 1) + (micro & 0xF));
    return ((offset & ~0x1FFu) << 3) + ((offset & 0x1C0) << 2) + (offset & 0x3F) +
           ((y & 16) << 7) + (((((y & 8) >> 2) + (x >> 3)) & 3) << 6);
}

// Untile a single mip level from Xbox 360 tiled format to linear
// width_blocks/height_blocks: texture size in compressed blocks (pixels/4 for BC)
// bytes_per_block: 8 for BC1, 16 for BC3
inline std::vector<uint8_t> UntileTexture(const uint8_t* tiled_data, size_t tiled_size,
                                           uint32_t width_blocks, uint32_t height_blocks,
                                           uint32_t bytes_per_block) {
    uint32_t log2_bpp = (bytes_per_block / 4) + ((bytes_per_block / 2) >> (bytes_per_block / 4));
    uint32_t linear_size = width_blocks * height_blocks * bytes_per_block;
    std::vector<uint8_t> out(linear_size);

    for (uint32_t y = 0; y < height_blocks; y++) {
        auto row_off = TiledOffset2DRow(y, (width_blocks + 31) & ~31u, log2_bpp); // pitch is padded to 32 blocks
        for (uint32_t x = 0; x < width_blocks; x++) {
            auto tiled_off = TiledOffset2DColumn(x, y, log2_bpp, row_off);
            tiled_off >>= log2_bpp;
            uint32_t src_byte = tiled_off * bytes_per_block;
            uint32_t dst_byte = (y * width_blocks + x) * bytes_per_block;
            if (src_byte + bytes_per_block <= tiled_size && dst_byte + bytes_per_block <= linear_size)
                std::memcpy(&out[dst_byte], &tiled_data[src_byte], bytes_per_block);
        }
    }
    return out;
}

// Bytes the Xbox 360 stores for a block-compressed mip chain: every level is padded to 32x32
// blocks, and levels of 16 texels or less share one packed tail.
inline uint32_t TiledChainSize(uint32_t width, uint32_t height, uint32_t mips, uint32_t bytes_per_block) {
    uint32_t total = 0;
    for (uint32_t level = 0; level < mips; level++) {
        const uint32_t w = std::max(width >> level, 1u), h = std::max(height >> level, 1u);
        total += (((w + 3) / 4 + 31) & ~31u) * (((h + 3) / 4 + 31) & ~31u) * bytes_per_block;
        if (std::min(w, h) <= 16) break;
    }
    return total;
}

// 8 for BC1, 16 for BC3, 0 when the stored size fits neither.
inline uint32_t BlockSizeFromStorage(uint32_t width, uint32_t height, uint32_t mips, size_t stored) {
    for (uint32_t bytes : {8u, 16u})
        if (TiledChainSize(width, height, std::max(mips, 1u), bytes) == stored) return bytes;
    return 0;
}

// Byte-swap within 16-bit words (Xenos k8in16 endian mode for DXT textures)
inline void SwapEndian16(uint8_t* data, size_t size) {
    for (size_t i = 0; i + 1 < size; i += 2) {
        uint8_t tmp = data[i];
        data[i] = data[i + 1];
        data[i + 1] = tmp;
    }
}

} // namespace giants
