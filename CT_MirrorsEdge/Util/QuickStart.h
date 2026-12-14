#pragma once
#include <Windows.h>

// Quick start (testing only, 2026-11-22): [Debug] QuickStart = true in Cinematic Tools\config.ini. Not in the menu
// and off by default; while it's off nothing here is made or done.
//
// From the game's start into play by the game's own steps, once per game start:
// - the start-up intro movie (the loading screen's "loadscreen-intro-movie") is ended the way it ends by itself
//   (a UINetworkStopVideoMessage to the client's message manager: the UI system's natural-end stop), so the game
//   goes on to its own automatic continue of the save;
// - the "continue" screen after the city has loaded (the game paused, PamplonaGamePausedMessage) gets a key press,
//   made inside the game (the game's keyboard device's own key event, on the window's thread, as a real key from
//   raw input), so no other program ever gets a key.
// Every step is checked against the game's code first, done at most a few times, and logged; it gives up after a
// few minutes. Normal starts (the switch off) are unchanged.
namespace quick_start
{
  // From Main::Initialize: on or off for this game start (read from config.ini there)
  void Init(bool on);
  bool IsOn();
  // From the camera hook (CameraManager::OnCameraUpdate, the game's main thread); every frame, it does its work at
  // most every 30 ms
  void ClientUpdate();
  // From the tools' window procedure (the game window's thread): true when the message was the quick start's own
  // key press (then the window procedure returns 0)
  bool OnWindowMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
}
