#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

// The Timeline's lights: lights of its own, each a row of keys over its time (the light manager's fixed lights), and
// its exponential height fog (Fog: one at most, drawn by the tools' pass, HeightFog.h; its volumetric part
// VolumetricFog.h)
namespace tl_lights
{
  enum Type { Sphere = 0, Spot = 1, Fog = 2 };

  const int MaxLights = 64;
  const int MaxKeys = 1000;                    // a light's
  const float MaxTime = 1000000.f;             // s
  const float MinKeyGap = 0.01f;               // s between a light's keys
  const int MinKelvin = 1000, MaxKelvin = 10000;
  const float MaxColor = 100.f;
  const float MaxLumens = 100000000.f;
  const float MinRadius = 0.05f, MaxRadius = 1000.f;
  const float MaxSize = 10.f;
  const float MinCone = 1.f, MaxCone = 179.f;
  const float MaxShadow = 100.f;
  const float MaxPlace = 1000000.f;            // m from the world's origin
  // The fog's (Unreal's numbers: density and falloff as its settings show them)
  const float MaxFogDensity = 10.f;
  const float MinFogFalloff = 0.001f, MaxFogFalloff = 10.f;
  const float MaxFogDistance = 1000000.f;      // m: a start, a cutoff
  const float MinSunExponent = 1.f, MaxSunExponent = 100.f;
  // Its volumetric fog's (Unreal's ranges)
  const float MaxVolDistribution = 0.9f;
  const float MaxVolExtinction = 1000.f, MaxVolEmissive = 1000.f, MaxVolScattering = 100.f;
  const float MinVolViewDistance = 1.f;

  // A light's settings at a key, or between two
  struct State
  {
    float Place[3] = { 0.f, 0.f, 0.f };
    float Aim[3] = { 0.f, 0.f, -1.f };         // where a spot shines (unit length; a sphere keeps it)
    int Kelvin = 2700;                         // its colour from this temperature; 0: Color
    float Color[3] = { 1.f, 1.f, 1.f };
    float Lumens = 800.f;
    float Radius = 6.f;                        // m: how far it reaches
    float Size = 0.f;                          // m: its sphere's or disc's radius
    float Cone = 60.f;                         // spot: the whole cone, degrees
    float Soft = 0.5f;                         // spot: how much of the cone fades out, 0 - 1
    float Shadow = 1.f;                        // shadow strength (the game's ShadowDimmer)
    bool On = true;
    bool Shadows = false;
    bool Shape = false;                        // its shape drawn (emissive)
    // The fog's (Unreal's exponential height fog settings and defaults; heights and distances in m)
    float FogDensity = 0.02f;
    float FogFalloff = 0.2f;
    float FogHeight = 0.f;                     // world height where the density is FogDensity
    float FogColor[3] = { 0.699f, 0.82f, 1.f };    // inscattering color, as seen (Unreal's 0.447 0.638 1 sRGB-encoded)
    float FogOpacity = 1.f;                    // max opacity
    float FogStart = 0.f;
    float FogCutoff = 0.f;                     // past this distance from the camera no fog (0: none)
    float Fog2Density = 0.f;                   // a second fog, its height FogHeight + Fog2Height
    float Fog2Falloff = 0.2f;
    float Fog2Height = 0.f;
    float SunExponent = 4.f;                   // directional inscattering: the glow round the game's sun
    float SunStart = 100.f;
    float SunColor[3] = { 0.537f, 0.537f, 0.389f };   // (Unreal's 0.25 0.25 0.125 sRGB-encoded)
    // Its volumetric fog near the camera (Unreal's Volumetric Fog settings and defaults; volfog::Settings)
    bool Volumetric = false;
    float VolDistribution = 0.2f;              // scattering distribution: above 0 brighter toward a light
    float VolAlbedo[3] = { 1.f, 1.f, 1.f };
    float VolEmissive[3] = { 0.f, 0.f, 0.f };  // the light it gives off itself, per m
    float VolExtinction = 1.f;                 // extinction scale
    float VolViewDistance = 60.f;              // m: volumetric to here, the height fog on from it
    float VolAmbient = 1.f;                    // scattering of the inscattering color, the sun's, the game's lamps'
    float VolSun = 1.f;
    float VolLamp = 1.f;
  };

