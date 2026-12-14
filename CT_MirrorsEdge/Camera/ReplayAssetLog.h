#pragma once
#include <d3d11.h>
#include <string>
#include <vector>

// What the replay's recording had loaded and drawn, and what's missing when
// it plays (2026-10-27; the user: "log every mesh / model that loads during
// the mission loading and check what misses on the replay", "and texture").
// While it records: every mesh that comes into or goes out of the game's
// mesh table (with its time, and whether a loading screen was up), every
// texture the game makes, and which meshes its G-buffer pass draws with which
// textures. While it plays: the same draws, the game's and the replay's own.
// When playback stops: the meshes drawn while recording at the times played
// that weren't drawn then, and those drawn with other textures. All of it in
// Cinematic Tools\ReplayAssets.log, the totals in CT.log. See the .cpp.
namespace replay_assetlog
{
  // Game thread, every frame: what the replay does (0 nothing, 1 records,
  // 2 plays), its clock (the recording's time), a loading screen up
  void Update(int mode, double clock, bool loading);
  // Render thread, each Present: the device's CreateTexture2D hooked once;
  // the frame's draws handed over
  void Present(ID3D11Device* pDevice);
  // Render thread, from the replay's draw hooks: a draw of the game's (only
  // those in its main G-buffer pass, in a sampled frame, are looked at); and
  // one of the replay's own there (ReplayGameDraws)
  void OnDraw(ID3D11DeviceContext* pContext, UINT indexCount, UINT startIndex);
  void OnReplayDraw(ID3D11Buffer* vb, UINT startIndex, UINT indexCount, ID3D11ShaderResourceView* const* views, int count);
  // The missions running while it recorded (their names), for a saved
  // recording; a loaded one's put back
  std::vector<std::string> RecordedMissions();
  void SetRecordedMissions(std::vector<std::string> const& names);
  // The REPLAY tick "The mission's world from the game (test)": while a
  // recording of a mission plays, the game is asked to stream that mission's
  // world in (see the .cpp's mission's world)
  bool MissionWorld();
  void SetMissionWorld(bool on);
  // Game thread, each frame: where the real Faith (her soldier) is, and how
  // far she is from the recording's own path (FLT_MAX: no path); for the
  // mission's world's guards
  void SetFaithPlace(bool known, float const* place, float routeClearance);
  // Server update thread (FaithOutfit's Server::update hook), before each
  // server frame
  void ServerUpdate();
  // The missions now, read only (2026-11-22, for story_reads, the Pose
  // window's story guards): each mission entity seen by the hooks above, its
  // name, whether it runs (+ 0x11F), its start or stop step (+ 0x124, 0
  // none), its mission index (its asset's + 0x40, -1 not read), its world's
  // and its approach world's ServerSubLevelEntity (the + 0xD0 / + 0xD8
  // links, 0 none). Any thread; the count filled
  struct MissionNow
  {
    __int64 Entity;
    char Name[96];
    bool Running;
    int Step;
    int Index;
    __int64 SubLevel, PreSubLevel;
  };
  int MissionsNow(MissionNow* out, int most);
  bool MissionsHooked();

