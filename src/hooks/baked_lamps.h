#pragma once

// The lamps a cave was lit with by its artists. They are nowhere in the game's files, only the light they baked into the
// colours of the level's vertices is; how it falls off tells where each of them hung, what colour it has and how strong it is.
// tools/frame_replay/baked_lamps_test.cpp checks it.

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

struct LitPoint {
  std::array<float, 3> at, normal, light;  // light: adds up, not as shown; 1 is the most a vertex can hold
  std::array<bool, 3> cut = {};  // there would be more
};

struct BakedLamp {  // shines down, to the side less and less, and not up
  std::array<float, 3> at, light;  // what a surface that faces it gets from one unit below
  bool all_sides = false;  // shines up as well, as the fire in a bowl on chains
};

// What a lamp of strength 1 there gives to a point. A flat one: the light on floors and walls goes better with that than
// with a bulb's, which gives the walls too much and the floor half.
inline float GivenBy(const std::array<float, 3>& lamp, const LitPoint& point, bool all_sides) {
  float facing = 0, squared = 1e-6f;
  for (int k = 0; k < 3; ++k) {
    const float d = lamp[k] - point.at[k];
    facing += d * point.normal[k];
    squared += d * d;
  }
  if (all_sides) return std::max(facing, 0.0f) / std::sqrt(squared) / (squared + 1);
  const float above = lamp[1] - point.at[1];
  return facing > 0 && above > 0 ? facing * above / squared / (squared + 1) : 0.0f;
}

// all_sides: looks for lamps that shine to all sides. They hang near walls, several in a room, and are fitted to less of it.
inline std::vector<BakedLamp> FindBakedLamps(std::vector<LitPoint> points, bool all_sides) {
  const float kReach = all_sides ? 8.0f : 20.0f;
  constexpr float kFurthest = 30, kAside = 6;  // a lamp is fitted to what is this near, and taken off what is that near
  constexpr size_t kMost = 16, kSample = 2000, kEnough = 8;
  // One that explains less than half of the light around it is a guess, one that lights nothing more than this changes nothing.
  constexpr float kExplains = 0.5f, kWeakest = 0.1f;
  auto mean = [](const std::array<float, 3>& v) { return (v[0] + v[1] + v[2]) / 3; };
  auto apart = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
    return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
  };
  auto given = [all_sides](const std::array<float, 3>& lamp, const LitPoint& point) { return GivenBy(lamp, point, all_sides); };
  std::vector<BakedLamp> lamps;
  if (points.size() < 100) return lamps;
  for (size_t turn = 0; turn < kMost; ++turn) {
    // The place with the most light around it, not just one bright vertex.
    const size_t bright = std::min(points.size(), points.size() / 200 + 20);
    std::partial_sort(points.begin(), points.begin() + bright, points.end(),
                      [&](const LitPoint& a, const LitPoint& b) { return mean(a.light) > mean(b.light); });
    std::array<float, 3> peak = {};
    float most = -1;
    for (size_t i = 0; i < bright; ++i) {
      float sum = 0;
      for (size_t j = 0; j < bright; ++j) if (apart(points[i].at, points[j].at) < 16) sum += mean(points[j].light);
      if (sum > most) most = sum, peak = points[i].at;
    }
    std::vector<const LitPoint*> around;
    for (const LitPoint& point : points) if (apart(point.at, peak) < kReach * kReach) around.push_back(&point);
    const size_t step = around.size() / kSample + 1;
    // The place whose light goes best with what is there: a coarse grid, then finer ones around the best.
    struct Fit { float explains; std::array<float, 3> at, light; };
    std::optional<Fit> best;
    std::array<float, 3> center = {peak[0], peak[1] + 4, peak[2]};
    for (float span = 8, pace = 4; pace >= 0.5f; span = pace, pace /= 2) {
      for (float x = -span; x <= span; x += pace) for (float y = -span; y <= span; y += pace) for (float z = -span; z <= span; z += pace) {
        const std::array<float, 3> at = {center[0] + x, center[1] + y, center[2] + z};
        double n = 0, g = 0, gg = 0, l[4] = {}, gl[4] = {}, ll = 0;  // the fourth: their mean
        for (size_t i = 0; i < around.size(); i += step) {
          const float much = given(at, *around[i]), light = mean(around[i]->light);
          n += 1, g += much, gg += much * much, ll += light * light;
          for (int k = 0; k < 4; ++k) {
            const float one = k < 3 ? around[i]->light[k] : light;
            l[k] += one, gl[k] += one * much;
          }
        }
        const double spread = gg - g * g / n, light_spread = ll - l[3] * l[3] / n, with = gl[3] - g * l[3] / n;
        if (spread <= 1e-12 || light_spread <= 1e-6 * ll || with <= 0) continue;
        const float explains = float(with * with / (spread * light_spread));
        if (best && explains <= best->explains) continue;
        best = {explains, at, {}};
        for (int k = 0; k < 3; ++k) best->light[k] = float(std::max(0.0, (gl[k] - g * l[k] / n) / spread));
      }
      if (!best) return lamps;
      center = best->at;
    }
    // Right under a lamp the light is cut off, far away there is that of other things. So how strong it is, is what most of the
    // vertices say that are as near as can be but not cut off. Its colour is what is seen near it, whiter where it is cut off:
    // a blue lamp whose floor the artists saw white is not to make brown planks blue.
    float strongest = 0;
    for (const LitPoint* point : around) strongest = std::max(strongest, given(best->at, *point));
    std::array<float, 3> seen = {};
    for (const LitPoint* point : around) if (given(best->at, *point) >= 0.2f * strongest) for (int k = 0; k < 3; ++k) seen[k] += point->light[k];
    for (float near_by = 0.3f; near_by > 0.05f; near_by /= 2) {
      std::array<std::vector<float>, 3> says;
      std::array<float, 3> strength = {};
      for (const LitPoint* point : around) {
        const float much = given(best->at, *point);
        if (much < near_by * strongest) continue;
        for (int k = 0; k < 3; ++k) if (!point->cut[k]) says[k].push_back(point->light[k] / much);
      }
      if (says[0].size() < kEnough || says[1].size() < kEnough || says[2].size() < kEnough) continue;
      for (int k = 0; k < 3; ++k) {
        std::nth_element(says[k].begin(), says[k].begin() + says[k].size() / 2, says[k].end());
        strength[k] = says[k][says[k].size() / 2];
      }
      for (int k = 0; k < 3; ++k) best->light[k] = seen[k] * mean(strength) / std::max(mean(seen), 1e-6f);
      break;
    }
    const bool far_off = all_sides && strongest < 0.01f;  // ten units from all it lights: a guess, and a glaring one
    if (best->explains < kExplains || far_off || mean(best->light) * strongest < kWeakest) {  // something else lit this place: look elsewhere
      for (LitPoint& point : points) if (apart(point.at, peak) < kAside * kAside) point.light = {};
      continue;
    }
    lamps.push_back({best->at, best->light, all_sides});
    for (LitPoint& point : points) {
      if (apart(point.at, best->at) > kFurthest * kFurthest) continue;
      const float much = given(best->at, point);
      for (int k = 0; k < 3; ++k) point.light[k] = std::max(0.0f, point.light[k] - much * best->light[k]);
    }
  }
  return lamps;
}

