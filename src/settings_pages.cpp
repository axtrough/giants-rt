#include "portal_rex/movie_skip.h"
#include "settings_pages.h"
#include "hdr_calibration.h"
#include "hooks/native_renderer.h"
#include "hooks/where_hook.h"
#include "saves.h"

#include <algorithm>
#include <set>
#include <string>
#include <utility>

#include <rex/cvar.h>

#include "portal_rex/achievements_ui.h"
#include "portal_rex/button_prompts.h"
#include "portal_rex/discord_presence.h"
#include "portal_rex/player_menu.h"
#include "portal_rex/portal_menu.h"
#include "portal_rex/settings_schema.h"
#include "portal_rex/mods.h"

namespace giantsrecomp {
namespace {

using skylanders::Setting;
using skylanders::SettingOption;
using skylanders::SettingsPage;

// UTF-8 is written as escapes, split where a hex digit follows ("n\xC3\xA4" "chsten").

// Resolution scale and present effect together. The FPS are the hub measurements of 2026-10-19
// (#50: 2560x1440 output, RTV, no frame rate limit): scale 1 + FSR 169, scale 2 + CAS 83,
// scale 3 + CAS 40.
Setting PresetSetting() {
  Setting s;
  s.en = "Preset";
  s.de = "Voreinstellung";
  s.help_en =
      "Sets the internal resolution and sharpening together.\n"
      "Performance: the game's own 720p picture, upscaled with FSR. For weaker PCs.\n"
      "Quality (recommended): twice the resolution, sharpened. Sharp on a 1440p screen; on a 4K "
      "screen FSR enlarges it, much faster than Best.\n"
      "Best: three times the resolution, for 4K screens. Needs a strong graphics card.\n"
      "\n"
      "Each step up roughly halves the frame rate.";
  s.help_de =
      "Stellt Aufl\xC3\xB6sung und Sch\xC3\xA4rfe zusammen ein.\n"
      "Leistung: das 720p-Bild des Spiels, mit FSR hochgerechnet. F\xC3\xBCr schw\xC3\xA4" "chere "
      "PCs.\n"
      "Qualit\xC3\xA4t (empfohlen): doppelte Aufl\xC3\xB6sung, nachgesch\xC3\xA4rft. Scharf auf "
      "einem 1440p-Bildschirm; auf einem 4K-Bildschirm vergr\xC3\xB6\xC3\x9F" "ert es FSR, viel "
      "schneller als Beste.\n"
      "Beste: dreifache Aufl\xC3\xB6sung, f\xC3\xBCr 4K-Bildschirme. Braucht eine starke "
      "Grafikkarte.\n"
      "\n"
      "Jede Stufe h\xC3\xB6her halbiert ungef\xC3\xA4hr die Bildrate.";
  s.options = {{"performance", "Performance", "Leistung"},
               {"quality", "Quality", "Qualit\xC3\xA4t"},
               {"best", "Best", "Beste"}};
  s.restart = true;
  s.current = [] {
    const std::string scale = rex::cvar::GetFlagByName("resolution_scale");
    const std::string effect = rex::cvar::GetFlagByName("present_effect");
    if (scale == "1" && effect == "fsr") return std::string("performance");
    if (scale == "2" && (effect == "cas" || effect == "fsr")) return std::string("quality");
    if (scale == "3" && (effect == "cas" || effect == "fsr")) return std::string("best");
    return std::string();
  };
  s.preset = [](const std::string& value) -> std::vector<std::pair<std::string, std::string>> {
    if (value == "performance") return {{"resolution_scale", "1"}, {"present_effect", "fsr"}, {"scene_size", ""}};
    if (value == "best") return {{"resolution_scale", "3"}, {"present_effect", "fsr"}, {"scene_size", "1280x720"}};
    return {{"resolution_scale", "2"}, {"present_effect", "fsr"}, {"scene_size", "1280x720"}};
  };
  // "As on the console" (Core of Light #72): the Xbox 360's picture, its 720p unsharpened without the
  // native 3D picture, 30 FPS, no extra edge smoothing, glow and motion blur as in the game (motion
  // blur where the game has the setting). Another preset after it puts the frame rate back to 60.
  s.options.push_back({"console", "As on the console", "Wie auf der Konsole"});
  s.help_en += "\nAs on the console: the Xbox 360's 720p picture without sharpening, at 30 FPS.";
  s.help_de += "\nWie auf der Konsole: das 720p-Bild der Xbox 360 ohne Nachsch\xC3\xA4rfen, mit 30 FPS.";
  s.current = [base = s.current] {
    if (rex::cvar::GetFlagByName("resolution_scale") == "1" && rex::cvar::GetFlagByName("present_effect") == "bilinear" &&
        rex::cvar::GetFlagByName("frame_rate_limit") == "30") {
      return std::string("console");
    }
    return base();
  };
  s.preset = [base = s.preset](const std::string& value) -> std::vector<std::pair<std::string, std::string>> {
    if (value == "console") {
      std::vector<std::pair<std::string, std::string>> look = {
          {"resolution_scale", "1"}, {"present_effect", "bilinear"}, {"scene_size", ""},
          {"frame_rate_limit", "30"}, {"swap_post_effect", "none"},  {"bloom_strength", "1"}};
      if (rex::cvar::GetFlagInfo("motion_blur_strength")) look.push_back({"motion_blur_strength", "1"});
      return look;
    }
    std::vector<std::pair<std::string, std::string>> settings = base(value);
    if (rex::cvar::GetFlagByName("frame_rate_limit") == "30") settings.push_back({"frame_rate_limit", "60"});
    return settings;
  };
  return s;
}

// Those of the new renderer. What costs frames, or needs a strong card.
struct Quality {
  const char *value, *en, *de;
  std::vector<std::pair<std::string, std::string>> settings;
};
const std::vector<Quality>& Qualities() {
  static const std::vector<Quality> all = [] {
    auto make = [](const char* fsr, const char* textures, const char* rays, const char* mirrors, const char* regeneration, const char* parallax) {
      return std::vector<std::pair<std::string, std::string>>{
          {"native_renderer_fsr", fsr}, {"native_renderer_upscaled", textures}, {"native_renderer_rays", rays},
          {"native_renderer_mirrors", mirrors}, {"native_renderer_regeneration", regeneration}, {"native_renderer_parallax", parallax}};
    };
    return std::vector<Quality>{{"low", "Low", "Niedrig", make("4", "0", "1", "1", "false", "false")},
                                {"medium", "Medium", "Mittel", make("3", "1", "1", "2", "false", "true")},
                                {"high", "High", "Hoch", make("2", "1", "1", "4", "true", "true")},
                                {"ultra", "Ultra", "Ultra", make("1", "1", "3", "4", "true", "true")},
                                {"extreme", "Extreme", "Extrem", make("1", "1", "4", "8", "true", "true")}};
  }();
  return all;
}
Setting QualitySetting() {
  Setting s;
  s.en = "Quality";
  s.de = "Qualit\xC3\xA4t";
  s.help_en =
      "Sets upscaling, textures, light rays, reflections, Ray Regeneration and relief together. Applies at once.\n"
      "Low: the most frames. The game's own textures.\n"
      "Medium: HD textures.\n"
      "High (recommended): FSR 4 quality and Ray Regeneration.\n"
      "Ultra: the scene in full size, calmer light.\n"
      "Extreme: for screenshots.";
  s.help_de =
      "Stellt Hochskalieren, Texturen, Lichtstrahlen, Spiegelungen, Ray Regeneration und Relief zusammen ein. Gilt sofort.\n"
      "Niedrig: die meisten Bilder. Texturen des Spiels.\n"
      "Mittel: HD-Texturen.\n"
      "Hoch (empfohlen): FSR 4 Qualit\xC3\xA4t und Ray Regeneration.\n"
      "Ultra: die Szene in voller Gr\xC3\xB6\xC3\x9F" "e, ruhigeres Licht.\n"
      "Extrem: f\xC3\xBCr Bildschirmfotos.";
  for (const Quality& quality : Qualities()) s.options.push_back({quality.value, quality.en, quality.de});
  s.current = [] {
    for (const Quality& quality : Qualities()) {
      bool same = true;
      for (const auto& [cvar, value] : quality.settings) same = same && rex::cvar::GetFlagByName(cvar) == value;
      if (same) return std::string(quality.value);
    }
    return std::string();
  };
  s.preset = [](const std::string& value) {
    for (const Quality& quality : Qualities()) {
      if (quality.value == value) return quality.settings;
    }
    return std::vector<std::pair<std::string, std::string>>{};
  };
  s.enabled_by = "native_renderer";
  return s;
}

SettingsPage GraphicsPage() {
  SettingsPage page{"Graphics", "Grafik", {}};
  page.settings.push_back(QualitySetting());
  page.settings.push_back(PresetSetting());
  page.settings.push_back(
      {"resolution_scale", "Internal resolution", "Interne Aufl\xC3\xB6sung",
       "How finely the game draws its 3D scenes, as a multiple of its own 1280x720.\n"
       "2x: right for a 1440p screen.\n"
       "3x: right for a 4K screen.\n"
       "\n"
       "Higher is sharper but costs a lot: each step roughly halves the frame rate.",
       "Wie fein das Spiel seine 3D-Szenen zeichnet, als Vielfaches seiner eigenen 1280x720.\n"
       "2x: passt zu einem 1440p-Bildschirm.\n"
       "3x: passt zu einem 4K-Bildschirm.\n"
       "\n"
       "H\xC3\xB6her ist sch\xC3\xA4rfer, kostet aber viel: Jede Stufe halbiert ungef\xC3\xA4hr die "
       "Bildrate.",
       {{"1", "1x (720p)", "1x (720p)"},
        {"2", "2x (1440p)", "2x (1440p)"},
        {"3", "3x (4K)", "3x (4K)"},
        {"4", "4x", "4x"}}});
  // src/hooks/scene_size_hook.cpp; the same row as in the other games, with this game's size.
  Setting scene{"scene_size", "Native 3D picture",
                "Natives 3D-Bild",
                "Draws the 3D scene at the screen's size instead of a smaller one.\n"
                "Off: as on the Xbox 360, the scene at 1000x600 stretched to 720p, a bit soft.\n"
                "Native: the scene at 1264x704, just under the 1280x720 screen. Sharper at every "
                "internal resolution.\n"
                "\n"
                "At 2x it costs about 5 % of the frame rate, at 1x almost nothing. The Performance preset turns it off. Needs D3D12.",
                "Zeichnet die 3D-Szene in Bildschirmgr\xC3\xB6\xC3\x9F" "e statt kleiner.\n"
                "Aus: wie auf der Xbox 360, die Szene in 1000x600 auf 720p gestreckt, etwas weich.\n"
                "Nativ: die Szene in 1264x704, knapp unter den 1280x720 des Bildschirms. "
                "Sch\xC3\xA4rfer bei jeder internen Aufl\xC3\xB6sung.\n"
                "\n"
                "Kostet bei 2x etwa 5 % Bildrate, bei 1x fast nichts. Die Voreinstellung Leistung schaltet es aus. Braucht D3D12.",
                {{"", "Off (1000x600)", "Aus (1000x600)"},
                 {"1280x720", "Native (720p)", "Nativ (720p)"}}};
  scene.restart = true;
  // Back since the EDRAM hooks (GiantsRecomp #30): the scene's passes go untiled into the SDK's
  // 4096-tile EDRAM, so the title and the outside scenes no longer draw black.
  page.settings.push_back(scene);
  page.settings.push_back(
      {"present_effect", "Sharpening", "Sch\xC3\xA4rfe",
       "How the finished picture is scaled to your window.\n"
       "Soft: plain scaling, no sharpening.\n"
       "Sharpened (CAS): best when the internal resolution fits your screen.\n"
       "Automatic: sharpened like CAS when the picture fits the window, enlarged with FSR 1 "
       "when the window is bigger (1x, or a 4K screen at 2x).\n"
       "\n"
       "Costs almost nothing.",
       "Wie das fertige Bild auf dein Fenster skaliert wird.\n"
       "Weich: einfaches Skalieren ohne Sch\xC3\xA4rfen.\n"
       "Gesch\xC3\xA4rft (CAS): am besten, wenn die interne Aufl\xC3\xB6sung zum Bildschirm passt.\n"
       "Automatisch: gesch\xC3\xA4rft wie CAS, wenn das Bild ins Fenster passt, mit FSR 1 "
       "vergr\xC3\xB6\xC3\x9F" "ert, wenn das Fenster gr\xC3\xB6\xC3\x9F" "er ist (1x oder 4K-Bildschirm bei 2x).\n"
       "\n"
       "Kostet fast nichts.",
       {{"bilinear", "Soft", "Weich"},
        {"cas", "Sharpened (CAS)", "Gesch\xC3\xA4rft (CAS)"},
        {"fsr", "Automatic (FSR 1 when enlarging)", "Automatisch (FSR 1 beim Vergr\xC3\xB6\xC3\x9F" "ern)"}}});
  Setting fsr{"native_renderer_fsr", "Upscaling (FSR 4)", "Hochskalieren (FSR 4)",
              "Smooths edges, or draws the scene smaller and makes it bigger, for more frames.",
              "Gl\xC3\xA4ttet Kanten, oder zeichnet die Szene kleiner und vergr\xC3\xB6\xC3\x9F" "ert sie, f\xC3\xBCr mehr Bilder.",
              {{"0", "Off", "Aus"},
               {"1", "Native size, smoother edges", "Volle Gr\xC3\xB6\xC3\x9F" "e, glattere Kanten"},
               {"2", "Quality", "Qualit\xC3\xA4t"},
               {"3", "Balanced", "Ausgewogen"},
               {"4", "Performance", "Leistung"}}};
  fsr.enabled_by = "native_renderer";
  page.settings.push_back(fsr);
  if (NativeRendererVendor() == 0x10DE) {
    Setting dlss{"native_renderer_dlss", "NVIDIA DLSS (untested)", "NVIDIA DLSS (ungetestet)",
                 "On GeForce RTX: DLSS, DLSS Frame Generation and DLSS Ray Reconstruction do the work of the rows named FSR.",
                 "Auf GeForce RTX: DLSS, DLSS Frame Generation und DLSS Ray Reconstruction \xC3\xBC" "bernehmen die Arbeit der "
                 "Zeilen mit FSR."};
    dlss.enabled_by = "native_renderer";
    page.settings.push_back(dlss);
  }
  page.settings.push_back(
      {"native_renderer_sharpness", "Sharpness", "Sch\xC3\xA4rfe",
       "How much FSR 4 sharpens the scene. Texts and the health bar stay as they are.\n"
       "Needs the row above.",
       "Wie stark FSR 4 die Szene sch\xC3\xA4rft. Texte und die Lebensleiste bleiben, wie sie sind.\n"
       "Braucht die Zeile dar\xC3\xBC" "ber.",
       {{"0", "Off", "Aus"}, {"0.3", "Weak", "Schwach"}, {"0.6", "Medium", "Mittel"}, {"1", "Strong", "Stark"}}});
  // Two of the SDK's presenter settings the menu didn't offer (presenter.cpp): CAS's strength and
  // dithering the 10-bit picture down to the window's 8 bits.
  Setting cas_strength{"present_cas_additional_sharpness", "Sharpening strength", "Sch\xC3\xA4rfe-St\xC3\xA4rke",
                       "How strongly Sharpened (CAS) sharpens.\n"
                       "Normal: gentle.\n"
                       "More: brings out texture detail and edges.\n"
                       "Maximum: can look grainy.",
                       "Wie stark \xE2\x80\x9EGesch\xC3\xA4rft (CAS)\xE2\x80\x9C sch\xC3\xA4rft.\n"
                       "Normal: sanft.\n"
                       "Mehr: holt Details und Kanten heraus.\n"
                       "Maximal: kann k\xC3\xB6rnig wirken.",
                       {{"0", "Normal", "Normal"}, {"0.5", "More", "Mehr"}, {"1", "Maximum", "Maximal"}}};
  cas_strength.restart = true;
  page.settings.push_back(cas_strength);
  Setting dither{"present_dither", "Smooth gradients (dithering)", "Farbverl\xC3\xA4ufe gl\xC3\xA4tten (Dithering)",
                 "Hides colour bands in skies and fog.\n"
                 "On: noise too fine to see smooths them out.\n"
                 "Off: skies and fog can fall into visible bands.\n"
                 "\n"
                 "The game draws in 10 bits per colour, the window shows 8.",
                 "Verdeckt Farbstreifen in Himmel und Nebel.\n"
                 "An: unsichtbar feines Rauschen gl\xC3\xA4ttet sie.\n"
                 "Aus: Himmel und Nebel k\xC3\xB6nnen in sichtbare Streifen zerfallen.\n"
                 "\n"
                 "Das Spiel rechnet mit 10 Bit pro Farbe, das Fenster zeigt 8."};
  dither.restart = true;
  page.settings.push_back(dither);
  page.settings.push_back(
      {"anisotropic_override", "Texture filtering", "Texturfilter",
       "Keeps floors and walls sharp when you look at them at a shallow angle.\n"
       "Off: they blur in the distance.\n"
       "16x (recommended): sharp into the distance.\n"
       "\n"
       "Costs about 1 % of the frame rate.",
       "H\xC3\xA4lt B\xC3\xB6" "den und W\xC3\xA4nde scharf, wenn man flach darauf schaut.\n"
       "Aus: Sie verschwimmen in der Ferne.\n"
       "16x (empfohlen): scharf bis in die Ferne.\n"
       "\n"
       "Kostet etwa 1 % Bildrate.",
       {{"0", "Off", "Aus"}, {"3", "4x", "4x"}, {"4", "8x", "8x"}, {"5", "16x", "16x"}}});
  page.settings.push_back(skylanders::HdTexturesSetting());  // the pack's on / off (all six games)
  page.settings.push_back(
      {"bloom_strength", "Glow (bloom)", "Leuchten (Bloom)",
       "The soft glow the game puts around bright areas and lights.\n"
       "Off: a clearer, slightly darker picture.\n"
       "As in the game: the console's look.\n"
       "Strong: more glow.\n"
       "\n"
       "Costs nothing.",
       "Der weiche Schein, den das Spiel um helle Stellen und Lichter legt.\n"
       "Aus: ein klareres, etwas dunkleres Bild.\n"
       "Wie im Spiel: der Look der Konsole.\n"
       "Stark: mehr Schein.\n"
       "\n"
       "Kostet nichts.",
       {{"0", "Off", "Aus"},
        {"0.5", "Weak", "Schwach"},
        {"1", "As in the game", "Wie im Spiel"},
        {"1.5", "Strong", "Stark"}}});
  page.settings.push_back(
      {"swap_post_effect", "Extra edge smoothing", "Zus\xC3\xA4tzliche Kantengl\xC3\xA4ttung",
       "A second edge smoothing over the whole picture, on top of the game's own.\n"
       "Off (recommended).\n"
       "FXAA, FXAA strong: smoother edges, but for now also a darker, paler picture (a known bug).",
       "Eine zweite Kantengl\xC3\xA4ttung \xC3\xBC" "ber das ganze Bild, zus\xC3\xA4tzlich zu der "
       "des Spiels.\n"
       "Aus (empfohlen).\n"
       "FXAA, FXAA stark: glattere Kanten, aber zurzeit auch ein dunkleres, blasseres Bild "
       "(bekannter Fehler).",
       {{"none", "Off", "Aus"}, {"fxaa", "FXAA", "FXAA"}, {"fxaa_extreme", "FXAA strong",
                                                         "FXAA stark"}}});
  Setting fullscreen{"fullscreen", "Fullscreen", "Vollbild",
                     "Starts the game in fullscreen or in a window.",
                     "Startet das Spiel im Vollbild oder im Fenster."};
  fullscreen.restart = true;
  page.settings.push_back(fullscreen);
  page.settings.push_back(skylanders::MonitorSetting());  // which screen (all six, Core of Light #75)
  page.settings.push_back(
      {"resolution", "Window size", "Fenstergr\xC3\xB6\xC3\x9F" "e",
       "The window's size outside fullscreen, and the picture size the game works with.\n"
       "Wider than 16:9 (ultrawide): shows more to the sides.",
       "Die Gr\xC3\xB6\xC3\x9F" "e des Fensters au\xC3\x9F" "erhalb des Vollbilds, zugleich die "
       "Bildgr\xC3\xB6\xC3\x9F" "e, mit der das Spiel arbeitet.\n"
       "Breiter als 16:9 (Ultrawide): zeigt an den Seiten mehr.",
       {{"", "Automatic", "Automatisch"},
        {"1280x720", "1280x720", "1280x720"},
        {"1920x1080", "1920x1080", "1920x1080"},
        {"2560x1080", "2560x1080 (21:9)", "2560x1080 (21:9)"},
        {"2560x1440", "2560x1440", "2560x1440"},
        {"3440x1440", "3440x1440 (21:9)", "3440x1440 (21:9)"},
        {"3840x1600", "3840x1600 (24:10)", "3840x1600 (24:10)"},
        {"3840x2160", "3840x2160", "3840x2160"},
        {"5120x1440", "5120x1440 (32:9)", "5120x1440 (32:9)"}}});
  page.settings.push_back(
      {"ultrawide_hud", "HUD on ultrawide", "HUD bei Ultrawide",
       "For windows wider than 16:9 (ultrawide).\n"
       "On: the HUD and the menus in their own proportions at the window's edges instead of "
       "stretched.\n"
       "Off: stretched to the window's width.",
       "F\xC3\xBCr Fenster breiter als 16:9 (Ultrawide).\n"
       "An: HUD und Men\xC3\xBCs in ihren eigenen Proportionen an den Fensterr\xC3\xA4ndern statt "
       "gestreckt.\n"
       "Aus: auf die Fensterbreite gestreckt."});
  page.settings.push_back(
      {"native_renderer_upscaled", "Textures", "Texturen",
       "For the new renderer, from the folder texture_packs. Four times as wide and high as the game's own:\n"
       "HD pack: all of them, with their relief and shine.\n"
       "First pack: the older one, softer, to compare.\n"
       "F1 switches too.",
       "F\xC3\xBCr den neuen Renderer, aus dem Ordner texture_packs. Viermal so breit und hoch wie die des Spiels:\n"
       "HD-Paket: alle, mit Relief und Glanz.\n"
       "Erstes Paket: das \xC3\xA4ltere, weicher, zum Vergleichen.\n"
       "F1 schaltet auch um.",
       {{"0", "The game's", "Die des Spiels"}, {"1", "HD pack", "HD-Paket"}, {"2", "First pack", "Erstes Paket"}}});
  Setting generation{"native_renderer_generation", "Frame generation (FSR)", "Zwischenbilder (FSR)",
                     "Shows a picture of its own between each two of the game: twice as many, a little later. An RX 9000 uses "
                     "FSR 4, other cards FSR 3. Best from 60 FPS on.",
                     "Zeigt zwischen je zwei Bildern des Spiels ein eigenes: doppelt so viele, ein wenig sp\xC3\xA4ter. Eine RX "
                     "9000 nutzt FSR 4, andere Karten FSR 3. Am besten ab 60 FPS."};
  generation.enabled_by = "native_renderer";
  page.settings.push_back(generation);
  Setting relief{"native_renderer_parallax", "Surface relief", "Oberfl\xC3\xA4" "chenrelief",
                 "Stone and wood get depth that shifts as the camera moves.",
                 "Stein und Holz erhalten Tiefe, die sich mit der Kamera verschiebt."};
  relief.enabled_by = "native_renderer";
  page.settings.push_back(relief);
  // For the few who need them: how the game is drawn, and on what.
  page.settings.push_back(
      {"render_target_path_d3d12", "Render path", "Renderpfad",
       "How the Xbox 360's graphics memory is emulated.\n"
       "Automatic: Fast, but Exact on Intel graphics older than Arc (UHD, Iris), where Fast "
       "draws wrong textures.\n"
       "Fast (RTV): the most frames.\n"
       "Exact (ROV): bit for bit, about a third fewer frames.",
       "Wie der Grafikspeicher der Xbox 360 nachgebildet wird.\n"
       "Automatisch: Schnell, aber Genau auf Intel-Grafik vor Arc (UHD, Iris), wo Schnell "
       "falsche Texturen zeichnet.\n"
       "Schnell (RTV): die meisten Bilder.\n"
       "Genau (ROV): Bit f\xC3\xBCr Bit, rund ein Drittel weniger Bilder.",
       // "auto" (or nothing set): the SDK picks (render_target_cache.cpp); older settings files said "rtv"
       // and get "auto" once (skylanders-portal settings_schema.h: UpdateOldSettings, Core of Light #240).
       {{"auto", "Automatic", "Automatisch"},
        {"rtv", "Fast (RTV)", "Schnell (RTV)"},
        {"rov", "Exact (ROV)", "Genau (ROV)"}}});
  page.settings.push_back(
      {"d3d12_adapter", "Graphics card", "Grafikkarte",
       "Which graphics card draws the game, for PCs with more than one.",
       "Welche Grafikkarte das Spiel darstellt, f\xC3\xBCr PCs mit mehreren Grafikkarten.",
       {{"-1", "Automatic", "Automatisch"}, {"0", "GPU 1", "GPU 1"}, {"1", "GPU 2", "GPU 2"}}});
  page.settings.push_back(
      {"gpu_backend", "Graphics interface", "Grafikschnittstelle",
       "How the game talks to the graphics card.\n"
       "D3D12: the tested one, and the only one with the render path above.\n"
       "Vulkan: just as fast, to try if D3D12 causes trouble (crashes, graphics errors).\n"
       "Native Vulkan (experimental): a different renderer, faster on weak graphics cards and "
       "handhelds. Not every effect may be right yet, and it has no PlayStation button pictures.",
       "Wie das Spiel mit der Grafikkarte spricht.\n"
       "D3D12: getestet, und nur damit gibt es den Renderpfad von oben.\n"
       "Vulkan: genauso schnell, zum Ausprobieren, falls D3D12 Probleme macht (Abst\xC3\xBCrze, "
       "Grafikfehler).\n"
       "Natives Vulkan (experimentell): ein anderer Renderer, schneller auf schwachen Grafikkarten "
       "und Handhelds. Vielleicht stimmt noch nicht jeder Effekt, und PlayStation-Tastenbilder "
       "gibt es damit nicht.",
       {{"any", "Automatic (D3D12)", "Automatisch (D3D12)"}, {"d3d12", "D3D12", "D3D12"},
        {"vulkan", "Vulkan", "Vulkan"},
        {"native", "Native Vulkan (experimental)", "Natives Vulkan (experimentell)"}}});
  return page;
}

// The SDK's DXR ray tracing (rexglue-sdk-dxr, the rt_* settings): every row applies at once.
SettingsPage RayTracingPage() {
  SettingsPage page{"Ray tracing", "Raytracing", {}};
  // src/hooks/native_renderer.cpp. It replaces the picture the SDK's ray tracing would be blended into.
  Setting renderer;
  renderer.en = "New renderer";
  renderer.de = "Neuer Renderer";
  renderer.help_en =
      "Draws the whole picture anew at 2560x1440, with ray traced light, shadows and reflections.\n"
      "It replaces the ray tracing further down. Needs D3D12 and a graphics card with ray tracing.";
  renderer.help_de =
      "Zeichnet das ganze Bild neu in 2560x1440, mit geraytractem Licht, Schatten und Spiegelungen.\n"
      "Er ersetzt das Raytracing weiter unten. Braucht D3D12 und eine Grafikkarte mit Raytracing.";
  renderer.options = {{"off", "Off", "Aus"}, {"on", "On", "An"}};
  // At once, if the game was started as the new renderer needs it.
  renderer.restart = rex::cvar::GetFlagByName("scene_size") != "1280x720" ||
                     (rex::cvar::GetFlagByName("gpu_backend") != "any" && rex::cvar::GetFlagByName("gpu_backend") != "d3d12");
  renderer.current = [] { return std::string(rex::cvar::GetFlagByName("native_renderer") == "true" ? "on" : "off"); };
  renderer.preset = [](const std::string& value) -> std::vector<std::pair<std::string, std::string>> {
    if (value == "on") return {{"native_renderer", "true"}, {"rt_accel", "false"}, {"scene_size", "1280x720"}, {"gpu_backend", "any"}};
    return {{"native_renderer", "false"}};
  };
  page.settings.push_back(renderer);
  Setting regeneration{"native_renderer_regeneration", "FSR Ray Regeneration", "FSR Ray Regeneration",
                       "For the new renderer: AMD's neural network smooths the ray traced light. Closer to the true "
                       "light, but costs frames. Needs a Radeon RX 9000.",
                       "F\xC3\xBCr den neuen Renderer: AMDs neuronales Netz gl\xC3\xA4ttet das geraytracte Licht. N\xC3\xA4her am "
                       "echten Licht, kostet aber Bilder. Braucht eine Radeon RX 9000."};
  regeneration.enabled_by = "native_renderer";
  page.settings.push_back(regeneration);
  Setting rays{"native_renderer_rays", "Light rays per pixel", "Lichtstrahlen pro Pixel",
               "For the new renderer. More: calmer light, most of all in caves, and fewer frames: each one more "
               "costs about 1 ms of each frame on a Radeon RX 9070 XT.",
               "F\xC3\xBCr den neuen Renderer. Mehr: ruhigeres Licht, vor allem in H\xC3\xB6hlen, und weniger Bilder: jeder weitere "
               "kostet etwa 1 ms pro Bild auf einer Radeon RX 9070 XT.",
               {{"1", "1 (recommended)", "1 (empfohlen)"}, {"2", "2", "2"}, {"3", "3", "3"}, {"4", "4", "4"}, {"8", "8", "8"}}};
  rays.enabled_by = "native_renderer";
  page.settings.push_back(rays);
  Setting mirrors{"native_renderer_mirrors", "Reflections", "Spiegelungen",
                  "Rays for each pixel of water, metal, gems and eyes. More: calmer reflections, fewer frames.",
                  "Strahlen pro Pixel von Wasser, Metall, Edelsteinen und Augen. Mehr: ruhigere Spiegelungen, weniger Bilder.",
                  {{"0", "Off", "Aus"}, {"1", "Low", "Niedrig"}, {"2", "Medium", "Mittel"}, {"4", "High", "Hoch"}, {"8", "Ultra", "Ultra"}}};
  mirrors.enabled_by = "native_renderer";
  page.settings.push_back(mirrors);
  page.settings.push_back({"draw_distance", "Draw distance", "Sichtweite",
                           "How far away things stay before they fade out, as a multiple of the console's distance.",
                           "Wie weit entfernt Dinge sichtbar bleiben, bevor sie verblassen, als Vielfaches der Konsole.",
                           {{"1", "1x (console)", "1x (Konsole)"}, {"2", "2x", "2x"}, {"4", "4x (recommended)", "4x (empfohlen)"}, {"8", "8x", "8x"}}});
  Setting softness{"native_renderer_shadow_softness", "Shadow softness", "Schattenweichheit",
                   "For the new renderer: how soft the edges of the sun's shadows get with the distance from what casts them.",
                   "F\xC3\xBCr den neuen Renderer: wie weich die Kanten der Sonnenschatten mit dem Abstand zum Werfer werden.",
                   {{"0", "Hard", "Hart"}, {"1", "Normal", "Normal"}, {"2", "Soft", "Weich"}, {"4", "Very soft", "Sehr weich"}}};
  softness.enabled_by = "native_renderer";
  page.settings.push_back(softness);
  Setting glow{"native_renderer_glow", "Light from glowing things", "Licht von Leuchtendem",
               "For the new renderer: how much light fire, eyes, crystals and lamps throw on what is around them.",
               "F\xC3\xBCr den neuen Renderer: wie viel Licht Feuer, Augen, Kristalle und Lampen auf ihre Umgebung werfen.",
               {{"0", "None", "Keins"}, {"0.5", "Weak", "Schwach"}, {"1", "Normal", "Normal"}, {"2", "Strong", "Stark"}}};
  glow.enabled_by = "native_renderer";
  page.settings.push_back(glow);
  page.settings.push_back({"hdr", "HDR", "HDR",
                           "For the new renderer, on an HDR screen with HDR on in Windows: sunlight, fire and glowing "
                           "things get brighter than white.",
                           "F\xC3\xBCr den neuen Renderer, an einem HDR-Bildschirm mit HDR in Windows an: Sonnenlicht, Feuer "
                           "und Leuchtendes werden heller als Wei\xC3\x9F."});
  Setting calibration;
  calibration.en = "Calibrate HDR";
  calibration.de = "HDR einrichten";
  calibration.help_en = "Sets the picture up for your screen in three steps: its brightest light, white and dark parts.";
  calibration.help_de = "Stellt das Bild in drei Schritten auf deinen Bildschirm ein: hellstes Licht, Wei\xC3\x9F und dunkle Stellen.";
  calibration.enabled_by = "hdr";
  calibration.action = OpenHdrCalibration;
  page.settings.push_back(calibration);
  page.settings.push_back({"rt_accel", "Old ray tracing", "Altes Raytracing",
                           "The effect from before the new renderer, over the game's own picture. The new renderer "
                           "always ray traces and does not use this or the rows below. Ray traced shadows, ambient occlusion, bounce light and reflections. "
                           "Needs a DirectX 12 GPU with ray tracing.",
                           "Der Effekt aus der Zeit vor dem neuen Renderer, \xC3\xBC" "ber dem Bild des Spiels. Der neue "
                           "Renderer rechnet immer mit Raytracing und nutzt dies und die Zeilen darunter nicht. "
                           "Geraytracte Schatten, Umgebungsverdeckung, indirektes Licht und "
                           "Spiegelungen. Braucht eine DirectX-12-Grafikkarte mit Raytracing.",
                           {}});
  auto row = [&](const char* cvar, const char* en, const char* de, const char* help_en,
                 const char* help_de, std::vector<SettingOption> options) {
    Setting setting{cvar, en, de, help_en, help_de, std::move(options)};
    setting.enabled_by = "rt_accel";
    page.settings.push_back(std::move(setting));
  };
  row("rt_relight", "Ray traced lighting only", "Nur geraytractes Licht",
      "On: the lit surfaces get all of their light from ray tracing (sun, ambient, bounce light, "
      "reflections). Off: the game's own lighting with ray traced shadows on top.",
      "An: beleuchtete Fl\xC3\xA4" "chen bekommen ihr ganzes Licht vom Raytracing (Sonne, "
      "Umgebung, indirektes Licht, Spiegelungen). Aus: das Licht des Spiels mit geraytracten "
      "Schatten dar\xC3\xBC" "ber.",
      {});
  row("rt_shadow_strength", "Shadow strength", "Schattenst\xC3\xA4rke",
      "How dark full shadow gets on surfaces the game lights itself.",
      "Wie dunkel voller Schatten auf Fl\xC3\xA4" "chen wird, die das Spiel selbst beleuchtet.",
      {{"0.25", "Light", "Leicht"}, {"0.5", "Medium", "Mittel"}, {"0.75", "Strong", "Stark"},
       {"1", "Full", "Voll"}});
  row("rt_shadow_softness", "Shadow softness", "Schattenweichheit",
      "How soft shadow edges get with distance from what casts them (the sun's size, in degrees).",
      "Wie weich Schattenkanten mit dem Abstand zum Werfer werden (Gr\xC3\xB6\xC3\x9F" "e der "
      "Sonne in Grad).",
      {{"0", "Hard", "Hart"}, {"1", "Slightly soft", "Etwas weich"}, {"2", "Soft", "Weich"},
       {"4", "Very soft", "Sehr weich"}});
  row("rt_ao_strength", "Ambient occlusion", "Umgebungsverdeckung",
      "How much corners and contact areas darken.",
      "Wie stark Ecken und Kontaktstellen dunkler werden.",
      {{"0", "Off", "Aus"}, {"0.3", "Weak", "Schwach"}, {"0.6", "Medium", "Mittel"},
       {"1", "Strong", "Stark"}});
  row("rt_ao_rays", "Ambient occlusion rays", "Strahlen f\xC3\xBCr Verdeckung",
      "Rays per pixel for ambient occlusion: more is smoother and costs more.",
      "Strahlen pro Pixel f\xC3\xBCr die Verdeckung: mehr ist ruhiger und kostet mehr.",
      {{"1", "1", "1"}, {"2", "2", "2"}, {"4", "4", "4"}, {"8", "8", "8"}});
  row("rt_gi_strength", "Bounce light (GI)", "Indirektes Licht (GI)",
      "Light bouncing off lit and glowing surfaces onto their surroundings.",
      "Licht, das von beleuchteten und leuchtenden Fl\xC3\xA4" "chen auf ihre Umgebung "
      "zur\xC3\xBC" "ckstrahlt.",
      {{"0", "Off", "Aus"}, {"0.5", "Medium", "Mittel"}, {"1", "Strong", "Stark"},
       {"2", "Very strong", "Sehr stark"}});
  row("rt_gi_rays", "Bounce light rays", "Strahlen f\xC3\xBCr GI",
      "Rays per pixel for bounce light: more is smoother and costs more.",
      "Strahlen pro Pixel f\xC3\xBCr indirektes Licht: mehr ist ruhiger und kostet mehr.",
      {{"1", "1", "1"}, {"2", "2", "2"}, {"4", "4", "4"}});
  row("rt_emissive_strength", "Glow", "Leuchten",
      "Glowing parts (eyes, gems, glowing tips, fire) stay bright and light their surroundings.",
      "Leuchtende Teile (Augen, Edelsteine, Spitzen, Feuer) bleiben hell und erhellen die "
      "Umgebung.",
      {{"0", "Off", "Aus"}, {"1", "Normal", "Normal"}, {"3", "Strong", "Stark"},
       {"10", "Very strong", "Sehr stark"}});
  row("rt_pbr", "Full ray traced lighting", "Volle Raytracing-Beleuchtung",
      "Lights every surface from its own textures (colour, normal map, specular map) instead of "
      "the game's lighting.",
      "Beleuchtet jede Fl\xC3\xA4" "che aus ihren eigenen Texturen statt mit der Beleuchtung "
      "des Spiels.",
      {});
  row("rt_parallax", "Surface relief", "Oberfl\xC3\xA4" "chenrelief",
      "With full ray traced lighting: bumpy surfaces (stone, wood) get depth that shifts as the "
      "camera moves.",
      "Mit voller Raytracing-Beleuchtung: unebene Fl\xC3\xA4" "chen (Stein, Holz) erhalten "
      "Tiefe, die sich mit der Kamera verschiebt.",
      {{"0", "Off", "Aus"}, {"6", "Normal", "Normal"}, {"12", "Deep", "Tief"}});
  row("rt_specular_strength", "Sun highlights", "Sonnenglanz",
      "Highlights of the sun on surfaces the game makes shine, hidden in ray traced shadow.",
      "Glanzlichter der Sonne auf gl\xC3\xA4nzenden Fl\xC3\xA4" "chen, verdeckt im Schatten.",
      {{"0", "Off", "Aus"}, {"1", "Normal", "Normal"}, {"2", "Strong", "Stark"}});
  row("rt_reflection_strength", "Reflections", "Spiegelungen",
      "Reflections on water, glass and metal, stronger at grazing angles.",
      "Spiegelungen auf Wasser, Glas und Metall, st\xC3\xA4rker bei flachem Blickwinkel.",
      {{"0", "Off", "Aus"}, {"0.5", "Weak", "Schwach"}, {"1", "Normal", "Normal"},
       {"2", "Strong", "Stark"}, {"4", "Very strong", "Sehr stark"}});
  row("rt_shadow_view", "Debug view", "Debug-Ansicht",
      "Shows what the ray tracing computes over the picture.\n"
      "Shadow mask: yellow lit, blue shadow, magenta no surface.\n"
      "Rays: bounce light rays (green hit on screen, yellow off screen, red missed) and reflection "
      "rays (cyan).",
      "Zeigt, was das Raytracing berechnet, \xC3\xBC" "ber dem Bild.\n"
      "Schattenmaske: gelb beleuchtet, blau Schatten, magenta keine Fl\xC3\xA4" "che.\n"
      "Strahlen: indirektes Licht (gr\xC3\xBCn Treffer im Bild, gelb au\xC3\x9F" "erhalb, rot "
      "verfehlt) und Spiegelungen (cyan).",
      {{"0", "Off", "Aus"},
       {"1", "Shadow mask", "Schattenmaske"},
       {"2", "Shadows darkened", "Schatten abgedunkelt"},
       {"3", "Bounce light", "Indirektes Licht"},
       {"4", "Ambient occlusion", "Umgebungsverdeckung"},
       {"5", "Depth", "Tiefe"},
       {"6", "All four", "Alle vier"},
       {"7", "Rays", "Strahlen"},
       {"8", "Reflections", "Spiegelungen"},
       {"9", "Glowing parts and mirrors", "Leuchtendes und Spiegelndes"},
       {"10", "Glow", "Leuchten"},
       {"11", "Material colour", "Materialfarbe"},
       {"12", "Surface normals", "Oberfl\xC3\xA4" "chennormalen"},
       {"13", "Specular colour", "Glanzfarbe"},
       {"14", "Baked lightmaps", "Lightmaps"}});
  return page;
}

SettingsPage FrameRatePage() {
  SettingsPage page{"Frame rate", "Bildrate", {}};
  // The game swaps with presentation interval 1 already; its 30 FPS come from the emulated vblank,
  // which the SDK runs at 30 Hz without a limit and at the limit's rate with one (measured: 60.0
  // and 143.9 FPS on the title screen with 60 and 144). Walking speed and the intro's pace stay
  // the same at 144 FPS; only loading screens finish sooner. docs/STATUS.md, 2026-10-20. Above 120
  // the physics ran faster until PhysicsStepMinimumHook (Core of Light #226, 2026-12-14; the list
  // stopped at 144 from 2026-12-11). It ended at 165, the most this PC reaches in the hub (walks
  // measured there); 240 since the native renderer (2026-12-22: the clock at speed 1.000 with 155 frames a second).
  page.settings.push_back(
      {"frame_rate_limit", "Frame rate limit", "Bildraten-Limit",
       "The game was made for 30 FPS and keeps its normal speed at higher rates too.\n"
       "Best: your screen's refresh rate, if your PC holds it. When it falls short, the game may "
       "run a little slow.",
       "Das Spiel ist f\xC3\xBCr 30 FPS gemacht und l\xC3\xA4uft auch mit mehr normal schnell.\n"
       "Am besten: die Bildwiederholrate deines Bildschirms, wenn dein PC sie schafft. Schafft er "
       "sie nicht, kann das Spiel etwas zu langsam laufen.",
       {{"30", "30 (as on the console)", "30 (wie auf der Konsole)"},
        {"60", "60", "60"},
        {"120", "120", "120"},
        {"144", "144", "144"},
        {"165", "165", "165"},
        {"240", "240", "240"}}});
  page.settings.push_back({"vsync", "VSync", "VSync",
                           "Waits for the screen before showing a frame.\n"
                           "On: the picture never tears in two when the camera moves.\n"
                           "Off: reacts a tiny bit faster but may tear; with a FreeSync or G-Sync screen it follows "
                           "the game's frame rate instead.",
                           "Wartet vor jedem Bild auf den Bildschirm.\n"
                           "An: Das Bild rei\xC3\x9Ft bei Kamerabewegungen nie in zwei Teile.\n"
                           "Aus: reagiert minimal schneller, kann aber rei\xC3\x9F" "en; mit einem FreeSync- "
                           "oder G-Sync-Bildschirm folgt er dann der Bildrate des Spiels."});
  if (NativeRendererVendor() == 0x10DE) {
    Setting reflex{"native_renderer_anti_lag", "NVIDIA Reflex (untested)", "NVIDIA Reflex (ungetestet)",
                   "The game answers the controller sooner: it reads the buttons as late as it can. For the new renderer.",
                   "Das Spiel reagiert schneller auf den Controller: Es liest die Tasten so sp\xC3\xA4t wie m\xC3\xB6glich. "
                   "F\xC3\xBCr den neuen Renderer."};
    reflex.enabled_by = "native_renderer";
    page.settings.push_back(reflex);
  }
  if (NativeRendererVendor() == 0x1002) {
    Setting anti_lag{"native_renderer_anti_lag", "AMD Anti-Lag 2", "AMD Anti-Lag 2",
                     "The game answers the controller sooner: it reads the buttons as late as it can. For the new renderer, on "
                     "Radeon cards.",
                     "Das Spiel reagiert schneller auf den Controller: Es liest die Tasten so sp\xC3\xA4t wie m\xC3\xB6glich. "
                     "F\xC3\xBCr den neuen Renderer, auf Radeon-Karten."};
    anti_lag.enabled_by = "native_renderer";
    page.settings.push_back(anti_lag);
  }
  skylanders::AddFrameRateDisplay(page);
  return page;
}

SettingsPage GamePage() {
  SettingsPage page{"Game", "Spiel", {}};
  Setting saves;
  saves.en = "Saves";
  saves.de = "Spielst\xC3\xA4nde";
  saves.help_en = "Load, make and delete saves of the whole game (key: L). Everything comes back as it was: where you stand, coins, "
                  "chests, doors and enemies. F5 saves quickly, F9 loads your last save.";
  saves.help_de = "Spielst\xC3\xA4nde des ganzen Spiels laden, anlegen und l\xC3\xB6schen (Taste: L). Alles kommt zur\xC3\xBC" "ck, wie es war: "
                  "wo du stehst, M\xC3\xBCnzen, Truhen, T\xC3\xBCren und Gegner. F5 speichert schnell, F9 l\xC3\xA4" "dt deinen letzten Spielstand.";
  saves.action = giantsrecomp::OpenSavesMenu;
  page.settings.push_back(std::move(saves));
  page.settings.push_back({"autosave_minutes", "Autosave", "Automatisch speichern",
                           "Saves the whole game by itself, also in each new level. The newest three are kept.",
                           "Speichert das ganze Spiel von selbst, auch in jedem neuen Level. Die neuesten drei bleiben.",
                           {{"0", "Off", "Aus"},
                            {"2", "Every 2 minutes", "Alle 2 Minuten"},
                            {"5", "Every 5 minutes", "Alle 5 Minuten"},
                            {"10", "Every 10 minutes", "Alle 10 Minuten"},
                            {"20", "Every 20 minutes", "Alle 20 Minuten"}}});
  // The languages of src/localization.cpp; German, Italian and Spain's Spanish through the region
  // hook (Latin American Spanish is the disc's North American set).
  // "auto" follows the Windows display language if it is one of them, else English.
  Setting language{"language", "Language", "Sprache",
                   "Text and voices.\n"
                   "Automatic: the language of Windows, if the game has it.",
                   "Texte und Stimmen.\n"
                   "Automatisch: die Sprache von Windows, wenn das Spiel sie hat.",
                   {{"auto", "Automatic", "Automatisch"},
                    {"english", "English", "English"},
                    {"german", "Deutsch", "Deutsch"},
                    {"french", "Fran\xC3\xA7" "ais", "Fran\xC3\xA7" "ais"},
                    {"spanish", "Espa\xC3\xB1ol (Espa\xC3\xB1" "a)", "Espa\xC3\xB1ol (Espa\xC3\xB1" "a)"},
                    {"spanish_latam", "Espa\xC3\xB1ol (Latinoam\xC3\xA9rica)", "Espa\xC3\xB1ol (Latinoam\xC3\xA9rica)"},
                    {"italian", "Italiano", "Italiano"},
                    {"portuguese", "Portugu\xC3\xAAs", "Portugu\xC3\xAAs"},
                    // English with the console's country, in the European set (localization.cpp, CoL #118)
                    {"dutch", "Nederlands", "Nederlands"},
                    {"swedish", "Svenska", "Svenska"},
                    {"norwegian", "Norsk", "Norsk"},
                    {"danish", "Dansk", "Dansk"},
                    {"finnish", "Suomi", "Suomi"}}};
  language.restart = true;
  page.settings.push_back(language);
  Setting intro{"skip_intro", "Skip logo movies", "Logo-Videos \xC3\xBC" "berspringen",
                "Skips the Activision and Toys for Bob logo videos at start-up.",
                "\xC3\x9C" "berspringt die Logo-Videos von Activision und Toys for Bob beim Start."};
  intro.restart = true;
  page.settings.push_back(intro);
  page.settings.push_back({"skip_opening_movie", "Skip the opening movie",
                           "Er\xC3\xB6" "ffnungsfilm \xC3\xBC" "berspringen",
                           "Skips the long movie at the start of a new game.",
                           "\xC3\x9C" "berspringt den langen Film beim Start eines neuen Spiels."});
  // hooks/attribute_cheats_hook.cpp: a cutscene's or talk line's "skippable" read as yes (as Trap Team's).
  page.settings.push_back({"skip_talks", "Let B skip every talk",
                           "Gespr\xC3\xA4" "che mit B \xC3\xBC" "berspringbar",
                           "The skip button skips every cutscene and talk in the levels, also the ones "
                           "the game only lets you skip when you play a level again. Nothing is skipped "
                           "without a press.",
                           "Die \xC3\x9C" "berspringen-Taste \xC3\xBC" "berspringt jede Zwischensequenz und "
                           "jedes Gespr\xC3\xA4" "ch in den Leveln, auch die, die das Spiel sonst erst beim "
                           "erneuten Spielen eines Levels \xC3\xBC" "berspringen l\xC3\xA4" "sst. Ohne "
                           "Tastendruck wird nichts \xC3\xBC" "bersprungen."});
  page.settings.push_back(
      {"figure_intro_seconds", "Skylander intro", "Skylander-Vorstellung",
       "When a Skylander comes onto the portal, the game shows it with its name before you can "
       "play.\n"
       "As in the game: about 3 seconds.\n"
       "Short: 1.5 seconds, the figure change is about 1.5 seconds quicker.",
       "Wenn ein Skylander aufs Portal kommt, zeigt ihn das Spiel mit Namen, bevor man spielen "
       "kann.\n"
       "Wie im Spiel: etwa 3 Sekunden.\n"
       "Kurz: 1,5 Sekunden, der Figurwechsel ist etwa 1,5 Sekunden schneller.",
       {{"0", "As in the game", "Wie im Spiel"}, {"1.5", "Short", "Kurz"}}});
  page.settings.push_back(skylanders::MovieSkipSetting());
  Setting achievements = skylanders::AchievementsSetting();
  for (std::string* help : {&achievements.help_en, &achievements.help_de}) {
    if (const size_t key = help->find("F7"); key != std::string::npos) help->replace(key, 2, "F11");  // this game's key
  }
  page.settings.push_back(std::move(achievements));
  page.settings.push_back(skylanders::DiscordPresenceSetting());
  // Spiel beenden / neu starten: a controller alone can't press Alt+F4.
  skylanders::AddQuitSettings(page);
  return page;
}

SettingsPage PortalPage() {
  SettingsPage page{"Portal", "Portal", {}};
  Setting mode{"portal_mode", "Portal used", "Benutztes Portal",
               "Where the figures come from.\n"
               "Automatic: the portal menu (Xbox button) puts figures on, and a real Portal of "
               "Power works as soon as it's plugged in, for the figures you have and the ones you "
               "don't.\n"
               "Virtual: only the menu; a real portal is ignored.\n"
               "USB only: just the real portal.\n"
               "None: no portal at all.\n"
               "\n"
               "Real figures are backed up in figures\\real before the game writes to them.",
               "Woher die Figuren kommen.\n"
               "Automatisch: Das Portal-Men\xC3\xBC (Xbox-Taste) stellt Figuren auf, und ein echtes "
               "Portal of Power geht, sobald es eingesteckt ist, f\xC3\xBCr die Figuren, die du hast, "
               "und die, die du nicht hast.\n"
               "Virtuell: nur das Men\xC3\xBC; ein echtes Portal wird nicht benutzt.\n"
               "Nur USB: nur das echte Portal.\n"
               "Keins: gar kein Portal.\n"
               "\n"
               "Echte Figuren werden in figures\\real gesichert, bevor das Spiel auf sie schreibt.",
               {{"hybrid", "Automatic (menu + real portal)", "Automatisch (Men\xC3\xBC + echtes Portal)"},
                {"software", "Virtual (menu only)", "Virtuell (nur Men\xC3\xBC)"},
                {"usb", "Real USB portal only", "Nur echtes USB-Portal"},
                {"none", "None", "Keins"}}};
  mode.restart = true;
  page.settings.push_back(mode);
  page.settings.push_back(
      {"portal_menu_auto_open", "Menu opens by itself", "Men\xC3\xBC \xC3\xB6" "ffnet sich selbst",
       "When the game asks for a Skylander, the portal menu comes up for that player.",
       "Wenn das Spiel nach einem Skylander fragt, \xC3\xB6" "ffnet sich das Portal-Men\xC3\xBC "
       "f\xC3\xBCr diesen Spieler."});
  page.settings.push_back(
      {"portal_menu_owned_only", "Only my figures", "Nur eigene Figuren",
       "The portal menu lists only the figures you have a figure file for, in "
       "Documents\\Skylanders\\Figures (for example dumps of your own toys).\n"
       "Off: every Skylander of the game.",
       "Das Portal-Men\xC3\xBC zeigt nur die Figuren, f\xC3\xBCr die du eine Figurendatei hast, in "
       "Dokumente\\Skylanders\\Figures (zum Beispiel Dumps deiner eigenen Figuren).\n"
       "Aus: jeder Skylander des Spiels."});
  page.settings.push_back(
      {"portal_menu_later_versions", "Later games' figures", "Figuren sp\xC3\xA4terer Spiele",
       "Also shows the tabs of later games, with figures of the Skylanders this game knows.\n"
       "\n"
       "Those figures are among each Skylander's versions (Y) anyway; the game plays them as its "
       "own.",
       "Zeigt auch die Reiter sp\xC3\xA4terer Spiele, mit Figuren der Skylander, die dieses Spiel "
       "kennt.\n"
       "\n"
       "Diese Figuren stehen ohnehin bei den Versionen jedes Skylanders (Y); das Spiel spielt sie "
       "wie seine eigenen."});
  return page;
}

// The menus' controller buttons. Each choice is a value of the *_buttons settings; the info
// panel shows it on the controller picture (Setting::buttons). They count for every controller and
// apply at once. The choices keep apart from each other and from the game's own use of a button
// alone (Back: Skylander stats, Start: pause), so no two menus share a chord.
Setting ButtonSetting(const char* cvar, const char* en, const char* de, const char* help_en,
                      const char* help_de, std::vector<SettingOption> options) {
  Setting s{cvar, en, de, help_en, help_de, std::move(options)};
  s.buttons = true;
  return s;
}

SettingsPage ControlsPage() {
  SettingsPage page{"Controls", "Steuerung", {}};
  Setting overview;
  overview.en = "Button overview";
  overview.de = "Tasten\xC3\xBC" "bersicht";
  overview.help_en =
      "Every menu button on the controller. The game's own buttons (jump, attacks) are shown by "
      "the game: Pause > Options > Controls.";
  overview.help_de =
      "Alle Men\xC3\xBC-Tasten am Controller. Die Tasten des Spiels selbst (Sprung, Angriffe) "
      "zeigt das Spiel: Pause > Optionen > Steuerung.";
  overview.buttons = true;
  page.settings.push_back(std::move(overview));
  page.settings.push_back(ButtonSetting(
      "portal_menu_open_buttons", "Portal menu", "Portal-Men\xC3\xBC",
      "What opens the portal menu on a controller (keyboard: F6). Applies to every controller.\n"
      "\n"
      "If the Xbox button also opens the Xbox Game Bar, turn the Game Bar off in Windows.",
      "Womit sich das Portal-Men\xC3\xBC am Controller \xC3\xB6" "ffnet (Tastatur: F6). Gilt f\xC3\xBCr jeden "
      "Controller.\n"
      "\n"
      "Wenn die Xbox-Taste auch die Xbox Game Bar \xC3\xB6" "ffnet, schalte die Game Bar in Windows aus.",
      {{"guide,back+start,hold_back", "Xbox, Back+Start, hold Back",
        "Xbox, Back+Start, Back halten"},
       {"guide", "Xbox button only", "Nur Xbox-Taste"},
       {"back+start,hold_back", "Back+Start, hold Back", "Back+Start, Back halten"},
       {"back+start", "Back+Start only", "Nur Back+Start"}}));
  page.settings.push_back(ButtonSetting(
      "portal_item_off_buttons", "Portal overview", "Portal-\xC3\x9C" "bersicht",
      "Opens the portal overview: see what is on the portal and take each figure or the magic "
      "item off on its own (keyboard: V).",
      "\xC3\x96" "ffnet die Portal-\xC3\x9C" "bersicht: Du siehst, was auf dem Portal steht, und kannst jede Figur "
      "und das magische Objekt einzeln herunternehmen (Tastatur: V).",
      {{"back+y", "Back+Y", "Back+Y"}, {"back+b", "Back+B", "Back+B"}, {"", "Off", "Aus"}}));
  page.settings.push_back(ButtonSetting(
      "portal_quick_swap_buttons", "Quick swap", "Schnelltausch",
      "Puts the Skylander you played before back on the portal without opening the portal menu; "
      "press it again to swap back (keyboard: F2).",
      "Stellt den Skylander, den du vorher gespielt hast, wieder aufs Portal, ohne das "
      "Portal-Men\xC3\xBC zu \xC3\xB6" "ffnen; ein zweiter Druck tauscht zur\xC3\xBC" "ck (Tastatur: F2).",
      {{"back+x", "Back+X", "Back+X"}, {"", "Off", "Aus"}}));
  page.settings.push_back(ButtonSetting(
      "player_menu_buttons", "Player menu", "Spieler-Men\xC3\xBC",
      "Opens the player menu: which controller plays as which player (keyboard: C).",
      "\xC3\x96" "ffnet das Spieler-Men\xC3\xBC: welcher Controller welcher Spieler ist "
      "(Tastatur: C).",
      {{"ls+rs", "L3+R3 (press both sticks)", "L3+R3 (beide Sticks dr\xC3\xBC" "cken)"},
       {"back+lb", "Back+LB", "Back+LB"},
       {"", "Off", "Aus"}}));
  // The player menu from here too (its buttons can be switched off).
  Setting player_menu = skylanders::PlayerMenuSetting();
  // Its own help names F9, which goes back to the saved place here.
  player_menu.help_en = "Which controller plays as which player (also with its button combination, C on the keyboard).";
  player_menu.help_de = "Welcher Controller welcher Spieler ist (auch mit seiner Tastenkombination, C auf der Tastatur).";
  page.settings.push_back(std::move(player_menu));
  page.settings.push_back(ButtonSetting(
      "settings_menu_buttons", "Settings menu", "Einstellungsmen\xC3\xBC",
      "Opens this menu (keyboard: F4). With Back+X, Quick swap has no button.", "\xC3\x96" "ffnet dieses Men\xC3\xBC (Tastatur: F4). Mit Back+X hat der Schnelltausch keine Taste.",
      {{"back+rb", "Back+RB", "Back+RB"}, {"back+x", "Back+X", "Back+X"}}));
  // No "Aus" here (it was until 2026-10-23): with it a controller could no longer open this
  // menu, nor its Erfolge or Spiel beenden.
  page.settings.push_back(
      {"mnk_mode", "Keyboard and mouse", "Tastatur und Maus",
       "Play with the keyboard as a controller.", "Mit der Tastatur als Controller spielen."});
  Setting keyboard_player{
      "keyboard_player", "Keyboard plays as", "Tastatur spielt als",
      "Which player the keyboard is. Controllers are assigned in the player menu (L3 + R3).",
      "Welcher Spieler die Tastatur ist. Controller teilst du im Spieler-Men\xC3\xBC zu (L3 + R3).",
      {{"1", "Player 1", "Spieler 1"},
       {"2", "Player 2", "Spieler 2"}}};
  keyboard_player.enabled_by = "mnk_mode";  // greyed while the keyboard is off
  page.settings.push_back(keyboard_player);
  // PlayStation or Nintendo button prompts where the game's prompt textures are known (skylanders-portal
  // button_prompts.h); nothing for a game without.
  skylanders::AddButtonPromptsSetting(page, "Giants");
  return page;
}

}  // namespace

// Extras: the Nightmare unlock and, as they come, cheats (skylanders::CheatSetting: achievements
// don't unlock while one is on). The unlock is no cheat: Nightmare makes the game harder.
SettingsPage ExtrasPage() {
  SettingsPage page{"Extras", "Extras", {}};
  // As in Swap Force (#74): src/hooks/nightmare_hook.cpp.
  page.settings.push_back(
      {"nightmare_from_start", "Nightmare from the start", "Albtraum von Anfang an",
       "The hardest difficulty can be picked right away, without finishing Story Mode first.\n"
       "\n"
       "Your save stays as it is: with this off, Nightmare is locked again until you unlock it.",
       "Der schwerste Schwierigkeitsgrad ist sofort w\xC3\xA4hlbar, ohne den Story-Modus erst "
       "durchzuspielen.\n"
       "\n"
       "Dein Spielstand bleibt, wie er ist: Schaltest du das aus, ist Albtraum wieder gesperrt, "
       "bis du ihn freispielst."});
  // The owner's wish (2026-11-03): every cheat below can be hidden (and is switched off then).
  page.settings.push_back(skylanders::ShowCheatsSetting());
  // Off: achievements unlock with cheats on too (on by default; Core of Light Discussion #79).
  page.settings.push_back(skylanders::CheatsPauseAchievementsSetting());
  // As in Spyro's Adventure and Trap Team, same setting name: src/hooks/health_hook.cpp keeps a
  // hit's damage off the player's health in the On Hurt script. Achievements don't unlock while it's
  // on (skylanders::CheatSetting).
  page.settings.push_back(skylanders::CheatSetting(
      {"cheat_no_health_loss", "No health loss", "Keine Lebenspunkte verlieren",
       "Your Skylanders don't lose health when they get hit.",
       "Deine Skylander verlieren keine Lebenspunkte, wenn sie getroffen werden."}));
  page.settings.push_back(skylanders::FullGoldCheatSetting());
  // CoL #48: src/hooks/attribute_cheats_hook.cpp, the Hurt Creature script's crit and zone checks.
  page.settings.push_back(skylanders::CheatSetting(
      {"cheat_always_crit", "Always crit", "Immer kritisch",
       "Every hit of your Skylanders is a critical hit.",
       "Jeder Treffer deiner Skylander ist ein kritischer Treffer."}));
  page.settings.push_back(skylanders::CheatSetting(
      {"cheat_elemental_power", "Elemental power everywhere", "Elementarkraft \xC3\xBC" "berall",
       "Your Skylanders get their element's bonus in every area, as if each area were theirs.",
       "Deine Skylander bekommen den Bonus ihres Elements in jedem Gebiet, als w\xC3\xA4re jedes "
       "Gebiet ihres."}));
  // CoL #48: src/hooks/multiplier_cheats_hook.cpp, the Award Money / Award Experience scripts.
  page.settings.push_back(skylanders::GoldMultiplierCheatSetting());
  page.settings.push_back(skylanders::XpMultiplierCheatSetting());
  return page;
}

const std::vector<SettingOption>& DebugViews() {
  static const std::vector<SettingOption> views = {
      {"0", "Off", "Aus"},
      {"4", "Light", "Licht"},
      {"8", "Sun and its shadows", "Sonne und Schatten"},
      {"11", "Bounced light (4x as bright)", "Indirektes Licht (4x so hell)"},
      {"9", "Reflections", "Spiegelungen"},
      {"6", "Textures without light", "Texturen ohne Licht"},
      {"7", "Normals", "Normalen"},
      {"1", "Height", "H\xC3\xB6he"},
      {"2", "Roughness", "Rauheit"},
      {"3", "Metal", "Metall"},
      {"10", "Motion", "Bewegung"},
      {"5", "Do rays meet the surfaces", "Treffen Strahlen die Fl\xC3\xA4" "chen"}};
  return views;
}

// To look into the picture: for the new renderer.
SettingsPage DeveloperPage() {
  SettingsPage page{"Developer", "Entwickler", {}};
  auto add = [&](Setting setting) {
    setting.enabled_by = "native_renderer";
    page.settings.push_back(std::move(setting));
  };
  auto key = [&](const char* cvar, const char* en, const char* de, const char* help_en, const char* help_de) {
    Setting setting{cvar, en, de, std::string(help_en) + "\n\nTo change the key: Enter or a click, then the new key.",
                    std::string(help_de) + "\n\nTaste \xC3\xA4" "ndern: Eingabe oder ein Klick, dann die neue Taste."};
    setting.key_bind = true;
    add(std::move(setting));
  };
  add({"native_renderer_view", "Debug view", "Debug-Ansicht",
       "Shows one part of what the new renderer works with in place of the picture. The two keys below step through them "
       "while you play.",
       "Zeigt statt des Bildes einen Teil dessen, womit der neue Renderer arbeitet. Die zwei Tasten darunter schalten sie "
       "beim Spielen durch.",
       DebugViews()});
  key("bind_next_view", "Next debug view (key)", "N\xC3\xA4" "chste Debug-Ansicht (Taste)", "Shows the next one. After the last comes the picture.",
      "Zeigt die n\xC3\xA4" "chste. Nach der letzten kommt das Bild.");
  key("bind_previous_view", "Previous debug view (key)", "Vorige Debug-Ansicht (Taste)", "Shows the one before.", "Zeigt die vorige.");
  add({"native_renderer_only_generated", "Only generated frames", "Nur erzeugte Bilder",
       "Shows only the pictures frame generation makes, to see their faults. Half as many as with it. Needs Frame generation.",
       "Zeigt nur die Bilder, die die Zwischenbildberechnung erzeugt, um ihre Fehler zu sehen. Halb so viele wie mit ihr. "
       "Braucht Zwischenbilder."});
  add({"native_renderer_numbers", "Debug numbers", "Debug-Zahlen",
       "Frame rate, sizes and what each part of a picture costs, at the right edge.",
       "Bildrate, Gr\xC3\xB6\xC3\x9F" "en und was jeder Teil eines Bildes kostet, am rechten Rand."});
  key("bind_original_picture", "Original picture (key)", "Originalbild (Taste)",
      "Switches between the new renderer and the game's own picture, to compare them at the same place.",
      "Schaltet zwischen dem neuen Renderer und dem Bild des Spiels um, um sie am selben Ort zu vergleichen.");
  page.settings.back().enabled_by.clear();  // it is the way back too
  key("bind_mark_place", "Mark the place (key)", "Ort merken (Taste)", "Keeps where you stand, one place per level.",
      "Merkt sich, wo du stehst, einen Ort je Level.");
  page.settings.back().enabled_by.clear();
  key("bind_go_to_marked_place", "Go to the marked place (key)", "Zum gemerkten Ort (Taste)", "Puts you there. Nothing else changes.",
      "Setzt dich dorthin. Sonst \xC3\xA4ndert sich nichts.");
  page.settings.back().enabled_by.clear();
  key("bind_save_scene", "Save the scene (key)", "Szene speichern (Taste)",
      "Saves the picture and everything in it, to look into what looks wrong. The files scene_... lie beside the game.",
      "Speichert das Bild und alles darin, um zu untersuchen, was falsch aussieht. Die Dateien scene_... liegen neben dem Spiel.");
  return page;
}

// The rows of the renderer that isn't in use do nothing.
void LeaveOutUnused(std::vector<SettingsPage>& pages) {
  const bool native = rex::cvar::GetFlagByName("native_renderer") == "true";
  static const std::set<std::string> emulated = {
      "resolution_scale", "scene_size", "anisotropic_override", skylanders::HdTexturesSetting().cvar,
      "swap_post_effect", "render_target_path_d3d12", "gpu_backend", "rt_accel",
      // These sharpen the finished picture with its texts; native_renderer_sharpness only the scene.
      "present_effect", "present_cas_additional_sharpness"};
  for (SettingsPage& page : pages) {
    std::erase_if(page.settings, [&](const Setting& setting) {
      if (!native) return setting.cvar == "native_renderer_upscaled" || setting.cvar == "native_renderer_sharpness";
      return emulated.contains(setting.cvar) || setting.enabled_by == "rt_accel" || setting.en == "Preset";
    });
  }
}

std::vector<SettingsPage> BuildSettingsPages(std::function<void()> open_all_settings) {
  std::vector<SettingsPage> pages = {GraphicsPage(), RayTracingPage(), FrameRatePage(), GamePage(), PortalPage(),
                                     ControlsPage(), ExtrasPage(), skylanders::ModsPage("giants")};
  SettingsPage advanced = DeveloperPage();
  Setting all;
  all.en = "All settings (for developers)";
  all.de = "Alle Einstellungen (f\xC3\xBCr Entwickler)";
  all.help_en =
      "The SDK's full list of every setting (F10). Its \"Save to config\" button rewrites the "
      "whole settings file and drops its comments; this menu saves only what you change.";
  all.help_de =
      "Die vollst\xC3\xA4ndige Liste aller Einstellungen des SDK (F10). Sein \"Save to config\" "
      "schreibt die ganze Einstellungsdatei neu und verwirft ihre Kommentare; dieses Men\xC3\xBC "
      "speichert nur, was du \xC3\xA4nderst.";
  all.action = std::move(open_all_settings);
  advanced.settings.push_back(std::move(all));
  pages.push_back(std::move(advanced));
  LeaveOutUnused(pages);
  return pages;
}

void StepDebugView(int by) {
  if (rex::cvar::GetFlagByName("native_renderer") != "true") return;
  const auto& views = DebugViews();
  const std::string now = rex::cvar::GetFlagByName("native_renderer_view");
  const auto at = std::find_if(views.begin(), views.end(), [&](const SettingOption& view) { return view.value == now; });
  const size_t next = (at == views.end() ? 0 : at - views.begin() + views.size() + by) % views.size();
  rex::cvar::SetFlagByName("native_renderer_view", views[next].value);
  skylanders::PostPortalToast(next ? views[next].en.c_str() : "Debug view off", next ? views[next].de.c_str() : "Debug-Ansicht aus");
}

}  // namespace giantsrecomp
