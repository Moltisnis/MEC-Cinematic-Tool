#pragma once
#include "CameraStructs.h"
#include "TrackFiles.h"
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace track_files { struct File; struct Notes; struct Answer; }

// Keyframed camera tracks. Nodes are interpolated with Catmull-Rom splines
// (position, rotation and field of view); where a keyframe's curve handles
// were set by hand, the position follows the Bezier curve through them
// (CatmullRomNode::Handles). Not thread safe on its own,
// CameraManager guards every call with its mutex.
class TrackPlayer
{
public:
  TrackPlayer();
  ~TrackPlayer();

  void CreateNode(Camera const& camera);
  void DeleteNode();

  void Toggle();
  void Stop();
  void TogglePause(); // while playing: holds the track where it is, or carries on
  // Goes to a moment of the track (seconds of track time). A stopped track
  // starts there, paused, so the camera shows that frame.
  void Seek(double time);
  // Whether the track was sent to another moment since the last call, and
  // where: its time (seconds of track time, a shot sequence's earlier shots
  // in it), and how much game time the track makes up to there (while it
  // sets the game speed, its keyframes' speeds summed; else the time times
  // sliderSpeed, Game speed's own), for a replay that goes at the game speed
  bool TakeSeek(double& time, double& gameTime, float sliderSpeed);
  CatmullRomNode PlayForward(double dt, bool ignoreManual = false);

  // CAMERA > Camera tracks; the edited camera's Properties (the Timeline window)
  void DrawUI(bool cameraEnabled);
  void DrawProperties(Camera& camera, bool cameraEnabled);

  bool IsPlaying() { return m_IsPlaying; } // paused counts as playing: the track still sets the camera
  bool IsPaused() { return m_IsPlaying && m_IsPaused; }
  // The keyframes being dragged right now, in the menu or on the drawn path
  // (they change every frame until let go)
  bool IsBeingEdited() { return m_Changing || m_PathDragging || m_TimelineDrag; }
  bool IsRotationLocked() { return m_LockRotation; }
  bool IsFovLocked() { return m_LockFieldOfView; }
  bool IsMotionBlurLocked() { return m_LockMotionBlur; }
  bool IsTimeOfDayLocked() { return m_LockTimeOfDay; }
  bool IsShakeLocked() { return m_LockShake; }
  bool IsGameSpeedLocked() { return m_LockGameSpeed; }
  void SetGameSpeedLocked(bool locked) { m_LockGameSpeed = locked; }   // from the config

  // Undo / redo of the keyframes' changes (adding, deleting, moving and
  // editing them; MaxUndoSteps of them): false when there's none
  bool Undo();
  bool Redo();

  // The shot sequence: tracks played one after the other, cutting from each
  // to the next (see DrawSequenceUI)
  void PlaySequence();
  bool IsSequencePlaying() { return m_IsPlaying && m_SequencePlaying; }
  // Whether a playing sequence cut to its next shot since the last call
  bool TakeCut();

