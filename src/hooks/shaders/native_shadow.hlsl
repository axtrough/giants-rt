// Ray traced sun shadows of the native renderer (../native_shadows.cpp), from the depth of the
// scene: x is how much of the sun's disc the level leaves visible, y how much the moving things do.
// Apart, because the level's own shadows on itself are baked into its vertex colours. z is how much
// of the sun in those colours the moving things hide: none where the level has hidden it already.
// w is how much of the sky's light the moving things nearby leave: what darkens the ground under them.
// The level's own share of that is in its colours too.
//
// Built into native_shadow_cs.h, in this folder, with the Windows SDK's compiler:
//   dxc -T cs_6_5 -E main -O3 -Fh native_shadow_cs.h -Vn kNativeShadowShader native_shadow.hlsl

cbuffer Constants : register(b0) {
  float2 projection;   // its scale
  float2 depth_terms;  // the projection's [2][2] and [3][2]
  float3 to_sun;       // view space
  float sun_radius;    // of the disc, at distance 1
  uint2 size;
  uint mode;  // 0 trace, 1 smooth the traced picture, 2 check: do rays meet the surfaces drawn?
};

RaytracingAccelerationStructure scene : register(t0);  // view space
struct Caster {
  uint first_uv;  // bytes; three float2 for each triangle
  uint slot, sampler_index;
  float alpha_cut;
};
StructuredBuffer<Caster> casters : register(t1);  // by instance ID + geometry
ByteAddressBuffer coordinates : register(t2);
Texture2D<float> depth : register(t3);
Texture2D<float4> traced : register(t4);
RWTexture2D<float4> result : register(u0);
Texture2D textures[4096] : register(t0, space1);
SamplerState samplers[9] : register(s0);

static const float kGap = 0.25;  // of the game's units
static const float kNear = 16;  // two and a half barrels
static const uint kLevel = 1, kMoving = 2;  // the instances' masks, as in native_shadows.cpp

float Distance(int2 pixel) {  // along the view; 0: nothing drawn there
  const float d = depth[clamp(pixel, 0, int2(size) - 1)];
  return d >= 1 ? 0 : depth_terms.y / (d + depth_terms.x);
}

bool Solid(uint caster_index, uint triangle_index, float2 barycentrics) {
  const Caster caster = casters[caster_index];
  const uint at = caster.first_uv + triangle_index * 24;
  const float4 ab = asfloat(coordinates.Load4(at));
  const float2 c = asfloat(coordinates.Load2(at + 16));
  const float2 uv = ab.xy * (1 - barycentrics.x - barycentrics.y) + ab.zw * barycentrics.x + c * barycentrics.y;
  return textures[NonUniformResourceIndex(caster.slot)]
             .SampleLevel(samplers[NonUniformResourceIndex(caster.sampler_index)], uv, 0).a >= caster.alpha_cut;
}

