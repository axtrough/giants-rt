#include "native_shadows.h"

#ifdef _WIN32

#include <DirectXPackedVector.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include <rex/logging.h>
#include <rex/cvar.h>
#include <rex/system/kernel_state.h>

#include "shaders/native_light_cs.h"

REXCVAR_DEFINE_INT32(native_renderer_mirrors, 4, "Graphics",
                     "How many rays the native renderer traces for each pixel that mirrors, 0 to 16; 0: nothing mirrors")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_INT32(native_renderer_rays, 1, "Graphics",
                     "Rays of light in the native renderer for each pixel that is traced, a quarter of them in each frame")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(native_renderer_shadow_softness, 1, "Graphics",
                      "How wide the sun is in the native renderer: the wider, the softer the shadows' edges")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace {

using native_capture::CapturedDraw;

constexpr UINT kMostLamps = UINT(LampSlots::kMost), kMostLessons = 8192;  // as in the shader
// Of the box around the camera the cache knows, in the game's units, and how many frames it learns before it is asked.
constexpr UINT kCells = 1 << 18;  // as in shaders/native_light.hlsl, 64 bytes each
constexpr float kCacheSize = 400;
constexpr uint32_t kCacheYouth = 90;
constexpr UINT kLevelMask = 1, kMovingMask = 2, kSpriteMask = 4;
constexpr float kSunRadius = 0.01f;              // twice the real sun's: the game's is a low, big one

uint32_t Load32(const uint8_t* big_endian) {
  uint32_t v;
  std::memcpy(&v, big_endian, 4);
  return _byteswap_ulong(v);
}

uint64_t Mix(uint64_t hash, uint64_t word) { return (hash ^ word) * 1099511628211ull; }

// Samples of the data, to notice when it changes.
uint64_t Content(const uint8_t* data, size_t bytes) {
  uint64_t hash = 14695981039346656037ull;
  for (size_t i = 0; i < 64 && bytes >= 8; ++i) {
    uint64_t word;
    std::memcpy(&word, data + (bytes - 8) / 64 * i, 8);
    hash = Mix(hash, word);
  }
  return hash;
}

const native_capture::VertexElement* Element(const CapturedDraw& draw, uint8_t usage, uint8_t type, uint8_t index = 0) {
  for (const auto& element : draw.format.elements) {
    if (element.usage == usage && element.usage_index == index && element.type == type) return &element;
  }
  return nullptr;
}

// The draw's triangles, those with vertices that don't exist made empty: the GPU doesn't check them.
std::vector<uint16_t> Triangles(const CapturedDraw& draw) {
  const size_t first = std::min<size_t>(draw.first_index, draw.index_data.size());
  const size_t count = std::min<size_t>(draw.index_count, draw.index_data.size() - first) / 3 * 3;
  std::vector<uint16_t> indices(draw.index_data.begin() + first, draw.index_data.begin() + first + count);
  for (size_t i = 0; i < count; i += 3) {
    if (std::max({indices[i], indices[i + 1], indices[i + 2]}) >= draw.vertex_count) {
      indices[i] = indices[i + 1] = indices[i + 2] = 0;
    }
  }
  return indices;
}

constexpr uint32_t kTriangleBytes = 128 << 20;  // eight million: a level has some hundred thousand

// Six floats per triangle: the texture coordinates of its corners.
std::vector<float> Coordinates(const CapturedDraw& draw, const std::vector<uint16_t>& indices) {
  std::vector<float> out(indices.size() * 2);
  const auto* element = Element(draw, 5, 0x2A);
  if (!element) return out;
  const size_t offset = draw.format.Offset(*element, draw.vertex_count), stride = draw.format.Stride(*element);
  for (size_t i = 0; i < indices.size(); ++i) {
    const size_t at = offset + indices[i] * stride;
    if (at + 4 > draw.vertex_data.size()) continue;
    const uint32_t halves = Load32(&draw.vertex_data[at]);
    out[i * 2] = DirectX::PackedVector::XMConvertHalfToFloat(uint16_t(halves >> 16));
    out[i * 2 + 1] = DirectX::PackedVector::XMConvertHalfToFloat(uint16_t(halves));
  }
  return out;
}

// What rays need to know of each triangle, as Caster::triangles in shaders/native_light.hlsl: the texture
// coordinates of its corners, two halves each; its normal, folded onto a square of two signed bytes, and
// the alpha of its corners in 5 bits each. xyz: the positions, null: no normals. fades: the alpha counts.
std::vector<uint32_t> Surfaces(const CapturedDraw& draw, const std::vector<uint16_t>& indices, const float* xyz,
                               bool fades, bool second = false) {
  std::vector<uint32_t> out(indices.size() / 3 * 4);
  const auto* element = Element(draw, 5, 0x2A, second);
  const size_t offset = element ? draw.format.Offset(*element, draw.vertex_count) : 0,
               stride = element ? draw.format.Stride(*element) : 0;
  const auto* color = fades ? Element(draw, 4, 5) : nullptr;
  const size_t color_offset = color ? draw.format.Offset(*color, draw.vertex_count) : 0,
               color_stride = color ? draw.format.Stride(*color) : 0;
  for (size_t i = 0; i < indices.size() / 3; ++i) {
    for (int corner = 0; corner < 3; ++corner) {
      const size_t at = color_offset + indices[i * 3 + corner] * color_stride;
      const uint32_t alpha = color && at < draw.vertex_data.size() ? draw.vertex_data[at] >> 3 : 31;
      out[i * 4 + 3] |= alpha << (16 + 5 * corner);
    }
    for (int corner = 0; element && corner < 3; ++corner) {
      const size_t at = offset + indices[i * 3 + corner] * stride;
      if (at + 4 <= draw.vertex_data.size()) out[i * 4 + corner] = _rotl(Load32(&draw.vertex_data[at]), 16);
    }
    if (!xyz) continue;
    const float *a = xyz + indices[i * 3] * 3, *b = xyz + indices[i * 3 + 1] * 3, *c = xyz + indices[i * 3 + 2] * 3;
    float n[3], length = 0;
    for (int k = 0; k < 3; ++k) {
      const int l = (k + 1) % 3, m = (k + 2) % 3;
      n[k] = (b[l] - a[l]) * (c[m] - a[m]) - (b[m] - a[m]) * (c[l] - a[l]);
      length += std::fabs(n[k]);
    }
    if (!(length > 0)) continue;
    float flat[2] = {n[0] / length, n[1] / length};
    if (n[2] < 0) {
      const float x = flat[0], y = flat[1];
      flat[0] = std::copysign(1 - std::fabs(y), x);
      flat[1] = std::copysign(1 - std::fabs(x), y);
    }
    for (int k = 0; k < 2; ++k) out[i * 4 + 3] |= (int(std::lround(flat[k] * 127)) & 255) << (8 * k);
  }
  return out;
}

bool Usable(const CapturedDraw& draw) {
  // shortcut: triangle strips cast no shadow, none of the captured frames has any.
  return draw.primitive_type == 3 && draw.index_count >= 3 && !draw.index_data.empty() && draw.vertex_count;
}

// Not of size zero, as things are at first that the game lets pop up: rays are turned into the space of what they may meet,
// and out of a flat one there is no way back. What the graphics card then does is not defined.
bool Solid(const float m[16]) {
  const float volume = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
  return std::fabs(volume) > 1e-9f && std::all_of(m, m + 16, [](float one) { return std::isfinite(one); });
}

D3D12_RAYTRACING_GEOMETRY_DESC Geometry(UINT vertices, UINT indices, bool cut_out) {
  D3D12_RAYTRACING_GEOMETRY_DESC geometry = {};
  geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
  geometry.Flags = cut_out ? D3D12_RAYTRACING_GEOMETRY_FLAG_NONE : D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
  geometry.Triangles.VertexBuffer.StrideInBytes = 12;
  geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
  geometry.Triangles.VertexCount = vertices;
  geometry.Triangles.IndexFormat = DXGI_FORMAT_R16_UINT;
  geometry.Triangles.IndexCount = indices;
  return geometry;
}

D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS Inputs(
    const D3D12_RAYTRACING_GEOMETRY_DESC* geometry, size_t count,
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags) {
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
  inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
  inputs.Flags = flags;
  inputs.NumDescs = UINT(count);
  inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
  inputs.pGeometryDescs = geometry;
  return inputs;
}

constexpr float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

std::array<float, 16> Product(const float a[16], const float b[16]) {
  std::array<float, 16> out = {};
  for (int i = 0; i < 16; ++i) {
    for (int k = 0; k < 4; ++k) out[i] += a[i / 4 * 4 + k] * b[k * 4 + i % 4];
  }
  return out;
}

}  // namespace