  // Points along the selected track for the zone streamer: each keyframe and
  // every `spacing` metres between them. Gives how many were written.
  int GetStreamingPoints(DirectX::XMFLOAT3* points, int max, float spacing);
  // The selected track's path, for drawing it: perSegment points between each
  // two keyframes, where the camera goes when it plays (the same
  // interpolation), the last keyframe last; breaks[i]: no line from the point
  // before (a Hold keyframe cuts to the next); keys[i] (when given): a keyframe's own point. Gives how many were
  // written.
  // Orbit keyframes are round their own points (CatmullRomNode::OrbitFocus),
  // as they play. Everywhere here focus is the focus where it is now (null:
  // none) and baseYaw the heading the circle turns with, for an orbit
  // keyframe without a point of its own only.
  int GetPathPoints(DirectX::XMFLOAT3* points, bool* breaks, int max, int perSegment, DirectX::XMFLOAT3 const* focus,
    float baseYaw, bool* keys = nullptr);
  // Its keyframes' places (an orbit keyframe's round its point, the same
  // way; roundFocus[i], when given, says which are), and when given, their
  // views there (rotations: an orbit keyframe's turned with it round its
  // point, as it plays) and fields of view (degrees, vertical)
  int GetKeyframePoints(DirectX::XMFLOAT3* points, int max, DirectX::XMFLOAT3 const* focus, float baseYaw,
    bool* roundFocus = nullptr, DirectX::XMFLOAT4* rotations = nullptr, float* fieldsOfView = nullptr);
  // One keyframe's place as it plays (an orbit keyframe's round its point)
  bool GetKeyframePlace(int index, DirectX::XMFLOAT3 const* focus, float baseYaw, DirectX::XMFLOAT3& place);
  // The point an orbit keyframe goes round (its own, or the focus where it is
  // for one without); false when it can't be placed. SegmentPivot: the point
  // the move from index to the next goes round (its first end's, else its
  // second's, as it plays)
  bool GetOrbitPivot(int index, DirectX::XMFLOAT3 const* focus, float baseYaw, DirectX::XMFLOAT3& pivot);
  bool SegmentPivot(int index, DirectX::XMFLOAT3 const* focus, float baseYaw, DirectX::XMFLOAT3& pivot);
  // An orbit keyframe dragged round its point on the drawn path: its place
  // round it (yaw from the world's heading, pitch, distance) with its own
  // view kept, so it turns with it; its kept place and rotation as it plays
  // there. Part of the drag's undo step.
  bool SetOrbitKeyframePlace(int index, float yaw, float pitch, float distance, DirectX::XMFLOAT3 const* focus,
    float baseYaw);
  // The arch of the move from index to the next round its point (as it
  // plays): its middle with its rise and bulge (place), and the plain arc's
  // there, without them: its heading (radians, from the world's), pitch,
  // distance and the point it goes round there (pivot). False when that move
  // doesn't go round a point.
  bool GetOrbitArch(int index, DirectX::XMFLOAT3 const* focus, float baseYaw, DirectX::XMFLOAT3& place, float& yaw,
    float& pitch, float& distance, DirectX::XMFLOAT3& pivot);
  // Its rise (radians, CatmullRomNode::OrbitLift) and bulge (metres,
  // OrbitBulge) from the drawn path's arch handle: each eased back towards
  // none as far as needed for the whole arc to stay at least minDistance from
  // its point and within maxPitch of level (or as near as the plain arc is).
  // Part of the drag's undo step; false when it isn't a move round a point.
  bool SetOrbitArch(int index, float lift, float bulge, DirectX::XMFLOAT3 const* focus, float baseYaw,
    float minDistance, float maxPitch);
  // From the drawn path's menu (right click), one undo step each: a keyframe
  // deleted (as the list's Delete does), its curve handles forgotten (the
  // automatic curve again), the arch to the next flattened
  bool DeleteKeyframe(int index);
  bool ResetKeyframeHandles(int index);
  bool FlattenOrbitArch(int index);
  // The camera to a keyframe's view, as its row's Go to does (an orbit
  // keyframe's round its point, as it plays)
  void GoToKeyframe(int index, Camera& camera, DirectX::XMFLOAT3 const* focus, float baseYaw);

  // The track previewed on its drawn path (CAMERA > Preview the track on its
  // path; CameraManager::DrawTrackPath's preview camera), set every menu
  // frame: while it's on, a keyframe being changed in the list doesn't move
  // the camera there, the preview goes to that keyframe instead (its time,
  // TakePreviewHold, taken once)
  void SetPreviewOnPath(bool on) { m_PreviewOnPath = on; }
  bool TakePreviewHold(double& time);
  // The selected track at a moment (seconds of track time) as it plays, for
  // the preview, nothing set: where the camera would be, its view and field
  // of view; orbit keyframes round focus where it is now (null: as kept).
  // False with fewer than two keyframes.
  bool PreviewAt(double time, DirectX::XMFLOAT3 const* focus, float baseYaw, DirectX::XMFLOAT3& place,
    DirectX::XMFLOAT4& rotation, float& fieldOfView);

  // Dragging the drawn path's keyframes and curve handles in the view
  // (CameraManager::DrawTrackPath): each drag is one undo step, made by its
  // first change (a click that moves nothing makes none)
  void BeginPathDrag();
  bool EndPathDrag();   // whether the drag changed anything
  bool SetKeyframePosition(int index, DirectX::XMFLOAT3 const& position);
  // Where a keyframe's curve handles are (in: the way in from the keyframe
  // before; out: the way out to the next), its own or its automatic curve's;
  // hasIn / hasOut whether that side's handle shapes the path (a Smooth or
  // Ease in/out segment that moves, not drawn round the focus). False when
  // neither does.
  bool GetKeyframeHandles(int index, bool hasFocus, DirectX::XMFLOAT3& in, DirectX::XMFLOAT3& out, bool& hasIn,
    bool& hasOut);
  // One of its handles dragged to place: from then on its handles are set by
  // hand; the other one turns with it unless they move on their own
  bool SetKeyframeHandle(int index, bool out, DirectX::XMFLOAT3 const& place);
  // The keyframe picked on the drawn path (-1: none), shown in the list
  int GetPickedKeyframe();
  void PickKeyframe(int index);
  // The selected track at time as it plays, as a keyframe (keys: the one within KeyReach itself, its index in key);
  // round: between two keyframes, round a point
  bool NodeAtTime(double time, bool keys, CatmullRomNode& node, int& key, bool& round) const;
  // A picked keyframe's row no longer waits to open in Properties
  void DropOpenPicked() { m_OpenPicked = -1; }

