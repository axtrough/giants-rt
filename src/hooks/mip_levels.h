#pragma once

// The smaller versions of a block-compressed texture (BC1, BC2, BC3), each half the size of the one before, made
// from the texture itself: averages of 2x2 texels, compressed again.
// tools/frame_replay/mip_levels_test.cpp checks it.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mip_levels {

using Texel = std::array<uint8_t, 4>;  // r, g, b, a
enum class Kind { kBc1, kBc2, kBc3 };
inline size_t BlockBytes(Kind kind) { return kind == Kind::kBc1 ? 8 : 16; }

inline Texel From565(uint32_t c) {
  const uint32_t r = c >> 11, g = c >> 5 & 63, b = c & 31;
  return {uint8_t(r << 3 | r >> 2), uint8_t(g << 2 | g >> 4), uint8_t(b << 3 | b >> 2), 255};
}
inline std::array<Texel, 4> Colors(uint32_t first, uint32_t second, bool four) {
  std::array<Texel, 4> c = {From565(first), From565(second), Texel{0, 0, 0, 255}, Texel{0, 0, 0, 0}};
  for (int k = 0; k < 3; ++k) {
    c[2][k] = uint8_t(four ? (2 * c[0][k] + c[1][k]) / 3 : (c[0][k] + c[1][k]) / 2);
    if (four) c[3][k] = uint8_t((c[0][k] + 2 * c[1][k]) / 3);
  }
  if (four) c[3][3] = 255;
  return c;
}
inline std::array<uint8_t, 8> Alphas(uint8_t first, uint8_t second) {
  std::array<uint8_t, 8> a = {first, second, 0, 0, 0, 0, 0, 255};
  const int mixes = first > second ? 7 : 5;
  for (int i = 1; i < mixes; ++i) a[i + 1] = uint8_t(((mixes - i) * first + i * second) / mixes);
  return a;
}

inline void Decode(Kind kind, const uint8_t* block, Texel out[16]) {
  const uint8_t* color = block + (kind == Kind::kBc1 ? 0 : 8);
  uint16_t ends[2];
  uint32_t codes;
  std::memcpy(ends, color, 4);
  std::memcpy(&codes, color + 4, 4);
  const auto colors = Colors(ends[0], ends[1], kind != Kind::kBc1 || ends[0] > ends[1]);
  for (int i = 0; i < 16; ++i) out[i] = colors[codes >> i * 2 & 3];
  if (kind == Kind::kBc1) return;
  uint64_t bits;
  std::memcpy(&bits, block, 8);
  if (kind == Kind::kBc2) {
    for (int i = 0; i < 16; ++i) out[i][3] = uint8_t((bits >> i * 4 & 15) * 17);
    return;
  }
  const auto alphas = Alphas(block[0], block[1]);
  for (int i = 0; i < 16; ++i) out[i][3] = alphas[bits >> (16 + i * 3) & 7];
}

