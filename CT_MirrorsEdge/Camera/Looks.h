#pragma once
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <vector>

// The Timeline's Looks row: eased, weighted sections over the VISUALS effects (keys are file words: never rename)
namespace looks
{
  enum Block { BlockState = 0, BlockRender = 1 };
  enum Ui { UiFloat = 0, UiLinked = 1, UiColor = 2 };   // UiLinked: three floats edited as one (as VISUALS does)
  enum Mode { ModeLinear = 0, ModeFar = 1 };            // ModeFar: a distance mixed as 1 / d, none infinitely far

  struct ByteHold
  {
    int Offset;               // -1: none
    unsigned char Value;
  };

  struct Effect
  {
    const char* Key;
    const char* Label;
    int Block;
    int Gate[2];              // all on: the game's own effect is on (-1: none; no gate: always on)
    ByteHold Holds[2];        // set while a section changes the effect
    bool Lens;                // drawn by the tools' lens pass: its fields aren't written, the game's own is off
    const char* Tip;
  };

  enum EffectIndex { EffColor, EffDof, EffGrain, EffVignette, EffExposure, EffChroma, EffLens, EffDistanceBlur, EffFog,
    EffMotionBlur, EffectCount };

  static const Effect Effects[EffectCount] = {
    { "color", "Color correction", BlockState, { 0x374, -1 }, { { 0x374, 1 }, { -1, 0 } }, false,
      "Brightness, contrast, saturation and hue (the hue eases through the degrees between: 350 to 10 passes 180)." },
    { "dof", "Depth of field", BlockState, { 0xAA8, -1 }, { { 0xAA8, 1 }, { 0xAA9, 0 } }, false,
      "The focus (the depth of field set up around it, as VISUALS > Depth of field's \"Set up around this focus "
      "distance\") and the blur of the Simple and Sprite methods (the method is VISUALS' or the game's). Where the "
      "game's depth of field is off, the Simple method's narrowest blur shows from the section's start." },
    { "grain", "Film grain", BlockState, { 0xB28, -1 }, { { 0xB28, 1 }, { -1, 0 } }, false,
      "The grain's strength (its color scale) and size." },
    { "vignette", "Vignette", BlockState, { 0xAE4, -1 }, { { 0xAE4, 1 }, { -1, 0 } }, false,
      "The darkened edges: opacity, color, scale and exponent." },
    { "exposure", "Exposure and bloom", BlockState, { -1, -1 }, { { -1, 0 }, { -1, 0 } }, false,
      "The tonemap's exposure compensation and bloom scale." },
    { "chroma", "Chromatic aberration", BlockState, { 0xA30, 0xA31 }, { { 0xA30, 1 }, { 0xA31, 1 } }, false,
      "The color fringes at the edges (VISUALS > Filmic effects)." },
    { "lens", "Lens distortion", BlockState, { 0xA30, 0xA33 }, { { 0xA33, 0 }, { -1, 0 } }, true,
      "The picture bent as by a lens, drawn by the tools (as VISUALS > Filmic effects' lens distortion)." },
    { "distblur", "Distance blur", BlockState, { 0xA30, 0xA36 }, { { 0xA30, 1 }, { 0xA36, 1 } }, false,
      "Far things blurred (VISUALS > Filmic effects; the game's Sprite depth of field draws it)." },
    { "fog", "Fog", BlockState, { 0x6BC, -1 }, { { 0x6BC, 1 }, { -1, 0 } }, false,
      "The fog's start, end and color. Most likely not drawn: the city's physical sky leaves this fog out (VISUALS "
      "doesn't offer it for that), so new sections don't offer it either; untick it here." },
    { "motionblur", "Motion blur", BlockRender, { 0x145, -1 }, { { 0x145, 1 }, { -1, 0 } }, false,
      "The motion blur's strength and maximum (over CAMERA's motion blur)." },
  };

