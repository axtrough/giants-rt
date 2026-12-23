#pragma once

// Which of the matrices of a frame's meshes is the level's. The level's meshes are in world space and share one; every thing
// has its own, for all its parts. Going by the number of meshes alone, a bolt that fell in front of a wall or Flynn's ship
// was taken for the level now and then, and everything else for something that moves around it: no light, wrong motion.
// Whole frames have all of the level, several times as many meshes as anything else: those are remembered.
// tools/frame_replay/level_view_test.cpp checks it.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

class LevelView {
 public:
  using Key = std::array<uint32_t, 4>;
  using Matrix = std::array<float, 16>;
  struct Seen {
    Key mesh;
    Matrix view;
    bool sky;  // stands around the camera
  };
  struct Found {
    const Seen* seen = nullptr;  // the first with that matrix; null: no meshes at all
    bool sure = false;  // it is one of the level's
    const Seen* sky = nullptr;  // if not sure: one of the sky's, which is turned as the level is
  };

  Found Find(const std::vector<Seen>& meshes, bool whole) {
    struct Votes { std::array<size_t, 3> count = {}; const Seen* first = nullptr; };  // the level's, others, the sky's
    std::map<Matrix, Votes> votes;
    for (const Seen& seen : meshes) {
      Votes& vote = votes[seen.view];
      if (!vote.first) vote.first = &seen;
      ++vote.count[seen.sky ? 2 : !whole && level_.contains(seen.mesh) ? 0 : 1];
    }
    const auto best = std::max_element(votes.begin(), votes.end(), [](const auto& a, const auto& b) { return a.second.count < b.second.count; });
    if (best == votes.end()) return {};
    if (whole) {
      level_.clear();
      for (const Seen& seen : meshes) if (!seen.sky && seen.view == best->first) level_.insert(seen.mesh);
    }
    Found found = {best->second.first, whole || best->second.count[0] > 0};
    const auto sky = std::max_element(votes.begin(), votes.end(), [](const auto& a, const auto& b) { return a.second.count[2] < b.second.count[2]; });
    if (!sky->second.count[2]) return found;
    // Whether it is turned as the level is shows where that is known: some skies may turn by themselves.
    if (found.sure) {
      sky_turned_alike_ = true;
      for (int i = 0; i < 11; ++i) sky_turned_alike_ &= i % 4 == 3 || std::fabs(sky->first[i] - best->first[i]) < 1e-3f;
    } else if (sky_turned_alike_) {
      found.sky = sky->second.first;
    }
    return found;
  }

 private:
  std::set<Key> level_;
  bool sky_turned_alike_ = false;
};
