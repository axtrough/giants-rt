#include "saves.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

#include <imgui.h>
#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "dev/where.h"
#include "game/game_text.h"
#include "game/portal_prompt_watch.h"
#include "hooks/save_state.h"
#include "portal/figure_catalog.h"
#include "portal/software/software_portal.h"
#include "portal_rex/menu_draw.h"
#include "portal_rex/png_file.h"
#include "portal_rex/portal_menu.h"
#include "portal_rex/portal_menu_input.h"
#include "portal_rex/portal_rex.h"

REXCVAR_DEFINE_INT32(autosave_minutes, 5, "Game", "Save the whole game by itself every so many minutes and in each new level (0: never)")
    .range(0, 120)
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace giantsrecomp {
namespace {

using namespace skylanders::menu_draw;
namespace fs = std::filesystem;
namespace menu_input = skylanders::menu_input;
namespace portal = skylanders::portal;
using Clock = std::chrono::steady_clock;

const char* Tr(const char* en, const char* de) { return GermanText() ? de : en; }

enum class Kind { kOwn, kQuick, kAuto };
constexpr const char* kKinds[] = {"own", "quick", "auto"};
constexpr size_t kKeep[] = {SIZE_MAX, 5, 3};  // of each kind; the oldest beyond it go

struct Toy {
  int slot = 0;
  portal::FigureData data{};
  fs::path file;
};
struct Save {
  std::string id;  // its files: <id>.state, .png and, last, .txt
  Kind kind = Kind::kOwn;
  int64_t time = 0;
  std::string level, title, figure;
  std::vector<Toy> toys;
};

fs::path g_folder, g_user_data;
std::mutex g_mutex;  // what follows, down to the blank line
std::vector<Save> g_saves;  // the newest first
struct Job {
  std::optional<Kind> save;
  std::shared_ptr<const State> state;  // to go back to
  Save from;
  Clock::time_point until{};
};
std::optional<Job> g_job;

std::atomic<bool> g_working{false};  // a save is being written or read
std::atomic<bool> g_still{false};    // the menu is open
std::thread g_worker;                // started only by who set g_working
rex::ui::ImGuiDrawer* g_drawer = nullptr;
rex::ui::ImmediateDrawer* g_immediate = nullptr;
rex::ui::WindowedAppContext* g_app = nullptr;

void Say(const char* en, const char* de) { skylanders::PostPortalToast(en, de); }

std::string Utf8(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}
fs::path FromUtf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

fs::path FileOf(const std::string& id, const char* extension) { return g_folder / (id + extension); }

bool WriteText(const Save& save) {
  const fs::path file = FileOf(save.id, ".txt"), beside = FileOf(save.id, ".new");
  {
    std::ofstream to(beside, std::ios::binary);
    to << "kind " << kKinds[int(save.kind)] << "\ntime " << save.time << "\nlevel " << save.level << "\ntitle " << save.title
       << "\nfigure " << save.figure << "\n";
    for (const Toy& toy : save.toys) {
      std::string hex;
      for (const uint8_t byte : toy.data) hex += fmt::format("{:02x}", byte);
      to << "toy " << toy.slot << " " << hex << " " << Utf8(toy.file) << "\n";
    }
    if (!to.flush()) return false;
  }
  std::error_code ec;
  fs::rename(beside, file, ec);
  return !ec;
}

std::optional<Save> ReadText(const fs::path& file) {
  std::ifstream from(file, std::ios::binary);
  Save save;
  save.id = Utf8(file.stem());
  for (std::string line; std::getline(from, line);) {
    const size_t space = line.find(' ');
    if (space == std::string::npos) continue;
    const std::string what = line.substr(0, space), value = line.substr(space + 1);
    if (what == "kind") {
      for (int i = 0; i < 3; ++i) if (value == kKinds[i]) save.kind = Kind(i);
    } else if (what == "time") {
      save.time = std::strtoll(value.c_str(), nullptr, 10);
    } else if (what == "level") {
      save.level = value;
    } else if (what == "title") {
      save.title = value;
    } else if (what == "figure") {
      save.figure = value;
    } else if (what == "toy") {
      Toy toy;
      std::istringstream in(value);
      std::string hex, name;
      if (!(in >> toy.slot >> hex) || hex.size() != toy.data.size() * 2 ||
          hex.find_first_not_of("0123456789abcdef") != std::string::npos) return std::nullopt;
      std::getline(in >> std::ws, name);
      for (size_t i = 0; i < toy.data.size(); ++i) toy.data[i] = uint8_t(std::stoi(hex.substr(i * 2, 2), nullptr, 16));
      toy.file = FromUtf8(name);
      save.toys.push_back(std::move(toy));
    }
  }
  std::error_code ec;
  if (!save.time || save.level.empty() || !fs::exists(FileOf(save.id, ".state"), ec)) return std::nullopt;
  return save;
}

void Delete(const std::string& id) {
  std::error_code ec;
  for (const char* extension : {".txt", ".state", ".png"}) fs::remove(FileOf(id, extension), ec);
  std::lock_guard lock(g_mutex);
  std::erase_if(g_saves, [&](const Save& save) { return save.id == id; });
}

std::vector<Toy> ToysOn() {
  std::vector<Toy> toys;
  auto* on = skylanders::GetSoftwarePortal();
  for (int slot = 0; on && slot < portal::kMaxFigures; ++slot) {
    const auto data = on->Figure(slot);
    const auto file = on->Source(slot);
    if (on->HasFigure(slot) && data && file && !on->IsLoading(slot)) toys.push_back({slot, *data, *file});
  }
  return toys;
}

// The picture at the size of its card, twice as fine.
void WritePicture(const fs::path& path) {
  int width = 0, height = 0;
  std::vector<uint8_t> whole;
  if (!skylanders::CaptureGamePicture(width, height, whole)) return;
  constexpr int kWidth = 640, kHeight = 360;
  std::vector<uint8_t> card(kWidth * kHeight * 4, 255);
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      const int x0 = x * width / kWidth, x1 = std::max(x0 + 1, (x + 1) * width / kWidth);
      const int y0 = y * height / kHeight, y1 = std::max(y0 + 1, (y + 1) * height / kHeight);
      for (int c = 0; c < 3; ++c) {
        int sum = 0;
        for (int v = y0; v < y1; ++v) for (int u = x0; u < x1; ++u) sum += whole[(size_t(v) * width + u) * 4 + c];
        card[(y * kWidth + x) * 4 + c] = uint8_t(sum / ((x1 - x0) * (y1 - y0)));
      }
    }
  }
  skylanders::WritePng(path, kWidth, kHeight, card.data());
}

