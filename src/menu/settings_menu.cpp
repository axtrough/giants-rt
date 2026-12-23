// The skylanders-portal menus' settings menu (MIT, see thirdparty/skylanders-portal), with this game's own look: look.h.
#include "portal_rex/settings_menu.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <signal.h>
#include <unistd.h>
#include <SDL3/SDL.h>
#endif

#include <imgui.h>
#include <imgui_internal.h>
#include <rex/audio/downmix.h>
#include <rex/cvar.h>
#include <rex/input/device.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/windowed_app_context.h>

#include "look.h"
#include "portal_rex/input_pictures.h"
#include "portal_rex/menu_draw.h"
#include "portal_rex/portal_menu_input.h"
#include "portal_rex/problem_note.h"
#include "portal_rex/settings_file.h"

// The game's volume, 0-100 % (SwapForceRecomp #68: only Windows' mixer could turn a game down): the
// SDK's output gain (rexglue-sdk downmix.h SetOutputGain, which nothing else sets), applied at the
// start and while the row changes.
REXCVAR_DEFINE_INT32(game_volume, 100, "Audio", "The game's volume, 0-100 %").range(0, 100);
// The SDK's frame rate window (its debug overlay, F3) open from the start (Core of Light #28).
REXCVAR_DEFINE_BOOL(show_fps, false, "UI", "Shows the game's frame rate in the top left corner (F3 switches it too)");

namespace {

void ApplyGameVolume(int percent) {
  rex::audio::SetOutputGain(float(std::clamp(percent, 0, 100)) / 100.0f);
}

// The frame rate window on or off: the SDK's own key bind for it (bind_debug_overlay, F3 unless
// changed), pressed as a key press in the window would.
void ToggleFpsWindow() {
  std::string key = rex::cvar::GetFlagByName("bind_debug_overlay");
  if (key.empty()) key = "F3";
  if (const auto comma = key.find(','); comma != std::string::npos) key.resize(comma);
  rex::ui::KeyEvent event(nullptr, rex::ui::ParseVirtualKey(key), 1, false, false, false, false, false);
  rex::ui::ProcessKeyEvent(event);
}

}  // namespace

REXCVAR_DEFINE_UINT32(restart_wait_pid, 0, "Launcher",
                      "Set by F4's \"Spiel neu starten\": the new game waits for this process to end first");
REXCVAR_DEFINE_BOOL(started_by_launcher, false, "Launcher",
                    "Started by the Core of Light launcher: the settings menu leaves out the "
                    "Graphics page and the start-up settings, which the launcher sets");

namespace skylanders {
namespace look = giantsrecomp::look;
namespace {

using namespace menu_draw;
using rex::input::DeviceId;
using Clock = std::chrono::steady_clock;

bool g_german = false;

const std::string& Tr(const std::string& en, const std::string& de) {
  return g_german && !de.empty() ? de : en;
}
const char* Tr(const char* en, const char* de) { return g_german ? de : en; }

// What the menu does with one frame of input.
struct Actions {
  bool up = false, down = false, left = false, right = false;
  bool accept = false, back = false, prev_page = false, next_page = false, save = false;
};

// Edges and key repeat for one controller.
class PadReader {
 public:
  Actions Read(const rex::input::X_INPUT_GAMEPAD& pad) {
    Actions a;
    const uint16_t buttons = pad.buttons;
    auto pressed = [&](uint16_t bit) { return (buttons & bit) && !(prev_ & bit); };
    a.accept = pressed(rex::input::X_INPUT_GAMEPAD_A);
    a.save = pressed(rex::input::X_INPUT_GAMEPAD_Y);
    a.back = pressed(rex::input::X_INPUT_GAMEPAD_B) || pressed(rex::input::X_INPUT_GAMEPAD_START) ||
             (menu_input::IsActionChord(menu_input::ButtonAction::kSettingsMenu, buttons) &&
              !menu_input::IsActionChord(menu_input::ButtonAction::kSettingsMenu, prev_));
    const bool lt = pad.left_trigger > 128, rt = pad.right_trigger > 128;
    a.prev_page = pressed(rex::input::X_INPUT_GAMEPAD_LEFT_SHOULDER) || (lt && !prev_lt_);
    a.next_page = pressed(rex::input::X_INPUT_GAMEPAD_RIGHT_SHOULDER) || (rt && !prev_rt_);
    prev_lt_ = lt;
    prev_rt_ = rt;
    const float lx = float(int16_t(pad.thumb_lx)) / 32767.0f;
    const float ly = float(int16_t(pad.thumb_ly)) / 32767.0f;
    const bool dirs[4] = {
        (buttons & rex::input::X_INPUT_GAMEPAD_DPAD_UP) || ly > 0.55f,
        (buttons & rex::input::X_INPUT_GAMEPAD_DPAD_DOWN) || ly < -0.55f,
        (buttons & rex::input::X_INPUT_GAMEPAD_DPAD_LEFT) || lx < -0.55f,
        (buttons & rex::input::X_INPUT_GAMEPAD_DPAD_RIGHT) || lx > 0.55f,
    };
    bool* outs[4] = {&a.up, &a.down, &a.left, &a.right};
    const auto now = Clock::now();
    for (int i = 0; i < 4; ++i) {
      if (dirs[i] && !held_[i]) {
        *outs[i] = true;
        next_repeat_[i] = now + std::chrono::milliseconds(350);
      } else if (dirs[i] && now >= next_repeat_[i]) {
        *outs[i] = true;
        next_repeat_[i] = now + std::chrono::milliseconds(110);
      }
      held_[i] = dirs[i];
    }
    prev_ = buttons;
    return a;
  }

  static bool Released(const rex::input::X_INPUT_GAMEPAD& pad) {
    return uint16_t(pad.buttons) == 0 && pad.left_trigger < 30 && pad.right_trigger < 30;
  }

 private:
  uint16_t prev_ = 0;
  bool prev_lt_ = false, prev_rt_ = false;
  bool held_[4] = {};
  Clock::time_point next_repeat_[4]{};
};

Actions ReadKeyboard() {
  Actions a;
  auto key = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, true); };
  auto once = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
  a.up = key(ImGuiKey_UpArrow) || key(ImGuiKey_W);
  a.down = key(ImGuiKey_DownArrow) || key(ImGuiKey_S);
  a.left = key(ImGuiKey_LeftArrow) || key(ImGuiKey_A);
  a.right = key(ImGuiKey_RightArrow) || key(ImGuiKey_D);
  a.accept = once(ImGuiKey_Enter) || once(ImGuiKey_KeypadEnter) || once(ImGuiKey_Space);
  a.back = once(ImGuiKey_Escape) || once(ImGuiKey_Backspace);
  // The keys arrive by their place on a US keyboard: on a German one the key printed Y is ImGui's Z
  // (found 2026-10-24: Y didn't save there). Both save; the menu has no other use for Z.
  a.save = once(ImGuiKey_Y) || once(ImGuiKey_Z);
  a.prev_page = once(ImGuiKey_Q) || once(ImGuiKey_1);
  a.next_page = once(ImGuiKey_E) || once(ImGuiKey_3);
  return a;
}

bool Any(const Actions& a) {
  return a.up || a.down || a.left || a.right || a.accept || a.back || a.prev_page || a.next_page ||
         a.save;
}

void Merge(Actions& into, const Actions& from) {
  into.up |= from.up;
  into.down |= from.down;
  into.left |= from.left;
  into.right |= from.right;
  into.accept |= from.accept;
  into.back |= from.back;
  into.prev_page |= from.prev_page;
  into.next_page |= from.next_page;
  into.save |= from.save;
}

// Shared by every menu instance: the pages and what was changed this session.
struct SettingsState {
  // The pages as the menu lists them: all_pages without the rows whose shown_by cvar is off,
  // rebuilt each time the menu opens.
  std::vector<SettingsPage> pages;
  std::vector<SettingsPage> all_pages;
  std::filesystem::path config_path;
  std::unordered_map<std::string, std::string> startup;  // cvar -> value at start-up
  std::unordered_map<std::string, std::string> stored;   // cvar -> value written this session
  // The open menu's changes, applied but not saved yet, and each changed cvar's value before.
  std::unordered_map<std::string, std::string> edits;
  std::unordered_map<std::string, std::string> before;
  bool trimmed = false;  // started by the launcher: graphics and start-up settings left out
};
SettingsState g_state;  // UI thread only
ControllerPicture g_picture;  // UI thread only

// What the menu was opened with: the keyboard (F4) or a controller's buttons. UI thread only.
bool g_opened_by_keyboard = false;
std::optional<DeviceId> g_opened_by_device;

// The kind of controller the controls page draws and names buttons for (the one last used in
// the menu). UI thread only.
input_pictures::PadKind g_pad_kind = input_pictures::PadKind::kXbox;
// One button entry of a *_buttons value: "back+start" or "hold_back".
struct ButtonEntry {
  std::vector<std::string> buttons;
  bool hold = false;
};

std::vector<ButtonEntry> ParseButtonEntries(const std::string& value) {
  std::vector<ButtonEntry> out;
  size_t start = 0;
  while (start <= value.size()) {
    const size_t comma = std::min(value.find(',', start), value.size());
    std::string token;
    for (char c : value.substr(start, comma - start)) {
      if (c != ' ') token.push_back(char(std::tolower(static_cast<unsigned char>(c))));
    }
    start = comma + 1;
    if (token.empty()) continue;
    ButtonEntry entry;
    if (token.rfind("hold_", 0) == 0) {
      entry.hold = true;
      token.erase(0, 5);
    }
    size_t from = 0;
    while (from <= token.size()) {
      const size_t plus = std::min(token.find('+', from), token.size());
      if (plus > from) entry.buttons.push_back(token.substr(from, plus - from));
      from = plus + 1;
    }
    if (!entry.buttons.empty()) out.push_back(std::move(entry));
  }
  return out;
}

std::string ButtonName(const std::string& button) {
  using input_pictures::PadKind;
  if (button == "guide") {
    switch (g_pad_kind) {
      case PadKind::kXbox: return Tr("Xbox button", "Xbox-Taste");
      case PadKind::kPlayStation: return Tr("PS button", "PS-Taste");
      case PadKind::kNintendo: return Tr("Home button", "Home-Taste");
      case PadKind::kGeneric: return Tr("Guide button", "Guide-Taste");
    }
  }
  if (const char* name = input_pictures::PadButtonName(g_pad_kind, button, g_german)) return name;
  if (button == "up") return Tr("D-pad up", "Steuerkreuz hoch");
  if (button == "down") return Tr("D-pad down", "Steuerkreuz runter");
  if (button == "left") return Tr("D-pad left", "Steuerkreuz links");
  if (button == "right") return Tr("D-pad right", "Steuerkreuz rechts");
  std::string upper = button;
  for (char& c : upper) c = char(std::toupper(static_cast<unsigned char>(c)));
  return upper;
}

// "Back + Start", "hold Back" / "Back halten".
std::string EntryName(const ButtonEntry& entry) {
  std::string names;
  for (const std::string& button : entry.buttons) {
    names += (names.empty() ? "" : " + ") + ButtonName(button);
  }
  if (!entry.hold) return names;
  return g_german ? names + " halten" : "hold " + names;
}

// The keyboard bind that does the same as a *_buttons setting (they are registered next to it).
const char* KeyboardBindOf(const std::string& cvar) {
  if (cvar == "portal_menu_open_buttons") return "bind_portal_menu";
  if (cvar == "portal_item_off_buttons") return "bind_portal_item_off";
  if (cvar == "player_menu_buttons") return "bind_player_menu";
  if (cvar == "settings_menu_buttons") return "bind_settings_menu";
  if (cvar == "portal_quick_swap_buttons") return "bind_portal_quick_swap";
  return nullptr;
}

// "Semicolon,Space" -> {"Semicolon", "Space"}.
std::vector<std::string> SplitKeys(const std::string& value) {
  std::vector<std::string> keys;
  size_t start = 0;
  while (start <= value.size()) {
    const size_t comma = std::min(value.find(',', start), value.size());
    std::string key;
    for (char c : value.substr(start, comma - start)) {
      if (c != ' ') key.push_back(c);
    }
    if (!key.empty()) keys.push_back(std::move(key));
    start = comma + 1;
  }
  return keys;
}