  // Orbit keyframes ticked in the menu, and Find the best way round pressed:
  // worked out on the game thread (CameraManager::ProcessOrbitRequests),
  // which knows the focus and can check for walls
  struct OrbitRequest
  {
    int Track;
    int Keyframe;
    bool Ticked;   // its place round the focus (if it has none) and the ways round on both sides; else the way to the next
  };
  bool TakeOrbitRequest(OrbitRequest& request);
  void SetOrbitFocusKnown(bool known) { m_OrbitFocusKnown = known; }  // whether there's a focus to tick keyframes round
  // Where the focus is now, each frame (CameraManager::UpdateCamera; null:
  // none): an orbit keyframe without a point of its own plays round it where
  // it is, live (one with its own, round that: CatmullRomNode::OrbitFocus)
  void SetLiveFocus(DirectX::XMFLOAT3 const* focus, float baseYaw)
  {
    m_LiveFocusOk = focus != nullptr;
    if (focus)
      m_LiveFocus = *focus;
    m_LiveBaseYaw = baseYaw;
  }
  int GetSelectedTrackIndex() { return m_SelectedTrack; }
  // A move from index to the next that goes round the focus: an orbit
  // keyframe at either end, moving (not Hold)
  bool IsOrbitSegment(int index);
  // A ticked keyframe placed round pivot, the focus where it is when it's
  // ticked, kept (CatmullRomNode::OrbitFocus; yaw from the world's heading),
  // its own view kept (CatmullRomNode::OrbitView), or unticked again when it
  // can't be (no focus); both part of the tick's step
  bool SetOrbitPlace(int index, float yaw, float pitch, float distance, DirectX::XMFLOAT3 const& pivot);
  void UntickOrbit(int index);
  // How far round the track's path goes about pivot's upright line from
  // keyframe index to the next (radians of yaw, more than a turn if it
  // loops; + to the right), along the path between their own places
  float PathSweep(int index, DirectX::XMFLOAT3 const& pivot);
  // How far round (radians of yaw) the orbit from index to the next would go
  // that way with those turns (see CatmullRomNode::OrbitWay); an end that
  // isn't an orbit keyframe where it is round the other's point
  float OrbitStepWith(int index, int way, int turns, DirectX::XMFLOAT3 const* focus, float baseYaw);
  // That orbit's places round its point as it would play with that way, turns
  // and lift, from index to the next: max points at most, more for a longer
  // arc. Gives how many were written.
  int OrbitArcPoints(int index, int way, int turns, float lift, DirectX::XMFLOAT3 const* focus, float baseYaw,
    DirectX::XMFLOAT3* points, int max);
  // The way found for the orbit from index to the next: a step of its own,
  // or part of the tick's (ownStep false)
  bool SetOrbitWay(int index, int way, int turns, float lift, bool ownStep);
  // What the last search found, shown in the keyframe's row
  void SetOrbitNote(int index, std::string const& note);
  // The selected track at a moment (seconds of track time), as it plays;
  // false where that isn't a place of its own (round a focus, or no track)
  bool SampleAt(double time, CatmullRomNode& out);
  // The selected track's time of day at time (seconds of track time) as it
  // plays it; false where its keyframes have none (CAMERA > Time-lapse)
  bool TimeOfDayAt(double time, float& clock);
  // The selected track's keyframes
  std::vector<CatmullRomNode> const& GetNodes() { return m_Tracks[m_SelectedTrack].Nodes; }
  // Keyframes put in at those moments with those places (the rest as the
  // track has it there), one undo step; not within MinInsertGap of another,
  // nor in a Hold or orbit segment. Gives how many went in.
  int InsertNodes(std::vector<std::pair<double, DirectX::XMFLOAT3>> const& inserts);
  static constexpr double MinInsertGap = 0.05;

  // For the status bar
  double GetPlaybackTime() { return m_CurrentTime; }
  // The time from the start of what plays: a playing shot sequence's earlier shots added (as Seek gives a replay); the
  // cuts' clock while they play
  double GetSequenceTime()
  {
    return m_IsPlaying && m_CutsPlaying ? m_CutsTime : m_CurrentTime + (m_SequencePlaying ? m_SequenceOffset : 0.0);
  }
  float GetPlaybackSpeed() { return m_PlaybackSpeed; }
  float GetTrackLength() { auto& nodes = m_Tracks[m_SelectedTrack].Nodes; return nodes.empty() ? 0.f : nodes.back().TimeStamp; }
  std::string const& GetTrackName() { return m_Tracks[m_SelectedTrack].Name; }
  int GetNodeCount() { return (int)m_Tracks[m_SelectedTrack].Nodes.size(); }

