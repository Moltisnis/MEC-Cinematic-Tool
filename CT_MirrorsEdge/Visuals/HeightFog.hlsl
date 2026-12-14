// The Timeline's exponential height fog, drawn over the game's finished frame at Present (see HeightFog.cpp). Compiled
// into HeightFogVs.h and HeightFogPs.h with the Windows SDK's fxc:
//   fxc /nologo /O3 /T vs_4_0 /E VsMain /Vn g_HeightFogVs /Fh HeightFogVs.h HeightFog.hlsl
//   fxc /nologo /O3 /T ps_4_0 /E PsMain /Vn g_HeightFogPs /Fh HeightFogPs.h HeightFog.hlsl
//
// Each pixel's point from the game's depth; the fog's density 2^-(falloff x (height - fog height)) summed along the
// view to it (after the start distance), as Unreal's exponential height fog has it. Blended as
// frame x what's let through + the fog's color.

cbuffer HeightFogParams : register(b0)
{
  float4 g_RayMiddle;   // xyz: the world offset per metre of view depth at the screen's middle
  float4 g_RayX;        // xyz: its change per NDC x
  float4 g_RayY;        // xyz: per NDC y
  float4 g_Depth;       // x, y: the depth copy's size over the frame's; z: 1 reversed; w: the sky's depth
  float4 g_Projection;  // the game's projection's [2][2], [2][3], [3][2], [3][3]: a depth back to the view depth
  float4 g_Screen;      // x, y: 1 / the frame's size; z: the camera's height (m); w: the sky's view depth (m)
  float4 g_Fog1;        // x: density per m, y: falloff per m, z: height (m), w: least let through (1 - max opacity)
  float4 g_Fog2;        // the second fog's x, y, z; w: the start distance (m)
  float4 g_Color;       // rgb: the inscattering color; w: the cutoff distance (m, 0: none)
  float4 g_Sun;         // xyz: toward the sun; w: the directional inscattering exponent (0: none)
  float4 g_SunColor;    // rgb: its color; w: its start distance (m)
};

Texture2D<float> g_SceneDepth : register(t0);

#include "HeightFogThrough.hlsli"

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

// A depth's view depth (the depth is z / w of (0, 0, -view depth) through the projection; none ahead: the sky's)
float ViewDepth(float depth)
{
  float below = g_Projection.x - depth * g_Projection.y;
  float above = g_Projection.z - depth * g_Projection.w;
  float viewDepth = abs(below) > 1e-12 ? above / below : 1e30;
  return viewDepth > 0.0 ? viewDepth : 1e30;
}

float4 PsMain(VsOut i) : SV_TARGET
{
  int2 texel = int2(i.Position.xy * g_Depth.xy);
  float depth = g_SceneDepth.Load(int3(texel, 0));
  float viewDepth = IsSky(depth) ? g_Screen.w : min(ViewDepth(depth), g_Screen.w);
  float3 offset = i.Ray * viewDepth;
  float3 light;
  float through = HeightFogAt(offset, g_Screen.z, g_Fog1, g_Fog2, g_Color, g_Sun, g_SunColor, light);
  return float4(light, through);
}