  struct Key
  {
    float Time = 0.f;
    bool Ease = true;                          // eased to the next key (slow at both), else at an even pace
    State S;
  };

  struct Light
  {
    int Uid = 0;                               // the Timeline's id for it (not saved)
    int Type = Sphere;
    bool On = true;                            // its row's tick
    std::vector<Key> Keys;                     // in time order, MinKeyGap apart, one at least
  };

  inline bool SameFloats(float const* a, float const* b, int n) { return std::memcmp(a, b, sizeof(float) * n) == 0; }

  inline bool SameState(State const& a, State const& b)
  {
    return SameFloats(a.Place, b.Place, 3) && SameFloats(a.Aim, b.Aim, 3) && a.Kelvin == b.Kelvin &&
      SameFloats(a.Color, b.Color, 3) && SameFloats(&a.Lumens, &b.Lumens, 1) && SameFloats(&a.Radius, &b.Radius, 1) &&
      SameFloats(&a.Size, &b.Size, 1) && SameFloats(&a.Cone, &b.Cone, 1) && SameFloats(&a.Soft, &b.Soft, 1) &&
      SameFloats(&a.Shadow, &b.Shadow, 1) && a.On == b.On && a.Shadows == b.Shadows && a.Shape == b.Shape &&
      SameFloats(&a.FogDensity, &b.FogDensity, 1) && SameFloats(&a.FogFalloff, &b.FogFalloff, 1) &&
      SameFloats(&a.FogHeight, &b.FogHeight, 1) && SameFloats(a.FogColor, b.FogColor, 3) &&
      SameFloats(&a.FogOpacity, &b.FogOpacity, 1) && SameFloats(&a.FogStart, &b.FogStart, 1) &&
      SameFloats(&a.FogCutoff, &b.FogCutoff, 1) && SameFloats(&a.Fog2Density, &b.Fog2Density, 1) &&
      SameFloats(&a.Fog2Falloff, &b.Fog2Falloff, 1) && SameFloats(&a.Fog2Height, &b.Fog2Height, 1) &&
      SameFloats(&a.SunExponent, &b.SunExponent, 1) && SameFloats(&a.SunStart, &b.SunStart, 1) &&
      SameFloats(a.SunColor, b.SunColor, 3) && a.Volumetric == b.Volumetric &&
      SameFloats(&a.VolDistribution, &b.VolDistribution, 1) && SameFloats(a.VolAlbedo, b.VolAlbedo, 3) &&
      SameFloats(a.VolEmissive, b.VolEmissive, 3) && SameFloats(&a.VolExtinction, &b.VolExtinction, 1) &&
      SameFloats(&a.VolViewDistance, &b.VolViewDistance, 1) && SameFloats(&a.VolAmbient, &b.VolAmbient, 1) &&
      SameFloats(&a.VolSun, &b.VolSun, 1) && SameFloats(&a.VolLamp, &b.VolLamp, 1);
  }

  inline bool SameKeys(std::vector<Key> const& a, std::vector<Key> const& b)
  {
    if (a.size() != b.size())
      return false;
    for (size_t k = 0; k < a.size(); ++k)
      if (!SameFloats(&a[k].Time, &b[k].Time, 1) || a[k].Ease != b[k].Ease || !SameState(a[k].S, b[k].S))
        return false;
    return true;
  }

  // The same lights (withUid false: as a file has them, without the Timeline's ids)
  inline bool SameLights(std::vector<Light> const& a, std::vector<Light> const& b, bool withUid = true)
  {
    if (a.size() != b.size())
      return false;
    for (size_t i = 0; i < a.size(); ++i)
      if ((withUid && a[i].Uid != b[i].Uid) || a[i].Type != b[i].Type || a[i].On != b[i].On ||
        !SameKeys(a[i].Keys, b[i].Keys))
        return false;
    return true;
  }

