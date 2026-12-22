// Probe of the engine's own draw path, the first step of a native renderer (docs/native-renderer.md).
//
// Alchemy draws each mesh with igGeometryAttr::draw (sub_8232E5E0, vtable 0x82114550), which binds
// the attribute's vertex and index arrays on the visual context and calls igVisualContext::draw
// (sub_822FC560: r4 primitive type, r5 primitive count, r6 first index). With native_draw_log on,
// this logs the raw fields of the first geometry attributes it sees (to map their layout) and,
// every five seconds, how many draws and primitives went through the visual context. It changes
// nothing.

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/memory/utils.h>
#include <rex/ppc/context.h>
#include <rex/system/kernel_state.h>

#include "native_frame_capture.h"

REXCVAR_DEFINE_BOOL(native_draw_log, false, "Graphics",
                    "Log the engine's draw calls (igGeometryAttr, igVisualContext::draw) for the "
                    "native renderer's mapping");

namespace {

std::mutex mutex;
std::unordered_set<uint32_t> logged_attrs;
uint64_t draws = 0, primitives = 0, by_type[8] = {};
auto last_report = std::chrono::steady_clock::now();

// `count` big-endian words at guest address `address`, as hex; "-" when it isn't readable.
std::string Words(uint32_t address, int count) {
  if (address < 0x10000 || address > 0xFFFF0000u) return "-";
  const uint8_t* p = rex::system::kernel_state()->memory()->virtual_membase() + address;
  std::string text;
  for (int i = 0; i < count; ++i) {
    char word[12];
    std::snprintf(word, sizeof(word), "%s%08X", i ? " " : "",
                  rex::memory::load_and_swap<uint32_t>(p + 4 * i));
    text += word;
  }
  return text;
}

uint32_t Word(uint32_t address) {
  if (address < 0x10000 || address > 0xFFFF0000u) return 0;
  return rex::memory::load_and_swap<uint32_t>(
      rex::system::kernel_state()->memory()->virtual_membase() + address);
}

}  // namespace

// Start of igGeometryAttr::draw: r3 the attribute, r4 the visual context.
void NativeGeometryAttrDrawHook(PPCRegister& r3, PPCRegister& r4) {
  native_capture::FrameCapture::Get().CaptureGeometryDraw(r3.u32, r4.u32);
  if (!REXCVAR_GET(native_draw_log)) return;
  const uint32_t attr = r3.u32;
  std::lock_guard<std::mutex> lock(mutex);
  // Per five seconds: how many different model matrices (type 2, by translation) the draws used,
  // and the view's (type 1) translation at the last draw.
  static std::unordered_set<uint64_t> models;
  static auto last_matrices = std::chrono::steady_clock::now();
  const uint32_t model = r4.u32 + 736 + 64 * 2, view = r4.u32 + 736 + 64 * 1;
  models.insert((uint64_t(Word(model + 48)) << 32) ^ Word(model + 52) ^ (uint64_t(Word(model + 56)) << 16));
  if (std::chrono::steady_clock::now() - last_matrices >= std::chrono::seconds(5)) {
    last_matrices = std::chrono::steady_clock::now();
    float t[3];
    for (int i = 0; i < 3; ++i) {
      const uint32_t bits = Word(view + 48 + 4 * i);
      std::memcpy(&t[i], &bits, 4);
    }
    REXLOG_INFO("NativeDraw: 5 s: {} different model translations; view translation {:.2f} {:.2f} {:.2f}",
                models.size(), t[0], t[1], t[2]);
    models.clear();
  }
  const uint32_t vertices = Word(attr + 16), indices = Word(attr + 20);
  // Only the level's meshes (36 or 44 bytes a vertex), not the menus' quads.
  if (!vertices || Word(Word(vertices + 24) + 8) < 36) return;
  if (logged_attrs.size() >= 12 || !logged_attrs.insert(attr).second) return;
  REXLOG_INFO("NativeDraw: igGeometryAttr {:08X} ctx {:08X}: {}", attr, r4.u32, Words(attr, 11));
  // The context's matrices, 64 bytes each from +736 by type (igVisualContext::setMatrix,
  // sub_822F5CE0), as floats.
  for (uint32_t type = 0; type < 6; ++type) {
    const uint32_t m = r4.u32 + 736 + 64 * type;
    std::string text;
    for (int i = 0; i < 16; ++i) {
      const uint32_t bits = Word(m + 4 * i);
      float v;
      std::memcpy(&v, &bits, 4);
      char number[24];
      std::snprintf(number, sizeof(number), "%s%.3f", i ? " " : "", v);
      text += number;
    }
    REXLOG_INFO("NativeDraw:   matrix {}: {}", type, text);
  }
  REXLOG_INFO("NativeDraw:   vertex array {:08X}: {}", vertices, Words(vertices, 12));
  REXLOG_INFO("NativeDraw:   index array {:08X}: {}", indices, Words(indices, 12));
  // The vertex format (+24: igVertexFormat, stride at +8, its elements at +16) and the data
  // (+20: {0x10000000 | bytes, address, 1}).
  if (vertices) {
    const uint32_t format = Word(vertices + 24);
    const uint32_t stride = Word(format + 8);
    REXLOG_INFO("NativeDraw:     format {:08X} stride {}: {}", format, stride, Words(format, 12));
    REXLOG_INFO("NativeDraw:     elements: {}", Words(Word(format + 16), 24));
    const uint32_t data = Word(Word(vertices + 20) + 4);
    REXLOG_INFO("NativeDraw:     vertex 0 at {:08X}: {}", data,
                Words(data, stride >= 4 && stride <= 96 ? int(stride / 4) : 0));
  }
  if (indices) {
    const uint32_t data = Word(Word(indices + 20) + 4);
    REXLOG_INFO("NativeDraw:     indices at {:08X}: {}", data, Words(data, 6));
  }
}