  // The autosave of every track (TrackFiles.cpp, 2026-11-30): every AutosaveEveryMs, when they changed since the last
  // one and hold a keyframe, written into this game run's own file in Cinematic Tools\Tracks ("autosave <run> <date>
  // <time>.camtracks") on a thread of its own; also a save's answer taken (a file Save as picked: saved). Called every
  // frame by CameraManager::OnCameraUpdate (the game thread, under its mutex).
  void AutosaveTick();
  static constexpr unsigned AutosaveEveryMs = 30000;

  // ---- The Timeline window (TimelineWindow.cpp; 2026-11-30, Research_Sequencer_UX_2026-11-30.md Phase 1a): the
  // selected track's keyframes as it shows them, and its edits. Each edit is one undo step of this track player's own
  // (the track's Undo key undoes it too); its serial lets the window undo exactly that step, and only while it's still
  // the newest (UndoIfTop). Refused while the track plays, as the list's edits are.
  struct TimelineKey
  {
    float Time, FieldOfView, TimeOfDay, GameSpeed, Shake, MotionBlur;
    int Move;      // KeyframeInterpolation to the next
    bool Orbit;
    float Place[3];   // where it is, and its pitch / yaw / roll (degrees, as the keyframe list shows them; 0 when
    float Turn[3];    // not asked for)
  };
  void TimelineKeys(std::vector<TimelineKey>& keys, bool turns = false) const;
  // The view as the selected track's keyframe at time (set there or put in; after: past the last; add: never set, past
  // the last where there's one): its undo serial or 0
  unsigned TimelineKeyAt(Camera const& camera, double time, bool after, int& index, bool& updated, bool add = false);
  static constexpr float KeyReach = 0.05f;   // s: a keyframe nearer than this to a time is the one there
  // The values by the Timeline's row names: the selected track's at a time as it plays (the keyframe's there)
  enum TimelineChannel { Channel_X, Channel_Y, Channel_Z, Channel_Pitch, Channel_Yaw, Channel_Roll, Channel_Fov,
    Channel_Time, Channel_Speed, Channel_Shake, Channel_Blur, Channel_Count };
  struct TimelineValues
  {
    bool Any = false;              // the track has a keyframe
    int Key = -1;                  // the keyframe there (-1: between two, or past the last)
    float V[Channel_Count] = {};   // (time of day, game speed, shake: below 0 where there's none)
  };
  void TimelineValuesAt(double time, TimelineValues& values) const;
  // One of them set on the keyframe there, else on one put in there with the track's values; turn: the pitch, yaw and
  // roll a turn starts from; step: the undo step of the same drag (0: a new one). Its step's serial, or 0 and why.
  enum TimelineValueResult { Value_Set, Value_Same, Value_Busy, Value_NoKey, Value_Round, Value_None, Value_Far,
    Value_NoRoom };
  unsigned TimelineSetValue(int channel, double time, float value, float const turn[3], unsigned step, int& index,
    bool& added, int& result);
  // Its drag's end: the step taken back when it changed nothing, or with cancel; false then
  bool TimelineValueEnd(unsigned step, bool cancel);
  // A keyframe whose value was set shown, as Properties does: the camera goes there, the game's clock follows
  void TimelineShowValue(int index, int channel, Camera& camera);
  bool PreviewOnPath() const { return m_PreviewOnPath; }
  unsigned UndoTopSerial() const { return m_Undo.empty() ? 0u : m_Undo.back().Serial; }
  unsigned RedoTopSerial() const { return m_Redo.empty() ? 0u : m_Redo.back().Serial; }
  // Every step's serial, oldest first (the window's Undo and Redo)
  void UndoSerials(std::vector<unsigned>& undo, std::vector<unsigned>& redo) const;
  bool UndoIfTop(unsigned serial);
  bool RedoIfTop(unsigned serial);
  // A drag of keyframes along the time: begun with the keyframes moved (indices; the first keyframe never moves: the
  // track starts at 0 s; later: every keyframe after the last one moved goes too), then each frame the move from where
  // they were at the begin (seconds; clamped so each stays g_minSegmentDuration from the keyframes not moved, in their
  // order: the move made is returned), then ended: one undo step, made by its first change (its serial; 0: nothing
  // changed). Something else changing the track meanwhile (a hotkey, an Undo, another track picked) ends it there.
  // TimelineDragSerial: its step's serial once made, while it goes on (the window keeps it: the drag may end so). A
  // drag that changes nothing in the end leaves the Undo and Redo steps as they were. The times stay rising and apart
  // as floats too (a move that would round two together, at large times, is made smaller).
  bool TimelineDragBegin(std::vector<int> const& indices, bool later);
  double TimelineDragTo(double move);
  unsigned TimelineDragEnd();
  void TimelineDragCancel();       // put back where they were, no step
  bool TimelineDragging() const { return m_TimelineDrag; }
  unsigned TimelineDragSerial() const { return m_TimelineDrag && m_TimelineDragStepped ? m_TimelineDragSerial : 0u; }
  // The way to the next of these keyframes; these keyframes deleted (not the first: the others would all move earlier;
  // the list's Delete does that). One undo step each, its serial (0: nothing changed).
  unsigned TimelineSetMove(std::vector<int> const& indices, int interpolation);
  unsigned TimelineDelete(std::vector<int> const& indices);