// The keyboard's controller emulation (the SDK's keybind_* settings, mnk_mode) and the button
// each one stands for, as printed on the key.
struct GameKey {
  const char* cvar;
  const char* en;
  const char* de;
};
constexpr GameKey kGameKeys[] = {
    {"keybind_a", "A", "A"},
    {"keybind_b", "B", "B"},
    {"keybind_x", "X", "X"},
    {"keybind_y", "Y", "Y"},
    {"keybind_left_trigger", "LT", "LT"},
    {"keybind_right_trigger", "RT", "RT"},
    {"keybind_left_shoulder", "LB", "LB"},
    {"keybind_right_shoulder", "RB", "RB"},
    {"keybind_lstick_up", "Move", "Laufen"},
    {"keybind_lstick_down", "Move", "Laufen"},
    {"keybind_lstick_left", "Move", "Laufen"},
    {"keybind_lstick_right", "Move", "Laufen"},
    {"keybind_lstick_press", "L3", "L3"},
    {"keybind_rstick_up", "Camera", "Kamera"},
    {"keybind_rstick_down", "Camera", "Kamera"},
    {"keybind_rstick_left", "Camera", "Kamera"},
    {"keybind_rstick_right", "Camera", "Kamera"},
    {"keybind_rstick_press", "R3", "R3"},
    {"keybind_dpad_up", "D-pad", "Kreuz"},
    {"keybind_dpad_down", "D-pad", "Kreuz"},
    {"keybind_dpad_left", "D-pad", "Kreuz"},
    {"keybind_dpad_right", "D-pad", "Kreuz"},
    {"keybind_back", "Back", "Back"},
    {"keybind_start", "Start", "Start"},
    {"keybind_guide", "Guide", "Guide"},
};
constexpr ImU32 kGameKeyColour = IM_COL32(178, 188, 224, 255);

// The "Tastatur" page (SwapForceRecomp #63 part 2): a row per button of the keyboard's controller
// emulation, its key changeable (Setting::key_bind). Added to the in-game menu only; the launcher
// shows the controller pages of the game's card.
struct KeyRow {
  const char* cvar;
  const char* en;
  const char* de;
};
constexpr KeyRow kKeyRows[] = {
    {"keybind_a", "A button", "A-Taste"},
    {"keybind_b", "B button", "B-Taste"},
    {"keybind_x", "X button", "X-Taste"},
    {"keybind_y", "Y button", "Y-Taste"},
    {"keybind_lstick_up", "Move up", "Laufen: hoch"},
    {"keybind_lstick_down", "Move down", "Laufen: runter"},
    {"keybind_lstick_left", "Move left", "Laufen: links"},
    {"keybind_lstick_right", "Move right", "Laufen: rechts"},
    {"keybind_rstick_up", "Camera up", "Kamera: hoch"},
    {"keybind_rstick_down", "Camera down", "Kamera: runter"},
    {"keybind_rstick_left", "Camera left", "Kamera: links"},
    {"keybind_rstick_right", "Camera right", "Kamera: rechts"},
    {"keybind_left_trigger", "Left trigger (LT)", "Linker Trigger (LT)"},
    {"keybind_right_trigger", "Right trigger (RT)", "Rechter Trigger (RT)"},
    {"keybind_left_shoulder", "Left shoulder (LB)", "Linke Schultertaste (LB)"},
    {"keybind_right_shoulder", "Right shoulder (RB)", "Rechte Schultertaste (RB)"},
    {"keybind_lstick_press", "Left stick press (L3)", "Linken Stick dr\xC3\xBC" "cken (L3)"},
    {"keybind_rstick_press", "Right stick press (R3)", "Rechten Stick dr\xC3\xBC" "cken (R3)"},
    {"keybind_dpad_up", "D-pad up", "Steuerkreuz hoch"},
    {"keybind_dpad_down", "D-pad down", "Steuerkreuz runter"},
    {"keybind_dpad_left", "D-pad left", "Steuerkreuz links"},
    {"keybind_dpad_right", "D-pad right", "Steuerkreuz rechts"},
    {"keybind_back", "Back", "Back"},
    {"keybind_start", "Start", "Start"},
};

void EditSetting(const std::string& cvar, const std::string& value);  // below

SettingsPage KeyboardPage() {
  SettingsPage page{"Keyboard", "Tastatur", {}};
  for (const KeyRow& row : kKeyRows) {
    if (!rex::cvar::GetFlagInfo(row.cvar)) continue;
    Setting s;
    s.cvar = row.cvar;
    s.en = row.en;
    s.de = row.de;
    s.help_en = "The key that plays this controller button.\n"
                "A (or a click), then the key you want.\n"
                "Esc: keeps the old one.\n"
                "Delete: puts the default back.\n"
                "\n"
                "Y saves.";
    s.help_de = "Die Taste, die diese Controller-Taste spielt.\n"
                "A (oder ein Klick), dann die gew\xC3\xBC" "nschte Taste dr\xC3\xBC" "cken.\n"
                "Esc: l\xC3\xA4sst die alte.\n"
                "Entf: holt die Standardtaste zur\xC3\xBC" "ck.\n"
                "\n"
                "Y speichert.";
    s.key_bind = true;
    s.enabled_by = "mnk_mode";  // greyed while the keyboard doesn't play
    page.settings.push_back(std::move(s));
  }
  if (page.settings.empty()) return page;
  // Every key back to its default at once (SwapForceRecomp #66), saved with Y like a single one.
  Setting reset;
  reset.en = "Put every key back";
  reset.de = "Alle Tasten zur\xC3\xBC" "cksetzen";
  reset.help_en = "Every key on this page back to the one it had at first. Y saves, B leaves them as they were.";
  reset.help_de = "Alle Tasten dieser Seite wieder auf die, die sie am Anfang hatten. Y speichert, B l\xC3\xA4sst "
                  "sie, wie sie waren.";
  reset.keep_open = true;
  reset.action = [] {
    for (const KeyRow& row : kKeyRows) {
      if (const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(row.cvar)) {
        EditSetting(row.cvar, info->default_value);
      }
    }
  };
  page.settings.push_back(std::move(reset));
  return page;
}

// The controller page: what each button does in the game (pad_map_*, portal_menu_input.cpp;
// SwapForceRecomp #71, e.g. a shoulder button for the ability on B).
struct PadRow {
  const char* cvar;
  const char* en;
  const char* de;
};
constexpr PadRow kPadRows[] = {
    {"pad_map_a", "A button", "A-Taste"},
    {"pad_map_b", "B button", "B-Taste"},
    {"pad_map_x", "X button", "X-Taste"},
    {"pad_map_y", "Y button", "Y-Taste"},
    {"pad_map_lb", "Left shoulder (LB)", "Linke Schultertaste (LB)"},
    {"pad_map_rb", "Right shoulder (RB)", "Rechte Schultertaste (RB)"},
    {"pad_map_lt", "Left trigger (LT)", "Linker Trigger (LT)"},
    {"pad_map_rt", "Right trigger (RT)", "Rechter Trigger (RT)"},
    {"pad_map_ls", "Left stick press (L3)", "Linken Stick dr\xC3\xBC" "cken (L3)"},
    {"pad_map_rs", "Right stick press (R3)", "Rechten Stick dr\xC3\xBC" "cken (R3)"},
};

SettingsPage ControllerPage() {
  SettingsPage page{"Controller", "Controller", {}};
  // The buttons of a Nintendo controller by their labels (Core of Light #95): first, before the single buttons'
  // jobs, which then go by the labels too.
  if (rex::cvar::GetFlagInfo("pad_layout")) {
    Setting s;
    s.cvar = "pad_layout";
    s.en = "Button layout";
    s.de = "Tastenbelegung";
    s.help_en = "Xbox: buttons by position, the bottom one confirms (as on an Xbox controller).\n"
                "Nintendo: on a Nintendo controller the buttons by their labels: the right one (A) confirms, the "
                "bottom one (B) goes back, in the game and in these menus. Other controllers stay as they are.\n"
                "The Nintendo button pictures follow when the game starts again.";
    s.help_de = "Xbox: die Tasten nach ihrer Lage, die untere best\xC3\xA4tigt (wie auf einem Xbox-Controller).\n"
                "Nintendo: auf einem Nintendo-Controller die Tasten nach ihrer Beschriftung: die rechte (A) "
                "best\xC3\xA4tigt, die untere (B) geht zur\xC3\xBC" "ck, im Spiel und in diesen Men\xC3\xBCs. Andere "
                "Controller bleiben, wie sie sind.\n"
                "Die Nintendo-Tastenbilder folgen beim n\xC3\xA4" "chsten Spielstart.";
    s.options = {{"xbox", "Xbox", "Xbox"}, {"nintendo", "Nintendo", "Nintendo"}};
    page.settings.push_back(std::move(s));
  }
  for (const PadRow& row : kPadRows) {
    if (!rex::cvar::GetFlagInfo(row.cvar)) continue;
    Setting s;
    s.cvar = row.cvar;
    s.en = row.en;
    s.de = row.de;
    s.help_en = "What this button does in the game.\n"
                "As printed: its own job.\n"
                "Another button: that button's job, e.g. RB on B for the ability; B keeps its own.\n"
                "Nothing: the button does nothing.";
    s.help_de = "Was diese Taste im Spiel macht.\n"
                "Wie aufgedruckt: ihre eigene Aufgabe.\n"
                "Eine andere Taste: deren Aufgabe, z. B. RB auf B f\xC3\xBCr die F\xC3\xA4higkeit; B "
                "beh\xC3\xA4lt seine eigene.\n"
                "Nichts: Die Taste macht nichts.";
    s.options = {{"", "As printed", "Wie aufgedruckt"}, {"a", "A", "A"}, {"b", "B", "B"},
                 {"x", "X", "X"}, {"y", "Y", "Y"}, {"lb", "LB", "LB"}, {"rb", "RB", "RB"},
                 {"lt", "LT", "LT"}, {"rt", "RT", "RT"}, {"ls", "L3", "L3"}, {"rs", "R3", "R3"},
                 {"off", "Nothing", "Nichts"}};
    page.settings.push_back(std::move(s));
  }
  // How strongly each player's controller vibrates, felt at once when changed (SwapForceRecomp #73).
  for (int player = 1; player <= 2; ++player) {
    const std::string cvar = "pad_rumble_p" + std::to_string(player);
    if (!rex::cvar::GetFlagInfo(cvar)) continue;
    Setting s;
    s.cvar = cvar;
    s.en = "Vibration, player " + std::to_string(player);
    s.de = "Vibration, Spieler " + std::to_string(player);
    s.help_en = "How strongly this player's controller vibrates.\n"
                "\n"
                "It buzzes briefly at each change, so you feel the new strength.";
    s.help_de = "Wie stark der Controller dieses Spielers vibriert.\n"
                "\n"
                "Bei jeder \xC3\x84nderung vibriert er kurz, so sp\xC3\xBCrst du die neue St\xC3\xA4rke.";
    for (int p = 0; p <= 100; p += 10) {
      const std::string label = p == 0 ? std::string("Aus") : std::to_string(p) + " %";
      s.options.push_back({std::to_string(p), p == 0 ? std::string("Off") : std::to_string(p) + " %", label});
    }
    page.settings.push_back(std::move(s));
  }
  // Playing with another window or screen in front (Core of Light #111).
  if (rex::cvar::GetFlagInfo("controller_in_background")) {
    Setting s;
    s.cvar = "controller_in_background";
    s.en = "Controller in the background";
    s.de = "Controller im Hintergrund";
    s.help_en = "The controller keeps working while another window or screen is in front of the game.\n"
                "The keyboard only works with the game in front.";
    s.help_de = "Der Controller funktioniert weiter, w\xC3\xA4hrend ein anderes Fenster oder ein anderer "
                "Bildschirm vor dem Spiel ist.\n"
                "Die Tastatur geht nur, wenn das Spiel vorne ist.";
    page.settings.push_back(std::move(s));
  }
  return page;
}

