#pragma once
#include <d3d11.h>
#include "HeightFog.h"

// The Timeline's volumetric fog: Unreal's Volumetric Fog on the exponential height fog (HeightFog.h), drawn by the
// tools at Present right over the height fog, from the fog's start distance to its View distance (the height fog goes
// on from there: the caller gives it that as its start). Its density is the height fog's (x Extinction Scale); it's
// lit by the Inscattering color (as its ambient), the game's sun (no shadows) and the game's lamps with the Lights
// tab's (the game's own light volume: VolumetricRenderingEnable and EmitterVolumetricLightingEnable switched on while
// the lamps light it, VolumetricShadowmapEnable off first, all put back after).
namespace volfog
{
  // Unreal's volumetric fog settings (View distance in m)
  struct Settings
  {
    float Distribution = 0.2f;              // Scattering Distribution, -0.9 to 0.9 (above 0: brighter toward a light)
    float Albedo[3] = { 1.f, 1.f, 1.f };
    float Emissive[3] = { 0.f, 0.f, 0.f };  // light the fog gives off itself, per m
    float ExtinctionScale = 1.f;
    float ViewDistance = 60.f;
    float AmbientScattering = 1.f;          // the Inscattering color's share (0: lit only by the sun and lamps)
    float SunScattering = 1.f;              // the sun's Volumetric Scattering Intensity
    float LampScattering = 1.f;             // the game's lamps' (0: the game's light volume left off)
  };
  // The camera hook, every frame: the height fog and its volumetric fog (null: none); drawn while set within FreshMs,
  // the game's light volume kept on while set within SwitchHoldMs (a slow frame doesn't switch it)
  void Set(heightfog::Params const* fog, Settings const* settings);
  const unsigned FreshMs = 250, SwitchHoldMs = 3000;
  // Any thread: false while its shaders or its grid for the frame's size can't be made (the height fog keeps its start)
  bool CanDraw();
  // Render thread, from the Present hook right after heightfog::Apply, on the game's swapchain only
  void Apply(IDXGISwapChain* pSwapChain, ID3D11Device* pDevice, ID3D11DeviceContext* pContext);
  // Render thread, while Apply isn't called (MISC > Performance's paused phase): the game's settings put back now;
  // Apply switches them on again when it next draws
  void Shutdown();

  // What Apply drew this frame, for the wet look to fog its own drawing the same way (VolumetricFogThrough.hlsli)
  struct Drawn
  {
    ID3D11ShaderResourceView* Summed = nullptr;   // the fog's volume (its own: not released; good till the next Apply)
    float Range[4] = {};                          // start (m), far end (m), the least let through, 2^k - 1
    float Grid[4] = {};                           // k, slices, 1 / slices, cutoff (m, 0 none)
  };
  // Render thread, after Apply in the same frame; false when it drew nothing
  bool LastDrawn(Drawn& out);
}
