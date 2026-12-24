// Measures the game's speed from its own clock (developer tool, game_clock_log).
//
// sub_822F18D8 advances the game clock once per frame (called from sub_8223C4B8, the game update):
// it takes the time since the last frame, scales it by the clock's time scale (+0x0C) and keeps it
// between a maximum (+0x14) and a minimum (+0x10) before it adds it to the clock (+0x18) and stores
// it as this frame's step (+0x1C). The Cemu graphic packs for the Wii U version patch out a clamp
// like that one against a "speed-up above 120 FPS" (cemu_graphic_packs,
// SkylandersGiants/Mods/FPS/patch_dt.asm). Found 2026-10-20 from that hint, among the functions that
// reference the float 120.0 (0x42F00000; here it is where the clock's running time wraps).
//
// In this executable the minimum is 0 (logged once at start), so the clamp never raises a step:
// measured with game_clock_log at 230-240 FPS (resolution scale 1, title and first level), the game
// clock ran exactly as fast as real time (speed 1.000 in every 5 s window), as at 125-130 FPS in
// play. No fix is needed here; the hook stays to measure the speed precisely.
//
// The midasm hook at 0x822F197C (config/default.toml) runs at the minimum's compare
// (fcmpu cr6,f0,f13: f0 = the step, f13 = the minimum, r31 = the clock) and changes nothing.
//
// The physics has a minimum of its own: sub_8223C6C0 keeps the step it hands out each frame (to the
// Havok world and six other per-frame callers) at no less than half the nominal 1/60 s, so above
// 120 FPS the physics ran faster than real time (Core of Light #226; found 2026-12-14).
// PhysicsStepMinimumHook makes that minimum half of the shortest frame the frame rate limit allows
// when that is less (config/default.toml, 0x8223C70C).

#include <atomic>
#include <chrono>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>

// The SDK's frame rate limit (ui/presenter.cpp): the emulated vblank's rate, so the most frames a
// second the game draws; 0 is no limit, and the SDK then runs the game at 30.
REXCVAR_DECLARE(int32_t, frame_rate_limit);

REXCVAR_DEFINE_BOOL(game_clock_log, false, "Debug",
                    "Log every 5 s how much game time passed against real time (developer tool "
                    "for the game speed at high frame rates).");

namespace {

using Clock = std::chrono::steady_clock;

// Game time and frames since the last report (the game thread only). Reported with game_clock_log, and whenever the game's
// time all but stands still: the world froze once with the pictures going on (2026-12-22).
double g_game_time = 0.0;
uint32_t g_frames = 0;
Clock::time_point g_since{};
// Of the frame before, and since when the game's time goes at less than a fifth of its speed.
Clock::time_point g_frame{}, g_slow_since{};
float g_scale = 1.0f;  // what the game's world is slowed to, as last asked

}  // namespace

// Another number in each frame. The game thread only.
double GameTime() { return g_game_time; }

void GameClockMinStepHook(PPCRegister& f0, PPCRegister& f13, PPCRegister& r31) {
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) {
    REXLOG_INFO("Game clock {:08X}: minimum step {:.6f} s", r31.u32, f13.f64);
  }
  const auto now = Clock::now();
  if (g_since == Clock::time_point{}) g_since = now;
  const double step = f0.f64 > f13.f64 ? f0.f64 : f13.f64;
  g_game_time += step;
  const bool slow = g_frame != Clock::time_point{} && step < 0.2 * std::chrono::duration<double>(now - g_frame).count();
  if (slow && g_slow_since == Clock::time_point{}) g_slow_since = g_frame;
  if (!slow && g_slow_since != Clock::time_point{}) {
    const double lasted = std::chrono::duration<double>(now - g_slow_since).count();
    if (lasted > 0.1) REXLOG_INFO("Game clock: all but stood still for {:.2f} s", lasted);
    g_slow_since = {};
  }
  g_frame = now;
  ++g_frames;
  const double real = std::chrono::duration<double>(now - g_since).count();
  if (real >= 5.0) {
    if (REXCVAR_GET(game_clock_log) || g_game_time < 0.1 * real) {
      REXLOG_INFO("Game clock: {:.3f} s of game time in {:.3f} s ({} frames, {:.1f} FPS), "
                  "speed {:.3f}",
                  g_game_time, real, g_frames, g_frames / real, g_game_time / real);
    }
    g_game_time = 0.0;
    g_frames = 0;
    g_since = now;
  }
}

// At 0x8223C760, where sub_8223C6C0 hands out how much the world is slowed (f0), after everything that slows it was
// asked; r11: whether it stands still. Logs each change: shields and bombs froze the world (2026-12-22).
void GameTimeScaleHook(PPCRegister& f0, PPCRegister& r11) {
  const float scale = r11.u32 & 0xFF ? 0.0f : float(f0.f64);
  if (scale == g_scale) return;
  // shortcut: slow motion that eases in and out is logged at each tenth; log all if a curve is in question.
  if (int(scale * 10) != int(g_scale * 10)) REXLOG_INFO("Game clock: the world goes at {:.2f} of its speed", scale);
  g_scale = scale;
}

// At 0x8223C70C, the store that raises a step shorter than the minimum (f13 = half the nominal 1/60
// s) to it; f0 is the frame's own step, already stored. With a frame rate limit up to 120 the
// game's own minimum stays (a slowed or stopped step too). Above, the minimum is half the shortest
// frame the limit allows, so a normal step is kept and a slowed one still gets half of real time as
// at 60 FPS while the PC holds the limit (less when it falls short, but never less than the game's
// own step). The game never runs more frames than the limit: the SDK holds every VdSwap to it
// (ThrottleGuestTickRate), whatever the vblank's rate. Never under a fifth of the game's minimum
// (1/600 s, so the frame rate stops at 600: CapFrameRateLimit) and never above it. True keeps f0
// (the jump goes past the store); otherwise f13 is the step stored.
bool PhysicsStepMinimumHook(PPCRegister& f0, PPCRegister& f13) {
  const int32_t limit = REXCVAR_GET(frame_rate_limit);
  if (limit <= 120) return false;
  double floor = 0.5 / limit;
  if (floor < f13.f64 * 0.2) floor = f13.f64 * 0.2;
  if (floor > f13.f64) floor = f13.f64;
  if (f0.f64 >= floor) return true;
  f13.f64 = floor;
  return false;
}