// A key that prints a character, named as this PC's keyboard prints it: the settings keep the SDK's
// names, which go by the key's place on a US keyboard, so on a German one the key printed "\xC3\x96" was
// shown as "Semicolon" (the owner, SwapForceRecomp #66). The US layout gives the key's scan code,
// Windows' active layout its name. Empty for other keys (Space, F1, ...), which keep their names.
std::string LayoutKeyName(const std::string& sdk_name) {
  const uint16_t vk = uint16_t(rex::ui::ParseVirtualKey(sdk_name));
  const bool printable = (vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z') || (vk >= 0xBA && vk <= 0xC0) ||
                         (vk >= 0xDB && vk <= 0xDF) || vk == 0xE2;
  if (!printable) return {};
#ifdef _WIN32
  static HKL us = LoadKeyboardLayoutW(L"00000409", KLF_NOTELLSHELL);
  const UINT scan = MapVirtualKeyExW(vk, MAPVK_VK_TO_VSC, us ? us : GetKeyboardLayout(0));
  wchar_t text[32] = {};
  const int length = scan ? GetKeyNameTextW(LONG(scan) << 16, text, 32) : 0;
  if (length <= 0) return {};
  if (length == 1) CharUpperBuffW(text, 1);  // a letter as printed on the key: a capital
  char utf8[96] = {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8), nullptr, nullptr);
  return n > 1 ? std::string(utf8) : std::string();
#else
  if ((SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) == 0) return {};
  SDL_Scancode sc = SDL_SCANCODE_UNKNOWN;
  if (vk == '0') sc = SDL_SCANCODE_0;
  else if (vk >= '1' && vk <= '9') sc = static_cast<SDL_Scancode>(SDL_SCANCODE_1 + (vk - '1'));
  else if (vk >= 'A' && vk <= 'Z') sc = static_cast<SDL_Scancode>(SDL_SCANCODE_A + (vk - 'A'));
  else if (vk == 0xBA) sc = SDL_SCANCODE_SEMICOLON;
  else if (vk == 0xBB) sc = SDL_SCANCODE_EQUALS;
  else if (vk == 0xBC) sc = SDL_SCANCODE_COMMA;
  else if (vk == 0xBD) sc = SDL_SCANCODE_MINUS;
  else if (vk == 0xBE) sc = SDL_SCANCODE_PERIOD;
  else if (vk == 0xBF) sc = SDL_SCANCODE_SLASH;
  else if (vk == 0xC0) sc = SDL_SCANCODE_GRAVE;
  else if (vk == 0xDB) sc = SDL_SCANCODE_LEFTBRACKET;
  else if (vk == 0xDC) sc = SDL_SCANCODE_BACKSLASH;
  else if (vk == 0xDD) sc = SDL_SCANCODE_RIGHTBRACKET;
  else if (vk == 0xDE) sc = SDL_SCANCODE_APOSTROPHE;
  else if (vk == 0xE2) sc = SDL_SCANCODE_NONUSBACKSLASH;
  if (sc == SDL_SCANCODE_UNKNOWN) return {};
  const SDL_Keycode key = SDL_GetKeyFromScancode(sc, SDL_KMOD_NONE, false);
  const char* name = key ? SDL_GetKeyName(key) : "";
  if (name == nullptr || *name == '\0') return {};
  std::string out(name);
  if (out.size() == 1 && out[0] >= 'a' && out[0] <= 'z') {
    out[0] = static_cast<char>(out[0] - ('a' - 'A'));
  }
  return out;
#endif
}

// One key as shown.
std::string KeyLabel(const std::string& key) {
  if (const std::string printed = LayoutKeyName(key); !printed.empty()) return printed;
  if (key == "Space") return Tr("Space", "Leertaste");
  if (key == "Return") return "Enter";
  if (key == "Escape") return "Esc";
  if (key == "Backspace" || key == "Back") return Tr("Backspace", "R\xC3\xBC" "cktaste");
  if (key == "Delete") return Tr("Delete", "Entf");
  if (key == "Up") return Tr("Up", "Pfeil hoch");
  if (key == "Down") return Tr("Down", "Pfeil runter");
  if (key == "Left") return Tr("Left", "Pfeil links");
  if (key == "Right") return Tr("Right", "Pfeil rechts");
  if (key == "Control") return Tr("Ctrl", "Strg");
  if (key == "Shift") return Tr("Shift", "Umschalt");
  // Mouse buttons (the SDK's bind names, keybind_x "L,LMB" since 2026-12-15).
  if (key == "LMB") return Tr("Left click", "Linksklick");
  if (key == "RMB") return Tr("Right click", "Rechtsklick");
  if (key == "MMB") return Tr("Middle click", "Mittelklick");
  return key;
}

// A key setting's value as shown: "Semicolon,Space" -> "\xC3\x96 / Leertaste" on a German keyboard,
// "Shift+Up" -> "Umschalt+Pfeil hoch".
std::string KeysLabel(const std::string& value) {
  std::string out;
  for (const std::string& key : SplitKeys(value)) {
    std::string name;
    size_t start = 0;
    for (size_t plus; (plus = key.find('+', start)) != std::string::npos; start = plus + 1) {
      name += KeyLabel(key.substr(start, plus - start)) + "+";
    }
    name += KeyLabel(key.substr(start));
    out += (out.empty() ? "" : " / ") + name;
  }
  return out.empty() ? std::string(Tr("none", "keine")) : out;
}

// The SDK's key for an ImGui key (as its own settings overlay maps them), or kNone.
rex::ui::VirtualKey VirtualKeyOf(ImGuiKey key) {
  using VK = rex::ui::VirtualKey;
  if (key >= ImGuiKey_A && key <= ImGuiKey_Z) return VK(uint16_t(VK::kA) + (key - ImGuiKey_A));
  if (key >= ImGuiKey_0 && key <= ImGuiKey_9) return VK(uint16_t(VK::k0) + (key - ImGuiKey_0));
  if (key >= ImGuiKey_F1 && key <= ImGuiKey_F24) return VK(uint16_t(VK::kF1) + (key - ImGuiKey_F1));
  if (key >= ImGuiKey_Keypad0 && key <= ImGuiKey_Keypad9) {
    return VK(uint16_t(VK::kNumpad0) + (key - ImGuiKey_Keypad0));
  }
  switch (key) {
    case ImGuiKey_Space: return VK::kSpace;
    case ImGuiKey_Enter: case ImGuiKey_KeypadEnter: return VK::kReturn;
    case ImGuiKey_Tab: return VK::kTab;
    case ImGuiKey_Backspace: return VK::kBack;
    case ImGuiKey_Insert: return VK::kInsert;
    case ImGuiKey_Home: return VK::kHome;
    case ImGuiKey_End: return VK::kEnd;
    case ImGuiKey_PageUp: return VK::kPrior;
    case ImGuiKey_PageDown: return VK::kNext;
    case ImGuiKey_LeftArrow: return VK::kLeft;
    case ImGuiKey_RightArrow: return VK::kRight;
    case ImGuiKey_UpArrow: return VK::kUp;
    case ImGuiKey_DownArrow: return VK::kDown;
    case ImGuiKey_LeftShift: case ImGuiKey_RightShift: return VK::kShift;
    case ImGuiKey_LeftCtrl: case ImGuiKey_RightCtrl: return VK::kControl;
    case ImGuiKey_LeftAlt: case ImGuiKey_RightAlt: return VK::kMenu;
    case ImGuiKey_CapsLock: return VK::kCapital;
    case ImGuiKey_GraveAccent: return VK::kOem3;
    case ImGuiKey_Minus: return VK::kOemMinus;
    case ImGuiKey_Equal: return VK::kOemPlus;
    case ImGuiKey_LeftBracket: return VK::kOem4;
    case ImGuiKey_RightBracket: return VK::kOem6;
    case ImGuiKey_Backslash: return VK::kOem5;
    case ImGuiKey_Semicolon: return VK::kOem1;
    case ImGuiKey_Apostrophe: return VK::kOem7;
    case ImGuiKey_Comma: return VK::kOemComma;
    case ImGuiKey_Period: return VK::kOemPeriod;
    case ImGuiKey_Slash: return VK::kOem2;
    case ImGuiKey_KeypadAdd: return VK::kAdd;
    case ImGuiKey_KeypadSubtract: return VK::kSubtract;
    case ImGuiKey_KeypadMultiply: return VK::kMultiply;
    case ImGuiKey_KeypadDivide: return VK::kDivide;
    default: return VK::kNone;
  }
}

// One colour per button setting (or entry) on the controls page's pictures.
constexpr ImU32 kColours[] = {IM_COL32(255, 255, 255, 255), IM_COL32(90, 200, 255, 255), IM_COL32(110, 225, 120, 255),
                              IM_COL32(255, 110, 200, 255), IM_COL32(255, 130, 50, 255)};

bool CvarOn(const char* name) {
  const std::string v = rex::cvar::GetFlagByName(name);
  return v == "true" || v == "1";
}

const std::vector<SettingOption>& BoolOptions() {
  static const std::vector<SettingOption> options = {{"false", "Off", "Aus"}, {"true", "On", "An"}};
  return options;
}

// A button row without a setting of its own: shows the page's button settings together.
bool IsOverview(const Setting& s) { return s.buttons && s.cvar.empty() && !s.action; }

const std::vector<SettingOption>& OptionsOf(const Setting& s) {
  static const std::vector<SettingOption> kNone;
  if (IsOverview(s) || s.key_bind) return kNone;
  return s.options.empty() && !s.action ? BoolOptions() : s.options;
}

bool SameValue(const std::string& a, const std::string& b) {
  if (a == b) return true;
  char* end_a = nullptr;
  char* end_b = nullptr;
  const double x = std::strtod(a.c_str(), &end_a);
  const double y = std::strtod(b.c_str(), &end_b);
  return !a.empty() && !b.empty() && *end_a == 0 && *end_b == 0 && x == y;
}

// The value as saved: written this session, else the running one.
std::string SavedValue(const std::string& cvar) {
  if (auto it = g_state.stored.find(cvar); it != g_state.stored.end()) return it->second;
  return rex::cvar::GetFlagByName(cvar);
}

// A changed value: applied now (where the setting allows it), saved only with Y.
void EditSetting(const std::string& cvar, const std::string& value) {
  if (!g_state.before.contains(cvar)) g_state.before[cvar] = SavedValue(cvar);
  if (StoreSetting({}, cvar, value)) g_state.edits[cvar] = value;
}

// The value the menu shows: an unsaved change first.
std::string ValueOf(const std::string& cvar) {
  if (auto it = g_state.edits.find(cvar); it != g_state.edits.end()) return it->second;
  return SavedValue(cvar);
}

std::string CurrentValue(const Setting& s) {
  if (s.current) return s.current();
  return ValueOf(s.cvar);
}

bool HasUnsaved() {
  for (const auto& [cvar, value] : g_state.edits) {
    auto before = g_state.before.find(cvar);
    if (before == g_state.before.end() || !SameValue(value, before->second)) return true;
  }
  return false;
}

int IndexOf(const Setting& s) {
  const std::string value = CurrentValue(s);
  const auto& options = OptionsOf(s);
  for (size_t i = 0; i < options.size(); ++i) {
    if (SameValue(options[i].value, value)) return int(i);
  }
  return -1;
}

bool ApplyLater(const Setting& s) {
  if (s.restart) return true;
  if (s.cvar.empty()) return false;
  const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(s.cvar);
  return info && info->lifecycle != rex::cvar::Lifecycle::kHotReload;
}

// Changed this session (saved or not) and only applied at the next start.
bool Pending(const Setting& s) {
  if (!ApplyLater(s) || s.cvar.empty()) return false;
  auto startup = g_state.startup.find(s.cvar);
  return startup != g_state.startup.end() && !SameValue(ValueOf(s.cvar), startup->second);
}

class SettingsMenuDialog final : public rex::ui::ImGuiDialog {
 public:
  // `wait_for_menu`: another menu was asked to close (CloseOpenMenu); come up once it has.
  SettingsMenuDialog(rex::ui::ImGuiDrawer* drawer, std::function<void()> on_done,
                     rex::ui::WindowedAppContext* app_context, bool wait_for_menu)
      : ImGuiDialog(drawer),
        on_done_(std::move(on_done)),
        app_context_(app_context),
        waiting_for_menu_(wait_for_menu) {
    g_german = menu_draw::GermanText();
    if (!waiting_for_menu_) Start();
  }

  ~SettingsMenuDialog() override {
    if (!done_ && !waiting_for_menu_) menu_input::SetMenuOpen(false);
  }

