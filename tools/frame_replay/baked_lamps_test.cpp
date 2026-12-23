// clang++ -std=c++20 -O2 baked_lamps_test.cpp -o baked_lamps_test.exe
#include "../../src/hooks/baked_lamps.h"

#include <cstdio>
#include <cstdlib>

int main() {
  // A floor and a wall, lit by a warm lamp and, thirty units away, a blue one.
  const BakedLamp lamps[] = {{{3, 4.5f, -2}, {30, 24, 20}}, {{33, 3, 0}, {4, 6, 14}}};
  std::vector<LitPoint> points;
  for (float x = -20; x <= 50; x += 0.8f) for (float y = -15; y <= 15; y += 0.8f) {
    points.push_back({{x, 0, y}, {0, 1, 0}, {}});
    points.push_back({{x, y + 15, 15}, {0, 0, -1}, {}});
  }
  for (LitPoint& point : points) for (const BakedLamp& lamp : lamps) {
    float d[3], squared = 0, facing = 0;
    for (int k = 0; k < 3; ++k) d[k] = lamp.at[k] - point.at[k], squared += d[k] * d[k], facing += d[k] * point.normal[k];
    for (int k = 0; k < 3; ++k) point.light[k] += 0.02f + std::max(facing, 0.0f) / std::sqrt(squared) / (squared + 1) * lamp.light[k];
  }
  const auto found = FindBakedLamps(points);
  bool good = found.size() >= 2;
  for (size_t i = 0; good && i < 2; ++i) for (int k = 0; k < 3; ++k) {
    good &= std::fabs(found[i].at[k] - lamps[i].at[k]) < 1 && std::fabs(found[i].light[k] / lamps[i].light[k] - 1) < 0.35f;
  }
  for (const BakedLamp& lamp : found) std::printf("%.1f %.1f %.1f: %.1f %.1f %.1f\n", lamp.at[0], lamp.at[1], lamp.at[2], lamp.light[0], lamp.light[1], lamp.light[2]);
  // Light that is the same everywhere has no lamp.
  for (LitPoint& point : points) point.light = {0.1f, 0.1f, 0.1f};
  good &= FindBakedLamps(points).empty();
  std::puts(good ? "ok" : "FAILED");
  return good ? 0 : 1;
}
