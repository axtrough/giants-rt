// The native renderer: draws the captured frames (native_frame_capture.h) with a D3D12 queue of its
// own. Its picture is shown in the game's window, or in one next to it to compare with the emulated one.
//
// It draws the game camera's meshes with the game's own shaders, translated to HLSL
// (shader_translator.h), its constants and its depth, blend and alpha test state. The roughness maps
// of tools/material_maps reshape the highlights, the height maps give parallax.
// The sun's shadows are ray traced (native_shadows.h).
// The draws without indices follow the same way: particles, the bloom and blur over the finished scene,
// the interface; at last the display's gamma ramp.
// Not yet: reflections.

#include "native_renderer.h"

#ifdef _WIN32

#include <windows.h>

#include <DirectXPackedVector.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/d3d12/d3d12_hdr.h>
#include <rex/ui/d3d12/d3d12_other_picture.h>

#include "../../thirdparty/fidelityfx/antilag2/ffx_antilag2_dx12.h"
#include "baked_lamps.h"
#include "light_picture.h"
#include "drawn_ground.h"
#include "low_sky.h"
#include "level_view.h"
#include "mip_levels.h"
#include "native_frame_capture.h"
#include "native_ngx.h"
#include "native_shadows.h"
#include "native_upscaler.h"
#include "shader_translator.h"

REXCVAR_DEFINE_BOOL(native_renderer, false, "Graphics",
                    "Draw the game's captured meshes natively (D3D12), with ray traced light")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(native_renderer_replace, true, "Graphics",
                    "Show the native renderer's picture in the game's window; off: in a window of its own")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(native_renderer_smooth, true, "Graphics", "Smooth the edges in the native renderer's picture")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_INT32(native_renderer_upscaled, 1, "Graphics",
                     "Textures: 0 the game's own, 1 those of texture_packs/hd (made by tools/texture_pack), 2 those of "
                     "texture_packs/upscaled, the first pack")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_INT32(native_renderer_fsr, 0, "Graphics",
                     "AMD FSR in the native renderer: 0 off, 1 only smoother edges, else the scene is drawn smaller and "
                     "made bigger: 2 quality (1.5 times), 3 balanced (1.7), 4 performance (2)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(native_renderer_sharpness, 0, "Graphics",
                      "How much FSR sharpens the native renderer's scene, 0 to 1; the interface stays as it is")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(native_renderer_regeneration, false, "Graphics",
                    "AMD FSR Ray Regeneration smooths the traced light in the native renderer (RX 9000 series)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(native_renderer_glow, 1, "Graphics",
                      "How much light glowing things give in the native renderer, 1: as measured")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(native_renderer_generation, false, "Graphics",
                    "AMD FSR Frame Generation: the native renderer shows a picture of its own between each two of the game")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(native_renderer_anti_lag, false, "Graphics",
                    "AMD Anti-Lag 2, on GeForce cards NVIDIA Reflex: the game reads the controller as late as it can, with the "
                    "native renderer")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(native_renderer_dlss, false, "Graphics",
                    "NVIDIA's DLSS, DLSS Frame Generation and DLSS Ray Reconstruction in place of AMD's FSR in the native "
                    "renderer, on GeForce RTX cards (untested)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(native_renderer_parallax, true, "Graphics",
                    "The relief of stone and wood shifts with the camera in the native renderer")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(native_renderer_caching, false, "Graphics",
                    "AMD FSR Radiance Caching learns the light on what is out of the picture, in the native renderer")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(native_renderer_shot, "", "Graphics",
                      "Save the native window's next frame to this .bmp file (once per name), and its "
                      "captured draws next to it as .frame, those without indices as .passes, the gamma "
                      "ramp as .ramp")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_STRING(native_renderer_maps, "material_maps", "Graphics",
                      "Folder of the height, roughness and metal maps made by tools/material_maps");
REXCVAR_DEFINE_STRING(native_renderer_shaders, "native_shaders", "Graphics",
                      "Folder the compiled shaders of the native renderer are kept in; empty: nowhere");
REXCVAR_DEFINE_INT32(native_renderer_view, 0, "Graphics",
                     "What the native window shows: 0 the picture, 1 height, 2 roughness, 3 metal, "
                     "4 the ray traced light on white, 5 where rays "
                     "meet the surfaces drawn (yellow: right, green: elsewhere, black: nothing), 6 the paint without "
                     "light, 7 the normals, 8 the sun's light, 9 what mirrors show, 10 the motion, 11 the light that "
                     "bounced off something")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(native_renderer_only_generated, false, "Graphics",
                    "To look at: of the native renderer's pictures only those frame generation makes, half as many")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace {
// A folder beside the game's program, also when the game was started from another folder (by a launcher or a shortcut):
// without this it had neither material maps nor HD textures there, and said nothing.
std::filesystem::path OfTheGame(const std::filesystem::path& folder) {
  std::error_code error;
  if (folder.empty() || folder.is_absolute() || std::filesystem::exists(folder, error)) return folder;
  wchar_t program[4096] = {};
  GetModuleFileNameW(nullptr, program, DWORD(std::size(program)));
  return std::filesystem::path(program).parent_path() / folder;
}

using Microsoft::WRL::ComPtr;
using native_capture::CapturedDraw;
using native_capture::CapturedFrame;

constexpr UINT kWidth = 2560, kHeight = 1440, kBuffers = 2, kMaxTextures = 4096;
constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
// What the scene and everything after it is painted into: colours as they are shown. With HDR those above 1 are
// brighter than white.
std::mutex numbers_mutex;
std::string numbers;  // for NativeRendererNumbers()
AMD::AntiLag2DX12::Context anti_lag;       // the driver's, which takes calls from any thread
std::atomic<int> in_flight = 0;  // pictures the card has not finished
std::atomic<bool> anti_lag_ready = false;  // set once: the card has it
std::atomic<bool> reflex_ready = false;    // the same, NVIDIA's

bool paint_hdr = false;  // follows rex::ui::d3d12::Hdr() between two pictures
DXGI_FORMAT PaintFormat() { return paint_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : kColorFormat; }
DXGI_FORMAT HandedFormat() {  // the presenter's
  return paint_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R10G10B10A2_UNORM;
}

// Depth is near / w with a greater test (reversed, infinite), whatever the game's own range is.
// Around both translated shaders.
constexpr char kCommon[] = R"(
cbuffer Draw : register(b0) {
  row_major float4x4 view_from_model;
  float2 projection;  // its scale
  float alpha_cut;
  uint view;
  uint4 textures[16];  // x: slot, y: sampler, z: the blur reads its own picture, which has twice the pixels each way of the game's
  uint4 stream_base;   // byte offsets of the vertex streams
  int normal_offset, tangent_offset;  // in bytes, -1: none
  uint vertex_stride, vertex_bytes;
  struct {
    float2 relief;  // its height in texture coordinates, 0: no parallax
    float roughness;  // the average
    uint slot;  // 0: there are no maps
  } layers[2];
  row_major float4x4 eye_from_clip;  // kind 4: a side of the sky's box from clip space
  float4 to_sun;     // view space
  float4 sun_light;  // linear, as all traced light
  float4 sky_light;  // for what has no traced light of its own; a: times this it is as before hidden lamps took its place
  uint traced;  // 1: its light is the ray traced one, none of the game's
  uint sun_slot;
  uint vertex_count, skinned_at;
  int baked_offset;  // of the colour whose light is left out, see Vertex; -1: none
  float layer_share;  // as in CapturedDraw
  uint kind;  // 9: the figure shown through what hides it, 8: a cloud of dust, 7: a puddle, 1: stamped into the ground, 2: solid bits lying or flying about, 3: only normals, 4: sky, 5: mist, 6: only the glow of its parts
  float far_depth;  // the scene's depth at no end
  uint scene_depth;  // the slot
  uint light_slot, normals_slot;
  uint moving;  // not a part of the level; 2: of the player's figure
  uint baked_stream, baked_stride;
  uint mirror_slot, water;  // water: its surface mirrors; 2: a puddle, 3: worn metal, 4: a pool on the ground, 5: the portal's disc, glass that glows
  uint air_slot;
  float cracks;  // how much the first layer glows where the second is clear, as in the mask of the bloom; -1: the second shines
  uint glow_slot;  // not 0: the maps whose alpha channel says how much each texel glows, 1 for not at all
  float least_glow;  // what the game's mask has for the whole mesh
  uint shiny;  // the picture of a shiny ball is one of 1: eyes, glass or gems, 2: metal, 4: wet skin; 3: on something see-through
  int old_at;  // where in old_skinned the vertices of the frame before are; -1: old_from_view moves them
  float2 jitter;  // the shift of the picture, in clip space
  float2 size;  // of the scene's picture
  uint old_bytes;
  float brightest;  // with HDR the brightest colour this paints or reads; 0: no HDR, the 8 bits see to it
  row_major float4x4 old_from_view;  // to the view space of the frame before, with the mesh's own movement
  float painted_relief;  // for the normals, where the game has no normal map: how deep black paint lies under white, in texture coordinates
  uint relief_slot;  // for the normals, where the game has no normal map: the one the pack has, 0 for none
  uint figure;  // 1: a character or loose thing, lit by the game's lamps and not by its baked light, see Lifted
  uint far_sky;  // 1: a part of the sky
  float4 lamp_colors[3], to_lamps[3], lamp_ambient;
  float4 glow_tint;  // the colour of the lamp's light; w: how white its middle is, below 0 for a small bulb, bright all over
};
// Direct3D 9 rules: zero times anything is zero. It is, since nothing here is without end or no number: the translator
// bounds what divisions, roots and logarithms give, put_floats the constants. Asking each time costs five times as much.
float4 Mul(float4 a, float4 b) { return a * b; }
float4 Max(float4 a, float4 b) { return a >= b ? a : b; }
float4 Min(float4 a, float4 b) { return a < b ? a : b; }
struct V {
  float4 position : SV_Position;
  float4 values[16] : TEXCOORD0;
  float3 eye : EYE;  // view space position
  float3 normal : NORMAL;
  float4 tangent : TANGENT;
  float3 old : OLD;  // where it was in the frame before, in the view space of that
  float3 baked : BAKED;  // what of its colour is left out, see Vertex
};
)";

constexpr char kVertexShader[] = R"(
cbuffer Floats : register(b1) { float4 C[256]; };
ByteAddressBuffer vertices : register(t0), old_skinned : register(t1);
uint Swap(uint v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
// The GPU doesn't check a root buffer's size: a read past it hangs the GPU.
uint Stored(uint stream, int offset) {
  uint at = stream_base[stream] + offset;
  return at < vertex_bytes && at + 4 <= vertex_bytes ? Swap(vertices.Load(at)) : 0;
}
float3 Color(uint word) { return (word >> uint3(16, 8, 0) & 255) / 255.0; }
// The level's colours are its light. Those of things are paint, half grey for none: where they are grey
// the darkness is shade, which is left out; colour stays.
float3 Kept(float3 color) {
  const float most = max(max(color.r, color.g), max(color.b, 1e-3)), least = min(color.r, min(color.g, color.b));
  return moving ? lerp(1, saturate(color * 2), saturate(3 * (most - least) / most)) : 1;
}
uint Vertex(uint stream, int offset) {
  const uint word = Stored(stream, offset);
  if (baked_offset < 0 || stream != baked_stream || offset % int(baked_stride) != baked_offset) return word;
  const uint3 tint = 255 * Kept(Color(word));
  return word & 0xFF000000 | tint.r << 16 | tint.g << 8 | tint.b;
}
float Highlight(int layer, float exponent, float cosine) { return exp2(exponent); }
#include "shader"
V main(uint index : SV_VertexID) {
  V v;
  float4 input[16] = (float4[16])0;
  input[0].x = index;
  Shader(input, v.values, v.position);
  v.eye = float3(v.position.xy / projection, -v.position.w);
  v.normal = v.tangent = 0;
  v.baked = 1;
  [branch] if (baked_offset >= 0) {
    const float3 color = Color(Stored(baked_stream, index * baked_stride + baked_offset));
    v.baked = color / max(Kept(color), 0.01);
  }
  v.old = mul(float4(v.eye, 1), old_from_view).xyz;
  [branch] if (old_at >= 0 && index < vertex_count) {  // no ?:, which reads either way: see Vertex
    v.old = asfloat(old_skinned.Load3(min(uint(old_at) + index * 12, old_bytes - 12)));
  }
  if (kind == 4) v.position = mul(v.position, eye_from_clip);
  if (v.position.w != 1) v.position.xy += jitter * v.position.w;  // not what covers the picture
  if (normal_offset >= 0) {
    const int at = index * vertex_stride;
    const int normal = int(Vertex(0, at + normal_offset));  // three signed 10-bit numbers
    v.normal = mul(float4(int3(normal << 22, normal << 12, normal << 2) >> 22, 0), view_from_model).xyz;
    if (tangent_offset < 0) return v;
    float4 tangent;
    for (int i = 0; i < 4; ++i) tangent[i] = asfloat(Vertex(0, at + tangent_offset + 4 * i));
    v.tangent = float4(mul(float4(tangent.xyz, 0), view_from_model).xyz, tangent.w);
  }
  return v;
}
RWByteAddressBuffer skinned : register(u0);
[numthreads(64, 1, 1)]
void Skin(uint3 id : SV_DispatchThreadID) {
  if (id.x >= vertex_count) return;
  float4 input[16] = (float4[16])0, values[16], position;
  input[0].x = id.x;
  Shader(input, values, position);
  // Without a number for x a triangle is left out: anything else that is none is not allowed in the ray tracing scene.
  const uint3 at = asuint(mul(position, eye_from_clip).xyz);
  skinned.Store3(skinned_at + id.x * 12, any((at & 0x7F800000) == 0x7F800000) ? 0x7FC00000 : at);
}
)";

constexpr char kPixelShader[] = R"(
cbuffer Floats : register(b2) { float4 C[256]; };
Texture2D heap[4096] : register(t0, space1);
SamplerState samplers[9] : register(s0);
static float3 to_eye, sunward;  // in tangent space
static float2 shifts[2];
static bool shifted[2] = {false, false};

// Where the line of sight meets the relief, whose highest parts lie in the surface.
float2 Parallax(int layer, float2 uv, float2 dx, float2 dy) {
  Texture2D maps = heap[layers[layer].slot];
  float2 across = -to_eye.xy / max(to_eye.z, 0.3) * layers[layer].relief;
  // How many pixels it can shift the picture, at most. Not the eye can see half a one, nor a step below that.
  float finest = max(min(length(dx), length(dy)), 1e-9), pixels = length(across) / finest;
  if (pixels < 0.5) return 0;
  int steps = (int)min(ceil(pixels * 2), lerp(32, 12, saturate(to_eye.z)));
  float wide, high;
  maps.GetDimensions(wide, high);
  float level = max(log2(finest * max(wide, high)), 0);
  float before = 0;
  for (int i = 1; i <= steps; ++i) {
    float ray = (float)i / steps;
    float below = 1 - maps.SampleLevel(samplers[0], uv + across * ray, level).r - ray;
    if (below <= 0) return across * (ray - (below < 0 ? below / (below - before) : 0) / steps);
    before = below;
  }
  return across;
}
// How much of the sun gets past the relief to where the line of sight meets it.
float PastRelief(int layer, float2 uv, float2 dx, float2 dy) {
  if (sunward.z <= 0) return 1;  // the surface is turned away
  Texture2D maps = heap[layers[layer].slot];
  const float2 across = sunward.xy / max(sunward.z, 0.2) * layers[layer].relief;
  const float finest = max(min(length(dx), length(dy)), 1e-9), pixels = length(across) / finest;
  if (pixels < 1) return 1;
  float wide, high;
  maps.GetDimensions(wide, high);
  // Close up the heights are blocks many pixels wide, whose edges would throw a comb of shadows.
  const float near = 1 - smoothstep(1, 2.5, 1 / max(min(length(float2(dx.x, dy.x)) * wide, length(float2(dx.y, dy.y)) * high), 1e-9));
  if (near <= 0) return 1;
  const float level = max(log2(finest * max(wide, high)), 0), from = maps.SampleLevel(samplers[0], uv, level).r;
  const int steps = (int)clamp(ceil(pixels), 4, 16);
  float over = 0;
  for (int i = 1; i <= steps; ++i) {
    const float up = (1 - from) * i / steps;
    // The nearer what is in the way, the sharper its edge.
    over = max(over, (maps.SampleLevel(samplers[0], uv + across * up, level).r - from - up) / max(up, 0.05));
  }
  return 1 - saturate(over * 3) * saturate(pixels - 1) * near;
}
float3 Shown(float3 light) { return pow(max(light, 0), 1 / 2.2); }
static float2 layer_uv[2];
static float3 shade = 1;  // our light; ShadeBeforeFog multiplies it in
static float3 unsunned = 0, sunned = 0;  // the traced light without the sun's, and that; linear
static float past[2] = {1, 1};
// The game's own light, which the shaders' constants are multiplied by: its lamps, 0 where the light is
// traced, the sun's highlight, and what the sun adds to the relief of a baked surface before its colour.
// mapped: the normal it would light, view space; see UseTracedLight.
static float lamp = 1, gloss = 1, relief = 1;
static float3 mapped = 0;
static float4 sheen = 1;  // the light of the other two highlights, once it is traced
float4 Sheen(float4 highlight) { return lamp ? highlight : sheen; }
float4 Fill(float4 ambient) { return lamp ? ambient : 0.5 / 3; }  // which the shaders double
float4 Fetch(int sampler_index, float2 uv) {
  float2 dx = ddx(uv), dy = ddy(uv);
  // Diffuse, normal and specular of the two texture layers.
  bool first = sampler_index == 0 || sampler_index == 4 || sampler_index == 6;
  uint layer = first ? 0 : 1;
  if (first || sampler_index == 1 || sampler_index == 8 || sampler_index == 10) {
    if (!shifted[layer]) {
      shifts[layer] = layers[layer].relief.x > 0 && to_eye.z > 0 ? Parallax(layer, uv, dx, dy) : 0;
      shifted[layer] = true;
      layer_uv[layer] = uv + shifts[layer];
      if (any(sunned > 0) && layers[layer].relief.x > 0) {
        past[layer] = PastRelief(layer, layer_uv[layer], dx, dy);
        // shortcut: two layers in equal parts; how much of each one sees only the game's shader knows.
        shade = Shown(unsunned + sunned * (shifted[1 - layer] ? (past[0] + past[1]) / 2 : past[layer]));
      }
    }
    uv += shifts[layer];
  }
  uint4 which = textures[sampler_index];
  float4 t = heap[which.x].SampleGrad(samplers[which.y], uv, dx, dy);
  if (brightest > 0) t = min(t, brightest);
  if (cracks < 0 && sampler_index == 1) t.rgb /= max(shade, 0.1);  // shade is multiplied in after it: none on this
  return t;
}
float4 Second(float adds, float2 uv) {
  const float4 t = Fetch(2, uv);
  return adds > 0.5 ? float4(t.rgb / max(shade, 0.02), t.a) : t;
}
// A highlight of the game is cosine ^ n, exp2(exponent). Where the roughness map is rougher than its
// average it gets wider and dimmer, where it is smoother only narrower: the game's specular map has
// the brightness already.
float Highlight(int layer, float exponent, float cosine) {
  if (!layers[layer].slot) return exp2(exponent);
  float roughness = heap[layers[layer].slot].SampleLevel(samplers[0], layer_uv[layer], 0).g;
  float k = clamp(pow(layers[layer].roughness / max(roughness, 0.05), 2), 0.25, 4);
  // Normals a little longer than 1 give a cosine above 1, which must not grow into sparks.
  return exp2(min(exponent, 0) * k) * min(k, 1);
}
static bool shaded = false;
// The game mixes its light with the colours as they are shown.
float Weight(float3 light) { return dot(light, float3(0.2126, 0.7152, 0.0722)); }
static float4 around = 0;  // what is mirrored here, linear; alpha 0: nothing was traced
static float mirror = 0;
static float2 paint_uv;  // of the first texture
static float reached = 1;  // the share of the open sky's and half the sun's light that gets here, as shown
// The game's metals and gems are lit by a small picture of a shiny ball, looked up by the normal and
// multiplied in; its average is the metal's colour. What is really around takes the picture's place. One
// without contrast is a soft sheen and stays. So do those that are added, as glints of eyes and the gloss of
// skin: as bright as the light that gets there, not darker by the shade once more.
float4 Mirror(float multiplied, float2 uv) {
  const float4 painted = Fetch(3, uv);
  const float3 added = painted.rgb * reached / max(shade, 0.1);
  if (multiplied < 0.5 && (shiny == 1 || shiny == 3)) {
    // The clear coat mirrors as water does. The glints of eyes and the opal of crystals stay; the sky painted on a
    // figure's shield would hide its colour.
    mirror = 1;
    const float3 across = float3(uv - 0.5, 0) * 2;  // the picture shows the half of the ball that faces the camera
    const float back = pow(1 - sqrt(saturate(1 - dot(across, across))), 5);
    const float wet = shiny == 1 ? 0.03 + 0.97 * back : 0.1 + 0.9 * back;  // an eye, or a gem
    // Light adds up before it is shown: on a bright surface a reflection is seen less.
    const float3 under = pow(saturate(Fetch(0, paint_uv).rgb * 2 * shade), 2.2);
    const float3 coat = Shown(under + around.rgb * min(wet, 0.5)) - Shown(under);
    return float4((shiny == 3 && figure ? added * (1 - around.a) : added) + coat * around.a / max(shade, 0.1), painted.a);
  }
  if (multiplied < 0.5 && shiny != 2 && shiny != 4) return float4(added, painted.a);
  // On a figure the rest are the sheen of skin, bone and cloth: Voodood's yellow scales, taken for metal, were as green
  // as the deck below.
  if (figure && !shiny) return painted;
  float3 sum = 0;
  float low = 1, high = 1e-3;
  for (int i = 0; i < 16; ++i) {
    const float r = sqrt((i + 0.5) / 16) * 0.45, angle = i * 2.39996;
    const float3 there = heap[textures[3].x].SampleLevel(samplers[textures[3].y], 0.5 + r * float2(cos(angle), sin(angle)), 0).rgb;
    sum += there / 16;
    low = min(low, Weight(there));
    high = max(high, Weight(there));
  }
  const float3 paint = multiplied < 0.5 ? 1 : Fetch(0, paint_uv).rgb * 2;
  if (shiny == 4) {
    // Skin has no colour of its own to mirror in, only a thin wet coat. Of the ball's light half is its average.
    mirror = 1;
    const float3 across = float3(uv - 0.5, 0) * 2;
    const float back = pow(1 - sqrt(saturate(1 - dot(across, across))), 5);
    const float3 under = pow(saturate(Fetch(0, paint_uv).rgb * 2 * shade), 2.2);
    const float3 coat = Shown(under + around.rgb * min(0.03 + 0.5 * back, 0.2)) - Shown(under);
    return float4((multiplied < 0.5 ? added * 0.5 : lerp(painted.rgb, sum, 0.5)) + coat * around.a / max(paint * shade, 0.1), painted.a);
  }
  // Half its colour is in its ball, half in the paint: both in full, blue on blue is a glaring blue found nowhere else.
  if (shiny == 2) sum = lerp(sum, max(sum.r, max(sum.g, sum.b)), 0.5);
  // One that is added takes the paint's colour, as metal does: the sky in Trigger Happy's gold is golden.
  if (shiny == 2 && multiplied < 0.5) {
    const float3 own = Fetch(0, paint_uv).rgb;
    sum *= lerp(1, own / max(max(own.r, max(own.g, own.b)), 0.02), 0.8);
  }
  // Bare metal throws back a good part of what comes, however dark it is painted. By its strongest colour: blue armour
  // is not dark, only blue.
  const float3 thrown = paint * sum * 1.3;
  if (shiny == 2) sum *= clamp(0.5 / max(max(thrown.r, max(thrown.g, thrown.b)), 0.05), 1, 2.5);
  // Not the bones between a figure's armour, where its map tells them apart.
  mirror = shiny == 2 ? (water == 3 ? heap[layers[0].slot].SampleLevel(samplers[0], layer_uv[0], 0).b : 1) : smoothstep(0.55, 0.48, low / high);  // metals and gems have up to 0.47, the sheen of wood 0.59
  // Matched by eye with the brightness of the game's; shade is multiplied in after it.
  float3 thrown_back = sum * 1.3 * Shown(around.rgb) / max(shade, 0.1);
  // A figure's metal is brushed, not polished: most of what it throws back comes from all around, which is the light
  // that gets there, on the game's own ball. By what one ray meets alone, a pale shell over a dark deck is black.
  if (shiny == 2 && figure) thrown_back = lerp(thrown_back, multiplied < 0.5 ? sum * 1.3 : max(painted.rgb * 1.2, sum * 0.35), 0.45);
  return lerp(multiplied < 0.5 ? float4(added, painted.a) : painted, float4(thrown_back, painted.a), mirror * around.a);
}
#include "shader"
// A footprint. The game lays a flat brown picture of one over the ground; this keeps its earth and
// presses its shape into the ground: its alpha channel, the deeper the denser, shades both.
float4 Stamp(float4 color, float2 uv, float3 n, float3 t, float3 b, float3 around, float sun_seen) {
  static const float kDepth = 0.05;  // of the picture's width
  static const float kStep = 1.5 / 128;
  Texture2D picture = heap[textures[0].x];
  SamplerState by = samplers[textures[0].y];
  const float deep = picture.Sample(by, uv).a, age = saturate(color.a / max(deep, 0.01));
  const float2 slope = float2(picture.Sample(by, uv + float2(kStep, 0)).a - picture.Sample(by, uv - float2(kStep, 0)).a,
                              picture.Sample(by, uv + float2(0, kStep)).a - picture.Sample(by, uv - float2(0, kStep)).a) *
                       (kDepth / (2 * kStep));
  const float3 inside = normalize(n + t * slope.x + b * slope.y), direct = sun_light.rgb * sun_seen;
  const float lit = Shown(Weight(around + direct * saturate(dot(inside, to_sun.xyz))) /
                          max(Weight(around + direct * saturate(dot(n, to_sun.xyz))), 1e-4)).x * (1 - 0.15 * deep);
  const float shade = saturate(1 - lit) * age, shine = saturate(lit - 1) * 0.5 * age, dirt = color.a;
  // The dirt, then black or light over it.
  const float over = max(shade, shine), alpha = 1 - (1 - dirt) * (1 - over);
  return float4((color.rgb * dirt * (1 - over) + (shine > shade ? color.rgb * 2 : 0) * over) / max(alpha, 1e-4), alpha);
}
// A puddle: water stands on the ground, highest where its picture is densest. mapped by kind 3 for the rays too.
float3 PuddleNormal(float2 uv, float3 n, float3 t, float3 b) {
  static const float kStep = 2.0 / 256, kHigh = 0.012;  // of the picture's width
  Texture2D picture = heap[textures[0].x];
  SamplerState by = samplers[textures[0].y];
  const float2 slope = float2(picture.Sample(by, uv + float2(kStep, 0)).a - picture.Sample(by, uv - float2(kStep, 0)).a,
                              picture.Sample(by, uv + float2(0, kStep)).a - picture.Sample(by, uv - float2(0, kStep)).a) *
                       (kHigh / (2 * kStep));
  return normalize(n - t * slope.x - b * slope.y);
}
// Wet ground is darker, and the water over it mirrors. color: the game's blue paint, lit.
float4 Puddle(float4 color, float2 uv, float3 surface, float3 e, float seen) {
  const float deep = heap[textures[0].x].Sample(samplers[textures[0].y], uv).a, age = saturate(color.a / max(deep, 0.01));
  const float cover = smoothstep(0.1, 0.22, deep) * age;
  const float mirrored = around.a * (0.1 + 0.9 * pow(1 - saturate(dot(surface, e)), 5));
  // The sun's own picture: the rays leave it out.
  const float glint = pow(saturate(dot(surface, normalize(e + to_sun.xyz))), 800) * seen;
  const float body = 0.35 * color.a / max(age, 0.01), dark = 0.35;
  const float3 light = color.rgb * body * (1 - mirrored) + Shown(around.rgb) * mirrored + Shown(sun_light.rgb) * glint;
  const float alpha = 1 - (1 - body) * (1 - dark) * (1 - mirrored);
  return float4(light / alpha, alpha * cover);
}
// The brightness of the paint as a height.
float Painted(V v, float2 step, float level) {
  return dot(heap[textures[0].x].SampleLevel(samplers[textures[0].y], v.values[0].xy + shifts[0] + step, level).rgb, float3(0.3, 0.6, 0.1));
}
// The normal of the surface with that relief, after Mikkelsen's "Bump Mapping Unparametrized Surfaces on the GPU".
float3 PaintedNormal(V v, float3 n) {
  const float2 unmoved = v.values[0].xy, dx = ddx(unmoved), dy = ddy(unmoved), uv = unmoved + shifts[0];
  const float3 px = ddx(v.eye), py = ddy(v.eye), r1 = cross(py, n), r2 = cross(n, px);
  const float on_paint = abs(dx.x * dy.y - dx.y * dy.x), whole = dot(px, r1);
  if (on_paint < 1e-14 || abs(whole) < 1e-14) return n;
  float wide, high;
  heap[textures[0].x].GetDimensions(wide, high);
  // Over two pixels or two texels of the original, whichever is more: single texels are only grain.
  if (relief_slot) {
    const float4 map = heap[relief_slot].Sample(samplers[textures[0].y], uv) * 2 - 1;  // alpha: x, right; green: y, up the picture
    const float2 slope = float2(-map.a, map.g) / sqrt(max(1 - dot(map.ag, map.ag), 0.04)) * sqrt(abs(whole) / on_paint);
    return normalize(abs(whole) * n - sign(whole) * (r1 * dot(slope, dx) + r2 * dot(slope, dy)));
  }
  const float finest = max(min(length(dx), length(dy)) * max(wide, high), 1e-6), apart = max(1, 2 / (finest * 512 / max(wide, high)));
  const float level = max(log2(finest * apart), 0), deep = painted_relief * sqrt(abs(whole) / on_paint);
  const float x = Painted(v, dx * apart, level) - Painted(v, -dx * apart, level), y = Painted(v, dy * apart, level) - Painted(v, -dy * apart, level);
  return normalize(abs(whole) * n - sign(whole) * deep / (2 * apart) * (r1 * x + r2 * y));
}
// How far behind this the solid surface is.
float Behind(V v) {
  return (far_depth - v.position.z) * -v.eye.z / max(far_depth - heap[scene_depth].Load(int3(v.position.xy, 0)).x, 1e-7) + v.eye.z;
}
// The level's light is what the game bakes, its figures have three lamps, one of them right above, which their shaders
// double. How much more of the light that gets to a figure it takes for it to look as in the game under the open sky.
float3 Lamps(float3 normal) {
  float3 lit = lamp_ambient.rgb;
  for (int i = 0; i < 3; ++i) lit += lamp_colors[i].rgb * saturate(dot(normal, to_lamps[i].xyz));
  return lit;
}
float3 Usual(float3 normal) { return max(sky_light.rgb * sky_light.a + sun_light.rgb * saturate(dot(normal, to_sun.xyz)), 1e-3); }
float3 Lifted(float3 normal) { return pow(2 * Lamps(normal), 2.2) / Usual(normal); }
// The traced light in the air at v, rgb from all around, a: how much of the sun is seen. As in AirLayer in
// shaders/native_light.hlsl.
float4 Air(V v) {
  static const float3 kCells = float3(64, 36, 32);
  const float2 inside = clamp(v.position.xy / size * kCells.xy, 0.5, kCells.xy - 0.5);
  const float layer = clamp(log(max(-v.eye.z, 0.01) / 2) / log(500) * kCells.z - 0.5, 0, kCells.z - 1);
  float4 light[2];
  for (uint i = 0; i < 2; ++i) {
    const uint slice = min(uint(layer) + i, 31);
    light[i] = heap[air_slot].SampleLevel(samplers[8], (inside + float2(slice % 8, slice / 8) * kCells.xy) / (kCells.xy * float2(8, 8)), 0);
  }
  return lerp(light[0], light[1], frac(layer));
}
#ifdef WRITES_DEPTH
float4 main(V v, out float depth : SV_Depth, out float2 motion : SV_Target1) : SV_Target {
#else
float4 main(V v, out float2 motion : SV_Target1) : SV_Target {
#endif
  // Back to where it was in the frame before, in parts of the picture.
  motion = kind == 3 && v.old.z < 0 ? (v.old.xy / -v.old.z - v.eye.xy / -v.eye.z) * projection * float2(0.5, -0.5) : 0;
  float3 n = normalize(v.normal + float3(0, 0, 1e-6));
  float3 t = v.tangent.xyz - n * dot(n, v.tangent.xyz);
  t = dot(t, t) > 1e-8 ? normalize(t) : 0;
  float3 b = cross(n, t) * (v.tangent.w < 0 ? -1 : 1), e = normalize(-v.eye);
  if (!any(t) && layers[0].relief.x > 0) {  // no tangents: the way its paint runs
    const float2 du = ddx(v.values[0].xy), dv = ddy(v.values[0].xy);
    const float3 px = ddx(v.eye), py = ddy(v.eye), r1 = cross(py, n), r2 = cross(n, px);
    const float whole = dot(px, r1) < 0 ? -1 : 1;
    t = normalize((r1 * du.x + r2 * dv.x) * whole + 1e-20);
    b = normalize((r1 * du.y + r2 * dv.y) * whole + 1e-20);
  }
  to_eye = float3(dot(e, t), dot(e, b), dot(e, n));
  sunward = float3(dot(to_sun.xyz, t), dot(to_sun.xyz, b), dot(to_sun.xyz, n));
  float4 o[16], more;
  layer_uv[0] = layer_uv[1] = 0;
  const float3 face = cross(ddy(v.eye), ddx(v.eye)) * sign(projection.y);  // toward the camera
  const float3 toward = normalize(face + float3(0, 0, 1e-12));
  float seen = 1;
  float3 light = 0;  // but the sun's
  if (traced) {
    // Traced for the solid surface: on something see-through right only close to it, as a decal or grass
    // is. A sheet of mist hangs far in front.
    const float close = kind == 8 ? 0 : scene_depth ? saturate(2 - Behind(v)) : 1;
    const float3 own = any(v.normal != 0) ? n : toward;
    // Layers of grass hide the relief of the stones under them.
    const float3 surface = lerp(own, heap[normals_slot].Load(int3(v.position.xy, 0)).xyz, layer_share < 1 ? 0 : close);
    // What hangs in the air and has a colour from the artists shows that: the fog of Arkus is dark blue, and was a white
    // hole in the rock. In our air's light, which is known in few places, sheets of mist had square blots.
    const float4 air = !scene_depth ? 0 : baked_offset < 0 ? Air(v) : float4(pow(v.baked, 2.2), 1);
    seen = lerp(air.a, heap[sun_slot].Load(int3(v.position.xy, 0)).x, close);
    const float3 lifted = figure ? Lifted(surface) : 1, sun = sun_light.rgb * lifted;
    float own_light = 1;  // what the game gives it
    light = lerp(air.rgb, heap[light_slot].Load(int3(v.position.xy, 0)).rgb, close);
    reached = saturate(Weight(Shown(light + sun_light.rgb * 0.5 * seen)) / Weight(Shown(sky_light.rgb + sun_light.rgb * 0.25)));
    // What there is above that comes from a lamp close by, and at most doubles it: gold beside a cave's lamp was white.
    if (figure) {
      const float3 usual = Usual(surface), more = max(light - usual, 0);
      own_light = Weight(usual * lifted);
      light = (light - more) * lifted + more / (1 + Weight(more) / own_light);
    }
    // Never darker than half of what the game shows, or Flynn is a shadow in his own cabin.
    if (figure) light = max(light, 0.22 * pow(2 * Lamps(surface), 2.2));
    unsunned = light;
    sunned = sun * saturate(dot(surface, to_sun.xyz)) * seen;
    shade = Shown(unsunned + sunned);
    // A sheet of haze has the colour of the light it hangs in painted on: under the title screen's blue sky its yellow
    // turned green. As kind 5.
    if (scene_depth) shade = lerp(baked_offset < 0 ? Shown((air.rgb + sun_light.rgb * 0.25 * air.a) / (sky_light.rgb + sun_light.rgb * 0.25)) : v.baked, shade, close);
    lamp = 0;
    gloss = seen / max(Weight(shade), 0.1);  // shade is multiplied in after it
    relief = seen;
    // shortcut: what all around shines back by comes from where the game has its fill lamps; trace rough
    // reflections if stone looks wrong when the camera turns.
    sheen = float4(Shown(light) / max(shade, 0.1), 0);
    around = heap[mirror_slot].Load(int3(v.position.xy, 0));
    if (figure) {  // the same for what it mirrors
      const float bright = Weight(around.rgb), more = max(bright - own_light, 0);
      around.rgb *= (bright - more + more / (1 + more / own_light)) / max(bright, 1e-3);
    }
    if (around.a > 0) {  // single rays that hit something bright sparkle along edges: no brighter than all but one near it
      float3 most = 0, second = 0;
      for (int i = 0; i < 4; ++i) {
        const float3 there = heap[mirror_slot].Load(int3(v.position.xy + (i < 2 ? 2 : -2) * float2(i % 2, 1 - i % 2), 0)).rgb;
        second = max(second, min(most, there));
        most = max(most, there);
      }
      around.rgb = min(around.rgb, second);
    }
    // Its blue is its own, with that of its vertex colours: under the light's yellow it would turn green.
    if (water == 1) shade = Weight(shade) * 2;
  }
  paint_uv = v.values[0].xy;
  Shader(v.values, o, more);
  if (projection.y < 0) mapped.y = -mapped.y;  // the portal's camera looks at its normals and lamps upside down
  if (!shaded) o[0].rgb *= shade;
  if (cracks > 0) {  // as bright as the game shows its eyes
    const float clear = 1 - Fetch(1, v.values[0].zw).a;
    if (kind == 6) return saturate(cracks * clear);
    // In the colour of the level's light, as in the game: the paint alone is far bluer. Its brightest parts keep that
    // colour instead of turning white.
    const float3 all = sun_light.rgb + 0.3 * sky_light.rgb, tint = traced ? Shown(all / max(all.g, 1e-3)) : 1;
    const float3 lit = Fetch(0, v.values[0].xy).rgb * 2 * tint;
    o[0].rgb = lerp(o[0].rgb, lit / max(max(lit.r, max(lit.g, lit.b)) / max(brightest, 1), 1), clear);
  }
  if (glow_slot || least_glow > 0) {
    // The mean of a pixel's texels, or small ones twinkle.
    const float2 dx = ddx(layer_uv[0]) / 4, dy = ddy(layer_uv[0]) / 4;
    float much = 0;
    for (int i = -1; glow_slot && i < 2; i += 2) {
      much += 0.5 - 0.25 * (heap[glow_slot].SampleLevel(samplers[textures[0].y], layer_uv[0] + dx * i + dy, 0).a +
                            heap[glow_slot].SampleLevel(samplers[textures[0].y], layer_uv[0] + dx * i - dy, 0).a);
    }
    // A figure that glows all over, as Hot Dog, keeps the shape the game's lamps give it, or its face would be flat.
    float3 shaped = figure && much <= least_glow ? saturate(Lamps(any(mapped != 0) ? normalize(mapped) : n)) : 1;
    much = max(much, least_glow);
    if (kind == 6) return saturate(much);
    // What glows does not get dark in the shade: its own colour, not washed out to white. The 0.2 of coins is only for
    // their shimmer. What is white, as an eyeball, only half: it would lose its shape. Not the part of a paint that is
    // known to glow, as Hex's eyes.
    const float core = max(glow_tint.w, 0) * pow(saturate(dot(n, e)), 2);
    // The crystals of Arkus are white paint: the colour is in their vertices.
    const float3 hue = baked_offset < 0 || figure || least_glow <= 0 || least_glow >= 1 ? 1 : v.baked / max(max(v.baked.r, max(v.baked.g, v.baked.b)), 1e-3);
    const float3 lit = Fetch(0, v.values[0].xy).rgb * 2 * lerp(glow_tint.rgb, 1, core) * hue;
    const float most = max(lit.r, max(lit.g, lit.b)), pale = much > least_glow || core > 0 ? 0 : min(lit.r, min(lit.g, lit.b)) / max(most, 1e-3);
    // A lamp does not light itself: gold ones were white in their own light. Darker toward its rim, or it would be flat.
    const bool lamp_itself = least_glow >= 1 && !figure;
    if (lamp_itself) shaped = glow_tint.w < 0 ? 1.8 : lerp(0.3 + 0.6 * saturate(dot(n, e)), 2.4, core);
    o[0].rgb = max(lamp_itself ? 0 : o[0].rgb, lit / max(most / max(brightest, 1), 1) * saturate(2.3 * much) * smoothstep(0.2, 0.3, much) * (1 - 0.5 * pale * pale) * shaped);
  }
#ifdef WRITES_DEPTH
  depth = more.x;
#endif
  clip(o[0].a - alpha_cut);
  // Not through itself, its far side through its near one: where that is seen the normal's alpha is 1.25 and more.
  if (kind == 9 && fmod(heap[normals_slot].Load(int3(v.position.xy, 0)).a, 2) > 1.1) discard;
  if (kind == 3) {
    // A figure's glass, as Chill's shield: the light is kept for one surface a pixel, and that must be the floor behind
    // it, or her shadow ends at its rim.
    if (figure && shiny == 3) clip(o[0].a - 0.5);
    float3 normal = any(mapped != 0) ? normalize(mapped) : any(v.normal != 0) ? n : toward;
    if (painted_relief > 0 && !any(mapped != 0) && any(v.normal != 0)) normal = PaintedNormal(v, n);
    if (water == 2) normal = PuddleNormal(v.values[0].xy, normal, t, b);
    normal -= min(2 * dot(normal, toward), 0) * toward;  // the side that is seen
    return float4(normalize(normal), (moving == 2 ? 1.25 : moving ? 1 : 0.25) + (water == 3 || shiny == 2 ? 4 : water == 4 ? 10 : water == 5 ? 18 : water || mirror > 0 ? 2 : 0));
  }
  if (view == 4) {
    clip(traced && !scene_depth ? 1 : -1);  // sheets of mist would hide what is behind them
    return float4(shade, 1);
  }
  if (view == 11) {
    clip(traced && !scene_depth ? 1 : -1);
    return float4(Shown(4 * heap[light_slot].Load(int3(v.position.xy, 0)).rgb), 1);  // as it is, it is too dim to judge
  }
  if (view == 6) return float4(Fetch(0, v.values[0].xy).rgb, o[0].a);
  if (view > 4) return float4(heap[sun_slot].Load(int3(v.position.xy, 0)).rg, 0, 1);
  if (view) {
    clip(layers[0].slot || traced ? 1 : -1);  // not effects and sheens over what is shown
    float3 maps = layers[0].slot ? heap[layers[0].slot].SampleLevel(samplers[0], layer_uv[0], 0).rgb : 0;
    return float4(maps[view - 1].xxx, 1);
  }
  if (kind == 7) return Puddle(o[0], v.values[0].xy, PuddleNormal(v.values[0].xy, n, t, b), e, seen);
  if (kind == 1) return Stamp(o[0], v.values[0].xy, n, t, b, light, seen);
  if (kind == 2) {
    // The game fades leaves away for half their life, like ghosts. Whole until shortly before the end.
    const float whole = heap[textures[0].x].Sample(samplers[textures[0].y], v.values[0].xy).a;
    o[0].a = whole * saturate(3 * o[0].a / max(whole, 0.01));
    // The game gives them no light: the ground's, near it, else the air's. They are painted as if in the sun.
    const float4 ground = float4(heap[light_slot].Load(int3(v.position.xy, 0)).rgb, heap[sun_slot].Load(int3(v.position.xy, 0)).x);
    const float4 there = lerp(Air(v), ground, saturate(2 - Behind(v)));
    o[0].rgb *= Shown((there.rgb + sun_light.rgb * there.a) / (there.rgb + sun_light.rgb));
  }
  if (kind == 5) {  // painted as under the open sky, from where a quarter of the sun's light goes each way
    const float4 there = Air(v);
    // Never brighter than painted: Eye Brawl's violet mist, in the light of its own sparks, was white.
    o[0].rgb *= saturate(Shown((there.rgb + sun_light.rgb * 0.25 * there.a) / (sky_light.rgb + sun_light.rgb * 0.25)));
  }
  if ((water == 1 || water == 4) && around.a > 0) {
    const float3 surface = any(mapped != 0) ? normalize(mapped) : n;
    // Shallow water over dark ground is seen by little else than what it mirrors.
    const float least = water == 4 ? 0.2 : 0.02;
    const float mirrored = (least + (1 - least) * pow(1 - saturate(dot(surface, e)), 5)) * (water == 4 ? smoothstep(0.1, 0.25, o[0].a) : 1);
    const float alpha = 1 - (1 - saturate(o[0].a)) * (1 - mirrored);
    o[0] = float4((o[0].rgb * saturate(o[0].a) * (1 - mirrored) + Shown(around.rgb) * mirrored) / alpha, alpha);
  }
  if (water == 5) {
    around = heap[mirror_slot].Load(int3(v.position.xy, 0));
    const float mirrored = 0.55 * around.a * smoothstep(0.05, 0.4, o[0].a), alpha = 1 - (1 - saturate(o[0].a)) * (1 - mirrored);
    o[0] = float4((o[0].rgb * saturate(o[0].a) + Shown(around.rgb) * mirrored) / max(alpha, 1e-3), alpha);
  }
  if (water == 3 && shiny != 2 && around.a > 0) {  // its map says how rough it is and how much of it is metal
    const float4 maps = heap[layers[0].slot].SampleLevel(samplers[0], layer_uv[0], 0);
    const float3 surface = any(mapped != 0) ? normalize(mapped) : n;
    const float mirrored = maps.b * saturate(1.6 - 1.2 * maps.g) * (0.1 + 0.6 * pow(1 - saturate(dot(surface, e)), 5)) * around.a;
    o[0].rgb = Shown(pow(max(o[0].rgb, 0), 2.2) * (1 - mirrored) + around.rgb * mirrored);
  }
  if (shiny == 2 && mirror > 0 && around.a > 0) {
    // Bare metal: the sun's own picture, which the rays leave out, in the metal's colour, and at a slant it mirrors all
    // that comes, whatever its colour.
    const float3 surface = normalize(heap[normals_slot].Load(int3(v.position.xy, 0)).xyz), halfway = normalize(e + to_sun.xyz);
    const float rough = layers[0].slot ? heap[layers[0].slot].SampleLevel(samplers[0], layer_uv[0], 0).g : 0.35;
    // GGX, of alpha squared. Armour is polished: a small bright glint on a wide sheen, where a deck has only its own.
    const float across = saturate(dot(surface, halfway));
    const float2 wide = figure ? float2(max(pow(0.55 * rough, 4), 2e-3), 0.18) : max(pow(rough, 4), 2e-3);
    const float2 lobes = wide / (3.14159 * pow(across * across * (wide - 1) + 1, 2));
    // A flat plate is all glint at once: a jump pad's blue turned white. bend: the radius of what is round.
    const float bend = length(fwidth(v.eye)) / max(length(fwidth(n)), 1e-6);
    const float2 glint = min(lobes * (figure ? float2(0.15, 0.25) : float2(0.25, 0)), 8) / (1 + bend * bend / 10);
    const float3 paint = pow(saturate(Fetch(0, paint_uv).rgb * 2), 2.2);
    const float3 own = max(paint, 0.04) * clamp(0.5 / max(max(paint.r, max(paint.g, paint.b)), 0.04), 1, 4);
    // Painted armour is steel under lacquer, which mirrors without the paint's colour: blue paint alone swallows the
    // light of wood and grass. The more, the stronger the colour; none on bare steel.
    const float most = max(paint.r, max(paint.g, paint.b));
    const float coat = figure ? 1 - min(paint.r, min(paint.g, paint.b)) / max(most, 0.02) : 0;
    const float slant = pow(1 - saturate(dot(surface, e)), 5);
    const float3 mirrored = around.rgb * lerp(slant, 1, 0.12 * coat) + own * Weight(around.rgb) * 0.6 * coat;
    o[0].rgb = Shown(pow(max(o[0].rgb, 0), 2.2) + ((own * (glint.x + glint.y) + coat * glint.x) * sunned + mirrored) * mirror);
  }
  // The sky's paint ends at white. Where it is brightest the sun stands behind it.
  if (kind != 4 && far_sky && brightest > 1) o[0].rgb *= 1 + 0.7 * pow(smoothstep(0.7, 1, Weight(saturate(o[0].rgb))), 2);
  if (layer_share < 1) o[0].a = 1 - pow(saturate(1 - o[0].a), layer_share);
  if (brightest > 0) o[0] = float4(clamp(o[0].rgb, 0, brightest), saturate(o[0].a));
  return o[0];
}
)";

// The finished picture into the window, through the display's gamma ramp.
constexpr char kShowShader[] = R"(
Texture2D heap[4096] : register(t0, space1);
SamplerState samplers[9] : register(s0);
float4 Corner(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1); }
float4 Show(float4 at : SV_Position) : SV_Target {
  float3 color = heap[textures[0].x].Load(int3(at.xy, 0)).rgb;
  if (view > 6) {  // one of the scene's pictures, which may be smaller
    float wide, high;
    heap[textures[2].x].GetDimensions(wide, high);
    const float4 there = heap[textures[2].x].Load(int3(at.xy * projection * float2(wide, high), 0));
    if (view == 7) return float4(any(there.xyz != 0) ? there.xyz * 0.5 + 0.5 : 0, 1);
    if (view == 8) return float4(there.xxx, 1);
    if (view == 9) return float4(pow(saturate(there.rgb), 1 / 2.2), 1);
    return float4(saturate(0.5 + there.xy * 20), 0.5, 1);
  }
  if (view) return float4(color, 1);
  if (brightest > 0) {  // between the steps of the ramp, and on above it
    const float3 at255 = saturate(color) * 255;
    for (int k = 0; k < 3; ++k) {
      color[k] = lerp(heap[textures[1].x].Load(int3(at255[k], 0, 0))[k],
                      heap[textures[1].x].Load(int3(min(at255[k] + 1, 255), 0, 0))[k], frac(at255[k])) + max(color[k] - 1, 0);
    }
    return float4(color, 1);
  }
  for (int i = 0; i < 3; ++i) color[i] = heap[textures[1].x].Load(int3(round(color[i] * 255), 0, 0))[i];
  return float4(color, 1);
}

// In another size.
float4 Stretch(float4 at : SV_Position) : SV_Target { return heap[textures[0].x].SampleLevel(samplers[8], at.xy * projection, 0); }
// The motion of what is endlessly far, as in kPixelShader. to_sun.xy: the scale of the scene's projection.
float2 Far(float4 at : SV_Position) : SV_Target {
  const float2 there = (at.xy * projection * 2 - 1) * float2(1, -1);
  const float3 old = mul(float4(there / to_sun.xy, -1, 0), old_from_view).xyz;
  return old.z < 0 ? (old.xy / -old.z * to_sun.xy - there) * float2(0.5, -0.5) : 0;
}

// Smooths the stairs of slanted edges, as FXAA by Timothy Lottes does: along the edge it looks for the ends of the
// step the pixel is on, and takes as much of the other side as the straight line between them would cover.
float Bright(float2 at) {
  return dot(heap[textures[0].x].SampleLevel(samplers[8], at * projection, 0).rgb, float3(0.299, 0.587, 0.114));
}
float4 Smooth(float4 at : SV_Position) : SV_Target {
  const float4 color = heap[textures[0].x].Load(int3(at.xy, 0));
  const float2 p = at.xy, x = float2(1, 0), y = float2(0, 1);
  const float m = dot(color.rgb, float3(0.299, 0.587, 0.114));
  const float n = Bright(p - y), s = Bright(p + y), w = Bright(p - x), e = Bright(p + x);
  const float high = max(m, max(max(n, s), max(w, e))), contrast = high - min(m, min(min(n, s), min(w, e)));
  if (contrast < max(0.03, high * 0.1)) return color;
  const float nw = Bright(p - x - y), ne = Bright(p + x - y), sw = Bright(p - x + y), se = Bright(p + x + y);
  const bool level = abs(nw + sw - 2 * w) + 2 * abs(n + s - 2 * m) + abs(ne + se - 2 * e) >=
                     abs(nw + ne - 2 * n) + 2 * abs(w + e - 2 * m) + abs(sw + se - 2 * s);
  const float before = level ? n : w, after = level ? s : e;
  const float2 across = (level ? y : x) * (abs(before - m) >= abs(after - m) ? -1 : 1), along = level ? x : y;
  const float other = abs(before - m) >= abs(after - m) ? before : after;
  const float middle = (m + other) / 2, enough = abs(other - m) / 4;
  static const float kSteps[10] = {1, 2, 3, 4.5, 6.5, 8.5, 10.5, 12.5, 16.5, 24.5};
  float ends[2], off[2];
  for (int side = 0; side < 2; ++side) {
    for (int i = 0; i < 10; ++i) {  // halfway between two pixels: both sides at once
      ends[side] = kSteps[i];
      off[side] = Bright(p + across * 0.5 + along * kSteps[i] * (side ? 1 : -1)) - middle;
      if (abs(off[side]) >= enough) break;
    }
  }
  const int nearer = ends[1] < ends[0];
  if ((off[nearer] < 0) == (m < middle)) return color;  // the step goes the other way there
  const float part = 0.5 - ends[nearer] / (ends[0] + ends[1]);
  return float4(heap[textures[0].x].SampleLevel(samplers[8], (p + across * part) * projection, 0).rgb, color.a);
}
)";

// For Constants. What is laid over the picture is no brighter than white itself, as in the game.
constexpr float kBrightest = 8;
float Brightest(const CapturedDraw& draw) {
  if (!paint_hdr) return 0;
  return (draw.blend_control & 0x1FFF1FFF) == 0x00010001 ? kBrightest : 1;
}

// Whether that draw paints every pixel of a picture anew.
bool Covers(const CapturedDraw& pass, UINT width, UINT height) {
  constexpr size_t kStride = 20;  // three floats, two texture coordinates
  if (pass.primitive_type != 6 || pass.vertex_count != 4 || pass.first_index || pass.vertex_data.size() != 4 * kStride ||
      (pass.blend_control & 0x1FFF1FFF) != 0x00010001 || (pass.color_mask & 15) != 15 || (pass.depth_control & 2) ||
      (pass.color_control & 8)) {
    return false;
  }
  float most[2] = {};
  for (int i = 0; i < 4; ++i) {
    float at[2];
    for (int k = 0; k < 2; ++k) {
      uint32_t word;
      std::memcpy(&word, &pass.vertex_data[i * kStride + k * 4], 4);
      word = _byteswap_ulong(word);
      std::memcpy(&at[k], &word, 4);
      // The corners of a strip, in the order the game always has them.
      if (at[k] != 0 && (i == 2 || (k ? i == 3 : i == 0))) return false;
      most[k] = std::max(most[k], at[k]);
    }
    if ((i == 1 && at[1] != most[1]) || (i == 3 && at[0] != most[0])) return false;
  }
  // The game's own sizes.
  const float whole[2] = {width == kWidth / 2 ? 632.0f : 1264.0f, height == kHeight / 2 ? 352.0f : 704.0f};
  return (most[0] == whole[0] && most[1] == whole[1]) || (most[0] == 1920 && most[1] == 1080);
}

// Whether it lies in a corner of the picture and ends at two of its sides: the game darkens the corners that way, among
// the draws of the interface.
bool Corner(const CapturedDraw& pass) {
  if (pass.primitive_type != 6 || pass.vertex_count != 4 || pass.vertex_data.size() != 4 * 20 || pass.constants.size() < 16) return false;
  auto number = [](const void* from) {
    uint32_t word;
    std::memcpy(&word, from, 4);
    return std::bit_cast<float>(_byteswap_ulong(word));
  };
  float least[2] = {9, 9}, most[2] = {-9, -9};
  for (int i = 0; i < 4; ++i) {
    float at[4];
    for (int k = 0; k < 4; ++k) {
      at[k] = number(&pass.constants[12 + k]);
      for (int j = 0; j < 3; ++j) at[k] += number(&pass.vertex_data[i * 20 + j * 4]) * number(&pass.constants[j * 4 + k]);
    }
    for (int k = 0; k < 2; ++k) {
      least[k] = std::min(least[k], at[k] / at[3]);
      most[k] = std::max(most[k], at[k] / at[3]);
    }
  }
  auto ends = [&](int k) { return (std::fabs(least[k] + 1) < 0.01f) != (std::fabs(most[k] - 1) < 0.01f); };
  return ends(0) && ends(1);
}

// Whether its vertices have colours above half grey, which is none, and no darker ones: they add light, as on the
// arrows that show the way, and are no baked shade.
bool BrightColors(const CapturedDraw& draw) {
  for (const auto& element : draw.format.elements) {
    if (element.usage != 4 || element.type != 5) continue;
    const size_t offset = draw.format.Offset(element, draw.vertex_count), stride = draw.format.Stride(element);
    uint8_t most = 0;
    for (size_t i = 0; i < draw.vertex_count; ++i) {
      const size_t at = offset + i * stride;
      if (at + 4 > draw.vertex_data.size()) return false;
      for (int k = 1; k < 4; ++k) {
        if (draw.vertex_data[at + k] < 126) return false;
        most = std::max(most, draw.vertex_data[at + k]);
      }
    }
    return most > 160;
  }
  return false;
}

// Whether its artists gave it no light: the pirate ship in 008 has 121 to 143 all over, 128 changes nothing.
bool Unlit(const CapturedDraw& draw) {
  for (const auto& element : draw.format.elements) {
    if (element.usage != 4 || element.type != 5) continue;
    const size_t offset = draw.format.Offset(element, draw.vertex_count), stride = draw.format.Stride(element);
    for (size_t i = 0; i < draw.vertex_count; ++i) {
      const size_t at = offset + i * stride;
      if (at + 4 > draw.vertex_data.size()) return false;
      for (int k = 1; k < 4; ++k) if (draw.vertex_data[at + k] < 110 || draw.vertex_data[at + k] > 150) return false;
    }
    return draw.vertex_count > 0;
  }
  return false;
}

// Whether the colours of its vertices are paint, not baked shade: on average 98 to 247 of 255 against at most 82.
bool PaintedColors(const CapturedDraw& draw) {
  for (const auto& element : draw.format.elements) {
    if (element.usage != 4 || element.type != 5) continue;
    const size_t offset = draw.format.Offset(element, draw.vertex_count), stride = draw.format.Stride(element);
    size_t green = 0;
    for (size_t i = 0; i < draw.vertex_count; ++i) {
      const size_t at = offset + i * stride;
      if (at + 4 > draw.vertex_data.size()) return false;
      green += draw.vertex_data[at + 2];
    }
    return green > 90 * size_t(draw.vertex_count);
  }
  return false;
}

// The colours of its vertices on average, 0.5: as its textures. White if it has none.
std::array<float, 3> MeanColor(const CapturedDraw& draw) {
  for (const auto& element : draw.format.elements) {
    if (element.usage != 4 || element.type != 5) continue;
    const size_t offset = draw.format.Offset(element, draw.vertex_count), stride = draw.format.Stride(element);
    if (!draw.vertex_count || offset + (draw.vertex_count - 1) * stride + 4 > draw.vertex_data.size()) break;
    std::array<float, 3> sum = {};
    for (size_t i = 0; i < draw.vertex_count; ++i) {
      for (int k = 0; k < 3; ++k) sum[k] += draw.vertex_data[offset + i * stride + 1 + k];
    }
    for (float& color : sum) color /= 255.0f * draw.vertex_count;
    return sum;
  }
  return {0.5f, 0.5f, 0.5f};
}

// The shaders' cbuffer Draw.
struct Constants {
  float view_from_model[16];
  float projection[2];
  float alpha_cut;
  uint32_t view;
  uint32_t textures[16][4];
  uint32_t stream_base[4];
  int32_t normal_offset, tangent_offset;
  uint32_t vertex_stride, vertex_bytes;
  struct {
    float relief[2];
    float roughness;
    uint32_t slot;
  } layers[2];
  float eye_from_clip[16];
  float to_sun[4], sun_light[4], sky_light[4];
  uint32_t traced, sun_slot, vertex_count, skinned_at;
  int32_t baked_offset;
  float layer_share = 1;
  uint32_t kind = 0;
  float far_depth = 0;
  uint32_t scene_depth = 0;
  uint32_t light_slot = 0, normals_slot = 0, moving = 0, baked_stream = 0, baked_stride = 1;
  uint32_t mirror_slot = 0, water = 0, air_slot = 0;
  float cracks = 0;
  uint32_t glow_slot = 0;
  float least_glow = 0;
  uint32_t shiny = 0;
  int32_t old_at = -1;
  float jitter[2] = {}, size[2] = {float(kWidth), float(kHeight)};
  uint32_t old_bytes = 12;
  float brightest = 0;
  float old_from_view[16] = {};
  float painted_relief = 0;
  uint32_t relief_slot = 0, figure = 0;
  uint32_t far_sky = 0;
  float lamp_colors[3][4] = {}, to_lamps[3][4] = {}, lamp_ambient[4] = {};
  float glow_tint[4] = {1, 1, 1, 0};
};

// How bright the traced light is beside the game's paint, in linear units.
// shortcut: found by comparing the first level's pictures with the game's own; every level should be, once
// others have been seen.
constexpr float kSunStrength = 0.5f, kSkyStrength = 1.35f;
// Lamps of the level are small, too, for the rooms they light.
constexpr float kLampPower = 40;
// Glass domes with a light in them, which have the colour of the place.
// The portal's scene: its size beside a level's, and the light its disc gives.
constexpr float kPortalScale = 1 / 150.0f, kPortalPower = 0.5f;
constexpr float kDomePower = 8, kCavernPower = 12;
// A crystal that is struck beside one at rest, which hardly shimmers.
constexpr float kStruckPower = 12;
// Of the lamps only their baked light is left of. Matched by eye with what that looked like.
constexpr float kHiddenPower = 4.6f;
// Of a bulb the eight faces, seen from any side, are 1.732 times its radius squared, and a surface gets 1 / pi of what they
// give: without this it had 0.55 of the light its artists saw.
// Four times that, with the shader's kBowlBounce of the light the room throws back, or that fills every shadow. The floor
// below gets more still: sofas and chains are in the way, and the artists' light there is what arrives.
constexpr float kBulbPower = 4 * kHiddenPower * 3.1416f / 1.732f, kBelowPower = 1.5f;
constexpr float kSmallPower = kBulbPower * 0.7f;  // of a small one with all that the room throws back
// The windows of the lamps in houses: this paint (plaster) with this gloss (bling). The game gives them no light.
constexpr uint64_t kLampPaint = 0x5db2f495f13a959dull, kLampGloss = 0x70b80f216adb876full;
// Those fit the level, whose light the game bakes; for its characters and loose things (barrels, gates) see Lifted.
// Light can be brighter than the display; both by eye.
constexpr float kGlowStrength = 8, kSpriteStrength = 12;  // times the setting
// How deep black paint lies under white, in texture coordinates. By eye: more makes the boulders' stone look crumpled.
constexpr float kPaintedRelief = 0.012f;
// Of the green in the cracks of boulders, which the game does not have in its mask: between its eyes and lamps.
constexpr float kCracks = 0.7f;
constexpr UINT kSkySize = 256;  // of each side of the box the sky is painted on

constexpr float kDeepestRelief = 0.25f;  // in the game's units, a barrel is 6 high

// Height, roughness and metal of the texture they were made for.
struct Maps {
  ComPtr<ID3D12Resource> resource;
  UINT slot = 0;  // 0: there are none
  float relief[2] = {};
  float roughness = 1;  // the average
  bool water = false;
  uint32_t shiny = 0;  // as in the constants
  float metal = 0;  // how much of it is
  bool glows = false;  // through the cracks of the layer over it
  bool shines = false;  // over the layer under it
  bool feathers = false;  // not metal, whatever its ball looks like
  float own_light[3] = {};  // of lava and the like, on which no light falls: how much it gives, against how bright it looks
  float glow[3] = {};  // its light, linear
  NativeShadows::GlowMap parts;  // which of its texels glow; empty: none
};

struct Texture {
  ComPtr<ID3D12Resource> resource;
  UINT slot = 0;
  uint64_t content = 0;
  bool solid = false;  // its alpha channel is a shape with a hard edge
  LightPicture light;  // it, if it has colours and is not in shades of grey: the light on a floor may be in it
};
// A texture that gets its smaller versions, made on another thread while the first one is shown.
const std::filesystem::path kPacks[] = {"", OfTheGame("texture_packs/hd/textures"), OfTheGame("texture_packs/upscaled/textures")};

struct Picture {
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> base;
  std::vector<std::vector<uint8_t>> levels;
};

// A block-compressed texture with all its levels, from a .dds file; without a format when that is no such file.
Picture ReadDds(const std::filesystem::path& path) {
  Picture picture;
  FILE* file = _wfopen(path.c_str(), L"rb");
  if (!file) return picture;
  uint32_t header[32];
  bool good = std::fread(header, sizeof(header), 1, file) == 1 && header[0] == 0x20534444 &&
              (header[21] == 0x31545844 || header[21] == 0x35545844);  // DXT1, DXT5
  const uint32_t height = header[3], width = header[4], count = header[7];
  good = good && width && height && width <= 16384 && height <= 16384 && !(width & 3) && !(height & 3) &&
         count >= 1 && count <= 15 && count <= uint32_t(std::bit_width(std::max(width, height)));
  for (uint32_t i = 0; good && i < count; ++i) {
    std::vector<uint8_t> level(size_t((std::max(width >> i, 1u) + 3) / 4) * ((std::max(height >> i, 1u) + 3) / 4) *
                               (header[21] == 0x31545844 ? 8 : 16));
    good = std::fread(level.data(), level.size(), 1, file) == 1;
    if (i) picture.levels.push_back(std::move(level));
    else picture.base = std::move(level);
  }
  std::fclose(file);
  if (!good) return {};
  picture.format = header[21] == 0x31545844 ? DXGI_FORMAT_BC1_UNORM : DXGI_FORMAT_BC3_UNORM;
  picture.width = width;
  picture.height = height;
  return picture;
}

// A texture and the buffer its pixels are in: filled, only the copy is left to do.
struct Loaded {
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  ComPtr<ID3D12Resource> resource, upload;  // the upload is shared with others, see Renderer::Place
  std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> levels;
};

struct Levels {
  std::array<uint32_t, 4> key;  // in textures_
  uint64_t content;
  DXGI_FORMAT format;
  uint32_t width, height, swizzle;
  std::vector<uint8_t> base;
  std::filesystem::path file;  // in the pack of upscaled textures; empty: not there
  std::future<Loaded> made;  // none yet: it waits its turn
};

uint32_t Load32(const uint8_t* big_endian) {
  uint32_t v;
  std::memcpy(&v, big_endian, 4);
  return _byteswap_ulong(v);
}

void Multiply(const float a[16], const float b[16], float out[16]) {
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      out[r * 4 + c] = 0;
      for (int k = 0; k < 4; ++k) out[r * 4 + c] += a[r * 4 + k] * b[k * 4 + c];
    }
  }
}

// Byte offset of a block in a tiled 2D surface; the pitch is a multiple of 32 blocks.
uint32_t TiledOffset(uint32_t x, uint32_t y, uint32_t pitch, uint32_t log2_bytes) {
  const uint32_t macro = ((x / 32) + (y / 32) * (pitch / 32)) << (log2_bytes + 7);
  const uint32_t micro = ((x & 7) + ((y & 6) << 2)) << log2_bytes;
  const uint32_t offset =
      macro + ((micro & ~15u) << 1) + (micro & 15) + ((y & 8) << (3 + log2_bytes)) + ((y & 1) << 4);
  return ((offset & ~511u) << 3) + ((offset & 448) << 2) + (offset & 63) + ((y & 16) << 7) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6);
}

// A texture's base level, described by its fetch constant (xe_gpu_texture_fetch_t).
struct TextureInfo {
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width, height, block, bytes, pitch, columns, rows, offset_x = 0, offset_y = 0, endian;
  bool tiled;
  const uint8_t* data;
  size_t size;

  explicit TextureInfo(const uint32_t fetch[6]) {
    switch (fetch[1] & 0x3F) {
      case 2: format = DXGI_FORMAT_R8_UNORM; block = 1; bytes = 1; break;  // the planes of movies
      case 6: format = DXGI_FORMAT_R8G8B8A8_UNORM; block = 1; bytes = 4; break;
      case 18: format = DXGI_FORMAT_BC1_UNORM; block = 4; bytes = 8; break;
      case 19: format = DXGI_FORMAT_BC2_UNORM; block = 4; bytes = 16; break;
      case 20: format = DXGI_FORMAT_BC3_UNORM; block = 4; bytes = 16; break;
      default: return;
    }
    if (((fetch[5] >> 9) & 3) != 1) {  // 1: 2D
      format = DXGI_FORMAT_UNKNOWN;
      return;
    }
    width = (fetch[2] & 0x1FFF) + 1;
    height = ((fetch[2] >> 13) & 0x1FFF) + 1;
    columns = (width + block - 1) / block;
    rows = (height + block - 1) / block;
    tiled = fetch[0] >> 31;
    endian = (fetch[1] >> 6) & 3;
    pitch = std::max(((fetch[0] >> 22) & 0x1FF) * 32 / block, columns);
    pitch = (pitch + 31) & ~31u;
    // A texture of at most 16 texels lies inside the packed mip tail.
    if ((fetch[5] >> 11) & 1 && std::min(width, height) <= 16) {
      (width > height ? offset_y : offset_x) = 16 / block;
    }
    const uint32_t address = fetch[1] & 0x1FFFF000u;
    size = size_t(pitch) * ((rows + offset_y + 31) & ~31u) * bytes;
    if (address + size > 0x20000000u) {
      format = DXGI_FORMAT_UNKNOWN;
      return;
    }
    data = rex::system::kernel_state()->memory()->physical_membase() + address;
  }

  // Samples of the data, to notice memory reused for another texture; files made from textures are named after it
  // (tools/material_maps/extract.cpp has the same). Of a compressed block with alpha the first word is all alpha, the
  // second colour. The planes of movies, the only ones of one byte, can change in a small part: all of it.
  uint64_t Content() const {
    uint64_t hash = 14695981039346656037ull;
    const size_t samples = bytes == 1 ? size / 16 : 64;
    for (size_t i = 0; i < samples; ++i) {
      uint64_t words[2];
      std::memcpy(words, data + (size / samples * i & ~size_t(15)), 16);
      for (const uint64_t word : words) hash = (hash ^ word) * 1099511628211ull;
    }
    return hash;
  }

  void CopyRow(uint32_t y, uint8_t* out) const {
    ForEachByte(y, [&](size_t from, size_t to) { out[to] = data[from]; });
  }
  // The reverse, for tools/frame_replay.
  void PutRow(uint32_t y, const uint8_t* in) const {
    ForEachByte(y, [&](size_t from, size_t to) { const_cast<uint8_t*>(data)[from] = in[to]; });
  }

 private:
  // Calls visit(place in the game's memory, place in the row) for each byte of a row of blocks.
  template <typename Visit>
  void ForEachByte(uint32_t y, Visit visit) const {
    const uint32_t log2_bytes = bytes == 1 ? 0 : bytes == 4 ? 2 : bytes == 8 ? 3 : 4;
    // Endian 1: bytes swapped in 16 bits, 2: in 32 bits, 3: 16-bit halves in 32 bits.
    const uint32_t flip = endian == 1 ? 1 : endian == 2 ? 3 : endian == 3 ? 2 : 0;
    for (uint32_t x = 0; x < columns; ++x) {
      const size_t from =
          tiled ? TiledOffset(x + offset_x, y + offset_y, pitch, log2_bytes)
                : (size_t(y + offset_y) * pitch + x + offset_x) * bytes;
      if (from + bytes > size) continue;
      for (uint32_t i = 0; i < bytes; ++i) visit(from + (i ^ flip), size_t(x) * bytes + i);
    }
  }
};

// What the game draws into: the scene, the mask of what glows in the bloom, the half size picture of
// the bloom and the blur, the picture it shows; and, apart from the scene and the mask, which can be
// smaller, the scene as the bloom takes it and the mask of what glows in menus.
enum Place : UINT { kScene, kGlow, kHalf, kFinal, kDone, kFinalGlow, kPlaces };

constexpr UINT kNormalsTarget = kBuffers + 2 * kPlaces, kSkyTarget = kNormalsTarget + 1, kMotionTarget = kSkyTarget + 1,
               kBareTarget = kMotionTarget + 1, kHandedTargets = kBareTarget + 1;  // for TargetView
constexpr DXGI_FORMAT kMotionFormat = DXGI_FORMAT_R16G16_FLOAT;
constexpr DXGI_FORMAT kNormalFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr D3D12_RESOURCE_STATES kReadable =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

// Descriptors that are always there; 0 is a null view, for textures that can't be read (black).
enum : UINT {
  kNoShadowSlot = 1,
  kWhiteSlot,
  kSceneDepthSlot,
  kRampSlot,
  kNormalsSlot,
  kMotionSlot,
  kSkySlot,
  kPlaceSlots,  // two pictures each, see Renderer::Swap
  kLastPlaceSlot = kPlaceSlots + 2 * kPlaces - 1,
  kShadowSlots,
  kFirstFreeSlot = kShadowSlots + UINT(NativeShadows::kSlots)
};

// The general inverse, by Gauss-Jordan elimination.
bool Invert(const float in[16], float out[16]) {
  double m[4][8] = {};
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) m[r][c] = in[r * 4 + c];
    m[r][4 + r] = 1;
  }
  for (int c = 0; c < 4; ++c) {
    int pivot = c;
    for (int r = c + 1; r < 4; ++r) pivot = std::fabs(m[r][c]) > std::fabs(m[pivot][c]) ? r : pivot;
    if (std::fabs(m[pivot][c]) < 1e-12) return false;
    std::swap(m[pivot], m[c]);
    const double scale = 1 / m[c][c];
    for (double& value : m[c]) value *= scale;
    for (int r = 0; r < 4; ++r) {
      const double times = m[r][c];
      for (int k = 0; k < 8 && r != c; ++k) m[r][k] -= times * m[c][k];
    }
  }
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) out[r * 4 + c] = float(m[r][4 + c]);
  }
  return true;
}

// Where the compiled shader is kept from one run to the next, by what it was made of.
std::filesystem::path SavedShader(const std::string& source) {
  const std::string folder = REXCVAR_GET(native_renderer_shaders);
  if (folder.empty()) return {};
  uint64_t hash = 14695981039346656037ull;
  for (const char c : source) hash = (hash ^ uint8_t(c)) * 1099511628211ull;
  char name[32];
  std::snprintf(name, sizeof(name), "%016llX.dxbc", static_cast<unsigned long long>(hash));
  return OfTheGame(folder) / name;
}

ComPtr<ID3DBlob> ReadShader(const std::filesystem::path& path) {
  FILE* file = _wfopen(path.c_str(), L"rb");
  if (!file) return nullptr;
  uint32_t head[8] = {};  // "DXBC", a checksum of four words, 1, the size
  ComPtr<ID3DBlob> code;
  if (std::fread(head, sizeof(head), 1, file) == 1 && head[0] == 0x43425844 && head[6] >= sizeof(head) &&
      head[6] < (64u << 20) && SUCCEEDED(D3DCreateBlob(head[6], &code))) {
    std::memcpy(code->GetBufferPointer(), head, sizeof(head));
    const size_t rest = head[6] - sizeof(head);
    if (std::fread(static_cast<uint8_t*>(code->GetBufferPointer()) + sizeof(head), 1, rest, file) != rest) code.Reset();
  }
  std::fclose(file);
  return code;
}

// Under another name first: a run that ends in the middle leaves no half shader.
void WriteShader(const std::filesystem::path& path, ID3DBlob* code) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  std::filesystem::path unfinished = path;
  unfinished += "." + std::to_string(GetCurrentThreadId());
  FILE* file = _wfopen(unfinished.c_str(), L"wb");
  if (!file) return;
  const bool written = std::fwrite(code->GetBufferPointer(), code->GetBufferSize(), 1, file) == 1;
  if (std::fclose(file) == 0 && written) std::filesystem::rename(unfinished, path, error);
  else std::filesystem::remove(unfinished, error);
}

enum Stage { kVertex, kPixel, kSkin };  // kSkin: a vertex shader that writes view space positions

struct Compiled {
  TranslatedShader translated;
  ComPtr<ID3DBlob> code;  // none: see error
  std::string error;
  ComPtr<ID3D12PipelineState> skin;  // of a kSkin shader
};

std::array<uint32_t, 8> Words(const uint32_t booleans[8]) {
  std::array<uint32_t, 8> words;
  std::copy_n(booleans, 8, words.begin());
  return words;
}

// Fog must not get darker in a shadow. The game's shaders mix it in at their end, up to twice (one for
// the object, one by distance), as colour + (fog - colour) * share with the channels in any order. This
// puts our shade on the colour right before. Shaders without fog get it on their result, see main.
std::string ShadeBeforeFog(const std::string& code) {
  std::vector<std::string> lines;
  for (size_t at = 0, end; at < code.size(); at = end + 1) {
    end = std::min(code.find('\n', at), code.size());
    lines.push_back(code.substr(at, end - at));
  }
  size_t last = lines.size();
  while (last && lines[last - 1].rfind("  o[0].xyz", 0) != 0) --last;
  size_t fog = 0;
  std::string shade;
  for (size_t i = last, limit = last; i-- > 0 && limit - i <= 24;) {
    int color = 0, constant = 0;
    char from[5] = {}, to[5] = {};
    if (std::sscanf(lines[i].c_str(), "  v = ((-r%d.%4[xyzw]) + C[%d].%4[xyzw]);", &color, from, &constant, to) != 4) continue;
    const std::string name = "r" + std::to_string(color) + ".";
    // Which part of the register holds red, green and blue: the fog's are in order.
    std::string parts;
    for (const char channel : {'x', 'y', 'z'}) {
      const char* const found = std::strrchr(to, channel);
      if (found && parts.find(from[found - to]) == std::string::npos) parts += from[found - to];
    }
    bool added = false;
    for (size_t k = i + 1; k < std::min(i + 20, last); ++k) {
      added |= lines[k].find("+ " + name) != std::string::npos || lines[k].find("(" + name) != std::string::npos && lines[k].find(" + ") != std::string::npos;
    }
    if (parts.size() != 3 || !added) continue;
    fog = limit = i;
    shade = "  " + name + parts + " *= shade;\n  shaded = true;";
  }
  if (shade.empty()) return code;
  lines.insert(lines.begin() + fog, shade);
  std::string result;
  for (const std::string& line : lines) result += line + "\n";
  return result;
}

// Takes the game's own light out of a pixel shader, for the traced one to take its place: the three lamps,
// the light from all around, all highlights but the sun's. That one, and the sun's part of the relief it
// paints onto baked light (it warms rocks that are painted blue), are left where the traced sun shines. Hands out the normal it would light.
std::string UseTracedLight(std::string code, const TranslatedShader& translated) {
  const int first = translated.lights;
  if (first < 0) return code;
  const std::string sun = "C[" + std::to_string(first) + "].";
  // Baked light has the light of the vertex normal in it: the shader takes that off the normal map's, and
  // asks for the vertex normal's first. So do lit boulders, for the glow under the stone, which has the normal map.
  // Where a lamp comes near, as with the shield up, others ask for it last: it is the one the shader has not worked out.
  bool worked_out = false;
  for (size_t from = 0, n = 0; n < 2 && (from = code.find(sun, from)) != std::string::npos; from += 5) {
    const size_t line = code.rfind('\n', from) + 1;
    int which = 0;
    char have[5] = {}, want[5] = {};
    if (std::sscanf(code.c_str() + line, "  v = (dot(Mul(r%d.%4[xyzw], (-C[%*d].%4[xyzw])).xyz", &which, have, want) != 3) continue;
    ++n;
    if (code.rfind("\n  r" + std::to_string(which) + ".", line - 1) != std::string::npos) worked_out = true;
    else if (worked_out) continue;
    const std::string take = "  mapped." + std::string(want, 3) + " = r" + std::to_string(which) + "." + std::string(have, 3) + ";\n";
    code.insert(line, take);
    from += take.size();
  }
  const int glosses = translated.shines;
  auto replace = [&](int constant, const char* before, const char* after) {
    const std::string name = "C[" + std::to_string(constant) + "]", with = before + name + after;
    for (size_t from = 0; (from = code.find(name, from)) != std::string::npos; from += with.size()) code.replace(from, name.size(), with);
  };
  for (int i = 0; i < 3; ++i) {
    if (glosses) replace(i, "(", i || translated.lit ? " * lamp)" : " * relief)");
    if (translated.lit) replace(3 + i, "Fill(", ")");
    if (glosses >= 0) replace(glosses + i, i ? "Sheen(" : "(", i ? ")" : " * gloss)");
  }
  return code;
}

// Has what the shader looks up in the picture of a shiny ball go through Mirror(), with the constant that says
// whether it is multiplied in: the one before the scale of its coordinates.
std::string UseMirror(std::string code) {
  const size_t at = code.find("Fetch(3, r");  // a ramp has float2(...)
  const size_t scale = at == std::string::npos ? at : code.rfind("].yyyy", at);
  if (scale == std::string::npos) return code;
  const size_t digits = code.rfind('[', scale) + 1;
  const int constant = std::atoi(code.c_str() + digits) - 1;
  if (constant < 2) return code;
  return code.replace(at, 9, "Mirror(C[" + std::to_string(constant) + "].z, ");
}

// The constant that says how a shader takes its second picture, see UseSecond. -1: it has none.
int SecondOf(const std::string& code) {
  const size_t at = code.find("Fetch(2, r"), adds = code.find("].yyyy) + r", at == std::string::npos ? 0 : at);
  if (at == std::string::npos || adds == std::string::npos) return -1;
  return std::atoi(code.c_str() + code.rfind('[', adds) + 1);
}

// A second picture over the first is mixed in, added or multiplied in, by which part of a constant is 1: the first, the
// second or the third. One that is added is a glow, and as bright in the dark: Second() makes up for our shade. Not over
// baked light, which comes after it: there it is paint, as the patches on the rocks of Arkus.
std::string UseSecond(std::string code) {
  const int constant = SecondOf(code);
  if (constant < 0) return code;
  return code.replace(code.find("Fetch(2, r"), 9, "Second(C[" + std::to_string(constant) + "].y, ");
}

// The constant with the colour of the material, half grey for none, which the shader takes four times. -1: it has none.
int TintOf(const std::string& code) {
  for (size_t at = 0; (at = code.find("  v = (Mul(C[", at)) != std::string::npos; ++at) {
    int constant = 0, four = 0;
    char channels[5] = {};
    // The lamps and the fog come first.
    if (std::sscanf(code.c_str() + at, "  v = (Mul(C[%d].%4[xyz], C[%d]", &constant, channels, &four) == 3 && constant > 10 && four >= 254 &&
        std::strchr(channels, 'x') && std::strchr(channels, 'y') && std::strchr(channels, 'z')) return constant;
  }
  return -1;
}

// The game's blur of the bloom, of fifteen steps with a weight and a way each. It runs twice with its own weights and twice
// with only the first one: the steps without weight are left out here, they were 0.8 ms of each picture.
constexpr uint64_t kBlurCode = 0xBBFAE1076C1F501Full;
constexpr char kBlur[] = R"(
void Shader(float4 input[16], out float4 o[16], out float4 position) {
  o = (float4[16])0;
  position = 0;
  // Its steps are two of the game's pixels: as wide as one of those each, or a fine grid stays between them.
  const float2 half_pixel = textures[0].z ? float2(0.5 / 632, 0.5 / 352) : 0;
  [unroll] for (int step = 0; step < 15; ++step) {
    [branch] if (C[step].x != 0) {
      const float2 uv = input[0].xy + C[step].yz;
      float4 t = 0;
      [unroll] for (int i = 0; i < 4; ++i) t += heap[textures[0].x].SampleLevel(samplers[textures[0].y], uv + half_pixel * float2(i & 1 ? 1 : -1, i & 2 ? 1 : -1), 0) / 4;
      o[0] += C[step].x * (brightest > 0 ? min(t, brightest) : t);
    }
  }
}
)";

uint64_t HashOf(const std::vector<uint32_t>& words) {
  uint64_t hash = 14695981039346656037ull;
  for (const uint32_t word : words) hash = (hash ^ word) * 1099511628211ull;
  return hash;
}

// On any thread.
Compiled Compile(const std::vector<uint32_t>& microcode, Stage stage, const std::array<uint32_t, 8>& booleans) {
  const bool pixel = stage == kPixel;
  Compiled compiled;
  const TranslatedShader& translated = compiled.translated = TranslateShader(microcode, pixel, booleans.data());
  std::string& error = compiled.error;
  error = translated.error;
  if (translated.streams.size() > 4) error = "more than 4 vertex streams";
  if (error.empty()) {
    std::string source = std::string(translated.writes_depth ? "#define WRITES_DEPTH\n" : "") + kCommon + (pixel ? kPixelShader : kVertexShader);
    const std::string mark = "#include \"shader\"";
    std::string code = translated.code;
    if (pixel) code = UseTracedLight(UseMirror(translated.lit ? UseSecond(code) : code), translated);
    if (pixel) code = ShadeBeforeFog(code);
    if (pixel && HashOf(microcode) == kBlurCode) code = kBlur;
    source.replace(source.find(mark), mark.size(), code);
    const char* const target = stage == kSkin ? "cs_5_1" : pixel ? "ps_5_1" : "vs_5_1";
    const std::filesystem::path file = SavedShader(source + target);
    if (!file.empty() && (compiled.code = ReadShader(file))) return compiled;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, stage == kSkin ? "Skin" : "main",
                          target, 0, 0, &compiled.code, &errors))) {
      error = errors ? std::string(static_cast<const char*>(errors->GetBufferPointer())) : "no compiler";
      compiled.code.Reset();
    } else if (!file.empty()) {
      WriteShader(file, compiled.code.Get());
    }
  }
  return compiled;
}

// Whether it lies flat, a tenth as high as wide, and is not as wide as the floor of clouds: the portal's disc.
bool Flat(const CapturedDraw& draw) {
  for (const auto& element : draw.format.elements) {
    if (element.usage != 0 || element.type != 2 || draw.format.first_stream_stride) continue;
    float view_from_model[16], low = 1e9f, high = -1e9f, left = 1e9f, right = -1e9f;
    Multiply(draw.model, draw.view, view_from_model);
    for (size_t at = element.offset; at + 12 <= draw.vertex_data.size(); at += draw.format.stride) {
      float x = view_from_model[12], y = view_from_model[13];
      for (int k = 0; k < 3; ++k) {
        const uint32_t word = Load32(&draw.vertex_data[at + 4 * k]);
        float value;
        std::memcpy(&value, &word, 4);
        x += value * view_from_model[k * 4], y += value * view_from_model[k * 4 + 1];
      }
      low = std::min(low, y), high = std::max(high, y), left = std::min(left, x), right = std::max(right, x);
    }
    return high >= low && high - low < 0.1f * (right - left) && right - left < 10;
  }
  return false;
}

class Renderer {
 public:
  bool Initialize();
  void Render(CapturedFrame& frame);
  // Waits until the GPU has no more than that many frames left, and hands the pictures of the others over.
  void Finish(size_t left = 0);
  // Until it is switched on again.
  void Rest();
  bool Busy() const { return !submitted_.empty(); }
  void HandOverDone() {
    while (Busy() && fence_->GetCompletedValue() >= submitted_.front().fence) HandOver();
  }
  // Waits for the GPU. If it hangs on the frame, names the draw and saves the frame.
  ID3D12Device* device() const { return device_.Get(); }

 private:
  ComPtr<ID3D12Resource> Buffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state);
  void Barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
  // The descriptor of a texture, 0 if there is none, and the hash its maps are found by.
  UINT TextureSlot(const uint32_t fetch[6], uint64_t* content_out = nullptr, bool* solid_out = nullptr,
                   bool levels = false);
  // Starts making the levels of some that wait, and takes those that are done into use.
  void MakeLevels();
  void SwitchTextures();
  // A shader of the game with the values of its booleans.
  struct Shader {
    ComPtr<ID3DBlob> code;  // none if it can't be translated
    uint32_t textures = 0;
    std::vector<uint32_t> streams;
    size_t number = 0;
    uint64_t key = 0;
    int lights = -1;  // see TranslatedShader
    bool lit = false;
    int shines = -1;
    int tint = -1;  // see TintOf
    int second = -1;  // see SecondOf
    bool writes_depth = false;
    ComPtr<ID3D12PipelineState> skin;  // of a kSkin shader
  };
  const Shader& ShaderOf(const std::vector<uint32_t>& microcode, Stage stage, const uint32_t booleans[8]);
  void WaitFor(const auto& future) {
    if (future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) return;
    const auto start = std::chrono::steady_clock::now();
    future.wait();
    waited_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    ++waited_for_;
  }
  const Shader& Finished(uint64_t key, Stage stage);  // waits for the one that is being compiled
  uint64_t ShaderKey(const std::vector<uint32_t>& microcode, Stage stage, const uint32_t booleans[8]);
  // Compiles a shader on another thread, into compiled_. False: it is there or on its way.
  bool Start(const std::vector<uint32_t>& microcode, Stage stage, const uint32_t booleans[8]);
  // Does so with all the shaders of earlier runs.
  void StartKnown();
  // Makes the pipelines of earlier runs, a few at a time: an attack can bring in new shaders for all that is in the
  // picture, whose pipelines take the driver seconds.
  void WarmPipelines();
  // Compiles the shaders these draws bring in, all at once.
  void Precompile(const std::vector<CapturedDraw>& draws, const std::function<bool(const CapturedDraw&)>& drawn);
  // What it draws: the picture; the depth, the normals for the rays and the motion; the motion alone; the depth alone.
  // The two that end in Seen do so where the depth is that already: each pixel once, not all that is behind it too.
  enum class Output { kColor, kNormals, kMotion, kDepth, kColorSeen, kNormalsSeen };
  ID3D12PipelineState* Pipeline(const CapturedDraw& draw, const Shader& vertex, const Shader& pixel,
                                Output output);
  // The level's lights this frame, in view space.
  struct Lights {
    float to_light[3][4], light[3][4], ambient[4];
    bool found = false;
  };
  Lights FindLights(const CapturedFrame& frame, const std::function<bool(const CapturedDraw&)>& in_scene);
  using AddSkinnedMesh =
      std::function<void(const CapturedDraw&, const NativeShadows::Look&, const float eye_from_clip[16],
                         D3D12_GPU_VIRTUAL_ADDRESS floats, D3D12_GPU_VIRTUAL_ADDRESS vertices)>;
  void AddUnseenMoving(const CapturedFrame& frame, const CapturedDraw& scene,
                       const std::function<bool(const CapturedDraw&)>& in_scene,
                       const AddSkinnedMesh& add_skinned);
  // Copies what is drawn there so far to where shaders read it; of the scene its depth too.
  void Copy(UINT place, bool depth = true);
  // The same without copying: what is drawn there next has to cover all of it, or Restore() comes first.
  void Swap(UINT place);
  void Restore(UINT place) {
    CopyResource(copies_[place].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, places_[place].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
  }
  D3D12_CPU_DESCRIPTOR_HANDLE PlaceView(UINT place) { return TargetView(kBuffers + place + (swapped_[place] ? UINT(kPlaces) : 0)); }
  UINT PlaceSlot(UINT place) const { return kPlaceSlots + place + (swapped_[place] ? 0 : UINT(kPlaces)); }  // of the copy
  void CopyDepth() { CopyResource(depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, scene_depth_.Get()); }
  void CopyResource(ID3D12Resource* from, D3D12_RESOURCE_STATES state, ID3D12Resource* to,
                    D3D12_RESOURCE_STATES to_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  D3D12_CPU_DESCRIPTOR_HANDLE TargetView(UINT number);  // the window's buffers, the places, two more
  D3D12_CPU_DESCRIPTOR_HANDLE DepthView(UINT number);  // the scene's, the sky's, the finished picture's
  UINT WidthOf(UINT place) const { return place == kScene || place == kGlow ? width_ : place == kHalf ? kWidth / 2 : kWidth; }
  UINT HeightOf(UINT place) const { return place == kScene || place == kGlow ? height_ : place == kHalf ? kHeight / 2 : kHeight; }
  // All that is drawn into, for a scene of that size.
  bool MakeTargets(UINT width, UINT height);
  void MakeSamplers();
  // As native_renderer_fsr says.
  void SwitchSize();
  bool MakeShowPipelines();
  bool Upload(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t rows,
              const std::function<void(uint32_t row, uint8_t* out)>& copy_row, ComPtr<ID3D12Resource>& resource);
  // The two halves of it. The first may run on any thread: it takes up to 250 ms for the biggest textures.
  bool Load(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t rows,
            const std::function<void(uint32_t row, uint8_t* out)>& copy_row,
            const std::vector<std::vector<uint8_t>>* levels, Loaded& loaded);
  // Memory for a texture and for its way to the card. The driver takes about 0.5 ms for each piece, and a new place brings
  // over 100 textures at once: small ones share pieces of kPiece. A piece goes when the last that lies in it does.
  bool Place(const D3D12_RESOURCE_DESC& desc, ComPtr<ID3D12Resource>& texture);
  uint8_t* PlaceUpload(UINT64 size, ComPtr<ID3D12Resource>& upload, UINT64& offset);
  static constexpr UINT64 kPiece = 16 << 20;
  std::mutex pieces_mutex_;
  ComPtr<ID3D12Heap> piece_;
  ComPtr<ID3D12Resource> upload_piece_;
  uint8_t* upload_piece_data_ = nullptr;
  UINT64 piece_used_ = 0, upload_piece_used_ = 0;
  void Copy(const Loaded& loaded);
  // A file of make_maps.py.
  struct MapsFile {
    struct {
      char magic[4];
      uint32_t width, height;
      float texels;
      uint32_t kind;  // 1: its normal map is inside out; not used, the light falls on it as in the game. 2: water, 3: glows in cracks,
                      // 4: the shiny ball of a clear coat, 5: of metal, 7: of wet skin,
                      // 8: light that runs over the layer under it, 9: paint without metal, whatever its ball looks like,
                      // 10: shines by its own light, its only texel says how strongly, in eighths
    } header;
    std::vector<uint8_t> pixels;  // none: it is not there or no such file
  };
  std::map<uint64_t, std::future<MapsFile>> reading_maps_;
  const Maps& MapsOf(uint64_t content);  // none until they are read
  void TakeMaps();
  void KeepMaps(uint64_t content, const MapsFile& read);
  UINT ReliefOf(uint64_t content);  // the slot of the normal map the pack has for this paint; 0: none, or not yet
  float RepeatSizeOf(const CapturedDraw& draw);
  const LightPicture* LightPictureOf(const CapturedDraw& draw, const Shader& pixel) const;
  struct Baked {
    std::array<float, 3> color;  // around it, as shown
    std::vector<BakedLamp> bulbs;  // see BulbsOf
    bool whole = false;            // fitted to all that is around them, not only to what was in the picture
  };
  const Baked& BakedAround(const CapturedFrame& frame, const CapturedDraw& lamp);
  void AddPicturePoints(const CapturedDraw& draw, const std::function<bool(const std::array<float, 3>&)>& close, std::vector<LitPoint>& points, float apart = 2, int most = 7);
  std::map<uint64_t, Baked> baked_around_;  // by the lamp's vertices
  std::map<uint64_t, int> baked_asked_;
  // The lamps a cave's artists lit it with, as rays need them: a small panel each, that no picture shows but mirrors, with a
  // dark lid, as they shine down only.
  void AddHiddenLamps(const CapturedFrame& frame, const float view_from_world[16], const float world_from_view[16], float inside);
  bool SeeGround(const CapturedFrame& frame, const float view_from_world[16], const float world_from_view[16]);
  std::array<float, 3> ground_seen_at_ = {1e9f, 1e9f, 1e9f}, camera_was_ = {};
  std::vector<BakedLamp> hidden_lamps_;
  struct SmallLamp { float view_from_model[16]; BakedLamp lamp; };
  std::vector<SmallLamp> small_lamps_;  // of this frame, see BulbsOf
  // The colours, linear, that the artists gave to the shade of a level and to what is lit, from its vertices.
  struct Mood { std::array<float, 3> shade = {}, lit = {}, ground = {}, below = {}; };  // ground: in the sun, below: what faces down
  Mood MoodOf(const CapturedFrame& frame, const float view_from_world[16], const std::array<float, 3>& camera);
  Mood mood_, mood_there_;  // now, and where it goes: from place to place it changes slowly
  std::array<float, 3> mood_sought_at_ = {1e9f, 1e9f, 1e9f};
  struct FoundLamps {
    std::vector<BakedLamp> lamps;
    std::array<float, 3> left;  // see LeftBy
  };
  std::future<FoundLamps> finding_lamps_;
  std::array<float, 3> room_light_ = {}, room_light_there_ = {};  // now, and what it goes to
  std::array<float, 3> lamps_sought_at_ = {1e9f, 1e9f, 1e9f}, lamps_camera_was_ = {};
  std::chrono::steady_clock::time_point lamps_shown_at_ = {};
  CapturedDraw panel_, lid_, bulb_;
  void MakeView(ID3D12Resource* resource, DXGI_FORMAT format, UINT slot,
                UINT swizzle = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING);
  void HandOver();
  void SaveShot(const std::string& path, ID3D12Resource* readback, UINT row_pitch);

  HWND window_ = nullptr;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<IDXGISwapChain3> swap_chain_;
  // The CPU puts a frame together while the GPU still draws the one before, and hands it over before that one is done:
  // the driver takes 2 ms for that, and with nothing to do in the meantime the card halves its clock. What the CPU
  // writes is there twice. The GPU draws one after the other, so that nothing it alone uses has to be.
  UINT turn_ = 0;
  ComPtr<ID3D12CommandAllocator> allocators_[2];
  struct Submitted {
    const CapturedFrame* frame;
    ID3D12Resource *handed, *between;  // between: to be shown before it, or none
    std::vector<const char*> parts;
    UINT64 fence;
    UINT turn;
    std::chrono::steady_clock::time_point input;  // of the frame, which the renderer may fill anew by then
  };
  std::deque<Submitted> submitted_;  // two at most
  ComPtr<ID3D12GraphicsCommandList4> list_;
  ComPtr<ID3D12Fence> fence_;
  HANDLE fence_event_ = nullptr;
  ComPtr<ID3D12Resource> progress_;  // written by the GPU: the last draw begun, the last one done
  volatile uint32_t* progress_data_ = nullptr;
  UINT64 fence_value_ = 0;
  ComPtr<ID3D12DescriptorHeap> rtv_heap_, dsv_heap_, srv_heap_, sampler_heap_;
  ComPtr<ID3D12Resource> targets_[kBuffers], depth_, geometries_[2];
  uint8_t* geometry_mapped_[2] = {};
  UINT64 geometry_sizes_[2] = {};
  ComPtr<ID3D12RootSignature> root_signature_;
  // By depth control, blend control and colour mask, only the bits used, and the shaders' numbers.
  std::atomic<int> making_ = 0;  // pipelines on their way
  double waited_ms_ = 0, loading_ms_ = 0;  // for shaders and pipelines, and with new textures, in this picture
  int waited_for_ = 0, loaded_ = 0;
  std::map<std::array<size_t, 5>, std::shared_future<ComPtr<ID3D12PipelineState>>> pipelines_;
  // What a pipeline is made of: depth control, blend control, colour mask, output, the shaders' keys.
  using PipelineParts = std::array<uint64_t, 6>;
  std::set<PipelineParts> known_pipelines_;
  std::deque<PipelineParts> to_warm_;
  // How a mesh was last drawn, for as long as the pipelines of new shaders it gets are not ready.
  using LookKey = std::array<uint64_t, 5>;  // the shaders' keys, depth control, blend control, colour mask
  struct DrawnLook {
    LookKey key;
    std::vector<uint32_t> vertex_shader, pixel_shader, constants;  // the pixel shader's
    uint32_t booleans[8];
  };
  std::map<LookKey, uint32_t> drawn_looks_;  // a bit for each Output it takes
  std::map<std::array<uint32_t, 6>, DrawnLook> drawn_;  // by mesh_of and depth control, blend control, colour mask
  std::map<uint64_t, std::vector<uint32_t>> booleans_of_;  // by the hash of the microcode
  std::map<uint64_t, Shader> shaders_;  // by the same, with the booleans' values hashed in
  std::map<uint64_t, std::future<Compiled>> compiled_;  // on their way into shaders_, by the same key
  // Whether the picture waits for shaders that are not ready: only until a level is in it. Later what needs them is
  // missing for a moment, as compiling a new attack's takes seconds.
  bool wait_ = true, had_lights_ = false;
  size_t pending_ = 0;  // how often something wasn't ready
  size_t stood_in_ = 0;  // meshes with the shaders they had before, in the last frame
  ComPtr<ID3D12Resource> places_[kPlaces], copies_[kPlaces], scene_depth_;  // see Copy
  bool swapped_[kPlaces] = {};
  UINT width_ = kWidth, height_ = kHeight;  // of the scene
  int fsr_ = 0;  // the setting it was last switched to
  NativeUpscaler upscaler_;
  ComPtr<ID3D12Resource> motion_, final_depth_;
  // Where the scene's meshes were in the last frame, by mesh_of and how many of the same came before.
  struct Placed {
    float view_from_model[16];
    uint32_t skinned_at = UINT32_MAX, vertex_count = 0;  // in old_skinned_
  };
  std::map<std::array<uint32_t, 4>, Placed> old_meshes_;
  float old_view_from_world_[16] = {};
  bool old_known_ = false;  // the last frame had a scene
  LevelView level_view_;
  uint64_t figures_then_ = 0, effects_then_ = 0;
  int stood_ = 0;
  bool regeneration_ = false, caching_ = false;  // as native_renderer_regeneration and ..._caching say
  ComPtr<ID3D12Resource> old_skinned_;  // the vertices the GPU deformed for it, in its view space
  std::string whole_shot_;  // where the next whole frame goes, after a shot
  std::chrono::steady_clock::time_point last_scene_{}, last_glow_{};
  std::map<std::array<uint32_t, 3>, float> steady_glow_;  // of each mesh that glows; rises within three seconds
  ComPtr<ID3D12PipelineState> stretch_, far_;
  ComPtr<ID3D12PipelineState> smooth_, show_, hand_over_;  // into the window's buffers, into handed_
  // Shown in the game's window in turns: the game's GPU work reads one while the next is drawn.
  // shortcut: nothing waits for that work; more of them if the picture tears.
  static constexpr UINT kHanded = 6;  // two being drawn, up to three the presenter holds
  ComPtr<ID3D12Resource> handed_[kHanded], between_[kHanded];
  ComPtr<ID3D12Resource> bare_;  // the picture before the interface, for the generator
  std::shared_ptr<Coming<NativeGenerator>> generator_;
  bool generated_ = false;  // from the last frame on: it knows that one
  std::chrono::steady_clock::time_point last_generated_;
  UINT next_handed_ = 0;
  bool window_shown_ = false;
  ComPtr<ID3D12Resource> ramp_texture_;
  std::vector<uint32_t> ramp_;  // what ramp_texture_ holds
  std::map<std::array<uint32_t, 4>, Texture> textures_;
  std::deque<Levels> levels_;
  std::unordered_set<uint64_t> upscaled_;  // the textures the pack has; empty while it is off
  std::unordered_set<uint64_t> reliefs_;  // those that have a normal map in the pack
  int pack_ = 0;  // which they are of, see kPacks
  std::map<uint64_t, Maps> maps_;  // by the content hash of the diffuse texture
  std::map<std::array<uint32_t, 5>, float> repeat_sizes_;  // by where the vertices are, and which
  UINT next_slot_ = kFirstFreeSlot;
  std::vector<ComPtr<ID3D12Resource>> uploads_[2];  // until the frame that uses them is done
  std::set<uint32_t> unknown_formats_;
  uint32_t scene_surface_ = 0;  // the last seen
  bool portal_ = false;  // the last frame was of the portal
  std::set<std::array<uint32_t, 3>> figures_before_;  // the skinned meshes of the last frame that was not whole
  std::map<std::array<uint32_t, 4>, NativeShadows::Look> looks_;  // of the things drawn so far, by where their vertices are
  std::set<std::array<uint32_t, 4>> asked_about_;  // those only the shadow map had, see AddUnseenMoving
  std::set<uint64_t> glow_shaders_, portal_glow_shaders_;  // pixel shaders of the bloom's mask, by the hash of the microcode
  ComPtr<ID3D12Resource> no_shadow_, white_, normals_, sky_, sky_depth_;
  ComPtr<ID3D12Resource> solid_depth_;  // of the scene without its sheets of leaves
  NativeShadows shadows_;
  bool has_shadows_ = false;
  float ambient_[4] = {};  // the last seen
  float ambient_light_[3][3] = {};  // the lamps it was seen with
  bool ambient_known_ = false;      // for those
  bool low_sky_ = false;            // see low_sky.h
  bool closed_ = false;             // the level has no sky, as the caverns of Arkus
  bool under_roof_ = false;
  float covered_ = 0;               // 1: in a room of Flynn's ship in flight
  std::chrono::steady_clock::time_point ambient_seen_;
  std::string last_shot_;
  int pictures_ = 0;  // since the last report
  double worst_ms_ = 0;
  float camera_moved_[2] = {};  // in the two frames before
  int camera_stops_ = 0;  // since the last report
  uint64_t poses_ = 0;  // where all things of the last report's frame were, and all their numbers
  size_t whole_draws_ = 0;
  double last_ms_ = 0, whole_ms_ = 0, usual_ms_ = 0;  // the last whole frame, the one before it
  std::chrono::steady_clock::time_point last_report_{};
  // How long the parts of a frame take: the GPU's time stamps, one after each part, and what they add up to since
  // the last report. The first part is the CPU's.
  static constexpr UINT kMostParts = 32;
  std::array<std::atomic<const char*>, kMostParts> parts_done_ = {};  // the third number of progress_: which of these was the last
  void WatchForHang();
  ComPtr<ID3D12QueryHeap> stamps_;
  ComPtr<ID3D12Resource> stamps_read_;
  uint64_t stamp_frequency_ = 1;
  std::vector<const char*> parts_;
  uint64_t last_stamp_ = 0;
  std::map<std::string, double> part_ms_;
  int numbers_pictures_ = 0;
  std::chrono::steady_clock::time_point last_numbers_;
};

#define CHECK(call)                                                                       \
  if (const HRESULT hr = (call); FAILED(hr)) {                                            \
    REXLOG_ERROR("NativeRenderer: line {} failed: {:08X}", __LINE__, uint32_t(hr));        \
    return false;                                                                         \
  }

ComPtr<ID3D12Resource> Renderer::Buffer(UINT64 size, D3D12_HEAP_TYPE heap,
                                        D3D12_RESOURCE_STATES state) {
  D3D12_HEAP_PROPERTIES properties = {heap};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = size;
  desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ComPtr<ID3D12Resource> buffer;
  device_->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                   IID_PPV_ARGS(&buffer));
  return buffer;
}

void Renderer::Barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                       D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier = {};
  barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
  list_->ResourceBarrier(1, &barrier);
}

void Renderer::MakeView(ID3D12Resource* resource, DXGI_FORMAT format, UINT slot, UINT swizzle) {
  D3D12_SHADER_RESOURCE_VIEW_DESC desc = {};
  desc.Format = format;
  desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  desc.Shader4ComponentMapping = swizzle;
  desc.Texture2D.MipLevels = UINT_MAX;  // all there are
  D3D12_CPU_DESCRIPTOR_HANDLE handle = srv_heap_->GetCPUDescriptorHandleForHeapStart();
  handle.ptr += SIZE_T(slot) *
                device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  device_->CreateShaderResourceView(resource, &desc, handle);
}

bool Renderer::Initialize() {
  WNDCLASSW window_class = {};
  window_class.lpfnWndProc = [](HWND window, UINT message, WPARAM w, LPARAM l) -> LRESULT {
    if (message == WM_CLOSE) return ShowWindow(window, SW_MINIMIZE), 0;
    return DefWindowProcW(window, message, w, l);
  };
  window_class.hInstance = GetModuleHandleW(nullptr);
  window_class.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
  window_class.lpszClassName = L"GiantsNativeRenderer";
  RegisterClassW(&window_class);
  RECT rect = {0, 0, 1280, 720};
  AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
  window_ = CreateWindowExW(WS_EX_APPWINDOW, window_class.lpszClassName, L"Giants: native renderer",
                            WS_OVERLAPPEDWINDOW, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                            nullptr, nullptr, window_class.hInstance, nullptr);
  if (!window_) return false;

  ComPtr<IDXGIFactory6> cards;
  ComPtr<IDXGIAdapter1> card;  // the fastest; the first one can be the processor's own
  DXGI_ADAPTER_DESC1 card_desc = {L"the default one"};
  if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&cards))) &&
      SUCCEEDED(cards->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&card)))) {
    card->GetDesc1(&card_desc);
  }
  // To know after a hang whether the graphics card has read what was not there.
  ComPtr<ID3D12DeviceRemovedExtendedDataSettings> after_hang;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&after_hang)))) after_hang->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
  CHECK(D3D12CreateDevice(card.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device_)));
  if (!anti_lag_ready) {
    const HRESULT anti_lag_there = AMD::AntiLag2DX12::Initialize(&anti_lag, device_.Get());
    anti_lag_ready = anti_lag_there == S_OK;
    REXLOG_INFO("NativeRenderer: AMD Anti-Lag 2 is {}there ({:08X})", anti_lag_ready ? "" : "not ", uint32_t(anti_lag_there));
    // With pictures in between the driver has to know which are the game's.
    if (anti_lag_ready) rex::ui::d3d12::BeforeOtherPictureShown([](bool between) { AMD::AntiLag2DX12::SetFrameGenFrameType(&anti_lag, between); });
  }
  if (card_desc.VendorId == 0x10DE && !reflex_ready) {
    reflex_ready = NativeReflexThere(device_.Get());
    REXLOG_INFO("NativeRenderer: NVIDIA Reflex is {}there", reflex_ready ? "" : "not ");
  }
  REXLOG_INFO("NativeRenderer: graphics card {}", std::string(card_desc.Description, card_desc.Description + wcslen(card_desc.Description)));
  D3D12_COMMAND_QUEUE_DESC queue_desc = {};
  CHECK(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)));
  ComPtr<IDXGIFactory4> factory;
  CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
  DXGI_SWAP_CHAIN_DESC1 swap_desc = {};
  swap_desc.Width = kWidth;
  swap_desc.Height = kHeight;
  swap_desc.Format = kColorFormat;
  swap_desc.SampleDesc.Count = 1;
  swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  swap_desc.BufferCount = kBuffers;
  swap_desc.Scaling = DXGI_SCALING_STRETCH;
  swap_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  ComPtr<IDXGISwapChain1> swap_chain;
  CHECK(factory->CreateSwapChainForHwnd(queue_.Get(), window_, &swap_desc, nullptr, nullptr,
                                        &swap_chain));
  CHECK(swap_chain.As(&swap_chain_));

  D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kBuffers + 2 * kPlaces + 4 + kHanded}  /* the normals, the sky, the motion, the bare one */;
  CHECK(device_->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap_)));
  heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 3};
  CHECK(device_->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&dsv_heap_)));
  heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kMaxTextures,
               D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  CHECK(device_->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&srv_heap_)));
  for (UINT i = 0; i < kBuffers; ++i) {
    CHECK(swap_chain_->GetBuffer(i, IID_PPV_ARGS(&targets_[i])));
    device_->CreateRenderTargetView(targets_[i].Get(), nullptr, TargetView(i));
  }
  static_assert(kMaxTextures == 4096, "the size of heap in kPixelShader");
  MakeView(nullptr, DXGI_FORMAT_BC1_UNORM, 0);

  CHECK(device_->CreateDescriptorHeap(
      std::array{D3D12_DESCRIPTOR_HEAP_DESC{D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 18, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE}}.data(),
      IID_PPV_ARGS(&sampler_heap_)));
  MakeSamplers();
  if (!MakeTargets(kWidth, kHeight)) return false;
  has_shadows_ = shadows_.Initialize(device_.Get(), srv_heap_.Get(), kShadowSlots, depth_.Get(), kWidth, kHeight);

  // The constants of the draw, the vertex shader's, the pixel shader's; the vertices; all textures;
  // the samplers; where skinned vertices go.
  D3D12_DESCRIPTOR_RANGE texture_range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaxTextures, 0, 1};
  D3D12_DESCRIPTOR_RANGE sampler_range = {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 9, 0};
  D3D12_ROOT_PARAMETER parameters[8] = {};
  parameters[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;  // old_skinned_
  parameters[7].Descriptor = {1, 0};
  parameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  for (UINT i = 0; i < 3; ++i) {
    parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[i].Descriptor = {i, 0};
  }
  parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  parameters[4].ParameterType = parameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[4].DescriptorTable = {1, &texture_range};
  parameters[5].DescriptorTable = {1, &sampler_range};
  D3D12_ROOT_SIGNATURE_DESC root_desc = {8, parameters};
  ComPtr<ID3DBlob> root_blob, errors;
  CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &root_blob, &errors));
  CHECK(device_->CreateRootSignature(0, root_blob->GetBufferPointer(), root_blob->GetBufferSize(),
                                     IID_PPV_ARGS(&root_signature_)));
  StartKnown();  // needs the root signature
  paint_hdr = rex::ui::d3d12::Hdr();
  if (!MakeShowPipelines()) return false;
  for (auto& allocator : allocators_) {
    CHECK(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
  }
  CHECK(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators_[0].Get(), nullptr,
                                   IID_PPV_ARGS(&list_)));
  CHECK(list_->Close());
  CHECK(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)));
  fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  progress_ = Buffer(12, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
  if (!progress_) return false;
  const D3D12_QUERY_HEAP_DESC stamps = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kMostParts};
  CHECK(device_->CreateQueryHeap(&stamps, IID_PPV_ARGS(&stamps_)));
  CHECK(queue_->GetTimestampFrequency(&stamp_frequency_));
  stamps_read_ = Buffer(2 * kMostParts * 8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
  if (!stamps_read_) return false;
  CHECK(progress_->Map(0, nullptr, reinterpret_cast<void**>(const_cast<uint32_t**>(&progress_data_))));
  WatchForHang();
  REXLOG_INFO("NativeRenderer: window and device ready, {}x{}", kWidth, kHeight);
  return true;
}

bool Renderer::MakeTargets(UINT width, UINT height) {
  width_ = width;
  height_ = height;
  D3D12_HEAP_PROPERTIES default_heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC depth_desc = {};
  depth_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  depth_desc.Width = width_;
  depth_desc.Height = height_;
  depth_desc.DepthOrArraySize = depth_desc.MipLevels = 1;
  depth_desc.Format = DXGI_FORMAT_R32_TYPELESS;
  depth_desc.SampleDesc.Count = 1;
  depth_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
  D3D12_CLEAR_VALUE clear = {DXGI_FORMAT_D32_FLOAT};
  clear.DepthStencil.Depth = 1;
  CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &depth_desc,
                                         D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
                                         IID_PPV_ARGS(depth_.ReleaseAndGetAddressOf())));
  D3D12_DEPTH_STENCIL_VIEW_DESC depth_view = {DXGI_FORMAT_D32_FLOAT, D3D12_DSV_DIMENSION_TEXTURE2D};
  device_->CreateDepthStencilView(depth_.Get(), &depth_view,
                                  DepthView(0));
  {
    D3D12_RESOURCE_DESC desc = depth_desc;
    desc.Width = kWidth;
    desc.Height = kHeight;
    CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                           &clear, IID_PPV_ARGS(final_depth_.ReleaseAndGetAddressOf())));
    device_->CreateDepthStencilView(final_depth_.Get(), &depth_view, DepthView(2));
  }

  depth_desc.Flags = D3D12_RESOURCE_FLAG_NONE;
  CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &depth_desc,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                         IID_PPV_ARGS(scene_depth_.ReleaseAndGetAddressOf())));
  CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &depth_desc,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                         IID_PPV_ARGS(solid_depth_.ReleaseAndGetAddressOf())));
  for (UINT place = 0; place < kPlaces; ++place) {
    D3D12_RESOURCE_DESC desc = depth_desc;
    desc.Format = PaintFormat();
    desc.Width = WidthOf(place);
    desc.Height = HeightOf(place);
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (place == kDone) desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                           IID_PPV_ARGS(copies_[place].ReleaseAndGetAddressOf())));
    CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                           D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                           IID_PPV_ARGS(places_[place].ReleaseAndGetAddressOf())));
    swapped_[place] = false;
    UINT which = place;
    for (ID3D12Resource* picture : {places_[place].Get(), copies_[place].Get()}) {
      device_->CreateRenderTargetView(picture, nullptr, TargetView(kBuffers + which));
      MakeView(picture, PaintFormat(), kPlaceSlots + which);
      which += kPlaces;
    }
  }
  MakeView(scene_depth_.Get(), DXGI_FORMAT_R32_FLOAT, kSceneDepthSlot);
  {
    D3D12_RESOURCE_DESC desc = depth_desc;
    desc.Format = kNormalFormat;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc, kReadable, nullptr,
                                           IID_PPV_ARGS(normals_.ReleaseAndGetAddressOf())));
    device_->CreateRenderTargetView(normals_.Get(), nullptr, TargetView(kNormalsTarget));
    MakeView(normals_.Get(), kNormalFormat, kNormalsSlot);
    desc.Format = kMotionFormat;
    CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc, kReadable, nullptr,
                                           IID_PPV_ARGS(motion_.ReleaseAndGetAddressOf())));
    device_->CreateRenderTargetView(motion_.Get(), nullptr, TargetView(kMotionTarget));
    MakeView(motion_.Get(), kMotionFormat, kMotionSlot);
    desc.Format = PaintFormat();
    desc.Width = kSkySize * 6;
    desc.Height = kSkySize;
    CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc, kReadable, nullptr,
                                           IID_PPV_ARGS(sky_.ReleaseAndGetAddressOf())));
    device_->CreateRenderTargetView(sky_.Get(), nullptr, TargetView(kSkyTarget));
    MakeView(sky_.Get(), PaintFormat(), kSkySlot);
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    CHECK(device_->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                           D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear, IID_PPV_ARGS(sky_depth_.ReleaseAndGetAddressOf())));
    device_->CreateDepthStencilView(sky_depth_.Get(), &depth_view, DepthView(1));
  }
  return true;
}

// By the Xenos clamp modes, u + 3 * v: repeat, mirror, clamp to the edge. The same again for the scene: a smaller
// picture that FSR makes bigger takes its textures as sharp as the big one would, and sharper, as AMD says.
void Renderer::MakeSamplers() {
  D3D12_CPU_DESCRIPTOR_HANDLE handle = sampler_heap_->GetCPUDescriptorHandleForHeapStart();
  for (UINT i = 0; i < 18; ++i) {
    static constexpr D3D12_TEXTURE_ADDRESS_MODE kModes[] = {D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                                                            D3D12_TEXTURE_ADDRESS_MODE_MIRROR,
                                                            D3D12_TEXTURE_ADDRESS_MODE_CLAMP};
    D3D12_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_ANISOTROPIC;
    sampler.MaxAnisotropy = 16;
    sampler.AddressU = kModes[i % 3];
    sampler.AddressV = kModes[i % 9 / 3];
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    if (i >= 9 && upscaler_) sampler.MipLODBias = std::log2(float(width_) / kWidth) - 1;
    device_->CreateSampler(&sampler, handle);
    handle.ptr += device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
  }
}

bool Renderer::MakeShowPipelines() {
  ComPtr<ID3DBlob> errors;
  const std::string source = std::string(kCommon) + kShowShader;
  ComPtr<ID3DBlob> corner, show, smooth, stretch, far_away;
  CHECK(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "Corner", "vs_5_1", 0, 0, &corner, &errors));
  CHECK(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "Show", "ps_5_1", 0, 0, &show, &errors));
  CHECK(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "Smooth", "ps_5_1", 0, 0, &smooth, &errors));
  CHECK(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "Stretch", "ps_5_1", 0, 0, &stretch, &errors));
  CHECK(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "Far", "ps_5_1", 0, 0, &far_away, &errors));
  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
  desc.pRootSignature = root_signature_.Get();
  desc.VS = {corner->GetBufferPointer(), corner->GetBufferSize()};
  desc.PS = {show->GetBufferPointer(), show->GetBufferSize()};
  desc.BlendState.RenderTarget[0].RenderTargetWriteMask = 15;
  desc.SampleMask = UINT_MAX;
  desc.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE};
  desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  desc.NumRenderTargets = 1;
  desc.RTVFormats[0] = kColorFormat;
  desc.SampleDesc.Count = 1;
  CHECK(device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&show_)));
  desc.RTVFormats[0] = HandedFormat();
  CHECK(device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&hand_over_)));
  desc.RTVFormats[0] = PaintFormat();
  desc.PS = {smooth->GetBufferPointer(), smooth->GetBufferSize()};
  CHECK(device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&smooth_)));
  desc.PS = {stretch->GetBufferPointer(), stretch->GetBufferSize()};
  CHECK(device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&stretch_)));
  desc.PS = {far_away->GetBufferPointer(), far_away->GetBufferSize()};
  desc.RTVFormats[0] = kMotionFormat;
  CHECK(device_->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&far_)));
  return true;
}

void Renderer::Rest() {
  Finish();
  rex::ui::d3d12::SetOtherPicture(nullptr);
  if (window_shown_) ShowWindow(window_, SW_HIDE);
  window_shown_ = false;
  old_known_ = false;
}

void Renderer::SwitchSize() {
  const int wanted = std::clamp(REXCVAR_GET(native_renderer_fsr), 0, 4);
  const bool hdr = rex::ui::d3d12::Hdr();
  const bool nvidia = REXCVAR_GET(native_renderer_dlss) && NativeRendererVendor() == 0x10DE, other = nvidia != nvidia_networks;
  if (other) {
    Finish();
    nvidia_networks = nvidia;
    generator_.reset();
    if (regeneration_) shadows_.Regenerate(regeneration_ = false);  // on again below
  }
  if (wanted != fsr_ || hdr != paint_hdr || other) {
    Finish();
    if (hdr != paint_hdr) {
      paint_hdr = hdr;
      pipelines_.clear();
      to_warm_.assign(known_pipelines_.begin(), known_pipelines_.end());
      for (auto& picture : handed_) picture.Reset();
      for (auto& picture : between_) picture.Reset();
      if (!MakeShowPipelines()) REXLOG_ERROR("NativeRenderer: no pipelines for {} colours", hdr ? "HDR" : "SDR");
    }
    fsr_ = wanted;
    static constexpr float kTimes[] = {1, 1, 1.5f, 1.7f, 2};
    UINT width = UINT(kWidth / kTimes[wanted]), height = UINT(kHeight / kTimes[wanted]);
    upscaler_.Release();
    if (!wanted || !upscaler_.Initialize(device_.Get(), width, height, kWidth, kHeight)) {
      width = kWidth;
      height = kHeight;
    }
    if (!MakeTargets(width, height) || (has_shadows_ && !shadows_.Resize(depth_.Get(), width, height))) {
      REXLOG_ERROR("NativeRenderer: no memory for a scene of {}x{}", width, height);
    }
    MakeSamplers();
    old_known_ = false;
    generator_.reset();
  }
  // After it: the networks load on another thread, and only one thing at a time may be asked of AMD's library.
  if (const bool on = REXCVAR_GET(native_renderer_regeneration); has_shadows_ && on != regeneration_) {
    Finish();
    regeneration_ = on;
    shadows_.Regenerate(on);
  }
  if (const bool on = REXCVAR_GET(native_renderer_caching); has_shadows_ && on != caching_) {
    Finish();
    caching_ = on;
    shadows_.Cache(on);
  }
  if (const bool on = REXCVAR_GET(native_renderer_generation) && has_shadows_; on != bool(generator_)) {
    Finish();
    generator_.reset();
    if (on) generator_ = Load<NativeGenerator>(device_.Get(), width_, height_, kWidth, kHeight, HandedFormat(), paint_hdr);
    generated_ = false;
  }
}

bool Renderer::Place(const D3D12_RESOURCE_DESC& desc, ComPtr<ID3D12Resource>& texture) {
  const D3D12_RESOURCE_ALLOCATION_INFO size = device_->GetResourceAllocationInfo(0, 1, &desc);
  if (size.SizeInBytes > kPiece / 4) {
    const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    CHECK(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                           IID_PPV_ARGS(&texture)));
    return true;
  }
  std::lock_guard lock(pieces_mutex_);
  UINT64 at = (piece_used_ + size.Alignment - 1) / size.Alignment * size.Alignment;
  if (!piece_ || at + size.SizeInBytes > kPiece) {
    const D3D12_HEAP_DESC heap = {kPiece, {D3D12_HEAP_TYPE_DEFAULT}, 0, D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES};
    piece_.Reset();
    CHECK(device_->CreateHeap(&heap, IID_PPV_ARGS(&piece_)));
    at = 0;
  }
  CHECK(device_->CreatePlacedResource(piece_.Get(), at, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture)));
  piece_used_ = at + size.SizeInBytes;
  // Direct3D does not keep the heap for the texture.
  static constexpr GUID kItsHeap = {0x5c1e2a51, 0x3b1d, 0x4f0e, {0x9a, 0x61, 0x77, 0x20, 0x4b, 0xd3, 0x18, 0xe5}};
  CHECK(texture->SetPrivateDataInterface(kItsHeap, piece_.Get()));
  return true;
}

// Mapped, and stays so. The caller writes only its own part.
uint8_t* Renderer::PlaceUpload(UINT64 size, ComPtr<ID3D12Resource>& upload, UINT64& offset) {
  uint8_t* mapped = nullptr;
  offset = 0;
  auto make = [&](UINT64 bytes) {
    upload = Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    if (upload && FAILED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) mapped = nullptr;
  };
  if (size > kPiece / 4) {
    make(size);
    return mapped;
  }
  std::lock_guard lock(pieces_mutex_);
  constexpr UINT64 kAlignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
  offset = (upload_piece_used_ + kAlignment - 1) / kAlignment * kAlignment;
  if (!upload_piece_data_ || offset + size > kPiece) {
    make(kPiece);
    upload_piece_ = upload;
    upload_piece_data_ = mapped;
    offset = 0;
    if (!mapped) return nullptr;
  }
  upload = upload_piece_;
  upload_piece_used_ = offset + size;
  return upload_piece_data_ + offset;
}

bool Renderer::Load(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t rows,
                    const std::function<void(uint32_t row, uint8_t* out)>& copy_row,
                    const std::vector<std::vector<uint8_t>>* levels, Loaded& loaded) {
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = UINT16(levels ? levels->size() + 1 : 1);
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  if (!Place(desc, loaded.resource)) return false;
  loaded.format = format;
  loaded.levels.resize(desc.MipLevels);
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT* const footprints = loaded.levels.data();
  const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint = footprints[0];
  UINT level_rows[16];
  UINT64 total, row_bytes[16];
  device_->GetCopyableFootprints(&desc, 0, desc.MipLevels, 0, footprints, level_rows, row_bytes, &total);
  UINT64 offset;
  uint8_t* const mapped = PlaceUpload(total, loaded.upload, offset);
  if (!mapped) return false;
  for (uint32_t y = 0; y < rows; ++y) copy_row(y, mapped + size_t(y) * footprint.Footprint.RowPitch);
  for (UINT level = 1; level < desc.MipLevels; ++level) {
    for (UINT y = 0; y < level_rows[level]; ++y) {
      std::memcpy(mapped + footprints[level].Offset + size_t(y) * footprints[level].Footprint.RowPitch,
                  &(*levels)[level - 1][y * row_bytes[level]], row_bytes[level]);
    }
  }
  for (D3D12_PLACED_SUBRESOURCE_FOOTPRINT& level : loaded.levels) level.Offset += offset;
  return true;
}

void Renderer::Copy(const Loaded& loaded) {
  D3D12_TEXTURE_COPY_LOCATION to = {loaded.resource.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  D3D12_TEXTURE_COPY_LOCATION from = {loaded.upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
  for (UINT level = 0; level < loaded.levels.size(); ++level) {
    to.SubresourceIndex = level;
    from.PlacedFootprint = loaded.levels[level];
    list_->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  }
  Barrier(loaded.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
          D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  uploads_[turn_].push_back(loaded.upload);
}

bool Renderer::Upload(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t rows,
                      const std::function<void(uint32_t row, uint8_t* out)>& copy_row, ComPtr<ID3D12Resource>& resource) {
  Loaded loaded;
  if (!Load(format, width, height, rows, copy_row, nullptr, loaded)) return false;
  Copy(loaded);
  resource = std::move(loaded.resource);
  return true;
}

const Maps& Renderer::MapsOf(uint64_t content) {
  static const Maps none;
  constexpr size_t kReadAtOnce = 8;
  if (const auto known = maps_.find(content); known != maps_.end()) return known->second;
  if (!reading_maps_.contains(content)) {
    if (reading_maps_.size() >= kReadAtOnce) return none;
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.gmat", static_cast<unsigned long long>(content));
    reading_maps_.emplace(content, std::async(std::launch::async, [path = OfTheGame(REXCVAR_GET(native_renderer_maps)) / name] {
      MapsFile read = {};
      FILE* file = _wfopen(path.c_str(), L"rb");
      if (!file) return read;
      auto& header = read.header;
      bool good = std::fread(&header, sizeof(header), 1, file) == 1 &&
                  !std::memcmp(header.magic, "GMAT", 4) && header.width && header.height &&
                  header.width <= 4096 && header.height <= 4096;
      if (good) {
        read.pixels.resize(size_t(header.width) * header.height * 4);
        good = std::fread(read.pixels.data(), read.pixels.size(), 1, file) == 1;
      }
      std::fclose(file);
      if (!good) {
        REXLOG_WARN("NativeRenderer: can't use {}", path.string());
        read.pixels.clear();
      }
      return read;
    }));
  }
  return none;
}

// Those that are read by now, whether they are still in the picture or not. Not waited for in the first picture of a
// place either: hundreds of files, one after another, are a freeze.
void Renderer::TakeMaps() {
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
  for (auto it = reading_maps_.begin(); it != reading_maps_.end();) {
    if (it->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      ++it;
      continue;
    }
    KeepMaps(it->first, it->second.get());
    it = reading_maps_.erase(it);
    if (std::chrono::steady_clock::now() > until) break;  // a new place brings dozens, of up to 64 MB
  }
}

void Renderer::KeepMaps(uint64_t content, const MapsFile& read) {
  const auto& header = read.header;
  const std::vector<uint8_t>& pixels = read.pixels;
  Maps& maps = maps_[content];
  if (pixels.empty() || next_slot_ >= kMaxTextures) return;
  const size_t pitch = size_t(header.width) * 4;
  if (!Upload(DXGI_FORMAT_R8G8B8A8_UNORM, header.width, header.height, header.height,
                       [&](uint32_t y, uint8_t* out) { std::memcpy(out, &pixels[y * pitch], pitch); },
                       maps.resource)) {
    REXLOG_WARN("NativeRenderer: can't use the maps of {:016x}", content);
    return;
  }
  maps.slot = next_slot_++;
  maps.water = header.kind == 2;
  maps.glows = header.kind == 3;
  maps.shines = header.kind == 8;
  maps.feathers = header.kind == 9;
  for (int k = 0; k < 3 && header.kind == 10; ++k) maps.own_light[k] = pixels[k] / 8.0f;
  if (header.kind > 3 && header.kind < 8) maps.shiny = header.kind - 3;
  uint64_t metal = 0;
  for (size_t i = 2; i < pixels.size(); i += 4) metal += pixels[i];
  maps.metal = header.kind < 2 ? float(metal) / (255.0f * header.width * header.height) : 0;
  for (int k = 0; k < 3; ++k) maps.glow[k] = std::pow(2 * pixels[k] / 255.0f, 2.2f);  // shown twice as bright
  // Deeper reliefs are the slow rise of whole shapes, which the meshes have already.
  const float texels = std::min(header.texels, 0.06f * std::min(header.width, header.height));
  maps.relief[0] = texels / header.width;
  maps.relief[1] = texels / header.height;
  bool parts = false;
  for (size_t i = 3; i < pixels.size() && !parts; i += 4) parts = pixels[i] < 255;
  if (parts) {
    const uint32_t step = std::max(1u, std::max(header.width, header.height) / 256);
    maps.parts.width = (header.width + step - 1) / step;
    maps.parts.height = (header.height + step - 1) / step;
    maps.parts.texels.resize(size_t(maps.parts.width) * maps.parts.height);
    for (size_t i = 0; i < pixels.size() / 4; ++i) {
      uint8_t& most = maps.parts.texels[i / header.width / step * maps.parts.width + i % header.width / step];
      most = std::max(most, uint8_t(255 - pixels[i * 4 + 3]));
    }
  }
  uint64_t sum = 0;
  for (size_t i = 1; i < pixels.size(); i += 4) sum += pixels[i];
  maps.roughness = float(sum) / (255.0f * header.width * header.height);
  MakeView(maps.resource.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, maps.slot);
}

UINT Renderer::TextureSlot(const uint32_t fetch[6], uint64_t* content_out, bool* solid_out, bool levels) {
  if (!fetch[0]) return 0;
  const TextureInfo info(fetch);
  if (info.format == DXGI_FORMAT_UNKNOWN) {
    if (unknown_formats_.insert(fetch[1] & 0x3F).second) {
      REXLOG_WARN("NativeRenderer: texture not supported: format {}, dimension {}", fetch[1] & 0x3F,
                  (fetch[5] >> 9) & 3);
    }
    return 0;
  }
  const uint64_t content = info.Content();
  if (content_out) *content_out = content;
  // Xenos and D3D12 number the sources of a swizzle alike.
  const uint32_t swizzle = (fetch[3] >> 1) & 0xFFF;
  Texture& texture = textures_[{fetch[0], fetch[1], fetch[2], swizzle}];
  if (texture.resource && texture.content == content) {
    if (solid_out) *solid_out = texture.solid;
    return texture.slot;
  }
  const auto began = std::chrono::steady_clock::now();
  // The game may change a texture while this frame's draws are recorded: the ones before use the old.
  if (texture.resource) {
    Finish();  // its slot is about to change
    uploads_[turn_].push_back(std::move(texture.resource));
  }
  if (!texture.slot) texture.slot = next_slot_++;
  // Block-compressed textures must be whole blocks in size.
  if (texture.slot >= kMaxTextures ||
      !Upload(info.format, info.columns * info.block, info.rows * info.block, info.rows,
              [&](uint32_t y, uint8_t* out) { info.CopyRow(y, out); }, texture.resource)) {
    return 0;
  }
  ++loaded_;
  loading_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
  texture.content = content;
  texture.solid = false;
  if (info.format == DXGI_FORMAT_BC3_UNORM && info.width <= 512 && info.height <= 512) {
    std::vector<uint8_t> row(size_t(info.columns) * 16);
    uint32_t soft = 0, full = 0;
    for (uint32_t y = 0; y < info.rows; ++y) {
      info.CopyRow(y, row.data());
      for (uint32_t x = 0; x < info.columns; ++x) {
        // Two alphas, then 3 bits a pixel: one of them or a mix.
        uint64_t bits;
        std::memcpy(&bits, &row[x * 16], 8);
        const uint32_t first = bits & 0xFF, second = bits >> 8 & 0xFF, mixes = first > second ? 7 : 5;
        for (int pixel = 0; pixel < 16; ++pixel) {
          const uint32_t code = bits >> (16 + pixel * 3) & 7;
          const uint32_t alpha = code == 0   ? first
                                 : code == 1 ? second
                                 : code > mixes ? (code == 6 ? 0 : 255)
                                             : ((mixes + 1 - code) * first + (code - 1) * second) / mixes;
          soft += alpha > 40 && alpha < 215;
          full += alpha >= 215;
        }
      }
    }
    texture.solid = full * 5 > info.rows * info.columns * 16 && soft * 4 < full;
  }
  texture.light = {};
  if (info.format == DXGI_FORMAT_BC1_UNORM) {
    // The two colours each block mixes its own from, 5, 6 and 5 bits. In greys they are up to 1.3 of 255 apart, by rounding.
    std::vector<uint8_t> row(size_t(info.columns) * info.bytes);
    LightPicture light = {info.columns, info.rows, {}};
    light.colors.reserve(size_t(info.columns) * info.rows);
    float apart = 0;
    for (uint32_t y = 0; y < info.rows; ++y) {
      info.CopyRow(y, row.data());
      for (uint32_t x = 0; x < info.columns; ++x) {
        uint16_t ends[2];
        std::memcpy(ends, &row[x * info.bytes], 4);
        const float r = ((ends[0] >> 11) + (ends[1] >> 11)) / 62.0f, g = ((ends[0] >> 5 & 63) + (ends[1] >> 5 & 63)) / 126.0f, b = ((ends[0] & 31) + (ends[1] & 31)) / 62.0f;
        apart += std::max({r, g, b}) - std::min({r, g, b});
        light.colors.push_back({r, g, b});
      }
    }
    if (apart * 255 > 2.0f * info.rows * info.columns) texture.light = std::move(light);
  }
  if (solid_out) *solid_out = texture.solid;
  MakeView(texture.resource.Get(), info.format, texture.slot,
           swizzle | D3D12_SHADER_COMPONENT_MAPPING_ALWAYS_SET_BIT_AVOIDING_ZEROMEM_MISTAKES);
  if (info.block == 4 && upscaled_.contains(content)) {
    char name[24];
    std::snprintf(name, sizeof(name), "%016llx.dds", static_cast<unsigned long long>(content));
    Levels& waits = levels_.emplace_back(Levels{{fetch[0], fetch[1], fetch[2], swizzle}, content});
    waits.swizzle = swizzle;
    waits.file = kPacks[pack_] / std::filesystem::path(name);
  } else if (levels && info.block == 4) {
    Levels& waits = levels_.emplace_back(Levels{{fetch[0], fetch[1], fetch[2], swizzle}, content, info.format,
                                                info.columns * 4, info.rows * 4, swizzle});
    const size_t pitch = size_t(info.columns) * info.bytes;
    waits.base.resize(pitch * info.rows);
    for (uint32_t y = 0; y < info.rows; ++y) info.CopyRow(y, &waits.base[y * pitch]);
  }
  return texture.slot;
}

// Shows the game's own textures or those of the pack, when the setting changed.
UINT Renderer::ReliefOf(uint64_t content) {
  if (!reliefs_.contains(content)) return 0;
  const std::array<uint32_t, 4> key = {uint32_t(content), uint32_t(content >> 32), UINT32_MAX, 0};  // no texture of the game's
  Texture& texture = textures_[key];
  if (texture.content == content) return texture.resource ? texture.slot : 0;
  if (!texture.slot && next_slot_ >= kMaxTextures) return 0;
  if (!texture.slot) texture.slot = next_slot_++;
  texture.content = content;
  char name[24];
  std::snprintf(name, sizeof(name), "%016llx.dds", static_cast<unsigned long long>(content));
  Levels& waits = levels_.emplace_back(Levels{key, content});
  waits.swizzle = 0x688;  // as it is
  waits.file = kPacks[pack_].parent_path() / "normals" / name;
  return texture.resource ? texture.slot : 0;
}

void Renderer::SwitchTextures() {
  const int pack = std::clamp(REXCVAR_GET(native_renderer_upscaled), 0, 2);
  if (pack == pack_) return;
  pack_ = pack;
  auto list = [&](const std::filesystem::path& folder, auto& found) {
    found.clear();
    std::error_code none;
    for (std::filesystem::directory_iterator it(folder, none), end; pack_ && !none && it != end; it.increment(none)) {
      if (it->path().extension() == L".dds") found.insert(std::wcstoull(it->path().stem().c_str(), nullptr, 16));
    }
  };
  list(kPacks[pack_], upscaled_);
  list(kPacks[pack_].parent_path() / "normals", reliefs_);
  levels_.clear();
  for (auto& [key, texture] : textures_) texture.content = 0;  // loaded anew where it is drawn next
  REXLOG_INFO("NativeRenderer: {} upscaled textures, {} normal maps", upscaled_.size(), reliefs_.size());
}

void Renderer::MakeLevels() {
  constexpr int kAtOnce = 4;
  int running = 0;
  // The rest waits for the next picture: a new place brings many textures of up to 45 MB, and all at once are a hitch.
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
  for (auto it = levels_.begin(); it != levels_.end();) {
    Levels& one = *it;
    const mip_levels::Kind kind = one.format == DXGI_FORMAT_BC1_UNORM   ? mip_levels::Kind::kBc1
                                  : one.format == DXGI_FORMAT_BC2_UNORM ? mip_levels::Kind::kBc2
                                                                        : mip_levels::Kind::kBc3;
    if (!one.made.valid()) {
      if (running == kAtOnce) break;  // those after it wait too
      one.made = std::async(std::launch::async, [this, kind, format = one.format, width = one.width, height = one.height,
                                                 base = std::move(one.base), file = one.file]() mutable {
        Picture picture;
        if (!file.empty()) {
          picture = ReadDds(file);
        } else {
          auto levels = mip_levels::Make(kind, width, height, base);
          picture = {format, width, height, std::move(base), std::move(levels)};
        }
        Loaded loaded;
        const size_t pitch = size_t(picture.width / 4) * (picture.format == DXGI_FORMAT_BC1_UNORM ? 8 : 16);
        if (picture.format == DXGI_FORMAT_UNKNOWN ||
            !Load(picture.format, picture.width, picture.height, picture.height / 4,
                  [&](uint32_t y, uint8_t* out) { std::memcpy(out, &picture.base[y * pitch], pitch); }, &picture.levels, loaded)) {
          return Loaded{};
        }
        return loaded;
      });
    }
    if (one.made.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      ++running;
      ++it;
      continue;
    }
    const Loaded loaded = one.made.get();
    if (loaded.format == DXGI_FORMAT_UNKNOWN) REXLOG_WARN("NativeRenderer: can't use {}", one.file.string());
    // The game may have put another texture there by now.
    const auto texture = textures_.find(one.key);
    if (loaded.format != DXGI_FORMAT_UNKNOWN && texture != textures_.end() && texture->second.content == one.content &&
        (texture->second.resource || one.key[2] == UINT32_MAX)) {
      Copy(loaded);
      Finish();
      texture->second.resource = loaded.resource;
      MakeView(texture->second.resource.Get(), loaded.format, texture->second.slot,
               one.swizzle | D3D12_SHADER_COMPONENT_MAPPING_ALWAYS_SET_BIT_AVOIDING_ZEROMEM_MISTAKES);
    }
    it = levels_.erase(it);
    if (std::chrono::steady_clock::now() > until) break;
  }
}

void Renderer::SaveShot(const std::string& path, ID3D12Resource* readback, UINT row_pitch) {
  uint8_t* pixels;
  if (FAILED(readback->Map(0, nullptr, reinterpret_cast<void**>(&pixels)))) return;
  if (FILE* file = std::fopen(path.c_str(), "wb")) {
    BITMAPFILEHEADER header = {0x4D42, 54 + kWidth * kHeight * 4, 0, 0, 54};
    BITMAPINFOHEADER info = {40, LONG(kWidth), -LONG(kHeight), 1, 32};
    std::fwrite(&header, sizeof(header), 1, file);
    std::fwrite(&info, sizeof(info), 1, file);
    std::vector<uint8_t> row(kWidth * 4);
    for (UINT y = 0; y < kHeight; ++y) {
      std::memcpy(row.data(), pixels + size_t(y) * row_pitch, row.size());
      for (size_t x = 0; x < row.size(); x += 4) std::swap(row[x], row[x + 2]);
      std::fwrite(row.data(), row.size(), 1, file);
    }
    std::fclose(file);
    REXLOG_INFO("NativeRenderer: saved {}", path);
  } else {
    REXLOG_WARN("NativeRenderer: can't write {}", path);
  }
  readback->Unmap(0, nullptr);
}

D3D12_COMPARISON_FUNC Compare(uint32_t xenos) {
  // The same order: never, less, equal, less or equal, greater, not equal, greater or equal, always.
  return D3D12_COMPARISON_FUNC(xenos + 1);
}

// Alpha factors take the alpha variants of the colour ones.
D3D12_BLEND Factor(uint32_t xenos, bool alpha) {
  switch (xenos) {
    case 0: return D3D12_BLEND_ZERO;
    case 4: return alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
    case 5: return alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
    case 6: return D3D12_BLEND_SRC_ALPHA;
    case 7: return D3D12_BLEND_INV_SRC_ALPHA;
    case 8: return alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
    case 9: return alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
    case 10: return D3D12_BLEND_DEST_ALPHA;
    case 11: return D3D12_BLEND_INV_DEST_ALPHA;
    case 12: case 14: return D3D12_BLEND_BLEND_FACTOR;
    case 13: case 15: return D3D12_BLEND_INV_BLEND_FACTOR;
    case 16: return D3D12_BLEND_SRC_ALPHA_SAT;
    default: return D3D12_BLEND_ONE;
  }
}

D3D12_BLEND_OP BlendOperation(uint32_t xenos) {
  switch (xenos) {
    case 1: return D3D12_BLEND_OP_SUBTRACT;
    case 2: return D3D12_BLEND_OP_MIN;
    case 3: return D3D12_BLEND_OP_MAX;
    case 4: return D3D12_BLEND_OP_REV_SUBTRACT;
    default: return D3D12_BLEND_OP_ADD;
  }
}

uint64_t Hash(const std::vector<uint32_t>& words) {
  uint64_t hash = 14695981039346656037ull;
  for (uint32_t word : words) hash = (hash ^ word) * 1099511628211ull;
  return hash;
}

uint64_t Renderer::ShaderKey(const std::vector<uint32_t>& microcode, Stage stage, const uint32_t booleans[8]) {
  uint64_t key = Hash(microcode);
  auto [used, first] = booleans_of_.try_emplace(key);
  if (first) used->second = ShaderBooleans(microcode);
  for (uint32_t index : used->second) {
    key = (key ^ ((booleans[index / 32] >> (index % 32)) & 1)) * 1099511628211ull;
  }
  if (stage == kSkin) key = (key ^ 0x736B696E) * 1099511628211ull;
  return key;
}

bool Renderer::Start(const std::vector<uint32_t>& microcode, Stage stage, const uint32_t booleans[8]) {
  const uint64_t key = ShaderKey(microcode, stage, booleans);
  if (shaders_.contains(key) || compiled_.contains(key)) return false;
  compiled_[key] = std::async(std::launch::async, [microcode, stage, words = Words(booleans), device = device_, root = root_signature_] {
    // The game comes first.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    Compiled compiled = Compile(microcode, stage, words);
    if (compiled.code && stage == kSkin) {
      D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
      desc.pRootSignature = root.Get();
      desc.CS = {compiled.code->GetBufferPointer(), compiled.code->GetBufferSize()};
      if (FAILED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&compiled.skin)))) compiled.error = "no pipeline";
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    return compiled;
  });
  return true;
}

// The game's shaders that were ever seen, one after another: the stage, the booleans, the length, the words.
std::filesystem::path KnownShaders() {
  const std::string folder = REXCVAR_GET(native_renderer_shaders);
  return folder.empty() ? std::filesystem::path() : OfTheGame(folder) / "known.bin";
}

std::filesystem::path KnownPipelines() {
  const std::string folder = REXCVAR_GET(native_renderer_shaders);
  return folder.empty() ? std::filesystem::path() : OfTheGame(folder) / "pipelines.bin";
}

void Renderer::StartKnown() {
  const std::filesystem::path path = KnownShaders();
  FILE* file = path.empty() ? nullptr : _wfopen(path.c_str(), L"rb");
  if (!file) return;
  uint32_t head[10];
  size_t read;
  bool whole = true;
  while (whole && (read = std::fread(head, 4, 10, file)) != 0) {
    whole = read == 10 && head[0] <= kSkin && head[9] && head[9] < 0x10000;
    std::vector<uint32_t> microcode(whole ? head[9] : 0);
    whole = whole && std::fread(microcode.data(), 4, microcode.size(), file) == microcode.size();
    if (whole && (head[0] != kSkin || has_shadows_)) Start(microcode, Stage(head[0]), head + 1);
  }
  std::fclose(file);
  std::error_code error;
  if (!whole) std::filesystem::remove(path, error);  // it fills again
  if (FILE* pipelines = _wfopen(KnownPipelines().c_str(), L"rb")) {
    PipelineParts parts;
    while (std::fread(&parts, sizeof(parts), 1, pipelines) == 1) {
      if (parts[3] <= uint64_t(Output::kNormalsSeen)) known_pipelines_.insert(parts);
    }
    std::fclose(pipelines);
    to_warm_.assign(known_pipelines_.begin(), known_pipelines_.end());
  }
  REXLOG_INFO("NativeRenderer: {} shaders and {} pipelines known from earlier runs", compiled_.size(), known_pipelines_.size());
}

void Renderer::WarmPipelines() {
  constexpr int kAtOnce = 4;
  const bool wait = std::exchange(wait_, false);
  const size_t pending = pending_;
  auto shader = [&](uint64_t key, Stage stage, bool& gone) -> const Shader* {
    if (const auto it = shaders_.find(key); it != shaders_.end()) return &it->second;
    const auto it = compiled_.find(key);
    if (it == compiled_.end()) gone = true;
    else if (it->second.wait_for(std::chrono::seconds(0)) == std::future_status::ready) return &Finished(key, stage);
    return nullptr;
  };
  for (size_t tries = std::min<size_t>(to_warm_.size(), 32); tries && making_ < kAtOnce; --tries) {
    const PipelineParts parts = to_warm_.front();
    to_warm_.pop_front();
    bool gone = false;
    const Shader* const vertex = shader(parts[4], kVertex, gone);
    const Shader* const pixel = shader(parts[5], kPixel, gone);
    if (gone) continue;
    if (!vertex || !pixel) {
      to_warm_.push_back(parts);
      continue;
    }
    if (!vertex->code || !pixel->code) continue;
    CapturedDraw like = {};
    like.depth_control = uint32_t(parts[0]) & 0x76;
    like.mode_control = uint32_t(parts[0]) >> 8;
    like.index_data = {0};  // a mesh's, see DepthState
    like.blend_control = uint32_t(parts[1]);
    like.color_mask = uint32_t(parts[2]);
    Pipeline(like, *vertex, *pixel, Output(parts[3]));
    if (to_warm_.empty()) REXLOG_INFO("NativeRenderer: the pipelines of earlier runs are made");
  }
  wait_ = wait;
  pending_ = pending;
}

void Renderer::Precompile(const std::vector<CapturedDraw>& draws, const std::function<bool(const CapturedDraw&)>& drawn) {
  std::vector<uint32_t> added;
  auto add = [&](const std::vector<uint32_t>& microcode, Stage stage, const uint32_t booleans[8]) {
    if (!Start(microcode, stage, booleans)) return;
    added.push_back(stage);
    added.insert(added.end(), booleans, booleans + 8);
    added.push_back(uint32_t(microcode.size()));
    added.insert(added.end(), microcode.begin(), microcode.end());
  };
  for (const CapturedDraw& draw : draws) {
    if (!drawn(draw)) continue;
    add(draw.vertex_shader, kVertex, draw.booleans);
    add(draw.pixel_shader, kPixel, draw.booleans);
    const bool skinned = std::any_of(draw.format.elements.begin(), draw.format.elements.end(),
                                     [](const auto& element) { return element.usage == 6; });
    if (skinned && has_shadows_) add(draw.vertex_shader, kSkin, draw.booleans);
  }
  const std::filesystem::path path = KnownShaders();
  if (added.empty() || path.empty()) return;
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (FILE* file = _wfopen(path.c_str(), L"ab")) {
    std::fwrite(added.data(), 4, added.size(), file);
    std::fclose(file);
  }
}

const Renderer::Shader& Renderer::ShaderOf(const std::vector<uint32_t>& microcode, Stage stage,
                                           const uint32_t booleans[8]) {
  const uint64_t key = ShaderKey(microcode, stage, booleans);
  if (const auto it = shaders_.find(key); it != shaders_.end()) return it->second;
  Start(microcode, stage, booleans);
  const auto ready = compiled_.find(key);
  if (!wait_ && ready->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
    static const Shader none;
    ++pending_;
    return none;
  }
  return Finished(key, stage);
}

const Renderer::Shader& Renderer::Finished(uint64_t key, Stage stage) {
  const auto ready = compiled_.find(key);
  WaitFor(ready->second);
  const Compiled compiled = ready->second.get();
  compiled_.erase(ready);
  Shader& shader = shaders_[key];
  shader.number = shaders_.size();
  shader.key = key;
  const TranslatedShader& translated = compiled.translated;
  shader.code = compiled.code;
  shader.textures = translated.textures;
  shader.streams = translated.streams;
  shader.lights = translated.lights;
  shader.lit = translated.lit;
  shader.shines = translated.shines;
  shader.tint = TintOf(translated.code);
  shader.second = SecondOf(translated.code);
  shader.writes_depth = translated.writes_depth;
  std::string error = compiled.error;
  shader.skin = compiled.skin;
  if (!error.empty()) {
    REXLOG_WARN("NativeRenderer: {} shader {:016X} not translated, its draws are missing: {}",
                stage == kPixel ? "pixel" : "vertex", key, error);
  }
  return shader;
}

// How a draw tests depth and, in the bits above, which sides of its triangles the game leaves out: bit 8 the front, 9 the
// back, 10 set where the front turns clockwise. Not for what has no indices: rectangles and sprites, whose triangles are
// ours and turn either way. Nor for the sky, which is painted mirrored too, for the light: see where kSkyTarget is drawn.
uint32_t DepthState(const CapturedDraw& draw) {
  return (draw.depth_control & 0x76) | (draw.index_data.empty() || draw.depth_offset > kSkyDepth ? 0 : (draw.mode_control & 7) << 8);
}

ID3D12PipelineState* Renderer::Pipeline(const CapturedDraw& draw, const Shader& vertex,
                                        const Shader& pixel, Output output) {
  const bool color = output == Output::kColor || output == Output::kColorSeen, alone = output == Output::kDepth;
  const bool seen = output == Output::kColorSeen || output == Output::kNormalsSeen;
  // What has normals to write has depth too, even where the game leaves it out.
  const uint32_t sides = DepthState(draw) & 0x700,
                 depth = sides | (seen ? 0x22 : (draw.depth_control & (output == Output::kMotion ? 0x72 : 0x76)) | (output == Output::kNormals ? 4 : 0)),
                 blend = color ? draw.blend_control & 0x1FFF1FFF : 0x00010001,
                 mask = color ? draw.color_mask & 15 : alone ? 32 : output == Output::kMotion ? 16 : 31;
  auto [it, added] = pipelines_.try_emplace({depth, blend, mask, vertex.number, alone ? SIZE_MAX : pixel.number});
  auto made = [&]() -> ID3D12PipelineState* {
    if (wait_ || it->second.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      WaitFor(it->second);
      return it->second.get().Get();
    }
    ++pending_;
    return nullptr;
  };
  if (!added) return made();
  const PipelineParts parts = {DepthState(draw), draw.blend_control & 0x1FFF1FFFu, draw.color_mask & 15u,
                               uint64_t(output), vertex.key, pixel.key};
  if (const auto path = KnownPipelines(); known_pipelines_.insert(parts).second && !path.empty()) {
    if (FILE* file = _wfopen(path.c_str(), L"ab")) {
      std::fwrite(&parts, sizeof(parts), 1, file);
      std::fclose(file);
    }
  }
  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
  desc.pRootSignature = root_signature_.Get();
  desc.VS = {vertex.code->GetBufferPointer(), vertex.code->GetBufferSize()};
  if (!alone) desc.PS = {pixel.code->GetBufferPointer(), pixel.code->GetBufferSize()};
  D3D12_RENDER_TARGET_BLEND_DESC& target = desc.BlendState.RenderTarget[0];
  target.BlendEnable = blend != 0x00010001;  // source * 1 + destination * 0
  target.SrcBlend = Factor(blend & 31, false);
  target.BlendOp = BlendOperation((blend >> 5) & 7);
  target.DestBlend = Factor((blend >> 8) & 31, false);
  target.SrcBlendAlpha = Factor((blend >> 16) & 31, true);
  target.BlendOpAlpha = BlendOperation((blend >> 21) & 7);
  target.DestBlendAlpha = Factor((blend >> 24) & 31, true);
  target.RenderTargetWriteMask = UINT8(mask & 15);
  desc.BlendState.IndependentBlendEnable = !color;
  desc.BlendState.RenderTarget[1].RenderTargetWriteMask = 15;
  desc.SampleMask = UINT_MAX;
  desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  // D3D12 can leave out one side only; what leaves out both is not there at all, and nothing seen does so.
  desc.RasterizerState.CullMode = sides & 0x200 ? D3D12_CULL_MODE_BACK : sides & 0x100 ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_NONE;
  desc.RasterizerState.FrontCounterClockwise = !(sides & 0x400);
  desc.RasterizerState.DepthClipEnable = TRUE;
  desc.DepthStencilState.DepthEnable = (depth >> 1) & 1;
  desc.DepthStencilState.DepthWriteMask =
      (depth >> 2) & 1 ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
  desc.DepthStencilState.DepthFunc = Compare((depth >> 4) & 7);
  desc.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF;
  desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  desc.NumRenderTargets = color ? 1 : 2;
  desc.RTVFormats[0] = color ? PaintFormat() : kNormalFormat;
  if (!color) desc.RTVFormats[1] = kMotionFormat;
  if (alone) {
    desc.NumRenderTargets = 0;
    desc.RTVFormats[0] = desc.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
  }
  desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
  desc.SampleDesc.Count = 1;
  ++making_;
  it->second = std::async(std::launch::async, [=, this, wait = wait_, device = device_, root = root_signature_, code = vertex.code, paint = pixel.code] {
    if (!wait) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);  // the game comes first
    ComPtr<ID3D12PipelineState> pipeline;
    if (FAILED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline)))) {
      REXLOG_ERROR("NativeRenderer: no pipeline for depth {:08X} blend {:08X} mask {:X}", depth, blend, mask);
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);  // Windows may use the thread again
    --making_;
    return pipeline;
  }).share();
  return made();
}

// The frame's draws as they were captured, for offline study: "GNF4", the draw count, then for each
// draw its header words, matrices, elements, constants, shaders, vertices (big-endian) and indices;
// after the draws the textures they use, base level, untiled.
void SaveFrame(const std::string& path, const CapturedFrame& frame) {
  FILE* file = std::fopen(path.c_str(), "wb");
  if (!file) return;
  auto write = [&](const void* data, size_t bytes) { std::fwrite(data, 1, bytes, file); };
  const uint32_t head[2] = {0x34464E47, uint32_t(frame.draws.size())};
  write(head, sizeof(head));
  for (const CapturedDraw& draw : frame.draws) {
    const uint32_t words[] = {draw.format.stride, uint32_t(draw.format.elements.size()),
                              uint32_t(draw.vertex_data.size()), uint32_t(draw.index_data.size()),
                              draw.vertex_count, draw.primitive_count, draw.first_index,
                              draw.index_count, draw.primitive_type, draw.depth_control,
                              draw.blend_control, draw.color_control, draw.mode_control,
                              draw.color_mask, draw.surface_info, draw.color_info,
                              draw.format.first_stream_stride,
                              uint32_t(draw.vertex_shader.size()),
                              uint32_t(draw.pixel_shader.size())};
    write(words, sizeof(words));
    write(&draw.alpha_ref, 4);
    write(draw.projection, 64);
    write(draw.view, 64);
    write(draw.model, 64);
    write(draw.fetch_constants.data(), draw.fetch_constants.size() * 4);
    write(draw.booleans, sizeof(draw.booleans));
    write(&draw.depth_scale, 4);
    write(&draw.depth_offset, 4);
    for (const auto& element : draw.format.elements) {
      const uint32_t e[4] = {element.type, element.usage, element.usage_index, element.offset};
      write(e, sizeof(e));
    }
    write(draw.constants.data(), draw.constants.size() * 4);
    write(draw.vertex_shader.data(), draw.vertex_shader.size() * 4);
    write(draw.pixel_shader.data(), draw.pixel_shader.size() * 4);
    write(draw.vertex_data.data(), draw.vertex_data.size());
    write(draw.index_data.data(), draw.index_data.size() * 2);
  }
  // Each: fetch constant, DXGI format, width, height, bytes per row of blocks, rows, then the rows.
  std::set<std::array<uint32_t, 6>> written;
  std::vector<uint8_t> row;
  for (const CapturedDraw& draw : frame.draws) {
    for (const auto& fetch : draw.texture_fetch) {
      std::array<uint32_t, 6> key;
      std::copy(fetch, fetch + 6, key.begin());
      if ((fetch[0] & 3) != 2 || !written.insert(key).second) continue;
      const TextureInfo info(fetch);
      if (info.format == DXGI_FORMAT_UNKNOWN) continue;
      const uint32_t words[5] = {uint32_t(info.format), info.width, info.height,
                                 info.columns * info.bytes, info.rows};
      write(fetch, 24);
      write(words, sizeof(words));
      row.assign(words[3], 0);
      for (uint32_t y = 0; y < info.rows; ++y) {
        info.CopyRow(y, row.data());
        write(row.data(), row.size());
      }
    }
  }
  std::fclose(file);
}

// Says in the log what the graphics card was at when it is lost. On a thread of its own, for the whole run: the game ends
// within a millisecond of that. shortcut: when it is faster than this thread the log has nothing; the SDK would have to wait.
void Renderer::WatchForHang() {
  const HANDLE lost = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!lost || FAILED(fence_->SetEventOnCompletion(UINT64_MAX, lost))) return;
  std::thread([this, lost, device = device_, fence = fence_, progress = progress_, data = progress_data_] {
    WaitForSingleObject(lost, INFINITE);
    const uint32_t part = data[2];
    const char* const name = part < parts_done_.size() ? parts_done_[part].load() : nullptr;
    REXLOG_ERROR("NativeRenderer: the graphics card is lost ({:08X}); done was \"{}\" (part {}), draw {} begun, {} done", uint32_t(device->GetDeviceRemovedReason()),
                 name ? name : "", part, uint32_t(data[0]), uint32_t(data[1]));
    ComPtr<ID3D12DeviceRemovedExtendedData> after;
    D3D12_DRED_PAGE_FAULT_OUTPUT fault = {};
    if (FAILED(device.As(&after)) || FAILED(after->GetPageFaultAllocationOutput(&fault)) || !fault.PageFaultVA) return;
    REXLOG_ERROR("NativeRenderer: it read at {:016X}, where there is {}", fault.PageFaultVA,
                 fault.pHeadRecentFreedAllocationNode ? "something just freed" : fault.pHeadExistingAllocationNode ? "something" : "nothing");
  }).detach();
}

void Renderer::Finish(size_t left) {
  HandOverDone();
  if (submitted_.size() <= left) return;
  const CapturedFrame& frame = *submitted_.front().frame;
  fence_->SetEventOnCompletion(submitted_.front().fence, fence_event_);
  // Windows resets the GPU, and the game ends with it, after 2 s.
  if (WaitForSingleObject(fence_event_, 500) == WAIT_TIMEOUT) {
    REXLOG_ERROR("NativeRenderer: the GPU hangs on frame {}: draw {} begun, {} done, of {}",
                 frame.frame_number, uint32_t(progress_data_[0]), uint32_t(progress_data_[1]),
                 frame.draws.size());
    SaveFrame("native_renderer_hang.frame", frame);
    REXLOG_ERROR("NativeRenderer: saved native_renderer_hang.frame");
    WaitForSingleObject(fence_event_, INFINITE);
  }
  HandOver();
  Finish(left);
}

void Renderer::HandOver() {
  if (const uint64_t* at; SUCCEEDED(stamps_read_->Map(0, nullptr, reinterpret_cast<void**>(const_cast<uint64_t**>(&at))))) {
    const std::vector<const char*>& parts = submitted_.front().parts;
    at += submitted_.front().turn * kMostParts;
    if (parts.size() > 1) {
      if (last_stamp_) part_ms_["the card without work"] += double(at[0] - last_stamp_) * 1000 / stamp_frequency_;
      last_stamp_ = at[parts.size() - 1];
    }
    size_t longest = 1;
    for (size_t i = 1; i < parts.size(); ++i) {
      part_ms_[parts[i]] += double(at[i] - at[i - 1]) * 1000 / stamp_frequency_;
      if (at[i] - at[i - 1] > at[longest] - at[longest - 1]) longest = i;
    }
    if (const double took = parts.size() > 1 ? double(at[parts.size() - 1] - at[0]) * 1000 / stamp_frequency_ : 0; took > 25) {
      REXLOG_INFO("NativeRenderer: a picture took the card {:.0f} ms, {:.0f} of it: {}", took,
                  double(at[longest] - at[longest - 1]) * 1000 / stamp_frequency_, parts[longest]);
    }
    stamps_read_->Unmap(0, nullptr);
  }
  if (const auto input = submitted_.front().input; input != std::chrono::steady_clock::time_point{}) {
    part_ms_["from the controller to the finished picture"] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - input).count();
  }
  rex::ui::d3d12::SetOtherPicture(submitted_.front().handed, submitted_.front().between);
  submitted_.pop_front();
  in_flight = int(submitted_.size());
}

void Renderer::Swap(UINT place) {
  Barrier(places_[place].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  Barrier(copies_[place].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
  std::swap(places_[place], copies_[place]);
  swapped_[place] = !swapped_[place];
}

void Renderer::CopyResource(ID3D12Resource* from, D3D12_RESOURCE_STATES state, ID3D12Resource* to, D3D12_RESOURCE_STATES read) {
  Barrier(from, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
  Barrier(to, read, D3D12_RESOURCE_STATE_COPY_DEST);
  list_->CopyResource(to, from);
  Barrier(to, D3D12_RESOURCE_STATE_COPY_DEST, read);
  Barrier(from, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
}

void Renderer::Copy(UINT place, bool depth) {
  CopyResource(places_[place].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, copies_[place].Get());
  if (place == kScene && depth) CopyDepth();
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::TargetView(UINT number) {
  D3D12_CPU_DESCRIPTOR_HANDLE view = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
  view.ptr += SIZE_T(number) * device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  return view;
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::DepthView(UINT number) {
  D3D12_CPU_DESCRIPTOR_HANDLE view = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
  view.ptr += SIZE_T(number) * device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
  return view;
}

// The light most of the shaders that know it are given: single objects can have their own.
Renderer::Lights Renderer::FindLights(const CapturedFrame& frame,
                                      const std::function<bool(const CapturedDraw&)>& in_scene) {
  std::map<std::array<int, 12>, std::pair<int, const CapturedDraw*>> votes;
  auto constant = [](const CapturedDraw& draw, int index, int k) {
    const uint32_t word = _byteswap_ulong(draw.constants[1024 + index * 4 + k]);  // the pixel shader's
    float value;
    std::memcpy(&value, &word, 4);
    return value;
  };
  auto key_of = [&](const CapturedDraw& draw, int lights) {
    std::array<int, 12> key;
    for (int i = 0; i < 12; ++i) {
      const float value = constant(draw, (i < 9 ? lights : 0) + i % 9 / 3, i % 3);
      key[i] = std::isfinite(value) ? int(std::lround(std::clamp(value, -100.0f, 100.0f) * 50)) : 0;
    }
    return key;
  };
  Lights lights;
  const std::pair<int, const CapturedDraw*>* best = nullptr;
  std::array<int, 12> best_key;
  for (const CapturedDraw& draw : frame.draws) {
    if (!in_scene(draw)) continue;
    const Shader& pixel = ShaderOf(draw.pixel_shader, kPixel, draw.booleans);
    if (pixel.lights < 0 || !pixel.shines) continue;
    float length = 0;
    for (int k = 0; k < 3; ++k) length += constant(draw, pixel.lights, k) * constant(draw, pixel.lights, k);
    if (std::fabs(length - 1) > 0.05f) continue;
    const auto key = key_of(draw, pixel.lights);
    auto& vote = votes[key];
    ++vote.first;
    if (!vote.second) vote.second = &draw;
    if (!best || vote.first > best->first) best = &vote, best_key = key;
  }
  if (!best) return lights;
  lights.found = true;
  const int first = ShaderOf(best->second->pixel_shader, kPixel, best->second->booleans).lights;
  // The brightest is the sun: nearly always the first, but on Flynn's ship the second.
  auto bright = [&](int i) { return constant(*best->second, i, 0) + constant(*best->second, i, 1) + constant(*best->second, i, 2); };
  int sun = 0;
  for (int i = 1; i < 3; ++i) {
    if (bright(i) > 1.2f * bright(sun)) sun = i;
  }
  for (int i = 0; i < 3; ++i) {
    const int from = (sun + i) % 3;
    for (int k = 0; k < 3; ++k) {
      lights.to_light[i][k] = -constant(*best->second, first + from, k);
      lights.light[i][k] = constant(*best->second, from, k);
    }
    lights.to_light[i][3] = lights.light[i][3] = 0;
  }
  // Only the shaders that do all the light know the ambient light, in three parts. A character that flashes, as when it
  // comes in or collects something, has more of it for a second: the level must not flash with it.
  float seen[3] = {}, least = 1e9f;
  for (const CapturedDraw& draw : frame.draws) {
    if (!in_scene(draw)) continue;
    const Shader& pixel = ShaderOf(draw.pixel_shader, kPixel, draw.booleans);
    if (!pixel.lit || key_of(draw, pixel.lights) != best_key) continue;
    float own[3], sum = 0, lowest = 0;
    for (int k = 0; k < 3; ++k) {
      sum += own[k] = constant(draw, 3, k) + constant(draw, 4, k) + constant(draw, 5, k);
      for (int part = 3; part < 6; ++part) lowest = std::min(lowest, constant(draw, part, k));
    }
    // Less than none is how the game darkens single things: the canyon of the giant robot was red, its river purple.
    if (lowest >= 0 && sum < least) {
      least = sum;
      std::copy_n(own, 3, seen);
    }
  }
  for (int i = 0; i < 3; ++i) {
    for (int k = 0; k < 3; ++k) ambient_known_ &= std::fabs(lights.light[i][k] - ambient_light_[i][k]) < 0.02f;
    std::copy_n(lights.light[i], 3, ambient_light_[i]);
  }
  const auto now = std::chrono::steady_clock::now();
  const float since = std::min(std::chrono::duration<float>(now - ambient_seen_).count(), 1.0f);
  ambient_seen_ = now;
  if (least < 1e9f) {
    for (int k = 0; k < 3; ++k) {
      ambient_[k] = ambient_known_ ? std::clamp(seen[k], ambient_[k] - 0.3f * since, ambient_[k] + 0.01f * since) : seen[k];
    }
    ambient_known_ = true;
  }
  std::memcpy(lights.ambient, ambient_, sizeof(ambient_));
  return lights;
}

// The light the game's artists baked into the level right around one of its lamps: what colour the lamp has and how strong it
// is is nowhere else. 1, 1, 1: there is none.
// The picture that has the light its artists saw on a surface; none: it has no such, or that is not loaded.
const LightPicture* Renderer::LightPictureOf(const CapturedDraw& draw, const Shader& pixel) const {
  if (pixel.lit || !(pixel.textures & 4) || pixel.second < 0 ||
      std::bit_cast<float>(_byteswap_ulong(draw.constants[1024 + pixel.second * 4 + 2])) != 1) return nullptr;
  const uint32_t* const fetch = draw.texture_fetch[2];
  const auto found = textures_.find({fetch[0], fetch[1], fetch[2], (fetch[3] >> 1) & 0xFFF});
  return found == textures_.end() || found->second.light.colors.empty() ? nullptr : &found->second.light;
}

// The light on a mesh whose artists put it in a picture, of the triangles that are close. None if it has no such picture.
void Renderer::AddPicturePoints(const CapturedDraw& draw, const std::function<bool(const std::array<float, 3>&)>& close, std::vector<LitPoint>& points,
                                float apart, int most) {
  int place_at = -1, normal_at = -1, second_at = -1;
  for (const auto& element : draw.format.elements) {
    if (element.usage == 0 && element.type == 2) place_at = element.offset;
    if (element.usage == 1 && element.type == 0x28) normal_at = element.offset;
    if (element.usage == 5 && element.usage_index == 1 && element.type == 0x2A) second_at = element.offset;
  }
  const size_t stride = draw.format.stride;
  if (place_at < 0 || normal_at < 0 || second_at < 0 || !stride || draw.format.first_stream_stride) return;
  const LightPicture* const picture = draw.primitive_type == 3 && (draw.depth_control & 6) == 6 ? LightPictureOf(draw, ShaderOf(draw.pixel_shader, kPixel, draw.booleans)) : nullptr;
  const size_t end = std::min(size_t(draw.first_index) + draw.index_count, draw.index_data.size());
  for (size_t i = draw.first_index; picture && i + 3 <= end; i += 3) {
    std::array<PicturedCorner, 3> corners;
    bool known = true;
    for (int c = 0; c < 3 && known; ++c) {
      const size_t at = draw.index_data[i + c] * stride;
      known = at + stride <= draw.vertex_data.size();
      if (!known) break;
      const uint8_t* const vertex = &draw.vertex_data[at];
      for (int k = 0; k < 3; ++k) corners[c].at[k] = std::bit_cast<float>(Load32(vertex + place_at + 4 * k));
      const uint32_t packed = Load32(vertex + normal_at), half = Load32(vertex + second_at);
      for (int k = 0; k < 3; ++k) corners[c].normal[k] = float(int32_t(packed << (22 - 10 * k)) >> 22) / 511;
      corners[c].u = DirectX::PackedVector::XMConvertHalfToFloat(uint16_t(half >> 16));
      corners[c].v = DirectX::PackedVector::XMConvertHalfToFloat(uint16_t(half));
      known = close(corners[c].at);
    }
    if (known) AddLitPoints(*picture, corners, points, apart, most);
  }
}

const Renderer::Baked& Renderer::BakedAround(const CapturedFrame& frame, const CapturedDraw& lamp) {
  static constexpr Baked kNone = {{1, 1, 1}};
  struct Place { float at[3]; std::array<float, 3> normal; };
  auto places_of = [](const CapturedDraw& draw, int color_at, auto each) {
    int place_at = -1, normal_at = -1;
    for (const auto& element : draw.format.elements) {
      if (element.usage == 0 && element.type == 2) place_at = element.offset;
      if (element.usage == 1 && element.type == 0x28) normal_at = element.offset;
    }
    const size_t stride = draw.format.stride;
    if (place_at < 0 || !stride || draw.format.first_stream_stride) return;
    for (size_t at = 0; at + stride <= draw.vertex_data.size(); at += stride) {
      Place place = {};
      const uint32_t packed = normal_at < 0 ? 0 : Load32(&draw.vertex_data[at + normal_at]);  // three signed 10-bit numbers
      for (int k = 0; k < 3; ++k) place.normal[k] = float(int32_t(packed << (22 - 10 * k)) >> 22) / 511;
      for (int k = 0; k < 3; ++k) {
        const uint32_t word = Load32(&draw.vertex_data[at + place_at + 4 * k]);
        std::memcpy(&place.at[k], &word, 4);
      }
      each(place, color_at < 0 ? nullptr : &draw.vertex_data[at + color_at + 1]);  // after its alpha
    }
  };
  const uint64_t key = std::hash<std::string_view>{}({reinterpret_cast<const char*>(lamp.vertex_data.data()), lamp.vertex_data.size()});
  if (const auto known = baked_around_.find(key); known != baked_around_.end() && (known->second.bulbs.empty() || known->second.whole || !frame.whole)) return known->second;
  constexpr float kReach = 1, kLights = 7;  // of what is around it, and what it lights
  std::vector<Place> parts;
  Place low = {{1e9f, 1e9f, 1e9f}}, high = {{-1e9f, -1e9f, -1e9f}};
  places_of(lamp, -1, [&](const Place& place, const uint8_t*) {
    parts.push_back(place);
    for (int k = 0; k < 3; ++k) low.at[k] = std::min(low.at[k], place.at[k]), high.at[k] = std::max(high.at[k], place.at[k]);
  });
  std::vector<LitPoint> around;
  double sum[3] = {};
  int count = 0;
  for (const CapturedDraw& draw : frame.draws) {
    int color_at = -1;
    for (const auto& element : draw.format.elements) if (element.usage == 4 && element.type == 5) color_at = element.offset;
    if (std::memcmp(draw.model, lamp.model, sizeof(draw.model))) continue;
    if (color_at < 0) {  // a wall whose light is in a picture, as behind the green lamp of the room with the lock
      auto within = [&](const std::array<float, 3>& at, float reach) {
        for (int k = 0; k < 3; ++k) if (!(at[k] > low.at[k] - reach && at[k] < high.at[k] + reach)) return false;
        return true;
      };
      std::vector<LitPoint> pictured;
      AddPicturePoints(draw, [&](const std::array<float, 3>& at) { return within(at, 4 * kLights); }, pictured, 0.3f, 40);
      for (const LitPoint& point : pictured) {
        if (!within(point.at, kLights)) continue;
        around.push_back(point);
        if (!within(point.at, kReach)) continue;
        for (int k = 0; k < 3; ++k) sum[k] += std::pow(point.light[k], 1 / 2.2f);
        ++count;
      }
      continue;
    }
    places_of(draw, color_at, [&](const Place& place, const uint8_t* color) {
      for (int k = 0; k < 3; ++k) if (!(place.at[k] > low.at[k] - kLights && place.at[k] < high.at[k] + kLights)) return;
      LitPoint& point = around.emplace_back();
      for (int k = 0; k < 3; ++k) point.at[k] = place.at[k], point.normal[k] = place.normal[k], point.light[k] = std::pow(color[k] / 255.0f, 2.2f);
      for (int k = 0; k < 3; ++k) if (!(place.at[k] > low.at[k] - kReach && place.at[k] < high.at[k] + kReach)) return;
      for (const Place& part : parts) {
        float away = 0;
        for (int k = 0; k < 3; ++k) away += (place.at[k] - part.at[k]) * (place.at[k] - part.at[k]);
        if (away > kReach * kReach) continue;
        for (int k = 0; k < 3; ++k) sum[k] += color[k] / 255.0;
        ++count;
        return;
      }
    });
  }
  // Asked again for some seconds: its surroundings may come into the picture. Not for ever, it reads the whole level.
  if (count < 20 && ++baked_asked_[key] < 300) return kNone;
  if (count < 20) return baked_around_[key] = kNone;
  auto& found = baked_around_[key];
  for (int k = 0; k < 3; ++k) found.color[k] = float(sum[k] / count);
  std::vector<std::array<float, 3>> mesh;
  for (const Place& part : parts) mesh.push_back({part.at[0], part.at[1], part.at[2]});
  found.bulbs = BulbsOf(mesh, around);
  // From what is in the picture alone the same room came out red or grey, by the way one walked in.
  found.whole = frame.whole;
  if (!found.whole && !found.bulbs.empty()) native_capture::FrameCapture::Get().AskWhole();
  return found;
}

// For ground_hook.cpp.
// Whether it has just been seen anew: the camera has jumped, into a room for one.
bool Renderer::SeeGround(const CapturedFrame& frame, const float view_from_world[16], const float world_from_view[16]) {
  constexpr float kAround = 100, kAgain = 30;
  const std::array<float, 3> camera = {world_from_view[12], world_from_view[13], world_from_view[14]};
  std::vector<DrawnGround::Point> figures;
  std::vector<DrawnGround::Triangle> triangles;
  auto apart = [&](const std::array<float, 3>& from) { return std::hypot(camera[0] - from[0], camera[1] - from[1], camera[2] - from[2]); };
  // shortcut: while no whole frame has come around a camera that went far, figures there stand as the game has them.
  const bool look = frame.whole && apart(ground_seen_at_) > kAgain;
  // Through a door: soon then, or a room is lit as outside for up to 900 frames.
  if (!look && apart(camera_was_) > kAgain && apart(ground_seen_at_) > kAgain) native_capture::FrameCapture::Get().AskWhole();
  camera_was_ = camera;
  const auto start = std::chrono::steady_clock::now();
  for (const CapturedDraw& draw : frame.draws) {
    const size_t stride = draw.format.stride;
    if (!draw.projection[11] || draw.depth_offset > kSkyDepth) continue;
    float view_from_model[16];
    if (draw.format.first_stream_stride) {
      float world_from_model[16];
      Multiply(draw.model, draw.view, view_from_model);
      Multiply(view_from_model, world_from_view, world_from_model);
      const DrawnGround::Point at = {world_from_model[12], world_from_model[13], world_from_model[14]};
      if (std::find(figures.begin(), figures.end(), at) == figures.end()) figures.push_back(at);
      continue;
    }
    if (!look || !stride || draw.primitive_type != 3 || draw.blend_control != 0x00010001 || (draw.depth_control & 6) != 6 || !(draw.color_mask & 7)) continue;
    const auto place = std::find_if(draw.format.elements.begin(), draw.format.elements.end(), [](const auto& element) { return element.usage == 0 && element.type == 2; });
    if (place == draw.format.elements.end()) continue;
    Multiply(draw.model, draw.view, view_from_model);
    if (std::memcmp(view_from_model, view_from_world, sizeof(view_from_model))) continue;
    const size_t end = std::min(size_t(draw.first_index) + draw.index_count, draw.index_data.size());
    for (size_t i = draw.first_index; i + 3 <= end; i += 3) {
      DrawnGround::Triangle triangle;
      bool close = true;
      for (int corner = 0; corner < 3 && close; ++corner) {
        const size_t at = draw.index_data[i + corner] * stride + place->offset;
        close = at + 12 <= draw.vertex_data.size();
        for (int k = 0; k < 3 && close; ++k) {
          triangle[corner][k] = std::bit_cast<float>(Load32(&draw.vertex_data[at + 4 * k]));
          close = std::fabs(triangle[corner][k] - camera[k]) < kAround;
        }
      }
      if (close) triangles.push_back(triangle);
    }
  }
  SeenGround& seen = SeenGround::Get();
  if (look) {
    ground_seen_at_ = camera;
    auto ground = std::make_shared<const DrawnGround>(triangles);
    REXLOG_INFO("NativeRenderer: the ground of {} triangles seen in {:.1f} ms", triangles.size(), std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count());
    std::lock_guard lock(seen.mutex);
    seen.ground = std::move(ground);
  }
  std::lock_guard lock(seen.mutex);
  seen.figures = std::move(figures);
  return look;
}

void Renderer::AddHiddenLamps(const CapturedFrame& frame, const float view_from_world[16], const float world_from_view[16],
                              float inside) {
  // How far around the camera there are points, up to where a lamp among them is trusted, and how far the camera goes before
  // they are looked for again.
  constexpr float kAround = 80, kTrusted = 60, kAgain = 15, kRadius = 0.3f;
  auto apart = [](const std::array<float, 3>& a, const std::array<float, 3>& b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); };
  if (finding_lamps_.valid() && (wait_ || finding_lamps_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
    auto [found, left] = finding_lamps_.get();
    // In the units of the sky's light: the game's shaders double what the vertices hold.
    for (float& one : left) one *= std::pow(2.0f, 2.2f);
    room_light_there_ = left;
    std::erase_if(found, [&](const BakedLamp& lamp) { return apart(lamp.at, lamps_sought_at_) >= kTrusted; });
    // The ones that are known stay where they are: from elsewhere they come out a hand's breadth away.
    if (!wait_) for (BakedLamp& lamp : found) lamp.shown = 0;
    for (BakedLamp& lamp : found) for (const BakedLamp& known : hidden_lamps_) if (apart(lamp.at, known.at) < 3) lamp = known;
    for (const BakedLamp& known : hidden_lamps_) if (apart(known.at, lamps_sought_at_) >= kTrusted) found.push_back(known);
    hidden_lamps_ = std::move(found);
    for (const BakedLamp& lamp : hidden_lamps_) {
      REXLOG_INFO("NativeRenderer: a hidden lamp{} at {:.1f} {:.1f} {:.1f}, light {:.1f} {:.1f} {:.1f}", lamp.all_sides ? " that shines to all sides" : "", lamp.at[0], lamp.at[1], lamp.at[2],
                  lamp.light[0], lamp.light[1], lamp.light[2]);
    }
  }
  if (inside <= 0) {
    hidden_lamps_.clear();
    room_light_ = room_light_there_ = {};
    lamps_sought_at_ = {1e9f, 1e9f, 1e9f};
  }
  const std::array<float, 3> camera = {world_from_view[12], world_from_view[13], world_from_view[14]};
  // Once the camera rests in a new place, or has come into a room: else its lamps may take 900 frames to be found.
  const bool rests = apart(camera, lamps_camera_was_) < 0.02f;
  lamps_camera_was_ = camera;
  const bool seek = inside > 0 && !finding_lamps_.valid() && apart(camera, lamps_sought_at_) > kAgain;
  if (seek && !frame.whole && (rests || lamps_sought_at_[0] == 1e9f)) native_capture::FrameCapture::Get().AskWhole();
  const auto now = std::chrono::steady_clock::now();
  const float come = std::chrono::duration<float>(now - std::exchange(lamps_shown_at_, now)).count() / 0.7f;
  for (BakedLamp& lamp : hidden_lamps_) lamp.shown = std::min(lamp.shown + come, 1.0f);
  if (seek && frame.whole) {
    lamps_sought_at_ = camera;
    std::vector<LitPoint> points;
    for (const CapturedDraw& draw : frame.draws) {
      int place_at = -1, normal_at = -1, color_at = -1, second_at = -1;
      for (const auto& element : draw.format.elements) {
        if (element.usage == 0 && element.type == 2) place_at = element.offset;
        if (element.usage == 1 && element.type == 0x28) normal_at = element.offset;
        if (element.usage == 4 && element.type == 5) color_at = element.offset;
        if (element.usage == 5 && element.usage_index == 1 && element.type == 0x2A) second_at = element.offset;
      }
      const size_t stride = draw.format.stride;
      if (place_at < 0 || normal_at < 0 || (color_at < 0 && second_at < 0) || !stride || draw.format.first_stream_stride) continue;
      float view_from_model[16];
      Multiply(draw.model, draw.view, view_from_model);
      if (std::memcmp(view_from_model, view_from_world, sizeof(view_from_model))) continue;
      if (color_at < 0) {  // a floor whose light is in a picture
        AddPicturePoints(draw, [&](const std::array<float, 3>& at) { return apart(at, camera) < kAround; }, points);
        continue;
      }
      for (size_t at = 0; at + stride <= draw.vertex_data.size(); at += stride) {
        const uint8_t* const vertex = &draw.vertex_data[at];
        LitPoint point;
        for (int k = 0; k < 3; ++k) point.at[k] = std::bit_cast<float>(Load32(vertex + place_at + 4 * k));
        if (!(apart(point.at, camera) < kAround)) continue;
        const uint32_t packed = Load32(vertex + normal_at);  // three signed 10-bit numbers
        for (int k = 0; k < 3; ++k) point.normal[k] = float(int32_t(packed << (22 - 10 * k)) >> 22) / 511;
        for (int k = 0; k < 3; ++k) point.light[k] = std::pow(vertex[color_at + 1 + k] / 255.0f, 2.2f);
        for (int k = 0; k < 3; ++k) point.cut[k] = point.light[k] > 0.98f;
        points.push_back(point);
      }
    }
    finding_lamps_ = std::async(std::launch::async, [points = std::move(points), camera] {
      const std::vector<BakedLamp> lamps = FindBakedLamps(points);
      return FoundLamps{lamps, LeftBy(points, lamps, camera)};
    });
  }
  if (hidden_lamps_.empty() && small_lamps_.empty()) return;
  if (panel_.vertex_data.empty()) {
    constexpr float kCorners[8][3] = {{1, 0, 0}, {0, 0, 1}, {-1, 0, 0}, {0, 0, -1}, {1.1f, 0.1f, 0}, {0, 0.1f, 1.1f}, {-1.1f, 0.1f, 0}, {0, 0.1f, -1.1f}};
    for (const auto& corner : kCorners) for (const float one : corner) {
      const uint32_t word = _byteswap_ulong(std::bit_cast<uint32_t>(one));
      panel_.vertex_data.insert(panel_.vertex_data.end(), reinterpret_cast<const uint8_t*>(&word), reinterpret_cast<const uint8_t*>(&word) + 4);
    }
    panel_.format = {12, 0, {{2, 0, 0, 0}}};
    panel_.index_data = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    panel_.vertex_count = 8;
    panel_.first_index = 0;
    panel_.index_count = 6;
    panel_.primitive_type = 3;
    panel_.fetch_constants.assign(192, 0);
    lid_ = panel_;
    lid_.first_index = 6;
    // For what shines to all sides a ball of eight faces, as wide as the panel from everywhere.
    constexpr float kTips[6][3] = {{1, 0, 0}, {0, 0, 1}, {-1, 0, 0}, {0, 0, -1}, {0, 1, 0}, {0, -1, 0}};
    bulb_ = panel_;
    bulb_.vertex_data.clear();
    for (const auto& tip : kTips) for (const float one : tip) {
      const uint32_t word = _byteswap_ulong(std::bit_cast<uint32_t>(one));
      bulb_.vertex_data.insert(bulb_.vertex_data.end(), reinterpret_cast<const uint8_t*>(&word), reinterpret_cast<const uint8_t*>(&word) + 4);
    }
    bulb_.index_data = {0, 1, 4, 1, 2, 4, 2, 3, 4, 3, 0, 4, 1, 0, 5, 2, 1, 5, 3, 2, 5, 0, 3, 5};
    bulb_.vertex_count = 6;
    bulb_.index_count = 24;
  }
  for (const SmallLamp& one : small_lamps_) {
    const auto& at = one.lamp.at;
    const float model_from_panel[16] = {kRadius, 0, 0, 0, 0, kRadius, 0, 0, 0, 0, kRadius, 0, at[0], at[1], at[2], 1};
    float view_from_panel[16];
    Multiply(model_from_panel, one.view_from_model, view_from_panel);
    NativeShadows::Look look = {};
    for (int k = 0; k < 3; ++k) look.glow[k] = kSmallPower * one.lamp.light[k] / (kRadius * kRadius);
    shadows_.AddRigid(bulb_, view_from_panel, false, look);
  }
  small_lamps_.clear();
  for (const BakedLamp& lamp : hidden_lamps_) {
    const float world_from_panel[16] = {kRadius, 0, 0, 0, 0, kRadius, 0, 0, 0, 0, kRadius, 0, lamp.at[0], lamp.at[1], lamp.at[2], 1};
    float view_from_panel[16];
    Multiply(world_from_panel, view_from_world, view_from_panel);
    NativeShadows::Look look = {};
    for (int k = 0; k < 3; ++k) look.glow[k] = (lamp.all_sides ? kBulbPower : kHiddenPower) * inside * lamp.shown * lamp.light[k] / (kRadius * kRadius);
    look.in_bowl = lamp.all_sides ? kBelowPower * lamp.below : 0;
    look.flat = !lamp.all_sides;
    shadows_.AddRigid(lamp.all_sides ? bulb_ : panel_, view_from_panel, false, look);
    if (!lamp.all_sides) shadows_.AddRigid(lid_, view_from_panel, false, {});
  }
}

Renderer::Mood Renderer::MoodOf(const CapturedFrame& frame, const float view_from_world[16], const std::array<float, 3>& camera) {
  constexpr float kAround = 80;  // of the ground: that where the camera is
  using Colors = std::vector<std::array<float, 4>>;  // the last one: how bright
  Colors colors, up, away;  // of all, of what faces up, and of what faces down: that gets no sun
  for (const CapturedDraw& draw : frame.draws) {
    int color_at = -1, normal_at = -1, place_at = -1;
    for (const auto& element : draw.format.elements) {
      if (element.usage == 4 && element.type == 5) color_at = element.offset;
      if (element.usage == 1 && element.type == 0x28) normal_at = element.offset;
      if (element.usage == 0 && element.type == 2) place_at = element.offset;
    }
    const size_t stride = draw.format.stride;
    if (color_at < 0 || !stride || draw.format.first_stream_stride) continue;
    float view_from_model[16];
    Multiply(draw.model, draw.view, view_from_model);
    if (std::memcmp(view_from_model, view_from_world, sizeof(view_from_model))) continue;
    for (size_t at = 0; at + stride <= draw.vertex_data.size(); at += stride * 4) {
      const uint8_t* const painted = &draw.vertex_data[at + color_at + 1];
      if (!(painted[0] | painted[1] | painted[2])) continue;  // of a sheet that only glows
      std::array<float, 4> color = {};
      for (int k = 0; k < 3; ++k) color[k] = std::pow(painted[k] / 127.5f, 2.2f);
      color[3] = 0.2126f * color[0] + 0.7152f * color[1] + 0.0722f * color[2];
      colors.push_back(color);
      if (normal_at < 0 || place_at < 0) continue;
      float apart = 0;
      for (int k = 0; k < 3; ++k) apart = std::max(apart, std::abs(std::bit_cast<float>(Load32(&draw.vertex_data[at + place_at + 4 * k])) - camera[k]));
      if (apart > kAround) continue;
      const float height = float(int32_t(Load32(&draw.vertex_data[at + normal_at]) << 12) >> 22) / 511;
      if (height > 0.7f) up.push_back(color);
      if (height < -0.2f) away.push_back(color);
    }
  }
  if (colors.size() < 1000) return {};
  auto mean = [](Colors& colors, double from, double to) {  // of that part of them, not of the darkest corners nor the lamps
    std::array<float, 3> sum = {};
    std::sort(colors.begin(), colors.end(), [](const auto& a, const auto& b) { return a[3] < b[3]; });
    const size_t first = size_t(colors.size() * from), last = size_t(colors.size() * to);
    for (size_t i = first; i < last; ++i) for (int k = 0; k < 3; ++k) sum[k] += colors[i][k] / float(last - first);
    return sum;
  };
  Mood mood = {mean(colors, 0.2, 0.5), mean(colors, 0.8, 0.98)};
  if (up.size() > 300 && away.size() > 300) mood.ground = mean(up, 0.6, 0.9), mood.below = mean(away, 0.4, 0.8);
  return mood;
}

float Renderer::RepeatSizeOf(const CapturedDraw& draw) {
  const std::array<uint32_t, 5> key = {draw.fetch_constants[95 * 2], draw.fetch_constants[95 * 2 + 1],
                                       draw.vertex_count, draw.first_index, draw.index_count};
  const auto [size, added] = repeat_sizes_.try_emplace(key);
  if (added) size->second = RepeatSize(draw);
  return size->second;
}

// Moving things out of the picture that the game still draws into its shadow map, from the light's
// side. What both pictures show tells where the light stands.
void Renderer::AddUnseenMoving(const CapturedFrame& frame, const CapturedDraw& scene,
                               const std::function<bool(const CapturedDraw&)>& in_scene,
                               const AddSkinnedMesh& add_skinned) {
  auto mesh_of = [](const CapturedDraw& draw) {
    return std::array<uint32_t, 4>{draw.fetch_constants[95 * 2], draw.vertex_count, draw.first_index,
                                   draw.index_count};
  };
  auto view_of = [](const CapturedDraw& draw) {
    std::array<float, 16> view;
    Multiply(draw.model, draw.view, view.data());
    return view;
  };
  std::multimap<std::array<uint32_t, 4>, const CapturedDraw*> seen;
  for (const CapturedDraw& draw : frame.draws) {
    if (in_scene(draw) && draw.vertex_data.size()) seen.emplace(mesh_of(draw), &draw);
  }
  std::vector<const CapturedDraw*> unseen;
  std::vector<std::pair<std::array<float, 16>, int>> places;  // eye from light, and how many agree
  for (const CapturedDraw& draw : frame.draws) {
    // The shadow map's camera has no perspective and writes depth.
    if (draw.projection[11] != 0 || !(draw.depth_control & 4) || !(draw.color_mask & 7) || draw.vertex_data.empty() ||
        draw.index_data.empty() || !draw.projection[10]) {
      continue;
    }
    const auto [first, last] = seen.equal_range(mesh_of(draw));
    if (first == last) unseen.push_back(&draw);
    float light_from_model[16], model_from_light[16];
    Multiply(draw.model, draw.view, light_from_model);
    if (first == last || !Invert(light_from_model, model_from_light)) continue;
    for (auto it = first; it != last; ++it) {
      std::array<float, 16> place;
      Multiply(model_from_light, view_of(*it->second).data(), place.data());
      auto agrees = [&](const auto& other) {
        for (int i = 0; i < 16; ++i) {
          if (std::fabs(other.first[i] - place[i]) > (i < 12 ? 0.01f : 0.5f)) return false;
        }
        return true;
      };
      const auto found = std::find_if(places.begin(), places.end(), agrees);
      if (found == places.end()) places.push_back({place, 1});
      else ++found->second;
    }
  }
  const auto best = std::max_element(places.begin(), places.end(),
                                     [](const auto& a, const auto& b) { return a.second < b.second; });
  if (best == places.end() || best->second < 3) return;
  std::set<std::pair<std::array<uint32_t, 4>, std::array<float, 16>>> added;
  for (const CapturedDraw* draw : unseen) {
    // The game hides things that are to come, but has them in its shadow map: they would lie black on the ground. A
    // whole frame shows what is hidden and what is only out of sight.
    if (frame.whole) looks_.erase(mesh_of(*draw));
    const auto look = looks_.find(mesh_of(*draw));
    if (look == looks_.end()) {
      if (asked_about_.insert(mesh_of(*draw)).second) native_capture::FrameCapture::Get().AskWhole();
      continue;
    }
    if (!added.emplace(mesh_of(*draw), view_of(*draw)).second) continue;
    float view_from_model[16], light_from_clip[16], eye_from_clip[16];
    Multiply(view_of(*draw).data(), best->first.data(), view_from_model);
    const bool skinned = std::any_of(draw->format.elements.begin(), draw->format.elements.end(),
                                     [](const auto& element) { return element.usage == 6; });
    if (!skinned) {
      shadows_.AddRigid(*draw, view_from_model, false, look->second);
    } else if (Invert(draw->projection, light_from_clip)) {
      Multiply(light_from_clip, best->first.data(), eye_from_clip);
      add_skinned(*draw, look->second, eye_from_clip, 0, 0);
    }
  }
}

// The game's grass is one mesh drawn up to five times, each time a little higher and with the next
// layer number in one constant of both shaders: up close its few layers show as torn steps. This puts
// more between them, where the shaders' own formula makes thinner and thinner blades of them.
void FillGrass(CapturedFrame& frame) {
  constexpr int kParts = 4;
  constexpr size_t kReach = 16;  // draws from one layer to the next
  auto number = [](uint32_t word) {
    float value;
    word = _byteswap_ulong(word);
    std::memcpy(&value, &word, 4);
    return value;
  };
  auto word_of = [](float value) {
    uint32_t word;
    std::memcpy(&word, &value, 4);
    return _byteswap_ulong(word);
  };
  // Where the layer number is in the constants of both shaders; false: b is not the layer above a. It can be there more
  // than twice: with a character's shield up the shaders take it from another place, and the old one keeps what the last
  // grass left in it.
  auto above = [&](const CapturedDraw& a, const CapturedDraw& b, std::vector<size_t>& at) {
    at.clear();
    if (a.vertex_count != b.vertex_count || a.index_count != b.index_count || a.first_index != b.first_index ||
        a.vertex_data.size() != b.vertex_data.size() || a.constants.size() != b.constants.size() ||
        a.index_data != b.index_data || a.vertex_shader != b.vertex_shader || a.pixel_shader != b.pixel_shader ||
        std::memcmp(a.texture_fetch, b.texture_fetch, sizeof(a.texture_fetch))) {
      return false;
    }
    for (size_t k = 0; k < a.constants.size(); ++k) {
      if (a.constants[k] == b.constants[k]) continue;
      if (at.size() == 4 || number(b.constants[k]) != number(a.constants[k]) + 1) return false;
      at.push_back(k);
    }
    return !at.empty() && at.front() < 1024 && at.back() >= 1024;
  };

  std::vector<CapturedDraw> draws;
  std::vector<uint32_t> added(frame.draws.size() + 1);  // before each of the frame's
  for (size_t i = 0; i < frame.draws.size(); ++i) {
    added[i] = uint32_t(draws.size() - i);
    CapturedDraw& layer = frame.draws[i];
    const native_capture::VertexElement* position = nullptr;
    for (const auto& element : layer.format.elements) {
      if (element.usage == 0 && element.type == 2) position = &element;
    }
    const CapturedDraw* next = nullptr;
    std::vector<size_t> at;
    // Blended, and without writing depth.
    if (position && (layer.blend_control & 0x1FFF) == 0x0706 && !(layer.depth_control & 4)) {
      for (size_t k = i + 1; k < std::min(i + kReach, frame.draws.size()) && !next; ++k) {
        if (above(layer, frame.draws[k], at)) next = &frame.draws[k];
      }
    }
    if (!next) {
      draws.push_back(std::move(layer));
      continue;
    }
    layer.layer_share = 1.0f / kParts;
    const size_t first = draws.size();
    draws.insert(draws.end(), kParts, layer);
    for (int part = 1; part < kParts; ++part) {
      CapturedDraw& between = draws[first + part];
      const float t = float(part) / kParts;
      for (size_t word : at) between.constants[word] = word_of(number(layer.constants[word]) + t);
      const size_t start = layer.format.Offset(*position, layer.vertex_count),
                   stride = layer.format.Stride(*position);
      for (size_t v = 0; v < layer.vertex_count; ++v) {
        for (size_t k = 0; k < 3; ++k) {
          const size_t byte = start + v * stride + k * 4;
          if (byte + 4 > layer.vertex_data.size()) break;
          uint32_t low, high;
          std::memcpy(&low, &layer.vertex_data[byte], 4);
          std::memcpy(&high, &next->vertex_data[byte], 4);
          const uint32_t word = word_of(number(low) + (number(high) - number(low)) * t);
          std::memcpy(&between.vertex_data[byte], &word, 4);
        }
      }
    }
  }
  added.back() = uint32_t(draws.size() - frame.draws.size());
  for (CapturedDraw& pass : frame.passes) {
    pass.primitive_count += added[std::min<size_t>(pass.primitive_count, frame.draws.size())];
  }
  frame.draws = std::move(draws);
}

void Renderer::Render(CapturedFrame& frame) {
  const auto came = std::chrono::steady_clock::now();
  Finish(1);  // what this one uses is that one's
  const auto start = std::chrono::steady_clock::now();
  part_ms_["waiting for the card"] += std::chrono::duration<double, std::milli>(start - came).count();
  const std::string shot = REXCVAR_GET(native_renderer_shot);
  CapturedFrame captured;  // for the shot: the frame as the game drew it
  if (!shot.empty() && shot != last_shot_) captured = frame;
  if (frame.whole && !whole_shot_.empty()) {
    SaveFrame(whole_shot_, frame);
    whole_shot_.clear();
  }
  if (frame.whole) low_sky_ = HasLowSky(frame.draws);
  if (low_sky_) RaiseLowSky(frame.draws);
  FillGrass(frame);
  if (next_slot_ > kMaxTextures - 1024) {
    Finish();
    textures_.clear();
    maps_.clear();
    repeat_sizes_.clear();
    next_slot_ = kFirstFreeSlot;
  }

  // The frame's cameras, told apart by their projection: matrix type 1 is each object's own
  // world-view, not the camera's view. The scene's is the perspective one with the most vertices
  // (the others are shadow maps, portraits, the interface). Only the scale is compared: the sky has
  // its own depth range.
  struct Camera {
    const CapturedDraw* first;
    size_t draws = 0, vertices = 0;
  };
  std::vector<Camera> cameras;
  auto same = [](const CapturedDraw& a, const CapturedDraw& b) {
    return a.projection[0] == b.projection[0] && a.projection[5] == b.projection[5] &&
           a.projection[11] == b.projection[11];
  };
  for (const CapturedDraw& draw : frame.draws) {
    auto it = std::find_if(cameras.begin(), cameras.end(),
                           [&](const Camera& camera) { return same(*camera.first, draw); });
    if (it == cameras.end()) it = cameras.insert(it, Camera{&draw});
    ++it->draws;
    it->vertices += draw.vertex_count;
  }
  // The surface of the finished picture: the interface comes last. Menus draw their figure right onto
  // it, with a camera of its own.
  const uint32_t final_surface = frame.passes.empty() ? 0 : frame.passes.back().surface_info;
  const Camera* scene = nullptr;
  for (const Camera& camera : cameras) {
    if (camera.first->projection[11] == 0.0f) continue;  // orthographic
    if (scene_surface_ && scene_surface_ != final_surface && camera.first->surface_info == final_surface) continue;
    if (!scene || camera.vertices > scene->vertices) scene = &camera;
  }
  // The portal, where a Skylander appears: nothing but this figure with its clouds and the glowing disc under it, drawn
  // right onto the finished picture. It is traced as a scene of its own.
  bool portal = false;
  if (!scene || (scene->first->surface_info == final_surface && scene_surface_ != final_surface)) {
    const Camera* most = nullptr;
    for (const Camera& camera : cameras) {
      if (camera.first->projection[11] != 0 && camera.first->surface_info == final_surface && (!most || camera.vertices > most->vertices)) most = &camera;
    }
    auto lit_figure = [&](const CapturedDraw& draw) {
      return same(*most->first, draw) && (draw.depth_control & 6) == 6 && !draw.vertex_data.empty() && !draw.index_data.empty() &&
             std::any_of(draw.format.elements.begin(), draw.format.elements.end(), [](const auto& element) { return element.usage == 6; }) &&
             ShaderOf(draw.pixel_shader, kPixel, draw.booleans).lights >= 0;
    };
    portal = most && std::any_of(frame.draws.begin(), frame.draws.end(), lit_figure);
    scene = portal ? most : nullptr;  // without a figure on it nothing is to be lit: drawn as the menus are
  }
  if (std::exchange(portal_, portal) != portal) old_known_ = false;  // what was seen before was elsewhere
  if (portal) {
    // It is 150 times as big as the levels, whose size the rays are made for. And it takes all of the depth, whose last
    // hundredth is the sky's in a level.
    constexpr float kDepth = 0.99f;
    for (CapturedDraw& pass : frame.passes) pass.depth_scale *= kDepth, pass.depth_offset *= kDepth;
    const float projection[3] = {scene->first->projection[0], scene->first->projection[5], scene->first->projection[11]};
    for (CapturedDraw& draw : frame.draws) {
      if (draw.projection[0] != projection[0] || draw.projection[5] != projection[1] || draw.projection[11] != projection[2]) continue;
      for (int row = 0; row < 4; ++row) for (int k = 0; k < 3; ++k) draw.view[row * 4 + k] *= kPortalScale;
      draw.projection[14] *= kPortalScale;
      draw.depth_scale *= kDepth, draw.depth_offset *= kDepth;
      // Its figure is blended, to fade in; it is as solid as in a level.
      if ((draw.depth_control & 6) == 6) draw.blend_control = 0x00010001;
    }
  }
  if (scene && final_surface && !portal) scene_surface_ = scene->first->surface_info;

  // A level's sky was gone once, and the level a cavern without a sun, until the program ended: the sky's shader had got
  // among these. So the portal's, found by a looser rule, are kept apart, and in a level nothing that writes depth is a
  // glow, nor a sky that leaves the mask, the alpha, alone.
  auto paints_glow = [&](const CapturedDraw& draw) {
    if (!portal && ((draw.depth_control & 4) || (draw.depth_offset > kSkyDepth && !(draw.color_mask & 8)))) return false;
    const uint64_t shader = Hash(draw.pixel_shader);
    return glow_shaders_.contains(shader) || (portal && portal_glow_shaders_.contains(shader));
  };
  auto add_glow = [&](uint64_t shader) {
    if ((portal ? portal_glow_shaders_ : glow_shaders_).insert(shader).second) REXLOG_INFO("NativeRenderer: shader {:016X} paints the glow of {}", shader, portal ? "the portal" : "a level");
  };
  // After the scene the game draws its glowing objects into a mask for the bloom, with a shader of its
  // own, the only one that writes alpha without blending or depth.
  for (const CapturedDraw& draw : frame.draws) {
    if (scene && same(*scene->first, draw) && (draw.color_mask & 15) == 15 &&
        (draw.blend_control & 0x1FFF1FFF) == 0x00010001 && !(draw.depth_control & 4)) {
      add_glow(Hash(draw.pixel_shader));
    }
  }
  // The portal paints everything a second time for it, blended. A game that starts there has seen no level yet.
  // One shader does all of that and nothing else: figures paint some parts twice with their own, and every other figure
  // with that shader would be gone from then on.
  std::set<std::array<uint32_t, 2>> painted_once;
  std::map<uint64_t, std::array<size_t, 2>> painted;  // by pixel shader: what it painted first, and what once more
  for (const CapturedDraw& draw : frame.draws) {
    if (!portal || !same(*scene->first, draw)) continue;
    ++painted[Hash(draw.pixel_shader)][!painted_once.insert({draw.fetch_constants[95 * 2], draw.first_index}).second];
  }
  for (const auto& [shader, times] : painted) if (!times[0] && times[1] >= 4 && times[1] * 2 >= painted_once.size()) add_glow(shader);

  turn_ ^= 1;
  allocators_[turn_]->Reset();
  list_->Reset(allocators_[turn_].Get(), nullptr);
  // On another thread: freeing one takes the driver up to milliseconds, and a new place leaves dozens.
  if (!uploads_[turn_].empty()) std::thread([old = std::exchange(uploads_[turn_], {})] {}).detach();
  ComPtr<ID3D12Resource>& geometry = geometries_[turn_];
  uint8_t*& geometry_data = geometry_mapped_[turn_];
  UINT64& geometry_size = geometry_sizes_[turn_];
  parts_.clear();
  std::vector<std::pair<double, const char*>> cpu_parts;  // ms, for the log of a picture that takes long
  auto part_began = start;
  auto cpu_part = [&](const char* part) {
    const auto now = std::chrono::steady_clock::now();
    cpu_parts.emplace_back(std::chrono::duration<double, std::milli>(now - std::exchange(part_began, now)).count(), part);
  };
  auto stamp = [&](const char* part) {  // the end of that part
    cpu_part(part);
    if (parts_.size() == kMostParts) return;
    list_->EndQuery(stamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, UINT(turn_ * kMostParts + parts_.size()));
    parts_done_[parts_.size()] = part;
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER done = {progress_->GetGPUVirtualAddress() + 8, uint32_t(parts_.size())};
    const D3D12_WRITEBUFFERIMMEDIATE_MODE out = D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
    list_->WriteBufferImmediate(1, &done, &out);
    parts_.push_back(part);
  };
  stamp("");
  SwitchTextures();
  MakeLevels();
  TakeMaps();
  SwitchSize();
  WarmPipelines();
  cpu_part("textures and sizes");

  UINT64 needed = 0;
  for (const CapturedDraw& draw : frame.draws) {
    // Twice the constants and vertices: for the picture and for the ray tracing scene.
    needed += 2 * (draw.vertex_data.size() + 2 * sizeof(Constants) + 2 * 4096 + 5 * 256) + draw.index_data.size() * 2;
    if (draw.depth_offset > kSkyDepth) needed += 6 * (sizeof(Constants) + 256);
  }
  for (const CapturedDraw& pass : frame.passes) {
    needed += pass.vertex_data.size() + sizeof(Constants) + 2 * 4096 + 5 * 256 + pass.vertex_count * 6;
  }
  needed += 3 * (sizeof(Constants) + 256);  // to smooth and to show the picture
  if (needed > geometry_size) {
    // A bigger one in the middle of the game took 66 ms; the most any level has asked for is 102 MB.
    geometry_size = std::max<UINT64>(needed * 3 / 2, 128 << 20);
    // On the card itself where the CPU can write there: it reads the vertices more than once.
    D3D12_FEATURE_DATA_D3D12_OPTIONS16 options = {};
    if (SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &options, sizeof(options))) && options.GPUUploadHeapSupported) {
      geometry = Buffer(geometry_size, D3D12_HEAP_TYPE_GPU_UPLOAD, D3D12_RESOURCE_STATE_COMMON);
    } else {
      geometry = Buffer(geometry_size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    }
    REXLOG_INFO("NativeRenderer: {} MB for vertices and constants, {}", geometry_size >> 20,
                options.GPUUploadHeapSupported ? "on the graphics card" : "in main memory");
    if (!geometry ||
        FAILED(geometry->Map(0, nullptr, reinterpret_cast<void**>(&geometry_data)))) {
      geometry_size = 0;
      list_->Close();
      return;
    }
  }

  const D3D12_CPU_DESCRIPTOR_HANDLE dsv = DepthView(0), final_dsv = DepthView(2);
  // The portal's clouds do not cover all of the picture.
  const float background[4] = {0, 0, 0, 1};  // as the game's: Flynn's ship at night has no sky
  const float nothing[4] = {};
  for (UINT place = 0; place < kPlaces; ++place) {
    list_->ClearRenderTargetView(PlaceView(place), place == kScene ? background : nothing, 0, nullptr);
  }
  list_->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
  list_->ClearDepthStencilView(final_dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
  auto draw_into = [&](UINT place, bool figure = false) {
    const D3D12_CPU_DESCRIPTOR_HANDLE view = PlaceView(place);
    const bool scene_sized = place == kScene || place == kGlow;
    list_->OMSetRenderTargets(1, &view, FALSE, scene_sized ? &dsv : figure ? &final_dsv : nullptr);
    D3D12_GPU_DESCRIPTOR_HANDLE samplers = sampler_heap_->GetGPUDescriptorHandleForHeapStart();
    if (scene_sized) samplers.ptr += 9 * device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    list_->SetGraphicsRootDescriptorTable(5, samplers);
    const D3D12_RECT scissor = {0, 0, LONG(WidthOf(place)), LONG(HeightOf(place))};
    list_->RSSetScissorRects(1, &scissor);
  };
  if (!old_skinned_) old_skinned_ = Buffer(4096, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
  auto bind = [&] {
    ID3D12DescriptorHeap* heaps[] = {srv_heap_.Get(), sampler_heap_.Get()};
    list_->SetDescriptorHeaps(2, heaps);
    list_->SetGraphicsRootSignature(root_signature_.Get());
    list_->SetGraphicsRootDescriptorTable(4, srv_heap_->GetGPUDescriptorHandleForHeapStart());
    list_->SetGraphicsRootDescriptorTable(5, sampler_heap_->GetGPUDescriptorHandleForHeapStart());
    list_->SetGraphicsRootShaderResourceView(7, old_skinned_->GetGPUVirtualAddress());
  };
  Barrier(old_skinned_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  bind();
  draw_into(kScene);
  if (!no_shadow_) {
    Upload(DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, [](uint32_t, uint8_t* out) { std::memset(out, 128, 4); }, no_shadow_);
    MakeView(no_shadow_.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kNoShadowSlot);
    Upload(DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, [](uint32_t, uint8_t* out) { std::memset(out, 255, 4); }, white_);
    MakeView(white_.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, kWhiteSlot);
  }

  UINT64 offset = 0;
  // Copies to the frame's upload memory, which is write-combined.
  auto put = [&](const void* data, size_t bytes) {
    std::memcpy(geometry_data + offset, data, bytes);
    const D3D12_GPU_VIRTUAL_ADDRESS address = geometry->GetGPUVirtualAddress() + offset;
    offset = (offset + bytes + 255) & ~UINT64(255);
    return address;
  };
  std::vector<uint32_t> swapped(1024);
  // The constants of a vertex shader (0) or pixel shader (1), and the vertices.
  auto put_floats = [&](const CapturedDraw& draw, size_t which) {
    for (size_t k = 0; k < 1024; ++k) {
      const uint32_t word = _byteswap_ulong(draw.constants[which * 1024 + k]);
      // No end: the largest number. No number: 0. See Mul.
      swapped[k] = (word & 0x7F800000) != 0x7F800000 ? word : word & 0x7FFFFF ? 0 : (word & 0x80000000) | 0x7F7FFFFF;
    }
    return put(swapped.data(), 4096);
  };
  // The copied vertex data starts at the first stream's address.
  auto set_streams = [](const CapturedDraw& draw, const Shader& vertex, Constants& constants) {
    uint32_t first_address = UINT32_MAX;
    auto address = [&](uint32_t stream) -> uint32_t {
      return _byteswap_ulong(draw.fetch_constants[stream * 2]) & 0x1FFFFFFC;
    };
    for (uint32_t stream : vertex.streams) first_address = std::min(first_address, address(stream));
    for (size_t i = 0; i < vertex.streams.size(); ++i) {
      constants.stream_base[i] = address(vertex.streams[i]) - first_address;
    }
    constants.vertex_stride = draw.format.stride;
    constants.vertex_bytes = uint32_t(draw.vertex_data.size());
  };

  // Where there is water the game first draws the level mirrored in it, into the same surface and with the alpha the scene's
  // solid things leave out. The rays mirror what is really there; those would hang upside down in the scene.
  size_t reflected = 0;  // how many draws until the last of them
  for (size_t i = 0; scene && i < frame.draws.size(); ++i) {
    const CapturedDraw& draw = frame.draws[i];
    if ((draw.color_mask & 15) != 15 || !same(*scene->first, draw) || paints_glow(draw)) continue;
    float m[16];
    Multiply(draw.model, draw.view, m);
    const float turned = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
    if (turned < 0) reflected = i + 1;
  }
  auto in_scene = [&](const CapturedDraw& draw) {
    return scene && same(*scene->first, draw) && !draw.vertex_data.empty() && !draw.index_data.empty() &&
           (size_t(&draw - frame.draws.data()) >= reflected || (draw.color_mask & 15) != 15) &&
           !paints_glow(draw);
  };
  const int view = std::clamp(REXCVAR_GET(native_renderer_view), 0, 11);
  auto glows = [&](const CapturedDraw& draw) {
    return scene && same(*scene->first, draw) && !draw.vertex_data.empty() && !draw.index_data.empty() &&
           paints_glow(draw);
  };
  auto figure = [&](const CapturedDraw& draw) {
    return !view && draw.surface_info == final_surface && draw.projection[11] != 0 &&
           !(scene && same(*scene->first, draw)) && !draw.vertex_data.empty() && !draw.index_data.empty();
  };
  // Where a draw without indices goes, by its surface. kPlaces: nowhere, it writes no colour or belongs
  // to a picture of its own (the shadow map).
  auto place_of = [&](const CapturedDraw& pass) -> UINT {
    const uint32_t surface = scene_surface_ ? scene_surface_ : 0x500;  // its width, if there was none yet
    if (!(pass.color_mask & 15) || pass.vertex_data.empty()) return kPlaces;
    if (pass.surface_info == surface) return reflected && pass.primitive_count <= reflected ? kPlaces : kScene;
    if ((pass.surface_info & 0x3FFF) * 2 == (surface & 0x3FFF)) return kHalf;
    return pass.surface_info == final_surface ? kFinal : kPlaces;
  };
  // For their glow menus paint everything once more, black, over the figure's mask, right before the pass
  // that reads the finished picture and the mask: the same vertices with another shader.
  auto painted_before = [&](size_t i) {
    const CapturedDraw& again = frame.passes[i];
    return std::any_of(frame.passes.begin(), frame.passes.begin() + i, [&](const CapturedDraw& pass) {
      return pass.pixel_shader != again.pixel_shader && pass.vertex_data == again.vertex_data;
    });
  };
  size_t masks = 0, masks_end = 0;
  for (size_t i = 0; i < frame.passes.size(); ++i) {
    const auto& fetch = frame.passes[i].texture_fetch;
    auto finished_picture = [&](size_t k) { return (fetch[k][1] & 0x3F) == 6 && fetch[k][2] == ((1079u << 13) | 1919u); };
    if (!finished_picture(0) || !finished_picture(1) || (fetch[0][1] ^ fetch[1][1]) >> 12 == 0) continue;
    masks = masks_end = i;
    // At the same place, too: the corners of all pictures are alike, and with a chest beside the health bar the colours of
    // the level and the coins, painted last, went into the mask.
    auto placed_before = [&](size_t k) {
      const CapturedDraw& again = frame.passes[k];
      return std::any_of(frame.passes.begin(), frame.passes.begin() + k, [&](const CapturedDraw& pass) {
        return pass.pixel_shader != again.pixel_shader && pass.vertex_data == again.vertex_data &&
               !std::memcmp(&pass.constants[0], &again.constants[0], 64);
      });
    };
    while (masks && placed_before(masks - 1)) --masks;
    break;  // later passes can match by what is left in a slot they do not read
  }
  // The scene's particles too are painted once more, into the mask of its glowing things, before the pass
  // that reads the scene and that mask: without blending, unlike any that belong in the scene. While a character is
  // changed for another it goes on after that pass: more of the scene, the mask taken out of it again, more of the mask,
  // now with blending, and the same pass once more.
  std::vector<bool> scene_mask(frame.passes.size());
  size_t scene_ends = SIZE_MAX;
  for (size_t i = 0; i < frame.passes.size(); ++i) {
    const auto& fetch = frame.passes[i].texture_fetch;
    auto scene_picture = [&](size_t k) { return (fetch[k][1] & 0x3F) == 6 && fetch[k][2] == ((703u << 13) | 1263u); };
    if (!scene_picture(0) || !scene_picture(1) || (fetch[0][1] ^ fetch[1][1]) >> 12 == 0) continue;
    // Later passes can match by what is left in a slot they do not read.
    if (scene_ends != SIZE_MAX && (frame.passes[i].surface_info != scene_surface_ ||
                                   (ShaderOf(frame.passes[i].pixel_shader, kPixel, frame.passes[i].booleans).textures & 3) != 3)) continue;
    for (size_t k = i; k && (scene_ends == SIZE_MAX || k - 1 > scene_ends); --k) {
      const CapturedDraw& before = frame.passes[k - 1];
      if (before.surface_info != scene_surface_ || ((before.blend_control & 0x1FFF1FFF) != 0x00010001 && !painted_before(k - 1))) break;
      scene_mask[k - 1] = true;
    }
    if (scene_ends == SIZE_MAX) scene_ends = i;
  }
  Precompile(frame.draws, [&](const CapturedDraw& draw) { return in_scene(draw) || glows(draw) || figure(draw); });
  Precompile(frame.passes, [&](const CapturedDraw& pass) { return place_of(pass) != kPlaces; });
  Lights lights = has_shadows_ && scene ? FindLights(frame, in_scene) : Lights{};
  if (!lights.found) native_capture::FrameCapture::Get().AskWhole();  // a level may come next
  wait_ = !lights.found || !had_lights_;
  had_lights_ = lights.found;
  cpu_part("its light");
  // The camera: the level's meshes are in world space, all others have matrices of their own.
  float view_from_world[16] = {};
  if (lights.found) {
    std::vector<LevelView::Seen> meshes;
    for (const CapturedDraw& draw : frame.draws) {
      if (!in_scene(draw) || draw.format.first_stream_stride) continue;
      LevelView::Matrix view;
      Multiply(draw.model, draw.view, view.data());
      meshes.push_back({{draw.fetch_constants[95 * 2], draw.vertex_count, draw.first_index, draw.index_count}, view, draw.depth_offset > kSkyDepth});
    }
    if (portal) {
      // Far from any level, whose light is remembered by place. Its y axis points down.
      for (int k = 0; k < 4; ++k) view_from_world[k * 5] = k == 1 ? -1.0f : 1.0f;
      view_from_world[12] = 3000;
      // Its lamps have theirs pointing up: the main one is over the figure. A little toward the camera, for its face.
      float* const sun = lights.to_light[0];
      sun[1] = -std::fabs(sun[1]), sun[2] += 0.6f;
      const float length = std::sqrt(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);
      for (int k = 0; k < 3; ++k) sun[k] /= length;
    } else if (const auto found = level_view_.Find(meshes, frame.whole); found.seen) {
      std::copy_n(found.seen->view.begin(), 16, view_from_world);
      // Nothing of the level in the picture, as on Flynn's ship: the camera moved as it did seen from what is there most.
      const LevelView::Key& mesh = found.seen->mesh;
      const auto before = old_meshes_.find({mesh[0], mesh[2], mesh[3], 0});
      float model_from_view[16], then_from_now[16];
      if (!found.sure && old_known_ && before != old_meshes_.end() && Invert(before->second.view_from_model, model_from_view)) {
        Multiply(model_from_view, found.seen->view.data(), then_from_now);
        Multiply(old_view_from_world_, then_from_now, view_from_world);
      }
      // What is there most may fly and rock itself, as that ship does in the opening film: it turned the sky by some
      // pixels a frame, and the ship trembled before it. The sky has the camera's true turn, only not its place.
      if (float world_from_view[16]; found.sky && Invert(view_from_world, world_from_view)) {
        std::copy_n(found.sky->view.begin(), 12, view_from_world);
        for (int k = 0; k < 3; ++k) {
          view_from_world[12 + k] = 0;
          for (int row = 0; row < 3; ++row) view_from_world[12 + k] -= world_from_view[12 + row] * view_from_world[row * 4 + k];
        }
      }
      // The main lamp shines from below in the village and at the giant robot, where only figures ever see it: as the
      // sun it would light nothing. At least 20 degrees above the ground, from the same side.
      constexpr float kLowest = 0.34f;
      const float* const up = &view_from_world[4];
      float* const sun = lights.to_light[0];
      const float height = sun[0] * up[0] + sun[1] * up[1] + sun[2] * up[2], flat = std::sqrt(std::max(1 - height * height, 0.0f));
      if (height < kLowest && flat > 0.01f) {
        for (int k = 0; k < 3; ++k) sun[k] = (sun[k] - height * up[k]) / flat * std::sqrt(1 - kLowest * kLowest) + kLowest * up[k];
      }
    }
    shadows_.Begin();
  }
  // For FSR the shift of this frame's picture; for it and the traced light where things were in the last one.
  float jitter[2] = {}, world_now_from_view[16] = {}, camera_old_from_view[16] = {};
  const bool scaled = upscaler_ && lights.found && !view;
  if (scaled) upscaler_.NextJitter(jitter);
  const bool camera_known = old_known_ && Invert(view_from_world, world_now_from_view);
  if (camera_known) Multiply(world_now_from_view, old_view_from_world_, camera_old_from_view);
  else for (int k = 0; k < 4; ++k) camera_old_from_view[k * 5] = 1;
  // Whether a scene that seems to hang while its effects go on does so in the game, as when a blow lands, or only here.
  uint64_t figures_now = 14695981039346656037ull, effects_now = figures_now;
  int looked_at = 0;
  for (const CapturedDraw& draw : frame.draws) {
    if (!lights.found || looked_at == 8) break;
    if (!in_scene(draw) || !draw.format.first_stream_stride) continue;
    ++looked_at;
    for (size_t i = 0; i < 1024; ++i) figures_now = (figures_now ^ draw.constants[i]) * 1099511628211ull;
  }
  for (const CapturedDraw& pass : frame.passes) {
    if (!lights.found || place_of(pass) != kScene) continue;
    for (size_t i = 0; i < std::min<size_t>(pass.vertex_data.size(), 1024); ++i) effects_now = (effects_now ^ pass.vertex_data[i]) * 1099511628211ull;
  }
  if (looked_at && figures_now == figures_then_ && !std::memcmp(view_from_world, old_view_from_world_, 64)) {
    stood_ += effects_now != effects_then_;
  } else {
    if (stood_ >= 3) REXLOG_INFO("NativeRenderer: the game's own scene stood still for {} pictures while its effects moved", stood_);
    stood_ = 0;
  }
  figures_then_ = figures_now;
  effects_then_ = effects_now;
  std::map<std::array<uint32_t, 4>, Placed> new_meshes;
  auto set_place = [&](Constants& constants) {  // in the scene's picture
    constants.jitter[0] = 2 * jitter[0] / width_;
    constants.jitter[1] = -2 * jitter[1] / height_;
    constants.size[0] = float(width_);
    constants.size[1] = float(height_);
  };
  // The sun and the light from all around in linear units, from the lamps the game lights its characters
  // with. The first of the two fill lights is the sky's, from above; the level's shade has 0.7 of it.
  float sun_light[3] = {}, sky_light[3] = {};
  const float glow_strength = kGlowStrength * std::clamp(float(REXCVAR_GET(native_renderer_glow)), 0.0f, 10.0f);
  auto linear = [](float shown) { return std::pow(std::max(shown, 0.0f), 2.2f); };
  for (int k = 0; k < 3; ++k) {
    const float ambient = lights.ambient[k];
    sun_light[k] = kSunStrength * (linear(lights.light[0][k] + ambient) - linear(ambient));
    sky_light[k] = kSkyStrength * linear(ambient + 0.7f * lights.light[1][k]);
  }
  if (portal) {  // the light from all around has the colour of its clouds, which the artists gave their vertices
    float cloud[3] = {}, bright = 0, was = 0;
    for (const CapturedDraw& draw : frame.draws) {
      if (!in_scene(draw) || (draw.depth_control & 6) == 6) continue;
      if (std::any_of(draw.format.elements.begin(), draw.format.elements.end(), [](const auto& element) { return element.usage == 6; })) break;  // the figure
      const auto color = MeanColor(draw);
      for (int k = 0; k < 3; ++k) cloud[k] += linear(color[k]);
    }
    constexpr float kWeight[3] = {0.2126f, 0.7152f, 0.0722f};
    for (int k = 0; k < 3; ++k) bright += kWeight[k] * cloud[k], was += kWeight[k] * sky_light[k];
    for (int k = 0; k < 3 && bright > 0; ++k) sky_light[k] = 0.25f * (sky_light[k] + cloud[k] * was / bright);
  }
  // Rooms and caves have no roof, for the camera, and a sun like the one outside, only weaker: what light there is should
  // come from their lamps and crystals. 0.31 to 0.37 inside, 0.5 and more outside. Where the lamps are known, no sun at all.
  // Nor in a level without a sky, however bright the lamp of its characters: a whole frame has all there is of it.
  if (frame.whole && lights.found && !portal) {
    const bool closed = std::none_of(frame.draws.begin(), frame.draws.end(), [&](const CapturedDraw& draw) { return in_scene(draw) && draw.depth_offset > kSkyDepth; });
    if (closed != closed_) REXLOG_INFO("NativeRenderer: {} sky in this level", closed ? "no" : "a");
    closed_ = closed;
  }
  const bool closed = closed_ && !portal;
  // In flight Flynn's ship lights its figures as on deck, 0.79, in its rooms too: there it is the ceiling that tells.
  if (float world_from_view[16]; !portal && lights.found && Invert(view_from_world, world_from_view)) {
    const bool jumped = SeeGround(frame, view_from_world, world_from_view);
    std::lock_guard lock(SeenGround::Get().mutex);
    const auto& ground = SeenGround::Get().ground;
    // Over the figure closest to the camera: that itself hangs in the ceiling's cloths, or outside the wall.
    DrawnGround::Point at = {world_from_view[12], world_from_view[13], world_from_view[14]};
    const auto& figures = SeenGround::Get().figures;
    auto apart = [camera = at](const DrawnGround::Point& one) { return std::hypot(one[0] - camera[0], one[1] - camera[1], one[2] - camera[2]); };
    const auto closest = std::min_element(figures.begin(), figures.end(), [&](const auto& a, const auto& b) { return apart(a) < apart(b); });
    if (closest != figures.end() && apart(*closest) < 40) at = {(*closest)[0], (*closest)[1] + 1, (*closest)[2]};
    under_roof_ = low_sky_ && ground && ground->Covered(at, under_roof_);
    const float there = under_roof_;
    covered_ = jumped || wait_ ? there : std::clamp(there, covered_ - 0.05f, covered_ + 0.05f);
  }
  const float dim = std::clamp((0.5f - *std::max_element(lights.light[0], lights.light[0] + 3)) / 0.1f, 0.0f, 1.0f);
  // The deck of Flynn's ship at night has no sky either, but ground its artists painted sunlit: 0.94, that of a cavern 0.35.
  const float painted_ground = 0.2126f * mood_.ground[0] + 0.7152f * mood_.ground[1] + 0.0722f * mood_.ground[2];
  const float inside = portal ? 0 : std::max({dim, covered_, closed ? std::clamp((0.8f - painted_ground) / 0.2f, 0.0f, 1.0f) : 0.0f});
  for (int k = 0; k < 3; ++k) {
    sun_light[k] *= 1 - (hidden_lamps_.empty() && !closed ? 0.65f : 1) * inside;
    sky_light[k] *= 1 - (hidden_lamps_.empty() ? 0.35f : 0.7f) * inside;
    room_light_[k] += (wait_ ? 1 : 0.05f) * (room_light_there_[k] - room_light_[k]);
  }
  // A room whose artists gave its walls more light than that, beside the lamps', has that instead: the blue of an evening on
  // Flynn's ship, where the lamp shines on the floor alone and the walls were black. At most twice as bright, or it is no
  // longer the lamps that light it; in a cavern without a roof twelve times, one lamp of its many had made it dark.
  if (inside > 0 && !closed && !hidden_lamps_.empty()) {
    auto brightness = [](const auto& color) { return 0.2126f * color[0] + 0.7152f * color[1] + 0.0722f * color[2]; };
    const float sky = brightness(sky_light), room = brightness(room_light_);
    // Without a roof it comes from above, and what faces up has it all: as much as the ground was painted with. Not
    // where that is far more than the lamps leave: then it is their light, as on the floor of the room with the lock.
    const float all = std::lerp(std::clamp(painted_ground / std::pow(2.0f, 2.2f), room, 2 * room), room, covered_);
    const float much = std::clamp((all / std::max(sky, 1e-4f) - 1) / 0.5f, 0.0f, 1.0f) * inside;
    for (int k = 0; k < 3; ++k) sky_light[k] = std::lerp(sky_light[k], room_light_[k] / std::max(room, 1e-4f) * std::min(all, std::lerp(12.0f, 2.0f, covered_) * sky), much);
  }
  // Those lamps are made for the characters, and some levels' are green where the level is blue. The sun has the colour the
  // artists gave the level then, and the light from all around has half of its shade's; what that gains the sun loses.
  if (float world_from_view[16]; !portal && lights.found && Invert(view_from_world, world_from_view)) {
    const std::array<float, 3> camera = {world_from_view[12], world_from_view[13], world_from_view[14]};
    if (frame.whole && std::hypot(camera[0] - mood_sought_at_[0], camera[1] - mood_sought_at_[1], camera[2] - mood_sought_at_[2]) > 40) {
      mood_sought_at_ = camera;
      if (const Mood mood = MoodOf(frame, view_from_world, camera); mood.lit[1] > 0) mood_there_ = mood;
      if (mood_.lit[1] <= 0 || wait_) mood_ = mood_there_;
    }
    auto brightness = [](const auto& color) { return 0.2126f * color[0] + 0.7152f * color[1] + 0.0722f * color[2]; };
    for (int k = 0; k < 3; ++k) {
      mood_.shade[k] += 0.02f * (mood_there_.shade[k] - mood_.shade[k]);
      mood_.lit[k] += 0.02f * (mood_there_.lit[k] - mood_.lit[k]);
      mood_.ground[k] += 0.02f * (mood_there_.ground[k] - mood_.ground[k]);
      mood_.below[k] += 0.02f * (mood_there_.below[k] - mood_.below[k]);
    }
    const float shade = brightness(mood_.shade), lit = brightness(mood_.lit), sky = brightness(sky_light), sun = brightness(sun_light);
    if (shade > 0 && lit > 0 && inside <= 0) {  // rooms and caverns are lit by their lamps
      const float new_sky = std::clamp(shade, sky, 1.2f * sky), new_sun = std::max(sun + sky - new_sky, 0.5f * sun);
      const float cold = std::clamp((1 - sun_light[0] / std::max(sun_light[1], 1e-4f)) / 0.25f, 0.0f, 1.0f);  // a warm lamp is a sun
      float color[3];
      for (int k = 0; k < 3; ++k) {
        sky_light[k] = new_sky * std::lerp(sky_light[k] / std::max(sky, 1e-4f), mood_.shade[k] / shade, 0.5f);
        color[k] = std::max(mood_.lit[k] - mood_.shade[k], 0.1f * lit);
      }
      const float painted = std::max(brightness(color), 1e-4f);
      for (int k = 0; k < 3; ++k) sun_light[k] = new_sun * std::lerp(sun_light[k] / std::max(sun, 1e-4f), color[k] / painted, cold);
    }
    // How strong they are too: those lamps are to show the figures, and with them the sunlit ground of a level was half as
    // bright as its artists have it. The game's shaders double what the vertices hold. Only more sun, never less: ground
    // that is painted dark lies in the shade.
    if (const float ground = brightness(mood_.ground) / std::pow(2.0f, 2.2f), below = brightness(mood_.below) / std::pow(2.0f, 2.2f); ground > 0) {
      float height = 0;  // of the sun
      for (int i = 0; i < 3; ++i) height += lights.to_light[0][i] * world_from_view[i * 4 + 1];
      const float outside = 1 - std::min(inside * 3, 1.0f);
      auto times = [&](float to, const float* light, float least, float most) {
        return std::lerp(1.0f, std::clamp(std::pow(to / std::max(brightness(std::span(light, 3)), 1e-4f), 0.75f), least, most), outside);
      };
      const float to_sky = 2 * below, to_sun = std::max(ground - to_sky, 0.0f) / std::max(height, 0.4f);  // the light that is thrown back comes on top
      const float sky_times = times(to_sky, sky_light, 0.8f, 1), sun_times = closed ? 1 : times(to_sun, sun_light, 1, 3);  // that of the ship at night is bright already
      for (int k = 0; k < 3; ++k) sky_light[k] *= sky_times, sun_light[k] *= sun_times;
    }
  }
  const float sky_before = hidden_lamps_.empty() ? 1 : (1 - 0.35f * inside) / (1 - 0.7f * inside);
  auto set_light = [&](Constants& constants) {
    std::copy_n(lights.to_light[0], 3, constants.to_sun);
    std::copy_n(sun_light, 3, constants.sun_light);
    std::copy_n(sky_light, 3, constants.sky_light);
    constants.sky_light[3] = sky_before;
    constants.sun_slot = UINT(kShadowSlots) + NativeShadows::kSun;
    constants.light_slot = UINT(kShadowSlots) + NativeShadows::kLight;
    constants.normals_slot = kNormalsSlot;
    constants.mirror_slot = UINT(kShadowSlots) + NativeShadows::kMirror;
    constants.air_slot = UINT(kShadowSlots) + NativeShadows::kAir;
  };

  // How much each mesh glows, 0 to 1, as the game's artists set it for the bloom: a constant of the shader that
  // paints the mask. By where its vertices are and which of its indices are drawn.
  auto constant = [](const CapturedDraw& draw, size_t word) {  // of the pixel shader
    const uint32_t swapped_word = _byteswap_ulong(draw.constants[1024 + word]);
    float value;
    std::memcpy(&value, &swapped_word, 4);
    return value;
  };
  auto mesh_of = [](const CapturedDraw& draw) {
    return std::array<uint32_t, 3>{draw.fetch_constants[95 * 2], draw.first_index, draw.index_count};
  };
  constexpr size_t kMaskWords = 30;
  std::map<std::array<uint32_t, 3>, float> glow_of;
  std::map<std::array<uint32_t, 3>, std::array<float, 3>> tint_of;  // the portal's: the colour of the element
  // What the game lights up for a moment, as a crystal that is struck, it paints brighter than its paint (0.5: as it is).
  // Two of a kind have the same mesh, so by the place too, the first constants of both draws.
  std::map<std::pair<std::array<uint32_t, 3>, std::array<uint32_t, 16>>, std::array<float, 3>> struck_of;
  auto placed_mesh = [&](const CapturedDraw& draw) {
    std::array<uint32_t, 16> place;
    std::copy_n(draw.constants.begin(), 16, place.begin());
    return std::pair(mesh_of(draw), place);
  };
  for (const CapturedDraw& draw : frame.draws) {
    if (lights.found && glows(draw) && draw.pixel_shader.size() == kMaskWords) {
      glow_of[mesh_of(draw)] = std::clamp(constant(draw, 6), 0.0f, 1.0f);
      const std::array<float, 3> tint = {constant(draw, 0), constant(draw, 1), constant(draw, 2)};
      if (portal) tint_of[mesh_of(draw)] = tint;
      else if (std::max({tint[0], tint[1], tint[2]}) > 0.53f) struck_of[placed_mesh(draw)] = tint;
    }
  }
  // What a character always has, as Hot Dog, is its own. A flash, as when it collects something, has the game's bloom
  // already: of the paint and the light a third of it is enough.
  const float since = std::chrono::duration<float>(start - last_glow_).count();
  last_glow_ = start;
  std::map<std::array<uint32_t, 3>, float> steady;
  for (auto& [mesh, strength] : glow_of) {
    const auto before = steady_glow_.find(mesh);
    float& kept = steady[mesh] = before == steady_glow_.end() ? strength : std::min(strength, before->second + since / 3);
    strength = std::max(kept, strength / 3);
  }
  steady_glow_ = std::move(steady);
  // The scene's sprites that add their colour to it give light too. Their vertices are in world space: three
  // floats, a colour, two texture coordinates.
  auto add_sprites = [&](const CapturedDraw& pass, const Constants& constants, const std::vector<uint16_t>& indices) {
    constexpr size_t kSpriteWords = 39, kBytes = 24;
    if (!lights.found || pass.pixel_shader.size() != kSpriteWords || (pass.blend_control >> 8 & 31) != 1 ||
        !constants.textures[0][0] || pass.vertex_data.size() < size_t(pass.first_index + pass.vertex_count) * kBytes) {
      return;
    }
    std::vector<float> corners;
    std::vector<uint32_t> surfaces(indices.size() / 3 * 4);
    uint64_t color[3] = {};
    for (size_t i = 0; i < indices.size(); ++i) {
      const uint8_t* vertex = &pass.vertex_data[indices[i] * kBytes];
      float read[6];
      for (int k = 0; k < 6; ++k) {
        const uint32_t word = Load32(vertex + 4 * k);
        std::memcpy(&read[k], &word, 4);
      }
      for (int k = 0; k < 3; ++k) {
        corners.push_back(read[0] * view_from_world[k] + read[1] * view_from_world[4 + k] +
                          read[2] * view_from_world[8 + k] + view_from_world[12 + k]);
        color[k] += vertex[13 + k];
      }
      using DirectX::PackedVector::XMConvertFloatToHalf;
      surfaces[i / 3 * 4 + i % 3] = XMConvertFloatToHalf(read[4]) | uint32_t(XMConvertFloatToHalf(read[5])) << 16;
      surfaces[i / 3 * 4 + 3] |= uint32_t(vertex[12] >> 3) << (16 + 5 * (i % 3));
    }
    // As its shader: twice the vertices' colour, twice a constant's.
    NativeShadows::Look look = {constants.textures[0][0], constants.textures[0][1]};
    for (int k = 0; k < 3; ++k) {
      const float shown = 4 * constant(pass, 4 + k) * constant(pass, 7) * color[k] / (255.0f * indices.size());
      look.glow[k] = glow_strength * kSpriteStrength / kGlowStrength * linear(shown);
    }
    shadows_.AddSprites(corners, surfaces, look);
  };

  // What is needed to draw a mesh once its data is in place.
  struct Ready {
    ID3D12PipelineState* first_pipeline = nullptr;  // of what has no holes: its depth alone, before that of all others
    ID3D12PipelineState *pipeline, *depth_pipeline;  // depth_pipeline: depth, normals and motion, or motion alone
    D3D12_GPU_VIRTUAL_ADDRESS constants, depth_constants, floats[2], vertices;
    D3D12_INDEX_BUFFER_VIEW indices;
    D3D_PRIMITIVE_TOPOLOGY topology;
    D3D12_VIEWPORT viewport;
    UINT first, count;
    uint32_t number;  // in the frame; the draws without indices follow the others
    UINT place;
    uint32_t reads;  // a bit for each place
    std::array<uint8_t, 16> places;  // that its textures are, kPlaces: another one
    static uint8_t PlaceOf(UINT slot) { return uint8_t(slot >= kPlaceSlots && slot < kPlaceSlots + UINT(kPlaces) ? slot - kPlaceSlots : UINT(kPlaces)); }
    bool over = false;  // a menu's figure, on top of the finished picture
    bool sheet = false;  // of leaves, cut out softly
    bool only_moves = false;  // no light falls on it: its motion alone goes before the picture
    bool resolve = false;  // the scene is done before it
    bool covers = false;  // all of where it is drawn, with colours of its own
    bool corner = false;  // of the finished picture, darkened
    uint32_t* textures = nullptr;  // its constants', if it reads any of the places: first which place, see kPlaceSlots
  };
  std::vector<Ready> ready, cracks;  // cracks: once more, for the mask of the bloom
  struct Sky {
    size_t mesh;  // of ready
    Constants constants;
  };
  std::vector<Sky> sky;
  const CapturedDraw* surface = nullptr;  // the first one shadows fall on
  // The meshes the GPU deforms, for the ray tracing scene.
  struct Skinning {
    ID3D12PipelineState* pipeline;
    D3D12_GPU_VIRTUAL_ADDRESS constants, floats, vertices;
    UINT count;
  };
  std::vector<Skinning> skinnings;
  bool figure_drawn = false, pool_drawn = false;  // the portal's: the figure's flames come after it
  auto add_skinned = [&](const CapturedDraw& draw, const NativeShadows::Look& look,
                         const float eye_from_clip[16], D3D12_GPU_VIRTUAL_ADDRESS floats,
                         D3D12_GPU_VIRTUAL_ADDRESS vertices) {
    const Shader& skin = ShaderOf(draw.vertex_shader, kSkin, draw.booleans);
    if (!skin.skin) return UINT32_MAX;
    Constants constants = {};
    constants.baked_offset = -1;  // 0 took the bytes of its places for a colour
    set_streams(draw, skin, constants);
    std::memcpy(constants.eye_from_clip, eye_from_clip, 64);
    constants.vertex_count = draw.vertex_count;
    constants.skinned_at = shadows_.AddSkinned(draw, look);
    if (constants.skinned_at == UINT32_MAX) return UINT32_MAX;
    skinnings.push_back({skin.skin.Get(), put(&constants, sizeof(constants)), floats ? floats : put_floats(draw, 0),
                         vertices ? vertices : put(draw.vertex_data.data(), draw.vertex_data.size()),
                         draw.vertex_count});
    return constants.skinned_at;
  };

  size_t drawn = 0, no_texture = 0, no_shader = 0, with_maps = 0;
  // Fills in the draw's textures. Returns the places it reads, a bit each.
  auto set_textures = [&](const CapturedDraw& draw, const Shader& pixel, Constants& constants, uint64_t contents[4]) {
    uint32_t reads = 0, scene_address = 0;
    for (uint32_t i = 0; i < 16; ++i) {
      if (!((pixel.textures >> i) & 1)) continue;
      const uint32_t* fetch = draw.texture_fetch[i];
      const uint32_t format = fetch[1] & 0x3F, clamp_u = (fetch[0] >> 10) & 7, clamp_v = (fetch[0] >> 13) & 7;
      const uint32_t width = (fetch[2] & 0x1FFF) + 1, height = ((fetch[2] >> 13) & 0x1FFF) + 1;
      UINT& slot = constants.textures[i][0];
      constants.textures[i][1] = std::min(clamp_u, 2u) + 3 * std::min(clamp_v, 2u);
      // Textures the GPU drew are not in the game's memory. The sun's shadow on the screen: none
      // yet; the shaders double it, so 0.5 changes nothing. The scene so far, 1264x704 in the game, and
      // its depth; one that reads two such pictures puts the glow mask into the scene.
      if (i == 12) {
        slot = kNoShadowSlot;
      } else if (width == 1264 && height == 704 && (format == 22 || format == 23)) {
        reads |= 1 << kScene;
        slot = kSceneDepthSlot;
      } else if (format == 6 && ((width == 1264 && height == 704) || (width == 632 && height == 352))) {
        const uint32_t address = fetch[1] >> 12;
        const UINT place = width == 632 ? kHalf : scene_address && address != scene_address ? kGlow : kScene;
        if (place == kScene) scene_address = address;
        reads |= 1 << place;
        slot = kPlaceSlots + place;
      } else if (format == 6 && width == 1920 && height == 1080) {
        // The same two of the finished picture: menus glow too.
        const uint32_t address = fetch[1] >> 12;
        const UINT place = scene_address && address != scene_address ? kFinalGlow : kFinal;
        if (place == kFinal) scene_address = address;
        reads |= 1 << place;
        slot = kPlaceSlots + place;
      } else {
        slot = TextureSlot(fetch, i < 4 ? &contents[i] : nullptr, nullptr, !draw.index_data.empty());
        no_texture += slot == 0;
      }
    }
    return reads;
  };
  auto set_depth = [&](Constants& constants) {
    const CapturedDraw& any = surface ? *surface : *scene->first;
    constants.far_depth = any.depth_offset - any.projection[10] * any.depth_scale;
    constants.scene_depth = kSceneDepthSlot;
  };
  bool done = false;  // the scene
  // The title's logo comes after the pass that ends the scene: that pass waits for it, or the logo would be a hole.
  const size_t last_in_scene = frame.draws.rend() - std::find_if(frame.draws.rbegin(), frame.draws.rend(), [&](const CapturedDraw& draw) { return in_scene(draw) && !(portal && glows(draw)); });
  auto add_pass = [&](const CapturedDraw& pass) {
    UINT place = place_of(pass);
    if (place == kPlaces) return;
    const size_t number = &pass - frame.passes.data();
    const bool mask = place == kFinal && number >= masks && number < masks_end;
    // The portal's clouds and sparks belong to its scene, the writing and the bloom don't. Nor does the black sheet that
    // begins the mask, right after the last of the scene: it hid all behind the middle of the figure.
    if (portal && place == kFinal && !mask && !done && pass.primitive_count <= last_in_scene) place = kScene;
    if (mask || (place == kScene && scene_mask[number])) place = mask ? kFinalGlow : kGlow;
    if (view && place != kScene) return;
    const Shader& vertex = ShaderOf(pass.vertex_shader, kVertex, pass.booleans);
    const Shader& pixel = ShaderOf(pass.pixel_shader, kPixel, pass.booleans);
    // Only its stream 0 is captured, which is fetch constant 95.
    const bool readable = vertex.code && pixel.code && vertex.streams.size() == 1 && vertex.streams[0] == 95;
    ID3D12PipelineState* pipeline = readable ? Pipeline(pass, vertex, pixel, Output::kColor) : nullptr;
    // Triangle lists, fans, strips, rectangles by three corners, quads.
    std::vector<uint16_t> indices;
    const uint32_t first = pass.first_index, count = pass.vertex_count;
    auto add = [&](std::initializer_list<uint32_t> corners) {
      for (uint32_t corner : corners) indices.push_back(uint16_t(first + corner));
    };
    if (first + count <= 0x10000) {
      switch (pass.primitive_type) {
        case 4: for (uint32_t i = 0; i + 2 < count; i += 3) add({i, i + 1, i + 2}); break;
        case 5: for (uint32_t i = 1; i + 1 < count; ++i) add({0, i, i + 1}); break;
        case 6: for (uint32_t i = 0; i + 2 < count; ++i) add({i, i + 1, i + 2}); break;
        case 13: for (uint32_t i = 0; i + 3 < count; i += 4) add({i, i + 1, i + 2, i, i + 2, i + 3}); break;
        default: break;  // rectangles have not been seen
      }
    }
    if (!pipeline || indices.empty()) {
      ++no_shader;
      return;
    }
    Constants constants = {};
    constants.projection[0] = constants.projection[1] = 1;
    const uint32_t alpha_test = pass.color_control & 15;
    constants.alpha_cut = alpha_test == 12 || alpha_test == 14 ? pass.alpha_ref : -1.0f;
    constants.normal_offset = constants.tangent_offset = constants.baked_offset = -1;
    set_streams(pass, vertex, constants);
    uint64_t contents[4] = {};
    uint32_t reads = set_textures(pass, pixel, constants, contents);
    // The scene is done with the first pass that takes it for the bloom or the finished picture.
    const bool resolve = portal ? !done && place == kFinal : !done && (reads & 1) && (place == kHalf || place == kFinal || (reads >> kGlow & 1));
    done |= resolve;
    if (done) {
      if (place == kScene) place = kDone;
      if (reads & 1) reads = (reads & ~1u) | 1 << kDone;
      for (auto& texture : constants.textures) {
        if (texture[0] == kPlaceSlots + UINT(kScene)) texture[0] = kPlaceSlots + UINT(kDone);
      }
    }
    constants.brightest = Brightest(pass);
    if (place == kHalf && constants.textures[0][0] == kPlaceSlots + UINT(kHalf)) constants.textures[0][2] = 1;
    // The bloom takes what the game's does: nothing above white.
    if (constants.brightest > 1 && place != kScene && place != kDone && place != kFinal) constants.brightest = 1;
    if (place == kScene || place == kGlow) set_place(constants);
    if (place == kScene && !portal) add_sprites(pass, constants, indices);
    if (view) return;  // of the effects only the light is looked at
    if (place == kScene && lights.found && !portal && pixel.textures == 1 && (pass.blend_control & 0x1FFF) == 0x0706) {
      bool solid = false;
      TextureSlot(pass.texture_fetch[0], nullptr, &solid);
      constants.kind = solid ? 2 : 5;
      set_light(constants);
      if (solid) {
        set_depth(constants);
        reads |= 1 << kScene;
      }
    }
    uint32_t* const textures_put = reinterpret_cast<uint32_t*>(geometry_data + offset + offsetof(Constants, textures));
    Ready mesh = {nullptr, pipeline, nullptr, put(&constants, sizeof(constants)), 0,
                  {put_floats(pass, 0), put_floats(pass, 1)},
                  put(pass.vertex_data.data(), pass.vertex_data.size())};
    mesh.indices = {put(indices.data(), indices.size() * 2), UINT(indices.size() * 2), DXGI_FORMAT_R16_UINT};
    mesh.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    mesh.viewport = {0, 0, float(WidthOf(place)), float(HeightOf(place)), std::clamp(pass.depth_offset, 0.0f, 1.0f),
                     std::clamp(pass.depth_offset + pass.depth_scale, 0.0f, 1.0f)};
    mesh.count = UINT(indices.size());
    mesh.number = uint32_t(frame.draws.size() + (&pass - frame.passes.data()));
    mesh.place = place;
    mesh.over = mask;
    mesh.reads = reads;
    mesh.resolve = resolve;
    if (reads) mesh.textures = textures_put;
    for (UINT i = 0; i < 16; ++i) mesh.places[i] = Ready::PlaceOf(constants.textures[i][0]);
    mesh.covers = Covers(pass, WidthOf(place), HeightOf(place));
    mesh.corner = place == kFinal && !mesh.covers && Corner(pass);
    if (reads & (1 << kGlow | 1 << kFinalGlow)) {  // the mask is done but for these
      ready.insert(ready.end(), cracks.begin(), cracks.end());
      cracks.clear();
    }
    ready.push_back(mesh);
  };
  size_t next_pass = 0;
  auto add_passes_before = [&](size_t draw) {
    for (; next_pass < frame.passes.size() && frame.passes[next_pass].primitive_count <= draw; ++next_pass) {
      if (next_pass >= scene_ends && draw < last_in_scene) break;
      add_pass(frame.passes[next_pass]);
    }
  };
  std::set<std::array<uint32_t, 3>> figures;
  // With the shield up all of the picture gets other shaders at once. Until the pipelines of those are there each mesh
  // keeps the ones it had, or most would be gone for seconds.
  if (!lights.found) drawn_.clear();
  cpu_part("camera and light");
  // Where a wall hides the player's figure the game shows it faintly: it forgets the depth of all else, lays that of the
  // figure alone and draws it over the picture. The depth is needed here, so it is drawn where it is behind something.
  std::set<std::array<uint32_t, 3>> laid;
  std::set<const CapturedDraw*> through;
  for (CapturedDraw& draw : frame.draws) {
    if (!lights.found || !in_scene(draw)) continue;
    // Solid: hot air and water lay their depth first too, blended, and were drawn over what stands before them.
    if (!(draw.color_mask & 15) && (draw.depth_control & 6) == 6 && (draw.blend_control & 0x1FFF) == 1) laid.insert(mesh_of(draw));
    else if ((draw.depth_control & 6) == 2 && (draw.blend_control & 0x1FFF) == 0x0706 && laid.contains(mesh_of(draw))) draw.depth_control = (draw.depth_control & ~0x70) | 0x40, through.insert(&draw);
  }
  std::vector<LookKey> look_keys(frame.draws.size());
  size_t stand_ins = 0;
  for (CapturedDraw& draw : frame.draws) {
    if (!lights.found || !in_scene(draw) || glows(draw)) continue;
    const std::array<uint32_t, 3> state = {DepthState(draw), draw.blend_control & 0x1FFF1FFF, draw.color_mask & 15};
    LookKey& key = look_keys[&draw - frame.draws.data()];
    key = {ShaderKey(draw.vertex_shader, kVertex, draw.booleans), ShaderKey(draw.pixel_shader, kPixel, draw.booleans), state[0], state[1], state[2]};
    const std::array<uint32_t, 3> mesh = mesh_of(draw);
    const std::array<uint32_t, 6> place = {mesh[0], mesh[1], mesh[2], state[0], state[1], state[2]};
    if (drawn_looks_.contains(key)) {
      DrawnLook& look = drawn_[place];
      if (look.key == key) continue;
      look = {key, draw.vertex_shader, draw.pixel_shader, {draw.constants.begin() + 1024, draw.constants.end()}};
      std::copy_n(draw.booleans, 8, look.booleans);
      continue;
    }
    const auto last = drawn_.find(place);
    if (wait_ || last == drawn_.end()) continue;
    const DrawnLook& look = last->second;
    const size_t pending = pending_;
    const Shader& vertex = ShaderOf(draw.vertex_shader, kVertex, draw.booleans);
    const Shader& pixel = ShaderOf(draw.pixel_shader, kPixel, draw.booleans);
    for (uint32_t i = 0; vertex.code && pixel.code && i <= uint32_t(Output::kNormalsSeen); ++i) {
      if (drawn_looks_[look.key] >> i & 1) Pipeline(draw, vertex, pixel, Output(i));
    }
    if (pending_ == pending) continue;
    pending_ = pending;
    // shortcut: the old vertex shader gets the new one's constants, whose places have been the same in all shaders seen;
    // keep the old ones, but for the camera, if meshes jump when shaders change.
    key = look.key;
    draw.vertex_shader = look.vertex_shader;
    draw.pixel_shader = look.pixel_shader;
    std::copy_n(look.booleans, 8, draw.booleans);
    std::copy(look.constants.begin(), look.constants.end(), draw.constants.begin() + 1024);
    ++stand_ins;
  }
  if (stand_ins && !stood_in_) REXLOG_INFO("NativeRenderer: {} meshes keep their old shaders until the new ones are ready", stand_ins);
  stood_in_ = stand_ins;
  for (const CapturedDraw& draw : frame.draws) {
    const bool over = figure(draw) || (portal && glows(draw)), glow = over ? paints_glow(draw) : glows(draw);
    if (!in_scene(draw) && !glow && !over) continue;
    add_passes_before(&draw - frame.draws.data());
    if (view && glow) continue;
    const Shader& vertex = ShaderOf(draw.vertex_shader, kVertex, draw.booleans);
    const Shader& pixel = ShaderOf(draw.pixel_shader, kPixel, draw.booleans);
    ID3D12PipelineState* pipeline = vertex.code && pixel.code ? Pipeline(draw, vertex, pixel, Output::kColor) : nullptr;
    if (!pipeline) {
      ++no_shader;
      continue;
    }

    Constants constants = {};
    Multiply(draw.model, draw.view, constants.view_from_model);
    constants.projection[0] = draw.projection[0];
    constants.projection[1] = draw.projection[5];
    // Alpha test on (bit 3) with greater or greater-or-equal, the only sensible cut-outs.
    const uint32_t alpha_test = draw.color_control & 15;
    constants.alpha_cut = alpha_test == 12 || alpha_test == 14 ? draw.alpha_ref : -1.0f;
    constants.view = (view > 6 && view < 11) || ((view == 4 || view == 5 || view == 11) && !lights.found) ? 0 : uint32_t(view);

    set_streams(draw, vertex, constants);
    constants.normal_offset = constants.tangent_offset = constants.baked_offset = -1;
    constants.layer_share = draw.layer_share;
    constants.brightest = Brightest(draw);
    bool skinned = false, colored = false;
    for (const auto& element : draw.format.elements) {
      if (element.usage == 1 && element.type == 0x28) constants.normal_offset = element.offset;
      if (element.usage == 4 && element.type == 5) {
        const auto stream = std::find(vertex.streams.begin(), vertex.streams.end(), draw.format.first_stream_stride ? 94 : 95);
        if (stream != vertex.streams.end()) constants.baked_offset = element.offset;
        constants.baked_stream = uint32_t(stream - vertex.streams.begin());
        constants.baked_stride = draw.format.Stride(element);
      }
      if (element.usage == 2 && element.type == 3) constants.tangent_offset = element.offset;
      skinned |= element.usage == 6;
      colored |= element.usage == 4;
    }
    const bool has_normals = constants.normal_offset >= 0;
    // No parallax on characters, whose textures are patchworks, nor on cut-out leaves.
    const bool parallax = !skinned && constants.normal_offset >= 0 && constants.tangent_offset >= 0 &&
                          constants.alpha_cut < 0 && REXCVAR_GET(native_renderer_parallax);
    if (!parallax) constants.tangent_offset = -1;
    if (skinned) constants.normal_offset = -1;  // it would need the bones

    const uint32_t blend = draw.blend_control & 0x1FFF1FFF;
    const bool opaque = blend == 0x00010001;
    // The surfaces light falls on. Not effects, which have no normals (mist can write depth), nor what is
    // drawn for its depth alone.
    // Bushes of leaves write no depth in the game, but have normal maps: else they show the light of what is behind.
    bool leaves = !(draw.depth_control & 4) && (draw.depth_control & 2) && (blend & 0x1FFF) == 0x0706 &&
                        ((pixel.textures >> 4) & 0x11) && draw.depth_offset <= kSkyDepth && draw.layer_share == 1;
    // Not a cloud of dust, which has a normal map too, but fades away: as a leaf it ended in a hard line.
    const bool cloud = leaves && TextureSlot(draw.texture_fetch[0], nullptr, &leaves, !draw.index_data.empty()) && !leaves;
    const bool solid = lights.found && !over && ((draw.depth_control & 6) == 6 || leaves) && has_normals && (draw.color_mask & 7);
    // Of the sheets of the portal's disc the first is a lamp under the figure and mirrors it. The others would hide it from the rays.
    const bool disc = portal && !skinned && !glow && !over && !solid && Flat(draw), pool = disc && !std::exchange(pool_drawn, true);
    if (pool) constants.water = 5;
    if (lights.found && !glow && !over) {
      set_light(constants);
      // Not on what adds or multiplies light, nor on what glows (neither lights nor baked light), nor on the
      // sky, which is a light itself. Clouds far away have the colour of their night: lit they were black.
      if (draw.depth_offset <= kSkyDepth && (opaque || (blend & 0x1FFF) == 0x0706) &&
          (pixel.lights >= 0 || (colored && !BrightColors(draw) && (opaque || draw.depth_offset <= 0.98f))) && (!portal || solid)) {
        constants.traced = 1;
        if (!opaque || !solid) set_depth(constants);
        if (cloud) constants.kind = 8;  // lit as the air it hangs in
      }
    }
    // Of a skinned mesh the matrix is the level's too: it has its place in its bones.
    const bool level = !skinned && !std::memcmp(constants.view_from_model, view_from_world, 64);
    // What moves, has a shiny ball but neither lamps nor a normal map shines by itself: the orb of Double Trouble's staff,
    // Swarm's sting, the crystals in caves.
    if (!level && pixel.lights < 0 && (pixel.textures & 0x118) == 8 && PaintedColors(draw)) constants.traced = 0;
    constants.moving = !level;
    if (!constants.traced) constants.baked_offset = -1;
    std::array<uint32_t, 4> placed_as = {};
    if (!over) {
      set_place(constants);
      std::copy_n(camera_old_from_view, 16, constants.old_from_view);
      if (lights.found && !glow && !level) {
        std::copy_n(mesh_of(draw).begin(), 3, placed_as.begin());
        while (new_meshes.contains(placed_as)) ++placed_as[3];
        std::copy_n(constants.view_from_model, 16, new_meshes[placed_as].view_from_model);
        const auto before = old_meshes_.find(placed_as);
        float model_from_view[16];
        if (old_known_ && before != old_meshes_.end()) {
          if (skinned && before->second.skinned_at != UINT32_MAX && before->second.vertex_count == draw.vertex_count) {
            constants.old_at = int32_t(before->second.skinned_at);
            constants.old_bytes = uint32_t(old_skinned_->GetDesc().Width);
            constants.vertex_count = draw.vertex_count;
          } else if (!skinned && Invert(constants.view_from_model, model_from_view)) {
            Multiply(model_from_view, before->second.view_from_model, constants.old_from_view);
          }
        }
      }
    }

    // Footprints: painted on the ground, with the sun's shadow and one texture, but not deep in it.
    if (constants.traced && !pixel.lit && pixel.textures == 0x1001 && has_normals && !(draw.depth_control & 4) &&
        (blend & 0x1FFF) == 0x0706) {
      constants.kind = 1;
      for (const auto& element : draw.format.elements) {
        if (element.usage == 2 && element.type == 3) constants.tangent_offset = element.offset;
      }
    }

    uint64_t contents[4] = {};
    const uint32_t reads = set_textures(draw, pixel, constants, contents);
    // Hot air shows the picture behind it bent, which is lit already: lit twice it was black in Arkus and all grains on the
    // great robot.
    if (constants.traced && !opaque && Ready::PlaceOf(constants.textures[14][0]) < kPlaces) {
      constants.traced = 0;
      constants.baked_offset = -1;
    }
    // A second picture that is multiplied in and has colours is the light its artists saw on it, from lamps to the shadows of
    // the sun: Flynn's cabin has the light of its floor in one, and as paint that made it black wherever they saw little.
    // The shaders double it, so half grey changes nothing.
    // shortcut: those in greys, the shade in corners, stay. We trace that too, but levels approved by eye have them.
    // What has its light there has none in its vertices, and is no thing that glows: the carpet of Persephone's room got no
    // light of ours, and nobody had a shadow on it.
    const bool lit_by_picture = !portal && solid && opaque && !glow && draw.depth_offset <= kSkyDepth;
    if ((constants.traced || lit_by_picture) && !skinned && LightPictureOf(draw, pixel)) {
      // Some have light in their vertices too, and that picture whole where it is light: half of it made snow asphalt.
      // Half of it where two layers of paint are multiplied, whose constant comes just before: both have the light of the
      // vertices in them, and what lies in the shade is dark twice. White snow burnt out.
      // And where all vertices are half grey: they say nothing, the light is in the picture alone. The room with the lock
      // had its floor twice as bright.
      const auto mean = MeanColor(draw);
      const bool plain = std::all_of(mean.begin(), mean.begin() + 3, [](float one) { return std::fabs(one - 0.5f) < 0.005f; });
      const bool twice = colored && pixel.textures & 2 && pixel.second > 0 && constant(draw, (pixel.second - 1) * 4 + 2) == 1 && MeanColor(draw)[1] < 0.5f;
      constants.textures[2][0] = colored && !twice && !plain ? kWhiteSlot : kNoShadowSlot;
      constants.traced = 1;
    }
    const Maps* const own_light = lights.found && !skinned && !glow && !over && contents[0] && MapsOf(contents[0]).own_light[0] > 0 ? &MapsOf(contents[0]) : nullptr;
    if (own_light) {
      constants.traced = constants.kind = 0;
      constants.baked_offset = -1;
    }
    const bool puddle = constants.kind == 1 && contents[0] && MapsOf(contents[0]).water;
    if (puddle) {
      constants.kind = 7;
      constants.water = 2;
    }
    // Water that lies on the ground: one see-through picture twice over itself, as by Flynn on his ship.
    if (constants.traced && solid && !skinned && (blend & 0x1FFF) == 0x0706 && contents[0] && contents[0] == contents[1] && (pixel.textures >> 8 & 5)) {
      constants.water = 4;
      constants.baked_offset = -1;
    }
    constants.far_sky = lights.found && !over && !glow && draw.depth_offset > kSkyDepth;
    if (contents[3] && constants.traced) constants.shiny = solid && !opaque && !leaves ? 3 : MapsOf(contents[3]).shiny;
    if (constants.shiny > 1 && contents[0] && MapsOf(contents[0]).feathers) constants.shiny = 0;
    const Maps* const inside = contents[0] && contents[1] && solid && constants.traced ? &MapsOf(contents[0]) : nullptr;
    if (inside && inside->glows) constants.cracks = kCracks;
    // Light that runs over a surface, as on the disc of a jump pad.
    else if (inside && !skinned && (pixel.textures & 2) && MapsOf(contents[1]).shines) constants.cracks = -1;
    if (constants.traced && pixel.lit) {
      constants.figure = 1;
      constants.baked_offset = -1;  // the colours of its vertices are paint, Tree Rex's darken him by half
      for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 3; ++i) {
          constants.lamp_colors[i][k] = constant(draw, i * 4 + k);
          constants.to_lamps[i][k] = (portal && k == 1 ? 1 : -1) * constant(draw, (pixel.lights + i) * 4 + k);
          constants.lamp_ambient[k] += constant(draw, (3 + i) * 4 + k);
        }
      }
    }
    // The game shows such a thing in all its paint, among what is lit for the night: as a figure with light from all around,
    // which is doubled.
    else if (constants.traced && !skinned && solid && opaque && Unlit(draw)) {
      constants.figure = 1;
      constants.baked_offset = -1;
      std::fill_n(constants.lamp_ambient, 3, 0.5f);
    }
    const auto glowing = glow_of.find(mesh_of(draw));
    const bool house_lamp = contents[0] == kLampPaint && contents[3] == kLampGloss;
    // Rock and ground, which have two layers of paint with relief, only shimmer in the bloom: the walls of a cavern in
    // Arkus lit it all blue.
    const bool rock = level && pixel.textures >> 8 & 1 && pixel.lights >= 0 && !pixel.lit && colored;
    const float strength = house_lamp ? 1 : glowing != glow_of.end() && !rock ? glowing->second : 0;
    // What glows and has no baked light gets none in the game, which shows its paint as it is: the glass domes of Arkus.
    // They are the lamps of that place, too.
    // Not where they painted strongly coloured light around it: that is a lamp of that colour, as the red ones in Flynn's
    // cabin (0.58, 0.13, 0.18). Around the domes it is nearly grey.
    auto colors_around = [&] {
      const auto& around = BakedAround(frame, draw).color;
      return std::max({around[0], around[1], around[2]}) > 2 * std::min({around[0], around[1], around[2]});
    };
    const bool colored_lamp = constants.traced && !skinned && !colored && !house_lamp && strength > 0.7f && colors_around();
    const bool dome = constants.traced && level && !colored && pixel.lights >= 0 && !pixel.lit && strength > 0 && !house_lamp && !colored_lamp;
    if (dome) constants.traced = 0;
    const Maps* const painted = contents[0] && !glow && !over && opaque ? &MapsOf(contents[0]) : nullptr;
    if (painted && !painted->parts.texels.empty()) constants.glow_slot = painted->slot;
    // A whole body that glows a little, as Sunburn's, is not a lamp as small eyes are: its paint would be all yellow.
    if (painted && constants.traced) constants.least_glow = strength * (skinned && draw.vertex_count > 1000 ? 0.6f : 1.0f);
    // A lamp of the level, as the red ones in Flynn's cabin, whose paint is white.
    // The ship of the opening film flies, so its cabin has a matrix of its own.
    const bool level_lamp = (level || colored_lamp) && !skinned && !constants.figure && !house_lamp && strength > 0.7f && painted && constants.traced;
    if (level_lamp) {
      const auto& baked = BakedAround(frame, draw).color;
      // In the colour of its material: the gold ones of the last castle were white.
      float color[3];
      for (int k = 0; k < 3; ++k) color[k] = baked[k] * (pixel.tint < 0 ? 1 : constant(draw, pixel.tint * 4 + k));
      const float most = std::max({color[0], color[1], color[2], 1e-3f});
      for (int k = 0; k < 3; ++k) constants.glow_tint[k] = color[k] / most;
      constants.least_glow = 1;  // it does not light itself
      if (colored_lamp) constants.glow_tint[3] = BakedAround(frame, draw).bulbs.empty() ? 0.6f : -1;  // as bright as in the game: red only at its rim
      constants.shiny = 0;  // its paint is that of the metal around it: the sun's glint made one of the cabin's three white
    }
    for (int i = 0; i < 2; ++i) {
      // A layer: its diffuse texture in sampler 0 or 1, its normal map in 4 or 8.
      const bool bumps = (pixel.textures >> (i ? 8 : 4)) & 1;
      if (!contents[i] || !(bumps || (!i && opaque && solid && !over && draw.layer_share == 1))) continue;
      const Maps& maps = MapsOf(contents[i]);
      if (!maps.slot || maps.own_light[0] > 0) continue;
      if (maps.water) {
        constants.water = solid && constants.traced;
        if (constants.water) constants.baked_offset = -1;
        continue;
      }
      // The map knows better than the ball: the same one lights Chop Chop's armour and Tree Rex's bark, and that of
      // wet skin is on Bouncer's finger guns too.
      if (!i && !level_lamp && maps.metal > 0.02f && opaque && solid && constants.traced && constants.shiny != 1 && constants.shiny != 3) {
        constants.water = 3;
        if (contents[3]) constants.shiny = 2;
      }
      auto& layer = constants.layers[i];
      layer.slot = maps.slot;
      layer.roughness = maps.roughness;
      if (parallax) {
        // Only where the texture repeats: between the parts of one that does not, the shift shows what
        // belongs elsewhere. Of deep reliefs the slow rise, which the mesh has already, slides about.
        const float* m = constants.view_from_model;
        const float depth = maps.relief[0] * RepeatSizeOf(draw) * std::hypot(m[0], m[1], m[2]);
        const float scale = depth > 0 ? std::min(1.0f, kDeepestRelief / depth) : 0;
        for (int k = 0; k < 2; ++k) layer.relief[k] = maps.relief[k] * scale;
      }
      with_maps += i == 0;
    }

    // Some levels have a layer of rocks behind everything, in the hundredth of the depth before the sky's: too little to
    // measure distances by. In the whole range, without a far end, it is still behind all else from 20 units on.
    // shortcut: what of it is nearer than that sorts wrongly, give it its own near plane if a level has such.
    const bool distant = lights.found && draw.depth_offset > 0.98f && draw.depth_offset <= kSkyDepth;
    const float nearest = distant ? 0 : std::clamp(draw.depth_offset, 0.0f, 1.0f),
                farthest = std::clamp(draw.depth_offset + draw.depth_scale, 0.0f, 1.0f);
    const D3D12_VIEWPORT viewport = {0, 0, over ? float(kWidth) : float(width_), over ? float(kHeight) : float(height_), nearest, farthest};
    // Eyes and other things without light, which hide what is behind them. Not a figure's depth, laid once more for the
    // silhouette it has behind walls.
    if (through.contains(&draw)) constants.kind = 9;
    if (laid.contains(mesh_of(draw))) constants.moving = 2;
    const bool only_moves = scaled && !solid && !glow && !over && opaque && (draw.color_mask & 7) && (draw.depth_control & 6) == 6 &&
                            draw.depth_offset <= kSkyDepth;
    if (solid && !surface && !distant) surface = &draw;
    // Of solid things the depth is there before the picture. Those without holes can have it before their normals too.
    const bool whole = solid && opaque && constants.alpha_cut < 0 && !pixel.writes_depth;
    const size_t pending = pending_;
    if (solid && opaque && !pixel.writes_depth) pipeline = Pipeline(draw, vertex, pixel, Output::kColorSeen);
    ID3D12PipelineState* const first_pipeline = whole ? Pipeline(draw, vertex, pixel, Output::kDepth) : nullptr;
    ID3D12PipelineState* const depth_pipeline = solid || puddle || pool ? Pipeline(draw, vertex, pixel, whole ? Output::kNormalsSeen : Output::kNormals) : only_moves ? Pipeline(draw, vertex, pixel, Output::kMotion) : nullptr;
    if (pending_ != pending) {
      ++no_shader;
      continue;
    }
    if (const LookKey& key = look_keys[&draw - frame.draws.data()]; key[0]) {
      auto bit = [](Output output) { return 1u << uint32_t(output); };
      drawn_looks_[key] |= bit(Output::kColor) | (solid && opaque && !pixel.writes_depth ? bit(Output::kColorSeen) : 0) |
                           (whole ? bit(Output::kDepth) : 0) |
                           (solid || puddle || pool ? bit(whole ? Output::kNormalsSeen : Output::kNormals) : only_moves ? bit(Output::kMotion) : 0);
    }
    uint32_t* const textures_put = reinterpret_cast<uint32_t*>(geometry_data + offset + offsetof(Constants, textures));
    Ready mesh = {first_pipeline, pipeline, depth_pipeline,
                  put(&constants, sizeof(constants)), 0, {put_floats(draw, 0), put_floats(draw, 1)},
                  put(draw.vertex_data.data(), draw.vertex_data.size())};
    if (solid || only_moves || puddle || pool) {
      mesh.sheet = !opaque;
      mesh.only_moves = only_moves;
      Constants normals = constants;
      normals.kind = 3;
      normals.traced = 0;
      // Sheets of leaves: no light on the air between them. A gem is solid where one sees through it, too, or the
      // light would be that of its inside.
      if (!opaque) normals.alpha_cut = puddle || pool || constants.water == 4 ? 0.1f : contents[3] ? 0.02f : 0.5f;
      // Stone and wood without a normal map would be as smooth as their meshes. Not leaves and blades of grass.
      if (constants.traced && opaque && contents[0] && constants.alpha_cut < 0 && draw.layer_share == 1) {
        normals.painted_relief = kPaintedRelief;
        if (!((pixel.textures >> 4) & 0x11)) normals.relief_slot = ReliefOf(contents[0]);
      }
      mesh.depth_constants = put(&normals, sizeof(normals));
    }
    const UINT available = UINT(draw.index_data.size());
    mesh.indices = {put(draw.index_data.data(), available * 2), available * 2, DXGI_FORMAT_R16_UINT};
    mesh.topology = draw.primitive_type == 4 ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
                                             : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    mesh.viewport = viewport;
    mesh.first = std::min(draw.first_index, available);
    mesh.count = std::min(draw.index_count, available - mesh.first);
    mesh.number = uint32_t(&draw - frame.draws.data());
    mesh.place = glow ? (over ? kFinalGlow : kGlow) : over ? kFinal : kScene;
    mesh.over = over;
    mesh.reads = reads;
    if (reads) mesh.textures = textures_put;
    for (UINT i = 0; i < 16; ++i) mesh.places[i] = Ready::PlaceOf(constants.textures[i][0]);
    ready.push_back(mesh);
    if (constants.cracks > 0 || constants.glow_slot) {
      Constants parts = constants;
      parts.kind = 6;
      mesh.constants = put(&parts, sizeof(parts));
      // Its depth is there already. In the portal, whose mask is as large as the window, it hid all else behind a larger figure.
      mesh.first_pipeline = mesh.depth_pipeline = nullptr;
      mesh.place = over || portal ? kFinalGlow : kGlow;
      if (portal) mesh.viewport.Width = float(kWidth), mesh.viewport.Height = float(kHeight), mesh.over = true;
      mesh.reads = 0;
      cracks.push_back(mesh);
    }

    float eye_from_clip[16];
    // The portal's sky are the sheets of cloud all around, in the colours of the Skylander's element.
    figure_drawn |= skinned;
    const bool clouds = portal && !figure_drawn && !glow && !over && !solid && !disc;
    if (lights.found && mesh.place == kScene && (draw.depth_offset > kSkyDepth || clouds) && Invert(draw.projection, eye_from_clip)) {
      sky.push_back({ready.size() - 1, constants});
      std::memcpy(sky.back().constants.eye_from_clip, eye_from_clip, 64);
      std::fill_n(sky.back().constants.jitter, 2, 0.0f);
      sky.back().constants.far_sky = 0;  // the light it gives is the same without HDR
    }
    // Eyes are drawn without light, but give some. Not without colour: the game draws the player's figure once more, for its
    // depth alone and close to the camera. As a lamp that copy lay as a long stripe in puddles.
    const bool lamp = (own_light || (strength > 0 && opaque && !glow && !over && (draw.depth_control & 6) == 6)) &&
                      (draw.color_mask & 7) && draw.depth_offset <= kSkyDepth;
    // Those that move with bones too: for the rays, but above all so that where they were is kept.
    if (!solid && !lamp && !pool && !(skinned && only_moves)) continue;
    NativeShadows::Look look = {constants.textures[0][0], constants.textures[0][1],
                                opaque ? std::max(constants.alpha_cut, 0.0f) : contents[3] && !own_light ? 0.02f : 0.5f, !opaque};
    // Squared: coins have 0.2 for a shimmer in the bloom, eyes 0.4, lamps 1.
    std::fill_n(look.glow, 3, glow_strength * strength * strength);
    if (own_light) {
      const auto color = MeanColor(draw);
      for (int k = 0; k < 3; ++k) look.glow[k] = own_light->own_light[k] * linear(2 * color[k]);
    }
    // Small windows for a whole room: more than they look, and warm.
    if (house_lamp) for (int k = 0; k < 3; ++k) look.glow[k] *= std::array{16.0f, 10.0f, 5.0f}[k];
    // In a cavern the small ones, as the orange discs in the walls of Arkus, are all the warm light there is.
    else if (closed && level && painted && !level_lamp) for (float& one : look.glow) one *= kCavernPower;
    // What the artists painted almost black hardly glows, as the coral under water in the pirates' town: 4 to 11 of 255.
    // The crystals of the caves have 19 and more, and a strength of 0.3.
    else if (level && colored && !level_lamp && strength > 0 && !own_light) {
      const auto color = MeanColor(draw);
      const float most = std::max({color[0], color[1], color[2]}) * 255;
      if (most < 52) for (float& one : look.glow) one = std::min(one, glow_strength * 0.09f) * std::min(linear(most / 19), 1.0f);
    }
    // Their light too, see hue in kPixelShader.
    if (constants.baked_offset >= 0 && !constants.figure && constants.least_glow > 0 && constants.least_glow < 1) {
      const auto color = MeanColor(draw);
      const float most = std::max({color[0], color[1], color[2], 1e-3f});
      for (int k = 0; k < 3; ++k) look.glow[k] *= linear(color[k] / most);
    }
    if (const Baked* const baked = colored_lamp ? &BakedAround(frame, draw) : nullptr; baked && !baked->bulbs.empty()) {
      for (const BakedLamp& bulb : baked->bulbs) {
        SmallLamp& one = small_lamps_.emplace_back();
        std::copy_n(constants.view_from_model, 16, one.view_from_model);
        one.lamp = bulb;
      }
      std::fill_n(look.glow, 3, 0.0f);
    } else if (level_lamp) for (int k = 0; k < 3; ++k) look.glow[k] *= kLampPower * constants.glow_tint[k];
    if (dome) for (int k = 0; k < 3; ++k) look.glow[k] = kDomePower * (pixel.tint < 0 ? 1 : 2 * constant(draw, pixel.tint * 4 + k));
    if (pool) {
      look.cut = 0.02f;
      const auto tint = tint_of.find(mesh_of(draw));
      for (int k = 0; k < 3; ++k) look.glow[k] = kPortalPower * (tint == tint_of.end() ? 1 : linear(2 * tint->second[k]));
    }
    if (constants.cracks > 0 && !skinned) {
      look = {constants.textures[1][0], constants.textures[1][1], -1};
      auto all = [&](int k) { return sun_light[k] + 0.3f * sky_light[k]; };  // as in kPixelShader
      for (int k = 0; k < 3; ++k) look.glow[k] = glow_strength * kCracks * kCracks * inside->glow[k] * all(k) / std::max(all(1), 1e-3f);
    }
    if (constants.cracks < 0) {  // the light of its second paint, on average
      for (int k = 0; k < 3; ++k) look.glow[k] = 0.6f * glow_strength * MapsOf(contents[1]).glow[k];
    }
    if (constants.glow_slot) {
      std::fill_n(look.glow, 3, glow_strength);
      look.glow_slot = constants.glow_slot;
      look.least_glow = strength * strength;
      look.glow_map = &painted->parts;
    }
    if (!level) looks_[{draw.fetch_constants[95 * 2], draw.vertex_count, draw.first_index, draw.index_count}] = look;
    if (skinned) {
      // Those that only this frame shows would throw their shadows into the picture for the blink of an eye.
      figures.insert(mesh_of(draw));
      if (frame.whole && !figures_before_.contains(mesh_of(draw))) continue;
      if (!Invert(draw.projection, eye_from_clip)) continue;
      if (portal) for (int i = 0; i < 16; ++i) eye_from_clip[i] *= i % 4 < 3 ? kPortalScale : 1;  // its shader knows nothing of ours
      const uint32_t at = add_skinned(draw, look, eye_from_clip, mesh.floats[0], mesh.vertices);
      if (const auto placed = new_meshes.find(placed_as); placed != new_meshes.end()) {
        placed->second.skinned_at = at;
        placed->second.vertex_count = draw.vertex_count;
      }
    } else {
      const auto struck = level ? struck_of.end() : struck_of.find(placed_mesh(draw));
      if (struck != struck_of.end()) {
        const auto& tint = struck->second;
        const float much = std::clamp((std::max({tint[0], tint[1], tint[2]}) - 0.53f) / 0.13f, 0.0f, 1.0f) * (1 - std::min(strength, 1.0f));
        for (int k = 0; k < 3; ++k) look.glow[k] *= linear(2 * tint[k]) * (1 + kStruckPower * much);
      }
      shadows_.AddRigid(draw, constants.view_from_model, level, look);
    }
  }

  add_passes_before(SIZE_MAX);
  if (!frame.whole) figures_before_ = std::move(figures);
  cpu_part("meshes");

  // Draws one, and marks it begun and done.
  auto draw_mesh = [&](const Ready& mesh, bool depth, bool first = false) {
    list_->RSSetViewports(1, &mesh.viewport);
    list_->SetPipelineState(first ? mesh.first_pipeline : depth ? mesh.depth_pipeline : mesh.pipeline);
    list_->SetGraphicsRootConstantBufferView(0, depth ? mesh.depth_constants : mesh.constants);
    list_->SetGraphicsRootConstantBufferView(1, mesh.floats[0]);
    list_->SetGraphicsRootConstantBufferView(2, mesh.floats[1]);
    list_->SetGraphicsRootShaderResourceView(3, mesh.vertices);
    list_->IASetIndexBuffer(&mesh.indices);
    list_->IASetPrimitiveTopology(mesh.topology);
    const D3D12_GPU_VIRTUAL_ADDRESS progress = progress_->GetGPUVirtualAddress();
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER begun = {progress, mesh.number}, done = {progress + 4, mesh.number};
    const D3D12_WRITEBUFFERIMMEDIATE_MODE in = D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN,
                                          out = D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
    list_->WriteBufferImmediate(1, &begun, &in);
    list_->DrawIndexedInstanced(mesh.count, 1, mesh.first, 0, 0);
    list_->WriteBufferImmediate(1, &done, &out);
  };

  // Draws over all of a picture.
  auto fill = [&](D3D12_CPU_DESCRIPTOR_HANDLE into, ID3D12PipelineState* pipeline, Constants& constants, UINT width = kWidth,
                  UINT height = kHeight) {
    const D3D12_VIEWPORT viewport = {0, 0, float(width), float(height), 0, 1};
    const D3D12_RECT scissor = {0, 0, LONG(width), LONG(height)};
    constants.projection[0] = 1.0f / width;
    constants.projection[1] = 1.0f / height;
    list_->OMSetRenderTargets(1, &into, FALSE, nullptr);
    list_->RSSetViewports(1, &viewport);
    list_->RSSetScissorRects(1, &scissor);
    list_->SetPipelineState(pipeline);
    list_->SetGraphicsRootConstantBufferView(0, put(&constants, sizeof(constants)));
    list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list_->DrawInstanced(3, 1, 0, 0);
  };
  float to_depth[16] = {};  // the projection with the depth range in it: the game leaves the last hundredth to the sky
  if (lights.found) {
    if (!portal) AddUnseenMoving(frame, *scene->first, in_scene, add_skinned);
    float world_from_view[16] = {}, sun[3] = {};
    if (Invert(view_from_world, world_from_view)) {
      for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 3; ++i) sun[k] += lights.to_light[0][i] * world_from_view[i * 4 + k];
      }
      if (!portal) shadows_.AddUnseen(view_from_world, world_from_view, scene->first->projection, sun, frame.whole);
      // After it, which would keep them. In a cavern without a sky the lamps are there to see: their light would count twice.
      AddHiddenLamps(frame, view_from_world, world_from_view, closed ? 0 : inside);
    }
    // The sky on the six sides of a box around the camera, along the axes of the world, for the rays that
    // meet nothing: with the shaders it is drawn with, side by side. See Sky in shaders/native_light.hlsl.
    Barrier(sky_.Get(), kReadable, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE sky_target = TargetView(kSkyTarget), sky_depth = DepthView(1);
    float around[4] = {0, 0, 0, 1};
    for (int k = 0; k < 3; ++k) around[k] = std::min(2 * lights.ambient[k], 1.0f);
    list_->ClearRenderTargetView(sky_target, around, 0, nullptr);
    list_->ClearDepthStencilView(sky_depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
    list_->OMSetRenderTargets(1, &sky_target, FALSE, &sky_depth);
    for (int side = 0; side < 6; ++side) {
      const D3D12_RECT scissor = {LONG(kSkySize) * side, 0, LONG(kSkySize) * (side + 1), LONG(kSkySize)};
      list_->RSSetScissorRects(1, &scissor);
      const int axis = side / 2;
      float clip_from_view[16] = {};
      for (int row = 0; row < 3; ++row) {
        const float forward = world_from_view[row * 4 + axis] * (side % 2 ? -1.0f : 1.0f);
        const float clip[4] = {world_from_view[row * 4 + (axis + 1) % 3], world_from_view[row * 4 + (axis + 2) % 3],
                               forward * 0.5f, forward};
        std::copy_n(clip, 4, clip_from_view + row * 4);
      }
      for (Sky& part : sky) {
        Constants constants = part.constants;
        constants.kind = 4;
        Multiply(part.constants.eye_from_clip, clip_from_view, constants.eye_from_clip);
        Ready mesh = ready[part.mesh];
        mesh.constants = put(&constants, sizeof(constants));
        mesh.viewport.TopLeftX = float(kSkySize * side);
        mesh.viewport.Width = mesh.viewport.Height = float(kSkySize);
        draw_mesh(mesh, false);
      }
    }
    Barrier(sky_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kReadable);
    stamp("sky");
    // The depth and the normals first, for the rays to start from.
    Barrier(normals_.Get(), kReadable, D3D12_RESOURCE_STATE_RENDER_TARGET);
    Barrier(motion_.Get(), kReadable, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE prepass[] = {TargetView(kNormalsTarget), TargetView(kMotionTarget)};
    if (scaled) {
      Constants constants = {};
      constants.to_sun[0] = scene->first->projection[0];
      constants.to_sun[1] = scene->first->projection[5];
      std::copy_n(camera_old_from_view, 16, constants.old_from_view);
      fill(prepass[1], far_.Get(), constants, width_, height_);
    }
    if (view == 7) {  // to look at: the rays keep off the sky, where the frames before would show
      const float nothing[4] = {};
      list_->ClearRenderTargetView(prepass[0], nothing, 0, nullptr);
    }
    list_->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
    const D3D12_RECT all = {0, 0, LONG(width_), LONG(height_)};
    list_->RSSetScissorRects(1, &all);
    for (const Ready& mesh : ready) {
      if (mesh.first_pipeline) draw_mesh(mesh, true, true);
    }
    if (portal) {  // what glows is drawn over the finished picture, and hidden by the figure
      list_->OMSetRenderTargets(0, nullptr, FALSE, &final_dsv);
      const D3D12_RECT whole = {0, 0, LONG(kWidth), LONG(kHeight)};
      list_->RSSetScissorRects(1, &whole);
      for (Ready mesh : ready) {
        if (!mesh.first_pipeline) continue;
        mesh.viewport.Width = float(kWidth), mesh.viewport.Height = float(kHeight);
        draw_mesh(mesh, true, true);
      }
      list_->RSSetScissorRects(1, &all);
    }
    stamp("depth");
    list_->OMSetRenderTargets(2, prepass, FALSE, &dsv);
    // Solid things before sheets of leaves: their depth stays for the picture, where nothing hidden is drawn
    // then. What is behind a leaf shows through its soft edge.
    for (const bool sheets : {false, true}) {
      if (sheets) CopyResource(depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, solid_depth_.Get());
      for (const Ready& mesh : ready) {
        if (mesh.depth_pipeline && !mesh.only_moves && mesh.sheet == sheets) draw_mesh(mesh, true);
      }
    }
    for (const Ready& mesh : ready) {
      if (mesh.depth_pipeline && mesh.only_moves) draw_mesh(mesh, true);
    }
    Barrier(motion_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kReadable);
    Barrier(normals_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kReadable);
    stamp("normals");
    draw_into(kScene);
    if (!skinnings.empty()) {
      list_->SetComputeRootSignature(root_signature_.Get());
      list_->SetComputeRootDescriptorTable(4, srv_heap_->GetGPUDescriptorHandleForHeapStart());
      list_->SetComputeRootDescriptorTable(5, sampler_heap_->GetGPUDescriptorHandleForHeapStart());
      list_->SetComputeRootUnorderedAccessView(6, shadows_.SkinnedVertices()->GetGPUVirtualAddress());
      for (const Skinning& skinning : skinnings) {
        list_->SetPipelineState(skinning.pipeline);
        list_->SetComputeRootConstantBufferView(0, skinning.constants);
        list_->SetComputeRootConstantBufferView(1, skinning.floats);
        list_->SetComputeRootShaderResourceView(3, skinning.vertices);
        list_->Dispatch((skinning.count + 63) / 64, 1, 1);
      }
      if (lights.found) {  // for the next frame; this one has read those of the last
        ID3D12Resource* const from = shadows_.SkinnedVertices();
        const UINT64 bytes = from->GetDesc().Width;
        Barrier(from, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (old_skinned_->GetDesc().Width < bytes) {
          uploads_[turn_].push_back(old_skinned_);
          old_skinned_ = Buffer(bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
          list_->SetGraphicsRootShaderResourceView(7, old_skinned_->GetGPUVirtualAddress());
        } else {
          Barrier(old_skinned_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        }
        list_->CopyBufferRegion(old_skinned_.Get(), 0, from, 0, bytes);
        Barrier(old_skinned_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        Barrier(from, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      }
    }
    stamp("skinning");
    CopyDepth();  // for what is see-through; Copy(kScene) renews it
    Barrier(depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    std::memcpy(to_depth, scene->first->projection, sizeof(to_depth));
    if (surface) {
      to_depth[10] = surface->projection[10] * surface->depth_scale - surface->depth_offset;
      to_depth[14] = surface->projection[14] * surface->depth_scale;
    }
    NativeShadows::Light light = {{}, {}, {}, kSkySlot, kNormalsSlot, kMotionSlot, {jitter[0], jitter[1]}};
    std::copy_n(lights.to_light[0], 3, light.to_sun);
    std::copy_n(sun_light, 3, light.sun);
    std::copy_n(sky_light, 3, light.sky);
    light.bounced_only = view == 11;
    shadows_.stamp = stamp;
    shadows_.Trace(list_.Get(), to_depth, view_from_world, world_from_view, light,
                   sampler_heap_.Get(), REXCVAR_GET(native_renderer_view) == 5);
    Barrier(depth_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    Barrier(solid_depth_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list_->CopyResource(depth_.Get(), solid_depth_.Get());
    Barrier(solid_depth_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Barrier(depth_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_DEPTH_WRITE);
  }

  auto planes = [&](float& nearest, float& farthest, float& field_of_view) {
    // depth = to_depth[14] / distance - to_depth[10]; its end is behind the last hundredth, the sky's.
    nearest = std::max(std::fabs(to_depth[14] / to_depth[10]), 0.001f);
    const float end = to_depth[14] / (kSkyDepth + to_depth[10]);
    farthest = end > nearest ? end : nearest * 10000;
    field_of_view = 2 * std::atan(1 / std::fabs(scene->first->projection[5]));
  };
  // The scene, smoothed and as big as the window, into kDone.
  bool resolved = false;
  bool old[kPlaces] = {};  // the copy is newer: see Swap
  auto resolve = [&] {
    resolved = true;
    if (std::exchange(old[kScene], false)) Restore(kScene);
    const auto now = std::chrono::steady_clock::now();
    if (scaled) {
      const D3D12_RESOURCE_STATES drawn_into = D3D12_RESOURCE_STATE_RENDER_TARGET, depth_written = D3D12_RESOURCE_STATE_DEPTH_WRITE;
      Barrier(places_[kScene].Get(), drawn_into, kReadable);
      Barrier(depth_.Get(), depth_written, kReadable);
      Barrier(places_[kDone].Get(), drawn_into, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      NativeUpscaler::Frame what = {places_[kScene].Get(), depth_.Get(), motion_.Get(), places_[kDone].Get()};
      planes(what.near_plane, what.far_plane, what.field_of_view);
      what.sharpness = std::clamp(float(REXCVAR_GET(native_renderer_sharpness)), 0.0f, 1.0f);
      what.milliseconds = std::clamp(std::chrono::duration<float, std::milli>(now - last_scene_).count(), 1.0f, 100.0f);
      // Another place, or a cut to another camera.
      what.reset = !camera_known || camera_old_from_view[10] < 0.7f;
      const bool upscaled = upscaler_.Dispatch(list_.Get(), what);
      Barrier(places_[kDone].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, drawn_into);
      Barrier(depth_.Get(), kReadable, depth_written);
      Barrier(places_[kScene].Get(), kReadable, drawn_into);
      bind();
      last_scene_ = now;
      if (upscaled) return;
    }
    Swap(kScene);
    Constants constants = {};
    constants.textures[0][0] = PlaceSlot(kScene);
    const bool smooth = !view && !upscaler_ && REXCVAR_GET(native_renderer_smooth);
    fill(PlaceView(kDone), smooth ? smooth_.Get() : stretch_.Get(), constants);
  };
  bool scene_copied = false, finished = false, depth_drawn = true;  // depth_drawn: since it was copied
  UINT place = kScene;
  bool over = false;
  bool changed[kPlaces];  // since it was copied
  std::fill_n(changed, kPlaces, true);
  // The finished picture before the interface is drawn over it, as it will be handed over.
  bool scene_shown = false, bare = false;
  auto keep_bare = [&] {
    if (!bare_) {
      const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
      D3D12_RESOURCE_DESC desc = targets_[0]->GetDesc();
      desc.Format = HandedFormat();
      desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, kReadable, nullptr, IID_PPV_ARGS(&bare_)))) return;
      device_->CreateRenderTargetView(bare_.Get(), nullptr, TargetView(kBareTarget));
    }
    if (std::exchange(old[kFinal], false)) Restore(kFinal);
    Copy(kFinal, false);
    // The dark corners belong to the scene, but come among the interface: else the generator takes the corners for a part
    // of it, which stays where it is. Drawn on this one, and then on with the copy.
    draw_into(kFinal);
    for (const Ready& mesh : ready) {
      if (mesh.corner) draw_mesh(mesh, false);
    }
    Swap(kFinal);
    Barrier(bare_.Get(), kReadable, D3D12_RESOURCE_STATE_RENDER_TARGET);
    Constants constants = {};
    constants.brightest = paint_hdr ? kBrightest : 0;
    constants.textures[0][0] = PlaceSlot(kFinal);
    constants.textures[1][0] = kRampSlot;
    fill(TargetView(kBareTarget), hand_over_.Get(), constants);
    Barrier(bare_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kReadable);
    bare = true;
    changed[kFinal] = true;
    place = kPlaces;
  };
  auto draw_there = [&](UINT where, bool covers) {
    if (old[where] && !covers) Restore(where);
    old[where] = false;
    changed[where] = true;
  };
  for (const Ready& mesh : ready) {
    // The game takes one copy of the scene for the meshes, and a new one for each step after it.
    const bool pass = mesh.number >= frame.draws.size();
    if (mesh.resolve) {
      stamp("scene");
      resolve();
      if (portal) {
        Swap(kDone);
        old[kDone] = true;
        Constants constants = {};
        constants.textures[0][0] = PlaceSlot(kDone);
        fill(PlaceView(kFinal), stretch_.Get(), constants);
        draw_there(kFinal, true);
        finished = scene_shown = true;
      }
      stamp("smoothing");
      place = kPlaces;
    }
    for (UINT from = 0; from < kPlaces; ++from) {
      if ((mesh.reads >> from & 1) && (pass || from != kScene || !scene_copied) && (changed[from] || (from == kScene && depth_drawn))) {
        // Where only its depth is newer the copy is still right. Swapped once more, a picture of some frames ago would be
        // the copy, and be restored over the scene.
        if (!changed[from]) {
        } else if (from == mesh.place && !mesh.covers) {
          Copy(from, false);
        } else {
          Swap(from);
          old[from] = true;
          if (from == place) place = kPlaces;  // it is another picture now
        }
        if (from == kScene && depth_drawn) CopyDepth();
        changed[from] = false;
        if (from == kScene) {
          scene_copied = true;
          depth_drawn = false;
        }
      }
    }
    for (UINT i = 0; mesh.textures && i < 16; ++i) {
      if (mesh.places[i] < kPlaces) mesh.textures[i * 4] = PlaceSlot(mesh.places[i]);
    }
    if (mesh.place == kFinal) {
      if (mesh.covers) scene_shown = true;
      else if (scene_shown && !bare && generator_ && generator_->ready && lights.found && !view) keep_bare();
    }
    draw_there(mesh.place, mesh.covers);
    if (mesh.place != place || mesh.over != over) draw_into(place = mesh.place, over = mesh.over);
    finished |= place == kFinal;
    draw_mesh(mesh, false);
    depth_drawn |= !pass;
    ++drawn;
  }
  if (!resolved) resolve();
  old_known_ = lights.found;
  old_meshes_ = std::move(new_meshes);
  if (camera_known && lights.found) {
    // Whether the camera stands still for single pictures while it moves: that looks like a jitter.
    const float* const m = camera_old_from_view;
    const float moved = std::fabs(m[12]) + std::fabs(m[13]) + std::fabs(m[14]) + 10 * (std::fabs(m[1]) + std::fabs(m[2]) + std::fabs(m[6]));
    if (camera_moved_[0] > 0.02f && moved > 0.02f && camera_moved_[1] < 0.2f * std::min(camera_moved_[0], moved)) ++camera_stops_;
    camera_moved_[0] = camera_moved_[1];
    camera_moved_[1] = moved;
  }
  std::copy_n(view_from_world, 16, old_view_from_world_);

  std::vector<uint32_t> ramp = frame.ramp;
  if (ramp.size() != 256) {
    ramp.resize(256);
    for (uint32_t i = 0; i < 256; ++i) ramp[i] = (i * 1023 / 255) * 0x00100401;
  }
  if (ramp != ramp_) {
    Finish();
    // Blue is in the low bits, where the format has red.
    Upload(DXGI_FORMAT_R10G10B10A2_UNORM, 256, 1, 1, [&](uint32_t, uint8_t* out) {
      for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t v = (ramp[i] >> 20 & 0x3FF) | (ramp[i] & 0xFFC00) | (ramp[i] & 0x3FF) << 20;
        std::memcpy(out + i * 4, &v, 4);
      }
    }, ramp_texture_);
    MakeView(ramp_texture_.Get(), DXGI_FORMAT_R10G10B10A2_UNORM, kRampSlot);
    ramp_ = ramp;
  }
  const UINT index = swap_chain_->GetCurrentBackBufferIndex();
  ID3D12Resource* target = targets_[index].Get();
  Barrier(target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
  // For the game's window.
  const bool replace = REXCVAR_GET(native_renderer_replace);
  ID3D12Resource *handed = nullptr, *between = nullptr;
  if (replace && drawn) {
    next_handed_ = (next_handed_ + 1) % kHanded;
    ComPtr<ID3D12Resource>& next = handed_[next_handed_];
    if (!next) {
      D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
      D3D12_RESOURCE_DESC desc = targets_[0]->GetDesc();
      desc.Format = HandedFormat();
      desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS |
                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      if (SUCCEEDED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                                     nullptr, IID_PPV_ARGS(&next)))) {
        device_->CreateRenderTargetView(next.Get(), nullptr, TargetView(kHandedTargets + next_handed_));
      }
    }
    handed = next.Get();
    if (handed && generator_ && !between_[next_handed_]) {
      const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc = handed->GetDesc();
      device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                       IID_PPV_ARGS(&between_[next_handed_]));
    }
  }
  {
    const UINT shown = finished ? kFinal : kDone;
    if (!old[shown]) Swap(shown);
    const D3D12_CPU_DESCRIPTOR_HANDLE window = TargetView(index);
    Constants constants = {};
    constants.view = view == 11 ? 4 : uint32_t(view);  // the picture as it is
    constants.brightest = paint_hdr ? kBrightest : 0;
    constants.textures[0][0] = PlaceSlot(shown);
    constants.textures[1][0] = kRampSlot;
    constants.textures[2][0] = view == 7 ? UINT(kNormalsSlot) : view == 10 ? UINT(kMotionSlot)
                               : UINT(kShadowSlots) + (view == 8 ? NativeShadows::kSun : NativeShadows::kMirror);
    constants.projection[0] = 1.0f / kWidth;
    constants.projection[1] = 1.0f / kHeight;
    if (!replace || (!shot.empty() && shot != last_shot_)) fill(window, show_.Get(), constants);
    if (handed) fill(TargetView(kHandedTargets + next_handed_), hand_over_.Get(), constants);
  }

  // The picture before this one, once it is shown.
  const bool generating = handed && between_[next_handed_] && generator_ && generator_->ready && lights.found && !view;
  if (generating) {
    stamp("bloom and interface");
    ID3D12Resource* const made = between_[next_handed_].Get();
    Barrier(depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, kReadable);
    Barrier(handed, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Barrier(made, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    NativeGenerator::Frame what = {depth_.Get(), motion_.Get(), handed, made, bare ? bare_.Get() : nullptr};
    planes(what.near_plane, what.far_plane, what.field_of_view);
    std::copy_n(jitter, 2, what.jitter);
    const auto shown = std::chrono::steady_clock::now();
    what.milliseconds = std::clamp(std::chrono::duration<float, std::milli>(shown - last_generated_).count(), 1.0f, 100.0f);
    last_generated_ = shown;
    what.world_from_view = world_now_from_view;
    what.old_from_view = camera_old_from_view;
    what.reset = !generated_ || !camera_known || camera_old_from_view[10] < 0.7f;
    if (generator_->network.Dispatch(list_.Get(), what) && !what.reset) between = made;
    Barrier(made, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    Barrier(handed, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    Barrier(depth_.Get(), kReadable, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    bind();
    stamp("the picture between");
  }
  generated_ = generating && camera_known;

  ComPtr<ID3D12Resource> readback;
  const UINT row_pitch = kWidth * 4;  // a multiple of 256
  if (!shot.empty() && shot != last_shot_ && drawn) {
    last_shot_ = shot;
    readback = Buffer(UINT64(row_pitch) * kHeight, D3D12_HEAP_TYPE_READBACK,
                      D3D12_RESOURCE_STATE_COPY_DEST);
  }
  if (readback) {
    Barrier(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION to = {readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    to.PlacedFootprint.Footprint = {kColorFormat, kWidth, kHeight, 1, row_pitch};
    D3D12_TEXTURE_COPY_LOCATION from = {target, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    list_->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    Barrier(target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
  } else {
    Barrier(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
  }
  stamp("bloom and interface");
  list_->ResolveQueryData(stamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, turn_ * kMostParts, UINT(parts_.size()), stamps_read_.Get(),
                          turn_ * kMostParts * 8);
  if (FAILED(list_->Close())) REXLOG_ERROR("NativeRenderer: the command list is invalid");
  part_ms_["the CPU"] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  ID3D12CommandList* lists[] = {list_.Get()};
  if (Busy()) queue_->Wait(fence_.Get(), fence_value_);  // the GPU, for the frame before
  queue_->ExecuteCommandLists(1, lists);
  cpu_part("handing it to the driver");
  if (generator_ && anti_lag_ready) AMD::AntiLag2DX12::MarkEndOfFrameRendering(&anti_lag);
  if (window_shown_ == replace) {
    // Not activated: the game keeps the focus and its keyboard input.
    ShowWindow(window_, replace ? SW_HIDE : SW_SHOWNOACTIVATE);
    window_shown_ = !replace;
  }
  if (window_shown_ && FAILED(swap_chain_->Present(0, 0))) {
    REXLOG_ERROR("NativeRenderer: present failed, device state {:08X}",
                 uint32_t(device_->GetDeviceRemovedReason()));
  }
  cpu_part("showing it");
  queue_->Signal(fence_.Get(), ++fence_value_);
  if (between && REXCVAR_GET(native_renderer_only_generated)) handed = std::exchange(between, nullptr);
  submitted_.push_back({&frame, handed, between, parts_, fence_value_, turn_, frame.input});
  in_flight = int(submitted_.size());
  if (readback) {
    Finish();
    SaveShot(shot, readback.Get(), row_pitch);
    SaveFrame(shot + ".frame", captured);
    CapturedFrame passes;
    passes.draws = captured.passes;
    SaveFrame(shot + ".passes", passes);
    whole_shot_ = shot + ".whole.frame";  // what is out of the picture throws light and shadows into it too
    native_capture::FrameCapture::Get().AskWhole();
    if (FILE* file = std::fopen((shot + ".ramp").c_str(), "wb")) {
      std::fwrite(frame.ramp.data(), 4, frame.ramp.size(), file);
      std::fclose(file);
    }
  }

  const auto now = std::chrono::steady_clock::now();
  const double took = std::chrono::duration<double, std::milli>(now - start).count();
  if (frame.whole) {
    whole_draws_ = frame.draws.size();
    whole_ms_ = took;
    usual_ms_ = last_ms_;
  }
  last_ms_ = took;
  ++pictures_;
  worst_ms_ = std::max(worst_ms_, took);
  if (took > 25) {
    cpu_part("the end");
    std::sort(cpu_parts.rbegin(), cpu_parts.rend());
    std::string text;
    for (size_t i = 0; i < std::min<size_t>(cpu_parts.size(), 4); ++i) text += (i ? ", " : "") + std::string(cpu_parts[i].second) + " " + std::to_string(int(cpu_parts[i].first));
    REXLOG_INFO("NativeRenderer: a picture took {:.0f} ms, of it in ms until the end of: {}; {:.0f} waiting for {} shaders and pipelines, {:.0f} with {} new textures",
                took, text, waited_ms_, waited_for_, loading_ms_, loaded_);
  }
  waited_ms_ = loading_ms_ = waited_for_ = loaded_ = 0;
  ++numbers_pictures_;
  if (const double seconds = std::chrono::duration<double>(now - last_numbers_).count(); seconds >= 0.5) {
    char line[160];
    std::snprintf(line, sizeof(line), "%.0f pictures a second, %ux%u to %ux%u\n%zu draws, %zu level meshes, %zu moving, %zu textures\n",
                  numbers_pictures_ / seconds, width_, height_, kWidth, kHeight, frame.draws.size(), shadows_.level(), shadows_.moving(), textures_.size());
    std::string text = line;
    for (const auto& [part, ms] : part_ms_) {  // since the last report in the log
      std::snprintf(line, sizeof(line), "%6.2f ms  %s\n", ms / pictures_, part.c_str());
      text += line;
    }
    std::lock_guard lock(numbers_mutex);
    numbers = std::move(text);
    numbers_pictures_ = 0;
    last_numbers_ = now;
  }
  if (now - last_report_ < std::chrono::seconds(5)) return;
  REXLOG_INFO("NativeRenderer: {:.1f} pictures a second, {:.1f} ms the slowest",
              pictures_ / std::chrono::duration<double>(now - last_report_).count(), worst_ms_);
  std::string parts;
  const auto [waited, made, copied] = native_capture::FrameCapture::Get().GameTimes();
  part_ms_["the game"] = made;
  part_ms_["the game waiting for this"] = waited;
  part_ms_["the game copying for this"] = copied;
  for (const auto& [part, ms] : part_ms_) {
    char text[64];
    std::snprintf(text, sizeof(text), "%s%s %.2f", parts.empty() ? "" : ", ", part.c_str(), ms / pictures_);
    parts += text;
  }
  part_ms_.clear();
  REXLOG_INFO("NativeRenderer: ms of a picture on average: {}", parts);
  pictures_ = 0;
  worst_ms_ = 0;
  if (camera_stops_) REXLOG_INFO("NativeRenderer: the camera stood still for {} single pictures while it moved", std::exchange(camera_stops_, 0));
  last_report_ = now;
  uint64_t poses = 0;
  for (const CapturedDraw& draw : frame.draws) poses = poses * 31 + Hash(draw.constants);
  if (std::exchange(poses_, poses) == poses && !frame.draws.empty()) {
    REXLOG_WARN("NativeRenderer: nothing at all has moved since the last report: the game's world stands still");
  }
  size_t maps_found = 0;
  for (const auto& [content, maps] : maps_) maps_found += maps.slot != 0;
  REXLOG_INFO("NativeRenderer: the last whole frame had {} draws and took {:.1f} ms, the one before it {:.1f} ms",
              whole_draws_, whole_ms_, usual_ms_);
  REXLOG_INFO("NativeRenderer: frame {}: {} of {} draws drawn, {} without a shader, {} textures missing, "
              "{} textures and {} shaders cached, {:.1f} ms",
              frame.frame_number, drawn, frame.draws.size(), no_shader, no_texture, textures_.size(),
              shaders_.size(), std::chrono::duration<double, std::milli>(now - start).count());
  REXLOG_INFO("NativeRenderer:   {} draws with height, roughness and metal maps; maps found for {} of "
              "{} textures",
              with_maps, maps_found, maps_.size());
  if (lights.found) {
    REXLOG_INFO("NativeRenderer:   shadows from {} level meshes, {} more out of sight, {} moving ones; to the "
                "sun {:.2f} {:.2f} {:.2f}, its light {:.2f} {:.2f} {:.2f}, ambient {:.2f} {:.2f} {:.2f}, "
                "the fill lights {:.2f} {:.2f} {:.2f} and {:.2f} {:.2f} {:.2f}",
                shadows_.level(), shadows_.unseen(), shadows_.moving(), lights.to_light[0][0],
                lights.to_light[0][1], lights.to_light[0][2], lights.light[0][0], lights.light[0][1],
                lights.light[0][2], lights.ambient[0], lights.ambient[1], lights.ambient[2], lights.light[1][0],
                lights.light[1][1], lights.light[1][2], lights.light[2][0], lights.light[2][1], lights.light[2][2]);
  }
  for (const Camera& camera : cameras) {
    const float* p = camera.first->projection;
    REXLOG_INFO("NativeRenderer:   camera{}: {} draws, {} vertices, projection {:.3f} {:.3f} {:.3f} "
                "{:.3f} {:.3f}",
                &camera == scene ? " (scene)" : "", camera.draws, camera.vertices, p[0], p[5], p[10],
                p[11], p[14]);
  }
  static constexpr float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  size_t with_model = 0;
  for (const CapturedDraw& draw : frame.draws) {
    with_model += scene && same(*scene->first, draw) && std::memcmp(draw.model, kIdentity, 64) != 0;
  }
  REXLOG_INFO("NativeRenderer:   {} scene draws have a type 2 matrix other than the identity", with_model);
}

void Run() {
  Renderer renderer;
  if (!renderer.Initialize()) return;
  CapturedFrame frames[3];  // the renderer looks at the one before until it is done
  int next = 0;
  bool resting = false;
  for (;;) {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (!REXCVAR_GET(native_renderer)) {  // the game's own picture is shown again
      if (!resting) renderer.Rest();
      resting = true;
      Sleep(20);
      continue;
    }
    resting = false;
    if (native_capture::FrameCapture::Get().TakeFrame(frames[next], renderer.Busy() ? 1 : 5)) {
      renderer.Render(frames[next]);
      next = (next + 1) % 3;
    } else {
      renderer.HandOverDone();
    }
  }
}

}  // namespace

std::string NativeRendererNumbers() {
  std::lock_guard lock(numbers_mutex);
  return numbers;
}

bool NativeRendererBeforeInput() {
  const bool on = REXCVAR_GET(native_renderer_anti_lag) && REXCVAR_GET(native_renderer);
  if (reflex_ready) NativeReflexSleep(on);
  if (!anti_lag_ready) return on && reflex_ready;
  // AMD's own wait lets the game's steps come in bunches (33, 3, 4, 4 ms and not 8 each, measured 2026-12-24), which
  // looks jittery. So it is only used with generated pictures. Otherwise the game waits until the card has one picture
  // left. In both cases a step does not begin much sooner after the last one than usual.
  const bool generated = REXCVAR_GET(native_renderer_generation);
  AMD::AntiLag2DX12::Update(&anti_lag, on && generated, 0);
  if (!on) return false;
  using Clock = std::chrono::steady_clock;
  constexpr auto kNap = std::chrono::microseconds(250);
  static Clock::time_point last = Clock::now();  // the game's thread only
  static double usual = 8;  // ms
  const auto called = Clock::now();
  while (!generated && in_flight > 1 && Clock::now() - called < std::chrono::milliseconds(50)) std::this_thread::sleep_for(kNap);
  const auto due = last + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(0.85 * usual));
  while (Clock::now() < due) std::this_thread::sleep_for(kNap);
  const auto now = Clock::now();
  usual += 0.05 * (std::min(std::chrono::duration<double, std::milli>(now - last).count(), 50.0) - usual);
  last = now;
  return on;
}

unsigned NativeRendererVendor() {
  static const unsigned vendor = [] {
    ComPtr<IDXGIFactory6> cards;
    ComPtr<IDXGIAdapter1> card;
    DXGI_ADAPTER_DESC1 desc = {};
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&cards))) &&
        SUCCEEDED(cards->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&card)))) {
      card->GetDesc1(&desc);
    }
    return desc.VendorId;
  }();
  return vendor;
}

void NativeRendererTick() {
  if (!REXCVAR_GET(native_renderer)) return;
  // The thread lives until the process ends.
  static const bool started = (std::thread(Run).detach(), true);
  (void)started;
}

#else

void NativeRendererTick() {}
bool NativeRendererBeforeInput() { return false; }
unsigned NativeRendererVendor() { return 0; }
std::string NativeRendererNumbers() { return {}; }

#endif