  void Close() {
    if (done_) return;
    done_ = true;
    kGold = kAccent;
    if (!waiting_for_menu_) {
      menu_input::SetMenuOpen(false);
      REXLOG_INFO("Settings menu: closed");
    }
    if (on_done_) on_done_();
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (done_) return;
    if (waiting_for_menu_) {
      // The portal menu takes a moment to put the figure back; give up if it doesn't close.
      if (menu_input::MenuOpen()) {
        if (Clock::now() - created_ > std::chrono::seconds(3)) Close();
        return;
      }
      waiting_for_menu_ = false;
      Start();
    }
    SetScale(io.DisplaySize.y / 1080.0f);
    if (!listen_cvar_.empty()) {
      ListenForKey();
    } else {
      HandleInput(ReadActions());
    }
    if (done_) return;

    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(io.DisplaySize);
    if (first_frame_) {
      ImGui::SetNextWindowFocus();
      first_frame_ = false;
    }
    ImGui::Begin("##settings_menu", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const int first_vertex = dl->VtxBuffer.Size;
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    const float open = std::chrono::duration<float>(Clock::now() - open_time_).count();
    const float opened = 1 - std::pow(1 - std::clamp(open / 0.55f, 0.0f, 1.0f), 3.0f);

    // The portal turns to the page.
    std::vector<look::Stone> stones;
    for (const SettingsPage& page : g_state.pages) stones.push_back({Tr(page.en, page.de), look::ElementOf(page.en)});
    const size_t count = stones.size();
    if (!count) {
      ImGui::End();
      return;
    }
    page_ = std::min(page_, count - 1);
    if (turn_ < 0) turn_ = float(page_);
    const float left = look::Distance(float(page_), turn_, float(count)), dt = std::min(io.DeltaTime, 0.05f);
    turn_ = std::abs(left) < 0.002f ? float(page_) : turn_ + left * (1 - std::exp(-11 * dt));
    turn_ -= std::floor(turn_ / float(count)) * float(count);
    const size_t from = size_t(turn_) % count;
    kGold = look::Mix(look::ColourOf(stones[from].element), look::ColourOf(stones[(from + 1) % count].element),
                      turn_ - std::floor(turn_));

    const float radius = S(350);
    const ImVec2 portal{S(40) - radius * (1 - opened), H * 0.53f};
    look::Backdrop(dl, io.DisplaySize, portal, stones[page_].element, kGold);
    const int over = look::Portal(dl, portal, radius, stones, turn_, kGold, opened);
    if (over >= 0 && !Asking() && ImGui::IsMouseClicked(0)) TurnTo(size_t(over));
    look::Mark(dl, {S(50), S(56)}, S(24));
    Label(dl, TitleFont(), S(34), {S(86), CapCentredY(S(56), S(34))}, kWhite, "GIANTS RT");

    // The page: it comes out of the portal.
    const float x = S(480), list_right = std::min(S(1235), W * 0.66f);
    const ImVec2 bottom{W - S(48), H - S(108)};
    const float come = std::clamp(std::chrono::duration<float>(Clock::now() - page_time_).count() / 0.22f, 0.0f, 1.0f);
    const float slide = S(-46) * (1 - come) * (1 - come);
    const int first_page_vertex = dl->VtxBuffer.Size;
    const SettingsPage& page = g_state.pages[page_];
    Label(dl, TitleFont(), S(62), {x + slide, S(56)}, kWhite, Tr(page.en, page.de));
    Label(dl, BoldFont(), S(23), {x + slide + S(3), S(136)}, look::Mix(kGold, kWhite, 0.35f), look::LineOf(page.en, g_german));
    DrawRows(dl, {x + slide, S(200)}, {list_right + slide, bottom.y});
    DrawInfo(dl, {list_right + slide + S(54), S(200)}, bottom);
    FadeVertices(dl, first_page_vertex, come * opened);
    if (row_y_ > 0) {
      // From the stone to the row, and on to what it says.
      const float gate = x - S(24), shown = std::clamp(open * 3 - 0.6f, 0.0f, 1.0f);
      const int first_ray_vertex = dl->VtxBuffer.Size;
      look::Ray(dl, {{portal.x + radius + S(48), portal.y}, {gate, portal.y}, {gate, row_y_}, {x + slide, row_y_}}, kGold);
      look::Ray(dl, {{list_right + slide + S(12), row_y_}, {list_right + S(33), row_y_}, {list_right + S(33), S(248)}, {list_right + slide + S(54), S(248)}}, kGold);
      FadeVertices(dl, first_ray_vertex, shown);
    }
    DrawFooter(dl, {x, H - S(66)}, bottom.x);
    if (confirm_) DrawConfirm(dl, io.DisplaySize);
    if (ask_) DrawAsk(dl, io.DisplaySize);
    FadeVertices(dl, first_vertex,
                 open / 0.15f);
    ImGui::End();
  }

 private:
  bool Asking() const { return confirm_ || ask_; }

  void TurnTo(size_t page) {
    if (page == page_) return;
    page_ = page;
    row_ = scroll_ = 0;
    row_y_ = 0;
    followed_row_ = SIZE_MAX;  // follow the choice again
    page_time_ = Clock::now();
  }

  const SettingsPage* Page() const {
    if (g_state.pages.empty()) return nullptr;
    return &g_state.pages[std::min(page_, g_state.pages.size() - 1)];
  }

  const Setting* Selected() const {
    const SettingsPage* page = Page();
    if (!page || page->settings.empty()) return nullptr;
    return &page->settings[std::min(row_, page->settings.size() - 1)];
  }

  Actions ReadActions() {
    Actions actions;
    bool released = true;
    for (const menu_input::ConnectedDevice& device : menu_input::ConnectedDevices()) {
      if (!device.pollable || device.guest) continue;  // the co-op guest steers none of the host's screens
      const auto pad = menu_input::ReadPad(device.id);
      if (!pad) continue;
      released = released && PadReader::Released(*pad);
      const Actions read = pads_[uint64_t(device.id)].Read(*pad);
      if (waiting_for_release_) continue;
      Merge(actions, read);
      // The controls page shows the device that was used last; the hints follow it.
      if (Any(read)) {
        UseDevice(device);
        menu_draw::UseKeyboardHints(device.keyboard);
      }
    }
    if (waiting_for_release_) {
      if (released && !ImGui::IsKeyDown(ImGuiKey_F4)) waiting_for_release_ = false;
      return {};
    }
    const Actions keys = ReadKeyboard();
    if (Any(keys)) {
      keyboard_view_ = true;
      menu_draw::UseKeyboardHints(true);
    }
    Merge(actions, keys);
    if (ImGui::IsKeyPressed(ImGuiKey_F4, false)) actions.back = true;
    return actions;
  }

  void UseDevice(const menu_input::ConnectedDevice& device) {
    keyboard_view_ = device.keyboard;
    if (!device.keyboard) g_pad_kind = input_pictures::PadKindOf(device.name);
  }

  void Start() {
    g_state.edits.clear();
    g_state.before.clear();
    // Start with the picture of what opened the menu.
    keyboard_view_ = g_opened_by_keyboard;
    g_pad_kind = input_pictures::PadKind::kXbox;
    for (const menu_input::ConnectedDevice& device : menu_input::ConnectedDevices()) {
      if (g_opened_by_device && device.id == *g_opened_by_device) UseDevice(device);
    }
    menu_draw::UseKeyboardHints(keyboard_view_, true);
    menu_input::SetMenuOpen(true);
    open_time_ = Clock::now();
    REXLOG_INFO("Settings menu: opened");
  }

  // Back, F4, Start: leaves at once, or asks first when there are unsaved changes.
  void RequestClose() {
    if (HasUnsaved()) {
      confirm_ = true;
      confirm_choice_ = 0;
      return;
    }
    Leave();
  }

  // Closes and then runs the action that was waiting for it, if any.
  void Leave() {
    confirm_ = false;
    std::function<void()> action = std::move(pending_action_);
    pending_action_ = nullptr;
    Close();
    if (action && app_context_) app_context_->CallInUIThreadDeferred(std::move(action));
  }

  // Writes the changes into the settings file.
  void Save() {
    bool wrote = false;
    for (const auto& [cvar, value] : g_state.edits) {
      auto before = g_state.before.find(cvar);
      if (before != g_state.before.end() && SameValue(value, before->second)) continue;
      if (StoreSetting(g_state.config_path, cvar, value)) {
        g_state.stored[cvar] = value;
        wrote = true;
      }
    }
    g_state.edits.clear();
    g_state.before.clear();
    if (wrote) {
      saved_at_ = Clock::now();
      REXLOG_INFO("Settings menu: changes saved");
    }
  }

  // Puts the values from before the changes back.
  void Discard() {
    for (const auto& [cvar, value] : g_state.before) StoreSetting({}, cvar, value);
    g_state.edits.clear();
    g_state.before.clear();
    REXLOG_INFO("Settings menu: changes discarded");
  }

  // 0 save, 1 don't save, 2 back to the menu.
  void ChooseConfirm(int choice) {
    if (choice == 0) {
      Save();
      Leave();
    } else if (choice == 1) {
      Discard();
      Leave();
    } else {
      confirm_ = false;
      pending_action_ = nullptr;
    }
  }

  void HandleInput(const Actions& a) {
    // An action row's question: yes runs it (after the unsaved-changes question, if any).
    if (ask_) {
      if (a.up || a.down || a.left || a.right) ask_choice_ = 1 - ask_choice_;
      if (a.back) ask_ = false;
      else if (a.accept) ChooseAsk(ask_choice_);
      return;
    }
    if (confirm_) {
      if (a.up || a.left) confirm_choice_ = (confirm_choice_ + 2) % 3;
      if (a.down || a.right) confirm_choice_ = (confirm_choice_ + 1) % 3;
      if (a.back) ChooseConfirm(2);
      else if (a.save) ChooseConfirm(0);
      else if (a.accept) ChooseConfirm(confirm_choice_);
      return;
    }
    if (a.save) {
      Save();
      return;
    }
    if (a.back) {
      RequestClose();
      return;
    }
    const size_t pages = g_state.pages.size();
    if (!pages) return;
    if (a.prev_page || a.next_page) {
      TurnTo((page_ + pages + (a.next_page ? 1 : -1)) % pages);
    }
    const SettingsPage* page = Page();
    const size_t rows = page ? page->settings.size() : 0;
    if (!rows) return;
    if (a.up) row_ = (row_ + rows - 1) % rows;
    if (a.down) row_ = (row_ + 1) % rows;
    const Setting& s = page->settings[std::min(row_, rows - 1)];
    if (s.action) {
      if (a.accept) RunAction(s);
      return;
    }
    if (!Enabled(s)) return;  // greyed: its enabled_by setting is off
    if (s.key_bind) {
      if (a.accept || a.left || a.right) listen_cvar_ = s.cvar;
      return;
    }
    if (a.left) Change(s, -1);
    if (a.right || a.accept) Change(s, +1);
  }

  // A key row waits for its key: the first key pressed becomes the bind; Esc (or a controller's B)
  // keeps the old one, Delete puts the default back.
  void ListenForKey() {
    const Actions a = ReadActions();
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
      const ImGuiKey key = ImGuiKey(k);
      if (!ImGui::IsKeyPressed(key, false)) continue;
      if (key == ImGuiKey_Escape) {
        listen_cvar_.clear();
        return;
      }
      if (key == ImGuiKey_Delete) {
        if (const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(listen_cvar_)) {
          EditSetting(listen_cvar_, info->default_value);
        }
        listen_cvar_.clear();
        return;
      }
      const std::string name = rex::ui::VirtualKeyToString(VirtualKeyOf(key));
      if (name.empty()) continue;  // a controller's or the mouse's, or one the SDK can't bind
      EditSetting(listen_cvar_, name);
      REXLOG_INFO("Settings menu: {} = {}", listen_cvar_, name);
      listen_cvar_.clear();
      return;
    }
    if (a.back) listen_cvar_.clear();
  }

  static bool Enabled(const Setting& s) {
    return !s.launcher_only && (s.enabled_by.empty() || CvarOn(s.enabled_by.c_str()));
  }

  // The setting of any page with that cvar (for "only with ... on"), or null.
  static const Setting* FindSetting(const std::string& cvar) {
    for (const SettingsPage& page : g_state.pages) {
      for (const Setting& s : page.settings) {
        if (s.cvar == cvar) return &s;
      }
    }
    return nullptr;
  }

  void Change(const Setting& s, int delta) {
    const auto& options = OptionsOf(s);
    if (options.empty()) return;
    const int n = int(options.size());
    const int index = IndexOf(s);
    const int next = index < 0 ? 0 : (index + delta + n) % n;
    const std::string& value = options[size_t(next)].value;
    // Applied now (where the setting allows it) but saved only with Y.
    if (s.preset) {
      for (const auto& [cvar, v] : s.preset(value)) EditSetting(cvar, v);
    } else {
      EditSetting(s.cvar, value);
    }
    // The vibration strength: felt at once on that player's controller.
    if (s.cvar.rfind("pad_rumble_p", 0) == 0) {
      menu_input::RumbleTest(uint32_t(s.cvar.back() - '1'), std::atoi(value.c_str()));
    }
    // The volume: heard at once. The frame rate display: shown or hidden at once.
    if (s.cvar == "game_volume") ApplyGameVolume(std::atoi(value.c_str()));
    if (s.cvar == "show_fps") ToggleFpsWindow();
    // Controllers in the background: SDL takes the hint at once.
    if (s.cvar == "controller_in_background") menu_input::ApplyControllerBackground();
  }

