// The engine's semaphore (Alchemy's igSemaphore) without the kernel, unless a thread really has to wait.
//
// The game's memory pools take one around every allocation and every release, nearly always with nobody else there. Each
// went through NtWaitForSingleObjectEx and NtReleaseSemaphore to a Windows semaphore: about 5 % of the game's thread in
// play, and most of the script's part of a frame in which a hit makes and frees many objects at once, which the player
// saw as a stutter (samples of the running game, 2026-12-22).
//
// The object: +12 made (byte), +16 first count, +20 highest count, +24 the count as the engine keeps it beside the
// kernel's, +28 the kernel semaphore. Made (sub_82279658) and closed (sub_82279790) as before, but only these two
// functions use the kernel semaphore for anything, so the count alone can decide.

#include <atomic>
#include <bit>
#include <cstdint>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#pragma comment(lib, "synchronization.lib")
#endif

#include <rex/hook.h>
#include <rex/ppc/context.h>
#include <rex/system/xthread.h>

namespace {

uint32_t Load(const uint8_t* at) { return std::byteswap(*reinterpret_cast<const uint32_t*>(at)); }

std::atomic_ref<uint32_t> Count(uint8_t* semaphore) {
  return std::atomic_ref<uint32_t>(*reinterpret_cast<uint32_t*>(semaphore + 24));
}

}  // namespace

// Take: r3 the semaphore, r4 whether to wait (a byte). r3 = 0 taken, 1 not.
REX_HOOK_RAW(sub_82279898) {
  uint8_t* const semaphore = base + ctx.r3.u32;
  const bool wait = (ctx.r4.u32 & 0xFF) != 0;
  ctx.r3.u64 = 1;
  if (!semaphore[12]) return;
  std::atomic_ref<uint32_t> count = Count(semaphore);
  for (uint32_t seen = count.load();;) {
    if (int32_t(std::byteswap(seen)) > 0) {
      if (!count.compare_exchange_weak(seen, std::byteswap(std::byteswap(seen) - 1))) continue;
      ctx.r3.u64 = 0;
      return;
    }
    if (!wait) return;
#ifdef _WIN32
    // Not forever: a game that is ending wakes nobody.
    WaitOnAddress(semaphore + 24, &seen, sizeof(seen), 100);
    rex::system::XThread::CheckTitleTermination();
#else
    count.wait(seen);
#endif
    seen = count.load();
  }
}

// Give back: r3 the semaphore. r3 = 0 done, 1 not (never made, or at its highest count already).
REX_HOOK_RAW(sub_822797F8) {
  uint8_t* const semaphore = base + ctx.r3.u32;
  ctx.r3.u64 = 1;
  if (!semaphore[12]) return;
  std::atomic_ref<uint32_t> count = Count(semaphore);
  const int32_t highest = int32_t(Load(semaphore + 20));
  uint32_t seen = count.load();
  do {
    if (int32_t(std::byteswap(seen)) >= highest) return;
  } while (!count.compare_exchange_weak(seen, std::byteswap(std::byteswap(seen) + 1)));
#ifdef _WIN32
  WakeByAddressSingle(semaphore + 24);
#else
  count.notify_one();
#endif
  ctx.r3.u64 = 0;
}