bool Hit(float3 origin, float3 direction, uint mask, float to = 10000) {
  RayDesc ray = {origin, 0, direction, to};
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  query.TraceRayInline(scene, RAY_FLAG_NONE, mask, ray);
  while (query.Proceed()) {
    if (Solid(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
              query.CandidateTriangleBarycentrics())) {
      query.CommitNonOpaqueTriangleHit();
    }
  }
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

// Whether a moving thing is what the sun meets first on its way here. What stands in the level's shade
// casts no shadow. From the sun's side, for the nearest hit there: any hit can be another one each frame,
// and the shadow would flicker.
bool MovingFirst(float3 origin, float3 direction) {
  static const float kFar = 2000;
  RayDesc ray = {origin + direction * kFar, 0, -direction, kFar};
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(scene, RAY_FLAG_NONE, kLevel | kMoving, ray);
  while (query.Proceed()) {
    if (Solid(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
              query.CandidateTriangleBarycentrics())) {
      query.CommitNonOpaqueTriangleHit();
    }
  }
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT &&
         query.CommittedInstanceContributionToHitGroupIndex() == kMoving;
}

// Of the surface, from the nearer neighbour on each side.
float3 Normal(int2 pixel, float w) {
  float3 along[2];
  for (int i = 0; i < 2; ++i) {
    const int2 next = i ? int2(0, 1) : int2(1, 0);
    const float before = Distance(pixel - next), after = Distance(pixel + next);
    const bool forward = before <= 0 || (after > 0 && abs(after - w) < abs(before - w));
    const float other = forward ? after : before;
    const float2 here = (pixel + 0.5) / size * 2 - 1, there = here + next * (forward ? 2.0 : -2.0) / size;
    along[i] = (float3(there * float2(1, -1) / projection, -1) * other - float3(here * float2(1, -1) / projection, -1) * w) *
               (forward ? 1 : -1);
  }
  return normalize(cross(along[1], along[0]) + float3(0, 0, 1e-12));
}

float2 Check(float3 eye) {
  RayDesc ray = {float3(0, 0, 0), 0, normalize(eye), 10000};
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(scene, RAY_FLAG_NONE, kLevel | kMoving, ray);
  while (query.Proceed()) {
    if (Solid(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
              query.CandidateTriangleBarycentrics())) {
      query.CommitNonOpaqueTriangleHit();
    }
  }
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return 0;
  return float2(abs(query.CommittedRayT() - length(eye)) < 0.02 + 0.005 * length(eye), 1);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  const float w = Distance(id.xy);
  if (w <= 0) {
    result[id.xy] = float4(1, 1, 0, 1);
    return;
  }
  if (mode == 1) {
    // Only over pixels at about the same distance.
    float4 sum = 0;
    for (int y = -2; y <= 2; ++y) {
      for (int x = -2; x <= 2; ++x) {
        const int2 at = int2(id.xy) + int2(x, y);
        if (any(at < 0) || any(at >= int2(size))) continue;
        if (abs(Distance(at) - w) < 0.02 * w) sum += float4(traced[at].xyw, 1);
      }
    }
    const float2 seen = sum.xy / sum.w;
    // The colours of vertices cannot hold the sun through a gap between two planks: look for it in a
    // wider circle, and only count what fills most of that.
    const float radius = clamp(kGap * projection.y * size.y * 0.5 / w, 2, 48);
    float2 wide = float2(seen.x, 1);
    for (int i = 0; i < 24; ++i) {
      float2 to;
      sincos(i * 2.39996, to.y, to.x);
      const int2 at = int2(id.xy) + int2(round(to * sqrt((i + 0.5) / 24) * radius));
      if (any(at < 0) || any(at >= int2(size))) continue;
      if (abs(Distance(at) - w) < 0.05 * w) wide += float2(traced[at].x, 1);
    }
    result[id.xy] = float4(seen, smoothstep(0.4, 0.9, wide.x / wide.y) * (1 - seen.y), sum.z / sum.w);
    return;
  }
  const float2 ndc = ((id.xy + 0.5) / size * 2 - 1) * float2(1, -1);
  const float3 eye = float3(ndc / projection * w, -w);
  if (mode == 2) {
    result[id.xy] = float4(Check(eye), 0, 0);
    return;
  }
  // Off the surface, toward the camera.
  const float3 origin = eye - normalize(eye) * (0.02 + 0.002 * w);
  const float3 side = normalize(cross(to_sun, abs(to_sun.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
  const float3 up = cross(side, to_sun);
  // Interleaved gradient noise: neighbours look at different points of the disc.
  const float noise = frac(52.9829189 * frac(dot(float2(id.xy), float2(0.06711056, 0.00583715))));
  static const int kRays = 2;
  float2 seen = 0;
  for (int i = 0; i < kRays; ++i) {
    const float angle = (i + noise) * 2.39996, r = sqrt((i + noise) / kRays) * sun_radius;
    const float3 direction = normalize(to_sun + (side * cos(angle) + up * sin(angle)) * r);
    seen += float2(!Hit(origin, direction, kLevel), !MovingFirst(origin, direction));
  }
  const float3 normal = Normal(id.xy, w);
  const float3 across = normalize(cross(normal, abs(normal.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0)));
  const float3 along = cross(normal, across);
  static const int kSkyRays = 4;
  float sky = 0;
  for (int k = 0; k < kSkyRays; ++k) {
    // More of them the closer to the normal, as the light counts.
    const float angle = (k + noise) * 2.39996, r = sqrt((k + noise) / kSkyRays);
    const float3 direction = normalize((across * cos(angle) + along * sin(angle)) * r + normal * sqrt(1 - r * r));
    // Of different lengths: what is farther counts less, and nothing past kNear. Big things that always
    // stand there have their shade in the level's colours.
    sky += !Hit(origin, direction, kMoving, kNear * frac(noise * 7.13 + (k + 0.5) / kSkyRays));
  }
  result[id.xy] = float4(seen / kRays, 0, sky / kSkyRays);
}
