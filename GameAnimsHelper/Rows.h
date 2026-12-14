#pragma once
// GameAnimsHelper: what a reading keeps of each animation bank while it streams through it, and the end of the run
// (the Game animations design, GameAnims_2026-11-25\design_round\final.md, 4.6 and 4.8): the DOF map, each clip's
// channel names and roles, controller -> animation, the rows' statuses, kinds, groups and duplicate numbers, and the
// index's banks, rows and lists (into a game_anims_cache::IndexWriter). No Windows here: the tests build it alone.
//
// Choices the design leaves open, taken from the Python reference the install tests compare with (ref\ref_dump.py):
//   - status, in this order: BankFailed (its own bank, or the bank its animation is in, couldn't be read);
//     DecodeFailed (a controller field the row needs couldn't be read); BankFailed (its animation is in no bank read,
//     and a bank it could be in couldn't be read); NoData; NotYetCurv; DecodeFailed (the clip failed its checks, or its
//     controller's frame rate isn't one the DLL's player takes: not over 0, or not finite); then, on its channels'
//     names, DecodeFailed (its channel map is missing or too short), Playable (a named turn: a quat on "<joint>.q"),
//     Unnamed (no named turn, but a quat whose DOF id has no name), Empty;
//   - kinds, groups and duplicate numbers use the animation's __name (the controller's on a row with no animation);
//     duplicates are numbered by (bank order, controller id); Travels, SomeUnnamed and SinglePose by "no moving
//     channel" only on decoded clips; SinglePose by FRAM or Keys == 1 from the fields on every row with an animation;
//   - the ticks rule in double: |NumTicks TimeScale - EndFrame| < 0.01 equal; else |... - (EndFrame - TrimOffset)| <
//     0.01 TicksTrim; else TicksOther.
// Moving flags are the cache writer's (ClipsWriter::Add: bit-equal keys, on the stored, normalised values).
//
// Measured on the user's install (2026-11-29), not in the design: two little-endian banks carry RigAssets and
// LayoutAssets of their own, and their DOF ids are their own numbering (0 of the 56 ids they share with the level
// banks' map have the same name; GameAnims_2026-11-25\tests\part3b\probe_rigs.cpp). So a bank with rigs of
// its own, other than the level banks, names its clips' channels with a map of its own rigs, and its asset ids aren't
// looked up by other banks' controllers (it is left out of the sub-level union).
#include "../CT_MirrorsEdge/Camera/GameAnimsCache.h"
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace rows
{
  // One channel of a decoded clip, in the blob's order (quats, then vec3s).
  struct Channel
  {
    uint16_t DofIndex;      // into its ChannelToDofAsset's DofIds
    uint8_t Kind;           // 0 quat, 1 vec3
    uint8_t Moving;         // as the cache writer stored it
  };

  enum class AnimState : uint8_t { Decoded, Curves, Failed };

  // An animation asset (Raw/Dct/Vbr/Frame/CurveAnimationAsset), kept after its blob is written.
  struct Anim
  {
    uint32_t Id = 0;                  // its __guid's asset id
    uint32_t Serial = 0;              // AnimSerial: the order every animation asset was met (bank order, block order)
    uint32_t Codec = 0;               // CodecType
    uint32_t C2d = 0;                 // its ChannelToDofAsset's id
    uint32_t AnimIdField = 0;         // its own AnimId field (for logs)
    uint16_t EndFrame = 0;
    float TrimOffset = 0.f;
    uint32_t Keys = 0;                // NumKeys (FRAM 1; CURV its Keys array's count)
    bool Cycle = false;
    bool Fram = false;                // a FrameAnimationAsset
    AnimState State = AnimState::Failed;
    std::string Name, Why;
    uint32_t DofsWanted = 0;          // decode::Clip's DofIds check
    bool DofsExact = false;
    std::vector<Channel> Channels;
    uint32_t FloatsDropped = 0;
    float WorstQuat = 0.f;
    uint64_t DataOffset = 0;          // its blob in clips.bin (DataBytes 0: none)
    uint32_t DataBytes = 0, DataCrc = 0;
  };

  struct Controller
  {
    uint32_t Id = 0, Target = 0, Anim = 0;   // Anim: Anims[0]'s id (AnimCount 0: none)
    uint32_t AnimCount = 0;
    float NumTicks = 0, TickOffset = 0, Fps = 0, TimeScale = 0, Distance = 0;
    uint32_t Modes = 0;
    std::string Name;
    std::string Bad;                  // a field the row needs that couldn't be read ("": none)
  };

  struct Rig
  {
    std::vector<uint16_t> DofIds, SetStarts;   // DofIds, DofSetIdIndices
    std::vector<uint32_t> Sets;                // RigDofSets' asset ids
  };

  struct Slot
  {
    std::string Name;
    uint32_t Type = 0;
  };

  enum BankStatus : uint8_t { BankRead = 0, BankFailed = 1, BankStub = 2, BankSkipped = 3 };   // BankRec::Status
  enum FailKind : uint8_t { FailNone = 0, FailSharing = 1, FailMissing = 2, FailBlockKind = 3, FailSizes = 4, FailGd = 5,
    FailIo = 6, FailOther = 7 };                                                                    // BankRec::FailKind

  // One animation bank res of the game's superbundles, and what its pass kept.
  struct Bank
  {
    std::string Name, Short, Bundle;
    std::array<uint8_t, 20> Sha1 = {};
    uint8_t Side = 0;                 // 0 Data, 1 Patch
    uint64_t OriginalSize = 0;
    uint8_t Status = BankStub, Fail = FailNone;
    std::string Why;
    uint32_t ReadMs = 0;
    bool Main = false;                // the main bank (bit 19 ids are looked up here)
    bool Level = false;               // the main bank or another level bank (its rigs make the DOF map)
    std::unordered_map<uint32_t, std::array<uint8_t, 8>> Exports;   // packaging 3: id -> the export table's hash
    std::unordered_map<uint32_t, std::vector<uint16_t>> C2d;        // ChannelToDofAsset id -> DofIds
    std::unordered_map<uint32_t, std::string> Hierarchies;          // LayoutHierarchyAsset id -> __name
    std::vector<Rig> Rigs;
    std::unordered_map<uint32_t, std::vector<Slot>> Layouts;        // LayoutAsset id -> Slots
    std::vector<Controller> Controllers;                            // in stream order
    std::vector<Anim> Anims;                                        // in stream order
    std::unordered_map<uint32_t, uint32_t> AnimAt;                  // anim id -> index in Anims (the first one)
    uint32_t AnimAssets = 0;                                        // every animation asset met (BankRec::Anims)
  };

  // DOF id -> slot name, from the rigs of a set of banks (design 4.6): DofIds[DofSetIdIndices[k] + j] = slot j of the
  // bank's LayoutAsset RigDofSets[k]; 65535 marks an empty set or slot; a set ends at the next start that isn't 65535.
  // An id given two different names is left out (and logged).
  struct DofMap
  {
    std::unordered_map<uint16_t, std::string> Names;
    std::map<uint16_t, std::set<std::string>> Conflicts;
    uint32_t Rigs = 0, Candidates = 0, EmptySets = 0, EmptySlots = 0, PastLayout = 0, NotLayout = 0;
  };
  void AddRigs(Bank const& b, DofMap& m);

  // What the end of the run made, for the log, result.txt and the tests.
  struct Summary
  {
    uint32_t Rows = 0, Playable = 0;
    uint32_t ByStatus[7] = {};
    std::map<uint32_t, uint32_t> PlayableByCodec, AnimsByCodec;   // codec -> count
    uint32_t Additive = 0, LoopFlag = 0, OddTimeScale = 0, TicksTrim = 0, TicksOther = 0, Travels = 0, SinglePose = 0;
    uint32_t DuplicateNames = 0, DuplicateRows = 0;
    uint32_t DofIds = 0, DofConflicts = 0, LocalMaps = 0, SlotNames = 0;
    uint32_t NoAnim = 0, SubCollisions = 0, LateFailures = 0, Lists = 0;
  };

  // The end of the run: fills w with every bank (in the order given), one row per controller (bank order, then
  // stream order) and the rows' lists. log gets the run's lines, warnings the lines a user may need (DOF conflicts,
  // ids found in two sub-level banks, clips that failed their DOF checks). Allocations may throw std::bad_alloc.
  void Finish(std::vector<Bank>& banks, game_anims_cache::IndexWriter& w, Summary& s, std::vector<std::string>& log,
    std::vector<std::string>& warnings);

  // "<joint>" of "<joint>.q" / "<joint>.t" (the role's suffix), as the index's lists name them.
  std::string JointOf(std::string const& slot);

  namespace detail
  {
    // Tests only: when set, Finish copies the main DOF map here.
    extern std::map<uint16_t, std::string>* DofMapForTests;
  }
}
