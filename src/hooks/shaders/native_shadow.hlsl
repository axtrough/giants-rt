// Ray traced sun shadows of the native renderer (../native_shadows.cpp), from the depth of the
// scene: x is how much of the sun's disc the level leaves visible, y how much the moving things do.
// Apart, because the level's own shadows on itself are baked into its vertex colours. z is how much
// of the sun in those colours the moving things hide: none where the level has hidden it already.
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

bool Blocked(float3 origin, float3 direction, uint mask) {
  RayDesc ray = {origin, 0, direction, 10000};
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
    result[id.xy] = float4(1, 1, 0, 0);
    return;
  }
  if (mode == 1) {
    // Only over pixels at about the same distance.
    float3 sum = 0;
    for (int y = -2; y <= 2; ++y) {
      for (int x = -2; x <= 2; ++x) {
        const int2 at = int2(id.xy) + int2(x, y);
        if (any(at < 0) || any(at >= int2(size))) continue;
        if (abs(Distance(at) - w) < 0.02 * w) sum += float3(traced[at].xy, 1);
      }
    }
    const float2 seen = sum.xy / sum.z;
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
    result[id.xy] = float4(seen, smoothstep(0.4, 0.9, wide.x / wide.y) * (1 - seen.y), 0);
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
    seen += float2(!Blocked(origin, direction, kLevel), !Blocked(origin, direction, kMoving));
  }
  result[id.xy] = float4(seen / kRays, 0, 0);
}
