#ifdef _WIN32

#include "native_ngx.h"

#if __has_include("../../thirdparty/ngx/include/nvsdk_ngx.h")

#include <windows.h>

#include <dxgi1_6.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>

#include <rex/logging.h>

#include "../../thirdparty/ngx/include/nvsdk_ngx_helpers.h"
#include "../../thirdparty/ngx/include/nvsdk_ngx_helpers_d3d.h"
#include "../../thirdparty/ngx/include/nvsdk_ngx_helpers_dlssd.h"
#include "../../thirdparty/ngx/include/nvsdk_ngx_helpers_dlssd_d3d.h"
#include "../../thirdparty/ngx/include/nvsdk_ngx_helpers_dlssg.h"
#include "../../thirdparty/ngx/include/nvsdk_ngx_helpers_dlssg_d3d.h"
#include "../../thirdparty/ngx/nvapi/nvapi.h"

namespace {

constexpr const char* kNames[] = {"DLSS", "DLSS Frame Generation", "DLSS Ray Reconstruction"};
constexpr const char* kThere[] = {NVSDK_NGX_Parameter_SuperSampling_Available, NVSDK_NGX_Parameter_FrameGeneration_Available,
                                  NVSDK_NGX_Parameter_SuperSamplingDenoising_Available};

// NGX takes one call at a time, and the networks are loaded on a thread of their own.
std::recursive_mutex one;

bool Started(ID3D12Device* device) {
  static const bool started = [&] {
    std::error_code error;
    const std::filesystem::path logs = std::filesystem::temp_directory_path(error);
    const auto result = NVSDK_NGX_D3D12_Init_with_ProjectID("6d0a1f5e-3b52-4c1c-9b0e-7c6f2c9d4a11", NVSDK_NGX_ENGINE_TYPE_CUSTOM,
                                                            "1.0", logs.c_str(), device);
    if (NVSDK_NGX_FAILED(result)) REXLOG_WARN("NativeNgx: NVIDIA NGX does not start, error {:08X}", uint32_t(result));
    return NVSDK_NGX_SUCCEED(result);
  }();
  return started;
}

void Times(const float a[4][4], const float b[4][4], float out[4][4]) {
  for (int i = 0; i < 4; ++i) {
    for (int k = 0; k < 4; ++k) {
      out[i][k] = 0;
      for (int j = 0; j < 4; ++j) out[i][k] += a[i][j] * b[j][k];
    }
  }
}

}  // namespace

NativeNgx* NativeNgx::Make(ID3D12Device* device, Kind kind, UINT width, UINT height, UINT out_width, UINT out_height,
                           DXGI_FORMAT format, bool hdr) {
  std::lock_guard lock(one);
  if (!Started(device)) return nullptr;
  NVSDK_NGX_Parameter* parameters = nullptr;
  int there = 0;
  if (NVSDK_NGX_FAILED(NVSDK_NGX_D3D12_GetCapabilityParameters(&parameters))) return nullptr;
  if (NVSDK_NGX_FAILED(parameters->Get(kThere[kind], &there)) || !there) {
    REXLOG_WARN("NativeNgx: no {} on this graphics card, with this driver or beside the program", kNames[kind]);
    NVSDK_NGX_D3D12_DestroyParameters(parameters);
    return nullptr;
  }
  NativeNgx* const made = new NativeNgx;
  made->kind_ = kind;
  made->width_ = width;
  made->height_ = height;
  made->out_width_ = out_width;
  made->out_height_ = out_height;
  made->format_ = format;
  made->hdr_ = hdr;
  made->parameters_ = parameters;
  if (kind == kReconstruction) {
    // The light alone is smoothed, before any paint: nothing of it is a highlight. New resources are all 0.
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC desc = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}};
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                               nullptr, IID_PPV_ARGS(&made->black_)))) {
      delete made;
      return nullptr;
    }
  }
  REXLOG_INFO("NativeNgx: {}, {}x{} to {}x{}", kNames[kind], width, height, out_width, out_height);
  return made;
}

NativeNgx::~NativeNgx() {
  std::lock_guard lock(one);
  if (feature_) NVSDK_NGX_D3D12_ReleaseFeature(feature_);
  NVSDK_NGX_D3D12_DestroyParameters(parameters_);
}

