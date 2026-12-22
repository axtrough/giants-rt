#pragma once

// AMD's FSR for the native renderer: makes the finished scene from smaller ones, or smoother, out of several frames.
// Through the libraries of the FidelityFX SDK (amd_fidelityfx_loader_dx12.dll and amd_fidelityfx_upscaler_dx12.dll,
// beside the program); FSR 4 where the graphics card has it, else FSR 3.1, as the SDK chooses.

#include <d3d12.h>

#include <string>

class NativeUpscaler {
 public:
  ~NativeUpscaler() { Release(); }
  // False if there is no FSR here. The GPU must be done with the one before.
  bool Initialize(ID3D12Device* device, UINT width, UINT height, UINT out_width, UINT out_height);
  void Release();
  explicit operator bool() const { return context_ != nullptr; }
  // How far to shift the next frame's picture right and down, in pixels.
  void NextJitter(float jitter[2]);

  struct Frame {
    // The color and the motion readable by compute shaders, the depth too, the output for unordered access.
    ID3D12Resource *color, *depth, *motion, *output;
    float near_plane, far_plane, field_of_view;  // the last from top to bottom, in radians
    float milliseconds;                         // since the frame before
    bool reset;                                 // it has nothing in common with that one
  };
  // Changes the list's descriptor heaps, root signatures and pipeline.
  bool Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame);

 private:
  void* context_ = nullptr;
  UINT width_ = 0, height_ = 0, out_width_ = 0, out_height_ = 0;
  int phases_ = 1, phase_ = 0;
  float jitter_[2] = {};
};