  // A value put in its range (not a number: fallback; -0 as +0), counted when changed
  inline void Fix(float& v, float lo, float hi, float fallback, int& fixes)
  {
    float was = v;
    if (!std::isfinite(v))
      v = fallback;
    else if (v < lo)
      v = lo;
    else if (v > hi)
      v = hi;
    if (v == 0.f)
      v = 0.f;
    if (std::memcmp(&was, &v, sizeof(float)) != 0)
      ++fixes;
  }

  // A key's settings in their ranges; the aim made unit length when it's off by more than rounding
  inline int SanitizeState(State& s)
  {
    int fixes = 0;
    for (int i = 0; i < 3; ++i)
      Fix(s.Place[i], -MaxPlace, MaxPlace, 0.f, fixes);
    for (int i = 0; i < 3; ++i)
      Fix(s.Aim[i], -1.f, 1.f, 0.f, fixes);
    double length = std::sqrt((double)s.Aim[0] * s.Aim[0] + (double)s.Aim[1] * s.Aim[1] + (double)s.Aim[2] * s.Aim[2]);
    if (!(length > 1e-3))
    {
      s.Aim[0] = 0.f;
      s.Aim[1] = 0.f;
      s.Aim[2] = -1.f;
      ++fixes;
    }
    else if (std::fabs(length - 1.0) > 1e-4)
    {
      for (int i = 0; i < 3; ++i)
        s.Aim[i] = (float)(s.Aim[i] / length);
      ++fixes;
    }
    if (s.Kelvin != 0 && (s.Kelvin < MinKelvin || s.Kelvin > MaxKelvin))
    {
      s.Kelvin = s.Kelvin < MinKelvin ? MinKelvin : MaxKelvin;
      ++fixes;
    }
    for (int i = 0; i < 3; ++i)
      Fix(s.Color[i], 0.f, MaxColor, 1.f, fixes);
    Fix(s.Lumens, 0.f, MaxLumens, 800.f, fixes);
    Fix(s.Radius, MinRadius, MaxRadius, 6.f, fixes);
    Fix(s.Size, 0.f, MaxSize, 0.f, fixes);
    Fix(s.Cone, MinCone, MaxCone, 60.f, fixes);
    Fix(s.Soft, 0.f, 1.f, 0.5f, fixes);
    Fix(s.Shadow, 0.f, MaxShadow, 1.f, fixes);
    Fix(s.FogDensity, 0.f, MaxFogDensity, 0.02f, fixes);
    Fix(s.FogFalloff, MinFogFalloff, MaxFogFalloff, 0.2f, fixes);
    Fix(s.FogHeight, -MaxPlace, MaxPlace, 0.f, fixes);
    Fix(s.FogOpacity, 0.f, 1.f, 1.f, fixes);
    Fix(s.FogStart, 0.f, MaxFogDistance, 0.f, fixes);
    Fix(s.FogCutoff, 0.f, MaxFogDistance, 0.f, fixes);
    Fix(s.Fog2Density, 0.f, MaxFogDensity, 0.f, fixes);
    Fix(s.Fog2Falloff, MinFogFalloff, MaxFogFalloff, 0.2f, fixes);
    Fix(s.Fog2Height, -MaxPlace, MaxPlace, 0.f, fixes);
    Fix(s.SunExponent, MinSunExponent, MaxSunExponent, 4.f, fixes);
    Fix(s.SunStart, 0.f, MaxFogDistance, 100.f, fixes);
    for (int i = 0; i < 3; ++i)
    {
      Fix(s.FogColor[i], 0.f, MaxColor, 1.f, fixes);
      Fix(s.SunColor[i], 0.f, MaxColor, 0.f, fixes);
      Fix(s.VolAlbedo[i], 0.f, 1.f, 1.f, fixes);
      Fix(s.VolEmissive[i], 0.f, MaxVolEmissive, 0.f, fixes);
    }
    Fix(s.VolDistribution, -MaxVolDistribution, MaxVolDistribution, 0.2f, fixes);
    Fix(s.VolExtinction, 0.f, MaxVolExtinction, 1.f, fixes);
    Fix(s.VolViewDistance, MinVolViewDistance, MaxFogDistance, 60.f, fixes);
    Fix(s.VolAmbient, 0.f, MaxVolScattering, 1.f, fixes);
    Fix(s.VolSun, 0.f, MaxVolScattering, 1.f, fixes);
    Fix(s.VolLamp, 0.f, MaxVolScattering, 1.f, fixes);
    return fixes;
  }

