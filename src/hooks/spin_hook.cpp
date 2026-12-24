// The hologram ship in Flynn's cabin turned 18 degrees a second at 60 frames a second and 62 at 206 (measured 2026-12-24):
// its script adds 0.3 degrees each frame. even_spin.h finds such angles and turns them evenly.
//
// The scripts set an object's angles with sub_821C6F18 (+12 of what holds them), sub_821C6DD8 (+16, around the upright)
// and sub_821C7058 (+20), which call those at the end of this file. How long the frame is stands at 0x82671D30
// (sub_821C7558 puts it there before the scripts run).

#include "hooks/even_spin.h"

#include <cstdint>
#include <unordered_map>

#include <rex/hook.h>
#include <rex/memory/utils.h>
#include <rex/ppc/context.h>

// Game time and frames, game_clock_hook.cpp.
double GameTime();

namespace {

bool g_script_turns = false;  // the game's thread only

// r3: what holds the angles, f1: the new one.
void Turn(PPCContext& __restrict ctx, uint8_t* base, uint32_t offset) {
  if (!g_script_turns) return;
  // shortcut: an object that is gone stays in here until there are 4096.
  static std::unordered_map<uint64_t, EvenSpin> spins;
  if (spins.size() > 4096) spins.clear();
  const float was = rex::memory::load_and_swap<float>(base + ctx.r3.u32 + offset);
  const float by = std::remainder(float(ctx.f1.f64) - was, 360.0f);
  const float frame = rex::memory::load_and_swap<float>(base + 0x82671D30);
  const float turn = spins[uint64_t(ctx.r3.u32) << 8 | offset].Next(by, frame, GameTime());
  if (turn != by) ctx.f1.f64 = was + turn;
}

}  // namespace

#define SCRIPT_TURNS(name)                                                  \
  extern "C" void __imp__##name(PPCContext& __restrict ctx, uint8_t* base); \
  REX_HOOK_RAW(name) {                                                      \
    g_script_turns = true;                                                  \
    __imp__##name(ctx, base);                                               \
    g_script_turns = false;                                                 \
  }
SCRIPT_TURNS(sub_821C6F18)
SCRIPT_TURNS(sub_821C6DD8)
SCRIPT_TURNS(sub_821C7058)

#define TURNS(name, offset)                                                 \
  extern "C" void __imp__##name(PPCContext& __restrict ctx, uint8_t* base); \
  REX_HOOK_RAW(name) {                                                      \
    Turn(ctx, base, offset);                                                \
    __imp__##name(ctx, base);                                               \
  }
TURNS(sub_8223CE18, 12)
TURNS(sub_8223CEC0, 16)
TURNS(sub_8223CF48, 20)
