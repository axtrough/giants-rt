#pragma once

// Captures the engine's draw calls each frame for the native D3D12 renderer.
//
// The hook at igGeometryAttr::draw fills a CapturedFrame
// with every draw's vertex data, index data, matrices and texture info. NativeFrameEndHook, at the
// game's VdSwap call, completes the frame for the renderer to take.

#include <array>
#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <mutex>
#include <unordered_set>
#include <utility>
#include <vector>

#include "later_copies.h"

namespace native_capture {

inline constexpr uint32_t kSamplers = 16;

// Vertex format element, decoded from igVertexFormat.
struct VertexElement {
  uint8_t type;        // 0x02 float3, 0x03 float4, 0x05 D3DCOLOR, 0x28 DEC3N, 0x2A half2
  uint8_t usage;       // 0 position, 1 normal, 2 tangent, 4 colour, 5 texcoord,
                       // 6 bone weights, 8 bone indices
  uint8_t usage_index; // 0 or 1 (lightmap UV)
  uint16_t offset;     // byte offset in the vertex
};

struct VertexFormat {
  uint32_t stride;
  // Skinned meshes hold two arrays: this many bytes per vertex of everything else, then, from the
  // next multiple of 16, the texture coordinates and colours. 0: one interleaved array.
  uint32_t first_stream_stride;
  std::vector<VertexElement> elements;

  // Where a vertex array of this format holds an element of vertex 0, and its distance to the next.
  size_t Offset(const VertexElement& element, uint32_t vertex_count) const {
    const bool second = first_stream_stride && (element.usage == 4 || element.usage == 5);
    return element.offset + (second ? (size_t(first_stream_stride) * vertex_count + 15) & ~size_t(15) : 0);
  }
  uint32_t Stride(const VertexElement& element) const {
    if (!first_stream_stride) return stride;
    return element.usage == 4 || element.usage == 5 ? stride - first_stream_stride : first_stream_stride;
  }
};

// A single draw call captured from the engine.
struct CapturedDraw {
  // Geometry: the vertex data as the game holds it (big-endian), the indices host-endian.
  std::vector<uint8_t> vertex_data;
  std::vector<uint16_t> index_data;  // empty when not indexed
  VertexFormat format;
  uint32_t vertex_count;
  uint32_t primitive_count;
  uint32_t first_index;
  uint32_t index_count;     // of the D3D draw
  uint32_t primitive_type;  // 3 triangle list, 4 triangle strip

  // Matrices from the visual context, row-major, row vectors.
  float projection[16];
  float view[16];
  float model[16];

  // The Xenos texture fetch constants of the first samplers (address, format, size), as the D3D
  // device holds them; all zero where nothing is bound. On characters 0 is the diffuse texture,
  // 3 environment, 4 normal, 6 specular.
  uint32_t texture_fetch[kSamplers][6];

  // The D3D device's copies of the render state registers at the draw.
  uint32_t depth_control, blend_control, color_control, mode_control, color_mask;
  float alpha_ref;
  uint32_t surface_info, color_info;
  float depth_scale, depth_offset;  // of the viewport: the sky is moved to the far end
  // Shader constants, 256 float4 each, still big-endian: the vertex shader's, then the pixel
  // shader's.
  std::vector<uint32_t> constants;
  // All fetch constants (textures from the start, vertex buffers from the end) and the microcode of
  // both shaders, big-endian.
  std::vector<uint32_t> fetch_constants, vertex_shader, pixel_shader;
  // The boolean shader constants, a bit each: they switch parts of the shaders on.
  uint32_t booleans[8];
  // Set by the renderer: the part of its opacity that is left to a layer of grass with others put
  // between it and the next.
  float layer_share = 1;
};

struct CapturedFrame {
  std::vector<CapturedDraw> draws;
  // The draws without indices, the full-screen passes among them. Each keeps in primitive_count how
  // many of draws came before it.
  std::vector<CapturedDraw> passes;
  // The display's gamma ramp, 256 entries: 10 bits each of red, green and blue, blue lowest.
  std::vector<uint32_t> ramp;
  uint64_t frame_number;
  bool whole = false;  // the game left nothing out for being out of sight
  std::chrono::steady_clock::time_point input{};  // when the game read the controller for it
  void Clear() {
    draws.clear();
    passes.clear();
    ramp.clear();
    frame_number = 0;
    whole = false;
    input = {};
  }
};

// Thread-safe frame capture state.
class FrameCapture {
 public:
  static FrameCapture& Get();