float RepeatSize(const CapturedDraw& draw) {
  const auto* position = Element(draw, 0, 2);
  if (!position || !Usable(draw)) return 0;
  const std::vector<uint16_t> indices = Triangles(draw);
  const std::vector<float> uv = Coordinates(draw, indices);
  const size_t offset = draw.format.Offset(*position, draw.vertex_count), stride = draw.format.Stride(*position);
  if (offset + (draw.vertex_count - 1) * stride + 12 > draw.vertex_data.size()) return 0;
  float low[2] = {1e9f, 1e9f}, high[2] = {-1e9f, -1e9f}, surface = 0, texture = 0;
  for (size_t i = 0; i < uv.size(); ++i) {
    low[i % 2] = std::min(low[i % 2], uv[i]);
    high[i % 2] = std::max(high[i % 2], uv[i]);
  }
  if (std::max(high[0] - low[0], high[1] - low[1]) < 1.5f) return 0;
  for (size_t i = 0; i + 2 < indices.size(); i += 3) {
    float p[3][3];
    for (int corner = 0; corner < 3; ++corner) {
      for (int k = 0; k < 3; ++k) {
        const uint32_t word = Load32(&draw.vertex_data[offset + indices[i + corner] * stride + 4 * k]);
        std::memcpy(&p[corner][k], &word, 4);
      }
    }
    float squares = 0;
    for (int k = 0; k < 3; ++k) {
      const int l = (k + 1) % 3;
      const float area = (p[1][k] - p[0][k]) * (p[2][l] - p[0][l]) - (p[1][l] - p[0][l]) * (p[2][k] - p[0][k]);
      squares += area * area;
    }
    const float* t = &uv[i * 2];
    surface += std::sqrt(squares);
    texture += std::fabs((t[2] - t[0]) * (t[5] - t[1]) - (t[3] - t[1]) * (t[4] - t[0]));
  }
  return texture > 0 ? std::sqrt(surface / texture) : 0;
}

#define CHECK(call)                                                                      \
  if (const HRESULT hr = (call); FAILED(hr)) {                                           \
    REXLOG_ERROR("NativeShadows: line {} failed: {:08X}", __LINE__, uint32_t(hr));        \
    return false;                                                                        \
  }

NativeShadows::ComPtr<ID3D12Resource> NativeShadows::Create(UINT64 size, D3D12_HEAP_TYPE heap,
                                                            D3D12_RESOURCE_STATES state,
                                                            D3D12_RESOURCE_FLAGS flags) {
  D3D12_HEAP_PROPERTIES properties = {heap};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = size;
  desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = flags;
  ComPtr<ID3D12Resource> buffer;
  if (const HRESULT hr = device_->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state,
                                                          nullptr, IID_PPV_ARGS(&buffer));
      FAILED(hr)) {
    REXLOG_ERROR("NativeShadows: no buffer of {} bytes: {:08X}", size, uint32_t(hr));
  }
  return buffer;
}

bool NativeShadows::Fit(Buffer& buffer, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state) {
  if (size <= buffer.size) return true;
  if (buffer.resource) retired_[turn_].push_back(std::move(buffer.resource));
  buffer = {};
  size = (size * 3 / 2 + 65535) & ~UINT64(65535);
  buffer.resource = Create(size, heap, state,
                           heap == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
                                                           : D3D12_RESOURCE_FLAG_NONE);
  if (!buffer.resource) return false;
  if (heap == D3D12_HEAP_TYPE_UPLOAD) CHECK(buffer.resource->Map(0, nullptr, &buffer.mapped));
  buffer.size = size;
  return true;
}

void NativeShadows::Retire(Mesh& mesh) {
  Return(unused_, mesh.triangles, mesh.triangle_bytes);
  Retire(uploads_, mesh.data);
  Retire(structures_, mesh.structure);
}

D3D12_GPU_VIRTUAL_ADDRESS NativeShadows::Put(Buffer (&buffers)[2], const void* data, size_t bytes) {
  Buffer& buffer = buffers[turn_];
  if (!Fit(buffer, std::max<UINT64>(bytes, 256), D3D12_HEAP_TYPE_UPLOAD)) return 0;
  if (bytes) std::memcpy(buffer.mapped, data, bytes);
  return buffer.resource->GetGPUVirtualAddress();
}

bool NativeShadows::Initialize(ID3D12Device* device, ID3D12DescriptorHeap* heap, UINT first_slot,
                               ID3D12Resource* depth, UINT width, UINT height) {
  D3D12_FEATURE_DATA_D3D12_OPTIONS5 options = {};
  device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options));
  if (options.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) {
    REXLOG_WARN("NativeShadows: no shadows, the GPU has no ray queries");
    return false;
  }
  CHECK(device->QueryInterface(IID_PPV_ARGS(&device_)));
  heap_ = heap;
  first_slot_ = first_slot;

  D3D12_DESCRIPTOR_RANGE ranges[3] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4096, 0, 1},
                                      {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kPictures, 0, 2},
                                      {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 9, 0, 0}};
  D3D12_ROOT_PARAMETER parameters[12 + kCacheBuffers] = {};
  for (UINT i = 0; i < 1 + kCacheBuffers; ++i) {
    parameters[11 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[11 + i].Descriptor = {i, 3};
  }
  parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
  parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[1].Constants = {1, 0, 5};
  for (UINT i = 0; i < 6; ++i) {
    parameters[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[2 + i].Descriptor = {i, 0};
  }
  for (UINT i = 0; i < 3; ++i) {
    parameters[8 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[8 + i].DescriptorTable = {1, &ranges[i]};
  }
  const D3D12_ROOT_SIGNATURE_DESC root_desc = {12 + kCacheBuffers, parameters};
  ComPtr<ID3DBlob> blob, errors;
  CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors));
  CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                    IID_PPV_ARGS(&root_signature_)));
  D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline = {};
  pipeline.pRootSignature = root_signature_.Get();
  for (const D3D12_SHADER_BYTECODE& shader : kNativeLightShaders) {
    pipeline.CS = shader;
    CHECK(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pipelines_[&shader - kNativeLightShaders])));
  }

  triangles_ = Create(kTriangleBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
  cells_ = Create(UINT64(kCells) * 64, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  if (!triangles_ || !cells_) return false;
  unused_[0] = kTriangleBytes;
  return Resize(depth, width, height);
}

bool NativeShadows::Resize(ID3D12Resource* depth, UINT width, UINT height) {
  width_ = width;
  height_ = height;
  last_traced_ = 0;  // nothing to remember
  ID3D12Device* const device = device_.Get();
  const SIZE_T step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  auto slot = [&](UINT index) {
    D3D12_CPU_DESCRIPTOR_HANDLE handle = heap_->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += (first_slot_ + index) * step;
    return handle;
  };
  D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
  view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  view.Texture2D.MipLevels = 1;
  D3D12_HEAP_PROPERTIES default_heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  for (UINT i = 0; i < kPictures; ++i) {
    desc.Format = view.Format = i == kOldDistance || i == kHalfDepth ? DXGI_FORMAT_R32_FLOAT
                                : i == kHalfNormals && !nvidia_networks ? DXGI_FORMAT_R16G16B16A16_UNORM
                                : i == kHalfPaint          ? DXGI_FORMAT_R8G8B8A8_UNORM
                                : i == kSun                ? DXGI_FORMAT_R8G8_UNORM  // the check needs two
                                : i == kSunRaw             ? DXGI_FORMAT_R8_UNORM
                                : i == kLamps              ? DXGI_FORMAT_R32G32B32A32_FLOAT
                                                           : DXGI_FORMAT_R16G16B16A16_FLOAT;
    const bool air = i == kAir || i == kNewAir;  // the sizes as in the shader
    desc.Width = i == kSkyAverage ? 1 : i == kLamps ? kMostLamps : air ? 64 * 8 : i >= kHalfDepth && i < kNewMirror ? width / 2 : width;
    desc.Height = i == kSkyAverage ? 1 : i == kLamps ? 2 : air ? 36 * 8 : i >= kHalfDepth && i < kNewMirror ? height / 2 : height;
    states_[i] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc, states_[i], nullptr,
                                          IID_PPV_ARGS(&pictures_[i])));
    device->CreateShaderResourceView(pictures_[i].Get(), &view, slot(i));
    device->CreateUnorderedAccessView(pictures_[i].Get(), nullptr, nullptr, slot(kTargetSlots + i));
  }
  view.Format = DXGI_FORMAT_R32_FLOAT;
  device->CreateShaderResourceView(depth, &view, slot(kDepthSlot));
  if (regenerate_) Regenerate(true);
  if (caching_) Cache(true);
  return true;
}

