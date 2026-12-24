#pragma once

// The lamps a cave was lit with by its artists. They are nowhere in the game's files, only the light they baked into the
// colours of the level's vertices is; how it falls off tells where each of them hung, what colour it has and how strong it is.
// tools/frame_replay/baked_lamps_test.cpp checks it.

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <optional>
#include <tuple>
#include <vector>

struct LitPoint {
  std::array<float, 3> at, normal, light;  // light: adds up, not as shown; 1 is the most a vertex can hold
  std::array<bool, 3> cut = {};  // there would be more
  bool pictured = false;  // from light_picture.h, as many everywhere: the vertices of sofas outvote a whole floor
};

struct BakedLamp {  // shines down, to the side less and less, and not up
  std::array<float, 3> at, light;  // what a surface that faces it gets from one unit below
  bool all_sides = false;  // shines up as well, as the fire in a bowl on chains
  float below = 1;  // how much of its light the bowl lets through to the floor
  float shown = 1;  // how far it has come up since it was found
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
  // Bowls on chains overlap: beside its neighbours one of six explained 0.36, what was none 0.30 at most.
  const float kExplains = all_sides ? 0.33f : 0.5f;
  constexpr float kWeakest = 0.1f;
  auto mean = [](const std::array<float, 3>& v) { return (v[0] + v[1] + v[2]) / 3; };
  auto apart = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
    return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
  };
  auto given = [all_sides](const std::array<float, 3>& lamp, const LitPoint& point) { return GivenBy(lamp, point, all_sides); };
  std::vector<BakedLamp> lamps;
  if (points.size() < 100) return lamps;
  // The game hands the meshes over in another order at every visit; the same room is to get the same lamps.
  if (all_sides) std::sort(points.begin(), points.end(), [](const LitPoint& a, const LitPoint& b) { return std::tie(a.at, a.normal, a.light) < std::tie(b.at, b.normal, b.light); });
  for (size_t turn = 0; turn < kMost; ++turn) {
    // The place with the most light around it, not just one bright vertex.
    const size_t bright = std::min(points.size(), points.size() / 200 + 20);
    std::vector<LitPoint> brightest;
    if (all_sides) {  // of the many that are equally bright some from everywhere
      std::vector<float> lights;
      for (const LitPoint& point : points) lights.push_back(mean(point.light));
      std::nth_element(lights.begin(), lights.begin() + (bright - 1), lights.end(), std::greater<>());
      const float least = lights[bright - 1];
      for (const LitPoint& point : points) if (mean(point.light) >= least) brightest.push_back(point);
      const size_t pace = brightest.size() / 1000 + 1;
      for (size_t i = 0; i * pace < brightest.size(); ++i) brightest[i] = brightest[i * pace];
      brightest.resize((brightest.size() + pace - 1) / pace);
    } else {
      std::partial_sort(points.begin(), points.begin() + bright, points.end(),
                        [&](const LitPoint& a, const LitPoint& b) { return mean(a.light) > mean(b.light); });
      brightest.assign(points.begin(), points.begin() + bright);
    }
    std::array<float, 3> peak = {};
    float most = -1;
    for (const LitPoint& one : brightest) {
      float sum = 0;
      for (const LitPoint& other : brightest) if (apart(one.at, other.at) < 16) sum += mean(other.light);
      if (sum > most) most = sum, peak = one.at;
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

// How much of each lamp comes through its bowl, by the light in the picture of the floor. In Persephone's room the big one with
// holes lights the walkway and the small ones hardly more than what is right beside them: with the same of all seven there,
// nobody had a shadow. By the sum of the errors and not their squares, or a few bright places at a door decide.
inline void FindBelow(const std::vector<LitPoint>& points, std::vector<BakedLamp>& lamps) {
  constexpr float kReach = 30, kUnder = 3, kShade = 0.01f;  // darker is what other things keep the light from
  const size_t count = lamps.size();
  std::vector<std::vector<float>> floor;  // of each point: what each lamp gives, then what there is
  for (const LitPoint& point : points) {
    const float there = (point.light[0] + point.light[1] + point.light[2]) / 3;
    if (!point.pictured || point.normal[1] < 0.9f || there < kShade || point.cut[0] || point.cut[1] || point.cut[2]) continue;
    std::vector<float> row;
    bool under = false;
    for (const BakedLamp& lamp : lamps) {
      const bool reached = lamp.at[1] - point.at[1] > kUnder && std::hypot(lamp.at[0] - point.at[0], lamp.at[1] - point.at[1], lamp.at[2] - point.at[2]) < kReach;
      row.push_back(reached ? (lamp.light[0] + lamp.light[1] + lamp.light[2]) / 3 * GivenBy(lamp.at, point, true) : 0);
      under |= reached;
    }
    row.push_back(there);
    if (under) floor.push_back(std::move(row));
  }
  if (floor.size() < 100) return;
  std::vector<double> times(count, 1.0);
  for (int turn = 0; turn < 30; ++turn) {
    std::vector<double> both(count * (count + 1));
    for (const auto& row : floor) {
      double off = row[count];
      for (size_t i = 0; i < count; ++i) off -= times[i] * row[i];
      const double weight = 1 / std::max(std::fabs(off), 0.01);
      for (size_t i = 0; i < count; ++i) for (size_t k = 0; k <= count; ++k) both[i * (count + 1) + k] += weight * row[i] * row[k];
    }
    for (int step = 0; step < 60; ++step) for (size_t i = 0; i < count; ++i) {
      const double* line = &both[i * (count + 1)];
      double wanted = line[count];
      for (size_t k = 0; k < count; ++k) if (k != i) wanted -= times[k] * line[k];
      if (line[i] > 1e-9) times[i] = std::clamp(wanted / line[i], 0.02, 3.0);  // never 0: the renderer knows a hidden lamp by it
    }
  }
  for (size_t i = 0; i < count; ++i) lamps[i].below = float(times[i]);
}

// Most rooms are lit from above. Where that explains less than half of the light and lamps that shine to all sides more, it
// is those. In the rooms seen so far it was 0.63 to 0.83 against 0 and the other way round.
inline std::vector<BakedLamp> FindBakedLamps(const std::vector<LitPoint>& points) {
  std::vector<BakedLamp> lamps = FindBakedLamps(points, false);
  if (Explained(points, lamps) >= 0.5f) return lamps;
  std::vector<BakedLamp> others = FindBakedLamps(points, true);
  if (Explained(points, others) < 0.5f) return lamps;
  // What lies nearest is the bowl itself and its chains, which are painted white-hot: how strong these lamps are and in which
  // colour, the rest of the room says, all of them together.
  std::array<double, 3> n = {}, g = {}, gg = {}, l = {}, gl = {};
  for (const LitPoint& point : points) {
    std::array<float, 3> sum = {};
    float nearest = 1e30f;
    for (const BakedLamp& lamp : others) {
      const float much = GivenBy(lamp.at, point, true);
      for (int k = 0; k < 3; ++k) sum[k] += lamp.light[k] * much;
      nearest = std::min(nearest, std::hypot(lamp.at[0] - point.at[0], lamp.at[1] - point.at[1], lamp.at[2] - point.at[2]));
    }
    if (nearest < 3 || nearest > 12) continue;
    for (int k = 0; k < 3; ++k) if (!point.cut[k]) n[k] += 1, g[k] += sum[k], gg[k] += sum[k] * sum[k], l[k] += point.light[k], gl[k] += point.light[k] * sum[k];
  }
  for (int k = 0; k < 3; ++k) {  // beside light that is the same everywhere
    const double spread = gg[k] * n[k] - g[k] * g[k];
    if (spread > 1e-9) for (BakedLamp& lamp : others) lamp.light[k] *= float(std::clamp((gl[k] * n[k] - g[k] * l[k]) / spread, 0.2, 6.0));
  }
  FindBelow(points, others);
  return others;
}

// The lamps of a glowing mesh, which can be several bulbs or a tube, taken as a row of them: how strong its artists saw them, by the
// light around. A bulb sits in a wall, which it would hardly light itself; they had their lamp in front of it. None if that
// makes more than a dozen: something else that glows.
inline std::vector<BakedLamp> BulbsOf(const std::vector<std::array<float, 3>>& mesh, const std::vector<LitPoint>& points) {
  constexpr float kSmall = 1, kApart = 1.5f, kNear = 3, kLights = 6, kBefore = 1;
  constexpr size_t kMost = 12;
  auto apart = [](const std::array<float, 3>& a, const std::array<float, 3>& b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); };
  struct Bulb { std::array<float, 3> low, high; };
  std::vector<Bulb> bulbs;
  for (const auto& at : mesh) {
    auto bulb = std::find_if(bulbs.begin(), bulbs.end(), [&](const Bulb& b) { return apart(at, {(b.low[0] + b.high[0]) / 2, (b.low[1] + b.high[1]) / 2, (b.low[2] + b.high[2]) / 2}) < kApart; });
    if (bulb == bulbs.end()) {
      if (bulbs.size() == kMost) return {};
      bulbs.push_back({at, at});
      continue;
    }
    for (int k = 0; k < 3; ++k) bulb->low[k] = std::min(bulb->low[k], at[k]), bulb->high[k] = std::max(bulb->high[k], at[k]);
  }
  std::vector<BakedLamp> lamps;
  for (const Bulb& bulb : bulbs) {
    BakedLamp lamp = {{}, {}, true};
    std::array<float, 3> out = {};
    for (int k = 0; k < 3; ++k) {
      if (bulb.high[k] - bulb.low[k] > 2 * kSmall) return {};
      lamp.at[k] = (bulb.low[k] + bulb.high[k]) / 2;
    }
    for (const LitPoint& point : points) if (apart(point.at, lamp.at) < kNear) for (int k = 0; k < 3; ++k) out[k] += point.normal[k] * (point.light[0] + point.light[1] + point.light[2]);
    const float length = std::max(std::hypot(out[0], out[1], out[2]), 1e-6f);
    for (int k = 0; k < 3; ++k) lamp.at[k] += kBefore * out[k] / length;
    float given = 0;
    for (const LitPoint& point : points) {
      if (apart(point.at, lamp.at) > kLights) continue;
      const float much = GivenBy(lamp.at, point, true);
      for (int k = 0; k < 3; ++k) lamp.light[k] += much * point.light[k];
      given += much * much;
    }
    if (given <= 0) return {};
    for (float& one : lamp.light) one /= given;
    lamps.push_back(lamp);
  }
  // Each of them took the light of its neighbours for its own.
  float with = 0, all = 0;
  for (const LitPoint& point : points) {
    std::array<float, 3> sum = {};
    for (const BakedLamp& lamp : lamps) if (apart(point.at, lamp.at) < kLights) for (int k = 0; k < 3; ++k) sum[k] += lamp.light[k] * GivenBy(lamp.at, point, true);
    for (int k = 0; k < 3; ++k) with += sum[k] * point.light[k], all += sum[k] * sum[k];
  }
  if (all > 0) for (BakedLamp& lamp : lamps) for (float& one : lamp.light) one *= with / all;
  return lamps;
}

// What walls and ceilings around there have beside the light of these lamps, on average: the room's own, as the blue of an
// evening. Not the floor, which is under the lamps: what they fail to explain is most there. None where much of it is white-hot:
// around fires in bowls the bowls and their curtains would be all of it, 0.29 of the points there against 0.01 elsewhere.
inline std::array<float, 3> LeftBy(const std::vector<LitPoint>& points, const std::vector<BakedLamp>& lamps, const std::array<float, 3>& camera) {
  constexpr float kAround = 22, kBelow = 12, kAbove = 4;
  std::array<float, 3> sum = {};
  int count = 0, hot = 0;
  for (const LitPoint& point : points) {
    if (point.normal[1] > 0.5f || std::hypot(point.at[0] - camera[0], point.at[2] - camera[2]) > kAround ||
        point.at[1] < camera[1] - kBelow || point.at[1] > camera[1] + kAbove) continue;
    for (int k = 0; k < 3; ++k) {
      float rest = point.light[k];
      for (const BakedLamp& lamp : lamps) rest -= lamp.light[k] * GivenBy(lamp.at, point, lamp.all_sides);
      sum[k] += std::max(rest, 0.0f);
    }
    ++count;
    hot += point.cut[0] || point.cut[1] || point.cut[2];
  }
  if (count < 100 || hot * 10 > count) return {};
  for (float& one : sum) one /= count;
  return sum;
}