  // The Pose window's mission world (2026-11-23, route W: Flicker_NotOffered_2026-11-23\design_notoffered.md section 4,
  // read_notoffered-world.md sections 1.4 / 1.5, Spawn_All_2026-11-22\decompile_design_2026-11-22.md section 3; the
  // .cpp's "The Pose window's mission world" says how). A kind only its mission's world makes (pose_spawn_catalog::
  // Worlds: Drone Works', for Scientist 01 (woman) and the Protector dummy) is spawned by bringing that world in: the
  // mission entity's own 0x143A7A0A0(entity, true) on the server's thread, as the replay's mission world asks, only
  // while its gates pass; its spawners fenced from the replay, KSEC in the streets and plain spawns; let go by the plain
  // StreamOut event alone (never 0x143A7A0A0(entity, false): it writes 3 mission fields). One world at a time. Not
  // tried in game.
  enum { PoseWorld_None, PoseWorld_Asked, PoseWorld_In, PoseWorld_Going, PoseWorld_Refused, PoseWorld_Lost,
    PoseWorld_GameOwn };
  // Its code as the tools know it (any thread): the missions hooked, 0x143A7A0A0's 40 bytes and the game's mission
  // update list as read, the worlds' event code (Util/Hooks.cpp), the progression and sub-level reads (StoryReads.h)
  bool PoseWorldsAvailable();
  // Any thread (the Pose window's spawns, under their list's lock): a spawn's use of that world (Worlds[].Mission) on
  // or off; the users after (-1: not one of the catalog's worlds). cycle: the want's cycle, bumped each time the users
  // go from 0 to 1 (a spawn reads the world for its own cycle)
  int WantPoseWorld(char const* mission, bool on, int* cycle = nullptr);
  // Any thread: that world as it concerns a want of that cycle (PoseWorld_...), why (Refused, Lost, GameOwn, Going: the
  // reason; None: what it waits for, or ""), when it came in (In). Another cycle's refusal, loss or let-go reads None
  // (decided again once it's out), another's Asked or In reads Asked (shared at the server's next pass)
  int PoseWorldNow(char const* mission, int cycle, char* why, size_t whySize, ULONGLONG* inAt = nullptr);
  // Server update thread, while it's in and its spawner fence closed: its own spawners of that kind (the fence's, by the
  // hooks' latest notes: on, with room, no stand-in asked of them; still in the fence now, not kept there unread at its
  // close), how many written; -1 in, its fence not closed yet
  int PoseWorldSpawners(char const* mission, char const* templateName, __int64* out, int most);
  // Server update thread, while held in: may route W ask its own spawner now: 0 yes (its StreamOut wouldn't save), 1 it
  // would, -1 no (not read, not in, its mission starting or running), -2 its mission not read now; why: a clause
  int PoseWorldStreamOutSaves(char const* mission, char* why, size_t whySize);
  // Server update thread, just before a route W ask's Spawn (Util/Hooks.cpp): the same gate for the world held now, 0
  // the Spawn may go; why: a whole clause
  int PoseWorldSendCheck(char* why, size_t whySize);
  // Server update thread, right after a route W ask: its spawner and its + 0xF4 noted for this stream-in (a warning if
  // the world becomes the game's with that count spent)
  void PoseWorldAskedOf(__int64 spawner, char const* templateName);
  // The camera's thread, each frame (pose_editor::Update): where the real Faith is (her soldier's place, as the Pose
  // window's "next to Faith" reads it); a place more than 2 s old counts as not known
  void SetPoseFaithPlace(bool known, float const* place);
}

// Util/Hooks.cpp's side of the Pose window's mission world (2026-11-23; defined there, declared here: Util/Util.h isn't
// this build's file to change). The spawner fence (Hooks.cpp's "The spawner fence": opened at the world's ask, closed
// once it's in to the spawners of the world's templates whose place (their data's BlueprintTransform) is within reach
// of centre (its streaming sphere's radius and padding) and to its known spawners (FenceSpawner: data template and
// place, the catalog's), dropped at its let-go; the fenced spawners skipped by the others' choices; the close returns
// how many it keeps, dropped: how many it let go, unread: how many of those kept were kept as their data or place
// couldn't be read, a place 0 0 0 or not a number counting as not read; IsInFenceRead: in it and not one of those), the
// plain stream event to
// a ServerSubLevelEntity through SendWorldEvents (server thread), the game's job queue now, and when the last time jump
// was noted (0 none; noted only with [Debug] Diagnostics on)
namespace util
{
  namespace hooks
  {
    struct FenceSpawner
    {
      char const* Template;
      float Place[3];
    };
    void OpenSpawnerFence(int key);
    int CloseSpawnerFence(int key, char const* const* templates, int count, float const* centre, float reach,
      FenceSpawner const* known, int knownCount, int* dropped = nullptr, int* unread = nullptr);
    void DropSpawnerFence(int key);
    int SpawnerFenceSize(int key);
    int FencedSpawnersOfTemplate(int key, char const* templateName, __int64* out, int most);
    bool IsInFence(int key, __int64 spawner);
    bool IsInFenceRead(int key, __int64 spawner);
    bool SendSubLevelStream(__int64 subEntity, bool in);
    bool JobQueueNow(int& count, int& room);
    // Whether the tools' hook for a full job queue went in (JobQueueFull)
    bool JobQueueGuardOn();
    ULONGLONG LastTimeJumpAt();
  }
}