bool NativeNgx::Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame) {
  if (failed_) return false;
  std::lock_guard lock(one);
  auto done = [&](const char* what, NVSDK_NGX_Result result) {
    if (NVSDK_NGX_FAILED(result)) {
      REXLOG_ERROR("NativeNgx: {} {}, error {:08X}", kNames[kind_], what, uint32_t(result));
      failed_ = true;  // not again in every frame
    }
    return !failed_;
  };
  if (!feature_) {
    const float times = float(out_width_) / width_;
    const auto quality = times < 1.1f   ? NVSDK_NGX_PerfQuality_Value_DLAA
                         : times < 1.6f ? NVSDK_NGX_PerfQuality_Value_MaxQuality
                         : times < 1.9f ? NVSDK_NGX_PerfQuality_Value_Balanced
                                        : NVSDK_NGX_PerfQuality_Value_MaxPerf;
    const int flags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
    NVSDK_NGX_Result result;
    if (kind_ == kUpscaling) {
      NVSDK_NGX_DLSS_Create_Params desc = {{width_, height_, out_width_, out_height_, quality}};
      desc.InFeatureCreateFlags = flags | (hdr_ ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure : 0);
      result = NGX_D3D12_CREATE_DLSS_EXT(list, 1, 1, &feature_, parameters_, &desc);
    } else if (kind_ == kGeneration) {
      NVSDK_NGX_DLSSG_Create_Params desc = {out_width_, out_height_, UINT(format_), width_, height_, false};
      result = NGX_D3D12_CREATE_DLSSG(list, 1, 1, &feature_, parameters_, &desc);
    } else {
      NVSDK_NGX_DLSSD_Create_Params desc = {NVSDK_NGX_DLSS_Denoise_Mode_DLUnified, NVSDK_NGX_DLSS_Roughness_Mode_Packed,
                                            NVSDK_NGX_DLSS_Depth_Type_Linear, width_, height_, out_width_, out_height_, quality};
      desc.InFeatureCreateFlags = flags | NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
      result = NGX_D3D12_CREATE_DLSSD_EXT(list, 1, 1, &feature_, parameters_, &desc);
    }
    if (!done("cannot be made", result)) return false;
  }
  // The motion is in parts of the picture's width and height.
  if (kind_ == kUpscaling) {
    NVSDK_NGX_D3D12_DLSS_Eval_Params desc = {};
    desc.Feature.pInColor = frame.color;
    desc.Feature.pInOutput = frame.output;
    desc.pInDepth = frame.depth;
    desc.pInMotionVectors = frame.motion;
    desc.InJitterOffsetX = frame.jitter[0];
    desc.InJitterOffsetY = frame.jitter[1];
    desc.InRenderSubrectDimensions = {width_, height_};
    desc.InReset = frame.reset;
    desc.InMVScaleX = float(width_);
    desc.InMVScaleY = float(height_);
    desc.InFrameTimeDeltaInMsec = frame.milliseconds;
    return done("fails", NGX_D3D12_EVALUATE_DLSS_EXT(list, feature_, parameters_, &desc));
  }
  if (kind_ == kReconstruction) {
    NVSDK_NGX_D3D12_DLSSD_Eval_Params desc = {};
    desc.pInDiffuseAlbedo = frame.paint;
    desc.pInSpecularAlbedo = black_.Get();
    desc.pInNormals = frame.normals;
    desc.pInColor = frame.color;
    desc.pInOutput = frame.output;
    desc.pInDepth = frame.depth;
    desc.pInMotionVectors = frame.motion;
    desc.InJitterOffsetX = frame.jitter[0];
    desc.InJitterOffsetY = frame.jitter[1];
    desc.InRenderSubrectDimensions = {width_, height_};
    desc.InReset = frame.reset;
    desc.InMVScaleX = float(width_);
    desc.InMVScaleY = float(height_);
    return done("fails", NGX_D3D12_EVALUATE_DLSSD_EXT(list, feature_, parameters_, &desc));
  }

  NVSDK_NGX_D3D12_DLSSG_Eval_Params pictures = {};
  pictures.pBackbuffer = frame.color;
  pictures.pDepth = frame.depth;
  pictures.pMVecs = frame.motion;
  pictures.pHudless = frame.without_interface;
  pictures.pOutputInterpFrame = frame.output;
  NVSDK_NGX_DLSSG_Opt_Eval_Params desc = {};
  // Row vectors; the camera looks along -z.
  const float up = 1 / std::tan(frame.field_of_view / 2), aspect = float(out_width_) / out_height_;
  const float n = frame.near_plane, f = frame.far_plane;
  const float clip_from_view[4][4] = {{up / aspect}, {0, up}, {0, 0, f / (n - f), -1}, {0, 0, n * f / (n - f), 0}};
  const float view_from_clip[4][4] = {{aspect / up}, {0, 1 / up}, {0, 0, 0, (n - f) / (n * f)}, {0, 0, -1, 1 / n}};
  float old_from_view[4][4], view_from_old[4][4] = {}, between[4][4];
  std::memcpy(old_from_view, frame.old_from_view, 64);
  for (int i = 0; i < 3; ++i) {  // it only turns and moves
    for (int k = 0; k < 3; ++k) {
      view_from_old[i][k] = old_from_view[k][i];
      view_from_old[3][i] -= old_from_view[3][k] * old_from_view[i][k];
    }
  }
  view_from_old[3][3] = 1;
  std::memcpy(desc.cameraViewToClip, clip_from_view, 64);
  std::memcpy(desc.clipToCameraView, view_from_clip, 64);
  for (int k = 0; k < 4; ++k) desc.clipToLensClip[k][k] = 1;
  Times(view_from_clip, old_from_view, between);
  Times(between, clip_from_view, desc.clipToPrevClip);
  Times(view_from_clip, view_from_old, between);
  Times(between, clip_from_view, desc.prevClipToClip);
  std::copy_n(frame.jitter, 2, desc.jitterOffset);
  desc.mvecScale[0] = desc.mvecScale[1] = 1;
  std::copy_n(frame.world_from_view, 3, desc.cameraRight);
  std::copy_n(frame.world_from_view + 4, 3, desc.cameraUp);
  for (int k = 0; k < 3; ++k) desc.cameraFwd[k] = -frame.world_from_view[8 + k];
  std::copy_n(frame.world_from_view + 12, 3, desc.cameraPos);
  desc.cameraNear = n;
  desc.cameraFar = f;
  desc.cameraFOV = frame.field_of_view;
  desc.cameraAspectRatio = aspect;
  desc.colorBuffersHDR = hdr_;
  desc.cameraMotionIncluded = true;
  desc.reset = frame.reset;
  desc.mvecsSubrectSize = desc.depthSubrectSize = {width_, height_};
  desc.backbufferSubrectSize = desc.outputInterpSubrectSize = {out_width_, out_height_};
  if (frame.without_interface) desc.hudLessSubrectSize = {out_width_, out_height_};
  return done("fails", NGX_D3D12_EVALUATE_DLSSG(list, feature_, parameters_, &pictures, &desc));
}

