// Writes raw pictures as block-compressed .dds files with all their smaller levels, for make_pack.py.
//
// Usage: to_dds < list, where each line is: <width> <height> <1 or 3: BC1 or BC3> <raw r, g, b, a file>|<.dds file>
// The raw files are deleted once written.
#include <cstdio>
#include <iostream>
#include <string>

#include "../../src/hooks/mip_levels.h"

using namespace mip_levels;

int main() {
  uint32_t width, height;
  int bc;
  std::string files;
  int failed = 0;
  while (std::cin >> width >> height >> bc && std::getline(std::cin >> std::ws, files)) {
    const size_t bar = files.find('|');
    const std::string from = files.substr(0, bar), to = files.substr(bar + 1);
    std::vector<Texel> texels(size_t(width) * height);
    FILE* in = std::fopen(from.c_str(), "rb");
    const bool read = in && width % 4 == 0 && height % 4 == 0 && std::fread(texels.data(), 4, texels.size(), in) == texels.size();
    if (in) std::fclose(in);
    if (!read) {
      std::fprintf(stderr, "cannot use %s\n", from.c_str());
      ++failed;
      continue;
    }
    const Kind kind = bc == 1 ? Kind::kBc1 : Kind::kBc3;
    std::vector<uint8_t> base(texels.size() / 16 * BlockBytes(kind));
    for (uint32_t y = 0; y < height; y += 4) {
      for (uint32_t x = 0; x < width; x += 4) {
        Texel block[16];
        for (uint32_t i = 0; i < 16; ++i) block[i] = texels[size_t(y + i / 4) * width + x + i % 4];
        Encode(kind, block, &base[(size_t(y / 4) * (width / 4) + x / 4) * BlockBytes(kind)]);
      }
    }
    const auto levels = Make(kind, width, height, base);
    uint32_t header[32] = {0x20534444, 124, 0x21007, height, width, 0, 0, uint32_t(levels.size() + 1)};
    header[19] = 32;
    header[20] = 4;
    header[21] = bc == 1 ? 0x31545844 : 0x35545844;  // DXT1, DXT5
    header[27] = 0x401008;
    // Under another name until it is whole: make_pack.py skips what is there when it is run again.
    const std::string part = to + ".part";
    FILE* out = std::fopen(part.c_str(), "wb");
    bool good = out && std::fwrite(header, sizeof(header), 1, out) && std::fwrite(base.data(), base.size(), 1, out);
    for (const auto& level : levels) good = good && std::fwrite(level.data(), level.size(), 1, out);
    good = out && !std::fclose(out) && good && !std::rename(part.c_str(), to.c_str());
    if (!good) std::fprintf(stderr, "cannot write %s\n", to.c_str()), ++failed;
    std::remove(from.c_str());
  }
  return failed > 0;
}
