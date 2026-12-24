// Where the player is, for problem reports (skylanders-portal dev/where.h).
//
// The level: the level file the game opened last (rom\level: Level_*, Challenge_Level_*,
// Arena_Challenge_*, PvP_Level_*, Title; not the ship's parts, the challenge and arena meshes,
// which load beside a level). The game asks for them in lower case; the names are spelled as on the
// disc.
//
// The place: the static word 0x826710BC holds an object whose +0x50 points at the one with it at
// +0x3C (Trap Team's chain has the same shape). It is the camera's (tfbViewportInfo by the game's own
// class names, seen 2026-12-23), some 10 to 15 from the player. Found 2026-10-29 from memory
// snapshots on the ship of the owner's save (Level_214) while walking; the same in a fresh run and
// in the hub's first stage. That object stays over a level change, with the old level's place while
// the new one loads, so a new level's place counts once the player was put at the level's start (a
// jump of more than 20 in one frame; walking is about 0.13) and has been there for 2 s, or after 30
// s in the level without one (put somewhere else later, a scene's end or a respawn, it gets one
// more line once it has stayed put for 10 s; the chain follows the camera's cuts in a scene), and
// only while the level loader is idle (no script's archive request waiting at 0x826721DC, the
// request holder kept at 0x826F425C with no name at its +8, as the developer kit's level_loaded).
// The title has no player. Read at the start of sub_821E93F8, the script system's update, once a
// frame.
//
// Save anywhere (SavePlace, GoToSavedPlace). The players: the script system (sub_821E93F8's r3) has a list of lists of
// actors at +8, and the first of them that is there holds the players: it is what every other actor's distance is
// measured to, to wake it or let it sleep. Seen in the running game: one actor, the Skylander being played. An actor (class tfbActorInfo, vtable 0x820D83B0) has its place at +0x3C, and
// its vtable's +108 (sub_821CA770: actor, three floats) puts it and what is attached to it elsewhere; the scripts' own
// "teleport to" (OpTeleportTo, sub_821CD200) calls the same. Found 2026-12-23 in the code.
//
// The light goes with the place: a door's script fades it from outside to inside, and who is put past the door would stand
// in a cave lit by the sun. The scripts write to the level's light objects (vtable 0x820E8980, up to 4 and 3), and
// sub_82220430 copies those to the renderer's once a frame, each with sub_8221ED78: its r3 is the object. From +24 on nine
// words: three colours of a byte each channel, and the angles. Nothing else writes them (watched in the running game).

#include "hooks/where_hook.h"
#include "saves.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <regex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/context.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "dev/where.h"
#include "portal_rex/portal_menu.h"
#include "portal_rex/soul_gems.h"

