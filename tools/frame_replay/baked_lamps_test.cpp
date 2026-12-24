// clang++ -std=c++20 -O2 baked_lamps_test.cpp -o baked_lamps_test.exe
#include "../../src/hooks/baked_lamps.h"

#include <cstdio>
#include <cstdlib>

int main() {
  // A floor and a wall, lit by a warm lamp and, thirty units away, a blue one.
  // The first is so strong that the floor under it is white.
  const BakedLamp lamps[] = {{{3, 4.5f, -2}, {45, 27, 15}}, {{33, 3, 0}, {4, 6, 14}}};
  std::vector<LitPoint> points;
  for (float x = -20; x <= 50; x += 0.8f) for (float y = -15; y <= 15; y += 0.8f) {
    points.push_back({{x, 0, y}, {0, 1, 0}, {}});
    points.push_back({{x, y + 15, 15}, {0, 0, -1}, {}});
  }
  for (LitPoint& point : points) for (const BakedLamp& lamp : lamps) {
    float d[3], squared = 0, facing = 0;
    for (int k = 0; k < 3; ++k) d[k] = lamp.at[k] - point.at[k], squared += d[k] * d[k], facing += d[k] * point.normal[k];
    for (int k = 0; k < 3; ++k) point.light[k] += 0.02f + std::max(facing, 0.0f) * std::max(d[1], 0.0f) / squared / (squared + 1) * lamp.light[k];
  }
  for (LitPoint& point : points) for (int k = 0; k < 3; ++k) {
    point.cut[k] = point.light[k] > 0.98f;
    point.light[k] = std::min(point.light[k], 1.0f);
  }
  const auto found = FindBakedLamps(points);
  bool good = found.size() == 2;
  // What is cut off lifts a lamp a little and makes it whiter, but the warm one stays warm and the blue one blue.
  for (size_t i = 0; good && i < 2; ++i) {
    const auto& is = found[i].light;
    const auto& was = lamps[i].light;
    for (int k = 0; k < 3; ++k) good &= std::fabs(found[i].at[k] - lamps[i].at[k]) < 1.1f;
    good &= std::fabs((is[0] + is[1] + is[2]) / (was[0] + was[1] + was[2]) - 1) < 0.35f;
    good &= (is[0] > is[1]) == (was[0] > was[1]) && (is[1] > is[2]) == (was[1] > was[2]);
  }
  for (const BakedLamp& lamp : found) std::printf("%.1f %.1f %.1f: %.1f %.1f %.1f\n", lamp.at[0], lamp.at[1], lamp.at[2], lamp.light[0], lamp.light[1], lamp.light[2]);
  // A lamp right under the ceiling, which it lights most, shines to all sides.
  const BakedLamp bowl = {{0, 7, 3}, {4, 3, 2}, true};
  points.clear();
  for (float x = -15; x <= 15; x += 0.7f) for (float z = -15; z <= 5; z += 0.7f) {
    points.push_back({{x, 0, z}, {0, 1, 0}, {}});
    points.push_back({{x, 9, z}, {0, -1, 0}, {}});
  }
  for (LitPoint& point : points) for (int k = 0; k < 3; ++k) point.light[k] = 0.02f + bowl.light[k] * GivenBy(bowl.at, point, true);
  for (LitPoint& point : points) for (int k = 0; k < 3; ++k) {
    point.cut[k] = point.light[k] > 0.98f;
    point.light[k] = std::min(point.light[k], 1.0f);
  }
  const auto bowls = FindBakedLamps(points);
  good &= bowls.size() == 1 && bowls[0].all_sides;
  for (int k = 0; good && k < 3; ++k) good &= std::fabs(bowls[0].at[k] - bowl.at[k]) < 1.1f && std::fabs(bowls[0].light[k] / bowl.light[k] - 1) < 0.35f;
  for (const BakedLamp& lamp : bowls) std::printf("%s %.1f %.1f %.1f: %.1f %.1f %.1f\n", lamp.all_sides ? "all sides" : "down", lamp.at[0], lamp.at[1], lamp.at[2], lamp.light[0], lamp.light[1], lamp.light[2]);
  // Two bowls: one lets twice the light through, the other none; and a bright door that is neither's.
  std::vector<BakedLamp> pair = {{{-5, 8, 0}, {4, 3, 2}, true}, {{5, 8, 0}, {4, 3, 2}, true}};
  std::vector<LitPoint> floor;
  for (float x = -12; x <= 12; ++x) for (float z = -12; z <= 12; ++z) {
    LitPoint point = {{x, 0, z}, {0, 1, 0}, {}};
    point.pictured = true;
    for (int k = 0; k < 3; ++k) point.light[k] = z > 10 && x > 0 ? 0.9f : 2 * pair[0].light[k] * GivenBy(pair[0].at, point, true);
    floor.push_back(point);
  }
  FindBelow(floor, pair);
  good &= std::fabs(pair[0].below - 2) < 0.1f && pair[1].below < 0.1f;
  // Light that is the same everywhere has no lamp.
  for (LitPoint& point : points) point.light = {0.1f, 0.1f, 0.1f}, point.cut = {};
  good &= FindBakedLamps(points).empty();
  // It is the room's own then, and what a known lamp gives is not.
  const auto even = LeftBy(points, {}, {0, 6, 0});
  for (LitPoint& point : points) for (int k = 0; k < 3; ++k) point.light[k] += bowl.light[k] * GivenBy(bowl.at, point, true);
  const auto left = LeftBy(points, {bowl}, {0, 6, 0});
  for (int k = 0; k < 3; ++k) good &= std::fabs(even[k] - 0.1f) < 1e-3f && std::fabs(left[k] - 0.1f) < 1e-3f;
  // Two red bulbs of one mesh in a wall: each is found, in front of the wall and as strong as it was; a whole wall that glows is none.
  {
    const std::array<float, 3> first = {0, 0, 1.0f}, second = {5, 0, 1.0f};
    std::vector<LitPoint> wall;
    for (float x = -6; x <= 11; x += 0.5f) for (float y = -6; y <= 6; y += 0.5f) {
      LitPoint point = {{x, y, 0}, {0, 0, 1}, {}};
      point.light[0] = 3 * (GivenBy(first, point, true) + GivenBy(second, point, true));
      wall.push_back(point);
    }
    std::vector<std::array<float, 3>> mesh;
    for (const float x : {0.0f, 5.0f}) for (const float a : {-0.3f, 0.3f}) for (const float b : {-0.3f, 0.3f}) mesh.push_back({x + a, b, 0});
    const auto bulbs = BulbsOf(mesh, wall);
    for (const BakedLamp& bulb : bulbs) std::printf("bulb %.2f %.2f %.2f: %.2f\n", bulb.at[0], bulb.at[1], bulb.at[2], bulb.light[0]);
    good &= bulbs.size() == 2 && std::fabs(bulbs[0].at[2] - 1) < 0.1f && std::fabs(bulbs[1].at[0] - 5) < 0.3f && std::fabs(bulbs[0].light[0] - 3) < 0.6f && bulbs[0].light[1] == 0;
    mesh.clear();
    for (float x = 0; x <= 20; ++x) for (float y = 0; y <= 20; ++y) mesh.push_back({x, y, 0});
    good &= BulbsOf(mesh, wall).empty();
  }
  std::puts(good ? "ok" : "FAILED");
  return good ? 0 : 1;
}
