#include "VisualsFog.h"
#include "../Main.h"
#include "../Camera/TimelineLights.h"
#include "../Camera/TimelineWindow.h"
#include "../imgui/imgui.h"
#include "../Util/ImGuiEXT.h"
#include "../inih/cpp/INIReader.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace visfog
{
  namespace
  {
    std::mutex g_Mutex;
    bool g_On = false;
    tl_lights::State g_Fog;   // a fog key's settings (TimelineLights.h's defaults); its On unused
    std::atomic<bool> g_TimelineDrives{ false };

    const char* const Section = "HeightFog";

    struct Number
    {
      char const* Name;
      float tl_lights::State::* Value;
    };
    const Number Numbers[] = {
      { "Density", &tl_lights::State::FogDensity }, { "Falloff", &tl_lights::State::FogFalloff },
      { "Height", &tl_lights::State::FogHeight }, { "MaxOpacity", &tl_lights::State::FogOpacity },
      { "Start", &tl_lights::State::FogStart }, { "Cutoff", &tl_lights::State::FogCutoff },
      { "Density2", &tl_lights::State::Fog2Density }, { "Falloff2", &tl_lights::State::Fog2Falloff },
      { "Height2", &tl_lights::State::Fog2Height }, { "SunExponent", &tl_lights::State::SunExponent },
      { "SunStart", &tl_lights::State::SunStart }, { "VolDistribution", &tl_lights::State::VolDistribution },
      { "VolExtinction", &tl_lights::State::VolExtinction },
      { "VolViewDistance", &tl_lights::State::VolViewDistance }, { "VolAmbient", &tl_lights::State::VolAmbient },
      { "VolSun", &tl_lights::State::VolSun }, { "VolLamp", &tl_lights::State::VolLamp } };

    struct Color
    {
      char const* Name;
      float (tl_lights::State::* Value)[3];
    };
    const Color Colors[] = { { "Color", &tl_lights::State::FogColor }, { "SunColor", &tl_lights::State::SunColor },
      { "VolAlbedo", &tl_lights::State::VolAlbedo }, { "VolEmissive", &tl_lights::State::VolEmissive } };

    // Its section of the config, as GetConfig writes it (its On not kept)
    std::string ConfigText(tl_lights::State const& s)
    {
      std::string text = std::string("[") + Section + "]\n";
      char line[160];
      text += std::string("Volumetric = ") + (s.Volumetric ? "true" : "false") + "\n";
      for (Number const& n : Numbers)
      {
        sprintf_s(line, "%s = %.9g\n", n.Name, (double)(s.*n.Value));
        text += line;
      }
      for (Color const& c : Colors)
      {
        float const* v = s.*c.Value;
        sprintf_s(line, "%s = %.9g %.9g %.9g\n", c.Name, (double)v[0], (double)v[1], (double)v[2]);
        text += line;
      }
      return text + "\n";
    }
  }

  void DrawUI()
  {
    bool on;
    tl_lights::State s;
    {
      std::lock_guard<std::mutex> lock(g_Mutex);
      on = g_On;
      s = g_Fog;
    }
    if (!ImGui::CollapsingHeader(on ? "Exponential height fog    [on]###VisualsFog" : "Exponential height fog###VisualsFog"))
      return;
    bool wasOn = on;
    std::string before = ConfigText(s);
    ImGui::PushID("VisualsFog");
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("Unreal's exponential height fog over the game's picture, as the Timeline's fog key. A Timeline "
      "fog row that is on drives the fog instead while it shows on the Timeline's clock: the camera on, the track with "
      "two keyframes or more (or the camera cuts on), and a track playing or the Timeline window open and unfolded "
      "(none where its key is off).");
    ImGui::PopTextWrapPos();
    ImGui::Checkbox("On", &on);
    ImGui::ItemTooltip("The fog shown, with or without the camera. Off again at each start; its settings are kept.");
    if (g_TimelineDrives.load())
    {
      ImGui::SameLine();
      ImGui::TextDisabled("(the Timeline's fog row drives the fog now)");
    }
    timeline::FogSettings(s);
    ImGui::PopID();
    tl_lights::SanitizeState(s);
    bool changed = ConfigText(s) != before;
    if (changed || on != wasOn)
    {
      {
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_On = on;
        g_Fog = s;
      }
      if (changed)
        g_mainHandle->OnConfigChanged();
    }
  }

  bool Get(tl_lights::State& out)
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    if (!g_On)
      return false;
    out = g_Fog;
    return true;
  }

  void NoteTimelineDrives(bool drives)
  {
    g_TimelineDrives.store(drives);
  }

  void ReadConfig(INIReader* pReader)
  {
    tl_lights::State s;
    s.Volumetric = pReader->GetBoolean(Section, "Volumetric", s.Volumetric);
    for (Number const& n : Numbers)
      s.*n.Value = (float)pReader->GetReal(Section, n.Name, (double)(s.*n.Value));
    for (Color const& c : Colors)
    {
      float v[3];
      std::string text = pReader->Get(Section, c.Name, "");
      if (sscanf_s(text.c_str(), "%f %f %f", &v[0], &v[1], &v[2]) == 3)
        std::memcpy(s.*c.Value, v, sizeof(v));
    }
    tl_lights::SanitizeState(s);
    std::lock_guard<std::mutex> lock(g_Mutex);
    g_Fog = s;
  }

  std::string GetConfig()
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    return ConfigText(g_Fog);
  }
}