  // A light's keys in time order (at most MaxKeys), a key nearer than MinKeyGap to the one before dropped
  inline int SanitizeLight(Light& l)
  {
    int fixes = 0;
    if (l.Type != Sphere && l.Type != Spot && l.Type != Fog)
    {
      l.Type = Sphere;
      ++fixes;
    }
    if ((int)l.Keys.size() > MaxKeys)
    {
      fixes += (int)l.Keys.size() - MaxKeys;
      l.Keys.resize((size_t)MaxKeys);
    }
    for (Key& k : l.Keys)
    {
      Fix(k.Time, 0.f, MaxTime, 0.f, fixes);
      fixes += SanitizeState(k.S);
    }
    auto byTime = [](Key const& a, Key const& b) { return a.Time < b.Time; };
    if (!std::is_sorted(l.Keys.begin(), l.Keys.end(), byTime))
    {
      std::stable_sort(l.Keys.begin(), l.Keys.end(), byTime);
      ++fixes;
    }
    std::vector<Key> kept;
    for (Key const& k : l.Keys)
    {
      if (!kept.empty() && k.Time - kept.back().Time < MinKeyGap)
      {
        ++fixes;
        continue;
      }
      kept.push_back(k);
    }
    l.Keys.swap(kept);
    return fixes;
  }

  // The lights the same way (one with no key dropped, a fog after the first too, then at most MaxLights)
  inline int SanitizeLights(std::vector<Light>& lights)
  {
    int fixes = 0;
    bool fog = false;
    std::vector<Light> kept;
    for (Light l : lights)
    {
      fixes += SanitizeLight(l);
      if (l.Keys.empty() || (l.Type == Fog && fog))
      {
        ++fixes;
        continue;
      }
      fog |= l.Type == Fog;
      kept.push_back(l);
    }
    if ((int)kept.size() > MaxLights)
    {
      fixes += (int)kept.size() - MaxLights;
      kept.resize((size_t)MaxLights);
    }
    lights.swap(kept);
    return fixes;
  }

  // An aim from a turn and a tilt (degrees; 0 and 0: along the world's -z, as an unturned camera looks), and back
  inline void AimOf(float turn, float tilt, float aim[3])
  {
    double y = (double)turn * 3.14159265358979323846 / 180.0, p = (double)tilt * 3.14159265358979323846 / 180.0;
    aim[0] = (float)(-std::sin(y) * std::cos(p));
    aim[1] = (float)std::sin(p);
    aim[2] = (float)(-std::cos(y) * std::cos(p));
  }

  // A turn brought into -180 - 180 (-180 itself as 180; not a number: 0)
  inline float WrapTurn(float turn)
  {
    if (!std::isfinite(turn))
      return 0.f;
    double t = std::fmod((double)turn, 360.0);
    if (t > 180.0)
      t -= 360.0;
    else if (t <= -180.0)
      t += 360.0;
    return (float)t;
  }

  // (the turn in -180 - 180, -180 itself as 180)
  inline void TurnTiltOf(float const aim[3], float& turn, float& tilt)
  {
    double x = aim[0], y = aim[1], z = aim[2];
    tilt = (float)(std::atan2(y, std::sqrt(x * x + z * z)) * 180.0 / 3.14159265358979323846);
    turn = (float)(std::atan2(-(double)aim[0], -(double)aim[2]) * 180.0 / 3.14159265358979323846);
    if (turn <= -180.f)
      turn += 360.f;
  }