  // Actions run with the menu closed, after this frame (one may open another overlay); unsaved
  // changes are asked about first.
  void RunAction(const Setting& s) {
    // Changes rows: runs here, the menu stays, Y saves them.
    if (s.keep_open) {
      s.action();
      return;
    }
    if (!s.confirm_en.empty()) {
      ask_ = true;
      ask_choice_ = 1;  // "No" first: A twice by mistake doesn't quit the game
      ask_en_ = s.confirm_en;
      ask_de_ = s.confirm_de;
      ask_action_ = s.action;
      return;
    }
    pending_action_ = s.action;
    RequestClose();
  }

  // 0 yes, 1 no.
  void ChooseAsk(int choice) {
    ask_ = false;
    if (choice != 0) return;
    pending_action_ = std::move(ask_action_);
    RequestClose();
  }

  // A question over the menu. Returns the answer clicked, or -1.
  int DrawQuestion(ImDrawList* dl, ImVec2 size, const std::string& title, const char* text,
                   const std::vector<const char*>& options, int& choice) {
    dl->AddRectFilled({0, 0}, size, Rgba(4, 5, 9, 190));
    const float w = S(760), h = S(190) + S(72) * float(options.size());
    const ImVec2 a{(size.x - w) / 2, (size.y - h) / 2}, b{a.x + w, a.y + h};
    look::Glow(dl, {size.x / 2, a.y}, S(620), look::WithAlpha(kGold, 0.35f));
    look::CutBox(dl, a, b, S(30), Rgba(20, 22, 32, 250), Rgba(13, 14, 21, 250));
    look::CutBoxRim(dl, a, b, S(30), look::WithAlpha(kGold, 0.8f), S(2));
    look::Diamond(dl, {a.x + S(48), a.y + S(56)}, S(8), S(15), kGold);
    Label(dl, TitleFont(), S(36), {a.x + S(70), CapCentredY(a.y + S(56), S(36))}, kWhite, title);
    if (text) Label(dl, BoldFont(), S(21), {a.x + S(40), a.y + S(100)}, kDim, text, w - S(80));
    float y = a.y + S(150);
    int clicked = -1;
    for (int i = 0; i < int(options.size()); ++i, y += S(72)) {
      const ImVec2 r0{a.x + S(40), y}, r1{b.x - S(40), y + S(58)};
      if (ImGui::IsMouseHoveringRect(r0, r1)) {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f) choice = i;
        if (ImGui::IsMouseClicked(0)) clicked = i;
      }
      DrawTile(dl, r0, r1, i == choice, true);
      Label(dl, BoldFont(), S(24), {r0.x + S(28), CapCentredY((r0.y + r1.y) / 2, S(24))}, i == choice ? kWhite : kDim, options[size_t(i)]);
    }
    return clicked;
  }

  // An action row's question: yes or no.
  void DrawAsk(ImDrawList* dl, ImVec2 size) {
    const int clicked = DrawQuestion(dl, size, Tr(ask_en_, ask_de_), nullptr, {Tr("Yes", "Ja"), Tr("No", "Nein")}, ask_choice_);
    if (clicked >= 0) ChooseAsk(clicked);
  }

  // Unsaved changes when leaving: save, don't save, or back to the menu.
  void DrawConfirm(ImDrawList* dl, ImVec2 size) {
    const int clicked = DrawQuestion(
        dl, size, Tr("Save changes?", "\xC3\x84nderungen speichern?"),
        Tr("You changed settings that are not saved yet.",
           "Du hast Einstellungen ge\xC3\xA4ndert, die noch nicht gespeichert sind."),
        {Tr("Save", "Speichern"), Tr("Don't save", "Nicht speichern"),
         Tr("Back to the settings", "Zur\xC3\xBC" "ck zu den Einstellungen")},
        confirm_choice_);
    if (clicked >= 0) ChooseConfirm(clicked);
  }

  // What a row lies on: the chosen one in light that comes from the left, the portal's side.
  static void DrawTile(ImDrawList* dl, ImVec2 a, ImVec2 b, bool active, bool enabled) {
    const ImU32 light = enabled ? kGold : Rgba(170, 170, 180);
    if (!active) {
      look::CutBox(dl, a, b, S(14), Rgba(255, 255, 255, 16), Rgba(255, 255, 255, 5));
      return;
    }
    look::CutBox(dl, a, b, S(14), look::WithAlpha(light, 0.42f), look::WithAlpha(light, 0.10f));
    look::CutBoxRim(dl, a, b, S(14), look::WithAlpha(light, 0.16f), S(8));
    look::CutBoxRim(dl, a, b, S(14), light, S(2));
  }

  void DrawRows(ImDrawList* dl, ImVec2 a, ImVec2 b) {
    const SettingsPage* page = Page();
    if (!page) return;
    const float row_h = S(60), gap = S(10);
    const size_t visible = std::max<size_t>(1, size_t((b.y - a.y + gap) / (row_h + gap)));
    ScrollList(scroll_, followed_row_, wheel_, row_, visible, page->settings.size(), !Asking());
    const bool clicked = !Asking() && ImGui::IsMouseClicked(0);
    for (size_t i = scroll_; i < page->settings.size() && i < scroll_ + visible; ++i) {
      const Setting& s = page->settings[i];
      const ImVec2 r0{a.x, a.y + float(i - scroll_) * (row_h + gap)}, r1{b.x, r0.y + row_h};
      const bool over = ImGui::IsMouseHoveringRect(r0, r1);
      if (!Asking() && over && (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f)) row_ = i;
      const bool active = i == row_, enabled = Enabled(s);
      const float mid = (r0.y + r1.y) / 2;
      if (active) row_y_ = row_y_ <= 0 ? mid : row_y_ + (mid - row_y_) * (1 - std::exp(-22 * std::min(ImGui::GetIO().DeltaTime, 0.05f)));
      DrawTile(dl, r0, r1, active, enabled);
      const ImU32 greyed = Rgba(255, 255, 255, 90), text = !enabled ? greyed : active ? kWhite : Rgba(222, 226, 238);
      const std::string& label = Tr(s.en, s.de);
      Label(dl, BoldFont(), S(23), {r0.x + S(28), CapCentredY(mid, S(23))}, text, label);
      if (Pending(s)) look::Diamond(dl, {r0.x + S(44) + TextSize(BoldFont(), S(23), label).x, mid}, S(6), S(9), kGold);
      if (s.action) {
        const char* go = Tr("Open", "\xC3\x96" "ffnen");
        const float width = TextSize(BoldFont(), S(21), go).x;
        Label(dl, BoldFont(), S(21), {r1.x - S(58) - width, CapCentredY(mid, S(21))}, active ? kWhite : kGold, go);
        Chevron(dl, {r1.x - S(34), mid}, 1, kGold);
        if (clicked && over) {
          RunAction(s);
          return;
        }
        continue;
      }
      if (IsOverview(s)) continue;
      const auto& options = OptionsOf(s);
      const int index = IndexOf(s);
      const std::string value =
          s.key_bind ? (listen_cvar_ == s.cvar ? std::string(Tr("Press a key ...", "Taste dr\xC3\xBC" "cken ..."))
                                               : KeysLabel(CurrentValue(s)))
          : index >= 0 ? Tr(options[size_t(index)].en, options[size_t(index)].de)
          : s.current ? std::string(Tr("Custom", "Eigene"))
                      : CurrentValue(s);
      const ImVec2 v0{r1.x - S(306), r0.y}, v1{r1.x - S(14), r1.y};
      const float centre = (v0.x + v1.x) / 2;
      const bool on_off = options.size() == 2 && (options[0].value == "true" || options[0].value == "false");
      // Under the value a light for each choice, the current one lit.
      const bool lights = !s.key_bind && !on_off && index >= 0 && options.size() >= 2 && options.size() <= 12;
      float size = S(22);
      while (TextSize(BoldFont(), size, value).x > v1.x - v0.x - S(84) && size > S(13)) size -= S(1);
      const float width = TextSize(BoldFont(), size, value).x, y = CapCentredY(mid - (lights ? S(6) : 0), size);
      const ImU32 value_colour = !enabled ? greyed : active ? kWhite : look::Mix(kGold, kWhite, 0.25f);
      if (on_off) {
        // A stone that is lit or not.
        const bool on = options[size_t(std::max(index, 0))].value == "true";
        const ImVec2 gem{centre - width / 2 - S(8), mid};
        if (on && enabled) look::Glow(dl, gem, S(30), look::WithAlpha(kGold, 0.75f));
        look::Diamond(dl, gem, S(10), S(15), on ? (enabled ? kGold : greyed) : Rgba(255, 255, 255, 46));
        look::Diamond(dl, {gem.x, gem.y - S(2)}, S(5), S(8), on ? Rgba(255, 255, 255, enabled ? 200 : 60) : Rgba(12, 13, 20, 200));
        Label(dl, BoldFont(), size, {gem.x + S(22), y}, on ? value_colour : greyed, value);
      } else {
        Label(dl, BoldFont(), size, {centre - width / 2, y}, value_colour, value);
      }
      if (lights) {
        const float n = float(options.size()), each = std::min(S(22), S(150) / n), x0 = centre - each * n / 2;
        for (int k = 0; k < int(options.size()); ++k) {
          dl->AddRectFilled({x0 + each * float(k) + S(2), r1.y - S(13)}, {x0 + each * float(k + 1) - S(2), r1.y - S(9)},
                            k == index ? (enabled ? kGold : greyed) : Rgba(255, 255, 255, 38), S(2));
        }
      }
      if (!enabled) continue;  // no arrows, no clicks
      const ImVec2 mouse = ImGui::GetIO().MousePos;
      const bool on_value = ImGui::IsMouseHoveringRect(v0, v1);
      for (int side : {-1, 1}) {
        const bool lit = on_value && (mouse.x < centre) == (side < 0);
        Chevron(dl, {side < 0 ? v0.x + S(18) : v1.x - S(18), mid}, float(side), lit ? kWhite : active ? kGold : Rgba(255, 255, 255, 80));
      }
      if (clicked && listen_cvar_.empty() && on_value) {
        row_ = i;
        if (s.key_bind) {
          listen_cvar_ = s.cvar;
        } else {
          Change(s, mouse.x < centre ? -1 : +1);
        }
      }
    }
    const size_t total = page->settings.size();
    if (total > visible) {
      const float track = b.y - a.y, thumb = track * float(visible) / float(total), y = a.y + track * float(scroll_) / float(total);
      dl->AddRectFilled({a.x - S(12), a.y}, {a.x - S(9), b.y}, Rgba(255, 255, 255, 22), S(2));
      dl->AddRectFilled({a.x - S(12), y}, {a.x - S(9), y + thumb}, kGold, S(2));
    }
  }

  static void Chevron(ImDrawList* dl, ImVec2 c, float way, ImU32 colour) {
    const ImVec2 points[3] = {{c.x - way * S(4), c.y - S(8)}, {c.x + way * S(4), c.y}, {c.x - way * S(4), c.y + S(8)}};
    dl->AddPolyline(points, 3, colour, 0, S(3));
  }

  // The chosen row's text, on a box as high as it needs.
  void DrawInfo(ImDrawList* dl, ImVec2 a, ImVec2 b) {
    const Setting* s = Selected();
    if (!s) return;
    dl->ChannelsSplit(2);
    dl->ChannelsSetCurrent(1);
    const float pad = S(30), wrap = b.x - a.x - pad * 2;
    float y = a.y + S(26);
    const std::string& title = Tr(s->en, s->de);
    Label(dl, TitleFont(), S(32), {a.x + pad, y}, kWhite, title, wrap);
    y += TextSize(TitleFont(), S(32), title, wrap).y + S(14);
    dl->AddRectFilled({a.x + pad, y}, {a.x + pad + S(64), y + S(3)}, kGold);
    y += S(20);
    // The overview's text is about the controller; with the keyboard in use it says what the
    // keyboard picture shows instead.
    static const std::string kKeyboardHelpEn =
        "Every menu key on the keyboard, and the keys you play with: each shows the controller "
        "button it stands for. You change them on the Keyboard page.";
    static const std::string kKeyboardHelpDe =
        "Alle Men\xC3\xBC-Tasten auf der Tastatur und die Tasten, mit denen du spielst: Auf jeder "
        "steht die Controller-Taste, f\xC3\xBCr die sie steht. "
        "\xC3\x84ndern kannst du sie auf der Seite Tastatur.";
    const bool keyboard_help = keyboard_view_ && IsOverview(*s);
    std::string help = keyboard_help ? Tr(kKeyboardHelpEn, kKeyboardHelpDe) : Tr(s->help_en, s->help_de);
    if (s->launcher_only) {
      help = Tr("Changed in Core of Light: the game's settings, before it starts. ",
                "Wird in Core of Light ge\xC3\xA4ndert: Einstellungen des Spiels, vor dem Start. ") +
             help;
    } else if (const Setting* needs = Enabled(*s) ? nullptr : FindSetting(s->enabled_by)) {
      help = (g_german ? "Nur mit \xE2\x80\x9E" + needs->de + "\xE2\x80\x9C an. " : "Only with \"" + needs->en + "\" on. ") + help;
    }
    if (!help.empty()) {
      Label(dl, BoldFont(), S(21), {a.x + pad, y}, kDim, help, wrap);
      y += TextSize(BoldFont(), S(21), help, wrap).y + S(22);
    }
    // Every choice, the current one lit.
    if (!s->action && !IsOverview(*s) && !OptionsOf(*s).empty()) {
      const auto& options = OptionsOf(*s);
      const int index = IndexOf(*s);
      float x = a.x + pad;
      for (size_t i = 0; i < options.size(); ++i) {
        const std::string& text = Tr(options[i].en, options[i].de);
        const float width = TextSize(BoldFont(), S(18), text).x + S(30);
        if (x + width > b.x - pad && x > a.x + pad) {
          x = a.x + pad;
          y += S(42);
        }
        const bool current = int(i) == index;
        const ImU32 back = current ? kGold : Rgba(255, 255, 255, 22);
        look::CutBox(dl, {x, y}, {x + width, y + S(34)}, S(9), back, back);
        Label(dl, BoldFont(), S(18), {x + S(15), CapCentredY(y + S(17), S(18))}, current ? kInk : kDim, text);
        x += width + S(10);
      }
      y += S(54);
    }
    if (ApplyLater(*s) && !s->launcher_only) {  // a launcher-only row can't change here
      const char* text = Pending(*s) ? Tr("Changed: applies at the next start",
                                          "Ge\xC3\xA4ndert: gilt ab dem n\xC3\xA4" "chsten Start")
                                     : Tr("Applies at the next start",
                                          "Gilt ab dem n\xC3\xA4" "chsten Start");
      look::Diamond(dl, {a.x + pad + S(6), y + S(14)}, S(6), S(10), Pending(*s) ? kGold : Rgba(255, 255, 255, 90));
      Label(dl, BoldFont(), S(18), {a.x + pad + S(24), CapCentredY(y + S(14), S(18))}, Pending(*s) ? kGold : kDim, text);
      y += S(44);
    }
    if (s->buttons) {
      y = DrawButtons(dl, *s, {a.x + pad, y}, {b.x - pad, b.y - S(20)}) + S(12);
    }
    dl->ChannelsSetCurrent(0);
    const ImVec2 end{b.x, std::min(y + S(8), b.y)};
    look::CutBox(dl, a, end, S(24), Rgba(17, 19, 28, 236), Rgba(12, 13, 20, 214));
    look::CutBoxRim(dl, a, end, S(24), look::WithAlpha(kGold, 0.55f), S(1.6f));
    dl->ChannelsMerge();
  }

  // Rings on the controller picture and a line per colour under it. A button setting shows its
  // current choice, one colour per entry; an overview row every button setting of its page, one
  // colour per setting.
  // The keyboard instead of the controller (the menu is used with the keyboard): a button setting
  // marks its keyboard key; the overview marks every menu key of the page, one colour each, and
  // the keys of the keyboard's controller emulation with the button they stand for.
  void DrawKeys(ImDrawList* dl, const Setting& s, ImVec2 a, ImVec2 b) {
    std::vector<input_pictures::KeyMark> marks;
    std::vector<std::pair<ImU32, std::string>> lines;
    auto add_menu_key = [&](const Setting& setting) {
      const char* bind = KeyboardBindOf(setting.cvar);
      if (!bind) return;
      const ImU32 colour = kColours[lines.size() % std::size(kColours)];
      std::string text = Tr(setting.en, setting.de) + ": ";
      const std::vector<std::string> keys = SplitKeys(rex::cvar::GetFlagByName(bind));
      for (size_t i = 0; i < keys.size(); ++i) {
        text += (i ? " / " : "") + input_pictures::KeyLegend(keys[i], g_german);
        marks.push_back({input_pictures::MainKey(keys[i]), colour, {}});
      }
      if (keys.empty()) text += Tr("no key", "keine Taste");
      lines.emplace_back(colour, std::move(text));
    };
    const bool overview = IsOverview(s);
    if (overview) {
      for (const Setting& other : Page()->settings) {
        if (other.buttons && !other.cvar.empty()) add_menu_key(other);
      }
      if (CvarOn("mnk_mode")) {
        // Mouse buttons aren't on the drawn keyboard: a line of their own ("Mouse: Left click X, Right click Y").
        std::string mouse;
        for (const GameKey& k : kGameKeys) {
          for (const std::string& key : SplitKeys(rex::cvar::GetFlagByName(k.cvar))) {
            const std::string main = input_pictures::MainKey(key);
            marks.push_back({main, kGameKeyColour, Tr(k.en, k.de)});
            // The main key, so a bind with a modifier ("Shift+LMB") counts too (code review 2026-12-15).
            if (main == "LMB" || main == "RMB" || main == "MMB") {
              mouse += (mouse.empty() ? "" : ", ") + input_pictures::KeyLegend(main, g_german) + " " + Tr(k.en, k.de);
            }
          }
        }
        lines.emplace_back(kGameKeyColour, Tr("In the game: the controller button each key presses",
                                              "Im Spiel: welche Controller-Taste jede Taste dr\xC3\xBC" "ckt"));
        if (!mouse.empty()) lines.emplace_back(kGameKeyColour, Tr("Mouse: ", "Maus: ") + mouse);
      } else {
        lines.emplace_back(kGameKeyColour,
                           Tr("Playing with the keyboard is off (mnk_mode)",
                              "Spielen mit der Tastatur ist aus (mnk_mode)"));
      }
    } else {
      add_menu_key(s);
    }
    // The keyboard is wide and flat: the lines go right under it.
    const float line_h = S(34);
    const float lines_h = line_h * float(std::max<size_t>(1, lines.size()));
    const float keyboard_h =
        input_pictures::DrawKeyboard(dl, a, {b.x, b.y - lines_h - S(12)}, marks, g_german);
    float y = a.y + keyboard_h + S(24);
    for (const auto& [colour, text] : lines) {
      dl->AddCircleFilled({a.x + S(10), y + S(16)}, S(9), colour);
      float size = S(20);
      while (TextSize(BoldFont(), size, text).x > b.x - a.x - S(30) && size > S(14)) size -= S(1);
      Label(dl, BoldFont(), size, {a.x + S(30), y + S(4)}, kWhite, text);
      y += line_h;
    }
  }

  // Returns where it ends.
  float DrawButtons(ImDrawList* dl, const Setting& s, ImVec2 a, ImVec2 b) {
    if (keyboard_view_) {
      DrawKeys(dl, s, a, b);
      return b.y;
    }
    struct Group {
      std::vector<ButtonEntry> entries;
      std::string label;
    };
    std::vector<Group> groups;
    if (IsOverview(s)) {
      for (const Setting& other : Page()->settings) {
        if (!other.buttons || other.cvar.empty()) continue;
        Group group{ParseButtonEntries(ValueOf(other.cvar)), Tr(other.en, other.de) + ": "};
        for (size_t i = 0; i < group.entries.size(); ++i) {
          group.label += (i ? " / " : "") + EntryName(group.entries[i]);
        }
        if (group.entries.empty()) group.label += Tr("off", "aus");
        groups.push_back(std::move(group));
      }
    } else {
      const auto& options = OptionsOf(s);
      const int index = IndexOf(s);
      const std::string value = index >= 0 ? options[size_t(index)].value : CurrentValue(s);
      for (ButtonEntry& entry : ParseButtonEntries(value)) {
        std::string label = EntryName(entry);
        groups.push_back({{std::move(entry)}, std::move(label)});
      }
    }
    const float line_h = S(34);
    float lines_top = b.y - line_h * float(std::max<size_t>(1, groups.size()));
    std::unordered_map<std::string, int> rings;
    std::vector<look::PadLight> lights;
    for (size_t i = 0; i < groups.size(); ++i) {
      for (const ButtonEntry& entry : groups[i].entries) {
        for (const std::string& button : entry.buttons) lights.push_back({button, kColours[i % std::size(kColours)], rings[button]++});
      }
    }
    const ImVec2 end{b.x, lines_top - S(12)};
    if (g_pad_kind == input_pictures::PadKind::kXbox) {
      lines_top = std::min(lines_top, look::Pad(dl, a, end, lights) + S(24));
    } else {
      std::vector<input_pictures::PadMark> marks;
      for (const look::PadLight& light : lights) marks.push_back({light.button, light.colour, light.ring});
      input_pictures::DrawController(dl, a, end, g_pad_kind, marks);
    }
    float y = lines_top;
    if (groups.empty()) {
      Label(dl, BoldFont(), S(20), {a.x, y + S(4)}, kDim,
            Tr("Off: no controller button", "Aus: keine Controller-Taste"));
    }
    for (size_t i = 0; i < groups.size(); ++i, y += line_h) {
      dl->AddCircleFilled({a.x + S(10), y + S(16)}, S(9), kColours[i % std::size(kColours)]);
      // Long lines get a smaller font so they fit.
      float size = S(20);
      while (TextSize(BoldFont(), size, groups[i].label).x > b.x - a.x - S(30) && size > S(14)) {
        size -= S(1);
      }
      Label(dl, BoldFont(), size, {a.x + S(30), y + S(4)}, kWhite, groups[i].label);
    }
    return y + (groups.empty() ? line_h : 0);
  }

  void DrawFooter(ImDrawList* dl, ImVec2 at, float right) {
    float x = at.x;
    const float y = at.y;
    if (confirm_ || ask_) {
      x += Hint(dl, {x, y}, "A", kAcceptGreen, Tr("Choose", "Ausw\xC3\xA4hlen"), true, "Enter");
      Hint(dl, {x, y}, "B", kBackRed, Tr("Back", "Zur\xC3\xBC" "ck"), true, "Esc");
      return;
    }
    const Setting* s = Selected();
    if (s && s->action) {
      x += Hint(dl, {x, y}, "A", kAcceptGreen, Tr("Open", "\xC3\x96" "ffnen"), true, "Enter");
    } else if (!s || !IsOverview(*s)) {
      x += Hint(dl, {x, y}, "< / >", kHintGrey, Tr("Change", "\xC3\x84ndern"), false);
    }
    x += Hint(dl, {x, y}, "LB / RB", kHintGrey, Tr("Page", "Seite"), false, "Q / E");
    x += Hint(dl, {x, y}, "Y", kYellow, Tr("Save", "Speichern"), true, "Y");
    x += Hint(dl, {x, y}, "B", kBackRed, Tr("Close", "Schlie\xC3\x9F" "en"), true, "Esc");
    bool pending = false;
    for (const SettingsPage& page : g_state.pages) {
      for (const Setting& setting : page.settings) pending = pending || Pending(setting);
    }
    // What happened to the changes, else what still applies later.
    const char* status = nullptr;
    ImU32 status_col = kGold;
    if (Clock::now() - saved_at_ < std::chrono::milliseconds(2500)) {
      status = Tr("Saved", "Gespeichert");
      status_col = Rgba(120, 220, 130);
    } else if (HasUnsaved()) {
      status = Tr("Not saved yet: Y saves", "Noch nicht gespeichert: Y speichert");
    }
    if (status) {
      const ImVec2 ts = TextSize(BoldFont(), S(19), status);
      Label(dl, BoldFont(), S(19), {std::max(x, right - ts.x), y + S(4)}, status_col,
            status);
    } else if (g_state.trimmed && !pending) {
      const char* note = Tr("Graphics and start-up settings are in Core of Light, before the game starts",
                            "Grafik- und Starteinstellungen findest du in Core of Light, vor dem Start");
      const ImVec2 ts = TextSize(BoldFont(), S(19), note);
      Label(dl, BoldFont(), S(19), {std::max(x, right - ts.x), y + S(4)}, kHintGrey,
            note);
    } else if (pending) {
      const char* note = Tr("Changes marked with a dot apply at the next start",
                            "Mit Punkt markierte \xC3\x84nderungen gelten ab dem n\xC3\xA4"
                            "chsten Start");
      const ImVec2 ts = TextSize(BoldFont(), S(19), note);
      Label(dl, BoldFont(), S(19), {std::max(x, right - ts.x), y + S(4)}, kGold, note);
    }
  }

  std::function<void()> on_done_;
  rex::ui::WindowedAppContext* app_context_;
  bool done_ = false;
  bool first_frame_ = true;
  bool waiting_for_release_ = true;
  bool waiting_for_menu_ = false;  // another menu is still closing
  bool confirm_ = false;           // asking about unsaved changes
  int confirm_choice_ = 0;
  bool ask_ = false;               // an action row's question (Setting::confirm_en)
  std::string listen_cvar_;        // a key row waiting for its key (Setting::key_bind)
  int ask_choice_ = 1;
  std::string ask_en_, ask_de_;
  std::function<void()> ask_action_;
  std::function<void()> pending_action_;  // an action row waiting for the menu to close
  Clock::time_point created_ = Clock::now();
  Clock::time_point saved_at_{};
  size_t page_ = 0;
  float turn_ = -1;                // the page the portal stands at, between two while it turns
  float row_y_ = 0;                // where the light goes to the chosen row; 0: there at once
  Clock::time_point page_time_{};  // when the page came
  size_t row_ = 0;
  size_t scroll_ = 0;
  size_t followed_row_ = SIZE_MAX;  // ScrollList's
  float wheel_ = 0.0f;
  Clock::time_point open_time_ = Clock::now();
  std::unordered_map<uint64_t, PadReader> pads_;  // by device
  bool keyboard_view_ = false;  // the controls page shows the keyboard (last used) instead of a pad
};

