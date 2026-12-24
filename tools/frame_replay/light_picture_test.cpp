// Checks src/hooks/light_picture.h: clang++ -std=c++20 light_picture_test.cpp -o light_picture_test.exe
#include <cstdio>

#include "../../src/hooks/light_picture.h"

int main() {
  // A picture of two columns, dark and white, over a floor of 12 by 12: lit where it is white, and white-hot there.
  const LightPicture picture = {2, 1, {{0.5f, 0.25f, 0}, {1, 1, 1}}};
  const auto corner = [](float x, float z) { return PicturedCorner{{x, 0, z}, {0, 1, 0}, x / 12, z / 12}; };
  std::vector<LitPoint> points;
  AddLitPoints(picture, {corner(0, 0), corner(12, 0), corner(0, 12)}, points);
  AddLitPoints(picture, {corner(12, 0), corner(12, 12), corner(0, 12)}, points);
  bool good = points.size() == 56;
  for (const LitPoint& point : points) {
    good &= point.at[0] > 0 && point.at[0] < 12 && point.normal[1] > 0.99f;
    good &= point.at[0] > 6 ? point.light[1] == 1 && point.cut[1] : std::abs(point.light[1] - 0.0474f) < 0.001f && !point.cut[1];
  }
  // Repeated beyond its edges; a corner at infinity gives nothing.
  good &= picture.At(1.75f, -3)[0] == 1 && picture.At(-0.75f, 0)[0] == 0.5f;
  const size_t before = points.size();
  AddLitPoints(picture, {corner(0, 0), corner(1e30f, 0), corner(0, 12)}, points);
  good &= points.size() == before;
  std::puts(good ? "ok" : "WRONG");
  return !good;
}