  // ---- Several cameras (each track one, on the Timeline's clock) and the Camera cuts row (which one is seen when)
  struct TimelineCamera
  {
    std::string Name;
    std::vector<float> Times;   // its keyframes' times
  };
  void TimelineCameras(std::vector<TimelineCamera>& cameras) const;
  // The track the Timeline edits: false while a track plays
  bool TimelineSelectTrack(int index);
  // A new camera: a track named "Camera N" (the lowest N no track has) with one keyframe at the camera's view,
  // selected. Not an undo step; false while a track plays or at the tracks' limit.
  bool TimelineAddCamera(Camera const& camera, std::string& name);
  struct CutsState
  {
    bool Row = false;                       // the row is on the Timeline (without it, no cuts)
    bool On = false;                        // the Timeline plays and previews by them
    std::vector<track_files::Cut> Cuts;     // in time order (track_files::SanitizeCuts' rules)
    float End = 0.f;                        // the last one's end (0 without cuts)
  };
  void TimelineCuts(CutsState& state) const { state = m_CutsNow; }
  // The cuts set as given: one undo step, its serial; 0 while a track plays, when they break SanitizeCuts' rules (it
  // would change them), or when they're the same as now
  unsigned TimelineSetCuts(CutsState const& state);
  // The cuts played from a time (s; at their end or past it, from 0 s): false while a track plays, with no cuts (or the
  // row off), or when a cut's camera has no keyframe (why says which)
  bool PlayCuts(double from, std::string& why);
  bool IsCutsPlaying() { return m_IsPlaying && m_CutsPlaying; }
  float GetCutsEnd() const { return m_CutsNow.End; }
  // For the time-lapse, what plays: the cuts while they play (they can't be changed then; their cuts and end count as
  // its keyframes), else the selected track
  int LapseKeyframes() { return IsCutsPlaying() ? (int)m_CutsNow.Cuts.size() + 1 : GetNodeCount(); }
  double LapseLength() { return IsCutsPlaying() ? (double)m_CutsNow.End : (double)GetTrackLength(); }
  std::string LapseName() { return IsCutsPlaying() ? std::string("Camera cuts") : GetTrackName(); }
  double LapseTime() { return IsCutsPlaying() ? m_CutsTime : m_CurrentTime; }
  // The Timeline's length: the selected track's, or with the cuts on, the longer of it and the cuts' end
  float GetTimelineLength();
  // The cut at a time: its index (-1: none; past the end, the last)
  int CutAt(double time) const;

  // ---- The Looks row (the Timeline; Looks.h): sections that change the VISUALS effects for their length
  struct LooksState
  {
    bool Row = false;                       // the row is on the Timeline (without it, no sections)
    bool On = false;                        // its sections change the effects
    std::vector<looks::Section> Sections;   // its layers, the bottom one first (looks::SanitizeLooks' rules; the top
                                            // one wins: looks::MixAt)
  };
  void TimelineLooks(LooksState& state) const { state = m_LooksNow; }
  // The looks set as given: one undo step, its serial; 0 while a track plays or a keyframe drag goes on, when they
  // break SanitizeLooks' rules (it would change them), or when they're the same as now
  unsigned TimelineSetLooks(LooksState const& state);
  // While the window drags a section or a value: shown in place of the row's own (not a step); null: none. Taken
  // only while fresh (set again within LooksPreviewMs), so one left behind never sticks.
  void TimelineLooksPreview(LooksState const* state);
  static constexpr unsigned LooksPreviewMs = 250;
  // The looks at a Timeline time (none: the row off, no time), for VISUALS (the camera hook, every frame)
  void LookMixAt(double time, looks::Mix& mix);

  // ---- The Timeline's lights (TimelineLights.h): lights of its own, each a row of keys
  struct LightsState
  {
    std::vector<tl_lights::Light> Lights;   // tl_lights::SanitizeLights' rules, each its own Uid
  };
  void TimelineLights(LightsState& state) const { state = m_LightsNow; }
  // An id for a new light (never given before)
  int TimelineNewLightUid() { return m_LightsNextUid++; }
  // The lights set as given: one undo step, its serial; 0 while a track plays or a keyframe drag goes on, when they
  // break SanitizeLights' rules (it would change them), when an id is shared or wasn't given, or when they're the same
  // as now
  unsigned TimelineSetLights(LightsState const& state);
  // While the window drags a key or a value: shown in place of the lights' own (not a step); null: none. Taken only
  // while fresh (set again within LooksPreviewMs)
  void TimelineLightsPreview(LightsState const* state);