void Work(std::function<void()> what) {  // g_working is set
  if (g_worker.joinable()) g_worker.join();
  g_worker = std::thread([what = std::move(what)] {
    what();
    g_working = false;
  });
}

void WriteDown(Save save, std::shared_ptr<const State> state) {
  const auto begin = Clock::now();
  std::error_code ec;
  fs::create_directories(g_folder, ec);
  // About 120 MB; twice that, so that the disk is never filled to the last byte.
  const bool room = fs::space(g_folder, ec).available > (uint64_t(256) << 20) && !ec;
  WritePicture(FileOf(save.id, ".png"));
  if (!room || !WriteState(*state, FileOf(save.id, ".state")) || !WriteText(save)) {
    Delete(save.id);
    REXLOG_WARN("Saves: {} could not be written{}", save.id, room ? "" : ", the disk is full");
    if (room) Say("The save could not be written.", "Der Spielstand konnte nicht geschrieben werden.");
    else Say("Not saved: the disk is full.", "Nicht gespeichert: Die Festplatte ist voll.");
    return;
  }
  REXLOG_INFO("Saves: {} written in {} ms", save.id, std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count());
  if (save.kind != Kind::kAuto) Say("Game saved.", "Spiel gespeichert.");
  std::vector<std::string> old;
  {
    std::lock_guard lock(g_mutex);
    const Kind kind = save.kind;
    g_saves.insert(g_saves.begin(), std::move(save));
    size_t count = 0;
    for (const Save& other : g_saves) if (other.kind == kind && ++count > kKeep[int(kind)]) old.push_back(other.id);
  }
  for (const std::string& id : old) Delete(id);
}

