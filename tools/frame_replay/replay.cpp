// Draws a frame saved by the native renderer (native_renderer_shot writes it next to the picture)
// without the game, with the renderer's own code, and the .passes and .ramp files beside it if there are any:
//   replay <frame> <picture.bmp> [setting=value ...] [only=<draw>] [skip=<draw>]
//     [again=<first>-<last>]
// Settings: maps (folder), shaders (folder), view (see native_renderer_view), booleans (all words, for "GNF2" frames,
// which don't have them). again: draws the frame three times, then once more without those draws, as
// if they were out of sight; the picture is the last one.
//
// Build, in this folder:
//   clang++ -std=c++20 -O2 -D_CRT_SECURE_NO_WARNINGS -I. replay.cpp ../../src/hooks/shader_translator.cpp
//     ../../src/hooks/native_shadows.cpp ../../src/hooks/native_upscaler.cpp
//     -o replay.exe -ld3d12 -ldxgi -ld3dcompiler -luser32

#define NOMINMAX
#include <windows.h>
#undef GetMessage

// The window stays hidden.
#define ShowWindow(window, how) ShowWindow(window, SW_HIDE)
#include "../../src/hooks/native_renderer.cpp"
extern int32_t FLAG_native_renderer_rays;  // in native_shadows.cpp
extern int32_t FLAG_native_renderer_mirrors;  // the same
extern double FLAG_native_renderer_shadow_softness;

namespace native_capture {
FrameCapture& FrameCapture::Get() {
  static FrameCapture capture;
  return capture;
}
bool FrameCapture::TakeFrame(CapturedFrame&, int) { return false; }
}  // namespace native_capture

namespace {

std::vector<uint8_t> file_data;
size_t file_at = 0;

void Read(void* out, size_t bytes) {
  if (file_at + bytes > file_data.size()) {
    std::puts("the frame is cut short");
    std::exit(1);
  }
  std::memcpy(out, &file_data[file_at], bytes);
  file_at += bytes;
}

template <typename T>
void Read(std::vector<T>& out, size_t count) {
  out.resize(count);
  Read(out.data(), count * sizeof(T));
}

uint32_t booleans = ~0u;  // of frames that don't have them

bool ReadDraws(const std::string& path, std::vector<CapturedDraw>& draws) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (!file) return false;
  file_at = 0;
  std::fseek(file, 0, SEEK_END);
  file_data.resize(std::ftell(file));
  std::fseek(file, 0, SEEK_SET);
  if (std::fread(file_data.data(), 1, file_data.size(), file) != file_data.size()) std::exit(1);
  std::fclose(file);

  uint32_t head[2];
  Read(head, sizeof(head));
  const bool with_depth_range = head[0] == 0x34464E47;
  const bool with_booleans = with_depth_range || head[0] == 0x33464E47;
  if (!with_booleans && head[0] != 0x32464E47) return false;
  for (uint32_t n = 0; n < head[1]; ++n) {
    CapturedDraw draw = {};
    uint32_t words[19];
    Read(words, sizeof(words));
    draw.format.stride = words[0];
    draw.vertex_count = words[4];
    draw.primitive_count = words[5];
    draw.first_index = words[6];
    draw.index_count = words[7];
    draw.primitive_type = words[8];
    draw.depth_control = words[9];
    draw.blend_control = words[10];
    draw.color_control = words[11];
    draw.mode_control = words[12];
    draw.color_mask = words[13];
    draw.surface_info = words[14];
    draw.color_info = words[15];
    draw.format.first_stream_stride = words[16];
    Read(&draw.alpha_ref, 4);
    Read(draw.projection, 64);
    Read(draw.view, 64);
    Read(draw.model, 64);
    Read(draw.fetch_constants, 192);
    std::fill(std::begin(draw.booleans), std::end(draw.booleans), booleans);
    if (with_booleans) Read(draw.booleans, sizeof(draw.booleans));
    draw.depth_scale = 1;
    if (with_depth_range) {
      Read(&draw.depth_scale, 4);
      Read(&draw.depth_offset, 4);
    }
    for (uint32_t i = 0; i < words[1]; ++i) {
      uint32_t e[4];
      Read(e, sizeof(e));
      draw.format.elements.push_back({uint8_t(e[0]), uint8_t(e[1]), uint8_t(e[2]), uint16_t(e[3])});
    }
    Read(draw.constants, 2048);
    Read(draw.vertex_shader, words[17]);
    Read(draw.pixel_shader, words[18]);
    Read(draw.vertex_data, words[2]);
    Read(draw.index_data, words[3]);
    const size_t address = _byteswap_ulong(draw.fetch_constants[95 * 2]) & 0x1FFFFFFC;
    if (address + draw.vertex_data.size() <= 0x20000000) {
      std::memcpy(rex::system::kernel_state()->memory()->physical_membase() + address, draw.vertex_data.data(),
                  draw.vertex_data.size());
    }
    for (uint32_t i = 0; i < native_capture::kSamplers; ++i) {
      if ((_byteswap_ulong(draw.fetch_constants[i * 6]) & 3) != 2) continue;
      for (int k = 0; k < 6; ++k) {
        draw.texture_fetch[i][k] = _byteswap_ulong(draw.fetch_constants[i * 6 + k]);
      }
    }
    draws.push_back(std::move(draw));
  }
  while (file_at < file_data.size()) {
    uint32_t fetch[6], words[5];
    Read(fetch, sizeof(fetch));
    Read(words, sizeof(words));
    const TextureInfo info(fetch);
    std::vector<uint8_t> row;
    for (uint32_t y = 0; y < words[4]; ++y) {
      Read(row, words[3]);
      info.PutRow(y, row.data());
    }
  }
  return true;
}