bool NativeShadows::Cache(bool on) {
  caching_ = on;
  cache_age_ = 0;
  cache_.Release();
  const UINT most = (width_ + 15) / 16 * 8 * ((height_ + 15) / 16 * 8);
  if (!on || !cache_.Initialize(device_.Get(), most, kMostLessons)) return !on;
  const UINT64 sizes[] = {most * 44ull, most * 12ull, kMostLessons * 44ull, kMostLessons * 12ull, 16, most * 16ull};
  for (UINT i = 0; i < kCacheBuffers; ++i) {
    cache_buffers_[i] = Create(sizes[i], D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (!cache_buffers_[i]) cache_.Release();
  }
  return bool(cache_);
}

void NativeShadows::Regenerate(bool on) {
  regenerate_ = on;
  last_traced_ = 0;
  denoiser_.reset();
  if (on) denoiser_ = Load<NativeDenoiser>(device_.Get(), width_ / 2, height_ / 2);
}

bool NativeShadows::Take(Unused& unused, UINT64 bytes, UINT64& at) {
  const auto piece = std::find_if(unused.begin(), unused.end(), [&](const auto& p) { return p.second >= bytes; });
  if (piece == unused.end()) return false;
  at = piece->first;
  const UINT64 left = piece->second - bytes;
  unused.erase(piece);
  if (left) unused[at + bytes] = left;
  return true;
}

void NativeShadows::Return(Unused& unused, UINT64 at, UINT64 bytes) {
  if (!bytes) return;
  auto piece = unused.emplace(at, bytes).first;
  if (const auto next = std::next(piece); next != unused.end() && piece->first + piece->second == next->first) {
    piece->second += next->second;
    unused.erase(next);
  }
  if (piece == unused.begin()) return;
  if (const auto before = std::prev(piece); before->first + before->second == piece->first) {
    before->second += piece->second;
    unused.erase(piece);
  }
}

NativeShadows::Piece NativeShadows::Take(Pool& pool, UINT64 bytes) {
  constexpr UINT64 kBlock = 64 << 20;
  bytes = (bytes + 255) & ~UINT64(255);  // structures begin at multiples of 256
  Piece piece;
  piece.bytes = bytes;
  auto block = std::find_if(pool.blocks.begin(), pool.blocks.end(), [&](auto& b) { return Take(b.unused, bytes, piece.at); });
  if (block == pool.blocks.end()) {
    const UINT64 size = (bytes + kBlock - 1) / kBlock * kBlock;
    Pool::Block made = {Create(size, pool.heap, pool.state, pool.flags)};
    if (!made.resource) return {};
    if (pool.heap == D3D12_HEAP_TYPE_UPLOAD && FAILED(made.resource->Map(0, nullptr, reinterpret_cast<void**>(&made.mapped)))) return {};
    made.unused[0] = size;
    pool.blocks.push_back(std::move(made));
    block = std::prev(pool.blocks.end());
    Take(block->unused, bytes, piece.at);
  }
  piece.buffer = block->resource.Get();
  piece.mapped = block->mapped ? block->mapped + piece.at : nullptr;
  piece.address = piece.buffer->GetGPUVirtualAddress() + piece.at;
  return piece;
}

void NativeShadows::Retire(Pool& pool, Piece& piece) {
  if (piece) retired_pieces_[turn_].push_back({&pool, std::exchange(piece, {})});
}

void NativeShadows::Begin() {
  ++frame_;
  turn_ ^= 1;
  retired_[turn_].clear();
  for (const auto& [pool, piece] : retired_pieces_[turn_]) {
    const auto block = std::find_if(pool->blocks.begin(), pool->blocks.end(), [&](const auto& b) { return b.resource.Get() == piece.buffer; });
    Return(block->unused, piece.at, piece.bytes);
  }
  retired_pieces_[turn_].clear();
  // Level meshes stay, see AddUnseen.
  std::erase_if(meshes_, [&](const auto& entry) {
    const bool old = !entry.second->level && entry.second->last_frame + 60 < frame_;
    if (old) Retire(*entry.second);
    return old;
  });
  instances_.clear();
  placed_.clear();
  casters_.clear();
  skinned_casters_.clear();
  skinned_triangles_.clear();
  skinned_indices_.clear();
  skinned_geometry_.clear();
  sprite_casters_.clear();
  sprite_corners_.clear();
  sprite_geometry_.clear();
  lamps_.clear();
  skinned_bytes_ = 0;
  level_drawn_ = unseen_ = moving_ = 0;
}

void NativeShadows::AddLamp(const std::array<float, 4>& ball, const float glow[3]) {
  const float brightness = 0.2126f * glow[0] + 0.7152f * glow[1] + 0.0722f * glow[2];
  if (brightness > 0) lamps_.push_back({ball, brightness});
}

void NativeShadows::AddInstance(const Mesh& mesh, const float view_from_model[16], UINT mask) {
  AddInstance(mesh.structure.address, view_from_model, mask);
  AddCaster(mesh, view_from_model);
}

// Its casters are the next ones to be added.
void NativeShadows::AddInstance(D3D12_GPU_VIRTUAL_ADDRESS structure, const float view_from_model[16], UINT mask) {
  D3D12_RAYTRACING_INSTANCE_DESC instance = {};
  for (int row = 0; row < 3; ++row) {  // the game multiplies row vectors, Direct3D columns
    for (int column = 0; column < 4; ++column) {
      instance.Transform[row][column] = view_from_model[column * 4 + row];
    }
  }
  instance.InstanceID = UINT(casters_.size());
  instance.InstanceMask = mask;
  instance.AccelerationStructure = structure;
  instances_.push_back(instance);
}

void NativeShadows::AddCaster(const Mesh& mesh, const float view_from_model[16]) {
  casters_.push_back({mesh.triangles, mesh.look.slot, mesh.look.sampler, mesh.look.cut});
  std::copy_n(mesh.look.glow, 3, casters_.back().glow);
  casters_.back().glow_slot = mesh.look.glow_slot;
  casters_.back().least_glow = mesh.look.least_glow;
  if (mesh.look.glow[0] + mesh.look.glow[1] + mesh.look.glow[2] > 0) {
    // Cracks and other glowing parts are about a sixteenth of their mesh.
    const float share = mesh.look.cut < 0 || mesh.look.glow_slot ? 1 / 16.0f : 1;
    const float glow[3] = {mesh.look.glow[0] * share, mesh.look.glow[1] * share, mesh.look.glow[2] * share};
    for (const auto& box : mesh.pieces) {
      std::array<float, 4> ball = {view_from_model[12], view_from_model[13], view_from_model[14], 0};
      for (int i = 0; i < 3; ++i) {
        const float* axis = view_from_model + i * 4;
        const float middle = (box[i] + box[i + 3]) / 2, half = (box[i + 3] - box[i]) / 2;
        for (int k = 0; k < 3; ++k) ball[k] += axis[k] * middle;
        ball[3] += half * half * (axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
      }
      ball[3] = std::sqrt(ball[3]);
      AddLamp(ball, glow);
      // The ball around those eight faces covers 1 / 0.184 as much of the view as they do.
      if (mesh.look.in_bowl > 0) for (int k = 0; k < 3; ++k) lamps_.back().through[k] = mesh.look.in_bowl * 0.184f * glow[k];
      // The panel fills 1 / pi of its ball, seen from below. Below 0: what the shader knows it by.
      if (mesh.look.flat) for (int k = 0; k < 3; ++k) lamps_.back().through[k] = -0.318f * glow[k];
    }
  }
}

void NativeShadows::Split() {
  for (uint64_t key : merged_.keys) {
    if (const auto it = meshes_.find(key); it != meshes_.end()) it->second->merged = false;
  }
  Retire(structures_, merged_.structure);
  merged_ = {};
}

void NativeShadows::AddLevel(const float view_from_world[16]) {
  constexpr uint64_t kQuiet = 60;  // frames without a new one
  size_t loose = 0;
  for (const auto& [key, mesh] : meshes_) {
    if (!mesh->level) continue;
    if (mesh->last_frame == frame_ && mesh->level_frame != frame_) {  // it moves now
      mesh->level = false;
      if (mesh->merged) Split();
      continue;
    }
    unseen_ += mesh->last_frame != frame_;
    loose += !mesh->merged && mesh->built;
  }
  if (loose && last_new_ + kQuiet < frame_) {
    Split();
    for (const auto& [key, mesh] : meshes_) {
      if (!mesh->level || !mesh->built) continue;
      mesh->merged = true;
      merged_.keys.push_back(key);
      merged_.geometry.push_back(mesh->geometry);
    }
    const auto inputs = Inputs(merged_.geometry.data(), merged_.geometry.size(),
                               D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info;
    device_->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    merged_.scratch_size = info.ScratchDataSizeInBytes;
    merged_.structure = Take(structures_, info.ResultDataMaxSizeInBytes);
    if (!merged_.structure) Split();
    last_new_ = frame_;
    REXLOG_INFO("NativeShadows: {} level meshes in one structure of {} KB", merged_.keys.size(),
                info.ResultDataMaxSizeInBytes >> 10);
  }
  if (merged_.structure) {
    AddInstance(merged_.structure.address, view_from_world, kLevelMask);
    for (uint64_t key : merged_.keys) AddCaster(*meshes_.at(key), view_from_world);
  }
  for (const auto& [key, mesh] : meshes_) {
    if (mesh->level && !mesh->merged) AddInstance(*mesh, view_from_world, kLevelMask);
  }
}

// The boxes of the parts of a mesh that don't touch: one around all bulbs of a room would be the room, and no ray could aim
// at it. More than eight: the whole.
static std::vector<std::array<float, 6>> Pieces(const std::vector<uint16_t>& indices, const std::vector<float>& positions) {
  std::vector<uint32_t> first(positions.size() / 3);  // of the vertices that belong together
  auto root = [&](uint32_t i) {
    while (first[i] != i) i = first[i] = first[first[i]];
    return i;
  };
  std::map<std::array<float, 3>, uint32_t> at;  // seams have a vertex for each side
  for (uint32_t i = 0; i < first.size(); ++i) first[i] = at.try_emplace({positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]}, i).first->second;
  for (size_t i = 0; i + 3 <= indices.size(); i += 3) {
    first[root(indices[i + 1])] = root(indices[i]);
    first[root(indices[i + 2])] = root(indices[i]);
  }
  constexpr std::array<float, 6> kNone = {1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f};
  std::map<uint32_t, std::array<float, 6>> boxes;
  std::array<float, 6> whole = kNone;
  for (const uint16_t index : indices) {
    for (auto* box : {&boxes.try_emplace(root(index), kNone).first->second, &whole}) {
      for (int k = 0; k < 3; ++k) {
        (*box)[k] = std::min((*box)[k], positions[index * 3 + k]);
        (*box)[k + 3] = std::max((*box)[k + 3], positions[index * 3 + k]);
      }
    }
  }
  if (boxes.size() > 8) return {whole};
  std::vector<std::array<float, 6>> pieces;
  for (const auto& [i, box] : boxes) pieces.push_back(box);
  return pieces;
}

// Whether a mesh hangs before the camera and reaches beyond the picture on all sides: the black sheet with a keyhole in
// it through which one enters a lock. It is out of the picture once that is open, but would shade all of the lock.
static bool BeforeLens(const float low[3], const float high[3], const float view_from_model[16], const float projection[16]) {
  float least[3] = {1e30f, 1e30f, 1e30f}, most[3] = {-1e30f, -1e30f, -1e30f};
  for (int corner = 0; corner < 8; ++corner) {
    for (int k = 0; k < 3; ++k) {
      float at = view_from_model[12 + k];
      for (int i = 0; i < 3; ++i) at += (corner >> i & 1 ? high[i] : low[i]) * view_from_model[i * 4 + k];
      least[k] = std::min(least[k], at);
      most[k] = std::max(most[k], at);
    }
  }
  const float x = std::fabs(projection[0]), y = std::fabs(projection[5]), away = -least[2];
  return most[2] < 0 && least[0] * x < -away && most[0] * x > away && least[1] * y < -away && most[1] * y > away;
}

void NativeShadows::AddRigid(const CapturedDraw& draw, const float view_from_model[16], bool level,
                             const Look& look) {
  const auto* position = Element(draw, 0, 2);
  if (!position || !Usable(draw) || !Solid(view_from_model)) return;
  // The device's vertex stream 0 is fetch constant 95.
  const uint32_t address = _byteswap_ulong(draw.fetch_constants[95 * 2]) & 0x1FFFFFFC;
  const uint64_t content = Content(draw.vertex_data.data(), draw.vertex_data.size());
  uint64_t key = Content(reinterpret_cast<const uint8_t*>(draw.index_data.data()), draw.index_data.size() * 2);
  for (uint64_t word : {uint64_t(address), uint64_t(draw.vertex_count), uint64_t(draw.first_index),
                        uint64_t(draw.index_count), content, uint64_t(look.cut > 0) | uint64_t(look.cut < 0) << 1, uint64_t(look.fades)}) {
    key = Mix(key, word);
  }
  std::unique_ptr<Mesh>& mesh = meshes_[key];
  if (!mesh) {
    mesh = std::make_unique<Mesh>();
    const std::vector<uint16_t> indices = Triangles(draw);
    const size_t vertex_bytes = size_t(draw.vertex_count) * 12;
    const size_t offset = draw.format.Offset(*position, draw.vertex_count), stride = draw.format.Stride(*position);
    if (offset + (draw.vertex_count - 1) * stride + 12 > draw.vertex_data.size()) return;
    std::vector<float> positions(size_t(draw.vertex_count) * 3);
    for (size_t i = 0; i < positions.size(); ++i) {
      const uint32_t word = Load32(&draw.vertex_data[offset + i / 3 * stride + i % 3 * 4]);
      std::memcpy(&positions[i], &word, 4);
    }
    const std::vector<uint32_t> surfaces = Surfaces(draw, indices, positions.data(), look.fades, look.cut < 0);
    mesh->triangles_at = (vertex_bytes + indices.size() * 2 + 15) & ~size_t(15);
    // shortcut: with no room left a mesh casts no shadow; that takes eight million triangles.
    UINT64 place;
    if (!Take(unused_, surfaces.size() * 4, place)) return;
    mesh->triangles = uint32_t(place);
    mesh->triangle_bytes = uint32_t(surfaces.size() * 4);
    mesh->data = Take(uploads_, mesh->triangles_at + mesh->triangle_bytes);
    if (!mesh->data) return;
    uint8_t* const mapped = mesh->data.mapped;
    float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < positions.size(); ++i) {
      low[i % 3] = std::min(low[i % 3], positions[i]);
      high[i % 3] = std::max(high[i % 3], positions[i]);
    }
    std::memcpy(mapped, positions.data(), vertex_bytes);
    std::memcpy(mapped + mesh->triangles_at, surfaces.data(), mesh->triangle_bytes);
    std::copy_n(low, 3, mesh->low);
    std::copy_n(high, 3, mesh->high);
    std::memcpy(mapped + vertex_bytes, indices.data(), indices.size() * 2);
    mesh->geometry = Geometry(draw.vertex_count, UINT(indices.size()), look.cut > 0);
    mesh->geometry.Triangles.VertexBuffer.StartAddress = mesh->data.address;
    mesh->geometry.Triangles.IndexBuffer = mesh->data.address + vertex_bytes;
    const auto inputs = Inputs(&mesh->geometry, 1, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info;
    device_->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    mesh->scratch_size = info.ScratchDataSizeInBytes;
    mesh->structure = Take(structures_, info.ResultDataMaxSizeInBytes);
    mesh->address = address;
    mesh->bytes = uint32_t(draw.vertex_data.size());
    mesh->content = content;
  }
  if (!mesh->structure || (!level && BeforeLens(mesh->low, mesh->high, view_from_model, draw.projection))) return;
  if (level && mesh->level_frame == frame_) return;  // drawn in several passes
  if (level) mesh->level_frame = frame_;
  if (level && !mesh->level) last_new_ = frame_;
  mesh->look = look;
  if (mesh->pieces.empty() && look.glow[0] + look.glow[1] + look.glow[2] > 0) {
    std::vector<float> positions(size_t(draw.vertex_count) * 3);
    const size_t offset = draw.format.Offset(*position, draw.vertex_count), stride = draw.format.Stride(*position);
    for (size_t i = 0; i < positions.size(); ++i) positions[i] = std::bit_cast<float>(Load32(&draw.vertex_data[offset + i / 3 * stride + i % 3 * 4]));
    // Of cracks and painted lights only a part of the mesh glows: the whole.
    if (look.cut < 0 || look.glow_slot || draw.vertex_count > 4096) mesh->pieces = {{mesh->low[0], mesh->low[1], mesh->low[2], mesh->high[0], mesh->high[1], mesh->high[2]}};
    else mesh->pieces = Pieces(Triangles(draw), positions);
  }
  mesh->last_frame = frame_;
  mesh->level |= level;
  ++(level ? level_drawn_ : moving_);
  if (!level) {  // the others: AddLevel
    AddInstance(*mesh, view_from_model, kMovingMask);
    placed_.push_back({key, {}});
    std::memcpy(placed_.back().second.data(), view_from_model, 64);
  }
}

const std::vector<NativeShadows::Part>& NativeShadows::PartsOf(const CapturedDraw& draw, const std::vector<uint16_t>& indices,
                                                               const Look& look) {
  auto [it, added] = parts_.try_emplace({draw.fetch_constants[95 * 2], draw.vertex_count, draw.first_index, draw.index_count, look.glow_slot});
  std::vector<Part>& parts = it->second;
  if (!added) return parts;
  const GlowMap& map = *look.glow_map;
  const std::vector<float> uv = Coordinates(draw, indices);
  // Triangles that share a vertex belong together.
  std::vector<uint16_t> root(draw.vertex_count);
  for (size_t i = 0; i < root.size(); ++i) root[i] = uint16_t(i);
  auto find = [&](uint16_t vertex) {
    while (root[vertex] != vertex) vertex = root[vertex] = root[root[vertex]];
    return vertex;
  };
  struct Lit {
    size_t triangle;
    float sum;
    uint32_t texels;
  };
  std::vector<Lit> lit;
  for (size_t i = 0; i + 2 < indices.size(); i += 3) {
    if (std::max({indices[i], indices[i + 1], indices[i + 2]}) >= root.size()) continue;
    const float* t = &uv[i * 2];
    const float x[3] = {t[0] * map.width, t[2] * map.width, t[4] * map.width},
                y[3] = {t[1] * map.height, t[3] * map.height, t[5] * map.height};
    const int left = int(std::floor(std::min({x[0], x[1], x[2]}))), right = int(std::floor(std::max({x[0], x[1], x[2]}))),
              top = int(std::floor(std::min({y[0], y[1], y[2]}))), bottom = int(std::floor(std::max({y[0], y[1], y[2]})));
    if (right - left > int(map.width) || bottom - top > int(map.height)) continue;  // it repeats: not a patchwork
    const float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    Lit triangle = {i, 0, 0};
    for (int row = top; row <= bottom; ++row) {
      for (int column = left; column <= right; ++column) {
        bool inside = true;  // or closer than a texel to it
        for (int k = 0; k < 3 && area != 0; ++k) {
          const int l = (k + 1) % 3;
          const float dx = x[l] - x[k], dy = y[l] - y[k];
          const float away = (dx * (row + 0.5f - y[k]) - dy * (column + 0.5f - x[k])) * (area < 0 ? -1 : 1);
          inside &= away >= -0.7f * std::hypot(dx, dy);
        }
        if (!inside) continue;
        const uint32_t u = uint32_t(column % int(map.width) + int(map.width)) % map.width,
                       v = uint32_t(row % int(map.height) + int(map.height)) % map.height;
        const float much = map.texels[v * map.width + u] / 255.0f;
        triangle.sum += much * much;
        ++triangle.texels;
      }
    }
    if (triangle.sum <= 0) continue;
    lit.push_back(triangle);
    for (int k = 1; k < 3; ++k) root[find(indices[i + k])] = find(indices[i]);
  }
  std::map<uint16_t, std::vector<Lit>> together;
  for (const Lit& triangle : lit) together[find(indices[triangle.triangle])].push_back(triangle);
  std::vector<std::vector<Lit>> groups;
  for (auto& [first, group] : together) groups.push_back(std::move(group));
  auto light = [](const std::vector<Lit>& group) {
    float sum = 0;
    for (const Lit& triangle : group) sum += triangle.sum;
    return sum;
  };
  std::sort(groups.begin(), groups.end(), [&](const auto& a, const auto& b) { return light(a) > light(b); });
  constexpr size_t kMostParts = 4;  // of the lamps all share; the last stands for all the rest
  for (size_t i = kMostParts; i < groups.size(); ++i) {
    groups[kMostParts - 1].insert(groups[kMostParts - 1].end(), groups[i].begin(), groups[i].end());
  }
  if (groups.size() > kMostParts) groups.resize(kMostParts);
  for (const auto& group : groups) {
    Part& part = parts.emplace_back();
    uint32_t texels = 0;
    for (const Lit& triangle : group) {
      texels += triangle.texels;
      for (int k = 0; k < 3; ++k) part.vertices.push_back(indices[triangle.triangle + k]);
    }
    std::sort(part.vertices.begin(), part.vertices.end());
    part.vertices.erase(std::unique(part.vertices.begin(), part.vertices.end()), part.vertices.end());
    part.brightness = light(group) / texels;
  }
  return parts;
}

uint32_t NativeShadows::AddSkinned(const CapturedDraw& draw, const Look& look) {
  if (!Usable(draw)) return UINT32_MAX;
  const std::vector<uint16_t> indices = Triangles(draw);
  const uint32_t at = skinned_bytes_;
  skinned_bytes_ += draw.vertex_count * 12;
  skinned_geometry_.push_back(Geometry(draw.vertex_count, UINT(indices.size()), look.cut > 0));
  skinned_geometry_.back().Triangles.VertexBuffer.StartAddress = at;
  skinned_geometry_.back().Triangles.IndexBuffer = skinned_indices_.size() * 2;
  skinned_indices_.insert(skinned_indices_.end(), indices.begin(), indices.end());
  skinned_casters_.push_back({uint32_t(skinned_triangles_.size() * 4), look.slot, look.sampler, look.cut,
                              uint32_t(skinned_indices_.size() - indices.size()), at});
  std::copy_n(look.glow, 3, skinned_casters_.back().glow);
  skinned_casters_.back().glow_slot = look.glow_slot;
  skinned_casters_.back().least_glow = look.least_glow;
  std::array<float, 4> vertices = {0, 0, -1, -1};
  std::memcpy(&vertices[0], &at, 4);
  std::memcpy(&vertices[1], &draw.vertex_count, 4);
  const std::array<float, 16> view_from_model = Product(draw.model, draw.view);
  uint32_t part_number = draw.vertex_count << 3;
  auto add_lamp = [&](const float glow[3]) {
    const size_t before = lamps_.size();
    AddLamp(vertices, glow);
    ++part_number;
    if (lamps_.size() == before) return;
    std::copy_n(view_from_model.data() + 12, 3, lamps_.back().figure.data());
    lamps_.back().part = part_number;
  };
  if (look.glow_slot && look.glow_map && look.least_glow == 0) {
    for (const Part& part : PartsOf(draw, indices, look)) {
      const uint32_t count = uint32_t(part.vertices.size()), first = uint32_t(skinned_indices_.size());
      skinned_indices_.insert(skinned_indices_.end(), part.vertices.begin(), part.vertices.end());
      std::memcpy(&vertices[1], &count, 4);
      std::memcpy(&vertices[2], &first, 4);
      vertices[3] = -2;
      const float glow[3] = {look.glow[0] * part.brightness, look.glow[1] * part.brightness, look.glow[2] * part.brightness};
      add_lamp(glow);
    }
  } else {
    add_lamp(look.glow);
  }
  const std::vector<uint32_t> surfaces = Surfaces(draw, indices, nullptr, look.fades);
  skinned_triangles_.insert(skinned_triangles_.end(), surfaces.begin(), surfaces.end());
  ++moving_;
  return at;
}

void NativeShadows::AddSprites(const std::vector<float>& corners, const std::vector<uint32_t>& surfaces,
                               const Look& look) {
  // The game has had sprites with a corner at infinity.
  if (corners.empty() || !std::all_of(corners.begin(), corners.end(), [](float one) { return std::fabs(one) < 1e6f; })) return;
  D3D12_RAYTRACING_GEOMETRY_DESC geometry = Geometry(UINT(corners.size() / 3), 0, true);
  geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION;
  geometry.Triangles.IndexFormat = DXGI_FORMAT_UNKNOWN;
  geometry.Triangles.VertexBuffer.StartAddress = sprite_corners_.size() * 4;
  sprite_geometry_.push_back(geometry);
  sprite_casters_.push_back({uint32_t(skinned_triangles_.size() * 4), look.slot, look.sampler, 0, 0, 0});
  std::copy_n(look.glow, 3, sprite_casters_.back().glow);
  for (size_t i = 0; i + 18 <= corners.size(); i += 18) {  // a ball for each, of two triangles
    const float* c = &corners[i];
    std::array<float, 4> ball = {};
    for (int k = 0; k < 3; ++k) {
      float low = c[k], high = c[k];
      for (int corner = 1; corner < 6; ++corner) {
        low = std::min(low, c[corner * 3 + k]);
        high = std::max(high, c[corner * 3 + k]);
      }
      ball[k] = (low + high) / 2;
      ball[3] += (high - low) * (high - low) / 4;
    }
    ball[3] = std::sqrt(ball[3]);
    AddLamp(ball, look.glow);
  }
  sprite_corners_.insert(sprite_corners_.end(), corners.begin(), corners.end());
  skinned_triangles_.insert(skinned_triangles_.end(), surfaces.begin(), surfaces.end());
}

ID3D12Resource* NativeShadows::SkinnedVertices() {
  Fit(skinned_vertices_, std::max(skinned_bytes_, 256u), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
  return skinned_vertices_.resource.Get();
}

void NativeShadows::AddUnseen(const float view_from_world[16], const float world_from_view[16],
                              const float projection[16], const float sun_in_world[3], bool whole) {
  // Another level has another sun: the next whole frame is to come soon then. Not before that is
  // anything forgotten but what the memory has lost: in a cave no mesh of the level may be in the picture at all.
  const float same_sun = level_sun_[0] * sun_in_world[0] + level_sun_[1] * sun_in_world[1] +
                         level_sun_[2] * sun_in_world[2];
  if (!whole) {
    if (same_sun < 0.9998f) native_capture::FrameCapture::Get().AskWhole();
    std::memcpy(level_sun_, sun_in_world, sizeof(level_sun_));
  }
  const uint8_t* memory = rex::system::kernel_state()->memory()->physical_membase();
  // shortcut: a level mesh the game removes while it is out of sight keeps its shadow until its memory
  // is used again or the next whole frame; look at the game's own scene graph if that shows.
  auto gone = [&](const Mesh& mesh) {
    return size_t(mesh.address) + mesh.bytes > 0x20000000u ||
           Content(memory + mesh.address, mesh.bytes) != mesh.content;
  };
  // A quarter of them each frame: reading them all is megabytes of the game's memory.
  std::erase_if(meshes_, [&](const auto& entry) {
    Mesh& mesh = *entry.second;
    const bool left = mesh.level && mesh.last_frame != frame_ && (whole || ((entry.first ^ frame_) % 4 == 0 && gone(mesh)));
    if (left && mesh.merged) Split();
    if (left) Retire(mesh);
    return left;
  });
  AddLevel(view_from_world);

  // The game draws a barrel beside the picture in some frames and not in others: without this its long
  // shadow blinks.
  for (const auto& [key, view_from_model] : placed_) {
    const std::array<float, 16> world = Product(view_from_model.data(), world_from_view);
    const auto same = std::find_if(things_.begin(), things_.end(), [&](const Thing& thing) {
      if (thing.mesh != key) return false;
      for (int i = 0; i < 16; ++i) {
        if (std::fabs(thing.world_from_model[i] - world[i]) > (i < 12 ? 0.005f : 0.02f)) return false;
      }
      return true;
    });
    if (same == things_.end()) {
      things_.push_back({key, world, frame_, 1});
    } else if (same->last_frame != frame_) {
      same->world_from_model = world;
      same->last_frame = frame_;
      ++same->frames;
    }
  }
  // shortcut: a thing that moves or breaks while it is out of sight keeps its shadow where it stood until
  // that place is in the picture; look at the game's own scene graph if that shows.
  std::erase_if(things_, [&](Thing& thing) {
    if (thing.last_frame == frame_) {
      if (whole) thing.frames = std::max(thing.frames, 3);  // it may not be drawn again soon
      return false;
    }
    if (whole) return true;
    const auto found = meshes_.find(thing.mesh);
    if (thing.frames < 3 || found == meshes_.end() || gone(*found->second)) return true;
    Mesh& mesh = *found->second;
    const std::array<float, 16> view = Product(thing.world_from_model.data(), view_from_world);
    // With its middle in the picture the game would draw it: this one is not there any more, like a gate that has
    // opened. A corner of its box alone says nothing, the game's own look at it is closer than the box.
    float at[3];
    for (int k = 0; k < 3; ++k) {
      at[k] = view[12 + k];
      for (int i = 0; i < 3; ++i) at[k] += (mesh.low[i] + mesh.high[i]) / 2 * view[i * 4 + k];
    }
    if (std::fabs(at[0] * projection[0]) < -at[2] && std::fabs(at[1] * projection[5]) < -at[2]) return true;
    mesh.last_frame = frame_;
    ++unseen_;
    AddInstance(mesh, view.data(), kMovingMask);
    return false;
  });
}

void NativeShadows::Build(ID3D12GraphicsCommandList4* list,
                          const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs,
                          D3D12_GPU_VIRTUAL_ADDRESS target, UINT64& scratch_at) {
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info;
  device_->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build = {target, inputs, 0,
                                                             scratch_.resource->GetGPUVirtualAddress() + scratch_at};
  list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
  scratch_at += (info.ScratchDataSizeInBytes + 255) & ~UINT64(255);
}

void NativeShadows::Trace(ID3D12GraphicsCommandList4* list, const float projection[16],
                          const float view_from_world[16], const float world_from_view[16], const Light& light,
                          ID3D12DescriptorHeap* samplers, bool check) {
  auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
  };
  auto written = [&] {  // structures, before they are read
    D3D12_RESOURCE_BARRIER barrier = {D3D12_RESOURCE_BARRIER_TYPE_UAV};
    list->ResourceBarrier(1, &barrier);
  };
  constexpr auto kStructure = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info;
  UINT64 scratch = 0, scratch_at = 0;

  for (const auto& [key, mesh] : meshes_) {
    if (!mesh->built && mesh->structure) scratch += (mesh->scratch_size + 255) & ~UINT64(255);
  }
  if (merged_.structure && !merged_.built) scratch += (merged_.scratch_size + 255) & ~UINT64(255);

  // All skinned meshes in one structure, new each frame.
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS skinned = {};
  if (!skinned_geometry_.empty()) {
    const D3D12_GPU_VIRTUAL_ADDRESS vertices = SkinnedVertices()->GetGPUVirtualAddress();
    const D3D12_GPU_VIRTUAL_ADDRESS indices =
        Put(skinned_index_buffer_, skinned_indices_.data(), skinned_indices_.size() * 2);
    for (auto& geometry : skinned_geometry_) {
      geometry.Triangles.VertexBuffer.StartAddress += vertices;
      geometry.Triangles.IndexBuffer += indices;
    }
    skinned = Inputs(skinned_geometry_.data(), skinned_geometry_.size(),
                     D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD);
    device_->GetRaytracingAccelerationStructurePrebuildInfo(&skinned, &info);
    if (!indices || !Fit(skinned_structure_, info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, kStructure)) return;
    scratch += (info.ScratchDataSizeInBytes + 255) & ~UINT64(255);
    Mesh all;
    all.structure.address = skinned_structure_.resource->GetGPUVirtualAddress();
    AddInstance(all, kIdentity, kMovingMask);
    casters_.pop_back();  // each has its own
    casters_.insert(casters_.end(), skinned_casters_.begin(), skinned_casters_.end());
    transition(skinned_vertices_.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  }

  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS sprites = {};
  if (!sprite_geometry_.empty()) {
    const D3D12_GPU_VIRTUAL_ADDRESS corners = Put(sprite_vertices_, sprite_corners_.data(), sprite_corners_.size() * 4);
    for (auto& geometry : sprite_geometry_) geometry.Triangles.VertexBuffer.StartAddress += corners;
    sprites = Inputs(sprite_geometry_.data(), sprite_geometry_.size(),
                     D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD);
    device_->GetRaytracingAccelerationStructurePrebuildInfo(&sprites, &info);
    if (!corners || !Fit(sprite_structure_, info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, kStructure)) return;
    scratch += (info.ScratchDataSizeInBytes + 255) & ~UINT64(255);
    Mesh all;
    all.structure.address = sprite_structure_.resource->GetGPUVirtualAddress();
    AddInstance(all, kIdentity, kSpriteMask);
    casters_.pop_back();
    casters_.insert(casters_.end(), sprite_casters_.begin(), sprite_casters_.end());
  }

  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS scene = {};
  scene.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
  scene.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
  scene.NumDescs = UINT(instances_.size());
  scene.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
  scene.InstanceDescs = Put(instance_buffer_, instances_.data(), instances_.size() * sizeof(instances_[0]));
  device_->GetRaytracingAccelerationStructurePrebuildInfo(&scene, &info);
  scratch += (info.ScratchDataSizeInBytes + 255) & ~UINT64(255);
  const D3D12_GPU_VIRTUAL_ADDRESS casters =
      Put(caster_buffer_, casters_.data(), casters_.size() * sizeof(casters_[0]));
  const D3D12_GPU_VIRTUAL_ADDRESS skinned_triangles =
      Put(triangle_buffer_, skinned_triangles_.data(), skinned_triangles_.size() * 4);
  if (!scene.InstanceDescs || !casters || !skinned_triangles ||
      !Fit(scene_, info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, kStructure) ||
      !Fit(scratch_, scratch, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON)) {
    return;
  }

  constexpr auto kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                 kShow = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  bool copied = false;
  for (const auto& [key, mesh] : meshes_) {
    if (mesh->built || !mesh->structure) continue;
    list->CopyBufferRegion(triangles_.Get(), mesh->triangles, mesh->data.buffer, mesh->data.at + mesh->triangles_at, mesh->triangle_bytes);
    copied = true;
    Build(list, Inputs(&mesh->geometry, 1, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE),
          mesh->structure.address, scratch_at);
    mesh->built = true;
  }
  if (merged_.structure && !merged_.built) {
    Build(list, Inputs(merged_.geometry.data(), merged_.geometry.size(), D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE),
          merged_.structure.address, scratch_at);
    merged_.built = true;
  }
  if (skinned.NumDescs) {
    Build(list, skinned, skinned_structure_.resource->GetGPUVirtualAddress(), scratch_at);
  }
  if (sprites.NumDescs) Build(list, sprites, sprite_structure_.resource->GetGPUVirtualAddress(), scratch_at);
  if (copied) transition(triangles_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kRead);
  written();
  Build(list, scene, scene_.resource->GetGPUVirtualAddress(), scratch_at);
  written();

  stamp("rays: scene");
  // The view space of the frame before, from this one's.
  const bool fresh = last_traced_ + 1 != frame_;
  last_traced_ = frame_;
  struct {
    float world_from_view[16], old_from_view[16];
    float projection[2], depth_terms[2], to_sun[3], sun_radius, sun[3];
    UINT sprites;
    float sky[3];
    UINT cached;
    UINT size[2], number, fresh, depth_slot, normals_slot, sky_slot, first_slot;
    float lamps[kMostLamps][4], brightness[kMostLamps][4];
    UINT lamp_count;
    float jitter[2];
    UINT bowls;
    float old_jitter[2];
    UINT paths;
    UINT motion_slot;
    float cache_corner[3], cache_size;
    UINT mirror_rays, bounced_only;
  } constants = {{}, {}, {projection[0], projection[5]}, {projection[10], projection[14]},
                 {light.to_sun[0], light.to_sun[1], light.to_sun[2]}, kSunRadius * std::clamp(float(REXCVAR_GET(native_renderer_shadow_softness)), 0.0f, 8.0f),
                 {light.sun[0], light.sun[1], light.sun[2]}, !sprite_geometry_.empty(),
                 {light.sky[0], light.sky[1], light.sky[2]}, 0,
                 {width_, height_}, traced_frames_++, fresh, first_slot_ + kDepthSlot, light.normals_slot, light.sky_slot, first_slot_};
  constants.motion_slot = light.motion_slot;
  constants.bowls = lamp_slots_.Choose(lamps_, world_from_view) << 16;
  constants.lamp_count = UINT(lamps_.size());
  for (size_t i = 0; i < lamps_.size(); ++i) {
    std::copy_n(lamps_[i].ball.data(), 4, constants.lamps[i]);
    constants.brightness[i][0] = lamps_[i].brightness;
    std::copy_n(lamps_[i].through.data(), 3, &constants.brightness[i][1]);
    constants.bowls |= lamps_[i].hidden() | (lamps_[i].through[0] > 0) << 1;
  }
  std::memcpy(constants.world_from_view, world_from_view, 64);
  std::memcpy(constants.old_from_view, Product(world_from_view, old_view_from_world_).data(), 64);
  std::memcpy(old_view_from_world_, view_from_world, 64);
  std::copy_n(light.jitter, 2, constants.jitter);
  std::copy_n(old_jitter_, 2, constants.old_jitter);
  std::copy_n(light.jitter, 2, old_jitter_);
  const bool forget = cache_ && [&] {
    bool far_off = !cache_age_;
    for (int k = 0; k < 3; ++k) far_off |= std::fabs(world_from_view[12 + k] - cache_middle_[k]) > kCacheSize / 4;
    if (far_off) {
      std::copy_n(world_from_view + 12, 3, cache_middle_);
      cache_age_ = 0;
    }
    return far_off;
  }();
  constants.cached = !cache_ ? 0 : cache_age_++ < kCacheYouth ? 1 : 2;
  for (int k = 0; k < 3; ++k) constants.cache_corner[k] = cache_middle_[k] - kCacheSize / 2;
  constants.cache_size = kCacheSize;
  constants.paths = std::clamp(REXCVAR_GET(native_renderer_rays), 1, 16);
  constants.mirror_rays = std::clamp(REXCVAR_GET(native_renderer_mirrors), 0, 16);
  constants.bounced_only = light.bounced_only;
  const D3D12_GPU_VIRTUAL_ADDRESS frame = Put(constant_buffer_, &constants, sizeof(constants));
  if (!frame) return;
  auto slot = [&](UINT index) {
    D3D12_GPU_DESCRIPTOR_HANDLE handle = heap_->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += UINT64(index) * device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return handle;
  };
  auto turn = [&](UINT picture, D3D12_RESOURCE_STATES state) {
    if (states_[picture] != state) transition(pictures_[picture].Get(), states_[picture], state);
    states_[picture] = state;
  };
  const bool any = !skinned_geometry_.empty();
  auto bind = [&] {
    ID3D12DescriptorHeap* const heaps[] = {heap_.Get(), samplers};
    list->SetDescriptorHeaps(2, heaps);
    list->SetComputeRootSignature(root_signature_.Get());
    list->SetComputeRootConstantBufferView(0, frame);
    for (const auto& [parameter, address] : std::initializer_list<std::pair<UINT, D3D12_GPU_VIRTUAL_ADDRESS>>{
             {2, scene_.resource->GetGPUVirtualAddress()}, {3, casters}, {4, triangles_->GetGPUVirtualAddress()},
             {5, skinned_triangles}, {6, any ? skinned_vertices_.resource->GetGPUVirtualAddress() : casters},
             {7, any ? skinned_index_buffer_[turn_].resource->GetGPUVirtualAddress() : casters}}) {
      list->SetComputeRootShaderResourceView(parameter, address);
    }
    list->SetComputeRootDescriptorTable(8, slot(0));
    list->SetComputeRootDescriptorTable(9, slot(first_slot_ + kTargetSlots));
    list->SetComputeRootDescriptorTable(10, samplers->GetGPUDescriptorHandleForHeapStart());
    for (UINT i = 0; cache_ && i < kCacheBuffers; ++i) {
      list->SetComputeRootUnorderedAccessView(11 + i, cache_buffers_[i]->GetGPUVirtualAddress());
    }
    list->SetComputeRootUnorderedAccessView(11 + kCacheBuffers, cells_->GetGPUVirtualAddress());
  };
  bind();
  // As in the shader.
  struct Step {
    UINT mode, apart, from, to, old;
  };
  const UINT now = traced_frames_ % 2 ? kHistory : kOtherHistory, before = traced_frames_ % 2 ? kOtherHistory : kHistory;
  const UINT quick = traced_frames_ % 2 ? kQuick : kOtherQuick, quick_before = traced_frames_ % 2 ? kOtherQuick : kQuick;
  auto run = [&](const Step& step, std::initializer_list<UINT> reads, std::initializer_list<UINT> writes) {
    const bool one = step.mode == 6, lamps = step.mode == 8, air = step.mode == 9 || step.mode == 10;
    for (UINT picture : reads) turn(picture, kRead);
    for (UINT picture : writes) turn(picture, kWrite);
    list->SetPipelineState(pipelines_[step.mode].Get());
    list->SetComputeRoot32BitConstants(1, 5, &step, 0);
    list->Dispatch(step.mode == 16 ? 512 : one ? 1 : lamps ? kMostLamps : air ? 64 : step.mode == 11 || step.mode == 13 || step.mode == 15 ? (width_ + 15) / 16 : (width_ + 7) / 8,
                   step.mode == 16 ? kCells / 64 / 512 : one || lamps ? 1 : air ? 36 * (step.mode == 9 ? 4 : 8) / 8 : step.mode == 11 || step.mode == 13 || step.mode == 15 ? (height_ + 15) / 16 : (height_ + 7) / 8, 1);
    static constexpr const char* kNames[] = {"rays: sun", "rays: check", "rays: smooth sun", "rays: remember", "rays: smooth",
                                             "rays: distances", "rays: sky", "rays: mirrors", "rays: lamps", "rays: air",
                                             "rays: keep air", "rays: light", "rays: sun's edges",
                                             "rays: halve", "rays: enlarge", "rays: answers", "rays: cells"};
    stamp(kNames[step.mode]);
  };
  if (check) {
    run({1}, {}, {kSun});
  } else {
    run({6}, {}, {kSkyAverage});
    run({8}, {}, {kLamps});
    // kSun, kLight and kOldDistance are the last frame's until they are written.
    run({9}, {kSkyAverage, kLamps, kAir, kSun, kLight, kOldDistance}, {kNewAir});
    run({10}, {kNewAir}, {kAir});
    run({11}, {}, {kRaw});
    written();
    run({16}, {}, {});
    written();
    if (cache_) {
      NativeCache::Frame what = {cache_buffers_[kQuestions].Get(), cache_buffers_[kAnswers].Get(), cache_buffers_[kLessons].Get(),
                                 cache_buffers_[kTargets].Get(), cache_buffers_[kCounts].Get(), false, forget};
      written();
      if (constants.cached > 1) {
        cache_.Dispatch(list, what);
        bind();
        written();
        stamp("rays: ask");
        run({15}, {}, {kRaw});
        written();
      }
      what.learn = true;
      cache_.Dispatch(list, what);
      bind();
      written();
      stamp("rays: learn");
    }
    run({0}, {}, {kSun});
    run({12}, {kSun}, {kSunRaw});
    run({2}, {kSunRaw}, {kSun});
    bool regenerated = false;
    if (denoiser_ && denoiser_->ready) {
      run({13, denoiser_->network.plain()}, {kRaw}, {kHalfDepth, kHalfMotion, kHalfNormals, kHalfPaint, kHalfRaw});
      for (UINT picture : {kHalfDepth, kHalfMotion, kHalfNormals, kHalfPaint, kHalfRaw}) turn(picture, kRead);
      turn(kHalfLight, kWrite);
      // The pixels traced lie beside the middle of each two by two, elsewhere in each frame: as TracedOne() in the shader.
      const float one[2] = {float(0x6 >> (constants.number & 3) & 1), float(0xA >> (constants.number & 3) & 1)};
      NativeDenoiser::Frame what = {pictures_[kHalfDepth].Get(), pictures_[kHalfMotion].Get(), pictures_[kHalfNormals].Get(),
                                    pictures_[kHalfPaint].Get(), pictures_[kHalfRaw].Get(), pictures_[kHalfLight].Get(),
                                    view_from_world, projection};
      for (int k = 0; k < 3; ++k) what.moved[k] = fresh ? 0 : old_eye_[k] - world_from_view[12 + k];
      for (int k = 0; k < 2; ++k) what.jitter[k] = light.jitter[k] / 2 + 0.25f - one[k] / 2;
      what.farthest = 1e6f;
      what.number = constants.number;
      what.reset = fresh;
      regenerated = denoiser_->network.Dispatch(list, what);
      bind();
      written();
      stamp("rays: regenerate");
      if (regenerated) run({14, 0, 0, now, before}, {kHalfLight, before, quick_before, kOldDistance}, {now, quick});
    }
    {
      if (!regenerated) run({3, 0, kRaw, now, before}, {kRaw, before, quick_before, kOldDistance}, {now, quick});
      UINT from = now, to = kLight;
      for (UINT apart = 1; apart <= 16; apart *= 2) {  // an odd number of passes: the last goes to kLight
        run({4, apart, from, to, regenerated}, {from}, {to});
        from = to;
        to = to == kLight ? kSmoothing : kLight;
      }
    }
    std::copy_n(world_from_view + 12, 3, old_eye_);
    run({7}, {kSun, kLight, kMirror, kOldDistance}, {kNewMirror});
    turn(kNewMirror, D3D12_RESOURCE_STATE_COPY_SOURCE);
    turn(kMirror, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyResource(pictures_[kMirror].Get(), pictures_[kNewMirror].Get());
    run({5}, {}, {kOldDistance});
  }
  turn(kSun, kShow);
  turn(kLight, kShow);
  turn(kMirror, kShow);
  turn(kAir, kShow);
}

#endif
