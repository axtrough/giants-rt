// Frame capture: reads the Alchemy engine's draw data from guest memory.
// See docs/native-renderer.md for the object layouts.

#include "native_frame_capture.h"
#include "native_renderer.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <string>

#include <rex/cvar.h>
#include <rex/graphics/command_processor.h>
#include <rex/graphics/graphics_system.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/memory/utils.h>
#include <rex/ppc/context.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>

REXCVAR_DEFINE_BOOL(native_capture, false, "Graphics",
                    "Capture the engine's draw calls and log what each frame holds");
REXCVAR_DECLARE(bool, native_renderer);
REXCVAR_DEFINE_INT32(native_renderer_whole, 900, "Graphics",
                     "Every so many frames the game draws what is out of sight too, for the light and "
                     "shadows of the native renderer (0: never)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace native_capture {

namespace {

// Changes only between two frames: half a frame would be shown.
std::atomic<bool> enabled = false;
bool Enabled() { return enabled; }

// The ramp the game gave the display, which the SDK applies as it shows the picture. Its reader is
// protected.
std::vector<uint32_t> GammaRamp() {
  struct Reader : rex::graphics::CommandProcessor {
    using CommandProcessor::gamma_ramp_256_entry_table;
  };
  const auto* system =
      static_cast<rex::graphics::GraphicsSystem*>(rex::system::kernel_state()->emulator()->graphics_system());
  const auto* processor = system ? system->command_processor() : nullptr;
  if (!processor) return {};
  std::vector<uint32_t> ramp(256);
  std::memcpy(ramp.data(), (processor->*(&Reader::gamma_ramp_256_entry_table))(), 1024);
  return ramp;
}

const uint8_t* GuestBase() {
  static const uint8_t* const base = rex::system::kernel_state()->memory()->virtual_membase();  // read 100000 times a frame
  return base;
}

bool ValidGuest(uint32_t address) {
  return address >= 0x10000 && address <= 0xFFFF0000u;
}

uint32_t ReadU32(uint32_t address) {
  if (!ValidGuest(address)) return 0;
  return rex::memory::load_and_swap<uint32_t>(GuestBase() + address);
}

uint16_t ReadU16(uint32_t address) {
  if (!ValidGuest(address)) return 0;
  return rex::memory::load_and_swap<uint16_t>(GuestBase() + address);
}

float ReadFloat(uint32_t address) {
  uint32_t bits = ReadU32(address);
  float v;
  std::memcpy(&v, &bits, 4);
  return v;
}

void ReadMatrix(uint32_t address, float out[16]) {
  for (int i = 0; i < 16; ++i) out[i] = ReadFloat(address + 4 * i);
}

// Decode igVertexFormat at guest address.
VertexFormat DecodeVertexFormat(uint32_t format_guest) {
  VertexFormat fmt = {};
  if (!ValidGuest(format_guest)) return fmt;
  fmt.stride = ReadU32(format_guest + 8);
  uint32_t elements_ptr = ReadU32(format_guest + 16);
  if (!ValidGuest(elements_ptr)) return fmt;
  // Elements are 12 bytes each, terminated by type 0x2C.
  for (int i = 0; i < 32; ++i) {
    uint32_t w0 = ReadU32(elements_ptr + i * 12);
    uint32_t w1 = ReadU32(elements_ptr + i * 12 + 4);
    uint32_t w2 = ReadU32(elements_ptr + i * 12 + 8);
    uint8_t type = uint8_t(w0 >> 24);
    if (type == 0x2C) break;
    VertexElement elem;
    elem.type = type;
    elem.usage = uint8_t(w1 >> 24);
    elem.usage_index = uint8_t((w1 >> 16) & 0xFF);
    elem.offset = uint16_t(w2 >> 16);
    fmt.elements.push_back(elem);
  }
  const bool skinned = std::any_of(fmt.elements.begin(), fmt.elements.end(),
                                   [](const VertexElement& e) { return e.usage == 8; });
  for (const VertexElement& e : fmt.elements) {
    if (!skinned || e.usage == 4 || e.usage == 5) continue;
    const uint32_t size = e.type == 0x02 ? 12 : e.type == 0x03 ? 16 : 4;
    fmt.first_stream_stride = std::max(fmt.first_stream_stride, e.offset + size);
  }
  return fmt;
}

// The microcode at a physical address, big-endian.
void CopyShader(uint32_t physical, uint32_t bytes, std::vector<uint32_t>& out) {
  out.clear();
  if (!bytes || bytes > 0x4000 || physical + bytes > 0x20000000u) return;
  out.resize(bytes / 4);
  std::memcpy(out.data(), rex::system::kernel_state()->memory()->physical_membase() + physical,
              out.size() * 4);
}

// As the XDK converts its pointers for the GPU: the range from 0xE0000000 is 4 KB off.
uint32_t PhysicalAddress(uint32_t address) {
  return (address & 0x1FFFFFFFu) + (((address >> 20) + 512) & 0x1000u);
}

}  // namespace

FrameCapture& FrameCapture::Get() {
  static FrameCapture instance;
  return instance;
}

CapturedDraw FrameCapture::Spare() {
  CapturedDraw draw = {};
  if (spare_.empty()) return draw;
  CapturedDraw& old = spare_.back();
  draw.vertex_data.swap(old.vertex_data);  // with what is in it: emptied, it would be filled with zeros first
  draw.index_data.swap(old.index_data);
  draw.constants.swap(old.constants);
  draw.fetch_constants.swap(old.fetch_constants);
  draw.vertex_shader.swap(old.vertex_shader);
  draw.pixel_shader.swap(old.pixel_shader);
  spare_.pop_back();
  draw.vertex_shader.clear();
  draw.pixel_shader.clear();
  return draw;  // the constants are overwritten whole
}

// Adds the time until it goes to a sum.
struct Timed {
  double& sum;
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  ~Timed() { sum += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(); }
};

void FrameCapture::CopyMesh(void* to, uint32_t address, size_t bytes, bool swapped) {
  const LaterCopies::Copy copy = {to, GuestBase() + address, bytes, swapped};
  if (bytes >= 4096) {
    const uint64_t block = uint64_t(address) << 32 | uint32_t(bytes);
    meshes_.insert(block);
    if (old_meshes_.contains(block)) return pending_copies_.push_back(copy);
  }
  LaterCopies::Make(copy);
}

void FrameCapture::CaptureGeometryDraw(uint32_t attr_guest, uint32_t ctx_guest) {
  has_pending_ = false;
  pending_copies_.clear();
  if (!Enabled()) return;
  Timed timed{copying_ms_};

  // igGeometryAttr layout: +16 igVertexArray*, +20 igIndexArray*, +24 first index,
  // +28 primitive count.
  uint32_t vertex_array = ReadU32(attr_guest + 16);
  uint32_t index_array = ReadU32(attr_guest + 20);
  uint32_t first_index = ReadU32(attr_guest + 24);
  uint32_t prim_count = ReadU32(attr_guest + 28);

  if (!ValidGuest(vertex_array)) return;

  // igVertexArray: +8 vertex count, +20 data block pointer, +24 igVertexFormat*, +28 prim type.
  uint32_t vertex_count = ReadU32(vertex_array + 8);
  uint32_t data_block = ReadU32(vertex_array + 20);
  uint32_t format_ptr = ReadU32(vertex_array + 24);
  uint32_t prim_type = ReadU32(vertex_array + 28);

  if (!vertex_count || !ValidGuest(data_block) || !ValidGuest(format_ptr)) return;

  VertexFormat fmt = DecodeVertexFormat(format_ptr);

  // Data block: {0x10000000 | byte_size, guest_address, 1}
  uint32_t vertex_data_guest = ReadU32(data_block + 4);

  CapturedDraw draw = Spare();
  draw.format = std::move(fmt);
  draw.vertex_count = vertex_count;
  draw.primitive_count = prim_count;
  draw.first_index = first_index;
  draw.primitive_type = prim_type;

  const uint32_t vertex_bytes = ReadU32(data_block) & 0x0FFFFFFFu;
  if (!ValidGuest(vertex_data_guest) || vertex_bytes < size_t(vertex_count) * draw.format.stride) return;
  draw.vertex_data.resize(vertex_bytes);
  CopyMesh(draw.vertex_data.data(), vertex_data_guest, vertex_bytes, false);

  // Index array.
  uint32_t indices = 0;
  if (ValidGuest(index_array)) {
    uint32_t index_count = ReadU32(index_array + 8);
    uint32_t idx_block = ReadU32(index_array + 20);
    if (ValidGuest(idx_block)) {
      uint32_t index_data_guest = ReadU32(idx_block + 4);
      if (ValidGuest(index_data_guest)) {
        draw.index_data.resize(indices = index_count);
        CopyMesh(draw.index_data.data(), index_data_guest, size_t(index_count) * 2, true);
      }
    }
  }
  if (!indices) draw.index_data.clear();

  // Matrices from visual context: +736 + 64 * type.
  ReadMatrix(ctx_guest + 736 + 64 * 0, draw.projection);
  ReadMatrix(ctx_guest + 736 + 64 * 1, draw.view);
  ReadMatrix(ctx_guest + 736 + 64 * 2, draw.model);

  pending_ = std::move(draw);
  has_pending_ = true;
}

// The draw itself writes the vertex layout into the vertex shader's fetch instructions, after
// CaptureDeviceDraw: they are copied again once it has. It writes to the shader object for the first
// layout, to a copy in the command buffer for others.
void FrameCapture::RefreshVertexShader() {
  if (!last_vertex_shader_) return;
  std::vector<uint32_t>& shader = last_->vertex_shader;
  if (vertex_shader_copy_.size() == shader.size()) {
    shader = vertex_shader_copy_;
  } else {
    CopyShader(last_vertex_shader_, uint32_t(shader.size() * 4), shader);
  }
  last_vertex_shader_ = 0;
}

void FrameCapture::SetVertexShaderCopy(uint32_t address, uint32_t bytes) {
  vertex_shader_copy_.clear();
  if (!Enabled() || !ValidGuest(address) || !bytes || bytes > 0x4000) return;
  vertex_shader_copy_.resize(bytes / 4);
  std::memcpy(vertex_shader_copy_.data(), GuestBase() + address, vertex_shader_copy_.size() * 4);
}

// The constants a shader brings along, which go to the GPU without passing the device's copy. Read as
// sub_823EEAB8 does: header + 20 leads to a table of (16-bit register, 16-bit word count, offset).
void AddLiterals(std::vector<uint32_t>& constants, uint32_t header, uint32_t data) {
  const uint32_t offset = ReadU32(header + 20);
  if (!offset || !ValidGuest(header + offset)) return;
  uint32_t entry = header + offset + 20;
  const uint32_t end = entry + std::min(ReadU32(header + offset + 16), 4096u);
  for (; entry < end; entry += 8) {
    const uint32_t first = (ReadU32(entry) >> 16) * 4, count = ReadU32(entry) & 0xFFFF;
    const uint32_t from = PhysicalAddress(data + ReadU32(entry + 4));
    if (!count || first + count > constants.size() || from + count * 4 > 0x20000000u) return;
    std::memcpy(&constants[first],
                rex::system::kernel_state()->memory()->physical_membase() + from, count * 4);
  }
}

uint32_t FrameCapture::ReadDevice(uint32_t device, CapturedDraw& draw) {
  // The device keeps a copy of the GPU registers it sends (the flush in sub_823E07F8 shows where):
  // fetch constants from +1152 (24 bytes per texture), shader constants from +1920, register 0x2000
  // from +10368, 0x2100 from +10444, 0x2200 from +10548, 0x4900 (boolean constants) from +10112.
  // The level's materials don't go through
  // igTextureBindAttr2, so its textures are only known here.
  for (uint32_t sampler = 0; sampler < kSamplers; ++sampler) {
    const uint32_t fetch = device + 1152 + 24 * sampler;
    if ((ReadU32(fetch) & 3) != 2) continue;  // 2: a texture
    for (int i = 0; i < 6; ++i) draw.texture_fetch[sampler][i] = ReadU32(fetch + 4 * i);
  }
  for (int i = 0; i < 8; ++i) draw.booleans[i] = ReadU32(device + 10112 + 4 * i);
  draw.surface_info = ReadU32(device + 10368);
  draw.color_info = ReadU32(device + 10368 + 4);
  draw.color_mask = ReadU32(device + 10444 + 4 * 0x04);
  draw.alpha_ref = ReadFloat(device + 10444 + 4 * 0x0E);
  draw.depth_scale = ReadFloat(device + 10444 + 4 * 0x13);
  draw.depth_offset = ReadFloat(device + 10444 + 4 * 0x14);
  draw.depth_control = ReadU32(device + 10548);
  draw.blend_control = ReadU32(device + 10548 + 4);
  draw.color_control = ReadU32(device + 10548 + 8);
  draw.mode_control = ReadU32(device + 10548 + 4 * 5);
  draw.constants.resize(2 * 256 * 4);
  std::memcpy(draw.constants.data(), GuestBase() + device + 1920, draw.constants.size() * 4);
  draw.fetch_constants.resize(192);
  std::memcpy(draw.fetch_constants.data(), GuestBase() + device + 1152, 192 * 4);
  // The shader objects, laid out as sub_823EECA8 and sub_823EE958 read them to load the microcode.
  if (const uint32_t pixel = ReadU32(device + 13068)) {
    const uint32_t part = pixel + ReadU32(pixel + 64);
    CopyShader(PhysicalAddress(ReadU32(pixel + 24) + ReadU32(part + 40)), ReadU32(part + 44), draw.pixel_shader);
    AddLiterals(draw.constants, pixel + 40, ReadU32(pixel + 24));
  }
  uint32_t vertex_shader = 0;
  if (const uint32_t vertex = ReadU32(device + 13072)) {
    const uint32_t part = vertex + ReadU32(vertex + 896);
    vertex_shader = PhysicalAddress(ReadU32(vertex + 32) + ReadU32(part + 872));
    CopyShader(vertex_shader, ReadU32(part + 876), draw.vertex_shader);
    AddLiterals(draw.constants, vertex + 872, ReadU32(vertex + 32));
  }
  return draw.vertex_shader.empty() ? 0 : vertex_shader;
}

void FrameCapture::CaptureDeviceDraw(uint32_t device, uint32_t first_index, uint32_t index_count) {
  last_vertex_shader_ = 0;
  if (!has_pending_ || !ValidGuest(device)) return;
  Timed timed{copying_ms_};
  has_pending_ = false;
  pending_.first_index = first_index;
  pending_.index_count = index_count;
  last_vertex_shader_ = ReadDevice(device, pending_);
  for (const auto& copy : pending_copies_) later_.Add(copy);
  pending_copies_.clear();
  std::lock_guard lock(mutex_);
  building_.draws.push_back(std::move(pending_));
  last_ = &building_.draws.back();
}

void FrameCapture::CapturePass(uint32_t device, uint32_t type, uint32_t first_vertex, uint32_t vertex_count) {
  last_vertex_shader_ = 0;
  has_pending_ = false;
  if (!Enabled() || !ValidGuest(device)) return;
  Timed timed{copying_ms_};
  CapturedDraw draw = Spare();
  draw.primitive_type = type;
  draw.first_index = first_vertex;
  draw.vertex_count = vertex_count;
  last_vertex_shader_ = ReadDevice(device, draw);
  draw.index_data.clear();
  // Vertex stream 0 is the last fetch constant: a physical address, then its size in words from bit 2.
  const uint32_t address = _byteswap_ulong(draw.fetch_constants[190]) & 0x1FFFFFFC;
  const uint32_t bytes = _byteswap_ulong(draw.fetch_constants[191]) & 0x03FFFFFC;
  if (bytes <= 0x100000 && address + bytes <= 0x20000000u) {
    const uint8_t* from = rex::system::kernel_state()->memory()->physical_membase() + address;
    draw.vertex_data.assign(from, from + bytes);
  } else {
    draw.vertex_data.clear();
  }
  std::lock_guard lock(mutex_);
  draw.primitive_count = uint32_t(building_.draws.size());
  building_.passes.push_back(std::move(draw));
  last_ = &building_.passes.back();
}

bool FrameCapture::WantsWhole(bool perspective) {
  const int32_t every = REXCVAR_GET(native_renderer_whole);
  if (!REXCVAR_GET(native_renderer) || every <= 0 || !perspective) return false;
  std::lock_guard lock(mutex_);
  if (!building_.whole && frame_counter_ < last_whole_ + (whole_asked_ ? std::min(every, 60) : every)) return false;
  building_.whole = true;
  whole_asked_ = false;
  last_whole_ = frame_counter_;
  return true;
}

void FrameCapture::EndFrame() {
  {
    Timed timed{copying_ms_};
    later_.Finish();
    std::swap(meshes_, old_meshes_);
    meshes_.clear();
  }
  if (const bool wanted = REXCVAR_GET(native_capture) || REXCVAR_GET(native_renderer); wanted != enabled) {
    enabled = wanted;
    std::lock_guard lock(mutex_);
    building_.Clear();
    frame_ready_ = false;
    whole_asked_ = true;
    last_end_ = std::chrono::steady_clock::now();
    return;
  }
  if (!Enabled()) return;
  last_vertex_shader_ = 0;
  std::unique_lock lock(mutex_);
  const auto came = std::chrono::steady_clock::now();
  made_ms_ += std::chrono::duration<double, std::milli>(came - last_end_).count();
  building_.frame_number = ++frame_counter_;
  const bool whole = building_.whole;
  building_.ramp = GammaRamp();
  const auto now = std::chrono::steady_clock::now();
  if (REXCVAR_GET(native_capture) && now - last_report_ >= std::chrono::seconds(5)) {
    last_report_ = now;
    size_t bytes = 0, indexed = 0, textured = 0;
    std::map<uint32_t, uint32_t> strides;
    std::set<uint32_t> diffuse;  // addresses
    uint32_t by_sampler[kSamplers] = {};
    for (const CapturedDraw& draw : building_.draws) {
      bytes += draw.vertex_data.size() + draw.index_data.size() * 2;
      indexed += !draw.index_data.empty();
      textured += draw.texture_fetch[0][0] != 0;
      for (uint32_t i = 0; i < kSamplers; ++i) by_sampler[i] += draw.texture_fetch[i][0] != 0;
      if (draw.texture_fetch[0][0]) diffuse.insert(draw.texture_fetch[0][1] & 0xFFFFF000u);
      ++strides[draw.format.stride];
    }
    std::string text;
    for (const auto& [stride, count] : strides) {
      text += " " + std::to_string(stride) + ":" + std::to_string(count);
    }
    REXLOG_INFO("NativeCapture: frame {}: {} draws ({} indexed, {} with a diffuse texture), "
                "{} KB; draws by stride:{}",
                frame_counter_, building_.draws.size(), indexed, textured, bytes / 1024,
                text);
    text.clear();
    for (uint32_t count : by_sampler) text += " " + std::to_string(count);
    REXLOG_INFO("NativeCapture:   {} different diffuse textures; draws by sampler:{}", diffuse.size(),
                text);
    for (size_t i = 0; i < building_.draws.size(); i += building_.draws.size() / 6 + 1) {
      const auto& fetch = building_.draws[i].texture_fetch;
      text.clear();
      for (uint32_t k = 0; k < kSamplers; ++k) {
        if (!fetch[k][0]) continue;
        text += " " + std::to_string(k) + "=" + std::to_string((fetch[k][2] & 0x1FFF) + 1) + "x" +
                std::to_string(((fetch[k][2] >> 13) & 0x1FFF) + 1) + " format " +
                std::to_string(fetch[k][1] & 0x3F);
      }
      REXLOG_INFO("NativeCapture:   draw {}:{}", i, text);
    }
  }
  // An empty frame (movies) is handed over too, so the last level isn't kept.
  // A whole one the renderer has not taken yet stays.
  if (!(frame_ready_ && completed_.whole && !building_.whole)) std::swap(completed_, building_);
  frame_ready_ = true;
  copied_ms_ += std::exchange(copying_ms_, 0);
  frame_ended_.notify_all();
  lock.unlock();
  // The last on top: each draw of the next frame gets the memory of its like.
  spare_.clear();
  for (auto* draws : {&building_.passes, &building_.draws}) {
    spare_.insert(spare_.end(), std::make_move_iterator(draws->rbegin()), std::make_move_iterator(draws->rend()));
  }
  building_.Clear();
  // The game waits until the renderer has taken this frame: each one is shown, evenly spaced. Here and not before
  // handing it over: the controller is read for the next one then, and not a frame too early. Not for long, in case
  // the renderer is busy loading.
  lock.lock();
  const auto waits = std::chrono::steady_clock::now();
  if (REXCVAR_GET(native_renderer)) frame_ended_.wait_for(lock, std::chrono::milliseconds(50), [&] { return !frame_ready_; });
  const auto ended = std::chrono::steady_clock::now();
  const double waited = std::chrono::duration<double, std::milli>(ended - waits).count();
  waited_ms_ += waited;
  const double took = std::chrono::duration<double, std::milli>(ended - last_end_).count();
  if (whole) REXLOG_INFO("NativeCapture: a whole frame took the game {:.1f} ms, the one before it {:.1f} ms", took, last_ms_);
  last_ms_ = took;
  if (took > 35 && REXCVAR_GET(native_renderer)) {
    REXLOG_INFO("NativeCapture: a frame took the game {:.0f} ms, {:.0f} of it waiting for the renderer", took, waited);
  }
  last_end_ = ended;
}

void FrameCapture::ReadsInput() {
  if (!Enabled()) return;
  {
    std::lock_guard lock(mutex_);
    if (building_.input != std::chrono::steady_clock::time_point{}) return;  // another controller, the same frame
    building_.input = std::chrono::steady_clock::now();
  }
  if (!NativeRendererBeforeInput()) return;
  std::lock_guard lock(mutex_);
  building_.input = std::chrono::steady_clock::now();
}

bool FrameCapture::TakeFrame(CapturedFrame& out, int milliseconds) {
  std::unique_lock lock(mutex_);
  if (!frame_ended_.wait_for(lock, std::chrono::milliseconds(milliseconds), [&] { return frame_ready_; })) return false;
  std::swap(out, completed_);
  frame_ready_ = false;
  frame_ended_.notify_all();
  return true;
}

}  // namespace native_capture

