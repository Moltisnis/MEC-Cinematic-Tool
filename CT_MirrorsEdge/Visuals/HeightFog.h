#pragma once
#include <d3d11.h>

// The Timeline's exponential height fog (TimelineLights.h's Fog), drawn by the tools over the game's finished frame at
// Present with the game's depth: under the wet look (which fades its own by it, see LastDrawn), the replay's shapes,
// the pictures in the world and the green screen (they aren't fogged); the lens distortion and the Panini projection
// bend it with the rest. Over the game's own fog, and over its HUD where one shows; what the game draws without depth
// (its own Weather rain's streaks held at the camera) is fogged as what's behind it.
namespace heightfog
{
  // Unreal's exponential height fog settings (density and falloff as its numbers; heights and distances in m)
  struct Params
  {
    float Density = 0.f, Falloff = 0.2f, Height = 0.f;
    float Color[3] = { 0.f, 0.f, 0.f };
    float MaxOpacity = 1.f;
    float Start = 0.f, Cutoff = 0.f;                       // cutoff 0: none
    float Density2 = 0.f, Falloff2 = 0.2f, Height2 = 0.f;  // the second fog, its height over Height
    float SunExponent = 4.f, SunStart = 100.f;
    float SunColor[3] = { 0.f, 0.f, 0.f };
  };
  // The camera hook, every frame: the fog now (null: none). Drawn while set again within FreshMs or within
  // FreshPresents Presents (a frame slower than FreshMs keeps it)
  void Set(Params const* params);
  const unsigned FreshMs = 250;
  const unsigned FreshPresents = 3;
  // Render thread, from the Present hook, on the game's swapchain only
  void Apply(IDXGISwapChain* pSwapChain, ID3D11Device* pDevice, ID3D11DeviceContext* pContext);
  // What the last Apply drew, in its pass's terms (HeightFogThrough.hlsli); after Apply, this frame's. For the wet
  // look, drawn over it, to fog what it draws the same way (WetLook.hlsl's TimelineFogAt, TimelineFogged). Render
  // thread; false: none drawn
  struct Drawn
  {
    float Fog1[4] = {}, Fog2[4] = {}, Color[4] = {}, Sun[4] = {}, SunColor[4] = {};
    float CameraHeight = 0.f;   // m
  };
  bool LastDrawn(Drawn& out);
}
