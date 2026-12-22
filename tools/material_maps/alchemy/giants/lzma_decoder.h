#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace giants {

// LZMA1 decoder for IGA archive blocks.
// Input: 5 property bytes + raw LZMA stream. Output: exactly unpacked_size bytes.
std::optional<std::vector<uint8_t>> LzmaDecode(const uint8_t* data, size_t size,
                                               size_t unpacked_size);

}  // namespace giants