// The game writes its own save and the toys' files again as they were then: what they are now is kept beside the saves.
void KeepWhatIsNow() {
  std::error_code ec;
  const fs::path root = g_folder / "before_loading";
  const fs::path to = root / std::to_string(std::time(nullptr));
  fs::create_directories(to, ec);
  for (const auto& entry : fs::directory_iterator(g_user_data, ec)) {  // <profile>\415608DA: some 30 KB
    std::error_code inner;
    if (entry.is_directory(inner) && entry.path().filename().string().size() == 16) {
      fs::copy(entry.path(), to / entry.path().filename(), fs::copy_options::recursive, inner);
    }
  }
  for (const Toy& toy : ToysOn()) {
    std::ofstream(to / toy.file.filename(), std::ios::binary).write(reinterpret_cast<const char*>(toy.data.data()), toy.data.size());
  }
  std::vector<fs::path> all;
  for (const auto& entry : fs::directory_iterator(root, ec)) all.push_back(entry.path());
  std::ranges::sort(all);
  for (size_t i = 0; i + 20 < all.size(); ++i) fs::remove_all(all[i], ec);
}

void PutToysOn(const std::vector<Toy>& toys) {
  auto* on = skylanders::GetSoftwarePortal();
  if (!on) return;
  bool changed = false;
  for (const Toy& now : ToysOn()) {
    const auto then = std::ranges::find_if(toys, [&](const Toy& toy) { return toy.slot == now.slot && toy.file == now.file; });
    if (then == toys.end()) changed |= on->RemoveFigure(now.slot);
  }
  for (const Toy& toy : toys) {
    if (on->Figure(toy.slot) == toy.data && on->Source(toy.slot) == toy.file) continue;
    if (!on->PlaceFigure(toy.slot, toy.data, toy.file)) REXLOG_WARN("Saves: a figure did not go on the portal");
    changed = true;
  }
  // The game as it is now has to take note of them, or the one that comes back would take them for new.
  if (changed) std::this_thread::sleep_for(std::chrono::milliseconds(700));
}

void Load(const Save& save) {
  if (g_working.exchange(true)) return;
  Work([save] {
    auto state = ReadState(FileOf(save.id, ".state"));
    if (!state) {
      REXLOG_WARN("Saves: {} cannot be read", save.id);
      return Say("This save cannot be read.", "Dieser Spielstand ist nicht lesbar.");
    }
    KeepWhatIsNow();
    PutToysOn(save.toys);
    std::lock_guard lock(g_mutex);
    g_job = Job{std::nullopt, std::move(state), save, Clock::now() + std::chrono::seconds(10)};
  });
}

void Ask(Kind kind) {
  std::lock_guard lock(g_mutex);
  if (!g_job) g_job = Job{kind, nullptr, {}, Clock::now() + std::chrono::seconds(3)};
}

// What a step keeps from one frame to the next; the game's main thread only.
struct Playing {
  std::string level;           // of the last save or load
  Clock::time_point since{};   // of the last save or load
  Clock::time_point came{};    // to this level
  std::string now;
  float place[3] = {};
  Clock::time_point moved{};
} g_playing;

