// The Timeline's volumetric fog (Unreal's Volumetric Fog on its exponential height fog), drawn by the tools at Present
// over the height fog (see VolumetricFog.cpp). Compiled with the Windows SDK's fxc:
//   fxc /nologo /O3 /T cs_5_0 /E CsLight /Vn g_VolumetricFogLightCs /Fh VolumetricFogLightCs.h VolumetricFog.hlsl
//   fxc /nologo /O3 /T cs_5_0 /E CsIntegrate /Vn g_VolumetricFogIntegrateCs /Fh VolumetricFogIntegrateCs.h VolumetricFog.hlsl
//   fxc /nologo /O3 /T vs_5_0 /E VsMain /Vn g_VolumetricFogVs /Fh VolumetricFogVs.h VolumetricFog.hlsl
//   fxc /nologo /O3 /T ps_5_0 /E PsMain /Vn g_VolumetricFogPs /Fh VolumetricFogPs.h VolumetricFog.hlsl
//
// A grid of cells over the screen and along each cell's ray, from the fog's start to its View distance (slices closer
// together near the camera). Each cell: the height fog's density there (x Extinction Scale) and the light it sends
// toward the camera (Henyey-Greenstein, Scattering Distribution): the Inscattering color as its ambient, the game's
// sun (no shadows) and the game's lamps (its own light volume: per colour L1 spherical harmonics). Summed front to
// back per ray (2^-density as the height fog), and each pixel takes what's in front of it.

#include "VolumetricFogThrough.hlsli"

cbuffer VolumetricFogParams : register(b0)
{
  float4 g_RayMiddle;       // xyz: the world offset per metre of view depth at the screen's middle
  float4 g_RayX;            // xyz: its change per NDC x
  float4 g_RayY;            // xyz: per NDC y
  float4 g_Camera;          // xyz: the camera (world, m); w: the slices' spread k
  float4 g_Grid;            // xyz: the grid's size; w: 1 / its slices
  float4 g_Range;           // x: start (m); y: the far end (m); z: the least let through; w: 2^k - 1
  float4 g_Fog1;            // x: density per m (x Extinction Scale), y: falloff per m, z: height (m); w: cutoff (m, 0 none)
  float4 g_Fog2;            // the second fog's
  float4 g_Ambient;         // rgb: the Inscattering color; w: Scattering Distribution
  float4 g_Albedo;          // rgb: Albedo; w: the lamps' scale (0: none)
  float4 g_Emissive;        // rgb: Emissive per m
  float4 g_Sun;             // xyz: toward the sun; w: 1 lit by it
  float4 g_SunLight;        // rgb: the sun's light, its scale in
  float4 g_CascadeMin[3];   // the game's light volume per cascade: xyz its corner (m); w: 1 / its size (m)
  float4 g_Lamps;           // x: cascades given; y: their resolution; z: texels faded at their edges
  float4 g_Depth;           // x, y: the depth copy's size over the frame's; z: 1 reversed; w: the sky's depth
  float4 g_Projection;      // the game's projection's [2][2], [2][3], [3][2], [3][3]
  float4 g_Screen;          // x, y: 1 / the frame's size; w: the sky's view depth (m)
};

SamplerState g_Linear : register(s0);

// The light pass: the game's light volume (R, G, B per cascade, finest first) in, the cells' light and density out
Texture3D<float4> g_GameVolume[9] : register(t0);
RWTexture3D<float4> g_CellsOut : register(u0);
// The summing pass
Texture3D<float4> g_Cells : register(t0);
RWTexture3D<float4> g_SummedOut : register(u0);
// The drawing pass
Texture2D<float> g_SceneDepth : register(t0);
Texture3D<float4> g_Summed : register(t1);

static const float Pi = 3.14159265;

// Distance (m) at a share u of the way through the slices
float SliceDistance(float u)
{
  return g_Range.x + (g_Range.y - g_Range.x) * (exp2(g_Camera.w * u) - 1.0) / g_Range.w;
}

// One fog's density per m at a height (as HeightFogThrough.hlsli's)
float DensityAt(float3 fog, float height)
{
  return fog.x * exp2(-clamp(fog.y * (height - fog.z), -126.0, 126.0));
}

// Henyey-Greenstein, over the whole sphere 1; mu: the cosine between the ray and the way to the light
float PhaseHg(float g, float mu)
{
  float g2 = g * g;
  float d = max(1.0 + g2 - 2.0 * g * mu, 1e-4);
  return (1.0 - g2) / (4.0 * Pi * d * sqrt(d));
}

// The light a lamp volume texel (one colour's L1 harmonics of the light coming from each direction, / pi, as the
// game's VolumetricLightVoxelCS stores them) scatters along the ray dir: its first two bands, the second x g
float ScatteredFromSh(float4 sh, float3 dir, float g)
{
  float band1 = -sh.y * dir.y + sh.z * dir.z - sh.w * dir.x;
  return max(0.0, Pi * (0.282095 * sh.x + g * 0.488603 * band1));
}

