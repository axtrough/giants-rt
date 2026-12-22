// The native renderer's numbers over the picture: frame rate, sizes, what each part of a picture costs.
#pragma once

namespace rex::ui {
class ImGuiDrawer;
}

namespace giantsrecomp {

void RegisterRenderNumbers(rex::ui::ImGuiDrawer* drawer);
void ShutdownRenderNumbers();

}  // namespace giantsrecomp
