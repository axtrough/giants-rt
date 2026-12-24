// Checks src/hooks/low_sky.h: clang++ -std=c++20 low_sky_test.cpp -o low_sky_test && low_sky_test

#include "../../src/hooks/low_sky.h"

#include <cstdint>
#include <cstdio>
#include <vector>

struct Draw {
  float projection[16] = {};
  float depth_offset, depth_scale;
  uint32_t depth_control = 0x700736;
  Draw(float offset, bool perspective = true) : depth_offset(offset), depth_scale(1 - offset) { projection[11] = perspective ? -1.0f : 0.0f; }
};

int main() {
  bool good = true;
  std::vector<Draw> ship = {0.0f, 0.99f, 0.99f, {0.99f, false}};
  RaiseLowSky(ship);
  good &= !InSky(ship[0]) && InSky(ship[1]) && InSky(ship[2]) && !InSky(ship[3]);
  good &= ship[0].depth_control == 0x700736 && ship[1].depth_control == 0x700732;
  std::vector<Draw> rocks = {0.0f, 0.99f, 0.9999f};  // before a sky
  RaiseLowSky(rocks);
  good &= InLowSky(rocks[1]) && rocks[1].depth_control == 0x700736;
  std::vector<Draw> cavern = {0.0f};
  RaiseLowSky(cavern);
  good &= !InSky(cavern[0]);
  std::puts(good ? "ok" : "FAILED");
  return good ? 0 : 1;
}
