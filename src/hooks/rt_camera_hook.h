#pragma once

#include <cstdint>

// Called by UltrawideFovHook at each call of the perspective builder sub_822D0240, with the
// arguments the game passed (before any ultrawide change): r3 = the projection matrix it fills.
void RtCameraObserve(uint32_t projection_matrix, double fov_h, double fov_v, double aspect);
