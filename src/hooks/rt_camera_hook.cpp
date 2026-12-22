// The scene camera for the ray traced shadows (rexglue-sdk rt_camera.h).
//
// What is known: the perspective builder sub_822D0240 gets its FOV, aspect and the matrix it fills
// at four calls (ultrawide_hook.cpp). What is not: where the view matrix is. The game's camera
// object very likely holds it near the projection matrix, so with rt_camera_scan on this logs
// every 4x4 block within 1 KB of each projection matrix that looks like a rigid transform
// (orthonormal 3x3, translation, 0 0 0 1 on one side). Pick the one that moves with the camera in
// a play test and set rt_camera_matrix_ptr (the projection matrix's address, as logged) and
// rt_camera_view_offset (the block's offset from it); from then on the camera is set from that
// block every time the builder is called.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "rt_camera_hook.h"

#include <rex/cvar.h>
#include <rex/graphics/rt_camera.h>
#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/memory/utils.h>
#include <rex/system/kernel_state.h>

REXCVAR_DEFINE_BOOL(rt_camera_scan, false, "Graphics",
                    "Log candidate camera matrices near the projection matrices the game builds");
REXCVAR_DEFINE_STRING(rt_camera_matrix_ptr, "", "Graphics",
                      "Guest address (hex) of the projection matrix of the main camera, as logged "
                      "by rt_camera_scan");
REXCVAR_DEFINE_INT32(rt_camera_view_offset, 0x7fffffff, "Graphics",
                     "Byte offset from that matrix to the camera's 4x4 matrix (0x7fffffff: not set)");
REXCVAR_DEFINE_BOOL(rt_camera_is_view, true, "Graphics",
                    "That matrix is the view matrix (world to camera), not the camera's placement");
REXCVAR_DEFINE_BOOL(rt_camera_transposed, false, "Graphics",
                    "That matrix is stored for column vectors (translation in the last column)");
REXCVAR_DEFINE_DOUBLE(rt_camera_forward_sign, 1.0, "Graphics",
                      "1 if the camera looks along its +Z axis, -1 along -Z");

namespace {

constexpr int32_t kScanRange = 0x400;
constexpr int kMaxLoggedPerMatrix = 12;
constexpr int kMaxMatrices = 8;

float LoadFloat(const uint8_t* p) {
  const uint32_t bits = rex::memory::load_and_swap<uint32_t>(p);
  float v;
  std::memcpy(&v, &bits, 4);
  return v;
}

// 16 floats at guest address `address`, false when outside the 4 GB guest space's usable part.
bool ReadMatrix(uint32_t address, float m[16]) {
  if (address < 0x10000 || address > 0xFFFF0000u) return false;
  const uint8_t* p = rex::system::kernel_state()->memory()->virtual_membase() + address;
  for (int i = 0; i < 16; ++i) m[i] = LoadFloat(p + 4 * i);
  return true;
}

bool Near(float a, float b, float tolerance) { return std::fabs(a - b) <= tolerance; }

// Orthonormal 3x3 in the upper left of a row-major 4x4.
bool RotationLooksRigid(const float m[16]) {
  for (int r = 0; r < 3; ++r) {
    const float* row = m + r * 4;
    if (!Near(row[0] * row[0] + row[1] * row[1] + row[2] * row[2], 1.0f, 0.03f)) return false;
    for (int s = r + 1; s < 3; ++s) {
      const float* other = m + s * 4;
      if (!Near(row[0] * other[0] + row[1] * other[1] + row[2] * other[2], 0.0f, 0.03f)) return false;
    }
  }
  return true;
}

bool IsIdentity(const float m[16]) {
  for (int i = 0; i < 16; ++i) {
    if (m[i] != ((i % 5 == 0) ? 1.0f : 0.0f)) return false;
  }
  return true;
}

// Row-vector flavour: translation in m[12..14], 0 0 0 1 in the last column.
bool LooksRowFlavour(const float m[16]) {
  return RotationLooksRigid(m) && Near(m[3], 0, 1e-3f) && Near(m[7], 0, 1e-3f) &&
         Near(m[11], 0, 1e-3f) && Near(m[15], 1, 1e-3f) && std::fabs(m[12]) < 1e5f &&
         std::fabs(m[13]) < 1e5f && std::fabs(m[14]) < 1e5f;
}

bool LooksColumnFlavour(const float m[16]) {
  return RotationLooksRigid(m) && Near(m[12], 0, 1e-3f) && Near(m[13], 0, 1e-3f) &&
         Near(m[14], 0, 1e-3f) && Near(m[15], 1, 1e-3f) && std::fabs(m[3]) < 1e5f &&
         std::fabs(m[7]) < 1e5f && std::fabs(m[11]) < 1e5f;
}

void Normalize(float v[3]) {
  const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  if (length > 0) {
    for (int i = 0; i < 3; ++i) v[i] /= length;
  }
}

void Scan(uint32_t matrix) {
  int logged = 0;
  for (int32_t offset = -kScanRange; offset <= kScanRange - 64 && logged < kMaxLoggedPerMatrix;
       offset += 4) {
    float m[16];
    if (!ReadMatrix(matrix + offset, m) || IsIdentity(m)) continue;
    const bool row = LooksRowFlavour(m), column = LooksColumnFlavour(m);
    if (!row && !column) continue;
    ++logged;
    const float* t = row ? m + 12 : nullptr;
    const float tc[3] = {m[3], m[7], m[11]};
    REXLOG_INFO("RT camera scan: {:08X} {:+d}: {} flavour, translation {:.2f} {:.2f} {:.2f}", matrix,
                offset, row && column ? "either" : row ? "row-vector" : "column-vector",
                t ? t[0] : tc[0], t ? t[1] : tc[1], t ? t[2] : tc[2]);
  }
  if (!logged) REXLOG_INFO("RT camera scan: {:08X}: no rigid 4x4 within {} bytes", matrix, kScanRange);
}

}  // namespace

