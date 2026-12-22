#include "native_shadows.h"

#ifdef _WIN32

#include <DirectXPackedVector.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include <rex/logging.h>
#include <rex/system/kernel_state.h>

#include "shaders/native_shadow_cs.h"

namespace {

using native_capture::CapturedDraw;

constexpr UINT kLevelMask = 1, kMovingMask = 2;  // as in shaders/native_shadow.hlsl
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

const native_capture::VertexElement* Element(const CapturedDraw& draw, uint8_t usage, uint8_t type) {
  for (const auto& element : draw.format.elements) {
    if (element.usage == usage && element.usage_index == 0 && element.type == type) return &element;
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

bool Usable(const CapturedDraw& draw) {
  // shortcut: triangle strips cast no shadow, none of the captured frames has any.
  return draw.primitive_type == 3 && draw.index_count >= 3 && !draw.index_data.empty() && draw.vertex_count;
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

D3D12_GPU_VIRTUAL_ADDRESS NativeShadows::Put(Buffer& buffer, const void* data, size_t bytes) {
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
  width_ = width;
  height_ = height;

  D3D12_DESCRIPTOR_RANGE ranges[4] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 3, 0},
                                      {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0},
                                      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4096, 0, 1},
                                      {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 9, 0, 0}};
  D3D12_ROOT_PARAMETER parameters[8] = {};
  parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[0].Constants = {0, 0, 11};
  for (UINT i = 0; i < 3; ++i) {
    parameters[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1 + i].Descriptor = {i, 0};
  }
  for (UINT i = 0; i < 4; ++i) {
    parameters[4 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[4 + i].DescriptorTable = {1, &ranges[i]};
  }
  const D3D12_ROOT_SIGNATURE_DESC root_desc = {8, parameters};
  ComPtr<ID3DBlob> blob, errors;
  CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors));
  CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                    IID_PPV_ARGS(&root_signature_)));
  D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline = {};
  pipeline.pRootSignature = root_signature_.Get();
  pipeline.CS = {kNativeShadowShader, sizeof(kNativeShadowShader)};
  CHECK(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pipeline_)));

  D3D12_HEAP_PROPERTIES default_heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                        IID_PPV_ARGS(&traced_)));
  CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                        IID_PPV_ARGS(&result_)));
  const SIZE_T step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  auto slot = [&](UINT index) {
    D3D12_CPU_DESCRIPTOR_HANDLE handle = heap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += (first_slot + index) * step;
    return handle;
  };
  D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
  view.Format = desc.Format;
  view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  view.Texture2D.MipLevels = 1;
  device->CreateShaderResourceView(result_.Get(), &view, slot(kResultSlot));
  device->CreateShaderResourceView(traced_.Get(), &view, slot(kTracedSlot));
  view.Format = DXGI_FORMAT_R32_FLOAT;
  device->CreateShaderResourceView(depth, &view, slot(kDepthSlot));
  device->CreateUnorderedAccessView(traced_.Get(), nullptr, nullptr, slot(kTracedTargetSlot));
  device->CreateUnorderedAccessView(result_.Get(), nullptr, nullptr, slot(kResultTargetSlot));
  return true;
}

void NativeShadows::Begin() {
  ++frame_;
  // Level meshes stay, see AddUnseen.
  std::erase_if(meshes_, [&](const auto& entry) {
    return !entry.second->level && entry.second->last_frame + 60 < frame_;
  });
  instances_.clear();
  placed_.clear();
  casters_.clear();
  skinned_casters_.clear();
  coordinates_.clear();
  skinned_indices_.clear();
  skinned_geometry_.clear();
  skinned_bytes_ = 0;
  level_drawn_ = unseen_ = moving_ = 0;
}

uint32_t NativeShadows::AddCaster(const CutOut& cut_out, const std::vector<float>& coordinates) {
  casters_.push_back({uint32_t(coordinates_.size() * 4), cut_out.slot, cut_out.sampler, cut_out.cut});
  if (cut_out.slot) coordinates_.insert(coordinates_.end(), coordinates.begin(), coordinates.end());
  return uint32_t(casters_.size() - 1);
}