  // The Filmic effects' switch (state + 0x9B0 + 0x80) and its effects' own: turned on for a section where the game had
  // it off, the effects no section changes are kept off
  const int FilmicMaster = 0xA30;
  static const int FilmicSwitches[4] = { 0xA31, 0xA33, 0xA36, 0xA37 };

  struct Field
  {
    const char* Key;
    const char* Label;
    int Effect;
    int Offset;               // in its effect's block (the lens's: the game's own gains, read for what's under it)
    int Floats;               // 1 - 3
    int Ui;
    bool HasNeutral;          // Neutral changes nothing: a section mixes from it where the game's own effect is off
    float Neutral;            // (ModeFar: infinitely far)
    float Min, Max, Speed;
    int Mode;
    float Default[3];         // a new section's value when the game's can't be read (no level)
  };

  enum FieldIndex { FldBrightness, FldContrast, FldSaturation, FldHue, FldFocus, FldSimpleBlur, FldSpriteBlur,
    FldGrainStrength, FldGrainSize, FldVigOpacity, FldVigColor, FldVigScale, FldVigExponent, FldExposure, FldBloom,
    FldChromaScale, FldChromaAspect, FldLensGain, FldLensCubic, FldDistBlurGain, FldDistBlurHalf, FldFogStart, FldFogEnd,
    FldFogColor, FldMotionBlur, FldMotionBlurMax, FieldCount };

