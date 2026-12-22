#include "hdr_calibration.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>

#include <imgui.h>
#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ui/d3d12/d3d12_hdr.h>
#include <rex/ui/imgui_dialog.h>

#include "portal_rex/menu_draw.h"
#include "portal_rex/portal_menu_input.h"
#include "portal_rex/settings_file.h"

namespace giantsrecomp {
namespace {

using namespace skylanders::menu_draw;
namespace menu_input = skylanders::menu_input;
using Clock = std::chrono::steady_clock;

const char* Tr(const char* en, const char* de) { return GermanText() ? de : en; }

struct Step {
  const char* cvar;
  int automatic, least, most;
  const char *title_en, *title_de, *help_en, *help_de;
};
constexpr Step kSteps[] = {
    {"hdr_peak", 0, 200, 4000, "BRIGHTEST LIGHT", "HELLSTES LICHT",
     "Raise the number until the diamond in the square is just gone.",
     "Die Zahl erh\xC3\xB6hen, bis die Raute im Quadrat gerade verschwindet."},
    {"hdr_white", 0, 80, 500, "WHITE", "WEISS",
     "Set the sheet as bright as white paper in your room. The whole picture follows it. "
     "Above it, only sunlight, fire and glowing things go on.",
     "Das Blatt so hell einstellen wie wei\xC3\x9F" "es Papier in deinem Zimmer. Das ganze Bild richtet sich danach. "
     "Heller werden nur Sonnenlicht, Feuer und Leuchtendes."},
    {"hdr_gamma", 220, 180, 260, "DARK PARTS", "DUNKLE STELLEN",
     "The left diamond should be easy to see, the middle one only just, the right one not at all.",
     "Die linke Raute soll gut zu sehen sein, die mittlere gerade noch, die rechte gar nicht."},
};
constexpr int kStepCount = int(std::size(kSteps));

int Read(const Step& step) { return std::atoi(rex::cvar::GetFlagByName(step.cvar).c_str()); }

// The next value that way: finer steps where they show more.
constexpr int Next(const Step& step, int now, int way) {
  const int grid = step.automatic ? 5 : now + (way > 0) <= 600 ? 10 : now + (way > 0) <= 1500 ? 50 : 100;
  const int next = way > 0 ? (now / grid + 1) * grid : ((now + grid - 1) / grid - 1) * grid;
  return std::clamp(next, step.least, step.most);
}
static_assert(Next(kSteps[0], 1015, 1) == 1050 && Next(kSteps[0], 1015, -1) == 1000);
static_assert(Next(kSteps[0], 600, 1) == 650 && Next(kSteps[0], 600, -1) == 590 && Next(kSteps[0], 4000, 1) == 4000);
static_assert(Next(kSteps[2], 220, 1) == 225 && Next(kSteps[2], 180, -1) == 180);

class HdrCalibrationDialog final : public rex::ui::ImGuiDialog {
 public:
  HdrCalibrationDialog(rex::ui::ImGuiDrawer* drawer, std::filesystem::path settings_path)
      : ImGuiDialog(drawer), settings_path_(std::move(settings_path)) {
    for (int i = 0; i < kStepCount; ++i) before_[i] = Read(kSteps[i]);
    menu_input::SetMenuOpen(true);
    menu_input::SetMenuCloser([this] { Leave(false); });
  }
  ~HdrCalibrationDialog() override { Leave(false); }

  bool done() const { return done_; }

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (done_) return;
    SetScale(io.DisplaySize.y / 1080.0f);
    const rex::ui::d3d12::HdrScreen screen = rex::ui::d3d12::GetHdrScreen();
    const bool works = screen.brightest > 0;
    HandleInput(works, screen);
    if (done_) return;
    rex::ui::d3d12::ShowHdrPeakTest(works && step_ == 0);

    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##hdr_calibration", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    // White is judged beside the game's picture, the others in the dark.
    if (!works || step_ != 1) dl->AddRectFilled({0, 0}, {W, H}, Rgba(0, 0, 0));
    if (works && step_ == 1) {
      const ImVec2 a{W / 2 - S(190), H * 0.36f - S(230)}, b{W / 2 + S(190), H * 0.36f + S(230)};
      dl->AddRectFilled(a, b, kWhite);
      for (int i = 0; i < 9; ++i) {  // writing, to see the sheet as paper
        const float y = a.y + S(60) + i * S(40);
        dl->AddRectFilled({a.x + S(40), y}, {b.x - S(i % 4 == 3 ? 150 : 40), y + S(6)}, Rgba(70, 70, 70));
      }
    }
    if (works && step_ == 2) {
      const int shades[] = {20, 6, 1};  // at 200 nits and a gamma of 2.2: 0.7, 0.05 and 0.001 nits
      for (int i = 0; i < 3; ++i) {
        const ImVec2 c{W / 2 + (i - 1) * S(360), H * 0.36f};
        const float r = S(130);
        dl->AddQuadFilled({c.x, c.y - r}, {c.x + r, c.y}, {c.x, c.y + r}, {c.x - r, c.y}, Rgba(shades[i], shades[i], shades[i]));
      }
    }

