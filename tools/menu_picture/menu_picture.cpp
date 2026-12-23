// Draws the settings menu to pictures, without the game: the real menu, painted by the processor.
//   menu_picture <rom folder or ""> <settings file> <out folder> <width>x<height> <page>[,<row>][,ask|turn|open] ...
// Build it with build.bat here, after the game (it links the game's object files).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
#include <imgui.h>
#include <imgui_internal.h>
#include <rex/audio/downmix.h>
#include <rex/cvar.h>
#include <rex/input/device.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>
#include <rex/ui/presenter.h>
#include <rex/ui/immediate_drawer.h>
#define private public
#include <rex/ui/imgui_drawer.h>
#undef private
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/keybinds.h>
#include "portal_rex/portal_menu_input.h"
#define private public
#define protected public
#include "../../src/menu/settings_menu.cpp"
#undef private
#undef protected
#include "game/game_fonts.h"
#include "settings_pages.h"

// What only the whole game has: of its settings, if there, a list next to the program (REXCVAR_DEFINE_... lines).
#if __has_include("cvars.inc")
#include "cvars.inc"
#endif
namespace giantsrecomp {
void OpenHdrCalibration() {}
void SavePlace() {}
void GoToSavedPlace() {}
}  // namespace giantsrecomp
unsigned NativeRendererVendor() { return 0x1002; }
struct PPCFuncMapping {
  size_t guest;
  void* host;
};
extern PPCFuncMapping PPCFuncMappings[];
PPCFuncMapping PPCFuncMappings[1] = {};

namespace {
struct Canvas {
  int w, h;
  std::vector<float> rgb;
  const uint8_t* font;
  int fw, fh;
  float Font(float u, float v) const {  // its alpha, bilinear
    const float x = u * float(fw) - 0.5f, y = v * float(fh) - 0.5f;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    auto at = [&](int i, int j) { return float(font[(std::clamp(j, 0, fh - 1) * fw + std::clamp(i, 0, fw - 1)) * 4 + 3]) / 255.0f; };
    const float fx = x - float(x0), fy = y - float(y0);
    return (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
  }
  void Triangle(const ImDrawVert& a, const ImDrawVert& b, const ImDrawVert& c, const ImVec4& clip) {
    const float area = (b.pos.x - a.pos.x) * (c.pos.y - a.pos.y) - (b.pos.y - a.pos.y) * (c.pos.x - a.pos.x);
    if (area == 0) return;
    const int x0 = std::max(int(std::max(std::min({a.pos.x, b.pos.x, c.pos.x}), clip.x)), 0), x1 = std::min(int(std::ceil(std::min(std::max({a.pos.x, b.pos.x, c.pos.x}), clip.z))), w);
    const int y0 = std::max(int(std::max(std::min({a.pos.y, b.pos.y, c.pos.y}), clip.y)), 0), y1 = std::min(int(std::ceil(std::min(std::max({a.pos.y, b.pos.y, c.pos.y}), clip.w))), h);
    const ImVec4 ca = ImGui::ColorConvertU32ToFloat4(a.col), cb = ImGui::ColorConvertU32ToFloat4(b.col), cc = ImGui::ColorConvertU32ToFloat4(c.col);
    const bool flat = a.uv.x == b.uv.x && a.uv.x == c.uv.x && a.uv.y == b.uv.y && a.uv.y == c.uv.y;
    // Pixels on a shared edge belong to one of the two triangles only.
    auto top_left = [&](const ImDrawVert& p, const ImDrawVert& q) { const float dy = (q.pos.y - p.pos.y) * area, dx = (q.pos.x - p.pos.x) * area; return dy < 0 || (dy == 0 && dx > 0); };
    const bool own_a = top_left(b, c), own_b = top_left(c, a), own_c = top_left(a, b);
    for (int y = y0; y < y1; ++y) {
      for (int x = x0; x < x1; ++x) {
        const float px = float(x) + 0.5f, py = float(y) + 0.5f;
        const float wa = ((b.pos.x - px) * (c.pos.y - py) - (b.pos.y - py) * (c.pos.x - px)) / area;
        const float wb = ((c.pos.x - px) * (a.pos.y - py) - (c.pos.y - py) * (a.pos.x - px)) / area;
        const float wc = 1 - wa - wb;
        if (wa < 0 || wb < 0 || wc < 0 || (wa == 0 && !own_a) || (wb == 0 && !own_b) || (wc == 0 && !own_c)) continue;
        float alpha = ca.w * wa + cb.w * wb + cc.w * wc;
        if (!flat) alpha *= Font(a.uv.x * wa + b.uv.x * wb + c.uv.x * wc, a.uv.y * wa + b.uv.y * wb + c.uv.y * wc);
        float* to = &rgb[size_t(y * w + x) * 3];
        const float col[3] = {ca.x * wa + cb.x * wb + cc.x * wc, ca.y * wa + cb.y * wb + cc.y * wc, ca.z * wa + cb.z * wb + cc.z * wc};
        for (int k = 0; k < 3; ++k) to[k] += (col[k] - to[k]) * alpha;
      }
    }
  }
  void Save(const std::string& path) const {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) return;
    std::fprintf(file, "P6 %d %d 255\n", w, h);
    for (float v : rgb) std::fputc(int(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f), file);
    std::fclose(file);
  }
};
}  // namespace