// Moves what the draw shows in view space. The shaders have the matrices once more, among their constants.
void Move(CapturedDraw& draw, const float change[16]) {
  if (!draw.projection[11]) return;
  // To the view and to clip space, from the model and from the world; from the view to the world, its columns.
  float old[5][16], now[5][16];
  auto find = [&](float to[5][16]) {
    float back[16] = {};
    Invert(draw.view, back);
    for (int i = 0; i < 16; ++i) to[4][i] = back[i % 4 * 4 + i / 4];
    Multiply(draw.model, draw.view, to[0]);
    std::copy_n(draw.view, 16, to[1]);
    Multiply(to[0], draw.projection, to[2]);
    Multiply(to[1], draw.projection, to[3]);
  };
  find(old);
  float before[16];
  std::copy_n(draw.view, 16, before);
  Multiply(before, change, draw.view);
  find(now);
  for (size_t at = 0; at + 16 <= 1024; at += 4) {  // the vertex shader's
    float there[16];
    for (int i = 0; i < 16; ++i) there[i] = std::bit_cast<float>(_byteswap_ulong(draw.constants[at + i]));
    for (int m = 4; m >= 0; --m) {
      // The third column, depth, may have another range.
      bool same = true;
      for (int i = 0; i < 16 && same; ++i) same = (m < 4 && i % 4 == 2) || (m == 4 && i > 11) || std::fabs(there[i] - old[m][i]) <= 1e-3f * (1 + std::fabs(old[m][i]));
      if (!same) continue;
      for (int i = 0; i < (m < 4 ? 16 : 12); ++i) draw.constants[at + i] = _byteswap_ulong(std::bit_cast<uint32_t>(now[m][i]));
      at += m < 4 ? 12 : 8;
      break;
    }
  }
}

// Puts the camera elsewhere. A frame saved with native_renderer_whole 1 has all of the level.
void Look(CapturedFrame& frame, const float camera[5]) {
  std::map<std::array<float, 16>, int> views;  // the level's: the one most meshes have
  for (const CapturedDraw& draw : frame.draws) {
    std::array<float, 16> view;
    Multiply(draw.model, draw.view, view.data());
    if (draw.projection[11] && !draw.format.first_stream_stride) ++views[view];
  }
  const auto level = std::max_element(views.begin(), views.end(), [](auto& a, auto& b) { return a.second < b.second; });
  float world_from_view[16], view[16], change[16];
  if (level == views.end() || !Invert(level->first.data(), world_from_view)) return;
  const float around = camera[3] * 0.01745329f, up = camera[4] * 0.01745329f;
  const float back[3] = {-std::sin(around) * std::cos(up), -std::sin(up), -std::cos(around) * std::cos(up)};
  const float side[3] = {-std::cos(around), 0, std::sin(around)};
  const float top[3] = {back[1] * side[2] - back[2] * side[1], back[2] * side[0] - back[0] * side[2], back[0] * side[1] - back[1] * side[0]};
  const float* const axes[3] = {side, top, back};
  for (int i = 0; i < 16; ++i) view[i] = i == 15;
  for (int k = 0; k < 3; ++k) {
    for (int i = 0; i < 3; ++i) {
      view[i * 4 + k] = axes[k][i];
      view[12 + k] -= camera[i] * axes[k][i];
    }
  }
  Multiply(world_from_view, view, change);
  for (CapturedDraw& draw : frame.draws) Move(draw, change);
}

