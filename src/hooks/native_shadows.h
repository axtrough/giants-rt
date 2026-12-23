#pragma once

// The ray tracing scene of the native renderer, and the light traced in it: the sun, the sky, and what
// comes from them off other surfaces.

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "native_frame_capture.h"
#include "native_upscaler.h"

// How many of the mesh's units one repeat of its texture covers. 0: the texture does not repeat, its
// parts each belong to a place of their own.
float RepeatSize(const native_capture::CapturedDraw& draw);

class NativeShadows {
 public:
  // How much the parts of a texture glow, 0 to 255; the most of each piece of it.
  struct GlowMap {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> texels;
  };
  // Its pictures, as in shaders/native_light.hlsl. kSun: how much of the sun's disc is seen. kLight: what
  // comes from everything else, linear. kMirror: what mirrors show, alpha 0 elsewhere.
  // kAir: the light in the air, see there.
  enum Picture : UINT { kSunRaw, kSun, kRaw, kHistory, kOtherHistory, kOldDistance, kLight, kSmoothing, kSkyAverage, kMirror, kAir, kNewAir, kLamps,
                      kHalfDepth, kHalfMotion, kHalfNormals, kHalfPaint, kHalfRaw, kHalfLight, kNewMirror, kPictures };
  // The descriptors it uses in the renderer's heap, from first_slot on: to read the pictures, to write
  // them, the depth.
  enum : UINT { kTargetSlots = kPictures, kDepthSlot = 2 * kPictures, kSlots };

  // What rays see of a mesh: its texture. They pass through where that is below cut in its alpha channel.
  struct Look {
    UINT slot = 0, sampler = 0;
    float cut = 0;  // below 0: it glows only where its texture is clear, which lies by its second coordinates
    bool fades = false;  // the alpha of its vertices counts too
    float glow[3] = {};  // times its texture: the light it gives, linear
    UINT glow_slot = 0;  // not 0: times the square of what these maps say for each texel, or least_glow
    float least_glow = 0;
    const GlowMap* glow_map = nullptr;  // the same for the CPU
    bool in_bowl = false;  // a lamp whose own bowl keeps none of its light off the room
  };

  // False if the GPU can't do it.
  bool Initialize(ID3D12Device* device, ID3D12DescriptorHeap* heap, UINT first_slot,
                  ID3D12Resource* depth, UINT width, UINT height);

  // A frame: Begin, Add... for each mesh, Trace. The GPU must be done with the frame before.
  void Begin();
  // For pictures of another size. The GPU must be done with the ones before.
  bool Resize(ID3D12Resource* depth, UINT width, UINT height);
  // The light smoothed by AMD's network, not by this, once it is there. The GPU must be done with the frames before.
  void Regenerate(bool on);
  // The same for AMD's neural cache of the light on what is out of the picture.
  bool Cache(bool on);
  // A mesh that keeps its shape. level: it stands in the level itself, in world space, with light
  // baked into it; it stays in the scene when the camera turns away from it.
  void AddRigid(const native_capture::CapturedDraw& draw, const float view_from_model[16], bool level,
                const Look& look);
  // A mesh the GPU deforms. Returns where in SkinnedVertices() its view space positions belong, in
  // bytes.
  uint32_t AddSkinned(const native_capture::CapturedDraw& draw, const Look& look);
  // Sprites that add light: nine floats a triangle, in view space, and what Surfaces() makes of others.
  void AddSprites(const std::vector<float>& corners, const std::vector<uint32_t>& surfaces, const Look& look);
  // The buffer for them, as an unordered access view, once all skinned meshes are added.
  ID3D12Resource* SkinnedVertices();
  // What was seen before but not in this frame: the level's meshes, and things that stood still when
  // the picture lost them. sun_in_world tells another level by its sun. whole: the game drew all there is.
  void AddUnseen(const float view_from_world[16], const float world_from_view[16], const float projection[16],
                 const float sun_in_world[3], bool whole);
  struct Light {
    float to_sun[3], sun[3], sky[3];  // view space; linear, the sky's the average over all directions
    UINT sky_slot, normals_slot, motion_slot;
    float jitter[2];  // how far the picture is shifted right and down, in pixels
    bool bounced_only = false;  // to look at: kLight without what comes straight from the sky and from what glows
  };
  // Called with the name of each part of Trace() after it, to measure its time.
  std::function<void(const char*)> stamp = [](const char*) {};
  // Builds the scene and traces it. The depth, the normals and the sky must be readable by compute
  // shaders; leaves kSun, kLight and kMirror for pixel shaders. check: see "mode" in shaders/native_light.hlsl.
  void Trace(ID3D12GraphicsCommandList4* list, const float projection[16], const float view_from_world[16],
             const float world_from_view[16], const Light& light, ID3D12DescriptorHeap* samplers, bool check);

