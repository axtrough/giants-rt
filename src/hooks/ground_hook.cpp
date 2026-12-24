// Sets the figures down on the ground that is drawn (drawn_ground.h), in the picture only.
//
// sub_82210998 goes once a frame through the actors that are drawn (r3: how many at +8, their array at +20) and makes from
// each one's place (+0x3C, see where_hook.cpp) the matrix its model (+0xDC) is drawn with; hats, swords and shields hang on
// that. For as long as it runs the place is lower; the game itself never sees that. What an actor is attached to is at
// +0x6C (sub_821CA448 follows it); it goes down as far as that. Found 2026-12-23 in the code.

#include "hooks/drawn_ground.h"

#include <chrono>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/memory/utils.h>
#include <rex/ppc/context.h>

#include "script_objects.h"

REXCVAR_DECLARE(bool, native_renderer);

namespace {

constexpr uint32_t kPlace = 0x3C, kAttachedTo = 0x6C;

uint32_t Load32(uint8_t* base, uint32_t address) { return rex::memory::load_and_swap<uint32_t>(base + address); }
float LoadFloat(uint8_t* base, uint32_t address) { return rex::memory::load_and_swap<float>(base + address); }

// Objects begin with the address of their class's functions, which are in the executable. Some that are drawn have no
// kAttachedTo and a number there: 32.0 taken for an address ended the game (2026-12-24).
bool IsObject(uint8_t* base, uint32_t address) {
  if (address < 0x80000000 || address >= 0xC0000000 || address % 4 || !giantsrecomp::script::Readable(base, address, kAttachedTo + 4)) return false;
  const uint32_t functions = Load32(base, address);
  return functions >= 0x82000000 && functions < 0x82800000;
}

}  // namespace

extern "C" void __imp__sub_82210998(PPCContext& __restrict ctx, uint8_t* base);

REX_HOOK_RAW(sub_82210998) {
  using Clock = std::chrono::steady_clock;
  struct Known : SetDown {
    Clock::time_point seen{};
  };
  static std::unordered_map<uint32_t, Known> figures;  // the game's thread only
  std::shared_ptr<const DrawnGround> ground;
  std::vector<DrawnGround::Point> standing;
  if (REXCVAR_GET(native_renderer)) {
    SeenGround& seen = SeenGround::Get();
    std::lock_guard lock(seen.mutex);
    ground = seen.ground;
    standing = seen.figures;
  }
  if (!ground) {
    figures.clear();
    return __imp__sub_82210998(ctx, base);
  }
  const auto now = Clock::now();
  struct Lowered {
    uint32_t address, was, is;
  };
  std::vector<Lowered> lowered;
  const uint32_t list = ctx.r3.u32, count = Load32(base, list + 8), actors = Load32(base, list + 20);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t actor = Load32(base, actors + 4 * i);
    uint32_t root = actor;
    for (int up = 0; up < 8; ++up) {
      const uint32_t next = Load32(base, root + kAttachedTo);
      if (!IsObject(base, next)) break;
      root = next;
    }
    DrawnGround::Point at;
    for (int k = 0; k < 3; ++k) at[k] = LoadFloat(base, root + kPlace + 4 * k);
    // Only what has bones: a lift or a bridge is right where it is.
    const bool figure = std::any_of(standing.begin(), standing.end(), [&](const DrawnGround::Point& one) {
      return std::hypot(one[0] - at[0], one[2] - at[2]) < 0.7f && std::fabs(one[1] - at[1]) < 1.5f;
    });
    if (!figure) continue;
    Known& known = figures[root];
    if (known.seen != now) {
      const float seconds = std::chrono::duration<float>(now - known.seen).count();
      if (seconds > 1) known.fresh = true;
      known.Next(*ground, at, seconds);
      known.seen = now;
    }
    if (known.down <= 0) continue;
    const uint32_t height = actor + kPlace + 4;
    const uint32_t was = Load32(base, height);
    rex::memory::store_and_swap<float>(base + height, LoadFloat(base, height) - known.down);
    lowered.push_back({height, was, Load32(base, height)});
  }
  std::erase_if(figures, [&](const auto& one) { return now - one.second.seen > std::chrono::seconds(2); });
  __imp__sub_82210998(ctx, base);
  for (const Lowered& one : lowered) {
    if (Load32(base, one.address) == one.is) rex::memory::store_and_swap<uint32_t>(base + one.address, one.was);
  }
}