// The picture for the game's window as it is, from the common state.
bool SaveHalves(ID3D12Device* device, ID3D12Resource* picture, const std::string& path) {
  if (!picture) return false;
  const D3D12_RESOURCE_DESC desc = picture->GetDesc();
  D3D12_TEXTURE_COPY_LOCATION to = {}, from = {picture};
  UINT64 bytes;
  device->GetCopyableFootprints(&desc, 0, 1, 0, &to.PlacedFootprint, nullptr, nullptr, &bytes);
  const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_READBACK};
  D3D12_RESOURCE_DESC buffer_desc = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  ComPtr<ID3D12Resource> buffer;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  const D3D12_COMMAND_QUEUE_DESC queue_desc = {};
  const uint8_t* data;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer))) ||
      FAILED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))) ||
      FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
      FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))) ||
      FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
    return false;
  }
  to.pResource = buffer.Get();
  to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  list->Close();
  ID3D12CommandList* lists[] = {list.Get()};
  queue->ExecuteCommandLists(1, lists);
  queue->Signal(fence.Get(), 1);
  fence->SetEventOnCompletion(1, nullptr);
  if (FAILED(buffer->Map(0, nullptr, reinterpret_cast<void**>(const_cast<uint8_t**>(&data))))) return false;
  FILE* file = std::fopen(path.c_str(), "wb");
  for (UINT y = 0; file && y < desc.Height; ++y) std::fwrite(data + y * size_t(to.PlacedFootprint.Footprint.RowPitch), desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4, size_t(desc.Width), file);
  return file && !std::fclose(file);
}

}  // namespace

