#include "render_numbers.h"

#include <memory>
#include <string>

#include <imgui.h>
#include <rex/cvar.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>

#include "hooks/native_renderer.h"

REXCVAR_DEFINE_BOOL(native_renderer_numbers, false, "Graphics",
                    "Shows the native renderer's frame rate and what each part of a picture costs, at the right edge")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace giantsrecomp {
namespace {

class NumbersOverlay final : public rex::ui::ImGuiDialog {
 public:
  explicit NumbersOverlay(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (!REXCVAR_GET(native_renderer_numbers)) return;
    std::string text = NativeRendererNumbers();
    if (text.empty()) text = "The new renderer has drawn nothing yet.";
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##render_numbers", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const float scale = io.DisplaySize.y / 1080.0f, size = 18.0f * scale, pad = 8.0f * scale;
    const ImVec2 extent = ImGui::GetFont()->CalcTextSizeA(size, 10000.0f, 0.0f, text.c_str());
    const ImVec2 at{io.DisplaySize.x - extent.x - 2 * pad, 2 * pad};
    list->AddRectFilled({at.x - pad, at.y - pad}, {at.x + extent.x + pad, at.y + extent.y + pad}, IM_COL32(0, 0, 0, 170), 4 * scale);
    list->AddText(ImGui::GetFont(), size, at, IM_COL32(255, 255, 255, 235), text.c_str());
    ImGui::End();
  }
};

rex::ui::ImGuiDrawer* g_drawer = nullptr;
std::unique_ptr<NumbersOverlay> g_overlay;  // UI thread only; made at the first use, a dialog has the UI painted always

void Follow() {
  if (!g_overlay && g_drawer && REXCVAR_GET(native_renderer_numbers)) g_overlay = std::make_unique<NumbersOverlay>(g_drawer);
}

}  // namespace

void RegisterRenderNumbers(rex::ui::ImGuiDrawer* drawer) {
  g_drawer = drawer;
  // Settings are changed in the menu, on the UI thread.
  rex::cvar::RegisterChangeCallback("native_renderer_numbers", [](std::string_view, std::string_view) { Follow(); });
  Follow();
}

void ShutdownRenderNumbers() {
  g_overlay.reset();
  g_drawer = nullptr;
}

}  // namespace giantsrecomp
