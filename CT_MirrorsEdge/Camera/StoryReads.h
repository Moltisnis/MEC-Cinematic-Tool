#pragma once

#include <Windows.h>

// The story's state and the missions' worlds, read only (2026-11-22; Research_Pose_Editor section 42,
// Spawn_All_2026-11-22\decompile_design_2026-11-22.md section 1). No game call, no hook: pure memory reads inside __try,
// byte-checked first, on the server's update thread.
// - The progression flags: the server's live progression manager [0x14257C9D8] (vtable 0x141C64B90), one hash map from a
//   flag's NameHash to a node (its value at + 0x18), walked as the game's own lookup 0x1439DA880 walks it, only while its
//   lock (+ 0x78) is free and the save is applied (load state + 0x2B8 == 3). Only Read_Value is a read value (the game
//   reads an absent flag as 0; the tools say "absent").
// - A sub-level's phase: a ServerSubLevelEntity (vtable 0x141B47BC0) and its sub-level object (+ 0x58, vtable 0x141B42E38):
//   out, asked, its bundle loading, being made, in, going - as the game's own tests 0x143363E60 / 0x1432F37E0 read them;
//   going also while its world is still attached (+ 0x120 bit 0) with its object let go (a stream-out under way).
// - The missions now (replay_assetlog's mission entities): which runs (+ 0x11F), which is being started or stopped
//   (+ 0x124), and the phase of each one's world and approach world.
// Logged once a level while the Spawn list watches; StoryPlaceClear (2026-11-23) is the Pose window's guard on story
// people's places, MissionWorldClear (2026-11-24) its check of one mission for a story place's let-go (the mission
// worlds' own guards: a later build).
namespace story_reads
{
  enum { Read_Value, Read_Absent, Read_NoManager, Read_Layout, Read_Busy, Read_NotLoaded, Read_Fault, Read_WrongThread,
    Read_Few, Read_NotChecked };
  enum { Phase_Out, Phase_Asked, Phase_Bundle, Phase_Making, Phase_In, Phase_Going, Phase_Unknown };

  // Its byte checks (pose_spawn::Init)
  void Init();
  bool ProgressionKnown();
  bool SubLevelsKnown();
  // Server update thread only (the one ServerUpdate saw): a flag's value by its NameHash
  int ReadFlag(unsigned nameHash, int* value);
  int SubLevelPhase(__int64 subEntity, char* bundle, size_t bundleSize);
  char const* StatusText(int status);
  char const* PhaseText(int phase);
  // Server update thread, each update: its thread noted; the story flags and the missions logged once a level while the
  // Spawn list watches (and on a change with Diagnostics on)
  void ServerUpdate(bool watched);

  // The last reads, for the menu (any thread). The flags: the 15 of 2026-11-22, then in this order: GoldCompleted_Kingdom
  // Debriefing 1554920481, GoldCompleted_Birdman's Route 1225801413, Birdman's Route_SceneDone 353198070,
  // GoldCompleted_Kingdom 964557594, GoldCompleted_Reunion 3363692723, GoldCompleted_Release 3355076830,
  // GoldCompleted_Vive La Resistance Debriefing 1508781966, GoldCompleted_Payback 2531634740
  const int StoryFlagCount = 23;
  struct Summary
  {
    bool Known;                       // the progression code as read
    int Status;                       // of the last whole read (Read_Value: the table read)
    int LoadState;
    int FlagStatus[StoryFlagCount];
    int FlagValue[StoryFlagCount];
    int Missions;                     // mission entities seen
    int Running;                      // 1 one runs, 0 none, -1 not read
    char RunningName[96];
    int Stepping;                     // missions being started or stopped
    int WorldsIn;                     // mission worlds not out (-1 not read)
    char WorldIn[160];                // the first of them: "Name (its world, in)"
    ULONGLONG At;
  };
  bool Cached(Summary& out);
  char const* StoryFlagName(int index);
  unsigned StoryFlagHash(int index);
  int StoryFlagIndex(unsigned hash);   // its index in the table, -1 none (for the menu's Cached reads)

  // Server update thread only: whether a story place's people can be brought in now: 1 clear, 0 not (why: the reason
  // for the user), -1 not readable now (why: what couldn't be read). missions: the place's linked missions by their
  // MissionName (as replay_assetlog::MissionNow.Name has them, case-blind).
  // - -1 at once: not on the server's thread, the sub-level code not as known, the missions not hooked, no mission
  //   entities seen (or the list full: 256).
  // - 0: any mission runs (+ 0x11F) or is being started or stopped (+ 0x124 != 0); Generated_ActiveMission != 0; a listed
  //   mission's world or approach world not out (asked, its bundle loading, being made, in, going).
  // - -1: Generated_ActiveMission not a read value (busy, absent, not checked); a listed name no mission entity has
  //   (logged once a level); a listed world not readable. A 0 found after one of these answers first.
  // - Otherwise 1 (why: what was read). Reads only, as ServerUpdate's; nothing logged but the names not found.
  int StoryPlaceClear(char const* const* missions, int count, char* why, size_t whySize);
  // Server update thread only (2026-11-24): one mission judged by itself, whatever the other missions do (a story
  // place whose trigger's OnLeave also sends an event into that mission's world: pose_spawn_catalog::Sets[].
  // LetGoMission), by its MissionName (case-blind), with StoryPlaceClear's reads of a listed mission:
  // - -1 at once: not on the server's thread, the sub-level code not as known, the missions not hooked, no mission
  //   entities seen (or the list full: 256), no mission entity of that name.
  // - 0 (why: what was read): its mission entity runs (+ 0x11F) or is being started or stopped (+ 0x124 != 0);
  //   Generated_ActiveMission is its index; its world or approach world isn't out (asked, its bundle loading, being
  //   made, in, going; a link of 0 skipped).
  // - -1: Generated_ActiveMission not a read value (busy, absent, not checked); a world of it not readable. A 0 found
  //   after one of these answers first.
  // - Otherwise 1 (why: what was read). Reads only; nothing logged.
  int MissionWorldClear(char const* mission, char* why, size_t whySize);
}