  // ---- The Timeline's one file: the CAMERA tab's Save / Save as / Load (kind: track_files::Kind_*)
  bool TimelineAskFile(int kind, bool charactersOnly) { return AskFile(kind, std::wstring(), charactersOnly); }
  // Why the last thing asked, a Save, opened the file window ("": it didn't)
  std::string const& TimelineSaveWhy() const { return m_SaveWhy; }
  struct FileState
  {
    int Busy = -1;                          // track_files::Busy()
    bool Answered = false, Working = false; // track_files::Answered(), Working()
    bool Playing = false;                   // a track plays: no Load
    std::string SaveName;                   // Save's file ("": Save asks for one)
    std::string Note;                       // what the last Save or Load did
    bool NoteIsError = false;
  };
  // The file's state for the buttons; a Load's answer taken first (the menu's thread)
  void TimelineFileState(FileState& state);
  // The lights at a Timeline time handed to the light manager as its fixed lights (no time: off, kept), at most
  // MaxLightSends makes, changes and removals a frame and one a light each LightSendMs; a light gone from here removed
  // there; each sent again every LightRetryMs; the height fog at the time to its pass (the camera hook, every frame)
  void DriveLights(double time);
  static constexpr int MaxLightSends = 4;
  static constexpr unsigned LightSendMs = 33;
  static constexpr unsigned LightRetryMs = 5000;   // a light the manager couldn't make or keep, made again after

private:
  void TimelineDragUnstep();   // a Timeline drag's step taken back (the Undo and Redo steps as before it)
  void CreateTrack();
  void DeleteTrack();

  void PushUndo();       // the selected track's keyframes as they are, before a change
  void SyncShadow();     // after a change made outside the menu (already a step)
  void NoteChanges();    // the menu's changes since last frame: one step for each (a drag is one)
  void StepPathDrag();   // a drag on the path changes them: its undo step, once
  bool NextShot(double endTime);   // a playing sequence's next shot (false: that was the last)
  // The game time a track makes from its start to time (see TakeSeek)
  double GameTimeAt(int track, double time, float sliderSpeed);
  // The same from one time to another, in that many steps (the cuts', see CutsGameTimeAt)
  double GameTimeBetween(int track, double from, double to, float sliderSpeed, int steps);
  void DrawSequenceUI(bool cameraEnabled);
  CatmullRomNode NodeFromCamera(Camera const& camera);
  // A keyframe set from the camera's view (the list's Set from camera): its time, how it moves on, its handles and orbit
  // way kept
  CatmullRomNode NodeSetFromCamera(CatmullRomNode const& node, Camera const& camera);

  // Save / Save as / Load (TrackFiles.cpp, 2026-11-30): the buttons and their note, under the track's row
  void DrawFileRow();
  // Save as (the window), Save (into path, else the file last saved by hand; the window when that would lose a posed
  // character's work: SaveWouldLose) or Load (the window; charactersOnly: only the file's posed characters, put on over
  // their own); false: not asked (said in the note)
  bool AskFile(int kind, std::wstring const& path = std::wstring(), bool charactersOnly = false);
  void TakeFileAnswer();
  void HandleFileAnswer(track_files::Answer& answer);
  // Every track, the shot sequence, the Keyframe options and the Timeline's rows, as a file holds them; the posed
  // characters given (moved in), else gathered (pose_editor::TimelineCharacters)
  std::shared_ptr<track_files::File> MakeFile(std::vector<pose_keys::File>* characters = nullptr);
  // A posed character as a file holds it: its held id (0: no one posed holds that work)
  struct FileCharacter
  {
    std::string Label;
    int Id = 0;
  };
  // Save's file holds characters that MakeFile just didn't gather: the words for it ("": none)
  std::string SaveWouldLose() const;
  // Save's own file was loaded: who holds its characters' work now (ids: where each was put)
  void SaveFileLoaded(std::wstring const& path, std::vector<pose_keys::File> const& characters,
    std::vector<int> const& ids);
  bool SameAsFile(track_files::File const& file);
  // Only the track the tools start with, never touched: one track of its own name ("Track #N"), no keyframes, no
  // undo steps, no shots. A load takes its place; anything else, a load adds to.
  bool IsUntouchedStart();
  // A file's tracks in place of the untouched start (its Keyframe options set, its file Save's), or added after these
  // (yours kept, the differences said; the selected track as it was); false when that would pass the limits
  // (TrackFiles.h), nothing changed. What it did in said.
  bool AddFromFile(track_files::File& file, track_files::Notes const& notes, std::wstring const& path, std::string& said);
  std::string UniqueTrackName(std::string const& name, std::set<std::string>& taken);