namespace {

struct Reflex {
  decltype(&NvAPI_D3D_SetSleepMode) set = nullptr;
  decltype(&NvAPI_D3D_Sleep) sleep = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  int on = -1;  // as last set; -1: not yet
} reflex;

}  // namespace

bool NativeReflexThere(ID3D12Device* device) {
  const HMODULE module = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!module) return false;
  const auto ask = reinterpret_cast<void* (*)(unsigned)>(GetProcAddress(module, "nvapi_QueryInterface"));
  if (!ask) return false;
  // The numbers are in thirdparty/ngx/nvapi/nvapi_interface.h.
  const auto start = reinterpret_cast<decltype(&NvAPI_Initialize)>(ask(0x0150e828));
  if (!start || start() != NVAPI_OK) return false;
  reflex.set = reinterpret_cast<decltype(reflex.set)>(ask(0xac1ca9e0));
  reflex.sleep = reinterpret_cast<decltype(reflex.sleep)>(ask(0x852cd1d2));
  reflex.device = device;
  return reflex.set && reflex.sleep;
}

void NativeReflexSleep(bool on) {
  if (int(on) != reflex.on) {
    NV_SET_SLEEP_MODE_PARAMS mode = {};
    mode.version = NV_SET_SLEEP_MODE_PARAMS_VER;
    mode.bLowLatencyMode = on;
    const auto result = reflex.set(reflex.device.Get(), &mode);
    REXLOG_INFO("NativeNgx: Reflex {}, answer {}", on ? "on" : "off", int(result));
    reflex.on = on;
  }
  if (on) reflex.sleep(reflex.device.Get());
}

#else

struct NVSDK_NGX_Handle {};
struct NVSDK_NGX_Parameter {};
NativeNgx* NativeNgx::Make(ID3D12Device*, Kind, UINT, UINT, UINT, UINT, DXGI_FORMAT, bool) { return nullptr; }
NativeNgx::~NativeNgx() = default;
bool NativeNgx::Dispatch(ID3D12GraphicsCommandList*, const Frame&) { return false; }
bool NativeReflexThere(ID3D12Device*) { return false; }
void NativeReflexSleep(bool) {}

#endif

#endif
