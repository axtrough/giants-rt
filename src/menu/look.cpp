#include "look.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "portal_rex/menu_draw.h"

namespace giantsrecomp::look {
namespace {

using namespace skylanders::menu_draw;

constexpr float kPi = 3.14159265f;

ImVec2 At(ImVec2 c, float r, float angle) { return {c.x + r * std::cos(angle), c.y + r * std::sin(angle)}; }
float Fraction(float v) { return v - std::floor(v); }
// The same number for the same `n`, 0-1.
float Chance(int n) { return Fraction(std::sin(float(n) * 12.9898f) * 43758.547f); }

// A triangle with a colour per corner.
void Triangle(ImDrawList* dl, ImVec2 a, ImU32 ca, ImVec2 b, ImU32 cb, ImVec2 c, ImU32 cc) {
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  dl->PrimReserve(3, 3);
  dl->PrimVtx(a, uv, ca);
  dl->PrimVtx(b, uv, cb);
  dl->PrimVtx(c, uv, cc);
}

// Points in a box from -1 to 1, put in the circle.
void Fill(ImDrawList* dl, ImVec2 c, float r, std::initializer_list<ImVec2> points, ImU32 colour) {
  for (const ImVec2& p : points) dl->PathLineTo({c.x + p.x * r, c.y + p.y * r});
  dl->PathFillConcave(colour);
}
struct Curve {
  ImVec2 b, c, d;
};
void FillCurves(ImDrawList* dl, ImVec2 c, float r, ImVec2 from, std::initializer_list<Curve> curves, ImU32 colour) {
  auto at = [&](ImVec2 p) { return ImVec2{c.x + p.x * r, c.y + p.y * r}; };
  dl->PathLineTo(at(from));
  for (const Curve& curve : curves) dl->PathBezierCubicCurveTo(at(curve.b), at(curve.c), at(curve.d), 14);
  dl->PathFillConcave(colour);
}

struct Page {
  const char* title;
  Element element;
  const char *en, *de;
};
constexpr Page kPages[] = {
    {"Game", Element::kLife, "Your adventure, your rules.", "Dein Abenteuer, deine Regeln."},
    {"Graphics", Element::kWater, "How sharp Skylands looks.", "Wie scharf Skylands aussieht."},
    {"Ray tracing", Element::kFire, "Real light. No tricks.", "Echtes Licht. Keine Tricks."},
    {"Frame rate", Element::kAir, "Light as a cloud.", "Leicht wie eine Wolke."},
    {"Portal", Element::kMagic, "Where the Skylanders come from.", "Wo die Skylanders herkommen."},
    {"Menu buttons", Element::kTech, "What opens what.", "Was was \xC3\xB6" "ffnet."},
    {"Controls", Element::kTech, "What opens what.", "Was was \xC3\xB6" "ffnet."},
    {"Keyboard", Element::kTech, "Every key, your way.", "Jede Taste, wie du willst."},
    {"Controller", Element::kTech, "Every button, your way.", "Jeder Knopf, wie du willst."},
    {"Extras", Element::kUndead, "Things that were never in the box.", "Was nie in der Schachtel war."},
    {"Mods", Element::kMagic, "Made by players.", "Von Spielern gemacht."},
    {"Advanced", Element::kEarth, "Down in the engine room.", "Unten im Maschinenraum."},
};
const Page* PageOf(const std::string& title) {
  const auto page = std::find_if(std::begin(kPages), std::end(kPages), [&](const Page& p) { return title == p.title; });
  return page == std::end(kPages) ? nullptr : page;
}

// What flies out of the portal: which way and how fast a piece goes, S() units over its life.
struct Drift {
  float x, y, sway;
};
constexpr Drift kDrift[] = {
    {500, -220, 30},   // magic
    {260, -640, 26},   // water: bubbles
    {380, -620, 44},   // fire: embers
    {420, 520, 6},     // earth: dust
    {620, 300, 70},    // life: leaves
    {1500, -60, 24},   // air
    {760, -90, 0},     // tech: sparks
    {460, -330, 90},   // undead: wisps
};

}  // namespace

Element ElementOf(const std::string& page_en) {
  const Page* page = PageOf(page_en);
  return page ? page->element : Element::kMagic;
}

const char* LineOf(const std::string& page_en, bool german) {
  const Page* page = PageOf(page_en);
  return !page ? "" : german ? page->de : page->en;
}

ImU32 ColourOf(Element element) {
  switch (element) {
    case Element::kWater: return Rgba(70, 178, 255);
    case Element::kFire: return Rgba(255, 128, 48);
    case Element::kEarth: return Rgba(222, 164, 96);
    case Element::kLife: return Rgba(134, 224, 84);
    case Element::kAir: return Rgba(168, 232, 246);
    case Element::kTech: return Rgba(255, 192, 58);
    case Element::kUndead: return Rgba(104, 232, 190);
    default: return Rgba(200, 128, 255);
  }
}

ImU32 Mix(ImU32 a, ImU32 b, float t) {
  const ImVec4 x = ImGui::ColorConvertU32ToFloat4(a), y = ImGui::ColorConvertU32ToFloat4(b);
  return ImGui::ColorConvertFloat4ToU32({x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t, x.z + (y.z - x.z) * t, x.w + (y.w - x.w) * t});
}

ImU32 WithAlpha(ImU32 colour, float alpha) {
  return (colour & ~IM_COL32_A_MASK) | (ImU32(std::clamp(alpha, 0.0f, 1.0f) * 255.0f + 0.5f) << IM_COL32_A_SHIFT);
}

void Diamond(ImDrawList* dl, ImVec2 c, float w, float h, ImU32 colour) {
  dl->AddQuadFilled({c.x, c.y - h}, {c.x + w, c.y}, {c.x, c.y + h}, {c.x - w, c.y}, colour);
}

void Mark(ImDrawList* dl, ImVec2 c, float r) {
  constexpr Element kAround[] = {Element::kMagic, Element::kWater, Element::kAir, Element::kUndead,
                                 Element::kLife, Element::kTech, Element::kFire, Element::kEarth};
  for (int i = 0; i < 8; ++i) {
    const float angle = kPi * (0.25f * float(i) - 0.5f);
    dl->PathArcTo(c, r * 0.84f, angle - kPi * 0.1f, angle + kPi * 0.1f, 6);
    dl->PathStroke(ColourOf(kAround[i]), 0, r * 0.32f);
  }
  // Out of the gem to the right the eight colours, into it from the lower left the ray, between two stones.
  for (int i = 0; i < 8; ++i) {
    const float angle = kPi * (float(i) - 4.0f) / 25.0f;
    dl->AddTriangleFilled(c, At(c, r * 0.63f, angle), At(c, r * 0.63f, angle + kPi / 25.0f), ColourOf(kAround[i]));
  }
  dl->AddLine(At(c, r * 1.05f, kPi * 0.875f), c, IM_COL32_WHITE, r * 0.1f);
  Diamond(dl, c, r * 0.27f, r * 0.47f, IM_COL32_WHITE);
}

void Glow(ImDrawList* dl, ImVec2 c, float r, ImU32 colour) {
  const float alpha = float(colour >> IM_COL32_A_SHIFT) / 255.0f;
  constexpr int kSides = 40;
  // Two rings of triangles, so the light falls off like light and not in a straight line.
  const float mid = r * 0.45f;
  for (int i = 0; i < kSides; ++i) {
    const float a0 = 2 * kPi * float(i) / kSides, a1 = 2 * kPi * float(i + 1) / kSides;
    const ImU32 half = WithAlpha(colour, alpha * 0.34f), none = WithAlpha(colour, 0);
    Triangle(dl, c, colour, At(c, mid, a0), half, At(c, mid, a1), half);
    Triangle(dl, At(c, mid, a0), half, At(c, r, a0), none, At(c, r, a1), none);
    Triangle(dl, At(c, mid, a0), half, At(c, r, a1), none, At(c, mid, a1), half);
  }
}

void CutBox(ImDrawList* dl, ImVec2 a, ImVec2 b, float cut, ImU32 left, ImU32 right) {
  const int first = dl->VtxBuffer.Size;
  dl->PathLineTo({a.x + cut, a.y});
  dl->PathLineTo({b.x, a.y});
  dl->PathLineTo({b.x, b.y - cut});
  dl->PathLineTo({b.x - cut, b.y});
  dl->PathLineTo({a.x, b.y});
  dl->PathLineTo({a.x, a.y + cut});
  dl->PathFillConvex(IM_COL32_WHITE);
  const ImVec4 l = ImGui::ColorConvertU32ToFloat4(left), r = ImGui::ColorConvertU32ToFloat4(right);
  for (int i = first; i < dl->VtxBuffer.Size; ++i) {
    ImDrawVert& v = dl->VtxBuffer[i];
    const float t = std::clamp((v.pos.x - a.x) / std::max(b.x - a.x, 1.0f), 0.0f, 1.0f);
    const float edge = float(v.col >> IM_COL32_A_SHIFT) / 255.0f;  // the smoothing's own
    v.col = ImGui::ColorConvertFloat4ToU32(
        {l.x + (r.x - l.x) * t, l.y + (r.y - l.y) * t, l.z + (r.z - l.z) * t, (l.w + (r.w - l.w) * t) * edge});
  }
}

void CutBoxRim(ImDrawList* dl, ImVec2 a, ImVec2 b, float cut, ImU32 colour, float thickness) {
  const ImVec2 points[] = {{a.x + cut, a.y}, {b.x, a.y}, {b.x, b.y - cut}, {b.x - cut, b.y}, {a.x, b.y}, {a.x, a.y + cut}};
  dl->AddPolyline(points, int(std::size(points)), colour, ImDrawFlags_Closed, thickness);
}

void Rune(ImDrawList* dl, Element element, ImVec2 c, float r, ImU32 colour, ImU32 hole) {
  auto at = [&](float x, float y) { return ImVec2{c.x + x * r, c.y + y * r}; };
  switch (element) {
    case Element::kFire:
      FillCurves(dl, c, r, {0.10f, -1.0f},
                 {{{0.20f, -0.55f}, {0.80f, -0.25f}, {0.72f, 0.35f}},
                  {{0.66f, 0.80f}, {0.32f, 1.0f}, {0.0f, 1.0f}},
                  {{-0.42f, 1.0f}, {-0.76f, 0.72f}, {-0.72f, 0.22f}},
                  {{-0.70f, -0.06f}, {-0.52f, -0.26f}, {-0.40f, -0.46f}},
                  {{-0.36f, -0.24f}, {-0.28f, -0.14f}, {-0.16f, -0.10f}},
                  {{-0.22f, -0.50f}, {-0.08f, -0.78f}, {0.10f, -1.0f}}},
                 colour);
      FillCurves(dl, c, r, {0.06f, 0.10f},
                 {{{0.12f, 0.32f}, {0.36f, 0.40f}, {0.32f, 0.64f}},
                  {{0.28f, 0.84f}, {0.12f, 0.88f}, {0.0f, 0.88f}},
                  {{-0.20f, 0.88f}, {-0.34f, 0.74f}, {-0.30f, 0.54f}},
                  {{-0.26f, 0.38f}, {-0.02f, 0.30f}, {0.06f, 0.10f}}},
                 hole);
      break;
    case Element::kWater:
      FillCurves(dl, c, r, {0.0f, -1.0f},
                 {{{0.22f, -0.55f}, {0.70f, -0.10f}, {0.70f, 0.32f}},
                  {{0.70f, 0.72f}, {0.38f, 1.0f}, {0.0f, 1.0f}},
                  {{-0.38f, 1.0f}, {-0.70f, 0.72f}, {-0.70f, 0.32f}},
                  {{-0.70f, -0.10f}, {-0.22f, -0.55f}, {0.0f, -1.0f}}},
                 colour);
      dl->PathArcTo(at(0, 0.32f), r * 0.44f, kPi * 0.55f, kPi * 1.02f, 12);
      dl->PathStroke(hole, 0, r * 0.15f);
      break;
    case Element::kLife:
      FillCurves(dl, c, r, {0.82f, -0.90f},
                 {{{1.0f, 0.10f}, {0.62f, 0.82f}, {-0.10f, 0.72f}},
                  {{-0.72f, 0.62f}, {-0.86f, -0.02f}, {-0.46f, -0.42f}},
                  {{-0.12f, -0.76f}, {0.42f, -0.62f}, {0.82f, -0.90f}}},
                 colour);
      dl->AddBezierCubic(at(-0.86f, 1.0f), at(-0.56f, 0.42f), at(-0.08f, 0.04f), at(0.52f, -0.42f), hole, r * 0.12f);
      dl->AddBezierCubic(at(-0.88f, 1.0f), at(-0.74f, 0.74f), at(-0.62f, 0.58f), at(-0.48f, 0.44f), colour, r * 0.17f);
      break;
    case Element::kAir: {
      const float w = r * 0.19f;
      for (int i = 0; i < 3; ++i) {
        const float y = -0.34f + 0.42f * float(i), end = i == 1 ? 0.50f : i == 0 ? 0.26f : 0.08f;
        const float curl = i == 1 ? 0.30f : 0.25f, way = i == 0 ? -1.0f : i == 1 ? -1.0f : 1.0f;
        dl->PathLineTo(at(-0.96f + 0.16f * float(i == 1 ? 0 : 1), y));
        for (int k = 0; k <= 16; ++k) {
          const float a = kPi / 2 - way * 0 - kPi * 1.45f * float(k) / 16;
          dl->PathLineTo(at(end + curl * std::cos(a), y + way * (curl - curl * std::sin(a))));
        }
        dl->PathStroke(colour, 0, w);
      }
      break;
    }
    case Element::kEarth:
      Fill(dl, c, r, {{-0.95f, 0.72f}, {-0.62f, -0.10f}, {-0.24f, -0.34f}, {0.12f, -0.92f}, {0.52f, -0.62f}, {0.66f, -0.02f}, {0.95f, 0.72f}, {0.40f, 0.90f}, {-0.48f, 0.90f}}, colour);
      dl->AddLine(at(0.12f, -0.90f), at(0.04f, -0.10f), hole, r * 0.09f);
      dl->AddLine(at(0.04f, -0.12f), at(-0.60f, -0.08f), hole, r * 0.09f);
      dl->AddLine(at(0.04f, -0.12f), at(0.34f, 0.42f), hole, r * 0.09f);
      dl->AddLine(at(0.34f, 0.42f), at(0.92f, 0.70f), hole, r * 0.09f);
      dl->AddLine(at(0.34f, 0.42f), at(-0.46f, 0.88f), hole, r * 0.09f);
      break;
    case Element::kTech:
      for (int i = 0; i < 8; ++i) {
        const float a = kPi * float(i) / 4;
        dl->AddQuadFilled(At(c, r * 0.55f, a - 0.36f), At(c, r * 0.99f, a - 0.17f), At(c, r * 0.99f, a + 0.17f), At(c, r * 0.55f, a + 0.36f), colour);
      }
      dl->AddCircleFilled(c, r * 0.72f, colour);
      dl->AddCircleFilled(c, r * 0.32f, hole);
      break;
    case Element::kUndead:
      dl->AddEllipseFilled(at(0, -0.18f), {r * 0.78f, r * 0.74f}, colour);
      dl->AddRectFilled(at(-0.44f, 0.20f), at(0.44f, 0.94f), colour, r * 0.14f);
      dl->AddEllipseFilled(at(-0.32f, -0.08f), {r * 0.22f, r * 0.25f}, hole, 0.25f);
      dl->AddEllipseFilled(at(0.32f, -0.08f), {r * 0.22f, r * 0.25f}, hole, -0.25f);
      dl->AddTriangleFilled(at(0, 0.20f), at(0.11f, 0.42f), at(-0.11f, 0.42f), hole);
      for (float x : {-0.17f, 0.17f}) dl->AddLine(at(x, 0.60f), at(x, 0.96f), hole, r * 0.09f);
      break;
    default: {  // magic: a star of four long and four short points
      for (int i = 0; i < 16; ++i) {
        const float point = i % 2 ? 0.27f : i % 4 ? 0.52f : 1.0f;
        dl->PathLineTo(At(c, r * point, kPi * float(i) / 8));
      }
      dl->PathFillConcave(colour);
      dl->AddCircleFilled(c, r * 0.13f, hole);
      break;
    }
  }
}

void Ray(ImDrawList* dl, const std::vector<ImVec2>& points, ImU32 colour) {
  if (points.size() < 2) return;
  const int count = int(points.size());
  dl->AddPolyline(points.data(), count, WithAlpha(colour, 0.10f), 0, S(15));
  dl->AddPolyline(points.data(), count, WithAlpha(colour, 0.26f), 0, S(7));
  dl->AddPolyline(points.data(), count, colour, 0, S(2.6f));
  dl->AddPolyline(points.data(), count, WithAlpha(kWhite, 0.75f), 0, S(1.0f));
  float length = 0;
  for (int i = 1; i < count; ++i) length += std::hypot(points[i].x - points[i - 1].x, points[i].y - points[i - 1].y);
  // The light running along it.
  float way = Fraction(float(ImGui::GetTime()) * 0.55f) * length;
  for (int i = 1; i < count; ++i) {
    const ImVec2 a = points[i - 1], b = points[i];
    const float part = std::hypot(b.x - a.x, b.y - a.y);
    if (way <= part && part > 0) {
      const ImVec2 at{a.x + (b.x - a.x) * way / part, a.y + (b.y - a.y) * way / part};
      Glow(dl, at, S(20), WithAlpha(colour, 0.9f));
      dl->AddCircleFilled(at, S(3), kWhite);
      break;
    }
    way -= part;
  }
  for (int i = 1; i < count; ++i) {
    Glow(dl, points[i], S(16), WithAlpha(colour, 0.8f));
    Diamond(dl, points[i], S(5), S(5), kWhite);
  }
}

void Backdrop(ImDrawList* dl, ImVec2 size, ImVec2 portal, Element element, ImU32 colour) {
  const float time = float(ImGui::GetTime());
  const ImU32 deep = Mix(Rgba(7, 8, 13), colour, 0.055f);
  // Dark under the text, open at the right: a change shows in the game at once.
  const float solid = std::min(S(1180), size.x);
  dl->AddRectFilledMultiColor({0, 0}, {solid, size.y}, WithAlpha(deep, 0.97f), WithAlpha(deep, 0.90f), WithAlpha(deep, 0.90f), WithAlpha(deep, 0.97f));
  dl->AddRectFilledMultiColor({solid, 0}, size, WithAlpha(deep, 0.90f), WithAlpha(deep, 0.42f), WithAlpha(deep, 0.42f), WithAlpha(deep, 0.90f));
  dl->AddRectFilledMultiColor({0, size.y - S(190)}, size, WithAlpha(deep, 0), WithAlpha(deep, 0), WithAlpha(deep, 0.85f), WithAlpha(deep, 0.85f));

  Glow(dl, portal, S(1150), WithAlpha(colour, 0.30f));
  // Light out of the portal.
  for (int i = 0; i < 18; ++i) {
    const float angle = 2 * kPi * (float(i) / 18 + 0.03f * Chance(i)) + time * (i % 2 ? 0.035f : -0.022f);
    const float wide = 0.022f + 0.05f * Chance(i + 40), length = S(900 + 900 * Chance(i + 80));
    const float bright = 0.13f * (0.6f + 0.4f * std::sin(time * (0.5f + Chance(i + 7)) + float(i)));
    const ImU32 near = WithAlpha(colour, bright), far = WithAlpha(colour, 0);
    const ImVec2 middle = At(portal, length, angle);
    Triangle(dl, portal, near, At(portal, length, angle - wide), far, middle, far);
    Triangle(dl, portal, near, middle, far, At(portal, length, angle + wide), far);
  }
  const Drift drift = kDrift[int(element)];
  for (int i = 0; i < 70; ++i) {
    const float life = Fraction(time * (0.045f + 0.07f * Chance(i + 200)) + Chance(i));
    const float angle = 2 * kPi * Chance(i + 300), from = S(380) * std::sqrt(Chance(i + 400));
    const ImVec2 start = At(portal, from, angle);
    const float speed = 0.5f + Chance(i + 500);
    const ImVec2 at{start.x + S(drift.x) * life * speed + S(drift.sway) * std::sin(time * 1.3f + float(i)),
                    start.y + S(drift.y) * life * speed + S(drift.sway) * 0.4f * std::cos(time + float(i))};
    const float alpha = std::sin(kPi * life) * (0.35f + 0.65f * Chance(i + 600)), r = S(1.5f + 4.5f * Chance(i + 700));
    const ImU32 col = WithAlpha(Mix(colour, kWhite, 0.35f), alpha);
    switch (element) {
      case Element::kWater:
        dl->AddCircle(at, r * 1.5f, WithAlpha(col, alpha * 0.8f), 0, S(1.3f));
        break;
      case Element::kAir:
        dl->AddLine({at.x - r * 16, at.y}, at, WithAlpha(col, alpha * 0.35f), S(1.5f));
        break;
      case Element::kLife: {
        const float a = time * 0.9f + float(i);
        const ImVec2 u{std::cos(a) * r * 1.9f, std::sin(a) * r * 1.9f}, v{-u.y * 0.42f, u.x * 0.42f};
        dl->AddQuadFilled({at.x - u.x, at.y - u.y}, {at.x + v.x, at.y + v.y}, {at.x + u.x, at.y + u.y}, {at.x - v.x, at.y - v.y}, WithAlpha(col, alpha * 0.75f));
        break;
      }
      case Element::kTech:
      case Element::kEarth:
        dl->AddRectFilled({at.x - r * 0.6f, at.y - r * 0.6f}, {at.x + r * 0.6f, at.y + r * 0.6f}, WithAlpha(col, alpha * 0.8f));
        break;
      case Element::kMagic:
        Diamond(dl, at, r * 0.45f, r * 1.7f, col);
        Diamond(dl, at, r * 1.7f, r * 0.45f, col);
        break;
      default:
        Glow(dl, at, r * 3.2f, WithAlpha(col, alpha * 0.6f));
        dl->AddCircleFilled(at, r * 0.55f, col);
    }
  }
}

int Portal(ImDrawList* dl, ImVec2 c, float r, const std::vector<Stone>& stones, float turn, ImU32 colour, float opened) {
  const float time = float(ImGui::GetTime());
  const float step = kPi * 19 / 180, band = S(76);
  const ImU32 deep = Mix(Rgba(9, 10, 16), colour, 0.05f), stone = Mix(Rgba(34, 37, 49), colour, 0.09f);
  // The inside: dark, with light drawn into it.
  dl->AddCircleFilled(c, r, WithAlpha(deep, 0.96f), 96);
  for (int arm = 0; arm < 7; ++arm) {
    const float start = 2 * kPi * float(arm) / 7 + time * 0.16f + (1 - opened) * 3;
    constexpr int kParts = 26;
    for (int k = 0; k < kParts; ++k) {
      const float t0 = float(k) / kParts, t1 = float(k + 1) / kParts;
      const float alpha = 0.26f * std::sin(kPi * t0) * (arm % 2 ? 0.6f : 1.0f);
      dl->AddLine(At(c, r * (0.05f + 0.88f * t0), start + 2.3f * std::sqrt(t0)), At(c, r * (0.05f + 0.88f * t1), start + 2.3f * std::sqrt(t1)),
                  WithAlpha(colour, alpha), S(3 + 13 * t0));
    }
  }
  Glow(dl, c, r * 0.8f, WithAlpha(colour, 0.42f));
  // The ring of stones.
  dl->AddCircle(c, r, Rgba(0, 0, 0, 150), 128, band + S(16));
  dl->AddCircle(c, r, deep, 128, band);
  const int count = int(stones.size());
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  int over = -1;
  const float stand = turn - std::floor(turn + 0.5f);  // the ring's stones stand still between pages
  auto tile = [&](float angle, ImU32 col, float wide) {
    dl->PathArcTo(c, r, angle - step * 0.46f, angle + step * 0.46f, 14);
    dl->PathStroke(col, 0, wide);
  };
  for (int i = -9; i <= 9; ++i) tile((float(i) - stand) * step, stone, band - S(8));
  for (int i = 0; i < 90; ++i) {
    const float angle = 2 * kPi * float(i) / 90 - turn * step;
    dl->AddLine(At(c, r - band / 2 - S(10), angle), At(c, r - band / 2 - S(i % 5 ? 15 : 22), angle), WithAlpha(colour, i % 5 ? 0.25f : 0.6f), S(1.6f));
  }
  dl->AddCircle(c, r - band / 2, WithAlpha(colour, 0.55f), 128, S(2));
  dl->AddCircle(c, r + band / 2, WithAlpha(colour, 0.85f), 128, S(2.5f));
  dl->AddCircle(c, r + band / 2 + S(9), WithAlpha(colour, 0.18f), 128, S(9));
  for (int i = 0; i < count; ++i) {
    const float away = Distance(float(i), turn, float(count));
    const float near = std::clamp(1 - std::abs(away), 0.0f, 1.0f), seen = std::clamp(5.0f - std::abs(away), 0.0f, 1.0f) * opened;
    if (seen <= 0) continue;
    const float angle = away * step;
    const ImVec2 at = At(c, r + S(5) * near, angle);
    if (std::hypot(mouse.x - at.x, mouse.y - at.y) < band * 0.55f) over = i;
    const bool hover = over == i;
    const ImU32 own = ColourOf(stones[i].element);
    if (near > 0) {
      Glow(dl, at, S(120), WithAlpha(own, 0.55f * near));
      tile(angle, WithAlpha(own, near), band - S(4));
    }
    const ImU32 rune = Mix(hover ? own : Mix(own, stone, 0.38f), Rgba(16, 14, 22), near);
    Rune(dl, stones[i].element, at, S(20 + 7 * near), WithAlpha(rune, seen), WithAlpha(near > 0.5f ? own : stone, seen));
    const float size = S(22 + 9 * near);
    const ImVec2 text = TextSize(BoldFont(), size, stones[i].title);
    const ImVec2 end = At(c, r - band / 2 - S(34), angle);
    // Up and down the ring the inside gets narrow: there the stone's sign has to do.
    const float room = std::clamp((end.x - text.x - S(14)) / S(24), 0.0f, 1.0f);
    Label(dl, BoldFont(), size, {end.x - text.x, CapCentredY(end.y, size)}, WithAlpha(near > 0.5f || hover ? kWhite : kDim, seen * room * (0.72f + 0.28f * near)), stones[i].title);
    if (hover) dl->AddCircle(at, S(33), WithAlpha(own, 0.9f), 0, S(2));
  }
  return over;
}

}  // namespace giantsrecomp::look