void Step(uint8_t* base, const std::string& level) {
  std::optional<Job> job;
  {
    std::lock_guard lock(g_mutex);
    job = g_job;
  }
  if (!job) return;
  const auto finish = [] {
    std::lock_guard lock(g_mutex);
    g_job.reset();
  };
  const auto now = Clock::now();
  std::string why;
  if (job->save) {
    if (level.empty()) {
      finish();
      return Say("You can save in a level, once it has loaded.", "Speichern geht in einem Level, wenn er geladen ist.");
    }
    if (g_working.exchange(true)) return;  // the one before is still being written
    std::shared_ptr<const State> state;
    why = TakeState(base, state);
    if (why.empty()) {
      Save save;
      save.kind = *job->save;
      save.time = std::time(nullptr);
      save.id = fmt::format("{}_{}", save.time, kKinds[int(save.kind)]);
      save.level = level;
      save.title = LevelName(level);
      save.toys = ToysOn();
      for (const Toy& toy : save.toys) {
        if (save.figure.empty()) save.figure = portal::FigureDisplayName(toy.data);
      }
      g_playing.level = level;
      g_playing.since = now;
      Work([save = std::move(save), state = std::move(state)]() mutable { WriteDown(std::move(save), std::move(state)); });
      return finish();
    }
    g_working = false;
  } else {
    why = RestoreState(base, *job->state);
    if (why.empty()) {
      skylanders::dev::NoteArchiveOpened("game:\\level\\" + job->from.level + ".bld");
      g_playing.level = g_playing.now = job->from.level;
      g_playing.since = g_playing.moved = now;
      finish();
      REXLOG_INFO("Saves: {} loaded", job->from.id);
      return Say("Save loaded.", "Spielstand geladen.");
    }
  }
  if (why.starts_with("busy") && now < job->until) return;
  finish();
  REXLOG_WARN("Saves: {} not {}: {}", job->save ? "state" : job->from.id, job->save ? "taken" : "loaded", why);
  if (job->save) Say("The game was busy. Try again in a moment.", "Das Spiel war besch\xC3\xA4" "ftigt. Versuch es gleich noch einmal.");
  else Say("This save does not load from here.", "Dieser Spielstand l\xC3\xA4sst sich von hier nicht laden.");
}

// By itself: in each new level once the player has it, and every so many minutes, then best while they stand still.
void Autosave(const std::string& level, const float place[3]) {
  const auto now = Clock::now();
  // Not in the portal's scene, where a figure is asked for or comes in: that would be no good place to go on from.
  const bool portal_scene = PortalPromptActive();
  if (level != g_playing.now || portal_scene) {
    g_playing.now = level;
    g_playing.came = now;
  }
  if (std::fabs(place[0] - g_playing.place[0]) + std::fabs(place[1] - g_playing.place[1]) + std::fabs(place[2] - g_playing.place[2]) > 1.0f) {  // less is a ship that sways
    std::copy_n(place, 3, g_playing.place);
    g_playing.moved = now;
  }
  const auto every = std::chrono::minutes(REXCVAR_GET(autosave_minutes));
  if (level.empty() || portal_scene || !every.count()) return;
  const bool rests = now - g_playing.moved > std::chrono::milliseconds(1500);
  const bool fresh = level != g_playing.level && now - g_playing.came > std::chrono::seconds(5);
  const auto played = now - g_playing.since;
  if (fresh || (level == g_playing.level && ((rests && played > every) || played > every + std::chrono::minutes(1)))) Ask(Kind::kAuto);
}