  static const Field Fields[FieldCount] = {
    { "color.brightness", "Brightness", EffColor, 0x330, 3, UiLinked, true, 1.f, 0.f, 100.f, 0.005f, ModeLinear, { 1.f, 1.f, 1.f } },
    { "color.contrast", "Contrast", EffColor, 0x340, 3, UiLinked, true, 1.f, 0.f, 100.f, 0.005f, ModeLinear, { 1.f, 1.f, 1.f } },
    { "color.saturation", "Saturation", EffColor, 0x350, 3, UiLinked, true, 1.f, 0.f, 100.f, 0.005f, ModeLinear, { 1.f, 1.f, 1.f } },
    { "color.hue", "Hue", EffColor, 0x364, 1, UiFloat, true, 0.f, -3600.f, 3600.f, 0.5f, ModeLinear, { 0.f, 0.f, 0.f } },
    { "dof.focus", "Focus distance (m)", EffDof, 0xA54, 1, UiFloat, false, 0.f, 0.1f, 100000.f, 0.05f, ModeLinear, { 5.f, 0.f, 0.f } },
    { "dof.simpleblur", "Blur, Simple method", EffDof, 0xA64, 1, UiFloat, true, 0.f, 0.f, 1000.f, 0.01f, ModeLinear, { 5.f, 0.f, 0.f } },
    { "dof.spriteblur", "Blur, Sprite method", EffDof, 0xA98, 1, UiFloat, true, 0.f, 0.f, 1000.f, 0.01f, ModeLinear, { 3.f, 0.f, 0.f } },
    { "grain.strength", "Strength (color scale)", EffGrain, 0xB00, 3, UiFloat, true, 0.f, 0.f, 100.f, 0.005f, ModeLinear, { 0.1f, 0.1f, 0.1f } },
    { "grain.size", "Texture scale", EffGrain, 0xB14, 2, UiFloat, false, 0.f, 0.f, 1000.f, 0.01f, ModeLinear, { 1.f, 1.f, 0.f } },
    { "vignette.opacity", "Opacity", EffVignette, 0xAE0, 1, UiFloat, true, 0.f, 0.f, 10.f, 0.005f, ModeLinear, { 0.5f, 0.f, 0.f } },
    { "vignette.color", "Color", EffVignette, 0xAC0, 3, UiColor, false, 0.f, 0.f, 100.f, 0.01f, ModeLinear, { 0.f, 0.f, 0.f } },
    { "vignette.scale", "Scale", EffVignette, 0xAD4, 2, UiFloat, false, 0.f, 0.f, 100.f, 0.01f, ModeLinear, { 1.f, 1.f, 0.f } },
    { "vignette.exponent", "Exponent", EffVignette, 0xADC, 1, UiFloat, false, 0.f, 0.f, 100.f, 0.01f, ModeLinear, { 2.f, 0.f, 0.f } },
    { "exposure.ev", "Exposure compensation (EV)", EffExposure, 0x268, 1, UiFloat, false, 0.f, -50.f, 50.f, 0.01f, ModeLinear, { 0.f, 0.f, 0.f } },
    { "exposure.bloom", "Bloom scale", EffExposure, 0x1D0, 3, UiFloat, false, 0.f, 0.f, 1000.f, 0.005f, ModeLinear, { 1.f, 1.f, 1.f } },
    { "chroma.scale", "Scale (1 = none)", EffChroma, 0x9C4, 1, UiFloat, true, 1.f, 0.f, 10.f, 0.0005f, ModeLinear, { 1.005f, 0.f, 0.f } },
    { "chroma.aspect", "Aspect ratio", EffChroma, 0x9C8, 1, UiFloat, false, 0.f, 0.f, 100.f, 0.01f, ModeLinear, { 0.5f, 0.f, 0.f } },
    { "lens.gain", "Gain", EffLens, 0x9D4, 1, UiFloat, true, 0.f, -10.f, 10.f, 0.005f, ModeLinear, { 0.f, 0.f, 0.f } },
    { "lens.cubic", "Cubic gain", EffLens, 0x9D8, 1, UiFloat, true, 0.f, -10.f, 10.f, 0.005f, ModeLinear, { 0.f, 0.f, 0.f } },
    { "distblur.gain", "Gain", EffDistanceBlur, 0x9E4, 1, UiFloat, true, 0.f, 0.f, 1000.f, 0.01f, ModeLinear, { 1.f, 0.f, 0.f } },
    { "distblur.half", "Half distance (m)", EffDistanceBlur, 0x9E8, 1, UiFloat, false, 0.f, 0.01f, 1000000.f, 0.5f, ModeLinear, { 50.f, 0.f, 0.f } },
    { "fog.start", "Start (m)", EffFog, 0x678, 1, UiFloat, true, 0.f, 0.01f, 1000000.f, 0.5f, ModeFar, { 20.f, 0.f, 0.f } },
    { "fog.end", "End (m)", EffFog, 0x67C, 1, UiFloat, true, 0.f, 0.01f, 1000000.f, 0.5f, ModeFar, { 200.f, 0.f, 0.f } },
    { "fog.color", "Color", EffFog, 0x630, 3, UiColor, false, 0.f, 0.f, 100.f, 0.01f, ModeLinear, { 0.5f, 0.5f, 0.5f } },
    { "motionblur.strength", "Strength", EffMotionBlur, 0x78, 1, UiFloat, true, 0.f, 0.f, 5.f, 0.01f, ModeLinear, { 0.5f, 0.f, 0.f } },
    { "motionblur.max", "Maximum", EffMotionBlur, 0x80, 1, UiFloat, false, 0.f, 0.f, 1.f, 0.001f, ModeLinear, { 0.1f, 0.f, 0.f } },
  };

  // The depth of field switched on for a section where the game had it off: these as VISUALS' "Set up around this
  // focus distance" sets them (blur factor, blur add, the Simple method's filter)
  const int DofBlurFactor = 0xA58, DofBlurAdd = 0xA5C, DofSimpleFilter = 0xA60;
  // Its distances, set up around the focus as that button does (Simple near pair the game's way: fully blurred at,
  // then 2 x that - sharp up to)
  static const int DofDistances[8] = { 0xA68, 0xA6C, 0xA70, 0xA74, 0xA88, 0xA8C, 0xA90, 0xA94 };
  inline void DofAround(float focus, float out[8])
  {
    float f = focus >= 0.1f ? focus : 5.f;
    float sharpFront = (std::max)(0.1f * f, 0.25f), fullFront = (std::max)(0.5f * f, sharpFront + 0.5f);
    float sharpBehind = (std::max)(0.2f * f, 0.5f), fullBehind = (std::max)(1.5f * f, sharpBehind + 1.f);
    out[0] = fullFront;
    out[1] = 2.f * fullFront - sharpFront;
    out[2] = sharpBehind;
    out[3] = fullBehind;
    out[4] = sharpFront;
    out[5] = fullFront;
    out[6] = sharpBehind;
    out[7] = fullBehind;
  }