namespace {

constexpr uint32_t kPlayerGlobal = 0x826710BC;
constexpr uint32_t kPlayerLink = 0x50;
constexpr uint32_t kPlayerPosition = 0x3C;
constexpr uint32_t kPendingArchive = 0x826721DC;
constexpr uint32_t kHolderPointer = 0x826F425C;

std::unordered_map<std::string, std::string> g_spelling;  // lower case -> as on the disc; set before the game runs

uint32_t Load32(uint8_t* base, uint32_t address) { return rex::memory::load_and_swap<uint32_t>(base + address); }
float LoadFloat(uint8_t* base, uint32_t address) { return rex::memory::load_and_swap<float>(base + address); }
bool GuestPointer(uint32_t v) { return v >= 0x40000000 && v < 0xC0000000; }

// Committed, readable guest memory: the chain is read beside the game's own code, so a word in it
// may point at a page nobody allocated (an object freed while a level changes), and reading that
// would take the game down.
bool Readable(uint32_t address, uint32_t length) {
  if (!GuestPointer(address)) return false;
  auto* memory = rex::system::kernel_state() ? rex::system::kernel_memory() : nullptr;
  auto* heap = memory ? memory->LookupHeap(address) : nullptr;
  rex::memory::HeapAllocationInfo info{};
  if (!heap || !heap->QueryRegionInfo(address, &info)) return false;
  return (info.state & rex::memory::kMemoryAllocationCommit) && (info.protect & rex::memory::kMemoryProtectRead) &&
         uint64_t(address) + length <= uint64_t(info.base_address) + info.region_size;
}

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// "D:\level\level_214_tutotial_2.bld" -> "Level_214_Tutotial_2"; "" for any other file.
std::string LevelOfArchive(std::string_view path) {
  static const std::regex level(
      R"([\\/]level[\\/]((?:level|arena_challenge|challenge_level|pvp_level)_[^\\/.]+|title)\.(?:bld|arc)$)",
      std::regex::icase);
  std::cmatch m;
  if (!std::regex_search(path.data(), path.data() + path.size(), m, level)) return {};
  const std::string name = m[1].str();
  const auto it = g_spelling.find(Lower(name));
  return it != g_spelling.end() ? it->second : name;
}

// The Soul Gem movies (skylanders-portal soul_gems.h): movies\<Name>.mov, one per Skylander
// (Bash.mov, TreeRex.mov); only the catalog's names count (not ATVInewlogo_640, FMV01).
std::string SoulGemOf(std::string_view path) {
  if (!skylanders::InFolder(path, "movies")) return {};
  const std::string_view stem = skylanders::FileStem(path, ".mov");
  return stem.empty() ? std::string() : skylanders::SkylanderNamed(stem);
}

// The last adventure level seen (LastAdventureLevel), written by the frame hook on a level change.
std::mutex g_adventure_mutex;
std::string g_adventure_level;

constexpr uint32_t kActorClass = 0x820D83B0;  // tfbActorInfo's vtable
constexpr uint32_t kActorSetPlace = 0x821CA770;

constexpr uint32_t kLightClass = 0x820E8980;
constexpr uint32_t kLightFirst = 24, kLightWords = 9;
std::vector<uint32_t> g_lights;  // the level's light objects in the game's order, as of the last frame; the game's thread only

enum class Wish { kNone, kSave, kGo };
std::atomic<Wish> g_wish{Wish::kNone};
std::filesystem::path g_places;  // set before the game runs

// The player's actor: of the players' list the one nearest to the camera; 0 without one.
uint32_t PlayerActor(uint8_t* base, uint32_t scripts, const float (&camera)[3]) {
  uint32_t found = 0;
  float nearest = 0;
  const uint32_t lists = Readable(scripts + 8, 4) ? Load32(base, scripts + 8) : 0;
  if (!Readable(lists + 8, 16)) return 0;
  const uint32_t count = Load32(base, lists + 8), items = Load32(base, lists + 20);
  for (uint32_t i = 0; i < count && i < 64 && Readable(items + 4 * i, 4); ++i) {
    const uint32_t list = Load32(base, items + 4 * i);
    if (!list) continue;
    if (!Readable(list + 8, 16)) return 0;
    const uint32_t actors = Load32(base, list + 8), first = Load32(base, list + 20);
    for (uint32_t k = 0; k < actors && k < 64 && Readable(first + 4 * k, 4); ++k) {
      const uint32_t actor = Load32(base, first + 4 * k);
      if (!Readable(actor, 160) || Load32(base, actor) != kActorClass) continue;
      float away = 0;
      for (int c = 0; c < 3; ++c) {
        const float d = LoadFloat(base, actor + kPlayerPosition + 4 * c) - camera[c];
        away += d * d;
      }
      if (!found || away < nearest) nearest = away, found = actor;
    }
    break;  // only the first list that is there
  }
  return found;
}

}  // namespace

extern "C" void __imp__sub_821CA770(PPCContext& __restrict ctx, uint8_t* base);

