#include "PoseSpawn.h"
#include "FaithOutfit.h"
#include "PoseZones.h"
#include "PoseSpawnCatalog.h"
#include "ReplayAssetLog.h"   // (a mission kind's world: the Pose window's mission world)
#include "PoseLone.h"         // (a kind whose bundle is loaded by itself: route T, 2026-11-29)
#include "ReplayBundles.h"    // (... not while the replay holds bundles)
#include "StoryReads.h"
#include "../Util/PlaceHold.h"
#include <cfloat>
#include "../Main.h"
#include "../Util/Util.h"
#include <algorithm>
#include <atomic>
#include <bitset>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

// See PoseSpawn.h. The game's code below is what the KSEC streets code reads and calls (the KSEC session's reads,
// 2026-11-14 .. 11-22; Research_KSec_Chases_2026-11-14.md), copied with its byte checks (the user kept KSEC streets out
// of the release, so this doesn't lean on its file), each checked again here before anything is called.
namespace
{
  // ---- The game's code

  // Taking the game's own (2026-11-22): where the game has a server character, as its getTransform reads it
  // (PamServerCharacterEntity's slot 24, 0x1432E1440): its components at + 0x38, the 4 rows (0x40 bytes) at + 0x10 +
  // (b9 + 2 * bA) * 0x20 (the place row is CharacterPlace's); the teleport copies the same 4 rows [read in image]. Its
  // spawner's take-control flag: + 0x108 bit 2 (set by the spawner's slot 29, 0x143391120 (or byte [rdi + 0x108], 4 at
  // 0x14339140E), cleared by slot 30's path (and byte [rdi + 0x108], 0xFA at 0x14338F29C), tested at 0x143391126):
  // what setting it does to a teleported one isn't known (read and said only)
  const int GetTransformSlot = 24;
  const __int64 GetTransformRva = 0x32E1440;
  const BYTE GetTransformBytes[] = { 0x4C, 0x8B, 0x49, 0x38, 0x41, 0x0F, 0xB6, 0x49, 0x0A, 0x41, 0x0F, 0xB6, 0x41, 0x09, 0x4C,
    0x8D, 0x04, 0x48, 0x49, 0xC1, 0xE0, 0x05, 0x43, 0x0F, 0x28, 0x44, 0x08, 0x10, 0x0F, 0x29, 0x02, 0x43, 0x0F, 0x28, 0x4C, 0x08,
    0x20, 0x0F, 0x29, 0x4A, 0x10, 0x43, 0x0F, 0x28, 0x44, 0x08, 0x30, 0x0F, 0x29, 0x42, 0x20, 0x43, 0x0F, 0x28, 0x4C, 0x08, 0x40,
    0x0F, 0x29, 0x4A, 0x30, 0xC3 };
  const __int64 SpawnerVTableRva = 0x1C4B388, SpawnerTakeControlRva = 0x3391120, SpawnerReturnControlRva = 0x338EFD0;
  const int SpawnerTakeControlSlot = 29, SpawnerReturnControlSlot = 30;
  const __int64 TakeControlSetRva = 0x339140E, ReturnControlClearRva = 0x338F29C, TakeControlTestRva = 0x3391126;
  const BYTE TakeControlSetBytes[] = { 0x80, 0x8F, 0x08, 0x01, 0x00, 0x00, 0x04 };
  const BYTE ReturnControlClearBytes[] = { 0xC7, 0x87, 0xA0, 0x02, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x80, 0xA7, 0x08, 0x01,
    0x00, 0x00, 0xFA };
  const BYTE TakeControlTestBytes[] = { 0xF6, 0x81, 0x08, 0x01, 0x00, 0x00, 0x04 };
  const int SpawnerControlOffset = 0x108;
  const BYTE SpawnerTakeControlFlag = 4;

  // Putting it in place: the game's own teleport, 0x143378830(server character, LinearTransform*) (AIActionTeleport's
  // run, 0x142CACA60, calls it for a ServerCharacterEntity): the transform at + 0x410, its physics part's position and
  // velocity, the spatial transform (0x1432E8300, called at + 0x86). Server thread only.
  const __int64 TeleportRva = 0x3378830, TeleportSpatialCallRva = 0x33788B6, SpatialSetTransformRva = 0x32E8300;
  const __int64 TeleportActionCallRva = 0x2CACAA9;   // AIActionTeleport's run calling it
  const __int64 ServerCharacterVTableRva = 0x1C3FCB0;
  const BYTE TeleportStart[] = { 0x48, 0x89, 0xE0, 0x57, 0x48, 0x83, 0xEC, 0x70, 0x48, 0xC7, 0x40, 0xA8, 0xFE, 0xFF, 0xFF, 0xFF,
    0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x70, 0x10 };

  // Its AI brain: a PamServerAIBrainComponent (vtable 0x141C42848) among the character's components (as the game's
  // getComponent, 0x143167AE0, walks them: [entity + 0x38], their count at + 8 (a byte), entries from + 0x10, 0x20 each:
  // the class id (a word) at + 0, the component at + 0x10), the brain's character at + 0xD0, the brain classes' range
  // from its type info (+ 0x28 / + 0x2A); its stasis byte + 0x171 (1: in stasis; its getter, slot 54, reads just that),
  // its readiness at + 0xC8
  const __int64 BrainVTableRva = 0x1C42848, BrainStasisGetterRva = 0x2C91F20, BrainTypeInfoRva = 0x27B7760;
  const int BrainStasisGetterSlot = 54;
  const int BrainStasisOffset = 0x171, BrainCharacterOffset = 0xD0, BrainReadinessOffset = 0xC8;
  const int TypeInfoFirstClassOffset = 0x28, TypeInfoLastClassOffset = 0x2A;
  const int ComponentCountOffset = 8, ComponentEntriesOffset = 0x10, ComponentEntrySize = 0x20, ComponentPointerOffset = 0x10;
  const int MaxComponents = 64;
  // A server character's place, as the despawn check reads it: its components at + 0x38, the row + 0x40 + (b9 + 2 *
  // bA) * 0x20; not while it's going (flags + 0x18, bit 10)
  const int EntityFlagsOffset = 0x18, CharacterComponentsOffset = 0x38;
  const unsigned EntityGoingFlag = 1u << 10;
  // movzx eax, byte [rcx + 0x171]; ret
  const BYTE BrainStasisGetterBytes[] = { 0x0F, 0xB6, 0x81, 0x71, 0x01, 0x00, 0x00, 0xC3 };

  // Relaxed (the KSEC session's read, 2026-11-22): the server's AI animation manager ([brain + 0x1D0]) replicates a
  // "ready" byte (+ 0x74) that the client turns into its ReadyBinding (1) or RelaxedBinding (0); idle fidgets need
  // Relaxed [inferred from the names]. Only the brain's slot 59 (0x1439367D0: the manager's look-at cleared,
  // 0x14398A480, then ready 0, 0x14398A4B0) sets it back to 0, and the game calls it on its "enemy lost" path
  // (0x1439972DC: readiness [brain + 0xC8] = 1, then slot 59). A spawn from a monster closet comes out ready (stiff).
  const int AnimManagerOffset = 0x1D0, AnimReadyOffset = 0x74, RelaxSlot = 59;
  const __int64 RelaxRva = 0x39367D0, LookClearRva = 0x398A480, ReadySetRva = 0x398A4B0;
  const BYTE RelaxBytes[] = { 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCB, 0x48, 0x8B, 0x89, 0xD0, 0x01, 0x00, 0x00, 0x48, 0x85,
    0xC9, 0x74, 0x1C, 0xE8, 0x97, 0x3C, 0x05, 0x00, 0x48, 0x8B, 0x8B, 0xD0, 0x01, 0x00, 0x00, 0x31, 0xD2, 0x48, 0x83, 0xC4, 0x20,
    0x5B, 0xE9, 0xB4, 0x3C, 0x05, 0x00, 0x7C, 0xD8, 0x00, 0x00, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3 };
  const BYTE LookClearBytes[] = { 0x80, 0x79, 0x70, 0x00, 0x74, 0x18, 0xC6, 0x41, 0x70, 0x00, 0x48, 0x83, 0xC1, 0x48, 0xBA, 0x0F,
    0xA2, 0xFF, 0xE6, 0x8D, 0x92, 0xF3, 0x5D, 0x00, 0x19, 0xE9, 0x82, 0x3F, 0xAF, 0xFF, 0xC3 };
  const BYTE ReadySetBytes[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6, 0xFA, 0x48, 0x89, 0xCB,
    0x48, 0x83, 0xC1, 0x48, 0xBA, 0x0F, 0xA2, 0x4F, 0xC3, 0x8D, 0x92, 0x01, 0x5E, 0xB0, 0x3C, 0xE8, 0x4C, 0x3F, 0xAF, 0xFF, 0x40,
    0x88, 0x7B, 0x74, 0x48, 0x8B, 0x5C, 0x24, 0x30, 0x48, 0x83, 0xC4, 0x20, 0x5F, 0xC3 };
  // Only while it has no enemy, as KSEC streets relaxes its own (RelaxStep): the tree's "no enemy" test, [brain +
  // 0x100] slot 26 (0x142CB41A0: [+ 0x48] and its first entry not null), read as the game's own does it
  const __int64 HasEnemyRva = 0x2CB41A0;
  const int HasEnemySlot = 26, BrainEnemiesOffset = 0x100, EnemyListOffset = 0x48;
  // mov rcx, [rcx + 0x48]; xor eax, eax; test rcx, rcx; je +0xB; mov rcx, [rcx]; test rcx, rcx; setne al; ret
  const BYTE HasEnemyBytes[] = { 0x48, 0x8B, 0x49, 0x48, 0x31, 0xC0, 0x48, 0x85, 0xC9, 0x74, 0x0B, 0x48, 0x8B, 0x09, 0x48, 0x85,
    0xC9, 0x0F, 0x95, 0xD0, 0xC3 };

  // The game's AI pool (read in the game's code 2026-11-16 by the KSEC session): a spawn from
  // a spawner is checked against its group's pool; at its max the game first takes out an AI of that pool with no
  // enemy, far from the player and out of view: never the Pose window's (Util/Hooks.cpp's hPoolPicker). Read for the logs.
  const __int64 PoolCoordinatorRva = 0x2548710, PoolClassRangeRva = 0x28577E8;
  const __int64 PoolCodeRvas[] = { 0x39587B2, 0x392D730, 0x392D787, 0x3931440, 0x3931AD0, 0x3931B60, 0x2C91800, 0x395A4D0 };
  const BYTE PoolCode0[] = { 0x48, 0x8B, 0x05, 0x57, 0xFF, 0xBE, 0xFE, 0x48, 0x85, 0xC0, 0x74, 0x1E, 0x48, 0x83, 0xC0, 0xD0, 0x74,
    0x18, 0x48, 0x8B, 0x88, 0x08, 0x06, 0x00, 0x00, 0x48, 0x85, 0xC9, 0x74, 0x0C, 0x48, 0x89, 0xDA, 0xE8, 0x38, 0x4F, 0xFD, 0xFF };
  const BYTE PoolCode1[] = { 0x48, 0x89, 0xCF, 0xE8, 0x08, 0x3D, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x0F, 0x84, 0x5F, 0x01, 0x00, 0x00,
    0x48, 0x8B, 0x40, 0x28, 0x8B, 0x50, 0x38 };
  const BYTE PoolCode2[] = { 0x48, 0x89, 0xC6, 0x48, 0x85, 0xC0, 0x0F, 0x84, 0x0D, 0x01, 0x00, 0x00, 0x8B, 0x58, 0x14, 0x48, 0x89,
    0xF9, 0xE8, 0x32, 0x43, 0x00, 0x00, 0x39 };
  const BYTE PoolCode3[] = { 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x49, 0x30, 0x48, 0x89, 0xD3, 0xE8, 0xAF, 0x03, 0x36, 0xFF,
    0x4C, 0x8B, 0x00, 0x4C, 0x8B, 0x48, 0x08 };
  const BYTE PoolCode4[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48,
    0x83, 0xEC, 0x20, 0x48, 0x8B, 0x49, 0x30 };
  const BYTE PoolCode5[] = { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B,
    0x69, 0x70, 0x48, 0x8B, 0x59, 0x68, 0x31 };
  const BYTE PoolCode6[] = { 0x48, 0x8D, 0x81, 0x98, 0x02, 0x00, 0x00, 0xC3 };
  const BYTE PoolCode7[] = { 0x0F, 0xB6, 0x81, 0x08, 0x01, 0x00, 0x00, 0xC0, 0xE8, 0x03, 0x24, 0x01, 0xC3 };

  // ---- What this does
  const int MaxTries = 3;                     // spawners asked for one, at most
  const int SpawnersRead = 32;                // a template's spawners read at first (twice as many while that's full)
  const ULONGLONG NotesWaitMs = 3000;         // no spawner of it noted yet (the server's update notes them once a second)
  const ULONGLONG BusyWaitMs = 16000;         // its spawners busy making other stand-ins (the hooks' SpawnWaitMs 15 s, + 1)
  const ULONGLONG RoomWaitMs = 3000;          // ... then with no room for a while (a removed one's character going)
  // Its home zone brought in (PoseZones.h): found by name within ZoneFindMs, in within ZoneInMs of the ask, then its
  // spawners noted within ZoneSpawnersMs (the server's update notes them once a second)
  const ULONGLONG ZoneFindMs = 5000, ZoneInMs = 45000, ZoneSpawnersMs = 10000;
  // A zone not taken by the streaming this long after its ask: said to be held back
  const ULONGLONG ZoneHeldBackMs = 3000;
  const ULONGLONG ZonesReadEveryMs = 500;     // the held zones' states read (NoteHeldZones)
  // A mission kind's world (route W): its spawners given only once its fence closed (10 s after it's in), so waited longer
  const ULONGLONG WorldSpawnersMs = 13000;
  // A mission kind's world (route W): in within ZoneInMs of when the spawn first sees it asked for its want's cycle (as
  // the world's own 45 s count from its ask, ReplayAssetLog.cpp's PoseWorldInMs), and asked within WorldAskWaitMs of the
  // spawn's ask. Before the ask the server's side may still be letting the last want's world go: one let go while its
  // StreamIn wasn't taken is watched till PoseWorldInMs (45 s) after its own ask, which came before this spawn's; a
  // request made by then gets its StreamOut again, and its going out is waited for up to PoseWorldOutMs (30 s); then
  // its after-read (PoseWorldAfterReadMs 10 s, a busy read up to PoseWorldBusyMs 5 s more), then its gates while they
  // read busy (PoseWorldBusyMs 5 s): up to 95 s together (longer while a loading screen is up) [read in
  // ReplayAssetLog.cpp 2026-11-24]
  const ULONGLONG WorldAskWaitMs = 95000;
  const ULONGLONG WorldBusyMs = 5000;   // route W's gate read busy: asked again for this long
  // A kind whose bundle is loaded by itself (route T, 2026-11-29): a donor looked for this long after its bundle is in
  // (the server's update notes the spawners once a second); its gates' time jump (its missions are read again every
  // second while it lives by pose_lone::ServerUpdate)
  const ULONGLONG LoneDonorWaitMs = 10000, LoneJumpMs = 10000;
  const ULONGLONG LoneFreshMs = 1100;   // the hooks' notes of the spawners are newer than this (their SpawnedNoteMs)
  const ULONGLONG LoneQueueWaitMs = 60000;   // a big load's wait for the game's job queue under a quarter full
  const ULONGLONG LoneWaitsEveryMs = 250;   // why the queued lone kinds wait, read again
  const ULONGLONG CheckAfterMs = 500;         // its place read this long after a teleport (as KSEC streets does)
  const int MaxTeleports = 3;
  const float StayHorizontal = 1.5f, StayBelow = 1.f, StayAbove = 1.f;   // m: "it stayed where it was put"
  const float LiftOnPut = 0.05f;              // m over the ground it's put on (KSEC streets' PutOn)
  const ULONGLONG PlacedEveryMs = 500;
  const ULONGLONG RelaxEveryMs = 5000;
  const int MaxRelaxes = 5;
  const float MovedAway = 3.f;                // m from where it was put: logged
  const ULONGLONG LogEveryMs = 10000;
  const size_t MaxEndedKept = 64;             // failed and gone ones in the list (the oldest go)
  const ULONGLONG EndedShownMs = 5000;
  // The queue: it waits under QueueCommitFloor of Windows' commit left; the next one starts once the menu has said the
  // last one's client copy, or ClientSaidWaitMs after it was put in place
  const unsigned long long QueueCommitFloor = 2ull << 30;
  const ULONGLONG ClientSaidWaitMs = 17000;   // (over the menu's own search, PoseEditor.cpp's SpawnFindMs 15 s)
  const size_t PlacedStepsPerUpdate = 64;     // spawns in place looked at in one server update
  // Taking the game's own: its zone in (ZoneFindMs, ZoneInMs as for a spawn), its focus in the streamer's list within
  // ZoneHeldMs of that (else said: Faith's streaming only); its set's camera trigger noted within SetFindMs; then the
  // game's own looked for TakeWaitMs (a zone) / SetWaitMs (a set) after its route is in; a candidate's place read twice
  // StillMs apart (falling more than FallLimit: waited for, FallWaitMs at most); the nearest of its kind's homes on its
  // route within HomeNear and nearer than HomeRatio of the nearest on another route; its client copy waited for
  // FoundWaitMs; given back within StayHorizontal / StayBelow / StayAbove, MaxTeleports tries; BackNear: back where the
  // game had it
  const ULONGLONG ZoneHeldMs = 10000, SetFindMs = 5000, TakeWaitMs = 30000, SetWaitMs = 45000, StillMs = 500;
  const ULONGLONG FallWaitMs = 5000, FoundWaitMs = 2000, TriggerReadEveryMs = 500, TakeLogAt[3] = { 500, 2000, 10000 };
  const float FallLimit = 0.2f, HomeNear = 40.f, HomeRatio = 0.5f, BackNear = 3.f;
  const int TakeCandidates = 16;              // a take's candidates read at first (twice as many while that's full)
  const int MaxSetHolds = pose_spawn_catalog::SetCount;   // (one for each set: never short)
  // The story places (2026-11-23; design_notoffered section 3, interfaces.md): a story group's take chooses its place's
  // camera trigger at run time (ChooseTrigger, at most every ChooseEveryMs); a read that isn't there yet
  // (StoryPlaceClear's -1, a flag busy, no trigger set up) waited for ChooseWaitMs; a switch-on waited for EnableWaitMs
  // (the hooks give up on a trigger they can't find after 5 s: 1 s more here, so their answer comes first); a held
  // story take's missions checked every ClearEveryMs; a place kept in by its guard or its LetGoMission read again every
  // LetReadEveryMs (a busy guard after LetBusyMs); the progression read again AfterReadMs after a story place is let
  // go (AfterBusyMs more while its flags read busy); the rows' triggers read every TriggerStatesEveryMs while the
  // Spawn list is watched.
  // FirstStoryRow: Sets' order (interfaces.md; the catalog's own comment): rows 0-15 the 16 *_OM_Characters sets, 16
  // Dt_OM_Characters_Trainstation, 17 LairCharacters, 18-37 layer56's story places: the rows from 16 on are logged
  // once a level with what the data says of their trigger
  const ULONGLONG ChooseEveryMs = 500, ChooseWaitMs = 5000, EnableWaitMs = 6000, ClearEveryMs = 1000;
  const ULONGLONG LetReadEveryMs = 2000, LetBusyMs = 200, AfterReadMs = 10000, AfterBusyMs = 5000;
  const ULONGLONG TriggerStatesEveryMs = 2000;
  const int FirstStoryRow = 16;
  // The flags the places' own checks read [read in data: the hubs' logic as the readers dumped it 2026-11-23; their
  // hashes are StoryReads.cpp's]: Birdman's place makes him when GoldCompleted_Birdman's Route or Birdman's
  // Route_SceneDone is above 0 and CharacterState_Birdman isn't 3; Icarus's makes him only at his states 1-17 (his
  // flag is his rows' StateHash)
  const unsigned BirdmanRouteHash = 1225801413u, BirdmanSceneHash = 353198070u, BirdmanStateHash = 1057270219u;
  const int BirdmanNotAt = 3, IcarusMadeMin = 1, IcarusMadeMax = 17;
  // Icarus (layer56 #10), never held (Mode 0 in both tables, 2026-11-24): its trigger's OnLeave sends an event into
  // Back in the Game's world (its LetGoMission), which goes on to a story write there [read in data:
  // design_notoffered.md; the catalog's header], so a hold's let-go, or the story's Disable while it's held, could
  // make the tools cause that write
  const unsigned Icarus10Flags = 1899901463u;
  // Generated_ActiveMission (the running mission's index, 0 none; StoryReads.cpp's ActiveMissionHash): its change in an
  // after-read says a mission ran meanwhile (as does a hold's MissionKept)
  const unsigned ActiveMissionHash = 627307765u;

  // ---- The game's own looks (2026-11-29, NotOffered_Decompile_2026-11-29 design A and its skeptic; every byte string
  // below read again in GameImage_2026-11-15\game_image.bin by the build's tools\look_bytes.py: each as the design and
  // its skeptic give it)
  // The look entities: ServerCustomizeCharacterEntity (FaithOutfit.cpp's: its vtable, checked there with its slots 0, 4,
  // 7; its data at + 0x28, the data's Flags at + 0x10 and its CustomizeCharacterData at + 0x20; an asset's name at + 0x10)
  const __int64 CustomizeEntityVTableRva = 0x1B524E0;
  const int LookEntityDataOffset = 0x28, LookDataFlagsOffset = 0x10, LookDataCcdOffset = 0x20, LookAssetNameOffset = 0x10;
  const size_t MaxLookNotes = 16;
  // Its handler (0x14339B1C0, slot 4) dresses the last character of each spawner its "Characters" link reaches:
  // 0x143381080 ([spawner + 0x150] - 8, if a ServerCharacterEntity), called at 0x14339B332; the args {his character,
  // [character + 0x250] (his player), [[entity + 0x28] + 0x20] (the look), 0} at 0x14339B34D; then [his vtable + 0x340]
  const __int64 LastCharacterRva = 0x3381080, LastCharacterCallRva = 0x339B332, HandlerArgsRva = 0x339B34D;
  // A spawned character's spawner at + 0x138 (written at 0x143390DAE before slot 40); the spawner's data at + 0x30 (its
  // Flags + 0x10), its characters [+ 0x148, + 0x150), the newest last
  const __int64 SpawnerLinkRva = 0x3390DAE;
  const int CharPlayerOffset = 0x250, CharSpawnerOffset = 0x138, SpawnerDataOffset = 0x30, SpawnerDataFlagsOffset = 0x10;
  const int SpawnerListBegin = 0x148, SpawnerListEnd = 0x150;
  // His server customization component (PamServerCharacterCustomizationComponent, vtable 0x141C3FAB0 (slot 0
  // 0x1439221F0), or its base's 0x141B492E8 (0x143371400); classes from TypeInfo 0x1427FE0F0 + 0x28 / + 0x2A), among
  // his components as the game's walk 0x143167AE0 finds them: its ghost + 0x48 (its index + 0x50); its set of unlocks at
  // + 0x58, an EASTL tree (its insert 0x143366D40, called with + 0x58 at 0x1433779AA: the anchor + 0x60 (its rightmost
  // node + 0x60, its leftmost + 0x68), the root + 0x70, a node's right + 0, left + 8 (a smaller unlock), unlock + 0x20,
  // null ends; the size, a u32, + 0x80); the set update 0x143377950 (cleared first when asked, each pick inserted, the
  // count check at 0x1433779ED, the ghost marked with mask 1 at 0x143377A57, 0x14347E420); the component's
  // constructor 0x1433696D0 (+ 0x48 / + 0x50 zeroed, the set at + 0x58); the look his spawn gave him at + 0x5D0 (the
  // Pam one's only: its spawn template handler stores it at 0x143920488)
  const __int64 PamCustomizeCompVTableRva = 0x1C3FAB0, PamCustomizeCompSlot0Rva = 0x39221F0;
  const __int64 CustomizeCompVTableRva = 0x1B492E8, CustomizeCompSlot0Rva = 0x3371400, CustomizeCompTypeRva = 0x27FE0F0;
  const int CompGhostOffset = 0x48, CompGhostIndexOffset = 0x50, CompSetRightmostOffset = 0x60, CompSetLeftmostOffset = 0x68;
  const int CompSetRootOffset = 0x70, CompSetCountOffset = 0x80, CompSpawnLookOffset = 0x5D0;
  const int NodeRightOffset = 0, NodeLeftOffset = 8, NodeKeyOffset = 0x20;
  const int MaxLookParts = 32;
  const __int64 GetComponentRva = 0x31C6EB0;   // both characters' vtable + 0x108 (it goes on to the walk 0x143167AE0)
  // His client copy (PamClientCharacterEntity, vtable 0x141C3C760): its customization component
  // (PamClientCharacterCustomizationComponent, vtable 0x141C3C360 (slot 0 0x143913C20), classes from TypeInfo
  // 0x1427F0150) found under [client + 0x38] as the server's; its id list [+ 0x60, + 0x68), u32s (its constructor
  // 0x143218220 at + 0x4E); built: + 0x7F0 bit 2 (set at 0x14322AC27, cleared at 0x14321E5D6).
  // (Fix 6, 2026-12-01, [read in image] unless marked) Its ids aren't the unlocks' Identifiers: the server's ghost write
  // (0x143371630, mask 1; the Pam one 0x1439222B0 calls it first) hands each unlock of his set, from its leftmost, to the
  // unlock map's write ([0x1424AA1C8] -> 0x1424AA1F0,
  // vtable 0x141B36BF0 + 0x18 = 0x143304170: its tree by unlock, + 0x28 the unlock's index (a u16), + 0x2A its type); the
  // client's read (0x143220290) first destroys every part and clears the built bit (vf + 0x210 -> 0x14321E5D0), then
  // reads each id through the map's + 0x20 (0x143300740): the index into the id's low half, the type into its high half.
  // Its update (0x14322AAD0) resolves each id (the map's + 0x40, 0x1432FCAA0, by index, then type); only when every one
  // is a VisualUnlockAsset does it set the built bit and start each part's build (0x14390EF80 -> 0x14321BCB0). Where a
  // part goes, by its unlock (VisualUnlockAsset's field records: OutObjectBlueprint + 0x48, BlueprintBundleReference
  // + 0x50, RenderIn1p + 0xF8, OnDemandLoaded + 0xF9): a mesh (MeshAndVariationPair, MeshProxyEntityData's or
  // StaticModelEntityData's mesh) into [+ 0x100, + 0x108) when RenderIn1p is set, else [+ 0x220, + 0x228) (pointers; the
  // count + 0x5C); a cloth part (ClothEntityData) queued at [+ 0x560, + 0x568) and made an entity (0x14321DED0, now or
  // as a job) kept at [+ 0x340, + 0x348) (16 bytes each); an OnDemandLoaded one waits for its bundle at [+ 0x780,
  // + 0x788) (16 bytes each) and is built when it's in (0x143225AB0). So + 0x100 (read as "his parts" before fix 6) is
  // the RenderIn1p list: 0 for Birdman, visible or not (CT.log 12-01 03:11) [his unlocks' RenderIn1p not read: inferred]
  const __int64 ClientCharacterVTableRva = 0x1C3C760, ClientCustomizeCompVTableRva = 0x1C3C360;
  const __int64 ClientCustomizeCompSlot0Rva = 0x3913C20, ClientCustomizeCompTypeRva = 0x27F0150;
  const int ClientIdsBegin = 0x60, ClientIdsEnd = 0x68, ClientBuiltOffset = 0x7F0;
  const int ClientIn1pList = 0x100, ClientMeshList = 0x220, ClientClothList = 0x340, ClientClothQueue = 0x560;
  const int ClientLoadingList = 0x780;          // (each [+ x, + x + 8): its begin, its end)
  const BYTE ClientBuiltBit = 2;
  const ULONGLONG LookClientMs = 3000;         // his client copy's rebuild waited for after the Apply
  // The unlock map's tree by unlock (as PoseLone.cpp reads it: its anchor + 0x280C8, its root + 0x280D8; a node + 0 right,
  // + 8 left (a smaller unlock), + 0x20 the unlock, + 0x28 its index): the low half of the id his client copy gets for
  // each part. Its type (+ 0x2A) isn't compared: it goes through the asset map's own coding (written by 0x143139590, read
  // by 0x143133FD0: a 2-bit code, then 11 bits; code 1 reads back a stored word), so the id's high half being + 0x2A
  // isn't proven
  const __int64 NetUnlockMapRva = 0x24AA1C8;
  const int NetUnlockAnchorOffset = 0x280C8, NetUnlockRootOffset = 0x280D8, NetUnlockKeyOffset = 0x20;
  const int NetUnlockIndexOffset = 0x28;
  // A look (PamCustomizeCharacterData, vtable 0x141C883E0): its VisualGroups + 0x18 (the count a u32 before them), each
  // group's Visual array the same, a VisualUnlockAsset taken from a group of one (FaithOutfit's SingleUnlock); an
  // unlock's Identifier + 0x28, its name at + 0x10 [inferred: logged only]; the look's OverrideMaxHealth + 0x28,
  // ClearVisualState + 0x31, 0x70 bytes in all [read in image: its field records]. A VisualUnlockAsset by its vtable
  // 0x141B860A0, compared as a value (no pick's own code is run to ask its type: review of FINAL 3's fixes, as PoseLone's
  // picks); LookCodeKnown checks that vtable's slot 0 is the getType leaf 0x1446C04D0 (lea rax, [0x14281E990]; ret) and
  // that TypeInfo's class 0x713 [read in image: the leaf is that TypeInfo's only one, and 0x141B860A0 the only 8-byte slot
  // holding it]
  const __int64 PamCcdVTableRva = 0x1C883E0, VisualUnlockTypeRva = 0x281E990;
  const __int64 VisualUnlockVTableRva = 0x1B860A0, VisualUnlockSlot0Rva = 0x46C04D0;
  const WORD VisualUnlockClass = 0x713;
  const int CcdGroupsOffset = 0x18, CcdHealthOffset = 0x28, CcdClearOffset = 0x31, CcdSize = 0x70, UnlockIdOffset = 0x28;
  struct LookCode
  {
    __int64 Rva;
    BYTE Bytes[52];
    size_t Size;
  };
  const LookCode LookCodes[] = {
    { LastCharacterRva, { 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x81, 0x50, 0x01, 0x00, 0x00, 0x48, 0x39, 0x81, 0x48, 0x01,
      0x00, 0x00, 0x74, 0x34, 0x48, 0x8B, 0x58, 0xF8, 0x48, 0x85, 0xDB, 0x74, 0x2B, 0x48, 0x8B }, 32 },
    { HandlerArgsRva, { 0x4C, 0x89, 0x44, 0x24, 0x30, 0x49, 0x8B, 0x80, 0x50, 0x02, 0x00, 0x00, 0x48, 0x89, 0x44, 0x24, 0x38,
      0x49, 0x8B, 0x46, 0x28, 0x48, 0x8B, 0x48, 0x20, 0x48, 0x89, 0x4C, 0x24, 0x40, 0xC6, 0x44, 0x24, 0x48, 0x00 }, 35 },
    { SpawnerLinkRva, { 0x49, 0x89, 0xB5, 0x38, 0x01, 0x00, 0x00 }, 7 },
    // the set update 0x143377950 (its start), its count check 0x1433779ED, its insert's argument (+ 0x58) 0x1433779AA
    { 0x3377950, { 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0x5C, 0x24, 0x50, 0x48, 0x89, 0x6C, 0x24, 0x60, 0x48,
      0x89, 0x7C, 0x24, 0x68, 0x40, 0x30, 0xFF, 0x48, 0x89, 0xD5, 0x48, 0x89, 0xCE, 0x45, 0x84, 0xC0, 0x74, 0x0C, 0x48, 0x83,
      0xC1, 0x58, 0x40, 0xB7, 0x01, 0xE8, 0x80, 0xCF, 0x4A, 0x00 }, 48 },
    { 0x33779ED, { 0x83, 0xBE, 0x80, 0x00, 0x00, 0x00, 0x00 }, 7 },
    { 0x33779AA, { 0x48, 0x8D, 0x4E, 0x58 }, 4 },
    // the set's insert 0x143366D40: its entry, its walk (the root [+ 0x18], the anchor + 8, a key's compare at + 0x20, a
    // smaller key's way + 8), the larger key's way (+ 0), the size's count (inc dword [+ 0x28])
    { 0x3366D40, { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C,
      0x24, 0x20, 0x41, 0x56, 0x48, 0x83 }, 24 },
    { 0x3366D5A, { 0x48, 0x8B, 0x41, 0x18, 0x49, 0x8B, 0x39, 0x48, 0x8D, 0x69, 0x08, 0x49, 0x89, 0xD6, 0x48, 0x89, 0xCE, 0x41,
      0xB0, 0x01, 0x48, 0x89, 0xEA, 0x48, 0x85, 0xC0, 0x74, 0x26, 0x48, 0x3B, 0x78, 0x20, 0x48, 0x89, 0xC2, 0x41, 0x0F, 0x92,
      0xD0, 0x45, 0x84, 0xC0, 0x74, 0x0E, 0x48, 0x8B, 0x40, 0x08, 0xEB, 0x0B }, 50 },
    { 0x3366D94, { 0x48, 0x8B, 0x00 }, 3 },
    { 0x3366E1D, { 0xFF, 0x46, 0x28 }, 3 },
    // the component's constructor 0x1433696D0, the ghost mark 0x14347E420, the component walk 0x143167AE0
    { 0x33696D0, { 0x48, 0x89, 0x4C, 0x24, 0x08, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE, 0xFF, 0xFF,
      0xFF, 0x48, 0x89, 0xCB, 0xE8, 0xA5, 0x35, 0xFF, 0xFF, 0x90, 0x31, 0xC9, 0x48, 0x89, 0x4B, 0x38, 0x89, 0x4B, 0x40, 0x48,
      0x89, 0x4B, 0x48, 0x89, 0x4B, 0x50 }, 44 },
    { 0x347E420, { 0x48, 0x8B, 0x41, 0x18, 0x48, 0x85, 0xC0, 0x74, 0x18, 0x44, 0x8B, 0x41, 0x20, 0x48, 0x89, 0xC1, 0x45, 0x0F,
      0xB7, 0xC8, 0x41, 0xC1, 0xE8, 0x10 }, 24 },
    { 0x3167AE0, { 0x48, 0x8B, 0x49, 0x38, 0x44, 0x0F, 0xB7, 0x52, 0x28, 0x44, 0x0F, 0xB7, 0x4A, 0x2A, 0x44, 0x0F, 0xB6, 0x41,
      0x08, 0x48, 0x8D, 0x41, 0x10, 0x66, 0x45, 0x29, 0xD1, 0x49, 0xC1, 0xE0, 0x05, 0x49 }, 32 },
    // the client copy's component: its built bit set / cleared, its id list and parts in its constructor
    { 0x322AC27, { 0x80, 0x8E, 0xF0, 0x07, 0x00, 0x00, 0x02 }, 7 },
    { 0x321E5D6, { 0x80, 0xA1, 0xF0, 0x07, 0x00, 0x00, 0xFD }, 7 },
    { 0x321826E, { 0x48, 0x89, 0x47, 0x68, 0x48, 0x89, 0x47, 0x60 }, 8 },
    { 0x3218285, { 0x48, 0x89, 0x87, 0x08, 0x01, 0x00, 0x00, 0x48, 0x89, 0x87, 0x00, 0x01, 0x00, 0x00 }, 14 },
  };
  // Putting Icarus's own look back (design A section 5, R2): applyCustomization 0x14336CF00 (both characters' vtable +
  // 0x340; FaithOutfit's hook passes a character with no player straight on) with a copy of the look his spawn gave him,
  // its ClearVisualState set: the args {his character, his player (0), the look, 0 (the parts not skipped)}; the clear
  // read at 0x14336CDE7 (+ 0x30 Restore or + 0x31 Clear), the groups' call at 0x14336CE49, the spawn look's store at
  // 0x143920470 (+ 0x5D0)
  const __int64 ApplyCustomizationRva = 0x336CF00, BaseServerCharacterVTableRva = 0x1B49E50;
  const int ApplyCustomizationSlotOffset = 0x340, ApplyArgsSize = 0x20;
  const LookCode LookBackCodes[] = {
    { 0x336CDE7, { 0x48, 0x8B, 0x44, 0x24, 0x38, 0x80, 0x78, 0x30, 0x00, 0x75, 0x13, 0x80, 0x78, 0x31, 0x00, 0x75, 0x0D, 0x45,
      0x30, 0xFF, 0xEB, 0x0B }, 22 },
    { 0x336CE49, { 0x4C, 0x8B, 0x64, 0x24, 0x30, 0x4D, 0x85, 0xE4, 0x74, 0x17, 0x83, 0x7D, 0xB8, 0x00, 0x74, 0x11, 0x45, 0x0F,
      0xB6, 0xC7, 0x48, 0x8D, 0x55, 0x90, 0x4C, 0x89, 0xE1, 0xE8, 0xE7, 0xAA, 0x00, 0x00 }, 32 },
    { 0x3920470, { 0x0F, 0xB7, 0x0D, 0xA1, 0xB1, 0xF4, 0xFE, 0x29, 0xCA, 0x0F, 0xB7, 0x05, 0x9A, 0xB1, 0xF4, 0xFE, 0x29, 0xC8,
      0x39, 0xC2, 0x76, 0x02, 0x31, 0xFF, 0x48, 0x89, 0xBE, 0xD0, 0x05, 0x00, 0x00 }, 31 },
  };

  struct Spawn
  {
    int Id = 0;
    int State = pose_spawn::State_None;
    int Version = 0;                          // the menu's changes (Remove): a server step's copy older than it isn't kept
    char Template[128] = {};
    char Message[256] = {};
    float Wanted[3] = {};
    float Facing[2] = { 0.f, 1.f };
    int StandIn = 0;                          // the hooks' stand-in id
    __int64 Spawner = 0;
    std::vector<__int64> Tried;
    __int64 Server = 0;
    float Place[3] = {};
    ULONGLONG AskedAt = 0, TriedAt = 0, MadeAt = 0, TeleportAt = 0, PlacedAt = 0, CheckedAt = 0, RelaxedAt = 0;
    int Teleports = 0;
    int BackTries = 0;                        // a take's tries that ended back near where the game had it (OriginPlace)
    int Stasis = -1, Ready = -1, Readiness = -1;
    int Relaxes = 0;
    int LastEnd = 0;                          // why its last stand-in ended (util::hooks::StandInEnd_...)
    char Zone[16] = {};                       // its home zone, brought in and held while it lives ("" none)
    int ZoneLayer = 0;
    int ZoneHold = -1;                        // its place in g_ZoneHolds (-1 none)
    std::bitset<pose_zones::MaxZones> SharedHolds;   // more of g_ZoneHolds it shares (its kind's other held zones)
    ULONGLONG ZoneInAt = 0;                   // its zone seen in
    ULONGLONG BusySince = 0;                  // its spawners seen busy since (0: not now)
    ULONGLONG BusySeenAt = 0;                 // ... last seen busy
    bool Woke = false;                        // the game let its AI out of stasis after it was made in stasis
    bool Moved = false;                       // MovedAway or more from where it was put
    bool WokeLogged = false, MovedLogged = false, BrainLogged = false, EnemyLogged = false;
    // Taking the game's own (Take): its route (a zone, or a character set by its Flags), the one found, where the game
    // had it (its 4 rows), given back there
    bool Take = false;
    unsigned SetFlags = 0;                    // its set's (0: its zone's route)
    int SetHold = -1;                         // its place in g_SetHolds (-1 none)
    char Home[48] = {};                       // "zone 595", "set Dt_Area07"
    ULONGLONG RouteInAt = 0;                  // its zone or set seen in (its trigger on)
    int TriggerState = -1;                    // its set's trigger at the last read (-1 not set up, 0 off, 1 on)
    ULONGLONG TriggerReadAt = 0;
    bool HeldWarned = false, ForcedWarned = false;
    ULONGLONG HeldAt = 0;                     // the tools' hold on its zone seen in its streamer's list
    __int64 Candidate = 0, CandidateSpawner = 0;
    float CandidatePlace[3] = {};
    ULONGLONG CandidateAt = 0, CandidateSince = 0;
    float CandidateHome = 0.f, CandidateOther = 0.f;
    alignas(16) float Origin[16] = {};        // where the game had it (its 4 rows, as getTransform reads them)
    bool OriginOk = false;
    float OriginPlace[3] = {};
    int ClientVerdict = -2;                   // the menu's (TakeClient): 1, 0, -1; -2 not yet
    ULONGLONG FoundAt = 0;
    int GiveBacks = 0;
    ULONGLONG GiveBackAt = 0;
    bool FailAfter = false;                   // being given back after a failure: ends Failed with FailText
    char FailText[256] = {};
    char GiveBackLine[256] = {};              // given back (EndGiveBack): its CT.log line's text, logged with what giving
                                              // up its holds does at the write-back (LogGiveBack), "" none
    int Control = -1;                         // its spawner's take-control flag
    int TakeLogs = 0;                         // the lines 0.5 / 2 / 10 s after it was put
    bool BackWarned = false;
    bool Destroyed = false;                   // the game took it out (GoneNow)
    __int64 Client = 0;                       // its client copy (the menu's word), held in place with it
    bool Held = false;                        // held in place (place_hold) since before its first teleport
    // A set route's group (Sets[].Group; -1 a zone's route), its kind's catalog entry; a story group's take (Story: its
    // place's camera trigger chosen at run time, ChooseTrigger) and the menu's tick (StoryOff: a place the story has
    // off may be switched on; kept only for a group with a row the tools may switch on). The chosen row (ChosenRow;
    // its Flags in WantFlags until ServerUpdate's write-back holds it in, under the list's lock), whether it's to be
    // switched on (WantEnable); the story's word on it at the choice (ChosenStoryOn: StoryHasOn's 1 / 0 / -1; 1 for one on
    // by the game) and its trigger as read then (ChosenTrigger), for the texts after it; when it was last / first chosen,
    // its switch-on asked (0: none waited for), its missions last checked; the progression when it was chosen (the 23
    // story flags by StoryReads' index: Before*, its group's own as a text in Before); MissionGiveBack: the missions'
    // why when its check gave it back for them (StoryStillClear's 0; "" else), for its hold's after-read
    int Group = -1;
    int EntryIndex = -1;
    bool Story = false, StoryOff = false;
    int ChosenRow = -1;
    unsigned WantFlags = 0;
    bool WantEnable = false;
    int ChosenStoryOn = 1, ChosenTrigger = -1;
    ULONGLONG ChooseAt = 0, ChooseSince = 0, EnableAt = 0, ClearAt = 0;
    bool ClearWarned = false;
    char MissionGiveBack[300] = {};
    int BeforeStatus[story_reads::StoryFlagCount] = {};
    int BeforeValue[story_reads::StoryFlagCount] = {};
    char Before[200] = {};
    // A mission kind's world (2026-11-23, route W): its pose_spawn_catalog::Worlds row (-1 none), its want's cycle and
    // whether it still counts as a user of it (replay_assetlog::WantPoseWorld; let go once, LetZonesGo), the world as
    // last read (replay_assetlog::PoseWorld_..., -1 not read yet; for the log), when it was first seen asked for its
    // cycle (0 not yet: ZoneInMs counts from then, WorldAskWaitMs from the spawn's ask before it)
    int World = -1;
    int WorldCycle = 0;
    bool WorldUser = false;
    int WorldState = -1;
    ULONGLONG WorldAskedAt = 0;
    // The game's own look (2026-11-29, design A): its pose_spawn_catalog::Looks row (-1 none), where it stands
    // (pose_spawn::Look_...); LookByTools: the tools' Apply changed his parts (his own look goes back first at the
    // give-back; LookBackDone once that's done or found not possible); the look's parts (LookKeys: its unlocks, sorted)
    // and his before it (LookBefore); his client copy's ids before the Apply (LookClientIds; LookClientCount -1 not
    // read); the look's parts' indexes in the game's unlock map, sorted (LookClientWant: the low halves of the ids his
    // client copy gets for it; LookClientWantCount -1 not read; fix 6); whether his client copy showed the look already
    // before the Apply (LookClientShown: no new id wanted of it; review of FINAL 6a); when it was sent; the give-back's
    // words for the end line (LookBackText); ClearRead: StoryStillClear's last read (1 clear, 0 not, -1 not readable)
    int Look = -1;
    int LookState = 0;
    bool LookByTools = false, LookBackDone = false, LookChangedLogged = false;
    __int64 LookKeys[32] = {};
    int LookCount = 0;
    __int64 LookBefore[32] = {};
    int LookBeforeCount = 0;
    unsigned LookClientIds[32] = {};
    int LookClientCount = -1;
    unsigned short LookClientWant[32] = {};
    int LookClientWantCount = -1;
    bool LookClientShown = false;
    bool LookClientBuiltAtApply = false;   // (it showed the look at step 11 with its built bit set)
    ULONGLONG LookSentAt = 0;
    char LookBackText[96] = {};
    int ClearRead = 1;
    // A kind whose bundle is loaded by itself (2026-11-29, route T): its pose_spawn_catalog::Lones row (-1 none), its
    // pose_lone handle (0 not asked yet) and whether it still uses it (ReleaseBundle once, LetZonesGo), since when a donor
    // has been looked for (0 not yet), the spawners' refusals logged ("spawner:why", once each)
    int Lone = -1;
    int LoneAlt = -1;                // its other row (pose_lone::AltRow)
    ULONGLONG LoneQueueSince = 0;    // its big load waits for the job queue since, 0 not
    int LoneHandle = 0;
    bool LoneUser = false;
    ULONGLONG LoneLendSince = 0;
    bool LoneHandedOver = false;     // a lent spawner was handed over to it (once a spawn)
    bool LoneAgain = false;          // back in the queue once for want of a spawner, its bundle in
    std::vector<std::string> LoneRefused;
    // Its spawner's + 0xF4 at the ask (-1 not read); its character's IndexUsedByUniqueId ((+ 0xF4 at Ready - 1) & 0x7F,
    // known only when + 0xF4 rose by one; else -1); its spawner's AI kind (-1 not read); lines logged once
    int AskCount = -1;
    int Index = -1;
    int AiKind = -1;
    int NoAi = 0;                  // made with no AI player: util::hooks::StandInNoAi_...
    bool ClientSaid = false;       // the menu has said its client copy, found or not (SpawnClient, TakeClient)
    bool RulesLogged = false, Bit9Logged = false;
    bool HoldsLeft = false;        // its holds left to the game at a quit (let go if the quit is cancelled)
    ULONGLONG EndedAt = 0;         // seen ended (Trim)
    ULONGLONG WorldBusySince = 0;  // route W: since when its gate couldn't be read (asked again meanwhile)
  };

  bool g_Available = false;
  bool g_RelaxCode = false;
  int g_PoolCode = -1;                        // -1 not checked yet, 0 not as read (asked without the check), 1 as read
  char g_Why[200] = "Not checked yet";
  unsigned g_BrainFirstClass = 0, g_BrainLastClass = 0;
  typedef void(__fastcall* tTeleport)(__int64 character, float const* transform);
  tTeleport g_Teleport = nullptr;

  std::mutex g_Mutex;                         // the list (the game's code is called outside it)
  std::vector<Spawn> g_Spawns;
  bool g_TakeAvailable = false, g_ControlCode = false;
  char g_TakeWhy[200] = "Not checked yet";
  // The game's own looks (2026-11-29, design A): the code as known (g_LookCode; Icarus's give-back's, g_LookBackCode),
  // the customization components' classes as the game's type infos give them, applyCustomization, the config switch
  // ([Pose] LookBackByCopy); the look entities noted as the game makes them (any thread, under g_LookMutex: their Looks[]
  // row, the give-back one or the look's); the characters a take left in a look (its give-back not done, for the "he
  // wears it already" line) and the give-backs waiting for the missions (LookWait), both under g_LookMutex: the
  // characters' destructors drop theirs (CharacterDestroyed, from place_hold::Forget: review A, a new character at a
  // gone one's address isn't taken for him); g_LookWatched: how many both hold (the destructors' lock-free test)
  bool g_LookCode = false, g_LookBackCode = false;
  char g_LookWhy[200] = "Not checked yet";
  std::atomic<bool> g_LookBackOn{ true };
  unsigned g_CompFirst = 0, g_CompLast = 0, g_ClientCompFirst = 0, g_ClientCompLast = 0;
  typedef __int64(__fastcall* tApplyCustomization)(__int64 character, __int64 args);
  tApplyCustomization g_Apply = nullptr;
  struct LookNote
  {
    __int64 Entity;
    int Look;
    bool Back;
  };
  std::mutex g_LookMutex;
  std::vector<LookNote> g_LookNotes;
  struct LookLeftOn
  {
    __int64 Server;
    int Look;
    int Take;
  };
  std::vector<LookLeftOn> g_LookLeftOn;
  // A give-back's own look not sent for the missions (a mission ran, started or stopped, or its world was in, or that
  // couldn't be read, at his give-back; review A, the skeptic's rule kept: no Apply while not clear): his character, his
  // spawner, the take, his place's group (its missions read again), the tools' look's parts (he must still wear exactly
  // these) and his own (put back), since when, the next read; Gone: the game destroyed him (dropped, nothing sent)
  struct LookPending
  {
    __int64 Server, Spawner;
    int Look, Take, Group;
    char Template[128];
    __int64 Keys[32];
    int KeyCount;
    __int64 Before[32];
    int BeforeCount;
    ULONGLONG Since, NextAt;
    bool Gone;
  };
  std::vector<LookPending> g_LookPending;
  const size_t MaxLookPending = 4;
  const ULONGLONG LookPendingEveryMs = 1000;
  std::atomic<int> g_LookWatched{ 0 };
  // The character sets held in for takes (under g_Mutex): each wanted of the hooks while any take holds it. A story
  // place's (its group Story, 2026-11-23) isn't let go when its last take is: Letting, it stays wanted (and counted
  // in MaxSetHolds) till LettingGo, on the server's thread, finds its guard flag allows it (C1) and, for a row whose
  // OnLeave also sends an event into a mission's world (Sets[].LetGoMission: Plastic's #30; Icarus's #10 is never held),
  // that mission alone reads clear (story_reads::MissionWorldClear), then lets it go and switches its trigger off again
  // if the tools switched it on (Enabled) and the story doesn't have it on now (C2); a new take of it meanwhile takes
  // it back. Wanted is all the tools do: the hooks answer "in" for it only while they can (not through a loading
  // screen, Faith's death or respawn, or the game's exit). Before*: the progression when it was first held (its
  // after-read's); MissionKept: missions weren't clear while it was held (a take of it given back for them, or kept in
  // for its LetGoMission's 0), MissionWhy the first such why (its after-read's note)
  struct SetHold
  {
    unsigned Flags;
    int Users;
    bool Enabled;           // its trigger's switch-on asked by the tools for it (util::hooks::EnableCharacterSet; done
                            // on the camera hook's thread: CharacterSetEnabled says how it went)
    int Group;              // pose_spawn_catalog::Sets[].Group
    bool Letting;
    ULONGLONG LettingAt;    // (Letting) its flags read next at (0: at the next pass)
    bool KeptLogged;        // (Letting) kept in for its guard or its story state's read: logged
    bool WorldKeptLogged;   // (Letting) kept in for its LetGoMission: logged
    bool MissionKept;
    char MissionWhy[400];
    int BeforeStatus[story_reads::StoryFlagCount];
    int BeforeValue[story_reads::StoryFlagCount];
  };
  SetHold g_SetHolds[MaxSetHolds] = {};
  // The catalog's rows' Modes as checked against Util/Hooks.cpp's table at Init (CheckSetModes): 0 for a row they
  // disagree on (not brought in), and for one both have at 0 (never held: Icarus's #10); g_SetAgreed tells them apart
  int g_SetMode[pose_spawn_catalog::SetCount] = {};
  bool g_SetAgreed[pose_spawn_catalog::SetCount] = {};
  int RowMode(int row)
  {
    return row >= 0 && row < pose_spawn_catalog::SetCount ? g_SetMode[row] : 0;
  }
  bool StoryGroup(int group)
  {
    return group >= 0 && group < pose_spawn_catalog::GroupCount && pose_spawn_catalog::Groups[group].Story;
  }
  // Under g_Mutex: a hold of that set (shared, a Letting one of it taken back, else a free one): its place, -1 the hooks
  // refused it. fresh: a new hold (not shared or taken back); takenBack: a Letting one taken back (no take held it)
  int HoldSet(unsigned flags, int group, bool* fresh = nullptr, bool* takenBack = nullptr)
  {
    if (fresh)
      *fresh = false;
    if (takenBack)
      *takenBack = false;
    for (int k = 0; k < MaxSetHolds; ++k)
      if (g_SetHolds[k].Users > 0 && g_SetHolds[k].Flags == flags)
      {
        ++g_SetHolds[k].Users;
        return k;
      }
    for (int k = 0; k < MaxSetHolds; ++k)
      if (g_SetHolds[k].Letting && g_SetHolds[k].Flags == flags)
      {
        g_SetHolds[k].Users = 1;
        g_SetHolds[k].Letting = false;
        g_SetHolds[k].KeptLogged = false;
        g_SetHolds[k].WorldKeptLogged = false;
        util::log::Write("Character sets: %s: taken back by a new take before it was let go (still held in)",
          StoryGroup(g_SetHolds[k].Group) ? pose_spawn_catalog::Groups[g_SetHolds[k].Group].Label : "a set");
        if (takenBack)
          *takenBack = true;
        return k;
      }
    for (int k = 0; k < MaxSetHolds; ++k)
      if (g_SetHolds[k].Users <= 0 && !g_SetHolds[k].Letting)
      {
        if (!util::hooks::WantCharacterSet(flags, true))
          return -1;
        g_SetHolds[k] = SetHold{};
        g_SetHolds[k].Flags = flags;
        g_SetHolds[k].Users = 1;
        g_SetHolds[k].Group = group;
        if (fresh)
          *fresh = true;
        return k;
      }
    return -1;
  }
  // Under g_Mutex: a take's hold let go: a set's at once, a story place's left Letting (LettingGo lets it go)
  void LetSetGo(int& hold)
  {
    if (hold >= 0 && hold < MaxSetHolds && --g_SetHolds[hold].Users <= 0)
    {
      SetHold& h = g_SetHolds[hold];
      if (StoryGroup(h.Group))
      {
        h.Users = 0;
        h.Letting = true;
        h.LettingAt = 0;
        h.KeptLogged = false;
        h.WorldKeptLogged = false;
      }
      else
      {
        util::hooks::WantCharacterSet(h.Flags, false);
        h = SetHold{};
      }
    }
    hold = -1;
  }
  // The zones held for spawns (under g_Mutex): each a pose_zones key, shared by the spawns of that zone
  struct ZoneHold
  {
    char Zone[16];
    int Layer;
    int Users;
    bool In;                // at the last read (NoteHeldZones)
    ULONGLONG OutAt;        // seen out since (0: not, or never in yet)
  };
  ZoneHold g_ZoneHolds[pose_zones::MaxZones] = {};
  int ZoneKey(int hold)
  {
    return 0x5053 * 16 + hold + 1;   // (the Pose window's keys: its own, not 0)
  }
  // Why a held zone isn't in now (any thread)
  char const* ZoneOutWhy(int hold)
  {
    return pose_zones::StreamingPaused() ? "Faith isn't spawned: the zones wait for her" : pose_zones::StateOf(ZoneKey(hold)) ==
      pose_zones::Zone_NotFound ? "not in the zone streamer's data now" : pose_zones::FocusIn(ZoneKey(hold)) ? "still loading" :
      "held back: the zone streaming is at its limits, or its district is set to Never";
  }
  void ZonesFullText(char* text, size_t size)
  {
    _snprintf_s(text, size, _TRUNCATE, "%d far zones are held for spawned ones already (the camera's zone holder holds %d at "
      "most): spawn in a held zone, or remove one from another zone first", pose_zones::MaxZones, pose_zones::MaxZones);
  }
  // Under g_Mutex (the server's thread): the held zones that went out since the last read, and those back in, a line each
  void NoteHeldZones(ULONGLONG now)
  {
    char names[2][96] = {};
    int counts[2] = {}, first = -1;
    for (int k = 0; k < pose_zones::MaxZones; ++k)
    {
      ZoneHold& h = g_ZoneHolds[k];
      bool in = h.Users > 0 && pose_zones::StateOf(ZoneKey(k)) == pose_zones::Zone_In;
      if (h.Users <= 0 || in == h.In)
        continue;
      if (!in || h.OutAt)
      {
        if (++counts[in] <= 8)
        {
          size_t n = strlen(names[in]);
          _snprintf_s(names[in] + n, sizeof(names[in]) - n, _TRUNCATE, "%s%s", n ? ", " : "", h.Zone);
        }
        if (!in && first < 0)
          first = k;
      }
      h.In = in;
      h.OutAt = in ? 0 : now;
    }
    if (counts[0])
      util::log::Warning("Pose: %d held zone%s went out (%s%s): %s; one spawned from it may go with it", counts[0],
        counts[0] == 1 ? "" : "s", names[0], counts[0] > 8 ? ", ..." : "", ZoneOutWhy(first));
    if (counts[1])
      util::log::Write("Pose: %d held zone%s in again (%s%s)", counts[1], counts[1] == 1 ? " is" : "s are", names[1],
        counts[1] > 8 ? ", ..." : "");
  }
  // Under g_Mutex: a hold of that zone (an existing one shared, else a free one), -1 when all are taken by others
  int HoldZone(char const* zone, int layer)
  {
    for (int k = 0; k < pose_zones::MaxZones; ++k)
      if (g_ZoneHolds[k].Users > 0 && g_ZoneHolds[k].Layer == layer && !strcmp(g_ZoneHolds[k].Zone, zone))
      {
        ++g_ZoneHolds[k].Users;
        return k;
      }
    for (int k = 0; k < pose_zones::MaxZones; ++k)
      if (g_ZoneHolds[k].Users <= 0)
      {
        if (!pose_zones::Want(ZoneKey(k), zone, layer))
          return -1;
        strncpy_s(g_ZoneHolds[k].Zone, zone, _TRUNCATE);
        g_ZoneHolds[k].Layer = layer;
        g_ZoneHolds[k].Users = 1;
        return k;
      }
    return -1;
  }
  // Under g_Mutex: the spawn's hold let go (the zone too, once no spawn holds it)
  void LetZoneGo(int& hold)
  {
    if (hold < 0 || hold >= pose_zones::MaxZones)
    {
      hold = -1;
      return;
    }
    if (--g_ZoneHolds[hold].Users <= 0)
    {
      pose_zones::Release(ZoneKey(hold));
      g_ZoneHolds[hold] = ZoneHold{};
    }
    hold = -1;
  }
  bool QuitStored();
  bool GameQuitStored();
  // Under g_Mutex: all the spawn's holds let go (a mission kind's world: its want, once; replay_assetlog lets the world
  // go 2 s after its last spawn's). A story take given back for the missions (MissionGiveBack): its set's hold marked
  // MissionKept first, for its after-read
  void LetZonesGo(Spawn& s)
  {
    // At a quit: its holds left to the game (HoldsLeft), let go if the close is taken as cancelled; its lone bundle let go by
    // pose_lone once the level is gone
    if (QuitStored())
    {
      s.HoldsLeft = s.ZoneHold >= 0 || s.SharedHolds.any() || s.SetHold >= 0 || s.WorldUser || (s.LoneUser && s.LoneHandle);
      // (a lone spawn's lend ends as at its spawn's end, its bundle kept: pose_lone's own order for a character made)
      bool memory = s.Lone >= 0 && s.Lone < pose_spawn_catalog::LoneCount && pose_spawn_catalog::Lones[s.Lone].InMemory;
      if (s.LoneUser && s.LoneHandle)
        pose_lone::LendOver(s.LoneHandle, s.Id, GameQuitStored() ? (memory ? "the game's quit" : "the game's quit: its bundle "
          "let go once the level is gone") : memory ? "the game's window was asked to close" : "the game's window was asked to "
          "close: its bundle kept while the close stands");
      return;
    }
    s.HoldsLeft = false;
    LetZoneGo(s.ZoneHold);
    for (int k = 0; k < pose_zones::MaxZones; ++k)
      if (s.SharedHolds[k])
      {
        int hold = k;
        LetZoneGo(hold);
      }
    s.SharedHolds.reset();
    if (s.MissionGiveBack[0] && s.SetHold >= 0 && s.SetHold < MaxSetHolds && !g_SetHolds[s.SetHold].MissionKept)
    {
      g_SetHolds[s.SetHold].MissionKept = true;
      _snprintf_s(g_SetHolds[s.SetHold].MissionWhy, sizeof(g_SetHolds[s.SetHold].MissionWhy), _TRUNCATE, "a take of it was "
        "given back for the missions (%s)", s.MissionGiveBack);
    }
    s.MissionGiveBack[0] = 0;
    LetSetGo(s.SetHold);
    if (s.WorldUser && s.World >= 0 && s.World < pose_spawn_catalog::WorldCount)
      replay_assetlog::WantPoseWorld(pose_spawn_catalog::Worlds[s.World].Mission, false);
    s.WorldUser = false;
    // (a lone spawn's bundle: pose_lone lets it go by its own order once nothing made from it is left, the lend ended at
    // once if no character came of it)
    if (s.LoneUser && s.LoneHandle)
      pose_lone::ReleaseBundle(s.LoneHandle, s.Id, s.Message[0] ? s.Message : "its spawn ended");
    s.LoneUser = false;
  }
  int g_NextId = 1;
  // The Diagnostics bundle test asked (LoadTest, under g_Mutex: its rows, -1 none) and its last word (LoadTestNote)
  int g_TestLone = -1, g_TestAlt = -1;
  ULONGLONG g_TestAt = 0, g_TestQueueSince = 0;   // (... since: its big load waits for the job queue, 0 not)
  char g_TestNote[300] = "";
  std::atomic<bool> g_MenuWatch{ false };
  bool g_Watching = false;                    // (the server's thread's)
  ULONGLONG g_LoggedAt = 0;                   // (the server's thread's)
  int g_PlacedLast = 0;                       // (the server's thread's: the last one in place looked at)
  ULONGLONG g_ZonesReadAt = 0;                // (the server's thread's)
  std::atomic<ULONGLONG> g_ServerSeenAt{ 0 };
  // The game's quit, stored lock-free by QuitAsked and served by ServeQuit. g_QuitWindowAt: WM_CLOSE's time, bit 0 set
  // when the hang watch couldn't read the game's quit. g_QuitAt, g_QuitMarks, g_QuitDone: server thread. A blind close is
  // taken as cancelled after 30 s with the server still updating, the time the hang watch gives a quit it can read (Main.cpp
  // QuitMaxSeconds; it can't end a blind one)
  const ULONGLONG QuitCancelMs = 10000, QuitCancelBlindMs = 30000, QuitBlindMs = 2000;
  std::atomic<ULONGLONG> g_QuitWindowAt{ 0 }, g_QuitGameAt{ 0 };
  ULONGLONG g_QuitAt = 0;
  bool g_QuitDone = false;
  struct QuitMark
  {
    int Id;
    int StandIn;
    bool Take;
  };
  std::vector<QuitMark> g_QuitMarks;
  std::atomic<int> g_QuitMarked{ 0 }, g_QuitLeft{ -1 }, g_LiveNow{ 0 };
  bool QuitStored()
  {
    return g_QuitWindowAt.load() || g_QuitGameAt.load();
  }
  bool GameQuitStored()
  {
    return g_QuitGameAt.load() != 0;
  }
  // The time from a stamp to now; a stamp later than now counts as now (0). Spawn and Take (the game's thread) stamp a
  // spawn's AskedAt, and LoadTest (the menu) g_TestAt, maybe after ServerUpdate read now: now - stamp on these unsigned
  // times then wrapped to about 1.8e19 ms and its first step failed at once (the check of FINAL 3.3; PoseLone.cpp's own)
  ULONGLONG Since(ULONGLONG now, ULONGLONG stamp)
  {
    return now > stamp ? now - stamp : 0;
  }
  // The rows' camera triggers as last read, for the menu (SetTriggerState: the state + 1; 0 not read; static storage:
  // 0 at start)
  std::atomic<int> g_TriggerStates[pose_spawn_catalog::SetCount];
  // A story place let go (LettingGo, under g_Mutex on the server's thread): its progression read again AfterReadMs
  // later against the one when it was first held (DrainAfterReads, the server's thread)
  struct AfterRead
  {
    int Row;
    ULONGLONG At;
    int BeforeStatus[story_reads::StoryFlagCount];
    int BeforeValue[story_reads::StoryFlagCount];
    bool MissionKept;       // its hold's (SetHold::MissionKept, MissionWhy)
    char MissionWhy[400];
  };
  std::vector<AfterRead> g_AfterReads;        // (under g_Mutex)

  char const* WhatOf(Spawn const& s)
  {
    return s.Take ? "take" : "spawn";
  }

  bool Ended(int state)
  {
    return state == pose_spawn::State_Failed || state == pose_spawn::State_Gone || state == pose_spawn::State_None;
  }

  bool OnItsWay(int state)
  {
    return state == pose_spawn::State_Asking || state == pose_spawn::State_Making || state == pose_spawn::State_Placing ||
      state == pose_spawn::State_Found || state == pose_spawn::State_GivingBack;
  }

  // Under g_Mutex: the one of that id (g_Spawns is in their order), null when it's gone from the list
  Spawn* SpawnOf(int id)
  {
    auto it = std::lower_bound(g_Spawns.begin(), g_Spawns.end(), id, [](Spawn const& s, int i) { return s.Id < i; });
    return it != g_Spawns.end() && it->Id == id ? &*it : nullptr;
  }

  char const* WhatOf(Spawn const& s);   // ("take" or "spawn", below)

  char const* ShortName(char const* name)
  {
    char const* slash = strrchr(name, '/');
    char const* s = slash ? slash + 1 : name;
    return _strnicmp(s, "SpawnTemplate_", 14) == 0 && s[14] ? s + 14 : s;
  }

  // Its route's name in the texts: "its zone 595", "its set Dt_Area07"; a story place's own ("Beatrix's place")
  char const* Its(Spawn const& s)
  {
    return s.Story ? "" : "its ";
  }

  // ---- The checks

  bool CallTargets(BYTE const* base, __int64 callRva, __int64 targetRva)
  {
    return base[callRva] == 0xE8 && callRva + 5 + *(int const*)(base + callRva + 1) == targetRva;
  }

  bool TeleportCodeKnown()
  {
    BYTE const* b = (BYTE const*)g_gameHandle;
    __try
    {
      return !memcmp(b + TeleportRva, TeleportStart, sizeof(TeleportStart)) &&
        CallTargets(b, TeleportSpatialCallRva, SpatialSetTransformRva) && CallTargets(b, TeleportActionCallRva, TeleportRva);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  bool BrainCodeKnown()
  {
    BYTE const* b = (BYTE const*)g_gameHandle;
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      __int64 const* vt = (__int64 const*)(base + BrainVTableRva);
      if (vt[BrainStasisGetterSlot] != base + BrainStasisGetterRva ||
          memcmp(b + BrainStasisGetterRva, BrainStasisGetterBytes, sizeof(BrainStasisGetterBytes)))
        return false;
      g_BrainFirstClass = *(WORD const*)(b + BrainTypeInfoRva + TypeInfoFirstClassOffset);
      g_BrainLastClass = *(WORD const*)(b + BrainTypeInfoRva + TypeInfoLastClassOffset);
      return g_BrainFirstClass > 0 && g_BrainLastClass >= g_BrainFirstClass && g_BrainLastClass - g_BrainFirstClass < 64;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  bool RelaxCodeKnown()
  {
    __int64 base = (__int64)g_gameHandle;
    BYTE const* b = (BYTE const*)g_gameHandle;
    __try
    {
      return *(__int64 const*)(base + BrainVTableRva + RelaxSlot * 8) == base + RelaxRva &&
        !memcmp(b + RelaxRva, RelaxBytes, sizeof(RelaxBytes)) && !memcmp(b + LookClearRva, LookClearBytes, sizeof(LookClearBytes)) &&
        !memcmp(b + ReadySetRva, ReadySetBytes, sizeof(ReadySetBytes)) &&
        !memcmp(b + HasEnemyRva, HasEnemyBytes, sizeof(HasEnemyBytes));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  bool PoolCodeKnown()
  {
    if (g_PoolCode < 0)
    {
      BYTE const* base = (BYTE const*)g_gameHandle;
      BYTE const* code[] = { PoolCode0, PoolCode1, PoolCode2, PoolCode3, PoolCode4, PoolCode5, PoolCode6, PoolCode7 };
      size_t sizes[] = { sizeof(PoolCode0), sizeof(PoolCode1), sizeof(PoolCode2), sizeof(PoolCode3), sizeof(PoolCode4),
        sizeof(PoolCode5), sizeof(PoolCode6), sizeof(PoolCode7) };
      int bad = -1;
      __try
      {
        for (int i = 0; i < 8 && bad < 0; ++i)
          if (memcmp(base + PoolCodeRvas[i], code[i], sizes[i]) != 0)
            bad = i;
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        bad = 0;
      }
      g_PoolCode = bad < 0 ? 1 : 0;
      if (bad < 0)
        util::log::Write("Pose: spawning: the game's AI pool check is as read (each ask's line has its pool)");
      else
        util::log::Warning("Pose: spawning: the game's AI pool check isn't as read (0x%llX): the pools aren't read",
          0x140000000ull + (unsigned long long)PoolCodeRvas[bad]);
    }
    return g_PoolCode == 1;
  }

  bool GetTransformKnown()
  {
    BYTE const* b = (BYTE const*)g_gameHandle;
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      return *(__int64 const*)(base + ServerCharacterVTableRva + GetTransformSlot * 8) == base + GetTransformRva &&
        !memcmp(b + GetTransformRva, GetTransformBytes, sizeof(GetTransformBytes));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  bool ControlCodeKnown()
  {
    BYTE const* b = (BYTE const*)g_gameHandle;
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      return *(__int64 const*)(base + SpawnerVTableRva + SpawnerTakeControlSlot * 8) == base + SpawnerTakeControlRva &&
        *(__int64 const*)(base + SpawnerVTableRva + SpawnerReturnControlSlot * 8) == base + SpawnerReturnControlRva &&
        !memcmp(b + TakeControlSetRva, TakeControlSetBytes, sizeof(TakeControlSetBytes)) &&
        !memcmp(b + ReturnControlClearRva, ReturnControlClearBytes, sizeof(ReturnControlClearBytes)) &&
        !memcmp(b + TakeControlTestRva, TakeControlTestBytes, sizeof(TakeControlTestBytes));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // ---- The game's side (server thread)

  bool CharacterPlace(__int64 character, float* place)
  {
    __try
    {
      if (character < 0x10000 || *(__int64 const*)character != (__int64)g_gameHandle + ServerCharacterVTableRva)
        return false;
      if (*(unsigned const*)(character + EntityFlagsOffset) & EntityGoingFlag)
        return false;
      BYTE const* components = *(BYTE const* const*)(character + CharacterComponentsOffset);
      if ((__int64)components < 0x10000)
        return false;
      float p[3];
      memcpy(p, components + 0x40 + ((__int64)components[9] + 2 * components[0xA]) * 0x20, sizeof(p));
      if (!(std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2])))
        return false;
      memcpy(place, p, sizeof(p));
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // Where the game has it: the 4 rows getTransform copies (16-byte aligned out), not while it's going
  bool ReadTransform(__int64 character, float* rows)
  {
    __try
    {
      if (character < 0x10000 || *(__int64 const*)character != (__int64)g_gameHandle + ServerCharacterVTableRva)
        return false;
      if (*(unsigned const*)(character + EntityFlagsOffset) & EntityGoingFlag)
        return false;
      BYTE const* components = *(BYTE const* const*)(character + CharacterComponentsOffset);
      if ((__int64)components < 0x10000)
        return false;
      float r[16];
      memcpy(r, components + 0x10 + ((__int64)components[9] + 2 * components[0xA]) * 0x20, sizeof(r));
      for (float v : r)
        if (!std::isfinite(v))
          return false;
      memcpy(rows, r, sizeof(r));
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // A client character's place (PamClientCharacterEntity, vtable 0x141C3C760: its getTransform, slot 24, is the server's
  // 0x1432E1440: the same rows)
  bool ClientPlace(__int64 client, float* place)
  {
    __try
    {
      if (client < 0x10000 || *(__int64 const*)client != (__int64)g_gameHandle + 0x1C3C760)
        return false;
      BYTE const* components = *(BYTE const* const*)(client + CharacterComponentsOffset);
      if ((__int64)components < 0x10000)
        return false;
      float p[3];
      memcpy(p, components + 0x40 + ((__int64)components[9] + 2 * components[0xA]) * 0x20, sizeof(p));
      if (!(std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2])))
        return false;
      memcpy(place, p, sizeof(p));
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // The physics part of the server and of the client copy (+ 0x60): 1 the same, 0 not, -1 not read
  int SamePhysics(__int64 server, __int64 client)
  {
    __try
    {
      if (server < 0x10000 || client < 0x10000)
        return -1;
      __int64 a = *(__int64 const*)(server + 0x60), b = *(__int64 const*)(client + 0x60);
      return a && b ? (a == b ? 1 : 0) : -1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  // What the hold says so far, for a line: "held back N of the game's moves to its server, M to its client copy; ..."
  void HoldText(Spawn const& s, char* out, size_t size)
  {
    place_hold::Stats st;
    if (!s.Held || !place_hold::Read(s.Server, st))
    {
      _snprintf_s(out, size, _TRUNCATE, "%s", !place_hold::Available() ? "not held in place (not available)" :
        "not held in place");
      return;
    }
    char clientAt[64] = "its client copy's place not read";
    float c[3];
    if (st.Client && ClientPlace(st.Client, c))
      _snprintf_s(clientAt, sizeof(clientAt), _TRUNCATE, "its client copy at %.1f %.1f %.1f", c[0], c[1], c[2]);
    char serverAsked[80] = "", clientAsked[80] = "";
    if (st.ServerAskedRead)
      _snprintf_s(serverAsked, sizeof(serverAsked), _TRUNCATE, ", asking %.1f %.1f %.1f %s", st.ServerAsked[0],
        st.ServerAsked[1], st.ServerAsked[2], st.ServerAskedWorld ? "in the world" : "in its parent's space");
    if (st.ClientAskedRead)
      _snprintf_s(clientAsked, sizeof(clientAsked), _TRUNCATE, ", asking %.1f %.1f %.1f %s", st.ClientAsked[0],
        st.ClientAsked[1], st.ClientAsked[2], st.ClientAskedWorld ? "in the world" : "in its parent's space");
    _snprintf_s(out, size, _TRUNCATE, "the game's ControllableTransform writes held back: server %u (first from 0x%X%s), "
      "client copy %u (first from 0x%X%s); the models' setTransform for it %u (first from 0x%X), the teleport's %u; others' "
      "passed on %u; %s", st.ServerDrops, st.ServerFrom, serverAsked, st.ClientDrops, st.ClientFrom, clientAsked,
      st.SetTransforms, st.SetTransformFrom, st.TeleportSetTransforms, st.Passed, clientAt);
  }

  // Its spawner's take-control flag: 1 set, 0 not, -1 not read
  int ReadControl(__int64 spawner)
  {
    if (!g_ControlCode || spawner < 0x10000)
      return -1;
    __try
    {
      if (*(__int64 const*)spawner != (__int64)g_gameHandle + SpawnerVTableRva)
        return -1;
      return (*(BYTE const*)(spawner + SpawnerControlOffset) & SpawnerTakeControlFlag) ? 1 : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  bool CallTeleport(__int64 character, float const* transform)
  {
    __try
    {
      if (!g_Teleport || character < 0x10000 || *(__int64 const*)character != (__int64)g_gameHandle + ServerCharacterVTableRva)
        return false;
      g_Teleport(character, transform);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // Its feet on the spot, facing (x, z) (KSEC streets' PutOn: rows right, up, forward, place)
  bool PutOn(__int64 character, float const* spot, float const* facing)
  {
    float fx = facing[0], fz = facing[1], fl = sqrtf(fx * fx + fz * fz);
    if (!(fl > 1e-3f))
    {
      fx = 0.f;
      fz = 1.f;
      fl = 1.f;
    }
    fx /= fl;
    fz /= fl;
    alignas(16) float transform[16] = { fz, 0.f, -fx, 0.f, 0.f, 1.f, 0.f, 0.f, fx, 0.f, fz, 0.f, spot[0], spot[1] + LiftOnPut,
      spot[2], 1.f };
    return CallTeleport(character, transform);
  }

  // The character's AI brain, 0 if none
  __int64 FindBrain(__int64 character)
  {
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      if (character < 0x10000 || *(__int64 const*)character != base + ServerCharacterVTableRva)
        return 0;
      BYTE const* components = *(BYTE const* const*)(character + CharacterComponentsOffset);
      if ((__int64)components < 0x10000)
        return 0;
      int count = (std::min)((int)components[ComponentCountOffset], MaxComponents);
      for (int i = 0; i < count; ++i)
      {
        BYTE const* entry = components + ComponentEntriesOffset + (__int64)i * ComponentEntrySize;
        unsigned classId = *(WORD const*)entry;
        __int64 component = *(__int64 const*)(entry + ComponentPointerOffset);
        if (classId < g_BrainFirstClass || classId > g_BrainLastClass || component < 0x10000)
          continue;
        if (*(__int64 const*)component == base + BrainVTableRva &&
            *(__int64 const*)(component + BrainCharacterOffset) == character)
          return component;
      }
      return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }

  // Its stasis byte, its animation manager's ready byte (-1: no manager), its readiness; false if unreadable
  bool ReadBrain(__int64 brain, int* stasis, int* ready, int* readiness)
  {
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      if (brain < 0x10000 || *(__int64 const*)brain != base + BrainVTableRva)
        return false;
      *stasis = *(BYTE const*)(brain + BrainStasisOffset);
      __int64 manager = *(__int64 const*)(brain + AnimManagerOffset);
      *ready = manager > 0x10000 ? *(BYTE const*)(manager + AnimReadyOffset) : -1;
      *readiness = *(int const*)(brain + BrainReadinessOffset);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // Whether it has an enemy (KSEC streets' HasEnemy): true (left to the game) when it can't be read
  bool HasEnemy(__int64 brain)
  {
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      __int64 enemies = *(__int64 const*)(brain + BrainEnemiesOffset);
      if (enemies < 0x10000)
        return true;
      __int64 vtable = *(__int64 const*)enemies;
      if (vtable < 0x10000 || *(__int64 const*)(vtable + HasEnemySlot * 8) != base + HasEnemyRva)
        return true;
      __int64 list = *(__int64 const*)(enemies + EnemyListOffset);
      return list && *(__int64 const*)list;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return true;
    }
  }

  // Whether its brain has no enemy manager (exactly 0: an ainpc body's); false when it can't be read
  bool NoEnemyManager(__int64 brain)
  {
    __try
    {
      return *(__int64 const*)(brain + BrainEnemiesOffset) == 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // The game's own "enemy lost" relax (KSEC streets' CallRelax): readiness 1, then the brain's slot 59; ready and
  // readiness after (-1 unread)
  bool CallRelax(__int64 brain, int* readyAfter, int* readinessAfter)
  {
    __int64 base = (__int64)g_gameHandle;
    *readyAfter = *readinessAfter = -1;
    __try
    {
      __int64 vtable = *(__int64 const*)brain;
      if (vtable != base + BrainVTableRva || *(__int64 const*)(vtable + RelaxSlot * 8) != base + RelaxRva)
        return false;
      *(int*)(brain + BrainReadinessOffset) = 1;
      ((void(__fastcall*)(__int64))(base + RelaxRva))(brain);
      __int64 manager = *(__int64 const*)(brain + AnimManagerOffset);
      *readyAfter = manager > 0x10000 ? *(BYTE const*)(manager + AnimReadyOffset) : -1;
      *readinessAfter = *(int const*)(brain + BrainReadinessOffset);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // The group cell's group ([[cell]] - 8), 0 if none
  __int64 PoolCellGroup(__int64 cell)
  {
    if (!cell)
      return 0;
    __int64 p = *(__int64 const*)cell;
    return p ? p - 8 : 0;
  }

  // The room left in the game's AI pool of the spawner's group (max - count; INT_MAX when it has no limit), as the
  // game's own check counts it; -1 if not known. count / max: the pool's (-1 when there's no limit); pool (if given): its
  // number (0 none). Server thread.
  int PoolRoom(__int64 spawner, int* count, int* max, unsigned* poolId = nullptr)
  {
    *count = *max = -1;
    if (poolId)
      *poolId = 0;
    if (!spawner || !PoolCodeKnown())
      return -1;
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      __int64 coordinator = *(__int64 const*)(base + PoolCoordinatorRva);
      if (!coordinator || coordinator == 0x30)
        return -1;
      __int64 manager = *(__int64 const*)(coordinator - 0x30 + 0x608);
      if (!manager)
        return -1;
      __int64 owner = *(__int64 const*)(manager + 0x30);
      __int64 const* first = *(__int64 const* const*)(owner + 0x298);
      __int64 const* last = *(__int64 const* const*)(owner + 0x2A0);
      if (!first || last < first || (unsigned __int64)last - (unsigned __int64)first > 8 * 100000ull)
        return -1;
      int total = 0;   // (group entries walked in all, at most 200000: else not read)
      __int64 group = 0;
      for (__int64 const* c = first; c < last && !group; ++c)
      {
        __int64 g = PoolCellGroup(*c);
        if (!g)
          continue;
        int walked = 0;
        for (BYTE const* e = *(BYTE const* const*)(g + 0x68); e && e < *(BYTE const* const*)(g + 0x70) && walked < 4096;
          e += 16, ++walked)
        {
          if (++total > 200000)
            return -1;
          if (*(__int64 const*)e == spawner)
          {
            group = g;
            break;
          }
        }
      }
      if (!group)
        return INT_MAX;
      unsigned id = *(unsigned const*)(*(__int64 const*)(group + 0x28) + 0x38);
      if (!id)
        return INT_MAX;
      __int64 pools = *(__int64 const*)(*(__int64 const*)(manager + 0x28) + 0x18);
      if (!pools)
        return INT_MAX;
      __int64 pool = 0;
      unsigned n = *(unsigned const*)(pools - 4);
      for (unsigned i = 0; i < n && i < 4096 && !pool; ++i)
      {
        __int64 p = ((__int64 const*)pools)[i];
        if (p && *(unsigned const*)(p + 0x10) == id)
          pool = p;
      }
      if (!pool)
        return INT_MAX;
      if (poolId)
        *poolId = id;
      unsigned most = *(unsigned const*)(pool + 0x14);
      unsigned short lo = *(unsigned short const*)(base + PoolClassRangeRva), hi = *(unsigned short const*)(base + PoolClassRangeRva + 2);
      IMAGE_NT_HEADERS const* nt = (IMAGE_NT_HEADERS const*)(base + ((IMAGE_DOS_HEADER const*)base)->e_lfanew);
      __int64 end = base + nt->OptionalHeader.SizeOfImage;
      unsigned made = 0;
      for (__int64 const* c = first; c < last; ++c)
      {
        __int64 g = PoolCellGroup(*c);
        if (!g || *(unsigned const*)(*(__int64 const*)(g + 0x28) + 0x38) != id)
          continue;
        int walked = 0;
        for (BYTE const* e = *(BYTE const* const*)(g + 0x68); e && e < *(BYTE const* const*)(g + 0x70) && walked < 4096;
          e += 16, ++walked)
        {
          if (++total > 200000)
            return -1;
          __int64 s = *(__int64 const*)e;
          if (!s)
            continue;
          unsigned __int64 listBegin = *(unsigned __int64 const*)(s + 0x148), listEnd = *(unsigned __int64 const*)(s + 0x150);
          made += listEnd >= listBegin ? (unsigned)((listEnd - listBegin) >> 3) : 0u;
          // (a member's type asked of its slot 0 only when its vtable and that slot are in the game's image)
          typedef __int64(__fastcall* TypeFn)(__int64);
          __int64 vtable = *(__int64 const*)s, slot0 = vtable >= base && vtable < end - 8 ? *(__int64 const*)vtable : 0;
          if (slot0 < base || slot0 >= end)
            return -1;
          __int64 type = ((TypeFn)slot0)(s);
          unsigned short classId = type ? *(unsigned short const*)(type + 0x28) : 0;
          if (type && (unsigned)(classId - lo) <= (unsigned)(hi - lo) && (*(BYTE const*)(s + 0x108) & 8))
            ++made;
        }
      }
      *count = (int)made;
      *max = most == 0xFFFFFFFFu ? -1 : (int)(std::min)(most, (unsigned)INT_MAX);
      if (most == 0xFFFFFFFFu)
        return INT_MAX;
      return made >= most ? 0 : (int)(std::min)(most - made, (unsigned)INT_MAX);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  // ---- The steps (server thread, each on a copy of the spawn: the game's code is called outside the list's lock)

  void Say(Spawn& s, char const* format, ...)
  {
    va_list args;
    va_start(args, format);
    _vsnprintf_s(s.Message, sizeof(s.Message), _TRUNCATE, format, args);
    va_end(args);
  }

  char const* EndText(int why)
  {
    switch (why)
    {
    case util::hooks::StandInEnd_NoneMade:
      return "its spawner made none within 15 s (at its limit, waiting to spawn out of sight, or turned down by the game's "
        "AI pool)";
    case util::hooks::StandInEnd_NoSpawner:
      return "its spawner wasn't on with room for one more any more";
    case util::hooks::StandInEnd_AllTried:
      return "its spawner was busy";
    case util::hooks::StandInEnd_NotSent:
      return "Spawn wasn't sent to its spawner (gone, switched off, or its spawn state or its mission world's checks read "
        "just before it said no: see CT.log)";
    case util::hooks::StandInEnd_Quitting:
      return "the game is quitting";
    case util::hooks::StandInEnd_Destroyed:
      return "the game took it out of the level (a level unloading, or its own reasons)";
    case util::hooks::StandInEnd_NotLive:
      return "it isn't a live character any more (dead, or being taken out)";
    case util::hooks::StandInEnd_Removed:
      return "removed";
    case util::hooks::StandInEnd_OtherTemplate:
      return "its spawner makes another character now (its template index, or its zone's look, changed)";
    default:
      return "gone (why isn't known: see CT.log)";
    }
  }

  bool StillMade(Spawn const& s)
  {
    return s.StandIn && s.Server && util::hooks::StandInCharacter(s.StandIn) == s.Server;
  }

  // Its held zone isn't in now
  bool ZoneOut(Spawn const& s)
  {
    return s.ZoneHold >= 0 && pose_zones::StateOf(ZoneKey(s.ZoneHold)) != pose_zones::Zone_In;
  }

  void GoneNow(Spawn& s, char const* where)
  {
    if (s.Take)
      place_hold::Release(s.Server);
    int why = util::hooks::StandInEnded(s.StandIn);
    s.State = pose_spawn::State_Gone;
    s.Destroyed = true;
    char zoneText[64] = "";
    if (ZoneOut(s))
      _snprintf_s(zoneText, sizeof(zoneText), _TRUNCATE, " (its zone %s isn't in now)", s.Zone);
    else if (s.Take)
      strcpy_s(zoneText, " (its zone or set went?)");
    Say(s, "Gone: %s%s", EndText(why), zoneText);
    util::log::Write("Pose: spawn #%d (%s): gone %s: %s%s", s.Id, ShortName(s.Template), where, EndText(why), zoneText);
    s.Server = 0;
  }

  void Fail(Spawn& s, bool removeIt, char const* format, ...)
  {
    // (the whole text to CT.log; one too long for Message cut there, ending in where the rest is)
    char text[1024];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
    va_end(args);
    const char cut[] = "... (all of it in CT.log)";
    if (strlen(text) < sizeof(s.Message))
      strcpy_s(s.Message, text);
    else
      _snprintf_s(s.Message, sizeof(s.Message), _TRUNCATE, "%.*s%s", (int)(sizeof(s.Message) - sizeof(cut)), text, cut);
    s.State = pose_spawn::State_Failed;
    if (s.Take)
      place_hold::Release(s.Server);
    if (removeIt && s.StandIn)
      util::hooks::RemoveStandIn(s.StandIn);
    util::log::Warning("Pose: spawn #%d (%s) failed: %s%s", s.Id, ShortName(s.Template), text,
      removeIt && s.StandIn ? " (taken out of the level)" : "");
    s.Server = 0;
  }

  // Asking, its zone not in yet: waited for till ZoneInMs after its ask, then failed
  void WaitForZone(Spawn& s, ULONGLONG now)
  {
    ULONGLONG waited = Since(now, s.AskedAt);
    char const* why = ZoneOutWhy(s.ZoneHold);
    if (waited >= ZoneInMs)
      Fail(s, false, "Its zone %s isn't in %.0f s after it was asked for (%s)", s.Zone, waited / 1000.0, why);
    else if (waited >= ZoneHeldBackMs)
      Say(s, "Bringing its zone %s in (%.0f s; %s)...", s.Zone, waited / 1000.0, why);
    else
      Say(s, "Bringing its zone %s in (%.0f s)...", s.Zone, waited / 1000.0);
  }

  // One made with no AI player is left alone: its post-spawn was skipped, its brain may not be set up
  void ReadAndRelax(Spawn& s, ULONGLONG now, char const* why, bool relax = true)
  {
    if (s.NoAi)
      return;
    __int64 brain = FindBrain(s.Server);
    int stasis = -1, ready = -1, readiness = -1;
    if (!brain || !ReadBrain(brain, &stasis, &ready, &readiness))
    {
      if (!s.BrainLogged)
        util::log::Write("Pose: spawn #%d (%s): no AI brain found on the server character 0x%I64X (its stasis and readiness "
          "aren't read)", s.Id, ShortName(s.Template), s.Server);
      s.BrainLogged = true;
      s.Stasis = s.Ready = s.Readiness = -1;
      return;
    }
    if (s.Stasis == 1 && stasis == 0)
    {
      s.Woke = true;
      if (!s.WokeLogged)
        util::log::Warning("Pose: spawn #%d (%s): its AI was let out of stasis by the game: it may walk off or fight",
          s.Id, ShortName(s.Template));
      s.WokeLogged = true;
    }
    s.Stasis = stasis;
    s.Ready = ready;
    s.Readiness = readiness;
    if (ready != 1 || !relax)
      return;
    if (!g_RelaxCode)
    {
      if (!s.BrainLogged)
        util::log::Write("Pose: spawn #%d (%s): its animation manager is ready (stiff), and the game's relax step isn't as "
          "read: left so", s.Id, ShortName(s.Template));
      s.BrainLogged = true;
      return;
    }
    if (s.Relaxes >= MaxRelaxes || (s.Relaxes > 0 && now - s.RelaxedAt < RelaxEveryMs))
      return;
    if (NoEnemyManager(brain))
    {
      if (!s.BrainLogged)
        util::log::Write("Pose: spawn #%d (%s): ready, but no enemy manager on this body: the relax step isn't for it", s.Id,
          ShortName(s.Template));
      s.BrainLogged = true;
      return;
    }
    // (the game's "enemy lost" step only on one with no enemy, as KSEC streets does: one that fights is left to the game)
    if (HasEnemy(brain))
    {
      if (!s.EnemyLogged)
        util::log::Write("Pose: spawn #%d (%s): ready, but it has an enemy (or its enemies can't be read): not relaxed while "
          "it has one", s.Id, ShortName(s.Template));
      s.EnemyLogged = true;
      return;
    }
    s.EnemyLogged = false;
    int readyAfter = -1, readinessAfter = -1;
    bool called = CallRelax(brain, &readyAfter, &readinessAfter);
    ++s.Relaxes;
    s.RelaxedAt = now;
    util::log::Write("Pose: spawn #%d (%s): %s, relaxed (the game's \"enemy lost\" step: readiness 1, the brain's slot 59)"
      "%s: ready %d -> %d, readiness %d -> %d, stasis %d (%d of at most %d)", s.Id, ShortName(s.Template), why,
      called ? "" : " - NOT called (the brain isn't as read)", ready, readyAfter, readiness, readinessAfter, stasis, s.Relaxes,
      MaxRelaxes);
    if (called)
    {
      s.Ready = readyAfter;
      s.Readiness = readinessAfter;
    }
    s.BrainLogged = true;
  }

  // ---- A mission kind's world (2026-11-23, route W; replay_assetlog's "The Pose window's mission world" brings it in
  // and lets it go: this only reads it, for the spawn's own want)

  char const* WorldStateText(int state)
  {
    switch (state)
    {
    case replay_assetlog::PoseWorld_None:
      return "not asked for yet";
    case replay_assetlog::PoseWorld_Asked:
      return "asked for";
    case replay_assetlog::PoseWorld_In:
      return "in";
    case replay_assetlog::PoseWorld_Going:
      return "let go";
    case replay_assetlog::PoseWorld_Refused:
      return "refused";
    case replay_assetlog::PoseWorld_Lost:
      return "lost";
    case replay_assetlog::PoseWorld_GameOwn:
      return "the game's";
    default:
      return "?";
    }
  }

  // The spawn's world as it concerns its want (logged when that changes)
  int WorldNow(Spawn& s, char* why, size_t whySize, ULONGLONG* inAt)
  {
    int state = replay_assetlog::PoseWorldNow(pose_spawn_catalog::Worlds[s.World].Mission, s.WorldCycle, why, whySize, inAt);
    if (state != s.WorldState)
    {
      util::log::Write("Pose: spawn #%d (%s): %s' world %s%s%s", s.Id, ShortName(s.Template),
        pose_spawn_catalog::Worlds[s.World].Mission, WorldStateText(state), why && why[0] ? ": " : "", why ? why : "");
      s.WorldState = state;
    }
    return state;
  }

  // Once it's being made or made: its world still in (true), else the spawn ended: taken out of the level if it's still
  // made (its spawner goes with the world, and the character very likely does too [inferred]; skeptic A6: it isn't just
  // forgotten), gone if not
  bool WorldStillIn(Spawn& s, char const* when)
  {
    if (s.World < 0 || s.World >= pose_spawn_catalog::WorldCount)
      return true;
    char why[300] = "";
    int state = WorldNow(s, why, sizeof(why), nullptr);
    if (state == replay_assetlog::PoseWorld_In)
      return true;
    char const* mission = pose_spawn_catalog::Worlds[s.World].Mission;
    if (StillMade(s) || (s.StandIn && s.State == pose_spawn::State_Making))
    {
      Fail(s, true, "%s' world went %s (%s: %s)", mission, when, WorldStateText(state), why[0] ? why : "see CT.log");
      return false;
    }
    if (s.Take)
      place_hold::Release(s.Server);
    s.State = pose_spawn::State_Gone;
    s.Destroyed = true;
    s.Server = 0;
    Say(s, "Gone: %s' world went (%s: %s)", mission, WorldStateText(state), why[0] ? why : "see CT.log");
    util::log::Write("Pose: spawn #%d (%s): gone %s: %s' world went (%s: %s)", s.Id, ShortName(s.Template), when, mission,
      WorldStateText(state), why[0] ? why : "see CT.log");
    return false;
  }

  void DiagnoseOtherAsk(Spawn& s, __int64 spawner);

  // Asking, with a mission kind's world: waited for while it's asked for (ZoneInMs from when the spawn first sees it
  // asked for its cycle, as the world's own count from its ask) or not yet (WorldAskWaitMs from the spawn's ask), its
  // refusal or loss the spawn's failure; once in, that world's own spawner of it (the fence's, once closed) asked for one
  // within WorldSpawnersMs
  void StepAskingWorld(Spawn& s, ULONGLONG now)
  {
    pose_spawn_catalog::MissionWorld const& w = pose_spawn_catalog::Worlds[s.World];
    char why[300] = "";
    ULONGLONG inAt = 0;
    int state = WorldNow(s, why, sizeof(why), &inAt);
    if (state == replay_assetlog::PoseWorld_Refused || state == replay_assetlog::PoseWorld_Lost ||
        state == replay_assetlog::PoseWorld_GameOwn)
    {
      Fail(s, false, "%s", why[0] ? why : state == replay_assetlog::PoseWorld_GameOwn ? "Its mission runs: its world is the "
        "game's" : "Its mission's world couldn't be brought in (see CT.log)");
      return;
    }
    if (state == replay_assetlog::PoseWorld_Going)
    {
      Fail(s, false, "%s' world went before it was made (%s)", w.Mission, why[0] ? why : "see CT.log");
      return;
    }
    if (state != replay_assetlog::PoseWorld_In)
    {
      if (state == replay_assetlog::PoseWorld_Asked && !s.WorldAskedAt)
        s.WorldAskedAt = now;
      if (!s.WorldAskedAt)
      {
        if (Since(now, s.AskedAt) >= WorldAskWaitMs)
        {
          Fail(s, false, "%s' world wasn't asked for within %.0f s of the spawn's ask (%s%s%s)", w.Mission,
            WorldAskWaitMs / 1000.0, WorldStateText(state), why[0] ? ": " : "", why);
          return;
        }
      }
      else if (now - s.WorldAskedAt >= ZoneInMs)
      {
        Fail(s, false, "%s' world didn't come in within %.0f s of being asked for (%s%s%s)", w.Mission, ZoneInMs / 1000.0,
          WorldStateText(state), why[0] ? ": " : "", why);
        return;
      }
      if (state == replay_assetlog::PoseWorld_None && why[0])
        Say(s, "%s (%.0f s)...", why, Since(now, s.AskedAt) / 1000.0);
      else
        Say(s, "Bringing %s' world in (%.0f s%s%s)...", w.Mission, Since(now, s.WorldAskedAt ? s.WorldAskedAt : s.AskedAt) /
          1000.0, why[0] ? ": " : "", why);
      return;
    }
    // In: that world's own spawner of it (the fence's, by the hooks' latest notes: on, with room, none asked of it)
    __int64 spawners[pose_spawn_catalog::MaxWorldSpawners * 2] = {};
    int n = replay_assetlog::PoseWorldSpawners(w.Mission, s.Template, spawners, (int)_countof(spawners));
    __int64 chosen = 0;
    for (int i = 0; i < n && !chosen; ++i)
      if (std::find(s.Tried.begin(), s.Tried.end(), spawners[i]) == s.Tried.end())
        chosen = spawners[i];
    if (!chosen)
    {
      if (inAt && now - inAt < WorldSpawnersMs)
      {
        Say(s, "%s' world is in: looking for its spawner of it...", w.Mission);
        return;
      }
      if (n < 0)
        Fail(s, false, "%s' world came in, but its spawner fence didn't close within %.0f s (a loading screen, or a pause in "
          "the server's updates, held it): none asked", w.Mission, WorldSpawnersMs / 1000.0);
      else
        Fail(s, false, "%s' world came in, but its spawner of it isn't on with room (it makes one per stream-in: brought in "
          "again after this one goes), or its data couldn't be read (see CT.log)", w.Mission);
      return;
    }
    int poolCount = -1, poolMax = -1;
    int room = PoolRoom(chosen, &poolCount, &poolMax);
    // Asked only while its world's StreamOut wouldn't save its spawners' state and its own mission is neither starting
    // nor running (read now; read again at the send, PoseSendDecision); a read that's busy now is asked again
    {
      char saveWhy[600] = "";
      int saves = replay_assetlog::PoseWorldStreamOutSaves(w.Mission, saveWhy, sizeof(saveWhy));
      if (saves == -2 && (!s.WorldBusySince || now - s.WorldBusySince < WorldBusyMs))
      {
        if (!s.WorldBusySince)
          s.WorldBusySince = now;
        Say(s, "%s' world: its own mission can't be read now: asked again (%.1f s)...", w.Mission,
          (now - s.WorldBusySince) / 1000.0);
        return;
      }
      s.WorldBusySince = 0;
      if (saves != 0)
      {
        Fail(s, false, "Its mission's world would keep its spawners' state when it streams out again, or its own mission is "
          "starting or running, or that couldn't be read (see CT.log): a spawn now could use up one of that mission's own "
          "spawns for good, so none is asked");
        util::log::Write("Pose: spawn #%d (%s): not asked of %s' world's own spawner 0x%I64X: %s", s.Id, ShortName(s.Template),
          w.Mission, chosen, saveWhy[0] ? saveWhy : "its gate wasn't read");
        return;
      }
    }
    int refused = util::hooks::StandInRefused_No;
    int id = util::hooks::AskStandInFor(s.Template, util::hooks::StandInOwner_Pose, chosen, &refused);
    if (!id)
    {
      Fail(s, false, "%s", refused == util::hooks::StandInRefused_Unknown ? "The game's spawners aren't as the tools know "
        "them (see CT.log)" : refused == util::hooks::StandInRefused_Template ? "It's a template no stand-in is made of" :
        refused == util::hooks::StandInRefused_Names ? "The tools' list of template names is full" :
        "It couldn't be asked for (see CT.log)");
      return;
    }
    s.StandIn = id;
    s.Spawner = chosen;
    s.Tried.push_back(chosen);
    s.TriedAt = now;
    s.State = pose_spawn::State_Making;
    Say(s, "Being made by %s' own spawner...", w.Mission);
    int index = -1;
    for (int k = 0; k < w.SpawnerCount && index < 0; ++k)
      if (!_stricmp(w.Spawners[k].Template, s.Template))
        index = w.Spawners[k].Index;
    char roomText[64];
    if (room == INT_MAX)
      strcpy_s(roomText, "no limit");
    else if (room < 0)
      strcpy_s(roomText, "not read");
    else
      sprintf_s(roomText, "%d of %d used", poolCount, poolMax);
    util::log::Write("Pose: spawn #%d (%s): asked of %s' world's own spawner 0x%I64X (#%d in the data; %d of it found fenced; "
      "stand-in #%d, %.1f s after the world came in; its AI pool: %s)", s.Id, ShortName(s.Template), w.Mission, chosen, index,
      n, id, inAt ? (now - inAt) / 1000.0 : 0.0, roomText);
    DiagnoseOtherAsk(s, chosen);
  }

  // ---- A kind whose bundle is loaded by itself (2026-11-29, route T: design B1; pose_lone loads, lends and lets go)

  void ReadProgression(int* status, int* value);   // (below, with the story places)

  // StoryPlaceClear's why in the lone spawn's own words: its story-person words cut off
  void LoneMissionWords(char const* why, char* out, size_t size)
  {
    strncpy_s(out, size, why, _TRUNCATE);
    static char const* const Tails[] = { ": story people", ": that mission is linked to this place" };
    for (char const* tail : Tails)
      if (char* at = strstr(out, tail))
        *at = 0;
  }

  // The server's level unloaded and the next one not in yet, loading screen or not
  bool NoServerLevel()
  {
    int level = pose_lone::LevelNow();
    return level >= 0 && !(level & pose_lone::Level_Server);
  }

  // Its ask's gates, the first that fails the refusal (the server's thread): 1 they pass, 0 refused, -1 asked again (the
  // missions can't be read; queue: a big load, the job queue a quarter full or more); why written. alt: its other row's
  // missions too (-1 none); join: nothing is loaded, so the job queue isn't asked
  int LoneGates(int lone, int alt, bool join, char* why, size_t size, ULONGLONG now, bool* queue)
  {
    why[0] = 0;
    *queue = false;
    float mib = 0.f;
    if (util::hooks::LoadScreenShown() || NoServerLevel())
    {
      strncpy_s(why, size, "Not at a loading screen or with no level loaded", _TRUNCATE);
      return 0;
    }
    if (pose_zones::StreamingPaused())
    {
      strncpy_s(why, size, "Not while Faith is dead or loading", _TRUNCATE);
      return 0;
    }
    int rows[2] = { lone, alt };
    for (int r : rows)
    {
      if (r < 0 || r >= pose_spawn_catalog::LoneCount)
        continue;
      pose_spawn_catalog::LoneKind const& k = pose_spawn_catalog::Lones[r];
      mib = (std::max)(mib, k.MiB);
      char text[300] = "", words[300];
      int clear = story_reads::StoryPlaceClear(k.Missions, k.MissionCount, text, sizeof(text));
      LoneMissionWords(text, words, sizeof(words));
      if (clear == 0)
      {
        _snprintf_s(why, size, _TRUNCATE, "Not while a mission runs, starts or stops, or while its world is in: %s", words);
        return 0;
      }
      if (clear < 0)
      {
        _snprintf_s(why, size, _TRUNCATE, "The missions can't be read now (%s): waiting", words);
        return -1;
      }
    }
    int count = 0, room = 0;
    if (!join && !util::hooks::JobQueueNow(count, room))
    {
      strncpy_s(why, size, "The game's job queue couldn't be read: not asked", _TRUNCATE);
      return 0;
    }
    if (!join && mib > pose_spawn_catalog::BigLoneMiB && count >= room / 4)
    {
      *queue = true;
      _snprintf_s(why, size, _TRUNCATE, "The game's job queue holds %d of %d jobs: a big load (%.1f MB) is asked only under a "
        "quarter: waiting", count, room, mib);
      return -1;
    }
    if (!join && count > room / 2)
    {
      _snprintf_s(why, size, _TRUNCATE, "The game's job queue holds %d of %d jobs (more than half): not asked now", count, room);
      return 0;
    }
    ULONGLONG jump = util::hooks::LastTimeJumpAt();
    if (jump && now >= jump && now - jump < LoneJumpMs)
    {
      _snprintf_s(why, size, _TRUNCATE, "A time jump was %.1f s ago: not asked within %.0f s of one", (now - jump) / 1000.0,
        LoneJumpMs / 1000.0);
      return 0;
    }
    int recorded = 0, held = 0, in = 0;
    replay_bundles::Status(recorded, held, in);
    if (held > 0)
    {
      _snprintf_s(why, size, _TRUNCATE, "The replay holds %d bundles now: a bundle is loaded by itself only while it holds "
        "none", held);
      return 0;
    }
    return 1;
  }

  // A big load's wait for the job queue over
  void QueueWaitOver(char* why, size_t size)
  {
    int count = 0, room = 0;
    util::hooks::JobQueueNow(count, room);
    _snprintf_s(why, size, _TRUNCATE, "The game's job queue stayed over a quarter for %.0f s (%d of %d): its big load wasn't "
      "asked", LoneQueueWaitMs / 1000.0, count, room);
  }

  // A donor's refusal, logged once for that spawner and that why
  void LoneRefusal(Spawn& s, __int64 spawner, char const* why)
  {
    char key[300];
    _snprintf_s(key, sizeof(key), _TRUNCATE, "%I64X:%s", spawner, why);
    if (std::find(s.LoneRefused.begin(), s.LoneRefused.end(), std::string(key)) != s.LoneRefused.end())
      return;
    if (s.LoneRefused.size() < 64)
      s.LoneRefused.push_back(key);
    util::log::Write("Pose: spawn #%d (%s): the spawner 0x%I64X isn't lent to: %s", s.Id, ShortName(s.Template), spawner, why);
  }

  // Once it's being made or made: its bundle still in and nothing to stop it (true), else the spawn ended: taken out of
  // the level if it's made or being made (its bundle lost: said first, the take-out may fail)
  bool LoneStillIn(Spawn& s, char const* when)
  {
    if (s.Lone < 0 || !s.LoneHandle)
      return true;
    pose_lone::BundleInfo b;
    bool known = pose_lone::BundleNow(s.LoneHandle, b, s.Id);
    if (known && b.State == pose_lone::Bundle_In && !b.Stop)
      return true;
    // (let go with its level: its character went too, its step says so)
    if (known && s.Server && !StillMade(s) && (b.State == pose_lone::Bundle_Going || b.State == pose_lone::Bundle_Gone))
      return true;
    char text[300];
    if (!known)
      strcpy_s(text, "Its bundle's record is gone (see CT.log)");
    else if (b.Stop)
      strncpy_s(text, b.StopWhy, _TRUNCATE);
    else
      _snprintf_s(text, sizeof(text), _TRUNCATE, "Its bundle isn't in (%s)", b.Why[0] ? b.Why : "see CT.log");
    if (known && b.State == pose_lone::Bundle_Lost)
      util::log::Warning("Pose: spawn #%d (%s): its bundle went under it %s: the take-out may fail", s.Id,
        ShortName(s.Template), when);
    if (StillMade(s) || (s.StandIn && s.State == pose_spawn::State_Making))
    {
      Fail(s, true, "%s", text);
      return false;
    }
    Fail(s, false, "%s", text);
    return false;
  }

  // A template's spawners on with room (pose: PoseSpawnersOfTemplate's, else SpawnersOfTemplate's by the template each
  // really makes) and those busy with another stand-in: all of them
  void AllSpawners(char const* name, bool pose, std::vector<__int64>& out, std::vector<__int64>& busy, int* limited,
    int* unsure)
  {
    for (int most = SpawnersRead; ; most *= 2)
    {
      out.assign(most, 0);
      busy.assign(most, 0);
      int nBusy = 0;
      int n = pose ? util::hooks::PoseSpawnersOfTemplate(name, out.data(), most, &nBusy, busy.data(), limited, unsure) :
        util::hooks::SpawnersOfTemplate(name, out.data(), most, &nBusy, busy.data(), true);
      if ((n < most && nBusy <= most) || most >= (1 << 20))
      {
        out.resize(n);
        busy.resize((std::min)(nBusy, most));
        return;
      }
    }
  }

  // ... of each template its row's donors have, those with no character first
  void DonorSpawners(pose_spawn_catalog::LoneKind const& k, std::vector<__int64>& out, std::vector<__int64>& busy)
  {
    out.clear();
    busy.clear();
    for (int d = 0; d < k.DonorCount; ++d)
    {
      bool before = false;
      for (int b = 0; b < d; ++b)
        before = before || !_stricmp(k.Donors[b].Template, k.Donors[d].Template);
      if (before)
        continue;
      std::vector<__int64> some, someBusy;
      AllSpawners(k.Donors[d].Template, false, some, someBusy, nullptr, nullptr);
      out.insert(out.end(), some.begin(), some.end());
      busy.insert(busy.end(), someBusy.begin(), someBusy.end());
    }
    std::stable_partition(out.begin(), out.end(), [](__int64 sp) { return pose_lone::LivingAt(sp) == 0; });
  }

  const char IndexRepeats[] = "its next character would repeat a live one's index";
  // The lent spawners that may be handed over to that kind now (pose_lone::HandOvers) but those whose next character would
  // repeat a live one's index; those whose index can't be compared with all their live ones' last
  std::vector<__int64> HandOversNow(int lone, char* why, size_t size)
  {
    std::vector<__int64> sure, rest;
    for (__int64 sp : pose_lone::HandOvers(lone, why, size))
    {
      int index = util::hooks::SpawnerIndexNow(sp, nullptr, nullptr);
      if (index == util::hooks::IndexNow_Taken)
        strcpy_s(why, size, IndexRepeats);
      else
        (index == util::hooks::IndexNow_Free ? sure : rest).push_back(sp);
    }
    sure.insert(sure.end(), rest.begin(), rest.end());
    return sure;
  }

  // Why one waits in the queue; the last three: a lone kind's own
  enum { Wait_None = 0, Wait_Memory, Wait_Jobs, Wait_TakeAtCap, Wait_Reserve, Wait_Bundle, Wait_Loading, Wait_Donor };

  // Why a lone kind can't start now (the server's thread, no lock held; Wait_None: it can): its bundle held and not to be
  // joined, another bundle's load, or no spawner to lend its template to
  int LoneWait(int lone, char* text, size_t size)
  {
    int row = pose_lone::RowNow(lone, text, size);
    if (row == pose_lone::Row_Held || row == pose_lone::Row_Loading)
      return row == pose_lone::Row_Held ? Wait_Bundle : Wait_Loading;
    if (row == pose_lone::Row_Lent)
      return Wait_None;
    pose_spawn_catalog::LoneKind const& k = pose_spawn_catalog::Lones[lone];
    std::vector<__int64> spawners, busy;
    DonorSpawners(k, spawners, busy);
    char last[200] = "";
    int taken = pose_lone::DonorsLent(lone);
    for (__int64 sp : spawners)
    {
      bool out = false;
      if (pose_lone::DonorFree(lone, sp, last, sizeof(last), &out))
        return Wait_None;
      taken += out;
    }
    char over[200];
    if (!HandOversNow(lone, over, sizeof(over)).empty())
      return Wait_None;
    if (taken >= k.DonorCount && over[0])
      _snprintf_s(text, size, _TRUNCATE, "Waiting for a heli-drop %s spawner: all four have one out and none can take another "
        "kind yet (%s)", k.DonorWord, over);
    else if (taken >= k.DonorCount)
      _snprintf_s(text, size, _TRUNCATE, "Waiting for a free heli-drop %s spawner: all four have one out (each lent or busy for "
        "its character's life)", k.DonorWord);
    else
      _snprintf_s(text, size, _TRUNCATE, "Waiting for a heli-drop %s spawner of the city alert its template can be lent to (%s)",
        k.DonorWord, last[0] ? last : busy.empty() ? "none is on with room now" : "they are busy with other stand-ins");
    return Wait_Donor;
  }

  // Back in the queue, with nothing held
  void QueueAgain(Spawn& s, char const* why)
  {
    s.State = pose_spawn::State_Queued;
    util::log::Write("Pose: spawn #%d (%s): queued again: %s", s.Id, ShortName(s.Template), why);
  }

  int Bit9Of(__int64 entity);   // (below, with the rules)

  // A stand-in asked of a spawner its template is lent to
  void AskLent(Spawn& s, __int64 sp, ULONGLONG now)
  {
    int poolCount = -1, poolMax = -1;
    int room = PoolRoom(sp, &poolCount, &poolMax);
    int refused = util::hooks::StandInRefused_No;
    int id = util::hooks::AskStandInFor(s.Template, util::hooks::StandInOwner_Pose, sp, &refused);
    if (!id)
    {
      pose_lone::EndLend(s.LoneHandle, s.Id, "its stand-in couldn't be asked for");
      Fail(s, false, "%s", refused == util::hooks::StandInRefused_Unknown ? "The game's spawners aren't as the tools know "
        "them (see CT.log)" : refused == util::hooks::StandInRefused_Names ? "The tools' list of template "
        "names is full" : "It couldn't be asked for (see CT.log)");
      return;
    }
    pose_lone::LendAsked(s.LoneHandle, s.Id, id);
    s.StandIn = id;
    s.Spawner = sp;
    s.Tried.push_back(sp);
    s.TriedAt = now;
    s.LoneLendSince = 0;
    s.State = pose_spawn::State_Making;
    Say(s, "Being made by the city alert's heli-drop spawner (its template lent)...");
    char roomText[64];
    if (room == INT_MAX)
      strcpy_s(roomText, "no limit");
    else if (room < 0)
      strcpy_s(roomText, "not read");
    else
      sprintf_s(roomText, "%d of %d used", poolCount, poolMax);
    int bit9 = Bit9Of(sp);
    util::log::Write("Pose: spawn #%d (%s): asked of the lent spawner 0x%I64X (stand-in #%d, try %d of %d; its AI pool: %s); its "
      "[+ 0x18] bit 9 %s", s.Id, ShortName(s.Template), sp, id, (int)s.Tried.size(), MaxTries, roomText, bit9 < 0 ?
      "not read" : bit9 ? "SET" : "clear");
    DiagnoseOtherAsk(s, sp);
  }

  // Asking, a lone spawn: a held bundle with its template used (pose_lone::JoinBundle), else its gates and its bundle asked
  // for (pose_lone::AskBundle), waited for while it loads and is checked; once it's in (and no loading screen is up), one
  // more asked of a spawner its template is lent to already, or a donor spawner of its catalog row looked for
  // (SpawnersOfTemplate's, each checked by pose_lone::CheckDonor) and its template lent to it, then that spawner asked for
  // one. None free: one lent to another kind handed over to it, once a spawn
  void StepAskingLone(Spawn& s, ULONGLONG now)
  {
    pose_spawn_catalog::LoneKind const& k = pose_spawn_catalog::Lones[s.Lone];
    if (!s.LoneHandle)
    {
      char why[300] = "";
      if (LoneWait(s.Lone, why, sizeof(why)) != Wait_None)
      {
        QueueAgain(s, why);
        return;
      }
      int row = pose_lone::RowNow(s.Lone, why, sizeof(why));
      bool queue = false;
      int gate = LoneGates(s.Lone, s.LoneAlt, row == pose_lone::Row_Join || row == pose_lone::Row_Lent, why, sizeof(why), now,
        &queue);
      // (the job queue waited for LoneQueueWaitMs; missions not readable for ChooseWaitMs, or what's left of that wait)
      if (queue && !s.LoneQueueSince)
        s.LoneQueueSince = now;
      if (gate < 0 && (s.LoneQueueSince ? now - s.LoneQueueSince < LoneQueueWaitMs : Since(now, s.AskedAt) < ChooseWaitMs))
      {
        Say(s, "%s...", why);
        return;
      }
      if (queue)
        QueueWaitOver(why, sizeof(why));
      if (gate <= 0)
      {
        Fail(s, false, "%s", why);
        return;
      }
      s.LoneHandle = pose_lone::JoinBundle(s.Lone, s.Id);
      if (s.LoneHandle)
      {
        s.LoneUser = true;
        pose_lone::BundleInfo held;
        pose_lone::BundleNow(s.LoneHandle, held, s.Id);
        if (k.InMemory)
          Say(s, "Lending its template to a heli-drop spawner of the city alert...");
        else
          Say(s, "Its bundle %s is in already (the tools'): used, nothing loaded", pose_spawn_catalog::Lones[held.Row].Label);
        return;
      }
      int beforeStatus[story_reads::StoryFlagCount], beforeValue[story_reads::StoryFlagCount];
      ReadProgression(beforeStatus, beforeValue);
      // An in-memory row (Sentinel): its template the heli drop's own, no bundle asked for
      if (k.InMemory)
      {
        int handle = pose_lone::AskInMemory(s.Lone, s.Id, beforeStatus, beforeValue, why, sizeof(why));
        if (!handle)
        {
          Fail(s, false, "%s", why);
          return;
        }
        s.LoneHandle = handle;
        s.LoneUser = true;
        Say(s, "Lending its template to a heli-drop spawner of the city alert...");
        util::log::Write("Pose: spawn #%d (%s): its template taken from memory (the city alert's heli drop's own; no bundle "
          "asked for; the gates: no loading screen, Faith spawned, no mission running, starting or stopping, the job queue "
          "under half full, no time jump in %.0f s, the replay holding no bundles)", s.Id,
          ShortName(s.Template), LoneJumpMs / 1000.0);
        return;
      }
      int handle = pose_lone::AskBundle(s.Lone, s.LoneAlt, false, s.Id, beforeStatus, beforeValue, why, sizeof(why));
      if (handle < 0)
      {
        QueueAgain(s, why);
        return;
      }
      if (!handle)
      {
        Fail(s, false, "%s", why);
        return;
      }
      s.LoneHandle = handle;
      s.LoneUser = true;
      Say(s, "Waiting for the game's loader...");
      pose_spawn_catalog::LoneKind const& load = pose_spawn_catalog::Lones[pose_lone::LoadRow(s.Lone)];
      util::log::Write("Pose: spawn #%d (%s): its bundle %s (%.1f MB) asked for by itself (the gates: no loading screen, Faith "
        "spawned, no mission running, starting or stopping and its missions' worlds out, the job queue under %s full, no "
        "time jump in %.0f s, the replay holding no bundles)", s.Id, ShortName(s.Template), load.Bundle, load.MiB,
        load.MiB > pose_spawn_catalog::BigLoneMiB ? "a quarter" : "half", LoneJumpMs / 1000.0);
      return;
    }
    pose_lone::BundleInfo b;
    if (!pose_lone::BundleNow(s.LoneHandle, b, s.Id))
    {
      Fail(s, false, "Its bundle's record is gone (see CT.log)");
      return;
    }
    if (b.Stop)
    {
      Fail(s, false, "%s", b.StopWhy);
      return;
    }
    switch (b.State)
    {
    case pose_lone::Bundle_Waiting:
      if (b.Behind[0])
        Say(s, "Its bundle loads after %s's: one bundle loads at a time (the game's loader keeps room for its own)", b.Behind);
      else
        Say(s, "Waiting for the game's loader (its own loads: %d, %.0f s)...", b.Loads, b.Seconds);
      return;
    case pose_lone::Bundle_Asked:
    {
      pose_spawn_catalog::LoneKind const& load = pose_spawn_catalog::Lones[b.Row];
      char largest[120] = "the first this session; the largest tried in game before 12-06: 39.5 MB in 0.2 s";
      if (b.LargestMiB > 0.f)
        sprintf_s(largest, "the largest in this session: %.1f MB in %.1f s", b.LargestMiB, b.LargestSec);
      if (load.MiB > pose_spawn_catalog::BigLoneMiB)
        Say(s, "Loading its bundle %s (%.1f MB, %.0f s; %s)...", load.Label, load.MiB, b.Seconds, largest);
      else
        Say(s, "Loading its bundle %s (%.1f MB, %.0f s)...", load.Label, load.MiB, b.Seconds);
      return;
    }
    case pose_lone::Bundle_Checking:
      Say(s, "Its bundle is in: checking its template...");
      return;
    case pose_lone::Bundle_In:
      break;
    default:
      Fail(s, false, "%s", b.Why[0] ? b.Why : "Its bundle couldn't be loaded (see CT.log)");
      return;
    }
    if (util::hooks::LoadScreenShown())
    {
      Fail(s, false, "A loading screen came before it was asked for: ask for it again after it");
      return;
    }
    // In and checked: one more of a spawner lent to already, else a donor (by the template each spawner really makes, as the
    // list shows them). Both with those whose next character's index can't be compared with all their live ones' last
    char last[200] = "", why[200] = "";
    std::vector<__int64> tried, spawners, busySpawners;
    for (int i = 0; __int64 sp = pose_lone::LentTo(s.LoneHandle, s.Id, i); ++i)
      tried.push_back(sp);
    DonorSpawners(k, spawners, busySpawners);
    int lent = (int)tried.size(), n = (int)spawners.size(), all = lent + n;
    tried.insert(tried.end(), spawners.begin(), spawners.end());
    std::vector<int> indexes(all);
    for (int i = 0; i < all; ++i)
      indexes[i] = util::hooks::SpawnerIndexNow(tried[i], nullptr, nullptr);
    for (int at = 0; at < 2 * all; ++at)
    {
      int i = at % all;
      __int64 sp = tried[i];
      bool sure = indexes[i] == util::hooks::IndexNow_Free || indexes[i] == util::hooks::IndexNow_Taken;
      if (sure != (at < all) || std::find(s.Tried.begin(), s.Tried.end(), sp) != s.Tried.end())
        continue;
      bool repeats = indexes[i] == util::hooks::IndexNow_Taken;
      pose_lone::DonorRead donor;
      if (!repeats && (i < lent ? pose_lone::JoinLend(s.LoneHandle, s.Id, sp, why, sizeof(why)) :
          pose_lone::CheckDonor(s.LoneHandle, s.Id, sp, donor, why, sizeof(why)) &&
          pose_lone::Lend(s.LoneHandle, s.Id, donor, why, sizeof(why))))
      {
        AskLent(s, sp, now);
        return;
      }
      strcpy_s(last, repeats ? IndexRepeats : why);
      LoneRefusal(s, sp, last);
    }
    char over[200] = "";
    std::vector<__int64> handOvers;
    if (!s.LoneHandedOver)
      handOvers = HandOversNow(s.Lone, over, sizeof(over));
    // (a donor freed just now is in the notes first)
    if (!s.LoneLendSince || now - s.LoneLendSince < LoneFreshMs)
      handOvers.clear();
    for (__int64 sp : handOvers)
    {
      if (std::find(s.Tried.begin(), s.Tried.end(), sp) != s.Tried.end())
        continue;
      int index = util::hooks::SpawnerIndexNow(sp, nullptr, nullptr);
      if (!pose_lone::HandOver(s.LoneHandle, s.Id, sp, why, sizeof(why)))
      {
        strcpy_s(over, why);
        LoneRefusal(s, sp, why);
        continue;
      }
      s.LoneHandedOver = true;
      util::log::Write("Pose: spawn #%d (%s): the lent spawner 0x%I64X is handed over to it (its next character's index %s)", s.Id,
        ShortName(s.Template), sp, index == util::hooks::IndexNow_Free ? "free" : "not compared with all its live ones'");
      pose_lone::DonorRead donor;
      if (pose_lone::CheckDonor(s.LoneHandle, s.Id, sp, donor, why, sizeof(why)) &&
          pose_lone::Lend(s.LoneHandle, s.Id, donor, why, sizeof(why)))
      {
        AskLent(s, sp, now);
        return;
      }
      strcpy_s(last, why);
      LoneRefusal(s, sp, why);
      break;
    }
    if (!s.LoneLendSince)
      s.LoneLendSince = now;
    if (now - s.LoneLendSince < LoneDonorWaitMs)
    {
      Say(s, "Lending its template to a heli-drop spawner of the city alert...");
      return;
    }
    if (over[0] && !s.LoneHandedOver && !s.LoneAgain)
    {
      s.LoneAgain = true;
      s.LoneLendSince = 0;
      pose_lone::ReleaseBundle(s.LoneHandle, s.Id, "no spawner can take its kind yet");
      s.LoneHandle = 0;
      s.LoneUser = false;
      QueueAgain(s, over);
      return;
    }
    Fail(s, false, "No heli-drop %s spawner of the city alert could be lent its template within %.0f s of its %s (%s)",
      k.DonorWord, LoneDonorWaitMs / 1000.0, k.InMemory ? "template's source being found (one in that source's sub-level)" :
      "bundle coming in", last[0] ? last : n ? "each was tried" : !busySpawners.empty() ? "they were busy with other "
      "stand-ins" : "none is on with room now");
  }

  void StepFinding(Spawn& s, ULONGLONG now);

  // ---- A plain spawn's rules (util::hooks::SpawnerRulesNow)

  // Its refusals in CT.log (once a spawn): each verdict's count among the unlimited ones, and those left out before
  void LogRules(Spawn& s, int candidates, int limited, int unsure, int const* counts, int index)
  {
    using namespace util::hooks;
    s.RulesLogged = true;
    util::log::Write("Pose: spawn #%d (%s): of its %d unlimited spawners on with room, none may be asked: %d with a lifetime "
      "limit now, %d linked MaxCount, %d AutoSpawn on, %d on its way, %d cancelled, %d not read, %d not live, %d mission "
      "world, %d story place, %d place unknown, %d index; and %d with a lifetime limit and %d whose MaxCount "
      "has a property connection or can't be read left out before (none of those is asked: no lifetime count is used up)",
      s.Id, ShortName(s.Template), candidates, counts[Rules_Limit], counts[Rules_Unsure], counts[Rules_AutoOn],
      counts[Rules_OnWay], counts[Rules_Cancelled], counts[Rules_NotRead], counts[Rules_NotLive], counts[Rules_Mission],
      counts[Rules_Story], counts[Rules_PlaceUnknown], index, limited, unsure);
  }

  // Failed for the rules: the window's words (each refusal with its count, the unlimited ones' first), CT.log's counts
  void RulesFail(Spawn& s, int candidates, int limited, int unsure, int const* counts, int index)
  {
    using namespace util::hooks;
    int const what[] = { counts[Rules_AutoOn], counts[Rules_OnWay] + counts[Rules_Cancelled], counts[Rules_NotRead] +
      counts[Rules_NotLive], counts[Rules_Mission], counts[Rules_Story], counts[Rules_PlaceUnknown], index,
      limited + counts[Rules_Limit], unsure + counts[Rules_Unsure] };
    static char const* const words[] = { "with AutoSpawn on", "with a spawn of the game's on its way or their auto-spawn "
      "cancelled", "whose spawn state couldn't be read", "in a mission's world", "in a story place", "whose place couldn't "
      "be told", "whose next character would repeat a live one's index", "with a lifetime limit "
      "(never asked: a spawn would use up one of its spawns)", "whose MaxCount has a property connection or can't be read "
      "(never asked)" };
    char parts[600] = "";
    int all = 0;
    for (int i = 0; i < (int)_countof(what); ++i)
    {
      if (what[i] <= 0)
        continue;
      all += what[i];
      size_t used = strlen(parts);
      _snprintf_s(parts + used, sizeof(parts) - used, _TRUNCATE, "%s%d %s", used ? ", " : "", what[i], words[i]);
    }
    // (longer than the window's line: cut after the last whole part that fits, then a pointer to CT.log)
    char text[sizeof(parts) + 96];
    _snprintf_s(text, sizeof(text), _TRUNCATE, "None of its %d spawner%s on with room may be asked: %s", all,
      all == 1 ? "" : "s", parts);
    static char const tail[] = ", ... (every count in CT.log)";
    if (strlen(text) >= sizeof(s.Message))
    {
      size_t room = sizeof(s.Message) - sizeof(tail), keep = room;
      for (char const* at = strstr(text, ", "); at && (size_t)(at - text) <= room; at = strstr(at + 2, ", "))
        keep = (size_t)(at - text);
      strcpy_s(text + keep, sizeof(text) - keep, tail);
    }
    Fail(s, false, "%s", text);
    if (!s.RulesLogged)
      LogRules(s, candidates, limited, unsure, counts, index);
  }

  // Its spawner's + 0xF4 now (its SpawnCount; -1 not read: not a spawner, or a fault)
  int SpawnCountOf(__int64 spawner)
  {
    __try
    {
      if (spawner < 0x10000 || *(__int64 const*)spawner != (__int64)g_gameHandle + SpawnerVTableRva)
        return -1;
      return *(int const*)(spawner + 0xF4);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  // An entity's [+ 0x18] bit 9 (a character spawner with it clear is left out of the save's list, 0x1433CC572 -
  // 0x1433CC58E; set on ordinary ones too, and the data has nothing for that list to write; the removal clears it on a
  // character, 0x14338E75A [read in image, data]): 1 set, 0 clear, -1 not read
  int Bit9Of(__int64 entity)
  {
    __try
    {
      return entity >= 0x10000 ? (int)((*(unsigned const*)(entity + 0x18) >> 9) & 1) : -1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  // Diagnostics: a donor's bit 9 at its first ask, its kind's AI kind (0x143386A40) at the kind's first ask; once a level
  std::vector<__int64> g_DiagDonors;
  std::vector<std::string> g_DiagKinds;
  void DiagnoseAsk(Spawn const& s, __int64 spawner, util::hooks::SpawnerRules const& rules)
  {
    if (!util::DiagnosticsOn())
      return;
    if (std::find(g_DiagDonors.begin(), g_DiagDonors.end(), spawner) == g_DiagDonors.end() && g_DiagDonors.size() < 512)
    {
      g_DiagDonors.push_back(spawner);
      char flags[16] = "not read";
      if (rules.Flags >= 0)
        sprintf_s(flags, "%02X", rules.Flags & 0xFF);
      util::log::Write("Pose (diagnostic): spawn #%d's spawner 0x%I64X (%s): its [+ 0x18] bit 9 %s, + 0x108 %s, + 0xF4 %d, %d "
        "listed", s.Id, spawner, ShortName(s.Template), rules.Bit9 < 0 ? "not read" : rules.Bit9 ? "SET" : "clear", flags,
        rules.SpawnCount, rules.Listed);
    }
    std::string kind = ShortName(s.Template);
    if (std::find(g_DiagKinds.begin(), g_DiagKinds.end(), kind) == g_DiagKinds.end() && g_DiagKinds.size() < 256)
    {
      g_DiagKinds.push_back(kind);
      util::log::Write("Pose (diagnostic): %s's spawner 0x%I64X: AI kind %d (0x143386A40: 1 its spawn asks the game for an AI "
        "player, 0 / 2 / 3 none [read in image]; -1 not read)", kind.c_str(), spawner, rules.AiKind);
    }
  }

  // The same lines at a route W or lend ask (Diagnostics on): SpawnerRulesNow's reads (its verdict not used), the AI kind
  void DiagnoseOtherAsk(Spawn& s, __int64 spawner)
  {
    if (!util::DiagnosticsOn())
      return;
    util::hooks::SpawnerRules rules{};
    util::hooks::SpawnerRulesNow(spawner, nullptr, 0, &rules);
    rules.AiKind = util::hooks::SpawnAiKind(spawner);
    s.AiKind = rules.AiKind;
    DiagnoseAsk(s, spawner, rules);
  }

  void StepAsking(Spawn& s, ULONGLONG now)
  {
    if (s.Take)
    {
      StepFinding(s, now);
      return;
    }
    if (s.World >= 0 && s.World < pose_spawn_catalog::WorldCount)
    {
      StepAskingWorld(s, now);
      return;
    }
    if (s.Lone >= 0 && s.Lone < pose_spawn_catalog::LoneCount)
    {
      StepAskingLone(s, now);
      return;
    }
    std::vector<__int64> spawners, busySpawners;
    int limited = 0, unsure = 0;
    // (by the template each spawner really makes; only those with no lifetime limit, the others on with room counted)
    AllSpawners(s.Template, true, spawners, busySpawners, &limited, &unsure);
    int n = (int)spawners.size();
    // (only the busy ones it would still ask: not one it tried)
    int busy = 0;
    for (__int64 b : busySpawners)
      busy += std::find(s.Tried.begin(), s.Tried.end(), b) == s.Tried.end();
    // The other live spawns' spawners and their characters' indexes (the index guard)
    std::vector<std::pair<__int64, int>> indexes;
    {
      std::lock_guard<std::mutex> lock(g_Mutex);
      for (::Spawn const& o : g_Spawns)
        if (o.Id != s.Id && !Ended(o.State) && !o.Take && o.Spawner && o.Index >= 0)
          indexes.push_back(std::make_pair(o.Spawner, o.Index));
    }
    __int64 chosen = 0, notSure = 0;
    int fresh = 0, room = -1, poolCount = -1, poolMax = -1;
    int ruleCounts[util::hooks::Rules_Count] = {};
    int indexRefused = 0;
    util::hooks::SpawnerRules chosenRules{}, notSureRules{};
    chosenRules.SpawnCount = chosenRules.AiKind = -1;
    for (int i = 0; i < n && !chosen; ++i)
    {
      if (std::find(s.Tried.begin(), s.Tried.end(), spawners[i]) != s.Tried.end())
        continue;
      ++fresh;
      util::hooks::SpawnerRules rules{};
      int verdict = util::hooks::SpawnerRulesNow(spawners[i], pose_spawn_catalog::StoryBundles,
        pose_spawn_catalog::StoryBundleCount, &rules);
      if (verdict != util::hooks::Rules_Yes)
      {
        if (verdict >= 0 && verdict < util::hooks::Rules_Count)
          ++ruleCounts[verdict];
        continue;
      }
      // Its next character's IndexUsedByUniqueId (+ 0xF4 & 0x7F, 0x143390CBA [read in image]) not one of its live ones'
      int next = rules.SpawnCount >= 0 ? (rules.SpawnCount & 0x7F) : -1;
      bool repeat = false;
      for (auto const& o : indexes)
        repeat = repeat || (o.first == spawners[i] && o.second == next);
      int index = util::hooks::SpawnerIndexNow(spawners[i], nullptr, nullptr);
      if ((next >= 0 && repeat) || index == util::hooks::IndexNow_Taken)
      {
        ++indexRefused;
        continue;
      }
      // (one of its live ones' index not read: asked only when no other may be)
      if (index != util::hooks::IndexNow_Free)
      {
        if (!notSure)
          notSureRules = rules;
        notSure = notSure ? notSure : spawners[i];
        continue;
      }
      chosen = spawners[i];
      chosenRules = rules;
    }
    if (!chosen && notSure)
    {
      chosen = notSure;
      chosenRules = notSureRules;
    }
    if (chosen)
      room = PoolRoom(chosen, &poolCount, &poolMax);
    int refusedByRules = limited + unsure + indexRefused;
    for (int v = 0; v < util::hooks::Rules_Count; ++v)
      refusedByRules += v == util::hooks::Rules_Yes ? 0 : ruleCounts[v];
    if (!chosen)
    {
      // Its home zone asked for: wait while it comes in (and its spawners are noted)
      if (s.ZoneHold >= 0 && !fresh && busy == 0 && s.Tried.empty() && !s.BusySeenAt)
      {
        int zoneState = pose_zones::StateOf(ZoneKey(s.ZoneHold));
        if (zoneState == pose_zones::Zone_In && !s.ZoneInAt)
        {
          s.ZoneInAt = now;
          util::log::Write("Pose: spawn #%d (%s): its zone %s is in, %.1f s after it was asked", s.Id, ShortName(s.Template),
            s.Zone, Since(now, s.AskedAt) / 1000.0);
        }
        if (zoneState != pose_zones::Zone_In)
          s.ZoneInAt = 0;
        if (zoneState == pose_zones::Zone_NotFound && Since(now, s.AskedAt) >= ZoneFindMs)
        {
          Fail(s, false, "Its zone %s wasn't found in the zone streamer (not one the level has now?)", s.Zone);
          return;
        }
        if (!s.ZoneInAt)
        {
          WaitForZone(s, now);
          return;
        }
        if (now - s.ZoneInAt < ZoneSpawnersMs)
        {
          Say(s, "Its zone %s is in: looking for its spawners...", s.Zone);
          return;
        }
        if (refusedByRules > 0)
          RulesFail(s, fresh, limited, unsure, ruleCounts, indexRefused);
        else
          Fail(s, false, "Its zone %s came in, but no spawner of it there is on with room for one more", s.Zone);
        return;
      }
      if (!fresh && s.Tried.empty() && busy == 0 && !s.BusySeenAt && limited + unsure == 0 &&
          Since(now, s.AskedAt) < NotesWaitMs)
      {
        Say(s, "Looking for a spawner of it...");
        return;
      }
      // Its spawners busy with other stand-ins (the replay's, KSEC streets', or one removed here while it was being
      // made): each is free again once made or given up, within the hooks' 15 s (timed from when the wait started).
      // Then, for RoomWaitMs, one that has no room just after it was busy (the removed one's character, made then, being
      // taken out: when its place frees isn't known)
      if (busy > 0)
      {
        if (!s.BusySince)
          s.BusySince = now;
        s.BusySeenAt = now;
      }
      // (none chosen: any fresh one was refused by the rules)
      if (busy > 0 && now - s.BusySince < BusyWaitMs)
      {
        Say(s, "Its spawner is busy making another (the replay's, or one removed here): waiting...");
        return;
      }
      bool wasBusy = s.BusySeenAt != 0;
      if (!fresh && busy == 0 && wasBusy && now - s.BusySeenAt < RoomWaitMs && now - s.BusySince < BusyWaitMs + RoomWaitMs)
      {
        Say(s, "%s", util::hooks::SpawnerLimitsKnown() ? "Its spawner was busy making another and has no room now, or was "
          "switched off or is gone: waiting for room..." : "Its spawner was busy making another and isn't on now (switched "
          "off, or gone): waiting...");
        return;
      }
      if (!s.Tried.empty())
        Fail(s, false, "None was made: %s (%d spawner%s asked)", EndText(s.LastEnd), (int)s.Tried.size(),
          s.Tried.size() == 1 ? "" : "s");
      else if (refusedByRules > 0 && busy == 0)
        RulesFail(s, fresh, limited, unsure, ruleCounts, indexRefused);
      else if (busy > 0)
        Fail(s, false, "Its spawners stayed busy making other stand-ins (the replay's, or ones removed here)");
      else if (wasBusy)
        Fail(s, false, "%s", util::hooks::SpawnerLimitsKnown() ? "Its spawner was busy making another, then had no room "
          "for one more (its limit used up), or was switched off or gone" : "Its spawner was busy making another, then "
          "wasn't on any more (switched off, or gone)");
      else
        Fail(s, false, "%s", util::hooks::SpawnerLimitsKnown() ? "No spawner of it is on with room for one more now (their "
          "limits are used up, or they're switched off)" : "No spawner of it is on now (they're switched off, or gone)");
      if (refusedByRules > 0 && !s.RulesLogged)
      {
        s.RulesLogged = true;
        LogRules(s, fresh, limited, unsure, ruleCounts, indexRefused);
      }
      return;
    }
    int refused = util::hooks::StandInRefused_No;
    int id = util::hooks::AskStandInFor(s.Template, util::hooks::StandInOwner_Pose, chosen, &refused);
    if (!id)
    {
      Fail(s, false, "%s", refused == util::hooks::StandInRefused_Unknown ? "The game's spawners aren't as the tools know "
        "them (see CT.log)" : refused == util::hooks::StandInRefused_Template ? "It's a template no stand-in is made of" :
        refused == util::hooks::StandInRefused_Names ? "The tools' list of template names is full" :
        "It couldn't be asked for (see CT.log)");
      return;
    }
    s.StandIn = id;
    s.Spawner = chosen;
    s.BusySince = s.BusySeenAt = 0;
    s.Tried.push_back(chosen);
    s.TriedAt = now;
    s.AskCount = chosenRules.SpawnCount;
    // (its AI kind: the game's getter 0x143386A40, for the one asked only)
    chosenRules.AiKind = util::hooks::SpawnAiKind(chosen);
    s.AiKind = chosenRules.AiKind;
    s.State = pose_spawn::State_Making;
    Say(s, "Being made by the level's spawner...");
    char roomText[64];
    if (room == INT_MAX)
      strcpy_s(roomText, "no limit");
    else if (room < 0)
      strcpy_s(roomText, "not read");
    else
      sprintf_s(roomText, "%d of %d used", poolCount, poolMax);
    util::log::Write("Pose: spawn #%d (%s): asked of the spawner 0x%I64X (stand-in #%d, try %d of %d; its AI pool: %s; "
      "MaxCount %d (no lifetime count used up; its saved SpawnCount, %d now, goes up by one, as for any spawn), AutoSpawn "
      "off, nothing on its way, free roam (%s), AI kind %d)", s.Id, ShortName(s.Template), chosen, id, (int)s.Tried.size(),
      MaxTries, roomText, chosenRules.MaxCount, chosenRules.SpawnCount, chosenRules.Holder[0] ? chosenRules.Holder :
      "held by the level's own data", chosenRules.AiKind);
    DiagnoseAsk(s, chosen, chosenRules);
  }

  void StepMaking(Spawn& s, ULONGLONG now)
  {
    // (a mission kind's: its world still in; a lone spawn's: its bundle)
    if (!WorldStillIn(s, "while it was being made") || !LoneStillIn(s, "while it was being made"))
      return;
    float place[3];
    int state = util::hooks::StandInState(s.StandIn, place);
    if (state == util::hooks::StandInReady)
    {
      __int64 server = util::hooks::StandInCharacter(s.StandIn);
      if (!server)
        return;   // (gone between the two reads: seen at the next update)
      if (s.Lone >= 0 && s.LoneHandle)
        pose_lone::SpawnMade(s.LoneHandle, s.Id, server);
      // (its IndexUsedByUniqueId, known only when its spawner's + 0xF4 rose by exactly one since the ask)
      int count = s.AskCount >= 0 ? SpawnCountOf(s.Spawner) : -1;
      s.Index = s.AskCount >= 0 && count == s.AskCount + 1 ? (count - 1) & 0x7F : -1;
      if (util::DiagnosticsOn() && !s.Bit9Logged)
      {
        s.Bit9Logged = true;
        int bit9 = Bit9Of(server);
        util::log::Write("Pose (diagnostic): spawn #%d's character 0x%I64X: its [+ 0x18] bit 9 %s; its spawner's + 0xF4 %d "
          "(%d at the ask: its index %s)", s.Id, server, bit9 < 0 ? "not read" : bit9 ? "SET" : "clear", count, s.AskCount,
          s.Index >= 0 ? "known" : "not known");
      }
      s.Server = server;
      s.MadeAt = now;
      s.State = pose_spawn::State_Placing;
      s.Teleports = 0;
      s.BackTries = 0;
      Say(s, "Made: being put in place...");
      util::log::Write("Pose: spawn #%d (%s): made, the server character 0x%I64X at %.1f %.1f %.1f, %.1f s after it was asked "
        "of its spawner", s.Id, ShortName(s.Template), server, place[0], place[1], place[2], (now - s.TriedAt) / 1000.0);
      s.NoAi = util::hooks::StandInNoAi(s.StandIn);
      if (s.NoAi)
      {
        char why[80];
        if (s.NoAi == util::hooks::StandInNoAi_Reserve)
          sprintf_s(why, "%d kept for the game's own", pose_limits::AiReserve);
        else
          strcpy_s(why, s.NoAi == util::hooks::StandInNoAi_Cap ? "at the cap" : "its AI kind is 0");
        pose_limits::AiRead ai{};
        if (pose_limits::AiPlayersNow(ai))
          util::log::Write("Pose: spawn #%d: made with no AI (%s: the game's players %d of its cap %d, Faith counted): it "
            "stands still", s.Id, why, ai.Count, ai.Cap);
        else
          util::log::Write("Pose: spawn #%d: made with no AI (%s: the game's players not read now): it stands still", s.Id, why);
      }
      return;
    }
    if (state == util::hooks::StandInWaiting)
    {
      Say(s, s.Lone >= 0 ? "Being made by the city alert's heli-drop spawner (its template lent, %.0f s)..." :
        "Being made by the level's spawner (%.0f s)...", (now - s.TriedAt) / 1000.0);
      return;
    }
    int why = util::hooks::StandInEnded(s.StandIn);
    s.StandIn = 0;
    s.LastEnd = why;
    // (a lone spawn's: no character came of it, so its lend ends now, unless others use it; a retry asks another spawner)
    if (s.Lone >= 0 && s.LoneHandle)
      pose_lone::EndLend(s.LoneHandle, s.Id, EndText(why));
    bool another = why == util::hooks::StandInEnd_NoneMade || why == util::hooks::StandInEnd_NoSpawner ||
      why == util::hooks::StandInEnd_AllTried || why == util::hooks::StandInEnd_NotSent ||
      why == util::hooks::StandInEnd_OtherTemplate;
    if (another && (int)s.Tried.size() < MaxTries)
    {
      util::log::Write("Pose: spawn #%d (%s): %s: another spawner is asked", s.Id, ShortName(s.Template), EndText(why));
      s.State = pose_spawn::State_Asking;
      Say(s, "Not made (%s): another spawner is asked...", EndText(why));
      return;
    }
    Fail(s, false, "None was made: %s", EndText(why));
  }

  // A failure once it was moved: a taken one is given back (FailAfter: it ends Failed with this text), a spawn taken out
  void FailPlaced(Spawn& s, char const* format, ...)
  {
    char text[256];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
    va_end(args);
    if (!s.Take)
    {
      Fail(s, true, "%s", text);
      return;
    }
    s.FailAfter = true;
    strncpy_s(s.FailText, text, _TRUNCATE);
    s.State = pose_spawn::State_GivingBack;
    s.GiveBacks = 0;
    s.GiveBackAt = 0;
    Say(s, "%s: being given back where the game had it...", text);
    util::log::Warning("Pose: take #%d (%s): %s: being given back", s.Id, ShortName(s.Template), text);
  }

  // ---- The story places (2026-11-23; design_notoffered section 3, interfaces.md): their rows, flags and texts

  // The catalog's row of these Flags, -1 none
  int RowOf(unsigned flags)
  {
    for (int k = 0; k < pose_spawn_catalog::SetCount; ++k)
      if (pose_spawn_catalog::Sets[k].Flags == flags)
        return k;
    return -1;
  }

  // Init: each catalog row's Mode against Util/Hooks.cpp's table (util::hooks::CharacterSetMode): a row they disagree
  // on is taken as 0 (neither held in nor switched on), warned; a 0 both have (Icarus's #10, never held: its trigger's
  // OnLeave goes into Back in the Game's world) is kept as agreed (g_SetAgreed), not warned
  void CheckSetModes()
  {
    for (int k = 0; k < pose_spawn_catalog::SetCount; ++k)
    {
      pose_spawn_catalog::CharacterSet const& set = pose_spawn_catalog::Sets[k];
      int mode = util::hooks::CharacterSetMode(set.Flags);
      g_SetAgreed[k] = mode == set.Mode;
      g_SetMode[k] = mode == set.Mode ? mode : 0;
      if (mode != set.Mode)
        util::log::Warning("Pose: the catalog's character set %s (Flags %u) has Mode %d, the hooks' table %d: it isn't "
          "brought in (one of the two is out of date)", set.Name, set.Flags, set.Mode, mode);
    }
  }

  // A story flag's name for the texts (StoryReads' name; "flag N" for one it doesn't read)
  void FlagName(unsigned hash, char* out, size_t size)
  {
    char const* name = story_reads::StoryFlagName(story_reads::StoryFlagIndex(hash));
    if (name && name[0])
      _snprintf_s(out, size, _TRUNCATE, "%s", name);
    else
      _snprintf_s(out, size, _TRUNCATE, "flag %u", hash);
  }

  // A story flag as the game reads it (the server's thread): 1 read (value; an absent flag reads 0 to the game, as
  // StoryReads.h says), 0 busy (the game holds the manager's lock: asked again), -1 not read (status says why)
  int StoryValue(unsigned hash, int& value, int& status)
  {
    value = 0;
    status = story_reads::ReadFlag(hash, &value);
    if (status == story_reads::Read_Value)
      return 1;
    if (status == story_reads::Read_Absent)
    {
      value = 0;
      return 1;
    }
    value = 0;
    return status == story_reads::Read_Busy ? 0 : -1;
  }

  // A read value for a text: "17", "absent (0 to the game)", or its status
  void ValueText(int status, int value, char* out, size_t size)
  {
    if (status == story_reads::Read_Value)
      _snprintf_s(out, size, _TRUNCATE, "%d", value);
    else
      _snprintf_s(out, size, _TRUNCATE, "%s", story_reads::StatusText(status));
  }

  // The row's trigger's Enabled at that value of its StateHash, as the data has it
  bool RowOnAt(int row, int value)
  {
    pose_spawn_catalog::CharacterSet const& set = pose_spawn_catalog::Sets[row];
    return (value >= set.StateMin && value <= set.StateMax) != set.StateNot;
  }

  // The story's word on a row's camera trigger now (the server's thread): 1 on, 0 off (the data's formula at its flag's
  // value read now: RowOnAt), -1 not known (its flag not read now, busy included; Trainstation's 3 mission statuses,
  // which the tools don't read). A story place's or an OM set's row with no flag the tools read: on once installed (1).
  // value: its flag as read, for a text ("" no flag)
  int StoryHasOn(int row, char* value, size_t size)
  {
    pose_spawn_catalog::CharacterSet const& set = pose_spawn_catalog::Sets[row];
    value[0] = 0;
    if (!set.StateHash)
      return StoryGroup(set.Group) || row < FirstStoryRow ? 1 : -1;
    int read = 0, status = 0;
    int got = StoryValue(set.StateHash, read, status);
    ValueText(status, read, value, size);
    if (got <= 0)
      return -1;
    return RowOnAt(row, read) ? 1 : 0;
  }

  // The same for a group's rows together: 1 when one of them is on, 0 when every one is off, -1 else
  int StoryHasGroupOn(int group)
  {
    bool any = false, unknown = false;
    for (int k = 0; k < pose_spawn_catalog::SetCount; ++k)
      if (pose_spawn_catalog::Sets[k].Group == group)
      {
        char value[64];
        int on = StoryHasOn(k, value, sizeof(value));
        if (on == 1)
          return 1;
        any = true;
        unknown = unknown || on < 0;
      }
    return !any || unknown ? -1 : 0;
  }

  // What the data says turns the row's trigger on: "on at CharacterState_Icarus 17", "on at CharacterState_Nomad 0-1",
  // "on while CharacterState_Rebecca isn't 3"; no flag the tools read: a story place's or an OM set's "on once
  // installed", Trainstation's "on by 3 missions' statuses (not read by the tools)" (the catalog's notes)
  void FormulaText(int row, char* out, size_t size)
  {
    pose_spawn_catalog::CharacterSet const& set = pose_spawn_catalog::Sets[row];
    if (!set.StateHash)
    {
      _snprintf_s(out, size, _TRUNCATE, "%s", StoryGroup(set.Group) || row < FirstStoryRow ? "on once installed" :
        "on by 3 missions' statuses (not read by the tools)");
      return;
    }
    char name[64], range[32];
    FlagName(set.StateHash, name, sizeof(name));
    if (set.StateMin == set.StateMax)
      sprintf_s(range, "%d", set.StateMin);
    else
      sprintf_s(range, "%d-%d", set.StateMin, set.StateMax);
    _snprintf_s(out, size, _TRUNCATE, set.StateNot ? "on while %s isn't %s" : "on at %s %s", name, range);
  }

  // A row's number in its layer for the texts ("#10" of "Icarus (layer56 #10)"; its Name when it has none)
  void RowNumber(int row, char* out, size_t size)
  {
    char const* name = pose_spawn_catalog::Sets[row].Name;
    char const* number = strchr(name, '#');
    size_t n = 0;
    if (number)
      while (number[n] && number[n] != ')')
        ++n;
    else
    {
      number = name;
      n = strlen(name);
    }
    _snprintf_s(out, size, _TRUNCATE, "%.*s", (int)n, number);
  }

  // The same for a group's rows together: one row's; rows of one flag whose ranges meet as one ("on at
  // CharacterState_Nomad 0-8"); else each row's, " / " between them. Then its flag's value now ("; this save 9"; the
  // server's thread)
  void GroupFormulaText(int group, char* out, size_t size)
  {
    int rows[pose_spawn_catalog::SetCount], n = 0;
    for (int k = 0; k < pose_spawn_catalog::SetCount; ++k)
      if (pose_spawn_catalog::Sets[k].Group == group)
        rows[n++] = k;
    if (!n)
    {
      _snprintf_s(out, size, _TRUNCATE, "no camera trigger in the tools' table");
      return;
    }
    unsigned hash = pose_spawn_catalog::Sets[rows[0]].StateHash;
    bool merge = n > 1 && hash;
    for (int i = 0; i < n && merge; ++i)
      merge = pose_spawn_catalog::Sets[rows[i]].StateHash == hash && !pose_spawn_catalog::Sets[rows[i]].StateNot;
    int lo = 0, hi = 0;
    if (merge)
    {
      // (the rows' ranges by their start: one range when each starts at most 1 past the end so far)
      std::sort(rows, rows + n, [](int a, int b) { return pose_spawn_catalog::Sets[a].StateMin <
        pose_spawn_catalog::Sets[b].StateMin; });
      lo = pose_spawn_catalog::Sets[rows[0]].StateMin;
      hi = pose_spawn_catalog::Sets[rows[0]].StateMax;
      for (int i = 1; i < n && merge; ++i)
      {
        merge = pose_spawn_catalog::Sets[rows[i]].StateMin <= hi + 1;
        hi = (std::max)(hi, pose_spawn_catalog::Sets[rows[i]].StateMax);
      }
    }
    char name[64];
    FlagName(hash, name, sizeof(name));
    if (merge)
      _snprintf_s(out, size, _TRUNCATE, "its camera triggers are on at %s %d-%d", name, lo, hi);
    else
    {
      _snprintf_s(out, size, _TRUNCATE, "its camera trigger%s %s ", n == 1 ? "" : "s", n == 1 ? "is" : "are");
      for (int i = 0; i < n; ++i)
      {
        char one[120];
        FormulaText(rows[i], one, sizeof(one));
        size_t used = strlen(out);
        _snprintf_s(out + used, size - used, _TRUNCATE, "%s%s", i ? " / " : "", one);
      }
    }
    if (hash)
    {
      int value = 0, status = 0;
      StoryValue(hash, value, status);
      char valueText[64];
      ValueText(status, value, valueText, sizeof(valueText));
      size_t used = strlen(out);
      _snprintf_s(out + used, size - used, _TRUNCATE, "; this save %s", valueText);
    }
  }

  // Its group's own story flags (its rows' state and guard flags, its check's), as StoryReads' indexes: how many
  int OwnFlags(int group, int* out, int most)
  {
    unsigned hashes[2 * pose_spawn_catalog::SetCount + 3];
    int n = 0;
    for (int k = 0; k < pose_spawn_catalog::SetCount; ++k)
      if (pose_spawn_catalog::Sets[k].Group == group)
      {
        hashes[n++] = pose_spawn_catalog::Sets[k].StateHash;
        hashes[n++] = pose_spawn_catalog::Sets[k].GuardHash;
      }
    if (group >= 0 && group < pose_spawn_catalog::GroupCount &&
        pose_spawn_catalog::Groups[group].Check == pose_spawn_catalog::Check_Birdman)
    {
      hashes[n++] = BirdmanStateHash;
      hashes[n++] = BirdmanRouteHash;
      hashes[n++] = BirdmanSceneHash;
    }
    int count = 0;
    for (int i = 0; i < n; ++i)
    {
      int index = hashes[i] ? story_reads::StoryFlagIndex(hashes[i]) : -1;
      if (index < 0 || std::find(out, out + count, index) != out + count)
        continue;
      if (count < most)
        out[count++] = index;
    }
    return count;
  }

  // The 23 story flags (StoryReads' table, by index) read now (the server's thread)
  void ReadProgression(int* status, int* value)
  {
    for (int i = 0; i < story_reads::StoryFlagCount; ++i)
    {
      value[i] = 0;
      status[i] = story_reads::ReadFlag(story_reads::StoryFlagHash(i), &value[i]);
    }
  }

  // Its group's own flags as read: "CharacterState_Plastic 2" (before: "... 2 (before 2)"), or "" none
  void OwnText(int group, int const* status, int const* value, char* out, size_t size, int const* beforeStatus = nullptr,
    int const* beforeValue = nullptr)
  {
    int own[16];
    int n = OwnFlags(group, own, 16);
    out[0] = 0;
    for (int i = 0; i < n; ++i)
    {
      char now[64], before[64] = "";
      ValueText(status[own[i]], value[own[i]], now, sizeof(now));
      if (beforeStatus)
      {
        char was[56];
        ValueText(beforeStatus[own[i]], beforeValue[own[i]], was, sizeof(was));
        _snprintf_s(before, sizeof(before), _TRUNCATE, " (before %s)", was);
      }
      size_t used = strlen(out);
      _snprintf_s(out + used, size - used, _TRUNCATE, "%s%s %s%s", i ? ", " : "", story_reads::StoryFlagName(own[i]), now,
        before);
    }
  }

  // Whether story flag i (StoryReads' index) reads otherwise now than before: 1 it does, 0 not, -1 not compared (not a
  // value or absent before or now)
  int Differs(int i, int const* beforeStatus, int const* beforeValue, int const* status, int const* value)
  {
    bool was = beforeStatus[i] == story_reads::Read_Value || beforeStatus[i] == story_reads::Read_Absent;
    bool is = status[i] == story_reads::Read_Value || status[i] == story_reads::Read_Absent;
    if (!was || !is)
      return -1;
    return beforeStatus[i] == status[i] && (status[i] == story_reads::Read_Absent || beforeValue[i] == value[i]) ? 0 : 1;
  }

  // The story flags that read otherwise now than before ("X 2 -> 0"; an absent one shown as such), of those in own
  // (mine true: a group's OwnFlags) or of the others (mine false): how many; unread: how many of them couldn't be
  // compared (not a value or absent before or now)
  int Changes(int const* beforeStatus, int const* beforeValue, int const* status, int const* value, int const* own, int nOwn,
    bool mine, char* out, size_t size, int& unread)
  {
    int changed = 0;
    unread = 0;
    out[0] = 0;
    for (int i = 0; i < story_reads::StoryFlagCount; ++i)
    {
      if ((std::find(own, own + nOwn, i) != own + nOwn) != mine)
        continue;
      int differs = Differs(i, beforeStatus, beforeValue, status, value);
      if (differs < 0)
      {
        ++unread;
        continue;
      }
      if (!differs)
        continue;
      char a[48], b[48];
      ValueText(beforeStatus[i], beforeValue[i], a, sizeof(a));
      ValueText(status[i], value[i], b, sizeof(b));
      size_t used = strlen(out);
      _snprintf_s(out + used, size - used, _TRUNCATE, "%s%s %s -> %s", changed ? ", " : "", story_reads::StoryFlagName(i), a,
        b);
      ++changed;
    }
    return changed;
  }

  // A row's guard read now (the server's thread): 1 passes (none, or not at GuardBad), 2 at GuardBad, 0 busy, -1 not
  // read; value / status: the read
  int GuardOf(int row, int& value, int& status)
  {
    value = 0;
    status = story_reads::Read_Value;
    pose_spawn_catalog::CharacterSet const& set = pose_spawn_catalog::Sets[row];
    if (!set.GuardHash)
      return 1;
    int read = StoryValue(set.GuardHash, value, status);
    if (read <= 0)
      return read;
    return value == set.GuardBad ? 2 : 1;
  }

  // A story group's take (StepFinding, while it holds nothing yet): its place's camera trigger chosen, at most every
  // ChooseEveryMs (design_notoffered 3 (c)). It only decides (WantFlags, WantEnable): the hold is made in ServerUpdate's
  // write-back under the list's lock (HoldChosen), so a take removed while this ran holds nothing. In order: no
  // mission runs and none of its linked missions' worlds is in (story_reads::StoryPlaceClear); its place's own check
  // and its kind's need (a place that makes nobody now fails at once); then the first of its rows whose trigger is on
  // by the game, held in by the tools' table, and whose guard passes (a guard at its bad value, or a row never held -
  // Icarus's #10 at his states 5-6 - is passed over with its reason; Plastic's, her only row, fails then); none, with
  // the tick: its first Set_Enable row that's off, to be switched on (story-wrong). Unticked, a failure points to the
  // tick only when that row reads off or on by the tools in this pass. A read not there yet (-1, busy, a trigger not
  // set up) is waited for ChooseWaitMs
  void ChooseTrigger(Spawn& s, ULONGLONG now)
  {
    using namespace pose_spawn_catalog;
    if (s.ChooseAt && now - s.ChooseAt < ChooseEveryMs)
      return;
    s.ChooseAt = now;
    if (!s.ChooseSince)
      s.ChooseSince = now;
    bool late = now - s.ChooseSince >= ChooseWaitMs;
    SetGroup const& group = Groups[s.Group];
    char why[300];
    int clear = story_reads::StoryPlaceClear(group.Missions, group.MissionCount, why, sizeof(why));
    if (clear == 0)
    {
      Fail(s, false, "%s", why);
      return;
    }
    if (clear < 0)
    {
      if (late)
        Fail(s, false, "Whether a mission or its world is in couldn't be read (%s): story people aren't brought in", why);
      else
        Say(s, "Choosing its place's camera trigger (whether a mission or its world is in isn't readable yet)...");
      return;
    }
    int value = 0, status = 0;
    char name[64];
    // (a flag not read: a busy one asked again till ChooseWaitMs, then failed; any other status failed at once)
    auto unread = [&](unsigned hash, char const* what) {
      FlagName(hash, name, sizeof(name));
      if (status == story_reads::Read_Busy && !late)
        Say(s, "Choosing its place's camera trigger (%s reads busy: asked again)...", name);
      else
        Fail(s, false, "%s couldn't be read (%s): %s", name, story_reads::StatusText(status), what);
    };
    if (group.Check == Check_Birdman)
    {
      int state = 0, route = 0, scene = 0;
      bool sceneRead = false;
      if (StoryValue(BirdmanStateHash, state, status) <= 0)
      {
        unread(BirdmanStateHash, "whether Birdman's place makes him now isn't known: not brought in");
        return;
      }
      if (StoryValue(BirdmanRouteHash, route, status) <= 0)
      {
        unread(BirdmanRouteHash, "whether Birdman's place makes him now isn't known: not brought in");
        return;
      }
      if (route <= 0)
      {
        if (StoryValue(BirdmanSceneHash, scene, status) <= 0)
        {
          unread(BirdmanSceneHash, "whether Birdman's place makes him now isn't known: not brought in");
          return;
        }
        sceneRead = true;
      }
      if (!((route > 0 || scene > 0) && state != BirdmanNotAt))
      {
        char sceneText[16] = "not read";
        if (sceneRead)
          sprintf_s(sceneText, "%d", scene);
        Fail(s, false, "Birdman's place makes nobody at this point of the story (Birdman's Route not done, or his state is "
          "%d: GoldCompleted_Birdman's Route %d, Birdman's Route_SceneDone %s, CharacterState_Birdman %d)", BirdmanNotAt,
          route, sceneText, state);
        return;
      }
    }
    // (Icarus's state as his place's check read it: madeHash 0 none read; madeState then 1-17, for a text below)
    unsigned madeHash = 0;
    int madeState = 0;
    if (group.Check == Check_IcarusMade)
    {
      unsigned hash = 0;
      for (int k = 0; k < SetCount && !hash; ++k)
        if (Sets[k].Group == s.Group)
          hash = Sets[k].StateHash;
      int state = 0;
      if (StoryValue(hash, state, status) <= 0)
      {
        unread(hash, "whether Icarus's place makes him now isn't known: not brought in");
        return;
      }
      if (state < IcarusMadeMin || state > IcarusMadeMax)
      {
        Fail(s, false, "%s makes nobody at his story state %d (it makes him at %d-%d)", group.Label, state, IcarusMadeMin,
          IcarusMadeMax);
        return;
      }
      madeHash = hash;
      madeState = state;
    }
    Entry const* entry = s.EntryIndex >= 0 && s.EntryIndex < Count ? &Entries[s.EntryIndex] : nullptr;
    if (entry && entry->NeedHash)
    {
      int need = 0;
      if (StoryValue(entry->NeedHash, need, status) <= 0)
      {
        unread(entry->NeedHash, "whether it comes now isn't known: not brought in");
        return;
      }
      if (need < entry->NeedMin)
      {
        Fail(s, false, "%s", entry->NeedText ? entry->NeedText : "It doesn't come at this point of the story");
        return;
      }
    }
    // Its rows' triggers, in one pass
    int rows[SetCount], states[SetCount];
    unsigned flags[SetCount];
    __int64 entities[SetCount];
    int n = 0;
    for (int k = 0; k < SetCount; ++k)
      if (Sets[k].Group == s.Group)
      {
        rows[n] = k;
        flags[n] = Sets[k].Flags;
        ++n;
      }
    int found = util::hooks::CharacterSetTriggers(flags, n, states, entities);
    // (one on that the tools may hold in: a row never held, Icarus's #10, doesn't count, so the others are waited for)
    bool anyOn = false;
    for (int i = 0; i < n; ++i)
      anyOn = anyOn || (states[i] == 1 && (RowMode(rows[i]) & Mode_Hold));
    if (!found || (found < n && !anyOn))
    {
      if (!late)
      {
        Say(s, "Looking for its place's camera trigger%s (%d of %d set up)...", n == 1 ? "" : "s", found, n);
        return;
      }
      if (!found)
      {
        Fail(s, false, "Its place's camera trigger%s set up in this level", n == 1 ? " isn't" : "s aren't");
        return;
      }
    }
    int chosen = -1, chosenAt = -1, blocked = -1, blockedValue = 0, enableRow = -1, enableState = -1, toolsRow = -1;
    int unheld = -1, disagreed = -1;
    bool chosenOn = false;
    for (int i = 0; i < n; ++i)
      if (enableRow < 0 && (RowMode(rows[i]) & Mode_Enable) && (RowMode(rows[i]) & Mode_Hold))
      {
        enableRow = rows[i];
        enableState = states[i];
      }
    for (int i = 0; i < n && chosen < 0; ++i)
    {
      int k = rows[i];
      if (states[i] != 1)
        continue;
      // (on, but not held in by the tools: never (Mode 0 in both tables: Icarus's #10, its trigger's OnLeave going into
      // Back in the Game's world), or the two tables disagree on it: passed over, as a guard at its bad value is)
      if (!(RowMode(k) & Mode_Hold))
      {
        int& first = g_SetAgreed[k] ? unheld : disagreed;
        if (first < 0)
          first = k;
        continue;
      }
      // (on by the tools' own switch-on for another take: taken from with the tick only; whether the story has it off
      // is read for the failure's text)
      bool byTools = util::hooks::CharacterSetEnabled(Sets[k].Flags) == 1;
      if (byTools && !s.StoryOff)
      {
        if (toolsRow < 0)
          toolsRow = k;
        continue;
      }
      int guard = GuardOf(k, value, status);
      if (guard <= 0)
      {
        char what[200];
        _snprintf_s(what, sizeof(what), _TRUNCATE, "letting %s go sets it to 0 at %d, so it isn't brought in", Sets[k].Label,
          Sets[k].GuardBad);
        unread(Sets[k].GuardHash, what);
        return;
      }
      if (guard == 2)
      {
        if (blocked < 0)
        {
          blocked = k;
          blockedValue = value;
        }
        continue;
      }
      chosen = k;
      chosenAt = i;
      chosenOn = !byTools;
    }
    if (chosen < 0 && s.StoryOff)
      for (int i = 0; i < n && chosen < 0; ++i)
      {
        int k = rows[i];
        if (k != enableRow || states[i] != 0)
          continue;
        int guard = GuardOf(k, value, status);
        if (guard <= 0)
        {
          char what[200];
          _snprintf_s(what, sizeof(what), _TRUNCATE, "letting %s go sets it to 0 at %d, so it isn't switched on",
            Sets[k].Label, Sets[k].GuardBad);
          unread(Sets[k].GuardHash, what);
          return;
        }
        if (guard == 2)
        {
          if (blocked < 0)
          {
            blocked = k;
            blockedValue = value;
          }
          continue;
        }
        chosen = k;
        chosenAt = i;
        chosenOn = false;
      }
    if (chosen < 0)
    {
      char formula[300];
      GroupFormulaText(s.Group, formula, sizeof(formula));
      // (unticked, the tick's hint only where ticking would switch its Set_Enable row on or take from it: that row reads
      // 0, or on by the tools' switch-on for another take, in this pass; not set up or not read: the plain text.
      // "(story-wrong)" when the story has that row off now)
      bool hint = enableRow >= 0 && !s.StoryOff && (enableState == 0 || (enableState == 1 &&
        util::hooks::CharacterSetEnabled(Sets[enableRow].Flags) == 1));
      char const* enableVerb = enableState == 1 ? "take from" : "switch";
      char const* enableOn = enableState == 1 ? "" : " on";
      char const* enableWrong = "";
      if (hint)
      {
        char enableValue[64];
        enableWrong = StoryHasOn(enableRow, enableValue, sizeof(enableValue)) == 0 ? " (story-wrong)" : "";
      }
      if (blocked >= 0)
      {
        FlagName(Sets[blocked].GuardHash, name, sizeof(name));
        if (hint)
          Fail(s, false, "%s is %d now: letting %s go would then set it to 0 (the game's own write), so it isn't used; tick "
            "'Also the places the story has off' to %s %s%s instead%s", name, blockedValue, Sets[blocked].Label, enableVerb,
            Sets[enableRow].Label, enableOn, enableWrong);
        else
          Fail(s, false, "%s is %d now: letting %s go would then set it to 0 (the game's own write): not brought in", name,
            blockedValue, Sets[blocked].Label);
      }
      else if (unheld >= 0)
      {
        // (never held: Mode 0 in both tables; Icarus's #10 the only one [make_catalog.py asserts it]. With his state as
        // his place's check read it in this pass, 1-17, the longest text is 249 characters, measured; Message holds 255)
        CharacterSet const& u = Sets[unheld];
        char head[120], reason[200], number[24], enableName[64];
        bool numbered = u.StateHash && u.StateHash == madeHash;
        if (numbered)
        {
          RowNumber(unheld, number, sizeof(number));
          _snprintf_s(head, sizeof(head), _TRUNCATE, "At %s's story state %d his place's trigger %s", group.Name, madeState,
            number);
        }
        else
          _snprintf_s(head, sizeof(head), _TRUNCATE, "%s", u.Label);
        if (u.Flags == Icarus10Flags && u.LetGoMission)
          _snprintf_s(reason, sizeof(reason), _TRUNCATE, "(its let-go could send an event into %s's world, read to go on to a "
            "story write)", u.LetGoMission);
        else if (u.LetGoMission)
          _snprintf_s(reason, sizeof(reason), _TRUNCATE, "(its let-go could send an event into %s's world)", u.LetGoMission);
        else
          _snprintf_s(reason, sizeof(reason), _TRUNCATE, "(Mode 0 in both of their tables)");
        if (hint)
        {
          if (numbered)
            RowNumber(enableRow, enableName, sizeof(enableName));
          else
            _snprintf_s(enableName, sizeof(enableName), _TRUNCATE, "%s", Sets[enableRow].Label);
          Fail(s, false, "%s isn't held by the tools %s: tick 'Also the places the story has off' to %s %s%s instead%s", head,
            reason, enableVerb, enableName, enableOn, enableWrong);
        }
        else
          Fail(s, false, "%s isn't held by the tools %s: not brought in", head, reason);
      }
      else if (disagreed >= 0)
        Fail(s, false, "%s reads on, but the tools' table of character sets and the catalog don't agree on it (see CT.log): "
          "not brought in", Sets[disagreed].Label);
      else if (toolsRow >= 0)
      {
        // (the story's word on it read now: "the story has it off" only when its formula is off at its flag's value;
        // each text under 255 characters with the longest row and value, measured)
        char rowFormula[120], valueText[64];
        FormulaText(toolsRow, rowFormula, sizeof(rowFormula));
        int on = StoryHasOn(toolsRow, valueText, sizeof(valueText));
        if (on == 0)
          Fail(s, false, "%s is on only by the tools' switch-on for another take (the story has it off: %s; read %s): tick "
            "'Also the places the story has off' to take from it too (story-wrong)", Sets[toolsRow].Label, rowFormula,
            valueText);
        else if (on == 1)
          Fail(s, false, "%s is on by the tools' switch-on for another take (the data: %s; read %s: the story has it on too "
            "now): tick 'Also the places the story has off' to take from it too", Sets[toolsRow].Label, rowFormula,
            valueText);
        else
          Fail(s, false, "%s is on by the tools' switch-on for another take (the data: %s; its flag: %s): tick 'Also the "
            "places the story has off' to take from it too", Sets[toolsRow].Label, rowFormula, valueText);
      }
      else
      {
        // (its triggers read off; "the story has it off" only when every row's formula is off at its flag's value now)
        int on = StoryHasGroupOn(s.Group);
        char offText[420];
        if (on == 0)
          _snprintf_s(offText, sizeof(offText), _TRUNCATE, "The story has %s off now (%s)", group.Label, formula);
        else if (on == 1)
          _snprintf_s(offText, sizeof(offText), _TRUNCATE, "%s reads off now, not as the data says (%s: installing, or a "
            "wrong read?)", group.Label, formula);
        else
          _snprintf_s(offText, sizeof(offText), _TRUNCATE, "%s reads off now (%s)", group.Label, formula);
        // (here its Set_Enable row reads 0, unticked, or isn't set up: one on by the tools is toolsRow's, a 0 is
        // chosen with the tick; story-wrong when the story has that row off now)
        if (hint)
          Fail(s, false, "%s: tick 'Also the places the story has off' to switch it on%s", offText, enableWrong);
        else if (enableRow >= 0 && enableState < 0)
          Fail(s, false, "%s, and %s, the one the tools switch on, isn't set up in this level", offText, Sets[enableRow].Name);
        else if (enableRow >= 0)
          Fail(s, false, "%s: not brought in", offText);
        else
          Fail(s, false, "%s: not brought in (the tools don't switch it on)", offText);
      }
      return;
    }
    // Chosen: held in at the write-back (HoldChosen), the progression as it reads now kept for its after-read
    s.ChosenRow = chosen;
    s.WantFlags = Sets[chosen].Flags;
    s.WantEnable = !chosenOn;
    s.TriggerState = states[chosenAt];
    s.TriggerReadAt = now;
    ReadProgression(s.BeforeStatus, s.BeforeValue);
    OwnText(s.Group, s.BeforeStatus, s.BeforeValue, s.Before, sizeof(s.Before));
    char formula[120], readText[80] = "";
    FormulaText(chosen, formula, sizeof(formula));
    int index = Sets[chosen].StateHash ? story_reads::StoryFlagIndex(Sets[chosen].StateHash) : -1;
    if (index >= 0)
    {
      char valueText[64];
      ValueText(s.BeforeStatus[index], s.BeforeValue[index], valueText, sizeof(valueText));
      _snprintf_s(readText, sizeof(readText), _TRUNCATE, "; read %s", valueText);
    }
    char passed[400] = "";
    if (blocked >= 0)
      _snprintf_s(passed, sizeof(passed), _TRUNCATE, "; %s passed over: its guard reads %d", Sets[blocked].Name, blockedValue);
    if (unheld >= 0)
    {
      size_t used = strlen(passed);
      _snprintf_s(passed + used, sizeof(passed) - used, _TRUNCATE, "; %s passed over: never held by the tools%s%s%s",
        Sets[unheld].Name, Sets[unheld].LetGoMission ? " (its OnLeave sends an event into " : "", Sets[unheld].LetGoMission ?
        Sets[unheld].LetGoMission : "", Sets[unheld].LetGoMission ? "'s world)" : "");
    }
    if (disagreed >= 0)
    {
      size_t used = strlen(passed);
      _snprintf_s(passed + used, sizeof(passed) - used, _TRUNCATE, "; %s passed over: the tools' table of character sets and "
        "the catalog don't agree on it", Sets[disagreed].Name);
    }
    // story-wrong only when the data's formula is off at the value read now (StoryHasOn 0); kept for the texts after
    // the choice (ChosenStoryOn)
    char const* how = "on: the game's own";
    int storyOn = 1;
    if (!chosenOn)
    {
      char storyValue[64];
      storyOn = StoryHasOn(chosen, storyValue, sizeof(storyValue));
      if (states[chosenAt] == 1)
        how = storyOn == 0 ? "on by the tools' switch-on for another take: story-wrong" : storyOn == 1 ? "on by the tools' "
          "switch-on for another take (the story has it on too now)" : "on by the tools' switch-on for another take (whether "
          "the story has it on isn't read now)";
      else
        how = storyOn == 0 ? "off: to be switched on by the tools, story-wrong" : storyOn == 1 ? "off: to be switched on by "
          "the tools (it reads off, not as the data says: installing, or a wrong read?)" : "off: to be switched on by the "
          "tools (whether the story has it off isn't read now)";
    }
    s.ChosenStoryOn = storyOn;
    s.ChosenTrigger = states[chosenAt];
    util::log::Write("Pose: take #%d (%s): its place's camera trigger chosen: %s (%s; the data: %s%s)%s; the progression "
      "before: %s", s.Id, ShortName(s.Template), Sets[chosen].Name, how, formula, readText, passed, s.Before[0] ? s.Before :
      "no story flag of its own");
    Say(s, "Its place's camera trigger chosen (%s): holding it in...", Sets[chosen].Label);
  }

  // A held story take's missions, every ClearEveryMs (StepFinding once its place is held, StepFound, StepPlacing,
  // StepPlaced): a mission running or being started or stopped, or a linked mission's world in, gives its person
  // back to the story (one found but not moved is left to the game; one moved is given back where the game had it;
  // its hold marked for its after-read, LetZonesGo); not readable now: logged once, kept (design_notoffered 3 (f)).
  // False when it ended the take
  bool StoryStillClear(Spawn& s, ULONGLONG now)
  {
    if (!s.Story || s.Group < 0 || s.Group >= pose_spawn_catalog::GroupCount || (s.ClearAt && now - s.ClearAt < ClearEveryMs))
      return true;
    s.ClearAt = now;
    pose_spawn_catalog::SetGroup const& group = pose_spawn_catalog::Groups[s.Group];
    char why[300];
    int clear = story_reads::StoryPlaceClear(group.Missions, group.MissionCount, why, sizeof(why));
    s.ClearRead = clear > 0 ? 1 : clear < 0 ? -1 : 0;
    if (clear > 0)
      return true;
    if (clear < 0)
    {
      if (!s.ClearWarned)
        util::log::Warning("Pose: take #%d (%s): whether a mission or its world is in isn't readable now (%s): kept (read "
          "again each second)", s.Id, ShortName(s.Template), why);
      s.ClearWarned = true;
      return true;
    }
    // (given back for the missions: its hold's after-read says so, MissionKept)
    strncpy_s(s.MissionGiveBack, why, _TRUNCATE);
    if (s.State == pose_spawn::State_Asking)
    {
      Fail(s, false, "%s", why);
      return false;
    }
    if (s.State == pose_spawn::State_Found || (s.State == pose_spawn::State_Placing && s.Teleports == 0))
    {
      // (dressed by the tools, not moved yet: given back, his own look put back first: StepGivingBack)
      if (s.LookByTools)
      {
        FailPlaced(s, "%s", why);
        return false;
      }
      util::hooks::RemoveStandIn(s.StandIn);
      Fail(s, false, "%s: left to the game (it wasn't moved)", why);
      return false;
    }
    FailPlaced(s, "%s", why);
    return false;
  }

  // ---- The game's own looks (2026-11-29, NotOffered_Decompile_2026-11-29 design A and its skeptic; see PoseSpawn.h)

  // The code they rely on: 0 as known, else the address of the first that isn't (any thread; Init's)
  __int64 LookCodeKnown()
  {
    BYTE const* b = (BYTE const*)g_gameHandle;
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      for (LookCode const& c : LookCodes)
        if (memcmp(b + c.Rva, c.Bytes, c.Size))
          return 0x140000000ll + c.Rva;
      if (!CallTargets(b, LastCharacterCallRva, LastCharacterRva))
        return 0x140000000ll + LastCharacterCallRva;
      if (!CallTargets(b, 0x3377A57, 0x347E420))
        return 0x140000000ll + 0x3377A57;
      if (!CallTargets(b, 0x33779B2, 0x3366D40))
        return 0x140000000ll + 0x33779B2;
      if (*(__int64 const*)(base + PamCustomizeCompVTableRva) != base + PamCustomizeCompSlot0Rva)
        return 0x140000000ll + PamCustomizeCompVTableRva;
      if (*(__int64 const*)(base + CustomizeCompVTableRva) != base + CustomizeCompSlot0Rva)
        return 0x140000000ll + CustomizeCompVTableRva;
      if (*(__int64 const*)(base + ClientCustomizeCompVTableRva) != base + ClientCustomizeCompSlot0Rva)
        return 0x140000000ll + ClientCustomizeCompVTableRva;
      if (*(__int64 const*)(base + ServerCharacterVTableRva + 0x108) != base + GetComponentRva ||
          *(__int64 const*)(base + ClientCharacterVTableRva + 0x108) != base + GetComponentRva)
        return 0x140000000ll + GetComponentRva;
      if (*(__int64 const*)(base + PamCcdVTableRva) == 0)
        return 0x140000000ll + PamCcdVTableRva;
      // (the VisualUnlockAsset's vtable, the looks' picks told by it: its slot 0 the getType leaf (lea rax, [rel]; ret) of
      // its TypeInfo, of its class; PoseLone.cpp's TypeKnown's way)
      if (*(__int64 const*)(base + VisualUnlockVTableRva) != base + VisualUnlockSlot0Rva)
        return 0x140000000ll + VisualUnlockVTableRva;
      BYTE const* leaf = b + VisualUnlockSlot0Rva;
      if (leaf[0] != 0x48 || leaf[1] != 0x8D || leaf[2] != 0x05 || leaf[7] != 0xC3)
        return 0x140000000ll + VisualUnlockSlot0Rva;
      int rel = 0;
      memcpy(&rel, leaf + 3, sizeof(rel));
      if (VisualUnlockSlot0Rva + 7 + rel != VisualUnlockTypeRva || *(WORD const*)(b + VisualUnlockTypeRva +
          TypeInfoFirstClassOffset) != VisualUnlockClass)
        return 0x140000000ll + VisualUnlockTypeRva;
      // (the customization components' classes, as the game's walk reads them from their type infos)
      g_CompFirst = *(WORD const*)(b + CustomizeCompTypeRva + TypeInfoFirstClassOffset);
      g_CompLast = *(WORD const*)(b + CustomizeCompTypeRva + TypeInfoLastClassOffset);
      g_ClientCompFirst = *(WORD const*)(b + ClientCustomizeCompTypeRva + TypeInfoFirstClassOffset);
      g_ClientCompLast = *(WORD const*)(b + ClientCustomizeCompTypeRva + TypeInfoLastClassOffset);
      if (!g_CompFirst || g_CompLast < g_CompFirst || g_CompLast - g_CompFirst >= 8)
        return 0x140000000ll + CustomizeCompTypeRva;
      if (!g_ClientCompFirst || g_ClientCompLast < g_ClientCompFirst || g_ClientCompLast - g_ClientCompFirst >= 8)
        return 0x140000000ll + ClientCustomizeCompTypeRva;
      return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0x140000000ll;
    }
  }

  // Icarus's give-back's code (R2): 0 as known, else the address of the first that isn't
  __int64 LookBackCodeKnown()
  {
    BYTE const* b = (BYTE const*)g_gameHandle;
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      for (LookCode const& c : LookBackCodes)
        if (memcmp(b + c.Rva, c.Bytes, c.Size))
          return 0x140000000ll + c.Rva;
      if (*(__int64 const*)(base + ServerCharacterVTableRva + ApplyCustomizationSlotOffset) != base + ApplyCustomizationRva)
        return 0x140000000ll + ServerCharacterVTableRva + ApplyCustomizationSlotOffset;
      if (*(__int64 const*)(base + BaseServerCharacterVTableRva + ApplyCustomizationSlotOffset) != base + ApplyCustomizationRva)
        return 0x140000000ll + BaseServerCharacterVTableRva + ApplyCustomizationSlotOffset;
      return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0x140000000ll;
    }
  }

  // A ServerCustomizeCharacterEntity's Looks[] row (back: Birdman's give-back one), -1 none: its vtable, its data's
  // Flags, its look's name after its last '/', case-blind (any thread; reads only)
  int LookEntityOf(__int64 entity, bool* back)
  {
    *back = false;
    if (entity < 0x10000)
      return -1;
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      if (*(__int64 const*)entity != base + CustomizeEntityVTableRva)
        return -1;
      __int64 data = *(__int64 const*)(entity + LookEntityDataOffset);
      if (data < 0x10000)
        return -1;
      unsigned flags = *(unsigned const*)(data + LookDataFlagsOffset);
      for (int k = 0; k < pose_spawn_catalog::LookCount; ++k)
      {
        pose_spawn_catalog::GameLook const& look = pose_spawn_catalog::Looks[k];
        bool isBack = look.BackFlags && flags == look.BackFlags;
        if (flags != look.EntityFlags && !isBack)
          continue;
        __int64 ccd = *(__int64 const*)(data + LookDataCcdOffset);
        if (ccd < 0x10000)
          return -1;
        char const* name = *(char const* const*)(ccd + LookAssetNameOffset);
        if (!name)
          return -1;
        char const* last = strrchr(name, '/');
        if (_stricmp(last ? last + 1 : name, isBack ? look.BackCcd : look.Ccd))
          return -1;
        *back = isBack;
        return k;
      }
      return -1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  // Its look's CustomizeCharacterData ([[entity + 0x28] + 0x20]), 0 not read
  __int64 LookEntityCcd(__int64 entity)
  {
    __try
    {
      __int64 data = entity >= 0x10000 ? *(__int64 const*)(entity + LookEntityDataOffset) : 0;
      return data >= 0x10000 ? *(__int64 const*)(data + LookDataCcdOffset) : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }

  // A Looks[] row's label in the catalog ("Birdman (sitting)")
  char const* LookLabel(int look)
  {
    if (look < 0 || look >= pose_spawn_catalog::LookCount)
      return "?";
    for (int e = 0; e < pose_spawn_catalog::Count; ++e)
      if (!_stricmp(pose_spawn_catalog::Entries[e].Name, pose_spawn_catalog::Looks[look].Kind))
        return pose_spawn_catalog::Entries[e].Label;
    return pose_spawn_catalog::Looks[look].Ccd;
  }

  // The newest live entity noted for a row (back: its give-back one), 0 none; live: how many live ones match it
  __int64 FindLookEntity(int look, bool back, int* live)
  {
    *live = 0;
    __int64 found = 0;
    std::lock_guard<std::mutex> lock(g_LookMutex);
    for (size_t i = g_LookNotes.size(); i-- > 0;)
    {
      LookNote const& n = g_LookNotes[i];
      bool isBack = false;
      if (n.Look != look || n.Back != back || LookEntityOf(n.Entity, &isBack) != look || isBack != back)
        continue;
      ++*live;
      if (!found)
        found = n.Entity;
    }
    return found;
  }

  // His server customization as the tools read it (design A section 3, guard 7)
  struct LookRead
  {
    __int64 Comp;
    bool Pam;              // the Pam component (+ 0x5D0 read only then)
    __int64 Ghost;
    unsigned Index;
    unsigned Count;
    __int64 Keys[MaxLookParts];
    int Got;
    __int64 SpawnLook;     // + 0x5D0 (0 none, or not the Pam component)
  };

  // 1 read (Keys in the tree's order), 0 not as the tools know it (why), -1 it faulted
  int ReadLook(__int64 character, LookRead* out, char const** why)
  {
    memset(out, 0, sizeof(*out));
    *why = "not read";
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      if (character < 0x10000 || *(__int64 const*)character != base + ServerCharacterVTableRva)
      {
        *why = "not a server character as the tools know them";
        return 0;
      }
      BYTE const* components = *(BYTE const* const*)(character + CharacterComponentsOffset);
      if ((__int64)components < 0x10000)
      {
        *why = "no components";
        return 0;
      }
      int count = (std::min)((int)components[ComponentCountOffset], MaxComponents);
      for (int i = 0; i < count && !out->Comp; ++i)
      {
        BYTE const* entry = components + ComponentEntriesOffset + (__int64)i * ComponentEntrySize;
        unsigned classId = *(WORD const*)entry;
        __int64 component = *(__int64 const*)(entry + ComponentPointerOffset);
        if (classId < g_CompFirst || classId > g_CompLast || component < 0x10000)
          continue;
        __int64 vtable = *(__int64 const*)component;
        if (vtable == base + PamCustomizeCompVTableRva || vtable == base + CustomizeCompVTableRva)
        {
          out->Comp = component;
          out->Pam = vtable == base + PamCustomizeCompVTableRva;
        }
      }
      if (!out->Comp)
      {
        *why = "no customization component";
        return 0;
      }
      __int64 comp = out->Comp;
      out->Ghost = *(__int64 const*)(comp + CompGhostOffset);
      out->Index = *(unsigned const*)(comp + CompGhostIndexOffset);
      out->Count = *(unsigned const*)(comp + CompSetCountOffset);
      out->SpawnLook = out->Pam ? *(__int64 const*)(comp + CompSpawnLookOffset) : 0;
      if (!out->Ghost)
      {
        *why = "no ghost";
        return 0;
      }
      if (out->Count > (unsigned)MaxLookParts)
      {
        *why = "more parts than 32";
        return 0;
      }
      // (in order: a smaller unlock's way first; an explicit stack, each node pushed and taken once)
      __int64 stack[MaxLookParts + 1];
      int sp = 0, n = 0, steps = 0;
      __int64 node = *(__int64 const*)(comp + CompSetRootOffset);
      while ((node || sp) && steps++ < 4 * MaxLookParts + 8)
      {
        if (node)
        {
          if (node < 0x10000 || sp > MaxLookParts)
            return 0;
          stack[sp++] = node;
          node = *(__int64 const*)(node + NodeLeftOffset);
          continue;
        }
        node = stack[--sp];
        if (n >= MaxLookParts)
          return 0;
        out->Keys[n++] = *(__int64 const*)(node + NodeKeyOffset);
        node = *(__int64 const*)(node + NodeRightOffset);
      }
      if (node || sp || n != (int)out->Count)
        return 0;
      // (the anchor's ends: its leftmost node's unlock the first walked, its rightmost's the last)
      if (n > 0)
      {
        __int64 right = *(__int64 const*)(comp + CompSetRightmostOffset), left = *(__int64 const*)(comp + CompSetLeftmostOffset);
        if (right < 0x10000 || left < 0x10000 || *(__int64 const*)(left + NodeKeyOffset) != out->Keys[0] ||
            *(__int64 const*)(right + NodeKeyOffset) != out->Keys[n - 1])
          return 0;
      }
      out->Got = n;
      return 1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  // A look's parts (design A section 3, guard 8): 1 read (its unlocks and their Identifiers, in the data's order), 0 not
  // as the tools know it (not a PamCustomizeCharacterData, not 1..32 groups, a group that isn't a single
  // VisualUnlockAsset), -1 it faulted
  int CcdUnlocks(__int64 ccd, __int64* keys, unsigned* ids, int* n)
  {
    *n = 0;
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      if (ccd < 0x10000 || *(__int64 const*)ccd != base + PamCcdVTableRva)
        return 0;
      __int64 groups = *(__int64 const*)(ccd + CcdGroupsOffset);
      if (groups < 0x10000)
        return 0;
      unsigned count = *(unsigned const*)(groups - 4);
      if (count < 1 || count > (unsigned)MaxLookParts)
        return 0;
      for (unsigned i = 0; i < count; ++i)
      {
        __int64 group = *(__int64 const*)(groups + 8 * (__int64)i);
        if (group < 0x10000 || *(unsigned const*)(group - 4) != 1)
          return 0;
        __int64 unlock = *(__int64 const*)group;
        if (unlock < 0x10000)
          return 0;
        // (its vtable compared, the VisualUnlockAsset's checked by LookCodeKnown: nothing of the pick's is run)
        if (*(__int64 const*)unlock != base + VisualUnlockVTableRva)
          return 0;
        keys[i] = unlock;
        ids[i] = *(unsigned const*)(unlock + UnlockIdOffset);
      }
      *n = (int)count;
      return 1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      *n = 0;
      return -1;
    }
  }

  // Sorted, each once (ids kept beside their unlocks when given)
  void SortKeys(__int64* keys, unsigned* ids, int& n)
  {
    for (int i = 1; i < n; ++i)
      for (int j = i; j > 0 && (unsigned __int64)keys[j] < (unsigned __int64)keys[j - 1]; --j)
      {
        std::swap(keys[j], keys[j - 1]);
        if (ids)
          std::swap(ids[j], ids[j - 1]);
      }
    int m = 0;
    for (int i = 0; i < n; ++i)
      if (!m || keys[i] != keys[m - 1])
      {
        keys[m] = keys[i];
        if (ids)
          ids[m] = ids[i];
        ++m;
      }
    n = m;
  }

  bool SameKeys(__int64 const* a, int na, __int64 const* b, int nb)
  {
    return na == nb && !memcmp(a, b, sizeof(__int64) * (size_t)(na > 0 ? na : 0));
  }

  bool HasKey(__int64 const* keys, int n, __int64 key)
  {
    for (int i = 0; i < n; ++i)
      if (keys[i] == key)
        return true;
    return false;
  }

  // An unlock's Identifier (0 not read) and its name after its last '/' (its asset name at + 0x10 [inferred]; printable
  // ASCII only, "0x..." when it can't be read)
  unsigned UnlockId(__int64 unlock)
  {
    __try
    {
      return unlock >= 0x10000 ? *(unsigned const*)(unlock + UnlockIdOffset) : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }

  bool UnlockNameRaw(__int64 unlock, char* out, size_t size)
  {
    out[0] = 0;
    __try
    {
      char const* name = unlock >= 0x10000 ? *(char const* const*)(unlock + LookAssetNameOffset) : nullptr;
      if ((__int64)name < 0x10000)
        return false;
      size_t used = 0;
      for (size_t i = 0; i < 200 && name[i]; ++i)
      {
        char c = name[i];
        if (c < 0x20 || c > 0x7E)
          return false;
        if (c == '/')
          used = 0;
        else if (used + 1 < size)
          out[used++] = c;
      }
      out[used] = 0;
      return used > 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      out[0] = 0;
      return false;
    }
  }

  void UnlockName(__int64 unlock, char* out, size_t size)
  {
    if (!UnlockNameRaw(unlock, out, size))
      _snprintf_s(out, size, _TRUNCATE, "0x%I64X", unlock);
  }

  // "-a -b +c": the unlocks that went and came (by name); "no change" none
  void DiffText(__int64 const* before, int nb, __int64 const* after, int na, char* out, size_t size)
  {
    out[0] = 0;
    size_t used = 0;
    char name[72];
    for (int pass = 0; pass < 2; ++pass)
    {
      __int64 const* from = pass ? after : before;
      int nf = pass ? na : nb;
      for (int i = 0; i < nf; ++i)
        if (!HasKey(pass ? before : after, pass ? nb : na, from[i]))
        {
          UnlockName(from[i], name, sizeof(name));
          _snprintf_s(out + used, size - used, _TRUNCATE, "%s%c%s", used ? " " : "", pass ? '+' : '-', name);
          used = strlen(out);
        }
    }
    if (!used)
      _snprintf_s(out, size, _TRUNCATE, "no change");
  }

  // The parts' Identifiers: "0x783EECBA 0x..."
  void IdsText(__int64 const* keys, int n, char* out, size_t size)
  {
    out[0] = 0;
    size_t used = 0;
    for (int i = 0; i < n; ++i)
    {
      _snprintf_s(out + used, size - used, _TRUNCATE, "%s0x%08X", used ? " " : "", UnlockId(keys[i]));
      used = strlen(out);
    }
  }

  // A look's name ("C_Icarus_Collision"; the CCD's asset name after its last '/'), "" not read
  bool CcdName(__int64 ccd, char* out, size_t size)
  {
    out[0] = 0;
    __try
    {
      if (ccd < 0x10000 || *(__int64 const*)ccd != (__int64)g_gameHandle + PamCcdVTableRva)
        return false;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
    return UnlockNameRaw(ccd, out, size);
  }

  // His client copy's customization (design A section 3, guard 11; fix 6: its parts by the lists its build fills, for the
  // lines only: the verdict is its ids and its built bit)
  struct ClientLook
  {
    __int64 Comp;
    int Ids;               // (end - begin) / 4
    unsigned Id[MaxLookParts];
    int Built;             // + 0x7F0 bit 2
    int Meshes;            // + 0x100 and + 0x220 (-1 a list not as a list)
    int Cloth;             // + 0x340
    int Coming;            // + 0x560 and + 0x780: cloth not made yet, on-demand parts waiting for their bundle
  };

  // A list of his client copy's customization [+ list, + list + 8) of size-byte entries: its count, -1 not as a list
  // (in ReadClientLook's __try). Its bounds compared unsigned (review of FINAL 6a: a begin with its top bit set made
  // end - begin wrap negative, past both tests)
  int ClientListCount(__int64 comp, int list, int size)
  {
    unsigned __int64 begin = *(unsigned __int64 const*)(comp + list), end = *(unsigned __int64 const*)(comp + list + 8);
    if (end < begin || end - begin > 64 * (unsigned __int64)size || (end - begin) % (unsigned __int64)size)
      return -1;
    return (int)((end - begin) / (unsigned __int64)size);
  }

  // 1 read, 0 not as the tools know it, -1 it faulted
  int ReadClientLook(__int64 client, ClientLook* out)
  {
    memset(out, 0, sizeof(*out));
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      if (client < 0x10000 || *(__int64 const*)client != base + ClientCharacterVTableRva)
        return 0;
      BYTE const* components = *(BYTE const* const*)(client + CharacterComponentsOffset);
      if ((__int64)components < 0x10000)
        return 0;
      int count = (std::min)((int)components[ComponentCountOffset], MaxComponents);
      for (int i = 0; i < count && !out->Comp; ++i)
      {
        BYTE const* entry = components + ComponentEntriesOffset + (__int64)i * ComponentEntrySize;
        unsigned classId = *(WORD const*)entry;
        __int64 component = *(__int64 const*)(entry + ComponentPointerOffset);
        if (classId >= g_ClientCompFirst && classId <= g_ClientCompLast && component >= 0x10000 &&
            *(__int64 const*)component == base + ClientCustomizeCompVTableRva)
          out->Comp = component;
      }
      if (!out->Comp)
        return 0;
      // (its bounds compared unsigned, review of FINAL 6a: signed, a begin with its top bit set wrapped end - begin
      // negative, so the read answered 1 with a negative count, which step 11's copy took for a huge size)
      unsigned __int64 begin = *(unsigned __int64 const*)(out->Comp + ClientIdsBegin);
      unsigned __int64 end = *(unsigned __int64 const*)(out->Comp + ClientIdsEnd);
      if (end < begin || end - begin > 4 * 1024)
        return 0;
      out->Ids = (int)((end - begin) / 4);
      for (int i = 0; i < out->Ids && i < MaxLookParts; ++i)
        out->Id[i] = ((unsigned const*)begin)[i];
      // (the ids read before the built bit, kept so by the compiler too: the client's read clears the bit before it
      // writes new ids, so a bit seen set after the new ids is its update's, for them)
      std::atomic_signal_fence(std::memory_order_seq_cst);
      out->Built = (*(BYTE const volatile*)(out->Comp + ClientBuiltOffset) & ClientBuiltBit) ? 1 : 0;
      int in1p = ClientListCount(out->Comp, ClientIn1pList, 8), mesh = ClientListCount(out->Comp, ClientMeshList, 8);
      int queued = ClientListCount(out->Comp, ClientClothQueue, 16), loading = ClientListCount(out->Comp, ClientLoadingList, 16);
      out->Meshes = in1p < 0 || mesh < 0 ? -1 : in1p + mesh;
      out->Cloth = ClientListCount(out->Comp, ClientClothList, 16);
      out->Coming = queued < 0 || loading < 0 ? -1 : queued + loading;
      return 1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  // "its parts now: 4 meshes, 2 cloth, 0 to come" (a list not as a list: "?")
  void ClientPartsText(ClientLook const& c, char* out, size_t size)
  {
    char m[12] = "?", k[12] = "?", w[12] = "?";
    if (c.Meshes >= 0)
      _snprintf_s(m, sizeof(m), _TRUNCATE, "%d", c.Meshes);
    if (c.Cloth >= 0)
      _snprintf_s(k, sizeof(k), _TRUNCATE, "%d", c.Cloth);
    if (c.Coming >= 0)
      _snprintf_s(w, sizeof(w), _TRUNCATE, "%d", c.Coming);
    _snprintf_s(out, size, _TRUNCATE, "its parts now: %s mesh%s, %s cloth, %s to come", m, c.Meshes == 1 ? "" : "es", k, w);
  }

  // The look's parts' indexes in the game's unlock map (the low half of the id his client copy gets for each), in the
  // keys' order: true when every one was found (not 0)
  bool NetIndexes(__int64 const* keys, int n, unsigned short* out)
  {
    __try
    {
      __int64 map = *(__int64 const*)((__int64)g_gameHandle + NetUnlockMapRva);
      if (map < 0x10000)
        return false;
      __int64 anchor = map + NetUnlockAnchorOffset;
      for (int i = 0; i < n; ++i)
      {
        out[i] = 0;
        __int64 node = *(__int64 const*)(map + NetUnlockRootOffset);
        for (int depth = 0; node >= 0x10000 && node != anchor && depth < 64; ++depth)
        {
          unsigned __int64 key = *(unsigned __int64 const*)(node + NetUnlockKeyOffset);
          if ((unsigned __int64)keys[i] < key)
            node = *(__int64 const*)(node + NodeLeftOffset);
          else if ((unsigned __int64)keys[i] > key)
            node = *(__int64 const*)(node + NodeRightOffset);
          else
          {
            out[i] = *(unsigned short const*)(node + NetUnlockIndexOffset);
            break;
          }
        }
        if (!out[i])
          return false;
      }
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // Why his client copy doesn't hold the look's ids, null when it does (fresh: its ids not his at step 11). It does when
  // it has as many as the look's parts; its list was rewritten since step 11 read it (an id not his then: each catalog
  // look has 2 parts he hasn't; another count alone isn't taken, verify 6 [read in image]: the game's id removal
  // 0x1432229F0, from the message handler 0x143224D40, swaps ids with the last and pops them and clears the built bit
  // only after, so it changes the count with no new id and no rewrite); and, when the look's parts' indexes in the unlock
  // map were read at the Apply, their low halves are those indexes, each once. The rewrite is wanted with the indexes too
  // (review 6, [read in image]): an index alone doesn't name an unlock (the client's resolve 0x1432FCAA0 finds the index,
  // then compares the type; the image's map has 12 indexes under two types) and the types aren't compared here, so his
  // old ids, never rewritten, can have the look's indexes. With a new id seen, his ids were written after step 11 by the
  // client's read, which cleared the built bit before it wrote them: a bit seen set after them is its update's, for them.
  // Both lists are sorted here: his ids come in his
  // set's order, by unlock, and an unlock's index doesn't rise with it (the image's map by unlock: 66, 98, 289, 4, ...)
  // Review of FINAL 6a: no new id is wanted when step 11 found him showing the look already (LookClientShown: the Apply
  // writes the same ids again, so a rewrite can't be told by them); its ids, their indexes and the built bit still are.
  // And their indexes are also taken as the unlock map numbers the look's parts now (renumbered set), so a renumbering
  // between step 11 and the ghost write doesn't give him back [read in image: the map's build 0x143301720 (only in its
  // vtable, 0x141B36BF8) numbers them afresh only when handed another source (0x1433017B4 returns at once for the same
  // one); of the two calls through [0x1424AA1C8], 0x1432EAB70 (in 0x1432EAAC0, called from 0x1431A3D00 and 0x143345610,
  // each a step run by a switch on + 0x6C0 / + 0x6C8 [inferred: level load steps]) builds it and 0x1432EFF01 empties it]
  char const* ClientLookMiss(Spawn const& s, ClientLook const& client, int fresh, bool* renumbered)
  {
    *renumbered = false;
    if (client.Ids != s.LookCount || client.Ids > MaxLookParts)
      return "not as many as its parts";
    if (fresh <= 0 && !s.LookClientShown)
      return "none of its ids new since the Apply";
    if (s.LookClientWantCount < 0)
      return nullptr;
    if (s.LookClientWantCount != s.LookCount)
      return "its parts' indexes not as many as its parts";
    unsigned short got[MaxLookParts];
    for (int i = 0; i < client.Ids; ++i)
      got[i] = (unsigned short)(client.Id[i] & 0xFFFF);
    std::sort(got, got + client.Ids);
    if (!memcmp(got, s.LookClientWant, sizeof(unsigned short) * (size_t)client.Ids))
      return nullptr;
    unsigned short now[MaxLookParts];
    if (NetIndexes(s.LookKeys, s.LookCount, now))
    {
      std::sort(now, now + s.LookCount);
      if (!memcmp(got, now, sizeof(unsigned short) * (size_t)client.Ids))
      {
        *renumbered = true;
        return nullptr;
      }
    }
    return "their indexes not its parts' in the game's unlock map";
  }

  // Guards 3-6 (design A section 3) as read now: his player link, his spawner link, that spawner's vtable and its data's
  // Flags, its list and its last character. False if unreadable
  struct LookReach
  {
    __int64 Player, Link, Last;
    bool SpawnerLive;
    unsigned Flags;
    int Listed;
  };

  bool ReadReach(__int64 server, __int64 spawner, LookReach* out)
  {
    memset(out, 0, sizeof(*out));
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      if (server < 0x10000 || *(__int64 const*)server != base + ServerCharacterVTableRva)
        return false;
      out->Player = *(__int64 const*)(server + CharPlayerOffset);
      out->Link = *(__int64 const*)(server + CharSpawnerOffset);
      if (spawner < 0x10000 || *(__int64 const*)spawner != base + SpawnerVTableRva)
        return true;
      out->SpawnerLive = true;
      __int64 data = *(__int64 const*)(spawner + SpawnerDataOffset);
      out->Flags = data >= 0x10000 ? *(unsigned const*)(data + SpawnerDataFlagsOffset) : 0;
      // (unsigned, as ReadClientLook's bounds: a begin with its top bit set can't wrap the size)
      unsigned __int64 begin = *(unsigned __int64 const*)(spawner + SpawnerListBegin);
      unsigned __int64 end = *(unsigned __int64 const*)(spawner + SpawnerListEnd);
      if (end < begin || end - begin > 8 * 4096)
        return false;
      out->Listed = (int)((end - begin) / 8);
      out->Last = end > begin ? *(__int64 const*)(end - 8) : 0;
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // The guards 3-6 for an Apply to him: true when the look entity's Apply would reach him only as the game's would an
  // NPC's; else why (a whole sentence) written
  bool LookReaches(Spawn const& s, char* why, size_t size, LookReach* reach)
  {
    pose_spawn_catalog::GameLook const& look = pose_spawn_catalog::Looks[s.Look];
    if (!ReadReach(s.Server, s.Spawner, reach))
    {
      _snprintf_s(why, size, _TRUNCATE, "His character or his spawner couldn't be read");
      return false;
    }
    if (reach->Player)
      _snprintf_s(why, size, _TRUNCATE, "His player link isn't 0 (0x%I64X): the game's Apply would dress him as a player's",
        reach->Player);
    else if (reach->Link != s.Spawner)
      _snprintf_s(why, size, _TRUNCATE, "His spawner link isn't the spawner he was taken from (0x%I64X, not 0x%I64X)",
        reach->Link, s.Spawner);
    else if (!reach->SpawnerLive)
      _snprintf_s(why, size, _TRUNCATE, "His spawner 0x%I64X isn't one as the tools know them now", s.Spawner);
    else if (reach->Flags != look.SpawnerFlags)
      _snprintf_s(why, size, _TRUNCATE, "He isn't from the spawner %s links to (its Flags %u, not %u)", look.Entity,
        reach->Flags, look.SpawnerFlags);
    else if (reach->Last != s.Server)
      _snprintf_s(why, size, _TRUNCATE, "His spawner's last character isn't him (%d in its list): the Apply would dress %s",
        reach->Listed, reach->Last ? "another" : "nobody");
    else
      return true;
    return false;
  }

  // Icarus's give-back (R2): applyCustomization handed a copy of the look his spawn gave him, its ClearVisualState set,
  // its health override none; his player link read again (0). False: not called (or it faulted)
  bool CallApplyCopy(__int64 server, __int64 ccd)
  {
    alignas(16) BYTE copy[CcdSize];
    alignas(16) BYTE args[ApplyArgsSize];
    memset(args, 0, sizeof(args));
    __int64 base = (__int64)g_gameHandle;
    __try
    {
      if (!g_Apply || server < 0x10000 || *(__int64 const*)server != base + ServerCharacterVTableRva ||
          *(__int64 const*)(server + CharPlayerOffset) != 0 || ccd < 0x10000 || *(__int64 const*)ccd != base + PamCcdVTableRva)
        return false;
      memcpy(copy, (void const*)ccd, sizeof(copy));
      copy[CcdClearOffset] = 1;                  // (his injected parts cleared first: the data's is 0)
      if (*(float const*)(copy + CcdHealthOffset) > 0.f)
        *(float*)(copy + CcdHealthOffset) = -1.f;
      *(__int64*)(args + 0x00) = server;         // his character
      *(__int64*)(args + 0x08) = 0;              // his player (none)
      *(__int64*)(args + 0x10) = (__int64)copy;  // the look (the game's own group arrays and unlocks behind it)
      args[0x18] = 0;                            // the parts not skipped
      g_Apply(server, (__int64)args);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // Under g_LookMutex: how many characters the two lists hold, for the destructors' lock-free test
  void LookWatchedNow()
  {
    g_LookWatched.store((int)(g_LookLeftOn.size() + g_LookPending.size()), std::memory_order_release);
  }

  // The characters a take left in its look (the server's thread's; under g_LookMutex): noted, forgotten (a give-back
  // waiting for him too: this take's give-back is his now), asked
  void NoteLookLeftOn(Spawn const& s)
  {
    std::lock_guard<std::mutex> lock(g_LookMutex);
    for (LookLeftOn& l : g_LookLeftOn)
      if (l.Server == s.Server)
      {
        l.Look = s.Look;
        l.Take = s.Id;
        return;
      }
    if (g_LookLeftOn.size() >= 8)
      g_LookLeftOn.erase(g_LookLeftOn.begin());
    g_LookLeftOn.push_back({ s.Server, s.Look, s.Id });
    LookWatchedNow();
  }

  void ForgetLookLeftOn(__int64 server)
  {
    std::lock_guard<std::mutex> lock(g_LookMutex);
    g_LookLeftOn.erase(std::remove_if(g_LookLeftOn.begin(), g_LookLeftOn.end(), [server](LookLeftOn const& l) {
      return l.Server == server; }), g_LookLeftOn.end());
    g_LookPending.erase(std::remove_if(g_LookPending.begin(), g_LookPending.end(), [server](LookPending const& p) {
      return p.Server == server; }), g_LookPending.end());
    LookWatchedNow();
  }

  // The former take that left him in that look (0 none): one whose give-back waits for the missions (waiting: set; it
  // stays on the list till this take takes it over, ForgetLookLeftOn), else one that left it on
  int LookLeftOnBy(__int64 server, int look, bool* waiting = nullptr)
  {
    if (waiting)
      *waiting = false;
    std::lock_guard<std::mutex> lock(g_LookMutex);
    for (LookPending const& p : g_LookPending)
      if (p.Server == server && p.Look == look && !p.Gone)
      {
        if (waiting)
          *waiting = true;
        return p.Take;
      }
    for (LookLeftOn const& l : g_LookLeftOn)
      if (l.Server == server && l.Look == look)
        return l.Take;
    return 0;
  }

  // Not dressed (nothing changed): left to the game, not moved
  void LookRefused(Spawn& s, char const* format, ...)
  {
    char text[220];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
    va_end(args);
    util::hooks::RemoveStandIn(s.StandIn);
    Fail(s, false, "%s: not dressed; left to the game (it wasn't moved)", text);
  }

  // Right before an Apply is sent (design A's skeptic: StoryStillClear's read can be a second old): the missions read
  // now. True clear; false: the take ended for them (StoryStillClear's own way) or, not readable now, refused
  bool LookMissionsClear(Spawn& s, ULONGLONG now)
  {
    if (!s.Story)
    {
      LookRefused(s, "It isn't a story place's take");
      return false;
    }
    s.ClearAt = 0;
    if (!StoryStillClear(s, now))
      return false;
    if (s.ClearRead < 0)
    {
      LookRefused(s, "Whether a mission or its world is in isn't readable now");
      return false;
    }
    return true;
  }

  // His parts as read now, sorted (for the texts and the checks): 1 read, else ReadLook's
  int ReadLookSorted(__int64 server, LookRead* r, char const** why)
  {
    int got = ReadLook(server, r, why);
    if (got == 1)
      SortKeys(r->Keys, nullptr, r->Got);
    return got;
  }

  // His own look's parts, sorted (design A section 3, guard 10's reads): Birdman's by his give-back entity's look (live,
  // and only one), Icarus's the look his spawn gave him (+ 0x5D0, the Pam component's only, named as the catalog's
  // give-back look). 1 with BackParts of them; -1 the give-back entity isn't there (why); 0 not known (why)
  int OwnLookParts(Spawn const& s, LookRead const& before, __int64* back, int* nBack, char* why, size_t whySize)
  {
    pose_spawn_catalog::GameLook const& look = pose_spawn_catalog::Looks[s.Look];
    unsigned ids[MaxLookParts];
    int got = 0;
    *nBack = 0;
    if (look.BackFlags)
    {
      int live = 0;
      __int64 giveBack = FindLookEntity(s.Look, true, &live);
      if (!giveBack || live != 1)
      {
        _snprintf_s(why, whySize, _TRUNCATE, "%s's look entity isn't there now (%d live)", look.BackCcd, live);
        return -1;
      }
      got = CcdUnlocks(LookEntityCcd(giveBack), back, ids, nBack);
    }
    else
    {
      char name[96] = "";
      if (!before.Pam || !before.SpawnLook || !CcdName(before.SpawnLook, name, sizeof(name)) || _stricmp(name, look.BackCcd))
      {
        _snprintf_s(why, whySize, _TRUNCATE, "the look his spawn gave him isn't read as %s", look.BackCcd);
        return 0;
      }
      got = CcdUnlocks(before.SpawnLook, back, ids, nBack);
    }
    if (got == 1)
      SortKeys(back, ids, *nBack);
    if (got != 1 || *nBack != look.BackParts)
    {
      _snprintf_s(why, whySize, _TRUNCATE, "%s isn't as the tools know it", look.BackCcd);
      return 0;
    }
    return 1;
  }

  // Found, not moved yet, the client verdict given: the look sent (design A sections 3, 4). True when he can be put in
  // place now (he wears it already, or the client copy isn't known); false: waiting (Look_Dressing) or ended
  bool DressLook(Spawn& s, ULONGLONG now)
  {
    pose_spawn_catalog::GameLook const& look = pose_spawn_catalog::Looks[s.Look];
    // 2. the look's entity live, and only one
    int live = 0;
    __int64 entity = FindLookEntity(s.Look, false, &live);
    if (!entity)
    {
      LookRefused(s, "%s's look entity (%s) isn't there now (his place's logic isn't in?)", look.Ccd, look.Entity);
      return false;
    }
    if (live > 1)
    {
      LookRefused(s, "%d look entities of %s are there: which one reaches him isn't known", live, look.Ccd);
      return false;
    }
    // 3-6. it reaches him only
    char why[220];
    LookReach reach;
    if (!LookReaches(s, why, sizeof(why), &reach))
    {
      LookRefused(s, "%s", why);
      return false;
    }
    // 7. his customization
    LookRead before;
    char const* bad = "";
    int got = ReadLookSorted(s.Server, &before, &bad);
    if (got <= 0)
    {
      LookRefused(s, "His customization isn't as the tools know it (%s)", bad);
      return false;
    }
    // 8. the look's parts
    __int64 keys[MaxLookParts];
    unsigned ids[MaxLookParts];
    int n = 0;
    int parts = CcdUnlocks(LookEntityCcd(entity), keys, ids, &n);
    if (parts <= 0 || n != look.Parts)
    {
      if (parts <= 0)
        LookRefused(s, "%s isn't as the tools know it (%s)", look.Ccd, parts < 0 ? "not read" : "a part that isn't single");
      else
        LookRefused(s, "%s isn't as the tools know it (%d parts, not %d)", look.Ccd, n, look.Parts);
      return false;
    }
    SortKeys(keys, ids, n);
    memcpy(s.LookKeys, keys, sizeof(__int64) * (size_t)n);
    s.LookCount = n;
    // 9. he wears it already. Left on by a former take (its give-back not done, or waiting for the missions): his own
    // look put back at this take's give-back when it's known now, as that take would have (review A; the waiting one is
    // this take's then)
    if (SameKeys(before.Keys, before.Got, keys, n))
    {
      s.LookState = pose_spawn::Look_Worn;
      s.LookByTools = false;
      bool waiting = false;
      int by = LookLeftOnBy(s.Server, s.Look, &waiting);
      char whose[64];
      if (by)
        _snprintf_s(whose, sizeof(whose), _TRUNCATE, "left on by a former take, #%d, as far as the tools know", by);
      else
        strcpy_s(whose, "he wore it when he was taken");
      char backText[220] = "";
      if (by)
      {
        __int64 own[MaxLookParts];
        int nOwn = 0;
        char ownWhy[160] = "";
        if (OwnLookParts(s, before, own, &nOwn, ownWhy, sizeof(ownWhy)) == 1)
        {
          memcpy(s.LookBefore, own, sizeof(__int64) * (size_t)nOwn);
          s.LookBeforeCount = nOwn;
          s.LookByTools = true;
          ForgetLookLeftOn(s.Server);   // (a give-back waiting for him too: dropped, this take's is his now)
          char tail[100] = "";
          if (waiting)
            _snprintf_s(tail, sizeof(tail), _TRUNCATE, " (take #%d's give-back waited for the missions: it's this take's now)",
              by);
          _snprintf_s(backText, sizeof(backText), _TRUNCATE, "; his own look (%s, %d parts) goes back at this take's "
            "give-back where it can%s", look.BackCcd, nOwn, tail);
        }
        else
          _snprintf_s(backText, sizeof(backText), _TRUNCATE, "; his own look isn't put back by this take (%s)", ownWhy);
      }
      util::log::Write("Pose: take #%d (%s): he wears %s already (his %d parts are its %d; %s): nothing sent%s", s.Id,
        ShortName(s.Template), look.Ccd, before.Got, n, whose, backText);
      Say(s, "He wears %s already (%s): being put in place...", look.Ccd, by ? "left on by a former take" :
        "he wore it when he was taken");
      return true;
    }
    // 10. else his own look, exactly (so his give-back is exact)
    __int64 back[MaxLookParts];
    int nBack = 0;
    char spawnLook[96] = "none";
    if (!before.Pam)
      strcpy_s(spawnLook, "not read (not the Pam component)");
    else if (before.SpawnLook && !CcdName(before.SpawnLook, spawnLook, sizeof(spawnLook)))
      strcpy_s(spawnLook, "not read");
    char backWhy[160] = "";
    int backGot = OwnLookParts(s, before, back, &nBack, backWhy, sizeof(backWhy));
    if (backGot < 0)
    {
      LookRefused(s, "%s: his own look couldn't be put back", backWhy);
      return false;
    }
    if (backGot != 1 || !SameKeys(before.Keys, before.Got, back, nBack))
    {
      LookRefused(s, "He wears a look the tools don't know (%d parts: neither %s's nor %s's)", before.Got, look.Ccd,
        look.BackCcd);
      return false;
    }
    memcpy(s.LookBefore, before.Keys, sizeof(__int64) * (size_t)before.Got);
    s.LookBeforeCount = before.Got;
    // 11. his client copy's ids now (the rebuild told by them), and the ids it should get: the look's parts' indexes in
    // the game's unlock map (fix 6). Review of FINAL 6a: its ids copied only when 0 to 32 were read (ReadClientLook's
    // bounds are unsigned now, so never fewer); more than 32 said so, not "not read". A copy that shows the look already
    // (its ids' indexes the look's parts' and not his own look's: it lags his server, after a former take's give-back or
    // [inferred] his habitat's switch from C_Birdman_Sat back to C_Birdman) gets the same ids again from the Apply, so no
    // new id can come: LookClientShown, and its ids, their indexes and its built bit are wanted, not a new id. Where his
    // own look's indexes are the look's too (L40: an index under two types), a new id is still wanted
    s.LookClientCount = -1;
    s.LookClientWantCount = -1;
    s.LookClientShown = false;
    s.LookClientBuiltAtApply = false;
    if (NetIndexes(keys, n, s.LookClientWant))
    {
      std::sort(s.LookClientWant, s.LookClientWant + n);
      s.LookClientWantCount = n;
    }
    ClientLook client;
    char clientText[320] = "not known";
    char const* notWaited = s.Client ? "not read" : "not known";
    if (s.Client)
    {
      int clientRead = ReadClientLook(s.Client, &client);
      if (clientRead == 1 && client.Ids >= 0 && client.Ids <= MaxLookParts)
      {
        memcpy(s.LookClientIds, client.Id, sizeof(unsigned) * (size_t)client.Ids);
        s.LookClientCount = client.Ids;
        // (it shows the look already: its ids' indexes the look's parts', and not all among his own look's indexes, which
        // the game's id removal can leave at the look's count; his own unreadable: a new id still wanted at equal counts)
        unsigned short shown[MaxLookParts], ownIndexes[MaxLookParts];
        if (s.LookClientWantCount == n && client.Ids == n)
        {
          for (int i = 0; i < n; ++i)
            shown[i] = (unsigned short)(client.Id[i] & 0xFFFF);
          std::sort(shown, shown + n);
          bool asLook = !memcmp(shown, s.LookClientWant, sizeof(unsigned short) * (size_t)n);
          bool notOwn = true;
          if (asLook && before.Got >= n && before.Got <= MaxLookParts)
          {
            if (NetIndexes(before.Keys, before.Got, ownIndexes))
            {
              std::sort(ownIndexes, ownIndexes + before.Got);
              notOwn = !std::includes(ownIndexes, ownIndexes + before.Got, shown, shown + n);
            }
            else
              notOwn = before.Got != n;
          }
          s.LookClientShown = asLook && notOwn;
          s.LookClientBuiltAtApply = s.LookClientShown && client.Built != 0;
        }
        char partsNow[64];
        ClientPartsText(client, partsNow, sizeof(partsNow));
        _snprintf_s(clientText, sizeof(clientText), _TRUNCATE, "0x%I64X: %d ids, built %d (%s); the look's parts' indexes in "
          "the game's unlock map %s%s", s.Client, client.Ids, client.Built, partsNow, s.LookClientWantCount < 0 ? "not read, "
          "or a part not found in it (its ids told by their count and a new id)" : "read", s.LookClientShown ? "; it shows "
          "the look already (its ids' indexes the look's parts', not his own look's): its ids and built bit wanted, no new id"
          : "");
      }
      else if (clientRead == 1 && client.Ids > MaxLookParts)
      {
        _snprintf_s(clientText, sizeof(clientText), _TRUNCATE, "0x%I64X: %d ids, more than the %d the tools read", s.Client,
          client.Ids, MaxLookParts);
        notWaited = "has more ids than the tools read";
      }
      else
        _snprintf_s(clientText, sizeof(clientText), _TRUNCATE, "0x%I64X: its customization not read", s.Client);
    }
    char partsText[400];
    IdsText(before.Keys, before.Got, partsText, sizeof(partsText));
    util::log::Write("Pose: take #%d (%s): dressing him in %s by %s 0x%I64X: his spawner 0x%I64X (Flags %u) lists %d character%s, "
      "the last him; his player link 0; his customization 0x%I64X (ghost 0x%I64X, index %u): %d parts (%s), as %s; his spawn's "
      "look %s; his client copy %s", s.Id, ShortName(s.Template), look.Ccd, look.Entity, entity, s.Spawner, reach.Flags,
      reach.Listed, reach.Listed == 1 ? "" : "s", before.Comp, before.Ghost, before.Index, before.Got, partsText, look.BackCcd,
      spawnLook, clientText);
    // 12. the missions read now, then the game's Apply
    if (!LookMissionsClear(s, now))
      return false;
    bool sent = faith_outfit::SendApplyTo(entity);
    LookRead after;
    got = ReadLookSorted(s.Server, &after, &bad);
    bool changed = got != 1 || !SameKeys(after.Keys, after.Got, before.Keys, before.Got);
    bool exact = got == 1 && SameKeys(after.Keys, after.Got, keys, n);
    char diff[400] = "not read";
    if (got == 1)
      DiffText(before.Keys, before.Got, after.Keys, after.Got, diff, sizeof(diff));
    util::log::Write("Pose: take #%d (%s): Apply %s %s (server update thread %u): his parts %d -> %d (%s), %s; ghost 0x%I64X "
      "(index %u; the game's set update marks it with mask 1)", s.Id, ShortName(s.Template), sent ? "sent to" :
      "NOT sent (or it faulted) to", look.Entity, GetCurrentThreadId(), before.Got, got == 1 ? after.Got : -1, diff,
      exact ? "exactly its parts" : "NOT its parts", before.Ghost, before.Index);
    if (!changed)
    {
      if (sent)
        LookRefused(s, "The game's Apply didn't dress him (his parts %d, as before)", before.Got);
      else
        LookRefused(s, "The game's Apply couldn't be sent to %s (see CT.log)", look.Entity);
      return false;
    }
    s.LookByTools = true;
    s.LookSentAt = now;
    if (!exact)
    {
      s.LookState = pose_spawn::Look_Dressing;
      FailPlaced(s, "The game's Apply gave him %d parts, not %s's %d", got == 1 ? after.Got : -1, look.Ccd, n);
      return false;
    }
    s.LookState = pose_spawn::Look_Dressing;
    ForgetLookLeftOn(s.Server);
    if (!s.Client || s.LookClientCount < 0)
    {
      // (his client copy not known, not read, or with more ids than the tools read: not waited for)
      s.LookState = pose_spawn::Look_On;
      util::log::Write("Pose: take #%d (%s): his client copy %s: its rebuild isn't waited for", s.Id, ShortName(s.Template),
        notWaited);
      Say(s, "Dressed in %s: being put in place...", look.Ccd);
      return true;
    }
    Say(s, "Dressed in %s by %s: his client copy rebuilding his parts (0.0 s)...", look.Ccd, look.Entity);
    return false;
  }

  // Dressed, not moved yet: his client copy's rebuild (design A section 4; fix 6, 2026-12-01: judged by its ids and its
  // built bit, as the client's own update decides it [read in image]: the built bit is cleared when new ids come and set
  // only once every one of them resolved and their parts' builds were started. The parts' lists aren't the verdict: before
  // fix 6 it wanted 1 or more in + 0x100, the RenderIn1p list, which read 0 for Birdman and Icarus (CT.log 12-01; their
  // unlocks' RenderIn1p not read): 12-01 03:11 his 5 ids came,
  // built, and he was given back. Review 6: the ids rewritten since the Apply wanted too (ClientLookMiss); the lines say
  // what was compared: their count, their change, their indexes (not their types)). Review of FINAL 6a: no new id wanted
  // when it showed the look already at the Apply; the indexes also as the map numbers them now; the lines give the time
  // measured, not the limit; with more than 32 ids, only the first 32 read and said so; the give-back's own end text says
  // whether his own look went back (it can be kept: LookBackOff, LookLeft). True when he can be put in place now
  bool WaitLookClient(Spawn& s, ULONGLONG now)
  {
    pose_spawn_catalog::GameLook const& look = pose_spawn_catalog::Looks[s.Look];
    ClientLook client;
    int read = ReadClientLook(s.Client, &client);
    int fresh = 0;
    if (read == 1)
      for (int i = 0; i < client.Ids && i < MaxLookParts; ++i)
      {
        bool before = false;
        for (int j = 0; j < s.LookClientCount && !before; ++j)
          before = s.LookClientIds[j] == client.Id[i];
        fresh += !before;
      }
    bool renumbered = false;
    char const* miss = read == 1 ? ClientLookMiss(s, client, fresh, &renumbered) : "not read";
    bool has = read == 1 && !miss;
    bool indexes = s.LookClientWantCount >= 0;
    double seconds = (now - s.LookSentAt) / 1000.0;
    char partsNow[64] = "";
    // (how many of its ids are new: of the first 32 when it has more, as no more are read; and whether it showed the
    // look at the Apply already, when no new id is wanted)
    char freshText[64] = "";
    if (read == 1 && client.Ids > MaxLookParts)
      _snprintf_s(freshText, sizeof(freshText), _TRUNCATE, "%d of the first %d new", fresh, MaxLookParts);
    else if (read == 1)
      _snprintf_s(freshText, sizeof(freshText), _TRUNCATE, "%d of them new", fresh);
    char const* shownText = s.LookClientShown ? "; it showed the look at the Apply already" : "";
    // (what his ids are known to be: with the look's parts' indexes read at the Apply, their low halves those (or those
    // the map gives them now); else only as many)
    char idsText[300] = "";
    if (read == 1 && indexes)
      _snprintf_s(idsText, sizeof(idsText), _TRUNCATE, "%d ids (%d at the Apply, %s%s; their indexes %s's parts' in the game's "
        "unlock map%s, their types not compared)", client.Ids, s.LookClientCount, freshText, shownText, look.Ccd, renumbered ?
        " as it numbers them now (renumbered since the Apply)" : "");
    else if (read == 1)
      _snprintf_s(idsText, sizeof(idsText), _TRUNCATE, "%d ids (%d at the Apply, %s; as many as %s's parts; the game's unlock "
        "map wasn't read at the Apply, or a part wasn't found in it: whose they are isn't known)", client.Ids,
        s.LookClientCount, freshText, look.Ccd);
    if (read == 1)
      ClientPartsText(client, partsNow, sizeof(partsNow));
    if (has && client.Built)
    {
      s.LookState = pose_spawn::Look_On;
      char builtText[160];
      if (s.LookClientShown && fresh == 0 && s.LookClientBuiltAtApply)
        _snprintf_s(builtText, sizeof(builtText), _TRUNCATE, "(as at the Apply; the Apply's own rewrite not waited for, "
          "read %.1f s after it)", seconds);
      else if (s.LookClientShown && fresh == 0)
        _snprintf_s(builtText, sizeof(builtText), _TRUNCATE, "%.1f s after the Apply (its ids as at the Apply)", seconds);
      else
        _snprintf_s(builtText, sizeof(builtText), _TRUNCATE, "%.1f s after the Apply: every id resolved, their parts' builds "
          "started", seconds);
      util::log::Write("Pose: take #%d (%s): his client copy 0x%I64X has %s and its built bit set %s (%s)", s.Id,
        ShortName(s.Template), s.Client, idsText, builtText, partsNow);
      Say(s, "Dressed in %s: being put in place...", look.Ccd);
      return true;
    }
    if (now - s.LookSentAt < LookClientMs)
    {
      Say(s, "Dressed in %s by %s: his client copy rebuilding his parts (%.1f s)...", look.Ccd, look.Entity, seconds);
      return false;
    }
    if (has)
    {
      // (the ids came, the built bit never set: an id the client can't resolve, it retries for good and shows nothing
      // [read in image])
      util::log::Warning("Pose: take #%d (%s): his client copy 0x%I64X has %s but its built bit isn't set %.1f s after the "
        "Apply (%s)", s.Id, ShortName(s.Template), s.Client, idsText, seconds, partsNow);
      FailPlaced(s, "His client copy got %d ids, %s %s's parts%s, but didn't build them within %.0f s (an id it can't "
        "resolve?)", client.Ids, indexes ? "their indexes" : "as many as", look.Ccd, indexes ? "'" : "", LookClientMs / 1000.0);
      return false;
    }
    if (read == 1)
    {
      // (the look's ids never came: the client shows him as before; the server's look isn't what's seen)
      util::log::Warning("Pose: take #%d (%s): his client copy 0x%I64X hasn't got %s's ids %.1f s after the Apply (%s): %d ids "
        "(%d at the Apply, %s%s; the look has %d parts, their indexes in the game's unlock map %s), built %d (%s)", s.Id,
        ShortName(s.Template), s.Client, look.Ccd, seconds, miss, client.Ids, s.LookClientCount, freshText, shownText,
        s.LookCount, indexes ? "read" : "not read, or a part not found in it", client.Built, partsNow);
      FailPlaced(s, "His client copy didn't get %s's ids within %.0f s (it has %d, %s; the look has %d)", look.Ccd,
        LookClientMs / 1000.0, client.Ids, freshText, s.LookCount);
      return false;
    }
    // (not readable now: whether it got them isn't known; the server has the look: gone on with)
    util::log::Warning("Pose: take #%d (%s): his client copy 0x%I64X: its customization not read %.1f s after the Apply: put in "
      "place all the same (the server has the look)", s.Id, ShortName(s.Template), s.Client, seconds);
    s.LookState = pose_spawn::Look_On;
    Say(s, "Dressed in %s: being put in place...", look.Ccd);
    return true;
  }

  // StepFound's part for a look kind: true when he can be put in place
  bool StepLook(Spawn& s, ULONGLONG now)
  {
    if (s.LookState == pose_spawn::Look_On || s.LookState == pose_spawn::Look_Worn)
      return true;
    if (s.LookState == pose_spawn::Look_Dressing)
      return WaitLookClient(s, now);
    return DressLook(s, now);
  }

  // His own look not put back: he keeps the look until his place loads him again
  void LookLeft(Spawn& s, char const* why)
  {
    pose_spawn_catalog::GameLook const& look = pose_spawn_catalog::Looks[s.Look];
    s.LookState = pose_spawn::Look_Left;
    _snprintf_s(s.LookBackText, sizeof(s.LookBackText), _TRUNCATE, "; he keeps %s (see CT.log)", look.Ccd);
    util::log::Warning("Pose: take #%d (%s): his own look not put back (%s): he keeps %s until his place loads him again",
      s.Id, ShortName(s.Template), why, look.Ccd);
    NoteLookLeftOn(s);
  }

  // How his own look goes back, for the lines: Birdman's by his give-back entity, Icarus's by the copy
  void LookBackWay(Spawn const& s, char* out, size_t size)
  {
    pose_spawn_catalog::GameLook const& look = pose_spawn_catalog::Looks[s.Look];
    if (look.BackFlags)
      _snprintf_s(out, size, _TRUNCATE, "%s's give-back (%s)", LookLabel(s.Look), look.BackCcd);
    else
      _snprintf_s(out, size, _TRUNCATE, "a cleared copy of his spawn's %s through applyCustomization", look.BackCcd);
  }

  // Icarus's way off or not as known: why (a phrase), else nullptr
  char const* LookBackOff(Spawn const& s)
  {
    if (pose_spawn_catalog::Looks[s.Look].BackFlags)
      return nullptr;
    if (!g_LookBackOn.load())
      return "[Pose] LookBackByCopy is off in config.ini";
    if (!g_LookBackCode)
      return "putting it back by a copy isn't available: the game's code isn't as the tools know it (see CT.log's start)";
    return nullptr;
  }

  // His own look not put back now, for the missions (a mission runs, starts or stops, or its world is in, or that can't
  // be read: the skeptic's rule, no Apply then): put back once the missions allow it (StepLookPending: read every
  // LookPendingEveryMs while he lives, no take holds him and no loading screen is up; his destructor drops it,
  // CharacterDestroyed). He keeps it (LookLeft) when that can't be: Icarus's way off, or the characters' destructors not
  // hooked (a new character at his address couldn't be told from him). Review A
  void LookWait(Spawn& s, ULONGLONG now, char const* why)
  {
    if (char const* off = LookBackOff(s))
    {
      LookLeft(s, off);
      return;
    }
    if (!util::hooks::CharacterDtorsHooked() || s.Group < 0 || s.Group >= pose_spawn_catalog::GroupCount)
    {
      char text[400];
      _snprintf_s(text, sizeof(text), _TRUNCATE, "%s; the characters' destructors aren't hooked, so it isn't put back later",
        why);
      LookLeft(s, text);
      return;
    }
    LookPending p{};
    p.Server = s.Server;
    p.Spawner = s.Spawner;
    p.Look = s.Look;
    p.Take = s.Id;
    p.Group = s.Group;
    strncpy_s(p.Template, s.Template, _TRUNCATE);
    memcpy(p.Keys, s.LookKeys, sizeof(p.Keys));
    p.KeyCount = s.LookCount;
    memcpy(p.Before, s.LookBefore, sizeof(p.Before));
    p.BeforeCount = s.LookBeforeCount;
    p.Since = now;
    p.NextAt = now + LookPendingEveryMs;
    LookPending dropped{};
    {
      std::lock_guard<std::mutex> lock(g_LookMutex);
      g_LookPending.erase(std::remove_if(g_LookPending.begin(), g_LookPending.end(), [&p](LookPending const& q) {
        return q.Server == p.Server; }), g_LookPending.end());
      if (g_LookPending.size() >= MaxLookPending)
      {
        dropped = g_LookPending.front();
        g_LookPending.erase(g_LookPending.begin());
      }
      g_LookPending.push_back(p);
      LookWatchedNow();
    }
    if (dropped.Take)
      util::log::Warning("Pose: take #%d (%s): his own look's give-back dropped: more than %d wait for the missions (he keeps "
        "%s until his place loads him again)", dropped.Take, ShortName(dropped.Template), (int)MaxLookPending,
        pose_spawn_catalog::Looks[dropped.Look].Ccd);
    s.LookState = pose_spawn::Look_Waiting;
    strcpy_s(s.LookBackText, "; his own look is put back once the missions allow it (see CT.log)");
    char way[160];
    LookBackWay(s, way, sizeof(way));
    util::log::Write("Pose: take #%d (%s): his own look not put back now (%s): it's put back by %s once the missions allow it "
      "(read every %.0f s while he lives, no take holds him and no loading screen is up)", s.Id, ShortName(s.Template), why,
      way, LookPendingEveryMs / 1000.0);
  }

  // His own look put back (design A section 5): guards 3-6 and his customization read as before the dressing, then
  // Birdman's give-back entity sent the game's Apply, or Icarus's copy handed to applyCustomization; his parts read
  // again. when: a waiting give-back's (StepLookPending: "after the missions, N s after his give-back"; nullptr at his
  // give-back), which also has him still wear exactly the tools' look (else nothing is sent: the game dressed him since)
  void SendLookBack(Spawn& s, char const* when)
  {
    pose_spawn_catalog::GameLook const& look = pose_spawn_catalog::Looks[s.Look];
    char whenText[120] = "";
    if (when)
      _snprintf_s(whenText, sizeof(whenText), _TRUNCATE, " (%s)", when);
    char reachWhy[220];
    LookReach reach;
    if (!LookReaches(s, reachWhy, sizeof(reachWhy), &reach))
    {
      LookLeft(s, reachWhy);
      return;
    }
    LookRead before;
    char const* bad = "";
    if (ReadLookSorted(s.Server, &before, &bad) != 1)
    {
      char text[96];
      _snprintf_s(text, sizeof(text), _TRUNCATE, "his customization isn't as the tools know it (%s)", bad);
      LookLeft(s, text);
      return;
    }
    if (when && !SameKeys(before.Keys, before.Got, s.LookKeys, s.LookCount))
    {
      s.LookState = pose_spawn::Look_None;
      ForgetLookLeftOn(s.Server);
      util::log::Write("Pose: take #%d (%s): his own look not put back%s: he doesn't wear %s now (%d parts): nothing sent (the "
        "game dressed him since?)", s.Id, ShortName(s.Template), whenText, look.Ccd, before.Got);
      return;
    }
    char by[160];
    bool sent = false;
    if (look.BackFlags)
    {
      int live = 0;
      __int64 giveBack = FindLookEntity(s.Look, true, &live);
      if (!giveBack || live != 1)
      {
        char text[120];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%s's look entity isn't there now (%d live)", look.BackCcd, live);
        LookLeft(s, text);
        return;
      }
      _snprintf_s(by, sizeof(by), _TRUNCATE, "%s's give-back 0x%I64X (%s)", LookLabel(s.Look), giveBack, look.BackCcd);
      sent = faith_outfit::SendApplyTo(giveBack);
    }
    else
    {
      if (char const* off = LookBackOff(s))
      {
        LookLeft(s, off);
        return;
      }
      // (the look his spawn gave him, the same parts he wore before the take)
      char name[96] = "";
      __int64 keys[MaxLookParts];
      unsigned ids[MaxLookParts];
      int n = 0;
      if (!before.Pam || !before.SpawnLook || !CcdName(before.SpawnLook, name, sizeof(name)) || _stricmp(name, look.BackCcd) ||
          CcdUnlocks(before.SpawnLook, keys, ids, &n) != 1)
      {
        LookLeft(s, "the look his spawn gave him isn't as the tools know it");
        return;
      }
      SortKeys(keys, ids, n);
      if (!SameKeys(keys, n, s.LookBefore, s.LookBeforeCount))
      {
        LookLeft(s, "the look his spawn gave him isn't the one he wore before the take");
        return;
      }
      _snprintf_s(by, sizeof(by), _TRUNCATE, "a cleared copy of his spawn's %s through applyCustomization", look.BackCcd);
      sent = CallApplyCopy(s.Server, before.SpawnLook);
    }
    LookRead after;
    int got = ReadLookSorted(s.Server, &after, &bad);
    bool asBefore = got == 1 && SameKeys(after.Keys, after.Got, s.LookBefore, s.LookBeforeCount);
    char diff[400] = "not read";
    if (got == 1)
      DiffText(before.Keys, before.Got, after.Keys, after.Got, diff, sizeof(diff));
    util::log::Write("Pose: take #%d (%s): his own look put back by %s%s%s: his parts %d -> %d (%s), %s", s.Id,
      ShortName(s.Template), by, sent ? "" : " (NOT called, or it faulted)", whenText, before.Got, got == 1 ? after.Got : -1,
      diff, asBefore ? "as before the take" : "NOT as before the take");
    if (asBefore)
    {
      s.LookState = pose_spawn::Look_Back;
      strcpy_s(s.LookBackText, "; his own look put back");
      ForgetLookLeftOn(s.Server);
      return;
    }
    s.LookState = pose_spawn::Look_Left;
    strcpy_s(s.LookBackText, "; his look isn't as before the take (see CT.log)");
    NoteLookLeftOn(s);
  }

  // Being given back, dressed by the tools: his own look put back first (design A section 5), once; LookBackDone after.
  // The missions read now, as before the dressing (no Apply while a mission runs, is being started or stopped, or that
  // can't be read): while they aren't clear, the take ends with their why (as StoryStillClear ends it) and his own look
  // waits for them (LookWait, review A)
  void LookBack(Spawn& s, ULONGLONG now)
  {
    s.LookBackDone = true;
    char why[300] = "";
    int clear = -1;
    if (s.Story && s.Group >= 0 && s.Group < pose_spawn_catalog::GroupCount)
    {
      pose_spawn_catalog::SetGroup const& group = pose_spawn_catalog::Groups[s.Group];
      clear = story_reads::StoryPlaceClear(group.Missions, group.MissionCount, why, sizeof(why));
      s.ClearAt = now;
    }
    if (clear <= 0)
    {
      if (clear == 0)
      {
        strncpy_s(s.MissionGiveBack, why, _TRUNCATE);
        if (!s.FailAfter)
        {
          s.FailAfter = true;
          strncpy_s(s.FailText, why, _TRUNCATE);
        }
      }
      LookWait(s, now, clear == 0 ? why : "whether a mission or its world is in isn't readable now");
      return;
    }
    SendLookBack(s, nullptr);
  }

  // The give-backs waiting for the missions (LookWait), on the server's thread each update: the gone ones dropped (said);
  // each due one, while no take holds him and no loading screen is up, sent once his place's missions read clear
  // (SendLookBack, which also wants him still in exactly the tools' look); read again a second later else
  void StepLookPending(ULONGLONG now)
  {
    std::vector<LookPending> due, gone;
    {
      std::lock_guard<std::mutex> lock(g_LookMutex);
      for (auto it = g_LookPending.begin(); it != g_LookPending.end();)
      {
        if (it->Gone)
        {
          gone.push_back(*it);
          it = g_LookPending.erase(it);
          continue;
        }
        if (now >= it->NextAt)
        {
          it->NextAt = now + LookPendingEveryMs;
          due.push_back(*it);
        }
        ++it;
      }
      LookWatchedNow();
    }
    for (LookPending const& p : gone)
      util::log::Write("Pose: take #%d (%s): his own look's give-back dropped: the game destroyed him %.0f s after his "
        "give-back (nothing sent)", p.Take, ShortName(p.Template), (now - p.Since) / 1000.0);
    if (due.empty() || util::hooks::LoadScreenShown())
      return;
    for (LookPending const& p : due)
    {
      bool held = false;
      {
        std::lock_guard<std::mutex> lock(g_Mutex);
        for (Spawn const& t : g_Spawns)
          held = held || (t.Take && !Ended(t.State) && t.Server == p.Server);
      }
      if (held || p.Group < 0 || p.Group >= pose_spawn_catalog::GroupCount)
        continue;
      pose_spawn_catalog::SetGroup const& group = pose_spawn_catalog::Groups[p.Group];
      char why[300] = "";
      if (story_reads::StoryPlaceClear(group.Missions, group.MissionCount, why, sizeof(why)) <= 0)
        continue;
      // (still waiting, not destroyed meanwhile: taken off the list, then sent)
      bool still = false;
      {
        std::lock_guard<std::mutex> lock(g_LookMutex);
        for (auto it = g_LookPending.begin(); it != g_LookPending.end() && !still; ++it)
          if (it->Server == p.Server && it->Take == p.Take && !it->Gone)
          {
            still = true;
            g_LookPending.erase(it);
            LookWatchedNow();
            break;
          }
      }
      if (!still)
        continue;
      Spawn t;
      t.Id = p.Take;
      strncpy_s(t.Template, p.Template, _TRUNCATE);
      t.Take = true;
      t.Server = p.Server;
      t.Spawner = p.Spawner;
      t.Look = p.Look;
      t.Story = true;
      t.Group = p.Group;
      memcpy(t.LookKeys, p.Keys, sizeof(t.LookKeys));
      t.LookCount = p.KeyCount;
      memcpy(t.LookBefore, p.Before, sizeof(t.LookBefore));
      t.LookBeforeCount = p.BeforeCount;
      t.LookByTools = true;
      char when[120];
      _snprintf_s(when, sizeof(when), _TRUNCATE, "after the missions, %.0f s after his give-back", (now - p.Since) / 1000.0);
      SendLookBack(t, when);
    }
  }

  // The story's word on a take's chosen trigger as its choice read it (ChosenStoryOn), for the texts that switch it on
  // or hold it: "(story-wrong)" only when the data's formula was off at its flag's value then; else the choice line's
  // words. readOn: the trigger reads on now (one on by the tools' switch-on for another take), else as the choice read it
  char const* StoryWord(Spawn const& s, bool readOn)
  {
    bool on = readOn || s.ChosenTrigger == 1;
    if (s.ChosenStoryOn == 0)
      return " (story-wrong)";
    if (s.ChosenStoryOn == 1)
      return on ? " (the story has it on too now)" : " (it reads off, not as the data says)";
    return on ? " (whether the story has it on isn't read)" : " (whether the story has it off isn't read)";
  }

  // Under g_Mutex (ServerUpdate, once the step's copy is kept): a story take's chosen trigger held in, and asked to be
  // switched on if it's to be (design_notoffered 3 (d)); one on already by the tools' switch-on for another take is
  // held as it is (nothing asked or waited for); a failure ends the take (ServerUpdate then lets its holds go)
  void HoldChosen(Spawn& s, ULONGLONG now)
  {
    unsigned flags = s.WantFlags;
    s.WantFlags = 0;
    if (!flags || s.SetHold >= 0 || Ended(s.State))
      return;
    bool fresh = false, takenBack = false;
    int hold = HoldSet(flags, s.Group, &fresh, &takenBack);
    if (hold < 0)
    {
      Fail(s, false, "Its place's camera trigger couldn't be held in (see CT.log)");
      return;
    }
    s.SetHold = hold;
    s.SetFlags = flags;
    SetHold& h = g_SetHolds[hold];
    if (fresh)
    {
      memcpy(h.BeforeStatus, s.BeforeStatus, sizeof(h.BeforeStatus));
      memcpy(h.BeforeValue, s.BeforeValue, sizeof(h.BeforeValue));
    }
    char const* label = s.ChosenRow >= 0 ? pose_spawn_catalog::Sets[s.ChosenRow].Name : "its place";
    // (a switch-on is only asked here: the camera hook's thread does it, StepFinding logs how it went; "(story-wrong)"
    // only when the choice read the story having it off: StoryWord)
    char enableText[160] = "";
    if (s.WantEnable)
    {
      if (!h.Enabled)
      {
        if (!util::hooks::EnableCharacterSet(flags, true))
        {
          Fail(s, false, "Its place's camera trigger couldn't be switched on (see CT.log)");
          return;
        }
        h.Enabled = true;
        s.EnableAt = now;
        _snprintf_s(enableText, sizeof(enableText), _TRUNCATE, "; its camera trigger's switch-on asked%s", StoryWord(s, false));
        Say(s, "Switching its place's camera trigger on%s...", StoryWord(s, false));
      }
      else if (util::hooks::CharacterSetEnabled(flags) == 1)
      {
        // (on already by the tools' switch-on for another take: nothing asked, nothing waited for)
        _snprintf_s(enableText, sizeof(enableText), _TRUNCATE, "; its camera trigger on by the tools' switch-on for another "
          "take%s", StoryWord(s, true));
        Say(s, "Holding its place's camera trigger in (on by the tools for another take)%s...", StoryWord(s, true));
      }
      else
      {
        s.EnableAt = now;
        _snprintf_s(enableText, sizeof(enableText), _TRUNCATE, "; its camera trigger's switch-on asked for another take "
          "already%s", StoryWord(s, false));
        Say(s, "Switching its place's camera trigger on%s...", StoryWord(s, false));
      }
    }
    util::log::Write("Pose: take #%d (%s): %s held in for it (%s)%s", s.Id, ShortName(s.Template), label, fresh ?
      "a new hold" : takenBack ? "a hold taken back before it was let go" : "a hold shared with another take", enableText);
  }

  // What "kept in" is worth (the CT.log lines below): the hooks answer "in" for a wanted set only while no loading screen
  // is up and Faith is spawned (pose_zones::StreamingPaused: dead or loading), and give the game's own answer once the
  // game is closing (Util/Hooks.cpp's CharacterSetForced and its link-volume hook, read 2026-11-23)
  const char* const KeptWhileText = "Kept in only while the tools can hold it: not through a loading screen, Faith's death "
    "or respawn, or the game's exit, when it may stream out";

  // Under g_Mutex, the server's thread (ServerUpdate): the story places no take holds any more (Letting) let go once
  // their guard allows it (C1: at GuardBad, or not read, kept in, logged once, read again every LetReadEveryMs; busy:
  // again after LetBusyMs) and, for a row whose OnLeave also sends an event into a mission's world (LetGoMission:
  // Plastic's #30; Icarus's #10 is never held), that mission alone reads clear (story_reads::MissionWorldClear's 1: it
  // doesn't run, isn't being started or stopped, isn't Generated_ActiveMission's, and its worlds are out, whatever the
  // other missions do; else kept in the same way, its 0 marking the hold MissionKept for its after-read), their
  // trigger switched off again if the tools switched it on, unless
  // the story has it on now (C2: its StateHash read now against the data's formula; not read: kept in, as for a
  // guard); then its after-read queued. Not during a loading screen. Kept in is only wanted of the hooks: they don't
  // answer "in" through a loading screen, Faith's death or respawn, or the game's exit (KeptWhileText), so a place
  // kept in may stream out then, and the write or event its guard or LetGoMission is there for may then happen
  // [the hooks' code read; whether the trigger's OnLeave goes then is the game's] (design 3 (g)). Not while a quit is
  // stored: left to the game, let go if the close is taken as cancelled
  void LettingGo(ULONGLONG now)
  {
    if (util::hooks::LoadScreenShown() || QuitStored())
      return;
    for (int k = 0; k < MaxSetHolds; ++k)
    {
      SetHold& h = g_SetHolds[k];
      if (!h.Letting || (h.LettingAt && now < h.LettingAt))
        continue;
      int row = RowOf(h.Flags);
      if (row < 0)
      {
        util::hooks::WantCharacterSet(h.Flags, false);
        h = SetHold{};
        continue;
      }
      pose_spawn_catalog::CharacterSet const& set = pose_spawn_catalog::Sets[row];
      char const* label = pose_spawn_catalog::Groups[set.Group].Label;
      char name[64];
      int value = 0, status = 0;
      if (set.GuardHash)
      {
        int read = StoryValue(set.GuardHash, value, status);
        if (read == 0)
        {
          h.LettingAt = now + LetBusyMs;
          continue;
        }
        if (read < 0 || value == set.GuardBad)
        {
          FlagName(set.GuardHash, name, sizeof(name));
          if (!h.KeptLogged && read < 0)
            util::log::Warning("Character sets: %s kept in: %s couldn't be read (%s), and letting it go sets it to 0 at %d "
              "(the game's own write); let go once it reads otherwise. %s, and the game may then set %s to 0", label, name,
              story_reads::StatusText(status), set.GuardBad, KeptWhileText, name);
          else if (!h.KeptLogged)
            util::log::Warning("Character sets: %s kept in: %s reads %d now (letting it go would set it to 0: the game's own "
              "write); let go once it changes. %s, and the game may then set %s to 0", label, name, value, KeptWhileText,
              name);
          h.KeptLogged = true;
          h.LettingAt = now + LetReadEveryMs;
          continue;
        }
      }
      // (a row whose OnLeave also sends an event into a mission's world: kept in while that mission doesn't read clear,
      // judged by itself; its 0 noted for the after-read: missions weren't clear while it was held)
      char worldWhy[300] = "";
      if (set.LetGoMission)
      {
        int clear = story_reads::MissionWorldClear(set.LetGoMission, worldWhy, sizeof(worldWhy));
        if (clear == 0 && !h.MissionKept)
        {
          h.MissionKept = true;
          _snprintf_s(h.MissionWhy, sizeof(h.MissionWhy), _TRUNCATE, "it was kept in after its give-back while %s didn't "
            "read clear (%s)", set.LetGoMission, worldWhy);
        }
        if (clear != 1)
        {
          if (!h.WorldKeptLogged && clear < 0)
            util::log::Warning("Character sets: %s kept in: the OnLeave of its camera trigger %s also sends an event into "
              "%s's world, and whether %s is clear isn't readable now (%s); let go once it reads clear. %s, and its OnLeave "
              "may then send that event", label, set.Name, set.LetGoMission, set.LetGoMission, worldWhy, KeptWhileText);
          else if (!h.WorldKeptLogged)
            util::log::Warning("Character sets: %s kept in: the OnLeave of its camera trigger %s also sends an event into "
              "%s's world, and %s doesn't read clear now (%s); let go once it reads clear. %s, and its OnLeave may then "
              "send that event", label, set.Name, set.LetGoMission, set.LetGoMission, worldWhy, KeptWhileText);
          h.WorldKeptLogged = true;
          h.LettingAt = now + LetReadEveryMs;
          continue;
        }
      }
      // (a trigger the tools switched on: whether the story has it on now; a row with no flag the tools read: the data
      // has it on once installed, so left on - no Set_Enable row is such [read in data])
      bool storyHasItOn = h.Enabled && !set.StateHash;
      int stateValue = 0, stateStatus = 0;
      if (h.Enabled && set.StateHash)
      {
        int read = StoryValue(set.StateHash, stateValue, stateStatus);
        if (read == 0)
        {
          h.LettingAt = now + LetBusyMs;
          continue;
        }
        if (read < 0)
        {
          FlagName(set.StateHash, name, sizeof(name));
          if (!h.KeptLogged)
            util::log::Warning("Character sets: %s kept in (its camera trigger switched on by the tools): whether the story "
              "has it on now couldn't be read (%s %s); let go once it reads. %s", label, name,
              story_reads::StatusText(stateStatus), KeptWhileText);
          h.KeptLogged = true;
          h.LettingAt = now + LetReadEveryMs;
          continue;
        }
        storyHasItOn = RowOnAt(row, stateValue);
      }
      if (h.KeptLogged || h.WorldKeptLogged)
      {
        // (what kept it: its guard, else its story state's read; its LetGoMission's check)
        char readText[400] = "";
        if (h.KeptLogged)
        {
          bool guard = set.GuardHash != 0;
          char valueText[64];
          FlagName(guard ? set.GuardHash : set.StateHash, name, sizeof(name));
          ValueText(guard ? status : stateStatus, guard ? value : stateValue, valueText, sizeof(valueText));
          _snprintf_s(readText, sizeof(readText), _TRUNCATE, "%s reads %s", name, valueText);
        }
        if (h.WorldKeptLogged)
        {
          size_t used = strlen(readText);
          _snprintf_s(readText + used, sizeof(readText) - used, _TRUNCATE, "%s%s reads clear: %s", used ? "; " : "",
            set.LetGoMission, worldWhy);
        }
        util::log::Write("Character sets: %s let go now (%s)", label, readText);
      }
      util::hooks::WantCharacterSet(h.Flags, false);
      if (h.Enabled)
        util::hooks::EnableCharacterSet(h.Flags, false, storyHasItOn);
      AfterRead after{};
      after.Row = row;
      after.At = now + AfterReadMs;
      memcpy(after.BeforeStatus, h.BeforeStatus, sizeof(after.BeforeStatus));
      memcpy(after.BeforeValue, h.BeforeValue, sizeof(after.BeforeValue));
      after.MissionKept = h.MissionKept;
      strcpy_s(after.MissionWhy, h.MissionWhy);
      g_AfterReads.push_back(after);
      h = SetHold{};
    }
  }

  // Under g_Mutex, the server's thread: a story place's progression AfterReadMs after it was let go, against the one
  // when it was first held. A WARNING only when its group's own flags changed (OwnFlags: its rows' state and guard
  // flags, its place's check's: a story write the tools' guards missed?), naming them; the other story flags' changes
  // listed as plain information. A note (a mission's own writes, say) after the changes, its own or else the others':
  // "a mission ran" when Generated_ActiveMission changed; "missions weren't clear" with the why when its hold was
  // MissionKept (a take of it given back for the missions, or kept in while its LetGoMission didn't read clear:
  // Generated_ActiveMission may read 0 both times then); "unchanged" when none changed, "not compared" when none was
  // read both times
  void DrainAfterReads(ULONGLONG now)
  {
    for (size_t i = 0; i < g_AfterReads.size();)
    {
      AfterRead const& a = g_AfterReads[i];
      if (now < a.At || util::hooks::LoadScreenShown())
      {
        ++i;
        continue;
      }
      int status[story_reads::StoryFlagCount], value[story_reads::StoryFlagCount];
      ReadProgression(status, value);
      int group = pose_spawn_catalog::Sets[a.Row].Group;
      int own[16];
      int nOwn = OwnFlags(group, own, 16);
      bool busy = false;
      for (int j = 0; j < story_reads::StoryFlagCount; ++j)
        busy = busy || status[j] == story_reads::Read_Busy;
      if (busy && now < a.At + AfterBusyMs)
      {
        ++i;
        continue;
      }
      char ownText[300];
      OwnText(group, status, value, ownText, sizeof(ownText), a.BeforeStatus, a.BeforeValue);
      char ownChanges[600], otherChanges[600];
      int ownUnread = 0, otherUnread = 0;
      int ownChanged = Changes(a.BeforeStatus, a.BeforeValue, status, value, own, nOwn, true, ownChanges, sizeof(ownChanges),
        ownUnread);
      int otherChanged = Changes(a.BeforeStatus, a.BeforeValue, status, value, own, nOwn, false, otherChanges,
        sizeof(otherChanges), otherUnread);
      int unread = ownUnread + otherUnread;
      int active = story_reads::StoryFlagIndex(ActiveMissionHash);
      bool activeChanged = active >= 0 && Differs(active, a.BeforeStatus, a.BeforeValue, status, value) == 1;
      char note[520] = "";
      if (a.MissionKept)
        _snprintf_s(note, sizeof(note), _TRUNCATE, " (missions weren't clear while it was held: %s%s)", a.MissionWhy,
          activeChanged ? "; Generated_ActiveMission changed" : "");
      else if (activeChanged)
        _snprintf_s(note, sizeof(note), _TRUNCATE, " (a mission ran since it was held in: Generated_ActiveMission changed)");
      char otherText[1200] = "";
      if (otherChanged)
        _snprintf_s(otherText, sizeof(otherText), _TRUNCATE, "other story flags changed%s: %s", ownChanged ? "" : note,
          otherChanges);
      char unreadText[96] = "";
      if (unread && unread < story_reads::StoryFlagCount)
        _snprintf_s(unreadText, sizeof(unreadText), _TRUNCATE, " (%d not compared: not read then or now)", unread);
      char const* label = pose_spawn_catalog::Groups[group].Label;
      char const* sep = nOwn ? "; " : "";
      double after = (now - (a.At - AfterReadMs)) / 1000.0;
      if (ownChanged)
        util::log::Warning("Progression (read only) %.0f s after %s was let go: %s%sCHANGED since it was held in: %s%s%s%s%s",
          after, label, ownText, sep, ownChanges, note, otherChanged ? "; " : "", otherText, unreadText);
      else if (unread >= story_reads::StoryFlagCount)
        util::log::Write("Progression (read only) %.0f s after %s was let go: %s%sthe %d story flags the tools read: not "
          "compared (none of them read both when it was held in and now)", after, label, ownText, sep,
          story_reads::StoryFlagCount);
      else if (otherChanged)
        util::log::Write("Progression (read only) %.0f s after %s was let go: %s%s%s; %s%s", after, label, ownText, sep,
          !nOwn ? "no story flag of its own" : ownUnread >= nOwn ? "its own not compared (not read then or now)" :
          "its own unchanged since it was held in", otherText, unreadText);
      else
        util::log::Write("Progression (read only) %.0f s after %s was let go: %s%sthe %d story flags the tools read: unchanged "
          "since it was held in%s", after, label, ownText, sep, story_reads::StoryFlagCount - unread, unreadText);
      g_AfterReads.erase(g_AfterReads.begin() + i);
    }
  }

  // The server's update, each pass: the rows' camera triggers read every TriggerStatesEveryMs while the menu shows the
  // kinds (SetTriggerState), and each row from FirstStoryRow on logged once a level with what the data says turns it
  // on and its flag read now (a trigger and its formula that disagree is a warning: installing, or a wrong read; design
  // 3 (h)). All -1 again at a loading screen
  void ReadTriggerStates(ULONGLONG now)
  {
    static bool s_logged[pose_spawn_catalog::SetCount] = {};
    static ULONGLONG s_readAt = 0;
    static bool s_watched = false;
    if (util::hooks::LoadScreenShown())
    {
      for (int k = 0; k < pose_spawn_catalog::SetCount; ++k)
      {
        s_logged[k] = false;
        g_TriggerStates[k].store(0, std::memory_order_relaxed);
      }
      s_watched = false;
      return;
    }
    if (!g_MenuWatch.load(std::memory_order_relaxed))
    {
      s_watched = false;
      return;
    }
    if (!g_TakeAvailable || !util::hooks::CharacterSetsAvailable() || (s_watched && now - s_readAt < TriggerStatesEveryMs))
      return;
    s_watched = true;
    s_readAt = now;
    unsigned flags[pose_spawn_catalog::SetCount];
    int states[pose_spawn_catalog::SetCount];
    __int64 entities[pose_spawn_catalog::SetCount];
    for (int k = 0; k < pose_spawn_catalog::SetCount; ++k)
      flags[k] = pose_spawn_catalog::Sets[k].Flags;
    util::hooks::CharacterSetTriggers(flags, pose_spawn_catalog::SetCount, states, entities);
    for (int k = 0; k < pose_spawn_catalog::SetCount; ++k)
      g_TriggerStates[k].store(states[k] + 1, std::memory_order_relaxed);
    for (int k = FirstStoryRow; k < pose_spawn_catalog::SetCount; ++k)
    {
      if (s_logged[k] || states[k] < 0)
        continue;
      pose_spawn_catalog::CharacterSet const& set = pose_spawn_catalog::Sets[k];
      char formula[120];
      FormulaText(k, formula, sizeof(formula));
      char const* onText = states[k] ? "on" : "off";
      bool byTools = states[k] == 1 && util::hooks::CharacterSetEnabled(set.Flags) == 1;
      if (set.StateHash)
      {
        int value = 0, status = 0;
        int read = StoryValue(set.StateHash, value, status);
        if (read == 0)
          continue;   // (busy: read at the next pass)
        char valueText[64];
        ValueText(status, value, valueText, sizeof(valueText));
        if (read < 0)
          util::log::Write("Character sets: %s: its camera trigger 0x%I64X is %s (the data: %s; read: %s)", set.Name,
            entities[k], onText, formula, valueText);
        else if (byTools)
          util::log::Write("Character sets: %s: its camera trigger 0x%I64X is on, switched on by the tools for a take (the "
            "data: %s; read %s: the story has it %s)", set.Name, entities[k], formula, valueText, RowOnAt(k, value) ? "on" :
            "off: story-wrong");
        else if (RowOnAt(k, value) == (states[k] == 1))
          util::log::Write("Character sets: %s: its camera trigger 0x%I64X is %s (the data: %s; read %s: as the data says)",
            set.Name, entities[k], onText, formula, valueText);
        else
          util::log::Warning("Character sets: %s: its camera trigger 0x%I64X is %s (the data: %s; read %s: NOT as the data "
            "says: installing, or a wrong read?)", set.Name, entities[k], onText, formula, valueText);
      }
      else if (StoryGroup(set.Group))
      {
        if (states[k] == 1)
          util::log::Write("Character sets: %s: its camera trigger 0x%I64X is on (the data: %s: as the data says)", set.Name,
            entities[k], formula);
        else
          util::log::Warning("Character sets: %s: its camera trigger 0x%I64X is off (the data: %s: NOT as the data says: "
            "installing?)", set.Name, entities[k], formula);
      }
      else
        util::log::Write("Character sets: %s: its camera trigger 0x%I64X is %s (the data: %s)", set.Name, entities[k],
          onText, formula);
      s_logged[k] = true;
    }
  }

  void StepPlacing(Spawn& s, ULONGLONG now)
  {
    // (a mission kind's: its world still in, else taken out with it; a lone spawn's: its bundle)
    if (!WorldStillIn(s, "before it was put in place") || !LoneStillIn(s, "before it was put in place"))
      return;
    if (!StillMade(s))
    {
      GoneNow(s, "before it was put in place");
      return;
    }
    if (s.Take && util::hooks::LoadScreenShown())
    {
      Say(s, "Being put in place (a loading screen is up: waiting for it)...");
      return;   // (nothing teleported during a load)
    }
    if (s.Take && !StoryStillClear(s, now))
      return;
    float place[3] = {};
    float off = -1.f, dy = 0.f;
    if (s.Teleports > 0)
    {
      if (CharacterPlace(s.Server, place))
      {
        float dx = place[0] - s.Wanted[0], dz = place[2] - s.Wanted[2];
        off = sqrtf(dx * dx + dz * dz);
        dy = place[1] - s.Wanted[1];
        if (off <= StayHorizontal && dy >= -StayBelow && dy <= StayAbove)
        {
          s.State = pose_spawn::State_Placed;
          s.PlacedAt = s.CheckedAt = now;
          memcpy(s.Place, place, sizeof(place));
          util::log::Write("Pose: %s #%d (%s): in place at %.2f %.2f %.2f, %.2f m from where it was put (%.2f m %s; %d "
            "teleport%s, %.1f s after it was made)", WhatOf(s), s.Id, ShortName(s.Template), place[0], place[1], place[2], off,
            fabsf(dy), dy < 0.f ? "lower" : "higher", s.Teleports, s.Teleports == 1 ? "" : "s", (now - s.MadeAt) / 1000.0);
          ReadAndRelax(s, now, "put in place", !s.Take);
          if (s.Take)
            Say(s, "In place (the game's own, from %s%s)", Its(s), s.Home);
          else
            Say(s, s.Stasis == 1 ? "In place (its AI asleep: in stasis)" : s.Stasis == 0 ?
              "In place (its AI isn't in stasis: it may walk off or fight)" : "In place");
          return;
        }
        util::log::Write("Pose: %s #%d (%s): %.1f m from where it was put (%.1f m %s) %.1f s after teleport %d", WhatOf(s), s.Id,
          ShortName(s.Template), off, fabsf(dy), dy < 0.f ? "lower" : "higher", (now - s.TeleportAt) / 1000.0, s.Teleports);
        if (s.Take)
        {
          float bx = place[0] - s.OriginPlace[0], by = place[1] - s.OriginPlace[1], bz = place[2] - s.OriginPlace[2];
          if (sqrtf(bx * bx + by * by + bz * bz) <= BackNear)
            ++s.BackTries;
        }
      }
      else
        util::log::Write("Pose: %s #%d (%s): its place couldn't be read after teleport %d", WhatOf(s), s.Id, ShortName(s.Template),
          s.Teleports);
      if (s.Teleports >= MaxTeleports)
      {
        float ox = place[0] - s.OriginPlace[0], oy = place[1] - s.OriginPlace[1], oz = place[2] - s.OriginPlace[2];
        float fromOrigin = sqrtf(ox * ox + oy * oy + oz * oz);
        float px = s.Wanted[0] - s.OriginPlace[0], py = s.Wanted[1] - s.OriginPlace[1], pz = s.Wanted[2] - s.OriginPlace[2];
        float putFromOrigin = sqrtf(px * px + py * py + pz * pz);
        place_hold::Stats st{};
        bool read = s.Held && place_hold::Read(s.Server, st);
        // (back each time: every try ended near where the game had it, the put spot well away from there)
        if (s.Take && off >= 0.f && s.BackTries >= s.Teleports && putFromOrigin > 2.f * BackNear)
        {
          char holdText[700];
          HoldText(s, holdText, sizeof(holdText));
          util::log::Warning("Pose: take #%d (%s): back where the game had it after each teleport; %s", s.Id,
            ShortName(s.Template), holdText);
          if (!place_hold::Available())
            FailPlaced(s, "It went back to where the game had it each time (%.1f m from there): holding a taken one in place "
              "isn't available (%s)", fromOrigin, place_hold::WhyUnavailable());
          else if (!s.Held)
            FailPlaced(s, "It went back to where the game had it each time (%.1f m from there): it couldn't be held in place "
              "(see CT.log)", fromOrigin);
          else if (read && st.ServerDrops + st.ClientDrops > 0)
            FailPlaced(s, "It went back to where the game had it each time (%.1f m from there), even with %u of the game's moves "
              "held back: something else moves it (see CT.log)", fromOrigin, st.ServerDrops + st.ClientDrops);
          else if (!st.Client)
            FailPlaced(s, "It went back to where the game had it each time (%.1f m from there): its client copy wasn't found "
              "before it was moved, so its own animation wasn't held back there", fromOrigin);
          else
            FailPlaced(s, "It went back to where the game had it each time (%.1f m from there), and none of the game's "
              "ControllableTransform writes reached it: what moves it isn't known (see CT.log)", fromOrigin);
        }
        else if (off >= 0.f)
          FailPlaced(s, "It didn't stay where it was put (%.1f m off, %.1f m %s, after %d tries: it fell, or was pushed out "
            "of something solid?)", off, fabsf(dy), dy < 0.f ? "lower" : "higher", s.Teleports);
        else
          FailPlaced(s, "Its place couldn't be read after it was put there (%d tries)", s.Teleports);
        return;
      }
    }
    if (s.Teleports == 0)
    {
      // Its AI as it was made
      int stasis = -1, ready = -1, readiness = -1;
      __int64 brain = s.NoAi ? 0 : FindBrain(s.Server);
      bool read = brain && ReadBrain(brain, &stasis, &ready, &readiness);
      s.Stasis = read ? stasis : -1;
      if (read)
        util::log::Write("Pose: %s #%d (%s): its AI brain 0x%I64X as %s: stasis %d, animation ready %d, readiness %d",
          WhatOf(s), s.Id, ShortName(s.Template), brain, s.Take ? "the game had it" : "made", stasis, ready, readiness);
    }
    if (s.Take && s.Teleports == 0 && !s.Held)
    {
      char why[300] = "";
      s.Held = place_hold::Hold(s.Server, s.Client, why, sizeof(why));
      if (s.Held)
      {
        int same = SamePhysics(s.Server, s.Client);
        util::log::Write("Pose: take #%d (%s): held in place from now: the game's ControllableTransform writes to its server "
          "0x%I64X%s are held back (its physics part %s its client copy's)", s.Id, ShortName(s.Template), s.Server,
          s.Client ? " and its client copy" : " only (its client copy isn't known)", same == 1 ? "the same as" : same == 0 ?
          "not the same as" : "not read against");
      }
      else
        util::log::Warning("Pose: take #%d (%s): not held in place: %s", s.Id, ShortName(s.Template), why);
    }
    if (!PutOn(s.Server, s.Wanted, s.Facing))
    {
      if (s.Take && s.Teleports == 0)
      {
        place_hold::Release(s.Server);   // (let go before it's given back; Fail's release is then a no-op)
        // (dressed by the tools: given back, his own look put back first, not moved)
        if (s.LookByTools)
        {
          FailPlaced(s, "The game's teleport couldn't be called on him");
          return;
        }
        util::hooks::RemoveStandIn(s.StandIn);
        Fail(s, false, "The game's teleport couldn't be called on it: left where the game had it (not moved)");
        return;
      }
      FailPlaced(s, "The game's teleport couldn't be called on it (not a server character as the tools know them)");
      return;
    }
    ++s.Teleports;
    s.TeleportAt = now;
    Say(s, "Being put in place (try %d)...", s.Teleports);
    util::log::Write("Pose: %s #%d (%s): teleported to %.2f %.2f %.2f facing %.2f %.2f (server update thread %u, try %d "
      "of %d)", WhatOf(s), s.Id, ShortName(s.Template), s.Wanted[0], s.Wanted[1], s.Wanted[2], s.Facing[0], s.Facing[1],
      GetCurrentThreadId(), s.Teleports, MaxTeleports);
  }

  void StepPlaced(Spawn& s, ULONGLONG now)
  {
    s.CheckedAt = now;
    // (a mission kind's: its world still in, else taken out with it; a lone spawn's: its bundle)
    if (!WorldStillIn(s, "after it was put in place") || !LoneStillIn(s, "after it was put in place"))
      return;
    if (!StillMade(s))
    {
      GoneNow(s, "after it was put in place");
      return;
    }
    float place[3];
    if (CharacterPlace(s.Server, place))
    {
      memcpy(s.Place, place, sizeof(place));
      float dx = place[0] - s.Wanted[0], dz = place[2] - s.Wanted[2];
      float off = sqrtf(dx * dx + dz * dz), dy = place[1] - s.Wanted[1];
      s.Moved = off > MovedAway || fabsf(dy) > MovedAway;
      if (s.Moved && !s.MovedLogged)
      {
        util::log::Warning("Pose: spawn #%d (%s): now %.1f m from where it was put (%.1f m %s): it fell, walked off or was "
          "moved", s.Id, ShortName(s.Template), off, fabsf(dy), dy < 0.f ? "lower" : "higher");
        s.MovedLogged = true;
      }
      if (s.Moved)
        Say(s, "%.1f m from where it was put (it fell, walked off or was moved)", sqrtf(off * off + dy * dy));
    }
    if (s.Take)
    {
      // A loading screen: waited for (the sets' hook and the zone foci pause meanwhile; if the level takes it out, it's
      // gone as any is)
      if (util::hooks::LoadScreenShown())
      {
        Say(s, "In place (a loading screen is up: waiting for it)");
        return;
      }
      if (!StoryStillClear(s, now))
        return;
      ReadAndRelax(s, now, "placed", false);
      int control = ReadControl(s.Spawner);
      float dx = s.Place[0] - s.OriginPlace[0], dy = s.Place[1] - s.OriginPlace[1], dz = s.Place[2] - s.OriginPlace[2];
      float fromOrigin = sqrtf(dx * dx + dy * dy + dz * dz);
      float px = s.Place[0] - s.Wanted[0], py = s.Place[1] - s.Wanted[1], pz = s.Place[2] - s.Wanted[2];
      float fromPut = sqrtf(px * px + py * py + pz * pz);
      bool logIt = control != s.Control;
      while (s.TakeLogs < 3 && now - s.PlacedAt >= TakeLogAt[s.TakeLogs])
      {
        ++s.TakeLogs;
        logIt = true;
      }
      if (logIt)
      {
        char holdText[700];
        HoldText(s, holdText, sizeof(holdText));
        util::log::Write("Pose: take #%d (%s): %.1f s after it was put: %.1f m from where it was put, %.1f m from where the game "
          "had it, its spawner's take-control flag %s; %s", s.Id, ShortName(s.Template), (now - s.PlacedAt) / 1000.0, fromPut,
          fromOrigin, control == 1 ? "set" : control == 0 ? "not set" : "not read", holdText);
      }
      s.Control = control;
      // A look kind's: his parts watched while he's in place (his place's own logic may dress him again)
      char lookText[160] = "";
      if (s.Look >= 0 && (s.LookState == pose_spawn::Look_On || s.LookState == pose_spawn::Look_Worn))
      {
        LookRead r;
        char const* bad = "";
        if (ReadLookSorted(s.Server, &r, &bad) == 1 && !SameKeys(r.Keys, r.Got, s.LookKeys, s.LookCount))
        {
          pose_spawn_catalog::GameLook const& look = pose_spawn_catalog::Looks[s.Look];
          if (!s.LookChangedLogged)
          {
            char diff[400];
            DiffText(s.LookKeys, s.LookCount, r.Keys, r.Got, diff, sizeof(diff));
            util::log::Warning("Pose: take #%d (%s): his parts changed while taken: %d now (%s), not %s's: his place's own "
              "logic dressed him?", s.Id, ShortName(s.Template), r.Got, diff, look.Ccd);
            s.LookChangedLogged = true;
          }
          _snprintf_s(lookText, sizeof(lookText), _TRUNCATE, "In place, but he isn't in %s now (%d parts: his place's own "
            "logic dressed him?)", look.Ccd, r.Got);
        }
      }
      if (fromOrigin <= BackNear && fromPut > BackNear)
      {
        if (!s.BackWarned)
          util::log::Warning("Pose: take #%d (%s): it's back near where the game had it (%.1f m): the game took it back",
            s.Id, ShortName(s.Template), fromOrigin);
        s.BackWarned = true;
        place_hold::Stats st{};
        unsigned held = s.Held && place_hold::Read(s.Server, st) ? st.ServerDrops + st.ClientDrops : 0;
        Say(s, "It's back near where the game had it (%.1f m from there): the game took it back%s", fromOrigin,
          !s.Held ? " (it isn't held in place)" : held ? ", even with its moves held back" : ", with none of its moves held back");
      }
      else if (s.Moved)
        Say(s, "%.1f m from where it was put (it fell, walked off or was moved)", fromPut);
      else if (control == 1)
        Say(s, "In place, but its spawner's take-control flag is set (the game may take it back)");
      else
      {
        place_hold::Stats st{};
        unsigned held = s.Held && place_hold::Read(s.Server, st) ? st.ServerDrops + st.ClientDrops : 0;
        if (held)
          Say(s, "In place (the game's own, from %s%s; its own animation held back: %u moves)", Its(s), s.Home, held);
        else
          Say(s, "In place (the game's own, from %s%s%s)", Its(s), s.Home, s.Held ? "" : !place_hold::Available() ?
            "; holding it in place isn't available, so its own animation may take it back" :
            "; not held in place (see CT.log), so its own animation may take it back");
      }
      // (his look not as it was put on: said over the others)
      if (lookText[0])
        Say(s, "%s", lookText);
      else if (ZoneOut(s))
        Say(s, "In the level, but its zone %s isn't in now (%s): it may go with it", s.Zone, ZoneOutWhy(s.ZoneHold));
      return;
    }
    ReadAndRelax(s, now, "ready again");
    if (ZoneOut(s))
      Say(s, "In the level, but its zone %s isn't in now (%s): it may go with it", s.Zone, ZoneOutWhy(s.ZoneHold));
    else if (!s.Moved)
      Say(s, "%s", s.Woke ? "In place, but the game let its AI out of stasis: it may walk off or fight" : s.Stasis == 1 ?
        "In place (its AI asleep: in stasis)" : s.Stasis == 0 ? "In place (its AI isn't in stasis: it may walk off or fight)" :
        "In place");
  }

  // ---- Taking the game's own

  // The nearest of its kind's homes in the data to a place: on its route (dRoute) and on any other (dOther). A set
  // route's homes are its group's (a story place's: any of its rows', its AlternateSpawn places too; 2026-11-23)
  void HomeDistances(Spawn const& s, float const* place, float& dRoute, float& dOther)
  {
    dRoute = dOther = FLT_MAX;
    for (int i = 0; i < pose_spawn_catalog::HomeCount; ++i)
    {
      pose_spawn_catalog::TakeHome const& home = pose_spawn_catalog::Homes[i];
      if (_stricmp(home.Template, s.Template))
        continue;
      float dx = place[0] - home.X, dy = place[1] - home.Y, dz = place[2] - home.Z;
      float d = sqrtf(dx * dx + dy * dy + dz * dz);
      bool route = s.Group >= 0 ? home.Kind == pose_spawn_catalog::Home_Set && home.Set >= 0 &&
        home.Set < pose_spawn_catalog::SetCount && pose_spawn_catalog::Sets[home.Set].Group == s.Group :
        home.Kind == pose_spawn_catalog::Home_Zone && home.Zone && !strcmp(home.Zone, s.Zone);
      float& slot = route ? dRoute : dOther;
      if (d < slot)
        slot = d;
    }
  }

  void StepFinding(Spawn& s, ULONGLONG now)
  {
    if (util::hooks::LoadScreenShown())
    {
      Fail(s, false, "A loading screen came while it was looked for: try again after it");
      return;
    }
    // A story place's: its camera trigger chosen first (held in by the write-back), then its missions checked each
    // second while it's held
    if (s.Group >= 0 && !s.SetFlags)
    {
      ChooseTrigger(s, now);
      return;
    }
    if (s.Story && !StoryStillClear(s, now))
      return;
    // Its route in
    bool held = false;   // (the tools' own hold on its zone now: pose_zones::FocusIn)
    if (s.Group < 0)
    {
      int zoneState = pose_zones::StateOf(ZoneKey(s.ZoneHold));
      if (zoneState == pose_zones::Zone_NotFound && Since(now, s.AskedAt) >= ZoneFindMs)
      {
        Fail(s, false, "Its zone %s wasn't found in the zone streamer (not one the level has now?)", s.Zone);
        return;
      }
      if (zoneState == pose_zones::Zone_In && !s.RouteInAt)
      {
        s.RouteInAt = now;
        util::log::Write("Pose: take #%d (%s): its zone %s is in, %.1f s after it was asked", s.Id, ShortName(s.Template),
          s.Zone, Since(now, s.AskedAt) / 1000.0);
      }
      if (zoneState != pose_zones::Zone_In)
      {
        s.RouteInAt = s.HeldAt = 0;
        s.Candidate = 0;
        WaitForZone(s, now);
        return;
      }
      held = pose_zones::FocusIn(ZoneKey(s.ZoneHold));
      if (held && !s.HeldAt)
      {
        s.HeldAt = now;
        util::log::Write("Pose: take #%d (%s): the tools' hold on its zone %s is in its streamer's list, %.1f s after the zone "
          "came in", s.Id, ShortName(s.Template), s.Zone, (now - s.RouteInAt) / 1000.0);
      }
      if (!held && !s.HeldWarned)
      {
        if (now - s.RouteInAt < ZoneHeldMs)
        {
          Say(s, "Its zone %s is in: waiting for the tools' hold on it (%.0f s)...", s.Zone, (now - s.RouteInAt) / 1000.0);
          return;
        }
        s.HeldWarned = true;
        util::log::Warning("Pose: take #%d (%s): its zone %s is in by Faith's own streaming only (the tools' focus for it isn't "
          "in its streamer's list after %.0f s): it may go if she leaves", s.Id, ShortName(s.Template), s.Zone,
          ZoneHeldMs / 1000.0);
      }
    }
    else
    {
      // A switch-on asked for it (HoldChosen): waited for (the camera hook's thread does it), then its trigger read again
      if (s.EnableAt)
      {
        int enabled = util::hooks::CharacterSetEnabled(s.SetFlags);
        if (enabled == -1)
        {
          if (now - s.EnableAt < EnableWaitMs)
          {
            Say(s, "Switching its place's camera trigger on%s...", StoryWord(s, false));
            return;
          }
          Fail(s, false, "Its place's camera trigger wasn't switched on within %.0f s (see CT.log)", EnableWaitMs / 1000.0);
          return;
        }
        if (enabled != 1 && enabled != 2)
        {
          Fail(s, false, "Its place's camera trigger couldn't be switched on (see CT.log)");
          return;
        }
        char result[96];
        if (enabled == 1)
          _snprintf_s(result, sizeof(result), _TRUNCATE, "switched on by the tools%s", StoryWord(s, true));
        else
          strcpy_s(result, "on already (the game's own: nothing sent)");
        util::log::Write("Pose: take #%d (%s): its place's camera trigger %s, %.1f s after it was asked", s.Id,
          ShortName(s.Template), result, (now - s.EnableAt) / 1000.0);
        s.EnableAt = 0;
        s.TriggerReadAt = 0;
      }
      if (!s.TriggerReadAt || now - s.TriggerReadAt >= TriggerReadEveryMs)
      {
        s.TriggerReadAt = now;
        int before = s.TriggerState;
        s.TriggerState = util::hooks::CharacterSetTrigger(s.SetFlags);
        if (s.TriggerState != before)
          util::log::Write("Pose: take #%d (%s): its %s camera trigger: %s", s.Id, ShortName(s.Template), s.Story ?
            "place's" : "set's", s.TriggerState == 1 ? "on" : s.TriggerState == 0 ? "off" : "not set up");
      }
      if (s.TriggerState < 0)
      {
        if (Since(now, s.AskedAt) < SetFindMs)
          Say(s, "Looking for its %s camera trigger...", s.Story ? "place's" : "set's");
        else if (s.Story)
          Fail(s, false, "%s isn't in the level now (its camera trigger isn't set up)", s.Home);
        else
          Fail(s, false, "Its set %s isn't in the level now (its camera trigger isn't set up)", s.Home + 4);
        return;
      }
      if (s.TriggerState == 0)
      {
        if (s.Story)
          Fail(s, false, "Its place's camera trigger is off now (the game switched it off since it was chosen: the story, "
            "or installing?): it isn't brought in");
        else
          Fail(s, false, "Its set's camera trigger is off now (the game switches it: installing, or the story): it isn't "
            "brought in");
        return;
      }
      if (!s.RouteInAt)
        s.RouteInAt = now;
      if (!s.ForcedWarned && now - s.RouteInAt >= 5000 && !util::hooks::CharacterSetForcedAt(s.SetFlags))
      {
        s.ForcedWarned = true;
        util::log::Write("Pose: take #%d (%s): 5 s after its set was held in, the tools haven't answered for its camera trigger "
          "(the game's own test says in, or doesn't test it now)", s.Id, ShortName(s.Template));
      }
    }
    // The game's own there
    std::vector<util::hooks::GameCharacter> found;
    std::vector<util::hooks::GameSpawner> idle;
    int excluded = 0, n = 0, nIdle = 0;
    for (int most = TakeCandidates; ; most *= 2)
    {
      found.assign(most, util::hooks::GameCharacter{});
      idle.assign(most, util::hooks::GameSpawner{});
      n = util::hooks::GameCharactersOfTemplate(s.Template, found.data(), most, idle.data(), most, &excluded);
      for (nIdle = 0; nIdle < most && idle[nIdle].Spawner; ++nIdle)
        ;
      if ((n < most && nIdle < most) || most >= (1 << 20))
        break;
    }
    int best = -1;
    float bestHome = FLT_MAX, elsewhere = FLT_MAX;
    for (int i = 0; i < n; ++i)
    {
      float dRoute, dOther;
      HomeDistances(s, found[i].Place, dRoute, dOther);
      bool ours = dRoute <= HomeNear && dRoute < dOther && dRoute < HomeRatio * dOther;
      if (ours && dRoute < bestHome)
      {
        best = i;
        bestHome = dRoute;
        s.CandidateOther = dOther;
      }
      else if (!ours && dRoute < elsewhere)
        elsewhere = dRoute;
    }
    if (best >= 0)
    {
      __int64 entity = found[best].Entity;
      float place[3];
      if (!CharacterPlace(entity, place))
        return;   // (going, or not readable now: looked for again)
      // Still (not falling where the game made it: its ground may not be in) before it's taken
      if (s.Candidate != entity)
      {
        s.Candidate = entity;
        s.CandidateSpawner = found[best].Spawner;
        memcpy(s.CandidatePlace, place, sizeof(place));
        s.CandidateAt = s.CandidateSince = now;
        s.CandidateHome = bestHome;
        Say(s, "The game's own found: seeing that it stands still...");
        return;
      }
      if (now - s.CandidateAt < StillMs)
        return;
      float drop = s.CandidatePlace[1] - place[1];
      memcpy(s.CandidatePlace, place, sizeof(place));
      s.CandidateAt = now;
      if (drop > FallLimit)
      {
        if (now - s.CandidateSince >= FallWaitMs)
          Fail(s, false, "The game's own is falling where the game made it (its ground isn't in there?): not taken");
        else
          Say(s, "The game's own is falling where the game made it: waiting for it to land...");
        return;
      }
      alignas(16) float rows[16];
      if (!ReadTransform(entity, rows))
      {
        Fail(s, false, "Where the game has its own couldn't be read: not taken (nothing moved)");
        return;
      }
      int refused = util::hooks::StandInRefused_No;
      int id = util::hooks::TakeGameCharacter(s.Template, entity, s.CandidateSpawner, &refused);
      if (!id)
      {
        if (refused == util::hooks::StandInRefused_NotThere || refused == util::hooks::StandInRefused_Owned)
        {
          s.Candidate = 0;   // (gone meanwhile, or someone else's now: looked for again)
          return;
        }
        Fail(s, false, "%s", refused == util::hooks::StandInRefused_Kept ? "The Pose window's characters couldn't be kept (out "
          "of memory): not taken" : refused == util::hooks::StandInRefused_Names ? "The tools' list of template names is "
          "full" : "It couldn't be taken (see CT.log)");
        return;
      }
      memcpy(s.Origin, rows, sizeof(rows));
      s.OriginOk = true;
      memcpy(s.OriginPlace, rows + 12, sizeof(s.OriginPlace));
      s.StandIn = id;
      s.Server = entity;
      s.Spawner = s.CandidateSpawner;
      s.State = pose_spawn::State_Found;
      s.FoundAt = s.MadeAt = now;
      s.ClientVerdict = -2;
      s.Control = ReadControl(s.Spawner);
      Say(s, "The game's own, found at %.1f %.1f %.1f: its client copy is looked for...", s.OriginPlace[0],
        s.OriginPlace[1], s.OriginPlace[2]);
      char otherText[32] = "none";
      if (s.CandidateOther < FLT_MAX)
        _snprintf_s(otherText, sizeof(otherText), _TRUNCATE, "%.0f m", s.CandidateOther);
      char containers[600];
      if (!util::hooks::ContainerChainNames(entity, containers, sizeof(containers)))
        strcpy_s(containers, "(not read)");
      int poolCount = -1, poolMax = -1;
      int room = PoolRoom(s.Spawner, &poolCount, &poolMax);
      char roomText[64];
      if (room == INT_MAX)
        strcpy_s(roomText, "no limit");
      else if (room < 0)
        strcpy_s(roomText, "not read");
      else
        sprintf_s(roomText, "%d of %d used", poolCount, poolMax);
      util::log::Write("Pose: take #%d (%s): the game's own 0x%I64X found at %.1f %.1f %.1f, %.1f m from its place in the data "
        "(%s%s; the nearest place of its kind on another route %s), spawner 0x%I64X, its take-control flag %s, "
        "containers: %s, its AI pool: %s (%.1f s after it was asked%s)", s.Id, ShortName(s.Template), entity, s.OriginPlace[0],
        s.OriginPlace[1], s.OriginPlace[2], s.CandidateHome, Its(s), s.Home, otherText,
        s.Spawner, s.Control == 1 ? "set" : s.Control == 0 ? "not set" : "not read", containers, roomText,
        Since(now, s.AskedAt) / 1000.0, s.SetFlags ? "" : held ? "; its zone held by the tools" :
        "; its zone NOT held by the tools: Faith's streaming only");
      return;
    }
    s.Candidate = 0;
    ULONGLONG limit = s.SetFlags ? SetWaitMs : TakeWaitMs;
    if (now - s.RouteInAt < limit)
    {
      if (s.SetFlags)
        Say(s, "%s%s is held in (its camera trigger %s): waiting for the game to make its own (%.0f s)...", s.Story ? "" :
          "Its ", s.Home,
          util::hooks::CharacterSetForcedAt(s.SetFlags) ? "answered \"in\" by the tools" : s.ForcedWarned ?
          "not tested by the game now, or the game's own test says in" : "not tested by the game yet",
          (now - s.RouteInAt) / 1000.0);
      else
        Say(s, "Its %s is in%s: waiting for the game to make its own (%.0f s)...", s.Home, !held ? " (by Faith's "
          "own streaming only: it may go if she leaves)" : "", (now - s.RouteInAt) / 1000.0);
      return;
    }
    // Why none (the spawners of its kind anywhere in the level: theirs aren't told by place)
    for (int i = 0; i < nIdle; ++i)
      if (idle[i].Enabled && idle[i].Room)
      {
        int count = -1, max = -1;
        int room = PoolRoom(idle[i].Spawner, &count, &max);
        if (room >= 0 && room != INT_MAX)
          Fail(s, false, "The game hasn't made its own (a spawner of it is there with room; its AI pool: %d of %d used; it "
            "may wait to spawn out of sight)", count, max);
        else
          Fail(s, false, "The game hasn't made its own (a spawner of it is there with room; its AI pool not read; it may wait "
            "to spawn out of sight)");
        return;
      }
    if (nIdle > 0)
    {
      Fail(s, false, "The game made its own already and it's gone (dead, or taken out): it comes back only when its place "
        "loads again");
      return;
    }
    if (excluded > 0)
    {
      Fail(s, false, "One of it in the level is someone else's (the replay's or another Pose spawn's)");
      return;
    }
    if (elsewhere < FLT_MAX)
    {
      Fail(s, false, "The only one of it in the level stands %.0f m from %s%s (it's one of another of its places): not taken",
        elsewhere, Its(s), s.Home);
      return;
    }
    if (s.SetFlags)
      Fail(s, false, "No spawner of it was noted in the %.0f s %s%s was held in (whether holding its trigger in streams it "
        "isn't known)", limit / 1000.0, Its(s), s.Home);
    else
      Fail(s, false, "No spawner of it was noted after its %s came in (whether it loads its spawners there isn't known)",
        s.Home);
  }

  void StepFound(Spawn& s, ULONGLONG now)
  {
    if (!StillMade(s))
    {
      GoneNow(s, "before it was moved");
      return;
    }
    if (util::hooks::LoadScreenShown())
    {
      // (dressed by the tools: given back, his own look put back first once the loading screen is gone)
      if (s.LookByTools)
      {
        FailPlaced(s, "A loading screen came while he was being dressed");
        return;
      }
      util::hooks::RemoveStandIn(s.StandIn);
      Fail(s, false, "A loading screen came: left to the game (it wasn't moved)");
      return;
    }
    if (!StoryStillClear(s, now))
      return;
    if (s.ClientVerdict == -2 && now - s.FoundAt < FoundWaitMs)
      return;
    if (s.ClientVerdict == -1)
    {
      util::hooks::RemoveStandIn(s.StandIn);
      Fail(s, false, "A replay or a Dash ghost poses it: left where the game had it (not moved)");
      return;
    }
    // A look kind's (2026-11-29, design A): dressed before he's moved, so his pose is taken after his parts are rebuilt
    if (s.Look >= 0 && !StepLook(s, now))
      return;
    s.State = pose_spawn::State_Placing;
    s.Teleports = 0;
    s.BackTries = 0;
    Say(s, "Being put in place...");
  }

  // Back where the game had it: the same 4 rows, checked as a spawn's place is; then let go to the game (its CT.log line
  // written at the write-back, LogGiveBack, with what giving up its holds does then)
  void EndGiveBack(Spawn& s, char const* format, ...)
  {
    char text[256];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
    va_end(args);
    if (s.Take)
    {
      place_hold::Stats st{};
      if (s.Held && place_hold::Read(s.Server, st))
        util::log::Write("Pose: take #%d (%s): held back %u of the game's ControllableTransform writes to its server (first from "
          "0x%X) and %u to its client copy (first from 0x%X) over %.1f s; the models' setTransform for it %u (first from 0x%X), "
          "the teleport's %u", s.Id, ShortName(s.Template), st.ServerDrops, st.ServerFrom, st.ClientDrops, st.ClientFrom,
          (GetTickCount64() - st.HeldAt) / 1000.0, st.SetTransforms, st.SetTransformFrom, st.TeleportSetTransforms);
      place_hold::Release(s.Server);
    }
    util::hooks::RemoveStandIn(s.StandIn);
    s.Server = 0;
    if (s.FailAfter)
    {
      // (the end's own words, the look's last among them, kept whole in the window's line: the failure's cut to fit,
      // review A; CT.log has both whole)
      s.State = pose_spawn::State_Failed;
      int room = (int)sizeof(s.Message) - 1 - (int)strlen(text) - 2;
      int fail = (int)strlen(s.FailText);
      if (fail <= room)
        Say(s, "%s: %s", s.FailText, text);
      else
        Say(s, "%.*s...: %s", room > 3 ? room - 3 : 0, s.FailText, text);
    }
    else
    {
      s.State = pose_spawn::State_Gone;
      Say(s, "%s", text);
    }
    strncpy_s(s.GiveBackLine, text, _TRUNCATE);
  }

  // Under g_Mutex (ServerUpdate's write-back, right before LetZonesGo lets its holds go): a give-back's CT.log line
  // (EndGiveBack's text) with what that does to its route: its zone or set let go when no other spawn or take holds
  // it; else only its hold on it given up, as always for a story place's (LetSetGo and LettingGo decide when that
  // goes, and LettingGo logs it when it was kept in)
  void LogGiveBack(Spawn& s)
  {
    bool shared = s.Story || (s.ZoneHold >= 0 && s.ZoneHold < pose_zones::MaxZones && g_ZoneHolds[s.ZoneHold].Users > 1) ||
      (s.SetHold >= 0 && s.SetHold < MaxSetHolds && g_SetHolds[s.SetHold].Users > 1);
    util::log::Write("Pose: take #%d (%s): %s; %s%s%s %s", s.Id, ShortName(s.Template), s.GiveBackLine, shared ?
      "its hold on " : "", Its(s), s.Home, shared ? "given up" : "let go");
    s.GiveBackLine[0] = 0;
  }

  void StepGivingBack(Spawn& s, ULONGLONG now)
  {
    if (!StillMade(s))
    {
      GoneNow(s, "while it was given back");
      return;
    }
    // A look kind's, dressed by the tools: his own look put back first (not through a loading screen), then his place
    // from the next step (design A section 5); LookBackText says how in the end line
    if (s.LookByTools && !s.LookBackDone)
    {
      if (util::hooks::LoadScreenShown())
      {
        Say(s, "Being given back (a loading screen is up: waiting for it)...");
        return;
      }
      Say(s, "Being given back: his own look first...");
      LookBack(s, now);
      return;
    }
    // (a look kind's not moved yet: nothing to teleport)
    if (s.Look >= 0 && s.Teleports == 0 && s.GiveBacks == 0)
    {
      EndGiveBack(s, "Given back as the game had it (he wasn't moved)%s", s.LookBackText);
      return;
    }
    if (s.GiveBacks > 0)
    {
      float place[3];
      if (CharacterPlace(s.Server, place))
      {
        float dx = place[0] - s.OriginPlace[0], dz = place[2] - s.OriginPlace[2];
        float off = sqrtf(dx * dx + dz * dz), dy = place[1] - s.OriginPlace[1];
        if (off <= StayHorizontal && dy >= -StayBelow && dy <= StayAbove)
        {
          EndGiveBack(s, "Given back where the game had it (%.2f m off)%s", sqrtf(off * off + dy * dy), s.LookBackText);
          return;
        }
        if (s.GiveBacks >= MaxTeleports)
        {
          EndGiveBack(s, "Given back, but it's %.1f m from where it was (it fell, or was pushed out of something solid)%s",
            sqrtf(off * off + dy * dy), s.LookBackText);
          return;
        }
      }
      else if (s.GiveBacks >= MaxTeleports)
      {
        EndGiveBack(s, "Given back (its place couldn't be read after it)%s", s.LookBackText);
        return;
      }
    }
    if (util::hooks::LoadScreenShown())
    {
      Say(s, "Being given back (a loading screen is up: waiting for it)...");
      return;   // (nothing teleported during a load)
    }
    if (!s.OriginOk || !CallTeleport(s.Server, s.Origin))
    {
      if (s.GiveBacks > 0)
        EndGiveBack(s, "It was put back %d time%s but the game's teleport couldn't be called again: left to the game where it "
          "is now%s", s.GiveBacks, s.GiveBacks == 1 ? "" : "s", s.LookBackText);
      else
        EndGiveBack(s, "It couldn't be put back (the game's teleport couldn't be called): left to the game where it was put%s",
          s.LookBackText);
      return;
    }
    ++s.GiveBacks;
    s.GiveBackAt = now;
    Say(s, "Being given back where the game had it (try %d)...", s.GiveBacks);
    util::log::Write("Pose: take #%d (%s): given back to %.2f %.2f %.2f (where the game had it), try %d of %d", s.Id,
      ShortName(s.Template), s.OriginPlace[0], s.OriginPlace[1], s.OriginPlace[2], s.GiveBacks, MaxTeleports);
  }

  bool Due(Spawn const& s, ULONGLONG now)
  {
    switch (s.State)
    {
    case pose_spawn::State_Asking:
    case pose_spawn::State_Making:
      return true;
    case pose_spawn::State_Placing:
      return s.Teleports == 0 || now - s.TeleportAt >= CheckAfterMs;
    case pose_spawn::State_Placed:
      return now - s.CheckedAt >= PlacedEveryMs;
    case pose_spawn::State_Found:
      return true;
    case pose_spawn::State_GivingBack:
      return s.GiveBacks == 0 || now - s.GiveBackAt >= CheckAfterMs;
    default:
      return false;
    }
  }

  void Step(Spawn& s, ULONGLONG now)
  {
    switch (s.State)
    {
    case pose_spawn::State_Asking:
      StepAsking(s, now);
      break;
    case pose_spawn::State_Making:
      StepMaking(s, now);
      break;
    case pose_spawn::State_Placing:
      StepPlacing(s, now);
      break;
    case pose_spawn::State_Placed:
      StepPlaced(s, now);
      break;
    case pose_spawn::State_Found:
      StepFound(s, now);
      break;
    case pose_spawn::State_GivingBack:
      StepGivingBack(s, now);
      break;
    default:
      break;
    }
  }

  // (under g_Mutex) Why each queued lone kind waits, read every LoneWaitsEveryMs by the server's thread (ReadLoneWaits)
  struct LoneWaiting
  {
    int Lone, Why;
    char Text[300];
  };
  std::vector<LoneWaiting> g_LoneWaits;
  ULONGLONG g_LoneWaitsAt = 0;   // 0: read at the next update
  LoneWaiting const* LoneWaitOf(int lone)
  {
    for (LoneWaiting const& w : g_LoneWaits)
      if (w.Lone == lone)
        return &w;
    return nullptr;
  }
  void ReadLoneWaits(ULONGLONG now)
  {
    std::vector<LoneWaiting> waits;
    {
      std::lock_guard<std::mutex> lock(g_Mutex);
      bool due = !g_LoneWaitsAt || Since(now, g_LoneWaitsAt) >= LoneWaitsEveryMs;
      for (Spawn const& s : g_Spawns)
        if (s.State == pose_spawn::State_Queued && s.Lone >= 0 && std::none_of(waits.begin(), waits.end(),
            [&s](LoneWaiting const& w) { return w.Lone == s.Lone; }))
        {
          waits.push_back({ s.Lone, Wait_None, "" });
          due = due || !LoneWaitOf(s.Lone);
        }
      if (waits.empty())
        g_LoneWaits.clear();
      if (waits.empty() || !due)
        return;
    }
    for (LoneWaiting& w : waits)
      w.Why = LoneWait(w.Lone, w.Text, sizeof(w.Text));
    std::lock_guard<std::mutex> lock(g_Mutex);
    g_LoneWaits.swap(waits);
    g_LoneWaitsAt = now;
  }

  // ahead: the ones made before a queued one
  void InfoOf(Spawn const& s, pose_spawn::Info& out, int ahead)
  {
    out = pose_spawn::Info{};
    out.Id = s.Id;
    out.State = s.State;
    strncpy_s(out.Template, s.Template, _TRUNCATE);
    strncpy_s(out.Message, s.Message, _TRUNCATE);
    out.Server = s.State == pose_spawn::State_Placing || s.State == pose_spawn::State_Placed ? s.Server : 0;
    memcpy(out.Wanted, s.Wanted, sizeof(out.Wanted));
    memcpy(out.Place, s.Place, sizeof(out.Place));
    out.AskedAt = s.AskedAt;
    out.PlacedAt = s.PlacedAt;
    out.Stasis = s.Stasis;
    out.Ready = s.Ready;
    out.Taken = s.Take;
    out.Alive = s.Take && s.StandIn && !s.Destroyed;
    memcpy(out.Origin, s.OriginPlace, sizeof(out.Origin));
    strncpy_s(out.Home, s.Home, _TRUNCATE);
    out.Control = s.Control;
    out.LookState = s.LookState;
    out.LookByTools = s.LookByTools;
    out.NoAi = s.NoAi;
    bool inMemory = s.Lone >= 0 && s.Lone < pose_spawn_catalog::LoneCount && pose_spawn_catalog::Lones[s.Lone].InMemory;
    if (s.State == pose_spawn::State_Queued)
    {
      out.QueuedAhead = ahead;
      LoneWaiting const* wait = s.Lone >= 0 ? LoneWaitOf(s.Lone) : nullptr;
      if (wait && wait->Why != Wait_None)
        _snprintf_s(out.Message, sizeof(out.Message), _TRUNCATE, "Queued (%d ahead): %s", ahead, wait->Text);
      else
        _snprintf_s(out.Message, sizeof(out.Message), _TRUNCATE, "Queued (%d ahead): its %s when it starts; they are made one at "
          "a time (the game's spawner and the client match need it)", ahead, s.Lone < 0 ? "zone or set is held" : inMemory ?
          "template is lent" : "bundle is asked for");
    }
    if (s.Look >= 0 && s.Look < pose_spawn_catalog::LookCount && (s.LookState == pose_spawn::Look_Dressing ||
        s.LookState == pose_spawn::Look_On || s.LookState == pose_spawn::Look_Worn || s.LookState == pose_spawn::Look_Left ||
        s.LookState == pose_spawn::Look_Waiting))
      strncpy_s(out.Look, pose_spawn_catalog::Looks[s.Look].Ccd, _TRUNCATE);
    // (a lone spawn's: its bundle held while it lives; once it ended, what its bundle does: pose_lone's own order)
    out.Lone = s.Lone;
    pose_lone::BundleInfo b;
    if (s.Lone >= 0 && s.LoneHandle && (s.State == pose_spawn::State_Placing || s.State == pose_spawn::State_Placed))
    {
      size_t used = strlen(out.Message);
      _snprintf_s(out.Message + used, sizeof(out.Message) - used, _TRUNCATE, inMemory ? "; its template lent from memory" :
        "; its bundle held while it lives");
    }
    else if (inMemory)
    {
      // (no bundle: its lend put back once its character is gone)
      if (s.LoneHandle && Ended(s.State) && pose_lone::BundleNow(s.LoneHandle, b, s.Id) && b.State ==
          pose_lone::Bundle_In)
      {
        size_t used = strlen(out.Message);
        _snprintf_s(out.Message + used, sizeof(out.Message) - used, _TRUNCATE, "%sits template is put back once nothing made "
          "from it is left", !strcmp(s.Message, "Removed") ? ": " : "; ");
      }
    }
    else if (s.Lone >= 0 && s.LoneHandle && Ended(s.State) && pose_lone::BundleNow(s.LoneHandle, b, s.Id))
    {
      size_t used = strlen(out.Message);
      bool removed = !strcmp(s.Message, "Removed");
      // (kept till the level unloads: worded by what it still waits for, BundleInfo::KeptTill; its count "or more" when a
      // sharer's, or those that couldn't be watched, aren't counted)
      if (b.KeepToUnload)
      {
        char left[64] = "";
        if (b.Watched)
          sprintf_s(left, " and nothing made from it is left (%d%s left)", b.Watched, b.NotAllWatched ? " or more" : "");
        _snprintf_s(out.Message + used, sizeof(out.Message) - used, _TRUNCATE, "%sits bundle is kept till %s%s", removed ?
          ": " : "; ", b.KeptTill ? b.KeptTill : "the level is reloaded or left", left);
      }
      else if (b.State == pose_lone::Bundle_Gone || (b.State == pose_lone::Bundle_Failed && !b.Lent && !b.Watched))
        _snprintf_s(out.Message + used, sizeof(out.Message) - used, _TRUNCATE, "%s", removed ? ": its bundle let go" :
          b.State == pose_lone::Bundle_Gone ? " (its bundle let go)" : "");
      else if (b.State != pose_lone::Bundle_Lost)
      {
        // (not kept: it waits only for the watched ones, so their count alone, none when none is left. Kept before: more may
        // be left than are watched, so worded by the watched ones)
        char left[48] = "";
        if (b.Watched && b.NotAllWatched)
          sprintf_s(left, " (%d watched left)", b.Watched);
        else if (b.Watched)
          sprintf_s(left, " (%d left)", b.Watched);
        _snprintf_s(out.Message + used, sizeof(out.Message) - used, _TRUNCATE, "%sits bundle is let go once %s%s", removed ?
          ": " : "; ", b.NotAllWatched ? "the watched ones made from it are gone" : "nothing made from it is left", left);
      }
    }
  }

  // Under g_Mutex (the server's thread): the last MaxEndedKept ended ones kept, the older ones gone from the list once the
  // menu had EndedShownMs to let go of them
  void Trim(ULONGLONG now)
  {
    size_t over = 0;
    for (Spawn& s : g_Spawns)
      if (Ended(s.State) && !s.HoldsLeft)
      {
        s.EndedAt = s.EndedAt ? s.EndedAt : now;
        ++over;
      }
    over -= (std::min)(over, MaxEndedKept);
    if (over)
      g_Spawns.erase(std::remove_if(g_Spawns.begin(), g_Spawns.end(), [&over, now](Spawn const& s) {
        bool goes = over && Ended(s.State) && !s.HoldsLeft && Since(now, s.EndedAt) >= EndedShownMs;
        over -= goes;
        return goes; }), g_Spawns.end());
  }

  // ---- The queue: one made at a time, the others holding nothing till they start

  unsigned long long QueueCommitNow()
  {
    MEMORYSTATUSEX m = {};
    m.dwLength = sizeof(m);
    return GlobalMemoryStatusEx(&m) ? m.ullAvailPageFile : ~0ull;
  }
  unsigned long long (*g_QueueCommit)() = QueueCommitNow;

  struct QueueReads
  {
    unsigned long long Commit;
    bool JobsRead;
    int Jobs, JobRoom;
    pose_limits::Shown Ai;
  };
  QueueReads ReadQueue()
  {
    QueueReads r = {};
    r.Commit = g_QueueCommit();
    r.JobsRead = util::hooks::JobQueueNow(r.Jobs, r.JobRoom);
    pose_limits::ShownNow(r.Ai);
    return r;
  }
  // Why one waits now. A take has the game make its own people there: not at its AI players' cap. Without the AI player
  // hooks none can be made with no AI player on purpose: not in the reserve
  int WaitOf(Spawn const& s, QueueReads const& r)
  {
    if (r.Commit < QueueCommitFloor)
      return Wait_Memory;
    if (r.JobsRead && r.Jobs > r.JobRoom / 2)
      return Wait_Jobs;
    if (s.Take && r.Ai.Read && r.Ai.Count >= r.Ai.Cap)
      return Wait_TakeAtCap;
    if (!s.Take && r.Ai.Read && r.Ai.Count + 1 > r.Ai.Cap - pose_limits::AiReserve && !util::hooks::AiHooksOn())
      return Wait_Reserve;
    return Wait_None;
  }
  void WaitText(int why, QueueReads const& r, char* out, size_t size)
  {
    if (why == Wait_Memory)
      _snprintf_s(out, size, _TRUNCATE, "Waiting: Windows' memory left for the game is low (%.1f GB); the queue goes on above "
        "2 GB", r.Commit / 1073741824.0);
    else if (why == Wait_Jobs)
      _snprintf_s(out, size, _TRUNCATE, "Waiting: the game's job queue is more than half full (%d of %d)", r.Jobs, r.JobRoom);
    else if (why == Wait_TakeAtCap)
      _snprintf_s(out, size, _TRUNCATE, "Waiting: the game is at its player cap (%d of %d, Faith counted): a take now could "
        "make the game's own people there with no AI and use up their spawners", r.Ai.Count, r.Ai.Cap);
    else if (why == Wait_Reserve)
      _snprintf_s(out, size, _TRUNCATE, "Waiting: the game has %d players of its cap %d (Faith counted), and %d are kept for its own "
        "(the tools can't make one with no AI on purpose here; see CT.log)", r.Ai.Count, r.Ai.Cap, pose_limits::AiReserve);
    else if (size)
      out[0] = 0;
  }

  // (under g_Mutex) The one started last, and why the queue waits (a lone kind's own wait: which)
  int g_LastStarted = 0, g_QueueWait = Wait_None, g_QueueWaitLone = -1;
  QueueReads g_QueueWaitReads = {};

  // Under g_Mutex: none on its way, and the last one's client copy said by the menu, or in place for ClientSaidWaitMs
  bool LaneFree(ULONGLONG now)
  {
    for (Spawn const& s : g_Spawns)
      if (OnItsWay(s.State))
        return false;
    Spawn const* last = SpawnOf(g_LastStarted);
    return !last || last->State != pose_spawn::State_Placed || last->ClientSaid ||
      Since(now, last->PlacedAt) >= ClientSaidWaitMs;
  }

  // Under g_Mutex: what it was asked with (its zone, set or mission's world) held as it starts; false: why (nothing held).
  // users: its mission's world's spawns
  bool StartHolds(Spawn& s, char* why, size_t size, int* users)
  {
    if (s.Take)
    {
      if (s.Zone[0])
      {
        s.ZoneHold = HoldZone(s.Zone, s.ZoneLayer);
        if (s.ZoneHold < 0)
          ZonesFullText(why, size);
        return s.ZoneHold >= 0;
      }
      // (a story place's: its camera trigger chosen by the server's update, ChooseTrigger, then held in by its write-back)
      if (s.Story)
        return true;
      s.SetHold = HoldSet(s.SetFlags, s.Group);
      if (s.SetHold < 0)
        strncpy_s(why, size, "Its set couldn't be held in (see CT.log)", _TRUNCATE);
      return s.SetHold >= 0;
    }
    // Asked with no zone while a zone its kind lives in is held for another spawn (one zone feeds several kinds): that
    // hold shared, as its spawner is likely there, so the zone stays in while either lives. First a held zone its catalog
    // entry lists, then (a kind the catalog doesn't have) the zone a live spawn of its own template holds.
    pose_spawn_catalog::Entry const* sharedEntry = nullptr;   // (its zones' other holds shared too, below)
    char zone[sizeof(s.Zone)];
    strcpy_s(zone, s.Zone);
    int layer = s.ZoneLayer;
    bool plain = s.World < 0 && s.Lone < 0;
    for (int e = 0; plain && e < pose_spawn_catalog::Count && !zone[0]; ++e)
    {
      pose_spawn_catalog::Entry const& entry = pose_spawn_catalog::Entries[e];
      if (entry.Group != pose_spawn_catalog::Group_Zone || _stricmp(entry.Name, s.Template))
        continue;
      sharedEntry = &entry;
      for (int z = 0; z < entry.ZoneCount && !zone[0]; ++z)
        for (int k = 0; k < pose_zones::MaxZones; ++k)
          if (g_ZoneHolds[k].Users > 0 && g_ZoneHolds[k].Layer == pose_zones::Layer_Props &&
              !strcmp(g_ZoneHolds[k].Zone, entry.Zones[z].Zone))
          {
            strcpy_s(zone, g_ZoneHolds[k].Zone);
            layer = g_ZoneHolds[k].Layer;
            break;
          }
    }
    if (plain && !zone[0])
      for (Spawn const& other : g_Spawns)
        if (!Ended(other.State) && other.ZoneHold >= 0 && !_stricmp(other.Template, s.Template))
        {
          strcpy_s(zone, other.Zone);
          layer = other.ZoneLayer;
          break;
        }
    if (zone[0])
    {
      s.ZoneHold = HoldZone(zone, layer);
      if (s.ZoneHold < 0)
      {
        ZonesFullText(why, size);
        return false;
      }
      strcpy_s(s.Zone, zone);
      s.ZoneLayer = layer;
      // ... and every other held zone its kind lives in (which one its spawner is in isn't known till it's made): each
      // shared (no new zone asked for), let go with it
      if (sharedEntry)
        for (int z = 0; z < sharedEntry->ZoneCount; ++z)
          for (int k = 0; k < pose_zones::MaxZones; ++k)
            if (k != s.ZoneHold && !s.SharedHolds[k] && g_ZoneHolds[k].Users > 0 &&
                g_ZoneHolds[k].Layer == pose_zones::Layer_Props && !strcmp(g_ZoneHolds[k].Zone, sharedEntry->Zones[z].Zone))
            {
              ++g_ZoneHolds[k].Users;
              s.SharedHolds[k] = true;
            }
    }
    // (its mission's world wanted while it lives: replay_assetlog brings it in once its gates pass; LetZonesGo lets go)
    if (s.World >= 0)
    {
      *users = replay_assetlog::WantPoseWorld(pose_spawn_catalog::Worlds[s.World].Mission, true, &s.WorldCycle);
      if (*users <= 0)
      {
        strncpy_s(why, size, "That mission's world couldn't be wanted (see CT.log)", _TRUNCATE);
        return false;
      }
      s.WorldUser = true;
    }
    return true;
  }

  // Under g_Mutex: its holds made (StartHolds), it's asked for from now on
  void StartAsking(Spawn& s, ULONGLONG now, int users)
  {
    s.State = pose_spawn::State_Asking;
    s.AskedAt = now;
    g_LastStarted = s.Id;
    g_LoneWaitsAt = 0;
    if (s.Take)
    {
      bool viaZone = s.Zone[0] != 0;
      if (s.Story)
        Say(s, "Choosing its place's camera trigger...");
      else
        Say(s, viaZone ? "Bringing its zone %s in..." : "Bringing its %s in...", viaZone ? s.Zone : s.Home);
      char lookText[160] = "";
      if (s.Look >= 0)
        _snprintf_s(lookText, sizeof(lookText), _TRUNCATE, "; then dressed in %s by %s (the game's own look entity)",
          pose_spawn_catalog::Looks[s.Look].Ccd, pose_spawn_catalog::Looks[s.Look].Entity);
      if (s.Story)
        util::log::Write("Pose: take #%d asked: %s, its feet at %.2f %.2f %.2f, facing %.2f %.2f; the game's own from %s (a "
          "story place: its camera trigger chosen now%s)%s", s.Id, s.Template, s.Wanted[0], s.Wanted[1], s.Wanted[2],
          s.Facing[0], s.Facing[1], s.Home, s.StoryOff ? "; one the story has off may be switched on: story-wrong" : "",
          lookText);
      else
        util::log::Write("Pose: take #%d asked: %s, its feet at %.2f %.2f %.2f, facing %.2f %.2f; the game's own from its %s, "
          "brought in and held", s.Id, s.Template, s.Wanted[0], s.Wanted[1], s.Wanted[2], s.Facing[0], s.Facing[1], s.Home);
      return;
    }
    pose_spawn_catalog::LoneKind const* lone = s.Lone >= 0 ? &pose_spawn_catalog::Lones[pose_lone::LoadRow(s.Lone)] : nullptr;
    s.LoneQueueSince = 0;
    if (s.World >= 0)
      Say(s, "Asking for %s' world...", pose_spawn_catalog::Worlds[s.World].Mission);
    else if (lone && lone->InMemory)
      Say(s, "Taking its template from the heli drop...");
    else if (lone)
      Say(s, "Asking for its bundle %s...", lone->Label);
    else
      Say(s, "Looking for a spawner of it...");
    int shared = (int)s.SharedHolds.count();
    char sharedText[64] = "";
    if (shared)
      sprintf_s(sharedText, " (and %d more held zone%s of its kind)", shared, shared == 1 ? "" : "s");
    char worldText[160] = "";
    if (s.World >= 0)
      _snprintf_s(worldText, sizeof(worldText), _TRUNCATE, "; from %s' world, wanted while it lives (%d spawn%s want%s it; its "
        "want's cycle %d)", pose_spawn_catalog::Worlds[s.World].Mission, users, users == 1 ? "" : "s", users == 1 ? "s" : "",
        s.WorldCycle);
    char loneText[320] = "";
    if (lone)
    {
      char donor[96] = "";
      for (int d = 0; d < lone->DonorCount; ++d)
        if (!strstr(donor, ShortName(lone->Donors[d].Template)))
        {
          size_t used = strlen(donor);
          _snprintf_s(donor + used, sizeof(donor) - used, _TRUNCATE, "%s%s", used ? " or " : "", ShortName(lone->Donors[d].Template));
        }
      if (lone->InMemory)
        _snprintf_s(loneText, sizeof(loneText), _TRUNCATE, "; its template from memory (the city alert's heli drop's own), lent "
          "to a donor spawner (%s) of the same sub-level", donor);
      else
        _snprintf_s(loneText, sizeof(loneText), _TRUNCATE, "; from its own bundle %s (%.1f MB), loaded by itself, its template "
          "lent to a heli-drop %s spawner (%s)", lone->Bundle, lone->MiB, lone->DonorWord, donor);
    }
    util::log::Write("Pose: spawn #%d asked: %s, its feet at %.2f %.2f %.2f, facing %.2f %.2f%s%s%s%s%s", s.Id, s.Template,
      s.Wanted[0], s.Wanted[1], s.Wanted[2], s.Facing[0], s.Facing[1], s.Zone[0] ? "; its zone brought in and held: " : "",
      s.Zone, sharedText, worldText, loneText);
  }

  // Under g_Mutex: one asked by the menu, started now or queued: its id, 0 refused (why)
  int StartOrQueue(Spawn& s, char* why, size_t size)
  {
    ULONGLONG now = GetTickCount64();
    int ahead = 0;
    for (Spawn const& o : g_Spawns)
      ahead += o.State == pose_spawn::State_Queued || OnItsWay(o.State);
    if (!ahead && LaneFree(now) && WaitOf(s, ReadQueue()) == Wait_None)
    {
      int users = 0;
      if (!StartHolds(s, why, size, &users))
        return 0;
      s.Id = g_NextId++;
      StartAsking(s, now, users);
    }
    else
    {
      s.Id = g_NextId++;
      s.State = pose_spawn::State_Queued;
      s.AskedAt = now;
      util::log::Write("Pose: %s #%d queued (%d ahead): %s, its feet at %.2f %.2f %.2f", WhatOf(s), s.Id, ahead, s.Template,
        s.Wanted[0], s.Wanted[1], s.Wanted[2]);
    }
    g_Spawns.push_back(s);
    return s.Id;
  }

  // Under g_Mutex (the server's thread), the server with no level: those queued, asked for or being made ended (takes too);
  // the ones with a character end by their own steps, as it was destroyed with the level
  void EndUnmade()
  {
    int queued = 0, asked = 0;
    for (Spawn& s : g_Spawns)
    {
      bool waits = s.State == pose_spawn::State_Queued;
      if (!waits && s.State != pose_spawn::State_Asking && s.State != pose_spawn::State_Making)
        continue;
      ++s.Version;
      if (s.StandIn)
        util::hooks::RemoveStandIn(s.StandIn);
      s.State = pose_spawn::State_Failed;
      Say(s, waits ? "The level was unloaded before it was started: ask for it again in the next one" :
        "The level was unloaded before it was made: ask for it again in the next one");
      LetZonesGo(s);
      ++(waits ? queued : asked);
    }
    if (queued + asked)
      util::log::Write("Pose: the level was unloaded: %d queued and %d asked for or being made given up", queued, asked);
  }

  // Under g_Mutex (the server's thread): the oldest queued one that needn't wait started once the last one is done; a
  // loading screen ends them all
  void ServeQueue(ULONGLONG now)
  {
    g_QueueWait = Wait_None;
    auto queued = [](Spawn const& s) { return s.State == pose_spawn::State_Queued; };
    int waiting = (int)std::count_if(g_Spawns.begin(), g_Spawns.end(), queued);
    if (waiting && util::hooks::LoadScreenShown())
    {
      for (Spawn& s : g_Spawns)
        if (queued(s))
        {
          s.State = pose_spawn::State_Failed;
          Say(s, "A loading screen came before it was started: ask for it again after it");
        }
      util::log::Write("Pose: %d queued given up: a loading screen came before they were started", waiting);
      return;
    }
    if (QuitStored() || !waiting || !LaneFree(now))
      return;
    QueueReads reads = ReadQueue();
    for (Spawn& s : g_Spawns)
    {
      int wait = queued(s) ? WaitOf(s, reads) : Wait_None;
      // (a lone kind's own wait: not read yet, it waits too)
      if (queued(s) && wait == Wait_None && s.Lone >= 0)
        wait = LoneWaitOf(s.Lone) ? LoneWaitOf(s.Lone)->Why : Wait_Bundle;
      if (wait != Wait_None && g_QueueWait == Wait_None)
      {
        g_QueueWait = wait;
        g_QueueWaitReads = reads;
        g_QueueWaitLone = s.Lone;
      }
      if (!queued(s) || wait != Wait_None)
        continue;
      char why[256] = "";
      int users = 0;
      if (StartHolds(s, why, sizeof(why), &users))
        StartAsking(s, now, users);
      else
        Fail(s, false, "%s", why);
      g_QueueWait = Wait_None;
      return;
    }
  }

  // ---- Diagnostics ([Debug] Diagnostics on; reads only; server thread). The save manager, its agents' vector, the
  // SpawnEntitySaveAgent vtable, the AI players' manager and the ghost table [read in image]
  const __int64 SaveManagerRva = 0x210BEC8, SaveAgentsRva = 0x210BEE8, SaveAgentVTableRva = 0x1B58680;
  const __int64 AiPlayersGlobalRva = 0x253D670, GhostTableRva = 0x2409A08;
  struct DiagCode
  {
    __int64 Rva;
    BYTE Bytes[40];
    size_t Size;
  };
  const DiagCode SaveCodes[] = {
    { 0x334515F, { 0x48, 0x8D, 0x0D, 0x62, 0x6D, 0xDC, 0xFE, 0xE8, 0x05, 0xBB, 0x07, 0x00 }, 12 },
    { 0x33C0C86, { 0x48, 0x8B, 0x49, 0x08, 0x48, 0x85, 0xC9, 0x74, 0x7C, 0x83, 0x79, 0x20, 0x00 }, 13 },
    { 0x33BA4C2, { 0x48, 0x8B, 0x1D, 0x1F, 0x1A, 0xD5, 0xFE, 0x4C, 0x8B, 0x35, 0x20, 0x1A, 0xD5, 0xFE }, 14 },
    { 0x33C4FE3, { 0x48, 0x8D, 0x05, 0x96, 0x36, 0x79, 0xFE }, 7 },
  };
  const DiagCode AiCodes[] = {
    { 0x3387A42, { 0x48, 0x8B, 0x05, 0x27, 0x5C, 0x1B, 0xFF, 0xC6, 0x44, 0x24, 0x20, 0x00, 0x41, 0x89, 0xD9, 0x31, 0xD2, 0x41,
      0xB8, 0x0F, 0xA2, 0xFF, 0xE6, 0x48, 0x8B, 0x48, 0x68, 0x45, 0x8D, 0x80, 0xF0, 0x5E, 0x00, 0x19, 0xE8, 0x47, 0x44, 0xFC,
      0xFF }, 39 },
    { 0x334BF0C, { 0x8B, 0x49, 0x10, 0x2B, 0x8E, 0x10, 0x09, 0x00, 0x00, 0x48, 0x8B, 0x86, 0x70, 0x02, 0x00, 0x00, 0x48, 0x2B,
      0x86, 0x68, 0x02, 0x00, 0x00, 0x48, 0xC1, 0xF8, 0x03, 0x39, 0xC8, 0x72, 0x07, 0x31, 0xC0 }, 33 },
  };
  // Its request's other reads: the 5th argument that skips the cap's test, and the AI kinds that ask for no player
  const DiagCode AiLimitCodes[] = {
    { 0x334BEDD, { 0x0F, 0xB6, 0xBC, 0x24, 0x90, 0x00, 0x00, 0x00, 0x40, 0x84, 0xFF, 0x74, 0x22 }, 13 },
    { 0x33879DF, { 0x8D, 0x47, 0xFE, 0x83, 0xF8, 0x01, 0x0F, 0x86, 0xED, 0x00, 0x00, 0x00, 0x85, 0xFF, 0x75, 0x1A }, 16 },
  };
  // The 13 female side-mission givers' set spawners [read in data], by their data's place (+ 0x50), 0.1 m on each axis
  struct BirthPlace
  {
    char const* Set;
    int Index;
    float X, Y, Z;
  };
  const BirthPlace BirthPlaces[] = { { "Anc_Area02", 3, 381.0f, 74.4f, 208.9f }, { "Anc_Area02", 7, 213.3f, 79.4f, 250.5f },
    { "Anc_Area03", 2, 386.3f, 62.0f, 88.6f }, { "Anc_Area03", 3, 528.8f, 64.0f, 56.1f }, { "Anc_Area03", 5, 575.0f, 73.0f, 23.5f },
    { "Ct_Dreams", 3, -488.1f, 59.7f, 471.7f }, { "Dt_Area01", 5, -173.2f, 66.6f, 427.2f },
    { "Dt_Area02", 1, -514.4f, 53.6f, 329.0f }, { "Dt_Area02", 6, -565.4f, 65.2f, 323.4f },
    { "Dt_Area02", 13, -511.7f, 60.2f, 227.1f }, { "Dt_Area03", 2, -353.9f, 70.4f, 158.4f },
    { "Dt_Area06", 3, -174.1f, 65.5f, 14.8f }, { "Dt_Area06", 6, -99.9f, 45.8f, -2.9f } };
  const float BirthSlack = 0.1f;
  // Drone Works' spawners of route W (#11 aimale_scientist_01, #58 aifemale_scientist_01, #76 protectordummy [read in
  // data]), by their data's place, 0.1 m on each axis
  const BirthPlace DronePlaces[] = { { "Drone Works", 11, -614.7f, 65.4f, 322.3f }, { "Drone Works", 58, -615.7f, 65.4f, 323.4f },
    { "Drone Works", 76, -618.8f, 75.7f, 322.8f } };
  // SpawnerBorn's lock-free notes (written on the constructor's thread, read on the server's): each slot claimed by
  // compare-exchange, free, being written, ready, being read, free again
  enum { BornFree = 0, BornWriting, BornReady, BornReading };
  struct BornNote
  {
    std::atomic<int> State;
    __int64 Spawner;
    int Place;
    int Was2A6, Was108;
  };
  const int MaxBornNotes = 16;
  BornNote g_Born[MaxBornNotes];
  std::atomic<bool> g_BirthWatch{ false };   // (Diagnostics on: set by the server's update)
  // The server's thread's own
  bool g_DiagLevelLogged = false, g_DiagSawLoading = false;
  int g_DiagSaveCode = -1;
  __int64 g_DiagJob = 0;
  int g_DiagJobsQuiet = 0;   // (save jobs with none of the Pose window's characters live: said with the next line)
  std::vector<std::pair<__int64, __int64>> g_DiagSeen;   // (Drone Works' spawners noted: each with its owner, + 0x28)
  ULONGLONG g_DiagDroneAt = 0, g_DiagPoolsAt = 0;

  bool CodeAsKnown(DiagCode const* codes, int count)
  {
    __int64 base = (__int64)g_gameHandle;
    for (int i = 0; i < count; ++i)
    {
      __try
      {
        if (memcmp((void const*)(base + codes[i].Rva), codes[i].Bytes, codes[i].Size))
          return false;
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        return false;
      }
    }
    return true;
  }
  bool ReadQ(__int64 at, __int64& out)
  {
    __try
    {
      out = at >= 0x10000 ? *(__int64 const*)at : 0;
      return at >= 0x10000;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      out = 0;
      return false;
    }
  }
  bool ReadD(__int64 at, unsigned& out)
  {
    __try
    {
      out = at >= 0x10000 ? *(unsigned const*)at : 0;
      return at >= 0x10000;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      out = 0;
      return false;
    }
  }
  bool ReadB(__int64 at, BYTE& out)
  {
    __try
    {
      out = at >= 0x10000 ? *(BYTE const*)at : 0;
      return at >= 0x10000;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      out = 0;
      return false;
    }
  }
  bool ReadPlace(__int64 data, float* place)
  {
    __try
    {
      if (data < 0x10000)
        return false;
      memcpy(place, (void const*)(data + 0x50), 3 * sizeof(float));
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }
  // A list's count from its [begin, end) read from the game: 8-byte entries, at most most; compared unsigned
  bool ListCount(__int64 begin, __int64 end, unsigned __int64 most, unsigned __int64& count)
  {
    unsigned __int64 b = (unsigned __int64)begin, e = (unsigned __int64)end;
    count = 0;
    if (e < b || ((e - b) & 7) || (e - b) / 8 > most)
      return false;
    count = (e - b) / 8;
    return true;
  }
  int PlaceOf(BirthPlace const* places, int count, float const* p)
  {
    for (int i = 0; i < count; ++i)
      if (fabsf(p[0] - places[i].X) <= BirthSlack && fabsf(p[1] - places[i].Y) <= BirthSlack &&
          fabsf(p[2] - places[i].Z) <= BirthSlack)
        return i;
    return -1;
  }
  // Seen before (that address with that owner, + 0x28)? Notes it
  bool DiagSeenBefore(__int64 spawner)
  {
    __int64 owner = 0;
    ReadQ(spawner + 0x28, owner);
    for (auto const& seen : g_DiagSeen)
      if (seen.first == spawner && seen.second == owner)
        return true;
    if (g_DiagSeen.size() < 512)
      g_DiagSeen.push_back(std::make_pair(spawner, owner));
    return false;
  }

  // Once a level: the save agents registered (SpawnEntitySaveAgent among them), the AI players' cap, the ghost table
  void DiagnoseLevel()
  {
    __int64 base = (__int64)g_gameHandle;
    if (g_DiagSaveCode < 0)
      g_DiagSaveCode = CodeAsKnown(SaveCodes, (int)_countof(SaveCodes)) ? 1 : 0;
    if (g_DiagSaveCode == 1)
    {
      __int64 begin = 0, end = 0;
      int agents = -1, spawnAgents = 0;
      unsigned __int64 count = 0;
      if (ReadQ(base + SaveAgentsRva, begin) && ReadQ(base + SaveAgentsRva + 8, end) && begin &&
          ListCount(begin, end, 4096, count))
      {
        agents = (int)count;
        for (int i = 0; i < agents; ++i)
        {
          __int64 agent = 0, vtable = 0;
          if (ReadQ(begin + 8 * (__int64)i, agent) && ReadQ(agent, vtable) && vtable == base + SaveAgentVTableRva)
            ++spawnAgents;
        }
      }
      util::log::Write("Pose (diagnostic): the save's agents: %d registered (0x14210BEE8), %d of them SpawnEntitySaveAgent "
        "(vtable 0x141B58680: the agent that writes the spawners' listed characters as SpawnerCreates)", agents, spawnAgents);
    }
    else
      util::log::Write("Pose (diagnostic): the save manager's code isn't as the tools know it (0x14334515F, 0x1433C0C86, "
        "0x1433BA4C2, 0x1433C4FE3): its agents and jobs aren't read");
    if (pose_limits::CodeKnown())
    {
      pose_limits::AiRead ai{};
      if (pose_limits::AiPlayersNow(ai))
        util::log::Write("Pose (diagnostic): the game's players (Faith counted): %d of its cap %d ([mgr + 0x10] %u minus [mgr + "
          "0x910] %u; slot 40 asks for one only when fewer, compared unsigned)", ai.Count, ai.Cap, ai.Total, ai.Reserved);
      else
        util::log::Write("Pose (diagnostic): the game's players: not read (its manager not read, or its list's bounds not "
          "sane: a read torn by the game's own change, or not as known)");
    }
    else
      util::log::Write("Pose (diagnostic): the game's AI player request isn't as the tools know it (0x1433879DF, 0x143387A42, "
        "0x14334BEDD, 0x14334BF0C): its cap isn't read");
    __int64 ghost = 0;
    unsigned g28 = 0, g2c = 0;
    if (ReadQ(base + GhostTableRva, ghost) && ghost && ReadD(ghost + 0x28, g28) && ReadD(ghost + 0x2C, g2c))
      util::log::Write("Pose (diagnostic): the game's network ghost table: %u (MaxGhostCount), %u client to server; how many are "
        "in use isn't read", g28, g2c);
    else
      util::log::Write("Pose (diagnostic): the ghost table [0x142409A08]: null or not read");
  }

  // Every LogEveryMs, once the AI pools' picks of the Pose window's were held back again: each pool theirs are in
  void DiagnosePools()
  {
    static unsigned s_Held[3];
    unsigned held[3];
    util::hooks::PoolPicksHeld(held);
    if (!memcmp(held, s_Held, sizeof(held)))
      return;
    memcpy(s_Held, held, sizeof(held));
    std::vector<std::pair<__int64, int>> spawners;
    {
      std::lock_guard<std::mutex> lock(g_Mutex);
      for (Spawn const& s : g_Spawns)
      {
        if (!s.Server || !s.Spawner || s.NoAi)
          continue;
        auto it = std::find_if(spawners.begin(), spawners.end(), [&s](std::pair<__int64, int> const& p) {
          return p.first == s.Spawner; });
        if (it != spawners.end())
          ++it->second;
        else if (spawners.size() < 64)
          spawners.push_back(std::make_pair(s.Spawner, 1));
      }
    }
    struct Pool
    {
      unsigned Id;
      int Count, Max, Ours;
    };
    std::vector<Pool> pools;
    for (auto const& p : spawners)
    {
      Pool pool = {};
      PoolRoom(p.first, &pool.Count, &pool.Max, &pool.Id);
      auto it = std::find_if(pools.begin(), pools.end(), [&pool](Pool const& o) { return o.Id == pool.Id; });
      if (pool.Id && it != pools.end())
        it->Ours += p.second;
      else if (pool.Id)
      {
        pool.Ours = p.second;
        pools.push_back(pool);
      }
    }
    for (Pool const& p : pools)
      util::log::Write("Pose (diagnostic): AI pool %u: %d of %d (%d the Pose window's); evictions of theirs held back so far: "
        "gate %u, trim %u, other %u", p.Id, p.Count, p.Max, p.Ours, held[0], held[1], held[2]);
  }

  // Each update: a new pending save job: the Pose window's characters listed in spawners whose [+ 0x18] bit 9 is set
  // (the save would write those as SpawnerCreates)
  void DiagnoseSaveJob()
  {
    if (g_DiagSaveCode != 1)
      return;
    __int64 base = (__int64)g_gameHandle;
    __int64 job = 0;
    if (!ReadQ(base + SaveManagerRva + 8, job) || !job)
    {
      g_DiagJob = 0;
      return;
    }
    if (job == g_DiagJob)
      return;
    g_DiagJob = job;
    unsigned field20 = 0;
    bool read20 = ReadD(job + 0x20, field20);
    struct Live
    {
      __int64 Server, Spawner;
      bool Take;
      int World;
    };
    std::vector<Live> live;
    {
      std::lock_guard<std::mutex> lock(g_Mutex);
      for (::Spawn const& s : g_Spawns)
        if (!Ended(s.State) && s.Server && s.Spawner)
          live.push_back({ s.Server, s.Spawner, s.Take, s.World });
    }
    // (none live: counted only; free-roam saves are frequent)
    if (live.empty())
    {
      ++g_DiagJobsQuiet;
      return;
    }
    int quiet = g_DiagJobsQuiet;
    g_DiagJobsQuiet = 0;
    int listedSet = 0, takesSet = 0, spawners = 0, spawnersSet = 0, gone = 0;
    bool world = false;
    std::vector<__int64> read;
    for (Live const& l : live)
    {
      world = world || l.World >= 0;
      // (read only while it's still a spawner: a take keeps its spawner, which may be gone and its memory reused)
      __int64 vtable = 0, begin = 0, end = 0;
      bool spawner = ReadQ(l.Spawner, vtable) && vtable == base + SpawnerVTableRva;
      int bit9 = spawner ? Bit9Of(l.Spawner) : -1;
      if (std::find(read.begin(), read.end(), l.Spawner) == read.end())
      {
        read.push_back(l.Spawner);
        ++(spawner ? spawners : gone);
        spawnersSet += bit9 == 1;
      }
      bool listed = false;
      unsigned __int64 count = 0;
      if (spawner && ReadQ(l.Spawner + 0x148, begin) && ReadQ(l.Spawner + 0x150, end) && begin &&
          ListCount(begin, end, 4096, count))
        for (unsigned __int64 k = 0; k < count && !listed; ++k)
        {
          __int64 c = 0;
          listed = ReadQ(begin + 8 * (__int64)k, c) && c == l.Server;
        }
      if (listed && bit9 == 1)
      {
        ++listedSet;
        takesSet += l.Take;
      }
    }
    util::log::Write("Pose (diagnostic): a save job is pending (0x%I64X, its + 0x20 %s%u): %d of the Pose window's characters "
      "(%d of them takes) are listed in spawners whose [+ 0x18] bit 9 is set (they'd be written as SpawnerCreates); %d "
      "spawners read, %d with bit 9 (%d no longer spawners, not read); a Drone Works world held: %s (%d jobs before it with "
      "none of them live)", job, read20 ? "" : "not read, ", field20, listedSet, takesSet, spawners, spawnersSet, gone,
      world ? "yes" : "no", quiet);
  }

  // Each update: the female givers' set spawners noted at their construction (SpawnerBorn), read again. Each second:
  // Drone Works' three spawners at first sight (a stream-in), their + 0xF4 and + 0x108
  void DiagnoseSpawners(ULONGLONG now)
  {
    for (int i = 0; i < MaxBornNotes; ++i)
    {
      int ready = BornReady;
      if (!g_Born[i].State.compare_exchange_strong(ready, BornReading, std::memory_order_acq_rel))
        continue;
      // (copied, then the slot freed at once)
      __int64 spawner = g_Born[i].Spawner;
      int at = g_Born[i].Place, was2A6 = g_Born[i].Was2A6, was108 = g_Born[i].Was108;
      g_Born[i].State.store(BornFree, std::memory_order_release);
      BirthPlace const& b = BirthPlaces[at];
      BYTE a6 = 0, f108 = 0;
      bool read = ReadB(spawner + 0x2A6, a6) && ReadB(spawner + 0x108, f108);
      char then[64], now2[64];
      if (was2A6 >= 0)
        sprintf_s(then, "+ 0x2A6 %d, + 0x108 %02X", was2A6, was108);
      else
        strcpy_s(then, "not read");
      if (read)
        sprintf_s(now2, "+ 0x2A6 %u, + 0x108 %02X", a6, f108);
      else
        strcpy_s(now2, "not read");
      util::log::Write("Pose (diagnostic): the set spawner 0x%I64X of %s #%d (a side-mission giver's) was made: at its "
        "constructor %s; at the first server update after it (after a loading screen if it was made in one) %s (expected "
        "0 / 0, then 0 / 0x28 [inferred])", spawner, b.Set, b.Index,
        then, now2);
    }
    if (g_DiagDroneAt && now - g_DiagDroneAt < 1000)
      return;
    g_DiagDroneAt = now ? now : 1;
    for (BirthPlace const& d : DronePlaces)
    {
      float place[3] = { d.X, d.Y, d.Z };
      util::hooks::SpawnerHit hits[4];
      int n = util::hooks::LiveSpawnersMatching(nullptr, place, BirthSlack, hits, 4);
      for (int i = 0; i < n; ++i)
      {
        if (DiagSeenBefore(hits[i].Spawner))
          continue;
        unsigned f4 = 0;
        BYTE f108 = 0;
        char fields[64];
        if (ReadD(hits[i].Spawner + 0xF4, f4) && ReadB(hits[i].Spawner + 0x108, f108))
          sprintf_s(fields, "+ 0xF4 %d, + 0x108 %02X", (int)f4, f108);
        else
          strcpy_s(fields, "+ 0xF4 and + 0x108 not read");
        util::log::Write("Pose (diagnostic): %s #%d's spawner 0x%I64X at first sight (in %s): %s", d.Set, d.Index,
          hits[i].Spawner, hits[i].HolderName[0] ? hits[i].HolderName : "a sub-level not read", fields);
      }
    }
  }

  // The kinds whose noted spawners on with room all have a lifetime limit or a linked MaxCount (no plain Spawn offered),
  // each logged once a level while the window watches (server thread)
  std::vector<std::string> g_NoPlainLogged;
  ULONGLONG g_NoPlainAt = 0;
  void LogNoPlainSpawn(ULONGLONG now)
  {
    if (g_NoPlainAt && now - g_NoPlainAt < LogEveryMs)
      return;
    g_NoPlainAt = now ? now : 1;
    if (!util::hooks::SpawnerNotesForPose())
      return;
    static util::hooks::PoseTemplateRoom read[128];
    int n = util::hooks::ListPoseSpawnTemplates(read, 128);
    char line[900] = "";
    int count = 0;
    bool more = false;
    for (int i = 0; i < n; ++i)
    {
      if (read[i].WithRoom <= 0 || read[i].Unlimited > 0 || g_NoPlainLogged.size() >= 256 ||
          std::find(g_NoPlainLogged.begin(), g_NoPlainLogged.end(), read[i].Name) != g_NoPlainLogged.end())
        continue;
      char part[200];
      _snprintf_s(part, sizeof(part), _TRUNCATE, "%s%s (%d on with room: %d with a lifetime limit, %d with a linked or unread "
        "MaxCount)", count ? ", " : "", ShortName(read[i].Name), read[i].WithRoom, read[i].Limited, read[i].Unsure);
      size_t used = strlen(line), add = strlen(part);
      more = used + add >= sizeof(line);
      if (more)
        break;
      memcpy(line + used, part, add + 1);
      g_NoPlainLogged.push_back(read[i].Name);
      ++count;
    }
    if (count)
      util::log::Write("Pose: spawning: no plain Spawn offered for %d kind%s (spawners on with room, none without a lifetime "
        "limit: those are never asked): %s%s", count, count == 1 ? "" : "s", line, more ? ", ... (more at the next pass)" : "");
  }

  // The server's update's Diagnostics (each update while [Debug] Diagnostics is on)
  void Diagnose(ULONGLONG now)
  {
    bool on = util::DiagnosticsOn();
    g_BirthWatch.store(on, std::memory_order_relaxed);
    if (!on)
      return;
    if (util::hooks::LoadScreenShown())
    {
      g_DiagSawLoading = true;   // (a level's notes made afresh after it)
      return;
    }
    if (g_DiagSawLoading || !g_DiagLevelLogged)
    {
      g_DiagSawLoading = false;
      g_DiagLevelLogged = true;
      g_DiagDonors.clear();
      g_DiagKinds.clear();
      g_DiagSeen.clear();
      DiagnoseLevel();
    }
    DiagnoseSaveJob();
    DiagnoseSpawners(now);
    if (now - g_DiagPoolsAt >= LogEveryMs)
    {
      g_DiagPoolsAt = now;
      DiagnosePools();
    }
  }
}

// ---- The game's AI players (PoseSpawn.h)

static std::atomic<int> g_AiCode{ -1 };   // -1 not checked yet, 0 not as known, 1 as known

bool pose_limits::CodeKnown()
{
  if (g_AiCode.load() < 0)
    g_AiCode.store(CodeAsKnown(AiCodes, (int)_countof(AiCodes)) && CodeAsKnown(AiLimitCodes, (int)_countof(AiLimitCodes)));
  return g_AiCode.load() == 1;
}

static bool ReadAiPlayers(__int64 manager, pose_limits::AiRead& out)
{
  __int64 begin = 0, end = 0;
  unsigned __int64 count = 0;
  if (!manager || !ReadD(manager + 0x10, out.Total) || !ReadD(manager + 0x910, out.Reserved) ||
      !ReadQ(manager + 0x268, begin) || !ReadQ(manager + 0x270, end) || out.Total < out.Reserved ||
      out.Total - out.Reserved > 0x7FFFFFFFu || !ListCount(begin, end, out.Total, count))
    return false;
  out.Count = (int)count;
  out.Cap = (int)(out.Total - out.Reserved);
  return true;
}

bool pose_limits::AiPlayersNow(AiRead& out)
{
  __int64 holder = 0, manager = 0;
  return CodeKnown() && ReadQ((__int64)g_gameHandle + AiPlayersGlobalRva, holder) && ReadQ(holder + 0x68, manager) &&
    ReadAiPlayers(manager, out);
}

bool pose_limits::InReserve(__int64 manager)
{
  AiRead ai{};
  return ReadAiPlayers(manager, ai) && ai.Count + 1 > ai.Cap - AiReserve;
}

static SRWLOCK g_LimitsLock = SRWLOCK_INIT;   // (a leaf)
static pose_limits::Shown g_Limits = {};

void pose_limits::ShownNow(Shown& out)
{
  AcquireSRWLockShared(&g_LimitsLock);
  out = g_Limits;
  ReleaseSRWLockShared(&g_LimitsLock);
}

// At the cap or below it again: a line at the change, then at most one in AiLineEveryMs
static void SayAiCap(pose_limits::AiRead const& ai, ULONGLONG now)
{
  const ULONGLONG AiLineEveryMs = 5000;
  static bool s_AtCap = false, s_Said = false;
  static ULONGLONG s_SaidAt = 0;
  static int s_Changes = 0;
  bool atCap = ai.Count >= ai.Cap;
  s_Changes += atCap != s_AtCap;
  s_AtCap = atCap;
  if (s_SaidAt && now - s_SaidAt < AiLineEveryMs)
    return;
  if (atCap != s_Said)
  {
    if (atCap)
      util::log::Write("Players (Faith counted): %d of the game's cap %d (%u minus %u): at the cap (any owner, the game's own "
        "included; %d change%s in the last 5 s)", ai.Count, ai.Cap, ai.Total, ai.Reserved, s_Changes, s_Changes == 1 ? "" : "s");
    else
      util::log::Write("Players (Faith counted): %d of the game's cap %d: below the cap again", ai.Count, ai.Cap);
    s_Said = atCap;
    s_SaidAt = now;
  }
  s_Changes = 0;
}

void pose_limits::ServerUpdate()
{
  const int MostSeen = 59, SaidEvery = 8;   // (characters: the most the game was seen to carry; a line for each 8 more)
  const ULONGLONG CountEveryMs = 500, NotesFreshMs = 5000;
  static int s_ManySaid = 0, s_Peak = 0, s_PeakCap = 0;
  static ULONGLONG s_CountedAt = 0;
  static util::hooks::CharacterCounts s_Counts = {};
  ULONGLONG now = GetTickCount64();
  AiRead ai{};
  bool read = AiPlayersNow(ai);
  if (read)
    SayAiCap(ai, now);
  if (!s_CountedAt || now - s_CountedAt >= CountEveryMs)
  {
    s_CountedAt = now;
    util::hooks::CharactersNow(s_Counts);
    if (!s_Counts.NotedAt || Since(now, s_Counts.NotedAt) > NotesFreshMs)
      s_Counts.Listed = 0;
    int all = s_Counts.Listed + s_Counts.NoAi;
    if (s_Counts.Listed && all > MostSeen && all >= s_ManySaid + SaidEvery)
    {
      s_ManySaid = all;
      util::log::Warning("%d characters are in the spawners' lists (the game's and the tools', plus %d with no AI): more than "
        "the game has been seen to carry (%d). Past 100 the game animates the extra ones in steps", s_Counts.Listed,
        s_Counts.NoAi, MostSeen);
    }
    else if (s_Counts.Listed && all <= MostSeen)
      s_ManySaid = 0;
    if (util::DiagnosticsOn())
    {
      if (util::hooks::LoadScreenShown())
      {
        if (s_Peak)
          util::log::Write("Pose (diagnostic): the most players in use since the last loading screen, Faith counted, the Pose "
            "window's left out: %d (the game's cap %d, %d kept for the game's own)", s_Peak, s_PeakCap, AiReserve);
        s_Peak = 0;
      }
      else if (read && ai.Count - s_Counts.PoseWithAi > s_Peak)
      {
        s_Peak = ai.Count - s_Counts.PoseWithAi;
        s_PeakCap = ai.Cap;
      }
    }
  }
  Shown shown = { read, ai.Count, ai.Cap, s_Counts.Listed, s_Counts.NoAi, s_Counts.Extras, s_Counts.GameFloods };
  AcquireSRWLockExclusive(&g_LimitsLock);
  g_Limits = shown;
  ReleaseSRWLockExclusive(&g_LimitsLock);
}

void pose_spawn::Init()
{
  // (the catalog's character sets against the hooks' table, row by row: a row they disagree on isn't brought in)
  CheckSetModes();
  g_Available = false;
  if (!util::hooks::StandInsKnown())
    strcpy_s(g_Why, "The game's spawners aren't as the tools know them, or not hooked (see CT.log)");
  else if (!faith_outfit::IsAvailable())
    strcpy_s(g_Why, "The server's update isn't hooked (see CT.log: Faith's outfit)");
  else if (!TeleportCodeKnown())
    strcpy_s(g_Why, "The game's teleport isn't as the tools know it");
  else if (!BrainCodeKnown())
    strcpy_s(g_Why, "The game's AI brain isn't as the tools know it");
  else
  {
    g_Teleport = (tTeleport)((__int64)g_gameHandle + TeleportRva);
    g_Available = true;
    g_Why[0] = 0;
  }
  g_RelaxCode = g_Available && RelaxCodeKnown();
  g_TakeAvailable = false;
  if (!g_Available)
    strcpy_s(g_TakeWhy, g_Why);
  else if (!GetTransformKnown())
    strcpy_s(g_TakeWhy, "The game's character transform read isn't as the tools know it (a taken one couldn't be given back)");
  else
  {
    g_TakeAvailable = true;
    g_TakeWhy[0] = 0;
  }
  g_ControlCode = g_TakeAvailable && ControlCodeKnown();
  // The game's own looks (2026-11-29, design A): Birdman (sitting) and Icarus (injected, collision)
  g_LookCode = g_LookBackCode = false;
  g_Apply = nullptr;
  __int64 lookBad = 0, lookBackBad = 0;
  if (!g_TakeAvailable)
    strcpy_s(g_LookWhy, g_TakeWhy);
  else if (!faith_outfit::IsAvailable())
    strcpy_s(g_LookWhy, "The customize entities' hooks aren't in (see CT.log: Faith's outfit)");
  else if ((lookBad = LookCodeKnown()) != 0)
    _snprintf_s(g_LookWhy, sizeof(g_LookWhy), _TRUNCATE, "The game's look code isn't as the tools know it (at 0x%I64X)", lookBad);
  else
  {
    g_LookCode = true;
    g_LookWhy[0] = 0;
  }
  if (g_LookCode && faith_outfit::ArePartsAvailable() && (lookBackBad = LookBackCodeKnown()) == 0)
  {
    g_LookBackCode = true;
    g_Apply = (tApplyCustomization)((__int64)g_gameHandle + ApplyCustomizationRva);
  }
  {
    char kinds[160] = "";
    for (int k = 0; k < pose_spawn_catalog::LookCount; ++k)
    {
      size_t used = strlen(kinds);
      _snprintf_s(kinds + used, sizeof(kinds) - used, _TRUNCATE, "%s%s", k ? ", " : "", LookLabel(k));
    }
    char back[160];
    if (g_LookBackCode)
      strcpy_s(back, "as known (a cleared copy of his spawn's look through applyCustomization)");
    else if (!g_LookCode)
      strcpy_s(back, "not available");
    else if (!faith_outfit::ArePartsAvailable())
      strcpy_s(back, "not available (the applyCustomization hook isn't in: Faith's parts)");
    else
      _snprintf_s(back, sizeof(back), _TRUNCATE, "not available (the game's code at 0x%I64X isn't as the tools know it)",
        lookBackBad);
    if (g_LookCode)
      util::log::Write("Pose: the look kinds (%s): available (the game's own Apply to their look entities); putting Icarus's "
        "own look back: %s", kinds, back);
    else
      util::log::Warning("Pose: the look kinds (%s) not available: %s", kinds, g_LookWhy);
  }
  if (g_TakeAvailable)
    place_hold::Init();
  // (the story's state and the missions' worlds, read only, logged for the story people's guards of a later build)
  if (g_Available)
    story_reads::Init();
  // (a kind's bundle loaded by itself, 2026-11-29: the loader's code but its update's prologue, which ReplayBundles hooked
  // before this; replay_bundles::Available says it was as known)
  if (g_Available)
    pose_lone::Init();
  if (g_TakeAvailable)
    util::log::Write("Pose: taking the game's own: available (its place read as getTransform does; its spawner's "
      "take-control flag %s; the open-world character sets %s)", g_ControlCode ? "as read" : "NOT as read (not read)",
      util::hooks::CharacterSetsAvailable() ? "can be held in" : "can't be held in (their camera triggers' code)");
  else if (g_Available)
    util::log::Warning("Pose: taking the game's own not available: %s", g_TakeWhy);
  if (g_Available)
    util::log::Write("Pose: spawning available (the game's spawners, teleport and AI brain as read; its relax step %s; the "
      "game's auto-despawn checks %s)", g_RelaxCode ? "as read" : "NOT as read: spawns are left as made",
      util::hooks::PoseKeepHooked() ? "hooked: they don't take spawns out" : "NOT hooked: they may take spawns out");
  else
    util::log::Warning("Pose: spawning not available: %s", g_Why);
}

bool pose_spawn::IsAvailable()
{
  return g_Available;
}

char const* pose_spawn::WhyUnavailable()
{
  return g_Why;
}

int pose_spawn::Kinds(Kind* out, int most)
{
  if (!g_Available || !out || most <= 0)
    return 0;
  // (notes built for another owner - the replay, KSEC streets - list the spawners by their data's template: none then,
  // till the next update builds them for this window)
  if (!util::hooks::SpawnerNotesForPose())
    return 0;
  const int MaxRead = 128;
  static util::hooks::PoseTemplateRoom read[MaxRead];   // (the menu's thread only)
  // (WithRoom: only those with no lifetime limit; AutoSpawn and the spawn state bits are read at the ask only)
  int n = util::hooks::ListPoseSpawnTemplates(read, (std::min)(most, MaxRead));
  for (int i = 0; i < n; ++i)
  {
    out[i] = Kind{};
    strncpy_s(out[i].Name, read[i].Name, _TRUNCATE);
    strncpy_s(out[i].Short, ShortName(read[i].Name), _TRUNCATE);
    out[i].Spawners = read[i].Spawners;
    out[i].On = read[i].On;
    out[i].WithRoom = read[i].Unlimited;
    out[i].Limited = read[i].Limited + read[i].Unsure;
    out[i].Unsure = read[i].Unsure;
    out[i].UnlimitedFull = read[i].UnlimitedFull;
    out[i].UnlimitedOff = read[i].UnlimitedOff;
  }
  return n;
}

void pose_spawn::Watch(bool on)
{
  g_MenuWatch.store(on, std::memory_order_relaxed);
}

int pose_spawn::Spawn(char const* templateName, float const* place, float const* facing, char* why, size_t whySize,
  char const* zone, int zoneLayer, char const* world, int lone)
{
  auto refuse = [&](char const* text) {
    if (why && whySize)
      strncpy_s(why, whySize, text, _TRUNCATE);
    return 0;
  };
  if (!g_Available)
    return refuse(g_Why);
  if (!templateName || !templateName[0] || !place || !facing)
    return refuse("No template picked");
  if (util::hooks::IsNoStandInTemplate(templateName))
    return refuse("Faith's own and the runner projections' templates aren't spawned");
  if (!(std::isfinite(place[0]) && std::isfinite(place[1]) && std::isfinite(place[2]) && std::isfinite(facing[0]) &&
        std::isfinite(facing[1])))
    return refuse("The place isn't a number");
  // A mission kind's world (route W): one of the catalog's, its kind one that world makes, never with a zone
  int worldIndex = -1;
  if (world && world[0])
  {
    for (int k = 0; k < pose_spawn_catalog::WorldCount && worldIndex < 0; ++k)
      if (!_stricmp(pose_spawn_catalog::Worlds[k].Mission, world))
        worldIndex = k;
    if (worldIndex < 0)
      return refuse("That mission's world isn't one the tools bring in");
    bool made = false;
    for (int k = 0; k < pose_spawn_catalog::Worlds[worldIndex].SpawnerCount && !made; ++k)
      made = !_stricmp(pose_spawn_catalog::Worlds[worldIndex].Spawners[k].Template, templateName);
    if (!made)
      return refuse("That mission's world doesn't make its kind");
    if (zone && zone[0])
      return refuse("A spawn comes from its zone or from its mission's world, not both");
    if (!replay_assetlog::PoseWorldsAvailable())
      return refuse("The missions' or sub-levels' code isn't as the tools know it (see CT.log): mission worlds aren't "
        "brought in");
  }
  // A kind whose bundle is loaded by itself (route T): one of the catalog's with a donor, its template that row's, never
  // with a zone or a world
  if (lone >= 0)
  {
    if (lone >= pose_spawn_catalog::LoneCount || pose_spawn_catalog::Lones[lone].DonorCount <= 0 ||
        _stricmp(pose_spawn_catalog::Lones[lone].Template, templateName))
      return refuse("That kind's bundle isn't one the tools spawn from");
    if ((zone && zone[0]) || worldIndex >= 0)
      return refuse("A spawn comes from its zone, its mission's world or its own bundle, one of them");
    if (!pose_lone::Available())
      return refuse(pose_lone::WhyUnavailable());
    // (its template is lent for its character's life: not without the characters' destructor hooks, review FINAL 3)
    if (char const* no = pose_lone::WhyNoLend())
      return refuse(no);
    // (kept till the level is reloaded or left, which ends the queue too)
    char const* till = nullptr;
    if (pose_lone::KeptToUnload(lone, &till))
    {
      char text[160];
      _snprintf_s(text, sizeof(text), _TRUNCATE, "Its bundle is kept till %s: no more are made of it before", till);
      return refuse(text);
    }
  }
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (QuitStored())
    return refuse("The game's window was asked to close, or the game is quitting");
  // (one mission world at a time)
  for (::Spawn const& s : g_Spawns)
    if (worldIndex >= 0 && !Ended(s.State) && s.WorldUser && s.World != worldIndex)
      return refuse("Another mission's world is held for a spawn already: remove that one first (one at a time)");
  if (lone >= 0 && g_TestLone >= 0)
    return refuse("A bundle test is asked for already: one at a time");
  ::Spawn s;
  if (zone && zone[0])
  {
    if (strlen(zone) >= sizeof(s.Zone))
      return refuse("Its zone's name is too long");
    strncpy_s(s.Zone, zone, _TRUNCATE);
    s.ZoneLayer = zoneLayer;
  }
  s.World = worldIndex;
  if (worldIndex >= 0)
    _snprintf_s(s.Home, sizeof(s.Home), _TRUNCATE, "%s' world", pose_spawn_catalog::Worlds[worldIndex].Mission);
  strncpy_s(s.Template, templateName, _TRUNCATE);
  memcpy(s.Wanted, place, sizeof(s.Wanted));
  s.Facing[0] = facing[0];
  s.Facing[1] = facing[1];
  if (lone >= 0)
  {
    s.Lone = lone;
    s.LoneAlt = pose_lone::AltRow(lone);
    if (pose_spawn_catalog::Lones[lone].InMemory)
      strcpy_s(s.Home, "the heli drop (from memory)");
    else
      _snprintf_s(s.Home, sizeof(s.Home), _TRUNCATE, "its bundle %s", pose_spawn_catalog::Lones[pose_lone::LoadRow(lone)].Label);
  }
  char no[256] = "";
  int id = StartOrQueue(s, no, sizeof(no));
  refuse(no);
  return id;
}

bool pose_spawn::TakeAvailable()
{
  return g_TakeAvailable;
}

char const* pose_spawn::WhyTakeUnavailable()
{
  return g_TakeWhy;
}

bool pose_spawn::TakeSetsAvailable()
{
  return g_TakeAvailable && util::hooks::CharacterSetsAvailable();
}

bool pose_spawn::LookAvailable()
{
  return g_LookCode;
}

bool pose_spawn::LookBackAvailable()
{
  return g_LookCode && g_LookBackCode && g_LookBackOn.load();
}

char const* pose_spawn::WhyLookUnavailable()
{
  return g_LookWhy;
}

void pose_spawn::SetLookBackByCopy(bool on)
{
  if (g_LookBackOn.exchange(on) != on)
    util::log::Write("Pose: putting Icarus's own look back by a cleared copy of his spawn's look: %s ([Pose] LookBackByCopy)",
      on ? "on" : "off (he keeps the injected look until his place loads him again)");
}

bool pose_spawn::LookBackByCopy()
{
  return g_LookBackOn.load();
}

// Each ServerCustomizeCharacterEntity but Faith's as the game makes it (faith_outfit's constructor hook, any thread;
// reads only, so also before Init): a look entity of Looks[] noted (the dead ones and an old one at its address dropped
// first, at most MaxLookNotes kept)
void pose_spawn::NoteCustomizeEntity(__int64 entity)
{
  bool back = false;
  int look = LookEntityOf(entity, &back);
  if (look < 0)
    return;
  {
    std::lock_guard<std::mutex> lock(g_LookMutex);
    std::vector<LookNote> kept;
    for (LookNote const& n : g_LookNotes)
    {
      bool isBack = false;
      if (n.Entity != entity && LookEntityOf(n.Entity, &isBack) == n.Look && isBack == n.Back)
        kept.push_back(n);
    }
    g_LookNotes.swap(kept);
    if (g_LookNotes.size() >= MaxLookNotes)
      g_LookNotes.erase(g_LookNotes.begin());
    g_LookNotes.push_back({ entity, look, back });
  }
  pose_spawn_catalog::GameLook const& l = pose_spawn_catalog::Looks[look];
  util::log::Write("Pose: look entity noted: %s's %s%s (Flags %u) 0x%I64X (thread %u)", LookLabel(look), back ? "give-back " :
    "", back ? l.BackCcd : l.Ccd, back ? l.BackFlags : l.EntityFlags, entity, GetCurrentThreadId());
}

// Both characters' destructors (place_hold::Forget calls it, any thread; review A): a character a take left in a look,
// or whose own look's give-back waits for the missions, forgotten (a new character at his address isn't taken for him)
void pose_spawn::CharacterDestroyed(__int64 entity)
{
  if (!entity || g_LookWatched.load(std::memory_order_acquire) <= 0)
    return;
  std::lock_guard<std::mutex> lock(g_LookMutex);
  g_LookLeftOn.erase(std::remove_if(g_LookLeftOn.begin(), g_LookLeftOn.end(), [entity](LookLeftOn const& l) {
    return l.Server == entity; }), g_LookLeftOn.end());
  for (LookPending& p : g_LookPending)
    if (p.Server == entity)
      p.Gone = true;   // (dropped and said by the server's update, StepLookPending)
  LookWatchedNow();
}

int pose_spawn::Take(char const* templateName, float const* place, float const* facing, char* why, size_t whySize,
  char const* zone, unsigned setFlags, bool storyOff, char const* lookKind)
{
  auto refuse = [&](char const* text) {
    if (why && whySize)
      strncpy_s(why, whySize, text, _TRUNCATE);
    return 0;
  };
  if (!g_TakeAvailable)
    return refuse(g_TakeWhy);
  if (!templateName || !templateName[0] || !place || !facing)
    return refuse("No template picked");
  if (util::hooks::IsNoStandInTemplate(templateName))
    return refuse("Faith's own and the runner projections' templates aren't taken");
  if (!(std::isfinite(place[0]) && std::isfinite(place[1]) && std::isfinite(place[2]) && std::isfinite(facing[0]) &&
        std::isfinite(facing[1])))
    return refuse("The place isn't a number");
  // A look kind (2026-11-29, design A): its person's take, then dressed in its look by its own look entity
  int look = -1;
  if (lookKind && lookKind[0])
  {
    for (int k = 0; k < pose_spawn_catalog::LookCount && look < 0; ++k)
      if (!_stricmp(pose_spawn_catalog::Looks[k].Kind, lookKind))
        look = k;
    if (look < 0)
      return refuse("That look isn't one the tools put on");
    if (_stricmp(templateName, pose_spawn_catalog::Looks[look].TakeKind))
      return refuse("That look is put only on its own person: another kind was asked");
    if (!g_LookCode)
      return refuse(g_LookWhy);
  }
  pose_spawn_catalog::Entry const* entry = nullptr;
  for (int e = 0; e < pose_spawn_catalog::Count && !entry; ++e)
    if (!_stricmp(pose_spawn_catalog::Entries[e].Name, templateName))
      entry = &pose_spawn_catalog::Entries[e];
  if (!entry || (entry->Group != pose_spawn_catalog::Group_ZoneOnce && entry->Group != pose_spawn_catalog::Group_OpenWorld &&
                 entry->Group != pose_spawn_catalog::Group_Story))
    return refuse("Only a kind the game makes once itself (as its zone, set or story place loads) is taken");
  if (entry->NoTake)
    return refuse(entry->NoTake);
  bool viaZone = zone && zone[0];
  if (viaZone == (setFlags != 0))
    return refuse("A take needs its zone or its set");
  // A set route's group, by its Flags' row (a story place's: any of its rows; its group is what counts)
  int setRow = viaZone ? -1 : RowOf(setFlags);
  int group = setRow >= 0 ? pose_spawn_catalog::Sets[setRow].Group : -1;
  if (!viaZone && (group < 0 || group >= pose_spawn_catalog::GroupCount))
    return refuse("That set isn't one the tools know");
  bool story = !viaZone && StoryGroup(group);
  if (look >= 0 && !story)
    return refuse("That look's person is taken from his story place only");
  // Its route one of its kind's homes in the data (its zone, or a home of its set's group)
  char home[48] = "";
  bool known = false;
  for (int i = 0; i < pose_spawn_catalog::HomeCount && !known; ++i)
  {
    pose_spawn_catalog::TakeHome const& h = pose_spawn_catalog::Homes[i];
    if (_stricmp(h.Template, templateName))
      continue;
    if (viaZone && h.Kind == pose_spawn_catalog::Home_Zone && h.Zone && !strcmp(h.Zone, zone))
    {
      known = true;
      _snprintf_s(home, sizeof(home), _TRUNCATE, "zone %s", zone);
    }
    else if (!viaZone && h.Kind == pose_spawn_catalog::Home_Set && h.Set >= 0 && h.Set < pose_spawn_catalog::SetCount &&
             pose_spawn_catalog::Sets[h.Set].Group == group)
    {
      known = true;
      if (story)
        _snprintf_s(home, sizeof(home), _TRUNCATE, "%s", pose_spawn_catalog::Groups[group].Label);
      else
        _snprintf_s(home, sizeof(home), _TRUNCATE, "set %s", pose_spawn_catalog::Sets[h.Set].Label);
    }
  }
  if (!known)
    return refuse(viaZone ? "That zone isn't one of its places in the data" : "That set isn't one of its places in the data "
      "that can be brought in");
  // (held in by the tools' table: a set's row Set_Hold; a story place's group with a row that is, its trigger chosen at
  // run time (Icarus's #10, never held, among his others); 0 when the catalog and the hooks' table disagree, Init)
  if (!viaZone)
  {
    bool holdable = false, agreed = true;
    for (int k = 0; k < pose_spawn_catalog::SetCount && !holdable; ++k)
      if (story ? pose_spawn_catalog::Sets[k].Group == group : k == setRow)
      {
        holdable = (RowMode(k) & pose_spawn_catalog::Mode_Hold) != 0;
        agreed = agreed && g_SetAgreed[k];
      }
    if (!holdable)
      return refuse(agreed ? "That set isn't one the tools hold in (its Mode is 0 in both of their tables)" : "That set can't "
        "be brought in (the tools' table of character sets and the catalog don't agree on it: see CT.log)");
  }
  if (!viaZone && !TakeSetsAvailable())
    return refuse("The open-world character sets can't be brought in (their camera triggers' code isn't as the tools know it: "
      "see CT.log)");
  if (viaZone && strlen(zone) >= sizeof(::Spawn{}.Zone))
    return refuse("Its zone's name is too long");
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (QuitStored())
    return refuse("The game's window was asked to close, or the game is quitting");
  ::Spawn s;
  s.Take = true;
  if (viaZone)
  {
    strncpy_s(s.Zone, zone, _TRUNCATE);
    s.ZoneLayer = pose_zones::Layer_Props;
  }
  else if (!story)
  {
    s.SetFlags = setFlags;
    s.Group = group;
  }
  else
  {
    // (the tick kept only for a group with a row the tools may switch on, as ChooseTrigger's enableRow: the tools switch
    // on no other group's trigger, so the tick would change nothing for it)
    bool enable = false;
    for (int k = 0; k < pose_spawn_catalog::SetCount && !enable; ++k)
      enable = pose_spawn_catalog::Sets[k].Group == group && (RowMode(k) & pose_spawn_catalog::Mode_Enable) &&
        (RowMode(k) & pose_spawn_catalog::Mode_Hold);
    s.Group = group;
    s.Story = true;
    s.StoryOff = storyOff && enable;
  }
  s.EntryIndex = (int)(entry - pose_spawn_catalog::Entries);
  s.Look = look;
  strncpy_s(s.Home, home, _TRUNCATE);
  strncpy_s(s.Template, templateName, _TRUNCATE);
  memcpy(s.Wanted, place, sizeof(s.Wanted));
  s.Facing[0] = facing[0];
  s.Facing[1] = facing[1];
  char no[256] = "";
  int id = StartOrQueue(s, no, sizeof(no));
  refuse(no);
  return id;
}

void pose_spawn::TakeClient(int id, int verdict, __int64 client)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  ::Spawn* s = SpawnOf(id);
  if (!s || !s->Take || s->State != State_Found || s->ClientVerdict != -2)
    return;
  s->ClientVerdict = verdict < 0 ? -1 : verdict > 0 ? 1 : 0;
  s->ClientSaid = true;
  if (verdict > 0)
    s->Client = client;
}

void pose_spawn::TakeClientLate(int id, __int64 client)
{
  if (!client)
    return;
  __int64 server = 0;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    ::Spawn* s = SpawnOf(id);
    if (s && s->Take && !Ended(s->State))
    {
      s->Client = client;
      s->ClientSaid = true;
      if (s->Held)
        server = s->Server;
    }
  }
  if (server)
  {
    place_hold::SetClient(server, client);
    util::log::Write("Pose: take #%d: its client copy 0x%I64X, found where it was put, held in place too", id, client);
  }
}

// Diagnostics: a copy of the list that took over 1 ms, a line once a minute at most
static void NoteListCopy(LONGLONG ticks, size_t count)
{
  static std::atomic<ULONGLONG> s_SaidAt{ 0 };
  LARGE_INTEGER frequency{};
  ULONGLONG now = GetTickCount64(), said = s_SaidAt.load();
  if (!QueryPerformanceFrequency(&frequency) || ticks * 1000 <= frequency.QuadPart || (said && now - said < 60000))
    return;
  s_SaidAt.store(now);
  util::log::Write("Pose (diagnostic): the spawned ones' list (%d) copied in %.2f ms (said once a minute at most)", (int)count,
    ticks * 1000.0 / frequency.QuadPart);
}

void pose_spawn::List(std::vector<Info>& out)
{
  LARGE_INTEGER from{}, to{};
  QueryPerformanceCounter(&from);
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    out.resize(g_Spawns.size());
    int ahead = 0;
    for (::Spawn const& s : g_Spawns)
      ahead += OnItsWay(s.State);
    for (size_t i = 0; i < out.size(); ++i)
    {
      InfoOf(g_Spawns[i], out[i], ahead);
      ahead += g_Spawns[i].State == State_Queued;
    }
  }
  QueryPerformanceCounter(&to);
  if (util::DiagnosticsOn())
    NoteListCopy(to.QuadPart - from.QuadPart, out.size());
}

int pose_spawn::List(Info* out, int most)
{
  std::vector<Info> all;
  List(all);
  int n = (std::min)(most, (int)all.size());
  for (int i = 0; i < n; ++i)
    out[i] = all[i];
  return n;
}

bool pose_spawn::Get(int id, Info& out)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  ::Spawn const* s = SpawnOf(id);
  if (!s)
    return false;
  int ahead = 0;
  if (s->State == State_Queued)
    for (::Spawn const& o : g_Spawns)
      ahead += OnItsWay(o.State) || (o.State == State_Queued && o.Id < id);
  InfoOf(*s, out, ahead);
  return true;
}

void pose_spawn::CountsNow(Counts& out)
{
  out = {};
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (::Spawn const& s : g_Spawns)
  {
    out.InLevel += s.State == State_Placed;
    out.NoAi += s.State == State_Placed && s.NoAi;
    out.Queued += s.State == State_Queued;
    out.GivingBack += s.State == State_GivingBack;
    out.OnItsWay += s.State != State_GivingBack && OnItsWay(s.State);
    out.TakingOut += s.State == State_TakingOut;
    out.Ended += Ended(s.State);
  }
  WaitText(g_QueueWait, g_QueueWaitReads, out.Wait, sizeof(out.Wait));
  if (g_QueueWait >= Wait_Bundle && LoneWaitOf(g_QueueWaitLone))
    strncpy_s(out.Wait, LoneWaitOf(g_QueueWaitLone)->Text, _TRUNCATE);
}

void pose_spawn::NoAiText(int noAi, char* out, size_t size)
{
  if (noAi == util::hooks::StandInNoAi_Reserve)
    _snprintf_s(out, size, _TRUNCATE, "no AI (made with the game's players within %d of its cap: kept for the game's own)",
      pose_limits::AiReserve);
  else
    strncpy_s(out, size, noAi == util::hooks::StandInNoAi_Cap ? "no AI (made at the game's player cap)" : noAi ==
      util::hooks::StandInNoAi_Kind0 ? "no AI player (AI kind 0)" : "", _TRUNCATE);
}

bool pose_spawn::Busy()
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (::Spawn const& s : g_Spawns)
    if (OnItsWay(s.State))
      return true;
  return false;
}

// Under g_Mutex: a live one removed (quiet: no CT.log line of its own)
static void RemoveOne(::Spawn& s, bool quiet)
{
  if (Ended(s.State) || s.State == pose_spawn::State_GivingBack || s.State == pose_spawn::State_TakingOut)
    return;
  char const* name = ShortName(s.Template);
  ++s.Version;
  if (s.State == pose_spawn::State_Queued)
  {
    if (!quiet)
      util::log::Write("Pose: %s #%d (%s): cancelled (it was queued)", WhatOf(s), s.Id, name);
    s.State = pose_spawn::State_Gone;
    Say(s, "Cancelled (it was queued)");
    return;
  }
  if (s.Take)
  {
    // (a look kind's found one too, dressed or not: a server step may be dressing it right now, and only its copy
    // would know; StepGivingBack puts his own look back first if the tools dressed him)
    if (s.State == pose_spawn::State_Placing || s.State == pose_spawn::State_Placed ||
        (s.State == pose_spawn::State_Found && s.Look >= 0))
    {
      // Given back first: the holds stay till it's back (StepGivingBack)
      s.State = pose_spawn::State_GivingBack;
      s.GiveBacks = 0;
      s.GiveBackAt = 0;
      Say(s, "Being given back where the game had it...");
      if (!quiet)
        util::log::Write("Pose: take #%d (%s): removed: being given back where the game had it", s.Id, name);
      return;
    }
    if (s.StandIn)
      util::hooks::RemoveStandIn(s.StandIn);   // (Found: kept no more, never taken out)
    if (!quiet)
      util::log::Write("Pose: take #%d (%s): removed (%s)", s.Id, name, s.StandIn ? "left to the game: it wasn't moved" :
        "it wasn't taken yet");
    Say(s, s.StandIn ? "Left to the game (it wasn't moved)" : "Removed (it wasn't taken yet)");
    s.State = pose_spawn::State_Gone;
    s.Server = 0;
    LetZonesGo(s);
    return;
  }
  if (s.StandIn)
    util::hooks::RemoveStandIn(s.StandIn);
  if (!quiet)
    util::log::Write("Pose: spawn #%d (%s): removed (%s)", s.Id, name, s.StandIn ? "out of the level by the server's next "
      "updates" : "it wasn't made yet");
  // (made: in the list as being taken out till the hooks have done it)
  s.State = s.StandIn && s.Server ? pose_spawn::State_TakingOut : pose_spawn::State_Gone;
  s.Server = 0;
  LetZonesGo(s);
  Say(s, s.State == pose_spawn::State_TakingOut ? "Being taken out..." : "Removed");
}

void pose_spawn::Remove(int id)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (::Spawn* s = SpawnOf(id))
    RemoveOne(*s, false);
}

void pose_spawn::RemoveAll()
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  int live = (int)std::count_if(g_Spawns.begin(), g_Spawns.end(), [](::Spawn const& s) { return !Ended(s.State); });
  bool quiet = live > 4;
  int out = 0, back = 0, queued = 0;
  for (::Spawn& s : g_Spawns)
  {
    queued += s.State == State_Queued;
    RemoveOne(s, quiet);
    out += s.State == State_TakingOut;
    back += s.State == State_GivingBack;
  }
  if (quiet)
    util::log::Write("Pose: all removed: %d being taken out (16 a server update), %d being given back, %d queued cancelled, "
      "%d not made or taken yet", out, back, queued, live - out - back - queued);
}

void pose_spawn::CancelQueued()
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  int queued = 0;
  for (::Spawn& s : g_Spawns)
    if (s.State == State_Queued)
    {
      ++queued;
      RemoveOne(s, true);
    }
  if (queued)
    util::log::Write("Pose: %d queued cancelled", queued);
}

void pose_spawn::Forget(int id)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  ::Spawn const* s = SpawnOf(id);
  if (s && Ended(s->State) && !s->HoldsLeft)
    g_Spawns.erase(g_Spawns.begin() + (s - g_Spawns.data()));
}

void pose_spawn::ClearEnded()
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  g_Spawns.erase(std::remove_if(g_Spawns.begin(), g_Spawns.end(), [](::Spawn const& s) {
    return Ended(s.State) && !s.HoldsLeft; }), g_Spawns.end());
}

bool pose_spawn::LoadTest(int lone, int alt, char* why, size_t whySize)
{
  auto refuse = [&](char const* text) {
    if (why && whySize)
      strncpy_s(why, whySize, text, _TRUNCATE);
    return false;
  };
  if (!g_Available)
    return refuse(g_Why);
  if (lone < 0 || lone >= pose_spawn_catalog::LoneCount || alt >= pose_spawn_catalog::LoneCount)
    return refuse("That kind's bundle isn't one the tools load by itself");
  if (pose_spawn_catalog::Lones[lone].InMemory)
    return refuse("Its template is the game's own, in memory (the heli drop's): there's no bundle of it to test");
  if (!pose_lone::Available())
    return refuse(pose_lone::WhyUnavailable());
  if (pose_lone::Busy())
    return refuse("A bundle of the tools' own is loaded or being let go already: one at a time");
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (g_TestLone >= 0)
    return refuse("A bundle test is asked for already");
  for (::Spawn const& s : g_Spawns)
    if (!Ended(s.State) && s.Lone >= 0)
      return refuse("One from a lone bundle is spawned: the bundle test needs none there");
  g_TestLone = lone;
  g_TestAlt = alt;
  g_TestAt = GetTickCount64();
  g_TestQueueSince = 0;
  _snprintf_s(g_TestNote, sizeof(g_TestNote), _TRUNCATE, "Its bundle test is asked for (%s)...",
    pose_spawn_catalog::Lones[lone].Label);
  util::log::Write("Pose: bundle test asked: %s (%s, %.1f MB%s%s)", ShortName(pose_spawn_catalog::Lones[lone].Template),
    pose_spawn_catalog::Lones[lone].Bundle, pose_spawn_catalog::Lones[lone].MiB, alt >= 0 ? "; else, its parent not in, " : "",
    alt >= 0 ? pose_spawn_catalog::Lones[alt].Bundle : "");
  if (why && whySize)
    why[0] = 0;
  return true;
}

void pose_spawn::LoadTestNote(char* out, size_t size)
{
  if (!size)
    return;
  char lone[300] = "";
  pose_lone::StatusText(lone, sizeof(lone));
  std::lock_guard<std::mutex> lock(g_Mutex);
  strncpy_s(out, size, g_TestLone >= 0 || !lone[0] ? g_TestNote : lone, _TRUNCATE);
}

void pose_spawn::SpawnClient(int id, __int64 client)
{
  int handle = 0;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    if (::Spawn* s = SpawnOf(id))
    {
      s->ClientSaid = true;
      if (s->Lone >= 0)
        handle = s->LoneHandle;
    }
  }
  if (handle)
    pose_lone::SpawnClient(handle, id, client);
}

ULONGLONG pose_spawn::LastServerUpdate()
{
  return g_ServerSeenAt.load(std::memory_order_relaxed);
}

bool pose_spawn::Owns(__int64 serverCharacter)
{
  return util::hooks::IsPoseStandIn(serverCharacter);
}

// Each update while a quit is stored: once the game's quit is seen (or QuitBlindMs after a blind WM_CLOSE) every live
// spawn and take is removed, its holds left to the game; WM_CLOSE alone, QuitCancelMs on (a blind one QuitCancelBlindMs):
// cancelled, the holds let go
static void ServeQuit(ULONGLONG now)
{
  ULONGLONG window = g_QuitWindowAt.load(), gameAt = g_QuitGameAt.load();
  ULONGLONG windowAt = window & ~1ull;
  bool blind = (window & 1) != 0;
  if (!window && !gameAt)
    return;
  if (!gameAt && Since(now, windowAt) >= (blind ? QuitCancelBlindMs : QuitCancelMs))
  {
    ULONGLONG expected = window;
    if (g_QuitWindowAt.compare_exchange_strong(expected, 0))
    {
      int let = 0;
      {
        std::lock_guard<std::mutex> lock(g_Mutex);
        for (::Spawn& s : g_Spawns)
          if (s.HoldsLeft)
          {
            LetZonesGo(s);
            let += !s.HoldsLeft;
          }
      }
      util::log::Write("Pose: spawning: the game still runs %.0f s after its window was asked to close, and its quit didn't "
        "start: the close taken as cancelled (spawns and takes may be asked for again; what was taken out stays so%s)",
        Since(now, windowAt) / 1000.0, let ? "; the holds left at it let go now" : "");
      g_QuitAt = 0;
      g_QuitDone = false;
      g_QuitMarks.clear();
      g_QuitMarked.store(0);
      g_QuitLeft.store(-1);
    }
    return;
  }
  if (!gameAt && (!blind || Since(now, windowAt) < QuitBlindMs))
    return;
  bool first = !g_QuitAt;
  if (first)
  {
    g_QuitAt = now ? now : 1;
    g_QuitDone = false;
  }
  // (every live one not marked yet: one asked just before the store too; a queued one has nothing to take out)
  pose_spawn::CancelQueued();
  std::vector<int> ids;
  int spawns = 0, takes = 0;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    for (::Spawn const& s : g_Spawns)
    {
      if (Ended(s.State))
        continue;
      bool marked = false;
      for (QuitMark const& m : g_QuitMarks)
        marked = marked || m.Id == s.Id;
      if (marked)
        continue;
      g_QuitMarks.push_back({ s.Id, s.StandIn, s.Take });
      ids.push_back(s.Id);
      ++(s.Take ? takes : spawns);
    }
    for (int id : ids)
      if (::Spawn* s = SpawnOf(id))
        RemoveOne(*s, ids.size() > 4);
  }
  ULONGLONG since = gameAt ? gameAt : windowAt;
  if (!ids.empty())
  {
    char before[96] = "";
    if (gameAt && window && windowAt < gameAt)
      _snprintf_s(before, sizeof(before), _TRUNCATE, " (its window was asked to close %.1f s before that)",
        (gameAt - windowAt) / 1000.0);
    util::log::Write("Pose: %s %.1f s ago%s: %d spawn%s marked to be taken out and %d take%s to be given back, by the "
      "server's next updates (nothing waits for them; Spawn and Take refused from then on; their zones, sets and mission "
      "world left to the game, their lone bundles let go once the level is gone)", gameAt ? "the game's quit started (seen by the "
      "tools' hang watch)" : "the game's window was asked to close (the hang watch can't read its quit)",
      Since(now, since) / 1000.0, before, spawns, spawns == 1 ? "" : "s", takes, takes == 1 ? "" : "s");
  }
  // What is left of them: a take still being given back; a spawn whose stand-in the hooks still have
  int out = 0, back = 0, left = 0;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    for (QuitMark const& m : g_QuitMarks)
    {
      ::Spawn const* found = SpawnOf(m.Id);
      if (m.Take)
      {
        // (given back, or left to the game unmoved: its record ended; still giving back: not done)
        if (found && found->State == pose_spawn::State_GivingBack)
          ++left;
        else
          ++back;
      }
      else if (!m.StandIn || !util::hooks::StandInLeft(m.StandIn))
        ++out;   // (never asked, or no longer the hooks' stand-in: taken out, or never made)
      else
        ++left;
    }
  }
  g_QuitMarked.store((int)g_QuitMarks.size());
  g_QuitLeft.store(left);
  if (!g_QuitMarks.empty() && !left && !g_QuitDone)
  {
    g_QuitDone = true;
    util::log::Write("Pose: at the quit, all done %.1f s after %s: %d spawn%s taken out (or never made), %d take%s given back",
      Since(now, since) / 1000.0, gameAt ? "it started" : "the window was asked to close", out, out == 1 ? "" : "s",
      back, back == 1 ? "" : "s");
  }
}

void pose_spawn::ServerUpdate()
{
  if (g_shutdown)
    return;
  ULONGLONG now = GetTickCount64();
  g_ServerSeenAt.store(now, std::memory_order_relaxed);
  // (with spawning not available too: KSEC in the streets and the hooks' sends read Quitting)
  ServeQuit(now);
  if (!g_Available)
    return;
  Diagnose(now);
  // (a loading screen may make the level's characters again: the looks left on by takes aren't known after it; the
  // destructors drop them too. The give-backs waiting for the missions are kept: their destructors drop them)
  if (util::hooks::LoadScreenShown())
  {
    g_NoPlainLogged.clear();
    std::lock_guard<std::mutex> lock(g_LookMutex);
    g_LookLeftOn.clear();
    LookWatchedNow();
  }
  story_reads::ServerUpdate(g_MenuWatch.load(std::memory_order_relaxed));
  // A bundle loaded by itself (2026-11-29, route T): pose_lone's lend checks, put-back, release order and missions first
  // (its spawn's step below reads them); a Diagnostics test asked for: its gates, then its bundle
  pose_lone::ServerUpdate();
  int testLone = -1, testAlt = -1;
  ULONGLONG testAt = 0, testQueue = 0;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    testLone = g_TestLone;
    testAlt = g_TestAlt;
    testAt = g_TestAt;
    testQueue = g_TestQueueSince;
  }
  if (testLone >= 0)
  {
    char why[300] = "";
    bool queue = false;
    int gate = LoneGates(testLone, testAlt, false, why, sizeof(why), now, &queue);
    if (queue && !testQueue)
    {
      testQueue = now;
      std::lock_guard<std::mutex> lock(g_Mutex);
      g_TestQueueSince = now;
      _snprintf_s(g_TestNote, sizeof(g_TestNote), _TRUNCATE, "Its bundle test: %s...", why);
    }
    // (waited for as StepAskingLone's)
    bool done = gate >= 0 || (testQueue ? now - testQueue >= LoneQueueWaitMs : Since(now, testAt) >= ChooseWaitMs);
    if (done && queue)
      QueueWaitOver(why, sizeof(why));
    if (gate > 0)
    {
      int beforeStatus[story_reads::StoryFlagCount], beforeValue[story_reads::StoryFlagCount];
      ReadProgression(beforeStatus, beforeValue);
      if (pose_lone::AskBundle(testLone, testAlt, true, 0, beforeStatus, beforeValue, why, sizeof(why)) > 0)
        why[0] = 0;
    }
    if (done)
    {
      if (why[0])
        util::log::Write("Pose: bundle test (%s): not asked: %s", ShortName(pose_spawn_catalog::Lones[testLone].Template), why);
      std::lock_guard<std::mutex> lock(g_Mutex);
      g_TestLone = g_TestAlt = -1;
      if (why[0])
        _snprintf_s(g_TestNote, sizeof(g_TestNote), _TRUNCATE, "Its bundle test wasn't asked for: %s", why);
      else
        g_TestNote[0] = 0;
    }
  }
  ReadLoneWaits(now);
  bool noLevel = NoServerLevel();
  std::vector<::Spawn> work;
  std::vector<int> placed;
  bool asking = false, any = false;
  int live = 0;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    if (now - g_ZonesReadAt >= ZonesReadEveryMs)
    {
      g_ZonesReadAt = now;
      NoteHeldZones(now);
    }
    for (::Spawn& s : g_Spawns)
      if (s.State == State_TakingOut && !util::hooks::StandInLeft(s.StandIn))
      {
        s.State = State_Gone;
        Say(s, "Removed");
      }
    if (noLevel)
      EndUnmade();
    ServeQueue(now);
    Trim(now);
    for (::Spawn const& s : g_Spawns)
    {
      // (being made too: a retry after its stand-in ends asks from notes that still have the real templates; a queued lone
      // one's donors are looked for)
      asking = asking || s.State == State_Asking || s.State == State_Making || (s.State == State_Queued && s.Lone >= 0);
      any = any || !Ended(s.State);
      live += !Ended(s.State) && s.State != State_Queued;
      if (!Due(s, now))
        continue;
      if (s.State == State_Placed)
        placed.push_back(s.Id);
      else
        work.push_back(s);
    }
    // (PlacedStepsPerUpdate of those in place, the next ones at the next update)
    size_t from = std::upper_bound(placed.begin(), placed.end(), g_PlacedLast) - placed.begin();
    for (size_t i = 0; i < (std::min)(placed.size(), PlacedStepsPerUpdate); ++i)
    {
      g_PlacedLast = placed[(from + i) % placed.size()];
      work.push_back(*SpawnOf(g_PlacedLast));
    }
  }
  g_LiveNow.store(live);   // (for QuitProgress)
  // The rows' camera triggers for the menu, and the story places' rows logged once a level while it watches (replacing
  // 2026-11-22's "story-gated" log)
  ReadTriggerStates(now);
  // The level's spawners noted while the menu shows them or one is being asked for
  bool watch = g_MenuWatch.load(std::memory_order_relaxed) || asking;
  if (watch != g_Watching)
  {
    util::hooks::WatchSpawnersFor(util::hooks::StandInOwner_Pose, watch);
    g_Watching = watch;
  }
  if (g_Watching)
    LogNoPlainSpawn(now);
  if (any && now - g_LoggedAt >= LogEveryMs)
  {
    g_LoggedAt = now;
    int held = util::hooks::TakePoseDespawnsHeld();
    if (held)
      util::log::Write("Pose: spawning: the game's auto-despawn checks were held back %d times for the spawned ones in the "
        "last %.0f s", held, LogEveryMs / 1000.0);
  }
  for (::Spawn& s : work)
  {
    int standInBefore = s.StandIn;
    Step(s, now);
    std::lock_guard<std::mutex> lock(g_Mutex);
    ::Spawn* there = SpawnOf(s.Id);
    if (there && there->Version == s.Version)
    {
      int verdict = there->ClientVerdict;
      __int64 client = there->Client;
      bool said = there->ClientSaid;
      *there = s;
      // (the menu's word on its client copy, given while this step ran, kept)
      there->ClientSaid = there->ClientSaid || said;
      if (s.State == State_Found && s.ClientVerdict == -2 && verdict != -2)
        there->ClientVerdict = verdict;
      if (client && client != s.Client)
        there->Client = client;
      // (a story place's trigger chosen in this step: held in now, under the lock; a take removed while the step ran
      // isn't here, so it holds nothing)
      if (there->WantFlags)
        HoldChosen(*there, now);
      // (ended in this step: a give-back's line, with what giving up its holds does now; its zone let go)
      if (Ended(there->State))
      {
        if (there->GiveBackLine[0])
          LogGiveBack(*there);
        LetZonesGo(*there);
      }
      continue;
    }
    // Removed while this step dressed him (design A's skeptic: the list's copy didn't know): what the step did to his look
    // kept, so his give-back puts his own look back first
    if (there && s.LookByTools && !there->LookByTools && !Ended(there->State))
    {
      there->LookByTools = true;
      there->LookState = s.LookState;
      memcpy(there->LookKeys, s.LookKeys, sizeof(there->LookKeys));
      there->LookCount = s.LookCount;
      memcpy(there->LookBefore, s.LookBefore, sizeof(there->LookBefore));
      there->LookBeforeCount = s.LookBeforeCount;
      there->LookSentAt = s.LookSentAt;
      memcpy(there->LookClientIds, s.LookClientIds, sizeof(there->LookClientIds));
      there->LookClientCount = s.LookClientCount;
      memcpy(there->LookClientWant, s.LookClientWant, sizeof(there->LookClientWant));
      there->LookClientWantCount = s.LookClientWantCount;
      there->LookClientShown = s.LookClientShown;
      there->LookClientBuiltAtApply = s.LookClientBuiltAtApply;
      util::log::Write("Pose: take #%d (%s): removed while he was being dressed: his own look goes back first where it can",
        s.Id, ShortName(s.Template));
    }
    // Removed (or forgotten) while this step ran: a stand-in it asked meanwhile goes too
    if (s.StandIn && s.StandIn != standInBefore)
    {
      util::hooks::RemoveStandIn(s.StandIn);
      util::log::Write("Pose: spawn #%d (%s): removed while it was being asked for: its stand-in #%d goes too", s.Id,
        ShortName(s.Template), s.StandIn);
    }
    // ... and a bundle it asked for meanwhile (a lone spawn's: pose_lone lets it go by its own order; its lend ends there
    // if no character came of it)
    if (s.LoneHandle && s.LoneUser && !(there && there->LoneHandle == s.LoneHandle))
    {
      pose_lone::ReleaseBundle(s.LoneHandle, s.Id, "removed while it was being asked for");
      util::log::Write("Pose: spawn #%d (%s): removed while its bundle was being asked for: let go by its own order", s.Id,
        ShortName(s.Template));
    }
  }
  // The look kinds' give-backs waiting for the missions (review A): sent once they allow it
  StepLookPending(now);
  // The story places no take holds any more: let go once their guard and LetGoMission allow it; their after-reads
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    LettingGo(now);
    DrainAfterReads(now);
  }
}

int pose_spawn::SetTriggerState(int row)
{
  if (row < 0 || row >= pose_spawn_catalog::SetCount)
    return -1;
  return g_TriggerStates[row].load(std::memory_order_relaxed) - 1;
}

void pose_spawn::QuitAsked(int how)
{
  // (the time stored, lock-free: ServeQuit does the rest; WM_CLOSE's even, at least 2, its bit 0 the blind flag)
  ULONGLONG now = GetTickCount64();
  if (how == Quit_Game)
    g_QuitGameAt.store(now ? now : 1);
  else
    g_QuitWindowAt.store((now > 2 ? now & ~1ull : 2) | (how == Quit_WindowBlind ? 1 : 0));
}

bool pose_spawn::Quitting()
{
  ULONGLONG window = g_QuitWindowAt.load();
  return g_QuitGameAt.load() || ((window & 1) && Since(GetTickCount64(), window & ~1ull) >= QuitBlindMs);
}

void pose_spawn::QuitProgress(int seconds, bool ending)
{
  // (lock-free reads; a line only while some are left, or none was marked yet with some live; dropped if the log is busy)
  int marked = g_QuitMarked.load(), left = g_QuitLeft.load(), live = g_LiveNow.load();
  if (g_shutdown && (left > 0 || (left < 0 && live > 0)))
    util::log::TryWarning("Pose: the game's quit, %d s on: the tools stopped at the window's close, so none of the %d spawns "
      "and takes of the Pose window %s is taken out or given back by them (what the game's unload, and any save at its "
      "quit, do with them isn't known)%s", seconds, left > 0 ? left : live, left > 0 ? "not done yet" : "live then", ending ?
      "; the tools end the stuck quit now" : "");
  else if (left > 0)
    util::log::TryWarning("Pose: the game's quit, %d s on: %d of the %d spawns and takes of the Pose window marked at it not "
      "done yet (each is taken out or given back at a server update; what the game's unload, and any save at its quit, do "
      "with those isn't known)%s", seconds, left, marked, ending ? "; the tools end the stuck quit now" : "");
  else if (left < 0 && live > 0)
    util::log::TryWarning("Pose: the game's quit, %d s on: the game's server hasn't updated since it started, so none of the "
      "%d spawns and takes of the Pose window live then is taken out or given back by the tools (what the game's unload, "
      "and any save at its quit, do with them isn't known)%s", seconds, live, ending ? "; the tools end the stuck quit now" :
      "");
}

void pose_spawn::SpawnerBorn(__int64 spawner, __int64 data)
{
  if (!g_BirthWatch.load(std::memory_order_relaxed) || !spawner)
    return;
  // (its data at + 0x30, as its place is read elsewhere; the constructor's argument if that isn't read)
  __int64 own = 0;
  if (ReadQ(spawner + 0x30, own) && own >= 0x10000)
    data = own;
  float place[3];
  if (!ReadPlace(data, place))
    return;
  int at = PlaceOf(BirthPlaces, (int)_countof(BirthPlaces), place);
  if (at < 0)
    return;
  BYTE a6 = 0, f108 = 0;
  bool read = ReadB(spawner + 0x2A6, a6) && ReadB(spawner + 0x108, f108);
  // (a free slot claimed, filled, then published; none free: not noted)
  for (int slot = 0; slot < MaxBornNotes; ++slot)
  {
    int free = BornFree;
    if (!g_Born[slot].State.compare_exchange_strong(free, BornWriting, std::memory_order_acq_rel))
      continue;
    g_Born[slot].Spawner = spawner;
    g_Born[slot].Place = at;
    g_Born[slot].Was2A6 = read ? a6 : -1;
    g_Born[slot].Was108 = read ? f108 : -1;
    g_Born[slot].State.store(BornReady, std::memory_order_release);
    return;
  }
}
