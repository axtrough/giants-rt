// Whether all copies are there after Finish(), over many frames, straight and with swapped bytes.
//   clang++ -std=c++20 -O2 later_copies_test.cpp -o later_copies_test.exe
#include "../../src/hooks/later_copies.h"

#include <cstdio>
#include <cstdlib>

int main() {
  static native_capture::LaterCopies& copies = *new native_capture::LaterCopies;  // its thread never ends
  for (int frame = 0; frame < 3000; ++frame) {
    const int count = std::rand() % 200;
    std::vector<std::vector<uint8_t>> from(count), to(count);
    for (int i = 0; i < count; ++i) {
      from[i].resize((std::rand() % (i % 9 ? 3000 : 60000)) & ~1);
      for (size_t k = 0; k < from[i].size(); ++k) from[i][k] = uint8_t(k * 31 + i + frame);
      to[i].resize(from[i].size());
      copies.Add({to[i].data(), from[i].data(), from[i].size(), i % 2 == 1});
    }
    copies.Finish();
    for (int i = 0; i < count; ++i) {
      for (size_t k = 0; k < from[i].size(); ++k) {
        if (to[i][k] != from[i][i % 2 ? k ^ 1 : k]) return std::printf("frame %d, copy %d, byte %zu is wrong\n", frame, i, k), 1;
      }
    }
  }
  std::puts("later copies: all there");
}
