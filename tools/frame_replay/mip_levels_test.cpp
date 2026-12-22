// Checks src/hooks/mip_levels.h: clang++ -std=c++20 -O2 mip_levels_test.cpp -o mip_levels_test.exe
#undef NDEBUG
#include <cassert>
#include <cstdio>

#include "../../src/hooks/mip_levels.h"

using namespace mip_levels;

int main() {
  for (Kind kind : {Kind::kBc1, Kind::kBc2, Kind::kBc3}) {
    // A slope of colour and alpha comes back close to what it was.
    Texel in[16], out[16];
    for (int i = 0; i < 16; ++i) in[i] = {uint8_t(40 + i * 10), uint8_t(60 + i * 8), 30, uint8_t(kind == Kind::kBc1 ? 255 : i * 17)};
    uint8_t block[16];
    Encode(kind, in, block);
    Decode(kind, block, out);
    for (int i = 0; i < 16; ++i) {
      for (int k = 0; k < 4; ++k) assert(std::abs(in[i][k] - out[i][k]) <= 28);
    }
    // One colour, all levels down to one texel, of a texture that is not square.
    for (Texel& t : in) t = {200, 100, 50, 255};
    Encode(kind, in, block);
    std::vector<uint8_t> base;
    for (int i = 0; i < 16 * 4; ++i) base.insert(base.end(), block, block + BlockBytes(kind));
    const auto levels = Make(kind, 64, 16, base);
    assert(levels.size() == 6 && levels[0].size() == 8 * 2 * BlockBytes(kind) && levels[5].size() == BlockBytes(kind));
    Decode(kind, levels[5].data(), out);
    assert(std::abs(out[0][0] - 200) < 8 && std::abs(out[0][1] - 100) < 8 && std::abs(out[0][2] - 50) < 8 && out[0][3] == 255);
  }
  // Holes of BC1 stay holes.
  Texel in[16], out[16];
  for (int i = 0; i < 16; ++i) in[i] = {uint8_t(i * 15), 80, 80, uint8_t(i < 8 ? 0 : 255)};
  uint8_t block[8];
  Encode(Kind::kBc1, in, block);
  Decode(Kind::kBc1, block, out);
  for (int i = 0; i < 16; ++i) assert(out[i][3] == in[i][3]);
  std::puts("mip levels: all good");
}