  size_t level() const { return level_drawn_; }
  size_t unseen() const { return unseen_; }
  size_t moving() const { return moving_; }

 private:
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;
  // A place in one of a pool's big buffers. A buffer of its own for each mesh was a call into the kernel to make and to
  // free it: hundreds of them at once, in a new part of a level, were a freeze.
  struct Piece {
    ID3D12Resource* buffer = nullptr;
    UINT64 at = 0, bytes = 0;
    uint8_t* mapped = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS address = 0;
    explicit operator bool() const { return buffer; }
  };
  using Unused = std::map<UINT64, UINT64>;  // where, how long
  struct Pool {
    D3D12_HEAP_TYPE heap;
    D3D12_RESOURCE_STATES state;
    D3D12_RESOURCE_FLAGS flags;
    struct Block {
      ComPtr<ID3D12Resource> resource;
      uint8_t* mapped = nullptr;
      Unused unused;
    };
    std::vector<Block> blocks;  // shortcut: never freed; the most a level has needed, tens of MB.
  };
  struct Mesh {
    Piece data, structure;  // positions, indices, then what belongs in triangles_
    uint64_t scratch_size = 0;
    D3D12_RAYTRACING_GEOMETRY_DESC geometry = {};
    uint32_t triangles = 0, triangle_bytes = 0;  // its place in triangles_
    uint64_t triangles_at = 0;                   // and in data
    Look look;
    uint32_t address = 0, bytes = 0;  // of the vertices in the game's memory
    uint64_t content = 0;
    uint64_t last_frame = 0, level_frame = 0;  // drawn at all, and as a part of the level
    bool merged = false;  // see merged_
    bool built = false, level = false;
    float low[3] = {}, high[3] = {};  // the corners of its box
    std::vector<std::array<float, 6>> pieces;  // of what glows: the corners of the box of each
  };
  struct Thing {  // a rigid mesh outside the level's
    uint64_t mesh;  // its key
    std::array<float, 16> world_from_model;
    uint64_t last_frame;
    int frames;  // it has been in this place
  };
  struct Caster {  // as in the shader
    uint32_t triangles, slot, sampler;
    float alpha_cut;
    uint32_t indices = UINT32_MAX, vertices = 0;
    float glow[3] = {};
    uint32_t glow_slot = 0;
    float least_glow = 0;
  };
  struct Buffer {
    ComPtr<ID3D12Resource> resource;
    UINT64 size = 0;
    void* mapped = nullptr;
  };

  ComPtr<ID3D12Resource> Create(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
                                D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE);
  // Makes the buffer at least this big; what was in it is lost.
  bool Fit(Buffer& buffer, UINT64 size, D3D12_HEAP_TYPE heap,
           D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_GENERIC_READ);
  D3D12_GPU_VIRTUAL_ADDRESS Put(Buffer (&buffers)[2], const void* data, size_t bytes);
  void AddInstance(const Mesh& mesh, const float view_from_model[16], UINT mask);
  void AddCaster(const Mesh& mesh, const float view_from_model[16]);
  void AddInstance(D3D12_GPU_VIRTUAL_ADDRESS structure, const float view_from_model[16], UINT mask);
  // The level's meshes, seen or not.
  void AddLevel(const float view_from_world[16]);
  void Split();
  // A ball around something that glows, for rays to aim at: x, y, z, radius, as in the shader.
  void AddLamp(const std::array<float, 4>& ball, const float glow[3]);
  // A piece and back. False: there is none that big.
  static bool Take(Unused& unused, UINT64 bytes, UINT64& at);
  static void Return(Unused& unused, UINT64 at, UINT64 bytes);
  Piece Take(Pool& pool, UINT64 bytes);
  // To be used again once the GPU is done with it.
  void Retire(Pool& pool, Piece& piece);
  void Build(ID3D12GraphicsCommandList4* list,
             const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs,
             D3D12_GPU_VIRTUAL_ADDRESS target, UINT64& scratch_at);

