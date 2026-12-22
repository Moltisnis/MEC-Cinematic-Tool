#include "VolumetricFogGame.h"
#include "../Util/Util.h"

#include <wrl/client.h>
#include <cmath>

using Microsoft::WRL::ComPtr;

// From the live tests of 2026-12-13 and the game's code (VolumetricFog_2026-12-13\README.md)
namespace
{
  const DWORD KnownTimeStamp = 0x5762E3B7;
  const __int64 SettingsRva = 0x240C2B8;                    // the WorldRenderSettings
  const __int64 OwnerVtableRva = 0x1B05030, WorldRendererVtableRva = 0x1BFAC80, SettingsVtableRva = 0x1C06AF8;
  const int OwnerOffset = 0x1E8, WorldRendererOffset = 0x30;  // GameRenderer + 0x1E8, its + 0x30
  const int WorldSettingsOffset = 0x120;                      // the world renderer's pointer to the settings
  const int VolumetricRenderingOffset = 0x4AC, VolumetricShadowmapOffset = 0x4B2, EmitterLightingOffset = 0x4B4;
  // The volumetric object (world renderer + 0x940): its resolution, view 0's cascades (corner, size), the light
  // volume's textures per colour and cascade, a texture's shader view (Dx11Texture + 0xB0, as ReplayGameDraws.cpp)
  const int VolumetricOffset = 0x940, ResolutionOffset = 0xF08;
  const int CascadeOffset = 0x40, CascadeStride = 0x40, CascadeSizeOffset = 0x10;
  const int VolumeOffsets[3] = { 0xEC0, 0xED8, 0xEF0 };
  const int TextureViewOffset = 0xB0;
  // View 0 (world renderer + 0xB00): its exposure state, there 1 / (1.2 x 2^EV) (0x1435BE3A0)
  const int ViewOffset = 0xB00, ExposureStateOffset = 0x72940, ExposureOffset = 0x468;
  // The sun's illuminance per colour: the outdoor light's state + 0x40, where the game's sun code writes it (live
  // 3.3 to 4.0 on 12-13; its unit not checked)
  const int OutdoorStateOffset = 0x85470, SunIlluminanceOffset = 0x40;
  // Frames the light volume (its object and views) must stay the same before it's used: the game makes it again
  // after a switch, maybe on another thread
  const unsigned SettleFrames = 30;

  bool g_Switched = false;
  __int64 g_SwitchedSettings = 0;   // the settings object switched (put back only in that one)
  BYTE g_Before[3] = {};
  __int64 g_Seen[10] = {};
  unsigned g_SeenFrames = 0;

  __int64 GameBase()
  {
    return (__int64)GetModuleHandleA(nullptr);
  }

  bool KnownGame()
  {
    static int known = -1;
    if (known < 0)
    {
      BYTE const* base = (BYTE const*)GameBase();
      IMAGE_NT_HEADERS const* pNt = (IMAGE_NT_HEADERS const*)(base + ((IMAGE_DOS_HEADER const*)base)->e_lfanew);
      known = pNt->FileHeader.TimeDateStamp == KnownTimeStamp ? 1 : 0;
    }
    return known == 1;
  }

  __int64 GameRendererGlobal()
  {
    static __int64 pp = util::offsets::GetOffset("OFFSET_GAMERENDERER");
    return pp;
  }

