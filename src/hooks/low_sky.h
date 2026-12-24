// Which draws of a frame are its sky, by where the game puts them in the depth range.

#pragma once

#include <algorithm>

// In most levels the sky is at 1, the very end, and what begins at 0.99 is a layer of rocks before it. On Flynn's ship
// in flight the sky itself begins at 0.99. Taken for rocks, that dome stood before the sun, and the deck, without a sky,
// was a cavern, in which there is no sun at all.
constexpr float kSkyDepth = 0.995f;

template <typename Draw>
bool InLowSky(const Draw& draw) {
  return draw.projection[11] != 0 && draw.depth_offset > 0.98f && draw.depth_offset <= kSkyDepth;
}

template <typename Draw>
bool InSky(const Draw& draw) {
  return draw.projection[11] != 0 && draw.depth_offset > kSkyDepth;
}

// Of a frame with all there is of the level: whether its sky is the one at 0.99.
template <typename Draws>
bool HasLowSky(const Draws& draws) {
  return std::none_of(draws.begin(), draws.end(), [](const auto& draw) { return InSky(draw); }) &&
         std::any_of(draws.begin(), draws.end(), [](const auto& draw) { return InLowSky(draw); });
}

// Puts such a sky where all others are, and as they are without depth of its own.
template <typename Draws>
void RaiseLowSky(Draws& draws) {
  if (!HasLowSky(draws)) return;
  for (auto& draw : draws) {
    if (!InLowSky(draw)) continue;
    draw.depth_offset = 1;
    draw.depth_scale = 0;
    draw.depth_control &= ~4u;
  }
}