int main(int count, char** arguments) {
  if (count < 3) return std::puts("replay <frame> <picture.bmp> [setting=value ...]"), 1;
  bool debugged = false;
  float pan = 0, walk = 0, back = 0, camera[5] = {};  // the camera: a place in the level, and where it looks in degrees: around, up
  bool moved = false;
  std::set<int> skip;
  int frames = 1, film = 1, only = -1, hide_first = -1, hide_last = -1;
  FLAG_native_renderer_shot = arguments[2];
  for (int i = 3; i < count; ++i) {
    const std::string text = arguments[i], value = text.substr(text.find('=') + 1);
    if (text.starts_with("maps=")) FLAG_native_renderer_maps = value;
    if (text.starts_with("shaders=")) FLAG_native_renderer_shaders = value;
    if (text.starts_with("view=")) FLAG_native_renderer_view = std::stoi(value);
    if (text.starts_with("upscaled=")) FLAG_native_renderer_upscaled = std::stoi(value);  // texture_packs in the current folder
    if (text.starts_with("debug=")) debugged = value == "1";
    if (text.starts_with("fsr=")) FLAG_native_renderer_fsr = std::stoi(value);  // its libraries beside replay.exe
    if (text.starts_with("regeneration=")) FLAG_native_renderer_regeneration = value == "1";  // the same
    if (text.starts_with("generation=")) FLAG_native_renderer_generation = value == "1";  // also writes <picture.bmp>.between and .handed: 10 bits a colour, as raw
    if (text.starts_with("caching=")) FLAG_native_renderer_caching = value == "1";  // the same
    if (text.starts_with("rays=")) FLAG_native_renderer_rays = std::stoi(value);
    if (text.starts_with("mirrors=")) FLAG_native_renderer_mirrors = std::stoi(value);
    if (text.starts_with("softness=")) FLAG_native_renderer_shadow_softness = std::stod(value);
    if (text.starts_with("parallax=")) FLAG_native_renderer_parallax = value == "1";
    if (text.starts_with("glow=")) FLAG_native_renderer_glow = std::stod(value);
    if (text.starts_with("sharpness=")) FLAG_native_renderer_sharpness = std::stod(value);
    if (text.starts_with("hdr=")) rex::ui::d3d12::hdr_on = value == "1";  // also writes <picture.bmp>.half: four floats of 16 bits a pixel
    if (text.starts_with("booleans=")) booleans = uint32_t(std::stoul(value, nullptr, 16));
    if (text.starts_with("camera=")) moved = std::sscanf(value.c_str(), "%f,%f,%f,%f,%f", camera, camera + 1, camera + 2, camera + 3, camera + 4) == 5;
    if (text.starts_with("walk=")) walk = std::stof(value);  // the same for the figures
    if (text.starts_with("pan=")) pan = std::stof(value);  // how far the camera slides with each frame; the last one is the frame as it was
    if (text.starts_with("back=")) back = std::stof(value);  // with pan= and walk=: the last one is that part of a frame earlier, to compare .between with
    if (text.starts_with("frames=")) frames = std::stoi(value);  // the light needs some to settle
    if (text.starts_with("film=")) film = std::stoi(value);  // the last ones are kept each, as <picture.bmp>.<number>.bmp: to see what flickers
    if (text.starts_with("only=")) only = std::stoi(value);
    if (text.starts_with("skip=")) skip.insert(std::stoi(value));  // more than one: a figure is in the shadow map too
    if (text.starts_with("again=")) {
      hide_first = std::stoi(value);
      hide_last = std::stoi(value.substr(value.find('-') + 1));
    }
  }
  CapturedFrame frame = {};
  if (!ReadDraws(arguments[1], frame.draws)) return std::puts("no such frame"), 1;
  if (only >= 0) frame.draws = {frame.draws.at(only)};
  for (auto i = skip.rbegin(); i != skip.rend(); ++i) frame.draws.erase(frame.draws.begin() + *i);
  std::string beside = arguments[1];
  beside.resize(beside.rfind('.'));
  if (only < 0 && ReadDraws(beside + ".passes", frame.passes)) {
    if (FILE* file = std::fopen((beside + ".ramp").c_str(), "rb")) {
      frame.ramp.resize(256);
      frame.ramp.resize(std::fread(frame.ramp.data(), 4, 256, file));
      std::fclose(file);
    }
  }

  // debug=1: what D3D12 has to say, if Windows has its "Graphics Tools".
  Microsoft::WRL::ComPtr<ID3D12Debug> debug;
  if (debugged && SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
  wait_for_networks = true;
  Renderer renderer;
  if (!renderer.Initialize()) return 1;
  Microsoft::WRL::ComPtr<ID3D12InfoQueue> said;
  if (debug && SUCCEEDED(renderer.device()->QueryInterface(IID_PPV_ARGS(&said)))) said->SetMessageCountLimit(200);
  auto report = [&] {
    for (UINT64 i = 0; said && i < said->GetNumStoredMessages(); ++i) {
      SIZE_T bytes = 0;
      said->GetMessage(i, nullptr, &bytes);
      std::vector<char> text(bytes);
      auto* const message = reinterpret_cast<D3D12_MESSAGE*>(text.data());
      if (SUCCEEDED(said->GetMessage(i, message, &bytes)) && message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) std::printf("D3D12: %s\n", message->pDescription);
    }
  };
  if (hide_first >= 0) {
    FLAG_native_renderer_shot = "";
    for (int i = 0; i < 3; ++i) renderer.Render(frame);  // things have to stand still that long
    FLAG_native_renderer_shot = arguments[2];
    frame.draws.erase(frame.draws.begin() + hide_first,
                      frame.draws.begin() + std::min<size_t>(hide_last + 1, frame.draws.size()));
  }
  if (moved) Look(frame, camera);
  FLAG_native_renderer_shot = "";
  CapturedFrame whole = {};  // F7 saves it too: what is out of the picture throws light and shadows into it
  if (only < 0 && !moved && ReadDraws(beside + ".whole.frame", whole.draws)) {
    whole.whole = true;
    CapturedFrame wholes[3] = {whole, whole, whole};  // the renderer moves a low sky away in it: a second look found none, and the lamps went out
    for (CapturedFrame& one : wholes) renderer.Render(one);
  }
  CapturedFrame again[3];  // the renderer adds to it, and looks at it until the next one is there
  for (int i = 1; i <= frames; ++i) {
    if (i > frames - film) FLAG_native_renderer_shot = i == frames ? arguments[2] : arguments[2] + ("." + std::to_string(frames - i) + ".bmp");
    again[i % 3] = frame;
    for (CapturedDraw& draw : again[i % 3].draws) {
      const float change[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, pan * (frames - i + back), 0, 0, 1};
      if (pan) Move(draw, change);
      const bool figure = std::any_of(draw.format.elements.begin(), draw.format.elements.end(), [](const auto& e) { return e.usage == 6; });
      const float step[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, walk * (frames - i + back), 0, 0, 1};
      if (walk && figure) Move(draw, step);
    }
    renderer.Render(again[i % 3]);
  }
  if (rex::ui::d3d12::Hdr() && !SaveHalves(renderer.device(), rex::ui::d3d12::other_picture, arguments[2] + std::string(".half"))) std::puts("no .half");
  if (FLAG_native_renderer_generation && (!SaveHalves(renderer.device(), rex::ui::d3d12::other_between, arguments[2] + std::string(".between")) ||
                                          !SaveHalves(renderer.device(), rex::ui::d3d12::other_picture, arguments[2] + std::string(".handed")))) std::puts("no .between");
  report();
}
