#include "ReflectionCaptures.h"
#include "VisualsManager.h"
#include "../Main.h"
#include "../Util/Util.h"
#include "../Util/ImGuiEXT.h"
#include "../imgui/imgui.h"
#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

// What the game does with its reflection cubemaps, read offline 2026-11-22 (Research_Cubemaps_2026-11-22.md):
// - The world renderer (VisualsManager::GetStateManager's object, vtable 0x141BFAC80) keeps its captures' object at
//   + 0x8C8 (the sun test's caller reads it there, 0x14373EB1D). Each frame its dispatch (0x1436F80C0) works for one GPU
//   channel (0 on NVIDIA, else the adapter's + 0x3C): its dword at + 0x20 + channel * 4 is 1 while a volume is being
//   captured (set when the scheduler 0x143707710 picks one, 0x1436F835E; 0 once the advance 0x1436E9EB0 says it's
//   done, 0x1436F81BE), and the advance takes the capture manager from + 0x08 (0x1436F81A2).
// - In the manager, channel i's record at + 0x60 + i * 0x10 starts with the volume being captured (u16, 0xFFFF none,
//   read at 0x1436E9F2D). Its + 0x96D8 is its copy of LocalIBLPauseRefreshes: while set, the advance never says a
//   capture is done (0x1436E9EBA), so no reflection changes.
// - The settings the captures read every frame are the renderer's [+ 0x120] (its vtable's + 0x50, 0x14374E8C0, read
//   by the view set's build at 0x1431D8506 for PBRLocalIBLAcquisitionFrequency + 0x36C and at 0x1431D8526 for
//   LocalIBLWaitForStreamingEnable + 0x488).
namespace
{
  const DWORD KnownTimeStamp = 0x5762E3B7;
  const __int64 WorldRendererVtableRva = 0x1BFAC80;
  const int WrCaptureOffset = 0x8C8;
  const int WrSettingsOffset = 0x120;
  const int CaptureManagerOffset = 0x08;
  const int CaptureRunningOffset = 0x20;
  const int ChannelCount = 4;
  const int ChannelVolumeOffset = 0x60;
  const int ChannelStride = 0x10;
  const int ManagerPausedOffset = 0x96D8;
  const unsigned short NoVolume = 0xFFFF;

  // A cut: the main view this far from where it was the frame before (a camera track's cut or start, the free camera
  // switched on or off, a teleport). Then the captures go faster for at least BurstMinFrames (the scheduler picks the
  // new place's volumes over its first frames), and until none has been captured for BurstIdleFrames in a row; never
  // more than BurstMaxFrames (a round of 32 at a whole cubemap a frame measured 83 - 85 frames, 2026-11-13).
  const float CutDistance = 20.f;
  const unsigned BurstMinFrames = 30;
  const unsigned BurstIdleFrames = 20;
  const unsigned BurstMaxFrames = 600;

  std::atomic<int> g_Mode{ reflection_captures::Mode_AfterChange };
  std::atomic<bool> g_RoundAsked{ false };

  // The camera thread's own (FrameUpdate)
  struct Burst
  {
    bool On{ false };
    bool FromCut{ false };
    unsigned Frames{ 0 };
    unsigned Idle{ 0 };
    float Jump{ 0.f };
    // (diagnostics) volumes seen picked, the frames' time during it and before it
    unsigned Captured{ 0 };
    unsigned short LastVolume[ChannelCount]{ NoVolume, NoVolume, NoVolume, NoVolume };
    double Ms{ 0.0 };
  };
  Burst g_Burst;
  float g_Last[3] = {};
  bool g_HaveLast = false;
  bool g_AskerOn = false;
  LARGE_INTEGER g_LastFrameTime{};
  double g_FrameMsAverage = 0.0;   // (diagnostics) frames before a burst, a running average
  __int64 g_SettingsLogged = 0;
  ULONGLONG g_RecaptureShownUntil = 0;
  bool g_RecaptureOk = false;

