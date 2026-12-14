#include "PlaythroughLog.h"
#include "Util.h"
#include "GameState.h"
#include "../Main.h"
#include "../Camera/FaithOutfit.h"
#include "../Camera/ReplayAssetLog.h"
#include "../Camera/StoryReads.h"
#include "../Visuals/Weather.h"
#include <Windows.h>
#include <atomic>
#include <math.h>
#include <string.h>
#include <string>
#include <vector>

// The generated message table's constants (its rows expand to nothing here; see PlaythroughMessages.inc)
#include "PlaythroughMessages.inc"

// The playthrough log's game-side producers (see PlaythroughLog.h; the design and its two reviews are in
// Playthrough_2026-11-23: sections 1, 2.6 and 5 as the reviews corrected them): the game messages' listener, the camera
// hook's frame (GameFrame: Faith's place, track, jumps, soldier, health), the server's update (ServerTick: the level,
// the missions, the checkpoint), the render thread's frame time (FrameTime: hitches, gaps, the weather, the sources), the
// sub-level events, the spawners made, Faith's server damage, and the hooks' other taps that read (characters, drones and
// vehicles gone, destroy requests, sub-level unloads, voice lines, bundles: so Util/Hooks.cpp and ReplayAssetLog.cpp get
// one line per site and no game-reading code of ours). PlaythroughLog.cpp has the rings and the writer.
//
// Rules this file keeps (from the reviews):
// - Every game read is in a small C-style function with plain-data locals and its own __try (no C++ object with a
//   destructor in a function with a __try). It fills a record on the caller's stack; the note itself (Note, NoteFields,
//   NoteRaw, PushMsg: the ring's claim and publish) is made after, outside any __try.
// - No game call, no event sent, no allocation on the hooks' paths, no lock of ours. The existing short locks only, and
//   no game read while one is held: replay_assetlog::MissionsNow (its mutex and vector copy, once a second on the
//   server's thread, as story_reads does), weather's getters (its mutex, once a second on the render thread, where
//   WetLook takes it too), util::hooks::FailedHooks (its mutex, at the first Present and every 60 s, render thread).
// - Nothing of the game's is polled and no code is checked before the first Present (the game's code is still
//   encrypted for a while after the tools start: review 07 item 4).
// - The listener's callback never logs, never blocks and never calls the game. Its counters are relaxed atomics, its
//   gates compare-exchanges; the strings and class names a message points at are copied in it at once (a message's
//   String can be freed after the dispatch).
// - The register call isn't under __try (GameMessages.cpp's Keep: "a fault inside it would leave the manager's lock
//   held"), and it's made on the threads GameMessages makes it on: the camera hook's (client, and core as GridNode
//   does) and the server's update (server).
// - Pointers of a kind not known (the discovery probe's strings and class names) are read only after VirtualQuery says
//   committed and readable, never a guard page or a no-access one (review 07 item 21, review 08 item 11). The table's
//   own String and object offsets are read under a plain __try.
// - CT.log lines are written only from the camera hook's and the server's threads (a registration, a code that isn't
//   as the tools know it), never from the callback or from a note.

using namespace playlog;

namespace
{
  // -------------------------------------------------------------------------------------------------------------------
  // The game's addresses (RVAs from its image base) and offsets, each with where it comes from
  // -------------------------------------------------------------------------------------------------------------------
  // The message managers (Util/GameMessages.cpp and QuickStart.cpp: MessageManager_registerListener 0x142A3AD40, "mov
  // rcx, [rcx]; jmp" to its body 0x142A3AD50; the client's manager [0x142401CB0] + 0x10, the server's [0x14253D670] +
  // 0x10, the core's [0x142142CE0] itself: GameMessages.cpp's note on the game's 298 registrations, GridNode
  // sdk/src/messages.cpp managerHandle). A message: + 0x08 its category, + 0x0C its type, + 0x10 its realm.
  const __int64 RegisterListenerRva = 0x2A3AD40, RegisterBodyRva = 0x2A3AD50;
  const __int64 ClientContextRva = 0x2401CB0, ServerContextRva = 0x253D670, CoreManagerRva = 0x2142CE0;
  const int ContextManagerOffset = 0x10;
  const unsigned AnyRealm = 0xFF;
  const int MessageCategoryOffset = 0x08, MessageTypeOffset = 0x0C, MessageRealmOffset = 0x10;
  // The messages that start, mark and end the messages' loading state (PlaythroughLog.h MsgLoad), checked against the
  // catalog by make_messages_inc.py. Their order in the 2026-11-24 session: at the start-up loads ServerLoadLevel (for a
  // city load only) and 5 ms later ClientStartSingleplayer, the unload (ServerUnloadLevel, ClientLevelUnload), the next
  // level's
  // ServerLevelLoaded and ClientLevelLoaded, then ClientEnteredIngame with CoreEnteredIngame (t 3.997 to 4.960, 5.615 to
  // 15.821, 85.897 to 87.772, 88.392 to 95.250); at the 10 checkpoint reloads ServerLoadLevel about 0.06 s before the
  // unload, EnteredIngame 1.7 to 3.1 s after it.
  const unsigned StartSingleplayerId = 0x107569EB; // ClientStartSingleplayerMessageBase
  const unsigned LoadLevelId = 0xF8429A0E; // ServerLoadLevelMessageBase
  const unsigned ServerUnloadLevelId = 0x6E1933E0; // ServerUnloadLevelMessage
  const unsigned ClientLevelUnloadId = 0xE4FD861C; // ClientLevelUnloadMessage
  const unsigned ServerLevelLoadedId = 0x236C395A; // ServerLevelLoadedMessage
  const unsigned ClientLevelLoadedId = 0xDE75B306; // ClientLevelLoadedMessage
  const unsigned ClientEnteredIngameId = 0xD12A7757; // ClientEnteredIngameMessage
  const unsigned CoreEnteredIngameId = 0x68AFE2B5; // CoreEnteredIngameMessage
  const unsigned char RegisterThunkBytes[] = { 0x48, 0x8B, 0x09, 0xEB, 0x0B };
  const unsigned char RegisterBodyBytes[] = { 0x89, 0x54, 0x24, 0x10, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41,
    0x57 };
  // The game's empty String (a String's create sets it to 0x14215D04C: playlog 05.txt, offline)
  const __int64 EmptyStringRva = 0x215D04C;
  // Class names (Camera/ReplayAssetLog.cpp ClassName: vtable slot 0 "lea rax, [rip + x]; ret", the type info's + 0 its
  // data, the data's + 0 its name; the layout checked on the mission entity's own type info first)
  const __int64 MissionTypeInfoRva = 0x2864420, MissionTypeDataRva = 0x2863BF8;
  // The level: GridNode db/annotations/world.yaml ServerGameWorld [0x1425469E0] ("confirmed"; null between levels), its
  // level + 0x20, the level's data + 0x108, the data's name + 0x10 (sdk/src/world.cpp levelName). Beside it our own read
  // (Research_Combined_2026-11-10.md section 8, offline; the 2026-10-19 live read): the level [[0x14253D670] + 0x30] -
  // 0xF0, its LevelSetup at + 0x118 (Name + 0, DifficultyIndex + 0x10, StartPoint + 0x18, IsSaveGame + 0x20,
  // HasPersistentSave + 0x21). Untested by us in game.
  const __int64 ServerWorldRva = 0x25469E0;
  const int WorldLevelOffset = 0x20, LevelDataOffset = 0x108, DataNameOffset = 0x10;
  const int ContextLevelOffset = 0x30, ContextLevelBack = 0xF0, LevelSetupOffset = 0x118;
  const int SetupDifficultyOffset = 0x10, SetupStartPointOffset = 0x18, SetupIsSaveOffset = 0x20, SetupPersistOffset = 0x21;
  // The missions (Camera/ReplayAssetLog.cpp: the entity's vtable 0x141C7ACD8, its data + 0x28, the data's Mission + 0x18,
  // the state bytes + 0x110 .. + 0x127: running + 0x11F, its start or stop step + 0x124). The data and the asset by our
  // type list (Culling_Off_2026-11-14\tools\all_fields.tsv, offline): PamMissionEntityData ReenableOnAbortDelay + 0x28,
  // ReenableOnCompletedDelay + 0x2C, StreamOutOnCompletedRadius + 0x30, StreamOutOnCompletedDelay + 0x34,
  // StreamOutOnAbortedDelay + 0x38, AvailableProbability + 0x3C, Enabled + 0x40, StreamInOnAvailable + 0x41,
  // StreamOutOnCompleted + 0x42, StreamOutOnFail + 0x43, StreamOutOnAbort + 0x44, ReloadFromLastCheckpointOnFail + 0x45,
  // EnableCityAlertDuringMission + 0x46, AllowStreamInWhenAlreadyInside + 0x47; PamProgressionMission CompletedFlag
  // + 0x48, AvailableFlag + 0x50, Reputation + 0xA8, Currency + 0xAC, MissionType + 0xB0; PamProgressionFlag NameHash
  // + 0x10, Name + 0x18.
  const __int64 MissionVTableRva = 0x1C7ACD8;
  const int MissionDataOffset = 0x28, MissionAssetOffset = 0x18;
  const int MissionStateFrom = 0x110, MissionStateSize = 0x18;
  const int MissionDataFrom = 0x28, MissionDataBytes = 0x20;
  const int AssetCompletedFlagOffset = 0x48, AssetAvailableFlagOffset = 0x50, AssetReputationOffset = 0xA8,
    AssetCurrencyOffset = 0xAC, AssetTypeOffset = 0xB0;
  const int FlagHashOffset = 0x10, FlagNameOffset = 0x18;
  // The progression manager (Camera/StoryReads.cpp: [0x14257C9D8], vtable 0x141C64B90) and its + 0xE0: a 64-byte
  // LinearTransform, Faith's checkpoint (GridNode docs/research/missions-objectives-checkpoints.md, no status label;
  // review 08 item 17b). Untested.
  const __int64 ProgressionRva = 0x257C9D8, ProgressionVTableRva = 0x1C64B90;
  const int CheckpointOffset = 0xE0, CheckpointBytes = 0x40;
  // Faith's client health (Camera/Bodycam.cpp's ReadHealth, its constants copied: the soldier's + 0x198, its value at
  // + 0x20, its getter in vtable slot 28 = 0x142E5C3C0 "movss xmm0, [rcx + 20h]; ret"). Bodycam is untested in game.
  const int SoldierHealthOffset = 0x198, HealthValueOffset = 0x20, HealthGetterSlot = 28;
  const __int64 HealthGetterRva = 0x2E5C3C0;
  const unsigned char HealthGetterBytes[6] = { 0xF3, 0x0F, 0x10, 0x41, 0x20, 0xC3 };
  // Faith's server damage (Util/Hooks.cpp hHumanDamage: PamServerHumanHealthComponent, vtable 0x141C40700; its slot 32
  // "(component, result, damage info: + 0x88 the damage), takes the damage off its health (+ 0x20) and kills at 0"; a
  // 0x24-byte result). Max health + 0x24: GridNode cheat-table.md ("Nothing new from it is annotated yet").
  const __int64 HumanHealthVTableRva = 0x1C40700;
  const int DamageAmountOffset = 0x88, MaxHealthOffset = 0x24;
  const int DamageInfoBytes = 0x100, DamageResultBytes = 0x24;
  const unsigned DamageRawHits = 50;           // hits whose raw bytes are kept (the session's first)
  // The spawners' data (Util/Hooks.cpp ReadSpawner and EffectiveTemplate; CharacterSpawnReferenceObjectData by our type
  // list): Team + 0x138, MaxCount + 0x144, Enabled + 0x17C, AutoSpawn + 0x17F, Template + 0x198, Template2 + 0x1A0,
  // Template3 + 0x1A8, SpawnTemplateIndex + 0x1B0 (a property: the value as stored, a connection can give another);
  // an asset's name + 0x10
  const int SpawnTeamOffset = 0x138, SpawnMaxOffset = 0x144, SpawnEnabledOffset = 0x17C, SpawnAutoOffset = 0x17F;
  const int SpawnTemplateOffset = 0x198, SpawnTemplate2Offset = 0x1A0, SpawnTemplate3Offset = 0x1A8,
    SpawnIndexOffset = 0x1B0;
  const int AssetNameOffset = 0x10;
  // The sub-levels' stream events (Util/Hooks.cpp)
  const unsigned StreamOutId = 0x21F3F677, StreamInId = 0xD27BC17E, PreloadId = 0xCE6D3F44;
  // The hooks' taps that read (CharGone, DestroyRequest, SubLevelUnload, VoiceLine, Bundle), each read copied from the
  // file that already makes it, nothing new:
  // - The entities' vtables (Util/Hooks.cpp): PamServerCharacterEntity 0x141C3FCB0 (ServerCharacterVTableRva),
  //   PamClientCharacterEntity 0x141C3C760 (ClientCharacterVTableRva), PamServerDroneActorEntity 0x141C4B8E8
  //   (ServerDroneVTableRva), ServerVehicleEntity 0x141B51608 (ServerVehicleVTableRva).
  // - An entity's flags + 0x18, its bit 10 "going" (Hooks.cpp EntityFlagsOffset / EntityGoingFlag; the destroy
  //   request's own test, IsDestroyRequestCode: "shr eax, 0xA; test al, 1; jne"); read for the three server ones only.
  // - A server one's place as Hooks.cpp ServerCharacterPlace reads it (the game's own despawn check 0x143982B03): its
  //   components + 0x38, the translation at + 0x40 + (byte 9 + 2 * byte 0xA) * 0x20. Without ServerCharacterPlace's
  //   "going" test (review 08 item 12: the destroy request sets it first, so a going one would have none); at a
  //   destructor's first line and in the destroy request that's untested in game. A client character has none (that
  //   read is the server entities' only).
  // - A sub-level's unload request (Hooks.cpp ReadUnloadRequest): + 0x00 its id, + 0x10 its container; the streaming
  //   update's call of it returns to 0x1432F2246 (SubLevelUnloadReturnRva). No container name: the only [container +
  //   0x10] name read in our code (Hooks.cpp ReadStreaming / LogStreaming) is of a sub-level parent's + 0x90 container,
  //   and Hooks.cpp ReadContainerPeople reads this container's + 0x10 as its list of entities, not a name.
  // - A voice line's wave: the 16 bytes before it are its stream id (Hooks.cpp ReadVoiceLineStream). The line's voice,
  //   its node id, its sound's name and its kind (VO_Narrative_*, ...) aren't read: Hooks.cpp has them only from its own
  //   node table (g_VoiceOverNodes, under LockReplaySounds) and the heard voices' table (HeardVoiceAsset, under
  //   LockHeard), and our code has no read from the node or the wave to them. The same for voice.start's place.
  // - A bundle compartment's name (Camera/ReplayAssetLog.cpp CompartmentName and ReadName): [0x14237DEB8 + compartment
  //   * 8] (3005 compartments), the entry's + 0x70; up to the first byte that isn't printable.
  const __int64 ServerCharacterVTableRva = 0x1C3FCB0, ClientCharacterVTableRva = 0x1C3C760, ServerDroneVTableRva = 0x1C4B8E8,
    ServerVehicleVTableRva = 0x1B51608;
  const int EntityFlagsOffset = 0x18, EntityComponentsOffset = 0x38, ComponentsPlaceFrom = 0x40, ComponentsPlaceStride = 0x20;
  const unsigned EntityGoingFlag = 1u << 10;
  const int UnloadIdOffset = 0x00, UnloadContainerOffset = 0x10;
  const __int64 SubLevelUnloadReturnRva = 0x32F2246;
  const int WaveStreamBack = 0x10, WaveStreamBytes = 16;
  const __int64 CompartmentTableRva = 0x237DEB8;
  const int CompartmentNameOffset = 0x70;
  const unsigned Compartments = 3005;
  const int ClassNameMost = 63;              // an entity's class name's bytes kept

