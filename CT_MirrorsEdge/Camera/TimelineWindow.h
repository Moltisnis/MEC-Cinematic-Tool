#pragma once

namespace tl_lights { struct State; }

// The Timeline window (2026-11-30; Research_Sequencer_UX_2026-11-30.md, Phase 1a, first part): the camera track's
// keyframes on one time ruler, with a playhead, to drag along the time, zoom and pan. Its first part shows the
// selected camera track (and, as values, the field of view, time of day, game speed, shake and motion blur its
// keyframes keep, for the ones the track sets); the posed characters', voices', clips' and the replay's rows come in
// its second part: those are shown, read-only, under the camera's (2026-11-30).
//
// The playhead previews: with the camera on, no track playing and two keyframes or more, the pink camera on the
// track's drawn path shows the camera's place at its time (CameraManager::DrawTrackPath); nothing takes the camera.
// Posed characters on the track's clock are given its time too while this window is open, the menu shown or not,
// with the camera on (CameraManager::OnCameraUpdate, PoseTrackTime, FollowTrackTime): it holds their time from the
// moment it opens (2a.1, the user's choice); a shot sequence's end leaves them where it stopped (SequencePlays), and
// the playhead clamped into a shorter track leaves them where they were (2a.2, the user's "Keep them in place").
// The Pose window says it's this playhead's, and their voices stay silent while it moves (second part, 2026-11-30).
// Play plays this track from the playhead
// (not the shot sequence), and the playhead follows it.
//
// (2026-12-01, Sequencer 2c.1) Each posed character also has an Animation row, as UE5's Animation track: sections of
// clips in the track's time, edited here (moved, trimmed, looped, sped up by an edge with Ctrl, eased by their top
// corners, split, deleted; their properties in a popup; added by the "+" by the row's name), crossfading where they
// overlap. Its pose (pose_editor's PoseAnimTrack.inl) is the character's base on the track's clock, as keyframes are.
// The toolbar's Undo / Redo take the camera's steps made here and the rows' steps, the newest first.
namespace timeline
{
  // The replay's row (CameraManager::TimelineReplay): the loaded recording in the camera track's time
  struct ReplayRow
  {
    bool Has = false;          // a recording is loaded (not one being recorded)
    bool Along = false;        // it plays along with the camera track (REPLAY tab)
    bool Playing = false;      // it plays now
    bool GameTime = false;     // it follows the game's time (Replays at this speed), which isn't the track's now
                               // (frozen, another game speed, or the track setting it): its place in the track's time
                               // is near
    bool Loop = false;         // it loops (REPLAY tab): again every Length
    double Length = 0.0;       // track s
    double Now = 0.0;          // where it is, while it plays (track s)
  };

  // UI::Draw, with the menu open (the render thread), after the Pose window
  void DrawWindow();
  // A press away from a value box being typed in sets it, before anything takes the press (the menu's thread, after
  // NewFrame)
  void EndTyping();
  // The CAMERA tab's Timeline button
  void SetOpen(bool open);
  bool IsOpen();
  // The playhead's time while it previews (the window drawn within the last second, no track playing): false when it
  // doesn't. Any thread (the game thread's posed characters).
  bool PreviewTime(double& time);
  // The same, for the camera's overlay: drawn this ImGui frame or the one before (a slow frame doesn't end it). The
  // render thread only.
  bool PreviewDrawn(double& time);
  // For posed characters on the track's clock when no track plays, with the camera on: the playhead's time while this
  // window is open (drawn last with its track holding two keyframes or more; the menu shown or not), else -1 (none).
  // Kept elsewhere (2a.1, 2a.2: where a shot sequence stopped, or where they were when the playhead was clamped into
  // a shorter track), they stay at that time: the playhead is put there first when the track shown (shownTrack,
  // shownLength long) can take it (a sequence's first shot's on its own track; a clamped playhead's on any track long
  // enough); else that time is given, with kept (pose_editor::TrackKept: why), until the playhead is moved. The game
  // thread (CameraManager::OnCameraUpdate; 2026-11-30).
  double PoseTrackTime(int shownTrack, double shownLength, int& kept);
  // A single track playing (not a shot sequence), with the camera on: the playhead follows it while this window is
  // open, the menu shown or not, so posed characters stay where it stops. The game thread
  // (CameraManager::OnCameraUpdate).
  void FollowTrackTime(double time);
  // A shot sequence playing, with the camera on (the game thread): the playhead doesn't follow it (its time counts the
  // shots before the one it's on: no track's ruler has it but its first shot's). Its time now, the time in that shot
  // and that shot's track, for where it stops (PoseTrackTime; 2a.1).
  void SequencePlays(double time, double shotTime, int shotTrack);
  // The window is in front with keyframes or sections picked, within 250 ms of its Delete, Ctrl+Z or Ctrl+Y, or after
  // its Delete of sections, Undo or Redo with the mouse over it (drawn within the last 250 ms): the track's delete,
  // undo and redo keys wait (CameraManager::HotkeyUpdate). Its own menus and lists count as the window; a click
  // outside them and the window lets the keys go, until one on them. Any thread.
  bool HoldsTrackKeys();
  // The window's Delete would delete the sections picked, or it deleted sections or did a Ctrl+Z / Ctrl+Y within 250
  // ms (drawn within the last 250 ms): the Freeze time key waits when it's Delete (CameraManager::HotkeyUpdate). Any
  // thread.
  bool HoldsDeleteKey();
  // Ctrl is down and the window takes it (drawn within the last 250 ms): the mouse on a section's start or end (Ctrl +
  // it: the play rate), a play-rate drag, Ctrl gone down then (until let go), or gone down while it holds the track's
  // keys with the mouse over it (300 ms, or until let go once Ctrl+Z / Ctrl+Y, the mouse on an edge or a play-rate
  // drag uses it here; Ctrl+Z / Ctrl+Y here take it too). The camera's Move down waits then when it's Ctrl
  // (CameraManager::UpdateInput, TrackPlayer's manual play). Any thread.
  bool HoldsCtrl();
  // A fog key's settings without its On, its tips shown (VISUALS > Exponential height fog). The UI thread
  void FogSettings(tl_lights::State& s);
}
