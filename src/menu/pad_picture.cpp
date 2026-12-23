// The Xbox controller of the settings menu's controls page: plain and dark, only the letters in colour.

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>
#include <vector>

#include "look.h"
#include "portal_rex/menu_draw.h"

namespace giantsrecomp::look {
namespace {

using skylanders::menu_draw::BoldFont;
using skylanders::menu_draw::Rgba;
using skylanders::menu_draw::S;
using skylanders::menu_draw::TextSize;

const ImU32 kRim = Rgba(92, 95, 104), kBody = Rgba(50, 52, 59), kPart = Rgba(33, 34, 40), kDeep = Rgba(18, 19, 23);
const ImU32 kSign = Rgba(190, 193, 202), kWhite = Rgba(240, 241, 245);

// The picture is 400 wide, from y = -22 to 280, its middle at x = 0. Where its buttons are, and how large.
struct Button {
  const char* name;
  float x, y, r;
};
constexpr Button kButtons[] = {
    {"guide", 0, 35, 16},   {"back", -30, 76, 10}, {"start", 30, 76, 10}, {"ls", -104, 77, 28}, {"rs", 53, 138, 28},
    {"a", 104, 105, 13.5f}, {"b", 131, 78, 13.5f}, {"x", 77, 78, 13.5f},  {"y", 104, 51, 13.5f}, {"lb", -106, 3, 10},
    {"rb", 106, 3, 10},     {"lt", -98, -15, 7},   {"rt", 98, -15, 7},    {"up", -53, 121, 10}, {"down", -53, 165, 10},
    {"left", -75, 143, 10}, {"right", -31, 143, 10}};

}  // namespace

float Pad(ImDrawList* dl, ImVec2 a, ImVec2 b, const std::vector<PadLight>& lights) {
  const float scale = std::min((b.x - a.x) / 400, (b.y - a.y) / 302);
  if (scale <= 0) return a.y;
  const float middle = (a.x + b.x) / 2;
  const auto at = [&](float x, float y) { return ImVec2{middle + x * scale, a.y + (y + 22) * scale}; };
  const auto circle = [&](float x, float y, float r, ImU32 colour) { dl->AddCircleFilled(at(x, y), r * scale, colour); };
  const auto line = [&](float x0, float y0, float x1, float y1, ImU32 colour, float width) {
    dl->AddLine(at(x0, y0), at(x1, y1), colour, width * scale);
  };
  const auto letter = [&](const char* text, float x, float y, float size, ImU32 colour) {
    const ImVec2 wide = TextSize(BoldFont(), size * scale, text), c = at(x, y);
    dl->AddText(BoldFont(), size * scale, {c.x - wide.x / 2, c.y - wide.y / 2}, colour, text);
  };

  // Triggers and bumpers, behind the body. The filling wants its points clockwise.
  for (const float side : {-1.0f, 1.0f}) {
    const auto shape = [&](std::initializer_list<ImVec2> curves, ImVec2 end, ImU32 colour) {
      for (auto p = curves.begin(); p != curves.end(); ++p) {
        if (p == curves.begin()) dl->PathLineTo(at(side * p->x, p->y - 8));
        else {
          dl->PathBezierCubicCurveTo(at(side * p[0].x, p[0].y - 8), at(side * p[1].x, p[1].y - 8), at(side * p[2].x, p[2].y - 8), 20);
          p += 2;
        }
      }
      dl->PathLineTo(at(side * end.x, end.y));
      if (side < 0) std::reverse(dl->_Path.begin(), dl->_Path.end());
      const ImVector<ImVec2> rim = dl->_Path;
      dl->PathFillConcave(colour);
      dl->AddPolyline(rim.Data, rim.Size, kRim, ImDrawFlags_Closed, 1.5f * scale);
    };
    shape({{72, 6}, {76, -8}, {86, -13}, {100, -13}, {114, -13}, {124, -4}, {128, 12}}, {128, 30}, kDeep);
    shape({{60, 12}, {66, 4}, {68, 0}, {78, 0}, {104, 0}, {130, 10}, {144, 36}}, {130, 50}, kPart);
  }

  const auto curve = [&](float x1, float y1, float x2, float y2, float x3, float y3) {
    dl->PathBezierCubicCurveTo(at(x1, y1), at(x2, y2), at(x3, y3), 24);
  };
  dl->PathLineTo(at(-62, 8));
  dl->PathLineTo(at(62, 8));
  curve(96, 9, 126, 16, 141, 33);
  curve(156, 56, 184, 142, 195, 197);
  curve(201, 232, 196, 266, 160, 278);
  curve(140, 270, 122, 240, 104, 216);
  curve(92, 202, 80, 200, 58, 200);
  dl->PathLineTo(at(-58, 200));
  curve(-80, 200, -92, 202, -104, 216);
  curve(-122, 240, -140, 270, -160, 278);
  curve(-196, 266, -201, 232, -195, 197);
  curve(-184, 142, -156, 56, -141, 33);
  curve(-126, 16, -96, 9, -62, 8);
  const ImVector<ImVec2> rim = dl->_Path;
  dl->PathFillConcave(kBody);
  dl->AddPolyline(rim.Data, rim.Size, kRim, ImDrawFlags_Closed, 2 * scale);

  // The marks' light lies under the buttons, so that their letters stay clear.
  const float pulse = 0.5f + 0.5f * std::sin(float(ImGui::GetTime()) * 4);
  const auto lit = [&](const auto& draw) {
    for (const PadLight& light : lights) {
      for (const Button& button : kButtons) {
        if (button.name == light.button) draw(light, at(button.x, button.y), (button.r + 3) * scale + S(4.5f) * float(light.ring));
      }
    }
  };
  lit([&](const PadLight& light, ImVec2 c, float r) { Glow(dl, c, r + S(18), WithAlpha(light.colour, 0.4f + 0.3f * pulse)); });

  circle(0, 35, 16, kDeep);
  circle(0, 35, 14.5f, kWhite);
  for (const float side : {-1.0f, 1.0f}) {  // the X in it
    dl->PathLineTo(at(side * 9, 45));
    dl->PathBezierCubicCurveTo(at(side * 6, 38), at(side * 2, 32), at(side * -8, 25.5f), 12);
    dl->PathStroke(kBody, 0, 4 * scale);
  }

  for (const float x : {-30.0f, 30.0f}) circle(x, 76, 10, kDeep);
  for (const float y : {-4.0f, 0.0f, 4.0f}) line(25, 76 + y, 35, 76 + y, kSign, 1.6f);
  dl->AddRect(at(-35, 71), at(-29, 76), kSign, 0, 0, 1.4f * scale);
  dl->AddRectFilled(at(-32.5f, 73.5f), at(-24.5f, 80.5f), kDeep);
  dl->AddRect(at(-32, 74), at(-25, 80), kSign, 0, 0, 1.4f * scale);
  dl->AddRectFilled(at(-11, 92), at(11, 105), kDeep, 6.5f * scale);  // share
  line(0, 95, 0, 100.5f, kSign, 1.4f);
  line(-5, 99, -5, 102, kSign, 1.4f);
  line(5, 99, 5, 102, kSign, 1.4f);
  line(-5.7f, 102, 5.7f, 102, kSign, 1.4f);

  for (const auto& [x, y] : {std::pair{-104.0f, 77.0f}, std::pair{53.0f, 138.0f}}) {
    circle(x, y, 28, kDeep);
    circle(x, y, 24, kRim);
    circle(x, y, 22.5f, kPart);
    circle(x, y, 15.5f, kDeep);
    circle(x, y, 14, kBody);
  }

  circle(-53, 143, 33, kDeep);
  circle(-53, 143, 31, kPart);
  dl->AddRectFilled(at(-63, 114), at(-43, 172), kRim, 3 * scale);
  dl->AddRectFilled(at(-82, 133), at(-24, 153), kRim, 3 * scale);
  dl->AddRectFilled(at(-62, 115), at(-44, 171), kBody, 2.5f * scale);
  dl->AddRectFilled(at(-81, 134), at(-25, 152), kBody, 2.5f * scale);

  struct Face {
    const char* text;
    float x, y;
    ImU32 colour;
  };
  for (const Face& face : {Face{"A", 104, 105, Rgba(120, 200, 80)}, Face{"B", 131, 78, Rgba(230, 70, 65)},
                           Face{"X", 77, 78, Rgba(70, 155, 235)}, Face{"Y", 104, 51, Rgba(240, 205, 50)}}) {
    circle(face.x, face.y, 13.5f, kDeep);
    letter(face.text, face.x, face.y, 20, face.colour);
  }
  letter("LB", -106, 4, 11, kSign);
  letter("RB", 106, 4, 11, kSign);

  // One ring around the other for a button with several.
  lit([&](const PadLight& light, ImVec2 c, float r) {
    dl->AddCircle(c, r + S(1), kDeep, 0, S(5));
    dl->AddCircle(c, r, light.colour, 0, S(3));
  });
  return at(0, 280).y;
}

}  // namespace giantsrecomp::look
