// Setting up the picture for an HDR screen, a step at a time: its brightest light, white, dark parts.
#pragma once

#include <filesystem>

namespace rex::ui {
class ImGuiDrawer;
}

namespace giantsrecomp {

void RegisterHdrCalibration(rex::ui::ImGuiDrawer* drawer, const std::filesystem::path& settings_path);
void OpenHdrCalibration();
void ShutdownHdrCalibration();

}  // namespace giantsrecomp
