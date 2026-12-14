#include "PoseView.h"
#include "PoseViewMath.h"
#include "../Util/Util.h"
#include "../imgui/imgui.h"
#include "../Util/ImGuiEXT.h"
#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

// See PoseView.h
namespace
{
  using namespace DirectX;

  // ms: Apply not called for this long means the free camera is off (the menu says it waits for it; SeesThrough
  // lapses). The hold goes by frames instead (StartsSinceApply): a slow frame with the camera on keeps it.
  const ULONGLONG GapMs = 250;
  // Frames a head that wasn't read keeps the last eyes; after that, the free camera's view until it reads again
  const int MaxMissFrames = 3;
  const ULONGLONG DiagnosticMs = 10000;
  // m: the near plane wanted (the slider, 6 - 30 cm). 6 cm is the game's own first-person value (Bodycam.cpp), so at
  // first nothing is written: the game's near plane stays.
  const float NearLeast = 0.06f, NearMost = 0.30f;
  // The main render view (the camera hook's): its near plane (m; copied in from the game's view at every hook, so it
  // is the game's own until written), and its projection's (+0x360) row 2 z w and row 3 z w, read at the next hook:
  // what the last frame was drawn with (diagnostics)
  const int RenderViewNearOffset = 0xEC;
  const int RenderViewProjectionZ[4] = { 0x388, 0x38C, 0x398, 0x39C };

  enum Status { Status_Starting, Status_Through, Status_NoHead };

  struct State
  {
    bool On = false;
    int TargetId = -1;                 // the held pose seen through (Held::Id)
    char Label[64] = "";
    __int64 Entity = 0;
    // The menu's request (tick on, or another pose), taken on the game's thread by the next StartFrame, so the rows
    // Publish made and Apply uses are always the same target's in a frame (-1: none)
    int WantId = -1;
    char WantLabel[64] = "";
    char OffText[200] = "";            // why it stopped (the menu's line while it's off)
    // The pose OffText is about (the one seen through when it stopped), and the pose edited when it was first shown
    // (-1: none; OffUnseen: not shown yet): editing a pose that's neither clears it
    int OffAbout = -1;
    int OffFor = -2;
    int RefusedId = -1;                // the pose the tick was refused for (no head bone), while it's the one edited
    float NearWanted = NearLeast;
    // The eyes' view, made by Publish for RowsId; Fresh: made this frame (Apply takes it)
    bool Fresh = false;
    bool HaveRows = false;
    int RowsId = -1;
    float Rows[4][4] = {};
    char MissWhy[96] = "";
    int Misses = 0;                    // frames in a row Apply had no fresh eyes
    bool MissLogged = false;
    // What Publish said of the target
    bool Estimated = false, Faith = false, Aside = false, Refused = false, LooksAtCamera = false, HeadGlides = false;
    bool Dragged = false;              // its eyes wait while its own bones are dragged (Publish kept the last rows)
    // Apply's
    int Status = Status_Starting;
    ULONGLONG OnSince = 0, LastFrame = 0, LastApply = 0;
    // StartFrame's since the last Apply: more than one, the camera's hook ran a frame or more without reaching Apply
    // (the free camera was off: its hold is taken again, it may have been placed again as it came on). A slow frame
    // with the camera on has one, so its hold stays (the camera session's T2: 250 ms by the clock crept it).
    int StartsSinceApply = 0;
    bool WholeBody = true, Smooth = true;
    float GameNear = -1.f;             // the game's near plane at the last Apply (m; -1: not read)
    // The free camera's place and turn while it's seen through (no track playing, not orbiting), as put back last;
    // while it follows something, also in that thing's frame (HoldRelative: the camera x inverse(followed)), so it
    // goes along with it as FollowAttachTarget carries it (the camera session's S1)
    bool Hold = false;
    DirectX::XMFLOAT3 HoldPosition{ 0.f, 0.f, 0.f };
    DirectX::XMFLOAT4 HoldRotation{ 0.f, 0.f, 0.f, 1.f };
    bool HoldInFollowed = false;
    DirectX::XMFLOAT4X4 HoldRelative{};
    bool StartLogged = false, LookLogged = false, WaitLogged = false;
    // [Debug] Diagnostics: the 10 s line's counts
    ULONGLONG DiagnosticSince = 0;
    int FramesThrough = 0, FramesDragged = 0, FramesHeldOver = 0, FramesFree = 0, NearWrites = 0;
    float MostMoved = 0.f, MostTurned = 0.f, NearLow = 0.f, NearHigh = 0.f, NearWritten = 0.f;
    bool NearSeen = false;
    float Projection[4] = {};
    bool ProjectionOk = false;
    float LastRows[4][4] = {};
    bool LastRowsOk = false;
    pose_view_math::StepWatch Steps;
    float PrevLocal[8] = {};
    bool PrevLocalOk = false;
  };