  // Called by the geometry draw hook: captures one draw call.
  void CaptureGeometryDraw(uint32_t attr_guest, uint32_t ctx_guest);

  // Called at the D3D draw the last captured geometry leads to: adds the device's state, complete
  // only then, and puts the draw into the frame.
  void CaptureDeviceDraw(uint32_t device_guest, uint32_t first_index, uint32_t index_count);

  // The same for a D3D draw without indices, whose vertices are read from the device's stream.
  void CapturePass(uint32_t device_guest, uint32_t type, uint32_t first_vertex, uint32_t vertex_count);

  // Called where the D3D device sets up a vertex shader for a draw: with no arguments it takes the
  // shader object's own microcode, else a copy patched for the vertex layout in the command buffer.
  void SetVertexShaderCopy(uint32_t address = 0, uint32_t bytes = 0);

  // Once the device has written the vertex layout into the draw's vertex shader.
  void RefreshVertexShader();

  // Whether the game should draw what is out of sight too, this time. perspective: it is about to draw through
  // a camera that has one.
  bool WantsWhole(bool perspective);
  // The renderer would like one soon.
  void AskWhole() {
    std::lock_guard lock(mutex_);
    whole_asked_ = true;
  }

  // Called when the game reads a controller.
  void ReadsInput();

  // Called at frame boundaries to swap the captured frame to the renderer.
  void EndFrame();

  // The renderer reads this. Lock, copy, unlock.
  // Of the game, since the last look: for the renderer, for all the rest, and the part of that spent here on copies.
  double waited_ms_ = 0, made_ms_ = 0, copied_ms_ = 0;
  std::array<double, 3> GameTimes() {
    std::lock_guard lock(mutex_);
    return {std::exchange(waited_ms_, 0), std::exchange(made_ms_, 0), std::exchange(copied_ms_, 0)};
  }
  bool TakeFrame(CapturedFrame& out, int milliseconds = 5);

 private:
  // The device's state into the draw. Returns the physical address of the vertex shader.
  uint32_t ReadDevice(uint32_t device_guest, CapturedDraw& draw);
  // An empty draw with the memory of one the renderer is done with: 17 MB a frame would be new pages each time.
  CapturedDraw Spare();

  std::mutex mutex_;
  std::condition_variable frame_ended_;
  CapturedFrame building_;     // the frame being built (game thread)
  CapturedFrame completed_;    // the last complete frame (renderer reads)
  bool frame_ready_ = false;
  uint64_t frame_counter_ = 0;
  uint64_t last_whole_ = 0;  // the number of the last frame drawn whole
  bool whole_asked_ = false;

  std::vector<CapturedDraw> spare_;  // game thread
  double copying_ms_ = 0;            // of this frame (game thread)
  // Copies a block of the game's meshes, the big ones that lay there in the frame before too on another thread: the level's
  // stay as they are, and the console's GPU read them later than this as well.
  void CopyMesh(void* to, uint32_t address, size_t bytes, bool swapped);
  LaterCopies& later_ = *new LaterCopies;       // its thread never ends
  std::vector<LaterCopies::Copy> pending_copies_;  // those of pending_, once it is in the frame: what is dropped frees its memory
  std::unordered_set<uint64_t> meshes_, old_meshes_;  // the big blocks of this frame and of the last, by address and size
  CapturedDraw pending_;  // the geometry whose D3D draw comes next (game thread)
  bool has_pending_ = false;
  CapturedDraw* last_ = nullptr;  // the last captured draw, for its vertex shader (game thread)
  uint32_t last_vertex_shader_ = 0;  // physical address of the last captured draw's
  std::vector<uint32_t> vertex_shader_copy_;  // empty: the shader object's own is in use
  std::chrono::steady_clock::time_point last_report_{}, last_end_{};
  double last_ms_ = 0;  // from one frame's end to the next
};

}  // namespace native_capture