int main(int count, char** arguments) {
  using namespace skylanders;
  if (count < 6) return std::puts("menu_picture <rom folder> <settings file> <out folder> <width>x<height> <page>[,<row>][,ask|turn|open] ..."), 1;
  int w = 0, h = 0;
  std::sscanf(arguments[4], "%dx%d", &w, &h);
  if (*arguments[1]) SetGameFonts(giantsrecomp::LoadGameFonts(arguments[1]));
  ImGuiContext* context = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {float(w), float(h)};
  menu_draw::AddFonts(io.Fonts);
  uint8_t* font;
  int fw, fh;
  io.Fonts->GetTexDataAsRGBA32(&font, &fw, &fh);
  // The drawer without a window: only what a dialog asks of it.
  std::vector<uint64_t> room(sizeof(rex::ui::ImGuiDrawer) / 8 + 1);
  auto* const drawer = reinterpret_cast<rex::ui::ImGuiDrawer*>(room.data());
  drawer->internal_state_ = context;
  drawer->dialogs_.push_back(nullptr);
  g_state.pages = giantsrecomp::BuildSettingsPages([] {});
  g_state.config_path = arguments[2];
  if (FILE* file = std::fopen(arguments[2], "r")) {
    for (char line[512]; std::fgets(line, sizeof(line), file);) {
      char name[128], value[256];
      if (std::sscanf(line, " %127[a-z0-9_] = \"%255[^\"]\"", name, value) == 2 || std::sscanf(line, " %127[a-z0-9_] = %255[^ #\r\n]", name, value) == 2) rex::cvar::SetFlagByName(name, value);
    }
    std::fclose(file);
  }
  for (int n = 5; n < count; ++n) {
    std::stringstream words(arguments[n]);
    std::string page, word;
    std::getline(words, page, ',');
    size_t row = 0;
    bool ask = false, turn = false, open = false;
    while (std::getline(words, word, ',')) {
      ask |= word == "ask";
      turn |= word == "turn";
      open |= word == "open";
      if (std::isdigit(uint8_t(word[0]))) row = size_t(std::stoul(word));
    }
    SettingsMenuDialog menu(drawer, nullptr, nullptr, false);
    for (size_t i = 0; i < g_state.pages.size(); ++i) {
      if (g_state.pages[i].en == page) menu.page_ = i;
    }
    menu.row_ = row;
    menu.confirm_ = ask;
    if (!open) menu.open_time_ -= std::chrono::seconds(2);
    if (turn) menu.turn_ = std::fmod(float(menu.page_) + float(g_state.pages.size()) - 0.4f, float(g_state.pages.size()));
    for (int frame = 0; frame < (turn || open ? 2 : 6); ++frame) {
      io.DeltaTime = 0.03f;
      ImGui::NewFrame();
      menu.OnDraw(io);
      ImGui::Render();
    }
    Canvas canvas{w, h, std::vector<float>(size_t(w * h) * 3, 0.34f), font, fw, fh};
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {  // something behind it: sky over grass
        const float t = float(y) / float(h);
        const float back[3] = {t < 0.55f ? 0.55f : 0.36f, t < 0.55f ? 0.72f : 0.50f, t < 0.55f ? 0.92f : 0.20f};
        std::copy_n(back, 3, &canvas.rgb[size_t(y * w + x) * 3]);
      }
    }
    // Or a picture of the game: behind.rgb in the out folder, of the same size, three bytes a pixel.
    if (FILE* file = std::fopen((std::string(arguments[3]) + "/behind.rgb").c_str(), "rb")) {
      std::vector<uint8_t> behind(canvas.rgb.size());
      if (std::fread(behind.data(), 1, behind.size(), file) == behind.size()) {
        std::transform(behind.begin(), behind.end(), canvas.rgb.begin(), [](uint8_t value) { return float(value) / 255.0f; });
      }
      std::fclose(file);
    }
    const ImDrawData* data = ImGui::GetDrawData();
    int triangles = 0;
    for (const ImDrawList* list : data->CmdLists) {
      for (const ImDrawCmd& cmd : list->CmdBuffer) {
        for (unsigned i = 0; i < cmd.ElemCount; i += 3, ++triangles) {
          const ImDrawIdx* at = &list->IdxBuffer[int(cmd.IdxOffset + i)];
          const ImDrawVert* v = &list->VtxBuffer[int(cmd.VtxOffset)];
          canvas.Triangle(v[at[0]], v[at[1]], v[at[2]], cmd.ClipRect);
        }
      }
    }
    std::string name = arguments[n];
    std::replace(name.begin(), name.end(), ' ', '_');
    canvas.Save(std::string(arguments[3]) + "/" + name + ".ppm");
    std::printf("%s: %d triangles\n", arguments[n], triangles);
    menu.done_ = true;
  }
  std::fflush(stdout);
  std::_Exit(0);
}
