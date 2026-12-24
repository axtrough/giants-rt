// The light of the native renderer (../native_shadows.cpp), ray traced from the depth and the normals of
// the scene: how much of the sun's disc each point sees, and what comes to it from the sky, from what
// glows and, off other surfaces, from the sun and the sky. In linear units: 1 lights a white surface to white. What
// comes to it is noisy; it is averaged over the frames before and then over its surroundings.
//
// Built into native_light_cs.h, in this folder, by build_native_light.py, once for each MODE.

cbuffer Frame : register(b0) {
  row_major float4x4 world_from_view;
  row_major float4x4 old_from_view;  // the view space of the frame before
  float2 projection;                 // its scale
  float2 depth_terms;                // the projection's [2][2] and [3][2]
  float3 to_sun;                     // view space
  float sun_radius;                  // of the disc, at distance 1
  float3 sun_light;
  uint sprites;  // 1: there are glowing ones
  float3 sky_light;  // the average over all directions
  uint cached;  // 1: AMD's cache learns (NativeCache), 2: and is asked
  uint2 size;
  uint number;  // of the frame
  uint fresh;   // 1: nothing from the frame before
  uint depth_slot, normals_slot, sky_slot, first_slot;
  // Balls around what glows. x, y, z, radius; if the radius is negative the first two are, as whole numbers,
  // where its deformed vertices are and how many; below -1 the third says where the list of those that count is, and the
  // second how long it is. x of the other: how bright it is; the rest: the light of one in a bowl,
  // below 0 that of the panel of a hidden lamp.
  float4 glowing[16], brightness[16];
  uint glowing_count;
  float2 jitter;  // how far the picture is shifted right and down, in pixels
  uint bowls;  // 1: some of them are in bowls or hidden; from 1 << 16 on a bit for each lamp that was not there before
  float2 old_jitter;  // the same of the frame before
  uint paths;  // of light for each pixel that is traced
  uint motion_slot;
  float3 cache_corner;  // of the box the cache knows, in world space
  float cache_size;
  uint mirror_rays;  // for each pixel that mirrors; 0: none does
  uint bounced_only;  // to look at: without the light that comes straight from the sky and from what glows
};
cbuffer Pass : register(b1) {
  uint unused_mode;
  uint apart;  // the pixels between samples
  uint from, to, old;  // pictures, counted from first_slot
};

RaytracingAccelerationStructure scene : register(t0);  // view space
struct Caster {
  uint triangles;  // byte offset of the first, 16 bytes each, see Surfaces in native_shadows.cpp
  uint slot, sampler_index;
  float alpha_cut;  // 0: solid, below 0: solid, and glows only where its texture is clear
  uint indices;     // of a mesh the GPU deforms: its first one. ~0: the mesh keeps its shape
  uint vertices;    // byte offset of the deformed positions
  float3 glow;      // times its texture: the light it gives
  uint glow_slot;   // 0, or the maps whose alpha channel says how much each texel glows, 1 for not at all
  float least_glow;  // of a texel, then
};
StructuredBuffer<Caster> casters : register(t1);  // by instance ID + geometry
ByteAddressBuffer kept_triangles : register(t2), deformed_triangles : register(t3);
ByteAddressBuffer deformed_vertices : register(t4), deformed_indices : register(t5);
Texture2D textures[4096] : register(t0, space1);
RWTexture2D<float4> pictures[22] : register(u0, space2);
SamplerState samplers[9] : register(s0);
struct CacheInput {  // as the library wants it
  float3 position;  // 0 to 1 in the box
  float2 normal;    // its angles, 0 to 1 each
  float2 view;
  float3 albedo;
  float roughness;
};
struct Waiting {  // for an answer
  uint pixel;
  float3 through;
};
RWStructuredBuffer<CacheInput> questions : register(u0, space3), lessons : register(u2, space3);
RWStructuredBuffer<float3> answers : register(u1, space3), targets : register(u3, space3);
RWStructuredBuffer<uint> counts : register(u4, space3);  // of the questions, of the lessons
RWStructuredBuffer<Waiting> waiting : register(u5, space3);
RWByteAddressBuffer cells : register(u6, space3);  // see CellOf

static const uint mode = MODE;  // see main
static const uint kSunRaw = 0, kSun = 1, kRaw = 2, kOldDistance = 5, kLight = 6, kSkyAverage = 8, kMirror = 9, kAir = 10, kNewAir = 11, kLamps = 12, kHalfDepth = 13, kHalfMotion = 14,
                  kHalfNormals = 15, kHalfPaint = 16, kHalfRaw = 17, kHalfLight = 18, kNewMirror = 19, kQuick = 20;  // as in NativeShadows
static const float kLongestMemory = 16, kMovingMemory = 6;  // samples, one every four frames
// Frames, after AMD's network: its answer boils slowly. The long one keeps still what lies still. The quick one tells when
// that is no longer true: a shadow that comes or goes.
static const float kLongestAfterNetwork = 32, kQuickAfterNetwork = 12;

float Distance(int2 pixel) {  // along the view; 0: nothing drawn there
  const float d = textures[depth_slot].Load(int3(clamp(pixel, 0, int2(size) - 1), 0)).x;
  // The last hundredth is of the layer behind the level: the same near plane, no far end, the whole range of depth.
  return d >= 1 ? 0 : d > 0.9901 ? depth_terms.y / depth_terms.x / (1 - d) : depth_terms.y / (d + depth_terms.x);
}
float3 Position(int2 pixel, float w) {
  return float3(((pixel + 0.5 - jitter) / size * 2 - 1) * float2(1, -1) / projection * w, -w);
}
float4 Picture(uint picture, int2 pixel) { return textures[NonUniformResourceIndex(first_slot + picture)].Load(int3(pixel, 0)); }
// What is remembered from frame to frame must be a number: one that is not, as a network's first answer may be, would be
// mixed into all that follows and spread until the whole picture is black. By its bits: compilers take NaN tests out.
bool Broken(float4 v) { return any((asuint(v) & 0x7F800000) == 0x7F800000); }
float4 Sound(float4 v) { return Broken(v) ? 0 : v; }
float Luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float Brightest(float3 c) { return max(c.r, max(c.g, c.b)); }
// A single path's light, limited: a bright one would leave a speck. Not by luminance alone, in which blue counts for so
// little that a spark of 55 went through as one of 4.
float3 Limited(float3 c) { return c * min(1, 4 / max(max(Luminance(c), 0.35 * Brightest(c)), 1e-4)); }

// Three random numbers from three whole ones (pcg3d by Jarzynski and Olano).
float3 Random(uint3 v) {
  v = v * 1664525u + 1013904223u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  v ^= v >> 16u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  return (v >> 8) / 16777216.0;
}

uint4 Triangle(Caster caster, uint index) {
  const uint at = caster.triangles + index * 16;
  return caster.indices == ~0u ? kept_triangles.Load4(at) : deformed_triangles.Load4(at);
}
float4 TexelOf(uint slot, Caster caster, uint4 corners, float2 barycentrics, float level) {
  const float2 a = f16tof32(uint2(corners.x, corners.x >> 16)), b = f16tof32(uint2(corners.y, corners.y >> 16)),
               c = f16tof32(uint2(corners.z, corners.z >> 16));
  // Upscaled textures have two more levels.
  uint wide, high;
  textures[NonUniformResourceIndex(slot)].GetDimensions(wide, high);
  if (max(wide, high) > 1024) level += 2;
  return textures[NonUniformResourceIndex(slot)].SampleLevel(
      samplers[NonUniformResourceIndex(caster.sampler_index)],
      a * (1 - barycentrics.x - barycentrics.y) + b * barycentrics.x + c * barycentrics.y, level);
}
float4 Texel(Caster caster, uint4 corners, float2 barycentrics, float level) {
  return TexelOf(caster.slot, caster, corners, barycentrics, level);
}
bool Solid(uint caster_index, uint triangle_index, float2 barycentrics) {
  const Caster caster = casters[caster_index];
  const uint4 corners = Triangle(caster, triangle_index);
  const float3 alpha = (corners.w >> uint3(16, 21, 26) & 31) / 31.0;
  return Texel(caster, corners, barycentrics, 0).a *
             dot(alpha, float3(1 - barycentrics.x - barycentrics.y, barycentrics)) >= caster.alpha_cut;
}
#define FIND(query)                                                                                          \
  while (query.Proceed()) {                                                                                  \
    if (Solid(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(), \
              query.CandidateTriangleBarycentrics())) {                                                      \
      query.CommitNonOpaqueTriangleHit();                                                                    \
    }                                                                                                        \
  }