inline void Encode(Kind kind, const Texel in[16], uint8_t* block) {
  // The colours lie about a line: through their average, along their widest spread.
  const bool holes = kind == Kind::kBc1 && std::any_of(in, in + 16, [](const Texel& t) { return t[3] < 128; });
  float mean[3] = {}, count = 0;
  for (int i = 0; i < 16; ++i) {
    if (holes && in[i][3] < 128) continue;
    for (int k = 0; k < 3; ++k) mean[k] += in[i][k];
    ++count;
  }
  for (float& m : mean) m /= std::max(count, 1.0f);
  float spread[3][3] = {}, axis[3] = {1, 1, 1};
  for (int i = 0; i < 16; ++i) {
    if (holes && in[i][3] < 128) continue;
    for (int k = 0; k < 3; ++k) {
      for (int j = 0; j < 3; ++j) spread[k][j] += (in[i][k] - mean[k]) * (in[i][j] - mean[j]);
    }
  }
  int widest = 0;
  for (int k = 1; k < 3; ++k) {
    if (spread[k][k] > spread[widest][widest]) widest = k;
  }
  if (spread[widest][widest] > 0) std::copy_n(spread[widest], 3, axis);
  for (int turn = 0; turn < 4; ++turn) {
    float next[3] = {}, most = 1e-6f;
    for (int k = 0; k < 3; ++k) {
      for (int j = 0; j < 3; ++j) next[k] += spread[k][j] * axis[j];
      most = std::max(most, std::abs(next[k]));
    }
    if (most <= 1e-6f) break;
    for (int k = 0; k < 3; ++k) axis[k] = next[k] / most;
  }
  const float length = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
  float low = 0, high = 0;
  for (int i = 0; i < 16; ++i) {
    if (holes && in[i][3] < 128) continue;
    float along = 0;
    for (int k = 0; k < 3; ++k) along += (in[i][k] - mean[k]) * axis[k] / length;
    low = std::min(low, along);
    high = std::max(high, along);
  }
  auto to565 = [&](float along) {
    uint32_t c = 0;
    for (int k = 0; k < 3; ++k) {
      const float most = k == 1 ? 63.0f : 31.0f, value = std::clamp(mean[k] + axis[k] * along, 0.0f, 255.0f);
      c = c << (k == 1 ? 6 : 5) | uint32_t(value * most / 255 + 0.5f);
    }
    return uint16_t(c);
  };
  // In BC1 the order of the two says whether the last code is a colour or a hole.
  uint16_t ends[2] = {to565(high), to565(low)};
  if ((ends[0] < ends[1]) != holes) std::swap(ends[0], ends[1]);
  const bool four = kind != Kind::kBc1 || ends[0] > ends[1];
  const auto colors = Colors(ends[0], ends[1], four);
  uint32_t codes = 0;
  for (int i = 0; i < 16; ++i) {
    int best = 0, least = INT32_MAX;
    if (holes && in[i][3] < 128) {
      best = 3;
    } else {
      for (int c = 0; c < (four ? 4 : 3); ++c) {
        int off = 0;
        for (int k = 0; k < 3; ++k) off += (in[i][k] - colors[c][k]) * (in[i][k] - colors[c][k]);
        if (off < least) least = off, best = c;
      }
    }
    codes |= uint32_t(best) << i * 2;
  }
  uint8_t* color = block + (kind == Kind::kBc1 ? 0 : 8);
  std::memcpy(color, ends, 4);
  std::memcpy(color + 4, &codes, 4);
  if (kind == Kind::kBc1) return;
  uint64_t bits = 0;
  if (kind == Kind::kBc2) {
    for (int i = 0; i < 16; ++i) bits |= uint64_t((in[i][3] + 8) / 17) << i * 4;
  } else {
    uint8_t least = 255, most = 0;
    for (int i = 0; i < 16; ++i) {
      least = std::min(least, in[i][3]);
      most = std::max(most, in[i][3]);
    }
    const auto alphas = Alphas(most, least);
    bits = most | uint64_t(least) << 8;
    for (int i = 0; i < 16 && most > least; ++i) {
      int best = 0;
      for (int c = 1; c < 8; ++c) {
        if (std::abs(alphas[c] - in[i][3]) < std::abs(alphas[best] - in[i][3])) best = c;
      }
      bits |= uint64_t(best) << (16 + i * 3);
    }
  }
  std::memcpy(block, &bits, 8);
}

// width, height: a multiple of 4. base: its rows of blocks, one after the other. Returns the levels after it.
inline std::vector<std::vector<uint8_t>> Make(Kind kind, uint32_t width, uint32_t height, const std::vector<uint8_t>& base) {
  const size_t bytes = BlockBytes(kind);
  std::vector<Texel> texels(size_t(width) * height);
  for (uint32_t y = 0; y < height; y += 4) {
    for (uint32_t x = 0; x < width; x += 4) {
      Texel block[16];
      Decode(kind, &base[(size_t(y / 4) * (width / 4) + x / 4) * bytes], block);
      for (int i = 0; i < 16; ++i) texels[size_t(y + i / 4) * width + x + i % 4] = block[i];
    }
  }
  std::vector<std::vector<uint8_t>> levels;
  while (width > 1 || height > 1) {
    const uint32_t w = std::max(width / 2, 1u), h = std::max(height / 2, 1u);
    std::vector<Texel> smaller(size_t(w) * h);
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        const uint32_t right = std::min(x * 2 + 1, width - 1), below = std::min(y * 2 + 1, height - 1);
        for (int k = 0; k < 4; ++k) {
          smaller[size_t(y) * w + x][k] =
              uint8_t((texels[size_t(y) * 2 * width + x * 2][k] + texels[size_t(y) * 2 * width + right][k] +
                       texels[size_t(below) * width + x * 2][k] + texels[size_t(below) * width + right][k] + 2) / 4);
        }
      }
    }
    std::vector<uint8_t> level(size_t((w + 3) / 4) * ((h + 3) / 4) * bytes);
    for (uint32_t y = 0; y < h; y += 4) {
      for (uint32_t x = 0; x < w; x += 4) {
        Texel block[16];
        for (uint32_t i = 0; i < 16; ++i) block[i] = smaller[size_t(std::min(y + i / 4, h - 1)) * w + std::min(x + i % 4, w - 1)];
        Encode(kind, block, &level[(size_t(y / 4) * ((w + 3) / 4) + x / 4) * bytes]);
      }
    }
    levels.push_back(std::move(level));
    texels = std::move(smaller);
    width = w;
    height = h;
  }
  return levels;
}

}  // namespace mip_levels
