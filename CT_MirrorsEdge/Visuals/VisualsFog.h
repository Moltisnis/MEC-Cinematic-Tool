#pragma once
#include <string>

class INIReader;
namespace tl_lights { struct State; }

// VISUALS > Exponential height fog: the Timeline's height fog and its volumetric part without a track, with a fog
// key's settings (timeline::FogSettings). TrackPlayer::DriveLights sends it to the fog passes every frame the Timeline
// drives no fog of its own (no fog row on, or no track playing or previewed). Its settings are saved in the config's
// [HeightFog]; its On isn't (off at each start).
namespace visfog
{
  // The UI thread, in the VISUALS tab (not under the visuals manager's lock)
  void DrawUI();
  // Its settings now; false: off. Any thread
  bool Get(tl_lights::State& out);
  // TrackPlayer, every frame: the Timeline's fog row drives the fog, this one unused (said in the section). Any thread
  void NoteTimelineDrives(bool drives);
  void ReadConfig(INIReader* pReader);
  std::string GetConfig();
}
