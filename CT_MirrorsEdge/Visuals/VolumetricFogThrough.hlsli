// The Timeline's volumetric fog in front of a point, as its pass draws it (VolumetricFog.hlsl) and for the wet look
// to fog its own drawing the same way (volfog::LastDrawn gives the volume and the constants). Applied as
// colour x .a + .rgb, after the height fog's (HeightFogThrough.hlsli): the volumetric part is the nearer one.
//   summed: volfog::Drawn::Summed; linearClamp: a linear sampler, clamped
//   uv: the point on the frame (0 to 1, top left 0); distance: from the camera (m)
//   range: volfog::Drawn::Range (start m, far end m, the least let through, 2^k - 1)
//   grid: volfog::Drawn::Grid (k, slices, 1 / slices, cutoff m or 0)
float4 VolumetricFogAt(Texture3D<float4> summed, SamplerState linearClamp, float2 uv, float distance, float4 range,
  float4 grid)
{
  if (!(distance > range.x) || (grid.w > 0.0 && distance > grid.w))
    return float4(0.0, 0.0, 0.0, 1.0);
  // the slices it's through (closer together near the camera, 2^k spread)
  float f = saturate((min(distance, range.y) - range.x) / (range.y - range.x));
  float slices = log2(1.0 + f * range.w) / grid.x * grid.y;
  float4 fog = summed.SampleLevel(linearClamp, float3(uv, (slices - 0.5) * grid.z), 0.0);
  // (inside the first slice: a share of it)
  if (slices < 1.0)
    fog = float4(fog.rgb * slices, lerp(1.0, fog.a, slices));
  if (fog.a < range.z)
  {
    fog.rgb *= (1.0 - range.z) / max(1.0 - fog.a, 1e-6);
    fog.a = range.z;
  }
  return fog;
}
