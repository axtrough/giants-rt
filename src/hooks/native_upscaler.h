#pragma once

// AMD's FSR for the native renderer: makes the finished scene from smaller ones, or smoother, out of several frames.
// Through the libraries of the FidelityFX SDK (amd_fidelityfx_loader_dx12.dll and amd_fidelityfx_upscaler_dx12.dll,
// beside the program); FSR 4 where the graphics card has it, else FSR 3.1, as the SDK chooses.

#include <d3d12.h>
#include <wrl/client.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "native_ngx.h"

// Set before the networks are made: NVIDIA's take the place of AMD's, where they are there.
inline std::atomic<bool> nvidia_networks = false;

// One of the networks below. The first time in a day it takes seconds to come (the driver makes its shaders), so that is
// on another thread; what it does is left out until it is ready.
template <class Network>
struct Coming {
  std::atomic<bool> ready = false;
  Network network;
};
inline bool wait_for_networks = false;  // for tools/frame_replay
template <class Network, class... Sizes>
std::shared_ptr<Coming<Network>> Load(ID3D12Device* device, Sizes... sizes) {
  auto coming = std::make_shared<Coming<Network>>();
  auto load = [=, device = Microsoft::WRL::ComPtr<ID3D12Device>(device)] {
    // One after the other: AMD's library doesn't say whether it may be asked twice at once.
    static std::mutex one;
    std::lock_guard lock(one);
    if (coming.use_count() > 1 && coming->network.Initialize(device.Get(), sizes...)) coming->ready = true;
  };
  if (wait_for_networks) load();
  else std::thread(load).detach();
  return coming;
}

class NativeUpscaler {
 public:
  ~NativeUpscaler() { Release(); }
  // False if there is no FSR here. The GPU must be done with the one before.
  bool Initialize(ID3D12Device* device, UINT width, UINT height, UINT out_width, UINT out_height);
  void Release();
  explicit operator bool() const { return context_ || ngx_; }
  // How far to shift the next frame's picture right and down, in pixels.
  void NextJitter(float jitter[2]);

  struct Frame {
    // The color and the motion readable by compute shaders, the depth too, the output for unordered access.
    ID3D12Resource *color, *depth, *motion, *output;
    float near_plane, far_plane, field_of_view;  // the last from top to bottom, in radians
    float sharpness = 0;  // 0 to 1
    float milliseconds;                         // since the frame before
    bool reset;                                 // it has nothing in common with that one
  };
  // Changes the list's descriptor heaps, root signatures and pipeline.
  bool Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame);

 private:
  void* context_ = nullptr;
  NativeNgx* ngx_ = nullptr;
  UINT width_ = 0, height_ = 0, out_width_ = 0, out_height_ = 0;
  int phases_ = 1, phase_ = 0;
  float jitter_[2] = {};
};

// AMD's FSR Radiance Caching: a neural network that learns the light in the level while the game runs. Through
// amd_fidelityfx_radiancecache_dx12.dll, a preview of AMD's.
class NativeCache {
 public:
  ~NativeCache() { Release(); }
  // False if there is none here. The GPU must be done with the one before.
  bool Initialize(ID3D12Device* device, UINT most_questions, UINT most_lessons);
  void Release();
  explicit operator bool() const { return context_ != nullptr; }

  struct Frame {
    // Buffers for unordered access, as in shaders/native_light.hlsl.
    ID3D12Resource *questions, *answers, *lessons, *targets, *counts;
    bool learn;   // false: answer. After it the counts are 0
    bool forget;  // all it has learned, first
  };
  // Changes the list's descriptor heaps, root signatures and pipeline.
  bool Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame);

 private:
  void* context_ = nullptr;
};

// AMD's FSR Frame Generation: a picture between the last two. Through amd_fidelityfx_framegeneration_dx12.dll: a neural
// network on an RX 9000, FSR 3.1's arithmetic on other cards, as the SDK chooses. Without the SDK's swap chain: who shows
// the pictures sees to when.
class NativeGenerator {
 public:
  ~NativeGenerator() { Release(); }
  // False if there is none here. The scene's size, and that of the pictures, of that format.
  bool Initialize(ID3D12Device* device, UINT width, UINT height, UINT out_width, UINT out_height, DXGI_FORMAT format, bool hdr);
  void Release();
  explicit operator bool() const { return context_ || ngx_; }

  struct Frame {
    // The depth, the motion and the finished picture readable by compute shaders, the output for unordered access.
    ID3D12Resource *depth, *motion, *picture, *output;
    ID3D12Resource* without_interface;  // the picture before texts and bars, as readable; null: there is none
    float near_plane, far_plane, field_of_view;  // as for NativeUpscaler
    float jitter[2];
    float milliseconds;
    const float* world_from_view;  // rows: right, up, back, and where it is
    const float* old_from_view;    // from this frame's camera to that of the one before
    bool reset;
  };
  // Changes the list's descriptor heaps, root signatures and pipeline.
  bool Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame);

 private:
  void* context_ = nullptr;
  NativeNgx* ngx_ = nullptr;
  UINT width_ = 0, height_ = 0, out_width_ = 0, out_height_ = 0;
  bool hdr_ = false;
  uint64_t number_ = 0;
};

// AMD's FSR Ray Regeneration: smooths traced light with a neural network. Through amd_fidelityfx_denoiser_dx12.dll; only
// on graphics cards from the RX 9000 series on.
class NativeDenoiser {
 public:
  ~NativeDenoiser() { Release(); }
  // False if there is none here. The GPU must be done with the one before.
  bool Initialize(ID3D12Device* device, UINT width, UINT height);
  void Release();
  explicit operator bool() const { return context_ || ngx_; }
  // NVIDIA's: the normals are to be plain ones and the paint white.
  bool plain() const { return ngx_ != nullptr; }

  struct Frame {
    // Readable by compute shaders, the output for unordered access. As in Halve() in shaders/native_light.hlsl.
    ID3D12Resource *depth, *motion, *normals, *paint, *light, *output;
    const float *view_from_world, *projection;
    float moved[3];   // the camera since the frame before: from now to then, in world space
    float jitter[2];  // how far the picture is shifted right and down, in pixels
    float farthest;   // what is beyond is left alone
    uint32_t number;
    bool reset;  // it has nothing in common with the frame before
  };
  // Changes the list's descriptor heaps, root signatures and pipeline.
  bool Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame);

 private:
  void* context_ = nullptr;
  NativeNgx* ngx_ = nullptr;
  UINT width_ = 0, height_ = 0;
};
