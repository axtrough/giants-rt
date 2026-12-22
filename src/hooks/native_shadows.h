#pragma once

// The ray tracing scene of the native renderer, and the sun's shadows traced in it.

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <array>
#include <map>
#include <memory>
#include <vector>

#include "native_frame_capture.h"

// How many of the mesh's units one repeat of its texture covers. 0: the texture does not repeat, its
// parts each belong to a place of their own.
float RepeatSize(const native_capture::CapturedDraw& draw);

class NativeShadows {
 public:
  // The descriptors it uses in the renderer's heap, from first_slot on.
  enum : UINT { kResultSlot, kDepthSlot, kTracedSlot, kTracedTargetSlot, kResultTargetSlot, kSlots };

  // Where rays pass through a texture: below cut in its alpha channel. slot 0: nowhere.
  struct CutOut {
    UINT slot = 0, sampler = 0;
    float cut = 0;
  };

  // False if the GPU can't do it.
  bool Initialize(ID3D12Device* device, ID3D12DescriptorHeap* heap, UINT first_slot,
                  ID3D12Resource* depth, UINT width, UINT height);

  // A frame: Begin, Add... for each mesh, Trace. The GPU must be done with the frame before.
  void Begin();
  // A mesh that keeps its shape. level: it stands in the level itself, in world space, with light
  // baked into it; it stays in the scene when the camera turns away from it.
  void AddRigid(const native_capture::CapturedDraw& draw, const float view_from_model[16], bool level,
                const CutOut& cut_out);
  // A mesh the GPU deforms. Returns where in SkinnedVertices() its view space positions belong, in
  // bytes.
  uint32_t AddSkinned(const native_capture::CapturedDraw& draw, const CutOut& cut_out);
  // The buffer for them, as an unordered access view, once all skinned meshes are added.
  ID3D12Resource* SkinnedVertices();
  // What was seen before but not in this frame: the level's meshes, and things that stood still when
  // the picture lost them. sun_in_world tells another level by its sun.
  void AddUnseen(const float view_from_world[16], const float world_from_view[16], const float projection[16],
                 const float sun_in_world[3]);
  // Builds the scene and traces it. depth in the state NON_PIXEL_SHADER_RESOURCE; leaves the picture
  // for pixel shaders in kResultSlot. check: see "mode" in shaders/native_shadow.hlsl.
  void Trace(ID3D12GraphicsCommandList4* list, const float projection[16], const float to_sun[3],
             D3D12_GPU_DESCRIPTOR_HANDLE samplers, bool check);

  size_t level() const { return level_drawn_; }
  size_t unseen() const { return unseen_; }
  size_t moving() const { return moving_; }

 private:
  template <typename T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;
  struct Mesh {
    ComPtr<ID3D12Resource> data, structure;  // positions, then indices
    uint64_t scratch_size = 0;
    D3D12_RAYTRACING_GEOMETRY_DESC geometry = {};
    std::vector<float> coordinates;  // of the cut-outs: 6 per triangle
    CutOut cut_out;
    uint32_t address = 0, bytes = 0;  // of the vertices in the game's memory
    uint64_t content = 0;
    uint64_t last_frame = 0;
    bool built = false, level = false;
    float low[3] = {}, high[3] = {};  // the corners of its box
  };
  struct Thing {  // a rigid mesh outside the level's
    uint64_t mesh;  // its key
    std::array<float, 16> world_from_model;
    uint64_t last_frame;
    int frames;  // it has been in this place
  };
  struct Caster {  // as in the shader
    uint32_t first_uv, slot, sampler;
    float alpha_cut;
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
  D3D12_GPU_VIRTUAL_ADDRESS Put(Buffer& buffer, const void* data, size_t bytes);
  void AddInstance(const Mesh& mesh, const float view_from_model[16], UINT mask);
  uint32_t AddCaster(const CutOut& cut_out, const std::vector<float>& coordinates);
  void Build(ID3D12GraphicsCommandList4* list,
             const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs,
             D3D12_GPU_VIRTUAL_ADDRESS target, UINT64& scratch_at);

  ComPtr<ID3D12Device5> device_;
  ComPtr<ID3D12DescriptorHeap> heap_;
  UINT first_slot_ = 0, width_ = 0, height_ = 0;
  ComPtr<ID3D12RootSignature> root_signature_;
  ComPtr<ID3D12PipelineState> pipeline_;
  ComPtr<ID3D12Resource> traced_, result_;

  uint64_t frame_ = 0;
  std::map<uint64_t, std::unique_ptr<Mesh>> meshes_;
  std::vector<Thing> things_;
  float level_sun_[3] = {};
  size_t level_drawn_ = 0, unseen_ = 0, moving_ = 0;

  // The frame's.
  std::vector<D3D12_RAYTRACING_INSTANCE_DESC> instances_;
  std::vector<Caster> casters_, skinned_casters_;
  std::vector<std::pair<uint64_t, std::array<float, 16>>> placed_;  // things' keys, view from model
  std::vector<float> coordinates_;
  std::vector<uint16_t> skinned_indices_;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> skinned_geometry_;  // offsets instead of addresses
  uint32_t skinned_bytes_ = 0;
  Buffer skinned_vertices_, skinned_index_buffer_, skinned_structure_, scene_, scratch_, instance_buffer_,
      caster_buffer_, coordinate_buffer_;
};

#endif