// The game's lamps' light scattered toward the camera at a point (the finest cascade that holds it, faded into the
// next at its edges; none past the coarsest)
float3 LampsAt(float3 position, float3 dir, float g)
{
  float3 light = 0.0;
  float taken = 0.0;
  [unroll]
  for (int c = 0; c < 3; ++c)
  {
    [branch]
    if (c < g_Lamps.x && taken < 1.0)
    {
      float3 uvw = (position - g_CascadeMin[c].xyz) * g_CascadeMin[c].w;
      float3 fromEdge = min(uvw, 1.0 - uvw) * g_Lamps.y;
      float inside = saturate((min(min(fromEdge.x, fromEdge.y), fromEdge.z) - 0.5) / g_Lamps.z);
      [branch]
      if (inside > 0.0)
      {
        float3 here = float3(
          ScatteredFromSh(g_GameVolume[c * 3].SampleLevel(g_Linear, uvw, 0.0), dir, g),
          ScatteredFromSh(g_GameVolume[c * 3 + 1].SampleLevel(g_Linear, uvw, 0.0), dir, g),
          ScatteredFromSh(g_GameVolume[c * 3 + 2].SampleLevel(g_Linear, uvw, 0.0), dir, g));
        float share = (1.0 - taken) * inside;
        light += share * here;
        taken += share;
      }
    }
  }
  return light * g_Albedo.w;
}

// The game's light (exposure applied) as the frame shows it: a soft tonemap, then gamma
float3 OnScreen(float3 light)
{
  return pow(saturate(1.0 - exp(-max(light, 0.0))), 1.0 / 2.2);
}

[numthreads(4, 4, 4)]
void CsLight(uint3 id : SV_DispatchThreadID)
{
  if (any(id >= (uint3)g_Grid.xyz))
    return;
  float2 ndc = float2((id.x + 0.5) * 2.0 / g_Grid.x - 1.0, 1.0 - (id.y + 0.5) * 2.0 / g_Grid.y);
  float3 dir = normalize(g_RayMiddle.xyz + ndc.x * g_RayX.xyz + ndc.y * g_RayY.xyz);
  float3 position = g_Camera.xyz + dir * SliceDistance((id.z + 0.5) * g_Grid.w);
  float density = min(DensityAt(g_Fog1.xyz, position.y) + DensityAt(g_Fog2.xyz, position.y), 1e30);
  float g = g_Ambient.w;
  float3 light = 0.0;
  if (g_Sun.w > 0.5)
    light += g_SunLight.rgb * PhaseHg(g, dot(dir, g_Sun.xyz));
  if (g_Albedo.w > 0.0 && g_Lamps.x > 0.5)
    light += LampsAt(position, dir, g);
  g_CellsOut[id] = float4(g_Albedo.rgb * (g_Ambient.rgb + OnScreen(light)), density);
}

// Front to back along each ray: per slice what it lets through, 2^-(density x length), and what it adds, its light x
// (1 - that) + Emissive x its length through the fog; kept per slice as (added so far, let through so far)
[numthreads(8, 8, 1)]
void CsIntegrate(uint3 id : SV_DispatchThreadID)
{
  if (any(id.xy >= (uint2)g_Grid.xy))
    return;
  float3 added = 0.0;
  float through = 1.0;
  float near = g_Range.x;
  uint slices = (uint)g_Grid.z;
  for (uint z = 0; z < slices; ++z)
  {
    float far = SliceDistance((z + 1) * g_Grid.w);
    float4 cell = g_Cells[uint3(id.xy, z)];
    float length = far - near;
    float sliceThrough = exp2(-cell.w * length);
    float inFog = cell.w > 1e-7 ? (1.0 - sliceThrough) / (cell.w * 0.693147181) : length;
    added += through * (cell.rgb * (1.0 - sliceThrough) + g_Emissive.rgb * inFog);
    through *= sliceThrough;
    g_SummedOut[uint3(id.xy, z)] = float4(added, through);
    near = far;
  }
}

struct VsOut
{
  float4 Position : SV_POSITION;
  float3 Ray : TEXCOORD0;
};

// One triangle over the screen
VsOut VsMain(uint id : SV_VertexID)
{
  float2 ndc = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);
  VsOut o;
  o.Position = float4(ndc, 0.0, 1.0);
  o.Ray = g_RayMiddle.xyz + ndc.x * g_RayX.xyz + ndc.y * g_RayY.xyz;
  return o;
}

bool IsSky(float depth)
{
  return g_Depth.z > 0.5 ? depth <= g_Depth.w : depth >= g_Depth.w;
}

// A depth's view depth (as HeightFog.hlsl's)
float ViewDepth(float depth)
{
  float below = g_Projection.x - depth * g_Projection.y;
  float above = g_Projection.z - depth * g_Projection.w;
  float viewDepth = abs(below) > 1e-12 ? above / below : 1e30;
  return viewDepth > 0.0 ? viewDepth : 1e30;
}

// Blended as frame x what's let through (alpha) + what the fog adds
float4 PsMain(VsOut i) : SV_TARGET
{
  int2 texel = int2(i.Position.xy * g_Depth.xy);
  float depth = g_SceneDepth.Load(int3(texel, 0));
  float viewDepth = IsSky(depth) ? g_Screen.w : min(ViewDepth(depth), g_Screen.w);
  return VolumetricFogAt(g_Summed, g_Linear, i.Position.xy * g_Screen.xy, length(i.Ray * viewDepth), g_Range,
    float4(g_Camera.w, g_Grid.z, g_Grid.w, g_Fog1.w));
}
