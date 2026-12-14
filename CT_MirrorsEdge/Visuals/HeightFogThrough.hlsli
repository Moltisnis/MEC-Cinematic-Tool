// Unreal's exponential height fog along a ray from the camera, shared by the Timeline's fog pass (HeightFog.hlsl)
// and the wet look (WetLook.hlsl's TimelineFogAt, TimelineFogged). The fog in the pass's terms: fog1 (x density
// per m, y falloff per m, z height, w the least let through), fog2 (the second fog's x, y, z; w the start distance),
// color (rgb its inscattering color, w the cutoff distance, 0 none), sun (xyz toward it, w its exponent, 0 none),
// sunColor (rgb, w its start distance); distances and heights in m

// One fog's density summed along a ray, per metre of it: its density at the ray's start times the mean of
// 2^-(falloff x rise) over the ray (its rise: the height it gains); clamped so nothing overflows
float HeightFogPerMetre(float3 fog, float startHeight, float rise)
{
  float power = clamp(fog.y * (startHeight - fog.z), -126.0, 126.0);
  float atStart = fog.x * exp2(-power);
  float f = max(fog.y * rise, -127.0);
  float mean = abs(f) > 0.01 ? (1.0 - exp2(-f)) / f : 0.693147181 - 0.240226507 * f;
  return min(atStart * mean, 1e30);
}

// The fog along the ray to a point (rel: from the camera, world axes): false where none of it is fogged (not past
// the start, past the cutoff)
bool HeightFogRay(float3 rel, float cameraHeight, float4 fog1, float4 fog2, float cutoff, out float distance,
  out float perMetre, out float rayLength)
{
  distance = length(rel);
  perMetre = 0.0;
  rayLength = 0.0;
  float start = fog2.w;
  if (!(distance > start) || distance <= 0.0 || (cutoff > 0.0 && distance > cutoff))
    return false;
  float startShare = start / distance;
  float startHeight = cameraHeight + rel.y * startShare;
  float rise = rel.y * (1.0 - startShare);
  rayLength = min(distance - start, 1e7);
  perMetre = HeightFogPerMetre(fog1.xyz, startHeight, rise) + HeightFogPerMetre(fog2.xyz, startHeight, rise);
  return true;
}

// How much of a point the fog lets through, 1 none fogged
float HeightFogThroughAt(float3 rel, float cameraHeight, float4 fog1, float4 fog2, float cutoff)
{
  float distance, perMetre, rayLength;
  if (!HeightFogRay(rel, cameraHeight, fog1, fog2, cutoff, distance, perMetre, rayLength))
    return 1.0;
  return max(saturate(exp2(-perMetre * rayLength)), fog1.w);
}

// The fog at a point as the pass draws it: what's seen there x the returned through, + light
float HeightFogAt(float3 rel, float cameraHeight, float4 fog1, float4 fog2, float4 color, float4 sun, float4 sunColor,
  out float3 light)
{
  light = 0.0;
  float distance, perMetre, rayLength;
  if (!HeightFogRay(rel, cameraHeight, fog1, fog2, color.w, distance, perMetre, rayLength))
    return 1.0;
  float through = max(saturate(exp2(-perMetre * rayLength)), fog1.w);
  light = color.rgb * (1.0 - through);
  if (sun.w > 0.0)
  {
    float facing = saturate(dot(rel / distance, sun.xyz));
    float sunThrough = saturate(exp2(-perMetre * max(rayLength - sunColor.w, 0.0)));
    light += sunColor.rgb * pow(facing, sun.w) * (1.0 - sunThrough);
  }
  return through;
}