  std::mutex g_Lock;                   // g_State (a leaf: nothing else is taken under it)
  State g_State;
  const int OffUnseen = -2;            // (State::OffFor)
  // The held pose whose eyes were the view at the last Apply (-1: none), and when (GetTickCount64)
  std::atomic<int> g_SeenThroughId{ -1 };
  std::atomic<ULONGLONG> g_SeenAt{ 0 };
  // The eyes were the view at the last Apply, the tick still on (EyesAreTheView)
  std::atomic<bool> g_EyesApplied{ false };

  const char* const TickHelp = "The picture from this character's own eyes, looking where its head looks, as the pose "
    "moves (keyframes, clips, Animation rows, voice, idle movement). Needs the free camera on (CAMERA tab). The field "
    "of view is the camera's: its keys and wheel change it here and in the shot you go back to.\n\n"
    "Meanwhile the free camera waits where it is (while it follows something, FOLLOW tab, it waits there and goes "
    "along), so unticking goes back to your shot. Except: with Orbit on it keeps circling; a camera track that plays "
    "keeps moving it on its own clock (posed characters on the track move with it), and with the track's rotation not "
    "locked your turns meanwhile still turn it. Anything else that moves the free camera meanwhile is dropped (a "
    "bookmark loaded, Go to a keyframe or its preview, Go to Faith, Go to the replayed Faith, a FOLLOW row's \"next to "
    "it\"), though their field of view stays. A camera keyframe added or a bookmark saved meanwhile is the free "
    "camera's shot, not the eyes'; a Still time-lapse's notes give the free camera's place too, while its pictures are "
    "the eyes'.\n\n"
    "Auto-focus measures from the eyes (it focuses on what the camera follows, FOLLOW tab, else on Faith: through "
    "that one's own eyes, that is its own body, so turn it off); dolly zoom waits until it's unticked. While you drag "
    "its own bones (a dot, a ring, its Look at point) its eyes wait where they were and catch up when you let go. "
    "Closing the Pose window unticks it; hiding the menu doesn't. Starts off each time (not in the config).";
  const char* const NearHelp = "Nothing nearer the eyes than this is drawn, so the inside of the face doesn't show. "
    "6 cm is the game's own first-person value: raise it if hair, a hood or a visor shows. At or below the game's "
    "near plane (beside it) it changes nothing.";

  // CT.log lines made under the lock, written after it's let go
  struct Lines
  {
    char Text[4][700];
    bool Warning[4];
    int Count = 0;

    void Add(bool warning, char const* format, ...)
    {
      if (Count >= 4)
        return;
      va_list args;
      va_start(args, format);
      _vsnprintf_s(Text[Count], sizeof(Text[Count]), _TRUNCATE, format, args);
      va_end(args);
      Warning[Count] = warning;
      ++Count;
    }

    void Write()
    {
      for (int i = 0; i < Count; ++i)
      {
        if (Warning[i])
          util::log::Warning("%s", Text[i]);
        else
          util::log::Write("%s", Text[i]);
      }
      Count = 0;
    }
  };