void RtCameraObserve(uint32_t projection_matrix, double fov_h, double fov_v, double aspect) {
  static uint32_t seen[kMaxMatrices];
  static std::atomic<int> seen_count{0};
  if (!projection_matrix) return;

  // Every distinct projection matrix once: the log is how the main camera is told from the rest.
  if (REXCVAR_GET(rt_camera_scan)) {
    bool known = false;
    const int count = seen_count.load();
    for (int i = 0; i < count; ++i) known = known || seen[i] == projection_matrix;
    if (!known && count < kMaxMatrices) {
      seen[count] = projection_matrix;
      seen_count.store(count + 1);
      REXLOG_INFO("RT camera scan: projection matrix {:08X}, FOV h {:.3f} v {:.3f}, aspect {:.3f}",
                  projection_matrix, fov_h, fov_v, aspect);
      Scan(projection_matrix);
    }
  }

  const int32_t offset = REXCVAR_GET(rt_camera_view_offset);
  const std::string pointer = REXCVAR_GET(rt_camera_matrix_ptr);
  if (offset == 0x7fffffff || pointer.empty() ||
      std::strtoul(pointer.c_str(), nullptr, 16) != projection_matrix) {
    return;
  }
  float m[16];
  if (!ReadMatrix(uint32_t(int64_t(projection_matrix) + offset), m)) return;
  if (REXCVAR_GET(rt_camera_transposed)) {
    for (int r = 0; r < 4; ++r) {
      for (int c = r + 1; c < 4; ++c) std::swap(m[r * 4 + c], m[c * 4 + r]);
    }
  }

  // Row-vector convention: row i of the 3x3 is where basis axis i goes.
  const float(*rot)[4] = reinterpret_cast<const float(*)[4]>(m);
  rex::graphics::RtCamera camera = {};
  const bool is_view = REXCVAR_GET(rt_camera_is_view);
  for (int i = 0; i < 3; ++i) {
    // A view matrix is the camera's inverse: its axes are the columns, its position -t * R^T.
    camera.right[i] = is_view ? rot[i][0] : rot[0][i];
    camera.up[i] = is_view ? rot[i][1] : rot[1][i];
    camera.forward[i] = is_view ? rot[i][2] : rot[2][i];
    camera.position[i] = is_view ? -(m[12] * rot[i][0] + m[13] * rot[i][1] + m[14] * rot[i][2]) : m[12 + i];
  }
  const float sign = REXCVAR_GET(rt_camera_forward_sign) < 0 ? -1.0f : 1.0f;
  for (float& f : camera.forward) f *= sign;
  Normalize(camera.right);
  Normalize(camera.up);
  Normalize(camera.forward);
  // The vertical FOV is given, or follows from the horizontal one and the aspect.
  const double vertical = fov_v > 0 ? fov_v : (aspect > 0 && fov_h > 0 ? 2.0 * std::atan(std::tan(fov_h * 0.5) / aspect) : 0.0);
  if (vertical <= 0) return;
  camera.fov_y_radians = float(vertical);
  rex::graphics::SetRtCamera(camera);
}
