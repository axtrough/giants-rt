#pragma once

// NVIDIA's networks for the native renderer, in place of AMD's in native_upscaler.h: DLSS, DLSS Frame Generation and DLSS
// Ray Reconstruction (NGX, nvngx_dlss*.dll beside the program), and Reflex (the driver's nvapi64.dll). Only on NVIDIA's
// graphics cards, and only built if thirdparty/ngx is there (not in git: NVIDIA's own licence).
// Untested: written after NVIDIA's headers without such a card.

#include <d3d12.h>
#include <wrl/client.h>

struct NVSDK_NGX_Handle;
struct NVSDK_NGX_Parameter;

class NativeNgx {
 public:
  enum Kind { kUpscaling, kGeneration, kReconstruction };
  // Null if it is not there. The feature itself comes with the first use, which needs a command list.
  static NativeNgx* Make(ID3D12Device* device, Kind kind, UINT width, UINT height, UINT out_width, UINT out_height,
                         DXGI_FORMAT format, bool hdr);
  ~NativeNgx();  // the GPU must be done with it

  struct Frame {
    // All readable by compute shaders, the output for unordered access.
    ID3D12Resource *color, *depth, *motion, *output;
    ID3D12Resource *without_interface, *normals, *paint;  // for kGeneration; for kReconstruction
    float jitter[2];
    float near_plane, far_plane, field_of_view, milliseconds;
    const float *world_from_view, *old_from_view;  // rows; for kGeneration
    bool reset;
  };
  // Changes the list's descriptor heaps, root signatures and pipeline.
  bool Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame);

 private:
  NativeNgx() = default;
  Kind kind_;
  UINT width_, height_, out_width_, out_height_;
  DXGI_FORMAT format_;
  bool hdr_, failed_ = false;
  NVSDK_NGX_Parameter* parameters_ = nullptr;
  NVSDK_NGX_Handle* feature_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> black_;
};

// Whether the driver has Reflex. Then before each reading of the controller: waits there until it is time, if on.
bool NativeReflexThere(ID3D12Device* device);
void NativeReflexSleep(bool on);