  const int MaxSections = 1000;
  const float MinLength = 0.1f;            // s
  const float MaxTime = 1000000.f;         // s: a start, a length
  const float MinFar = 0.01f, MaxFar = 1000000.f;   // m: a ModeFar distance written

  struct Value
  {
    int Field = 0;
    float V[3] = { 0.f, 0.f, 0.f };        // past the field's Floats: 0
  };
  struct Section
  {
    float Start = 0.f, Length = 5.f;       // s on the Timeline
    float EaseIn = 0.5f, EaseOut = 0.5f;   // s, smooth; together within the length
    float Weight = 1.f;                    // 0 - 1
    std::vector<Value> Values;             // each field once at most, in the table's order
  };

  inline float End(Section const& s) { return s.Start + s.Length; }

  // A section's strength at a Timeline time: its weight times its eases' (smooth), 0 outside [start, end)
  inline float StrengthAt(Section const& s, double t)
  {
    if (!(t >= (double)s.Start) || !(t < (double)s.Start + (double)s.Length))
      return 0.f;
    auto smooth = [](double x)
    {
      x = x < 0.0 ? 0.0 : (x > 1.0 ? 1.0 : x);
      return x * x * (3.0 - 2.0 * x);
    };
    double w = s.Weight;
    if (s.EaseIn > 0.f)
      w *= smooth((t - s.Start) / s.EaseIn);
    if (s.EaseOut > 0.f)
      w *= smooth(((double)s.Start + s.Length - t) / s.EaseOut);
    return w > 1e-6 ? (float)w : 0.f;
  }

  // The sections at a time as one change per field: the share of the value under it kept (1: not changed) and what's
  // added to it (in the field's mix space: ModeFar 1 / d). The row's sections are its layers, the bottom one first:
  // each over those before it (the top one, the last, wins).
  struct Mix
  {
    float Keep[FieldCount];
    float Add[FieldCount][3];
    bool Any;
    Mix() { Clear(); }
    void Clear()
    {
      for (int f = 0; f < FieldCount; ++f)
      {
        Keep[f] = 1.f;
        Add[f][0] = Add[f][1] = Add[f][2] = 0.f;
      }
      Any = false;
    }
    bool Changes(int f) const { return Keep[f] < 1.f; }
    // The sections' own value (their weighted mean, value space)
    float Own(int f, int i) const
    {
      float share = (std::max)(1.f - Keep[f], 1e-6f);
      float v = Add[f][i] / share;
      if (Fields[f].Mode == ModeFar)
        return v > 1.f / MaxFar ? (std::max)(1.f / v, MinFar) : MaxFar;
      return v;
    }
  };

  inline float ToMix(int f, float v)
  {
    return Fields[f].Mode == ModeFar ? 1.f / (std::max)(v, MinFar) : v;
  }
  inline float FromMix(int f, float m)
  {
    if (Fields[f].Mode != ModeFar)
      return m;
    return m > 1.f / MaxFar ? (std::max)(1.f / m, MinFar) : MaxFar;
  }

  inline void MixAt(std::vector<Section> const& sections, double t, Mix& mix)
  {
    mix.Clear();
    if (!std::isfinite(t) || t < 0.0)
      return;
    for (Section const& s : sections)
    {
      float w = StrengthAt(s, t);
      if (w <= 0.f)
        continue;
      for (Value const& v : s.Values)
      {
        if (v.Field < 0 || v.Field >= FieldCount)
          continue;
        mix.Keep[v.Field] *= 1.f - w;
        for (int i = 0; i < Fields[v.Field].Floats; ++i)
          mix.Add[v.Field][i] = mix.Add[v.Field][i] * (1.f - w) + w * ToMix(v.Field, v.V[i]);
        mix.Any = true;
      }
    }
  }