    const Step& step = kSteps[step_];
    const ImVec2 p0{W / 2 - S(560), H - S(390)}, p1{W / 2 + S(560), H - S(50)};
    DrawPanel(dl, p0, p1);
    auto centered = [&](ImFont* font, float size, float y, ImU32 color, const std::string& text) {
      Label(dl, font, size, {W / 2 - TextSize(font, size, text).x / 2, y}, color, text);
    };
    if (!works) {
      centered(TitleFont(), S(36), p0.y + S(30), kGold, Tr("HDR IS OFF", "HDR IST AUS"));
      Label(dl, BoldFont(), S(24), {p0.x + S(50), p0.y + S(110)}, kWhite,
            rex::ui::d3d12::Hdr() ? Tr("Windows says this screen shows no HDR. Windows key + Alt + B turns it on, or Settings, "
                                       "System, Display. This page goes on by itself then.",
                                       "Laut Windows zeigt dieser Bildschirm kein HDR. Windows-Taste + Alt + B schaltet es ein, "
                                       "oder Einstellungen, System, Anzeige. Danach geht es hier von selbst weiter.")
                                  : Tr("Turn HDR on in the settings (F4) first.",
                                       "Erst HDR in den Einstellungen (F4) einschalten."),
            p1.x - p0.x - S(100));
    } else {
      centered(TitleFont(), S(36), p0.y + S(24), kGold,
               std::to_string(step_ + 1) + "/" + std::to_string(kStepCount) + "  " + Tr(step.title_en, step.title_de));
      Label(dl, BoldFont(), S(23), {p0.x + S(50), p0.y + S(84)}, kWhite, Tr(step.help_en, step.help_de), p1.x - p0.x - S(100));
      const int now = Shown(step, screen);
      const float x0 = p0.x + S(110), x1 = p1.x - S(110), y = p0.y + S(196);
      const float part = float(now - step.least) / float(step.most - step.least);
      // Peaks go over a wide range: more room for the usual ones.
      const float at = x0 + (x1 - x0) * std::clamp(step_ == 0 ? std::sqrt(std::max(part, 0.0f)) : part, 0.0f, 1.0f);
      dl->AddRectFilled({x0, y - S(5)}, {x1, y + S(5)}, Rgba(24, 30, 70), S(5));
      dl->AddRectFilled({x0, y - S(5)}, {at, y + S(5)}, kGold, S(5));
      dl->AddCircleFilled({at, y}, S(13), kWhite);
      char number[64];
      if (step.automatic) {
        std::snprintf(number, sizeof(number), "%.2f", now / 100.0f);
      } else {
        std::snprintf(number, sizeof(number), "%d nits", now);
      }
      std::string text = number;
      if (Read(step) == step.automatic) {
        text += step_ == 0   ? Tr("  (what the screen says)", "  (was der Bildschirm sagt)")
                : step_ == 1 ? Tr("  (as in Windows)", "  (wie in Windows)")
                             : Tr("  (usual)", "  (\xC3\xBC" "blich)");
      }
      centered(BoldFont(), S(26), y + S(24), kWhite, text);
    }
    float x = p0.x + S(50);
    const float hy = p1.y - S(46);
    if (works) {
      x += Hint(dl, {x, hy}, "A", kAcceptGreen, step_ + 1 < kStepCount ? Tr("Next", "Weiter") : Tr("Done", "Fertig"), true, "Enter");
      x += Hint(dl, {x, hy}, "X", kDetailsBlue, Tr("Automatic", "Automatisch"), true, "X");
    }
    Hint(dl, {x, hy}, "B", kBackRed, step_ && works ? Tr("Back", "Zur\xC3\xBC" "ck") : Tr("Cancel", "Abbrechen"), true, "Esc");
    ImGui::End();
  }

