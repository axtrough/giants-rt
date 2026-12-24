// Saves of the whole game (hooks/save_state.h) as files with a picture: quick saves, autosaves, the player's own, and the
// menu that lists them. The game's own save files stay what they are.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace rex::ui {
class ImGuiDrawer;
class ImmediateDrawer;
class WindowedAppContext;
}  // namespace rex::ui

namespace giantsrecomp {

void InstallSaves(const std::filesystem::path& user_data_root);
void RegisterSavesMenu(rex::ui::ImGuiDrawer* drawer, rex::ui::ImmediateDrawer* immediate_drawer, rex::ui::WindowedAppContext* app);
void ShutdownSaves();

// Any thread. The last one is the newest save that the player made.
void QuickSave();
void LoadLastSave();
void OpenSavesMenu();

// The game's main thread, once a frame, where a state can be taken (where_hook.cpp). While the menu is open it does not
// return: the game holds still. `level` is empty where there is nothing to save; `place`: the player's.
void SavesStep(uint8_t* base, const std::string& level, const float place[3]);

}  // namespace giantsrecomp