  // A section brought into the rules (times, eases, weight, values in range and order): the count of fixes
  inline int SanitizeSection(Section& s)
  {
    int fixes = 0;
    auto clamp = [&](float& v, float lo, float hi, float fallback)
    {
      float was = v;
      if (!std::isfinite(v))
        v = fallback;
      else if (v < lo)
        v = lo;
      else if (v > hi)
        v = hi;
      if (v == 0.f)
        v = 0.f;   // (-0 as +0)
      if (std::memcmp(&was, &v, sizeof(float)) != 0)
        ++fixes;
    };
    clamp(s.Start, 0.f, MaxTime, 0.f);
    clamp(s.Length, MinLength, MaxTime, 5.f);
    clamp(s.EaseIn, 0.f, s.Length, 0.f);
    clamp(s.EaseOut, 0.f, s.Length - s.EaseIn, 0.f);
    clamp(s.Weight, 0.f, 1.f, 1.f);
    const float zero = 0.f;
    std::vector<Value> kept;
    bool seen[FieldCount] = {};
    for (Value v : s.Values)
    {
      if (v.Field < 0 || v.Field >= FieldCount || seen[v.Field])
      {
        ++fixes;
        continue;
      }
      seen[v.Field] = true;
      Field const& d = Fields[v.Field];
      for (int i = 0; i < 3; ++i)
      {
        if (i < d.Floats)
          clamp(v.V[i], d.Min, d.Max, d.Default[i]);
        else if (std::memcmp(&v.V[i], &zero, sizeof(float)) != 0)
        {
          v.V[i] = 0.f;
          ++fixes;
        }
      }
      kept.push_back(v);
    }
    bool ordered = std::is_sorted(kept.begin(), kept.end(), [](Value const& a, Value const& b) { return a.Field < b.Field; });
    if (!ordered)
    {
      std::sort(kept.begin(), kept.end(), [](Value const& a, Value const& b) { return a.Field < b.Field; });
      ++fixes;
    }
    s.Values = kept;
    return fixes;
  }

  // The row's sections the same way, in their layers' order (at most MaxSections); row false: none kept, on false
  inline int SanitizeLooks(bool& row, bool& on, std::vector<Section>& sections)
  {
    int fixes = 0;
    if (!row)
    {
      fixes += (int)sections.size();
      sections.clear();
      on = false;
      return fixes;
    }
    if ((int)sections.size() > MaxSections)
    {
      fixes += (int)sections.size() - MaxSections;
      sections.resize((size_t)MaxSections);
    }
    for (Section& s : sections)
      fixes += SanitizeSection(s);
    return fixes;
  }

  inline bool SameSection(Section const& a, Section const& b)
  {
    if (std::memcmp(&a.Start, &b.Start, sizeof(float)) != 0 || std::memcmp(&a.Length, &b.Length, sizeof(float)) != 0 ||
      std::memcmp(&a.EaseIn, &b.EaseIn, sizeof(float)) != 0 || std::memcmp(&a.EaseOut, &b.EaseOut, sizeof(float)) != 0 ||
      std::memcmp(&a.Weight, &b.Weight, sizeof(float)) != 0 || a.Values.size() != b.Values.size())
      return false;
    for (size_t k = 0; k < a.Values.size(); ++k)
      if (a.Values[k].Field != b.Values[k].Field || std::memcmp(a.Values[k].V, b.Values[k].V, sizeof(a.Values[k].V)) != 0)
        return false;
    return true;
  }
  inline bool SameSections(std::vector<Section> const& a, std::vector<Section> const& b)
  {
    if (a.size() != b.size())
      return false;
    for (size_t k = 0; k < a.size(); ++k)
      if (!SameSection(a[k], b[k]))
        return false;
    return true;
  }