static const uint kSolid = 3, kSprites = 4;  // masks, as in native_shadows.cpp

bool Blocked(float3 origin, float3 direction) {
  RayDesc ray = {origin, 0, direction, 10000};
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  query.TraceRayInline(scene, RAY_FLAG_NONE, kSolid, ray);
  FIND(query)
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

// Across a triangle, of any length.
float3 Across(Caster caster, uint4 corners, uint index, float3x3 placed) {
  if (caster.indices == ~0u) {
    float3 n = float3((int2(corners.w << 24, corners.w << 16) >> 24) / 127.0, 0);
    n.z = 1 - abs(n.x) - abs(n.y);
    if (n.z < 0) n.xy = (1 - abs(n.yx)) * select(n.xy < 0, -1, 1);
    return mul(placed, n);
  }
  float3 p[3];
  for (uint i = 0; i < 3; ++i) {
    const uint which = caster.indices + index * 3 + i;
    const uint vertex = deformed_indices.Load(which / 2 * 4) >> (which % 2 * 16) & 0xFFFF;
    p[i] = asfloat(deformed_vertices.Load3(caster.vertices + vertex * 12));
  }
  return cross(p[1] - p[0], p[2] - p[0]);
}

// Whether something stands between a surface and the sun. The game lays sheets of grass, dirt and wood a little above
// the ground: what is met from behind, close above the surface and along it, is one of those, whose shadow would make
// it float.
static const float kSheet = 2;
bool Shaded(float3 origin, float3 direction, float3 normal) {
  RayDesc ray = {origin, 0, direction, 10000};
  for (uint i = 0; i < 3; ++i) {
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, kSolid, ray);
    FIND(query)
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
    const float along = query.CommittedRayT();
    if (query.CommittedTriangleFrontFace() || along * dot(direction, normal) > kSheet) return true;
    const Caster caster = casters[query.CommittedInstanceID() + query.CommittedGeometryIndex()];
    const uint index = query.CommittedPrimitiveIndex();
    const float3 across = Across(caster, Triangle(caster, index), index, (float3x3)query.CommittedObjectToWorld3x4());
    if (abs(dot(across, normal)) < 0.8 * length(across)) return true;
    ray.TMin = along + 0.001;
  }
  return Blocked(origin + direction * ray.TMin, direction);
}

struct Surface {
  float along;  // the ray; 0: nothing
  float3 normal, albedo, glow;
  bool moves;  // deformed, as figures are
};
// level: of its texture, for how coarse a look at it will do.
Surface Nearest(float3 origin, float3 direction, float level) {
  Surface found = (Surface)0;
  RayDesc ray = {origin, 0, direction, 10000};
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(scene, RAY_FLAG_NONE, kSolid, ray);
  FIND(query)
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return found;
  found.along = max(query.CommittedRayT(), 1e-6);
  const Caster caster = casters[query.CommittedInstanceID() + query.CommittedGeometryIndex()];
  const uint index = query.CommittedPrimitiveIndex();
  const uint4 corners = Triangle(caster, index);
  found.normal = Across(caster, corners, index, (float3x3)query.CommittedObjectToWorld3x4());
  found.normal = normalize(found.normal + float3(0, 0, 1e-12));
  if (dot(found.normal, direction) > 0) found.normal = -found.normal;
  // The game shows its textures twice as bright as they are.
  const float4 texel = Texel(caster, corners, query.CommittedTriangleBarycentrics(), level);
  const float3 seen = caster.slot ? texel.rgb * 2 : 0.6;
  const float3 color = pow(max(seen, 0), 2.2);
  found.albedo = min(color, 0.9);
  found.glow = color * caster.glow;
  found.moves = caster.indices != ~0u;
  if (caster.glow_slot) {
    const float much = 1 - TexelOf(caster.glow_slot, caster, corners, query.CommittedTriangleBarycentrics(), 0).a;
    found.glow *= max(much * much, caster.least_glow);
  }
  if (caster.alpha_cut < 0) {  // cracks; for scattered light blurred, or the few rays that meet one would flicker
    found.glow = caster.glow * (1 - (level > 0 ? Texel(caster, corners, query.CommittedTriangleBarycentrics(), 5).a : texel.a));
  }
  return found;
}
// The light of the glowing sprites on the way: they add to the picture and hide nothing.
float3 Sprites(float3 origin, float3 direction, float along) {
  float3 sum = 0;
  if (!sprites) return sum;
  RayDesc ray = {origin, 0, direction, along > 0 ? along : 10000};
  RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> query;
  query.TraceRayInline(scene, RAY_FLAG_NONE, kSprites, ray);
  while (query.Proceed()) {
    const Caster caster = casters[query.CandidateInstanceID() + query.CandidateGeometryIndex()];
    const uint4 corners = Triangle(caster, query.CandidatePrimitiveIndex());
    const float2 at = query.CandidateTriangleBarycentrics();
    const float4 texel = Texel(caster, corners, at, 0);
    const float3 alpha = (corners.w >> uint3(16, 21, 26) & 31) / 31.0;
    sum += pow(max(texel.rgb * texel.a * dot(alpha, float3(1 - at.x - at.y, at)), 0), 2.2) * caster.glow;
  }
  return sum;
}

// The sky is painted on the six sides of a box around the camera, side by side (Renderer::Render).
float SkyPaint(float2 at) {
  return Luminance(pow(max(textures[sky_slot].SampleLevel(samplers[8], at, 0).rgb, 0), 2.2));
}
float2 SkyPlace(float3 direction) {
  const float3 d = mul(direction, (float3x3)world_from_view), size_of = abs(d);
  const uint axis = size_of.x > max(size_of.y, size_of.z) ? 0 : size_of.y > size_of.z ? 1 : 2;
  const uint side = axis * 2 + (d[axis] < 0);
  const float2 at = clamp(float2(d[(axis + 1) % 3], -d[(axis + 2) % 3]) / size_of[axis], -0.99, 0.99) * 0.5 + 0.5;
  return float2((side + at.x) / 6, at.y);
}
float3 SkySeen(float3 direction) {
  return pow(max(textures[sky_slot].SampleLevel(samplers[8], SkyPlace(direction), 0).rgb, 0), 2.2);
}
// Its light: bright where the paint is. The glow around the sun has the paint's colour, the rest that of the
// level's shade: the game lights what faces away from the sun in violet under an orange sky.
float3 Sky(float3 direction) {
  const float3 paint = SkySeen(direction);
  const float bright = Luminance(paint) / Picture(kSkyAverage, 0).x;
  return bright * lerp(sky_light, paint * Luminance(sky_light) / max(Luminance(paint), 1e-4), smoothstep(0.8, 2, bright));
}
float SkyAverage() {
  float2 sum = 1e-6;
  for (uint i = 0; i < 6 * 16 * 16; ++i) {
    const float2 at = (float2(i % 16, i / 16 % 16) + 0.5) / 16, off = at * 2 - 1;
    sum += float2(SkyPaint(float2((i / 256 + at.x) / 6, at.y)), 1) * pow(1 + dot(off, off), -1.5);  // what it fills of the view
  }
  return sum.x / sum.y;
}