  void UpdateNameList();

private:
  bool m_IsPlaying;
  bool m_IsPaused{ false }; // only means something while playing

  bool m_LockRotation;
  bool m_LockFieldOfView;
  bool m_LockMotionBlur{ true };
  bool m_LockTimeOfDay{ false }; // Off by default: the clock keeps running while keyframes are added
  bool m_LockShake{ false };     // the keyframes' shake strength (off: the menu's own)
  bool m_LockGameSpeed{ false }; // the keyframes' game speed (off: Game speed's own)

  struct UndoStep
  {
    int Track;
    std::vector<CatmullRomNode> Nodes;
    unsigned Serial = 0;   // which change it undoes (or redoes): the same number through Undo and Redo (2026-11-30)
    bool IsCuts = false;   // a step of the camera cuts: Cuts holds them as they were; Track -1, no Nodes
    CutsState Cuts;
    bool IsLooks = false;  // a step of the Looks row: Looks holds it as it was; Track -1, no Nodes
    LooksState Looks;
    bool IsLights = false; // a step of the lights: Lights holds them as they were; Track -1, no Nodes
    LightsState Lights;
  };
  static UndoStep LooksStep(unsigned serial, LooksState const& looks)
  {
    UndoStep step{ -1, {}, serial };
    step.IsLooks = true;
    step.Looks = looks;
    return step;
  }
  static UndoStep LightsStep(unsigned serial, LightsState const& lights)
  {
    UndoStep step{ -1, {}, serial };
    step.IsLights = true;
    step.Lights = lights;
    return step;
  }
  std::vector<UndoStep> m_Undo, m_Redo;
  unsigned m_NextSerial{ 1 };
  // The Timeline window's drag (TimelineDragBegin): the keyframes as they were, those moved, the move's limits
  bool m_TimelineDrag{ false };
  bool m_TimelineDragStepped{ false };
  int m_TimelineDragTrack{ -1 };
  unsigned m_TimelineDragSerial{ 0 };
  std::vector<CatmullRomNode> m_TimelineDragBefore;
  std::vector<int> m_TimelineDragMoved;
  std::vector<char> m_TimelineDragMask;      // (the same as a mask over the keyframes)
  std::vector<int> m_TimelineDragEdges;      // the moved ones beside one not moved: i, for the pair i - 1, i
  double m_TimelineDragLow{ 0.0 }, m_TimelineDragHigh{ 0.0 };
  std::vector<UndoStep> m_TimelineDragRedo;   // the Redo steps its step cleared, and the oldest Undo step the cap
  bool m_TimelineDragHadFront{ false };        // dropped then: put back if its step goes (it changed nothing)
  UndoStep m_TimelineDragFront{};
  // A value box's drag the same way: its step, what that cleared and dropped, the keyframe picked before it
  unsigned m_ValueStep{ 0 };
  std::vector<UndoStep> m_ValueRedo, m_ValueFront;
  int m_ValuePicked{ -1 };
  std::vector<CatmullRomNode> m_Shadow;  // the selected track's keyframes as the menu last saw them
  int m_ShadowTrack{ -1 };
  bool m_Changing{ false };              // a change in the menu is going on (a drag): one step for all of it
  // A drag on the drawn path: the keyframes as they were before it (its undo step)
  bool m_PathDragging{ false };
  bool m_PathDragStepped{ false };
  int m_PathDragTrack{ -1 };
  std::vector<CatmullRomNode> m_PathDragBefore;
  int m_PickedKeyframe{ -1 };            // picked on the drawn path, in m_PickedTrack
  int m_PickedTrack{ -1 };
  int m_PickedCount{ 0 };                // its keyframes then
  int m_OpenPicked{ -1 };                // its row in the list opens once
  std::vector<OrbitRequest> m_OrbitRequests;
  bool m_PreviewOnPath{ false };
  bool m_PreviewHeld{ false };            // a keyframe changed in the list this frame, with the preview on
  double m_PreviewHeldTime{ 0.0 };        // its time
  bool m_OrbitFocusKnown{ false };
  bool m_LiveFocusOk{ false };
  DirectX::XMFLOAT3 m_LiveFocus{};
  float m_LiveBaseYaw{ 0.f };
  // The orbit searches' results by keyframe, for m_OrbitNotesTrack while it
  // has m_OrbitNotesCount keyframes (else they'd be other keyframes' now)
  std::map<int, std::string> m_OrbitNotes;
  int m_OrbitNotesTrack{ -1 };
  int m_OrbitNotesCount{ 0 };

