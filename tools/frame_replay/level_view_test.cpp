// clang++ -std=c++20 -O2 level_view_test.cpp -o level_view_test.exe
#include "../../src/hooks/level_view.h"

#include <cstdio>

int main() {
  auto turned = [](float by) { LevelView::Matrix m = {}; m[0] = by; return m; };
  std::vector<LevelView::Seen> whole, wall, ship;
  for (uint32_t i = 0; i < 400; ++i) whole.push_back({{i, 10, 0, 30}, turned(1), false});
  for (uint32_t i = 0; i < 70; ++i) whole.push_back({{1000 + i, 10, 0, 30}, turned(2), false}), ship.push_back({{1000 + i, 10, 0, 30}, turned(5), false});
  for (uint32_t i = 0; i < 500; ++i) whole.push_back({{2000 + i, 4, 0, 6}, turned(0), true});
  // Close to a wall: one mesh of the level, a bolt in three parts, the sky.
  wall.push_back({{7, 10, 0, 30}, turned(3), false});
  for (uint32_t i = 0; i < 3; ++i) wall.push_back({{3000 + i, 98, 0, 432}, turned(4), false});
  for (uint32_t i = 0; i < 30; ++i) wall.push_back({{2000 + i, 4, 0, 6}, turned(0), true});

  LevelView view;
  bool good = !view.Find({}, false).seen;
  auto found = view.Find(wall, false);
  good &= found.seen && found.seen->view == turned(4) && !found.sure;  // nothing known yet: a guess, but never the sky
  found = view.Find(whole, true);
  good &= found.seen && found.seen->view == turned(1) && found.sure;
  found = view.Find(wall, false);
  good &= found.seen && found.seen->view == turned(3) && found.sure;
  found = view.Find(ship, false);  // nothing of the level in the picture
  good &= found.seen && found.seen->view == turned(5) && !found.sure;
  good &= !found.sky;  // no sky in it
  // The sky is turned as the level in one frame: it is to be trusted in the next, where only the ship is there.
  std::vector<LevelView::Seen> open = {{{7, 10, 0, 30}, turned(3), false}, {{2000, 4, 0, 6}, turned(3), true}};
  open[1].view[12] = 9;  // its place does not count
  ship.push_back({{2000, 4, 0, 6}, turned(6), true});
  good &= !view.Find(ship, false).sky;
  good &= view.Find(open, false).sure;
  found = view.Find(ship, false);
  good &= found.seen->view == turned(5) && !found.sure && found.sky && found.sky->view == turned(6);
  open[1].view = turned(8);  // one that turns by itself
  view.Find(open, false);
  good &= !view.Find(ship, false).sky;
  std::puts(good ? "ok" : "FAILED");
  return good ? 0 : 1;
}