  bool ReadFloat(__int64 address, float& out)
  {
    __try
    {
      out = *(float const*)address;
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  bool WriteFloat(__int64 address, float value)
  {
    __try
    {
      *(float*)address = value;
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  void ClearDiagnostics(State& s, ULONGLONG now)
  {
    s.DiagnosticSince = now;
    s.FramesThrough = s.FramesDragged = s.FramesHeldOver = s.FramesFree = s.NearWrites = 0;
    s.MostMoved = s.MostTurned = s.NearWritten = 0.f;
    s.NearSeen = false;
    s.Steps.Clear();
  }

  // A target taken (the game's thread): its eyes, misses, step watch and first lines start again. The free camera's
  // hold stays across a switch from one pose to another (it is your shot, not theirs).
  void BeginTarget(State& s, int id, char const* label, ULONGLONG now)
  {
    if (!s.On)
    {
      s.OnSince = now;
      s.Hold = false;
      s.WaitLogged = false;
    }
    s.On = true;
    s.TargetId = id;
    strncpy_s(s.Label, label ? label : "", _TRUNCATE);
    s.Entity = 0;
    s.Fresh = s.HaveRows = false;
    s.RowsId = -1;
    s.Misses = 0;
    s.MissLogged = false;
    s.MissWhy[0] = '\0';
    s.Estimated = s.Faith = s.Aside = s.Refused = s.LooksAtCamera = s.HeadGlides = s.Dragged = false;
    s.Status = Status_Starting;
    s.StartLogged = s.LookLogged = false;
    s.LastRowsOk = false;
    s.Steps.Start();
    s.PrevLocalOk = false;
    s.OffText[0] = '\0';
    s.OffFor = OffUnseen;
    s.RefusedId = -1;
    ClearDiagnostics(s, now);
  }

  // Off (under the lock): nothing to give back, the next frame is the free camera's own
  void TurnOff(State& s, char const* text)
  {
    s.OffAbout = s.TargetId;
    s.On = false;
    s.WantId = -1;
    s.TargetId = -1;
    s.Hold = false;
    s.Fresh = s.HaveRows = false;
    s.RowsId = -1;
    strncpy_s(s.OffText, text ? text : "", _TRUNCATE);
    s.OffFor = OffUnseen;
    g_SeenThroughId.store(-1);
    g_EyesApplied.store(false);
  }

  // The camera's rows (place and turn), as FollowAttachTarget makes them
  XMMATRIX PlaceTurn(XMFLOAT3 const& position, XMFLOAT4 const& rotation)
  {
    return XMMatrixRotationQuaternion(XMLoadFloat4(&rotation)) * XMMatrixTranslationFromVector(XMLoadFloat3(&position));
  }

  bool Finite(XMVECTOR v)
  {
    return !XMVector4IsNaN(v) && !XMVector4IsInfinite(v);
  }

  // The free camera held (under the lock): put back where it was. Taken where it is when there's no hold. While it
  // follows something (followed: that thing's transform this frame) the hold is kept in that thing's frame and put
  // back where that frame takes it now: the camera x inverse(followed) when taken, x followed now, the same carrying
  // FollowAttachTarget makes (camera x inverse(last) x now each frame), so the shot goes along with it. Following
  // starts meanwhile: kept in the world where it is then (the FOLLOW row's "next to it" dropped); it stops: kept in
  // the world where it was put back last.
  void HoldCamera(State& s, Camera& camera, XMFLOAT4X4 const* followed)
  {
    if (!s.Hold)
    {
      s.HoldPosition = camera.Position;
      s.HoldRotation = camera.Rotation;
      s.Hold = true;
      s.HoldInFollowed = false;
    }
    if (!followed)
      s.HoldInFollowed = false;
    else
    {
      XMMATRIX frame = XMLoadFloat4x4(followed);
      if (s.HoldInFollowed)
      {
        // (where that thing's frame takes it now)
        XMVECTOR scale, rotation, translation;
        if (XMMatrixDecompose(&scale, &rotation, &translation, XMLoadFloat4x4(&s.HoldRelative) * frame) &&
            Finite(rotation) && Finite(translation))
        {
          XMStoreFloat4(&s.HoldRotation, XMQuaternionNormalize(rotation));
          XMStoreFloat3(&s.HoldPosition, translation);
        }
      }
      else
      {
        // (taken in that thing's frame now: put back where it is this frame)
        XMVECTOR det;
        XMMATRIX inverse = XMMatrixInverse(&det, frame);
        float d = XMVectorGetX(det);
        XMMATRIX relative = PlaceTurn(s.HoldPosition, s.HoldRotation) * inverse;
        if (std::isfinite(d) && fabsf(d) > 1e-12f && Finite(relative.r[0]) && Finite(relative.r[1]) &&
            Finite(relative.r[2]) && Finite(relative.r[3]))
        {
          XMStoreFloat4x4(&s.HoldRelative, relative);
          s.HoldInFollowed = true;
        }
      }
    }
    camera.Position = s.HoldPosition;
    camera.Rotation = s.HoldRotation;
  }

  // Apply's work, under the lock: true when the view is the eyes'
  bool ApplyLocked(State& s, __int64 pRenderView, Camera& camera, bool trackPlaying, XMFLOAT4X4 const* followed,
    Lines& lines, ULONGLONG now)
  {
    float gameNear = 0.f;
    bool nearOk = pRenderView && ReadFloat(pRenderView + RenderViewNearOffset, gameNear) && std::isfinite(gameNear);
    s.GameNear = nearOk ? gameNear : -1.f;
    if (util::DiagnosticsOn() && pRenderView)
    {
      s.ProjectionOk = true;
      for (int k = 0; k < 4; ++k)
        s.ProjectionOk = ReadFloat(pRenderView + RenderViewProjectionZ[k], s.Projection[k]) && s.ProjectionOk;
    }

    // Only this target's eyes: made this frame, else the last ones for a few frames
    bool fresh = s.Fresh && s.HaveRows && s.RowsId == s.TargetId;
    s.Fresh = false;
    if (fresh)
    {
      if (s.MissLogged)
        lines.Add(false, "Pose view: %s's head read again after %d frames", s.Label, s.Misses);
      s.Misses = 0;
      s.MissLogged = false;
    }
    else
    {
      if (s.Misses < 1000000)
        ++s.Misses;
      if (!s.HaveRows || s.RowsId != s.TargetId || s.Misses > MaxMissFrames)
      {
        // The free camera's view until it's read again. Its hold goes: it is taken again then, so what moved the
        // camera meanwhile (seen) isn't undone.
        s.Status = Status_NoHead;
        s.Hold = false;
        ++s.FramesFree;
        if (s.Misses > MaxMissFrames && !s.MissLogged)
        {
          s.MissLogged = true;
          lines.Add(true, "Pose view: %s's head not read for %d frames (%s): the free camera's view until it is",
            s.Label, s.Misses, s.MissWhy[0] ? s.MissWhy : "nothing read");
        }
        return false;
      }
    }

    // The free camera held where it was (what moves it shows nowhere meanwhile; in what it follows while it follows
    // something), unless a track plays (it drives the camera on its clock) or it orbits (the orbit makes its place
    // from its own state, whatever is put back here)
    if (!trackPlaying && !camera.Orbiting)
      HoldCamera(s, camera, followed);
    else
      s.Hold = false;
    memcpy(&camera.Transform, s.Rows, sizeof(s.Rows));

    // The near plane: only one wanted past the game's own. (A near plane written at this hook meets the game's copies
    // of the view exactly as the free camera's transform written here does, and that one is used; most likely this
    // is too. The diagnostics line's projection shows it.)
    float written = 0.f;
    bool wrote = nearOk && pose_view_math::NearToWrite(gameNear, s.NearWanted, written) &&
      WriteFloat(pRenderView + RenderViewNearOffset, written);
    if (wrote)
    {
      ++s.NearWrites;
      s.NearWritten = written;
    }
    if (nearOk)
    {
      s.NearLow = s.NearSeen && s.NearLow < gameNear ? s.NearLow : gameNear;
      s.NearHigh = s.NearSeen && s.NearHigh > gameNear ? s.NearHigh : gameNear;
      s.NearSeen = true;
    }

    if (!s.StartLogged)
    {
      s.StartLogged = true;
      char nearText[64];
      if (nearOk)
        _snprintf_s(nearText, sizeof(nearText), _TRUNCATE, "%.3f m", gameNear);
      else
        strcpy_s(nearText, "not read");
      char writtenText[48] = "";
      if (wrote)
        _snprintf_s(writtenText, sizeof(writtenText), _TRUNCATE, ", %.3f m written", written);
      lines.Add(false, "Pose view: through the eyes of %s 0x%I64X (held #%d; its face from %s; the game's near plane "
        "%s%s; the camera's field of view %.0f degrees; Faith's whole body %s)", s.Label, s.Entity, s.TargetId,
        s.Estimated ? "its head (no eye bones: estimated)" : "its rig's eyes", nearText, writtenText,
        camera.FieldOfView, s.WholeBody ? "shown" : "not shown");
    }
    if (s.LooksAtCamera && !s.LookLogged)
    {
      s.LookLogged = true;
      lines.Add(false, "Pose view: %s's Look at the camera left out while seen through", s.Label);
    }

    if (fresh)
    {
      ++s.FramesThrough;
      if (s.Dragged)
        ++s.FramesDragged;
    }
    else
      ++s.FramesHeldOver;
    if (s.LastRowsOk)
    {
      float moved = 0.f, turned = 0.f;
      pose_view_math::RowsChange(s.LastRows, s.Rows, moved, turned);
      s.MostMoved = moved > s.MostMoved ? moved : s.MostMoved;
      s.MostTurned = turned > s.MostTurned ? turned : s.MostTurned;
    }
    memcpy(s.LastRows, s.Rows, sizeof(s.Rows));
    s.LastRowsOk = true;
    s.Status = Status_Through;
    g_SeenAt.store(now);
    g_SeenThroughId.store(s.TargetId);
    return true;
  }

  // The menu's line under the tick (its state copied)
  std::string StatusLine(State const& s, bool shownOn, pose_view::Who const* active, ULONGLONG now)
  {
    if (!shownOn)
    {
      if (s.RefusedId >= 0 && active && active->Id == s.RefusedId)
        return "Can't: no head bone was found on it.";
      return s.OffText;
    }
    if (!s.LastFrame || now - s.LastFrame > GapMs)
      return "Waiting for the game's frames.";
    if (s.WantId >= 0)
      return "Starting...";
    if (now - s.OnSince > GapMs && now - s.LastApply > GapMs)
      return "Waiting: turn the camera on (CAMERA tab) to see through its eyes.";
    if (s.Status == Status_NoHead)
      return "Its head can't be read now: the free camera's view meanwhile.";
    if (s.Status != Status_Through)
      return "Starting...";
    char text[160];
    _snprintf_s(text, sizeof(text), _TRUNCATE, "Through %s's eyes.", s.Label);
    std::string line = text;
    if (s.Estimated)
      line += " No eye bones: its eyes are placed from its head (about right).";
    if (s.Dragged)
      line += " Its eyes wait while you drag its bones.";
    if (s.Aside)
      line += " A replay moves it now: you see it as the replay has it.";
    else if (s.Refused)
      line += " Another override holds its pose now (a replay's or a Dash ghost's): you see it as that has it.";
    if (s.LooksAtCamera)
      line += " Its Look at the camera is off meanwhile.";
    if (s.Faith && s.WholeBody)
      line += " Her head is drawn (CAMERA > Show Faith's body): if hair shows, untick that and turn the camera off "
        "and on.";
    if (!s.Faith && !s.WholeBody)
      line += " Faith is drawn without her head from here: tick CAMERA > Show Faith's body, then turn the camera off "
        "and on.";
    if (!s.Faith && !s.Smooth && !s.HeadGlides)
      line += " If the view steps while it moves, tick GAME > Detail > Smooth animations far away.";
    return line;
  }
}

void pose_view::DrawTick(Who const* active)
{
  // Its state copied under the lock, drawn without it, the clicks put in under it again
  State s;
  {
    std::lock_guard<std::mutex> lock(g_Lock);
    State& g = g_State;
    // Why it stopped: shown while the pose edited is the one it's about, or the one edited when it was first shown,
    // or none; editing another one clears it (the camera session's nit: it stayed under every later pose's tick)
    if (!g.On && g.WantId < 0 && g.OffText[0])
    {
      int activeId = active ? active->Id : -1;
      if (g.OffFor == OffUnseen)
        g.OffFor = activeId;
      else if (active && activeId != g.OffFor && activeId != g.OffAbout)
        g.OffText[0] = '\0';
    }
    s = g;
  }
  ULONGLONG now = GetTickCount64();
  float fontSize = ImGui::GetFontSize();
  bool shownOn = s.On || s.WantId >= 0;
  int shownId = s.WantId >= 0 ? s.WantId : s.TargetId;
  char const* shownLabel = s.WantId >= 0 ? s.WantLabel : s.Label;
  std::string line = StatusLine(s, shownOn, active, now);
  if (!shownOn && !active)
  {
    // (nobody being edited: only why it stopped, if it did)
    if (!line.empty())
    {
      ImGui::PushTextWrapPos(0.f);
      ImGui::TextDisabled("%s", line.c_str());
      ImGui::PopTextWrapPos();
    }
    return;
  }

  char label[128];
  if (shownOn)
    _snprintf_s(label, sizeof(label), _TRUNCATE, "See through its eyes: %s###PoseViewTick", shownLabel);
  else
    strcpy_s(label, "See through its eyes###PoseViewTick");
  bool tick = shownOn;
  bool clicked = ImGui::Checkbox(label, &tick);
  ImGui::HelpMarker(TickHelp);
  bool switchTo = false;
  if (shownOn && active && active->Id != shownId && active->HasHead)
  {
    char button[128];
    _snprintf_s(button, sizeof(button), _TRUNCATE, "See through %s's instead###PoseViewOther", active->Label);
    switchTo = ImGui::SmallButton(button);
  }
  bool nearChanged = false;
  float cm = s.NearWanted * 100.f;
  if (shownOn)
  {
    ImGui::PushItemWidth(fontSize * 9.f);
    nearChanged = ImGui::SliderFloat("Clip the face closer than##PoseViewNear", &cm, NearLeast * 100.f,
      NearMost * 100.f, "%.0f cm");
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (s.GameNear > 0.f && s.GameNear < 100.f)
      ImGui::TextDisabled("(the game's: %.0f cm)", s.GameNear * 100.f);
    else
      ImGui::TextDisabled("(the game's: not read yet)");
    ImGui::HelpMarker(NearHelp);
  }
  if (!line.empty())
  {
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("%s", line.c_str());
    ImGui::PopTextWrapPos();
  }

  if (!clicked && !switchTo && !nearChanged)
    return;
  Lines lines;
  {
    std::lock_guard<std::mutex> lock(g_Lock);
    State& g = g_State;
    if (clicked && tick)
    {
      if (active && active->HasHead)
      {
        g.WantId = active->Id;
        strncpy_s(g.WantLabel, active->Label, _TRUNCATE);
        g.OffText[0] = '\0';
        g.RefusedId = -1;
      }
      else if (active)
      {
        g.RefusedId = active->Id;
        lines.Add(false, "Pose view: off (no head bone found on %s)", active->Label);
      }
    }
    else if (clicked)
    {
      if (g.On || g.WantId >= 0)
        lines.Add(false, "Pose view: off (unticked in the Pose window)");
      TurnOff(g, "");
    }
    else if (switchTo && (g.On || g.WantId >= 0) && active && active->HasHead)
    {
      g.WantId = active->Id;
      strncpy_s(g.WantLabel, active->Label, _TRUNCATE);
    }
    if (nearChanged && std::isfinite(cm))
    {
      float m = cm / 100.f;
      g.NearWanted = m < NearLeast ? NearLeast : (m > NearMost ? NearMost : m);
    }
  }
  lines.Write();
}

int pose_view::StartFrame()
{
  // (last frame's "seen through" ends here: Apply, later in this hook, says it again, so a camera turned off or a
  // tick turned off lets its Look at the camera back in at once)
  g_SeenThroughId.store(-1);
  Lines lines;
  int id = -1;
  {
    std::lock_guard<std::mutex> lock(g_Lock);
    State& s = g_State;
    ULONGLONG now = GetTickCount64();
    s.LastFrame = now;
    if (s.StartsSinceApply < 1000000)
      ++s.StartsSinceApply;
    if (s.WantId >= 0)
    {
      BeginTarget(s, s.WantId, s.WantLabel, now);
      s.WantId = -1;
    }
    if (s.On)
    {
      bool cameraOff = now - s.OnSince > GapMs && now - s.LastApply > GapMs;
      if (cameraOff && !s.WaitLogged)
      {
        s.WaitLogged = true;
        lines.Add(false, "Pose view: waiting for the free camera (it's off)");
      }
      else if (now - s.LastApply <= GapMs)
        s.WaitLogged = false;
      if (util::DiagnosticsOn() && now - s.DiagnosticSince >= DiagnosticMs)
      {
        lines.Add(false, "Pose view (diagnostics, last 10 s): %d frames through the eyes, %d held over, %d with the "
          "free camera's view, %d waiting while its bones were dragged; the eyes moved at most %.1f cm and turned %.1f "
          "degrees in a frame; its head's local pose moved in %d frames and held still between two moves in %d (about "
          "as many: the game's 30 Hz steps); the game's near plane %.3f - %.3f m, written in %d frames (%.3f m); the "
          "main view's projection after the last frame (+0x388 +0x38C +0x398 +0x39C): %s%g %g %g %g", s.FramesThrough,
          s.FramesHeldOver, s.FramesFree, s.FramesDragged,
          s.MostMoved * 100.f, s.MostTurned, s.Steps.Moved, s.Steps.Between, s.NearSeen ? s.NearLow : 0.f,
          s.NearSeen ? s.NearHigh : 0.f, s.NearWrites, s.NearWritten, s.ProjectionOk ? "" : "(not read) ",
          s.Projection[0], s.Projection[1], s.Projection[2], s.Projection[3]);
        ClearDiagnostics(s, now);
      }
      id = s.TargetId;
    }
  }
  lines.Write();
  return id;
}

void pose_view::Publish(Seen const& seen)
{
  std::lock_guard<std::mutex> lock(g_Lock);
  State& s = g_State;
  if (!s.On || seen.Id != s.TargetId)
    return;
  if (seen.Label && seen.Label[0])
    strncpy_s(s.Label, seen.Label, _TRUNCATE);
  s.Entity = seen.Entity;
  s.Estimated = seen.Estimated;
  s.Faith = seen.Faith;
  s.Aside = seen.Aside;
  s.Refused = seen.Refused;
  s.LooksAtCamera = seen.LooksAtCamera;
  s.HeadGlides = seen.HeadGlides;
  float eyes[3], facing[3], up[3];
  if (!pose_view_math::EyeFrame(seen.Head, seen.FaceGaze, seen.FaceMiddle, eyes, facing, up))
  {
    s.Fresh = false;
    s.Dragged = false;
    strcpy_s(s.MissWhy, "its head read isn't a place and a rotation");
    s.PrevLocalOk = false;
    return;
  }
  // Its own bones dragged: the eyes as they were (this pose's last rows) while its head still reads (the camera
  // session's S3: the drags go by the view, and a view moving with the head made them run away)
  s.Dragged = seen.Dragged && s.HaveRows && s.RowsId == seen.Id;
  if (s.Dragged)
  {
    s.Fresh = true;
    s.PrevLocalOk = false;
    return;
  }
  pose_view_math::ViewRows(eyes, facing, up, s.Rows);
  s.RowsId = seen.Id;
  s.HaveRows = true;
  s.Fresh = true;
  // The step watch: its head's local pose the same as the frame before, bit for bit, is a held step
  if (s.PrevLocalOk)
    s.Steps.Add(memcmp(seen.HeadLocal, s.PrevLocal, sizeof(s.PrevLocal)) != 0);
  memcpy(s.PrevLocal, seen.HeadLocal, sizeof(s.PrevLocal));
  s.PrevLocalOk = true;
}

void pose_view::Missed(int id, char const* why)
{
  std::lock_guard<std::mutex> lock(g_Lock);
  State& s = g_State;
  if (!s.On || id != s.TargetId)
    return;
  s.Fresh = false;
  s.Dragged = false;
  strncpy_s(s.MissWhy, why ? why : "not read", _TRUNCATE);
  s.PrevLocalOk = false;
}

void pose_view::Gone(int id, int why)
{
  Lines lines;
  {
    std::lock_guard<std::mutex> lock(g_Lock);
    State& s = g_State;
    if (!s.On || id != s.TargetId)
      return;
    char text[200];
    if (why == Gone_NoHead)
    {
      _snprintf_s(text, sizeof(text), _TRUNCATE, "Stopped: no head bone was found on %s.", s.Label);
      lines.Add(false, "Pose view: off (no head bone found on %s)", s.Label);
    }
    else if (why == Gone_LetGo)
    {
      _snprintf_s(text, sizeof(text), _TRUNCATE, "Stopped: %s was let go.", s.Label);
      lines.Add(false, "Pose view: off (%s was let go)", s.Label);
    }
    else if (why == Gone_WindowClosed)
    {
      // (the camera session's S4: left on, the view stayed the eyes and the camera's keys seemed dead)
      strcpy_s(text, "Stopped: the Pose window was closed.");
      lines.Add(false, "Pose view: off (the Pose window was closed; seeing through %s's eyes ended)", s.Label);
    }
    else
    {
      _snprintf_s(text, sizeof(text), _TRUNCATE, "Stopped: %s's pose is gone (let go, its body gone, or Faith new "
        "after a respawn or a level load).", s.Label);
      lines.Add(false, "Pose view: off (%s: its pose is gone (let go, its body gone, or Faith new after a respawn or "
        "a level load))", s.Label);
    }
    TurnOff(s, text);
  }
  lines.Write();
}

bool pose_view::Apply(__int64 pRenderView, Camera& camera, bool trackPlaying, bool faithWholeBody,
  bool smoothAnimations, DirectX::XMFLOAT4X4 const* followed)
{
  Lines lines;
  bool applied = false;
  {
    std::lock_guard<std::mutex> lock(g_Lock);
    State& s = g_State;
    ULONGLONG now = GetTickCount64();
    // (the camera's hook ran without reaching here since the last time: the camera was off, and may have been placed
    // again as it came on. Not the clock: a slow frame with the camera on is no reason, its move would be kept.)
    if (s.StartsSinceApply > 1)
      s.Hold = false;
    s.StartsSinceApply = 0;
    s.LastApply = now;
    s.WholeBody = faithWholeBody;
    s.Smooth = smoothAnimations;
    if (s.On)
      applied = ApplyLocked(s, pRenderView, camera, trackPlaying, followed, lines, now);
    else
      s.Hold = false;
    g_EyesApplied.store(applied);
  }
  lines.Write();
  return applied;
}

bool pose_view::SeesThrough(int heldId)
{
  if (heldId < 0 || g_SeenThroughId.load() != heldId)
    return false;
  // (and not long ago: a hook that stopped running leaves nothing behind; the time read first, so one stored after
  // the clock was read is never "long ago")
  ULONGLONG at = g_SeenAt.load();
  ULONGLONG now = GetTickCount64();
  return now < at || now - at <= GapMs;
}

bool pose_view::EyesAreTheView()
{
  return g_EyesApplied.load();
}