  // Within this of straight up or down an aim has no turn of its own (cos of the tilt)
  const double PoleCos = 1e-4;

  // A light's settings at a time: its first key's before it, its last's after it; between two, each value from the
  // earlier key's to the later's (eased when the earlier eases), the switches as the earlier's. The aim turns and tilts
  // (the turn the shorter way round). A temperature and a colour mix as colours (kelvinColor: a temperature's colour;
  // null: the key's Color)
  inline State StateAt(Light const& l, double t, void (*kelvinColor)(int kelvin, float color[3]))
  {
    if (l.Keys.empty())
      return State();
    if (!(t > (double)l.Keys.front().Time))
      return l.Keys.front().S;
    if (t >= (double)l.Keys.back().Time)
      return l.Keys.back().S;
    auto next = std::upper_bound(l.Keys.begin(), l.Keys.end(), t, [](double time, Key const& k)
      { return time < (double)k.Time; });
    Key const& b = *next;
    Key const& a = *(next - 1);
    double f = (t - (double)a.Time) / ((double)b.Time - (double)a.Time);
    f = f < 0.0 ? 0.0 : (f > 1.0 ? 1.0 : f);
    if (a.Ease)
      f = f * f * (3.0 - 2.0 * f);
    auto mix = [f](float x, float y) { return (float)((double)x + ((double)y - (double)x) * f); };
    State s = a.S;
    for (int i = 0; i < 3; ++i)
      s.Place[i] = mix(a.S.Place[i], b.S.Place[i]);
    if (!SameFloats(a.S.Aim, b.S.Aim, 3))
    {
      float turnA, tiltA, turnB, tiltB;
      TurnTiltOf(a.S.Aim, turnA, tiltA);
      TurnTiltOf(b.S.Aim, turnB, tiltB);
      // (straight up or down: the other key's turn, so it tilts straight over)
      bool poleA = std::cos((double)tiltA * 3.14159265358979323846 / 180.0) < PoleCos;
      bool poleB = std::cos((double)tiltB * 3.14159265358979323846 / 180.0) < PoleCos;
      if (poleA && !poleB)
        turnA = turnB;
      else if (poleB)
        turnB = turnA;
      double turn = (double)turnB - (double)turnA;
      turn -= 360.0 * std::floor((turn + 180.0) / 360.0);
      AimOf((float)((double)turnA + turn * f), mix(tiltA, tiltB), s.Aim);
    }
    if (a.S.Kelvin > 0 && b.S.Kelvin > 0)
      s.Kelvin = (int)std::lround((double)a.S.Kelvin + ((double)b.S.Kelvin - (double)a.S.Kelvin) * f);
    else
    {
      float ca[3], cb[3];
      std::memcpy(ca, a.S.Color, sizeof(ca));
      std::memcpy(cb, b.S.Color, sizeof(cb));
      if (a.S.Kelvin > 0 && kelvinColor)
        kelvinColor(a.S.Kelvin, ca);
      if (b.S.Kelvin > 0 && kelvinColor)
        kelvinColor(b.S.Kelvin, cb);
      for (int i = 0; i < 3; ++i)
        s.Color[i] = mix(ca[i], cb[i]);
      s.Kelvin = 0;
    }
    s.Lumens = mix(a.S.Lumens, b.S.Lumens);
    s.Radius = mix(a.S.Radius, b.S.Radius);
    s.Size = mix(a.S.Size, b.S.Size);
    s.Cone = mix(a.S.Cone, b.S.Cone);
    s.Soft = mix(a.S.Soft, b.S.Soft);
    s.Shadow = mix(a.S.Shadow, b.S.Shadow);
    s.FogDensity = mix(a.S.FogDensity, b.S.FogDensity);
    s.FogFalloff = mix(a.S.FogFalloff, b.S.FogFalloff);
    s.FogHeight = mix(a.S.FogHeight, b.S.FogHeight);
    s.FogOpacity = mix(a.S.FogOpacity, b.S.FogOpacity);
    s.FogStart = mix(a.S.FogStart, b.S.FogStart);
    if ((a.S.FogCutoff > 0.f) != (b.S.FogCutoff > 0.f))
    {
      // (none mixed as the farthest: no tiny cutoffs on the way)
      float c = mix(a.S.FogCutoff > 0.f ? a.S.FogCutoff : MaxFogDistance, b.S.FogCutoff > 0.f ? b.S.FogCutoff :
        MaxFogDistance);
      s.FogCutoff = c >= MaxFogDistance ? 0.f : c;
    }
    else
      s.FogCutoff = mix(a.S.FogCutoff, b.S.FogCutoff);
    s.Fog2Density = mix(a.S.Fog2Density, b.S.Fog2Density);
    s.Fog2Falloff = mix(a.S.Fog2Falloff, b.S.Fog2Falloff);
    s.Fog2Height = mix(a.S.Fog2Height, b.S.Fog2Height);
    s.SunExponent = mix(a.S.SunExponent, b.S.SunExponent);
    s.SunStart = mix(a.S.SunStart, b.S.SunStart);
    for (int i = 0; i < 3; ++i)
    {
      s.FogColor[i] = mix(a.S.FogColor[i], b.S.FogColor[i]);
      s.SunColor[i] = mix(a.S.SunColor[i], b.S.SunColor[i]);
      s.VolAlbedo[i] = mix(a.S.VolAlbedo[i], b.S.VolAlbedo[i]);
      s.VolEmissive[i] = mix(a.S.VolEmissive[i], b.S.VolEmissive[i]);
    }
    s.VolDistribution = mix(a.S.VolDistribution, b.S.VolDistribution);
    s.VolExtinction = mix(a.S.VolExtinction, b.S.VolExtinction);
    s.VolViewDistance = mix(a.S.VolViewDistance, b.S.VolViewDistance);
    s.VolAmbient = mix(a.S.VolAmbient, b.S.VolAmbient);
    s.VolSun = mix(a.S.VolSun, b.S.VolSun);
    s.VolLamp = mix(a.S.VolLamp, b.S.VolLamp);
    return s;
  }