  // What is done when
  const ULONGLONG PosEveryMs = 1000, HealthEveryMs = 100, MissionsEveryMs = 1000, SourcesEveryMs = 60000,
    WeatherEveryMs = 1000;
  const float JumpMetres = 20.f;
  const int MissionsMost = 256;
  const int ProbedFirst = 3;                   // a type's first messages probed for strings and class names

  __int64 Base() { return (__int64)g_gameHandle; }

  float NaN()
  {
    unsigned bits = 0x7FC00000u;
    float f;
    memcpy(&f, &bits, 4);
    return f;
  }
  bool Finite(float f) { return f == f && f < 3.0e38f && f > -3.0e38f; }
  unsigned FloatBits(float f) { unsigned u; memcpy(&u, &f, 4); return u; }
  // A char* read from the game, for AddStr (which copies it under its own __try): null when it can't be one
  char const* Ptr(__int64 p) { return p >= 0x10000 && p <= 0x7FFFFFFFFFFF ? (char const*)p : nullptr; }

  // -------------------------------------------------------------------------------------------------------------------
  // Reads of memory that may be bad (C-style, plain-data locals, each its own __try)
  // -------------------------------------------------------------------------------------------------------------------
  __int64 ReadQ(__int64 at)
  {
    if (at < 0x10000)
      return 0;
    __try
    {
      return *(__int64 const*)at;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }

  bool ReadBytes(void* out, __int64 at, int size)
  {
    if (at < 0x10000 || size <= 0)
      return false;
    __try
    {
      memcpy(out, (void const*)at, (size_t)size);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // As much of size bytes as can be read, 8 at a time then byte by byte (a fault ends it there): the count
  int ReadSomeSlow(unsigned char* out, __int64 at, int size)
  {
    volatile int n = 0;
    __try
    {
      while (n + 8 <= size)
      {
        __int64 v = *(__int64 const*)(at + n);
        memcpy(out + n, &v, 8);
        n = n + 8;
      }
      while (n < size)
      {
        out[n] = *(unsigned char const*)(at + n);
        n = n + 1;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return n;
  }
  int ReadSome(unsigned char* out, __int64 at, int size)
  {
    if (at < 0x10000 || size <= 0)
      return 0;
    if (ReadBytes(out, at, size))
      return size;
    return ReadSomeSlow(out, at, size);
  }

  // A C string from memory that may be bad: at most most bytes into out (out holds most + 1: it's NUL-ended), its
  // length. *trunc: 1 longer than most, 2 cut by a fault. A byte loop, so a string that ends at an unreadable page is
  // kept up to there (review 07 item 25).
  int CopyText(char* out, int most, __int64 at, unsigned char* trunc)
  {
    volatile int n = 0;
    *trunc = 0;
    out[0] = 0;
    if (at < 0x10000 || most <= 0)
      return 0;
    __try
    {
      char const* s = (char const*)at;
      while (n < most && s[n])
      {
        out[n] = s[n];
        n = n + 1;
      }
      if (n == most && s[n])
        *trunc = 1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      *trunc = 2;
    }
    out[n] = 0;
    return n;
  }

  bool CodeMatches(__int64 rva, unsigned char const* bytes, int size)
  {
    __try
    {
      return !memcmp((unsigned char const*)(Base() + rva), bytes, (size_t)size);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // The game's image: its base and end (SizeOfImage), for the class-name checks
  bool ReadImage(__int64* lo, __int64* hi)
  {
    *lo = *hi = 0;
    __try
    {
      __int64 base = Base();
      IMAGE_DOS_HEADER const* dos = (IMAGE_DOS_HEADER const*)base;
      IMAGE_NT_HEADERS const* nt = (IMAGE_NT_HEADERS const*)(base + dos->e_lfanew);
      if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE)
        return false;
      *lo = base;
      *hi = base + nt->OptionalHeader.SizeOfImage;
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  __int64 g_ImageLo = 0, g_ImageHi = 0;        // set once in Setup, before any listener is registered
  bool InImage(__int64 p, int size) { return g_ImageHi && p >= g_ImageLo && p + size <= g_ImageHi; }

  // An object's class name (ReplayAssetLog.cpp's ClassName layout): [object] a vtable in the game's image, its slot 0 the
  // getType "lea rax, [rip + x]; ret" (48 8D 05 rel32 C3) in the image, the type info's + 0 its data, the data's + 0 its
  // name. strict (a pointer of a kind not known: the discovery probe): the type info, its data and the name in the
  // image too. 0: not such an object (or its layout check failed in Setup).
  std::atomic<int> g_ClassLayout{ -1 };        // -1 not checked yet, 0 not as known, 1 as known
  int ClassNameOf(__int64 object, char* out, int most, bool strict)
  {
    out[0] = 0;
    if (object < 0x10000 || g_ClassLayout.load(std::memory_order_relaxed) != 1)
      return 0;
    __int64 name = 0;
    __try
    {
      __int64 vtable = *(__int64 const*)object;
      if (!InImage(vtable, 8))
        return 0;
      __int64 getType = *(__int64 const*)vtable;
      if (!InImage(getType, 8))
        return 0;
      unsigned char const* code = (unsigned char const*)getType;
      if (code[0] != 0x48 || code[1] != 0x8D || code[2] != 0x05 || code[7] != 0xC3)
        return 0;
      int rel;
      memcpy(&rel, code + 3, 4);
      __int64 info = getType + 7 + rel;
      if (strict && !InImage(info, 8))
        return 0;
      __int64 data = *(__int64 const*)info;
      if (data < 0x10000 || (strict && !InImage(data, 8)))
        return 0;
      name = *(__int64 const*)data;
      if (name < 0x10000 || (strict && !InImage(name, 1)))
        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
    unsigned char trunc = 0;
    int n = CopyText(out, most, name, &trunc);
    if (trunc == 2)
      n = 0;
    out[n] = 0;
    return n;
  }

  // Where a pointer of a kind not known may be read: VirtualQuery's region, committed and readable (read-only,
  // read-write, write-copy, execute-read or execute-read-write), never a guard page or a no-access one. The caller
  // keeps the last region asked (one probe's).
  struct Region
  {
    __int64 Lo, Hi;
    bool Readable;
  };
  bool ReadableAt(__int64 p, Region& r)
  {
    if (p >= r.Lo && p < r.Hi)
      return r.Readable;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery((void const*)p, &mbi, sizeof(mbi)) != sizeof(mbi))
    {
      r.Lo = r.Hi = 0;
      r.Readable = false;
      return false;
    }
    r.Lo = (__int64)mbi.BaseAddress;
    r.Hi = r.Lo + (__int64)mbi.RegionSize;
    DWORD kind = mbi.Protect & 0xFF;
    r.Readable = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
      (kind == PAGE_READONLY || kind == PAGE_READWRITE || kind == PAGE_WRITECOPY || kind == PAGE_EXECUTE_READ ||
        kind == PAGE_EXECUTE_READWRITE);
    return r.Readable;
  }

  // A probed pointer's text, read only within room bytes (its region's end): at least 3 bytes of text (printable ASCII,
  // tab or line ends, or UTF-8's high bytes) with a letter or digit among them, then a NUL; more than MsgTextMost of
  // them: the first MsgTextMost kept, *trunc 1. -1: not text.
  int ProbeText(__int64 at, int room, char* out, unsigned char* trunc)
  {
    int n = 0, letters = 0;
    bool ended = false;
    *trunc = 0;
    __try
    {
      unsigned char const* s = (unsigned char const*)at;
      while (n < room)
      {
        unsigned char c = s[n];
        if (!c)
        {
          ended = true;
          break;
        }
        if (!((c >= 0x20 && c <= 0x7E) || c == 9 || c == 10 || c == 13 || c >= 0x80))
          return -1;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
          ++letters;
        if (n < MsgTextMost)
          out[n] = (char)c;
        ++n;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
    if (n < 3 || !letters)
      return -1;
    if (!ended)
    {
      if (n > MsgTextMost)
      {
        *trunc = 1;
        return MsgTextMost;
      }
      return -1;   // (the region ended with no NUL: not taken)
    }
    return n;
  }

  // -------------------------------------------------------------------------------------------------------------------
  // The message table (PlaythroughMessages.inc, generated): the PTM_MESSAGE rows sorted by id, then the PTM_EXTRA rows;
  // a type's index is its row (as PlaythroughLog.h's "Message type indexes")
  // -------------------------------------------------------------------------------------------------------------------
  struct TypeRow
  {
    unsigned Id;
    unsigned short Flags;
    unsigned short Size;                       // 0: not known (a PTM_EXTRA row)
    unsigned short Str[3];                     // String offsets, 0 none
    unsigned short Obj[2];                     // object pointer offsets, 0 none
    unsigned char Decoder;
  };
  const TypeRow g_Types[] =
  {
#define PTM_MESSAGE(id, category, size, realm, name, flags, str0, str1, str2, obj0, obj1, decoder) \
    { id, (unsigned short)(flags), (unsigned short)(size), { str0, str1, str2 }, { obj0, obj1 }, (unsigned char)(decoder) },
#define PTM_EXTRA(id, category, size, label, flags, str0, str1, str2, obj0, obj1, decoder) \
    { id, (unsigned short)(flags), (unsigned short)(size), { str0, str1, str2 }, { obj0, obj1 }, (unsigned char)(decoder) },
#include "PlaythroughMessages.inc"
  };
  const int TypeCount = (int)(sizeof(g_Types) / sizeof(g_Types[0]));
  static_assert(TypeCount == PTM_MESSAGE_COUNT + PTM_EXTRA_COUNT, "the message table's rows: PTM_MESSAGE then PTM_EXTRA");
  static_assert(TypeCount < MsgTypesMost, "the type indexes fit the writer's counters");

  int TypeIndexOf(unsigned id)
  {
    int lo = 0, hi = PTM_MESSAGE_COUNT - 1;
    while (lo <= hi)
    {
      int mid = (lo + hi) >> 1;
      unsigned v = g_Types[mid].Id;
      if (v == id)
        return mid;
      if (v < id)
        lo = mid + 1;
      else
        hi = mid - 1;
    }
    for (int i = PTM_MESSAGE_COUNT; i < TypeCount; ++i)
      if (g_Types[i].Id == id)
        return i;
    return -1;
  }

  struct CatRow
  {
    int Index;
    unsigned Id;
    unsigned Flags;
  };
  const CatRow g_Cats[] =
  {
#define PTM_CATEGORY(index, id, name, flags, group, note) { index, id, flags },
#include "PlaythroughMessages.inc"
  };
  const int CatCount = (int)(sizeof(g_Cats) / sizeof(g_Cats[0]));
  static_assert(CatCount == PTM_CATEGORY_COUNT, "the category rows");

  unsigned CatFlags(int index)
  {
    if (index >= 0 && index < CatCount && g_Cats[index].Index == index)
      return g_Cats[index].Flags;
    for (int i = 0; i < CatCount; ++i)
      if (g_Cats[i].Index == index)
        return g_Cats[i].Flags;
    return 0;
  }

  const int RegisterRows = 0
#define PTM_REGISTER(index, id, name) + 1
#include "PlaythroughMessages.inc"
    ;
  static_assert(RegisterRows == PTM_REGISTER_COUNT, "the registered categories");

  // -------------------------------------------------------------------------------------------------------------------
  // A private type's bytes the listener may copy (PTM_KEEP rows: its decoder's numbers and the pointers whose class
  // names it reads), sorted by id, then offset
  // -------------------------------------------------------------------------------------------------------------------
  struct KeepRow
  {
    unsigned Id;
    unsigned short Offset;
    unsigned short Bytes;
  };
  const KeepRow g_Keep[] =
  {
#define PTM_KEEP(id, offset, bytes) { id, (unsigned short)(offset), (unsigned short)(bytes) },
#include "PlaythroughMessages.inc"
    { 0xFFFFFFFFu, 0, 0 }
  };
  const int KeepCount = (int)(sizeof(g_Keep) / sizeof(g_Keep[0])) - 1;
  static_assert(KeepCount == PTM_KEEP_COUNT, "the PTM_KEEP rows");

  // The first PTM_KEEP row of a type id (KeepCount: none)
  int KeepOf(unsigned id)
  {
    int lo = 0, hi = KeepCount;
    while (lo < hi)
    {
      int mid = (lo + hi) >> 1;
      if (g_Keep[mid].Id < id)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo < KeepCount && g_Keep[lo].Id == id ? lo : KeepCount;
  }

  // -------------------------------------------------------------------------------------------------------------------
  // A type of no known size with a decoder (PTM_RAWEND rows, sorted by id; the privacy review of 2026-11-29, item 3):
  // its payload is copied up to its decoder's last field end only (0xA0 bytes ran past the message into the next
  // allocation, and that went into the file as hex)
  // -------------------------------------------------------------------------------------------------------------------
  struct RawEndRow
  {
    unsigned Id;
    unsigned short End;                        // the message's offset
  };
  const RawEndRow g_RawEnd[] =
  {
#define PTM_RAWEND(id, end) { id, (unsigned short)(end) },
#include "PlaythroughMessages.inc"
    { 0xFFFFFFFFu, 0 }
  };
  const int RawEndCount = (int)(sizeof(g_RawEnd) / sizeof(g_RawEnd[0])) - 1;
  static_assert(RawEndCount == PTM_RAWEND_COUNT, "the PTM_RAWEND rows");

  // Its raw end (the message's offset), 0: none (the generator makes one for every such type: none copies nothing)
  int RawEndOf(unsigned id)
  {
    int lo = 0, hi = RawEndCount;
    while (lo < hi)
    {
      int mid = (lo + hi) >> 1;
      if (g_RawEnd[mid].Id < id)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo < RawEndCount && g_RawEnd[lo].Id == id ? g_RawEnd[lo].End : 0;
  }

  // -------------------------------------------------------------------------------------------------------------------
  // A private type's Strings that carried a persona name in the 2026-11-24 run (PTM_PERSONA rows, sorted by id, then
  // offset; the third privacy round's item 5): the listener copies each into the masks' memory-only table
  // (playlog::impl::AddPersona), never into a record
  // -------------------------------------------------------------------------------------------------------------------
  struct PersonaRow
  {
    unsigned Id;
    unsigned short Offset;
  };
  const PersonaRow g_PersonaRows[] =
  {
#define PTM_PERSONA(id, offset) { id, (unsigned short)(offset) },
#include "PlaythroughMessages.inc"
    { 0xFFFFFFFFu, 0 }
  };
  const int PersonaRowCount = (int)(sizeof(g_PersonaRows) / sizeof(g_PersonaRows[0])) - 1;
  static_assert(PersonaRowCount == PTM_PERSONA_COUNT, "the PTM_PERSONA rows");

  // The first PTM_PERSONA row of a type id (PersonaRowCount: none)
  int PersonaRowOf(unsigned id)
  {
    int lo = 0, hi = PersonaRowCount;
    while (lo < hi)
    {
      int mid = (lo + hi) >> 1;
      if (g_PersonaRows[mid].Id < id)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo < PersonaRowCount && g_PersonaRows[lo].Id == id ? lo : PersonaRowCount;
  }

  // -------------------------------------------------------------------------------------------------------------------
  // The gates (design 2.6 step 4; per (type, manager) and per manager since the 2026-11-24 run, whose shared per-type
  // gate cut the server's and the client's copies out of one budget: Research_Playthrough_2026-11-25.md 7.2 #2): each
  // (type, manager) 10 a second with bursts of 20 (the CAP1 types 1 a second), each manager 300 a second (bursts of
  // 600; three budgets, not one: the client's copies, mostly the server's again, can't use up the server's in a burst,
  // and 900 a second at worst is still far under what the ring and the writer take: 8192 slots drained every 100 ms),
  // the world categories past the manager's gate while a loading screen is up (LOAD_OPEN: review 08 item 14). A gate's
  // tokens are tenths of a message (a message takes 10), refilled every 100 ms, packed with the last 100 ms tick into one
  // atomic (the tick's 40 bits high, the tokens' 24 low); a new gate starts full.
  // -------------------------------------------------------------------------------------------------------------------
  const unsigned TypeRefill = 10, TypeCap = 200, Cap1Refill = 1, Cap1Cap = 10, AllRefill = 300, AllCap = 6000;

  bool Take(std::atomic<unsigned __int64>& gate, unsigned __int64 tick, unsigned refill, unsigned cap)
  {
    unsigned __int64 was = gate.load(std::memory_order_relaxed);
    for (int tries = 0; tries < 16; ++tries)
    {
      unsigned __int64 last = was >> 24, tokens = was & 0xFFFFFF;
      if (!was)
      {
        last = tick;
        tokens = cap;
      }
      else if (tick > last)
      {
        unsigned __int64 add = (tick - last) * refill;
        tokens = tokens + add >= cap ? cap : tokens + add;
        last = tick;
      }
      bool ok = tokens >= 10;
      if (ok)
        tokens -= 10;
      unsigned __int64 now = (last << 24) | tokens;
      if (now == was)
        return ok;
      if (gate.compare_exchange_weak(was, now, std::memory_order_relaxed))
        return ok;
    }
    return false;   // (contended this long: left out, counted as gated)
  }

  std::atomic<unsigned __int64> g_TypeGate[TypeCount][M_Count];
  std::atomic<unsigned> g_TypeProbes[TypeCount];
  std::atomic<unsigned __int64> g_AllGate[M_Count];

  // Types not in the table (review 08 item 3): each its own gates (per manager) and probe count, up to UnknownMost of
  // them; the rest share one gate per manager and aren't probed
  const int UnknownMost = 128;
  struct UnknownType
  {
    std::atomic<unsigned> Id;
    std::atomic<unsigned> Probes;
    std::atomic<unsigned __int64> Gate[M_Count];
  };
  UnknownType g_Unknown[UnknownMost];
  std::atomic<unsigned __int64> g_UnknownRestGate[M_Count];

  UnknownType* UnknownOf(unsigned id)
  {
    if (!id)
      return nullptr;
    unsigned h = (id * 2654435761u) >> 25;
    for (int i = 0; i < UnknownMost; ++i)
    {
      UnknownType& u = g_Unknown[(h + i) & (UnknownMost - 1)];
      unsigned cur = u.Id.load(std::memory_order_acquire);
      if (cur == id)
        return &u;
      if (!cur)
      {
        unsigned expected = 0;
        if (u.Id.compare_exchange_strong(expected, id) || expected == id)
          return &u;
      }
    }
    return nullptr;
  }

  // -------------------------------------------------------------------------------------------------------------------
  // The listener: one object per (manager, category), as QuickStart.cpp's ("Listener g_Listeners[4] = { {
  // g_ListenerVTable, PamplonaCategory }, ..."); the categories are the table's PTM_REGISTER rows (67: the design's 47,
  // review 08 item 18's 20), on the client's, the server's and the core's managers (review 08 item 4)
  // -------------------------------------------------------------------------------------------------------------------
  struct Listener
  {
    void const* const* VTable;
    unsigned Category;
    unsigned short CatIndex;                   // its PTM_CATEGORY index
    unsigned char Manager;                     // M_Client / M_Server / M_Core
    unsigned char LoadOpen;                    // its category is PTM_C_LOAD_OPEN (set in Setup, before it's registered)
  };
  void __fastcall OnMessage(Listener* self, unsigned char const* message);
  unsigned __fastcall ListenerOrder(Listener*) { return 100; }   // as GameMessages' and GridNode's
  void const* const g_ListenerVTable[2] = { (void const*)&OnMessage, (void const*)&ListenerOrder };
  Listener g_Listeners[M_Count][PTM_REGISTER_COUNT] =
  {
    {
#define PTM_REGISTER(index, id, name) { g_ListenerVTable, id, (unsigned short)(index), (unsigned char)M_Client, 0 },
#include "PlaythroughMessages.inc"
    },
    {
#define PTM_REGISTER(index, id, name) { g_ListenerVTable, id, (unsigned short)(index), (unsigned char)M_Server, 0 },
#include "PlaythroughMessages.inc"
    },
    {
#define PTM_REGISTER(index, id, name) { g_ListenerVTable, id, (unsigned short)(index), (unsigned char)M_Core, 0 },
#include "PlaythroughMessages.inc"
    },
  };
  static_assert(M_Client == 0 && M_Server == 1 && M_Core == 2, "the listeners' rows are in the managers' order");

  const char* const ManagerNames[M_Count] = { "client", "server", "core" };
  std::atomic<__int64> g_MgrImpl[M_Count];      // the implementation registered with (the records' ManagerAddress)
  std::atomic<int> g_MgrCategories[M_Count];    // categories registered now (the sources line)
  std::atomic<unsigned> g_MgrTimes[M_Count];    // registrations made (again after a manager was made anew)

  // -------------------------------------------------------------------------------------------------------------------
  // The callback (design 2.6: inside the game's dispatch, maybe on several threads at once, no manager lock held)
  // -------------------------------------------------------------------------------------------------------------------
  bool ReadHead(unsigned char const* message, unsigned* category, unsigned* type, unsigned* realm)
  {
    __try
    {
      *category = *(unsigned const*)(message + MessageCategoryOffset);
      *type = *(unsigned const*)(message + MessageTypeOffset);
      *realm = *(unsigned const*)(message + MessageRealmOffset);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  __int64 PayloadQ(MsgRecord const& r, int offset)
  {
    int at = offset - PTM_PAYLOAD_FROM;
    if (at < 0 || at + 8 > r.PayloadLen)
      return 0;
    __int64 v;
    memcpy(&v, r.Payload + at, 8);
    return v;
  }

  bool HasOffset(MsgRecord const& r, int offset)
  {
    for (int i = 0; i < r.TextCount; ++i)
      if (r.Texts[i].Offset == offset)
        return true;
    for (int i = 0; i < r.ObjCount; ++i)
      if (r.Objs[i].Offset == offset)
        return true;
    return false;
  }

  // A copied String with the Windows account's folder masked (the privacy review of 2026-11-29, item 2: a save's or a
  // profile's String could be a full path under Documents; the 2026-11-24 run's held only the name PROF_SAVE). Its end
  // cut to fit: trunc 1 (a fault's 2 kept). A String cut by its copy (MsgTextMost, a fault, a probe's page end) has a
  // persona or a name cut by that end masked too (the fourth privacy round's items 1 and 4).
  int MaskText(char* text, int n, unsigned char* trunc)
  {
    bool cut = false;
    n = playlog::impl::MaskProfile(text, n, MsgTextMost, &cut, *trunc != 0);
    if (cut && !*trunc)
      *trunc = 1;
    return n;
  }

  // A String at one of the table's offsets: copied now, up to MsgTextMost bytes (a null pointer: none), masked
  void AddKnownText(MsgRecord& r, int offset)
  {
    if (r.TextCount >= MsgTexts || HasOffset(r, offset))
      return;
    __int64 p = PayloadQ(r, offset);
    if (p < 0x10000)
      return;
    MsgText& t = r.Texts[r.TextCount];
    char text[MsgTextMost + 1];
    unsigned char trunc = 0;
    int n = CopyText(text, MsgTextMost, p, &trunc);
    n = MaskText(text, n, &trunc);
    t.Offset = (unsigned short)offset;
    t.Len = (unsigned char)n;
    t.Trunc = trunc;
    memcpy(t.Text, text, (size_t)n);
    ++r.TextCount;
  }

  // An object at one of the table's offsets: its class name, now (strict: its type info, data and name in the game's
  // image too, as the probe's: a private type's)
  void AddKnownObj(MsgRecord& r, int offset, bool strict = false)
  {
    if (r.ObjCount >= MsgObjs || HasOffset(r, offset))
      return;
    __int64 p = PayloadQ(r, offset);
    if (p < 0x10000)
      return;
    char name[MsgObjMost + 1];
    int n = ClassNameOf(p, name, MsgObjMost, strict);
    if (n <= 0)
      return;
    MsgObj& o = r.Objs[r.ObjCount];
    o.Offset = (unsigned short)offset;
    o.Len = (unsigned char)n;
    memcpy(o.Name, name, (size_t)n);
    ++r.ObjCount;
  }

  // The discovery probe (design 2.6 steps 6 and 7; reviews 07 item 21 and 08 item 11): every 8-aligned qword of the
  // payload in [0x10000, 0x7FFFFFFFFFFF], on a readable page by VirtualQuery (or in the game's image): an object with a
  // class name, else text (or the game's empty String), masked. textsToo false (a type not in the table: the privacy
  // review of 2026-11-29, item 4): class names only, no text read at all.
  void Probe(MsgRecord& r, bool textsToo)
  {
    Region region = { 0, 0, false };
    __int64 empty = Base() + EmptyStringRva;
    for (int at = 0; at + 8 <= r.PayloadLen; at += 8)
    {
      if ((r.TextCount >= MsgTexts || !textsToo) && r.ObjCount >= MsgObjs)
        break;
      int offset = PTM_PAYLOAD_FROM + at;
      if (HasOffset(r, offset))
        continue;
      __int64 p;
      memcpy(&p, r.Payload + at, 8);
      if (p < 0x10000 || p > 0x7FFFFFFFFFFF)
        continue;
      bool image = InImage(p, 8);
      if (!image && !ReadableAt(p, region))
        continue;
      __int64 hi = image ? g_ImageHi : region.Hi;
      if (r.ObjCount < MsgObjs && p + 8 <= hi)
      {
        char name[MsgObjMost + 1];
        int n = ClassNameOf(p, name, MsgObjMost, true);
        if (n > 0)
        {
          MsgObj& o = r.Objs[r.ObjCount++];
          o.Offset = (unsigned short)offset;
          o.Len = (unsigned char)n;
          memcpy(o.Name, name, (size_t)n);
          continue;
        }
      }
      if (!textsToo || r.TextCount >= MsgTexts)
        continue;
      MsgText& t = r.Texts[r.TextCount];
      if (p == empty)
      {
        t.Offset = (unsigned short)offset;
        t.Len = 0;
        t.Trunc = 0;
        ++r.TextCount;
        continue;
      }
      __int64 room = hi - p;
      if (room > MsgTextMost + 1)
        room = MsgTextMost + 1;
      char text[MsgTextMost];
      unsigned char trunc = 0;
      int n = ProbeText(p, (int)room, text, &trunc);
      if (n < 0)
        continue;
      n = MaskText(text, n, &trunc);
      t.Offset = (unsigned short)offset;
      t.Len = (unsigned char)n;
      t.Trunc = trunc;
      memcpy(t.Text, text, (size_t)n);
      ++r.TextCount;
    }
  }

  // The messages' loading state (PlaythroughLog.h MsgLoad): every one of these, before the deny list and the gates
  void LoadingFrom(unsigned type)
  {
    switch (type)
    {
    case StartSingleplayerId: playlog::MsgLoad(ML_StartSingleplayer); break;
    case LoadLevelId: playlog::MsgLoad(ML_LoadLevel); break;
    case ServerUnloadLevelId: playlog::MsgLoad(ML_ServerUnloadLevel); break;
    case ClientLevelUnloadId: playlog::MsgLoad(ML_ClientLevelUnload); break;
    case ServerLevelLoadedId: case ClientLevelLoadedId: playlog::MsgLoad(ML_LevelLoaded); break;
    case ClientEnteredIngameId: case CoreEnteredIngameId: playlog::MsgLoad(ML_InGame); break;
    default: break;
    }
  }

  // A private type's bytes: its PTM_KEEP rows only, each read on its own (a fault keeps what came before it); nothing
  // else of its payload is read, and nothing of a private type the table doesn't have
  void CopyKept(MsgRecord& r, unsigned char const* message)
  {
    int end = 0;
    for (int k = KeepOf(r.TypeId); k < KeepCount && g_Keep[k].Id == r.TypeId; ++k)
    {
      int at = g_Keep[k].Offset - PTM_PAYLOAD_FROM, n = g_Keep[k].Bytes;
      if (at < 0 || n <= 0 || at + n > MsgPayloadMost)
        continue;
      int got = ReadSome(r.Payload + at, (__int64)message + g_Keep[k].Offset, n);
      if (got > 0 && at + got > end)
        end = at + got;
    }
    r.PayloadLen = (unsigned short)end;
  }

  // A private type's persona Strings (its PTM_PERSONA rows; the third privacy round's item 5): each copied onto this
  // stack, under a plain __try as the table's own Strings are (CopyText), and given to the masks' memory-only table;
  // nothing of them goes into a record. A null pointer, an empty String or one cut by a fault is left out. Up to
  // PersonaMost + 1 bytes (the fourth round's nit: a persona longer than MsgTextMost was learned as its first 48), so
  // AddPersona sees a longer one (and counts it cut)
  void LearnPersonas(unsigned type, unsigned char const* message)
  {
    for (int k = PersonaRowOf(type); k < PersonaRowCount && g_PersonaRows[k].Id == type; ++k)
    {
      __int64 p = ReadQ((__int64)message + g_PersonaRows[k].Offset);
      if (p < 0x10000 || p > 0x7FFFFFFFFFFF)
        continue;
      char text[PersonaMost + 2];
      unsigned char trunc = 0;
      int n = CopyText(text, PersonaMost + 1, p, &trunc);
      if (n > 0 && trunc != 2)
        playlog::impl::AddPersona(text, n);
    }
  }

  void __fastcall OnMessage(Listener* self, unsigned char const* message)
  {
    if (!playlog::On() || !self || !message)
      return;
    unsigned category = 0, type = 0, realm = 0;
    if (!ReadHead(message, &category, &type, &realm) || category != self->Category)
      return;
    int manager = self->Manager;
    if (manager < 0 || manager >= M_Count)
      return;
    // 0. The messages' loading state (any of its messages, gated or not)
    LoadingFrom(type);
    // 1. Its row (-1: not in the table), and whether it's private: decided here, before anything of it is copied
    // (PTM_F_PRIVATE, or a private family's category for a type the table doesn't have)
    int index = TypeIndexOf(type);
    playlog::CountMsg(index, manager, O_Seen);
    TypeRow const* row = index >= 0 ? &g_Types[index] : nullptr;
    unsigned flags = row ? row->Flags : 0;
    bool priv = (flags & PTM_F_PRIVATE) || (CatFlags(self->CatIndex) & PTM_C_PRIVATE);
    // 2. Denied: counted only
    if (flags & PTM_F_DENY)
    {
      playlog::CountMsg(index, manager, O_Denied);
      return;
    }
    // 2b. A private type's persona Strings into the masks' memory-only table, gated or not (the third privacy round's
    // item 5: masked as <persona> in every String, probed text and CT.log line from then on)
    if (priv && row)
      LearnPersonas(type, message);
    // 3. The gates: its (type, manager) gate, then its manager's (the world categories past it while a level loads: a
    // loading screen, or the messages' loading state)
    unsigned __int64 tick = GetTickCount64() / 100;
    UnknownType* unknown = row ? nullptr : UnknownOf(type);
    std::atomic<unsigned __int64>& gate = row ? g_TypeGate[index][manager] : unknown ? unknown->Gate[manager] :
      g_UnknownRestGate[manager];
    bool cap1 = (flags & PTM_F_CAP1) != 0;
    if (!Take(gate, tick, cap1 ? Cap1Refill : TypeRefill, cap1 ? Cap1Cap : TypeCap))
    {
      playlog::CountMsg(index, manager, O_GatedType);
      return;
    }
    if (!Take(g_AllGate[manager], tick, AllRefill, AllCap) &&
        !(self->LoadOpen && (util::hooks::LoadScreenShown() || playlog::MsgLoading())))
    {
      playlog::CountMsg(index, manager, O_GatedAll);
      return;
    }
    // 4. Probed (never a private one): a type without String offsets (its first 3), UISubtitle (every one), and a type
    // of no known size (one not in the table, a PTM_F_SIZE_UNKNOWN or a PTM_EXTRA row: its first 3). One not in the
    // table: for class names only (the privacy review of 2026-11-29, item 4). Never one of no known size and no decoder
    // (PTM_F_NO_LAYOUT: its layout is as unknown as that of a type not in the table, and where it ends isn't known
    // either; the second review of 2026-11-29): nothing of its payload is copied
    bool sizeKnown = row && row->Size;
    bool noLayout = (flags & PTM_F_NO_LAYOUT) != 0;
    bool probe = false;
    if (priv || noLayout)
      probe = false;
    else if (flags & PTM_F_PROBE_ALL)
      probe = true;
    else if (row && (!sizeKnown || (flags & PTM_F_PROBE)))
      probe = g_TypeProbes[index].fetch_add(1, std::memory_order_relaxed) < (unsigned)ProbedFirst;
    else if (unknown)
      probe = unknown->Probes.fetch_add(1, std::memory_order_relaxed) < (unsigned)ProbedFirst;
    // 5. The record: the payload from + 0x30 (the table's size, at most 0xA0; a type of no known size with a decoder:
    // up to its decoder's end, PTM_RAWEND; one not in the table: 0xA0, for the class-name probe only, and none of it
    // sent), the table's Strings and objects (Strings masked), then the probe. A private one: its PTM_KEEP bytes and the
    // class names of its kept object pointers only. A PTM_F_NO_LAYOUT one: its header only (no payload byte is read)
    MsgRecord r;
    memset(&r, 0, sizeof(r));
    r.TypeId = type;
    r.CategoryId = category;
    r.TypeIndex = (short)index;
    r.CategoryIndex = (short)self->CatIndex;
    r.Manager = (unsigned char)manager;
    r.Realm = (unsigned char)realm;
    r.Decoder = row ? row->Decoder : 0;
    r.Discovery = probe ? 1 : 0;
    r.Private = priv ? 1 : 0;
    r.Size = row ? row->Size : 0;
    r.ManagerAddress = g_MgrImpl[manager].load(std::memory_order_relaxed);
    if (priv)
    {
      if (row)
      {
        CopyKept(r, message);
        for (int i = 0; i < 2; ++i)
          if (row->Obj[i])
            AddKnownObj(r, row->Obj[i], true);
      }
    }
    else if (!noLayout)
    {
      int want = MsgPayloadMost;
      if (sizeKnown)
        want = row->Size > PTM_PAYLOAD_FROM ? row->Size - PTM_PAYLOAD_FROM : 0;
      else if (row && row->Decoder)
      {
        int end = RawEndOf(type);
        want = end > PTM_PAYLOAD_FROM ? end - PTM_PAYLOAD_FROM : 0;
      }
      else if (!row && !probe)
        want = 0;                                  // (one not in the table past its first 3: nothing to read it for)
      if (want > MsgPayloadMost)
        want = MsgPayloadMost;
      r.PayloadLen = (unsigned short)ReadSome(r.Payload, (__int64)message + PTM_PAYLOAD_FROM, want);
      if (row)
      {
        for (int i = 0; i < 3; ++i)
          if (row->Str[i])
            AddKnownText(r, row->Str[i]);
        for (int i = 0; i < 2; ++i)
          if (row->Obj[i])
            AddKnownObj(r, row->Obj[i]);
      }
      // (texts only where the layout is known: its size or a decoder; a type not in the table: class names only)
      if (probe)
        Probe(r, row && (sizeKnown || row->Decoder));
      // A type not in the table (the third privacy round's item 2): its bytes were for the probe only; none is sent, so
      // its line is its header and the class names the probe found (raw empty). Not its qwords that named a class
      // either: an address says nothing the class name doesn't, and where such a type ends isn't known, so its 0xA0
      // bytes can run into the next allocation (a save path, a persona name)
      if (!row)
      {
        memset(r.Payload, 0, sizeof(r.Payload));
        r.PayloadLen = 0;
      }
    }
    // 6. Into the ring (a full ring: PushMsg counts it)
    if (playlog::PushMsg(r))
      playlog::CountMsg(index, manager, O_Kept);
  }

  // -------------------------------------------------------------------------------------------------------------------
  // The code checks, once, after the first Present, on the first game thread that needs them
  // -------------------------------------------------------------------------------------------------------------------
  std::atomic<int> g_Setup{ 0 };              // 0 not made, 1 being made, 2 made
  std::atomic<int> g_RegisterCode{ -1 }, g_HealthCode{ -1 };   // -1 not checked yet, 0 not as known, 1 as known

  bool Setup()
  {
    int state = g_Setup.load(std::memory_order_acquire);
    if (state == 2)
      return true;
    int expected = 0;
    if (state != 0 || !g_Setup.compare_exchange_strong(expected, 1))
      return false;
    __int64 lo = 0, hi = 0;
    if (ReadImage(&lo, &hi))
    {
      g_ImageLo = lo;
      g_ImageHi = hi;
    }
    bool layout = g_ImageHi && ReadQ(Base() + MissionTypeInfoRva) == Base() + MissionTypeDataRva;
    g_ClassLayout.store(layout ? 1 : 0);
    bool reg = CodeMatches(RegisterListenerRva, RegisterThunkBytes, (int)sizeof(RegisterThunkBytes)) &&
      CodeMatches(RegisterBodyRva, RegisterBodyBytes, (int)sizeof(RegisterBodyBytes));
    g_RegisterCode.store(reg ? 1 : 0);
    bool health = CodeMatches(HealthGetterRva, HealthGetterBytes, (int)sizeof(HealthGetterBytes));
    g_HealthCode.store(health ? 1 : 0);
    for (int m = 0; m < M_Count; ++m)
      for (int i = 0; i < PTM_REGISTER_COUNT; ++i)
        g_Listeners[m][i].LoadOpen = (CatFlags(g_Listeners[m][i].CatIndex) & PTM_C_LOAD_OPEN) ? 1 : 0;
    g_Setup.store(2, std::memory_order_release);
    if (!reg)
      util::log::Warning("Playthrough log: the game's message manager isn't the code the tools know: no game messages in "
        "the playthrough log");
    if (!health)
      util::log::Warning("Playthrough log: Faith's health getter (0x%I64X) isn't the code the tools know: no faith.health "
        "lines", 0x140000000ll + HealthGetterRva);
    if (!layout)
      util::log::Warning("Playthrough log: the game's type info isn't laid out as the tools know: no class names in the "
        "playthrough log");
    return true;
  }

  // -------------------------------------------------------------------------------------------------------------------
  // Keeping the listeners registered (GameMessages.cpp's Keep: again when the game makes a new manager)
  // -------------------------------------------------------------------------------------------------------------------
  struct Registration
  {
    __int64 Context, Impl;
    bool On;
  };
  Registration g_Reg[M_Count];                 // [M_Client] and [M_Core] the camera hook's thread, [M_Server] the server's

  // The manager's handle and implementation now (false: none, or a fault reading them)
  bool ReadManager(int manager, __int64* context, __int64* handle, __int64* impl)
  {
    *context = *handle = *impl = 0;
    __try
    {
      __int64 base = Base();
      if (manager == M_Core)
      {
        *context = *(__int64 const*)(base + CoreManagerRva);
        *handle = *context;
      }
      else
      {
        *context = *(__int64 const*)(base + (manager == M_Client ? ClientContextRva : ServerContextRva));
        *handle = *context + ContextManagerOffset;
      }
      if (*context < 0x10000)
        return false;
      *impl = *(__int64 const*)*handle;
      return *impl >= 0x10000;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  void Keep(int manager)
  {
    typedef unsigned char(__fastcall* tRegister)(__int64 handle, unsigned category, void* listener, unsigned realm);
    if (g_shutdown || !Setup() || g_RegisterCode.load(std::memory_order_relaxed) != 1)
      return;
    Registration& r = g_Reg[manager];
    __int64 context, handle, impl;
    if (!ReadManager(manager, &context, &handle, &impl))
    {
      if (r.On)
      {
        r.On = false;
        r.Context = r.Impl = 0;
        g_MgrCategories[manager].store(0);
        Fields f;
        FieldsInit(f);
        AddInt(f, "manager", manager);
        AddStr(f, "mgr", ManagerNames[manager]);
        AddBool(f, "gone", true);
        AddUint(f, "registrations", g_MgrTimes[manager].load());
        playlog::NoteFields(K_Listener, f);
      }
      return;
    }
    if (r.On && r.Context == context && r.Impl == impl)
      return;
    g_MgrImpl[manager].store(impl);
    tRegister reg = (tRegister)(Base() + RegisterListenerRva);
    int nonzero = 0, first = -1;
    // (not under __try: a fault inside it would leave the manager's lock held)
    for (int i = 0; i < PTM_REGISTER_COUNT; ++i)
    {
      Listener& l = g_Listeners[manager][i];
      unsigned char result = reg(handle, l.Category, &l, AnyRealm);
      if (first < 0)
        first = result;
      nonzero += result != 0;
    }
    r.Context = context;
    r.Impl = impl;
    r.On = true;
    unsigned times = g_MgrTimes[manager].fetch_add(1) + 1;
    g_MgrCategories[manager].store(PTM_REGISTER_COUNT);
    Fields f;
    FieldsInit(f);
    AddInt(f, "manager", manager);
    AddStr(f, "mgr", ManagerNames[manager]);
    AddHex(f, "context", (unsigned __int64)context);
    AddHex(f, "handle", (unsigned __int64)handle);
    AddHex(f, "impl", (unsigned __int64)impl);
    AddInt(f, "categories", PTM_REGISTER_COUNT);
    AddInt(f, "results_nonzero", nonzero);
    AddInt(f, "first_result", first);
    AddUint(f, "registrations", times);
    playlog::NoteFields(K_Listener, f);
    util::log::Write("Playthrough log: listening on the %s's message manager (0x%I64X) for %d categories", ManagerNames[manager],
      impl, PTM_REGISTER_COUNT);
  }

  // -------------------------------------------------------------------------------------------------------------------
  // The camera hook's frame (the main view only)
  // -------------------------------------------------------------------------------------------------------------------
  std::atomic<int> g_GameBusy{ 0 };           // (one GameFrame at a time; the camera hook runs on one thread)
  __int64 g_GfSoldier = 0;
  bool g_GfHasPlace = false;                   // a place known since the soldier was this one
  float g_GfPlace[3] = {};
  unsigned g_GfPlaceFrame = 0;
  ULONGLONG g_PosNext = 0, g_PosAt = 0, g_HealthNext = 0;
  bool g_PosHas = false;
  float g_PosPlace[3] = {};
  bool g_HealthHas = false;
  float g_HealthLast = 0.f;

  // Faith's client health, as Bodycam.cpp's ReadHealth reads it (false: not readable now)
  bool ReadClientHealth(__int64 soldier, float* health)
  {
    if (soldier < 0x10000)
      return false;
    __try
    {
      __int64 component = *(__int64 const*)(soldier + SoldierHealthOffset);
      if (component < 0x10000)
        return false;
      __int64 vtable = *(__int64 const*)component;
      if (*(__int64 const*)(vtable + HealthGetterSlot * 8) != Base() + HealthGetterRva)
        return false;
      *health = *(float const*)(component + HealthValueOffset);
      return Finite(*health);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  __int64 Thousandths(double v) { return (__int64)(v >= 0 ? v * 1000.0 + 0.5 : v * 1000.0 - 0.5); }

  void GameFrameWork(float const* m4x4, float const* place, __int64 soldier)
  {
    Setup();
    Keep(M_Client);
    Keep(M_Core);
    ULONGLONG now = GetTickCount64();
    // The soldier changed (death, respawn, load: as Hooks.cpp's NoteFaithSoldier)
    if (soldier != g_GfSoldier)
    {
      playlog::Note(K_FaithSoldier, g_GfSoldier, soldier, 0, 0, !soldier ? "gone" : !g_GfSoldier ? "new" : "replaced");
      g_GfSoldier = soldier;
      g_GfHasPlace = false;
      g_PosHas = false;
      g_HealthHas = false;
    }
    // A jump: more than JumpMetres from her last place with the same soldier (fast travel, a teleport)
    if (place)
    {
      if (g_GfHasPlace)
      {
        float dx = place[0] - g_GfPlace[0], dy = place[1] - g_GfPlace[1], dz = place[2] - g_GfPlace[2];
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dist > JumpMetres)
        {
          Fields f;
          FieldsInit(f);
          AddHex(f, "soldier", (unsigned __int64)soldier);
          AddVec3(f, "from", g_GfPlace[0], g_GfPlace[1], g_GfPlace[2]);
          AddVec3(f, "to", place[0], place[1], place[2]);
          AddFloat(f, "dist", dist);
          AddUint(f, "frames", playlog::Frame() - g_GfPlaceFrame);
          playlog::NoteFields(K_FaithJump, f);
        }
      }
      memcpy(g_GfPlace, place, sizeof(g_GfPlace));
      g_GfHasPlace = true;
      g_GfPlaceFrame = playlog::Frame();
    }
    // faith.pos, once a second (always written)
    if (now >= g_PosNext)
    {
      g_PosNext = now + PosEveryMs;
      Fields f;
      FieldsInit(f);
      AddHex(f, "soldier", (unsigned __int64)soldier);
      if (place && m4x4 && Finite(m4x4[8]) && Finite(m4x4[10]))
        AddFloat(f, "heading", atan2f(m4x4[8], m4x4[10]) * 57.29577951308232);   // (as CameraManager::GetFaithPlace)
      else
        AddFloat(f, "heading", NaN());
      if (place && g_PosHas && now > g_PosAt)
      {
        float dx = place[0] - g_PosPlace[0], dz = place[2] - g_PosPlace[2];
        AddFloat(f, "speed_h", sqrtf(dx * dx + dz * dz) / ((now - g_PosAt) / 1000.0));
      }
      float tod = util::ServerTimeOfDaySeconds();
      AddFloat(f, "tod", tod >= 0.f ? tod / 3600.0 : NaN());
      playlog::NoteFields(K_FaithPos, f);
      g_PosHas = place != nullptr;
      if (place)
        memcpy(g_PosPlace, place, sizeof(g_PosPlace));
      g_PosAt = now;
    }
    // faith.health, 10 times a second, on a change of 1 or more or across 0
    if (soldier && now >= g_HealthNext && g_HealthCode.load(std::memory_order_relaxed) == 1)
    {
      g_HealthNext = now + HealthEveryMs;
      float health = 0.f;
      if (ReadClientHealth(soldier, &health) &&
          (!g_HealthHas || fabsf(health - g_HealthLast) >= 1.f || (health <= 0.f) != (g_HealthLast <= 0.f)))
      {
        playlog::Note(K_FaithHealth, Thousandths(health));
        g_HealthHas = true;
        g_HealthLast = health;
      }
    }
  }

  // -------------------------------------------------------------------------------------------------------------------
  // The server's update: the level (each update), the missions and the checkpoint (once a second)
  // -------------------------------------------------------------------------------------------------------------------
  std::atomic<int> g_ServerBusy{ 0 };         // (one at a time: Server::update can run on a job's thread or the main
                                               // loop's, review 07 item 5; whether two ever overlap isn't known)
  std::atomic<unsigned> g_ServerTicks{ 0 };
  std::atomic<int> g_LevelChain{ -1 };        // -1 not read yet, 0 no level (between levels), 1 read, 2 unreadable
  ULONGLONG g_ServerNext = 0;

  struct LevelPtrs
  {
    __int64 World, Level, Data;
  };
  // 1 a level, 0 none (between levels), 2 unreadable
  int ReadLevelPtrs(LevelPtrs* p)
  {
    p->World = p->Level = p->Data = 0;
    __try
    {
      p->World = *(__int64 const*)(Base() + ServerWorldRva);
      if (p->World < 0x10000)
        return 0;
      p->Level = *(__int64 const*)(p->World + WorldLevelOffset);
      if (p->Level < 0x10000)
        return 0;
      p->Data = *(__int64 const*)(p->Level + LevelDataOffset);
      return p->Data >= 0x10000 ? 1 : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 2;
    }
  }

  struct LevelInfo
  {
    __int64 Name;                              // the data's name (a char*)
    __int64 LevelB;                            // our cross-check's level
    __int64 SetupName, StartPoint;             // its LevelSetup's (char*)
    unsigned Difficulty;
    unsigned char IsSave, Persist;
    bool SetupRead;
  };
  void ReadLevelInfo(LevelPtrs const& p, LevelInfo* i)
  {
    memset(i, 0, sizeof(*i));
    __try
    {
      i->Name = *(__int64 const*)(p.Data + DataNameOffset);
      __int64 context = *(__int64 const*)(Base() + ServerContextRva);
      if (context < 0x10000)
        return;
      __int64 at = *(__int64 const*)(context + ContextLevelOffset);
      if (at < 0x10000 + ContextLevelBack)
        return;
      i->LevelB = at - ContextLevelBack;
      __int64 setup = i->LevelB + LevelSetupOffset;
      i->SetupName = *(__int64 const*)setup;
      i->Difficulty = *(unsigned const*)(setup + SetupDifficultyOffset);
      i->StartPoint = *(__int64 const*)(setup + SetupStartPointOffset);
      i->IsSave = *(unsigned char const*)(setup + SetupIsSaveOffset);
      i->Persist = *(unsigned char const*)(setup + SetupPersistOffset);
      i->SetupRead = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  bool g_LvHas = false;
  LevelPtrs g_Lv = {};
  char g_LvName[128] = "";
  bool g_LvScreen = false;

  void PollLevel()
  {
    LevelPtrs p;
    int got = ReadLevelPtrs(&p);
    g_LevelChain.store(got, std::memory_order_relaxed);
    bool screen = util::hooks::LoadScreenShown();
    bool screenGone = g_LvScreen && !screen;
    g_LvScreen = screen;
    if (got != 1)
    {
      if (g_LvHas && got == 0)
      {
        playlog::Note(K_LevelUnload, g_Lv.World, g_Lv.Level, 0, 0, g_LvName);
        g_LvHas = false;
        g_LvName[0] = 0;
      }
      return;
    }
    bool changed = !g_LvHas || p.World != g_Lv.World || p.Level != g_Lv.Level || p.Data != g_Lv.Data;
    // The name is read again when a pointer changed, at a loading screen's end (review 07 item 19: a name freed and
    // made again at the same address) and while it's still empty
    if (!changed && !screenGone && g_LvName[0])
      return;
    LevelInfo info;
    ReadLevelInfo(p, &info);
    char name[sizeof(g_LvName)];
    unsigned char trunc = 0;
    CopyText(name, (int)sizeof(name) - 1, info.Name, &trunc);
    if (!changed && !strcmp(name, g_LvName))
      return;
    if (changed && g_LvHas)
      playlog::Note(K_LevelUnload, g_Lv.World, g_Lv.Level, 0, 0, g_LvName);   // (another level with no gap between)
    Fields f;
    FieldsInit(f);
    AddHex(f, "world", (unsigned __int64)p.World);
    AddHex(f, "level", (unsigned __int64)p.Level);
    AddHex(f, "data", (unsigned __int64)p.Data);
    if (!changed)
      AddBool(f, "renamed", true);
    AddBool(f, "level_b_same", info.LevelB == p.Level);
    if (info.SetupRead)
    {
      AddBool(f, "is_save_game", info.IsSave != 0);
      AddBool(f, "has_persistent_save", info.Persist != 0);
      AddUint(f, "difficulty_raw", info.Difficulty);
    }
    AddStr(f, "name", name, 96);
    AddStr(f, "alt_name", info.SetupRead ? Ptr(info.SetupName) : nullptr, 48);
    AddStr(f, "start_point", info.SetupRead ? Ptr(info.StartPoint) : nullptr, 48);
    playlog::NoteFields(K_LevelLoad, f);
    memcpy(g_LvName, name, sizeof(g_LvName));
    g_Lv = p;
    g_LvHas = true;
  }

  // The missions: replay_assetlog::MissionsNow once a second (a static buffer: about 35 KB, too much for a job
  // thread's stack: review 07 item 18)
  replay_assetlog::MissionNow g_MissionsNow[MissionsMost];
  struct MissionTrack
  {
    __int64 Entity;
    unsigned char State[MissionStateSize];
    bool StateKnown, Present;
  };
  MissionTrack g_Tracked[MissionsMost];
  int g_TrackedCount = 0;

  // Its 24 state bytes, its vtable checked again right before (freed since MissionsNow's list was copied: review 07
  // item 18)
  bool ReadMissionState(__int64 entity, unsigned char* out)
  {
    if (entity < 0x10000)
      return false;
    __try
    {
      if (*(__int64 const*)entity != Base() + MissionVTableRva)
        return false;
      memcpy(out, (void const*)(entity + MissionStateFrom), MissionStateSize);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  struct MissionAsset
  {
    __int64 Data, Asset;
    bool DataRead, AssetRead;
    unsigned char DataBytes[MissionDataBytes];   // data + 0x28 .. + 0x47
    int Type, Reputation, Currency;
    __int64 CompletedName, AvailableName;        // the flags' names (char*), 0 none
    unsigned CompletedHash, AvailableHash;
    bool CompletedFlag, AvailableFlag;
  };
  void ReadMissionAsset(__int64 entity, MissionAsset* a)
  {
    memset(a, 0, sizeof(*a));
    __try
    {
      if (*(__int64 const*)entity != Base() + MissionVTableRva)
        return;
      a->Data = *(__int64 const*)(entity + MissionDataOffset);
      if (a->Data < 0x10000)
        return;
      memcpy(a->DataBytes, (void const*)(a->Data + MissionDataFrom), MissionDataBytes);
      a->DataRead = true;
      a->Asset = *(__int64 const*)(a->Data + MissionAssetOffset);
      if (a->Asset < 0x10000)
        return;
      a->Type = *(int const*)(a->Asset + AssetTypeOffset);
      a->Reputation = *(int const*)(a->Asset + AssetReputationOffset);
      a->Currency = *(int const*)(a->Asset + AssetCurrencyOffset);
      a->AssetRead = true;
      __int64 completed = *(__int64 const*)(a->Asset + AssetCompletedFlagOffset);
      if (completed >= 0x10000)
      {
        a->CompletedFlag = true;
        a->CompletedHash = *(unsigned const*)(completed + FlagHashOffset);
        a->CompletedName = *(__int64 const*)(completed + FlagNameOffset);
      }
      __int64 available = *(__int64 const*)(a->Asset + AssetAvailableFlagOffset);
      if (available >= 0x10000)
      {
        a->AvailableFlag = true;
        a->AvailableHash = *(unsigned const*)(available + FlagHashOffset);
        a->AvailableName = *(__int64 const*)(available + FlagNameOffset);
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  unsigned U32Of(unsigned char const* p) { unsigned v; memcpy(&v, p, 4); return v; }
  float F32Of(unsigned char const* p) { float v; memcpy(&v, p, 4); return v; }

  // A mission's flag names, whole up to FlagNameMost (the 2026-11-24 run cut them at 48: 24 of its completed flags), each
  // copied once into a local (CopyText's own __try) so its room is known before it's added
  const int FlagNameMost = 120;
  struct FlagNames
  {
    char Completed[FlagNameMost + 1], Available[FlagNameMost + 1];
    int CompletedLen, AvailableLen;
    unsigned char CompletedCut, AvailableCut;  // 1 longer than FlagNameMost, 2 cut by a fault
    bool CompletedNull, AvailableNull;         // the flag's name pointer isn't one (written null)
  };
  void ReadFlagNames(MissionAsset const& a, FlagNames* n)
  {
    n->CompletedLen = n->AvailableLen = 0;
    n->CompletedCut = n->AvailableCut = 0;
    n->Completed[0] = n->Available[0] = 0;
    n->CompletedNull = a.CompletedFlag && !Ptr(a.CompletedName);
    n->AvailableNull = a.AvailableFlag && !Ptr(a.AvailableName);
    if (a.CompletedFlag && !n->CompletedNull)
      n->CompletedLen = CopyText(n->Completed, FlagNameMost, a.CompletedName, &n->CompletedCut);
    if (a.AvailableFlag && !n->AvailableNull)
      n->AvailableLen = CopyText(n->Available, FlagNameMost, a.AvailableName, &n->AvailableCut);
  }
  // The fields and the text bytes AddFlagNames adds
  int FlagNameFields(MissionAsset const& a, FlagNames const& n)
  {
    return (a.CompletedFlag ? 1 + (n.CompletedCut ? 1 : 0) : 0) + (a.AvailableFlag ? 1 + (n.AvailableCut ? 1 : 0) : 0);
  }
  int FlagNameText(FlagNames const& n)
  {
    return n.CompletedLen + n.AvailableLen + (n.CompletedCut ? 6 : 0) + (n.AvailableCut ? 6 : 0);
  }
  void AddFlagNames(Fields& f, MissionAsset const& a, FlagNames const& n)
  {
    if (a.CompletedFlag)
    {
      AddStr(f, "completed_flag", n.CompletedNull ? nullptr : n.Completed, FlagNameMost);
      if (n.CompletedCut)
        AddStr(f, "completed_flag_cut", n.CompletedCut == 2 ? "fault" : "longer");
    }
    if (a.AvailableFlag)
    {
      AddStr(f, "available_flag", n.AvailableNull ? nullptr : n.Available, FlagNameMost);
      if (n.AvailableCut)
        AddStr(f, "available_flag_cut", n.AvailableCut == 2 ? "fault" : "longer");
    }
  }

  // mission.seen; the flags' names on it when they fit (all of the 2026-11-24 run's would have: at most 37 + 51 + 47
  // bytes), else on an info line of their own right after it, {"of":"mission.flags"}, and "flags_in" says so
  void NoteMissionSeen(replay_assetlog::MissionNow const& m, MissionAsset const& a)
  {
    FlagNames names;
    ReadFlagNames(a, &names);
    Fields f;
    FieldsInit(f);
    AddHex(f, "entity", (unsigned __int64)m.Entity);
    AddInt(f, "index", m.Index);
    AddHex(f, "sublevel", (unsigned __int64)m.SubLevel);
    AddHex(f, "presublevel", (unsigned __int64)m.PreSubLevel);
    if (a.AssetRead)
    {
      AddInt(f, "type", a.Type);
      AddInt(f, "reputation", a.Reputation);
      AddInt(f, "currency", a.Currency);
    }
    if (a.CompletedFlag)
      AddHex(f, "completed_hash", a.CompletedHash);
    if (a.AvailableFlag)
      AddHex(f, "available_hash", a.AvailableHash);
    AddStr(f, "name", m.Name, 80);
    bool here = FieldsRoom(f, FlagNameFields(a, names)) >= FlagNameText(names);
    if (here)
      AddFlagNames(f, a, names);
    else
      AddStr(f, "flags_in", "mission.flags");
    playlog::NoteFields(K_MissionSeen, f);
    if (here)
      return;
    Fields g;
    FieldsInit(g);
    AddStr(g, "of", "mission.flags");
    AddHex(g, "entity", (unsigned __int64)m.Entity);
    AddFlagNames(g, a, names);
    playlog::NoteFields(K_Info, g);
  }

  // Its data's settings, first sight only (the names: our type list's PamMissionEntityData). + 0x45 by its offset only:
  // the type list names it ReloadFromLastCheckpointOnFail, but in the 2026-11-24 run it didn't say which death reloads
  // the level (4 of the 10 checkpoint reloads had it 0: Kingdom, Family Matters, Tickets, Please, The Shard; 2 of the 3
  // respawns in place had it 1), so the name's claim isn't written (Research_Playthrough_2026-11-25.md 2.2, 7.2 #4)
  void NoteMissionData(__int64 entity, MissionAsset const& a)
  {
    if (!a.DataRead)
      return;
    unsigned char const* d = a.DataBytes;   // data + 0x28 on
    Fields f;
    FieldsInit(f);
    AddStr(f, "of", "mission.data");
    AddHex(f, "entity", (unsigned __int64)entity);
    AddHex(f, "data", (unsigned __int64)a.Data);
    AddBool(f, "enabled", d[0x40 - MissionDataFrom] != 0);
    AddBool(f, "stream_in_on_available", d[0x41 - MissionDataFrom] != 0);
    AddBool(f, "stream_out_on_completed", d[0x42 - MissionDataFrom] != 0);
    AddBool(f, "stream_out_on_fail", d[0x43 - MissionDataFrom] != 0);
    AddBool(f, "stream_out_on_abort", d[0x44 - MissionDataFrom] != 0);
    AddUint(f, "u8_45", d[0x45 - MissionDataFrom]);
    AddBool(f, "enable_city_alert_during_mission", d[0x46 - MissionDataFrom] != 0);
    AddBool(f, "allow_stream_in_when_already_inside", d[0x47 - MissionDataFrom] != 0);
    AddFloat(f, "reenable_on_abort_delay", F32Of(d + 0x28 - MissionDataFrom));
    AddFloat(f, "reenable_on_completed_delay", F32Of(d + 0x2C - MissionDataFrom));
    AddFloat(f, "stream_out_on_completed_radius", F32Of(d + 0x30 - MissionDataFrom));
    AddFloat(f, "stream_out_on_completed_delay", F32Of(d + 0x34 - MissionDataFrom));
    AddFloat(f, "stream_out_on_aborted_delay", F32Of(d + 0x38 - MissionDataFrom));
    AddInt(f, "available_probability", (int)U32Of(d + 0x3C - MissionDataFrom));
    playlog::NoteFields(K_Info, f);
  }

  // mission.state: its 24 bytes (+ 0x110 .. + 0x127) at first sight and on a change, the known ones named by
  // ReplayAssetLog.cpp's LookAtMissions line (running + 0x11F, step + 0x124; the rest by their offsets only)
  void NoteMissionState(__int64 entity, unsigned char const* before, unsigned char const* after)
  {
    Fields f;
    FieldsInit(f);
    AddHex(f, "entity", (unsigned __int64)entity);
    AddBool(f, "running", after[0x11F - MissionStateFrom] != 0);
    AddInt(f, "step", (int)U32Of(after + 0x124 - MissionStateFrom));
    if (!before)
      AddBool(f, "first", true);
    AddHex(f, "u32_110", U32Of(after));
    AddFloat(f, "reenable_at_114", F32Of(after + 0x114 - MissionStateFrom));
    AddFloat(f, "stream_out_at_118", F32Of(after + 0x118 - MissionStateFrom));
    AddHex(f, "u32_11C", U32Of(after + 0x11C - MissionStateFrom));
    AddHex(f, "u32_120", U32Of(after + 0x120 - MissionStateFrom));
    if (before)
      AddBytes(f, "before", before, MissionStateSize);
    AddBytes(f, "after", after, MissionStateSize);
    playlog::NoteFields(K_MissionState, f);
  }

  void PollMissions()
  {
    if (!replay_assetlog::MissionsHooked())
      return;
    int n = replay_assetlog::MissionsNow(g_MissionsNow, MissionsMost);
    for (int i = 0; i < g_TrackedCount; ++i)
      g_Tracked[i].Present = false;
    for (int k = 0; k < n; ++k)
    {
      replay_assetlog::MissionNow const& m = g_MissionsNow[k];
      MissionTrack* t = nullptr;
      for (int i = 0; i < g_TrackedCount && !t; ++i)
        if (g_Tracked[i].Entity == m.Entity)
          t = &g_Tracked[i];
      unsigned char state[MissionStateSize];
      if (!t)
      {
        if (g_TrackedCount >= MissionsMost)
          continue;
        t = &g_Tracked[g_TrackedCount++];
        memset(t, 0, sizeof(*t));
        t->Entity = m.Entity;
        MissionAsset a;
        ReadMissionAsset(m.Entity, &a);
        NoteMissionSeen(m, a);
        NoteMissionData(m.Entity, a);
        if (ReadMissionState(m.Entity, state))
        {
          NoteMissionState(m.Entity, nullptr, state);
          memcpy(t->State, state, sizeof(state));
          t->StateKnown = true;
        }
      }
      else if (ReadMissionState(m.Entity, state))
      {
        if (!t->StateKnown || memcmp(t->State, state, sizeof(state)))
          NoteMissionState(m.Entity, t->StateKnown ? t->State : nullptr, state);
        memcpy(t->State, state, sizeof(state));
        t->StateKnown = true;
      }
      t->Present = true;
    }
    // Gone from the list (destroyed: ReplayAssetLog's hMissionDtor took it out; its own tap notes it too, the writer
    // keeps one)
    for (int i = 0; i < g_TrackedCount;)
    {
      if (g_Tracked[i].Present)
      {
        ++i;
        continue;
      }
      Fields f;
      FieldsInit(f);
      AddHex(f, "entity", (unsigned __int64)g_Tracked[i].Entity);
      AddStr(f, "how", "gone from the missions' list");
      playlog::NoteFields(K_MissionGone, f);
      g_Tracked[i] = g_Tracked[--g_TrackedCount];
    }
  }

  // The checkpoint transform (review 08 item 17b), once a second, on a change
  __int64 g_CpManager = 0;
  unsigned char g_Cp[CheckpointBytes];
  bool g_CpKnown = false;

  bool ReadCheckpoint(__int64* manager, unsigned char* out)
  {
    *manager = 0;
    __try
    {
      __int64 m = *(__int64 const*)(Base() + ProgressionRva);
      if (m < 0x10000 || *(__int64 const*)m != Base() + ProgressionVTableRva)
        return false;
      memcpy(out, (void const*)(m + CheckpointOffset), CheckpointBytes);
      *manager = m;
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  void PollCheckpoint()
  {
    __int64 manager = 0;
    unsigned char now[CheckpointBytes];
    if (!ReadCheckpoint(&manager, now))
      return;
    bool first = !g_CpKnown || manager != g_CpManager;
    if (!first && !memcmp(now, g_Cp, sizeof(now)))
      return;
    Fields f;
    FieldsInit(f);
    AddHex(f, "transform", (unsigned __int64)(manager + CheckpointOffset));
    AddHex(f, "manager", (unsigned __int64)manager);
    if (first)
      AddBool(f, "first", true);
    AddVec3(f, "trans", F32Of(now + 48), F32Of(now + 52), F32Of(now + 56));
    AddBytes(f, "raw", now, CheckpointBytes);
    AddStr(f, "src", "GridNode missions-objectives-checkpoints.md (no status label): a LinearTransform; untested");
    playlog::NoteFields(K_Checkpoint, f);
    memcpy(g_Cp, now, sizeof(now));
    g_CpManager = manager;
    g_CpKnown = true;
  }

  // -------------------------------------------------------------------------------------------------------------------
  // The render thread (perf::FrameStart: every Present after the first)
  // -------------------------------------------------------------------------------------------------------------------
  std::atomic<int> g_RenderBusy{ 0 };
  ULONGLONG g_SourcesAt = 0, g_WeatherAt = 0;

  char* PutText(char* p, char* end, char const* s)
  {
    while (s && *s && p < end)
      *p++ = *s++;
    return p;
  }
  char* PutUint(char* p, char* end, unsigned __int64 v)
  {
    char t[24];
    int n = 0;
    do
    {
      t[n++] = (char)('0' + v % 10);
      v /= 10;
    } while (v);
    while (n && p < end)
      *p++ = t[--n];
    return p;
  }

  // Which sources are live (review 07 item 1, review 08 item 9: on the render thread, never the writer). Two lines when
  // hooks failed: their names in the second.
  void NoteSources(char const* why)
  {
    std::vector<std::string> failed = util::hooks::FailedHooks();
    char listening[96];
    char* p = listening;
    char* end = listening + sizeof(listening) - 1;
    for (int m = 0; m < M_Count; ++m)
    {
      if (m)
        p = PutText(p, end, ", ");
      p = PutText(p, end, ManagerNames[m]);
      p = PutText(p, end, " ");
      p = PutUint(p, end, (unsigned)g_MgrCategories[m].load());
      p = PutText(p, end, " (");
      p = PutUint(p, end, g_MgrTimes[m].load());
      p = PutText(p, end, "x)");
    }
    *p = 0;
    Fields f;
    FieldsInit(f);
    AddBool(f, "server_update", faith_outfit::IsAvailable());
    AddUint(f, "server_ticks", g_ServerTicks.load());
    AddBool(f, "missions_hooked", replay_assetlog::MissionsHooked());
    AddBool(f, "sublevels_known", story_reads::SubLevelsKnown());
    AddBool(f, "progression_known", story_reads::ProgressionKnown());
    AddBool(f, "mecmp", util::IsMecmpLoaded());
    AddBool(f, "diagnostics", util::DiagnosticsOn());
    AddInt(f, "listener_code", g_RegisterCode.load());
    AddInt(f, "health_getter", g_HealthCode.load());
    AddInt(f, "class_names", g_ClassLayout.load());
    AddInt(f, "level_chain", g_LevelChain.load());
    AddBool(f, "tod_clock", util::ServerTimeOfDayClockKnown());
    AddInt(f, "failed_hooks", (int)failed.size());
    AddStr(f, "why", why, 24);
    AddStr(f, "listening", listening, 96);
    playlog::NoteFields(K_Sources, f);
    if (failed.empty())
      return;
    char names[400];
    p = names;
    end = names + sizeof(names) - 1;
    for (size_t i = 0; i < failed.size() && p < end; ++i)
    {
      if (i)
        p = PutText(p, end, ", ");
      p = PutText(p, end, failed[i].c_str());
    }
    *p = 0;
    Fields g;
    FieldsInit(g);
    AddStr(g, "why", "the hooks that couldn't be made");
    AddStr(g, "failed_hook_names", names, 380);
    playlog::NoteFields(K_Sources, g);
  }

  // -------------------------------------------------------------------------------------------------------------------
  // The hooks' taps: their reads
  // -------------------------------------------------------------------------------------------------------------------
  struct SpawnerData
  {
    int Max, Team, Index;
    unsigned char Enabled, AutoSpawn;
    __int64 Template[3];                       // the assets (Template, Template2, Template3), 0 none
    __int64 Name[3];                           // their names (char*)
    bool Read;
  };
  void ReadSpawnerData(__int64 data, SpawnerData* s)
  {
    memset(s, 0, sizeof(*s));
    if (data < 0x10000)
      return;
    __try
    {
      s->Team = *(int const*)(data + SpawnTeamOffset);
      s->Max = *(int const*)(data + SpawnMaxOffset);
      s->Enabled = *(unsigned char const*)(data + SpawnEnabledOffset);
      s->AutoSpawn = *(unsigned char const*)(data + SpawnAutoOffset);
      s->Index = *(int const*)(data + SpawnIndexOffset);
      s->Template[0] = *(__int64 const*)(data + SpawnTemplateOffset);
      s->Template[1] = *(__int64 const*)(data + SpawnTemplate2Offset);
      s->Template[2] = *(__int64 const*)(data + SpawnTemplate3Offset);
      s->Read = true;
      for (int i = 0; i < 3; ++i)
        if (s->Template[i] >= 0x10000)
          s->Name[i] = *(__int64 const*)(s->Template[i] + AssetNameOffset);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  bool ContainsNoCase(char const* text, char const* part)
  {
    for (; *text; ++text)
    {
      int i = 0;
      while (part[i] && text[i])
      {
        char a = text[i], b = part[i];
        if (a >= 'A' && a <= 'Z')
          a = (char)(a + 32);
        if (a != b)
          break;
        ++i;
      }
      if (!part[i])
        return true;
    }
    return false;
  }

  struct DamageRead
  {
    float Amount, MaxHealth;
    unsigned AmountRaw;
    __int64 VTable;
    bool AmountRead, MaxRead;
  };
  void ReadDamage(__int64 component, __int64 info, DamageRead* d)
  {
    memset(d, 0, sizeof(*d));
    __try
    {
      if (info >= 0x10000)
      {
        d->AmountRaw = *(unsigned const*)(info + DamageAmountOffset);
        memcpy(&d->Amount, &d->AmountRaw, 4);
        d->AmountRead = true;
      }
      if (component >= 0x10000)
      {
        d->VTable = *(__int64 const*)component;
        d->MaxHealth = *(float const*)(component + MaxHealthOffset);
        d->MaxRead = true;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  bool ReadFloat(__int64 at, float* out)
  {
    if (at < 0x10000)
      return false;
    __try
    {
      *out = *(float const*)at;
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  std::atomic<unsigned> g_DamageHits{ 0 };

  char const* StreamEventName(unsigned id)
  {
    return id == StreamInId ? "StreamIn" : id == StreamOutId ? "StreamOut" : id == PreloadId ? "Preload" : "another";
  }

  // -------------------------------------------------------------------------------------------------------------------
  // The hooks' taps that read: characters, drones and vehicles gone or asked to go, sub-levels asked to unload, voice
  // lines, bundles (the reads named with the constants above). Called only from the hooks, outside their locks.
  // -------------------------------------------------------------------------------------------------------------------
  enum EntityClass { EC_Other = 0, EC_ServerCharacter, EC_ServerDrone, EC_ServerVehicle, EC_ClientCharacter };
  int ClassOfVTable(__int64 vtable)
  {
    __int64 base = Base();
    return vtable == base + ServerCharacterVTableRva ? EC_ServerCharacter : vtable == base + ServerDroneVTableRva ?
      EC_ServerDrone : vtable == base + ServerVehicleVTableRva ? EC_ServerVehicle : vtable == base + ClientCharacterVTableRva ?
      EC_ClientCharacter : EC_Other;
  }
  bool IsServerClass(int c) { return c == EC_ServerCharacter || c == EC_ServerDrone || c == EC_ServerVehicle; }

  struct EntityRead
  {
    __int64 VTable;
    unsigned Flags;
    float Place[3];
    int Class;
    bool Read, FlagsRead, PlaceRead;
  };
  // Its vtable; for a server character, drone or vehicle its flags and its place (see the constants)
  void ReadEntity(__int64 entity, EntityRead* r)
  {
    memset(r, 0, sizeof(*r));
    if (entity < 0x10000)
      return;
    __try
    {
      r->VTable = *(__int64 const*)entity;
      r->Read = true;
      r->Class = ClassOfVTable(r->VTable);
      if (!IsServerClass(r->Class))
        return;
      r->Flags = *(unsigned const*)(entity + EntityFlagsOffset);
      r->FlagsRead = true;
      unsigned char const* components = *(unsigned char const* const*)(entity + EntityComponentsOffset);
      if ((__int64)components < 0x10000)
        return;
      memcpy(r->Place, components + ComponentsPlaceFrom + ((__int64)components[9] + 2 * components[0xA]) * ComponentsPlaceStride,
        sizeof(r->Place));
      r->PlaceRead = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  // An entity's fields: entity, its vtable (an RVA when in the game's image), class (the getType read, ClassNameOf:
  // none until the layout check after the first Present), and for a server one going and place (null: not readable)
  void AddEntityFields(Fields& f, __int64 entity, EntityRead const& r)
  {
    AddHex(f, "entity", (unsigned __int64)entity);
    if (!r.Read)
    {
      AddBool(f, "entity_unreadable", true);
      return;
    }
    if (InImage(r.VTable, 8))
      AddHex(f, "vtable_rva", (unsigned __int64)(r.VTable - Base()));
    else
      AddHex(f, "vtable", (unsigned __int64)r.VTable);
    char name[ClassNameMost + 1];
    if (ClassNameOf(entity, name, ClassNameMost, false) > 0)
      AddStr(f, "class", name, ClassNameMost);
    if (!IsServerClass(r.Class))
      return;
    if (r.FlagsRead)
      AddBool(f, "going", (r.Flags & EntityGoingFlag) != 0);
    if (r.PlaceRead && Finite(r.Place[0]) && Finite(r.Place[1]) && Finite(r.Place[2]))
      AddVec3(f, "place", r.Place[0], r.Place[1], r.Place[2]);
    else
      AddStr(f, "place", nullptr);
  }

  struct UnloadRead
  {
    unsigned Id;
    __int64 Container;
    bool Read;
  };
  void ReadUnload(__int64 request, UnloadRead* u)
  {
    memset(u, 0, sizeof(*u));
    if (request < 0x10000)
      return;
    __try
    {
      u->Id = *(unsigned const*)(request + UnloadIdOffset);
      u->Container = *(__int64 const*)(request + UnloadContainerOffset);
      u->Read = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  struct VoiceLineRead
  {
    int Slot;
    unsigned char Stream[WaveStreamBytes];
    bool SlotRead, StreamRead;
  };
  // The slot the game gave (only when it queued the line: Hooks.cpp's "queued && slot ? *slot : 0", read here inside
  // __try, review 07 item 22), then the wave's stream id (ReadBytes: its own __try)
  void ReadVoiceLine(__int64 wave, int const* slot, bool queued, VoiceLineRead* v)
  {
    memset(v, 0, sizeof(*v));
    __try
    {
      if (!queued || !slot)
        v->SlotRead = true;              // (0: no slot given)
      else if ((__int64)slot >= 0x10000)
      {
        v->Slot = *slot;
        v->SlotRead = true;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      v->Slot = 0;
      v->SlotRead = false;
    }
    v->StreamRead = wave >= 0x10000 + WaveStreamBack && ReadBytes(v->Stream, wave - WaveStreamBack, WaveStreamBytes);
  }

  // A name as ReplayAssetLog.cpp's ReadName takes it: up to the first byte that isn't printable; "" if the read faults
  // (ReadName's single read gives "" then too). A byte loop, so a short name before an unreadable page is kept (review
  // 07 item 25).
  int CopyPrintable(char* out, int most, __int64 at)
  {
    unsigned char trunc = 0;
    int n = CopyText(out, most, at, &trunc);
    if (trunc == 2)
      n = 0;
    for (int i = 0; i < n; ++i)
      if ((unsigned char)out[i] < 0x20 || (unsigned char)out[i] > 0x7E)
      {
        n = i;
        break;
      }
    out[n] = 0;
    return n;
  }
  int CompartmentNameOf(unsigned compartment, char* out, int most)
  {
    out[0] = 0;
    if (compartment >= Compartments)
      return 0;
    __int64 entry = ReadQ(Base() + CompartmentTableRva + (__int64)compartment * 8);
    if (entry < 0x10000)
      return 0;
    return CopyPrintable(out, most, ReadQ(entry + CompartmentNameOffset));
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// The producers (PlaythroughLog.h's inline wrappers test g_On before these; each tests it again)
// ---------------------------------------------------------------------------------------------------------------------
void playlog::impl::GameFrame(const float* m4x4, __int64 soldier, bool cameraOn, bool replayBusy)
{
  if (!playlog::On())
    return;
  float place[3];
  bool hasPlace = m4x4 && Finite(m4x4[12]) && Finite(m4x4[13]) && Finite(m4x4[14]);
  if (hasPlace)
  {
    place[0] = m4x4[12];
    place[1] = m4x4[13];
    place[2] = m4x4[14];
  }
  playlog::StampGameFrame(hasPlace ? place : nullptr);
  playlog::SetTools(cameraOn, replayBusy);
  if (!playlog::Presented() || g_GameBusy.exchange(1, std::memory_order_acquire))
    return;
  GameFrameWork(m4x4, hasPlace ? place : nullptr, soldier);
  g_GameBusy.store(0, std::memory_order_release);
}

void playlog::impl::ServerTick()
{
  if (!playlog::On())
    return;
  playlog::StampServer();
  g_ServerTicks.fetch_add(1, std::memory_order_relaxed);
  if (!playlog::Presented() || g_ServerBusy.exchange(1, std::memory_order_acquire))
    return;
  Setup();
  Keep(M_Server);
  PollLevel();
  ULONGLONG now = GetTickCount64();
  if (now >= g_ServerNext)
  {
    g_ServerNext = now + MissionsEveryMs;
    PollMissions();
    PollCheckpoint();
  }
  g_ServerBusy.store(0, std::memory_order_release);
}

void playlog::impl::FrameTime(float ms)
{
  if (!playlog::On())
    return;
  playlog::StampPresent(ms);
  if (g_RenderBusy.exchange(1, std::memory_order_acquire))
    return;
  // frame.hitch: 100 ms or more while the game's loading flag is down ("loading" then: the messages' loading state,
  // MsgLoading: the start-up loads have no loading screen); frame.gap: a second or more, with the L / P state
  if (ms >= 100.f)
  {
    bool loading = gamestate::Loading();
    bool msgs = playlog::MsgLoading();
    if (ms >= 1000.f)
      playlog::Note(K_FrameGap, Thousandths(ms), loading || msgs, gamestate::Paused(), msgs);
    else if (!loading)
      playlog::Note(K_FrameHitch, Thousandths(ms), msgs, msgs);
  }
  ULONGLONG now = GetTickCount64();
  // The tools' rain and snow, once a second (weather's getters take its mutex: here, never on the writer)
  if (!g_WeatherAt || now - g_WeatherAt >= WeatherEveryMs)
  {
    g_WeatherAt = now;
    weather::RainyLook look = weather::GetRainyLook();
    weather::SnowFall snow = weather::GetSnow();
    playlog::SetWeather(look.On, look.Snowy, snow.Amount);
  }
  // The sources, at the first Present this sees and every minute
  if (!g_SourcesAt || now - g_SourcesAt >= SourcesEveryMs)
  {
    NoteSources(g_SourcesAt ? "every minute" : "first present");
    g_SourcesAt = now ? now : 1;
  }
  g_RenderBusy.store(0, std::memory_order_release);
}

void playlog::impl::SubLevelEvent(__int64 entity, unsigned id, bool fromMission, __int64 ret)
{
  if (!playlog::On())
    return;
  // (story_reads::SubLevelPhase: reads only, its own __try, Phase_Unknown and no name while its code isn't as known;
  // zeroed first: a fault inside the name leaves it unended, and it writes at most sizeof - 1 bytes of it)
  char bundle[128] = {};
  int phase = story_reads::SubLevelPhase(entity, bundle, sizeof(bundle));
  Fields f;
  FieldsInit(f);
  AddHex(f, "entity", (unsigned __int64)entity);
  AddHex(f, "event", id);
  AddBool(f, "from_mission", fromMission);
  AddHex(f, "caller_rva", (unsigned __int64)(ret - Base()));
  AddStr(f, "event_name", StreamEventName(id));
  AddStr(f, "phase_before", story_reads::PhaseText(phase));
  AddStr(f, "bundle", bundle, 127);
  playlog::NoteFields(K_SubLevelEvent, f);
}

void playlog::impl::SubLevelGone(__int64 entity)
{
  if (!playlog::On())
    return;
  char bundle[128] = {};   // (see SubLevelEvent)
  int phase = story_reads::SubLevelPhase(entity, bundle, sizeof(bundle));
  Fields f;
  FieldsInit(f);
  AddHex(f, "entity", (unsigned __int64)entity);
  AddStr(f, "phase", story_reads::PhaseText(phase));
  AddStr(f, "bundle", bundle, 127);
  playlog::NoteFields(K_SubLevelGone, f);
}

void playlog::impl::SpawnerMade(__int64 entity, __int64 data)
{
  if (!playlog::On() || !entity)
    return;   // (0: the constructor made none; the hook's site needs no test of its own)
  SpawnerData s;
  ReadSpawnerData(data, &s);
  char name[3][104];
  bool faith = false;
  for (int i = 0; i < 3; ++i)
  {
    unsigned char trunc = 0;
    CopyText(name[i], (int)sizeof(name[i]) - 1, s.Name[i], &trunc);
    faith = faith || ContainsNoCase(name[i], "spawntemplate_faith");
  }
  Fields f;
  FieldsInit(f);
  AddHex(f, "entity", (unsigned __int64)entity);
  AddHex(f, "data", (unsigned __int64)data);
  if (s.Read)
  {
    AddInt(f, "max", s.Max);
    AddInt(f, "team", s.Team);
    AddBool(f, "enabled_data", s.Enabled != 0);
    AddBool(f, "autospawn", s.AutoSpawn != 0);
    AddInt(f, "template_index", s.Index);
    AddBool(f, "faith_spawn", faith);
    // (a template not set when the spawner is made, or not resolved by then: "")
    AddStr(f, "template", name[0], 100);
    if (s.Template[1])
      AddStr(f, "template2", name[1], 64);
    if (s.Template[2])
      AddStr(f, "template3", name[2], 64);
  }
  else
    AddBool(f, "data_unreadable", true);
  playlog::NoteFields(K_SpawnerMade, f);
}

float playlog::impl::HealthOf(__int64 component)
{
  if (!playlog::On())
    return 0.f;
  float health = 0.f;
  return ReadFloat(component + HealthValueOffset, &health) ? health : NaN();
}

void playlog::impl::Damage(__int64 component, __int64 info, __int64* result, float before, float after, bool protectedHit)
{
  if (!playlog::On())
    return;
  DamageRead d;
  ReadDamage(component, info, &d);
  unsigned hit = g_DamageHits.fetch_add(1, std::memory_order_relaxed) + 1;
  // The first hits' raw bytes: the info's first 0x100 and the result's 0x24 (cause, instigator and type are to be found
  // from them)
  unsigned char raw[RawMost];
  int infoBytes = 0, resultBytes = 0;
  bool keepRaw = hit <= DamageRawHits;
  if (keepRaw)
  {
    memset(raw, 0, sizeof(raw));
    infoBytes = ReadSome(raw, info, DamageInfoBytes);
    resultBytes = ReadSome(raw + DamageInfoBytes, (__int64)result, DamageResultBytes);
  }
  Fields f;
  FieldsInit(f);
  AddHex(f, "component", (unsigned __int64)component);
  AddHex(f, "info", (unsigned __int64)info);
  AddHex(f, "result", (unsigned __int64)result);
  AddUint(f, "hit", hit);
  AddBool(f, "protected", protectedHit);
  AddBool(f, "human_health", d.VTable == Base() + HumanHealthVTableRva);
  if (d.AmountRead)
  {
    AddFloat(f, "damage", d.Amount);
    AddHex(f, "damage_raw", d.AmountRaw);
  }
  AddFloat(f, "health_before", before);
  AddFloat(f, "health_after", after);
  AddHex(f, "before_raw", FloatBits(before));
  AddHex(f, "after_raw", FloatBits(after));
  if (d.MaxRead)
    AddFloat(f, "max_health", d.MaxHealth);
  // (inferred from the hook's comment "kills at 0": this hit took it to 0 or less)
  AddBool(f, "killed", Finite(before) && Finite(after) && before > 0.f && after <= 0.f);
  if (keepRaw)
  {
    AddInt(f, "raw_info_bytes", infoBytes);
    AddInt(f, "raw_result_bytes", resultBytes);
  }
  playlog::NoteFields(K_FaithDamage, f);
  if (keepRaw)
    playlog::NoteRaw(K_FaithDamageRaw, raw, DamageInfoBytes + DamageResultBytes, component, info);
}

// hHumanDamage's own call of the game's function, made here so its site stays one line: Faith's health before and
// after it (HealthOf), then faith.damage. Nothing else of the game's is called. (Off, the header's wrapper makes the
// call alone, as the hook does today.)
__int64* playlog::impl::DamageThrough(tHumanDamageCall original, __int64 component, __int64* result, __int64 info)
{
  if (!playlog::On())
    return original(component, result, info);
  float before = impl::HealthOf(component);
  __int64* r = original(component, result, info);
  impl::Damage(component, info, r, before, impl::HealthOf(component), false);
  return r;
}

// The replay's protect branch (the hit left out: the health as it was, before and after)
void playlog::impl::DamageProtected(__int64 component, __int64 info, __int64* result)
{
  if (!playlog::On())
    return;
  float health = impl::HealthOf(component);
  impl::Damage(component, info, result, health, health, true);
}

// ---------------------------------------------------------------------------------------------------------------------
// The hooks' taps that read (see PlaythroughLog.h; their reads and where each comes from: the constants above). Each is
// called from its hook outside every lock the hook takes; each makes its game reads in the C-style functions above,
// then notes, outside any __try.
// ---------------------------------------------------------------------------------------------------------------------
void playlog::impl::CharGone(__int64 entity, int kind)
{
  if (!playlog::On() || (kind != K_CharGone && kind != K_ClientCharGone && kind != K_DroneGone && kind != K_VehicleGone))
    return;
  EntityRead r;
  ReadEntity(entity, &r);
  Fields f;
  FieldsInit(f);
  AddEntityFields(f, entity, r);
  playlog::NoteFields(kind, f);
}

void playlog::impl::DestroyRequest(__int64 entity, __int64 owner, __int64 returnAddress)
{
  if (!playlog::On())
    return;
  EntityRead r;
  ReadEntity(entity, &r);
  // (only a server character, drone or vehicle: design 1.3; the request is made for entities of every kind)
  if (!IsServerClass(r.Class))
    return;
  Fields f;
  FieldsInit(f);
  AddEntityFields(f, entity, r);
  AddHex(f, "owner", (unsigned __int64)owner);
  char name[ClassNameMost + 1];
  if (ClassNameOf(owner, name, ClassNameMost, false) > 0)
    AddStr(f, "owner_class", name, ClassNameMost);
  AddHex(f, "caller_rva", (unsigned __int64)(returnAddress - Base()));
  playlog::NoteFields(K_DestroyRequest, f);
}

void playlog::impl::SubLevelUnload(__int64 request, __int64 returnAddress)
{
  if (!playlog::On())
    return;
  UnloadRead u;
  ReadUnload(request, &u);
  Fields f;
  FieldsInit(f);
  if (u.Read)
  {
    AddHex(f, "id", u.Id);
    AddHex(f, "container", (unsigned __int64)u.Container);
    char name[ClassNameMost + 1];
    if (ClassNameOf(u.Container, name, ClassNameMost, false) > 0)
      AddStr(f, "container_class", name, ClassNameMost);
  }
  else
  {
    AddHex(f, "request", (unsigned __int64)request);
    AddBool(f, "request_unreadable", true);
  }
  AddBool(f, "from_streaming_update", returnAddress == Base() + SubLevelUnloadReturnRva);
  AddHex(f, "caller_rva", (unsigned __int64)(returnAddress - Base()));
  playlog::NoteFields(K_SubLevelUnload, f);
}

void playlog::impl::VoiceLine(__int64 node, __int64 wave, __int64 language, const int* slot, bool queued)
{
  if (!playlog::On())
    return;
  VoiceLineRead v;
  ReadVoiceLine(wave, slot, queued, &v);
  Fields f;
  FieldsInit(f);
  AddHex(f, "node", (unsigned __int64)node);
  AddHex(f, "wave", (unsigned __int64)wave);
  AddHex(f, "language", (unsigned __int64)language);
  AddBool(f, "queued", queued);
  if (v.SlotRead)
    AddInt(f, "slot", v.Slot);
  else
    AddBool(f, "slot_unreadable", true);
  if (v.StreamRead)
    AddBytes(f, "stream", v.Stream, WaveStreamBytes);
  else
    AddBool(f, "stream_unreadable", true);
  playlog::NoteFields(K_VoiceLine, f);
}

void playlog::impl::VoiceStart(__int64 node, int slot)
{
  if (!playlog::On())
    return;
  // (node and slot only: the voice, its place and whether it's heard everywhere would need Hooks.cpp's node table)
  playlog::Note(K_VoiceStart, node, slot);
}

void playlog::impl::Bundle(int what, unsigned compartment, unsigned parent, int kind, const char* name)
{
  if (!playlog::On())
    return;
  char text[TextMost + 1];
  if (name)
    CopyPrintable(text, TextMost, (__int64)name);
  else
    CompartmentNameOf(compartment, text, TextMost);
  playlog::Note(K_Bundle, what, compartment, parent, kind, text);
}

#ifdef PLAYLOG_HARNESS
// The offline harness only (Playthrough_2026-11-23\harness\sources_harness.cpp): the listener object of a category on a
// manager, to call as the game's dispatch does (nullptr: none)
namespace playlog
{
  namespace impl
  {
    void* HarnessListenerOf(int manager, unsigned category);
  }
}
void* playlog::impl::HarnessListenerOf(int manager, unsigned category)
{
  if (manager < 0 || manager >= M_Count)
    return nullptr;
  for (int i = 0; i < PTM_REGISTER_COUNT; ++i)
    if (g_Listeners[manager][i].Category == category)
      return &g_Listeners[manager][i];
  return nullptr;
}
#endif