// The game's only call of XamInputGetState, for the controller r3: with r4 its flags and r5 the state.
REX_EXTERN(__imp__XamInputGetState);
REX_HOOK_RAW(sub_82409BC8) {
  native_capture::FrameCapture::Get().ReadsInput();
  ctx.r5.u64 = ctx.r4.u64;
  ctx.r4.s64 = 1;
  __imp__XamInputGetState(ctx, base);
}

// The game's VdSwap call: every draw of the frame has been issued, on this same thread.
void NativeFrameEndHook() {
  native_capture::FrameCapture::Get().EndFrame();
  NativeRendererTick();
}

// The traversal that draws has just read whether to leave out what is out of sight (r11); its settings are at
// r30, the projection at +288.
void NativeCullingHook(PPCRegister& r11, PPCRegister& r30) {
  if (native_capture::FrameCapture::Get().WantsWhole(native_capture::ReadFloat(r30.u32 + 288 + 4 * 11) != 0)) r11.u64 = 0;
}

// Start of the XDK's D3DDevice_DrawIndexedVertices: r3 the device, r5 the first index, r6 the index
// count.
void NativeDeviceDrawHook(PPCRegister& r3, PPCRegister& r5, PPCRegister& r6) {
  native_capture::FrameCapture::Get().CaptureDeviceDraw(r3.u32, r5.u32, r6.u32);
}

// Start of the XDK's D3DDevice_DrawVertices: r3 the device, r4 the primitive type, r5 the first vertex,
// r6 the vertex count.
void NativeDevicePassHook(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r6) {
  native_capture::FrameCapture::Get().CapturePass(r3.u32, r4.u32, r5.u32, r6.u32);
}

// The same draws, once the device has sent their state.
void NativeDevicePassSetHook() { native_capture::FrameCapture::Get().RefreshVertexShader(); }
void NativeDeviceDrawSetHook() { native_capture::FrameCapture::Get().RefreshVertexShader(); }

// The device sets up another vertex shader or layout: until NativeVertexShaderCopyHook says otherwise
// it uses the shader object's own microcode.
void NativeVertexShaderHook() { native_capture::FrameCapture::Get().SetVertexShaderCopy(); }

// It has patched a copy of the microcode in the command buffer: r26 its address, r27 its size.
void NativeVertexShaderCopyHook(PPCRegister& r26, PPCRegister& r27) {
  native_capture::FrameCapture::Get().SetVertexShaderCopy(r26.u32, r27.u32);
}
