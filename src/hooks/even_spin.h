// Keeps what the game's scripts turn by a fixed angle each frame at the speed it has on the console, 30 frames a second.
#pragma once

#include <algorithm>
#include <cmath>

// One angle of one object.
struct EvenSpin {
  static constexpr int kSure = 4;
  double frame = -1;  // the time of the last frame it was turned in
  float turn = 0, step = 0;
  int same = 0;  // how often the turn was the same though the frame took longer or shorter

  // What to turn it by. time: any number that is another one in each frame; now: how long this frame is, in seconds.
  // A script that does look at the time turns by more in a longer frame, and is left alone.
  float Next(float wanted, float now, double time) {
    const bool twice = time == frame;
    // The angle itself is rounded to 1/32768 degree near 360.
    const bool alike = !twice && std::fabs(wanted - turn) < 0.0002f && std::fabs(wanted) > 0.01f;
    if (!alike) same = 0;
    else if (std::fabs(now - step) > 0.03f * step) same = std::min(same + 1, kSure);
    frame = time, turn = wanted, step = now;
    return same < kSure ? wanted : wanted * std::min(now * 30, 2.0f);
  }
};