class SavesMenu final : public rex::ui::ImGuiDialog {
 public:
  explicit SavesMenu(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {
    menu_input::SetMenuOpen(true);
    menu_input::SetMenuCloser([this] { Leave(); });
    g_still = true;
  }
  ~SavesMenu() override { Leave(); }
  bool done() const { return done_; }

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (done_) return;
    SetScale(io.DisplaySize.y / 1080.0f);
    std::vector<Save> saves;
    {
      std::lock_guard lock(g_mutex);
      saves = g_saves;
    }
    const int count = int(saves.size()) + 1;  // the first card makes a new one
    chosen_ = std::clamp(chosen_, 0, count - 1);
    const Pressed pressed = Input(io);
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##saves", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float W = io.DisplaySize.x, H = io.DisplaySize.y;
    dl->AddRectFilled({0, 0}, {W, H}, Rgba(0, 0, 0, 120));
    const ImVec2 p0{W / 2 - S(840), S(70)}, p1{W / 2 + S(840), H - S(70)};
    DrawPanel(dl, p0, p1);
    Label(dl, TitleFont(), S(40), {p0.x + S(50), p0.y + S(28)}, kGold, Tr("SAVES", "SPIELST\xC3\x84NDE"));
    const float gap = S(24), left = p0.x + S(50), top = p0.y + S(96);
    const float card_w = (p1.x - p0.x - S(100) - gap * (kAcross - 1)) / kAcross, picture_h = card_w * 9 / 16;
    const float card_h = picture_h + S(82), bottom = p1.y - S(74);
    const int rows = std::max(1, int((bottom - top + gap) / (card_h + gap)));
    int clicked = -1;
    if (pressed.x || pressed.y) {
      const int next = chosen_ + pressed.x + pressed.y * kAcross;
      if (next >= 0 && next < count) chosen_ = next;
      else if (pressed.y > 0 && chosen_ / kAcross < (count - 1) / kAcross) chosen_ = count - 1;
      asked_ = Asked::kNothing;
    }
    if (chosen_ / kAcross < first_row_) first_row_ = chosen_ / kAcross;
    if (chosen_ / kAcross >= first_row_ + rows) first_row_ = chosen_ / kAcross - rows + 1;
    for (int i = first_row_ * kAcross; i < std::min(count, (first_row_ + rows) * kAcross); ++i) {
      const ImVec2 a{left + (i % kAcross) * (card_w + gap), top + (i / kAcross - first_row_) * (card_h + gap)};
      const ImVec2 b{a.x + card_w, a.y + card_h};
      const bool hover = io.MousePos.x >= a.x && io.MousePos.x < b.x && io.MousePos.y >= a.y && io.MousePos.y < b.y;
      if (hover && (io.MouseDelta.x || io.MouseDelta.y) && chosen_ != i) {
        chosen_ = i;
        asked_ = Asked::kNothing;
      }
      if (hover && ImGui::IsMouseClicked(0)) clicked = i;
      dl->AddRectFilled(a, b, Rgba(16, 20, 48, 230), S(10));
      if (i == 0) {
        const ImVec2 c{a.x + card_w / 2, a.y + picture_h / 2};
        dl->AddRectFilled({c.x - S(34), c.y - S(5)}, {c.x + S(34), c.y + S(5)}, kGold, S(3));
        dl->AddRectFilled({c.x - S(5), c.y - S(34)}, {c.x + S(5), c.y + S(34)}, kGold, S(3));
        Label(dl, BoldFont(), S(25), {a.x + S(14), a.y + picture_h + S(12)}, kWhite, Tr("New save", "Neuer Spielstand"));
        Label(dl, BoldFont(), S(19), {a.x + S(14), a.y + picture_h + S(46)}, kDim, Tr("Everything as it is now", "Alles, wie es jetzt ist"));
      } else {
        const Save& save = saves[i - 1];
        if (const ImTextureID picture = Picture(save.id)) dl->AddImageRounded(picture, a, {b.x, a.y + picture_h}, {0, 0}, {1, 1}, kWhite, S(10));
        if (save.kind != Kind::kOwn) {
          const char* kind = save.kind == Kind::kQuick ? Tr("Quick", "Schnell") : Tr("Auto", "Auto");
          const ImVec2 size = TextSize(BoldFont(), S(18), kind);
          dl->AddRectFilled({b.x - size.x - S(28), a.y + S(8)}, {b.x - S(8), a.y + S(38)}, Rgba(10, 12, 30, 215), S(8));
          Label(dl, BoldFont(), S(18), {b.x - size.x - S(18), a.y + S(13)}, kGold, kind);
        }
        Label(dl, BoldFont(), S(25), {a.x + S(14), a.y + picture_h + S(12)}, kWhite, save.title.empty() ? save.level : save.title);
        Label(dl, BoldFont(), S(19), {a.x + S(14), a.y + picture_h + S(46)}, kDim, When(save.time) + (save.figure.empty() ? "" : "  \xC2\xB7  " + save.figure));
      }
      if (i == chosen_) dl->AddRect(a, b, kGold, S(10), 0, S(4));
    }
    const float hy = p1.y - S(46);
    float x = p0.x + S(50);
    if (asked_ != Asked::kNothing) {
      const char* question = asked_ == Asked::kLoad ? Tr("Load it? What you did since your last save is lost.", "Laden? Was du seit dem letzten Speichern getan hast, geht verloren.")
                                                    : Tr("Delete it for good?", "Endg\xC3\xBCltig l\xC3\xB6schen?");
      Label(dl, BoldFont(), S(24), {x, hy - S(4)}, kGold, question);
      x += TextSize(BoldFont(), S(24), question).x + S(30);
      x += Hint(dl, {x, hy}, "A", kAcceptGreen, Tr("Yes", "Ja"), true, "Enter");
      Hint(dl, {x, hy}, "B", kBackRed, Tr("No", "Nein"), true, "Esc");
    } else {
      x += Hint(dl, {x, hy}, "A", kAcceptGreen, chosen_ ? Tr("Load", "Laden") : Tr("Save", "Speichern"), true, "Enter");
      if (chosen_) x += Hint(dl, {x, hy}, "X", kDetailsBlue, Tr("Delete", "L\xC3\xB6schen"), true, "Del");
      Hint(dl, {x, hy}, "B", kBackRed, Tr("Close", "Schlie\xC3\x9F" "en"), true, "Esc");
    }
    ImGui::End();

    if (pressed.back) {
      if (asked_ == Asked::kNothing) return Leave();
      asked_ = Asked::kNothing;
    } else if (pressed.remove && chosen_ && asked_ == Asked::kNothing) {
      asked_ = Asked::kDelete;
    } else if (pressed.yes || clicked >= 0) {
      if (chosen_ == 0) {
        Ask(Kind::kOwn);
        return Leave();
      }
      const Save save = saves[chosen_ - 1];
      if (asked_ == Asked::kNothing) {
        asked_ = Asked::kLoad;
      } else if (asked_ == Asked::kLoad) {
        Load(save);
        return Leave();
      } else {
        asked_ = Asked::kNothing;
        Delete(save.id);
      }
    }
  }