  // The value of a field in a section (null: it doesn't change that field)
  inline Value const* Find(Section const& s, int field)
  {
    for (Value const& v : s.Values)
      if (v.Field == field)
        return &v;
    return nullptr;
  }
  inline bool ChangesEffect(Section const& s, int effect)
  {
    for (Value const& v : s.Values)
      if (v.Field >= 0 && v.Field < FieldCount && Fields[v.Field].Effect == effect)
        return true;
    return false;
  }

  // The tools' lens pass as a look wants it (On: drawn with these gains, the game's own off)
  struct LensWish
  {
    bool On = false;
    float Gain = 0.f, Cubic = 0.f;
  };

  // A look's writes into a block, each update: Restore, the others' writes, Apply, Settle (a change since is kept)
  class Layer
  {
  public:
    void Restore(unsigned char* block)
    {
      for (Held const& h : m_Held)
        if (std::memcmp(block + h.Offset, h.Left, (size_t)h.Size) == 0)
          std::memcpy(block + h.Offset, h.Base, (size_t)h.Size);
      m_Held.clear();
    }
    void Forget() { m_Held.clear(); }
    bool Holds() const { return !m_Held.empty(); }
    int HeldCount() const { return (int)m_Held.size(); }
    void Settle(unsigned char const* block)
    {
      for (Held& h : m_Held)
        std::memcpy(h.Left, block + h.Offset, (size_t)h.Size);
    }
    // A field's value under the look (what Restore gives back), else the block's
    void BaseOf(unsigned char const* block, int field, float out[3]) const
    {
      out[0] = out[1] = out[2] = 0.f;
      for (int i = 0; i < Fields[field].Floats; ++i)
        out[i] = FloatBase(block, Fields[field].Offset + 4 * i);
    }
    // The block's bytes from + [0, size) as under the look (a held one still as left: its base) over out's copy of them
    void BaseInto(unsigned char const* block, int from, int size, unsigned char* out) const
    {
      for (Held const& h : m_Held)
        if (h.Offset >= from && h.Offset + h.Size <= from + size &&
          std::memcmp(block + h.Offset, h.Left, (size_t)h.Size) == 0)
          std::memcpy(out + (h.Offset - from), h.Base, (size_t)h.Size);
    }
    // The game's own effect on under the look (no gate: always)
    bool GateOn(unsigned char const* block, int effect) const
    {
      bool on = true;
      for (int g = 0; g < 2; ++g)
        if (Effects[effect].Gate[g] >= 0)
          on &= ByteBase(block, Effects[effect].Gate[g]) != 0;
      return on;
    }

