#ifdef _WIN32

#include "native_upscaler.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include <rex/logging.h>
#include <rex/ui/d3d12/d3d12_hdr.h>

#include "../../thirdparty/fidelityfx/api/include/dx12/ffx_api_dx12.h"
#include "../../thirdparty/fidelityfx/denoisers/include/ffx_denoiser.h"
#include "../../thirdparty/fidelityfx/framegeneration/include/ffx_framegeneration.h"
#include "../../thirdparty/fidelityfx/radiancecache/include/ffx_radiancecache.h"
#include "../../thirdparty/fidelityfx/upscalers/include/ffx_upscale.h"

namespace {

struct Library {
  PfnFfxCreateContext create = nullptr;
  PfnFfxDestroyContext destroy = nullptr;
  PfnFfxQuery query = nullptr;
  PfnFfxDispatch dispatch = nullptr;
  PfnFfxConfigure configure = nullptr;

  Library() {
    // Only from the program's folder, and what it needs from Windows'.
    const HMODULE module = LoadLibraryExW(L"amd_fidelityfx_loader_dx12.dll", nullptr,
                                          LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return;
    create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(module, "ffxCreateContext"));
    destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(module, "ffxDestroyContext"));
    query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(module, "ffxQuery"));
    dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(module, "ffxDispatch"));
    configure = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(module, "ffxConfigure"));
  }
  explicit operator bool() const { return create && destroy && query && dispatch && configure; }
};
const Library& Ffx() {
  static const Library library;
  return library;
}

void Message(uint32_t type, const wchar_t* text) {
  std::string plain;
  for (; *text; ++text) plain += *text < 128 ? char(*text) : '?';
  if (type == FFX_API_MESSAGE_TYPE_ERROR) REXLOG_ERROR("NativeUpscaler: {}", plain);
  else REXLOG_WARN("NativeUpscaler: {}", plain);
}

}  // namespace

bool NativeUpscaler::Initialize(ID3D12Device* device, UINT width, UINT height, UINT out_width, UINT out_height) {
  Release();
  if (nvidia_networks) ngx_ = NativeNgx::Make(device, NativeNgx::kUpscaling, width, height, out_width, out_height, DXGI_FORMAT_UNKNOWN, rex::ui::d3d12::Hdr());
  if (ngx_) {
    phase_ = 0;
    phases_ = int(std::ceil(8.0f * out_width / width * out_height / height));
    return true;
  }
  if (!Ffx()) {
    REXLOG_WARN("NativeUpscaler: no FSR, amd_fidelityfx_loader_dx12.dll is not beside the program");
    return false;
  }
  ffxCreateBackendDX12Desc backend = {};
  backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
  backend.device = device;
  ffxCreateContextDescUpscale desc = {};
  desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &backend.header};
  desc.flags = FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE | (rex::ui::d3d12::Hdr() ? FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE : 0);
  desc.maxRenderSize = {width, height};
  desc.maxUpscaleSize = {out_width, out_height};
  desc.fpMessage = Message;
  if (const auto result = Ffx().create(&context_, &desc.header, nullptr); result != FFX_API_RETURN_OK) {
    REXLOG_WARN("NativeUpscaler: no FSR, error {}", uint32_t(result));
    context_ = nullptr;
    return false;
  }
  width_ = width;
  height_ = height;
  out_width_ = out_width;
  out_height_ = out_height;
  phase_ = 0;
  phases_ = 8;
  int32_t phases = 0;
  ffxQueryDescUpscaleGetJitterPhaseCount count = {};
  count.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT;
  count.renderWidth = width;
  count.displayWidth = out_width;
  count.pOutPhaseCount = &phases;
  if (Ffx().query(&context_, &count.header) == FFX_API_RETURN_OK && phases > 0) phases_ = phases;
  ffxQueryGetProviderVersion version = {};
  version.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
  const bool known = Ffx().query(&context_, &version.header) == FFX_API_RETURN_OK && version.versionName;
  REXLOG_INFO("NativeUpscaler: FSR {}, {}x{} to {}x{}, {} jitter phases", known ? version.versionName : "(unknown)", width,
              height, out_width, out_height, phases_);
  return true;
}