  // The world renderer and the settings, each checked by its vtable (false: none, not the known game)
  bool WorldRenderer(__int64& wr, __int64& settings)
  {
    wr = settings = 0;
    if (!KnownGame())
      return false;
    __int64 base = GameBase();
    __int64 ppGameRenderer = GameRendererGlobal();
    __try
    {
      __int64 gr = ppGameRenderer ? *(__int64 const*)ppGameRenderer : 0;
      __int64 owner = gr ? *(__int64 const*)(gr + OwnerOffset) : 0;
      if (!owner || *(__int64 const*)owner != base + OwnerVtableRva)
        return false;
      __int64 w = *(__int64 const*)(owner + WorldRendererOffset);
      if (!w || *(__int64 const*)w != base + WorldRendererVtableRva)
        return false;
      __int64 s = *(__int64 const*)(base + SettingsRva);
      if (!s || *(__int64 const*)s != base + SettingsVtableRva || *(__int64 const*)(w + WorldSettingsOffset) != s)
        return false;
      wr = w;
      settings = s;
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // The settings alone, checked by their vtable, no world renderer needed (0: none, not the known game)
  __int64 SettingsNow()
  {
    if (!KnownGame())
      return 0;
    __int64 base = GameBase();
    __try
    {
      __int64 s = *(__int64 const*)(base + SettingsRva);
      return s && *(__int64 const*)s == base + SettingsVtableRva ? s : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }

  bool Finite(float v, float most)
  {
    return std::isfinite(v) && std::fabs(v) <= most;
  }

  bool ReadExposureAndSun(__int64 wr, float& exposure, float* sun)
  {
    __try
    {
      __int64 state = *(__int64 const*)(wr + ViewOffset + ExposureStateOffset);
      if (!state)
        return false;
      exposure = *(float const*)(state + ExposureOffset);
      float const* e = (float const*)(wr + OutdoorStateOffset + SunIlluminanceOffset);
      for (int i = 0; i < 3; ++i)
        sun[i] = e[i];
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
    if (!Finite(exposure, 1e8f) || exposure <= 0.f)
      return false;
    for (int i = 0; i < 3; ++i)
      if (!Finite(sun[i], 1e8f) || sun[i] < 0.f)
        return false;
    return true;
  }

  // The light volume as it is now, each view checked as a view like ours (false: none, not on yet or being made again)
  bool ReadVolumeNow(__int64 wr, void const* viewVtable, volfog::game::Light& out, __int64& vo)
  {
    __try
    {
      vo = *(__int64 const*)(wr + VolumetricOffset);
      if (!vo)
        return false;
      out.Resolution = *(unsigned const*)(vo + ResolutionOffset);
      if (out.Resolution < 4 || out.Resolution > 512)
        return false;
      for (int c = 0; c < 3; ++c)
      {
        float const* at = (float const*)(vo + CascadeOffset + c * CascadeStride);
        float const* extent = at + CascadeSizeOffset / 4;
        for (int i = 0; i < 3; ++i)
        {
          if (!Finite(at[i], 1e7f) || !Finite(extent[i], 1e6f))
            return false;
          out.Corner[c][i] = at[i];
        }
        if (!(extent[0] > 0.01f) || std::fabs(extent[1] - extent[0]) > 1e-3f * extent[0] ||
          std::fabs(extent[2] - extent[0]) > 1e-3f * extent[0])
          return false;
        out.Size[c] = extent[0];
        for (int colour = 0; colour < 3; ++colour)
        {
          __int64 texture = *(__int64 const*)(vo + VolumeOffsets[colour] + 8 * c);
          __int64 view = texture ? *(__int64 const*)(texture + TextureViewOffset) : 0;
          if (!view || *(void* const*)view != viewVtable)
            return false;
          out.Views[c * 3 + colour] = (ID3D11ShaderResourceView*)view;
        }
      }
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // Read whole, and the same object and views for SettleFrames frames (any frame it isn't starts the count again)
  bool ReadVolume(__int64 wr, void const* viewVtable, volfog::game::Light& out)
  {
    __int64 vo = 0;
    if (!ReadVolumeNow(wr, viewVtable, out, vo))
    {
      g_SeenFrames = 0;
      return false;
    }
    bool same = g_Seen[0] == vo;
    for (int i = 0; i < 9; ++i)
      same = same && g_Seen[i + 1] == (__int64)out.Views[i];
    if (!same)
    {
      g_Seen[0] = vo;
      for (int i = 0; i < 9; ++i)
        g_Seen[i + 1] = (__int64)out.Views[i];
      g_SeenFrames = 0;
    }
    if (g_SeenFrames <= SettleFrames)
      ++g_SeenFrames;
    return g_SeenFrames > SettleFrames;
  }

  // Each a 3D view of a resolution-cubed texture; then held
  bool Hold(volfog::game::Light& out)
  {
    for (auto* view : out.Views)
    {
      D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
      view->GetDesc(&desc);
      if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE3D)
        return false;
      ComPtr<ID3D11Resource> resource;
      view->GetResource(resource.GetAddressOf());
      ComPtr<ID3D11Texture3D> texture;
      if (!resource || FAILED(resource.As(&texture)))
        return false;
      D3D11_TEXTURE3D_DESC t{};
      texture->GetDesc(&t);
      if (t.Width != out.Resolution || t.Height != out.Resolution || t.Depth != out.Resolution)
        return false;
    }
    for (auto* view : out.Views)
      view->AddRef();
    return true;
  }
}

void volfog::game::SwitchVolume(bool want)
{
  if (!want && !g_Switched)
    return;
  __int64 wr = 0, settings = 0;
  if (want ? !WorldRenderer(wr, settings) : !(settings = SettingsNow()))
    return;
  if (!want && settings != g_SwitchedSettings)
  {
    // (another object than the one switched, never written to: nothing to put back in it)
    g_Switched = false;
    g_SeenFrames = 0;
    util::log::Write("Volumetric fog: the game's settings were made again, nothing to put back");
    return;
  }
  volatile BYTE* s = (volatile BYTE*)settings;
  if (want)
  {
    if (!g_Switched || settings != g_SwitchedSettings)
    {
      g_Before[0] = s[VolumetricShadowmapOffset];
      g_Before[1] = s[VolumetricRenderingOffset];
      g_Before[2] = s[EmitterLightingOffset];
      g_Switched = true;
      g_SwitchedSettings = settings;
      g_SeenFrames = 0;
      util::log::Write("Volumetric fog: the game's light volume switched on (its shadow maps off; before: %u %u %u)",
        g_Before[0], g_Before[1], g_Before[2]);
    }
    // (shadow maps off first: the light pass reads their atlas, which only particles make, without a check)
    if (s[VolumetricShadowmapOffset] != 0)
      s[VolumetricShadowmapOffset] = 0;
    MemoryBarrier();
    if (s[VolumetricRenderingOffset] != 1)
      s[VolumetricRenderingOffset] = 1;
    if (s[EmitterLightingOffset] != 1)
      s[EmitterLightingOffset] = 1;
  }
  else
  {
    s[EmitterLightingOffset] = g_Before[2];
    s[VolumetricRenderingOffset] = g_Before[1];
    MemoryBarrier();
    s[VolumetricShadowmapOffset] = g_Before[0];
    g_Switched = false;
    g_SeenFrames = 0;
    util::log::Write("Volumetric fog: the game's light volume put back as it was");
  }
}

bool volfog::game::Read(Light& out, void const* viewVtable)
{
  out = Light{};
  __int64 wr, settings;
  if (!WorldRenderer(wr, settings) || !ReadExposureAndSun(wr, out.Exposure, out.Sun))
  {
    g_SeenFrames = 0;
    return false;
  }
  out.Volume = viewVtable && ReadVolume(wr, viewVtable, out) && Hold(out);
  if (!out.Volume)
    for (auto& view : out.Views)
      view = nullptr;
  return true;
}