namespace {

// Where the player was put, to see some frames later whether the game left them there.
float g_put[3];
int g_put_frames = 0;

// On the game's thread, in a level with its player.
void DoWish(PPCContext& ctx, uint8_t* base, Wish wish, uint32_t scripts, const std::string& level, const float (&camera)[3]) {
  const uint32_t actor = PlayerActor(base, scripts, camera);
  if (!actor || Load32(base, kActorClass + 108) != kActorSetPlace) {
    REXLOG_WARN("Saved place: no player's actor, the camera at {:.2f} {:.2f} {:.2f} in {}", camera[0], camera[1], camera[2], level);
    skylanders::PostPortalToast("Your Skylander was not found, so nothing was saved or moved.",
                                "Dein Skylander wurde nicht gefunden: nichts gespeichert, niemand versetzt.");
    return;
  }
  const std::filesystem::path file = g_places / (level + ".txt");
  float at[3];
  std::error_code error;
  if (wish == Wish::kSave) {
    for (int c = 0; c < 3; ++c) at[c] = LoadFloat(base, actor + kPlayerPosition + 4 * c);
    std::filesystem::create_directories(g_places, error);
    // Beside it first: a crash while writing leaves the old one.
    std::filesystem::path fresh = file;
    fresh += ".new";
    bool written = false;
    {
      std::ofstream out(fresh, std::ios::trunc);
      out.precision(9);
      out << at[0] << ' ' << at[1] << ' ' << at[2] << '\n';
      for (const uint32_t light : g_lights) {
        for (uint32_t k = 0; k < kLightWords; ++k) out << Load32(base, light + kLightFirst + 4 * k) << (k + 1 < kLightWords ? ' ' : '\n');
      }
      out.flush();
      written = out.good();
    }
    if (written) std::filesystem::rename(fresh, file, error);
    written = written && !error;
    REXLOG_INFO("Saved place: {} at {:.2f} {:.2f} {:.2f}{}", level, at[0], at[1], at[2], written ? "" : " NOT written");
    skylanders::PostPortalToast(written ? "Place marked. J brings you back here." : "The place could not be saved.",
                                written ? "Ort gemerkt. J bringt dich hierher zur\xC3\xBC" "ck."
                                        : "Der Ort konnte nicht gespeichert werden.");
    return;
  }
  std::ifstream in(file);
  if (!(in >> at[0] >> at[1] >> at[2]) || !std::isfinite(at[0]) || !std::isfinite(at[1]) || !std::isfinite(at[2])) {
    skylanders::PostPortalToast("No place marked in this level yet.",
                                "In diesem Level ist noch kein Ort gemerkt.");
    return;
  }
  float from[3];
  for (int c = 0; c < 3; ++c) from[c] = LoadFloat(base, actor + kPlayerPosition + 4 * c);
  // Places saved before 2026-12-23 have no light: it stays as it is.
  std::vector<uint32_t> words_of_lights;
  for (uint32_t word; in >> word;) words_of_lights.push_back(word);
  const bool lights = !g_lights.empty() && words_of_lights.size() == g_lights.size() * kLightWords;
  for (size_t i = 0; lights && i < words_of_lights.size(); ++i) {
    rex::memory::store_and_swap<uint32_t>(base + g_lights[i / kLightWords] + kLightFirst + 4 * (i % kLightWords), words_of_lights[i]);
  }
  const PPCContext before = ctx;
  ctx.r1.u64 -= 160;
  const uint32_t words = ctx.r1.u32 + 128;
  for (int c = 0; c < 3; ++c) rex::memory::store_and_swap<float>(base + words + 4 * c, at[c]);
  ctx.r3.u64 = actor;
  ctx.r4.u64 = words;
  __imp__sub_821CA770(ctx, base);
  ctx = before;
  REXLOG_INFO("Saved place: {} from {:.2f} {:.2f} {:.2f} to {:.2f} {:.2f} {:.2f}, {}", level, from[0], from[1], from[2], at[0],
              at[1], at[2], lights ? "with its light" : "the light as it was");
  std::memcpy(g_put, at, sizeof(g_put));
  g_put_frames = 10;
  skylanders::PostPortalToast("Back at your marked place.", "Zur\xC3\xBC" "ck am gemerkten Ort.");
}

}  // namespace

namespace giantsrecomp {

void SavePlace() { g_wish = Wish::kSave; }
void GoToSavedPlace() { g_wish = Wish::kGo; }

std::string LastAdventureLevel() {
  std::lock_guard lock(g_adventure_mutex);
  return g_adventure_level;
}

void InstallWhere(const std::filesystem::path& game_data_root, const std::filesystem::path& user_data_root) {
  g_places = user_data_root / "saved_places";
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(game_data_root / "level", ec)) {
    if (e.path().extension() == ".bld") {
      const std::string stem = e.path().stem().string();
      g_spelling[Lower(stem)] = stem;
    }
  }
  skylanders::dev::WatchLevelArchives(&LevelOfArchive);
  skylanders::WatchSoulGems(&SoulGemOf);
}

}  // namespace giantsrecomp

extern "C" void __imp__sub_821E93F8(PPCContext& __restrict ctx, uint8_t* base);

