#pragma once
#include <d3d11.h>

// What the volumetric fog (VolumetricFog.cpp) reads from and switches in the game, on its own (the offline test puts
// its own in). Render thread only.
namespace volfog
{
  namespace game
  {
    // The game's light volume on (VolumetricShadowmapEnable off first, then VolumetricRenderingEnable and
    // EmitterVolumetricLightingEnable on), or back as the game had them (in the other order; needs only the settings)
    void SwitchVolume(bool want);

    struct Light
    {
      float Exposure;                        // view 0's, 1 / (1.2 x 2^EV)
      float Sun[3];                          // the sun's illuminance per colour
      bool Volume;                           // the light volume's there (Views held, released by the caller)
      unsigned Resolution;                   // its cells per side
      float Corner[3][3], Size[3];           // per cascade, finest first (m)
      ID3D11ShaderResourceView* Views[9];    // R, G, B per cascade
    };
    // The game's light now (false: not the known game, nothing loaded); views must have viewVtable (a 3D view's)
    bool Read(Light& out, void const* viewVtable);
  }
}
