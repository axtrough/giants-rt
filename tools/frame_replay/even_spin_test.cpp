// Turns by a fixed angle a frame come out the same at any frame rate; turns that follow the time are left alone.
#include "../../src/hooks/even_spin.h"

#include <cstdio>

static float Turned(int rate, bool follows_time) {
  EvenSpin spin;
  float angle = 0;
  double time = 0;
  for (int i = 0; i < rate * 20; ++i) {
    const float step = (i % 3 ? 1.0f : 1.2f) / rate;
    time += step;
    const float by = follows_time ? 90 * step : 0.3f, turn = spin.Next(by, step, time);
    if (follows_time && turn != by) return -1;
    if (time > 10) angle += turn;
  }
  return angle / float(time - 10);
}

int main() {
  for (int rate : {30, 60, 120, 240}) {
    const float speed = Turned(rate, false);
    std::printf("%d: %.2f degrees a second\n", rate, speed);
    if (std::fabs(speed - 9) > 0.1f || Turned(rate, true) < 0) return 1;
  }
}