// UI thread only.
std::unique_ptr<SettingsMenuDialog> g_menu;
rex::ui::ImGuiDrawer* g_drawer = nullptr;
rex::ui::WindowedAppContext* g_app_context = nullptr;

// The pages as listed now: rows whose shown_by cvar is off left out, and a page left empty too.
void ListPages() {
  g_state.pages = g_state.all_pages;
  for (SettingsPage& page : g_state.pages) {
    std::erase_if(page.settings, [](const Setting& s) {
      return !s.shown_by.empty() && !CvarOn(s.shown_by.c_str());
    });
  }
  std::erase_if(g_state.pages, [](const SettingsPage& p) { return p.settings.empty(); });
}

void OpenSettingsMenu() {
  if (g_menu || !g_drawer) return;
  ListPages();
  // Over the portal or the player menu: that one closes like with B (the portal menu puts the
  // figure back), and the settings come up once it is gone.
  bool wait = false;
  if (menu_input::MenuOpen()) {
    if (!menu_input::CloseOpenMenu()) return;
    wait = true;
  }
  g_menu = std::make_unique<SettingsMenuDialog>(
      g_drawer,
      [] {
        // The dialog closes inside its own OnDraw; destroy it afterwards.
        g_app_context->CallInUIThreadDeferred([] { g_menu.reset(); });
      },
      g_app_context, wait);
}

}  // namespace

