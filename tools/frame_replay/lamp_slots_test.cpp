// Checks src/hooks/lamp_slots.h: clang++ -std=c++20 tools/frame_replay/lamp_slots_test.cpp

#include "../../src/hooks/lamp_slots.h"

#include <cmath>
#include <cstdio>

int main() {
  const float world_from_view[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 0, 0, 1};
  // A room as Flynn's cabin: six lamps in it, domes of the sky, a figure whose parts glow.
  std::vector<Lamp> room;
  for (int i = 0; i < 6; ++i) room.push_back({{8.0f * i - 20, 5, -20, 0.52f}, 50, {-1, -1, -1}});
  for (int i = 0; i < 6; ++i) room.push_back({{-122, -367, -202, 1600.0f + i}, 0.02f});
  for (uint32_t i = 0; i < 7; ++i) room.push_back({{0, 0, -1, -2}, 0.1f + 0.1f * i, {}, {0, -2, -15}, 8 + i});
  LampSlots slots;
  std::vector<Lamp> first = room;
  bool good = slots.Choose(first, world_from_view) == (1u << 13) - 1 && first.size() == 13;
  auto hidden = [](const std::vector<Lamp>& lamps) { return std::count_if(lamps.begin(), lamps.end(), [](const Lamp& one) { return one.hidden(); }); };
  good &= hidden(first) == 6;
  // An attack: forty bright sparks, all in one place. They are one lamp as bright as all, and all others stay where they were.
  std::vector<Lamp> attack = room;
  for (int i = 0; i < 40; ++i) attack.insert(attack.begin(), {{-2, -2, -15, 1.9f - 0.02f * i}, 11});
  good &= slots.Choose(attack, world_from_view) == 1u << 13 && attack.size() == 14 && hidden(attack) == 6 && attack[13].brightness > 250;
  for (size_t i = 0; i < first.size(); ++i) good &= attack[i].at() == first[i].at() && attack[i].part == first[i].part;
  // One goes out: its place stays empty, no other one moves up.
  std::vector<Lamp> less = room;
  less.erase(less.begin());
  good &= slots.Choose(less, world_from_view) == 0 && hidden(less) == 5 && std::count_if(less.begin(), less.end(), [](const Lamp& one) { return one.brightness == 0; }) == 1;
  // The sparks of a hologram all over a table: together they leave a place for a candle that is fainter than each of them.
  std::vector<Lamp> table = room;
  table.push_back({{-34.8f, 12, -45, 37}, 0.3f});  // a glow as large as the room is not the candle in it
  for (int i = 0; i < 30; ++i) table.push_back({{8 + 0.5f * float(i % 6), 1 + 0.5f * float(i / 6), -25, 0.3f}, 90});
  table.push_back({{-12.5f, 6, -17.5f, 0.4f}, 9});
  slots.Choose(table, world_from_view);
  good &= hidden(table) == 6 && std::any_of(table.begin(), table.end(), [](const Lamp& one) { return one.ball[0] == -12.5f; });
  // Hot Dog among the great crystals of a cavern: he stays.
  std::vector<Lamp> cavern;
  for (int i = 0; i < 30; ++i) cavern.push_back({{30.0f * float(i % 6) - 70, 5, -40 - 40.0f * float(i / 6), 12}, 8.7f});
  cavern.push_back({{0, 0, -1, -1}, 0.7f, {}, {0, -4, -20}, 80});
  slots.Choose(cavern, world_from_view);
  good &= std::any_of(cavern.begin(), cavern.end(), [](const Lamp& one) { return one.deformed(); });
  // More than there are places: never more than sixteen.
  std::vector<Lamp> many;
  for (int i = 0; i < 50; ++i) many.push_back({{4.0f * i, 0, -30, 1}, 5});
  slots.Choose(many, world_from_view);
  good &= many.size() == LampSlots::kMost;
  std::puts(good ? "ok" : "FAILED");
  return good ? 0 : 1;
}