  // Its transform as the light manager takes it: rows right, up, backward, place (a spot shines along -backward);
  // right level where it can be, straight up or down the world's x
  inline void Rows(State const& s, float rows[16])
  {
    double back[3] = { -(double)s.Aim[0], -(double)s.Aim[1], -(double)s.Aim[2] };
    double length = std::sqrt(back[0] * back[0] + back[1] * back[1] + back[2] * back[2]);
    if (!(length > 1e-6))
    {
      back[0] = 0.0;
      back[1] = 0.0;
      back[2] = 1.0;
      length = 1.0;
    }
    for (double& b : back)
      b /= length;
    // (right = up x back, with up the world's y; straight up or down: the world's x square to back)
    double right[3] = { back[2], 0.0, -back[0] };
    if (std::sqrt(right[0] * right[0] + right[2] * right[2]) < 1e-3)
    {
      right[0] = 1.0 - back[0] * back[0];
      right[1] = -back[0] * back[1];
      right[2] = -back[0] * back[2];
    }
    double rightLength = std::sqrt(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
    for (double& r : right)
      r /= rightLength;
    double up[3] = { back[1] * right[2] - back[2] * right[1], back[2] * right[0] - back[0] * right[2],
      back[0] * right[1] - back[1] * right[0] };
    for (int i = 0; i < 3; ++i)
    {
      rows[i] = (float)right[i];
      rows[4 + i] = (float)up[i];
      rows[8 + i] = (float)back[i];
      rows[12 + i] = s.Place[i];
    }
    rows[3] = rows[7] = rows[11] = 0.f;
    rows[15] = 1.f;
  }

  inline char const* TypeName(int type) { return type == Fog ? "Height fog" : type == Spot ? "Spot light" : "Sphere light"; }

  // The first fog, else -1
  inline int FogIndex(std::vector<Light> const& lights)
  {
    for (size_t i = 0; i < lights.size(); ++i)
      if (lights[i].Type == Fog)
        return (int)i;
    return -1;
  }
}