void RegisterSettingsMenu(rex::ui::ImGuiDrawer* drawer, rex::ui::WindowedAppContext* app_context,
                          std::vector<SettingsPage> pages, std::filesystem::path config_path) {
  g_drawer = drawer;
  g_app_context = app_context;
  RegisterProblemNote(drawer, app_context);
  g_state.pages = std::move(pages);
  g_state.config_path = std::move(config_path);
  // The volume and the frame rate display as saved (the launcher writes them too).
  ApplyGameVolume(REXCVAR_GET(game_volume));
  if (REXCVAR_GET(show_fps) && app_context) app_context->CallInUIThreadDeferred([] { ToggleFpsWindow(); });
  // The game's page first (the owner, 2026-10-25: F4 is mostly opened to leave or restart the
  // game; the frame rate is changed seldom), the others in their order.
  if (auto game = std::find_if(g_state.pages.begin(), g_state.pages.end(),
                               [](const SettingsPage& p) { return p.en == "Game"; });
      game != g_state.pages.end()) {
    std::rotate(g_state.pages.begin(), game, game + 1);
  }
  // The keyboard's keys after the controls page (or at the end), where the SDK has its keyboard.
  if (SettingsPage keys = KeyboardPage(); !keys.settings.empty()) {
    auto controls = std::find_if(g_state.pages.begin(), g_state.pages.end(),
                                 [](const SettingsPage& p) { return p.en == "Controls"; });
    if (controls != g_state.pages.end()) {
      // The keyboard on or off and whose it is come first on its own page. The games have them on their controls page,
      // which holds only the menus' buttons then and is called that (the owner, 2026-12-17).
      auto own = std::stable_partition(controls->settings.begin(), controls->settings.end(), [](const Setting& s) {
        return s.cvar != "mnk_mode" && s.cvar != "keyboard_player";
      });
      keys.settings.insert(keys.settings.begin(), std::make_move_iterator(own),
                           std::make_move_iterator(controls->settings.end()));
      controls->settings.erase(own, controls->settings.end());
      controls->en = "Menu buttons";
      controls->de = "Men\xC3\xBC-Tasten";
    }
    g_state.pages.insert(controls == g_state.pages.end() ? g_state.pages.end() : controls + 1, std::move(keys));
  }
  // The controller's buttons next to them.
  if (SettingsPage pads = ControllerPage(); !pads.settings.empty()) {
    auto keyboard = std::find_if(g_state.pages.begin(), g_state.pages.end(),
                                 [](const SettingsPage& p) { return p.en == "Keyboard"; });
    g_state.pages.insert(keyboard == g_state.pages.end() ? g_state.pages.end() : keyboard + 1, std::move(pads));
  }
  if (REXCVAR_GET(started_by_launcher)) {
    // The launcher has these on the game's card (settings_menu.h). Action rows and the controls
    // overview stay; a page left without rows goes.
    std::vector<SettingsPage> kept;
    for (SettingsPage& page : g_state.pages) {
      if (page.en == "Graphics") continue;
      // The portal mode stays in sight, greyed: players look for it here (Core of Light #58).
      for (Setting& s : page.settings) {
        if (s.cvar == "portal_mode") s.launcher_only = true;
      }
      std::erase_if(page.settings, [](const Setting& s) {
        return ApplyLater(s) && !s.launcher_only && !s.keep_when_launched;
      });
      if (!page.settings.empty()) kept.push_back(std::move(page));
    }
    g_state.trimmed = true;
    g_state.pages = std::move(kept);
  }
  for (const SettingsPage& page : g_state.pages) {
    for (const Setting& s : page.settings) {
      if (!s.cvar.empty()) g_state.startup[s.cvar] = rex::cvar::GetFlagByName(s.cvar);
    }
  }
  g_state.all_pages = g_state.pages;
  menu_input::SetButtonHandler(menu_input::ButtonAction::kSettingsMenu,
                               [](DeviceId device, uint32_t) {
                                 if (!g_app_context) return;
                                 g_app_context->CallInUIThread([device] {
                                   g_opened_by_keyboard = false;
                                   g_opened_by_device = device;
                                   OpenSettingsMenu();
                                 });
                               });
  // With the menu open, F4 is read by the menu itself (like B, so unsaved changes are asked about).
  rex::ui::RegisterBind("bind_settings_menu", "F4", "Open or close the settings menu", [] {
    if (g_menu) return;
    g_opened_by_keyboard = true;
    g_opened_by_device.reset();
    OpenSettingsMenu();
  });
}

void SetControllerPicture(ControllerPicture picture) { g_picture = std::move(picture); }

void ShutdownSettingsMenu() {
  g_menu.reset();
  ShutdownProblemNote();
}

namespace {

// The game's own window closed as by its X (or Alt+F4): the app shuts down as usual.
void CloseGameWindow() {
#if defined(_WIN32)
  EnumWindows(
      [](HWND window, LPARAM) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid != GetCurrentProcessId() || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) {
          return TRUE;
        }
        PostMessageW(window, WM_CLOSE, 0, 0);
        return FALSE;
      },
      0);
#else
  SDL_Event ev{};
  ev.type = SDL_EVENT_QUIT;
  SDL_PushEvent(&ev);
#endif
}

// The same exe with the same command line (without an earlier restart's wait), told to wait for
// this process; then this one closes.
void RestartGame() {
#if defined(_WIN32)
  wchar_t exe[MAX_PATH] = L"", dir[MAX_PATH] = L"";
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  GetCurrentDirectoryW(MAX_PATH, dir);
  std::wstring line = GetCommandLineW();
  for (size_t at; (at = line.find(L" --restart_wait_pid=")) != std::wstring::npos;) {
    const size_t end = line.find(L' ', at + 1);
    line.erase(at, end == std::wstring::npos ? std::wstring::npos : end - at);
  }
  line += L" --restart_wait_pid=" + std::to_wstring(GetCurrentProcessId());
  STARTUPINFOW startup = {sizeof(startup)};
  PROCESS_INFORMATION info = {};
  if (!CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, 0, nullptr, dir, &startup, &info)) {
    REXLOG_WARN("Settings menu: could not start the game again");
    return;
  }
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  REXLOG_INFO("Settings menu: restarting");
#elif defined(__linux__)
  std::error_code ec;
  const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (ec || exe.empty()) {
    REXLOG_WARN("Settings menu: could not resolve own executable for restart");
    return;
  }
  std::vector<std::string> args;
  {
    std::ifstream in("/proc/self/cmdline", std::ios::binary);
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    size_t pos = 0;
    while (pos < raw.size()) {
      const size_t nul = raw.find('\0', pos);
      std::string arg = raw.substr(pos, nul == std::string::npos ? std::string::npos : nul - pos);
      pos = nul == std::string::npos ? raw.size() : nul + 1;
      if (arg.starts_with("--restart_wait_pid=")) continue;
      if (arg == "--restart_wait_pid") {
        const size_t next_nul = raw.find('\0', pos);
        pos = next_nul == std::string::npos ? raw.size() : next_nul + 1;
        continue;
      }
      args.push_back(std::move(arg));
    }
  }
  if (args.empty()) args.push_back(exe.string());
  args.push_back("--restart_wait_pid=" + std::to_string(getpid()));
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (std::string& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);
  const pid_t pid = fork();
  if (pid < 0) {
    REXLOG_WARN("Settings menu: could not start the game again");
    return;
  }
  if (pid == 0) {
    execv(exe.c_str(), argv.data());
    _exit(127);
  }
  REXLOG_INFO("Settings menu: restarting");
#endif
  CloseGameWindow();
}

}  // namespace


void AddFrameRateDisplay(SettingsPage& page) {
  Setting fps;
  fps.cvar = "show_fps";
  fps.en = "Frame rate display";
  fps.de = "FPS-Anzeige";
  fps.help_en = "Shows the game's frame rate in the top left corner. F3 switches it in the game too.";
  fps.help_de = "Zeigt oben links die Bildrate des Spiels. F3 schaltet sie im Spiel auch um.";
  page.settings.push_back(std::move(fps));
  // Min / avg / max under it (the SDK's debug_overlay_compact_stats, rexglue-sdk feat/overlay-fps-stats; a speedrunner's
  // wish, Core of Light #175). With an SDK without that cvar the row isn't shown.
  if (rex::cvar::GetFlagInfo("debug_overlay_compact_stats")) {
    Setting fps_stats;
    fps_stats.cvar = "debug_overlay_compact_stats";
    fps_stats.en = "Frame rate details";
    fps_stats.de = "FPS-Details";
    fps_stats.help_en = "Under the frame rate: the lowest, average and highest of the last five seconds.";
    fps_stats.help_de = "Unter der Bildrate: die niedrigste, mittlere und h\xC3\xB6" "chste der letzten f\xC3\xBC" "nf Sekunden.";
    page.settings.push_back(std::move(fps_stats));
  }
}