REX_HOOK_RAW(sub_821E93F8) {
  using Clock = std::chrono::steady_clock;
  // The game's thread only: since when the loader is idle, the level and the place last seen,
  // when it came, whether and when the player was put somewhere since.
  static Clock::time_point idle_since, level_since, jumped_at, moved_logged;
  static bool was_idle = false, jumped = false, have_last = false, moved = false, reported = false;
  static std::string seen_level;
  static float last[3] = {}, told[3] = {};  // the place last seen, the place last told
  static std::string savable;  // the level, if it has its player and nothing is being loaded
  // First, with everything as the game called this: a save goes on from here.
  giantsrecomp::SavesStep(base, savable, last);
  savable.clear();
  const auto now = Clock::now();
  const uint32_t request_holder = Load32(base, kHolderPointer);
  const bool idle = !Load32(base, kPendingArchive) && Readable(request_holder + 8, 4) && !Load32(base, request_holder + 8);
  if (idle && !was_idle) idle_since = now;
  was_idle = idle;
  const std::string level = skylanders::dev::ArchiveLevel();
  if (!level.empty()) {
    if (level != seen_level) {
      seen_level = level;
      if (level.rfind("Level_", 0) == 0 && level.find("_Hub_") == std::string::npos) {
        std::lock_guard lock(g_adventure_mutex);
        g_adventure_level = level;
      }
      level_since = now;
      jumped = false;
      reported = false;
    }
    const uint32_t holder = Load32(base, kPlayerGlobal);
    const uint32_t object = Readable(holder + kPlayerLink, 4) ? Load32(base, holder + kPlayerLink) : 0;
    bool player = false;
    float place[3] = {};
    if (Readable(object + kPlayerPosition, 12)) {
      for (int i = 0; i < 3; ++i) place[i] = LoadFloat(base, object + kPlayerPosition + 4 * i);
      if (have_last && std::fabs(place[0] - last[0]) + std::fabs(place[1] - last[1]) + std::fabs(place[2] - last[2]) > 20) {
        jumped = true;
        jumped_at = now;
        // Put somewhere else after the level's place was told (a respawn, a scene's end; a scene's
        // cuts move it every few seconds): one more line once it stays put for 10 s.
        if (reported) moved = true;
      }
      std::memcpy(last, place, sizeof(last));
      have_last = true;
      if (idle && level != "Title") savable = level;
      const bool settled = (jumped && now - jumped_at >= std::chrono::seconds(2)) ||
                           now - level_since >= std::chrono::seconds(30);
      player = settled && idle && now - idle_since >= std::chrono::seconds(2) && level != "Title";
    }
    skylanders::dev::ReportPlace(level, player, place[0], place[1], place[2]);
    if (g_put_frames > 0 && --g_put_frames == 0) {
      if (const uint32_t actor = PlayerActor(base, ctx.r3.u32, place)) {
        float now_at[3];
        for (int c = 0; c < 3; ++c) now_at[c] = LoadFloat(base, actor + kPlayerPosition + 4 * c);
        REXLOG_INFO("Saved place: 10 frames later the player is at {:.2f} {:.2f} {:.2f}, put at {:.2f} {:.2f} {:.2f}", now_at[0],
                    now_at[1], now_at[2], g_put[0], g_put[1], g_put[2]);
      }
    }
    if (const Wish wish = g_wish.exchange(Wish::kNone); wish != Wish::kNone) {
      if (player) {
        DoWish(ctx, base, wish, ctx.r3.u32, level, place);
      } else {
        skylanders::PostPortalToast("That works in a level only, once it has loaded.",
                                    "Das geht nur in einem Level, wenn er geladen ist.");
      }
    }
    if (moved && player && now - jumped_at >= std::chrono::seconds(10) &&
        now - moved_logged >= std::chrono::seconds(10)) {
      moved = false;
      // Back where it was told (a camera's cut and back): nothing new.
      if (std::fabs(place[0] - told[0]) + std::fabs(place[1] - told[1]) + std::fabs(place[2] - told[2]) > 5) {
        moved_logged = now;
        std::memcpy(told, place, sizeof(told));
        skylanders::dev::LogPlace("moved");
      }
    }
    if (player && !reported) {
      reported = true;
      std::memcpy(told, place, sizeof(told));
    }
  }
  __imp__sub_821E93F8(ctx, base);
}

extern "C" void __imp__sub_82220430(PPCContext& __restrict ctx, uint8_t* base);
extern "C" void __imp__sub_8221ED78(PPCContext& __restrict ctx, uint8_t* base);

REX_HOOK_RAW(sub_82220430) {
  g_lights.clear();
  __imp__sub_82220430(ctx, base);
}

REX_HOOK_RAW(sub_8221ED78) {
  if (Load32(base, ctx.r3.u32) == kLightClass) g_lights.push_back(ctx.r3.u32);
  __imp__sub_8221ED78(ctx, base);
}