  bool CodeKnown()
  {
    static int known = -1;
    if (known >= 0)
      return known == 1;
    known = 0;
    BYTE const* base = (BYTE const*)g_gameHandle;
    static const BYTE captureObject[] = { 0x48, 0x8B, 0x8B, 0xC8, 0x08, 0x00, 0x00 };        // 0x14373EB1D: mov rcx, [rbx + 0x8C8]
    static const BYTE runningTest[] = { 0x83, 0x7C, 0xBB, 0x20, 0x01 };                       // 0x1436F8193: cmp [rbx + rdi * 4 + 0x20], 1
    static const BYTE runningSet[] = { 0xC7, 0x44, 0xBB, 0x20, 0x01, 0x00, 0x00, 0x00 };      // 0x1436F835E: mov [... + 0x20], 1
    static const BYTE runningDone[] = { 0xC7, 0x44, 0xBB, 0x20, 0x00, 0x00, 0x00, 0x00 };     // 0x1436F81BE: mov [... + 0x20], 0
    static const BYTE manager[] = { 0x48, 0x8B, 0x4B, 0x08 };                                 // 0x1436F81A2: mov rcx, [rbx + 8]
    static const BYTE paused[] = { 0x80, 0xB9, 0xD8, 0x96, 0x00, 0x00, 0x00 };                // 0x1436E9EBA: cmp byte [rcx + 0x96D8], 0
    // 0x1436E9F26: lea rcx, [rbx + 6]; add rcx, rcx; movzx ecx, word [rsi + rcx * 8] (the channel's volume)
    static const BYTE volume[] = { 0x48, 0x8D, 0x4B, 0x06, 0x48, 0x01, 0xC9, 0x0F, 0xB7, 0x0C, 0xCE };
    static const BYTE settings[] = { 0x48, 0x8B, 0x81, 0x20, 0x01, 0x00, 0x00, 0xC3 };        // 0x14374E8C0: mov rax, [rcx + 0x120]; ret
    __try
    {
      IMAGE_NT_HEADERS const* pNt = (IMAGE_NT_HEADERS const*)(base + ((IMAGE_DOS_HEADER const*)base)->e_lfanew);
      if (pNt->FileHeader.TimeDateStamp == KnownTimeStamp && !memcmp(base + 0x373EB1D, captureObject, sizeof(captureObject)) &&
          !memcmp(base + 0x36F8193, runningTest, sizeof(runningTest)) && !memcmp(base + 0x36F835E, runningSet, sizeof(runningSet)) &&
          !memcmp(base + 0x36F81BE, runningDone, sizeof(runningDone)) && !memcmp(base + 0x36F81A2, manager, sizeof(manager)) &&
          !memcmp(base + 0x36E9EBA, paused, sizeof(paused)) && !memcmp(base + 0x36E9F26, volume, sizeof(volume)) &&
          !memcmp(base + 0x374E8C0, settings, sizeof(settings)) &&
          *(__int64 const*)(base + WorldRendererVtableRva + 0x50) == (__int64)(base + 0x374E8C0))
        known = 1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (known != 1)
      util::log::Warning("The reflection captures' code isn't what the tools know: GAME > Detail > Reflections can't see them "
        "being captured (its faster captures after a cut stop after %u frames)", BurstMinFrames);
    return known == 1;
  }

  // (its own function: no __try where a std::string is made)
  __int64 MainOffset()
  {
    static __int64 ppMain = util::offsets::GetOffset("OFFSET_MAIN");
    return ppMain;
  }

  // The world renderer, if it's the one the tools know (its vtable), else 0
  __int64 WorldRenderer()
  {
    if (!CodeKnown())
      return 0;
    __int64 ppMain = MainOffset();
    __try
    {
      __int64 p = ppMain ? *(__int64 const*)ppMain : 0;
      if (!p) return 0;
      p = *(__int64 const*)(p + 0x50);
      if (!p) return 0;
      p = *(__int64 const*)(p + 0x90);
      if (!p) return 0;
      p = *(__int64 const*)(p + 0x1C0);
      if (!p) return 0;
      p = *(__int64 const*)(p + 0x30);
      if (!p || *(__int64 const*)p != (__int64)g_gameHandle + WorldRendererVtableRva)
        return 0;
      return p;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }

  // The captures' object and manager (both not null), or false
  bool CaptureObjects(__int64& capture, __int64& manager)
  {
    capture = manager = 0;
    __int64 wr = WorldRenderer();
    if (!wr)
      return false;
    __try
    {
      capture = *(__int64 const*)(wr + WrCaptureOffset);
      manager = capture ? *(__int64 const*)(capture + CaptureManagerOffset) : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      capture = manager = 0;
    }
    return capture && manager;
  }

  // (diagnostics) the volumes the channels are capturing: a new one counted
  void CountPicks(__int64 manager)
  {
    __try
    {
      for (int i = 0; i < ChannelCount; ++i)
      {
        unsigned short v = *(unsigned short const*)(manager + ChannelVolumeOffset + i * ChannelStride);
        if (v != NoVolume && v != g_Burst.LastVolume[i])
          ++g_Burst.Captured;
        g_Burst.LastVolume[i] = v;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
  }

  // (diagnostics) once for each settings object (a level): the game's capture settings, the ones not known before
  // 2026-11-22 among them (whether captures wait for texture streaming, the shadows' separate frame, the filtering's
  // samples, the sky cubemap's thresholds)
  void LogSettings()
  {
    __int64 wr = WorldRenderer();
    __int64 s = 0;
    __try
    {
      s = wr ? *(__int64 const*)(wr + WrSettingsOffset) : 0;
      if (!s || s == g_SettingsLogged)
        return;
      g_SettingsLogged = s;
      auto u = [&](int offset) { return *(unsigned int const*)(s + offset); };
      auto f = [&](int offset) { return *(float const*)(s + offset); };
      auto b = [&](int offset) { return (int)*(BYTE const*)(s + offset); };
      util::log::Write("Reflections (diagnostic): the game's capture settings: MaxFaceCapture %u, AcquisitionFrequency %u, "
        "AcquisitionWaitFrameCount %u, LightingUpdateCount %u, RefreshDelayCount %u, SunUpdateThreshold %.3f, Resolution %u, "
        "SpecularConvolutionSampleCount %u, ShadowmapSliceCount %u, ShadowmapResolution %u, PauseRefreshes %d, DisableUpdates %d, "
        "PositionalPriority %d, DirectionalPriority %d, UpdateWithEnlightenSkyBoxChange %d, ShadowmapFaceMerging %d, "
        "ShadowmapSeparateFrame %d, WaitForStreaming %d; sky cubemap: Enable %d, UpdateCountThreshold %.3f, "
        "UpdateValueThreshold %.3f, UpdateDelayCount %u, ForceUpdate %d", u(0x318), u(0x36C), u(0x370), u(0x31C), u(0x320),
        f(0x324), u(0x380), u(0x378), u(0x328), u(0x32C), b(0x47D), b(0x47E), b(0x47F), b(0x480), b(0x481), b(0x484), b(0x485),
        b(0x488), b(0x191), f(0x100), f(0x104), u(0x108), b(0x194));
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
  }

  void SetAsker(bool on)
  {
    if (on == g_AskerOn)
      return;
    g_AskerOn = on;
    util::hooks::SetReflectionCatchUp(on, util::hooks::ReflectionAsker_Camera);
  }

  void EndBurst()
  {
    if (!g_Burst.On)
      return;
    if (util::DiagnosticsOn())
    {
      char what[64];
      if (g_Burst.FromCut)
        sprintf_s(what, "a camera cut (%.0f m)", g_Burst.Jump);
      else
        strcpy_s(what, "a change of what they show");
      util::log::Write("Reflections (diagnostic): a whole cubemap a frame for %u frames after %s: %u volumes picked, frames %.1f ms "
        "on average (%.1f ms before)", g_Burst.Frames, what, g_Burst.Captured, g_Burst.Frames ? g_Burst.Ms / g_Burst.Frames : 0.0,
        g_FrameMsAverage);
    }
    g_Burst.On = false;
  }
}

void reflection_captures::SetMode(int mode)
{
  if (mode < 0 || mode >= Mode_Count)
    mode = Mode_AfterChange;
  g_Mode = mode;
}

int reflection_captures::GetMode()
{
  return g_Mode;
}

void reflection_captures::AskFastRound()
{
  g_RoundAsked = true;
}

bool reflection_captures::CaptureRunning()
{
  __int64 capture = 0, manager = 0;
  if (!CaptureObjects(capture, manager))
    return false;
  __try
  {
    for (int i = 0; i < ChannelCount; ++i)
      if (*(int const*)(capture + CaptureRunningOffset + i * 4) == 1)
        return true;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) {}
  return false;
}

bool reflection_captures::UpdatesPausedByLevel()
{
  __int64 capture = 0, manager = 0;
  if (!CaptureObjects(capture, manager))
    return false;
  __try
  {
    return *(BYTE const*)(manager + ManagerPausedOffset) != 0;
  }
  __except (EXCEPTION_EXECUTE_HANDLER) {}
  return false;
}

void reflection_captures::FrameUpdate(float x, float y, float z)
{
  // (diagnostics) how long the frames take
  LARGE_INTEGER t, frequency;
  QueryPerformanceCounter(&t);
  QueryPerformanceFrequency(&frequency);
  double ms = g_LastFrameTime.QuadPart ? (t.QuadPart - g_LastFrameTime.QuadPart) * 1000.0 / frequency.QuadPart : 0.0;
  g_LastFrameTime = t;
  if (util::DiagnosticsOn())
    LogSettings();
  util::hooks::LogReflectionCubeSkips();
  util::hooks::ReflectionCubes64Poke(WorldRenderer());

  float jump = 0.f;
  if (g_HaveLast)
  {
    float d[3] = { x - g_Last[0], y - g_Last[1], z - g_Last[2] };
    jump = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  }
  bool cut = g_HaveLast && jump > CutDistance;
  g_Last[0] = x;
  g_Last[1] = y;
  g_Last[2] = z;
  g_HaveLast = true;
  bool asked = g_RoundAsked.exchange(false);

  int mode = g_Mode;
  if (mode != Mode_AfterChange)
  {
    EndBurst();
    SetAsker(mode == Mode_Always);
    return;
  }
  if (cut || asked)
  {
    if (!g_Burst.On)
    {
      g_Burst = Burst();
      g_Burst.On = true;
    }
    // (a cut during one starts it again)
    g_Burst.Frames = 0;
    g_Burst.Idle = 0;
    g_Burst.FromCut = cut;
    g_Burst.Jump = jump;
  }
  if (g_Burst.On)
  {
    ++g_Burst.Frames;
    g_Burst.Ms += ms;
    __int64 capture = 0, manager = 0;
    if (util::DiagnosticsOn() && CaptureObjects(capture, manager))
      CountPicks(manager);
    // (one held while the level has paused them counts as none: nothing would come of it)
    g_Burst.Idle = CaptureRunning() && !UpdatesPausedByLevel() ? 0 : g_Burst.Idle + 1;
    if (g_Burst.Frames >= BurstMaxFrames || (g_Burst.Frames >= BurstMinFrames && g_Burst.Idle >= BurstIdleFrames))
      EndBurst();
  }
  else if (ms > 0.0 && ms < 1000.0)
    g_FrameMsAverage = g_FrameMsAverage > 0.0 ? g_FrameMsAverage * 0.95 + ms * 0.05 : ms;
  SetAsker(g_Burst.On);
}

bool reflection_captures::DrawUI()
{
  static const char* const names[Mode_Count] = { "The game's pace", "Faster after a change", "Always faster" };
  int mode = g_Mode;
  bool changed = false;
  ImGui::PushItemWidth(ImGui::GetFontSize() * 14.f);
  if (ImGui::Combo("Reflections", &mode, names, Mode_Count))
  {
    SetMode(mode);
    changed = true;
    util::log::Write("Reflections: %s", mode == Mode_Game ? "captured at the game's pace" : mode == Mode_Always ?
      "a whole cubemap a frame whenever the game captures one" : "a whole cubemap a frame after a camera cut or a change");
  }
  ImGui::PopItemWidth();
  ImGui::HelpMarker("The game keeps 32 reflections for the shiny surfaces around the camera and captures them one at a "
    "time, one side every second frame: 12 frames each, a few seconds for all of them, and a place the camera has just "
    "cut to has none until then.\n\n"
    "Faster after a change: after a camera cut, a change of Outdoor light or Clouds in VISUALS, or the button below, "
    "each is captured whole every second frame (2 frames each), for as long as those captures go on. The game may run a "
    "little slower meanwhile.\n"
    "Always faster: like that whenever the game captures one.\n"
    "The game's pace: as the game does.\n\n"
    "After a time of day jump, Light catches up with time jumps (Time of day) does this for the reflections too.");
  if (!util::hooks::ReflectionCatchUpHooked() && mode != Mode_Game)
    ImGui::TextDisabled("Not available here: the game's capture code isn't what the tools know");

  bool more = util::hooks::GetReflectionCubes64();
  if (ImGui::Checkbox("64 reflections", &more))
  {
    util::hooks::SetReflectionCubes64(more);
    changed = true;
  }
  ImGui::HelpMarker("The game keeps 32 reflections around the camera. With this on it keeps 64, so more of the shiny "
    "surfaces around have their own. They take about 128 MB more video memory (only at the game's 256 x 256 or less). "
    "Ticked or unticked, the game sets its reflections up again at once (a moment's pause, and they're all captured "
    "again).");
  {
    int why = 0;
    int now = util::hooks::ReflectionCubesNow(&why);
    if (why < 0)
      ImGui::TextDisabled("Not available here: the game's code isn't what the tools know");
    else if (now == 64)
      ImGui::TextDisabled(more ? "64 now" : "64 now (32 once the game sets its reflections up again)");
    else if (now == 32 && why == 2)
      ImGui::TextDisabled("32 now: the game prepares its reflections with its pixel shaders here, which hold 32");
    else if (now == 32 && why == 3)
      ImGui::TextDisabled("32 now: this graphics card can't make the arrays the 64 need");
    else if (now == 32 && why == 4)
      ImGui::TextDisabled("32 now: the game's code couldn't be changed");
    else if (now == 32 && why == 5)
      ImGui::TextDisabled("32 now: the game's reflections are bigger than 256 x 256 here (64 would take too much video memory)");
    else if (now == 32 && why == 6)
      ImGui::TextDisabled("32 now: an array of 64 couldn't be made");
    else if (now == 32)
      ImGui::TextDisabled(more ? "32 now (64 once the game sets its reflections up again)" : "32 now");
    else if (more)
      ImGui::TextDisabled("The game set its reflections up before the tools started (64 once it sets them up again)");
  }

  bool fixes = util::hooks::GetReflectionCaptureFixes();
  if (ImGui::Checkbox("Hide broken reflections", &fixes))
  {
    util::hooks::SetReflectionCaptureFixes(fixes);
    changed = true;
  }
  ImGui::HelpMarker("The level captures the reflection of the terrace by the curved glass building in Regatta Bay from a "
    "point inside that building, so the glass and the floor there show a dark blur with a hard edge. With this on that "
    "reflection is hidden: the glass there shows the district's distant reflection, like the glass next to it.");

  if (ImGui::Button("Capture the reflections again"))
  {
    g_RecaptureOk = g_mainHandle->GetVisualsManager()->RecaptureAllReflections("from the menu");
    g_RecaptureShownUntil = GetTickCount64() + 3000;
  }
  ImGui::ItemTooltip("Every reflection is captured again with the world and the light as they are now: after zones "
    "have streamed in around the camera, say.");
  if (GetTickCount64() < g_RecaptureShownUntil)
  {
    ImGui::SameLine();
    ImGui::TextDisabled(g_RecaptureOk ? "They're being captured again" : "Not now: load a level first");
  }
  if (UpdatesPausedByLevel())
    ImGui::TextDisabled("The level has paused its reflections here: they stay as they are until it lets them go on");
  return changed;
}
