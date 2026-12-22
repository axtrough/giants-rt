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
  for (UINT y = 0; file && y < desc.Height; ++y) std::fwrite(data + y * size_t(to.PlacedFootprint.Footprint.RowPitch), 8, size_t(desc.Width), file);
  return file && !std::fclose(file);
}

}  // namespace

int main(int count, char** arguments) {
  if (count < 3) return std::puts("replay <frame> <picture.bmp> [setting=value ...]"), 1;
  bool debugged = false;
  int frames = 1, only = -1, skip = -1, hide_first = -1, hide_last = -1;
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
    if (text.starts_with("caching=")) FLAG_native_renderer_caching = value == "1";  // the same
    if (text.starts_with("hdr=")) rex::ui::d3d12::hdr_on = value == "1";  // also writes <picture.bmp>.half: four floats of 16 bits a pixel
    if (text.starts_with("booleans=")) booleans = uint32_t(std::stoul(value, nullptr, 16));
    if (text.starts_with("frames=")) frames = std::stoi(value);  // the light needs some to settle
    if (text.starts_with("only=")) only = std::stoi(value);
    if (text.starts_with("skip=")) skip = std::stoi(value);
    if (text.starts_with("again=")) {
      hide_first = std::stoi(value);
      hide_last = std::stoi(value.substr(value.find('-') + 1));
    }
  }
  CapturedFrame frame = {};
  if (!ReadDraws(arguments[1], frame.draws)) return std::puts("no such frame"), 1;
  if (only >= 0) frame.draws = {frame.draws.at(only)};
  if (skip >= 0) frame.draws.erase(frame.draws.begin() + skip);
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
  FLAG_native_renderer_shot = "";
  CapturedFrame again[3];  // the renderer adds to it, and looks at it until the next one is there
  for (int i = 1; i < frames; ++i) {
    again[i % 3] = frame;
    renderer.Render(again[i % 3]);
  }
  FLAG_native_renderer_shot = arguments[2];
  renderer.Render(frame);
  if (rex::ui::d3d12::Hdr() && !SaveHalves(renderer.device(), rex::ui::d3d12::other_picture, arguments[2] + std::string(".half"))) std::puts("no .half");
  report();
}