void AddQuitSettings(SettingsPage& page) {
  // The game's volume and the frame rate display, on every game's "Spiel" page (they come before
  // the rows below, which every game adds last).
  Setting volume;
  volume.cvar = "game_volume";
  volume.en = "Volume";
  volume.de = "Lautst\xC3\xA4rke";
  volume.help_en = "How loud the game is, heard while you change it.\n"
                   "\n"
                   "Windows' own volume stays as it is.";
  volume.help_de = "Wie laut das Spiel ist, schon beim Verstellen zu h\xC3\xB6ren.\n"
                   "\n"
                   "Die Lautst\xC3\xA4rke von Windows bleibt, wie sie ist.";
  for (int p = 0; p <= 100; p += 10) {
    const std::string label = p == 0 ? std::string() : std::to_string(p) + " %";
    volume.options.push_back({std::to_string(p), p == 0 ? "Off" : label, p == 0 ? "Aus" : label});
  }
  page.settings.push_back(std::move(volume));
  // Sound output (audio_channels, SDK): headphones on an output Windows has set up as 5.1 or 7.1
  // play only front left and right, and voices a game puts on the center channel alone are lost
  // (Spyro's Adventure's movies, Core of Light #61). Stereo mixes the center into both sides, and
  // is the default since 2026-11-25 (ApplyGraphicsDefaults; Core of Light #154).
  Setting output;
  output.cvar = "audio_channels";
  output.en = "Sound output";
  output.de = "Tonausgabe";
  output.help_en = "Stereo (the default) mixes the sound down to two channels, so no voices are lost "
                   "with headphones or two speakers, whatever Windows has the output set up as.\n"
                   "\n"
                   "Automatic plays surround sound when Windows has the output set up for it: pick it "
                   "for real surround speakers. Takes effect after a restart.";
  output.help_de = "Stereo (Standard) mischt den Ton auf zwei Kan\xC3\xA4le herunter, so fehlen mit "
                   "Kopfh\xC3\xB6rern oder zwei Lautsprechern keine Stimmen, egal wie Windows den "
                   "Ausgang eingerichtet hat.\n"
                   "\n"
                   "Automatisch spielt Raumklang, wenn Windows den Ausgang daf\xC3\xBCr eingerichtet hat: "
                   "das Richtige f\xC3\xBCr echte Raumklang-Boxen. Wirkt nach einem Neustart.";
  output.options = {{"auto", "Automatic", "Automatisch"}, {"stereo", "Stereo", "Stereo"}};
  page.settings.push_back(std::move(output));
  // Problem melden (problem_note.h): the picture of this moment, the kind of problem, a few words.
  Setting report;
  report.en = "Report a problem";
  report.de = "Problem melden";
  // The quick note's key as set (F12 unless bind_quick_problem_note says otherwise).
  const std::string quick_key = QuickProblemNoteKey();
  report.help_en =
      "Keeps the picture of this moment and what kind of problem it is (and a few words typed on the "
      "keyboard if you like).\n" +
      quick_key + " in the game does it at once, without this menu: the picture, the place and the settings.\n"
      "\n"
      "It also puts a report file on your desktop (this game's settings and logs) to attach to an issue.";
  report.help_de =
      "Speichert das Bild von genau jetzt und welche Art Problem es ist (auf Wunsch mit ein paar "
      "Worten von der Tastatur).\n" +
      quick_key + " im Spiel macht das sofort, ohne dieses Men\xC3\xBC: Bild, Ort und Einstellungen.\n"
      "\n"
      "Dazu legt es eine Bericht-Datei auf deinen Desktop (Einstellungen und Logs dieses Spiels), die du an "
      "ein Issue h\xC3\xA4ngst.";
  report.action = [] { OpenProblemNote(); };
  Setting quit;
  quit.en = "Quit the game";
  quit.de = "Spiel beenden";
  quit.help_en = "Closes the game, as its window's X does. What the game saved stays saved.";
  quit.help_de =
      "Schlie\xC3\x9F" "t das Spiel wie das X des Fensters. Was das Spiel gespeichert hat, bleibt "
      "gespeichert.";
  quit.confirm_en = "Quit the game?";
  quit.confirm_de = "Spiel beenden?";
  quit.action = [] { CloseGameWindow(); };
  // At the top of the page, above the game's own rows (the owner, 2026-12-17): F4 is opened mostly to leave, and these were
  // the last rows of it. Quit and Restart ask first, so an A too many closes nothing.
  std::vector<Setting> top;
  top.push_back(std::move(quit));
  Setting restart;
  restart.en = "Restart the game";
  restart.de = "Spiel neu starten";
  restart.help_en =
      "Closes the game and starts it again, for the settings that apply only from the next start.";
  restart.help_de =
      "Schlie\xC3\x9F" "t das Spiel und startet es wieder, f\xC3\xBC" "r die Einstellungen, die "
      "erst beim n\xC3\xA4" "chsten Start gelten.";
  restart.confirm_en = "Restart the game?";
  restart.confirm_de = "Spiel neu starten?";
  restart.action = [] { RestartGame(); };
  if (!REXCVAR_GET(started_by_launcher)) top.push_back(std::move(restart));
  top.push_back(std::move(report));
  page.settings.insert(page.settings.begin(), std::make_move_iterator(top.begin()), std::make_move_iterator(top.end()));
}

void WaitForRestartedInstance() {
  const uint32_t pid = REXCVAR_GET(restart_wait_pid);
  if (!pid) return;
#if defined(_WIN32)
  if (HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
    const bool ended = WaitForSingleObject(old, 20000) == WAIT_OBJECT_0;
    CloseHandle(old);
    REXLOG_INFO("Settings menu: restarted; the old game {}", ended ? "has ended" : "is still running");
  }
#else
  bool ended = true;
  for (int i = 0; i < 400; ++i) {
    if (kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH) {
      ended = true;
      break;
    }
    ended = false;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  REXLOG_INFO("Settings menu: restarted; the old game {}", ended ? "has ended" : "is still running");
#endif
}

namespace {

// A screen as SDL numbers them on Windows (SDL_windowsmodes.c WIN_AddDisplays: the main one first,
// then the others in EnumDisplayMonitors' order, each only if its mode reads), so a number here is
// the SDK's `monitor` (window_sdl.cpp centres the window on SDL_GetDisplays()[monitor - 1] before
// it goes fullscreen).
struct MonitorScreen {
  std::wstring device;        // the screen's GDI name, "\\.\DISPLAY2"
  std::string name;           // the monitor's own name ("DELL U2719D"); empty if Windows has none
  int width = 0, height = 0;  // its mode in pixels, whatever its scaling
};

std::vector<MonitorScreen> ScreensInSdlOrder() {
  std::vector<MonitorScreen> screens;
#if defined(_WIN32)
  struct Pass {
    std::vector<MonitorScreen>* screens;
    bool primary;
  };
  for (const bool primary : {true, false}) {
    Pass pass{&screens, primary};
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
          Pass& pass = *reinterpret_cast<Pass*>(data);
          MONITORINFOEXW info = {};
          info.cbSize = sizeof(info);
          if (!GetMonitorInfoW(monitor, &info) || ((info.dwFlags & MONITORINFOF_PRIMARY) != 0) != pass.primary) {
            return TRUE;
          }
          DEVMODEW mode = {};
          mode.dmSize = sizeof(mode);
          if (!EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) return TRUE;
          pass.screens->push_back({info.szDevice, {}, int(mode.dmPelsWidth), int(mode.dmPelsHeight)});
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&pass));
  }
  // The monitors' own names, from the active display paths: the source is the screen (its GDI
  // name), the target the monitor on it. A cloned screen keeps its first monitor's name.
  UINT32 path_count = 0, mode_count = 0;
  if (screens.empty() ||
      GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS) {
    return screens;
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr) !=
      ERROR_SUCCESS) {
    return screens;
  }
  paths.resize(path_count);
  for (const DISPLAYCONFIG_PATH_INFO& path : paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path.sourceInfo.adapterId;
    source.header.id = path.sourceInfo.id;
    DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
    target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    target.header.size = sizeof(target);
    target.header.adapterId = path.targetInfo.adapterId;
    target.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
        DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS) {
      continue;
    }
    char name[256] = {};
    if (WideCharToMultiByte(CP_UTF8, 0, target.monitorFriendlyDeviceName, -1, name, sizeof(name), nullptr,
                            nullptr) <= 1) {
      continue;
    }
    for (MonitorScreen& screen : screens) {
      if (screen.name.empty() && screen.device == source.viewGdiDeviceName) screen.name = name;
    }
  }
#else
  const bool video_inited = (SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) != 0;
  if (!video_inited && !SDL_InitSubSystem(SDL_INIT_VIDEO)) return screens;
  int display_count = 0;
  if (SDL_DisplayID* displays = SDL_GetDisplays(&display_count)) {
    for (int i = 0; i < display_count; ++i) {
      const char* name = SDL_GetDisplayName(displays[i]);
      const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(displays[i]);
      if (mode && mode->w > 0 && mode->h > 0) {
        screens.push_back({{}, name ? name : "", mode->w, mode->h});
      }
    }
    SDL_free(displays);
  }
  if (!video_inited) SDL_QuitSubSystem(SDL_INIT_VIDEO);
#endif
  return screens;
}

}  // namespace

void ResolutionFromScreenIfAutomatic() {
  if (!rex::cvar::GetFlagByName("settings_schema").empty()) return;  // the launcher shows the file's value
  if (!rex::cvar::GetFlagByName("resolution").empty() || !CvarOn("fullscreen")) return;
  // The mode in pixels of the screen the game opens on (`monitor`, MonitorSetting; else the
  // primary one), whatever its scaling (under Gamescope: its output). A second screen with another
  // size or shape would otherwise get the main one's picture.
  int width = 0, height = 0;
  const int chosen = std::atoi(rex::cvar::GetFlagByName("monitor").c_str());
  const std::vector<MonitorScreen> screens = ScreensInSdlOrder();
  if (chosen > 0 && chosen <= int(screens.size())) {
    width = screens[size_t(chosen) - 1].width;
    height = screens[size_t(chosen) - 1].height;
  } else if (chosen <= 0 && !screens.empty()) {
    width = screens[0].width;
    height = screens[0].height;
  }
#if defined(_WIN32)
  if (width <= 0 || height <= 0) {
    DEVMODEW mode = {};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode) || !mode.dmPelsWidth || !mode.dmPelsHeight) {
      return;
    }
    width = int(mode.dmPelsWidth);
    height = int(mode.dmPelsHeight);
  }
#endif
  if (width <= 0 || height <= 0) return;
  const std::string size = std::to_string(width) + "x" + std::to_string(height);
  rex::cvar::SetFlagByName("resolution", size.c_str());
  REXLOG_INFO("Settings menu: resolution automatic in fullscreen, the screen's {}", size);
}

Setting MonitorSetting() {
  Setting monitor;
  monitor.cvar = "monitor";
  monitor.en = "Monitor";
  monitor.de = "Bildschirm";
  monitor.help_en = "Which screen the game opens on, from the next start.\n"
                    "Automatic: the one Windows picks, usually the main screen (1).";
  monitor.help_de = "Auf welchem Bildschirm sich das Spiel \xC3\xB6" "ffnet, ab dem n\xC3\xA4" "chsten Start.\n"
                    "Automatisch: der, den Windows nimmt, meist der Hauptbildschirm (1).";
  monitor.restart = true;
  monitor.options.push_back({"0", "Automatic", "Automatisch"});
  const std::vector<MonitorScreen> screens = ScreensInSdlOrder();
  if (screens.empty()) {  // not Windows, or nothing read: the numbers alone
    for (int i = 1; i <= 4; ++i) monitor.options.push_back({std::to_string(i), std::to_string(i), std::to_string(i)});
    return monitor;
  }
  for (size_t i = 0; i < screens.size(); ++i) {
    const MonitorScreen& s = screens[i];
    const std::string size = std::to_string(s.width) + "x" + std::to_string(s.height);
    const std::string label =
        std::to_string(i + 1) + ": " + (s.name.empty() ? size : s.name + " (" + size + ")");
    monitor.options.push_back({std::to_string(i + 1), label, label});
  }
  const int saved = std::atoi(rex::cvar::GetFlagByName("monitor").c_str());
  if (saved > int(screens.size())) {
    const std::string number = std::to_string(saved);
    monitor.options.push_back({number, number + ": not connected", number + ": nicht angeschlossen"});
  }
  return monitor;
}

}  // namespace skylanders