    void Apply(unsigned char* block, int blockKind, Mix const& mix, LensWish* lens)
    {
      if (lens)
        *lens = LensWish();
      bool masterOn = false;
      for (int e = 0; e < EffectCount; ++e)
      {
        Effect const& effect = Effects[e];
        if (effect.Block != blockKind)
          continue;
        bool active = false;
        for (int f = 0; f < FieldCount; ++f)
          active |= Fields[f].Effect == e && mix.Changes(f);
        if (!active)
          continue;
        bool gateOn = GateOn(block, e);
        for (int h = 0; h < 2; ++h)
          if (effect.Holds[h].Offset >= 0)
          {
            if (effect.Holds[h].Offset == FilmicMaster && effect.Holds[h].Value != 0 && ByteBase(block, FilmicMaster) == 0)
              masterOn = true;
            PutByte(block, effect.Holds[h].Offset, effect.Holds[h].Value);
          }
        if (effect.Lens)
        {
          if (!lens)
            continue;
          float gains[2];
          for (int k = 0; k < 2; ++k)
          {
            int f = k == 0 ? FldLensGain : FldLensCubic;
            float under = gateOn ? FloatBase(block, Fields[f].Offset) : Fields[f].Neutral;
            gains[k] = mix.Changes(f) ? under * mix.Keep[f] + mix.Add[f][0] : under;
          }
          lens->On = true;
          lens->Gain = gains[0];
          lens->Cubic = gains[1];
          continue;
        }
        for (int f = 0; f < FieldCount; ++f)
        {
          Field const& d = Fields[f];
          if (d.Effect != e)
            continue;
          bool changes = mix.Changes(f);
          if (!changes && gateOn)
            continue;
          for (int i = 0; i < d.Floats; ++i)
          {
            int at = d.Offset + 4 * i;
            float v;
            // (switched on here, a field no section changes: what changes nothing, else its default; a fog start
            // from the camera, before an end that comes in)
            if (!changes)
              v = !d.HasNeutral ? d.Default[i] : d.Mode != ModeFar ? d.Neutral :
                f == FldFogStart && mix.Changes(FldFogEnd) ? MinFar : MaxFar;
            else
            {
              float under = gateOn ? ToMix(f, FloatBase(block, at)) : d.HasNeutral ?
                (d.Mode == ModeFar ? 0.f : d.Neutral) : ToMix(f, mix.Own(f, i));
              v = FromMix(f, under * mix.Keep[f] + mix.Add[f][i]);
            }
            PutFloat(block, at, v);
          }
        }
        if (e == EffDof)
        {
          if (!gateOn)
          {
            PutFloat(block, DofBlurFactor, 1.f);
            PutFloat(block, DofBlurAdd, 0.f);
            int filter = 6;
            Put(block, DofSimpleFilter, &filter, 4);
          }
          // (its distances around the sections' focus, else, switched on here, around the default focus)
          bool focus = mix.Changes(FldFocus);
          if (focus || !gateOn)
          {
            float around[8];
            DofAround(focus ? mix.Own(FldFocus, 0) : Fields[FldFocus].Default[0], around);
            float keep = focus ? mix.Keep[FldFocus] : 0.f;
            for (int k = 0; k < 8; ++k)
            {
              float under = gateOn ? FloatBase(block, DofDistances[k]) : around[k];
              PutFloat(block, DofDistances[k], under * keep + around[k] * (1.f - keep));
            }
          }
        }
      }
      // (the Filmic effects' switch turned on here: the ones no section changes kept off)
      if (masterOn)
        for (int k = 0; k < 4; ++k)
          if (!IsHeld(FilmicSwitches[k]))
            PutByte(block, FilmicSwitches[k], 0);
    }

  private:
    struct Held
    {
      int Offset;
      int Size;
      unsigned char Base[4];
      unsigned char Left[4];
    };
    std::vector<Held> m_Held;

    bool IsHeld(int offset) const
    {
      for (Held const& h : m_Held)
        if (h.Offset == offset)
          return true;
      return false;
    }
    unsigned char ByteBase(unsigned char const* block, int offset) const
    {
      for (Held const& h : m_Held)
        if (h.Offset == offset)
          return h.Base[0];
      return block[offset];
    }
    float FloatBase(unsigned char const* block, int offset) const
    {
      float v;
      for (Held const& h : m_Held)
        if (h.Offset == offset && h.Size == 4)
        {
          std::memcpy(&v, h.Base, 4);
          return v;
        }
      std::memcpy(&v, block + offset, 4);
      return v;
    }
    void Put(unsigned char* block, int offset, void const* value, int size)
    {
      Held* held = nullptr;
      for (Held& h : m_Held)
        if (h.Offset == offset)
          held = &h;
      if (!held)
      {
        Held h{ offset, size, {}, {} };
        std::memcpy(h.Base, block + offset, (size_t)size);
        m_Held.push_back(h);
        held = &m_Held.back();
      }
      std::memcpy(block + offset, value, (size_t)size);
      std::memcpy(held->Left, value, (size_t)size);
    }
    void PutByte(unsigned char* block, int offset, unsigned char value) { Put(block, offset, &value, 1); }
    void PutFloat(unsigned char* block, int offset, float value) { Put(block, offset, &value, 4); }
  };
}