  ComPtr<ID3D12Device5> device_;
  ComPtr<ID3D12DescriptorHeap> heap_;
  UINT first_slot_ = 0, width_ = 0, height_ = 0;
  ComPtr<ID3D12RootSignature> root_signature_;
  ComPtr<ID3D12PipelineState> pipelines_[17];  // by "mode" in shaders/native_light.hlsl
  ComPtr<ID3D12Resource> pictures_[kPictures];
  D3D12_RESOURCE_STATES states_[kPictures] = {};
  float old_view_from_world_[16] = {}, old_jitter_[2] = {}, old_eye_[3] = {};
  std::shared_ptr<Coming<NativeDenoiser>> denoiser_;
  bool regenerate_ = false;
  NativeCache cache_;
  bool caching_ = false;
  enum : UINT { kQuestions, kAnswers, kLessons, kTargets, kCounts, kWaiting, kCacheBuffers };  // as in the shader
  ComPtr<ID3D12Resource> cache_buffers_[kCacheBuffers];
  float cache_middle_[3] = {};  // of the box it knows
  uint32_t cache_age_ = 0;      // frames it has learned in this box
  uint32_t traced_frames_ = 0;
  ComPtr<ID3D12Resource> cells_;  // the light all over the level, see Cell in the shader
  uint64_t last_traced_ = 0;
  ComPtr<ID3D12Resource> triangles_;        // of the meshes that keep their shape, 16 bytes each
  Unused unused_;                           // pieces of it
  Pool uploads_ = {D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, {}};
  Pool structures_ = {D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, {}};

  // The GPU still draws a frame while the next one is put together: what the CPU writes is there twice, and what it
  // lets go of stays until both are done.
  UINT turn_ = 0;
  std::vector<ComPtr<ID3D12Resource>> retired_[2];
  std::vector<std::pair<Pool*, Piece>> retired_pieces_[2];
  void Retire(Mesh& mesh);

  uint64_t frame_ = 0;
  std::map<uint64_t, std::unique_ptr<Mesh>> meshes_;
  std::vector<Thing> things_;
  // The level's meshes in one structure: the boxes of hundreds of them overlap, and a ray has to look into each. Made
  // when no new ones have come for a while; until then the new ones stand beside it.
  struct {
    std::vector<uint64_t> keys;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometry;
    Piece structure;
    uint64_t scratch_size = 0;
    bool built = false;
  } merged_;
  uint64_t last_new_ = 0;  // frame with a new one
  float level_sun_[3] = {};
  size_t level_drawn_ = 0, unseen_ = 0, moving_ = 0;

  // The frame's.
  std::vector<D3D12_RAYTRACING_INSTANCE_DESC> instances_;
  std::vector<Caster> casters_, skinned_casters_;
  std::vector<std::pair<uint64_t, std::array<float, 16>>> placed_;  // things' keys, view from model
  std::vector<uint32_t> skinned_triangles_;
  std::vector<uint16_t> skinned_indices_;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> skinned_geometry_;  // offsets instead of addresses
  uint32_t skinned_bytes_ = 0;
  struct Lamp {
    std::array<float, 4> ball;
    float brightness;
    std::array<float, 3> through = {};  // of one in a bowl: its light, for what the bowl would hide
  };
  std::vector<Lamp> lamps_;
  // The glowing parts of deformed meshes: which vertices are around each, and how brightly it glows on average.
  struct Part {
    std::vector<uint16_t> vertices;
    float brightness = 0;
  };
  std::map<std::array<uint32_t, 5>, std::vector<Part>> parts_;
  const std::vector<Part>& PartsOf(const native_capture::CapturedDraw& draw, const std::vector<uint16_t>& indices, const Look& look);
  std::vector<Caster> sprite_casters_;
  std::vector<float> sprite_corners_;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> sprite_geometry_;  // the same
  Buffer sprite_structure_, skinned_vertices_, skinned_structure_, scene_, scratch_;
  Buffer sprite_vertices_[2], skinned_index_buffer_[2], instance_buffer_[2], caster_buffer_[2], triangle_buffer_[2],
      constant_buffer_[2];
};

#endif
