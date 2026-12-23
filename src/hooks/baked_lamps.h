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
  std::array<float, 3> at, normal, light;  // light: adds up, not as shown
};

struct BakedLamp {
  std::array<float, 3> at, light;  // what a surface that faces it gets from one unit away
};

inline std::vector<BakedLamp> FindBakedLamps(std::vector<LitPoint> points) {
  constexpr float kReach = 20, kFurthest = 30;  // a lamp is fitted to what is this near, and taken off what is that near
  constexpr size_t kMost = 8, kSample = 2000;
  // One that explains less than half of the light around it is a guess, one this weak changes nothing.
  constexpr float kExplains = 0.5f, kWeakest = 3;
  auto mean = [](const std::array<float, 3>& v) { return (v[0] + v[1] + v[2]) / 3; };
  auto apart = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
    return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
  };
  // What a lamp of strength 1 there gives to a point.
  auto given = [](const std::array<float, 3>& lamp, const LitPoint& point) {
    float facing = 0, squared = 1e-6f;
    for (int k = 0; k < 3; ++k) {
      const float d = lamp[k] - point.at[k];
      facing += d * point.normal[k];
      squared += d * d;
    }
    return facing > 0 ? facing / std::sqrt(squared) / (squared + 1) : 0.0f;
  };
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
        if (spread <= 1e-12 || light_spread <= 1e-12 || with <= 0) continue;
        const float explains = float(with * with / (spread * light_spread));
        if (best && explains <= best->explains) continue;
        best = {explains, at, {}};
        for (int k = 0; k < 3; ++k) best->light[k] = float(std::max(0.0, (gl[k] - g * l[k] / n) / spread));
      }
      if (!best) return lamps;
      center = best->at;
    }
    if (best->explains >= kExplains && mean(best->light) >= kWeakest) lamps.push_back({best->at, best->light});
    for (LitPoint& point : points) {
      if (apart(point.at, best->at) > kFurthest * kFurthest) continue;
      const float much = given(best->at, point);
      for (int k = 0; k < 3; ++k) point.light[k] = std::max(0.0f, point.light[k] - much * best->light[k]);
    }
  }
  return lamps;
}
