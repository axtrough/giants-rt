#pragma once

// The ground as it is drawn. The one the game walks its figures on is another, coarser mesh, which lies up to 0.4 above it
// (Bash in the third level: 0.38). The game hides that with a round shadow at the figure's feet; the traced shadow falls on
// the ground that is seen, and the figure floats. The renderer fills this in, ground_hook.cpp sets the figures down.
// tools/frame_replay/drawn_ground_test.cpp checks it.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

class DrawnGround {
 public:
  using Point = std::array<float, 3>;
  using Triangle = std::array<Point, 3>;

  // Of these those that one can stand on.
  explicit DrawnGround(const std::vector<Triangle>& triangles) {
    for (const Triangle& t : triangles) {
      const Point u = {t[1][0] - t[0][0], t[1][1] - t[0][1], t[1][2] - t[0][2]}, v = {t[2][0] - t[0][0], t[2][1] - t[0][1], t[2][2] - t[0][2]};
      const Point across = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
      if (!(std::fabs(across[1]) > 0.5f * std::hypot(across[0], across[1], across[2]))) continue;
      const uint32_t number = uint32_t(triangles_.size());
      triangles_.push_back(t);
      const auto [left, right] = std::minmax({t[0][0], t[1][0], t[2][0]});
      const auto [front, back] = std::minmax({t[0][2], t[1][2], t[2][2]});
      for (int x = Cell(left); x <= Cell(right); ++x) for (int z = Cell(front); z <= Cell(back); ++z) cells_[Key(x, z)].push_back(number);
    }
  }

  // The highest one at that place from down below it to up above it.
  std::optional<float> Height(const Point& at, float up, float down) const {
    std::optional<float> found;
    const auto cell = cells_.find(Key(Cell(at[0]), Cell(at[2])));
    if (cell == cells_.end()) return found;
    for (const uint32_t number : cell->second) {
      const auto& [a, b, c] = triangles_[number];
      const float whole = (b[0] - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (b[2] - a[2]);
      const float u = ((at[0] - a[0]) * (c[2] - a[2]) - (c[0] - a[0]) * (at[2] - a[2])) / whole;
      const float v = ((b[0] - a[0]) * (at[2] - a[2]) - (at[0] - a[0]) * (b[2] - a[2])) / whole;
      if (!(u >= 0 && v >= 0 && u + v <= 1)) continue;
      const float height = a[1] + u * (b[1] - a[1]) + v * (c[1] - a[1]);
      if (height <= at[1] + up && height >= at[1] - down && (!found || height > *found)) found = height;
    }
    return found;
  }

  // Whether there is a ceiling over that place: over most of what lies around it, not just a branch or a gate. It was over
  // all of it in the rooms of Flynn's ship and over nothing in the other 28 scenes saved so far, caves among them, which the
  // game leaves open for the camera. was: what it said the last time. It takes more to change that than a camera or a figure
  // that sways: standing still, the lamps of a room there went out and on again every few seconds.
  bool Covered(const Point& at, bool was = false) const {
    constexpr float kStep = 2, kHighest = 60;
    int covered = 0;
    for (int x = -2; x <= 2; ++x) for (int z = -2; z <= 2; ++z) covered += Height({at[0] + x * kStep, at[1] + 0.5f, at[2] + z * kStep}, kHighest, 0).has_value();
    return covered > (was ? 12 : 20);
  }

 private:
  static int Cell(float at) { return int(std::floor(at / 4)); }
  static uint64_t Key(int x, int z) { return uint64_t(uint32_t(x)) << 32 | uint32_t(z); }
  std::vector<Triangle> triangles_;
  std::unordered_map<uint64_t, std::vector<uint32_t>> cells_;
};

// How far one figure is set down, eased.
struct SetDown {
  static constexpr float kMost = 0.6f;  // more is not the ground it stands on
  float down = 0, height = 0;
  bool fresh = true;

  // seconds: since the last time.
  float Next(const DrawnGround& ground, const DrawnGround::Point& at, float seconds) {
    const auto drawn = ground.Height(at, 0.02f, kMost);
    // In a jump it keeps what it had, or it would rise and sink again on the way.
    const bool flies = !fresh && std::fabs(at[1] - height) > 2 * seconds;
    const float wanted = drawn ? std::max(at[1] - *drawn, 0.0f) : flies ? down : 0;
    const float step = 1.5f * seconds;
    down = fresh ? wanted : std::clamp(wanted, down - step, down + step);
    height = at[1];
    fresh = false;
    return down;
  }
};

// What the renderer knows, for the game's thread.
struct SeenGround {
  std::mutex mutex;
  std::shared_ptr<const DrawnGround> ground;  // none: no level
  std::vector<DrawnGround::Point> figures;  // where those with bones stand
  static SeenGround& Get() {
    static SeenGround seen;
    return seen;
  }
};