void NativeUpscaler::Release() {
  delete std::exchange(ngx_, nullptr);
  if (context_) Ffx().destroy(&context_, nullptr);
  context_ = nullptr;
}

void NativeUpscaler::NextJitter(float jitter[2]) {
  jitter_[0] = jitter_[1] = 0;
  if (ngx_) {
    const int index = phase_++ % phases_ + 1;
    for (int k = 0; k < 2; ++k) {  // Halton's points
      float part = 1;
      jitter_[k] = -0.5f;
      for (int i = index; i; i /= k + 2) jitter_[k] += (part /= k + 2) * (i % (k + 2));
    }
  }
  if (context_) {
    ffxQueryDescUpscaleGetJitterOffset offset = {};
    offset.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTEROFFSET;
    offset.index = phase_++ % phases_;
    offset.phaseCount = phases_;
    offset.pOutX = &jitter_[0];
    offset.pOutY = &jitter_[1];
    if (Ffx().query(&context_, &offset.header) != FFX_API_RETURN_OK) jitter_[0] = jitter_[1] = 0;
  }
  std::copy_n(jitter_, 2, jitter);
}

bool NativeUpscaler::Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame) {
  if (ngx_) {
    NativeNgx::Frame what = {frame.color, frame.depth, frame.motion, frame.output};
    std::copy_n(jitter_, 2, what.jitter);
    what.milliseconds = frame.milliseconds;
    what.reset = frame.reset;
    return ngx_->Dispatch(list, what);
  }
  if (!context_) return false;
  ffxDispatchDescUpscale desc = {};
  desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
  desc.commandList = list;
  desc.color = ffxApiGetResourceDX12(frame.color, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
  desc.depth = ffxApiGetResourceDX12(frame.depth, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
  desc.motionVectors = ffxApiGetResourceDX12(frame.motion, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
  desc.output = ffxApiGetResourceDX12(frame.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
  desc.jitterOffset = {jitter_[0], jitter_[1]};
  desc.motionVectorScale = {float(width_), float(height_)};
  desc.renderSize = {width_, height_};
  desc.upscaleSize = {out_width_, out_height_};
  desc.enableSharpening = frame.sharpness > 0;
  desc.sharpness = frame.sharpness;
  desc.frameTimeDelta = frame.milliseconds;
  desc.preExposure = 1;
  desc.reset = frame.reset;
  desc.cameraNear = frame.near_plane;
  desc.cameraFar = frame.far_plane;
  desc.cameraFovAngleVertical = frame.field_of_view;
  desc.viewSpaceToMetersFactor = 1;
  desc.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
  const auto result = Ffx().dispatch(&context_, &desc.header);
  if (result != FFX_API_RETURN_OK) REXLOG_ERROR("NativeUpscaler: dispatch failed, error {}", uint32_t(result));
  return result == FFX_API_RETURN_OK;
}

bool NativeCache::Initialize(ID3D12Device* device, UINT most_questions, UINT most_lessons) {
  Release();
  if (!Ffx()) {
    REXLOG_WARN("NativeCache: no Radiance Caching, amd_fidelityfx_loader_dx12.dll is not beside the program");
    return false;
  }
  ffxCreateBackendDX12Desc backend = {};
  backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
  backend.device = device;
  ffxCreateContextDescRadianceCache desc = {};
  desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_RADIANCECACHE, &backend.header};
  desc.version = FFX_RADIANCECACHE_VERSION;
  desc.maxInferenceSampleCount = most_questions;
  desc.maxTrainingSampleCount = most_lessons;
  if (const auto result = Ffx().create(&context_, &desc.header, nullptr); result != FFX_API_RETURN_OK) {
    REXLOG_WARN("NativeCache: no Radiance Caching, error {}", uint32_t(result));
    context_ = nullptr;
    return false;
  }
  REXLOG_INFO("NativeCache: FSR Radiance Caching, up to {} questions and {} lessons a frame", most_questions, most_lessons);
  return true;
}

void NativeCache::Release() {
  if (context_) Ffx().destroy(&context_, nullptr);
  context_ = nullptr;
}

bool NativeCache::Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame) {
  if (!context_) return false;
  auto buffer = [](ID3D12Resource* resource, uint32_t stride) {
    FfxApiResource made = ffxApiGetResourceDX12(resource, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    made.description.stride = stride;  // ffxApiGetResourceDX12 says 1, and the library reads nonsense then
    return made;
  };
  ffxDispatchDescRadianceCache desc = {};
  desc.header.type = FFX_API_DISPATCH_DESC_TYPE_RADIANCECACHE;
  desc.commandList = list;
  desc.predictionInputs = buffer(frame.questions, 44);
  desc.predictionOutputs = buffer(frame.answers, 12);
  desc.trainInputs = buffer(frame.lessons, 44);
  desc.trainTargets = buffer(frame.targets, 12);
  desc.sampleCounters = buffer(frame.counts, 4);
  desc.flags = frame.learn ? FFX_RADIANCE_CACHE_DISPATCH_TRAINING | FFX_RADIANCE_CACHE_CLEAR_ALL_COUNTERS : FFX_RADIANCE_CACHE_DISPATCH_INFERENCE;
  if (frame.forget) desc.flags |= FFX_RADIANCE_CACHE_RESET;
  // Measured with a function of place and direction: a tenth of the default's error after 150 frames.
  desc.flags |= FFX_RADIANCE_CACHE_OVERRIDE_LEARNING_RATE | FFX_RADIANCE_CACHE_OVERRIDE_WEIGHT_SMOOTHING;
  desc.overrides.learningRate = 0.01f;
  desc.overrides.weightSmoothing = 0.95f;
  const auto result = Ffx().dispatch(&context_, &desc.header);
  if (result != FFX_API_RETURN_OK) REXLOG_ERROR("NativeCache: dispatch failed, error {}", uint32_t(result));
  return result == FFX_API_RETURN_OK;
}

bool NativeGenerator::Initialize(ID3D12Device* device, UINT width, UINT height, UINT out_width, UINT out_height,
                                 DXGI_FORMAT format, bool hdr) {
  Release();
  if (nvidia_networks) ngx_ = NativeNgx::Make(device, NativeNgx::kGeneration, width, height, out_width, out_height, format, hdr);
  if (ngx_) return true;
  if (!Ffx()) {
    REXLOG_WARN("NativeGenerator: no frame generation, amd_fidelityfx_loader_dx12.dll is not beside the program");
    return false;
  }
  ffxCreateContextDescFrameGenerationVersion version = {};
  version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
  version.version = FFX_FRAMEGENERATION_VERSION;
  ffxCreateBackendDX12Desc backend = {};
  backend.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, &version.header};
  backend.device = device;
  ffxCreateContextDescFrameGeneration desc = {};
  desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, &backend.header};
  desc.flags = hdr ? FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE : 0;
  desc.displaySize = {out_width, out_height};
  desc.maxRenderSize = {width, height};
  desc.backBufferFormat = ffxApiGetSurfaceFormatDX12(format);
  if (const auto result = Ffx().create(&context_, &desc.header, nullptr); result != FFX_API_RETURN_OK) {
    REXLOG_WARN("NativeGenerator: no frame generation, error {}", uint32_t(result));
    context_ = nullptr;
    return false;
  }
  width_ = width;
  height_ = height;
  out_width_ = out_width;
  out_height_ = out_height;
  hdr_ = hdr;
  ffxQueryGetProviderVersion provider = {};
  provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
  const bool known = Ffx().query(&context_, &provider.header) == FFX_API_RETURN_OK && provider.versionName;
  REXLOG_INFO("NativeGenerator: FSR Frame Generation {}, {}x{} for {}x{}", known ? provider.versionName : "(unknown)", width,
              height, out_width, out_height);
  return true;
}

void NativeGenerator::Release() {
  delete std::exchange(ngx_, nullptr);
  if (context_) Ffx().destroy(&context_, nullptr);
  context_ = nullptr;
}

bool NativeGenerator::Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame) {
  if (ngx_) {
    NativeNgx::Frame what = {frame.picture, frame.depth, frame.motion, frame.output, frame.without_interface};
    std::copy_n(frame.jitter, 2, what.jitter);
    what.near_plane = frame.near_plane;
    what.far_plane = frame.far_plane;
    what.field_of_view = frame.field_of_view;
    what.world_from_view = frame.world_from_view;
    what.old_from_view = frame.old_from_view;
    what.reset = frame.reset;
    return ngx_->Dispatch(list, what);
  }
  if (!context_) return false;
  ++number_;
  auto done = [](const char* what, ffxReturnCode_t result) {
    if (result != FFX_API_RETURN_OK) REXLOG_ERROR("NativeGenerator: {} failed, error {}", what, uint32_t(result));
    return result == FFX_API_RETURN_OK;
  };
  const FfxApiRect2D all = {0, 0, int32_t(out_width_), int32_t(out_height_)};
  ffxConfigureDescFrameGeneration setup = {};
  setup.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
  setup.frameGenerationEnabled = true;
  setup.flags = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY;
  setup.generationRect = all;
  setup.frameID = number_;
  // What differs from this picture is the interface, which stays where it is.
  if (frame.without_interface) setup.HUDLessColor = ffxApiGetResourceDX12(frame.without_interface, FFX_API_RESOURCE_STATE_COMPUTE_READ);
  if (!done("setup", Ffx().configure(&context_, &setup.header))) return false;

  ffxDispatchDescFrameGenerationPrepareV2 scene = {};
  scene.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
  scene.frameID = number_;
  scene.commandList = list;
  scene.renderSize = {width_, height_};
  scene.jitterOffset = {frame.jitter[0], frame.jitter[1]};
  scene.motionVectorScale = {float(width_), float(height_)};
  scene.frameTimeDelta = frame.milliseconds;
  scene.reset = frame.reset;
  scene.cameraNear = frame.near_plane;
  scene.cameraFar = frame.far_plane;
  scene.cameraFovAngleVertical = frame.field_of_view;
  scene.viewSpaceToMetersFactor = 1;
  scene.depth = ffxApiGetResourceDX12(frame.depth, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
  scene.motionVectors = ffxApiGetResourceDX12(frame.motion, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
  std::copy_n(frame.world_from_view, 3, scene.cameraRight);
  std::copy_n(frame.world_from_view + 4, 3, scene.cameraUp);
  for (int k = 0; k < 3; ++k) scene.cameraForward[k] = -frame.world_from_view[8 + k];
  std::copy_n(frame.world_from_view + 12, 3, scene.cameraPosition);
  if (!done("the scene", Ffx().dispatch(&context_, &scene.header))) return false;

  ffxDispatchDescFrameGeneration desc = {};
  desc.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION;
  desc.commandList = list;
  desc.presentColor = ffxApiGetResourceDX12(frame.picture, FFX_API_RESOURCE_STATE_COMPUTE_READ);
  desc.outputs[0] = ffxApiGetResourceDX12(frame.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
  desc.numGeneratedFrames = 1;
  desc.reset = frame.reset;
  desc.backbufferTransferFunction = hdr_ ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SCRGB : FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
  desc.minMaxLuminance[1] = hdr_ ? 1000.0f : 200.0f;
  desc.generationRect = all;
  desc.frameID = number_;
  return done("the picture", Ffx().dispatch(&context_, &desc.header));
}

bool NativeDenoiser::Initialize(ID3D12Device* device, UINT width, UINT height) {
  Release();
  if (nvidia_networks) ngx_ = NativeNgx::Make(device, NativeNgx::kReconstruction, width, height, width, height, DXGI_FORMAT_UNKNOWN, true);
  if (ngx_) return true;
  if (!Ffx()) {
    REXLOG_WARN("NativeDenoiser: no Ray Regeneration, amd_fidelityfx_loader_dx12.dll is not beside the program");
    return false;
  }
  ffxConfigureDescGlobalDebug debug = {};
  debug.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG;
  debug.effectId = FFX_API_EFFECT_ID_DENOISER;
  debug.fpMessage = Message;
  debug.debugLevel = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_WARNINGS;
  Ffx().configure(nullptr, &debug.header);
  ffxCreateBackendDX12Desc backend = {};
  backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
  backend.device = device;
  ffxCreateContextDescDenoiser desc = {};
  desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER, &backend.header};
  desc.version = FFX_DENOISER_VERSION;
  desc.maxRenderSize = {width, height};
  desc.signalFlags = FFX_DENOISER_SIGNAL_INDIRECT_DIFFUSE;
  if (const auto result = Ffx().create(&context_, &desc.header, nullptr); result != FFX_API_RETURN_OK) {
    REXLOG_WARN("NativeDenoiser: no Ray Regeneration, error {}", uint32_t(result));
    context_ = nullptr;
    return false;
  }
  // By default it is steadier, but darker and further from the light of thousands of rays; Remember() in
  // shaders/native_light.hlsl keeps it steady.
  // Its own threshold for what comes into sight is too narrow for pixels that are others in each frame: with the camera going
  // sideways it took a pillar in Flynn's cabin for new again and again, and that grew to twice its brightness.
  const std::pair<uint64_t, float> settings[] = {{FFX_API_CONFIGURE_DENOISER_KEY_STABILITY_BIAS, 0.0f}, {FFX_API_CONFIGURE_DENOISER_KEY_DISOCCLUSION_THRESHOLD, 0.03f}};
  for (const auto& [key, value] : settings) {
    ffxConfigureDescDenoiserKeyValue setting = {};
    setting.header.type = FFX_API_CONFIGURE_DESC_TYPE_DENOISER_KEYVALUE;
    setting.key = key;
    setting.count = 1;
    setting.data = &value;
    if (Ffx().configure(&context_, &setting.header) != FFX_API_RETURN_OK) REXLOG_WARN("NativeDenoiser: setting {} refused", key);
  }
  width_ = width;
  height_ = height;
  ffxQueryGetProviderVersion version = {};
  version.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
  const bool known = Ffx().query(&context_, &version.header) == FFX_API_RETURN_OK && version.versionName;
  REXLOG_INFO("NativeDenoiser: FSR Ray Regeneration {}, {}x{}", known ? version.versionName : "(unknown)", width, height);
  return true;
}

void NativeDenoiser::Release() {
  delete std::exchange(ngx_, nullptr);
  if (context_) Ffx().destroy(&context_, nullptr);
  context_ = nullptr;
}

bool NativeDenoiser::Dispatch(ID3D12GraphicsCommandList* list, const Frame& frame) {
  if (ngx_) {
    NativeNgx::Frame what = {frame.light, frame.depth, frame.motion, frame.output, nullptr, frame.normals, frame.paint};
    std::copy_n(frame.jitter, 2, what.jitter);
    what.reset = frame.reset;
    return ngx_->Dispatch(list, what);
  }
  if (!context_) return false;
  auto read = [](ID3D12Resource* resource) { return ffxApiGetResourceDX12(resource, FFX_API_RESOURCE_STATE_COMPUTE_READ); };
  ffxDispatchDescDenoiserIndirectDiffuse light = {};
  light.header.type = FFX_API_DISPATCH_DESC_TYPE_DENOISER_INDIRECT_DIFFUSE;
  light.signal.input = read(frame.light);
  light.signal.output = ffxApiGetResourceDX12(frame.output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
  ffxDispatchDescDenoiser desc = {};
  desc.header = {FFX_API_DISPATCH_DESC_TYPE_DENOISER, &light.header};
  desc.commandList = list;
  desc.linearDepth = read(frame.depth);
  desc.motionVectors = read(frame.motion);
  desc.normals = read(frame.normals);
  desc.diffuseAlbedo = read(frame.paint);
  desc.motionVectorScale = {1, 1, 1};
  desc.jitterOffsets = {frame.jitter[0], frame.jitter[1]};
  desc.cameraPositionDelta = {frame.moved[0], frame.moved[1], frame.moved[2]};
  static_assert(sizeof(desc.view) == 64);
  std::memcpy(&desc.view, frame.view_from_world, 64);
  std::memcpy(&desc.projection, frame.projection, 64);
  desc.linearDepthBounds = {0, frame.farthest};
  desc.renderSize = {width_, height_};
  desc.frameIndex = frame.number;
  desc.flags = frame.reset ? FFX_DENOISER_DISPATCH_RESET : 0;
  const auto result = Ffx().dispatch(&context_, &desc.header);
  if (result != FFX_API_RETURN_OK) REXLOG_ERROR("NativeDenoiser: dispatch failed, error {}", uint32_t(result));
  return result == FFX_API_RETURN_OK;
}

#endif