// Start of igVisualContext::draw: r4 primitive type, r5 primitive count, r6 first index.
void NativeVisualContextDrawHook(PPCRegister& r4, PPCRegister& r5, PPCRegister& r6) {
  if (!REXCVAR_GET(native_draw_log)) return;
  std::lock_guard<std::mutex> lock(mutex);
  ++draws;
  primitives += r5.u32;
  ++by_type[r4.u32 < 7 ? r4.u32 : 7];
  const auto now = std::chrono::steady_clock::now();
  if (now - last_report < std::chrono::seconds(5)) return;
  last_report = now;
  REXLOG_INFO("NativeDraw: 5 s: {} draws, {} primitives; by type 0-6, other: {} {} {} {} {} {} {} {}",
              draws, primitives, by_type[0], by_type[1], by_type[2], by_type[3], by_type[4],
              by_type[5], by_type[6], by_type[7]);
  draws = primitives = 0;
  for (uint64_t& n : by_type) n = 0;
}

namespace {

// Printable text at a guest address (up to 64 characters), for names.
std::string Text(uint32_t address) {
  if (address < 0x10000 || address > 0xFFFF0000u) return "";
  const char* p = reinterpret_cast<const char*>(
      rex::system::kernel_state()->memory()->virtual_membase() + address);
  std::string text;
  for (int i = 0; i < 64 && p[i] >= 0x20 && p[i] < 0x7F; ++i) text += p[i];
  return text;
}

std::unordered_set<uint32_t> logged_textures;

}  // namespace

// Start of igTextureBindAttr2::apply (sub_82324AD8): r3 the attribute (+8 the unit, a short; +16
// the igTextureAttr2), r4 the visual context.
void NativeTextureBindHook(PPCRegister& r3, PPCRegister& r4) {
  if (!REXCVAR_GET(native_draw_log)) return;
  std::lock_guard<std::mutex> lock(mutex);
  if (logged_attrs.empty()) return;  // not before the level's meshes (menus' textures)
  const uint32_t texture = Word(r3.u32 + 16);
  if (logged_textures.size() >= 16 || !logged_textures.insert(texture).second) return;
  REXLOG_INFO("NativeDraw: texture bind {:08X} unit {}: {}", r3.u32, Word(r3.u32 + 8) >> 16,
              Words(r3.u32, 6));
  REXLOG_INFO("NativeDraw:   igTextureAttr2 {:08X}: {}", texture, Words(texture, 24));
  // Every pointer field one level down, with any text it points at (looking for the name).
  for (uint32_t field = 4; field < 96; field += 4) {
    const uint32_t target = Word(texture + field);
    if (target < 0x40000000u || target > 0xBFFFFFFFu) continue;
    REXLOG_INFO("NativeDraw:     +{} -> {:08X}: {} '{}'", field, target, Words(target, 12),
                Text(target));
    for (uint32_t inner = 0; inner < 48; inner += 4) {
      const std::string text = Text(Word(target + inner));
      if (text.size() >= 4) REXLOG_INFO("NativeDraw:       +{} -> '{}'", inner, text);
    }
  }
}