 private:
  static constexpr int kAcross = 4;
  enum class Asked { kNothing, kLoad, kDelete };
  struct Pressed {
    int x = 0, y = 0;
    bool yes = false, back = false, remove = false;
  };
  struct Held {
    bool seen = false;
    uint16_t buttons = 0;
    int x = 0, y = 0;
    Clock::time_point again;
  };

  Pressed Input(ImGuiIO& io) {
    using namespace rex::input;
    const auto now = Clock::now();
    Pressed is;
    is.x = ImGui::IsKeyPressed(ImGuiKey_RightArrow, true) - ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true);
    is.y = ImGui::IsKeyPressed(ImGuiKey_DownArrow, true) - ImGui::IsKeyPressed(ImGuiKey_UpArrow, true);
    if (io.MouseWheel) is.y = io.MouseWheel < 0 ? 1 : -1;
    is.yes = ImGui::IsKeyPressed(ImGuiKey_Enter, false);
    is.back = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    is.remove = ImGui::IsKeyPressed(ImGuiKey_Delete, false);
    for (const menu_input::ConnectedDevice& device : menu_input::ConnectedDevices()) {
      if (!device.pollable || device.guest) continue;  // the co-op guest steers none of the host's screens
      const auto pad = menu_input::ReadPad(device.id);
      if (!pad) continue;
      Held& held = pads_[uint64_t(device.id)];
      const uint16_t buttons = pad->buttons, pressed = held.seen ? buttons & ~held.buttons : 0;
      const float sx = float(int16_t(pad->thumb_lx)) / 32767, sy = float(int16_t(pad->thumb_ly)) / 32767;
      const int x = (buttons & X_INPUT_GAMEPAD_DPAD_RIGHT) || sx > 0.55f ? 1 : (buttons & X_INPUT_GAMEPAD_DPAD_LEFT) || sx < -0.55f ? -1 : 0;
      const int y = (buttons & X_INPUT_GAMEPAD_DPAD_DOWN) || sy < -0.55f ? 1 : (buttons & X_INPUT_GAMEPAD_DPAD_UP) || sy > 0.55f ? -1 : 0;
      const bool other = x != held.x || y != held.y;
      if (held.seen && (x || y) && (other || now >= held.again)) {
        is.x = x;
        is.y = x ? 0 : y;
        held.again = now + std::chrono::milliseconds(other ? 380 : 120);
      }
      // The first read only notes what is held already.
      held = {true, buttons, x, y, held.again};
      is.yes |= (pressed & X_INPUT_GAMEPAD_A) != 0;
      is.back |= (pressed & X_INPUT_GAMEPAD_B) != 0;
      is.remove |= (pressed & X_INPUT_GAMEPAD_X) != 0;
    }
    return is;
  }

  ImTextureID Picture(const std::string& id) {
    auto [it, fresh] = pictures_.try_emplace(id);
    if (fresh) {
      int width = 0, height = 0;
      std::vector<uint8_t> rgba;
      if (g_immediate && skylanders::ReadPng(FileOf(id, ".png"), width, height, rgba)) {
        it->second = g_immediate->CreateTexture(uint32_t(width), uint32_t(height), rex::ui::ImmediateTextureFilter::kLinear, false, rgba.data());
      }
    }
    return reinterpret_cast<ImTextureID>(it->second.get());
  }

  static std::string When(int64_t time) {
    const std::time_t at = time;
    std::tm local{};
    localtime_s(&local, &at);
    char text[64];
    std::strftime(text, sizeof(text), Tr("%b %d, %H:%M", "%d.%m., %H:%M"), &local);
    return text;
  }

  void Leave() {
    if (done_) return;
    done_ = true;
    menu_input::SetMenuOpen(false);
    g_still = false;
  }

  std::unordered_map<uint64_t, Held> pads_;
  std::map<std::string, std::unique_ptr<rex::ui::ImmediateTexture>> pictures_;
  int chosen_ = 0, first_row_ = 0;
  Asked asked_ = Asked::kNothing;
  bool done_ = false;
};
std::unique_ptr<SavesMenu> g_menu;  // UI thread only; a closed one stays until the next

}  // namespace

