#ifdef _WIN32

#include "native_upscaler.h"

#include <windows.h>

#include <algorithm>

#include <rex/logging.h>

#include "../../thirdparty/fidelityfx/api/include/dx12/ffx_api_dx12.h"
#include "../../thirdparty/fidelityfx/upscalers/include/ffx_upscale.h"

namespace {

struct Library {
  PfnFfxCreateContext create = nullptr;
  PfnFfxDestroyContext destroy = nullptr;
  PfnFfxQuery query = nullptr;
  PfnFfxDispatch dispatch = nullptr;

  Library() {
    // Only from the program's folder, and what it needs from Windows'.
    const HMODULE module = LoadLibraryExW(L"amd_fidelityfx_loader_dx12.dll", nullptr,
                                          LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return;
    create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(module, "ffxCreateContext"));
    destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(module, "ffxDestroyContext"));
    query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(module, "ffxQuery"));
    dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(module, "ffxDispatch"));
  }
  explicit operator bool() const { return create && destroy && query && dispatch; }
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
  if (!Ffx()) {
    REXLOG_WARN("NativeUpscaler: no FSR, amd_fidelityfx_loader_dx12.dll is not beside the program");
    return false;
  }
  ffxCreateBackendDX12Desc backend = {};
  backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
  backend.device = device;
  ffxCreateContextDescUpscale desc = {};
  desc.header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &backend.header};
  desc.flags = FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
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
  if (context_) Ffx().destroy(&context_, nullptr);
  context_ = nullptr;
}

void NativeUpscaler::NextJitter(float jitter[2]) {
  jitter_[0] = jitter_[1] = 0;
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

#endif
