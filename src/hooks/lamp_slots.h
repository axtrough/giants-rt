#pragma once

// Which of all that glows the rays are aimed at: the shader takes 16. Before, glowing parts of figures and the sky's domes
// came first and each spark of an attack was one of its own: a swing with a sword pushed the candles of a room off the list,
// and the room went dark. tools/frame_replay/lamp_slots_test.cpp checks it.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <vector>

struct Lamp {
  std::array<float, 4> ball;  // of a deformed mesh, radius below 0, not a place, see glowing in shaders/native_light.hlsl
  float brightness;
  std::array<float, 3> through = {};  // of one in a bowl: its light, for what the bowl would hide
  std::array<float, 3> figure = {};   // of a deformed mesh: about where it is
  uint32_t part = 0;                  // and which one of all
  bool deformed() const { return ball[3] < 0; }
  bool hidden() const { return through != std::array<float, 3>{}; }
  std::array<float, 3> at() const { return deformed() ? figure : std::array<float, 3>{ball[0], ball[1], ball[2]}; }
};

class LampSlots {
 public:
  static constexpr size_t kMost = 16;

  // Leaves those to aim at, each where it was in the frame before: what the shader knows of a lamp's way goes by its number,
  // and one that seems to move makes the light around it forget. One without brightness is an empty place. Returns a bit for
  // each that is new.
  uint32_t Choose(std::vector<Lamp>& lamps, const float world_from_view[16]) {
    std::stable_sort(lamps.begin(), lamps.end(), [](const Lamp& a, const Lamp& b) { return Shows(a) > Shows(b); });
    // As much is taken together as is needed for all to fit, and less again only after a while: else balls would jump.
    std::vector<Lamp> chosen;
    const int wanted = reach_;
    while (!Gather(lamps, kReach[reach_], chosen) && reach_ + 1 < int(std::size(kReach))) ++reach_;
    if (reach_ > wanted || !reach_) calm_ = 0;
    else if (std::vector<Lamp> less; !Gather(lamps, kReach[reach_ - 1], less)) calm_ = 0;
    else if (++calm_ > 60) --reach_, calm_ = 0;
    std::array<Lamp, kMost> placed = {};
    std::array<Known, kMost> now = {};
    std::vector<const Lamp*> rest;
    auto put = [&](size_t place, const Lamp& lamp, const std::array<float, 3>& world) {
      placed[place] = lamp;
      now[place] = {world, KindOf(lamp), true};
    };
    auto world_of = [&](const Lamp& lamp) {
      const std::array<float, 3> at = lamp.at();
      std::array<float, 3> world;
      for (int k = 0; k < 3; ++k) world[k] = at[0] * world_from_view[k] + at[1] * world_from_view[4 + k] + at[2] * world_from_view[8 + k] + world_from_view[12 + k];
      return world;
    };
    for (const Lamp& lamp : chosen) {
      const std::array<float, 3> world = world_of(lamp);
      size_t best = kMost;
      float least = 4;  // as far as one goes in a frame, squared
      for (size_t i = 0; i < kMost; ++i) {
        if (now[i].used || !known_[i].used || known_[i].kind != KindOf(lamp)) continue;
        const float away = Square(known_[i].at, world);
        if (away < least) least = away, best = i;
      }
      if (best < kMost) put(best, lamp, world);
      else rest.push_back(&lamp);
    }
    uint32_t fresh = 0;
    for (const Lamp* const lamp : rest) {
      const size_t place = std::find_if(now.begin(), now.end(), [](const Known& one) { return !one.used; }) - now.begin();
      put(place, *lamp, world_of(*lamp));
      fresh |= 1u << place;
    }
    known_ = now;
    size_t count = kMost;
    while (count && !now[count - 1].used) --count;
    lamps.assign(placed.begin(), placed.begin() + count);
    return fresh;
  }

 private:
  // Flames and sparks are many sprites in one place: one ball around those closer than that, times the distance from the
  // camera. The chance of a ray is all this changes, not the light. False: more than fit.
  static constexpr float kReach[] = {0, 0.03f, 0.06f, 0.12f, 0.24f};
  static bool Gather(const std::vector<Lamp>& lamps, float reach, std::vector<Lamp>& chosen) {
    chosen.clear();
    for (const Lamp& lamp : lamps) {
      if (Shows(lamp) <= 0) break;
      float grown = 0;
      const auto same = lamp.deformed() || lamp.hidden() ? chosen.end() : std::find_if(chosen.begin(), chosen.end(), [&](const Lamp& one) {
        grown = std::max(one.ball[3], std::sqrt(Square(one.at(), lamp.at())) + lamp.ball[3]);
        return !one.deformed() && !one.hidden() && grown <= std::max(2 * lamp.ball[3], std::min(reach * std::sqrt(Square(one.at(), {})), 8.0f));
      });
      if (same != chosen.end()) {
        const float power = same->brightness * same->ball[3] * same->ball[3] + lamp.brightness * lamp.ball[3] * lamp.ball[3];
        same->ball[3] = grown;
        same->brightness = power / (grown * grown);
      } else {
        chosen.push_back(lamp);
      }
    }
    // Together they may be more than one that is brighter than each of them.
    std::stable_sort(chosen.begin(), chosen.end(), [](const Lamp& a, const Lamp& b) { return Shows(a) > Shows(b); });
    const bool all = chosen.size() <= kMost || Shows(chosen[kMost]) <= kFaint;
    if (chosen.size() > kMost) chosen.resize(kMost);
    return all;
  }
  static constexpr float kFaint = 2e-3f;  // not worth it: a tenth of the light in a dark cabin
  struct Known {
    std::array<float, 3> at;
    uint32_t kind;
    bool used;
  };
  static uint32_t KindOf(const Lamp& lamp) { return lamp.deformed() ? lamp.part : lamp.hidden(); }
  static float Square(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
  }
  // How much light it brings to where the camera is; what is left out is still met by chance.
  static float Shows(const Lamp& lamp) {
    const float square = std::max(Square(lamp.at(), {}), 1.0f), radius = lamp.ball[3];
    if (radius > 100) return 0;  // the sky's domes: everything is inside of them, and each ray that gets out meets them
    if (lamp.deformed()) return 1000 * lamp.brightness * (radius < -1 ? 0.1f : 1.0f) / square;  // Hot Dog lights the floor he walks on: figures first
    return (lamp.hidden() ? 10 : 1) * lamp.brightness * radius * radius / square;  // the light of the room itself
  }
  std::array<Known, kMost> known_ = {};
  int reach_ = 0, calm_ = 0;
};