void InstallSaves(const fs::path& user_data_root) {
  g_user_data = user_data_root;
  g_folder = user_data_root / "saves";
  std::vector<Save> saves;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(g_folder, ec)) {
    if (entry.path().extension() != ".txt") continue;
    if (auto save = ReadText(entry.path())) saves.push_back(std::move(*save));
  }
  std::ranges::sort(saves, std::greater{}, &Save::time);
  REXLOG_INFO("Saves: {} there", saves.size());
  std::lock_guard lock(g_mutex);
  g_saves = std::move(saves);
}

void RegisterSavesMenu(rex::ui::ImGuiDrawer* drawer, rex::ui::ImmediateDrawer* immediate_drawer, rex::ui::WindowedAppContext* app) {
  g_drawer = drawer;
  g_immediate = immediate_drawer;
  g_app = app;
}

void ShutdownSaves() {
  g_menu.reset();
  g_still = false;
  g_drawer = nullptr;
  if (g_worker.joinable()) g_worker.join();  // a save is written to its end
}

void QuickSave() { Ask(Kind::kQuick); }

void LoadLastSave() {
  std::optional<Save> last;
  {
    std::lock_guard lock(g_mutex);
    const auto own = std::ranges::find_if(g_saves, [](const Save& save) { return save.kind != Kind::kAuto; });
    if (own != g_saves.end()) last = *own;
  }
  if (last) Load(*last);
  else Say("No save yet. F5 makes one.", "Noch kein Spielstand. F5 macht einen.");
}

void OpenSavesMenu() {
  if (!g_app) return;
  g_app->CallInUIThreadDeferred([] {
    if (!g_drawer || menu_input::MenuOpen()) return;
    g_menu.reset();
    g_menu = std::make_unique<SavesMenu>(g_drawer);
  });
}

void SavesStep(uint8_t* base, const std::string& level, const float place[3]) {
  Autosave(level, place);
  Step(base, level);
  const auto begin = Clock::now();
  while (g_still) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    Step(base, level);
  }
  if (Clock::now() - begin > std::chrono::milliseconds(5)) {  // time that was not played
    g_playing.since += Clock::now() - begin;
    Step(base, level);
  }
}

}  // namespace giantsrecomp