  CutsState m_CutsNow;                   // the Timeline's camera cuts
  bool m_CutsPlaying{ false };           // the cuts play (m_IsPlaying too): their clock
  double m_CutsTime{ 0.0 };
  bool m_SoughtCuts{ false };            // where it was sent: the cuts' clock
  LooksState m_LooksNow;                 // the Timeline's Looks row
  bool m_LooksPreviewed{ false };        // the window's preview (TimelineLooksPreview), and when it was set
  LooksState m_LooksPreview;
  unsigned long long m_LooksPreviewTick{ 0 };
  LightsState m_LightsNow;               // the Timeline's lights
  int m_LightsNextUid{ 1 };
  bool m_LightsPreviewed{ false };       // the window's preview (TimelineLightsPreview), and when it was set
  LightsState m_LightsPreview;
  unsigned long long m_LightsPreviewTick{ 0 };
  // What DriveLights made and sent: a Timeline light's fixed light, its settings as last sent and when
  struct LightSent
  {
    int Uid = 0;
    int Type = 0;
    int Id = 0;                          // the light manager's
    tl_lights::State Sent;
    unsigned long long SentAt = 0;
  };
  std::vector<LightSent> m_LightsSent;
  std::vector<std::pair<int, unsigned long long>> m_LightsTried;   // a light the manager couldn't make or keep, and when
  size_t m_LightsTurn{ 0 };                  // the light the next frame's sends start from
  // A step forward of a playing track's time (the playback speed, or manual play's keys)
  double TimeStep(double dt, bool ignoreManual);
  // The selected track at a time (clamped into it; one keyframe: that one), as it plays, nothing changed but its
  // segment (at least one keyframe)
  CatmullRomNode SampleSelected(double time);
  // The game time the cuts make from 0 s to time (see TakeSeek)
  double CutsGameTimeAt(double time, float sliderSpeed);

  std::vector<int> m_Sequence;           // the shots: track indices
  bool m_SequencePlaying{ false };
  bool m_SequenceOnKey{ false };         // the play key plays the sequence
  size_t m_SequencePos{ 0 };
  double m_SequenceOffset{ 0.0 };        // the earlier shots' length (for a replay playing along)
  bool m_Cut{ false };
  bool m_ManualPlay;
  float m_PlaybackSpeed;   // 1.0 = node durations in real time
  float m_DefaultDuration; // Seconds between new nodes
  int m_DefaultInterpolation; // KeyframeInterpolation for new nodes

  unsigned int m_CurrentNode;
  double m_CurrentTime;
  bool m_Sought{ false };   // Seek since the last TakeSeek
  double m_SoughtTime{ 0 };
  int m_SoughtTrack{ 0 };            // where it was sent: the track, its time, the sequence's shot
  double m_SoughtLocal{ 0 };
  bool m_SoughtSequence{ false };
  size_t m_SoughtSequencePos{ 0 };

  std::vector<CameraTrack> m_Tracks;
  int m_SelectedTrack;

  std::vector<const char*> m_TrackNames;
  int m_RunningId;

  // Properties' Name box: the camera's name before it's typed in
  std::string m_NameBefore;
  int m_NameTrack{ -1 };

  // Save / Load (DrawFileRow) and the autosave (AutosaveTick)
  std::wstring m_SaveTarget;             // Save writes here: the file last saved by hand (Save as, Save)
  std::vector<FileCharacter> m_SaveHolds;     // m_SaveTarget's posed characters
  std::vector<FileCharacter> m_SavingHolds;   // ... the file being saved's
  std::vector<FileCharacter> m_MadeHolds;     // ... MakeFile's last gathering's
  std::string m_SaveWhy;                 // why Save opened the file window
  std::wstring m_LoadedFrom;             // the file last loaded (the file window starts there)
  std::string m_FileNote;                // what the last Save or Load did, under the buttons
  bool m_FileNoteIsError{ false };       // it failed: drawn orange (2026-11-30)
  bool m_LoadCharactersOnly{ false };    // the Load asked takes only the file's posed characters
  std::string m_RecoveredNote;           // what an earlier run's left tracks became, on its own line until the next
                                         // Save or Load (0.4)
  std::shared_ptr<track_files::File> m_AutosaveLast;   // what the last autosave was asked to write
  unsigned long long m_AutosaveCheckAt{ 0 };           // GetTickCount64: the next check
  bool m_AutosaveSaid{ false };          // its first write said in CT.log
  bool m_AutosaveFailing{ false };       // its last write failed (said once a reason, and under the buttons)
  std::string m_AutosaveName;            // this game run's autosave file's name, once written
  std::string m_AutosaveError;           // why the last write failed

public:
  TrackPlayer(TrackPlayer const&) = delete;
  void operator=(TrackPlayer const&) = delete;

};
