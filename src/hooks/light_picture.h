#pragma once

// The light the artists saw on floors and carpets that have it in a second picture instead of in their vertices, as points for
// baked_lamps.h: without those nothing told how bright the carpet of Persephone's room is, and it was nearly black.
// tools/frame_replay/light_picture_test.cpp checks it.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "baked_lamps.h"

struct LightPicture {
  uint32_t columns = 0, rows = 0;
  std::vector<std::array<float, 3>> colors;  // of each block of 4 by 4 texels, 0 to 1 as shown

  std::array<float, 3> At(float u, float v) const {
    const auto place = [](float at, uint32_t count) { return std::min(uint32_t((at - std::floor(at)) * count), count - 1); };
    return colors[place(v, rows) * columns + place(u, columns)];
  }
};

struct PicturedCorner {
  std::array<float, 3> at, normal;
  float u, v;
};

// Points so far apart over a triangle, at least one, in its middle.
inline void AddLitPoints(const LightPicture& picture, const std::array<PicturedCorner, 3>& corners, std::vector<LitPoint>& points, float apart = 2, int most = 7) {
  float longest = 0;
  for (int i = 0; i < 3; ++i) {
    const auto &a = corners[i].at, &b = corners[(i + 1) % 3].at;
    longest = std::max(longest, std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]));
  }
  if (picture.colors.empty() || !(longest < 1e4f)) return;
  // shortcut: at most 28 a triangle; more if a level has floors of triangles longer than 14 units.
  const int parts = std::clamp(int(longest / apart), 1, most);
  for (int i = 0; i < parts; ++i) for (int j = 0; i + j < parts; ++j) {
    const float a = (i + 1 / 3.0f) / parts, b = (j + 1 / 3.0f) / parts, share[3] = {a, b, 1 - a - b};
    LitPoint point = {};
    point.pictured = true;
    float u = 0, v = 0;
    for (int k = 0; k < 3; ++k) {
      for (int c = 0; c < 3; ++c) point.at[c] += share[k] * corners[k].at[c], point.normal[c] += share[k] * corners[k].normal[c];
      u += share[k] * corners[k].u, v += share[k] * corners[k].v;
    }
    const std::array<float, 3> color = picture.At(u, v);
    for (int c = 0; c < 3; ++c) point.light[c] = std::pow(color[c], 2.2f), point.cut[c] = point.light[c] > 0.98f;
    points.push_back(point);
  }
}
