#pragma once

// GAME > Pose window's spawns (2026-11-22, PoseSpawn.h): zones of the city's zone streamers kept loaded for them, as
// the real Shard's zone is (GAME > Districts): a kind whose spawners live only in a zone that isn't loaded ("Bring its
// zone in"), and that zone kept in while a spawn made from it lives. Defined in CameraManager.cpp, with its streaming
// foci (FocusPoseFirst, MaxPoseFoci): each zone a focus at a point inside it, for its own streamer only, ranked and
// kept like the Shard's; none while Faith isn't spawned (a loading screen, a respawn), as for every focus of the
// tools'. A zone is found by its bundle name in that streamer's data (the Shard's is "55" in the buildings' streamer),
// at run time: a name the streamer doesn't have is Zone_NotFound, never another zone.
namespace pose_zones
{
  enum Layer { Layer_Props = 0, Layer_Buildings = 1 };
  enum State { Zone_NotWanted = 0, Zone_Asked, Zone_In, Zone_NotFound };
  const int MaxZones = 100;   // the array size (the streaming's own gates decide what comes in and stays)

  // Any thread. Want: that zone (its bundle name, e.g. "189") of that layer kept in for key (the asker's own, not 0);
  // false when MaxZones are wanted already (by other keys). Release: let go of key's. StateOf: what the camera's
  // update last found for key (Zone_NotWanted when key wants none); a zone held back by the streaming's limits stays
  // Zone_Asked, and one taken away near them goes from Zone_In back to Zone_Asked.
  bool Want(int key, char const* zone, int layer);
  void Release(int key);
  int StateOf(int key);
  // FocusIn: key's zone focus is in its streamer's list now (the zone is held by the tools, not only by Faith's own
  // streaming); StreamingPaused: the tools' foci are let go now (Faith isn't spawned: dead or loading), as the camera's
  // zone streamer update last found (any thread)
  bool FocusIn(int key);
  bool StreamingPaused();
}