void NativeShadows::AddInstance(const Mesh& mesh, const float view_from_model[16], UINT mask) {
  D3D12_RAYTRACING_INSTANCE_DESC instance = {};
  for (int row = 0; row < 3; ++row) {  // the game multiplies row vectors, Direct3D columns
    for (int column = 0; column < 4; ++column) {
      instance.Transform[row][column] = view_from_model[column * 4 + row];
    }
  }
  instance.InstanceID = AddCaster(mesh.cut_out, mesh.coordinates);
  instance.InstanceMask = mask;
  instance.InstanceContributionToHitGroupIndex = mask;  // for the shader to tell a hit's
  instance.AccelerationStructure = mesh.structure->GetGPUVirtualAddress();
  instances_.push_back(instance);
}

void NativeShadows::AddRigid(const CapturedDraw& draw, const float view_from_model[16], bool level,
                             const CutOut& cut_out) {
  const auto* position = Element(draw, 0, 2);
  if (!position || !Usable(draw)) return;
  // The device's vertex stream 0 is fetch constant 95.
  const uint32_t address = _byteswap_ulong(draw.fetch_constants[95 * 2]) & 0x1FFFFFFC;
  const uint64_t content = Content(draw.vertex_data.data(), draw.vertex_data.size());
  uint64_t key = Content(reinterpret_cast<const uint8_t*>(draw.index_data.data()), draw.index_data.size() * 2);
  for (uint64_t word : {uint64_t(address), uint64_t(draw.vertex_count), uint64_t(draw.first_index),
                        uint64_t(draw.index_count), content, uint64_t(cut_out.slot != 0)}) {
    key = Mix(key, word);
  }
  std::unique_ptr<Mesh>& mesh = meshes_[key];
  if (!mesh) {
    mesh = std::make_unique<Mesh>();
    const std::vector<uint16_t> indices = Triangles(draw);
    const size_t vertex_bytes = size_t(draw.vertex_count) * 12;
    const size_t offset = draw.format.Offset(*position, draw.vertex_count), stride = draw.format.Stride(*position);
    if (offset + (draw.vertex_count - 1) * stride + 12 > draw.vertex_data.size()) return;
    mesh->data = Create(vertex_bytes + indices.size() * 2, D3D12_HEAP_TYPE_UPLOAD,
                        D3D12_RESOURCE_STATE_GENERIC_READ);
    uint8_t* mapped;
    if (!mesh->data || FAILED(mesh->data->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) return;
    float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < draw.vertex_count; ++i) {
      uint32_t words[3];
      float xyz[3];
      for (int k = 0; k < 3; ++k) words[k] = Load32(&draw.vertex_data[offset + i * stride + 4 * k]);
      std::memcpy(xyz, words, 12);
      std::memcpy(mapped + i * 12, words, 12);
      for (int k = 0; k < 3; ++k) {
        low[k] = std::min(low[k], xyz[k]);
        high[k] = std::max(high[k], xyz[k]);
      }
    }
    std::copy_n(low, 3, mesh->low);
    std::copy_n(high, 3, mesh->high);
    std::memcpy(mapped + vertex_bytes, indices.data(), indices.size() * 2);
    mesh->data->Unmap(0, nullptr);
    mesh->geometry = Geometry(draw.vertex_count, UINT(indices.size()), cut_out.slot != 0);
    mesh->geometry.Triangles.VertexBuffer.StartAddress = mesh->data->GetGPUVirtualAddress();
    mesh->geometry.Triangles.IndexBuffer = mesh->data->GetGPUVirtualAddress() + vertex_bytes;
    const auto inputs = Inputs(&mesh->geometry, 1, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info;
    device_->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    mesh->scratch_size = info.ScratchDataSizeInBytes;
    mesh->structure = Create(info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                             D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (cut_out.slot) mesh->coordinates = Coordinates(draw, indices);
    mesh->address = address;
    mesh->bytes = uint32_t(draw.vertex_data.size());
    mesh->content = content;
  }
  if (!mesh->structure) return;
  if (level && mesh->last_frame == frame_ && mesh->level) return;  // drawn in several passes
  mesh->cut_out = cut_out;
  mesh->last_frame = frame_;
  mesh->level |= level;
  ++(level ? level_drawn_ : moving_);
  AddInstance(*mesh, view_from_model, level ? kLevelMask : kMovingMask);
  if (!level) {
    placed_.push_back({key, {}});
    std::memcpy(placed_.back().second.data(), view_from_model, 64);
  }
}

uint32_t NativeShadows::AddSkinned(const CapturedDraw& draw, const CutOut& cut_out) {
  if (!Usable(draw)) return UINT32_MAX;
  const std::vector<uint16_t> indices = Triangles(draw);
  const uint32_t at = skinned_bytes_;
  skinned_bytes_ += draw.vertex_count * 12;
  skinned_geometry_.push_back(Geometry(draw.vertex_count, UINT(indices.size()), cut_out.slot != 0));
  skinned_geometry_.back().Triangles.VertexBuffer.StartAddress = at;
  skinned_geometry_.back().Triangles.IndexBuffer = skinned_indices_.size() * 2;
  skinned_indices_.insert(skinned_indices_.end(), indices.begin(), indices.end());
  skinned_casters_.push_back({uint32_t(coordinates_.size() * 4), cut_out.slot, cut_out.sampler, cut_out.cut});
  if (cut_out.slot) {
    const std::vector<float> coordinates = Coordinates(draw, indices);
    coordinates_.insert(coordinates_.end(), coordinates.begin(), coordinates.end());
  }
  ++moving_;
  return at;
}

ID3D12Resource* NativeShadows::SkinnedVertices() {
  Fit(skinned_vertices_, std::max(skinned_bytes_, 256u), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
  return skinned_vertices_.resource.Get();
}

void NativeShadows::AddUnseen(const float view_from_world[16], const float world_from_view[16],
                              const float projection[16], const float sun_in_world[3]) {
  // Another level: another sun, or nothing of what was there before.
  const float same_sun = level_sun_[0] * sun_in_world[0] + level_sun_[1] * sun_in_world[1] +
                         level_sun_[2] * sun_in_world[2];
  bool known = false;
  for (const auto& [key, mesh] : meshes_) known |= mesh->level && mesh->last_frame == frame_ && mesh->built;
  const bool other_level = same_sun < 0.9998f || !known;
  std::memcpy(level_sun_, sun_in_world, sizeof(level_sun_));
  const uint8_t* memory = rex::system::kernel_state()->memory()->physical_membase();
  // shortcut: a level mesh the game removes while it is out of sight keeps its shadow until its memory
  // is used again; look at the game's own scene graph if that shows.
  auto gone = [&](const Mesh& mesh) {
    return other_level || size_t(mesh.address) + mesh.bytes > 0x20000000u ||
           Content(memory + mesh.address, mesh.bytes) != mesh.content;
  };
  std::erase_if(meshes_, [&](const auto& entry) {
    const Mesh& mesh = *entry.second;
    return mesh.level && mesh.last_frame != frame_ && gone(mesh);
  });
  for (const auto& [key, mesh] : meshes_) {
    if (!mesh->level || mesh->last_frame == frame_) continue;
    ++unseen_;
    AddInstance(*mesh, view_from_world, kLevelMask);
  }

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
  std::erase_if(things_, [&](const Thing& thing) {
    if (thing.last_frame == frame_) return false;
    const auto found = meshes_.find(thing.mesh);
    if (thing.frames < 3 || found == meshes_.end() || gone(*found->second)) return true;
    Mesh& mesh = *found->second;
    const std::array<float, 16> view = Product(thing.world_from_model.data(), view_from_world);
    // The game draws whatever has a corner of its box in the picture (none of 1905 drawn meshes in 17
    // saved frames was outside): this one is not there any more, like a gate that has opened.
    bool outside[5] = {true, true, true, true, true};
    for (int corner = 0; corner < 8; ++corner) {
      float at[3];
      for (int k = 0; k < 3; ++k) {
        at[k] = view[12 + k];
        for (int i = 0; i < 3; ++i) at[k] += (corner >> i & 1 ? mesh.high : mesh.low)[i] * view[i * 4 + k];
      }
      const float x = at[0] * projection[0], y = at[1] * projection[5], w = -at[2];
      const bool past[5] = {x > w, x < -w, y > w, y < -w, w < 0};
      for (int side = 0; side < 5; ++side) outside[side] &= past[side];
    }
    if (std::none_of(outside, outside + 5, [](bool all) { return all; })) return true;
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

void NativeShadows::Trace(ID3D12GraphicsCommandList4* list, const float projection[16], const float to_sun[3],
                          D3D12_GPU_DESCRIPTOR_HANDLE samplers, bool check) {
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
    all.structure = skinned_structure_.resource;
    AddInstance(all, kIdentity, kMovingMask);
    casters_.pop_back();  // each has its own
    casters_.insert(casters_.end(), skinned_casters_.begin(), skinned_casters_.end());
    transition(skinned_vertices_.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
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
  const D3D12_GPU_VIRTUAL_ADDRESS coordinates =
      Put(coordinate_buffer_, coordinates_.data(), coordinates_.size() * 4);
  if (!scene.InstanceDescs || !casters || !coordinates ||
      !Fit(scene_, info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, kStructure) ||
      !Fit(scratch_, scratch, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON)) {
    return;
  }

  for (const auto& [key, mesh] : meshes_) {
    if (mesh->built || !mesh->structure) continue;
    Build(list, Inputs(&mesh->geometry, 1, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE),
          mesh->structure->GetGPUVirtualAddress(), scratch_at);
    mesh->built = true;
  }
  if (skinned.NumDescs) {
    Build(list, skinned, skinned_structure_.resource->GetGPUVirtualAddress(), scratch_at);
  }
  written();
  Build(list, scene, scene_.resource->GetGPUVirtualAddress(), scratch_at);
  written();

  struct {
    float projection[2], depth_terms[2], to_sun[3], sun_radius;
    UINT size[2], mode;
  } constants = {{projection[0], projection[5]}, {projection[10], projection[14]},
                 {to_sun[0], to_sun[1], to_sun[2]}, kSunRadius, {width_, height_}, check ? 2u : 0u};
  auto slot = [&](UINT index) {
    D3D12_GPU_DESCRIPTOR_HANDLE handle = heap_->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += UINT64(index) * device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return handle;
  };
  constexpr auto kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                 kShow = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  list->SetComputeRootSignature(root_signature_.Get());
  list->SetPipelineState(pipeline_.Get());
  list->SetComputeRoot32BitConstants(0, 11, &constants, 0);
  list->SetComputeRootShaderResourceView(1, scene_.resource->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(2, casters);
  list->SetComputeRootShaderResourceView(3, coordinates);
  list->SetComputeRootDescriptorTable(4, slot(first_slot_ + kDepthSlot));
  list->SetComputeRootDescriptorTable(6, slot(0));
  list->SetComputeRootDescriptorTable(7, samplers);
  transition(result_.Get(), kShow, kWrite);
  if (!check) {
    list->SetComputeRootDescriptorTable(5, slot(first_slot_ + kTracedTargetSlot));
    list->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
    transition(traced_.Get(), kWrite, kRead);
    list->SetComputeRoot32BitConstant(0, 1, 10);
  }
  list->SetComputeRootDescriptorTable(5, slot(first_slot_ + kResultTargetSlot));
  list->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
  if (!check) transition(traced_.Get(), kRead, kWrite);
  transition(result_.Get(), kWrite, kShow);
}

#endif
