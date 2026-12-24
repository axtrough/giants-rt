// Checks src/hooks/drawn_ground.h: clang++ -std=c++20 tools/frame_replay/drawn_ground_test.cpp

#include "../../src/hooks/drawn_ground.h"

#include <cstdio>

int main() {
  // A floor at 1 that rises to 3 from x = 10 to 20, a ceiling at 5, a wall.
  const std::vector<DrawnGround::Triangle> triangles = {
      {{{-10, 1, -10}, {10, 1, -10}, {10, 1, 10}}}, {{{-10, 1, -10}, {10, 1, 10}, {-10, 1, 10}}}, {{{10, 1, -10}, {20, 3, -10}, {20, 3, 10}}},
      {{{10, 1, -10}, {20, 3, 10}, {10, 1, 10}}},   {{{-10, 5, -10}, {10, 5, 10}, {10, 5, -10}}}, {{{0, 0, -10}, {0, 9, -10}, {0, 9, 10}}}};
  const DrawnGround ground(triangles);
  auto is = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
  bool good = is(ground.Height({3, 1.4f, 2}, 0.02f, 0.6f).value_or(-1), 1) && is(ground.Height({15, 2.3f, 0}, 0.02f, 0.6f).value_or(-1), 2);
  good &= !ground.Height({3, 1.7f, 2}, 0.02f, 0.6f) && !ground.Height({3, 0.9f, 2}, 0.02f, 0.6f) && !ground.Height({40, 1, 0}, 0.02f, 0.6f);
  good &= ground.Covered({-1, 2, 1.5f}) == false && ground.Covered({5, 2, -5}) && !ground.Covered({5, 6, -5}) && !ground.Covered({40, 1, 0});
  // At the edge of the ceiling it stays with what it said.
  int undecided = 0;
  for (float x = 5; x > -8; x -= 0.5f) {
    const bool enters = ground.Covered({x, 2, -5}), stays = ground.Covered({x, 2, -5}, true);
    good &= stays || !enters;
    undecided += stays && !enters;
  }
  good &= undecided > 0;
  SetDown figure;
  good &= is(figure.Next(ground, {3, 1.38f, 2}, 0.01f), 0.38f);
  good &= is(figure.Next(ground, {3.1f, 1.3f, 2}, 0.01f), 0.365f);  // eased
  for (int i = 0; i < 100; ++i) figure.Next(ground, {3, 1.38f, 2}, 0.01f);
  // A jump: it stays down as far as it was, and is so when it lands.
  float y = 1.38f;
  for (int i = 0; i < 40; ++i) figure.Next(ground, {3, y += 0.08f, 2}, 0.01f);
  good &= std::fabs(figure.down - 0.38f) < 0.05f;
  // On a bridge, which is no part of the level: not at all.
  for (int i = 0; i < 100; ++i) figure.Next(ground, {3, 3, 2}, 0.01f);
  good &= is(figure.down, 0);
  std::puts(good ? "ok" : "FAILED");
  return good ? 0 : 1;
}
