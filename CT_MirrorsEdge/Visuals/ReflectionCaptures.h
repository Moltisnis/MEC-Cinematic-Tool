#pragma once

// GAME > Detail > Reflections (2026-11-22; Research_Cubemaps_2026-11-22.md in the project root).
//
// The game keeps 32 reflection cubemaps (a fixed cube array, 0x1436E6260) for the reflection volumes that rank
// highest around the camera, and captures them one volume at a time: one face every second frame
// (LocalIBLMaxFaceCapture 1, PBRLocalIBLAcquisitionFrequency 2), its mips filtered the frame after the sixth, so
// 12 frames a volume and about 384 for all 32. A volume new to the camera shows no reflection until it's captured. The
// tools can have the game capture a whole cubemap each of those frames instead (the faces-a-frame cave,
// util::hooks::SetReflectionCatchUp): 2 frames a volume, the same work a capture always is, sooner.
//
// Modes: the game's pace; faster after a change (the default: after a camera cut, after the tools' changes to the
// light, and from the menu's button; the time of day's own catch-up asks for it too, see VisualsManager); always faster.
namespace reflection_captures
{
  enum Mode { Mode_Game = 0, Mode_AfterChange = 1, Mode_Always = 2, Mode_Count = 3 };
  void SetMode(int mode);   // any thread (the config, the menu)
  int GetMode();

  // Every frame from the camera update (CameraManager::OnCameraUpdate, the main render view only), with the main
  // view's place for the frame (the free camera's while it's on, else the game's camera): a jump of more than
  // CutDistance in a frame is a cut, and the captures go faster until the round of captures it brings is done. While
  // the level has paused the reflections, the captures count as done.
  void FrameUpdate(float x, float y, float z);

  // The tools changed what the reflections show (VisualsManager: the light changed in VISUALS, the menu's button):
  // the captures this brings go faster too (in Mode_AfterChange). Any thread.
  void AskFastRound();

  // The game is capturing a reflection volume now (any GPU's channel). False when it can't be read. Any thread.
  bool CaptureRunning();
  // The level has paused the game's reflection updates (its LocalIBLPauseRefreshes, set by a
  // ClientReflectionVolumeControlEntity): no capture finishes meanwhile. Any thread.
  bool UpdatesPausedByLevel();

  // GAME tab, Detail: the mode and a button that has every reflection captured again. True when the mode changed.
  bool DrawUI();
}
