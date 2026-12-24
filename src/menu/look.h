#pragma once

// The menus' own look: a portal whose stones are the pages, each page in the colour of an element, and a ray of light
// that runs from the chosen stone to the chosen row and on to its text. Everything is drawn here as shapes; no
// pictures, none of the game's art and none of the launcher's. Sizes are menu_draw's S() units; UI thread only.

#include <string>
#include <vector>

#include <imgui.h>

namespace giantsrecomp::look {

enum class Element { kMagic, kWater, kFire, kEarth, kLife, kAir, kTech, kUndead };

Element ElementOf(const std::string& page_en);  // by the page's English title
ImU32 ColourOf(Element element);
ImU32 Mix(ImU32 a, ImU32 b, float t);
ImU32 WithAlpha(ImU32 colour, float alpha);  // alpha 0-1

// A page's line under its title, "" for one without.
const char* LineOf(const std::string& page_en, bool german);

// The element's sign in a circle of radius `r`; `hole` is what shows through it.
void Rune(ImDrawList* dl, Element element, ImVec2 c, float r, ImU32 colour, ImU32 hole);

// A box with its top left and bottom right corners cut, `left` to `right` in colour.
void CutBox(ImDrawList* dl, ImVec2 a, ImVec2 b, float cut, ImU32 left, ImU32 right);
void CutBoxRim(ImDrawList* dl, ImVec2 a, ImVec2 b, float cut, ImU32 colour, float thickness);
void Diamond(ImDrawList* dl, ImVec2 c, float w, float h, ImU32 colour);
void Mark(ImDrawList* dl, ImVec2 c, float r);  // the logo, small (.github/images/logo.svg)
void Glow(ImDrawList* dl, ImVec2 c, float r, ImU32 colour);  // fades to nothing at r

// The ray: through all points, with light running along it.
void Ray(ImDrawList* dl, const std::vector<ImVec2>& points, ImU32 colour);

// The dark behind the menu, the light out of the portal and what flies in it.
void Backdrop(ImDrawList* dl, ImVec2 size, ImVec2 portal, Element element, ImU32 colour);

struct Stone {
  std::string title;
  Element element;
};
// The portal with a stone per page; `turn` is the page (between two while it turns) that stands at the right, where the
// ray starts. `opened` 0-1 while it opens. Returns the stone under the mouse, or -1.
int Portal(ImDrawList* dl, ImVec2 c, float r, const std::vector<Stone>& stones, float turn, ImU32 colour, float opened);

// A light on a controller button, named as the *_buttons settings do ("a", "lb", "ls", "up", "guide"); `ring` > 0 goes
// around the earlier ones of the same button.
struct PadLight {
  std::string button;
  ImU32 colour;
  int ring;
};
// An Xbox controller as large as fits into [a, b], centred at the top; returns where it ends
// (pad_picture.cpp).
float Pad(ImDrawList* dl, ImVec2 a, ImVec2 b, const std::vector<PadLight>& lights);

// How far `turn` is from page `i` in a ring of `count`, the short way round.
constexpr float Distance(float i, float turn, float count) {
  float d = i - turn;
  while (d > count / 2) d -= count;
  while (d < -count / 2) d += count;
  return d;
}
static_assert(Distance(10, 0, 11) == -1 && Distance(0, 10, 11) == 1 && Distance(3, 2.5f, 11) == 0.5f);

}  // namespace giantsrecomp::look