// How much of the differences in the light of all points comes from these lamps, 0 to 1.
inline float Explained(const std::vector<LitPoint>& points, const std::vector<BakedLamp>& lamps) {
  double n = 0, g = 0, gg = 0, l = 0, ll = 0, gl = 0;
  for (const LitPoint& point : points) {
    float light = 0, much = 0;
    for (int k = 0; k < 3; ++k) {
      float sum = 0;
      for (const BakedLamp& lamp : lamps) sum += lamp.light[k] * GivenBy(lamp.at, point, lamp.all_sides);
      much += std::min(sum, 1.0f) / 3, light += point.light[k] / 3;
    }
    n += 1, g += much, gg += much * much, l += light, ll += light * light, gl += much * light;
  }
  const double spread = (gg - g * g / n) * (ll - l * l / n), with = gl - g * l / n;
  return with > 0 && spread > 0 ? float(with * with / spread) : 0;
}

// Most rooms are lit from above. Where that explains less than half of the light and lamps that shine to all sides more, it
// is those. In the rooms seen so far it was 0.63 to 0.83 against 0 and the other way round.
inline std::vector<BakedLamp> FindBakedLamps(const std::vector<LitPoint>& points) {
  std::vector<BakedLamp> lamps = FindBakedLamps(points, false);
  if (Explained(points, lamps) >= 0.5f) return lamps;
  std::vector<BakedLamp> others = FindBakedLamps(points, true);
  return Explained(points, others) >= 0.5f ? others : lamps;
}