float3 Around(float3 axis, float2 random, float widest) {  // on a disc of that radius, as light counts
  const float3 side = normalize(cross(axis, abs(axis.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
  const float r = sqrt(random.x) * widest, angle = random.y * 6.2831853;
  return normalize((side * cos(angle) + cross(axis, side) * sin(angle)) * r + axis * (widest < 1 ? 1 : sqrt(max(1 - r * r, 0))));
}

// A direction for light to come from: as it counts for the surface, or one of what glows, the likelier the more
// of the light that may give; small ones would be met too rarely. share: what the light from there counts for,
// so that the average stays the same whatever is chosen. normal 0: in the air, where all directions count alike.
// How likely the lamp is to be chosen, against the others. to: the direction to it, w: the square of the sine of the
// angle it covers.
float LampWeight(uint index, float3 origin, float3 normal, bool air, out float4 to) {
  const float4 ball = Picture(kLamps, int2(index, 0));
  const float3 off = ball.xyz - origin;
  const float square = max(dot(off, off), 1e-6), sine = ball.w * ball.w / square;
  to = float4(off / sqrt(square), sine);
  const float facing = air ? 0.25 : saturate(dot(to.xyz, normal) + sqrt(sine));
  return ball.w > 0 && sine < 0.9 ? brightness[index].x * sine * facing : 0;
}
// How many of the rays go to lamps with that weight. Their textures are about a quarter as bright as white. Not more
// than half, or there is too little left for the rest.
float Aimed(float sum) { return sum > 0 ? min(0.5, sum / (sum + 4 * Luminance(sky_light))) : 0; }
// Around the way most light comes from, guide as Guide() says; what would go into the surface is mirrored on it. Times pi.
float Lobe(float along, float narrow) { return narrow / (2 * (1 - exp(-2 * narrow))) * exp(narrow * (along - 1)); }
float LobeChance(float3 direction, float3 normal, float4 guide) {
  return Lobe(dot(direction, guide.xyz), guide.w) + Lobe(dot(reflect(direction, normal), guide.xyz), guide.w);
}
float3 Toward(float3 origin, float3 normal, float3 random, float4 guide, out float share) {
  const bool air = !any(normal != 0);
  // No arrays of the lamps: with those the GPU works on far fewer pixels at a time.
  float4 lamp, chosen = 0;
  float sum = 0, left = frac(random.z * 4096);
  uint i;
  for (i = 0; i < glowing_count; ++i) {
    const float weight = LampWeight(i, origin, normal, air, lamp);
    if (weight <= 0) continue;
    sum += weight;
    left *= sum;
    if (left < weight) {
      chosen = lamp;
      left /= weight;
    } else {
      left = (left - weight) / (sum - weight);
    }
  }
  const float aimed = Aimed(sum), guided = guide.w > 0 && !air ? 0.6 * (1 - aimed) : 0;
  float3 direction;
  if (random.z < aimed) {
    const float3 axis = chosen.xyz, side = normalize(cross(axis, abs(axis.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
    const float down = random.x * chosen.w / (1 + sqrt(1 - chosen.w));  // 1 - the cosine, evenly
    const float angle = random.y * 6.2831853;
    direction = axis * (1 - down) + (side * cos(angle) + cross(axis, side) * sin(angle)) * sqrt(down * (2 - down));
  } else if (random.z < aimed + guided) {
    const float along = 1 + log(max(random.x + (1 - random.x) * exp(-2 * guide.w), 1e-30)) / guide.w, angle = random.y * 6.2831853;
    const float3 axis = guide.xyz, side = normalize(cross(axis, abs(axis.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
    direction = axis * along + (side * cos(angle) + cross(axis, side) * sin(angle)) * sqrt(max(1 - along * along, 0));
    if (dot(direction, normal) < 0) direction = reflect(direction, normal);
  } else if (air) {
    const float z = random.x * 2 - 1, angle = random.y * 6.2831853;
    direction = float3(sqrt(max(1 - z * z, 0)) * float2(cos(angle), sin(angle)), z);
  } else {
    direction = Around(normal, random.xy, 1);
  }
  const float counts = air ? 0.25 : saturate(dot(direction, normal));  // both times pi
  float chance = (1 - aimed - guided) * counts;
  if (guided > 0) chance += guided * LobeChance(direction, normal, guide);
  if (aimed > 0) {
    for (i = 0; i < glowing_count; ++i) {
      const float weight = LampWeight(i, origin, normal, air, lamp);
      const float3 off = cross(direction, lamp.xyz);
      if (weight > 0 && dot(direction, lamp.xyz) > 0 && dot(off, off) <= lamp.w) {
        chance += aimed * weight / sum * (1 + sqrt(1 - lamp.w)) / (2 * lamp.w);
      }
    }
  }
  share = chance > 0 ? counts / chance : 0;
  return direction;
}

// What was found for a surface in the frame before, if it was in the picture: the light from all around, and how much
// of the sun it saw. It stands for all further bounces.
bool Known(float3 at, float3 normal, out float4 light) {
  light = 0;
  const float4 before = mul(float4(at, 1), old_from_view);
  if (fresh || before.z >= 0 || dot(normal, at) >= 0) return false;  // the picture shows only what faces it
  const int2 pixel = int2(floor((before.xy / -before.z * projection * float2(1, -1) * 0.5 + 0.5) * size + old_jitter));
  if (any(pixel < 0) || any(pixel >= int2(size)) ||
      abs(Picture(kOldDistance, pixel).x + before.z) > 0.02 - 0.01 * before.z) {
    return false;
  }
  light = float4(Picture(kLight, pixel).rgb, Picture(kSun, pixel).x);
  return true;
}

// AMD's neural cache of the light that comes to surfaces from all around (kLight), for those out of the picture. What
// it is asked and taught has neither paint nor view: the light falls the same on all.
static const uint kMostLessons = 8192;  // as in NativeShadows
CacheInput Asked(float3 at, float3 normal) {
  const float3 n = normalize(mul(normal, (float3x3)world_from_view));
  CacheInput here;
  here.position = (mul(float4(at, 1), world_from_view).xyz - cache_corner) / cache_size;
  here.normal = float2(acos(clamp(n.z, -1, 1)) / 3.14159265, atan2(n.y, n.x) / 6.2831853 + 0.5);
  here.view = float2(1, 0);
  here.albedo = 0.5;
  here.roughness = 1;
  return here;
}
bool Inside(CacheInput here) { return all(here.position > 0) && all(here.position < 1); }
void Teach(CacheInput here, float3 light) {
  uint at;
  InterlockedAdd(counts[1], 1, at);
  if (at >= kMostLessons) return;
  lessons[at] = here;
  targets[at] = light * min(1, 4 / max(Luminance(light), 1e-4));
}
static bool lesson = false;  // the path goes on to teach what comes to lesson_at
static CacheInput lesson_at;
static float3 lesson_sum, lesson_through;

// What light comes to the surfaces of the level, in the picture or not, kept in cells of the world: about 25 pixels
// wide, larger with the distance, one for each side a surface can face. All paths that start in one or pass it add to
// it, so that it knows after some frames what a pixel would take minutes to find; where most light comes from too, for
// Toward(). A table by hash, 64 bytes each:
//   0: its key, 0: free. 4: samples in this frame, 8: their light, 20: their directions by luminance, in whole numbers
//   32: the light, 44: samples in all, 48: the directions by luminance, 60: frames without a sample
static const uint kCells = 1 << 18, kNoCell = ~0u;  // as in NativeShadows
static const float kCellMemory = 1.0 / 12, kCellScale = 1024;  // of a frame's samples
uint CellOf(float3 at, float3 normal, float3 random) {
  const float size_of = exp2(floor(log2(max(length(at), 2) * 0.02)));
  const float3 n = normalize(mul(normal, (float3x3)world_from_view)), across = abs(n);
  // A random place nearby, on the same surface: or the cells would show.
  float3 off = random - 0.5;
  off -= n * dot(off, n);
  const int3 place = int3(floor(mul(float4(at, 1), world_from_view).xyz / size_of + off + n * 0.37));
  const uint axis = across.x > max(across.y, across.z) ? 0 : across.y > across.z ? 1 : 2;
  uint3 v = uint3(place) * uint3(73856093u, 19349663u, 83492791u) + uint3(axis * 2 + (n[axis] < 0), asuint(size_of) >> 23, 0);
  v = v * 1664525u + 1013904223u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  v ^= v >> 16u;
  v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
  const uint key = v.y | 1, first = v.x % (kCells / 8) * 512;
  uint i;
  for (i = 0; i < 8; ++i) {
    if (cells.Load(first + i * 64) == key) return first + i * 64;
  }
  for (i = 0; i < 8; ++i) {
    uint before;
    cells.InterlockedCompareExchange(first + i * 64, 0, key, before);
    if (before == 0 || before == key) return first + i * 64;
  }
  return kNoCell;
}
// The buffer has no bounds the GPU would keep to: a read at kNoCell, even one whose result is not used, takes it down.
uint InTable(uint cell) { return cell & (kCells * 64 - 64); }
float CellSamples(uint cell) { return cell == kNoCell ? 0 : asfloat(cells.Load(InTable(cell) + 44)); }
float3 CellLight(uint cell) { return asfloat(cells.Load3(InTable(cell) + 32)); }
// The way most light comes from, and how much of it from there; w 0: not known yet.
float4 Guide(uint cell) {
  if (CellSamples(cell) < 32) return 0;
  const float3 way = mul((float3x3)world_from_view, asfloat(cells.Load3(InTable(cell) + 48)));
  const float much = length(way), r = min(much / max(Luminance(CellLight(cell)), 1e-6), 0.98);
  return much > 1e-6 && r > 0.1 ? float4(way / much, r * (3 - r * r) / (1 - r * r)) : 0;
}
void AddToCell(uint cell, float3 light, float3 way) {
  if (cell == kNoCell || !all(light >= 0) || Broken(float4(light, 0)) || Broken(float4(way, 0))) return;
  cell = InTable(cell);
  light = Limited(light);
  const uint3 whole = uint3(light * kCellScale + 0.5);
  const int3 ways = int3(round(mul(way, (float3x3)world_from_view) * Luminance(light) * kCellScale));
  uint unused;
  cells.InterlockedAdd(cell + 4, 1, unused);
  for (uint i = 0; i < 3; ++i) {
    if (whole[i]) cells.InterlockedAdd(cell + 8 + 4 * i, whole[i], unused);
    if (ways[i]) cells.InterlockedAdd(cell + 20 + 4 * i, uint(ways[i]), unused);
  }
}
void KeepCell(uint cell) {  // once a frame
  if (!cells.Load(cell)) return;
  const uint found = cells.Load(cell + 4);
  if (!found) {
    const uint age = cells.Load(cell + 60) + 1;
    cells.Store(cell + 60, age);
    if (age > 1200) {  // room for others
      cells.Store4(cell + 32, 0);
      cells.Store4(cell + 48, 0);
      cells.Store(cell, 0);
    }
    return;
  }
  const float all_of = min(asfloat(cells.Load(cell + 44)) + found, 1e6), much = max(found / all_of, kCellMemory), each = 1 / (kCellScale * found);
  const float3 light = lerp(asfloat(cells.Load3(cell + 32)), cells.Load3(cell + 8) * each, much);
  const float3 way = lerp(asfloat(cells.Load3(cell + 48)), int3(cells.Load3(cell + 20)) * each, much);
  cells.Store4(cell + 4, 0);
  cells.Store3(cell + 20, 0);
  cells.Store4(cell + 32, asuint(float4(light, all_of)));
  cells.Store4(cell + 48, uint4(asuint(way), 0));
}

// A fire in a bowl lights the room below as well, in the paint of the artists too: the bowl throws light back, but what is
// on its way from the fire through it still arrives. Not at the bowl itself.
// Hidden lamps hang where a figure's head or hands can be, and there is nothing to see of them: hair that swung beside one
// darkened half the room and lit it again. What moves blocks the less of their light the nearer it is to the lamp.
float3 ThroughBowl(float3 origin, float3 at, float3 direction, bool moves) {
  for (uint i = 0; i < glowing_count; ++i) {
    const float3 light = brightness[i].yzw;
    if (!any(light != 0)) continue;
    const float4 ball = Picture(kLamps, int2(i, 0));
    const float3 to = ball.xyz - at, off = cross(direction, to);
    const float along = dot(direction, to);
    if (along <= ball.w || length(ball.xyz - origin) <= 2 || dot(off, off) >= ball.w * ball.w) continue;
    if (any(light < 0)) {
      if (moves) return -light * saturate(mul(direction, (float3x3)world_from_view).y) * (1 - smoothstep(2, 6, length(to)));
    } else if (dot(to, to) < 4) {
      return light;
    }
  }
  return 0;
}

static uint path = number;  // for its random numbers
static float first_along = 0;  // how far the first ray of Arriving() went
static const float kContact = 0, kContactReach = 3;
// In a room lit by bowls. The artists' light, which says how strong those are, has what the room throws back in it already,
// and Persephone's red walls threw back three times what came straight from the lamps: nobody had a shadow there.
static const float kBowlBounce = 0.18;
float3 Arriving(float3 origin, float3 normal, uint2 pixel) {
  float3 sum = 0, through = 1, straight = 0;  // straight: to be left out
  // Of the cells it starts in and first meets. What figures and sparks give is left out: they move on, cells remember.
  float3 loose = 0, first_way = 0, next_sum = 0, next_through = 0, next_way = 0;
  uint first = kNoCell, next = kNoCell;
  float4 guide = 0;
  if (!cached && any(normal != 0)) {
    first = CellOf(origin, normal, Random(uint3(pixel, path * 32 + 27)));
    guide = Guide(first);
  }
  for (uint bounce = 0; bounce < 12; ++bounce) {
    const float3 random = Random(uint3(pixel, path * 32 + bounce * 2));
    if (bounce > 1) {  // on by chance, and brighter for it: the average is that of all bounces
      float on = min(0.95, max(through.r, max(through.g, through.b)));
      if (Random(uint3(pixel.yx, path * 32 + bounce)).x >= on) break;
      if (bounce == 2) {  // whole groups of pixels together: the GPU waits for the last one of each
        if (Random(uint3(pixel / 16, path)).x >= 0.125) break;
        on *= 0.125;
      }
      through /= on;
    }
    // Toward the lamps too at each surface on the way: met by chance, those are what leaves specks in a cave.
    float share;
    const float3 direction = Toward(origin, normal, random, guide, share);
    if (bounce == 0) first_way = direction;
    if (bounce == 1) next_way = direction;
    if (share <= 0) break;
    through *= share;
    Surface hit = Nearest(origin, direction, 3);
    if ((bowls & 1) && hit.along > 0 && !any(hit.glow > 0)) hit.glow = ThroughBowl(origin, origin + direction * hit.along, direction, hit.moves);
    if (bounce == 0) first_along = hit.along > 0 ? hit.along : 60000;
    const float3 sparks = Sprites(origin, direction, hit.along);
    sum += through * (sparks + hit.glow);
    loose += through * (sparks + (hit.moves ? hit.glow : 0));
    if (hit.along <= 0) sum += through * Sky(direction);
    if (bounce == 0 && bounced_only) straight = sum;
    if (hit.along <= 0) break;
    // The game paints twice as bright as things are: what stands on the floor would throw back all the light it keeps
    // off it, and seem to float. Close by, up to the height of a crate, it throws back less.
    through *= hit.albedo * (bounce == 0 && bowls & 2 ? kBowlBounce : 1) * (bounce == 0 ? lerp(kContact, 1, smoothstep(0, kContactReach, hit.along)) : 1);
    normal = hit.normal;
    origin += direction * hit.along;
    float4 known;
    const bool pictured = Known(origin, normal, known);
    const float facing = saturate(dot(normal, to_sun));
    if (pictured) {
      sum += through * sun_light * facing * known.a;
    } else {
      origin += (normal - direction) * (0.01 + 0.0005 * length(origin));
      if (facing > 0 && !Blocked(origin, Around(to_sun, Random(uint3(pixel, path * 32 + bounce * 2 + 1)).xy, sun_radius))) {
        sum += through * sun_light * facing;
      }
    }
    if (cached && pictured && !bounced_only) {
      sum += through * known.rgb;
      break;
    }
    if (!cached) {
      const float3 chance = Random(uint3(pixel, path * 32 + 28 + min(bounce, 2)));
      const uint cell = CellOf(origin, normal, chance);
      const float samples = CellSamples(cell);
      // Before the picture's own light, which still has some noise and would hand it round and round. Each eighth path
      // goes on, for the cell to learn: whole groups of pixels together, as further up.
      if (samples >= 32 && (pictured || bounce > 0 || Random(uint3(pixel / 16, path)).y >= 0.125)) {
        sum += through * CellLight(cell);
        break;
      }
      if (pictured && !bounced_only) {  // the picture's has no light but the bounced one then
        sum += through * known.rgb;
        break;
      }
      if (bounce == 0) {
        next = cell;
        next_sum = sum - loose;
        next_through = through;
      }
      guide = Guide(cell);
    }
    if (mode == 11 && cached && bounce == 0) {
      const CacheInput here = Asked(origin, normal);
      if (!Inside(here)) continue;
      if (Random(uint3(pixel, path * 32 + 30)).z < 1 / 64.0) {
        lesson = all(through > 0.02);
        lesson_at = here;
        lesson_sum = sum;
        lesson_through = through;
      } else if (cached > 1) {
        uint at;
        InterlockedAdd(counts[0], 1, at);
        questions[at] = here;
        waiting[at].pixel = pixel.x | pixel.y << 16;
        waiting[at].through = through;
        return sum - straight;
      }
    }
  }
  AddToCell(first, sum - loose, first_way);
  if (all(next_through > 0.01)) AddToCell(next, (sum - loose - next_sum) / next_through, next_way);
  return sum - straight;
}

float2 Check(float3 eye) {  // do rays meet the surfaces drawn?
  const Surface hit = Nearest(0, normalize(eye), 0);
  return hit.along > 0 ? float2(abs(hit.along - length(eye)) < 0.02 + 0.005 * length(eye), 1) : 0;
}

float3 Off(float3 eye, float w) { return eye - normalize(eye) * (0.02 + 0.002 * w); }  // the surface, toward the camera

void Trace(uint2 pixel, float w, bool check, bool second) {
  const float3 eye = Position(pixel, w);
  if (check) {
    pictures[kSun][pixel] = float4(Check(eye), 0, 0);
    return;
  }
  const float3 origin = Off(eye, w);
  // Interleaved gradient noise: neighbours look at different points of the disc, the same ones each frame.
  const float noise = frac(52.9829189 * frac(dot(float2(pixel), float2(0.06711056, 0.00583715))));
  // Two rays, one to each half of the disc; one will do for what faces away. The first ones of neighbours go to
  // different halves, and the second is traced only where neighbours see different things: at the edges of shadows.
  const float3 normal = textures[normals_slot].Load(int3(pixel, 0)).xyz;
  const int rays = dot(normal, to_sun) > 0 ? 2 : 1;
  int i = rays > 1 ? (pixel.x ^ pixel.y) & 1 : 0;
  float seen = 0;
  if (second) {
    const float first = Picture(kSun, pixel).x;
    seen = first;
    bool alike = true;
    for (int k = 0; k < 9; ++k) {
      const int2 at = clamp(int2(pixel) + int2(k % 3, k / 3) - 1, 0, int2(size) - 1);
      alike = alike && Picture(kSun, at).x == first;
    }
    if (rays > 1 && !alike) {
      i = 1 - i;
      seen = (seen + !Shaded(origin, Around(to_sun, float2((i + noise) / 2, frac((i + noise) * 0.381966)), sun_radius), normal)) / 2;
    }
    pictures[kSunRaw][pixel] = seen;
  } else {
    pictures[kSun][pixel] = !Shaded(origin, Around(to_sun, float2((i + noise) / float(rays), frac((i + noise) * 0.381966)), sun_radius), normal);
  }
}

void TraceLight(uint2 pixel, float w) {
  const float3 normal = normalize(textures[normals_slot].Load(int3(pixel, 0)).xyz + float3(0, 0, 1e-6));
  const float3 origin = Off(Position(pixel, w), w);
  path = number;
  float3 light = Arriving(origin, normal, pixel);
  if (!cached) {
    light = Limited(light);
    for (uint k = 1; k < paths; ++k) {
      path = number + k * 7919;
      light += Limited(Arriving(origin, normal, pixel));
    }
    light /= paths;
  }
  if (cached && !bounced_only) {
    if (lesson) Teach(lesson_at, (light - lesson_sum) / lesson_through);
    const float3 eye = Position(pixel, w);
    const CacheInput here = Asked(eye, normal);
    float4 known;
    if (Random(uint3(pixel, number * 32 + 29)).z < 1 / 400.0 && Inside(here) && Known(eye, normal, known)) Teach(here, known.rgb);
  }
  pictures[kRaw][pixel] = Sound(float4(Limited(light), first_along));
}

// The cache's answers into the light of the pixels that asked.
void Answer(uint at) {
  if (at >= counts[0]) return;
  const uint2 pixel = uint2(waiting[at].pixel & 0xFFFF, waiting[at].pixel >> 16);
  const float4 before = pictures[kRaw][pixel];
  const float3 light = before.rgb + waiting[at].through * max(answers[at], 0);
  pictures[kRaw][pixel] = Sound(float4(Limited(light), before.a));
}

// What leaves a surface toward the ray that met it: with the light found for it where it is in the picture.
float3 Leaving(Surface hit, float3 at) {
  // shortcut: out of the picture all shade gets the same part of the sky; trace a bounce if mirrors look flat.
  float3 light = sky_light * 0.6;
  float seen = -1;
  const float w = -at.z;
  if (w > 0) {
    const int2 pixel = int2(floor((at.xy / w * projection * float2(1, -1) * 0.5 + 0.5) * size + jitter));
    if (all(pixel >= 0) && all(pixel < int2(size)) && abs(Distance(pixel) - w) < 0.02 + 0.01 * w &&
        dot(textures[normals_slot].Load(int3(pixel, 0)).xyz, hit.normal) > 0.5) {
      light = Picture(kLight, pixel).rgb;
      seen = Picture(kSun, pixel).x;
    }
  }
  const float facing = saturate(dot(hit.normal, to_sun));
  if (seen < 0) seen = facing > 0 && !Blocked(at + hit.normal * (0.01 + 0.0005 * length(at)), to_sun);
  return hit.glow + hit.albedo * (light + sun_light * facing * seen);
}

// What mirrors show: those surfaces have 2 more in the alpha of their normal, worn metal, which blurs it, 4, pools on the ground 10.
void Mirror(uint2 pixel, float w) {
  const float4 surface = textures[normals_slot].Load(int3(pixel, 0));
  if (surface.a < 2 || !mirror_rays) {
    pictures[kNewMirror][pixel] = 0;
    return;
  }
  const float3 eye = Position(pixel, w), look = normalize(eye), origin = eye - look * (0.02 + 0.002 * w);
  const bool pool = surface.a >= 8, glass = surface.a >= 16, worn = !pool && surface.a >= 4;  // glass: the portal's disc
  // With what the same surface showed in the last frames: on a figure in motion each pixel's few rays are others every
  // time, and what they meet changes its light where it leaves the picture. That glittered.
  float4 kept = 0;
  const float4 before = mul(float4(eye, 1), old_from_view);
  const bool moving = fmod(surface.a, 2) > 0.75;
  bool rests = !moving;  // much that could move does not, as the gauges in Flynn's cabin: that sparkled
  if (!fresh && before.z < 0) {
    float2 place = (before.xy / -before.z * projection * float2(1, -1) * 0.5 + 0.5) * size + old_jitter - 0.5;
    if (moving) {
      const float2 went = pixel - jitter + textures[motion_slot].Load(int3(pixel, 0)).xy * size + old_jitter;
      rests = length(went - place) < 0.02;
      place = went;
    }
    const int2 corner = int2(floor(place));
    const float2 part = place - corner;
    for (int i = 0; i < 4; ++i) {
      const int2 step = int2(i & 1, i >> 1), at = corner + step;
      if (any(at < 0) || any(at >= int2(size)) || abs(Picture(kOldDistance, at).x + before.z) > (moving ? 0.04 : 0.015) * w) continue;
      const float2 share = lerp(1 - part, part, step);
      kept += Picture(kMirror, at) * share.x * share.y;  // its alpha is 0 where nothing mirrored
    }
  }
  kept = Sound(kept);
  // Whole decks are of worn metal: a quarter of its pixels at a time, the others keep what they had.
  // In blocks: the card works on those together, and one that traces holds up the rest.
  if (worn && kept.a > 0.5 && (pixel.x / 8 + pixel.y / 8 * 2 + number & 3)) {
    pictures[kNewMirror][pixel] = float4(kept.rgb / kept.a, 1);
    return;
  }
  float3 sum = 0;
  const uint rays = worn ? (mirror_rays + 1) / 2 : mirror_rays;
  for (uint k = 0; k < rays; ++k) {  // the same ones each frame, or it would flicker; not where many frames make the blur
    // The normals around here too: the relief of a small coin is finer than the pixels.
    const float4 near = textures[normals_slot].Load(int3(int2(pixel) + int2(k & 1, k >> 1 & 1), 0));
    const float3 straight = reflect(look, normalize(near.a >= 2 ? near.xyz : surface.xyz));
    // Worn metal's come evenly from all over the blur, one after another: at random, a small lamp among them made spots
    // that came and went.
    const float2 chance = worn ? frac(Random(uint3(pixel, 0)).xy + (number / 4 * rays + k) % 4096 * float2(0.7548777, 0.5698403)) : Random(uint3(pixel, k)).xy;
    const float3 direction = Around(straight, chance, worn ? (moving ? 0.07 : 0.15) : glass ? 0.003 : 0.03);
    Surface hit = Nearest(origin, direction, 0);
    float3 light = Sprites(origin, direction, hit.along);
    if (worn && !moving) {  // floors and rails are rough: the glow of a figure's eyes lay on them as a sharp yellow spot
      hit.glow = min(hit.glow, 0.25);
      light = min(light, 0.25);
    }
    // Pools mirror sharply: a lamp shows its paint there, as it does to the eye. The marks over heads were white blobs.
    if (pool) hit.glow /= max(max(hit.glow.r, hit.glow.g), max(hit.glow.b, 1));
    if (hit.along > 0) {
      light += Leaving(hit, origin + direction * hit.along);
    } else {
      // Metal and pools take the light from there, not its picture: straight above, the ship's evening sky is a flat blue.
      light += worn || pool ? Sky(direction) : SkySeen(direction);
    }
    // One ray in thousands that meets a small bright light would stay as a white dot.
    sum += worn ? min(light, 2) : light;
  }
  sum = Sound(float4(sum / rays, 0)).rgb;
  pictures[kNewMirror][pixel] = float4(kept.a > 0.01 ? lerp(kept.rgb / kept.a, sum, worn && rests ? 0.05 : 0.2) : sum, 1);
}

// The balls around what glows, those of deformed meshes from their vertices.
groupshared float3 lows[64], highs[64];
void FindLamp(uint index, uint part) {  // a group for each lamp
  if (index >= glowing_count) return;
  float4 ball = glowing[index];
  float3 low = 1e30, high = -1e30;
  uint i;
  if (ball.w < 0) {
    const uint at = asuint(ball.x), count = min(asuint(ball.y), 4096);
    for (i = part; i < count; i += 64) {
      uint which = i;
      if (ball.w < -1) {
        const uint listed = asuint(ball.z) + i;
        which = deformed_indices.Load(listed / 2 * 4) >> (listed % 2 * 16) & 0xFFFF;
      }
      const float3 vertex = asfloat(deformed_vertices.Load3(at + which * 12));
      low = min(low, vertex);
      high = max(high, vertex);
    }
  }
  lows[part] = low;
  highs[part] = high;
  GroupMemoryBarrierWithGroupSync();
  if (part) return;
  if (ball.w < 0) {
    for (i = 1; i < 64; ++i) {
      low = min(low, lows[i]);
      high = max(high, highs[i]);
    }
    ball = float4((low + high) / 2, length(high - low) / 2);
  }
  pictures[kLamps][uint2(index, 0)] = ball;
  // Where it was: that follows it, about eight frames behind. In world space.
  const float3 place = mul(float4(ball.xyz, 1), world_from_view).xyz;
  const float4 before = pictures[kLamps][uint2(index, 1)];
  const bool known = !fresh && !(bowls >> (16 + index) & 1) && before.w > 0 && length(before.xyz - place) < 20 * ball.w;
  pictures[kLamps][uint2(index, 1)] = float4(known ? lerp(before.xyz, place, 1.0 / 8) : place, ball.w);
}
// The light that comes from lamps that move, or did a moment ago: that must not be remembered for long, or it trails.
float MovingLight(float3 origin, float3 normal) {
  float sum = 0;
  for (uint i = 0; i < glowing_count; ++i) {
    const float4 ball = Picture(kLamps, int2(i, 0)), world = Picture(kLamps, int2(i, 1));
    const float3 was = mul((float3x3)world_from_view, world.xyz - world_from_view[3].xyz);
    const float moves = saturate(length(was - ball.xyz) / max(0.5 * ball.w, 0.05) - 0.1);
    if (moves <= 0) continue;
    float4 unused;
    const float3 off = was - origin;
    const float square = max(dot(off, off), 1e-6), sine = min(ball.w * ball.w / square, 0.9);
    const float there = brightness[i].x * sine * saturate(dot(off / sqrt(square), normal) + sqrt(sine));
    sum += moves * (LampWeight(i, origin, normal, false, unused) + there);
  }
  return sum;
}

// The light in the air, for what is see-through: 64 x 36 columns of the picture, each cut into 32 pieces, longer
// with the distance; the layers lie side by side, 8 in a row. As in kPixelShader. rgb: from all around, a: how
// much of the sun is seen. Under them in kAir the same once more, as they are: those to look at are smoothed.
static const float3 kAirCells = float3(64, 36, 32);
static const float kAirNear = 2, kAirReach = 500;  // times as far
float AirDistance(float layer) { return kAirNear * pow(kAirReach, layer / kAirCells.z); }
float4 AirLayer(float2 at, float layer) {
  const float2 inside = clamp(at * kAirCells.xy, 0.5, kAirCells.xy - 0.5);
  return textures[NonUniformResourceIndex(first_slot + kAir)].SampleLevel(
      samplers[8], (inside + float2(uint(layer) % 8, uint(layer) / 8 + 4) * kAirCells.xy) / (kAirCells.xy * float2(8, 8)), 0);
}
void Air(uint2 pixel) {
  const float3 cell = float3(pixel % uint2(kAirCells.xy), pixel.y / uint(kAirCells.y) * 8 + pixel.x / uint(kAirCells.x));
  // What was found there before.
  const float middle = AirDistance(cell.z + 0.5);
  const float2 center = (cell.xy + 0.5) / kAirCells.xy;
  const float4 before = mul(float4(float3((center * 2 - 1) * float2(1, -1) / projection * middle, -middle), 1), old_from_view);
  float4 old_light = 0;
  bool known = false;
  if (!fresh && before.z < -kAirNear) {
    const float2 place = before.xy / -before.z * projection * float2(1, -1) * 0.5 + 0.5;
    const float layer = clamp(log(-before.z / kAirNear) / log(kAirReach) * kAirCells.z - 0.5, 0, kAirCells.z - 1);
    if (all(place > 0) && all(place < 1)) {
      old_light = lerp(AirLayer(place, floor(layer)), AirLayer(place, min(floor(layer) + 1, kAirCells.z - 1)), frac(layer));
      known = true;
      if (uint(cell.x + cell.y + cell.z + number) & 1) {  // each second one this time
        pictures[kNewAir][pixel] = old_light;
        return;
      }
    }
  }
  const float3 random = Random(uint3(pixel + 7919, number));
  const float2 at = (cell.xy + random.xy) / kAirCells.xy;
  // Not behind what is seen there: a place inside the ground would darken the air above it.
  const float seen = Distance(int2(at * size));
  const float w = min(AirDistance(cell.z + random.z), seen > 0 ? seen * 0.98 : 1e30);
  const float3 here = float3((at * 2 - 1) * float2(1, -1) / projection * w, -w);
  float4 light = float4(Arriving(here, 0, pixel + 7919), !Blocked(here, Around(to_sun, random.yz, sun_radius)));
  light.rgb *= min(1, 4 / max(Luminance(light.rgb), 1e-4));
  light = Sound(light);
  if (known) light = lerp(Sound(old_light), light, 1.0 / 32);
  pictures[kNewAir][pixel] = light;
}
// In smoke beside something that glows single cells were bright squares, 40 pixels wide.
float4 SmoothAir(uint2 pixel) {
  const int2 cells = int2(kAirCells.xy), first = pixel / cells * cells;
  float4 sum = 0;
  float weights = 0;
  for (int y = -2; y <= 2; ++y) {
    for (int x = -2; x <= 2; ++x) {
      const int2 at = int2(pixel) + int2(x, y);
      if (any(at < first) || any(at >= first + cells)) continue;
      const float weight = exp(-0.3 * (x * x + y * y));
      sum += weight * Picture(kNewAir, at);
      weights += weight;
    }
  }
  return sum / weights;
}

// Only over pixels at about the same distance.
void SmoothSun(int2 pixel, float w) {
  float2 sum = 0;
  for (int y = -2; y <= 2; ++y) {
    for (int x = -2; x <= 2; ++x) {
      const int2 at = pixel + int2(x, y);
      if (any(at < 0) || any(at >= int2(size))) continue;
      if (abs(Distance(at) - w) < 0.02 * w) sum += float2(Picture(kSunRaw, at).x, 1);
    }
  }
  pictures[kSun][pixel] = sum.x / sum.y;
}

// Of each two by two pixels one gets its light traced, the others in the next frames.
uint2 TracedOne() { return uint2(0x6u >> (number & 3) & 1, 0xAu >> (number & 3) & 1); }
bool Traced(uint2 pixel) { return all((pixel & 1) == TracedOne()); }

// For AMD's denoiser (NativeDenoiser): the pixels whose light was traced, side by side in pictures of half the size.
uint2 HalfPixel(uint2 at) { return min(at * 2 + TracedOne(), size - 1); }
float2 Octahedron(float3 n) {
  n.xy /= abs(n.x) + abs(n.y) + abs(n.z);
  if (n.z < 0) n.xy = (1 - abs(n.yx)) * float2(n.x < 0 ? -1 : 1, n.y < 0 ? -1 : 1);
  return n.xy * 0.5 + 0.5;
}
void Halve(uint2 at) {
  const uint2 pixel = HalfPixel(at);
  const float w = Distance(pixel);
  // shortcut: the paint is not known before the picture is drawn; the same for all. apart: for NVIDIA's network, which
  // smooths the light as it is.
  pictures[kHalfPaint][at] = apart ? 1 : 0.7;
  if (w <= 0) {
    pictures[kHalfDepth][at] = apart ? 1e6 : -1e7;  // beyond linearDepthBounds
    pictures[kHalfMotion][at] = pictures[kHalfRaw][at] = 0;
    pictures[kHalfNormals][at] = float4(0.5, 0.5, 1, 0);
    return;
  }
  const float4 surface = textures[normals_slot].Load(int3(pixel, 0)), before = mul(float4(Position(pixel, w), 1), old_from_view);
  const bool moving = fmod(surface.a, 2) > 0.75;
  float3 motion = 0;
  if (!fresh && before.z < 0) {
    motion.xy = before.xy / -before.z * projection * float2(1, -1) * 0.5 + 0.5 - (pixel + 0.5 - jitter) / size;
    motion.z = before.z + w;  // shortcut: the camera's alone, also for what moves by itself
    if (moving) motion.xy = textures[motion_slot].Load(int3(pixel, 0)).xy;
  }
  pictures[kHalfDepth][at] = -w;
  pictures[kHalfMotion][at] = float4(motion, 0);
  pictures[kHalfNormals][at] = float4(Octahedron(normalize(mul(surface.xyz + float3(0, 0, 1e-6), (float3x3)world_from_view))), 1,
                                      moving ? 1 / 3.0 : 0);
  if (apart) {  // the normal as it is, and how rough
    pictures[kHalfDepth][at] = w;
    pictures[kHalfNormals][at] = float4(normalize(mul(surface.xyz + float3(0, 0, 1e-6), (float3x3)world_from_view)), 1);
  }
  pictures[kHalfRaw][at] = Picture(kRaw, pixel);
}

// Back to the full size: from those around on the same surface. a: 0 if there are none.
float4 Enlarged(int2 pixel, float w) {
  const float3 normal = textures[normals_slot].Load(int3(pixel, 0)).xyz, here = Position(pixel, w);
  float3 sum = 0, nearest = 0;
  float weights = 0, least = 1e30;
  for (int i = 0; i < 9; ++i) {
    const int2 half_at = pixel / 2 + int2(i % 3, i / 3) - 1;
    if (any(half_at < 0) || any(half_at >= int2(size / 2))) continue;
    const int2 at = HalfPixel(half_at), away = at - pixel;
    const float there = Distance(at);
    if (there <= 0) continue;
    const float3 light = Picture(kHalfLight, half_at).rgb;
    const float off = abs(dot(normal, Position(at, there) - here)) / (0.003 * w);
    const float weight = exp(-off - dot(away, away) * 0.35) * pow(saturate(dot(normal, textures[normals_slot].Load(int3(at, 0)).xyz)), 8);
    sum += light * weight;
    weights += weight;
    if (abs(there - w) < least) {
      least = abs(there - w);
      nearest = light;
    }
  }
  return weights > 0.02 ? float4(sum / weights, 1) : float4(nearest, 0);
}

// Mixes in what was found there in the frames before. a: how many samples that is.
void Remember(int2 pixel, float w) {
  // The pixels AMD's denoiser gets are others in each frame: at thin edges its light would flicker with them.
  const float4 enlarged = mode == 14 ? Enlarged(pixel, w) : 0;
  const bool traced = mode == 14 ? enlarged.a > 0 : Traced(pixel);
  float3 light = mode == 14 ? enlarged.rgb : Picture(from, pixel).rgb;
  const float4 before = mul(float4(Position(pixel, w), 1), old_from_view);
  const bool moving = fmod(textures[normals_slot].Load(int3(pixel, 0)).a, 2) > 0.75;
  float4 sum = 0;
  float3 quick = 0;
  float weights = 0;
  const uint quick_to = kQuick + (to > old), quick_old = kQuick + (old > to);
  float2 place = 0;
  if (!fresh && before.z < 0) {
    place = (before.xy / -before.z * projection * float2(1, -1) * 0.5 + 0.5) * size + old_jitter - 0.5;
    if (moving) place = pixel - jitter + textures[motion_slot].Load(int3(pixel, 0)).xy * size + old_jitter;
    const int2 corner = int2(floor(place));
    const float2 part = place - corner;
    for (int i = 0; i < 4; ++i) {
      const int2 step = int2(i & 1, i >> 1), at = corner + step;
      if (any(at < 0) || any(at >= int2(size))) continue;
      if (abs(Picture(kOldDistance, at).x + before.z) > (moving ? 0.04 : 0.015) * w) continue;
      const float2 share = lerp(1 - part, part, step);
      const float weight = share.x * share.y;
      sum += Picture(old, at) * weight;
      quick += Picture(quick_old, at).rgb * weight;
      weights += weight;
    }
  }
  if (Broken(sum) || Broken(float4(quick, 0))) sum = weights = 0;
  light = Sound(float4(light, 0)).rgb;
  // New in the picture: what the level's cells know of the place. It counts as one sample only: cells lag behind a
  // figure that walks away.
  if (weights <= 0.01 && !cached && !moving) {
    const uint cell = CellOf(Position(pixel, w), normalize(textures[normals_slot].Load(int3(pixel, 0)).xyz + float3(0, 0, 1e-6)),
                             Random(uint3(pixel, number * 32 + 26)));
    if (CellSamples(cell) >= 32) {
      sum = float4(CellLight(cell), 1);
      quick = sum.rgb;
      weights = 1;
    }
  }
  if (!traced) {
    if (weights > 0.01) {
      pictures[to][pixel] = sum / weights;
      pictures[quick_to][pixel] = float4(quick / weights, 0);
      return;
    }
    // Nothing yet: what its neighbours found.
    float4 near = mode == 14 ? float4(light, 1) : 0;
    for (int i = 0; mode != 14 && i < 9; ++i) {
      const int2 at = pixel + int2(i % 3, i / 3) - 1;
      if (!Traced(at) || any(at < 0) || any(at >= int2(size)) || abs(Distance(at) - w) > 0.02 * w) continue;
      near += float4(Picture(from, at).rgb, 1);
    }
    light = near.rgb / max(near.a, 1);
  }
  // On thin edges, where few neighbours smooth it, a single bright ray would show. Light that stays gets through:
  // the bound rises with what is remembered.
  if (weights > 0.01 && sum.a > 4 * weights) {
    const float3 known = sum.rgb / weights;
    float bound = 4 * Brightest(known) + 0.02;
    // But never below what a ray toward the lamps brings: cut off, their light sank for seconds, and the bound with it.
    if (Brightest(light) > bound) {
      const float3 origin = Position(pixel, w), normal = textures[normals_slot].Load(int3(pixel, 0)).xyz;
      float lamps = 0;
      float4 unused;
      for (uint i = 0; i < glowing_count; ++i) lamps += LampWeight(i, origin, normal, false, unused);
      bound = max(bound, 2.5 * lamps * Brightest(known) / max(Luminance(known), 1e-4));
    }
    light *= min(1, bound / max(Brightest(light), 0.0001));
  }
  float longest = moving ? kMovingMemory : mode == 14 ? kLongestAfterNetwork : kLongestMemory;
  // Where the light is that of a figure's glowing parts, it moves with them: long remembered it would leave a trail.
  if (!moving) {
    const float lit = MovingLight(Position(pixel, w), textures[normals_slot].Load(int3(pixel, 0)).xyz);
    longest = lerp(longest, 3, saturate(lit / (lit + 0.5 * Luminance(sum.rgb / max(weights, 0.01)) + 1e-4) * 2));
  }
  const float frames = weights > 0.01 ? min(sum.a / weights + 1, longest) : 1, few = mode == 14 ? min(frames, kQuickAfterNetwork) : frames;
  float3 all_of = lerp(weights > 0.01 ? sum.rgb / weights : light, light, 1 / frames);
  quick = lerp(weights > 0.01 ? quick / weights : light, light, 1 / few);
  if (frames > few) {  // not further from what the quick memory has around there than a quarter of how that varies: with more it stayed behind and too dark
    float3 mean = quick, square = quick * quick;
    float count = 1;
    for (int i = 0; i < 9; ++i) {
      const int2 at = int2(place + 0.5) + (int2(i % 3, i / 3) - 1) * 3;
      if (i == 4 || any(at < 0) || any(at >= int2(size)) || abs(Picture(kOldDistance, at).x + before.z) > 0.05 * w) continue;
      const float3 one = Picture(quick_old, at).rgb;
      mean += one;
      square += one * one;
      ++count;
    }
    mean /= count;
    const float3 off = sqrt(max(square / count - mean * mean, 0)) * 0.25 + 0.02 * mean;
    all_of = clamp(all_of, mean - off, mean + off);
  }
  pictures[to][pixel] = Sound(float4(all_of, frames));
  pictures[quick_to][pixel] = Sound(float4(quick, 0));
}

static const float kDim = 4;
// Over the same surface, wider with each pass. After AMD's network (old is 1) only where the light is dim beside the
// sky, as in a cave: few rays find a way out of there, and the network leaves blotches. Elsewhere it would lose detail.
void Smooth(int2 pixel, float w) {
  const float3 normal = textures[normals_slot].Load(int3(pixel, 0)).xyz, here = Position(pixel, w);
  const float4 center = Picture(from, pixel);
  float3 sum = 0;
  float weights = 0;
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      const int2 at = pixel + int2(x, y) * int(apart);
      if ((!x && !y) || any(at < 0) || any(at >= int2(size))) continue;
      const float there = Distance(at);
      if (there <= 0) continue;
      const float off = abs(dot(normal, Position(at, there) - here)) / (0.003 * w * (1 + apart * 0.25));
      const float alike = saturate(dot(normal, textures[normals_slot].Load(int3(at, 0)).xyz));
      const float weight = (x && y ? 0.5 : 0.75) * exp(-off) * pow(alike, 16);
      sum += Picture(from, at).rgb * weight;
      weights += weight;
    }
  }
  // How dim: with those around, or a bright speck would stay one.
  float much = old ? saturate(kDim - kDim * Luminance(center.rgb + sum) / (1 + weights) / Luminance(sky_light)) : 1;
  // The network makes a dot of a spark, in bright rooms too: what is much brighter than all around it on its surface.
  much = max(much, saturate(2 * Brightest(center.rgb) * weights / max(Brightest(sum), 1e-4) - 3));
  pictures[to][pixel] = float4((center.rgb + much * sum) / (1 + much * weights), center.a);
}

// mode 0: trace the sun, 12: once more at the edges of shadows, 1: check, 2: smooth the sun's picture, 3: remember, 4: smooth the light, 5: keep the distances,
// 6: the average of the sky, 7: what mirrors show, 8: where what glows is, 9: the light in the air, 10: keeps it,
// 11: trace the light but the sun's, for a quarter of the pixels, 13: for AMD's denoiser, 14: from it, and remember, 15: from AMD's cache,
// 16: keeps what the cells of the world were told
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint part : SV_GroupIndex) {
  if (mode == 8) {
    FindLamp(group.x, part);
    return;
  }
  if (mode == 16) {
    KeepCell((group.y * 512 + group.x) * 64 * 64 + part * 64);
    return;
  }
  if (mode == 15) {
    Answer(id.y * ((size.x + 15) / 16 * 8) + id.x);
    return;
  }
  if (mode == 11) id.xy = id.xy * 2 + TracedOne();
  if (any(id.xy >= size)) return;
  if (mode == 13) {
    if (all(id.xy < size / 2)) Halve(id.xy);
    return;
  }
  if (mode == 6) {
    if (!any(id)) pictures[kSkyAverage][id.xy] = SkyAverage();
    return;
  }
  if (mode == 9 || mode == 10) {
    const uint2 layers = uint2(kAirCells.xy) * uint2(8, 4);
    if (any(id.xy >= layers * uint2(1, mode == 9 ? 1 : 2))) return;
    if (mode == 9) Air(id.xy);
    else pictures[kAir][id.xy] = id.y < layers.y ? SmoothAir(id.xy) : Picture(kNewAir, id.xy - uint2(0, layers.y));
    return;
  }
  const float w = Distance(id.xy);
  if (mode == 5) {
    pictures[kOldDistance][id.xy] = w;
  } else if (w <= 0) {
    if (mode < 3) pictures[kSun][id.xy] = mode != 1;
    else if (mode == 12) pictures[kSunRaw][id.xy] = 1;
    else pictures[mode == 11 ? kRaw : mode == 7 ? kNewMirror : to][id.xy] = 0;
  } else if (mode == 11) {
    TraceLight(id.xy, w);
  } else if (mode < 2) {
    Trace(id.xy, w, mode == 1, false);
  } else if (mode == 12) {
    Trace(id.xy, w, false, true);
  } else if (mode == 2) {
    SmoothSun(id.xy, w);
  } else if (mode == 7) {
    Mirror(id.xy, w);
  } else if (mode == 3 || mode == 14) {
    Remember(id.xy, w);
  } else {
    Smooth(id.xy, w);
  }
}