 private:
  static int Shown(const Step& step, const rex::ui::d3d12::HdrScreen& screen) {
    const int set = Read(step);
    if (set || step.automatic) return set;
    const float automatic = &step == &kSteps[0] ? screen.brightest : screen.windows_white ? screen.windows_white : 200;
    return int(automatic + 0.5f);
  }

  void HandleInput(bool works, const rex::ui::d3d12::HdrScreen& screen) {
    using namespace rex::input;
    const auto now = Clock::now();
    int way = 0;
    bool next = ImGui::IsKeyPressed(ImGuiKey_Enter, false), back = ImGui::IsKeyPressed(ImGuiKey_Escape, false),
         automatic = ImGui::IsKeyPressed(ImGuiKey_X, false);
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) --way;
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) ++way;
    for (const menu_input::ConnectedDevice& device : menu_input::ConnectedDevices()) {
      if (!device.pollable || device.guest) continue;  // the co-op guest steers none of the host's screens
      const auto pad = menu_input::ReadPad(device.id);
      if (!pad) continue;
      Held& held = pads_[uint64_t(device.id)];
      const uint16_t buttons = pad->buttons, pressed = held.seen ? buttons & ~held.buttons : 0;
      const float x = float(int16_t(pad->thumb_lx)) / 32767;
      const int to = (buttons & X_INPUT_GAMEPAD_DPAD_RIGHT) || x > 0.55f ? 1 : (buttons & X_INPUT_GAMEPAD_DPAD_LEFT) || x < -0.55f ? -1 : 0;
      if (held.seen && to && (to != held.way || now >= held.again)) {
        way += to;
        held.again = now + std::chrono::milliseconds(to != held.way ? 380 : 60);
      }
      // The first read only notes what is held already, the A that chose this in the settings among it.
      held.seen = true;
      held.buttons = buttons;
      held.way = to;
      next |= (pressed & X_INPUT_GAMEPAD_A) != 0;
      back |= (pressed & X_INPUT_GAMEPAD_B) != 0;
      automatic |= (pressed & X_INPUT_GAMEPAD_X) != 0;
    }
    if (back && (!works || !step_)) return Leave(false);
    if (!works) return;
    const Step& step = kSteps[step_];
    if (way) rex::cvar::SetFlagByName(step.cvar, std::to_string(Next(step, Shown(step, screen), way > 0 ? 1 : -1)));
    if (automatic) rex::cvar::SetFlagByName(step.cvar, std::to_string(step.automatic));
    if (back) {
      --step_;
    } else if (next && ++step_ == kStepCount) {
      step_ = kStepCount - 1;
      Leave(true);
    }
  }

  void Leave(bool keep) {
    if (done_) return;
    done_ = true;
    rex::ui::d3d12::ShowHdrPeakTest(false);
    menu_input::SetMenuOpen(false);
    for (int i = 0; i < kStepCount; ++i) {
      const int value = Read(kSteps[i]);
      if (value == before_[i]) continue;
      if (!keep) {
        rex::cvar::SetFlagByName(kSteps[i].cvar, std::to_string(before_[i]));
      } else if (!skylanders::StoreSetting(settings_path_, kSteps[i].cvar, std::to_string(value))) {
        REXLOG_WARN("HDR calibration: {} not saved", kSteps[i].cvar);
      }
    }
    if (keep) REXLOG_INFO("HDR calibration: peak {}, white {}, gamma {}", Read(kSteps[0]), Read(kSteps[1]), Read(kSteps[2]));
  }

  struct Held {
    bool seen = false;
    uint16_t buttons = 0;
    int way = 0;
    Clock::time_point again;
  };
  std::filesystem::path settings_path_;
  std::unordered_map<uint64_t, Held> pads_;
  int before_[kStepCount];
  int step_ = 0;
  bool done_ = false;
};

rex::ui::ImGuiDrawer* g_drawer = nullptr;
std::filesystem::path g_settings_path;
std::unique_ptr<HdrCalibrationDialog> g_dialog;  // UI thread only; a closed one stays until the next

}  // namespace

void RegisterHdrCalibration(rex::ui::ImGuiDrawer* drawer, const std::filesystem::path& settings_path) {
  g_drawer = drawer;
  g_settings_path = settings_path;
}

void OpenHdrCalibration() {
  if (!g_drawer || (g_dialog && !g_dialog->done())) return;
  g_dialog.reset();
  g_dialog = std::make_unique<HdrCalibrationDialog>(g_drawer, g_settings_path);
}

void ShutdownHdrCalibration() {
  g_dialog.reset();
  g_drawer = nullptr;
}

}  // namespace giantsrecomp
